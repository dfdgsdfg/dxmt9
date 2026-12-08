#pragma once

// Pure C++ present frame-latency and boundary policy helpers extracted from
// dxmt9_presenter.hpp / dxmt9_command_queue.hpp so unit/PBT harnesses can
// exercise them without pulling Metal/Objective-C++ runtime headers.

#include "dxmt9/core_constants.hpp"
#include "dxmt9/core_snapshots.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace dxmt9 {

enum class BoundaryPolicy : uint32_t {
  Default = 0,         // wait on presentDequeuedSeqId_ — note dequeued before encode.
  AfterAcquire,        // DXMT9_PRESENT_BOUNDARY_AFTER_ACQUIRE — same wait, note after encode.
  Completion,          // DXMT9_PRESENT_BOUNDARY_COMPLETION — wait on completedSeqId_.
  PresentCompletion,   // DXMT9_PRESENT_BOUNDARY_PRESENT_COMPLETION (default on) — wait on presentCompletedSeqId_.
  // DXMT9_PRESENT_BOUNDARY_DEFERRED — defer present-completion wait until next Present tail.
  DeferredPresentCompletion,
  Disabled,            // DXMT9_DISABLE_PRESENT_BOUNDARY — skip the boundary altogether.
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
  static const bool enabled = [] {
    const char* env = std::getenv("DXMT9_CAP_FRAME_LATENCY_TO_BACKBUFFERS");
    return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
  }();
  return enabled;
}

inline std::uint32_t cappedFrameLatency(std::uint32_t maxFrameLatency,
                                        std::uint32_t backBufferCount,
                                        bool capEnabled) {
  if (!capEnabled) {
    return maxFrameLatency;
  }
  return std::min(maxFrameLatency, backBufferLatencyCap(backBufferCount));
}

inline std::uint32_t effectivePresentFrameLatency(
    std::uint32_t maxFrameLatency, bool displaySyncEnabled) {
  if (!displaySyncEnabled &&
      maxFrameLatency == core::kDefaultFrameLatency) {
    return 1u;
  }
  return maxFrameLatency;
}

inline std::uint32_t resolvedPresentFrameLatency(
    std::uint32_t maxFrameLatency, std::uint32_t backBufferCount,
    bool displaySyncEnabled, bool capEnabled) {
  return cappedFrameLatency(
      effectivePresentFrameLatency(maxFrameLatency, displaySyncEnabled),
      backBufferCount, capEnabled);
}

inline std::uint32_t presentBoundaryLatency(const core::SwapDesc& desc) {
  return resolvedPresentFrameLatency(
      desc.maxFrameLatency, desc.backBufferCount, desc.displaySyncEnabled,
      capFrameLatencyToBackBuffers());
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

inline bool offloadCommitReplayEnabled() {
  static const bool enabled = [] {
    const char* value = std::getenv("DXMT9_OFFLOAD_COMMIT_REPLAY");
    if (!value || value[0] == '\0') {
      return true;
    }
    return !(value[0] == '0' && value[1] == '\0');
  }();
  return enabled;
}

inline std::uint64_t presentOrdinalBoundaryTarget(std::uint64_t presentOrdinal,
                                                  std::uint32_t maxFrameLatency) {
  if (presentOrdinal == 0) {
    return 0;
  }
  const std::uint64_t latency = std::clamp<std::uint64_t>(
      maxFrameLatency, 1u, kMaxQueuedChunks);
  if (presentOrdinal <= latency) {
    return 0;
  }
  return presentOrdinal - latency;
}

struct PresentOrdinalWaitPlan {
  std::uint64_t waitTargetOrdinal = 0;
  std::uint64_t storedDeferredTarget = 0;
};

inline PresentOrdinalWaitPlan planPresentOrdinalWait(
    BoundaryPolicy policy, std::uint64_t presentOrdinal,
    std::uint32_t maxFrameLatency, std::uint64_t storedDeferredTarget) {
  if (policy == BoundaryPolicy::Disabled) {
    return {0, storedDeferredTarget};
  }
  if (policy == BoundaryPolicy::DeferredPresentCompletion) {
    const std::uint64_t nextTarget =
        presentOrdinal == std::numeric_limits<std::uint64_t>::max()
            ? presentOrdinalBoundaryTarget(presentOrdinal, maxFrameLatency)
            : presentOrdinalBoundaryTarget(presentOrdinal + 1, maxFrameLatency);
    return {storedDeferredTarget,
            std::max(storedDeferredTarget, nextTarget)};
  }
  return {presentOrdinalBoundaryTarget(presentOrdinal, maxFrameLatency),
          storedDeferredTarget};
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

}  // namespace dxmt9
