#pragma once

// @formal-binding: domain=resources lean=Dxmt9Semantics.StateFormatSemantics

#include "dxmt9/generated/dxmt9_api_constants.generated.hpp"
#include "generated/d3d9_lock_flags_tables.generated.hpp"

#include <cstdint>

namespace dxmt9::d3d9 {

// Pure D3D9 D3DLOCK_* bit definitions and precedence normalization shared
// across PE COM wrappers, PE hazard policy, Unix C-ABI provider, core buffers,
// and formal differential verification (R-VERIF-20.4). Kept free of
// <windows.h> / <d3d9.h> / Metal headers so PE and Unix enforce the exact same
// bitmask decoding rule.
inline constexpr std::uint32_t kD3DLockReadOnly = 0x00000010u;
inline constexpr std::uint32_t kD3DLockNoSysLock = 0x00000800u;
inline constexpr std::uint32_t kD3DLockNoOverwrite = 0x00001000u;
inline constexpr std::uint32_t kD3DLockDiscard = 0x00002000u;
inline constexpr std::uint32_t kD3DLockDoNotWait = 0x00004000u;
inline constexpr std::uint32_t kD3DLockNoDirtyUpdate = 0x00008000u;

static_assert(kD3DLockReadOnly == ::dxmt9::api_constants::kD3DLOCK_READONLY);
static_assert(kD3DLockNoSysLock == ::dxmt9::api_constants::kD3DLOCK_NOSYSLOCK);
static_assert(kD3DLockNoOverwrite == ::dxmt9::api_constants::kD3DLOCK_NOOVERWRITE);
static_assert(kD3DLockDiscard == ::dxmt9::api_constants::kD3DLOCK_DISCARD);
static_assert(kD3DLockDoNotWait == ::dxmt9::api_constants::kD3DLOCK_DONOTWAIT);
static_assert(kD3DLockNoDirtyUpdate == ::dxmt9::api_constants::kD3DLOCK_NO_DIRTY_UPDATE);

using generated::BufferLockIntent;

// D3D9 driver/conformance semantics (Wine visual.c:25020, DXVK d3d9_device.cpp):
// D3DLOCK_NOOVERWRITE and D3DLOCK_READONLY both dominate D3DLOCK_DISCARD.
// Precedence tables are generated directly from the proved Lean 4 model in
// `formal/lean/Dxmt9Semantics/StateFormatSemantics.lean` (R-VERIF-22).
[[nodiscard]] constexpr std::uint32_t normalizeD3d9LockFlags(std::uint32_t rawFlags) noexcept {
  const auto& entry = generated::kD3d9LockFlagTable[generated::d3d9LockFlagTableIndex(rawFlags)];
  return rawFlags & ~entry.clearMask;
}

// Equivalent normalization for core::Usage* lock bitmasks (UsageDiscard,
// UsageNoOverwrite, UsageReadOnly).
[[nodiscard]] constexpr std::uint32_t normalizeCoreLockFlags(
    std::uint32_t coreFlags, std::uint32_t usageDiscardBit, std::uint32_t usageNoOverwriteBit,
    std::uint32_t usageReadOnlyBit) noexcept {
  const std::uint32_t key = ((coreFlags & usageReadOnlyBit) != 0u ? 1u : 0u) |
                            ((coreFlags & usageNoOverwriteBit) != 0u ? 2u : 0u) |
                            ((coreFlags & usageDiscardBit) != 0u ? 4u : 0u);
  if (generated::kD3d9LockFlagTable[key].clearMask != 0u) {
    coreFlags &= ~usageDiscardBit;
  }
  return coreFlags;
}

[[nodiscard]] constexpr std::uint32_t d3d9LockFlagsToCoreMask(
    std::uint32_t rawFlags, std::uint32_t usageDiscardBit, std::uint32_t usageNoOverwriteBit,
    std::uint32_t usageReadOnlyBit) noexcept {
  const auto& entry = generated::kD3d9LockFlagTable[generated::d3d9LockFlagTableIndex(rawFlags)];
  std::uint32_t out = 0u;
  if (entry.coreDiscard) {
    out |= usageDiscardBit;
  }
  if (entry.coreNoOverwrite) {
    out |= usageNoOverwriteBit;
  }
  if (entry.coreReadOnly) {
    out |= usageReadOnlyBit;
  }
  return out;
}

[[nodiscard]] constexpr BufferLockIntent classifyD3d9BufferLock(std::uint32_t rawFlags) noexcept {
  return generated::kD3d9LockFlagTable[generated::d3d9LockFlagTableIndex(rawFlags)].intent;
}

[[nodiscard]] constexpr bool d3d9BufferLockRequiresHazardFlush(std::uint32_t rawFlags) noexcept {
  return generated::kD3d9LockFlagTable[generated::d3d9LockFlagTableIndex(rawFlags)]
      .requiresHazardFlush;
}

// Surface/texture/volume D3DLOCK_DISCARD validation and sanitization backed by
// Lean 4 SSOT `Dxmt9Semantics.StateFormat.semD3d9SurfaceLockDiscardPolicy`
// (R-VERIF-20.5). Returns false when the call must fail with
// D3DERR_INVALIDCALL (D3DLOCK_DISCARD | D3DLOCK_READONLY on D3DPOOL_DEFAULT);
// otherwise stores the sanitized flags (stripping D3DLOCK_DISCARD when ignored
// on MANAGED/SYSTEMMEM/SCRATCH, non-DYNAMIC DEFAULT, or partial rects/boxes)
// and returns true.
[[nodiscard]] constexpr bool sanitizeD3d9SurfaceLockFlags(std::uint32_t rawFlags,
                                                          bool poolIsDefault, bool isDynamic,
                                                          bool isFullExtent,
                                                          std::uint32_t& outFlags) noexcept {
  const auto& policy =
      generated::kD3d9SurfaceLockDiscardTable[generated::d3d9SurfaceLockDiscardTableIndex(
          (rawFlags & kD3DLockDiscard) != 0u, (rawFlags & kD3DLockReadOnly) != 0u,
          (rawFlags & kD3DLockNoOverwrite) != 0u, poolIsDefault, isDynamic, isFullExtent)];
  if (policy.rejectInvalidCall) {
    return false;
  }
  std::uint32_t sanitized = normalizeD3d9LockFlags(rawFlags);
  if (policy.clearDiscard) {
    sanitized &= ~kD3DLockDiscard;
  }
  outFlags = sanitized;
  return true;
}

// Buffer D3DLOCK_* pool/usage/config sanitization backed by Lean 4 SSOT
// `Dxmt9Semantics.StateFormat.semD3d9BufferLockSanitizePolicy` (R-VERIF-20.6).
[[nodiscard]] constexpr std::uint32_t sanitizeD3d9BufferLockFlags(std::uint32_t rawFlags,
                                                                  bool poolIsDefault,
                                                                  bool isDynamic,
                                                                  bool allowDiscard) noexcept {
  const std::uint32_t clearMask =
      generated::kD3d9BufferLockSanitizeClearMaskTable[generated::d3d9BufferLockSanitizeTableIndex(
          (rawFlags & kD3DLockDiscard) != 0u, (rawFlags & kD3DLockReadOnly) != 0u,
          (rawFlags & kD3DLockNoOverwrite) != 0u, (rawFlags & kD3DLockDoNotWait) != 0u,
          poolIsDefault, isDynamic, allowDiscard)];
  return rawFlags & ~clearMask;
}

// Texture/volume D3DPOOL_DEFAULT lockability gate backed by Lean 4 SSOT
// `Dxmt9Semantics.StateFormat.semD3d9DefaultPoolTextureLockAllowed` (R-VERIF-20.7).
[[nodiscard]] constexpr bool defaultPoolTextureLockAllowed(bool isExtended, bool poolIsDefault,
                                                           bool isDynamic) noexcept {
  return generated::defaultPoolTextureLockAllowed(isExtended, poolIsDefault, isDynamic);
}

}  // namespace dxmt9::d3d9
