#pragma once

#include "generated/d3d9_format_layout_tables.generated.hpp"
#include "generated/d3d9_resource_copy_tables.generated.hpp"

#include <algorithm>
#include <cstdint>

namespace dxmt9::d3d9 {

// Format- and mip-chain-aware 2D texture VRAM estimate used for non-Ex
// D3DPOOL_DEFAULT GetAvailableTextureMem / F-CORE-3.3 budget accounting.
// Uses the Lean-extracted format layout and mip-chain helpers so compressed
// textures (DXT1/DXT3/DXT5/ATI1/ATI2) and decaying mip chains are charged
// accurately instead of w * h * levels * 4.
[[nodiscard]] inline constexpr std::uint64_t estimateTexture2DVidmemBytes(
    std::uint32_t width, std::uint32_t height, std::uint32_t levels,
    std::uint32_t d3dFmt) noexcept {
  if (width == 0u || height == 0u) {
    return 0u;
  }
  const std::uint32_t maxDim = std::max(width, height);
  const std::uint32_t fullLevels = generated::fullMipLevelCount(maxDim);
  const std::uint32_t effectiveLevels = (levels == 0u) ? fullLevels : std::min(levels, fullLevels);
  const auto layoutOpt = generated::lookupD3d9FormatLayout(d3dFmt);
  std::uint64_t total = 0u;
  for (std::uint32_t level = 0u; level < effectiveLevels; ++level) {
    const std::uint32_t mipW = generated::mipDimension(width, level);
    const std::uint32_t mipH = generated::mipDimension(height, level);
    const std::uint64_t levelBytes =
        layoutOpt.has_value()
            ? (generated::formatRowPitch64(*layoutOpt, mipW) *
               generated::formatRowCount64(*layoutOpt, mipH))
            : (static_cast<std::uint64_t>(mipW) * static_cast<std::uint64_t>(mipH) * 4ull);
    total += levelBytes;
  }
  return total != 0u ? total : 1ull;
}

[[nodiscard]] inline constexpr std::uint64_t chargedDefaultPoolTexture2DVidmemBytes(
    bool extended, bool isDefaultPool, std::uint32_t width, std::uint32_t height,
    std::uint32_t levels, std::uint32_t d3dFmt) noexcept {
  if (extended || !isDefaultPool) {
    return 0u;
  }
  return estimateTexture2DVidmemBytes(width, height, levels, d3dFmt);
}

}  // namespace dxmt9::d3d9
