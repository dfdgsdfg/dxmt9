#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "metal/hal/dxmt9_blit_encoders.hpp"

#include "dxmt9/assert.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "metal_base/generated/dxmt9_state_tables.generated.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "perf/dxmt9_perf_counters.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>

namespace dxmt9::encoders {

namespace {

bool submitMetal4AndWait(CommandQueue& queue, metal4::Metal4ActiveRecording& rec) noexcept {
  auto* m4 = queue.metal4();
  if (!m4 || !rec.valid()) return false;
  queue.commitResidencySetIfDirty();
  std::atomic<bool> okFlag{false};
  const auto onDone = [](void* ud, bool ok, double, double) noexcept {
    static_cast<std::atomic<bool>*>(ud)->store(ok, std::memory_order_release);
  };
  const auto started = std::chrono::steady_clock::now();
  const std::uint64_t seq = m4->commitCommandBuffer(
      rec, kNullObjHandle, 0.0, metal4::Metal4Context::CommitCompletionCallback{onDone, &okFlag});
  if (seq == 0u) return false;
  m4->waitForSeq(seq);
  perf::countSyncWait(
      static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - started)
                                     .count()));
  return okFlag.load(std::memory_order_acquire);
}

}  // namespace

std::optional<metal_base::ScissorRect> clipClearRect(const core::Rect& rect, u32 width,
                                                     u32 height) noexcept {
  const auto clipped = convert::generated::computeClearClipRect(
      0, 0, static_cast<std::int64_t>(width), static_cast<std::int64_t>(height),
      /*hasClearRect=*/true, rect.left, rect.top, rect.right, rect.bottom,
      /*scissorEnabled=*/false, 0, 0, 0, 0, width, height);
  if (!clipped) {
    return std::nullopt;
  }
  return metal_base::ScissorRect{clipped->x, clipped->y, clipped->width, clipped->height};
}

bool readbackSurface(CommandQueue& queue, resources::Pool& pool, metal_base::MtlDeviceHandle device,
                     const core::BackendLimits& limits, const core::ReadbackDesc& desc,
                     core::ReadbackPixels& pixels) {
  using i32 = std::int32_t;
  auto* m4 = queue.metal4();
  if (!m4) return false;

  metal_base::MtlTextureHandle sourceTexture;
  core::Format format = core::Format::Unknown;
  core::Rect sourceRect{};
  u32 sourceLevel = desc.sourceLevel;
  u32 sourceSlice = 0u;
  {
    auto* surface = pool.findSurface(desc.source.value);
    if (!surface || !surface->texture) {
      return false;
    }
    if (surface->isMemoryless && !surface->resolveTexture) {
      if (!pool.promoteMemorylessSurfaceToPrivate(
              device, limits, desc.source,
              std::max<std::uint64_t>(1u, queue.completedSeqIdAcquire()))) {
        return false;
      }
      surface = pool.findSurface(desc.source.value);
      if (!surface || !surface->texture || (surface->isMemoryless && !surface->resolveTexture)) {
        return false;
      }
    }
    sourceTexture = surface->resolveTexture ? surface->resolveTexture : surface->texture;
    format = surface->desc.format;
    sourceSlice = surface->slice;
    sourceRect = desc.sourceRect;
    if (sourceRect.right <= sourceRect.left || sourceRect.bottom <= sourceRect.top) {
      sourceRect.right = static_cast<i32>(surface->desc.width);
      sourceRect.bottom = static_cast<i32>(surface->desc.height);
    }
  }

  if (sourceRect.left < 0 || sourceRect.top < 0 || sourceRect.right <= sourceRect.left ||
      sourceRect.bottom <= sourceRect.top) {
    return false;
  }
  const u32 width = static_cast<u32>(sourceRect.right - sourceRect.left);
  const u32 height = static_cast<u32>(sourceRect.bottom - sourceRect.top);
  const u32 bw = core::formatBlockWidth(format);
  const u32 bh = core::formatBlockHeight(format);
  const u32 blockBytes = core::formatBlockBytes(format);
  if (!sourceTexture || blockBytes == 0u) {
    return false;
  }
  if ((bw > 1u || bh > 1u) && ((static_cast<u32>(sourceRect.left) % bw) != 0u ||
                               (static_cast<u32>(sourceRect.top) % bh) != 0u)) {
    return false;
  }
  const u32 pitch = core::formatRowPitch(format, width);
  const u32 rows = core::formatRowCount(format, height);
  if (pitch == 0u || rows == 0u || rows > std::numeric_limits<std::uint64_t>::max() / pitch) {
    return false;
  }
  const std::uint64_t byteCount = static_cast<std::uint64_t>(pitch) * rows;
  if (byteCount == 0u || byteCount > std::numeric_limits<std::size_t>::max()) {
    return false;
  }

  void* readbackPtr = nullptr;
  auto readbackBuf = metal_direct::newBufferDirect(
      device, static_cast<std::size_t>(byteCount),
      MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked, &readbackPtr);
  if (!readbackBuf || !readbackPtr) {
    return false;
  }
  perf::countMetalBuffer(static_cast<std::size_t>(byteCount));

  (void)queue.flushInitializerUploads();

  ScopedResidencyPin pin(&queue.residencySet());
  pin.pin(sourceTexture.handle);
  pin.pin(readbackBuf.handle);

  auto rec = m4->beginCommandBuffer();
  if (!rec.valid()) return false;
  bool encoded = false;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4CommandBuffer> cb4 = metal_direct::objcCast<id<MTL4CommandBuffer>>(rec.commandBuffer);
      id<MTL4ComputeCommandEncoder> comp = cb4 ? [cb4 computeCommandEncoder] : nil;
      if (comp) {
        [comp barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                         beforeStages:MTLStageBlit
                    visibilityOptions:MTL4VisibilityOptionDevice];
        [comp copyFromTexture:metal_direct::mtlTexture(sourceTexture)
                         sourceSlice:sourceSlice
                         sourceLevel:sourceLevel
                        sourceOrigin:MTLOriginMake(static_cast<NSUInteger>(sourceRect.left),
                                                   static_cast<NSUInteger>(sourceRect.top), 0u)
                          sourceSize:MTLSizeMake(width, height, 1u)
                            toBuffer:metal_direct::mtlBuffer(readbackBuf)
                   destinationOffset:0u
              destinationBytesPerRow:pitch
            destinationBytesPerImage:byteCount];
        [comp endEncoding];
        encoded = true;
      }
    }
  }
  if (!encoded) {
    m4->abortCommandBuffer(rec);
    return false;
  }
  if (!submitMetal4AndWait(queue, rec)) {
    return false;
  }
  pixels.pitch = pitch;
  pixels.bytes.resize(static_cast<std::size_t>(byteCount));
  std::memcpy(pixels.bytes.data(), readbackPtr, pixels.bytes.size());
  return true;
}

bool uploadDepthSurface(CommandQueue& queue, resources::Pool& pool,
                        metal_base::MtlDeviceHandle device, core::SurfaceHandle handle,
                        std::uint32_t rowPitch, std::span<const std::uint8_t> bytes) {
  auto* m4 = queue.metal4();
  if (!m4 || !handle || bytes.empty()) return false;
  auto* surface = pool.findSurface(handle.value);
  if (!surface || !surface->texture) return false;
  const auto fmt = surface->desc.format;
  if (fmt != core::Format::D16_LOCKABLE && fmt != core::Format::D32F_LOCKABLE) {
    return false;
  }
  const u32 width = surface->desc.width;
  const u32 height = surface->desc.height;
  const u32 bpp = core::bytesPerPixel(fmt);
  const u32 dstPitch = width * bpp;
  if (width == 0u || height == 0u || bpp == 0u || rowPitch < dstPitch ||
      bytes.size() < static_cast<std::size_t>(rowPitch) * height) {
    return false;
  }
  const std::uint64_t byteCount = static_cast<std::uint64_t>(dstPitch) * height;
  void* uploadPtr = nullptr;
  auto uploadBuf = metal_direct::newBufferDirect(
      device, static_cast<std::size_t>(byteCount),
      MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked, &uploadPtr);
  if (!uploadBuf || !uploadPtr) return false;
  perf::countMetalBuffer(static_cast<std::size_t>(byteCount));
  for (u32 y = 0u; y < height; ++y) {
    std::memcpy(static_cast<std::uint8_t*>(uploadPtr) + static_cast<std::size_t>(y) * dstPitch,
                bytes.data() + static_cast<std::size_t>(y) * rowPitch, dstPitch);
  }

  ScopedResidencyPin pin(&queue.residencySet());
  pin.pin(surface->texture.handle);
  pin.pin(uploadBuf.handle);

  auto rec = m4->beginCommandBuffer();
  if (!rec.valid()) return false;
  bool encoded = false;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4CommandBuffer> cb4 = metal_direct::objcCast<id<MTL4CommandBuffer>>(rec.commandBuffer);
      id<MTL4ComputeCommandEncoder> comp = cb4 ? [cb4 computeCommandEncoder] : nil;
      if (comp) {
        [comp barrierAfterQueueStages:(MTLStageFragment | MTLStageBlit)
                         beforeStages:MTLStageBlit
                    visibilityOptions:MTL4VisibilityOptionDevice];
        [comp copyFromBuffer:metal_direct::mtlBuffer(uploadBuf)
                   sourceOffset:0u
              sourceBytesPerRow:dstPitch
            sourceBytesPerImage:byteCount
                     sourceSize:MTLSizeMake(width, height, 1u)
                      toTexture:metal_direct::mtlTexture(surface->texture)
               destinationSlice:surface->slice
               destinationLevel:0u
              destinationOrigin:MTLOriginMake(0u, 0u, 0u)];
        [comp endEncoding];
        encoded = true;
      }
    }
  }
  if (!encoded) {
    m4->abortCommandBuffer(rec);
    return false;
  }
  if (!submitMetal4AndWait(queue, rec)) return false;
  pool.updateSurfaceUndefinedAspectMask(handle, 1u, 0u);
  return true;
}

}  // namespace dxmt9::encoders
