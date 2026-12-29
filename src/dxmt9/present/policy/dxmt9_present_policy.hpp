#pragma once

// @formal-binding: domain=present lean=Dxmt9Semantics.TexturePolicyPresentSemantics tla=formal/tla/present/PresentFrameLatency.tla
// Pure C++ present frame-latency and boundary policy helpers extracted from
// dxmt9_presenter.hpp / dxmt9_command_queue.hpp so unit/PBT harnesses can
// exercise them without pulling Metal/Objective-C++ runtime headers.

#include "dxmt9/core_constants.hpp"
#include "dxmt9/core_snapshots.hpp"
#include "config/config.hpp"
#include "config/runtime_config.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "d3d9_present_pacing_policy.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace dxmt9 {

inline constexpr std::size_t kCommandChunkCount = present::kCommandChunkCount;
inline constexpr std::size_t kMaxQueuedChunks = present::kMaxQueuedChunks;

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
  return present::presentOrdinalBoundaryTarget(presentOrdinal, maxFrameLatency);
}

struct PresentPacingDecision {
  bool displaySyncEnabled = false;
  double minimumPresentDurationSec = 0.0;
  std::uint64_t cpuFramePeriodNs = 0;
  bool useClockPacing = false;
  double clockHz = 0.0;
};

inline PresentPacingDecision resolvePresentPacing(
    core::PresentInterval appInterval, std::int32_t configPresentInterval, bool disableVsyncEnv,
    bool layerDisplaySync, std::uint32_t maxFrameRate, util::FrameLimiterMode limiterMode,
    double refreshHz, double presentClockHz = 0.0, bool isProMotion = false) noexcept {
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

struct PresentFramePlan {
  bool isImmediatePresent = false;
  bool asyncEligible = false;
  bool hdrActive = false;
  bool layerDisplaySyncEnabled = false;
  std::uint32_t layerWidth = 0u;
  std::uint32_t layerHeight = 0u;
  std::uint32_t layerPixelFormatRaw = 80u;
};

inline PresentFramePlan resolvePresentFramePlan(
    bool pacingDisplaySync, double minimumPresentDurationSec, std::uint64_t cpuFramePeriodNs,
    bool useClockPacing, bool asyncPresentEnabled, bool asyncPresentDisplaySync, bool hasFrameLimit,
    bool hasClockHz, bool isOffscreen, bool hasCapture, bool hasPendingMirror, bool hdrCfg,
    bool supportsEdr, std::uint32_t layerWidth, std::uint32_t layerHeight) noexcept {
  const bool isImmediatePresent = !pacingDisplaySync && minimumPresentDurationSec == 0.0 &&
                                  cpuFramePeriodNs == 0u && !useClockPacing;
  const bool asyncEligible = pipeline::generated::asyncPresentEligible(
      asyncPresentEnabled, isImmediatePresent, hasFrameLimit, hasClockHz, isOffscreen, hasCapture,
      hasPendingMirror);
  const bool hdrActive =
      pipeline::generated::resolvePresentHdrActive(hdrCfg, isOffscreen, supportsEdr);
  const bool layerDisplaySync = pipeline::generated::resolvePresentLayerDisplaySync(
      pacingDisplaySync, asyncEligible, isOffscreen, asyncPresentDisplaySync);
  const std::uint32_t pixelFormatRaw =
      pipeline::generated::resolvePresentLayerPixelFormat(hdrActive);
  return PresentFramePlan{
      .isImmediatePresent = isImmediatePresent,
      .asyncEligible = asyncEligible,
      .hdrActive = hdrActive,
      .layerDisplaySyncEnabled = layerDisplaySync,
      .layerWidth = layerWidth,
      .layerHeight = layerHeight,
      .layerPixelFormatRaw = pixelFormatRaw,
  };
}

}  // namespace dxmt9
