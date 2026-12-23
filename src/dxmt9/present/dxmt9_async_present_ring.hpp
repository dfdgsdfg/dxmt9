#pragma once

// @formal-binding: domain=present lean=Dxmt9Semantics.TexturePolicyPresentSemantics tla=formal/tla/present/AsyncLatestFrameRing.tla
// Pure C++23 HedgehogWSI-inspired decoupled latest-completed-frame ring state
// with opt-in PrevAnchor pinning and closed-loop low-latency VSync JIT / EMA /
// half-refresh frame pacer (R-BACK-6.17..6.20, F-BACK-6.1..6.5). Zero Metal /
// Objective-C includes so native CPU tests can exercise every state transition
// and invariant directly.
//
// Synchronization note: explicitly bounded mutex + condition variable (not
// formally wait-free). All GPU callbacks hold std::shared_ptr to this object
// so teardown/destruction races cannot dangle.

#include "dxmt9/assert.hpp"
#include "dxmt9/thread_safety.hpp"
#include "config/runtime_config.hpp"
#include "pipeline/generated/dxmt9_pipeline_policy_tables.generated.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>

namespace dxmt9 {

inline std::uint32_t safeRefreshHzU32(double refreshHz) noexcept {
  if (refreshHz >= 24.0 && refreshHz <= 480.0) {
    return static_cast<std::uint32_t>(std::lround(refreshHz));
  }
  return 60u;
}

struct DualTickCadenceNs {
  std::uint64_t interpolatedPresentNs = 0u;
  std::uint64_t realPresentNs = 0u;
  std::uint64_t displayPeriodNs = 0u;
};

// Computes monotone dual-tick target timestamps `[F_{n-0.5}, F_n]` backed by
// Lean-proved `halfRefreshDisplayPeriodNs` and `dualTickRealPresentNs`
// (R-BACK-6.20, F-BACK-6.4).
inline DualTickCadenceNs resolveDualTickCadenceNs(std::uint64_t anchorReadyNs, double refreshHz,
                                                  std::uint64_t gpuFgEstimateNs) noexcept {
  const std::uint64_t displayPeriodNs =
      pipeline::generated::halfRefreshDisplayPeriodNs(safeRefreshHzU32(refreshHz));
  return DualTickCadenceNs{
      .interpolatedPresentNs = anchorReadyNs + gpuFgEstimateNs,
      .realPresentNs = pipeline::generated::dualTickRealPresentNs(anchorReadyNs, displayPeriodNs,
                                                                  gpuFgEstimateNs),
      .displayPeriodNs = displayPeriodNs,
  };
}

class AsyncLatestFrameRingState {
public:
  static constexpr std::size_t kSlotCount = 5u;
  static constexpr std::size_t kInvalidSlot = static_cast<std::size_t>(-1);

  enum class SlotState : std::uint8_t {
    Free = 0,
    Acquired = 1,
    Submitted = 2,
    ReadyLatest = 3,
    Presenting = 4,
    PrevAnchor = 5,
  };

  struct ClaimedFramePair {
    std::size_t readySlot = kInvalidSlot;
    std::uint64_t readySerial = 0u;
    std::uint64_t readyGen = 0u;
    std::size_t prevAnchorSlot = kInvalidSlot;
    std::uint64_t prevAnchorSerial = 0u;
  };

  void setAnchorPinningEnabled(bool enabled) noexcept {
    std::lock_guard lock(mutex_);
    if (anchorPinningEnabled_ == enabled) {
      return;
    }
    anchorPinningEnabled_ = enabled;
    if (!enabled && prevAnchorSlot_ != kInvalidSlot) {
      DXMT9_ASSERT(prevAnchorSlot_ != presentingSlot_ && "NoRecycleWhileAnchor");
      DXMT9_ASSERT(prevAnchorSlot_ != readySlot_ && "AnchorDistinctFromReady");
      slots_[prevAnchorSlot_].state = SlotState::Free;
      prevAnchorSlot_ = kInvalidSlot;
      cv_.notify_all();
    }
  }

  bool anchorPinningEnabled() const noexcept {
    std::lock_guard lock(mutex_);
    return anchorPinningEnabled_;
  }

  bool hasPrevAnchor() const noexcept {
    std::lock_guard lock(mutex_);
    return prevAnchorSlot_ != kInvalidSlot;
  }

  std::uint64_t anchorPromotionCount() const noexcept {
    std::lock_guard lock(mutex_);
    return anchorPromotionCount_;
  }

  // Acquires a free slot for producer rendering. Returns std::nullopt when all
  // slots are busy so the producer skips encoding cleanly instead of stalling.
  std::optional<std::size_t> acquireFreeSlot(std::uint64_t& outSerial,
                                             std::uint64_t& outGen) noexcept {
    std::lock_guard lock(mutex_);
    if (stopped_) {
      return std::nullopt;
    }
    for (std::size_t i = 0u; i < kSlotCount; ++i) {
      if (slots_[i].state == SlotState::Free) {
        DXMT9_ASSERT(i != prevAnchorSlot_ && "NoRecycleWhileAnchor");
        const std::uint64_t serial = nextSerial_++;
        slots_[i].state = SlotState::Acquired;
        slots_[i].serial = serial;
        slots_[i].generation = currentGen_;
        outSerial = serial;
        outGen = currentGen_;
        return i;
      }
    }
    ++skippedBusyCount_;
    return std::nullopt;
  }

  void markSubmitted(std::size_t slot) noexcept {
    std::lock_guard lock(mutex_);
    if (slot >= kSlotCount || slots_[slot].state != SlotState::Acquired) {
      return;
    }
    slots_[slot].state = SlotState::Submitted;
  }

  void cancelAcquired(std::size_t slot) noexcept {
    std::lock_guard lock(mutex_);
    if (slot >= kSlotCount || slots_[slot].state != SlotState::Acquired) {
      return;
    }
    DXMT9_ASSERT(slot != presentingSlot_ && "NoRecycleWhilePresenting");
    DXMT9_ASSERT(slot != prevAnchorSlot_ && "NoRecycleWhileAnchor");
    slots_[slot].state = SlotState::Free;
    cv_.notify_all();
  }

  // Called from MTL4CommitFeedback completion (or synchronous failure).
  // Enforces strictly monotone latestPublishedSerial_ (TLC-caught invariant:
  // late completion of an older frame must never overwrite even an empty
  // readySlot_ after a newer frame has already latched).
  void completeSubmitted(std::size_t slot, std::uint64_t serial, std::uint64_t gen,
                         bool ok) noexcept {
    std::lock_guard lock(mutex_);
    if (slot >= kSlotCount || slots_[slot].state != SlotState::Submitted ||
        slots_[slot].serial != serial || slots_[slot].generation != gen) {
      return;
    }
    DXMT9_ASSERT(slot != presentingSlot_ && "NoRecycleWhilePresenting");
    DXMT9_ASSERT(slot != prevAnchorSlot_ && "NoRecycleWhileAnchor");
    if (!ok || stopped_ || gen != currentGen_ || serial <= latestPublishedSerial_) {
      slots_[slot].state = SlotState::Free;
      cv_.notify_all();
      return;
    }
    if (readySlot_ != kInvalidSlot) {
      DXMT9_ASSERT(readySlot_ != presentingSlot_ && "NoRecycleWhilePresenting");
      DXMT9_ASSERT(readySlot_ != prevAnchorSlot_ && "NoRecycleWhileAnchor");
      DXMT9_ASSERT(slots_[readySlot_].state == SlotState::ReadyLatest && "SingleReadySlot");
      slots_[readySlot_].state = SlotState::Free;
      ++supersededCount_;
    }
    slots_[slot].state = SlotState::ReadyLatest;
    readySlot_ = slot;
    latestPublishedSerial_ = serial;
    DXMT9_ASSERT(slots_[readySlot_].serial >= latestPublishedSerial_ && "LatestSerialMonotone");
    cv_.notify_all();
  }

  // Blocks presenter thread until a ready frame is available while no prior
  // frame is still presenting, or stop is set.
  bool waitUntilReadyOrStop() noexcept {
    ScopedUniqueLock lock(mutex_);
    cv_.wait(lock.native(), [this]() DXMT9_REQUIRES(mutex_) {
      return stopped_ || (presentingSlot_ == kInvalidSlot && readySlot_ != kInvalidSlot);
    });
    return !stopped_ && presentingSlot_ == kInvalidSlot && readySlot_ != kInvalidSlot;
  }

  // Post-nextDrawable late-latch: atomically claims the freshest completed slot
  // matching the active generation (ReadyLatest -> Presenting) and pairs it
  // with any valid same-generation PrevAnchor slot whose serial precedes it.
  std::optional<ClaimedFramePair> claimFreshestReadyWithAnchor() noexcept {
    std::lock_guard lock(mutex_);
    DXMT9_ASSERT(presentingSlot_ == kInvalidSlot && "SinglePresentingSlot");
    if (stopped_ || readySlot_ == kInvalidSlot || presentingSlot_ != kInvalidSlot) {
      return std::nullopt;
    }
    const std::size_t slot = readySlot_;
    readySlot_ = kInvalidSlot;
    if (slots_[slot].generation != currentGen_) {
      slots_[slot].state = SlotState::Free;
      cv_.notify_all();
      return std::nullopt;
    }
    slots_[slot].state = SlotState::Presenting;
    presentingSlot_ = slot;

    ClaimedFramePair pair{
        .readySlot = slot,
        .readySerial = slots_[slot].serial,
        .readyGen = slots_[slot].generation,
    };
    if (anchorPinningEnabled_ && prevAnchorSlot_ != kInvalidSlot) {
      if (slots_[prevAnchorSlot_].generation != currentGen_ ||
          slots_[prevAnchorSlot_].serial >= slots_[slot].serial) {
        slots_[prevAnchorSlot_].state = SlotState::Free;
        prevAnchorSlot_ = kInvalidSlot;
      } else {
        DXMT9_ASSERT(prevAnchorSlot_ != presentingSlot_ && "AnchorDistinctFromPresenting");
        pair.prevAnchorSlot = prevAnchorSlot_;
        pair.prevAnchorSerial = slots_[prevAnchorSlot_].serial;
      }
    }
    return pair;
  }

  // Post-nextDrawable late-latch: claims the freshest completed slot matching
  // the active generation, transitioning ReadyLatest -> Presenting.
  std::optional<std::size_t> claimFreshestReady(std::uint64_t& outSerial,
                                                std::uint64_t& outGen) noexcept {
    const auto pair = claimFreshestReadyWithAnchor();
    if (!pair) {
      return std::nullopt;
    }
    outSerial = pair->readySerial;
    outGen = pair->readyGen;
    return pair->readySlot;
  }

  void finishPresenting(std::size_t slot, bool promoteToAnchor = false) noexcept {
    std::lock_guard lock(mutex_);
    if (slot >= kSlotCount || slots_[slot].state != SlotState::Presenting) {
      return;
    }
    DXMT9_ASSERT(presentingSlot_ == slot && "SinglePresentingSlot");
    if (anchorPinningEnabled_ && promoteToAnchor && !stopped_ &&
        slots_[slot].generation == currentGen_) {
      if (prevAnchorSlot_ != kInvalidSlot) {
        DXMT9_ASSERT(prevAnchorSlot_ != slot && "NoRecycleWhileAnchor");
        slots_[prevAnchorSlot_].state = SlotState::Free;
      }
      slots_[slot].state = SlotState::PrevAnchor;
      prevAnchorSlot_ = slot;
      ++anchorPromotionCount_;
    } else {
      slots_[slot].state = SlotState::Free;
    }
    presentingSlot_ = kInvalidSlot;
    ++presentedCount_;
    cv_.notify_all();
  }

  void bumpGenerationAndRetireReady() noexcept {
    std::lock_guard lock(mutex_);
    ++currentGen_;
    if (readySlot_ != kInvalidSlot) {
      DXMT9_ASSERT(readySlot_ != presentingSlot_ && "NoRecycleWhilePresenting");
      slots_[readySlot_].state = SlotState::Free;
      readySlot_ = kInvalidSlot;
      ++supersededCount_;
    }
    if (prevAnchorSlot_ != kInvalidSlot) {
      DXMT9_ASSERT(prevAnchorSlot_ != presentingSlot_ && "NoRecycleWhileAnchor");
      slots_[prevAnchorSlot_].state = SlotState::Free;
      prevAnchorSlot_ = kInvalidSlot;
    }
    cv_.notify_all();
  }

  // Waits for any in-flight Presenting slot to complete (bounded timeout).
  bool waitIdleForBarrier(std::chrono::milliseconds timeout = std::chrono::milliseconds(500)) {
    ScopedUniqueLock lock(mutex_);
    return cv_.wait_for(lock.native(), timeout,
                        [this]() DXMT9_REQUIRES(mutex_) { return presentingSlot_ == kInvalidSlot; });
  }

  void requestStop() noexcept {
    std::lock_guard lock(mutex_);
    stopped_ = true;
    if (readySlot_ != kInvalidSlot) {
      slots_[readySlot_].state = SlotState::Free;
      readySlot_ = kInvalidSlot;
    }
    if (prevAnchorSlot_ != kInvalidSlot) {
      slots_[prevAnchorSlot_].state = SlotState::Free;
      prevAnchorSlot_ = kInvalidSlot;
    }
    cv_.notify_all();
  }

  void clearStop() noexcept {
    std::lock_guard lock(mutex_);
    stopped_ = false;
  }

  std::uint64_t generation() const noexcept {
    std::lock_guard lock(mutex_);
    return currentGen_;
  }
  std::uint64_t supersededCount() const noexcept {
    std::lock_guard lock(mutex_);
    return supersededCount_;
  }
  std::uint64_t skippedBusyCount() const noexcept {
    std::lock_guard lock(mutex_);
    return skippedBusyCount_;
  }
  std::uint64_t presentedCount() const noexcept {
    std::lock_guard lock(mutex_);
    return presentedCount_;
  }
  std::uint64_t latestPublishedSerial() const noexcept {
    std::lock_guard lock(mutex_);
    return latestPublishedSerial_;
  }

private:
  struct Slot {
    SlotState state = SlotState::Free;
    std::uint64_t serial = 0u;
    std::uint64_t generation = 1u;
  };

  mutable std::mutex mutex_{};
  std::condition_variable cv_{};
  std::array<Slot, kSlotCount> slots_ DXMT9_GUARDED_BY(mutex_){};
  std::size_t readySlot_ DXMT9_GUARDED_BY(mutex_) = kInvalidSlot;
  std::size_t presentingSlot_ DXMT9_GUARDED_BY(mutex_) = kInvalidSlot;
  std::size_t prevAnchorSlot_ DXMT9_GUARDED_BY(mutex_) = kInvalidSlot;
  std::uint64_t nextSerial_ DXMT9_GUARDED_BY(mutex_) = 1u;
  std::uint64_t latestPublishedSerial_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::uint64_t currentGen_ DXMT9_GUARDED_BY(mutex_) = 1u;
  bool stopped_ DXMT9_GUARDED_BY(mutex_) = false;
  bool anchorPinningEnabled_ DXMT9_GUARDED_BY(mutex_) = false;
  std::uint64_t supersededCount_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::uint64_t skippedBusyCount_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::uint64_t presentedCount_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::uint64_t anchorPromotionCount_ DXMT9_GUARDED_BY(mutex_) = 0u;
};

// Pure C++23 closed-loop low-latency frame pacer backed by Lean-proved
// `pipeline::generated::stepJitPacerDelayNs` and half-refresh lock helpers
// (R-BACK-6.18, R-BACK-6.20, F-BACK-6.1, F-BACK-6.4).
class LowLatencyFramePacer {
public:
  static constexpr std::uint64_t kTargetBlockWaitNs = 2'000'000ull;       // 2.00 ms
  static constexpr std::uint64_t kIncreaseThreshNs = 2'250'000ull;        // 2.25 ms
  static constexpr std::uint64_t kLowGuardNs = 1'200'000ull;              // 1.20 ms
  static constexpr std::uint64_t kMaxStepUpNs = 1'500'000ull;             // 1.50 ms
  static constexpr std::uint64_t kMaxDelayNs = 15'000'000ull;             // 15.00 ms
  static constexpr std::uint64_t kHalfRefreshMaxDelayNs = 33'333'333ull;  // 33.33 ms

  void configure(util::LowLatencyPacerMode mode) noexcept {
    if (mode_ != mode) {
      mode_ = mode;
      reset();
    }
  }

  util::LowLatencyPacerMode mode() const noexcept { return mode_; }

  void configureHalfRefreshLock(bool enabled, double refreshHz) noexcept {
    const std::uint32_t safeHz = safeRefreshHzU32(refreshHz);
    const std::uint64_t dispNs = pipeline::generated::halfRefreshDisplayPeriodNs(safeHz);
    const std::uint64_t prodNs = pipeline::generated::halfRefreshProducerPeriodNs(safeHz);
    if (halfRefreshLocked_ != enabled || halfRefreshDisplayPeriodNs_ != dispNs ||
        halfRefreshProducerPeriodNs_ != prodNs) {
      halfRefreshLocked_ = enabled;
      halfRefreshDisplayPeriodNs_ = dispNs;
      halfRefreshProducerPeriodNs_ = prodNs;
      reset();
    }
  }

  bool halfRefreshLocked() const noexcept { return halfRefreshLocked_; }
  std::uint64_t halfRefreshDisplayPeriodNs() const noexcept { return halfRefreshDisplayPeriodNs_; }
  std::uint64_t halfRefreshProducerPeriodNs() const noexcept {
    return halfRefreshProducerPeriodNs_;
  }

  void reset() noexcept {
    currentDelayNs_ = 0u;
    emaGpuNs_ = 0.0;
    emaCpuBuildNs_ = 0.0;
  }

  void observeFrame(std::uint64_t acquireWaitNs, std::uint64_t submitBlockNs,
                    std::uint64_t cpuBuildNs, std::uint64_t gpuExecNs, bool isFifo, bool dropped,
                    std::uint64_t frameElapsedNs = 0u) noexcept {
    if (mode_ == util::LowLatencyPacerMode::Off) {
      currentDelayNs_ = 0u;
      return;
    }
    if (mode_ == util::LowLatencyPacerMode::VsyncJit) {
      const std::uint64_t observed = std::max(acquireWaitNs, submitBlockNs);
      currentDelayNs_ = pipeline::generated::stepJitPacerDelayNs(
          currentDelayNs_, observed, kTargetBlockWaitNs, kIncreaseThreshNs, kLowGuardNs,
          kMaxStepUpNs, kMaxDelayNs, isFifo, dropped, /*resetFlag=*/false);
    } else {
      // EMA mode: pace CPU submission ahead of GPU completion.
      if (dropped) {
        reset();
        return;
      }
      constexpr double kAlpha = 0.15;
      if (gpuExecNs > 0u) {
        emaGpuNs_ = emaGpuNs_ == 0.0
                        ? static_cast<double>(gpuExecNs)
                        : emaGpuNs_ * (1.0 - kAlpha) + static_cast<double>(gpuExecNs) * kAlpha;
      }
      if (cpuBuildNs > 0u) {
        emaCpuBuildNs_ = emaCpuBuildNs_ == 0.0 ? static_cast<double>(cpuBuildNs)
                                               : emaCpuBuildNs_ * (1.0 - kAlpha) +
                                                     static_cast<double>(cpuBuildNs) * kAlpha;
      }
      if (emaGpuNs_ > emaCpuBuildNs_) {
        const auto raw = static_cast<std::uint64_t>(emaGpuNs_ - emaCpuBuildNs_);
        currentDelayNs_ = std::min(raw, kMaxDelayNs);
      } else {
        currentDelayNs_ = 0u;
      }
    }

    if (halfRefreshLocked_) {
      const std::uint64_t capNs = std::min(halfRefreshProducerPeriodNs_, kHalfRefreshMaxDelayNs);
      currentDelayNs_ = pipeline::generated::computeHalfRefreshPacerDelayNs(
          currentDelayNs_, frameElapsedNs, halfRefreshProducerPeriodNs_, capNs, dropped,
          /*resetFlag=*/false);
    }
  }

  std::uint64_t recommendedDelayNs() const noexcept {
    return mode_ == util::LowLatencyPacerMode::Off ? 0u : currentDelayNs_;
  }

private:
  util::LowLatencyPacerMode mode_ = util::LowLatencyPacerMode::Off;
  bool halfRefreshLocked_ = false;
  std::uint64_t halfRefreshDisplayPeriodNs_ = 0u;
  std::uint64_t halfRefreshProducerPeriodNs_ = 0u;
  std::uint64_t currentDelayNs_ = 0u;
  double emaGpuNs_ = 0.0;
  double emaCpuBuildNs_ = 0.0;
};

}  // namespace dxmt9
