#pragma once

#include <cstdint>

namespace dxmt9::core {

// Pure capability-pair helpers shared by the PE-side IDirect3D9 factory and
// host unit tests. Raw D3DFORMAT enumerants stay uint32_t so this header stays
// free of <windows.h> / <d3d9.h> / dxmt9/core.hpp.
namespace detail {

inline constexpr std::uint32_t kD3DFMT_A8R8G8B8 = 21u;
inline constexpr std::uint32_t kD3DFMT_X8R8G8B8 = 22u;
inline constexpr std::uint32_t kD3DFMT_R5G6B5 = 23u;
inline constexpr std::uint32_t kD3DFMT_X1R5G5B5 = 24u;
inline constexpr std::uint32_t kD3DFMT_A1R5G5B5 = 25u;
inline constexpr std::uint32_t kD3DFMT_A4R4G4B4 = 26u;
inline constexpr std::uint32_t kD3DFMT_D32 = 71u;
inline constexpr std::uint32_t kD3DFMT_D24S8 = 75u;
inline constexpr std::uint32_t kD3DFMT_D24X8 = 77u;
inline constexpr std::uint32_t kD3DFMT_D16 = 80u;

inline std::uint32_t rtBitDepth(std::uint32_t rtFmt) noexcept {
  switch (rtFmt) {
    case kD3DFMT_A8R8G8B8:
    case kD3DFMT_X8R8G8B8:
      return 32u;
    case kD3DFMT_R5G6B5:
    case kD3DFMT_X1R5G5B5:
    case kD3DFMT_A1R5G5B5:
    case kD3DFMT_A4R4G4B4:
      return 16u;
    default:
      return 0u;
  }
}

inline std::uint32_t dsBitDepth(std::uint32_t dsFmt) noexcept {
  switch (dsFmt) {
    case kD3DFMT_D24S8:
    case kD3DFMT_D24X8:
    case kD3DFMT_D32:
      return 32u;
    case kD3DFMT_D16:
      return 16u;
    default:
      return 0u;
  }
}

}  // namespace detail

inline bool dxmt9FormatPair_isDepthStencilCompatible(std::uint32_t adapterFmt, std::uint32_t rtFmt,
                                                     std::uint32_t dsFmt) noexcept {
  (void)adapterFmt;
  const std::uint32_t dsBits = detail::dsBitDepth(dsFmt);
  // NULL (FOURCC 'NULL', 0x4C4C554E) is a colorless render target used for
  // depth-only passes; it pairs with any valid depth-stencil format.
  if (rtFmt == 0x4C4C554Eu) {
    return dsBits != 0u;
  }
  const std::uint32_t rtBits = detail::rtBitDepth(rtFmt);
  if (rtBits == 0u || dsBits == 0u) {
    return false;
  }
  return rtBits == dsBits;
}

inline bool dxmt9FormatPair_canConvert(std::uint32_t srcFmt, std::uint32_t dstFmt) noexcept {
  if (srcFmt == dstFmt) {
    return true;
  }
  const bool isXorA32 =
      (srcFmt == detail::kD3DFMT_A8R8G8B8 || srcFmt == detail::kD3DFMT_X8R8G8B8) &&
      (dstFmt == detail::kD3DFMT_A8R8G8B8 || dstFmt == detail::kD3DFMT_X8R8G8B8);
  return isXorA32;
}

}  // namespace dxmt9::core
