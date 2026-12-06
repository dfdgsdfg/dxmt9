#pragma once

// DirectWire execution service. One encode consumer owns Metal state; completion
// callbacks advance the GPU waterline before any backing can be reclaimed.
#include "../winemetal/Metal.hpp"
#include "dxmt9_direct_encode_queue.hpp"
#include "dxmt9_direct_encode_state.hpp"
#include "dxmt9_hud.hpp"
#include "dxmt9_pipeline_cache.hpp"
#include "dxmt9_presenter.hpp"
#include "dxmt9_resource_pool.hpp"
#include "dxmt9_shader_archive.hpp"
#include "dxmt9_transient_resource_arena.hpp"
#include "dxmt9/wsi_surface_protocol.hpp"
#include "dxmt9/query_end_marker.hpp"
#include "dxmt9/query_occlusion.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

namespace dxmt9 {
namespace resources { class Initializer; }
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

// Pure combinator taking the cap-enabled bit as an explicit parameter
// (rather than re-resolving the env var) so it is unit-testable without a
// process-env fixture; both boundary mechanisms below call it with
// capFrameLatencyToBackBuffers() as the live value.
inline std::uint32_t cappedFrameLatency(std::uint32_t maxFrameLatency,
                                        std::uint32_t backBufferCount,
                                        bool capEnabled) {
  if (!capEnabled) {
    return maxFrameLatency;
  }
  return std::min(maxFrameLatency, backBufferLatencyCap(backBufferCount));
}

// Immediate presents do not need a multi-frame producer runway to cover a
// display interval. When the application is still using the engine's default
// maximum, keep only one present-bearing frame incomplete. This is a stricter
// scheduling bound within the advertised maximum, not a change to the D3D9Ex
// maximum-frame-latency value. A non-default application/env value remains an
// explicit scheduling window, and synchronized presents retain the
// normal default.
inline std::uint32_t effectivePresentFrameLatency(
    std::uint32_t maxFrameLatency, bool displaySyncEnabled) {
  if (!displaySyncEnabled &&
      maxFrameLatency == core::kDefaultFrameLatency) {
    return 1u;
  }
  return maxFrameLatency;
}

// Pure composition shared by both present-boundary implementations. Keeping
// the Immediate-default rule and optional back-buffer cap in one helper makes
// the seqId and present-ordinal paths order-isomorphic for the same present.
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

// R-BACK-2.51(g) — per-present decision for which present-boundary branch
// CommandQueue::submitPresent takes. Extracted as a pure truth table (input:
// the specific present's core::SwapDesc::pacedByPresentOrdinal flag plus the
// resolved BoundaryPolicy) so it is unit-testable without a live queue. A
// present paced by the commit-replay offload's present-ordinal boundary
// (dxmt9::Device::waitPresentOrdinalBoundary already ran for it before
// submitPresent was called) always skips the inline boundary, regardless of
// BoundaryPolicy — that ordinal wait already applied the policy itself. Any
// other present (direct COM presents, or presents replayed by the
// synchronous non-offload chunk path) falls through to the same
// policy-driven branches submitPresent used before offload existed.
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

// DXMT9_OFFLOAD_COMMIT_REPLAY — the commit-replay offload path paces
// present frame-latency itself via CommandQueue::waitPresentOrdinalBoundary,
// keyed on a present ordinal instead of a queue seqId. R-BACK-2.51(g):
// submitPresent() must not drain/apply the inline seqId-based boundary for a
// present that ordinal wait already paced (core::SwapDesc::pacedByPresentOrdinal,
// set only by the D3D9 chunk-replay path), or the two mechanisms would
// double-wait on the same present token; any other present still
// participates in the inline boundary even while this flag is on elsewhere
// in the process.
// Engine default ON since d45af067 (the "heap corruption" that briefly
// blocked the flip was root-caused to a native-spec harness drain gap, not
// a production race — cad446ce). This copy MUST stay parse-identical to the
// canonical resolver in src/d3d9/device_c_replay_offload.cpp: a drifted
// default here fires the submitPresent pacedByPresentOrdinal assert because
// the d3d9 layer paces presents while this layer believes the offload is
// off (caught by the 2026-07-10 assert-provider GT1 hunt).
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

// App-side present-ordinal frame-latency target for the commit-replay
// offload path (TLA+: PresentFrameLatency ordinal variant). Ordinals count
// present-bearing commits 1,2,3...; the math is the exact shape of the
// boundary seqId target so pacing stays order-isomorphic to the inline
// present boundary.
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

// Pure planning step for waitPresentOrdinalBoundary: given the resolved
// boundary policy, the present ordinal being committed, the effective
// frame latency, and the previously stored deferred target, returns the
// ordinal target to wait on NOW (0 = no wait) and the new stored deferred
// target. Keeps the policy mapping unit-testable without a live queue
// (TLA+: PresentFrameLatency ordinal variant).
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

// Present-ordinal frame-latency gate for the commit-replay offload path.
// Owns only the ordinal watermark, the sticky abort flag, and the deferred
// target; the caller supplies the mutex/cv it shares with present
// completion publication. Extracted so the wait/abort mechanics are
// unit-testable without a live queue (gap.md offload row).
struct PresentOrdinalGate {
  std::uint64_t completedOrdinal = 0;
  std::uint64_t deferredTarget = 0;
  bool aborted = false;

  // Returns true if the caller must wait on `cv` for `waitTarget` (already
  // computed by planPresentOrdinalWait); encapsulates the abort/satisfied
  // early-outs. Caller holds `lock`.
  bool needsWait(std::uint64_t waitTarget) const {
    return waitTarget != 0 && !aborted && completedOrdinal < waitTarget;
  }
  bool waitDone(std::uint64_t waitTarget, bool stopped) const {
    return completedOrdinal >= waitTarget || stopped || aborted;
  }
};


class CommandQueue {
 public:
  CommandQueue(WMT::Device device, core::BackendLimits limits);
  ~CommandQueue();
  CommandQueue(const CommandQueue&) = delete;
  CommandQueue& operator=(const CommandQueue&) = delete;

  bool started() const noexcept { return bool(queue_); }
  direct_wire::ExecutionLane executionLane() const noexcept {
    return direct_wire::ExecutionLane::DirectWireEncode;
  }
  direct_wire::DirectWireSlabPool& directWireSlabPool() noexcept { return directWireSlabPool_; }
  direct_wire::DirectEncodeQueue& directEncodeQueue() noexcept { return directEncodeQueue_; }
  bool drainDirectEncodeQueue();
  void resetDirectEncodeState() { resetDirectEncodeState({}); }
  void resetDirectEncodeState(const direct_wire::DirectEncodeDefaults& defaults);
  void runDirectWireEncodeLoop();
  void completeDirectWireChunk(std::uint64_t seq, bool present,
      std::uint64_t ordinal, bool succeeded);

  WMT::Device device() const noexcept { return device_; }
  WMT::CommandQueue& raw() noexcept { return queueView_; }
  WMT::Reference<WMT::CommandBuffer> newCommandBuffer();
  resources::Pool& pool() noexcept { return pool_; }
  pipeline::Cache& pipelineCache() noexcept { return pipelineCache_; }
  shaders::Archive& shaderArchive() noexcept { return shaderArchive_; }
  const core::BackendLimits& limits() const noexcept { return limits_; }

  struct InitializerFlush {
    WMT::Event event{};
    std::uint64_t value = 0;
    bool didFlush = false;
  };
  InitializerFlush flushInitializerUploads();
  void uploadTextureLevel(core::TextureHandle handle, std::uint32_t level,
      std::uint32_t width, std::uint32_t height, std::uint32_t depth,
      std::uint32_t pitch, std::uint32_t slicePitch,
      std::span<const std::uint8_t> bytes);
  void initializeTextureZero(core::TextureHandle handle);
  core::HResult generateTextureMipSublevels(core::TextureHandle handle);
  using TransientBufferSlice = transient::BufferSlice;
  using TransientBufferReservation = transient::BufferReservation;
  TransientBufferReservation reserveTransientBuffer(std::size_t size,
      std::size_t alignment, std::uint64_t seqId);
  void* mapBuffer(core::BufferHandle handle, std::uint32_t flags);
  bool readbackSurface(const core::ReadbackDesc&, core::ReadbackPixels&);
  void submitFlush();
  core::HResult waitForVBlank();
  std::uint64_t queryQueueIdentity() const noexcept { return queryQueueIdentity_; }
  query::Progress queryProgress() noexcept;
  query::Poll pollQueryFence(const query::EndReceipt&, bool flush) noexcept;
  query::EndReceipt publishQueryEnd() noexcept;
  void waitPresentOrdinalBoundary(std::uint64_t ordinal, std::uint32_t latency,
      std::uint32_t backBufferCount, bool displaySyncEnabled);
  void abortPresentOrdinalWaits();
  void notePresentDequeued(std::uint64_t seqId);
  wsi::QuiescenceDisposition beginWsiQuiescence() noexcept;
  wsi::QuiescenceDisposition beginFinalWsiQuiescence() noexcept;
  void endWsiQuiescence() noexcept;
  void requestSchedulingStopLocked() noexcept;

  core::PresentId registerPresenter(Presenter*) noexcept;
  void unregisterPresenter(core::PresentId) noexcept;
  Presenter* lookupPresenter(core::PresentId) const;
  void stashDrawableToken(core::PresentId, std::shared_ptr<PresentDrawableToken>);
  std::shared_ptr<PresentDrawableToken> takeDrawableToken(core::PresentId);

  std::mutex mutex_;
  std::atomic<std::uint64_t> completedSeqId_{0};
  std::uint64_t completedSeqIdAcquire() const noexcept {
    return completedSeqId_.load(std::memory_order_acquire);
  }
  core::metalhud::SubmissionDiagnosticsController submissionDiagnostics_;

 private:
  bool waitDirectEncodeSeq(std::uint64_t waitSeq);
  direct_wire::DirectWireSlabPool directWireSlabPool_;
  direct_wire::DirectEncodeQueue directEncodeQueue_{kMaxQueuedChunks};
  // Queue progress exposes FIFO ordinals (including CPU mutations), not
  // encoded chunk sequences. Publish the latter only after tail submission.
  std::atomic<std::uint64_t> directEncodedSeqId_{0};
  direct_wire::DirectEncodeDefaults directEncodeDefaults_{}; // Protected by mutex_.
  std::atomic<bool> directEncodeResetPending_{false};
  std::atomic<bool> queryPendingTerminal_{false};
  std::condition_variable presentCompletedCv_;
  bool stop_ = false;
  bool wsiQuiescenceActive_ = false;
  bool presentOrdinalAborted_ = false;
  std::uint64_t completedPresentOrdinal_ = 0;
  std::uint64_t presentCompletedSeqId_ = 0;
  const std::uint64_t queryQueueIdentity_;
  WMT::Reference<WMT::Device> device_;
  WMT::Reference<WMT::CommandQueue> queue_;
  WMT::CommandQueue queueView_{};
  core::BackendLimits limits_;
  resources::Pool pool_;
  pipeline::Cache pipelineCache_;
  shaders::Archive shaderArchive_;
  std::unique_ptr<resources::Initializer> initializer_;
  transient::ResourceArena transientArena_;
  std::thread directEncodeThread_;

  struct PresenterSlot {
    Presenter* presenter = nullptr;
    std::uint32_t generation = 0;
    std::int32_t nextFree = -1;
    detail::SingleUseTokenSlot<PresentDrawableToken> pendingToken{};
  };
  static constexpr std::uint64_t encodePresentId(std::uint32_t slot,
      std::uint32_t generation) noexcept {
    return (std::uint64_t(generation) << 32) | (std::uint64_t(slot) + 1);
  }
  static constexpr std::uint32_t decodePresentIdSlot(core::PresentId id) noexcept {
    return std::uint32_t((id.value & 0xffffffffull) - 1);
  }
  static constexpr std::uint32_t decodePresentIdGeneration(core::PresentId id) noexcept {
    return std::uint32_t(id.value >> 32);
  }
  mutable std::mutex presenterRegistryMutex_;
  std::vector<PresenterSlot> presenterSlots_;
  std::int32_t presenterFreeHead_ = -1;
  bool testOnlyFailNextPresenterRegistration_ = false;
};
}  // namespace dxmt9
