#pragma once

// Env-gated debug knobs shared by encoder translation units. Previously
// file-local to backend_metal.mm's anonymous namespace; exposed here so
// the encoder translation units can reach them without duplication.

#include "dxmt9/core.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace dxmt9::debug {

using u64 = std::uint64_t;

struct DrawSeqRange {
  bool hasMin = false;
  bool hasMax = false;
  u64 min = 0;
  u64 max = 0;
};

struct DrawOrdinalRange {
  bool hasMin = false;
  bool hasMax = false;
  u64 min = 0;
  u64 max = 0;
};

struct DrawOrdinalList {
  static constexpr std::size_t MaxOrdinals = 64;

  bool enabled = false;
  std::array<u64, MaxOrdinals> ordinals = {};
  std::size_t count = 0;
};

struct RenderEncoderSelector {
  bool enabled = false;
  u64 seqId = 0;
  u64 encoderIndex = 0;
};

struct RenderEncoderSelectorList {
  static constexpr std::size_t MaxSelectors = 32;

  bool enabled = false;
  std::array<RenderEncoderSelector, MaxSelectors> selectors = {};
  std::size_t count = 0;
};

enum class IndexedTriangleClassFilter : std::uint8_t {
  Any,
  OpaqueDepthWrite,
  NonOpaque,
  DepthRead,
  AlphaBlend,
  NoAlphaBlend,
  ScreenBlend,
  StandardAlphaBlend,
  AdditiveAlphaBlend,
  Scissor,
  NoScissor,
  Textured,
  Large4096,
};

struct IndexedTriangleClassFilterList {
  static constexpr std::size_t MaxFilters = 8;

  std::array<IndexedTriangleClassFilter, MaxFilters> filters = {};
  std::size_t count = 0;
};

struct ScissorRectOverride {
  bool enabled = false;
  core::Rect rect{};
};

enum class CullModeOverride : std::uint8_t {
  Disabled,
  None,
  Front,
  Back,
};

IndexedTriangleClassFilter makeIndexedTriangleClassFilter(
    std::string_view spec) noexcept;
IndexedTriangleClassFilterList makeIndexedTriangleClassFilterList(
    std::string_view spec) noexcept;
ScissorRectOverride makeScissorRectOverride(std::string_view spec) noexcept;
CullModeOverride makeCullModeOverride(std::string_view spec) noexcept;

DrawSeqRange makeDrawSeqRange(std::optional<u64> min, std::optional<u64> max) noexcept;
bool drawSeqRangeEnabled(DrawSeqRange range) noexcept;
bool shouldSkipDrawSeq(u64 seqId, DrawSeqRange range) noexcept;

DrawOrdinalRange makeDrawOrdinalRange(std::optional<u64> min, std::optional<u64> max) noexcept;
bool drawOrdinalRangeEnabled(DrawOrdinalRange range) noexcept;
bool shouldSkipDrawOrdinal(u64 ordinal, DrawOrdinalRange range) noexcept;
DrawOrdinalList makeDrawOrdinalList(std::string_view spec) noexcept;
bool drawOrdinalListContains(const DrawOrdinalList& list, u64 ordinal) noexcept;

RenderEncoderSelector makeRenderEncoderSelector(std::string_view spec) noexcept;
RenderEncoderSelectorList makeRenderEncoderSelectorList(std::string_view spec) noexcept;
bool renderEncoderSelectorMatches(RenderEncoderSelector selector,
                                  u64 seqId,
                                  u64 encoderIndex) noexcept;
bool renderEncoderSelectorListMatches(const RenderEncoderSelectorList& selectors,
                                      u64 seqId,
                                      u64 encoderIndex) noexcept;

// Row selectors are optional filters: no selector means every encoder is
// eligible, including diagnostic paths that do not collect encoder identity.
inline bool renderEncoderSelectionMatches(
    RenderEncoderSelector selector,
    const RenderEncoderSelectorList& selectors,
    bool hasEncoderIdentity,
    u64 seqId,
    u64 encoderIndex) noexcept {
  if (!selector.enabled && !selectors.enabled) {
    return true;
  }
  if (!hasEncoderIdentity) {
    return false;
  }
  return renderEncoderSelectorMatches(selector, seqId, encoderIndex) ||
         renderEncoderSelectorListMatches(selectors, seqId, encoderIndex);
}

// Force blend-disable + writeMask=0xf to make all draws visible, for
// rendering-bisect work. Env: DXMT_DEBUG_FORCE_VISIBLE.
bool forceVisibleDraw();

// Force translated vertex shaders to output a fullscreen triangle. This
// separates vertex fetch/uniform issues from render-pass/pixel issues.
// Env: DXMT_DEBUG_FORCE_FULLSCREEN_VERTEX.
bool forceFullscreenVertexShader();

// Force translated fragment shaders to return magenta. This separates
// pixel shader/texture sampling issues from pipeline/raster/present issues.
// Env: DXMT_DEBUG_FORCE_FRAGMENT_COLOR.
bool forceFragmentShaderColor();

// Flip translated vertex shader clip-space Y for D3D/Metal coordinate bisect.
// Env: DXMT_DEBUG_FLIP_VERTEX_Y.
bool flipTranslatedVertexY();

// Force translated pixel shaders to flip texture sample V for regression
// bisects. Normal D3D texture coordinates are not globally flipped.
// Env: DXMT_DEBUG_FORCE_PIXEL_V_FLIP.
bool forcePixelVFlip();

// Disable alpha-test programmatic emulation. Env: DXMT_DISABLE_ALPHA_TEST.
bool disableAlphaTest();

// Disable fog programmatic emulation. Env: DXMT_DISABLE_FOG.
bool disableFog();

// Force fragment texture samples to white. Env: DXMT_FORCE_TEXTURE_WHITE.
bool forceTextureWhite();

// Optional sampler-stage mask for the white-texture classifier. A zero mask
// preserves the historical all-sampler behavior. Env:
// DXMT9_PROBE_FORCE_TEXTURE_WHITE_SAMPLER_MASK.
std::uint32_t forceTextureWhiteSamplerMask();

// Diagnostic sampler A/B: force a named D3D mip-filter value for one fragment
// sampler stage on draws using the selected original D3D pixel shader.
// Env: DXMT9_PROBE_FORCE_SAMPLER_MIP_NONE_PS / _STAGE / _LOD_BIAS.
std::optional<u64> probeForceSamplerMipNonePixelShaderHash();
std::optional<u64> probeForceSamplerMipNoneStage();
std::optional<std::int32_t> probeForceSamplerLodBias();

// Force only fragment samples sourced from a typed depth texture to white.
// Env: DXMT_FORCE_SAMPLED_DEPTH_WHITE.
bool forceSampledDepthWhite();

// Diagnostic render-state A/B: keep depth testing but force depth writes off.
// Env: DXMT9_PROBE_DISABLE_DEPTH_WRITE.
bool probeDisableDepthWrite();
IndexedTriangleClassFilter probeDisableDepthWriteClassFilter();
IndexedTriangleClassFilterList probeDisableDepthWriteClassFilters();
RenderEncoderSelector probeDisableDepthWriteRow();
RenderEncoderSelectorList probeDisableDepthWriteRows();

// Diagnostic render-state A/B: keep depth enable/write state but force the
// depth compare function to Always. Env: DXMT9_PROBE_DEPTH_FUNC_ALWAYS.
bool probeDepthFuncAlways();
IndexedTriangleClassFilter probeDepthFuncAlwaysClassFilter();
IndexedTriangleClassFilterList probeDepthFuncAlwaysClassFilters();
RenderEncoderSelector probeDepthFuncAlwaysRow();
RenderEncoderSelectorList probeDepthFuncAlwaysRows();

// Diagnostic sub-mode for fragmentless depth-only: keep the ordinary
// pair-local VSOut layout instead of forcing position-only.
// Env: DXMT9_PROBE_FRAGMENTLESS_DEPTH_ONLY_KEEP_VSOUT.
bool probeFragmentlessDepthOnlyKeepVSOut();

// Returns true if `handle` matches DXMT_TRACE_TEXTURE_HANDLE.
bool shouldTraceTexture(core::Handle handle);

}  // namespace dxmt9::debug
