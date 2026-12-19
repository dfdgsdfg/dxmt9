#pragma once

#include "d3d9_lock_flags_tables.generated.hpp"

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
// Precedence tables are generated directly from the proved Lean 4 model in
// `specs/verification/lean/Dxmt9Semantics/StateFormatSemantics.lean` (R-VERIF-22).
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
  const auto& entry = generated::kD3d9LockFlagTable[generated::d3d9LockFlagTableIndex(rawFlags)];
  return static_cast<BufferLockIntent>(entry.intent);
}

[[nodiscard]] constexpr bool d3d9BufferLockRequiresHazardFlush(std::uint32_t rawFlags) noexcept {
  return generated::kD3d9LockFlagTable[generated::d3d9LockFlagTableIndex(rawFlags)]
      .requiresHazardFlush;
}

}  // namespace dxmt9::d3d9
