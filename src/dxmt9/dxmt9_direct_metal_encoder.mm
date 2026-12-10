#import <Metal/Metal.h>

#include "dxmt9_direct_metal_backend_internal.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_presenter.hpp"
#include "dxmt9_direct_wire_error.hpp"
#include "dxmt9_perf_counters.hpp"

#include <algorithm>

namespace dxmt9::direct_wire {

std::unique_ptr<DirectMetalBackendOps> createMetalDirectBackendOps(CommandQueue& queue) {
  return std::make_unique<MetalDirectBackendOps>(queue);
}

void MetalDirectBackendOps::beginChunk(std::uint64_t seq, bool counters, bool signposts) {
  cachedDrawAdapter_ = lookupDirectDrawResourceAdapter(queue_);
  cachedQueryAdapter_ = lookupDirectQueryIssueAdapter(queue_);
  cachedPresentAdapter_ = lookupDirectPresentDescAdapter(queue_);
  const std::uint64_t newEpoch = cachedDrawAdapter_.metadataEpoch
      ? cachedDrawAdapter_.metadataEpoch(cachedDrawAdapter_.userdata)
      : 0u;
  const bool retainMetadata = newEpoch != 0u &&
      newEpoch == lastMetadataEpoch_ &&
      cachedDrawAdapter_.userdata == lastMetadataUserdata_;
  lastMetadataUserdata_ = cachedDrawAdapter_.userdata;
  lastMetadataEpoch_ = newEpoch;
  chunkSnapshotsBound_ = false;
  inStreamBufferOverrides_.clear();
  if (!retainMetadata) {
    cachedVsHandle_ = cachedPsHandle_ = cachedDeclHandle_ = cachedIbHandle_ = {};
    cachedVsRef_ = {};
    cachedPsRef_ = {};
    cachedVsUsage_ = {};
    cachedPsUsage_ = {};
    cachedVsUsageValid_ = false;
    cachedPsUsageValid_ = false;
    cachedDeclSnapshot_ = {};
    cachedConsumedStreams_ = 1u;
    cachedLastDeclLayoutValid_ = false;
    cachedIbType_ = core::IndexType::UInt16;
    cachedTexLodHandles_ = {};
    cachedTexLods_ = {};
  }
  cachedIbBuffer_ = {};
  cachedIbOffset_ = 0;
  cachedIbSize_ = 0;
  cachedIbGpuAddr_ = 0;
  cachedIbContents_ = nullptr;
  cachedIbViewValid_ = false;
  cachedStageInValid_ = false;
  cachedStreamFrequencies_ = {};
  cachedInstances_ = 1u;
  cachedStreamFreqValid_ = false;
  cachedVsBoolMask_ = 0u;
  cachedPsBoolMask_ = 0u;
  cachedVsBoolValid_ = false;
  cachedPsBoolValid_ = false;
  activeSeqId_ = seq;
  countersEnabled_ = counters;
  signpostsEnabled_ = signposts;
  committedSubCbs_ = 0;
  activeChunkHasPresent_ = false;
  stagedPresentPending_ = false;
  failed_ = false;
  if (!deferredTailSeq_) {
    committedPrefixFence_ = {};
    if (!activeCommandBuffer_ && !activeMetal4_.valid()) {
      activeCbHasEncodedWork_ = false;
    }
    chunkPrefixFailed_.reset();
  }
  if (queue_.usesMetal4()) {
    if (activeMetal4_.valid()) {
      const auto uploads = queue_.flushInitializerUploads();
      if (uploads.didFlush && uploads.event && uploads.value) {
        if (renderPassOpen_) closeRenderPass();
        if (!commitSubCommandBuffer(false, seq, false, 0)) {
          failed_ = true;
          return;
        }
        pendingMetal4InitEvent_ = uploads.event.handle;
        pendingMetal4InitValue_ = uploads.value;
      }
    }
  } else if (activeCommandBuffer_) {
    // A later chunk (or a chunk merging onto an orphan inline upload CB) may
    // introduce freshly initialized resources. Order those uploads too.
    const auto uploads = queue_.flushInitializerUploads();
    // No new uploads means this CB already waits on the returned old value.
    if (uploads.didFlush && uploads.event && uploads.value) {
      if (renderPassOpen_) closeRenderPass();
      [metal_direct::mtlCommandBuffer(activeCommandBuffer_)
          encodeWaitForEvent:metal_direct::mtlEvent(uploads.event.handle)
                       value:uploads.value];
    }
  }
}

bool MetalDirectBackendOps::flushDeferredTail(std::uint64_t seq) {
  if (!deferredTailSeq_) return true;
  deferTailCommit_ = false;
  return commitSubCommandBuffer(true, std::max(seq, deferredTailSeq_), false, 0);
}

bool MetalDirectBackendOps::ensureActiveCommandBuffer() {
  if (failed_) return logDirectWireFailure(activeSeqId_);
  if (queue_.usesMetal4()) {
    if (activeMetal4_.valid()) return true;
    const auto uploads = queue_.flushInitializerUploads();
    if (uploads.event && uploads.value) {
      pendingMetal4InitEvent_ = uploads.event.handle;
      pendingMetal4InitValue_ = uploads.value;
    }
    activeMetal4_ = queue_.metal4()->beginCommandBuffer();
    if (!activeMetal4_.valid()) {
      failed_ = true;
      return logDirectWireFailure(activeSeqId_);
    }
    resetIntraCbHazardState();
    return true;
  }
  if (activeCommandBuffer_) return true;
  const auto uploads = queue_.flushInitializerUploads();
  activeCommandBufferOwner_ = queue_.newUnretainedCommandBuffer();
  activeCommandBuffer_ = WMT::CommandBuffer{activeCommandBufferOwner_.handle};
  if (!activeCommandBuffer_) {
    failed_ = true;
    return logDirectWireFailure(activeSeqId_);
  }
  resetIntraCbHazardState();
  queue_.encodeCrossCbWait(activeCommandBuffer_);
  if (uploads.event && uploads.value) {
    [metal_direct::mtlCommandBuffer(activeCommandBuffer_)
        encodeWaitForEvent:metal_direct::mtlEvent(uploads.event.handle)
                     value:uploads.value];
  }
  return true;
}

void MetalDirectBackendOps::resolveOcclusionContributions(
    const std::vector<OcclusionContribution>& contributions,
    bool completedOk) noexcept {
  for (const auto& c : contributions) {
    if (!completedOk) c.scope->fail();
    for (std::size_t i = 0; i < c.scope->count; ++i) {
      if (completedOk)
        c.scope->results[i]->add(*c.samples);
      if (c.scope->results[i]->pending.fetch_sub(
              1, std::memory_order_acq_rel) == 1u) {
        c.scope->results[i]->publishToSharedSlot();
      }
    }
  }
}

void MetalDirectBackendOps::returnVisibilityBuffersToPool(
    const std::shared_ptr<VisibilityBufferPool>& pool,
    std::vector<VisibilityBufferSlice>&& buffers) noexcept {
  if (!pool || buffers.empty()) return;
  constexpr std::size_t kMaxPooledVisibilityBuffers = 16u;
  std::lock_guard lock(pool->mutex);
  for (auto& buf : buffers) {
    if (pool->freeList.size() < kMaxPooledVisibilityBuffers && buf.buffer && buf.ptr) {
      pool->freeList.push_back(std::move(buf));
    } else if (pool->residencySet && buf.buffer) {
      pool->residencySet->removeAllocation(buf.buffer.handle);
    }
  }
}

void MetalDirectBackendOps::pinInlineStagingResidency(
    ResidencySetTracker& residency,
    const resources::Pool::StagingCopy& sc) noexcept {
  if (sc.stagingTexture.handle) {
    residency.addAllocation(sc.stagingTexture.handle);
  }
  if (sc.destIsHeapBacked && sc.destHeap.handle) {
    residency.addAllocation(sc.destHeap.handle);
  } else if (sc.destTexture.handle) {
    residency.addAllocation(sc.destTexture.handle);
  }
}

void MetalDirectBackendOps::unpinInlineStagingResidency(
    ResidencySetTracker& residency,
    std::vector<resources::Pool::StagingCopy>& copies) noexcept {
  for (const auto& sc : copies) {
    if (sc.stagingTexture.handle) {
      residency.removeAllocation(sc.stagingTexture.handle);
    }
    if (sc.destIsHeapBacked && sc.destHeap.handle) {
      residency.removeAllocation(sc.destHeap.handle);
    } else if (sc.destTexture.handle) {
      residency.removeAllocation(sc.destTexture.handle);
    }
  }
  copies.clear();
}

bool MetalDirectBackendOps::commitOrphanActiveCommandBuffer() {
  if (queue_.usesMetal4()) {
    if (!activeMetal4_.valid()) {
      return true;
    }
    if (renderPassOpen_) {
      closeRenderPass();
    }
    if (!activeCbHasEncodedWork_ && cbInlineStagingCopies_.empty() &&
        occlusionContributions_.empty() && cbVisibilityBuffers_.empty()) {
      queue_.metal4()->abortCommandBuffer(activeMetal4_);
      pendingMetal4InitEvent_ = NULL_OBJECT_HANDLE;
      pendingMetal4InitValue_ = 0;
      resetIntraCbHazardState();
      return true;
    }
    std::shared_ptr<std::vector<resources::Pool::StagingCopy>> inlineCopies;
    if (!cbInlineStagingCopies_.empty()) {
      inlineCopies = std::make_shared<std::vector<resources::Pool::StagingCopy>>(
          std::move(cbInlineStagingCopies_));
      cbInlineStagingCopies_.clear();
    }
    auto visBuffers = std::move(cbVisibilityBuffers_);
    cbVisibilityBuffers_.clear();
    activeCbVisibility_ = {};
    activeCbVisibilityNextSlot_ = 0;
    const auto visPool = visibilityPool_;
    CommandQueue* queue = &queue_;
    retireCbRingSpans(0u, false, false);
    queue_.commitResidencySetIfDirty();
    queue_.noteOrphanBlitSubmitted();
    lastCommittedMetal4Seq_ = queue_.commitMetal4WithCrossCbSync(
        activeMetal4_, pendingMetal4InitEvent_, pendingMetal4InitValue_,
        NULL_OBJECT_HANDLE, 0.0,
        [inlineCopies, visBuffers = std::move(visBuffers), visPool, queue](
            bool ok, double, double) mutable {
          if (inlineCopies) {
            unpinInlineStagingResidency(queue->residencySet(), *inlineCopies);
          }
          if (!visBuffers.empty()) {
            returnVisibilityBuffersToPool(visPool, std::move(visBuffers));
          }
          queue->completeOrphanBlit(ok);
        });
    pendingMetal4InitEvent_ = NULL_OBJECT_HANDLE;
    pendingMetal4InitValue_ = 0;
    committedPrefixFence_ = {};
    activeCbHasEncodedWork_ = false;
    resetIntraCbHazardState();
    return true;
  }
  if (!activeCommandBuffer_) {
    return true;
  }
  if (renderPassOpen_) {
    closeRenderPass();
  }
  if (!activeCbHasEncodedWork_ && cbInlineStagingCopies_.empty() &&
      occlusionContributions_.empty() && cbVisibilityBuffers_.empty()) {
    activeCommandBuffer_ = {};
    activeCommandBufferOwner_ = {};
    committedPrefixFence_ = {};
    resetIntraCbHazardState();
    return true;
  }
  std::shared_ptr<std::vector<resources::Pool::StagingCopy>> inlineCopies;
  if (!cbInlineStagingCopies_.empty()) {
    inlineCopies = std::make_shared<std::vector<resources::Pool::StagingCopy>>(
        std::move(cbInlineStagingCopies_));
    cbInlineStagingCopies_.clear();
  }
  auto visBuffers = std::move(cbVisibilityBuffers_);
  cbVisibilityBuffers_.clear();
  activeCbVisibility_ = {};
  activeCbVisibilityNextSlot_ = 0;
  const auto visPool = visibilityPool_;
  CommandQueue* queue = &queue_;
  id<MTLCommandBuffer> native = (__bridge id<MTLCommandBuffer>)(void*)activeCommandBuffer_.handle;
  queue_.noteOrphanBlitSubmitted();
  [native addCompletedHandler:^(id<MTLCommandBuffer> completed) {
    const bool ok = completed.status == MTLCommandBufferStatusCompleted;
    if (inlineCopies) {
      unpinInlineStagingResidency(queue->residencySet(), *inlineCopies);
    }
    if (!visBuffers.empty()) {
      auto owned = visBuffers;
      returnVisibilityBuffersToPool(visPool, std::move(owned));
    }
    queue->completeOrphanBlit(ok);
  }];
  retireCbRingSpans(0u, false, false);
  queue_.commitResidencySetIfDirty();
  queue_.commitCommandBufferWithCrossCbSignal(activeCommandBuffer_);
  activeCommandBuffer_ = {};
  activeCommandBufferOwner_ = {};
  committedPrefixFence_ = {};
  activeCbHasEncodedWork_ = false;
  resetIntraCbHazardState();
  return true;
}

bool MetalDirectBackendOps::commitSubCommandBuffer(bool tail, std::uint64_t seq,
    bool present, std::uint64_t ordinal) {
  if (failed_) return logDirectWireFailure(seq);
  if (tail && deferTailCommit_ && !present && !stagedPresentPending_) {
    deferredTailSeq_ = seq;
    return true;
  }
  if (renderPassOpen_) return logDirectWireFailure(seq);
  if (queue_.usesMetal4()) {
    if (!tail) {
      if (activeMetal4_.valid()) {
        const auto contributions = std::move(occlusionContributions_);
        occlusionContributions_.clear();
        auto visBuffers = std::move(cbVisibilityBuffers_);
        cbVisibilityBuffers_.clear();
        activeCbVisibility_ = {};
        activeCbVisibilityNextSlot_ = 0;
        const auto visPool = visibilityPool_;
        const bool recordPerf = countersEnabled_;
        std::shared_ptr<std::vector<resources::Pool::StagingCopy>> inlineCopies;
        if (!cbInlineStagingCopies_.empty()) {
          inlineCopies = std::make_shared<std::vector<resources::Pool::StagingCopy>>(
              std::move(cbInlineStagingCopies_));
          cbInlineStagingCopies_.clear();
        }
        if (!chunkPrefixFailed_) {
          chunkPrefixFailed_ = std::make_shared<std::atomic<bool>>(false);
        }
        const auto prefixFailed = chunkPrefixFailed_;
        CommandQueue* queue = &queue_;
        retireCbRingSpans(seq, false, false);
        queue_.commitResidencySetIfDirty();
        lastCommittedMetal4Seq_ = queue_.commitMetal4WithCrossCbSync(
            activeMetal4_, pendingMetal4InitEvent_, pendingMetal4InitValue_,
            NULL_OBJECT_HANDLE, 0.0,
            [contributions, visBuffers = std::move(visBuffers), visPool, recordPerf,
             inlineCopies, prefixFailed, queue, seq](
                bool ok, double gpuStart, double gpuEnd) mutable {
              if (inlineCopies) {
                unpinInlineStagingResidency(queue->residencySet(), *inlineCopies);
              }
              if (!ok && prefixFailed) {
                prefixFailed->store(true, std::memory_order_release);
              }
              if (!contributions.empty()) {
                resolveOcclusionContributions(contributions, ok);
              }
              if (!visBuffers.empty()) {
                returnVisibilityBuffersToPool(visPool, std::move(visBuffers));
              }
              if (!ok) {
                perf::countGpuCommandBufferError();
                util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                    "Metal 4 GPU prefix failed seq=%llu",
                    static_cast<unsigned long long>(seq));
              } else if (recordPerf && gpuStart > 0.0 && gpuEnd > gpuStart) {
                perf::countGpuCommandBufferTime(
                    static_cast<std::uint64_t>((gpuEnd - gpuStart) * 1.0e9));
              }
            });
        pendingMetal4InitEvent_ = NULL_OBJECT_HANDLE;
        pendingMetal4InitValue_ = 0;
        ++committedSubCbs_;
        activeCbHasEncodedWork_ = false;
        resetIntraCbHazardState();
      }
      return true;
    }
    if (stagedPresentPending_ && activeMetal4_.valid() &&
        (activeCbHasEncodedWork_ || activeCbNeedsIntraFenceWait_)) {
      if (!commitSubCommandBuffer(false, seq, false, 0)) {
        return false;
      }
    }
    if (!ensureActiveCommandBuffer()) return logDirectWireFailure(seq);
    Presenter::Metal4PresentOutput presentOut{};
    if (stagedPresentPending_) {
      auto& desc = stagedPresentPayload_;
      queue_.notePresentDequeued(seq);
      const auto uploadBytes = [this](const void* data, std::size_t bytes) -> std::uint64_t {
        if (!data || bytes == 0u) return 0u;
        WMT::Buffer buf{};
        std::uint64_t off = 0u;
        std::byte* ptr = nullptr;
        if (!reserveConstBump(bytes, 16u, bytes, buf, off, ptr) || !ptr) {
          return 0u;
        }
        std::memcpy(ptr, data, bytes);
        return static_cast<std::uint64_t>([metal_direct::mtlBuffer(buf) gpuAddress]) + off;
      };
      encodePresentMetal4(activeMetal4_, *queue_.metal4(), queue_.pool(),
          queue_.lookupPresenter(desc.presentId), queue_.takeDrawableToken(desc.presentId),
          desc, desc.sourceSurface, seq, activeCbNeedsIntraFenceWait_, uploadBytes,
          presentOut);
      if (perf::enabled() && perf::frameSamplingEnabled()) {
        static thread_local const MetalDirectBackendOps* lastOps = nullptr;
        static thread_local bool hasPrev = false;
        static thread_local perf::CounterSnapshot prev{};
        if (lastOps != this) {
          lastOps = this;
          hasPrev = false;
        }
        const auto curr = perf::snapshot();
        if (hasPrev) perf::emitFrameDelta(ordinal, prev, curr);
        prev = curr;
        hasPrev = true;
      }
      stagedPresentPending_ = false;
    }
    const auto contributions = std::move(occlusionContributions_);
    occlusionContributions_.clear();
    auto visBuffers = std::move(cbVisibilityBuffers_);
    cbVisibilityBuffers_.clear();
    activeCbVisibility_ = {};
    activeCbVisibilityNextSlot_ = 0;
    const auto visPool = visibilityPool_;
    CommandQueue* queue = &queue_;
    const auto prefixFailed = std::move(chunkPrefixFailed_);
    std::shared_ptr<std::vector<resources::Pool::StagingCopy>> inlineCopies;
    if (!cbInlineStagingCopies_.empty()) {
      inlineCopies = std::make_shared<std::vector<resources::Pool::StagingCopy>>(
          std::move(cbInlineStagingCopies_));
      cbInlineStagingCopies_.clear();
    }
    const bool recordPerf = countersEnabled_;
    retireCbRingSpans(seq, true, false);
    queue_.commitResidencySetIfDirty();
    lastCommittedMetal4Seq_ = queue_.commitMetal4WithCrossCbSync(
        activeMetal4_, pendingMetal4InitEvent_, pendingMetal4InitValue_,
        presentOut.drawable.handle, presentOut.minPresentDuration,
        [contributions, visBuffers = std::move(visBuffers), visPool, queue, prefixFailed,
         inlineCopies, recordPerf, seq, present, ordinal](
            bool selfOk, double gpuStart, double gpuEnd) mutable {
          if (inlineCopies) {
            unpinInlineStagingResidency(queue->residencySet(), *inlineCopies);
          }
          if (!contributions.empty()) {
            resolveOcclusionContributions(contributions, selfOk);
          }
          if (!visBuffers.empty()) {
            returnVisibilityBuffersToPool(visPool, std::move(visBuffers));
          }
          if (!selfOk) {
            perf::countGpuCommandBufferError();
            util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                "Metal 4 GPU tail failed seq=%llu present=%u ordinal=%llu",
                static_cast<unsigned long long>(seq), present,
                static_cast<unsigned long long>(ordinal));
          } else if (recordPerf && gpuStart > 0.0 && gpuEnd > gpuStart) {
            perf::countGpuCommandBufferTime(
                static_cast<std::uint64_t>((gpuEnd - gpuStart) * 1.0e9));
          }
          const bool prefixLatchOk =
              !prefixFailed || !prefixFailed->load(std::memory_order_acquire);
          queue->completeDirectWireChunk(seq, present, ordinal, selfOk && prefixLatchOk);
        });
    pendingMetal4InitEvent_ = NULL_OBJECT_HANDLE;
    pendingMetal4InitValue_ = 0;
    committedPrefixFence_ = {};
    chunkPrefixFailed_.reset();
    activeCbHasEncodedWork_ = false;
    resetIntraCbHazardState();
    deferredTailSeq_ = 0;
    ++committedSubCbs_;
    return true;
  }
  if (!tail) {
    if (activeCommandBuffer_) {
      const auto contributions = std::move(occlusionContributions_);
      occlusionContributions_.clear();
      auto visBuffers = std::move(cbVisibilityBuffers_);
      cbVisibilityBuffers_.clear();
      activeCbVisibility_ = {};
      activeCbVisibilityNextSlot_ = 0;
      const auto visPool = visibilityPool_;
      const bool recordPerf = countersEnabled_;
      std::shared_ptr<std::vector<resources::Pool::StagingCopy>> inlineCopies;
      if (!cbInlineStagingCopies_.empty()) {
        inlineCopies = std::make_shared<std::vector<resources::Pool::StagingCopy>>(
            std::move(cbInlineStagingCopies_));
        cbInlineStagingCopies_.clear();
      }
      if (!chunkPrefixFailed_) {
        chunkPrefixFailed_ = std::make_shared<std::atomic<bool>>(false);
      }
      const auto prefixFailed = chunkPrefixFailed_;
      CommandQueue* queue = &queue_;
      id<MTLCommandBuffer> native = (__bridge id<MTLCommandBuffer>)(void*)activeCommandBuffer_.handle;
      [native addCompletedHandler:^(id<MTLCommandBuffer> completed) {
        const bool ok = completed.status == MTLCommandBufferStatusCompleted;
        if (inlineCopies) {
          unpinInlineStagingResidency(queue->residencySet(), *inlineCopies);
        }
        if (!ok && prefixFailed) {
          prefixFailed->store(true, std::memory_order_release);
        }
        if (!contributions.empty()) {
          resolveOcclusionContributions(contributions, ok);
        }
        if (!visBuffers.empty()) {
          auto owned = visBuffers;
          returnVisibilityBuffersToPool(visPool, std::move(owned));
        }
        if (!ok) {
          perf::countGpuCommandBufferError();
          util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
              "GPU prefix failed seq=%llu status=%lu reason=%s",
              static_cast<unsigned long long>(seq), static_cast<unsigned long>(completed.status),
              completed.error.description.UTF8String);
        } else if (recordPerf) {
          const double gpuStart = completed.GPUStartTime;
          const double gpuEnd = completed.GPUEndTime;
          if (gpuStart > 0.0 && gpuEnd > gpuStart)
            perf::countGpuCommandBufferTime(static_cast<std::uint64_t>((gpuEnd - gpuStart) * 1.0e9));
        }
      }];
      retireCbRingSpans(seq, false, false);
      queue_.commitResidencySetIfDirty();
      queue_.commitCommandBufferWithCrossCbSignal(activeCommandBuffer_);
      committedPrefixFence_ = activeCommandBufferOwner_;
      ++committedSubCbs_;
      activeCommandBuffer_ = {};
      activeCommandBufferOwner_ = {};
      activeCbHasEncodedWork_ = false;
      resetIntraCbHazardState();
    }
    return true;
  }
  // Commit accumulated offscreen rendering BEFORE acquiring CAMetalDrawable so
  // the GPU starts offscreen passes immediately while nextDrawable waits or
  // completes on a separate lightweight Present CB.
  if (stagedPresentPending_ && activeCommandBuffer_ &&
      (activeCbHasEncodedWork_ || activeCbNeedsIntraFenceWait_)) {
    if (!commitSubCommandBuffer(false, seq, false, 0)) {
      return false;
    }
  }
  if (!ensureActiveCommandBuffer()) return logDirectWireFailure(seq);
  if (stagedPresentPending_) {
    auto& desc = stagedPresentPayload_;
    queue_.notePresentDequeued(seq);
    encodePresent(activeCommandBuffer_, queue_.pool(), queue_.lookupPresenter(desc.presentId),
        queue_.takeDrawableToken(desc.presentId), desc, desc.sourceSurface, seq);
    if (perf::enabled() && perf::frameSamplingEnabled()) {
      static thread_local const MetalDirectBackendOps* lastOps = nullptr;
      static thread_local bool hasPrev = false;
      static thread_local perf::CounterSnapshot prev{};
      if (lastOps != this) {
        lastOps = this;
        hasPrev = false;
      }
      const auto curr = perf::snapshot();
      if (hasPrev) perf::emitFrameDelta(ordinal, prev, curr);
      prev = curr;
      hasPrev = true;
    }
    stagedPresentPending_ = false;
  }
  const auto contributions = std::move(occlusionContributions_);
  occlusionContributions_.clear();
  auto visBuffers = std::move(cbVisibilityBuffers_);
  cbVisibilityBuffers_.clear();
  activeCbVisibility_ = {};
  activeCbVisibilityNextSlot_ = 0;
  const auto visPool = visibilityPool_;
  CommandQueue* queue = &queue_;
  const auto prefix = committedPrefixFence_;
  const auto prefixFailed = std::move(chunkPrefixFailed_);
  std::shared_ptr<std::vector<resources::Pool::StagingCopy>> inlineCopies;
  if (!cbInlineStagingCopies_.empty()) {
    inlineCopies = std::make_shared<std::vector<resources::Pool::StagingCopy>>(
        std::move(cbInlineStagingCopies_));
    cbInlineStagingCopies_.clear();
  }
  const bool recordPerf = countersEnabled_;
  id<MTLCommandBuffer> native = (__bridge id<MTLCommandBuffer>)(void*)activeCommandBuffer_.handle;
  [native addCompletedHandler:^(id<MTLCommandBuffer> completed) {
    const bool selfOk = completed.status == MTLCommandBufferStatusCompleted;
    if (inlineCopies) {
      unpinInlineStagingResidency(queue->residencySet(), *inlineCopies);
    }
    if (!contributions.empty()) {
      resolveOcclusionContributions(contributions, selfOk);
    }
    if (!visBuffers.empty()) {
      auto owned = visBuffers;
      returnVisibilityBuffersToPool(visPool, std::move(owned));
    }
    if (!selfOk) {
      perf::countGpuCommandBufferError();
      util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
          "GPU tail failed seq=%llu present=%u ordinal=%llu status=%lu reason=%s",
          static_cast<unsigned long long>(seq), present,
          static_cast<unsigned long long>(ordinal), static_cast<unsigned long>(completed.status),
          completed.error.description.UTF8String);
    } else if (recordPerf) {
      const double gpuStart = completed.GPUStartTime;
      const double gpuEnd = completed.GPUEndTime;
      if (gpuStart > 0.0 && gpuEnd > gpuStart)
        perf::countGpuCommandBufferTime(static_cast<std::uint64_t>((gpuEnd - gpuStart) * 1.0e9));
    }
    const bool prefixLatchOk =
        !prefixFailed || !prefixFailed->load(std::memory_order_acquire);
    queue->completeDirectWireChunk(seq, present, ordinal,
        selfOk && prefixLatchOk &&
        (!prefix ||
         [metal_direct::mtlCommandBuffer(WMT::CommandBuffer{prefix.handle}) status] ==
             MTLCommandBufferStatusCompleted));
  }];
  retireCbRingSpans(seq, true, false);
  queue_.commitResidencySetIfDirty();
  queue_.commitCommandBufferWithCrossCbSignal(activeCommandBuffer_);
  activeCommandBuffer_ = {};
  activeCommandBufferOwner_ = {};
  committedPrefixFence_ = {};
  chunkPrefixFailed_.reset();
  activeCbHasEncodedWork_ = false;
  resetIntraCbHazardState();
  deferredTailSeq_ = 0;
  ++committedSubCbs_;
  return true;
}

bool MetalDirectBackendOps::drainCommittedPrefixFence() {
  if (renderPassOpen_) closeRenderPass();
  deferredTailSeq_ = 0;
  deferTailCommit_ = false;
  for (const auto& c : occlusionContributions_) {
    c.scope->fail();
    for (std::size_t i = 0; i < c.scope->count; ++i)
      c.scope->results[i]->pending.fetch_sub(1, std::memory_order_release);
  }
  occlusionContributions_.clear();
  unpinInlineStagingResidency(queue_.residencySet(), cbInlineStagingCopies_);
  cbVisibilityBuffers_.clear();
  activeCbVisibility_ = {};
  activeCbVisibilityNextSlot_ = 0;
  if (queue_.usesMetal4()) {
    queue_.metal4()->abortCommandBuffer(activeMetal4_);
    pendingMetal4InitEvent_ = NULL_OBJECT_HANDLE;
    pendingMetal4InitValue_ = 0;
    activeCbHasEncodedWork_ = false;
    resetIntraCbHazardState();
    chunkPrefixFailed_.reset();
    retireCbRingSpans(0u, false, true);
    queue_.metal4()->waitUntilIdle();
    return true;
  }
  activeCommandBuffer_ = {};
  activeCommandBufferOwner_ = {};
  activeCbHasEncodedWork_ = false;
  resetIntraCbHazardState();
  chunkPrefixFailed_.reset();
  retireCbRingSpans(0u, false, true);
  // A fresh same-queue fence also covers earlier chunks when this chunk
  // failed before its first prefix. It never publishes a successful tail.
  auto fence = committedPrefixFence_;
  if (!fence) {
    fence = queue_.newCommandBuffer();
    if (!fence) return logDirectWireFailure(activeSeqId_);
    WMT::CommandBuffer fenceView{fence.handle};
    queue_.encodeCrossCbWait(fenceView);
    queue_.commitCommandBufferWithCrossCbSignal(fenceView);
  }
  id<MTLCommandBuffer> mtlFence = metal_direct::mtlCommandBuffer(fence);
  [mtlFence waitUntilCompleted];
  committedPrefixFence_ = {};
  return [mtlFence status] == MTLCommandBufferStatusCompleted;
}

} // namespace dxmt9::direct_wire
