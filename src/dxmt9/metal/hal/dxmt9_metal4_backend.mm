#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <dispatch/dispatch.h>

#include "metal/hal/dxmt9_metal4_backend.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "perf/dxmt9_flight_recorder.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "perf/dxmt9_present_work.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

namespace dxmt9::metal4 {

bool metal4SupportedOnDevice(metal_base::MtlDeviceRef device) noexcept {
  if (!device) {
    return false;
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTLDevice> mtlDev = metal_direct::mtlDevice(device);
      return mtlDev && [mtlDev supportsFamily:MTLGPUFamilyMetal4] != NO;
    }
  }
  return false;
}

Metal4Context::CommitFeedbackSlot* Metal4Context::acquireFeedbackSlot(
    std::uint64_t firstSeq, std::uint32_t count,
    std::span<const CommitCompletionCallback> onCompletes) noexcept {
  const std::uint32_t clampedCount =
      static_cast<std::uint32_t>(std::min<std::size_t>(count, kMaxCommitBatch));
  std::uint64_t mask = feedbackFreeMask_.load(std::memory_order_acquire);
  while (mask != 0u) {
    const unsigned idx = static_cast<unsigned>(__builtin_ctzll(mask));
    const std::uint64_t bit = 1ull << idx;
    if (feedbackFreeMask_.compare_exchange_weak(mask, mask & ~bit, std::memory_order_acq_rel,
                                                std::memory_order_acquire)) {
      CommitFeedbackSlot& s = feedbackPool_[idx];
      s.ctx = this;
      s.firstSeq = firstSeq;
      s.count = clampedCount;
      s.poolIndex = static_cast<std::int32_t>(idx);
      for (std::uint32_t i = 0u; i < clampedCount; ++i) {
        s.onCompletes[i] = i < onCompletes.size() ? onCompletes[i] : CommitCompletionCallback{};
      }
      for (std::uint32_t i = clampedCount; i < kMaxCommitBatch; ++i) {
        s.onCompletes[i] = {};
      }
      return &s;
    }
  }
  auto fallback = std::make_unique<CommitFeedbackSlot>();
  fallback->ctx = this;
  fallback->firstSeq = firstSeq;
  fallback->count = clampedCount;
  fallback->poolIndex = -1;
  for (std::uint32_t i = 0u; i < clampedCount; ++i) {
    fallback->onCompletes[i] = i < onCompletes.size() ? onCompletes[i] : CommitCompletionCallback{};
  }
  return fallback.release();
}

void Metal4Context::releaseFeedbackSlot(CommitFeedbackSlot* slot) noexcept {
  if (!slot) return;
  const std::int32_t idx = slot->poolIndex;
  if (idx >= 0 && static_cast<std::size_t>(idx) < kFeedbackPoolSize) {
    slot->onCompletes.fill({});
    slot->firstSeq = 0;
    slot->count = 0;
    slot->ctx = nullptr;
    feedbackFreeMask_.fetch_or(1ull << static_cast<unsigned>(idx), std::memory_order_release);
  } else {
    std::unique_ptr<CommitFeedbackSlot>{slot};
  }
}

std::unique_ptr<Metal4Context> Metal4Context::create(metal_base::MtlDeviceRef device,
                                                     ResidencySetTracker* residencySet) noexcept {
  if (!metal4SupportedOnDevice(device)) {
    return nullptr;
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTLDevice> mtlDev = metal_direct::mtlDevice(device);
      if (!mtlDev) {
        return nullptr;
      }
      auto ctx = std::make_unique<Metal4Context>(Passkey{});
      ctx->device_ = metal_direct::retainObjC<metal_base::MtlDeviceTag>(mtlDev);
      ctx->residencySet_ = residencySet;

      auto qDesc = metal_direct::adoptObjC([[MTL4CommandQueueDescriptor alloc] init]);
      qDesc.get().label = @"dxmt9.metal4.queue";
      // Leave feedbackQueue nil so Metal manages its internal serial feedback
      // queue lifetime cleanly.
      NSError* err = nil;
      auto q = metal_direct::adoptRetainedObjC<metal_base::Mtl4CommandQueueTag>(
          [mtlDev newMTL4CommandQueueWithDescriptor:qDesc.get() error:&err]);
      if (!q) {
        util::logf(util::LogLevel::Warn, "dxmt9-metal4", "Failed to create MTL4CommandQueue: %s",
                   err ? err.localizedDescription.UTF8String : "unknown");
        return nullptr;
      }
      ctx->queue_ = std::move(q);

      auto compEvent =
          metal_direct::adoptRetainedObjC<metal_base::MtlSharedEventTag>([mtlDev newSharedEvent]);
      if (!compEvent) {
        return nullptr;
      }
      id<MTLSharedEvent> compEvObj = metal_direct::objcGet<id<MTLSharedEvent>>(compEvent);
      compEvObj.label = @"dxmt9.metal4.completion";
      compEvObj.signaledValue = 0;
      ctx->completionEvent_ = std::move(compEvent);

      auto tDesc = metal_direct::adoptObjC([[MTL4ArgumentTableDescriptor alloc] init]);
      tDesc.get().maxBufferBindCount = 31;
      tDesc.get().maxTextureBindCount = 4;
      tDesc.get().maxSamplerStateBindCount = 4;
      tDesc.get().initializeBindings = YES;
      tDesc.get().supportAttributeStrides = YES;
      tDesc.get().label = @"dxmt9.metal4.vsTable";
      auto vsTable = metal_direct::adoptRetainedObjC<metal_base::Mtl4ArgumentTableTag>(
          [mtlDev newArgumentTableWithDescriptor:tDesc.get() error:&err]);
      // Direct fragment shaders only use slots 0..12 (13 slots).
      tDesc.get().maxBufferBindCount = 13;
      tDesc.get().maxTextureBindCount = 16;
      tDesc.get().maxSamplerStateBindCount = 16;
      tDesc.get().supportAttributeStrides = NO;
      tDesc.get().label = @"dxmt9.metal4.fsTable";
      auto fsTable = metal_direct::adoptRetainedObjC<metal_base::Mtl4ArgumentTableTag>(
          [mtlDev newArgumentTableWithDescriptor:tDesc.get() error:&err]);
      tDesc.get().maxBufferBindCount = 1;
      tDesc.get().maxTextureBindCount = 4;
      tDesc.get().maxSamplerStateBindCount = 1;
      tDesc.get().label = @"dxmt9.metal4.auxFsTable";
      auto auxFsTable = metal_direct::adoptRetainedObjC<metal_base::Mtl4ArgumentTableTag>(
          [mtlDev newArgumentTableWithDescriptor:tDesc.get() error:&err]);
      if (!vsTable || !fsTable || !auxFsTable) {
        return nullptr;
      }
      ctx->vsTable_ = std::move(vsTable);
      ctx->fsTable_ = std::move(fsTable);
      ctx->auxFsTable_ = std::move(auxFsTable);

      constexpr std::size_t kInitialAllocators = 4u;
      ctx->ringPolicy_.init(kInitialAllocators, 16u);
      ctx->allocators_.reserve(16u);
      for (std::size_t i = 0; i < kInitialAllocators; ++i) {
        auto alloc = metal_direct::adoptRetainedObjC<metal_base::Mtl4CommandAllocatorTag>(
            [mtlDev newCommandAllocator]);
        auto cb = metal_direct::adoptRetainedObjC<metal_base::Mtl4CommandBufferTag>(
            [mtlDev newCommandBuffer]);
        auto doneEv =
            metal_direct::adoptRetainedObjC<metal_base::MtlSharedEventTag>([mtlDev newSharedEvent]);
        if (!alloc || !cb || !doneEv) {
          return nullptr;
        }
        ctx->allocators_.push_back({std::move(alloc), std::move(cb), std::move(doneEv), 0u});
      }

      if (residencySet) {
        residencySet->attachToMetal4Queue(ctx->queue_.get());
      }
      return ctx;
    }
  }
  return nullptr;
}

Metal4Context::~Metal4Context() {
  waitUntilIdle();
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      if (residencySet_ && queue_) {
        residencySet_->detachFromMetal4Queue(queue_.get());
      }
      if (queue_) {
        id<MTL4CommandQueue> q = metal_direct::objcGet<id<MTL4CommandQueue>>(queue_);
        std::lock_guard lock(layerMutex_);
        for (const auto& entry : attachedLayers_) {
          if (entry.second) {
            [q removeResidencySet:metal_direct::objcGet<id<MTLResidencySet>>(entry.second)];
          }
        }
        attachedLayers_.clear();
      }
      allocators_.clear();
      for (auto& opt : feedbackCommitOptions_) {
        opt.reset();
      }
      for (auto& blk : feedbackHandlerBlocks_) {
        blk.reset();
      }
      vsTable_.reset();
      fsTable_.reset();
      auxFsTable_.reset();
      completionEvent_.reset();
      queue_.reset();
      device_.reset();
    }
  }
}

void Metal4Context::ensureLayerResidencyAttached(obj_handle_t caMetalLayer) noexcept {
  if (!caMetalLayer || !queue_) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      CAMetalLayer* layer = metal_direct::objcCast<CAMetalLayer*>(caMetalLayer);
      if (![layer respondsToSelector:@selector(residencySet)]) {
        return;
      }
      id<MTLResidencySet> layerSet = [layer residencySet];
      if (!layerSet) {
        return;
      }
      void* rawLayer = metal_direct::objcRawPtr(layer);
      const void* rawLayerSet = metal_direct::objcConstRawPtr(layerSet);
      std::lock_guard lock(layerMutex_);
      for (const auto& entry : attachedLayers_) {
        if (entry.first == rawLayer && entry.second.get() == rawLayerSet) {
          return;
        }
      }
      id<MTL4CommandQueue> q = metal_direct::objcGet<id<MTL4CommandQueue>>(queue_);
      [q addResidencySet:layerSet];
      attachedLayers_.push_back(
          {rawLayer, metal_direct::retainObjC<metal_base::MtlResidencySetTag>(layerSet)});
    }
  }
}

void Metal4Context::addResidentAllocation(obj_handle_t allocation) noexcept {
  if (residencySet_ && allocation != kNullObjHandle) {
    residencySet_->addAllocation(allocation);
  }
}

void Metal4Context::removeResidentAllocation(obj_handle_t allocation) noexcept {
  if (residencySet_ && allocation != kNullObjHandle) {
    residencySet_->removeAllocation(allocation);
  }
}

void* Metal4Context::createArgumentTable(std::uint32_t maxBuffers, std::uint32_t maxTextures,
                                         std::uint32_t maxSamplers,
                                         bool supportAttributeStrides) const noexcept {
  if (!device_) {
    return nullptr;
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTLDevice> dev = metal_direct::objcGet<id<MTLDevice>>(device_);
      auto tDesc = metal_direct::adoptObjC([[MTL4ArgumentTableDescriptor alloc] init]);
      tDesc.get().maxBufferBindCount = maxBuffers;
      tDesc.get().maxTextureBindCount = maxTextures;
      tDesc.get().maxSamplerStateBindCount = maxSamplers;
      tDesc.get().initializeBindings = YES;
      tDesc.get().supportAttributeStrides = supportAttributeStrides ? YES : NO;
      NSError* err = nil;
      id<MTL4ArgumentTable> tbl = [dev newArgumentTableWithDescriptor:tDesc.get() error:&err];
      return metal_direct::objcRawPtr(tbl);
    }
  }
  return nullptr;
}

Metal4ActiveRecording Metal4Context::beginCommandBuffer() noexcept {
  if (!queue_) {
    return {};
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      bool waitedOnGpu = false;
      for (;;) {
        std::optional<std::size_t> acquired;
        std::uint64_t waitTarget = 0;
        bool needsReset = false;
        bool grew = false;
        void* allocPtr = nullptr;
        void* cbPtr = nullptr;
        {
          std::lock_guard lock(allocMutex_);
          std::uint64_t done = completedSeq_.load(std::memory_order_acquire);
          if (waitedOnGpu) {
            const std::uint64_t submitted = submittedSeq_.load(std::memory_order_acquire);
            std::uint64_t minInFlight = submitted + 1u;
            for (const auto& s : allocators_) {
              if (s.lastSubmittedSeq == 0u || !s.doneEvent) continue;
              const std::uint64_t sig =
                  [metal_direct::objcGet<id<MTLSharedEvent>>(s.doneEvent) signaledValue];
              if (sig < s.lastSubmittedSeq && s.lastSubmittedSeq < minInFlight) {
                minInFlight = s.lastSubmittedSeq;
              }
            }
            const std::uint64_t hwContiguous = (minInFlight > 0u) ? (minInFlight - 1u) : 0u;
            done = std::max({done, gpuCompletedSeq_.load(std::memory_order_acquire), hwContiguous});
          }
          acquired = ringPolicy_.tryAcquire(done, needsReset, grew);
          if (acquired) {
            if (grew) {
              id<MTLDevice> dev = metal_direct::objcGet<id<MTLDevice>>(device_);
              auto alloc = metal_direct::adoptRetainedObjC<metal_base::Mtl4CommandAllocatorTag>(
                  [dev newCommandAllocator]);
              auto cb = metal_direct::adoptRetainedObjC<metal_base::Mtl4CommandBufferTag>(
                  [dev newCommandBuffer]);
              auto doneEv = metal_direct::adoptRetainedObjC<metal_base::MtlSharedEventTag>(
                  [dev newSharedEvent]);
              if (!alloc || !cb || !doneEv) {
                ringPolicy_.abortRecording(*acquired);
                return {};
              }
              allocators_.push_back({std::move(alloc), std::move(cb), std::move(doneEv), 0u});
            }
            allocPtr = allocators_[*acquired].allocator.get();
            cbPtr = allocators_[*acquired].commandBuffer.get();
          } else {
            waitTarget = ringPolicy_.oldestInFlightSeq();
          }
        }
        if (!acquired) {
          auto* const work = perf::currentPresentWork();
          const auto start = perf::PresentWork::start(work);
          waitForGpuSeq(waitTarget);
          if (work) {
            ++work->allocatorWaits;
            work->allocatorNs += perf::PresentWork::elapsedNs(start);
          }
          waitedOnGpu = true;
          continue;
        }
        id<MTL4CommandAllocator> alloc = metal_direct::objcCast<id<MTL4CommandAllocator>>(allocPtr);
        id<MTL4CommandBuffer> cb = metal_direct::objcCast<id<MTL4CommandBuffer>>(cbPtr);
        if (needsReset) {
          [alloc reset];
        }
        if (residencySet_) {
          residencySet_->noteRecordingStarted();
        }
        [cb beginCommandBufferWithAllocator:alloc];
        perf::countCommandBuffer();
        return Metal4ActiveRecording{cbPtr, *acquired, vsTable_.get(), fsTable_.get(),
                                     auxFsTable_.get()};
      }
    }
  }
  return {};
}

void Metal4Context::endCommandBuffer(Metal4ActiveRecording& rec) noexcept {
  if (!rec.valid() || rec.ended) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4CommandBuffer> cb = metal_direct::objcCast<id<MTL4CommandBuffer>>(rec.commandBuffer);
      [cb endCommandBuffer];
    }
  }
  rec.ended = true;
}

void Metal4Context::abortCommandBuffer(Metal4ActiveRecording& rec) noexcept {
  if (!rec.valid()) {
    return;
  }
  if (!rec.ended) {
    if (@available(macOS 26.0, *)) {
      @autoreleasepool {
        id<MTL4CommandBuffer> cb = metal_direct::objcCast<id<MTL4CommandBuffer>>(rec.commandBuffer);
        [cb endCommandBuffer];
      }
    }
  }
  {
    std::lock_guard lock(allocMutex_);
    ringPolicy_.abortRecording(rec.allocatorSlot);
  }
  if (residencySet_) {
    residencySet_->noteRecordingEnded();
  }
  rec = {};
}

std::uint64_t Metal4Context::commitCommandBuffers(std::span<const BatchCommitEntry> entries,
                                                  obj_handle_t drawable, double minPresentDuration,
                                                  obj_handle_t extraSignalEvent,
                                                  std::uint64_t extraSignalValue,
                                                  bool serializeWithPrevious,
                                                  double presentAtTime) noexcept {
  if (entries.empty() || !queue_) {
    return 0;
  }
  if (entries.size() > kMaxCommitBatch) {
    std::uint64_t lastSeq = 0u;
    std::size_t offset = 0u;
    while (offset < entries.size()) {
      const std::size_t chunk = std::min<std::size_t>(kMaxCommitBatch, entries.size() - offset);
      const bool isLastChunk = (offset + chunk == entries.size());
      lastSeq = commitCommandBuffers(
          entries.subspan(offset, chunk), isLastChunk ? drawable : kNullObjHandle,
          isLastChunk ? minPresentDuration : 0.0, isLastChunk ? extraSignalEvent : kNullObjHandle,
          isLastChunk ? extraSignalValue : 0u, serializeWithPrevious,
          isLastChunk ? presentAtTime : 0.0);
      offset += chunk;
    }
    return lastSeq;
  }
  if (@available(macOS 26.0, *)) {
    std::lock_guard commitLock(commitMutex_);
    @autoreleasepool {
      id<MTL4CommandQueue> q = metal_direct::objcGet<id<MTL4CommandQueue>>(queue_);
      id<MTLSharedEvent> compEvent = metal_direct::objcGet<id<MTLSharedEvent>>(completionEvent_);

      std::array<id<MTL4CommandBuffer>, kMaxCommitBatch> rawCbs{};
      std::array<std::size_t, kMaxCommitBatch> slots{};
      std::array<Metal4ActiveRecording*, kMaxCommitBatch> validRecs{};
      std::array<CommitCompletionCallback, kMaxCommitBatch> callbacks{};
      std::uint32_t count = 0u;
      for (const auto& entry : entries) {
        if (!entry.recording || !entry.recording->valid()) continue;
        id<MTL4CommandBuffer> cb =
            metal_direct::objcCast<id<MTL4CommandBuffer>>(entry.recording->commandBuffer);
        if (!cb) continue;
        if (!entry.recording->ended) {
          [cb endCommandBuffer];
          entry.recording->ended = true;
        }
        rawCbs[count] = cb;
        slots[count] = entry.recording->allocatorSlot;
        validRecs[count] = entry.recording;
        callbacks[count] = entry.onComplete;
        ++count;
      }
      if (count == 0u) {
        return 0;
      }

      const std::uint64_t firstSeq = submittedSeq_.fetch_add(count, std::memory_order_acq_rel) + 1u;
      const std::uint64_t lastSeq = firstSeq + count - 1u;
      if (residencySet_) {
        residencySet_->noteSubmittedSeq(lastSeq);
      }
      if (serializeWithPrevious && firstSeq > 1u && compEvent) {
        [q waitForEvent:compEvent value:firstSeq - 1u];
      }

      id<CAMetalDrawable> mtlDrawable =
          drawable ? metal_direct::mtlDrawable(metal_base::MtlDrawableRef{drawable}) : nil;
      if (mtlDrawable) {
        [q waitForDrawable:mtlDrawable];
      }

      auto* state = acquireFeedbackSlot(
          firstSeq, count, std::span<const CommitCompletionCallback>(callbacks.data(), count));

      MTL4CommitOptions* rawOpts = nil;
      metal_direct::ScopedObjC<MTL4CommitOptions*> fallbackOpts;
      if (state->poolIndex >= 0 && static_cast<std::size_t>(state->poolIndex) < kFeedbackPoolSize) {
        const std::size_t poolIdx = static_cast<std::size_t>(state->poolIndex);
        auto& cachedBlock = feedbackHandlerBlocks_[poolIdx];
        if (!cachedBlock) {
          CommitFeedbackSlot* fixedSlot = &feedbackPool_[poolIdx];
          MTL4CommitFeedbackHandler handler = [^(id<MTL4CommitFeedback> feedback) {
            NSError* fbErr = feedback.error;
            const bool ok = (fbErr == nil);
            if (!ok) {
              NSString* descStr = [fbErr description];
              util::logf(util::LogLevel::Error, "dxmt9-metal4",
                         "commit seq=%llu(+%u) feedback error: domain=%s code=%ld desc=%s",
                         static_cast<unsigned long long>(fixedSlot->firstSeq),
                         static_cast<unsigned>(fixedSlot->count),
                         fbErr.domain ? fbErr.domain.UTF8String : "nil",
                         static_cast<long>(fbErr.code), descStr ? descStr.UTF8String : "unknown");
              flight::record(flight::EventKind::CommitError, fixedSlot->firstSeq, fixedSlot->count,
                             static_cast<std::uint64_t>(fbErr.code), 1);
              (void)flight::dump(flight::DumpReason::GpuError, "mtl4-commit-feedback-error");
            }
            const double gpuStart = feedback.GPUStartTime;
            const double gpuEnd = feedback.GPUEndTime;
            if (ok) {
              const std::uint64_t gpuDurUs =
                  (gpuEnd > gpuStart) ? static_cast<std::uint64_t>((gpuEnd - gpuStart) * 1e6) : 0u;
              flight::record(flight::EventKind::CommitComplete, fixedSlot->firstSeq,
                             fixedSlot->count, gpuDurUs);
            }
            Metal4Context* ctx = fixedSlot->ctx;
            const std::uint64_t fbFirstSeq = fixedSlot->firstSeq;
            const std::uint32_t fbCount = fixedSlot->count;
            const auto cbFns = fixedSlot->onCompletes;
            ctx->releaseFeedbackSlot(fixedSlot);
            ctx->finishBatchCommitFeedback(fbFirstSeq, fbCount, ok, gpuStart, gpuEnd, cbFns);
          } copy];
          cachedBlock = metal_direct::adoptRetainedObjC<metal_base::ObjcBlockTag>(handler);
        }
        auto& cachedOpts = feedbackCommitOptions_[poolIdx];
        if (!cachedOpts) {
          MTL4CommitOptions* createdOpts = [[MTL4CommitOptions alloc] init];
          if (createdOpts) {
            cachedOpts =
                metal_direct::adoptRetainedObjC<metal_base::Mtl4CommitOptionsTag>(createdOpts);
          }
        }
        rawOpts = metal_direct::objcGet<MTL4CommitOptions*>(cachedOpts);
        if (rawOpts) {
          [rawOpts
              addFeedbackHandler:metal_direct::objcGet<MTL4CommitFeedbackHandler>(cachedBlock)];
        }
      } else {
        fallbackOpts = metal_direct::adoptObjC([[MTL4CommitOptions alloc] init]);
        if (fallbackOpts) {
          [fallbackOpts.get() addFeedbackHandler:^(id<MTL4CommitFeedback> feedback) {
            NSError* fbErr = feedback.error;
            const bool ok = (fbErr == nil);
            if (!ok) {
              NSString* descStr = [fbErr description];
              util::logf(util::LogLevel::Error, "dxmt9-metal4",
                         "commit seq=%llu(+%u) feedback error: domain=%s code=%ld desc=%s",
                         static_cast<unsigned long long>(state->firstSeq),
                         static_cast<unsigned>(state->count),
                         fbErr.domain ? fbErr.domain.UTF8String : "nil",
                         static_cast<long>(fbErr.code), descStr ? descStr.UTF8String : "unknown");
              flight::record(flight::EventKind::CommitError, state->firstSeq, state->count,
                             static_cast<std::uint64_t>(fbErr.code), 1);
              (void)flight::dump(flight::DumpReason::GpuError, "mtl4-commit-feedback-error");
            }
            const double gpuStart = feedback.GPUStartTime;
            const double gpuEnd = feedback.GPUEndTime;
            if (ok) {
              const std::uint64_t gpuDurUs =
                  (gpuEnd > gpuStart) ? static_cast<std::uint64_t>((gpuEnd - gpuStart) * 1e6) : 0u;
              flight::record(flight::EventKind::CommitComplete, state->firstSeq, state->count,
                             gpuDurUs);
            }
            Metal4Context* ctx = state->ctx;
            const std::uint64_t fbFirstSeq = state->firstSeq;
            const std::uint32_t fbCount = state->count;
            const auto cbFns = state->onCompletes;
            ctx->releaseFeedbackSlot(state);
            ctx->finishBatchCommitFeedback(fbFirstSeq, fbCount, ok, gpuStart, gpuEnd, cbFns);
          }];
          rawOpts = fallbackOpts.get();
        }
      }

      [q commit:rawCbs.data() count:count options:rawOpts];
      flight::record(flight::EventKind::CommitSubmit, firstSeq, count, mtlDrawable ? 1u : 0u);

      if (mtlDrawable) {
        [q signalDrawable:mtlDrawable];
        if (presentAtTime > 0.0) {
          [mtlDrawable presentAtTime:presentAtTime];
        } else if (minPresentDuration > 0.0) {
          [mtlDrawable presentAfterMinimumDuration:minPresentDuration];
        } else {
          [mtlDrawable present];
        }
      }
      if (extraSignalEvent && extraSignalValue) {
        [q signalEvent:metal_direct::mtlEvent(extraSignalEvent) value:extraSignalValue];
      }
      std::array<id<MTLSharedEvent>, kMaxCommitBatch> slotDoneEvents{};
      {
        std::lock_guard lock(allocMutex_);
        for (std::uint32_t i = 0u; i < count; ++i) {
          const std::size_t slot = slots[i];
          const std::uint64_t seq = firstSeq + i;
          if (slot < allocators_.size()) {
            if (allocators_[slot].doneEvent) {
              slotDoneEvents[i] =
                  metal_direct::objcGet<id<MTLSharedEvent>>(allocators_[slot].doneEvent);
            }
            allocators_[slot].lastSubmittedSeq = seq;
          }
          ringPolicy_.markSubmitted(slot, seq);
        }
      }
      for (std::uint32_t i = 0u; i < count; ++i) {
        if (slotDoneEvents[i]) {
          [q signalEvent:slotDoneEvents[i] value:firstSeq + i];
        }
      }
      [q signalEvent:compEvent value:lastSeq];
      if (residencySet_) {
        for (std::uint32_t i = 0u; i < count; ++i) {
          residencySet_->noteRecordingEnded();
        }
      }
      for (std::uint32_t i = 0u; i < count; ++i) {
        *validRecs[i] = {};
      }
      return lastSeq;
    }
  }
  for (const auto& entry : entries) {
    if (entry.recording) *entry.recording = {};
  }
  return 0;
}

std::uint64_t Metal4Context::commitCommandBuffer(
    Metal4ActiveRecording& rec, obj_handle_t drawable, double minPresentDuration,
    CommitCompletionCallback onComplete, obj_handle_t extraSignalEvent,
    std::uint64_t extraSignalValue, bool serializeWithPrevious, double presentAtTime) noexcept {
  if (!rec.valid()) {
    return 0;
  }
  const BatchCommitEntry entry{&rec, onComplete};
  return commitCommandBuffers(std::span<const BatchCommitEntry>(&entry, 1u), drawable,
                              minPresentDuration, extraSignalEvent, extraSignalValue,
                              serializeWithPrevious, presentAtTime);
}

void Metal4Context::finishBatchCommitFeedback(
    std::uint64_t firstSeq, std::uint32_t count, bool ok, double gpuStart, double gpuEnd,
    const std::array<CommitCompletionCallback, kMaxCommitBatch>& onCompletes) noexcept {
  // Advance the lock-free contiguous GPU-completion watermark BEFORE invoking
  // onCompletes so allocator reclamation (beginCommandBuffer -> waitForGpuSeq)
  // never blocks on external locks acquired inside callbacks, while strictly
  // preventing out-of-order allocator reuse.
  const std::uint32_t n = static_cast<std::uint32_t>(std::min<std::size_t>(count, kMaxCommitBatch));
  for (std::uint32_t i = 0u; i < n; ++i) {
    gpuCompletedWaterline_.endToken(firstSeq + i);
  }
  const std::uint64_t newGpuCompleted = gpuCompletedWaterline_.completedWaterline();
  gpuCompletedSeq_.store(newGpuCompleted, std::memory_order_seq_cst);
  if (residencySet_) {
    residencySet_->noteCompletedSeq(newGpuCompleted);
  }
  for (std::uint32_t i = 0u; i < n; ++i) {
    if (onCompletes[i]) {
      onCompletes[i].invoke(ok, gpuStart, gpuEnd);
    }
  }
  for (std::uint32_t i = 0u; i < n; ++i) {
    completedWaterline_.endToken(firstSeq + i);
  }
  completedSeq_.store(completedWaterline_.completedWaterline(), std::memory_order_seq_cst);
  if (completionWaitersAtomic_.load(std::memory_order_seq_cst) != 0u) {
    std::lock_guard lock(completionMutex_);
    completionCv_.notify_all();
  }
}

std::uint64_t Metal4Context::queryCompletedSeq() const noexcept {
  // Compute the exact hardware contiguous GPU-completion watermark across all
  // per-allocator MTLSharedEvents so out-of-order GPU completion never reclaims
  // an in-flight allocator slot or residency allocation prematurely, while
  // never blocking on CPU addFeedbackHandler callbacks.
  std::uint64_t seq = std::max(completedSeq_.load(std::memory_order_acquire),
                               gpuCompletedSeq_.load(std::memory_order_acquire));
  if (@available(macOS 26.0, *)) {
    std::lock_guard lock(allocMutex_);
    const std::uint64_t submitted = submittedSeq_.load(std::memory_order_acquire);
    std::uint64_t minInFlight = submitted + 1u;
    for (const auto& s : allocators_) {
      if (s.lastSubmittedSeq == 0u || !s.doneEvent) continue;
      const std::uint64_t sig =
          [metal_direct::objcGet<id<MTLSharedEvent>>(s.doneEvent) signaledValue];
      if (sig < s.lastSubmittedSeq && s.lastSubmittedSeq < minInFlight) {
        minInFlight = s.lastSubmittedSeq;
      }
    }
    const std::uint64_t hwContiguous = (minInFlight > 0u) ? (minInFlight - 1u) : 0u;
    seq = std::max(seq, hwContiguous);
  }
  return seq;
}

bool Metal4Context::waitForGpuSeq(std::uint64_t targetSeq) noexcept {
  if (targetSeq == 0 || queryCompletedSeq() >= targetSeq) {
    return true;
  }
  const auto waitStart = std::chrono::steady_clock::now();
  const std::uint64_t timeoutMs = flight::hangTimeoutMs();
  bool dumpedTimeout = false;
  if (@available(macOS 26.0, *)) {
    while (queryCompletedSeq() < targetSeq) {
      metal_base::RetainedObjC<metal_base::MtlSharedEventTag> waitEv;
      std::uint64_t waitVal = targetSeq;
      {
        std::lock_guard lock(allocMutex_);
        for (const auto& s : allocators_) {
          if (s.lastSubmittedSeq == 0u || !s.doneEvent || s.lastSubmittedSeq > targetSeq) continue;
          const std::uint64_t sig =
              [metal_direct::objcGet<id<MTLSharedEvent>>(s.doneEvent) signaledValue];
          if (sig < s.lastSubmittedSeq) {
            waitEv = s.doneEvent.clone();
            waitVal = s.lastSubmittedSeq;
            break;
          }
        }
      }
      if (waitEv) {
        [metal_direct::objcGet<id<MTLSharedEvent>>(waitEv) waitUntilSignaledValue:waitVal
                                                                        timeoutMS:50];
        if (timeoutMs > 0u && !dumpedTimeout) {
          const auto elapsedMs =
              static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::steady_clock::now() - waitStart)
                                             .count());
          if (elapsedMs >= timeoutMs) {
            dumpedTimeout = true;
            const std::uint64_t completedNow = queryCompletedSeq();
            flight::record(flight::EventKind::WaitTimeout, targetSeq, completedNow, elapsedMs);
            util::logf(util::LogLevel::Warn, "dxmt9-metal4",
                       "waitForGpuSeq timeout after %llums: targetSeq=%llu completedSeq=%llu",
                       static_cast<unsigned long long>(elapsedMs),
                       static_cast<unsigned long long>(targetSeq),
                       static_cast<unsigned long long>(completedNow));
            (void)flight::dump(flight::DumpReason::GpuTimeout, "metal4-wait-gpu-seq-timeout");
          }
        }
      } else {
        break;
      }
    }
    return true;
  }
  return waitForSeq(targetSeq);
}

bool Metal4Context::waitForSeq(std::uint64_t targetSeq) noexcept {
  if (targetSeq == 0 || completedSeq_.load(std::memory_order_acquire) >= targetSeq) {
    return true;
  }
  const auto waitStart = std::chrono::steady_clock::now();
  const std::uint64_t timeoutMs = flight::hangTimeoutMs();
  bool dumpedTimeout = false;
  std::unique_lock lock(completionMutex_);
  completionWaitersAtomic_.fetch_add(1u, std::memory_order_seq_cst);
  while (completedSeq_.load(std::memory_order_seq_cst) < targetSeq) {
    if (completionCv_.wait_for(lock, std::chrono::milliseconds(500), [this, targetSeq] {
          return completedSeq_.load(std::memory_order_seq_cst) >= targetSeq;
        })) {
      break;
    }
    if (timeoutMs > 0u && !dumpedTimeout) {
      const auto elapsedMs =
          static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - waitStart)
                                         .count());
      if (elapsedMs >= timeoutMs) {
        dumpedTimeout = true;
        const std::uint64_t completedNow = completedSeq_.load(std::memory_order_acquire);
        lock.unlock();
        flight::record(flight::EventKind::WaitTimeout, targetSeq, completedNow, elapsedMs);
        util::logf(util::LogLevel::Warn, "dxmt9-metal4",
                   "waitForSeq timeout after %llums: targetSeq=%llu completedSeq=%llu",
                   static_cast<unsigned long long>(elapsedMs),
                   static_cast<unsigned long long>(targetSeq),
                   static_cast<unsigned long long>(completedNow));
        (void)flight::dump(flight::DumpReason::GpuTimeout, "metal4-wait-seq-timeout");
        lock.lock();
      }
    }
  }
  completionWaitersAtomic_.fetch_sub(1u, std::memory_order_release);
  return true;
}

void Metal4Context::waitUntilIdle() noexcept {
  waitForSeq(submittedSeq_.load(std::memory_order_acquire));
}

bool setRenderPassSupportColorAttachmentMapping(void* renderPassDesc4, bool enable) noexcept {
  if (!renderPassDesc4) return false;
  if (@available(macOS 26.0, *)) {
    MTL4RenderPassDescriptor* rp4 =
        metal_direct::objcCast<MTL4RenderPassDescriptor*>(renderPassDesc4);
    rp4.supportColorAttachmentMapping = enable ? YES : NO;
    return true;
  }
  return false;
}

bool setPipelineColorAttachmentMappingInherited(void* renderPipelineDesc4,
                                                bool inherited) noexcept {
  if (!renderPipelineDesc4) return false;
  if (@available(macOS 26.0, *)) {
    MTL4RenderPipelineDescriptor* pso4 =
        metal_direct::objcCast<MTL4RenderPipelineDescriptor*>(renderPipelineDesc4);
    pso4.colorAttachmentMappingState =
        inherited ? MTL4LogicalToPhysicalColorAttachmentMappingStateInherited
                  : MTL4LogicalToPhysicalColorAttachmentMappingStateIdentity;
    return true;
  }
  return false;
}

bool applyColorAttachmentMap(void* renderEncoder4,
                             const std::array<std::uint8_t, 8>& logicalToPhysical,
                             std::uint8_t entryCount) noexcept {
  if (!renderEncoder4) return false;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4RenderCommandEncoder> enc4 =
          metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(renderEncoder4);
      // Reuse a single retained MTLLogicalToPhysicalColorAttachmentMap per encode
      // thread to eliminate per-subpass ObjC alloc/init/autorelease churn.
      thread_local auto tlsMap =
          metal_direct::adoptObjC([[MTLLogicalToPhysicalColorAttachmentMap alloc] init]);
      MTLLogicalToPhysicalColorAttachmentMap* map = tlsMap.get();
      if (!map) return false;
      [map reset];
      const std::uint8_t count = std::min<std::uint8_t>(entryCount, 8u);
      for (std::uint8_t logical = 0u; logical < count; ++logical) {
        const std::uint8_t physical = logicalToPhysical[logical];
        if (physical != 0xffu) {
          [map setPhysicalIndex:physical forLogicalIndex:logical];
        }
      }
      [enc4 setColorAttachmentMap:map];
      return true;
    }
  }
  return false;
}

}  // namespace dxmt9::metal4
