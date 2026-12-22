#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "metal/dxmt9_cross_frame_elision.hpp"
#include "shader/dxmt9_draw_shader.hpp"
#include "shader/dxmt9_shader_air_emitter.hpp"
#include "shader/dxmt9_shader_runtime_abi.hpp"
#include "shader/dxmt9_shader_runtime_msl.hpp"
#include "shader/dxmt9_shader_ssa_ir.hpp"
#include "metal/dxmt9_tbdr_barrier_tracker.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace dxmt9;
using namespace dxmt9::direct_wire;
using namespace dxmt9::ir;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
  }
}

void testMultiReaderWarFenceTracking() {
  CbHazardTracker tracker;
  tracker.setFencePoolEnabled(true);

  const std::uint64_t texId = 42u;
  // Initial write to texId.
  const std::array<std::uint64_t, 1> writeTex{texId};
  (void)tracker.planRenderPass(writeTex, {}, false, false);
  (void)tracker.recordRenderPass(writeTex, {}, false, false);

  // 6 concurrent readers on texId (passes reading texId without overwriting it).
  std::vector<std::uint8_t> expectedReaderFences;
  for (std::uint32_t r = 0u; r < 6u; ++r) {
    const std::array<std::uint64_t, 1> otherRt{100u + r};
    const std::array<std::uint64_t, 1> readTex{texId};
    (void)tracker.planRenderPass(otherRt, readTex, false, false);
    const auto upd = tracker.recordRenderPass(otherRt, readTex, false, false);
    check(upd.updateNeeded, "each concurrent reader registers a distinct fence slot");
    expectedReaderFences.push_back(upd.fenceSlot);
  }

  // Subsequent write to texId MUST wait on ALL 6 active reader fences (WAR hazard).
  const auto warPlan = tracker.planRenderPass(writeTex, {}, false, false);
  check(
      warPlan.hasAnySync() && !warPlan.waitNeeded,
      "writer after multi-reader must use fine-grained per-reader fence waits (no coarse barrier)");
  check(!warPlan.needsDeviceVisibility, "WAR barrier should not force RAW device visibility");
  check(warPlan.fenceWaitCount >= expectedReaderFences.size(),
        "writer wait plan must cover every active concurrent reader fence");
  for (std::uint8_t slot : expectedReaderFences) {
    bool found = false;
    for (std::uint8_t i = 0u; i < warPlan.fenceWaitCount; ++i) {
      if (warPlan.fenceWaits[i].fenceSlot == slot) {
        found = true;
        break;
      }
    }
    check(found, "every concurrent reader fence slot must appear in WAR wait plan");
  }
}

void testCrossFrameTransientLedgerProperties() {
  CrossFrameTransientLedger ledger;
  const std::uint64_t dsId = 10u;
  const std::uint64_t temporalRtId = 20u;
  const std::uint64_t staticRtId = 30u;

  // Frames 0..1: full-clear dsId, not yet eligible (< 3 consecutive frames).
  for (int f = 0; f < 2; ++f) {
    ledger.noteFullClear(dsId, 2u | 4u);
    ledger.advanceFrame();
    check(ledger.eligibleDiscardMask(dsId, false, true) == 0u,
          "DS must not elide before 3 consecutive clear-first frames");
  }
  // Frame 2 completes 3rd consecutive clear-first frame -> eligible for depth & stencil!
  ledger.noteFullClear(dsId, 2u | 4u);
  ledger.advanceFrame();
  check(ledger.eligibleDiscardMask(dsId, false, true) == (2u | 4u),
        "DS becomes eligible after 3 consecutive clear-first frames");
  check(ledger.eligibleDiscardMask(dsId, true, false) == 0u,
        "DS color bit stays 0 when allowColor=true, allowDepthStencil=false");

  // Untouched frame resets consecutive streak.
  ledger.advanceFrame();
  check(ledger.eligibleDiscardMask(dsId, false, true) == 0u,
        "untouched frame must reset cross-frame streak to 0");

  // Temporal RT read before clear on frame 0 -> sticky pin forever.
  ledger.noteReadOrLoad(temporalRtId, 1u);
  ledger.advanceFrame();
  for (int f = 0; f < 6; ++f) {
    ledger.noteFullClear(temporalRtId, 1u);
    ledger.advanceFrame();
    check(ledger.eligibleDiscardMask(temporalRtId, true, false) == 0u,
          "everReadBeforeClear must permanently forbid cross-frame elision");
    check(ledger.isPinnedReadBeforeClear(temporalRtId, 0u),
          "temporal RT must remain permanently pinned");
  }

  // Randomized fuzzing: verify sticky read-before-clear safety across 1,000 steps.
  std::mt19937 rng(0x1234abcdU);
  CrossFrameTransientLedger fuzzLedger;
  std::array<bool, 8> oracleEverReadBeforeClear{};
  std::array<bool, 8> oracleTouched{};
  for (int step = 0; step < 1000; ++step) {
    const std::uint32_t op = rng() % 5u;
    const std::uint32_t id = 1u + (rng() % 7u);
    if (op == 0u || op == 1u) {
      fuzzLedger.noteFullClear(id, 2u);
      oracleTouched[id] = true;
    } else if (op == 2u) {
      fuzzLedger.noteReadOrLoad(id, 2u);
      if (!oracleTouched[id]) {
        oracleEverReadBeforeClear[id] = true;
      }
      oracleTouched[id] = true;
    } else {
      fuzzLedger.advanceFrame();
      oracleTouched.fill(false);
    }
    for (std::uint32_t s = 1u; s < 8u; ++s) {
      const std::uint8_t mask = fuzzLedger.eligibleDiscardMask(s, false, true);
      if (oracleEverReadBeforeClear[s]) {
        check((mask & 2u) == 0u, "fuzz: read-before-clear surface must never be elided");
      }
    }
  }
  (void)staticRtId;
}

void testSsaIrCseFmaAndAgxMslOpts() {
  // 1) Commutative CSE + FMA fusion in optimizeSsaIr.
  IrModule mod;
  mod.stage = d3d9bc::D3DShaderStage::Pixel;
  mod.major = 3u;
  mod.minor = 0u;
  BasicBlock bb0;
  bb0.id = BlockId{0u};
  bb0.terminator = Return{};
  mod.blocks.push_back(std::move(bb0));
  mod.structuredBody.push_back(BlockNode{BlockId{0u}});

  auto emit = [&](ValueType ty, InstPayload p) -> ValueId {
    const u32 id = static_cast<u32>(mod.instructions.size());
    IrInstruction inst;
    inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
    inst.type = ty;
    inst.payload = std::move(p);
    mod.instructions.push_back(std::move(inst));
    mod.blocks[0].instIndices.push_back(id);
    return ValueId{id};
  };
  OutputDecl out0;
  out0.id = OutputId{0u};
  out0.registerIndex = 0u;
  out0.semantic = OutputSemantic::Color;
  out0.type = ValueType::f32Ty(4u);
  mod.outputs.push_back(out0);

  ValueId c0 = emit(ValueType::f32Ty(4u), LoadConstFloat{0u, std::nullopt});
  ValueId c1 = emit(ValueType::f32Ty(4u), LoadConstFloat{1u, std::nullopt});
  ValueId c2 = emit(ValueType::f32Ty(4u), LoadConstFloat{2u, std::nullopt});
  ValueId ab = emit(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, c0, c1});
  ValueId ba = emit(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, c1, c0});
  ValueId fma1 = emit(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, ab, c2});
  ValueId fma2 = emit(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, c2, ba});
  ValueId sum = emit(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, fma1, fma2});
  (void)emit(ValueType::voidTy(), StoreOutput{OutputId{0u}, sum});

  const auto stats = optimizeSsaIr(mod);
  check(stats.cseEliminated >= 1u, "commutative Mul(c0,c1)/Mul(c1,c0) must CSE");
  bool sawMad = false;
  for (const auto& inst : mod.instructions) {
    if (!inst.dead) {
      if (const auto* t = std::get_if<TernaryOp>(&inst.payload); t && t->op == TernaryKind::Mad) {
        sawMad = true;
      }
    }
  }
  check(sawMad, "Add(Mul(a,b), c) must fuse into TernaryKind::Mad");

  // 2) Single shared exp() in dynamic fog tail + Fetch4 LICM hoisting in MSL.
  // D3D9 FFP fog applies to ps_1_x..2_x only (`pixelShaderAllowsFfpFog`); ps_3_0+ gates it off.
  IrModule fogMod;
  fogMod.stage = d3d9bc::D3DShaderStage::Pixel;
  fogMod.major = 2u;
  fogMod.minor = 0u;
  BasicBlock fogBb0;
  fogBb0.id = BlockId{0u};
  fogBb0.terminator = Return{};
  fogMod.blocks.push_back(std::move(fogBb0));
  fogMod.structuredBody.push_back(BlockNode{BlockId{0u}});
  SamplerDecl s0;
  s0.id = SamplerId{0u};
  s0.index = 0u;
  s0.textureType = core::TextureType::TwoD;
  fogMod.samplers.push_back(s0);
  fogMod.outputs.push_back(out0);
  auto emitFog = [&](ValueType ty, InstPayload p) -> ValueId {
    const u32 id = static_cast<u32>(fogMod.instructions.size());
    IrInstruction inst;
    inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
    inst.type = ty;
    inst.payload = std::move(p);
    fogMod.instructions.push_back(std::move(inst));
    fogMod.blocks[0].instIndices.push_back(id);
    return ValueId{id};
  };
  ValueId uv0 = emitFog(ValueType::f32Ty(4u), LoadConstFloat{0u, std::nullopt});
  ValueId uv1 = emitFog(ValueType::f32Ty(4u), LoadConstFloat{1u, std::nullopt});
  SampleTex st0;
  st0.sampler = SamplerId{0u};
  st0.kind = SampleKind::Fetch4;
  st0.coord = uv0;
  SampleTex st1 = st0;
  st1.coord = uv1;
  ValueId g0 = emitFog(ValueType::f32Ty(4u), st0);
  ValueId g1 = emitFog(ValueType::f32Ty(4u), st1);
  ValueId combined = emitFog(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, g0, g1});
  (void)emitFog(ValueType::voidTy(), StoreOutput{OutputId{0u}, combined});

  drawshader::ShaderSourceContext ctx{};
  ctx.fogActive = true;
  ctx.fetch4SamplerMask = 1u;
  ctx.textures[0] = true;
  ctx.psDirectBankedFloat = true;
  lowerRuntimeAbi(fogMod, nullptr, ctx);
  const std::string msl = tryEmitRuntimeMsl(fogMod).value();
  check(msl.find("dxmt9_fetch4_ofs_0") != std::string::npos,
        "Fetch4 must hoist invTexSize offset once at PS entry");
  const std::size_t bodyPos = msl.find("fragment FSOut dxmt9_fs");
  check(bodyPos != std::string::npos, "emitted MSL must contain fragment entry point");
  std::size_t expCount = 0u;
  for (std::size_t pos = msl.find("exp(", bodyPos); pos != std::string::npos;
       pos = msl.find("exp(", pos + 4u)) {
    ++expCount;
  }
  check(expCount == 1u, "dynamic emitFogTail must emit a single shared exp() across modes 2 & 3");
}

void testDirectAirStageInFormatsOnGpu() {
  @autoreleasepool {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    if (!dev) return;

    // Test StageIn UBYTE4 (5), SHORT2 (6), SHORT4 (7), DEC3N (14), FLOAT16_2 (15), FLOAT16_4 (16).
    const std::array<u8, 6> d3dTypes = {5u, 6u, 7u, 14u, 15u, 16u};
    for (u8 d3dType : d3dTypes) {
      IrModule vs;
      vs.stage = d3d9bc::D3DShaderStage::Vertex;
      vs.major = 3u;
      vs.minor = 0u;
      BasicBlock vsBb0;
      vsBb0.id = BlockId{0u};
      vsBb0.terminator = Return{};
      vs.blocks.push_back(std::move(vsBb0));
      vs.structuredBody.push_back(BlockNode{BlockId{0u}});

      InputDecl in0;
      in0.id = InputId{0u};
      in0.registerIndex = 0u;
      in0.locationIndex = 0u;
      in0.semantic = InputSemantic::Position;
      in0.type = ValueType::f32Ty(4u);
      vs.inputs.push_back(in0);

      OutputDecl posOut;
      posOut.id = OutputId{0u};
      posOut.registerIndex = 0u;
      posOut.semantic = OutputSemantic::Position;
      posOut.type = ValueType::f32Ty(4u);
      vs.outputs.push_back(posOut);

      auto emitVs = [&](ValueType ty, InstPayload p) -> ValueId {
        const u32 id = static_cast<u32>(vs.instructions.size());
        IrInstruction inst;
        inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
        inst.type = ty;
        inst.payload = std::move(p);
        vs.instructions.push_back(std::move(inst));
        vs.blocks[0].instIndices.push_back(id);
        return ValueId{id};
      };
      ValueId v0 = emitVs(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
      (void)emitVs(ValueType::voidTy(), StoreOutput{OutputId{0u}, v0});

      drawshader::ShaderSourceContext ctx{};
      ctx.useStageInVertexFetch = true;
      ctx.fragmentlessDepthOnly = true;
      ctx.useFunctionConstants = false;
      ctx.vsDirectBankedFloat = true;
      lowerRuntimeAbi(vs, nullptr, ctx);
      check(vs.abiContract.has_value(), "VS ABI contract must be populated");
      vs.abiContract->vertexFetchMode = VertexFetchMode::StageIn;
      vs.abiContract->needsVertexFetch = true;
      vs.abiContract->vertexInputs[0].valid = true;
      vs.abiContract->vertexInputs[0].read = true;
      vs.abiContract->vertexInputs[0].stream = 0u;
      vs.abiContract->vertexInputs[0].offset = 0u;
      vs.abiContract->vertexInputs[0].d3dType = d3dType;

      check(vs.abiContract->vsOutLayout.texcoordMask == 0u && !vs.abiContract->vsOutLayout.color,
            "fragmentlessDepthOnly must strip non-position VS outputs");

      air::AirEmitOptions airOpts{};
      airOpts.abiMode = air::AirAbiMode::RuntimeDirect;
      const auto airRes = air::emitSsaIrToMetallib(vs, airOpts);
      check(airRes.has_value() && !airRes->metallibBytes.empty(),
            "Direct AIR emitter must succeed for StageIn half/int/DEC3N vertex formats");

      dispatch_data_t data =
          dispatch_data_create(airRes->metallibBytes.data(), airRes->metallibBytes.size(), nullptr,
                               DISPATCH_DATA_DESTRUCTOR_DEFAULT);
      NSError* err = nil;
      auto lib = dxmt9::metal_direct::adoptObjC([dev newLibraryWithData:data error:&err]);
      dispatch_release(data);
      check(lib && err == nil, "Metal must accept Direct AIR StageIn half/int metallib");
      auto fn = dxmt9::metal_direct::adoptObjC([lib.get() newFunctionWithName:@"dxmt9_vs"]);
      check(static_cast<bool>(fn), "Direct AIR StageIn metallib must expose dxmt9_vs entry point");
    }
  }
}

void testMetal4CounterHeapGpuTimestamps() {
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      auto dev = dxmt9::metal_direct::adoptObjC(MTLCreateSystemDefaultDevice());
      if (!dev) return;

      auto heapDesc = dxmt9::metal_direct::adoptObjC([[MTL4CounterHeapDescriptor alloc] init]);
      heapDesc.get().type = MTL4CounterHeapTypeTimestamp;
      heapDesc.get().count = 16u;
      NSError* err = nil;
      auto heap =
          dxmt9::metal_direct::adoptObjC([dev.get() newCounterHeapWithDescriptor:heapDesc.get()
                                                                           error:&err]);
      heapDesc.reset();
      check(heap && err == nil, "MTL4CounterHeap(Timestamp) creation must succeed");

      auto q4 = dxmt9::metal_direct::adoptObjC([dev.get() newMTL4CommandQueue]);
      auto alloc4 = dxmt9::metal_direct::adoptObjC([dev.get() newCommandAllocator]);
      auto cb4 = dxmt9::metal_direct::adoptObjC([dev.get() newCommandBuffer]);
      auto ev = dxmt9::metal_direct::adoptObjC([dev.get() newSharedEvent]);
      check(q4 && alloc4 && cb4 && ev, "Metal 4 queue/allocator/CB/event must initialize");

      [cb4.get() beginCommandBufferWithAllocator:alloc4.get()];
      [cb4.get() writeTimestampIntoHeap:heap.get() atIndex:0u];
      [cb4.get() writeTimestampIntoHeap:heap.get() atIndex:1u];
      [cb4.get() endCommandBuffer];

      id<MTL4CommandBuffer> cbs[1] = {cb4.get()};
      [q4.get() commit:cbs count:1];
      [q4.get() signalEvent:ev.get() value:1u];
      const BOOL done = [ev.get() waitUntilSignaledValue:1u timeoutMS:5000u];
      check(done == YES, "Metal 4 timestamp CB must complete within timeout");

      NSData* resolved = [heap.get() resolveCounterRange:NSMakeRange(0u, 2u)];
      check(resolved != nil && resolved.length >= 2u * sizeof(MTL4TimestampHeapEntry),
            "resolveCounterRange must return 2 MTL4TimestampHeapEntry values");
      const auto* entries = static_cast<const MTL4TimestampHeapEntry*>(resolved.bytes);
      check(entries[0].timestamp > 0u && entries[1].timestamp >= entries[0].timestamp,
            "MTL4CounterHeap GPU timestamps must be non-zero and monotonic");

      [heap.get() invalidateCounterRange:NSMakeRange(0u, 2u)];
    }
  }
}

}  // namespace

int main() {
  testMultiReaderWarFenceTracking();
  testCrossFrameTransientLedgerProperties();
  testSsaIrCseFmaAndAgxMslOpts();
  testDirectAirStageInFormatsOnGpu();
  testMetal4CounterHeapGpuTimestamps();
  std::printf("PASS: tier1234_structural_opt_prop_spec\n");
  return 0;
}
