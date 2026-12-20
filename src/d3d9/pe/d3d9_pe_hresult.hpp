#pragma once

#include "wire/generated/d3d9_present_params_tables.generated.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>

namespace dxmt9::d3d9::pe {

// Single-source fail-closed bridge HRESULT decoder shared across all PE TUs
// (F-CORE-4.2). Known D3D9/COM wire status codes round-trip identically;
// unknown positive values fail closed to E_FAIL instead of passing SUCCEEDED().
[[nodiscard]] inline HRESULT decodeBridgeHresult(std::int32_t rawCode) noexcept {
  const auto raw = static_cast<std::uint32_t>(rawCode);
  const auto status = dxmt9::d3d9::generated::decodeBridgeHresultFailClosed(raw);
  const std::uint32_t canonical = dxmt9::d3d9::generated::wireStatusToHresult(status);
  if (canonical != raw && !dxmt9::d3d9::generated::wireHresultSucceeded(raw)) {
    return static_cast<HRESULT>(raw);
  }
  return static_cast<HRESULT>(canonical);
}

}  // namespace dxmt9::d3d9::pe

[[nodiscard]] inline HRESULT hr32(std::int32_t r) noexcept {
  return dxmt9::d3d9::pe::decodeBridgeHresult(r);
}
