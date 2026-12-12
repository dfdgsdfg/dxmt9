#include "dxmt9_draw_state.hpp"
#include "../perf/dxmt9_debug_trace.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace dxmt9::state {

using core::CompareFunc;
using core::FogMode;
using core::StencilOp;

using core::RS_ALPHA_FUNC;
using core::RS_ALPHA_TEST_ENABLE;
using core::RS_FOG_ENABLE;
using core::RS_FOG_FROM_VERTEX;
using core::RS_FOG_TABLE_MODE;
using core::RS_STENCIL_CCW_FAIL;
using core::RS_STENCIL_CCW_FUNC;
using core::RS_STENCIL_CCW_PASS;
using core::RS_STENCIL_CCW_ZFAIL;
using core::RS_STENCIL_ENABLE;
using core::RS_STENCIL_FAIL;
using core::RS_STENCIL_FUNC;
using core::RS_STENCIL_MASK;
using core::RS_STENCIL_PASS;
using core::RS_STENCIL_WRITEMASK;
using core::RS_STENCIL_ZFAIL;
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

// Shared fog-mode resolution over either render-state storage shape.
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

}  // namespace dxmt9::state
