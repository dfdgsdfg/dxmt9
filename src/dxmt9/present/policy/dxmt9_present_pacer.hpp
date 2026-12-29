#pragma once

// @formal-binding: domain=present lean=Dxmt9Semantics.TexturePolicyPresentSemantics
// Pure C++23 refresh-rate-agnostic timing & phase controllers extracted from
// dxmt9_present_policy.hpp and dxmt9_async_present_ring.hpp. Zero Metal /
// Objective-C includes so native CPU tests and Lean differential harnesses can
// exercise every timing invariant directly.

#include "dxmt9/thread_safety.hpp"
#include "config/runtime_config.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "present/policy/dxmt9_present_policy.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>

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

// Pure C++ ProMotion clock tick scheduler backed by Lean-proved
// `pipeline::generated::advanceClockTickNs`. Keeps presentation timestamps at
// least `leadMarginSec` ahead of `nowSec` and bounds backlog lag to at most
// `maxBacklogFrames` ticks.
class PresentClockScheduler {
public:
  void reset() noexcept {
    lastTickNs_ = 0u;
    lastPeriodNs_ = 0u;
    droppedBacklog_ = 0u;
  }

  double schedule(double nowSec, double clockHz, double leadMarginSec = 0.004,
                  std::uint32_t maxBacklogFrames = 3u) noexcept {
    if (clockHz < 24.0 || clockHz > 480.0 || nowSec <= 0.0) {
      return 0.0;
    }
    const std::uint64_t nowNs = static_cast<std::uint64_t>(nowSec * 1.0e9);
    const std::uint64_t periodNs = static_cast<std::uint64_t>(1.0e9 / clockHz);
    const std::uint64_t leadNs = static_cast<std::uint64_t>(std::max(0.0, leadMarginSec) * 1.0e9);
    if (lastPeriodNs_ != periodNs) {
      lastTickNs_ = 0u;
      lastPeriodNs_ = periodNs;
    }
    const std::uint64_t prev = lastTickNs_;
    const std::uint64_t nextNs = pipeline::generated::advanceClockTickNs(
        prev, nowNs, periodNs, leadNs, std::max(1u, maxBacklogFrames));
    if (prev != 0u && nextNs != prev + periodNs) {
      ++droppedBacklog_;
    }
    lastTickNs_ = nextNs;
    return static_cast<double>(nextNs) * 1.0e-9;
  }

  std::uint64_t occludedSleepTargetNs(std::uint64_t nowNs, double clockHz) const noexcept {
    if (clockHz < 24.0 || clockHz > 480.0) {
      return 0u;
    }
    const std::uint64_t periodNs = static_cast<std::uint64_t>(1.0e9 / clockHz);
    return nextFrameDeadlineNs(lastTickNs_, nowNs, periodNs);
  }

  std::uint64_t droppedBacklogCount() const noexcept { return droppedBacklog_; }

private:
  std::uint64_t lastTickNs_ = 0u;
  std::uint64_t lastPeriodNs_ = 0u;
  std::uint64_t droppedBacklog_ = 0u;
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
      // EMA mode: pace CPU ahead of GPU completion.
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

// Pure C++23 refresh-rate-agnostic CAMetalDrawable.presentedTime feedback-based
// deadline controller for the decoupled async presenter (60 / 120 ProMotion /
// 144 / 240+ Hz via single displayPeriodNs + observed presentedTime lock).
// All timestamps are in the CACurrentMediaTime() nanosecond domain.
class AsyncPresentDeadlineController {
public:
  struct Plan {
    std::uint64_t targetVsyncNs = 0u;
    std::uint64_t sleepNs = 0u;
  };

  struct PresentedObservation {
    std::uint64_t periodNs = 0u;
    std::uint64_t presentedDeltaNs = 0u;
    std::uint64_t blitNs = 0u;
    bool hadAnchor = false;
    bool missedDeadline = false;
  };

  void reset() noexcept {
    std::lock_guard lock(mutex_);
    effectivePeriodNs_ = nomPeriodNs_;
    lastPresentedNs_ = 0u;
    lastScheduledVsyncNs_ = 0u;
    emaBlitNs_ = 0u;
    lastBlitNs_ = 0u;
    leadNs_ = 0u;
  }

  void updateRefreshHz(double refreshHz) noexcept {
    const std::uint64_t nom =
        pipeline::generated::halfRefreshDisplayPeriodNs(safeRefreshHzU32(refreshHz));
    std::lock_guard lock(mutex_);
    if (nom != nomPeriodNs_) {
      nomPeriodNs_ = nom;
      effectivePeriodNs_ = nom;
      lastPresentedNs_ = 0u;
      lastScheduledVsyncNs_ = 0u;
      leadNs_ = 0u;
    }
  }

  Plan planNextPresent(std::uint64_t nowNs) const noexcept {
    std::lock_guard lock(mutex_);
    const std::uint64_t period = effectivePeriodNs_ > 0u ? effectivePeriodNs_ : nomPeriodNs_;
    const std::uint64_t lead =
        leadNs_ > 0u ? leadNs_
                     : pipeline::generated::stepAsyncPresentLeadNs(0u, emaBlitNs_, period, false);
    const std::uint64_t target = pipeline::generated::computeAsyncPresentTargetVsyncNs(
        nowNs, lastPresentedNs_, lastScheduledVsyncNs_, period);
    const std::uint64_t sleep =
        pipeline::generated::computeAsyncPresentSleepNs(nowNs, target, lead, period);
    return Plan{target, sleep};
  }

  void markCommitted(std::uint64_t targetVsyncNs) noexcept {
    std::lock_guard lock(mutex_);
    if (targetVsyncNs > lastScheduledVsyncNs_) {
      lastScheduledVsyncNs_ = targetVsyncNs;
    }
  }

  void observeBlitCompleted(std::uint64_t blitDurationNs) noexcept {
    std::lock_guard lock(mutex_);
    const std::uint64_t period = effectivePeriodNs_ > 0u ? effectivePeriodNs_ : nomPeriodNs_;
    const std::uint64_t clamped = std::min(blitDurationNs, period);
    lastBlitNs_ = clamped;
    emaBlitNs_ = emaBlitNs_ == 0u ? clamped : (emaBlitNs_ * 7u + clamped) / 8u;
    leadNs_ = pipeline::generated::stepAsyncPresentLeadNs(leadNs_, emaBlitNs_, period, false);
  }

  PresentedObservation observePresented(std::uint64_t presentedTimeNs,
                                        std::uint64_t targetVsyncNs) noexcept {
    PresentedObservation obs{};
    if (presentedTimeNs == 0u) {
      return obs;
    }
    std::lock_guard lock(mutex_);
    const bool hadAnchor = lastPresentedNs_ > 0u;
    const std::uint64_t presentedDeltaNs = (hadAnchor && presentedTimeNs > lastPresentedNs_)
                                               ? (presentedTimeNs - lastPresentedNs_)
                                               : 0u;
    if (presentedDeltaNs > 0u) {
      effectivePeriodNs_ = pipeline::generated::refineAsyncPresentPeriodNs(
          effectivePeriodNs_, nomPeriodNs_, presentedDeltaNs);
    }
    if (presentedTimeNs > lastPresentedNs_) {
      lastPresentedNs_ = presentedTimeNs;
    }
    const std::uint64_t period = effectivePeriodNs_ > 0u ? effectivePeriodNs_ : nomPeriodNs_;
    // WindowServer composited mode introduces a steady 1-vsync pipeline offset
    // (presentedTimeNs ~= targetVsyncNs + period with presentedDeltaNs ~= period).
    // Delegate deadline-miss detection to the Lean SSOT predicate so steady
    // composited cadence neither saturates leadNs_ nor emits false CompositorMiss
    // hitches, while genuine skipped-refresh slips still bump leadNs_ and classify.
    const bool missed = pipeline::generated::detectAsyncPresentDeadlineMiss(
        hadAnchor, presentedTimeNs, targetVsyncNs, presentedDeltaNs, period);
    if (missed) {
      ++missedDeadlineCount_;
    }
    leadNs_ = pipeline::generated::stepAsyncPresentLeadNs(leadNs_, emaBlitNs_, period, missed);
    obs.periodNs = period;
    obs.presentedDeltaNs = presentedDeltaNs;
    obs.blitNs = lastBlitNs_;
    obs.hadAnchor = hadAnchor;
    obs.missedDeadline = missed;
    return obs;
  }

  std::uint64_t effectivePeriodNs() const noexcept {
    std::lock_guard lock(mutex_);
    return effectivePeriodNs_;
  }
  std::uint64_t leadNs() const noexcept {
    std::lock_guard lock(mutex_);
    return leadNs_;
  }
  std::uint64_t missedDeadlineCount() const noexcept {
    std::lock_guard lock(mutex_);
    return missedDeadlineCount_;
  }
  std::uint64_t lastPresentedNs() const noexcept {
    std::lock_guard lock(mutex_);
    return lastPresentedNs_;
  }

private:
  mutable std::mutex mutex_{};
  std::uint64_t nomPeriodNs_ DXMT9_GUARDED_BY(mutex_) = 16'666'666ull;
  std::uint64_t effectivePeriodNs_ DXMT9_GUARDED_BY(mutex_) = 16'666'666ull;
  std::uint64_t lastPresentedNs_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::uint64_t lastScheduledVsyncNs_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::uint64_t emaBlitNs_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::uint64_t lastBlitNs_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::uint64_t leadNs_ DXMT9_GUARDED_BY(mutex_) = 0u;
  std::uint64_t missedDeadlineCount_ DXMT9_GUARDED_BY(mutex_) = 0u;
};

// Pure C++23 refresh-rate-agnostic Fast Sync below-refresh / hitch classifier
// (zero Metal/ObjC dependencies). Classifies only when presentedDeltaNs skips
// a refresh, frame arrival exceeds one period, deadline misses, or
// nextDrawable() returns nil.
enum class AsyncPresentHitchCause : std::uint8_t {
  None = 0,
  PsoCompile = 1,
  GpuBound = 2,
  CpuStarved = 3,
  CompositorMiss = 4,
  DrawableNil = 5,
};

inline constexpr const char* asyncPresentHitchCauseName(AsyncPresentHitchCause cause) noexcept {
  switch (cause) {
    case AsyncPresentHitchCause::None:
      return "none";
    case AsyncPresentHitchCause::PsoCompile:
      return "pso_compile";
    case AsyncPresentHitchCause::GpuBound:
      return "gpu_bound";
    case AsyncPresentHitchCause::CpuStarved:
      return "cpu_starved";
    case AsyncPresentHitchCause::CompositorMiss:
      return "compositor_miss";
    case AsyncPresentHitchCause::DrawableNil:
      return "drawable_nil";
  }
  return "none";
}

struct AsyncPresentHitchSample {
  std::uint64_t periodNs = 0u;
  std::uint64_t presentedDeltaNs = 0u;
  std::uint64_t waitReadyNs = 0u;
  std::uint64_t sleepNs = 0u;
  std::uint64_t gpuExecNs = 0u;
  std::uint64_t blitNs = 0u;
  std::uint64_t psoBuildDelta = 0u;
  bool missedDeadline = false;
  bool drawableNil = false;
};

[[nodiscard]] inline constexpr AsyncPresentHitchCause classifyAsyncPresentHitch(
    const AsyncPresentHitchSample& s) noexcept {
  if (s.drawableNil) {
    return AsyncPresentHitchCause::DrawableNil;
  }
  if (s.periodNs == 0u) {
    return AsyncPresentHitchCause::None;
  }
  const bool skippedRefresh =
      (s.presentedDeltaNs > 0u) && (s.presentedDeltaNs > (s.periodNs * 3u) / 2u);
  const bool slowArrival = (s.waitReadyNs >= s.periodNs);
  if (!skippedRefresh && !slowArrival && !s.missedDeadline) {
    return AsyncPresentHitchCause::None;
  }
  if (s.psoBuildDelta > 0u) {
    return AsyncPresentHitchCause::PsoCompile;
  }
  if (s.gpuExecNs >= s.periodNs) {
    return AsyncPresentHitchCause::GpuBound;
  }
  if (slowArrival || (skippedRefresh && s.sleepNs == 0u)) {
    return AsyncPresentHitchCause::CpuStarved;
  }
  return AsyncPresentHitchCause::CompositorMiss;
}

[[nodiscard]] inline constexpr std::uint64_t packHitchPairU32(std::uint64_t hi,
                                                              std::uint64_t lo) noexcept {
  const std::uint64_t cHi = hi > 0xFFFFFFFFull ? 0xFFFFFFFFull : hi;
  const std::uint64_t cLo = lo > 0xFFFFFFFFull ? 0xFFFFFFFFull : lo;
  return (cHi << 32u) | cLo;
}

[[nodiscard]] inline constexpr std::uint64_t packHitchWorkload(std::uint64_t draws,
                                                               std::uint64_t passes,
                                                               std::uint64_t psoBuilds) noexcept {
  const std::uint64_t cDraws = draws > 0xFFFFFFFFull ? 0xFFFFFFFFull : draws;
  const std::uint64_t cPasses = passes > 0xFFFFull ? 0xFFFFull : passes;
  const std::uint64_t cPso = psoBuilds > 0xFFFFull ? 0xFFFFull : psoBuilds;
  return (cDraws << 32u) | (cPasses << 16u) | cPso;
}

}  // namespace dxmt9
