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
  WMTTextureInfo stagingInfo{};
  stagingInfo.type = WMTTextureType2D;
  stagingInfo.pixel_format = static_cast<WMTPixelFormat>([srcMtlTex pixelFormat]);
  stagingInfo.width = std::max(1u, desc.width);
  stagingInfo.height = std::max(1u, desc.height);
  stagingInfo.depth = 1; stagingInfo.mipmap_level_count = 1;
  stagingInfo.sample_count = 1; stagingInfo.array_length = 1;
  stagingInfo.options = WMTResourceStorageModeShared;
  stagingInfo.usage = WMTTextureUsageShaderRead;
  auto stagingTexture = metal_direct::newTextureDirect(device, stagingInfo);
  if (!stagingTexture) return;

  @autoreleasepool {
    id<MTLCommandQueue> mtlQ = metal_direct::mtlCommandQueue(queue.raw());
    id<MTLCommandBuffer> mtlCmd = [mtlQ commandBuffer];
    if (!mtlCmd) return;
    id<MTLBlitCommandEncoder> blit = [mtlCmd blitCommandEncoder];
    if (!blit) return;
    const MTLOrigin origin = MTLOriginMake(0, 0, 0);
    const MTLSize size = MTLSizeMake(std::max(1u, desc.width), std::max(1u, desc.height), 1);
    [blit copyFromTexture:srcMtlTex
              sourceSlice:0
              sourceLevel:0
             sourceOrigin:origin
               sourceSize:size
                toTexture:metal_direct::mtlTexture(WMT::Texture{stagingTexture.handle})
         destinationSlice:0
         destinationLevel:0
        destinationOrigin:origin];
    [blit endEncoding];
    queue.commitResidencySetIfDirty();
    [mtlCmd commit];
    const auto dumpCopyStarted = std::chrono::steady_clock::now();
    [mtlCmd waitUntilCompleted];
    const auto dumpCopyElapsed = std::chrono::steady_clock::now() - dumpCopyStarted;
    perf::countSyncWait(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(dumpCopyElapsed).count()));
    {
      std::lock_guard lock(queue.mutex_);
      CommandBufferDiagnostics diagnostics;
      diagnostics.hasBlit = true;
      queue.submissionDiagnostics_.inspect(
          static_cast<obj_handle_t>(reinterpret_cast<std::uintptr_t>((__bridge void*)mtlCmd)),
          diagnostics, "gpu-dump");
    }
  }

  const u32 pitch = std::max(1u, desc.width) * 4u;
  std::vector<u8> bytes(static_cast<std::size_t>(pitch) * std::max(1u, desc.height));
  void* readPtr = nullptr;
  auto readBuf = metal_direct::newBufferDirect(
      device, bytes.size(), MTLResourceStorageModeShared, &readPtr);
  if (readBuf) {
    perf::countMetalBuffer(bytes.size());
  }
  if (readBuf && readPtr) {
    @autoreleasepool {
      id<MTLCommandQueue> mtlQ = metal_direct::mtlCommandQueue(queue.raw());
      id<MTLCommandBuffer> cmdBuf2 = [mtlQ commandBuffer];
      if (cmdBuf2) {
        id<MTLBlitCommandEncoder> blit2 = [cmdBuf2 blitCommandEncoder];
        if (blit2) {
          const MTLOrigin origin2 = MTLOriginMake(0, 0, 0);
          const MTLSize size2 = MTLSizeMake(std::max(1u, desc.width), std::max(1u, desc.height), 1);
          [blit2 copyFromTexture:metal_direct::mtlTexture(WMT::Texture{stagingTexture.handle})
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:origin2
                      sourceSize:size2
                        toBuffer:metal_direct::mtlBuffer(WMT::Buffer{readBuf.handle})
               destinationOffset:0
          destinationBytesPerRow:pitch
        destinationBytesPerImage:0];
          [blit2 endEncoding];
        }
        queue.commitResidencySetIfDirty();
        [cmdBuf2 commit];
        const auto dumpReadStarted = std::chrono::steady_clock::now();
        [cmdBuf2 waitUntilCompleted];
        const auto dumpReadElapsed = std::chrono::steady_clock::now() - dumpReadStarted;
        perf::countSyncWait(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(dumpReadElapsed).count()));
      }
    }
    std::memcpy(bytes.data(), readPtr, bytes.size());
  }
  const bool wrote = writeTextureBmp(path, desc.format, std::max(1u, desc.width),
                                     std::max(1u, desc.height), pitch, bytes);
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
  const auto completed = queryUploads_.poll(signaled, [](auto& buffer) {
    const auto status = [metal_direct::mtlCommandBuffer(buffer) status];
    return status == MTLCommandBufferStatusError ? query::UploadStatus::Failed :
        status == MTLCommandBufferStatusCompleted ? query::UploadStatus::Complete :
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
  // Encode all queued staging→private blits into one command buffer,
  // signal the event, and commit WITHOUT waiting — the render chunk
  // will wait via encodeWaitForEvent on its own command buffer.
  auto commandBuffer = queue_->newCommandBuffer();
  if (!commandBuffer) {
    if (queryTrackingEnabled_) {
      queryUploads_.fail();
      queue_->requestSchedulingStopLocked();
    }
    pendingUploads_.clear();
    result.value = lastSignaledValue_;
    return result;
  }
  const std::uint64_t value = nextEventValue_++;
  bool ok = false;
  @autoreleasepool {
    WMT::CommandBuffer cmdView{commandBuffer.handle};
    queue_->encodeCrossCbWait(cmdView);
    id<MTLCommandBuffer> mtlCb =
        metal_direct::mtlCommandBuffer(cmdView);
    id<MTLBlitCommandEncoder> blit = [mtlCb blitCommandEncoder];
    if (blit) {
      if (!pool_ || !pool_->heapManager().usesResidencySet()) {
        constexpr std::size_t kMaxFlushHeaps = 8;
        std::array<obj_handle_t, kMaxFlushHeaps> usedHeaps{};
        std::size_t usedHeapCount = 0;
        auto pushHeap = [&](obj_handle_t h) {
          if (h == 0) return;
          for (std::size_t i = 0; i < usedHeapCount; ++i) {
            if (usedHeaps[i] == h) return;
          }
          if (usedHeapCount < usedHeaps.size()) {
            usedHeaps[usedHeapCount++] = h;
          }
        };
        for (const auto& u : pendingUploads_) {
          if (u.destIsHeapBacked) {
            pushHeap(u.destHeap.handle);
          }
        }
        for (std::size_t i = 0; i < usedHeapCount; ++i) {
          metal_direct::blitUseHeap(blit, metal_direct::mtlHeap(WMT::Heap{usedHeaps[i]}));
          perf::countUseHeap();
        }
      }
      const MTLOrigin origin = MTLOriginMake(0, 0, 0);
      for (const auto& u : pendingUploads_) {
        DXMT_ASSERT(lifetime::pendingInitializerReferenceSafe(
            true, u.destTexture.handle != 0));
        if (u.isGenerateMipmaps) {
          [blit generateMipmapsForTexture:metal_direct::mtlTexture(u.destTexture)];
        } else {
          const MTLSize size = MTLSizeMake(u.width, u.height, u.depth);
          [blit copyFromTexture:metal_direct::mtlTexture(WMT::Texture{u.stagingTexture.handle})
                    sourceSlice:0
                    sourceLevel:0
                   sourceOrigin:origin
                     sourceSize:size
                      toTexture:metal_direct::mtlTexture(u.destTexture)
               destinationSlice:u.slice
               destinationLevel:u.mipLevel
              destinationOrigin:origin];
        }
      }
      [blit endEncoding];
      if (event_) {
        [mtlCb encodeSignalEvent:metal_direct::mtlEvent(event_.handle) value:value];
      }
      if (queue_) {
        queue_->commitResidencySetIfDirty();
        queue_->commitCommandBufferWithCrossCbSignal(cmdView);
      } else {
        [mtlCb commit];
      }
      ok = true;
    }
  }
  if (!ok) {
    if (queryTrackingEnabled_) {
      queryUploads_.fail();
      queue_->requestSchedulingStopLocked();
    }
    pendingUploads_.clear();
    result.value = lastSignaledValue_;
    return result;
  }
  if (queryTrackingEnabled_ && !queryUploads_.append(commandBuffer, value))
    queue_->requestSchedulingStopLocked();
  lastSignaledValue_ = value;
  pendingUploads_.clear();
  result.value = value;
  result.didFlush = true;
  return result;
}

}  // namespace dxmt9::resources
