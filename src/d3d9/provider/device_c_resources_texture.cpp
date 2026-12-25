#include "device_c_provider.hpp"
#include "device_c_direct_queue.hpp"
#include "device_c_direct_wire_ingress.hpp"
#include "dxmt9/core_low4gb_backing.hpp"
#include "wire/generated/d3d9_resource_copy_tables.generated.hpp"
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

#include "device_c_resources_internal.hpp"

using namespace dxmt9::d3d9::devicec;

using resources_detail::allocateSharedHandleLocked;
using resources_detail::clearShadowLockState;
using resources_detail::decodeIoSurfaceSharedHandle;
using resources_detail::encodeIoSurfaceSharedHandle;
using resources_detail::expandP8SubresourceToBackend;
using resources_detail::initPalettizedTexture;
using resources_detail::isDxmtIoSurfaceSharedHandle;
using resources_detail::isDxmtSharedHandle;
using resources_detail::isPalettizedD3DFormat;
using resources_detail::kD3DFmtA8P8;
using resources_detail::kD3DFmtA8R8G8B8;
using resources_detail::kD3DFmtP8;
using resources_detail::kD3DLockDiscard;
using resources_detail::kD3DLockNoOverwrite;
using resources_detail::kD3DLockReadOnly;
using resources_detail::kD3DUsageAutoGenMipmap;
using resources_detail::lockFlagsToCore;
using resources_detail::mipDimension;
using resources_detail::palettizedTexelBytes;
using resources_detail::SharedBufferEntry;
using resources_detail::sharedBuffers;
using resources_detail::SharedBufferSignature;
using resources_detail::sharedResourceMutex;
using resources_detail::SharedSurfaceEntry;
using resources_detail::sharedSurfaces;
using resources_detail::SharedSurfaceSignature;
using resources_detail::SharedTextureEntry;
using resources_detail::sharedTextures;
using resources_detail::SharedTextureSignature;

namespace {

struct LockFootprint {
  uint32_t rowBytes = 0;
  uint32_t rows = 0;
};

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

uint32_t resolveMipLevelCount(uint32_t levels, uint32_t usage, uint32_t width, uint32_t height,
                              uint32_t depth) {
  return dxmt9::d3d9::generated::seedTextureLevelCount(levels, usage, width, height, depth);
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
  const size_t shadowSlicePitch =
      static_cast<size_t>(rowPitch) *
      static_cast<size_t>(dxmt9::core::formatRowCount(desc.format, levelHeight));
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

bool shadowDiffersFromNative(const ShadowLock& shadow) {
  if (!shadow.active || !shadow.nativePtr || !shadow.shadow.ptr) {
    return false;
  }
  const auto* native = static_cast<const uint8_t*>(shadow.nativePtr);
  const auto* shadowPtr = static_cast<const uint8_t*>(shadow.shadow.ptr);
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
      return sliceBytes != 0u && std::memcmp(native, shadowPtr, sliceBytes * slices) != 0;
    }
    for (uint32_t slice = 0; slice < slices; ++slice) {
      if (sliceBytes != 0u &&
          std::memcmp(native + static_cast<size_t>(slice) * nativeSlicePitch,
                      shadowPtr + static_cast<size_t>(slice) * shadowSlicePitch, sliceBytes) != 0) {
        return true;
      }
    }
    return false;
  }
  for (uint32_t slice = 0; slice < slices; ++slice) {
    for (uint32_t row = 0; row < shadow.rows; ++row) {
      if (shadow.rowBytes != 0u &&
          std::memcmp(native + static_cast<size_t>(slice) * nativeSlicePitch +
                          static_cast<size_t>(row) * shadow.nativePitch,
                      shadowPtr + static_cast<size_t>(slice) * shadowSlicePitch +
                          static_cast<size_t>(row) * shadow.nativePitch,
                      shadow.rowBytes) != 0) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

extern "C" D9CTexture* dxmt9c_device_create_texture_shared(D9CDevice* d, uint32_t w, uint32_t h,
                                                           uint32_t levels, uint32_t usage,
                                                           uint32_t fmt, uint32_t pool,
                                                           uint64_t* sharedHandle,
                                                           D9CWireObjectIdentity* outIdentity) {
  if (sharedHandle && *sharedHandle != 0u) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_texture_shared");
  } else {
    if (dxmt9::d3d9::directQueueTerminal(d)) {
      dxmt9::util::logf(dxmt9::util::LogLevel::Error, "dxmt9-provider",
                        "dxmt9c_device_create_texture_shared rejected: directQueueTerminal=1 "
                        "size=%ux%u fmt=%u pool=%u",
                        w, h, fmt, pool);
      return nullptr;
    }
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
  if ((desc.usage & dxmt9::core::UsageRenderTarget) != 0u) {
    const auto* fmtInfo = dxmt9::core::findFormatInfo(desc.format);
    if (!fmtInfo || !fmtInfo->renderTarget || fmtInfo->depthStencil || fmtInfo->compressed) {
      dxmt9DebugLog("device_create_texture rejected non-RT format=%u(%s)", fmt,
                    dxmt9::core::formatName(desc.format).c_str());
      return nullptr;
    }
  }
  const SharedTextureSignature sharedSignature{w,     h,   1u,   desc.levels,
                                               usage, fmt, pool, static_cast<uint32_t>(desc.type)};
  if (invalidCompressedTextureDimensions(desc.format, desc.width, desc.height)) {
    dxmt9DebugLog("device_create_texture rejected compressed alignment size=%ux%u fmt=%u(%s)", w, h,
                  fmt, dxmt9::core::formatName(desc.format).c_str());
    return nullptr;
  }
  std::shared_ptr<dxmt9::core::Texture> sharedSource;
  uint32_t crossProcessIoSurfaceId = 0u;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const auto entry = sharedTextures().find(*sharedHandle);
    if (entry != sharedTextures().end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtIoSurfaceSharedHandle(*sharedHandle)) {
      crossProcessIoSurfaceId = decodeIoSurfaceSharedHandle(*sharedHandle);
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto tex = sharedSource
                 ? d->dev().openSharedTexture(sharedSource)
                 : (crossProcessIoSurfaceId != 0u
                        ? d->dev().openSharedTextureByIoSurfaceId(desc, crossProcessIoSurfaceId)
                        : d->dev().createTexture(desc));
  if (!tex) {
    dxmt9DebugLog("device_create_texture failed device=%p", static_cast<void*>(d));
    return nullptr;
  }
  dxmt9DebugLog("device_create_texture ok texture=%p levels=%u", static_cast<void*>(tex.get()),
                tex->levelCount());
  auto* out = new D9CTexture{tex, d};
  out->d3dFormat = fmt;
  out->sharedOpened = static_cast<bool>(sharedSource) || (crossProcessIoSurfaceId != 0u);
  initPalettizedTexture(out, fmt);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const uint32_t ioSurfaceId = d->dev().exportSharedTextureIoSurfaceId(tex);
    const uint64_t encodedIo = encodeIoSurfaceSharedHandle(ioSurfaceId);
    const uint64_t handle = (encodedIo != 0u) ? encodedIo : allocateSharedHandleLocked();
    sharedTextures().insert_or_assign(handle, SharedTextureEntry{sharedSignature, tex});
    *sharedHandle = handle;
  }
  if (outIdentity) *outIdentity = out->wireIdentity;
  return out;
}

extern "C" D9CTexture* dxmt9c_device_create_texture_shared_mach(
    D9CDevice* d, uint32_t w, uint32_t h, uint32_t levels, uint32_t usage, uint32_t fmt,
    uint32_t pool, D9CSharedMachHandle* machHandle, D9CWireObjectIdentity* outIdentity) {
  if (!d || !machHandle) {
    return nullptr;
  }
  const bool isImport = (machHandle->flags & 1u) != 0u;
  if (isImport) {
    DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_create_texture_shared_mach");
  } else {
    DXMT9_TERMINAL_OR_RETURN(d);
  }
  dxmt9::core::TextureDesc desc;
  desc.width = w;
  desc.height = h;
  desc.levels = resolveMipLevelCount(levels, usage, w, h, 1u);
  desc.format = fmtFromD3D(isPalettizedD3DFormat(fmt) ? kD3DFmtA8R8G8B8 : fmt);
  desc.pool = poolFromD3D(pool);
  desc.usage = usageFromD3D(usage);
  desc.type = dxmt9::core::TextureType::TwoD;
  desc.shared = true;
  if (invalidCompressedTextureDimensions(desc.format, desc.width, desc.height)) {
    return nullptr;
  }
  std::shared_ptr<dxmt9::core::Texture> tex;
  if (isImport) {
    machHandle->machPortName[sizeof(machHandle->machPortName) - 1u] = '\0';
    tex = d->dev().openSharedTextureByMachPortName(desc, machHandle->machPortName);
  } else {
    std::memset(machHandle->machPortName, 0, sizeof(machHandle->machPortName));
    tex = d->dev().createSharedMachTexture(desc, machHandle->machPortName);
  }
  if (!tex) {
    return nullptr;
  }
  auto* out = new D9CTexture{tex, d};
  out->d3dFormat = fmt;
  out->sharedOpened = isImport;
  initPalettizedTexture(out, fmt);
  if (outIdentity) *outIdentity = out->wireIdentity;
  return out;
}

extern "C" D9CTexture* dxmt9c_device_create_cube_texture_shared(
    D9CDevice* d, uint32_t size, uint32_t levels, uint32_t usage, uint32_t fmt, uint32_t pool,
    uint64_t* sharedHandle, D9CWireObjectIdentity* outIdentity) {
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
  // A30: D3D9 cube textures cannot use depth/stencil pixel formats.
  if (const auto* fmtInfo = dxmt9::core::findFormatInfo(desc.format);
      !fmtInfo || fmtInfo->depthStencil) {
    return nullptr;
  }
  std::shared_ptr<dxmt9::core::Texture> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const auto entry = sharedTextures().find(*sharedHandle);
    if (entry != sharedTextures().end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto tex = sharedSource ? d->dev().openSharedTexture(sharedSource) : d->dev().createTexture(desc);
  if (!tex) {
    return nullptr;
  }
  auto* out = new D9CTexture{tex, d};
  out->d3dFormat = fmt;
  out->sharedOpened = static_cast<bool>(sharedSource);
  initPalettizedTexture(out, fmt);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const uint64_t handle = allocateSharedHandleLocked();
    sharedTextures().emplace(handle, SharedTextureEntry{sharedSignature, tex});
    *sharedHandle = handle;
  }
  if (outIdentity) *outIdentity = out->wireIdentity;
  return out;
}

extern "C" D9CTexture* dxmt9c_device_create_volume_texture_shared(
    D9CDevice* d, uint32_t w, uint32_t h, uint32_t depth, uint32_t levels, uint32_t usage,
    uint32_t fmt, uint32_t pool, uint64_t* sharedHandle, D9CWireObjectIdentity* outIdentity) {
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
  // A30: Metal 3D textures cannot use depth/stencil pixel formats.
  if (const auto* fmtInfo = dxmt9::core::findFormatInfo(desc.format);
      !fmtInfo || fmtInfo->depthStencil) {
    return nullptr;
  }
  std::shared_ptr<dxmt9::core::Texture> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const auto entry = sharedTextures().find(*sharedHandle);
    if (entry != sharedTextures().end()) {
      if (entry->second.signature != sharedSignature) {
        return nullptr;
      }
      sharedSource = entry->second.resource;
    } else if (isDxmtSharedHandle(*sharedHandle)) {
      return nullptr;
    }
  }
  auto tex = sharedSource ? d->dev().openSharedTexture(sharedSource) : d->dev().createTexture(desc);
  if (!tex) {
    return nullptr;
  }
  auto* out = new D9CTexture{tex, d};
  out->d3dFormat = fmt;
  out->sharedOpened = static_cast<bool>(sharedSource);
  initPalettizedTexture(out, fmt);
  if (sharedHandle && *sharedHandle == 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const uint64_t handle = allocateSharedHandleLocked();
    sharedTextures().emplace(handle, SharedTextureEntry{sharedSignature, tex});
    *sharedHandle = handle;
  }
  if (outIdentity) *outIdentity = out->wireIdentity;
  return out;
}

extern "C" D9CSurface* dxmt9c_device_create_render_target(D9CDevice* d, uint32_t w, uint32_t h,
                                                          uint32_t fmt, uint32_t msType,
                                                          uint32_t msQuality, uint32_t lockable,
                                                          uint64_t* sharedHandle,
                                                          D9CWireObjectIdentity* outIdentity) {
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
  {
    const auto* fmtInfo = dxmt9::core::findFormatInfo(desc.format);
    if (!fmtInfo || !fmtInfo->renderTarget || fmtInfo->depthStencil || fmtInfo->compressed) {
      return nullptr;
    }
  }
  const SharedSurfaceSignature sharedSignature{w, h, fmt, msType, msQuality, lockable, 0u, 1u};
  std::shared_ptr<dxmt9::core::Surface> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const auto entry = sharedSurfaces().find(*sharedHandle);
    if (entry != sharedSurfaces().end()) {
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
    std::lock_guard lock(sharedResourceMutex());
    const uint64_t handle = allocateSharedHandleLocked();
    sharedSurfaces().emplace(handle, SharedSurfaceEntry{sharedSignature, surf});
    *sharedHandle = handle;
  }
  if (outIdentity) *outIdentity = out->wireIdentity;
  return out;
}

extern "C" D9CSurface* dxmt9c_device_create_depth_stencil(D9CDevice* d, uint32_t w, uint32_t h,
                                                          uint32_t fmt, uint32_t msType,
                                                          uint32_t msQuality, uint32_t discard,
                                                          uint64_t* sharedHandle,
                                                          D9CWireObjectIdentity* outIdentity) {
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
    std::lock_guard lock(sharedResourceMutex());
    const auto entry = sharedSurfaces().find(*sharedHandle);
    if (entry != sharedSurfaces().end()) {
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
    std::lock_guard lock(sharedResourceMutex());
    const uint64_t handle = allocateSharedHandleLocked();
    sharedSurfaces().emplace(handle, SharedSurfaceEntry{sharedSignature, surf});
    *sharedHandle = handle;
  }
  if (outIdentity) *outIdentity = out->wireIdentity;
  return out;
}

extern "C" D9CSurface* dxmt9c_device_create_offscreen_surface(D9CDevice* d, uint32_t w, uint32_t h,
                                                              uint32_t fmt, uint32_t pool,
                                                              uint64_t* sharedHandle,
                                                              D9CWireObjectIdentity* outIdentity) {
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
  desc.lockable = true;
  desc.shared = sharedHandle != nullptr;
  const SharedSurfaceSignature sharedSignature{w, h, fmt, 0u, 0u, 0u, pool, 3u};
  std::shared_ptr<dxmt9::core::Surface> sharedSource;
  if (sharedHandle && *sharedHandle != 0u) {
    std::lock_guard lock(sharedResourceMutex());
    const auto entry = sharedSurfaces().find(*sharedHandle);
    if (entry != sharedSurfaces().end()) {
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
    std::lock_guard lock(sharedResourceMutex());
    const uint64_t handle = allocateSharedHandleLocked();
    sharedSurfaces().emplace(handle, SharedSurfaceEntry{sharedSignature, surf});
    *sharedHandle = handle;
  }
  if (outIdentity) *outIdentity = out->wireIdentity;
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
    state->hasShadow = false;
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
      if (ok) {
        releaseLow4GB(state->shadow.shadow);
        state->shadow.shadow = {};
        state->shadow.deferredNativeBacking = false;
        state->hasShadow = false;
        state->markCompletedOnce();
        return true;
      }
      // C29: preserve the written bytes on native backing when inline encoding
      // fails (fail-stop) so fail-stop recovery can re-upload the level cleanly.
      state->shadow.nativePtr = state->texture->ensureAndGetLevelData(state->subresource);
      state->shadow.deferredNativeBacking = false;
      if (state->shadow.nativePtr) {
        copyShadowToNative(state->shadow);
      }
      releaseLow4GB(state->shadow.shadow);
      state->shadow.shadow = {};
      state->hasShadow = false;
      state->markCompletedOnce();
      return false;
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
    state->hasShadow = false;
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
    tex->writtenLevelMask.fetch_or(1ull << level, std::memory_order_release);
  }
  sync->markPending(level);

  dxmt9::direct_wire::DirectTextureUploadTask task;
  task.applyFn = &executeTextureUploadTask;
  task.recoverOnFailStopFn = &executeTextureUploadTask;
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
    flags = dxmt9::d3d9::normalizeD3d9LockFlags(flags);
    const bool isReadOnly = (flags & kD3DLockReadOnly) != 0u;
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
    const size_t totalBytes = static_cast<size_t>(width) * height * depth * texelBytes;
    if (t->p8Levels[level].size() < totalBytes) {
      t->p8Levels[level].assign(totalBytes, 0);
    }
    const uint32_t rowPitch = width * texelBytes;
    const size_t byteOffset =
        static_cast<size_t>(top) * rowPitch + static_cast<size_t>(left) * texelBytes;
    uint8_t* nativeBase = t->p8Levels[level].data();
    out->pitch = static_cast<int32_t>(rowPitch);
    // A39: WoW64/x86 callers encode the returned pointer as 32-bit; route
    // palettized locks through a low-4GB shadow when p8Levels sits above 4 GiB.
    if (requiresWow64PointerShadow() && !pointerRangeFits32Bit(nativeBase, totalBytes)) {
      auto& shadow = t->acquireWow64Lock(level);
      const size_t allocBytes = std::max<size_t>(totalBytes, 64u);
      if (!shadow.shadow || shadow.shadow.size < allocBytes) {
        releaseShadowLock(shadow);
        shadow.shadow = acquireLow4GB(allocBytes);
      }
      if (!shadow.shadow) {
        out->pitch = 0;
        out->bits = nullptr;
        return dxmt9::core::D3DERR_INVALIDCALL;
      }
      shadow.nativePtr = nativeBase;
      shadow.nativePitch = rowPitch;
      shadow.rowBytes = rowPitch;
      shadow.rows = height;
      shadow.slices = depth;
      shadow.nativeSlicePitch = static_cast<size_t>(rowPitch) * height;
      shadow.shadowSlicePitch = shadow.nativeSlicePitch;
      shadow.active = true;
      shadow.readOnly = isReadOnly;
      shadow.deferredNativeBacking = false;
      shadow.shadowOffset = 0u;
      if (totalBytes != 0u) {
        std::memcpy(shadow.shadow.ptr, nativeBase, totalBytes);
      }
      out->bits = static_cast<uint8_t*>(shadow.shadow.ptr) + byteOffset;
    } else {
      out->bits = nativeBase + byteOffset;
    }
    if ((flags & (kD3DLockReadOnly | dxmt9::d3d9::kD3DLockNoDirtyUpdate)) == 0u && t->device &&
        t->obj) {
      if (const auto upper = t->device->dev().upperDevice()) {
        const uint32_t levels = std::max(1u, desc.levels);
        const uint32_t slice =
            (desc.type == dxmt9::core::TextureType::Cube) ? (level / levels) : 0u;
        const uint32_t mip =
            (desc.type == dxmt9::core::TextureType::Cube) ? (level % levels) : level;
        const uint32_t right =
            r ? static_cast<uint32_t>(std::clamp(r->right, 0, static_cast<int32_t>(width))) : width;
        const uint32_t bottom =
            r ? static_cast<uint32_t>(std::clamp(r->bottom, 0, static_cast<int32_t>(height)))
              : height;
        upper->addTextureDirtyBox(t->obj->handle(), slice, mip, r != nullptr, left, top, 0u, right,
                                  bottom, depth);
      }
    }
    t->markLevelLocked(level, isReadOnly);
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
  flags = dxmt9::d3d9::normalizeD3d9LockFlags(flags);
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
      level < 64u &&
      (t->writtenLevelMask.load(std::memory_order_acquire) & (1ull << level)) == 0ull &&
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
  const bool checkWow64Shadow = deferredBacking || requiresWow64PointerShadow();
  uint32_t rowBytes = 0u;
  uint32_t rows = 0u;
  uint32_t levelDepth = 1u;
  size_t nativeSlicePitch = 0u;
  size_t shadowSlicePitch = 0u;
  size_t shadowBytes = 0u;
  if (checkWow64Shadow && (deferredBacking || lock.data)) {
    const uint32_t levelWidth = mipDimension(textureDesc.width, textureMipLevel);
    const uint32_t levelHeight = mipDimension(textureDesc.height, textureMipLevel);
    levelDepth = volume ? mipDimension(textureDesc.depth, textureMipLevel) : 1u;
    const auto footprint = lockFootprint(textureDesc.format, levelWidth, levelHeight, r);
    rowBytes = footprint.rowBytes;
    rows = footprint.rows;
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
    const uint32_t blockHeight = dxmt9::core::formatBlockHeight(textureDesc.format);
    // When the lock's reported pitch exceeds the strictly-correct
    // row pitch for the level (`> rowBytes`), the game evidently
    // treats the lock as a base-level surface; size against the
    // base-level height. Otherwise the level's own height is fine.
    const uint32_t levelRowPitch = dxmt9::core::formatRowPitch(textureDesc.format, levelWidth);
    const uint32_t effectiveHeight =
        (rowBytes != 0 && lock.pitch > levelRowPitch) ? textureDesc.height : rectHeight;
    const size_t perSliceShadowBytes =
        computeShadowBytesUpperBound(lock.pitch, effectiveHeight, blockHeight);
    nativeSlicePitch = dxmt9::core::formatByteSize(textureDesc.format, levelWidth, levelHeight);
    // D3DLOCKED_BOX::SlicePitch is exposed by the PE facade as RowPitch times
    // the logical texel height. Keep the low-4GB shadow in that same layout;
    // the core texture may use a tighter block-row slice pitch internally.
    shadowSlicePitch = static_cast<size_t>(lock.pitch) * static_cast<size_t>(levelHeight);
    shadowBytes =
        computeShadowVolumeBytesUpperBound(perSliceShadowBytes, shadowSlicePitch, levelDepth);
  }
  if (deferredBacking ||
      (lock.data &&
       textureLockRequiresPointerShadow(
           requiresWow64PointerShadow(),
           requiresWow64PointerShadow() && pointerRangeFits32Bit(lock.data, shadowBytes), volume,
           dxmt9::core::isCompressedFormat(textureDesc.format), textureLevelDepth,
           mipDimension(textureDesc.height, textureMipLevel)))) {
    const auto shadowStart =
        perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const auto& desc = t->obj->desc();
    auto& shadow = t->acquireWow64Lock(level);
    if (rowBytes == 0 || rows == 0) {
      dxmt9DebugLog(
          "texture_lock_rect shadow alloc failed texture=%p level=%u nativeBits=%p rowBytes=%u "
          "rows=%u",
          static_cast<void*>(t), level, lock.data, rowBytes, rows);
      if (deferredBacking) {
        t->obj->unlockRectDeferred(level);
      } else {
        t->obj->unlockRect(level);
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
      } else {
        t->obj->unlockRect(level);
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
         level < 64u &&
         (t->writtenLevelMask.load(std::memory_order_acquire) & (1ull << level)) == 0ull);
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
  if ((flags & (kD3DLockReadOnly | dxmt9::d3d9::kD3DLockNoDirtyUpdate)) == 0u && t->device &&
      t->obj) {
    if (const auto upper = t->device->dev().upperDevice()) {
      const uint32_t levels = std::max(1u, t->obj->desc().levels);
      const uint32_t slice =
          (t->obj->desc().type == dxmt9::core::TextureType::Cube) ? (level / levels) : 0u;
      const uint32_t mip =
          (t->obj->desc().type == dxmt9::core::TextureType::Cube) ? (level % levels) : level;
      const uint32_t mipD = (t->obj->desc().type == dxmt9::core::TextureType::Volume)
                                ? mipDimension(t->obj->desc().depth, mip)
                                : 1u;
      upper->addTextureDirtyBox(t->obj->handle(), slice, mip, r != nullptr,
                                r ? static_cast<uint32_t>(std::max<int32_t>(0, r->left)) : 0u,
                                r ? static_cast<uint32_t>(std::max<int32_t>(0, r->top)) : 0u, 0u,
                                r ? static_cast<uint32_t>(std::max<int32_t>(0, r->right)) : 0u,
                                r ? static_cast<uint32_t>(std::max<int32_t>(0, r->bottom)) : 0u,
                                mipD);
    }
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
    const auto pool = t->obj->desc().pool;
    const bool cpuPool =
        (pool == dxmt9::core::Pool::SystemMem || pool == dxmt9::core::Pool::Scratch);
    auto* shadow = t->findWow64Lock(level);
    if (shadow && shadow->active) {
      if (isReadOnly && cpuPool && shadowDiffersFromNative(*shadow)) {
        isReadOnly = false;
        shadow->readOnly = false;
      }
      if (!isReadOnly && !shadow->readOnly) {
        copyShadowToNative(*shadow);
      }
      shadow->active = false;
      shadow->readOnly = false;
    } else if (isReadOnly && cpuPool) {
      isReadOnly = false;
    }
    if (!isReadOnly) {
      expandP8SubresourceToBackend(t, level);
    }
    dxmt9DebugLog("texture_unlock_rect p8 texture=%p level=%u readonly=%u", static_cast<void*>(t),
                  level, isReadOnly ? 1u : 0u);
    return dxmt9::core::D3D_OK;
  }
  const auto& desc = t->obj->desc();
  const bool isDynamic = (desc.usage & dxmt9::core::UsageDynamic) != 0u;
  const bool cpuPool =
      (desc.pool == dxmt9::core::Pool::SystemMem || desc.pool == dxmt9::core::Pool::Scratch);
  auto* shadow = t->findWow64Lock(level);
  if (isReadOnly && cpuPool) {
    if (shadow && shadow->active) {
      if (shadowDiffersFromNative(*shadow)) {
        dxmt9DebugLog(
            "texture_unlock_rect readonly_write_detected texture=%p level=%u shadowBits=%p",
            static_cast<void*>(t), level, shadow->shadow.ptr);
        isReadOnly = false;
        shadow->readOnly = false;
      }
    } else {
      // Direct CPU backing (native 64-bit or low-4GB promoted): D3DPOOL_SYSTEMMEM/SCRATCH
      // writes through a D3DLOCK_READONLY pointer mutate host storage in place and must
      // sync to the Metal backing so subsequent UpdateTexture sees them.
      isReadOnly = false;
    }
  }
  if (!isReadOnly && tryEnqueueOffloadedTextureUnlock(t, level, shadow, isDynamic)) {
    dxmt9DebugLog("texture_unlock_rect offloaded texture=%p level=%u", static_cast<void*>(t),
                  level);
    return dxmt9::core::D3D_OK;
  }
  if (shadow) {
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
      t->writtenLevelMask.fetch_or(1ull << level, std::memory_order_release);
    }
  }
  return dxmt9::core::D3D_OK;
}

extern "C" D9CSurface* dxmt9c_texture_get_surface_level(D9CTexture* t, uint32_t level,
                                                        D9CWireObjectIdentity* outIdentity) {
  DXMT9_TERMINAL_OR_RETURN(t);
  auto surf = t->obj->surfaceLevel(level);
  if (!surf) {
    return nullptr;
  }
  auto* wrap = new D9CSurface{surf, t, level};
  t->refs.fetch_add(1);
  if (outIdentity) *outIdentity = wrap->wireIdentity;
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
  t->writtenLevelMask.store(~0ull, std::memory_order_release);
  return t->obj->generateMipSubLevels();
}

extern "C" uint32_t dxmt9c_texture_set_lod(D9CTexture* t, uint32_t lod) {
  DXMT9_DRAIN_OR_RETURN(t, "dxmt9c_texture_set_lod");
  if (!t || !t->obj) {
    return 0;
  }
  t->waitAllPendingUploads();
  if (t->device && t->device->directWireEnabled) {
    const auto previous = t->obj->setLod(lod);
    t->device->directTextureLods.set(t->obj->handle().value, t->obj->lod());
    t->device->directMetadataEpoch.fetch_add(1u, std::memory_order_release);
    return previous;
  }
  return t->obj->setLod(lod);
}

extern "C" int32_t dxmt9c_texture_add_dirty_subresource_box(D9CTexture* t, uint32_t face,
                                                            uint32_t level, uint32_t hasBox,
                                                            uint32_t left, uint32_t top,
                                                            uint32_t front, uint32_t right,
                                                            uint32_t bottom, uint32_t back) {
  DXMT9_TERMINAL_OR_RETURN(t);
  if (t->device &&
      dxmt9::d3d9::waitForSharedCommandRingIngested(t->device) != dxmt9::core::D3D_OK) {
    return dxmt9::core::D3DERR_DEVICELOST;
  }
  if (t->device && t->obj) {
    if (const auto upper = t->device->dev().upperDevice()) {
      upper->addTextureDirtyBox(t->obj->handle(), face, level, hasBox != 0u, left, top, front,
                                right, bottom, back);
    }
  }
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_texture_add_dirty_box(D9CTexture* t, uint32_t face, uint32_t hasBox,
                                                uint32_t left, uint32_t top, uint32_t front,
                                                uint32_t right, uint32_t bottom, uint32_t back) {
  return dxmt9c_texture_add_dirty_subresource_box(t, face, 0u, hasBox, left, top, front, right,
                                                  bottom, back);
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
  flags = dxmt9::d3d9::normalizeD3d9LockFlags(flags);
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
      s->ownerLevel < 64u &&
      (s->ownerTex->writtenLevelMask.load(std::memory_order_acquire) & (1ull << s->ownerLevel)) ==
          0ull &&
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
  const bool checkWow64SurfaceShadow = deferredBacking || requiresWow64PointerShadow();
  uint32_t nativePitch = 0u;
  uint32_t rowBytes = 0u;
  uint32_t rows = 0u;
  size_t bytes = 0u;
  if (checkWow64SurfaceShadow && (deferredBacking || lock.data)) {
    const auto& desc = s->obj->desc();
    nativePitch = static_cast<uint32_t>(std::abs(out->pitch));
    const uint32_t rectHeight = static_cast<uint32_t>(std::max<int32_t>(
        0, (r ? std::clamp(r->bottom, 0, static_cast<int32_t>(desc.height))
              : static_cast<int32_t>(desc.height)) -
               (r ? std::clamp(r->top, 0, static_cast<int32_t>(desc.height)) : 0)));
    const auto footprint = lockFootprint(desc.format, desc.width, desc.height, r);
    rowBytes = footprint.rowBytes;
    rows = footprint.rows;
    // See texture_lock_rect note: footprint.rows is the block-row count
    // and `nativePitch` is the native row stride; games may iterate by
    // texel row (or write a full base-level worth on tiny mips), so
    // size the shadow against rectHeight (or the base-level height
    // when the lock's pitch leaks the parent-level row stride).
    const uint32_t blockHeight = dxmt9::core::formatBlockHeight(desc.format);
    const uint32_t levelRowPitch = dxmt9::core::formatRowPitch(desc.format, desc.width);
    const uint32_t effectiveHeight =
        (rowBytes != 0 && nativePitch > levelRowPitch) ? desc.height : rectHeight;
    const bool fullPlanarYuv =
        dxmt9::core::isPlanarYuvFormat(desc.format) && (!r || (r->left == 0 && r->top == 0));
    bytes = fullPlanarYuv ? dxmt9::core::formatByteSize(desc.format, desc.width, desc.height)
                          : computeShadowBytesUpperBound(nativePitch, effectiveHeight, blockHeight);
    if (fullPlanarYuv && nativePitch != 0u) {
      rowBytes = nativePitch;
      rows = static_cast<uint32_t>((bytes + nativePitch - 1u) / nativePitch);
    }
  }
  if (deferredBacking ||
      (lock.data && requiresWow64PointerShadow() && !pointerRangeFits32Bit(lock.data, bytes))) {
    const auto shadowStart =
        perfEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const auto& desc = s->obj->desc();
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
        } else {
          s->obj->unlockRect();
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
                   (s->ownerTex->writtenLevelMask.load(std::memory_order_acquire) &
                    (1ull << s->ownerLevel)) == 0ull)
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
    if ((flags & (kD3DLockReadOnly | dxmt9::d3d9::kD3DLockNoDirtyUpdate)) == 0u &&
        s->ownerTex->device && s->ownerTex->obj) {
      if (const auto upper = s->ownerTex->device->dev().upperDevice()) {
        const uint32_t levels = std::max(1u, s->ownerTex->obj->desc().levels);
        const uint32_t slice = (s->ownerTex->obj->desc().type == dxmt9::core::TextureType::Cube)
                                   ? (s->ownerLevel / levels)
                                   : 0u;
        const uint32_t mip = (s->ownerTex->obj->desc().type == dxmt9::core::TextureType::Cube)
                                 ? (s->ownerLevel % levels)
                                 : s->ownerLevel;
        upper->addTextureDirtyBox(s->ownerTex->obj->handle(), slice, mip, r != nullptr,
                                  r ? static_cast<uint32_t>(std::max<int32_t>(0, r->left)) : 0u,
                                  r ? static_cast<uint32_t>(std::max<int32_t>(0, r->top)) : 0u, 0u,
                                  r ? static_cast<uint32_t>(std::max<int32_t>(0, r->right)) : 0u,
                                  r ? static_cast<uint32_t>(std::max<int32_t>(0, r->bottom)) : 0u,
                                  1u);
      }
    }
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
    const auto ingestHr = dxmt9::d3d9::waitForSharedCommandRingIngested(s->device);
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
  bool isReadOnly = s->ownerTex ? ownerReadOnly : std::exchange(s->readOnlyLocked, false);

  const auto unlockDesc = s->obj->desc();
  const auto pool = s->ownerTex ? s->ownerTex->obj->desc().pool : unlockDesc.pool;
  const bool cpuPool = (pool == dxmt9::core::Pool::SystemMem || pool == dxmt9::core::Pool::Scratch);
  const bool isPlanarUnlock = !s->ownerTex && dxmt9::core::isPlanarYuvFormat(unlockDesc.format);
  auto* shadow = s->ownerTex ? s->ownerTex->findWow64Lock(s->ownerLevel) : &s->wow64Lock;
  if (isReadOnly && cpuPool) {
    if (shadow && shadow->active) {
      const size_t planarBytes =
          isPlanarUnlock
              ? dxmt9::core::formatByteSize(unlockDesc.format, unlockDesc.width, unlockDesc.height)
              : 0u;
      const bool modified =
          isPlanarUnlock ? (planarBytes != 0u && shadow->nativePtr && shadow->shadow.ptr &&
                            std::memcmp(shadow->nativePtr, shadow->shadow.ptr, planarBytes) != 0)
                         : shadowDiffersFromNative(*shadow);
      if (modified) {
        dxmt9DebugLog("surface_unlock_rect readonly_write_detected surface=%p shadowBits=%p",
                      static_cast<void*>(s), shadow->shadow.ptr);
        isReadOnly = false;
        shadow->readOnly = false;
      }
    } else if (s->ownerTex != nullptr || !s->obj->isNullRenderTarget()) {
      isReadOnly = false;
    }
  }

  if (!isReadOnly && s->ownerTex && !s->ownerTex->palettized) {
    const bool isDynamic = (s->ownerTex->obj->desc().usage & dxmt9::core::UsageDynamic) != 0u;
    if (tryEnqueueOffloadedTextureUnlock(s->ownerTex, s->ownerLevel, shadow, isDynamic)) {
      dxmt9DebugLog("surface_unlock_rect offloaded surface=%p level=%u", static_cast<void*>(s),
                    s->ownerLevel);
      return dxmt9::core::D3D_OK;
    }
  }

  if (shadow && shadow->active) {
    const size_t bytes =
        isPlanarUnlock
            ? dxmt9::core::formatByteSize(unlockDesc.format, unlockDesc.width, unlockDesc.height)
            : static_cast<size_t>(shadow->nativePitch) * static_cast<size_t>(shadow->rows);
    if (bytes != 0 && !isReadOnly && !shadow->readOnly) {
      if (shadow->deferredNativeBacking && s->ownerTex) {
        shadow->nativePtr = s->ownerTex->obj->ensureAndGetLevelData(s->ownerLevel);
        shadow->deferredNativeBacking = false;
      }
      if (isPlanarUnlock) {
        std::memcpy(shadow->nativePtr, shadow->shadow.ptr, bytes);
      } else {
        copyShadowToNative(*shadow);
      }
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
      s->ownerTex->writtenLevelMask.fetch_or(1ull << s->ownerLevel, std::memory_order_release);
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
    const auto ingestHr = dxmt9::d3d9::waitForSharedCommandRingIngested(s->device);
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
  out->multiSampleQuality = 0u;
  out->width = desc.width;
  out->height = desc.height;
  out->depth = 1;
  return dxmt9::core::D3D_OK;
}
