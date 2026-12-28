#include "core_format_utils.hpp"
#include "core_resources_internal.hpp"
#include "dxmt9/core.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "wire/generated/d3d9_format_layout_tables.generated.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

namespace dxmt9::core {

// Split from core_resources.cpp: Surface class members and the Device
// surface-oriented entry points (createSurface/registerSurface, fillSurface,
// stretchRect, updateSurface, getRenderTargetData). Helpers shared with
// core_resources.cpp live in core_resources_internal.hpp.

Surface::Surface(std::shared_ptr<Device> owner, SurfaceHandle handle, SurfaceDesc desc)
    : owner_(std::move(owner)),
      handle_(handle),
      desc_(desc),
      containerKind_(ContainerKind::Device) {
  if (auto ownerPtr = owner_.lock()) {
    backend_ = ownerPtr->upperDevice();
  }
  // R-FORMAT-12: a D3DFMT_NULL render target is colorless and allocates no
  // GPU color backing (the depth-only render pass omits the color
  // attachment). It IS still lockable, though: Wine
  // (test_surface_format_null) returns a dummy CPU buffer from LockRect with
  // a valid pBits/Pitch (contents meaningless, discarded on Unlock). NullRt
  // carries a 4-byte (BGRA8 placeholder) bpp in the format table, so the
  // standalone scratch below sizes correctly. GetRenderTargetData still keys
  // off isNullRenderTarget() to reject readback.
  if (desc_.width != 0 && desc_.height != 0) {
    standalonePitch_ = formatRowPitch(desc_.format, desc_.width);
    // Avoid eagerly allocating and zero-filling dead CPU mirrors for
    // non-lockable Pool::Default surfaces (RTs, depth-stencil, memoryless,
    // backbuffers). NullRt stays eager for the lock-scratch contract.
    const bool lazyCpuMirror =
        desc_.pool == Pool::Default && !desc_.lockable && desc_.format != Format::NullRt;
    if (!lazyCpuMirror) {
      standaloneBytes_.resize(formatByteSize(desc_.format, desc_.width, desc_.height), 0);
    }
  }
}

void Surface::ensureStandaloneBytes() {
  if (standaloneBytes_.empty() && desc_.width != 0 && desc_.height != 0) {
    standaloneBytes_.resize(formatByteSize(desc_.format, desc_.width, desc_.height), 0);
  }
}

Surface::Surface(std::shared_ptr<Device> owner, SurfaceHandle handle,
                 std::shared_ptr<Texture> texture, u32 level)
    : owner_(std::move(owner)),
      textureContainer_(std::move(texture)),
      handle_(handle),
      level_(level),
      containerKind_(ContainerKind::Texture) {
  if (auto ownerPtr = owner_.lock()) {
    backend_ = ownerPtr->upperDevice();
  }
  if (auto tex = textureContainer_.lock()) {
    const u32 mipLevel = tex->mipLevelForSubresource(level_);
    desc_.width = std::max(1u, tex->desc().width >> mipLevel);
    desc_.height = std::max(1u, tex->desc().height >> mipLevel);
    desc_.format = tex->desc().format;
    desc_.pool = tex->desc().pool;
    desc_.usage = tex->desc().usage;
    desc_.renderTarget = (tex->desc().usage & UsageRenderTarget) != 0;
    desc_.depthStencil = (tex->desc().usage & UsageDepthStencil) != 0;
  }
}

Surface::~Surface() {
  invalidate();
}

LockedRegion Surface::lockRect(const Rect* rect, u32 flags) {
  if (!valid_) {
    return {};
  }
  // R-FORMAT-12: a NULL render target is lockable — it returns the dummy
  // standalone scratch allocated in the ctor (contents meaningless). Wine
  // test_surface_format_null expects LockRect -> D3D_OK with a valid
  // pBits/Pitch, so NULL falls through to the standalone path below;
  // GetRenderTargetData still rejects readback via isNullRenderTarget().
  if (containerKind_ == ContainerKind::Texture) {
    if (auto tex = textureContainer_.lock()) {
      return tex->lockRect(level_, rect, flags);
    }
    return {};
  }
  if ((flags & UsageDiscard) != 0) {
    standaloneBytes_.assign(formatByteSize(desc_.format, desc_.width, desc_.height), 0);
  } else {
    ensureStandaloneBytes();
    const bool isLockableDepth =
        desc_.format == Format::D16_LOCKABLE || desc_.format == Format::D32F_LOCKABLE;
    if (desc_.lockable && !isNullRenderTarget() && (!desc_.depthStencil || isLockableDepth) &&
        !core::isYuvFormat(desc_.format) && (desc_.pool == Pool::Default || desc_.renderTarget) &&
        backend_ && handle_ && !standaloneBytes_.empty() && standalonePitch_ != 0u) {
      ReadbackPixels rb;
      if (backend_->readbackSurface(ReadbackDesc{.source = handle_}, rb)) {
        const u32 rowBytes = formatRowPitch(desc_.format, desc_.width);
        const u32 rows = formatRowCount(desc_.format, desc_.height);
        if (rowBytes != 0u && rows != 0u && standalonePitch_ >= rowBytes && rb.pitch >= rowBytes &&
            rb.bytes.size() >= static_cast<size_t>(rb.pitch) * rows &&
            standaloneBytes_.size() >= static_cast<size_t>(standalonePitch_) * rows) {
          for (u32 y = 0u; y < rows; ++y) {
            std::memcpy(standaloneBytes_.data() + static_cast<size_t>(y) * standalonePitch_,
                        rb.bytes.data() + static_cast<size_t>(y) * rb.pitch, rowBytes);
          }
        }
      }
    }
  }
  locked_ = true;
  if (standaloneLockCount_ < 255u) {
    ++standaloneLockCount_;
  }
  if (standalonePitch_ == 0 || standaloneBytes_.empty()) {
    return {};
  }
  const u32 left = rect ? std::max(0, rect->left) : 0;
  const u32 top = rect ? std::max(0, rect->top) : 0;
  const std::uint64_t byteOffset = dxmt9::d3d9::generated::computeLockSubrectOffset(
      formatBlockWidth(desc_.format), formatBlockHeight(desc_.format),
      formatBlockBytes(desc_.format), desc_.width, desc_.height, standalonePitch_, left, top);
  return {standaloneBytes_.data() + static_cast<size_t>(byteOffset), standalonePitch_};
}

void Surface::unlockRect() {
  if (containerKind_ == ContainerKind::Texture) {
    if (auto tex = textureContainer_.lock()) {
      tex->unlockRect(level_);
    }
  } else if (locked_ && backend_ && handle_ && !standaloneBytes_.empty() && !isNullRenderTarget()) {
    backend_->uploadSurface(handle_, standalonePitch_,
                            std::span<const u8>(standaloneBytes_.data(), standaloneBytes_.size()));
  }
  locked_ = false;
}

void Surface::unlockRectReadOnly() {
  if (containerKind_ == ContainerKind::Texture) {
    if (auto tex = textureContainer_.lock()) {
      tex->unlockRectReadOnly(level_);
    }
  }
  locked_ = false;
}

void Surface::fillColor(const Rect* rect, ColorRGBA color) {
  if (!valid_) {
    return;
  }
  if (containerKind_ == ContainerKind::Texture) {
    if (auto tex = textureContainer_.lock()) {
      tex->fillColor(level_, rect, color);
    }
    return;
  }
  ensureStandaloneBytes();
  fillBuffer(standaloneBytes_.span(), standalonePitch_, desc_.width, desc_.height, desc_.format,
             rect, color);
}

bool Surface::isStandaloneLow4GBPromoted() const noexcept {
  return containerKind_ == ContainerKind::Device && standaloneBytes_.isLow4GBPromoted();
}

bool Surface::tryPromoteStandaloneToLow4GB(std::size_t minCapacityBytes, bool preserveBytes,
                                           std::size_t budgetCapBytes,
                                           Low4GBBackingBudget* budgetOverride) noexcept {
  if (!valid_ || locked_ || containerKind_ != ContainerKind::Device) {
    return false;
  }
  return standaloneBytes_.tryPromoteToLow4GB(minCapacityBytes, preserveBytes, budgetCapBytes,
                                             budgetOverride);
}

void Surface::copyFrom(const Surface& src) {
  if (!valid_ || !src.valid_ || desc_.format != src.desc_.format) {
    return;
  }
  if (containerKind_ == ContainerKind::Texture) {
    if (auto tex = textureContainer_.lock()) {
      if (src.containerKind_ == ContainerKind::Texture) {
        if (auto srcTex = src.textureContainer_.lock()) {
          (void)tex->copySubresourceFrom(level_, *srcTex, src.level_);
        }
      } else if (!src.standaloneBytes_.empty()) {
        auto dstRegion = tex->lockRect(level_, nullptr, 0);
        if (dstRegion.data) {
          const u32 rowBytes = formatRowPitch(desc_.format, desc_.width);
          const u32 rows = formatRowCount(desc_.format, desc_.height);
          const u32 srcPitch = rowBytes;
          if (rowBytes > 0u && rows > 0u && dstRegion.pitch >= rowBytes &&
              src.standaloneBytes_.size() >= static_cast<size_t>(rows) * srcPitch) {
            for (u32 y = 0u; y < rows; ++y) {
              std::memcpy(
                  static_cast<u8*>(dstRegion.data) + static_cast<size_t>(y) * dstRegion.pitch,
                  src.standaloneBytes_.data() + static_cast<size_t>(y) * srcPitch, rowBytes);
            }
          }
          tex->unlockRect(level_);
        }
      }
    }
    return;
  }
  if (src.containerKind_ == ContainerKind::Texture) {
    if (auto srcTex = src.textureContainer_.lock()) {
      if (!srcTex->levelBytes(src.level_).empty()) {
        ensureStandaloneBytes();
        const auto bytes = srcTex->levelBytes(src.level_);
        const size_t count = std::min(bytes.size(), standaloneBytes_.size());
        std::copy_n(bytes.begin(), count, standaloneBytes_.data());
      }
    }
    return;
  }
  if (src.standaloneBytes_.empty()) {
    return;
  }
  ensureStandaloneBytes();
  const size_t count = std::min(standaloneBytes_.size(), src.standaloneBytes_.size());
  std::copy_n(src.standaloneBytes_.data(), count, standaloneBytes_.data());
}

void Surface::invalidate() {
  valid_ = false;
  if (backend_ && handle_) {
    backend_->destroySurface(handle_);
  }
  handle_ = {};
}

std::shared_ptr<Surface> Device::createSurface(const SurfaceDesc& desc) {
  auto handle = upperDevice_ ? upperDevice_->createSurface(desc) : SurfaceHandle{};
  if (!handle) {
    handle = Handle{nextHandle_++};
  }
  auto surface = std::make_shared<Surface>(shared_from_this(), handle, desc);
  registerSurface(surface);
  return surface;
}

std::shared_ptr<Surface> Device::openSharedSurface(const std::shared_ptr<Surface>& source) {
  if (!source || !source->valid()) {
    return {};
  }
  if (source->deviceContainer().get() == this) {
    return source;
  }
  if (!upperDevice_ || !source->backend_ ||
      source->containerKind() != Surface::ContainerKind::Device) {
    return {};
  }
  dxmt9::SharedSurfaceBacking backing;
  if (!source->backend_->exportSharedSurface(source->handle(), backing)) {
    return {};
  }
  const auto handle = upperDevice_->importSharedSurface(source->desc(), backing);
  if (!handle) {
    return {};
  }
  auto surface = std::make_shared<Surface>(shared_from_this(), handle, source->desc());
  registerSurface(surface);
  return surface;
}

void Device::registerSurface(const std::shared_ptr<Surface>& surface) {
  std::lock_guard lock(resourceRegistryMutex_);
  if (surfaces_.size() >= 256u && surfaces_.size() == surfaces_.capacity()) {
    std::erase_if(surfaces_, [](const std::weak_ptr<Surface>& w) { return w.expired(); });
  }
  surfaces_.push_back(surface);
}

HResult Device::updateSurface(const std::shared_ptr<Surface>& src, const Rect* srcRect,
                              const std::shared_ptr<Surface>& dst, i32 dstX, i32 dstY) {
  if (!src || !dst || !src->valid() || !dst->valid()) {
    return D3DERR_INVALIDCALL;
  }
  if (src->desc().format != dst->desc().format) {
    return D3DERR_NOTAVAILABLE;
  }

  const Rect srcArea =
      srcRect ? *srcRect
              : Rect{0, 0, static_cast<i32>(std::min(src->desc().width, dst->desc().width)),
                     static_cast<i32>(std::min(src->desc().height, dst->desc().height))};
  if (srcArea.left < 0 || srcArea.top < 0 || srcArea.right <= srcArea.left ||
      srcArea.bottom <= srcArea.top || static_cast<u32>(srcArea.right) > src->desc().width ||
      static_cast<u32>(srcArea.bottom) > src->desc().height) {
    return D3DERR_INVALIDCALL;
  }
  const std::int64_t width64 =
      static_cast<std::int64_t>(srcArea.right) - static_cast<std::int64_t>(srcArea.left);
  const std::int64_t height64 =
      static_cast<std::int64_t>(srcArea.bottom) - static_cast<std::int64_t>(srcArea.top);
  if (dstX < 0 || dstY < 0 || width64 <= 0 || height64 <= 0 ||
      static_cast<std::int64_t>(dstX) + width64 > static_cast<std::int64_t>(dst->desc().width) ||
      static_cast<std::int64_t>(dstY) + height64 > static_cast<std::int64_t>(dst->desc().height)) {
    return D3DERR_INVALIDCALL;
  }
  const i32 width = static_cast<i32>(width64);
  const i32 height = static_cast<i32>(height64);
  const Rect dstArea{dstX, dstY, dstX + width, dstY + height};

  if (upperDevice_) {
    SurfaceCopyDesc backendDesc;
    backendDesc.source = src->handle();
    backendDesc.destination = dst->handle();
    backendDesc.sourceRect = srcArea;
    backendDesc.destinationRect = dstArea;
    upperDevice_->submitSurfaceCopy(backendDesc);
  }

  auto srcRegion = src->lockRect(&srcArea, 0);
  auto dstRegion = dst->lockRect(&dstArea, 0);
  if (!srcRegion.data || !dstRegion.data) {
    if (srcRegion.data) {
      src->unlockRect();
    }
    if (dstRegion.data) {
      dst->unlockRect();
    }
    return D3DERR_INVALIDCALL;
  }

  const u32 rowBytes = formatRowPitch(src->desc().format, static_cast<u32>(width));
  const u32 rows = formatRowCount(src->desc().format, static_cast<u32>(height));
  if (rowBytes == 0 || rows == 0 || srcRegion.pitch < rowBytes || dstRegion.pitch < rowBytes) {
    src->unlockRect();
    dst->unlockRect();
    return D3DERR_INVALIDCALL;
  }
  for (u32 y = 0; y < rows; ++y) {
    std::memcpy(static_cast<u8*>(dstRegion.data) + static_cast<size_t>(y) * dstRegion.pitch,
                static_cast<const u8*>(srcRegion.data) + static_cast<size_t>(y) * srcRegion.pitch,
                rowBytes);
  }
  src->unlockRect();
  dst->unlockRect();
  return D3D_OK;
}

HResult Device::getRenderTargetData(const std::shared_ptr<Surface>& src,
                                    const std::shared_ptr<Surface>& dst) {
  if (!src || !dst || !src->valid() || !dst->valid()) {
    return D3DERR_INVALIDCALL;
  }
  // R-FORMAT-12: a NULL render target has no color storage to read back.
  // Readback from (or into) a NULL surface is an invalid call.
  if (src->isNullRenderTarget() || dst->isNullRenderTarget()) {
    return D3DERR_INVALIDCALL;
  }
  if (src->desc().multiSampleType != MultiSampleType::None ||
      src->desc().format != dst->desc().format) {
    return D3DERR_INVALIDCALL;
  }
  if (upperDevice_) {
    const auto readRoute = attachmentReadRoute(upperDevice_->attachmentContentOwner(),
                                               detail::backendOwnsSurfaceContents(src->desc()),
                                               upperDevice_->supportsGpuReadback());
    if (readRoute == AttachmentReadRoute::Unavailable) return D3DERR_NOTAVAILABLE;
    ReadbackDesc backendDesc;
    backendDesc.source = src->handle();
    backendDesc.destination = dst->handle();
    backendDesc.sourceRect = {0, 0, static_cast<i32>(src->desc().width),
                              static_cast<i32>(src->desc().height)};
    upperDevice_->submitReadback(backendDesc);
    upperDevice_->flush();
    ReadbackPixels pixels;
    if (upperDevice_->readbackSurface(backendDesc, pixels)) {
      auto dstRegion = dst->lockRect(nullptr, 0);
      if (!dstRegion.data) {
        return D3DERR_INVALIDCALL;
      }
      const u32 bpp = bytesPerPixel(src->desc().format);
      if (bpp == 0) {
        dst->unlockRect();
        return D3DERR_NOTAVAILABLE;
      }
      const u32 width = std::min(src->desc().width, dst->desc().width);
      const u32 height = std::min(src->desc().height, dst->desc().height);
      const size_t rowBytes = static_cast<size_t>(width) * bpp;
      if (dstRegion.pitch < rowBytes || pixels.pitch < rowBytes ||
          pixels.bytes.size() < static_cast<size_t>(pixels.pitch) * height) {
        dst->unlockRect();
        return D3DERR_INVALIDCALL;
      }
      for (u32 y = 0; y < height; ++y) {
        std::memcpy(static_cast<u8*>(dstRegion.data) + static_cast<size_t>(y) * dstRegion.pitch,
                    pixels.bytes.data() + static_cast<size_t>(y) * pixels.pitch, rowBytes);
      }
      dst->unlockRect();
      return D3D_OK;
    }
    // The allocation may hold a seed, never the pixels produced by rendering.
    if (readRoute == AttachmentReadRoute::GpuReadback) return D3DERR_NOTAVAILABLE;
  }
  return updateSurface(src, nullptr, dst, 0, 0);
}

}  // namespace dxmt9::core
