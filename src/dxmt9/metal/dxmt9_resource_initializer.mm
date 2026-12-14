#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_resource_initializer.hpp"

#include "dxmt9/assert.hpp"
#include "dxmt9_command_queue.hpp"
#include "perf/dxmt9_capture.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "dxmt9_query_policy.hpp"
#include "perf/dxmt9_queue.hpp"
#include "resources/dxmt9_resource_pool.hpp"
#include "resources/dxmt9_texture_upload_outcome.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <utility>
#include <vector>

namespace dxmt9::resources {

namespace {

using core::Format;
using core::Handle;
using core::TextureDesc;
using core::TextureHandle;

using dxmt9::core::metalcapture::gpuDumpTextureHandle;
using dxmt9::core::metalcapture::gpuDumpTexturePath;
using dxmt9::core::metalcapture::writeTextureBmp;
using dxmt9::core::metalqueue::emitTextureTraceLine;

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

bool shouldDumpGpuTexture(Handle handle) {
  const u64 wanted = gpuDumpTextureHandle();
  return wanted != 0ull && handle.value == wanted;
}

void emitUploadTrace(Pool& pool, TextureHandle handle, u32 level, u32 width, u32 height, u32 pitch,
                     std::span<const u8> bytes) {
  u32 minAlpha = 255u;
  u32 maxAlpha = 0u;
  u64 nonZeroAlpha = 0u;
  u64 nonZeroRgb = 0u;
  auto* rec = pool.findTexture(handle.value);
  if (rec &&
      (rec->desc.format == Format::A8R8G8B8 || rec->desc.format == Format::A8B8G8R8 ||
       rec->desc.format == Format::X8R8G8B8 || rec->desc.format == Format::X8B8G8R8) &&
      pitch >= width * 4u) {
    for (u32 y = 0; y < height; ++y) {
      const u8* row = bytes.data() + static_cast<std::size_t>(y) * pitch;
      for (u32 x = 0; x < width; ++x) {
        const u8 b = row[static_cast<std::size_t>(x) * 4u + 0u];
        const u8 g = row[static_cast<std::size_t>(x) * 4u + 1u];
        const u8 r = row[static_cast<std::size_t>(x) * 4u + 2u];
        const u8 a = row[static_cast<std::size_t>(x) * 4u + 3u];
        minAlpha = std::min<u32>(minAlpha, a);
        maxAlpha = std::max<u32>(maxAlpha, a);
        nonZeroAlpha += (a != 0u) ? 1u : 0u;
        nonZeroRgb += (r != 0u || g != 0u || b != 0u) ? 1u : 0u;
      }
    }
  }
  std::ostringstream out;
  out << "[dxmt9-texture] upload handle=0x" << std::hex << handle.value << std::dec
      << " level=" << level << " size=" << width << "x" << height << " pitch=" << pitch
      << " bytes=" << bytes.size() << " alphaMin=" << minAlpha << " alphaMax=" << maxAlpha
      << " nonZeroAlpha=" << nonZeroAlpha << " nonZeroRgb=" << nonZeroRgb << " head=";
  const std::size_t preview = std::min<std::size_t>(16, bytes.size());
  for (std::size_t i = 0; i < preview; ++i) {
    if (i) out << ',';
    out << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(bytes[i])
        << std::dec;
  }
  emitTextureTraceLine(out.str());
}

bool shouldZeroInitializeTexture(const TextureDesc& desc) {
  return desc.pool == core::Pool::Default && (desc.usage & core::UsageRenderTarget) != 0u &&
         (desc.usage & core::UsageDepthStencil) == 0u && desc.type != core::TextureType::Volume &&
         core::bytesPerPixel(desc.format) != 0u;
}

void emitZeroInitTrace(TextureHandle handle, const TextureDesc& desc, u32 subresourceCount) {
  if (!debug::shouldTraceTexture(handle)) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-texture] zero-init handle=0x" << std::hex << handle.value << std::dec
      << " size=" << desc.width << "x" << desc.height << "x" << desc.depth
      << " levels=" << std::max(1u, desc.levels) << " subresources=" << subresourceCount
      << " fmt=" << static_cast<unsigned>(desc.format) << " usage=0x" << std::hex << desc.usage
      << std::dec;
  emitTextureTraceLine(out.str());
}

void dumpTextureSnapshotUnlocked(CommandQueue& queue, Pool& pool,
                                 metal_base::MtlDeviceHandle device, Handle handle,
                                 const TextureDesc& desc, obj_handle_t sourceTextureHandle) {
  if (!sourceTextureHandle || !shouldDumpGpuTexture(handle) ||
      pool.dumpedGpuTextures.contains(handle.value)) {
    return;
  }
  if (desc.levels == 0 || desc.width == 0 || desc.height == 0) return;
  const char* path = gpuDumpTexturePath();
  if (!path || path[0] == '\0') return;
  if (desc.format != Format::A8R8G8B8 && desc.format != Format::X8R8G8B8 &&
      desc.format != Format::A8B8G8R8 && desc.format != Format::X8B8G8R8) {
    std::ostringstream out;
    out << "[dxmt9-texture] gpu-dump skip handle=0x" << std::hex << handle.value << std::dec
        << " unsupported-format=" << static_cast<unsigned>(desc.format);
    emitTextureTraceLine(out.str());
    pool.dumpedGpuTextures.insert(handle.value);
    return;
  }

  metal_base::MtlTextureRef srcTex{sourceTextureHandle};
  id<MTLTexture> srcMtlTex = metal_direct::mtlTexture(srcTex);
  auto* m4 = queue.metal4();
  if (!m4) return;
  const u32 w = std::max(1u, desc.width);
  const u32 h = std::max(1u, desc.height);
  const u32 pitch = w * 4u;
  std::vector<u8> bytes(static_cast<std::size_t>(pitch) * h);
  void* readPtr = nullptr;
  auto readBuf = metal_direct::newBufferDirect(
      device, bytes.size(), MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked,
      &readPtr);
  if (!readBuf || !readPtr) return;
  perf::countMetalBuffer(bytes.size());

  ScopedResidencyPin pin(&queue.residencySet());
  pin.pin(sourceTextureHandle);
  pin.pin(readBuf.handle);
  queue.commitResidencySetIfDirty();

  auto rec = m4->beginCommandBuffer();
  if (!rec.valid()) return;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4CommandBuffer> cb4 = metal_direct::objcCast<id<MTL4CommandBuffer>>(rec.commandBuffer);
      id<MTL4ComputeCommandEncoder> comp = cb4 ? [cb4 computeCommandEncoder] : nil;
      if (!comp) {
        m4->abortCommandBuffer(rec);
        return;
      }
      [comp barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                       beforeStages:MTLStageBlit
                  visibilityOptions:MTL4VisibilityOptionDevice];
      [comp copyFromTexture:srcMtlTex
                       sourceSlice:0
                       sourceLevel:0
                      sourceOrigin:MTLOriginMake(0, 0, 0)
                        sourceSize:MTLSizeMake(w, h, 1)
                          toBuffer:metal_direct::mtlBuffer(metal_base::MtlBufferRef{readBuf.handle})
                 destinationOffset:0
            destinationBytesPerRow:pitch
          destinationBytesPerImage:0];
      [comp endEncoding];
    }
  }
  const auto dumpStarted = std::chrono::steady_clock::now();
  const auto seq = m4->commitCommandBuffer(rec, kNullObjHandle, 0.0, {});
  if (seq != 0u) {
    m4->waitForSeq(seq);
  }
  perf::countSyncWait(
      static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - dumpStarted)
                                     .count()));
  std::memcpy(bytes.data(), readPtr, bytes.size());
  const bool wrote = writeTextureBmp(path, desc.format, w, h, pitch, bytes);
  std::ostringstream out;
  out << "[dxmt9-texture] gpu-dump handle=0x" << std::hex << handle.value << std::dec
      << " size=" << desc.width << "x" << desc.height
      << " format=" << static_cast<unsigned>(desc.format) << " path=" << path
      << " wrote=" << (wrote ? 1 : 0);
  emitTextureTraceLine(out.str());
  pool.dumpedGpuTextures.insert(handle.value);
}

}  // namespace

Initializer::Initializer(CommandQueue& queue, Pool& pool, metal_base::MtlDeviceHandle device)
    : queue_(&queue), pool_(&pool), device_(std::move(device)) {
  queryTrackingEnabled_ = query::asynchronousFencesEnabled();
  // Allocate the SharedEvent eagerly when we have a real device. On the
  // null-device test path event_ stays empty and flushToWait becomes a
  // no-op.
  if (device_) {
    event_ = metal_direct::adoptNewRetained<metal_base::MtlSharedEventHandle>(
        [metal_direct::mtlDevice(device_) newSharedEvent]);
  }
}

void Initializer::uploadTextureLevel(core::TextureHandle handle, std::uint32_t level,
                                     std::uint32_t width, std::uint32_t height, std::uint32_t depth,
                                     std::uint32_t pitch, std::uint32_t slicePitch,
                                     std::span<const std::uint8_t> bytes) {
  if (debug::shouldTraceTexture(handle)) {
    std::lock_guard lock(queue_->mutex_);
    emitUploadTrace(*pool_, handle, level, width, height, pitch, bytes);
  }
  // stageTextureUploadWithOutcome either does an immediate replaceRegion
  // (shared mode, returns nullopt staging) or allocates+populates a staging
  // texture (private mode, returns StagingCopy) without holding queue_->mutex_.
  auto staged = pool_->stageTextureUploadWithOutcome(device_, handle, level, width, height, depth,
                                                     pitch, slicePitch, bytes.data(), bytes.size());
  const auto outcome = textureUploadStageOutcome({
      .destinationPresent = staged.destinationPresent,
      .physicalBackingPresent = staged.physicalBackingPresent,
      .subresourceValid = staged.subresourceValid,
      .sourceNonempty = !bytes.empty(),
      .stagingRequired = staged.stagingRequired,
      .stagingProduced = staged.staging.has_value(),
  });
  if (outcome != TextureUploadStageOutcome::ImmediateShared ||
      (level == 0 && shouldDumpGpuTexture(handle))) {
    std::lock_guard lock(queue_->mutex_);
    if (outcome == TextureUploadStageOutcome::Failed) {
      failTextureUploadUnlocked();
      return;
    }
    if (outcome == TextureUploadStageOutcome::DeferredStaging) {
      enqueuePendingUploadUnlocked(std::move(*staged.staging));
    }

    // gpu-dump sidechannel: only meaningful after the destination is fully
    // populated. Flush any pending deferred work synchronously so the
    // snapshot sees the final GPU-side texture.
    if (level == 0 && shouldDumpGpuTexture(handle)) {
      auto flushResult = flushToWaitUnlocked();
      if (flushResult.event && flushResult.value > 0) {
        // Wait synchronously (CPU-side) so the gpu-dump blit sees final data.
        [metal_direct::mtlSharedEvent(metal_base::MtlSharedEventRef{event_.handle})
            waitUntilSignaledValue:flushResult.value
                         timeoutMS:1000];
      }
      if (auto* rec = pool_->findTexture(handle.value); rec && rec->texture) {
        dumpTextureSnapshotUnlocked(*queue_, *pool_, device_, handle, rec->desc,
                                    rec->texture.handle);
      }
    }
  }
}

void Initializer::initializeTextureZero(core::TextureHandle handle) {
  // Arena lookup uses Pool's internal shared mutex without holding queue_->mutex_.
  auto* record = pool_->findTexture(handle.value);
  if (!record || !record->texture) {
    std::lock_guard lock(queue_->mutex_);
    failTextureUploadUnlocked();
    return;
  }
  if (!shouldZeroInitializeTexture(record->desc)) {
    return;
  }

  const auto& desc = record->desc;
  const u32 mipLevels = std::max(1u, record->physicalMipLevels);
  const u32 sliceCount = desc.type == core::TextureType::Cube ? 6u : 1u;
  emitZeroInitTrace(handle, desc, sliceCount * mipLevels);

  id<MTLTexture> mtlTex = metal_direct::mtlTexture(record->texture);
  const bool gpuClearEligible = mtlTex != nil &&
                                (([mtlTex usage] & MTLTextureUsageRenderTarget) != 0) &&
                                ([mtlTex storageMode] != MTLStorageModeMemoryless);
  if (!gpuClearEligible) {
    std::lock_guard lock(queue_->mutex_);
    failTextureUploadUnlocked();
    return;
  }

  // Deferred GPU MTLLoadActionClear zero-initialization: zero CPU zero-buffer
  // allocation, zero staging MTLTexture creation, zero replaceRegion traffic,
  // and minimal queue_->mutex_ hold (POD push only).
  Pool::StagingCopy op{};
  op.isZeroInitClear = true;
  op.destTexture = record->texture;
  op.destHandle = handle;
  op.destIsHeapBacked = record->isHeapBacked;
  op.destHeap = record->heap;
  op.mipLevel = mipLevels;  // mip level count to clear [0..mipLevels)
  op.slice = sliceCount;    // array/cube slice count to clear [0..sliceCount)
  op.width = std::max(1u, desc.width);
  op.height = std::max(1u, desc.height);

  std::lock_guard lock(queue_->mutex_);
  enqueuePendingUploadUnlocked(std::move(op));
}

core::HResult Initializer::enqueueGenerateMipmaps(core::TextureHandle handle) {
  std::lock_guard lock(queue_->mutex_);
  auto* record = pool_->findTexture(handle.value);
  if (!record) {
    return core::D3DERR_INVALIDCALL;
  }
  if (!record->texture || record->physicalMipLevels <= 1u) {
    return core::D3D_OK;
  }
  Pool::StagingCopy op{};
  op.isGenerateMipmaps = true;
  op.destTexture = record->texture;
  op.destHandle = handle;
  op.destIsHeapBacked = record->isHeapBacked;
  op.destHeap = record->heap;
  enqueuePendingUploadUnlocked(std::move(op));
  return core::D3D_OK;
}

Initializer::FlushResult Initializer::flushToWait() {
  if (!hasPendingUploads_.load(std::memory_order_acquire)) {
    FlushResult result{};
    if (event_) {
      result.event = metal_base::MtlEventRef{event_.handle};
    }
    result.value = lastSignaledValueAtomic_.load(std::memory_order_acquire);
    return result;
  }
  std::lock_guard lock(queue_->mutex_);
  return flushToWaitUnlocked();
}

bool Initializer::takePendingOps(std::vector<Pool::StagingCopy>& out) {
  if (!hasPendingUploads_.load(std::memory_order_acquire)) {
    return false;
  }
  std::lock_guard lock(queue_->mutex_);
  if (pendingUploads_.empty()) {
    hasPendingUploads_.store(false, std::memory_order_release);
    return false;
  }
  if (out.empty()) {
    out.swap(pendingUploads_);
  } else {
    out.reserve(out.size() + pendingUploads_.size());
    for (auto& op : pendingUploads_) {
      out.push_back(std::move(op));
    }
    pendingUploads_.clear();
  }
  hasPendingUploads_.store(false, std::memory_order_release);
  return true;
}

bool Initializer::hasPendingUploadsUnlocked() const noexcept {
  return !pendingUploads_.empty();
}

Initializer::QueryProgress Initializer::queryProgressUnlocked() noexcept {
  const auto signaled =
      event_ ? static_cast<std::uint64_t>([metal_direct::mtlSharedEvent(event_) signaledValue])
             : 0ull;
  if (!queryTrackingEnabled_) {
    return {lastSignaledValue_, signaled, queryUploads_.failed()};
  }
  const auto completed = queryUploads_.poll(signaled, [](const auto& statusAtom) {
    const std::uint8_t st = statusAtom ? statusAtom->load(std::memory_order_acquire) : 2u;
    return st == 2u   ? query::UploadStatus::Failed
           : st == 1u ? query::UploadStatus::Complete
                      : query::UploadStatus::Pending;
  });
  if (queryUploads_.failed()) queue_->requestSchedulingStopLocked();
  return {lastSignaledValue_, completed, queryUploads_.failed()};
}

void Initializer::failTextureUploadUnlocked() noexcept {
  // This latch survives setup before the capture sink exists. A checkpoint
  // must not authenticate a prefix which silently lost an upload before it
  // acquired any pending/submission receipt.
  queryUploads_.fail();
}

void Initializer::enqueuePendingUploadUnlocked(Pool::StagingCopy staging) {
  // TLA+: ResourceLifetime!StageInitializerUpload / NoUseAfterFree is asserted
  // where the StagingCopy is BUILT (Pool::stageTextureUpload, right after
  // `out.destTexture = texture`), not here. Both production callers enqueue
  // exactly that function's result, so a copy reaching this point has already
  // been checked, and re-asserting at the entry point only constrains callers
  // that never carry a destination at all -- including the empty placeholder
  // `{}` that dxmt9-encode-scheduling-progress-spec enqueues to exercise the
  // empty-to-non-empty wake hook, which the duplicate aborted on.
  try {
    pendingUploads_.push_back(std::move(staging));
    hasPendingUploads_.store(true, std::memory_order_release);
  } catch (...) {
    failTextureUploadUnlocked();
    throw;
  }
}

Initializer::FlushCompletionSlot* Initializer::acquireFlushSlot() noexcept {
  std::uint32_t mask = flushFreeMask_.load(std::memory_order_acquire);
  while (mask != 0u) {
    const unsigned idx = static_cast<unsigned>(__builtin_ctz(mask));
    const std::uint32_t bit = 1u << idx;
    if (flushFreeMask_.compare_exchange_weak(mask, mask & ~bit, std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
      auto& s = flushPool_[idx];
      s.owner = this;
      s.queue = queue_;
      s.poolIndex = static_cast<std::int32_t>(idx);
      s.uploads.clear();
      s.status.reset();
      return &s;
    }
  }
  auto* heapSlot = std::make_unique<FlushCompletionSlot>().release();
  heapSlot->owner = this;
  heapSlot->queue = queue_;
  heapSlot->poolIndex = -1;
  return heapSlot;
}

void Initializer::releaseFlushSlot(FlushCompletionSlot* slot) noexcept {
  if (!slot) return;
  const std::int32_t idx = slot->poolIndex;
  slot->uploads.clear();
  slot->status.reset();
  slot->owner = nullptr;
  slot->queue = nullptr;
  if (idx >= 0 && static_cast<std::size_t>(idx) < kFlushPoolSize) {
    flushFreeMask_.fetch_or(1u << static_cast<unsigned>(idx), std::memory_order_release);
  } else {
    std::unique_ptr<FlushCompletionSlot>{slot};
  }
}

Initializer::FlushResult Initializer::flushToWaitUnlocked() {
  FlushResult result{};
  if (event_) {
    result.event = metal_base::MtlEventRef{event_.handle};
  }
  if (pendingUploads_.empty()) {
    result.value = lastSignaledValue_;
    return result;
  }
  if (queryTrackingEnabled_) {
    (void)queryProgressUnlocked();
    if (!queryUploads_.admit(bool(event_), nextEventValue_)) {
      // This helper also runs before ordinary encode, not only at Query END.
      // Do not let a rejected upload masquerade as an empty successful flush.
      queue_->requestSchedulingStopLocked();
      result.value = lastSignaledValue_;
      return result;
    }
  }
  // Encode all queued staging→private blits into one Metal 4 command buffer
  // on the single MTL4CommandQueue and commit WITHOUT waiting.
  auto* m4 = queue_ ? queue_->metal4() : nullptr;
  auto rec = m4 ? m4->beginCommandBuffer() : metal4::Metal4ActiveRecording{};
  if (!rec.valid()) {
    if (queryTrackingEnabled_) {
      queryUploads_.fail();
      queue_->requestSchedulingStopLocked();
    }
    pendingUploads_.clear();
    hasPendingUploads_.store(false, std::memory_order_release);
    result.value = lastSignaledValue_;
    return result;
  }
  const std::uint64_t value = nextEventValue_++;
  auto& residency = queue_->residencySet();
  auto* compState = acquireFlushSlot();
  compState->uploads.swap(pendingUploads_);
  pendingUploads_.clear();
  hasPendingUploads_.store(false, std::memory_order_release);
  for (const auto& u : compState->uploads) {
    if (u.stagingTexture.handle) {
      residency.addTransientAllocation(u.stagingTexture.handle);
    }
    if (u.stagingBuffer.handle) {
      residency.addTransientAllocation(u.stagingBuffer.handle);
    }
    if (u.destIsHeapBacked && u.destHeap.handle) {
      residency.addAllocation(u.destHeap.handle);
    } else if (u.destTexture.handle) {
      residency.addAllocation(u.destTexture.handle);
    }
  }
  std::shared_ptr<std::atomic<std::uint8_t>> statusAtom;
  if (queryTrackingEnabled_) {
    statusAtom = std::make_shared<std::atomic<std::uint8_t>>(0u);
    compState->status = statusAtom;
  }
  bool ok = false;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4CommandBuffer> cb4 = metal_direct::objcCast<id<MTL4CommandBuffer>>(rec.commandBuffer);
      bool encodeOk = (cb4 != nil);
      id<MTL4ComputeCommandEncoder> comp = nil;
      bool needInitialQueueBarrier = true;
      const MTLOrigin origin = MTLOriginMake(0, 0, 0);
      // MTL4ComputeCommandEncoder executes blit copies concurrently by default.
      // Track per-destination handles across compute blits and zero-init clear
      // passes so inter-stage Fragment<->Blit and intra-encoder Blit->Blit
      // device-visibility barriers fire only on genuine same-resource hazards.
      std::vector<obj_handle_t> writtenDestTextures;
      std::vector<obj_handle_t> priorBlitWrittenTextures;
      std::vector<obj_handle_t> clearedTextures;
      writtenDestTextures.reserve(compState->uploads.size());
      priorBlitWrittenTextures.reserve(compState->uploads.size());
      clearedTextures.reserve(compState->uploads.size());
      MTL4RenderPassDescriptor* clearDesc = nil;

      auto closeComputeIfOpen = [&]() {
        if (comp) {
          [comp endEncoding];
          comp = nil;
          priorBlitWrittenTextures.insert(priorBlitWrittenTextures.end(),
                                          writtenDestTextures.begin(), writtenDestTextures.end());
          writtenDestTextures.clear();
        }
      };

      for (const auto& u : compState->uploads) {
        if (!encodeOk) break;
        DXMT9_ASSERT(lifetime::pendingInitializerReferenceSafe(true, u.destTexture.handle != 0));
        const obj_handle_t destH = u.destTexture.handle;
        if (u.isZeroInitClear) {
          closeComputeIfOpen();
          id<MTLTexture> destMtlTex = metal_direct::mtlTexture(u.destTexture);
          if (!destMtlTex) {
            encodeOk = false;
            break;
          }
          if (!clearDesc) {
            if (!reusableClearDesc4_) {
              reusableClearDesc4_ =
                  metal_direct::adoptRetainedObjC<metal_base::Mtl4RenderPassDescTag>(
                      [[MTL4RenderPassDescriptor alloc] init]);
            }
            clearDesc = metal_direct::objcGet<MTL4RenderPassDescriptor*>(reusableClearDesc4_);
            if (!clearDesc) {
              encodeOk = false;
              break;
            }
          }
          bool needBlitToFragForDest =
              std::find(priorBlitWrittenTextures.begin(), priorBlitWrittenTextures.end(), destH) !=
              priorBlitWrittenTextures.end();
          const u32 mipCount = std::max(1u, u.mipLevel);
          const u32 sliceCount = std::max(1u, u.slice);
          for (u32 sl = 0u; sl < sliceCount && encodeOk; ++sl) {
            for (u32 mip = 0u; mip < mipCount && encodeOk; ++mip) {
              MTLRenderPassColorAttachmentDescriptor* ca = clearDesc.colorAttachments[0];
              ca.texture = destMtlTex;
              ca.slice = sl;
              ca.level = mip;
              ca.loadAction = MTLLoadActionClear;
              ca.clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
              ca.storeAction = MTLStoreActionStore;
              clearDesc.renderTargetWidth = std::max(1u, u.width >> mip);
              clearDesc.renderTargetHeight = std::max(1u, u.height >> mip);
              id<MTL4RenderCommandEncoder> renc =
                  [cb4 renderCommandEncoderWithDescriptor:clearDesc];
              if (!renc) {
                encodeOk = false;
                break;
              }
              if (needInitialQueueBarrier) {
                [renc barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                                 beforeStages:MTLStageFragment
                            visibilityOptions:MTL4VisibilityOptionDevice];
                needInitialQueueBarrier = false;
                needBlitToFragForDest = false;
                priorBlitWrittenTextures.clear();
              } else if (needBlitToFragForDest) {
                [renc barrierAfterQueueStages:MTLStageBlit
                                 beforeStages:MTLStageFragment
                            visibilityOptions:MTL4VisibilityOptionDevice];
                needBlitToFragForDest = false;
                priorBlitWrittenTextures.clear();
              }
              [renc endEncoding];
            }
          }
          clearedTextures.push_back(destH);
          continue;
        }

        const bool clearedEarlier = std::find(clearedTextures.begin(), clearedTextures.end(),
                                              destH) != clearedTextures.end();
        if (!comp) {
          comp = [cb4 computeCommandEncoder];
          if (!comp) {
            encodeOk = false;
            break;
          }
          if (needInitialQueueBarrier) {
            [comp barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                             beforeStages:MTLStageBlit
                        visibilityOptions:MTL4VisibilityOptionDevice];
            needInitialQueueBarrier = false;
            clearedTextures.clear();
          } else if (clearedEarlier) {
            [comp barrierAfterQueueStages:MTLStageFragment
                             beforeStages:MTLStageBlit
                        visibilityOptions:MTL4VisibilityOptionDevice];
            clearedTextures.clear();
          }
        } else if (clearedEarlier) {
          [comp barrierAfterQueueStages:MTLStageFragment
                           beforeStages:MTLStageBlit
                      visibilityOptions:MTL4VisibilityOptionDevice];
          clearedTextures.clear();
        }
        const bool priorWrite = std::find(writtenDestTextures.begin(), writtenDestTextures.end(),
                                          destH) != writtenDestTextures.end();
        if (priorWrite) {
          [comp barrierAfterEncoderStages:MTLStageBlit
                      beforeEncoderStages:MTLStageBlit
                        visibilityOptions:MTL4VisibilityOptionDevice];
          writtenDestTextures.clear();
        }
        if (u.isGenerateMipmaps) {
          [comp generateMipmapsForTexture:metal_direct::mtlTexture(u.destTexture)];
        } else if (u.stagingBuffer) {
          const MTLSize size = MTLSizeMake(u.width, u.height, std::max(1u, u.depth));
          [comp copyFromBuffer:metal_direct::mtlBuffer(
                                   metal_base::MtlBufferRef{u.stagingBuffer.handle})
                     sourceOffset:0
                sourceBytesPerRow:u.stagingBytesPerRow
              sourceBytesPerImage:u.stagingBytesPerImage
                       sourceSize:size
                        toTexture:metal_direct::mtlTexture(u.destTexture)
                 destinationSlice:u.slice
                 destinationLevel:u.mipLevel
                destinationOrigin:origin];
        } else {
          const MTLSize size = MTLSizeMake(u.width, u.height, u.depth);
          [comp copyFromTexture:metal_direct::mtlTexture(
                                    metal_base::MtlTextureRef{u.stagingTexture.handle})
                    sourceSlice:0
                    sourceLevel:0
                   sourceOrigin:origin
                     sourceSize:size
                      toTexture:metal_direct::mtlTexture(u.destTexture)
               destinationSlice:u.slice
               destinationLevel:u.mipLevel
              destinationOrigin:origin];
        }
        writtenDestTextures.push_back(destH);
      }

      closeComputeIfOpen();
      if (clearDesc) {
        clearDesc.colorAttachments[0].texture = nil;
      }

      if (encodeOk) {
        queue_->commitResidencySetIfDirty();
        const auto onFlushDone = [](void* ud, bool cbOk, double, double) noexcept {
          auto* st = static_cast<FlushCompletionSlot*>(ud);
          if (!st) return;
          auto& res = st->queue->residencySet();
          for (const auto& u : st->uploads) {
            if (u.stagingTexture.handle) {
              res.removeTransientAllocation(u.stagingTexture.handle);
            }
            if (u.stagingBuffer.handle) {
              res.removeTransientAllocation(u.stagingBuffer.handle);
            }
            if (u.destIsHeapBacked && u.destHeap.handle) {
              res.removeAllocation(u.destHeap.handle);
            } else if (u.destTexture.handle) {
              res.removeAllocation(u.destTexture.handle);
            }
          }
          if (st->status) {
            st->status->store(cbOk ? 1u : 2u, std::memory_order_release);
          }
          st->owner->releaseFlushSlot(st);
        };
        const std::uint64_t submitted = m4->commitCommandBuffer(
            rec, kNullObjHandle, 0.0,
            metal4::Metal4Context::CommitCompletionCallback{onFlushDone, compState},
            event_ ? event_.handle : kNullObjHandle, event_ ? value : 0u);
        ok = (submitted != 0u);
      } else {
        m4->abortCommandBuffer(rec);
      }
    }
  }
  if (!ok) {
    for (const auto& u : compState->uploads) {
      if (u.stagingTexture.handle) residency.removeTransientAllocation(u.stagingTexture.handle);
      if (u.stagingBuffer.handle) residency.removeTransientAllocation(u.stagingBuffer.handle);
      if (u.destIsHeapBacked && u.destHeap.handle)
        residency.removeAllocation(u.destHeap.handle);
      else if (u.destTexture.handle)
        residency.removeAllocation(u.destTexture.handle);
    }
    releaseFlushSlot(compState);
    if (queryTrackingEnabled_) {
      queryUploads_.fail();
      queue_->requestSchedulingStopLocked();
    }
    result.value = lastSignaledValue_;
    return result;
  }
  if (queryTrackingEnabled_ && !queryUploads_.append(std::move(statusAtom), value))
    queue_->requestSchedulingStopLocked();
  lastSignaledValue_ = value;
  lastSignaledValueAtomic_.store(value, std::memory_order_release);
  result.value = value;
  result.didFlush = true;
  return result;
}

}  // namespace dxmt9::resources
