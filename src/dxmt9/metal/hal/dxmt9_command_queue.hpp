#pragma once

// DirectWire execution service. One encode consumer owns Metal state; completion
// callbacks advance the GPU waterline before any backing can be reclaimed.
#include "metal_base/dxmt9_objc_handle.hpp"
#include "metal/state/dxmt9_direct_encode_queue.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/tbdr/dxmt9_direct_metal_encoder.hpp"
#include "metal/abi/dxmt9_zero_work_elision_policy.hpp"
#include "metal/abi/dxmt9_direct_wire_draw_adapter.hpp"
#include "metal/abi/dxmt9_direct_wire_query_adapter.hpp"
#include "metal/hal/dxmt9_metal4_backend.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "present/policy/dxmt9_present_policy.hpp"
#include "present/wsi/dxmt9_presenter.hpp"
#include "resources/heap/dxmt9_residency_set.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"
#include "pipeline/archive/dxmt9_shader_archive.hpp"
#include "dxmt9/wsi_surface_protocol.hpp"
#include "dxmt9/query_end_marker.hpp"
#include "dxmt9/query_occlusion.hpp"
#include "dxmt9/thread_safety.hpp"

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
namespace resources {
class Initializer;
}
// Pure present frame-latency and boundary policy helpers live in
// dxmt9_present_policy.hpp.

class CommandQueue {
public:
  CommandQueue(metal_base::MtlDeviceRef device, core::BackendLimits limits);
  explicit CommandQueue(core::BackendLimits limits);
  ~CommandQueue();
  CommandQueue(const CommandQueue&) = delete;
  CommandQueue& operator=(const CommandQueue&) = delete;

  bool started() const noexcept { return static_cast<bool>(metal4_); }
  bool psoMemoEnabled() const noexcept { return psoMemoEnabled_.load(std::memory_order_acquire); }
  void setPsoMemoEnabledForTest(bool enabled) {
    (void)drainDirectEncodeQueue();
    psoMemoEnabled_.store(enabled, std::memory_order_release);
  }
  direct_wire::PassLoweringMode passLoweringMode() const noexcept {
    return passLoweringMode_.load(std::memory_order_acquire);
  }
  void setPassLoweringModeForTest(direct_wire::PassLoweringMode mode) {
    (void)drainDirectEncodeQueue();
    passLoweringMode_.store(mode, std::memory_order_release);
    pool_.setAllowTbdrSurfaceOpts(mode == direct_wire::PassLoweringMode::Tbdr);
  }
  direct_wire::PassLoweringStats passLoweringStatsForTest() const noexcept {
    direct_wire::PassLoweringStats out{};
    out.openedPasses = passLoweringOpenedPasses_.load(std::memory_order_relaxed);
    out.discardedColorStores = passLoweringDiscardedColor_.load(std::memory_order_relaxed);
    out.discardedDepthStores = passLoweringDiscardedDepth_.load(std::memory_order_relaxed);
    out.discardedStencilStores = passLoweringDiscardedStencil_.load(std::memory_order_relaxed);
    out.hoistedShadowPasses = passLoweringHoistedShadows_.load(std::memory_order_relaxed);
    out.coalescedSplitPasses = passLoweringCoalescedSplits_.load(std::memory_order_relaxed);
    out.reorderedPasses = passLoweringReorderedPasses_.load(std::memory_order_relaxed);
    out.fusedSubpasses = passLoweringFusedSubpasses_.load(std::memory_order_relaxed);
    out.elidedSubpassStores = passLoweringElidedSubpassStores_.load(std::memory_order_relaxed);
    out.subpassBlockedUmaConstIslands =
        passLoweringSubpassBlockedUmaConst_.load(std::memory_order_relaxed);
    out.fullscreenOverwriteDontCareLoads =
        passLoweringFullscreenOverwriteLoads_.load(std::memory_order_relaxed);
    out.strippedColorAttachments =
        passLoweringStrippedColorAttachments_.load(std::memory_order_relaxed);
    out.unwrittenStencilElided =
        passLoweringUnwrittenStencilElided_.load(std::memory_order_relaxed);
    out.deadDrawsSkipped = passLoweringDeadDrawsSkipped_.load(std::memory_order_relaxed);
    out.deadClearPassesCulled = passLoweringDeadClearPassesCulled_.load(std::memory_order_relaxed);
    out.memorylessSurfacesCreated = pool_.memorylessSurfacesCreated();
    out.conservativeChunks = passLoweringConservativeChunks_.load(std::memory_order_relaxed);
    out.tbdrChunks = passLoweringTbdrChunks_.load(std::memory_order_relaxed);
    return out;
  }
  void resetPassLoweringStatsForTest() noexcept {
    passLoweringOpenedPasses_.store(0u, std::memory_order_relaxed);
    passLoweringDiscardedColor_.store(0u, std::memory_order_relaxed);
    passLoweringDiscardedDepth_.store(0u, std::memory_order_relaxed);
    passLoweringDiscardedStencil_.store(0u, std::memory_order_relaxed);
    passLoweringHoistedShadows_.store(0u, std::memory_order_relaxed);
    passLoweringCoalescedSplits_.store(0u, std::memory_order_relaxed);
    passLoweringReorderedPasses_.store(0u, std::memory_order_relaxed);
    passLoweringFusedSubpasses_.store(0u, std::memory_order_relaxed);
    passLoweringElidedSubpassStores_.store(0u, std::memory_order_relaxed);
    passLoweringSubpassBlockedUmaConst_.store(0u, std::memory_order_relaxed);
    passLoweringFullscreenOverwriteLoads_.store(0u, std::memory_order_relaxed);
    passLoweringStrippedColorAttachments_.store(0u, std::memory_order_relaxed);
    passLoweringUnwrittenStencilElided_.store(0u, std::memory_order_relaxed);
    passLoweringDeadDrawsSkipped_.store(0u, std::memory_order_relaxed);
    passLoweringDeadClearPassesCulled_.store(0u, std::memory_order_relaxed);
    pool_.resetMemorylessSurfacesCreatedForTest();
    passLoweringConservativeChunks_.store(0u, std::memory_order_relaxed);
    passLoweringTbdrChunks_.store(0u, std::memory_order_relaxed);
  }
  direct_wire::DirectWireSlabPool& directWireSlabPool() noexcept { return directWireSlabPool_; }
  direct_wire::DirectEncodeQueue& directEncodeQueue() noexcept { return directEncodeQueue_; }
  struct SharedConstRingBinding {
    D9CSharedConstRingHeader* header = nullptr;
    const std::byte* cpuData = nullptr;
    std::uint64_t gpuDataAddr = 0u;
    std::uint64_t metalBufferHandle = 0u;
    std::uint32_t capacity = 0u;
    std::shared_ptr<void> memoryOwner;
    std::shared_ptr<void> metalBufferOwner;
  };
  void setSharedConstRing(SharedConstRingBinding binding) noexcept {
    std::lock_guard lock(directAdapterMutex_);
    sharedConstRing_ = std::move(binding);
    sharedConstRingEpoch_.fetch_add(1u, std::memory_order_release);
  }
  SharedConstRingBinding sharedConstRing() const noexcept {
    std::lock_guard lock(directAdapterMutex_);
    return sharedConstRing_;
  }
  std::uint64_t sharedConstRingEpoch() const noexcept {
    return sharedConstRingEpoch_.load(std::memory_order_acquire);
  }
  bool drainDirectEncodeQueue();
  bool recoverDirectEncodeQueueFromFailStop(void (*beforeWorkerRestart)(void*) noexcept = nullptr,
                                            void* ctx = nullptr);
  void resetDirectEncodeState() { resetDirectEncodeState({}); }
  void resetDirectEncodeState(const direct_wire::DirectEncodeDefaults& defaults);
  void runDirectWireEncodeLoop();
  void completeDirectWireChunk(std::uint64_t seq, bool present, std::uint64_t ordinal,
                               bool succeeded);
  bool canAcceptZeroWorkElision(std::uint64_t targetSeq, std::uint64_t depSeq) const noexcept;
  bool completeOrPiggybackZeroWorkSeq(std::uint64_t targetSeq, std::uint64_t depSeq);
  void recordDirectWireGpuExecutionNs(std::uint64_t ns) noexcept {
    gpuExecutionTimeNs_.fetch_add(ns, std::memory_order_relaxed);
    gpuExecutionTimeSamples_.fetch_add(1u, std::memory_order_relaxed);
  }
  struct GpuExecutionStats {
    std::uint64_t totalGpuNs = 0u;
    std::uint64_t samples = 0u;
  };
  GpuExecutionStats gpuExecutionStatsForTest() const noexcept {
    return {gpuExecutionTimeNs_.load(std::memory_order_relaxed),
            gpuExecutionTimeSamples_.load(std::memory_order_relaxed)};
  }
  void resetGpuExecutionStatsForTest() noexcept {
    gpuExecutionTimeNs_.store(0u, std::memory_order_relaxed);
    gpuExecutionTimeSamples_.store(0u, std::memory_order_relaxed);
  }

  metal_base::MtlDeviceRef device() const noexcept { return device_; }
  resources::Pool& pool() noexcept { return pool_; }
  const resources::Pool& pool() const noexcept { return pool_; }
  pipeline::Cache& pipelineCache() noexcept { return pipelineCache_; }
  shaders::Archive& shaderArchive() noexcept { return shaderArchive_; }
  ResidencySetTracker& residencySet() noexcept { return residencySet_; }
  bool usesFullResidencySet() const noexcept { return residencySet_.active(); }
  void commitResidencySetIfDirty() noexcept { residencySet_.commitIfDirty(); }
  metal4::Metal4Context* metal4() noexcept { return metal4_.get(); }
  const core::BackendLimits& limits() const noexcept { return limits_; }

  struct InitializerFlush {
    metal_base::MtlEventRef event{};
    std::uint64_t value = 0;
    bool didFlush = false;
  };
  InitializerFlush flushInitializerUploads();
  bool hasPendingInitializerUploads() const noexcept;
  bool takePendingInitializerOps(std::vector<resources::Pool::StagingCopy>& out);
  void retainDeviceLivedOwner(std::shared_ptr<void> owner);
  void waitGpuIdleForTeardown() noexcept;
  void uploadTextureLevel(core::TextureHandle handle, std::uint32_t level, std::uint32_t width,
                          std::uint32_t height, std::uint32_t depth, std::uint32_t pitch,
                          std::uint32_t slicePitch, std::span<const std::uint8_t> bytes);
  void uploadSurface(core::SurfaceHandle handle, std::uint32_t rowPitch,
                     std::span<const std::uint8_t> bytes);
  bool supportsManagedTextureMirrorRelease() const noexcept { return true; }
  bool readbackManagedTextureLevel(core::TextureHandle handle, std::uint32_t level,
                                   std::uint32_t width, std::uint32_t height, std::uint32_t depth,
                                   std::uint32_t pitch, std::uint32_t slicePitch,
                                   std::span<std::uint8_t> dst);
  void initializeTextureZero(core::TextureHandle handle);
  core::HResult generateTextureMipSublevels(core::TextureHandle handle);
  bool patchManagedBufferRangeGpu(core::BufferHandle handle, std::uint64_t offset,
                                  std::span<const std::uint8_t> patchBytes);
  bool patchManagedBufferRangesGpu(core::BufferHandle handle,
                                   std::span<const resources::ManagedPatchSlice> slices,
                                   std::span<const std::uint8_t> patchBytes, bool waitIfFull = true,
                                   bool* outQueueFull = nullptr);
  bool patchManagedBufferPayloadGpu(
      core::BufferHandle handle,
      std::shared_ptr<const resources::ManagedPendingPatchPayload> payload, bool waitIfFull = true,
      bool* outQueueFull = nullptr);
  bool applyManagedBufferPatchCpu(core::BufferHandle handle,
                                  std::span<const resources::ManagedPatchSlice> slices,
                                  std::span<const std::uint8_t> patchBytes);
  void kickThrottleFlush() noexcept { directEncodeQueue_.requestFlush(); }
  void* mapBuffer(core::BufferHandle handle, std::uint32_t flags);
  bool readbackSurface(const core::ReadbackDesc&, core::ReadbackPixels&);
  void submitFlush();
  bool waitDirectEncodeSeq(std::uint64_t waitSeq);
  core::HResult waitForVBlank();
  std::uint64_t queryQueueIdentity() const noexcept { return queryQueueIdentity_; }
  query::Progress queryProgress() noexcept;
  query::Poll pollQueryFence(const query::EndReceipt&, bool flush) noexcept;
  query::EndReceipt publishQueryEnd() noexcept;
  void waitPresentOrdinalBoundary(std::uint64_t ordinal, std::uint32_t latency,
                                  std::uint32_t backBufferCount, bool displaySyncEnabled);
  void waitWorkerGpuInFlightPresentLimit(std::uint64_t presentOrdinal,
                                         std::uint32_t maxGpuInFlight) noexcept;
  [[nodiscard]] bool hasInFlightGpuPresents(std::uint64_t submittedPresentOrdinal) const noexcept {
    return submittedPresentOrdinal > completedPresentOrdinalAtomic_.load(std::memory_order_acquire);
  }
  void abortPresentOrdinalWaits();
  void syncPresentOrdinalFloor(std::uint64_t ordinalFloor) noexcept;
  void notePresentDequeued(std::uint64_t seqId);
  std::uint64_t noteOrphanBlitSubmitted() noexcept;
  void completeOrphanBlit(bool succeeded) noexcept;
  [[nodiscard]] std::uint64_t orphanBlitCompletedAcquire() const noexcept {
    return orphanBlitCompleted_.load(std::memory_order_acquire);
  }
  [[nodiscard]] bool hasInFlightOrphanBlits() const noexcept {
    return orphanCbActive_.load(std::memory_order_acquire) ||
           orphanBlitCompleted_.load(std::memory_order_acquire) <
               orphanBlitSubmitted_.load(std::memory_order_acquire);
  }
  wsi::QuiescenceDisposition beginWsiQuiescence() noexcept;
  wsi::QuiescenceDisposition beginFinalWsiQuiescence() noexcept;
  void endWsiQuiescence() noexcept;
  void requestSchedulingStopLocked() noexcept;

  core::PresentId registerPresenter(std::shared_ptr<Presenter>) noexcept;
  void unregisterPresenter(core::PresentId) noexcept;
  std::shared_ptr<Presenter> lookupPresenter(core::PresentId) const;

  void registerDirectAdapters(direct_wire::DirectDrawResourceAdapter draw,
                              direct_wire::DirectQueryIssueAdapter query,
                              direct_wire::DirectPresentDescAdapter present) noexcept {
    std::lock_guard lock(directAdapterMutex_);
    directDrawAdapter_ = draw;
    directQueryAdapter_ = query;
    directPresentAdapter_ = present;
    directAdaptersEpoch_.fetch_add(1u, std::memory_order_release);
  }
  void unregisterDirectAdapters() noexcept {
    std::lock_guard lock(directAdapterMutex_);
    directDrawAdapter_ = {};
    directQueryAdapter_ = {};
    directPresentAdapter_ = {};
    directAdaptersEpoch_.fetch_add(1u, std::memory_order_release);
  }
  std::uint64_t directAdaptersEpoch() const noexcept {
    return directAdaptersEpoch_.load(std::memory_order_acquire);
  }
  void copyDirectAdapters(direct_wire::DirectDrawResourceAdapter& draw,
                          direct_wire::DirectQueryIssueAdapter& query,
                          direct_wire::DirectPresentDescAdapter& present) const noexcept {
    std::lock_guard lock(directAdapterMutex_);
    draw = directDrawAdapter_;
    query = directQueryAdapter_;
    present = directPresentAdapter_;
  }
  direct_wire::DirectQueryIssueAdapter directQueryAdapter() const noexcept {
    std::lock_guard lock(directAdapterMutex_);
    return directQueryAdapter_;
  }
  direct_wire::DirectPresentDescAdapter directPresentAdapter() const noexcept {
    std::lock_guard lock(directAdapterMutex_);
    return directPresentAdapter_;
  }
  void setActiveOcclusionScope(query::OcclusionScopeRef scope) noexcept {
    const bool hasScope = scope && scope->count != 0u;
    {
      std::lock_guard lock(directAdapterMutex_);
      activeOcclusionScope_ = std::move(scope);
    }
    hasActiveOcclusionScope_.store(hasScope, std::memory_order_release);
  }
  bool hasActiveOcclusionScope() const noexcept {
    return hasActiveOcclusionScope_.load(std::memory_order_acquire);
  }
  query::OcclusionScopeRef activeOcclusionScope() const noexcept {
    if (!hasActiveOcclusionScope_.load(std::memory_order_acquire)) {
      return {};
    }
    std::lock_guard lock(directAdapterMutex_);
    return activeOcclusionScope_;
  }
  void clearActiveOcclusionScope() noexcept {
    if (!hasActiveOcclusionScope_.load(std::memory_order_acquire)) {
      return;
    }
    {
      std::lock_guard lock(directAdapterMutex_);
      activeOcclusionScope_.reset();
    }
    hasActiveOcclusionScope_.store(false, std::memory_order_release);
  }

  std::mutex mutex_;
  std::atomic<std::uint64_t> completedSeqId_{0};
  std::uint64_t completedSeqIdAcquire() const noexcept {
    return completedSeqId_.load(std::memory_order_acquire);
  }

private:
  // Queue progress exposes FIFO ordinals (including CPU mutations), not
  // encoded chunk sequences. Publish the latter only after tail submission.
  std::atomic<std::uint64_t> directEncodedSeqId_{0};
  std::atomic<std::uint64_t> orphanBlitSubmitted_{0};
  std::atomic<std::uint64_t> orphanBlitCompleted_{0};
  std::atomic<bool> orphanCbActive_{false};
  direct_wire::DirectEncodeDefaults directEncodeDefaults_ DXMT9_GUARDED_BY(mutex_){};
  std::atomic<bool> directEncodeResetPending_{false};
  std::atomic<bool> queryPendingTerminal_{false};
  std::atomic<bool> psoMemoEnabled_{true};
  std::atomic<direct_wire::PassLoweringMode> passLoweringMode_{
      direct_wire::resolvePassLoweringModeFromEnv()};
  std::atomic<std::uint64_t> passLoweringOpenedPasses_{0u};
  std::atomic<std::uint64_t> passLoweringDiscardedColor_{0u};
  std::atomic<std::uint64_t> passLoweringDiscardedDepth_{0u};
  std::atomic<std::uint64_t> passLoweringDiscardedStencil_{0u};
  std::atomic<std::uint64_t> passLoweringHoistedShadows_{0u};
  std::atomic<std::uint64_t> passLoweringCoalescedSplits_{0u};
  std::atomic<std::uint64_t> passLoweringReorderedPasses_{0u};
  std::atomic<std::uint64_t> passLoweringFusedSubpasses_{0u};
  std::atomic<std::uint64_t> passLoweringElidedSubpassStores_{0u};
  std::atomic<std::uint64_t> passLoweringSubpassBlockedUmaConst_{0u};
  std::atomic<std::uint64_t> passLoweringFullscreenOverwriteLoads_{0u};
  std::atomic<std::uint64_t> gpuExecutionTimeNs_{0u};
  std::atomic<std::uint64_t> gpuExecutionTimeSamples_{0u};
  std::atomic<std::uint64_t> passLoweringStrippedColorAttachments_{0u};
  std::atomic<std::uint64_t> passLoweringUnwrittenStencilElided_{0u};
  std::atomic<std::uint64_t> passLoweringDeadDrawsSkipped_{0u};
  std::atomic<std::uint64_t> passLoweringDeadClearPassesCulled_{0u};
  std::atomic<std::uint64_t> passLoweringConservativeChunks_{0u};
  std::atomic<std::uint64_t> passLoweringTbdrChunks_{0u};
  // Dedicated completion mutex protecting GPU completion waterlines,
  // presentCompletedCv_, and presentOrdinalAborted_ so GPU completion
  // callbacks never contend with CommandQueue::mutex_.
  mutable std::mutex completionMutex_ DXMT9_ACQUIRED_AFTER(mutex_);
  std::condition_variable presentCompletedCv_;
  bool wsiQuiescenceActive_ DXMT9_GUARDED_BY(mutex_) = false;
  bool presentOrdinalAborted_ DXMT9_GUARDED_BY(completionMutex_) = false;
  std::uint64_t completedPresentOrdinal_ DXMT9_GUARDED_BY(completionMutex_) = 0;
  std::atomic<std::uint64_t> completedPresentOrdinalAtomic_{0u};
  std::uint64_t presentCompletedSeqId_ DXMT9_GUARDED_BY(completionMutex_) = 0;
  direct_wire::ZeroWorkPiggybackQueue zeroWorkPiggyback_ DXMT9_GUARDED_BY(completionMutex_){};
  const std::uint64_t queryQueueIdentity_;
  metal_base::MtlDeviceHandle device_;
  core::BackendLimits limits_;
  ResidencySetTracker residencySet_{};
  std::unique_ptr<metal4::Metal4Context> metal4_;
  resources::Pool pool_;
  // Track C.4 — device-lived shared ring memory owners retained once here and
  // declared BEFORE `directWireSlabPool_`, `directEncodeQueue_`, and
  // `directEncodeThread_` so every queued chunk/upload/CB completion callback
  // outlives the rings until GPU idle teardown completes.
  std::mutex deviceLivedOwnersMutex_;
  std::vector<std::shared_ptr<void>> deviceLivedOwners_ DXMT9_GUARDED_BY(deviceLivedOwnersMutex_);
  // Declared after `pool_` so `DirectQueueItem::replayToken` guards always
  // release against a live `Pool::replayWaterline_` on teardown.
  direct_wire::DirectWireSlabPool directWireSlabPool_;
  direct_wire::DirectEncodeQueue directEncodeQueue_{kMaxQueuedChunks};
  // `shaderArchive_` must outlive `pipelineCache_` so `Cache::shutdown()` drains
  // all async PSO compile/prefetch workers before `Archive::~Archive()` tears
  // down delta `MTL4Archive` registrations and flushes archive serialization.
  shaders::Archive shaderArchive_;
  pipeline::Cache pipelineCache_;
  std::unique_ptr<resources::Initializer> initializer_;
  std::mutex failedTexUploadsMutex_;
  std::vector<direct_wire::DirectTextureUploadTask> failedTexUploads_
      DXMT9_GUARDED_BY(failedTexUploadsMutex_);
  std::mutex failedBufferPatchesMutex_;
  std::vector<direct_wire::DirectBufferPatchTask> failedBufferPatches_
      DXMT9_GUARDED_BY(failedBufferPatchesMutex_);
  bool isOnDirectEncodeThread() const noexcept;
  void wakeWorkerPacingWait() noexcept;
  std::atomic<std::uintptr_t> directEncodeThreadToken_{0u};
  // Only accessed while isOnDirectEncodeThread() is true (no lock needed).
  bool (*encodeThreadFlushFn_)(void*) = nullptr;
  void* encodeThreadFlushCtx_ = nullptr;
  std::thread directEncodeThread_;

  struct PresenterSlot {
    std::shared_ptr<Presenter> presenter{};
    std::uint32_t generation = 0;
    std::int32_t nextFree = -1;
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
  std::vector<PresenterSlot> presenterSlots_ DXMT9_GUARDED_BY(presenterRegistryMutex_);
  std::int32_t presenterFreeHead_ DXMT9_GUARDED_BY(presenterRegistryMutex_) = -1;

  mutable std::mutex directAdapterMutex_;
  std::atomic<std::uint64_t> directAdaptersEpoch_{0u};
  direct_wire::DirectDrawResourceAdapter directDrawAdapter_ DXMT9_GUARDED_BY(directAdapterMutex_){};
  direct_wire::DirectQueryIssueAdapter directQueryAdapter_ DXMT9_GUARDED_BY(directAdapterMutex_){};
  direct_wire::DirectPresentDescAdapter directPresentAdapter_
      DXMT9_GUARDED_BY(directAdapterMutex_){};
  SharedConstRingBinding sharedConstRing_ DXMT9_GUARDED_BY(directAdapterMutex_){};
  std::atomic<std::uint64_t> sharedConstRingEpoch_{0u};
  std::atomic<bool> hasActiveOcclusionScope_{false};
  query::OcclusionScopeRef activeOcclusionScope_ DXMT9_GUARDED_BY(directAdapterMutex_){};
};

namespace detail {
void mergeDirtySnapshotIntoPool(resources::Pool& pool,
                                const direct_wire::DirectUpdateTextureDirtySnapshot& snap) noexcept;
}  // namespace detail
}  // namespace dxmt9
