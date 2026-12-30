#pragma once

// @formal-binding: domain=resources lean=Dxmt9Lifetime.Lifetime tla=formal/tla/resources/ReadbackStagingBufferPool.tla

// Pure C++23 policy table and state machine for `readbackSurface` staging
// buffer pooling and source residency classification. Zero ObjC++, Apple, or
// Metal runtime header dependencies.

#include "metal_base/generated/dxmt9_policy_tables.generated.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace dxmt9::resources {

inline constexpr std::uint64_t kReadbackStagingMinSlotBytes =
    convert::generated::kReadbackStagingMinSlotBytes;
inline constexpr std::uint64_t kReadbackStagingMaxPooledBytes =
    convert::generated::kReadbackStagingMaxPooledBytes;
inline constexpr std::uint64_t kReadbackStagingMaxTotalBytes =
    convert::generated::kReadbackStagingMaxTotalBytes;
inline constexpr std::uint32_t kReadbackStagingMaxSlots =
    convert::generated::kReadbackStagingMaxSlots;

enum class ReadbackStagingSlotState : std::uint8_t {
  Empty = 0u,
  Idle = 1u,
  CheckedOut = 2u,
  Retired = 3u,
};

enum class ReadbackStagingAcquireKind : std::uint8_t {
  ReuseSlot = 0u,
  AllocateSlot = 1u,
  TransientFallback = 2u,
};

enum class ReadbackSourceResidencyMode : std::uint8_t {
  StaticDirect = 0u,
  StaticHeap = 1u,
  TransientView = 2u,
};

[[nodiscard]] inline constexpr std::uint64_t readbackStagingBucketBytes(
    std::uint64_t requestedBytes) noexcept {
  return convert::generated::readbackStagingBucketBytes(requestedBytes);
}

[[nodiscard]] inline constexpr bool readbackStagingSlotCanReuse(
    ReadbackStagingSlotState state, std::uint64_t slotCapacityBytes, std::uint64_t bucketBytes,
    std::uint64_t lastUsedSeq, std::uint64_t completedSeq) noexcept {
  return convert::generated::readbackStagingSlotCanReuse(
      static_cast<std::uint32_t>(state), slotCapacityBytes, bucketBytes, lastUsedSeq, completedSeq);
}

[[nodiscard]] inline constexpr ReadbackStagingSlotState readbackStagingReleaseNextState(
    std::uint64_t submittedSeq, bool gpuCompleted) noexcept {
  return static_cast<ReadbackStagingSlotState>(
      convert::generated::readbackStagingReleaseNextState(submittedSeq, gpuCompleted));
}

[[nodiscard]] inline constexpr bool readbackStagingCanReclaimRetired(
    ReadbackStagingSlotState state, std::uint64_t retireAfterSeq,
    std::uint64_t completedSeq) noexcept {
  return convert::generated::readbackStagingCanReclaimRetired(static_cast<std::uint32_t>(state),
                                                              retireAfterSeq, completedSeq);
}

[[nodiscard]] inline constexpr bool readbackStagingCanEvictSlot(
    ReadbackStagingSlotState state, std::uint64_t lastUsedSeq,
    std::uint64_t completedSeq) noexcept {
  return convert::generated::readbackStagingCanEvictSlot(static_cast<std::uint32_t>(state),
                                                         lastUsedSeq, completedSeq);
}

[[nodiscard]] inline constexpr bool readbackStagingFitsBudget(std::uint32_t liveSlots,
                                                              std::uint64_t totalPooledBytes,
                                                              std::uint64_t bucketBytes) noexcept {
  return convert::generated::readbackStagingFitsBudget(liveSlots, totalPooledBytes, bucketBytes);
}

[[nodiscard]] inline constexpr ReadbackSourceResidencyMode classifyReadbackSourceResidencyMode(
    bool isAlias, bool hasResolve, bool aliasUsesParentTexture, bool parentIsHeapBacked,
    bool hasParentHeap) noexcept {
  return static_cast<ReadbackSourceResidencyMode>(convert::generated::readbackSourceResidencyMode(
      isAlias, hasResolve, aliasUsesParentTexture, parentIsHeapBacked, hasParentHeap));
}

struct ReadbackStagingPoolStats {
  std::uint64_t hits = 0u;
  std::uint64_t misses = 0u;
  std::uint64_t evictions = 0u;
  std::uint64_t transientFallbacks = 0u;
  std::uint64_t retiredReclaims = 0u;
  std::uint32_t liveSlots = 0u;
  std::uint64_t liveBytes = 0u;
};

class ReadbackStagingPoolTable {
public:
  struct SlotIndexList {
    std::array<std::uint32_t, kReadbackStagingMaxSlots> items{};
    std::uint32_t count = 0u;

    constexpr void push(std::uint32_t idx) noexcept {
      if (count < items.size()) {
        items[count++] = idx;
      }
    }
  };

  struct AcquirePlan {
    ReadbackStagingAcquireKind kind = ReadbackStagingAcquireKind::TransientFallback;
    std::uint32_t slotIndex = 0u;
    std::uint64_t bucketBytes = 0u;
    SlotIndexList reclaimedSlots{};
    SlotIndexList evictedSlots{};
  };

  constexpr ReadbackStagingPoolTable() noexcept = default;

  constexpr void reclaimRetired(std::uint64_t completedSeq, SlotIndexList& outReclaimed) noexcept {
    for (std::uint32_t i = 0u; i < kReadbackStagingMaxSlots; ++i) {
      auto& slot = slots_[i];
      if (!readbackStagingCanReclaimRetired(slot.state, slot.lastUsedSeq, completedSeq)) {
        continue;
      }
      totalPooledBytes_ -= slot.capacityBytes;
      --liveSlotCount_;
      slot = {};
      ++stats_.retiredReclaims;
      outReclaimed.push(i);
    }
  }

  [[nodiscard]] constexpr AcquirePlan planAcquire(std::uint64_t requestedBytes,
                                                  std::uint64_t completedSeq) noexcept {
    AcquirePlan plan{};
    reclaimRetired(completedSeq, plan.reclaimedSlots);

    const std::uint64_t bucketBytes = readbackStagingBucketBytes(requestedBytes);
    if (bucketBytes == 0u) {
      ++stats_.transientFallbacks;
      return plan;
    }

    // Best-fit reusable idle slot; break ties by highest lruTick to keep the
    // hottest slot warm for repeated same-size readbacks.
    std::uint32_t bestIdx = kReadbackStagingMaxSlots;
    std::uint64_t bestCap = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t bestTick = 0u;
    for (std::uint32_t i = 0u; i < kReadbackStagingMaxSlots; ++i) {
      const auto& slot = slots_[i];
      if (!readbackStagingSlotCanReuse(slot.state, slot.capacityBytes, bucketBytes,
                                       slot.lastUsedSeq, completedSeq)) {
        continue;
      }
      if (bestIdx == kReadbackStagingMaxSlots || slot.capacityBytes < bestCap ||
          (slot.capacityBytes == bestCap && slot.lruTick >= bestTick)) {
        bestIdx = i;
        bestCap = slot.capacityBytes;
        bestTick = slot.lruTick;
      }
    }
    if (bestIdx < kReadbackStagingMaxSlots) {
      auto& slot = slots_[bestIdx];
      slot.state = ReadbackStagingSlotState::CheckedOut;
      slot.lruTick = ++lruClock_;
      ++stats_.hits;
      plan.kind = ReadbackStagingAcquireKind::ReuseSlot;
      plan.slotIndex = bestIdx;
      plan.bucketBytes = slot.capacityBytes;
      return plan;
    }

    // Pre-check whether evicting completed idle slots can satisfy the budget
    // before removing any warm idle slot (M2 / TLA+ ReadbackStagingBufferPool).
    if (!readbackStagingFitsBudget(liveSlotCount_, totalPooledBytes_, bucketBytes)) {
      std::uint32_t evictableSlots = 0u;
      std::uint64_t evictableBytes = 0u;
      for (std::uint32_t i = 0u; i < kReadbackStagingMaxSlots; ++i) {
        const auto& slot = slots_[i];
        if (!readbackStagingCanEvictSlot(slot.state, slot.lastUsedSeq, completedSeq)) {
          continue;
        }
        ++evictableSlots;
        evictableBytes += slot.capacityBytes;
      }
      if (evictableSlots > liveSlotCount_ || evictableBytes > totalPooledBytes_ ||
          !readbackStagingFitsBudget(liveSlotCount_ - evictableSlots,
                                     totalPooledBytes_ - evictableBytes, bucketBytes)) {
        ++stats_.transientFallbacks;
        return plan;
      }
    }

    // Evict oldest completed idle slots until the requested bucket fits within
    // both slot-count and total-byte caps.
    while (!readbackStagingFitsBudget(liveSlotCount_, totalPooledBytes_, bucketBytes)) {
      std::uint32_t victimIdx = kReadbackStagingMaxSlots;
      std::uint64_t victimTick = std::numeric_limits<std::uint64_t>::max();
      for (std::uint32_t i = 0u; i < kReadbackStagingMaxSlots; ++i) {
        const auto& slot = slots_[i];
        if (!readbackStagingCanEvictSlot(slot.state, slot.lastUsedSeq, completedSeq)) {
          continue;
        }
        if (victimIdx == kReadbackStagingMaxSlots || slot.lruTick < victimTick) {
          victimIdx = i;
          victimTick = slot.lruTick;
        }
      }
      if (victimIdx >= kReadbackStagingMaxSlots) {
        break;
      }
      auto& victim = slots_[victimIdx];
      totalPooledBytes_ -= victim.capacityBytes;
      --liveSlotCount_;
      victim = {};
      ++stats_.evictions;
      plan.evictedSlots.push(victimIdx);
    }

    if (readbackStagingFitsBudget(liveSlotCount_, totalPooledBytes_, bucketBytes)) {
      for (std::uint32_t i = 0u; i < kReadbackStagingMaxSlots; ++i) {
        if (slots_[i].state != ReadbackStagingSlotState::Empty) {
          continue;
        }
        slots_[i] = SlotMeta{
            .state = ReadbackStagingSlotState::CheckedOut,
            .capacityBytes = bucketBytes,
            .lastUsedSeq = 0u,
            .lruTick = ++lruClock_,
        };
        ++liveSlotCount_;
        totalPooledBytes_ += bucketBytes;
        ++stats_.misses;
        plan.kind = ReadbackStagingAcquireKind::AllocateSlot;
        plan.slotIndex = i;
        plan.bucketBytes = bucketBytes;
        return plan;
      }
    }

    ++stats_.transientFallbacks;
    return plan;
  }

  constexpr void abortAllocation(std::uint32_t slotIndex) noexcept {
    if (slotIndex >= kReadbackStagingMaxSlots) return;
    auto& slot = slots_[slotIndex];
    if (slot.state != ReadbackStagingSlotState::CheckedOut) return;
    totalPooledBytes_ -= slot.capacityBytes;
    --liveSlotCount_;
    slot = {};
  }

  constexpr void release(std::uint32_t slotIndex, std::uint64_t submittedSeq,
                         bool gpuCompleted) noexcept {
    if (slotIndex >= kReadbackStagingMaxSlots) return;
    auto& slot = slots_[slotIndex];
    if (slot.state != ReadbackStagingSlotState::CheckedOut) return;
    slot.state = readbackStagingReleaseNextState(submittedSeq, gpuCompleted);
    if (submittedSeq > slot.lastUsedSeq) {
      slot.lastUsedSeq = submittedSeq;
    }
    slot.lruTick = ++lruClock_;
  }

  [[nodiscard]] constexpr bool hasRetired() const noexcept {
    for (const auto& slot : slots_) {
      if (slot.state == ReadbackStagingSlotState::Retired) {
        return true;
      }
    }
    return false;
  }

  constexpr void purgeAll(SlotIndexList& outOccupied) noexcept {
    for (std::uint32_t i = 0u; i < kReadbackStagingMaxSlots; ++i) {
      if (slots_[i].state != ReadbackStagingSlotState::Empty) {
        outOccupied.push(i);
        slots_[i] = {};
      }
    }
    liveSlotCount_ = 0u;
    totalPooledBytes_ = 0u;
  }

  [[nodiscard]] constexpr ReadbackStagingPoolStats stats() const noexcept {
    ReadbackStagingPoolStats out = stats_;
    out.liveSlots = liveSlotCount_;
    out.liveBytes = totalPooledBytes_;
    return out;
  }

  [[nodiscard]] constexpr ReadbackStagingSlotState slotState(
      std::uint32_t slotIndex) const noexcept {
    return slotIndex < kReadbackStagingMaxSlots ? slots_[slotIndex].state
                                                : ReadbackStagingSlotState::Empty;
  }

private:
  struct SlotMeta {
    ReadbackStagingSlotState state = ReadbackStagingSlotState::Empty;
    std::uint64_t capacityBytes = 0u;
    std::uint64_t lastUsedSeq = 0u;
    std::uint64_t lruTick = 0u;
  };

  std::array<SlotMeta, kReadbackStagingMaxSlots> slots_{};
  std::uint64_t lruClock_ = 0u;
  std::uint64_t totalPooledBytes_ = 0u;
  std::uint32_t liveSlotCount_ = 0u;
  ReadbackStagingPoolStats stats_{};
};

}  // namespace dxmt9::resources
