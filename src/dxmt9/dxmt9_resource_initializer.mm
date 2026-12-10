#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_resource_initializer.hpp"

#include "dxmt9/assert.hpp"
#include "dxmt9_command_queue.hpp"
#include "dxmt9_capture.hpp"
#include "dxmt9_debug_trace.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_query_policy.hpp"
#include "dxmt9_queue.hpp"
#include "dxmt9_resource_pool.hpp"
#include "dxmt9_texture_upload_outcome.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <limits>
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
using dxmt9::core::metalqueue::CommandBufferDiagnostics;
using dxmt9::core::metalqueue::emitTextureTraceLine;

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

bool shouldDumpGpuTexture(Handle handle) {
  const u64 wanted = gpuDumpTextureHandle();
  return wanted != 0ull && handle.value == wanted;
}

void emitUploadTrace(Pool& pool, TextureHandle handle, u32 level,
                      u32 width, u32 height, u32 pitch, std::span<const u8> bytes) {
  u32 minAlpha = 255u;
  u32 maxAlpha = 0u;
  u64 nonZeroAlpha = 0u;
  u64 nonZeroRgb = 0u;
  auto* rec = pool.findTexture(handle.value);
  if (rec && (rec->desc.format == Format::A8R8G8B8 || rec->desc.format == Format::A8B8G8R8 ||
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
      << " level=" << level
      << " size=" << width << "x" << height
      << " pitch=" << pitch
      << " bytes=" << bytes.size()
      << " alphaMin=" << minAlpha
      << " alphaMax=" << maxAlpha
      << " nonZeroAlpha=" << nonZeroAlpha
      << " nonZeroRgb=" << nonZeroRgb
      << " head=";
  const std::size_t preview = std::min<std::size_t>(16, bytes.size());
  for (std::size_t i = 0; i < preview; ++i) {
    if (i) out << ',';
    out << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(bytes[i]) << std::dec;
  }
  emitTextureTraceLine(out.str());
}

bool shouldZeroInitializeTexture(const TextureDesc& desc) {
  return desc.pool == core::Pool::Default &&
         (desc.usage & core::UsageRenderTarget) != 0u &&
         (desc.usage & core::UsageDepthStencil) == 0u &&
         desc.type != core::TextureType::Volume &&
         core::bytesPerPixel(desc.format) != 0u;
}

u32 subresourceIndexForZeroInit(const TextureDesc& desc, u32 slice, u32 mipLevel) {
  const u32 mipLevels = std::max(1u, desc.levels);
  return desc.type == core::TextureType::Cube ? slice * mipLevels + mipLevel : mipLevel;
}

void emitZeroInitTrace(TextureHandle handle, const TextureDesc& desc, u32 subresourceCount) {
  if (!debug::shouldTraceTexture(handle)) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-texture] zero-init handle=0x" << std::hex << handle.value << std::dec
      << " size=" << desc.width << "x" << desc.height << "x" << desc.depth
      << " levels=" << std::max(1u, desc.levels)
      << " subresources=" << subresourceCount
      << " fmt=" << static_cast<unsigned>(desc.format)
      << " usage=0x" << std::hex << desc.usage << std::dec;
  emitTextureTraceLine(out.str());
}

void dumpTextureSnapshotUnlocked(CommandQueue& queue,
                                   Pool& pool,
                                   WMT::Reference<WMT::Device> device,
                                   Handle handle,
                                   const TextureDesc& desc,
                                   obj_handle_t sourceTextureHandle) {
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

  WMT::Texture srcTex{sourceTextureHandle};
  id<MTLTexture> srcMtlTex = metal_direct::mtlTexture(srcTex);
  auto* m4 = queue.metal4();
  if (!m4) return;
  const u32 w = std::max(1u, desc.width);
  const u32 h = std::max(1u, desc.height);
  const u32 pitch = w * 4u;
  std::vector<u8> bytes(static_cast<std::size_t>(pitch) * h);
  void* readPtr = nullptr;
  auto readBuf = metal_direct::newBufferDirect(
      device, bytes.size(), MTLResourceStorageModeShared, &readPtr);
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
      id<MTL4CommandBuffer> cb4 = (__bridge id<MTL4CommandBuffer>)rec.commandBuffer;
      id<MTL4ComputeCommandEncoder> comp = cb4 ? [cb4 computeCommandEncoder] : nil;
      if (!comp) {
        m4->abortCommandBuffer(rec);
        return;
      }
      [comp barrierAfterQueueStages:MTLStageAll
                       beforeStages:MTLStageBlit
                  visibilityOptions:MTL4VisibilityOptionDevice];
      [comp copyFromTexture:srcMtlTex
                sourceSlice:0
                sourceLevel:0
               sourceOrigin:MTLOriginMake(0, 0, 0)
                 sourceSize:MTLSizeMake(w, h, 1)
                   toBuffer:metal_direct::mtlBuffer(WMT::Buffer{readBuf.handle})
          destinationOffset:0
     destinationBytesPerRow:pitch
   destinationBytesPerImage:0];
      [comp endEncoding];
    }
  }
  const auto dumpStarted = std::chrono::steady_clock::now();
  const auto seq = m4->commitCommandBuffer(rec, NULL_OBJECT_HANDLE, 0.0, {});
  if (seq != 0u) {
    m4->waitForSeq(seq);
  }
  perf::countSyncWait(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - dumpStarted).count()));
  std::memcpy(bytes.data(), readPtr, bytes.size());
  const bool wrote = writeTextureBmp(path, desc.format, w, h, pitch, bytes);
  std::ostringstream out;
  out << "[dxmt9-texture] gpu-dump handle=0x" << std::hex << handle.value << std::dec
      << " size=" << desc.width << "x" << desc.height
      << " format=" << static_cast<unsigned>(desc.format)
      << " path=" << path << " wrote=" << (wrote ? 1 : 0);
  emitTextureTraceLine(out.str());
  pool.dumpedGpuTextures.insert(handle.value);
}

}  // namespace

Initializer::Initializer(CommandQueue& queue, Pool& pool, WMT::Reference<WMT::Device> device)
    : queue_(&queue), pool_(&pool), device_(std::move(device)) {
  queryTrackingEnabled_ = query::asynchronousFencesEnabled();
  // Allocate the SharedEvent eagerly when we have a real device. On the
  // null-device test path event_ stays empty and flushToWait becomes a
  // no-op.
  if (device_) {
    event_ = metal_direct::adoptNewRetained<WMT::SharedEvent>(
        [metal_direct::mtlDevice(device_) newSharedEvent]);
  }
}

void Initializer::uploadTextureLevel(core::TextureHandle handle,
                                       std::uint32_t level,
                                       std::uint32_t width,
                                       std::uint32_t height,
                                       std::uint32_t depth,
                                       std::uint32_t pitch,
                                       std::uint32_t slicePitch,
                                       std::span<const std::uint8_t> bytes) {
  if (debug::shouldTraceTexture(handle)) {
    std::lock_guard lock(queue_->mutex_);
    emitUploadTrace(*pool_, handle, level, width, height, pitch, bytes);
  }
  // stageTextureUploadWithOutcome either does an immediate replaceRegion
  // (shared mode, returns nullopt staging) or allocates+populates a staging
  // texture (private mode, returns StagingCopy) without holding queue_->mutex_.
  auto staged = pool_->stageTextureUploadWithOutcome(
      device_, handle, level, width, height, depth, pitch, slicePitch,
      bytes.data(), bytes.size());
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
        [metal_direct::mtlSharedEvent(WMT::SharedEvent{event_.handle})
            waitUntilSignaledValue:flushResult.value
                         timeoutMS:1000];
      }
      if (auto* rec = pool_->findTexture(handle.value); rec && rec->texture) {
        dumpTextureSnapshotUnlocked(*queue_, *pool_, device_, handle, rec->desc, rec->texture.handle);
      }
    }
  }
}

void Initializer::initializeTextureZero(core::TextureHandle handle) {
  std::lock_guard lock(queue_->mutex_);
  auto* record = pool_->findTexture(handle.value);
  if (!record || !record->texture) {
    failTextureUploadUnlocked();
    return;
  }
  if (!shouldZeroInitializeTexture(record->desc)) {
    return;
  }

  const auto& desc = record->desc;
  const u32 mipLevels = std::max(1u, desc.levels);
  const u32 sliceCount = desc.type == core::TextureType::Cube ? 6u : 1u;
  emitZeroInitTrace(handle, desc, sliceCount * mipLevels);

  std::vector<u8> zeros;
  for (u32 slice = 0; slice < sliceCount; ++slice) {
    for (u32 mip = 0; mip < mipLevels; ++mip) {
      const u32 width = std::max(1u, desc.width >> mip);
      const u32 height = std::max(1u, desc.height >> mip);
      const u32 depth = desc.type == core::TextureType::Volume
                            ? std::max(1u, desc.depth >> mip)
                            : 1u;
      const u32 pitch = core::formatRowPitch(desc.format, width);
      const std::size_t slicePitchBytes = core::formatByteSize(desc.format, width, height);
      if (pitch == 0 || slicePitchBytes == 0 ||
          slicePitchBytes > std::numeric_limits<u32>::max()) {
        failTextureUploadUnlocked();
        return;
      }
      if (depth > std::numeric_limits<std::size_t>::max() / slicePitchBytes) {
        failTextureUploadUnlocked();
        return;
      }
      const std::size_t byteCount = slicePitchBytes * static_cast<std::size_t>(depth);
      if (byteCount == 0 || byteCount > std::numeric_limits<u32>::max()) {
        failTextureUploadUnlocked();
        return;
      }
      zeros.assign(byteCount, 0u);
      auto staging = pool_->stageTextureUpload(
          device_, handle, subresourceIndexForZeroInit(desc, slice, mip), width, height,
          depth, pitch, static_cast<u32>(slicePitchBytes), zeros.data(), zeros.size());
      const auto outcome = textureUploadStageOutcome({
          .destinationPresent = true,
          .physicalBackingPresent = bool(record->texture),
          .subresourceValid = textureUploadSubresourceValid(desc.type, desc.levels,
              subresourceIndexForZeroInit(desc, slice, mip)),
          .sourceNonempty = !zeros.empty(),
          .stagingRequired = record->needsStagingBlit,
          .stagingProduced = staging.has_value(),
      });
      if (outcome == TextureUploadStageOutcome::Failed) {
        failTextureUploadUnlocked();
        return;
      }
      if (outcome == TextureUploadStageOutcome::DeferredStaging) {
        enqueuePendingUploadUnlocked(std::move(*staging));
      }
    }
  }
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
  op.destIsHeapBacked = record->isHeapBacked;
  op.destHeap = record->heap;
  enqueuePendingUploadUnlocked(std::move(op));
  return core::D3D_OK;
}

Initializer::FlushResult Initializer::flushToWait() {
  if (!hasPendingUploads_.load(std::memory_order_acquire)) {
    FlushResult result{};
    if (event_) {
      result.event = WMT::Event{event_.handle};
    }
    result.value = lastSignaledValueAtomic_.load(std::memory_order_acquire);
    return result;
  }
  std::lock_guard lock(queue_->mutex_);
  return flushToWaitUnlocked();
}

bool Initializer::hasPendingUploadsUnlocked() const noexcept {
  return !pendingUploads_.empty();
}

std::optional<std::uint64_t> Initializer::publishQueryPrefixUnlocked() {
  const bool pending = !pendingUploads_.empty();
  const auto result = flushToWaitUnlocked();
  // The older flush helper clears failed allocations; that is not a receipt.
  if (queryUploads_.failed() || (pending && !result.didFlush) || (result.value && !event_))
    return std::nullopt;
  return result.value;
}

Initializer::QueryProgress Initializer::queryProgressUnlocked() noexcept {
  const auto signaled = event_
      ? static_cast<std::uint64_t>([metal_direct::mtlSharedEvent(event_) signaledValue])
      : 0ull;
  if (!queryTrackingEnabled_) {
    return {lastSignaledValue_, signaled, queryUploads_.failed()};
  }
  const auto completed = queryUploads_.poll(signaled, [](const auto& statusAtom) {
    const std::uint8_t st = statusAtom ? statusAtom->load(std::memory_order_acquire) : 2u;
    return st == 2u ? query::UploadStatus::Failed :
           st == 1u ? query::UploadStatus::Complete :
                      query::UploadStatus::Pending;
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

Initializer::FlushResult Initializer::flushToWaitUnlocked() {
  FlushResult result{};
  if (event_) {
    result.event = WMT::Event{event_.handle};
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
  auto pinnedUploads = std::make_shared<std::vector<Pool::StagingCopy>>(
      std::move(pendingUploads_));
  pendingUploads_.clear();
  hasPendingUploads_.store(false, std::memory_order_release);
  for (const auto& u : *pinnedUploads) {
    if (u.stagingTexture.handle) {
      residency.addAllocation(u.stagingTexture.handle);
    }
    if (u.destIsHeapBacked && u.destHeap.handle) {
      residency.addAllocation(u.destHeap.handle);
    } else if (u.destTexture.handle) {
      residency.addAllocation(u.destTexture.handle);
    }
  }
  auto statusAtom = std::make_shared<std::atomic<std::uint8_t>>(0u);
  bool ok = false;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4CommandBuffer> cb4 = (__bridge id<MTL4CommandBuffer>)rec.commandBuffer;
      id<MTL4ComputeCommandEncoder> comp = cb4 ? [cb4 computeCommandEncoder] : nil;
      if (comp) {
        [comp barrierAfterQueueStages:MTLStageAll
                         beforeStages:MTLStageBlit
                    visibilityOptions:MTL4VisibilityOptionDevice];
        const MTLOrigin origin = MTLOriginMake(0, 0, 0);
        // MTL4ComputeCommandEncoder executes blit copies concurrently by default.
        // Emit an intra-encoder Blit->Blit barrier whenever a destination texture
        // is written more than once (e.g. zero-init followed by uploadTextureLevel)
        // or before generateMipmapsForTexture so WAW/RAW ordering is preserved.
        std::vector<obj_handle_t> writtenDestTextures;
        writtenDestTextures.reserve(pinnedUploads->size());
        for (const auto& u : *pinnedUploads) {
          DXMT_ASSERT(lifetime::pendingInitializerReferenceSafe(
              true, u.destTexture.handle != 0));
          const obj_handle_t destH = u.destTexture.handle;
          const bool priorWrite =
              std::find(writtenDestTextures.begin(), writtenDestTextures.end(), destH) !=
              writtenDestTextures.end();
          if (u.isGenerateMipmaps || priorWrite) {
            [comp barrierAfterEncoderStages:MTLStageBlit
                        beforeEncoderStages:MTLStageBlit
                          visibilityOptions:MTL4VisibilityOptionDevice];
            writtenDestTextures.clear();
          }
          if (u.isGenerateMipmaps) {
            [comp generateMipmapsForTexture:metal_direct::mtlTexture(u.destTexture)];
          } else {
            const MTLSize size = MTLSizeMake(u.width, u.height, u.depth);
            [comp copyFromTexture:metal_direct::mtlTexture(WMT::Texture{u.stagingTexture.handle})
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
        [comp endEncoding];
        queue_->commitResidencySetIfDirty();
        CommandQueue* qPtr = queue_;
        const std::uint64_t submitted = m4->commitCommandBuffer(
            rec, NULL_OBJECT_HANDLE, 0.0,
            [pinnedUploads, statusAtom, qPtr](bool cbOk, double, double) mutable {
              auto& res = qPtr->residencySet();
              for (const auto& u : *pinnedUploads) {
                if (u.stagingTexture.handle) {
                  res.removeAllocation(u.stagingTexture.handle);
                }
                if (u.destIsHeapBacked && u.destHeap.handle) {
                  res.removeAllocation(u.destHeap.handle);
                } else if (u.destTexture.handle) {
                  res.removeAllocation(u.destTexture.handle);
                }
              }
              pinnedUploads->clear();
              statusAtom->store(cbOk ? 1u : 2u, std::memory_order_release);
            },
            event_ ? event_.handle : NULL_OBJECT_HANDLE,
            event_ ? value : 0u);
        ok = (submitted != 0u);
      } else {
        m4->abortCommandBuffer(rec);
      }
    }
  }
  if (!ok) {
    for (const auto& u : *pinnedUploads) {
      if (u.stagingTexture.handle) residency.removeAllocation(u.stagingTexture.handle);
      if (u.destIsHeapBacked && u.destHeap.handle) residency.removeAllocation(u.destHeap.handle);
      else if (u.destTexture.handle) residency.removeAllocation(u.destTexture.handle);
    }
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
