#include "device_c_provider.hpp"
#include "device_c_direct_queue.hpp"
#include "device_c_direct_wire_ingress.hpp"
#include "dxmt9/core_low4gb_backing.hpp"
#include "resources/dxmt9_buffer_rename_ring.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "metal/dxmt9_device.hpp"
#include "config/config.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <span>
#include <unordered_map>

using namespace dxmt9::d3d9::devicec;

namespace {

struct LockFootprint {
  uint32_t rowBytes = 0;
  uint32_t rows = 0;
};

constexpr uint32_t kD3DLockDiscard = 0x00002000u;
constexpr uint32_t kD3DLockNoOverwrite = 0x00001000u;
constexpr uint32_t kD3DLockReadOnly = 0x00000010u;

// The wow64 shadow-lock bookkeeping reset shared by the synchronous and the
// deferred (R-BACK-44.2) unlock tails. Deliberately does NOT release the
// low-4GB allocation itself: `releaseShadowLock` does that, and the next lock
// on this buffer reuses the block when it is large enough.
void clearShadowLockState(ShadowLock& lock) noexcept {
  lock.nativePtr = nullptr;
  lock.nativePitch = 0;
  lock.nativeSlicePitch = 0;
  lock.shadowSlicePitch = 0;
  lock.rowBytes = 0;
  lock.rows = 0;
  lock.slices = 0;
  lock.active = false;
  lock.readOnly = false;
  lock.deferredNativeBacking = false;
}
constexpr uint32_t kD3DUsageAutoGenMipmap = 0x00000400u;
constexpr uint32_t kD3DFmtA8R8G8B8 = 21u;
constexpr uint32_t kD3DFmtA8P8 = 40u;
constexpr uint32_t kD3DFmtP8 = 41u;

// D3D9Ex shared handles are public Win32 HANDLE values. Until the unix bridge
// grows an IOSurface / MTLSharedTextureHandle transport, keep a process-wide
// registry whose entries retain the source core resource and whose imports
// clone the same Metal backing into the destination device's resource pool.
// Values stay within 32 bits so WoW64 and x64 observe the same token.
constexpr uint64_t kDxmtSharedHandlePrefix = 0xd9000000ull;
constexpr uint64_t kDxmtSharedHandleMask = 0xff000000ull;
std::atomic<uint32_t> nextSharedHandle{1u};
std::mutex sharedResourceMutex;

struct SharedTextureSignature {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t depth = 0;
  uint32_t levels = 0;
  uint32_t usage = 0;
  uint32_t format = 0;
  uint32_t pool = 0;
  uint32_t type = 0;
  bool operator==(const SharedTextureSignature&) const = default;
};

struct SharedBufferSignature {
  uint32_t length = 0;
  uint32_t usage = 0;
  uint32_t formatOrFvf = 0;
  uint32_t pool = 0;
  uint32_t type = 0;
  bool operator==(const SharedBufferSignature&) const = default;
};

struct SharedSurfaceSignature {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t format = 0;
  uint32_t multiSampleType = 0;
  uint32_t multiSampleQuality = 0;
  uint32_t flags = 0;
  uint32_t pool = 0;
  uint32_t type = 0;
  bool operator==(const SharedSurfaceSignature&) const = default;
};

struct SharedTextureEntry {
  SharedTextureSignature signature;
  std::shared_ptr<dxmt9::core::Texture> resource;
};

struct SharedBufferEntry {
  SharedBufferSignature signature;
  std::shared_ptr<dxmt9::core::Buffer> resource;
};

struct SharedSurfaceEntry {
  SharedSurfaceSignature signature;
  std::shared_ptr<dxmt9::core::Surface> resource;
};

std::unordered_map<uint64_t, SharedTextureEntry> sharedTextures;
std::unordered_map<uint64_t, SharedBufferEntry> sharedBuffers;
std::unordered_map<uint64_t, SharedSurfaceEntry> sharedSurfaces;

bool isDxmtSharedHandle(uint64_t handle) {
  return handle <= 0xffffffffull && (handle & kDxmtSharedHandleMask) == kDxmtSharedHandlePrefix;
}

uint64_t allocateSharedHandleLocked() {
  for (;;) {
    const uint64_t sequence =
        nextSharedHandle.fetch_add(1u, std::memory_order_relaxed) & 0x00ffffffu;
    const uint64_t handle = kDxmtSharedHandlePrefix | (sequence == 0u ? 1u : sequence);
    if (!sharedTextures.contains(handle) && !sharedBuffers.contains(handle) &&
        !sharedSurfaces.contains(handle)) {
      return handle;
    }
  }
}

uint64_t traceBufferHandleFilter() {
  static const uint64_t filter = [] {
    const char* env = std::getenv("DXMT9_TRACE_BUFFER_HANDLE");
    if (!env || env[0] == '\0') {
      return 0ull;
    }
    return std::strtoull(env, nullptr, 0);
  }();
  return filter;
}

uint64_t bufferHandleValue(const D9CBuffer* buffer) {
  return buffer && buffer->obj ? buffer->obj->handle().value : 0ull;
}

bool shouldTraceBufferHandle(const D9CBuffer* buffer) {
  const uint64_t filter = traceBufferHandleFilter();
  return filter != 0ull && bufferHandleValue(buffer) == filter;
}

void bufferTraceLog(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Warn, "dxmt9-buffer-trace", fmt, args);
  va_end(args);
}

uint32_t lockFlagsToCore(uint32_t flags) {
  uint32_t out = 0;
  if ((flags & kD3DLockDiscard) != 0) {
    out |= dxmt9::core::UsageDiscard;
  }
  if ((flags & kD3DLockNoOverwrite) != 0) {
    out |= dxmt9::core::UsageNoOverwrite;
  }
  if ((flags & kD3DLockReadOnly) != 0) {
    out |= dxmt9::core::UsageReadOnly;
  }
  return out;
}

LockFootprint lockFootprint(dxmt9::core::Format format, uint32_t width, uint32_t height,
                            const D9CRect* rect) {
  const uint32_t blockWidth = dxmt9::core::formatBlockWidth(format);
  const uint32_t blockHeight = dxmt9::core::formatBlockHeight(format);
  const uint32_t blockBytes = dxmt9::core::formatBlockBytes(format);
  if (width == 0 || height == 0 || blockBytes == 0) {
    return {};
  }

  const int32_t left = rect ? std::clamp(rect->left, 0, static_cast<int32_t>(width)) : 0;
  const int32_t top = rect ? std::clamp(rect->top, 0, static_cast<int32_t>(height)) : 0;
  const int32_t right = rect ? std::clamp(rect->right, left, static_cast<int32_t>(width))
                             : static_cast<int32_t>(width);
  const int32_t bottom = rect ? std::clamp(rect->bottom, top, static_cast<int32_t>(height))
                              : static_cast<int32_t>(height);
  if (right == left || bottom == top) {
    return {};
  }

  const uint32_t blockLeft = static_cast<uint32_t>(left) / blockWidth;
  const uint32_t blockTop = static_cast<uint32_t>(top) / blockHeight;
  const uint32_t blockRight = (static_cast<uint32_t>(right) + blockWidth - 1u) / blockWidth;
  const uint32_t blockBottom = (static_cast<uint32_t>(bottom) + blockHeight - 1u) / blockHeight;
  return {(blockRight - blockLeft) * blockBytes, blockBottom - blockTop};
}

bool invalidCompressedTextureDimensions(dxmt9::core::Format format, uint32_t width,
                                        uint32_t height) {
  if (!dxmt9::core::isCompressedFormat(format)) {
    return false;
  }
  return width == 0 || height == 0 || (width % dxmt9::core::formatBlockWidth(format)) != 0 ||
         (height % dxmt9::core::formatBlockHeight(format)) != 0;
}

uint32_t fullMipLevelCount(uint32_t width, uint32_t height, uint32_t depth) {
  uint32_t dimension = std::max({width, height, depth});
  uint32_t levels = 1;
  while (dimension > 1u) {
    dimension >>= 1u;
    ++levels;
  }
  return levels;
}

uint32_t resolveMipLevelCount(uint32_t levels, uint32_t usage, uint32_t width, uint32_t height,
                              uint32_t depth) {
  if (levels != 0u) {
    return levels;
  }
  if ((usage & kD3DUsageAutoGenMipmap) != 0u) {
    return 1u;
  }
  return fullMipLevelCount(width, height, depth);
}

uint32_t mipDimension(uint32_t base, uint32_t level) {
  return std::max(1u, base >> std::min(level, 31u));
}

void tryPromoteTextureLevelLow4GBIfEligible(dxmt9::core::Texture& tex, uint32_t level,
                                            uint32_t flags) noexcept {
  if (!dxmt9::core::low4GBTextureBackingEnabled() || tex.isLevelLow4GBPromoted(level)) {
    return;
  }
  const auto& desc = tex.desc();
  if ((desc.usage & dxmt9::core::UsageDynamic) == 0u && tex.levelLockCount(level) == 0u) {
    return;
  }
  const uint32_t mipLevel = tex.mipLevelForSubresource(level);
  const bool volume = desc.type == dxmt9::core::TextureType::Volume;
  const uint32_t levelWidth = mipDimension(desc.width, mipLevel);
  const uint32_t levelHeight = mipDimension(desc.height, mipLevel);
  const uint32_t levelDepth = volume ? mipDimension(desc.depth, mipLevel) : 1u;
  if (textureLockRequiresPointerShadow(true, true, volume,
                                       dxmt9::core::isCompressedFormat(desc.format), levelDepth,
                                       levelHeight)) {
    return;
  }
  const uint32_t rowPitch = dxmt9::core::formatRowPitch(desc.format, levelWidth);
  const uint32_t blockHeight = dxmt9::core::formatBlockHeight(desc.format);
  const size_t perSliceMinCap = computeShadowBytesUpperBound(rowPitch, levelHeight, blockHeight);
  const size_t shadowSlicePitch = static_cast<size_t>(rowPitch) * static_cast<size_t>(levelHeight);
  const size_t minCap =
      computeShadowVolumeBytesUpperBound(perSliceMinCap, shadowSlicePitch, levelDepth);
  (void)tex.tryPromoteLevelToLow4GB(level, minCap, (flags & kD3DLockDiscard) == 0u);
}

void tryPromoteStandaloneSurfaceLow4GBIfEligible(dxmt9::core::Surface& surf,
                                                 uint32_t flags) noexcept {
  if (!dxmt9::core::low4GBTextureBackingEnabled() || surf.isStandaloneLow4GBPromoted()) {
    return;
  }
  const auto& desc = surf.desc();
  if ((desc.usage & dxmt9::core::UsageDynamic) == 0u && surf.standaloneLockCount() == 0u) {
    return;
  }
  const uint32_t rowPitch = dxmt9::core::formatRowPitch(desc.format, desc.width);
  const uint32_t blockHeight = dxmt9::core::formatBlockHeight(desc.format);
  const size_t minCap = computeShadowBytesUpperBound(rowPitch, desc.height, blockHeight);
  (void)surf.tryPromoteStandaloneToLow4GB(minCap, (flags & kD3DLockDiscard) == 0u);
}

bool isPalettizedD3DFormat(uint32_t format) {
  return format == kD3DFmtP8 || format == kD3DFmtA8P8;
}

uint32_t palettizedTexelBytes(uint32_t format) {
  return format == kD3DFmtA8P8 ? 2u : 1u;
}

size_t palettizedSubresourceBytes(const dxmt9::core::TextureDesc& desc, uint32_t subresource,
                                  uint32_t texelBytes) {
  const uint32_t mipLevels = std::max(1u, desc.levels);
  const uint32_t level =
      desc.type == dxmt9::core::TextureType::Cube ? subresource % mipLevels : subresource;
  return static_cast<size_t>(mipDimension(desc.width, level)) *
         static_cast<size_t>(mipDimension(desc.height, level)) *
         static_cast<size_t>(
             desc.type == dxmt9::core::TextureType::Volume ? mipDimension(desc.depth, level) : 1u) *
         texelBytes;
}

void initPalettizedTexture(D9CTexture* texture, uint32_t d3dFormat) {
  if (!texture || !isPalettizedD3DFormat(d3dFormat)) {
    return;
  }
  texture->d3dFormat = d3dFormat;
  texture->palettized = true;
  for (uint32_t i = 0; i < texture->p8Palette.size(); ++i) {
    texture->p8Palette[i] = 0xff000000u | (i << 16) | (i << 8) | i;
  }
  const auto& desc = texture->obj->desc();
  texture->p8Levels.resize(texture->obj->subresourceCount());
  const uint32_t texelBytes = palettizedTexelBytes(d3dFormat);
  for (uint32_t subresource = 0; subresource < texture->p8Levels.size(); ++subresource) {
    texture->p8Levels[subresource].assign(palettizedSubresourceBytes(desc, subresource, texelBytes),
                                          0);
  }
}

void expandP8SubresourceToBackend(D9CTexture* texture, uint32_t subresource) {
  if (!texture || !texture->palettized || subresource >= texture->p8Levels.size()) {
    return;
  }
  const auto& desc = texture->obj->desc();
  const uint32_t mipLevels = std::max(1u, desc.levels);
  const uint32_t level =
      desc.type == dxmt9::core::TextureType::Cube ? subresource % mipLevels : subresource;
  const uint32_t width = mipDimension(desc.width, level);
  const uint32_t height = mipDimension(desc.height, level);
  const uint32_t depth =
      desc.type == dxmt9::core::TextureType::Volume ? mipDimension(desc.depth, level) : 1u;
  const uint32_t texelBytes = palettizedTexelBytes(texture->d3dFormat);
  const auto& indices = texture->p8Levels[subresource];
  if (indices.size() < static_cast<size_t>(width) * height * depth * texelBytes) {
    return;
  }

  auto lock = texture->obj->lockRect(subresource, nullptr, 0);
  if (!lock.data || lock.pitch == 0) {
    return;
  }
  auto* dst = static_cast<uint8_t*>(lock.data);
  const size_t sourceSlicePitch = static_cast<size_t>(width) * height * texelBytes;
  const size_t destSlicePitch = static_cast<size_t>(lock.pitch) * height;
  for (uint32_t z = 0; z < depth; ++z) {
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const size_t sourceOffset = static_cast<size_t>(z) * sourceSlicePitch +
                                    (static_cast<size_t>(y) * width + x) * texelBytes;
        const uint8_t index = indices[sourceOffset];
        const uint32_t color = texture->p8Palette[index];
        auto* pixel = dst + static_cast<size_t>(z) * destSlicePitch +
                      static_cast<size_t>(y) * lock.pitch + static_cast<size_t>(x) * 4u;
        pixel[0] = static_cast<uint8_t>(color & 0xffu);
        pixel[1] = static_cast<uint8_t>((color >> 8) & 0xffu);
        pixel[2] = static_cast<uint8_t>((color >> 16) & 0xffu);
        pixel[3] = texture->d3dFormat == kD3DFmtA8P8 ? indices[sourceOffset + 1u]
                                                     : static_cast<uint8_t>((color >> 24) & 0xffu);
      }
    }
  }
  texture->obj->unlockRect(subresource);
}

void copyNativeToShadow(ShadowLock& shadow) {
  auto* dst = static_cast<uint8_t*>(shadow.shadow.ptr);
  auto* src = static_cast<const uint8_t*>(shadow.nativePtr);
  const uint32_t slices = std::max(1u, shadow.slices);
  const size_t nativeSlicePitch = shadow.nativeSlicePitch
                                      ? shadow.nativeSlicePitch
                                      : static_cast<size_t>(shadow.nativePitch) * shadow.rows;
  const size_t shadowSlicePitch = shadow.shadowSlicePitch
                                      ? shadow.shadowSlicePitch
                                      : static_cast<size_t>(shadow.nativePitch) * shadow.rows;
  if (shadow.rowBytes == shadow.nativePitch) {
    const size_t sliceBytes = static_cast<size_t>(shadow.nativePitch) * shadow.rows;
    if (slices == 1u || (nativeSlicePitch == sliceBytes && shadowSlicePitch == sliceBytes)) {
      if (sliceBytes != 0u) {
        std::memcpy(dst, src, sliceBytes * slices);
      }
      return;
    }
    for (uint32_t slice = 0; slice < slices; ++slice) {
      std::memcpy(dst + static_cast<size_t>(slice) * shadowSlicePitch,
                  src + static_cast<size_t>(slice) * nativeSlicePitch, sliceBytes);
    }
    return;
  }
  for (uint32_t slice = 0; slice < slices; ++slice) {
    for (uint32_t row = 0; row < shadow.rows; ++row) {
      std::memcpy(dst + static_cast<size_t>(slice) * shadowSlicePitch +
                      static_cast<size_t>(row) * shadow.nativePitch,
                  src + static_cast<size_t>(slice) * nativeSlicePitch +
                      static_cast<size_t>(row) * shadow.nativePitch,
                  shadow.rowBytes);
    }
  }
}

void copyShadowToNative(const ShadowLock& shadow) {
  auto* dst = static_cast<uint8_t*>(shadow.nativePtr);
  auto* src = static_cast<const uint8_t*>(shadow.shadow.ptr);
  const uint32_t slices = std::max(1u, shadow.slices);
  const size_t nativeSlicePitch = shadow.nativeSlicePitch
                                      ? shadow.nativeSlicePitch
                                      : static_cast<size_t>(shadow.nativePitch) * shadow.rows;
  const size_t shadowSlicePitch = shadow.shadowSlicePitch
                                      ? shadow.shadowSlicePitch
                                      : static_cast<size_t>(shadow.nativePitch) * shadow.rows;
  if (shadow.rowBytes == shadow.nativePitch) {
    const size_t sliceBytes = static_cast<size_t>(shadow.nativePitch) * shadow.rows;
    if (slices == 1u || (nativeSlicePitch == sliceBytes && shadowSlicePitch == sliceBytes)) {
      if (sliceBytes != 0u) {
        std::memcpy(dst, src, sliceBytes * slices);
      }
      return;
    }
    for (uint32_t slice = 0; slice < slices; ++slice) {
      std::memcpy(dst + static_cast<size_t>(slice) * nativeSlicePitch,
                  src + static_cast<size_t>(slice) * shadowSlicePitch, sliceBytes);
    }
    return;
  }
  for (uint32_t slice = 0; slice < slices; ++slice) {
    for (uint32_t row = 0; row < shadow.rows; ++row) {
      std::memcpy(dst + static_cast<size_t>(slice) * nativeSlicePitch +
                      static_cast<size_t>(row) * shadow.nativePitch,
                  src + static_cast<size_t>(slice) * shadowSlicePitch +
                      static_cast<size_t>(row) * shadow.nativePitch,
                  shadow.rowBytes);
    }
  }
}

}  // namespace

void dxmt9c_expand_palettized_subresource(D9CTexture* texture, uint32_t subresource) {
  expandP8SubresourceToBackend(texture, subresource);
}

bool dxmt9c_copy_palettized_subresource(D9CTexture* srcTexture, uint32_t srcSubresource,
                                        D9CTexture* dstTexture, uint32_t dstSubresource,
                                        const D9CRect* srcRect, const D9CRect* dstPoint) {
  if (!srcTexture || !dstTexture || !srcTexture->palettized || !dstTexture->palettized ||
      srcTexture->d3dFormat != dstTexture->d3dFormat ||
      srcSubresource >= srcTexture->p8Levels.size() ||
      dstSubresource >= dstTexture->p8Levels.size()) {
    return false;
  }
  // Match the validity checks dxmt9c_device_update_texture's palettized path
  // performs. Without them an invalidated texture still writes its shadow and
  // reports success, because expandP8SubresourceToBackend fails silently.
  if (!srcTexture->obj || !dstTexture->obj || !srcTexture->obj->valid() ||
      !dstTexture->obj->valid()) {
    return false;
  }
  const auto& srcDesc = srcTexture->obj->desc();
  const auto& dstDesc = dstTexture->obj->desc();
  const uint32_t texelBytes = palettizedTexelBytes(dstTexture->d3dFormat);
  const uint32_t srcMipLevels = std::max(1u, srcDesc.levels);
  const uint32_t dstMipLevels = std::max(1u, dstDesc.levels);
  const uint32_t srcLevel = srcDesc.type == dxmt9::core::TextureType::Cube
                                ? srcSubresource % srcMipLevels
                                : srcSubresource;
  const uint32_t dstLevel = dstDesc.type == dxmt9::core::TextureType::Cube
                                ? dstSubresource % dstMipLevels
                                : dstSubresource;
  const uint32_t srcWidth = mipDimension(srcDesc.width, srcLevel);
  const uint32_t dstWidth = mipDimension(dstDesc.width, dstLevel);
  const uint32_t srcHeight = mipDimension(srcDesc.height, srcLevel);
  const uint32_t dstHeight = mipDimension(dstDesc.height, dstLevel);
  const uint32_t srcDepth =
      srcDesc.type == dxmt9::core::TextureType::Volume ? mipDimension(srcDesc.depth, srcLevel) : 1u;
  const uint32_t dstDepth =
      dstDesc.type == dxmt9::core::TextureType::Volume ? mipDimension(dstDesc.depth, dstLevel) : 1u;
  const auto& srcIndices = srcTexture->p8Levels[srcSubresource];
  auto& dstIndices = dstTexture->p8Levels[dstSubresource];
  if (srcIndices.size() < palettizedSubresourceBytes(srcDesc, srcSubresource, texelBytes) ||
      dstIndices.size() < palettizedSubresourceBytes(dstDesc, dstSubresource, texelBytes)) {
    return false;
  }
  const uint32_t srcLeft = srcRect ? static_cast<uint32_t>(srcRect->left) : 0u;
  const uint32_t srcTop = srcRect ? static_cast<uint32_t>(srcRect->top) : 0u;
  const uint32_t width = srcRect ? static_cast<uint32_t>(srcRect->right - srcRect->left) : srcWidth;
  const uint32_t height =
      srcRect ? static_cast<uint32_t>(srcRect->bottom - srcRect->top) : srcHeight;
  const uint32_t dstLeft = dstPoint ? static_cast<uint32_t>(dstPoint->left) : 0u;
  const uint32_t dstTop = dstPoint ? static_cast<uint32_t>(dstPoint->top) : 0u;
  const uint32_t depth = std::min(srcDepth, dstDepth);
  // Bound the copy region against BOTH surfaces before it becomes a memcpy
  // length. D3D9PeDevice::UpdateSurface already rejects an out-of-bounds rect
  // and a NULL-rect source larger than the destination, so this should be
  // unreachable -- but "unreachable because the caller validates" is exactly
  // the reasoning that produced a device wedge in dxmt9c_device_update_surface
  // three commits ago, and the consequence here is a heap overflow rather than
  // wrong pixels. Note the pre-rect code clamped with min(srcWidth, dstWidth),
  // so adding rects removed the only bound that existed. Rejecting is safe:
  // the caller falls through to the routed path.
  if (srcRect && (srcRect->left < 0 || srcRect->top < 0 || srcRect->right < srcRect->left ||
                  srcRect->bottom < srcRect->top)) {
    return false;
  }
  if (dstPoint && (dstPoint->left < 0 || dstPoint->top < 0)) {
    return false;
  }
  if (srcLeft + width > srcWidth || srcTop + height > srcHeight || dstLeft + width > dstWidth ||
      dstTop + height > dstHeight) {
    return false;
  }
  const size_t rowBytes = static_cast<size_t>(width) * texelBytes;
  for (uint32_t z = 0; z < depth; ++z) {
    for (uint32_t y = 0; y < height; ++y) {
      const size_t srcOffset =
          ((static_cast<size_t>(z) * srcHeight + srcTop + y) * srcWidth + srcLeft) * texelBytes;
      const size_t dstOffset =
          ((static_cast<size_t>(z) * dstHeight + dstTop + y) * dstWidth + dstLeft) * texelBytes;
      std::memcpy(dstIndices.data() + dstOffset, srcIndices.data() + srcOffset, rowBytes);
    }
  }
  if (!dstTexture->isLevelLocked(dstSubresource)) {
    expandP8SubresourceToBackend(dstTexture, dstSubresource);
  }
  return true;
}

extern "C" D9CTexture* dxmt9c_device_create_texture_shared(D9CDevice* d, uint32_t w, uint32_t h,
                                                           uint32_t levels, uint32_t usage,
                                                           uint32_t fmt, uint32_t pool,
                                                           uint64_t* sharedHandle) {
  if (sharedHandle && *sharedHandle != 0u) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_texture_shared");
  } else {
    DXMT9_TERMINAL_OR_RETURN(d);
  }
  dxmt9DebugLog(
      "device_create_texture begin device=%p size=%ux%u levels=%u usage=0x%x fmt=%u(%s) pool=%u",
      static_cast<void*>(d), w, h, levels, usage, fmt,
      dxmt9::core::formatName(fmtFromD3D(fmt)).c_str(), pool);
  dxmt9::core::TextureDesc desc;
  desc.width = w;
  desc.height = h;
  desc.levels = resolveMipLevelCount(levels, usage, w, h, 1u);
  desc.format = fmtFromD3D(isPalettizedD3DFormat(fmt) ? kD3DFmtA8R8G8B8 : fmt);
  desc.pool = poolFromD3D(pool);
  desc.usage = usageFromD3D(usage);
  desc.type = dxmt9::core::TextureType::TwoD;
  desc.shared = (sharedHandle != nullptr);
  const SharedTextureSignature sharedSignature{w,     h,   1u,   desc.levels,
                                               usage, fmt, pool, static_cast<uint32_t>(desc.type)};
  if (invalidCompressedTextureDimensions(desc.format, desc.width, desc.height)) {
    dxmt9DebugLog("device_create_texture rejected compressed alignment size=%ux%u fmt=%u(%s)", w, h,
                  fmt, dxmt9::core::formatName(desc.format).c_str());
    return nullptr;
  }
  std::shared_ptr<dxmt9::core::Texture> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const auto entry = sharedTextures.find(*sharedHandle);
    if (entry != sharedTextures.end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto tex =
      sharedSource ? d->dev().openSharedTexture(sharedSource) : d->dev().createTexture(desc);
  if (!tex) {
    dxmt9DebugLog("device_create_texture failed device=%p", static_cast<void*>(d));
    return nullptr;
  }
  dxmt9DebugLog("device_create_texture ok texture=%p levels=%u", static_cast<void*>(tex.get()),
                tex->levelCount());
  auto* out = new D9CTexture{tex, d};
  out->d3dFormat = fmt;
  out->sharedOpened = static_cast<bool>(sharedSource);
  initPalettizedTexture(out, fmt);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const uint64_t handle = allocateSharedHandleLocked();
    sharedTextures.emplace(handle, SharedTextureEntry{sharedSignature, tex});
    *sharedHandle = handle;
  }
  return out;
}

extern "C" D9CTexture* dxmt9c_device_create_cube_texture_shared(D9CDevice* d, uint32_t size,
                                                                uint32_t levels, uint32_t usage,
                                                                uint32_t fmt, uint32_t pool,
                                                                uint64_t* sharedHandle) {
  if (sharedHandle && *sharedHandle != 0u) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_cube_texture_shared");
  } else {
    DXMT9_TERMINAL_OR_RETURN(d);
  }
  dxmt9::core::TextureDesc desc;
  desc.width = size;
  desc.height = size;
  desc.levels = resolveMipLevelCount(levels, usage, size, size, 1u);
  desc.format = fmtFromD3D(isPalettizedD3DFormat(fmt) ? kD3DFmtA8R8G8B8 : fmt);
  desc.pool = poolFromD3D(pool);
  desc.usage = usageFromD3D(usage);
  desc.type = dxmt9::core::TextureType::Cube;
  desc.shared = (sharedHandle != nullptr);
  const SharedTextureSignature sharedSignature{size,  size, 1u,   desc.levels,
                                               usage, fmt,  pool, static_cast<uint32_t>(desc.type)};
  if (invalidCompressedTextureDimensions(desc.format, desc.width, desc.height)) {
    return nullptr;
  }
  std::shared_ptr<dxmt9::core::Texture> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const auto entry = sharedTextures.find(*sharedHandle);
    if (entry != sharedTextures.end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto tex =
      sharedSource ? d->dev().openSharedTexture(sharedSource) : d->dev().createTexture(desc);
  if (!tex) {
    return nullptr;
  }
  auto* out = new D9CTexture{tex, d};
  out->d3dFormat = fmt;
  out->sharedOpened = static_cast<bool>(sharedSource);
  initPalettizedTexture(out, fmt);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const uint64_t handle = allocateSharedHandleLocked();
    sharedTextures.emplace(handle, SharedTextureEntry{sharedSignature, tex});
    *sharedHandle = handle;
  }
  return out;
}

extern "C" D9CTexture* dxmt9c_device_create_volume_texture_shared(D9CDevice* d, uint32_t w,
                                                                  uint32_t h, uint32_t depth,
                                                                  uint32_t levels, uint32_t usage,
                                                                  uint32_t fmt, uint32_t pool,
                                                                  uint64_t* sharedHandle) {
  if (sharedHandle && *sharedHandle != 0u) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_volume_texture_shared");
  } else {
    DXMT9_TERMINAL_OR_RETURN(d);
  }
  dxmt9::core::TextureDesc desc;
  desc.width = w;
  desc.height = h;
  desc.depth = depth;
  desc.levels = resolveMipLevelCount(levels, usage, w, h, depth);
  desc.format = fmtFromD3D(isPalettizedD3DFormat(fmt) ? kD3DFmtA8R8G8B8 : fmt);
  desc.pool = poolFromD3D(pool);
  desc.usage = usageFromD3D(usage);
  desc.type = dxmt9::core::TextureType::Volume;
  desc.shared = (sharedHandle != nullptr);
  const SharedTextureSignature sharedSignature{w,     h,   depth, desc.levels,
                                               usage, fmt, pool,  static_cast<uint32_t>(desc.type)};
  if (invalidCompressedTextureDimensions(desc.format, desc.width, desc.height)) {
    return nullptr;
  }
  std::shared_ptr<dxmt9::core::Texture> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const auto entry = sharedTextures.find(*sharedHandle);
    if (entry != sharedTextures.end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto tex =
      sharedSource ? d->dev().openSharedTexture(sharedSource) : d->dev().createTexture(desc);
  if (!tex) {
    return nullptr;
  }
  auto* out = new D9CTexture{tex, d};
  out->d3dFormat = fmt;
  out->sharedOpened = static_cast<bool>(sharedSource);
  initPalettizedTexture(out, fmt);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const uint64_t handle = allocateSharedHandleLocked();
    sharedTextures.emplace(handle, SharedTextureEntry{sharedSignature, tex});
    *sharedHandle = handle;
  }
  return out;
}

extern "C" D9CBuffer* dxmt9c_device_create_vertex_buffer_shared(D9CDevice* d, uint32_t len,
                                                                uint32_t usage, uint32_t fvf,
                                                                uint32_t pool,
                                                                uint64_t* sharedHandle) {
  if (sharedHandle && *sharedHandle != 0u) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_vertex_buffer_shared");
  } else {
    DXMT9_TERMINAL_OR_RETURN(d);
  }
  dxmt9::core::BufferDesc desc{
      len, poolFromD3D(pool),
      static_cast<uint32_t>(usageFromD3D(usage) | dxmt9::core::UsageVertexBuffer)};
  const SharedBufferSignature sharedSignature{len, usage, fvf, pool, 1u};
  std::shared_ptr<dxmt9::core::Buffer> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const auto entry = sharedBuffers.find(*sharedHandle);
    if (entry != sharedBuffers.end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto buf = sharedSource ? d->dev().openSharedBuffer(sharedSource) : d->dev().createBuffer(desc);
  if (!buf) {
    return nullptr;
  }
  auto* out = new D9CBuffer{buf, d};
  out->desc.size = len;
  out->desc.usage = usage;
  out->desc.pool = pool;
  out->desc.fvf = fvf;
  out->desc.format = 0;
  out->sharedOpened = static_cast<bool>(sharedSource);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const uint64_t handle = allocateSharedHandleLocked();
    sharedBuffers.emplace(handle, SharedBufferEntry{sharedSignature, buf});
    *sharedHandle = handle;
  }
  return out;
}

extern "C" D9CBuffer* dxmt9c_device_create_index_buffer_shared(D9CDevice* d, uint32_t len,
                                                               uint32_t usage, uint32_t fmt,
                                                               uint32_t pool,
                                                               uint64_t* sharedHandle) {
  if (sharedHandle && *sharedHandle != 0u) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_index_buffer_shared");
  } else {
    DXMT9_TERMINAL_OR_RETURN(d);
  }
  dxmt9::core::BufferDesc desc{
      len, poolFromD3D(pool),
      static_cast<uint32_t>(usageFromD3D(usage) | dxmt9::core::UsageIndexBuffer)};
  const SharedBufferSignature sharedSignature{len, usage, fmt, pool, 2u};
  std::shared_ptr<dxmt9::core::Buffer> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const auto entry = sharedBuffers.find(*sharedHandle);
    if (entry != sharedBuffers.end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto buf = sharedSource ? d->dev().openSharedBuffer(sharedSource) : d->dev().createBuffer(desc);
  if (!buf) {
    return nullptr;
  }
  auto* out = new D9CBuffer{buf, d};
  out->desc.size = len;
  out->desc.usage = usage;
  out->desc.pool = pool;
  out->desc.fvf = 0;
  out->desc.format = fmt;
  if (d->directWireEnabled) {
    d->directIndexTypes.set(buf->handle().value, idxTypeFromD3D(fmt));
    d->directMetadataEpoch.fetch_add(1u, std::memory_order_release);
  }
  out->sharedOpened = static_cast<bool>(sharedSource);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const uint64_t handle = allocateSharedHandleLocked();
    sharedBuffers.emplace(handle, SharedBufferEntry{sharedSignature, buf});
    *sharedHandle = handle;
  }
  return out;
}

extern "C" D9CSurface* dxmt9c_device_create_render_target(D9CDevice* d, uint32_t w, uint32_t h,
                                                          uint32_t fmt, uint32_t msType,
                                                          uint32_t msQuality, uint32_t lockable,
                                                          uint64_t* sharedHandle) {
  if (sharedHandle && *sharedHandle != 0u) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_render_target");
  } else {
    DXMT9_TERMINAL_OR_RETURN(d);
  }
  dxmt9::core::SurfaceDesc desc;
  desc.width = w;
  desc.height = h;
  desc.format = fmtFromD3D(fmt);
  desc.renderTarget = true;
  desc.multiSampleType = msTypeFromD3D(msType);
  desc.lockable = lockable != 0u;
  desc.shared = sharedHandle != nullptr;
  desc.discardable = (desc.multiSampleType != dxmt9::core::MultiSampleType::None) &&
                     !desc.lockable && !desc.shared;
  const SharedSurfaceSignature sharedSignature{w, h, fmt, msType, msQuality, lockable, 0u, 1u};
  std::shared_ptr<dxmt9::core::Surface> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const auto entry = sharedSurfaces.find(*sharedHandle);
    if (entry != sharedSurfaces.end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto surf =
      sharedSource ? d->dev().openSharedSurface(sharedSource) : d->dev().createSurface(desc);
  if (!surf) {
    return nullptr;
  }
  auto* out = new D9CSurface{surf, nullptr, 0u, d};
  out->sharedOpened = static_cast<bool>(sharedSource);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const uint64_t handle = allocateSharedHandleLocked();
    sharedSurfaces.emplace(handle, SharedSurfaceEntry{sharedSignature, surf});
    *sharedHandle = handle;
  }
  return out;
}

extern "C" D9CSurface* dxmt9c_device_create_depth_stencil(D9CDevice* d, uint32_t w, uint32_t h,
                                                          uint32_t fmt, uint32_t msType,
                                                          uint32_t msQuality, uint32_t discard,
                                                          uint64_t* sharedHandle) {
  if (sharedHandle && *sharedHandle != 0u) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_depth_stencil");
  } else {
    DXMT9_TERMINAL_OR_RETURN(d);
  }
  dxmt9::core::SurfaceDesc desc;
  desc.width = w;
  desc.height = h;
  desc.format = fmtFromD3D(fmt);
  desc.depthStencil = true;
  desc.multiSampleType = msTypeFromD3D(msType);
  desc.lockable = dxmt9::core::isLockableDepthFormat(desc.format);
  desc.shared = sharedHandle != nullptr;
  desc.discardable = (discard != 0u) && !desc.lockable && !desc.shared;
  const SharedSurfaceSignature sharedSignature{w, h, fmt, msType, msQuality, discard, 0u, 2u};
  std::shared_ptr<dxmt9::core::Surface> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const auto entry = sharedSurfaces.find(*sharedHandle);
    if (entry != sharedSurfaces.end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto surf =
      sharedSource ? d->dev().openSharedSurface(sharedSource) : d->dev().createSurface(desc);
  if (!surf) {
    return nullptr;
  }
  auto* out = new D9CSurface{surf, nullptr, 0u, d};
  out->sharedOpened = static_cast<bool>(sharedSource);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const uint64_t handle = allocateSharedHandleLocked();
    sharedSurfaces.emplace(handle, SharedSurfaceEntry{sharedSignature, surf});
    *sharedHandle = handle;
  }
  return out;
}

extern "C" D9CSurface* dxmt9c_device_create_offscreen_surface(D9CDevice* d, uint32_t w, uint32_t h,
                                                              uint32_t fmt, uint32_t pool,
                                                              uint64_t* sharedHandle) {
  if (sharedHandle && *sharedHandle != 0u) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_offscreen_surface");
  } else {
    DXMT9_TERMINAL_OR_RETURN(d);
  }
  dxmt9::core::SurfaceDesc desc;
  desc.width = w;
  desc.height = h;
  desc.format = fmtFromD3D(fmt);
  desc.pool = poolFromD3D(pool);
  desc.shared = sharedHandle != nullptr;
  const SharedSurfaceSignature sharedSignature{w, h, fmt, 0u, 0u, 0u, pool, 3u};
  std::shared_ptr<dxmt9::core::Surface> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const auto entry = sharedSurfaces.find(*sharedHandle);
    if (entry != sharedSurfaces.end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto surf =
      sharedSource ? d->dev().openSharedSurface(sharedSource) : d->dev().createSurface(desc);
  if (!surf) {
    return nullptr;
  }
  auto* out = new D9CSurface{surf, nullptr, 0u, d};
  out->sharedOpened = static_cast<bool>(sharedSource);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex);
    const uint64_t handle = allocateSharedHandleLocked();
    sharedSurfaces.emplace(handle, SharedSurfaceEntry{sharedSignature, surf});
    *sharedHandle = handle;
  }
  return out;
}

extern "C" void dxmt9c_texture_addref(D9CTexture* t) {
  if (t) {
    t->refs.fetch_add(1);
  }
}

extern "C" uint32_t dxmt9c_texture_release(D9CTexture* t) {
  if (!t) {
    return 0;
  }
  const uint32_t refs = t->refs.fetch_sub(1) - 1;
  if (refs == 0) {
    t->waitAllPendingUploads();
    if (t->wow64Lock0Active) {
      releaseShadowLock(t->wow64Lock0);
      t->wow64Lock0Active = false;
    }
    for (auto& [_, lock] : t->wow64LocksOverflow) {
      releaseShadowLock(lock);
    }
    delete t;
  }
  return refs;
}

namespace {

constexpr std::size_t kMaxOffloadTextureUploadBytes = 16u * 1024u * 1024u;

struct TextureUploadTaskState {
  std::shared_ptr<dxmt9::core::Texture> texture;
  std::shared_ptr<TextureUploadSyncState> sync;
  uint32_t subresource = 0u;
  bool hasShadow = false;
  ShadowLock shadow{};
  bool completed = false;

  void markCompletedOnce() noexcept {
    if (!completed && sync) {
      completed = true;
      sync->markCompleted(subresource);
    }
  }

  ~TextureUploadTaskState() {
    if (shadow.shadow) {
      releaseLow4GB(shadow.shadow);
      shadow.shadow = {};
    }
    markCompletedOnce();
  }
};

bool executeTextureUploadTask(void* ctx) noexcept {
  auto* state = static_cast<TextureUploadTaskState*>(ctx);
  if (!state || !state->texture) {
    if (state) {
      state->markCompletedOnce();
    }
    return false;
  }
  if (state->hasShadow) {
    if (state->shadow.deferredNativeBacking) {
      state->shadow.nativePtr = state->texture->ensureAndGetLevelData(state->subresource);
      state->shadow.deferredNativeBacking = false;
    }
    if (state->shadow.nativePtr && state->shadow.shadow.ptr) {
      copyShadowToNative(state->shadow);
    }
    if (state->shadow.shadow) {
      releaseLow4GB(state->shadow.shadow);
      state->shadow.shadow = {};
    }
  }
  state->texture->finishOffloadedUnlock(state->subresource);
  state->markCompletedOnce();
  return true;
}

bool executeTextureUploadInlineTask(void* ctx,
                                    dxmt9::direct_wire::DirectInlineTextureEncodeFn encodeFn,
                                    void* encoderCtx) noexcept {
  auto* state = static_cast<TextureUploadTaskState*>(ctx);
  if (!state || !state->texture) {
    if (state) {
      state->markCompletedOnce();
    }
    return false;
  }
  bool ok = true;
  if (state->hasShadow && state->shadow.deferredNativeBacking && state->shadow.shadow.ptr &&
      encodeFn) {
    if (const auto direct = state->texture->prepareDirectShadowInlineUpload(
            state->subresource, static_cast<const dxmt9::core::u8*>(state->shadow.shadow.ptr),
            state->shadow.shadow.size, state->shadow.rowBytes, state->shadow.nativePitch,
            state->shadow.rows, state->shadow.slices, state->shadow.shadowSlicePitch);
        direct) {
      ok = encodeFn(encoderCtx, state->texture->handle(), state->subresource, direct->width,
                    direct->height, direct->depth, direct->pitch, direct->slicePitch,
                    direct->bytes.data(), direct->bytes.size());
      releaseLow4GB(state->shadow.shadow);
      state->shadow.shadow = {};
      state->shadow.deferredNativeBacking = false;
      state->markCompletedOnce();
      return ok;
    }
  }
  if (state->hasShadow) {
    if (state->shadow.deferredNativeBacking) {
      state->shadow.nativePtr = state->texture->ensureAndGetLevelData(state->subresource);
      state->shadow.deferredNativeBacking = false;
    }
    if (state->shadow.nativePtr && state->shadow.shadow.ptr) {
      copyShadowToNative(state->shadow);
    }
    if (state->shadow.shadow) {
      releaseLow4GB(state->shadow.shadow);
      state->shadow.shadow = {};
    }
  }
  if (const auto prepared = state->texture->prepareInlineUpload(state->subresource);
      prepared && encodeFn) {
    ok = encodeFn(encoderCtx, state->texture->handle(), state->subresource, prepared->width,
                  prepared->height, prepared->depth, prepared->pitch, prepared->slicePitch,
                  prepared->bytes.data(), prepared->bytes.size());
    if (ok) {
      state->texture->releaseCpuMirrorIfEligible(state->subresource);
    }
  }
  // Host storage has already been copied into an immutable Metal staging
  // texture before encodeFn returns, so re-lock waiters can proceed now
  // without waiting for GPU completion.
  state->markCompletedOnce();
  return ok;
}

bool tryEnqueueOffloadedTextureUnlock(D9CTexture* tex, uint32_t level, ShadowLock* shadow,
                                      bool isDynamic) {
  (void)isDynamic;
  if (!tex || !tex->obj || !tex->device || !tex->device->directWireEnabled || tex->palettized ||
      tex->sharedOpened) {
    return false;
  }
  const auto upper = tex->device->dev().upperDevice();
  auto* encodeQueue = upper ? upper->directEncodeQueue() : nullptr;
  if (!encodeQueue || encodeQueue->isStoppedOrFailStoppedFast()) {
    return false;
  }
  const bool hasShadow = shadow != nullptr && shadow->active;
  const std::size_t uploadBytes =
      (hasShadow && shadow->shadow) ? shadow->shadow.size : tex->obj->levelExpectedByteSize(level);
  if (uploadBytes == 0u || uploadBytes > kMaxOffloadTextureUploadBytes) {
    return false;
  }
  auto sync = tex->ensureUploadSync();
  auto state = std::make_shared<TextureUploadTaskState>();
  state->texture = tex->obj;
  state->sync = sync;
  state->subresource = level;
  state->hasShadow = hasShadow;
  if (hasShadow) {
    state->shadow = *shadow;
    shadow->shadow = {};
    clearShadowLockState(*shadow);
    if (!isDynamic) {
      tex->eraseWow64Lock(level);
    }
  }
  tex->obj->unlockRectDeferred(level);
  if (level < 64u) {
    tex->writtenLevelMask |= (1ull << level);
  }
  sync->markPending(level);

  dxmt9::direct_wire::DirectTextureUploadTask task;
  task.applyFn = &executeTextureUploadTask;
  if ((tex->obj->desc().usage &
       (dxmt9::core::UsageRenderTarget | dxmt9::core::UsageDepthStencil)) == 0u) {
    task.inlineApplyFn = &executeTextureUploadInlineTask;
  }
  task.applyCtx = state.get();
  task.uploadBytes = uploadBytes;
  task.stateOwner = state;
  if (!encodeQueue->enqueueTextureUpload(std::move(task), /*waitIfFull=*/true)) {
    // Queue transitioned to stop/fail-stop after the lock-free fast check:
    // unlock is already finalized, so complete the upload synchronously now.
    executeTextureUploadTask(state.get());
  }
  return true;
}

}  // namespace

extern "C" int32_t dxmt9c_texture_lock_rect(D9CTexture* t, uint32_t level, D9CLockedRect* out,
                                            const D9CRect* r, uint32_t flags) {
  if (!dxmt9::d3d9::drainDirectQueueForTextureLock(t, flags)) {
    if (out) {
      out->pitch = 0;
      out->bits = nullptr;
    }
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  if (!out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (t->isLevelLocked(level)) {
    dxmt9DebugLog("texture_lock_rect rejected double-lock texture=%p level=%u",
                  static_cast<void*>(t), level);
    out->pitch = 0;
    out->bits = nullptr;
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (r) {
    dxmt9DebugLog("texture_lock_rect begin texture=%p level=%u flags=0x%x rect=(%d,%d)-(%d,%d)",
                  static_cast<void*>(t), level, flags, r->left, r->top, r->right, r->bottom);
  } else {
    dxmt9DebugLog("texture_lock_rect begin texture=%p level=%u flags=0x%x rect=<full>",
                  static_cast<void*>(t), level, flags);
  }
  if (t->palettized) {
    const auto& desc = t->obj->desc();
    if (level >= t->p8Levels.size()) {
      out->pitch = 0;
      out->bits = nullptr;
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    const uint32_t mipLevel =
        desc.type == dxmt9::core::TextureType::Cube ? level % std::max(1u, desc.levels) : level;
    const uint32_t width = mipDimension(desc.width, mipLevel);
    const uint32_t height = mipDimension(desc.height, mipLevel);
    const uint32_t depth =
        desc.type == dxmt9::core::TextureType::Volume ? mipDimension(desc.depth, mipLevel) : 1u;
    const uint32_t left =
        r ? static_cast<uint32_t>(std::clamp(r->left, 0, static_cast<int32_t>(width))) : 0u;
    const uint32_t top =
        r ? static_cast<uint32_t>(std::clamp(r->top, 0, static_cast<int32_t>(height))) : 0u;
    const uint32_t texelBytes = palettizedTexelBytes(t->d3dFormat);
    if (t->p8Levels[level].size() < static_cast<size_t>(width) * height * depth * texelBytes) {
      t->p8Levels[level].assign(static_cast<size_t>(width) * height * depth * texelBytes, 0);
    }
    out->pitch = static_cast<int32_t>(width * texelBytes);
    out->bits = t->p8Levels[level].data() + static_cast<size_t>(top) * out->pitch +
                static_cast<size_t>(left) * texelBytes;
    t->markLevelLocked(level, false);
    dxmt9DebugLog("texture_lock_rect p8 texture=%p level=%u pitch=%d bits=%p",
                  static_cast<void*>(t), level, out->pitch, out->bits);
    return dxmt9::core::D3D_OK;
  }
  dxmt9::core::Rect rectStorage{};
  const dxmt9::core::Rect* rect = nullptr;
  if (r) {
    rectStorage = dxmt9::core::Rect{r->left, r->top, r->right, r->bottom};
    rect = &rectStorage;
  }
  // state-churn-encode-append-decomposition.24/.26: same core-vs-shadow
  // attribution as dxmt9c_surface_lock_rect above (shared opcode family /
  // cost shape).
  t->waitPendingSubresourceUpload(level);
  if (t->obj && requiresWow64PointerShadow()) {
    tryPromoteTextureLevelLow4GBIfEligible(*t->obj, level, flags);
  }
  const auto& textureDesc = t->obj->desc();
  const uint32_t textureMipLevel = t->obj->mipLevelForSubresource(level);
  const bool volume = textureDesc.type == dxmt9::core::TextureType::Volume;
  const uint32_t textureLevelDepth = volume ? mipDimension(textureDesc.depth, textureMipLevel) : 1u;
  const bool isReadOnly = (flags & kD3DLockReadOnly) != 0u;
  const bool isDiscard = (flags & kD3DLockDiscard) != 0u;
  const bool deferredBacking =
      requiresWow64PointerShadow() && !isReadOnly && r == nullptr && !t->sharedOpened &&
      !t->everAdmittedToDirectWire.load(std::memory_order_acquire) &&
      (textureDesc.usage & (dxmt9::core::UsageRenderTarget | dxmt9::core::UsageDepthStencil)) ==
          0u &&
      level < 64u && (t->writtenLevelMask & (1ull << level)) == 0ull &&
      !t->obj->isLevelLow4GBPromoted(level) && !t->obj->isLevelAllocated(level) &&
      textureLockRequiresPointerShadow(
          true, false, volume, dxmt9::core::isCompressedFormat(textureDesc.format),
          textureLevelDepth, mipDimension(textureDesc.height, textureMipLevel));
  const bool perfEnabled = dxmt9::perf::enabled();
  const auto lockRectCoreStart =
      perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  auto lock = deferredBacking ? t->obj->lockRectDeferredBacking(level, lockFlagsToCore(flags))
                              : t->obj->lockRect(level, rect, lockFlagsToCore(flags));
  const auto lockRectCoreNs =
      perfEnabled
          ? static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - lockRectCoreStart)
                                           .count())
          : 0u;
  out->pitch = static_cast<int32_t>(lock.pitch);
  out->bits = lock.data;
  if ((!deferredBacking && !lock.data) || lock.pitch == 0) {
    dxmt9DebugLog("texture_lock_rect failed texture=%p level=%u pitch=%u bits=%p",
                  static_cast<void*>(t), level, lock.pitch, lock.data);
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  std::uint64_t lockRectShadowNs = 0;
  std::uint64_t lockRectBytes = 0;
  if (deferredBacking ||
      (lock.data && textureLockRequiresPointerShadow(
                        requiresWow64PointerShadow(), pointerFits32Bit(lock.data), volume,
                        dxmt9::core::isCompressedFormat(textureDesc.format), textureLevelDepth,
                        mipDimension(textureDesc.height, textureMipLevel)))) {
    const auto shadowStart =
        perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const auto& desc = t->obj->desc();
    const uint32_t mipLevel = t->obj->mipLevelForSubresource(level);
    const uint32_t levelWidth = mipDimension(desc.width, mipLevel);
    const uint32_t levelHeight = mipDimension(desc.height, mipLevel);
    const uint32_t levelDepth =
        desc.type == dxmt9::core::TextureType::Volume ? mipDimension(desc.depth, mipLevel) : 1u;
    const auto footprint = lockFootprint(desc.format, levelWidth, levelHeight, r);
    const uint32_t rowBytes = footprint.rowBytes;
    const uint32_t rows = footprint.rows;
    lockRectBytes = static_cast<std::uint64_t>(rowBytes) * static_cast<std::uint64_t>(rows) *
                    static_cast<std::uint64_t>(levelDepth);
    // SFIV BC3 level-9 page-fault repro (2026-05-10): for tiny mips
    // (e.g. 1x1 BC3) Metal/the runtime reports `lock.pitch` equal to
    // the BASE-level row pitch (1024 for a 256x256 BC3 base), and the
    // game walks the lock pointer as if it had base-level rows worth
    // of storage — observed writes at offsets 0x1000, 0x2000, 0x4000
    // from the lock pointer. footprint.rows is the LEVEL block-row
    // count (1 for a 1x1 mip), so `lock.pitch * rows` heavily
    // underestimates the worst-case extent. Use the parent texture's
    // full block-padded height as the upper bound (and let
    // computeShadowBytesUpperBound enforce its own floor on top).
    // copyNativeToShadow / copyShadowToNative continue to copy
    // `rowBytes * rows` block-rows — that part is correct; only the
    // allocation upper bound widens.
    const uint32_t rectHeight =
        r ? static_cast<uint32_t>(
                std::max<int32_t>(0, std::clamp(r->bottom, 0, static_cast<int32_t>(levelHeight)) -
                                         std::clamp(r->top, 0, static_cast<int32_t>(levelHeight))))
          : levelHeight;
    const uint32_t blockHeight = dxmt9::core::formatBlockHeight(desc.format);
    // When the lock's reported pitch exceeds the strictly-correct
    // row pitch for the level (`> rowBytes`), the game evidently
    // treats the lock as a base-level surface; size against the
    // base-level height. Otherwise the level's own height is fine.
    const uint32_t levelRowPitch = dxmt9::core::formatRowPitch(desc.format, levelWidth);
    const uint32_t effectiveHeight =
        (rowBytes != 0 && lock.pitch > levelRowPitch) ? desc.height : rectHeight;
    const size_t perSliceShadowBytes =
        computeShadowBytesUpperBound(lock.pitch, effectiveHeight, blockHeight);
    const size_t nativeSlicePitch =
        dxmt9::core::formatByteSize(desc.format, levelWidth, levelHeight);
    // D3DLOCKED_BOX::SlicePitch is exposed by the PE facade as RowPitch times
    // the logical texel height. Keep the low-4GB shadow in that same layout;
    // the core texture may use a tighter block-row slice pitch internally.
    const size_t shadowSlicePitch =
        static_cast<size_t>(lock.pitch) * static_cast<size_t>(levelHeight);
    const size_t shadowBytes =
        computeShadowVolumeBytesUpperBound(perSliceShadowBytes, shadowSlicePitch, levelDepth);
    auto& shadow = t->acquireWow64Lock(level);
    if (rowBytes == 0 || rows == 0) {
      dxmt9DebugLog(
          "texture_lock_rect shadow alloc failed texture=%p level=%u nativeBits=%p rowBytes=%u "
          "rows=%u",
          static_cast<void*>(t), level, lock.data, rowBytes, rows);
      if (deferredBacking) {
        t->obj->unlockRectDeferred(level);
      }
      out->pitch = 0;
      out->bits = nullptr;
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    if (!shadow.shadow || shadow.shadow.size < shadowBytes) {
      releaseShadowLock(shadow);
      shadow.shadow = acquireLow4GB(shadowBytes);
    }
    if (!shadow.shadow) {
      dxmt9DebugLog(
          "texture_lock_rect shadow alloc failed texture=%p level=%u nativeBits=%p rowBytes=%u "
          "rows=%u",
          static_cast<void*>(t), level, lock.data, rowBytes, rows);
      if (deferredBacking) {
        t->obj->unlockRectDeferred(level);
      }
      out->pitch = 0;
      out->bits = nullptr;
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    shadow.nativePtr = lock.data;
    shadow.nativePitch = lock.pitch;
    shadow.nativeSlicePitch = nativeSlicePitch;
    shadow.shadowSlicePitch = shadowSlicePitch;
    shadow.rowBytes = rowBytes;
    shadow.rows = rows;
    shadow.slices = levelDepth;
    shadow.active = true;
    shadow.readOnly = isReadOnly;
    shadow.deferredNativeBacking = deferredBacking;
    const bool unwrittenStaticLevel =
        deferredBacking ||
        (!isReadOnly && r == nullptr && !t->sharedOpened &&
         !t->everAdmittedToDirectWire.load(std::memory_order_acquire) &&
         (desc.usage & (dxmt9::core::UsageRenderTarget | dxmt9::core::UsageDepthStencil)) == 0u &&
         level < 64u && (t->writtenLevelMask & (1ull << level)) == 0ull);
    if (!isReadOnly && isDiscard) {
      // Caller discards prior contents.
    } else if (unwrittenStaticLevel) {
      const bool skipZero = shadow.shadow.freshlyZeroed ||
                            (r == nullptr && dxmt9::core::isCompressedFormat(desc.format));
      shadow.shadow.freshlyZeroed = false;
      if (!skipZero) {
        const size_t fillBytes =
            shadow.slices <= 1u
                ? static_cast<size_t>(shadow.nativePitch) * static_cast<size_t>(shadow.rows)
                : static_cast<size_t>(shadow.shadowSlicePitch) * static_cast<size_t>(shadow.slices);
        if (fillBytes != 0) {
          std::memset(shadow.shadow.ptr, 0, fillBytes);
        }
      }
    } else {
      shadow.shadow.freshlyZeroed = false;
      copyNativeToShadow(shadow);
    }
    out->pitch = static_cast<int32_t>(shadow.nativePitch);
    out->bits = shadow.shadow.ptr;
    dxmt9DebugLog(
        "texture_lock_rect shadow texture=%p level=%u nativeBits=%p shadowBits=%p pitch=%u "
        "rowBytes=%u rows=%u slices=%u nativeSlicePitch=%zu shadowSlicePitch=%zu bytes=%zu",
        static_cast<void*>(t), level, shadow.nativePtr, out->bits, shadow.nativePitch, rowBytes,
        rows, shadow.slices, shadow.nativeSlicePitch, shadow.shadowSlicePitch, shadowBytes);
    if (perfEnabled) {
      lockRectShadowNs =
          static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - shadowStart)
                                         .count());
    }
  } else {
    if (perfEnabled) {
      const auto& desc = t->obj->desc();
      const uint32_t levelHeight = std::max(1u, desc.height >> std::min(level, 31u));
      const uint32_t reportedHeight =
          r ? static_cast<uint32_t>(std::max<int32_t>(
                  0, std::clamp(r->bottom, 0, static_cast<int32_t>(levelHeight)) -
                         std::clamp(r->top, 0, static_cast<int32_t>(levelHeight))))
            : levelHeight;
      lockRectBytes = static_cast<std::uint64_t>(std::abs(out->pitch)) *
                      static_cast<std::uint64_t>(reportedHeight);
    }
  }
  if (perfEnabled) {
    dxmt9::perf::countD3D9TextureLockRect(lockRectCoreNs, lockRectShadowNs, lockRectBytes,
                                          (flags & kD3DLockDiscard) != 0);
  }
  t->markLevelLocked(level, (flags & kD3DLockReadOnly) != 0u);
  dxmt9DebugLog("texture_lock_rect ok texture=%p level=%u pitch=%d bits=%p", static_cast<void*>(t),
                level, out->pitch, out->bits);
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_texture_unlock_rect(D9CTexture* t, uint32_t level) {
  if (!dxmt9::d3d9::drainDirectQueueForTextureUnlock(t, level)) {
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  bool isReadOnly = false;
  if (!t->clearLevelLocked(level, &isReadOnly)) {
    dxmt9DebugLog("texture_unlock_rect rejected not-locked texture=%p level=%u",
                  static_cast<void*>(t), level);
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (t->palettized) {
    if (!isReadOnly) {
      expandP8SubresourceToBackend(t, level);
    }
    dxmt9DebugLog("texture_unlock_rect p8 texture=%p level=%u readonly=%u", static_cast<void*>(t),
                  level, isReadOnly ? 1u : 0u);
    return dxmt9::core::D3D_OK;
  }
  const bool isDynamic = (t->obj->desc().usage & dxmt9::core::UsageDynamic) != 0u;
  if (!isReadOnly &&
      tryEnqueueOffloadedTextureUnlock(t, level, t->findWow64Lock(level), isDynamic)) {
    dxmt9DebugLog("texture_unlock_rect offloaded texture=%p level=%u", static_cast<void*>(t),
                  level);
    return dxmt9::core::D3D_OK;
  }
  if (auto* shadow = t->findWow64Lock(level)) {
    if (shadow->active) {
      if (!isReadOnly && !shadow->readOnly) {
        if (shadow->deferredNativeBacking) {
          shadow->nativePtr = t->obj->ensureAndGetLevelData(level);
          shadow->deferredNativeBacking = false;
        }
        copyShadowToNative(*shadow);
        dxmt9DebugLog(
            "texture_unlock_rect shadow texture=%p level=%u nativeBits=%p shadowBits=%p "
            "rowBytes=%u rows=%u slices=%u",
            static_cast<void*>(t), level, shadow->nativePtr, shadow->shadow.ptr, shadow->rowBytes,
            shadow->rows, shadow->slices);
      }
      shadow->active = false;
      shadow->readOnly = false;
      shadow->deferredNativeBacking = false;
    }
    if (!isDynamic) {
      releaseShadowLock(*shadow);
      t->eraseWow64Lock(level);
    }
  }
  dxmt9DebugLog("texture_unlock_rect texture=%p level=%u readonly=%u", static_cast<void*>(t), level,
                isReadOnly ? 1u : 0u);
  if (isReadOnly) {
    t->obj->unlockRectReadOnly(level);
  } else {
    t->obj->unlockRect(level);
    if (level < 64u) {
      t->writtenLevelMask |= (1ull << level);
    }
  }
  return dxmt9::core::D3D_OK;
}

extern "C" D9CSurface* dxmt9c_texture_get_surface_level(D9CTexture* t, uint32_t level) {
  DXMT9_TERMINAL_OR_RETURN(t);
  auto surf = t->obj->surfaceLevel(level);
  if (!surf) {
    return nullptr;
  }
  auto* wrap = new D9CSurface{surf, t, level};
  t->refs.fetch_add(1);
  return wrap;
}

extern "C" uint32_t dxmt9c_texture_get_level_count(D9CTexture* t) {
  DXMT9_TERMINAL_OR_RETURN(t);
  return t->obj->levelCount();
}

extern "C" int32_t dxmt9c_texture_get_level_desc(D9CTexture* t, uint32_t level,
                                                 D9CSurfaceDesc* out) {
  DXMT9_TERMINAL_OR_RETURN(t);
  if (!out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  std::memset(out, 0, sizeof(*out));
  if (level >= t->obj->levelCount()) {
    dxmt9DebugLog("texture_get_level_desc rejected texture=%p level=%u levelCount=%u",
                  static_cast<void*>(t), level, t->obj->levelCount());
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  auto& desc = t->obj->desc();
  const uint32_t shift = std::min<uint32_t>(level, 31);
  out->format = t->d3dFormat ? t->d3dFormat : fmtToD3D(desc.format);
  out->resourceType = textureTypeToResourceType(desc.type);
  out->usage = usageToD3D(desc.usage);
  out->pool = poolToD3D(desc.pool);
  out->multiSampleType = 0;
  out->multiSampleQuality = 0;
  out->width = std::max(1u, desc.width >> shift);
  out->height = std::max(1u, desc.height >> shift);
  out->depth =
      desc.type == dxmt9::core::TextureType::Volume ? std::max(1u, desc.depth >> shift) : 1u;
  dxmt9DebugLog(
      "texture_get_level_desc texture=%p level=%u fmt=%u(%s) usage=0x%x pool=%u size=%ux%u",
      static_cast<void*>(t), level, out->format, dxmt9::core::formatName(desc.format).c_str(),
      out->usage, out->pool, out->width, out->height);
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_texture_generate_mip_sublevels(D9CTexture* t) {
  DXMT9_DRAIN_OR_RETURN(t, "dxmt9c_texture_generate_mip_sublevels");
  if (!t) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  t->waitAllPendingUploads();
  t->writtenLevelMask = ~0ull;
  return t->obj->generateMipSubLevels();
}

extern "C" uint32_t dxmt9c_texture_set_lod(D9CTexture* t, uint32_t lod) {
  DXMT9_DRAIN_OR_RETURN(t, "dxmt9c_texture_set_lod");
  if (!t || !t->obj) {
    return 0;
  }
  t->waitAllPendingUploads();
  if (t->device && t->device->directWireEnabled) {
    if (!dxmt9::d3d9::drainDirectQueue(t->device, "direct-set-lod")) return t->obj->lod();
    const auto previous = t->obj->setLod(lod);
    t->device->directTextureLods.set(t->obj->handle().value, t->obj->lod());
    t->device->directMetadataEpoch.fetch_add(1u, std::memory_order_release);
    return previous;
  }
  return t->obj->setLod(lod);
}

extern "C" int32_t dxmt9c_texture_sample_2d(D9CTexture* t, uint32_t level, float u, float v,
                                            float* outRgba4) {
  DXMT9_DRAIN_OR_RETURN(t, "dxmt9c_texture_sample_2d");
  if (!t || !t->obj || !outRgba4) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  t->waitPendingSubresourceUpload(level);
  const auto& desc = t->obj->desc();
  if (desc.type != dxmt9::core::TextureType::TwoD ||
      dxmt9::core::bytesPerPixel(desc.format) != 4u || level >= t->obj->levelCount()) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const uint32_t width = mipDimension(desc.width, level);
  const uint32_t height = mipDimension(desc.height, level);
  auto lock = t->obj->lockRect(level, nullptr, 0);
  if (!lock.data || lock.pitch == 0u) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const auto clampTexel = [](float value, uint32_t size) -> uint32_t {
    const long texel = static_cast<long>(std::floor(value * static_cast<float>(size)));
    return static_cast<uint32_t>(std::clamp<long>(texel, 0, static_cast<long>(size - 1u)));
  };
  const uint32_t x = clampTexel(u, width);
  const uint32_t y = clampTexel(v, height);
  const auto* pixel = static_cast<const uint8_t*>(lock.data) + static_cast<size_t>(y) * lock.pitch +
                      static_cast<size_t>(x) * 4u;
  outRgba4[0] = static_cast<float>(pixel[2]) / 255.0f;
  outRgba4[1] = static_cast<float>(pixel[1]) / 255.0f;
  outRgba4[2] = static_cast<float>(pixel[0]) / 255.0f;
  outRgba4[3] = static_cast<float>(pixel[3]) / 255.0f;
  t->obj->unlockRect(level);
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_texture_set_palette(D9CTexture* t, const uint32_t* argbEntries,
                                              uint32_t entryCount) {
  DXMT9_DRAIN_OR_RETURN(t, "dxmt9c_texture_set_palette");
  if (!t || !t->palettized || !argbEntries || entryCount < 256u) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  t->waitAllPendingUploads();
  std::copy_n(argbEntries, 256u, t->p8Palette.begin());
  for (uint32_t subresource = 0; subresource < t->p8Levels.size(); ++subresource) {
    if (!t->isLevelLocked(subresource)) {
      expandP8SubresourceToBackend(t, subresource);
    }
  }
  return dxmt9::core::D3D_OK;
}

extern "C" void dxmt9c_buffer_addref(D9CBuffer* b) {
  if (b) {
    b->refs.fetch_add(1);
  }
}

namespace {
std::atomic<std::size_t>& directDynamicRingVaBudgetUsed() noexcept {
  static std::atomic<std::size_t> used{0u};
  return used;
}
constexpr std::size_t kDirectDynamicRingVaBudgetMax = 128u * 1024u * 1024u;
}  // namespace

extern "C" uint32_t dxmt9c_buffer_release(D9CBuffer* b) {
  if (!b) {
    return 0;
  }
  const uint32_t refs = b->refs.fetch_sub(1) - 1;
  if (refs == 0) {
    releaseShadowLock(b->wow64Lock);
    if (b->managedUmaRemap) {
      unmapLow4GBRemap(b->managedUmaRemap);
      b->managedUmaRemap = {};
    }
    if (b->managedPartialPatchLow4) {
      releaseLow4GB(b->managedPartialPatchLow4);
      b->managedPartialPatchLow4 = {};
    }
    b->managedPartialPatchHeap.clear();
    b->managedPartialPatchActive = false;
    b->directUmaManagedLock = false;
    for (std::uint32_t i = 0u; i < b->directRingSlabCount && i < D9C_BUFFER_DIRECT_RING_MAX_SLABS;
         ++i) {
      if (b->directRingRemaps[i]) {
        unmapLow4GBRemap(b->directRingRemaps[i]);
        b->directRingRemaps[i] = {};
      }
    }
    if (b->directRingReservedVaBytes != 0u) {
      directDynamicRingVaBudgetUsed().fetch_sub(b->directRingReservedVaBytes,
                                                std::memory_order_relaxed);
      b->directRingReservedVaBytes = 0u;
    }
    delete b;
  }
  return refs;
}

extern "C" int32_t dxmt9c_buffer_lock(D9CBuffer* b, uint32_t offset, uint32_t size, void** data,
                                      uint32_t flags) {
  if (!dxmt9::d3d9::drainDirectQueueForBufferLock(b, flags)) {
    if (data) *data = nullptr;
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  if (b) {
    b->lastLockSucceeded = false;
    b->lastLockReadOnly = false;
    b->lastLockOffset = 0;
    b->lastLockSize = 0;
    b->lastLockFlags = 0;
  }
  if (!data || !b || !b->obj) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const auto& desc = b->obj->desc();
  if (offset > desc.size || (size != 0u && size > desc.size - offset)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const uint32_t actualSize = size != 0u ? size : desc.size - offset;
  const uint64_t handle = bufferHandleValue(b);
  const bool traceBuffer = shouldTraceBufferHandle(b);
  dxmt9DebugLog(
      "buffer_lock begin buffer=%p handle=0x%llx offset=%u size=%u actual_size=%u flags=0x%x "
      "desc_size=%u",
      static_cast<void*>(b), static_cast<unsigned long long>(handle), offset, size, actualSize,
      flags, desc.size);
  if (traceBuffer) {
    bufferTraceLog(
        "buffer_trace lock_begin buffer=%p handle=0x%llx offset=%u size=%u actual_size=%u "
        "flags=0x%x desc_size=%u usage=0x%x pool=%u fvf=0x%x",
        static_cast<void*>(b), static_cast<unsigned long long>(handle), offset, size, actualSize,
        flags, b->desc.size, b->desc.usage, static_cast<uint32_t>(b->desc.pool), b->desc.fvf);
  }
  const bool perfEnabled = dxmt9::perf::enabled();
  const auto start =
      perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  // Zero-copy UMA path for D3DPOOL_MANAGED buffers: map active StorageModeShared
  // MTLBuffer.contents directly (or transient low-4GB mach_vm_remap on WoW64)
  // with zero core::Buffer::storage_ allocation and zero lock/unlock memcpy.
  if (desc.pool == dxmt9::core::Pool::Managed && !b->sharedOpened && !b->obj->hasCpuStorage() &&
      actualSize > 0u) {
    if (const auto upper = b->obj->backend()) {
      dxmt9::resources::DirectManagedUmaLockResult umaRes{};
      const bool isReadOnly = (flags & kD3DLockReadOnly) != 0u;
      if (upper->acquireDirectManagedUmaLock(b->obj->handle(), offset, actualSize, isReadOnly,
                                             umaRes) &&
          umaRes.ok && umaRes.contents != nullptr) {
        if (umaRes.partialPatch) {
          void* patchPtr = nullptr;
          if (requiresWow64PointerShadow()) {
            if (!b->managedPartialPatchLow4 || b->managedPartialPatchLow4.size < actualSize) {
              if (b->managedPartialPatchLow4) {
                releaseLow4GB(b->managedPartialPatchLow4);
                b->managedPartialPatchLow4 = {};
              }
              b->managedPartialPatchLow4 = acquireLow4GB(actualSize);
            }
            patchPtr = b->managedPartialPatchLow4.ptr;
          } else {
            if (b->managedPartialPatchHeap.size() < actualSize) {
              b->managedPartialPatchHeap.resize(actualSize);
            }
            patchPtr = b->managedPartialPatchHeap.data();
          }
          if (patchPtr != nullptr) {
            // Preserve D3D9 Read-Modify-Write semantics for the locked subrange only.
            std::memcpy(patchPtr, static_cast<const std::uint8_t*>(umaRes.contents) + offset,
                        actualSize);
            b->directUmaManagedLock = true;
            b->managedPartialPatchActive = true;
            *data = patchPtr;
            if (perfEnabled) {
              const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - start)
                                         .count();
              dxmt9::perf::countD3D9BufferLock(static_cast<std::uint64_t>(elapsedNs), actualSize,
                                               0u, 0u, flags, b->desc.usage,
                                               static_cast<std::uint32_t>(b->desc.pool),
                                               offset == 0u && actualSize == desc.size, false);
            }
            b->lastLockReadOnly = false;
            b->lastLockOffset = offset;
            b->lastLockSize = actualSize;
            b->lastLockFlags = flags;
            b->lastLockSucceeded = true;
            return dxmt9::core::D3D_OK;
          }
        }
        if (!umaRes.partialPatch && umaRes.rotated && upper->shouldThrottleAllocations()) {
          upper->kickThrottleFlush();
        }
        void* mappedPtr = nullptr;
        const std::uint64_t rawAddr =
            static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(umaRes.contents));
        if (!requiresWow64PointerShadow() ||
            (rawAddr < 0x100000000ull && rawAddr + desc.size <= 0x100000000ull)) {
          mappedPtr = static_cast<std::uint8_t*>(umaRes.contents) + offset;
        } else {
          constexpr std::size_t kUmaPageBytes = 16384u;
          const std::size_t alignedLen =
              (static_cast<std::size_t>(desc.size) + kUmaPageBytes - 1u) & ~(kUmaPageBytes - 1u);
          if ((rawAddr & (kUmaPageBytes - 1u)) == 0u && umaRes.allocatedBytes >= alignedLen) {
            if (b->managedUmaRemap) {
              unmapLow4GBRemap(b->managedUmaRemap);
              b->managedUmaRemap = {};
            }
            b->managedUmaRemap = remapMemoryToLow4GB(umaRes.contents, alignedLen);
            if (b->managedUmaRemap) {
              mappedPtr = static_cast<std::uint8_t*>(b->managedUmaRemap.ptr) + offset;
            }
          }
        }
        if (mappedPtr != nullptr) {
          b->directUmaManagedLock = true;
          *data = mappedPtr;
          if (perfEnabled) {
            const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - start)
                                       .count();
            dxmt9::perf::countD3D9BufferLock(static_cast<std::uint64_t>(elapsedNs), actualSize, 0u,
                                             0u, flags, b->desc.usage,
                                             static_cast<std::uint32_t>(b->desc.pool),
                                             offset == 0u && actualSize == desc.size, false);
          }
          b->lastLockReadOnly = isReadOnly;
          b->lastLockOffset = offset;
          b->lastLockSize = actualSize;
          b->lastLockFlags = flags;
          b->lastLockSucceeded = true;
          return dxmt9::core::D3D_OK;
        }
        // Fallback to core::Buffer::storage_ when low-4GB remap cannot satisfy
        // this buffer: preserve previously written UMA contents first.
        if (b->written) {
          b->obj->seedStorageFromExternal(umaRes.contents, static_cast<std::size_t>(desc.size));
        }
      }
    }
  }
  auto lock = b->obj->lock(offset, actualSize, lockFlagsToCore(flags));
  *data = lock.data;
  bool shadowCopy = false;
  std::uint64_t shadowAllocNs = 0;
  std::uint64_t shadowCopyNs = 0;
  if (lock.data && requiresWow64PointerShadow() && !pointerFits32Bit(lock.data)) {
    if (!b->wow64Lock.shadow || b->wow64Lock.shadow.size < actualSize) {
      releaseShadowLock(b->wow64Lock);
      const auto allocStart =
          perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
      b->wow64Lock.shadow = acquireLow4GB(actualSize);
      if (perfEnabled) {
        shadowAllocNs +=
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - allocStart)
                                           .count());
      }
    }
    if (!b->wow64Lock.shadow) {
      dxmt9DebugLog("buffer_lock shadow alloc failed buffer=%p native=%p size=%u",
                    static_cast<void*>(b), lock.data, actualSize);
      *data = nullptr;
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    b->wow64Lock.nativePtr = lock.data;
    b->wow64Lock.rowBytes = actualSize;
    b->wow64Lock.rows = 1;
    b->wow64Lock.active = true;
    const bool isDynamic = (b->desc.usage & 0x00000200u) != 0u;
    const bool isWriteOnly = (b->desc.usage & 0x00000008u) != 0u;
    const bool isDiscard = (flags & kD3DLockDiscard) != 0u;
    const bool isNoOverwrite = (flags & kD3DLockNoOverwrite) != 0u;
    const bool isReadOnly = (flags & kD3DLockReadOnly) != 0u;
    const bool unwrittenFullWriteOnly = !isReadOnly && !isDynamic && isWriteOnly && !b->written &&
                                        !b->sharedOpened && offset == 0u && actualSize == desc.size;
    const bool skipShadowPreCopy =
        unwrittenFullWriteOnly ||
        (!isReadOnly && isDynamic && (isDiscard || (isWriteOnly && isNoOverwrite)));
    if (!skipShadowPreCopy) {
      const auto copyStart =
          perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
      std::memcpy(b->wow64Lock.shadow.ptr, lock.data, actualSize);
      if (perfEnabled) {
        shadowCopyNs +=
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - copyStart)
                                           .count());
      }
    }
    shadowCopy = true;
    *data = b->wow64Lock.shadow.ptr;
    dxmt9DebugLog("buffer_lock shadow buffer=%p native=%p shadow=%p size=%u", static_cast<void*>(b),
                  lock.data, *data, actualSize);
  }
  if (perfEnabled) {
    const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count();
    dxmt9::perf::countD3D9BufferLock(static_cast<std::uint64_t>(elapsedNs), actualSize,
                                     shadowAllocNs, shadowCopyNs, flags, b->desc.usage,
                                     static_cast<std::uint32_t>(b->desc.pool),
                                     offset == 0u && actualSize == desc.size, shadowCopy);
  }
  dxmt9DebugLog("buffer_lock ok buffer=%p handle=0x%llx data=%p", static_cast<void*>(b),
                static_cast<unsigned long long>(handle), *data);
  if (traceBuffer) {
    bufferTraceLog("buffer_trace lock_ok buffer=%p handle=0x%llx data=%p pitch=%u shadow=%u",
                   static_cast<void*>(b), static_cast<unsigned long long>(handle), *data,
                   lock.pitch, shadowCopy ? 1u : 0u);
  }
  b->lastLockReadOnly = (flags & kD3DLockReadOnly) != 0;
  b->lastLockOffset = offset;
  b->lastLockSize = actualSize;
  b->lastLockFlags = flags;
  b->lastLockSucceeded = true;
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_buffer_unlock(D9CBuffer* b) {
  if (!dxmt9::d3d9::drainDirectQueueForBufferUnlock(b)) {
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  if (!b || !b->obj) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  // R-BACK-44.2 — one decision, taken by the bridge fence that skipped the
  // pre-mutation drain on the strength of it. Cleared unconditionally so a
  // later unlock on this wrapper cannot inherit it.
  const bool offloadPlanned = b->mutationOffloadPlanned;
  b->mutationOffloadPlanned = false;
  const auto start = std::chrono::steady_clock::now();
  const uint64_t handle = bufferHandleValue(b);
  const bool traceBuffer = shouldTraceBufferHandle(b);
  const bool shadowActive = b->wow64Lock.active;
  const bool wasReadOnly = b->lastLockReadOnly;
  if (b->directUmaManagedLock) {
    bool patchOk = true;
    if (b->managedPartialPatchActive) {
      b->managedPartialPatchActive = false;
      const std::uint8_t* patchSrc =
          requiresWow64PointerShadow()
              ? static_cast<const std::uint8_t*>(b->managedPartialPatchLow4.ptr)
              : b->managedPartialPatchHeap.data();
      if (const auto upper = b->obj->backend();
          upper && patchSrc != nullptr && b->lastLockSize != 0u) {
        patchOk = upper->patchManagedBufferRangeGpu(
            b->obj->handle(), b->lastLockOffset,
            std::span<const std::uint8_t>(patchSrc, b->lastLockSize));
      } else {
        patchOk = false;
      }
    }
    if (b->managedUmaRemap) {
      unmapLow4GBRemap(b->managedUmaRemap);
      b->managedUmaRemap = {};
    }
    b->directUmaManagedLock = false;
    if (!wasReadOnly) {
      b->written = true;
    }
    b->lastLockReadOnly = false;
    b->lastLockOffset = 0;
    b->lastLockSize = 0;
    b->lastLockFlags = 0;
    b->lastLockSucceeded = false;
    const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count();
    dxmt9::perf::countD3D9BufferUnlock(static_cast<std::uint64_t>(elapsedNs), 0u, 0u, 0u,
                                       !wasReadOnly, false);
    return patchOk ? dxmt9::core::D3D_OK : dxmt9::core::D3DERR_DEVICELOST;
  }
  std::uint64_t writebackNs = 0;
  std::uint64_t writebackBytes = 0;
  std::uint64_t coreNs = 0;
  bool directRangeUnlocked = false;
  if (b->wow64Lock.active) {
    if (!b->lastLockReadOnly) {
      if (!offloadPlanned && b->obj->canDirectUnlockRange(b->wow64Lock.rowBytes)) {
        const auto coreStart = std::chrono::steady_clock::now();
        b->obj->unlockDirectRange(std::span<const std::uint8_t>(
            static_cast<const std::uint8_t*>(b->wow64Lock.shadow.ptr), b->wow64Lock.rowBytes));
        coreNs = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                std::chrono::steady_clock::now() - coreStart)
                                                .count());
        directRangeUnlocked = true;
      } else {
        const auto writebackStart = std::chrono::steady_clock::now();
        std::memcpy(b->wow64Lock.nativePtr, b->wow64Lock.shadow.ptr, b->wow64Lock.rowBytes);
        writebackNs =
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - writebackStart)
                                           .count());
        writebackBytes = b->wow64Lock.rowBytes;
        dxmt9DebugLog("buffer_unlock shadow writeback buffer=%p native=%p shadow=%p size=%u",
                      static_cast<void*>(b), b->wow64Lock.nativePtr, b->wow64Lock.shadow.ptr,
                      b->wow64Lock.rowBytes);
      }
    } else {
      dxmt9DebugLog("buffer_unlock shadow readonly buffer=%p native=%p shadow=%p size=%u",
                    static_cast<void*>(b), b->wow64Lock.nativePtr, b->wow64Lock.shadow.ptr,
                    b->wow64Lock.rowBytes);
    }
    // NOTE the deliberate asymmetry with the legacy path below: the wow64
    // shadow-lock BOOKKEEPING is cleared only after the transaction commits
    // (R-BACK-44.2's deferred lock-state clearing), while the writeback memcpy
    // above must happen first because the staged dirty span is read out of the
    // core storage it wrote into.
    if (!offloadPlanned) {
      clearShadowLockState(b->wow64Lock);
    }
  }
  if (!directRangeUnlocked && offloadPlanned) {
    const auto coreStart = std::chrono::steady_clock::now();
    const auto offloaded = dxmt9::d3d9::enqueueDirectManagedMutation(b);
    if (offloaded == dxmt9::d3d9::DirectMutationResult::RejectedPreEffect) {
      // Step-1 failure. Nothing rotated, nothing enqueued, and NO lock state
      // cleared on any layer — PE `lastLock*`, the wow64 shadow lock, and the
      // core `locked_` metadata are all still exactly as the app left them, so
      // the app may simply call Unlock again. `unlockPeBuffer`
      // (d3d9_pe_device_child_buffer.cpp) clears its own `D3D9PeBufferLockState`
      // only on SUCCEEDED(), so the PE layer stays consistent with this.
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    if (offloaded == dxmt9::d3d9::DirectMutationResult::Committed) {
      // Step 3 has published the task. Only now is it safe to clear lock state
      // on every layer.
      if (shadowActive) {
        clearShadowLockState(b->wow64Lock);
      }
      b->obj->finishDeferredUnlock();
      const auto coreNs =
          static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - coreStart)
                                         .count());
      if (traceBuffer) {
        bufferTraceLog(
            "buffer_trace unlock_deferred buffer=%p handle=0x%llx offset=%u actual_size=%u "
            "flags=0x%x",
            static_cast<void*>(b), static_cast<unsigned long long>(handle), b->lastLockOffset,
            b->lastLockSize, b->lastLockFlags);
      }
      if (!wasReadOnly) {
        b->written = true;
      }
      b->lastLockReadOnly = false;
      b->lastLockOffset = 0;
      b->lastLockSize = 0;
      b->lastLockFlags = 0;
      b->lastLockSucceeded = false;
      const auto elapsedNs =
          static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - start)
                                         .count());
      dxmt9::perf::countD3D9BufferUnlock(elapsedNs, writebackNs, coreNs, writebackBytes,
                                         !wasReadOnly, shadowActive);
      return dxmt9::core::D3D_OK;
    }
    // NotAdmitted is unreachable for a planned unlock (the transaction never
    // re-derives admission), but if it ever became reachable the synchronous
    // path below would run WITHOUT the pre-mutation drain the fence skipped.
    // Take the conservative global drain first so it cannot.
    if (shadowActive) {
      clearShadowLockState(b->wow64Lock);
    }
    if (!dxmt9::d3d9::drainDirectQueue(b->device, "dxmt9c_buffer_unlock_offload_fallback")) {
      return dxmt9::core::D3DERR_DEVICELOST;
    }
  }
  if (!directRangeUnlocked) {
    const auto coreStart = std::chrono::steady_clock::now();
    b->obj->unlock(!b->lastLockReadOnly);
    coreNs = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                            std::chrono::steady_clock::now() - coreStart)
                                            .count());
  }
  if (traceBuffer) {
    bufferTraceLog(
        "buffer_trace unlock buffer=%p handle=0x%llx offset=%u actual_size=%u flags=0x%x "
        "readonly=%u upload=%u",
        static_cast<void*>(b), static_cast<unsigned long long>(handle), b->lastLockOffset,
        b->lastLockSize, b->lastLockFlags, b->lastLockReadOnly ? 1u : 0u,
        b->lastLockReadOnly ? 0u : 1u);
  }
  if (!wasReadOnly) {
    b->written = true;
  }
  b->lastLockReadOnly = false;
  b->lastLockOffset = 0;
  b->lastLockSize = 0;
  b->lastLockFlags = 0;
  b->lastLockSucceeded = false;
  const auto elapsedNs = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start)
          .count());
  dxmt9::perf::countD3D9BufferUnlock(elapsedNs, writebackNs, coreNs, writebackBytes, !wasReadOnly,
                                     shadowActive);
  return dxmt9::core::D3D_OK;
}

namespace {

bool resolveBufferRangeUploadSpecs(D9CDevice* device, const D9CBufferRangeUpload* ranges,
                                   uint32_t rangeCount, uint32_t dataBytes, bool dataPtrPresent,
                                   std::span<void*> objectsSpan,
                                   std::span<dxmt9::core::BufferRangeUploadSpec> specsSpan,
                                   std::uint64_t& outTotalBytes) {
  const std::span<const D9CBufferRangeUpload> rangeSpan(ranges, rangeCount);
  if (!device->wireObjects.resolveBorrowedBatch(D9C_CHUNK_HANDLE_KIND_BUFFER, rangeSpan,
                                                objectsSpan)) {
    return false;
  }
  outTotalBytes = 0u;
  for (uint32_t i = 0u; i < rangeCount; ++i) {
    auto* buf = static_cast<D9CBuffer*>(objectsSpan[i]);
    if (!buf || !buf->obj) {
      return false;
    }
    const auto& r = ranges[i];
    const bool isDirectSlabSwitch =
        (r.flags & D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH) != 0u;
    if (isDirectSlabSwitch) {
      if (r.flags != D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH || r.size != 0u ||
          r.srcOffset >= D9C_BUFFER_DIRECT_RING_MAX_SLABS) {
        return false;
      }
    } else if ((r.flags & ~D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD) != 0u || r.srcOffset > dataBytes ||
               r.size > dataBytes - r.srcOffset || (r.size != 0u && !dataPtrPresent)) {
      return false;
    }
    specsSpan[i] = {
        .handleValue = buf->obj->handle().value,
        .dstOffset = r.dstOffset,
        .srcOffset = r.srcOffset,
        .size = r.size,
        .flags = r.flags,
    };
    outTotalBytes += r.size;
  }
  return true;
}

}  // namespace

namespace dxmt9::d3d9 {

bool prepareSharedUploadRingChunkBatchForIngress(
    D9CDevice* device, std::span<const SharedUploadChunkRecordInput> records,
    std::vector<dxmt9::direct_wire::DirectInStreamUpload>& outUploads,
    bool* outAnyZeroCopy) noexcept {
  if (outAnyZeroCopy) *outAnyZeroCopy = false;
  if (records.empty()) return true;
  if (!device || !device->sharedUploadRing || !device->sharedUploadRing->header ||
      !device->sharedUploadRing->data) {
    return false;
  }
  const auto& ring = device->sharedUploadRing;
  const auto upper = device->dev().upperDevice();
  if (!upper) return false;
  try {
    const std::size_t nRecs = records.size();
    std::size_t totalRanges = 0u;
    for (const auto& rec : records) {
      if (!rec.ranges || rec.rangeCount == 0u) return false;
      totalRanges += rec.rangeCount;
    }

    struct BatchIngressScratch {
      std::vector<void*> allObjects;
      std::vector<dxmt9::core::BufferRangeUploadSpec> allSpecs;
      std::vector<std::size_t> recOffsets;
      std::vector<dxmt9::core::BufferRangeUploadSpec> batchedCopySpecs;
      std::vector<std::uint32_t> copySpecOwnerRec;
      std::vector<dxmt9::direct_wire::DirectBufferUploadCopy> allCopies;
      std::vector<dxmt9::direct_wire::DirectBufferUploadOverride> allPoolOverrides;
    };
    thread_local BatchIngressScratch batchScratch;
    auto& allObjects = batchScratch.allObjects;
    auto& allSpecs = batchScratch.allSpecs;
    auto& recOffsets = batchScratch.recOffsets;
    auto& batchedCopySpecs = batchScratch.batchedCopySpecs;
    auto& copySpecOwnerRec = batchScratch.copySpecOwnerRec;
    auto& allCopies = batchScratch.allCopies;
    auto& allPoolOverrides = batchScratch.allPoolOverrides;
    allObjects.resize(totalRanges);
    allSpecs.resize(totalRanges);
    recOffsets.assign(nRecs, 0u);
    std::size_t cursor = 0u;
    for (std::size_t ri = 0u; ri < nRecs; ++ri) {
      recOffsets[ri] = cursor;
      std::uint64_t totalBytes = 0u;
      if (!resolveBufferRangeUploadSpecs(
              device, records[ri].ranges, records[ri].rangeCount, ring->capacity, true,
              std::span<void*>(allObjects.data() + cursor, records[ri].rangeCount),
              std::span<dxmt9::core::BufferRangeUploadSpec>(allSpecs.data() + cursor,
                                                            records[ri].rangeCount),
              totalBytes)) {
        return false;
      }
      cursor += records[ri].rangeCount;
    }

    const bool ringHwReady = ring->metalBufferHandle != 0u && ring->metalGpuAddress != 0u;
    batchedCopySpecs.clear();
    copySpecOwnerRec.clear();
    batchedCopySpecs.reserve(totalRanges);
    copySpecOwnerRec.reserve(totalRanges);

    const std::size_t baseOutIdx = outUploads.size();
    outUploads.resize(baseOutIdx + nRecs);
    bool anyZeroCopy = false;

    for (std::size_t ri = 0u; ri < nRecs; ++ri) {
      const auto& rec = records[ri];
      auto& up = outUploads[baseOutIdx + ri];
      up.recordIndex = rec.recordIndex;
      up.ringOwner = ring;
      up.ringHeader = ring->header;
      up.consumerTracker = &ring->consumerTracker;
      up.ringData = ring->data;
      up.ringCapacity = ring->capacity;
      up.advanceConsumerCursor = rec.newProducerCursor;
      const bool canZc = ringHwReady && !rec.zeroCopyEligible.empty() &&
                         rec.zeroCopyEligible.size() == rec.rangeCount;
      for (std::uint32_t i = 0u; i < rec.rangeCount; ++i) {
        const auto& s = allSpecs[recOffsets[ri] + i];
        const bool isDirectSlabSwitch =
            (s.flags & D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH) != 0u;
        if (isDirectSlabSwitch) {
          batchedCopySpecs.push_back(s);
          copySpecOwnerRec.push_back(static_cast<std::uint32_t>(ri));
          dxmt9::perf::countUmaRingBufZeroCopyHit();
          continue;
        }
        const bool isDiscard = (s.flags & D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD) != 0u;
        const std::uint8_t zcMode = canZc ? rec.zeroCopyEligible[i] : 0u;
        const bool isZeroCopyFull = zcMode == 1u && isDiscard && s.dstOffset == 0u && s.size > 0u;
        const bool isZeroCopySlice = zcMode == 2u && !isDiscard && s.size > 0u;
        if (isZeroCopyFull || isZeroCopySlice) {
          up.overrides.push_back(dxmt9::direct_wire::DirectBufferUploadOverride{
              .buffer = dxmt9::core::Handle{s.handleValue},
              .backingIdentity = ring->metalBufferHandle,
              .gpuAddress = ring->metalGpuAddress,
              .contentsAddress = static_cast<std::uint64_t>(
                  reinterpret_cast<std::uintptr_t>(ring->data + s.srcOffset)),
              .offset = static_cast<std::uint64_t>(ring->dataBaseOffset) + s.srcOffset,
              .dstOffset = s.dstOffset,
              .size = s.size,
              .sharedResidency = ring,
              .zeroCopyRing = true,
              .isSliceOverride = isZeroCopySlice,
              .isDiscard = isDiscard,
          });
          up.deferConsumerAdvanceToGpu = true;
          anyZeroCopy = true;
          dxmt9::perf::countUmaRingBufZeroCopyHit();
        } else {
          batchedCopySpecs.push_back(s);
          copySpecOwnerRec.push_back(static_cast<std::uint32_t>(ri));
          dxmt9::perf::countUmaRingBufCopyFallback();
        }
      }
    }

    if (!batchedCopySpecs.empty()) {
      allCopies.clear();
      allPoolOverrides.clear();
      std::uint64_t totalOffloadBytes = 0u;
      if (!upper->prepareOffloadedBufferDataRanges(batchedCopySpecs, ring->data, ring->capacity,
                                                   allCopies, totalOffloadBytes,
                                                   &allPoolOverrides)) {
        allCopies.clear();
        allPoolOverrides.clear();
        outUploads.resize(baseOutIdx);
        return false;
      }
      // Distribute copies and DISCARD overrides back to their originating upload records
      // in exact API order (1:1 with non-zero-size specs and DISCARD specs respectively).
      std::size_t copyIdx = 0u;
      std::size_t ovIdx = 0u;
      for (std::size_t si = 0u; si < batchedCopySpecs.size(); ++si) {
        const auto& s = batchedCopySpecs[si];
        auto& dstUp = outUploads[baseOutIdx + copySpecOwnerRec[si]];
        if ((s.flags & (D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD |
                        D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH)) != 0u &&
            ovIdx < allPoolOverrides.size() &&
            allPoolOverrides[ovIdx].buffer.value == s.handleValue) {
          dstUp.overrides.push_back(std::move(allPoolOverrides[ovIdx++]));
        }
        if (s.size > 0u && copyIdx < allCopies.size() &&
            allCopies[copyIdx].srcOffset == s.srcOffset && allCopies[copyIdx].size == s.size) {
          dstUp.totalBytes += allCopies[copyIdx].size;
          dstUp.copies.push_back(std::move(allCopies[copyIdx++]));
        }
      }
      while (ovIdx < allPoolOverrides.size()) {
        outUploads[baseOutIdx + copySpecOwnerRec.back()].overrides.push_back(
            std::move(allPoolOverrides[ovIdx++]));
      }
      while (copyIdx < allCopies.size()) {
        outUploads[baseOutIdx + copySpecOwnerRec.back()].totalBytes += allCopies[copyIdx].size;
        outUploads[baseOutIdx + copySpecOwnerRec.back()].copies.push_back(
            std::move(allCopies[copyIdx++]));
      }
      allCopies.clear();
      allPoolOverrides.clear();
    }

    if (outAnyZeroCopy) *outAnyZeroCopy = anyZeroCopy;
    return true;
  } catch (...) {
    return false;
  }
}

}  // namespace dxmt9::d3d9

extern "C" int32_t dxmt9c_device_upload_buffer_ranges(D9CDevice* device,
                                                      const D9CBufferRangeUpload* ranges,
                                                      uint32_t rangeCount, const void* data,
                                                      uint32_t dataBytes) {
  DXMT9_TERMINAL_OR_RETURN(device);
  if (!device) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  {
    const auto ingestHr = dxmt9::d3d9::ingestPendingSharedCommandSlots(device, true);
    if (ingestHr != dxmt9::core::D3D_OK) return ingestHr;
  }
  if (rangeCount == 0u) {
    return dxmt9::core::D3D_OK;
  }
  if (!ranges || (dataBytes != 0u && !data)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const auto upper = device->dev().upperDevice();
  if (!upper) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const bool perfEnabled = dxmt9::perf::enabled();
  const auto start =
      perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  constexpr std::size_t kStackCap = 64u;
  std::array<void*, kStackCap> stackObjects{};
  std::array<dxmt9::core::BufferRangeUploadSpec, kStackCap> stackSpecs{};
  std::vector<void*> heapObjects;
  std::vector<dxmt9::core::BufferRangeUploadSpec> heapSpecs;
  std::span<void*> objectsSpan;
  std::span<dxmt9::core::BufferRangeUploadSpec> specsSpan;
  if (rangeCount <= kStackCap) {
    objectsSpan = std::span<void*>(stackObjects.data(), rangeCount);
    specsSpan = std::span<dxmt9::core::BufferRangeUploadSpec>(stackSpecs.data(), rangeCount);
  } else {
    heapObjects.resize(rangeCount);
    heapSpecs.resize(rangeCount);
    objectsSpan = heapObjects;
    specsSpan = heapSpecs;
  }
  std::uint64_t totalBytes = 0u;
  if (!resolveBufferRangeUploadSpecs(device, ranges, rangeCount, dataBytes, data != nullptr,
                                     objectsSpan, specsSpan, totalBytes)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const auto* byteData = static_cast<const std::uint8_t*>(data);
  const std::span<const std::uint8_t> dataSpan(byteData,
                                               byteData ? static_cast<std::size_t>(dataBytes) : 0u);
  if (!upper->uploadBufferDataRanges(specsSpan, dataSpan)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (perfEnabled) {
    const auto elapsedNs =
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - start)
                                       .count());
    dxmt9::perf::countD3D9BufferUploadRange(elapsedNs, totalBytes, false);
  }
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_device_upload_shared_ring_ranges(D9CDevice* device,
                                                           const D9CBufferRangeUpload* ranges,
                                                           uint32_t rangeCount,
                                                           uint64_t newProducerCursor) {
  DXMT9_TERMINAL_OR_RETURN(device);
  if (!device || !device->sharedUploadRing || !device->sharedUploadRing->header ||
      !device->sharedUploadRing->data) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  {
    const auto ingestHr = dxmt9::d3d9::ingestPendingSharedCommandSlots(device, true);
    if (ingestHr != dxmt9::core::D3D_OK) return ingestHr;
  }
  const auto& ring = device->sharedUploadRing;
  const auto upper = device->dev().upperDevice();
  if (!upper) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  auto* encodeQueue = upper->directEncodeQueue();
  if (rangeCount == 0u) {
    if (newProducerCursor != dxmt9::d3d9::kSharedUploadNoAdvance) {
      if (encodeQueue && !encodeQueue->isStoppedOrFailStoppedFast()) {
        dxmt9::direct_wire::DirectBufferUploadTask task;
        task.ringOwner = ring;
        task.ringHeader = ring->header;
        task.consumerTracker = &ring->consumerTracker;
        task.ringData = ring->data;
        task.ringCapacity = ring->capacity;
        task.advanceConsumerCursor = newProducerCursor;
        if (!encodeQueue->enqueueBufferUpload(std::move(task), true)) {
          ring->consumerTracker.completeNonDeferredUpload(newProducerCursor, ring->header);
        }
      } else {
        ring->consumerTracker.completeNonDeferredUpload(newProducerCursor, ring->header);
      }
    }
    return dxmt9::core::D3D_OK;
  }
  if (!ranges) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const bool perfEnabled = dxmt9::perf::enabled();
  const auto start =
      perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  constexpr std::size_t kStackCap = 64u;
  std::array<void*, kStackCap> stackObjects{};
  std::array<dxmt9::core::BufferRangeUploadSpec, kStackCap> stackSpecs{};
  std::vector<void*> heapObjects;
  std::vector<dxmt9::core::BufferRangeUploadSpec> heapSpecs;
  std::span<void*> objectsSpan;
  std::span<dxmt9::core::BufferRangeUploadSpec> specsSpan;
  if (rangeCount <= kStackCap) {
    objectsSpan = std::span<void*>(stackObjects.data(), rangeCount);
    specsSpan = std::span<dxmt9::core::BufferRangeUploadSpec>(stackSpecs.data(), rangeCount);
  } else {
    heapObjects.resize(rangeCount);
    heapSpecs.resize(rangeCount);
    objectsSpan = heapObjects;
    specsSpan = heapSpecs;
  }
  std::uint64_t totalBytes = 0u;
  if (!resolveBufferRangeUploadSpecs(device, ranges, rangeCount, ring->capacity, true, objectsSpan,
                                     specsSpan, totalBytes)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  std::vector<dxmt9::direct_wire::DirectBufferUploadCopy> copies;
  std::uint64_t offloadBytes = 0u;
  if (!upper->prepareOffloadedBufferDataRanges(specsSpan, ring->data, ring->capacity, copies,
                                               offloadBytes)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  bool offloaded = false;
  if (encodeQueue && !encodeQueue->isStoppedOrFailStoppedFast()) {
    dxmt9::direct_wire::DirectBufferUploadTask task;
    task.ringOwner = ring;
    task.ringHeader = ring->header;
    task.consumerTracker = &ring->consumerTracker;
    task.ringData = ring->data;
    task.ringCapacity = ring->capacity;
    task.advanceConsumerCursor = newProducerCursor;
    task.copies = std::move(copies);
    task.totalBytes = offloadBytes;
    offloaded = encodeQueue->enqueueBufferUpload(std::move(task), true);
  }
  if (!offloaded) {
    for (const auto& c : copies) {
      if (c.size != 0u) {
        std::memcpy(c.dst, ring->data + c.srcOffset, c.size);
      }
    }
    if (newProducerCursor != dxmt9::d3d9::kSharedUploadNoAdvance) {
      ring->consumerTracker.completeNonDeferredUpload(newProducerCursor, ring->header);
    }
  }
  if (perfEnabled) {
    const auto elapsedNs =
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - start)
                                       .count());
    dxmt9::perf::countD3D9BufferUploadRange(elapsedNs, totalBytes, false);
  }
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_buffer_get_desc(D9CBuffer* b, D9CBufferDesc* out) {
  DXMT9_TERMINAL_OR_RETURN(b);
  if (!b || !out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  *out = b->desc;
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_buffer_try_enable_direct_ring(D9CBuffer* b,
                                                        D9CBufferDirectRingDesc* out) {
  DXMT9_TERMINAL_OR_RETURN(b);
  if (!b || !out || !b->obj || !b->device) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  *out = {};
  if (b->directRingSlabCount >= 2u) {
    for (std::uint32_t i = 0u; i < b->directRingSlabCount; ++i) {
      out->slabAddrs[i] = b->directRingSlabAddrs[i];
    }
    out->slabCount = b->directRingSlabCount;
    out->slabSize = b->directRingSlabSize;
    out->activeSlab = 0u;
    return dxmt9::core::D3D_OK;
  }
  const auto& desc = b->obj->desc();
  if (desc.pool != dxmt9::core::Pool::Default || (desc.usage & dxmt9::core::UsageDynamic) == 0u ||
      desc.size < 256u || desc.size > 4u * 1024u * 1024u) {
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  const auto upper = b->device->dev().upperDevice();
  if (!upper) {
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  // 16 KiB satisfies both Apple Silicon native 16 KiB and x86_64/Rosetta 4 KiB VM pages.
  constexpr std::size_t pageSize = 16384u;
  const std::uint32_t wantSlabs = (desc.size <= 256u * 1024u)   ? 16u
                                  : (desc.size <= 1024u * 1024u) ? 8u
                                                                 : 4u;
  const auto packedLayout =
      dxmt9::resources::computePackedDirectRingLayout(desc.size, wantSlabs);
  const std::size_t alignedSlabBytes =
      (static_cast<std::size_t>(desc.size) + pageSize - 1u) & ~(pageSize - 1u);
  const std::size_t totalVaBytes = packedLayout.packed
                                       ? static_cast<std::size_t>(packedLayout.totalBackingBytes)
                                       : (alignedSlabBytes * wantSlabs);
  auto& budget = directDynamicRingVaBudgetUsed();
  std::size_t prevUsed = budget.load(std::memory_order_relaxed);
  while (prevUsed + totalVaBytes <= kDirectDynamicRingVaBudgetMax) {
    if (budget.compare_exchange_weak(prevUsed, prevUsed + totalVaBytes, std::memory_order_acq_rel,
                                     std::memory_order_relaxed)) {
      break;
    }
  }
  if (prevUsed + totalVaBytes > kDirectDynamicRingVaBudgetMax) {
    upper->kickThrottleFlush();
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  if (prevUsed + totalVaBytes >= (kDirectDynamicRingVaBudgetMax * 3u) / 4u ||
      upper->shouldThrottleAllocations()) {
    upper->kickThrottleFlush();
  }
  std::array<void*, D9C_BUFFER_DIRECT_RING_MAX_SLABS> rawContents{};
  std::uint32_t slabCount = 0u;
  std::uint32_t slabSize = 0u;
  std::uint32_t activeSlab = 0u;
  if (!upper->enableDirectDynamicBufferRing(b->obj->handle(), wantSlabs, rawContents, slabCount,
                                            slabSize, activeSlab) ||
      slabCount < 2u || slabCount > D9C_BUFFER_DIRECT_RING_MAX_SLABS) {
    budget.fetch_sub(totalVaBytes, std::memory_order_relaxed);
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  const bool allow64BitDirectAddr =
      b->device->sharedUploadRing != nullptr &&
      !pointerFits32Bit(b->device->sharedUploadRing->header);
  std::array<Low4GBRemap, D9C_BUFFER_DIRECT_RING_MAX_SLABS> remaps{};
  std::array<std::uint64_t, D9C_BUFFER_DIRECT_RING_MAX_SLABS> addrs{};
  bool remapOk = true;
  if (packedLayout.packed) {
    const std::uint64_t baseRaw =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(rawContents[0]));
    std::uint64_t mappedBase = 0u;
    if (baseRaw != 0u && baseRaw < 0x100000000ull &&
        baseRaw + static_cast<std::uint64_t>(totalVaBytes) <= 0x100000000ull) {
      mappedBase = baseRaw;
    } else {
      remaps[0] = remapMemoryToLow4GB(rawContents[0], totalVaBytes);
      if (remaps[0]) {
        mappedBase = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(remaps[0].ptr));
      } else if (allow64BitDirectAddr && baseRaw != 0u) {
        mappedBase = baseRaw;
      } else {
        remapOk = false;
      }
    }
    if (remapOk) {
      for (std::uint32_t i = 0u; i < slabCount; ++i) {
        addrs[i] = mappedBase +
                   static_cast<std::uint64_t>(i) * static_cast<std::uint64_t>(packedLayout.subStride);
      }
    }
  } else {
    for (std::uint32_t i = 0u; i < slabCount; ++i) {
      const std::uint64_t rawAddr =
          static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(rawContents[i]));
      if (rawAddr != 0u && rawAddr < 0x100000000ull &&
          rawAddr + static_cast<std::uint64_t>(alignedSlabBytes) <= 0x100000000ull) {
        addrs[i] = static_cast<std::uint64_t>(rawAddr);
      } else {
        remaps[i] = remapMemoryToLow4GB(rawContents[i], alignedSlabBytes);
        if (remaps[i]) {
          addrs[i] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(remaps[i].ptr));
        } else if (allow64BitDirectAddr && rawAddr != 0u) {
          addrs[i] = rawAddr;
        } else {
          remapOk = false;
          break;
        }
      }
    }
  }
  if (!remapOk) {
    for (std::uint32_t i = 0u; i < slabCount; ++i) {
      if (remaps[i]) {
        unmapLow4GBRemap(remaps[i]);
      }
    }
    budget.fetch_sub(totalVaBytes, std::memory_order_relaxed);
    return dxmt9::core::D3DERR_NOTAVAILABLE;
  }
  b->directRingRemaps = remaps;
  b->directRingSlabAddrs = addrs;
  b->directRingSlabCount = slabCount;
  b->directRingSlabSize = slabSize;
  b->directRingReservedVaBytes = totalVaBytes;
  for (std::uint32_t i = 0u; i < slabCount; ++i) {
    out->slabAddrs[i] = addrs[i];
  }
  out->slabCount = slabCount;
  out->slabSize = slabSize;
  out->activeSlab = activeSlab;
  return dxmt9::core::D3D_OK;
}

extern "C" void dxmt9c_surface_addref(D9CSurface* s) {
  if (s) {
    s->refs.fetch_add(1);
  }
}

extern "C" uint32_t dxmt9c_surface_release(D9CSurface* s) {
  if (!s) {
    return 0;
  }
  const uint32_t refs = s->refs.fetch_sub(1) - 1;
  if (refs == 0) {
    releaseShadowLock(s->wow64Lock);
    if (s->ownerTex) {
      dxmt9c_texture_release(s->ownerTex);
    }
    delete s;
  }
  return refs;
}

extern "C" int32_t dxmt9c_surface_lock_rect(D9CSurface* s, D9CLockedRect* out, const D9CRect* r,
                                            uint32_t flags) {
  if (!dxmt9::d3d9::drainDirectQueueForSurfaceLock(s, flags)) {
    if (out) {
      out->pitch = 0;
      out->bits = nullptr;
    }
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  if (!out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (s && s->device) {
    const auto ingestHr = dxmt9::d3d9::ingestPendingSharedCommandSlots(s->device, true);
    if (ingestHr != dxmt9::core::D3D_OK) return ingestHr;
  }
  // A texture-level surface is an alternate interface to the same D3D9
  // subresource. Palettized textures keep the app-visible index/alpha bytes in
  // p8Levels while their core Surface is a derived A8R8G8B8 expansion, so the
  // generic surface lock below would expose the wrong texel size and backing.
  // Use the texture path as the single lock-state and pointer authority.
  if (s->ownerTex && s->ownerTex->palettized) {
    return dxmt9c_texture_lock_rect(s->ownerTex, s->ownerLevel, out, r, flags);
  }
  if (s->ownerTex) {
    if (s->ownerTex->isLevelLocked(s->ownerLevel)) {
      dxmt9DebugLog("surface_lock_rect rejected double-lock surface=%p ownerTexture=%p level=%u",
                    static_cast<void*>(s), static_cast<void*>(s->ownerTex), s->ownerLevel);
      out->pitch = 0;
      out->bits = nullptr;
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
  } else if (s->locked) {
    dxmt9DebugLog("surface_lock_rect rejected double-lock surface=%p", static_cast<void*>(s));
    out->pitch = 0;
    out->bits = nullptr;
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (r) {
    dxmt9DebugLog("surface_lock_rect begin surface=%p flags=0x%x rect=(%d,%d)-(%d,%d)",
                  static_cast<void*>(s), flags, r->left, r->top, r->right, r->bottom);
  } else {
    dxmt9DebugLog("surface_lock_rect begin surface=%p flags=0x%x rect=<full>",
                  static_cast<void*>(s), flags);
  }
  dxmt9::core::Rect rectStorage{};
  const dxmt9::core::Rect* rect = nullptr;
  if (r) {
    rectStorage = dxmt9::core::Rect{r->left, r->top, r->right, r->bottom};
    rect = &rectStorage;
  }
  if (s->ownerTex) {
    s->ownerTex->waitPendingSubresourceUpload(s->ownerLevel);
  }
  // state-churn-encode-append-decomposition.24/.26: attribute
  // dxmt9c_surface_lock_rect's 1.33 ms/call cost between the core lockRect
  // body and the 32-bit wow64 pointer-shadow block below (GT2 is a 32-bit
  // lane, so the shadow path is live there).
  if (requiresWow64PointerShadow()) {
    if (s->ownerTex && s->ownerTex->obj && !s->ownerTex->palettized) {
      tryPromoteTextureLevelLow4GBIfEligible(*s->ownerTex->obj, s->ownerLevel, flags);
    } else if (!s->ownerTex && s->obj) {
      tryPromoteStandaloneSurfaceLow4GBIfEligible(*s->obj, flags);
    }
  }
  const auto& preDesc = s->obj->desc();
  const bool isReadOnly = (flags & kD3DLockReadOnly) != 0u;
  const bool isDiscard = (flags & kD3DLockDiscard) != 0u;
  const bool deferredBacking =
      requiresWow64PointerShadow() && s->ownerTex != nullptr && !s->ownerTex->palettized &&
      !isReadOnly && r == nullptr && !s->ownerTex->sharedOpened &&
      !s->ownerTex->everAdmittedToDirectWire.load(std::memory_order_acquire) &&
      !preDesc.renderTarget && !preDesc.depthStencil &&
      (preDesc.usage & (dxmt9::core::UsageRenderTarget | dxmt9::core::UsageDepthStencil)) == 0u &&
      s->ownerLevel < 64u && (s->ownerTex->writtenLevelMask & (1ull << s->ownerLevel)) == 0ull &&
      !s->ownerTex->obj->isLevelLow4GBPromoted(s->ownerLevel) &&
      !s->ownerTex->obj->isLevelAllocated(s->ownerLevel);
  const bool perfEnabled = dxmt9::perf::enabled();
  const auto lockRectCoreStart =
      perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  auto lock = deferredBacking
                  ? s->ownerTex->obj->lockRectDeferredBacking(s->ownerLevel, lockFlagsToCore(flags))
                  : s->obj->lockRect(rect, lockFlagsToCore(flags));
  const auto lockRectCoreNs =
      perfEnabled
          ? static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - lockRectCoreStart)
                                           .count())
          : 0u;
  out->pitch = static_cast<int32_t>(lock.pitch);
  out->bits = lock.data;
  if ((!deferredBacking && !lock.data) || lock.pitch == 0) {
    dxmt9DebugLog("surface_lock_rect failed surface=%p pitch=%u bits=%p", static_cast<void*>(s),
                  lock.pitch, lock.data);
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  std::uint64_t lockRectShadowNs = 0;
  std::uint64_t lockRectBytes = 0;
  if (perfEnabled) {
    const auto& desc = s->obj->desc();
    const uint32_t reportedHeight = static_cast<uint32_t>(std::max<int32_t>(
        0, (r ? std::clamp(r->bottom, 0, static_cast<int32_t>(desc.height))
              : static_cast<int32_t>(desc.height)) -
               (r ? std::clamp(r->top, 0, static_cast<int32_t>(desc.height)) : 0)));
    lockRectBytes = static_cast<std::uint64_t>(std::abs(out->pitch)) *
                    static_cast<std::uint64_t>(reportedHeight);
  }
  if (deferredBacking ||
      (lock.data && requiresWow64PointerShadow() && !pointerFits32Bit(lock.data))) {
    const auto shadowStart =
        perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const auto& desc = s->obj->desc();
    const uint32_t nativePitch = static_cast<uint32_t>(std::abs(out->pitch));
    const uint32_t rectHeight = static_cast<uint32_t>(std::max<int32_t>(
        0, (r ? std::clamp(r->bottom, 0, static_cast<int32_t>(desc.height))
              : static_cast<int32_t>(desc.height)) -
               (r ? std::clamp(r->top, 0, static_cast<int32_t>(desc.height)) : 0)));
    uint32_t rowBytes = nativePitch;
    uint32_t rows = rectHeight;
    if (dxmt9::core::isCompressedFormat(desc.format)) {
      const auto footprint = lockFootprint(desc.format, desc.width, desc.height, r);
      rowBytes = footprint.rowBytes;
      rows = footprint.rows;
    }
    // See texture_lock_rect note: footprint.rows is the block-row count
    // and `nativePitch` is the native row stride; games may iterate by
    // texel row (or write a full base-level worth on tiny mips), so
    // size the shadow against rectHeight (or the base-level height
    // when the lock's pitch leaks the parent-level row stride).
    const uint32_t blockHeight = dxmt9::core::formatBlockHeight(desc.format);
    const uint32_t levelRowPitch = dxmt9::core::formatRowPitch(desc.format, desc.width);
    const uint32_t effectiveHeight =
        (rowBytes != 0 && nativePitch > levelRowPitch) ? desc.height : rectHeight;
    const size_t bytes = computeShadowBytesUpperBound(nativePitch, effectiveHeight, blockHeight);
    if (bytes != 0) {
      auto& shadow = s->ownerTex ? s->ownerTex->acquireWow64Lock(s->ownerLevel) : s->wow64Lock;
      if (!shadow.shadow || shadow.shadow.size < bytes) {
        const auto allocStart = perfEnabled ? std::chrono::steady_clock::now()
                                            : std::chrono::steady_clock::time_point{};
        releaseShadowLock(shadow);
        shadow.shadow = acquireLow4GB(bytes);
        if (perfEnabled) {
          dxmt9::perf::countSurfaceLockShadowAlloc(
              static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now() - allocStart)
                                             .count()),
              static_cast<std::uint64_t>(bytes));
        }
      }
      if (!shadow.shadow) {
        if (deferredBacking) {
          s->ownerTex->obj->unlockRectDeferred(s->ownerLevel);
        }
        out->bits = nullptr;
        return dxmt9::core::D3DERR_INVALIDCALL;
      }
      shadow.nativePtr = lock.data;
      shadow.nativePitch = nativePitch;
      shadow.rowBytes = rowBytes;
      shadow.rows = rows;
      shadow.active = true;
      shadow.readOnly = isReadOnly;
      shadow.deferredNativeBacking = deferredBacking;
      const bool unwrittenStaticLevel =
          deferredBacking ||
          (!isReadOnly && r == nullptr && !desc.renderTarget && !desc.depthStencil &&
           (s->ownerTex != nullptr
                ? (!s->ownerTex->sharedOpened &&
                   !s->ownerTex->everAdmittedToDirectWire.load(std::memory_order_acquire) &&
                   s->ownerLevel < 64u &&
                   (s->ownerTex->writtenLevelMask & (1ull << s->ownerLevel)) == 0ull)
                : (!s->written && !s->sharedOpened &&
                   !s->everAdmittedToDirectWire.load(std::memory_order_acquire))));
      if (!isReadOnly && isDiscard) {
        // Caller discards prior contents.
      } else if (unwrittenStaticLevel) {
        const bool skipZero = shadow.shadow.freshlyZeroed ||
                              (r == nullptr && dxmt9::core::isCompressedFormat(desc.format));
        shadow.shadow.freshlyZeroed = false;
        if (!skipZero) {
          const size_t fillBytes =
              static_cast<size_t>(shadow.nativePitch) * static_cast<size_t>(shadow.rows);
          if (fillBytes != 0) {
            std::memset(shadow.shadow.ptr, 0, fillBytes);
          }
        }
      } else {
        shadow.shadow.freshlyZeroed = false;
        const auto copyStart = perfEnabled ? std::chrono::steady_clock::now()
                                           : std::chrono::steady_clock::time_point{};
        copyNativeToShadow(shadow);
        if (perfEnabled) {
          dxmt9::perf::countSurfaceLockShadowCopy(
              static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now() - copyStart)
                                             .count()),
              static_cast<std::uint64_t>(shadow.rowBytes) * shadow.rows);
        }
      }
      out->bits = shadow.shadow.ptr;
      dxmt9DebugLog(
          "surface_lock_rect shadow surface=%p native=%p shadow=%p pitch=%u rowBytes=%u rows=%u "
          "bytes=%zu",
          static_cast<void*>(s), lock.data, out->bits, nativePitch, rowBytes, rows, bytes);
    }
    if (perfEnabled) {
      lockRectShadowNs =
          static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - shadowStart)
                                         .count());
    }
  }
  if (perfEnabled) {
    dxmt9::perf::countD3D9SurfaceLockRect(lockRectCoreNs, lockRectShadowNs, lockRectBytes,
                                          (flags & kD3DLockDiscard) != 0);
  }
  if (s->ownerTex) {
    s->ownerTex->markLevelLocked(s->ownerLevel, (flags & kD3DLockReadOnly) != 0u);
  } else {
    s->locked = true;
    s->readOnlyLocked = (flags & kD3DLockReadOnly) != 0u;
  }
  dxmt9DebugLog("surface_lock_rect ok surface=%p pitch=%d bits=%p", static_cast<void*>(s),
                out->pitch, out->bits);
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_surface_unlock_rect(D9CSurface* s) {
  if (!dxmt9::d3d9::drainDirectQueueForSurfaceUnlock(s)) {
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  if (s && s->device) {
    const auto ingestHr = dxmt9::d3d9::ingestPendingSharedCommandSlots(s->device, true);
    if (ingestHr != dxmt9::core::D3D_OK) return ingestHr;
  }
  // The matching texture unlock clears lockedLevels and refreshes the derived
  // expansion from the index shadow through the texture's current palette.
  if (s->ownerTex && s->ownerTex->palettized) {
    return dxmt9c_texture_unlock_rect(s->ownerTex, s->ownerLevel);
  }
  bool ownerReadOnly = false;
  if (s->ownerTex) {
    if (!s->ownerTex->clearLevelLocked(s->ownerLevel, &ownerReadOnly)) {
      dxmt9DebugLog("surface_unlock_rect rejected not-locked surface=%p ownerTexture=%p level=%u",
                    static_cast<void*>(s), static_cast<void*>(s->ownerTex), s->ownerLevel);
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
  } else if (!s->locked) {
    dxmt9DebugLog("surface_unlock_rect rejected not-locked surface=%p", static_cast<void*>(s));
    return dxmt9::core::D3DERR_INVALIDCALL;
  } else {
    s->locked = false;
  }
  const bool isReadOnly = s->ownerTex ? ownerReadOnly : std::exchange(s->readOnlyLocked, false);

  if (!isReadOnly && s->ownerTex && !s->ownerTex->palettized) {
    const bool isDynamic = (s->ownerTex->obj->desc().usage & dxmt9::core::UsageDynamic) != 0u;
    if (tryEnqueueOffloadedTextureUnlock(s->ownerTex, s->ownerLevel,
                                         s->ownerTex->findWow64Lock(s->ownerLevel), isDynamic)) {
      dxmt9DebugLog("surface_unlock_rect offloaded surface=%p level=%u", static_cast<void*>(s),
                    s->ownerLevel);
      return dxmt9::core::D3D_OK;
    }
  }

  auto* shadow = s->ownerTex ? s->ownerTex->findWow64Lock(s->ownerLevel) : &s->wow64Lock;
  if (shadow && shadow->active) {
    const size_t bytes =
        static_cast<size_t>(shadow->nativePitch) * static_cast<size_t>(shadow->rows);
    if (bytes != 0 && !isReadOnly && !shadow->readOnly) {
      if (shadow->deferredNativeBacking && s->ownerTex) {
        shadow->nativePtr = s->ownerTex->obj->ensureAndGetLevelData(s->ownerLevel);
        shadow->deferredNativeBacking = false;
      }
      copyShadowToNative(*shadow);
      dxmt9DebugLog(
          "surface_unlock_rect shadow surface=%p native=%p shadow=%p rowBytes=%u rows=%u bytes=%zu",
          static_cast<void*>(s), shadow->nativePtr, shadow->shadow.ptr, shadow->rowBytes,
          shadow->rows, bytes);
    }
    shadow->active = false;
    shadow->readOnly = false;
    shadow->deferredNativeBacking = false;
    const bool isDynamic = s->ownerTex
                               ? (s->ownerTex->obj->desc().usage & dxmt9::core::UsageDynamic) != 0u
                               : (s->obj->desc().usage & dxmt9::core::UsageDynamic) != 0u;
    if (!isDynamic) {
      releaseShadowLock(*shadow);
      if (s->ownerTex) {
        s->ownerTex->eraseWow64Lock(s->ownerLevel);
      }
    }
  }
  dxmt9DebugLog("surface_unlock_rect surface=%p readonly=%u", static_cast<void*>(s),
                isReadOnly ? 1u : 0u);
  if (isReadOnly) {
    s->obj->unlockRectReadOnly();
  } else {
    s->obj->unlockRect();
    if (s->ownerTex && s->ownerLevel < 64u) {
      s->ownerTex->writtenLevelMask |= (1ull << s->ownerLevel);
    } else if (!s->ownerTex) {
      s->written = true;
    }
  }
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_surface_get_desc(D9CSurface* s, D9CSurfaceDesc* out) {
  DXMT9_TERMINAL_OR_RETURN(s);
  if (!out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (s && s->device) {
    const auto ingestHr = dxmt9::d3d9::ingestPendingSharedCommandSlots(s->device, true);
    if (ingestHr != dxmt9::core::D3D_OK) return ingestHr;
  }
  auto& desc = s->obj->desc();
  std::memset(out, 0, sizeof(*out));
  out->format =
      s->ownerTex && s->ownerTex->palettized ? s->ownerTex->d3dFormat : fmtToD3D(desc.format);
  out->resourceType = 1;
  out->usage = usageToD3D(desc.usage);
  if (desc.renderTarget) {
    out->usage |= 0x00000001u;
  }
  if (desc.depthStencil) {
    out->usage |= 0x00000002u;
  }
  out->pool = poolToD3D(desc.pool);
  out->multiSampleType = msTypeToD3D(desc.multiSampleType);
  out->multiSampleQuality = desc.multiSampleType == dxmt9::core::MultiSampleType::None ? 0u : 1u;
  out->width = desc.width;
  out->height = desc.height;
  out->depth = 1;
  return dxmt9::core::D3D_OK;
}
