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
  chunkSnapshotsBound_ = false;
  cachedVsHandle_ = cachedPsHandle_ = cachedDeclHandle_ = cachedIbHandle_ = {};
  cachedVsRef_ = {};
  cachedPsRef_ = {};
  cachedVsUsage_ = {};
  cachedPsUsage_ = {};
  cachedVsUsageValid_ = false;
  cachedPsUsageValid_ = false;
  cachedDeclSnapshot_ = {};
  cachedConsumedStreams_ = 1u;
  cachedIbBuffer_ = {};
  cachedIbOffset_ = 0;
  cachedIbSize_ = 0;
  cachedIbContents_ = nullptr;
  cachedIbViewValid_ = false;
  cachedStreamFrequencies_ = {};
  cachedInstances_ = 1u;
  cachedStreamFreqValid_ = false;
  cachedVsBoolMask_ = 0u;
  cachedPsBoolMask_ = 0u;
  cachedVsBoolValid_ = false;
  cachedPsBoolValid_ = false;
  cachedTexLodHandles_ = {};
  cachedTexLods_ = {};
  activeSeqId_ = seq;
  countersEnabled_ = counters;
  signpostsEnabled_ = signposts;
  committedSubCbs_ = 0;
  activeChunkHasPresent_ = false;
  stagedPresentPending_ = false;
  failed_ = false;
  if (!deferredTailSeq_) {
    committedPrefixFence_ = {};
    activeCommandBuffer_ = {};
    activeCommandBufferOwner_ = {};
  } else if (activeCommandBuffer_) {
    // A later chunk may introduce freshly initialized resources even though
    // it reuses the earlier chunk's command buffer. Order those uploads too.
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
  if (activeCommandBuffer_) return true;
  const auto uploads = queue_.flushInitializerUploads();
  activeCommandBufferOwner_ = queue_.newUnretainedCommandBuffer();
  activeCommandBuffer_ = WMT::CommandBuffer{activeCommandBufferOwner_.handle};
  if (!activeCommandBuffer_) {
    failed_ = true;
    return logDirectWireFailure(activeSeqId_);
  }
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

bool MetalDirectBackendOps::commitSubCommandBuffer(bool tail, std::uint64_t seq,
    bool present, std::uint64_t ordinal) {
  if (failed_) return logDirectWireFailure(seq);
  if (tail && deferTailCommit_ && !present && !stagedPresentPending_) {
    deferredTailSeq_ = seq;
    return true;
  }
  if (renderPassOpen_) return logDirectWireFailure(seq);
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
      id<MTLCommandBuffer> native = (__bridge id<MTLCommandBuffer>)(void*)activeCommandBuffer_.handle;
      [native addCompletedHandler:^(id<MTLCommandBuffer> completed) {
        const bool ok = completed.status == MTLCommandBufferStatusCompleted;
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
      retireConstRingCbSpans(seq, false, false);
      queue_.commitResidencySetIfDirty();
      [native commit];
      committedPrefixFence_ = activeCommandBufferOwner_;
      ++committedSubCbs_;
      activeCommandBuffer_ = {};
      activeCommandBufferOwner_ = {};
    }
    return true;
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
  const bool recordPerf = countersEnabled_;
  id<MTLCommandBuffer> native = (__bridge id<MTLCommandBuffer>)(void*)activeCommandBuffer_.handle;
  [native addCompletedHandler:^(id<MTLCommandBuffer> completed) {
    const bool selfOk = completed.status == MTLCommandBufferStatusCompleted;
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
    queue->completeDirectWireChunk(seq, present, ordinal,
        selfOk &&
        (!prefix ||
         [metal_direct::mtlCommandBuffer(WMT::CommandBuffer{prefix.handle}) status] ==
             MTLCommandBufferStatusCompleted));
  }];
  retireConstRingCbSpans(seq, true, false);
  queue_.commitResidencySetIfDirty();
  [native commit];
  activeCommandBuffer_ = {};
  activeCommandBufferOwner_ = {};
  committedPrefixFence_ = {};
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
  cbVisibilityBuffers_.clear();
  activeCbVisibility_ = {};
  activeCbVisibilityNextSlot_ = 0;
  activeCommandBuffer_ = {};
  activeCommandBufferOwner_ = {};
  retireConstRingCbSpans(0u, false, true);
  // A fresh same-queue fence also covers earlier chunks when this chunk
  // failed before its first prefix. It never publishes a successful tail.
  auto fence = committedPrefixFence_;
  if (!fence) {
    fence = queue_.newCommandBuffer();
    if (!fence) return logDirectWireFailure(activeSeqId_);
    [metal_direct::mtlCommandBuffer(fence) commit];
  }
  id<MTLCommandBuffer> mtlFence = metal_direct::mtlCommandBuffer(fence);
  [mtlFence waitUntilCompleted];
  committedPrefixFence_ = {};
  return [mtlFence status] == MTLCommandBufferStatusCompleted;
}

} // namespace dxmt9::direct_wire
