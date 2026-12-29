// @formal-binding: domain=present lean=Dxmt9Semantics.TexturePolicyPresentSemantics tla=formal/tla/present/AsyncLatestFrameRing.tla
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CABase.h>
#import <QuartzCore/CAMetalLayer.h>
#import <pthread/qos.h>

#include "present/async/dxmt9_async_presenter.hpp"
#include "config/runtime_config.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"

#include <chrono>
#include <utility>

namespace dxmt9 {

AsyncPresenter::~AsyncPresenter() {
  shutdown();
}

bool AsyncPresenter::isReadyFor(std::uint32_t width, std::uint32_t height,
                                metal_base::PixelFormat pixelFormat) const noexcept {
  if (!ring_ || !threadStarted_ || !presentQueue_ || width == 0u || height == 0u) {
    return false;
  }
  const auto fmtRaw = static_cast<uint32_t>(pixelFormat);
  std::lock_guard lock(slotsMutex_);
  return !pipeline::generated::asyncPresentRingNeedsRealloc(
      slotWidth_, slotHeight_, slotFormat_, width, height, fmtRaw,
      static_cast<bool>(slotTextures_[0]));
}

void AsyncPresenter::setDisplaySyncEnabled(bool enabled) noexcept {
  const bool prev = displaySyncEnabled_.exchange(enabled, std::memory_order_acq_rel);
  if (prev != enabled && deadline_) {
    deadline_->reset();
  }
}

void AsyncPresenter::setDisplayRefreshHz(double refreshHz) noexcept {
  if (refreshHz >= 24.0 && refreshHz <= 480.0) {
    displayRefreshHz_.store(refreshHz, std::memory_order_release);
  }
}

bool AsyncPresenter::barrierAndReset() noexcept {
  if (!ring_) {
    if (deadline_) {
      deadline_->reset();
    }
    return true;
  }
  ring_->bumpGenerationAndRetireReady();
  if (!ring_->waitIdleForBarrier()) {
    return false;
  }
  if (deadline_) {
    deadline_->reset();
  }
  return true;
}

metal_base::MtlTextureHandle AsyncPresenter::copySlotTexture(std::size_t slot) const noexcept {
  if (slot >= AsyncLatestFrameRingState::kSlotCount) {
    return {};
  }
  std::lock_guard lock(slotsMutex_);
  return slotTextures_[slot];
}

bool AsyncPresenter::ensureResourcesLockedOut(metal_base::MtlDeviceRef device,
                                              metal_base::MtlLayerRef layer, std::uint32_t width,
                                              std::uint32_t height,
                                              metal_base::PixelFormat pixelFormat,
                                              metal4::Metal4LayerResidencyTarget& m4ctx,
                                              bool* outTimedOut) {
  if (outTimedOut) *outTimedOut = false;
  if (!layer || width == 0u || height == 0u) {
    return false;
  }
  layer_ = layer;
  const auto fmtRaw = static_cast<uint32_t>(pixelFormat);
  if (!ring_) {
    ring_ = std::make_shared<AsyncLatestFrameRingState>();
  }
  if (!deadline_) {
    deadline_ = std::make_shared<AsyncPresentDeadlineController>();
    deadline_->updateRefreshHz(displayRefreshHz_.load(std::memory_order_acquire));
  }
  bool needRealloc = false;
  {
    std::lock_guard lock(slotsMutex_);
    needRealloc = pipeline::generated::asyncPresentRingNeedsRealloc(
        slotWidth_, slotHeight_, slotFormat_, width, height, fmtRaw,
        static_cast<bool>(slotTextures_[0]));
  }
  if (needRealloc) {
    ring_->bumpGenerationAndRetireReady();
    if (!ring_->waitIdleForBarrier()) {
      if (outTimedOut) *outTimedOut = true;
      return false;
    }
    deadline_->reset();
    id<MTLDevice> mtlDev = metal_direct::mtlDevice(device);
    if (!mtlDev) {
      return false;
    }
    std::array<metal_base::MtlTextureHandle, AsyncLatestFrameRingState::kSlotCount> newSlots{};
    @autoreleasepool {
      MTLTextureDescriptor* desc =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:(MTLPixelFormat)pixelFormat
                                                             width:width
                                                            height:height
                                                         mipmapped:NO];
      if (!desc) {
        return false;
      }
      desc.storageMode = MTLStorageModePrivate;
      desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
      if (util::runtimeConfig().metalFxSpatial) {
        desc.usage |= MTLTextureUsageShaderWrite;
      }
      for (std::size_t i = 0u; i < AsyncLatestFrameRingState::kSlotCount; ++i) {
        id<MTLTexture> tex = [mtlDev newTextureWithDescriptor:desc];
        if (!tex) {
          return false;
        }
        tex.label = [NSString stringWithFormat:@"dxmt9_async_present_slot_%zu", i];
        newSlots[i] = metal_direct::adoptNewRetained<metal_base::MtlTextureHandle>(tex);
      }
    }
    for (auto& tex : newSlots) {
      m4ctx.addResidentAllocation(tex.handle);
    }
    std::array<metal_base::MtlTextureHandle, AsyncLatestFrameRingState::kSlotCount> oldSlots{};
    metal4::Metal4LayerResidencyTarget* prevOwner = nullptr;
    {
      std::lock_guard lock(slotsMutex_);
      oldSlots = std::move(slotTextures_);
      slotTextures_ = std::move(newSlots);
      slotWidth_ = width;
      slotHeight_ = height;
      slotFormat_ = fmtRaw;
      prevOwner = residencyOwner_;
      residencyOwner_ = &m4ctx;
    }
    for (auto& oldTex : oldSlots) {
      if (oldTex) {
        if (prevOwner) {
          prevOwner->removeResidentAllocation(oldTex.handle);
        }
        oldTex.reset();
      }
    }
  }
  if (!presentQueue_) {
    id<MTLDevice> mtlDev = metal_direct::mtlDevice(device);
    @autoreleasepool {
      id<MTLCommandQueue> q = [mtlDev newCommandQueue];
      if (!q) {
        return false;
      }
      q.label = @"dxmt9_async_present_queue";
      presentQueue_ = metal_direct::adoptRetainedObjC<metal_base::MtlCommandQueueTag>(q);
    }
  }
  if (!threadStarted_) {
    ring_->clearStop();
    threadStarted_ = true;
    presentThread_ = std::thread([this] { runLoop(); });
  }
  return true;
}

AsyncPresenter::AcquireSlotResult AsyncPresenter::acquireSlot(
    metal_base::MtlDeviceRef device, metal_base::MtlLayerRef layer, std::uint32_t width,
    std::uint32_t height, metal_base::PixelFormat pixelFormat,
    metal4::Metal4LayerResidencyTarget& m4ctx) {
  AcquireSlotResult out{};
  bool timedOut = false;
  if (!ensureResourcesLockedOut(device, layer, width, height, pixelFormat, m4ctx, &timedOut)) {
    out.timedOut = timedOut;
    return out;
  }
  std::uint64_t serial = 0u;
  std::uint64_t gen = 0u;
  const auto slotOpt = ring_->acquireFreeSlot(serial, gen);
  if (!slotOpt) {
    return out;
  }
  out.ok = true;
  out.ring = ring_;
  out.slot = *slotOpt;
  out.serial = serial;
  out.generation = gen;
  return out;
}

void AsyncPresenter::runLoop() {
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  auto ring = ring_;
  auto deadline = deadline_;
  if (!ring) {
    return;
  }
  while (ring->waitUntilReadyOrStop()) {
    @autoreleasepool {
      CAMetalLayer* mtlLayer = metal_direct::mtlLayer(layer_);
      if (!mtlLayer) {
        continue;
      }
      const bool displaySynced = displaySyncEnabled_.load(std::memory_order_acquire);
      AsyncPresentDeadlineController::Plan deadlinePlan{};
      if (displaySynced && deadline) {
        deadline->updateRefreshHz(displayRefreshHz_.load(std::memory_order_acquire));
        const std::uint64_t expectedGen = ring->generation();
        const std::uint64_t nowNs = static_cast<std::uint64_t>(CACurrentMediaTime() * 1.0e9);
        deadlinePlan = deadline->planNextPresent(nowNs);
        if (deadlinePlan.sleepNs > 0u) {
          if (!ring->waitUntilDeadlineOrStop(expectedGen,
                                             std::chrono::nanoseconds(deadlinePlan.sleepNs))) {
            continue;
          }
        }
      }
      if ([mtlLayer respondsToSelector:@selector(setAllowsNextDrawableTimeout:)]) {
        mtlLayer.allowsNextDrawableTimeout = YES;
      }
      id<CAMetalDrawable> drawable = [mtlLayer nextDrawable];
      if (!drawable) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
      // Post-nextDrawable late-latch: claim freshest completed slot AFTER
      // acquiring the drawable so frame age stays minimal (R-BACK-6.17).
      std::uint64_t serial = 0u;
      std::uint64_t gen = 0u;
      const auto slotOpt = ring->claimFreshestReady(serial, gen);
      if (!slotOpt) {
        continue;
      }
      const std::size_t slot = *slotOpt;
      const metal_base::MtlTextureHandle slotTexCopy = copySlotTexture(slot);
      id<MTLTexture> srcTex = slotTexCopy ? metal_direct::mtlTexture(slotTexCopy) : nil;
      id<MTLTexture> dstTex = [drawable texture];
      id<MTLCommandQueue> q =
          presentQueue_ ? metal_direct::objcGet<id<MTLCommandQueue>>(presentQueue_) : nil;
      if (!pipeline::generated::asyncPresentSlotBlitCompatible(
              srcTex != nil, dstTex != nil, q != nil,
              srcTex ? static_cast<std::uint64_t>([srcTex width]) : 0u,
              srcTex ? static_cast<std::uint64_t>([srcTex height]) : 0u,
              srcTex ? static_cast<std::uint64_t>([srcTex pixelFormat]) : 0u,
              dstTex ? static_cast<std::uint64_t>([dstTex width]) : 0u,
              dstTex ? static_cast<std::uint64_t>([dstTex height]) : 0u,
              dstTex ? static_cast<std::uint64_t>([dstTex pixelFormat]) : 0u)) {
        ring->finishPresenting(slot);
        continue;
      }
      id<MTLCommandBuffer> cb = [q commandBuffer];
      if (!cb) {
        ring->finishPresenting(slot);
        continue;
      }
      id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
      if (!blit) {
        ring->finishPresenting(slot);
        continue;
      }
      [blit copyFromTexture:srcTex
                sourceSlice:0
                sourceLevel:0
               sourceOrigin:MTLOriginMake(0, 0, 0)
                 sourceSize:MTLSizeMake([dstTex width], [dstTex height], 1)
                  toTexture:dstTex
           destinationSlice:0
           destinationLevel:0
          destinationOrigin:MTLOriginMake(0, 0, 0)];
      [blit endEncoding];
      const std::uint64_t submitNs = static_cast<std::uint64_t>(CACurrentMediaTime() * 1.0e9);
      const std::uint64_t targetVsyncNs = deadlinePlan.targetVsyncNs;
      if (displaySynced && deadline) {
        [drawable addPresentedHandler:^(id<MTLDrawable> presentedDrawable) {
          const CFTimeInterval pt = [presentedDrawable presentedTime];
          if (pt > 0.0) {
            deadline->observePresented(static_cast<std::uint64_t>(pt * 1.0e9), targetVsyncNs);
          }
        }];
        [cb addCompletedHandler:^(id<MTLCommandBuffer>) {
          const std::uint64_t doneNs = static_cast<std::uint64_t>(CACurrentMediaTime() * 1.0e9);
          if (doneNs > submitNs) {
            deadline->observeBlitCompleted(doneNs - submitNs);
          }
          ring->finishPresenting(slot);
        }];
        deadline->markCommitted(targetVsyncNs);
      } else {
        [cb addCompletedHandler:^(id<MTLCommandBuffer>) {
          ring->finishPresenting(slot);
        }];
      }
      [cb presentDrawable:drawable];
      [cb commit];
    }
  }
}

void AsyncPresenter::shutdown() noexcept {
  if (ring_) {
    ring_->requestStop();
  }
  if (presentThread_.joinable()) {
    presentThread_.join();
  }
  threadStarted_ = false;
  if (ring_) {
    (void)ring_->waitIdleForBarrier(std::chrono::milliseconds(1000));
  }
  if (presentQueue_) {
    @autoreleasepool {
      id<MTLCommandQueue> q = metal_direct::objcGet<id<MTLCommandQueue>>(presentQueue_);
      if (q) {
        id<MTLCommandBuffer> drainCb = [q commandBuffer];
        if (drainCb) {
          [drainCb commit];
          [drainCb waitUntilCompleted];
        }
      }
    }
    presentQueue_.reset();
  }
  if (deadline_) {
    deadline_->reset();
    deadline_.reset();
  }
  std::array<metal_base::MtlTextureHandle, AsyncLatestFrameRingState::kSlotCount> oldSlots{};
  metal4::Metal4LayerResidencyTarget* owner = nullptr;
  {
    std::lock_guard lock(slotsMutex_);
    oldSlots = std::move(slotTextures_);
    owner = residencyOwner_;
    residencyOwner_ = nullptr;
    slotWidth_ = 0u;
    slotHeight_ = 0u;
    slotFormat_ = 0u;
  }
  for (auto& tex : oldSlots) {
    if (tex) {
      if (owner) {
        owner->removeResidentAllocation(tex.handle);
      }
      tex.reset();
    }
  }
  ring_.reset();
  layer_ = metal_base::MtlLayerRef{};
}

}  // namespace dxmt9
