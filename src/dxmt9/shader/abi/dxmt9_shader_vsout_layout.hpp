#pragma once

// Shared VS->FS varying layout descriptor and helpers used across ABI, IR,
// runtime lowering, AIR, and MSL emitters. Pure C++20/23; zero MSL source
// generation or Metal/Objective-C++ dependencies.

#include "dxmt9/core_constants.hpp"
#include "shader/generated/dxmt9_sm3_varying_tables.generated.hpp"

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <string>

namespace dxmt9::shaders {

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

}  // namespace dxmt9::shaders
