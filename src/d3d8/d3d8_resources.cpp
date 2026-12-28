// src/d3d8/d3d8_resources.cpp — Canonical identity-cached D3D8 COM wrappers.
//
// @formal-binding: domain=d3d8 lean=Dxmt9D3d8.WrapperCacheSemantics tla=formal/tla/d3d8/D3d8WrapperCacheLifetime.tla

#include "d3d8_internal.hpp"
#include "pe/abi/d3d9_pe_vtable_registry.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"

#include <new>

namespace dxmt9::d3d8 {

namespace {

struct AdoptInnerRef {};
inline constexpr AdoptInnerRef adoptInnerRef{};

enum class PeD3d8VtableKind : std::uint8_t {
  Texture2D = 0,
  CubeTexture = 1,
  VolumeTexture = 2,
  Count = 3,
};

dxmt9::d3d9::pe::PeVtableRegistry<PeD3d8VtableKind, static_cast<std::size_t>(PeD3d8VtableKind::Count)>
    gPeD3d8VtableRegistry{};

template <typename WrapperT, typename InnerT>
WrapperT* getOrCreateWrapper(D3D8Device* device, InnerT* inner9) {
  if (!device || !inner9) return nullptr;
  D3D8WrapperCache& cache = device->wrapperCache();
  std::lock_guard<std::mutex> lock(cache.mutex());

  if (void* cachedPtr = cache.findLocked(static_cast<const void*>(inner9))) {
    auto* existing = static_cast<WrapperT*>(cachedPtr);
    existing->addRefLocked();
    return existing;
  }

  auto* created = new (std::nothrow) WrapperT(device, inner9);
  if (!created) return nullptr;
  if (!cache.insertLocked(static_cast<const void*>(inner9), static_cast<void*>(created))) {
    delete created;
    return nullptr;
  }
  return created;
}

template <typename WrapperT, typename InnerT>
WrapperT* adoptNewWrapper(D3D8Device* device, InnerT* inner9) {
  if (!device || !inner9) return nullptr;
  // F-D3D8-1.6: Fresh Create* inner9 transfers ownership directly into the wrapper
  // (zero extra AddRef/Release, zero lookup miss).
  auto* created = new (std::nothrow) WrapperT(device, inner9, adoptInnerRef);
  if (!created) {
    inner9->Release();
    return nullptr;
  }
  D3D8WrapperCache& cache = device->wrapperCache();
  std::lock_guard<std::mutex> lock(cache.mutex());
  if (!cache.insertLocked(static_cast<const void*>(inner9), static_cast<void*>(created))) {
    delete created;
    return nullptr;
  }
  return created;
}

template <typename WrapperT, typename InnerT>
[[gnu::cold]] [[gnu::noinline]] ULONG releaseCachedWrapperSlow(WrapperT* self, D3D8Device* device,
                                                                 InnerT* inner9) noexcept {
  ULONG remaining = 0u;
  bool destroy = false;
  {
    D3D8WrapperCache& cache = device->wrapperCache();
    std::lock_guard<std::mutex> lock(cache.mutex());
    remaining = self->releaseRefLocked();
    if (remaining == 0u) {
      cache.eraseLocked(static_cast<const void*>(inner9));
      destroy = true;
    }
  }
  if (destroy) {
    delete self;
  }
  return remaining;
}

template <typename Derived, typename Iface8, typename Inner9>
class D3D8CachedWrapperBase : public Iface8 {
public:
  D3D8CachedWrapperBase(D3D8Device* device, Inner9* inner) : device_(device), inner_(inner) {
    device_->AddRef();
    inner_->AddRef();
  }
  D3D8CachedWrapperBase(D3D8Device* device, Inner9* inner, AdoptInnerRef)
      : device_(device), inner_(inner) {
    device_->AddRef();
  }
  ~D3D8CachedWrapperBase() {
    inner_->Release();
    device_->Release();
  }

  Inner9* inner9() const noexcept { return inner_; }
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

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    auto* self = static_cast<Derived*>(this);
    ULONG remaining = 0u;
    if (__builtin_expect(tryReleaseNonFinal(remaining), 1)) {
      return remaining;
    }
    return releaseCachedWrapperSlow(self, device_, inner_);
  }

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

protected:
  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  Inner9* inner_ = nullptr;
};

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

enum class SurfaceOwnerKind : std::uint8_t {
  Standalone = 0u,
  ContainerPinned = 1u,
  TextureSubLevel = 2u,
};

class D3D8Surface final : public IDirect3DSurface8 {
public:
  // Standalone (wrapSurface): acquires inner_ + device_ refs.
  D3D8Surface(D3D8Device* device, d3d9::IDirect3DSurface9* inner)
      : device_(device), inner_(inner), ownerKind_(SurfaceOwnerKind::Standalone) {
    device_->AddRef();
    inner_->AddRef();
  }
  // Standalone (adoptSurface): adopts caller's inner_ ref, acquires device_ ref.
  D3D8Surface(D3D8Device* device, d3d9::IDirect3DSurface9* inner, AdoptInnerRef)
      : device_(device), inner_(inner), ownerKind_(SurfaceOwnerKind::Standalone) {
    device_->AddRef();
  }
  // ContainerPinned (wrapPinnedSurface): acquires inner_ + device_ refs, pinned until Reset/destroy.
  struct ContainerPinnedTag {};
  D3D8Surface(D3D8Device* device, d3d9::IDirect3DSurface9* inner, ContainerPinnedTag)
      : device_(device),
        inner_(inner),
        ownerKind_(SurfaceOwnerKind::ContainerPinned),
        pinned_(true) {
    device_->AddRef();
    inner_->AddRef();
  }
  // TextureSubLevel (wrapTextureSubSurface): delegates AddRef/Release to parentTex_; holds no
  // inner_ or device_ refs of its own.
  D3D8Surface(D3D8Device* device, d3d9::IDirect3DSurface9* inner,
              IDirect3DBaseTexture8* parentTex)
      : refCount_(0u),
        device_(device),
        inner_(inner),
        parentTex_(parentTex),
        ownerKind_(SurfaceOwnerKind::TextureSubLevel) {
    parentTex_->AddRef();
  }
  // Parent refs are released exclusively on extRefs 1 -> 0 outside wrapperCache_.mutex(),
  // or via releaseParentRefsOnAbort() on construction/registration failure.
  ~D3D8Surface() = default;

  void releaseParentRefsOnAbort() noexcept {
    if (ownerKind_ == SurfaceOwnerKind::TextureSubLevel) {
      if (parentTex_) parentTex_->Release();
      return;
    }
    if (inner_) inner_->Release();
    if (device_) device_->Release();
  }

  d3d9::IDirect3DSurface9* inner9() const noexcept { return inner_; }
  SurfaceOwnerKind ownerKind() const noexcept { return ownerKind_; }
  bool isPinned() const noexcept { return pinned_; }

  bool tryPinLocked() noexcept {
    if (ownerKind_ == SurfaceOwnerKind::TextureSubLevel || pinned_) return false;
    ownerKind_ = SurfaceOwnerKind::ContainerPinned;
    pinned_ = true;
    return true;
  }
  void undoPinLocked() noexcept {
    pinned_ = false;
    ownerKind_ = SurfaceOwnerKind::Standalone;
  }
  // Returns true if wrapper should be erased from cache and deleted after unlocking.
  bool unpinLocked() noexcept {
    pinned_ = false;
    return refCount_.load(std::memory_order_relaxed) == 0u;
  }

  ULONG addRefLocked() noexcept {
    if (ownerKind_ == SurfaceOwnerKind::TextureSubLevel) {
      return parentTex_->AddRef();
    }
    const ULONG prev = refCount_.load(std::memory_order_relaxed);
    if (prev == 0u) {
      inner_->AddRef();
      device_->AddRef();
      refCount_.store(1u, std::memory_order_release);
      return 1u;
    }
    return refCount_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    if (ownerKind_ == SurfaceOwnerKind::TextureSubLevel) {
      return parentTex_->AddRef();
    }
    ULONG cur = refCount_.load(std::memory_order_relaxed);
    while (cur >= 1u) {
      if (refCount_.compare_exchange_weak(cur, cur + 1u, std::memory_order_relaxed,
                                          std::memory_order_relaxed)) {
        return cur + 1u;
      }
    }
    std::lock_guard<std::mutex> lock(device_->wrapperCache().mutex());
    return addRefLocked();
  }

  ULONG STDMETHODCALLTYPE Release() noexcept override {
    if (ownerKind_ == SurfaceOwnerKind::TextureSubLevel) {
      return parentTex_->Release();
    }
    ULONG cur = refCount_.load(std::memory_order_relaxed);
    while (cur > 1u) {
      if (refCount_.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
        return cur - 1u;
      }
    }
    return releaseSlow();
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
  [[gnu::cold]] [[gnu::noinline]] ULONG releaseSlow() noexcept {
    ULONG remaining = 0u;
    bool destroySelf = false;
    bool releaseParents = false;
    D3D8Device* dev = nullptr;
    d3d9::IDirect3DSurface9* inner9 = nullptr;
    {
      D3D8WrapperCache& cache = device_->wrapperCache();
      std::lock_guard<std::mutex> lock(cache.mutex());
      const ULONG cur = refCount_.load(std::memory_order_relaxed);
      if (cur == 0u) {
        return 0u;
      }
      remaining = refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
      if (remaining == 0u) {
        releaseParents = true;
        dev = device_;
        inner9 = inner_;
        if (!pinned_) {
          cache.eraseLocked(static_cast<const void*>(inner9));
          destroySelf = true;
        }
      }
    }
    if (destroySelf) {
      delete this;
    }
    if (releaseParents) {
      inner9->Release();
      dev->Release();
    }
    return remaining;
  }

  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  d3d9::IDirect3DSurface9* inner_ = nullptr;
  IDirect3DBaseTexture8* parentTex_ = nullptr;
  SurfaceOwnerKind ownerKind_ = SurfaceOwnerKind::Standalone;
  bool pinned_ = false;
};

// ============================================================================
// IDirect3DVolume8 (inherits directly from IUnknown)
// ============================================================================

class D3D8Volume final : public IDirect3DVolume8 {
public:
  D3D8Volume(D3D8Device* device, d3d9::IDirect3DVolume9* inner)
      : device_(device), inner_(inner), ownerKind_(SurfaceOwnerKind::Standalone) {
    device_->AddRef();
    inner_->AddRef();
  }
  D3D8Volume(D3D8Device* device, d3d9::IDirect3DVolume9* inner,
             IDirect3DBaseTexture8* parentTex)
      : refCount_(0u),
        device_(device),
        inner_(inner),
        parentTex_(parentTex),
        ownerKind_(SurfaceOwnerKind::TextureSubLevel) {
    parentTex_->AddRef();
  }
  ~D3D8Volume() = default;

  void releaseParentRefsOnAbort() noexcept {
    if (ownerKind_ == SurfaceOwnerKind::TextureSubLevel) {
      if (parentTex_) parentTex_->Release();
      return;
    }
    if (inner_) inner_->Release();
    if (device_) device_->Release();
  }

  d3d9::IDirect3DVolume9* inner9() const noexcept { return inner_; }

  ULONG addRefLocked() noexcept {
    if (ownerKind_ == SurfaceOwnerKind::TextureSubLevel) {
      return parentTex_->AddRef();
    }
    return refCount_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    if (ownerKind_ == SurfaceOwnerKind::TextureSubLevel) {
      return parentTex_->AddRef();
    }
    return refCount_.fetch_add(1u, std::memory_order_relaxed) + 1u;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    if (ownerKind_ == SurfaceOwnerKind::TextureSubLevel) {
      return parentTex_->Release();
    }
    ULONG cur = refCount_.load(std::memory_order_relaxed);
    while (cur > 1u) {
      if (refCount_.compare_exchange_weak(cur, cur - 1u, std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
        return cur - 1u;
      }
    }
    return releaseSlow();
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
  [[gnu::cold]] [[gnu::noinline]] ULONG releaseSlow() noexcept {
    ULONG remaining = 0u;
    bool destroySelf = false;
    D3D8Device* dev = nullptr;
    d3d9::IDirect3DVolume9* inner9 = nullptr;
    {
      D3D8WrapperCache& cache = device_->wrapperCache();
      std::lock_guard<std::mutex> lock(cache.mutex());
      remaining = refCount_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
      if (remaining == 0u) {
        dev = device_;
        inner9 = inner_;
        cache.eraseLocked(static_cast<const void*>(inner9));
        destroySelf = true;
      }
    }
    if (destroySelf) {
      delete this;
      inner9->Release();
      dev->Release();
    }
    return remaining;
  }

  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  d3d9::IDirect3DVolume9* inner_ = nullptr;
  IDirect3DBaseTexture8* parentTex_ = nullptr;
  SurfaceOwnerKind ownerKind_ = SurfaceOwnerKind::Standalone;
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
    releasePinnedSurfaceList(device_, pinnedSurfaces_);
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
    *ppBB = wrapPinnedSurface(device_, pinnedSurfaces_, surf9);
    surf9->Release();
    return *ppBB ? S_OK : E_OUTOFMEMORY;
  }

private:
  std::atomic<ULONG> refCount_{1u};
  D3D8Device* device_ = nullptr;
  d3d9::IDirect3DSwapChain9* inner_ = nullptr;
  std::vector<D3D8Surface*> pinnedSurfaces_{};
};

// ============================================================================
// IDirect3DVertexBuffer8 / IDirect3DIndexBuffer8
// ============================================================================

class D3D8VertexBuffer final
    : public D3D8CachedWrapperBase<D3D8VertexBuffer, IDirect3DVertexBuffer8,
                                   d3d9::IDirect3DVertexBuffer9> {
  using Base = D3D8CachedWrapperBase<D3D8VertexBuffer, IDirect3DVertexBuffer8,
                                     d3d9::IDirect3DVertexBuffer9>;

public:
  using Base::Base;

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
};

class D3D8IndexBuffer final
    : public D3D8CachedWrapperBase<D3D8IndexBuffer, IDirect3DIndexBuffer8,
                                   d3d9::IDirect3DIndexBuffer9> {
  using Base = D3D8CachedWrapperBase<D3D8IndexBuffer, IDirect3DIndexBuffer8,
                                     d3d9::IDirect3DIndexBuffer9>;

public:
  using Base::Base;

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
};

// ============================================================================
// Textures (IDirect3DTexture8, IDirect3DCubeTexture8, IDirect3DVolumeTexture8)
// ============================================================================

class D3D8Texture final
    : public D3D8CachedWrapperBase<D3D8Texture, IDirect3DTexture8, d3d9::IDirect3DTexture9> {
  using Base = D3D8CachedWrapperBase<D3D8Texture, IDirect3DTexture8, d3d9::IDirect3DTexture9>;

public:
  D3D8Texture(D3D8Device* device, d3d9::IDirect3DTexture9* inner) : Base(device, inner) {
    gPeD3d8VtableRegistry.publish(PeD3d8VtableKind::Texture2D,
                                  static_cast<IDirect3DBaseTexture8*>(this));
  }
  D3D8Texture(D3D8Device* device, d3d9::IDirect3DTexture9* inner, AdoptInnerRef tag)
      : Base(device, inner, tag) {
    gPeD3d8VtableRegistry.publish(PeD3d8VtableKind::Texture2D,
                                  static_cast<IDirect3DBaseTexture8*>(this));
  }
  ~D3D8Texture() { releaseTextureSubSurfaces(device_, ownedLevels_); }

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
  HRESULT STDMETHODCALLTYPE GetSurfaceLevel(UINT level,
                                            IDirect3DSurface8** ppSurf) noexcept override {
    if (!ppSurf) return D3DERR_INVALIDCALL;
    *ppSurf = nullptr;
    d3d9::IDirect3DSurface9* surf9 = nullptr;
    const HRESULT hr = inner_->GetSurfaceLevel(level, &surf9);
    if (FAILED(hr) || !surf9) return hr;
    *ppSurf = wrapTextureSubSurface(device_, this, ownedLevels_, surf9);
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
  std::vector<D3D8Surface*> ownedLevels_{};
};

class D3D8CubeTexture final
    : public D3D8CachedWrapperBase<D3D8CubeTexture, IDirect3DCubeTexture8,
                                   d3d9::IDirect3DCubeTexture9> {
  using Base = D3D8CachedWrapperBase<D3D8CubeTexture, IDirect3DCubeTexture8,
                                     d3d9::IDirect3DCubeTexture9>;

public:
  D3D8CubeTexture(D3D8Device* device, d3d9::IDirect3DCubeTexture9* inner) : Base(device, inner) {
    gPeD3d8VtableRegistry.publish(PeD3d8VtableKind::CubeTexture,
                                  static_cast<IDirect3DBaseTexture8*>(this));
  }
  D3D8CubeTexture(D3D8Device* device, d3d9::IDirect3DCubeTexture9* inner, AdoptInnerRef tag)
      : Base(device, inner, tag) {
    gPeD3d8VtableRegistry.publish(PeD3d8VtableKind::CubeTexture,
                                  static_cast<IDirect3DBaseTexture8*>(this));
  }
  ~D3D8CubeTexture() { releaseTextureSubSurfaces(device_, ownedLevels_); }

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
    *ppSurf = wrapTextureSubSurface(device_, this, ownedLevels_, surf9);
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
  std::vector<D3D8Surface*> ownedLevels_{};
};

class D3D8VolumeTexture final
    : public D3D8CachedWrapperBase<D3D8VolumeTexture, IDirect3DVolumeTexture8,
                                   d3d9::IDirect3DVolumeTexture9> {
  using Base = D3D8CachedWrapperBase<D3D8VolumeTexture, IDirect3DVolumeTexture8,
                                     d3d9::IDirect3DVolumeTexture9>;

public:
  D3D8VolumeTexture(D3D8Device* device, d3d9::IDirect3DVolumeTexture9* inner)
      : Base(device, inner) {
    gPeD3d8VtableRegistry.publish(PeD3d8VtableKind::VolumeTexture,
                                  static_cast<IDirect3DBaseTexture8*>(this));
  }
  D3D8VolumeTexture(D3D8Device* device, d3d9::IDirect3DVolumeTexture9* inner, AdoptInnerRef tag)
      : Base(device, inner, tag) {
    gPeD3d8VtableRegistry.publish(PeD3d8VtableKind::VolumeTexture,
                                  static_cast<IDirect3DBaseTexture8*>(this));
  }
  ~D3D8VolumeTexture() { releaseTextureSubVolumes(device_, ownedLevels_); }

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
  HRESULT STDMETHODCALLTYPE GetVolumeLevel(UINT level,
                                           IDirect3DVolume8** ppVol) noexcept override {
    if (!ppVol) return D3DERR_INVALIDCALL;
    *ppVol = nullptr;
    d3d9::IDirect3DVolume9* vol9 = nullptr;
    const HRESULT hr = inner_->GetVolumeLevel(level, &vol9);
    if (FAILED(hr) || !vol9) return hr;
    *ppVol = wrapTextureSubVolume(device_, this, ownedLevels_, vol9);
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
  std::vector<D3D8Volume*> ownedLevels_{};
};

// ============================================================================
// Wrap / Adopt / Unwrap Entry Points
// ============================================================================

IDirect3DSurface8* wrapSurface(D3D8Device* device, d3d9::IDirect3DSurface9* inner9) {
  if (!device || !inner9) return nullptr;
  D3D8Surface* toAbort = nullptr;
  D3D8Surface* out = nullptr;
  {
    D3D8WrapperCache& cache = device->wrapperCache();
    std::lock_guard<std::mutex> lock(cache.mutex());
    if (void* cachedPtr = cache.findLocked(static_cast<const void*>(inner9))) {
      auto* existing = static_cast<D3D8Surface*>(cachedPtr);
      existing->addRefLocked();
      return existing;
    }
    auto* created = new (std::nothrow) D3D8Surface(device, inner9);
    if (!created) return nullptr;
    if (!cache.insertLocked(static_cast<const void*>(inner9), static_cast<void*>(created))) {
      toAbort = created;
    } else {
      out = created;
    }
  }
  if (toAbort) {
    toAbort->releaseParentRefsOnAbort();
    delete toAbort;
    return nullptr;
  }
  return out;
}

IDirect3DSurface8* wrapPinnedSurface(D3D8Device* device, std::vector<D3D8Surface*>& pinList,
                                     d3d9::IDirect3DSurface9* inner9) {
  if (!device || !inner9) return nullptr;
  D3D8Surface* toAbort = nullptr;
  D3D8Surface* out = nullptr;
  {
    D3D8WrapperCache& cache = device->wrapperCache();
    std::lock_guard<std::mutex> lock(cache.mutex());
    if (void* cachedPtr = cache.findLocked(static_cast<const void*>(inner9))) {
      auto* existing = static_cast<D3D8Surface*>(cachedPtr);
      if (existing->tryPinLocked()) {
        try {
          pinList.push_back(existing);
        } catch (...) {
          existing->undoPinLocked();
          return nullptr;
        }
      }
      existing->addRefLocked();
      return existing;
    }
    auto* created = new (std::nothrow) D3D8Surface(device, inner9, D3D8Surface::ContainerPinnedTag{});
    if (!created) return nullptr;
    if (!cache.insertLocked(static_cast<const void*>(inner9), static_cast<void*>(created))) {
      toAbort = created;
    } else {
      try {
        pinList.push_back(created);
        out = created;
      } catch (...) {
        cache.eraseLocked(static_cast<const void*>(inner9));
        toAbort = created;
      }
    }
  }
  if (toAbort) {
    toAbort->releaseParentRefsOnAbort();
    delete toAbort;
    return nullptr;
  }
  return out;
}

void releasePinnedSurfaceList(D3D8Device* device, std::vector<D3D8Surface*>& pinList) noexcept {
  if (!device || pinList.empty()) return;
  std::vector<D3D8Surface*> localPins;
  std::vector<D3D8Surface*> toDelete;
  localPins.swap(pinList);
  {
    D3D8WrapperCache& cache = device->wrapperCache();
    std::lock_guard<std::mutex> lock(cache.mutex());
    for (D3D8Surface* surf : localPins) {
      if (!surf) continue;
      if (surf->unpinLocked()) {
        cache.eraseLocked(static_cast<const void*>(surf->inner9()));
        try {
          toDelete.push_back(surf);
        } catch (...) {
          // Best effort on OOM during teardown; avoid throwing across noexcept boundary.
        }
      }
    }
  }
  for (D3D8Surface* surf : toDelete) {
    delete surf;
  }
}

IDirect3DSurface8* wrapTextureSubSurface(D3D8Device* device, IDirect3DBaseTexture8* parentTex8,
                                         std::vector<D3D8Surface*>& ownedLevels,
                                         d3d9::IDirect3DSurface9* inner9) {
  if (!device || !parentTex8 || !inner9) return nullptr;
  D3D8Surface* toAbort = nullptr;
  D3D8Surface* out = nullptr;
  {
    D3D8WrapperCache& cache = device->wrapperCache();
    std::lock_guard<std::mutex> lock(cache.mutex());
    if (void* cachedPtr = cache.findLocked(static_cast<const void*>(inner9))) {
      auto* existing = static_cast<D3D8Surface*>(cachedPtr);
      existing->addRefLocked();
      return existing;
    }
    auto* created = new (std::nothrow) D3D8Surface(device, inner9, parentTex8);
    if (!created) return nullptr;
    if (!cache.insertLocked(static_cast<const void*>(inner9), static_cast<void*>(created))) {
      toAbort = created;
    } else {
      try {
        ownedLevels.push_back(created);
        out = created;
      } catch (...) {
        cache.eraseLocked(static_cast<const void*>(inner9));
        toAbort = created;
      }
    }
  }
  if (toAbort) {
    toAbort->releaseParentRefsOnAbort();
    delete toAbort;
    return nullptr;
  }
  return out;
}

void releaseTextureSubSurfaces(D3D8Device* device,
                               std::vector<D3D8Surface*>& ownedLevels) noexcept {
  if (!device || ownedLevels.empty()) return;
  std::vector<D3D8Surface*> localLevels;
  localLevels.swap(ownedLevels);
  {
    D3D8WrapperCache& cache = device->wrapperCache();
    std::lock_guard<std::mutex> lock(cache.mutex());
    for (D3D8Surface* surf : localLevels) {
      if (!surf) continue;
      cache.eraseLocked(static_cast<const void*>(surf->inner9()));
    }
  }
  for (D3D8Surface* surf : localLevels) {
    delete surf;
  }
}

IDirect3DVolume8* wrapVolume(D3D8Device* device, d3d9::IDirect3DVolume9* inner9) {
  if (!device || !inner9) return nullptr;
  D3D8Volume* toAbort = nullptr;
  D3D8Volume* out = nullptr;
  {
    D3D8WrapperCache& cache = device->wrapperCache();
    std::lock_guard<std::mutex> lock(cache.mutex());
    if (void* cachedPtr = cache.findLocked(static_cast<const void*>(inner9))) {
      auto* existing = static_cast<D3D8Volume*>(cachedPtr);
      existing->addRefLocked();
      return existing;
    }
    auto* created = new (std::nothrow) D3D8Volume(device, inner9);
    if (!created) return nullptr;
    if (!cache.insertLocked(static_cast<const void*>(inner9), static_cast<void*>(created))) {
      toAbort = created;
    } else {
      out = created;
    }
  }
  if (toAbort) {
    toAbort->releaseParentRefsOnAbort();
    delete toAbort;
    return nullptr;
  }
  return out;
}

IDirect3DVolume8* wrapTextureSubVolume(D3D8Device* device, IDirect3DBaseTexture8* parentTex8,
                                       std::vector<D3D8Volume*>& ownedLevels,
                                       d3d9::IDirect3DVolume9* inner9) {
  if (!device || !parentTex8 || !inner9) return nullptr;
  D3D8Volume* toAbort = nullptr;
  D3D8Volume* out = nullptr;
  {
    D3D8WrapperCache& cache = device->wrapperCache();
    std::lock_guard<std::mutex> lock(cache.mutex());
    if (void* cachedPtr = cache.findLocked(static_cast<const void*>(inner9))) {
      auto* existing = static_cast<D3D8Volume*>(cachedPtr);
      existing->addRefLocked();
      return existing;
    }
    auto* created = new (std::nothrow) D3D8Volume(device, inner9, parentTex8);
    if (!created) return nullptr;
    if (!cache.insertLocked(static_cast<const void*>(inner9), static_cast<void*>(created))) {
      toAbort = created;
    } else {
      try {
        ownedLevels.push_back(created);
        out = created;
      } catch (...) {
        cache.eraseLocked(static_cast<const void*>(inner9));
        toAbort = created;
      }
    }
  }
  if (toAbort) {
    toAbort->releaseParentRefsOnAbort();
    delete toAbort;
    return nullptr;
  }
  return out;
}

void releaseTextureSubVolumes(D3D8Device* device, std::vector<D3D8Volume*>& ownedLevels) noexcept {
  if (!device || ownedLevels.empty()) return;
  std::vector<D3D8Volume*> localLevels;
  localLevels.swap(ownedLevels);
  {
    D3D8WrapperCache& cache = device->wrapperCache();
    std::lock_guard<std::mutex> lock(cache.mutex());
    for (D3D8Volume* vol : localLevels) {
      if (!vol) continue;
      cache.eraseLocked(static_cast<const void*>(vol->inner9()));
    }
  }
  for (D3D8Volume* vol : localLevels) {
    delete vol;
  }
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

IDirect3DSurface8* adoptSurface(D3D8Device* device, d3d9::IDirect3DSurface9* inner9) {
  if (!device || !inner9) return nullptr;
  auto* created = new (std::nothrow) D3D8Surface(device, inner9, adoptInnerRef);
  if (!created) {
    inner9->Release();
    return nullptr;
  }
  bool inserted = false;
  {
    D3D8WrapperCache& cache = device->wrapperCache();
    std::lock_guard<std::mutex> lock(cache.mutex());
    inserted = cache.insertLocked(static_cast<const void*>(inner9), static_cast<void*>(created));
  }
  if (!inserted) {
    created->releaseParentRefsOnAbort();
    delete created;
    return nullptr;
  }
  return created;
}

IDirect3DTexture8* adoptTexture(D3D8Device* device, d3d9::IDirect3DTexture9* inner9) {
  return adoptNewWrapper<D3D8Texture>(device, inner9);
}

IDirect3DCubeTexture8* adoptCubeTexture(D3D8Device* device, d3d9::IDirect3DCubeTexture9* inner9) {
  return adoptNewWrapper<D3D8CubeTexture>(device, inner9);
}

IDirect3DVolumeTexture8* adoptVolumeTexture(D3D8Device* device,
                                            d3d9::IDirect3DVolumeTexture9* inner9) {
  return adoptNewWrapper<D3D8VolumeTexture>(device, inner9);
}

IDirect3DVertexBuffer8* adoptVertexBuffer(D3D8Device* device,
                                          d3d9::IDirect3DVertexBuffer9* inner9) {
  return adoptNewWrapper<D3D8VertexBuffer>(device, inner9);
}

IDirect3DIndexBuffer8* adoptIndexBuffer(D3D8Device* device, d3d9::IDirect3DIndexBuffer9* inner9) {
  return adoptNewWrapper<D3D8IndexBuffer>(device, inner9);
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
    if (vptr == gPeD3d8VtableRegistry.load(PeD3d8VtableKind::Texture2D)) {
      return static_cast<D3D8Texture*>(tex8)->inner9();
    }
    if (vptr == gPeD3d8VtableRegistry.load(PeD3d8VtableKind::CubeTexture)) {
      return static_cast<D3D8CubeTexture*>(tex8)->inner9();
    }
    if (vptr == gPeD3d8VtableRegistry.load(PeD3d8VtableKind::VolumeTexture)) {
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
