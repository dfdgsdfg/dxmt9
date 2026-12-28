#include "core/core_format_utils.hpp"
#include "core/core_query_observer.hpp"
#include "core/core_resources_internal.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9/core.hpp"
#include "metal/runtime/dxmt9_device.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <vector>

namespace dxmt9::core {

// Test-only core::Device legacy clear/surface/query helpers evicted from
// winemetal_dxmt9.so into dxmt9_frontend_core_test_lib. In production, PE owns
// all D3D9 state and encodes draws & clears directly onto the DirectWire shared ring.

HResult Device::present() {
  return presentEx();
}

HResult Device::checkResourceResidency(std::span<void* const> resources) const {
  (void)resources;
  return S_OK;
}

DisplayModeEx Device::getDisplayModeEx(size_t swapChainIndex) const {
  DisplayModeEx mode;
  const auto chain = swapChain(swapChainIndex);
  const auto& params = chain ? chain->params() : presentParameters_;
  mode.width = std::max(1u, params.backBufferWidth);
  mode.height = std::max(1u, params.backBufferHeight);
  mode.refreshRate = 60;
  mode.format = params.backBufferFormat;
  mode.scanLineOrdering = DisplayScanLineOrdering::Progressive;
  return mode;
}

HResult Device::getGPUThreadPriority(i32* priority) const {
  if (priority) {
    *priority = 0;
  }
  return D3D_OK;
}

HResult Device::setGPUThreadPriority(i32 priority) {
  (void)priority;
  return D3D_OK;
}

HResult Device::setConvolutionMonoKernel() {
  return E_NOTIMPL;
}

HResult Device::composeRects() {
  return E_NOTIMPL;
}

HResult Device::fillSurface(const std::shared_ptr<Surface>& surface, const Rect* rect,
                            ColorRGBA color) {
  if (!surface || !surface->valid()) {
    return D3DERR_INVALIDCALL;
  }
  if (upperDevice_) {
    ColorFillDesc backendDesc;
    backendDesc.destination = surface->handle();
    if (rect) {
      backendDesc.rect = *rect;
      backendDesc.hasRect = true;
    }
    backendDesc.color = color;
    upperDevice_->submitColorFill(backendDesc);
  }
  surface->fillColor(rect, color);
  return D3D_OK;
}

HResult Device::stretchRect(const std::shared_ptr<Surface>& src, const Rect* srcRect,
                            const std::shared_ptr<Surface>& dst, const Rect* dstRect, bool linear) {
  if (!src || !dst || !src->valid() || !dst->valid()) {
    return D3DERR_INVALIDCALL;
  }
  if (src->desc().format != dst->desc().format) {
    return D3DERR_NOTAVAILABLE;
  }
  Rect srcArea = srcRect ? *srcRect
                         : Rect{0, 0, static_cast<i32>(src->desc().width),
                                static_cast<i32>(src->desc().height)};
  Rect dstArea = dstRect ? *dstRect
                         : Rect{0, 0, static_cast<i32>(dst->desc().width),
                                static_cast<i32>(dst->desc().height)};
  const i32 srcWidth = std::max(0, srcArea.right - srcArea.left);
  const i32 srcHeight = std::max(0, srcArea.bottom - srcArea.top);
  const i32 dstWidth = std::max(0, dstArea.right - dstArea.left);
  const i32 dstHeight = std::max(0, dstArea.bottom - dstArea.top);
  if (srcWidth == 0 || srcHeight == 0 || dstWidth == 0 || dstHeight == 0) {
    return D3DERR_INVALIDCALL;
  }
  if (upperDevice_) {
    StretchRectDesc backendDesc;
    backendDesc.source = src->handle();
    backendDesc.destination = dst->handle();
    backendDesc.sourceRect = srcArea;
    backendDesc.destinationRect = dstArea;
    backendDesc.linear = linear;
    upperDevice_->submitStretchRect(backendDesc);
    if (detail::backendOwnsAttachmentContents(upperDevice_) &&
        (detail::backendOwnsSurfaceContents(src->desc()) ||
         detail::backendOwnsSurfaceContents(dst->desc()))) {
      return D3D_OK;
    }
  }
  auto extractRegion = [&](const std::shared_ptr<Surface>& surface,
                           const Rect& area) -> std::vector<u8> {
    const u32 bpp = bytesPerPixel(surface->desc().format);
    const u32 width = static_cast<u32>(std::max(0, area.right - area.left));
    const u32 height = static_cast<u32>(std::max(0, area.bottom - area.top));
    auto region = surface->lockRect(&area, 0);
    if (!region.data || bpp == 0) {
      if (region.data) {
        surface->unlockRect();
      }
      return {};
    }
    std::vector<u8> out(static_cast<size_t>(width) * height * bpp);
    const auto* srcBytes = static_cast<const u8*>(region.data);
    for (u32 y = 0; y < height; ++y) {
      std::memcpy(out.data() + static_cast<size_t>(y) * width * bpp,
                  srcBytes + static_cast<size_t>(y) * region.pitch,
                  static_cast<size_t>(width) * bpp);
    }
    surface->unlockRect();
    return out;
  };
  auto blitRegion = [&](const std::shared_ptr<Surface>& surface, const Rect& area,
                        std::span<const u8> bytes, u32 srcWidthPixels,
                        u32 srcHeightPixels) -> HResult {
    const u32 bpp = bytesPerPixel(surface->desc().format);
    if (bpp == 0) {
      return D3DERR_INVALIDCALL;
    }
    auto region = surface->lockRect(&area, 0);
    if (!region.data) {
      return D3DERR_INVALIDCALL;
    }
    const u32 dstW = static_cast<u32>(std::max(0, area.right - area.left));
    const u32 dstH = static_cast<u32>(std::max(0, area.bottom - area.top));
    std::vector<u8> temp;
    if (srcWidthPixels == dstW && srcHeightPixels == dstH) {
      temp.assign(bytes.begin(), bytes.end());
    } else {
      temp.resize(static_cast<size_t>(dstW) * dstH * bpp);
      std::vector<u8> srcCopy(bytes.begin(), bytes.end());
      if (!stretchPixels(temp, dstW * bpp, dstW, dstH, surface->desc().format, srcCopy,
                         srcWidthPixels * bpp, srcWidthPixels, srcHeightPixels,
                         surface->desc().format)) {
        surface->unlockRect();
        return D3DERR_INVALIDCALL;
      }
    }
    const auto* srcBytes = temp.data();
    for (u32 y = 0; y < dstH; ++y) {
      std::memcpy(static_cast<u8*>(region.data) + static_cast<size_t>(y) * region.pitch,
                  srcBytes + static_cast<size_t>(y) * dstW * bpp, static_cast<size_t>(dstW) * bpp);
    }
    surface->unlockRect();
    return D3D_OK;
  };
  const auto srcBytes = extractRegion(src, srcArea);
  if (srcBytes.empty()) {
    return D3DERR_INVALIDCALL;
  }
  return blitRegion(dst, dstArea, std::span<const u8>(srcBytes.data(), srcBytes.size()),
                    static_cast<u32>(srcWidth), static_cast<u32>(srcHeight));
}

HResult Device::reszDepthResolve(const std::shared_ptr<Surface>& msaaDepth,
                                 const std::shared_ptr<Texture>& intzDest) {
  if (!msaaDepth || !intzDest || !msaaDepth->valid()) {
    return D3D_OK;
  }
  auto intzSurface = intzDest->surfaceLevel(0);
  if (!intzSurface || !intzSurface->valid()) {
    return D3D_OK;
  }
  if (upperDevice_) {
    DepthResolveDesc backendDesc;
    backendDesc.msaaDepth = msaaDepth->handle();
    backendDesc.intzDest = intzSurface->handle();
    upperDevice_->submitDepthResolve(backendDesc);
  }
  return D3D_OK;
}

HResult Device::issueQuery(const std::shared_ptr<Query>& query, bool begin) {
  if (!query) {
    return D3DERR_INVALIDCALL;
  }
  if (query->issueOrdinal_ == std::numeric_limits<u64>::max()) {
    query->failedIssue_ = true;
    return D3DERR_DEVICELOST;
  }
  const bool gpuOcclusion =
      upperDevice_ && query->type() == QueryType::Occlusion && upperDevice_->usesMetalOcclusion();
  const bool async = upperDevice_ && (upperDevice_->usesAsyncQueryFences() || gpuOcclusion);
  if (async && deviceLost_) return D3DERR_DEVICELOST;
  if (gpuOcclusion) {
    try {
      auto next = std::make_shared<query::OcclusionScope>();
      if (activeGpuOcclusionScope_) {
        for (std::size_t i = 0; i < activeGpuOcclusionScope_->count; ++i) {
          const auto& result = activeGpuOcclusionScope_->results[i];
          if (result != query->occlusionResult_ &&
              !result->abandoned.load(std::memory_order_acquire))
            next->results[next->count++] = result;
        }
      }
      auto result = query->occlusionResult_;
      if (begin || !result || result->epoch != queryDeviceEpoch_) {
        result = std::make_shared<query::OcclusionResult>(
            query->identity_, query->issueOrdinal_ + 1, queryDeviceEpoch_);
      }
      if (begin) {
        if (next->count == query::OcclusionScope::capacity) {
          query->failedIssue_ = true;
          return E_OUTOFMEMORY;
        }
        next->results[next->count++] = result;
      }
      query::OcclusionScopeRef scope = next->count ? next : nullptr;
      if (!upperDevice_->setOcclusionScope(scope)) {
        query->failedIssue_ = true;
        return D3DERR_DEVICELOST;
      }
      activeGpuOcclusionScope_ = std::move(scope);
      query->occlusionResult_ = std::move(result);
    } catch (...) {
      query->failedIssue_ = true;
      return E_OUTOFMEMORY;
    }
  }
  ++submittedSequenceId_;
  DXMT9_ASSERT(submittedSequenceId_ >= completedSequenceId_);
  if (begin) {
    query->begin(submittedSequenceId_);
    if (query->type() == QueryType::Occlusion && !gpuOcclusion) {
      activeOcclusionQuery_ = query;
      activeOcclusionCount_ = 0;
    }
  } else {
    query->end(submittedSequenceId_);
    if (query->type() == QueryType::Occlusion && !gpuOcclusion) {
      query->resolve(activeOcclusionCount_);
      activeOcclusionQuery_.reset();
    } else if (query->type() == QueryType::Timestamp) {
      query->resolve(submittedSequenceId_);
    }
  }
  query->issueDeviceEpoch_ = queryDeviceEpoch_;
  if (async && !begin && query->type() != QueryType::TimestampFreq &&
      query->type() != QueryType::TimestampDisjoint && query->type() != QueryType::VCache) {
    query->backendFence_ = upperDevice_->publishQueryEnd();
    query->failedIssue_ = !query->backendFence_.valid();
  }
  const auto result = query->failedIssue_ ? D3DERR_DEVICELOST : D3D_OK;
  if (querydiag::enabled()) {
    querydiag::issue(*query, begin, async, result,
                     upperDevice_ ? upperDevice_->queryProgress() : query::Progress{});
  }
  return result;
}

ClearDesc Device::snapshotClearDesc(const ClearDesc& desc) const {
  ClearDesc snapshot = desc;
  const auto primary = !swapChains_.empty() ? swapChains_.front() : nullptr;
  if (snapshot.clearColor) {
    bool hasExplicitColor = false;
    for (const auto& attachment : snapshot.colorAttachments) {
      if (attachment.handle) {
        hasExplicitColor = true;
        break;
      }
    }
    if (!hasExplicitColor && primary && primary->backBuffer()) {
      snapshot.colorAttachments[0] = {primary->backBuffer()->handle(), 0,
                                      primary->backBuffer()->multiSampleCount()};
    }
  }
  if ((snapshot.clearDepth || snapshot.clearStencil) && !snapshot.depthStencil.handle && primary &&
      primary->depthStencilSurface()) {
    snapshot.depthStencil = {primary->depthStencilSurface()->handle(), 0,
                             primary->depthStencilSurface()->multiSampleCount()};
  }
  return snapshot;
}

HResult Device::clear(const ClearDesc& desc) {
  if (deviceLost_ || !upperDevice_) {
    deviceLost_ = true;
    return D3DERR_DEVICELOST;
  }
  auto snapshot = snapshotClearDesc(desc);
  if (snapshot.clearColor) {
    std::vector<std::weak_ptr<Surface>> surfacesSnap;
    std::vector<std::weak_ptr<Texture>> texturesSnap;
    {
      std::lock_guard lock(resourceRegistryMutex_);
      surfacesSnap = surfaces_;
      texturesSnap = textures_;
    }
    for (const auto& attachment : snapshot.colorAttachments) {
      if (!attachment.handle) {
        continue;
      }
      for (auto& surface : surfacesSnap) {
        if (auto sp = surface.lock(); sp && sp->handle() == attachment.handle && sp->valid()) {
          if (detail::backendOwnsAttachmentContents(upperDevice_) &&
              detail::backendOwnsSurfaceContents(sp->desc())) {
            continue;
          }
          if (snapshot.rects.empty()) {
            sp->fillColor(nullptr, snapshot.color);
          } else {
            for (const auto& rect : snapshot.rects) {
              sp->fillColor(&rect, snapshot.color);
            }
          }
        }
      }
      for (auto& texture : texturesSnap) {
        if (auto tp = texture.lock(); tp && tp->handle() == attachment.handle && tp->valid()) {
          if (detail::backendOwnsAttachmentContents(upperDevice_) &&
              detail::backendOwnsTextureContents(tp->desc())) {
            continue;
          }
          if (snapshot.rects.empty()) {
            tp->fillColor(nullptr, snapshot.color);
          } else {
            for (const auto& rect : snapshot.rects) {
              tp->fillColor(&rect, snapshot.color);
            }
          }
        }
      }
    }
  }

  if (snapshot.clearDepth || snapshot.clearStencil) {
    const auto applyDepthClear = [&](const std::shared_ptr<Surface>& surface) {
      if (!surface || !surface->valid()) {
        return;
      }
      const auto& surfaceDesc = surface->desc();
      if (detail::backendOwnsAttachmentContents(upperDevice_) &&
          detail::backendOwnsSurfaceContents(surfaceDesc)) {
        return;
      }
      if (!surfaceDesc.depthStencil) {
        return;
      }
      if (snapshot.rects.empty()) {
        auto region = surface->lockRect(nullptr, 0);
        if (region.data) {
          std::vector<u8> scratch(static_cast<size_t>(region.pitch) * surfaceDesc.height, 0);
          fillDepthStencil(scratch, region.pitch, surfaceDesc.width, surfaceDesc.height,
                           surfaceDesc.format, nullptr, snapshot.clearDepth, snapshot.depth,
                           snapshot.clearStencil, snapshot.stencil);
          std::memcpy(region.data, scratch.data(), scratch.size());
        }
        surface->unlockRect();
      } else {
        for (const auto& rect : snapshot.rects) {
          auto region = surface->lockRect(&rect, 0);
          if (!region.data) {
            continue;
          }
          auto* bytes = static_cast<u8*>(region.data);
          const u32 rectWidth = static_cast<u32>(std::max(0, rect.right - rect.left));
          const u32 rectHeight = static_cast<u32>(std::max(0, rect.bottom - rect.top));
          std::vector<u8> scratch(static_cast<size_t>(region.pitch) * rectHeight, 0);
          fillDepthStencil(scratch, region.pitch, rectWidth, rectHeight, surfaceDesc.format,
                           nullptr, snapshot.clearDepth, snapshot.depth, snapshot.clearStencil,
                           snapshot.stencil);
          for (u32 y = 0; y < rectHeight; ++y) {
            std::memcpy(bytes + static_cast<size_t>(y) * region.pitch,
                        scratch.data() + static_cast<size_t>(y) * region.pitch,
                        static_cast<size_t>(rectWidth) * bytesPerPixel(surfaceDesc.format));
          }
          surface->unlockRect();
        }
      }
    };

    if (snapshot.depthStencil.handle) {
      std::vector<std::weak_ptr<Surface>> surfacesSnap;
      {
        std::lock_guard lock(resourceRegistryMutex_);
        surfacesSnap = surfaces_;
      }
      for (auto& surface : surfacesSnap) {
        if (auto sp = surface.lock(); sp && sp->handle() == snapshot.depthStencil.handle) {
          applyDepthClear(sp);
        }
      }
    }
  }
  return submitClearInternal(snapshot);
}

HResult Device::submitClearInternal(const ClearDesc& desc) {
  if (deviceLost_ || !upperDevice_) {
    deviceLost_ = true;
    return D3DERR_DEVICELOST;
  }
  if (detail::renderTraceEnabled()) {
    detail::emitRenderTrace(
        "clear seq=%llu color=%d depth=%d stencil=%d color0=0x%llx "
        "depthStencil=0x%llx rects=%zu rgba=(%.3f,%.3f,%.3f,%.3f) "
        "depthValue=%.3f stencilValue=%u",
        static_cast<unsigned long long>(submittedSequenceId_ + 1), desc.clearColor ? 1 : 0,
        desc.clearDepth ? 1 : 0, desc.clearStencil ? 1 : 0,
        static_cast<unsigned long long>(desc.colorAttachments[0].handle.value),
        static_cast<unsigned long long>(desc.depthStencil.handle.value), desc.rects.size(),
        desc.color.r, desc.color.g, desc.color.b, desc.color.a, desc.depth, desc.stencil);
  }
  upperDevice_->submitClear(desc);
  ++submittedSequenceId_;
  DXMT9_ASSERT(submittedSequenceId_ >= completedSequenceId_);
  return D3D_OK;
}

}  // namespace dxmt9::core
