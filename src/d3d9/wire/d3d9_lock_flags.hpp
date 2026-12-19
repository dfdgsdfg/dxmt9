#pragma once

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

enum class BufferLockIntent : std::uint8_t {
  ReadOnly = 0u,
  NoOverwrite = 1u,
  Discard = 2u,
  SyncWrite = 3u,
};

// D3D9 driver/conformance semantics (Wine visual.c:25020, DXVK d3d9_device.cpp):
// D3DLOCK_NOOVERWRITE and D3DLOCK_READONLY both dominate D3DLOCK_DISCARD.
// When combined (e.g. D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE = 0x3000 as used
// by Unigine dynamic particle/cloud vertex buffers), D3DLOCK_DISCARD is
// ignored so existing sub-allocated buffer ranges and read-only snapshots are
// never discarded or reset to offset 0.
[[nodiscard]] constexpr std::uint32_t normalizeD3d9LockFlags(std::uint32_t rawFlags) noexcept {
  if ((rawFlags & (kD3DLockNoOverwrite | kD3DLockReadOnly)) != 0u) {
    rawFlags &= ~kD3DLockDiscard;
  }
  return rawFlags;
}

// Equivalent normalization for core::Usage* lock bitmasks (UsageDiscard,
// UsageNoOverwrite, UsageReadOnly).
[[nodiscard]] constexpr std::uint32_t normalizeCoreLockFlags(
    std::uint32_t coreFlags, std::uint32_t usageDiscardBit, std::uint32_t usageNoOverwriteBit,
    std::uint32_t usageReadOnlyBit) noexcept {
  if ((coreFlags & (usageNoOverwriteBit | usageReadOnlyBit)) != 0u) {
    coreFlags &= ~usageDiscardBit;
  }
  return coreFlags;
}

[[nodiscard]] constexpr std::uint32_t d3d9LockFlagsToCoreMask(
    std::uint32_t rawFlags, std::uint32_t usageDiscardBit, std::uint32_t usageNoOverwriteBit,
    std::uint32_t usageReadOnlyBit) noexcept {
  const std::uint32_t flags = normalizeD3d9LockFlags(rawFlags);
  std::uint32_t out = 0u;
  if ((flags & kD3DLockDiscard) != 0u) {
    out |= usageDiscardBit;
  }
  if ((flags & kD3DLockNoOverwrite) != 0u) {
    out |= usageNoOverwriteBit;
  }
  if ((flags & kD3DLockReadOnly) != 0u) {
    out |= usageReadOnlyBit;
  }
  return out;
}

[[nodiscard]] constexpr BufferLockIntent classifyD3d9BufferLock(std::uint32_t rawFlags) noexcept {
  const std::uint32_t flags = normalizeD3d9LockFlags(rawFlags);
  if ((flags & kD3DLockReadOnly) != 0u) {
    return BufferLockIntent::ReadOnly;
  }
  if ((flags & kD3DLockNoOverwrite) != 0u) {
    return BufferLockIntent::NoOverwrite;
  }
  if ((flags & kD3DLockDiscard) != 0u) {
    return BufferLockIntent::Discard;
  }
  return BufferLockIntent::SyncWrite;
}

[[nodiscard]] constexpr bool d3d9BufferLockRequiresHazardFlush(std::uint32_t rawFlags) noexcept {
  const BufferLockIntent intent = classifyD3d9BufferLock(rawFlags);
  return intent == BufferLockIntent::Discard || intent == BufferLockIntent::SyncWrite;
}

}  // namespace dxmt9::d3d9
