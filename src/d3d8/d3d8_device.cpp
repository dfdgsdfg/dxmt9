// src/d3d8/d3d8_device.cpp — IDirect3DDevice8 shim over IDirect3DDevice9.
//
// @formal-binding: domain=d3d8 lean=Dxmt9D3d8.HandleStateBlockSemantics tla=formal/tla/d3d8/D3d8HandleStateBlockProtocol.tla
// @formal-binding: domain=d3d8 lean=Dxmt9D3d8.HandleStateBlockSemantics tla=formal/tla/d3d8/D3d8StateBlockBorrowProtocol.tla

#include "d3d8_internal.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"

#include <algorithm>
#include <bit>
#include <cstring>

namespace dxmt9::d3d8 {

namespace d3d9 = ::d3d9;

namespace {

DXMT9_PE_EFFECT_PURE_BEGIN

[[gnu::noinline]] void copySurfaceRectRowsNv(const std::uint8_t* srcBits, INT srcPitch,
                                              std::uint32_t srcBlockRow, std::uint32_t srcOffsetX,
                                              std::uint8_t* dstBits, INT dstPitch,
                                              std::uint32_t dstBlockRow, std::uint32_t dstOffsetX,
                                              std::uint32_t rows, std::uint32_t rowBytes) noexcept {
  for (std::uint32_t row = 0u; row < rows; ++row) {
    const auto* srcRow = srcBits +
                         static_cast<std::size_t>(srcBlockRow + row) *
                             static_cast<std::size_t>(srcPitch) +
                         srcOffsetX;
    auto* dstRow = dstBits +
                   static_cast<std::size_t>(dstBlockRow + row) *
                       static_cast<std::size_t>(dstPitch) +
                   dstOffsetX;
    std::memcpy(dstRow, srcRow, rowBytes);
  }
}

DXMT9_PE_EFFECT_PURE_END

HRESULT copySurfaceRectsCpu(d3d9::IDirect3DSurface9* src9, const d3d9::D3DSURFACE_DESC& srcDesc,
                            const RECT* srcRects, UINT rectCount, d3d9::IDirect3DSurface9* dst9,
                            const d3d9::D3DSURFACE_DESC& dstDesc, const POINT* dstPoints) {
  const std::uint32_t fullW = srcDesc.Width;
  const std::uint32_t fullH = srcDesc.Height;
  const std::uint32_t blockH = computeFormatBlockHeight(static_cast<std::uint32_t>(srcDesc.Format));

  d3d9::D3DLOCKED_RECT srcLr{};
  d3d9::D3DLOCKED_RECT dstLr{};
  HRESULT hr = src9->LockRect(&srcLr, nullptr, D3DLOCK_READONLY);
  if (FAILED(hr)) return hr;
  hr = dst9->LockRect(&dstLr, nullptr, 0u);
  if (FAILED(hr)) {
    src9->UnlockRect();
    return hr;
  }

  const UINT count = (rectCount == 0u || !srcRects) ? 1u : rectCount;
  for (UINT i = 0u; i < count; ++i) {
    RECT r{0, 0, static_cast<LONG>(fullW), static_cast<LONG>(fullH)};
    if (rectCount != 0u && srcRects) {
      r = srcRects[i];
    }
    const LONG dstX = dstPoints ? dstPoints[i].x : r.left;
    const LONG dstY = dstPoints ? dstPoints[i].y : r.top;
    if (r.right <= r.left || r.bottom <= r.top) continue;
    if (r.left < 0 || r.top < 0 || static_cast<UINT>(r.right) > srcDesc.Width ||
        static_cast<UINT>(r.bottom) > srcDesc.Height || dstX < 0 || dstY < 0 ||
        static_cast<UINT>(dstX + (r.right - r.left)) > dstDesc.Width ||
        static_cast<UINT>(dstY + (r.bottom - r.top)) > dstDesc.Height) {
      hr = D3DERR_INVALIDCALL;
      break;
    }

    const std::uint32_t copyW = static_cast<std::uint32_t>(r.right - r.left);
    const std::uint32_t copyH = static_cast<std::uint32_t>(r.bottom - r.top);
    const std::uint32_t rowBytes =
        computeFormatRowBytes(static_cast<std::uint32_t>(srcDesc.Format), copyW);
    const std::uint32_t srcOffsetX =
        computeFormatRowBytes(static_cast<std::uint32_t>(srcDesc.Format),
                              static_cast<std::uint32_t>(r.left));
    const std::uint32_t dstOffsetX =
        computeFormatRowBytes(static_cast<std::uint32_t>(dstDesc.Format),
                              static_cast<std::uint32_t>(dstX));
    const std::uint32_t srcBlockRow = static_cast<std::uint32_t>(r.top) / blockH;
    const std::uint32_t dstBlockRow = static_cast<std::uint32_t>(dstY) / blockH;
    const std::uint32_t rows = (blockH == 1u) ? copyH : ((copyH + blockH - 1u) / blockH);

    copySurfaceRectRowsNv(static_cast<const std::uint8_t*>(srcLr.pBits), srcLr.Pitch, srcBlockRow,
                          srcOffsetX, static_cast<std::uint8_t*>(dstLr.pBits), dstLr.Pitch,
                          dstBlockRow, dstOffsetX, rows, rowBytes);
  }

  dst9->UnlockRect();
  src9->UnlockRect();
  return hr;
}

D3d8StateBlockMask maskForStateBlockType(D3DSTATEBLOCKTYPE type) noexcept {
  return d3d8MaskForStateBlockType(static_cast<std::uint32_t>(type));
}

static_assert((allocVsHandle(0u) >> 1u) == 0u);
static_assert((allocVsHandle(12345u) >> 1u) == 12345u);

bool d3d8ForceStateLockEnabled() noexcept {
  static const bool enabled = []() noexcept {
    char buf[16]{};
    const DWORD len = GetEnvironmentVariableA("DXMT9_PE_FORCE_RECORDER_LOCK", buf, sizeof(buf));
    if (len == 0u || len >= sizeof(buf)) return false;
    return std::strcmp(buf, "1") == 0 || std::strcmp(buf, "true") == 0 ||
           std::strcmp(buf, "TRUE") == 0 || std::strcmp(buf, "yes") == 0 ||
           std::strcmp(buf, "on") == 0;
  }();
  return enabled;
}

}  // namespace

D3D8Device::D3D8Device(D3D8Factory* factory, d3d9::IDirect3DDevice9* inner, DWORD behaviorFlags)
    : factory_(factory), dev9_(inner), behaviorFlags_(behaviorFlags) {
  factory_->AddRef();
  shadow_.swvp = ((behaviorFlags_ & D3DCREATE_SOFTWARE_VERTEXPROCESSING) != 0u);
  stateLockRequired_ =
      ((behaviorFlags_ & D3DCREATE_MULTITHREADED) != 0u) || d3d8ForceStateLockEnabled();
  void* fastIface = nullptr;
  if (dev9_ && SUCCEEDED(dev9_->QueryInterface(dxmt9::d3d9::pe::kIidDxmt9InternalD3D9Device,
                                               &fastIface)) &&
      fastIface != nullptr) {
    fast9_ = static_cast<dxmt9::d3d9::pe::IDxmt9InternalD3D9Device*>(fastIface);
  }
}

D3D8Device::~D3D8Device() {
  if (fast9_) {
    fast9_->Release();
    fast9_ = nullptr;
  }
  for (auto& slot : sbTable_) {
    if (!slot.has_value()) continue;
    if (slot->sb9) slot->sb9->Release();
  }
  sbTable_.clear();
  for (auto& slot : vsTable_) {
    if (!slot.has_value()) continue;
    if (slot->vs9) slot->vs9->Release();
    if (slot->decl9) slot->decl9->Release();
  }
  vsTable_.clear();
  for (auto& slot : psTable_) {
    if (!slot.has_value()) continue;
    if (slot->ps9) slot->ps9->Release();
  }
  psTable_.clear();
  releasePinnedSurfaces();
  if (dev9_) {
    dev9_->Release();
    dev9_ = nullptr;
  }
  if (factory_) {
    factory_->Release();
    factory_ = nullptr;
  }
}

void D3D8Device::releasePinnedSurfaces() noexcept {
  releasePinnedSurfaceList(this, pinnedSurfaces_);
}

DXMT9_PE_EFFECT_PURE_BEGIN

VsEntry* D3D8Device::findVsEntry(DWORD handle) noexcept {
  if (!isVertexShaderHandle(handle)) return nullptr;
  const std::size_t slot = static_cast<std::size_t>(handle >> 1u);
  return (slot < vsTable_.size() && vsTable_[slot].has_value()) ? &*vsTable_[slot] : nullptr;
}

const VsEntry* D3D8Device::findVsEntry(DWORD handle) const noexcept {
  if (!isVertexShaderHandle(handle)) return nullptr;
  const std::size_t slot = static_cast<std::size_t>(handle >> 1u);
  return (slot < vsTable_.size() && vsTable_[slot].has_value()) ? &*vsTable_[slot] : nullptr;
}

PsEntry* D3D8Device::findPsEntry(DWORD handle) noexcept {
  if (handle == 0u) return nullptr;
  const std::size_t slot = static_cast<std::size_t>(handle - 1u);
  return (slot < psTable_.size() && psTable_[slot].has_value()) ? &*psTable_[slot] : nullptr;
}

const PsEntry* D3D8Device::findPsEntry(DWORD handle) const noexcept {
  if (handle == 0u) return nullptr;
  const std::size_t slot = static_cast<std::size_t>(handle - 1u);
  return (slot < psTable_.size() && psTable_[slot].has_value()) ? &*psTable_[slot] : nullptr;
}

StateBlockEntry* D3D8Device::findSbEntry(DWORD token) noexcept {
  const auto slot = sbTokenToSlot(static_cast<std::uint32_t>(token));
  if (!slot.has_value()) return nullptr;
  const std::size_t idx = static_cast<std::size_t>(*slot);
  return (idx < sbTable_.size() && sbTable_[idx].has_value()) ? &*sbTable_[idx] : nullptr;
}

const StateBlockEntry* D3D8Device::findSbEntry(DWORD token) const noexcept {
  const auto slot = sbTokenToSlot(static_cast<std::uint32_t>(token));
  if (!slot.has_value()) return nullptr;
  const std::size_t idx = static_cast<std::size_t>(*slot);
  return (idx < sbTable_.size() && sbTable_[idx].has_value()) ? &*sbTable_[idx] : nullptr;
}

DXMT9_PE_EFFECT_PURE_END

[[gnu::cold]] [[gnu::noinline]] void D3D8Device::replayConstPatches(
    const std::vector<PreconvertedConstPatch>& consts) noexcept {
  for (const PreconvertedConstPatch& patch : consts) {
    if (patch.count == 0u || patch.floats.size() < patch.count * 4u) continue;
    dev9_->SetVertexShaderConstantF(patch.address, patch.floats.data(), patch.count);
  }
}

DXMT9_PE_EFFECT_PURE_BEGIN

void D3D8Device::captureShadowDelta(const D3d8StateBlockMask& mask,
                                    D3d8ShadowState& outSnap) const {
  captureD3d8ShadowDelta(shadow_, mask, outSnap);
}

void D3D8Device::applyShadowDelta(const D3d8StateBlockMask& mask, const D3d8ShadowState& snap) {
  applyD3d8ShadowDelta(mask, snap, shadow_);
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Device::QueryInterface(REFIID riid, void** ppv) noexcept {
  if (!ppv) return E_POINTER;
  if (IsEqualGUID(riid, kIidIUnknown) || IsEqualGUID(riid, kIidIDirect3DDevice8)) {
    *ppv = static_cast<IDirect3DDevice8*>(this);
    AddRef();
    return S_OK;
  }
  *ppv = nullptr;
  return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE D3D8Device::AddRef() noexcept {
  return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
}

ULONG STDMETHODCALLTYPE D3D8Device::Release() noexcept {
  const ULONG next = refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
  if (next == 0u) {
    // D3D8DeviceStImpl overrides Release() with its own `delete this;` and adds
    // no data members; reaching this body implies dynamic type D3D8Device.
    this->dxmt9::d3d8::D3D8Device::~D3D8Device();
    ::operator delete(this);
  }
  return next;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::TestCooperativeLevel() noexcept {
  return dev9_->TestCooperativeLevel();
}

UINT STDMETHODCALLTYPE D3D8Device::GetAvailableTextureMem() noexcept {
  return dev9_->GetAvailableTextureMem();
}

HRESULT STDMETHODCALLTYPE D3D8Device::ResourceManagerDiscardBytes(DWORD bytes) noexcept {
  if (bytes == 0u) {
    return dev9_->EvictManagedResources();
  }
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Device::GetDirect3D(IDirect3D8** ppD3D8) noexcept {
  if (!ppD3D8) return D3DERR_INVALIDCALL;
  factory_->AddRef();
  *ppD3D8 = factory_;
  return S_OK;
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetDeviceCaps(D3DCAPS8* pCaps) noexcept {
  if (!pCaps) return D3DERR_INVALIDCALL;
  d3d9::D3DCAPS9 caps9{};
  const HRESULT hr = dev9_->GetDeviceCaps(&caps9);
  if (FAILED(hr)) return hr;
  toD3d8Caps(caps9, *pCaps);
  return hr;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::GetDisplayMode(D3DDISPLAYMODE* pMode) noexcept {
  if (!pMode) return D3DERR_INVALIDCALL;
  return dev9_->GetDisplayMode(0u, reinterpret_cast<d3d9::D3DDISPLAYMODE*>(pMode));
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetCreationParameters(
    D3DDEVICE_CREATION_PARAMETERS* pParams) noexcept {
  return dev9_->GetCreationParameters(
      reinterpret_cast<d3d9::D3DDEVICE_CREATION_PARAMETERS*>(pParams));
}

HRESULT STDMETHODCALLTYPE D3D8Device::SetCursorProperties(UINT xHot, UINT yHot,
                                                          IDirect3DSurface8* pCursorBitmap) noexcept {
  return dev9_->SetCursorProperties(xHot, yHot, unwrapSurface(pCursorBitmap));
}

void STDMETHODCALLTYPE D3D8Device::SetCursorPosition(UINT xScreen, UINT yScreen, DWORD flags) noexcept {
  dev9_->SetCursorPosition(static_cast<int>(xScreen), static_cast<int>(yScreen), flags);
}

WINBOOL STDMETHODCALLTYPE D3D8Device::ShowCursor(WINBOOL bShow) noexcept {
  return dev9_->ShowCursor(bShow);
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Device::CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pPP,
                                                                IDirect3DSwapChain8** ppSC) noexcept {
  if (!pPP || !ppSC) return D3DERR_INVALIDCALL;
  *ppSC = nullptr;

  d3d9::D3DPRESENT_PARAMETERS pp9{};
  toD3d9PresentParams(*pPP, pp9);
  d3d9::IDirect3DSwapChain9* sc9 = nullptr;
  const HRESULT hr = dev9_->CreateAdditionalSwapChain(&pp9, &sc9);
  if (FAILED(hr) || !sc9) return hr;
  writeBackPresentParams8(pp9, *pPP);

  *ppSC = createSwapChainWrapper(this, sc9);
  if (!*ppSC) {
    sc9->Release();
    return E_OUTOFMEMORY;
  }
  return D3D_OK;
}

HRESULT STDMETHODCALLTYPE D3D8Device::Reset(D3DPRESENT_PARAMETERS* pPP) noexcept {
  if (!pPP) return D3DERR_INVALIDCALL;
  d3d9::D3DPRESENT_PARAMETERS pp9{};
  toD3d9PresentParams(*pPP, pp9);
  const HRESULT hr = dev9_->Reset(&pp9);
  if (SUCCEEDED(hr)) {
    writeBackPresentParams8(pp9, *pPP);
    releasePinnedSurfaces();
    rtChangedSinceReset_ = false;
    dsChangedSinceReset_ = false;
    D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
    resetD3d8ShadowState(shadow_, (behaviorFlags_ & D3DCREATE_SOFTWARE_VERTEXPROCESSING) != 0u);
    vsShadowSynced_ = false;
    psShadowSynced_ = false;
    recordingStateBlock_ = false;
    recordingMask_ = {};
    recordingValues_ = {};
  }
  return hr;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::Present(const RECT* pSrc, const RECT* pDst, HWND hWnd,
                                              const RGNDATA* pDirty) noexcept {
  return dev9_->Present(pSrc, pDst, hWnd, pDirty);
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Device::GetBackBuffer(UINT backBuffer, D3DBACKBUFFER_TYPE type,
                                                    IDirect3DSurface8** ppBackBuffer) noexcept {
  if (!ppBackBuffer) return D3DERR_INVALIDCALL;
  *ppBackBuffer = nullptr;
  d3d9::IDirect3DSurface9* surf9 = nullptr;
  const HRESULT hr =
      dev9_->GetBackBuffer(0u, backBuffer, static_cast<d3d9::D3DBACKBUFFER_TYPE>(type), &surf9);
  if (FAILED(hr) || !surf9) return hr;
  *ppBackBuffer = wrapPinnedSurface(this, pinnedSurfaces_, surf9);
  surf9->Release();
  return *ppBackBuffer ? S_OK : E_OUTOFMEMORY;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::GetRasterStatus(D3DRASTER_STATUS* pStatus) noexcept {
  return dev9_->GetRasterStatus(0u, reinterpret_cast<d3d9::D3DRASTER_STATUS*>(pStatus));
}

void STDMETHODCALLTYPE D3D8Device::SetGammaRamp(DWORD flags, const D3DGAMMARAMP* pRamp) noexcept {
  dev9_->SetGammaRamp(0u, flags, reinterpret_cast<const d3d9::D3DGAMMARAMP*>(pRamp));
}

void STDMETHODCALLTYPE D3D8Device::GetGammaRamp(D3DGAMMARAMP* pRamp) noexcept {
  dev9_->GetGammaRamp(0u, reinterpret_cast<d3d9::D3DGAMMARAMP*>(pRamp));
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Device::CreateTexture(UINT width, UINT height, UINT levels,
                                                    DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                                    IDirect3DTexture8** ppTex) noexcept {
  if (!ppTex) return D3DERR_INVALIDCALL;
  *ppTex = nullptr;
  d3d9::IDirect3DTexture9* tex9 = nullptr;
  const HRESULT hr = dev9_->CreateTexture(width, height, levels, usage, toD3d9Format(fmt),
                                          toD3d9Pool(pool), &tex9, nullptr);
  if (FAILED(hr) || !tex9) return hr;
  *ppTex = adoptTexture(this, tex9);
  return *ppTex ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE D3D8Device::CreateVolumeTexture(UINT width, UINT height, UINT depth,
                                                          UINT levels, DWORD usage, D3DFORMAT fmt,
                                                          D3DPOOL pool,
                                                          IDirect3DVolumeTexture8** ppTex) noexcept {
  if (!ppTex) return D3DERR_INVALIDCALL;
  *ppTex = nullptr;
  d3d9::IDirect3DVolumeTexture9* tex9 = nullptr;
  const HRESULT hr = dev9_->CreateVolumeTexture(
      width, height, depth, levels, usage, toD3d9Format(fmt), toD3d9Pool(pool), &tex9, nullptr);
  if (FAILED(hr) || !tex9) return hr;
  *ppTex = adoptVolumeTexture(this, tex9);
  return *ppTex ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE D3D8Device::CreateCubeTexture(UINT edgeLen, UINT levels, DWORD usage,
                                                        D3DFORMAT fmt, D3DPOOL pool,
                                                        IDirect3DCubeTexture8** ppTex) noexcept {
  if (!ppTex) return D3DERR_INVALIDCALL;
  *ppTex = nullptr;
  d3d9::IDirect3DCubeTexture9* tex9 = nullptr;
  const HRESULT hr = dev9_->CreateCubeTexture(edgeLen, levels, usage, toD3d9Format(fmt),
                                              toD3d9Pool(pool), &tex9, nullptr);
  if (FAILED(hr) || !tex9) return hr;
  *ppTex = adoptCubeTexture(this, tex9);
  return *ppTex ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE D3D8Device::CreateVertexBuffer(UINT len, DWORD usage, DWORD fvf,
                                                         D3DPOOL pool,
                                                         IDirect3DVertexBuffer8** ppVB) noexcept {
  if (!ppVB) return D3DERR_INVALIDCALL;
  *ppVB = nullptr;
  d3d9::IDirect3DVertexBuffer9* vb9 = nullptr;
  const HRESULT hr = dev9_->CreateVertexBuffer(len, usage, fvf, toD3d9Pool(pool), &vb9, nullptr);
  if (FAILED(hr) || !vb9) return hr;
  *ppVB = adoptVertexBuffer(this, vb9);
  return *ppVB ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE D3D8Device::CreateIndexBuffer(UINT len, DWORD usage, D3DFORMAT fmt,
                                                        D3DPOOL pool,
                                                        IDirect3DIndexBuffer8** ppIB) noexcept {
  if (!ppIB) return D3DERR_INVALIDCALL;
  *ppIB = nullptr;
  d3d9::IDirect3DIndexBuffer9* ib9 = nullptr;
  const HRESULT hr =
      dev9_->CreateIndexBuffer(len, usage, toD3d9Format(fmt), toD3d9Pool(pool), &ib9, nullptr);
  if (FAILED(hr) || !ib9) return hr;
  *ppIB = adoptIndexBuffer(this, ib9);
  return *ppIB ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE D3D8Device::CreateRenderTarget(UINT width, UINT height, D3DFORMAT fmt,
                                                         D3DMULTISAMPLE_TYPE ms, WINBOOL lockable,
                                                         IDirect3DSurface8** ppSurf) noexcept {
  if (!ppSurf) return D3DERR_INVALIDCALL;
  *ppSurf = nullptr;
  d3d9::IDirect3DSurface9* surf9 = nullptr;
  const HRESULT hr = dev9_->CreateRenderTarget(width, height, toD3d9Format(fmt), toD3d9MsType(ms),
                                               0u, lockable, &surf9, nullptr);
  if (FAILED(hr) || !surf9) return hr;
  *ppSurf = adoptSurface(this, surf9);
  return *ppSurf ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE D3D8Device::CreateDepthStencilSurface(UINT width, UINT height,
                                                                D3DFORMAT fmt,
                                                                D3DMULTISAMPLE_TYPE ms,
                                                                IDirect3DSurface8** ppSurf) noexcept {
  if (!ppSurf) return D3DERR_INVALIDCALL;
  *ppSurf = nullptr;
  d3d9::IDirect3DSurface9* surf9 = nullptr;
  const HRESULT hr = dev9_->CreateDepthStencilSurface(width, height, toD3d9Format(fmt),
                                                      toD3d9MsType(ms), 0u, FALSE, &surf9, nullptr);
  if (FAILED(hr) || !surf9) return hr;
  *ppSurf = adoptSurface(this, surf9);
  return *ppSurf ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE D3D8Device::CreateImageSurface(UINT width, UINT height, D3DFORMAT fmt,
                                                         IDirect3DSurface8** ppSurf) noexcept {
  if (!ppSurf) return D3DERR_INVALIDCALL;
  *ppSurf = nullptr;
  d3d9::IDirect3DSurface9* surf9 = nullptr;
  const HRESULT hr = dev9_->CreateOffscreenPlainSurface(width, height, toD3d9Format(fmt),
                                                        d3d9::D3DPOOL_SYSTEMMEM, &surf9, nullptr);
  if (FAILED(hr) || !surf9) return hr;

  d3d9::D3DLOCKED_RECT lr{};
  if (SUCCEEDED(surf9->LockRect(&lr, nullptr, 0u)) && lr.pBits != nullptr) {
    const std::uint32_t rowBytes = computeFormatRowBytes(static_cast<std::uint32_t>(fmt), width);
    const std::uint32_t blockH = computeFormatBlockHeight(static_cast<std::uint32_t>(fmt));
    const std::uint32_t rows = (blockH == 1u) ? height : ((height + blockH - 1u) / blockH);
    for (std::uint32_t row = 0u; row < rows; ++row) {
      std::memset(static_cast<std::uint8_t*>(lr.pBits) +
                      static_cast<std::size_t>(row) * static_cast<std::size_t>(lr.Pitch),
                  0, rowBytes);
    }
    surf9->UnlockRect();
  }

  *ppSurf = adoptSurface(this, surf9);
  return *ppSurf ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE D3D8Device::CopyRects(IDirect3DSurface8* pSrc, const RECT* pSrcRects,
                                                UINT cRects, IDirect3DSurface8* pDst,
                                                const POINT* pDstPts) noexcept {
  if (!pSrc || !pDst) return D3DERR_INVALIDCALL;
  d3d9::IDirect3DSurface9* src9 = unwrapSurface(pSrc);
  d3d9::IDirect3DSurface9* dst9 = unwrapSurface(pDst);
  d3d9::D3DSURFACE_DESC srcDesc{};
  d3d9::D3DSURFACE_DESC dstDesc{};
  HRESULT hr = src9->GetDesc(&srcDesc);
  if (FAILED(hr)) return hr;
  hr = dst9->GetDesc(&dstDesc);
  if (FAILED(hr)) return hr;
  if (srcDesc.Format != dstDesc.Format) return D3DERR_INVALIDCALL;

  const CopyRectsPath path = dispatchCopyRectsPool(toPoolKind(toD3d8Pool(srcDesc.Pool)),
                                                   toPoolKind(toD3d8Pool(dstDesc.Pool)));
  switch (path) {
    case CopyRectsPath::UpdateSurface: {
      if (cRects == 0u || !pSrcRects) {
        return dev9_->UpdateSurface(src9, nullptr, dst9, pDstPts);
      }
      for (UINT i = 0u; i < cRects; ++i) {
        hr = dev9_->UpdateSurface(src9, &pSrcRects[i], dst9, pDstPts ? &pDstPts[i] : nullptr);
        if (FAILED(hr)) return hr;
      }
      return D3D_OK;
    }
    case CopyRectsPath::StretchRectNone: {
      if (cRects == 0u || !pSrcRects) {
        return dev9_->StretchRect(src9, nullptr, dst9, nullptr, d3d9::D3DTEXF_NONE);
      }
      for (UINT i = 0u; i < cRects; ++i) {
        const RECT& sr = pSrcRects[i];
        const LONG w = sr.right - sr.left;
        const LONG h = sr.bottom - sr.top;
        RECT dr = pDstPts ? RECT{pDstPts[i].x, pDstPts[i].y, pDstPts[i].x + w, pDstPts[i].y + h}
                          : sr;
        hr = dev9_->StretchRect(src9, &sr, dst9, &dr, d3d9::D3DTEXF_NONE);
        if (FAILED(hr)) return hr;
      }
      return D3D_OK;
    }
    case CopyRectsPath::GetRenderTargetData: {
      if ((cRects == 0u || !pSrcRects) && !pDstPts && srcDesc.Width == dstDesc.Width &&
          srcDesc.Height == dstDesc.Height) {
        return dev9_->GetRenderTargetData(src9, dst9);
      }
      d3d9::IDirect3DSurface9* scratch = nullptr;
      hr = dev9_->CreateOffscreenPlainSurface(srcDesc.Width, srcDesc.Height, srcDesc.Format,
                                              d3d9::D3DPOOL_SYSTEMMEM, &scratch, nullptr);
      if (FAILED(hr) || !scratch) return hr;
      hr = dev9_->GetRenderTargetData(src9, scratch);
      if (SUCCEEDED(hr)) {
        hr = copySurfaceRectsCpu(scratch, srcDesc, pSrcRects, cRects, dst9, dstDesc, pDstPts);
      }
      scratch->Release();
      return hr;
    }
    case CopyRectsPath::CpuLockRectCopy:
      return copySurfaceRectsCpu(src9, srcDesc, pSrcRects, cRects, dst9, dstDesc, pDstPts);
  }
  return D3DERR_INVALIDCALL;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::UpdateTexture(IDirect3DBaseTexture8* pSrc,
                                                    IDirect3DBaseTexture8* pDst) noexcept {
  return dev9_->UpdateTexture(unwrapBaseTexture(pSrc), unwrapBaseTexture(pDst));
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetFrontBuffer(IDirect3DSurface8* pDst) noexcept {
  return dev9_->GetFrontBufferData(0u, unwrapSurface(pDst));
}

HRESULT STDMETHODCALLTYPE D3D8Device::SetRenderTarget(IDirect3DSurface8* pRT,
                                                      IDirect3DSurface8* pDS) noexcept {
  d3d9::IDirect3DSurface9* rt9 = unwrapSurface(pRT);
  d3d9::IDirect3DSurface9* ds9 = unwrapSurface(pDS);
  HRESULT hr = D3D_OK;
  if (__builtin_expect(fast9_ != nullptr, 1)) {
    hr = fast9_->SetRenderTarget0AndDepthStencil(rt9, pRT != nullptr ? TRUE : FALSE, ds9);
  } else {
    if (pRT != nullptr) {
      hr = dev9_->SetRenderTarget(0u, rt9);
    }
    if (SUCCEEDED(hr)) {
      hr = dev9_->SetDepthStencilSurface(ds9);
    }
  }
  if (SUCCEEDED(hr)) {
    if (pRT != nullptr) rtChangedSinceReset_ = true;
    dsChangedSinceReset_ = true;
  }
  return hr;
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Device::GetRenderTarget(IDirect3DSurface8** ppRT) noexcept {
  if (!ppRT) return D3DERR_INVALIDCALL;
  *ppRT = nullptr;
  d3d9::IDirect3DSurface9* surf9 = nullptr;
  const HRESULT hr = dev9_->GetRenderTarget(0u, &surf9);
  if (FAILED(hr) || !surf9) return hr;
  *ppRT = !rtChangedSinceReset_ ? wrapPinnedSurface(this, pinnedSurfaces_, surf9)
                                : wrapSurface(this, surf9);
  surf9->Release();
  return *ppRT ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetDepthStencilSurface(IDirect3DSurface8** ppDS) noexcept {
  if (!ppDS) return D3DERR_INVALIDCALL;
  *ppDS = nullptr;
  d3d9::IDirect3DSurface9* surf9 = nullptr;
  const HRESULT hr = dev9_->GetDepthStencilSurface(&surf9);
  if (FAILED(hr) || !surf9) return hr;
  *ppDS = !dsChangedSinceReset_ ? wrapPinnedSurface(this, pinnedSurfaces_, surf9)
                                : wrapSurface(this, surf9);
  surf9->Release();
  return *ppDS ? S_OK : E_OUTOFMEMORY;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::BeginScene() noexcept {
  return dev9_->BeginScene();
}

HRESULT STDMETHODCALLTYPE D3D8Device::EndScene() noexcept {
  return dev9_->EndScene();
}

HRESULT STDMETHODCALLTYPE D3D8Device::Clear(DWORD count, const D3DRECT* pRects, DWORD flags,
                                            D3DCOLOR color, float z, DWORD stencil) noexcept {
  return dev9_->Clear(count, pRects, flags, color, z, stencil);
}

HRESULT STDMETHODCALLTYPE D3D8Device::SetTransform(D3DTRANSFORMSTATETYPE state,
                                                   const D3DMATRIX* pMatrix) noexcept {
  return dev9_->SetTransform(static_cast<d3d9::D3DTRANSFORMSTATETYPE>(state), pMatrix);
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetTransform(D3DTRANSFORMSTATETYPE state,
                                                   D3DMATRIX* pMatrix) noexcept {
  return dev9_->GetTransform(static_cast<d3d9::D3DTRANSFORMSTATETYPE>(state), pMatrix);
}

HRESULT STDMETHODCALLTYPE D3D8Device::MultiplyTransform(D3DTRANSFORMSTATETYPE state,
                                                        const D3DMATRIX* pMatrix) noexcept {
  return dev9_->MultiplyTransform(static_cast<d3d9::D3DTRANSFORMSTATETYPE>(state), pMatrix);
}

HRESULT STDMETHODCALLTYPE D3D8Device::SetViewport(const D3DVIEWPORT8* pVP) noexcept {
  return dev9_->SetViewport(reinterpret_cast<const d3d9::D3DVIEWPORT9*>(pVP));
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetViewport(D3DVIEWPORT8* pVP) noexcept {
  return dev9_->GetViewport(reinterpret_cast<d3d9::D3DVIEWPORT9*>(pVP));
}

HRESULT STDMETHODCALLTYPE D3D8Device::SetMaterial(const D3DMATERIAL8* pMat) noexcept {
  return dev9_->SetMaterial(reinterpret_cast<const d3d9::D3DMATERIAL9*>(pMat));
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetMaterial(D3DMATERIAL8* pMat) noexcept {
  return dev9_->GetMaterial(reinterpret_cast<d3d9::D3DMATERIAL9*>(pMat));
}

HRESULT STDMETHODCALLTYPE D3D8Device::SetLight(DWORD index, const D3DLIGHT8* pLight) noexcept {
  return dev9_->SetLight(index, reinterpret_cast<const d3d9::D3DLIGHT9*>(pLight));
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetLight(DWORD index, D3DLIGHT8* pLight) noexcept {
  return dev9_->GetLight(index, reinterpret_cast<d3d9::D3DLIGHT9*>(pLight));
}

HRESULT STDMETHODCALLTYPE D3D8Device::LightEnable(DWORD index, WINBOOL enable) noexcept {
  return dev9_->LightEnable(index, enable);
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetLightEnable(DWORD index, WINBOOL* pEnable) noexcept {
  return dev9_->GetLightEnable(index, pEnable);
}

HRESULT STDMETHODCALLTYPE D3D8Device::SetClipPlane(DWORD index, const float* pPlane) noexcept {
  return dev9_->SetClipPlane(index, pPlane);
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetClipPlane(DWORD index, float* pPlane) noexcept {
  return dev9_->GetClipPlane(index, pPlane);
}

DXMT9_PE_EFFECT_PURE_END

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::SetRenderState(D3DRENDERSTATETYPE state,
                                                     DWORD value) noexcept {
  if (__builtin_expect(classifyD3d8RenderState(static_cast<std::uint32_t>(state)) ==
                           D3d8RsAction::ForwardToD3d9,
                       1)) {
    return dev9_->SetRenderState(static_cast<d3d9::D3DRENDERSTATETYPE>(state), value);
  }
  return setRenderStateSpecialSlow(state, value);
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetRenderState(D3DRENDERSTATETYPE state,
                                                     DWORD* pValue) noexcept {
  if (!pValue) return D3DERR_INVALIDCALL;
  if (__builtin_expect(classifyD3d8RenderState(static_cast<std::uint32_t>(state)) ==
                           D3d8RsAction::ForwardToD3d9,
                       1)) {
    return dev9_->GetRenderState(static_cast<d3d9::D3DRENDERSTATETYPE>(state), pValue);
  }
  return getRenderStateSpecialSlow(state, pValue);
}

DXMT9_PE_EFFECT_PURE_END

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::setRenderStateSpecialSlow(
    D3DRENDERSTATETYPE state, DWORD value) noexcept {
  switch (classifyD3d8RenderState(static_cast<std::uint32_t>(state))) {
    case D3d8RsAction::MapZBiasToDepthBias: {
      {
        D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
        if (recordingStateBlock_) {
          recordingMask_.zbias = true;
          recordingValues_.zbias = value;
        } else {
          shadow_.zbias = value;
        }
      }
      return dev9_->SetRenderState(d3d9::D3DRS_DEPTHBIAS, zbiasToDepthBiasBits(value));
    }
    case D3d8RsAction::RouteSwvpMethod: {
      const bool enable = (value != 0u);
      {
        D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
        if (recordingStateBlock_) {
          recordingMask_.swvp = true;
          recordingValues_.swvp = enable;
        } else {
          shadow_.swvp = enable;
        }
      }
      dev9_->SetSoftwareVertexProcessing(enable ? TRUE : FALSE);
      return D3D_OK;
    }
    case D3d8RsAction::RouteNPatchMode: {
      {
        D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
        if (recordingStateBlock_) {
          recordingMask_.patchSegs = true;
          recordingValues_.patchSegments = value;
        } else {
          shadow_.patchSegments = value;
        }
      }
      return dev9_->SetNPatchMode(std::bit_cast<float>(static_cast<std::uint32_t>(value)));
    }
    case D3d8RsAction::ShadowNoOp: {
      D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
      if (state == D3DRS_LINEPATTERN) {
        if (recordingStateBlock_) {
          recordingMask_.linePattern = true;
          recordingValues_.linePattern = value;
        } else {
          shadow_.linePattern = value;
        }
      } else if (state == D3DRS_ZVISIBLE) {
        if (recordingStateBlock_) {
          recordingMask_.zVisible = true;
          recordingValues_.zVisible = value;
        } else {
          shadow_.zVisible = value;
        }
      } else if (state == D3DRS_EDGEANTIALIAS) {
        if (recordingStateBlock_) {
          recordingMask_.edgeAntialias = true;
          recordingValues_.edgeAntialias = value;
        } else {
          shadow_.edgeAntialias = value;
        }
      }
      return D3D_OK;
    }
    case D3d8RsAction::ForwardToD3d9:
      return dev9_->SetRenderState(static_cast<d3d9::D3DRENDERSTATETYPE>(state), value);
  }
  return D3DERR_INVALIDCALL;
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::getRenderStateSpecialSlow(
    D3DRENDERSTATETYPE state, DWORD* pValue) noexcept {
  switch (classifyD3d8RenderState(static_cast<std::uint32_t>(state))) {
    case D3d8RsAction::MapZBiasToDepthBias: {
      D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
      *pValue = shadow_.zbias;
      return D3D_OK;
    }
    case D3d8RsAction::RouteSwvpMethod: {
      D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
      *pValue = shadow_.swvp ? 1u : 0u;
      return D3D_OK;
    }
    case D3d8RsAction::RouteNPatchMode: {
      D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
      *pValue = shadow_.patchSegments;
      return D3D_OK;
    }
    case D3d8RsAction::ShadowNoOp: {
      D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
      if (state == D3DRS_LINEPATTERN) {
        *pValue = shadow_.linePattern;
      } else if (state == D3DRS_ZVISIBLE) {
        *pValue = shadow_.zVisible;
      } else if (state == D3DRS_EDGEANTIALIAS) {
        *pValue = shadow_.edgeAntialias;
      }
      return D3D_OK;
    }
    case D3d8RsAction::ForwardToD3d9:
      return dev9_->GetRenderState(static_cast<d3d9::D3DRENDERSTATETYPE>(state), pValue);
  }
  return D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE D3D8Device::BeginStateBlock() noexcept {
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return beginStateBlockMtSlow();
  }
  if (recordingStateBlock_) return D3DERR_INVALIDCALL;
  const HRESULT hr = dev9_->BeginStateBlock();
  if (FAILED(hr)) return hr;
  recordingStateBlock_ = true;
  recordingMask_ = {};
  recordingValues_ = {};
  return D3D_OK;
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::beginStateBlockMtSlow() noexcept {
  {
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (recordingStateBlock_) return D3DERR_INVALIDCALL;
  }
  const HRESULT hr = dev9_->BeginStateBlock();
  if (FAILED(hr)) return hr;
  std::lock_guard<std::mutex> lock(stateMutex_);
  recordingStateBlock_ = true;
  recordingMask_ = {};
  recordingValues_ = {};
  return D3D_OK;
}

HRESULT STDMETHODCALLTYPE D3D8Device::EndStateBlock(DWORD* pToken) noexcept {
  if (!pToken) return D3DERR_INVALIDCALL;
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return endStateBlockMtSlow(pToken);
  }
  if (!recordingStateBlock_) return D3DERR_INVALIDCALL;
  d3d9::IDirect3DStateBlock9* sb9 = nullptr;
  const HRESULT hr = dev9_->EndStateBlock(&sb9);
  recordingStateBlock_ = false;
  if (FAILED(hr) || !sb9) return hr;
  if (nextSbToken_ == 0xffffffffu) {
    sb9->Release();
    return E_OUTOFMEMORY;
  }
  const DWORD token = nextSbToken_++;
  const std::size_t slot =
      static_cast<std::size_t>(*sbTokenToSlot(static_cast<std::uint32_t>(token)));
  if (sbTable_.size() <= slot) {
    sbTable_.resize(slot + 1u);
  }
  sbTable_[slot].emplace(StateBlockEntry{
      .sb9 = sb9,
      .mask = recordingMask_,
      .snapshot = recordingValues_,
  });
  *pToken = token;
  return D3D_OK;
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::endStateBlockMtSlow(DWORD* pToken) noexcept {
  {
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (!recordingStateBlock_) return D3DERR_INVALIDCALL;
  }
  d3d9::IDirect3DStateBlock9* sb9 = nullptr;
  const HRESULT hr = dev9_->EndStateBlock(&sb9);
  std::lock_guard<std::mutex> lock(stateMutex_);
  recordingStateBlock_ = false;
  if (FAILED(hr) || !sb9) return hr;
  if (nextSbToken_ == 0xffffffffu) {
    sb9->Release();
    return E_OUTOFMEMORY;
  }
  const DWORD token = nextSbToken_++;
  const std::size_t slot =
      static_cast<std::size_t>(*sbTokenToSlot(static_cast<std::uint32_t>(token)));
  if (sbTable_.size() <= slot) {
    sbTable_.resize(slot + 1u);
  }
  sbTable_[slot].emplace(StateBlockEntry{
      .sb9 = sb9,
      .mask = recordingMask_,
      .snapshot = recordingValues_,
  });
  *pToken = token;
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::ApplyStateBlock(DWORD token) noexcept {
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return applyStateBlockMtSlow(token);
  }
  // F-D3D8-1.5: ST device borrows entry->sb9 under thread confinement (zero AddRef/Release).
  const StateBlockEntry* entry = findSbEntry(token);
  if (!entry) return D3DERR_INVALIDCALL;
  const HRESULT hr = entry->sb9->Apply();
  if (SUCCEEDED(hr)) {
    if (entry->mask.swvp) {
      dev9_->SetSoftwareVertexProcessing(entry->snapshot.swvp ? TRUE : FALSE);
    }
    D3d8StateBlockMask safeMask = entry->mask;
    if (safeMask.vs && isVertexShaderHandle(entry->snapshot.activeVs) &&
        findVsEntry(entry->snapshot.activeVs) == nullptr) {
      safeMask.vs = false;
    }
    if (safeMask.ps && entry->snapshot.activePs != 0u &&
        findPsEntry(entry->snapshot.activePs) == nullptr) {
      safeMask.ps = false;
    }
    applyShadowDelta(safeMask, entry->snapshot);
    vsShadowSynced_ = false;
    psShadowSynced_ = false;
  }
  return hr;
}

HRESULT STDMETHODCALLTYPE D3D8Device::CaptureStateBlock(DWORD token) noexcept {
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return captureStateBlockMtSlow(token);
  }
  // F-D3D8-1.5: ST device borrows entry->sb9 under thread confinement (zero AddRef/Release).
  StateBlockEntry* entry = findSbEntry(token);
  if (!entry) return D3DERR_INVALIDCALL;
  const HRESULT hr = entry->sb9->Capture();
  if (SUCCEEDED(hr)) {
    captureShadowDelta(entry->mask, entry->snapshot);
  }
  return hr;
}

DXMT9_PE_EFFECT_PURE_END

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::applyStateBlockMtSlow(DWORD token) noexcept {
  d3d9::IDirect3DStateBlock9* sb9 = nullptr;
  D3d8StateBlockMask mask{};
  D3d8ShadowState snap{};
  {
    std::lock_guard<std::mutex> lock(stateMutex_);
    const StateBlockEntry* entry = findSbEntry(token);
    if (!entry) return D3DERR_INVALIDCALL;
    sb9 = entry->sb9;
    sb9->AddRef();
    mask = entry->mask;
    snap = entry->snapshot;
  }
  const HRESULT hr = sb9->Apply();
  sb9->Release();
  if (SUCCEEDED(hr)) {
    if (mask.swvp) {
      dev9_->SetSoftwareVertexProcessing(snap.swvp ? TRUE : FALSE);
    }
    std::lock_guard<std::mutex> lock(stateMutex_);
    D3d8StateBlockMask safeMask = mask;
    if (safeMask.vs && isVertexShaderHandle(snap.activeVs) &&
        findVsEntry(snap.activeVs) == nullptr) {
      safeMask.vs = false;
    }
    if (safeMask.ps && snap.activePs != 0u && findPsEntry(snap.activePs) == nullptr) {
      safeMask.ps = false;
    }
    applyShadowDelta(safeMask, snap);
    vsShadowSynced_ = false;
    psShadowSynced_ = false;
  }
  return hr;
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::captureStateBlockMtSlow(DWORD token) noexcept {
  d3d9::IDirect3DStateBlock9* sb9 = nullptr;
  {
    std::lock_guard<std::mutex> lock(stateMutex_);
    const StateBlockEntry* entry = findSbEntry(token);
    if (!entry) return D3DERR_INVALIDCALL;
    sb9 = entry->sb9;
    sb9->AddRef();
  }
  const HRESULT hr = sb9->Capture();
  sb9->Release();
  if (SUCCEEDED(hr)) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    StateBlockEntry* entry = findSbEntry(token);
    if (entry) {
      captureShadowDelta(entry->mask, entry->snapshot);
    }
  }
  return hr;
}

HRESULT STDMETHODCALLTYPE D3D8Device::DeleteStateBlock(DWORD token) noexcept {
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return deleteStateBlockMtSlow(token);
  }
  const auto slotOpt = sbTokenToSlot(static_cast<std::uint32_t>(token));
  if (!slotOpt.has_value()) return D3DERR_INVALIDCALL;
  const std::size_t slot = static_cast<std::size_t>(*slotOpt);
  if (slot >= sbTable_.size() || !sbTable_[slot].has_value()) return D3DERR_INVALIDCALL;
  d3d9::IDirect3DStateBlock9* sb9 = sbTable_[slot]->sb9;
  sbTable_[slot].reset();
  if (sb9) sb9->Release();
  return D3D_OK;
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::deleteStateBlockMtSlow(DWORD token) noexcept {
  d3d9::IDirect3DStateBlock9* sb9 = nullptr;
  {
    std::lock_guard<std::mutex> lock(stateMutex_);
    const auto slotOpt = sbTokenToSlot(static_cast<std::uint32_t>(token));
    if (!slotOpt.has_value()) return D3DERR_INVALIDCALL;
    const std::size_t slot = static_cast<std::size_t>(*slotOpt);
    if (slot >= sbTable_.size() || !sbTable_[slot].has_value()) return D3DERR_INVALIDCALL;
    sb9 = sbTable_[slot]->sb9;
    sbTable_[slot].reset();
  }
  if (sb9) sb9->Release();
  return D3D_OK;
}

HRESULT STDMETHODCALLTYPE D3D8Device::CreateStateBlock(D3DSTATEBLOCKTYPE type,
                                                       DWORD* pToken) noexcept {
  if (!pToken) return D3DERR_INVALIDCALL;
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return createStateBlockMtSlow(type, pToken);
  }
  d3d9::IDirect3DStateBlock9* sb9 = nullptr;
  const HRESULT hr = dev9_->CreateStateBlock(static_cast<d3d9::D3DSTATEBLOCKTYPE>(type), &sb9);
  if (FAILED(hr) || !sb9) return hr;
  if (nextSbToken_ == 0xffffffffu) {
    sb9->Release();
    return E_OUTOFMEMORY;
  }
  const D3d8StateBlockMask mask = maskForStateBlockType(type);
  D3d8ShadowState snap{};
  captureShadowDelta(mask, snap);
  const DWORD token = nextSbToken_++;
  const std::size_t slot =
      static_cast<std::size_t>(*sbTokenToSlot(static_cast<std::uint32_t>(token)));
  if (sbTable_.size() <= slot) {
    sbTable_.resize(slot + 1u);
  }
  sbTable_[slot].emplace(StateBlockEntry{.sb9 = sb9, .mask = mask, .snapshot = snap});
  *pToken = token;
  return D3D_OK;
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::createStateBlockMtSlow(
    D3DSTATEBLOCKTYPE type, DWORD* pToken) noexcept {
  d3d9::IDirect3DStateBlock9* sb9 = nullptr;
  const HRESULT hr = dev9_->CreateStateBlock(static_cast<d3d9::D3DSTATEBLOCKTYPE>(type), &sb9);
  if (FAILED(hr) || !sb9) return hr;

  std::lock_guard<std::mutex> lock(stateMutex_);
  if (nextSbToken_ == 0xffffffffu) {
    sb9->Release();
    return E_OUTOFMEMORY;
  }
  const D3d8StateBlockMask mask = maskForStateBlockType(type);
  D3d8ShadowState snap{};
  captureShadowDelta(mask, snap);
  const DWORD token = nextSbToken_++;
  const std::size_t slot =
      static_cast<std::size_t>(*sbTokenToSlot(static_cast<std::uint32_t>(token)));
  if (sbTable_.size() <= slot) {
    sbTable_.resize(slot + 1u);
  }
  sbTable_[slot].emplace(StateBlockEntry{.sb9 = sb9, .mask = mask, .snapshot = snap});
  *pToken = token;
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::SetClipStatus(const D3DCLIPSTATUS8* pCS) noexcept {
  return dev9_->SetClipStatus(reinterpret_cast<const d3d9::D3DCLIPSTATUS9*>(pCS));
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetClipStatus(D3DCLIPSTATUS8* pCS) noexcept {
  return dev9_->GetClipStatus(reinterpret_cast<d3d9::D3DCLIPSTATUS9*>(pCS));
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Device::GetTexture(DWORD stage, IDirect3DBaseTexture8** ppTex) noexcept {
  if (!ppTex) return D3DERR_INVALIDCALL;
  *ppTex = nullptr;
  d3d9::IDirect3DBaseTexture9* tex9 = nullptr;
  const HRESULT hr = dev9_->GetTexture(stage, &tex9);
  if (FAILED(hr) || !tex9) return hr;
  *ppTex = wrapBaseTexture(this, tex9);
  tex9->Release();
  return *ppTex ? S_OK : E_OUTOFMEMORY;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::SetTexture(DWORD stage, IDirect3DBaseTexture8* pTex) noexcept {
  return dev9_->SetTexture(stage, unwrapBaseTexture(pTex));
}

DXMT9_PE_EFFECT_PURE_END

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::GetTextureStageState(DWORD stage,
                                                           D3DTEXTURESTAGESTATETYPE type,
                                                           DWORD* pValue) noexcept {
  if (!pValue) return D3DERR_INVALIDCALL;
  if (const auto samp = translateTssToSampler(static_cast<std::uint32_t>(type))) {
    return dev9_->GetSamplerState(stage, static_cast<d3d9::D3DSAMPLERSTATETYPE>(*samp), pValue);
  }
  return dev9_->GetTextureStageState(stage, static_cast<d3d9::D3DTEXTURESTAGESTATETYPE>(type),
                                     pValue);
}

HRESULT STDMETHODCALLTYPE D3D8Device::SetTextureStageState(DWORD stage,
                                                           D3DTEXTURESTAGESTATETYPE type,
                                                           DWORD value) noexcept {
  if (const auto samp = translateTssToSampler(static_cast<std::uint32_t>(type))) {
    return dev9_->SetSamplerState(stage, static_cast<d3d9::D3DSAMPLERSTATETYPE>(*samp), value);
  }
  return dev9_->SetTextureStageState(stage, static_cast<d3d9::D3DTEXTURESTAGESTATETYPE>(type),
                                     value);
}

HRESULT STDMETHODCALLTYPE D3D8Device::ValidateDevice(DWORD* pNumPasses) noexcept {
  return dev9_->ValidateDevice(pNumPasses);
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetInfo(DWORD, void*, DWORD) noexcept {
  return S_FALSE;
}

HRESULT STDMETHODCALLTYPE D3D8Device::SetPaletteEntries(UINT paletteIdx,
                                                        const PALETTEENTRY* pEntries) noexcept {
  return dev9_->SetPaletteEntries(paletteIdx, pEntries);
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetPaletteEntries(UINT paletteIdx, PALETTEENTRY* pEntries) noexcept {
  return dev9_->GetPaletteEntries(paletteIdx, pEntries);
}

HRESULT STDMETHODCALLTYPE D3D8Device::SetCurrentTexturePalette(UINT paletteIdx) noexcept {
  return dev9_->SetCurrentTexturePalette(paletteIdx);
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetCurrentTexturePalette(UINT* pPaletteIdx) noexcept {
  return dev9_->GetCurrentTexturePalette(pPaletteIdx);
}

HRESULT STDMETHODCALLTYPE D3D8Device::DrawPrimitive(D3DPRIMITIVETYPE primType, UINT startVtx,
                                                    UINT primCount) noexcept {
  return dev9_->DrawPrimitive(static_cast<d3d9::D3DPRIMITIVETYPE>(primType), startVtx, primCount);
}

DXMT9_PE_EFFECT_PURE_END

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::DrawIndexedPrimitive(D3DPRIMITIVETYPE primType, UINT minIndex,
                                                           UINT numVerts, UINT startIndex,
                                                           UINT primCount) noexcept {
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return drawIndexedPrimitiveMtSlow(primType, minIndex, numVerts, startIndex, primCount);
  }
  const INT baseVtx = static_cast<INT>(shadow_.baseVertexIndex);
  return dev9_->DrawIndexedPrimitive(static_cast<d3d9::D3DPRIMITIVETYPE>(primType), baseVtx,
                                     minIndex, numVerts, startIndex, primCount);
}

DXMT9_PE_EFFECT_PURE_END

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::drawIndexedPrimitiveMtSlow(
    D3DPRIMITIVETYPE primType, UINT minIndex, UINT numVerts, UINT startIndex,
    UINT primCount) noexcept {
  INT baseVtx = 0;
  {
    std::lock_guard<std::mutex> lock(stateMutex_);
    baseVtx = static_cast<INT>(shadow_.baseVertexIndex);
  }
  return dev9_->DrawIndexedPrimitive(static_cast<d3d9::D3DPRIMITIVETYPE>(primType), baseVtx,
                                     minIndex, numVerts, startIndex, primCount);
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::DrawPrimitiveUP(D3DPRIMITIVETYPE primType, UINT primCount,
                                                      const void* pData, UINT stride) noexcept {
  return dev9_->DrawPrimitiveUP(static_cast<d3d9::D3DPRIMITIVETYPE>(primType), primCount, pData,
                                stride);
}

HRESULT STDMETHODCALLTYPE D3D8Device::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE primType,
                                                             UINT minVtxIdx, UINT vtxCount,
                                                             UINT primCount, const void* pIdxData,
                                                             D3DFORMAT idxFmt, const void* pVtxData,
                                                             UINT stride) noexcept {
  return dev9_->DrawIndexedPrimitiveUP(static_cast<d3d9::D3DPRIMITIVETYPE>(primType), minVtxIdx,
                                       vtxCount, primCount, pIdxData, toD3d9Format(idxFmt),
                                       pVtxData, stride);
}

HRESULT STDMETHODCALLTYPE D3D8Device::ProcessVertices(UINT srcStart, UINT dstIdx, UINT vtxCount,
                                                      IDirect3DVertexBuffer8* pDstBuf,
                                                      DWORD flags) noexcept {
  return dev9_->ProcessVertices(srcStart, dstIdx, vtxCount, unwrapVertexBuffer(pDstBuf), nullptr,
                                flags);
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Device::CreateVertexShader(const DWORD* pDecl, const DWORD* pFunc,
                                                         DWORD* pHandle, DWORD) noexcept {
  if (!pDecl || !pHandle) return D3DERR_INVALIDCALL;
  *pHandle = 0u;

  const auto parsed = parseD3dvsdRaw(reinterpret_cast<const std::uint32_t*>(pDecl));
  if (!parsed) return D3DERR_INVALIDCALL;

  if (pFunc == nullptr) {
    for (const ParsedVertexElement& el : parsed->elements) {
      if (el.vsReg == D3DVSDE_NORMAL && el.dataType != D3DVSDT_FLOAT3) {
        return D3DERR_INVALIDCALL;
      }
    }
  }

  std::vector<d3d9::D3DVERTEXELEMENT9> elems9;
  elems9.reserve(parsed->elements.size() + 1u);
  for (const ParsedVertexElement& el : parsed->elements) {
    elems9.push_back(d3d9::D3DVERTEXELEMENT9{
        .Stream = el.stream,
        .Offset = el.offset,
        .Type = el.dataType,
        .Method = d3d9::D3DDECLMETHOD_DEFAULT,
        .Usage = el.usage,
        .UsageIndex = el.usageIndex,
    });
  }
  elems9.push_back(d3d9::D3DVERTEXELEMENT9{
      0xFFu, 0u, static_cast<BYTE>(d3d9::D3DDECLTYPE_UNUSED), 0u, 0u, 0u});

  d3d9::IDirect3DVertexDeclaration9* decl9 = nullptr;
  HRESULT hr = dev9_->CreateVertexDeclaration(elems9.data(), &decl9);
  if (FAILED(hr) || !decl9) return hr;

  std::vector<DWORD> rawFunc;
  d3d9::IDirect3DVertexShader9* vs9 = nullptr;
  if (pFunc != nullptr) {
    const auto fnWords =
        measureD3d8ShaderDwords(reinterpret_cast<const std::uint32_t*>(pFunc), true);
    if (!fnWords) {
      decl9->Release();
      return D3DERR_INVALIDCALL;
    }
    rawFunc.assign(pFunc, pFunc + *fnWords);
    const auto withDcl = synthesizeVs11Dcl(
        parsed->elements, std::span<const std::uint32_t>(
                              reinterpret_cast<const std::uint32_t*>(rawFunc.data()),
                              rawFunc.size()));
    if (!withDcl) {
      decl9->Release();
      return D3DERR_INVALIDCALL;
    }
    hr = dev9_->CreateVertexShader(reinterpret_cast<const DWORD*>(withDcl->data()), &vs9);
    if (FAILED(hr) || !vs9) {
      decl9->Release();
      return hr;
    }
  }

  std::vector<PreconvertedConstPatch> preconvertedConsts;
  preconvertedConsts.reserve(parsed->consts.size());
  for (const ParsedConstPatch& patch : parsed->consts) {
    if (patch.count == 0u || patch.words.size() < patch.count * 4u) continue;
    std::vector<float> floats(patch.count * 4u);
    std::memcpy(floats.data(), patch.words.data(), floats.size() * sizeof(float));
    preconvertedConsts.push_back(PreconvertedConstPatch{
        .address = patch.address,
        .count = patch.count,
        .floats = std::move(floats),
    });
  }

  std::vector<DWORD> rawDecl(pDecl, pDecl + parsed->rawWordCount);
  D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
  if (nextVsSlot_ >= 0x7fffffffu) {
    if (vs9) vs9->Release();
    decl9->Release();
    return E_OUTOFMEMORY;
  }
  const std::uint32_t slot = nextVsSlot_++;
  const DWORD handle = allocVsHandle(slot);
  if (vsTable_.size() <= slot) {
    vsTable_.resize(static_cast<std::size_t>(slot) + 1u);
  }
  vsTable_[slot].emplace(VsEntry{
      .decl9 = decl9,
      .vs9 = vs9,
      .rawDecl = std::move(rawDecl),
      .rawFunc = std::move(rawFunc),
      .consts = std::move(preconvertedConsts),
  });
  *pHandle = handle;
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::SetVertexShader(DWORD handle) noexcept {
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return setVertexShaderMtSlow(handle);
  }
  if (!isVertexShaderHandle(handle)) {
    if (!recordingStateBlock_ && vsShadowSynced_ && shadow_.activeVs == handle) {
      return D3D_OK;
    }
    const HRESULT hr = __builtin_expect(fast9_ != nullptr, 1)
                           ? fast9_->SetFvfAndClearVertexShader(handle)
                           : ([&]() noexcept {
                               const HRESULT hrFvf = dev9_->SetFVF(handle);
                               return SUCCEEDED(hrFvf) ? dev9_->SetVertexShader(nullptr) : hrFvf;
                             })();
    if (FAILED(hr)) {
      if (!recordingStateBlock_) vsShadowSynced_ = false;
      return hr;
    }
    if (recordingStateBlock_) {
      recordingMask_.vs = true;
      recordingValues_.activeVs = handle;
    } else {
      shadow_.activeVs = handle;
      // D3d8HandleStateBlockProtocol.ShadowSyncElisionSound
      vsShadowSynced_ = true;
    }
    return D3D_OK;
  }

  VsEntry* entry = findVsEntry(handle);
  if (!entry) return D3DERR_INVALIDCALL;
  if (!recordingStateBlock_ && vsShadowSynced_ && shadow_.activeVs == handle) {
    if (__builtin_expect(!entry->consts.empty(), 0)) replayConstPatches(entry->consts);
    return D3D_OK;
  }
  const HRESULT hr = __builtin_expect(fast9_ != nullptr, 1)
                         ? fast9_->SetVertexDeclAndShader(entry->decl9, entry->vs9)
                         : ([&]() noexcept {
                             const HRESULT hrDecl = dev9_->SetVertexDeclaration(entry->decl9);
                             return SUCCEEDED(hrDecl) ? dev9_->SetVertexShader(entry->vs9) : hrDecl;
                           })();
  if (FAILED(hr)) {
    if (!recordingStateBlock_) vsShadowSynced_ = false;
    return hr;
  }
  if (recordingStateBlock_) {
    recordingMask_.vs = true;
    recordingValues_.activeVs = handle;
  } else {
    shadow_.activeVs = handle;
    vsShadowSynced_ = true;
  }
  if (__builtin_expect(!entry->consts.empty(), 0)) replayConstPatches(entry->consts);
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_END

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::setVertexShaderMtSlow(DWORD handle) noexcept {
  if (!isVertexShaderHandle(handle)) {
    const HRESULT hr = fast9_ ? fast9_->SetFvfAndClearVertexShader(handle)
                              : ([&]() noexcept {
                                  const HRESULT hrFvf = dev9_->SetFVF(handle);
                                  return SUCCEEDED(hrFvf) ? dev9_->SetVertexShader(nullptr) : hrFvf;
                                })();
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (FAILED(hr)) {
      if (!recordingStateBlock_) vsShadowSynced_ = false;
      return hr;
    }
    if (recordingStateBlock_) {
      recordingMask_.vs = true;
      recordingValues_.activeVs = handle;
    } else {
      shadow_.activeVs = handle;
      // D3d8HandleStateBlockProtocol.ShadowSyncElisionSound
      vsShadowSynced_ = true;
    }
    return D3D_OK;
  }

  d3d9::IDirect3DVertexDeclaration9* decl9 = nullptr;
  d3d9::IDirect3DVertexShader9* vs9 = nullptr;
  std::vector<PreconvertedConstPatch> consts;
  {
    std::lock_guard<std::mutex> lock(stateMutex_);
    VsEntry* entry = findVsEntry(handle);
    if (!entry) return D3DERR_INVALIDCALL;
    decl9 = entry->decl9;
    vs9 = entry->vs9;
    if (decl9) decl9->AddRef();
    if (vs9) vs9->AddRef();
    if (!entry->consts.empty()) consts = entry->consts;
  }

  const HRESULT hr = fast9_ ? fast9_->SetVertexDeclAndShader(decl9, vs9)
                            : ([&]() noexcept {
                                const HRESULT hrDecl = dev9_->SetVertexDeclaration(decl9);
                                return SUCCEEDED(hrDecl) ? dev9_->SetVertexShader(vs9) : hrDecl;
                              })();
  if (vs9) vs9->Release();
  if (decl9) decl9->Release();
  if (FAILED(hr)) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (!recordingStateBlock_) vsShadowSynced_ = false;
    return hr;
  }
  {
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (recordingStateBlock_) {
      recordingMask_.vs = true;
      recordingValues_.activeVs = handle;
    } else {
      shadow_.activeVs = handle;
      vsShadowSynced_ = true;
    }
  }
  if (!consts.empty()) replayConstPatches(consts);
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::GetVertexShader(DWORD* pHandle) noexcept {
  if (!pHandle) return D3DERR_INVALIDCALL;
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return getVertexShaderMtSlow(pHandle);
  }
  *pHandle = shadow_.activeVs;
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_END

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::getVertexShaderMtSlow(DWORD* pHandle) noexcept {
  std::lock_guard<std::mutex> lock(stateMutex_);
  *pHandle = shadow_.activeVs;
  return D3D_OK;
}

HRESULT STDMETHODCALLTYPE D3D8Device::DeleteVertexShader(DWORD handle) noexcept {
  if (!isVertexShaderHandle(handle)) return D3DERR_INVALIDCALL;
  d3d9::IDirect3DVertexDeclaration9* decl9 = nullptr;
  d3d9::IDirect3DVertexShader9* vs9 = nullptr;
  bool unbind = false;
  {
    D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
    VsEntry* entry = findVsEntry(handle);
    if (!entry) return D3DERR_INVALIDCALL;
    decl9 = entry->decl9;
    vs9 = entry->vs9;
    vsTable_[static_cast<std::size_t>(handle >> 1u)].reset();
    if (shadow_.activeVs == handle) {
      shadow_.activeVs = 0u;
      vsShadowSynced_ = false;
      unbind = true;
    }
    if (recordingStateBlock_ && recordingMask_.vs && recordingValues_.activeVs == handle) {
      recordingMask_.vs = false;
      recordingValues_.activeVs = 0u;
    }
    for (auto& slot : sbTable_) {
      if (!slot.has_value()) continue;
      if (slot->mask.vs && slot->snapshot.activeVs == handle) {
        slot->mask.vs = false;
        slot->snapshot.activeVs = 0u;
      }
    }
  }
  if (unbind) {
    dev9_->SetVertexShader(nullptr);
  }
  if (vs9) vs9->Release();
  if (decl9) decl9->Release();
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::SetVertexShaderConstant(DWORD reg, const void* pData,
                                                              DWORD count) noexcept {
  if (!pData) return D3DERR_INVALIDCALL;
  return dev9_->SetVertexShaderConstantF(reg, static_cast<const float*>(pData), count);
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetVertexShaderConstant(DWORD reg, void* pData, DWORD count) noexcept {
  if (!pData) return D3DERR_INVALIDCALL;
  return dev9_->GetVertexShaderConstantF(reg, static_cast<float*>(pData), count);
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Device::GetVertexShaderDeclaration(DWORD handle, void* pData,
                                                                 DWORD* pSize) noexcept {
  if (!pSize || !isVertexShaderHandle(handle)) return D3DERR_INVALIDCALL;
  D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
  const VsEntry* entry = findVsEntry(handle);
  if (!entry) return D3DERR_INVALIDCALL;
  const DWORD needed = static_cast<DWORD>(entry->rawDecl.size() * sizeof(DWORD));
  if (!pData) {
    *pSize = needed;
    return D3D_OK;
  }
  if (*pSize < needed) {
    // Real Windows D3D8 leaves *pSize unchanged and returns D3DERR_INVALIDCALL.
    return D3DERR_INVALIDCALL;
  }
  std::memcpy(pData, entry->rawDecl.data(), needed);
  *pSize = needed;
  return D3D_OK;
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetVertexShaderFunction(DWORD handle, void* pData,
                                                              DWORD* pSize) noexcept {
  if (!pSize || !isVertexShaderHandle(handle)) return D3DERR_INVALIDCALL;
  D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
  const VsEntry* entry = findVsEntry(handle);
  if (!entry) return D3DERR_INVALIDCALL;
  const DWORD needed = static_cast<DWORD>(entry->rawFunc.size() * sizeof(DWORD));
  if (!pData) {
    *pSize = needed;
    return D3D_OK;
  }
  if (*pSize < needed) {
    return D3DERR_INVALIDCALL;
  }
  if (needed > 0u) {
    std::memcpy(pData, entry->rawFunc.data(), needed);
  }
  *pSize = needed;
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::SetStreamSource(UINT stream, IDirect3DVertexBuffer8* pVB,
                                                      UINT stride) noexcept {
  return dev9_->SetStreamSource(stream, unwrapVertexBuffer(pVB), 0u, stride);
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Device::GetStreamSource(UINT stream, IDirect3DVertexBuffer8** ppVB,
                                                      UINT* pStride) noexcept {
  if (!ppVB) return D3DERR_INVALIDCALL;
  *ppVB = nullptr;
  d3d9::IDirect3DVertexBuffer9* vb9 = nullptr;
  UINT offsetUnused = 0u;
  const HRESULT hr = dev9_->GetStreamSource(stream, &vb9, &offsetUnused, pStride);
  if (FAILED(hr) || !vb9) return hr;
  *ppVB = wrapVertexBuffer(this, vb9);
  vb9->Release();
  return *ppVB ? S_OK : E_OUTOFMEMORY;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::SetIndices(IDirect3DIndexBuffer8* pIB,
                                                 UINT baseVtxIdx) noexcept {
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return setIndicesMtSlow(pIB, baseVtxIdx);
  }
  const HRESULT hr = dev9_->SetIndices(unwrapIndexBuffer(pIB));
  if (FAILED(hr)) return hr;
  if (recordingStateBlock_) {
    recordingMask_.baseVtx = true;
    recordingValues_.baseVertexIndex = baseVtxIdx;
  } else {
    shadow_.baseVertexIndex = baseVtxIdx;
  }
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_END

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::setIndicesMtSlow(IDirect3DIndexBuffer8* pIB,
                                                                     UINT baseVtxIdx) noexcept {
  const HRESULT hr = dev9_->SetIndices(unwrapIndexBuffer(pIB));
  if (FAILED(hr)) return hr;
  std::lock_guard<std::mutex> lock(stateMutex_);
  if (recordingStateBlock_) {
    recordingMask_.baseVtx = true;
    recordingValues_.baseVertexIndex = baseVtxIdx;
  } else {
    shadow_.baseVertexIndex = baseVtxIdx;
  }
  return D3D_OK;
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetIndices(IDirect3DIndexBuffer8** ppIB, UINT* pBaseVtxIdx) noexcept {
  if (!ppIB) return D3DERR_INVALIDCALL;
  *ppIB = nullptr;
  d3d9::IDirect3DIndexBuffer9* ib9 = nullptr;
  const HRESULT hr = dev9_->GetIndices(&ib9);
  if (FAILED(hr)) return hr;
  if (pBaseVtxIdx) {
    D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
    *pBaseVtxIdx = shadow_.baseVertexIndex;
  }
  if (!ib9) return D3D_OK;
  *ppIB = wrapIndexBuffer(this, ib9);
  ib9->Release();
  return *ppIB ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE D3D8Device::CreatePixelShader(const DWORD* pFunc, DWORD* pHandle) noexcept {
  if (!pFunc || !pHandle) return D3DERR_INVALIDCALL;
  *pHandle = 0u;

  const auto fnWords =
      measureD3d8ShaderDwords(reinterpret_cast<const std::uint32_t*>(pFunc), false);
  if (!fnWords) return D3DERR_INVALIDCALL;

  d3d9::IDirect3DPixelShader9* ps9 = nullptr;
  const HRESULT hr = dev9_->CreatePixelShader(pFunc, &ps9);
  if (FAILED(hr) || !ps9) return hr;

  std::vector<DWORD> rawFunc(pFunc, pFunc + *fnWords);
  D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
  if (nextPsToken_ == 0xffffffffu) {
    ps9->Release();
    return E_OUTOFMEMORY;
  }
  const DWORD token = nextPsToken_++;
  const std::size_t slot = static_cast<std::size_t>(token - 1u);
  if (psTable_.size() <= slot) {
    psTable_.resize(slot + 1u);
  }
  psTable_[slot].emplace(PsEntry{.ps9 = ps9, .rawFunc = std::move(rawFunc)});
  *pHandle = token;
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::SetPixelShader(DWORD handle) noexcept {
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return setPixelShaderMtSlow(handle);
  }
  PsEntry* entry = (handle != 0u) ? findPsEntry(handle) : nullptr;
  if (handle != 0u && !entry) return D3DERR_INVALIDCALL;
  if (!recordingStateBlock_ && psShadowSynced_ && shadow_.activePs == handle) {
    return D3D_OK;
  }
  const HRESULT hr = dev9_->SetPixelShader(entry ? entry->ps9 : nullptr);
  if (FAILED(hr)) {
    if (!recordingStateBlock_) psShadowSynced_ = false;
    return hr;
  }
  if (recordingStateBlock_) {
    recordingMask_.ps = true;
    recordingValues_.activePs = handle;
  } else {
    shadow_.activePs = handle;
    psShadowSynced_ = true;
  }
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_END

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::setPixelShaderMtSlow(DWORD handle) noexcept {
  d3d9::IDirect3DPixelShader9* ps9 = nullptr;
  if (handle != 0u) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    PsEntry* entry = findPsEntry(handle);
    if (!entry) return D3DERR_INVALIDCALL;
    ps9 = entry->ps9;
    if (ps9) ps9->AddRef();
  }
  const HRESULT hr = dev9_->SetPixelShader(ps9);
  if (ps9) ps9->Release();
  std::lock_guard<std::mutex> lock(stateMutex_);
  if (SUCCEEDED(hr)) {
    if (recordingStateBlock_) {
      recordingMask_.ps = true;
      recordingValues_.activePs = handle;
    } else {
      shadow_.activePs = handle;
      psShadowSynced_ = true;
    }
  } else if (!recordingStateBlock_) {
    psShadowSynced_ = false;
  }
  return hr;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::GetPixelShader(DWORD* pHandle) noexcept {
  if (!pHandle) return D3DERR_INVALIDCALL;
  assertStateThreadConfined();
  if (__builtin_expect(stateLockRequired_, 0)) {
    return getPixelShaderMtSlow(pHandle);
  }
  *pHandle = shadow_.activePs;
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_END

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::getPixelShaderMtSlow(DWORD* pHandle) noexcept {
  std::lock_guard<std::mutex> lock(stateMutex_);
  *pHandle = shadow_.activePs;
  return D3D_OK;
}

HRESULT STDMETHODCALLTYPE D3D8Device::DeletePixelShader(DWORD handle) noexcept {
  if (handle == 0u) return D3DERR_INVALIDCALL;
  d3d9::IDirect3DPixelShader9* ps9 = nullptr;
  bool unbind = false;
  {
    D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
    PsEntry* entry = findPsEntry(handle);
    if (!entry) return D3DERR_INVALIDCALL;
    ps9 = entry->ps9;
    psTable_[static_cast<std::size_t>(handle - 1u)].reset();
    if (shadow_.activePs == handle) {
      shadow_.activePs = 0u;
      psShadowSynced_ = false;
      unbind = true;
    }
    if (recordingStateBlock_ && recordingMask_.ps && recordingValues_.activePs == handle) {
      recordingMask_.ps = false;
      recordingValues_.activePs = 0u;
    }
    for (auto& slot : sbTable_) {
      if (!slot.has_value()) continue;
      if (slot->mask.ps && slot->snapshot.activePs == handle) {
        slot->mask.ps = false;
        slot->snapshot.activePs = 0u;
      }
    }
  }
  if (unbind) {
    dev9_->SetPixelShader(nullptr);
  }
  if (ps9) ps9->Release();
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::SetPixelShaderConstant(DWORD reg, const void* pData,
                                                             DWORD count) noexcept {
  if (!pData) return D3DERR_INVALIDCALL;
  return dev9_->SetPixelShaderConstantF(reg, static_cast<const float*>(pData), count);
}

HRESULT STDMETHODCALLTYPE D3D8Device::GetPixelShaderConstant(DWORD reg, void* pData, DWORD count) noexcept {
  if (!pData) return D3DERR_INVALIDCALL;
  return dev9_->GetPixelShaderConstantF(reg, static_cast<float*>(pData), count);
}

DXMT9_PE_EFFECT_PURE_END

HRESULT STDMETHODCALLTYPE D3D8Device::GetPixelShaderFunction(DWORD handle, void* pData,
                                                             DWORD* pSize) noexcept {
  if (!pSize || handle == 0u) return D3DERR_INVALIDCALL;
  D3d8StateLockGuard lock(stateMutex_, stateLockRequired_, stateOwnership_);
  const PsEntry* entry = findPsEntry(handle);
  if (!entry) return D3DERR_INVALIDCALL;
  const DWORD needed = static_cast<DWORD>(entry->rawFunc.size() * sizeof(DWORD));
  if (!pData) {
    *pSize = needed;
    return D3D_OK;
  }
  if (*pSize < needed) {
    return D3DERR_INVALIDCALL;
  }
  std::memcpy(pData, entry->rawFunc.data(), needed);
  *pSize = needed;
  return D3D_OK;
}

DXMT9_PE_EFFECT_PURE_BEGIN

HRESULT STDMETHODCALLTYPE D3D8Device::DrawRectPatch(UINT, const float*, const D3DRECTPATCH_INFO*) noexcept {
  return D3D_OK;
}

HRESULT STDMETHODCALLTYPE D3D8Device::DrawTriPatch(UINT, const float*, const D3DTRIPATCH_INFO*) noexcept {
  return D3D_OK;
}

HRESULT STDMETHODCALLTYPE D3D8Device::DeletePatch(UINT) noexcept {
  return D3DERR_INVALIDCALL;
}

DXMT9_PE_EFFECT_PURE_END

// ============================================================================
// F-REC-1.6: Construction-time immutable single-threaded D3D8 device vtable.
// Zero stateLockRequired_ branches, zero mutex locks, zero *MtSlow calls on
// hot COM entry points. Pure/shadow hot overrides live directly in .textnv.
// ============================================================================

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::setRenderStateSpecialStSlow(
    D3DRENDERSTATETYPE state, DWORD value) noexcept {
  switch (classifyD3d8RenderState(static_cast<std::uint32_t>(state))) {
    case D3d8RsAction::MapZBiasToDepthBias:
      if (recordingStateBlock_) {
        recordingMask_.zbias = true;
        recordingValues_.zbias = value;
      } else {
        shadow_.zbias = value;
      }
      return dev9_->SetRenderState(d3d9::D3DRS_DEPTHBIAS, zbiasToDepthBiasBits(value));
    case D3d8RsAction::RouteSwvpMethod: {
      const bool enable = (value != 0u);
      if (recordingStateBlock_) {
        recordingMask_.swvp = true;
        recordingValues_.swvp = enable;
      } else {
        shadow_.swvp = enable;
      }
      dev9_->SetSoftwareVertexProcessing(enable ? TRUE : FALSE);
      return D3D_OK;
    }
    case D3d8RsAction::RouteNPatchMode:
      if (recordingStateBlock_) {
        recordingMask_.patchSegs = true;
        recordingValues_.patchSegments = value;
      } else {
        shadow_.patchSegments = value;
      }
      return dev9_->SetNPatchMode(std::bit_cast<float>(static_cast<std::uint32_t>(value)));
    case D3d8RsAction::ShadowNoOp:
      if (state == D3DRS_LINEPATTERN) {
        if (recordingStateBlock_) {
          recordingMask_.linePattern = true;
          recordingValues_.linePattern = value;
        } else {
          shadow_.linePattern = value;
        }
      } else if (state == D3DRS_ZVISIBLE) {
        if (recordingStateBlock_) {
          recordingMask_.zVisible = true;
          recordingValues_.zVisible = value;
        } else {
          shadow_.zVisible = value;
        }
      } else if (state == D3DRS_EDGEANTIALIAS) {
        if (recordingStateBlock_) {
          recordingMask_.edgeAntialias = true;
          recordingValues_.edgeAntialias = value;
        } else {
          shadow_.edgeAntialias = value;
        }
      }
      return D3D_OK;
    case D3d8RsAction::ForwardToD3d9:
      return dev9_->SetRenderState(static_cast<d3d9::D3DRENDERSTATETYPE>(state), value);
  }
  return D3DERR_INVALIDCALL;
}

[[gnu::cold]] [[gnu::noinline]] HRESULT D3D8Device::getRenderStateSpecialStSlow(
    D3DRENDERSTATETYPE state, DWORD* pValue) noexcept {
  switch (classifyD3d8RenderState(static_cast<std::uint32_t>(state))) {
    case D3d8RsAction::MapZBiasToDepthBias:
      *pValue = shadow_.zbias;
      return D3D_OK;
    case D3d8RsAction::RouteSwvpMethod:
      *pValue = shadow_.swvp ? 1u : 0u;
      return D3D_OK;
    case D3d8RsAction::RouteNPatchMode:
      *pValue = shadow_.patchSegments;
      return D3D_OK;
    case D3d8RsAction::ShadowNoOp:
      if (state == D3DRS_LINEPATTERN) {
        *pValue = shadow_.linePattern;
      } else if (state == D3DRS_ZVISIBLE) {
        *pValue = shadow_.zVisible;
      } else if (state == D3DRS_EDGEANTIALIAS) {
        *pValue = shadow_.edgeAntialias;
      }
      return D3D_OK;
    case D3d8RsAction::ForwardToD3d9:
      return dev9_->GetRenderState(static_cast<d3d9::D3DRENDERSTATETYPE>(state), pValue);
  }
  return D3DERR_INVALIDCALL;
}

class D3D8DeviceStImpl final : public D3D8Device {
public:
  D3D8DeviceStImpl(D3D8Factory* factory, d3d9::IDirect3DDevice9* inner, DWORD behaviorFlags)
      : D3D8Device(factory, inner, behaviorFlags) {}

  ULONG STDMETHODCALLTYPE Release() noexcept override {
    const ULONG next = refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
    if (next == 0u) delete this;
    return next;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetRenderState(
      D3DRENDERSTATETYPE state, DWORD value) noexcept override {
    if (__builtin_expect(classifyD3d8RenderState(static_cast<std::uint32_t>(state)) ==
                             D3d8RsAction::ForwardToD3d9,
                         1)) {
      return dev9_->SetRenderState(static_cast<d3d9::D3DRENDERSTATETYPE>(state), value);
    }
    return setRenderStateSpecialStSlow(state, value);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetRenderState(
      D3DRENDERSTATETYPE state, DWORD* pValue) noexcept override {
    if (!pValue) return D3DERR_INVALIDCALL;
    if (__builtin_expect(classifyD3d8RenderState(static_cast<std::uint32_t>(state)) ==
                             D3d8RsAction::ForwardToD3d9,
                         1)) {
      return dev9_->GetRenderState(static_cast<d3d9::D3DRENDERSTATETYPE>(state), pValue);
    }
    return getRenderStateSpecialStSlow(state, pValue);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(
      D3DPRIMITIVETYPE primType, UINT minIndex, UINT numVerts, UINT startIndex,
      UINT primCount) noexcept override {
    assertStateThreadConfined();
    const INT baseVtx = static_cast<INT>(shadow_.baseVertexIndex);
    return dev9_->DrawIndexedPrimitive(static_cast<d3d9::D3DPRIMITIVETYPE>(primType), baseVtx,
                                       minIndex, numVerts, startIndex, primCount);
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetIndices(
      IDirect3DIndexBuffer8* pIB, UINT baseVtxIdx) noexcept override {
    assertStateThreadConfined();
    const HRESULT hr = dev9_->SetIndices(unwrapIndexBuffer(pIB));
    if (FAILED(hr)) return hr;
    if (recordingStateBlock_) {
      recordingMask_.baseVtx = true;
      recordingValues_.baseVertexIndex = baseVtxIdx;
    } else {
      shadow_.baseVertexIndex = baseVtxIdx;
    }
    return D3D_OK;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetVertexShader(
      DWORD handle) noexcept override {
    assertStateThreadConfined();
    if (!isVertexShaderHandle(handle)) {
      if (!recordingStateBlock_ && vsShadowSynced_ && shadow_.activeVs == handle) {
        return D3D_OK;
      }
      const HRESULT hr = __builtin_expect(fast9_ != nullptr, 1)
                             ? fast9_->SetFvfAndClearVertexShader(handle)
                             : ([&]() noexcept {
                                 const HRESULT hrFvf = dev9_->SetFVF(handle);
                                 return SUCCEEDED(hrFvf) ? dev9_->SetVertexShader(nullptr) : hrFvf;
                               })();
      if (FAILED(hr)) {
        if (!recordingStateBlock_) vsShadowSynced_ = false;
        return hr;
      }
      if (recordingStateBlock_) {
        recordingMask_.vs = true;
        recordingValues_.activeVs = handle;
      } else {
        shadow_.activeVs = handle;
        vsShadowSynced_ = true;
      }
      return D3D_OK;
    }
    VsEntry* entry = findVsEntry(handle);
    if (!entry) return D3DERR_INVALIDCALL;
    if (!recordingStateBlock_ && vsShadowSynced_ && shadow_.activeVs == handle) {
      if (__builtin_expect(!entry->consts.empty(), 0)) replayConstPatches(entry->consts);
      return D3D_OK;
    }
    const HRESULT hr = __builtin_expect(fast9_ != nullptr, 1)
                           ? fast9_->SetVertexDeclAndShader(entry->decl9, entry->vs9)
                           : ([&]() noexcept {
                               const HRESULT hrDecl = dev9_->SetVertexDeclaration(entry->decl9);
                               return SUCCEEDED(hrDecl) ? dev9_->SetVertexShader(entry->vs9)
                                                        : hrDecl;
                             })();
    if (FAILED(hr)) {
      if (!recordingStateBlock_) vsShadowSynced_ = false;
      return hr;
    }
    if (recordingStateBlock_) {
      recordingMask_.vs = true;
      recordingValues_.activeVs = handle;
    } else {
      shadow_.activeVs = handle;
      vsShadowSynced_ = true;
    }
    if (__builtin_expect(!entry->consts.empty(), 0)) replayConstPatches(entry->consts);
    return D3D_OK;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetVertexShader(
      DWORD* pHandle) noexcept override {
    if (!pHandle) return D3DERR_INVALIDCALL;
    assertStateThreadConfined();
    *pHandle = shadow_.activeVs;
    return D3D_OK;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetPixelShader(
      DWORD handle) noexcept override {
    assertStateThreadConfined();
    PsEntry* entry = (handle != 0u) ? findPsEntry(handle) : nullptr;
    if (handle != 0u && !entry) return D3DERR_INVALIDCALL;
    if (!recordingStateBlock_ && psShadowSynced_ && shadow_.activePs == handle) {
      return D3D_OK;
    }
    const HRESULT hr = dev9_->SetPixelShader(entry ? entry->ps9 : nullptr);
    if (FAILED(hr)) {
      if (!recordingStateBlock_) psShadowSynced_ = false;
      return hr;
    }
    if (recordingStateBlock_) {
      recordingMask_.ps = true;
      recordingValues_.activePs = handle;
    } else {
      shadow_.activePs = handle;
      psShadowSynced_ = true;
    }
    return D3D_OK;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetPixelShader(
      DWORD* pHandle) noexcept override {
    if (!pHandle) return D3DERR_INVALIDCALL;
    assertStateThreadConfined();
    *pHandle = shadow_.activePs;
    return D3D_OK;
  }

  HRESULT STDMETHODCALLTYPE BeginStateBlock() noexcept override {
    assertStateThreadConfined();
    if (recordingStateBlock_) return D3DERR_INVALIDCALL;
    const HRESULT hr = dev9_->BeginStateBlock();
    if (FAILED(hr)) return hr;
    recordingStateBlock_ = true;
    recordingMask_ = {};
    recordingValues_ = {};
    return D3D_OK;
  }

  HRESULT STDMETHODCALLTYPE EndStateBlock(DWORD* pToken) noexcept override {
    if (!pToken) return D3DERR_INVALIDCALL;
    assertStateThreadConfined();
    if (!recordingStateBlock_) return D3DERR_INVALIDCALL;
    d3d9::IDirect3DStateBlock9* sb9 = nullptr;
    const HRESULT hr = dev9_->EndStateBlock(&sb9);
    recordingStateBlock_ = false;
    if (FAILED(hr) || !sb9) return hr;
    if (nextSbToken_ == 0xffffffffu) {
      sb9->Release();
      return E_OUTOFMEMORY;
    }
    const DWORD token = nextSbToken_++;
    const std::size_t slot =
        static_cast<std::size_t>(*sbTokenToSlot(static_cast<std::uint32_t>(token)));
    if (sbTable_.size() <= slot) {
      sbTable_.resize(slot + 1u);
    }
    sbTable_[slot].emplace(StateBlockEntry{
        .sb9 = sb9,
        .mask = recordingMask_,
        .snapshot = recordingValues_,
    });
    *pToken = token;
    return D3D_OK;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE ApplyStateBlock(
      DWORD token) noexcept override {
    assertStateThreadConfined();
    const StateBlockEntry* entry = findSbEntry(token);
    if (!entry) return D3DERR_INVALIDCALL;
    const HRESULT hr = entry->sb9->Apply();
    if (SUCCEEDED(hr)) {
      if (entry->mask.swvp) {
        dev9_->SetSoftwareVertexProcessing(entry->snapshot.swvp ? TRUE : FALSE);
      }
      D3d8StateBlockMask safeMask = entry->mask;
      if (safeMask.vs && isVertexShaderHandle(entry->snapshot.activeVs) &&
          findVsEntry(entry->snapshot.activeVs) == nullptr) {
        safeMask.vs = false;
      }
      if (safeMask.ps && entry->snapshot.activePs != 0u &&
          findPsEntry(entry->snapshot.activePs) == nullptr) {
        safeMask.ps = false;
      }
      applyShadowDelta(safeMask, entry->snapshot);
      vsShadowSynced_ = false;
      psShadowSynced_ = false;
    }
    return hr;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE CaptureStateBlock(
      DWORD token) noexcept override {
    assertStateThreadConfined();
    StateBlockEntry* entry = findSbEntry(token);
    if (!entry) return D3DERR_INVALIDCALL;
    const HRESULT hr = entry->sb9->Capture();
    if (SUCCEEDED(hr)) {
      captureShadowDelta(entry->mask, entry->snapshot);
    }
    return hr;
  }

  HRESULT STDMETHODCALLTYPE DeleteStateBlock(DWORD token) noexcept override {
    assertStateThreadConfined();
    const auto slotOpt = sbTokenToSlot(static_cast<std::uint32_t>(token));
    if (!slotOpt.has_value()) return D3DERR_INVALIDCALL;
    const std::size_t slot = static_cast<std::size_t>(*slotOpt);
    if (slot >= sbTable_.size() || !sbTable_[slot].has_value()) return D3DERR_INVALIDCALL;
    d3d9::IDirect3DStateBlock9* sb9 = sbTable_[slot]->sb9;
    sbTable_[slot].reset();
    if (sb9) sb9->Release();
    return D3D_OK;
  }

  HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE type,
                                             DWORD* pToken) noexcept override {
    if (!pToken) return D3DERR_INVALIDCALL;
    assertStateThreadConfined();
    d3d9::IDirect3DStateBlock9* sb9 = nullptr;
    const HRESULT hr = dev9_->CreateStateBlock(static_cast<d3d9::D3DSTATEBLOCKTYPE>(type), &sb9);
    if (FAILED(hr) || !sb9) return hr;
    if (nextSbToken_ == 0xffffffffu) {
      sb9->Release();
      return E_OUTOFMEMORY;
    }
    const D3d8StateBlockMask mask = maskForStateBlockType(type);
    D3d8ShadowState snap{};
    captureShadowDelta(mask, snap);
    const DWORD token = nextSbToken_++;
    const std::size_t slot =
        static_cast<std::size_t>(*sbTokenToSlot(static_cast<std::uint32_t>(token)));
    if (sbTable_.size() <= slot) {
      sbTable_.resize(slot + 1u);
    }
    sbTable_[slot].emplace(StateBlockEntry{.sb9 = sb9, .mask = mask, .snapshot = snap});
    *pToken = token;
    return D3D_OK;
  }
};

static_assert(sizeof(D3D8DeviceStImpl) == sizeof(D3D8Device));

D3D8Device* createD3D8Device(D3D8Factory* factory, d3d9::IDirect3DDevice9* inner,
                             DWORD behaviorFlags) noexcept {
  const bool lockRequired =
      ((behaviorFlags & D3DCREATE_MULTITHREADED) != 0u) || d3d8ForceStateLockEnabled();
  if (!lockRequired) {
    return new (std::nothrow) D3D8DeviceStImpl(factory, inner, behaviorFlags);
  }
  return new (std::nothrow) D3D8Device(factory, inner, behaviorFlags);
}

}  // namespace dxmt9::d3d8
