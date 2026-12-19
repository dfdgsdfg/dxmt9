#pragma once

// Pure C++20/23 single source of truth for D3D9 SM3.0 VS->PS varying semantic
// classification, liveness recording, untrimmed layout merging, and Metal
// `user(locnN)` slot resolution (R-VERIF-19.5).
//
// Formalized and proved in `specs/verification/lean/Dxmt9Semantics/ShaderSemantics.lean`
// over the complete finite D3D9 SM3.0 semantic domain `D3DDECLUSAGE (0..13) x
// usageIndex (0..15)` (224 semantics):
//   - Injectivity (no two distinct interpolators ever alias the same Metal locn)
//   - Round-trip soundness (every live SM3.0 interpolator resolves to a live locn,
//     never falling back to ConstZero / ConstTexDefault)
//   - Metal hardware budget (every user(locn) < 30, disjoint from system outputs
//     PointSize=11 and ClipDistance=31)
//   - Untrimmed preservation (DXMT9_TRIM_UNUSED_VARYINGS=0 preserves all live
//     high TEXCOORD8..15 and extra SM3.0 varyings).

#include "dxmt9_shader_sources.hpp"

#include <cstdint>

namespace dxmt9::shaders {

inline constexpr std::uint32_t kMaxD3dDeclUsage = 13u;   // D3DDECLUSAGE_POSITION(0)..SAMPLE(13)
inline constexpr std::uint32_t kMaxD3dUsageIndex = 15u;  // 4-bit usageIndex 0..15

inline constexpr std::uint32_t kColor0LocationIndex = 0u;
inline constexpr std::uint32_t kColor1LocationIndex = 1u;
inline constexpr std::uint32_t kFog0LocationIndex = 10u;
inline constexpr std::uint32_t kPointSize0LocationIndex = 11u;
inline constexpr std::uint32_t kClipDistanceLocationIndex = 31u;

enum class Sm3VaryingKind : std::uint8_t {
  Position0 = 0,   // (POSITION | POSITIONT, 0) -> clip-space [[position]] / vPos
  PointSize0 = 1,  // (PSIZE, 0) -> vertex-only [[point_size]]
  Color0 = 2,      // (COLOR, 0) -> locn 0 (VSOut.color)
  Color1 = 3,      // (COLOR, 1) -> locn 1 (VSOut.secondaryColor)
  Texcoord = 4,    // (TEXCOORD, 0..15) -> locn 2..9, 12..19 (VSOut.texcoordN)
  Fog0 = 5,        // (FOG, 0) -> locn 10 (VSOut.fogFactor)
  Extra = 6,       // All other SM3.0 (usage, usageIndex): COLOR2..15, NORMAL*, TANGENT*,
                   // BINORMAL*, BLENDWEIGHT*, BLENDINDICES*, POSITION1+, POSITIONT1+,
                   // FOG1+, PSIZE1+, TESSFACTOR*, DEPTH*, SAMPLE* -> locn 20..29
};

constexpr Sm3VaryingKind classifySm3Varying(std::uint8_t usage, std::uint8_t usageIndex) noexcept {
  switch (usage) {
    case 0u:  // D3DDECLUSAGE_POSITION
    case 9u:  // D3DDECLUSAGE_POSITIONT
      return usageIndex == 0u ? Sm3VaryingKind::Position0 : Sm3VaryingKind::Extra;
    case 4u:  // D3DDECLUSAGE_PSIZE
      return usageIndex == 0u ? Sm3VaryingKind::PointSize0 : Sm3VaryingKind::Extra;
    case 5u:  // D3DDECLUSAGE_TEXCOORD
      return usageIndex < kMaxVsOutTexcoords ? Sm3VaryingKind::Texcoord : Sm3VaryingKind::Extra;
    case 10u:  // D3DDECLUSAGE_COLOR
      if (usageIndex == 0u) return Sm3VaryingKind::Color0;
      if (usageIndex == 1u) return Sm3VaryingKind::Color1;
      return Sm3VaryingKind::Extra;
    case 11u:  // D3DDECLUSAGE_FOG
      return usageIndex == 0u ? Sm3VaryingKind::Fog0 : Sm3VaryingKind::Extra;
    default:
      return Sm3VaryingKind::Extra;
  }
}

constexpr bool isSm3Interpolator(std::uint8_t usage, std::uint8_t usageIndex) noexcept {
  const auto k = classifySm3Varying(usage, usageIndex);
  return k != Sm3VaryingKind::Position0 && k != Sm3VaryingKind::PointSize0;
}

enum class ResolvedVaryingKind : std::uint8_t {
  SystemPosition = 0,
  SystemPointSize = 1,
  LocnFloat4 = 2,
  LocnScalarF32 = 3,
  FallbackOne = 4,         // COLOR0 or FOG0 missing -> (1, 1, 1, 1)
  FallbackZero = 5,        // COLOR1+ missing -> (0, 0, 0, 0)
  FallbackTexDefault = 6,  // TEXCOORD or non-color Extra missing -> (0, 0, 0, 1)
};

struct ResolvedVaryingSlot {
  ResolvedVaryingKind kind = ResolvedVaryingKind::FallbackZero;
  std::uint32_t locn = 0u;
  int extraSlot = -1;  // 0..9 when backed by extraVaryings[slot], else -1

  constexpr bool operator==(const ResolvedVaryingSlot&) const noexcept = default;
};

// Records a live SM3.0 PS varying into `layout` with demanded component width (1..4).
constexpr void recordLiveSm3Varying(VSOutLayout& layout, std::uint8_t usage,
                                    std::uint8_t usageIndex,
                                    std::uint8_t demandedWidth = 4u) noexcept {
  if (demandedWidth == 0u) return;
  switch (classifySm3Varying(usage, usageIndex)) {
    case Sm3VaryingKind::Position0:
    case Sm3VaryingKind::PointSize0:
      break;
    case Sm3VaryingKind::Color0:
      layout.color = true;
      break;
    case Sm3VaryingKind::Color1:
      layout.secondaryColor = true;
      break;
    case Sm3VaryingKind::Texcoord: {
      const std::uint8_t w = demandedWidth > 4u ? 4u : demandedWidth;
      if ((layout.texcoordMask & (1u << usageIndex)) == 0u) {
        layout.texcoordMask |= (1u << usageIndex);
        layout.texcoordWidth[usageIndex] = w;
      } else if (w > layout.texcoordWidth[usageIndex]) {
        layout.texcoordWidth[usageIndex] = w;
      }
      break;
    }
    case Sm3VaryingKind::Fog0:
      layout.fogFactor = true;
      break;
    case Sm3VaryingKind::Extra:
      (void)insertExtraVarying(layout, usage, usageIndex);
      break;
  }
}

// Preserves high SM3.0 TEXCOORD8..15 and all extra varyings on top of fullVSOutLayout()
// when DXMT9_TRIM_UNUSED_VARYINGS=0.
constexpr VSOutLayout mergeUntrimmedVsOutLayout(const VSOutLayout& live) noexcept {
  VSOutLayout layout = fullVSOutLayout();
  layout.texcoordMask |= live.texcoordMask & 0xff00u;
  layout.extraVaryingCount = live.extraVaryingCount;
  layout.extraVaryings = live.extraVaryings;
  return layout;
}

// Resolves a SM3.0 (usage, usageIndex) varying against a pair-shared VSOutLayout.
// Used identically by VS output binding, PS MSL input emission, and PS AIR input emission.
constexpr ResolvedVaryingSlot resolveSm3VaryingSlot(const VSOutLayout& layout, std::uint8_t usage,
                                                    std::uint8_t usageIndex) noexcept {
  switch (classifySm3Varying(usage, usageIndex)) {
    case Sm3VaryingKind::Position0:
      return {ResolvedVaryingKind::SystemPosition, 0u, -1};
    case Sm3VaryingKind::PointSize0:
      return {ResolvedVaryingKind::SystemPointSize, kPointSize0LocationIndex, -1};
    case Sm3VaryingKind::Color0:
      return layout.color
                 ? ResolvedVaryingSlot{ResolvedVaryingKind::LocnFloat4, kColor0LocationIndex, -1}
                 : ResolvedVaryingSlot{ResolvedVaryingKind::FallbackOne, 0u, -1};
    case Sm3VaryingKind::Color1:
      return layout.secondaryColor
                 ? ResolvedVaryingSlot{ResolvedVaryingKind::LocnFloat4, kColor1LocationIndex, -1}
                 : ResolvedVaryingSlot{ResolvedVaryingKind::FallbackZero, 0u, -1};
    case Sm3VaryingKind::Texcoord:
      return (usageIndex < kMaxVsOutTexcoords && (layout.texcoordMask & (1u << usageIndex)) != 0u)
                 ? ResolvedVaryingSlot{ResolvedVaryingKind::LocnFloat4,
                                       texcoordLocationIndex(usageIndex), -1}
                 : ResolvedVaryingSlot{ResolvedVaryingKind::FallbackTexDefault, 0u, -1};
    case Sm3VaryingKind::Fog0:
      return layout.fogFactor
                 ? ResolvedVaryingSlot{ResolvedVaryingKind::LocnScalarF32, kFog0LocationIndex, -1}
                 : ResolvedVaryingSlot{ResolvedVaryingKind::FallbackOne, 0u, -1};
    case Sm3VaryingKind::Extra: {
      const int slot = findExtraVaryingSlot(layout, usage, usageIndex);
      if (slot >= 0) {
        return {ResolvedVaryingKind::LocnFloat4,
                extraVaryingLocationIndex(static_cast<std::uint32_t>(slot)), slot};
      }
      return {usage == 10u ? ResolvedVaryingKind::FallbackZero
                           : ResolvedVaryingKind::FallbackTexDefault,
              0u, -1};
    }
  }
  return {ResolvedVaryingKind::FallbackZero, 0u, -1};
}

}  // namespace dxmt9::shaders
