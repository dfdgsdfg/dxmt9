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
  if (usage < generated::kSm3MaxUsageCount && usageIndex < generated::kSm3MaxUsageIndexCount) {
    return generated::kSm3VaryingKindTable[usage][usageIndex];
  }
  return Sm3VaryingKind::Extra;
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

// Tier-2 closed sum-type (std::variant) resolution making illegal states
// (e.g. Fallback carrying a Metal locn or extraSlot) unrepresentable.
constexpr Sm3ResolvedVarying resolveSm3VaryingAdt(const VSOutLayout& layout, std::uint8_t usage,
                                                  std::uint8_t usageIndex) noexcept {
  const auto slot = resolveSm3VaryingSlot(layout, usage, usageIndex);
  switch (slot.kind) {
    case ResolvedVaryingKind::SystemPosition:
      return Sm3SystemPosition{};
    case ResolvedVaryingKind::SystemPointSize:
      return Sm3SystemPointSize{};
    case ResolvedVaryingKind::LocnFloat4:
      return Sm3LocnFloat4{slot.locn, slot.extraSlot};
    case ResolvedVaryingKind::LocnScalarF32:
      return Sm3LocnScalarF32{slot.locn};
    case ResolvedVaryingKind::FallbackOne:
      return Sm3FallbackOne{};
    case ResolvedVaryingKind::FallbackZero:
      return Sm3FallbackZero{};
    case ResolvedVaryingKind::FallbackTexDefault:
      return Sm3FallbackTexDefault{};
  }
  return Sm3FallbackZero{};
}

}  // namespace dxmt9::shaders
