#include "provider/ingress/device_c_provider.hpp"
#include "provider/api/device_c_resources_internal.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <cstdint>
#include <span>

using namespace dxmt9::d3d9::devicec;

namespace {

bool failed(int32_t hr) {
  return hr < 0;
}

}  // namespace

extern "C" int32_t dxmt9c_device_present(D9CDevice* d, const D9CRect* src, const D9CRect* dst,
                                         uint64_t destWindow, const void* dirty, uint32_t flags) {
  DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_present");
  dxmt9DebugLog("device_present begin destWindow=%llu flags=0x%x src=%d dst=%d",
                static_cast<unsigned long long>(destWindow), flags, src ? 1 : 0, dst ? 1 : 0);
  using Rect = dxmt9::core::Rect;
  Rect srcStorage{};
  Rect dstStorage{};
  const Rect* srcRect = nullptr;
  const Rect* dstRect = nullptr;
  if (src) {
    srcStorage = Rect{src->left, src->top, src->right, src->bottom};
    srcRect = &srcStorage;
  }
  if (dst) {
    dstStorage = Rect{dst->left, dst->top, dst->right, dst->bottom};
    dstRect = &dstStorage;
  }
  const auto hr = d->dev().presentEx(srcRect, dstRect, {destWindow}, dirty, flags);
  dxmt9DebugLog("device_present hr=0x%08x", static_cast<unsigned>(hr));
  if (failed(hr)) {
    dxmt9::util::logf(dxmt9::util::LogLevel::Info, "dxmt9-device",
                      "device_present_fail hr=0x%08x destWindow=%llu "
                      "flags=0x%x src=%u dst=%u",
                      static_cast<std::uint32_t>(hr), static_cast<unsigned long long>(destWindow),
                      flags, src ? 1u : 0u, dst ? 1u : 0u);
  }
  return hr;
}

extern "C" D9CSurface* dxmt9c_device_get_render_target(D9CDevice* d, uint32_t idx,
                                                       D9CWireObjectIdentity* outIdentity) {
  DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_get_render_target");
  if (idx != 0u) {
    return nullptr;
  }
  auto swapChain = d->dev().swapChain(0);
  if (!swapChain) {
    return nullptr;
  }
  auto surface = swapChain->backBuffer();
  if (!surface) {
    return nullptr;
  }
  auto* out = new D9CSurface{surface, nullptr, 0u, d};
  if (outIdentity) *outIdentity = out->wireIdentity;
  return out;
}

extern "C" D9CSurface* dxmt9c_device_get_depth_stencil(D9CDevice* d,
                                                       D9CWireObjectIdentity* outIdentity) {
  DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_get_depth_stencil");
  auto swapChain = d->dev().swapChain(0);
  if (!swapChain) {
    return nullptr;
  }
  auto surface = swapChain->depthStencilSurface();
  if (!surface) {
    return nullptr;
  }
  auto* out = new D9CSurface{surface, nullptr, 0u, d};
  if (outIdentity) *outIdentity = out->wireIdentity;
  return out;
}

extern "C" int32_t dxmt9c_device_update_surface(D9CDevice* d, D9CSurface* src,
                                                const D9CRect* srcRect, D9CSurface* dst,
                                                const D9CRect* dstPoint) {
  DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_update_surface");
  if (!src || !dst) {
    dxmt9DebugLog("device_update_surface invalid src=%p dst=%p", static_cast<void*>(src),
                  static_cast<void*>(dst));
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (src->ownerTex) {
    src->ownerTex->waitPendingSubresourceUpload(src->ownerLevel);
  }
  if (dst->ownerTex) {
    dst->ownerTex->waitPendingSubresourceUpload(dst->ownerLevel);
  }

  // Palettized surface pairs are NOT routed through Device::updateSurface,
  // for the same reason dxmt9c_device_update_texture does not route through
  // Device::updateTexture (see the comment there).
  //
  // A P8/A8P8 texture's Metal backing is a DERIVED A8R8G8B8 expansion of
  // (index shadow x that texture's palette); it is not storage the app ever
  // wrote. Device::updateSurface moves that backing twice — a queued GPU
  // SurfaceCopy of the source's Metal texture, and a CPU lockRect/memcpy of
  // the source's expanded bytes — and both carry the SOURCE's palette. A
  // SYSTEMMEM staging source is never bound through SetTexture, so its
  // palette is still initPalettizedTexture's identity ramp.
  //
  // Unlike the UpdateTexture case there is no corrective re-expansion behind
  // it, so this was not a race but two deterministic failures, both measured
  // on 2026-08-02 with the destination bound and sampled:
  //   1. The destination reads back as the identity ramp — P8 indices
  //      {1,2,3,4} sampled ff010101/ff020202/ff030303/ff040404 instead of the
  //      palette colours.
  //   2. D9CSurface carries no palette state, so the destination TEXTURE's
  //      p8Levels index shadow was never written. The next SetPaletteEntries
  //      or SetCurrentTexturePalette re-expands the destination from that
  //      still-zero shadow and the copy vanishes entirely: P8 went to
  //      ff000000 (palette[0]) and A8P8 to 00000000.
  // Copying the index shadow and re-expanding with the DESTINATION's palette
  // fixes both, and makes the expansion the only writer.
  //
  // Both sides must be levels of palettized textures. D9CSurface has nowhere
  // to store a palette, and a standalone CreateOffscreenPlainSurface(P8) is a
  // genuine Format::P8 surface rather than an expanded backing, so such a
  // pair is left on the unchanged path (where the core format mismatch
  // already rejects it) rather than given invented semantics here.
  //
  // An unservable palettized pair FALLS THROUGH to the routed path below --
  // it must not fail this record.
  //
  // The first version of this returned D3DERR_INVALIDCALL, on the reasoning
  // that a mismatched P8/A8P8 pair is "already rejected by PE-side validation,
  // so unreachable from a real app". Both halves were wrong, and review caught
  // it. PE's format check (`d3d9_pe_device.cpp:11208`) compares
  // `Surface::GetDesc` formats, and `dxmt9c_surface_get_desc` reports the CORE
  // BACKING format -- A8R8G8B8 for a level of either a P8 or an A8P8 texture,
  // because both back onto the expansion. So `21 == 21` and the pair sails
  // through. (That misreport is a D3D9 parity break in its own right; see
  // specs/d3d9/gap.md.)
  //
  // And reaching it is far worse than an INVALIDCALL, because UpdateSurface is
  // a fire-and-forget chunk record (`D9C_COMMAND_RECORD_UPDATE_SURFACE`),
  // replayed asynchronously. A failed record does not become an HRESULT the app
  // sees: it is `commitChunkFail`, which on the engine-default offload lane
  // fail-stops the worker and poisons every later commit. That would turn a
  // call real D3D9 merely rejects into a process-lifetime wedge -- and D3D9-era
  // apps do probe by calling and checking the HRESULT.
  //
  // Falling through restores exactly the pre-fix behaviour for that exotic
  // pair (wrong pixels, app survives) while the ordinary matched pair still
  // takes the correct branch. Strictly no worse than before, for every input.
  if (src->ownerTex && dst->ownerTex && src->ownerTex->palettized && dst->ownerTex->palettized) {
    return dxmt9c_copy_palettized_subresource(src->ownerTex, src->ownerLevel, dst->ownerTex,
                                              dst->ownerLevel, srcRect, dstPoint)
               ? dxmt9::core::D3D_OK
               : dxmt9::core::D3DERR_INVALIDCALL;
  }
  // A40: standalone P8/A8P8 SYSTEMMEM offscreen -> palettized texture copies
  // index bytes into p8Levels and re-expands with dst's palette instead of
  // routing Format::P8 (BackendPixelFormat::Unknown) to GPU SurfaceCopy.
  if (!src->ownerTex && src->obj &&
      (src->obj->desc().format == dxmt9::core::Format::P8 ||
       src->obj->desc().format == dxmt9::core::Format::A8P8)) {
    const auto srcFmt = src->obj->desc().format;
    const bool matchedDst =
        dst->ownerTex && dst->ownerTex->palettized &&
        ((srcFmt == dxmt9::core::Format::P8 &&
          dst->ownerTex->d3dFormat == dxmt9::d3d9::devicec::resources_detail::kD3DFmtP8) ||
         (srcFmt == dxmt9::core::Format::A8P8 &&
          dst->ownerTex->d3dFormat == dxmt9::d3d9::devicec::resources_detail::kD3DFmtA8P8));
    if (!matchedDst || !dst->ownerTex->obj || !dst->ownerTex->obj->valid() ||
        dst->ownerLevel >= dst->ownerTex->p8Levels.size()) {
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    const auto& sDesc = src->obj->desc();
    const auto& dDesc = dst->ownerTex->obj->desc();
    const uint32_t mipLevels = std::max(1u, dDesc.levels);
    const uint32_t dstLevel = dDesc.type == dxmt9::core::TextureType::Cube
                                  ? dst->ownerLevel % mipLevels
                                  : dst->ownerLevel;
    const uint32_t dstW =
        dxmt9::d3d9::devicec::resources_detail::mipDimension(dDesc.width, dstLevel);
    const uint32_t dstH =
        dxmt9::d3d9::devicec::resources_detail::mipDimension(dDesc.height, dstLevel);
    const uint32_t texelBytes =
        dxmt9::d3d9::devicec::resources_detail::palettizedTexelBytes(dst->ownerTex->d3dFormat);
    if (srcRect &&
        (srcRect->left < 0 || srcRect->top < 0 || srcRect->right <= srcRect->left ||
         srcRect->bottom <= srcRect->top || static_cast<uint32_t>(srcRect->right) > sDesc.width ||
         static_cast<uint32_t>(srcRect->bottom) > sDesc.height)) {
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    if (dstPoint && (dstPoint->left < 0 || dstPoint->top < 0)) {
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    const uint32_t sx = srcRect ? static_cast<uint32_t>(srcRect->left) : 0u;
    const uint32_t sy = srcRect ? static_cast<uint32_t>(srcRect->top) : 0u;
    const uint32_t w =
        srcRect ? static_cast<uint32_t>(srcRect->right - srcRect->left) : sDesc.width;
    const uint32_t h =
        srcRect ? static_cast<uint32_t>(srcRect->bottom - srcRect->top) : sDesc.height;
    const uint32_t dx = dstPoint ? static_cast<uint32_t>(dstPoint->left) : 0u;
    const uint32_t dy = dstPoint ? static_cast<uint32_t>(dstPoint->top) : 0u;
    if (dx + w > dstW || dy + h > dstH) {
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    auto& dstIndices = dst->ownerTex->p8Levels[dst->ownerLevel];
    const size_t minDstBytes = static_cast<size_t>(dstW) * dstH * texelBytes;
    if (dstIndices.size() < minDstBytes) {
      dstIndices.assign(minDstBytes, 0u);
    }
    auto locked = src->obj->lockRect(nullptr, dxmt9::core::UsageReadOnly);
    if (!locked.data || locked.pitch == 0u) {
      return dxmt9::core::D3DERR_INVALIDCALL;
    }
    const size_t rowBytes = static_cast<size_t>(w) * texelBytes;
    for (uint32_t y = 0u; y < h; ++y) {
      const auto* srcRow = static_cast<const uint8_t*>(locked.data) +
                           static_cast<size_t>(sy + y) * locked.pitch +
                           static_cast<size_t>(sx) * texelBytes;
      auto* dstRow = dstIndices.data() + (static_cast<size_t>(dy + y) * dstW + dx) * texelBytes;
      std::memcpy(dstRow, srcRow, rowBytes);
    }
    src->obj->unlockRectReadOnly();
    if (!dst->ownerTex->isLevelLocked(dst->ownerLevel)) {
      dxmt9c_expand_palettized_subresource(dst->ownerTex, dst->ownerLevel);
    }
    return dxmt9::core::D3D_OK;
  }
  if ((src->ownerTex && src->ownerTex->palettized) ||
      (dst->ownerTex && dst->ownerTex->palettized)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }

  const dxmt9::core::Rect sourceArea =
      srcRect ? dxmt9::core::Rect{srcRect->left, srcRect->top, srcRect->right, srcRect->bottom}
              : dxmt9::core::Rect{};
  const int32_t dstX = dstPoint ? dstPoint->left : 0;
  const int32_t dstY = dstPoint ? dstPoint->top : 0;
  const int32_t hr =
      d->dev().updateSurface(src->obj, srcRect ? &sourceArea : nullptr, dst->obj, dstX, dstY);
  if (failed(hr)) {
    dxmt9DebugLog("device_update_surface failed src=%p dst=%p srcObj=%p dstObj=%p hr=0x%08x",
                  static_cast<void*>(src), static_cast<void*>(dst),
                  static_cast<void*>(src->obj.get()), static_cast<void*>(dst->obj.get()),
                  static_cast<std::uint32_t>(hr));
  }
  return hr;
}

extern "C" int32_t dxmt9c_device_update_texture(D9CDevice* d, D9CTexture* src, D9CTexture* dst) {
  DXMT9_DRAIN_OR_RETURN(d, "dxmt9c_device_update_texture");
  if (!d || !src || !dst) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  src->waitAllPendingUploads();
  dst->waitAllPendingUploads();
  if (src->palettized != dst->palettized) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  if (src->palettized && src->d3dFormat != dst->d3dFormat) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }

  if (!src->palettized) {
    dst->writtenLevelMask.store(~0ull, std::memory_order_release);
    return d->dev().updateTexture(src->obj, dst->obj);
  }
  if (!src->obj || !dst->obj || !src->obj->valid() || !dst->obj->valid()) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }

  // Palettized destinations are NOT routed through Device::updateTexture.
  //
  // A P8/A8P8 texture's Metal backing is not storage the app ever wrote —
  // it is a derived A8R8G8B8 expansion of (index shadow x that texture's
  // palette). Device::updateTexture would (a) queue a GPU SurfaceCopy of
  // the SOURCE's backing and (b) copy the source's expanded bytes into the
  // destination's CPU shadow. Both carry the SOURCE texture's palette,
  // which for a SYSTEMMEM staging texture is never set by the app and so
  // is still initPalettizedTexture's identity ramp (0xff010101,
  // 0xff020202, ...). The destination is then expanded again with its own
  // palette, so the same destination subresource receives two conflicting
  // full-subresource writes on two different submission paths: the
  // chunk-stream blit and the ResourceInitializer's deferred staging
  // upload. Nothing makes the correct one the last writer, and the
  // identity expansion wins often enough to be a ~45% flake
  // (specs/d3d9/gap.md, 2026-08-02). Re-adding just the SurfaceCopy on top
  // of this function reproduces it at 9/10, so the blit alone is the
  // sufficient cause.
  //
  // Copying indices and re-expanding with the DESTINATION's palette makes
  // the expansion the only writer, which is also the only semantically
  // correct source for the bytes.
  const size_t count = std::min(src->p8Levels.size(), dst->p8Levels.size());
  for (size_t subresource = 0; subresource < count; ++subresource) {
    dst->p8Levels[subresource] = src->p8Levels[subresource];
    const auto level = static_cast<uint32_t>(subresource);
    if (!dst->isLevelLocked(level)) {
      dxmt9c_expand_palettized_subresource(dst, level);
    }
  }
  return dxmt9::core::D3D_OK;
}
