#pragma once

// @formal-binding: domain=present lean=Dxmt9Semantics.TexturePolicyPresentSemantics tla=formal/tla/present/PresentFrameLatency.tla
// Pure C++ present frame-latency and boundary policy helpers extracted from
// dxmt9_presenter.hpp / dxmt9_command_queue.hpp so unit/PBT harnesses can
// exercise them without pulling Metal/Objective-C++ runtime headers.

#include "dxmt9/core_constants.hpp"
#include "dxmt9/core_snapshots.hpp"
#include "config/config.hpp"
#include "config/runtime_config.hpp"
#include "pipeline/generated/dxmt9_pipeline_policy_tables.generated.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace dxmt9 {

inline constexpr std::size_t kCommandChunkCount = 32;
inline constexpr std::size_t kMaxQueuedChunks = kCommandChunkCount - 1;

inline std::uint32_t backBufferLatencyCap(std::uint32_t backBufferCount) {
  const std::uint32_t normalized = std::max(1u, backBufferCount);
  if (normalized >= core::kMaxFrameLatency) {
    return core::kMaxFrameLatency;
  }
  return normalized + 1u;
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

struct PresentPacingDecision {
  bool displaySyncEnabled = false;
  double minimumPresentDurationSec = 0.0;
  std::uint64_t cpuFramePeriodNs = 0;
  bool useClockPacing = false;
  double clockHz = 0.0;
};

inline PresentPacingDecision resolvePresentPacing(core::PresentInterval appInterval,
                                                  std::int32_t configPresentInterval,
                                                  bool disableVsyncEnv, bool layerDisplaySync,
                                                  std::uint32_t maxFrameRate,
                                                  util::FrameLimiterMode limiterMode,
                                                  double refreshHz, double presentClockHz = 0.0,
                                                  bool isProMotion = false) noexcept {
  const double safeHz = (refreshHz >= 24.0 && refreshHz <= 480.0) ? refreshHz : 60.0;
  const auto pacingMode = pipeline::generated::resolvePresentPacingMode(
      static_cast<std::uint32_t>(appInterval), configPresentInterval, disableVsyncEnv,
      layerDisplaySync, /*headless=*/false);
  const std::int32_t effectiveInterval = static_cast<std::int32_t>(pacingMode.effectiveInterval);

  PresentPacingDecision out{};
  out.displaySyncEnabled =
      pacingMode.kind == pipeline::generated::PresentPacingModeKind::DisplaySynced;
  const double vsyncDuration =
      pacingMode.kind == pipeline::generated::PresentPacingModeKind::PacedDuration
          ? (static_cast<double>(effectiveInterval) / safeHz)
          : 0.0;
  out.minimumPresentDurationSec = vsyncDuration;

  const bool isImmediate =
      pacingMode.kind == pipeline::generated::PresentPacingModeKind::ImmediateUnlocked;
  if (!isImmediate && presentClockHz >= 24.0 && presentClockHz <= 480.0) {
    out.useClockPacing = true;
    out.clockHz = presentClockHz;
    out.minimumPresentDurationSec = 0.0;
    out.cpuFramePeriodNs = 0u;
    return out;
  }

  if (maxFrameRate > 0u) {
    const long roundedHz = std::lround(safeHz);
    const bool cleanDivisor =
        roundedHz > 0 && (static_cast<std::uint64_t>(roundedHz) % maxFrameRate == 0u);
    if (limiterMode == util::FrameLimiterMode::Clock ||
        (limiterMode == util::FrameLimiterMode::Auto && isProMotion && !cleanDivisor)) {
      out.useClockPacing = true;
      out.clockHz = std::clamp(static_cast<double>(maxFrameRate), 24.0, 480.0);
      out.minimumPresentDurationSec = 0.0;
      out.cpuFramePeriodNs = 0u;
      return out;
    }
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

}  // namespace dxmt9
