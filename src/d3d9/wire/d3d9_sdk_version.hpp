#pragma once

#include <cstdint>

namespace dxmt9::core {

// Pure D3D9 SDK version validation shared by the PE export shims
// (src/d3d9/pe/d3d9_pe_exports.cpp) and host COM tests
// (tests/native/support/com.cpp). Kept free of <windows.h> / <d3d9.h> /
// dxmt9/core.hpp so both PE and host builds enforce the exact same rule.
//
// In Microsoft's d3d9.h:
//   - D3D_SDK_VERSION   = 32 (DX9.0c)
//   - D3D9b_SDK_VERSION = 31 (DX9.0 / 9.0a / 9.0b)
//   - Bit 31 (0x80000000) is set when D3D_DEBUG_INFO is defined and is also
//     OR'd unconditionally by SDL2 2.0.x (Direct3DCreate9(0x80000020)).
inline constexpr std::uint32_t kD3d9SdkVersion = 32u;
inline constexpr std::uint32_t kD3d9bSdkVersion = 31u;
inline constexpr std::uint32_t kD3d9SdkVersionFlagMask = 0x80000000u;

inline constexpr bool isSupportedD3d9SdkVersion(std::uint32_t sdkVersion) noexcept {
  const std::uint32_t baseVersion = sdkVersion & ~kD3d9SdkVersionFlagMask;
  return baseVersion == kD3d9SdkVersion || baseVersion == kD3d9bSdkVersion;
}

}  // namespace dxmt9::core
