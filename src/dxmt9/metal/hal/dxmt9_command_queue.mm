// @formal-binding: domain=direct_wire lean=Dxmt9State.BindingShadow tla=formal/tla/direct_wire/DirectWireFailStopRecovery.tla
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "resources/policy/dxmt9_buffer_use_batch.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal/abi/dxmt9_progress_ledger.hpp"
#include "tracing/dxmt9_trace_bindings.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal/abi/dxmt9_direct_wire_query_adapter.hpp"
#include "metal/abi/dxmt9_query_policy.hpp"
#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "metal/hal/dxmt9_blit_encoders.hpp"
#include "metal/hal/dxmt9_resource_initializer.hpp"
#include "perf/dxmt9_flight_recorder.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "dxmt9/assert.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <pthread.h>

namespace dxmt9 {
namespace {
std::atomic<std::uint64_t> nextQueueIdentity{1};

std::string resolveInitialArchivePath(metal_base::MtlDeviceRef device, archive_prewarm::Mode mode) {
  std::string path = archive_prewarm::resolveArchivePath(device, mode);
  if (!path.empty() && util::runtimeConfig().clearShaderCache) {
    const auto res = archive_prewarm::clearShaderArchiveCache(path);
    if (res.contended) {
      return {};
    }
  }
  return path;
}
}  // namespace
CommandQueue::CommandQueue(core::BackendLimits limits)
    : CommandQueue(metal_base::MtlDeviceRef{kNullObjHandle}, limits) {}

CommandQueue::CommandQueue(metal_base::MtlDeviceRef device, core::BackendLimits limits)
    : queryQueueIdentity_(nextQueueIdentity.fetch_add(1)),
      device_(device),
      limits_(limits),
      shaderArchive_(archive_prewarm::resolveMode() == archive_prewarm::Mode::Full
                         ? shaders::Archive()
                         : shaders::Archive(device, resolveInitialArchivePath(
                                                        device, archive_prewarm::resolveMode()))) {
  directEncodeQueue_.setPacingWakeObserver(
      [](void* ctx) noexcept { static_cast<CommandQueue*>(ctx)->wakeWorkerPacingWait(); }, this);
  if (!device_) return;
  const auto mode = archive_prewarm::resolveMode();
  if (mode == archive_prewarm::Mode::Full) {
    std::string fullPath = resolveInitialArchivePath(device, mode);
    if (!fullPath.empty()) {
      shaderArchive_.beginAsyncFullLoad(device, std::move(fullPath));
    }
  } else {
    archive_prewarm::run(device, shaderArchive_.path(), mode);
  }
  if (!pipeline::shaderSourceDebugEnvIsDefault()) shaderArchive_.poisonSave();
  id<MTLDevice> mtlDev = metal_direct::mtlDevice(device_);
  residencySet_.init(device_);
  if (!residencySet_.active()) {
    util::logf(util::LogLevel::Error, "dxmt9-metal4",
               "MTLResidencySet unavailable; Metal 4 requires macOS 26+ Apple Silicon");
    return;
  }
  metal4_ = metal4::Metal4Context::create(device_, &residencySet_);
  if (!metal4_) {
    util::logf(util::LogLevel::Error, "dxmt9-metal4",
               "MTL4CommandQueue unavailable; Metal 4 requires macOS 26+ Apple Silicon");
    residencySet_.shutdown();
    return;
  }
  pool_.setSupportsApple3([mtlDev supportsFamily:MTLGPUFamilyApple3] != NO);
  pool_.setAllowTbdrSurfaceOpts(passLoweringMode() == direct_wire::PassLoweringMode::Tbdr);
  pool_.setResidencySet(&residencySet_);
  pool_.heapManager().init(device_, &residencySet_);
  initializer_ = std::make_unique<resources::Initializer>(*this, pool_, device_);
  if (tracing::session_configured()) {
    tracing::register_owner(this);
    tracing::register_owner(&directEncodeQueue_);
  }
  directEncodeQueue_.setFlightFailStopObserver(
      [](void* ctx) noexcept {
        auto* q = static_cast<CommandQueue*>(ctx);
        const auto p = q->directEncodeQueue().queryProgressFast();
        flight::record(flight::EventKind::FailStop, p.lastAdmittedSeqId, p.completedSeqId, 0u);
        (void)flight::dump(flight::DumpReason::FailStop, "direct-encode-queue-failstop");
      },
      this);
  directEncodeThread_ = std::thread([this] { runDirectWireEncodeLoop(); });
}
CommandQueue::~CommandQueue() {
  abortPresentOrdinalWaits();
  if (metal4_) (void)drainDirectEncodeQueue();
  directEncodeQueue_.clearFlightFailStopObserver();
  directEncodeQueue_.requestShutdown();
  if (directEncodeThread_.joinable()) directEncodeThread_.join();
  directEncodeQueue_.clearPacingWakeObserver();
  initializer_.reset();
  if (metal4_) {
    metal4_->waitUntilIdle();
  }
  {
    std::lock_guard lock(failedBufferPatchesMutex_);
    failedBufferPatches_.clear();
  }
  {
    std::lock_guard lock(failedTexUploadsMutex_);
    failedTexUploads_.clear();
  }
  pool_.purgeAll();
  metal4_.reset();
  residencySet_.shutdown();
  tracing::unregister_owner(&directEncodeQueue_);
  tracing::unregister_owner(this);
}
void* CommandQueue::mapBuffer(core::BufferHandle handle, std::uint32_t flags) {
  const auto waitSeq = pool_.mapWaitSeqId(handle, flags);
  if (waitSeq && !waitDirectEncodeSeq(waitSeq)) return nullptr;
  return pool_.finalizeBufferMap(device_, handle, flags, completedSeqIdAcquire());
}
bool CommandQueue::readbackSurface(const core::ReadbackDesc& desc, core::ReadbackPixels& pixels) {
  if (!drainDirectEncodeQueue()) return false;
  return encoders::readbackSurface(*this, pool_, device_, limits_, desc, pixels);
}
void CommandQueue::submitFlush() {
  (void)drainDirectEncodeQueue();
}
core::HResult CommandQueue::waitForVBlank() {
  submitFlush();
  return core::D3D_OK;
}
query::Progress CommandQueue::queryProgress() noexcept {
  const auto p = directEncodeQueue_.queryProgressFast();
  return {queryQueueIdentity_, p.lastAdmittedSeqId, p.completedSeqId, p.failStop};
}
query::EndReceipt CommandQueue::publishQueryEnd() noexcept {
  const auto p = directEncodeQueue_.progress();
  return {queryQueueIdentity_, p.lastAdmittedSeqId, 0};
}
query::Poll CommandQueue::pollQueryFence(const query::EndReceipt& receipt, bool flush) noexcept {
  tracing::TraceScope trace;
  if (flush && tracing::enabled()) {
    trace = tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                                static_cast<std::uint16_t>(tracing::EventId::QueryPollBegin),
                                static_cast<std::uint16_t>(tracing::EventId::QueryPollEnd), 0u,
                                receipt.snapshot().sequence, tracing::owner_id(this));
  } else if (!flush && tracing::enabled_detail()) {
    trace = tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Detail),
                                static_cast<std::uint16_t>(tracing::EventId::QueryPollBegin),
                                static_cast<std::uint16_t>(tracing::EventId::QueryPollEnd), 0u,
                                receipt.snapshot().sequence, tracing::owner_id(this));
  }
  if (flush && receipt.valid() && receipt.prefix.queue == queryQueueIdentity_) {
    const auto targetSeq = receipt.snapshot().sequence;
    if (targetSeq != 0) {
      if (!query::asynchronousFencesEnabled()) {
        if (!waitDirectEncodeSeq(targetSeq)) return query::Poll::Failed;
      } else {
        directEncodeQueue_.requestFlushThroughSeq(targetSeq);
      }
    }
  }
  return query::classifyEnd(receipt, queryProgress());
}
void CommandQueue::waitPresentOrdinalBoundary(std::uint64_t ordinal, std::uint32_t latency,
                                              std::uint32_t, bool /*displaySyncEnabled*/) {
  const auto target = presentOrdinalBoundaryTarget(ordinal, latency);
  if (target == 0) return;
  ScopedUniqueLock lock(completionMutex_);
  if (completedPresentOrdinal_ >= target || presentOrdinalAborted_) {
    return;
  }
  perf::countPresentOrdinalBoundaryWait();
  const auto begin = std::chrono::steady_clock::now();
  tracing::TraceScope trace;
  if (tracing::enabled()) {
    trace = tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                                static_cast<std::uint16_t>(tracing::EventId::PresentWaitBegin),
                                static_cast<std::uint16_t>(tracing::EventId::PresentWaitEnd), 0u,
                                target, tracing::owner_id(this));
  }
  presentCompletedCv_.wait(lock.native(), [&]() DXMT9_REQUIRES(completionMutex_) {
    return completedPresentOrdinal_ >= target || presentOrdinalAborted_;
  });
  perf::countPresentOrdinalBoundaryWaitNs(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - begin)
          .count()));
}
void CommandQueue::wakeWorkerPacingWait() noexcept {
  {
    std::lock_guard lock(completionMutex_);
  }
  presentCompletedCv_.notify_all();
}
void CommandQueue::waitWorkerGpuInFlightPresentLimit(std::uint64_t presentOrdinal,
                                                     std::uint32_t maxGpuInFlight) noexcept {
  const auto target =
      pipeline::generated::workerGpuInFlightPresentTarget(presentOrdinal, maxGpuInFlight);
  if (target == 0u) return;
  if (completedPresentOrdinalAtomic_.load(std::memory_order_acquire) >= target) {
    return;
  }
  {
    ScopedUniqueLock lock(completionMutex_);
    if (completedPresentOrdinal_ >= target || presentOrdinalAborted_ ||
        directEncodeQueue_.isStoppedOrFailStoppedFast()) {
      return;
    }
  }
  tracing::TraceScope trace;
  if (tracing::enabled()) {
    trace = tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                                static_cast<std::uint16_t>(tracing::EventId::PresentWaitBegin),
                                static_cast<std::uint16_t>(tracing::EventId::PresentWaitEnd), 0u,
                                target, tracing::owner_id(this));
  }
  bool canPollIngest = true;
  for (;;) {
    if (canPollIngest && directEncodeQueue_.hasSharedCommandsPendingFast()) {
      const bool ingested = directEncodeQueue_.pollSharedCommandIngest();
      if (!ingested && directEncodeQueue_.hasSharedCommandsPendingFast()) {
        canPollIngest = false;
      }
    }
    ScopedUniqueLock lock(completionMutex_);
    if (completedPresentOrdinal_ >= target || presentOrdinalAborted_ ||
        directEncodeQueue_.isStoppedOrFailStoppedFast()) {
      return;
    }
    if (canPollIngest) {
      directEncodeQueue_.setPacingWaitActive(true);
      if (directEncodeQueue_.hasSharedCommandsPendingSeqCst()) {
        directEncodeQueue_.setPacingWaitActive(false);
        continue;
      }
    }
    presentCompletedCv_.wait(lock.native(), [&]() DXMT9_REQUIRES(completionMutex_) {
      return completedPresentOrdinal_ >= target || presentOrdinalAborted_ ||
             directEncodeQueue_.isStoppedOrFailStoppedFast() ||
             (canPollIngest && directEncodeQueue_.hasSharedCommandsPendingFast());
    });
    if (canPollIngest) {
      directEncodeQueue_.setPacingWaitActive(false);
    }
  }
}
void CommandQueue::abortPresentOrdinalWaits() {
  {
    std::lock_guard lock(completionMutex_);
    presentOrdinalAborted_ = true;
  }
  presentCompletedCv_.notify_all();
}
void CommandQueue::syncPresentOrdinalFloor(std::uint64_t ordinalFloor) noexcept {
  directEncodeQueue_.advancePresentOrdinalFloor(ordinalFloor);
  std::uint64_t published = ordinalFloor;
  {
    std::lock_guard lock(completionMutex_);
    completedPresentOrdinal_ =
        direct_wire::advanceWatermark(direct_wire::PresentOrdinal{completedPresentOrdinal_},
                                      direct_wire::PresentOrdinal{ordinalFloor})
            .value;
    completedPresentOrdinalAtomic_.store(completedPresentOrdinal_, std::memory_order_release);
    published = completedPresentOrdinal_;
  }
  directEncodeQueue_.publishCompletedPresentOrdinal(published);
  // C20: wake any waiters blocked across fail-stop recovery/floor advancement.
  presentCompletedCv_.notify_all();
}
void CommandQueue::notePresentDequeued(std::uint64_t ordinal) {
  flight::record(flight::EventKind::PresentComplete, ordinal, completedSeqIdAcquire(), 0u);
  shaderArchive_.notePresent();
}
void CommandQueue::requestSchedulingStopLocked() noexcept {
  queryPendingTerminal_.store(true, std::memory_order_release);
  directEncodeQueue_.enterFailStop();
  {
    std::lock_guard lock(completionMutex_);
    presentOrdinalAborted_ = true;
  }
  presentCompletedCv_.notify_all();
}
wsi::QuiescenceDisposition CommandQueue::beginWsiQuiescence() noexcept {
  {
    std::lock_guard lock(mutex_);
    if (directEncodeQueue_.isStoppedOrFailStoppedFast()) {
      return wsi::QuiescenceDisposition::QueueStopped;
    }
    if (wsiQuiescenceActive_) return wsi::QuiescenceDisposition::AlreadyActive;
    wsiQuiescenceActive_ = true;
  }
  if (!drainDirectEncodeQueue()) {
    std::lock_guard lock(mutex_);
    wsiQuiescenceActive_ = false;
    return wsi::QuiescenceDisposition::QueueStopped;
  }
  return wsi::QuiescenceDisposition::Complete;
}
wsi::QuiescenceDisposition CommandQueue::beginFinalWsiQuiescence() noexcept {
  return beginWsiQuiescence();
}
void CommandQueue::endWsiQuiescence() noexcept {
  std::lock_guard lock(mutex_);
  wsiQuiescenceActive_ = false;
}
void CommandQueue::uploadTextureLevel(core::TextureHandle handle, std::uint32_t level,
                                      std::uint32_t width, std::uint32_t height,
                                      std::uint32_t depth, std::uint32_t pitch,
                                      std::uint32_t slicePitch,
                                      std::span<const std::uint8_t> bytes) {
  if (initializer_) {
    initializer_->uploadTextureLevel(handle, level, width, height, depth, pitch, slicePitch, bytes);
  }
}

void CommandQueue::uploadSurface(core::SurfaceHandle handle, std::uint32_t rowPitch,
                                 std::span<const std::uint8_t> bytes) {
  if (!handle || bytes.empty()) {
    return;
  }
  const std::uint64_t lastUse = pool_.surfaceLastUsedSeqId(handle);
  if (lastUse > completedSeqIdAcquire()) {
    (void)drainDirectEncodeQueue();
  }
  if (const auto* surf = pool_.findSurface(handle.value);
      surf && (surf->desc.format == core::Format::D16_LOCKABLE ||
               surf->desc.format == core::Format::D32F_LOCKABLE)) {
    (void)encoders::uploadDepthSurface(*this, pool_, device_, handle, rowPitch, bytes);
    return;
  }
  pool_.uploadSurface(handle, bytes.data(), rowPitch, bytes.size());
}

bool CommandQueue::isOnDirectEncodeThread() const noexcept {
  const std::uintptr_t tok = directEncodeThreadToken_.load(std::memory_order_acquire);
  return tok != 0u && tok == reinterpret_cast<std::uintptr_t>(::pthread_self());
}

bool CommandQueue::readbackManagedTextureLevel(core::TextureHandle handle, std::uint32_t level,
                                               std::uint32_t width, std::uint32_t height,
                                               std::uint32_t depth, std::uint32_t pitch,
                                               std::uint32_t slicePitch,
                                               std::span<std::uint8_t> dst) {
  if (!handle || !metal4_) {
    return false;
  }
  // A63: when hydration runs inside the encode worker (e.g. inline managed
  // texture upload fallback), never wait on drainDirectEncodeQueue() — flush
  // the open CB directly on this thread and wait GPU idle instead.
  if (isOnDirectEncodeThread()) {
    if (encodeThreadFlushFn_ && !encodeThreadFlushFn_(encodeThreadFlushCtx_)) {
      return false;
    }
    (void)flushInitializerUploads();
    metal4_->waitUntilIdle();
    return pool_.readbackSharedTextureLevel(handle, level, width, height, depth, pitch, slicePitch,
                                            dst);
  }
  if (!drainDirectEncodeQueue()) {
    return false;
  }
  const auto uploads = flushInitializerUploads();
  if (uploads.didFlush || uploads.value > 0) {
    metal4_->waitUntilIdle();
  }
  return pool_.readbackSharedTextureLevel(handle, level, width, height, depth, pitch, slicePitch,
                                          dst);
}

void CommandQueue::initializeTextureZero(core::TextureHandle handle) {
  if (initializer_) {
    initializer_->initializeTextureZero(handle);
  }
}

core::HResult CommandQueue::generateTextureMipSublevels(core::TextureHandle handle) {
  if (!handle || !metal4_) {
    return core::D3DERR_INVALIDCALL;
  }
  if (initializer_) {
    return initializer_->enqueueGenerateMipmaps(handle);
  }
  return core::D3D_OK;
}

bool CommandQueue::patchManagedBufferRangeGpu(core::BufferHandle handle, std::uint64_t offset,
                                              std::span<const std::uint8_t> patchBytes) {
  if (patchBytes.empty() || patchBytes.size() > std::numeric_limits<std::uint32_t>::max()) {
    return false;
  }
  const resources::ManagedPatchSlice single{
      .dstOffset = offset,
      .srcOffset = 0u,
      .size = static_cast<std::uint32_t>(patchBytes.size()),
  };
  return patchManagedBufferRangesGpu(
      handle, std::span<const resources::ManagedPatchSlice>(&single, 1u), patchBytes);
}

bool CommandQueue::patchManagedBufferRangesGpu(core::BufferHandle handle,
                                               std::span<const resources::ManagedPatchSlice> slices,
                                               std::span<const std::uint8_t> patchBytes,
                                               bool waitIfFull, bool* outQueueFull) {
  if (outQueueFull) *outQueueFull = false;
  if (!handle || !metal4_ || slices.empty() || patchBytes.empty()) {
    return false;
  }
  auto payload = resources::buildManagedPendingPatchPayload(slices, patchBytes);
  if (!payload) {
    return false;
  }
  return patchManagedBufferPayloadGpu(handle, std::move(payload), waitIfFull, outQueueFull);
}

bool CommandQueue::patchManagedBufferPayloadGpu(
    core::BufferHandle handle, std::shared_ptr<const resources::ManagedPendingPatchPayload> payload,
    bool waitIfFull, bool* outQueueFull) {
  if (outQueueFull) *outQueueFull = false;
  if (!handle || !metal4_ || !payload || payload->slices.empty() || payload->bytes.empty()) {
    return false;
  }
  metal_base::MtlBufferHandle dstBuffer;
  std::uint64_t dstSubOffset = 0u;
  std::shared_ptr<std::atomic<std::uint32_t>> pendingCounter;
  std::shared_ptr<std::atomic<bool>> completedFlag;
  if (!pool_.prepareManagedGpuPatch(handle.value, payload, dstBuffer, dstSubOffset, pendingCounter,
                                    completedFlag) ||
      !dstBuffer || !pendingCounter || !completedFlag) {
    return false;
  }
  struct ManagedPatchKeepAlive {
    metal_base::MtlBufferHandle dstBuffer;
    ResidencySetTracker* residency = nullptr;
    std::shared_ptr<const resources::ManagedPendingPatchPayload> payloadRef;
    std::shared_ptr<std::atomic<std::uint32_t>> pendingCounter;
    std::shared_ptr<std::atomic<bool>> completedFlag;
    bool rolledBack = false;
    ~ManagedPatchKeepAlive() {
      if (dstBuffer && residency) {
        residency->removeAllocation(dstBuffer.handle);
      }
      if (!rolledBack) {
        if (payloadRef) {
          payloadRef->gpuCompleted.store(true, std::memory_order_release);
        }
        if (completedFlag) {
          completedFlag->store(true, std::memory_order_release);
        }
      }
      if (pendingCounter) {
        pendingCounter->fetch_sub(1u, std::memory_order_acq_rel);
      }
    }
  };
  auto keepAlive = std::make_shared<ManagedPatchKeepAlive>();
  const std::uint64_t dstMetalHandle = dstBuffer.handle;
  residencySet_.addAllocation(dstMetalHandle);
  keepAlive->dstBuffer = std::move(dstBuffer);
  keepAlive->residency = &residencySet_;
  keepAlive->payloadRef = payload;
  keepAlive->pendingCounter = std::move(pendingCounter);
  keepAlive->completedFlag = std::move(completedFlag);

  direct_wire::DirectBufferPatchTask task;
  task.buffer = handle;
  task.dstMetalHandle = dstMetalHandle;
  task.dstSubOffset = dstSubOffset;
  task.dstOffset = dstSubOffset + payload->slices.front().dstOffset;
  task.payload = std::move(payload);
  task.completionToken = std::move(keepAlive);
  const auto* rawPayload = task.payload.get();
  const auto keepAliveRaw = std::static_pointer_cast<ManagedPatchKeepAlive>(task.completionToken);
  const bool enqueued = directEncodeQueue_.enqueueBufferPatch(std::move(task), waitIfFull);
  if (!enqueued) {
    keepAliveRaw->rolledBack = true;
    pool_.rollbackManagedGpuPatch({}, handle.value, rawPayload);
    if (!waitIfFull && outQueueFull && !directEncodeQueue_.isStoppedOrFailStoppedFast()) {
      *outQueueFull = true;
    }
  }
  return enqueued;
}

bool CommandQueue::applyManagedBufferPatchCpu(core::BufferHandle handle,
                                              std::span<const resources::ManagedPatchSlice> slices,
                                              std::span<const std::uint8_t> patchBytes) {
  if (!handle) {
    return false;
  }
  return pool_.applyManagedBufferPatchCpu(handle.value, slices, patchBytes);
}

CommandQueue::InitializerFlush CommandQueue::flushInitializerUploads() {
  if (!initializer_) {
    return {};
  }
  auto result = initializer_->flushToWait();
  return {result.event, result.value, result.didFlush};
}

bool CommandQueue::hasPendingInitializerUploads() const noexcept {
  return initializer_ && initializer_->hasPendingUploadsAcquire();
}

bool CommandQueue::takePendingInitializerOps(std::vector<resources::Pool::StagingCopy>& out) {
  return initializer_ && initializer_->takePendingOps(out);
}

void CommandQueue::retainDeviceLivedOwner(std::shared_ptr<void> owner) {
  if (!owner) return;
  std::lock_guard lock(deviceLivedOwnersMutex_);
  deviceLivedOwners_.push_back(std::move(owner));
}

void CommandQueue::waitGpuIdleForTeardown() noexcept {
  if (metal4_) {
    metal4_->waitUntilIdle();
  }
}

bool CommandQueue::drainDirectEncodeQueue() {
  directEncodeQueue_.requestFlush();
  const bool encoded = directEncodeQueue_.waitDrained();
  const auto progress = directEncodeQueue_.progress();
  if (!encoded || progress.failStop) return false;
  const auto target = progress.lastAdmittedSeqId;
  // Every admitted chunk commits a tail CB that publishes this waterline.
  // CPU-only managed mutations are already covered by waitDrained().
  if (completedSeqIdAcquire() < target || orphanCbActive_.load(std::memory_order_acquire) ||
      orphanBlitCompleted_.load(std::memory_order_acquire) <
          orphanBlitSubmitted_.load(std::memory_order_acquire)) {
    directEncodeQueue_.requestFlush();
    ScopedUniqueLock lock(completionMutex_);
    tracing::TraceScope trace;
    if (tracing::enabled()) {
      trace = tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                                  static_cast<std::uint16_t>(tracing::EventId::ResourceWaitBegin),
                                  static_cast<std::uint16_t>(tracing::EventId::ResourceWaitEnd), 0u,
                                  target, tracing::owner_id(this));
    }
    presentCompletedCv_.wait(lock.native(), [&] {
      return (completedSeqIdAcquire() >= target &&
              !orphanCbActive_.load(std::memory_order_acquire) &&
              orphanBlitCompleted_.load(std::memory_order_acquire) >=
                  orphanBlitSubmitted_.load(std::memory_order_acquire)) ||
             queryPendingTerminal_.load();
    });
  }
  const bool seqDone = completedSeqIdAcquire() >= target;
  const bool orphanCbDone = !orphanCbActive_.load(std::memory_order_acquire);
  const bool orphanBlitsDone = orphanBlitCompleted_.load(std::memory_order_acquire) >=
                               orphanBlitSubmitted_.load(std::memory_order_acquire);
  return seqDone && orphanCbDone && orphanBlitsDone &&
         !queryPendingTerminal_.load(std::memory_order_acquire) &&
         !directEncodeQueue_.progress().failStop;
}

namespace detail {
void mergeDirtySnapshotIntoPool(
    resources::Pool& pool, const direct_wire::DirectUpdateTextureDirtySnapshot& snap) noexcept {
  if (!snap.srcTextureHandle) return;
  try {
    resources::TextureDirtySnapshot resSnap{};
    resSnap.allDirty = snap.allDirty;
    resSnap.slices = snap.slices;
    resSnap.levels = snap.levels;
    resSnap.subresources.resize(snap.subresources.size());
    for (std::size_t i = 0u; i < snap.subresources.size(); ++i) {
      auto& dstBoxes = resSnap.subresources[i].boxes;
      dstBoxes.reserve(snap.subresources[i].boxes.size());
      for (const auto& b : snap.subresources[i].boxes) {
        dstBoxes.push_back({b.left, b.top, b.front, b.right, b.bottom, b.back, b.dirty});
      }
    }
    pool.mergeTextureDirtySnapshot(snap.srcTextureHandle, resSnap);
  } catch (...) {
    resources::TextureDirtySnapshot fallback{};
    fallback.allDirty = true;
    pool.mergeTextureDirtySnapshot(snap.srcTextureHandle, fallback);
  }
}
}  // namespace detail

bool CommandQueue::recoverDirectEncodeQueueFromFailStop(void (*beforeWorkerRestart)(void*) noexcept,
                                                        void* ctx) {
  const auto p0 = directEncodeQueue_.progress();
  if (p0.stopped) return false;
  if (!p0.failStop) {
    if (!drainDirectEncodeQueue()) return false;
    if (beforeWorkerRestart) beforeWorkerRestart(ctx);
    return true;
  }
  directEncodeQueue_.enterFailStop();
  if (directEncodeThread_.joinable()) {
    directEncodeThread_.join();
  }
  if (metal4_) {
    metal4_->waitUntilIdle();
  }
  // C14: Re-snapshot queue progress AFTER the encode worker has joined and
  // the GPU is idle so late pre-fail-stop admissions cannot be missed.
  const auto p = directEncodeQueue_.progress();
  pool_.reclaimCompleted(p.lastAdmittedSeqId);
  direct_wire::QueueFailStopRebasePlan rebase{};
  {
    std::lock_guard lock(completionMutex_);
    zeroWorkPiggyback_.clear();
    presentOrdinalAborted_ = false;
    rebase = direct_wire::planFailStopRebase(
        direct_wire::ChunkSeqId{completedSeqIdAcquire()},
        direct_wire::ChunkSeqId{presentCompletedSeqId_},
        direct_wire::ChunkSeqId{directEncodedSeqId_.load(std::memory_order_acquire)},
        direct_wire::PresentOrdinal{completedPresentOrdinal_},
        direct_wire::ChunkSeqId{p.lastAdmittedSeqId},
        direct_wire::FifoOrdinal{p.lastAdmittedOrdinal},
        direct_wire::PresentOrdinal{p.lastPresentOrdinal});
    completedSeqId_.store(rebase.completedSeq.value, std::memory_order_release);
    presentCompletedSeqId_ = rebase.presentCompletedSeq.value;
    completedPresentOrdinal_ = rebase.completedPresentOrdinal.value;
    completedPresentOrdinalAtomic_.store(completedPresentOrdinal_, std::memory_order_release);
  }
  // C20: wake any waiters blocked on present ordinal boundaries across recovery.
  presentCompletedCv_.notify_all();
  directEncodedSeqId_.store(rebase.directEncodedSeq.value, std::memory_order_release);
  queryPendingTerminal_.store(false, std::memory_order_release);
  orphanCbActive_.store(false, std::memory_order_release);
  const auto submittedOrphans = orphanBlitSubmitted_.load(std::memory_order_acquire);
  orphanBlitCompleted_.store(submittedOrphans, std::memory_order_release);
  directEncodeResetPending_.store(true, std::memory_order_release);
  // C24: CPU-apply failed dequeued patches first (strictly older), then queued
  // MANAGED buffer patches in FIFO order before dropping ring slots.
  auto applyDroppedPatch = [](void* poolCtx,
                              const direct_wire::DirectBufferPatchTask& patch) noexcept {
    auto* pool = static_cast<resources::Pool*>(poolCtx);
    if (!pool || !patch.buffer || !patch.payload || patch.payload->slices.empty() ||
        patch.payload->bytes.empty()) {
      return;
    }
    (void)pool->applyManagedBufferPatchCpu(patch.buffer.value, patch.payload->slices,
                                           patch.payload->bytes);
  };
  std::vector<direct_wire::DirectBufferPatchTask> failedPatches;
  {
    std::lock_guard lock(failedBufferPatchesMutex_);
    failedPatches.swap(failedBufferPatches_);
  }
  for (const auto& patch : failedPatches) {
    applyDroppedPatch(&pool_, patch);
  }
  failedPatches.clear();
  direct_wire::FailStopDroppedWork dropped{};
  if (!directEncodeQueue_.resetAfterFailStop(applyDroppedPatch, &pool_, &dropped)) {
    return false;
  }
  // C29: replay dropped offloaded texture uploads and restore consumed
  // UpdateTexture dirty snapshots once GPU is idle and queue lock is released.
  std::vector<direct_wire::DirectTextureUploadTask> failedUploads;
  {
    std::lock_guard lock(failedTexUploadsMutex_);
    failedUploads.swap(failedTexUploads_);
  }
  for (auto& task : failedUploads) {
    if (task.recoverOnFailStopFn) {
      (void)task.recoverOnFailStopFn(task.applyCtx);
    }
  }
  for (auto& task : dropped.textureUploads) {
    if (task.recoverOnFailStopFn) {
      (void)task.recoverOnFailStopFn(task.applyCtx);
    }
  }
  for (const auto& snap : dropped.dirtySnapshots) {
    detail::mergeDirtySnapshotIntoPool(pool_, snap);
  }
  if (beforeWorkerRestart) {
    beforeWorkerRestart(ctx);
  }
  directEncodeThread_ = std::thread([this] { runDirectWireEncodeLoop(); });
  return true;
}

std::uint64_t CommandQueue::noteOrphanBlitSubmitted() noexcept {
  return orphanBlitSubmitted_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
}

void CommandQueue::completeOrphanBlit(bool succeeded) noexcept {
  if (!succeeded) {
    completeDirectWireChunk(0, false, 0, false);
  }
  orphanBlitCompleted_.fetch_add(1, std::memory_order_acq_rel);
  {
    std::lock_guard lock(completionMutex_);
  }
  presentCompletedCv_.notify_all();
}

bool CommandQueue::waitDirectEncodeSeq(std::uint64_t waitSeq) {
  if (!waitSeq || completedSeqIdAcquire() >= waitSeq)
    return !directEncodeQueue_.isStoppedOrFailStoppedFast();
  if (directEncodedSeqId_.load(std::memory_order_acquire) < waitSeq) {
    directEncodeQueue_.requestFlush();
    (void)directEncodeQueue_.waitDrained();
  }
  if (completedSeqIdAcquire() < waitSeq) {
    directEncodeQueue_.requestFlush();
    std::unique_lock lock(completionMutex_);
    tracing::TraceScope trace;
    if (tracing::enabled()) {
      trace = tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                                  static_cast<std::uint16_t>(tracing::EventId::ResourceWaitBegin),
                                  static_cast<std::uint16_t>(tracing::EventId::ResourceWaitEnd), 0u,
                                  waitSeq, tracing::owner_id(this));
    }
    presentCompletedCv_.wait(
        lock, [&] { return completedSeqIdAcquire() >= waitSeq || queryPendingTerminal_.load(); });
  }
  return !directEncodeQueue_.isStoppedOrFailStoppedFast() && completedSeqIdAcquire() >= waitSeq;
}

bool CommandQueue::canAcceptZeroWorkElision(std::uint64_t targetSeq,
                                            std::uint64_t depSeq) const noexcept {
  std::lock_guard lock(completionMutex_);
  if (queryPendingTerminal_.load(std::memory_order_seq_cst) ||
      directEncodeQueue_.isStoppedOrFailStoppedFast()) {
    return false;
  }
  const auto step = direct_wire::resolveZeroWorkWaterlineStep(
      completedSeqId_.load(std::memory_order_acquire), depSeq, targetSeq, false);
  return step.canAdvanceNow || zeroWorkPiggyback_.canEnqueue(depSeq, targetSeq);
}

bool CommandQueue::completeOrPiggybackZeroWorkSeq(std::uint64_t targetSeq, std::uint64_t depSeq) {
  std::uint64_t advanceNow = 0u;
  {
    std::lock_guard lock(completionMutex_);
    if (queryPendingTerminal_.load(std::memory_order_seq_cst) ||
        directEncodeQueue_.isStoppedOrFailStoppedFast()) {
      return false;
    }
    const auto step = direct_wire::resolveZeroWorkWaterlineStep(
        completedSeqId_.load(std::memory_order_acquire), depSeq, targetSeq, false);
    if (!step.canAdvanceNow) {
      return zeroWorkPiggyback_.tryEnqueue(depSeq, targetSeq);
    }
    advanceNow = step.nextCompletedSeq;
  }
  completeDirectWireChunk(advanceNow, false, 0u, true);
  return true;
}

void CommandQueue::completeDirectWireChunk(std::uint64_t seq, bool present, std::uint64_t ordinal,
                                           bool succeeded) {
  if (tracing::enabled()) {
    tracing::observe(tracing::Category::Completion, tracing::EventId::Completion,
                     tracing::owner_id(&directEncodeQueue_), seq);
  }
  if (!succeeded) {
    directEncodeQueue_.enterFailStop();
    {
      std::lock_guard lock(completionMutex_);
      queryPendingTerminal_.store(true, std::memory_order_seq_cst);
      zeroWorkPiggyback_.clear();
      util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                 "completion failed seq=%llu present=%u ordinal=%llu",
                 static_cast<unsigned long long>(seq), present,
                 static_cast<unsigned long long>(ordinal));
      presentOrdinalAborted_ = true;
    }
    presentCompletedCv_.notify_all();
    return;
  }
  // Allow failedSeqId-bounded prefix retirement (seq < failedSeqId) even after
  // fail-stop; DirectEncodeQueue::advanceWaterlineAndRetire enforces the exact
  // atomic bound under waterlineMutex_.
  if (!directEncodeQueue_.advanceWaterlineAndRetire(
          seq, present ? seq : directEncodeQueue_.presentCompletedSeqIdFast())) {
    return;
  }
  std::uint64_t piggySeq = seq;
  {
    std::lock_guard lock(completionMutex_);
    std::uint64_t cur = completedSeqId_.load(std::memory_order_acquire);
    while (seq > cur && !completedSeqId_.compare_exchange_weak(cur, seq, std::memory_order_acq_rel,
                                                               std::memory_order_acquire)) {
    }
    const bool failOrStopped = queryPendingTerminal_.load(std::memory_order_seq_cst) ||
                               directEncodeQueue_.isStoppedOrFailStoppedFast();
    if (!failOrStopped) {
      const std::uint64_t bestSeq = completedSeqId_.load(std::memory_order_acquire);
      piggySeq = zeroWorkPiggyback_.drainEligible(bestSeq, false);
    } else {
      zeroWorkPiggyback_.clear();
    }
    if (present) {
      perf::countCompletedPresentOrdinal();
      presentCompletedSeqId_ =
          direct_wire::advanceWatermark(direct_wire::ChunkSeqId{presentCompletedSeqId_},
                                        direct_wire::ChunkSeqId{seq})
              .value;
      completedPresentOrdinal_ =
          direct_wire::advanceWatermark(direct_wire::PresentOrdinal{completedPresentOrdinal_},
                                        direct_wire::PresentOrdinal{ordinal})
              .value;
      completedPresentOrdinalAtomic_.store(completedPresentOrdinal_, std::memory_order_release);
      directEncodeQueue_.publishCompletedPresentOrdinal(completedPresentOrdinal_);
    }
  }
  std::uint64_t reclaimSeq = seq;
  while (piggySeq > reclaimSeq) {
    if (queryPendingTerminal_.load(std::memory_order_seq_cst) ||
        directEncodeQueue_.isStoppedOrFailStoppedFast()) {
      break;
    }
    if (!directEncodeQueue_.advanceWaterlineAndRetire(
            piggySeq, directEncodeQueue_.presentCompletedSeqIdFast())) {
      break;
    }
    reclaimSeq = piggySeq;
    std::lock_guard lock(completionMutex_);
    if (queryPendingTerminal_.load(std::memory_order_seq_cst) ||
        directEncodeQueue_.isStoppedOrFailStoppedFast()) {
      break;
    }
    std::uint64_t piggyCur = completedSeqId_.load(std::memory_order_acquire);
    while (reclaimSeq > piggyCur &&
           !completedSeqId_.compare_exchange_weak(piggyCur, reclaimSeq, std::memory_order_acq_rel,
                                                  std::memory_order_acquire)) {
    }
    piggySeq =
        zeroWorkPiggyback_.drainEligible(completedSeqId_.load(std::memory_order_acquire), false);
  }
  presentCompletedCv_.notify_all();
  // Pool reclamation is independently thread-safe (HandleArena + HeapManager +
  // ResidencySetTracker) and runs outside both completionMutex_ and CommandQueue::mutex_.
  pool_.reclaimCompleted(reclaimSeq);
  if (metal4_) {
    pool_.reclaimRetiredReadbackStaging(metal4_->completedSeqLockFree());
  }
  if (tracing::enabled()) {
    tracing::observe(tracing::Category::Completion, tracing::EventId::Retire,
                     tracing::owner_id(&directEncodeQueue_), reclaimSeq);
    tracing::counter(tracing::Category::Queue, tracing::Metric::QueueCompleted, reclaimSeq,
                     tracing::owner_id(&directEncodeQueue_), reclaimSeq);
  }
}

void CommandQueue::resetDirectEncodeState(const direct_wire::DirectEncodeDefaults& defaults) {
  if (!drainDirectEncodeQueue()) return;
  clearActiveOcclusionScope();
  {
    std::lock_guard lock(mutex_);
    directEncodeDefaults_ = defaults;
  }
  directEncodeResetPending_.store(true, std::memory_order_release);
}

core::PresentId CommandQueue::registerPresenter(std::shared_ptr<Presenter> presenter) noexcept {
  if (!presenter) {
    return {};
  }
  try {
    std::lock_guard lock(presenterRegistryMutex_);
    std::uint32_t slotIndex = 0;
    if (presenterFreeHead_ >= 0) {
      slotIndex = static_cast<std::uint32_t>(presenterFreeHead_);
      presenterFreeHead_ = presenterSlots_[slotIndex].nextFree;
      presenterSlots_[slotIndex].nextFree = -1;
    } else {
      slotIndex = static_cast<std::uint32_t>(presenterSlots_.size());
      presenterSlots_.emplace_back();
    }
    auto& slot = presenterSlots_[slotIndex];
    slot.presenter = std::move(presenter);
    // Generation is bumped on free; the current value is what the caller
    // observes for this allocation lifetime.
    return core::PresentId{encodePresentId(slotIndex, slot.generation)};
  } catch (...) {
    return {};
  }
}

void CommandQueue::unregisterPresenter(core::PresentId id) noexcept {
  if (!id) {
    return;
  }
  std::shared_ptr<Presenter> dropped;
  try {
    std::lock_guard lock(presenterRegistryMutex_);
    const std::uint32_t slotIndex = decodePresentIdSlot(id);
    if (slotIndex >= presenterSlots_.size()) {
      return;
    }
    auto& slot = presenterSlots_[slotIndex];
    if (slot.generation != decodePresentIdGeneration(id)) {
      return;
    }
    dropped = std::move(slot.presenter);
    // Bump generation so any in-flight PresentId carrying the old value
    // resolves to nullptr in lookupPresenter — the encoder will skip the
    // present rather than reach into a destroyed Presenter.
    ++slot.generation;
    slot.nextFree = presenterFreeHead_;
    presenterFreeHead_ = static_cast<std::int32_t>(slotIndex);
  } catch (...) {
    // A synchronization-runtime failure cannot escape a cold C ABI teardown.
    // No slot state was changed if mutex acquisition failed.
  }
  dropped.reset();
}

std::shared_ptr<Presenter> CommandQueue::lookupPresenter(core::PresentId id) const {
  if (!id) {
    return nullptr;
  }
  std::lock_guard lock(presenterRegistryMutex_);
  const std::uint32_t slotIndex = decodePresentIdSlot(id);
  if (slotIndex >= presenterSlots_.size()) {
    return nullptr;
  }
  const auto& slot = presenterSlots_[slotIndex];
  if (slot.generation != decodePresentIdGeneration(id)) {
    return nullptr;
  }
  return slot.presenter;
}

}  // namespace dxmt9
