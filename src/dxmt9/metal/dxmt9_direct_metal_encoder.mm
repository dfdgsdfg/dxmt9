#import <Metal/Metal.h>

#include "dxmt9_direct_metal_backend_internal.hpp"
#include "../metal_base/dxmt9_metal_direct.hpp"
#include "../present/dxmt9_presenter.hpp"
#include "dxmt9_direct_wire_error.hpp"
#include "../perf/dxmt9_perf_counters.hpp"
#include "../tracing/dxmt9_trace.hpp"

#include <algorithm>

namespace dxmt9::direct_wire {

std::unique_ptr<DirectMetalBackendOps> createMetalDirectBackendOps(CommandQueue& queue) {
  return std::make_unique<MetalDirectBackendOps>(queue);
}

void MetalDirectBackendOps::beginChunk(std::uint64_t seq, bool counters, bool signposts,
                                       PassLoweringMode passLoweringMode) {
  passLoweringMode_ = passLoweringMode;
  const std::uint64_t adaptersEpoch = queue_.directAdaptersEpoch();
  if (adaptersEpoch != cachedAdaptersEpoch_) {
    queue_.copyDirectAdapters(cachedDrawAdapter_, cachedQueryAdapter_, cachedPresentAdapter_);
    cachedAdaptersEpoch_ = adaptersEpoch;
  }
  const std::uint64_t newEpoch = cachedDrawAdapter_.metadataEpoch
                                     ? cachedDrawAdapter_.metadataEpoch(cachedDrawAdapter_.userdata)
                                     : 0u;
  const bool retainMetadata = newEpoch != 0u && newEpoch == lastMetadataEpoch_ &&
                              cachedDrawAdapter_.userdata == lastMetadataUserdata_;
  lastMetadataUserdata_ = cachedDrawAdapter_.userdata;
  lastMetadataEpoch_ = newEpoch;
  chunkSnapshotsBound_ = false;
  hasAnySliceOverride_ = false;
  sliceOverrideBloomMask_ = 0u;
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
    if (!activeMetal4_.valid()) {
      activeCbHasEncodedWork_ = false;
    }
    if (chunkPrefixFailed_) {
      releasePrefixFailLatch(chunkPrefixFailed_);
      chunkPrefixFailed_ = nullptr;
    }
  }
  if (activeMetal4_.valid() && queue_.hasPendingInitializerUploads()) {
    if (renderPassOpen_) closeRenderPass();
    closeComputeEncoder();
    if (!commitSubCommandBuffer(false, seq, false, 0)) {
      failed_ = true;
      return;
    }
    const auto uploads = queue_.flushInitializerUploads();
    if (uploads.didFlush) {
      cbHazardTracker_.recordExternalBlit();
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
  if (activeMetal4_.valid()) return true;
  auto* m4 = queue_.metal4();
  if (!m4) {
    failed_ = true;
    return logDirectWireFailure(activeSeqId_);
  }
  const auto uploads = queue_.flushInitializerUploads();
  if (uploads.didFlush) {
    cbHazardTracker_.recordExternalBlit();
  }
  activeMetal4_ = m4->beginCommandBuffer();
  if (!activeMetal4_.valid()) {
    failed_ = true;
    return logDirectWireFailure(activeSeqId_);
  }
  return true;
}

void MetalDirectBackendOps::resolveOcclusionContributions(
    const std::vector<OcclusionContribution>& contributions, bool completedOk) noexcept {
  for (const auto& c : contributions) {
    if (!completedOk) c.scope->fail();
    for (std::size_t i = 0; i < c.scope->count; ++i) {
      if (completedOk) c.scope->results[i]->add(*c.samples);
      if (c.scope->results[i]->pending.fetch_sub(1, std::memory_order_acq_rel) == 1u) {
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

MetalDirectBackendOps::TimestampHeapPool::~TimestampHeapPool() {
  if (@available(macOS 26.0, *)) {
    std::lock_guard lock(mutex);
    for (void* h : freeList) {
      if (h) {
        [(__bridge id<MTL4CounterHeap>)h release];
      }
    }
    freeList.clear();
  }
}

bool MetalDirectBackendOps::ensureCbTimestampHeap() {
  if (activeCbTimestampHeap_ && activeCbTimestampNextSlot_ < kTimestampSlotsPerHeap) {
    return true;
  }
  if (@available(macOS 26.0, *)) {
    void* heap = nullptr;
    if (timestampHeapPool_) {
      std::lock_guard lock(timestampHeapPool_->mutex);
      if (!timestampHeapPool_->freeList.empty()) {
        heap = timestampHeapPool_->freeList.back();
        timestampHeapPool_->freeList.pop_back();
      }
    }
    if (!heap) {
      @autoreleasepool {
        MTL4CounterHeapDescriptor* desc = [[MTL4CounterHeapDescriptor alloc] init];
        if (desc) {
          desc.type = MTL4CounterHeapTypeTimestamp;
          desc.count = kTimestampSlotsPerHeap;
          NSError* err = nil;
          id<MTL4CounterHeap> created =
              [metal_direct::mtlDevice(queue_.device()) newCounterHeapWithDescriptor:desc
                                                                               error:&err];
          [desc release];
          if (created) {
            heap = (void*)created;  // already retained (+1)
          }
        }
      }
    }
    if (!heap) return false;
    activeCbTimestampHeap_ = heap;
    activeCbTimestampNextSlot_ = 0u;
    cbTimestampHeaps_.push_back(heap);
    return true;
  }
  return false;
}

void MetalDirectBackendOps::recordTimestampQuery(query::TimestampResultRef result, bool inPass,
                                                 std::uint64_t fallbackSeq) noexcept {
  if (!result) return;
  if (@available(macOS 26.0, *)) {
    if (ensureCbTimestampHeap()) {
      const std::size_t slot = activeCbTimestampNextSlot_++;
      id<MTL4CounterHeap> heap = (__bridge id<MTL4CounterHeap>)activeCbTimestampHeap_;
      if (inPass && activeMetal4RenderEncoder_) {
        [(__bridge id<MTL4RenderCommandEncoder>)activeMetal4RenderEncoder_
            writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed
                               afterStage:MTLStageFragment
                                 intoHeap:heap
                                  atIndex:slot];
        timestampContributions_.push_back(
            {std::move(result), activeCbTimestampHeap_, slot, fallbackSeq});
        return;
      }
      if (!inPass && activeMetal4_.commandBuffer) {
        [(__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer writeTimestampIntoHeap:heap
                                                                                    atIndex:slot];
        timestampContributions_.push_back(
            {std::move(result), activeCbTimestampHeap_, slot, fallbackSeq});
        return;
      }
    }
  }
  result->publish(fallbackSeq, true);
}

void MetalDirectBackendOps::beginStageBoundaryTimestamp(void* renderEncoder4,
                                                        std::uint32_t) noexcept {
  activePassStageHeap_ = nullptr;
  activePassStageStartSlot_ = 0u;
  if (!tracing::enabled() || !renderEncoder4) return;
  if (@available(macOS 26.0, *)) {
    if (ensureCbTimestampHeap() && activeCbTimestampNextSlot_ + 1u < kTimestampSlotsPerHeap) {
      const std::size_t startSlot = activeCbTimestampNextSlot_++;
      id<MTL4CounterHeap> heap = (__bridge id<MTL4CounterHeap>)activeCbTimestampHeap_;
      [(__bridge id<MTL4RenderCommandEncoder>)renderEncoder4
          writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed
                             afterStage:MTLStageVertex
                               intoHeap:heap
                                atIndex:startSlot];
      activePassStageHeap_ = activeCbTimestampHeap_;
      activePassStageStartSlot_ = startSlot;
    }
  }
}

void MetalDirectBackendOps::endStageBoundaryTimestamp(void* renderEncoder4,
                                                      std::uint32_t stageKind) noexcept {
  if (!activePassStageHeap_ || !renderEncoder4) {
    activePassStageHeap_ = nullptr;
    return;
  }
  if (@available(macOS 26.0, *)) {
    if (activePassStageHeap_ == activeCbTimestampHeap_ &&
        activeCbTimestampNextSlot_ < kTimestampSlotsPerHeap) {
      const std::size_t endSlot = activeCbTimestampNextSlot_++;
      id<MTL4CounterHeap> heap = (__bridge id<MTL4CounterHeap>)activePassStageHeap_;
      [(__bridge id<MTL4RenderCommandEncoder>)renderEncoder4
          writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed
                             afterStage:MTLStageFragment
                               intoHeap:heap
                                atIndex:endSlot];
      stageBoundarySamples_.push_back(
          {activePassStageHeap_, activePassStageStartSlot_, endSlot, stageKind});
    }
  }
  activePassStageHeap_ = nullptr;
  activePassStageStartSlot_ = 0u;
}

void MetalDirectBackendOps::resolveTimestampContributions(
    const std::shared_ptr<TimestampHeapPool>& pool, std::vector<void*>&& heaps,
    const std::vector<TimestampContribution>& contributions,
    const std::vector<StageBoundarySample>& stageSamples, std::uint64_t queueOwner,
    std::uint64_t seq, std::uint64_t cbTraceId, bool completedOk) noexcept {
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      for (const auto& c : contributions) {
        if (!c.result) continue;
        if (!completedOk || !c.heap) {
          c.result->publish(0u, false);
          continue;
        }
        id<MTL4CounterHeap> heap = (__bridge id<MTL4CounterHeap>)c.heap;
        NSData* resolved = [heap resolveCounterRange:NSMakeRange(c.slot, 1u)];
        std::uint64_t ts = c.fallbackSeq;
        if (resolved && resolved.length >= sizeof(MTL4TimestampHeapEntry)) {
          const auto* entry = static_cast<const MTL4TimestampHeapEntry*>(resolved.bytes);
          if (entry->timestamp != 0u) {
            ts = entry->timestamp;
          }
        }
        c.result->publish(ts, true);
      }
      if (completedOk && tracing::enabled()) {
        for (const auto& st : stageSamples) {
          if (!st.heap || st.endSlot <= st.startSlot) continue;
          id<MTL4CounterHeap> heap = (__bridge id<MTL4CounterHeap>)st.heap;
          const std::size_t count = (st.endSlot - st.startSlot) + 1u;
          NSData* resolved = [heap resolveCounterRange:NSMakeRange(st.startSlot, count)];
          if (resolved && resolved.length >= count * sizeof(MTL4TimestampHeapEntry)) {
            const auto* entries = static_cast<const MTL4TimestampHeapEntry*>(resolved.bytes);
            const std::uint64_t t0 = entries[0].timestamp;
            const std::uint64_t t1 = entries[count - 1u].timestamp;
            tracing::record_gpu_stage_boundary_sample(queueOwner, seq, cbTraceId, st.stageKind, t0,
                                                      t1, true);
          }
        }
      }
      constexpr std::size_t kMaxPooledTimestampHeaps = 8u;
      for (void* rawHeap : heaps) {
        if (!rawHeap) continue;
        id<MTL4CounterHeap> heap = (__bridge id<MTL4CounterHeap>)rawHeap;
        [heap invalidateCounterRange:NSMakeRange(0u, kTimestampSlotsPerHeap)];
        bool returned = false;
        if (pool) {
          std::lock_guard lock(pool->mutex);
          if (pool->freeList.size() < kMaxPooledTimestampHeaps) {
            pool->freeList.push_back(rawHeap);
            returned = true;
          }
        }
        if (!returned) {
          [heap release];
        }
      }
    }
  } else {
    for (const auto& c : contributions) {
      if (c.result) c.result->publish(completedOk ? c.fallbackSeq : 0u, completedOk);
    }
  }
}

void MetalDirectBackendOps::pinInlineStagingResidency(
    ResidencySetTracker& residency, const resources::Pool::StagingCopy& sc) noexcept {
  if (sc.stagingTexture.handle) {
    residency.addTransientAllocation(sc.stagingTexture.handle);
  }
  if (sc.destIsHeapBacked && sc.destHeap.handle) {
    residency.addAllocation(sc.destHeap.handle);
  } else if (sc.destTexture.handle) {
    residency.addAllocation(sc.destTexture.handle);
  }
}

void MetalDirectBackendOps::unpinInlineStagingResidency(
    ResidencySetTracker& residency, std::vector<resources::Pool::StagingCopy>& copies) noexcept {
  for (const auto& sc : copies) {
    if (sc.stagingTexture.handle) {
      residency.removeTransientAllocation(sc.stagingTexture.handle);
    }
    if (sc.destIsHeapBacked && sc.destHeap.handle) {
      residency.removeAllocation(sc.destHeap.handle);
    } else if (sc.destTexture.handle) {
      residency.removeAllocation(sc.destTexture.handle);
    }
  }
  copies.clear();
}

MetalDirectBackendOps::PrefixFailLatch*
MetalDirectBackendOps::acquirePrefixFailLatch() noexcept {
  PrefixFailLatch* latch = nullptr;
  std::uint64_t mask = prefixFailLatchFreeMask_.load(std::memory_order_acquire);
  while (mask != 0u) {
    const unsigned idx = static_cast<unsigned>(__builtin_ctzll(mask));
    const std::uint64_t bit = 1ull << idx;
    if (prefixFailLatchFreeMask_.compare_exchange_weak(
            mask, mask & ~bit, std::memory_order_acq_rel, std::memory_order_acquire)) {
      latch = &prefixFailLatchPool_[idx];
      latch->poolIndex = static_cast<std::int32_t>(idx);
      break;
    }
  }
  if (!latch) {
    latch = new PrefixFailLatch{};
    latch->poolIndex = -1;
  }
  latch->failed.store(false, std::memory_order_relaxed);
  latch->refs.store(1u, std::memory_order_release);
  return latch;
}

void MetalDirectBackendOps::retainPrefixFailLatch(PrefixFailLatch* latch) noexcept {
  if (latch) {
    latch->refs.fetch_add(1u, std::memory_order_relaxed);
  }
}

void MetalDirectBackendOps::releasePrefixFailLatch(PrefixFailLatch* latch) noexcept {
  if (!latch) return;
  if (latch->refs.fetch_sub(1u, std::memory_order_acq_rel) != 1u) {
    return;
  }
  const std::int32_t idx = latch->poolIndex;
  if (idx >= 0 && static_cast<std::size_t>(idx) < kPrefixFailLatchPoolSize) {
    prefixFailLatchFreeMask_.fetch_or(1ull << static_cast<unsigned>(idx),
                                      std::memory_order_release);
  } else {
    delete latch;
  }
}

MetalDirectBackendOps::CbCompletionPayload* MetalDirectBackendOps::acquireCbCompletionPayload(
    CbCompletionKind kind) noexcept {
  CbCompletionPayload* p = nullptr;
  std::uint64_t mask = cbCompletionFreeMask_.load(std::memory_order_acquire);
  while (mask != 0u) {
    const unsigned idx = static_cast<unsigned>(__builtin_ctzll(mask));
    const std::uint64_t bit = 1ull << idx;
    if (cbCompletionFreeMask_.compare_exchange_weak(mask, mask & ~bit, std::memory_order_acq_rel,
                                                    std::memory_order_acquire)) {
      p = &cbCompletionPool_[idx];
      p->poolIndex = static_cast<std::int32_t>(idx);
      break;
    }
  }
  if (!p) {
    p = new CbCompletionPayload{};
    p->poolIndex = -1;
  }
  p->owner = this;
  p->queue = &queue_;
  p->kind = kind;
  p->present = false;
  p->recordPerf = false;
  p->seq = 0u;
  p->ordinal = 0u;
  p->cbTraceId = 0u;
  p->prefixFailed = nullptr;
  p->visPool.reset();
  p->tsPool.reset();
  p->contributions.clear();
  p->visBuffers.clear();
  p->tsContributions.clear();
  p->stageSamples.clear();
  p->tsHeaps.clear();
  p->inlineCopies.clear();
  return p;
}

void MetalDirectBackendOps::releaseCbCompletionPayload(CbCompletionPayload* p) noexcept {
  if (!p) return;
  const std::int32_t idx = p->poolIndex;
  if (p->prefixFailed) {
    releasePrefixFailLatch(p->prefixFailed);
    p->prefixFailed = nullptr;
  }
  p->visPool.reset();
  p->tsPool.reset();
  p->contributions.clear();
  p->visBuffers.clear();
  p->tsContributions.clear();
  p->stageSamples.clear();
  p->tsHeaps.clear();
  p->inlineCopies.clear();
  p->owner = nullptr;
  p->queue = nullptr;
  if (idx >= 0 && static_cast<std::size_t>(idx) < kCbCompletionPoolSize) {
    cbCompletionFreeMask_.fetch_or(1ull << static_cast<unsigned>(idx), std::memory_order_release);
  } else {
    delete p;
  }
}

void MetalDirectBackendOps::onCbCompleted(void* userData, bool ok, double gpuStart,
                                          double gpuEnd) noexcept {
  auto* p = static_cast<CbCompletionPayload*>(userData);
  if (!p) return;
  CommandQueue* queue = p->queue;
  const CbCompletionKind kind = p->kind;
  const bool present = p->present;
  const bool recordPerf = p->recordPerf;
  const std::uint64_t seq = p->seq;
  const std::uint64_t ordinal = p->ordinal;
  const std::uint64_t cbTraceId = p->cbTraceId;
  if (!p->inlineCopies.empty()) {
    unpinInlineStagingResidency(queue->residencySet(), p->inlineCopies);
  }
  if (kind == CbCompletionKind::MidChunk && !ok && p->prefixFailed) {
    p->prefixFailed->failed.store(true, std::memory_order_release);
  }
  if (!p->contributions.empty()) {
    resolveOcclusionContributions(p->contributions, ok);
  }
  if (!p->tsContributions.empty() || !p->stageSamples.empty() || !p->tsHeaps.empty()) {
    resolveTimestampContributions(p->tsPool, std::move(p->tsHeaps), p->tsContributions,
                                  p->stageSamples, reinterpret_cast<std::uint64_t>(queue), seq,
                                  cbTraceId, ok);
  }
  if (!p->visBuffers.empty()) {
    returnVisibilityBuffersToPool(p->visPool, std::move(p->visBuffers));
  }
  const bool prefixLatchOk =
      (kind != CbCompletionKind::TailChunk) || !p->prefixFailed ||
      !p->prefixFailed->failed.load(std::memory_order_acquire);
  MetalDirectBackendOps* owner = p->owner;
  owner->releaseCbCompletionPayload(p);

  if (kind == CbCompletionKind::OrphanBlit) {
    queue->completeOrphanBlit(ok);
    return;
  }
  if (!ok) {
    perf::countGpuCommandBufferError();
    if (kind == CbCompletionKind::MidChunk) {
      util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                 "Metal 4 GPU prefix failed seq=%llu", static_cast<unsigned long long>(seq));
    } else {
      util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                 "Metal 4 GPU tail failed seq=%llu present=%u ordinal=%llu",
                 static_cast<unsigned long long>(seq), present,
                 static_cast<unsigned long long>(ordinal));
    }
  } else if (gpuStart > 0.0 && gpuEnd > gpuStart) {
    if (recordPerf) {
      perf::countGpuCommandBufferTime(static_cast<std::uint64_t>((gpuEnd - gpuStart) * 1.0e9));
    }
    tracing::record_gpu_command_buffer_sample(reinterpret_cast<std::uint64_t>(queue), seq,
                                              cbTraceId, gpuStart, gpuEnd, true);
  }
  if (kind == CbCompletionKind::TailChunk) {
    queue->completeDirectWireChunk(seq, present, ordinal, ok && prefixLatchOk);
  }
}

bool MetalDirectBackendOps::commitOrphanActiveCommandBuffer() {
  if (!activeMetal4_.valid()) {
    return true;
  }
  auto* m4 = queue_.metal4();
  if (!m4) {
    return false;
  }
  if (renderPassOpen_) {
    closeRenderPass();
  }
  closeComputeEncoder();
  if (!activeCbHasEncodedWork_ && cbInlineStagingCopies_.empty() &&
      occlusionContributions_.empty() && cbVisibilityBuffers_.empty() &&
      timestampContributions_.empty() && cbTimestampHeaps_.empty()) {
    m4->abortCommandBuffer(activeMetal4_);
    return true;
  }
  auto* payload = acquireCbCompletionPayload(CbCompletionKind::OrphanBlit);
  payload->inlineCopies.swap(cbInlineStagingCopies_);
  cbInlineStagingCopies_.clear();
  payload->visBuffers.swap(cbVisibilityBuffers_);
  cbVisibilityBuffers_.clear();
  activeCbVisibility_ = {};
  activeCbVisibilityNextSlot_ = 0;
  if (!payload->visBuffers.empty()) payload->visPool = visibilityPool_;
  payload->tsContributions.swap(timestampContributions_);
  timestampContributions_.clear();
  payload->stageSamples.swap(stageBoundarySamples_);
  stageBoundarySamples_.clear();
  payload->tsHeaps.swap(cbTimestampHeaps_);
  cbTimestampHeaps_.clear();
  activeCbTimestampHeap_ = nullptr;
  activeCbTimestampNextSlot_ = 0u;
  if (!payload->tsContributions.empty() || !payload->stageSamples.empty() ||
      !payload->tsHeaps.empty()) {
    payload->tsPool = timestampHeapPool_;
  }
  retireCbRingSpans(0u, false, false);
  queue_.commitResidencySetIfDirty();
  queue_.noteOrphanBlitSubmitted();
  lastCommittedMetal4Seq_ = m4->commitCommandBuffer(
      activeMetal4_, NULL_OBJECT_HANDLE, 0.0,
      metal4::Metal4Context::CommitCompletionCallback{&MetalDirectBackendOps::onCbCompleted,
                                                      payload},
      NULL_OBJECT_HANDLE, 0u, /*serializeWithPrevious=*/false);
  if (lastCommittedMetal4Seq_ == 0u) {
    releaseCbCompletionPayload(payload);
  }
  activeCbHasEncodedWork_ = false;
  onCommandBufferCommitted();
  return true;
}

bool MetalDirectBackendOps::commitSubCommandBuffer(bool tail, std::uint64_t seq, bool present,
                                                   std::uint64_t ordinal) {
  if (failed_) return logDirectWireFailure(seq);
  if (tail && deferTailCommit_ && !present && !stagedPresentPending_) {
    deferredTailSeq_ = seq;
    return true;
  }
  if (renderPassOpen_) return logDirectWireFailure(seq);
  closeComputeEncoder();
  auto* m4 = queue_.metal4();
  if (!m4) return logDirectWireFailure(seq);
  if (!tail) {
    if (activeMetal4_.valid()) {
      auto* payload = acquireCbCompletionPayload(CbCompletionKind::MidChunk);
      payload->contributions.swap(occlusionContributions_);
      occlusionContributions_.clear();
      payload->visBuffers.swap(cbVisibilityBuffers_);
      cbVisibilityBuffers_.clear();
      activeCbVisibility_ = {};
      activeCbVisibilityNextSlot_ = 0;
      if (!payload->visBuffers.empty()) payload->visPool = visibilityPool_;
      payload->tsContributions.swap(timestampContributions_);
      timestampContributions_.clear();
      payload->stageSamples.swap(stageBoundarySamples_);
      stageBoundarySamples_.clear();
      payload->tsHeaps.swap(cbTimestampHeaps_);
      cbTimestampHeaps_.clear();
      activeCbTimestampHeap_ = nullptr;
      activeCbTimestampNextSlot_ = 0u;
      if (!payload->tsContributions.empty() || !payload->stageSamples.empty() ||
          !payload->tsHeaps.empty()) {
        payload->tsPool = timestampHeapPool_;
      }
      payload->inlineCopies.swap(cbInlineStagingCopies_);
      cbInlineStagingCopies_.clear();
      if (!chunkPrefixFailed_) {
        chunkPrefixFailed_ = acquirePrefixFailLatch();
      }
      retainPrefixFailLatch(chunkPrefixFailed_);
      payload->prefixFailed = chunkPrefixFailed_;
      payload->recordPerf = countersEnabled_;
      payload->seq = seq;
      payload->cbTraceId = committedSubCbs_ + 1u;
      retireCbRingSpans(seq, false, false);
      queue_.commitResidencySetIfDirty();
      lastCommittedMetal4Seq_ = m4->commitCommandBuffer(
          activeMetal4_, NULL_OBJECT_HANDLE, 0.0,
          metal4::Metal4Context::CommitCompletionCallback{&MetalDirectBackendOps::onCbCompleted,
                                                          payload},
          NULL_OBJECT_HANDLE, 0u, /*serializeWithPrevious=*/false);
      if (lastCommittedMetal4Seq_ == 0u) {
        releaseCbCompletionPayload(payload);
      }
      ++committedSubCbs_;
      activeCbHasEncodedWork_ = false;
      onCommandBufferCommitted();
    }
    return true;
  }
  // Keep Present in its own Metal 4 CB so `[q waitForDrawable:]` /
  // `[q signalDrawable:]` never wraps multi-pass scene/upload work on Apple
  // Silicon Metal 4 (coalescing Scene+Present triggers MTL4CommandQueueErrorTimeout
  // code=1 on CoP).
  if (stagedPresentPending_ && activeMetal4_.valid() && activeCbHasEncodedWork_) {
    if (!commitSubCommandBuffer(false, seq, false, 0)) {
      return false;
    }
  }
  if (!ensureActiveCommandBuffer()) return logDirectWireFailure(seq);
  Presenter::Metal4PresentOutput presentOut{};
  if (stagedPresentPending_) {
    auto& desc = stagedPresentPayload_;
    queue_.notePresentDequeued(seq);
    const auto uploadPresentGammaBytes = [](void* ud, const void* data,
                                            std::size_t bytes) noexcept -> std::uint64_t {
      auto* self = static_cast<MetalDirectBackendOps*>(ud);
      if (!self || !data || bytes == 0u) return 0u;
      WMT::Buffer buf{};
      std::uint64_t off = 0u;
      std::byte* ptr = nullptr;
      if (!self->reserveConstBump(bytes, 16u, bytes, buf, off, ptr) || !ptr) {
        return 0u;
      }
      std::memcpy(ptr, data, bytes);
      return self->constRing_.gpuAddress + off;
    };
    const Presenter::UploadBytesCallback uploadBytes{uploadPresentGammaBytes, this};
    const std::uint64_t presentSrcOwningId =
        desc.sourceSurface ? resolveOwningTextureId(desc.sourceSurface) : 0u;
    Presenter::Metal4PresentSync presentSync{};
    if (presentSrcOwningId != 0u) {
      const auto presPlan = cbHazardTracker_.planRenderPass(
          {}, std::span<const std::uint64_t>(&presentSrcOwningId, 1u), false, false);
      presentSync.needsBarrier = presPlan.waitNeeded;
      presentSync.needsDeviceVisibility = presPlan.needsDeviceVisibility;
      for (std::uint8_t fi = 0u; fi < presPlan.fenceWaitCount && fi < presentSync.waitFences.size();
           ++fi) {
        const std::uint8_t slot = presPlan.fenceWaits[fi].fenceSlot;
        if (slot < fencePool_.size() && fencePool_[slot]) {
          presentSync.waitFences[presentSync.fenceCount++] = fencePool_[slot];
        } else {
          presentSync.needsBarrier = true;
          presentSync.needsDeviceVisibility = true;
        }
      }
      if (cbHazardTracker_.fencePoolEnabled()) {
        const std::uint8_t nextSlot = static_cast<std::uint8_t>(
            (cbHazardTracker_.currentEpoch() + 1u) & (CbHazardTracker::kFencePoolSize - 1u));
        if (nextSlot < fencePool_.size() && fencePool_[nextSlot]) {
          presentSync.updateFence = fencePool_[nextSlot];
        }
      }
    } else {
      presentSync.needsBarrier = cbHazardTracker_.anyFenceUpdated();
      presentSync.needsDeviceVisibility = true;
    }
    encodePresentMetal4(activeMetal4_, m4, queue_.pool(), queue_.lookupPresenter(desc.presentId),
                        {}, desc, desc.sourceSurface, seq, presentSync, uploadBytes, presentOut);
    if (presentSrcOwningId != 0u) {
      crossFrameLedger_.noteReadOrLoad(presentSrcOwningId, 1u);
      if (presentOut.usedBlit) {
        cbHazardTracker_.recordBlit(presentSrcOwningId, 0u, /*emitFence=*/presentOut.fenceUpdated);
      } else {
        cbHazardTracker_.recordRenderPass(
            {}, std::span<const std::uint64_t>(&presentSrcOwningId, 1u), false, false,
            /*emitFence=*/presentOut.fenceUpdated);
      }
    }
    crossFrameLedger_.advanceFrame();
    if (!activeMetal4_.auxFsTable) bindingShadow_.invalidateAuxFsSlot0(true);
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
  auto* payload = acquireCbCompletionPayload(CbCompletionKind::TailChunk);
  payload->contributions.swap(occlusionContributions_);
  occlusionContributions_.clear();
  payload->visBuffers.swap(cbVisibilityBuffers_);
  cbVisibilityBuffers_.clear();
  activeCbVisibility_ = {};
  activeCbVisibilityNextSlot_ = 0;
  if (!payload->visBuffers.empty()) payload->visPool = visibilityPool_;
  payload->tsContributions.swap(timestampContributions_);
  timestampContributions_.clear();
  payload->stageSamples.swap(stageBoundarySamples_);
  stageBoundarySamples_.clear();
  payload->tsHeaps.swap(cbTimestampHeaps_);
  cbTimestampHeaps_.clear();
  activeCbTimestampHeap_ = nullptr;
  activeCbTimestampNextSlot_ = 0u;
  if (!payload->tsContributions.empty() || !payload->stageSamples.empty() ||
      !payload->tsHeaps.empty()) {
    payload->tsPool = timestampHeapPool_;
  }
  payload->prefixFailed = chunkPrefixFailed_;
  chunkPrefixFailed_ = nullptr;
  payload->inlineCopies.swap(cbInlineStagingCopies_);
  cbInlineStagingCopies_.clear();
  payload->recordPerf = countersEnabled_;
  payload->seq = seq;
  payload->present = present;
  payload->ordinal = ordinal;
  payload->cbTraceId = committedSubCbs_ + 1u;
  retireCbRingSpans(seq, true, false);
  queue_.commitResidencySetIfDirty();
  lastCommittedMetal4Seq_ = m4->commitCommandBuffer(
      activeMetal4_, presentOut.drawable.handle, presentOut.minPresentDuration,
      metal4::Metal4Context::CommitCompletionCallback{&MetalDirectBackendOps::onCbCompleted,
                                                      payload},
      NULL_OBJECT_HANDLE, 0u, /*serializeWithPrevious=*/false);
  if (lastCommittedMetal4Seq_ == 0u) {
    releaseCbCompletionPayload(payload);
  }
  activeCbHasEncodedWork_ = false;
  onCommandBufferCommitted();
  deferredTailSeq_ = 0;
  ++committedSubCbs_;
  return true;
}

bool MetalDirectBackendOps::drainCommittedPrefixFence() {
  if (renderPassOpen_) closeRenderPass();
  closeComputeEncoder();
  bindingShadow_.resetPass();
  deferredTailSeq_ = 0;
  deferTailCommit_ = false;
  for (const auto& c : occlusionContributions_) {
    c.scope->fail();
    for (std::size_t i = 0; i < c.scope->count; ++i)
      c.scope->results[i]->pending.fetch_sub(1, std::memory_order_release);
  }
  occlusionContributions_.clear();
  stageBoundarySamples_.clear();
  activePassStageHeap_ = nullptr;
  activePassStageStartSlot_ = 0u;
  unpinInlineStagingResidency(queue_.residencySet(), cbInlineStagingCopies_);
  cbVisibilityBuffers_.clear();
  activeCbVisibility_ = {};
  activeCbVisibilityNextSlot_ = 0;
  if (auto* m4 = queue_.metal4()) {
    m4->abortCommandBuffer(activeMetal4_);
    activeCbHasEncodedWork_ = false;
    resetQueueHazardState();
    if (chunkPrefixFailed_) {
      releasePrefixFailLatch(chunkPrefixFailed_);
      chunkPrefixFailed_ = nullptr;
    }
    retireCbRingSpans(0u, false, true);
    m4->waitUntilIdle();
    return true;
  }
  return false;
}

}  // namespace dxmt9::direct_wire
