// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "dxmt9/device_c.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace dxmt9::d3d9 {

// Compile-time cross-ABI guarantees verified identically on 32-bit i686 PE,
// 64-bit x86_64 PE, and 64-bit macOS Unix builds. Every shared ring/progress
// structure must be pointer-free, identically laid out, cache-line isolated,
// and backed by lock-free 64-bit atomics across the WoW64 PE<->Unix boundary.
static_assert(alignof(std::uint64_t) == 8u,
              "shared rings require 8-byte aligned 64-bit cursors on both 32-bit and 64-bit ABIs");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
              "shared rings require lock-free 64-bit atomics across PE and Unix");

static_assert(std::is_trivially_copyable_v<D9CSharedQueueProgress>);
static_assert(sizeof(D9CSharedQueueProgress) == 104u);
static_assert(offsetof(D9CSharedQueueProgress, completedSeqId) == 0u);
static_assert(offsetof(D9CSharedQueueProgress, encodedOrdinal) == 8u);
static_assert(offsetof(D9CSharedQueueProgress, lastAdmittedOrdinal) == 16u);
static_assert(offsetof(D9CSharedQueueProgress, deviceEpoch) == 24u);
static_assert(offsetof(D9CSharedQueueProgress, failStopOrLost) == 28u);
static_assert(offsetof(D9CSharedQueueProgress, sharedQueryTableAddr) == 32u);
static_assert(offsetof(D9CSharedQueueProgress, sharedQueryTableCount) == 40u);
static_assert(offsetof(D9CSharedQueueProgress, sharedFlags) == 44u);
static_assert(offsetof(D9CSharedQueueProgress, sharedUploadRingAddr) == 48u);
static_assert(offsetof(D9CSharedQueueProgress, sharedUploadRingCapacity) == 56u);
static_assert(offsetof(D9CSharedQueueProgress, sharedCommandRingAddr) == 64u);
static_assert(offsetof(D9CSharedQueueProgress, sharedCommandRingSlotCount) == 72u);
static_assert(offsetof(D9CSharedQueueProgress, sharedCommandRingSlotCapacity) == 76u);
static_assert(offsetof(D9CSharedQueueProgress, sharedConstRingAddr) == 80u);
static_assert(offsetof(D9CSharedQueueProgress, sharedConstRingCapacity) == 88u);
static_assert(offsetof(D9CSharedQueueProgress, healthWord) == 96u);

inline constexpr std::uint16_t kDeviceHealthFlagFailStop = 1u << 0u;
inline constexpr std::uint16_t kDeviceHealthFlagStopped = 1u << 1u;
inline constexpr std::uint16_t kDeviceHealthFlagCoreLost = 1u << 2u;

struct DeviceHealthSnapshot {
  std::uint32_t epoch = 0u;
  std::uint16_t phase = 0u;
  std::uint16_t flags = 0u;

  [[nodiscard]] constexpr bool failStopOrLost() const noexcept {
    return (flags & (kDeviceHealthFlagFailStop | kDeviceHealthFlagStopped |
                     kDeviceHealthFlagCoreLost)) != 0u;
  }
  [[nodiscard]] constexpr bool failStop() const noexcept {
    return (flags & kDeviceHealthFlagFailStop) != 0u;
  }
  [[nodiscard]] constexpr bool stopped() const noexcept {
    return (flags & kDeviceHealthFlagStopped) != 0u;
  }
  [[nodiscard]] constexpr bool coreLost() const noexcept {
    return (flags & kDeviceHealthFlagCoreLost) != 0u;
  }
};

static_assert(std::is_trivially_copyable_v<DeviceHealthSnapshot>);

[[nodiscard]] constexpr std::uint64_t packDeviceHealthWord(DeviceHealthSnapshot snap) noexcept {
  return static_cast<std::uint64_t>(snap.epoch) |
         (static_cast<std::uint64_t>(snap.phase) << 32u) |
         (static_cast<std::uint64_t>(snap.flags) << 48u);
}

[[nodiscard]] constexpr DeviceHealthSnapshot unpackDeviceHealthWord(std::uint64_t word) noexcept {
  return DeviceHealthSnapshot{
      .epoch = static_cast<std::uint32_t>(word & 0xffffffffull),
      .phase = static_cast<std::uint16_t>((word >> 32u) & 0xffffull),
      .flags = static_cast<std::uint16_t>((word >> 48u) & 0xffffull),
  };
}

[[nodiscard]] inline DeviceHealthSnapshot loadDeviceHealthWord(
    const D9CSharedQueueProgress* sp) noexcept {
  if (!sp) return {};
  return unpackDeviceHealthWord(__atomic_load_n(&sp->healthWord, __ATOMIC_ACQUIRE));
}

inline void storeDeviceHealthWord(D9CSharedQueueProgress* sp, std::uint32_t epoch,
                                  std::uint16_t phase, std::uint16_t flags) noexcept {
  if (!sp) return;
  const DeviceHealthSnapshot snap{epoch, phase, flags};
  // Mirror legacy 32-bit fields for read-only callers that have not migrated yet.
  __atomic_store_n(&sp->deviceEpoch, epoch, __ATOMIC_RELEASE);
  __atomic_store_n(&sp->failStopOrLost, snap.failStopOrLost() ? 1u : 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&sp->healthWord, packDeviceHealthWord(snap), __ATOMIC_RELEASE);
}

static_assert(std::is_trivially_copyable_v<D9CSharedQuerySlot>);
static_assert(sizeof(D9CSharedQuerySlot) == 64u);
static_assert(offsetof(D9CSharedQuerySlot, activeToken) == 0u);
static_assert(offsetof(D9CSharedQuerySlot, readyGen) == 8u);
static_assert(offsetof(D9CSharedQuerySlot, endSeqId) == 16u);
static_assert(offsetof(D9CSharedQuerySlot, resultValue) == 24u);
static_assert(offsetof(D9CSharedQuerySlot, epoch) == 32u);
static_assert(offsetof(D9CSharedQuerySlot, failed) == 36u);

static_assert(std::is_trivially_copyable_v<D9CSharedUploadRingHeader>);
static_assert(sizeof(D9CSharedUploadRingHeader) == 256u);
static_assert(offsetof(D9CSharedUploadRingHeader, capacity) == 0u);
static_assert(offsetof(D9CSharedUploadRingHeader, failStop) == 4u);
static_assert(offsetof(D9CSharedUploadRingHeader, producerCursor) == 8u);
static_assert(offsetof(D9CSharedUploadRingHeader, consumerCursor) == 128u);

static_assert(std::is_trivially_copyable_v<D9CSharedConstRingHeader>);
static_assert(sizeof(D9CSharedConstRingHeader) == 256u);
static_assert(offsetof(D9CSharedConstRingHeader, capacity) == 0u);
static_assert(offsetof(D9CSharedConstRingHeader, failStop) == 4u);
static_assert(offsetof(D9CSharedConstRingHeader, gpuAddress) == 8u);
static_assert(offsetof(D9CSharedConstRingHeader, producerCursor) == 16u);
static_assert(offsetof(D9CSharedConstRingHeader, gpuCompletedCursor) == 128u);

static_assert(std::is_trivially_copyable_v<D9CSharedCommandSlotMeta>);
static_assert(sizeof(D9CSharedCommandSlotMeta) == 128u);
static_assert(offsetof(D9CSharedCommandSlotMeta, state) == 0u);
static_assert(offsetof(D9CSharedCommandSlotMeta, byteSize) == 4u);
static_assert(offsetof(D9CSharedCommandSlotMeta, recordCount) == 8u);
static_assert(offsetof(D9CSharedCommandSlotMeta, handleCount) == 12u);
static_assert(offsetof(D9CSharedCommandSlotMeta, seqToken) == 16u);
static_assert(offsetof(D9CSharedCommandSlotMeta, flags) == 24u);
static_assert(offsetof(D9CSharedCommandSlotMeta, producerIdentity) == 32u);

static_assert(std::is_trivially_copyable_v<D9CSharedCommandRingHeader>);
static_assert(offsetof(D9CSharedCommandRingHeader, producerSeq) == 16u);
static_assert(offsetof(D9CSharedCommandRingHeader, doorbellRings) == 24u);
static_assert(offsetof(D9CSharedCommandRingHeader, requestedFlushProducerSeq) == 32u);
static_assert(offsetof(D9CSharedCommandRingHeader, producerPresentOrdinal) == 40u);
static_assert(offsetof(D9CSharedCommandRingHeader, consumerSleeping) == 128u);
static_assert(offsetof(D9CSharedCommandRingHeader, consumerSeq) == 136u);
static_assert(offsetof(D9CSharedCommandRingHeader, completedPresentOrdinal) == 256u);
static_assert(offsetof(D9CSharedCommandRingHeader, completedProducerSeq) == 264u);
static_assert(offsetof(D9CSharedCommandRingHeader, slots) == 384u);
static_assert(sizeof(D9CSharedCommandRingHeader) ==
              384u + sizeof(D9CSharedCommandSlotMeta) * D9C_SHARED_COMMAND_RING_SLOTS);

inline constexpr std::uint64_t kLow4GBMaxAddress = 0xffffffffull;

// Returns true iff the half-open byte range [addr, addr + size) is non-empty,
// non-null, does not overflow, and lies completely within the 32-bit address
// space [1, 0x100000000).
[[nodiscard]] constexpr bool addressRangeFits32Bit(std::uint64_t addr,
                                                   std::uint64_t size) noexcept {
  return addr != 0u && size != 0u && addr <= kLow4GBMaxAddress &&
         (size - 1u) <= (kLow4GBMaxAddress - addr);
}

// Returns true iff [addr, addr + size) fits completely within a client address
// space of `ptrBytes` (4 for 32-bit WoW64 PE, 8 for 64-bit native/PE).
[[nodiscard]] constexpr bool addressRangeFitsClientPtrWidth(
    std::uint64_t addr, std::uint64_t size, std::size_t ptrBytes = sizeof(void*)) noexcept {
  if (addr == 0u || size == 0u) return false;
  if (ptrBytes == 4u) return addressRangeFits32Bit(addr, size);
  if (ptrBytes == 8u) return (size - 1u) <= (std::numeric_limits<std::uint64_t>::max() - addr);
  return false;
}

[[nodiscard]] constexpr std::uint64_t sharedQueryTableTotalBytes(std::uint32_t slotCount) noexcept {
  if (slotCount == 0u) return 0u;
  constexpr std::uint64_t kSlotSize = sizeof(D9CSharedQuerySlot);
  if (static_cast<std::uint64_t>(slotCount) >
      std::numeric_limits<std::uint64_t>::max() / kSlotSize) {
    return 0u;
  }
  return static_cast<std::uint64_t>(slotCount) * kSlotSize;
}

[[nodiscard]] constexpr std::uint64_t sharedUploadRingTotalBytes(std::uint64_t capacity) noexcept {
  if (capacity < 64u * 1024u || capacity > std::numeric_limits<std::uint32_t>::max() ||
      (capacity & (capacity - 1u)) != 0u) {
    return 0u;
  }
  return static_cast<std::uint64_t>(sizeof(D9CSharedUploadRingHeader)) + capacity;
}

[[nodiscard]] constexpr std::uint64_t sharedConstRingTotalBytes(std::uint64_t capacity) noexcept {
  if (capacity < 4096u || capacity > std::numeric_limits<std::uint32_t>::max() ||
      (capacity & (capacity - 1u)) != 0u) {
    return 0u;
  }
  return static_cast<std::uint64_t>(sizeof(D9CSharedConstRingHeader)) + capacity;
}

[[nodiscard]] constexpr std::uint64_t sharedCommandRingTotalBytes(
    std::uint32_t slotCount, std::uint32_t slotCapacity) noexcept {
  if (slotCount == 0u || slotCapacity == 0u) return 0u;
  const std::uint64_t arenaBytes =
      static_cast<std::uint64_t>(slotCount) * static_cast<std::uint64_t>(slotCapacity);
  constexpr std::uint64_t kHdrBytes = sizeof(D9CSharedCommandRingHeader);
  if (arenaBytes > std::numeric_limits<std::uint64_t>::max() - kHdrBytes) return 0u;
  return kHdrBytes + arenaBytes;
}

[[nodiscard]] constexpr bool sharedRingRangeFitsClient(
    std::uint64_t addr, std::uint64_t totalBytes, std::size_t ptrBytes = sizeof(void*)) noexcept {
  return totalBytes != 0u && addressRangeFitsClientPtrWidth(addr, totalBytes, ptrBytes);
}

[[nodiscard]] constexpr bool directRingSlabsFitClient(
    const std::uint64_t* slabAddrs, std::uint32_t slabCount, std::uint32_t slabSize,
    std::size_t ptrBytes = sizeof(void*)) noexcept {
  if (!slabAddrs || slabCount < 2u || slabCount > D9C_BUFFER_DIRECT_RING_MAX_SLABS ||
      slabSize == 0u) {
    return false;
  }
  for (std::uint32_t i = 0u; i < slabCount; ++i) {
    if (!addressRangeFitsClientPtrWidth(slabAddrs[i], slabSize, ptrBytes)) {
      return false;
    }
  }
  return true;
}

}  // namespace dxmt9::d3d9
