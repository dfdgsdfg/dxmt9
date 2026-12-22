#pragma once

// @formal-binding: domain=shader lean=Dxmt9Semantics.ShaderSemantics

// Pure C++20/23 single source of truth for D3D9 SM3.0 VS->PS varying semantic
// classification, liveness recording, untrimmed layout merging, and Metal
// `user(locnN)` slot resolution (R-VERIF-19.5).
//
// Formalized and proved in `formal/lean/Dxmt9Semantics/ShaderSemantics.lean`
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
#include "generated/dxmt9_sm3_varying_tables.generated.hpp"

#include <cstdint>

namespace dxmt9::shaders {

inline constexpr std::uint32_t kMaxD3dDeclUsage = 13u;   // D3DDECLUSAGE_POSITION(0)..SAMPLE(13)
inline constexpr std::uint32_t kMaxD3dUsageIndex = 15u;  // 4-bit usageIndex 0..15

inline constexpr std::uint32_t kColor0LocationIndex = 0u;
inline constexpr std::uint32_t kColor1LocationIndex = 1u;
inline constexpr std::uint32_t kFog0LocationIndex = 10u;
inline constexpr std::uint32_t kPointSize0LocationIndex = 11u;
inline constexpr std::uint32_t kClipDistanceLocationIndex = 31u;

using generated::ResolvedVaryingKind;
using generated::ResolvedVaryingSlot;
using generated::Sm3FallbackOne;
using generated::Sm3FallbackTexDefault;
using generated::Sm3FallbackZero;
using generated::Sm3LocnFloat4;
using generated::Sm3LocnScalarF32;
using generated::Sm3ResolvedVarying;
using generated::Sm3SystemPointSize;
using generated::Sm3SystemPosition;
using generated::Sm3VaryingKind;

constexpr Sm3VaryingKind classifySm3Varying(std::uint8_t usage, std::uint8_t usageIndex) noexcept {
  return generated::classifySm3Varying(usage, usageIndex);
}

constexpr bool isSm3Interpolator(std::uint8_t usage, std::uint8_t usageIndex) noexcept {
  return generated::isSm3Interpolator(usage, usageIndex);
}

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
  return generated::resolveSm3VaryingSlotFlat(layout.color, layout.secondaryColor, layout.fogFactor,
                                              layout.texcoordMask,
                                              findExtraVaryingSlot(layout, usage, usageIndex),
                                              usage, usageIndex);
}

// Tier-2 closed sum-type (std::variant) resolution making illegal states
// (e.g. Fallback carrying a Metal locn or extraSlot) unrepresentable.
constexpr Sm3ResolvedVarying resolveSm3VaryingAdt(const VSOutLayout& layout, std::uint8_t usage,
                                                  std::uint8_t usageIndex) noexcept {
  return generated::resolveSm3VaryingAdtFlat(layout.color, layout.secondaryColor, layout.fogFactor,
                                             layout.texcoordMask,
                                             findExtraVaryingSlot(layout, usage, usageIndex),
                                             usage, usageIndex);
}

}  // namespace dxmt9::shaders
