#pragma once

// @formal-binding: domain=present lean=Dxmt9Semantics.TexturePolicyPresentSemantics tla=formal/tla/present/AsyncLatestFrameRing.tla
// Pure C++23 HedgehogWSI-inspired decoupled latest-completed-frame ring state
// and closed-loop low-latency VSync JIT / EMA frame pacer (R-BACK-6.17..6.18,
// F-BACK-6.1..6.3). Zero Metal / Objective-C includes so native CPU tests can
// exercise every state transition and invariant directly.
//
// Synchronization note: explicitly bounded mutex + condition variable (not
// formally wait-free). All GPU callbacks hold std::shared_ptr to this object
// so teardown/destruction races cannot dangle.

#include "dxmt9/assert.hpp"
#include "config/runtime_config.hpp"
#include "pipeline/generated/dxmt9_pipeline_policy_tables.generated.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>

namespace dxmt9 {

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
  };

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
    if (!ok || stopped_ || gen != currentGen_ || serial <= latestPublishedSerial_) {
      slots_[slot].state = SlotState::Free;
      cv_.notify_all();
      return;
    }
    if (readySlot_ != kInvalidSlot) {
      DXMT9_ASSERT(readySlot_ != presentingSlot_ && "NoRecycleWhilePresenting");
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

  // Blocks presenter thread until a ready frame is available or stop is set.
  bool waitUntilReadyOrStop() noexcept {
    std::unique_lock lock(mutex_);
    cv_.wait(lock, [this] { return stopped_ || readySlot_ != kInvalidSlot; });
    return !stopped_ && readySlot_ != kInvalidSlot;
  }

  // Post-nextDrawable late-latch: claims the freshest completed slot matching
  // the active generation, transitioning ReadyLatest -> Presenting.
  std::optional<std::size_t> claimFreshestReady(std::uint64_t& outSerial,
                                                std::uint64_t& outGen) noexcept {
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
    outSerial = slots_[slot].serial;
    outGen = slots_[slot].generation;
    return slot;
  }

  void finishPresenting(std::size_t slot) noexcept {
    std::lock_guard lock(mutex_);
    if (slot >= kSlotCount || slots_[slot].state != SlotState::Presenting) {
      return;
    }
    DXMT9_ASSERT(presentingSlot_ == slot && "SinglePresentingSlot");
    slots_[slot].state = SlotState::Free;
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
    cv_.notify_all();
  }

  // Waits for any in-flight Presenting slot to complete (bounded timeout).
  bool waitIdleForBarrier(std::chrono::milliseconds timeout = std::chrono::milliseconds(500)) {
    std::unique_lock lock(mutex_);
    return cv_.wait_for(lock, timeout, [this] { return presentingSlot_ == kInvalidSlot; });
  }

  void requestStop() noexcept {
    std::lock_guard lock(mutex_);
    stopped_ = true;
    if (readySlot_ != kInvalidSlot) {
      slots_[readySlot_].state = SlotState::Free;
      readySlot_ = kInvalidSlot;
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
  std::array<Slot, kSlotCount> slots_{};
  std::size_t readySlot_ = kInvalidSlot;
  std::size_t presentingSlot_ = kInvalidSlot;
  std::uint64_t nextSerial_ = 1u;
  std::uint64_t latestPublishedSerial_ = 0u;
  std::uint64_t currentGen_ = 1u;
  bool stopped_ = false;
  std::uint64_t supersededCount_ = 0u;
  std::uint64_t skippedBusyCount_ = 0u;
  std::uint64_t presentedCount_ = 0u;
};

// Pure C++23 closed-loop low-latency frame pacer backed by Lean-proved
// `pipeline::generated::stepJitPacerDelayNs` (R-BACK-6.18, F-BACK-6.1).
class LowLatencyFramePacer {
public:
  static constexpr std::uint64_t kTargetBlockWaitNs = 2'000'000ull;  // 2.00 ms
  static constexpr std::uint64_t kIncreaseThreshNs = 2'250'000ull;   // 2.25 ms
  static constexpr std::uint64_t kLowGuardNs = 1'200'000ull;         // 1.20 ms
  static constexpr std::uint64_t kMaxStepUpNs = 1'500'000ull;        // 1.50 ms
  static constexpr std::uint64_t kMaxDelayNs = 15'000'000ull;        // 15.00 ms

  void configure(util::LowLatencyPacerMode mode) noexcept {
    if (mode_ != mode) {
      mode_ = mode;
      reset();
    }
  }

  util::LowLatencyPacerMode mode() const noexcept { return mode_; }

  void reset() noexcept {
    currentDelayNs_ = 0u;
    emaGpuNs_ = 0.0;
    emaCpuBuildNs_ = 0.0;
  }

  void observeFrame(std::uint64_t acquireWaitNs, std::uint64_t submitBlockNs,
                    std::uint64_t cpuBuildNs, std::uint64_t gpuExecNs, bool isFifo,
                    bool dropped) noexcept {
    if (mode_ == util::LowLatencyPacerMode::Off) {
      currentDelayNs_ = 0u;
      return;
    }
    if (mode_ == util::LowLatencyPacerMode::VsyncJit) {
      const std::uint64_t observed = std::max(acquireWaitNs, submitBlockNs);
      currentDelayNs_ = pipeline::generated::stepJitPacerDelayNs(
          currentDelayNs_, observed, kTargetBlockWaitNs, kIncreaseThreshNs, kLowGuardNs,
          kMaxStepUpNs, kMaxDelayNs, isFifo, dropped, /*resetFlag=*/false);
      return;
    }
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

  std::uint64_t recommendedDelayNs() const noexcept {
    return mode_ == util::LowLatencyPacerMode::Off ? 0u : currentDelayNs_;
  }

private:
  util::LowLatencyPacerMode mode_ = util::LowLatencyPacerMode::Off;
  std::uint64_t currentDelayNs_ = 0u;
  double emaGpuNs_ = 0.0;
  double emaCpuBuildNs_ = 0.0;
};

}  // namespace dxmt9
