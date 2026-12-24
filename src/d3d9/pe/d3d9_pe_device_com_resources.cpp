/* src/d3d9/pe/d3d9_pe_device_com_resources.cpp — D3D9DeviceImpl resource/swapchain cold COM methods. */

#include "d3d9_pe_device_impl.hpp"
#include "d3d9_pe_d3dkmt_shared.hpp"
#include "d3d9_pe_shader_bytecode_scan.hpp"
#include "d3d9_pe_stateblock_fault.hpp"
#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "wire/generated/d3d9_format_layout_tables.generated.hpp"
#include "wire/generated/d3d9_resource_copy_tables.generated.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

namespace {

#include "d3d9_pe_device_com_cold_helpers.inc.hpp"

#include "d3d9_pe_device_com_shader_validators.inc.hpp"

}  // namespace

namespace {
constexpr UINT kPeMaxTextureExtent = 16384u;
constexpr UINT kPeMaxVolumeExtent = 2048u;

void resolveWindowedPresentDefaults(D9CPresentParams& cpp, HWND effectiveHwnd,
                                    IDirect3D9* factory, UINT adapter) noexcept {
  if (cpp.windowed == 0u) return;
  if (cpp.backBufferWidth == 0u || cpp.backBufferHeight == 0u) {
    RECT r{};
    const bool haveRect = effectiveHwnd && GetClientRect(effectiveHwnd, &r) != FALSE;
    const uint32_t clientW =
        (haveRect && r.right > r.left) ? static_cast<uint32_t>(r.right - r.left) : 8u;
    const uint32_t clientH =
        (haveRect && r.bottom > r.top) ? static_cast<uint32_t>(r.bottom - r.top) : 8u;
    if (cpp.backBufferWidth == 0u) cpp.backBufferWidth = clientW;
    if (cpp.backBufferHeight == 0u) cpp.backBufferHeight = clientH;
  }
  if (cpp.backBufferFormat == static_cast<uint32_t>(D3DFMT_UNKNOWN)) {
    D3DFORMAT resolved = D3DFMT_X8R8G8B8;
    if (factory) {
      D3DDISPLAYMODE dm{};
      if (SUCCEEDED(factory->GetAdapterDisplayMode(adapter, &dm)) && dm.Format != D3DFMT_UNKNOWN) {
        resolved = dm.Format;
      }
    }
    cpp.backBufferFormat = static_cast<uint32_t>(resolved);
  }
}

void noteSurfaceOwnerTextureInBatch(IDirect3DDevice9* device,
                                    PeProductionSemanticBatchOwner* owner,
                                    IDirect3DSurface9* surface) noexcept {
  if (!device || !owner || !surface) return;
  IUnknown* container = nullptr;
  if (SUCCEEDED(surface->GetContainer(IID_IDirect3DBaseTexture9,
                                      reinterpret_cast<void**>(&container))) &&
      container) {
    auto* tex = static_cast<IDirect3DBaseTexture9*>(container);
    D3D9PeValidatedTexture validatedTex{};
    if (SUCCEEDED(D3D9PeValidateTexture(tex, device, &validatedTex))) {
      owner->noteSurfaceOwnerTexture(validatedTex.wire());
    }
    container->Release();
  }
}

inline uint32_t userMemoryBytesPerPixel(D3DFORMAT fmt) noexcept {
  const auto info = dxmt9::d3d9::generated::lookupD3d9FormatLayout(static_cast<std::uint32_t>(fmt));
  if (!info.has_value() || info->compressed || info->blockWidth != 1u || info->blockHeight != 1u) {
    return 0u;
  }
  return info->blockBytes;
}

HCURSOR createWin32CursorFromSurface(UINT xHotSpot, UINT yHotSpot, UINT width, UINT height,
                                     const uint8_t* srcBits, INT srcPitch) noexcept {
  if (width == 0u || height == 0u || width > 1024u || height > 1024u || !srcBits ||
      srcPitch <= 0) {
    return nullptr;
  }
  const size_t rowBytes = static_cast<size_t>(width) * sizeof(uint32_t);
  if (static_cast<size_t>(srcPitch) < rowBytes) {
    return nullptr;
  }
  try {
    std::vector<uint32_t> colorPixels(static_cast<size_t>(width) * static_cast<size_t>(height), 0u);
    const size_t maskRowBytes = ((static_cast<size_t>(width) + 15u) / 16u) * 2u;
    std::vector<uint8_t> maskBytes(maskRowBytes * static_cast<size_t>(height), 0u);
    for (UINT row = 0u; row < height; ++row) {
      const uint8_t* srcRow = srcBits + static_cast<size_t>(row) * static_cast<size_t>(srcPitch);
      uint32_t* dstRow = colorPixels.data() + static_cast<size_t>(row) * static_cast<size_t>(width);
      std::memcpy(dstRow, srcRow, rowBytes);
      uint8_t* maskRow = maskBytes.data() + static_cast<size_t>(row) * maskRowBytes;
      for (UINT col = 0u; col < width; ++col) {
        if ((dstRow[col] & 0xFF000000u) == 0u) {
          maskRow[col >> 3u] |= static_cast<uint8_t>(0x80u >> (col & 7u));
        }
      }
    }
    HBITMAP hbmMask = ::CreateBitmap(static_cast<int>(width), static_cast<int>(height), 1, 1,
                                     maskBytes.data());
    HBITMAP hbmColor = ::CreateBitmap(static_cast<int>(width), static_cast<int>(height), 1, 32,
                                      colorPixels.data());
    HCURSOR cursor = nullptr;
    if (hbmMask && hbmColor) {
      ICONINFO info{};
      info.fIcon = FALSE;
      info.xHotspot = std::min(xHotSpot, width - 1u);
      info.yHotspot = std::min(yHotSpot, height - 1u);
      info.hbmMask = hbmMask;
      info.hbmColor = hbmColor;
      cursor = reinterpret_cast<HCURSOR>(::CreateIconIndirect(&info));
    }
    if (hbmMask) {
      ::DeleteObject(hbmMask);
    }
    if (hbmColor) {
      ::DeleteObject(hbmColor);
    }
    return cursor;
  } catch (...) {
    return nullptr;
  }
}

DWORD seedTextureLevelCount(UINT levels, DWORD usage, UINT w, UINT h, UINT d) noexcept {
  return dxmt9::d3d9::generated::seedTextureLevelCount(levels, static_cast<uint32_t>(usage), w, h,
                                                       d);
}

uint32_t maskSurfaceUsage(DWORD usage) noexcept {
  constexpr uint32_t kMask = D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL | D3DUSAGE_WRITEONLY |
                             D3DUSAGE_DYNAMIC | D3DUSAGE_AUTOGENMIPMAP;
  return static_cast<uint32_t>(usage) & kMask;
}

D9CSurfaceDesc makeSeededTextureDesc(uint32_t rtype, UINT w, UINT h, UINT d, DWORD usage,
                                     D3DFORMAT fmt, D3DPOOL pool) noexcept {
  D9CSurfaceDesc desc{};
  desc.format = static_cast<uint32_t>(fmt);
  desc.resourceType = rtype;
  desc.usage = maskSurfaceUsage(usage);
  desc.pool = static_cast<uint32_t>(pool);
  desc.width = w;
  desc.height = h;
  desc.depth = d;
  return desc;
}

D9CSurfaceDesc makeSeededSurfaceDesc(UINT w, UINT h, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                     D3DMULTISAMPLE_TYPE ms, DWORD msQual = 0u) noexcept {
  D9CSurfaceDesc desc{};
  desc.format = static_cast<uint32_t>(fmt);
  desc.resourceType = D3DRTYPE_SURFACE;
  desc.usage = maskSurfaceUsage(usage);
  desc.pool = static_cast<uint32_t>(pool);
  desc.multiSampleType = static_cast<uint32_t>(ms);
  desc.multiSampleQuality = (ms == D3DMULTISAMPLE_NONE) ? 0u : msQual;
  desc.width = w;
  desc.height = h;
  desc.depth = 1u;
  return desc;
}
}  // namespace

UINT STDMETHODCALLTYPE D3D9DeviceImpl::GetAvailableTextureMem() noexcept {
  dxmt9DeviceDebugLog("device_get_available_texture_mem device=%p", this);
  // Wine base_vidmem_accounting_policy: report a pseudo-budget that
  // decreases with each large allocation, capped by d3d9.maxAvailableMemory
  // (R-CORE-2.9, clamped 64..4095 MiB to prevent 32-bit overflow).
  const std::uint64_t usedBytes = vidmemBytesUsedShadow_.load(std::memory_order_relaxed);
  const UINT value = static_cast<UINT>(dxmt9::util::computeAvailableTextureMem(
      dxmt9::util::runtimeConfig().maxAvailableMemoryMiB, usedBytes));
  dxmt9DeviceDebugLog("device_get_available_texture_mem -> %u (0x%x) used=%llu", value,
                      (unsigned)value, (unsigned long long)usedBytes);
  return value;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::EvictManagedResources() noexcept {
  // stub: Wine returns S_OK; Apple GPUs have unified memory, manual eviction is not exposed.
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetDirect3D(IDirect3D9** ppD3D) noexcept {
  if (!ppD3D) return D3DERR_INVALIDCALL;
  factory_->AddRef();
  *ppD3D = static_cast<IDirect3D9*>(factory_);
  dxmt9DeviceDebugLog("device_get_direct3d this=%p -> factory=%p", this,
                      static_cast<void*>(*ppD3D));
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetDeviceCaps(D3DCAPS9* pCaps) noexcept {
  if (!pCaps) return D3DERR_INVALIDCALL;
  if (factory_) {
    return factory_->GetDeviceCaps(adapter_, deviceType_, pCaps);
  }
  D9CCaps cc{};
  HRESULT hr = hr32(dxmt9c_device_get_caps(dev_, &cc));
  if (SUCCEEDED(hr)) {
    FillD3DCaps9(cc, pCaps);
    pCaps->DeviceType = deviceType_;
    dxmt9DeviceDebugLog(
        "device_get_caps -> vs=0x%08x ps=0x%08x maxTex=%ux%u maxRT=%u maxLights=%u maxStreams=%u "
        "maxAniso=%u intervals=0x%x devCaps=0x%x rasterCaps=0x%x texCaps=0x%x textureOpCaps=0x%x",
        (unsigned)pCaps->VertexShaderVersion, (unsigned)pCaps->PixelShaderVersion,
        (unsigned)pCaps->MaxTextureWidth, (unsigned)pCaps->MaxTextureHeight,
        (unsigned)pCaps->NumSimultaneousRTs, (unsigned)pCaps->MaxActiveLights,
        (unsigned)pCaps->MaxStreams, (unsigned)pCaps->MaxAnisotropy,
        (unsigned)pCaps->PresentationIntervals, (unsigned)pCaps->DevCaps,
        (unsigned)pCaps->RasterCaps, (unsigned)pCaps->TextureCaps, (unsigned)pCaps->TextureOpCaps);
  } else {
    dxmt9DeviceDebugLog("device_get_caps -> hr=0x%08x", (unsigned)hr);
  }
  return hr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetDisplayMode(UINT sc, D3DDISPLAYMODE* pMode) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pMode) return D3DERR_INVALIDCALL;
  dxmt9DeviceDebugLog("device_get_display_mode device=%p sc=%u", this, sc);
  D9CSwapChain* chain = borrowSwapChainHandle(sc);
  if (!chain) {
    return D3DERR_INVALIDCALL;
  }
  D9CPresentParams cpp{};
  const HRESULT hr = hr32(dxmt9c_swapchain_get_present_params(chain, &cpp));
  if (FAILED(hr)) {
    dxmt9DeviceDebugLog("device_get_display_mode -> hr=0x%08x", (unsigned)hr);
    return hr;
  }
  if (cpp.windowed && factory_ && SUCCEEDED(factory_->GetAdapterDisplayMode(adapter_, pMode))) {
    dxmt9DeviceDebugLog("device_get_display_mode (windowed) -> %ux%u fmt=%u hz=%u", pMode->Width,
                        pMode->Height, (unsigned)pMode->Format, pMode->RefreshRate);
    return S_OK;
  }
  pMode->Width = cpp.backBufferWidth;
  pMode->Height = cpp.backBufferHeight;
  pMode->RefreshRate = cpp.fullScreenRefreshRateHz;
  pMode->Format = exposeAdapterDisplayFormat(static_cast<D3DFORMAT>(cpp.backBufferFormat));
  dxmt9DeviceDebugLog("device_get_display_mode -> %ux%u fmt=%u hz=%u", pMode->Width, pMode->Height,
                      (unsigned)pMode->Format, pMode->RefreshRate);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE
D3D9DeviceImpl::GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* pParams) noexcept {
  if (!pParams) return D3DERR_INVALIDCALL;
  pParams->AdapterOrdinal = adapter_;
  pParams->DeviceType = deviceType_;
  pParams->hFocusWindow = creationWindow_;
  pParams->BehaviorFlags = behaviorFlags_;
  return S_OK;
}

void D3D9DeviceImpl::resetCursorState() noexcept {
  HCURSOR cursor = semanticRecorderState_
                       ? static_cast<HCURSOR>(semanticRecorderState_->cursorHandle)
                       : nullptr;
  if (cursor && ::GetCursor() == cursor) {
    ::SetCursor(nullptr);
  }
  if (cursor) {
    ::DestroyCursor(cursor);
    semanticRecorderState_->cursorHandle = nullptr;
  }
  cursorVisible_ = false;
  cursorSurfaceSet_ = false;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetCursorProperties(UINT x, UINT y,
                                                              IDirect3DSurface9* surface) noexcept {
  dxmt9DeviceDebugLog("device_set_cursor_properties device=%p x=%u y=%u surface=%p", this, x, y,
                      surface);
  if (!surface) {
    return D3DERR_INVALIDCALL;
  }
  D3DSURFACE_DESC desc{};
  const HRESULT hr = surface->GetDesc(&desc);
  if (FAILED(hr)) {
    return hr;
  }
  const auto isPowerOfTwo = [](UINT value) noexcept -> bool {
    return value != 0 && (value & (value - 1u)) == 0;
  };
  if (desc.Format != D3DFMT_A8R8G8B8 || !isPowerOfTwo(desc.Width) || !isPowerOfTwo(desc.Height)) {
    return D3DERR_INVALIDCALL;
  }
  // Lock before acquiring PeRecorderGuard: LockRect may flush the PE recorder
  // and take recorderMutex under D3DCREATE_MULTITHREADED.
  D3DLOCKED_RECT locked{};
  const HRESULT lockHr = surface->LockRect(&locked, nullptr, D3DLOCK_READONLY);
  if (FAILED(lockHr)) return lockHr;
  const HCURSOR newCursor = createWin32CursorFromSurface(
      x, y, desc.Width, desc.Height, static_cast<const uint8_t*>(locked.pBits), locked.Pitch);
  const HRESULT unlockHr = surface->UnlockRect();
  if (FAILED(unlockHr)) {
    if (newCursor) ::DestroyCursor(newCursor);
    return unlockHr;
  }
  if (!newCursor) return D3DERR_INVALIDCALL;

  // Publish only a complete replacement. Win32 must stop using the old
  // cursor before its handle can be destroyed.
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!semanticRecorderState_) {
    ::DestroyCursor(newCursor);
    return D3DERR_INVALIDCALL;
  }
  const HCURSOR oldCursor = static_cast<HCURSOR>(semanticRecorderState_->cursorHandle);
  semanticRecorderState_->cursorHandle = newCursor;
  cursorSurfaceSet_ = true;
  if (cursorVisible_) ::SetCursor(newCursor);
  if (oldCursor) ::DestroyCursor(oldCursor);
  return S_OK;
}

void STDMETHODCALLTYPE D3D9DeviceImpl::SetCursorPosition(int x, int y, DWORD flags) noexcept {
  (void)flags;
  dxmt9DeviceDebugLog("device_set_cursor_position device=%p x=%d y=%d flags=0x%x", this, x, y,
                      (unsigned)flags);
  POINT cur{};
  if (!::GetCursorPos(&cur) || cur.x != x || cur.y != y) {
    ::SetCursorPos(x, y);
  }
}

BOOL STDMETHODCALLTYPE D3D9DeviceImpl::ShowCursor(BOOL show) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_show_cursor device=%p show=%u", this, (unsigned)show);
  if (!cursorSurfaceSet_) {
    return FALSE;
  }
  const BOOL previous = cursorVisible_ ? TRUE : FALSE;
  cursorVisible_ = show ? true : false;
  if (semanticRecorderState_ && semanticRecorderState_->cursorHandle) {
    ::SetCursor(cursorVisible_ ? static_cast<HCURSOR>(semanticRecorderState_->cursorHandle)
                               : nullptr);
  }
  return previous;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateAdditionalSwapChain(
    D3DPRESENT_PARAMETERS* pPP, IDirect3DSwapChain9** ppSC) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pPP || !ppSC) return D3DERR_INVALIDCALL;
  *ppSC = nullptr;
  // D3D9 spec: additional swap chains must be windowed.
  if (!pPP->Windowed) return D3DERR_INVALIDCALL;
  // Present-parameter validation (same rule as CreateDevice / Reset):
  // invalid swap effect, BackBufferCount over the cap, COPY with > 1
  // back buffer, and undocumented presentation intervals are rejected
  // with D3DERR_INVALIDCALL before any swap chain is created.
  if (const HRESULT vhr =
          pePresentParamsHResult(pPP->SwapEffect, pPP->BackBufferCount, pPP->PresentationInterval,
                                 pPP->MultiSampleType, pPP->MultiSampleQuality, extended_);
      FAILED(vhr)) {
    return vhr;
  }
  D9CPresentParams cpp{};
  cpp.backBufferWidth = pPP->BackBufferWidth;
  cpp.backBufferHeight = pPP->BackBufferHeight;
  cpp.backBufferFormat = (uint32_t)pPP->BackBufferFormat;
  cpp.backBufferCount = dxmt9::d3d9::generated::effectiveBackBufferCountWithExtraFrontbuffer(
      static_cast<std::uint32_t>(pPP->SwapEffect), pPP->BackBufferCount,
      dxmt9::util::runtimeConfig().extraFrontbuffer);
  cpp.multiSampleType = (uint32_t)pPP->MultiSampleType;
  cpp.multiSampleQuality = pPP->MultiSampleQuality;
  cpp.swapEffect = (uint32_t)pPP->SwapEffect;
  // Wine d3d9: when the caller leaves hDeviceWindow NULL the
  // swap-chain inherits the device's focus window (the one that
  // owns the device). IDirect3DSwapChain9::GetPresentParameters
  // then reports the resolved window — see
  // test_additional_swapchain_backbuffer_bounds line 475.
  HWND effectiveDeviceWindow = pPP->hDeviceWindow ? pPP->hDeviceWindow : creationWindow_;
  cpp.deviceWindow = (uint64_t)(uintptr_t)effectiveDeviceWindow;
  cpp.windowed = pPP->Windowed ? 1u : 0u;
  cpp.enableAutoDepthStencil = pPP->EnableAutoDepthStencil ? 1u : 0u;
  cpp.autoDepthStencilFormat = (uint32_t)pPP->AutoDepthStencilFormat;
  cpp.flags = pPP->Flags;
  cpp.fullScreenRefreshRateHz = pPP->FullScreen_RefreshRateInHz;
  cpp.presentationInterval = pPP->PresentationInterval;
  resolveWindowedPresentDefaults(cpp, effectiveDeviceWindow, factory_, adapter_);
  if (cpp.backBufferWidth == 0u || cpp.backBufferHeight == 0u ||
      cpp.backBufferWidth > kPeMaxTextureExtent || cpp.backBufferHeight > kPeMaxTextureExtent) {
    return D3DERR_INVALIDCALL;
  }
  D3D9PeWsiBinding wsiBinding = dxmt9PeAcquireWsiBinding(effectiveDeviceWindow);
  if (!dxmt9::wsi::validAdoptionCandidate(wsiBinding)) {
    return D3DERR_NOTAVAILABLE;
  }
  D9CSwapChain* sc = dxmt9c_device_create_additional_swap_chain(dev_, &cpp);
  if (!sc) {
    dxmt9PeReleaseWsiBindingAfterQuiescence(wsiBinding);
    return D3DERR_INVALIDCALL;
  }
  if (FAILED(dxmt9PeAdoptWsiBinding(sc, wsiBinding))) {
    dxmt9PeReleaseWsiBindingAfterQuiescence(wsiBinding);
    dxmt9c_swapchain_release(sc);
    return D3DERR_NOTAVAILABLE;
  }
  *ppSC = CreatePeSwapChain(sc, this, presentationContext(), extended_, pPP->Flags,
                            std::move(wsiBinding));
  if (!*ppSC) {
    dxmt9c_swapchain_release(sc);
    return E_OUTOFMEMORY;
  }
  // Wine d3d9 post-create mutation of pPP (additional swapchain only):
  //   * BackBufferCount=0 normalises to 1 (clamped to a documented
  //     minimum) and is written back to the caller's struct.
  //   * hDeviceWindow is cleared on the additional swapchain's view
  //     of the present parameters — the swapchain's internal record
  //     still stores the device's focus window (which
  //     IDirect3DSwapChain9::GetPresentParameters reports), but the
  //     mutated pPP struct visible to the caller has hDeviceWindow
  //     zeroed.
  // Tests: test_additional_swapchain_backbuffer_bounds at
  // tests/conformance/d3d9/d3d9_conformance_swapchain.c:443-444.
  D9CPresentParams actualPp = cpp;
  if (SUCCEEDED(hr32(dxmt9c_swapchain_get_present_params(sc, &actualPp)))) {
    pPP->BackBufferWidth = actualPp.backBufferWidth;
    pPP->BackBufferHeight = actualPp.backBufferHeight;
    pPP->BackBufferFormat = static_cast<D3DFORMAT>(actualPp.backBufferFormat);
  }
  pPP->BackBufferCount = peNormalizeBackBufferCount(pPP->BackBufferCount);
  pPP->hDeviceWindow = nullptr;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetSwapChain(UINT index,
                                                       IDirect3DSwapChain9** ppSC) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppSC) return D3DERR_INVALIDCALL;
  *ppSC = nullptr;
  // Wine dlls/d3d9/tests/device.c:1311,1446-1452: GetSwapChain exposes only
  // implicit swapchains, never additional swapchains.
  const UINT implicitCount =
      semanticRecorderState_ ? semanticRecorderState_->implicitSwapChainCount : 1u;
  if (!dxmt9::d3d9::generated::implicitSwapChainIndexValid(index, implicitCount)) {
    return D3DERR_INVALIDCALL;
  }
  if (auto it = swapchainWrappers_.find(index); it != swapchainWrappers_.end()) {
    it->second->AddRef();
    *ppSC = it->second;
    return S_OK;
  }
  D9CSwapChain* sc = dxmt9c_device_get_swap_chain(dev_, index);
  if (!sc) return D3DERR_INVALIDCALL;
  // index 0 = implicit swap chain; additional swap chains are
  // created with their own flags through CreateAdditionalSwapChain
  // and that path already sets the shadow. For lazy-created index-0
  // wrappers fall back to the device's captured implicit flags.
  const DWORD wrapperFlags = (index == 0) ? implicitSwapchainFlagsShadow_ : 0;
  auto* wrapper =
      CreatePeSwapChain(sc, this, presentationContext(), extended_, wrapperFlags, {}, index == 0);
  if (!wrapper) {
    dxmt9c_swapchain_release(sc);
    return E_OUTOFMEMORY;
  }
  IDirect3DSwapChain9* canonical = nullptr;
  const auto insertStatus = D3D9PeCanonicalizeComCacheInsertion<D3D9PeSwapChainCacheCredit>(
      swapchainWrappers_, index, static_cast<IDirect3DSwapChain9*>(wrapper), &canonical);
  if (insertStatus == D3D9PeComCacheInsertStatus::OutOfMemory) {
    return E_OUTOFMEMORY;
  }
  if (insertStatus == D3D9PeComCacheInsertStatus::Failed) {
    return D3DERR_INVALIDCALL;
  }
  *ppSC = canonical;
  return S_OK;
}

UINT STDMETHODCALLTYPE D3D9DeviceImpl::GetNumberOfSwapChains() noexcept {
  return semanticRecorderState_ ? semanticRecorderState_->implicitSwapChainCount : 1u;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::Reset(D3DPRESENT_PARAMETERS* pPP) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pPP) return D3DERR_INVALIDCALL;
  // Present-parameter validation (same rule as CreateDevice): invalid
  // swap effect, BackBufferCount over the cap, COPY with > 1 back
  // buffer, and undocumented presentation intervals are rejected with
  // D3DERR_INVALIDCALL before any device state is torn down.
  if (const HRESULT vhr =
          pePresentParamsHResult(pPP->SwapEffect, pPP->BackBufferCount, pPP->PresentationInterval,
                                 pPP->MultiSampleType, pPP->MultiSampleQuality, extended_);
      FAILED(vhr)) {
    return vhr;
  }
  if (!dxmt9PeSupportsFullscreen(factory_, adapter_, *pPP, nullptr)) {
    if (dxmt9::d3d9::generated::resetFailureEntersNotReset(extended_)) deviceNotReset_ = true;
    return D3DERR_INVALIDCALL;
  }
  // Reset is the recovery edge for effect-unknown recorder failures. Keep
  // this injectable point before any flush, release, WSI adoption, or core
  // reset work so a failed probe cannot partially tear down the device.
  std::int32_t injectedFaultHr = 0;
  if (dxmt9PeConsumeRecorderFault(PeRecorderFaultPoint::Reset, injectedFaultHr)) {
    return static_cast<HRESULT>(injectedFaultHr);
  }
  D9CPresentParams cpp{};
  cpp.backBufferWidth = pPP->BackBufferWidth;
  cpp.backBufferHeight = pPP->BackBufferHeight;
  cpp.backBufferFormat = (uint32_t)pPP->BackBufferFormat;
  cpp.backBufferCount = dxmt9::d3d9::generated::effectiveBackBufferCountWithExtraFrontbuffer(
      static_cast<std::uint32_t>(pPP->SwapEffect), pPP->BackBufferCount,
      dxmt9::util::runtimeConfig().extraFrontbuffer);
  cpp.multiSampleType = (uint32_t)pPP->MultiSampleType;
  cpp.multiSampleQuality = pPP->MultiSampleQuality;
  cpp.swapEffect = (uint32_t)pPP->SwapEffect;
  HWND effectiveDeviceWindow = pPP->hDeviceWindow ? pPP->hDeviceWindow : creationWindow_;
  cpp.deviceWindow = (uint64_t)(uintptr_t)effectiveDeviceWindow;
  cpp.windowed = pPP->Windowed ? 1u : 0u;
  cpp.enableAutoDepthStencil = pPP->EnableAutoDepthStencil ? 1u : 0u;
  cpp.autoDepthStencilFormat = (uint32_t)pPP->AutoDepthStencilFormat;
  cpp.flags = pPP->Flags;
  cpp.fullScreenRefreshRateHz = pPP->FullScreen_RefreshRateInHz;
  cpp.presentationInterval = pPP->PresentationInterval;
  resolveWindowedPresentDefaults(cpp, effectiveDeviceWindow, factory_, adapter_);
  if (cpp.backBufferWidth == 0u || cpp.backBufferHeight == 0u ||
      cpp.backBufferWidth > kPeMaxTextureExtent || cpp.backBufferHeight > kPeMaxTextureExtent) {
    return D3DERR_INVALIDCALL;
  }
  const auto* const resetCmdRingHdr =
      semanticRecorderState_
          ? semanticRecorderState_->sharedCommandRingHeader.load(std::memory_order_acquire)
          : nullptr;
  const bool resetRingFailStop =
      resetCmdRingHdr != nullptr &&
      __atomic_load_n(&resetCmdRingHdr->failStop, __ATOMIC_ACQUIRE) != 0u;
  const HRESULT flushHr = flushPeRecorder(
      PeRecorderFlushReason::Reset,
      peRecorderResetDisposition(recorderState_.stateBlockTransaction.isPoisoned() ||
                                 resetRingFailStop));
  if (FAILED(flushHr)) return flushHr;
  // Release internal bound slots first so defaultPoolResourceRefs_ reflects
  // only user-held POOL_DEFAULT resources (test_reset_resources_policy), while
  // keeping implicit swapchain/backbuffer/auto-DS caches intact if Reset fails.
  releaseBoundSlots();
  // F-CORE-2.2: base D3D9 rejects Reset() with live user POOL_DEFAULT refs and
  // enters DEVICENOTRESET; D3D9Ex permits POOL_DEFAULT survival and never enters
  // DEVICENOTRESET.
  const auto liveDefault = defaultPoolResourceRefs_.load(std::memory_order_acquire);
  const bool resetBlocked =
      dxmt9::util::runtimeConfig().countLosableResources
          ? dxmt9::d3d9::generated::resetPoolDefaultBlocked(extended_, liveDefault)
          : dxmt9::util::generated::resetBlockedWithPolicy(extended_, liveDefault, false);
  if (resetBlocked) {
    if (!clearPeStateTracking()) {
      if (dxmt9::d3d9::generated::resetFailureEntersNotReset(extended_)) deviceNotReset_ = true;
      return D3DERR_DEVICELOST;
    }
    releaseRecordedStateBlockRefs();
    recorderState_.stateBlockTransaction.resetFailed();
    if (dxmt9::d3d9::generated::resetFailureEntersNotReset(extended_)) deviceNotReset_ = true;
    return D3DERR_INVALIDCALL;
  }
  const HRESULT prepHr = hr32(dxmt9c_device_prepare_reset(dev_));
  if (FAILED(prepHr)) {
    recorderState_.stateBlockTransaction.resetFailed();
    if (dxmt9::d3d9::generated::resetFailureEntersNotReset(extended_)) deviceNotReset_ = true;
    return prepHr;
  }
  D3D9PeWsiBinding candidate = dxmt9PeAcquireWsiBinding(effectiveDeviceWindow);
  if (!dxmt9::wsi::validAdoptionCandidate(candidate) ||
      FAILED(dxmt9PeAdoptDeviceWsiBinding(dev_, candidate))) {
    dxmt9PeReleaseWsiBindingAfterQuiescence(candidate);
    recorderState_.stateBlockTransaction.resetFailed();
    if (dxmt9::d3d9::generated::resetFailureEntersNotReset(extended_)) deviceNotReset_ = true;
    return D3DERR_NOTAVAILABLE;
  }
  D3D9PeWsiBinding oldBinding = std::move(implicitWsiBinding_);
  if (!clearPeStateTracking()) {
    if (SUCCEEDED(dxmt9PeAdoptDeviceWsiBinding(dev_, oldBinding))) {
      dxmt9PeReleaseWsiBindingAfterQuiescence(candidate);
      implicitWsiBinding_ = std::move(oldBinding);
    } else {
      dxmt9PeFinalizeDeviceAndReleaseWsiBinding(dev_, candidate);
      dxmt9PeReleaseWsiBindingAfterQuiescence(oldBinding);
      implicitWsiBinding_ = {};
    }
    recorderState_.stateBlockTransaction.resetFailed();
    if (dxmt9::d3d9::generated::resetFailureEntersNotReset(extended_)) deviceNotReset_ = true;
    return D3DERR_DEVICELOST;
  }
  invalidateImplicitCachesForReset(pPP->Flags);
  releaseRecordedStateBlockRefs();
  drainAllDeferredUnixReleasesLocked();
  const HRESULT hr = hr32(dxmt9c_device_reset(dev_, &cpp));
  if (SUCCEEDED(hr)) {
    dxmt9PeReleaseWsiBindingAfterQuiescence(oldBinding);
    implicitWsiBinding_ = std::move(candidate);
    setDeferredWsiState(effectiveDeviceWindow, false, pPP->Windowed != FALSE);
    recorderState_.stateBlockTransaction.resetSucceeded(d3d9PeReleaseStateBlockRef);
    deviceNotReset_ = false;
    inScene_ = false;
    resetCursorState();
    // reset_lockable_backbuffer_policy: capture the new
    // PresentParameters.Flags so future GetSwapChain wrapper
    // creations see the updated value.
    implicitSwapchainFlagsShadow_ = pPP->Flags;
    if (semanticRecorderState_) {
      semanticRecorderState_->enableAutoDepthStencil = cpp.enableAutoDepthStencil != 0u;
    }
    // T2: query the normalized swapchain present parameters so a 0x0 windowed
    // Reset mirrors the actual client-rect backbuffer dimensions (not 1x1).
    D9CPresentParams actualPp = cpp;
    if (D9CSwapChain* chain = dxmt9c_device_get_swap_chain(dev_, 0u)) {
      D9CPresentParams queried{};
      if (SUCCEEDED(hr32(dxmt9c_swapchain_get_present_params(chain, &queried)))) {
        actualPp = queried;
        pPP->BackBufferWidth = actualPp.backBufferWidth;
        pPP->BackBufferHeight = actualPp.backBufferHeight;
        pPP->BackBufferFormat = static_cast<D3DFORMAT>(actualPp.backBufferFormat);
        pPP->BackBufferCount = actualPp.backBufferCount;
      }
      dxmt9c_swapchain_release(chain);
    }
    resetPrimaryPresentStats();
    const uint32_t w = std::max<uint32_t>(1u, actualPp.backBufferWidth);
    const uint32_t h = std::max<uint32_t>(1u, actualPp.backBufferHeight);
    recorderState_.peState.maintenance().viewportShadow() = D9CViewport{0, 0, w, h, 0.0f, 1.0f};
    recorderState_.peState.maintenance().scissorShadow() = D9CRect{0, 0, (int32_t)w, (int32_t)h};
    recorderState_.peState.maintenance().pendingViewport() = false;
    recorderState_.peState.maintenance().pendingScissor() = false;
    if (!pPP->Windowed) {
      dxmt9PeApplyFullscreenWindowState(dev_, effectiveDeviceWindow,
                                        factory_ ? factory_->GetAdapterMonitor(adapter_) : nullptr,
                                        actualPp.backBufferWidth, actualPp.backBufferHeight,
                                        behaviorFlags_);
    } else {
      dxmt9PeRestoreFullscreenWindowState(dev_, effectiveDeviceWindow, behaviorFlags_);
      dxmt9PeApplyBorderlessWindowStyle(effectiveDeviceWindow);
    }
  } else {
    if (SUCCEEDED(dxmt9PeAdoptDeviceWsiBinding(dev_, oldBinding))) {
      dxmt9PeReleaseWsiBindingAfterQuiescence(candidate);
      implicitWsiBinding_ = std::move(oldBinding);
    } else {
      dxmt9PeFinalizeDeviceAndReleaseWsiBinding(dev_, candidate);
      dxmt9PeReleaseWsiBindingAfterQuiescence(oldBinding);
      implicitWsiBinding_ = {};
    }
    recorderState_.stateBlockTransaction.resetFailed();
    if (dxmt9::d3d9::generated::resetFailureEntersNotReset(extended_)) deviceNotReset_ = true;
  }

  return hr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetBackBuffer(UINT sc, UINT idx, D3DBACKBUFFER_TYPE type,
                                                        IDirect3DSurface9** ppS) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppS) return D3DERR_INVALIDCALL;
  *ppS = nullptr;
  dxmt9DeviceDebugLog("device_get_back_buffer device=%p sc=%u idx=%u", this, sc, idx);
  D9CSwapChain* chain = borrowSwapChainHandle(sc);
  if (!chain) return D3DERR_INVALIDCALL;
  // Wine d3d9 contract: device-level GetBackBuffer must return
  // the same COM wrapper as the matching swap-chain GetBackBuffer
  // for any (sc, idx), and idx >= BackBufferCount returns
  // D3DERR_INVALIDCALL with *ppS left NULL (already zeroed above).
  // Route directly through the cached swap-chain wrapper (which
  // validates idx against BackBufferCount) without a duplicate
  // dxmt9c_swapchain_get_present_params bridge crossing.
  IDirect3DSwapChain9* swapchain = nullptr;
  const HRESULT swapHr = GetSwapChain(sc, &swapchain);
  if (FAILED(swapHr) || !swapchain) return swapHr;
  const HRESULT bbHr = swapchain->GetBackBuffer(idx, type, ppS);
  swapchain->Release();
  if (sc == 0 && idx == 0 && SUCCEEDED(bbHr) && *ppS) {
    // Preserve the pre-existing cachedBackBuffer0_ alias used by
    // the rest of the device implementation (e.g. resetState
    // explicit-clear paths) without holding an extra reference
    // beyond the swap-chain cache.
    cachedBackBuffer0_ = *ppS;
  }
  return bbHr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetRasterStatus(UINT swapChain,
                                                          D3DRASTER_STATUS* p) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!p || swapChain != 0) {
    return D3DERR_INVALIDCALL;
  }
  // Synthesize a monotonically-advancing ScanLine so apps that VBlank-poll do
  // not spin forever. dxmt9 has no real per-line vblank signal from Metal;
  // the helper takes a per-call counter and the current backbuffer height.
  static std::atomic<uint64_t> rasterTick{0};
  uint32_t displayHeight = 0;
  D9CSwapChain* chain = borrowSwapChainHandle(swapChain);
  if (chain) {
    D9CPresentParams cpp{};
    if (SUCCEEDED(hr32(dxmt9c_swapchain_get_present_params(chain, &cpp)))) {
      displayHeight = cpp.backBufferHeight;
    }
  }
  const auto tick = rasterTick.fetch_add(1, std::memory_order_relaxed) + 1;
  const auto est = ::dxmt9::d3d9::computeRasterStatusEstimate(tick, displayHeight);
  memset(p, 0, sizeof(*p));
  p->ScanLine = est.scanLine;
  p->InVBlank = est.inVBlank ? TRUE : FALSE;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::SetDialogBoxMode(BOOL enableDialogs) noexcept {
  dxmt9DeviceDebugLog("device_set_dialog_box_mode device=%p enable=%u", this,
                      (unsigned)enableDialogs);
  // stub: Wine `wined3d_device_set_dialog_box_mode` returns WINED3D_OK
  // unconditionally — dialog-box mode requires Win32 user32/dwm primitives
  // that don't exist on macOS, but matching the Wine S_OK contract keeps
  // the conformance manifest aligned. Toggling has no observable effect.
  return S_OK;
}

void STDMETHODCALLTYPE D3D9DeviceImpl::SetGammaRamp(UINT swapChain, DWORD flags,
                                                    const D3DGAMMARAMP* ramp) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_set_gamma_ramp device=%p swapChain=%u flags=0x%x ramp=%p", this,
                      swapChain, (unsigned)flags, static_cast<const void*>(ramp));
  if (!ramp || swapChain >= GetNumberOfSwapChains()) return;
  // Byte-copy: D3DGAMMARAMP is a POD (3 * 256 * WORD). sizeof
  // is the safe shape regardless of any future struct growth.
  std::memcpy(&gammaRamp_, ramp, sizeof(D3DGAMMARAMP));
  if (dev_) {
    dxmt9c_device_set_gamma_ramp(dev_, reinterpret_cast<const uint16_t*>(ramp));
  }
}

void STDMETHODCALLTYPE D3D9DeviceImpl::GetGammaRamp(UINT swapChain, D3DGAMMARAMP* p) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_get_gamma_ramp device=%p swapChain=%u out=%p", this, swapChain,
                      static_cast<void*>(p));
  if (!p || swapChain >= GetNumberOfSwapChains()) return;
  std::memcpy(p, &gammaRamp_, sizeof(D3DGAMMARAMP));
}

namespace {

bool peFormatAllowedForCreation(IDirect3D9Ex* factory, UINT adapter, D3DDEVTYPE deviceType,
                                D3DRESOURCETYPE rtype, DWORD usage, D3DFORMAT fmt,
                                D3DPOOL pool) noexcept {
  constexpr DWORD kNonQueryUsageMask = D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL;
  const bool isDepth =
      dxmt9::d3d9::generated::isDepthStencilD3dFormat(static_cast<std::uint32_t>(fmt));
  if ((rtype == D3DRTYPE_VOLUMETEXTURE || rtype == D3DRTYPE_CUBETEXTURE) && isDepth) {
    return false;
  }
  constexpr D3DFORMAT kFmtP8 = static_cast<D3DFORMAT>(41u);
  constexpr D3DFORMAT kFmtA8P8 = static_cast<D3DFORMAT>(40u);
  if ((fmt == kFmtP8 || fmt == kFmtA8P8) && (usage & kNonQueryUsageMask) == 0u &&
      rtype != D3DRTYPE_SURFACE) {
    return true;
  }
  if (pool == D3DPOOL_SCRATCH && (usage & kNonQueryUsageMask) == 0u &&
      rtype != D3DRTYPE_SURFACE) {
    return true;
  }
  if (!factory) return true;
  // A37: exclude D3DUSAGE_AUTOGENMIPMAP from the creation format gate so
  // formats that report D3DOK_NOAUTOGEN (DXT1-5, A8, 32-bit float, ATI1/2)
  // still create single-level textures; peAutogenTextureCreationHResult
  // enforces volume/SYSTEMMEM/levels>1 rules right after.
  const DWORD queryUsage =
      usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL | D3DUSAGE_DYNAMIC);
  return SUCCEEDED(
      factory->CheckDeviceFormat(adapter, deviceType, D3DFMT_X8R8G8B8, queryUsage, rtype, fmt));
}

}  // namespace

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateTexture(UINT w, UINT h, UINT levels, DWORD usage,
                                                        D3DFORMAT fmt, D3DPOOL pool,
                                                        IDirect3DTexture9** ppTex,
                                                        HANDLE* psh) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppTex) return D3DERR_INVALIDCALL;
  *ppTex = nullptr;
  auto warnReject = [&](const char* reason, HRESULT hr) noexcept -> HRESULT {
    dxmt9::util::logf(dxmt9::util::LogLevel::Warn, "dxmt9-device",
                      "CreateTexture rejected (%s): size=%ux%u levels=%u usage=0x%x fmt=%u(0x%08x) "
                      "pool=%u psh=%p hr=0x%08x",
                      reason, w, h, levels, (unsigned)usage, (unsigned)fmt, (unsigned)fmt,
                      (unsigned)pool, static_cast<const void*>(psh), (unsigned)hr);
    return hr;
  };
  if (isUnknownFormat(fmt)) return warnReject("unknown_format", D3DERR_INVALIDCALL);
  if (w == 0u || h == 0u || w > kPeMaxTextureExtent || h > kPeMaxTextureExtent) {
    return warnReject("oversized_dimensions", D3DERR_INVALIDCALL);
  }
  if (!peFormatAllowedForCreation(factory_, adapter_, deviceType_, D3DRTYPE_TEXTURE, usage, fmt,
                                  pool)) {
    return warnReject("unsupported_format", D3DERR_INVALIDCALL);
  }
  const HRESULT autogenHr = peAutogenTextureCreationHResult(usage, pool, levels, false);
  if (FAILED(autogenHr)) return warnReject("autogen", autogenHr);
  const HRESULT levelHr = peTextureLevelCountHResult(std::min(w, h), std::max(w, h), levels);
  if (FAILED(levelHr)) return warnReject("levels", levelHr);
  const HRESULT poolHr = peResourcePoolUsageHResult(dxmt9::d3d9::generated::ResourceKind::Texture2D,
                                                    extended_, pool, usage);
  if (FAILED(poolHr)) return warnReject("pool_usage", poolHr);
  const HRESULT sharedHr = validateSharedHandleForTexture(extended_, psh, pool, levels, true);
  if (FAILED(sharedHr)) return warnReject("shared_handle", sharedHr);
  // T4 (D3D9Ex shared-handle, SYSTEMMEM partial): SYSTEMMEM 1-mip
  // 2D texture with pSharedHandle aliases caller-supplied memory.
  // Wine d3d9ex test_user_memory line 769-778 accepts arbitrary
  // widths/heights for this path; the only constraint is single
  // mip level (validateSharedHandleForTexture already enforced).
  // bytesPerPixel == 0 means "format we cannot alias" — reject.
  const bool useUserMemory = extended_ && psh && pool == D3DPOOL_SYSTEMMEM && levels == 1;
  void* userPtr = nullptr;
  int32_t userPitch = 0;
  if (useUserMemory) {
    const uint32_t bpp = userMemoryBytesPerPixel(fmt);
    if (bpp == 0) return D3DERR_INVALIDCALL;
    userPtr = *psh;
    userPitch = static_cast<int32_t>(bpp * w);
  }
  // F-CORE-3.3: enforce the non-Ex D3DPOOL_DEFAULT VRAM ceiling before
  // allocating Metal backing so apps that probe VRAM by allocating DEFAULT
  // textures until failure (e.g. Source Engine ComputeTextureMemorySize)
  // terminate cleanly with D3DERR_OUTOFVIDEOMEMORY instead of exhausting
  // 32-bit WoW64 address space. D3D9Ex and non-DEFAULT pools remain unbounded.
  const bool isDefaultPool = (pool == D3DPOOL_DEFAULT);
  const std::uint64_t chargedVidmemBytes =
      (!extended_ && isDefaultPool)
          ? static_cast<std::uint64_t>(w) * h * std::max<uint32_t>(1u, levels) * 4u
          : 0u;
  if (chargedVidmemBytes != 0u) {
    const std::uint64_t usedVidmemBytes = vidmemBytesUsedShadow_.load(std::memory_order_relaxed);
    if (!dxmt9::util::allowsDefaultPoolVidmemAlloc(
            extended_, isDefaultPool, dxmt9::util::runtimeConfig().maxAvailableMemoryMiB,
            usedVidmemBytes, chargedVidmemBytes)) {
      return warnReject("vidmem_budget", D3DERR_OUTOFVIDEOMEMORY);
    }
  }
  dxmt9DeviceDebugLog(
      "device_create_texture device=%p size=%ux%u levels=%u usage=0x%x fmt=%u pool=%u user=%p",
      this, w, h, levels, (unsigned)usage, (unsigned)fmt, (unsigned)pool, userPtr);
  uint64_t sharedValue = psh ? (uint64_t)(uintptr_t)*psh : 0;
  uint64_t* providerShared = extended_ && psh && pool == D3DPOOL_DEFAULT ? &sharedValue : nullptr;
  D9CWireObjectIdentity wireId{};
  D9CTexture* t = nullptr;
  std::uint32_t localKmtResource = 0u;
  bool machSharedHandled = false;
  // Cold adapter-scoped D3DKMT context kept out of D3D9DeviceImpl to preserve
  // the pinned PE device layout (19856 x64 / 18808 x86).
  static std::mutex gD3dkmtMutex;
  static dxmt9::d3d9::pe::PeD3dkmtContext* const gD3dkmtCtx =
      new dxmt9::d3d9::pe::PeD3dkmtContext();
  auto destroyLocalKmtTrampoline = +[](void*, std::uint32_t res) noexcept {
    if (res != 0u) {
      std::lock_guard lock(gD3dkmtMutex);
      gD3dkmtCtx->destroyLocalResource(res);
    }
  };
  bool d3dkmtReady = false;
  if (providerShared && factory_) {
    LUID luid{};
    if (SUCCEEDED(factory_->GetAdapterLUID(adapter_, &luid))) {
      std::lock_guard lock(gD3dkmtMutex);
      d3dkmtReady = gD3dkmtCtx->ensureInitialized(static_cast<std::uint32_t>(luid.LowPart),
                                                  static_cast<std::int32_t>(luid.HighPart));
    }
  }
  if (providerShared && d3dkmtReady) {
    if (sharedValue == 0u) {
      // Export D3D9Ex shared texture to DXMT (D3D11) via Mach bootstrap + D3DKMT.
      D9CSharedMachHandle machHandle{};
      machHandle.flags = 0u;
      t = dxmt9c_device_create_texture_shared_mach(dev_, w, h, levels, usage, (uint32_t)fmt,
                                                   (uint32_t)pool, &machHandle, &wireId);
      if (t) {
        std::uint32_t globalShare = 0u;
        bool exported = false;
        {
          std::lock_guard lock(gD3dkmtMutex);
          exported = gD3dkmtCtx->exportSharedTexture2D(
              w, h, levels, usage, static_cast<uint32_t>(fmt), machHandle.machPortName, globalShare,
              localKmtResource);
        }
        if (exported) {
          sharedValue = globalShare;
          machSharedHandled = true;
        } else {
          dxmt9c_texture_release(t);
          t = nullptr;
        }
      }
    } else {
      // Try importing as a DXMT (D3D11) D3DKMT shared texture first; if the handle is
      // an in-process/IOSurface token instead, fall back cleanly below.
      D9CSharedMachHandle machHandle{};
      dxmt9::d3d9::pe::DxmtD3d11Texture2dDesc1 dxmtDesc{};
      bool imported = false;
      {
        std::lock_guard lock(gD3dkmtMutex);
        imported = gD3dkmtCtx->importSharedTexture2D(static_cast<std::uint32_t>(sharedValue),
                                                     machHandle.machPortName, dxmtDesc);
      }
      if (imported) {
        machHandle.flags = 1u;
        t = dxmt9c_device_create_texture_shared_mach(dev_, w, h, levels, usage, (uint32_t)fmt,
                                                     (uint32_t)pool, &machHandle, &wireId);
        if (t) {
          machSharedHandled = true;
        }
      }
    }
  }
  if (!t) {
    t = dxmt9c_device_create_texture_shared(dev_, w, h, levels, usage, (uint32_t)fmt,
                                            (uint32_t)pool, providerShared, &wireId);
  }
  if (!t) return warnReject("provider_null", D3DERR_INVALIDCALL);
  const D9CSurfaceDesc seededDesc =
      makeSeededTextureDesc(D3DRTYPE_TEXTURE, w, h, 1u, usage, fmt, pool);
  const DWORD seededLevels = seedTextureLevelCount(levels, usage, w, h, 1u);
  *ppTex = CreatePeTexture(t, this, surfaceTextureContext(), userPtr, userPitch, &seededDesc,
                           seededLevels, &wireId, chargedVidmemBytes, localKmtResource,
                           localKmtResource != 0u ? destroyLocalKmtTrampoline : nullptr, nullptr);
  if (!*ppTex) {
    if (localKmtResource != 0u) destroyLocalKmtTrampoline(nullptr, localKmtResource);
    dxmt9c_texture_release(t);
    return E_OUTOFMEMORY;
  }
  if (providerShared && (machSharedHandled || sharedValue != 0u)) {
    *psh = (HANDLE)(uintptr_t)sharedValue;
  }
  D3D9PeValidatedTexture validatedTexture{};
  if (SUCCEEDED(
          D3D9PeValidateTexture(*ppTex, static_cast<IDirect3DDevice9*>(this), &validatedTexture))) {
  }
  // Wine base_vidmem_accounting_policy expects a strictly-decreasing
  // budget on non-Ex devices; ex_vidmem_accounting_policy expects
  // the value to stay roughly constant for D3D9Ex devices (the spec
  // reports an "unlimited" budget for Ex). Only charge non-Ex, and
  // credit back in ~D3D9TextureImpl so streaming sessions do not hit 0.
  if (chargedVidmemBytes != 0u) {
    vidmemBytesUsedShadow_.fetch_add(chargedVidmemBytes, std::memory_order_relaxed);
  }
  dxmt9DeviceDebugLog("device_create_texture -> texture=%p", *ppTex);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateVolumeTexture(UINT w, UINT h, UINT d, UINT levels,
                                                              DWORD usage, D3DFORMAT fmt,
                                                              D3DPOOL pool,
                                                              IDirect3DVolumeTexture9** ppTex,
                                                              HANDLE* psh) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppTex) return D3DERR_INVALIDCALL;
  *ppTex = nullptr;
  if (isUnknownFormat(fmt)) return D3DERR_INVALIDCALL;
  if (w == 0u || h == 0u || d == 0u || w > kPeMaxVolumeExtent || h > kPeMaxVolumeExtent ||
      d > kPeMaxVolumeExtent) {
    return D3DERR_INVALIDCALL;
  }
  if (!peFormatAllowedForCreation(factory_, adapter_, deviceType_, D3DRTYPE_VOLUMETEXTURE, usage,
                                  fmt, pool)) {
    return D3DERR_INVALIDCALL;
  }
  const HRESULT autogenHr = peAutogenTextureCreationHResult(usage, pool, levels, true);
  if (FAILED(autogenHr)) return autogenHr;
  const HRESULT levelHr =
      peTextureLevelCountHResult(std::min({w, h, d}), std::max({w, h, d}), levels);
  if (FAILED(levelHr)) return levelHr;
  const HRESULT poolHr = peResourcePoolUsageHResult(
      dxmt9::d3d9::generated::ResourceKind::VolumeTexture, extended_, pool, usage);
  if (FAILED(poolHr)) return poolHr;
  const HRESULT sharedHr = validateSharedHandleForTexture(extended_, psh, pool, levels, false);
  if (FAILED(sharedHr)) return sharedHr;
  dxmt9DeviceDebugLog(
      "device_create_volume_texture device=%p size=%ux%ux%u levels=%u usage=0x%x fmt=%u pool=%u",
      this, w, h, d, levels, (unsigned)usage, (unsigned)fmt, (unsigned)pool);
  uint64_t sharedValue = psh ? (uint64_t)(uintptr_t)*psh : 0;
  uint64_t* providerShared = extended_ && psh && pool == D3DPOOL_DEFAULT ? &sharedValue : nullptr;
  D9CWireObjectIdentity wireId{};
  D9CTexture* t = dxmt9c_device_create_volume_texture_shared(
      dev_, w, h, d, levels, usage, (uint32_t)fmt, (uint32_t)pool, providerShared, &wireId);
  if (!t) return D3DERR_INVALIDCALL;
  const D9CSurfaceDesc seededDesc =
      makeSeededTextureDesc(D3DRTYPE_VOLUMETEXTURE, w, h, d, usage, fmt, pool);
  const DWORD seededLevels = seedTextureLevelCount(levels, usage, w, h, d);
  *ppTex =
      CreatePeVolumeTexture(t, this, surfaceTextureContext(), &seededDesc, seededLevels, &wireId);
  if (!*ppTex) {
    dxmt9c_texture_release(t);
    return E_OUTOFMEMORY;
  }
  if (providerShared) *psh = (HANDLE)(uintptr_t)sharedValue;
  D3D9PeValidatedTexture validatedTexture{};
  if (SUCCEEDED(
          D3D9PeValidateTexture(*ppTex, static_cast<IDirect3DDevice9*>(this), &validatedTexture))) {
  }
  dxmt9DeviceDebugLog("device_create_volume_texture -> texture=%p", *ppTex);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateCubeTexture(UINT size, UINT levels, DWORD usage,
                                                            D3DFORMAT fmt, D3DPOOL pool,
                                                            IDirect3DCubeTexture9** ppTex,
                                                            HANDLE* psh) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppTex) return D3DERR_INVALIDCALL;
  *ppTex = nullptr;
  if (isUnknownFormat(fmt)) return D3DERR_INVALIDCALL;
  if (size == 0u || size > kPeMaxTextureExtent) return D3DERR_INVALIDCALL;
  if (!peFormatAllowedForCreation(factory_, adapter_, deviceType_, D3DRTYPE_CUBETEXTURE, usage, fmt,
                                  pool)) {
    return D3DERR_INVALIDCALL;
  }
  const HRESULT autogenHr = peAutogenTextureCreationHResult(usage, pool, levels, false);
  if (FAILED(autogenHr)) return autogenHr;
  const HRESULT levelHr = peTextureLevelCountHResult(size, size, levels);
  if (FAILED(levelHr)) return levelHr;
  const HRESULT poolHr = peResourcePoolUsageHResult(
      dxmt9::d3d9::generated::ResourceKind::CubeTexture, extended_, pool, usage);
  if (FAILED(poolHr)) return poolHr;
  const HRESULT sharedHr = validateSharedHandleForTexture(extended_, psh, pool, levels, false);
  if (FAILED(sharedHr)) return sharedHr;
  dxmt9DeviceDebugLog(
      "device_create_cube_texture device=%p size=%u levels=%u usage=0x%x fmt=%u pool=%u", this,
      size, levels, (unsigned)usage, (unsigned)fmt, (unsigned)pool);
  uint64_t sharedValue = psh ? (uint64_t)(uintptr_t)*psh : 0;
  uint64_t* providerShared = extended_ && psh && pool == D3DPOOL_DEFAULT ? &sharedValue : nullptr;
  D9CWireObjectIdentity wireId{};
  D9CTexture* t = dxmt9c_device_create_cube_texture_shared(dev_, size, levels, usage, (uint32_t)fmt,
                                                           (uint32_t)pool, providerShared, &wireId);
  if (!t) return D3DERR_INVALIDCALL;
  const D9CSurfaceDesc seededDesc =
      makeSeededTextureDesc(D3DRTYPE_CUBETEXTURE, size, size, 1u, usage, fmt, pool);
  const DWORD seededLevels = seedTextureLevelCount(levels, usage, size, size, 1u);
  *ppTex =
      CreatePeCubeTexture(t, this, surfaceTextureContext(), &seededDesc, seededLevels, &wireId);
  if (!*ppTex) {
    dxmt9c_texture_release(t);
    return E_OUTOFMEMORY;
  }
  if (providerShared) *psh = (HANDLE)(uintptr_t)sharedValue;
  D3D9PeValidatedTexture validatedTexture{};
  if (SUCCEEDED(
          D3D9PeValidateTexture(*ppTex, static_cast<IDirect3DDevice9*>(this), &validatedTexture))) {
  }
  dxmt9DeviceDebugLog("device_create_cube_texture -> texture=%p", *ppTex);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateVertexBuffer(UINT len, DWORD usage, DWORD fvf,
                                                             D3DPOOL pool,
                                                             IDirect3DVertexBuffer9** ppBuf,
                                                             HANDLE* psh) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppBuf || len == 0u) return D3DERR_INVALIDCALL;
  *ppBuf = nullptr;
  // F-CORE-1.3: validate pool/usage including SCRATCH rejection, DYNAMIC+MANAGED
  // rejection, and D3D9Ex D3DPOOL_MANAGED rejection on vertex buffers.
  const HRESULT poolHr = peResourcePoolUsageHResult(
      dxmt9::d3d9::generated::ResourceKind::VertexBuffer, extended_, pool, usage);
  if (FAILED(poolHr)) return poolHr;
  const HRESULT sharedHr = validateSharedHandleForBuffer(extended_, psh, pool);
  if (FAILED(sharedHr)) return sharedHr;
  dxmt9DeviceDebugLog("device_create_vertex_buffer device=%p len=%u usage=0x%x fvf=0x%x pool=%u",
                      this, len, (unsigned)usage, (unsigned)fvf, (unsigned)pool);
  uint64_t sharedValue = psh ? (uint64_t)(uintptr_t)*psh : 0;
  uint64_t* providerShared = extended_ && psh && pool == D3DPOOL_DEFAULT ? &sharedValue : nullptr;
  D9CWireObjectIdentity wireId{};
  D9CBuffer* b = dxmt9c_device_create_vertex_buffer_shared(dev_, len, usage, fvf, (uint32_t)pool,
                                                           providerShared, &wireId);
  if (!b) return D3DERR_INVALIDCALL;
  const D9CBufferDesc seededDesc{len, static_cast<uint32_t>(usage), static_cast<uint32_t>(pool),
                                 static_cast<uint32_t>(fvf), 0u};
  *ppBuf = CreatePeVertexBuffer(b, this, bufferContext(), &seededDesc, &wireId);
  if (!*ppBuf) {
    dxmt9c_buffer_release(b);
    return E_OUTOFMEMORY;
  }
  if (providerShared) *psh = (HANDLE)(uintptr_t)sharedValue;
  D3D9PeValidatedVertexBuffer validatedBuffer{};
  if (SUCCEEDED(D3D9PeValidateVertexBuffer(*ppBuf, static_cast<IDirect3DDevice9*>(this),
                                           &validatedBuffer))) {
  }
  dxmt9DeviceDebugLog("device_create_vertex_buffer -> buffer=%p", *ppBuf);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateIndexBuffer(UINT len, DWORD usage, D3DFORMAT fmt,
                                                            D3DPOOL pool,
                                                            IDirect3DIndexBuffer9** ppBuf,
                                                            HANDLE* psh) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppBuf) return D3DERR_INVALIDCALL;
  *ppBuf = nullptr;
  if (len == 0u || (fmt != D3DFMT_INDEX16 && fmt != D3DFMT_INDEX32)) {
    return D3DERR_INVALIDCALL;
  }
  // F-CORE-1.3: validate pool/usage including SCRATCH rejection, DYNAMIC+MANAGED
  // rejection, and D3D9Ex D3DPOOL_MANAGED rejection on index buffers.
  const HRESULT poolHr = peResourcePoolUsageHResult(
      dxmt9::d3d9::generated::ResourceKind::IndexBuffer, extended_, pool, usage);
  if (FAILED(poolHr)) return poolHr;
  const HRESULT sharedHr = validateSharedHandleForBuffer(extended_, psh, pool);
  if (FAILED(sharedHr)) return sharedHr;
  dxmt9DeviceDebugLog("device_create_index_buffer device=%p len=%u usage=0x%x fmt=%u pool=%u", this,
                      len, (unsigned)usage, (unsigned)fmt, (unsigned)pool);
  uint64_t sharedValue = psh ? (uint64_t)(uintptr_t)*psh : 0;
  uint64_t* providerShared = extended_ && psh && pool == D3DPOOL_DEFAULT ? &sharedValue : nullptr;
  D9CWireObjectIdentity wireId{};
  D9CBuffer* b = dxmt9c_device_create_index_buffer_shared(dev_, len, usage, (uint32_t)fmt,
                                                          (uint32_t)pool, providerShared, &wireId);
  if (!b) return D3DERR_INVALIDCALL;
  const D9CBufferDesc seededDesc{len, static_cast<uint32_t>(usage), static_cast<uint32_t>(pool), 0u,
                                 static_cast<uint32_t>(fmt)};
  *ppBuf = CreatePeIndexBuffer(b, this, bufferContext(), &seededDesc, &wireId);
  if (!*ppBuf) {
    dxmt9c_buffer_release(b);
    return E_OUTOFMEMORY;
  }
  if (providerShared) *psh = (HANDLE)(uintptr_t)sharedValue;
  D3D9PeValidatedIndexBuffer validatedBuffer{};
  if (SUCCEEDED(D3D9PeValidateIndexBuffer(*ppBuf, static_cast<IDirect3DDevice9*>(this),
                                          &validatedBuffer))) {
  }
  dxmt9DeviceDebugLog("device_create_index_buffer -> buffer=%p", *ppBuf);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateRenderTarget(UINT w, UINT h, D3DFORMAT fmt,
                                                             D3DMULTISAMPLE_TYPE ms, DWORD msQual,
                                                             BOOL lockable, IDirect3DSurface9** ppS,
                                                             HANDLE* psh) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppS) return D3DERR_INVALIDCALL;
  *ppS = nullptr;
  if (w == 0u || h == 0u || w > kPeMaxTextureExtent || h > kPeMaxTextureExtent ||
      isUnknownFormat(fmt)) {
    return D3DERR_INVALIDCALL;
  }
  // create_rt_ds_failure_policy: depth-stencil formats cannot be RTs
  // (backed by Lean 4 SSOT `isDepthStencilD3dFormat`, R-VERIF-34.3).
  if (dxmt9::d3d9::generated::isDepthStencilD3dFormat(static_cast<std::uint32_t>(fmt))) {
    return D3DERR_INVALIDCALL;
  }
  if (!peFormatAllowedForCreation(factory_, adapter_, deviceType_, D3DRTYPE_SURFACE,
                                  D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT)) {
    return D3DERR_INVALIDCALL;
  }
  const HRESULT sharedHr = validateSharedHandleForDefaultSurface(extended_, psh);
  if (FAILED(sharedHr)) return sharedHr;
  dxmt9DeviceDebugLog(
      "device_create_render_target device=%p size=%ux%u fmt=%u ms=%u msQual=%u lockable=%u", this,
      w, h, (unsigned)fmt, (unsigned)ms, (unsigned)msQual, (unsigned)lockable);
  // Wine d3d9 test_invalid_multisample: CreateRenderTarget probes
  // CheckDeviceMultiSampleType to validate the (sampleCount,
  // quality) pair before dispatching the allocation. Mapping:
  //   - D3DMULTISAMPLE_NONE + quality>=1 → INVALIDCALL
  //   - CheckDeviceMultiSampleType returns NOTAVAILABLE → INVALIDCALL
  //   - quality >= reportedLevels → INVALIDCALL
  // The backend allocator silently dropped quality, so the
  // quality-vs-reported check has to live at the PE boundary.
  if (ms == D3DMULTISAMPLE_NONE && msQual != 0) {
    return D3DERR_INVALIDCALL;
  }
  if (ms != D3DMULTISAMPLE_NONE && lockable != FALSE) {
    return D3DERR_INVALIDCALL;
  }
  if (ms != D3DMULTISAMPLE_NONE && factory_) {
    DWORD reportedQuality = 0;
    const HRESULT msHr = factory_->CheckDeviceMultiSampleType(
        adapter_, deviceType_, fmt, /*windowed=*/FALSE, ms, &reportedQuality);
    if (FAILED(msHr)) {
      return D3DERR_INVALIDCALL;
    }
    if (msQual >= reportedQuality) {
      return D3DERR_INVALIDCALL;
    }
  }
  uint64_t sh = psh ? (uint64_t)(uintptr_t)*psh : 0;
  uint64_t* providerShared = extended_ && psh ? &sh : nullptr;
  D9CWireObjectIdentity wireId{};
  D9CSurface* s = dxmt9c_device_create_render_target(
      dev_, w, h, (uint32_t)fmt, (uint32_t)ms, msQual, lockable ? 1u : 0u, providerShared, &wireId);
  if (!s) return D3DERR_INVALIDCALL;
  const D9CSurfaceDesc seededDesc =
      makeSeededSurfaceDesc(w, h, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, ms, msQual);
  *ppS = CreatePeSurface(s, this, nullptr, surfaceTextureContext(), true, nullptr, 0, &seededDesc,
                         &wireId);
  if (!*ppS) {
    dxmt9c_surface_release(s);
    return E_OUTOFMEMORY;
  }
  if (providerShared) *psh = (HANDLE)(uintptr_t)sh;
  dxmt9DeviceDebugLog("device_create_render_target -> surface=%p", *ppS);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateDepthStencilSurface(UINT w, UINT h, D3DFORMAT fmt,
                                                                    D3DMULTISAMPLE_TYPE ms,
                                                                    DWORD msQual, BOOL discard,
                                                                    IDirect3DSurface9** ppS,
                                                                    HANDLE* psh) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppS) return D3DERR_INVALIDCALL;
  *ppS = nullptr;
  if (w == 0u || h == 0u || w > kPeMaxTextureExtent || h > kPeMaxTextureExtent ||
      isUnknownFormat(fmt)) {
    return D3DERR_INVALIDCALL;
  }
  // create_rt_ds_failure_policy: only depth-stencil formats are valid
  // as a DS surface (backed by Lean 4 SSOT `isDepthStencilD3dFormat`, R-VERIF-34.3).
  if (!dxmt9::d3d9::generated::isDepthStencilD3dFormat(static_cast<std::uint32_t>(fmt))) {
    return D3DERR_INVALIDCALL;
  }
  if (!peFormatAllowedForCreation(factory_, adapter_, deviceType_, D3DRTYPE_SURFACE,
                                  D3DUSAGE_DEPTHSTENCIL, fmt, D3DPOOL_DEFAULT)) {
    return D3DERR_INVALIDCALL;
  }
  if (ms == D3DMULTISAMPLE_NONE && msQual != 0u) {
    return D3DERR_INVALIDCALL;
  }
  if (ms != D3DMULTISAMPLE_NONE && factory_) {
    DWORD reportedQuality = 0;
    const HRESULT msHr = factory_->CheckDeviceMultiSampleType(
        adapter_, deviceType_, fmt, /*windowed=*/FALSE, ms, &reportedQuality);
    if (FAILED(msHr) || msQual >= reportedQuality) {
      return D3DERR_INVALIDCALL;
    }
  }
  const HRESULT sharedHr = validateSharedHandleForDefaultSurface(extended_, psh);
  if (FAILED(sharedHr)) return sharedHr;
  dxmt9DeviceDebugLog(
      "device_create_depth_stencil_surface device=%p size=%ux%u fmt=%u ms=%u msQual=%u discard=%u",
      this, w, h, (unsigned)fmt, (unsigned)ms, (unsigned)msQual, (unsigned)discard);
  uint64_t sh = psh ? (uint64_t)(uintptr_t)*psh : 0;
  uint64_t* providerShared = extended_ && psh ? &sh : nullptr;
  D9CWireObjectIdentity wireId{};
  D9CSurface* s = dxmt9c_device_create_depth_stencil(
      dev_, w, h, (uint32_t)fmt, (uint32_t)ms, msQual, discard ? 1u : 0u, providerShared, &wireId);
  if (!s) return D3DERR_INVALIDCALL;
  const D9CSurfaceDesc seededDesc =
      makeSeededSurfaceDesc(w, h, D3DUSAGE_DEPTHSTENCIL, fmt, D3DPOOL_DEFAULT, ms, msQual);
  *ppS = CreatePeSurface(s, this, nullptr, surfaceTextureContext(), true, nullptr, 0, &seededDesc,
                         &wireId);
  if (!*ppS) {
    dxmt9c_surface_release(s);
    return E_OUTOFMEMORY;
  }
  if (providerShared) *psh = (HANDLE)(uintptr_t)sh;
  dxmt9DeviceDebugLog("device_create_depth_stencil_surface -> surface=%p", *ppS);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::UpdateSurface(IDirect3DSurface9* src, const RECT* srcRect,
                                                        IDirect3DSurface9* dst,
                                                        const POINT* dstPt) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_update_surface device=%p src=%p dst=%p srcRect=%s dstPt=%s", this,
                      src, dst, srcRect ? "<custom>" : "<full>", dstPt ? "<custom>" : "<origin>");
  // Wine d3d9 conformance (test_mipmap_surface_update_lock_policy):
  // UpdateSurface requires the source to be SYSTEMMEM, the
  // destination to be DEFAULT, matching formats, and the source
  // not be currently locked. wined3d's
  // device_update_surface validates all four invariants before
  // initiating the copy; mirroring them here keeps a malformed
  // call from generating an upload record.
  if (!src || !dst) {
    return D3DERR_INVALIDCALL;
  }
  D3D9PeValidatedSurface source{};
  D3D9PeValidatedSurface destination{};
  if (FAILED(D3D9PeValidateSurface(src, static_cast<IDirect3DDevice9*>(this), &source)) ||
      FAILED(D3D9PeValidateSurface(dst, static_cast<IDirect3DDevice9*>(this), &destination))) {
    return D3DERR_INVALIDCALL;
  }
  D3DSURFACE_DESC srcDesc{};
  D3DSURFACE_DESC dstDesc{};
  if (FAILED(src->GetDesc(&srcDesc)) || FAILED(dst->GetDesc(&dstDesc))) {
    return D3DERR_INVALIDCALL;
  }
  if (!dxmt9::d3d9::generated::isCopyOpPoolPairValid(
          dxmt9::d3d9::generated::CopyOpKind::UpdateSurface,
          static_cast<std::uint32_t>(srcDesc.Pool), static_cast<std::uint32_t>(dstDesc.Pool))) {
    return D3DERR_INVALIDCALL;
  }
  if (srcDesc.Format != dstDesc.Format) {
    return D3DERR_INVALIDCALL;
  }
  if (srcDesc.MultiSampleType != D3DMULTISAMPLE_NONE ||
      dstDesc.MultiSampleType != D3DMULTISAMPLE_NONE) {
    return D3DERR_INVALIDCALL;
  }
  if (source.localMetadata() != 0u || destination.localMetadata() != 0u) {
    return D3DERR_INVALIDCALL;
  }
  if (srcRect) {
    if (srcRect->left < 0 || srcRect->top < 0 || srcRect->right <= srcRect->left ||
        srcRect->bottom <= srcRect->top || static_cast<UINT>(srcRect->right) > srcDesc.Width ||
        static_cast<UINT>(srcRect->bottom) > srcDesc.Height) {
      return D3DERR_INVALIDCALL;
    }
  }
  {
    const UINT copyW = srcRect ? static_cast<UINT>(srcRect->right - srcRect->left) : srcDesc.Width;
    const UINT copyH = srcRect ? static_cast<UINT>(srcRect->bottom - srcRect->top) : srcDesc.Height;
    if (dstPt) {
      if (dstPt->x < 0 || dstPt->y < 0 || static_cast<UINT>(dstPt->x) + copyW > dstDesc.Width ||
          static_cast<UINT>(dstPt->y) + copyH > dstDesc.Height) {
        return D3DERR_INVALIDCALL;
      }
    } else if (copyW > dstDesc.Width || copyH > dstDesc.Height) {
      return D3DERR_INVALIDCALL;
    }
  }
  D9CRect cs{}, cd{};
  if (srcRect) cs = toR(*srcRect);
  if (dstPt) {
    cd.left = dstPt->x;
    cd.top = dstPt->y;
    cd.right = dstPt->x;
    cd.bottom = dstPt->y;
  }
  // A40: palettized UpdateSurface copies index shadows and expands with dst's
  // palette synchronously rather than queueing an invalid GPU surface copy.
  if (srcDesc.Format == D3DFMT_P8 || srcDesc.Format == D3DFMT_A8P8) {
    const HRESULT flushHr = flushPendingCommandChunk(PeRecorderFlushReason::Readback);
    if (FAILED(flushHr)) return flushHr;
    const HRESULT syncHr = dxmt9c_device_update_surface(
        dev_, source.raw(), srcRect ? &cs : nullptr, destination.raw(), dstPt ? &cd : nullptr);
    if (SUCCEEDED(syncHr)) {
      D3D9PeMarkSurfaceAutogenDirty(dst);
      D3D9PeMarkSurfaceExternallyWritten(dst);
    }
    return syncHr;
  }
  // Fire-and-forget copy records stay queued until the normal chunk
  // boundary. The raw D9C wrappers are AddRef'd by the pending chunk
  // so callers may release their D3D9 wrappers immediately.
  const HRESULT barrierHr = chunkBarrierFlush();
  if (FAILED(barrierHr)) return barrierHr;
  // Handle indices are assigned by appendUpdateSurface as it appends
  // the refs, so they stay zero here.
  const D9CCommandChunkWireUpdateSurface wire{
      .srcHandleIndex = 0u,
      .dstHandleIndex = 0u,
      .hasSrcRect = srcRect ? 1u : 0u,
      .hasDstPoint = dstPt ? 1u : 0u,
      .srcRect = cs,
      .dstPoint = cd,
  };
  armSemanticRecord(
      dxmt9::d3d9::pe::PeSemanticProducerKind::UpdateSurface, D9C_COMMAND_RECORD_UPDATE_SURFACE,
      dxmt9::d3d9::pe::PeSemanticRecordInput{
          .updateSurface = wire, .surface0 = source.wire(), .surface1 = destination.wire()});
  const HRESULT appendHr =
      appendRecord(D9C_COMMAND_RECORD_UPDATE_SURFACE, kStableUpdateSurfaceCadenceBytes);
  if (SUCCEEDED(appendHr)) {
    noteSurfaceOwnerTextureInBatch(static_cast<IDirect3DDevice9*>(this), semanticBatchOwner(), src);
    noteSurfaceOwnerTextureInBatch(static_cast<IDirect3DDevice9*>(this), semanticBatchOwner(), dst);
    D3D9PeMarkSurfaceAutogenDirty(dst);
    D3D9PeMarkSurfaceExternallyWritten(dst);
  }
  return appendHr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::UpdateTexture(IDirect3DBaseTexture9* src,
                                                        IDirect3DBaseTexture9* dst) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  // Wine d3d9 IDirect3DDevice9::UpdateTexture: both args non-NULL;
  // src must be SYSTEMMEM; dst must NOT be SYSTEMMEM/SCRATCH. See
  // test_update_texture_pool_copy_2d in d3d9_conformance_resource.c.
  if (!src || !dst) return D3DERR_INVALIDCALL;
  D3D9PeValidatedTexture source{};
  D3D9PeValidatedTexture destination{};
  if (FAILED(D3D9PeValidateTexture(src, static_cast<IDirect3DDevice9*>(this), &source)) ||
      FAILED(D3D9PeValidateTexture(dst, static_cast<IDirect3DDevice9*>(this), &destination))) {
    return D3DERR_INVALIDCALL;
  }
  bool palettizedUpdate = false;
  const D3DRESOURCETYPE srcType = src->GetType();
  const D3DRESOURCETYPE dstType = dst->GetType();
  if (srcType != dstType) return D3DERR_INVALIDCALL;
  D3DPOOL srcPool = D3DPOOL_FORCE_DWORD;
  D3DPOOL dstPool = D3DPOOL_FORCE_DWORD;
  D3DFORMAT srcFmt = D3DFMT_UNKNOWN;
  D3DFORMAT dstFmt = D3DFMT_UNKNOWN;
  UINT srcW = 0u, srcH = 0u, srcD = 1u;
  UINT dstW = 0u, dstH = 0u, dstD = 1u;
  const UINT srcLevels = src->GetLevelCount();
  const UINT dstLevels = dst->GetLevelCount();
  if (srcType == D3DRTYPE_TEXTURE) {
    D3DSURFACE_DESC sd{}, dd{};
    if (FAILED(((IDirect3DTexture9*)src)->GetLevelDesc(0, &sd)) ||
        FAILED(((IDirect3DTexture9*)dst)->GetLevelDesc(0, &dd))) {
      return D3DERR_INVALIDCALL;
    }
    srcPool = sd.Pool;
    dstPool = dd.Pool;
    srcFmt = sd.Format;
    dstFmt = dd.Format;
    srcW = sd.Width;
    srcH = sd.Height;
    dstW = dd.Width;
    dstH = dd.Height;
    palettizedUpdate =
        (sd.Format == D3DFMT_P8 || sd.Format == D3DFMT_A8P8) && sd.Format == dd.Format;
  } else if (srcType == D3DRTYPE_CUBETEXTURE) {
    D3DSURFACE_DESC sd{}, dd{};
    if (FAILED(((IDirect3DCubeTexture9*)src)->GetLevelDesc(0, &sd)) ||
        FAILED(((IDirect3DCubeTexture9*)dst)->GetLevelDesc(0, &dd))) {
      return D3DERR_INVALIDCALL;
    }
    srcPool = sd.Pool;
    dstPool = dd.Pool;
    srcFmt = sd.Format;
    dstFmt = dd.Format;
    srcW = sd.Width;
    srcH = sd.Height;
    dstW = dd.Width;
    dstH = dd.Height;
  } else if (srcType == D3DRTYPE_VOLUMETEXTURE) {
    D3DVOLUME_DESC sd{}, dd{};
    if (FAILED(((IDirect3DVolumeTexture9*)src)->GetLevelDesc(0, &sd)) ||
        FAILED(((IDirect3DVolumeTexture9*)dst)->GetLevelDesc(0, &dd))) {
      return D3DERR_INVALIDCALL;
    }
    srcPool = sd.Pool;
    dstPool = dd.Pool;
    srcFmt = sd.Format;
    dstFmt = dd.Format;
    srcW = sd.Width;
    srcH = sd.Height;
    srcD = sd.Depth;
    dstW = dd.Width;
    dstH = dd.Height;
    dstD = dd.Depth;
  } else {
    return D3DERR_INVALIDCALL;
  }
  if (srcFmt != dstFmt) {
    return D3DERR_INVALIDCALL;
  }
  if (!dxmt9::d3d9::generated::isCopyOpPoolPairValid(
          dxmt9::d3d9::generated::CopyOpKind::UpdateTexture, static_cast<std::uint32_t>(srcPool),
          static_cast<std::uint32_t>(dstPool))) {
    return D3DERR_INVALIDCALL;
  }
  if (!dxmt9::d3d9::generated::resolveUpdateTextureMipPlan(srcW, srcH, srcD, srcLevels, dstW, dstH,
                                                           dstD, dstLevels)
           .has_value()) {
    return D3DERR_INVALIDCALL;
  }
  const HRESULT barrierHr = chunkBarrierFlush();
  if (FAILED(barrierHr)) return barrierHr;
  const auto sourceWire = source.wire();
  const auto destinationWire = destination.wire();
  armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind::UpdateTexture,
                    D9C_COMMAND_RECORD_UPDATE_TEXTURE,
                    dxmt9::d3d9::pe::PeSemanticRecordInput{
                        .updateFlags = 0u,
                        .texture0 = sourceWire,
                        .texture1 = destinationWire,
                    });
  // Wine d3d9 UpdateTexture: both args non-NULL; src in SYSTEMMEM;
  // dst not SYSTEMMEM/SCRATCH. test_update_texture_pool_copy_2d.
  const HRESULT appendHr =
      appendRecord(D9C_COMMAND_RECORD_UPDATE_TEXTURE, kStableUpdateTextureCadenceBytes);
  // The registry shadow is committed only after appendRecord accepts the
  // record. If the append's capacity flush or emitter fails, the
  // destination remains unchanged; the normal command bytes are also
  // left on their existing failure path.
  if (SUCCEEDED(appendHr)) {
    D3D9PeMarkTextureExternallyWritten(dst);
  }
  if (FAILED(appendHr) || !palettizedUpdate) {
    return appendHr;
  }
  // P8/A8P8 resources keep CPU-visible index/alpha shadow state while
  // sampling through an expanded A8R8G8B8 backing. Make the shadow copy
  // visible immediately so CPU ProcessVertices vertex-texture TEXLDL can
  // observe a preceding UpdateTexture without waiting for a later draw.
  const HRESULT flushHr = flushPendingCommandChunk(PeRecorderFlushReason::Readback);
  if (FAILED(flushHr)) return flushHr;
  // The immediate commit may run before a later SetTexture applies the
  // device-current palette to this destination. Re-expand now as well,
  // so fixed-function/programmable draws and CPU samplers see the same
  // palette if they sample the destination right after UpdateTexture.
  applyCurrentPaletteToTexture(dst);
  return appendHr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetRenderTargetData(IDirect3DSurface9* rt,
                                                              IDirect3DSurface9* dst) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_get_render_target_data device=%p rt=%p dst=%p", this, rt, dst);
  // get_render_target_data_policy: both args must be non-NULL. Wine
  // rejects NULL with INVALIDCALL before any backend work.
  if (!rt || !dst) return D3DERR_INVALIDCALL;
  D3D9PeValidatedSurface source{};
  D3D9PeValidatedSurface destination{};
  if (FAILED(D3D9PeValidateSurface(rt, static_cast<IDirect3DDevice9*>(this), &source)) ||
      FAILED(D3D9PeValidateSurface(dst, static_cast<IDirect3DDevice9*>(this), &destination))) {
    return D3DERR_INVALIDCALL;
  }
  if (source.localMetadata() != 0u || destination.localMetadata() != 0u) {
    return D3DERR_INVALIDCALL;
  }
  // Wine d3d9 multisample_get_rtdata_test (visual.c:17106) contract:
  // GetRenderTargetData cannot copy from a multisampled render target
  // into a SYSTEMMEM offscreen surface — there is no way to express
  // per-sample data in a single sysmem surface. The legal readback
  // path is StretchRect (MSAA -> non-MSAA resolve) followed by
  // GetRenderTargetData on the resolved RT.
  // get_render_target_data_msaa_policy.
  {
    D3DSURFACE_DESC sdSrc{};
    D3DSURFACE_DESC sdDst{};
    if (SUCCEEDED(rt->GetDesc(&sdSrc)) && SUCCEEDED(dst->GetDesc(&sdDst))) {
      if (!dxmt9::d3d9::generated::isCopyOpPoolPairValid(
              dxmt9::d3d9::generated::CopyOpKind::GetRenderTargetData,
              static_cast<std::uint32_t>(sdSrc.Pool), static_cast<std::uint32_t>(sdDst.Pool))) {
        return D3DERR_INVALIDCALL;
      }
      if (sdSrc.MultiSampleType != D3DMULTISAMPLE_NONE || sdSrc.Format != sdDst.Format ||
          sdSrc.Width != sdDst.Width || sdSrc.Height != sdDst.Height) {
        return D3DERR_INVALIDCALL;
      }
    }
  }
  // Phase 24: chunk-recorder path. The PE caller is synchronous —
  // the call doesn't return until the data is in dst — but
  // routing through the chunk record stream keeps ordering atomic
  // with surrounding draws/clears in the SAME chunk. We append a
  // READBACK record then commit the chunk synchronously (Present
  // pattern); commit_chunk's per-record short-circuit propagates
  // the actual readback HRESULT back to PE.
  const HRESULT barrierHr = chunkBarrierFlush();
  if (FAILED(barrierHr)) return barrierHr;
  const dxmt9::d3d9::pe::PeReadbackBatch readbackBatch{.source = source.wire(),
                                                       .destination = destination.wire()};
  armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind::Readback, D9C_COMMAND_RECORD_READBACK,
                    dxmt9::d3d9::pe::PeSemanticRecordInput{.surface0 = readbackBatch.source,
                                                           .surface1 = readbackBatch.destination});
  const HRESULT appendHr = appendRecord(D9C_COMMAND_RECORD_READBACK, kStableReadbackCadenceBytes);
  if (FAILED(appendHr)) return appendHr;
  noteSurfaceOwnerTextureInBatch(static_cast<IDirect3DDevice9*>(this), semanticBatchOwner(), rt);
  noteSurfaceOwnerTextureInBatch(static_cast<IDirect3DDevice9*>(this), semanticBatchOwner(), dst);
  // Sync semantics: commit the chunk now and wait for completion.
  // flushPendingCommandChunk routes through commit_chunk -> server's
  // record dispatcher -> readback record handler.
  return flushPendingCommandChunk(PeRecorderFlushReason::Readback);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetFrontBufferData(UINT sc,
                                                             IDirect3DSurface9* surface) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_get_front_buffer_data device=%p sc=%u surface=%p", this, sc, surface);
  if (!surface) return D3DERR_INVALIDCALL;
  IDirect3DSwapChain9* swapchain = nullptr;
  const HRESULT swapHr = GetSwapChain(sc, &swapchain);
  if (FAILED(swapHr) || !swapchain) return swapHr;
  const HRESULT hr = swapchain->GetFrontBufferData(surface);
  swapchain->Release();
  return hr;
}

namespace {
bool peSurfaceIsTextureLevel(IDirect3DSurface9* surface) noexcept {
  if (!surface) return false;
  IUnknown* container = nullptr;
  if (SUCCEEDED(surface->GetContainer(IID_IDirect3DBaseTexture9,
                                      reinterpret_cast<void**>(&container))) &&
      container) {
    container->Release();
    return true;
  }
  return false;
}
}  // namespace

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::StretchRect(IDirect3DSurface9* src, const RECT* srcRect,
                                                      IDirect3DSurface9* dst, const RECT* dstRect,
                                                      D3DTEXTUREFILTERTYPE filter) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_stretch_rect device=%p src=%p dst=%p filter=%u srcRect=%s dstRect=%s",
                      this, src, dst, (unsigned)filter, srcRect ? "<custom>" : "<full>",
                      dstRect ? "<custom>" : "<full>");
  // Wine d3d9 test_stretch_rect contract: NULL src or NULL dst, and
  // degenerate / negative-extent src or dst rects, are rejected with
  // D3DERR_INVALIDCALL before any wire-record dispatch
  // (stretch_rect_null_and_degenerate_policy).
  if (!src || !dst) return D3DERR_INVALIDCALL;
  D3D9PeValidatedSurface source{};
  D3D9PeValidatedSurface destination{};
  if (FAILED(D3D9PeValidateSurface(src, static_cast<IDirect3DDevice9*>(this), &source)) ||
      FAILED(D3D9PeValidateSurface(dst, static_cast<IDirect3DDevice9*>(this), &destination))) {
    return D3DERR_INVALIDCALL;
  }
  if (D3D9PeIsSurfaceLocked(src) || D3D9PeIsSurfaceLocked(dst)) {
    constexpr HRESULT kD3dErrSurfaceBusy = static_cast<HRESULT>(0x887601aeu);
    return kD3dErrSurfaceBusy;
  }
  if (srcRect && (srcRect->right <= srcRect->left || srcRect->bottom <= srcRect->top)) {
    return D3DERR_INVALIDCALL;
  }
  if (dstRect && (dstRect->right <= dstRect->left || dstRect->bottom <= dstRect->top)) {
    return D3DERR_INVALIDCALL;
  }
  // Wine d3d9 depth_blit_test (visual.c:14713) contract: when either
  // surface is a depth-stencil format, the other must be the same
  // depth-stencil format. Cross-format depth blits (e.g. D24S8 -> D16)
  // and depth -> color blits are rejected with INVALIDCALL.
  // stretch_rect_depth_stencil_policy.
  {
    D3DSURFACE_DESC sdSrc{};
    D3DSURFACE_DESC sdDst{};
    const bool gotSrc = SUCCEEDED(src->GetDesc(&sdSrc));
    const bool gotDst = SUCCEEDED(dst->GetDesc(&sdDst));
    constexpr D3DFORMAT kFmtD32fLockable = static_cast<D3DFORMAT>(82u);
    constexpr D3DFORMAT kFmtD24fs8 = static_cast<D3DFORMAT>(83u);
    constexpr D3DFORMAT kFmtIntz = static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'));
    constexpr D3DFORMAT kFmtDf24 = static_cast<D3DFORMAT>(MAKEFOURCC('D', 'F', '2', '4'));
    auto isDepth = [](D3DFORMAT f) noexcept {
      return dxmt9::d3d9::generated::isDepthStencilD3dFormat(static_cast<std::uint32_t>(f));
    };
    auto isDepth32FloatCompatible = [](D3DFORMAT f) {
      return f == D3DFMT_D32 || f == kFmtD32fLockable || f == kFmtDf24;
    };
    auto isDepth32FloatStencil8Compatible = [](D3DFORMAT f) {
      return f == kFmtD24fs8 || f == kFmtIntz;
    };
    if (gotSrc && gotDst) {
      if (!dxmt9::d3d9::generated::isCopyOpPoolPairValid(
              dxmt9::d3d9::generated::CopyOpKind::StretchRect,
              static_cast<std::uint32_t>(sdSrc.Pool), static_cast<std::uint32_t>(sdDst.Pool))) {
        return D3DERR_INVALIDCALL;
      }
      if (peSurfaceIsTextureLevel(dst) &&
          (sdDst.Usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) == 0u) {
        return D3DERR_INVALIDCALL;
      }
      const bool srcIsDepth = isDepth(sdSrc.Format);
      const bool dstIsDepth = isDepth(sdDst.Format);
      const bool compatibleDepthPair =
          srcIsDepth && dstIsDepth &&
          (sdSrc.Format == sdDst.Format ||
           (isDepth32FloatCompatible(sdSrc.Format) && isDepth32FloatCompatible(sdDst.Format)) ||
           (isDepth32FloatStencil8Compatible(sdSrc.Format) &&
            isDepth32FloatStencil8Compatible(sdDst.Format)));
      if ((srcIsDepth || dstIsDepth) && !compatibleDepthPair) {
        return D3DERR_INVALIDCALL;
      }
      if (srcIsDepth || dstIsDepth) {
        // Wine depth_blit_test (visual.c:14800-14825) & A27/A56: depth StretchRect
        // requires outside-scene full matching-size non-MSAA surfaces; rejecting here
        // prevents Unix StretchRectPath::Invalid from fail-stopping the device.
        if (inScene_) {
          return D3DERR_INVALIDCALL;
        }
        const bool fullSrc = !srcRect || (srcRect->left == 0 && srcRect->top == 0 &&
                                          static_cast<UINT>(srcRect->right) == sdSrc.Width &&
                                          static_cast<UINT>(srcRect->bottom) == sdSrc.Height);
        const bool fullDst = !dstRect || (dstRect->left == 0 && dstRect->top == 0 &&
                                          static_cast<UINT>(dstRect->right) == sdDst.Width &&
                                          static_cast<UINT>(dstRect->bottom) == sdDst.Height);
        if (!fullSrc || !fullDst || sdSrc.Width != sdDst.Width || sdSrc.Height != sdDst.Height ||
            sdSrc.MultiSampleType != D3DMULTISAMPLE_NONE ||
            sdDst.MultiSampleType != D3DMULTISAMPLE_NONE) {
          return D3DERR_INVALIDCALL;
        }
      }
    }
    // Wine d3d9 test_format_conversion (visual.c:27960) contract:
    // StretchRect does not perform block-compressed <-> linear
    // conversion. If either surface is a DXT*/ATI1/ATI2 compressed format,
    // the other surface must have the same compressed format.
    // (DXT1 -> A8R8G8B8 must fail with D3DERR_INVALIDCALL.)
    // stretch_rect_format_conversion_policy.
    if (gotSrc && srcRect) {
      if (srcRect->left < 0 || srcRect->top < 0 ||
          static_cast<UINT>(srcRect->right) > sdSrc.Width ||
          static_cast<UINT>(srcRect->bottom) > sdSrc.Height) {
        return D3DERR_INVALIDCALL;
      }
    }
    if (gotDst && dstRect) {
      if (dstRect->left < 0 || dstRect->top < 0 ||
          static_cast<UINT>(dstRect->right) > sdDst.Width ||
          static_cast<UINT>(dstRect->bottom) > sdDst.Height) {
        return D3DERR_INVALIDCALL;
      }
    }
    if (gotSrc && gotDst) {
      auto isCompressed = [](D3DFORMAT f) {
        const auto info =
            dxmt9::d3d9::generated::lookupD3d9FormatLayout(static_cast<std::uint32_t>(f));
        return info.has_value() && info->compressed;
      };
      const bool srcIsCompressed = isCompressed(sdSrc.Format);
      const bool dstIsCompressed = isCompressed(sdDst.Format);
      if ((srcIsCompressed || dstIsCompressed) && sdSrc.Format != sdDst.Format) {
        return D3DERR_INVALIDCALL;
      }
      if (srcIsCompressed) {
        const auto info =
            dxmt9::d3d9::generated::lookupD3d9FormatLayout(static_cast<std::uint32_t>(sdSrc.Format));
        const UINT srcW = srcRect ? static_cast<UINT>(srcRect->right - srcRect->left) : sdSrc.Width;
        const UINT srcH =
            srcRect ? static_cast<UINT>(srcRect->bottom - srcRect->top) : sdSrc.Height;
        const UINT dstW = dstRect ? static_cast<UINT>(dstRect->right - dstRect->left) : sdDst.Width;
        const UINT dstH =
            dstRect ? static_cast<UINT>(dstRect->bottom - dstRect->top) : sdDst.Height;
        // A41: BC* formats are not color-renderable on Metal; reject scaled or
        // unaligned compressed blits before recording.
        if (srcW != dstW || srcH != dstH) {
          return D3DERR_INVALIDCALL;
        }
        if (info.has_value() && info->blockWidth > 1u && info->blockHeight > 1u) {
          const UINT bw = info->blockWidth;
          const UINT bh = info->blockHeight;
          const auto rectAligned = [bw, bh](const RECT* rc, UINT w, UINT h) noexcept {
            if (!rc) return true;
            if ((static_cast<UINT>(rc->left) % bw) != 0u ||
                (static_cast<UINT>(rc->top) % bh) != 0u) {
              return false;
            }
            const bool rightOk =
                static_cast<UINT>(rc->right) == w || (static_cast<UINT>(rc->right) % bw) == 0u;
            const bool bottomOk =
                static_cast<UINT>(rc->bottom) == h || (static_cast<UINT>(rc->bottom) % bh) == 0u;
            return rightOk && bottomOk;
          };
          if (!rectAligned(srcRect, sdSrc.Width, sdSrc.Height) ||
              !rectAligned(dstRect, sdDst.Width, sdDst.Height)) {
            return D3DERR_INVALIDCALL;
          }
        }
      }
    }
    // Wine d3d9 test_multisample_stretch_rect (visual.c:4494)
    // contract: the destination of a StretchRect must not be
    // multisampled. MSAA -> non-MSAA is the D3D9 resolve idiom
    // and is allowed; non-MSAA -> MSAA and MSAA -> MSAA blits
    // are rejected with D3DERR_INVALIDCALL.
    // stretch_rect_multisample_resolve_policy.
    if (gotSrc && gotDst) {
      if (sdDst.MultiSampleType != D3DMULTISAMPLE_NONE) {
        return D3DERR_INVALIDCALL;
      }
    }
  }
  D9CRect cs{}, cd{};
  if (srcRect) cs = toR(*srcRect);
  if (dstRect) cd = toR(*dstRect);
  const HRESULT barrierHr = chunkBarrierFlush();
  if (FAILED(barrierHr)) return barrierHr;
  const D9CCommandChunkWireStretchRect wire{
      .srcHandleIndex = 0u,
      .dstHandleIndex = 0u,
      .hasSrcRect = srcRect ? 1u : 0u,
      .hasDstRect = dstRect ? 1u : 0u,
      .filter = (uint32_t)filter,
      .reserved0 = 0u,
      .srcRect = srcRect ? cs : D9CRect{},
      .dstRect = dstRect ? cd : D9CRect{},
  };
  armSemanticRecord(
      dxmt9::d3d9::pe::PeSemanticProducerKind::StretchRect, D9C_COMMAND_RECORD_STRETCH_RECT,
      dxmt9::d3d9::pe::PeSemanticRecordInput{
          .stretchRect = wire, .surface0 = source.wire(), .surface1 = destination.wire()});
  const HRESULT appendHr =
      appendRecord(D9C_COMMAND_RECORD_STRETCH_RECT, kStableStretchRectCadenceBytes);
  if (SUCCEEDED(appendHr)) {
    noteSurfaceOwnerTextureInBatch(static_cast<IDirect3DDevice9*>(this), semanticBatchOwner(), src);
    noteSurfaceOwnerTextureInBatch(static_cast<IDirect3DDevice9*>(this), semanticBatchOwner(), dst);
    D3D9PeMarkSurfaceAutogenDirty(dst);
    D3D9PeMarkSurfaceExternallyWritten(dst);
  }
  return appendHr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::ColorFill(IDirect3DSurface9* pSurf, const RECT* pRect,
                                                    D3DCOLOR color) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  // Wine d3d9 ColorFill: DXT-compressed and SYSTEMMEM surfaces are
  // rejected. visual_colorfill_format_policy.
  if (!pSurf) return D3DERR_INVALIDCALL;
  if (pRect && (pRect->right <= pRect->left || pRect->bottom <= pRect->top)) {
    return D3DERR_INVALIDCALL;
  }
  D3D9PeValidatedSurface surface{};
  if (FAILED(D3D9PeValidateSurface(pSurf, static_cast<IDirect3DDevice9*>(this), &surface))) {
    return D3DERR_INVALIDCALL;
  }
  {
    D3DSURFACE_DESC sd{};
    if (SUCCEEDED(pSurf->GetDesc(&sd))) {
      if (sd.Pool != D3DPOOL_DEFAULT) return D3DERR_INVALIDCALL;
      if (peSurfaceIsTextureLevel(pSurf) && (sd.Usage & D3DUSAGE_RENDERTARGET) == 0u) {
        return D3DERR_INVALIDCALL;
      }
      if (pRect &&
          (pRect->left < 0 || pRect->top < 0 || static_cast<UINT>(pRect->right) > sd.Width ||
           static_cast<UINT>(pRect->bottom) > sd.Height)) {
        return D3DERR_INVALIDCALL;
      }
      const auto info =
          dxmt9::d3d9::generated::lookupD3d9FormatLayout(static_cast<std::uint32_t>(sd.Format));
      if (info.has_value() && info->compressed) return D3DERR_INVALIDCALL;
      if (dxmt9::d3d9::generated::isDepthStencilD3dFormat(static_cast<std::uint32_t>(sd.Format))) {
        return D3DERR_INVALIDCALL;
      }
      if (sd.Format == D3DFMT_P8 || sd.Format == D3DFMT_A8P8) return D3DERR_INVALIDCALL;
    }
  }
  dxmt9DeviceDebugLog("device_color_fill device=%p surf=%p rect=%s color=0x%08x", this, pSurf,
                      pRect ? "<custom>" : "<full>", (unsigned)color);
  D9CRect cr{};
  if (pRect) cr = toR(*pRect);
  const HRESULT barrierHr = chunkBarrierFlush();
  if (FAILED(barrierHr)) return barrierHr;
  const D9CCommandChunkWireColorFill wire{
      .surfaceHandleIndex = 0u,
      .colorARGB = (uint32_t)color,
      .hasRect = pRect ? 1u : 0u,
      .reserved0 = 0u,
      .rect = pRect ? cr : D9CRect{},
  };
  armSemanticRecord(
      dxmt9::d3d9::pe::PeSemanticProducerKind::ColorFill, D9C_COMMAND_RECORD_COLOR_FILL,
      dxmt9::d3d9::pe::PeSemanticRecordInput{.colorFill = wire, .surface0 = surface.wire()});
  const HRESULT appendHr =
      appendRecord(D9C_COMMAND_RECORD_COLOR_FILL, kStableColorFillCadenceBytes);
  if (SUCCEEDED(appendHr)) {
    noteSurfaceOwnerTextureInBatch(static_cast<IDirect3DDevice9*>(this), semanticBatchOwner(),
                                   pSurf);
    D3D9PeMarkSurfaceAutogenDirty(pSurf);
    D3D9PeMarkSurfaceExternallyWritten(pSurf);
  }
  return appendHr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateOffscreenPlainSurface(UINT w, UINT h, D3DFORMAT fmt,
                                                                      D3DPOOL pool,
                                                                      IDirect3DSurface9** ppS,
                                                                      HANDLE* psh) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!ppS) return D3DERR_INVALIDCALL;
  *ppS = nullptr;
  // Wine D3D9 contract from test_surface_dimensions: width or
  // height of zero is rejected with D3DERR_INVALIDCALL.
  if (w == 0u || h == 0u || w > kPeMaxTextureExtent || h > kPeMaxTextureExtent) {
    return D3DERR_INVALIDCALL;
  }
  if (isUnknownFormat(fmt)) return D3DERR_INVALIDCALL;
  if (pool == D3DPOOL_DEFAULT && !peFormatAllowedForCreation(factory_, adapter_, deviceType_,
                                                             D3DRTYPE_SURFACE, 0u, fmt, pool)) {
    return D3DERR_INVALIDCALL;
  }
  const HRESULT poolHr = peResourcePoolUsageHResult(
      dxmt9::d3d9::generated::ResourceKind::OffscreenPlainSurface, extended_, pool, 0u);
  if (FAILED(poolHr)) return poolHr;
  const HRESULT sharedHr = validateSharedHandleForSurface(extended_, psh, pool, true);
  if (FAILED(sharedHr)) return sharedHr;
  // T4 (D3D9Ex shared-handle, SYSTEMMEM partial): SYSTEMMEM
  // offscreen surfaces accept arbitrary W/H per Wine's
  // test_user_memory (~line 800). The user pointer becomes the
  // entire surface storage; pitch == bpp * width.
  const bool useUserMemory = extended_ && psh && pool == D3DPOOL_SYSTEMMEM;
  void* userPtr = nullptr;
  int32_t userPitch = 0;
  if (useUserMemory) {
    const uint32_t bpp = userMemoryBytesPerPixel(fmt);
    if (bpp == 0) return D3DERR_INVALIDCALL;
    userPtr = *psh;
    userPitch = static_cast<int32_t>(bpp * w);
  }
  dxmt9DeviceDebugLog("device_create_offscreen_surface device=%p size=%ux%u fmt=%u pool=%u user=%p",
                      this, w, h, (unsigned)fmt, (unsigned)pool, userPtr);
  uint64_t sh = psh ? (uint64_t)(uintptr_t)*psh : 0;
  uint64_t* providerShared = extended_ && psh && pool == D3DPOOL_DEFAULT ? &sh : nullptr;
  D9CWireObjectIdentity wireId{};
  D9CSurface* s = dxmt9c_device_create_offscreen_surface(dev_, w, h, (uint32_t)fmt, (uint32_t)pool,
                                                         providerShared, &wireId);
  if (!s) return D3DERR_INVALIDCALL;
  const D9CSurfaceDesc seededDesc = makeSeededSurfaceDesc(w, h, 0u, fmt, pool, D3DMULTISAMPLE_NONE);
  *ppS = CreatePeSurface(s, this, nullptr, surfaceTextureContext(), true, userPtr, userPitch,
                         &seededDesc, &wireId);
  if (!*ppS) {
    dxmt9c_surface_release(s);
    return E_OUTOFMEMORY;
  }
  if (providerShared) *psh = (HANDLE)(uintptr_t)sh;
  dxmt9DeviceDebugLog("device_create_offscreen_surface -> surface=%p", *ppS);
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateRenderTargetEx(UINT w, UINT h, D3DFORMAT fmt,
                                                               D3DMULTISAMPLE_TYPE ms, DWORD msQual,
                                                               BOOL lockable,
                                                               IDirect3DSurface9** ppS, HANDLE* psh,
                                                               DWORD usage) noexcept {
  if (!ppS) return D3DERR_INVALIDCALL;
  *ppS = nullptr;
  if (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) return D3DERR_INVALIDCALL;
  return CreateRenderTarget(w, h, fmt, ms, msQual, lockable, ppS, psh);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateOffscreenPlainSurfaceEx(UINT w, UINT h,
                                                                        D3DFORMAT fmt, D3DPOOL pool,
                                                                        IDirect3DSurface9** ppS,
                                                                        HANDLE* psh,
                                                                        DWORD usage) noexcept {
  if (!ppS) return D3DERR_INVALIDCALL;
  *ppS = nullptr;
  if (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) return D3DERR_INVALIDCALL;
  return CreateOffscreenPlainSurface(w, h, fmt, pool, ppS, psh);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::CreateDepthStencilSurfaceEx(
    UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE ms, DWORD msQual, BOOL discard,
    IDirect3DSurface9** ppS, HANDLE* psh, DWORD usage) noexcept {
  if (!ppS) return D3DERR_INVALIDCALL;
  *ppS = nullptr;
  if (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) return D3DERR_INVALIDCALL;
  return CreateDepthStencilSurface(w, h, fmt, ms, msQual, discard, ppS, psh);
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::ResetEx(D3DPRESENT_PARAMETERS* pPP,
                                                  D3DDISPLAYMODEEX* pFsMode) noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!pPP) return D3DERR_INVALIDCALL;
  // ResetEx windowed/fullscreen mode rules: wrong mode Size, a mode
  // supplied for a windowed reset (or missing for a fullscreen reset),
  // and a fullscreen mode whose dimensions do not match the requested
  // back-buffer size are all rejected with D3DERR_INVALIDCALL.
  if (const HRESULT mhr = peResetExModeHResult(
          pPP->Windowed != FALSE, pFsMode != nullptr, pFsMode ? pFsMode->Size : 0u,
          pFsMode ? pFsMode->Width : 0u, pFsMode ? pFsMode->Height : 0u, pPP->BackBufferWidth,
          pPP->BackBufferHeight);
      FAILED(mhr)) {
    return mhr;
  }
  // Present-parameter validation (same rule as Reset / CreateDevice),
  // evaluated on the extended lane (FLIPEX allowed, cap 30).
  if (const HRESULT vhr =
          pePresentParamsHResult(pPP->SwapEffect, pPP->BackBufferCount, pPP->PresentationInterval,
                                 pPP->MultiSampleType, pPP->MultiSampleQuality, extended_);
      FAILED(vhr)) {
    return vhr;
  }
  if (!dxmt9PeSupportsFullscreen(factory_, adapter_, *pPP, pFsMode)) return D3DERR_INVALIDCALL;
  std::int32_t injectedFaultHr = 0;
  if (dxmt9PeConsumeRecorderFault(PeRecorderFaultPoint::Reset, injectedFaultHr)) {
    return static_cast<HRESULT>(injectedFaultHr);
  }
  D9CPresentParams cpp{};
  cpp.backBufferWidth = pPP->BackBufferWidth;
  cpp.backBufferHeight = pPP->BackBufferHeight;
  cpp.backBufferFormat = (uint32_t)pPP->BackBufferFormat;
  cpp.backBufferCount = dxmt9::d3d9::generated::effectiveBackBufferCountWithExtraFrontbuffer(
      static_cast<std::uint32_t>(pPP->SwapEffect), pPP->BackBufferCount,
      dxmt9::util::runtimeConfig().extraFrontbuffer);
  cpp.multiSampleType = (uint32_t)pPP->MultiSampleType;
  cpp.multiSampleQuality = pPP->MultiSampleQuality;
  cpp.swapEffect = (uint32_t)pPP->SwapEffect;
  HWND effectiveDeviceWindow = pPP->hDeviceWindow ? pPP->hDeviceWindow : creationWindow_;
  cpp.deviceWindow = (uint64_t)(uintptr_t)effectiveDeviceWindow;
  cpp.windowed = pPP->Windowed ? 1u : 0u;
  cpp.enableAutoDepthStencil = pPP->EnableAutoDepthStencil ? 1u : 0u;
  cpp.autoDepthStencilFormat = (uint32_t)pPP->AutoDepthStencilFormat;
  cpp.flags = pPP->Flags;
  cpp.fullScreenRefreshRateHz = pPP->FullScreen_RefreshRateInHz;
  cpp.presentationInterval = pPP->PresentationInterval;
  resolveWindowedPresentDefaults(cpp, effectiveDeviceWindow, factory_, adapter_);
  if (cpp.backBufferWidth == 0u || cpp.backBufferHeight == 0u ||
      cpp.backBufferWidth > kPeMaxTextureExtent || cpp.backBufferHeight > kPeMaxTextureExtent) {
    return D3DERR_INVALIDCALL;
  }
  D9CDisplayModeEx cdme{};
  if (pFsMode) {
    cdme.width = pFsMode->Width;
    cdme.height = pFsMode->Height;
    cdme.refreshRate = pFsMode->RefreshRate;
    cdme.format = (uint32_t)pFsMode->Format;
    cdme.scanLineOrdering = (uint32_t)pFsMode->ScanLineOrdering;
  }
  const auto* const resetCmdRingHdr =
      semanticRecorderState_
          ? semanticRecorderState_->sharedCommandRingHeader.load(std::memory_order_acquire)
          : nullptr;
  const bool resetRingFailStop =
      resetCmdRingHdr != nullptr &&
      __atomic_load_n(&resetCmdRingHdr->failStop, __ATOMIC_ACQUIRE) != 0u;
  const HRESULT flushHr = flushPeRecorder(
      PeRecorderFlushReason::Reset,
      peRecorderResetDisposition(recorderState_.stateBlockTransaction.isPoisoned() ||
                                 resetRingFailStop));
  if (FAILED(flushHr)) return flushHr;
  const HRESULT prepHr = hr32(dxmt9c_device_prepare_reset(dev_));
  if (FAILED(prepHr)) {
    recorderState_.stateBlockTransaction.resetFailed();
    return prepHr;
  }
  D3D9PeWsiBinding candidate = dxmt9PeAcquireWsiBinding(effectiveDeviceWindow);
  if (!dxmt9::wsi::validAdoptionCandidate(candidate) ||
      FAILED(dxmt9PeAdoptDeviceWsiBinding(dev_, candidate))) {
    dxmt9PeReleaseWsiBindingAfterQuiescence(candidate);
    recorderState_.stateBlockTransaction.resetFailed();
    return D3DERR_NOTAVAILABLE;
  }
  D3D9PeWsiBinding oldBinding = std::move(implicitWsiBinding_);
  drainAllDeferredUnixReleasesLocked();
  const HRESULT hr = hr32(dxmt9c_device_reset_ex(dev_, &cpp, pFsMode ? &cdme : nullptr));
  if (SUCCEEDED(hr)) {
    dxmt9PeReleaseWsiBindingAfterQuiescence(oldBinding);
    implicitWsiBinding_ = std::move(candidate);
    // D3D9Ex ResetEx preserves render states, constants, shaders, streams,
    // index buffer, and viewport Z bounds (Wine d3d9ex.c:1530-1575); only RT,
    // depth-stencil, viewport width/height, and scissor update.
    for (auto& rt : rtSlots_)
      setRef(rt, (IDirect3DSurface9*)nullptr);
    boundAutogenRtMask_ = 0u;
    for (auto& explicitRt : rtSlotExplicit_)
      explicitRt = false;
    setRef(dsSurface_, (IDirect3DSurface9*)nullptr);
    dsSurfaceExplicit_ = false;
    invalidateImplicitCachesForReset(pPP->Flags);
    releaseRecordedStateBlockRefs();
    setDeferredWsiState(effectiveDeviceWindow, false, pPP->Windowed != FALSE);
    recorderState_.stateBlockTransaction.resetSucceeded(d3d9PeReleaseStateBlockRef);
    deviceNotReset_ = false;
    inScene_ = false;
    resetCursorState();
    // Same flags-capture as Reset().
    implicitSwapchainFlagsShadow_ = pPP->Flags;
    if (semanticRecorderState_) {
      semanticRecorderState_->enableAutoDepthStencil = cpp.enableAutoDepthStencil != 0u;
    }
    // T2: query the normalized swapchain present parameters so a 0x0 windowed
    // ResetEx mirrors the actual client-rect backbuffer dimensions (not 1x1).
    D9CPresentParams actualPp = cpp;
    if (D9CSwapChain* chain = dxmt9c_device_get_swap_chain(dev_, 0u)) {
      D9CPresentParams queried{};
      if (SUCCEEDED(hr32(dxmt9c_swapchain_get_present_params(chain, &queried)))) {
        actualPp = queried;
        pPP->BackBufferWidth = actualPp.backBufferWidth;
        pPP->BackBufferHeight = actualPp.backBufferHeight;
        pPP->BackBufferFormat = static_cast<D3DFORMAT>(actualPp.backBufferFormat);
        pPP->BackBufferCount = actualPp.backBufferCount;
      }
      dxmt9c_swapchain_release(chain);
    }
    resetPrimaryPresentStats();
    const uint32_t w = std::max<uint32_t>(1u, actualPp.backBufferWidth);
    const uint32_t h = std::max<uint32_t>(1u, actualPp.backBufferHeight);
    const D9CViewport prevVp = recorderState_.peState.maintenance().viewportShadow();
    recorderState_.peState.maintenance().viewportShadow() =
        D9CViewport{0, 0, w, h, prevVp.minZ, prevVp.maxZ};
    recorderState_.peState.maintenance().scissorShadow() = D9CRect{0, 0, (int32_t)w, (int32_t)h};
    recorderState_.peState.maintenance().pendingViewport() =
        (prevVp.minZ != 0.0f || prevVp.maxZ != 1.0f);
    recorderState_.peState.maintenance().pendingScissor() = false;
    if (!pPP->Windowed) {
      dxmt9PeApplyFullscreenWindowState(dev_, effectiveDeviceWindow,
                                        factory_ ? factory_->GetAdapterMonitor(adapter_) : nullptr,
                                        actualPp.backBufferWidth, actualPp.backBufferHeight,
                                        behaviorFlags_);
    } else {
      dxmt9PeRestoreFullscreenWindowState(dev_, effectiveDeviceWindow, behaviorFlags_);
      dxmt9PeApplyBorderlessWindowStyle(effectiveDeviceWindow);
    }
  } else {
    if (SUCCEEDED(dxmt9PeAdoptDeviceWsiBinding(dev_, oldBinding))) {
      dxmt9PeReleaseWsiBindingAfterQuiescence(candidate);
      implicitWsiBinding_ = std::move(oldBinding);
    } else {
      dxmt9PeFinalizeDeviceAndReleaseWsiBinding(dev_, candidate);
      dxmt9PeReleaseWsiBindingAfterQuiescence(oldBinding);
      implicitWsiBinding_ = {};
    }
    recorderState_.stateBlockTransaction.resetFailed();
  }

  return hr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::GetDisplayModeEx(UINT sc, D3DDISPLAYMODEEX* pMode,
                                                           D3DDISPLAYROTATION* pRot) noexcept {
  if (!pMode) return D3DERR_INVALIDCALL;
  if (pMode->Size != sizeof(D3DDISPLAYMODEEX)) return D3DERR_INVALIDCALL;
  D3DDISPLAYMODE mode{};
  const HRESULT hr = GetDisplayMode(sc, &mode);
  if (FAILED(hr)) return hr;
  pMode->Size = sizeof(D3DDISPLAYMODEEX);
  pMode->Width = mode.Width;
  pMode->Height = mode.Height;
  pMode->RefreshRate = mode.RefreshRate;
  pMode->Format = mode.Format;
  pMode->ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE;
  if (pRot) *pRot = D3DDISPLAYROTATION_IDENTITY;
  return S_OK;
}
