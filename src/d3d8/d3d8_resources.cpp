// src/d3d8/d3d8_resources.cpp — Canonical identity-cached D3D8 COM wrappers.
//
// @formal-binding: domain=d3d8 lean=Dxmt9D3d8.WrapperCacheSemantics tla=formal/tla/d3d8/D3d8WrapperCacheLifetime.tla

#include "d3d8_internal.hpp"
#include "pe/d3d9_pe_volatile_section.hpp"

#include <new>

namespace dxmt9::d3d8 {

namespace d3d9 = ::d3d9;

namespace {

std::atomic<const void*> texture8Vtable{nullptr};
std::atomic<const void*> cubeTexture8Vtable{nullptr};
std::atomic<const void*> volumeTexture8Vtable{nullptr};

template <typename Interface>
void publishD3d8Vtable(std::atomic<const void*>& slot, Interface* iface) noexcept {
  if (!iface) return;
  dxmt9::d3d9::pe::publishImmutableOncePtr(slot, *reinterpret_cast<const void* const*>(iface));
}

template <typename WrapperT, typename InnerT>
WrapperT* getOrCreateWrapper(D3D8Device* device, InnerT* inner9) {
  if (!device || !inner9) return nullptr;
  std::lock_guard<std::mutex> lock(device->wrapperCacheMutex());

  void* cachedPtr = nullptr;
  DWORD size = sizeof(cachedPtr);
  if (SUCCEEDED(inner9->GetPrivateData(kD3d8WrapperGuid, &cachedPtr, &size)) &&
      size == sizeof(cachedPtr) && cachedPtr != nullptr) {
    auto* existing = static_cast<WrapperT*>(cachedPtr);
    existing->addRefLocked();
    return existing;
  }

  auto* created = new (std::nothrow) WrapperT(device, inner9);
  if (!created) return nullptr;
  void* raw = static_cast<void*>(created);
  inner9->SetPrivateData(kD3d8WrapperGuid, &raw, sizeof(raw), 0u);
  return created;
}

template <typename WrapperT, typename InnerT>
[[gnu::cold]] [[gnu::noinline]] ULONG releaseCachedWrapperSlow(WrapperT* self, D3D8Device* device,
                                                                 InnerT* inner9) noexcept {
  ULONG remaining = 0u;
  bool destroy = false;
  {
    std::lock_guard<std::mutex> lock(device->wrapperCacheMutex());
    remaining = self->releaseRefLocked();
    if (remaining == 0u) {
      inner9->FreePrivateData(kD3d8WrapperGuid);
      destroy = true;
    }
  }
  if (destroy) {
    delete self;
  }
  return remaining;
}

template <typename WrapperT, typename InnerT>
ULONG releaseCachedWrapper(WrapperT* self, D3D8Device* device, InnerT* inner9) noexcept {
  ULONG remaining = 0u;
  if (__builtin_expect(self->tryReleaseNonFinal(remaining), 1)) {
    return remaining;
  }
  return releaseCachedWrapperSlow(self, device, inner9);
}

template <typename InnerSurfOrVolT>
HRESULT getContainerImpl(D3D8Device* device, InnerSurfOrVolT* inner9, REFIID riid,
                         void** ppContainer) {
  if (!ppContainer) return D3DERR_INVALIDCALL;
  *ppContainer = nullptr;

  if (IsEqualGUID(riid, kIidIDirect3DTexture8)) {
    void* raw = nullptr;
    const HRESULT hr = inner9->GetContainer(kIidIDirect3DTexture9, &raw);
    if (FAILED(hr) || !raw) return hr;
    auto* tex9 = static_cast<d3d9::IDirect3DTexture9*>(raw);
    *ppContainer = wrapTexture(device, tex9);
    tex9->Release();
    return *ppContainer ? S_OK : E_OUTOFMEMORY;
  }
  if (IsEqualGUID(riid, kIidIDirect3DCubeTexture8)) {
    void* raw = nullptr;
    const HRESULT hr = inner9->GetContainer(kIidIDirect3DCubeTexture9, &raw);
    if (FAILED(hr) || !raw) return hr;
    auto* tex9 = static_cast<d3d9::IDirect3DCubeTexture9*>(raw);
    *ppContainer = wrapCubeTexture(device, tex9);
    tex9->Release();
    return *ppContainer ? S_OK : E_OUTOFMEMORY;
  }
  if (IsEqualGUID(riid, kIidIDirect3DVolumeTexture8)) {
    void* raw = nullptr;
    const HRESULT hr = inner9->GetContainer(kIidIDirect3DVolumeTexture9, &raw);
    if (FAILED(hr) || !raw) return hr;
    auto* tex9 = static_cast<d3d9::IDirect3DVolumeTexture9*>(raw);
    *ppContainer = wrapVolumeTexture(device, tex9);
    tex9->Release();
    return *ppContainer ? S_OK : E_OUTOFMEMORY;
  }
  if (IsEqualGUID(riid, kIidIDirect3DSurface8)) {
    void* raw = nullptr;
    const HRESULT hr = inner9->GetContainer(kIidIDirect3DSurface9, &raw);
    if (FAILED(hr) || !raw) return hr;
    auto* surf9 = static_cast<d3d9::IDirect3DSurface9*>(raw);
    *ppContainer = wrapSurface(device, surf9);
    surf9->Release();
    return *ppContainer ? S_OK : E_OUTOFMEMORY;
  }
  return inner9->GetContainer(riid, ppContainer);
}

}  // namespace

// ============================================================================
// IDirect3DSurface8 (inherits directly from IUnknown)
// ============================================================================

class D3D8Surface final : public IDirect3DSurface8 {
public:
  D3D8Surface(D3D8Device* device, d3d9::IDirect3DSurface9* inner) : device_(device), inner_(inner) {
    device_->AddRef();
    inner_->AddRef();
  }
  ~D3D8Surface() {
    inner_->Release();
    device_->Release();
  }

  d3d9::IDirect3DSurface9* inner9() const noexcept { return inner_; }
  void addRefLocked() noexcept { refCount_.fetch_add(1u, std::memory_order_acq_rel); }
  ULONG releaseRefLocked() noexcept {
    return refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
  }
  bool tryReleaseNonFinal(ULONG& outRemaining) noexcept {
    ULONG cur = refCount_.load(std::memory_order_relaxed);
    while (cur > 1u) {
      if (refCount_.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
        outRemaining = cur - 1u;
        return true;
      }
    }
    return false;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, kIidIUnknown) || IsEqualGUID(riid, kIidIDirect3DSurface8)) {
      *ppv = static_cast<IDirect3DSurface8*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override { return releaseCachedWrapper(this, device_, inner_); }

  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8** ppDev) noexcept override {
    if (!ppDev) return D3DERR_INVALIDCALL;
    device_->AddRef();
    *ppDev = device_;
    return S_OK;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetPrivateData(
      REFGUID guid, const void* data, DWORD size, DWORD flags) noexcept override {
    return inner_->SetPrivateData(guid, data, size, flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetPrivateData(
      REFGUID guid, void* data, DWORD* size) noexcept override {
    return inner_->GetPrivateData(guid, data, size);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE FreePrivateData(
      REFGUID guid) noexcept override {
    return inner_->FreePrivateData(guid);
  }
  HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void** ppContainer) noexcept override {
    return getContainerImpl(device_, inner_, riid, ppContainer);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetDesc(
      D3DSURFACE_DESC* pDesc) noexcept override {
    if (!pDesc) return D3DERR_INVALIDCALL;
    d3d9::D3DSURFACE_DESC desc9{};
    const HRESULT hr = inner_->GetDesc(&desc9);
    if (FAILED(hr)) return hr;
    toD3d8SurfaceDesc(desc9, *pDesc);
    return hr;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE LockRect(
      D3DLOCKED_RECT* pLocked, const RECT* pRect, DWORD flags) noexcept override {
    return inner_->LockRect(reinterpret_cast<d3d9::D3DLOCKED_RECT*>(pLocked), pRect, flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE UnlockRect() noexcept override {
    return inner_->UnlockRect();
  }

private:
  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  d3d9::IDirect3DSurface9* inner_ = nullptr;
};

// ============================================================================
// IDirect3DVolume8 (inherits directly from IUnknown)
// ============================================================================

class D3D8Volume final : public IDirect3DVolume8 {
public:
  D3D8Volume(D3D8Device* device, d3d9::IDirect3DVolume9* inner) : device_(device), inner_(inner) {
    device_->AddRef();
    inner_->AddRef();
  }
  ~D3D8Volume() {
    inner_->Release();
    device_->Release();
  }

  void addRefLocked() noexcept { refCount_.fetch_add(1u, std::memory_order_acq_rel); }
  ULONG releaseRefLocked() noexcept {
    return refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
  }
  bool tryReleaseNonFinal(ULONG& outRemaining) noexcept {
    ULONG cur = refCount_.load(std::memory_order_relaxed);
    while (cur > 1u) {
      if (refCount_.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
        outRemaining = cur - 1u;
        return true;
      }
    }
    return false;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, kIidIUnknown) || IsEqualGUID(riid, kIidIDirect3DVolume8)) {
      *ppv = static_cast<IDirect3DVolume8*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override { return releaseCachedWrapper(this, device_, inner_); }

  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8** ppDev) noexcept override {
    if (!ppDev) return D3DERR_INVALIDCALL;
    device_->AddRef();
    *ppDev = device_;
    return S_OK;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetPrivateData(
      REFGUID guid, const void* data, DWORD size, DWORD flags) noexcept override {
    return inner_->SetPrivateData(guid, data, size, flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetPrivateData(
      REFGUID guid, void* data, DWORD* size) noexcept override {
    return inner_->GetPrivateData(guid, data, size);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE FreePrivateData(
      REFGUID guid) noexcept override {
    return inner_->FreePrivateData(guid);
  }
  HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void** ppContainer) noexcept override {
    return getContainerImpl(device_, inner_, riid, ppContainer);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetDesc(
      D3DVOLUME_DESC* pDesc) noexcept override {
    if (!pDesc) return D3DERR_INVALIDCALL;
    d3d9::D3DVOLUME_DESC desc9{};
    const HRESULT hr = inner_->GetDesc(&desc9);
    if (FAILED(hr)) return hr;
    toD3d8VolumeDesc(desc9, *pDesc);
    return hr;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE LockBox(
      D3DLOCKED_BOX* pLocked, const D3DBOX* pBox, DWORD flags) noexcept override {
    return inner_->LockBox(reinterpret_cast<d3d9::D3DLOCKED_BOX*>(pLocked),
                           reinterpret_cast<const d3d9::D3DBOX*>(pBox), flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE UnlockBox() noexcept override {
    return inner_->UnlockBox();
  }

private:
  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  d3d9::IDirect3DVolume9* inner_ = nullptr;
};

// ============================================================================
// IDirect3DSwapChain8
// ============================================================================

class D3D8SwapChain final : public IDirect3DSwapChain8 {
public:
  D3D8SwapChain(D3D8Device* device, d3d9::IDirect3DSwapChain9* inner)
      : device_(device), inner_(inner) {
    device_->AddRef();
  }
  ~D3D8SwapChain() {
    inner_->Release();
    device_->Release();
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, kIidIUnknown) || IsEqualGUID(riid, kIidIDirect3DSwapChain8)) {
      *ppv = static_cast<IDirect3DSwapChain8*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    const ULONG next = refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
    if (next == 0u) delete this;
    return next;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE Present(
      const RECT* pSrc, const RECT* pDst, HWND hWnd, const RGNDATA* pDirty) noexcept override {
    return inner_->Present(pSrc, pDst, hWnd, pDirty, 0u);
  }
  HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT backBuffer, D3DBACKBUFFER_TYPE type,
                                          IDirect3DSurface8** ppBB) noexcept override {
    if (!ppBB) return D3DERR_INVALIDCALL;
    *ppBB = nullptr;
    d3d9::IDirect3DSurface9* surf9 = nullptr;
    const HRESULT hr =
        inner_->GetBackBuffer(backBuffer, static_cast<d3d9::D3DBACKBUFFER_TYPE>(type), &surf9);
    if (FAILED(hr) || !surf9) return hr;
    *ppBB = wrapSurface(device_, surf9);
    surf9->Release();
    return *ppBB ? S_OK : E_OUTOFMEMORY;
  }

private:
  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  d3d9::IDirect3DSwapChain9* inner_ = nullptr;
};

// ============================================================================
// IDirect3DVertexBuffer8 / IDirect3DIndexBuffer8
// ============================================================================

class D3D8VertexBuffer final : public IDirect3DVertexBuffer8 {
public:
  D3D8VertexBuffer(D3D8Device* device, d3d9::IDirect3DVertexBuffer9* inner)
      : device_(device), inner_(inner) {
    device_->AddRef();
    inner_->AddRef();
  }
  ~D3D8VertexBuffer() {
    inner_->Release();
    device_->Release();
  }

  d3d9::IDirect3DVertexBuffer9* inner9() const noexcept { return inner_; }
  void addRefLocked() noexcept { refCount_.fetch_add(1u, std::memory_order_acq_rel); }
  ULONG releaseRefLocked() noexcept {
    return refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
  }
  bool tryReleaseNonFinal(ULONG& outRemaining) noexcept {
    ULONG cur = refCount_.load(std::memory_order_relaxed);
    while (cur > 1u) {
      if (refCount_.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
        outRemaining = cur - 1u;
        return true;
      }
    }
    return false;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, kIidIUnknown) || IsEqualGUID(riid, kIidIDirect3DResource8) ||
        IsEqualGUID(riid, kIidIDirect3DVertexBuffer8)) {
      *ppv = static_cast<IDirect3DVertexBuffer8*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override { return releaseCachedWrapper(this, device_, inner_); }

  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8** ppDev) noexcept override {
    if (!ppDev) return D3DERR_INVALIDCALL;
    device_->AddRef();
    *ppDev = device_;
    return S_OK;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetPrivateData(
      REFGUID guid, const void* data, DWORD size, DWORD flags) noexcept override {
    return inner_->SetPrivateData(guid, data, size, flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetPrivateData(
      REFGUID guid, void* data, DWORD* size) noexcept override {
    return inner_->GetPrivateData(guid, data, size);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE FreePrivateData(
      REFGUID guid) noexcept override {
    return inner_->FreePrivateData(guid);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE SetPriority(
      DWORD prio) noexcept override {
    return inner_->SetPriority(prio);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE GetPriority() noexcept override {
    return inner_->GetPriority();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR void STDMETHODCALLTYPE PreLoad() noexcept override {
    inner_->PreLoad();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override {
    return toD3d8ResType(inner_->GetType());
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE Lock(UINT off, UINT sz, BYTE** ppData,
                                                                   DWORD flags) noexcept override {
    return inner_->Lock(off, sz, reinterpret_cast<void**>(ppData), flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE Unlock() noexcept override {
    return inner_->Unlock();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetDesc(
      D3DVERTEXBUFFER_DESC* pDesc) noexcept override {
    return inner_->GetDesc(reinterpret_cast<d3d9::D3DVERTEXBUFFER_DESC*>(pDesc));
  }

private:
  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  d3d9::IDirect3DVertexBuffer9* inner_ = nullptr;
};

class D3D8IndexBuffer final : public IDirect3DIndexBuffer8 {
public:
  D3D8IndexBuffer(D3D8Device* device, d3d9::IDirect3DIndexBuffer9* inner)
      : device_(device), inner_(inner) {
    device_->AddRef();
    inner_->AddRef();
  }
  ~D3D8IndexBuffer() {
    inner_->Release();
    device_->Release();
  }

  d3d9::IDirect3DIndexBuffer9* inner9() const noexcept { return inner_; }
  void addRefLocked() noexcept { refCount_.fetch_add(1u, std::memory_order_acq_rel); }
  ULONG releaseRefLocked() noexcept {
    return refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
  }
  bool tryReleaseNonFinal(ULONG& outRemaining) noexcept {
    ULONG cur = refCount_.load(std::memory_order_relaxed);
    while (cur > 1u) {
      if (refCount_.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
        outRemaining = cur - 1u;
        return true;
      }
    }
    return false;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, kIidIUnknown) || IsEqualGUID(riid, kIidIDirect3DResource8) ||
        IsEqualGUID(riid, kIidIDirect3DIndexBuffer8)) {
      *ppv = static_cast<IDirect3DIndexBuffer8*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override { return releaseCachedWrapper(this, device_, inner_); }

  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8** ppDev) noexcept override {
    if (!ppDev) return D3DERR_INVALIDCALL;
    device_->AddRef();
    *ppDev = device_;
    return S_OK;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetPrivateData(
      REFGUID guid, const void* data, DWORD size, DWORD flags) noexcept override {
    return inner_->SetPrivateData(guid, data, size, flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetPrivateData(
      REFGUID guid, void* data, DWORD* size) noexcept override {
    return inner_->GetPrivateData(guid, data, size);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE FreePrivateData(
      REFGUID guid) noexcept override {
    return inner_->FreePrivateData(guid);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE SetPriority(
      DWORD prio) noexcept override {
    return inner_->SetPriority(prio);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE GetPriority() noexcept override {
    return inner_->GetPriority();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR void STDMETHODCALLTYPE PreLoad() noexcept override {
    inner_->PreLoad();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override {
    return toD3d8ResType(inner_->GetType());
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE Lock(UINT off, UINT sz, BYTE** ppData,
                                                                   DWORD flags) noexcept override {
    return inner_->Lock(off, sz, reinterpret_cast<void**>(ppData), flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE Unlock() noexcept override {
    return inner_->Unlock();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetDesc(
      D3DINDEXBUFFER_DESC* pDesc) noexcept override {
    return inner_->GetDesc(reinterpret_cast<d3d9::D3DINDEXBUFFER_DESC*>(pDesc));
  }

private:
  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  d3d9::IDirect3DIndexBuffer9* inner_ = nullptr;
};

// ============================================================================
// Textures (IDirect3DTexture8, IDirect3DCubeTexture8, IDirect3DVolumeTexture8)
// ============================================================================

class D3D8Texture final : public IDirect3DTexture8 {
public:
  D3D8Texture(D3D8Device* device, d3d9::IDirect3DTexture9* inner) : device_(device), inner_(inner) {
    publishD3d8Vtable(texture8Vtable, static_cast<IDirect3DBaseTexture8*>(this));
    device_->AddRef();
    inner_->AddRef();
  }
  ~D3D8Texture() {
    inner_->Release();
    device_->Release();
  }

  d3d9::IDirect3DTexture9* inner9() const noexcept { return inner_; }
  void addRefLocked() noexcept { refCount_.fetch_add(1u, std::memory_order_acq_rel); }
  ULONG releaseRefLocked() noexcept {
    return refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
  }
  bool tryReleaseNonFinal(ULONG& outRemaining) noexcept {
    ULONG cur = refCount_.load(std::memory_order_relaxed);
    while (cur > 1u) {
      if (refCount_.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
        outRemaining = cur - 1u;
        return true;
      }
    }
    return false;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, kIidIUnknown) || IsEqualGUID(riid, kIidIDirect3DResource8) ||
        IsEqualGUID(riid, kIidIDirect3DBaseTexture8) ||
        IsEqualGUID(riid, kIidIDirect3DTexture8)) {
      *ppv = static_cast<IDirect3DTexture8*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override { return releaseCachedWrapper(this, device_, inner_); }

  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8** ppDev) noexcept override {
    if (!ppDev) return D3DERR_INVALIDCALL;
    device_->AddRef();
    *ppDev = device_;
    return S_OK;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetPrivateData(
      REFGUID guid, const void* data, DWORD size, DWORD flags) noexcept override {
    return inner_->SetPrivateData(guid, data, size, flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetPrivateData(
      REFGUID guid, void* data, DWORD* size) noexcept override {
    return inner_->GetPrivateData(guid, data, size);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE FreePrivateData(
      REFGUID guid) noexcept override {
    return inner_->FreePrivateData(guid);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE SetPriority(
      DWORD prio) noexcept override {
    return inner_->SetPriority(prio);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE GetPriority() noexcept override {
    return inner_->GetPriority();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR void STDMETHODCALLTYPE PreLoad() noexcept override {
    inner_->PreLoad();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override {
    return toD3d8ResType(inner_->GetType());
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) noexcept override {
    return inner_->SetLOD(lod);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE GetLOD() noexcept override {
    return inner_->GetLOD();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE GetLevelCount() noexcept override {
    return inner_->GetLevelCount();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetLevelDesc(
      UINT level, D3DSURFACE_DESC* pDesc) noexcept override {
    if (!pDesc) return D3DERR_INVALIDCALL;
    d3d9::D3DSURFACE_DESC desc9{};
    const HRESULT hr = inner_->GetLevelDesc(level, &desc9);
    if (FAILED(hr)) return hr;
    toD3d8SurfaceDesc(desc9, *pDesc);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetSurfaceLevel(UINT level, IDirect3DSurface8** ppSurf) noexcept override {
    if (!ppSurf) return D3DERR_INVALIDCALL;
    *ppSurf = nullptr;
    d3d9::IDirect3DSurface9* surf9 = nullptr;
    const HRESULT hr = inner_->GetSurfaceLevel(level, &surf9);
    if (FAILED(hr) || !surf9) return hr;
    *ppSurf = wrapSurface(device_, surf9);
    surf9->Release();
    return *ppSurf ? S_OK : E_OUTOFMEMORY;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE LockRect(
      UINT level, D3DLOCKED_RECT* pLocked, const RECT* pRect, DWORD flags) noexcept override {
    return inner_->LockRect(level, reinterpret_cast<d3d9::D3DLOCKED_RECT*>(pLocked), pRect, flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE UnlockRect(
      UINT level) noexcept override {
    return inner_->UnlockRect(level);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE AddDirtyRect(
      const RECT* pRect) noexcept override {
    return inner_->AddDirtyRect(pRect);
  }

private:
  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  d3d9::IDirect3DTexture9* inner_ = nullptr;
};

class D3D8CubeTexture final : public IDirect3DCubeTexture8 {
public:
  D3D8CubeTexture(D3D8Device* device, d3d9::IDirect3DCubeTexture9* inner)
      : device_(device), inner_(inner) {
    publishD3d8Vtable(cubeTexture8Vtable, static_cast<IDirect3DBaseTexture8*>(this));
    device_->AddRef();
    inner_->AddRef();
  }
  ~D3D8CubeTexture() {
    inner_->Release();
    device_->Release();
  }

  d3d9::IDirect3DCubeTexture9* inner9() const noexcept { return inner_; }
  void addRefLocked() noexcept { refCount_.fetch_add(1u, std::memory_order_acq_rel); }
  ULONG releaseRefLocked() noexcept {
    return refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
  }
  bool tryReleaseNonFinal(ULONG& outRemaining) noexcept {
    ULONG cur = refCount_.load(std::memory_order_relaxed);
    while (cur > 1u) {
      if (refCount_.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
        outRemaining = cur - 1u;
        return true;
      }
    }
    return false;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, kIidIUnknown) || IsEqualGUID(riid, kIidIDirect3DResource8) ||
        IsEqualGUID(riid, kIidIDirect3DBaseTexture8) ||
        IsEqualGUID(riid, kIidIDirect3DCubeTexture8)) {
      *ppv = static_cast<IDirect3DCubeTexture8*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override { return releaseCachedWrapper(this, device_, inner_); }

  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8** ppDev) noexcept override {
    if (!ppDev) return D3DERR_INVALIDCALL;
    device_->AddRef();
    *ppDev = device_;
    return S_OK;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetPrivateData(
      REFGUID guid, const void* data, DWORD size, DWORD flags) noexcept override {
    return inner_->SetPrivateData(guid, data, size, flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetPrivateData(
      REFGUID guid, void* data, DWORD* size) noexcept override {
    return inner_->GetPrivateData(guid, data, size);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE FreePrivateData(
      REFGUID guid) noexcept override {
    return inner_->FreePrivateData(guid);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE SetPriority(
      DWORD prio) noexcept override {
    return inner_->SetPriority(prio);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE GetPriority() noexcept override {
    return inner_->GetPriority();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR void STDMETHODCALLTYPE PreLoad() noexcept override {
    inner_->PreLoad();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override {
    return toD3d8ResType(inner_->GetType());
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) noexcept override {
    return inner_->SetLOD(lod);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE GetLOD() noexcept override {
    return inner_->GetLOD();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE GetLevelCount() noexcept override {
    return inner_->GetLevelCount();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetLevelDesc(
      UINT level, D3DSURFACE_DESC* pDesc) noexcept override {
    if (!pDesc) return D3DERR_INVALIDCALL;
    d3d9::D3DSURFACE_DESC desc9{};
    const HRESULT hr = inner_->GetLevelDesc(level, &desc9);
    if (FAILED(hr)) return hr;
    toD3d8SurfaceDesc(desc9, *pDesc);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level,
                                              IDirect3DSurface8** ppSurf) noexcept override {
    if (!ppSurf) return D3DERR_INVALIDCALL;
    *ppSurf = nullptr;
    d3d9::IDirect3DSurface9* surf9 = nullptr;
    const HRESULT hr = inner_->GetCubeMapSurface(static_cast<d3d9::D3DCUBEMAP_FACES>(face), level,
                                                 &surf9);
    if (FAILED(hr) || !surf9) return hr;
    *ppSurf = wrapSurface(device_, surf9);
    surf9->Release();
    return *ppSurf ? S_OK : E_OUTOFMEMORY;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE LockRect(
      D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT* pLocked, const RECT* pRect,
      DWORD flags) noexcept override {
    return inner_->LockRect(static_cast<d3d9::D3DCUBEMAP_FACES>(face), level,
                            reinterpret_cast<d3d9::D3DLOCKED_RECT*>(pLocked), pRect, flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE UnlockRect(
      D3DCUBEMAP_FACES face, UINT level) noexcept override {
    return inner_->UnlockRect(static_cast<d3d9::D3DCUBEMAP_FACES>(face), level);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE AddDirtyRect(
      D3DCUBEMAP_FACES face, const RECT* pRect) noexcept override {
    return inner_->AddDirtyRect(static_cast<d3d9::D3DCUBEMAP_FACES>(face), pRect);
  }

private:
  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  d3d9::IDirect3DCubeTexture9* inner_ = nullptr;
};

class D3D8VolumeTexture final : public IDirect3DVolumeTexture8 {
public:
  D3D8VolumeTexture(D3D8Device* device, d3d9::IDirect3DVolumeTexture9* inner)
      : device_(device), inner_(inner) {
    publishD3d8Vtable(volumeTexture8Vtable, static_cast<IDirect3DBaseTexture8*>(this));
    device_->AddRef();
    inner_->AddRef();
  }
  ~D3D8VolumeTexture() {
    inner_->Release();
    device_->Release();
  }

  d3d9::IDirect3DVolumeTexture9* inner9() const noexcept { return inner_; }
  void addRefLocked() noexcept { refCount_.fetch_add(1u, std::memory_order_acq_rel); }
  ULONG releaseRefLocked() noexcept {
    return refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
  }
  bool tryReleaseNonFinal(ULONG& outRemaining) noexcept {
    ULONG cur = refCount_.load(std::memory_order_relaxed);
    while (cur > 1u) {
      if (refCount_.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
        outRemaining = cur - 1u;
        return true;
      }
    }
    return false;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, kIidIUnknown) || IsEqualGUID(riid, kIidIDirect3DResource8) ||
        IsEqualGUID(riid, kIidIDirect3DBaseTexture8) ||
        IsEqualGUID(riid, kIidIDirect3DVolumeTexture8)) {
      *ppv = static_cast<IDirect3DVolumeTexture8*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override { return releaseCachedWrapper(this, device_, inner_); }

  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8** ppDev) noexcept override {
    if (!ppDev) return D3DERR_INVALIDCALL;
    device_->AddRef();
    *ppDev = device_;
    return S_OK;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE SetPrivateData(
      REFGUID guid, const void* data, DWORD size, DWORD flags) noexcept override {
    return inner_->SetPrivateData(guid, data, size, flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetPrivateData(
      REFGUID guid, void* data, DWORD* size) noexcept override {
    return inner_->GetPrivateData(guid, data, size);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE FreePrivateData(
      REFGUID guid) noexcept override {
    return inner_->FreePrivateData(guid);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE SetPriority(
      DWORD prio) noexcept override {
    return inner_->SetPriority(prio);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE GetPriority() noexcept override {
    return inner_->GetPriority();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR void STDMETHODCALLTYPE PreLoad() noexcept override {
    inner_->PreLoad();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override {
    return toD3d8ResType(inner_->GetType());
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) noexcept override {
    return inner_->SetLOD(lod);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE GetLOD() noexcept override {
    return inner_->GetLOD();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DWORD STDMETHODCALLTYPE GetLevelCount() noexcept override {
    return inner_->GetLevelCount();
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE GetLevelDesc(
      UINT level, D3DVOLUME_DESC* pDesc) noexcept override {
    if (!pDesc) return D3DERR_INVALIDCALL;
    d3d9::D3DVOLUME_DESC desc9{};
    const HRESULT hr = inner_->GetLevelDesc(level, &desc9);
    if (FAILED(hr)) return hr;
    toD3d8VolumeDesc(desc9, *pDesc);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetVolumeLevel(UINT level, IDirect3DVolume8** ppVol) noexcept override {
    if (!ppVol) return D3DERR_INVALIDCALL;
    *ppVol = nullptr;
    d3d9::IDirect3DVolume9* vol9 = nullptr;
    const HRESULT hr = inner_->GetVolumeLevel(level, &vol9);
    if (FAILED(hr) || !vol9) return hr;
    *ppVol = wrapVolume(device_, vol9);
    vol9->Release();
    return *ppVol ? S_OK : E_OUTOFMEMORY;
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE LockBox(
      UINT level, D3DLOCKED_BOX* pLocked, const D3DBOX* pBox, DWORD flags) noexcept override {
    return inner_->LockBox(level, reinterpret_cast<d3d9::D3DLOCKED_BOX*>(pLocked),
                           reinterpret_cast<const d3d9::D3DBOX*>(pBox), flags);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE UnlockBox(
      UINT level) noexcept override {
    return inner_->UnlockBox(level);
  }
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT STDMETHODCALLTYPE AddDirtyBox(
      const D3DBOX* pBox) noexcept override {
    return inner_->AddDirtyBox(reinterpret_cast<const d3d9::D3DBOX*>(pBox));
  }

private:
  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  d3d9::IDirect3DVolumeTexture9* inner_ = nullptr;
};

// ============================================================================
// Wrap / Unwrap Entry Points
// ============================================================================

IDirect3DSurface8* wrapSurface(D3D8Device* device, d3d9::IDirect3DSurface9* inner9) {
  return getOrCreateWrapper<D3D8Surface>(device, inner9);
}

IDirect3DVolume8* wrapVolume(D3D8Device* device, d3d9::IDirect3DVolume9* inner9) {
  return getOrCreateWrapper<D3D8Volume>(device, inner9);
}

IDirect3DTexture8* wrapTexture(D3D8Device* device, d3d9::IDirect3DTexture9* inner9) {
  return getOrCreateWrapper<D3D8Texture>(device, inner9);
}

IDirect3DCubeTexture8* wrapCubeTexture(D3D8Device* device, d3d9::IDirect3DCubeTexture9* inner9) {
  return getOrCreateWrapper<D3D8CubeTexture>(device, inner9);
}

IDirect3DVolumeTexture8* wrapVolumeTexture(D3D8Device* device,
                                           d3d9::IDirect3DVolumeTexture9* inner9) {
  return getOrCreateWrapper<D3D8VolumeTexture>(device, inner9);
}

IDirect3DBaseTexture8* wrapBaseTexture(D3D8Device* device, d3d9::IDirect3DBaseTexture9* inner9) {
  if (!device || !inner9) return nullptr;
  switch (inner9->GetType()) {
    case d3d9::D3DRTYPE_TEXTURE:
      return wrapTexture(device, static_cast<d3d9::IDirect3DTexture9*>(inner9));
    case d3d9::D3DRTYPE_CUBETEXTURE:
      return wrapCubeTexture(device, static_cast<d3d9::IDirect3DCubeTexture9*>(inner9));
    case d3d9::D3DRTYPE_VOLUMETEXTURE:
      return wrapVolumeTexture(device, static_cast<d3d9::IDirect3DVolumeTexture9*>(inner9));
    default:
      return nullptr;
  }
}

IDirect3DVertexBuffer8* wrapVertexBuffer(D3D8Device* device,
                                         d3d9::IDirect3DVertexBuffer9* inner9) {
  return getOrCreateWrapper<D3D8VertexBuffer>(device, inner9);
}

IDirect3DIndexBuffer8* wrapIndexBuffer(D3D8Device* device, d3d9::IDirect3DIndexBuffer9* inner9) {
  return getOrCreateWrapper<D3D8IndexBuffer>(device, inner9);
}

IDirect3DSwapChain8* createSwapChainWrapper(D3D8Device* device, d3d9::IDirect3DSwapChain9* inner9) {
  if (!device || !inner9) return nullptr;
  return new (std::nothrow) D3D8SwapChain(device, inner9);
}

DXMT9_PE_EFFECT_PURE_BEGIN

d3d9::IDirect3DSurface9* unwrapSurface(IDirect3DSurface8* surf8) {
  return surf8 ? static_cast<D3D8Surface*>(surf8)->inner9() : nullptr;
}

d3d9::IDirect3DBaseTexture9* unwrapBaseTexture(IDirect3DBaseTexture8* tex8) {
  if (!tex8) return nullptr;
  const void* const vptr = *reinterpret_cast<const void* const*>(tex8);
  if (vptr) {
    if (vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(texture8Vtable)) {
      return static_cast<D3D8Texture*>(tex8)->inner9();
    }
    if (vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(cubeTexture8Vtable)) {
      return static_cast<D3D8CubeTexture*>(tex8)->inner9();
    }
    if (vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(volumeTexture8Vtable)) {
      return static_cast<D3D8VolumeTexture*>(tex8)->inner9();
    }
  }
  switch (tex8->GetType()) {
    case D3DRTYPE_TEXTURE:
      return static_cast<D3D8Texture*>(tex8)->inner9();
    case D3DRTYPE_CUBETEXTURE:
      return static_cast<D3D8CubeTexture*>(tex8)->inner9();
    case D3DRTYPE_VOLUMETEXTURE:
      return static_cast<D3D8VolumeTexture*>(tex8)->inner9();
    default:
      return nullptr;
  }
}

d3d9::IDirect3DVertexBuffer9* unwrapVertexBuffer(IDirect3DVertexBuffer8* vb8) {
  return vb8 ? static_cast<D3D8VertexBuffer*>(vb8)->inner9() : nullptr;
}

d3d9::IDirect3DIndexBuffer9* unwrapIndexBuffer(IDirect3DIndexBuffer8* ib8) {
  return ib8 ? static_cast<D3D8IndexBuffer*>(ib8)->inner9() : nullptr;
}

DXMT9_PE_EFFECT_PURE_END

}  // namespace dxmt9::d3d8
