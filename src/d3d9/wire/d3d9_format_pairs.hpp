#pragma once

#include "generated/d3d9_format_layout_tables.generated.hpp"

#include <cstdint>

namespace dxmt9::core {

namespace detail {
inline constexpr std::uint32_t kD3DFMT_X8R8G8B8 = 22u;
inline constexpr std::uint32_t kD3DFMT_R5G6B5 = 23u;
}  // namespace detail

// Pure capability-pair helpers shared by the PE-side IDirect3D9 factory and
// host unit tests (F-CAPS-1.1, F-CAPS-1.3). Delegates directly to the
// Lean-reflected tables in d3d9_format_layout_tables.generated.hpp.
inline bool dxmt9FormatPair_isDepthStencilCompatible(std::uint32_t adapterFmt, std::uint32_t rtFmt,
                                                     std::uint32_t dsFmt) noexcept {
  (void)adapterFmt;
  return dxmt9::d3d9::generated::isDepthStencilFormatCompatible(rtFmt, dsFmt);
}

inline bool dxmt9FormatPair_canConvert(std::uint32_t srcFmt, std::uint32_t dstFmt) noexcept {
  return dxmt9::d3d9::generated::canConvertFormatPair(srcFmt, dstFmt);
}

}  // namespace dxmt9::core
