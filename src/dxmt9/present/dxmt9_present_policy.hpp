#pragma once

// Pure C++ present frame-latency and boundary policy helpers extracted from
// dxmt9_presenter.hpp / dxmt9_command_queue.hpp so unit/PBT harnesses can
// exercise them without pulling Metal/Objective-C++ runtime headers.

#include "dxmt9/core_constants.hpp"
#include "dxmt9/core_snapshots.hpp"
#include "config/config.hpp"
#include "config/runtime_config.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace dxmt9 {

enum class BoundaryPolicy : uint32_t {
  Default = 0,   // wait on presentDequeuedSeqId_ — note dequeued before encode.
  AfterAcquire,  // DXMT9_PRESENT_BOUNDARY_AFTER_ACQUIRE — same wait, note after encode.
  Completion,    // DXMT9_PRESENT_BOUNDARY_COMPLETION — wait on completedSeqId_.
  PresentCompletion,  // DXMT9_PRESENT_BOUNDARY_PRESENT_COMPLETION (default on) — wait on presentCompletedSeqId_.
  // DXMT9_PRESENT_BOUNDARY_DEFERRED — defer present-completion wait until next Present tail.
  DeferredPresentCompletion,
  Disabled,  // DXMT9_DISABLE_PRESENT_BOUNDARY — skip the boundary altogether.
};

inline constexpr std::size_t kCommandChunkCount = 32;
inline constexpr std::size_t kMaxQueuedChunks = kCommandChunkCount - 1;

inline std::uint32_t backBufferLatencyCap(std::uint32_t backBufferCount) {
  const std::uint32_t normalized = std::max(1u, backBufferCount);
  if (normalized >= core::kMaxFrameLatency) {
    return core::kMaxFrameLatency;
  }
  return normalized + 1u;
}

// Read-once resolver for DXMT9_CAP_FRAME_LATENCY_TO_BACKBUFFERS.
inline bool capFrameLatencyToBackBuffers() {
  static const bool enabled = util::getenvFlag("DXMT9_CAP_FRAME_LATENCY_TO_BACKBUFFERS");
  return enabled;
}

inline std::uint32_t cappedFrameLatency(std::uint32_t maxFrameLatency,
                                        std::uint32_t backBufferCount, bool capEnabled) {
  if (!capEnabled) {
    return maxFrameLatency;
  }
  return std::min(maxFrameLatency, backBufferLatencyCap(backBufferCount));
}

inline std::uint32_t effectivePresentFrameLatency(std::uint32_t maxFrameLatency,
                                                  bool displaySyncEnabled) {
  if (!displaySyncEnabled && maxFrameLatency == core::kDefaultFrameLatency) {
    return 1u;
  }
  return maxFrameLatency;
}

inline std::uint32_t resolvedPresentFrameLatency(std::uint32_t maxFrameLatency,
                                                 std::uint32_t backBufferCount,
                                                 bool displaySyncEnabled, bool capEnabled) {
  return cappedFrameLatency(effectivePresentFrameLatency(maxFrameLatency, displaySyncEnabled),
                            backBufferCount, capEnabled);
}

inline std::uint32_t presentBoundaryLatency(const core::SwapDesc& desc) {
  return resolvedPresentFrameLatency(desc.maxFrameLatency, desc.backBufferCount,
                                     desc.displaySyncEnabled, capFrameLatencyToBackBuffers());
}

enum class PresentBoundaryAction {
  SkipPacedByOffloadOrdinal,
  Defer,
  ApplyInline,
  SkipDisabled,
};

inline PresentBoundaryAction resolvePresentBoundaryAction(bool pacedByPresentOrdinal,
                                                          BoundaryPolicy policy) {
  if (pacedByPresentOrdinal) {
    return PresentBoundaryAction::SkipPacedByOffloadOrdinal;
  }
  if (policy == BoundaryPolicy::DeferredPresentCompletion) {
    return PresentBoundaryAction::Defer;
  }
  if (policy != BoundaryPolicy::Disabled) {
    return PresentBoundaryAction::ApplyInline;
  }
  return PresentBoundaryAction::SkipDisabled;
}

inline std::uint64_t presentOrdinalBoundaryTarget(std::uint64_t presentOrdinal,
                                                  std::uint32_t maxFrameLatency) {
  if (presentOrdinal == 0) {
    return 0;
  }
  const std::uint64_t latency = std::clamp<std::uint64_t>(maxFrameLatency, 1u, kMaxQueuedChunks);
  if (presentOrdinal <= latency) {
    return 0;
  }
  return presentOrdinal - latency;
}

struct PresentOrdinalWaitPlan {
  std::uint64_t waitTargetOrdinal = 0;
  std::uint64_t storedDeferredTarget = 0;
};

inline PresentOrdinalWaitPlan planPresentOrdinalWait(BoundaryPolicy policy,
                                                     std::uint64_t presentOrdinal,
                                                     std::uint32_t maxFrameLatency,
                                                     std::uint64_t storedDeferredTarget) {
  if (policy == BoundaryPolicy::Disabled) {
    return {0, storedDeferredTarget};
  }
  if (policy == BoundaryPolicy::DeferredPresentCompletion) {
    const std::uint64_t nextTarget =
        presentOrdinal == std::numeric_limits<std::uint64_t>::max()
            ? presentOrdinalBoundaryTarget(presentOrdinal, maxFrameLatency)
            : presentOrdinalBoundaryTarget(presentOrdinal + 1, maxFrameLatency);
    return {storedDeferredTarget, std::max(storedDeferredTarget, nextTarget)};
  }
  return {presentOrdinalBoundaryTarget(presentOrdinal, maxFrameLatency), storedDeferredTarget};
}

struct PresentOrdinalGate {
  std::uint64_t completedOrdinal = 0;
  std::uint64_t deferredTarget = 0;
  bool aborted = false;

  bool needsWait(std::uint64_t waitTarget) const {
    return waitTarget != 0 && !aborted && completedOrdinal < waitTarget;
  }
  bool waitDone(std::uint64_t waitTarget, bool stopped) const {
    return completedOrdinal >= waitTarget || stopped || aborted;
  }
};

struct PresentPacingDecision {
  bool displaySyncEnabled = false;
  double minimumPresentDurationSec = 0.0;
  std::uint64_t cpuFramePeriodNs = 0;
};

inline PresentPacingDecision resolvePresentPacing(core::PresentInterval appInterval,
                                                  std::int32_t configPresentInterval,
                                                  bool disableVsyncEnv, bool layerDisplaySync,
                                                  std::uint32_t maxFrameRate,
                                                  util::FrameLimiterMode limiterMode,
                                                  double refreshHz) noexcept {
  const double safeHz = (refreshHz >= 24.0 && refreshHz <= 480.0) ? refreshHz : 60.0;
  std::int32_t effectiveInterval = 1;
  if (disableVsyncEnv || configPresentInterval == 0) {
    effectiveInterval = 0;
  } else if (configPresentInterval >= 1 && configPresentInterval <= 4) {
    effectiveInterval = configPresentInterval;
  } else {
    switch (appInterval) {
      case core::PresentInterval::Immediate:
        effectiveInterval = 0;
        break;
      case core::PresentInterval::Two:
        effectiveInterval = 2;
        break;
      case core::PresentInterval::Default:
      default:
        effectiveInterval = 1;
        break;
    }
  }

  PresentPacingDecision out{};
  out.displaySyncEnabled = (effectiveInterval > 0) && layerDisplaySync;
  const double vsyncDuration = (effectiveInterval > 0 && !layerDisplaySync)
                                   ? (static_cast<double>(effectiveInterval) / safeHz)
                                   : 0.0;
  out.minimumPresentDurationSec = vsyncDuration;

  if (maxFrameRate > 0u) {
    const long roundedHz = std::lround(safeHz);
    const bool cleanDivisor =
        roundedHz > 0 && (static_cast<std::uint64_t>(roundedHz) % maxFrameRate == 0u);
    const bool useMetalPacing = (limiterMode == util::FrameLimiterMode::Metal) ||
                                (limiterMode == util::FrameLimiterMode::Auto && cleanDivisor);
    if (useMetalPacing) {
      out.minimumPresentDurationSec =
          std::max(vsyncDuration, 1.0 / static_cast<double>(maxFrameRate));
      out.cpuFramePeriodNs = 0u;
    } else {
      out.cpuFramePeriodNs =
          static_cast<std::uint64_t>(1'000'000'000.0 / static_cast<double>(maxFrameRate));
    }
  }
  return out;
}

inline std::uint64_t nextFrameDeadlineNs(std::uint64_t lastPresentNs, std::uint64_t nowNs,
                                         std::uint64_t periodNs) noexcept {
  if (periodNs == 0u || lastPresentNs == 0u || nowNs < lastPresentNs) {
    return 0u;
  }
  const std::uint64_t target = lastPresentNs + periodNs;
  if (nowNs >= target) {
    return 0u;
  }
  return target;
}

}  // namespace dxmt9
