#pragma once

// Metal shader-source helpers shared across pipeline builders. Lifted out of
// backend_metal.mm's anonymous namespace so PipelineCache + Presenter + any
// other consumer can call them without pulling in the full backend TU.

#include "generated/dxmt9_sm3_varying_tables.generated.hpp"

#include <array>
#include <compare>
#include <cstdint>
#include <string>

namespace dxmt9::core {
struct ColorRGBA;  // forward — defined in core.hpp
}

#include "dxmt9/core_constants.hpp"

namespace dxmt9::shaders {

using u64 = std::uint64_t;

// FNV-1a hash of a shader source string, used for variant keying.
u64 makeHash(const std::string& source);

// Generic fullscreen-triangle vertex shader (no attributes). Used by
// clear/fill pipelines that render a solid color across the target.
std::string makeGenericVertexSource(u64 variantHash);

// Generic solid-color fragment shader. Color is baked into the source.
std::string makeGenericFragmentSource(const core::ColorRGBA& color, u64 variantHash);

// Uniform-color fullscreen clear/fill fragment shader reading constant float4& fillColor [[buffer(0)]].
std::string makeFillFragmentSource(u64 variantHash);

// Fragment shader used by clipped depth/stencil clears. When writeDepth is true,
// the depth value is read from constant float& clearDepth [[buffer(0)]].
std::string makeDepthStencilClearFragmentSource(bool writeDepth, u64 variantHash);

// Unified in-pass clear fragment shader emitting color outputs for every set
// bit in colorWriteMask (0..3) and optional depth output [[depth(any)]].
// Uniform layout at [[buffer(0)]]: struct InPassClearParams { float4 color; float depth; float3 pad; };
std::string makeInPassClearFragmentSource(std::uint8_t colorWriteMask, bool writeDepth,
                                          u64 variantHash);

// Textured fullscreen-triangle vertex shader — generates UVs for a present
// or stretch blit.
std::string makeTexturedVertexSource(u64 variantHash);

// Textured sampling fragment shader. forceOpaqueAlpha=true clamps alpha to
// 1.0 (used for X8R8G8B8 / X8B8G8R8 present paths).
std::string makeTexturedFragmentSource(u64 variantHash, bool forceOpaqueAlpha = false);

// Swizzled StretchRect fragment shader honoring D3D9 channel remaps
// (0=Zero, 1=One, 2=Red, 3=Green, 4=Blue, 5=Alpha — matching TextureSwizzle).
std::string makeStretchFragmentSource(u64 variantHash, std::array<std::uint8_t, 4> swizzle);

// Limited-range BT.601 YUV->RGB StretchRect decoding fragment shader.
//   YV12: tex0=Y(R8Unorm), tex1=V(R8Unorm), tex2=U(R8Unorm)
//   NV12: tex0=Y(R8Unorm), tex1=UV(RG8Unorm)
//   YUY2: tex0=[Y0,U,Y1,V](RGBA8Unorm, half width)
//   UYVY: tex0=[U,Y0,V,Y1](RGBA8Unorm, half width)
std::string makeYuvStretchFragmentSource(u64 variantHash, core::Format yuvFormat, bool linear);

// Gamma-ramp-apply fragment shader. Same VS as makeTexturedVertexSource —
// shares the fullscreen-triangle UV emitter. The FS samples the source
// texture and quantizes each channel to a 0..255 index into a 256-entry
// ushort LUT bound at buffer(0). forceOpaqueAlpha=true clamps alpha to
// 1.0 to match the existing X8R8G8B8 / X8B8G8R8 present path. The 1.5 KB
// LUT payload rides as setFragmentBytes (well under Metal's 4 KB inline
// limit) so no MTLBuffer allocation is needed per frame.
std::string makeGammaApplyFragmentSource(u64 variantHash, bool forceOpaqueAlpha = false);

// HDR / EDR extended-linear-sRGB present fragment shader (target: RGBA16Float).
//   sourceIsFloat: true for linear scRGB/FP16 backbuffers (passes >1.0 EDR highlights
//                  through unchanged, clamping NaN/negative values safely).
//                  false for SDR UNORM backbuffers (applies optional gamma LUT,
//                  sRGB->linear transfer, and paper-white scaling).
//   buffer(0): constant HdrPresentUniforms { float paperWhiteScale; float pad[3]; }
//   buffer(1): optional GammaUniforms (when applyGamma == true)
std::string makeHdrPresentFragmentSource(u64 variantHash, bool forceOpaqueAlpha, bool sourceIsFloat,
                                         bool applyGamma);

// Shared MSL prelude used by the draw / FFP shader generators: defines
// the per-category uniform structs (VsConsts, PsConsts, FfpVsConsts,
// FfpPsConsts, DrawVolatile), VSOut, and a library of helper inline
// functions (dxmt9_load_*, dxmt9_apply_texture_*, dxmt9_select_*, etc).
// When withClipDistances is true, VSOut gets one clipDistance0
// [[clip_distance]] scalar. Enabled D3D9 clip planes are min-folded into that
// single Apple-supported slot.
inline constexpr std::size_t kMaxVsOutTexcoords = 16u;
inline constexpr std::size_t kMaxVsOutExtraVaryings = 10u;

// Maps D3D9 TEXCOORD index (0..15) to the VS->FS AIR user(locn*) slot.
// locn 0=color, 1=secondaryColor, 2..9=texcoord0..7, 10=fog, 11=pointSize,
// 12..19=texcoord8..15, 20..29=extraVarying0..9 (SM3 COLOR2..15, NORMAL,
// TANGENT, BINORMAL, POSITION1+, etc.).
constexpr std::uint32_t texcoordLocationIndex(std::uint32_t tcIdx) noexcept {
  return tcIdx < generated::kTexcoordLocationTable.size() ? generated::kTexcoordLocationTable[tcIdx]
                                                          : (12u + (tcIdx - 8u));
}

constexpr std::uint32_t extraVaryingLocationIndex(std::uint32_t extraIdx) noexcept {
  return extraIdx < generated::kExtraVaryingLocationTable.size()
             ? generated::kExtraVaryingLocationTable[extraIdx]
             : (20u + extraIdx);
}

struct ExtraVaryingSemantic {
  std::uint8_t usage = 0u;
  std::uint8_t usageIndex = 0u;
  constexpr bool operator==(const ExtraVaryingSemantic&) const noexcept = default;
  constexpr auto operator<=>(const ExtraVaryingSemantic&) const noexcept = default;
};

struct ShaderPreludeOptions {
  bool withClipDistances = false;
  bool withClipDistanceArray = false;
  bool centroidColor = false;
  bool centroidSecondaryColor = false;
  bool flatColor = false;
  bool flatSecondaryColor = false;
  std::uint32_t centroidTexcoordMask = 0;
  std::uint32_t centroidExtraVaryingMask = 0;
  bool centroidFogFactor = false;
  struct VSOutLayout {
    std::uint32_t texcoordMask = 0xffu;
    std::array<std::uint8_t, kMaxVsOutTexcoords> texcoordWidth{4u, 4u, 4u, 4u, 4u, 4u, 4u, 4u,
                                                               4u, 4u, 4u, 4u, 4u, 4u, 4u, 4u};
    bool color = true;
    bool secondaryColor = true;
    bool fogFactor = true;
    bool pointSize = true;
    std::uint8_t extraVaryingCount = 0u;
    std::array<ExtraVaryingSemantic, kMaxVsOutExtraVaryings> extraVaryings{};
  } vsOutLayout{};
};

constexpr int findExtraVaryingSlot(const ShaderPreludeOptions::VSOutLayout& layout,
                                   std::uint8_t usage, std::uint8_t usageIndex) noexcept {
  const std::size_t count = layout.extraVaryingCount < kMaxVsOutExtraVaryings
                                ? layout.extraVaryingCount
                                : kMaxVsOutExtraVaryings;
  for (std::size_t i = 0u; i < count; ++i) {
    if (layout.extraVaryings[i].usage == usage &&
        layout.extraVaryings[i].usageIndex == usageIndex) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

constexpr bool insertExtraVarying(ShaderPreludeOptions::VSOutLayout& layout, std::uint8_t usage,
                                  std::uint8_t usageIndex) noexcept {
  if (findExtraVaryingSlot(layout, usage, usageIndex) >= 0) {
    return true;
  }
  if (layout.extraVaryingCount >= kMaxVsOutExtraVaryings) {
    return false;
  }
  const ExtraVaryingSemantic entry{usage, usageIndex};
  std::size_t pos = layout.extraVaryingCount;
  while (pos > 0u && entry < layout.extraVaryings[pos - 1u]) {
    layout.extraVaryings[pos] = layout.extraVaryings[pos - 1u];
    --pos;
  }
  layout.extraVaryings[pos] = entry;
  ++layout.extraVaryingCount;
  return true;
}

std::string makeShaderPrelude(const ShaderPreludeOptions& options);
std::string makeShaderPrelude(bool withClipDistances);

using VSOutLayout = ShaderPreludeOptions::VSOutLayout;

// DXMT9_TRIM_UNUSED_VARYINGS — opt-in pair-local VSOut trimming. The env
// flag only enables the optimization; the actual layout must come from the
// VS/FS pair's fragment-input liveness. This prevents SFIV-style global
// trimming from deleting GT1 inputs such as texcoord5..7 or fogFactor.
bool vsoutTrimEnabled();
constexpr VSOutLayout fullVSOutLayout() {
  return VSOutLayout{};
}
VSOutLayout minimalVSOutLayout();
VSOutLayout positionOnlyVSOutLayout();
std::uint64_t vsoutLayoutKey(const VSOutLayout& layout);
bool vsoutEmitTexcoord(const VSOutLayout& layout, std::size_t index);
std::uint8_t vsoutTexcoordWidth(const VSOutLayout& layout, std::size_t index);
const char* vsoutTexcoordMslType(std::uint8_t width);
const char* vsoutTexcoordSwizzle(std::uint8_t width);
std::string vsoutWidenTexcoordExpr(const std::string& fieldExpr, std::uint8_t width);
bool vsoutEmitColor(const VSOutLayout& layout);
bool vsoutEmitSecondaryColor(const VSOutLayout& layout);
bool vsoutEmitFogFactor(const VSOutLayout& layout);
bool vsoutEmitPointSize(const VSOutLayout& layout);

// Direct constant-buffer slots shared by Metal 4 argument-table binding and emitted MSL.
// Direct buffer binding slots used by DXMT9 Metal 4 argument tables.

}  // namespace dxmt9::shaders
