#pragma once

// @formal-binding: domain=rings lean=Dxmt9Rings.CommandRing tla=formal/tla/rings/SharedCommandRingDoorbell.tla
// @formal-binding: domain=queries lean=Dxmt9Query.ReplayReceipt tla=formal/tla/queries/ZeroWorkEventElision.tla

#include "metal_base/generated/dxmt9_state_tables.generated.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace dxmt9::direct_wire {

inline constexpr std::uint32_t kDeferredCbMaxChunks = 64u;
inline constexpr std::uint32_t kDeferredCbMaxPasses = 64u;
inline constexpr std::uint32_t kDeferredCbEarlyKickPasses = 12u;
inline constexpr std::uint32_t kDeferredCbMaxInPassQueries = 256u;
inline constexpr std::uint32_t kDeferredCbOrphanTimeoutMs = 3u;
inline constexpr std::uint32_t kDeferredCbClosedPassTimeoutMs = 16u;
inline constexpr std::uint32_t kDeferredCbOpenPassTimeoutMs = 48u;

enum class DeferredCbPostChunkAction : std::uint8_t {
  KeepOpen = 0u,
  FlushQueryCap = 1u,
  FlushEarlyKick = 2u,
};

[[nodiscard]] constexpr std::uint32_t deferredCbWaitTimeoutMs(bool hasDeferredChunk,
                                                              bool hasOpenRenderPass) noexcept {
  return convert::generated::deferredCbWaitTimeoutMs(hasDeferredChunk, hasOpenRenderPass);
}

[[nodiscard]] constexpr DeferredCbPostChunkAction classifyDeferredCbPostChunkAction(
    bool passOpen, std::uint32_t passesInOpenCb, std::uint32_t inPassQueriesInOpenCb,
    bool hasNextWireChunkReady, bool hasInFlightGpuPresents) noexcept {
  return static_cast<DeferredCbPostChunkAction>(
      convert::generated::classifyDeferredCbPostChunkActionCode(
          passOpen, passesInOpenCb, inPassQueriesInOpenCb, hasNextWireChunkReady,
          hasInFlightGpuPresents));
}

[[nodiscard]] constexpr bool canElideZeroWorkTailCb(
    bool isTail, bool hasPresent, bool stagedPresentPending, bool renderPassOpen,
    bool activeCbHasEncodedWork, bool hasPendingCommitBatch, bool hasDeferredResources,
    bool hasPendingInitializerUploads, bool hasInFlightOrphanBlit,
    bool hasPendingRingSpans) noexcept {
  return convert::generated::canElideZeroWorkTailCb(
      isTail, hasPresent, stagedPresentPending, renderPassOpen, activeCbHasEncodedWork,
      hasPendingCommitBatch, hasDeferredResources, hasPendingInitializerUploads,
      hasInFlightOrphanBlit, hasPendingRingSpans);
}

using ZeroWorkWaterlineStep = convert::generated::ZeroWorkWaterlineStep;

[[nodiscard]] constexpr ZeroWorkWaterlineStep resolveZeroWorkWaterlineStep(
    std::uint64_t completedSeq, std::uint64_t depSeq, std::uint64_t targetSeq,
    bool terminalFailed) noexcept {
  return convert::generated::resolveZeroWorkWaterlineStep(completedSeq, depSeq, targetSeq,
                                                          terminalFailed);
}

[[nodiscard]] constexpr std::uint32_t stepSpinMissStreak(std::uint32_t missStreak,
                                                         bool hit) noexcept {
  return convert::generated::stepSpinMissStreak(missStreak, hit);
}

[[nodiscard]] constexpr std::uint32_t sharedRingSpinWindowUs(std::uint32_t missStreak) noexcept {
  return convert::generated::sharedRingSpinWindowUs(missStreak);
}

// Fixed-capacity FIFO tracking elided zero-work tail chunks waiting for the
// preceding real GPU command buffer (`depSeq`) to complete successfully.
class ZeroWorkPiggybackQueue {
public:
  static constexpr std::size_t kCapacity = 64u;

  struct Entry {
    std::uint64_t depSeq = 0u;
    std::uint64_t targetSeq = 0u;
  };

  [[nodiscard]] bool canEnqueue(std::uint64_t depSeq, std::uint64_t targetSeq) const noexcept {
    if (targetSeq == 0u) return false;
    if (count_ > 0u) {
      const std::size_t backIdx = (head_ + count_ - 1u) % kCapacity;
      if (depSeq <= entries_[backIdx].depSeq) {
        return true;
      }
    }
    return count_ < kCapacity;
  }

  [[nodiscard]] bool tryEnqueue(std::uint64_t depSeq, std::uint64_t targetSeq) noexcept {
    if (targetSeq == 0u) return false;
    if (count_ > 0u) {
      const std::size_t backIdx = (head_ + count_ - 1u) % kCapacity;
      if (depSeq <= entries_[backIdx].depSeq) {
        entries_[backIdx].targetSeq = std::max(entries_[backIdx].targetSeq, targetSeq);
        return true;
      }
    }
    if (count_ >= kCapacity) return false;
    const std::size_t tailIdx = (head_ + count_) % kCapacity;
    entries_[tailIdx] = Entry{depSeq, targetSeq};
    ++count_;
    return true;
  }

  [[nodiscard]] std::uint64_t drainEligible(std::uint64_t completedSeq,
                                            bool terminalFailed) noexcept {
    if (terminalFailed) {
      clear();
      return completedSeq;
    }
    std::uint64_t best = completedSeq;
    while (count_ > 0u) {
      const Entry front = entries_[head_];
      const auto step = resolveZeroWorkWaterlineStep(best, front.depSeq, front.targetSeq, false);
      if (!step.canAdvanceNow) break;
      best = step.nextCompletedSeq;
      head_ = (head_ + 1u) % kCapacity;
      --count_;
    }
    return best;
  }

  void clear() noexcept {
    head_ = 0u;
    count_ = 0u;
  }

  [[nodiscard]] bool empty() const noexcept { return count_ == 0u; }
  [[nodiscard]] std::size_t size() const noexcept { return count_; }

private:
  std::array<Entry, kCapacity> entries_{};
  std::size_t head_ = 0u;
  std::size_t count_ = 0u;
};

}  // namespace dxmt9::direct_wire
