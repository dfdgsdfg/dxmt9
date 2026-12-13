#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <dispatch/dispatch.h>

#include "dxmt9_metal4_backend.hpp"
#include "../metal_base/dxmt9_metal_direct.hpp"
#include "../perf/dxmt9_perf_counters.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace dxmt9::metal4 {

bool metal4SupportedOnDevice(WMT::Device device) noexcept {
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
    std::uint64_t seq, CommitCompletionCallback onComplete) noexcept {
  std::uint64_t mask = feedbackFreeMask_.load(std::memory_order_acquire);
  while (mask != 0u) {
    const unsigned idx = static_cast<unsigned>(__builtin_ctzll(mask));
    const std::uint64_t bit = 1ull << idx;
    if (feedbackFreeMask_.compare_exchange_weak(mask, mask & ~bit, std::memory_order_acq_rel,
                                                std::memory_order_acquire)) {
      CommitFeedbackSlot& s = feedbackPool_[idx];
      s.ctx = this;
      s.seq = seq;
      s.onComplete = onComplete;
      s.poolIndex = static_cast<std::int32_t>(idx);
      return &s;
    }
  }
  return new CommitFeedbackSlot{this, seq, onComplete, -1};
}

void Metal4Context::releaseFeedbackSlot(CommitFeedbackSlot* slot) noexcept {
  if (!slot) return;
  const std::int32_t idx = slot->poolIndex;
  if (idx >= 0 && static_cast<std::size_t>(idx) < kFeedbackPoolSize) {
    slot->onComplete = {};
    slot->seq = 0;
    slot->ctx = nullptr;
    feedbackFreeMask_.fetch_or(1ull << static_cast<unsigned>(idx), std::memory_order_release);
  } else {
    delete slot;
  }
}

std::unique_ptr<Metal4Context> Metal4Context::create(WMT::Device device,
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
      auto ctx = std::unique_ptr<Metal4Context>(new Metal4Context());
      ctx->device_ = metal_direct::retainObjC<metal_base::MtlDeviceTag>(mtlDev);
      ctx->residencySet_ = residencySet;

      MTL4CommandQueueDescriptor* qDesc = [[MTL4CommandQueueDescriptor alloc] init];
      qDesc.label = @"dxmt9.metal4.queue";
      // Leave feedbackQueue nil so Metal manages its internal serial feedback
      // queue lifetime cleanly.
      NSError* err = nil;
      auto q = metal_direct::adoptRetainedObjC<metal_base::Mtl4CommandQueueTag>(
          [mtlDev newMTL4CommandQueueWithDescriptor:qDesc error:&err]);
      [qDesc release];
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

      MTL4ArgumentTableDescriptor* tDesc = [[MTL4ArgumentTableDescriptor alloc] init];
      tDesc.maxBufferBindCount = 31;
      tDesc.maxTextureBindCount = 4;
      tDesc.maxSamplerStateBindCount = 4;
      tDesc.initializeBindings = YES;
      tDesc.supportAttributeStrides = YES;
      tDesc.label = @"dxmt9.metal4.vsTable";
      auto vsTable = metal_direct::adoptRetainedObjC<metal_base::Mtl4ArgumentTableTag>(
          [mtlDev newArgumentTableWithDescriptor:tDesc error:&err]);
      // Direct fragment shaders only use slots 0..12 (13 slots).
      tDesc.maxBufferBindCount = 13;
      tDesc.maxTextureBindCount = 16;
      tDesc.maxSamplerStateBindCount = 16;
      tDesc.supportAttributeStrides = NO;
      tDesc.label = @"dxmt9.metal4.fsTable";
      auto fsTable = metal_direct::adoptRetainedObjC<metal_base::Mtl4ArgumentTableTag>(
          [mtlDev newArgumentTableWithDescriptor:tDesc error:&err]);
      tDesc.maxBufferBindCount = 1;
      tDesc.maxTextureBindCount = 1;
      tDesc.maxSamplerStateBindCount = 1;
      tDesc.label = @"dxmt9.metal4.auxFsTable";
      auto auxFsTable = metal_direct::adoptRetainedObjC<metal_base::Mtl4ArgumentTableTag>(
          [mtlDev newArgumentTableWithDescriptor:tDesc error:&err]);
      [tDesc release];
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

void* Metal4Context::createArgumentTable(std::uint32_t maxBuffers, std::uint32_t maxTextures,
                                         std::uint32_t maxSamplers,
                                         bool supportAttributeStrides) const noexcept {
  if (!device_) {
    return nullptr;
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTLDevice> dev = metal_direct::objcGet<id<MTLDevice>>(device_);
      MTL4ArgumentTableDescriptor* tDesc = [[MTL4ArgumentTableDescriptor alloc] init];
      tDesc.maxBufferBindCount = maxBuffers;
      tDesc.maxTextureBindCount = maxTextures;
      tDesc.maxSamplerStateBindCount = maxSamplers;
      tDesc.initializeBindings = YES;
      tDesc.supportAttributeStrides = supportAttributeStrides ? YES : NO;
      NSError* err = nil;
      id<MTL4ArgumentTable> tbl = [dev newArgumentTableWithDescriptor:tDesc error:&err];
      [tDesc release];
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
          waitForGpuSeq(waitTarget);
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

void Metal4Context::abortCommandBuffer(Metal4ActiveRecording& rec) noexcept {
  if (!rec.valid()) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4CommandBuffer> cb = metal_direct::objcCast<id<MTL4CommandBuffer>>(rec.commandBuffer);
      [cb endCommandBuffer];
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

std::uint64_t Metal4Context::commitCommandBuffer(Metal4ActiveRecording& rec, obj_handle_t drawable,
                                                 double minPresentDuration,
                                                 CommitCompletionCallback onComplete,
                                                 obj_handle_t extraSignalEvent,
                                                 std::uint64_t extraSignalValue,
                                                 bool serializeWithPrevious) noexcept {
  if (!rec.valid() || !queue_) {
    return 0;
  }
  if (@available(macOS 26.0, *)) {
    std::lock_guard commitLock(commitMutex_);
    @autoreleasepool {
      id<MTL4CommandQueue> q = metal_direct::objcGet<id<MTL4CommandQueue>>(queue_);
      id<MTL4CommandBuffer> cb = metal_direct::objcCast<id<MTL4CommandBuffer>>(rec.commandBuffer);
      id<MTLSharedEvent> compEvent =
          metal_direct::objcGet<id<MTLSharedEvent>>(completionEvent_);
      const std::size_t slot = rec.allocatorSlot;

      [cb endCommandBuffer];

      const std::uint64_t seq = submittedSeq_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
      if (residencySet_) {
        residencySet_->noteSubmittedSeq(seq);
      }
      if (serializeWithPrevious && seq > 1u && compEvent) {
        [q waitForEvent:compEvent value:seq - 1u];
      }

      id<CAMetalDrawable> mtlDrawable =
          drawable ? metal_direct::mtlDrawable(WMT::MetalDrawable{drawable}) : nil;
      if (mtlDrawable) {
        [q waitForDrawable:mtlDrawable];
      }

      auto* state = acquireFeedbackSlot(seq, onComplete);

      MTL4CommitOptions* opts = [[MTL4CommitOptions alloc] init];
      if (opts) {
        if (state->poolIndex >= 0 &&
            static_cast<std::size_t>(state->poolIndex) < kFeedbackPoolSize) {
          auto& cachedBlock = feedbackHandlerBlocks_[static_cast<std::size_t>(state->poolIndex)];
          if (!cachedBlock) {
            CommitFeedbackSlot* fixedSlot =
                &feedbackPool_[static_cast<std::size_t>(state->poolIndex)];
            MTL4CommitFeedbackHandler handler = [^(id<MTL4CommitFeedback> feedback) {
              NSError* fbErr = feedback.error;
              const bool ok = (fbErr == nil);
              if (!ok) {
                NSString* descStr = [fbErr description];
                util::logf(util::LogLevel::Error, "dxmt9-metal4",
                           "commit seq=%llu feedback error: domain=%s code=%ld desc=%s",
                           static_cast<unsigned long long>(fixedSlot->seq),
                           fbErr.domain ? fbErr.domain.UTF8String : "nil",
                           static_cast<long>(fbErr.code),
                           descStr ? descStr.UTF8String : "unknown");
              }
              const double gpuStart = feedback.GPUStartTime;
              const double gpuEnd = feedback.GPUEndTime;
              Metal4Context* ctx = fixedSlot->ctx;
              const std::uint64_t fbSeq = fixedSlot->seq;
              const CommitCompletionCallback cbFn = fixedSlot->onComplete;
              ctx->releaseFeedbackSlot(fixedSlot);
              ctx->finishCommitFeedback(fbSeq, ok, gpuStart, gpuEnd, cbFn);
            } copy];
            // Retained (+1), released in ~Metal4Context().
            cachedBlock = metal_direct::adoptRetainedObjC<metal_base::ObjcBlockTag>(handler);
          }
          [opts addFeedbackHandler:metal_direct::objcGet<MTL4CommitFeedbackHandler>(cachedBlock)];
        } else {
          [opts addFeedbackHandler:^(id<MTL4CommitFeedback> feedback) {
            NSError* fbErr = feedback.error;
            const bool ok = (fbErr == nil);
            if (!ok) {
              NSString* descStr = [fbErr description];
              util::logf(util::LogLevel::Error, "dxmt9-metal4",
                         "commit seq=%llu feedback error: domain=%s code=%ld desc=%s",
                         static_cast<unsigned long long>(state->seq),
                         fbErr.domain ? fbErr.domain.UTF8String : "nil",
                         static_cast<long>(fbErr.code),
                         descStr ? descStr.UTF8String : "unknown");
            }
            const double gpuStart = feedback.GPUStartTime;
            const double gpuEnd = feedback.GPUEndTime;
            Metal4Context* ctx = state->ctx;
            const std::uint64_t fbSeq = state->seq;
            const CommitCompletionCallback cbFn = state->onComplete;
            ctx->releaseFeedbackSlot(state);
            ctx->finishCommitFeedback(fbSeq, ok, gpuStart, gpuEnd, cbFn);
          }];
        }
      }

      [q commit:&cb count:1 options:opts];
      if (opts) {
        [opts release];
      }

      if (mtlDrawable) {
        [q signalDrawable:mtlDrawable];
        if (minPresentDuration > 0.0) {
          [mtlDrawable presentAfterMinimumDuration:minPresentDuration];
        } else {
          [mtlDrawable present];
        }
      }
      if (extraSignalEvent && extraSignalValue) {
        [q signalEvent:metal_direct::mtlEvent(extraSignalEvent) value:extraSignalValue];
      }
      id<MTLSharedEvent> slotDoneEv = nil;
      {
        std::lock_guard lock(allocMutex_);
        if (slot < allocators_.size()) {
          if (allocators_[slot].doneEvent) {
            slotDoneEv = metal_direct::objcGet<id<MTLSharedEvent>>(allocators_[slot].doneEvent);
          }
          allocators_[slot].lastSubmittedSeq = seq;
        }
        ringPolicy_.markSubmitted(slot, seq);
      }
      if (slotDoneEv) {
        [q signalEvent:slotDoneEv value:seq];
      }
      [q signalEvent:compEvent value:seq];
      if (residencySet_) {
        residencySet_->noteRecordingEnded();
      }
      rec = {};
      return seq;
    }
  }
  rec = {};
  return 0;
}

void Metal4Context::finishCommitFeedback(std::uint64_t seq, bool ok, double gpuStart, double gpuEnd,
                                         CommitCompletionCallback onComplete) noexcept {
  // Advance the contiguous GPU-completion watermark BEFORE invoking onComplete
  // so allocator reclamation (beginCommandBuffer -> waitForGpuSeq) never blocks
  // on external locks acquired inside onComplete (avoiding AB-BA deadlock),
  // while still strictly preventing out-of-order allocator reuse.
  std::uint64_t newGpuCompleted = 0u;
  {
    std::lock_guard lock(completionMutex_);
    if (seq == gpuContiguousCompletedSeq_ + 1u) {
      ++gpuContiguousCompletedSeq_;
      for (;;) {
        auto it = std::find(gpuOutOfOrderCompleted_.begin(), gpuOutOfOrderCompleted_.end(),
                            gpuContiguousCompletedSeq_ + 1u);
        if (it == gpuOutOfOrderCompleted_.end()) {
          break;
        }
        *it = gpuOutOfOrderCompleted_.back();
        gpuOutOfOrderCompleted_.pop_back();
        ++gpuContiguousCompletedSeq_;
      }
    } else if (seq > gpuContiguousCompletedSeq_ + 1u) {
      gpuOutOfOrderCompleted_.push_back(seq);
    }
    newGpuCompleted = gpuContiguousCompletedSeq_;
    gpuCompletedSeq_.store(newGpuCompleted, std::memory_order_release);
  }
  if (residencySet_) {
    residencySet_->noteCompletedSeq(newGpuCompleted);
  }
  completionCv_.notify_all();

  if (onComplete) {
    onComplete.invoke(ok, gpuStart, gpuEnd);
  }
  {
    std::lock_guard lock(completionMutex_);
    if (seq == contiguousCompletedSeq_ + 1u) {
      ++contiguousCompletedSeq_;
      for (;;) {
        auto it = std::find(outOfOrderCompleted_.begin(), outOfOrderCompleted_.end(),
                            contiguousCompletedSeq_ + 1u);
        if (it == outOfOrderCompleted_.end()) {
          break;
        }
        *it = outOfOrderCompleted_.back();
        outOfOrderCompleted_.pop_back();
        ++contiguousCompletedSeq_;
      }
    } else if (seq > contiguousCompletedSeq_ + 1u) {
      outOfOrderCompleted_.push_back(seq);
    }
    completedSeq_.store(contiguousCompletedSeq_, std::memory_order_release);
  }
  completionCv_.notify_all();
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
  std::unique_lock lock(completionMutex_);
  completionCv_.wait(lock, [this, targetSeq] {
    return completedSeq_.load(std::memory_order_acquire) >= targetSeq;
  });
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
      struct ReusableAttachmentMap {
        MTLLogicalToPhysicalColorAttachmentMap* map = nil;
        ReusableAttachmentMap() { map = [[MTLLogicalToPhysicalColorAttachmentMap alloc] init]; }
        ~ReusableAttachmentMap() {
          if (map) {
            [map release];
            map = nil;
          }
        }
      };
      thread_local ReusableAttachmentMap tlsMap;
      MTLLogicalToPhysicalColorAttachmentMap* map = tlsMap.map;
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
