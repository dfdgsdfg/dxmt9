// @formal-binding: domain=direct_wire lean=Dxmt9State.BindingShadow tla=formal/tla/direct_wire/DirectWireFailStopRecovery.tla
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "resources/dxmt9_buffer_use_batch.hpp"
#include "dxmt9_command_queue.hpp"
#include "dxmt9_progress_ledger.hpp"
#include "tracing/dxmt9_trace_bindings.hpp"
#include "dxmt9_direct_metal_backend_internal.hpp"
#include "dxmt9_cross_validator_client.hpp"
#include "dxmt9_tbdr_lowering_trace.hpp"
#include "dxmt9_tbdr_validator_client.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "dxmt9_direct_wire_query_adapter.hpp"
#include "dxmt9_query_policy.hpp"
#include "pipeline/dxmt9_archive_prewarm.hpp"
#include "dxmt9_blit_encoders.hpp"
#include "dxmt9_resource_initializer.hpp"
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
  initializer_.reset();
  if (metal4_) {
    metal4_->waitUntilIdle();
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
  std::uint64_t maxEnd = 0u;
  for (const auto& sl : slices) {
    if (sl.size == 0u || sl.srcOffset > patchBytes.size() ||
        sl.size > patchBytes.size() - sl.srcOffset) {
      return false;
    }
    if (sl.dstOffset > std::numeric_limits<std::uint64_t>::max() - sl.size) {
      return false;
    }
    maxEnd = std::max(maxEnd, sl.dstOffset + sl.size);
  }
  metal_base::MtlBufferHandle dstBuffer;
  std::uint64_t dstSubOffset = 0u;
  std::shared_ptr<std::atomic<std::uint32_t>> pendingCounter;
  if (!pool_.prepareManagedGpuPatch(handle.value, 0u, maxEnd, dstBuffer, dstSubOffset,
                                    pendingCounter) ||
      !dstBuffer || !pendingCounter) {
    return false;
  }
  struct ManagedPatchKeepAlive {
    metal_base::MtlBufferHandle dstBuffer;
    ResidencySetTracker* residency = nullptr;
    std::shared_ptr<std::atomic<std::uint32_t>> pendingCounter;
    ~ManagedPatchKeepAlive() {
      if (dstBuffer && residency) {
        residency->removeAllocation(dstBuffer.handle);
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
  keepAlive->pendingCounter = std::move(pendingCounter);

  direct_wire::DirectBufferPatchTask task;
  task.buffer = handle;
  task.dstMetalHandle = dstMetalHandle;
  task.dstSubOffset = dstSubOffset;
  task.dstOffset = dstSubOffset + slices.front().dstOffset;
  task.slices.assign(slices.begin(), slices.end());
  task.bytes.assign(patchBytes.begin(), patchBytes.end());
  task.completionToken = std::move(keepAlive);
  const bool enqueued = directEncodeQueue_.enqueueBufferPatch(std::move(task), waitIfFull);
  if (!enqueued && !waitIfFull && outQueueFull &&
      !directEncodeQueue_.isStoppedOrFailStoppedFast()) {
    *outQueueFull = true;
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

namespace {

bool encodeInlineTextureTrampoline(void* encoderCtx, core::TextureHandle handle,
                                   std::uint32_t level, std::uint32_t width, std::uint32_t height,
                                   std::uint32_t depth, std::uint32_t pitch,
                                   std::uint32_t slicePitch, const std::uint8_t* bytes,
                                   std::size_t byteCount) noexcept {
  auto* ops = static_cast<direct_wire::MetalDirectBackendOps*>(encoderCtx);
  return ops != nullptr &&
         ops->encodeInlineTextureUpload(handle, level, width, height, depth, pitch, slicePitch,
                                        std::span<const std::uint8_t>(bytes, byteCount));
}

}  // namespace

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

namespace {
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
}  // namespace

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
  }
  // C20: wake any waiters blocked on present ordinal boundaries across recovery.
  presentCompletedCv_.notify_all();
  directEncodedSeqId_.store(rebase.directEncodedSeq.value, std::memory_order_release);
  queryPendingTerminal_.store(false, std::memory_order_release);
  orphanCbActive_.store(false, std::memory_order_release);
  const auto submittedOrphans = orphanBlitSubmitted_.load(std::memory_order_acquire);
  orphanBlitCompleted_.store(submittedOrphans, std::memory_order_release);
  directEncodeResetPending_.store(true, std::memory_order_release);
  // C24: CPU-apply queued MANAGED buffer patches before dropping ring slots.
  auto applyDroppedPatch = [](void* poolCtx,
                              const direct_wire::DirectBufferPatchTask& patch) noexcept {
    auto* pool = static_cast<resources::Pool*>(poolCtx);
    if (!pool || !patch.buffer || patch.slices.empty() || patch.bytes.empty()) return;
    (void)pool->applyManagedBufferPatchCpu(patch.buffer.value, patch.slices, patch.bytes);
  };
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
    mergeDirtySnapshotIntoPool(pool_, snap);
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

void CommandQueue::completeDirectWireChunk(std::uint64_t seq, bool present, std::uint64_t ordinal,
                                           bool succeeded) {
  if (tracing::enabled()) {
    tracing::observe(tracing::Category::Completion, tracing::EventId::Completion,
                     tracing::owner_id(&directEncodeQueue_), seq);
  }
  if (!succeeded) {
    {
      std::lock_guard lock(completionMutex_);
      util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                 "completion failed seq=%llu present=%u ordinal=%llu",
                 static_cast<unsigned long long>(seq), present,
                 static_cast<unsigned long long>(ordinal));
      directEncodeQueue_.enterFailStop();
      queryPendingTerminal_.store(true, std::memory_order_release);
      presentOrdinalAborted_ = true;
    }
    presentCompletedCv_.notify_all();
    return;
  }
  if (!directEncodeQueue_.advanceWaterlineAndRetire(
          seq, present ? seq : directEncodeQueue_.presentCompletedSeqIdFast())) {
    return;
  }
  {
    std::lock_guard lock(completionMutex_);
    std::uint64_t cur = completedSeqId_.load(std::memory_order_acquire);
    while (seq > cur && !completedSeqId_.compare_exchange_weak(cur, seq, std::memory_order_acq_rel,
                                                               std::memory_order_acquire)) {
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
      directEncodeQueue_.publishCompletedPresentOrdinal(completedPresentOrdinal_);
    }
  }
  presentCompletedCv_.notify_all();
  // Pool reclamation is independently thread-safe (HandleArena + HeapManager +
  // ResidencySetTracker) and runs outside both completionMutex_ and CommandQueue::mutex_.
  pool_.reclaimCompleted(seq);
  if (tracing::enabled()) {
    tracing::observe(tracing::Category::Completion, tracing::EventId::Retire,
                     tracing::owner_id(&directEncodeQueue_), seq);
    tracing::counter(tracing::Category::Queue, tracing::Metric::QueueCompleted, seq,
                     tracing::owner_id(&directEncodeQueue_), seq);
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

void CommandQueue::runDirectWireEncodeLoop() {
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  auto encoderStorage = std::make_unique<direct_wire::DirectMetalEncoder>();
  auto& encoder = *encoderStorage;
  encoder.state().bindToCurrentThread();
  perf::PresentWork sample{};
  auto* const work = perf::enabled() && perf::frameSamplingEnabled() ? &sample : nullptr;
  perf::PresentWorkScope workScope(work);
  auto opsStorage = std::make_unique<direct_wire::MetalDirectBackendOps>(*this);
  auto& ops = *opsStorage;
  ops.bindEncodeState(&encoder.state());
  const auto certifyMode = direct_wire::runtimeTbdrCertifyMode();
  const auto crossCertifyMode = direct_wire::runtimeCrossCertifyMode();
  const bool anyCertify = certifyMode != direct_wire::RuntimeTbdrCertifyMode::Off ||
                          crossCertifyMode != direct_wire::RuntimeCrossCertifyMode::Off;
  direct_wire::TbdrLoweringSession certifySession{};
  direct_wire::RuntimeCrossCertifyCapture crossCertifyCapture{};
  const auto certifyAndResetSession = [&]() {
    if (!anyCertify || certifySession.empty()) {
      return;
    }
    ops.setLoweringTrace(nullptr);
    ops.setCrossCertifyCapture(nullptr);
    certifySession.finalizeLiveOut();
    const std::string traceText = direct_wire::serializeLoweringTraceV1(certifySession.trace);
    if (certifyMode != direct_wire::RuntimeTbdrCertifyMode::Off) {
      const auto verdict = direct_wire::certifyRuntimeTbdrLoweringTrace(traceText);
      if (!verdict.valid) {
        util::logf(util::LogLevel::Error, "dxmt9-tbdr-certify", "TBDR lowering REJECT: %s",
                   verdict.reason.c_str());
        if (certifyMode == direct_wire::RuntimeTbdrCertifyMode::Strict) {
          std::abort();
        }
      }
    }
    if (crossCertifyMode != direct_wire::RuntimeCrossCertifyMode::Off &&
        !crossCertifyCapture.empty()) {
      (void)direct_wire::certifyRuntimeCrossSession(crossCertifyCapture, traceText,
                                                    crossCertifyMode);
    }
    certifySession.reset();
    crossCertifyCapture.reset();
  };
  direct_wire::DirectQueueItem item;
  std::vector<core::Handle> markBufs, markTexs, markSurfs;
  resources::BufferUseStampBatch markSnaps;
  std::uint64_t firstDeferredSeq = 0, lastDeferredSeq = 0;
  std::uint32_t chunksInOpenCb = 0, passesInOpenCb = 0, inPassQueriesInOpenCb = 0;
  constexpr std::uint32_t kMaxChunksPerCb = 64u;
  constexpr std::uint32_t kMaxPassesPerCb = 64u;
  constexpr std::uint32_t kEarlyKickPasses = 12u;
  constexpr std::uint32_t kMaxInPassQueriesPerCb = 256u;
  constexpr std::uint32_t kDeferredCbTimeoutMs = 3u;
  constexpr std::uint32_t kDeferredCbOpenPassTimeoutMs = 8u;
  const auto retireFailed = [&](std::uint64_t first) {
    directEncodeQueue_.markFailedPrefixDrainedFrom(first);
    const auto progress = directEncodeQueue_.progress();
    directEncodeQueue_.advanceWaterlineAndRetire(progress.completedSeqId,
                                                 progress.presentCompletedSeqId);
  };
  const auto flushDeferred = [&]() -> bool {
    if (!lastDeferredSeq) {
      passesInOpenCb = 0;
      if (!ops.hasActiveCommandBuffer()) {
        if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
          {
            std::lock_guard lock(completionMutex_);
          }
          presentCompletedCv_.notify_all();
        }
        return true;
      }
      if (encoder.state().passOpen && !ops.hasOpenRenderPass()) {
        encoder.noteExternalRenderPassClosed();
      } else if (encoder.state().passOpen) {
        (void)encoder.finishDeferredPass(ops);
        if (const auto deferredStencilElided = ops.takeDeferredUnwrittenStencilElided()) {
          passLoweringUnwrittenStencilElided_.fetch_add(deferredStencilElided,
                                                        std::memory_order_relaxed);
        }
      }
      const bool committed = ops.commitOrphanActiveCommandBuffer();
      orphanCbActive_.store(false, std::memory_order_release);
      {
        std::lock_guard lock(completionMutex_);
      }
      presentCompletedCv_.notify_all();
      return committed;
    }
    if (work) ++work->deferredFlushes;
    const auto first = firstDeferredSeq;
    const auto committedSeq = lastDeferredSeq;
    bool deferredOpenedPass = false;
    const bool passOk = encoder.finishDeferredPass(ops, &deferredOpenedPass);
    if (const auto deferredStencilElided = ops.takeDeferredUnwrittenStencilElided()) {
      passLoweringUnwrittenStencilElided_.fetch_add(deferredStencilElided,
                                                    std::memory_order_relaxed);
    }
    if (deferredOpenedPass) {
      passLoweringOpenedPasses_.fetch_add(1u, std::memory_order_relaxed);
    }
    if (passOk) {
      // W0.5: certify the closed TBDR lowering session BEFORE submitting the CB
      // to Metal so Strict rejection aborts prior to GPU commit (Log mode still
      // proceeds normally to commit and advance waterlines).
      certifyAndResetSession();
    } else if (anyCertify && !certifySession.empty()) {
      ops.setLoweringTrace(nullptr);
      ops.setCrossCertifyCapture(nullptr);
      certifySession.reset();
      crossCertifyCapture.reset();
    }
    const bool ok = passOk && ops.flushDeferredTail(lastDeferredSeq);
    firstDeferredSeq = lastDeferredSeq = 0;
    chunksInOpenCb = passesInOpenCb = inPassQueriesInOpenCb = 0;
    if (!passOk || !ok) {
      if (ops.drainCommittedPrefixFence()) retireFailed(first);
      completeDirectWireChunk(0, false, 0, false);
      return false;
    }
    directEncodeQueue_.markSeqCommitted(committedSeq);
    return true;
  };
  auto flushDeferredTrampoline = [](void* ctx) -> bool {
    return (*static_cast<const decltype(flushDeferred)*>(ctx))();
  };
  struct EncodeThreadScope {
    CommandQueue* self;
    EncodeThreadScope(CommandQueue* q, bool (*fn)(void*), void* ctx) noexcept : self(q) {
      self->encodeThreadFlushFn_ = fn;
      self->encodeThreadFlushCtx_ = ctx;
      self->directEncodeThreadToken_.store(reinterpret_cast<std::uintptr_t>(::pthread_self()),
                                           std::memory_order_release);
    }
    ~EncodeThreadScope() noexcept {
      self->directEncodeThreadToken_.store(0u, std::memory_order_release);
      self->encodeThreadFlushFn_ = nullptr;
      self->encodeThreadFlushCtx_ = nullptr;
    }
  } encodeThreadScope(this, flushDeferredTrampoline,
                      const_cast<void*>(static_cast<const void*>(&flushDeferred)));
  while (true) {
    const auto dequeueStart = perf::PresentWork::start(work);
    if (lastDeferredSeq != 0 || ops.hasActiveCommandBuffer()) {
      const std::uint32_t waitTimeoutMs =
          ops.hasOpenRenderPass() ? kDeferredCbOpenPassTimeoutMs : kDeferredCbTimeoutMs;
      const auto dq = directEncodeQueue_.dequeueNextWireChunkForDeferred(
          item, std::chrono::milliseconds(waitTimeoutMs), lastDeferredSeq);
      if (work) {
        work->dequeueNs += perf::PresentWork::elapsedNs(dequeueStart);
        if (dq == direct_wire::DequeueStatus::Timeout) ++work->timeoutFlushes;
      }
      if (dq == direct_wire::DequeueStatus::FlushRequested ||
          dq == direct_wire::DequeueStatus::Timeout) {
        if (!flushDeferred()) return;
        continue;
      }
      if (dq == direct_wire::DequeueStatus::Stopped) {
        (void)flushDeferred();
        break;
      }
    } else {
      if (!directEncodeQueue_.dequeueNext(item, true)) break;
      if (work) work->dequeueNs += perf::PresentWork::elapsedNs(dequeueStart);
    }
    if (directEncodeResetPending_.exchange(false, std::memory_order_acq_rel)) {
      if (!flushDeferred()) return;
      certifyAndResetSession();
      direct_wire::DirectEncodeDefaults defaults;
      {
        std::lock_guard lock(mutex_);
        defaults = directEncodeDefaults_;
      }
      if (defaults.preserveNonTargetState) {
        encoder.state().applyResetExDefaults(defaults);
      } else {
        encoder.resetState();
        encoder.state().applyDefaults(defaults);
      }
    }
    bool succeeded = false;
    std::uint64_t encodedSeq = 0;
    if (auto* upload = std::get_if<direct_wire::DirectBufferUploadTask>(&item.payload)) {
      bool valid = true;
      for (const auto& c : upload->copies) {
        if (c.srcOffset > upload->ringCapacity || c.size > upload->ringCapacity - c.srcOffset ||
            (c.size != 0u && (!c.dst || !upload->ringData))) {
          valid = false;
          break;
        }
        if (c.size != 0u) {
          std::memcpy(c.dst, upload->ringData + c.srcOffset, c.size);
        }
      }
      if (valid) {
        upload->replayToken.release();
        if (upload->ringHeader && upload->advanceConsumerCursor != d3d9::kSharedUploadNoAdvance) {
          if (upload->consumerTracker) {
            upload->consumerTracker->completeNonDeferredUpload(upload->advanceConsumerCursor,
                                                               upload->ringHeader);
          } else {
            std::uint64_t prev =
                __atomic_load_n(&upload->ringHeader->consumerCursor, __ATOMIC_RELAXED);
            while (upload->advanceConsumerCursor > prev &&
                   !__atomic_compare_exchange_n(&upload->ringHeader->consumerCursor, &prev,
                                                upload->advanceConsumerCursor, /*weak=*/true,
                                                __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            }
          }
        }
        succeeded = true;
      } else {
        if (upload->ringHeader) {
          __atomic_store_n(&upload->ringHeader->failStop, 1u, __ATOMIC_RELEASE);
        }
        succeeded = false;
      }
    } else if (auto* texUpload = std::get_if<direct_wire::DirectTextureUploadTask>(&item.payload)) {
      if (texUpload->inlineApplyFn) {
        if (anyCertify && !certifySession.empty()) {
          if (encoder.state().passOpen && !encoder.finishDeferredPass(ops)) {
            ops.setLoweringTrace(nullptr);
            ops.setCrossCertifyCapture(nullptr);
            certifySession.reset();
            crossCertifyCapture.reset();
            completeDirectWireChunk(0, false, 0, false);
            return;
          }
          certifyAndResetSession();
          ops.setLoweringTrace(nullptr);
          ops.setCrossCertifyCapture(nullptr);
        }
        succeeded =
            texUpload->inlineApplyFn(texUpload->applyCtx, &encodeInlineTextureTrampoline, &ops);
        if (encoder.state().passOpen && !ops.hasOpenRenderPass()) {
          encoder.noteExternalRenderPassClosed();
        }
        if (succeeded && ops.hasActiveCommandBuffer()) {
          // Bound coalesced inline uploads per CB so level-loading storms (1000+
          // textures) flush incrementally instead of exceeding the GPU watchdog.
          ++passesInOpenCb;
          if (lastDeferredSeq == 0) {
            orphanCbActive_.store(true, std::memory_order_release);
          }
          if (passesInOpenCb >= kMaxPassesPerCb) {
            if (!flushDeferred()) return;
          }
        }
      } else {
        if (!flushDeferred()) return;
        succeeded = texUpload->applyFn && texUpload->applyFn(texUpload->applyCtx);
      }
      if (!succeeded && texUpload->recoverOnFailStopFn != nullptr) {
        std::lock_guard lock(failedTexUploadsMutex_);
        failedTexUploads_.push_back(std::move(*texUpload));
      }
    } else if (auto* bufPatch = std::get_if<direct_wire::DirectBufferPatchTask>(&item.payload)) {
      if (anyCertify && !certifySession.empty()) {
        if (encoder.state().passOpen && !encoder.finishDeferredPass(ops)) {
          ops.setLoweringTrace(nullptr);
          ops.setCrossCertifyCapture(nullptr);
          certifySession.reset();
          crossCertifyCapture.reset();
          completeDirectWireChunk(0, false, 0, false);
          return;
        }
        certifyAndResetSession();
        ops.setLoweringTrace(nullptr);
        ops.setCrossCertifyCapture(nullptr);
      }
      succeeded = ops.encodeInlineBufferPatch(
          bufPatch->buffer, bufPatch->dstMetalHandle, bufPatch->dstSubOffset, bufPatch->dstOffset,
          bufPatch->slices, bufPatch->bytes, std::move(bufPatch->completionToken));
      if (encoder.state().passOpen && !ops.hasOpenRenderPass()) {
        encoder.noteExternalRenderPassClosed();
      }
      if (succeeded && ops.hasActiveCommandBuffer()) {
        ++passesInOpenCb;
        if (lastDeferredSeq == 0) {
          orphanCbActive_.store(true, std::memory_order_release);
        }
        if (passesInOpenCb >= kMaxPassesPerCb) {
          if (!flushDeferred()) return;
        }
      }
    } else {
      ops.syncSharedConstRingBinding();
      auto& chunk = std::get<direct_wire::ValidatedWireChunk>(item.payload);
      tracing::TraceScope encodeTrace;
      if (tracing::enabled()) {
        encodeTrace =
            tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Encode),
                                static_cast<std::uint16_t>(tracing::EventId::EncodeBegin),
                                static_cast<std::uint16_t>(tracing::EventId::EncodeEnd), 0u,
                                chunk.chunkSeqId, tracing::owner_id(&directEncodeQueue_));
      }
      // Stamp before encoding can commit a tail CB and race its completion.
      // Captured backings, not the producer's possibly rotated active backing,
      // own versioned uses (ProducerMarkReclaim / SeqIdSafety).
      markBufs.clear();
      markTexs.clear();
      markSurfs.clear();
      markSnaps.clear();
      auto hasSnapshot = [&](core::Handle h) noexcept -> bool {
        if (chunk.bufferSnapshots.empty()) return false;
        const auto it =
            std::lower_bound(chunk.bufferSnapshots.begin(), chunk.bufferSnapshots.end(), h.value,
                             [](const direct_wire::DirectWireBufferSnapshot& s, std::uint64_t val) {
                               return s.buffer.value < val;
                             });
        return it != chunk.bufferSnapshots.end() && it->buffer == h;
      };
      for (const auto& ref : chunk.handles) {
        switch (ref.kind) {
          case D9C_CHUNK_HANDLE_KIND_BUFFER:
            if (!hasSnapshot(ref.handle)) {
              markBufs.push_back(ref.handle);
            }
            break;
          case D9C_CHUNK_HANDLE_KIND_TEXTURE:
            markTexs.push_back(ref.handle);
            break;
          case D9C_CHUNK_HANDLE_KIND_SURFACE:
            markSurfs.push_back(ref.handle);
            break;
          default:
            break;
        }
      }
      // Inherited bindings (notably implicit swapchain defaults and sticky
      // streams/index/textures) need not appear in this chunk's handle table.
      // Stamp before any tail commits so unretained CBs cannot observe a GC'd
      // backing while open or in flight.
      for (const auto& stream : encoder.state().streams) {
        if (stream.handle) markBufs.push_back(stream.handle);
      }
      if (const auto ib = encoder.state().indexBuffer) {
        markBufs.push_back(ib);
      }
      for (const auto rt : encoder.state().renderTargets) {
        if (rt) markSurfs.push_back(rt);
      }
      if (const auto ds = encoder.state().depthStencil) {
        markSurfs.push_back(ds);
      }
      {
        std::uint32_t boundTexMask = encoder.state().nonNullTextureMask;
        while (boundTexMask != 0u) {
          const auto slot = static_cast<std::size_t>(__builtin_ctz(boundTexMask));
          boundTexMask &= boundTexMask - 1u;
          if (slot < encoder.state().textures.size() && encoder.state().textures[slot]) {
            markTexs.push_back(encoder.state().textures[slot]);
          }
        }
      }
      auto dedupHandles = [](std::vector<core::Handle>& v) {
        if (v.size() <= 1u) return;
        std::sort(v.begin(), v.end(),
                  [](core::Handle a, core::Handle b) { return a.value < b.value; });
        v.erase(std::unique(v.begin(), v.end()), v.end());
      };
      dedupHandles(markBufs);
      dedupHandles(markTexs);
      dedupHandles(markSurfs);
      if (!markBufs.empty()) pool_.markBufferUsesBatch(markBufs, chunk.chunkSeqId);
      if (!markTexs.empty()) pool_.markTextureUsesBatch(markTexs, chunk.chunkSeqId);
      if (!markSurfs.empty()) pool_.markSurfaceUsesBatch(markSurfs, chunk.chunkSeqId);
      for (const auto& snapshot : chunk.bufferSnapshots) {
        if (!snapshot.buffer) continue;
        if (!markSnaps.append(snapshot.buffer, snapshot.backingIdentity, snapshot.offset)) {
          if (!markSnaps.empty()) {
            pool_.markBufferSnapshotUsesBatch(markSnaps, chunk.chunkSeqId);
            markSnaps.clear();
          }
          if (snapshot.backingIdentity == 0 ||
              !markSnaps.append(snapshot.buffer, snapshot.backingIdentity, snapshot.offset)) {
            pool_.markBufferSnapshotUse(
                snapshot.buffer,
                core::DrawBufferBindingSnapshot{.metalHandle = snapshot.backingIdentity,
                                                .contentsAddress = snapshot.contentsAddress,
                                                .gpuAddress = snapshot.gpuAddress,
                                                .baseOffset = snapshot.offset,
                                                .byteSize = snapshot.size,
                                                .contentRevision = snapshot.contentRevision},
                chunk.chunkSeqId);
          }
        }
      }
      for (const auto& up : chunk.inStreamUploads) {
        for (const auto& ov : up.overrides) {
          if (ov.zeroCopyRing || !ov.buffer || !ov.backingIdentity) continue;
          if (!markSnaps.append(ov.buffer, ov.backingIdentity, ov.offset)) {
            if (!markSnaps.empty()) {
              pool_.markBufferSnapshotUsesBatch(markSnaps, chunk.chunkSeqId);
              markSnaps.clear();
            }
            if (!markSnaps.append(ov.buffer, ov.backingIdentity, ov.offset)) {
              pool_.markBufferSnapshotUse(
                  ov.buffer,
                  core::DrawBufferBindingSnapshot{.metalHandle = ov.backingIdentity,
                                                  .contentsAddress = ov.contentsAddress,
                                                  .gpuAddress = ov.gpuAddress,
                                                  .baseOffset = ov.offset,
                                                  .byteSize = ov.size,
                                                  .contentRevision = 0u},
                  chunk.chunkSeqId);
            }
          }
        }
      }
      if (!markSnaps.empty()) {
        pool_.markBufferSnapshotUsesBatch(markSnaps, chunk.chunkSeqId);
        markSnaps.clear();
      }
      direct_wire::DirectEncodeChunkOptions options;
      options.countersEnabled = perf::enabled();
      options.midChunkPolicy = direct_wire::MidChunkCommitPolicy::Off;
      options.passLoweringMode = passLoweringMode();
      const bool canDefer =
          !chunk.hasPresent && !chunk.hasReadback && chunksInOpenCb + 1 < kMaxChunksPerCb &&
          passesInOpenCb < kMaxPassesPerCb && inPassQueriesInOpenCb < kMaxInPassQueriesPerCb &&
          !directEncodeResetPending_.load(std::memory_order_acquire) &&
          !directEncodeQueue_.isFlushRequestedForSeq(chunk.chunkSeqId);
      options.deferEndOfChunkClose = canDefer;
      if (!chunk.hasReadback) {
        (void)directEncodeQueue_.pollSharedCommandIngest();
      }
      std::array<direct_wire::ChunkLookaheadView, 12> lookahead{};
      const std::size_t lookaheadCount = directEncodeQueue_.peekQueuedWireChunkLookahead(lookahead);
      options.lookaheadChunks =
          std::span<const direct_wire::ChunkLookaheadView>(lookahead.data(), lookaheadCount);
      ops.setDeferTailCommit(canDefer);
      ops.beginChunk(chunk.chunkSeqId, options.countersEnabled, options.passLoweringMode);
      if (encoder.state().passOpen && !ops.hasOpenRenderPass())
        encoder.noteExternalRenderPassClosed();
      if (anyCertify) {
        if (!chunk.sectionsValidated && chunk.deferredValidateFn) {
          if (chunk.deferredValidateFn(
                  std::span<const std::byte>(chunk.slab.data(), chunk.slab.size()),
                  chunk.recordCount, chunk.handleCount, chunk.producerIdentity)) {
            chunk.sectionsValidated = true;
          }
        }
        certifySession.snapshotInitialSurfaces(chunk, encoder.state(), ops);
        const std::uint64_t opIdBase = certifySession.allocOpIdBase(chunk.recordCount);
        (void)direct_wire::extractD3d9ChunkOpsFromWire(chunk, encoder.state(), ops, opIdBase,
                                                       certifySession);
        options.traceLowering = true;
        options.traceOpIdBase = opIdBase;
        ops.setLoweringTrace(&certifySession.trace);
        ops.setCrossCertifyCapture(crossCertifyMode != direct_wire::RuntimeCrossCertifyMode::Off
                                       ? &crossCertifyCapture
                                       : nullptr);
      }
      const auto encodeStart = perf::PresentWork::start(work);
      const auto result = encoder.encodeWireChunk(chunk, ops, options);
      if (anyCertify) {
        if (result.succeeded && !encoder.state().passOpen &&
            !encoder.state().pendingClear.aspects && options.lookaheadChunks.empty()) {
          certifyAndResetSession();
        } else if (!result.succeeded) {
          ops.setLoweringTrace(nullptr);
          ops.setCrossCertifyCapture(nullptr);
          certifySession.reset();
          crossCertifyCapture.reset();
        }
      }
      ops.publishDrawCounters();
      if (work) {
        ++work->chunks;
        work->encodeNs += perf::PresentWork::elapsedNs(encodeStart);
        if (chunk.hasPresent && result.succeeded) work->emitAndReset(chunk.presentOrdinal);
      }
      passLoweringOpenedPasses_.fetch_add(result.openedPasses, std::memory_order_relaxed);
      passLoweringDiscardedColor_.fetch_add(result.discardedColorStores, std::memory_order_relaxed);
      passLoweringDiscardedDepth_.fetch_add(result.discardedDepthStores, std::memory_order_relaxed);
      passLoweringDiscardedStencil_.fetch_add(result.discardedStencilStores,
                                              std::memory_order_relaxed);
      passLoweringHoistedShadows_.fetch_add(result.hoistedShadowPasses, std::memory_order_relaxed);
      passLoweringCoalescedSplits_.fetch_add(result.coalescedSplitPasses,
                                             std::memory_order_relaxed);
      passLoweringFusedSubpasses_.fetch_add(result.fusedSubpasses, std::memory_order_relaxed);
      passLoweringElidedSubpassStores_.fetch_add(result.elidedSubpassStores,
                                                 std::memory_order_relaxed);
      passLoweringSubpassBlockedUmaConst_.fetch_add(result.subpassBlockedUmaConstIslands,
                                                    std::memory_order_relaxed);
      passLoweringFullscreenOverwriteLoads_.fetch_add(result.fullscreenOverwriteDontCareLoads,
                                                      std::memory_order_relaxed);
      passLoweringStrippedColorAttachments_.fetch_add(result.strippedColorAttachments,
                                                      std::memory_order_relaxed);
      passLoweringUnwrittenStencilElided_.fetch_add(
          result.unwrittenStencilElided + ops.takeDeferredUnwrittenStencilElided(),
          std::memory_order_relaxed);
      passLoweringDeadDrawsSkipped_.fetch_add(result.deadDrawsSkipped, std::memory_order_relaxed);
      passLoweringDeadClearPassesCulled_.fetch_add(result.deadClearPassesCulled,
                                                   std::memory_order_relaxed);
      if (options.countersEnabled) {
        if (result.deadDrawsSkipped != 0u) perf::countDeadDrawSkipped(result.deadDrawsSkipped);
        if (result.deadClearPassesCulled != 0u)
          perf::countDeadClearPassCulled(result.deadClearPassesCulled);
      }
      if (options.passLoweringMode == direct_wire::PassLoweringMode::Conservative) {
        passLoweringConservativeChunks_.fetch_add(1u, std::memory_order_relaxed);
      } else {
        passLoweringTbdrChunks_.fetch_add(1u, std::memory_order_relaxed);
      }
      const auto seq = chunk.chunkSeqId;
      encodedSeq = seq;
      direct_wire::DirectWireCompletionRecord completion;
      succeeded = result.succeeded;
      const bool drained = succeeded || result.prefixDrained || ops.drainCommittedPrefixFence();
      if (!chunk.splitForCompletion(completion)) std::terminate();
      if (!succeeded) {
        // C29: restore consumed UpdateTexture dirty snapshots on chunk encode failure
        // so a subsequent Reset + UpdateTexture does not silently drop source changes.
        for (const auto& snap : chunk.updateTextureDirtySnapshots) {
          mergeDirtySnapshotIntoPool(pool_, snap);
        }
        chunk.updateTextureDirtySnapshots.clear();
        util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                   "worker encode failed seq=%llu prefixDrained=%u committed=%u draws=%u passes=%u",
                   static_cast<unsigned long long>(seq), drained, result.committedSubCbs,
                   result.encodedDraws, result.openedPasses);
        completion.terminalFailure = true;
        completion.prefixDrained = drained;
      }
      if (!directEncodeQueue_.recordPendingCompletion(std::move(completion))) std::terminate();
      if (!succeeded) {
        if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
          {
            std::lock_guard lock(completionMutex_);
          }
          presentCompletedCv_.notify_all();
        }
        if (drained) retireFailed(firstDeferredSeq ? firstDeferredSeq : seq);
        firstDeferredSeq = lastDeferredSeq = 0;
        chunksInOpenCb = passesInOpenCb = inPassQueriesInOpenCb = 0;
      } else if (canDefer) {
        if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
          {
            std::lock_guard lock(completionMutex_);
          }
          presentCompletedCv_.notify_all();
        }
        if (!firstDeferredSeq) firstDeferredSeq = seq;
        lastDeferredSeq = seq;
        ++chunksInOpenCb;
        passesInOpenCb += result.openedPasses;
        inPassQueriesInOpenCb += result.inPassQueryIssues;
        if (inPassQueriesInOpenCb >= kMaxInPassQueriesPerCb ||
            (!encoder.state().passOpen && kEarlyKickPasses != 0u &&
             passesInOpenCb >= kEarlyKickPasses && inPassQueriesInOpenCb == 0u)) {
          if (!flushDeferred()) return;
        }
      } else {
        if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
          {
            std::lock_guard lock(completionMutex_);
          }
          presentCompletedCv_.notify_all();
        }
        firstDeferredSeq = lastDeferredSeq = 0;
        chunksInOpenCb = passesInOpenCb = inPassQueriesInOpenCb = 0;
        if (succeeded) {
          directEncodeQueue_.markSeqCommitted(seq);
        }
      }
    }
    if (!succeeded || !directEncodeQueue_.markItemEncoded(item.fifoOrdinal)) {
      if (!flushDeferred()) return;
      completeDirectWireChunk(0, false, 0, false);
      return;
    }
    if (encodedSeq) directEncodedSeqId_.store(encodedSeq, std::memory_order_release);
  }
  (void)flushDeferred();
  if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
    {
      std::lock_guard lock(completionMutex_);
    }
    presentCompletedCv_.notify_all();
  }
  if (directEncodeQueue_.progress().failStop) {
    completeDirectWireChunk(0, false, 0, false);
  } else if (directEncodeQueue_.isStoppedOrFailStoppedFast()) {
    abortPresentOrdinalWaits();
  }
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
