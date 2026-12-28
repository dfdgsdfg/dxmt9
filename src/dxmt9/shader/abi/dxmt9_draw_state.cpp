#include "shader/abi/dxmt9_draw_state.hpp"
#include "config/runtime_config.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "shader/generated/dxmt9_sm3_varying_tables.generated.hpp"
#include "perf/dxmt9_debug_trace.hpp"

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

// Shared fog-mode resolution over either render-state storage shape, backed
// directly by Lean SSOT `resolveFfpFogSelection` (eliminating DirectPsoMemo drift).
template <typename StateOr>
ResolvedFragmentFog resolveFragmentFogImpl(StateOr&& stateOr) {
  ResolvedFragmentFog out{};
  const auto sel = shaders::generated::resolveFfpFogSelection(
      stateOr(RS_FOG_ENABLE, 0u) != 0u, stateOr(RS_FOG_TABLE_MODE, static_cast<u32>(FogMode::None)),
      stateOr(RS_FOG_FROM_VERTEX, static_cast<u32>(FogMode::None)));
  if (const auto* tf = std::get_if<shaders::generated::FfpTableFog>(&sel)) {
    out.fogMode = static_cast<u32>(tf->mode);
    out.fogSource = 0u;
  } else if (const auto* vf = std::get_if<shaders::generated::FfpVertexFog>(&sel)) {
    out.fogMode = static_cast<u32>(vf->mode);
    out.fogSource = 1u;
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

ResolvedFragmentFog resolveFragmentFog(const core::FlatRenderStateSet& renderStates) {
  return resolveFragmentFogImpl(
      [&](u32 key, u32 fallback) { return core::flatStateOr(renderStates, key, fallback); });
}

bool fragmentFogCouldApply(const core::FlatRenderStateSet& renderStates) {
  const auto resolved = resolveFragmentFog(renderStates);
  return resolved.fogMode != static_cast<u32>(FogMode::None) || resolved.fogSource != 0u;
}

bool fragmentFogCouldApply(std::span<const u32> rawRenderStates) {
  const auto resolved = resolveFragmentFogImpl([&](u32 key, u32 fallback) {
    return key < rawRenderStates.size() ? rawRenderStates[key] : fallback;
  });
  return resolved.fogMode != static_cast<u32>(FogMode::None) || resolved.fogSource != 0u;
}

namespace {
constexpr std::uint8_t encodeAlphaTestMode(bool enabled, u32 func) noexcept {
  const std::size_t enIdx = enabled ? 1u : 0u;
  return func < shaders::generated::kAlphaTestModeTable[enIdx].size()
             ? shaders::generated::kAlphaTestModeTable[enIdx][func]
             : 0u;
}
constexpr std::uint8_t encodeFogConfig(ResolvedFragmentFog fog) noexcept {
  const std::size_t srcIdx = fog.fogSource == 1u ? 1u : 0u;
  if (srcIdx != 0u) return 4u;
  return fog.fogMode < shaders::generated::kFogConfigTable.size()
             ? shaders::generated::kFogConfigTable[fog.fogMode][0u]
             : 0u;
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
  // PSO-variant gate predicate (gap_d3d9 B.3): single source of truth shared by
  // the PSO key (emit) and the slot-4 encoder bind. True iff some sampler
  // stage's SAMP_MIPMAP_LOD_BIAS DWORD bit-casts to a non-zero float. Reads the
  // exact same flat state slots buildSamplerLodBias uses so the key bit and the
  // bind decision can never disagree. The common no-bias draw returns false,
  // dropping the slot-4 SamplerLodBias param + bind + per-sample bias() to the
  // pre-feature plain-sample form.
  const auto& cfg = util::runtimeConfig();
  for (u32 stage = 0; stage < core::kMaxFragmentSamplers; ++stage) {
    const u32 rawBias = core::flatStateOr(state.hot->samplerStates[stage],
                                          core::SAMP_MIPMAP_LOD_BIAS, std::bit_cast<u32>(0.0f));
    if (rawBias == core::kFourCcGet4 || rawBias == core::kFourCcGet1) {
      continue;
    }
    const f32 raw = std::bit_cast<f32>(rawBias);
    const f32 bias = (cfg.samplerLodBias == 0.0f && !cfg.clampNegativeLodBias)
                         ? raw
                         : ((cfg.clampNegativeLodBias && (raw + cfg.samplerLodBias) < 0.0f)
                                ? 0.0f
                                : (raw + cfg.samplerLodBias));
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
  // H228 — mirrors fillFfpPsConsts exactly: DXMT9_DISABLE_ALPHA_TEST forces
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

}  // namespace dxmt9::state
