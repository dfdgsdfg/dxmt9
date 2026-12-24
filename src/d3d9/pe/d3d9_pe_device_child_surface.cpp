/* src/d3d9/pe/d3d9_pe_device_child_surface.cpp — PE-side child COM wrapper
 * for IDirect3DSurface9. */

#include "d3d9_pe_device_child_surface_internal.hpp"
#include "wire/d3d9_lock_flags.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"

namespace {
std::atomic<const void*> surfaceVtable{nullptr};
}  // namespace

// Wine's d3dkmthk.h is not in the llvm-mingw SDK; inline the minimum
// surface needed for the D3DKMTCreateDCFromMemory call path used by
// `ex_user_memory_getdc_dib_identity`. Layout matches Wine's
// `include/ddk/d3dkmthk.h`.
extern "C" {
enum D3DDDIFORMAT { D3DDDIFMT_A8R8G8B8 = 21 };
struct D3DKMT_CREATEDCFROMMEMORY {
  void* pMemory;
  D3DDDIFORMAT Format;
  UINT Width;
  UINT Height;
  UINT Pitch;
  HDC hDeviceDc;
  PALETTEENTRY* pColorTable;
  HDC hDc;
  HANDLE hBitmap;
};
struct D3DKMT_DESTROYDCFROMMEMORY {
  HDC hDc;
  HANDLE hBitmap;
};
}

class D3D9SurfaceImpl final : public IDirect3DSurface9 {
  dxmt9::d3d9::pe::DualComLifetime lifetime_{};
  D9CSurface* s_;
  IDirect3DDevice9* device_;
  IUnknown* container_;
  D3D9PeSurfaceTextureContext* context_;
  D9CSurfaceDesc desc_{};
  bool descValid_ = false;
  HDC dc_ = nullptr;
  // ex_user_memory_getdc_dib_identity: for user-memory-aliased surfaces,
  // GetDC must return a DC whose selected bitmap is a DIB section whose
  // dsBm.bmBits literally equals the caller's data pointer. Wine's
  // gdi32 exposes `D3DKMTCreateDCFromMemory` (forwards to
  // win32u!NtGdiDdDDICreateDCFromMemory) which builds exactly such a
  // DC/bitmap pair. The Win32-public CreateDIBSection path always
  // allocates fresh bits and cannot satisfy the identity assertion.
  HBITMAP dibBitmap_ = nullptr;
  HBITMAP oldDibBitmap_ = nullptr;
  HDC kmtDc_ = nullptr;
  void* dibBits_ = nullptr;
  D3DLOCKED_RECT dcLockRect_{};
  std::uint32_t dcWidth_ = 0u;
  std::uint32_t dcHeight_ = 0u;
  std::uint32_t dcDibPitch_ = 0u;
  std::uint32_t dcRowCopyBytes_ = 0u;
  bool dcHoldsLock_ = false;
  bool tracksDefaultPool_ = false;
  // Shared per-subresource lock/written/DC state with the owning texture
  // container (or local storage for standalone surfaces) (A2, A5).
  dxmt9::d3d9::pe::PeSubresourceLockSlot localLockSlot_{};
  dxmt9::d3d9::pe::PeTextureUmaSyncState localUmaSync_{};
  dxmt9::d3d9::pe::PeSubresourceLockSlot* lockSlot_ = &localLockSlot_;
  dxmt9::d3d9::pe::PeTextureUmaSyncState* umaSync_ = &localUmaSync_;
  dxmt9::d3d9::pe::SurfaceRef wireObject_{};
  dxmt9::d3d9::pe::TextureRef parentTextureWire_{};
  bool textureAlias_ = false;
  // Wine d3d9 conformance: surfaces obtained through
  // IDirect3DTexture9::GetSurfaceLevel share their lock state with the
  // owning texture and accept a redundant Unlock with S_OK (cube and
  // volume containers do not — see test_texture_level_surface_unlock_policy).
  bool ownerIsTexture2D_ = false;
  bool isSwapChainBackbuffer_ = false;
  bool backbufferLockable_ = false;
  bool isExtendedDevice_ = false;
  // Non-owning identity backed by container_'s retained IUnknown reference.
  // It is used only by the device's recorder-thread-confined AUTOGEN dirty
  // transition and never crosses the PE/unix boundary.
  IDirect3DBaseTexture9* textureContainer_ = nullptr;
  // T4 (D3D9Ex shared-handle, SYSTEMMEM partial): when non-null this
  // surface aliases caller-owned memory; LockRect short-circuits the
  // bridge path and returns userMemory_ + userMemoryPitch_ directly.
  void* userMemory_ = nullptr;
  int32_t userMemoryPitch_ = 0;
  std::atomic<DWORD> priorityShadow_{0};
  // False when s_ is owned by the containing texture wrapper's level cache.
  // A borrowed handle must not be released, unpublished from the wire-object
  // cache when this wrapper dies —
  // the container still owns it and other wrappers may still be using it.
  bool ownsHandle_ = true;
  D9CTexture* lazyOwnerTexture_ = nullptr;
  PeLevelSurfaceCache* lazyOwnerCache_ = nullptr;
  const D9CSurfaceDesc* lazyLevel0Desc_ = nullptr;
  std::uint32_t lazySubresourceIndex_ = 0u;
  DWORD lazyLevelCount_ = 0u;
  std::uint32_t lazyMipLevel_ = 0u;
  std::uint32_t parentSubresourceIndex_ = 0u;
  // True for canonical texture/cube subresource surfaces owned by their
  // container texture (GetSurfaceLevel / GetCubeMapSurface). Per D3D9 COM
  // rules, AddRef/Release delegate to `container_`, the subresource does not
  // hold its own device/container references, and the container destroys it
  // in the container destructor when the shared refcount reaches zero.
  bool delegatesRefcountToContainer_ = false;
  bool containerIsDevice_ = false;
  bool holdsSwapChainPrivateRef_ = false;
  std::atomic<bool> materialized_{false};
  std::mutex materializeMutex_{};
  dxmt9::util::ComPrivateData privateData_{};

  void destroyDc() noexcept {
    lockSlot_->dcActive = false;
    if (kmtDc_) {
      using PFN_D3DKMTDestroyDCFromMemory = LONG(WINAPI*)(D3DKMT_DESTROYDCFROMMEMORY*);
      static auto pDestroy = []() -> PFN_D3DKMTDestroyDCFromMemory {
        HMODULE gdi = GetModuleHandleA("gdi32.dll");
        if (!gdi) return nullptr;
        return reinterpret_cast<PFN_D3DKMTDestroyDCFromMemory>(
            reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTDestroyDCFromMemory")));
      }();
      if (pDestroy) {
        D3DKMT_DESTROYDCFROMMEMORY req{};
        req.hDc = kmtDc_;
        req.hBitmap = dibBitmap_;
        pDestroy(&req);
      }
      kmtDc_ = nullptr;
      dibBitmap_ = nullptr;
      oldDibBitmap_ = nullptr;
      dibBits_ = nullptr;
      dc_ = nullptr;
      dcLockRect_ = {};
      dcWidth_ = dcHeight_ = dcDibPitch_ = dcRowCopyBytes_ = 0u;
      dcHoldsLock_ = false;
      return;
    }
    if (dc_) {
      if (oldDibBitmap_) {
        SelectObject(dc_, oldDibBitmap_);
        oldDibBitmap_ = nullptr;
      }
      if (dibBitmap_) {
        DeleteObject(dibBitmap_);
        dibBitmap_ = nullptr;
      }
      DeleteDC(dc_);
      dc_ = nullptr;
    }
    dibBits_ = nullptr;
    dcLockRect_ = {};
    dcWidth_ = dcHeight_ = dcDibPitch_ = dcRowCopyBytes_ = 0u;
    dcHoldsLock_ = false;
  }

public:
  D3D9SurfaceImpl(D9CSurface* s, IDirect3DDevice9* device, IUnknown* container,
                  D3D9PeSurfaceTextureContext* recorder = nullptr, bool trackDefaultPool = true,
                  void* userMemory = nullptr, int32_t userMemoryPitch = 0,
                  const dxmt9::d3d9::pe::TextureRef* parentTexture = nullptr,
                  std::uint32_t parentSubresourceIndex = 0u,
                  const PeBorrowedSurfaceHandle* borrowed = nullptr,
                  const D9CSurfaceDesc* seededDesc = nullptr,
                  const PeLazyLevelSurfaceSource* lazySource = nullptr,
                  const D9CWireObjectIdentity* seededIdentity = nullptr,
                  bool delegatesRefcountToContainer = false,
                  dxmt9::d3d9::pe::PeSubresourceLockSlot* sharedLockSlot = nullptr,
                  dxmt9::d3d9::pe::PeTextureUmaSyncState* sharedUmaSync = nullptr)
      : s_(s),
        device_(device),
        container_(container),
        context_(recorder),
        lockSlot_(sharedLockSlot ? sharedLockSlot : &localLockSlot_),
        umaSync_(sharedUmaSync ? sharedUmaSync : &localUmaSync_),
        parentTextureWire_(parentTexture ? *parentTexture : dxmt9::d3d9::pe::TextureRef{}),
        textureAlias_(parentTexture != nullptr),
        userMemory_(userMemory),
        userMemoryPitch_(userMemoryPitch),
        ownsHandle_(borrowed == nullptr && lazySource == nullptr),
        lazyOwnerTexture_(lazySource ? lazySource->ownerTexture : nullptr),
        lazyOwnerCache_(lazySource ? lazySource->ownerCache : nullptr),
        lazyLevel0Desc_(lazySource ? lazySource->level0Desc : nullptr),
        lazySubresourceIndex_(lazySource ? lazySource->subresourceIndex : 0u),
        lazyLevelCount_(lazySource ? lazySource->levelCount : 0u),
        lazyMipLevel_(lazySource ? lazySource->mipLevel : 0u),
        parentSubresourceIndex_(lazySource ? lazySource->subresourceIndex : parentSubresourceIndex) {
    if (!sharedLockSlot && parentTexture != nullptr) {
      localLockSlot_.written = true;
    }
    // @formal-binding: domain=pe lean=Dxmt9Semantics.ComOwnershipVramSemantics
    const std::uint32_t ownershipKind = dxmt9::d3d9::generated::classifySurfaceComOwnership(
        container != nullptr, delegatesRefcountToContainer);
    delegatesRefcountToContainer_ =
        dxmt9::d3d9::generated::comSubresourceDelegatesRefcount(ownershipKind);
    containerIsDevice_ = container_ != nullptr && container_ == static_cast<IUnknown*>(device_);
    holdsSwapChainPrivateRef_ =
        dxmt9::d3d9::generated::surfaceHoldsSwapChainPrivateRef(ownershipKind, containerIsDevice_);
    const bool tracksImplicitDefaultPool =
        dxmt9::d3d9::generated::implicitSurfaceTracksResetPoolDefault(ownershipKind);
    materialized_.store(s_ != nullptr, std::memory_order_relaxed);
    publishVtable(surfaceVtable, static_cast<IDirect3DSurface9*>(this));
    if (device_) {
      if (dxmt9::d3d9::generated::comSubresourceHoldsDeviceRef(ownershipKind)) device_->AddRef();
      isExtendedDevice_ = deviceIsExtended(device_);
    }
    if (lazySource) {
      desc_ = lazySource->derivedDesc;
      descValid_ = true;
    } else if (borrowed) {
      // Identity and descriptor were resolved once by the container; both are
      // immutable for the handle's lifetime, so re-fetching them here would be
      // two more bridge round trips for the same answer.
      wireObject_ = borrowed->wire ? *borrowed->wire : dxmt9::d3d9::pe::SurfaceRef{};
      descValid_ = borrowed->descValid;
      if (borrowed->desc) desc_ = *borrowed->desc;
    } else {
      dxmt9::d3d9::pe::cacheWireObjectRef(s_, dxmt9c_surface_get_wire_identity, wireObject_,
                                          seededIdentity);
      if (seededDesc && s_) {
        desc_ = *seededDesc;
        descValid_ = true;
      } else {
        descValid_ = loadSurfaceDesc(s_, desc_);
      }
    }
    if (holdsSwapChainPrivateRef_) {
      D3D9PeSwapChainCacheCredit::acquire(static_cast<IDirect3DSwapChain9*>(container_));
    } else if (container_ && !delegatesRefcountToContainer_ && !containerIsDevice_) {
      container_->AddRef();
    }
    if (container_ && !containerIsDevice_) {
      IDirect3DBaseTexture9* base = nullptr;
      if (SUCCEEDED(container_->QueryInterface(IID_IDirect3DBaseTexture9,
                                               reinterpret_cast<void**>(&base))) &&
          base) {
        textureContainer_ = base;
        ownerIsTexture2D_ = (base->GetType() == D3DRTYPE_TEXTURE);
        base->Release();
      } else {
        IDirect3DSwapChain9* containerSwap = nullptr;
        if (SUCCEEDED(container_->QueryInterface(IID_IDirect3DSwapChain9,
                                                 reinterpret_cast<void**>(&containerSwap))) &&
            containerSwap) {
          isSwapChainBackbuffer_ = true;
          D3DPRESENT_PARAMETERS pp{};
          const HRESULT ppHr = containerSwap->GetPresentParameters(&pp);
          containerSwap->Release();
          backbufferLockable_ =
              FAILED(ppHr) || (pp.Flags & D3DPRESENTFLAG_LOCKABLE_BACKBUFFER) != 0;
        }
      }
    }
    tracksDefaultPool_ =
        tracksImplicitDefaultPool ||
        (trackDefaultPool && descValid_ &&
         dxmt9::d3d9::generated::comSubresourceTracksDefaultPool(ownershipKind, desc_.pool));
    if (tracksDefaultPool_ && context_) {
      context_->AddDefaultPoolResourceRefForChild();
    }
  }

  bool peLocked() const { return lockSlot_->locked || dc_ != nullptr || lockSlot_->dcActive; }
  void markExternallyWritten() noexcept { lockSlot_->written = true; }
  bool cachedDesc(D9CSurfaceDesc* out) const noexcept {
    if (!descValid_ || !out) return false;
    *out = desc_;
    return true;
  }

  ~D3D9SurfaceImpl() {
    const bool hadDcLock = dcHoldsLock_;
    destroyDc();
    if (hadDcLock) {
      (void)unlockRectInternal(/*fromReleaseDc=*/true);
    }
    if (lockSlot_ == &localLockSlot_ && localLockSlot_.umaLocked && context_) {
      localLockSlot_.umaLocked = false;
      localLockSlot_.locked = false;
      context_->AbortPeTextureUmaUploadForChild();
    }
    if (ownsHandle_) {
      if (context_) {
        context_->ReleaseUnixHandleDeferredForChild(D9C_CHUNK_HANDLE_KIND_SURFACE, s_);
      } else {
        dxmt9c_surface_release(s_);
      }
    }
  }

  bool ensureMaterializedSurface() noexcept {
    if (materialized_.load(std::memory_order_acquire)) return true;
    std::lock_guard<std::mutex> lock(materializeMutex_);
    if (materialized_.load(std::memory_order_relaxed)) return true;
    if (!lazyOwnerTexture_ || !lazyOwnerCache_) return false;
    bool levelMissing = false;
    const auto* entry =
        resolveCachedLevelSurface(lazyOwnerTexture_, *lazyOwnerCache_, lazySubresourceIndex_,
                                  levelMissing, lazyLevel0Desc_, lazyLevelCount_, lazyMipLevel_);
    if (!entry || !entry->handle) return false;
    s_ = entry->handle;
    wireObject_ = entry->wire;
    if (!descValid_ && entry->descValid) {
      desc_ = entry->desc;
      descValid_ = true;
    }
    ownsHandle_ = false;
    materialized_.store(true, std::memory_order_release);
    return true;
  }

  D9CSurface* raw() const { return s_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  bool textureAlias() const { return textureAlias_; }
  IDirect3DBaseTexture9* textureContainer() const noexcept { return textureContainer_; }
  const dxmt9::d3d9::pe::SurfaceRef& wireObject() const { return wireObject_; }

  void acquirePrivateRef() noexcept {
    if (delegatesRefcountToContainer_) {
      if (textureContainer_) D3D9PeAcquirePrivateTexture(textureContainer_);
      return;
    }
    (void)lifetime_.transition(dxmt9::d3d9::pe::DualComAction::AcquirePrivate);
  }
  void releasePrivateRef() noexcept {
    if (delegatesRefcountToContainer_) {
      if (textureContainer_) D3D9PeReleasePrivateTexture(textureContainer_);
      return;
    }
    const auto step = lifetime_.transition(dxmt9::d3d9::pe::DualComAction::ReleasePrivate);
    if (step.destroy) delete this;
  }

  void acquireCacheCredit() noexcept { acquirePrivateRef(); }
  void releaseCacheCredit() noexcept { releasePrivateRef(); }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    if (delegatesRefcountToContainer_) {
      return container_->AddRef();
    }
    auto* const device = device_;
    auto* const container = container_;
    auto* const context = context_;
    const bool holdsSwapChainPrivateRef = holdsSwapChainPrivateRef_;
    const bool containerIsDevice = containerIsDevice_;
    const bool tracksDefaultPool = tracksDefaultPool_;
    return lifetime_.acquirePublicWithParents([&]() noexcept {
      if (device) device->AddRef();
      if (holdsSwapChainPrivateRef && container) {
        D3D9PeSwapChainCacheCredit::acquire(static_cast<IDirect3DSwapChain9*>(container));
      } else if (container && !containerIsDevice) {
        container->AddRef();
      }
      if (tracksDefaultPool && context) {
        context->AddDefaultPoolResourceRefForChild();
      }
    });
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    if (delegatesRefcountToContainer_) {
      return container_->Release();
    }
    auto* const device = device_;
    auto* const container = container_;
    auto* const context = context_;
    const bool holdsSwapChainPrivateRef = holdsSwapChainPrivateRef_;
    const bool containerIsDevice = containerIsDevice_;
    const bool tracksDefaultPool = tracksDefaultPool_;
    return lifetime_.releasePublicWithParents(
        [&]() noexcept {
          if (tracksDefaultPool && context) {
            context->ReleaseDefaultPoolResourceRefForChild();
          }
          if (holdsSwapChainPrivateRef && container) {
            D3D9PeSwapChainCacheCredit::release(static_cast<IDirect3DSwapChain9*>(container));
          } else if (container && !containerIsDevice) {
            container->Release();
          }
          if (device) device->Release();
        },
        [this]() noexcept { delete this; });
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DResource9) ||
        IsEqualGUID(riid, IID_IDirect3DSurface9)) {
      *ppv = this;
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** pp) noexcept override {
    if (!pp) return D3DERR_INVALIDCALL;
    if (!device_) {
      *pp = nullptr;
      dxmt9DeviceDebugLog("surface_get_device this=%p -> invalid (device=null)", this);
      return D3DERR_INVALIDCALL;
    }
    device_->AddRef();
    *pp = device_;
    dxmt9DeviceDebugLog("surface_get_device this=%p -> device=%p", this,
                        static_cast<void*>(device_));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, const void* data, DWORD size,
                                           DWORD flags) noexcept override {
    return setPrivateData(privateData_, guid, data, size, flags, "surface", this);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data,
                                           DWORD* size) noexcept override {
    return getPrivateData(privateData_, guid, data, size, "surface", this);
  }
  HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) noexcept override {
    return freePrivateData(privateData_, guid, "surface", this);
  }
  DWORD STDMETHODCALLTYPE SetPriority(DWORD newPriority) noexcept override {
    // Surfaces obtained from a parent texture / cube / volume container are
    // never priority-writeable — the parent owns the priority. Standalone
    // surfaces (CreateOffscreenPlainSurface, CreateRenderTarget) honor the
    // pool rule (only MANAGED stores).
    if (!container_ && surfacePriorityWriteable(desc_, descValid_)) {
      return priorityShadow_.exchange(newPriority, std::memory_order_acq_rel);
    }
    return priorityShadow_.load(std::memory_order_acquire);
  }
  DWORD STDMETHODCALLTYPE GetPriority() noexcept override {
    return priorityShadow_.load(std::memory_order_acquire);
  }
  // stub: Wine returns S_OK; PreLoad is a hint to copy into VRAM, dxmt9 backing
  // is already Metal GPU-resident.
  void STDMETHODCALLTYPE PreLoad() noexcept override {}
  D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override { return D3DRTYPE_SURFACE; }
  HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (!container_) {
      *ppv = nullptr;
      return D3DERR_INVALIDCALL;
    }
    return container_->QueryInterface(riid, ppv);
  }
  HRESULT STDMETHODCALLTYPE GetDesc(D3DSURFACE_DESC* pD) noexcept override {
    if (!pD) return D3DERR_INVALIDCALL;
    if (!descValid_ && !s_) {
      (void)ensureMaterializedSurface();
    }
    D9CSurfaceDesc sd{};
    const HRESULT hr = cachedSurfaceDescOrFetch(s_, desc_, descValid_, sd);
    if (FAILED(hr)) {
      dxmt9DeviceDebugLog("surface_get_desc this=%p -> hr=0x%08x", this, (unsigned)hr);
      return hr;
    }
    fillSurfaceDesc(sd, *pD);
    dxmt9DeviceDebugLog(
        "surface_get_desc this=%p fmt=%u usage=0x%x pool=%u "
        "msaa=%u/%u size=%ux%u",
        this, (unsigned)pD->Format, (unsigned)pD->Usage, (unsigned)pD->Pool,
        (unsigned)pD->MultiSampleType, (unsigned)pD->MultiSampleQuality, (unsigned)pD->Width,
        (unsigned)pD->Height);
    return S_OK;
  }
  HRESULT lockRectInternal(D3DLOCKED_RECT* pLR, const RECT* pRect, DWORD flags,
                           bool allowUmaFastPath) noexcept {
    if (!pLR) return D3DERR_INVALIDCALL;
    // Wine lockable_backbuffer_lock_policy / nonlockable_backbuffer_getdc_policy:
    // a backbuffer surface is only lockable if its owning swap chain was
    // created with D3DPRESENTFLAG_LOCKABLE_BACKBUFFER. Check via the
    // container (the swap-chain wrapper) — non-backbuffer surfaces have
    // either no container or a texture container.
    if (isSwapChainBackbuffer_ && !backbufferLockable_) {
      return D3DERR_INVALIDCALL;
    }
    // Wine d3d9 conformance (test_resource_lock_error_policy): reject a
    // double-Lock and an out-of-bounds / inverted / negative rect before
    // the recorder flush. The C-side already tracks lock state but it
    // is reached only AFTER the recorder flush; mirroring the check here
    // keeps a malformed Lock from committing pending records.
    if (lockSlot_->locked) return D3DERR_INVALIDCALL;
    bool isRtOrDs =
        descValid_ && (desc_.usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0u;
    D9CSurfaceDesc desc{};
    const bool haveDesc = SUCCEEDED(cachedSurfaceDescOrFetch(s_, desc_, descValid_, desc));
    if (haveDesc) {
      isRtOrDs = (desc.usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0u;
      if (pRect && !rectWithinExtents(pRect, desc.width, desc.height)) return D3DERR_INVALIDCALL;
      // Wine d3d9 test_resource_access (base-pool variant,
      // device.c:13659): a base device rejects Lock on a DEFAULT-pool
      // texture-derived surface unless its owning texture was created
      // with D3DUSAGE_DYNAMIC. Standalone CreateRenderTarget(Lockable)
      // and CreateOffscreenPlainSurface intentionally fall through —
      // they are not "texture-derived" so they keep their own lock
      // contract (the backbuffer swap-chain gate above already covers
      // its case). Ex devices relax the gate.
      if (textureAlias_ && !defaultPoolLockAllowed(desc.pool, desc.usage, isExtendedDevice_)) {
        return D3DERR_INVALIDCALL;
      }
    }
    // T4: if this surface aliases caller-owned memory (SYSTEMMEM
    // shared-handle path), short-circuit the bridge. The caller's
    // pointer is the lock target; pRect is ignored (Wine reports the
    // base pBits + format pitch even for partial rects in the
    // user-memory path, see test_user_memory).
    if (userMemory_) {
      pLR->Pitch = userMemoryPitch_;
      pLR->pBits = userMemory_;
      lockSlot_->locked = true;
      lockSlot_->lockFlags = flags;
      lockSlot_->lockBits = userMemory_;
      dxmt9DeviceDebugLog("surface_lock_rect (user-memory) surface=%p pitch=%d bits=%p", this,
                          userMemoryPitch_, userMemory_);
      return S_OK;
    }
    if (haveDesc) {
      if (!sanitizeSurfaceLockFlags(flags, desc.pool, desc.usage,
                                    isFullExtentRect(pRect, desc.width, desc.height))) {
        return D3DERR_INVALIDCALL;
      }
    } else {
      flags = dxmt9::d3d9::normalizeD3d9LockFlags(flags);
    }
    if (context_ && haveDesc && ownerIsTexture2D_) {
      flags = lockSlot_->initialLockFlags(flags, desc.pool,
                                          isFullExtentRect(pRect, desc.width, desc.height),
                                          dxmt9::d3d9::pe::peHotKnobs.writableInitialManagedLock);
    }
    // Zero-copy in-stream UMA upload fast path for texture/cube level surfaces
    // (D3DXCreateTextureFromFileInMemoryEx / D3DXLoadSurfaceFromMemory lock
    // levels via GetSurfaceLevel -> Surface::LockRect).
    const bool allowFreshOrDiscardUma =
        allowUmaFastPath && (((flags & D3DLOCK_DISCARD) != 0u) || !lockSlot_->written);
    if (context_ && textureAlias_ && parentTextureWire_.valid() && haveDesc && !isRtOrDs &&
        allowFreshOrDiscardUma && isFullExtentRect(pRect, desc.width, desc.height) &&
        (flags & D3DLOCK_READONLY) == 0u &&
        (desc.pool == D3DPOOL_MANAGED ||
         (desc.pool == D3DPOOL_DEFAULT && (desc.usage & D3DUSAGE_DYNAMIC) != 0u))) {
      std::uint32_t rowPitch = 0u;
      std::uint32_t byteSize = 0u;
      bool needsX8 = false;
      if (computeDirectUmaUploadLayout(static_cast<D3DFORMAT>(desc.format), desc.width, desc.height,
                                       rowPitch, byteSize, needsX8)) {
        void* ringPtr = nullptr;
        std::uint32_t ringOffset = 0u;
        if (context_->TryAcquirePeTextureUmaUploadForChild(byteSize, &ringPtr, ringOffset)) {
          lockSlot_->umaSlot = PeUmaTexLockSlot{
              .ringPtr = ringPtr,
              .ringOffset = ringOffset,
              .byteSize = byteSize,
              .rowPitch = rowPitch,
              .width = desc.width,
              .height = desc.height,
              .needsX8AlphaFill = needsX8,
          };
          lockSlot_->umaLocked = true;
          lockSlot_->locked = true;
          lockSlot_->lockFlags = flags;
          lockSlot_->lockBits = ringPtr;
          pLR->Pitch = static_cast<INT>(rowPitch);
          pLR->pBits = ringPtr;
          return S_OK;
        }
      }
    }
    if (umaSync_->hasPendingUmaUpload && umaSync_->lastUmaUploadSeq != 0u && context_ &&
        context_->CompletedSharedCommandSeqForChild() >= umaSync_->lastUmaUploadSeq) {
      umaSync_->hasPendingUmaUpload = false;
      umaSync_->lastUmaUploadSeq = 0u;
    }
    const bool isDefaultOffscreenPlain =
        haveDesc && !textureAlias_ && !isRtOrDs && desc.pool == D3DPOOL_DEFAULT;
    if (isRtOrDs || isDefaultOffscreenPlain || umaSync_->hasPendingUmaUpload) {
      const HRESULT flushHr = flushChildRecorder(context_);
      if (FAILED(flushHr)) return flushHr;
      umaSync_->hasPendingUmaUpload = false;
      umaSync_->lastUmaUploadSeq = 0u;
    } else if (textureAlias_ && context_ && parentTextureWire_.valid()) {
      const HRESULT flushHr = context_->FlushPeRecorderForTextureHazardForChild(parentTextureWire_);
      if (FAILED(flushHr)) return flushHr;
    }
    dxmt9DeviceDebugLog("surface_lock_rect surface=%p flags=0x%x rect=%s", this, (unsigned)flags,
                        pRect ? "<custom>" : "<full>");
    D9CLockedRect lr{};
    D9CRect cr{};
    if (pRect) cr = toR(*pRect);
    HRESULT hr = (!s_ && lazyOwnerTexture_)
                     ? hr32(dxmt9c_texture_lock_rect(lazyOwnerTexture_, lazySubresourceIndex_, &lr,
                                                     pRect ? &cr : nullptr, flags))
                     : hr32(dxmt9c_surface_lock_rect(s_, &lr, pRect ? &cr : nullptr, flags));
    if (SUCCEEDED(hr)) {
      if ((flags & D3DLOCK_READONLY) == 0u) {
        lockSlot_->written = true;
      }
      pLR->Pitch = lr.pitch;
      pLR->pBits = lr.bits;
      lockSlot_->locked = true;
      lockSlot_->lockFlags = flags;
      lockSlot_->lockBits = lr.bits;
      dxmt9DeviceDebugLog("surface_lock_rect -> pitch=%ld bits=%p", (long)pLR->Pitch, pLR->pBits);
    } else {
      dxmt9DeviceDebugLog("surface_lock_rect -> hr=0x%08x", (unsigned)hr);
    }
    return hr;
  }
  HRESULT unlockRectInternal(bool fromReleaseDc) noexcept {
    (void)fromReleaseDc;
    dxmt9DeviceDebugLog("surface_unlock_rect surface=%p", this);
    // T4: user-memory aliasing has no GPU staging to flush; treat the
    // lock as a pure CPU op so unlock is a no-op success.
    if (userMemory_) {
      if (!lockSlot_->locked) return ownerIsTexture2D_ ? S_OK : D3DERR_INVALIDCALL;

      lockSlot_->locked = false;
      if ((lockSlot_->lockFlags & D3DLOCK_READONLY) == 0u) D3D9PeMarkSurfaceAutogenDirty(this);
      lockSlot_->lockBits = nullptr;
      lockSlot_->lockFlags = 0u;
      return S_OK;
    }
    if (lockSlot_->umaLocked) {
      lockSlot_->umaLocked = false;
      lockSlot_->written = true;
      lockSlot_->locked = false;
      const auto& slot = lockSlot_->umaSlot;
      if (slot.needsX8AlphaFill) {
        fillX8AlphaInPlace(slot.ringPtr, slot.width, slot.height, slot.rowPitch);
      }
      const HRESULT hr = context_
                             ? context_->CommitPeTextureUmaUploadForChild(
                                   parentTextureWire_, parentSubresourceIndex_, slot.width,
                                   slot.height, slot.rowPitch, slot.ringOffset, slot.byteSize)
                             : D3DERR_INVALIDCALL;
      if (SUCCEEDED(hr)) {
        umaSync_->hasPendingUmaUpload = true;
        umaSync_->lastUmaUploadSeq =
            context_ ? context_->CurrentSharedCommandProducerSeqForChild() : 0u;
        D3D9PeMarkSurfaceAutogenDirty(this);
        lockSlot_->lockBits = nullptr;
        lockSlot_->lockFlags = 0u;
      }
      return hr;
    }
    // Wine d3d9 conformance: Unlock-without-Lock returns INVALIDCALL
    // for standalone and cube-derived surfaces (the C side enforces
    // this for both PE-tracked and texture-shared cases). Doing the
    // check here too skips a wasteful recorder flush on the failing
    // call. 2D-texture-derived surfaces forward unconditionally
    // because Wine treats redundant level-Unlock as idempotent and we
    // must keep the C-side lockedLevels in sync if the parent texture
    // performed the Lock.
    if (!lockSlot_->locked && !ownerIsTexture2D_) {
      return D3DERR_INVALIDCALL;
    }
    const bool cpuPoolMayWriteOnReadOnly =
        descValid_ && (desc_.pool == D3DPOOL_SYSTEMMEM || desc_.pool == D3DPOOL_SCRATCH);
    if (!(lockSlot_->locked && (lockSlot_->lockFlags & D3DLOCK_READONLY) != 0u &&
          !cpuPoolMayWriteOnReadOnly) &&
        context_) {
      const HRESULT flushHr =
          (!s_ && lazyOwnerTexture_)
              ? context_->FlushPeRecorderForTextureHazardForChild(parentTextureWire_)
              : context_->FlushPeRecorderForSurfaceHazardForChild(wireObject_, parentTextureWire_);
      if (FAILED(flushHr)) return flushHr;
    }
    HRESULT hr = (!s_ && lazyOwnerTexture_)
                     ? hr32(dxmt9c_texture_unlock_rect(lazyOwnerTexture_, lazySubresourceIndex_))
                     : hr32(dxmt9c_surface_unlock_rect(s_));
    // Wine d3d9 conformance: 2D-texture-derived surfaces accept a
    // redundant Unlock with S_OK (wined3d treats the per-level Unlock
    // as idempotent on mipmap chains). Standalone and cube-derived
    // surfaces propagate INVALIDCALL. See
    // test_texture_level_surface_unlock_policy lines 1166 vs 1191.
    if (hr == D3DERR_INVALIDCALL && ownerIsTexture2D_) {
      hr = S_OK;
    }
    if (SUCCEEDED(hr)) {
      lockSlot_->locked = false;
      if ((lockSlot_->lockFlags & D3DLOCK_READONLY) == 0u) D3D9PeMarkSurfaceAutogenDirty(this);
      lockSlot_->lockBits = nullptr;
      lockSlot_->lockFlags = 0u;
    }
    return hr;
  }
  HRESULT STDMETHODCALLTYPE LockRect(D3DLOCKED_RECT* pLR, const RECT* pRect,
                                     DWORD flags) noexcept override {
    D3D9PeChildOperationGuard operation(context_);
    if (dc_ || lockSlot_->dcActive) return D3DERR_INVALIDCALL;
    return lockRectInternal(pLR, pRect, flags, /*allowUmaFastPath=*/true);
  }
  HRESULT STDMETHODCALLTYPE UnlockRect() noexcept override {
    D3D9PeChildOperationGuard operation(context_);
    if (dc_ || lockSlot_->dcActive) return D3DERR_INVALIDCALL;
    return unlockRectInternal(/*fromReleaseDc=*/false);
  }
  HRESULT STDMETHODCALLTYPE GetDC(HDC* phdc) noexcept override {
    D3D9PeChildOperationGuard operation(context_);
    dxmt9DeviceDebugLog("surface_get_dc surface=%p phdc=%p", this, phdc);
    if (!phdc) return D3DERR_INVALIDCALL;
    // nonlockable_backbuffer_getdc_policy: GetDC on a non-lockable
    // backbuffer must return INVALIDCALL AND leave *phdc untouched. Check
    // the swap chain's present flags before any other work.
    if (container_) {
      IDirect3DSwapChain9* containerSwap = nullptr;
      if (SUCCEEDED(container_->QueryInterface(IID_IDirect3DSwapChain9,
                                               reinterpret_cast<void**>(&containerSwap))) &&
          containerSwap) {
        D3DPRESENT_PARAMETERS pp{};
        const HRESULT ppHr = containerSwap->GetPresentParameters(&pp);
        containerSwap->Release();
        if (SUCCEEDED(ppHr) && (pp.Flags & D3DPRESENTFLAG_LOCKABLE_BACKBUFFER) == 0) {
          // Leave *phdc unchanged.
          return D3DERR_INVALIDCALL;
        }
      }
    }
    if (dc_ || lockSlot_->dcActive || lockSlot_->locked) return D3DERR_INVALIDCALL;
    // ex_user_memory_getdc_dib_identity: when this surface aliases a
    // caller-supplied user-memory buffer (D3D9Ex SYSTEMMEM
    // shared-handle path), use D3DKMTCreateDCFromMemory — Wine's
    // gdi32 entry point that builds a DC + DIB-section pair whose
    // bmBits is the supplied pMemory pointer. This is exactly the
    // mechanism Wine's wined3d uses for the same case.
    if (userMemory_) {
      D9CSurfaceDesc desc{};
      if (SUCCEEDED(cachedSurfaceDescOrFetch(s_, desc_, descValid_, desc)) && desc.width != 0 &&
          desc.height != 0) {
        const uint32_t bpp = formatBytesPerPixel(desc.format);
        if (bpp != 0) {
          using PFN_D3DKMTCreateDCFromMemory = LONG(WINAPI*)(D3DKMT_CREATEDCFROMMEMORY*);
          static auto pCreate = []() -> PFN_D3DKMTCreateDCFromMemory {
            HMODULE gdi = GetModuleHandleA("gdi32.dll");
            if (!gdi) gdi = LoadLibraryA("gdi32.dll");
            if (!gdi) return nullptr;
            return reinterpret_cast<PFN_D3DKMTCreateDCFromMemory>(
                reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTCreateDCFromMemory")));
          }();
          if (pCreate) {
            D3DKMT_CREATEDCFROMMEMORY req{};
            req.pMemory = userMemory_;
            // D3D9 D3DFMT_A8R8G8B8 maps to D3DDDIFMT_A8R8G8B8 (value 21).
            req.Format = static_cast<D3DDDIFORMAT>(desc.format);
            req.Width = desc.width;
            req.Height = desc.height;
            req.Pitch = static_cast<UINT>(
                userMemoryPitch_ != 0 ? userMemoryPitch_ : static_cast<int32_t>(desc.width * bpp));
            HDC deviceDc = ::GetDC(nullptr);  // screen DC as device hint
            req.hDeviceDc = deviceDc;
            if (pCreate(&req) == 0 /* STATUS_SUCCESS */) {
              kmtDc_ = req.hDc;
              dibBitmap_ = static_cast<HBITMAP>(req.hBitmap);
              dc_ = kmtDc_;
            }
            if (deviceDc) ::ReleaseDC(nullptr, deviceDc);
          }
        }
      }
      if (!dc_) {
        dc_ = CreateCompatibleDC(nullptr);
        if (!dc_) return E_FAIL;
      }
      lockSlot_->dcActive = true;
      *phdc = dc_;
      return S_OK;
    }
    D9CSurfaceDesc desc{};
    const HRESULT descHr = cachedSurfaceDescOrFetch(s_, desc_, descValid_, desc);
    if (FAILED(descHr)) return descHr;
    const auto layout =
        dxmt9::d3d9::pe::describeGdiSurfaceDibLayout(desc.format, desc.width, desc.height);
    if (!layout) return D3DERR_INVALIDCALL;
    D3DLOCKED_RECT lockedRect{};
    const HRESULT lockHr =
        lockRectInternal(&lockedRect, nullptr, 0u, /*allowUmaFastPath=*/false);
    if (FAILED(lockHr)) return lockHr;
    if (!lockedRect.pBits) {
      (void)unlockRectInternal(/*fromReleaseDc=*/true);
      return D3DERR_INVALIDCALL;
    }
    HDC memDc = CreateCompatibleDC(nullptr);
    if (!memDc) {
      (void)unlockRectInternal(/*fromReleaseDc=*/true);
      return E_FAIL;
    }
    struct DibInfo {
      BITMAPINFOHEADER bmiHeader;
      DWORD masks[3];
    } bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(desc.width);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(desc.height);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = layout->bitCount;
    bmi.bmiHeader.biCompression = layout->compression;
    bmi.bmiHeader.biSizeImage = layout->dibPitch * desc.height;
    if (layout->compression == BI_BITFIELDS) {
      bmi.masks[0] = layout->masks[0];
      bmi.masks[1] = layout->masks[1];
      bmi.masks[2] = layout->masks[2];
    }
    void* dibBits = nullptr;
    HBITMAP dibBmp = CreateDIBSection(memDc, reinterpret_cast<const BITMAPINFO*>(&bmi),
                                      DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (!dibBmp || !dibBits) {
      if (dibBmp) DeleteObject(dibBmp);
      DeleteDC(memDc);
      (void)unlockRectInternal(/*fromReleaseDc=*/true);
      return E_FAIL;
    }
    HGDIOBJ oldObj = SelectObject(memDc, dibBmp);
    if (!oldObj || oldObj == HGDI_ERROR) {
      DeleteObject(dibBmp);
      DeleteDC(memDc);
      (void)unlockRectInternal(/*fromReleaseDc=*/true);
      return E_FAIL;
    }
    const auto* srcBase = static_cast<const std::uint8_t*>(lockedRect.pBits);
    auto* dstBase = static_cast<std::uint8_t*>(dibBits);
    const std::ptrdiff_t srcPitch = static_cast<std::ptrdiff_t>(lockedRect.Pitch);
    for (std::uint32_t y = 0u; y < desc.height; ++y) {
      std::memcpy(dstBase + static_cast<std::size_t>(y) * layout->dibPitch,
                  srcBase + static_cast<std::ptrdiff_t>(y) * srcPitch, layout->rowCopyBytes);
    }
    dc_ = memDc;
    dibBitmap_ = dibBmp;
    oldDibBitmap_ = static_cast<HBITMAP>(oldObj);
    dibBits_ = dibBits;
    dcLockRect_ = lockedRect;
    dcWidth_ = desc.width;
    dcHeight_ = desc.height;
    dcDibPitch_ = layout->dibPitch;
    dcRowCopyBytes_ = layout->rowCopyBytes;
    dcHoldsLock_ = true;
    lockSlot_->dcActive = true;
    *phdc = dc_;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE ReleaseDC(HDC hdc) noexcept override {
    D3D9PeChildOperationGuard operation(context_);
    dxmt9DeviceDebugLog("surface_release_dc surface=%p hdc=%p", this, hdc);
    if (!dc_ || hdc != dc_) return D3DERR_INVALIDCALL;
    if (dcHoldsLock_) {
      GdiFlush();
      if (dibBits_ && dcLockRect_.pBits) {
        const auto* srcBase = static_cast<const std::uint8_t*>(dibBits_);
        auto* dstBase = static_cast<std::uint8_t*>(dcLockRect_.pBits);
        const std::ptrdiff_t dstPitch = static_cast<std::ptrdiff_t>(dcLockRect_.Pitch);
        for (std::uint32_t y = 0u; y < dcHeight_; ++y) {
          std::memcpy(dstBase + static_cast<std::ptrdiff_t>(y) * dstPitch,
                      srcBase + static_cast<std::size_t>(y) * dcDibPitch_, dcRowCopyBytes_);
        }
      }
      destroyDc();
      return unlockRectInternal(/*fromReleaseDc=*/true);
    }
    destroyDc();
    return S_OK;
  }
};

namespace {

D3D9SurfaceImpl* validatedPeSurfaceImpl(IDirect3DSurface9* surface) noexcept {
  if (!surface) return nullptr;
  const void* vptr = *reinterpret_cast<const void* const*>(surface);
  const void* expected = surfaceVtable.load(std::memory_order_acquire);
  auto* impl = (vptr && vptr == expected) ? static_cast<D3D9SurfaceImpl*>(surface)
                                          : dynamic_cast<D3D9SurfaceImpl*>(surface);
  return impl && static_cast<IDirect3DSurface9*>(impl) == surface ? impl : nullptr;
}

}  // namespace

namespace dxmt9::d3d9::pe::surface_child_detail {

IDirect3DSurface9* createPeChildLevelSurface(
    D9CSurface* s, IDirect3DDevice9* device, IUnknown* container,
    D3D9PeSurfaceTextureContext* context, bool trackDefaultPool, void* userMemory,
    int32_t userMemoryPitch, const dxmt9::d3d9::pe::TextureRef* parentTexture,
    std::uint32_t parentSubresourceIndex, const PeBorrowedSurfaceHandle* borrowed,
    const D9CSurfaceDesc* seededDesc, const PeLazyLevelSurfaceSource* lazySource,
    const D9CWireObjectIdentity* seededIdentity,
    dxmt9::d3d9::pe::PeSubresourceLockSlot* sharedLockSlot,
    dxmt9::d3d9::pe::PeTextureUmaSyncState* sharedUmaSync) noexcept {
  return peNewNoexcept<D3D9SurfaceImpl>(s, device, container, context, trackDefaultPool, userMemory,
                                        userMemoryPitch, parentTexture, parentSubresourceIndex,
                                        borrowed, seededDesc, lazySource, seededIdentity,
                                        /*delegatesRefcountToContainer=*/container != nullptr,
                                        sharedLockSlot, sharedUmaSync);
}

void destroyPeChildLevelSurface(IDirect3DSurface9* surface) noexcept {
  delete static_cast<D3D9SurfaceImpl*>(surface);
}

IDirect3DBaseTexture9* getPeSurfaceTextureContainer(IDirect3DSurface9* surface) noexcept {
  auto* impl = validatedPeSurfaceImpl(surface);
  return impl ? impl->textureContainer() : nullptr;
}

}  // namespace dxmt9::d3d9::pe::surface_child_detail

void D3D9PeMarkSurfaceExternallyWritten(IDirect3DSurface9* surface) noexcept {
  if (auto* impl = validatedPeSurfaceImpl(surface)) {
    impl->markExternallyWritten();
  }
}

bool D3D9PeIsSurfaceLocked(IDirect3DSurface9* surface) noexcept {
  auto* impl = validatedPeSurfaceImpl(surface);
  return impl ? impl->peLocked() : false;
}

IDirect3DSurface9* CreatePeSurface(D9CSurface* surface, IDirect3DDevice9* device,
                                   IUnknown* container, D3D9PeSurfaceTextureContext* recorder,
                                   bool trackDefaultPool, void* userMemory, int32_t userMemoryPitch,
                                   const D9CSurfaceDesc* seededDesc,
                                   const D9CWireObjectIdentity* seededIdentity) noexcept {
  return peNewNoexcept<D3D9SurfaceImpl>(surface, device, container, recorder, trackDefaultPool,
                                        userMemory, userMemoryPitch, nullptr, 0u, nullptr,
                                        seededDesc, nullptr, seededIdentity);
}

void D3D9PeBackBufferCacheCredit::acquire(IDirect3DSurface9* object) noexcept {
  static_cast<D3D9SurfaceImpl*>(object)->acquireCacheCredit();
}

void D3D9PeBackBufferCacheCredit::release(IDirect3DSurface9* object) noexcept {
  static_cast<D3D9SurfaceImpl*>(object)->releaseCacheCredit();
}

void D3D9PeAcquirePrivateSurface(IDirect3DSurface9* object) noexcept {
  if (!object) return;
  if (auto* impl = validatedPeSurfaceImpl(object)) {
    impl->acquirePrivateRef();
  } else {
    object->AddRef();
  }
}

void D3D9PeReleasePrivateSurface(IDirect3DSurface9* object) noexcept {
  if (!object) return;
  if (auto* impl = validatedPeSurfaceImpl(object)) {
    impl->releasePrivateRef();
  } else {
    object->Release();
  }
}

HRESULT D3D9PeValidateSurface(IDirect3DSurface9* object, const void* expectedOwnerDevice,
                              D3D9PeValidatedSurface* out,
                              dxmt9::d3d9::pe::PeSurfaceQualification qualification) noexcept {
  D3D9PeValidatedObjectWriter::clear(out);
  if (!object) return S_OK;
  auto* impl = validatedPeSurfaceImpl(object);
  if (!impl) {
    return D3DERR_INVALIDCALL;
  }
  if (!impl->ensureMaterializedSurface()) {
    return D3DERR_INVALIDCALL;
  }
  const auto& wire = impl->wireObject();
  const dxmt9::d3d9::pe::PeConcreteMemberIdentity identity{
      .kind = dxmt9::d3d9::pe::PeConcreteObjectKind::Surface,
      .ownerDevice = impl->ownerDevice(),
      .publicIdentity = static_cast<IDirect3DSurface9*>(impl),
      .wireIdentity = wire.identity,
      .surfaceAlias = impl->textureAlias(),
  };
  if (!dxmt9::d3d9::pe::validateConcreteMemberIdentity(
          identity, dxmt9::d3d9::pe::PeConcreteObjectKind::Surface, expectedOwnerDevice, object,
          qualification)) {
    return D3DERR_INVALIDCALL;
  }
  D3D9PeValidatedObjectWriter::assign(out, object, expectedOwnerDevice, impl->raw(), wire,
                                      impl->peLocked() ? 1u : 0u,
                                      dxmt9::d3d9::pe::PeConcreteObjectKind::Surface);
  return S_OK;
}

bool D3D9PeGetCachedSurfaceDesc(IDirect3DSurface9* object, D9CSurfaceDesc* out) noexcept {
  if (!object || !out) return false;
  auto* impl = validatedPeSurfaceImpl(object);
  if (!impl) {
    return false;
  }
  return impl->cachedDesc(out);
}
