#pragma once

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
  if (activeIndex < slots.size() && slots[activeIndex].lastUsedSeqId <= completedSeqId &&
      !slots[activeIndex].replayResident) {
    return RenameSlotChoice{BufferBackingSelection::ActiveIdle, activeIndex};
  }
  for (std::size_t i = 0; i < slots.size(); ++i) {
    if (i == activeIndex) {
      continue;
    }
    if (slots[i].lastUsedSeqId <= completedSeqId && !slots[i].replayResident) {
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

}  // namespace dxmt9::resources
