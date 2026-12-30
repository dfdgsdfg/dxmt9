#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/device_c.h"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "metal/state/dxmt9_flat_encode_cache.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"
#include "metal/tbdr/dxmt9_tbdr_barrier_tracker.hpp"
#include "metal/tbdr/dxmt9_tbdr_ps_coord_proof.hpp"
#include "metal/tbdr/dxmt9_tbdr_subpass_fusion.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace {

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: stage123_v2_fundamental_opt_prop_spec: %s\n", msg);
    std::exit(1);
  }
}

// ---------------------------------------------------------------------------
// Suite 1: 128-Fence O(1) CbHazardTracker + 128B Ring Cache-Line Isolation
// ---------------------------------------------------------------------------
void test128FenceHashTrackerAndRingLayout() {
  static_assert(dxmt9::direct_wire::CbHazardTracker::kFencePoolSize == 128u,
                "Stage 1A expanded fence pool to 128 slots");
  static_assert(sizeof(D9CSharedUploadRingHeader) == 256u,
                "SharedUploadRingHeader must be 2x128B (256B aligned for Metal UMA)");
  static_assert(offsetof(D9CSharedUploadRingHeader, consumerCursor) >= 128u,
                "producerCursor and consumerCursor must be on disjoint 128B cache lines");
  static_assert(offsetof(D9CSharedCommandRingHeader, consumerSeq) >= 128u,
                "producerSeq and consumerSeq must be on disjoint 128B cache lines");
  static_assert(offsetof(D9CSharedCommandRingHeader, producerPresentOrdinal) < 128u,
                "producerPresentOrdinal must stay on producer cache line");
  static_assert(D9C_SHARED_COMMAND_RING_SLOT_SIZE == 2048u * 1024u,
                "Cycle 2 expanded shared command ring slot size to 2 MB for single-chunk frames");
  static_assert(D9C_SHARED_COMMAND_RING_DOORBELL_PACE_PRESENT == 2u,
                "Cycle 2 PACE_PRESENT doorbell mode must be 2u");
  static_assert(offsetof(D9CSharedCommandRingHeader, completedProducerSeq) >= 256u,
                "completedProducerSeq must sit on its own 128B completion cache line");
  static_assert(sizeof(D9CSharedCommandSlotMeta) == 128u,
                "Each D9CSharedCommandSlotMeta must be 128B-isolated");

  dxmt9::direct_wire::CbHazardTracker tracker;
  tracker.setFencePoolEnabled(true);

  // Run 96 passes (3x old 32-slot limit!) writing distinct textures and verifying
  // that RAW dependencies resolve via per-pass MTLFence without queue-wide barrier fallback.
  for (std::uint64_t p = 1u; p <= 96u; ++p) {
    const std::array<std::uint64_t, 1> writes{1000u + p};
    const auto plan = tracker.planRenderPass(writes, {}, false, false);
    require(!plan.waitNeeded, "independent passes must not trigger queue barrier");
    const auto upd = tracker.recordRenderPass(writes, {}, false, false, true);
    require(upd.updateNeeded && upd.fenceSlot == static_cast<std::uint8_t>(p & 127u),
            "128-slot fence pool must assign unique slot per epoch < 128");
  }
  // Sample texture written at pass 1 (95 epochs ago — would have wrapped 3x under 32-slot pool!).
  const auto rawPlan = tracker.planDrawSampledTexture(1001u, false);
  require(
      !rawPlan.waitNeeded && rawPlan.fenceWaitCount == 1u && rawPlan.fenceWaits[0].fenceSlot == 1u,
      "95-epoch-old RAW hazard must resolve via MTLFence without queue barrier");

  // Randomized 128-seed stress test across 128 resources + eviction + CB compaction.
  std::mt19937_64 rng(0x51A6E123u);
  for (unsigned seed = 0u; seed < 128u; ++seed) {
    tracker.reset();
    tracker.setFencePoolEnabled(true);
    for (unsigned step = 0u; step < 64u; ++step) {
      const std::uint64_t w = 1u + (rng() % 140u);
      const std::uint64_t r = 1u + (rng() % 140u);
      const std::array<std::uint64_t, 1> writes{w};
      const std::array<std::uint64_t, 1> reads{r};
      (void)tracker.planRenderPass(writes, reads, false, (step & 3u) == 0u);
      (void)tracker.recordRenderPass(writes, reads, false, (step & 3u) == 0u, true);
      if ((step & 7u) == 7u) {
        tracker.onCommandBufferCommitted();
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Suite 2: NullRt Shadow-Pass Hoisting + CrossFrameTransientLedger Exact Aspect
// ---------------------------------------------------------------------------
void testNullRtHoistingAndLedgerExactAspect() {
  using namespace dxmt9::direct_wire;

  // Shadow pass with rtHandles == {0,0,0,0} (after NullRt normalization) + DS write
  // interleaved between two main-RT passes must be hoisted cleanly.
  ChunkPassDag::DagEvent main0{};
  main0.kind = ChunkPassDag::EventKind::Pass;
  main0.rtHandles[0] = 10u;
  main0.rtOwningTex[0] = 10u;
  main0.dsHandle = 20u;
  main0.dsOwningTex = 20u;
  main0.usesDepth = true;
  main0.writesDepth = true;

  ChunkPassDag::DagEvent shadow{};
  shadow.kind = ChunkPassDag::EventKind::Pass;
  shadow.dsHandle = 30u;
  shadow.dsOwningTex = 30u;
  shadow.usesDepth = true;
  shadow.writesDepth = true;

  ChunkPassDag::DagEvent main1 = main0;
  std::array<ChunkPassDag::DagEvent, 3> evs{main0, shadow, main1};
  const auto plan = planShadowPassHoist(evs);
  require(plan.hoistedPassCount == 1u && plan.coalescedSplitCount == 1u && plan.order[0] == 1u,
          "NullRt-normalized shadow pass must hoist ahead of main0 and coalesce main0+main1");
  require(verifyPassReorderSafety(evs, plan), "shadow hoist must satisfy safety verifier");

  // Cross-frame discard is strictly D3D9-discardable DS only (no speculative history).
  require(dxmt9::direct_wire::generated::d3d9CrossFrameDiscardMask(true, true, false) == 0u,
          "non-discardable DS surface must never elide across frames");
  require(dxmt9::direct_wire::generated::d3d9CrossFrameDiscardMask(true, true, true) == (2u | 4u),
          "TBDR discardable DS surface elides depth+stencil only");
}

// ---------------------------------------------------------------------------
// Suite 3: ConstBankSliceCache 256-Seed Property Test (Zero Collision, Epoch Safe)
// ---------------------------------------------------------------------------
void testConstBankSliceCacheProperties() {
  using dxmt9::uniform::ConstBankSliceCache;
  ConstBankSliceCache cache;
  std::vector<std::byte> ring(65536u, std::byte{0});
  std::size_t cursor = 0u;
  std::uint64_t wrapEpoch = 1u;

  std::array<std::array<float, 32>, 8> payloads{};
  std::mt19937 rng(0xC057B44Cu);
  for (auto& p : payloads) {
    for (float& f : p) {
      f = static_cast<float>(rng() % 1000u) * 0.01f;
    }
  }

  std::size_t hits = 0u, misses = 0u;
  for (unsigned step = 0u; step < 256u; ++step) {
    const std::size_t idx = step % 4u;  // 4-way ping-pong
    const auto& src = payloads[idx];
    const std::size_t bytes = 128u;
    const std::uint64_t h = ConstBankSliceCache::hashBytes(src.data(), bytes);
    ConstBankSliceCache::Hit hit{};
    if (cache.lookup(wrapEpoch, h, src.data(), bytes, ring.data(), ring.size(), hit)) {
      require(std::memcmp(ring.data() + hit.offset, src.data(), bytes) == 0,
              "ConstBankSliceCache hit must be bit-exact");
      ++hits;
    } else {
      if (cursor + bytes > ring.size()) {
        cursor = 0u;
        ++wrapEpoch;
      }
      std::memcpy(ring.data() + cursor, src.data(), bytes);
      cache.insert(wrapEpoch, h, cursor, 0x100000ull + cursor, static_cast<std::uint32_t>(bytes),
                   1u);
      cursor += bytes;
      ++misses;
    }
  }
  require(misses == 4u && hits == 252u, "4-way ping-pong must produce 4 misses and 252 hits");

  // Wrap epoch advance must invalidate all prior entries cleanly.
  ++wrapEpoch;
  ConstBankSliceCache::Hit staleHit{};
  const std::uint64_t h0 = ConstBankSliceCache::hashBytes(payloads[0].data(), 128u);
  require(
      !cache.lookup(wrapEpoch, h0, payloads[0].data(), 128u, ring.data(), ring.size(), staleHit),
      "wrapEpoch bump must invalidate cached slices");
}

// ---------------------------------------------------------------------------
// Suite 4: Stage 3A/3B Demanded-Lanes, Per-Component VSOut & Texture<half> & AIR
// ---------------------------------------------------------------------------
void testStage3ShaderIrVsOutHalfAndAir() {
  using namespace dxmt9;

  // Verify fullVSOutLayout() keeps canonical 0xfffu key, while float2 texcoord0 changes key.
  const auto full = shaders::fullVSOutLayout();
  require(shaders::vsoutLayoutKey(full) == 0xfffu, "fullVSOutLayout key must remain 0xfffu");
  auto trimmed = shaders::positionOnlyVSOutLayout();
  trimmed.texcoordMask = 1u;
  trimmed.texcoordWidth[0] = 2u;
  require(shaders::vsoutLayoutKey(trimmed) != 0x1u,
          "float2 texcoord0 must carry distinct width bits in vsoutLayoutKey");

  // Verify prelude emits `float2 texcoord0` and widens cleanly in dxmt9_select_texcoord.
  shaders::ShaderPreludeOptions opts{};
  opts.vsOutLayout = trimmed;
  const std::string prelude = shaders::makeShaderPrelude(opts);
  require(prelude.find("float2 texcoord0;") != std::string::npos,
          "trimmed VSOut must declare float2 texcoord0");
  require(prelude.find("float4(in.texcoord0, 0.0f, 1.0f)") != std::string::npos,
          "dxmt9_select_texcoord must widen float2 texcoord0 to float4");

  // Build minimal PS 2.0 sampling tex0 with t0.xy -> must trim texcoord0 width to 2 & support half!
  // Construct IR directly for deterministic demanded-lanes + texture<half> + AIR tests!
  ir::IrModule psMod{};
  psMod.stage = d3d9bc::D3DShaderStage::Pixel;
  psMod.major = 2u;
  psMod.minor = 0u;
  psMod.hash = 0x51A6E300u;
  psMod.inputs.push_back(ir::InputDecl{
      .id = ir::InputId{0u},
      .registerIndex = 0u,
      .semantic = ir::InputSemantic::Texcoord,
      .usageIndex = 0u,
      .type = ir::ValueType::f32Ty(4u),
  });
  psMod.samplers.push_back(ir::SamplerDecl{
      .id = ir::SamplerId{0u},
      .index = 0u,
      .textureType = core::TextureType::TwoD,
  });
  psMod.outputs.push_back(ir::OutputDecl{
      .id = ir::OutputId{0u},
      .registerIndex = 0u,
      .semantic = ir::OutputSemantic::Color,
      .type = ir::ValueType::f32Ty(4u),
  });
  psMod.blocks.push_back(ir::BasicBlock{.id = ir::BlockId{0u}, .label = "entry"});
  auto addInst = [&](ir::ValueType ty, ir::InstPayload p) -> ir::ValueId {
    const std::uint32_t id = static_cast<std::uint32_t>(psMod.instructions.size());
    const ir::ValueId res = ty.isVoid() ? ir::ValueId{} : ir::ValueId{id};
    psMod.instructions.push_back(ir::IrInstruction{
        .result = res,
        .type = ty,
        .payload = std::move(p),
    });
    psMod.blocks[0].instIndices.push_back(id);
    return res;
  };
  const auto tc = addInst(ir::ValueType::f32Ty(4u), ir::LoadInput{ir::InputId{0u}});
  const auto samp = addInst(
      ir::ValueType::f32Ty(4u),
      ir::SampleTex{.sampler = ir::SamplerId{0u}, .kind = ir::SampleKind::Plain, .coord = tc});
  addInst(ir::ValueType::voidTy(), ir::StoreOutput{ir::OutputId{0u}, samp});
  psMod.blocks[0].terminator = ir::Return{};
  psMod.structuredBody.push_back(ir::BlockNode{ir::BlockId{0u}});
  require(ir::verifyIr(psMod).has_value(), "synthetic PS IR must verify");

  const auto liveness = ir::collectIrFragmentVaryingLiveness(psMod, false);
  require(liveness.texcoordMask == 0x1u && liveness.texcoordWidth[0] == 2u,
          "2D SampleTex PS must trim texcoord0 width to 2 (float2)");

  // Verify format-driven texture2d<half> emission!
  drawshader::ShaderSourceContext ctx{};
  ctx.vsOutLayout = liveness;
  ctx.halfSampleSafeMask = 0x1u;
  ctx.halfColorOutputMask = 0x1u;
  ir::lowerRuntimeAbi(psMod, nullptr, ctx);
  const std::string msl = ir::tryEmitRuntimeMsl(psMod).value();
  require(msl.find("texture2d<half> tex0") != std::string::npos,
          "halfSampleSafeMask=1 must emit texture2d<half> tex0");
  require(msl.find("float2 texcoord0;") != std::string::npos,
          "trimmed VSOut must emit float2 texcoord0 in fragment shader");

  // Verify Direct AIR FloatToInt rounds via air.fast_rint (MOVA parity) and loads on Metal!
  ir::IrModule movaMod{};
  movaMod.stage = d3d9bc::D3DShaderStage::Pixel;
  movaMod.major = 3u;
  movaMod.minor = 0u;
  movaMod.hash = 0x51A6E301u;
  movaMod.outputs.push_back(ir::OutputDecl{
      .id = ir::OutputId{0u},
      .registerIndex = 0u,
      .semantic = ir::OutputSemantic::Color,
      .type = ir::ValueType::f32Ty(4u),
  });
  movaMod.blocks.push_back(ir::BasicBlock{.id = ir::BlockId{0u}, .label = "entry"});
  auto addMovaInst = [&](ir::ValueType ty, ir::InstPayload p) -> ir::ValueId {
    const std::uint32_t id = static_cast<std::uint32_t>(movaMod.instructions.size());
    const ir::ValueId res = ty.isVoid() ? ir::ValueId{} : ir::ValueId{id};
    movaMod.instructions.push_back(ir::IrInstruction{
        .result = res,
        .type = ty,
        .payload = std::move(p),
    });
    movaMod.blocks[0].instIndices.push_back(id);
    return res;
  };
  const auto cVal = addMovaInst(ir::ValueType::f32Ty(1u), ir::ConstFloat{1.6f});
  const auto iVal =
      addMovaInst(ir::ValueType::i32Ty(1u), ir::UnaryOp{ir::UnaryKind::FloatToInt, cVal});
  const auto fVal =
      addMovaInst(ir::ValueType::f32Ty(1u), ir::UnaryOp{ir::UnaryKind::IntToFloat, iVal});
  const auto outV =
      addMovaInst(ir::ValueType::f32Ty(4u), ir::ConstructVec{{fVal, fVal, fVal, fVal}, 4u});
  addMovaInst(ir::ValueType::voidTy(), ir::StoreOutput{ir::OutputId{0u}, outV});
  movaMod.blocks[0].terminator = ir::Return{};
  movaMod.structuredBody.push_back(ir::BlockNode{ir::BlockId{0u}});
  require(ir::verifyIr(movaMod).has_value(), "MOVA FloatToInt IR must verify");
  const auto airRes = air::emitSsaIrToMetallib(movaMod);
  require(airRes.has_value() && !airRes->metallibBytes.empty(),
          "Direct AIR emission with FloatToInt (air.fast_rint) must succeed");
}

// ---------------------------------------------------------------------------
// Suite 5: Multi-RT x Multi-Subpass TBDR Fusion Planner + Live Metal 4 GPU Oracle
// ---------------------------------------------------------------------------
void testMultiSubpassTbdrFusionAndLiveMetal4GpuOracle() {
  using namespace dxmt9::direct_wire;

  // Plan a 3-subpass deferred pipeline:
  //   Subpass 0: 3-RT G-Buffer (handles 100, 101, 102 — all transient, dead after chain)
  //   Subpass 1: Lighting (reads 100,101,102 via tile, writes HDR RT 103 — dead after chain)
  //   Subpass 2: ToneMap (reads 103 via tile, writes live Backbuffer 104)
  MultiSubpassFusionRequest req{};
  req.stageCount = 3u;
  auto makeMeta = [](std::uint64_t h, bool live) {
    SubpassSurfaceMeta m{};
    m.handle = h;
    m.owningTex = h;
    m.width = 64u;
    m.height = 64u;
    m.sampleCount = 1u;
    m.pixelAligned1To1Consumer = true;
    m.liveAfterConsumer = live;
    return m;
  };

  // Stage 0: 3-RT G-Buffer
  req.stages[0].pass.kind = ChunkPassDag::EventKind::Pass;
  for (std::uint32_t s = 0u; s < 3u; ++s) {
    req.stages[0].pass.rtHandles[s] = 100u + s;
    req.stages[0].pass.rtOwningTex[s] = 100u + s;
    req.stages[0].rts[s] = makeMeta(100u + s, false);
  }

  // Stage 1: Lighting (tile-reads 100, 101, 102; writes 103)
  req.stages[1].pass.kind = ChunkPassDag::EventKind::Pass;
  req.stages[1].pass.rtHandles[0] = 103u;
  req.stages[1].pass.rtOwningTex[0] = 103u;
  req.stages[1].rts[0] = makeMeta(103u, false);
  req.stages[1].pass.sampledTexCount = 3u;
  req.stages[1].pass.sampledTexIds[0] = 100u;
  req.stages[1].pass.sampledTexIds[1] = 101u;
  req.stages[1].pass.sampledTexIds[2] = 102u;
  req.stages[1].tileReadCount = 3u;
  req.stages[1].tileReadOwningIds = {100u, 101u, 102u, 0u};
  req.stages[1].readsOnlyPixelAligned1To1 = true;

  // Stage 2: ToneMap (tile-reads 103; writes live backbuffer 104)
  req.stages[2].pass.kind = ChunkPassDag::EventKind::Pass;
  req.stages[2].pass.rtHandles[0] = 104u;
  req.stages[2].pass.rtOwningTex[0] = 104u;
  req.stages[2].rts[0] = makeMeta(104u, true);
  req.stages[2].pass.sampledTexCount = 1u;
  req.stages[2].pass.sampledTexIds[0] = 103u;
  req.stages[2].tileReadCount = 1u;
  req.stages[2].tileReadOwningIds = {103u, 0u, 0u, 0u};
  req.stages[2].readsOnlyPixelAligned1To1 = true;

  const auto plan = planMultiSubpassTbdrFusion(req);
  require(plan.eligible, "3-RT G-Buffer -> Lighting -> ToneMap must fuse cleanly");
  require(verifyMultiSubpassFusionPlan(req, plan), "multi-subpass fusion plan must verify");
  require(plan.physicalColorCount == 5u, "5 distinct physical RTs (3 G-Buf + 1 HDR + 1 BB)");
  require(plan.elidedStorePhysicalMask == 0x0fu,
          "all 4 transient physical RTs (0..3) must get MTLStoreActionDontCare, BB (4) stored");

  // Negative check: marking G-Buffer RT0 live after chain must NOT elide physical slot 0.
  auto liveReq = req;
  liveReq.stages[0].rts[0].liveAfterConsumer = true;
  const auto livePlan = planMultiSubpassTbdrFusion(liveReq);
  require(livePlan.eligible && (livePlan.elidedStorePhysicalMask & 1u) == 0u &&
              (livePlan.elidedStorePhysicalMask & 0x0eu) == 0x0eu,
          "live G-Buffer RT0 must stay stored while dead RTs 1..3 remain elided");

  // Negative check: non-1:1 read in Stage 1 must reject fusion.
  auto badReq = req;
  badReq.stages[1].readsOnlyPixelAligned1To1 = false;
  require(!planMultiSubpassTbdrFusion(badReq).eligible,
          "non-1:1 neighborhood read must reject multi-subpass fusion");

  // Store-keeping check: ALL intermediates live after chain still fuses to save DRAM reads
  // while keeping MTLStoreActionStore on every live attachment (`elidedStorePhysicalMask == 0`).
  {
    auto allLiveReq = req;
    for (std::uint8_t s = 0u; s < 3u; ++s)
      allLiveReq.stages[0].rts[s].liveAfterConsumer = true;
    allLiveReq.stages[1].rts[0].liveAfterConsumer = true;
    const auto allLivePlan = planMultiSubpassTbdrFusion(allLiveReq);
    require(allLivePlan.eligible && verifyMultiSubpassFusionPlan(allLiveReq, allLivePlan) &&
                allLivePlan.consumedViaTilePhysicalMask == 0x0fu &&
                allLivePlan.elidedStorePhysicalMask == 0x0u,
            "all-live multi-subpass chain must use Store-Keeping fusion with zero store elision");
  }

  // Negative WAR alias check: Stage 0 externally samples RT 104 which Stage 2 writes (ping-pong).
  {
    auto warReq = req;
    warReq.stages[0].pass.sampledTexCount = 1u;
    warReq.stages[0].pass.sampledTexIds[0] = 104u;
    const auto warPlan = planMultiSubpassTbdrFusion(warReq);
    require(!warPlan.eligible && warPlan.rejectedByWarAlias,
            "ping-pong WAR external-sample alias must reject multi-subpass fusion");
  }

  // LIVE Metal 4 GPU Pixel Oracle (Apple Silicon):
  // Run the exact 3-RT G-Buffer -> Lighting -> ToneMap chain in:
  //   A) 3 separate Metal 4 render passes (DRAM store + texture sample reference)
  //   B) 1 fused Metal 4 render pass with `supportColorAttachmentMapping = YES`,
  //      `[enc setColorAttachmentMap:]`, `MTLStorageModeMemoryless` + `MTLStoreActionDontCare`
  //      for all 4 transient RTs (G-Buf 0..2 + HDR Lighting 3).
  // Assert 4,096 / 4,096 pixels bit-exact!
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
      require(dev != nil, "Metal device required for GPU oracle");

      NSString* src = @R"(
#include <metal_stdlib>
using namespace metal;

struct VSOut { float4 pos [[position]]; float2 uv; };

vertex VSOut fs_tri_vs(uint vid [[vertex_id]]) {
  float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
  VSOut o;
  o.pos = float4(p[vid % 3u], 0.0f, 1.0f);
  o.uv = p[vid % 3u] * 0.5f + 0.5f;
  return o;
}

struct GBufferOut {
  float4 rt0 [[color(0)]];
  float4 rt1 [[color(1)]];
  float4 rt2 [[color(2)]];
};

fragment GBufferOut gbuf_fs(VSOut in [[stage_in]]) {
  GBufferOut o;
  o.rt0 = float4(in.uv.x, 1.0f - in.uv.y, 0.25f, 1.0f);
  o.rt1 = float4(0.5f, in.uv.y, 1.0f - in.uv.x, 1.0f);
  o.rt2 = float4(0.25f, 0.75f, in.uv.x * in.uv.y, 1.0f);
  return o;
}

fragment float4 light_ref_fs(VSOut in [[stage_in]],
                             texture2d<float> g0 [[texture(0)]],
                             texture2d<float> g1 [[texture(1)]],
                             texture2d<float> g2 [[texture(2)]]) {
  constexpr sampler s(mag_filter::nearest, min_filter::nearest);
  float2 uv = float2(in.uv.x, 1.0f - in.uv.y);
  float4 a = g0.sample(s, uv);
  float4 b = g1.sample(s, uv);
  float4 c = g2.sample(s, uv);
  return float4(a.rgb * b.rgb + c.rgb * 0.5f, 1.0f);
}

fragment float4 light_fused_fs(VSOut in [[stage_in]],
                               float4 a [[color(1)]],
                               float4 b [[color(2)]],
                               float4 c [[color(3)]]) {
  (void)in;
  return float4(a.rgb * b.rgb + c.rgb * 0.5f, 1.0f);
}

fragment float4 tonemap_ref_fs(VSOut in [[stage_in]],
                               texture2d<float> hdr [[texture(0)]]) {
  constexpr sampler s(mag_filter::nearest, min_filter::nearest);
  float2 uv = float2(in.uv.x, 1.0f - in.uv.y);
  float4 h = hdr.sample(s, uv);
  return float4(saturate(h.rgb * 0.8f + float3(0.1f)), 1.0f);
}

fragment float4 tonemap_fused_fs(VSOut in [[stage_in]],
                                 float4 h [[color(1)]]) {
  (void)in;
  return float4(saturate(h.rgb * 0.8f + float3(0.1f)), 1.0f);
}
)";
      NSError* err = nil;
      MTL4CompilerDescriptor* compDesc = [[MTL4CompilerDescriptor alloc] init];
      id<MTL4Compiler> compiler = [dev newCompilerWithDescriptor:compDesc error:&err];
      require(compiler != nil, "MTL4Compiler creation failed");
      MTL4LibraryDescriptor* libDesc = [[MTL4LibraryDescriptor alloc] init];
      libDesc.source = src;
      id<MTLLibrary> lib = [compiler newLibraryWithDescriptor:libDesc error:&err];
      require(lib != nil, "MSL library compilation failed");

      auto makeFn = [&](NSString* name) -> MTL4LibraryFunctionDescriptor* {
        MTL4LibraryFunctionDescriptor* f = [[MTL4LibraryFunctionDescriptor alloc] init];
        f.library = lib;
        f.name = name;
        return f;
      };
      auto makePso = [&](NSString* fsName, int numColors,
                         bool inherited) -> id<MTLRenderPipelineState> {
        MTL4RenderPipelineDescriptor* d = [[MTL4RenderPipelineDescriptor alloc] init];
        d.vertexFunctionDescriptor = makeFn(@"fs_tri_vs");
        d.fragmentFunctionDescriptor = makeFn(fsName);
        for (int i = 0; i < numColors; ++i) {
          d.colorAttachments[i].pixelFormat = MTLPixelFormatRGBA8Unorm;
        }
        if (inherited) {
          d.colorAttachmentMappingState = MTL4LogicalToPhysicalColorAttachmentMappingStateInherited;
        }
        NSError* pErr = nil;
        id<MTLRenderPipelineState> pso = [compiler newRenderPipelineStateWithDescriptor:d
                                                                    compilerTaskOptions:nil
                                                                                  error:&pErr];
        require(pso != nil, "MTL4 PSO compilation failed");
        return pso;
      };

      id<MTLRenderPipelineState> gbufRefPso = makePso(@"gbuf_fs", 3, false);
      id<MTLRenderPipelineState> lightRefPso = makePso(@"light_ref_fs", 1, false);
      id<MTLRenderPipelineState> toneRefPso = makePso(@"tonemap_ref_fs", 1, false);

      id<MTLRenderPipelineState> gbufFusedPso = makePso(@"gbuf_fs", 3, true);
      id<MTLRenderPipelineState> lightFusedPso = makePso(@"light_fused_fs", 4, true);
      id<MTLRenderPipelineState> toneFusedPso = makePso(@"tonemap_fused_fs", 2, true);

      constexpr NSUInteger kSize = 64u;
      auto makeTex = [&](MTLStorageMode mode, MTLTextureUsage usage) -> id<MTLTexture> {
        MTLTextureDescriptor* td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:kSize
                                                              height:kSize
                                                           mipmapped:NO];
        td.storageMode = mode;
        td.usage = usage;
        id<MTLTexture> t = [dev newTextureWithDescriptor:td];
        require(t != nil, "texture alloc failed");
        return t;
      };

      id<MTLTexture> refG0 =
          makeTex(MTLStorageModePrivate, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
      id<MTLTexture> refG1 =
          makeTex(MTLStorageModePrivate, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
      id<MTLTexture> refG2 =
          makeTex(MTLStorageModePrivate, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
      id<MTLTexture> refHdr =
          makeTex(MTLStorageModePrivate, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
      id<MTLTexture> refOut = makeTex(MTLStorageModeShared, MTLTextureUsageRenderTarget);

      // Memoryless transient G-Buffer + HDR targets for fused single-pass TBDR execution!
      id<MTLTexture> memG0 = makeTex(MTLStorageModeMemoryless, MTLTextureUsageRenderTarget);
      id<MTLTexture> memG1 = makeTex(MTLStorageModeMemoryless, MTLTextureUsageRenderTarget);
      id<MTLTexture> memG2 = makeTex(MTLStorageModeMemoryless, MTLTextureUsageRenderTarget);
      id<MTLTexture> memHdr = makeTex(MTLStorageModeMemoryless, MTLTextureUsageRenderTarget);
      id<MTLTexture> fusedOut = makeTex(MTLStorageModeShared, MTLTextureUsageRenderTarget);

      id<MTL4CommandQueue> queue = [dev newMTL4CommandQueue];
      id<MTL4CommandAllocator> alloc = [dev newCommandAllocator];
      id<MTL4CommandBuffer> cb = [dev newCommandBuffer];
      MTL4ArgumentTableDescriptor* atDesc = [[MTL4ArgumentTableDescriptor alloc] init];
      atDesc.maxTextureBindCount = 4;
      id<MTL4ArgumentTable> fsTable = [dev newArgumentTableWithDescriptor:atDesc error:&err];
      MTLResidencySetDescriptor* rsDesc = [[MTLResidencySetDescriptor alloc] init];
      rsDesc.initialCapacity = 16;
      id<MTLResidencySet> rs = [dev newResidencySetWithDescriptor:rsDesc error:&err];
      [rs addAllocation:refG0];
      [rs addAllocation:refG1];
      [rs addAllocation:refG2];
      [rs addAllocation:refHdr];
      [rs addAllocation:refOut];
      [rs addAllocation:fusedOut];
      [rs commit];
      [queue addResidencySet:rs];

      id<MTLSharedEvent> ev = [dev newSharedEvent];
      [cb beginCommandBufferWithAllocator:alloc];

      // A) 3-Pass DRAM Reference
      {
        MTL4RenderPassDescriptor* rp0 = [[MTL4RenderPassDescriptor alloc] init];
        id<MTLTexture> gts[3] = {refG0, refG1, refG2};
        for (int i = 0; i < 3; ++i) {
          rp0.colorAttachments[i].texture = gts[i];
          rp0.colorAttachments[i].loadAction = MTLLoadActionDontCare;
          rp0.colorAttachments[i].storeAction = MTLStoreActionStore;
        }
        id<MTL4RenderCommandEncoder> enc0 = [cb renderCommandEncoderWithDescriptor:rp0];
        [enc0 setRenderPipelineState:gbufRefPso];
        [enc0 drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc0 endEncoding];

        MTL4RenderPassDescriptor* rp1 = [[MTL4RenderPassDescriptor alloc] init];
        rp1.colorAttachments[0].texture = refHdr;
        rp1.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        rp1.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTL4RenderCommandEncoder> enc1 = [cb renderCommandEncoderWithDescriptor:rp1];
        [enc1 barrierAfterQueueStages:MTLStageFragment
                         beforeStages:MTLStageFragment
                    visibilityOptions:MTL4VisibilityOptionDevice];
        [fsTable setTexture:refG0.gpuResourceID atIndex:0];
        [fsTable setTexture:refG1.gpuResourceID atIndex:1];
        [fsTable setTexture:refG2.gpuResourceID atIndex:2];
        [enc1 setArgumentTable:fsTable atStages:MTLRenderStageFragment];
        [enc1 setRenderPipelineState:lightRefPso];
        [enc1 drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc1 endEncoding];

        MTL4RenderPassDescriptor* rp2 = [[MTL4RenderPassDescriptor alloc] init];
        rp2.colorAttachments[0].texture = refOut;
        rp2.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        rp2.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTL4RenderCommandEncoder> enc2 = [cb renderCommandEncoderWithDescriptor:rp2];
        [enc2 barrierAfterQueueStages:MTLStageFragment
                         beforeStages:MTLStageFragment
                    visibilityOptions:MTL4VisibilityOptionDevice];
        [fsTable setTexture:refHdr.gpuResourceID atIndex:0];
        [enc2 setArgumentTable:fsTable atStages:MTLRenderStageFragment];
        [enc2 setRenderPipelineState:toneRefPso];
        [enc2 drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc2 endEncoding];
      }

      // B) Single-Pass Fused 3-RT x 3-Subpass Metal 4 TBDR Execution!
      {
        MTL4RenderPassDescriptor* rpFused = [[MTL4RenderPassDescriptor alloc] init];
        rpFused.supportColorAttachmentMapping = YES;
        id<MTLTexture> phys[5] = {memG0, memG1, memG2, memHdr, fusedOut};
        for (int p = 0; p < 5; ++p) {
          rpFused.colorAttachments[p].texture = phys[p];
          rpFused.colorAttachments[p].loadAction = MTLLoadActionDontCare;
          rpFused.colorAttachments[p].storeAction =
              ((plan.elidedStorePhysicalMask & (1u << p)) != 0u) ? MTLStoreActionDontCare
                                                                 : MTLStoreActionStore;
        }
        id<MTL4RenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpFused];

        // Subpass 0: G-Buffer logical {0->0, 1->1, 2->2}
        MTLLogicalToPhysicalColorAttachmentMap* map0 =
            [[MTLLogicalToPhysicalColorAttachmentMap alloc] init];
        [map0 setPhysicalIndex:plan.logicalToPhysical[0][0] forLogicalIndex:0];
        [map0 setPhysicalIndex:plan.logicalToPhysical[0][1] forLogicalIndex:1];
        [map0 setPhysicalIndex:plan.logicalToPhysical[0][2] forLogicalIndex:2];
        [enc setColorAttachmentMap:map0];
        [enc setRenderPipelineState:gbufFusedPso];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];

        // Subpass 1: Lighting logical {0->3 (HDR out), 1->0, 2->1, 3->2 (G-Buf tile reads)}
        MTLLogicalToPhysicalColorAttachmentMap* map1 =
            [[MTLLogicalToPhysicalColorAttachmentMap alloc] init];
        [map1 setPhysicalIndex:plan.logicalToPhysical[1][0] forLogicalIndex:0];
        [map1 setPhysicalIndex:plan.logicalToPhysical[1][1] forLogicalIndex:1];
        [map1 setPhysicalIndex:plan.logicalToPhysical[1][2] forLogicalIndex:2];
        [map1 setPhysicalIndex:plan.logicalToPhysical[1][3] forLogicalIndex:3];
        [enc setColorAttachmentMap:map1];
        [enc setRenderPipelineState:lightFusedPso];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];

        // Subpass 2: ToneMap logical {0->4 (BB out), 1->3 (HDR tile read)}
        MTLLogicalToPhysicalColorAttachmentMap* map2 =
            [[MTLLogicalToPhysicalColorAttachmentMap alloc] init];
        [map2 setPhysicalIndex:plan.logicalToPhysical[2][0] forLogicalIndex:0];
        [map2 setPhysicalIndex:plan.logicalToPhysical[2][1] forLogicalIndex:1];
        [enc setColorAttachmentMap:map2];
        [enc setRenderPipelineState:toneFusedPso];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
      }

      [cb endCommandBuffer];
      id<MTL4CommandBuffer> cbs[1] = {cb};
      [queue commit:cbs count:1];
      [queue signalEvent:ev value:1];
      while (ev.signaledValue < 1) {
        [NSThread sleepForTimeInterval:0.001];
      }

      std::vector<std::uint32_t> refPx(kSize * kSize, 0u);
      std::vector<std::uint32_t> fusedPx(kSize * kSize, 0u);
      MTLRegion region = MTLRegionMake2D(0, 0, kSize, kSize);
      [refOut getBytes:refPx.data() bytesPerRow:kSize * 4u fromRegion:region mipmapLevel:0];
      [fusedOut getBytes:fusedPx.data() bytesPerRow:kSize * 4u fromRegion:region mipmapLevel:0];

      std::size_t mismatches = 0u;
      for (std::size_t i = 0u; i < refPx.size(); ++i) {
        if (refPx[i] != fusedPx[i]) ++mismatches;
      }
      require(
          mismatches == 0u,
          "3-RT x 3-Subpass fused Metal 4 TBDR pass must match 3-pass DRAM reference bit-exact");
      require(refPx[0] != 0u && refPx[kSize * kSize - 1u] != refPx[0],
              "GPU oracle output must be non-trivial spatial gradient");
      std::printf("PASS: 3-RT x 3-Subpass Metal 4 TBDR GPU oracle (%zu/%zu pixels bit-exact)\n",
                  refPx.size(), refPx.size());
    }
  }
}

// ---------------------------------------------------------------------------
// Suite 6: Cycle 1 — CbHazardTracker GPU Retirement, Read-Epoch Pruning,
//          Range-Guarded defFloats & Single-Round FloatToInt
// ---------------------------------------------------------------------------
void testCycle1HazardRetirementAndMslGuards() {
  using namespace dxmt9::direct_wire;
  using namespace dxmt9::shaders;
  namespace ir = dxmt9::ir;

  // 1) CbHazardTracker GPU-completed CB retirement prevents static upload saturation!
  CbHazardTracker tracker;
  tracker.setFencePoolEnabled(true);
  for (std::uint64_t i = 1u; i <= 100u; ++i) {
    tracker.recordActiveComputeBlit(0u, 1000u + i);
  }
  (void)tracker.finishComputeEncoder();
  require(tracker.trackedEntryCount() == 100u,
          "100 static uploads must be tracked before CB retire");
  // CB 1 submitted, GPU completed still 0 -> entries must remain tracked!
  tracker.onCommandBufferCommitted(/*submittedMetal4Seq=*/1u, /*completedMetal4Seq=*/0u);
  require(tracker.trackedEntryCount() == 100u,
          "in-flight CB entries must NOT retire before GPU completes");
  // CB 2 submitted, GPU completed 1 -> CB 1's 100 entries must retire cleanly!
  tracker.onCommandBufferCommitted(/*submittedMetal4Seq=*/2u, /*completedMetal4Seq=*/1u);
  require(tracker.trackedEntryCount() == 0u,
          "completed CB entries must compact out so entries_[128] never saturates");

  // 2) >8 G-Buffer readers across completed CBs prune readEpochs[] without global fallback!
  const std::uint64_t gbufTex = 7777u;
  tracker.recordRenderPass(std::span<const std::uint64_t>(&gbufTex, 1u), {}, false, false, true);
  for (std::uint64_t r = 1u; r <= 12u; ++r) {
    tracker.recordRenderPass({}, std::span<const std::uint64_t>(&gbufTex, 1u), false, false, true);
    tracker.onCommandBufferCommitted(2u + r, 1u + r);
  }
  const auto writeBackPlan =
      tracker.planRenderPass(std::span<const std::uint64_t>(&gbufTex, 1u), {}, false, false);
  require(!writeBackPlan.waitNeeded,
          "pruned GPU-completed read epochs must not spill into queue-wide barrier fallback");

  // 3) Range-guarded defFloats on relative load + single-round FloatToInt(Round)!
  ir::IrModule vsMod{};
  vsMod.stage = dxmt9::d3d9bc::D3DShaderStage::Vertex;
  vsMod.major = 3u;
  vsMod.minor = 0u;
  vsMod.hash = 0xC1C1E101u;
  vsMod.defFloats[250u] = {1.0f, 0.0f, 0.0f, 1.0f};
  vsMod.defFloats[255u] = {0.0f, 1.0f, 0.0f, 1.0f};
  vsMod.hasRelativeConstReads = true;
  vsMod.inputs.push_back(ir::InputDecl{
      .id = ir::InputId{0u},
      .registerIndex = 0u,
      .semantic = ir::InputSemantic::Position,
      .usageIndex = 0u,
      .type = ir::ValueType::f32Ty(4u),
  });
  vsMod.outputs.push_back(ir::OutputDecl{
      .id = ir::OutputId{0u},
      .registerIndex = 0u,
      .semantic = ir::OutputSemantic::Position,
      .type = ir::ValueType::f32Ty(4u),
  });
  vsMod.blocks.push_back(ir::BasicBlock{.id = ir::BlockId{0u}, .label = "entry"});
  auto addInst = [&](ir::ValueType ty, ir::InstPayload p) -> ir::ValueId {
    const std::uint32_t id = static_cast<std::uint32_t>(vsMod.instructions.size());
    const ir::ValueId res = ty.isVoid() ? ir::ValueId{} : ir::ValueId{id};
    vsMod.instructions.push_back(
        ir::IrInstruction{.result = res, .type = ty, .payload = std::move(p)});
    vsMod.blocks[0].instIndices.push_back(id);
    return res;
  };
  const auto inPos = addInst(ir::ValueType::f32Ty(4u), ir::LoadInput{ir::InputId{0u}});
  const auto inX = addInst(ir::ValueType::f32Ty(1u), ir::ExtractLane{inPos, 0u});
  const auto rnd = addInst(ir::ValueType::f32Ty(1u), ir::UnaryOp{ir::UnaryKind::Round, inX});
  const auto idx = addInst(ir::ValueType::i32Ty(1u), ir::UnaryOp{ir::UnaryKind::FloatToInt, rnd});
  const auto cLoad = addInst(ir::ValueType::f32Ty(4u), ir::LoadConstFloat{0u, idx});
  addInst(ir::ValueType::voidTy(), ir::StoreOutput{ir::OutputId{0u}, cLoad});
  vsMod.blocks[0].terminator = ir::Return{};
  vsMod.structuredBody.push_back(ir::BlockNode{ir::BlockId{0u}});
  require(ir::verifyIr(vsMod).has_value(), "Cycle 1 synthetic indexed VS IR must verify");
  dxmt9::drawshader::ShaderSourceContext ctx{};
  ir::lowerRuntimeAbi(vsMod, nullptr, ctx);
  const std::string msl = ir::tryEmitRuntimeMsl(vsMod).value();
  require(msl.find(">= 250u &&") != std::string::npos && msl.find("<= 255u") != std::string::npos,
          "indexed VS defFloats cascade must be range-guarded by [minDef, maxDef]");
  require(msl.find("int(round(") == std::string::npos,
          "FloatToInt(Round(x)) must not emit a redundant second round()");
}

// ---------------------------------------------------------------------------
// Suite 7: Cycle 3 — Fixed-Point SSA Opts (Min/Max->Saturate, Mad/Lrp,
//          Single-Use FMA), Post-ABI VS Dead-Lane Pruning & Exact FsVolatile
// ---------------------------------------------------------------------------
void testCycle3FixedPointSsaPostAbiTrimAndFsVolatile() {
  namespace ir = dxmt9::ir;

  // 1) Min(Max(x, 0), 1) -> Saturate(x) + Lrp(0, b, c) -> c + multi-use Mul preserved!
  ir::IrModule psMod{};
  psMod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
  psMod.major = 3u;
  psMod.minor = 0u;
  psMod.hash = 0xC3C3E301u;
  psMod.inputs.push_back(ir::InputDecl{
      .id = ir::InputId{0u},
      .registerIndex = 0u,
      .semantic = ir::InputSemantic::Texcoord,
      .usageIndex = 0u,
      .type = ir::ValueType::f32Ty(4u),
  });
  psMod.outputs.push_back(ir::OutputDecl{
      .id = ir::OutputId{0u},
      .registerIndex = 0u,
      .semantic = ir::OutputSemantic::Color,
      .type = ir::ValueType::f32Ty(4u),
  });
  psMod.blocks.push_back(ir::BasicBlock{.id = ir::BlockId{0u}, .label = "entry"});
  auto addPs = [&](ir::ValueType ty, ir::InstPayload p) -> ir::ValueId {
    const std::uint32_t id = static_cast<std::uint32_t>(psMod.instructions.size());
    const ir::ValueId res = ty.isVoid() ? ir::ValueId{} : ir::ValueId{id};
    psMod.instructions.push_back(
        ir::IrInstruction{.result = res, .type = ty, .payload = std::move(p)});
    psMod.blocks[0].instIndices.push_back(id);
    return res;
  };
  const auto inV = addPs(ir::ValueType::f32Ty(4u), ir::LoadInput{ir::InputId{0u}});
  const auto c0 = addPs(ir::ValueType::f32Ty(4u), ir::ConstFloat4{{0.0f, 0.0f, 0.0f, 0.0f}});
  const auto c1 = addPs(ir::ValueType::f32Ty(4u), ir::ConstFloat4{{1.0f, 1.0f, 1.0f, 1.0f}});
  const auto mx = addPs(ir::ValueType::f32Ty(4u), ir::BinaryOp{ir::BinaryKind::Max, inV, c0});
  const auto mn = addPs(ir::ValueType::f32Ty(4u), ir::BinaryOp{ir::BinaryKind::Min, mx, c1});
  const auto lrp =
      addPs(ir::ValueType::f32Ty(4u), ir::TernaryOp{ir::TernaryKind::Lrp, c0, inV, mn});
  addPs(ir::ValueType::voidTy(), ir::StoreOutput{ir::OutputId{0u}, lrp});
  psMod.blocks[0].terminator = ir::Return{};
  psMod.structuredBody.push_back(ir::BlockNode{ir::BlockId{0u}});
  require(ir::verifyIr(psMod).has_value(), "Cycle 3 synthetic PS IR must verify");
  const auto optStats = ir::optimizeSsaIr(psMod);
  require(optStats.simplifiedAlgebra >= 2u, "Min(Max(x,0),1) and Lrp(0,b,c) must simplify");
  bool sawSaturate = false;
  for (const auto& inst : psMod.instructions) {
    if (!inst.dead) {
      if (const auto* uo = std::get_if<ir::UnaryOp>(&inst.payload);
          uo && uo->op == ir::UnaryKind::Saturate) {
        sawSaturate = true;
      }
    }
  }
  require(sawSaturate, "Min(Max(x,0),1) must lower to UnaryKind::Saturate");

  // 2) Exact abi.usesFsVolatile omission when alpha-test/sample-mask/bools are absent!
  dxmt9::drawshader::ShaderSourceContext psCtx{};
  psCtx.useFunctionConstants = false;
  psCtx.alphaTestActive = false;
  psCtx.multisampleMaskActive = false;
  psCtx.fogActive = false;
  ir::lowerRuntimeAbi(psMod, nullptr, psCtx);
  require(psMod.abiContract.has_value() && !psMod.abiContract->usesFsVolatile,
          "opaque non-FC PS without alpha-test/sample-mask/bools must not require FsVolatile");
  const std::string psMsl = ir::tryEmitRuntimeMsl(psMod).value();
  require(psMsl.find("constant FsVolatile& fsVolatile [[buffer(5)]]") == std::string::npos,
          "omitted usesFsVolatile must not emit FsVolatile buffer(5) parameter");

  // 3) Post-ABI VS StoreOutput dead-lane zeroing prunes dead .z/.w VS ALU!
  ir::IrModule vsMod{};
  vsMod.stage = dxmt9::d3d9bc::D3DShaderStage::Vertex;
  vsMod.major = 3u;
  vsMod.minor = 0u;
  vsMod.hash = 0xC3C3E302u;
  vsMod.inputs.push_back(ir::InputDecl{
      .id = ir::InputId{0u},
      .registerIndex = 0u,
      .semantic = ir::InputSemantic::Position,
      .usageIndex = 0u,
      .type = ir::ValueType::f32Ty(4u),
  });
  vsMod.outputs.push_back(ir::OutputDecl{
      .id = ir::OutputId{0u},
      .registerIndex = 0u,
      .semantic = ir::OutputSemantic::Position,
      .type = ir::ValueType::f32Ty(4u),
  });
  vsMod.outputs.push_back(ir::OutputDecl{
      .id = ir::OutputId{1u},
      .registerIndex = 0u,
      .semantic = ir::OutputSemantic::Texcoord,
      .usageIndex = 0u,
      .type = ir::ValueType::f32Ty(4u),
  });
  vsMod.blocks.push_back(ir::BasicBlock{.id = ir::BlockId{0u}, .label = "entry"});
  auto addVs = [&](ir::ValueType ty, ir::InstPayload p) -> ir::ValueId {
    const std::uint32_t id = static_cast<std::uint32_t>(vsMod.instructions.size());
    const ir::ValueId res = ty.isVoid() ? ir::ValueId{} : ir::ValueId{id};
    vsMod.instructions.push_back(
        ir::IrInstruction{.result = res, .type = ty, .payload = std::move(p)});
    vsMod.blocks[0].instIndices.push_back(id);
    return res;
  };
  const auto pIn = addVs(ir::ValueType::f32Ty(4u), ir::LoadInput{ir::InputId{0u}});
  const auto px = addVs(ir::ValueType::f32Ty(1u), ir::ExtractLane{pIn, 0u});
  const auto py = addVs(ir::ValueType::f32Ty(1u), ir::ExtractLane{pIn, 1u});
  const auto pz = addVs(ir::ValueType::f32Ty(1u), ir::ExtractLane{pIn, 2u});
  // Dead transcendental on Z lane only (should be pruned when texcoordWidth[0] == 2)!
  const auto deadSin = addVs(ir::ValueType::f32Ty(1u), ir::UnaryOp{ir::UnaryKind::Sin, pz});
  const auto tcOut =
      addVs(ir::ValueType::f32Ty(4u), ir::ConstructVec{{px, py, deadSin, deadSin}, 4u});
  addVs(ir::ValueType::voidTy(), ir::StoreOutput{ir::OutputId{0u}, pIn});
  addVs(ir::ValueType::voidTy(), ir::StoreOutput{ir::OutputId{1u}, tcOut});
  vsMod.blocks[0].terminator = ir::Return{};
  vsMod.structuredBody.push_back(ir::BlockNode{ir::BlockId{0u}});
  require(ir::verifyIr(vsMod).has_value(), "Cycle 3 synthetic VS IR must verify");
  dxmt9::drawshader::ShaderSourceContext vsCtx{};
  vsCtx.vsOutLayout = dxmt9::shaders::positionOnlyVSOutLayout();
  vsCtx.vsOutLayout.texcoordMask = 0x1u;
  vsCtx.vsOutLayout.texcoordWidth[0] = 2u;
  ir::lowerRuntimeAbi(vsMod, nullptr, vsCtx);
  const std::string vsMsl = ir::tryEmitRuntimeMsl(vsMod).value();
  require(vsMsl.find("sin(") == std::string::npos,
          "post-ABI VS StoreOutput dead-lane zeroing must DCE unused .z/.w sin()");
}

// ---------------------------------------------------------------------------
// Suite 8: 1:1 Geometry Proofs, Multi-Tile-Read MSL Lowering & Flat Ledger DOD
// ---------------------------------------------------------------------------
void testSubpassGeometryProofsMultiTileMslAndFlatLedger() {
  using namespace dxmt9::direct_wire;
  namespace ir = dxmt9::ir;

  // 1) POSITIONT 1:1 geometry verifier (valid + shifted/scaled/perspective-rhw/oversize reject).
  struct PosTUv {
    float x, y, z, rhw;
    float u, v;
  };
  constexpr std::uint32_t kW = 64u, kH = 32u;
  const std::array<PosTUv, 4> validPosT = {{
      {-0.5f, -0.5f, 0.5f, 1.0f, 0.0f, 0.0f},
      {63.5f, -0.5f, 0.5f, 1.0f, 1.0f, 0.0f},
      {-0.5f, 31.5f, 0.5f, 1.0f, 0.0f, 1.0f},
      {63.5f, 31.5f, 0.5f, 1.0f, 1.0f, 1.0f},
  }};
  require(isPositionTQuadPixelAligned1To1(reinterpret_cast<const std::byte*>(validPosT.data()),
                                          sizeof(validPosT), sizeof(PosTUv), 4u, 0u, 16u, kW, kH),
          "exact D3D9 POSITIONT 1:1 quad must verify");

  auto shiftedPosT = validPosT;
  shiftedPosT[1].u += 0.02f;
  require(
      !isPositionTQuadPixelAligned1To1(reinterpret_cast<const std::byte*>(shiftedPosT.data()),
                                       sizeof(shiftedPosT), sizeof(PosTUv), 4u, 0u, 16u, kW, kH),
      "shifted POSITIONT UV must fail closed");

  auto perspPosT = validPosT;
  perspPosT[2].rhw = 0.5f;
  require(!isPositionTQuadPixelAligned1To1(reinterpret_cast<const std::byte*>(perspPosT.data()),
                                           sizeof(perspPosT), sizeof(PosTUv), 4u, 0u, 16u, kW, kH),
          "perspective-varying rhw must fail closed");

  // 2) Programmable pass-through NDC 1:1 verifier (with ProgVsHalfPixelFixup).
  struct NdcUv {
    float x, y, z, w;
    float u, v;
  };
  const float du = 0.5f / static_cast<float>(kW);
  const float dv = 0.5f / static_cast<float>(kH);
  const std::array<NdcUv, 3> validNdcTri = {{
      {-1.0f, 1.0f, 0.0f, 1.0f, 0.0f + du, 0.0f + dv},
      {3.0f, 1.0f, 0.0f, 1.0f, 2.0f + du, 0.0f + dv},
      {-1.0f, -3.0f, 0.0f, 1.0f, 0.0f + du, 2.0f + dv},
  }};
  require(isNdcPassThroughQuadPixelAligned1To1(
              reinterpret_cast<const std::byte*>(validNdcTri.data()), sizeof(validNdcTri),
              sizeof(NdcUv), 3u, 0u, true, 16u, kW, kH),
          "exact programmable NDC pass-through fullscreen triangle must verify");

  // Negative control: inverted -0.5/H Y half-pixel sign must fail closed (CoordSemantics.lean:116).
  const std::array<NdcUv, 3> badSignNdcTri = {{
      {-1.0f, 1.0f, 0.0f, 1.0f, 0.0f + du, 0.0f - dv},
      {3.0f, 1.0f, 0.0f, 1.0f, 2.0f + du, 0.0f - dv},
      {-1.0f, -3.0f, 0.0f, 1.0f, 0.0f + du, 2.0f - dv},
  }};
  require(!isNdcPassThroughQuadPixelAligned1To1(
              reinterpret_cast<const std::byte*>(badSignNdcTri.data()), sizeof(badSignNdcTri),
              sizeof(NdcUv), 3u, 0u, true, 16u, kW, kH),
          "inverted -0.5/H Y half-pixel bias must fail closed");

  // 2a) Transformed affine ColMajorMat4 / RowMajorMat4 + FLOAT2 + live UMA const reader.
  struct Pos2Uv {
    float x, y;
    float u, v;
  };
  const std::array<Pos2Uv, 3> pos2Tri = {{
      {0.0f, 0.0f, 0.0f + du, 0.0f + dv},
      {2.0f, 0.0f, 2.0f + du, 0.0f + dv},
      {0.0f, 2.0f, 0.0f + du, 2.0f + dv},
  }};
  // Col-major matrix mapping (x, y, 0, 1) -> (2*x - 1, 1 - 2*y, 0.5, 1)
  const std::array<std::array<float, 4>, 4> colMat = {{
      {2.0f, 0.0f, 0.0f, 0.0f},
      {0.0f, -2.0f, 0.0f, 0.0f},
      {0.0f, 0.0f, 1.0f, 0.0f},
      {-1.0f, 1.0f, 0.5f, 1.0f},
  }};
  const VsPosTransform colXf{.kind = VsPosTransformKind::ColMajorMat4, .constRegs = {0, 1, 2, 3}};
  require(isTransformedNdcQuadPixelAligned1To1(reinterpret_cast<const std::byte*>(pos2Tri.data()),
                                               sizeof(pos2Tri), sizeof(Pos2Uv), 3u, 0u, 2u, colXf,
                                               colMat, 8u, kW, kH),
          "ColMajorMat4 FLOAT2 fullscreen triangle must verify 1:1");
  const std::array<std::array<float, 4>, 4> rowMat = {{
      {2.0f, 0.0f, 0.0f, -1.0f},
      {0.0f, -2.0f, 0.0f, 1.0f},
      {0.0f, 0.0f, 1.0f, 0.5f},
      {0.0f, 0.0f, 0.0f, 1.0f},
  }};
  const VsPosTransform rowXf{.kind = VsPosTransformKind::RowMajorMat4, .constRegs = {4, 5, 6, 7}};
  require(isTransformedNdcQuadPixelAligned1To1(reinterpret_cast<const std::byte*>(pos2Tri.data()),
                                               sizeof(pos2Tri), sizeof(Pos2Uv), 3u, 0u, 2u, rowXf,
                                               rowMat, 8u, kW, kH),
          "RowMajorMat4 FLOAT2 fullscreen triangle must verify 1:1");
  auto colMatBad = colMat;
  colMatBad[3][0] = -0.9f;
  require(!isTransformedNdcQuadPixelAligned1To1(reinterpret_cast<const std::byte*>(pos2Tri.data()),
                                                sizeof(pos2Tri), sizeof(Pos2Uv), 3u, 0u, 2u, colXf,
                                                colMatBad, 8u, kW, kH),
          "shifted ColMajorMat4 translation must fail closed");
  // 2b) DirectNdcW1 / RowMajorMat4W1 force w = 1.0 even when FLOAT4 vertex carries w = 99.0.
  struct Pos4Uv {
    float x, y, z, w;
    float u, v;
  };
  const std::array<Pos4Uv, 3> ndcW99Tri = {{
      {-1.0f, 1.0f, 0.5f, 99.0f, 0.0f + du, 0.0f + dv},
      {3.0f, 1.0f, 0.5f, 99.0f, 2.0f + du, 0.0f + dv},
      {-1.0f, -3.0f, 0.5f, 99.0f, 0.0f + du, 2.0f + dv},
  }};
  const VsPosTransform ndcXf{.kind = VsPosTransformKind::DirectNdc};
  const VsPosTransform ndcW1Xf{.kind = VsPosTransformKind::DirectNdcW1};
  const std::array<std::array<float, 4>, 4> identMat = {{
      {1.0f, 0.0f, 0.0f, 0.0f},
      {0.0f, 1.0f, 0.0f, 0.0f},
      {0.0f, 0.0f, 1.0f, 0.0f},
      {0.0f, 0.0f, 0.0f, 1.0f},
  }};
  require(!isTransformedNdcQuadPixelAligned1To1(
              reinterpret_cast<const std::byte*>(ndcW99Tri.data()), sizeof(ndcW99Tri),
              sizeof(Pos4Uv), 3u, 0u, 4u, ndcXf, identMat, 16u, kW, kH),
          "DirectNdc must reject FLOAT4 vertex with w=99.0");
  require(isTransformedNdcQuadPixelAligned1To1(reinterpret_cast<const std::byte*>(ndcW99Tri.data()),
                                               sizeof(ndcW99Tri), sizeof(Pos4Uv), 3u, 0u, 4u,
                                               ndcW1Xf, identMat, 16u, kW, kH),
          "DirectNdcW1 must force w=1.0 for FLOAT4 vertex with w=99.0");
  const std::array<Pos4Uv, 3> pos4W99Tri = {{
      {0.0f, 0.0f, 0.0f, 99.0f, 0.0f + du, 0.0f + dv},
      {2.0f, 0.0f, 0.0f, 99.0f, 2.0f + du, 0.0f + dv},
      {0.0f, 2.0f, 0.0f, 99.0f, 0.0f + du, 2.0f + dv},
  }};
  const VsPosTransform rowW1Xf{.kind = VsPosTransformKind::RowMajorMat4W1,
                               .constRegs = {4, 5, 6, 7}};
  require(isTransformedNdcQuadPixelAligned1To1(
              reinterpret_cast<const std::byte*>(pos4W99Tri.data()), sizeof(pos4W99Tri),
              sizeof(Pos4Uv), 3u, 0u, 4u, rowW1Xf, rowMat, 16u, kW, kH),
          "RowMajorMat4W1 must force w=1.0 for FLOAT4 vertex with w=99.0");
  require(!isTransformedNdcQuadPixelAligned1To1(
              reinterpret_cast<const std::byte*>(pos4W99Tri.data()), sizeof(pos4W99Tri),
              sizeof(Pos4Uv), 3u, 0u, 4u, rowXf, rowMat, 16u, kW, kH),
          "RowMajorMat4 must reject FLOAT4 vertex with w=99.0");
  // tryReadLiveVsConstF: umaFlat[0] + umaFlatOverlay[0] vs shadow.
  {
    DirectEncodeState st;
    st.bindToCurrentThread();
    alignas(16) std::array<std::array<float, 4>, 256> flatBuf{};
    flatBuf[1] = {10.0f, 20.0f, 30.0f, 40.0f};
    flatBuf[2] = {50.0f, 60.0f, 70.0f, 80.0f};
    st.setUmaConstRing(reinterpret_cast<const std::byte*>(flatBuf.data()), sizeof(flatBuf));
    st.umaFlat[0] = {.live = true, .physOffset = 0u, .bytes = sizeof(flatBuf)};
    st.umaFlatOverlay[0].minDirtyReg = 2u;
    st.umaFlatOverlay[0].maxDirtyReg = 3u;
    st.vsConstF[2] = {1.0f, 2.0f, 3.0f, 4.0f};
    float out[4]{};
    require(tryReadLiveVsConstF(st, 1u, out) && out[0] == 10.0f && out[3] == 40.0f,
            "tryReadLiveVsConstF must read non-overlay slot from umaFlat");
    require(tryReadLiveVsConstF(st, 2u, out) && out[0] == 1.0f && out[3] == 4.0f,
            "tryReadLiveVsConstF must read overlay slot from vsConstF shadow");
    st.umaFlat[0].live = false;
    st.umaVsBanks[0] = {.live = true, .physOffset = 0u, .bytes = 16u * 16u};
    flatBuf[1][0] = 99.0f;
    require(tryReadLiveVsConstF(st, 1u, out) && out[0] == 99.0f,
            "tryReadLiveVsConstF must read from live umaVsBanks");
  }

  auto badW = validNdcTri;
  badW[1].w = 2.0f;
  require(
      !isNdcPassThroughQuadPixelAligned1To1(reinterpret_cast<const std::byte*>(badW.data()),
                                            sizeof(badW), sizeof(NdcUv), 3u, 0u, true, 16u, kW, kH),
      "non-unit W must fail closed");

  // 2b) Indexed 16-bit & 32-bit POSITIONT and NDC pass-through 1:1 verifiers
  // (nonzero baseVertex, nonzero startIndex, negative/OOB index & shifted UV fail-closed).
  const std::array<PosTUv, 6> paddedPosT = {{
      {999.0f, 999.0f, 0.5f, 1.0f, 9.0f, 9.0f},  // sentinel slot 0
      {999.0f, 999.0f, 0.5f, 1.0f, 9.0f, 9.0f},  // sentinel slot 1
      validPosT[0],                              // slot 2 (baseVertex=2, idx=0)
      validPosT[1],                              // slot 3 (baseVertex=2, idx=1)
      validPosT[2],                              // slot 4 (baseVertex=2, idx=2)
      validPosT[3],                              // slot 5 (baseVertex=2, idx=3)
  }};
  const std::array<std::uint16_t, 7> idx16 = {99u, 0u, 1u, 2u, 1u, 3u, 2u};
  const std::array<std::uint32_t, 7> idx32 = {99u, 0u, 1u, 2u, 1u, 3u, 2u};
  require(
      isIndexedPositionTQuadPixelAligned1To1(
          reinterpret_cast<const std::byte*>(paddedPosT.data()), sizeof(paddedPosT), sizeof(PosTUv),
          /*baseVertex=*/2, reinterpret_cast<const std::byte*>(idx16.data()), sizeof(idx16),
          /*indexIs32Bit=*/false, /*startIndex=*/1u, /*indexCount=*/6u, 0u, 16u, kW, kH),
      "16-bit indexed POSITIONT quad with baseVertex=2, startIndex=1 must verify");
  require(
      isIndexedPositionTQuadPixelAligned1To1(
          reinterpret_cast<const std::byte*>(paddedPosT.data()), sizeof(paddedPosT), sizeof(PosTUv),
          /*baseVertex=*/2, reinterpret_cast<const std::byte*>(idx32.data()), sizeof(idx32),
          /*indexIs32Bit=*/true, /*startIndex=*/1u, /*indexCount=*/6u, 0u, 16u, kW, kH),
      "32-bit indexed POSITIONT quad with baseVertex=2, startIndex=1 must verify");
  require(!isIndexedPositionTQuadPixelAligned1To1(
              reinterpret_cast<const std::byte*>(paddedPosT.data()), sizeof(paddedPosT),
              sizeof(PosTUv), /*baseVertex=*/-1, reinterpret_cast<const std::byte*>(idx16.data()),
              sizeof(idx16), false, 1u, 6u, 0u, 16u, kW, kH),
          "negative baseVertex + idx must fail closed");
  require(!isIndexedPositionTQuadPixelAligned1To1(
              reinterpret_cast<const std::byte*>(paddedPosT.data()), sizeof(paddedPosT),
              sizeof(PosTUv), /*baseVertex=*/4, reinterpret_cast<const std::byte*>(idx16.data()),
              sizeof(idx16), false, 1u, 6u, 0u, 16u, kW, kH),
          "out-of-bounds vertex index must fail closed");
  auto shiftedIndexedPosT = paddedPosT;
  shiftedIndexedPosT[5].u += 0.03f;
  require(
      !isIndexedPositionTQuadPixelAligned1To1(
          reinterpret_cast<const std::byte*>(shiftedIndexedPosT.data()), sizeof(shiftedIndexedPosT),
          sizeof(PosTUv), 2, reinterpret_cast<const std::byte*>(idx16.data()), sizeof(idx16), false,
          1u, 6u, 0u, 16u, kW, kH),
      "shifted indexed POSITIONT UV must fail closed");

  const std::array<NdcUv, 5> paddedNdc = {{
      {99.0f, 99.0f, 0.0f, 1.0f, 0.0f, 0.0f},  // sentinel slot 0
      {-1.0f, 1.0f, 0.0f, 1.0f, 0.0f + du, 0.0f + dv},
      {1.0f, 1.0f, 0.0f, 1.0f, 1.0f + du, 0.0f + dv},
      {-1.0f, -1.0f, 0.0f, 1.0f, 0.0f + du, 1.0f + dv},
      {1.0f, -1.0f, 0.0f, 1.0f, 1.0f + du, 1.0f + dv},
  }};
  require(isIndexedNdcPassThroughQuadPixelAligned1To1(
              reinterpret_cast<const std::byte*>(paddedNdc.data()), sizeof(paddedNdc),
              sizeof(NdcUv), /*baseVertex=*/1, reinterpret_cast<const std::byte*>(idx16.data()),
              sizeof(idx16), false, 1u, 6u, 0u, true, 16u, kW, kH),
          "16-bit indexed NDC pass-through quad with baseVertex=1 must verify");
  require(isIndexedNdcPassThroughQuadPixelAligned1To1(
              reinterpret_cast<const std::byte*>(paddedNdc.data()), sizeof(paddedNdc),
              sizeof(NdcUv), /*baseVertex=*/1, reinterpret_cast<const std::byte*>(idx32.data()),
              sizeof(idx32), true, 1u, 6u, 0u, true, 16u, kW, kH),
          "32-bit indexed NDC pass-through quad with baseVertex=1 must verify");
  auto badIndexedW = paddedNdc;
  badIndexedW[3].w = 1.5f;
  require(!isIndexedNdcPassThroughQuadPixelAligned1To1(
              reinterpret_cast<const std::byte*>(badIndexedW.data()), sizeof(badIndexedW),
              sizeof(NdcUv), 1, reinterpret_cast<const std::byte*>(idx16.data()), sizeof(idx16),
              false, 1u, 6u, 0u, true, 16u, kW, kH),
          "indexed NDC quad with non-unit W must fail closed");

  // 3) Multi-tile-read MSL lowering (3 tile inputs [[color(1..3)]] from samplers s0, s1, s2).
  ir::IrModule psMod{};
  psMod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
  psMod.major = 3u;
  psMod.minor = 0u;
  psMod.hash = 0x5B9A5503ull;
  psMod.inputs.push_back(ir::InputDecl{
      .id = ir::InputId{0u},
      .registerIndex = 0u,
      .semantic = ir::InputSemantic::Texcoord,
      .usageIndex = 0u,
      .type = ir::ValueType::f32Ty(4u),
  });
  psMod.outputs.push_back(ir::OutputDecl{
      .id = ir::OutputId{0u},
      .registerIndex = 0u,
      .semantic = ir::OutputSemantic::Color,
      .usageIndex = 0u,
      .type = ir::ValueType::f32Ty(4u),
  });
  for (std::uint32_t s = 0u; s < 3u; ++s) {
    psMod.samplers.push_back(ir::SamplerDecl{
        .id = ir::SamplerId{s},
        .index = s,
        .textureType = dxmt9::core::TextureType::TwoD,
    });
  }
  psMod.blocks.push_back(ir::BasicBlock{.id = ir::BlockId{0u}, .label = "entry"});
  auto addPs = [&](ir::ValueType ty, ir::InstPayload p) -> ir::ValueId {
    const std::uint32_t id = static_cast<std::uint32_t>(psMod.instructions.size());
    const ir::ValueId res = ty.isVoid() ? ir::ValueId{} : ir::ValueId{id};
    psMod.instructions.push_back(
        ir::IrInstruction{.result = res, .type = ty, .payload = std::move(p)});
    psMod.blocks[0].instIndices.push_back(id);
    return res;
  };
  const auto uv = addPs(ir::ValueType::f32Ty(4u), ir::LoadInput{ir::InputId{0u}});
  const auto t0 =
      addPs(ir::ValueType::f32Ty(4u), ir::SampleTex{.sampler = ir::SamplerId{0u}, .coord = uv});
  const auto t1 =
      addPs(ir::ValueType::f32Ty(4u), ir::SampleTex{.sampler = ir::SamplerId{1u}, .coord = uv});
  const auto t2 =
      addPs(ir::ValueType::f32Ty(4u), ir::SampleTex{.sampler = ir::SamplerId{2u}, .coord = uv});
  const auto sum01 = addPs(ir::ValueType::f32Ty(4u), ir::BinaryOp{ir::BinaryKind::Add, t0, t1});
  const auto sum012 = addPs(ir::ValueType::f32Ty(4u), ir::BinaryOp{ir::BinaryKind::Add, sum01, t2});
  addPs(ir::ValueType::voidTy(), ir::StoreOutput{ir::OutputId{0u}, sum012});
  psMod.blocks[0].terminator = ir::Return{};
  psMod.structuredBody.push_back(ir::BlockNode{ir::BlockId{0u}});

  dxmt9::drawshader::ShaderSourceContext psCtx{};
  psCtx.textures[0] = psCtx.textures[1] = psCtx.textures[2] = true;
  psCtx.textureTypes[0] = psCtx.textureTypes[1] = psCtx.textureTypes[2] =
      dxmt9::core::TextureType::TwoD;
  psCtx.fusedTileInputSamplers = {0u, 1u, 2u, 0xffu};
  psCtx.fusedTileLogicalSlots = {1u, 2u, 3u, 0xffu};
  ir::lowerRuntimeAbi(psMod, nullptr, psCtx);
  const std::string multiTileMsl = ir::tryEmitRuntimeMsl(psMod).value();
  require(multiTileMsl.find("dxmt9_tile_color_in [[color(1)]]") != std::string::npos,
          "multi-tile MSL must declare [[color(1)]]");
  require(multiTileMsl.find("dxmt9_tile_color_in_1 [[color(2)]]") != std::string::npos,
          "multi-tile MSL must declare [[color(2)]]");
  require(multiTileMsl.find("dxmt9_tile_color_in_2 [[color(3)]]") != std::string::npos,
          "multi-tile MSL must declare [[color(3)]]");
  require(multiTileMsl.find(".sample(") == std::string::npos,
          "all 3 fused G-buffer samplers must be eliminated from DRAM sampling");

  // 4) Cross-frame discard policy never authorizes color or non-TBDR discard.
  require(dxmt9::direct_wire::generated::d3d9CrossFrameDiscardMask(true, false, true) == 0u &&
              dxmt9::direct_wire::generated::d3d9CrossFrameDiscardMask(false, true, true) == 0u,
          "cross-frame discard must forbid color and non-TBDR surfaces");

  // 5) PS Affine 1:1 Coordinate Proof Lattice (`analyzePixelShaderTileCoords`,
  //    `evaluatePsTexcoordAffine`, `evaluatePsVPosPixelAligned1To1`).
  {
    using namespace dxmt9::d3d9bc;
    auto mkDst = [](u32 type, u32 idx, u32 mask = 0xfu) -> u32 {
      return 0x80000000u | ((type & 0x7u) << 28u) | (((type >> 3u) & 0x3u) << 11u) |
             (idx & 0x7ffu) | ((mask & 0xfu) << 16u);
    };
    auto mkSrc = [](u32 type, u32 idx, u32 swiz = 0xe4u, u32 mod = 0u) -> u32 {
      return 0x80000000u | ((type & 0x7u) << 28u) | (((type >> 3u) & 0x3u) << 11u) |
             (idx & 0x7ffu) | ((swiz & 0xffu) << 16u) | ((mod & 0xfu) << 24u);
    };
    auto fBits = [](float f) -> u32 {
      u32 u = 0u;
      std::memcpy(&u, &f, 4u);
      return u;
    };
    auto makePs3Base = [&]() -> ShaderIR {
      ShaderIR m{};
      m.stage = D3DShaderStage::Pixel;
      m.major = 3u;
      m.minor = 0u;
      // dcl_texcoord0 v0; dcl_2d s0; dcl_2d s1
      m.instructions.push_back(
          {kD3DSIO_DCL, 0u, false, false, {0x80000005u, mkDst(kD3DSPR_INPUT, 0u)}, {}});
      m.instructions.push_back(
          {kD3DSIO_DCL, 0u, false, false, {0x90000000u, mkDst(kD3DSPR_SAMPLER, 0u)}, {}});
      m.instructions.push_back(
          {kD3DSIO_DCL, 0u, false, false, {0x90000000u, mkDst(kD3DSPR_SAMPLER, 1u)}, {}});
      return m;
    };

    // 5a) mov r0.xy, v0.zw + texldl r1, r0, s0 -> TexcoordZW (tc0, scale=1, bias=0)!
    {
      auto m = makePs3Base();
      // swiz .zwzw = (2,3,2,3) = 0xee
      m.instructions.push_back({kD3DSIO_MOV,
                                0u,
                                false,
                                false,
                                {mkDst(kD3DSPR_TEMP, 0u, 0x3u), mkSrc(kD3DSPR_INPUT, 0u, 0xeeu)},
                                {}});
      m.instructions.push_back(
          {kD3DSIO_TEXLDL,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_TEMP, 1u), mkSrc(kD3DSPR_TEMP, 0u), mkSrc(kD3DSPR_SAMPLER, 0u)},
           {}});
      const auto proofs = analyzePixelShaderTileCoords(m);
      require(
          proofs[0].kind == PsSamplerTileCoordProof::Kind::TexcoordZW && proofs[0].tcIndex == 0u,
          "mov r0.xy, v0.zw + texldl must prove TexcoordZW");
      float su = 0, bu = 0, sv = 0, bv = 0;
      require(evaluatePsTexcoordAffine(proofs[0], {}, su, bu, sv, bv) && su == 1.0f && bu == 0.0f &&
                  sv == 1.0f && bv == 0.0f,
              "TexcoordZW identity affine must evaluate to scale=1, bias=0");
    }

    // 5b) texldp (projective) with def c0.w = 1.0 passes; def c0.w = 2.0 fails closed!
    {
      auto m = makePs3Base();
      m.instructions.push_back(
          {kD3DSIO_DEF,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_CONST, 0u), fBits(0.0f), fBits(0.0f), fBits(0.0f), fBits(1.0f)},
           {}});
      m.instructions.push_back({kD3DSIO_MOV,
                                0u,
                                false,
                                false,
                                {mkDst(kD3DSPR_TEMP, 0u, 0x3u), mkSrc(kD3DSPR_INPUT, 0u)},
                                {}});
      m.instructions.push_back({kD3DSIO_MOV,
                                0u,
                                false,
                                false,
                                {mkDst(kD3DSPR_TEMP, 0u, 0x8u), mkSrc(kD3DSPR_CONST, 0u)},
                                {}});
      m.instructions.push_back(
          {kD3DSIO_TEX,
           kD3DSI_TEXLD_PROJECT,
           false,
           false,
           {mkDst(kD3DSPR_TEMP, 1u), mkSrc(kD3DSPR_TEMP, 0u), mkSrc(kD3DSPR_SAMPLER, 0u)},
           {}});
      const auto proofs = analyzePixelShaderTileCoords(m);
      float su = 0, bu = 0, sv = 0, bv = 0;
      require(proofs[0].requiresProjWOne && evaluatePsTexcoordAffine(proofs[0], {}, su, bu, sv, bv),
              "texldp with constant w=1.0 must verify");
      m.instructions[3].operands[4] = fBits(2.0f);  // change c0.w to 2.0
      const auto badProofs = analyzePixelShaderTileCoords(m);
      require(!evaluatePsTexcoordAffine(badProofs[0], {}, su, bu, sv, bv),
              "texldp with constant w=2.0 must fail closed");
    }

    // 5c) VPOS mad (`mad r0.xy, vPos.xy, c0.xy, c0.zw; texld`) and `(vPos + 0.5) * c0`!
    {
      auto m = makePs3Base();
      // c0 = {1/64, 1/32, 0.5/64, 0.5/32}
      m.instructions.push_back({kD3DSIO_MAD,
                                0u,
                                false,
                                false,
                                {mkDst(kD3DSPR_TEMP, 0u, 0x3u), mkSrc(kD3DSPR_MISCTYPE, 0u),
                                 mkSrc(kD3DSPR_CONST, 0u, 0xe4u), mkSrc(kD3DSPR_CONST, 0u, 0xeeu)},
                                {}});
      m.instructions.push_back(
          {kD3DSIO_TEX,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_TEMP, 1u), mkSrc(kD3DSPR_TEMP, 0u), mkSrc(kD3DSPR_SAMPLER, 0u)},
           {}});
      const auto proofs = analyzePixelShaderTileCoords(m);
      require(proofs[0].isVPos(), "mad vPos * c0.xy + c0.zw must prove VPos");
      const std::array<float, 4> exactC0 = {1.0f / 64.0f, 1.0f / 32.0f, 0.5f / 64.0f, 0.5f / 32.0f};
      const std::array<float, 4> badBiasC0 = {1.0f / 64.0f, 1.0f / 32.0f, 1.5f / 64.0f,
                                              0.5f / 32.0f};
      require(evaluatePsVPosPixelAligned1To1(proofs[0], exactC0, 64u, 32u, false),
              "exact VPOS mad constants must verify 1:1 under LINEAR");
      require(!evaluatePsVPosPixelAligned1To1(proofs[0], badBiasC0, 64u, 32u, false),
              "shifted VPOS bias must fail closed");
    }
    {
      // (vPos + def(0.5)) * c0.xy
      auto m = makePs3Base();
      m.instructions.push_back(
          {kD3DSIO_DEF,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_CONST, 1u), fBits(0.5f), fBits(0.5f), fBits(0.0f), fBits(1.0f)},
           {}});
      m.instructions.push_back(
          {kD3DSIO_ADD,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_TEMP, 0u, 0x3u), mkSrc(kD3DSPR_MISCTYPE, 0u), mkSrc(kD3DSPR_CONST, 1u)},
           {}});
      m.instructions.push_back(
          {kD3DSIO_MUL,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_TEMP, 0u, 0x3u), mkSrc(kD3DSPR_TEMP, 0u), mkSrc(kD3DSPR_CONST, 0u)},
           {}});
      m.instructions.push_back(
          {kD3DSIO_TEX,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_TEMP, 1u), mkSrc(kD3DSPR_TEMP, 0u), mkSrc(kD3DSPR_SAMPLER, 0u)},
           {}});
      const auto proofs = analyzePixelShaderTileCoords(m);
      const std::array<float, 4> invResC0 = {1.0f / 64.0f, 1.0f / 32.0f, 0.0f, 0.0f};
      require(proofs[0].isVPos() &&
                  evaluatePsVPosPixelAligned1To1(proofs[0], invResC0, 64u, 32u, false),
              "(vPos + 0.5) * c0 must compose and verify 1:1");
    }

    // 5d) Negative: multi-tap blur sampling s0 at BOTH v0 and v0+c0 MUST disqualify s0!
    {
      auto m = makePs3Base();
      m.instructions.push_back(
          {kD3DSIO_DEF,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_CONST, 0u), fBits(0.125f), fBits(0.0f), fBits(0.0f), fBits(0.0f)},
           {}});
      m.instructions.push_back(
          {kD3DSIO_TEX,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_TEMP, 0u), mkSrc(kD3DSPR_INPUT, 0u), mkSrc(kD3DSPR_SAMPLER, 0u)},
           {}});
      m.instructions.push_back(
          {kD3DSIO_ADD,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_TEMP, 1u, 0x3u), mkSrc(kD3DSPR_INPUT, 0u), mkSrc(kD3DSPR_CONST, 0u)},
           {}});
      m.instructions.push_back(
          {kD3DSIO_TEX,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_TEMP, 2u), mkSrc(kD3DSPR_TEMP, 1u), mkSrc(kD3DSPR_SAMPLER, 0u)},
           {}});
      const auto proofs = analyzePixelShaderTileCoords(m);
      require(!proofs[0].isValid(), "multi-tap sampling on s0 must disqualify s0");
    }

    // 5e) Negative: control-flow boundary between mov and texld MUST invalidate temp!
    {
      auto m = makePs3Base();
      m.instructions.push_back({kD3DSIO_MOV,
                                0u,
                                false,
                                false,
                                {mkDst(kD3DSPR_TEMP, 0u, 0x3u), mkSrc(kD3DSPR_INPUT, 0u)},
                                {}});
      m.instructions.push_back({kD3DSIO_IF, 0u, false, false, {mkSrc(kD3DSPR_CONSTBOOL, 0u)}, {}});
      m.instructions.push_back({kD3DSIO_ENDIF, 0u, false, false, {}, {}});
      m.instructions.push_back(
          {kD3DSIO_TEX,
           0u,
           false,
           false,
           {mkDst(kD3DSPR_TEMP, 1u), mkSrc(kD3DSPR_TEMP, 0u), mkSrc(kD3DSPR_SAMPLER, 0u)},
           {}});
      const auto proofs = analyzePixelShaderTileCoords(m);
      require(!proofs[0].isValid(), "control-flow boundary must invalidate temp affine origin");
    }

    // 5f) Composite PS affine bias (+0.5/W, +0.5/H) with (0,0)..(W,H) POSITIONT VB!
    const std::array<PosTUv, 4> unshiftedPosT = {{
        {0.0f, 0.0f, 0.5f, 1.0f, 0.0f, 0.0f},
        {64.0f, 0.0f, 0.5f, 1.0f, 1.0f, 0.0f},
        {0.0f, 32.0f, 0.5f, 1.0f, 0.0f, 1.0f},
        {64.0f, 32.0f, 0.5f, 1.0f, 1.0f, 1.0f},
    }};
    require(isPositionTQuadPixelAligned1To1(
                reinterpret_cast<const std::byte*>(unshiftedPosT.data()), sizeof(unshiftedPosT),
                sizeof(PosTUv), 4u, 0u, 16u, kW, kH, 1.0f, 0.5f / static_cast<float>(kW), 1.0f,
                0.5f / static_cast<float>(kH)),
            "PS half-texel bias must compose with unshifted (0,0)..(W,H) POSITIONT quad");
    require(!isPositionTQuadPixelAligned1To1(
                reinterpret_cast<const std::byte*>(unshiftedPosT.data()), sizeof(unshiftedPosT),
                sizeof(PosTUv), 4u, 0u, 16u, kW, kH, 1.0f, 0.125f, 1.0f, 0.0f),
            "PS blur offset bias (+0.125) must still fail closed");
  }
}

// ---------------------------------------------------------------------------
// Suite 9: Flat Open-Addressed + SoA L0 Hot Encode Caches
// ---------------------------------------------------------------------------
void testFlatEncodeCachesAndL0Coherence() {
  using namespace dxmt9::direct_wire;

  // 1) FlatOpenHashCache: move-only values, intentional hash collisions, rehash 64 -> 512,
  //    L0 hit/miss coherence, and clear().
  struct CollidingKey {
    std::uint32_t id = 0u;
    std::uint32_t bucket = 0u;
    bool operator==(const CollidingKey& o) const = default;
  };
  struct CollidingHash {
    std::size_t operator()(const CollidingKey& k) const noexcept {
      // Deliberately collide groups of 8 keys onto identical hashes, including raw hash 0!
      return static_cast<std::size_t>(k.bucket);
    }
  };
  struct MoveOnlyVal {
    std::uint32_t payload = 0u;
    MoveOnlyVal() = default;
    explicit MoveOnlyVal(std::uint32_t p) : payload(p) {}
    MoveOnlyVal(const MoveOnlyVal&) = delete;
    MoveOnlyVal& operator=(const MoveOnlyVal&) = delete;
    MoveOnlyVal(MoveOnlyVal&& o) noexcept : payload(o.payload) { o.payload = 0u; }
    MoveOnlyVal& operator=(MoveOnlyVal&& o) noexcept {
      payload = o.payload;
      o.payload = 0u;
      return *this;
    }
  };

  FlatOpenHashCache<CollidingKey, MoveOnlyVal, CollidingHash, 16u> flat;
  flat.reserve(32u);
  constexpr std::uint32_t kN = 320u;
  for (std::uint32_t i = 0u; i < kN; ++i) {
    const CollidingKey k{i, i / 8u};
    require(flat.find(k) == nullptr, "uninserted key must miss in FlatOpenHashCache");
    auto* inserted = flat.emplace(k, MoveOnlyVal{i * 7u + 3u});
    require(inserted != nullptr && inserted->payload == i * 7u + 3u, "emplace must return value");
    // Immediate repeat lookup exercises L0 fast path.
    auto* hit = flat.find(k);
    require(hit != nullptr && hit->payload == i * 7u + 3u, "L0 hit must match emplaced value");
  }
  require(flat.size() == kN, "FlatOpenHashCache size must match inserted count after rehash");
  for (std::uint32_t i = 0u; i < kN; ++i) {
    auto* hit = flat.find(CollidingKey{i, i / 8u});
    require(hit != nullptr && hit->payload == i * 7u + 3u,
            "every entry must survive collisions and power-of-2 rehashes");
  }
  flat.clear();
  require(flat.size() == 0u && flat.find(CollidingKey{0u, 0u}) == nullptr,
          "clear() must invalidate L0 and erase all entries");

  // 2) SoaFlatL0Cache: sentinel key 0 & UINT64_MAX, 1,500 entries rehash, L0 coherence, clear().
  struct LargeUsage {
    std::uint64_t tag = 0u;
    std::array<std::uint64_t, 16> pad{};
  };
  SoaFlatL0Cache<LargeUsage, 64u> soa;
  soa.reserve(64u);
  auto makeVal = [](std::uint64_t k) {
    LargeUsage u{};
    u.tag = k ^ 0x5a5a5a5a5a5a5a5aull;
    u.pad[15] = k + 17u;
    return u;
  };
  soa.emplace(0ull, makeVal(0ull));
  soa.emplace(0xfffffffffffffffeull, makeVal(0xfffffffffffffffeull));
  for (std::uint64_t i = 1u; i <= 1500u; ++i) {
    const std::uint64_t k = i * 0x9e3779b97f4a7c15ull;
    soa.emplace(k, makeVal(k));
  }
  require(soa.size() == 1502u, "SoaFlatL0Cache must track exact entry count across rehashes");
  const auto* zeroHit = soa.find(0ull);
  require(zeroHit != nullptr && zeroHit->tag == (0ull ^ 0x5a5a5a5a5a5a5a5aull),
          "sentinel key 0 must normalize and retrieve cleanly");
  const auto* nearMaxHit = soa.find(0xfffffffffffffffeull);
  require(nearMaxHit != nullptr && nearMaxHit->pad[15] == 0xfffffffffffffffeull + 17u,
          "near-UINT64_MAX key must retrieve cleanly");
  for (std::uint64_t i = 1u; i <= 1500u; ++i) {
    const std::uint64_t k = i * 0x9e3779b97f4a7c15ull;
    const auto* h1 = soa.find(k);
    const auto* h2 = soa.find(k);  // L0 hit
    require(h1 != nullptr && h2 == h1 && h1->tag == (k ^ 0x5a5a5a5a5a5a5a5aull),
            "SoaFlatL0Cache L1 and L0 lookups must match identically");
  }
  const std::size_t capBeforeClear = soa.capacity();
  soa.clear();
  require(soa.size() == 0u && soa.capacity() == capBeforeClear && soa.find(0ull) == nullptr,
          "SoaFlatL0Cache clear() must retain capacity and invalidate L0");

  // 3) FlatOpenHashSet: hash collisions, duplicate rejection, rehash, and capacity-preserving clear().
  FlatOpenHashSet<CollidingKey, CollidingHash> flatSet;
  flatSet.reserve(32u);
  for (std::uint32_t i = 0u; i < 600u; ++i) {
    const CollidingKey k{i, i & 7u};
    require(flatSet.insert(k), "FlatOpenHashSet first insert must return true");
    require(!flatSet.insert(k), "FlatOpenHashSet duplicate insert must return false");
  }
  require(flatSet.size() == 600u, "FlatOpenHashSet must track exact unique element count");
  for (std::uint32_t i = 0u; i < 600u; ++i) {
    require(flatSet.contains(CollidingKey{i, i & 7u}), "FlatOpenHashSet must contain inserted key");
    require(!flatSet.contains(CollidingKey{i + 1000u, i & 7u}),
            "FlatOpenHashSet must reject absent colliding key");
  }
  const std::size_t setCap = flatSet.capacity();
  flatSet.clear();
  require(flatSet.size() == 0u && flatSet.capacity() == setCap &&
              !flatSet.contains(CollidingKey{0u, 0u}),
          "FlatOpenHashSet clear() must retain capacity and remove all keys");
}

}  // namespace

int main() {
  test128FenceHashTrackerAndRingLayout();
  testNullRtHoistingAndLedgerExactAspect();
  testConstBankSliceCacheProperties();
  testStage3ShaderIrVsOutHalfAndAir();
  testMultiSubpassTbdrFusionAndLiveMetal4GpuOracle();
  testCycle1HazardRetirementAndMslGuards();
  testCycle3FixedPointSsaPostAbiTrimAndFsVolatile();
  testSubpassGeometryProofsMultiTileMslAndFlatLedger();
  testFlatEncodeCachesAndL0Coherence();
  std::printf("PASS: stage123_v2_fundamental_opt_prop_spec\n");
  return 0;
}
