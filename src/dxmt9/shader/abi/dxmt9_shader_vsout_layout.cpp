#include "shader/abi/dxmt9_shader_vsout_layout.hpp"

#include "config/config.hpp"

#include <algorithm>

namespace dxmt9::shaders {

bool vsoutTrimEnabled() {
  return util::getenvFlagDefault("DXMT9_TRIM_UNUSED_VARYINGS", true);
}

VSOutLayout minimalVSOutLayout() {
  VSOutLayout layout{};
  layout.texcoordMask = 0x1u;
  layout.color = false;
  layout.secondaryColor = false;
  layout.fogFactor = false;
  layout.pointSize = false;
  return layout;
}

VSOutLayout positionOnlyVSOutLayout() {
  VSOutLayout layout{};
  layout.texcoordMask = 0u;
  layout.color = false;
  layout.secondaryColor = false;
  layout.fogFactor = false;
  layout.pointSize = false;
  return layout;
}

std::uint64_t vsoutLayoutKey(const VSOutLayout& layout) {
  std::uint64_t key = static_cast<std::uint64_t>(layout.texcoordMask & 0xffu);
  if (layout.color) key |= 1ull << 8;
  if (layout.secondaryColor) key |= 1ull << 9;
  if (layout.fogFactor) key |= 1ull << 10;
  if (layout.pointSize) key |= 1ull << 11;
  // Encode per-texcoord trimmed component widths (1..3; 0 means full 4-component
  // default so fullVSOutLayout() keeps its canonical 0xfffu key).
  for (std::size_t i = 0u; i < 8u; ++i) {
    if ((layout.texcoordMask & (1u << i)) == 0u) continue;
    const std::uint8_t w = vsoutTexcoordWidth(layout, i);
    if (w < 4u) {
      key |= static_cast<std::uint64_t>(w & 0x3u) << (12u + 2u * i);
    }
  }
  key |= static_cast<std::uint64_t>((layout.texcoordMask >> 8u) & 0xffu) << 28u;
  for (std::size_t i = 8u; i < kMaxVsOutTexcoords; ++i) {
    if ((layout.texcoordMask & (1u << i)) == 0u) continue;
    const std::uint8_t w = vsoutTexcoordWidth(layout, i);
    if (w < 4u) {
      key |= static_cast<std::uint64_t>(w & 0x3u) << (36u + 2u * (i - 8u));
    }
  }
  if (layout.extraVaryingCount > 0u) {
    const std::size_t count =
        std::min<std::size_t>(layout.extraVaryingCount, kMaxVsOutExtraVaryings);
    std::uint64_t h = 14695981039346656037ull;
    auto mix = [&](std::uint64_t v) {
      h ^= v;
      h *= 1099511628211ull;
    };
    mix(key);
    mix(count);
    for (std::size_t i = 0u; i < count; ++i) {
      mix((static_cast<std::uint64_t>(layout.extraVaryings[i].usage) << 8u) |
          static_cast<std::uint64_t>(layout.extraVaryings[i].usageIndex));
    }
    // Bit 63 distinguishes extra-varying layouts from canonical 52-bit keys.
    return h | (1ull << 63u);
  }
  return key;
}

bool vsoutEmitTexcoord(const VSOutLayout& layout, std::size_t index) {
  return index < kMaxVsOutTexcoords && ((layout.texcoordMask & (1u << index)) != 0u);
}

std::uint8_t vsoutTexcoordWidth(const VSOutLayout& layout, std::size_t index) {
  if (index >= layout.texcoordWidth.size()) return 4u;
  const std::uint8_t w = layout.texcoordWidth[index];
  return (w >= 1u && w <= 4u) ? w : 4u;
}

const char* vsoutTexcoordMslType(std::uint8_t width) {
  switch (width) {
    case 1u:
      return "float";
    case 2u:
      return "float2";
    case 3u:
      return "float3";
    default:
      return "float4";
  }
}

const char* vsoutTexcoordSwizzle(std::uint8_t width) {
  switch (width) {
    case 1u:
      return ".x";
    case 2u:
      return ".xy";
    case 3u:
      return ".xyz";
    default:
      return "";
  }
}

std::string vsoutWidenTexcoordExpr(const std::string& fieldExpr, std::uint8_t width) {
  switch (width) {
    case 1u:
      return "float4(" + fieldExpr + ", 0.0f, 0.0f, 1.0f)";
    case 2u:
      return "float4(" + fieldExpr + ", 0.0f, 1.0f)";
    case 3u:
      return "float4(" + fieldExpr + ", 1.0f)";
    default:
      return fieldExpr;
  }
}

bool vsoutEmitColor(const VSOutLayout& layout) {
  return layout.color;
}

bool vsoutEmitSecondaryColor(const VSOutLayout& layout) {
  return layout.secondaryColor;
}

bool vsoutEmitFogFactor(const VSOutLayout& layout) {
  return layout.fogFactor;
}

bool vsoutEmitPointSize(const VSOutLayout& layout) {
  return layout.pointSize;
}

}  // namespace dxmt9::shaders
