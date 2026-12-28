/* src/d3d9/pe/resources/d3d9_pe_device_child_texture.cpp — PE-side child COM wrappers
 * for IDirect3DTexture9, IDirect3DCubeTexture9, IDirect3DVolumeTexture9
 * (and the inner IDirect3DVolume9 helper). */
// @formal-binding: domain=pe lean=Dxmt9Semantics.PeEffectPlaneSemantics tla=formal/tla/pe/PeNonVolatilePlaneBoundary.tla
// @formal-binding: domain=resources lean=Dxmt9Semantics.SubresourceLockFsmSemantics

#include "d3d9_pe_device_child_surface_internal.hpp"
#include "pe/abi/d3d9_pe_nv_plane.hpp"
#include "wire/d3d9_lock_flags.hpp"

namespace {
// F-REC-1.7 Plane 1 (.textnv, eff <= RingPayload): non-volatile Texture2D
// LockRect validation, FSM planning, UserMemory immediate lock, and UMA upload
// layout calculation. Zero atomics, fences, or Unix/ring calls; zero mutation
// on NeedsFallback.
DXMT9_PE_NV_PLANE_BEGIN

[[nodiscard]] DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DXMT9_PE_NV_NOINLINE_ATTR
    dxmt9::d3d9::pe::PeNvTextureLockOutcome
    tryPrepareTexture2dLockFastNv(UINT level, UINT levelCount, bool level0DescValid,
                                  const D9CSurfaceDesc& level0Desc, bool isExtendedDevice,
                                  bool hasWireObject, bool allowUmaFastPath,
                                  bool writableInitialManagedLock, bool umaUploadCompleted,
                                  void* userMemory, std::int32_t userMemoryPitch,
                                  dxmt9::d3d9::pe::PeSubresourceLockSlot* lockSlot,
                                  bool hasPendingUmaUpload, D3DLOCKED_RECT* pLR, const RECT* pRect,
                                  DWORD flags) noexcept {
  using Outcome = dxmt9::d3d9::pe::PeNvTextureLockOutcome;
  using Commit = dxmt9::d3d9::pe::PeNvTextureLockCommitIntent;
  using Fallback = dxmt9::d3d9::pe::PeNvTextureLockFallback;
  if (!pLR || level >= levelCount || !lockSlot || lockSlot->isBusy()) {
    return Outcome::needsFallback(Fallback::InvalidArgs);
  }
  if (!level0DescValid) {
    return Outcome::needsFallback(Fallback::NeedsBridgeLock);
  }
  D9CSurfaceDesc desc{};
  if (!deriveTextureLevelDesc(true, level0Desc, levelCount, level, &desc)) {
    return Outcome::needsFallback(Fallback::NeedsBridgeLock);
  }
  if (!rectWithinExtents(pRect, desc.width, desc.height)) {
    return Outcome::needsFallback(Fallback::InvalidArgs);
  }
  const bool isRtOrDs = (desc.usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0u;
  const bool isFullExtent = isFullExtentRect(pRect, desc.width, desc.height);
  const bool defaultPoolAllowed = defaultPoolLockAllowed(desc.pool, desc.usage, isExtendedDevice);
  DWORD sanitizedFlags = flags;
  const bool sanitizeOk =
      sanitizeSurfaceLockFlags(sanitizedFlags, desc.pool, desc.usage, isFullExtent);
  const bool hasUserMemory = userMemory != nullptr && level == 0u;

  const auto plan = dxmt9::d3d9::generated::planPeSubresourceLock(
      dxmt9::d3d9::generated::PeSubresourceKind::Texture2D, lockSlot->state, hasUserMemory,
      hasWireObject, /*haveDesc=*/true, isRtOrDs, desc.pool, desc.usage, isFullExtent,
      static_cast<std::uint32_t>(sanitizedFlags), sanitizeOk, defaultPoolAllowed, lockSlot->written,
      allowUmaFastPath, writableInitialManagedLock, hasPendingUmaUpload, umaUploadCompleted);
  if (plan.rejectInvalidCall) {
    return Outcome::needsFallback(Fallback::InvalidArgs);
  }
  if (plan.route == dxmt9::d3d9::generated::PeSubresourceLockRoute::UserMemory) {
    lockSlot->transitionTo(dxmt9::d3d9::generated::SubresourceLockTag::UserMemoryLocked,
                           plan.effectiveFlags, userMemory);
    pLR->Pitch = userMemoryPitch;
    pLR->pBits = userMemory;
    return Outcome::committedLocal();
  }
  if (plan.route == dxmt9::d3d9::generated::PeSubresourceLockRoute::TryUmaFastPath) {
    std::uint32_t rowPitch = 0u;
    std::uint32_t byteSize = 0u;
    bool needsX8 = false;
    if (computeDirectUmaUploadLayout(static_cast<D3DFORMAT>(desc.format), desc.width, desc.height,
                                     rowPitch, byteSize, needsX8)) {
      return Outcome::needsCommit(Commit{
          .effectiveFlags = plan.effectiveFlags,
          .rowPitch = rowPitch,
          .byteSize = byteSize,
          .width = desc.width,
          .height = desc.height,
          .needsX8AlphaFill = needsX8,
      });
    }
  }
  return Outcome::needsFallback(Fallback::NeedsBridgeLock);
}

DXMT9_PE_NV_PLANE_END
}  // namespace

static std::atomic<bool> anyPeAutogenTextureCreated{false};

struct PeAutogenMipmapState {
  dxmt9::d3d9::pe::AutogenMipmapState value{};

  explicit PeAutogenMipmapState(bool enabled) noexcept {
    value.enabled = enabled;
    value.dirty = enabled;
    if (enabled) {
      anyPeAutogenTextureCreated.store(true, std::memory_order_release);
    }
  }
  explicit PeAutogenMipmapState(D9CTexture* texture) noexcept
      : PeAutogenMipmapState(textureIsAutogen(texture)) {}

  void markDirty() noexcept {
    value = dxmt9::d3d9::pe::transitionAutogenMipmap(
        value, dxmt9::d3d9::pe::AutogenMipmapEvent::RenderTargetWrite);
  }
  void settleClean() noexcept {
    value = dxmt9::d3d9::pe::transitionAutogenMipmap(
        value, dxmt9::d3d9::pe::AutogenMipmapEvent::GenerationSucceeded);
  }
};

static DWORD setTextureLod(D3D9PeSurfaceTextureContext* context, bool lockRequired,
                           const dxmt9::d3d9::pe::TextureRef& wireObject, D9CTexture* texture,
                           const D9CSurfaceDesc& level0Desc, bool level0DescValid, DWORD levelCount,
                           DWORD& lod, DWORD value) {
  D3D9PeChildOperationGuard operation(lockRequired ? context : nullptr);
  const bool managedTexture =
      level0DescValid ? level0Desc.pool == D3DPOOL_MANAGED : textureIsManaged(texture);
  if (!managedTexture) {
    return 0;
  }
  const DWORD previous = lod;
  const DWORD effective = std::min<DWORD>(value, levelCount > 0 ? levelCount - 1 : 0);
  if (effective == previous) {
    return previous;
  }
  if (context && wireObject.valid()) {
    (void)context->FlushPeRecorderForTextureHazardForChild(wireObject);
  }
  lod = effective;
  dxmt9c_texture_set_lod(texture, lod);
  return previous;
}

[[nodiscard]] static HRESULT setAutoGenFilter(D3DTEXTUREFILTERTYPE& filter,
                                              D3DTEXTUREFILTERTYPE value) {
  if (value == D3DTEXF_NONE) {
    return D3DERR_INVALIDCALL;
  }
  filter = value;
  return S_OK;
}

[[nodiscard]] static HRESULT lockTextureBox(D9CTexture* texture, UINT level, D3DLOCKED_BOX* locked,
                                            const D3DBOX* box, DWORD flags,
                                            const dxmt9::d3d9::pe::TextureRef& wireObject,
                                            D3D9PeSurfaceTextureContext* recorder) {
  if (!locked) return D3DERR_INVALIDCALL;
  // Reject misaligned boxes on block-compressed volumes BEFORE the
  // recorder flush so a malformed Lock never commits pending records.
  D9CSurfaceDesc preDesc{};
  const bool descOk = SUCCEEDED(textureLevelDesc(texture, level, &preDesc));
  if (box && descOk && formatIsBlockCompressed(preDesc.format)) {
    if ((box->Left & 3u) != 0u || (box->Top & 3u) != 0u ||
        ((box->Right & 3u) != 0u && box->Right != preDesc.width) ||
        ((box->Bottom & 3u) != 0u && box->Bottom != preDesc.height)) {
      return D3DERR_INVALIDCALL;
    }
  }
  // Ensure any previously recorded UpdateTexture reading this source texture
  // is flushed and ingested before marking new dirty boxes on the source.
  if (recorder && wireObject.valid()) {
    const HRESULT flushHr = recorder->FlushPeRecorderForTextureHazardForChild(wireObject);
    if (FAILED(flushHr)) return flushHr;
  }

  D9CLockedRect lockedRect{};
  D9CRect rect{};
  if (box) rect = toR(*box);
  const bool recordVolumeDirtyBox =
      box != nullptr && (flags & (D3DLOCK_READONLY | D3DLOCK_NO_DIRTY_UPDATE)) == 0u;
  const DWORD lockFlags = recordVolumeDirtyBox ? (flags | D3DLOCK_NO_DIRTY_UPDATE) : flags;
  const HRESULT hr =
      hr32(dxmt9c_texture_lock_rect(texture, level, &lockedRect, box ? &rect : nullptr, lockFlags));
  if (FAILED(hr)) return hr;
  if (recordVolumeDirtyBox) {
    const HRESULT dirtyHr = hr32(dxmt9c_texture_add_dirty_subresource_box(
        texture, 0u, level, 1u, static_cast<uint32_t>(box->Left), static_cast<uint32_t>(box->Top),
        static_cast<uint32_t>(box->Front), static_cast<uint32_t>(box->Right),
        static_cast<uint32_t>(box->Bottom), static_cast<uint32_t>(box->Back)));
    if (FAILED(dirtyHr)) {
      (void)dxmt9c_texture_unlock_rect(texture, level);
      return dirtyHr;
    }
  }

  // Wine D3D9 contract (check_volume_lock_policy line 660): SlicePitch
  // reflects the full slice stride of the underlying volume level, not
  // the locked sub-box height. Take the level desc as the source of
  // truth and fall back to the box height only if the desc lookup
  // fails.
  D9CSurfaceDesc desc{};
  UINT height = 1;
  bool isBlockCompressed = false;
  if (SUCCEEDED(textureLevelDesc(texture, level, &desc))) {
    height = std::max<UINT>(1, desc.height);
    isBlockCompressed = formatIsBlockCompressed(desc.format);
  } else if (box && box->Bottom > box->Top) {
    height = box->Bottom - box->Top;
  }
  const UINT rowCount = isBlockCompressed ? ((height + 3u) / 4u) : height;
  locked->RowPitch = lockedRect.pitch;
  locked->SlicePitch = lockedRect.pitch * static_cast<int>(rowCount);
  locked->pBits = lockedRect.bits;
  // volume_lockbox_bounds_offset_policy: D9CRect only carries 2D
  // (left/top/right/bottom) so the C side already advanced pBits by the
  // top/left offset but cannot apply the Front/Back Z component. Add the
  // Z component here so the final pointer matches the box origin.
  if (box && lockedRect.bits && box->Front != 0) {
    auto* base = static_cast<uint8_t*>(lockedRect.bits);
    locked->pBits = base + static_cast<ptrdiff_t>(box->Front) * locked->SlicePitch;
  }
  return S_OK;
}

[[nodiscard]] static HRESULT unlockTextureBox(D9CTexture* texture, UINT level,
                                              const dxmt9::d3d9::pe::TextureRef& wireObject,
                                              D3D9PeSurfaceTextureContext* recorder) {
  if (recorder) {
    const HRESULT flushHr = recorder->FlushPeRecorderForTextureHazardForChild(wireObject);
    if (FAILED(flushHr)) return flushHr;
  }
  return hr32(dxmt9c_texture_unlock_rect(texture, level));
}

class D3D9TextureImpl final : public IDirect3DTexture9 {
  dxmt9::d3d9::pe::PeHotChildHeader hot_{};
  D9CTexture* t_;
  IDirect3DDevice9* device_;
  D3D9PeSurfaceTextureContext* context_;
  const bool recorderLockRequired_;
  DWORD lod_ = 0;
  D3DTEXTUREFILTERTYPE autoGenFilter_ = D3DTEXF_LINEAR;
  bool tracksDefaultPool_ = false;
  std::uint64_t vidmemChargedBytes_ = 0u;
  std::uint32_t localKmtResource_ = 0u;
  void (*destroyKmtResource_)(void*, std::uint32_t) noexcept = nullptr;
  void* kmtResourceCtx_ = nullptr;
  dxmt9::d3d9::pe::TextureRef wireObject_{};
  // T4 (D3D9Ex shared-handle, SYSTEMMEM partial): when non-null this
  // texture aliases caller-owned memory; LockRect (level 0) returns the
  // user pointer directly. Only level 0 is supported here because the
  // partial scope restricts SYSTEMMEM-shared textures to levels == 1.
  void* userMemory_ = nullptr;
  int32_t userMemoryPitch_ = 0;
  std::atomic<DWORD> priorityShadow_{0};
  // Owns one unix D9CSurface handle per resolved mip level and one canonical
  // COM surface wrapper per level (D3D9 subresource identity & delegated
  // refcount contract).
  PeLevelSurfaceCache levelSurfaces_{};
  static constexpr UINT kMaxUmaLockLevels = 16u;
  dxmt9::d3d9::pe::PeSubresourceLockTable<kMaxUmaLockLevels> subresourceLocks_{};
  dxmt9::d3d9::pe::ContainerSubresourceTable<IDirect3DSurface9, 16u> surfaceWrappers_{};
  dxmt9::util::ComPrivateData privateData_{};
  D9CSurfaceDesc level0Desc_{};
  bool level0DescValid_ = false;
  bool isExtendedDevice_ = false;
  DWORD levelCount_ = 0u;
  PeAutogenMipmapState autogenState_;

public:
  D3D9TextureImpl(D9CTexture* t, IDirect3DDevice9* device,
                  D3D9PeSurfaceTextureContext* recorder = nullptr, void* userMemory = nullptr,
                  int32_t userMemoryPitch = 0, const D9CSurfaceDesc* seededDesc = nullptr,
                  DWORD seededLevelCount = 0u,
                  const D9CWireObjectIdentity* seededIdentity = nullptr,
                  std::uint64_t vidmemChargedBytes = 0u, std::uint32_t localKmtResource = 0u,
                  void (*destroyKmtResource)(void*, std::uint32_t) noexcept = nullptr,
                  void* kmtResourceCtx = nullptr)
      : t_(t),
        device_(device),
        context_(recorder),
        recorderLockRequired_(recorder && recorder->RecorderLockRequiredForChild()),
        vidmemChargedBytes_(vidmemChargedBytes),
        localKmtResource_(localKmtResource),
        destroyKmtResource_(destroyKmtResource),
        kmtResourceCtx_(kmtResourceCtx),
        userMemory_(userMemory),
        userMemoryPitch_(userMemoryPitch),
        level0Desc_(seededDesc ? *seededDesc : D9CSurfaceDesc{}),
        level0DescValid_(
            t_ && (seededDesc != nullptr || SUCCEEDED(textureLevelDesc(t_, 0, &level0Desc_)))),
        levelCount_(seededLevelCount != 0u ? seededLevelCount
                                           : (t_ ? dxmt9c_texture_get_level_count(t_) : 0u)),
        autogenState_(level0DescValid_ && (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) != 0u) {
    dxmt9::d3d9::pe::verifyHotChildLayout(static_cast<IDirect3DBaseTexture9*>(this), &hot_);
    hot_.ownerDevice = device;
    hot_.kind = static_cast<std::uint8_t>(D9C_CHUNK_HANDLE_KIND_TEXTURE);
    hot_.flags = (level0DescValid_ && (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) != 0u)
                     ? dxmt9::d3d9::pe::PeHotChildHeader::kFlagAutogenMip
                     : 0u;
    dxmt9::d3d9::pe::publishHotChildVtable(dxmt9::d3d9::pe::peTexture2DVtable,
                                           static_cast<IDirect3DBaseTexture9*>(this));
    if (device_) {
      device_->AddRef();
      isExtendedDevice_ = deviceIsExtended(device_);
    }
    dxmt9::d3d9::pe::cacheWireObjectRef(t_, dxmt9c_texture_get_wire_identity, wireObject_,
                                        seededIdentity);
    hot_.wire = wireObject_;
    tracksDefaultPool_ = level0DescValid_ && level0Desc_.pool == D3DPOOL_DEFAULT;
    if (tracksDefaultPool_ && context_) {
      context_->AddDefaultPoolResourceRefForChild();
    }
  }
  ~D3D9TextureImpl() {
    subresourceLocks_.abortActiveUmaLocks([&]() noexcept {
      if (context_) {
        D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
        context_->AbortPeTextureUmaUploadForChild();
      }
    });
    if (vidmemChargedBytes_ != 0u && context_) {
      context_->ReleaseVidmemBytesForChild(vidmemChargedBytes_);
      vidmemChargedBytes_ = 0u;
    }
    // All subresource surface wrappers delegate AddRef/Release to this
    // container, so no caller holds a reference when refcount reaches zero.
    // Destroy subresource wrappers before releasing the cached unix handles.
    surfaceWrappers_.destroyAll(dxmt9::d3d9::pe::surface_child_detail::destroyPeChildLevelSurface);
    releaseCachedLevelSurfaces(levelSurfaces_, context_);
    if (localKmtResource_ != 0u && destroyKmtResource_) {
      destroyKmtResource_(kmtResourceCtx_, localKmtResource_);
      localKmtResource_ = 0u;
    }
    if (context_) {
      context_->ReleaseUnixHandleDeferredForChild(D9C_CHUNK_HANDLE_KIND_TEXTURE, t_);
    } else {
      dxmt9c_texture_release(t_);
    }
  }

  D9CTexture* raw() const { return t_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  const dxmt9::d3d9::pe::TextureRef& wireObject() const { return wireObject_; }
  PeAutogenMipmapState& autogenState() noexcept { return autogenState_; }
  void markExternallyWritten() noexcept { subresourceLocks_.markAllWritten(); }

  void acquirePrivateRef() noexcept { hot_.acquirePrivate(); }
  void releasePrivateRef() noexcept {
    if (hot_.releasePrivate().destroy) delete this;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    auto* const device = device_;
    auto* const context = context_;
    const bool tracksDefaultPool = tracksDefaultPool_;
    return hot_.acquirePublicWithParents([&]() noexcept {
      if (device) device->AddRef();
      if (tracksDefaultPool && context) context->AddDefaultPoolResourceRefForChild();
    });
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    auto* const device = device_;
    auto* const context = context_;
    const bool tracksDefaultPool = tracksDefaultPool_;
    return hot_.releasePublicWithParents(
        [&]() noexcept {
          if (tracksDefaultPool && context) context->ReleaseDefaultPoolResourceRefForChild();
          if (device) device->Release();
        },
        [this]() noexcept { delete this; });
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DResource9) ||
        IsEqualGUID(riid, IID_IDirect3DBaseTexture9) || IsEqualGUID(riid, IID_IDirect3DTexture9)) {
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
      dxmt9DeviceDebugLog("texture_get_device this=%p -> invalid (device=null)", this);
      return D3DERR_INVALIDCALL;
    }
    device_->AddRef();
    *pp = device_;
    dxmt9DeviceDebugLog("texture_get_device this=%p -> device=%p", this,
                        static_cast<void*>(device_));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, const void* data, DWORD size,
                                           DWORD flags) noexcept override {
    return setPrivateData(privateData_, guid, data, size, flags, "texture", this);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data,
                                           DWORD* size) noexcept override {
    return getPrivateData(privateData_, guid, data, size, "texture", this);
  }
  HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) noexcept override {
    return freePrivateData(privateData_, guid, "texture", this);
  }
  DWORD STDMETHODCALLTYPE SetPriority(DWORD newPriority) noexcept override {
    if (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) {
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
  D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override { return D3DRTYPE_TEXTURE; }
  DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return setTextureLod(context_, recorderLockRequired_, wireObject_, t_, level0Desc_, level0DescValid_, levelCount_,
                         lod_, lod);
  }
  DWORD STDMETHODCALLTYPE GetLOD() noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) ? lod_ : 0;
  }
  DWORD STDMETHODCALLTYPE GetLevelCount() noexcept override { return levelCount_; }
  HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE filter) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return setAutoGenFilter(autoGenFilter_, filter);
  }
  D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return autoGenFilter_;
  }
  void STDMETHODCALLTYPE GenerateMipSubLevels() noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    // Why: Wine oracle dlls/d3d9/texture.c::d3d9_texture_2d_GenerateMipSubLevels
    // -> d3d9_texture_gen_auto_mipmap only regenerates mips when the texture
    // carries D3DUSAGE_AUTOGENMIPMAP (gated via D3D9_TEXTURE_MIPMAP_DIRTY,
    // which is itself set only on AUTOGENMIPMAP textures by
    // d3d9_texture_flag_auto_gen_mipmap). Non-AUTOGENMIPMAP textures are a
    // no-op (Wine emits no WARN here, just returns). The backend
    // dxmt9c_texture_generate_mip_sublevels does not enforce this flag for
    // its internal unlockRect-driven path, so we gate at the COM vtable.
    if (!level0DescValid_ || (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) == 0) return;

    const HRESULT flushHr = flushChildRecorder(context_);
    if (FAILED(flushHr)) return;
    if (SUCCEEDED(hr32(dxmt9c_texture_generate_mip_sublevels(t_)))) autogenState_.settleClean();
  }
  HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC* pD) noexcept override {
    if (!pD) return D3DERR_INVALIDCALL;
    D9CSurfaceDesc sd{};
    HRESULT hr = S_OK;
    if (deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, level, &sd)) {
      hr = S_OK;
    } else {
      hr = hr32(dxmt9c_texture_get_level_desc(t_, level, &sd));
    }
    if (SUCCEEDED(hr)) {
      pD->Format = (D3DFORMAT)sd.format;
      // Wine d3d9: level descriptor is a surface.
      pD->Type = D3DRTYPE_SURFACE;
      pD->Usage = sd.usage;
      pD->Pool = (D3DPOOL)sd.pool;
      pD->MultiSampleType = (D3DMULTISAMPLE_TYPE)sd.multiSampleType;
      pD->MultiSampleQuality = sd.multiSampleQuality;
      pD->Width = sd.width;
      pD->Height = sd.height;
    }
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetSurfaceLevel(UINT level, IDirect3DSurface9** ppS) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!ppS) return D3DERR_INVALIDCALL;
    *ppS = nullptr;
    dxmt9DeviceDebugLog("texture_get_surface_level this=%p level=%u", this, level);
    if (level >= levelCount_) {
      dxmt9DeviceDebugLog("texture_get_surface_level this=%p level=%u -> invalid", this, level);
      return D3DERR_INVALIDCALL;
    }
    if (subresourceLocks_.umaSync.hasPendingUmaUpload) {
      const HRESULT flushHr = flushChildRecorder(context_);
      if (FAILED(flushHr)) return flushHr;
      subresourceLocks_.umaSync.hasPendingUmaUpload = false;
      subresourceLocks_.umaSync.lastUmaUploadSeq = 0u;
    }
    subresourceLocks_.markWritten(level);
    auto* const sharedSlot = subresourceLocks_.slot(level);
    auto* const sharedUmaSync = &subresourceLocks_.umaSync;
    void* const levelUserMemory = (level == 0u) ? userMemory_ : nullptr;
    const UINT levelUserMemoryPitch = (level == 0u) ? userMemoryPitch_ : 0u;
    HRESULT createHr = E_OUTOFMEMORY;
    IDirect3DSurface9* surface = surfaceWrappers_.getOrCreate(
        level,
        [&]() noexcept -> IDirect3DSurface9* {
          if (peLevelSurfaceCacheEnabled()) {
            if (const auto* hit = levelSurfaces_.find(level)) {
              const PeBorrowedSurfaceHandle borrowed{&hit->wire, &hit->desc, hit->descValid};
              return dxmt9::d3d9::pe::surface_child_detail::createPeChildLevelSurface(
                  hit->handle, device_, static_cast<IDirect3DBaseTexture9*>(this), context_, true,
                  levelUserMemory, levelUserMemoryPitch, &wireObject_, level, &borrowed, nullptr,
                  nullptr, nullptr, sharedSlot, sharedUmaSync);
            }
            if (level0DescValid_ && PeLevelSurfaceCache::cacheable(level)) {
              D9CSurfaceDesc derived{};
              if (deriveTextureLevelDesc(true, level0Desc_, levelCount_, level, &derived)) {
                derived.resourceType = D3DRTYPE_SURFACE;
                derived.depth = 1u;
                const PeLazyLevelSurfaceSource lazySource{
                    t_, &levelSurfaces_, &level0Desc_, level, levelCount_, level, derived};
                return dxmt9::d3d9::pe::surface_child_detail::createPeChildLevelSurface(
                    nullptr, device_, static_cast<IDirect3DBaseTexture9*>(this), context_, true,
                    levelUserMemory, levelUserMemoryPitch, &wireObject_, level, nullptr, nullptr,
                    &lazySource, nullptr, sharedSlot, sharedUmaSync);
              }
            }
            bool levelMissing = false;
            const auto* entry = resolveCachedLevelSurface(t_, levelSurfaces_, level, levelMissing,
                                                          level0DescValid_ ? &level0Desc_ : nullptr,
                                                          levelCount_, level);
            if (entry) {
              const PeBorrowedSurfaceHandle borrowed{&entry->wire, &entry->desc, entry->descValid};
              return dxmt9::d3d9::pe::surface_child_detail::createPeChildLevelSurface(
                  entry->handle, device_, static_cast<IDirect3DBaseTexture9*>(this), context_, true,
                  levelUserMemory, levelUserMemoryPitch, &wireObject_, level, &borrowed, nullptr,
                  nullptr, nullptr, sharedSlot, sharedUmaSync);
            }
            if (levelMissing) {
              createHr = D3DERR_INVALIDCALL;
              return nullptr;
            }
          }
          D9CWireObjectIdentity wireId{};
          D9CSurface* s = dxmt9c_texture_get_surface_level(t_, level, &wireId);
          if (!s) {
            createHr = D3DERR_INVALIDCALL;
            return nullptr;
          }
          IDirect3DSurface9* created =
              dxmt9::d3d9::pe::surface_child_detail::createPeChildLevelSurface(
                  s, device_, static_cast<IDirect3DBaseTexture9*>(this), context_, true,
                  levelUserMemory, levelUserMemoryPitch, &wireObject_, level, nullptr, nullptr,
                  nullptr, &wireId, sharedSlot, sharedUmaSync);
          if (!created) {
            dxmt9c_surface_release(s);
          }
          return created;
        },
        dxmt9::d3d9::pe::surface_child_detail::destroyPeChildLevelSurface);
    if (!surface) {
      dxmt9DeviceDebugLog("texture_get_surface_level this=%p level=%u -> failed hr=0x%08x", this,
                          level, static_cast<unsigned>(createHr));
      return createHr;
    }
    surface->AddRef();
    *ppS = surface;
    dxmt9DeviceDebugLog("texture_get_surface_level this=%p level=%u -> surface=%p", this, level,
                        *ppS);
    return S_OK;
  }
  DXMT9_PE_SYNC_COLD_ATTR HRESULT lockRectBridgeSlow(UINT level, D3DLOCKED_RECT* pLR,
                                                     const RECT* pRect, DWORD flags) noexcept {
    if (!pLR) return D3DERR_INVALIDCALL;
    if (level >= levelCount_) return D3DERR_INVALIDCALL;
    auto* const lockSlot = subresourceLocks_.slot(level);
    if (!lockSlot || lockSlot->isBusy()) {
      return D3DERR_INVALIDCALL;
    }
    D9CSurfaceDesc desc{};
    const bool haveDesc =
        deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, level, &desc) ||
        SUCCEEDED(textureLevelDesc(t_, level, &desc));
    const bool isRtOrDs =
        haveDesc && (desc.usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0u;
    const bool isFullExtent = haveDesc && isFullExtentRect(pRect, desc.width, desc.height);
    if (haveDesc && !rectWithinExtents(pRect, desc.width, desc.height)) return D3DERR_INVALIDCALL;
    const bool defaultPoolAllowed =
        !haveDesc || defaultPoolLockAllowed(desc.pool, desc.usage, isExtendedDevice_);
    DWORD sanitizedFlags = flags;
    bool sanitizeOk = true;
    if (haveDesc) {
      sanitizeOk = sanitizeSurfaceLockFlags(sanitizedFlags, desc.pool, desc.usage, isFullExtent);
    } else {
      sanitizedFlags = dxmt9::d3d9::normalizeD3d9LockFlags(sanitizedFlags);
    }
    const bool hasUserMemory = userMemory_ != nullptr && level == 0u;
    const bool umaUploadCompleted =
        subresourceLocks_.umaSync.hasPendingUmaUpload &&
        subresourceLocks_.umaSync.lastUmaUploadSeq != 0u && context_ &&
        context_->CompletedSharedCommandSeqForChild() >= subresourceLocks_.umaSync.lastUmaUploadSeq;
    const dxmt9::d3d9::pe::PeSubresourceLockParams params{
        .kind = dxmt9::d3d9::generated::PeSubresourceKind::Texture2D,
        .hasUserMemory = hasUserMemory,
        .hasWireObject = wireObject_.valid(),
        .haveDesc = haveDesc,
        .isRtOrDs = isRtOrDs,
        .pool = desc.pool,
        .usage = desc.usage,
        .isFullExtent = isFullExtent,
        .sanitizedFlags = static_cast<std::uint32_t>(sanitizedFlags),
        .sanitizeOk = sanitizeOk,
        .defaultPoolAllowed = defaultPoolAllowed,
        .allowUmaFastPath = context_ != nullptr,
        .writableInitialManagedLock =
            context_ != nullptr && dxmt9::d3d9::pe::peHotKnobs.writableInitialManagedLock,
        .umaUploadCompleted = umaUploadCompleted,
        .userMemoryPtr = userMemory_,
        .userMemoryPitch = userMemoryPitch_,
    };
    std::int32_t outPitch = 0;
    void* outBits = nullptr;
    const HRESULT hr = static_cast<HRESULT>(dxmt9::d3d9::pe::executePeSubresourceLock(
        *lockSlot, subresourceLocks_.umaSync, params, outPitch, outBits,
        [&](std::uint32_t, std::int32_t& umaPitch, void*& umaBits,
            PeUmaTexLockSlot& umaSlot) noexcept -> bool {
          if (!context_) return false;
          std::uint32_t rowPitch = 0u;
          std::uint32_t byteSize = 0u;
          bool needsX8 = false;
          if (!computeDirectUmaUploadLayout(static_cast<D3DFORMAT>(desc.format), desc.width,
                                            desc.height, rowPitch, byteSize, needsX8)) {
            return false;
          }
          void* ringPtr = nullptr;
          std::uint32_t ringOffset = 0u;
          if (!context_->TryAcquirePeTextureUmaUploadForChild(byteSize, &ringPtr, ringOffset)) {
            return false;
          }
          umaSlot = PeUmaTexLockSlot{
              .ringPtr = ringPtr,
              .ringOffset = ringOffset,
              .byteSize = byteSize,
              .rowPitch = rowPitch,
              .width = desc.width,
              .height = desc.height,
              .needsX8AlphaFill = needsX8,
          };
          umaPitch = static_cast<std::int32_t>(rowPitch);
          umaBits = ringPtr;
          return true;
        },
        [&](dxmt9::d3d9::generated::PeSubresourceFlushKind flushKind) noexcept -> std::int32_t {
          switch (flushKind) {
            case dxmt9::d3d9::generated::PeSubresourceFlushKind::None:
              return S_OK;
            case dxmt9::d3d9::generated::PeSubresourceFlushKind::FullRecorderFlush:
              return static_cast<std::int32_t>(flushChildRecorder(context_));
            case dxmt9::d3d9::generated::PeSubresourceFlushKind::TextureHazardFlush:
            case dxmt9::d3d9::generated::PeSubresourceFlushKind::SurfaceHazardFlush:
              return context_ ? static_cast<std::int32_t>(
                                    context_->FlushPeRecorderForTextureHazardForChild(wireObject_))
                              : S_OK;
          }
          return S_OK;
        },
        [&](std::uint32_t effFlags, std::int32_t& bridgePitch,
            void*& bridgeBits) noexcept -> std::int32_t {
          dxmt9DeviceDebugLog("texture_lock_rect texture=%p level=%u flags=0x%x rect=%s", this,
                              (unsigned)level, (unsigned)effFlags, pRect ? "<custom>" : "<full>");
          D9CLockedRect lr{};
          D9CRect cr{};
          if (pRect) cr = toR(*pRect);
          const HRESULT lockHr =
              hr32(dxmt9c_texture_lock_rect(t_, level, &lr, pRect ? &cr : nullptr, effFlags));
          if (SUCCEEDED(lockHr)) {
            bridgePitch = lr.pitch;
            bridgeBits = lr.bits;
          } else {
            dxmt9DeviceDebugLog("texture_lock_rect -> hr=0x%08x", (unsigned)lockHr);
          }
          return static_cast<std::int32_t>(lockHr);
        }));
    if (SUCCEEDED(hr)) {
      pLR->Pitch = outPitch;
      pLR->pBits = outBits;
      if (hasUserMemory) {
        dxmt9DeviceDebugLog("texture_lock_rect (user-memory) texture=%p pitch=%d bits=%p", this,
                            userMemoryPitch_, userMemory_);
      } else {
        dxmt9DeviceDebugLog("texture_lock_rect -> pitch=%ld bits=%p", (long)pLR->Pitch, pLR->pBits);
      }
    }
    return hr;
  }

  HRESULT STDMETHODCALLTYPE LockRect(UINT level, D3DLOCKED_RECT* pLR, const RECT* pRect,
                                     DWORD flags) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    auto* const lockSlot = (level < levelCount_) ? subresourceLocks_.slot(level) : nullptr;
    const bool umaUploadCompleted =
        subresourceLocks_.umaSync.hasPendingUmaUpload &&
        subresourceLocks_.umaSync.lastUmaUploadSeq != 0u && context_ &&
        context_->CompletedSharedCommandSeqForChild() >= subresourceLocks_.umaSync.lastUmaUploadSeq;
    const auto nvOutcome = tryPrepareTexture2dLockFastNv(
        level, levelCount_, level0DescValid_, level0Desc_, isExtendedDevice_, wireObject_.valid(),
        context_ != nullptr,
        context_ != nullptr && dxmt9::d3d9::pe::peHotKnobs.writableInitialManagedLock,
        umaUploadCompleted, userMemory_, userMemoryPitch_, lockSlot,
        subresourceLocks_.umaSync.hasPendingUmaUpload, pLR, pRect, flags);
    if (__builtin_expect(nvOutcome.isCommittedLocal(), 0)) {
      return S_OK;
    }
    if (__builtin_expect(nvOutcome.isNeedsCommit(), 1)) {
      void* ringPtr = nullptr;
      std::uint32_t ringOffset = 0u;
      if (context_ && context_->TryAcquirePeTextureUmaUploadForChild(nvOutcome.commit.byteSize,
                                                                     &ringPtr, ringOffset)) {
        lockSlot->umaSlot = PeUmaTexLockSlot{
            .ringPtr = ringPtr,
            .ringOffset = ringOffset,
            .byteSize = nvOutcome.commit.byteSize,
            .rowPitch = nvOutcome.commit.rowPitch,
            .width = nvOutcome.commit.width,
            .height = nvOutcome.commit.height,
            .needsX8AlphaFill = nvOutcome.commit.needsX8AlphaFill,
        };
        lockSlot->transitionTo(dxmt9::d3d9::generated::SubresourceLockTag::UmaLocked,
                               nvOutcome.commit.effectiveFlags, ringPtr);
        pLR->Pitch = static_cast<INT>(nvOutcome.commit.rowPitch);
        pLR->pBits = ringPtr;
        return S_OK;
      }
    } else if (nvOutcome.fallback == dxmt9::d3d9::pe::PeNvTextureLockFallback::InvalidArgs) {
      return D3DERR_INVALIDCALL;
    }
    return lockRectBridgeSlow(level, pLR, pRect, flags);
  }
  HRESULT STDMETHODCALLTYPE UnlockRect(UINT level) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    // Wine d3d9 conformance: Unlock-with-invalid-level returns
    // INVALIDCALL before reaching the recorder flush.
    if (level >= levelCount_) return D3DERR_INVALIDCALL;
    auto* const lockSlot = subresourceLocks_.slot(level);
    if (!lockSlot) return D3DERR_INVALIDCALL;
    const dxmt9::d3d9::pe::PeSubresourceUnlockParams params{
        .kind = dxmt9::d3d9::generated::PeSubresourceKind::Texture2D,
        .hasUserMemory = userMemory_ != nullptr && level == 0u,
        .isLevel0 = level == 0u,
        .pool = level0DescValid_ ? level0Desc_.pool : 0u,
        .useSurfaceHazardFlush = false,
    };
    return static_cast<HRESULT>(dxmt9::d3d9::pe::executePeSubresourceUnlock(
        *lockSlot, subresourceLocks_.umaSync, params,
        [&](const PeUmaTexLockSlot& slot) noexcept -> std::int32_t {
          if (slot.needsX8AlphaFill) {
            fillX8AlphaInPlace(slot.ringPtr, slot.width, slot.height, slot.rowPitch);
          }
          return context_ ? static_cast<std::int32_t>(context_->CommitPeTextureUmaUploadForChild(
                                wireObject_, level, slot.width, slot.height, slot.rowPitch,
                                slot.ringOffset, slot.byteSize))
                          : static_cast<std::int32_t>(D3DERR_INVALIDCALL);
        },
        [&]() noexcept -> std::uint64_t {
          return context_ ? context_->CurrentSharedCommandProducerSeqForChild() : 0u;
        },
        [&](dxmt9::d3d9::generated::PeSubresourceFlushKind flushKind) noexcept -> std::int32_t {
          if (flushKind == dxmt9::d3d9::generated::PeSubresourceFlushKind::None || !context_) {
            return S_OK;
          }
          return static_cast<std::int32_t>(
              context_->FlushPeRecorderForTextureHazardForChild(wireObject_));
        },
        [&]() noexcept -> std::int32_t {
          dxmt9DeviceDebugLog("texture_unlock_rect texture=%p level=%u", this, (unsigned)level);
          const HRESULT unlockHr = hr32(dxmt9c_texture_unlock_rect(t_, level));
          if (FAILED(unlockHr)) {
            dxmt9DeviceDebugLog("texture_unlock_rect -> hr=0x%08x", (unsigned)unlockHr);
          }
          return static_cast<std::int32_t>(unlockHr);
        },
        [&]() noexcept { autogenState_.markDirty(); }));
  }
  HRESULT STDMETHODCALLTYPE AddDirtyRect(const RECT* pRect) noexcept override {
    // Inverted / empty / out-of-bounds rect rejection (Wine d3d9: AddDirtyRect
    // validates rect bounds before recording).
    if (pRect) {
      if (pRect->left < 0 || pRect->top < 0 || pRect->right <= pRect->left ||
          pRect->bottom <= pRect->top) {
        return D3DERR_INVALIDCALL;
      }
      D9CSurfaceDesc desc{};
      const bool haveDesc =
          deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, 0u, &desc) ||
          SUCCEEDED(textureLevelDesc(t_, 0u, &desc));
      if (haveDesc && !rectWithinExtents(pRect, desc.width, desc.height)) {
        return D3DERR_INVALIDCALL;
      }
      // Wine visual.c:19010 (A53): AddDirtyRect on DEFAULT/non-managed
      // textures succeeds as a no-op after bounds validation.
      if (level0DescValid_ && level0Desc_.pool != D3DPOOL_MANAGED &&
          level0Desc_.pool != D3DPOOL_SYSTEMMEM) {
        return S_OK;
      }
      if (context_ && wireObject_.valid()) {
        const HRESULT flushHr = context_->FlushPeRecorderForTextureHazardForChild(wireObject_);
        if (FAILED(flushHr)) return flushHr;
      }
      return hr32(dxmt9c_texture_add_dirty_box(
          t_, 0u, 1u, static_cast<uint32_t>(pRect->left), static_cast<uint32_t>(pRect->top), 0u,
          static_cast<uint32_t>(pRect->right), static_cast<uint32_t>(pRect->bottom), 1u));
    }
    if (level0DescValid_ && level0Desc_.pool != D3DPOOL_MANAGED &&
        level0Desc_.pool != D3DPOOL_SYSTEMMEM) {
      return S_OK;
    }
    if (context_ && wireObject_.valid()) {
      const HRESULT flushHr = context_->FlushPeRecorderForTextureHazardForChild(wireObject_);
      if (FAILED(flushHr)) return flushHr;
    }
    return hr32(dxmt9c_texture_add_dirty_box(t_, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u));
  }
};

/* ── CubeTexture ────────────────────────────────────────────────────────────
 */

class D3D9CubeTextureImpl final : public IDirect3DCubeTexture9 {
  dxmt9::d3d9::pe::PeHotChildHeader hot_{};
  D9CTexture* t_;
  IDirect3DDevice9* device_;
  D3D9PeSurfaceTextureContext* context_;
  const bool recorderLockRequired_;
  DWORD lod_ = 0;
  D3DTEXTUREFILTERTYPE autoGenFilter_ = D3DTEXF_LINEAR;
  bool tracksDefaultPool_ = false;
  dxmt9::d3d9::pe::TextureRef wireObject_{};
  std::atomic<DWORD> priorityShadow_{0};
  // Owns one unix D9CSurface handle per resolved face/level subresource and one
  // canonical COM surface wrapper per subresource.
  PeLevelSurfaceCache levelSurfaces_{};
  static constexpr std::size_t kMaxCubeUmaSlots = 96u;
  dxmt9::d3d9::pe::PeSubresourceLockTable<kMaxCubeUmaSlots> subresourceLocks_{};
  dxmt9::d3d9::pe::ContainerSubresourceTable<IDirect3DSurface9, 96u> surfaceWrappers_{};
  dxmt9::util::ComPrivateData privateData_{};
  D9CSurfaceDesc level0Desc_{};
  bool level0DescValid_ = false;
  bool isExtendedDevice_ = false;
  DWORD levelCount_ = 0u;
  PeAutogenMipmapState autogenState_;

public:
  D3D9CubeTextureImpl(D9CTexture* t, IDirect3DDevice9* device,
                      D3D9PeSurfaceTextureContext* recorder = nullptr,
                      const D9CSurfaceDesc* seededDesc = nullptr, DWORD seededLevelCount = 0u,
                      const D9CWireObjectIdentity* seededIdentity = nullptr)
      : t_(t),
        device_(device),
        context_(recorder),
        recorderLockRequired_(recorder && recorder->RecorderLockRequiredForChild()),
        level0Desc_(seededDesc ? *seededDesc : D9CSurfaceDesc{}),
        level0DescValid_(
            t_ && (seededDesc != nullptr || SUCCEEDED(textureLevelDesc(t_, 0, &level0Desc_)))),
        levelCount_(seededLevelCount != 0u ? seededLevelCount
                                           : (t_ ? dxmt9c_texture_get_level_count(t_) : 0u)),
        autogenState_(level0DescValid_ && (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) != 0u) {
    dxmt9::d3d9::pe::verifyHotChildLayout(static_cast<IDirect3DBaseTexture9*>(this), &hot_);
    hot_.ownerDevice = device;
    hot_.kind = static_cast<std::uint8_t>(D9C_CHUNK_HANDLE_KIND_TEXTURE);
    hot_.flags = (level0DescValid_ && (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) != 0u)
                     ? dxmt9::d3d9::pe::PeHotChildHeader::kFlagAutogenMip
                     : 0u;
    dxmt9::d3d9::pe::publishHotChildVtable(dxmt9::d3d9::pe::peCubeTextureVtable,
                                           static_cast<IDirect3DBaseTexture9*>(this));
    if (device_) {
      device_->AddRef();
      isExtendedDevice_ = deviceIsExtended(device_);
    }
    dxmt9::d3d9::pe::cacheWireObjectRef(t_, dxmt9c_texture_get_wire_identity, wireObject_,
                                        seededIdentity);
    hot_.wire = wireObject_;
    tracksDefaultPool_ = level0DescValid_ && level0Desc_.pool == D3DPOOL_DEFAULT;
    if (tracksDefaultPool_ && context_) {
      context_->AddDefaultPoolResourceRefForChild();
    }
  }
  ~D3D9CubeTextureImpl() {
    subresourceLocks_.abortActiveUmaLocks([&]() noexcept {
      if (context_) {
        D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
        context_->AbortPeTextureUmaUploadForChild();
      }
    });
    // Destroy canonical subresource wrappers before releasing cached unix handles.
    surfaceWrappers_.destroyAll(dxmt9::d3d9::pe::surface_child_detail::destroyPeChildLevelSurface);
    releaseCachedLevelSurfaces(levelSurfaces_, context_);
    if (context_) {
      context_->ReleaseUnixHandleDeferredForChild(D9C_CHUNK_HANDLE_KIND_TEXTURE, t_);
    } else {
      dxmt9c_texture_release(t_);
    }
  }

  D9CTexture* raw() const { return t_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  const dxmt9::d3d9::pe::TextureRef& wireObject() const { return wireObject_; }
  PeAutogenMipmapState& autogenState() noexcept { return autogenState_; }
  void markExternallyWritten() noexcept { subresourceLocks_.markAllWritten(); }

  bool subresourceIndex(D3DCUBEMAP_FACES face, UINT level, UINT& out) const {
    if (static_cast<UINT>(face) >= 6u || level >= levelCount_) {
      return false;
    }
    out = static_cast<UINT>(face) * levelCount_ + level;
    return true;
  }

  void acquirePrivateRef() noexcept { hot_.acquirePrivate(); }
  void releasePrivateRef() noexcept {
    if (hot_.releasePrivate().destroy) delete this;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    auto* const device = device_;
    auto* const context = context_;
    const bool tracksDefaultPool = tracksDefaultPool_;
    return hot_.acquirePublicWithParents([&]() noexcept {
      if (device) device->AddRef();
      if (tracksDefaultPool && context) context->AddDefaultPoolResourceRefForChild();
    });
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    auto* const device = device_;
    auto* const context = context_;
    const bool tracksDefaultPool = tracksDefaultPool_;
    return hot_.releasePublicWithParents(
        [&]() noexcept {
          if (tracksDefaultPool && context) context->ReleaseDefaultPoolResourceRefForChild();
          if (device) device->Release();
        },
        [this]() noexcept { delete this; });
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DResource9) ||
        IsEqualGUID(riid, IID_IDirect3DBaseTexture9) ||
        IsEqualGUID(riid, IID_IDirect3DCubeTexture9)) {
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
      dxmt9DeviceDebugLog("swapchain_get_device this=%p -> invalid (device=null)", this);
      return D3DERR_INVALIDCALL;
    }
    device_->AddRef();
    *pp = device_;
    dxmt9DeviceDebugLog("swapchain_get_device this=%p -> device=%p", this,
                        static_cast<void*>(device_));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, const void* data, DWORD size,
                                           DWORD flags) noexcept override {
    return setPrivateData(privateData_, guid, data, size, flags, "cube", this);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data,
                                           DWORD* size) noexcept override {
    return getPrivateData(privateData_, guid, data, size, "cube", this);
  }
  HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) noexcept override {
    return freePrivateData(privateData_, guid, "cube", this);
  }
  DWORD STDMETHODCALLTYPE SetPriority(DWORD newPriority) noexcept override {
    if (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) {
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
  D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override { return D3DRTYPE_CUBETEXTURE; }
  DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return setTextureLod(context_, recorderLockRequired_, wireObject_, t_, level0Desc_, level0DescValid_, levelCount_,
                         lod_, lod);
  }
  DWORD STDMETHODCALLTYPE GetLOD() noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) ? lod_ : 0;
  }
  DWORD STDMETHODCALLTYPE GetLevelCount() noexcept override { return levelCount_; }
  HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE filter) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return setAutoGenFilter(autoGenFilter_, filter);
  }
  D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return autoGenFilter_;
  }
  void STDMETHODCALLTYPE GenerateMipSubLevels() noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    // Why: Wine oracle dlls/d3d9/texture.c::d3d9_texture_cube_GenerateMipSubLevels
    // shares d3d9_texture_gen_auto_mipmap with the 2D path; the dirty-flag
    // gating only fires for D3DUSAGE_AUTOGENMIPMAP textures. Mirror that
    // contract here before forwarding to the C ABI (which is type-agnostic
    // and would otherwise rebuild mips for any cube with mipLevels > 1).
    if (!level0DescValid_ || (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) == 0) return;

    const HRESULT flushHr = flushChildRecorder(context_);
    if (FAILED(flushHr)) return;
    if (SUCCEEDED(hr32(dxmt9c_texture_generate_mip_sublevels(t_)))) autogenState_.settleClean();
  }
  HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC* pD) noexcept override {
    if (!pD) return D3DERR_INVALIDCALL;
    D9CSurfaceDesc sd{};
    HRESULT hr = S_OK;
    if (deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, level, &sd)) {
      hr = S_OK;
    } else {
      hr = hr32(dxmt9c_texture_get_level_desc(t_, level, &sd));
    }
    if (SUCCEEDED(hr)) {
      pD->Format = (D3DFORMAT)sd.format;
      // Wine d3d9: cube level descriptor is a surface.
      // cube_texture_level_surface_policy.
      pD->Type = D3DRTYPE_SURFACE;
      pD->Usage = sd.usage;
      pD->Pool = (D3DPOOL)sd.pool;
      pD->MultiSampleType = (D3DMULTISAMPLE_TYPE)sd.multiSampleType;
      pD->MultiSampleQuality = sd.multiSampleQuality;
      pD->Width = sd.width;
      pD->Height = sd.height;
    }
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level,
                                              IDirect3DSurface9** ppS) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!ppS) return D3DERR_INVALIDCALL;
    *ppS = nullptr;
    dxmt9DeviceDebugLog("cube_get_surface_level this=%p face=%u level=%u", this,
                        static_cast<unsigned>(face), level);
    UINT idx = 0;
    if (!subresourceIndex(face, level, idx)) {
      dxmt9DeviceDebugLog("cube_get_surface_level this=%p face=%u level=%u -> invalid", this,
                          static_cast<unsigned>(face), level);
      return D3DERR_INVALIDCALL;
    }
    if (subresourceLocks_.umaSync.hasPendingUmaUpload) {
      const HRESULT flushHr = flushChildRecorder(context_);
      if (FAILED(flushHr)) return flushHr;
      subresourceLocks_.umaSync.hasPendingUmaUpload = false;
      subresourceLocks_.umaSync.lastUmaUploadSeq = 0u;
    }
    subresourceLocks_.markWritten(idx);
    auto* const sharedSlot = subresourceLocks_.slot(idx);
    auto* const sharedUmaSync = &subresourceLocks_.umaSync;
    HRESULT createHr = E_OUTOFMEMORY;
    IDirect3DSurface9* surface = surfaceWrappers_.getOrCreate(
        idx,
        [&]() noexcept -> IDirect3DSurface9* {
          if (peLevelSurfaceCacheEnabled()) {
            if (const auto* hit = levelSurfaces_.find(idx)) {
              const PeBorrowedSurfaceHandle borrowed{&hit->wire, &hit->desc, hit->descValid};
              return dxmt9::d3d9::pe::surface_child_detail::createPeChildLevelSurface(
                  hit->handle, device_, static_cast<IDirect3DBaseTexture9*>(this), context_, true,
                  nullptr, 0, &wireObject_, idx, &borrowed, nullptr, nullptr, nullptr, sharedSlot,
                  sharedUmaSync);
            }
            if (level0DescValid_ && PeLevelSurfaceCache::cacheable(idx)) {
              D9CSurfaceDesc derived{};
              if (deriveTextureLevelDesc(true, level0Desc_, levelCount_, level, &derived)) {
                derived.resourceType = D3DRTYPE_SURFACE;
                derived.depth = 1u;
                const PeLazyLevelSurfaceSource lazySource{
                    t_, &levelSurfaces_, &level0Desc_, idx, levelCount_, level, derived};
                return dxmt9::d3d9::pe::surface_child_detail::createPeChildLevelSurface(
                    nullptr, device_, static_cast<IDirect3DBaseTexture9*>(this), context_, true,
                    nullptr, 0, &wireObject_, idx, nullptr, nullptr, &lazySource, nullptr,
                    sharedSlot, sharedUmaSync);
              }
            }
            bool levelMissing = false;
            const auto* entry = resolveCachedLevelSurface(t_, levelSurfaces_, idx, levelMissing,
                                                          level0DescValid_ ? &level0Desc_ : nullptr,
                                                          levelCount_, level);
            if (entry) {
              const PeBorrowedSurfaceHandle borrowed{&entry->wire, &entry->desc, entry->descValid};
              return dxmt9::d3d9::pe::surface_child_detail::createPeChildLevelSurface(
                  entry->handle, device_, static_cast<IDirect3DBaseTexture9*>(this), context_, true,
                  nullptr, 0, &wireObject_, idx, &borrowed, nullptr, nullptr, nullptr, sharedSlot,
                  sharedUmaSync);
            }
            if (levelMissing) {
              createHr = D3DERR_INVALIDCALL;
              return nullptr;
            }
          }
          D9CWireObjectIdentity wireId{};
          D9CSurface* s = dxmt9c_texture_get_surface_level(t_, idx, &wireId);
          if (!s) {
            createHr = D3DERR_INVALIDCALL;
            return nullptr;
          }
          IDirect3DSurface9* created =
              dxmt9::d3d9::pe::surface_child_detail::createPeChildLevelSurface(
                  s, device_, static_cast<IDirect3DBaseTexture9*>(this), context_, true, nullptr, 0,
                  &wireObject_, idx, nullptr, nullptr, nullptr, &wireId, sharedSlot, sharedUmaSync);
          if (!created) {
            dxmt9c_surface_release(s);
          }
          return created;
        },
        dxmt9::d3d9::pe::surface_child_detail::destroyPeChildLevelSurface);
    if (!surface) {
      dxmt9DeviceDebugLog("cube_get_surface_level this=%p face=%u level=%u -> failed hr=0x%08x",
                          this, static_cast<unsigned>(face), level,
                          static_cast<unsigned>(createHr));
      return createHr;
    }
    surface->AddRef();
    *ppS = surface;
    dxmt9DeviceDebugLog("cube_get_surface_level this=%p face=%u level=%u -> surface=%p", this,
                        static_cast<unsigned>(face), level, *ppS);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE LockRect(D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT* pLR,
                                     const RECT* pRect, DWORD flags) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!pLR) return D3DERR_INVALIDCALL;
    UINT idx = 0;
    if (!subresourceIndex(face, level, idx)) return D3DERR_INVALIDCALL;
    auto* const lockSlot = subresourceLocks_.slot(idx);
    if (!lockSlot || lockSlot->isBusy()) return D3DERR_INVALIDCALL;
    D9CSurfaceDesc desc{};
    const bool haveDesc =
        deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, level, &desc) ||
        SUCCEEDED(textureLevelDesc(t_, level, &desc));
    const bool isRtOrDs =
        haveDesc && (desc.usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0u;
    const bool isFullExtent = haveDesc && isFullExtentRect(pRect, desc.width, desc.height);
    if (haveDesc && !rectWithinExtents(pRect, desc.width, desc.height)) return D3DERR_INVALIDCALL;
    const bool defaultPoolAllowed =
        !haveDesc || defaultPoolLockAllowed(desc.pool, desc.usage, isExtendedDevice_);
    DWORD sanitizedFlags = flags;
    bool sanitizeOk = true;
    if (haveDesc) {
      sanitizeOk = sanitizeSurfaceLockFlags(sanitizedFlags, desc.pool, desc.usage, isFullExtent);
    } else {
      sanitizedFlags = dxmt9::d3d9::normalizeD3d9LockFlags(sanitizedFlags);
    }
    const bool umaUploadCompleted =
        subresourceLocks_.umaSync.hasPendingUmaUpload &&
        subresourceLocks_.umaSync.lastUmaUploadSeq != 0u && context_ &&
        context_->CompletedSharedCommandSeqForChild() >= subresourceLocks_.umaSync.lastUmaUploadSeq;
    const dxmt9::d3d9::pe::PeSubresourceLockParams params{
        .kind = dxmt9::d3d9::generated::PeSubresourceKind::CubeFace,
        .hasUserMemory = false,
        .hasWireObject = wireObject_.valid(),
        .haveDesc = haveDesc,
        .isRtOrDs = isRtOrDs,
        .pool = desc.pool,
        .usage = desc.usage,
        .isFullExtent = isFullExtent,
        .sanitizedFlags = static_cast<std::uint32_t>(sanitizedFlags),
        .sanitizeOk = sanitizeOk,
        .defaultPoolAllowed = defaultPoolAllowed,
        .allowUmaFastPath = context_ != nullptr,
        .writableInitialManagedLock = false,
        .umaUploadCompleted = umaUploadCompleted,
    };
    std::int32_t outPitch = 0;
    void* outBits = nullptr;
    const HRESULT hr = static_cast<HRESULT>(dxmt9::d3d9::pe::executePeSubresourceLock(
        *lockSlot, subresourceLocks_.umaSync, params, outPitch, outBits,
        [&](std::uint32_t, std::int32_t& umaPitch, void*& umaBits,
            PeUmaTexLockSlot& umaSlot) noexcept -> bool {
          if (!context_) return false;
          std::uint32_t rowPitch = 0u;
          std::uint32_t byteSize = 0u;
          bool needsX8 = false;
          if (!computeDirectUmaUploadLayout(static_cast<D3DFORMAT>(desc.format), desc.width,
                                            desc.height, rowPitch, byteSize, needsX8)) {
            return false;
          }
          void* ringPtr = nullptr;
          std::uint32_t ringOffset = 0u;
          if (!context_->TryAcquirePeTextureUmaUploadForChild(byteSize, &ringPtr, ringOffset)) {
            return false;
          }
          umaSlot = PeUmaTexLockSlot{
              .ringPtr = ringPtr,
              .ringOffset = ringOffset,
              .byteSize = byteSize,
              .rowPitch = rowPitch,
              .width = desc.width,
              .height = desc.height,
              .needsX8AlphaFill = needsX8,
          };
          umaPitch = static_cast<std::int32_t>(rowPitch);
          umaBits = ringPtr;
          return true;
        },
        [&](dxmt9::d3d9::generated::PeSubresourceFlushKind flushKind) noexcept -> std::int32_t {
          switch (flushKind) {
            case dxmt9::d3d9::generated::PeSubresourceFlushKind::None:
              return S_OK;
            case dxmt9::d3d9::generated::PeSubresourceFlushKind::FullRecorderFlush:
              return static_cast<std::int32_t>(flushChildRecorder(context_));
            case dxmt9::d3d9::generated::PeSubresourceFlushKind::TextureHazardFlush:
            case dxmt9::d3d9::generated::PeSubresourceFlushKind::SurfaceHazardFlush:
              return context_ ? static_cast<std::int32_t>(
                                    context_->FlushPeRecorderForTextureHazardForChild(wireObject_))
                              : S_OK;
          }
          return S_OK;
        },
        [&](std::uint32_t effFlags, std::int32_t& bridgePitch,
            void*& bridgeBits) noexcept -> std::int32_t {
          D9CLockedRect lr{};
          D9CRect cr{};
          if (pRect) cr = toR(*pRect);
          const HRESULT lockHr =
              hr32(dxmt9c_texture_lock_rect(t_, idx, &lr, pRect ? &cr : nullptr, effFlags));
          if (SUCCEEDED(lockHr)) {
            bridgePitch = lr.pitch;
            bridgeBits = lr.bits;
          }
          return static_cast<std::int32_t>(lockHr);
        }));
    if (SUCCEEDED(hr)) {
      pLR->Pitch = outPitch;
      pLR->pBits = outBits;
    }
    return hr;
  }
  HRESULT STDMETHODCALLTYPE UnlockRect(D3DCUBEMAP_FACES face, UINT level) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    UINT idx = 0;
    if (!subresourceIndex(face, level, idx)) return D3DERR_INVALIDCALL;
    auto* const lockSlot = subresourceLocks_.slot(idx);
    if (!lockSlot) return D3DERR_INVALIDCALL;
    const dxmt9::d3d9::pe::PeSubresourceUnlockParams params{
        .kind = dxmt9::d3d9::generated::PeSubresourceKind::CubeFace,
        .hasUserMemory = false,
        .isLevel0 = level == 0u,
        .pool = level0DescValid_ ? level0Desc_.pool : 0u,
        .useSurfaceHazardFlush = false,
    };
    return static_cast<HRESULT>(dxmt9::d3d9::pe::executePeSubresourceUnlock(
        *lockSlot, subresourceLocks_.umaSync, params,
        [&](const PeUmaTexLockSlot& slot) noexcept -> std::int32_t {
          if (slot.needsX8AlphaFill) {
            fillX8AlphaInPlace(slot.ringPtr, slot.width, slot.height, slot.rowPitch);
          }
          return context_ ? static_cast<std::int32_t>(context_->CommitPeTextureUmaUploadForChild(
                                wireObject_, idx, slot.width, slot.height, slot.rowPitch,
                                slot.ringOffset, slot.byteSize))
                          : static_cast<std::int32_t>(D3DERR_INVALIDCALL);
        },
        [&]() noexcept -> std::uint64_t {
          return context_ ? context_->CurrentSharedCommandProducerSeqForChild() : 0u;
        },
        [&](dxmt9::d3d9::generated::PeSubresourceFlushKind flushKind) noexcept -> std::int32_t {
          if (flushKind == dxmt9::d3d9::generated::PeSubresourceFlushKind::None || !context_) {
            return S_OK;
          }
          return static_cast<std::int32_t>(
              context_->FlushPeRecorderForTextureHazardForChild(wireObject_));
        },
        [&]() noexcept -> std::int32_t { return dxmt9c_texture_unlock_rect(t_, idx); },
        [&]() noexcept { autogenState_.markDirty(); }));
  }
  HRESULT STDMETHODCALLTYPE AddDirtyRect(D3DCUBEMAP_FACES face,
                                         const RECT* pRect) noexcept override {
    if (static_cast<UINT>(face) >= 6u) return D3DERR_INVALIDCALL;
    D9CSurfaceDesc desc{};
    const bool haveDesc =
        deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, 0u, &desc) ||
        SUCCEEDED(textureLevelDesc(t_, 0u, &desc));
    if (haveDesc) {
      if (pRect && !rectWithinExtents(pRect, desc.width, desc.height)) {
        return D3DERR_INVALIDCALL;
      }
    }
    // Wine visual.c:19010 (A53): succeed as a no-op on non-managed pools.
    if (level0DescValid_ && level0Desc_.pool != D3DPOOL_MANAGED &&
        level0Desc_.pool != D3DPOOL_SYSTEMMEM) {
      return S_OK;
    }
    if (context_ && wireObject_.valid()) {
      const HRESULT flushHr = context_->FlushPeRecorderForTextureHazardForChild(wireObject_);
      if (FAILED(flushHr)) return flushHr;
    }
    if (pRect) {
      return hr32(dxmt9c_texture_add_dirty_box(
          t_, static_cast<uint32_t>(face), 1u, static_cast<uint32_t>(pRect->left),
          static_cast<uint32_t>(pRect->top), 0u, static_cast<uint32_t>(pRect->right),
          static_cast<uint32_t>(pRect->bottom), 1u));
    }
    return hr32(
        dxmt9c_texture_add_dirty_box(t_, static_cast<uint32_t>(face), 0u, 0u, 0u, 0u, 0u, 0u, 0u));
  }
};

/* ── Volume ─────────────────────────────────────────────────────────────────
 */

class D3D9VolumeImpl final : public IDirect3DVolume9 {
  D9CTexture* t_;
  IDirect3DDevice9* device_;
  IUnknown* container_;
  D3D9PeSurfaceTextureContext* context_;
  const bool recorderLockRequired_;
  UINT level_;
  bool isExtendedDevice_ = false;
  dxmt9::d3d9::pe::TextureRef wireObject_{};
  dxmt9::util::ComPrivateData privateData_{};

public:
  // Owned exclusively by D3D9VolumeTextureImpl; per D3D9 COM rules,
  // AddRef/Release delegate to `container_` and the subresource does not hold
  // independent device, texture, or default-pool references.
  D3D9VolumeImpl(D9CTexture* t, IDirect3DDevice9* device, IUnknown* container,
                 D3D9PeSurfaceTextureContext* recorder, UINT level,
                 const dxmt9::d3d9::pe::TextureRef& ownerWireObject)
      : t_(t),
        device_(device),
        container_(container),
        context_(recorder),
        recorderLockRequired_(recorder && recorder->RecorderLockRequiredForChild()),
        level_(level),
        wireObject_(ownerWireObject) {
    if (device_) {
      isExtendedDevice_ = deviceIsExtended(device_);
    }
  }
  ~D3D9VolumeImpl() = default;

  ULONG STDMETHODCALLTYPE AddRef() noexcept override { return container_->AddRef(); }
  ULONG STDMETHODCALLTYPE Release() noexcept override { return container_->Release(); }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DVolume9)) {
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
      return D3DERR_INVALIDCALL;
    }
    device_->AddRef();
    *pp = device_;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, const void* data, DWORD size,
                                           DWORD flags) noexcept override {
    return setPrivateData(privateData_, guid, data, size, flags, "volume-level", this);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data,
                                           DWORD* size) noexcept override {
    return getPrivateData(privateData_, guid, data, size, "volume-level", this);
  }
  HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) noexcept override {
    return freePrivateData(privateData_, guid, "volume-level", this);
  }
  HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (!container_) {
      *ppv = nullptr;
      return D3DERR_INVALIDCALL;
    }
    return container_->QueryInterface(riid, ppv);
  }
  HRESULT STDMETHODCALLTYPE GetDesc(D3DVOLUME_DESC* pD) noexcept override {
    if (!pD) return D3DERR_INVALIDCALL;
    D9CSurfaceDesc sd{};
    const HRESULT hr = hr32(dxmt9c_texture_get_level_desc(t_, level_, &sd));
    if (FAILED(hr)) return hr;
    pD->Format = static_cast<D3DFORMAT>(sd.format);
    pD->Type = D3DRTYPE_VOLUME;
    pD->Usage = sd.usage;
    pD->Pool = static_cast<D3DPOOL>(sd.pool);
    pD->Width = sd.width;
    pD->Height = sd.height;
    pD->Depth = sd.depth;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE LockBox(D3DLOCKED_BOX* locked, const D3DBOX* box,
                                    DWORD flags) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!locked) return D3DERR_INVALIDCALL;
    D9CSurfaceDesc desc{};
    if (SUCCEEDED(textureLevelDesc(t_, level_, &desc))) {
      if (!boxWithinExtents(box, desc.width, desc.height, desc.depth)) return D3DERR_INVALIDCALL;
      if (!defaultPoolLockAllowed(desc.pool, desc.usage, isExtendedDevice_)) {
        return D3DERR_INVALIDCALL;
      }
      if (!sanitizeSurfaceLockFlags(flags, desc.pool, desc.usage,
                                    isFullExtentBox(box, desc.width, desc.height, desc.depth))) {
        return D3DERR_INVALIDCALL;
      }
    } else {
      flags = dxmt9::d3d9::normalizeD3d9LockFlags(flags);
    }
    const HRESULT hr = lockTextureBox(t_, level_, locked, box, flags, wireObject_, context_);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE UnlockBox() noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    const HRESULT hr = unlockTextureBox(t_, level_, wireObject_, context_);

    return hr;
  }
};

/* ── VolumeTexture ──────────────────────────────────────────────────────────
 */

class D3D9VolumeTextureImpl final : public IDirect3DVolumeTexture9 {
  dxmt9::d3d9::pe::PeHotChildHeader hot_{};
  D9CTexture* t_;
  IDirect3DDevice9* device_;
  D3D9PeSurfaceTextureContext* context_;
  const bool recorderLockRequired_;
  DWORD lod_ = 0;
  D3DTEXTUREFILTERTYPE autoGenFilter_ = D3DTEXF_LINEAR;
  bool tracksDefaultPool_ = false;
  dxmt9::d3d9::pe::TextureRef wireObject_{};
  std::atomic<DWORD> priorityShadow_{0};
  dxmt9::d3d9::pe::ContainerSubresourceTable<D3D9VolumeImpl, 16u> volumeWrappers_{};
  dxmt9::util::ComPrivateData privateData_{};
  D9CSurfaceDesc level0Desc_{};
  bool level0DescValid_ = false;
  bool isExtendedDevice_ = false;
  DWORD levelCount_ = 0u;
  PeAutogenMipmapState autogenState_;

public:
  D3D9VolumeTextureImpl(D9CTexture* t, IDirect3DDevice9* device,
                        D3D9PeSurfaceTextureContext* recorder = nullptr,
                        const D9CSurfaceDesc* seededDesc = nullptr, DWORD seededLevelCount = 0u,
                        const D9CWireObjectIdentity* seededIdentity = nullptr)
      : t_(t),
        device_(device),
        context_(recorder),
        recorderLockRequired_(recorder && recorder->RecorderLockRequiredForChild()),
        level0Desc_(seededDesc ? *seededDesc : D9CSurfaceDesc{}),
        level0DescValid_(
            t_ && (seededDesc != nullptr || SUCCEEDED(textureLevelDesc(t_, 0, &level0Desc_)))),
        levelCount_(seededLevelCount != 0u ? seededLevelCount
                                           : (t_ ? dxmt9c_texture_get_level_count(t_) : 0u)),
        autogenState_(level0DescValid_ && (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) != 0u) {
    dxmt9::d3d9::pe::verifyHotChildLayout(static_cast<IDirect3DBaseTexture9*>(this), &hot_);
    hot_.ownerDevice = device;
    hot_.kind = static_cast<std::uint8_t>(D9C_CHUNK_HANDLE_KIND_TEXTURE);
    hot_.flags = (level0DescValid_ && (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) != 0u)
                     ? dxmt9::d3d9::pe::PeHotChildHeader::kFlagAutogenMip
                     : 0u;
    dxmt9::d3d9::pe::publishHotChildVtable(dxmt9::d3d9::pe::peVolumeTextureVtable,
                                           static_cast<IDirect3DBaseTexture9*>(this));
    if (device_) {
      device_->AddRef();
      isExtendedDevice_ = deviceIsExtended(device_);
    }
    dxmt9::d3d9::pe::cacheWireObjectRef(t_, dxmt9c_texture_get_wire_identity, wireObject_,
                                        seededIdentity);
    hot_.wire = wireObject_;
    tracksDefaultPool_ = level0DescValid_ && level0Desc_.pool == D3DPOOL_DEFAULT;
    if (tracksDefaultPool_ && context_) {
      context_->AddDefaultPoolResourceRefForChild();
    }
  }
  ~D3D9VolumeTextureImpl() {
    volumeWrappers_.destroyAll([](D3D9VolumeImpl* volume) noexcept { delete volume; });
    if (context_) {
      context_->ReleaseUnixHandleDeferredForChild(D9C_CHUNK_HANDLE_KIND_TEXTURE, t_);
    } else {
      dxmt9c_texture_release(t_);
    }
  }

  D9CTexture* raw() const { return t_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  const dxmt9::d3d9::pe::TextureRef& wireObject() const { return wireObject_; }
  PeAutogenMipmapState& autogenState() noexcept { return autogenState_; }

  void acquirePrivateRef() noexcept { hot_.acquirePrivate(); }
  void releasePrivateRef() noexcept {
    if (hot_.releasePrivate().destroy) delete this;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    auto* const device = device_;
    auto* const context = context_;
    const bool tracksDefaultPool = tracksDefaultPool_;
    return hot_.acquirePublicWithParents([&]() noexcept {
      if (device) device->AddRef();
      if (tracksDefaultPool && context) context->AddDefaultPoolResourceRefForChild();
    });
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    auto* const device = device_;
    auto* const context = context_;
    const bool tracksDefaultPool = tracksDefaultPool_;
    return hot_.releasePublicWithParents(
        [&]() noexcept {
          if (tracksDefaultPool && context) context->ReleaseDefaultPoolResourceRefForChild();
          if (device) device->Release();
        },
        [this]() noexcept { delete this; });
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DResource9) ||
        IsEqualGUID(riid, IID_IDirect3DBaseTexture9) ||
        IsEqualGUID(riid, IID_IDirect3DVolumeTexture9)) {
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
      dxmt9DeviceDebugLog("stateblock_get_device this=%p -> invalid (device=null)", this);
      return D3DERR_INVALIDCALL;
    }
    device_->AddRef();
    *pp = device_;
    dxmt9DeviceDebugLog("stateblock_get_device this=%p -> device=%p", this,
                        static_cast<void*>(device_));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, const void* data, DWORD size,
                                           DWORD flags) noexcept override {
    return setPrivateData(privateData_, guid, data, size, flags, "volume", this);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data,
                                           DWORD* size) noexcept override {
    return getPrivateData(privateData_, guid, data, size, "volume", this);
  }
  HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) noexcept override {
    return freePrivateData(privateData_, guid, "volume", this);
  }
  DWORD STDMETHODCALLTYPE SetPriority(DWORD newPriority) noexcept override {
    if (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) {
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
  D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override { return D3DRTYPE_VOLUMETEXTURE; }
  DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return setTextureLod(context_, recorderLockRequired_, wireObject_, t_, level0Desc_, level0DescValid_, levelCount_,
                         lod_, lod);
  }
  DWORD STDMETHODCALLTYPE GetLOD() noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) ? lod_ : 0;
  }
  DWORD STDMETHODCALLTYPE GetLevelCount() noexcept override { return levelCount_; }
  HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE filter) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return setAutoGenFilter(autoGenFilter_, filter);
  }
  D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    return autoGenFilter_;
  }
  void STDMETHODCALLTYPE GenerateMipSubLevels() noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    // Why: Wine oracle dlls/d3d9/texture.c::d3d9_texture_volume_GenerateMipSubLevels
    // shares the same d3d9_texture_gen_auto_mipmap path as the 2D and cube
    // variants. Volume textures honour the D3DUSAGE_AUTOGENMIPMAP gate
    // identically; non-AUTOGENMIPMAP volume textures are a no-op.
    if (!level0DescValid_ || (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) == 0) return;

    const HRESULT flushHr = flushChildRecorder(context_);
    if (FAILED(flushHr)) return;
    if (SUCCEEDED(hr32(dxmt9c_texture_generate_mip_sublevels(t_)))) autogenState_.settleClean();
  }
  HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DVOLUME_DESC* pD) noexcept override {
    if (!pD) return D3DERR_INVALIDCALL;
    D9CSurfaceDesc sd{};
    HRESULT hr = S_OK;
    if (deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, level, &sd)) {
      hr = S_OK;
    } else {
      hr = hr32(dxmt9c_texture_get_level_desc(t_, level, &sd));
    }
    if (FAILED(hr)) return hr;
    pD->Format = static_cast<D3DFORMAT>(sd.format);
    pD->Type = D3DRTYPE_VOLUME;
    pD->Usage = sd.usage;
    pD->Pool = static_cast<D3DPOOL>(sd.pool);
    pD->Width = sd.width;
    pD->Height = sd.height;
    pD->Depth = sd.depth;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetVolumeLevel(UINT level,
                                           IDirect3DVolume9** ppVolume) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!ppVolume) return D3DERR_INVALIDCALL;
    *ppVolume = nullptr;
    if (level >= levelCount_) return D3DERR_INVALIDCALL;
    D3D9VolumeImpl* volume = volumeWrappers_.getOrCreate(
        level,
        [&]() noexcept -> D3D9VolumeImpl* {
          return peNewNoexcept<D3D9VolumeImpl>(
              t_, device_, static_cast<IDirect3DBaseTexture9*>(this), context_, level, wireObject_);
        },
        [](D3D9VolumeImpl* v) noexcept { delete v; });
    if (!volume) return E_OUTOFMEMORY;
    volume->AddRef();
    *ppVolume = volume;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE LockBox(UINT level, D3DLOCKED_BOX* locked, const D3DBOX* box,
                                    DWORD flags) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (!locked) return D3DERR_INVALIDCALL;
    if (level >= levelCount_) return D3DERR_INVALIDCALL;
    // Wine d3d9 conformance:
    //  - check_volume_lock_policy: reject inverted/out-of-bounds box
    //    and D3DLOCK_DISCARD on non-dynamic volume.
    //  - volume_block_lock_layout: D3DLOCK_READONLY on DEFAULT pool
    //    volume is rejected with INVALIDCALL.
    {
      D9CSurfaceDesc desc{};
      const bool haveDesc =
          deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, level, &desc) ||
          SUCCEEDED(textureLevelDesc(t_, level, &desc));
      if (haveDesc) {
        if (!boxWithinExtents(box, desc.width, desc.height, desc.depth)) return D3DERR_INVALIDCALL;
        if (!defaultPoolLockAllowed(desc.pool, desc.usage, isExtendedDevice_)) {
          return D3DERR_INVALIDCALL;
        }
        if (!sanitizeSurfaceLockFlags(flags, desc.pool, desc.usage,
                                      isFullExtentBox(box, desc.width, desc.height, desc.depth))) {
          return D3DERR_INVALIDCALL;
        }
      } else {
        flags = dxmt9::d3d9::normalizeD3d9LockFlags(flags);
      }
    }
    const HRESULT hr = lockTextureBox(t_, level, locked, box, flags, wireObject_, context_);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE UnlockBox(UINT level) noexcept override {
    D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
    if (level >= levelCount_) return D3DERR_INVALIDCALL;
    const HRESULT hr = unlockTextureBox(t_, level, wireObject_, context_);
    if (SUCCEEDED(hr) && level == 0u) autogenState_.markDirty();

    return hr;
  }
  HRESULT STDMETHODCALLTYPE AddDirtyBox(const D3DBOX* pBox) noexcept override {
    if (pBox) {
      if (pBox->Right <= pBox->Left || pBox->Bottom <= pBox->Top || pBox->Back <= pBox->Front) {
        return D3DERR_INVALIDCALL;
      }
      D9CSurfaceDesc desc{};
      const bool haveDesc =
          deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, 0u, &desc) ||
          SUCCEEDED(textureLevelDesc(t_, 0u, &desc));
      if (haveDesc && !boxWithinExtents(pBox, desc.width, desc.height, desc.depth)) {
        return D3DERR_INVALIDCALL;
      }
      // Wine visual.c:19010 (A53): succeed as a no-op on non-managed pools.
      if (level0DescValid_ && level0Desc_.pool != D3DPOOL_MANAGED &&
          level0Desc_.pool != D3DPOOL_SYSTEMMEM) {
        return S_OK;
      }
      if (context_ && wireObject_.valid()) {
        const HRESULT flushHr = context_->FlushPeRecorderForTextureHazardForChild(wireObject_);
        if (FAILED(flushHr)) return flushHr;
      }
      return hr32(dxmt9c_texture_add_dirty_box(
          t_, 0u, 1u, static_cast<uint32_t>(pBox->Left), static_cast<uint32_t>(pBox->Top),
          static_cast<uint32_t>(pBox->Front), static_cast<uint32_t>(pBox->Right),
          static_cast<uint32_t>(pBox->Bottom), static_cast<uint32_t>(pBox->Back)));
    }
    if (level0DescValid_ && level0Desc_.pool != D3DPOOL_MANAGED &&
        level0Desc_.pool != D3DPOOL_SYSTEMMEM) {
      return S_OK;
    }
    if (context_ && wireObject_.valid()) {
      const HRESULT flushHr = context_->FlushPeRecorderForTextureHazardForChild(wireObject_);
      if (FAILED(flushHr)) return flushHr;
    }
    return hr32(dxmt9c_texture_add_dirty_box(t_, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u));
  }
};

namespace {

template <typename Impl>
Impl* validatedPeTextureImpl(IDirect3DBaseTexture9* texture,
                             const std::atomic<const void*>& cachedVtable) noexcept {
  const void* vptr = *reinterpret_cast<const void* const*>(texture);
  const void* expected = dxmt9::d3d9::pe::loadImmutableOncePtr(cachedVtable);
  Impl* impl =
      (vptr && vptr == expected) ? static_cast<Impl*>(texture) : dynamic_cast<Impl*>(texture);
  return impl && static_cast<IDirect3DBaseTexture9*>(impl) == texture ? impl : nullptr;
}

template <typename Fn>
bool withPeAutogenTexture(IDirect3DBaseTexture9* texture, Fn&& fn) noexcept {
  if (!texture) return false;
  const void* vptr = *reinterpret_cast<const void* const*>(texture);
  if (vptr && vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peTexture2DVtable)) {
    fn(*static_cast<D3D9TextureImpl*>(texture));
    return true;
  }
  if (vptr && vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peCubeTextureVtable)) {
    fn(*static_cast<D3D9CubeTextureImpl*>(texture));
    return true;
  }
  if (vptr &&
      vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVolumeTextureVtable)) {
    fn(*static_cast<D3D9VolumeTextureImpl*>(texture));
    return true;
  }
  if (auto* impl =
          validatedPeTextureImpl<D3D9TextureImpl>(texture, dxmt9::d3d9::pe::peTexture2DVtable)) {
    fn(*impl);
    return true;
  }
  if (auto* impl = validatedPeTextureImpl<D3D9CubeTextureImpl>(
          texture, dxmt9::d3d9::pe::peCubeTextureVtable)) {
    fn(*impl);
    return true;
  }
  if (auto* impl = validatedPeTextureImpl<D3D9VolumeTextureImpl>(
          texture, dxmt9::d3d9::pe::peVolumeTextureVtable)) {
    fn(*impl);
    return true;
  }
  return false;
}

}  // namespace

bool D3D9PeAnyAutogenTextureCreated() noexcept {
  return anyPeAutogenTextureCreated.load(std::memory_order_acquire);
}

bool D3D9PeGetDirtyAutogenTexture(IDirect3DBaseTexture9* texture, D9CTexture** out) noexcept {
  if (out) *out = nullptr;
  if (!out || !D3D9PeAnyAutogenTextureCreated()) return false;
  bool dirty = false;
  withPeAutogenTexture(texture, [&](auto& impl) noexcept {
    if (impl.autogenState().value.generationRequired()) {
      *out = impl.raw();
      dirty = *out != nullptr;
    }
  });
  return dirty;
}

void D3D9PeSetAutogenTextureClean(IDirect3DBaseTexture9* texture) noexcept {
  if (!D3D9PeAnyAutogenTextureCreated()) return;
  withPeAutogenTexture(texture, [](auto& impl) noexcept { impl.autogenState().settleClean(); });
}

void D3D9PeMarkSurfaceAutogenDirty(IDirect3DSurface9* surface) noexcept {
  if (!D3D9PeAnyAutogenTextureCreated()) return;
  auto* container = dxmt9::d3d9::pe::surface_child_detail::getPeSurfaceTextureContainer(surface);
  if (!container) return;
  withPeAutogenTexture(container,
                       [](auto& texture) noexcept { texture.autogenState().markDirty(); });
}

bool D3D9PeSurfaceHasAutogenTexture(IDirect3DSurface9* surface) noexcept {
  if (!surface || !D3D9PeAnyAutogenTextureCreated()) return false;
  auto* container = dxmt9::d3d9::pe::surface_child_detail::getPeSurfaceTextureContainer(surface);
  if (!container) return false;
  bool hasAutogen = false;
  withPeAutogenTexture(container, [&](auto& texture) noexcept {
    hasAutogen = texture.autogenState().value.enabled;
  });
  return hasAutogen;
}

void D3D9PeMarkTextureExternallyWritten(IDirect3DBaseTexture9* texture) noexcept {
  if (!texture) return;
  const void* vptr = *reinterpret_cast<const void* const*>(texture);
  if (vptr && vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peTexture2DVtable)) {
    static_cast<D3D9TextureImpl*>(texture)->markExternallyWritten();
    return;
  }
  if (vptr && vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peCubeTextureVtable)) {
    static_cast<D3D9CubeTextureImpl*>(texture)->markExternallyWritten();
    return;
  }
  if (auto* tex2d =
          validatedPeTextureImpl<D3D9TextureImpl>(texture, dxmt9::d3d9::pe::peTexture2DVtable)) {
    tex2d->markExternallyWritten();
  } else if (auto* cube = validatedPeTextureImpl<D3D9CubeTextureImpl>(
                 texture, dxmt9::d3d9::pe::peCubeTextureVtable)) {
    cube->markExternallyWritten();
  }
}

IDirect3DTexture9* CreatePeTexture(D9CTexture* texture, IDirect3DDevice9* device,
                                   D3D9PeSurfaceTextureContext* recorder, void* userMemory,
                                   int32_t userMemoryPitch, const D9CSurfaceDesc* seededDesc,
                                   DWORD seededLevelCount,
                                   const D9CWireObjectIdentity* seededIdentity,
                                   std::uint64_t vidmemChargedBytes, std::uint32_t localKmtResource,
                                   void (*destroyKmtResource)(void*, std::uint32_t) noexcept,
                                   void* kmtResourceCtx) noexcept {
  return peNewNoexcept<D3D9TextureImpl>(
      texture, device, recorder, userMemory, userMemoryPitch, seededDesc, seededLevelCount,
      seededIdentity, vidmemChargedBytes, localKmtResource, destroyKmtResource, kmtResourceCtx);
}

IDirect3DVolumeTexture9* CreatePeVolumeTexture(
    D9CTexture* texture, IDirect3DDevice9* device, D3D9PeSurfaceTextureContext* recorder,
    const D9CSurfaceDesc* seededDesc, DWORD seededLevelCount,
    const D9CWireObjectIdentity* seededIdentity) noexcept {
  return peNewNoexcept<D3D9VolumeTextureImpl>(texture, device, recorder, seededDesc,
                                              seededLevelCount, seededIdentity);
}

IDirect3DCubeTexture9* CreatePeCubeTexture(D9CTexture* texture, IDirect3DDevice9* device,
                                           D3D9PeSurfaceTextureContext* recorder,
                                           const D9CSurfaceDesc* seededDesc, DWORD seededLevelCount,
                                           const D9CWireObjectIdentity* seededIdentity) noexcept {
  return peNewNoexcept<D3D9CubeTextureImpl>(texture, device, recorder, seededDesc, seededLevelCount,
                                            seededIdentity);
}

namespace {
template <typename Impl>
HRESULT validateTextureImpl(Impl* impl, IDirect3DBaseTexture9* object,
                            const void* expectedOwnerDevice,
                            dxmt9::d3d9::pe::PeConcreteObjectKind kind,
                            D3D9PeValidatedTexture* out) noexcept {
  if (!impl || static_cast<IDirect3DBaseTexture9*>(impl) != object) {
    return D3DERR_INVALIDCALL;
  }
  const auto& wire = impl->wireObject();
  const dxmt9::d3d9::pe::PeConcreteMemberIdentity identity{
      .kind = kind,
      .ownerDevice = impl->ownerDevice(),
      .publicIdentity = static_cast<IDirect3DBaseTexture9*>(impl),
      .wireIdentity = wire.identity,
  };
  if (!dxmt9::d3d9::pe::validateConcreteMemberIdentity(identity, kind, expectedOwnerDevice,
                                                       object)) {
    return D3DERR_INVALIDCALL;
  }
  D3D9PeValidatedObjectWriter::assign(out, object, expectedOwnerDevice, impl->raw(), wire,
                                      impl->autogenState().value.enabled ? 1u : 0u, kind);
  return S_OK;
}
}  // namespace

HRESULT D3D9PeValidateTexture(IDirect3DBaseTexture9* object, const void* expectedOwnerDevice,
                              D3D9PeValidatedTexture* out) noexcept {
  D3D9PeValidatedObjectWriter::clear(out);
  if (!object) return S_OK;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  if (vptr && vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peTexture2DVtable)) {
    return validateTextureImpl(static_cast<D3D9TextureImpl*>(object), object, expectedOwnerDevice,
                               dxmt9::d3d9::pe::PeConcreteObjectKind::Texture2D, out);
  }
  if (vptr && vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peCubeTextureVtable)) {
    return validateTextureImpl(static_cast<D3D9CubeTextureImpl*>(object), object,
                               expectedOwnerDevice,
                               dxmt9::d3d9::pe::PeConcreteObjectKind::CubeTexture, out);
  }
  if (vptr &&
      vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVolumeTextureVtable)) {
    return validateTextureImpl(static_cast<D3D9VolumeTextureImpl*>(object), object,
                               expectedOwnerDevice,
                               dxmt9::d3d9::pe::PeConcreteObjectKind::VolumeTexture, out);
  }
  if (auto* tex2d = dynamic_cast<D3D9TextureImpl*>(object)) {
    return validateTextureImpl(tex2d, object, expectedOwnerDevice,
                               dxmt9::d3d9::pe::PeConcreteObjectKind::Texture2D, out);
  }
  if (auto* cube = dynamic_cast<D3D9CubeTextureImpl*>(object)) {
    return validateTextureImpl(cube, object, expectedOwnerDevice,
                               dxmt9::d3d9::pe::PeConcreteObjectKind::CubeTexture, out);
  }
  if (auto* vol = dynamic_cast<D3D9VolumeTextureImpl*>(object)) {
    return validateTextureImpl(vol, object, expectedOwnerDevice,
                               dxmt9::d3d9::pe::PeConcreteObjectKind::VolumeTexture, out);
  }
  return D3DERR_INVALIDCALL;
}

void D3D9PeAcquirePrivateTexture(IDirect3DBaseTexture9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  if (vptr && vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peTexture2DVtable)) {
    static_cast<D3D9TextureImpl*>(object)->acquirePrivateRef();
    return;
  }
  if (vptr && vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peCubeTextureVtable)) {
    static_cast<D3D9CubeTextureImpl*>(object)->acquirePrivateRef();
    return;
  }
  if (vptr &&
      vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVolumeTextureVtable)) {
    static_cast<D3D9VolumeTextureImpl*>(object)->acquirePrivateRef();
    return;
  }
  if (auto* tex2d = dynamic_cast<D3D9TextureImpl*>(object)) {
    tex2d->acquirePrivateRef();
  } else if (auto* cube = dynamic_cast<D3D9CubeTextureImpl*>(object)) {
    cube->acquirePrivateRef();
  } else if (auto* vol = dynamic_cast<D3D9VolumeTextureImpl*>(object)) {
    vol->acquirePrivateRef();
  } else {
    object->AddRef();
  }
}

void D3D9PeReleasePrivateTexture(IDirect3DBaseTexture9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  if (vptr && vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peTexture2DVtable)) {
    static_cast<D3D9TextureImpl*>(object)->releasePrivateRef();
    return;
  }
  if (vptr && vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peCubeTextureVtable)) {
    static_cast<D3D9CubeTextureImpl*>(object)->releasePrivateRef();
    return;
  }
  if (vptr &&
      vptr == dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVolumeTextureVtable)) {
    static_cast<D3D9VolumeTextureImpl*>(object)->releasePrivateRef();
    return;
  }
  if (auto* tex2d = dynamic_cast<D3D9TextureImpl*>(object)) {
    tex2d->releasePrivateRef();
  } else if (auto* cube = dynamic_cast<D3D9CubeTextureImpl*>(object)) {
    cube->releasePrivateRef();
  } else if (auto* vol = dynamic_cast<D3D9VolumeTextureImpl*>(object)) {
    vol->releasePrivateRef();
  } else {
    object->Release();
  }
}
