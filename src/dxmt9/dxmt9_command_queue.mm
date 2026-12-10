#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_buffer_use_batch.hpp"
#include "dxmt9_command_queue.hpp"
#include "dxmt9_direct_metal_backend_internal.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_direct_wire_query_adapter.hpp"
#include "dxmt9_query_policy.hpp"
#include "dxmt9_archive_prewarm.hpp"
#include "dxmt9_blit_encoders.hpp"
#include "dxmt9_resource_initializer.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_metal_labels.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9/copy_materialization_ledger.hpp"
#include "util/log/log.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>

namespace dxmt9 {
namespace {
std::atomic<std::uint64_t> gCommandBufferLabelCounter{1};
std::atomic<std::uint64_t> nextQueueIdentity{1};

std::uint32_t vsyncOffDefaultFrameLatency() noexcept {
  static const std::uint32_t value = [] {
    const char* env = std::getenv("DXMT9_VSYNC_OFF_FRAME_LATENCY");
    if (!env || !*env) return core::kDefaultFrameLatency;
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(env, &end, 10);
    if (end == env || parsed == 0ul) return core::kDefaultFrameLatency;
    return static_cast<std::uint32_t>(
        std::clamp<unsigned long>(parsed, 1ul, 3ul));
  }();
  return value;
}
}
CommandQueue::CommandQueue(WMT::Device device, core::BackendLimits limits)
    : queryQueueIdentity_(nextQueueIdentity.fetch_add(1)), device_(device),
      limits_(limits),
      shaderArchive_(archive_prewarm::resolveMode() == archive_prewarm::Mode::Full
          ? shaders::Archive() : shaders::Archive(device, archive_prewarm::resolveArchivePath(
              device, archive_prewarm::resolveMode()))) {
  if (!device_) return;
  const auto mode = archive_prewarm::resolveMode();
  if (mode == archive_prewarm::Mode::Full)
    shaderArchive_.beginAsyncFullLoad(device, archive_prewarm::resolveArchivePath(device, mode));
  else
    archive_prewarm::run(device, shaderArchive_.path(), mode);
  if (!pipeline::shaderSourceDebugEnvIsDefault()) shaderArchive_.poisonSave();
  id<MTLDevice> mtlDev = metal_direct::mtlDevice(device_);
  queue_ = metal_direct::adoptNewRetained<WMT::CommandQueue>([mtlDev newCommandQueue]);
  if (!queue_) return;
  queueView_ = WMT::CommandQueue{queue_.handle};
  crossCbEvent_ = metal_direct::adoptNewRetained<WMT::Event>([mtlDev newEvent]);
  residencySet_.init(device_, queueView_);
  transientArena_.init(device_, &residencySet_);
  pool_.setHasUnifiedMemory([mtlDev hasUnifiedMemory] != NO);
  pool_.setSupportsApple3([mtlDev supportsFamily:MTLGPUFamilyApple3] != NO);
  pool_.setResidencySet(&residencySet_);
  pool_.heapManager().init(device_, pool_.hasUnifiedMemory_, queueView_, &residencySet_);
  if (metal4::metal4Requested() && residencySet_.active()) {
    metal4_ = metal4::Metal4Context::create(device_, &residencySet_);
  }
  initializer_ = std::make_unique<resources::Initializer>(*this, pool_, device_);
  directEncodeThread_ = std::thread([this] { runDirectWireEncodeLoop(); });
}
CommandQueue::~CommandQueue() {
  abortPresentOrdinalWaits();
  if (queue_) (void)drainDirectEncodeQueue();
  directEncodeQueue_.requestShutdown();
  if (directEncodeThread_.joinable()) directEncodeThread_.join();
  initializer_.reset();
  if (metal4_) {
    metal4_->waitUntilIdle();
  }
  transientArena_.purgeAll();
  pool_.purgeAll();
  metal4_.reset();
  residencySet_.shutdown();
}
CommandQueue::TransientBufferReservation CommandQueue::reserveTransientBuffer(
    std::size_t size, std::size_t alignment, std::uint64_t seqId) {
  return transientArena_.reserveBuffer(size, alignment, seqId, completedSeqIdAcquire());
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
void CommandQueue::submitFlush() { (void)drainDirectEncodeQueue(); }
core::HResult CommandQueue::waitForVBlank() { submitFlush(); return core::D3D_OK; }
query::Progress CommandQueue::queryProgress() noexcept {
  const auto p = directEncodeQueue_.queryProgressFast();
  return {queryQueueIdentity_, p.lastAdmittedSeqId, p.completedSeqId, p.failStop};
}
query::EndReceipt CommandQueue::publishQueryEnd() noexcept {
  const auto p = directEncodeQueue_.progress();
  return {queryQueueIdentity_, p.lastAdmittedSeqId, 0};
}
query::Poll CommandQueue::pollQueryFence(const query::EndReceipt& receipt, bool flush) noexcept {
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
void CommandQueue::waitPresentOrdinalBoundary(std::uint64_t ordinal,
    std::uint32_t latency, std::uint32_t, bool displaySyncEnabled) {
  const std::uint32_t effectiveLatency =
      (!displaySyncEnabled && latency == core::kDefaultFrameLatency)
          ? vsyncOffDefaultFrameLatency()
          : latency;
  const auto target = presentOrdinalBoundaryTarget(ordinal, effectiveLatency);
  if (target == 0) return;
  std::unique_lock lock(mutex_);
  if (completedPresentOrdinal_ >= target || presentOrdinalAborted_ || stop_) return;
  perf::countPresentOrdinalBoundaryWait();
  const auto begin = std::chrono::steady_clock::now();
  presentCompletedCv_.wait(lock, [&] {
    return completedPresentOrdinal_ >= target || presentOrdinalAborted_ || stop_;
  });
  perf::countPresentOrdinalBoundaryWaitNs(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - begin).count()));
}
void CommandQueue::abortPresentOrdinalWaits() {
  std::lock_guard lock(mutex_);
  presentOrdinalAborted_ = true;
  presentCompletedCv_.notify_all();
}
void CommandQueue::notePresentDequeued(std::uint64_t) {
  shaderArchive_.notePresent();
}
void CommandQueue::requestSchedulingStopLocked() noexcept {
  queryPendingTerminal_.store(true, std::memory_order_release);
  directEncodeQueue_.enterFailStop();
  presentOrdinalAborted_ = true;
  presentCompletedCv_.notify_all();
}
wsi::QuiescenceDisposition CommandQueue::beginWsiQuiescence() noexcept {
  {
    std::lock_guard lock(mutex_);
    if (stop_) return wsi::QuiescenceDisposition::QueueStopped;
    if (wsiQuiescenceActive_) return wsi::QuiescenceDisposition::AlreadyActive;
    wsiQuiescenceActive_ = true;
  }
  return drainDirectEncodeQueue() ? wsi::QuiescenceDisposition::Complete
      : wsi::QuiescenceDisposition::QueueStopped;
}
wsi::QuiescenceDisposition CommandQueue::beginFinalWsiQuiescence() noexcept {
  return beginWsiQuiescence();
}
void CommandQueue::endWsiQuiescence() noexcept {
  std::lock_guard lock(mutex_);
  wsiQuiescenceActive_ = false;
}
void CommandQueue::uploadTextureLevel(core::TextureHandle handle,
                                        std::uint32_t level,
                                        std::uint32_t width,
                                        std::uint32_t height,
                                        std::uint32_t depth,
                                        std::uint32_t pitch,
                                        std::uint32_t slicePitch,
                                        std::span<const std::uint8_t> bytes) {
  if (initializer_) {
    initializer_->uploadTextureLevel(handle, level, width, height, depth, pitch,
                                     slicePitch, bytes);
  }
}

bool CommandQueue::readbackManagedTextureLevel(
    core::TextureHandle handle,
    std::uint32_t level,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t depth,
    std::uint32_t pitch,
    std::uint32_t slicePitch,
    std::span<std::uint8_t> dst) {
  if (!handle || !queue_ || !pool_.hasUnifiedMemory()) {
    return false;
  }
  if (!drainDirectEncodeQueue()) {
    return false;
  }
  const auto uploads = flushInitializerUploads();
  if (uploads.didFlush && uploads.event && uploads.value > 0) {
    auto cb = newCommandBuffer();
    if (!cb) {
      return false;
    }
    WMT::CommandBuffer cbView{cb.handle};
    encodeCrossCbWait(cbView);
    [metal_direct::mtlCommandBuffer(cbView)
        encodeWaitForEvent:metal_direct::mtlEvent(uploads.event.handle)
                     value:uploads.value];
    commitCommandBufferWithCrossCbSignal(cbView);
    [metal_direct::mtlCommandBuffer(cbView) waitUntilCompleted];
  }
  return pool_.readbackSharedTextureLevel(
      handle, level, width, height, depth, pitch, slicePitch, dst);
}

void CommandQueue::initializeTextureZero(core::TextureHandle handle) {
  if (initializer_) {
    initializer_->initializeTextureZero(handle);
  }
}

core::HResult CommandQueue::generateTextureMipSublevels(core::TextureHandle handle) {
  if (!handle || !queue_) {
    return core::D3DERR_INVALIDCALL;
  }
  if (initializer_) {
    return initializer_->enqueueGenerateMipmaps(handle);
  }
  return core::D3D_OK;
}

CommandQueue::InitializerFlush CommandQueue::flushInitializerUploads() {
  if (!initializer_) {
    return {};
  }
  auto result = initializer_->flushToWait();
  return {result.event, result.value, result.didFlush};
}

namespace {

bool encodeInlineTextureTrampoline(
    void* encoderCtx,
    core::TextureHandle handle,
    std::uint32_t level,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t depth,
    std::uint32_t pitch,
    std::uint32_t slicePitch,
    const std::uint8_t* bytes,
    std::size_t byteCount) noexcept {
  auto* ops = static_cast<direct_wire::MetalDirectBackendOps*>(encoderCtx);
  return ops != nullptr &&
      ops->encodeInlineTextureUpload(
          handle, level, width, height, depth, pitch, slicePitch,
          std::span<const std::uint8_t>(bytes, byteCount));
}

WMT::Reference<WMT::CommandBuffer> finalizeNewCommandBufferDirect(
    id<MTLCommandBuffer> mtlCb) noexcept {
  if (!mtlCb) {
    return {};
  }
  perf::countCommandBuffer();
  // M1: monotonic counter — newCommandBuffer is called from multiple
  // sites (chunk encode, transfers, present split).
  const auto id = gCommandBufferLabelCounter.fetch_add(1, std::memory_order_relaxed);
  [mtlCb setLabel:[NSString stringWithFormat:@"cb_seq_%llu",
                             static_cast<unsigned long long>(id)]];
  return metal_direct::adoptAutoreleasedRetained<WMT::CommandBuffer>(mtlCb);
}

}  // namespace

WMT::Reference<WMT::CommandBuffer> CommandQueue::newCommandBuffer() {
  if (!queue_) {
    return {};
  }
  @autoreleasepool {
    return finalizeNewCommandBufferDirect([metal_direct::mtlCommandQueue(queueView_) commandBuffer]);
  }
}

WMT::Reference<WMT::CommandBuffer> CommandQueue::newUnretainedCommandBuffer() {
  if (!queue_) {
    return {};
  }
  @autoreleasepool {
    return finalizeNewCommandBufferDirect(
        [metal_direct::mtlCommandQueue(queueView_) commandBufferWithUnretainedReferences]);
  }
}

void CommandQueue::encodeCrossCbWait(WMT::CommandBuffer cb) {
  if (!cb || !crossCbEvent_) {
    return;
  }
  std::uint64_t value = 0;
  {
    std::lock_guard lock(crossCbMutex_);
    value = crossCbSignalValue_;
  }
  if (value > 0) {
    [metal_direct::mtlCommandBuffer(cb)
        encodeWaitForEvent:metal_direct::mtlEvent(crossCbEvent_.handle)
                     value:value];
  }
}

void CommandQueue::commitCommandBufferWithCrossCbSignal(WMT::CommandBuffer cb) {
  if (!cb) {
    return;
  }
  id<MTLCommandBuffer> mtlCb = metal_direct::mtlCommandBuffer(cb);
  std::lock_guard lock(crossCbMutex_);
  if (crossCbEvent_) {
    const std::uint64_t signalValue = ++crossCbSignalValue_;
    [mtlCb encodeSignalEvent:metal_direct::mtlEvent(crossCbEvent_.handle)
                       value:signalValue];
  }
  [mtlCb commit];
}

std::uint64_t CommandQueue::commitMetal4WithCrossCbSync(
    metal4::Metal4ActiveRecording& rec,
    obj_handle_t initEvent,
    std::uint64_t initValue,
    obj_handle_t drawable,
    double minPresentDuration,
    metal4::Metal4Context::CommitCompletionFn onComplete) {
  if (!metal4_) {
    return 0;
  }
  std::lock_guard lock(crossCbMutex_);
  const obj_handle_t crossEvent =
      crossCbEvent_ ? crossCbEvent_.handle : NULL_OBJECT_HANDLE;
  const std::uint64_t waitVal = crossCbSignalValue_;
  const std::uint64_t signalVal = crossEvent ? ++crossCbSignalValue_ : 0u;
  return metal4_->commitCommandBuffer(
      rec, crossEvent, waitVal, initEvent, initValue, crossEvent, signalVal,
      drawable, minPresentDuration, std::move(onComplete));
}


bool CommandQueue::drainDirectEncodeQueue() {
  directEncodeQueue_.requestFlush();
  const bool encoded = directEncodeQueue_.waitDrained();
  const auto progress = directEncodeQueue_.progress();
  if (!encoded || progress.failStop) return false;
  const auto target = progress.lastAdmittedSeqId;
  // Every admitted chunk commits a tail CB that publishes this waterline.
  // CPU-only managed mutations are already covered by waitDrained().
  if (completedSeqIdAcquire() < target ||
      orphanCbActive_.load(std::memory_order_acquire) ||
      orphanBlitCompleted_.load(std::memory_order_acquire) <
          orphanBlitSubmitted_.load(std::memory_order_acquire)) {
    directEncodeQueue_.requestFlush();
    std::unique_lock lock(mutex_);
    presentCompletedCv_.wait(lock, [&] {
      return (completedSeqIdAcquire() >= target &&
              !orphanCbActive_.load(std::memory_order_acquire) &&
              orphanBlitCompleted_.load(std::memory_order_acquire) >=
                  orphanBlitSubmitted_.load(std::memory_order_acquire)) ||
             queryPendingTerminal_.load();
    });
  }
  return !directEncodeQueue_.progress().failStop &&
      completedSeqIdAcquire() >= target &&
      !orphanCbActive_.load(std::memory_order_acquire) &&
      orphanBlitCompleted_.load(std::memory_order_acquire) >=
          orphanBlitSubmitted_.load(std::memory_order_acquire);
}

void CommandQueue::noteOrphanBlitSubmitted() noexcept {
  orphanBlitSubmitted_.fetch_add(1, std::memory_order_acq_rel);
}

void CommandQueue::completeOrphanBlit(bool succeeded) noexcept {
  if (!succeeded) {
    completeDirectWireChunk(0, false, 0, false);
    return;
  }
  orphanBlitCompleted_.fetch_add(1, std::memory_order_acq_rel);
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
    std::unique_lock lock(mutex_);
    presentCompletedCv_.wait(lock, [&] {
      return completedSeqIdAcquire() >= waitSeq || queryPendingTerminal_.load();
    });
  }
  return !directEncodeQueue_.isStoppedOrFailStoppedFast() && completedSeqIdAcquire() >= waitSeq;
}

void CommandQueue::completeDirectWireChunk(std::uint64_t seq, bool present,
    std::uint64_t ordinal, bool succeeded) {
  if (!succeeded) {
    std::lock_guard lock(mutex_);
    util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
        "completion failed seq=%llu present=%u ordinal=%llu",
        static_cast<unsigned long long>(seq), present, static_cast<unsigned long long>(ordinal));
    directEncodeQueue_.enterFailStop();
    queryPendingTerminal_.store(true, std::memory_order_release);
    presentOrdinalAborted_ = true;
    presentCompletedCv_.notify_all();
    return;
  }
  if (!directEncodeQueue_.advanceWaterlineAndRetire(seq,
      present ? seq : directEncodeQueue_.presentCompletedSeqIdFast())) {
    return;
  }
  {
    std::lock_guard lock(mutex_);
    if (seq > completedSeqId_.load(std::memory_order_acquire)) {
      completedSeqId_.store(seq, std::memory_order_release);
    }
    if (present) {
      perf::countCompletedPresentOrdinal();
      presentCompletedSeqId_ = std::max(presentCompletedSeqId_, seq);
      completedPresentOrdinal_ = std::max(completedPresentOrdinal_, ordinal);
    }
    pool_.reclaimCompleted(seq);
    transientArena_.reclaim(seq);
  }
  presentCompletedCv_.notify_all();
}

void CommandQueue::resetDirectEncodeState(const direct_wire::DirectEncodeDefaults& defaults) {
  if (!drainDirectEncodeQueue()) return;
  direct_wire::clearDirectWireActiveOcclusionScope(*this);
  {
    std::lock_guard lock(mutex_);
    directEncodeDefaults_ = defaults;
  }
  directEncodeResetPending_.store(true, std::memory_order_release);
}

void CommandQueue::runDirectWireEncodeLoop() {
  direct_wire::DirectMetalEncoder encoder;
  encoder.state().bindToCurrentThread();
  direct_wire::MetalDirectBackendOps ops(*this);
  direct_wire::DirectQueueItem item;
  std::vector<core::Handle> markBufs, markTexs, markSurfs;
  resources::BufferUseStampBatch markSnaps;
  std::uint64_t firstDeferredSeq = 0, lastDeferredSeq = 0;
  std::uint32_t chunksInOpenCb = 0, passesInOpenCb = 0, inPassQueriesInOpenCb = 0;
  static const std::uint32_t kMaxChunksPerCb = []() -> std::uint32_t {
    const auto val = dxmt9::util::getenvU32("DXMT9_MAX_CHUNKS_PER_CB");
    return (val && *val >= 1u) ? *val : 64u;
  }();
  static const std::uint32_t kMaxPassesPerCb = []() -> std::uint32_t {
    const auto val = dxmt9::util::getenvU32("DXMT9_MAX_PASSES_PER_CB");
    return (val && *val >= 1u) ? *val : 64u;
  }();
  static const std::uint32_t kMaxInPassQueriesPerCb = []() -> std::uint32_t {
    const auto val = dxmt9::util::getenvU32("DXMT9_MAX_IN_PASS_QUERIES_PER_CB");
    return (val && *val >= 1u) ? *val : 256u;
  }();
  static const std::uint32_t kDeferredCbTimeoutMs = []() -> std::uint32_t {
    const auto val = dxmt9::util::getenvU32("DXMT9_DEFERRED_CB_TIMEOUT_MS");
    return (val && *val >= 1u) ? *val : 3u;
  }();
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
          std::lock_guard lock(mutex_);
          presentCompletedCv_.notify_all();
        }
        return true;
      }
      if (encoder.state().passOpen && !ops.hasOpenRenderPass()) {
        encoder.noteExternalRenderPassClosed();
      } else if (encoder.state().passOpen) {
        (void)encoder.finishDeferredPass(ops);
      }
      const bool committed = ops.commitOrphanActiveCommandBuffer();
      orphanCbActive_.store(false, std::memory_order_release);
      {
        std::lock_guard lock(mutex_);
        presentCompletedCv_.notify_all();
      }
      return committed;
    }
    const auto first = firstDeferredSeq;
    const auto committedSeq = lastDeferredSeq;
    const bool passOk = encoder.finishDeferredPass(ops);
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
  while (true) {
    if (lastDeferredSeq != 0 || ops.hasActiveCommandBuffer()) {
      const auto dq = directEncodeQueue_.dequeueNextWireChunkForDeferred(
          item, std::chrono::milliseconds(kDeferredCbTimeoutMs),
          lastDeferredSeq, false);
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
    }
    if (directEncodeResetPending_.exchange(false, std::memory_order_acq_rel)) {
      if (!flushDeferred()) return;
      direct_wire::DirectEncodeDefaults defaults;
      {
        std::lock_guard lock(mutex_);
        defaults = directEncodeDefaults_;
      }
      encoder.resetState();
      encoder.state().applyDefaults(defaults);
    }
    bool succeeded = false;
    std::uint64_t encodedSeq = 0;
    if (auto* mutation = std::get_if<direct_wire::DirectManagedMutationTask>(&item.payload)) {
      if (!flushDeferred()) return;
      succeeded = mutation->applyFn && mutation->applyFn(mutation->applyCtx, *mutation);
    } else if (auto* upload = std::get_if<direct_wire::DirectBufferUploadTask>(&item.payload)) {
      bool valid = (upload->advanceConsumerOffset == 0xffffffffu ||
                    upload->advanceConsumerOffset < upload->ringCapacity);
      std::uint64_t copiedBytes = 0u;
      if (valid) {
        for (const auto& c : upload->copies) {
          if (c.srcOffset > upload->ringCapacity ||
              c.size > upload->ringCapacity - c.srcOffset ||
              (c.size != 0u && (!c.dst || !upload->ringData))) {
            valid = false;
            break;
          }
          if (c.size != 0u) {
            std::memcpy(c.dst, upload->ringData + c.srcOffset, c.size);
            copiedBytes += c.size;
          }
        }
      }
      if (valid) {
        if (copiedBytes != 0u) {
          if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
                  dxmt9::core::CopyMaterializationOwner::Unix)) {
            dxmt9::core::CopyMaterializationEvent uploadEvent(
                ledger, dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
                static_cast<std::size_t>(copiedBytes));
          }
        }
        if (upload->ringHeader &&
            upload->advanceConsumerOffset < upload->ringCapacity) {
          __atomic_store_n(&upload->ringHeader->consumerOffset,
                           upload->advanceConsumerOffset, __ATOMIC_RELEASE);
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
        succeeded = texUpload->inlineApplyFn(
            texUpload->applyCtx, &encodeInlineTextureTrampoline, &ops);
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
        if (!flushDeferred()) return;
        succeeded = texUpload->applyFn && texUpload->applyFn(texUpload->applyCtx);
      }
    } else {
      auto& chunk = std::get<direct_wire::ValidatedWireChunk>(item.payload);
      // Stamp before encoding can commit a tail CB and race its completion.
      // Captured backings, not the producer's possibly rotated active backing,
      // own versioned uses (ProducerMarkReclaim / SeqIdSafety).
      markBufs.clear();
      markTexs.clear();
      markSurfs.clear();
      markSnaps.clear();
      for (const auto& ref : chunk.handles) {
        switch (ref.kind) {
          case D9C_CHUNK_HANDLE_KIND_BUFFER:
            if (chunk.bufferSnapshots.empty() ||
                std::none_of(chunk.bufferSnapshots.begin(), chunk.bufferSnapshots.end(),
                    [&](const auto& snapshot) { return snapshot.buffer == ref.handle; })) {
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
      if (!markBufs.empty()) pool_.markBufferUsesBatch(markBufs, chunk.chunkSeqId);
      if (!markTexs.empty()) pool_.markTextureUsesBatch(markTexs, chunk.chunkSeqId);
      if (!markSurfs.empty()) pool_.markSurfaceUsesBatch(markSurfs, chunk.chunkSeqId);
      for (const auto& snapshot : chunk.bufferSnapshots) {
        if (!snapshot.buffer) continue;
        if (!markSnaps.append(snapshot.buffer, snapshot.backingIdentity)) {
          if (!markSnaps.empty()) {
            pool_.markBufferSnapshotUsesBatch(markSnaps, chunk.chunkSeqId);
            markSnaps.clear();
          }
          if (snapshot.backingIdentity == 0 ||
              !markSnaps.append(snapshot.buffer, snapshot.backingIdentity)) {
            pool_.markBufferSnapshotUse(snapshot.buffer,
                core::DrawBufferBindingSnapshot{
                    .metalHandle = snapshot.backingIdentity,
                    .contentsAddress = snapshot.contentsAddress,
                    .gpuAddress = snapshot.gpuAddress,
                    .byteSize = snapshot.size,
                    .contentRevision = snapshot.contentRevision},
                chunk.chunkSeqId);
          }
        }
      }
      for (const auto& up : chunk.inStreamUploads) {
        for (const auto& ov : up.overrides) {
          if (ov.zeroCopyRing || !ov.buffer || !ov.backingIdentity) continue;
          if (!markSnaps.append(ov.buffer, ov.backingIdentity)) {
            if (!markSnaps.empty()) {
              pool_.markBufferSnapshotUsesBatch(markSnaps, chunk.chunkSeqId);
              markSnaps.clear();
            }
            if (!markSnaps.append(ov.buffer, ov.backingIdentity)) {
              pool_.markBufferSnapshotUse(ov.buffer,
                  core::DrawBufferBindingSnapshot{
                      .metalHandle = ov.backingIdentity,
                      .contentsAddress = ov.contentsAddress,
                      .gpuAddress = ov.gpuAddress,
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
      const bool canDefer = !chunk.hasPresent && !chunk.hasReadback &&
          chunksInOpenCb + 1 < kMaxChunksPerCb &&
          passesInOpenCb < kMaxPassesPerCb &&
          inPassQueriesInOpenCb < kMaxInPassQueriesPerCb &&
          !directEncodeResetPending_.load(std::memory_order_acquire) &&
          !directEncodeQueue_.isFlushRequestedForSeq(chunk.chunkSeqId);
      options.deferEndOfChunkClose = canDefer;
      if (!chunk.hasReadback) {
        (void)directEncodeQueue_.pollSharedCommandIngest();
      }
      std::array<direct_wire::ChunkLookaheadView, 4> lookahead{};
      const std::size_t lookaheadCount =
          directEncodeQueue_.peekQueuedWireChunkLookahead(lookahead);
      options.lookaheadChunks = std::span<const direct_wire::ChunkLookaheadView>(
          lookahead.data(), lookaheadCount);
      ops.setDeferTailCommit(canDefer);
      ops.beginChunk(chunk.chunkSeqId, options.countersEnabled, options.signpostsEnabled);
      if (encoder.state().passOpen && !ops.hasOpenRenderPass())
        encoder.noteExternalRenderPassClosed();
      const auto result = encoder.encodeWireChunk(chunk, ops, options);
      const auto seq = chunk.chunkSeqId;
      encodedSeq = seq;
      direct_wire::DirectWireCompletionRecord completion;
      succeeded = result.succeeded;
      const bool drained = succeeded || result.prefixDrained || ops.drainCommittedPrefixFence();
      if (!chunk.splitForCompletion(completion)) std::terminate();
      if (!succeeded) {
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
          std::lock_guard lock(mutex_);
          presentCompletedCv_.notify_all();
        }
        if (drained) retireFailed(firstDeferredSeq ? firstDeferredSeq : seq);
        firstDeferredSeq = lastDeferredSeq = 0;
        chunksInOpenCb = passesInOpenCb = inPassQueriesInOpenCb = 0;
      } else if (canDefer) {
        if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
          std::lock_guard lock(mutex_);
          presentCompletedCv_.notify_all();
        }
        if (!firstDeferredSeq) firstDeferredSeq = seq;
        lastDeferredSeq = seq;
        ++chunksInOpenCb;
        passesInOpenCb += result.openedPasses;
        inPassQueriesInOpenCb += result.inPassQueryIssues;
        if (inPassQueriesInOpenCb >= kMaxInPassQueriesPerCb) {
          if (!flushDeferred()) return;
        }
      } else {
        if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
          std::lock_guard lock(mutex_);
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
    if (encodedSeq)
      directEncodedSeqId_.store(encodedSeq, std::memory_order_release);
  }
  (void)flushDeferred();
  if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
    std::lock_guard lock(mutex_);
    presentCompletedCv_.notify_all();
  }
}


core::PresentId CommandQueue::registerPresenter(Presenter* presenter) noexcept {
  if (!presenter) {
    return {};
  }
  try {
    std::lock_guard lock(presenterRegistryMutex_);
    if (testOnlyFailNextPresenterRegistration_) {
      testOnlyFailNextPresenterRegistration_ = false;
      return {};
    }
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
    slot.presenter = presenter;
    slot.pendingToken.reset();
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
    slot.presenter = nullptr;
    slot.pendingToken.reset();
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
}

Presenter* CommandQueue::lookupPresenter(core::PresentId id) const {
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

void CommandQueue::stashDrawableToken(core::PresentId id,
                                       std::shared_ptr<PresentDrawableToken> token) {
  if (!id) {
    return;
  }
  std::lock_guard lock(presenterRegistryMutex_);
  const std::uint32_t slotIndex = decodePresentIdSlot(id);
  if (slotIndex >= presenterSlots_.size()) {
    return;
  }
  auto& slot = presenterSlots_[slotIndex];
  if (slot.generation != decodePresentIdGeneration(id)) {
    return;
  }
  // Async and sync-on-submit acquisition both use a null token as their
  // normal fallback result. That is not a StashToken transition.
  if (!token) {
    DXMT_ASSERT(!slot.pendingToken.occupied());
    return;
  }
  // TLA+: DrawableToken!StashToken. Never overwrite a token that has not
  // reached the single-use Take transition.
  const bool stashed = slot.pendingToken.stash(std::move(token));
  DXMT_ASSERT(stashed);
  if (!stashed) return;
}

std::shared_ptr<PresentDrawableToken>
CommandQueue::takeDrawableToken(core::PresentId id) {
  if (!id) {
    return {};
  }
  std::lock_guard lock(presenterRegistryMutex_);
  const std::uint32_t slotIndex = decodePresentIdSlot(id);
  if (slotIndex >= presenterSlots_.size()) {
    return {};
  }
  auto& slot = presenterSlots_[slotIndex];
  if (slot.generation != decodePresentIdGeneration(id)) {
    return {};
  }
  // TLA+: DrawableToken!Take / NoUseAfterTake.
  return slot.pendingToken.take();
}


}  // namespace dxmt9
