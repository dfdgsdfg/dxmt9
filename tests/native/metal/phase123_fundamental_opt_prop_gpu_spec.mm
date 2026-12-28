#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9/device_c.h"
#include "pe/recorder/d3d9_pe_semantic_recorder_state.hpp"
#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "metal/tbdr/dxmt9_chunk_pass_dag.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/encoder/dxmt9_direct_metal_backend_internal.hpp"
#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "metal/hal/dxmt9_metal4_backend.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"
#include "metal/tbdr/dxmt9_tbdr_subpass_fusion.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace dxmt9;
using namespace dxmt9::direct_wire;
using u32 = std::uint32_t;

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: phase123_fundamental_opt_prop_spec: %s\n", msg);
    std::exit(1);
  }
}

constexpr u32 kD3DSIO_MOV = 1u;
constexpr u32 kD3DSIO_ADD = 2u;
constexpr u32 kD3DSIO_DCL = 31u;
constexpr u32 kD3DSIO_TEX = 66u;
constexpr u32 kD3DSIO_END = 0x0000FFFFu;

constexpr u32 kD3DSPR_TEMP = 0u;
constexpr u32 kD3DSPR_CONST = 2u;
constexpr u32 kD3DSPR_COLOROUT = 8u;
constexpr u32 kD3DSPR_SAMPLER = 10u;

u32 makeInst(u32 op, u32 len) {
  return (op & 0xFFFFu) | ((len & 0xFu) << 24u);
}

u32 makeDst(u32 regType, u32 regNum, u32 writeMask = 0xFu) {
  return (1u << 31u) | (regNum & 0x7FFu) | ((writeMask & 0xFu) << 16u) | ((regType & 0x7u) << 28u) |
         (((regType >> 3u) & 0x3u) << 11u);
}

u32 makeSrc(u32 regType, u32 regNum, u32 swizzle = 0xE4u) {
  return (1u << 31u) | (regNum & 0x7FFu) | ((swizzle & 0xFFu) << 16u) | ((regType & 0x7u) << 28u) |
         (((regType >> 3u) & 0x3u) << 11u);
}

core::ShaderRef makeShaderRef(std::uint64_t hash, const std::vector<u32>& words) {
  core::ShaderBytecode code;
  const auto* p = reinterpret_cast<const std::uint8_t*>(words.data());
  code.bytes.assign(p, p + words.size() * sizeof(u32));
  code.hash = hash;
  return core::ShaderRef::makeBytecode(hash, std::move(code));
}

template <class T>
std::vector<std::byte> toBytes(const T& v) {
  std::vector<std::byte> out(sizeof(v));
  std::memcpy(out.data(), &v, sizeof(v));
  return out;
}

struct WireSection {
  unsigned kind;
  unsigned width;
  unsigned count;
  std::vector<std::byte> data;
};

template <class T>
WireSection makeSection(unsigned kind, T value) {
  return {kind, sizeof(T), 1u, toBytes(value)};
}

std::vector<std::byte> makeDrawPacket(std::vector<WireSection> sections = {},
                                      unsigned topology = 4u) {
  std::sort(sections.begin(), sections.end(),
            [](const WireSection& a, const WireSection& b) { return a.kind < b.kind; });
  D9CCommandChunkWireDrawHeader h{};
  h.primitiveType = topology;
  h.primitiveCount = 1u;
  h.sectionCount = static_cast<u32>(sections.size());
  h.sectionTableOffset = sizeof(h);
  h.sectionPayloadOffset =
      sizeof(h) + static_cast<u32>(sections.size()) * sizeof(D9CCommandChunkWireSectionDesc);
  auto out = toBytes(h);
  out.resize(h.sectionPayloadOffset);
  for (std::size_t i = 0u; i < sections.size(); ++i) {
    const auto& s = sections[i];
    while (out.size() % 4u != 0u)
      out.push_back(std::byte{});
    D9CCommandChunkWireSectionDesc d{static_cast<std::uint16_t>(s.kind),
                                     static_cast<std::uint16_t>(s.width), s.count,
                                     static_cast<u32>(out.size()), static_cast<u32>(s.data.size())};
    std::memcpy(out.data() + h.sectionTableOffset + i * sizeof(d), &d, sizeof(d));
    out.insert(out.end(), s.data.begin(), s.data.end());
  }
  return out;
}

// ---------------------------------------------------------------------------
// Phase 1A, 1B, 1C: Direct-Mapped Ring ABI, PE Caps, Disjoint constRing Buckets
// ---------------------------------------------------------------------------
void testPhase1Contracts() {
  static_assert(D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH == 0x4u,
                "DIRECT_SLAB_SWITCH flag must match ABI");
  static_assert(sizeof(D9CBufferDirectRingDesc) >= 48u, "DirectRingDesc POD layout check");
  static_assert(offsetof(D9CSharedCommandRingHeader, completedProducerSeq) > 0u,
                "completedProducerSeq must be published in SharedCommandRingHeader");

  using Owner = PeProductionSemanticBatchOwner;
  static_assert(
      std::is_same_v<Owner,
                     dxmt9::d3d9::pe::PeSemanticBatchOwner<4096u, 4096u, 5242880u, 4096u, 16384u>>,
      "PE production semantic batch owner caps must be 4096 records / 16384 sparse values");
  static_assert(
      dxmt9::archive_prewarm::kDefaultReArmBatchEntries == 50u,
      "Archive delta re-arm threshold must stay 50 to capture full gameplay shader bursts");

  // Verify SharedBumpRingState 8-bucket disjoint reuse pinning does NOT collapse
  // two far-apart reused slices into one whole-ring bounding box.
  MetalDirectBackendOps::SharedBumpRingState ring{};
  ring.capacity = 8u * 1024u * 1024u;
  ring.noteReusedSlice(0u, 4096u);
  ring.noteReusedSlice(2u * 1024u * 1024u, 4096u);
  require(ring.cbReusedSpanCount == 2u, "far-apart slices should occupy 2 disjoint buckets");
  require(ring.cbReusedSpans[0].begin == 0u && ring.cbReusedSpans[0].end == 4096u,
          "bucket 0 bounds mismatch");
  require(ring.cbReusedSpans[1].begin == 2u * 1024u * 1024u &&
              ring.cbReusedSpans[1].end == 2u * 1024u * 1024u + 4096u,
          "bucket 1 bounds mismatch");
  // Nearby slice within 64 KiB merges into bucket 0 instead of taking a new slot.
  ring.noteReusedSlice(8192u, 4096u);
  require(ring.cbReusedSpanCount == 2u && ring.cbReusedSpans[0].end == 12288u,
          "nearby slice should coalesce into existing bucket");
}

// ---------------------------------------------------------------------------
// Phase 2A & 2B: Pow Strength Reduction, Partial Precision, Env Key, AIR Bank Switch
// ---------------------------------------------------------------------------
void testPhase2ShaderAndAirContracts() {
  using namespace dxmt9::ir;

  // 1) Pow(x, 3/4/8/16) SSA IR algebraic strength reduction -> pure Muls, zero Pow.
  for (float expVal : {3.0f, 4.0f, 8.0f, 16.0f}) {
    IrModule mod{};
    mod.stage = d3d9bc::D3DShaderStage::Pixel;
    mod.major = 2u;
    mod.minor = 0u;
    mod.inputs.push_back(InputDecl{.id = InputId{0u},
                                   .registerIndex = 0u,
                                   .locationIndex = 0u,
                                   .semantic = InputSemantic::Texcoord,
                                   .usage = 5u,
                                   .usageIndex = 0u,
                                   .centroid = false,
                                   .type = ValueType::f32Ty(4u)});
    mod.outputs.push_back(OutputDecl{.id = OutputId{0u},
                                     .registerIndex = 0u,
                                     .locationIndex = 0u,
                                     .semantic = OutputSemantic::Color,
                                     .usage = 0u,
                                     .usageIndex = 0u,
                                     .type = ValueType::f32Ty(4u)});
    BasicBlock bb{};
    bb.id = BlockId{0u};
    bb.label = "entry";
    bb.terminator = Return{};
    mod.blocks.push_back(bb);
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});
    mod.structuredBody.push_back(ReturnNode{});
    auto addInst = [&](ValueType ty, InstPayload payload,
                       PrecisionHint prec = PrecisionHint::Full) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      IrInstruction inst{};
      inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
      inst.type = ty;
      inst.precision = prec;
      inst.payload = std::move(payload);
      mod.instructions.push_back(std::move(inst));
      mod.blocks[0].instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId rawX = addInst(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId x = addInst(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, rawX});
    const ValueId e = addInst(ValueType::f32Ty(4u), ConstFloat4{{expVal, expVal, expVal, expVal}});
    const ValueId p = addInst(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Pow, x, e});
    (void)addInst(ValueType::voidTy(), StoreOutput{OutputId{0u}, p});

    optimizeSsaIr(mod);
    bool hasPow = false;
    u32 mulCount = 0u;
    for (const auto& inst : mod.instructions) {
      if (inst.dead) continue;
      if (const auto* bin = std::get_if<BinaryOp>(&inst.payload)) {
        if (bin->op == BinaryKind::Pow) hasPow = true;
        if (bin->op == BinaryKind::Mul) ++mulCount;
      }
    }
    require(!hasPow, "Pow(x, 3/4/8/16) must be strength-reduced out of SSA IR");
    require(mulCount >= 2u && mulCount <= 4u, "Pow strength reduction must emit 2..4 Muls");
  }

  // 2) Pow(x, 0.5) lowers to sqrt(abs(...)) in MSL and air.fast_sqrt in AIR.
  {
    IrModule mod{};
    mod.stage = d3d9bc::D3DShaderStage::Pixel;
    mod.major = 2u;
    mod.minor = 0u;
    mod.inputs.push_back(InputDecl{.id = InputId{0u},
                                   .registerIndex = 0u,
                                   .locationIndex = 0u,
                                   .semantic = InputSemantic::Texcoord,
                                   .usage = 5u,
                                   .usageIndex = 0u,
                                   .centroid = false,
                                   .type = ValueType::f32Ty(4u)});
    mod.outputs.push_back(OutputDecl{.id = OutputId{0u},
                                     .registerIndex = 0u,
                                     .locationIndex = 0u,
                                     .semantic = OutputSemantic::Color,
                                     .usage = 0u,
                                     .usageIndex = 0u,
                                     .type = ValueType::f32Ty(4u)});
    BasicBlock bb{};
    bb.id = BlockId{0u};
    bb.label = "entry";
    bb.terminator = Return{};
    mod.blocks.push_back(bb);
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});
    mod.structuredBody.push_back(ReturnNode{});
    auto addInst = [&](ValueType ty, InstPayload payload) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      IrInstruction inst{};
      inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
      inst.type = ty;
      inst.payload = std::move(payload);
      mod.instructions.push_back(std::move(inst));
      mod.blocks[0].instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId x = addInst(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId half = addInst(ValueType::f32Ty(4u), ConstFloat4{{0.5f, 0.5f, 0.5f, 0.5f}});
    const ValueId p = addInst(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Pow, x, half});
    (void)addInst(ValueType::voidTy(), StoreOutput{OutputId{0u}, p});

    drawshader::ShaderSourceContext ctx{};
    ctx.fogActive = false;
    ctx.alphaTestActive = false;
    lowerRuntimeAbi(mod, nullptr, ctx);
    const std::string msl = tryEmitRuntimeMsl(mod).value();
    require(msl.find("sqrt(abs(") != std::string::npos, "Pow(x, 0.5) must emit sqrt(abs()) in MSL");
    require(msl.find("pow(") == std::string::npos, "Pow(x, 0.5) must not emit pow() in MSL");

    const auto airRes = air::emitSsaIrToMetallib(mod, {.abiMode = air::AirAbiMode::RuntimeDirect});
    require(airRes.has_value() && !airRes->metallibBytes.empty(),
            "Pow(x, 0.5) AIR emission must succeed");
  }

  // 3) Format-proven lossless I/O FP16 (`halfSampleSafeMask` + `halfColorOutputMask`) while keeping
  //    `_pp` shader ALU in exact FP32.
  {
    IrModule mod{};
    mod.stage = d3d9bc::D3DShaderStage::Pixel;
    mod.major = 2u;
    mod.minor = 0u;
    mod.inputs.push_back(InputDecl{.id = InputId{0u},
                                   .registerIndex = 0u,
                                   .locationIndex = 0u,
                                   .semantic = InputSemantic::Texcoord,
                                   .usage = 5u,
                                   .usageIndex = 0u,
                                   .centroid = false,
                                   .type = ValueType::f32Ty(4u)});
    mod.outputs.push_back(OutputDecl{.id = OutputId{0u},
                                     .registerIndex = 0u,
                                     .locationIndex = 0u,
                                     .semantic = OutputSemantic::Color,
                                     .usage = 0u,
                                     .usageIndex = 0u,
                                     .type = ValueType::f32Ty(4u)});
    mod.samplers.push_back(SamplerDecl{SamplerId{0u}, 0u, core::TextureType::TwoD});
    BasicBlock bb{};
    bb.id = BlockId{0u};
    bb.label = "entry";
    bb.terminator = Return{};
    mod.blocks.push_back(bb);
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});
    mod.structuredBody.push_back(ReturnNode{});
    auto addInst = [&](ValueType ty, InstPayload payload,
                       PrecisionHint prec = PrecisionHint::Full) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      IrInstruction inst{};
      inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
      inst.type = ty;
      inst.precision = prec;
      inst.payload = std::move(payload);
      mod.instructions.push_back(std::move(inst));
      mod.blocks[0].instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId uv = addInst(ValueType::f32Ty(4u), LoadInput{InputId{0u}}, PrecisionHint::Full);
    const ValueId smp =
        addInst(ValueType::f32Ty(4u),
                SampleTex{.sampler = SamplerId{0u}, .kind = SampleKind::Plain, .coord = uv},
                PrecisionHint::Partial);
    (void)addInst(ValueType::voidTy(), StoreOutput{OutputId{0u}, smp});

    drawshader::ShaderSourceContext ctx{};
    ctx.textures[0] = true;
    ctx.halfSampleSafeMask = 1u;
    ctx.halfColorOutputMask = 1u;
    ctx.useFunctionConstants = true;
    ctx.fogActive = false;
    ctx.alphaTestActive = false;
    lowerRuntimeAbi(mod, nullptr, ctx);
    const std::string msl = tryEmitRuntimeMsl(mod).value();
    require(msl.find("texture2d<half> tex0") != std::string::npos,
            "halfSampleSafeMask=1 must emit texture2d<half> tex0");
    require(msl.find("half4 color0") != std::string::npos,
            "halfColorOutputMask=1 must emit half4 color0");
  }

  // 4) Direct AIR dynamic a0.x 11-bank pointer-select + Fetch4 LICM load cleanly on Metal 4 GPU!
  @autoreleasepool {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    require(dev != nil, "MTLCreateSystemDefaultDevice failed");

    // VS with dynamic relative LoadConstFloat across 11 direct VS banks.
    IrModule vsMod{};
    vsMod.stage = d3d9bc::D3DShaderStage::Vertex;
    vsMod.major = 3u;
    vsMod.minor = 0u;
    vsMod.hasRelativeConstReads = true;
    vsMod.inputs.push_back(InputDecl{.id = InputId{0u},
                                     .registerIndex = 0u,
                                     .locationIndex = 0u,
                                     .semantic = InputSemantic::Position,
                                     .usage = 0u,
                                     .usageIndex = 0u,
                                     .centroid = false,
                                     .type = ValueType::f32Ty(4u)});
    vsMod.outputs.push_back(OutputDecl{.id = OutputId{0u},
                                       .registerIndex = 0u,
                                       .locationIndex = 0u,
                                       .semantic = OutputSemantic::Position,
                                       .usage = 0u,
                                       .usageIndex = 0u,
                                       .type = ValueType::f32Ty(4u)});
    BasicBlock vbb{};
    vbb.id = BlockId{0u};
    vbb.label = "entry";
    vbb.terminator = Return{};
    vsMod.blocks.push_back(vbb);
    auto addV = [&](ValueType ty, InstPayload payload) -> ValueId {
      const u32 id = static_cast<u32>(vsMod.instructions.size());
      IrInstruction inst{};
      inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
      inst.type = ty;
      inst.payload = std::move(payload);
      vsMod.instructions.push_back(std::move(inst));
      vsMod.blocks[0].instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId pos = addV(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId xLane = addV(ValueType::f32Ty(1u), ExtractLane{pos, 0u});
    const ValueId idxI = addV(ValueType::i32Ty(1u), UnaryOp{UnaryKind::FloatToInt, xLane});
    const ValueId bone = addV(ValueType::f32Ty(4u), LoadConstFloat{4u, idxI});
    const ValueId outP = addV(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, pos, bone});
    (void)addV(ValueType::voidTy(), StoreOutput{OutputId{0u}, outP});

    drawshader::ShaderSourceContext vsCtx{};
    vsCtx.vsDirectBankedFloat = true;
    vsCtx.useStageInVertexFetch = true;
    vsCtx.vertexDecl.elements.push_back(core::VertexElement{.stream = 0u,
                                                            .offset = 0u,
                                                            .type = 3u /* FLOAT4 */,
                                                            .method = 0u,
                                                            .usage = 0u /* POSITION */,
                                                            .usageIndex = 0u});
    lowerRuntimeAbi(vsMod, nullptr, vsCtx);
    vsMod.abiContract->vertexFetchMode = VertexFetchMode::StageIn;
    vsMod.abiContract->vertexInputs[0].valid = true;
    vsMod.abiContract->vertexInputs[0].read = true;
    vsMod.abiContract->vertexInputs[0].d3dType = 3u;
    const auto vsAir = air::emitSsaIrToMetallib(vsMod, {.abiMode = air::AirAbiMode::RuntimeDirect});
    if (!vsAir) {
      std::fprintf(stderr, "vsAir error: %s\n", vsAir.error().c_str());
    }
    require(vsAir.has_value() && !vsAir->metallibBytes.empty(),
            "Direct AIR 11-bank dynamic pointer-select VS emission must succeed");
    dispatch_data_t vsData =
        dispatch_data_create(vsAir->metallibBytes.data(), vsAir->metallibBytes.size(), nullptr,
                             DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    NSError* err = nil;
    auto vsLib = dxmt9::metal_direct::adoptObjC([dev newLibraryWithData:vsData error:&err]);
    dispatch_release(vsData);
    require(vsLib && !err, "Apple Silicon Metal must accept AIR 11-bank pointer-select metallib");

    // PS with 4 Fetch4 taps on sampler 0 (entry-block LICM).
    IrModule fsMod{};
    fsMod.stage = d3d9bc::D3DShaderStage::Pixel;
    fsMod.major = 2u;
    fsMod.minor = 0u;
    fsMod.inputs.push_back(InputDecl{.id = InputId{0u},
                                     .registerIndex = 0u,
                                     .locationIndex = 0u,
                                     .semantic = InputSemantic::Texcoord,
                                     .usage = 5u,
                                     .usageIndex = 0u,
                                     .centroid = false,
                                     .type = ValueType::f32Ty(4u)});
    fsMod.outputs.push_back(OutputDecl{.id = OutputId{0u},
                                       .registerIndex = 0u,
                                       .locationIndex = 0u,
                                       .semantic = OutputSemantic::Color,
                                       .usage = 0u,
                                       .usageIndex = 0u,
                                       .type = ValueType::f32Ty(4u)});
    fsMod.samplers.push_back(SamplerDecl{SamplerId{0u}, 0u, core::TextureType::TwoD});
    BasicBlock fbb{};
    fbb.id = BlockId{0u};
    fbb.label = "entry";
    fbb.terminator = Return{};
    fsMod.blocks.push_back(fbb);
    auto addF = [&](ValueType ty, InstPayload payload) -> ValueId {
      const u32 id = static_cast<u32>(fsMod.instructions.size());
      IrInstruction inst{};
      inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
      inst.type = ty;
      inst.payload = std::move(payload);
      fsMod.instructions.push_back(std::move(inst));
      fsMod.blocks[0].instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId uv = addF(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId t0 =
        addF(ValueType::f32Ty(4u),
             SampleTex{.sampler = SamplerId{0u}, .kind = SampleKind::Plain, .coord = uv});
    const ValueId d1 = addF(ValueType::f32Ty(4u), ConstFloat4{{0.01f, 0.0f, 0.0f, 0.0f}});
    const ValueId uv1 = addF(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, uv, d1});
    const ValueId t1 =
        addF(ValueType::f32Ty(4u),
             SampleTex{.sampler = SamplerId{0u}, .kind = SampleKind::Plain, .coord = uv1});
    const ValueId sum = addF(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, t0, t1});
    (void)addF(ValueType::voidTy(), StoreOutput{OutputId{0u}, sum});

    drawshader::ShaderSourceContext fsCtx{};
    fsCtx.textures[0] = true;
    fsCtx.fetch4SamplerMask = 1u;
    fsCtx.fogActive = false;
    fsCtx.alphaTestActive = false;
    lowerRuntimeAbi(fsMod, nullptr, fsCtx);
    const auto fsAir = air::emitSsaIrToMetallib(fsMod, {.abiMode = air::AirAbiMode::RuntimeDirect});
    require(fsAir.has_value() && !fsAir->metallibBytes.empty(),
            "AIR Fetch4 LICM PS emission must succeed");
    dispatch_data_t fsData =
        dispatch_data_create(fsAir->metallibBytes.data(), fsAir->metallibBytes.size(), nullptr,
                             DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    err = nil;
    auto fsLib = dxmt9::metal_direct::adoptObjC([dev newLibraryWithData:fsData error:&err]);
    dispatch_release(fsData);
    require(fsLib && !err, "Apple Silicon Metal must accept AIR Fetch4 LICM metallib");

    // 5) Depth + Fetch4 (DF16/DF24/INTZ + GET4) compiles on Apple Silicon for BOTH AIR and MSL.
    IrModule depthFsMod{};
    depthFsMod.stage = d3d9bc::D3DShaderStage::Pixel;
    depthFsMod.major = 2u;
    depthFsMod.minor = 0u;
    depthFsMod.inputs.push_back(InputDecl{.id = InputId{0u},
                                          .registerIndex = 0u,
                                          .locationIndex = 0u,
                                          .semantic = InputSemantic::Texcoord,
                                          .usage = 5u,
                                          .usageIndex = 0u,
                                          .centroid = false,
                                          .type = ValueType::f32Ty(4u)});
    depthFsMod.outputs.push_back(OutputDecl{.id = OutputId{0u},
                                            .registerIndex = 0u,
                                            .locationIndex = 0u,
                                            .semantic = OutputSemantic::Color,
                                            .usage = 0u,
                                            .usageIndex = 0u,
                                            .type = ValueType::f32Ty(4u)});
    depthFsMod.samplers.push_back(SamplerDecl{SamplerId{0u}, 0u, core::TextureType::TwoD});
    BasicBlock dbb{};
    dbb.id = BlockId{0u};
    dbb.label = "entry";
    dbb.terminator = Return{};
    depthFsMod.blocks.push_back(dbb);
    auto addDf = [&](ValueType ty, InstPayload payload) -> ValueId {
      const u32 id = static_cast<u32>(depthFsMod.instructions.size());
      IrInstruction inst{};
      inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
      inst.type = ty;
      inst.payload = std::move(payload);
      depthFsMod.instructions.push_back(std::move(inst));
      depthFsMod.blocks[0].instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId duv = addDf(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId dt0 =
        addDf(ValueType::f32Ty(4u),
              SampleTex{.sampler = SamplerId{0u}, .kind = SampleKind::Plain, .coord = duv});
    (void)addDf(ValueType::voidTy(), StoreOutput{OutputId{0u}, dt0});

    drawshader::ShaderSourceContext depthCtx{};
    depthCtx.textures[0] = true;
    depthCtx.fetch4SamplerMask = 1u;
    depthCtx.sampledDepthTextureMask = 1u;
    lowerRuntimeAbi(depthFsMod, nullptr, depthCtx);

    const auto depthMsl = tryEmitRuntimeMsl(depthFsMod);
    require(depthMsl.has_value() && depthMsl->find("depth2d<float>") != std::string::npos,
            "Depth+Fetch4 MSL emission must declare depth2d<float>");
    err = nil;
    auto depthMslSrc =
        dxmt9::metal_direct::adoptObjC([[NSString alloc] initWithBytes:depthMsl->data()
                                                                length:depthMsl->size()
                                                              encoding:NSUTF8StringEncoding]);
    auto depthMslLib = dxmt9::metal_direct::adoptObjC([dev newLibraryWithSource:depthMslSrc.get()
                                                                        options:nil
                                                                          error:&err]);
    require(depthMslLib && !err,
            "Apple Silicon Metal must compile Depth+Fetch4 depth2d::gather MSL");

    const auto depthAir =
        air::emitSsaIrToMetallib(depthFsMod, {.abiMode = air::AirAbiMode::RuntimeDirect});
    require(depthAir.has_value() && !depthAir->metallibBytes.empty(),
            "AIR Depth+Fetch4 PS emission must succeed");
    dispatch_data_t depthData =
        dispatch_data_create(depthAir->metallibBytes.data(), depthAir->metallibBytes.size(),
                             nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    err = nil;
    auto depthAirLib = dxmt9::metal_direct::adoptObjC([dev newLibraryWithData:depthData
                                                                        error:&err]);
    dispatch_release(depthData);
    require(depthAirLib && !err,
            "Apple Silicon Metal must accept AIR Depth+Fetch4 gather_depth_2d metallib");

    // 6) Programmable PS point sprite (`[[point_coord]]`) compiles on Apple Silicon for BOTH
    // Direct AIR (`air.point_coord`) and MSL (`[[point_coord]]`).
    IrModule spriteFsMod{};
    spriteFsMod.stage = d3d9bc::D3DShaderStage::Pixel;
    spriteFsMod.major = 2u;
    spriteFsMod.minor = 0u;
    spriteFsMod.inputs.push_back(InputDecl{.id = InputId{0u},
                                           .registerIndex = 0u,
                                           .locationIndex = 2u,
                                           .semantic = InputSemantic::Texcoord,
                                           .usage = 5u,
                                           .usageIndex = 0u,
                                           .centroid = false,
                                           .type = ValueType::f32Ty(4u)});
    spriteFsMod.outputs.push_back(OutputDecl{.id = OutputId{0u},
                                             .registerIndex = 0u,
                                             .locationIndex = 0u,
                                             .semantic = OutputSemantic::Color,
                                             .usage = 0u,
                                             .usageIndex = 0u,
                                             .type = ValueType::f32Ty(4u)});
    BasicBlock sbb{};
    sbb.id = BlockId{0u};
    sbb.label = "entry";
    sbb.terminator = Return{};
    spriteFsMod.blocks.push_back(sbb);
    auto addSf = [&](ValueType ty, InstPayload payload) -> ValueId {
      const u32 id = static_cast<u32>(spriteFsMod.instructions.size());
      IrInstruction inst{};
      inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
      inst.type = ty;
      inst.payload = std::move(payload);
      spriteFsMod.instructions.push_back(std::move(inst));
      spriteFsMod.blocks[0].instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId st0 = addSf(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    (void)addSf(ValueType::voidTy(), StoreOutput{OutputId{0u}, st0});

    drawshader::ShaderSourceContext spriteCtx{};
    spriteCtx.pointSpriteEnable = true;
    lowerRuntimeAbi(spriteFsMod, nullptr, spriteCtx);

    const auto spriteMsl = tryEmitRuntimeMsl(spriteFsMod);
    require(spriteMsl.has_value() && spriteMsl->find("[[point_coord]]") != std::string::npos,
            "Programmable PS point sprite MSL emission must declare [[point_coord]]");
    err = nil;
    auto spriteMslSrc =
        dxmt9::metal_direct::adoptObjC([[NSString alloc] initWithBytes:spriteMsl->data()
                                                                length:spriteMsl->size()
                                                              encoding:NSUTF8StringEncoding]);
    auto spriteMslLib = dxmt9::metal_direct::adoptObjC([dev newLibraryWithSource:spriteMslSrc.get()
                                                                         options:nil
                                                                           error:&err]);
    require(spriteMslLib && !err,
            "Apple Silicon Metal must compile programmable PS [[point_coord]] MSL");

    require(spriteFsMod.abiContract.has_value() && spriteFsMod.abiContract->usesPointCoordInput,
            "lowerRuntimeAbi must mark usesPointCoordInput for programmable PS point sprites");
    const auto spriteAir =
        air::emitSsaIrToMetallib(spriteFsMod, {.abiMode = air::AirAbiMode::RuntimeDirect});
    require(spriteAir.has_value() && !spriteAir->metallibBytes.empty(),
            "AIR programmable PS point sprite emission must succeed");
    dispatch_data_t spriteData =
        dispatch_data_create(spriteAir->metallibBytes.data(), spriteAir->metallibBytes.size(),
                             nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    err = nil;
    auto spriteAirLib = dxmt9::metal_direct::adoptObjC([dev newLibraryWithData:spriteData
                                                                         error:&err]);
    dispatch_release(spriteData);
    require(spriteAirLib && !err,
            "Apple Silicon Metal must accept AIR programmable PS air.point_coord metallib");
  }
}

// ---------------------------------------------------------------------------
// Phase 3A: Live Shadow-Pass Hoist Execution + Targeted Texture Upload DAG
// ---------------------------------------------------------------------------
class HoistFakeOps final : public DirectMetalBackendOps {
public:
  struct OpenedPass {
    std::array<core::Handle, 4> rts{};
    core::Handle ds{};
  };
  std::vector<OpenedPass> openedPasses;
  std::vector<u32> drawPrimitiveCounts;

  bool openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
                      const PendingClearState*, ActivePassWriteTextures& writesOut, std::uint8_t,
                      bool) override {
    openedPasses.push_back({rts, ds});
    writesOut = {};
    for (auto h : rts) {
      if (h) writesOut.owningTextures[writesOut.count++] = resolveOwningTextureId(h);
    }
    if (ds) writesOut.owningTextures[writesOut.count++] = resolveOwningTextureId(ds);
    return true;
  }
  void closeRenderPass() override {}
  bool emitImmediateClear(const D9CCommandChunkWireClear&, std::span<const D9CRect>,
                          const std::array<core::Handle, 4>&, core::Handle, const D9CViewport&,
                          const D9CRect&, bool) override {
    return true;
  }
  std::uint64_t resolveOwningTextureId(core::Handle h) const override { return h.value * 10u; }
  PendingClearEligibilityInput resolveAttachmentClearFacts(const std::array<core::Handle, 4>& rts,
                                                           core::Handle ds, u32 flags,
                                                           const D9CViewport&, const D9CRect&,
                                                           bool) const override {
    PendingClearEligibilityInput f{};
    f.requestedAspects = static_cast<std::uint8_t>(flags & 7u);
    f.viewportCoversAttachment = true;
    f.scissorCoversAttachment = true;
    f.preservesUnclearedAspects = true;
    for (auto rt : rts) {
      if (rt) f.backingPresentAspects |= 1u;
    }
    if (ds) f.backingPresentAspects |= (2u | 4u);
    return f;
  }
  bool flushDirtyBindingsAndDraw(DirectEncodeState&, u32, const D9CCommandChunkWireDrawHeader& hdr,
                                 std::span<const DirectWireHandleRef>,
                                 std::span<const DirectWireBufferSnapshot>,
                                 const DirectUpData&) override {
    drawPrimitiveCounts.push_back(hdr.primitiveCount);
    return true;
  }
  bool emitSurfaceOp(u32, std::span<const std::byte>, std::span<const DirectWireHandleRef>,
                     const DirectUpdateTextureDirtySnapshot* = nullptr) override {
    return true;
  }
  bool emitQueryIssue(std::span<const std::byte>, std::span<const DirectWireHandleRef>,
                      std::uint64_t) override {
    return true;
  }
  bool emitReadback(std::span<const std::byte>, std::span<const DirectWireHandleRef>) override {
    return true;
  }
  bool emitPresentTail(std::span<const std::byte>, std::span<const DirectWireHandleRef>,
                       std::uint64_t, std::uint64_t) override {
    return true;
  }
  bool commitSubCommandBuffer(bool, std::uint64_t, bool, std::uint64_t) override { return true; }
  bool drainCommittedPrefixFence() override { return true; }
};

struct LocalChunkBuilder {
  DirectWireSlabPool pool{1u};
  ValidatedWireChunk chunk{};
  std::vector<D9CCommandChunkWireRecordHeader> records;
  std::vector<std::byte> arena;

  LocalChunkBuilder() {
    chunk.chunkSeqId = 1u;
    // Handle table:
    // 0: RT0 (h=2)
    // 1: DS0 (h=3)
    // 2: DS1 shadow map (h=4)
    // 3: TexUnrelated (h=5)
    for (std::uint64_t hVal : {2u, 3u, 4u, 5u}) {
      DirectWireHandleRef ref{};
      ref.handle = core::Handle{hVal};
      chunk.handles.push_back(ref);
    }
  }
  ~LocalChunkBuilder() {
    if (!chunk.slab.empty()) {
      require(chunk.slab.finishDecode(), "finishDecode failed");
      require(pool.release(std::move(chunk.slab)), "slab release failed");
    }
  }
  void add(u32 type, std::vector<std::byte> payload) {
    while (arena.size() % 8u != 0u)
      arena.push_back(std::byte{});
    records.push_back({type, 0u, static_cast<u32>(arena.size()), static_cast<u32>(payload.size()),
                       0u, 0u, 0u, 0u});
    arena.insert(arena.end(), payload.begin(), payload.end());
  }
  ValidatedWireChunk& build() {
    D9CCommandChunkWireHeader h{2u,
                                48u,
                                32u,
                                16u,
                                48u,
                                static_cast<u32>(records.size()),
                                0u,
                                0u,
                                static_cast<u32>(48u + records.size() * 32u),
                                static_cast<u32>(arena.size()),
                                0u,
                                0u};
    auto slab = pool.tryAcquire(h.payloadArenaOffset + arena.size());
    require(slab.has_value(), "slab acquire failed");
    chunk.slab = std::move(*slab);
    std::memcpy(chunk.slab.data(), &h, sizeof(h));
    if (!records.empty()) {
      std::memcpy(chunk.slab.data() + 48u, records.data(), records.size() * 32u);
    }
    if (!arena.empty()) {
      std::memcpy(chunk.slab.data() + h.payloadArenaOffset, arena.data(), arena.size());
    }
    chunk.recordCount = h.recordCount;
    chunk.handleCount = static_cast<u32>(chunk.handles.size());
    chunk.sectionsValidated = true;
    return chunk;
  }
};

void testPhase3ALiveShadowHoistAndTargetedUploadDag() {
  // 1) Live shadow-pass hoist execution:
  //    Original: [P0: RT0+DS0 (prim=11)] -> [P1: shadow DS1 depth-only (prim=22)] -> [P2: RT0+DS0 (prim=33)]
  //    Hoisted:  [P1: DS1 (prim=22)] -> [P0+P2 coalesced on RT0+DS0 (prim=11, 33)] => 2 passes instead of 3!
  {
    LocalChunkBuilder b;
    D9CCommandChunkWireRenderTargetBinding rt0{0u, 1u, 0u, 0u};
    D9CCommandChunkWireRenderTargetBinding rtNull{0u, 1u, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX, 0u};
    D9CCommandChunkWireDepthStencilBinding ds0{1u, 1u};
    D9CCommandChunkWireDepthStencilBinding dsShadow{1u, 2u};
    const std::array<D9CCommandChunkWireRenderState, 2> zStates{{
        {core::RS_Z_ENABLE, 1u},
        {core::RS_Z_WRITE_ENABLE, 1u},
    }};

    auto p0 = makeDrawPacket({{1u, sizeof(D9CCommandChunkWireRenderState), 2u, toBytes(zStates)},
                              makeSection(7u, rt0),
                              makeSection(8u, ds0)});
    {
      D9CCommandChunkWireDrawHeader dh{};
      std::memcpy(&dh, p0.data(), sizeof(dh));
      dh.primitiveCount = 11u;
      std::memcpy(p0.data(), &dh, sizeof(dh));
    }
    b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, std::move(p0));

    auto p1 = makeDrawPacket({makeSection(7u, rtNull), makeSection(8u, dsShadow)});
    {
      D9CCommandChunkWireDrawHeader dh{};
      std::memcpy(&dh, p1.data(), sizeof(dh));
      dh.primitiveCount = 22u;
      std::memcpy(p1.data(), &dh, sizeof(dh));
    }
    b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, std::move(p1));

    auto p2 = makeDrawPacket({makeSection(7u, rt0), makeSection(8u, ds0)});
    {
      D9CCommandChunkWireDrawHeader dh{};
      std::memcpy(&dh, p2.data(), sizeof(dh));
      dh.primitiveCount = 33u;
      std::memcpy(p2.data(), &dh, sizeof(dh));
    }
    b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, std::move(p2));

    auto& chunk = b.build();
    DirectMetalEncoder enc;
    enc.state().bindToCurrentThread();
    DirectEncodeDefaults defs{};
    defs.renderTarget0 = core::Handle{2u};
    defs.depthStencil = core::Handle{3u};
    enc.state().applyDefaults(defs);

    HoistFakeOps ops;
    DirectEncodeChunkOptions opts{};
    opts.midChunkPolicy = MidChunkCommitPolicy::Off;
    const auto res = enc.encodeWireChunk(chunk, ops, opts);
    require(res.succeeded, "live shadow hoist chunk encode must succeed");
    require(res.hoistedShadowPasses == 1u, "expected 1 live hoisted shadow pass");
    require(res.coalescedSplitPasses == 1u, "expected 1 coalesced main-pass split");
    require(ops.openedPasses.size() == 2u,
            "hoisted replay must merge P0+P2 into 1 pass (2 total passes instead of 3)");
    require(ops.openedPasses[0].ds == core::Handle{4u} && !ops.openedPasses[0].rts[0],
            "pass 0 must be hoisted shadow pass on DS1");
    require(ops.openedPasses[1].rts[0] == core::Handle{2u} &&
                ops.openedPasses[1].ds == core::Handle{3u},
            "pass 1 must be coalesced main pass on RT0+DS0");
    require(ops.drawPrimitiveCounts.size() == 3u && ops.drawPrimitiveCounts[0] == 22u &&
                ops.drawPrimitiveCounts[1] == 11u && ops.drawPrimitiveCounts[2] == 33u,
            "draw execution order must be [P1(22), P0(11), P2(33)]");
    require(enc.state().renderTargets[0] == core::Handle{2u} &&
                enc.state().depthStencil == core::Handle{3u},
            "post-chunk logical D3D9 state must match original end-of-chunk state");
  }

  // 2) Targeted UPLOAD_TEXTURE_SUBRESOURCE in ChunkPassDag:
  //    Upload to unrelated texture (handle index 3, h=5) between draw on RT0 and full Clear of RT0
  //    must NOT emit EventKind::Barrier and MUST preserve RT0 colorDiscardMask (DontCare).
  {
    LocalChunkBuilder b;
    D9CCommandChunkWireRenderTargetBinding rt0{0u, 1u, 0u, 0u};
    b.add(D9C_COMMAND_RECORD_DRAW_PRIMITIVE, makeDrawPacket({makeSection(7u, rt0)}));

    D9CCommandRecordUploadTextureSubresource up{};
    up.textureHandleIndex = 3u;  // unrelated texture h=5
    up.byteSize = 64u;
    up.rowPitch = 16u;
    up.width = 4u;
    up.height = 4u;
    b.add(D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE, toBytes(up));

    D9CCommandChunkWireClear clr{};
    clr.flags = 1u;
    clr.colorARGB = 0xff000000u;
    b.add(D9C_COMMAND_RECORD_CLEAR, toBytes(clr));

    auto& chunk = b.build();
    DirectEncodeState initState;
    initState.bindToCurrentThread();
    initState.renderTargets[0] = core::Handle{2u};

    ChunkPassDag dag;
    const bool built = dag.build(
        std::span<const std::byte>(chunk.slab.data(), chunk.slab.size()),
        std::span<const DirectWireHandleRef>(chunk.handles), chunk.recordCount, initState, true,
        false, 0u, false, [](core::Handle h) { return h.value * 10u; },
        [](core::Handle h) { return h.value * 10u; },
        [](core::Handle, core::Handle, u32) { return 0u; },
        [](const std::array<core::Handle, 4>&, core::Handle, u32 flags, const D9CViewport&,
           const D9CRect&, bool) {
          PendingClearEligibilityInput f{};
          f.requestedAspects = static_cast<std::uint8_t>(flags & 7u);
          f.backingPresentAspects = 1u;
          f.viewportCoversAttachment = true;
          f.scissorCoversAttachment = true;
          f.preservesUnclearedAspects = true;
          return f;
        });
    require(built && dag.valid(), "ChunkPassDag with targeted texture upload must build");
    bool sawBarrier = false;
    bool sawTargetedSurfaceOp = false;
    for (const auto& ev : dag.events()) {
      if (ev.kind == ChunkPassDag::EventKind::Barrier) sawBarrier = true;
      if (ev.kind == ChunkPassDag::EventKind::SurfaceOp && ev.surfDstOwningTex == 50u) {
        sawTargetedSurfaceOp = true;
      }
    }
    require(!sawBarrier, "UPLOAD_TEXTURE_SUBRESOURCE must not emit global EventKind::Barrier");
    require(sawTargetedSurfaceOp,
            "UPLOAD_TEXTURE_SUBRESOURCE must emit targeted SurfaceOp for uploaded texture");
    const PassDagHints* h = dag.findHintsForDrawRecord(0u);
    require(h && h->valid && (h->colorDiscardMask & 1u) != 0u,
            "RT0 DontCare liveness must survive unrelated UPLOAD_TEXTURE_SUBRESOURCE");
  }
}

// ---------------------------------------------------------------------------
// Phase 3B: Live Apple Silicon Metal 4 GPU Pixel Oracle with REAL Translated D3D9 PS
// ---------------------------------------------------------------------------
void testPhase3BTranslatedD3d9SubpassFusionLiveGpuOracle() {
  // Real D3DBC ps_3_0 shader:
  //   ps_3_0
  //   dcl_texcoord0 v0.xyzw
  //   dcl_2d s0
  //   texld r0, v0, s0
  //   add r0, r0, c0
  //   mov oC0, r0
  //   end
  constexpr u32 kD3DSPR_INPUT = 1u;
  const std::vector<u32> psWords = {
      0xFFFF0300u,
      makeInst(kD3DSIO_DCL, 2u),
      0x80000005u,  // D3DDECLUSAGE_TEXCOORD, usageIndex 0
      makeDst(kD3DSPR_INPUT, 0u, 0xFu),
      makeInst(kD3DSIO_DCL, 2u),
      0x90000000u,  // D3DSTT_2D (2 << 27) | bit31
      makeDst(kD3DSPR_SAMPLER, 0u, 0xFu),
      makeInst(kD3DSIO_TEX, 3u),
      makeDst(kD3DSPR_TEMP, 0u, 0xFu),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeSrc(kD3DSPR_SAMPLER, 0u),
      makeInst(kD3DSIO_ADD, 3u),
      makeDst(kD3DSPR_TEMP, 0u, 0xFu),
      makeSrc(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_CONST, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_COLOROUT, 0u, 0xFu),
      makeSrc(kD3DSPR_TEMP, 0u),
      kD3DSIO_END,
  };
  const core::ShaderRef psRef = makeShaderRef(0x3B000001ull, psWords);

  drawshader::ShaderSourceContext dramCtx{};
  dramCtx.pixelShader = psRef;
  dramCtx.textures[0] = true;
  dramCtx.textureTypes[0] = core::TextureType::TwoD;
  dramCtx.fogActive = false;
  dramCtx.alphaTestActive = false;
  dramCtx.useFunctionConstants = false;
  dramCtx.vsOutLayout.texcoordMask = 1u;
  dramCtx.vsOutLayout.color = false;
  dramCtx.vsOutLayout.secondaryColor = false;
  dramCtx.vsOutLayout.fogFactor = false;
  dramCtx.vsOutLayout.pointSize = false;

  drawshader::ShaderSourceContext fusedCtx = dramCtx;
  fusedCtx.fusedTileInputSamplers[0] = 0u;
  fusedCtx.fusedTileLogicalSlots[0] = 1u;

  const std::string dramFsMsl = translator::makeTranslatedFragmentSource(psRef, dramCtx).value();
  const std::string fusedFsMsl = translator::makeTranslatedFragmentSource(psRef, fusedCtx).value();

  require(dramFsMsl.find("tex0.sample(samp0") != std::string::npos,
          "DRAM translated PS must sample tex0");
  require(fusedFsMsl.find("dxmt9_tile_color_in [[color(1)]]") != std::string::npos,
          "Fused translated PS must declare [[color(1)]] tile input");
  require(fusedFsMsl.find("tex0.sample(") == std::string::npos,
          "Fused translated PS must NOT sample tex0 from DRAM");
  require(fusedFsMsl.find("texture2d<float> tex0") == std::string::npos,
          "Fused translated PS must NOT declare texture2d tex0 parameter");

  // Verify ShaderVariantKey hashes distinguish fused vs non-fused PSOs.
  pipeline::ShaderVariantKey kDram{};
  kDram.hash = 0x1234u;
  pipeline::ShaderVariantKey kFused = kDram;
  kFused.fusedTileInputSamplers[0] = 0u;
  kFused.fusedTileLogicalSlots[0] = 1u;
  kFused.usesColorAttachmentMapping = true;
  require(pipeline::ShaderVariantKeyHash{}(kDram) != pipeline::ShaderVariantKeyHash{}(kFused),
          "ShaderVariantKeyHash must isolate fused subpass PSOs from DRAM PSOs");

  // Plan the fusion via planMultiSubpassTbdrFusion.
  MultiSubpassFusionRequest req{};
  req.stageCount = 2u;
  req.stages[0].pass.kind = ChunkPassDag::EventKind::Pass;
  req.stages[0].pass.rtHandles[0] = 100u;
  req.stages[0].pass.rtOwningTex[0] = 1000u;
  req.stages[0].rts[0] = {100u, 1000u, 64u, 64u, 1u, true, false};
  req.stages[1].pass.kind = ChunkPassDag::EventKind::Pass;
  req.stages[1].pass.rtHandles[0] = 200u;
  req.stages[1].pass.rtOwningTex[0] = 2000u;
  req.stages[1].pass.sampledTexCount = 1u;
  req.stages[1].pass.sampledTexIds[0] = 1000u;
  req.stages[1].rts[0] = {200u, 2000u, 64u, 64u, 1u, false, true};
  req.stages[1].tileReadCount = 1u;
  req.stages[1].tileReadOwningIds = {1000u, 0u, 0u, 0u};
  req.stages[1].readsOnlyPixelAligned1To1 = true;
  const auto plan = planMultiSubpassTbdrFusion(req);
  require(plan.eligible && plan.tileReadLogicalSlot[1][0] == 1u &&
              plan.logicalToPhysical[1][1] == 0u && (plan.elidedStorePhysicalMask & 1u) != 0u,
          "MultiSubpassFusionPlan must fuse producer->consumer with DontCare on physical slot 0");

  // Execute BOTH the real translated DRAM PS (2 passes) and the real translated Fused PS (1 pass,
  // MTLStoreActionDontCare on intermediate, applyColorAttachmentMap) on live Apple Silicon!
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
      require(dev != nil, "MTLCreateSystemDefaultDevice failed");
      if (![dev supportsFamily:MTLGPUFamilyMetal4]) {
        return;
      }

      // Pair a fullscreen VS using the exact same ShaderPrelude VSOut struct as the translated FS.
      shaders::ShaderPreludeOptions preludeOpts{};
      preludeOpts.vsOutLayout = dramCtx.vsOutLayout;
      const std::string prodSrc = shaders::makeShaderPrelude(preludeOpts) + R"MSL(
vertex VSOut dxmt9_fsq_vs(uint vid [[vertex_id]]) {
  constexpr float2 pos[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
  constexpr float2 uv[3]  = { float2(0.0f, 1.0f),   float2(2.0f, 1.0f),  float2(0.0f, -1.0f) };
  VSOut o{};
  o.position = float4(pos[vid], 0.0f, 1.0f);
  o.texcoord0 = float4(uv[vid], 0.0f, 1.0f);
  return o;
}
fragment float4 dxmt9_prod_fs(VSOut in [[stage_in]]) {
  return float4(saturate(in.texcoord0.x) * 0.5f, saturate(in.texcoord0.y) * 0.5f, 0.25f, 1.0f);
}
)MSL";

      MTL4CompilerDescriptor* cd = [[MTL4CompilerDescriptor new] autorelease];
      NSError* err = nil;
      auto compiler = dxmt9::metal_direct::adoptObjC([dev newCompilerWithDescriptor:cd error:&err]);
      require(compiler && !err, "MTL4Compiler init failed");

      auto compileLib = [&](const std::string& src) {
        MTLCompileOptions* opts = [[MTLCompileOptions new] autorelease];
        opts.languageVersion = MTLLanguageVersion3_2;
        MTL4LibraryDescriptor* ld = [[MTL4LibraryDescriptor new] autorelease];
        ld.source = [[[NSString alloc] initWithBytes:src.data()
                                              length:src.size()
                                            encoding:NSUTF8StringEncoding] autorelease];
        ld.options = opts;
        NSError* lErr = nil;
        auto lib = dxmt9::metal_direct::adoptObjC([compiler.get() newLibraryWithDescriptor:ld
                                                                                     error:&lErr]);
        if (!lib || lErr) {
          std::fprintf(stderr, "Translated MSL compile error: %s\n%s\n",
                       lErr ? lErr.localizedDescription.UTF8String : "nil", src.c_str());
          std::exit(1);
        }
        return lib;
      };

      auto prodLib = compileLib(prodSrc);
      auto dramFsLib = compileLib(dramFsMsl);
      auto fusedFsLib = compileLib(fusedFsMsl);

      auto makePso = [&](id<MTLLibrary> fsLib, NSString* fsName, bool twoAttach, bool inherited) {
        MTL4RenderPipelineDescriptor* pso4 = [[MTL4RenderPipelineDescriptor new] autorelease];
        MTL4LibraryFunctionDescriptor* vfd = [[MTL4LibraryFunctionDescriptor new] autorelease];
        vfd.library = prodLib.get();
        vfd.name = @"dxmt9_fsq_vs";
        MTL4LibraryFunctionDescriptor* ffd = [[MTL4LibraryFunctionDescriptor new] autorelease];
        ffd.library = fsLib;
        ffd.name = fsName;
        pso4.vertexFunctionDescriptor = vfd;
        pso4.fragmentFunctionDescriptor = ffd;
        pso4.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        if (twoAttach) {
          pso4.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA8Unorm;
        }
        require(metal4::setPipelineColorAttachmentMappingInherited((__bridge void*)pso4, inherited),
                "setPipelineColorAttachmentMappingInherited failed");
        NSError* pErr = nil;
        auto pso = dxmt9::metal_direct::adoptObjC([compiler.get()
            newRenderPipelineStateWithDescriptor:pso4
                             compilerTaskOptions:nil
                                           error:&pErr]);
        if (!pso || pErr) {
          std::fprintf(stderr, "MTL4 PSO error (%s): %s\n", fsName.UTF8String,
                       pErr ? pErr.localizedDescription.UTF8String : "nil");
          std::exit(1);
        }
        return pso;
      };

      auto psoProdRef = makePso(prodLib.get(), @"dxmt9_prod_fs", false, false);
      auto psoConsDram = makePso(dramFsLib.get(), @"dxmt9_fs", false, false);
      auto psoProdFused = makePso(prodLib.get(), @"dxmt9_prod_fs", true, true);
      auto psoConsFused = makePso(fusedFsLib.get(), @"dxmt9_fs", true, true);

      constexpr NSUInteger kW = 64;
      constexpr NSUInteger kH = 64;
      MTLTextureDescriptor* td =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                             width:kW
                                                            height:kH
                                                         mipmapped:NO];
      td.storageMode = MTLStorageModeShared;
      td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;

      auto texInterRef = dxmt9::metal_direct::adoptObjC([dev newTextureWithDescriptor:td]);
      auto texOutRef = dxmt9::metal_direct::adoptObjC([dev newTextureWithDescriptor:td]);
      auto texInterFused = dxmt9::metal_direct::adoptObjC([dev newTextureWithDescriptor:td]);
      auto texOutFused = dxmt9::metal_direct::adoptObjC([dev newTextureWithDescriptor:td]);

      // PsConsts buffer (slot 0): c0 = (0.25, 0.125, 0.375, 0.0)
      const NSUInteger psConstsBytes = 4096u;
      auto psConstsBuf =
          dxmt9::metal_direct::adoptObjC([dev newBufferWithLength:psConstsBytes
                                                          options:MTLResourceStorageModeShared]);
      std::memset(psConstsBuf.get().contents, 0, psConstsBytes);
      float* c0 = static_cast<float*>(psConstsBuf.get().contents);
      c0[0] = 0.25f;
      c0[1] = 0.125f;
      c0[2] = 0.375f;
      c0[3] = 0.0f;

      // FsVolatile buffer (slot 5): zeroed
      auto fsVolBuf =
          dxmt9::metal_direct::adoptObjC([dev newBufferWithLength:64u
                                                          options:MTLResourceStorageModeShared]);
      std::memset(fsVolBuf.get().contents, 0, 64u);

      MTLSamplerDescriptor* sd = [[MTLSamplerDescriptor new] autorelease];
      sd.minFilter = MTLSamplerMinMagFilterNearest;
      sd.magFilter = MTLSamplerMinMagFilterNearest;
      sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
      sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
      sd.supportArgumentBuffers = YES;
      auto samp0 = dxmt9::metal_direct::adoptObjC([dev newSamplerStateWithDescriptor:sd]);

      auto q4 = dxmt9::metal_direct::adoptObjC([dev newMTL4CommandQueue]);
      auto alloc = dxmt9::metal_direct::adoptObjC([dev newCommandAllocator]);
      auto cb4 = dxmt9::metal_direct::adoptObjC([dev newCommandBuffer]);
      MTL4ArgumentTableDescriptor* atd = [[MTL4ArgumentTableDescriptor new] autorelease];
      atd.maxBufferBindCount = 8;
      atd.maxTextureBindCount = 4;
      atd.maxSamplerStateBindCount = 4;
      auto fsTableDram = dxmt9::metal_direct::adoptObjC([dev newArgumentTableWithDescriptor:atd
                                                                                      error:&err]);
      auto fsTableFused = dxmt9::metal_direct::adoptObjC([dev newArgumentTableWithDescriptor:atd
                                                                                       error:&err]);
      require(q4 && alloc && cb4 && fsTableDram && fsTableFused && !err,
              "Metal 4 queue/tables init failed");

      MTLResidencySetDescriptor* rsd = [[MTLResidencySetDescriptor new] autorelease];
      rsd.initialCapacity = 16;
      auto resSet = dxmt9::metal_direct::adoptObjC([dev newResidencySetWithDescriptor:rsd
                                                                                error:&err]);
      require(resSet && !err, "ResidencySet init failed");
      [resSet.get() addAllocation:texInterRef.get()];
      [resSet.get() addAllocation:texOutRef.get()];
      [resSet.get() addAllocation:texInterFused.get()];
      [resSet.get() addAllocation:texOutFused.get()];
      [resSet.get() addAllocation:psConstsBuf.get()];
      [resSet.get() addAllocation:fsVolBuf.get()];
      [resSet.get() commit];
      [q4.get() addResidencySet:resSet.get()];

      auto doneEv = dxmt9::metal_direct::adoptObjC([dev newSharedEvent]);
      [cb4.get() beginCommandBufferWithAllocator:alloc.get()];
      [cb4.get() useResidencySet:resSet.get()];

      // --- Reference: 2 DRAM render passes using translated DRAM PS ---
      {
        MTL4RenderPassDescriptor* rp0 = [[MTL4RenderPassDescriptor new] autorelease];
        rp0.colorAttachments[0].texture = texInterRef.get();
        rp0.colorAttachments[0].loadAction = MTLLoadActionClear;
        rp0.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTL4RenderCommandEncoder> enc0 = [cb4.get() renderCommandEncoderWithDescriptor:rp0];
        [enc0 setRenderPipelineState:psoProdRef.get()];
        [enc0 drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc0 endEncoding];

        MTL4RenderPassDescriptor* rp1 = [[MTL4RenderPassDescriptor new] autorelease];
        rp1.colorAttachments[0].texture = texOutRef.get();
        rp1.colorAttachments[0].loadAction = MTLLoadActionClear;
        rp1.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTL4RenderCommandEncoder> enc1 = [cb4.get() renderCommandEncoderWithDescriptor:rp1];
        [enc1 barrierAfterQueueStages:MTLStageFragment
                         beforeStages:MTLStageFragment
                    visibilityOptions:MTL4VisibilityOptionDevice];
        [fsTableDram.get() setAddress:psConstsBuf.get().gpuAddress atIndex:0];
        [fsTableDram.get() setAddress:fsVolBuf.get().gpuAddress atIndex:5];
        [fsTableDram.get() setTexture:texInterRef.get().gpuResourceID atIndex:0];
        [fsTableDram.get() setSamplerState:samp0.get().gpuResourceID atIndex:0];
        [enc1 setArgumentTable:fsTableDram.get() atStages:MTLRenderStageFragment];
        [enc1 setRenderPipelineState:psoConsDram.get()];
        [enc1 drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc1 endEncoding];
      }

      // --- Fused: 1 Metal 4 TBDR render pass using REAL translated tile-input PS ---
      {
        MTL4RenderPassDescriptor* rpFused = [[MTL4RenderPassDescriptor new] autorelease];
        require(metal4::setRenderPassSupportColorAttachmentMapping((__bridge void*)rpFused, true),
                "setRenderPassSupportColorAttachmentMapping failed");
        rpFused.colorAttachments[0].texture = texInterFused.get();
        rpFused.colorAttachments[0].loadAction = MTLLoadActionClear;
        rpFused.colorAttachments[0].storeAction = MTLStoreActionDontCare;
        rpFused.colorAttachments[1].texture = texOutFused.get();
        rpFused.colorAttachments[1].loadAction = MTLLoadActionClear;
        rpFused.colorAttachments[1].storeAction = MTLStoreActionStore;

        id<MTL4RenderCommandEncoder> encFused =
            [cb4.get() renderCommandEncoderWithDescriptor:rpFused];
        // Subpass 0 (producer): logical 0 -> physical 0
        require(metal4::applyColorAttachmentMap((__bridge void*)encFused, plan.logicalToPhysical[0],
                                                8u),
                "applyColorAttachmentMap (producer) failed");
        [encFused setRenderPipelineState:psoProdFused.get()];
        [encFused drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];

        // Subpass 1 (consumer): logical 0 -> physical 1, logical 1 ([[color(1)]]) -> physical 0
        require(metal4::applyColorAttachmentMap((__bridge void*)encFused, plan.logicalToPhysical[1],
                                                8u),
                "applyColorAttachmentMap (consumer) failed");
        [fsTableFused.get() setAddress:psConstsBuf.get().gpuAddress atIndex:0];
        [fsTableFused.get() setAddress:fsVolBuf.get().gpuAddress atIndex:5];
        [encFused setArgumentTable:fsTableFused.get() atStages:MTLRenderStageFragment];
        [encFused setRenderPipelineState:psoConsFused.get()];
        [encFused drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [encFused endEncoding];
      }

      [cb4.get() endCommandBuffer];
      id<MTL4CommandBuffer> cbs[1] = {cb4.get()};
      [q4.get() commit:cbs count:1];
      [q4.get() signalEvent:doneEv.get() value:1];
      require([doneEv.get() waitUntilSignaledValue:1 timeoutMS:5000],
              "Translated D3D9 subpass fusion GPU oracle timed out");

      std::vector<u32> refPixels(kW * kH, 0u);
      std::vector<u32> fusedPixels(kW * kH, 0u);
      [texOutRef.get() getBytes:refPixels.data()
                    bytesPerRow:kW * 4u
                     fromRegion:MTLRegionMake2D(0, 0, kW, kH)
                    mipmapLevel:0];
      [texOutFused.get() getBytes:fusedPixels.data()
                      bytesPerRow:kW * 4u
                       fromRegion:MTLRegionMake2D(0, 0, kW, kH)
                      mipmapLevel:0];

      std::size_t nonZero = 0u;
      for (std::size_t p = 0u; p < kW * kH; ++p) {
        if (refPixels[p] != 0u) ++nonZero;
        if (refPixels[p] != fusedPixels[p]) {
          std::fprintf(stderr,
                       "FAIL: translated D3D9 subpass fusion mismatch at pixel %zu: ref=0x%08x "
                       "fused=0x%08x\n",
                       p, refPixels[p], fusedPixels[p]);
          std::exit(1);
        }
      }
      require(nonZero == kW * kH, "translated D3D9 subpass fusion oracle must be non-trivial");

      [q4.get() removeResidencySet:resSet.get()];
    }
  }
}

}  // namespace

int main() {
  testPhase1Contracts();
  testPhase2ShaderAndAirContracts();
  testPhase3ALiveShadowHoistAndTargetedUploadDag();
  testPhase3BTranslatedD3d9SubpassFusionLiveGpuOracle();
  std::printf("PASS: phase123_fundamental_opt_prop_spec\n");
  return 0;
}
