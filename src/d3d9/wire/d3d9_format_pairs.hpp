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
inline constexpr std::uint32_t kD3DFMT_A2B10G10R10 = 31u;
inline constexpr std::uint32_t kD3DFMT_A8B8G8R8 = 32u;
inline constexpr std::uint32_t kD3DFMT_X8B8G8R8 = 33u;
inline constexpr std::uint32_t kD3DFMT_G16R16 = 34u;
inline constexpr std::uint32_t kD3DFMT_A2R10G10B10 = 35u;
inline constexpr std::uint32_t kD3DFMT_A16B16G16R16 = 36u;
inline constexpr std::uint32_t kD3DFMT_D32 = 71u;
inline constexpr std::uint32_t kD3DFMT_D24S8 = 75u;
inline constexpr std::uint32_t kD3DFMT_D24X8 = 77u;
inline constexpr std::uint32_t kD3DFMT_D16 = 80u;
inline constexpr std::uint32_t kD3DFMT_D24FS8 = 83u;
inline constexpr std::uint32_t kD3DFMT_R16F = 111u;
inline constexpr std::uint32_t kD3DFMT_G16R16F = 112u;
inline constexpr std::uint32_t kD3DFMT_A16B16G16R16F = 113u;
inline constexpr std::uint32_t kD3DFMT_R32F = 114u;
inline constexpr std::uint32_t kD3DFMT_G32R32F = 115u;
inline constexpr std::uint32_t kD3DFMT_A32B32G32R32F = 116u;
inline constexpr std::uint32_t kD3DFMT_INTZ = 0x5A544E49u;  // FOURCC 'INTZ'
inline constexpr std::uint32_t kD3DFMT_DF16 = 0x36314644u;  // FOURCC 'DF16'
inline constexpr std::uint32_t kD3DFMT_DF24 = 0x34324644u;  // FOURCC 'DF24'

inline bool isFlexibleDepthMatchRt(std::uint32_t rtFmt) noexcept {
  switch (rtFmt) {
    case kD3DFMT_A2B10G10R10:
    case kD3DFMT_A8B8G8R8:
    case kD3DFMT_X8B8G8R8:
    case kD3DFMT_G16R16:
    case kD3DFMT_A2R10G10B10:
    case kD3DFMT_A16B16G16R16:
    case kD3DFMT_R16F:
    case kD3DFMT_G16R16F:
    case kD3DFMT_A16B16G16R16F:
    case kD3DFMT_R32F:
    case kD3DFMT_G32R32F:
    case kD3DFMT_A32B32G32R32F:
      return true;
    default:
      return false;
  }
}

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
    case kD3DFMT_D24FS8:
    case kD3DFMT_INTZ:
    case kD3DFMT_DF24:
      return 32u;
    case kD3DFMT_D16:
    case kD3DFMT_DF16:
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
  // depth-only passes, and HDR/float/extended RT formats pair with any valid
  // depth-stencil format on SM2+/Metal GPUs.
  if (rtFmt == 0x4C4C554Eu || detail::isFlexibleDepthMatchRt(rtFmt)) {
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
