#include "shader/ir/dxmt9_ffp_ir_lower.hpp"

#include "config/config.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/abi/dxmt9_ffp_vertex_layout.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "shader/abi/dxmt9_shader_vsout_layout.hpp"
#include "shader/abi/dxmt9_shader_varying_linkage.hpp"
#include "perf/dxmt9_debug_trace.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <vector>

namespace dxmt9::ir {

namespace {

using core::FogMode;
using core::kMaxLights;
using core::kMaxTextureStages;
using core::LightType;
using core::TextureOp;
using state::FfpVsConsts;

// Compile-time offset checks for FfpVsConsts (16-byte aligned float4 slots).
static_assert(sizeof(FfpVsConsts) == 2640u && (sizeof(FfpVsConsts) % 16u) == 0u,
              "FfpVsConsts must be 16-byte padded for Direct AIR float4 GEP");
static_assert(offsetof(FfpVsConsts, ffpWorldViewProj) % 16u == 0u);
static_assert(offsetof(FfpVsConsts, ffpWorldView) % 16u == 0u);
static_assert(offsetof(FfpVsConsts, ffpNormalMatrix) % 16u == 0u);
static_assert(offsetof(FfpVsConsts, materialEmissive) % 16u == 0u);
static_assert(offsetof(FfpVsConsts, lightDiffuse) % 16u == 0u);
static_assert(offsetof(FfpVsConsts, ffpBlendWorldViewProj) % 16u == 0u);
static_assert(offsetof(FfpVsConsts, ffpTextureTransforms) % 16u == 0u);
static_assert(offsetof(FfpVsConsts, clipPlanes) % 16u == 0u);

struct FfpIrBuilder {
  IrModule mod{};
  u32 curBlock = 0u;

  explicit FfpIrBuilder(d3d9bc::D3DShaderStage stage) {
    mod.stage = stage;
    mod.major = 3u;
    mod.minor = 0u;
    BasicBlock entry{};
    entry.id = BlockId{0u};
    entry.label = "entry";
    entry.terminator = Return{};
    mod.blocks.push_back(std::move(entry));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});
  }

  ValueId emit(ValueType ty, InstPayload payload) {
    const u32 id = static_cast<u32>(mod.instructions.size());
    IrInstruction inst{};
    inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
    inst.type = ty;
    inst.precision = PrecisionHint::Full;
    inst.payload = std::move(payload);
    mod.instructions.push_back(std::move(inst));
    mod.blocks[curBlock].instIndices.push_back(id);
    return ValueId{id};
  }

  void emitVoid(InstPayload payload) { (void)emit(ValueType::voidTy(), std::move(payload)); }

  InputId addInput(u32 regIdx, u32 locIdx, InputSemantic sem, u32 usage, u32 usageIdx,
                   ValueType ty = ValueType::f32Ty(4u)) {
    const u32 id = static_cast<u32>(mod.inputs.size());
    InputDecl d{};
    d.id = InputId{id};
    d.registerIndex = regIdx;
    d.locationIndex = locIdx;
    d.semantic = sem;
    d.usage = usage;
    d.usageIndex = usageIdx;
    d.type = ty;
    mod.inputs.push_back(d);
    return d.id;
  }

  OutputId addOutput(u32 regIdx, u32 locIdx, OutputSemantic sem, u32 usage, u32 usageIdx,
                     ValueType ty = ValueType::f32Ty(4u)) {
    const u32 id = static_cast<u32>(mod.outputs.size());
    OutputDecl d{};
    d.id = OutputId{id};
    d.registerIndex = regIdx;
    d.locationIndex = locIdx;
    d.semantic = sem;
    d.usage = usage;
    d.usageIndex = usageIdx;
    d.type = ty;
    mod.outputs.push_back(d);
    return d.id;
  }

  SamplerId addSampler(u32 stage, core::TextureType texType) {
    const u32 id = static_cast<u32>(mod.samplers.size());
    SamplerDecl s{};
    s.id = SamplerId{id};
    s.index = stage;
    s.textureType = texType;
    mod.samplers.push_back(s);
    return s.id;
  }

  ValueId cF(float v) { return emit(ValueType::f32Ty(1u), ConstFloat{v}); }
  ValueId cF4(float x, float y, float z, float w) {
    return emit(ValueType::f32Ty(4u), ConstFloat4{{x, y, z, w}});
  }
  ValueId cF4Splat(float v) { return cF4(v, v, v, v); }
  ValueId cU(u32 v) { return emit(ValueType::u32Ty(1u), ConstUInt{v}); }
  ValueId cB(bool v) { return emit(ValueType::boolTy(1u), ConstBool{v}); }

  ValueId un(UnaryKind op, ValueType ty, ValueId s) { return emit(ty, UnaryOp{op, s}); }
  ValueId bin(BinaryKind op, ValueType ty, ValueId a, ValueId b) {
    return emit(ty, BinaryOp{op, a, b});
  }
  ValueId ter(TernaryKind op, ValueType ty, ValueId a, ValueId b, ValueId c) {
    return emit(ty, TernaryOp{op, a, b, c});
  }
  ValueId lane(ValueId vec, u8 c) {
    const auto sc = mod.instructions[vec.id].type.scalar;
    return emit(ValueType{sc, 1u}, ExtractLane{vec, c});
  }
  ValueId splat4(ValueId s) {
    const auto sc = mod.instructions[s.id].type.scalar;
    return emit(ValueType{sc, 4u}, Swizzle{s, {0u, 0u, 0u, 0u}, 4u});
  }
  ValueId mk4(ValueId x, ValueId y, ValueId z, ValueId w) {
    return emit(ValueType::f32Ty(4u), ConstructVec{{x, y, z, w}, 4u});
  }
  ValueId merge4(ValueId base, ValueId val, u8 mask) {
    return emit(ValueType::f32Ty(4u), WriteMaskMerge{base, val, mask});
  }
  ValueId loadU(RuntimeUniformSource src, RuntimeUniformField field, ValueType ty, u16 idx = 0u) {
    return emit(ty, LoadRuntimeUniform{src, field, idx});
  }
  ValueId loadFfpVsF4(size_t byteOffset) {
    return loadU(RuntimeUniformSource::FfpVsConsts, RuntimeUniformField::RawFloat4,
                 ValueType::f32Ty(4u), static_cast<u16>(byteOffset / 16u));
  }
  ValueId loadFfpVsScalarF32(size_t byteOffset) {
    const ValueId v4 = loadFfpVsF4(byteOffset & ~size_t{15u});
    return lane(v4, static_cast<u8>((byteOffset / 4u) & 3u));
  }
  ValueId loadFfpVsScalarU32(size_t byteOffset) {
    return loadU(RuntimeUniformSource::FfpVsConsts, RuntimeUniformField::FfpVsScalarU32,
                 ValueType::u32Ty(1u), static_cast<u16>(byteOffset / 4u));
  }

  // Scalar helpers
  ValueId add1(ValueId a, ValueId b) { return bin(BinaryKind::Add, ValueType::f32Ty(1u), a, b); }
  ValueId sub1(ValueId a, ValueId b) { return bin(BinaryKind::Sub, ValueType::f32Ty(1u), a, b); }
  ValueId mul1(ValueId a, ValueId b) { return bin(BinaryKind::Mul, ValueType::f32Ty(1u), a, b); }
  ValueId div1(ValueId a, ValueId b) { return bin(BinaryKind::Div, ValueType::f32Ty(1u), a, b); }
  ValueId min1(ValueId a, ValueId b) { return bin(BinaryKind::Min, ValueType::f32Ty(1u), a, b); }
  ValueId max1(ValueId a, ValueId b) { return bin(BinaryKind::Max, ValueType::f32Ty(1u), a, b); }
  ValueId pow1(ValueId a, ValueId b) { return bin(BinaryKind::Pow, ValueType::f32Ty(1u), a, b); }
  ValueId sat1(ValueId a) { return un(UnaryKind::Saturate, ValueType::f32Ty(1u), a); }
  ValueId abs1(ValueId a) { return un(UnaryKind::Abs, ValueType::f32Ty(1u), a); }
  ValueId neg1(ValueId a) { return un(UnaryKind::Neg, ValueType::f32Ty(1u), a); }
  ValueId sqrt1(ValueId a) { return un(UnaryKind::Sqrt, ValueType::f32Ty(1u), a); }
  ValueId rsq1(ValueId a) { return un(UnaryKind::Rsq, ValueType::f32Ty(1u), a); }
  ValueId exp1(ValueId a) { return un(UnaryKind::Exp, ValueType::f32Ty(1u), a); }
  ValueId sel1(ValueId cond, ValueId t, ValueId f) {
    return ter(TernaryKind::Select, mod.instructions[t.id].type, cond, t, f);
  }
  ValueId cmp1(BinaryKind op, ValueId a, ValueId b) { return bin(op, ValueType::boolTy(1u), a, b); }

  // Float4 helpers
  ValueId add4(ValueId a, ValueId b) { return bin(BinaryKind::Add, ValueType::f32Ty(4u), a, b); }
  ValueId sub4(ValueId a, ValueId b) { return bin(BinaryKind::Sub, ValueType::f32Ty(4u), a, b); }
  ValueId mul4(ValueId a, ValueId b) { return bin(BinaryKind::Mul, ValueType::f32Ty(4u), a, b); }
  ValueId min4(ValueId a, ValueId b) { return bin(BinaryKind::Min, ValueType::f32Ty(4u), a, b); }
  ValueId max4(ValueId a, ValueId b) { return bin(BinaryKind::Max, ValueType::f32Ty(4u), a, b); }
  ValueId sat4(ValueId a) { return un(UnaryKind::Saturate, ValueType::f32Ty(4u), a); }
  ValueId neg4(ValueId a) { return un(UnaryKind::Neg, ValueType::f32Ty(4u), a); }
  ValueId abs4(ValueId a) { return un(UnaryKind::Abs, ValueType::f32Ty(4u), a); }
  ValueId mad4(ValueId a, ValueId b, ValueId c) {
    return ter(TernaryKind::Mad, ValueType::f32Ty(4u), a, b, c);
  }
  ValueId dp2(ValueId a, ValueId b) { return bin(BinaryKind::Dp2, ValueType::f32Ty(1u), a, b); }
  ValueId dp3(ValueId a, ValueId b) { return bin(BinaryKind::Dp3, ValueType::f32Ty(1u), a, b); }
  ValueId dp4(ValueId a, ValueId b) { return bin(BinaryKind::Dp4, ValueType::f32Ty(1u), a, b); }
  ValueId mix4(ValueId a, ValueId b, ValueId t4) {
    // mix(a, b, t) = a + (b - a) * t
    return mad4(sub4(b, a), t4, a);
  }
  ValueId length3(ValueId v4) { return sqrt1(max1(dp3(v4, v4), cF(0.0f))); }
  ValueId safeNormalize3(ValueId v4, ValueId fallback4) {
    const ValueId len = length3(v4);
    const ValueId valid = cmp1(BinaryKind::Gt, len, cF(1.0e-8f));
    const ValueId safeLen = max1(len, cF(1.0e-8f));
    const ValueId invLen = div1(cF(1.0f), safeLen);
    const ValueId norm = mul4(v4, splat4(invLen));
    return sel1(valid, norm, fallback4);
  }

  // Matrix multiply: rows[0..3] are columns of a row-major D3D matrix stored as 4 float4s,
  // matching `dot(float4(M[0].x, M[1].x, M[2].x, M[3].x), v)` in `makeFfpVertexSource`:
  // result = M[0] * v.x + M[1] * v.y + M[2] * v.z + M[3] * v.w.
  ValueId mulMat4Vec4(const std::array<ValueId, 4>& m, ValueId v) {
    ValueId acc = mul4(m[0], splat4(lane(v, 0u)));
    acc = mad4(m[1], splat4(lane(v, 1u)), acc);
    acc = mad4(m[2], splat4(lane(v, 2u)), acc);
    acc = mad4(m[3], splat4(lane(v, 3u)), acc);
    return acc;
  }

  // 3x3 normal matrix multiply matching `dot(float3(N[0].c, N[1].c, N[2].c), inNormal)`:
  // result.xyz = N[0].xyz * n.x + N[1].xyz * n.y + N[2].xyz * n.z.
  ValueId mulMat3Vec3(const std::array<ValueId, 3>& m, ValueId n) {
    ValueId acc = mul4(m[0], splat4(lane(n, 0u)));
    acc = mad4(m[1], splat4(lane(n, 1u)), acc);
    acc = mad4(m[2], splat4(lane(n, 2u)), acc);
    return merge4(acc, cF4(0.0f, 0.0f, 0.0f, 0.0f), 0x8u);
  }

  // Compute fog factor matching D3D9 D3DFOGMODE (1=Exp, 2=Exp2, 3=Linear) and
  // `dxmt9_compute_fog_factor(fogMode, fogDepth, start, end, density)`.
  ValueId computeFogFactor(ValueId fogModeU32, ValueId fogDepth, ValueId fogStart, ValueId fogEnd,
                           ValueId fogDensity) {
    // Exp (1): saturate(exp(-fogDensity * fogDepth))
    const ValueId d = mul1(fogDensity, fogDepth);
    const ValueId fExp = sat1(exp1(neg1(d)));
    // Exp2 (2): saturate(exp(-(d * d)))
    const ValueId fExp2 = sat1(exp1(neg1(mul1(d, d))));
    // Linear (3): preserve sign of (fogEnd - fogStart) for inverted ranges;
    // degenerate zero-span range uses (fogDepth < fogEnd ? 1 : 0).
    const ValueId span = sub1(fogEnd, fogStart);
    const ValueId isDegen = cmp1(BinaryKind::Lt, abs1(span), cF(1.0e-6f));
    const ValueId safeDenom = sel1(isDegen, cF(1.0f), span);
    const ValueId rawLinear = sat1(div1(sub1(fogEnd, fogDepth), safeDenom));
    const ValueId degenLinear = sel1(cmp1(BinaryKind::Lt, fogDepth, fogEnd), cF(1.0f), cF(0.0f));
    const ValueId fLinear = sel1(isDegen, degenLinear, rawLinear);

    ValueId f = cF(1.0f);
    f = sel1(cmp1(BinaryKind::Eq, fogModeU32, cU(1u)), fExp, f);
    f = sel1(cmp1(BinaryKind::Eq, fogModeU32, cU(2u)), fExp2, f);
    f = sel1(cmp1(BinaryKind::Eq, fogModeU32, cU(3u)), fLinear, f);
    return f;
  }

  // Compute alpha-test pass predicate matching D3DCMPFUNC 1..8 (0 = off -> pass).
  ValueId computeAlphaTestPass(ValueId alphaFuncU32, ValueId alphaVal, ValueId alphaRef) {
    ValueId pass = cB(true);
    pass = sel1(cmp1(BinaryKind::Eq, alphaFuncU32, cU(1u)), cB(false), pass);
    pass = sel1(cmp1(BinaryKind::Eq, alphaFuncU32, cU(2u)),
                cmp1(BinaryKind::Lt, alphaVal, alphaRef), pass);
    pass = sel1(cmp1(BinaryKind::Eq, alphaFuncU32, cU(3u)),
                cmp1(BinaryKind::Eq, alphaVal, alphaRef), pass);
    pass = sel1(cmp1(BinaryKind::Eq, alphaFuncU32, cU(4u)),
                cmp1(BinaryKind::Le, alphaVal, alphaRef), pass);
    pass = sel1(cmp1(BinaryKind::Eq, alphaFuncU32, cU(5u)),
                cmp1(BinaryKind::Gt, alphaVal, alphaRef), pass);
    pass = sel1(cmp1(BinaryKind::Eq, alphaFuncU32, cU(6u)),
                cmp1(BinaryKind::Ne, alphaVal, alphaRef), pass);
    pass = sel1(cmp1(BinaryKind::Eq, alphaFuncU32, cU(7u)),
                cmp1(BinaryKind::Ge, alphaVal, alphaRef), pass);
    return pass;
  }
};

u8 parseFfpFragmentDebugMode() noexcept {
  const std::string mode = util::getenvString("DXMT9_DEBUG_FRAGMENT_MODE");
  if (mode.empty() || mode == "sanitize_nonfinite") return 0u;
  if (mode == "uv") return 1u;
  if (mode == "uv_saturate") return 2u;
  if (mode == "tex0_center") return 3u;
  if (mode == "tex0_uv") return 4u;
  if (mode == "tex0_uv_clamp") return 5u;
  if (mode == "tex0_uv_flip") return 6u;
  return 7u;
}

}  // namespace

// ============================================================================
// Fixed-Function Pixel Pipeline -> SSA IR
// ============================================================================
std::optional<IrModule> lowerFfpPixelToSsaIr(const core::FfpPixelKey& key,
                                             const drawshader::ShaderSourceContext& context,
                                             bool allowDebugOverrides) {
  // Fail closed to MSL when any diagnostic override is active on Direct AIR.
  if (!allowDebugOverrides &&
      (::dxmt9::debug::forceFragmentShaderColor() || context.forceTextureWhiteForDebug ||
       context.forceSampledDepthWhiteForDebug ||
       util::getenvOptionalString("DXMT9_DEBUG_FRAGMENT_MODE").has_value())) {
    return std::nullopt;
  }

  FfpIrBuilder b(d3d9bc::D3DShaderStage::Pixel);
  b.mod.hash = key.hash;

  std::array<bool, kMaxTextureStages> stageEnabled{};
  bool hasEnabledStages = false;
  u16 rawUsedMask = 0u;
  for (size_t st = 0u; st < kMaxTextureStages; ++st) {
    if (key.stages[st].colorOp == 0u ||
        key.stages[st].colorOp == static_cast<u32>(TextureOp::Disable)) {
      break;
    }
    stageEnabled[st] = true;
    hasEnabledStages = true;
    if (context.textures[st]) {
      rawUsedMask = static_cast<u16>(rawUsedMask | (1u << st));
    }
  }
  const bool hasTextureParams = rawUsedMask != 0u;

  const bool fcEnabled = context.useFunctionConstants;
  const bool fcFogEligible = fcEnabled && (key.fogMode != FogMode::None || context.fogActive) &&
                             shaders::vsoutEmitFogFactor(context.vsOutLayout);
  const bool emitFog = !context.stripFogForDebug && (fcFogEligible || context.fogActive);
  const bool emitAlphaTest =
      (fcEnabled || context.alphaTestActive) && !context.stripAlphaTestForDebug;
  const bool emitSampleMask = context.sampleCount > 1u && context.multisampleMaskActive;
  const bool halfColor0 = (context.halfColorOutputMask & 1u) != 0u;
  const bool flatColor = key.flatShading || context.flatShading;

  IrAbiContract abi{};
  abi.bindingMode = BindingMode::DirectSlots;
  abi.vsOutLayout = context.vsOutLayout;
  u16 fusedTileMask = 0u;
  for (size_t i = 0u; i < context.fusedTileInputSamplers.size(); ++i) {
    const u8 sampler = context.fusedTileInputSamplers[i];
    const u8 logicalSlot = context.fusedTileLogicalSlots[i];
    if (sampler < core::kMaxFragmentSamplers && logicalSlot < 8u &&
        abi.fusedTileInputCount < abi.fusedTileInputSamplers.size()) {
      bool dup = false;
      for (u8 j = 0u; j < abi.fusedTileInputCount; ++j) {
        if (abi.fusedTileInputSamplers[j] == sampler) {
          dup = true;
          break;
        }
      }
      if (!dup) {
        const u8 idx = abi.fusedTileInputCount++;
        abi.fusedTileInputSamplers[idx] = sampler;
        abi.fusedTileLogicalSlots[idx] = logicalSlot;
        fusedTileMask = static_cast<u16>(fusedTileMask | (1u << sampler));
      }
    }
  }
  const auto sm = shaders::generated::computeRuntimeAbiSamplerMasks(
      true, rawUsedMask, /*halfSampleSafeMask=*/0u, context.sampledDepthTextureMask,
      context.shadowCompareMask, context.fetch4SamplerMask, fusedTileMask, context.samplerLodBias);
  const bool emitLodBias = sm.usesSamplerLodBias;
  abi.usedSamplerMask = sm.usedSamplerMask;
  abi.sampledDepthTextureMask = sm.sampledDepthTextureMask;
  abi.sampledDepthUsedMask = sm.sampledDepthUsedMask;
  abi.shadowCompareMask = context.shadowCompareMask;
  abi.shadowCompareUsedMask = sm.shadowCompareUsedMask;
  abi.halfSampleSafeMask = 0u;
  abi.fetch4SamplerMask = sm.fetch4SamplerMask;
  abi.x8AlphaOneTextureMask = context.x8AlphaOneTextureMask;
  abi.floatRtOneFillPacked = context.floatRtOneFillPacked;
  abi.ditherTargetPacked = context.ditherTargetPacked;
  abi.halfColorOutputMask = context.halfColorOutputMask;
  abi.samplerLodBias = emitLodBias;
  abi.usesSamplerLodBias = emitLodBias;
  abi.useFunctionConstants = fcEnabled;
  abi.alphaTestActive = emitAlphaTest;
  abi.fogActive = emitFog;
  abi.multisampleMaskActive = emitSampleMask;
  abi.usesFsVolatile = emitAlphaTest || emitSampleMask;
  abi.usesPsConsts = false;
  abi.sampleCount = context.sampleCount;
  abi.stripAlphaTestForDebug = context.stripAlphaTestForDebug;
  abi.stripFogForDebug = context.stripFogForDebug;
  abi.flatColor = flatColor;
  abi.flatSecondaryColor = flatColor;
  abi.usesPointCoordInput = key.pointSpriteEnable;
  if (allowDebugOverrides) {
    abi.forceFragmentColor = ::dxmt9::debug::forceFragmentShaderColor();
    abi.fragmentDebugMode = parseFfpFragmentDebugMode();
    abi.sanitizeNonFinite = util::getenvEquals("DXMT9_DEBUG_FRAGMENT_MODE", "sanitize_nonfinite");
  }
  abi.colorOutputCount = 1u;
  b.mod.abiContract = abi;

  // Stage inputs matching VSOut layout.
  const InputId inDiffuseId = b.addInput(0u, 0u, InputSemantic::Color, 10u, 0u);
  const InputId inSpecularId = b.addInput(1u, 1u, InputSemantic::Color, 10u, 1u);
  if (flatColor) {
    b.mod.inputs[inDiffuseId.id].flat = true;
    b.mod.inputs[inSpecularId.id].flat = true;
  }
  std::array<InputId, kMaxTextureStages> inTexcoordIds{};
  for (u32 st = 0u; st < kMaxTextureStages; ++st) {
    inTexcoordIds[st] = b.addInput(st, 2u + st, InputSemantic::Texcoord, 5u, st);
  }
  InputId inPosId{};
  InputId inFogId{};
  if (emitFog || abi.ditherTargetPacked != 0u) {
    inPosId = b.addInput(0u, 0u, InputSemantic::VPos, 0u, 0u);
  }
  if (emitFog) {
    inFogId = b.addInput(0u, 10u, InputSemantic::Fog, 11u, 0u, ValueType::f32Ty(1u));
  }
  InputId inPointCoordId{};
  if (key.pointSpriteEnable && hasTextureParams) {
    inPointCoordId = b.addInput(0u, 0u, InputSemantic::PointCoord, 0u, 0u, ValueType::f32Ty(2u));
  }

  // Samplers for active textured stages (preserving TwoD / Cube / Volume per FfpSemantics.lean).
  std::array<SamplerId, kMaxTextureStages> samplerIds{};
  for (u32 st = 0u; st < kMaxTextureStages; ++st) {
    if (stageEnabled[st] && context.textures[st]) {
      const auto skind = shaders::generated::resolveFfpSamplerKind(key.stages[st].texType);
      const core::TextureType texTy =
          skind == shaders::generated::FfpSamplerKind::TexCube ? core::TextureType::Cube
          : skind == shaders::generated::FfpSamplerKind::Tex3D ? core::TextureType::Volume
                                                               : core::TextureType::TwoD;
      samplerIds[st] = b.addSampler(st, texTy);
    }
  }

  // Outputs.
  const OutputId outColor0 = b.addOutput(0u, 0u, OutputSemantic::Color, 0u, 0u,
                                         halfColor0 ? ValueType::f16Ty(4u) : ValueType::f32Ty(4u));
  OutputId outSampleMask{};
  if (emitSampleMask) {
    outSampleMask = b.addOutput(0u, 0u, OutputSemantic::SampleMask, 0u, 0u, ValueType::u32Ty(1u));
  }

  // Load initial registers.
  const ValueId diffuse = b.emit(ValueType::f32Ty(4u), LoadInput{inDiffuseId});
  ValueId color = diffuse;
  ValueId current = diffuse;
  ValueId specular{};
  ValueId tfactor{};
  ValueId temp = b.cF4Splat(0.0f);
  ValueId pointCoord4{};
  if (inPointCoordId.valid()) {
    const ValueId pc2 = b.emit(ValueType::f32Ty(2u), LoadInput{inPointCoordId});
    pointCoord4 = b.mk4(b.lane(pc2, 0u), b.lane(pc2, 1u), b.cF(0.0f), b.cF(1.0f));
  }

  auto getSpecular = [&]() -> ValueId {
    if (!specular.valid()) {
      specular = b.emit(ValueType::f32Ty(4u), LoadInput{inSpecularId});
    }
    return specular;
  };
  auto getTfactor = [&]() -> ValueId {
    if (!tfactor.valid()) {
      tfactor = b.loadU(RuntimeUniformSource::FfpPsConsts, RuntimeUniformField::FfpPsTextureFactor,
                        ValueType::f32Ty(4u));
    }
    return tfactor;
  };

  auto selectArg = [&](u32 arg, ValueId cur, ValueId tex, u32 stage) -> ValueId {
    ValueId val = cur;
    switch (arg & 0x0fu) {
      case 0u:
        val = diffuse;
        break;
      case 1u:
        val = cur;
        break;
      case 2u:
        val = tex;
        break;
      case 3u:
        val = getTfactor();
        break;
      case 4u:
        val = getSpecular();
        break;
      case 5u:
        val = temp;
        break;
      case 6u:
        val = b.loadU(RuntimeUniformSource::FfpPsConsts, RuntimeUniformField::FfpPsStageConstant,
                      ValueType::f32Ty(4u), static_cast<u16>(stage));
        break;
      default:
        val = cur;
        break;
    }
    if ((arg & 0x20u) != 0u) {
      val = b.splat4(b.lane(val, 3u));
    }
    if ((arg & 0x10u) != 0u) {
      val = b.sub4(b.cF4Splat(1.0f), val);
    }
    return val;
  };

  auto applyTextureOp = [&](u32 op, ValueId arg1, ValueId arg2, ValueId arg0, ValueId cur,
                            ValueId tex) -> ValueId {
    switch (op) {
      case 0u:
      case 1u:  // Disable
        return cur;
      case 2u:  // SelectArg1
        return arg1;
      case 3u:  // SelectArg2
        return arg2;
      case 4u:  // Modulate
        return b.mul4(arg1, arg2);
      case 5u:  // Modulate2X
        return b.sat4(b.mul4(b.mul4(arg1, arg2), b.cF4Splat(2.0f)));
      case 6u:  // Modulate4X
        return b.sat4(b.mul4(b.mul4(arg1, arg2), b.cF4Splat(4.0f)));
      case 7u:  // Add
        return b.sat4(b.add4(arg1, arg2));
      case 8u:  // AddSigned
        return b.sat4(b.sub4(b.add4(arg1, arg2), b.cF4Splat(0.5f)));
      case 9u:  // AddSigned2X
        return b.sat4(b.mul4(b.sub4(b.add4(arg1, arg2), b.cF4Splat(0.5f)), b.cF4Splat(2.0f)));
      case 10u:  // Subtract
        return b.sat4(b.sub4(arg1, arg2));
      case 11u:  // AddSmooth
        return b.sat4(b.sub4(b.add4(arg1, arg2), b.mul4(arg1, arg2)));
      case 12u:  // BlendDiffuseAlpha
        return b.mix4(arg2, arg1, b.splat4(b.lane(diffuse, 3u)));
      case 13u:  // BlendTextureAlpha
        return b.mix4(arg2, arg1, b.splat4(b.lane(tex, 3u)));
      case 14u:  // BlendFactorAlpha
        return b.mix4(arg2, arg1, b.splat4(b.lane(getTfactor(), 3u)));
      case 15u: {  // BlendTextureAlphaPM: sat(arg1 + arg2 * (1 - tex.a))
        const ValueId invA = b.sub4(b.cF4Splat(1.0f), b.splat4(b.lane(tex, 3u)));
        return b.sat4(b.mad4(arg2, invA, arg1));
      }
      case 16u:  // BlendCurrentAlpha
        return b.mix4(arg2, arg1, b.splat4(b.lane(cur, 3u)));
      case 17u:  // Premodulate (outputs arg1; modulates next stage's texture)
        return arg1;
      case 18u:  // ModulateAlphaAddColor: sat(arg1 + arg1.a * arg2)
        return b.sat4(b.mad4(arg2, b.splat4(b.lane(arg1, 3u)), arg1));
      case 19u:  // ModulateColorAddAlpha: sat(arg1 * arg2 + arg1.a)
        return b.sat4(b.mad4(arg1, arg2, b.splat4(b.lane(arg1, 3u))));
      case 20u: {  // ModulateInvAlphaAddColor: sat(arg1 + (1 - arg1.a) * arg2)
        const ValueId invA = b.sub4(b.cF4Splat(1.0f), b.splat4(b.lane(arg1, 3u)));
        return b.sat4(b.mad4(arg2, invA, arg1));
      }
      case 21u: {  // ModulateInvColorAddAlpha: sat((1 - arg1) * arg2 + arg1.a)
        const ValueId invC = b.sub4(b.cF4Splat(1.0f), arg1);
        return b.sat4(b.mad4(invC, arg2, b.splat4(b.lane(arg1, 3u))));
      }
      case 22u:  // BumpEnvMap
      case 23u:  // BumpEnvMapLuminance
        return cur;
      case 24u: {  // DotProduct3
        const ValueId a1 = b.sub4(b.mul4(arg1, b.cF4Splat(2.0f)), b.cF4Splat(1.0f));
        const ValueId a2 = b.sub4(b.mul4(arg2, b.cF4Splat(2.0f)), b.cF4Splat(1.0f));
        const ValueId dp = b.sat1(b.dp3(a1, a2));
        return b.splat4(dp);
      }
      case 25u:  // MultiplyAdd
        return b.sat4(b.mad4(arg1, arg2, arg0));
      case 26u:  // Lerp
        return b.mix4(arg2, arg1, arg0);
      default:
        return arg1;
    }
  };

  auto emitStageSample = [&](u32 stage, ValueId coord4) -> ValueId {
    const bool isFusedTile = abi.findFusedTileInputIndex(stage) >= 0;
    const bool isFetch4 = (context.fetch4SamplerMask & (1u << stage)) != 0u;
    const bool isDepth = (context.sampledDepthTextureMask & (1u << stage)) != 0u;
    const bool isShadow = (context.shadowCompareMask & (1u << stage)) != 0u;
    if (!isFusedTile && allowDebugOverrides &&
        (context.forceTextureWhiteForDebug ||
         (context.forceSampledDepthWhiteForDebug && isDepth))) {
      return b.cF4Splat(1.0f);
    }
    SampleTex st{};
    st.sampler = samplerIds[stage];
    st.coord = coord4;
    if (isFusedTile) {
      st.kind = SampleKind::Plain;
    } else if (isFetch4) {
      st.kind = SampleKind::Fetch4;
    } else if (emitLodBias) {
      st.kind = SampleKind::Bias;
      st.biasOrLod =
          b.loadU(RuntimeUniformSource::SamplerLodBias, RuntimeUniformField::SamplerLodBiasValue,
                  ValueType::f32Ty(1u), static_cast<u16>(stage));
    } else {
      st.kind = SampleKind::Plain;
    }
    ValueId sampled = b.emit(ValueType::f32Ty(4u), st);
    if (!isFusedTile && isDepth && !isFetch4 && !isShadow) {
      // D3D9 FFP depth-texture combine exposes (d, d, d, 1.0f).
      sampled = b.merge4(sampled, b.cF4Splat(1.0f), 0x8u);
    }
    if ((context.x8AlphaOneTextureMask & (1u << stage)) != 0u) {
      sampled = b.merge4(sampled, b.cF4Splat(1.0f), 0x8u);
    }
    if (!isFetch4 && stage < core::kMaxFragmentSamplers) {
      const u32 floatFill =
          static_cast<u32>((context.floatRtOneFillPacked >> (stage * 2u)) & 0x3ull);
      if (floatFill == 1u) {
        sampled = b.merge4(sampled, b.cF4Splat(1.0f), 0xeu);
      } else if (floatFill == 2u) {
        sampled = b.merge4(sampled, b.cF4Splat(1.0f), 0xcu);
      }
    }
    return sampled;
  };

  if (hasEnabledStages) {
    std::array<ValueId, kMaxTextureStages> texColors{};
    for (u32 st = 0u; st < kMaxTextureStages; ++st) {
      if (!stageEnabled[st]) {
        break;
      }
      const auto& sk = key.stages[st];
      const bool hasTexture = context.textures[st];
      const auto samplerKind = shaders::generated::resolveFfpSamplerKind(sk.texType);
      const bool is3dCoord = samplerKind != shaders::generated::FfpSamplerKind::Tex2D;
      const u32 prevColorOp = st > 0u ? key.stages[st - 1u].colorOp : 0u;
      const auto bumpMode = shaders::generated::resolveFfpStageBumpMode(st, prevColorOp);
      const u32 projLane = drawshader::resolveProjectedDivisorLane(
          key.programmableVertexShader, sk.texTransformFlags, sk.texType);

      ValueId texColor{};
      if (hasTexture) {
        if (key.pointSpriteEnable && bumpMode == shaders::generated::FfpStageBumpMode::None &&
            !is3dCoord) {
          texColor = emitStageSample(st, pointCoord4);
        } else {
          ValueId coord = b.emit(ValueType::f32Ty(4u), LoadInput{inTexcoordIds[st]});
          if (projLane != 0u) {
            const ValueId q = b.lane(coord, projLane);
            const ValueId qValid = b.cmp1(BinaryKind::Gt, b.abs1(q), b.cF(1.0e-8f));
            const ValueId safeQ = b.sel1(qValid, q, b.cF(1.0f));
            const ValueId px = b.sel1(qValid, b.div1(b.lane(coord, 0u), safeQ), b.cF(0.0f));
            const ValueId py = b.sel1(qValid, b.div1(b.lane(coord, 1u), safeQ), b.cF(0.0f));
            const ValueId pz = b.sel1(qValid, b.div1(b.lane(coord, 2u), safeQ), b.cF(0.0f));
            coord = b.mk4(px, py, pz, b.lane(coord, 3u));
          }
          if (bumpMode != shaders::generated::FfpStageBumpMode::None &&
              texColors[st - 1u].valid()) {
            const u32 bumpStage = st - 1u;
            const ValueId prevTex = texColors[bumpStage];
            const ValueId mat =
                b.loadU(RuntimeUniformSource::FfpPsConsts, RuntimeUniformField::FfpPsBumpEnvMat,
                        ValueType::f32Ty(4u), static_cast<u16>(bumpStage));
            const ValueId dr = b.lane(prevTex, 0u);
            const ValueId dg = b.lane(prevTex, 1u);
            const ValueId du = b.add1(b.mul1(b.lane(mat, 0u), dr), b.mul1(b.lane(mat, 2u), dg));
            const ValueId dv = b.add1(b.mul1(b.lane(mat, 1u), dr), b.mul1(b.lane(mat, 3u), dg));
            coord = b.mk4(b.add1(b.lane(coord, 0u), du), b.add1(b.lane(coord, 1u), dv),
                          b.lane(coord, 2u), b.lane(coord, 3u));
          }
          texColor = emitStageSample(st, coord);
          if (bumpMode == shaders::generated::FfpStageBumpMode::BumpEnvMapLuminance &&
              texColors[st - 1u].valid()) {
            const u32 bumpStage = st - 1u;
            const ValueId prevTex = texColors[bumpStage];
            const ValueId lumParam =
                b.loadU(RuntimeUniformSource::FfpPsConsts, RuntimeUniformField::FfpPsBumpEnvLum,
                        ValueType::f32Ty(4u), static_cast<u16>(bumpStage));
            const ValueId lum = b.sat1(
                b.add1(b.mul1(b.lane(prevTex, 2u), b.lane(lumParam, 0u)), b.lane(lumParam, 1u)));
            texColor = b.merge4(texColor, b.mul4(texColor, b.splat4(lum)), 0x7u);
          }
        }
      } else {
        texColor = b.cF4Splat(1.0f);
      }
      if (st > 0u && key.stages[st - 1u].colorOp == 17u) {
        texColor = b.merge4(texColor, b.mul4(texColor, current), 0x7u);
      }
      if (st > 0u && key.stages[st - 1u].alphaOp == 17u) {
        texColor = b.merge4(texColor, b.mul4(texColor, current), 0x8u);
      }
      texColors[st] = texColor;
      if (sk.colorOp == 22u || sk.colorOp == 23u) {
        continue;
      }

      const ValueId cArg1 = selectArg(sk.colorArg1, current, texColor, st);
      const ValueId cArg2 = selectArg(sk.colorArg2, current, texColor, st);
      const ValueId cArg0 = selectArg(sk.colorArg0, current, texColor, st);
      ValueId stageRes = applyTextureOp(sk.colorOp, cArg1, cArg2, cArg0, current, texColor);

      if (sk.colorOp != 24u) {
        const ValueId aArg1 = selectArg(sk.alphaArg1, current, texColor, st);
        const ValueId aArg2 = selectArg(sk.alphaArg2, current, texColor, st);
        const ValueId aArg0 = selectArg(sk.alphaArg0, current, texColor, st);
        const ValueId alphaRes = applyTextureOp(sk.alphaOp, aArg1, aArg2, aArg0, current, texColor);
        stageRes = b.merge4(stageRes, alphaRes, 0x8u);
      }

      if (sk.resultArg == 5u) {
        temp = stageRes;
      } else {
        current = stageRes;
      }
    }
    color = current;
  }
  if (key.specularEnabled) {
    const ValueId added = b.sat4(b.add4(color, getSpecular()));
    color = b.merge4(color, added, 0x7u);
  }

  // Alpha test tail.
  if (emitAlphaTest) {
    const ValueId runtimeFunc =
        b.loadU(RuntimeUniformSource::FsVolatile, RuntimeUniformField::FsVolatileAlphaTest,
                ValueType::u32Ty(1u));
    const ValueId alphaRef = b.loadU(RuntimeUniformSource::FsVolatile,
                                     RuntimeUniformField::FsVolatileAlphaRef, ValueType::f32Ty(1u));
    ValueId activeFunc = runtimeFunc;
    if (fcEnabled) {
      const ValueId fcAlpha =
          b.emit(ValueType::u32Ty(1u), LoadFunctionConstant{FunctionConstantId::AlphaTestEnable});
      const ValueId isDyn = b.cmp1(BinaryKind::Eq, fcAlpha, b.cU(8u));
      activeFunc = b.sel1(isDyn, runtimeFunc, fcAlpha);
    }
    const ValueId pass = b.computeAlphaTestPass(activeFunc, b.lane(color, 3u), alphaRef);
    const ValueId shouldDiscard = b.un(UnaryKind::Not, ValueType::boolTy(1u), pass);
    b.emitVoid(Discard{shouldDiscard});
  }

  // Fog tail: table fog selects eye-space W (`1 / |pos.w|`) when fogSource == 2
  // (perspective projection) and fragment depth `in.position.z` when fogSource == 0.
  if (emitFog) {
    const ValueId fogColor = b.loadU(RuntimeUniformSource::FfpPsConsts,
                                     RuntimeUniformField::FfpPsFogColor, ValueType::f32Ty(4u));
    const ValueId fogStart = b.loadU(RuntimeUniformSource::FfpPsConsts,
                                     RuntimeUniformField::FfpPsFogStart, ValueType::f32Ty(1u));
    const ValueId fogEnd = b.loadU(RuntimeUniformSource::FfpPsConsts,
                                   RuntimeUniformField::FfpPsFogEnd, ValueType::f32Ty(1u));
    const ValueId fogDensity = b.loadU(RuntimeUniformSource::FfpPsConsts,
                                       RuntimeUniformField::FfpPsFogDensity, ValueType::f32Ty(1u));
    const ValueId runtimeFogSrc =
        b.loadU(RuntimeUniformSource::FfpPsConsts, RuntimeUniformField::FfpPsFogSource,
                ValueType::u32Ty(1u));
    const ValueId vFog = b.sat1(b.emit(ValueType::f32Ty(1u), LoadInput{inFogId}));
    const ValueId vpos = b.emit(ValueType::f32Ty(4u), LoadInput{inPosId});
    const ValueId invPosW = b.div1(b.cF(1.0f), b.max1(b.abs1(b.lane(vpos, 3u)), b.cF(1.0e-8f)));
    const ValueId fogDepth =
        b.sel1(b.cmp1(BinaryKind::Eq, runtimeFogSrc, b.cU(2u)), invPosW, b.lane(vpos, 2u));

    ValueId fogFactor{};
    if (fcEnabled) {
      const ValueId fcFog =
          b.emit(ValueType::u32Ty(1u), LoadFunctionConstant{FunctionConstantId::FogEnable});
      const ValueId runtimeFogMode =
          b.loadU(RuntimeUniformSource::FfpPsConsts, RuntimeUniformField::FfpPsFogMode,
                  ValueType::u32Ty(1u));
      const ValueId rtTable =
          b.computeFogFactor(runtimeFogMode, fogDepth, fogStart, fogEnd, fogDensity);
      const ValueId rtFactor =
          b.sel1(b.cmp1(BinaryKind::Eq, runtimeFogSrc, b.cU(1u)), vFog, rtTable);

      const ValueId fcTable = b.computeFogFactor(fcFog, fogDepth, fogStart, fogEnd, fogDensity);
      const ValueId isOff = b.cmp1(BinaryKind::Eq, fcFog, b.cU(0u));
      const ValueId isVertex = b.cmp1(BinaryKind::Eq, fcFog, b.cU(4u));
      const ValueId isTable =
          b.bin(BinaryKind::And, ValueType::boolTy(1u), b.cmp1(BinaryKind::Ge, fcFog, b.cU(1u)),
                b.cmp1(BinaryKind::Le, fcFog, b.cU(3u)));
      fogFactor = b.sel1(isTable, fcTable, rtFactor);
      fogFactor = b.sel1(isVertex, vFog, fogFactor);
      fogFactor = b.sel1(isOff, b.cF(1.0f), fogFactor);
    } else {
      const ValueId fogMode = b.loadU(RuntimeUniformSource::FfpPsConsts,
                                      RuntimeUniformField::FfpPsFogMode, ValueType::u32Ty(1u));
      const ValueId tableF = b.computeFogFactor(fogMode, fogDepth, fogStart, fogEnd, fogDensity);
      fogFactor = b.sel1(b.cmp1(BinaryKind::Eq, runtimeFogSrc, b.cU(1u)), vFog, tableF);
    }
    const ValueId fogged = b.mix4(fogColor, color, b.splat4(fogFactor));
    color = b.merge4(color, fogged, 0x7u);
  }

  if (const u32 ditherKind = abi.ditherTargetPacked & 0x3u; ditherKind != 0u) {
    float sr = 0.0f;
    float sg = 0.0f;
    float sb = 0.0f;
    float sa = 0.0f;
    if (ditherKind == 1u) {
      sr = 1.0f / 31.0f;
      sg = 1.0f / 63.0f;
      sb = 1.0f / 31.0f;
    } else if (ditherKind == 2u) {
      sr = 1.0f / 31.0f;
      sg = 1.0f / 31.0f;
      sb = 1.0f / 31.0f;
    } else if (ditherKind == 3u) {
      sr = 1.0f / 15.0f;
      sg = 1.0f / 15.0f;
      sb = 1.0f / 15.0f;
      sa = 1.0f / 15.0f;
    }
    const ValueId vpos = b.emit(ValueType::f32Ty(4u), LoadInput{inPosId});
    const ValueId px = b.un(UnaryKind::Floor, ValueType::f32Ty(1u), b.lane(vpos, 0u));
    const ValueId py = b.un(UnaryKind::Floor, ValueType::f32Ty(1u), b.lane(vpos, 1u));
    auto bitOf = [&](ValueId coord, float scale) -> ValueId {
      return b.un(UnaryKind::Floor, ValueType::f32Ty(1u),
                  b.mul1(b.un(UnaryKind::Frc, ValueType::f32Ty(1u), b.mul1(coord, b.cF(scale))),
                         b.cF(2.0f)));
    };
    const ValueId x0 = bitOf(px, 0.5f);
    const ValueId y0 = bitOf(py, 0.5f);
    const ValueId x1 = bitOf(px, 0.25f);
    const ValueId y1 = bitOf(py, 0.25f);
    const ValueId d0 = b.abs1(b.sub1(x0, y0));
    const ValueId d1 = b.abs1(b.sub1(x1, y1));
    ValueId idx = b.mul1(d0, b.cF(8.0f));
    idx = b.add1(idx, b.mul1(y0, b.cF(4.0f)));
    idx = b.add1(idx, b.mul1(d1, b.cF(2.0f)));
    idx = b.add1(idx, y1);
    const ValueId bayer = b.sub1(b.mul1(idx, b.cF(1.0f / 16.0f)), b.cF(15.0f / 32.0f));
    color = b.sat4(b.add4(b.sat4(color), b.mul4(b.splat4(bayer), b.cF4(sr, sg, sb, sa))));
  }

  const ValueId finalColor =
      halfColor0 ? b.un(UnaryKind::CastF32ToF16, ValueType::f16Ty(4u), color) : color;
  b.emitVoid(StoreOutput{outColor0, finalColor});
  if (emitSampleMask) {
    const ValueId smVal = b.loadU(RuntimeUniformSource::FsVolatile,
                                  RuntimeUniformField::FsVolatileSampleMask, ValueType::u32Ty(1u));
    b.emitVoid(StoreOutput{outSampleMask, smVal});
  }

  abi.usesFfpPsConsts = false;
  for (const auto& inst : b.mod.instructions) {
    if (inst.dead) continue;
    if (const auto* lru = std::get_if<LoadRuntimeUniform>(&inst.payload)) {
      if (lru->source == RuntimeUniformSource::FfpPsConsts) {
        abi.usesFfpPsConsts = true;
        break;
      }
    }
  }
  b.mod.abiContract = abi;
  return std::move(b.mod);
}

// ============================================================================
// Fixed-Function Vertex Pipeline -> SSA IR
// ============================================================================
std::optional<IrModule> lowerFfpVertexToSsaIr(const core::FfpVertexKey& key,
                                              const drawshader::ShaderSourceContext& context,
                                              bool allowDebugOverrides) {
  if (util::getenvFlag("DXMT9_DEBUG_FORCE_FULLSCREEN_VERTEX") ||
      (!allowDebugOverrides && util::getenvFlag("DXMT9_DEBUG_FLIP_VERTEX_Y"))) {
    return std::nullopt;
  }
  const auto layout = ffp::decodeFixedFunctionVertexLayout(context.vertexDecl);
  if (!layout || !layout->valid) {
    // Rare no-layout fullscreen triangle fallback stays on MSL.
    return std::nullopt;
  }

  std::optional<shaders::VertexDescriptorSpec> ffpStageInSpec;
  if (context.useStageInVertexFetch && context.meshEmulationMode == 0u) {
    ffpStageInSpec = ffp::buildFfpVertexDescriptorSpec(
        *layout, ffp::makeSyntheticFfpStreamFacts(*layout, layout->stride, true, true));
  }
  const bool useStageIn = ffpStageInSpec.has_value();

  FfpIrBuilder b(d3d9bc::D3DShaderStage::Vertex);
  b.mod.hash = key.hash;

  IrAbiContract abi{};
  abi.meshEmulationMode = context.meshEmulationMode;
  abi.bindingMode = BindingMode::DirectSlots;
  abi.vertexFetchMode = useStageIn ? VertexFetchMode::StageIn : VertexFetchMode::RawBufferPull;
  abi.vsOutLayout = context.vsOutLayout;
  abi.vertexStreamMask = useStageIn ? 0u : (layout->streamMask ? layout->streamMask : 1u);
  for (u32 st = 0u; st < core::kMaxStreams; ++st) {
    abi.vertexStreamStrides[st] = layout->streamStrides[st];
  }
  abi.vertexDefaultStride = layout->stride;
  abi.clipPlaneMask = static_cast<u8>((key.clipPlaneMask | context.clipPlaneMask) &
                                      ((1u << core::kMaxClipPlanes) - 1u));
  abi.usesFfpVsConsts = true;
  abi.usesProgVsFixup = false;
  abi.usesVsConsts = false;
  abi.needsVertexFetch = true;
  abi.usesDrawVolatile = (abi.vertexFetchMode != VertexFetchMode::StageIn);

  // Register vertex inputs matching buildFfpVertexDescriptorSpec attribute indices 0..14.
  std::array<InputId, 16> attrInputIds{};
  auto registerAttr = [&](u32 attrIdx, u32 stream, u16 offset, u8 d3dType) -> ValueId {
    abi.vertexInputs[attrIdx] = VertexInputAbiBinding{
        .valid = true,
        .read = true,
        .stream = static_cast<u8>(stream),
        .offset = offset,
        .d3dType = d3dType,
    };
    const InputId inId = b.addInput(attrIdx, attrIdx, InputSemantic::Other, 0u, attrIdx);
    attrInputIds[attrIdx] = inId;
    if (useStageIn) {
      return b.emit(ValueType::f32Ty(4u), LoadInput{inId});
    }
    const u32 stStride = stream < core::kMaxStreams && layout->streamStrides[stream] != 0u
                             ? layout->streamStrides[stream]
                             : layout->stride;
    return b.emit(ValueType::f32Ty(4u), LoadVertexStream{static_cast<u8>(stream), offset, d3dType,
                                                         static_cast<u16>(stStride), inId});
  };

  // Outputs matching VSOut user(locnN) layout.
  const OutputId outPos = b.addOutput(0u, 0u, OutputSemantic::Position, 0u, 0u);
  OutputId outColor{};
  if (shaders::vsoutEmitColor(context.vsOutLayout)) {
    outColor = b.addOutput(0u, 0u, OutputSemantic::Color, 10u, 0u);
  }
  OutputId outSecondaryColor{};
  if (shaders::vsoutEmitSecondaryColor(context.vsOutLayout)) {
    outSecondaryColor = b.addOutput(1u, 1u, OutputSemantic::SecondaryColor, 10u, 1u);
  }
  std::array<OutputId, kMaxTextureStages> outTexcoords{};
  for (u32 st = 0u; st < kMaxTextureStages; ++st) {
    if (shaders::vsoutEmitTexcoord(context.vsOutLayout, st)) {
      outTexcoords[st] = b.addOutput(st, 2u + st, OutputSemantic::Texcoord, 5u, st);
    }
  }
  OutputId outFog{};
  if (shaders::vsoutEmitFogFactor(context.vsOutLayout)) {
    outFog = b.addOutput(0u, 10u, OutputSemantic::Fog, 11u, 0u, ValueType::f32Ty(1u));
  }
  OutputId outPointSize{};
  if (shaders::vsoutEmitPointSize(context.vsOutLayout)) {
    outPointSize = b.addOutput(2u, shaders::kPointSize0LocationIndex, OutputSemantic::PointSize, 4u,
                               0u, ValueType::f32Ty(1u));
  }
  std::array<OutputId, core::kMaxClipPlanes> outClipDists{};
  u32 clipOutCount = 0u;
  u32 singleClipIdx = 0u;
  const bool anyClipPlane =
      shaders::generated::ffpClipPlanesEnabled(key.clipPlaneMask, context.clipPlaneMask);
  const u32 activeClipMask =
      (key.clipPlaneMask | context.clipPlaneMask) & ((1u << core::kMaxClipPlanes) - 1u);
  const u32 activeClipCount = anyClipPlane ? static_cast<u32>(std::popcount(activeClipMask)) : 0u;
  if (activeClipCount == 1u) {
    clipOutCount = 1u;
    singleClipIdx = static_cast<u32>(std::countr_zero(activeClipMask));
    outClipDists[0] = b.addOutput(0u, shaders::kClipDistanceLocationIndex,
                                  OutputSemantic::ClipDistance, 0u, 0u, ValueType::f32Ty(1u));
  } else if (activeClipCount >= 2u) {
    clipOutCount = core::kMaxClipPlanes;
    for (u32 i = 0u; i < core::kMaxClipPlanes; ++i) {
      outClipDists[i] = b.addOutput(i, shaders::kClipDistanceLocationIndex,
                                    OutputSemantic::ClipDistance, 0u, 0u, ValueType::f32Ty(1u));
    }
  }

  // Helper to load a 4x4 matrix from FfpVsConsts at `baseOffset`.
  auto loadMat4 = [&](size_t baseOffset) -> std::array<ValueId, 4> {
    return {
        b.loadFfpVsF4(baseOffset + 0u),
        b.loadFfpVsF4(baseOffset + 16u),
        b.loadFfpVsF4(baseOffset + 32u),
        b.loadFfpVsF4(baseOffset + 48u),
    };
  };
  auto loadMat3 = [&](size_t baseOffset) -> std::array<ValueId, 3> {
    return {
        b.loadFfpVsF4(baseOffset + 0u),
        b.loadFfpVsF4(baseOffset + 16u),
        b.loadFfpVsF4(baseOffset + 32u),
    };
  };

  // Load diffuse / specular / pointSize / texcoords on demand, caching each attribute once.
  const u8 posType = layout->positionType <= 16u ? layout->positionType
                                                 : static_cast<u8>(layout->positionComponents == 4u
                                                                       ? ffp::kD3DDeclTypeFloat4
                                                                       : ffp::kD3DDeclTypeFloat3);
  ValueId rawPos =
      registerAttr(0u, layout->positionStream, static_cast<u16>(layout->positionOffset), posType);

  ValueId diffuseVal = layout->hasDiffuse ? registerAttr(2u, layout->diffuseStream,
                                                         static_cast<u16>(layout->diffuseOffset),
                                                         layout->diffuseType)
                                          : b.cF4Splat(1.0f);
  ValueId specularVal = layout->hasSpecular ? registerAttr(3u, layout->specularStream,
                                                           static_cast<u16>(layout->specularOffset),
                                                           layout->specularType)
                                            : b.cF4Splat(0.0f);

  std::array<ValueId, kMaxTextureStages> loadedTexAttrs{};
  auto loadVertexTexcoord = [&](u32 tcIdx) -> ValueId {
    if (tcIdx >= kMaxTextureStages || !layout->hasTexcoord[tcIdx]) {
      return b.cF4(0.0f, 0.0f, 1.0f, 1.0f);
    }
    if (!loadedTexAttrs[tcIdx].valid()) {
      const u32 comps = layout->texcoordComponents[tcIdx];
      const u8 tcType = layout->texcoordType[tcIdx] <= 16u
                            ? layout->texcoordType[tcIdx]
                            : static_cast<u8>(ffp::kD3DDeclTypeFloat1 + (comps - 1u));
      const ValueId raw = registerAttr(7u + tcIdx, layout->texcoordStream[tcIdx],
                                       static_cast<u16>(layout->texcoordOffset[tcIdx]), tcType);
      // Match `makeFfpVertexSource` exact component fill (z=1.0, w=1.0 for 1/2-comp texcoords!).
      if (comps == 1u) {
        loadedTexAttrs[tcIdx] = b.mk4(b.lane(raw, 0u), b.cF(0.0f), b.cF(1.0f), b.cF(1.0f));
      } else if (comps == 2u) {
        loadedTexAttrs[tcIdx] = b.mk4(b.lane(raw, 0u), b.lane(raw, 1u), b.cF(1.0f), b.cF(1.0f));
      } else if (comps == 3u) {
        loadedTexAttrs[tcIdx] =
            b.mk4(b.lane(raw, 0u), b.lane(raw, 1u), b.lane(raw, 2u), b.cF(1.0f));
      } else {
        loadedTexAttrs[tcIdx] = raw;
      }
    }
    return loadedTexAttrs[tcIdx];
  };

  ValueId outPosVal{};
  ValueId cameraPos = b.cF4(0.0f, 0.0f, 0.0f, 1.0f);
  ValueId lightingNormal = b.cF4Splat(0.0f);

  if (layout->preTransformed) {
    const ValueId inW = b.lane(rawPos, 3u);
    const ValueId clipW = b.sel1(b.cmp1(BinaryKind::Gt, b.abs1(inW), b.cF(1.0e-8f)),
                                 b.div1(b.cF(1.0f), inW), b.cF(1.0f));
    const ValueId vpOriginX = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, viewportOrigin) + 0u);
    const ValueId vpOriginY = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, viewportOrigin) + 4u);
    const ValueId vpSizeX =
        b.max1(b.loadFfpVsScalarF32(offsetof(FfpVsConsts, viewportSize) + 0u), b.cF(1.0f));
    const ValueId vpSizeY =
        b.max1(b.loadFfpVsScalarF32(offsetof(FfpVsConsts, viewportSize) + 4u), b.cF(1.0f));
    const ValueId sx = b.add1(b.lane(rawPos, 0u), b.cF(0.5f));
    const ValueId sy = b.add1(b.lane(rawPos, 1u), b.cF(0.5f));
    const ValueId ndcX =
        b.sub1(b.mul1(b.div1(b.sub1(sx, vpOriginX), vpSizeX), b.cF(2.0f)), b.cF(1.0f));
    const ValueId ndcY =
        b.sub1(b.cF(1.0f), b.mul1(b.div1(b.sub1(sy, vpOriginY), vpSizeY), b.cF(2.0f)));
    outPosVal =
        b.mk4(b.mul1(ndcX, clipW), b.mul1(ndcY, clipW), b.mul1(b.lane(rawPos, 2u), clipW), clipW);
  } else {
    // Transformed path: force homogeneous W = 1.0f (Wine `test_ffp_w`).
    ValueId inPosition = b.merge4(rawPos, b.cF4Splat(1.0f), 0x8u);
    ValueId inNormal =
        layout->hasNormal
            ? b.merge4(registerAttr(1u, layout->normalStream,
                                    static_cast<u16>(layout->normalOffset), layout->normalType),
                       b.cF4Splat(0.0f), 0x8u)
            : b.cF4Splat(0.0f);

    if (shaders::generated::ffpTweenActive(key.vertexBlend, layout->preTransformed,
                                           layout->hasPosition1, layout->hasNormal1)) {
      const ValueId t4 = b.splat4(b.loadFfpVsScalarF32(offsetof(FfpVsConsts, tweenFactor)));
      if (layout->hasPosition1) {
        const ValueId rawPos1 =
            registerAttr(15u, layout->position1Stream, static_cast<u16>(layout->position1Offset),
                         layout->position1Type);
        const ValueId inPos1 = b.merge4(rawPos1, b.cF4Splat(1.0f), 0x8u);
        inPosition = b.merge4(b.mix4(inPosition, inPos1, t4), b.cF4Splat(1.0f), 0x8u);
      }
      if (layout->hasNormal1 && layout->hasNormal) {
        if (const auto n1Idx = ffp::ffpNormal1AttrIndex(*layout)) {
          const ValueId rawNorm1 =
              registerAttr(*n1Idx, layout->normal1Stream, static_cast<u16>(layout->normal1Offset),
                           layout->normal1Type);
          const ValueId inNorm1 = b.merge4(rawNorm1, b.cF4Splat(0.0f), 0x8u);
          inNormal = b.merge4(b.mix4(inNormal, inNorm1, t4), b.cF4Splat(0.0f), 0x8u);
        }
      }
    }

    const auto blendPlan = shaders::generated::resolveVertexBlendPlan(
        key.vertexBlend, key.indexedVertexBlend, layout->hasBlendWeight, layout->hasBlendIndices);
    bool emitVertexBlend = false;
    bool rigidIndexed0 = false;
    bool indexedBlend = false;
    u32 activeWeightCount = 0u;
    std::visit(
        [&](const auto& plan) {
          using T = std::decay_t<decltype(plan)>;
          if constexpr (std::is_same_v<T, shaders::generated::VertexBlendIndexedRigid>) {
            emitVertexBlend = true;
            rigidIndexed0 = true;
            indexedBlend = true;
          } else if constexpr (std::is_same_v<T, shaders::generated::VertexBlendWeighted>) {
            emitVertexBlend = true;
            activeWeightCount = plan.weightCount;
            indexedBlend = plan.indexed;
          }
        },
        blendPlan);

    ValueId clipPos{};
    ValueId cameraNormal{};
    if (emitVertexBlend) {
      std::array<ValueId, 4> w{};
      w.fill(b.cF(0.0f));
      if (rigidIndexed0) {
        w[0] = b.cF(1.0f);
      } else {
        const u32 bwComps = std::clamp<u32>(layout->blendWeightComponents, 1u, 4u);
        const u8 bwType = layout->blendWeightType <= 16u
                              ? layout->blendWeightType
                              : static_cast<u8>(ffp::kD3DDeclTypeFloat1 + (bwComps - 1u));
        const ValueId rawBw = registerAttr(5u, layout->blendWeightStream,
                                           static_cast<u16>(layout->blendWeightOffset), bwType);
        // R20: D3D9 vertex blend weights are not clamped to [0, 1].
        ValueId wSum = b.cF(0.0f);
        for (u32 i = 0u; i < activeWeightCount; ++i) {
          w[i] = (i < bwComps) ? b.lane(rawBw, static_cast<u8>(i)) : b.cF(0.0f);
          wSum = b.add1(wSum, w[i]);
        }
        w[activeWeightCount] = b.sub1(b.cF(1.0f), wSum);
      }

      const bool indexed = indexedBlend;
      ValueId rawIndices{};
      if (indexed) {
        const u8 biType = (layout->blendIndicesType == static_cast<u8>(ffp::kD3DDeclTypeD3DColor))
                              ? static_cast<u8>(ffp::kD3DDeclTypeUByte4)
                              : layout->blendIndicesType;
        rawIndices = registerAttr(6u, layout->blendIndicesStream,
                                  static_cast<u16>(layout->blendIndicesOffset), biType);
      }

      // Pre-evaluate all 4 blend matrices once when indexed, or directly when non-indexed.
      auto evalBlendMatrix = [&](u32 mIdx, ValueId& outClip, ValueId& outCamPos,
                                 ValueId& outCamNorm) {
        constexpr size_t kMat4Bytes = 64u;
        outClip = b.mulMat4Vec4(
            loadMat4(offsetof(FfpVsConsts, ffpBlendWorldViewProj) + mIdx * kMat4Bytes), inPosition);
        outCamPos = b.mulMat4Vec4(
            loadMat4(offsetof(FfpVsConsts, ffpBlendWorldView) + mIdx * kMat4Bytes), inPosition);
        outCamNorm = b.mulMat3Vec3(
            loadMat3(offsetof(FfpVsConsts, ffpBlendNormalMatrix) + mIdx * kMat4Bytes), inNormal);
      };

      std::array<ValueId, 4> preClip{};
      std::array<ValueId, 4> preCamPos{};
      std::array<ValueId, 4> preCamNorm{};
      if (indexed) {
        for (u32 m = 0u; m < 4u; ++m) {
          evalBlendMatrix(m, preClip[m], preCamPos[m], preCamNorm[m]);
        }
      }

      clipPos = b.cF4Splat(0.0f);
      cameraPos = b.cF4Splat(0.0f);
      cameraNormal = b.cF4Splat(0.0f);
      for (u32 m = 0u; m <= activeWeightCount; ++m) {
        ValueId bClip{};
        ValueId bCamPos{};
        ValueId bCamNorm{};
        if (indexed) {
          static constexpr std::array<u8, 4> kD3dColorBgraLane = {2u, 1u, 0u, 3u};
          const u8 idxLane =
              layout->blendIndicesIsD3dColor ? kD3dColorBgraLane[m] : static_cast<u8>(m);
          const ValueId idxF = b.lane(rawIndices, idxLane);
          const ValueId is1 = b.cmp1(BinaryKind::Eq, idxF, b.cF(1.0f));
          const ValueId is2 = b.cmp1(BinaryKind::Eq, idxF, b.cF(2.0f));
          const ValueId is3 = b.cmp1(BinaryKind::Ge, idxF, b.cF(3.0f));
          bClip =
              b.sel1(is3, preClip[3], b.sel1(is2, preClip[2], b.sel1(is1, preClip[1], preClip[0])));
          bCamPos = b.sel1(is3, preCamPos[3],
                           b.sel1(is2, preCamPos[2], b.sel1(is1, preCamPos[1], preCamPos[0])));
          bCamNorm = b.sel1(is3, preCamNorm[3],
                            b.sel1(is2, preCamNorm[2], b.sel1(is1, preCamNorm[1], preCamNorm[0])));
        } else {
          evalBlendMatrix(m, bClip, bCamPos, bCamNorm);
        }
        const ValueId w4 = b.splat4(w[m]);
        clipPos = b.mad4(bClip, w4, clipPos);
        cameraPos = b.mad4(bCamPos, w4, cameraPos);
        cameraNormal = b.mad4(bCamNorm, w4, cameraNormal);
      }
    } else {
      clipPos = b.mulMat4Vec4(loadMat4(offsetof(FfpVsConsts, ffpWorldViewProj)), inPosition);
      cameraPos = b.mulMat4Vec4(loadMat4(offsetof(FfpVsConsts, ffpWorldView)), inPosition);
      cameraNormal = b.mulMat3Vec3(loadMat3(offsetof(FfpVsConsts, ffpNormalMatrix)), inNormal);
    }

    lightingNormal =
        key.normalizeNormals ? b.safeNormalize3(cameraNormal, b.cF4Splat(0.0f)) : cameraNormal;
    const ValueId hpfX = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, halfPixelFixup) + 0u);
    const ValueId hpfY = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, halfPixelFixup) + 4u);
    const ValueId cw = b.lane(clipPos, 3u);
    outPosVal = b.mk4(b.add1(b.lane(clipPos, 0u), b.mul1(hpfX, cw)),
                      b.add1(b.lane(clipPos, 1u), b.mul1(hpfY, cw)), b.lane(clipPos, 2u), cw);
  }

  // Stage texcoords + TexGen + Texture Transform matrices.
  constexpr u32 kTciIndexMask = 0x0000ffffu;
  constexpr u32 kTciGenMask = 0xffff0000u;
  constexpr u32 kTciCameraSpaceNormal = 0x00010000u;
  constexpr u32 kTciCameraSpacePosition = 0x00020000u;
  constexpr u32 kTciCameraSpaceReflection = 0x00030000u;
  constexpr u32 kTciSphereMap = 0x00040000u;

  for (u32 st = 0u; st < kMaxTextureStages; ++st) {
    if (!outTexcoords[st].valid()) {
      continue;
    }
    const u32 tcIndex = key.texCoordGen[st] & kTciIndexMask;
    const u32 tcGen = key.texCoordGen[st] & kTciGenMask;
    ValueId tc = loadVertexTexcoord(tcIndex);
    if (!layout->preTransformed) {
      if (tcGen == kTciCameraSpacePosition) {
        tc = b.merge4(cameraPos, b.cF4Splat(1.0f), 0x8u);
      } else if (tcGen == kTciCameraSpaceNormal) {
        tc = b.merge4(lightingNormal, b.cF4Splat(1.0f), 0x8u);
      } else if (tcGen == kTciCameraSpaceReflection || tcGen == kTciSphereMap) {
        // D3D9 SDK & DXVK: incident ray I = normalize(cameraPos.xyz) (fallback +Z);
        // reflect(I, N) = I - 2 * dot(N, I) * N.
        const ValueId inc = b.safeNormalize3(cameraPos, b.cF4(0.0f, 0.0f, 1.0f, 0.0f));
        const ValueId ndoti = b.dp3(lightingNormal, inc);
        const ValueId refl =
            b.sub4(inc, b.mul4(lightingNormal, b.splat4(b.mul1(b.cF(2.0f), ndoti))));
        if (tcGen == kTciCameraSpaceReflection) {
          tc = b.merge4(refl, b.cF4Splat(1.0f), 0x8u);
        } else {
          // R17: SphereMap matching Wine visual.c:29067 / glsl_shader.c:9338-9342.
          const ValueId rx = b.lane(refl, 0u);
          const ValueId ry = b.lane(refl, 1u);
          const ValueId rz = b.lane(refl, 2u);
          const ValueId rz1 = b.sub1(rz, b.cF(1.0f));
          const ValueId rxy2 = b.dp2(refl, refl);
          const ValueId m =
              b.mul1(b.cF(2.0f), b.sqrt1(b.max1(b.add1(rxy2, b.mul1(rz1, rz1)), b.cF(0.0f))));
          const ValueId mValid = b.cmp1(BinaryKind::Gt, m, b.cF(1.0e-8f));
          const ValueId safeM = b.max1(m, b.cF(1.0e-8f));
          const ValueId u = b.sel1(mValid, b.add1(b.div1(rx, safeM), b.cF(0.5f)), b.cF(0.5f));
          const ValueId v = b.sel1(mValid, b.add1(b.div1(ry, safeM), b.cF(0.5f)), b.cF(0.5f));
          tc = b.mk4(u, v, b.cF(0.0f), b.cF(1.0f));
        }
      }
    }

    // Apply per-stage texture transform matrix: D3D9 row-vector multiply `tc * M`
    // (FfpSemantics.lean, R-VERIF-27.4). Pre-transformed (XYZRHW) vertices and
    // COUNT1 bypass the matrix (Wine utils.c:5538); passthrough 1D/2D coords
    // expand as (u,1,0,0) / (u,v,1,0) so row 3/4 does not shift 2D coords.
    const u32 flags = key.texTransformFlags[st];
    const u32 count = flags & 0xffu;
    if (!layout->preTransformed && count >= 2u && count <= 4u) {
      ValueId xfCoord = tc;
      if (tcGen == 0u && tcIndex < kMaxTextureStages && layout->hasTexcoord[tcIndex]) {
        const u32 comps = layout->texcoordComponents[tcIndex];
        if (comps == 1u) {
          xfCoord = b.mk4(b.lane(tc, 0u), b.cF(1.0f), b.cF(0.0f), b.cF(0.0f));
        } else if (comps == 2u) {
          xfCoord = b.mk4(b.lane(tc, 0u), b.lane(tc, 1u), b.cF(1.0f), b.cF(0.0f));
        }
      }
      const size_t baseOff = offsetof(FfpVsConsts, ffpTextureTransforms) + st * 64u;
      const ValueId r0 = b.loadFfpVsF4(baseOff + 0u);
      const ValueId r1 = b.loadFfpVsF4(baseOff + 16u);
      const ValueId r2 = b.loadFfpVsF4(baseOff + 32u);
      const ValueId r3 = b.loadFfpVsF4(baseOff + 48u);
      ValueId transformed = b.mul4(b.splat4(b.lane(xfCoord, 0u)), r0);
      transformed = b.mad4(b.splat4(b.lane(xfCoord, 1u)), r1, transformed);
      transformed = b.mad4(b.splat4(b.lane(xfCoord, 2u)), r2, transformed);
      transformed = b.mad4(b.splat4(b.lane(xfCoord, 3u)), r3, transformed);
      if (count == 2u) {
        tc = b.mk4(b.lane(transformed, 0u), b.lane(transformed, 1u), b.cF(0.0f), b.cF(1.0f));
      } else if (count == 3u) {
        tc = b.mk4(b.lane(transformed, 0u), b.lane(transformed, 1u), b.lane(transformed, 2u),
                   b.cF(1.0f));
      } else {
        tc = transformed;
      }
    }
    b.emitVoid(StoreOutput{outTexcoords[st], tc});
  }

  // Vertex lighting (Directional / Point / Spot, 8 lights, specular, localViewer).
  // Per D3D9 spec (FfpLightingSemantics.lean, R-VERIF-32.1), D3DRS_LIGHTING=TRUE
  // computes emissive + ambient * globalAmbient even when 0 lights are enabled.
  ValueId finalDiffuse = diffuseVal;
  ValueId finalSpecular = specularVal;
  if (shaders::generated::ffpLightingActive(layout->preTransformed, key.lightingEnabled)) {
    auto matSource = [&](u32 mode, size_t fieldOffset) -> ValueId {
      switch (shaders::generated::resolveMaterialSourceForLayout(true, layout->hasDiffuse,
                                                                 layout->hasSpecular, mode)) {
        case shaders::generated::MaterialSource::VertexDiffuse:
          return diffuseVal;
        case shaders::generated::MaterialSource::VertexSpecular:
          return specularVal;
        case shaders::generated::MaterialSource::Material:
          return b.loadFfpVsF4(fieldOffset);
      }
      return b.loadFfpVsF4(fieldOffset);
    };
    const ValueId matEmissive =
        matSource(key.colorMaterialMode[0], offsetof(FfpVsConsts, materialEmissive));
    const ValueId matAmbient =
        matSource(key.colorMaterialMode[1], offsetof(FfpVsConsts, materialAmbient));
    const ValueId matDiffuse =
        matSource(key.colorMaterialMode[2], offsetof(FfpVsConsts, materialDiffuse));
    const ValueId matSpecular =
        matSource(key.colorMaterialMode[3], offsetof(FfpVsConsts, materialSpecular));
    const ValueId globalAmbient = b.loadFfpVsF4(offsetof(FfpVsConsts, globalAmbient));
    const ValueId matPower =
        b.max1(b.lane(b.loadFfpVsF4(offsetof(FfpVsConsts, materialPower)), 0u), b.cF(0.0f));

    ValueId diffAccum = b.mad4(matAmbient, globalAmbient, matEmissive);
    ValueId specAccum = b.cF4Splat(0.0f);
    ValueId eyeVec = b.cF4(0.0f, 0.0f, -1.0f, 0.0f);
    if (key.specularEnabled && key.localViewer) {
      eyeVec = b.safeNormalize3(b.neg4(cameraPos), b.cF4(0.0f, 0.0f, -1.0f, 0.0f));
    }

    for (u32 i = 0u; i < kMaxLights; ++i) {
      if (!key.lightEnabled[i]) continue;
      const u32 lt = key.lightType[i];
      const bool isDir = lt == static_cast<u32>(LightType::Directional);
      const bool isPoint = lt == static_cast<u32>(LightType::Point);
      const bool isSpot = lt == static_cast<u32>(LightType::Spot);
      if (!isDir && !isPoint && !isSpot) continue;

      const ValueId lAmbient = b.loadFfpVsF4(offsetof(FfpVsConsts, lightAmbient) + i * 16u);
      const ValueId lDiffuse = b.loadFfpVsF4(offsetof(FfpVsConsts, lightDiffuse) + i * 16u);
      const ValueId lSpecular = b.loadFfpVsF4(offsetof(FfpVsConsts, lightSpecular) + i * 16u);
      const ValueId lDirRaw = b.loadFfpVsF4(offsetof(FfpVsConsts, lightDirection) + i * 16u);

      ValueId lightVec{};
      ValueId atten = b.cF(1.0f);
      if (isDir) {
        lightVec = b.safeNormalize3(b.neg4(lDirRaw), b.cF4(0.0f, 0.0f, 1.0f, 0.0f));
      } else {
        const ValueId lPos = b.loadFfpVsF4(offsetof(FfpVsConsts, lightPosition) + i * 16u);
        const ValueId lAtten = b.loadFfpVsF4(offsetof(FfpVsConsts, lightAttenuation) + i * 16u);
        const ValueId delta = b.sub4(lPos, cameraPos);
        const ValueId dist = b.length3(delta);
        const ValueId range = b.lane(lPos, 3u);
        lightVec = b.safeNormalize3(delta, b.cF4(0.0f, 0.0f, 1.0f, 0.0f));
        const ValueId attenDenom =
            b.add1(b.add1(b.lane(lAtten, 0u), b.mul1(b.lane(lAtten, 1u), dist)),
                   b.mul1(b.lane(lAtten, 2u), b.mul1(dist, dist)));
        // R18: D3D9 does not clamp attenuation to 1.0 when denominator < 1.0.
        const ValueId rawAtten = b.div1(b.cF(1.0f), b.max1(attenDenom, b.cF(1.0e-8f)));
        atten = b.sel1(b.cmp1(BinaryKind::Gt, dist, range), b.cF(0.0f), rawAtten);
        if (isSpot) {
          const ValueId spotDir = b.safeNormalize3(b.neg4(lDirRaw), b.cF4(0.0f, 0.0f, 1.0f, 0.0f));
          const ValueId rho = b.dp3(spotDir, lightVec);
          const ValueId cone = b.loadFfpVsF4(offsetof(FfpVsConsts, lightSpotCone) + i * 16u);
          const ValueId cosIn = b.lane(cone, 0u);
          const ValueId cosOut = b.lane(cone, 1u);
          const ValueId falloff = b.max1(b.lane(lAtten, 3u), b.cF(0.0f));
          const ValueId spotDenom = b.max1(b.sub1(cosIn, cosOut), b.cF(1.0e-6f));
          const ValueId t = b.sat1(b.div1(b.sub1(rho, cosOut), spotDenom));
          const ValueId between = b.pow1(t, falloff);
          ValueId spotF = b.sel1(b.cmp1(BinaryKind::Ge, rho, cosIn), b.cF(1.0f), between);
          spotF = b.sel1(b.cmp1(BinaryKind::Le, rho, cosOut), b.cF(0.0f), spotF);
          atten = b.mul1(atten, spotF);
        }
      }

      const ValueId atten4 = b.splat4(atten);
      diffAccum = b.mad4(b.mul4(matAmbient, lAmbient), atten4, diffAccum);
      const ValueId ndotl = b.max1(b.dp3(lightingNormal, lightVec), b.cF(0.0f));
      diffAccum = b.mad4(b.mul4(matDiffuse, lDiffuse), b.splat4(b.mul1(ndotl, atten)), diffAccum);
      if (key.specularEnabled) {
        const ValueId halfVec =
            b.safeNormalize3(b.add4(lightVec, eyeVec), b.cF4(0.0f, 0.0f, 1.0f, 0.0f));
        const ValueId ndoth = b.max1(b.dp3(lightingNormal, halfVec), b.cF(0.0f));
        // R19: avoid clamping Power to 1.0 and guard 0^0 against NaN.
        const ValueId powerZero = b.cmp1(BinaryKind::Le, matPower, b.cF(0.0f));
        const ValueId specPow = b.sel1(powerZero, b.cF(1.0f), b.pow1(ndoth, matPower));
        const ValueId specF =
            b.sel1(b.cmp1(BinaryKind::Gt, ndotl, b.cF(0.0f)), specPow, b.cF(0.0f));
        specAccum =
            b.mad4(b.mul4(matSpecular, lSpecular), b.splat4(b.mul1(specF, atten)), specAccum);
      }
    }

    finalDiffuse = b.sat4(b.merge4(diffAccum, matDiffuse, 0x8u));
    if (key.specularEnabled) {
      finalSpecular = b.sat4(b.merge4(specAccum, b.cF4Splat(0.0f), 0x8u));
    }
  }

  // Vertex fog factor.
  if (outFog.valid()) {
    const ValueId appFog = layout->hasSpecular ? b.lane(specularVal, 3u) : b.cF(1.0f);
    ValueId fogF = appFog;
    if (!layout->preTransformed) {
      const ValueId rangeFog = b.loadFfpVsScalarU32(offsetof(FfpVsConsts, rangeFog));
      const ValueId fogDepth = b.sel1(b.cmp1(BinaryKind::Ne, rangeFog, b.cU(0u)),
                                      b.length3(cameraPos), b.abs1(b.lane(cameraPos, 2u)));
      const ValueId fogMode = b.loadFfpVsScalarU32(offsetof(FfpVsConsts, fogMode));
      const ValueId fogStart = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, fogStart));
      const ValueId fogEnd = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, fogEnd));
      const ValueId fogDensity = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, fogDensity));
      const ValueId computedFog =
          b.computeFogFactor(fogMode, fogDepth, fogStart, fogEnd, fogDensity);
      const ValueId hasVertexFogMode =
          b.bin(BinaryKind::And, ValueType::boolTy(1u), b.cmp1(BinaryKind::Ge, fogMode, b.cU(1u)),
                b.cmp1(BinaryKind::Le, fogMode, b.cU(3u)));
      fogF = b.sel1(hasVertexFogMode, computedFog, appFog);
    }
    b.emitVoid(StoreOutput{outFog, fogF});
  }

  // Point size + distance attenuation + clamp.
  if (outPointSize.valid()) {
    ValueId psize =
        layout->hasPointSize
            ? b.lane(registerAttr(4u, layout->pointSizeStream,
                                  static_cast<u16>(layout->pointSizeOffset), layout->pointSizeType),
                     0u)
            : b.loadFfpVsScalarF32(offsetof(FfpVsConsts, pointSize));
    if (shaders::generated::pointScaleActive(layout->preTransformed, key.pointScaleEnable)) {
      const ValueId pDist = b.length3(cameraPos);
      const ValueId vpH = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, viewportSize) + sizeof(float));
      const ValueId scaleA = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, pointScaleA));
      const ValueId scaleB = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, pointScaleB));
      const ValueId scaleC = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, pointScaleC));
      const ValueId atten =
          b.add1(b.add1(scaleA, b.mul1(scaleB, pDist)), b.mul1(scaleC, b.mul1(pDist, pDist)));
      psize = b.mul1(b.mul1(psize, vpH), b.rsq1(b.max1(atten, b.cF(1.0e-6f))));
    }
    const ValueId pMin = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, pointSizeMin));
    const ValueId pMax = b.loadFfpVsScalarF32(offsetof(FfpVsConsts, pointSizeMax));
    psize = b.min1(b.max1(psize, pMin), pMax);
    b.emitVoid(StoreOutput{outPointSize, psize});
  }

  // User clip planes: single active plane emits scalar [[clip_distance]] (no 1.0f cap);
  // two or more active planes emit per-plane [[clip_distance]][6] outputs (MSL fallback).
  if (clipOutCount == 1u && outClipDists[0].valid()) {
    const ValueId cpMask = b.loadFfpVsScalarU32(offsetof(FfpVsConsts, clipPlaneMask));
    const ValueId plane = b.loadFfpVsF4(offsetof(FfpVsConsts, clipPlanes) + singleClipIdx * 16u);
    const ValueId d = b.dp4(plane, outPosVal);
    const ValueId bit =
        b.bin(BinaryKind::BitAnd, ValueType::u32Ty(1u), cpMask, b.cU(1u << singleClipIdx));
    const ValueId active = b.cmp1(BinaryKind::Ne, bit, b.cU(0u));
    b.emitVoid(StoreOutput{outClipDists[0], b.sel1(active, d, b.cF(1.0f))});
  } else if (clipOutCount == core::kMaxClipPlanes) {
    const ValueId cpMask = b.loadFfpVsScalarU32(offsetof(FfpVsConsts, clipPlaneMask));
    for (u32 i = 0u; i < core::kMaxClipPlanes; ++i) {
      const ValueId plane = b.loadFfpVsF4(offsetof(FfpVsConsts, clipPlanes) + i * 16u);
      const ValueId d = b.dp4(plane, outPosVal);
      const ValueId bit = b.bin(BinaryKind::BitAnd, ValueType::u32Ty(1u), cpMask, b.cU(1u << i));
      const ValueId active = b.cmp1(BinaryKind::Ne, bit, b.cU(0u));
      b.emitVoid(StoreOutput{outClipDists[i], b.sel1(active, d, b.cF(1.0f))});
    }
  }

  b.emitVoid(StoreOutput{outPos, outPosVal});
  if (outColor.valid()) {
    b.emitVoid(StoreOutput{outColor, finalDiffuse});
  }
  if (outSecondaryColor.valid()) {
    b.emitVoid(StoreOutput{outSecondaryColor, finalSpecular});
  }

  b.mod.abiContract = abi;
  return std::move(b.mod);
}

}  // namespace dxmt9::ir
