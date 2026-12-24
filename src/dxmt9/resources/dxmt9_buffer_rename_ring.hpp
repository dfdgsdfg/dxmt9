#pragma once

// @formal-binding: domain=resources lean=Dxmt9Lifetime.Lifetime tla=formal/tla/resources/BufferBackingVersioning.tla

#include "metal_base/generated/dxmt9_state_tables.generated.hpp"

#include <cstdint>
#include <span>

namespace dxmt9::resources {

enum class BufferBackingSelection : std::uint8_t {
  ActiveIdle = 0,
  ReusedIdle = 1,
  Fresh = 2,
};

struct RenameSlotMeta {
  std::uint64_t lastUsedSeqId = 0;
  bool replayResident = false;
};

struct RenameSlotChoice {
  BufferBackingSelection selection = BufferBackingSelection::Fresh;
  std::uint32_t slotIndex = 0;
};

// Pure rename-ring slot selection for D3DLOCK_DISCARD / managed-versioned
// rotations:
//  1) If activeIndex points to an idle, non-replay-resident slot, reuse it in place.
//  2) Otherwise scan other slots for the first idle, non-replay-resident slot.
//  3) Otherwise allocate/append a fresh slot at index slots.size().
constexpr RenameSlotChoice selectDiscardRenameSlot(std::span<const RenameSlotMeta> slots,
                                                   std::uint32_t activeIndex,
                                                   std::uint64_t completedSeqId) noexcept {
  if (activeIndex < slots.size() &&
      convert::generated::isResourceRetired(slots[activeIndex].lastUsedSeqId, completedSeqId,
                                            slots[activeIndex].replayResident)) {
    return RenameSlotChoice{BufferBackingSelection::ActiveIdle, activeIndex};
  }
  for (std::size_t i = 0; i < slots.size(); ++i) {
    if (i == activeIndex) {
      continue;
    }
    if (convert::generated::isResourceRetired(slots[i].lastUsedSeqId, completedSeqId,
                                              slots[i].replayResident)) {
      return RenameSlotChoice{BufferBackingSelection::ReusedIdle, static_cast<std::uint32_t>(i)};
    }
  }
  return RenameSlotChoice{BufferBackingSelection::Fresh, static_cast<std::uint32_t>(slots.size())};
}

// Staged dynamic uploads can coalesce an adjacent NOOVERWRITE append onto the
// tail of the previous queued upload (whether that previous entry was DISCARD
// or NOOVERWRITE), whereas a new DISCARD must start a fresh ring rotation entry.
constexpr bool canCoalesceStagedRange(std::uint64_t prevObj, std::uint32_t prevGen,
                                      std::uint32_t prevDstOff, std::uint32_t prevSrcOff,
                                      std::uint32_t prevSize, std::uint32_t prevFlags,
                                      std::uint64_t nextObj, std::uint32_t nextGen,
                                      std::uint32_t nextDstOff, std::uint32_t nextSrcOff,
                                      std::uint32_t nextFlags) noexcept {
  (void)prevFlags;
  if ((nextFlags & 1u) != 0u) {
    return false;
  }
  return prevObj == nextObj && prevGen == nextGen && prevDstOff + prevSize == nextDstOff &&
         prevSrcOff + prevSize == nextSrcOff;
}

// DISCARD locks require sealing/flushing any pending PE chunk that still
// references the pre-rename logical buffer handle; pure NOOVERWRITE never does.
constexpr bool requiresChunkSealBeforeStagedLock(bool isDiscard,
                                                 bool referencedInPendingChunk) noexcept {
  return isDiscard && referencedInPendingChunk;
}

// A small dynamic buffer uses one shared Metal allocation and one alias
// for the entire ring. Each logical slot starts at a 256-byte boundary.
inline constexpr std::uint32_t kPackedDirectRingSubAlign = 256u;
inline constexpr std::uint64_t kPackedDirectRingPageBytes = 16384u;
inline constexpr std::uint32_t kDirectRingMaxSlabs = 16u;
inline constexpr std::uint64_t kDirectRingMaxSize = 4u * 1024u * 1024u;

struct PackedDirectRingLayout {
  bool packed = false;
  std::uint32_t subStride = 0u;
  std::uint64_t totalBackingBytes = 0u;
};

[[nodiscard]] constexpr PackedDirectRingLayout computePackedDirectRingLayout(
    std::uint64_t descSize, std::uint32_t requestedSlabs) noexcept {
  if (descSize == 0u || descSize > kPackedDirectRingPageBytes || requestedSlabs < 2u ||
      requestedSlabs > kDirectRingMaxSlabs) {
    return {};
  }
  const auto stride = static_cast<std::uint32_t>((descSize + kPackedDirectRingSubAlign - 1u) &
                                                 ~(kPackedDirectRingSubAlign - 1u));
  const auto bytes = static_cast<std::uint64_t>(stride) * requestedSlabs;
  const auto page = kPackedDirectRingPageBytes;
  return {true, stride, (bytes + page - 1u) & ~(page - 1u)};
}

struct DirectRingPlan {
  std::uint32_t slabs = 0u;
  std::uint64_t vaBytes = 0u;
  PackedDirectRingLayout packed{};
};

[[nodiscard]] constexpr std::uint32_t preferredDirectRingSlabs(std::uint64_t size) noexcept {
  return size <= 256u * 1024u ? kDirectRingMaxSlabs : size <= 1024u * 1024u ? 8u : 4u;
}

// The reservation covers all immutable mappings for this buffer. A reduced
// count changes pressure only. DISCARD still needs a different, retired slot.
[[nodiscard]] constexpr DirectRingPlan planDirectRing(std::uint64_t size,
                                                      std::uint64_t available) noexcept {
  if (size == 0u || size > kDirectRingMaxSize) return {};
  const auto page = kPackedDirectRingPageBytes;
  const auto aligned = (size + page - 1u) & ~(page - 1u);
  for (auto count = preferredDirectRingSlabs(size); count >= 2u; --count) {
    const auto packed = computePackedDirectRingLayout(size, count);
    const auto bytes = packed.packed ? packed.totalBackingBytes : aligned * count;
    if (bytes <= available) return {count, bytes, packed};
  }
  return {};
}

// The provider prepares its aliases synchronously outside the arena lock.
// Any failed preparation or failed revalidation must roll back those aliases.
class DirectRingMapper {
public:
  [[nodiscard]] virtual bool prepare(std::span<void* const> contents,
                                     std::uint32_t slabSize) noexcept = 0;

protected:
  ~DirectRingMapper() = default;
};

// High-water-mark TTL trim for non-direct-ring renameRing buffers: computes
// how many trailing idle, non-active, non-replay-resident slots beyond
// `minKeep` have been GPU-idle for at least `ttlSeqs` and can be popped via
// O(1) pop_back without shifting any earlier slot indices (preserving both
// `renameActiveIndex` and any open `ManagedMutationLease::renameIndex`).
inline constexpr std::uint32_t kRenameRingKeepMinSlots = 4u;
inline constexpr std::uint64_t kRenameRingTrimTtlSeqs = 300u;

[[nodiscard]] constexpr std::uint32_t computeRenameRingTrimCount(
    std::span<const RenameSlotMeta> slots, std::uint32_t activeIndex,
    std::uint32_t directRingSlabCount, std::uint64_t completedSeqId,
    std::uint32_t minKeep = kRenameRingKeepMinSlots,
    std::uint64_t ttlSeqs = kRenameRingTrimTtlSeqs) noexcept {
  if (directRingSlabCount != 0u || slots.size() <= minKeep) {
    return 0u;
  }
  std::uint32_t trimCount = 0u;
  for (std::size_t idx = slots.size(); idx > minKeep; --idx) {
    const std::size_t i = idx - 1u;
    if (i == activeIndex) {
      break;
    }
    const auto& meta = slots[i];
    if (!convert::generated::isResourceRetired(meta.lastUsedSeqId, completedSeqId,
                                               meta.replayResident)) {
      break;
    }
    if ((completedSeqId - meta.lastUsedSeqId) < ttlSeqs) {
      break;
    }
    ++trimCount;
  }
  return trimCount;
}

// Priority 3A — Large D3DPOOL_MANAGED small partial-lock GPU patch policy.
// When an active backing of a large MANAGED buffer is GPU-busy (in-flight or
// replay-resident) and the writable Lock covers at most 1/8 of the buffer,
// avoid rotating + full-buffer CPU memcpy; stage only the locked range and
// submit an ordered Metal 4 GPU compute copy into the active backing.
inline constexpr std::uint64_t kManagedPartialPatchMinBufferBytes = 64u * 1024u;
inline constexpr std::uint32_t kManagedPartialPatchMaxFractionDenom = 8u;

[[nodiscard]] inline constexpr bool shouldUseManagedPartialGpuPatch(std::uint64_t bufferSize,
                                                                    std::uint64_t lockSize,
                                                                    bool activeBusy) noexcept {
  return activeBusy && bufferSize >= kManagedPartialPatchMinBufferBytes && lockSize > 0u &&
         lockSize <= (bufferSize / kManagedPartialPatchMaxFractionDenom);
}

}  // namespace dxmt9::resources
