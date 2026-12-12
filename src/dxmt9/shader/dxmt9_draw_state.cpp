#include "dxmt9_draw_state.hpp"
#include "../perf/dxmt9_debug_trace.hpp"
#include "dxmt9_uniform_dirty.hpp"
#include "dxmt9/assert.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <cmath>
#include <memory>
#include <type_traits>

namespace dxmt9::state {

using core::CompareFunc;
using core::FogMode;
using core::StencilOp;

using core::RS_ALPHA_FUNC;
using core::RS_ALPHA_REF;
using core::RS_ALPHA_TEST_ENABLE;
using core::RS_FOG_COLOR;
using core::RS_FOG_DENSITY;
using core::RS_FOG_ENABLE;
using core::RS_FOG_END;
using core::RS_FOG_FROM_VERTEX;
using core::RS_FOG_START;
using core::RS_FOG_TABLE_MODE;
using core::RS_POINTSCALE_A;
using core::RS_POINTSCALE_B;
using core::RS_POINTSCALE_C;
using core::RS_POINTSIZE;
using core::RS_POINTSIZE_MAX;
using core::RS_POINTSIZE_MIN;
using core::RS_RANGE_FOG;
using core::RS_STENCIL_CCW_FAIL;
using core::RS_STENCIL_CCW_FUNC;
using core::RS_STENCIL_CCW_MASK;
using core::RS_STENCIL_CCW_PASS;
using core::RS_STENCIL_CCW_WRITEMASK;
using core::RS_STENCIL_CCW_ZFAIL;
using core::RS_STENCIL_ENABLE;
using core::RS_STENCIL_FAIL;
using core::RS_STENCIL_FUNC;
using core::RS_STENCIL_MASK;
using core::RS_STENCIL_PASS;
using core::RS_STENCIL_REF;
using core::RS_STENCIL_WRITEMASK;
using core::RS_STENCIL_ZFAIL;
using core::RS_TEXTURE_FACTOR;
using core::RS_TWO_SIDED_STENCIL_MODE;
using core::RS_Z_ENABLE;
using core::RS_Z_FUNC;
using core::RS_Z_WRITE_ENABLE;

namespace {

bool probeDisableDepthWriteIsScoped() {
  return debug::probeDisableDepthWriteRow().enabled ||
         debug::probeDisableDepthWriteRows().enabled ||
         debug::probeDisableDepthWriteClassFilter() != debug::IndexedTriangleClassFilter::Any ||
         debug::probeDisableDepthWriteClassFilters().count != 0;
}

bool probeDepthFuncAlwaysIsScoped() {
  return debug::probeDepthFuncAlwaysRow().enabled || debug::probeDepthFuncAlwaysRows().enabled ||
         debug::probeDepthFuncAlwaysClassFilter() != debug::IndexedTriangleClassFilter::Any ||
         debug::probeDepthFuncAlwaysClassFilters().count != 0;
}

}  // namespace

namespace {

std::array<f32, 4> normalizedD3DColor(u32 raw) {
  return {
      static_cast<f32>((raw >> 16) & 0xffu) / 255.0f,
      static_cast<f32>((raw >> 8) & 0xffu) / 255.0f,
      static_cast<f32>(raw & 0xffu) / 255.0f,
      static_cast<f32>((raw >> 24) & 0xffu) / 255.0f,
  };
}

std::array<f32, 4> colorToArray(const core::ColorRGBA& color) {
  return {color.r, color.g, color.b, color.a};
}

std::array<f32, 3> transformRowVector(const core::Matrix4x4& matrix,
                                      const std::array<f32, 3>& value, f32 w) {
  std::array<f32, 3> out{};
  for (std::size_t col = 0; col < out.size(); ++col) {
    out[col] = value[0] * matrix.m[col] + value[1] * matrix.m[4 + col] +
               value[2] * matrix.m[8 + col] + w * matrix.m[12 + col];
  }
  return out;
}

std::array<f32, 3> transformLightDirection(const core::Matrix4x4& view,
                                           const std::array<f32, 3>& direction) {
  auto out = transformRowVector(view, direction, 0.0f);
  const f32 length = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
  if (length > 1.0e-8f) {
    for (auto& component : out) {
      component /= length;
    }
  }
  return out;
}

template <typename T, std::size_t Count>
void copyArrayPrefixToUpload(std::span<std::byte> dst, std::size_t offset,
                             const std::array<T, Count>& src, std::size_t count) {
  static_assert(std::is_trivially_copyable_v<T>);
  const auto clamped = std::min<std::size_t>(count, src.size());
  const auto bytes = clamped * sizeof(T);
  if (bytes == 0) {
    return;
  }
  DXMT_ASSERT(offset + bytes <= dst.size());
  std::memcpy(dst.data() + offset, src.data(), bytes);
}

template <std::size_t Count>
void copyBoolPrefixToUpload(std::span<std::byte> dst, std::size_t offset,
                            const std::array<bool, Count>& src, std::size_t count) {
  const auto clamped = std::min<std::size_t>(count, src.size());
  if (clamped == 0) {
    return;
  }
  DXMT_ASSERT(offset + clamped * sizeof(u32) <= dst.size());
  for (std::size_t i = 0; i < clamped; ++i) {
    const u32 value = src[i] ? 1u : 0u;
    std::memcpy(dst.data() + offset + i * sizeof(u32), &value, sizeof(value));
  }
}

std::size_t uploadPrefixElementCount(std::size_t byteCount, std::size_t offset,
                                     std::size_t elementBytes, std::size_t maxCount) {
  if (byteCount <= offset) {
    return 0;
  }
  const auto bytes = std::min(byteCount - offset, elementBytes * maxCount);
  return bytes / elementBytes;
}

}  // namespace

VsConsts buildVsConsts(core::FlatDrawStateView state) {
  DXMT_ASSERT(state.hasUniformPayload());
  const auto& vsConst = state.uniformPayload().vsConst;
  VsConsts out;
  out.vsFloatConst = vsConst.float4;
  out.vsIntConst = vsConst.int4;
  for (std::size_t i = 0; i < core::kMaxBoolConstants; ++i) {
    out.vsBoolConst[i] = vsConst.bools[i] ? 1u : 0u;
  }
  return out;
}

void buildVsConstsUploadBytes(core::FlatDrawStateView state, uniform::ShaderConstantUploadPlan plan,
                              std::span<std::byte> dst) {
  DXMT_ASSERT(state.hasUniformPayload());
  const auto byteCount = static_cast<std::size_t>(uniform::vsConstantUploadBytes(plan));
  DXMT_ASSERT(dst.size() >= byteCount);
  dst = dst.subspan(0, byteCount);
  std::memset(dst.data(), 0, dst.size());

  const auto& vsConst = state.uniformPayload().vsConst;
  // Preserve the exact byte prefix the old full-struct builder uploaded.
  // If int/bool ranges extend the prefix past unused floats/ints, those
  // earlier bytes must still carry the source constants.
  const auto floatCount =
      uploadPrefixElementCount(byteCount, offsetof(VsConsts, vsFloatConst),
                               sizeof(VsConsts::vsFloatConst[0]), vsConst.float4.size());
  const auto intCount =
      uploadPrefixElementCount(byteCount, offsetof(VsConsts, vsIntConst),
                               sizeof(VsConsts::vsIntConst[0]), vsConst.int4.size());
  const auto boolCount = uploadPrefixElementCount(byteCount, offsetof(VsConsts, vsBoolConst),
                                                  sizeof(u32), vsConst.bools.size());
  copyArrayPrefixToUpload(dst, offsetof(VsConsts, vsFloatConst), vsConst.float4, floatCount);
  copyArrayPrefixToUpload(dst, offsetof(VsConsts, vsIntConst), vsConst.int4, intCount);
  copyBoolPrefixToUpload(dst, offsetof(VsConsts, vsBoolConst), vsConst.bools, boolCount);
}

PsConsts buildPsConsts(core::FlatDrawStateView state) {
  DXMT_ASSERT(state.hasUniformPayload());
  const auto& psConst = state.uniformPayload().psConst;
  PsConsts out;
  out.psFloatConst = psConst.float4;
  out.psIntConst = psConst.int4;
  for (std::size_t i = 0; i < core::kMaxBoolConstants; ++i) {
    out.psBoolConst[i] = psConst.bools[i] ? 1u : 0u;
  }
  return out;
}

void buildPsConstsUploadBytes(core::FlatDrawStateView state, uniform::ShaderConstantUploadPlan plan,
                              std::span<std::byte> dst) {
  DXMT_ASSERT(state.hasUniformPayload());
  const auto byteCount = static_cast<std::size_t>(uniform::psConstantUploadBytes(plan));
  DXMT_ASSERT(dst.size() >= byteCount);
  dst = dst.subspan(0, byteCount);
  std::memset(dst.data(), 0, dst.size());

  const auto& psConst = state.uniformPayload().psConst;
  // Preserve the exact byte prefix the old full-struct builder uploaded.
  // If int/bool ranges extend the prefix past unused floats/ints, those
  // earlier bytes must still carry the source constants.
  const auto floatCount =
      uploadPrefixElementCount(byteCount, offsetof(PsConsts, psFloatConst),
                               sizeof(PsConsts::psFloatConst[0]), psConst.float4.size());
  const auto intCount =
      uploadPrefixElementCount(byteCount, offsetof(PsConsts, psIntConst),
                               sizeof(PsConsts::psIntConst[0]), psConst.int4.size());
  const auto boolCount = uploadPrefixElementCount(byteCount, offsetof(PsConsts, psBoolConst),
                                                  sizeof(u32), psConst.bools.size());
  copyArrayPrefixToUpload(dst, offsetof(PsConsts, psFloatConst), psConst.float4, floatCount);
  copyArrayPrefixToUpload(dst, offsetof(PsConsts, psIntConst), psConst.int4, intCount);
  copyBoolPrefixToUpload(dst, offsetof(PsConsts, psBoolConst), psConst.bools, boolCount);
}

FfpVsConsts buildFfpVsConsts(core::FlatDrawStateView state) {
  const auto& hot = *state.hot;
  DXMT_ASSERT(state.hasUniformPayload());
  const auto& payload = state.uniformPayload();
  FfpVsConsts out;
  for (std::size_t row = 0; row < 4; ++row) {
    for (std::size_t col = 0; col < 4; ++col) {
      out.ffpWorldViewProj[row][col] = payload.worldViewProj.m[row * 4 + col];
      out.ffpWorldView[row][col] = payload.ffpWorldView.m[row * 4 + col];
      out.ffpNormalMatrix[row][col] = payload.ffpNormalMatrix.m[row * 4 + col];
    }
  }
  out.materialEmissive = colorToArray(payload.material.emissive);
  out.materialAmbient = colorToArray(payload.material.ambient);
  out.materialDiffuse = colorToArray(payload.material.diffuse);
  out.materialSpecular = colorToArray(payload.material.specular);
  out.globalAmbient = normalizedD3DColor(core::flatStateOr(hot.renderStates, core::RS_AMBIENT, 0u));
  out.materialPower = {payload.material.power, 0.0f, 0.0f, 0.0f};
  for (std::size_t i = 0; i < core::kMaxLights; ++i) {
    const auto& light = payload.lights[i];
    const auto lightDirection = transformLightDirection(payload.ffpView, light.direction);
    const auto lightPosition = transformRowVector(payload.ffpView, light.position, 1.0f);
    out.lightDiffuse[i] = colorToArray(light.diffuse);
    out.lightSpecular[i] = colorToArray(light.specular);
    out.lightAmbient[i] = colorToArray(light.ambient);
    out.lightDirection[i] = {lightDirection[0], lightDirection[1], lightDirection[2], 0.0f};
    // D3D9 §B.5: position/range/atten/falloff/theta/phi for Point/Spot.
    // For Directional lights the shader skips these fields entirely
    // (see emitLightingBlock branch on key.lightType[i]); we still emit
    // a defined value so the uniform layout is fully initialized.
    out.lightPosition[i] = {lightPosition[0], lightPosition[1], lightPosition[2], light.range};
    out.lightAttenuation[i] = {light.attenuation0, light.attenuation1, light.attenuation2,
                               light.falloff};
    // Precompute the spot half-angle cosines. D3D9 stores theta/phi as
    // full cone angles in radians; the per-vertex spot factor compares
    // dot(L, -SpotDir) to cos(angle/2). Outer (phi) defines the zero-
    // intensity boundary, inner (theta) defines the full-intensity
    // plateau.
    const f32 cosOuter = std::cos(0.5f * light.phi);
    const f32 cosInner = std::cos(0.5f * light.theta);
    out.lightSpotCone[i] = {cosInner, cosOuter, 0.0f, 0.0f};
  }
  for (std::size_t matrix = 0; matrix < out.ffpBlendWorldViewProj.size(); ++matrix) {
    for (std::size_t row = 0; row < 4; ++row) {
      for (std::size_t col = 0; col < 4; ++col) {
        out.ffpBlendWorldViewProj[matrix][row][col] =
            payload.ffpBlendWorldViewProj[matrix].m[row * 4 + col];
        out.ffpBlendWorldView[matrix][row][col] =
            payload.ffpBlendWorldView[matrix].m[row * 4 + col];
        out.ffpBlendNormalMatrix[matrix][row][col] =
            payload.ffpBlendNormalMatrix[matrix].m[row * 4 + col];
      }
    }
  }
  for (std::size_t stage = 0; stage < core::kMaxTextureStages; ++stage) {
    for (std::size_t row = 0; row < 4; ++row) {
      for (std::size_t col = 0; col < 4; ++col) {
        out.ffpTextureTransforms[stage][row][col] =
            payload.textureTransforms[stage].m[row * 4 + col];
      }
    }
  }
  for (std::size_t i = 0; i < core::kMaxClipPlanes; ++i) {
    out.clipPlanes[i] = payload.clipPlanes[i];
  }
  out.halfPixelFixup = core::halfPixelFixup(hot.viewport.viewport);
  out.viewportOrigin = {static_cast<f32>(hot.viewport.viewport.x),
                        static_cast<f32>(hot.viewport.viewport.y)};
  out.viewportSize = {static_cast<f32>(std::max(1u, hot.viewport.viewport.width)),
                      static_cast<f32>(std::max(1u, hot.viewport.viewport.height))};
  out.fogStart = std::bit_cast<f32>(
      core::flatStateOr(hot.renderStates, RS_FOG_START, std::bit_cast<u32>(1.0f)));
  out.fogEnd =
      std::bit_cast<f32>(core::flatStateOr(hot.renderStates, RS_FOG_END, std::bit_cast<u32>(1.0f)));
  out.fogDensity = std::bit_cast<f32>(
      core::flatStateOr(hot.renderStates, RS_FOG_DENSITY, std::bit_cast<u32>(1.0f)));
  out.fogMode = core::flatStateOr(hot.renderStates, RS_FOG_FROM_VERTEX,
                                  static_cast<u32>(core::FogMode::None));
  out.rangeFog = core::flatStateOr(hot.renderStates, RS_RANGE_FOG, 0u) != 0 ? 1u : 0u;
  out.clipPlaneMask = hot.clipPlaneMask;
  // Point-size family: stored as DWORD but reinterpret-cast to float, same
  // pattern as fog start/end/density and D3DSAMP_MIPMAPLODBIAS.
  out.pointSize = std::bit_cast<f32>(
      core::flatStateOr(hot.renderStates, RS_POINTSIZE, std::bit_cast<u32>(1.0f)));
  out.pointSizeMin = std::bit_cast<f32>(
      core::flatStateOr(hot.renderStates, RS_POINTSIZE_MIN, std::bit_cast<u32>(1.0f)));
  out.pointSizeMax = std::bit_cast<f32>(
      core::flatStateOr(hot.renderStates, RS_POINTSIZE_MAX, std::bit_cast<u32>(64.0f)));
  out.pointScaleA = std::bit_cast<f32>(
      core::flatStateOr(hot.renderStates, RS_POINTSCALE_A, std::bit_cast<u32>(1.0f)));
  out.pointScaleB = std::bit_cast<f32>(
      core::flatStateOr(hot.renderStates, RS_POINTSCALE_B, std::bit_cast<u32>(0.0f)));
  out.pointScaleC = std::bit_cast<f32>(
      core::flatStateOr(hot.renderStates, RS_POINTSCALE_C, std::bit_cast<u32>(0.0f)));
  return out;
}

namespace {

// Shared fog-mode resolution over either render-state storage shape. The
// H224 fog PSO-variant bit (fragmentFogCouldApply) and the FfpPsConsts upload
// both go through this single transform so the compile-time fog gate and the
// runtime ffpPs.fogMode can never disagree in the enabled direction.
template <typename StateOr>
ResolvedFragmentFog resolveFragmentFogImpl(StateOr&& stateOr) {
  ResolvedFragmentFog out{};
  const bool fogEnabled = stateOr(RS_FOG_ENABLE, 0u) != 0u;
  if (!fogEnabled) {
    return out;
  }
  out.fogMode = stateOr(RS_FOG_TABLE_MODE, static_cast<u32>(FogMode::None));
  if (out.fogMode == static_cast<u32>(FogMode::None)) {
    out.fogMode = stateOr(RS_FOG_FROM_VERTEX, static_cast<u32>(FogMode::None));
    out.fogSource = out.fogMode != static_cast<u32>(FogMode::None) ? 1u : 0u;
  }
  return out;
}

}  // namespace

bool fragmentAlphaTestEnabled(const core::FlatRenderStateSet& renderStates) {
  if (core::flatStateOr(renderStates, RS_ALPHA_TEST_ENABLE, 0u) == 0u) return false;
  const u32 func =
      core::flatStateOr(renderStates, RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Always));
  return func != static_cast<u32>(CompareFunc::Always);
}

bool fragmentAlphaTestEnabled(const core::RenderStateSnapshot& renderStates) {
  if (renderStates.values.valueOr(RS_ALPHA_TEST_ENABLE, 0u) == 0u) return false;
  const u32 func =
      renderStates.values.valueOr(RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Always));
  return func != static_cast<u32>(CompareFunc::Always);
}

ResolvedFragmentFog resolveFragmentFog(const core::FlatRenderStateSet& renderStates) {
  return resolveFragmentFogImpl(
      [&](u32 key, u32 fallback) { return core::flatStateOr(renderStates, key, fallback); });
}

ResolvedFragmentFog resolveFragmentFog(const core::RenderStateSnapshot& renderStates) {
  return resolveFragmentFogImpl(
      [&](u32 key, u32 fallback) { return renderStates.values.valueOr(key, fallback); });
}

bool fragmentFogCouldApply(const core::FlatRenderStateSet& renderStates) {
  return resolveFragmentFog(renderStates).fogMode != static_cast<u32>(FogMode::None);
}

bool fragmentFogCouldApply(const core::RenderStateSnapshot& renderStates) {
  return resolveFragmentFog(renderStates).fogMode != static_cast<u32>(FogMode::None);
}

bool fragmentFogCouldApply(std::span<const u32> rawRenderStates) {
  return resolveFragmentFogImpl([&](u32 key, u32 fallback) {
           return key < rawRenderStates.size() ? rawRenderStates[key] : fallback;
         }).fogMode != static_cast<u32>(FogMode::None);
}

namespace {
constexpr std::uint8_t encodeAlphaTestMode(bool enabled, u32 func) noexcept {
  if (!enabled) return 0u;
  return (func >= 1u && func <= 7u) ? static_cast<std::uint8_t>(func) : 0u;
}
constexpr std::uint8_t encodeFogConfig(ResolvedFragmentFog fog) noexcept {
  if (fog.fogMode == static_cast<u32>(FogMode::None)) return 0u;
  if (fog.fogSource != 0u) return 4u;
  return (fog.fogMode >= 1u && fog.fogMode <= 3u) ? static_cast<std::uint8_t>(fog.fogMode) : 0u;
}
}  // namespace

std::uint8_t resolveFragmentAlphaTestMode(const core::FlatRenderStateSet& renderStates) {
  const bool enabled = fragmentAlphaTestEnabled(renderStates);
  const u32 func =
      core::flatStateOr(renderStates, RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Always));
  return encodeAlphaTestMode(enabled, func);
}

std::uint8_t resolveFragmentAlphaTestMode(std::span<const u32> rawRenderStates) {
  const auto stateOr = [&](u32 key, u32 fallback) noexcept -> u32 {
    return key < rawRenderStates.size() ? rawRenderStates[key] : fallback;
  };
  return encodeAlphaTestMode(stateOr(RS_ALPHA_TEST_ENABLE, 0u) != 0u,
                             stateOr(RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Always)));
}

std::uint8_t resolveFragmentFogConfig(const core::FlatRenderStateSet& renderStates) {
  return encodeFogConfig(resolveFragmentFog(renderStates));
}

std::uint8_t resolveFragmentFogConfig(std::span<const u32> rawRenderStates) {
  return encodeFogConfig(resolveFragmentFogImpl([&](u32 key, u32 fallback) {
    return key < rawRenderStates.size() ? rawRenderStates[key] : fallback;
  }));
}

static void fillFfpPsConsts(core::FlatDrawStateView state, FfpPsConsts& out) {
  const auto& rs = state.hot->renderStates;
  if (const auto* textureFactor = core::findFlatState(rs, RS_TEXTURE_FACTOR)) {
    out.textureFactor = normalizedD3DColor(textureFactor->value);
  }
  // H228 note: the portable FFP/translated fragment tails no longer read
  // ffpPs.alphaTestEnable/alphaTestFunc/alphaRef — alpha test moved to the
  // per-draw FsVolatile immediate (makeFsVolatile below is the single-source
  // twin of this resolution). The fields and this upload stay for now: the
  // tile-FFP kernel (makeFfpTilePixelSource) still runtime-gates on them, and
  // ripping the layout is a separate change.
  out.alphaTestEnable = !debug::disableAlphaTest() && fragmentAlphaTestEnabled(rs);
  out.alphaTestFunc = core::flatStateOr(rs, RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Always));
  const auto fog = resolveFragmentFog(rs);
  out.fogMode = fog.fogMode;
  out.fogSource = fog.fogSource;
  out.fogColor = normalizedD3DColor(core::flatStateOr(rs, RS_FOG_COLOR, 0u));
  out.alphaRef = static_cast<f32>(core::flatStateOr(rs, RS_ALPHA_REF, 0u)) / 255.0f;
  out.fogStart = std::bit_cast<f32>(core::flatStateOr(rs, RS_FOG_START, std::bit_cast<u32>(1.0f)));
  out.fogEnd = std::bit_cast<f32>(core::flatStateOr(rs, RS_FOG_END, std::bit_cast<u32>(1.0f)));
  out.fogDensity =
      std::bit_cast<f32>(core::flatStateOr(rs, RS_FOG_DENSITY, std::bit_cast<u32>(1.0f)));
  for (u32 stage = 0; stage < core::kMaxTextureStages; ++stage) {
    const auto& tss = state.hot->textureStageStates[stage];
    out.stageConstants[stage] = normalizedD3DColor(core::flatStateOr(tss, core::TSS_CONSTANT, 0u));
    out.bumpEnvMat[stage] = {
        std::bit_cast<f32>(core::flatStateOr(tss, core::TSS_BUMPENVMAT00, 0u)),
        std::bit_cast<f32>(core::flatStateOr(tss, core::TSS_BUMPENVMAT01, 0u)),
        std::bit_cast<f32>(core::flatStateOr(tss, core::TSS_BUMPENVMAT10, 0u)),
        std::bit_cast<f32>(core::flatStateOr(tss, core::TSS_BUMPENVMAT11, 0u)),
    };
    out.bumpEnvLum[stage] = {
        std::bit_cast<f32>(core::flatStateOr(tss, core::TSS_BUMPENVLSCALE, 0u)),
        std::bit_cast<f32>(core::flatStateOr(tss, core::TSS_BUMPENVLOFFSET, 0u)),
    };
  }
}

FfpPsConsts buildFfpPsConsts(core::FlatDrawStateView state) {
  FfpPsConsts out;
  fillFfpPsConsts(state, out);
  return out;
}

void buildFfpPsConstsUploadBytes(core::FlatDrawStateView state, std::span<std::byte> dst) {
  DXMT_ASSERT(dst.size() >= sizeof(FfpPsConsts));
  auto* out = reinterpret_cast<FfpPsConsts*>(dst.data());
  std::construct_at(out);
  fillFfpPsConsts(state, *out);
}

SamplerLodBias buildSamplerLodBias(core::FlatDrawStateView state) {
  // D3DSAMP_MIPMAPLODBIAS (=8) is stored as a DWORD but is an IEEE-754 float
  // (same DWORD-reinterpret pattern as fog start/end/density and point size).
  // Read it per sampler stage and bit-cast to the float the shader threads
  // into bias(). Default 0.0 keeps the common no-bias case a no-op.
  SamplerLodBias out;
  for (u32 stage = 0; stage < core::kMaxTextureStages; ++stage) {
    const u32 rawBias = core::flatStateOr(state.hot->samplerStates[stage],
                                          core::SAMP_MIPMAP_LOD_BIAS, std::bit_cast<u32>(0.0f));
    // GET4/GET1 are vendor control tokens in this slot, not IEEE-754 values.
    out.bias[stage] = (rawBias == core::kFourCcGet4 || rawBias == core::kFourCcGet1)
                          ? 0.0f
                          : std::bit_cast<f32>(rawBias);
  }
  const auto probePs = debug::probeForceSamplerMipNonePixelShaderHash();
  const auto probeStage = debug::probeForceSamplerMipNoneStage();
  const auto probeBias = debug::probeForceSamplerLodBias();
  if (probePs.has_value() && probeStage.has_value() && probeBias.has_value() &&
      *probeStage < core::kMaxTextureStages && state.hasShaderContext() &&
      state.shaderContext().pixelShader.hash == *probePs) {
    out.bias[*probeStage] = static_cast<f32>(*probeBias);
  }
  return out;
}

bool anySamplerLodBiasNonzero(core::FlatDrawStateView state) {
  const auto probePs = debug::probeForceSamplerMipNonePixelShaderHash();
  const auto probeStage = debug::probeForceSamplerMipNoneStage();
  const auto probeBias = debug::probeForceSamplerLodBias();
  if (probePs.has_value() && probeStage.has_value() && probeBias.has_value() &&
      *probeStage < core::kMaxTextureStages && *probeBias != 0 && state.hasShaderContext() &&
      state.shaderContext().pixelShader.hash == *probePs) {
    return true;
  }
  // PSO-variant gate predicate (gap_d3d9 B.3): single source of truth shared by
  // the PSO key (emit) and the slot-4 encoder bind. True iff some sampler
  // stage's SAMP_MIPMAP_LOD_BIAS DWORD bit-casts to a non-zero float. Reads the
  // exact same flat state slots buildSamplerLodBias uses so the key bit and the
  // bind decision can never disagree. The common no-bias draw returns false,
  // dropping the slot-4 SamplerLodBias param + bind + per-sample bias() to the
  // pre-feature plain-sample form.
  for (u32 stage = 0; stage < core::kMaxTextureStages; ++stage) {
    const u32 rawBias = core::flatStateOr(state.hot->samplerStates[stage],
                                          core::SAMP_MIPMAP_LOD_BIAS, std::bit_cast<u32>(0.0f));
    if (rawBias == core::kFourCcGet4 || rawBias == core::kFourCcGet1) {
      continue;
    }
    const f32 bias = std::bit_cast<f32>(rawBias);
    if (bias != 0.0f) {
      return true;
    }
  }
  return false;
}

DrawVolatile buildDrawVolatile(i32 vertexBaseIndex, u32 vertexStreamOffset, u32 vertexStreamStride,
                               u32 vsBoolMask) {
  return buildDrawVolatile(vertexBaseIndex, vertexStreamOffset, vertexStreamStride, {}, vsBoolMask);
}

DrawVolatile buildDrawVolatile(i32 vertexBaseIndex, u32 vertexStreamOffset, u32 vertexStreamStride,
                               const std::array<u32, core::kMaxStreams>& streamFrequencies,
                               u32 vsBoolMask) {
  DrawVolatile out;
  out.vertexBaseIndex = vertexBaseIndex;
  out.vertexStreamOffset = vertexStreamOffset;
  out.vertexStreamStride = vertexStreamStride;
  out.vsBoolMask = vsBoolMask;
  for (u32 stream = 1; stream < core::kMaxStreams; ++stream) {
    const u32 frequency = streamFrequencies[stream];
    if ((frequency & core::kStreamSourceInstanceData) != 0) {
      out.streamInstanceDivisors[stream] =
          std::max(frequency & core::kStreamSourceFrequencyMask, 1u);
    }
  }
  return out;
}

FsVolatile makeFsVolatile(u32 alphaTestEnable, u32 alphaTestFunc, u32 alphaTestRefRaw,
                          u32 sampleMask, u32 psBoolMask) {
  // H228 — mirrors fillFfpPsConsts exactly: DXMT_DISABLE_ALPHA_TEST forces
  // the runtime state off (the debug strip also removes the generated tail),
  // alphaRef is the raw D3DRS_ALPHAREF byte scaled by 1/255, and the func
  // rides through unchanged (the generated switch treats NEVER and unknown
  // funcs as pass, byte-identical to the historical ffpPs.alphaTestFunc
  // switch). alphaTest folds enable+func: 0 = off, else the D3DCMPFUNC.
  FsVolatile out;
  out.sampleMask = sampleMask;
  out.psBoolMask = psBoolMask;
  if (!debug::disableAlphaTest() && alphaTestEnable != 0u) {
    out.alphaTest = alphaTestFunc;
    out.alphaRef = static_cast<f32>(alphaTestRefRaw) / 255.0f;
  }
  return out;
}

FsVolatile buildFsVolatile(core::FlatDrawStateView state) {
  const auto& rs = state.hot->renderStates;
  const u32 sampleMask = state.hot->colorAttachments[0].sampleCount > 1u
                             ? core::flatStateOr(rs, core::RS_MULTISAMPLE_MASK, 0xffffffffu)
                             : 0xffffffffu;
  const u32 psBoolMask =
      state.hasUniformPayload() ? packBoolConstantMask(state.uniformPayload().psConst.bools) : 0u;
  return makeFsVolatile(fragmentAlphaTestEnabled(rs) ? 1u : 0u,
                        core::flatStateOr(rs, RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Always)),
                        core::flatStateOr(rs, RS_ALPHA_REF, 0u), sampleMask, psBoolMask);
}

pipeline::DepthStencilKey makeDepthStencilKey(core::FlatDrawStateView state) {
  const auto& rs = state.hot->renderStates;
  pipeline::DepthStencilKey key;
  if (debug::forceVisibleDraw()) {
    return key;
  }
  key.depthEnable = core::flatStateOr(rs, RS_Z_ENABLE, 0u) != 0;
  const bool globalDisableDepthWrite =
      debug::probeDisableDepthWrite() && !probeDisableDepthWriteIsScoped();
  const bool globalDepthFuncAlways =
      debug::probeDepthFuncAlways() && !probeDepthFuncAlwaysIsScoped();
  key.depthWrite = key.depthEnable && !globalDisableDepthWrite &&
                   core::flatStateOr(rs, RS_Z_WRITE_ENABLE, 0u) != 0;
  key.depthFunc = key.depthEnable && !globalDepthFuncAlways
                      ? core::flatStateOr(rs, RS_Z_FUNC, static_cast<u32>(CompareFunc::Always))
                      : static_cast<u32>(CompareFunc::Always);
  key.front.enabled = core::flatStateOr(rs, RS_STENCIL_ENABLE, 0u) != 0;
  key.front.compareFunction =
      core::flatStateOr(rs, RS_STENCIL_FUNC, static_cast<u32>(CompareFunc::Always));
  key.front.failureOperation =
      core::flatStateOr(rs, RS_STENCIL_FAIL, static_cast<u32>(StencilOp::Keep));
  key.front.depthFailureOperation =
      core::flatStateOr(rs, RS_STENCIL_ZFAIL, static_cast<u32>(StencilOp::Keep));
  key.front.passOperation =
      core::flatStateOr(rs, RS_STENCIL_PASS, static_cast<u32>(StencilOp::Keep));
  key.front.readMask = core::flatStateOr(rs, RS_STENCIL_MASK, 0xffu);
  key.front.writeMask = core::flatStateOr(rs, RS_STENCIL_WRITEMASK, 0xffu);
  // D3DRS_TWOSIDEDSTENCILMODE (185): when FALSE (default) back faces use the
  // same ops/func as front; when TRUE back faces use the CCW family
  // (D3DRS_CCW_STENCILFAIL/ZFAIL/PASS/FUNC, slots 186-189). Metal exposes
  // these via MTLDepthStencilDescriptor.backFaceStencil. The stencil
  // reference (computeStencilRef) and read/write masks are single in D3D9 —
  // there is no D3DRS_CCW_STENCILREF / CCW mask — so they stay shared.
  const bool twoSided = core::flatStateOr(rs, RS_TWO_SIDED_STENCIL_MODE, 0u) != 0;
  if (twoSided) {
    key.back.compareFunction =
        core::flatStateOr(rs, RS_STENCIL_CCW_FUNC, key.front.compareFunction);
    key.back.failureOperation =
        core::flatStateOr(rs, RS_STENCIL_CCW_FAIL, key.front.failureOperation);
    key.back.depthFailureOperation =
        core::flatStateOr(rs, RS_STENCIL_CCW_ZFAIL, key.front.depthFailureOperation);
    key.back.passOperation = core::flatStateOr(rs, RS_STENCIL_CCW_PASS, key.front.passOperation);
  } else {
    key.back.compareFunction = key.front.compareFunction;
    key.back.failureOperation = key.front.failureOperation;
    key.back.depthFailureOperation = key.front.depthFailureOperation;
    key.back.passOperation = key.front.passOperation;
  }
  // Masks are shared across both faces in D3D9 regardless of mode.
  key.back.readMask = key.front.readMask;
  key.back.writeMask = key.front.writeMask;
  key.back.enabled = key.front.enabled;
  return key;
}

// D3DRS_STENCILREF (=57) is a DWORD but Metal stencil compares are 8-bit, so
// truncate to the low byte. D3D9 has no D3DRS_CCW_STENCILREF — Wine's
// `wined3d_device_apply_stencil_ref` applies the same `state->stencil_ref`
// to both faces regardless of D3DRS_TWOSIDEDSTENCILMODE; WMT exposes only a
// single-ref setter (`setStencilReferenceValue`) which Metal applies to
// front and back together. Front-and-back symmetry is therefore correct and
// matches the Wine oracle exactly.
std::uint8_t computeStencilRef(core::FlatDrawStateView state) {
  const auto& rs = state.hot->renderStates;
  return static_cast<std::uint8_t>(core::flatStateOr(rs, RS_STENCIL_REF, 0u) & 0xffu);
}

}  // namespace dxmt9::state
