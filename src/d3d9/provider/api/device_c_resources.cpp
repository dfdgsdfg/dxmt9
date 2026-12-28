#include "provider/ingress/device_c_provider.hpp"
#include "provider/ingress/device_c_direct_queue.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "dxmt9/core_low4gb_backing.hpp"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "metal/runtime/dxmt9_device.hpp"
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

#include "provider/api/device_c_resources_internal.hpp"

using namespace dxmt9::d3d9::devicec;

namespace dxmt9::d3d9::devicec::resources_detail {
namespace {

constexpr uint64_t kDxmtSharedHandlePrefix = 0xd9000000ull;
constexpr uint64_t kDxmtIoSurfaceHandlePrefix = 0xd8000000ull;
constexpr uint64_t kDxmtSharedHandleMask = 0xff000000ull;
std::atomic<uint32_t> nextSharedHandle{1u};

}  // namespace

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
  lock.shadowOffset = 0;
}

uint32_t lockFlagsToCore(uint32_t flags) {
  return dxmt9::d3d9::d3d9LockFlagsToCoreMask(
      flags, dxmt9::core::UsageDiscard, dxmt9::core::UsageNoOverwrite, dxmt9::core::UsageReadOnly);
}

std::mutex& sharedResourceMutex() {
  static std::mutex mutex;
  return mutex;
}

std::unordered_map<uint64_t, SharedTextureEntry>& sharedTextures() {
  static std::unordered_map<uint64_t, SharedTextureEntry> map;
  return map;
}

std::unordered_map<uint64_t, SharedBufferEntry>& sharedBuffers() {
  static std::unordered_map<uint64_t, SharedBufferEntry> map;
  return map;
}

std::unordered_map<uint64_t, SharedSurfaceEntry>& sharedSurfaces() {
  static std::unordered_map<uint64_t, SharedSurfaceEntry> map;
  return map;
}

bool isDxmtSharedHandle(uint64_t handle) {
  return handle <= 0xffffffffull && (handle & kDxmtSharedHandleMask) == kDxmtSharedHandlePrefix;
}

bool isDxmtIoSurfaceSharedHandle(uint64_t handle) {
  return handle <= 0xffffffffull &&
         (handle & kDxmtSharedHandleMask) == kDxmtIoSurfaceHandlePrefix &&
         (handle & 0x00ffffffull) != 0u;
}

uint64_t encodeIoSurfaceSharedHandle(uint32_t ioSurfaceId) {
  if (ioSurfaceId == 0u || ioSurfaceId > 0x00ffffffu) {
    return 0u;
  }
  return kDxmtIoSurfaceHandlePrefix | static_cast<uint64_t>(ioSurfaceId);
}

uint32_t decodeIoSurfaceSharedHandle(uint64_t handle) {
  return isDxmtIoSurfaceSharedHandle(handle) ? static_cast<uint32_t>(handle & 0x00ffffffull) : 0u;
}

uint64_t allocateSharedHandleLocked() {
  for (;;) {
    const uint64_t sequence =
        nextSharedHandle.fetch_add(1u, std::memory_order_relaxed) & 0x00ffffffu;
    const uint64_t handle = kDxmtSharedHandlePrefix | (sequence == 0u ? 1u : sequence);
    if (!sharedTextures().contains(handle) && !sharedBuffers().contains(handle) &&
        !sharedSurfaces().contains(handle)) {
      return handle;
    }
  }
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
  const bool isA8P8 = (texture->d3dFormat == kD3DFmtA8P8);
  for (uint32_t z = 0; z < depth; ++z) {
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const size_t sourceOffset = static_cast<size_t>(z) * sourceSlicePitch +
                                    (static_cast<size_t>(y) * width + x) * texelBytes;
        const uint8_t index = indices[sourceOffset];
        const uint32_t color = texture->p8Palette[index];
        const uint32_t bgra = isA8P8 ? ((color & 0x00ffffffu) |
                                        (static_cast<uint32_t>(indices[sourceOffset + 1u]) << 24u))
                                     : color;
        auto* pixel = dst + static_cast<size_t>(z) * destSlicePitch +
                      static_cast<size_t>(y) * lock.pitch + static_cast<size_t>(x) * 4u;
        std::memcpy(pixel, &bgra, sizeof(bgra));
      }
    }
  }
  texture->obj->unlockRect(subresource);
  if (texture->device &&
      (desc.pool == dxmt9::core::Pool::SystemMem || desc.pool == dxmt9::core::Pool::Managed)) {
    if (const auto upper = texture->device->dev().upperDevice()) {
      const uint32_t slice =
          desc.type == dxmt9::core::TextureType::Cube ? subresource / mipLevels : 0u;
      upper->addTextureDirtyBox(texture->obj->handle(), slice, level, false, 0u, 0u, 0u, width,
                                height, depth);
    }
  }
}

}  // namespace dxmt9::d3d9::devicec::resources_detail

using resources_detail::expandP8SubresourceToBackend;
using resources_detail::mipDimension;
using resources_detail::palettizedSubresourceBytes;
using resources_detail::palettizedTexelBytes;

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
