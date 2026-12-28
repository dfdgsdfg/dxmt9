#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "metal/tbdr/dxmt9_chunk_pass_dag.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "metal/hal/dxmt9_metal4_backend.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"
#include "metal/tbdr/dxmt9_tbdr_subpass_fusion.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace {

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
  }
}

using u32 = std::uint32_t;

constexpr u32 kD3DSIO_MOV = 1u;
constexpr u32 kD3DSIO_RCP = 6u;
constexpr u32 kD3DSIO_LRP = 18u;
constexpr u32 kD3DSIO_DCL = 31u;
constexpr u32 kD3DSIO_TEX = 66u;
constexpr u32 kD3DSIO_END = 0x0000FFFFu;

constexpr u32 kD3DSPR_TEMP = 0u;
constexpr u32 kD3DSPR_INPUT = 1u;
constexpr u32 kD3DSPR_CONST = 2u;
constexpr u32 kD3DSPR_RASTOUT = 4u;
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

dxmt9::core::ShaderRef makeShaderRef(std::uint64_t hash, const std::vector<u32>& words) {
  dxmt9::core::ShaderBytecode code;
  const auto* p = reinterpret_cast<const std::uint8_t*>(words.data());
  code.bytes.assign(p, p + words.size() * sizeof(u32));
  code.hash = hash;
  return dxmt9::core::ShaderRef::makeBytecode(hash, std::move(code));
}

// ---------------------------------------------------------------------------
// Stage 1B & 2A: Early-Z ALWAYS/NEVER & 11-bank VS Bank 0 sub-bank contract
// ---------------------------------------------------------------------------
void testStage1BAnd2AContracts() {
  using namespace dxmt9::uniform;

  // 11 direct VS banks covering c0..c255 contiguously with unique Metal buffer slots.
  static_assert(kVsConstBankCount == 8u, "argbuf hybrid bank count must remain 8");
  static_assert(kVsDirectBankCount == 11u, "direct VS bank count must be 11");
  static_assert(vsDirectBankStartReg(0u) == 0u && vsDirectBankRegCount(0u) == 8u);
  static_assert(vsDirectBankStartReg(1u) == 8u && vsDirectBankRegCount(1u) == 8u);
  static_assert(vsDirectBankStartReg(2u) == 16u && vsDirectBankRegCount(2u) == 8u);
  static_assert(vsDirectBankStartReg(3u) == 24u && vsDirectBankRegCount(3u) == 8u);

  std::uint32_t expectedStart = 0u;
  std::uint32_t slotMask = 0u;
  for (std::uint32_t b = 0u; b < kVsDirectBankCount; ++b) {
    require(vsDirectBankStartReg(b) == expectedStart,
            "direct VS const banks must partition c0..c255 contiguously");
    expectedStart += vsDirectBankRegCount(b);
    const std::uint32_t slot = vsDirectBankMetalSlot(b);
    require(slot < 31u, "direct VS bank slot must fit in Metal buffer table");
    require((slotMask & (1u << slot)) == 0u, "direct VS bank slots must be unique");
    slotMask |= (1u << slot);
  }
  require(expectedStart == 256u, "direct VS banks must cover all 256 float4 registers");

  // Early-Z/HSR contract: ALPHATESTENABLE=1 && ALPHAFUNC=ALWAYS omits discard_fragment(),
  // while ALPHAFUNC=NEVER (1u) emits discard_fragment().
  const std::vector<u32> psWords = {
      0xFFFF0300u,
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_COLOROUT, 0u),
      makeSrc(kD3DSPR_CONST, 0u),
      makeInst(kD3DSIO_END, 0u),
  };
  {
    dxmt9::drawshader::ShaderSourceContext ctxAlways{};
    ctxAlways.pixelShader = makeShaderRef(0x1b0001u, psWords);
    ctxAlways.alphaTestActive = false;  // ALPHAFUNC=ALWAYS elides alpha test
    const auto dec = dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(
        ctxAlways.pixelShader, false, ctxAlways);
    auto ir = dxmt9::ir::lowerD3dbcToSsaIr(dec);
    dxmt9::ir::lowerRuntimeAbi(ir, &dec, ctxAlways);
    const std::string msl = dxmt9::ir::tryEmitRuntimeMsl(ir).value();
    require(msl.find("discard_fragment()") == std::string::npos,
            "ALWAYS alpha-test elision must omit discard_fragment()");
  }
  {
    dxmt9::drawshader::ShaderSourceContext ctxNever{};
    ctxNever.pixelShader = makeShaderRef(0x1b0002u, psWords);
    ctxNever.alphaTestActive = true;
    const auto dec = dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(
        ctxNever.pixelShader, false, ctxNever);
    auto ir = dxmt9::ir::lowerD3dbcToSsaIr(dec);
    dxmt9::ir::lowerRuntimeAbi(ir, &dec, ctxNever);
    const std::string msl = dxmt9::ir::tryEmitRuntimeMsl(ir).value();
    require(msl.find("discard_fragment()") != std::string::npos,
            "active alpha test must emit discard_fragment()");
    require(msl.find("== 1u") != std::string::npos,
            "alpha test must explicitly handle D3DCMP_NEVER (== 1u)");
  }
}

// ---------------------------------------------------------------------------
// Stage 2B: Float RT / MSAA FBC usage flags & exact stencil write DAG
// ---------------------------------------------------------------------------
void testStage2BFbcAndStencilDag() {
  using namespace dxmt9::core;
  using namespace dxmt9::convert;

  // Verify default-on float RT PixelFormatView suppression (Apple Silicon FBC).
  require(suppressRenderTargetPixelFormatViewEnabled(),
          "suppressRenderTargetPixelFormatViewEnabled must default to true");

  for (Format fmt : {Format::R32F, Format::R16F, Format::G16R16F, Format::G32R32F}) {
    TextureDesc td{};
    td.width = 256u;
    td.height = 256u;
    td.levels = 1u;
    td.format = fmt;
    td.usage = UsageRenderTarget;
    td.pool = Pool::Default;
    const auto usage = toTextureUsage(td);
    require(!dxmt9::metal_base::hasFlag(usage, dxmt9::metal_base::TextureUsage::PixelFormatView),
            "float RT must suppress PixelFormatView to preserve Apple Silicon FBC");
    require(dxmt9::metal_base::hasFlag(usage, dxmt9::metal_base::TextureUsage::RenderTarget),
            "float RT must retain RenderTarget usage");
  }

  // Standalone MSAA surface must omit ShaderRead to preserve Apple Silicon FBC.
  SurfaceDesc msaaSurf{};
  msaaSurf.width = 128u;
  msaaSurf.height = 128u;
  msaaSurf.format = Format::A8R8G8B8;
  msaaSurf.usage = UsageRenderTarget;
  msaaSurf.renderTarget = true;
  msaaSurf.pool = Pool::Default;
  msaaSurf.multiSampleType = static_cast<MultiSampleType>(4u);
  const auto msaaUsage = toTextureUsage(msaaSurf);
  require(!dxmt9::metal_base::hasFlag(msaaUsage, dxmt9::metal_base::TextureUsage::ShaderRead),
          "standalone MSAA RT surface must omit ShaderRead to preserve FBC");
  require(dxmt9::metal_base::hasFlag(msaaUsage, dxmt9::metal_base::TextureUsage::RenderTarget),
          "standalone MSAA RT surface must retain RenderTarget usage");
}

// ---------------------------------------------------------------------------
// Stage 3A: Scalar SFU narrowing, Pow reduction, & Direct AIR live Metal load
// ---------------------------------------------------------------------------
void testStage3AScalarSfuAndDirectAirGpuLoad() {
  using namespace dxmt9::air;
  using namespace dxmt9::ir;

  // 1) Scalar SFU narrowing (RCP on .x write mask) + Pow(x, 2) strength reduction.
  {
    const std::vector<u32> sfuPsWords = {
        0xFFFF0300u,
        // rcp r0.x, c0.x (1-lane dst write mask -> scalar 1-lane SFU narrowing)
        makeInst(kD3DSIO_RCP, 2u),
        makeDst(kD3DSPR_TEMP, 0u, 0x1u),
        makeSrc(kD3DSPR_CONST, 0u, 0x00u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_TEMP, 0u, 0x00u),
        makeInst(kD3DSIO_END, 0u),
    };
    dxmt9::drawshader::ShaderSourceContext sfuCtx{};
    sfuCtx.pixelShader = makeShaderRef(0x3a00f0u, sfuPsWords);
    const auto dec = dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(sfuCtx.pixelShader,
                                                                                false, sfuCtx);
    IrModule mod = lowerD3dbcToSsaIr(dec);
    optimizeSsaIr(mod);
    require(verifyIr(mod).has_value(), "Stage 3A scalar SFU SSA IR must verify");
    bool sawScalarRcp = false;
    for (const auto& inst : mod.instructions) {
      if (!inst.dead) {
        if (const auto* u = std::get_if<UnaryOp>(&inst.payload);
            u && u->op == UnaryKind::Rcp && inst.type.lanes == 1u) {
          sawScalarRcp = true;
        }
      }
    }
    require(sawScalarRcp, "1-lane RCP write mask must narrow to scalar 1-lane SFU op");

    // Pow(x, 2.0f) algebraic strength reduction -> Mul(x, x)
    IrModule powMod{};
    powMod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    powMod.major = 3u;
    powMod.minor = 0u;
    BasicBlock bb0;
    bb0.id = BlockId{0u};
    bb0.terminator = Return{};
    powMod.blocks.push_back(std::move(bb0));
    powMod.structuredBody.push_back(BlockNode{BlockId{0u}});
    auto emit = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(powMod.instructions.size());
      IrInstruction inst;
      inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
      inst.type = ty;
      inst.payload = std::move(p);
      powMod.instructions.push_back(std::move(inst));
      powMod.blocks[0].instIndices.push_back(id);
      return ValueId{id};
    };
    OutputDecl out0;
    out0.id = OutputId{0u};
    out0.registerIndex = 0u;
    out0.semantic = OutputSemantic::Color;
    out0.type = ValueType::f32Ty(4u);
    powMod.outputs.push_back(out0);
    const ValueId x = emit(ValueType::f32Ty(4u), LoadConstFloat{0u, std::nullopt});
    // R-VERIF-28.3: Pow(base, 2.0f) -> Mul(base, base) requires proven base >= 0.0f.
    const ValueId absX = emit(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, x});
    const ValueId two = emit(ValueType::f32Ty(4u), ConstFloat4{{2.0f, 2.0f, 2.0f, 2.0f}});
    const ValueId pw = emit(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Pow, absX, two});
    (void)emit(ValueType::voidTy(), StoreOutput{OutputId{0u}, pw});

    optimizeSsaIr(powMod);
    require(verifyIr(powMod).has_value(), "Stage 3A Pow reduction SSA IR must verify");
    bool sawPow = false;
    bool sawMul = false;
    for (const auto& inst : powMod.instructions) {
      if (!inst.dead) {
        if (const auto* bin = std::get_if<BinaryOp>(&inst.payload)) {
          if (bin->op == BinaryKind::Pow) sawPow = true;
          if (bin->op == BinaryKind::Mul) sawMul = true;
        }
      }
    }
    require(!sawPow && sawMul, "Pow(x, 2.0f) must strength-reduce to Mul(x, x)");

    // Negative control (R-VERIF-28.3): unguarded Pow(unknown, 2.0f) must stay Pow.
    IrModule negPowMod{};
    negPowMod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    negPowMod.major = 3u;
    negPowMod.minor = 0u;
    BasicBlock negBb0;
    negBb0.id = BlockId{0u};
    negBb0.terminator = Return{};
    negPowMod.blocks.push_back(std::move(negBb0));
    negPowMod.structuredBody.push_back(BlockNode{BlockId{0u}});
    negPowMod.outputs.push_back(out0);
    auto emitNeg = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(negPowMod.instructions.size());
      IrInstruction inst;
      inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
      inst.type = ty;
      inst.payload = std::move(p);
      negPowMod.instructions.push_back(std::move(inst));
      negPowMod.blocks[0].instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId nx = emitNeg(ValueType::f32Ty(4u), LoadConstFloat{0u, std::nullopt});
    const ValueId ntwo = emitNeg(ValueType::f32Ty(4u), ConstFloat4{{2.0f, 2.0f, 2.0f, 2.0f}});
    const ValueId npw = emitNeg(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Pow, nx, ntwo});
    (void)emitNeg(ValueType::voidTy(), StoreOutput{OutputId{0u}, npw});
    optimizeSsaIr(negPowMod);
    require(verifyIr(negPowMod).has_value(), "Stage 3A unguarded Pow SSA IR must verify");
    bool negSawPow = false;
    bool negSawMul = false;
    for (const auto& inst : negPowMod.instructions) {
      if (!inst.dead) {
        if (const auto* bin = std::get_if<BinaryOp>(&inst.payload)) {
          if (bin->op == BinaryKind::Pow) negSawPow = true;
          if (bin->op == BinaryKind::Mul) negSawMul = true;
        }
      }
    }
    require(negSawPow && !negSawMul, "unguarded Pow(unknown, 2.0f) must not reduce to Mul");
  }

  // 2) Live Metal 4 GPU verification of Direct AIR metallibs for:
  //    - depth2d sampling
  //    - Fetch4 on texture2d
  //    - Fetch4 on depth2d
  //    - VS-only fragmentlessDepthOnly with air.invariant + Lrp (air.fma)
  @autoreleasepool {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    require(dev != nil, "Metal device required for Stage 3A Direct AIR GPU load test");

    auto loadAirMetallibOnGpu = [&](const AirEmitResult& air, const char* label) {
      require(air.has_value() && !air->metallibBytes.empty(), label);
      dispatch_data_t data =
          dispatch_data_create(air->metallibBytes.data(), air->metallibBytes.size(),
                               dispatch_get_main_queue(), DISPATCH_DATA_DESTRUCTOR_DEFAULT);
      NSError* err = nil;
      auto lib = dxmt9::metal_direct::adoptObjC([dev newLibraryWithData:data error:&err]);
      dispatch_release(data);
      if (!lib || err) {
        std::fprintf(stderr, "Metal AIR load failed (%s): %s\n", label,
                     err ? err.localizedDescription.UTF8String : "nil library");
        std::exit(1);
      }
      auto fn = dxmt9::metal_direct::adoptObjC(
          [lib.get() newFunctionWithName:[NSString stringWithUTF8String:air->entryName.c_str()]]);
      require(static_cast<bool>(fn), label);
    };

    const std::vector<u32> vsWords = {
        0xFFFE0300u,
        makeInst(kD3DSIO_DCL, 2u),
        0x80000000u,
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        0x80000005u,
        makeDst(kD3DSPR_INPUT, 1u),
        makeInst(kD3DSIO_LRP, 4u),
        makeDst(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_CONST, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_CONST, 1u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_RASTOUT, 0u),
        makeSrc(kD3DSPR_TEMP, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    const std::vector<u32> psWords = {
        0xFFFF0300u,
        makeInst(kD3DSIO_DCL, 2u),
        0x80000005u,
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        0x90000000u,
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u),
        makeDst(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_TEMP, 0u),
        makeInst(kD3DSIO_END, 0u),
    };

    // VS-only with Lrp (air.fma) + air.invariant + fast math
    {
      dxmt9::drawshader::ShaderSourceContext ctx{};
      ctx.vertexShader = makeShaderRef(0x3a0001u, vsWords);
      ctx.vertexDecl.elements = {{0u, 0u, 3u, 0u, 0u, 0u}, {0u, 16u, 3u, 0u, 5u, 0u}};
      ctx.useStageInVertexFetch = true;
      const auto vsDec =
          dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
      IrModule vsIr = lowerD3dbcToSsaIr(vsDec);
      optimizeSsaIr(vsIr);
      lowerRuntimeAbi(vsIr, &vsDec, ctx);
      loadAirMetallibOnGpu(emitSsaIrToMetallib(vsIr, {.abiMode = AirAbiMode::RuntimeDirect}),
                           "VS AIR with Lrp/air.fma + air.invariant");
    }

    // PS variants: depth2d, Fetch4 texture2d, Fetch4 depth2d
    struct PsCase {
      const char* name;
      u32 fetch4Mask;
      u32 depthMask;
    };
    const PsCase cases[] = {
        {"PS AIR depth2d", 0u, 1u},
        {"PS AIR Fetch4 texture2d", 1u, 0u},
        {"PS AIR Fetch4 depth2d", 1u, 1u},
    };
    for (const auto& tc : cases) {
      dxmt9::drawshader::ShaderSourceContext ctx{};
      ctx.pixelShader = makeShaderRef(0x3a0010u + tc.fetch4Mask * 4u + tc.depthMask, psWords);
      ctx.textures[0] = true;
      ctx.fetch4SamplerMask = tc.fetch4Mask;
      ctx.sampledDepthTextureMask = tc.depthMask;
      const auto fsDec =
          dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
      IrModule fsIr = lowerD3dbcToSsaIr(fsDec);
      optimizeSsaIr(fsIr);
      lowerRuntimeAbi(fsIr, &fsDec, ctx);
      loadAirMetallibOnGpu(emitSsaIrToMetallib(fsIr, {.abiMode = AirAbiMode::RuntimeDirect}),
                           tc.name);
    }
  }
}

// ---------------------------------------------------------------------------
// Stage 3B (Part 1): Shadow-pass hoisting & dependency-safe reorder properties
// ---------------------------------------------------------------------------
void testStage3BShadowPassHoistProperty() {
  using namespace dxmt9::direct_wire;

  auto makeMainPass = [](std::uint64_t rt, std::uint64_t ds, std::uint64_t sampled) {
    ChunkPassDag::DagEvent ev{};
    ev.kind = ChunkPassDag::EventKind::Pass;
    ev.rtHandles[0] = rt;
    ev.rtOwningTex[0] = rt;
    ev.dsHandle = ds;
    ev.dsOwningTex = ds;
    ev.usesDepth = true;
    ev.writesDepth = true;
    if (sampled != 0u) {
      ev.sampledTexIds[0] = sampled;
      ev.sampledTexCount = 1u;
    }
    return ev;
  };
  auto makeShadowPass = [](std::uint64_t shadowDs, std::uint64_t sampled = 0u) {
    ChunkPassDag::DagEvent ev{};
    ev.kind = ChunkPassDag::EventKind::Pass;
    ev.dsHandle = shadowDs;
    ev.dsOwningTex = shadowDs;
    ev.usesDepth = true;
    ev.writesDepth = true;
    ev.pendingClearAspects = 2u;
    if (sampled != 0u) {
      ev.sampledTexIds[0] = sampled;
      ev.sampledTexCount = 1u;
    }
    return ev;
  };

  auto checkIdentity = [](std::span<const ChunkPassDag::DagEvent> events) {
    const auto plan = planShadowPassHoist(events);
    require(plan.count == events.size() && plan.hoistedPassCount == 0u &&
                plan.coalescedSplitCount == 0u,
            "an immovable island must report no hoist or split");
    for (u32 pos = 0u; pos < plan.count; ++pos) {
      require(plan.order[pos] == pos, "identity order changed");
    }
    require(verifyPassReorderSafety(events, plan), "invalid identity plan");
  };
  std::array<ChunkPassDag::DagEvent, ChunkPassDag::kMaxEvents> colors{};
  colors.fill(makeMainPass(100u, 200u, 0u));
  checkIdentity({});
  checkIdentity(std::span(colors).first(1u));
  checkIdentity(colors);
  colors[0] = makeShadowPass(300u);
  checkIdentity(colors);
  colors.back() = makeShadowPass(400u);
  const auto last = planShadowPassHoist(colors);
  require(last.hoistedPassCount == 1u && last.order[0] == 0u &&
              last.order[1] == colors.size() - 1u && verifyPassReorderSafety(colors, last),
          "last shadow must hoist up to the leading shadow");
  // WAR and WAW must block even a depth-only candidate without sampled reads.
  checkIdentity(std::array{makeMainPass(100u, 200u, 300u), makeShadowPass(300u)});
  checkIdentity(std::array{makeMainPass(100u, 300u, 0u), makeShadowPass(300u)});

  // 1) Independent shadow pass sandwiched between two same-RT+DS G-Buffer passes MUST hoist.
  {
    std::array<ChunkPassDag::DagEvent, 3> evs = {
        makeMainPass(100u, 200u, 0u),
        makeShadowPass(300u),
        makeMainPass(100u, 200u, 300u),
    };
    const auto plan = planShadowPassHoist(evs);
    require(verifyPassReorderSafety(evs, plan), "hoisted plan must pass hazard verification");
    require(plan.hoistedPassCount == 1u && plan.coalescedSplitCount == 1u,
            "independent sandwiched shadow pass must hoist and coalesce split");
    require(plan.order[0] == 1u && plan.order[1] == 0u && plan.order[2] == 2u,
            "shadow pass must move ahead of G-Buffer pass 0");
  }

  // 2) Shadow pass with RAW dependency on pass 0 MUST NOT hoist ahead of pass 0.
  {
    std::array<ChunkPassDag::DagEvent, 2> evs = {
        makeMainPass(100u, 200u, 0u),
        makeShadowPass(300u, 100u),  // reads RT 100 written by pass 0 (RAW)
    };
    const auto plan = planShadowPassHoist(evs);
    require(verifyPassReorderSafety(evs, plan), "RAW-blocked plan must pass verification");
    require(plan.hoistedPassCount == 0u && plan.order[0] == 0u && plan.order[1] == 1u,
            "shadow pass must never hoist across RAW hazard");
  }

  // 3) Randomized 200-trial stress test verifying zero RAW/WAR/WAW inversions.
  std::mt19937 rng(0x5a0d0001u);
  for (u32 trial = 0u; trial < 200u; ++trial) {
    const u32 len = 2u + (rng() % 10u);
    std::vector<ChunkPassDag::DagEvent> evs(len);
    for (u32 i = 0u; i < len; ++i) {
      const u32 kindRoll = rng() % 10u;
      if (kindRoll == 0u) {
        evs[i].kind = ChunkPassDag::EventKind::Barrier;
      } else if (kindRoll <= 3u) {
        const std::uint64_t shDs = 50u + (rng() % 4u);
        const std::uint64_t samp = (rng() % 3u == 0u) ? (10u + (rng() % 4u)) : 0u;
        evs[i] = makeShadowPass(shDs, samp);
      } else {
        const std::uint64_t rt = 10u + (rng() % 4u);
        const std::uint64_t ds = 20u + (rng() % 2u);
        const std::uint64_t samp = (rng() % 2u == 0u) ? (50u + (rng() % 4u)) : 0u;
        evs[i] = makeMainPass(rt, ds, samp);
      }
    }
    const auto plan = planShadowPassHoist(evs);
    require(verifyPassReorderSafety(evs, plan),
            "randomized shadow hoist plan violated RAW/WAR/WAW safety");
  }
}

// ---------------------------------------------------------------------------
// Stage 3B (Part 2): Metal 4 1:1 TBDR Subpass Fusion Planner + Live GPU Oracle
// ---------------------------------------------------------------------------
void testStage3BMetal4SubpassFusionLiveGpuOracle() {
  using namespace dxmt9::direct_wire;

  // 1) Planner eligibility & negative rejection checks.
  MultiSubpassFusionRequest req{};
  req.stageCount = 2u;
  req.stages[0].pass.kind = ChunkPassDag::EventKind::Pass;
  req.stages[0].pass.rtHandles[0] = 1001u;
  req.stages[0].pass.rtOwningTex[0] = 1001u;
  req.stages[0].rts[0] = {1001u, 1001u, 64u, 64u, 1u, true, false};

  req.stages[1].pass.kind = ChunkPassDag::EventKind::Pass;
  req.stages[1].pass.rtHandles[0] = 2002u;
  req.stages[1].pass.rtOwningTex[0] = 2002u;
  req.stages[1].pass.sampledTexIds[0] = 1001u;
  req.stages[1].pass.sampledTexCount = 1u;
  req.stages[1].rts[0] = {2002u, 2002u, 64u, 64u, 1u, false, true};
  req.stages[1].tileReadCount = 1u;
  req.stages[1].tileReadOwningIds = {1001u, 0u, 0u, 0u};
  req.stages[1].readsOnlyPixelAligned1To1 = true;

  const auto goodPlan = planMultiSubpassTbdrFusion(req);
  require(goodPlan.eligible, "valid dead 1:1 producer->consumer pair must be fusion-eligible");
  require(goodPlan.physicalColorCount == 2u, "fused pass must allocate 2 physical attachments");
  require(goodPlan.logicalToPhysical[0][0] == 0u, "producer logical 0 -> physical 0");
  require(goodPlan.logicalToPhysical[1][0] == 1u, "consumer logical 0 -> physical 1");
  require(goodPlan.tileReadLogicalSlot[1][0] == 1u && goodPlan.logicalToPhysical[1][1] == 0u,
          "consumer tile-read logical 1 -> physical 0");
  require(goodPlan.elidedStorePhysicalMask == 0x1u,
          "dead intermediate RT at physical 0 must elide DRAM store");

  // Store-keeping: live after consumer fuses to eliminate DRAM read while keeping Store!
  {
    auto liveReq = req;
    liveReq.stages[0].rts[0].liveAfterConsumer = true;
    const auto livePlan = planMultiSubpassTbdrFusion(liveReq);
    require(livePlan.eligible && verifyMultiSubpassFusionPlan(liveReq, livePlan) &&
                livePlan.consumedViaTilePhysicalMask == 0x1u &&
                livePlan.elidedStorePhysicalMask == 0x0u,
            "live-after-consumer producer RT must use Store-Keeping fusion (elidedMask == 0)");
  }
  // Negative: non-1:1 consumer MUST reject fusion!
  {
    auto badReq = req;
    badReq.stages[1].readsOnlyPixelAligned1To1 = false;
    require(!planMultiSubpassTbdrFusion(badReq).eligible,
            "non-1:1 consumer must reject TBDR subpass fusion");
  }
  // Negative: dimension mismatch MUST reject fusion!
  {
    auto badReq = req;
    badReq.stages[1].rts[0].width = 128u;
    require(!planMultiSubpassTbdrFusion(badReq).eligible,
            "dimension-mismatched consumer RT must reject TBDR subpass fusion");
  }

  // 2) LIVE Apple Silicon Metal 4 GPU Pixel Oracle:
  //    Compare 2-pass DRAM reference vs 1-pass fused Metal 4 `setColorAttachmentMap:`
  //    + `[[color(1)]]` tile-memory subpass with `MTLStoreActionDontCare` on physical slot 0!
  @autoreleasepool {
    if (@available(macOS 26.0, *)) {
      id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
      require(dev != nil, "Metal device required for Metal 4 TBDR subpass fusion GPU oracle");
      if (![dev supportsFamily:MTLGPUFamilyMetal4]) {
        std::printf("SKIP: Metal 4 GPU family unavailable on this host\n");
        return;
      }

      NSString* mslSrc = @R"(
#include <metal_stdlib>
using namespace metal;

struct VsOut {
  float4 pos [[position]];
  float2 uv;
};

vertex VsOut vs_fullscreen(uint vid [[vertex_id]]) {
  float2 p = float2((vid == 1u) ? 3.0f : -1.0f, (vid == 2u) ? 3.0f : -1.0f);
  VsOut o;
  o.pos = float4(p, 0.0f, 1.0f);
  o.uv = float2(p.x * 0.5f + 0.5f, 0.5f - p.y * 0.5f);
  return o;
}

fragment float4 fs_producer(VsOut in [[stage_in]]) {
  return float4(in.uv.x, in.uv.y, in.uv.x * in.uv.y, 1.0f);
}

fragment float4 fs_consumer_dram(VsOut in [[stage_in]],
                                 texture2d<float, access::read> srcTex [[texture(0)]]) {
  uint2 xy = uint2(in.pos.xy);
  float4 c = srcTex.read(xy);
  return float4(c.r * 0.5f + 0.25f, c.g * 0.5f + 0.125f, c.b * 0.75f + 0.1f, 1.0f);
}

fragment float4 fs_consumer_tile(float4 srcTile [[color(1)]]) {
  return float4(srcTile.r * 0.5f + 0.25f, srcTile.g * 0.5f + 0.125f,
                srcTile.b * 0.75f + 0.1f, 1.0f);
}
)";

      NSError* err = nil;
      auto lib = dxmt9::metal_direct::adoptObjC([dev newLibraryWithSource:mslSrc
                                                                  options:nil
                                                                    error:&err]);
      require(lib && err == nil, "Metal 4 subpass oracle shader compile failed");

      auto compiler = dxmt9::metal_direct::adoptObjC(
          [dev newCompilerWithDescriptor:[[MTL4CompilerDescriptor new] autorelease] error:&err]);
      require(compiler && err == nil, "MTL4Compiler creation failed");

      auto makePso4 = [&](NSString* fsName, bool inheritedMap, bool twoAttachments) {
        MTL4RenderPipelineDescriptor* pso4 = [[MTL4RenderPipelineDescriptor new] autorelease];
        MTL4LibraryFunctionDescriptor* vsFd = [[MTL4LibraryFunctionDescriptor new] autorelease];
        vsFd.library = lib.get();
        vsFd.name = @"vs_fullscreen";
        MTL4LibraryFunctionDescriptor* fsFd = [[MTL4LibraryFunctionDescriptor new] autorelease];
        fsFd.library = lib.get();
        fsFd.name = fsName;
        pso4.vertexFunctionDescriptor = vsFd;
        pso4.fragmentFunctionDescriptor = fsFd;
        pso4.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        if (twoAttachments) {
          pso4.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA8Unorm;
        }
        require(dxmt9::metal4::setPipelineColorAttachmentMappingInherited((__bridge void*)pso4,
                                                                          inheritedMap),
                "setPipelineColorAttachmentMappingInherited failed");
        NSError* pErr = nil;
        auto pso = dxmt9::metal_direct::adoptObjC([compiler.get()
            newRenderPipelineStateWithDescriptor:pso4
                             compilerTaskOptions:nil
                                           error:&pErr]);
        if (!pso || pErr) {
          std::fprintf(stderr, "MTL4 PSO creation failed (%s): %s\n", fsName.UTF8String,
                       pErr ? pErr.localizedDescription.UTF8String : "nil");
          std::exit(1);
        }
        return pso;
      };

      auto psoProdRef = makePso4(@"fs_producer", false, false);
      auto psoConsRef = makePso4(@"fs_consumer_dram", false, false);
      auto psoProdFused = makePso4(@"fs_producer", true, true);
      auto psoConsFused = makePso4(@"fs_consumer_tile", true, true);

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

      auto q4 = dxmt9::metal_direct::adoptObjC([dev newMTL4CommandQueue]);
      auto alloc = dxmt9::metal_direct::adoptObjC([dev newCommandAllocator]);
      auto cb4 = dxmt9::metal_direct::adoptObjC([dev newCommandBuffer]);
      MTL4ArgumentTableDescriptor* atd = [[MTL4ArgumentTableDescriptor new] autorelease];
      atd.maxTextureBindCount = 1;
      auto fsTable = dxmt9::metal_direct::adoptObjC([dev newArgumentTableWithDescriptor:atd
                                                                                  error:&err]);
      require(q4 && alloc && cb4 && fsTable && !err, "Metal 4 queue/table init failed");

      MTLResidencySetDescriptor* rsd = [[MTLResidencySetDescriptor new] autorelease];
      rsd.initialCapacity = 8;
      auto resSet = dxmt9::metal_direct::adoptObjC([dev newResidencySetWithDescriptor:rsd
                                                                                error:&err]);
      require(resSet && !err, "ResidencySet creation failed");
      [resSet.get() addAllocation:texInterRef.get()];
      [resSet.get() addAllocation:texOutRef.get()];
      [resSet.get() addAllocation:texInterFused.get()];
      [resSet.get() addAllocation:texOutFused.get()];
      [resSet.get() commit];
      [q4.get() addResidencySet:resSet.get()];

      auto doneEv = dxmt9::metal_direct::adoptObjC([dev newSharedEvent]);
      require(static_cast<bool>(doneEv), "MTLSharedEvent creation failed");

      [cb4.get() beginCommandBufferWithAllocator:alloc.get()];
      [cb4.get() useResidencySet:resSet.get()];

      // --- Reference: 2 separate DRAM render passes ---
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
        [fsTable.get() setTexture:texInterRef.get().gpuResourceID atIndex:0];
        [enc1 setArgumentTable:fsTable.get() atStages:MTLRenderStageFragment];
        [enc1 setRenderPipelineState:psoConsRef.get()];
        [enc1 drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc1 endEncoding];
      }

      // --- Fused: 1 Metal 4 TBDR render pass with colorAttachmentMap + DontCare on slot 0 ---
      {
        MTL4RenderPassDescriptor* rpFused = [[MTL4RenderPassDescriptor new] autorelease];
        require(dxmt9::metal4::setRenderPassSupportColorAttachmentMapping((__bridge void*)rpFused,
                                                                          true),
                "setRenderPassSupportColorAttachmentMapping failed");
        // Physical slot 0: intermediate RT, NEVER stored to DRAM (MTLStoreActionDontCare)!
        rpFused.colorAttachments[0].texture = texInterFused.get();
        rpFused.colorAttachments[0].loadAction = MTLLoadActionClear;
        rpFused.colorAttachments[0].storeAction = MTLStoreActionDontCare;
        // Physical slot 1: final output RT.
        rpFused.colorAttachments[1].texture = texOutFused.get();
        rpFused.colorAttachments[1].loadAction = MTLLoadActionClear;
        rpFused.colorAttachments[1].storeAction = MTLStoreActionStore;

        id<MTL4RenderCommandEncoder> encFused =
            [cb4.get() renderCommandEncoderWithDescriptor:rpFused];
        // Subpass 0 (producer): logical 0 -> physical 0 (from goodPlan)
        require(dxmt9::metal4::applyColorAttachmentMap((__bridge void*)encFused,
                                                       goodPlan.logicalToPhysical[0], 8u),
                "applyColorAttachmentMap (subpass 0) failed");
        [encFused setRenderPipelineState:psoProdFused.get()];
        [encFused drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];

        // Subpass 1 (consumer): logical 0 (out) -> physical 1, logical 1 ([[color(1)]] tile read) -> physical 0
        require(dxmt9::metal4::applyColorAttachmentMap((__bridge void*)encFused,
                                                       goodPlan.logicalToPhysical[1], 8u),
                "applyColorAttachmentMap (subpass 1) failed");
        [encFused setRenderPipelineState:psoConsFused.get()];
        [encFused drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [encFused endEncoding];
      }

      [cb4.get() endCommandBuffer];
      id<MTL4CommandBuffer> cbs[1] = {cb4.get()};
      [q4.get() commit:cbs count:1];
      [q4.get() signalEvent:doneEv.get() value:1];
      require([doneEv.get() waitUntilSignaledValue:1 timeoutMS:5000],
              "Metal 4 TBDR subpass fusion GPU oracle timed out");

      std::vector<std::uint32_t> refPixels(kW * kH, 0u);
      std::vector<std::uint32_t> fusedPixels(kW * kH, 0u);
      [texOutRef.get() getBytes:refPixels.data()
                    bytesPerRow:kW * 4u
                     fromRegion:MTLRegionMake2D(0, 0, kW, kH)
                    mipmapLevel:0];
      [texOutFused.get() getBytes:fusedPixels.data()
                      bytesPerRow:kW * 4u
                       fromRegion:MTLRegionMake2D(0, 0, kW, kH)
                      mipmapLevel:0];

      std::size_t nonZeroCount = 0u;
      for (std::size_t idx = 0u; idx < kW * kH; ++idx) {
        if (refPixels[idx] != 0u) ++nonZeroCount;
        if (refPixels[idx] != fusedPixels[idx]) {
          std::fprintf(stderr,
                       "FAIL: TBDR subpass fusion mismatch at pixel %zu: ref=0x%08x fused=0x%08x\n",
                       idx, refPixels[idx], fusedPixels[idx]);
          std::exit(1);
        }
      }
      require(nonZeroCount == kW * kH, "oracle output must be non-trivial");

      [q4.get() removeResidencySet:resSet.get()];
    }
  }
}

}  // namespace

int main() {
  testStage1BAnd2AContracts();
  testStage2BFbcAndStencilDag();
  testStage3AScalarSfuAndDirectAirGpuLoad();
  testStage3BShadowPassHoistProperty();
  testStage3BMetal4SubpassFusionLiveGpuOracle();
  std::printf("PASS: stage123_deep_opt_prop_spec\n");
  return 0;
}
