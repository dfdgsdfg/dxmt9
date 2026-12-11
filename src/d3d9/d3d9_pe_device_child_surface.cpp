/* src/d3d9/d3d9_pe_device_child_surface.cpp — PE-side child COM wrappers
 * for IDirect3DSurface9, IDirect3DTexture9, IDirect3DCubeTexture9,
 * IDirect3DVolumeTexture9 (and the inner IDirect3DVolume9 helper). */

#include "d3d9_pe_child_factories.hpp"
#include "d3d9_pe_cached_com_lifetime.hpp"
#include "d3d9_pe_autogen_mipmap.hpp"
#include "d3d9_pe_child_scopes.hpp"
#include "d3d9_pe_child_validation.hpp"
#include "d3d9_pe_validated_object_writer.hpp"

#include "d3d9_pe_level_surface_cache.hpp"
#include "util/com/com_private_data.hpp"
#include "util/config/config.hpp"
#include "util/log/log.hpp"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <limits>
#include <new>
#include <vector>

template <typename T, typename... Args>
T* peNewNoexcept(Args&&... args) noexcept {
  try {
    return new (std::nothrow) T(std::forward<Args>(args)...);
  } catch (...) {
    return nullptr;
  }
}

namespace {
std::atomic<const void*> g_texture2dVtable{nullptr};
std::atomic<const void*> g_cubeTextureVtable{nullptr};
std::atomic<const void*> g_volumeTextureVtable{nullptr};
std::atomic<const void*> g_surfaceVtable{nullptr};

void publishVtable(std::atomic<const void*>& slot, const void* iface) noexcept {
  if (!iface) return;
  if (slot.load(std::memory_order_relaxed) == nullptr) {
    slot.store(*reinterpret_cast<const void* const*>(iface), std::memory_order_release);
  }
}

void publishTextureVtable(std::atomic<const void*>& slot, IDirect3DBaseTexture9* iface) noexcept {
  publishVtable(slot, iface);
}
}  // namespace

// Wine's d3dkmthk.h is not in the llvm-mingw SDK; inline the minimum
// surface needed for the D3DKMTCreateDCFromMemory call path used by
// `ex_user_memory_getdc_dib_identity`. Layout matches Wine's
// `include/ddk/d3dkmthk.h`.
extern "C" {
typedef enum _D3DDDIFORMAT { D3DDDIFMT_A8R8G8B8 = 21 } D3DDDIFORMAT;
typedef struct _D3DKMT_CREATEDCFROMMEMORY {
  void* pMemory;
  D3DDDIFORMAT Format;
  UINT Width;
  UINT Height;
  UINT Pitch;
  HDC hDeviceDc;
  PALETTEENTRY* pColorTable;
  HDC hDc;
  HANDLE hBitmap;
} D3DKMT_CREATEDCFROMMEMORY;
typedef struct _D3DKMT_DESTROYDCFROMMEMORY {
  HDC hDc;
  HANDLE hBitmap;
} D3DKMT_DESTROYDCFROMMEMORY;
}

static inline HRESULT hr32(int32_t r) {
  return (HRESULT)r;
}

static void dxmt9DeviceDebugLog(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Debug, "dxmt9-device", fmt, args);
  va_end(args);
}

[[nodiscard]] static HRESULT setPrivateData(dxmt9::util::ComPrivateData& storage, REFGUID guid,
                                            const void* data, DWORD size, DWORD flags,
                                            const char* label, const void* self) {
  HRESULT hr = D3DERR_INVALIDCALL;
  if ((flags & D3DSPD_IUNKNOWN) != 0) {
    if (data && size == sizeof(IUnknown*)) {
      hr = storage.setInterface(guid, static_cast<const IUnknown*>(data));
    }
  } else {
    hr = storage.setData(guid, size, data);
  }
  dxmt9DeviceDebugLog("%s_set_private_data this=%p size=%u flags=0x%x -> hr=0x%08x", label, self,
                      (unsigned)size, (unsigned)flags, (unsigned)hr);
  return hr;
}

[[nodiscard]] static HRESULT getPrivateData(dxmt9::util::ComPrivateData& storage, REFGUID guid,
                                            void* data, DWORD* size, const char* label,
                                            const void* self) {
  UINT localSize = size ? static_cast<UINT>(*size) : 0u;
  HRESULT hr = storage.getData(guid, &localSize, data);
  if (size && hr != D3DERR_NOTFOUND) {
    *size = static_cast<DWORD>(localSize);
  }
  dxmt9DeviceDebugLog("%s_get_private_data this=%p data=%p size=%u -> hr=0x%08x", label, self, data,
                      size ? (unsigned)*size : 0u, (unsigned)hr);
  return hr;
}

[[nodiscard]] static HRESULT freePrivateData(dxmt9::util::ComPrivateData& storage, REFGUID guid,
                                             const char* label, const void* self) {
  HRESULT hr = storage.removeData(guid);
  dxmt9DeviceDebugLog("%s_free_private_data this=%p -> hr=0x%08x", label, self, (unsigned)hr);
  return hr;
}

static D9CRect toR(const RECT& r) {
  D9CRect c;
  c.left = r.left;
  c.top = r.top;
  c.right = r.right;
  c.bottom = r.bottom;
  return c;
}

static D9CRect toR(const D3DBOX& b) {
  D9CRect c;
  c.left = static_cast<int32_t>(b.Left);
  c.top = static_cast<int32_t>(b.Top);
  c.right = static_cast<int32_t>(b.Right);
  c.bottom = static_cast<int32_t>(b.Bottom);
  return c;
}

[[nodiscard]] static HRESULT flushChildRecorder(D3D9PeSurfaceTextureContext* recorder) {
  return recorder ? recorder->FlushPeRecorderForChild() : S_OK;
}

[[nodiscard]] static HRESULT textureLevelDesc(D9CTexture* texture, UINT level,
                                              D9CSurfaceDesc* desc) {
  if (!texture || !desc) return D3DERR_INVALIDCALL;
  return hr32(dxmt9c_texture_get_level_desc(texture, level, desc));
}

[[nodiscard]] static bool deriveTextureLevelDesc(bool level0DescValid,
                                                 const D9CSurfaceDesc& level0Desc, UINT levelCount,
                                                 UINT level, D9CSurfaceDesc* out) noexcept {
  if (!level0DescValid || !out || level >= levelCount) return false;
  *out = level0Desc;
  const UINT shift = std::min<UINT>(level, 31u);
  out->width = std::max<uint32_t>(1u, level0Desc.width >> shift);
  out->height = std::max<uint32_t>(1u, level0Desc.height >> shift);
  return true;
}

static bool textureIsManaged(D9CTexture* texture) {
  D9CSurfaceDesc desc{};
  return SUCCEEDED(textureLevelDesc(texture, 0, &desc)) && desc.pool == D3DPOOL_MANAGED;
}

static bool textureIsAutogen(D9CTexture* texture) {
  D9CSurfaceDesc desc{};
  return SUCCEEDED(textureLevelDesc(texture, 0, &desc)) &&
         (desc.usage & D3DUSAGE_AUTOGENMIPMAP) != 0u;
}

static std::atomic<bool> gAnyPeAutogenTextureCreated{false};

struct PeAutogenMipmapState {
  dxmt9::d3d9::pe::AutogenMipmapState value{};

  explicit PeAutogenMipmapState(bool enabled) noexcept {
    value.enabled = enabled;
    value.dirty = enabled;
    if (enabled) {
      gAnyPeAutogenTextureCreated.store(true, std::memory_order_release);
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

static DWORD setTextureLod(D3D9PeSurfaceTextureContext*, const dxmt9::d3d9::pe::PeWireObjectRef&,
                           D9CTexture* texture, const D9CSurfaceDesc& level0Desc,
                           bool level0DescValid, DWORD levelCount, DWORD& lod, DWORD value) {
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

// Wine d3d9 conformance: rect/box bounds check shared by surface and
// texture/cube/volume Lock paths. Returns false when the rect is
// degenerate (right<=left, bottom<=top), has negative origins, or
// exceeds the surface dimensions. Matches wined3d's
// wined3d_resource_check_box_dimensions for the 2D case.
static bool rectWithinExtents(const RECT* r, UINT width, UINT height) {
  if (!r) return true;
  if (r->left < 0 || r->top < 0) return false;
  if (r->right <= r->left || r->bottom <= r->top) return false;
  if (static_cast<UINT>(r->right) > width || static_cast<UINT>(r->bottom) > height) {
    return false;
  }
  return true;
}

static bool boxWithinExtents(const D3DBOX* b, UINT width, UINT height, UINT depth) {
  if (!b) return true;
  if (b->Right <= b->Left || b->Bottom <= b->Top || b->Back <= b->Front) return false;
  if (b->Right > width || b->Bottom > height || b->Back > depth) return false;
  return true;
}

static bool formatIsBlockCompressed(uint32_t fmt);

// D3DLOCK_DISCARD is only valid on textures created with D3DUSAGE_DYNAMIC.
static bool lockDiscardIsValid(DWORD flags, DWORD usage) {
  if ((flags & D3DLOCK_DISCARD) == 0) return true;
  return (usage & D3DUSAGE_DYNAMIC) != 0;
}

// Wine d3d9 test_resource_access (base-pool variant, device.c:13659): on a
// non-Ex device, a DEFAULT-pool surface is only lockable if the underlying
// resource was created with D3DUSAGE_DYNAMIC. RENDERTARGET / DEPTHSTENCIL /
// 0-usage DEFAULT surfaces return D3DERR_INVALIDCALL from Lock. Ex devices
// relax the 0-usage case (covered by test_resource_access_ex_pool_policy).
// Callers pass `is_ex=true` to skip the gate entirely.
static bool defaultPoolLockAllowed(uint32_t pool, DWORD usage, bool is_ex) {
  if (is_ex) return true;
  if (pool != D3DPOOL_DEFAULT) return true;
  return (usage & D3DUSAGE_DYNAMIC) != 0;
}

// Returns true if the device that owns this child resource was created via
// IDirect3D9Ex::CreateDeviceEx (i.e. the COM object exposes
// IID_IDirect3DDevice9Ex). Used to gate the base-vs-Ex Lock policy split.
static bool deviceIsExtended(IDirect3DDevice9* device) {
  if (!device) return false;
  IDirect3DDevice9Ex* ex = nullptr;
  const HRESULT hr = device->QueryInterface(IID_IDirect3DDevice9Ex, reinterpret_cast<void**>(&ex));
  if (FAILED(hr) || !ex) return false;
  ex->Release();
  return true;
}

// Wine volume_block_lock_layout: block-compressed (DXT*/ATI*) volume
// textures require the lock box to be 4-pixel aligned on Left/Top.
// Non-aligned boxes return D3DERR_INVALIDCALL before any backend work.
static bool formatIsBlockCompressed(uint32_t fmt) {
  switch (fmt) {
    case D3DFMT_DXT1:
    case D3DFMT_DXT2:
    case D3DFMT_DXT3:
    case D3DFMT_DXT4:
    case D3DFMT_DXT5:
      return true;
    default:
      return false;
  }
}

// Bytes-per-pixel for the small set of formats the conformance lock-box
// tests exercise. Returns 0 for unknown / block-compressed formats — the
// caller must skip the offset adjustment in that case.
static uint32_t formatBytesPerPixel(uint32_t fmt) {
  switch (fmt) {
    case D3DFMT_A8R8G8B8:
    case D3DFMT_X8R8G8B8:
    case D3DFMT_A8B8G8R8:
    case D3DFMT_X8B8G8R8:
      return 4;
    case D3DFMT_R8G8B8:
      return 3;
    case D3DFMT_A1R5G5B5:
    case D3DFMT_X1R5G5B5:
    case D3DFMT_R5G6B5:
    case D3DFMT_A4R4G4B4:
    case D3DFMT_X4R4G4B4:
    case D3DFMT_A8L8:
    case D3DFMT_V8U8:
    case D3DFMT_A8P8:
      return 2;
    case D3DFMT_A8:
    case D3DFMT_L8:
    case D3DFMT_P8:
      return 1;
    default:
      return 0;
  }
}

[[nodiscard]] static HRESULT lockTextureBox(D9CTexture* texture, UINT level, D3DLOCKED_BOX* locked,
                                            const D3DBOX* box, DWORD flags,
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
  // Box locks target volume textures (never render targets / depth stencils).
  // No pre-lock PE chunk flush is needed; UnlockBox flushes selectively when
  // the owning texture is referenced by the open PE chunk or active bindings.
  (void)recorder;

  D9CLockedRect lockedRect{};
  D9CRect rect{};
  if (box) rect = toR(*box);
  const HRESULT hr =
      hr32(dxmt9c_texture_lock_rect(texture, level, &lockedRect, box ? &rect : nullptr, flags));
  if (FAILED(hr)) return hr;

  // Wine D3D9 contract (check_volume_lock_policy line 660): SlicePitch
  // reflects the full slice stride of the underlying volume level, not
  // the locked sub-box height. Take the level desc as the source of
  // truth and fall back to the box height only if the desc lookup
  // fails.
  D9CSurfaceDesc desc{};
  UINT height = 1;
  if (SUCCEEDED(textureLevelDesc(texture, level, &desc))) {
    height = std::max<UINT>(1, desc.height);
  } else if (box && box->Bottom > box->Top) {
    height = box->Bottom - box->Top;
  }
  locked->RowPitch = lockedRect.pitch;
  locked->SlicePitch = lockedRect.pitch * static_cast<int>(height);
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

// Both Volume and VolumeTexture wrappers route through the exact owning
// texture generation/mip. Keep only the lock's read/write intent in the cold
// device registry: wrapper-local pBits/box state is not authoritative when a
// different wrapper performs UnlockBox. After the real unlock succeeds, one
// full same-owner lock supplies every byte, including untouched slices of a
// first partial write. No synthetic padding becomes a complete seed.
static bool loadSurfaceDesc(D9CSurface* surface, D9CSurfaceDesc& desc) {
  return surface && SUCCEEDED(hr32(dxmt9c_surface_get_desc(surface, &desc)));
}

static bool surfaceIsDefaultPool(const D9CSurfaceDesc& desc, bool valid) {
  return valid && desc.pool == D3DPOOL_DEFAULT;
}

static bool textureIsDefaultPool(D9CTexture* texture) {
  if (!texture) return false;
  D9CSurfaceDesc desc{};
  return SUCCEEDED(textureLevelDesc(texture, 0, &desc)) && desc.pool == D3DPOOL_DEFAULT;
}

// Wine d3d9 resource_priority_pool_policy: SetPriority only stores the
// value on D3DPOOL_MANAGED resources; DEFAULT / SYSTEMMEM / SCRATCH ignore
// the new value but still return the previous shadow.
static bool surfacePriorityWriteable(const D9CSurfaceDesc& desc, bool valid) {
  return valid && desc.pool == D3DPOOL_MANAGED;
}

static void trackDefaultPoolResource(D3D9PeSurfaceTextureContext* recorder, bool& tracked,
                                     bool shouldTrack) {
  if (!recorder || !shouldTrack || tracked) return;
  tracked = true;
  recorder->AddDefaultPoolResourceRefForChild();
}

static void untrackDefaultPoolResource(D3D9PeSurfaceTextureContext* recorder, bool& tracked) {
  if (!recorder || !tracked) return;
  tracked = false;
  recorder->ReleaseDefaultPoolResourceRefForChild();
}

static HRESULT cachedSurfaceDescOrFetch(D9CSurface* surface, const D9CSurfaceDesc& cached,
                                        bool cachedValid, D9CSurfaceDesc& desc) {
  if (cachedValid) {
    desc = cached;
    return S_OK;
  }
  return hr32(dxmt9c_surface_get_desc(surface, &desc));
}

static void fillSurfaceDesc(const D9CSurfaceDesc& src, D3DSURFACE_DESC& dst) {
  dst.Format = static_cast<D3DFORMAT>(src.format);
  // Wine d3d9: any D3D9Surface always reports D3DRTYPE_SURFACE regardless
  // of the parent texture's resource type.
  dst.Type = D3DRTYPE_SURFACE;
  dst.Usage = src.usage;
  dst.Pool = static_cast<D3DPOOL>(src.pool);
  dst.MultiSampleType = static_cast<D3DMULTISAMPLE_TYPE>(src.multiSampleType);
  dst.MultiSampleQuality = src.multiSampleQuality;
  dst.Width = src.width;
  dst.Height = src.height;
}

/* =========================================================================
 * Resource COM wrappers
 * Each wrapper holds a D9C* handle (owns one refcount) and exposes raw()
 * for the device to extract the handle when binding the resource.
 * ========================================================================= */

// A level-surface handle owned by the containing texture wrapper rather than by
// the returned surface wrapper. `GetSurfaceLevel` / `GetCubeMapSurface` still
// hand out a fresh COM object per call (unchanged app-visible identity and
// AddRef-on-return), but that object borrows the container's already-resolved
// unix handle, wire identity and descriptor instead of re-crossing the bridge
// three times. The borrow is lifetime-safe because the surface wrapper AddRefs
// its container for its whole lifetime, so the container — and therefore the
// handle it owns — always outlives every borrower.
struct PeBorrowedSurfaceHandle {
  const dxmt9::d3d9::pe::SurfaceRef* wire = nullptr;
  const D9CSurfaceDesc* desc = nullptr;
  bool descValid = false;
};

struct PeLevelSurfaceEntry;
using PeLevelSurfaceCache = dxmt9::d3d9::pe::LevelSurfaceCache<PeLevelSurfaceEntry>;

struct PeLazyLevelSurfaceSource {
  D9CTexture* ownerTexture = nullptr;
  PeLevelSurfaceCache* ownerCache = nullptr;
  const D9CSurfaceDesc* level0Desc = nullptr;
  std::uint32_t subresourceIndex = 0u;
  DWORD levelCount = 0u;
  std::uint32_t mipLevel = 0u;
  D9CSurfaceDesc derivedDesc{};
};

static constexpr bool peLevelSurfaceCacheEnabled() noexcept {
  return true;
}

// One resolved (container, subresource) level surface. The handle is owned by
// the container wrapper and released exactly once from its destructor.
struct PeLevelSurfaceEntry {
  D9CSurface* handle = nullptr;
  dxmt9::d3d9::pe::SurfaceRef wire{};
  D9CSurfaceDesc desc{};
  bool descValid = false;
};

// Resolves `index` through `cache`, crossing the bridge at most once per
// (container, index). Returns nullptr when the caller must use the per-call
// owning path; `levelMissing` then distinguishes "the unix side reports no such
// subresource" (already proven, do not re-cross) from "the index is outside the
// cacheable window" (re-cross on the owning path).
static const PeLevelSurfaceEntry* resolveCachedLevelSurface(
    D9CTexture* texture, PeLevelSurfaceCache& cache, std::uint32_t index, bool& levelMissing,
    const D9CSurfaceDesc* level0Desc = nullptr, DWORD levelCount = 0u,
    std::uint32_t mipLevel = 0u) {
  levelMissing = false;
  if (const auto* hit = cache.find(index)) {
    return hit;
  }
  if (!PeLevelSurfaceCache::cacheable(index)) {
    return nullptr;
  }
  PeLevelSurfaceEntry entry{};
  entry.handle = dxmt9c_texture_get_surface_level(texture, index);
  if (!entry.handle) {
    levelMissing = true;
    return nullptr;
  }
  dxmt9::d3d9::pe::cacheWireObjectRef(entry.handle, dxmt9c_surface_get_wire_identity, entry.wire);
  if (level0Desc && deriveTextureLevelDesc(true, *level0Desc, levelCount, mipLevel, &entry.desc)) {
    entry.desc.resourceType = D3DRTYPE_SURFACE;
    entry.desc.depth = 1u;
    entry.descValid = true;
  } else {
    entry.descValid = loadSurfaceDesc(entry.handle, entry.desc);
  }
  const auto* stored = cache.store(index, entry);
  if (!stored || stored->handle != entry.handle) {
    // Storage refused the entry, or a duplicate raced us into the slot. Either
    // way we still own the handle we just resolved; drop it so the refcount
    // ledger matches the pre-cache behaviour.
    dxmt9c_surface_release(entry.handle);
  }
  return stored;
}

// Releases every handle a container's level cache owns. Called once, from the
// container's destructor, before the container drops its own texture reference.
static void releaseCachedLevelSurfaces(PeLevelSurfaceCache& cache) noexcept {
  cache.releaseAll(
      [](PeLevelSurfaceEntry& entry) noexcept { dxmt9c_surface_release(entry.handle); });
}

/* ── Surface ────────────────────────────────────────────────────────────────
 */

struct PeUmaTexLockSlot {
  void* ringPtr = nullptr;
  std::uint32_t ringOffset = 0u;
  std::uint32_t byteSize = 0u;
  std::uint32_t rowPitch = 0u;
  std::uint32_t width = 0u;
  std::uint32_t height = 0u;
  bool needsX8AlphaFill = false;
};

inline bool isFullExtentRect(const RECT* pRect, UINT width, UINT height) noexcept {
  if (!pRect) return true;
  return pRect->left == 0 && pRect->top == 0 && pRect->right == static_cast<LONG>(width) &&
         pRect->bottom == static_cast<LONG>(height);
}

inline bool computeDirectUmaUploadLayout(D3DFORMAT format, UINT width, UINT height,
                                         std::uint32_t& outPitch, std::uint32_t& outByteSize,
                                         bool& outNeedsX8AlphaFill) noexcept {
  outNeedsX8AlphaFill = false;
  if (width == 0u || height == 0u) return false;
  std::uint64_t pitch = 0u;
  std::uint64_t rows = height;
  switch (static_cast<std::uint32_t>(format)) {
    case D3DFMT_A8:
    case D3DFMT_L8:
      pitch = width;
      break;
    case D3DFMT_R16F:
    case D3DFMT_A8L8:
    case D3DFMT_L16:
    case D3DFMT_V8U8:
    case D3DFMT_R5G6B5:
    case D3DFMT_A1R5G5B5:
    case D3DFMT_A4R4G4B4:
      pitch = static_cast<std::uint64_t>(width) * 2u;
      break;
    case D3DFMT_X8R8G8B8:
    case D3DFMT_X8B8G8R8:
      outNeedsX8AlphaFill = true;
      pitch = static_cast<std::uint64_t>(width) * 4u;
      break;
    case D3DFMT_A8R8G8B8:
    case D3DFMT_A8B8G8R8:
    case D3DFMT_A2R10G10B10:
    case D3DFMT_A2B10G10R10:
    case D3DFMT_G16R16:
    case D3DFMT_G16R16F:
    case D3DFMT_R32F:
    case D3DFMT_Q8W8V8U8:
    case D3DFMT_V16U16:
      pitch = static_cast<std::uint64_t>(width) * 4u;
      break;
    case D3DFMT_A16B16G16R16:
    case D3DFMT_A16B16G16R16F:
    case D3DFMT_G32R32F:
      pitch = static_cast<std::uint64_t>(width) * 8u;
      break;
    case D3DFMT_A32B32G32R32F:
      pitch = static_cast<std::uint64_t>(width) * 16u;
      break;
    case D3DFMT_DXT1:
    case 0x31495441u:  // ATI1
      pitch = static_cast<std::uint64_t>((width + 3u) / 4u) * 8u;
      rows = (height + 3u) / 4u;
      break;
    case D3DFMT_DXT2:
    case D3DFMT_DXT3:
    case D3DFMT_DXT4:
    case D3DFMT_DXT5:
    case 0x32495441u:  // ATI2
      pitch = static_cast<std::uint64_t>((width + 3u) / 4u) * 16u;
      rows = (height + 3u) / 4u;
      break;
    default:
      return false;
  }
  const std::uint64_t total = pitch * rows;
  if (pitch == 0u || total == 0u || pitch > 0x7fffffffu || total > 0xffffffffu) {
    return false;
  }
  outPitch = static_cast<std::uint32_t>(pitch);
  outByteSize = static_cast<std::uint32_t>(total);
  return true;
}

inline void fillX8AlphaInPlace(void* ptr, std::uint32_t width, std::uint32_t height,
                               std::uint32_t rowPitch) noexcept {
  if (!ptr || width == 0u || height == 0u) return;
  auto* base = static_cast<std::uint8_t*>(ptr);
  constexpr std::uint64_t kAlphaMask64 = 0xff000000ff000000ull;
  for (std::uint32_t y = 0u; y < height; ++y) {
    std::uint8_t* row = base + static_cast<std::size_t>(y) * rowPitch;
    std::uint32_t x = 0u;
    for (; x + 2u <= width; x += 2u) {
      std::uint64_t px2 = 0u;
      std::memcpy(&px2, row + static_cast<std::size_t>(x) * 4u, sizeof(px2));
      px2 |= kAlphaMask64;
      std::memcpy(row + static_cast<std::size_t>(x) * 4u, &px2, sizeof(px2));
    }
    if (x < width) {
      row[static_cast<std::size_t>(x) * 4u + 3u] = 0xffu;
    }
  }
}

class D3D9SurfaceImpl final : public IDirect3DSurface9 {
  dxmt9::d3d9::pe::CachedComLifetime lifetime_{};
  D9CSurface* s_;
  IDirect3DDevice9* device_;
  IUnknown* container_;
  D3D9PeSurfaceTextureContext* context_;
  D3D9PeDiagnosticObserver* diagnostics_;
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
  HDC kmtDc_ = nullptr;
  bool defaultPoolTracked_ = false;
  // Wine d3d9 conformance: PE-side lock-state mirror used to enforce
  // double-Lock / Unlock-without-Lock invariants before the C-side
  // recorder flush. Distinct from the C-side authority but kept in
  // sync via the C-side return values.
  bool locked_ = false;
  DWORD lockFlags_ = 0u;
  void* lockBits_ = nullptr;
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
  DWORD priorityShadow_ = 0;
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
  bool umaLocked_ = false;
  std::uint64_t lastUmaUploadSeq_ = 0u;
  bool hasPendingUmaUpload_ = false;
  PeUmaTexLockSlot umaLockSlot_{};
  dxmt9::util::ComPrivateData privateData_{};

public:
  D3D9SurfaceImpl(D9CSurface* s, IDirect3DDevice9* device, IUnknown* container,
                  D3D9PeSurfaceTextureContext* recorder = nullptr,
                  D3D9PeDiagnosticObserver* diagnostics = nullptr, bool trackDefaultPool = true,
                  void* userMemory = nullptr, int32_t userMemoryPitch = 0,
                  const dxmt9::d3d9::pe::TextureRef* parentTexture = nullptr,
                  std::uint32_t parentSubresourceIndex = 0u,
                  const PeBorrowedSurfaceHandle* borrowed = nullptr,
                  const D9CSurfaceDesc* seededDesc = nullptr,
                  const PeLazyLevelSurfaceSource* lazySource = nullptr)
      : s_(s),
        device_(device),
        container_(container),
        context_(recorder),
        diagnostics_(diagnostics),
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
        parentSubresourceIndex_(lazySource ? lazySource->subresourceIndex
                                           : parentSubresourceIndex) {
    publishVtable(g_surfaceVtable, static_cast<IDirect3DSurface9*>(this));
    if (device_) {
      device_->AddRef();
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
      dxmt9::d3d9::pe::cacheWireObjectRef(s_, dxmt9c_surface_get_wire_identity, wireObject_);
      if (seededDesc && s_) {
        desc_ = *seededDesc;
        descValid_ = true;
      } else {
        descValid_ = loadSurfaceDesc(s_, desc_);
      }
    }
    if (container_) container_->AddRef();
    if (container_) {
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
    trackDefaultPoolResource(context_, defaultPoolTracked_,
                             trackDefaultPool && surfaceIsDefaultPool(desc_, descValid_));
  }

  bool peLocked() const { return locked_; }
  bool cachedDesc(D9CSurfaceDesc* out) const noexcept {
    if (!descValid_ || !out) return false;
    *out = desc_;
    return true;
  }

  ~D3D9SurfaceImpl() {
    untrackDefaultPoolResource(context_, defaultPoolTracked_);
    if (dc_) DeleteDC(dc_);
    if (ownsHandle_) {
      dxmt9c_surface_release(s_);
    }
  }

  bool ensureMaterializedSurface() noexcept {
    if (s_) return true;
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
    return true;
  }

  D9CSurface* raw() const { return s_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  bool textureAlias() const { return textureAlias_; }
  IDirect3DBaseTexture9* textureContainer() const noexcept { return textureContainer_; }
  const dxmt9::d3d9::pe::SurfaceRef& wireObject() const { return wireObject_; }

  void acquireCacheCredit() noexcept {
    (void)lifetime_.transition(dxmt9::d3d9::pe::CachedComAction::AcquireCache);
  }
  void releaseCacheCredit() noexcept {
    const auto step = lifetime_.transition(dxmt9::d3d9::pe::CachedComAction::ReleaseCache);
    if (step.destroy) delete this;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    auto* const device = device_;
    auto* const container = container_;
    const auto step = lifetime_.transition(dxmt9::d3d9::pe::CachedComAction::AcquireExternal);
    // Cache-only resurrection is dominated by a live parent getter. Restore
    // its holds before the getter publishes this external reference.
    if (step.acquireParents) {
      if (device) device->AddRef();
      if (container) container->AddRef();
    }
    return step.externalRefs;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    auto* const device = device_;
    auto* const container = container_;
    const auto step = lifetime_.transition(dxmt9::d3d9::pe::CachedComAction::ReleaseExternal);
    // No member access after the decrement: cache eviction may delete this
    // wrapper concurrently or reentrantly from container->Release(). The
    // transferred parent holds keep callback contexts live through deletion.
    if (step.destroy) delete this;
    if (step.releaseParents) {
      if (container) container->Release();
      if (device) device->Release();
    }
    return step.externalRefs;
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
    const DWORD previous = priorityShadow_;
    // Surfaces obtained from a parent texture / cube / volume container are
    // never priority-writeable — the parent owns the priority. Standalone
    // surfaces (CreateOffscreenPlainSurface, CreateRenderTarget) honor the
    // pool rule (only MANAGED stores).
    if (!container_ && surfacePriorityWriteable(desc_, descValid_)) priorityShadow_ = newPriority;
    return previous;
  }
  DWORD STDMETHODCALLTYPE GetPriority() noexcept override { return priorityShadow_; }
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
  template <typename CallScope>
  HRESULT getDescCore(D3DSURFACE_DESC* pD, CallScope& peCall) noexcept {
    const auto finishPeCall = [&](HRESULT hr) noexcept {
      return peCall.finish("Surface::GetDesc", hr);
    };
    if (!pD) return finishPeCall(D3DERR_INVALIDCALL);
    D9CSurfaceDesc sd{};
    const HRESULT hr = cachedSurfaceDescOrFetch(s_, desc_, descValid_, sd);
    if (FAILED(hr)) {
      dxmt9DeviceDebugLog("surface_get_desc this=%p -> hr=0x%08x", this, (unsigned)hr);
      return finishPeCall(hr);
    }
    fillSurfaceDesc(sd, *pD);
    dxmt9DeviceDebugLog(
        "surface_get_desc this=%p fmt=%u usage=0x%x pool=%u "
        "msaa=%u/%u size=%ux%u",
        this, (unsigned)pD->Format, (unsigned)pD->Usage, (unsigned)pD->Pool,
        (unsigned)pD->MultiSampleType, (unsigned)pD->MultiSampleQuality, (unsigned)pD->Width,
        (unsigned)pD->Height);
    return finishPeCall(S_OK);
  }
  HRESULT STDMETHODCALLTYPE GetDesc(D3DSURFACE_DESC* pD) noexcept override {
    if (!diagnostics_) return getDescCore(pD, d3d9PeNullChildCallScope);
    D3D9PeChildCallScope peCall(*diagnostics_, "Surface::GetDesc", DXMT9_PE_CALLSITE_PC());
    return getDescCore(pD, peCall);
  }
  HRESULT STDMETHODCALLTYPE LockRect(D3DLOCKED_RECT* pLR, const RECT* pRect,
                                     DWORD flags) noexcept override {
    if (diagnostics_)
      diagnostics_->notifyFirstCallAfterPresent("Surface::LockRect", DXMT9_PE_CALLSITE_PC());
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
    if (locked_) return D3DERR_INVALIDCALL;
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
      if (ownerIsTexture2D_ && !defaultPoolLockAllowed(desc.pool, desc.usage, isExtendedDevice_)) {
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
      locked_ = true;
      lockFlags_ = flags;
      lockBits_ = userMemory_;
      dxmt9DeviceDebugLog("surface_lock_rect (user-memory) surface=%p pitch=%d bits=%p", this,
                          userMemoryPitch_, userMemory_);
      return S_OK;
    }
    // Zero-copy in-stream UMA upload fast path for texture/cube level surfaces
    // (D3DXCreateTextureFromFileInMemoryEx / D3DXLoadSurfaceFromMemory lock
    // levels via GetSurfaceLevel -> Surface::LockRect).
    if (context_ && textureAlias_ && parentTextureWire_.valid() && haveDesc && !isRtOrDs &&
        isFullExtentRect(pRect, desc.width, desc.height) && (flags & D3DLOCK_READONLY) == 0u &&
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
          umaLockSlot_ = PeUmaTexLockSlot{
              .ringPtr = ringPtr,
              .ringOffset = ringOffset,
              .byteSize = byteSize,
              .rowPitch = rowPitch,
              .width = desc.width,
              .height = desc.height,
              .needsX8AlphaFill = needsX8,
          };
          umaLocked_ = true;
          locked_ = true;
          lockFlags_ = flags;
          lockBits_ = ringPtr;
          pLR->Pitch = static_cast<INT>(rowPitch);
          pLR->pBits = ringPtr;
          return S_OK;
        }
      }
    }
    if (hasPendingUmaUpload_ && lastUmaUploadSeq_ != 0u && context_ &&
        context_->CompletedSharedCommandSeqForChild() >= lastUmaUploadSeq_) {
      hasPendingUmaUpload_ = false;
      lastUmaUploadSeq_ = 0u;
    }
    if (isRtOrDs || hasPendingUmaUpload_) {
      const HRESULT flushHr = flushChildRecorder(context_);
      if (FAILED(flushHr)) return flushHr;
      hasPendingUmaUpload_ = false;
      lastUmaUploadSeq_ = 0u;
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
      pLR->Pitch = lr.pitch;
      pLR->pBits = lr.bits;
      locked_ = true;
      lockFlags_ = flags;
      lockBits_ = lr.bits;
      dxmt9DeviceDebugLog("surface_lock_rect -> pitch=%ld bits=%p", (long)pLR->Pitch, pLR->pBits);
    } else {
      dxmt9DeviceDebugLog("surface_lock_rect -> hr=0x%08x", (unsigned)hr);
    }
    return hr;
  }
  HRESULT STDMETHODCALLTYPE UnlockRect() noexcept override {
    dxmt9DeviceDebugLog("surface_unlock_rect surface=%p", this);
    // T4: user-memory aliasing has no GPU staging to flush; treat the
    // lock as a pure CPU op so unlock is a no-op success.
    if (userMemory_) {
      if (!locked_) return ownerIsTexture2D_ ? S_OK : D3DERR_INVALIDCALL;

      locked_ = false;
      if ((lockFlags_ & D3DLOCK_READONLY) == 0u) D3D9PeMarkSurfaceAutogenDirty(this);
      lockBits_ = nullptr;
      lockFlags_ = 0u;
      return S_OK;
    }
    if (umaLocked_) {
      umaLocked_ = false;
      locked_ = false;
      if (umaLockSlot_.needsX8AlphaFill) {
        fillX8AlphaInPlace(umaLockSlot_.ringPtr, umaLockSlot_.width, umaLockSlot_.height,
                           umaLockSlot_.rowPitch);
      }
      const HRESULT hr = context_
                             ? context_->CommitPeTextureUmaUploadForChild(
                                   parentTextureWire_, parentSubresourceIndex_, umaLockSlot_.width,
                                   umaLockSlot_.height, umaLockSlot_.rowPitch,
                                   umaLockSlot_.ringOffset, umaLockSlot_.byteSize)
                             : D3DERR_INVALIDCALL;
      if (SUCCEEDED(hr)) {
        hasPendingUmaUpload_ = true;
        lastUmaUploadSeq_ = context_ ? context_->CurrentSharedCommandProducerSeqForChild() : 0u;
        D3D9PeMarkSurfaceAutogenDirty(this);
        lockBits_ = nullptr;
        lockFlags_ = 0u;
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
    if (!locked_ && !ownerIsTexture2D_) {
      return D3DERR_INVALIDCALL;
    }
    if (!(locked_ && (lockFlags_ & D3DLOCK_READONLY) != 0u) && context_) {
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
      locked_ = false;
    }
    if (SUCCEEDED(hr)) {
      if ((lockFlags_ & D3DLOCK_READONLY) == 0u) D3D9PeMarkSurfaceAutogenDirty(this);
      lockBits_ = nullptr;
      lockFlags_ = 0u;
    }
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetDC(HDC* phdc) noexcept override {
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
    if (dc_) return D3DERR_INVALIDCALL;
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
    }
    if (!dc_) {
      dc_ = CreateCompatibleDC(nullptr);
      if (!dc_) return E_FAIL;
    }
    *phdc = dc_;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE ReleaseDC(HDC hdc) noexcept override {
    dxmt9DeviceDebugLog("surface_release_dc surface=%p hdc=%p", this, hdc);
    if (!dc_ || hdc != dc_) return D3DERR_INVALIDCALL;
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
      dc_ = nullptr;
      return S_OK;
    }
    DeleteDC(dc_);
    dc_ = nullptr;
    return S_OK;
  }
};

/* ── Texture2D ──────────────────────────────────────────────────────────────
 */

class D3D9TextureImpl final : public IDirect3DTexture9 {
  ULONG refs_ = 1;
  D9CTexture* t_;
  IDirect3DDevice9* device_;
  D3D9PeSurfaceTextureContext* context_;
  D3D9PeDiagnosticObserver* diagnostics_;
  DWORD lod_ = 0;
  D3DTEXTUREFILTERTYPE autoGenFilter_ = D3DTEXF_LINEAR;
  bool defaultPoolTracked_ = false;
  dxmt9::d3d9::pe::TextureRef wireObject_{};
  void* lockBits_ = nullptr;
  DWORD lockFlags_ = 0u;
  // T4 (D3D9Ex shared-handle, SYSTEMMEM partial): when non-null this
  // texture aliases caller-owned memory; LockRect (level 0) returns the
  // user pointer directly. Only level 0 is supported here because the
  // partial scope restricts SYSTEMMEM-shared textures to levels == 1.
  void* userMemory_ = nullptr;
  int32_t userMemoryPitch_ = 0;
  DWORD priorityShadow_ = 0;
  // Owns one unix D9CSurface handle per resolved mip level; every surface
  // wrapper handed out by GetSurfaceLevel borrows from here.
  PeLevelSurfaceCache levelSurfaces_{};
  dxmt9::util::ComPrivateData privateData_{};
  D9CSurfaceDesc level0Desc_{};
  bool level0DescValid_ = false;
  bool isExtendedDevice_ = false;
  DWORD levelCount_ = 0u;
  PeAutogenMipmapState autogenState_;
  static constexpr UINT kMaxUmaLockLevels = 16u;
  std::uint32_t umaLockedMask_ = 0u;
  std::uint64_t lastUmaUploadSeq_ = 0u;
  bool hasPendingUmaUpload_ = false;
  std::array<PeUmaTexLockSlot, kMaxUmaLockLevels> umaLocks_{};

public:
  D3D9TextureImpl(D9CTexture* t, IDirect3DDevice9* device,
                  D3D9PeSurfaceTextureContext* recorder = nullptr,
                  D3D9PeDiagnosticObserver* diagnostics = nullptr, void* userMemory = nullptr,
                  int32_t userMemoryPitch = 0, const D9CSurfaceDesc* seededDesc = nullptr,
                  DWORD seededLevelCount = 0u)
      : t_(t),
        device_(device),
        context_(recorder),
        diagnostics_(diagnostics),
        userMemory_(userMemory),
        userMemoryPitch_(userMemoryPitch),
        level0Desc_(seededDesc ? *seededDesc : D9CSurfaceDesc{}),
        level0DescValid_(
            t_ && (seededDesc != nullptr || SUCCEEDED(textureLevelDesc(t_, 0, &level0Desc_)))),
        levelCount_(seededLevelCount != 0u ? seededLevelCount
                                           : (t_ ? dxmt9c_texture_get_level_count(t_) : 0u)),
        autogenState_(level0DescValid_ && (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) != 0u) {
    publishTextureVtable(g_texture2dVtable, static_cast<IDirect3DBaseTexture9*>(this));
    if (device_) {
      device_->AddRef();
      isExtendedDevice_ = deviceIsExtended(device_);
    }
    dxmt9::d3d9::pe::cacheWireObjectRef(t_, dxmt9c_texture_get_wire_identity, wireObject_);
    trackDefaultPoolResource(context_, defaultPoolTracked_,
                             level0DescValid_ && level0Desc_.pool == D3DPOOL_DEFAULT);
  }
  ~D3D9TextureImpl() {
    if (umaLockedMask_ != 0u && context_) {
      std::uint32_t mask = umaLockedMask_;
      while (mask != 0u) {
        mask &= mask - 1u;
        context_->AbortPeTextureUmaUploadForChild();
      }
      umaLockedMask_ = 0u;
    }
    untrackDefaultPoolResource(context_, defaultPoolTracked_);
    // Every borrower AddRef'd this container, so no surface wrapper can still
    // be alive here; the level handles may be released before the texture.
    releaseCachedLevelSurfaces(levelSurfaces_);
    dxmt9c_texture_release(t_);
    if (device_) device_->Release();
  }

  D9CTexture* raw() const { return t_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  const dxmt9::d3d9::pe::TextureRef& wireObject() const { return wireObject_; }
  PeAutogenMipmapState& autogenState() noexcept { return autogenState_; }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    ULONG r = --refs_;
    if (!r) delete this;
    return r;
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
    const DWORD previous = priorityShadow_;
    if (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) priorityShadow_ = newPriority;
    return previous;
  }
  DWORD STDMETHODCALLTYPE GetPriority() noexcept override { return priorityShadow_; }
  // stub: Wine returns S_OK; PreLoad is a hint to copy into VRAM, dxmt9 backing
  // is already Metal GPU-resident.
  void STDMETHODCALLTYPE PreLoad() noexcept override {}
  D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override { return D3DRTYPE_TEXTURE; }
  DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) noexcept override {
    return setTextureLod(context_, wireObject_, t_, level0Desc_, level0DescValid_, levelCount_,
                         lod_, lod);
  }
  DWORD STDMETHODCALLTYPE GetLOD() noexcept override {
    return (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) ? lod_ : 0;
  }
  DWORD STDMETHODCALLTYPE GetLevelCount() noexcept override { return levelCount_; }
  HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE filter) noexcept override {
    return setAutoGenFilter(autoGenFilter_, filter);
  }
  D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() noexcept override {
    return autoGenFilter_;
  }
  void STDMETHODCALLTYPE GenerateMipSubLevels() noexcept override {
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
    return d3d9PeWithChildCallScope(
        diagnostics_, "Texture::GetLevelDesc", DXMT9_PE_CALLSITE_PC(),
        [&](auto& peCall) __attribute__((always_inline)) noexcept -> HRESULT {
          const auto finishPeCall = [&](HRESULT hr) noexcept {
            return peCall.finish("Texture::GetLevelDesc", hr);
          };
          if (!pD) return finishPeCall(D3DERR_INVALIDCALL);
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
          return finishPeCall(hr);
        });
  }
  HRESULT STDMETHODCALLTYPE GetSurfaceLevel(UINT level, IDirect3DSurface9** ppS) noexcept override {
    return d3d9PeWithChildCallScope(
        diagnostics_, "Texture::GetSurfaceLevel", DXMT9_PE_CALLSITE_PC(),
        [&](auto& peCall) __attribute__((always_inline)) noexcept -> HRESULT {
          const auto finishPeCall = [&](HRESULT hr) noexcept {
            return peCall.finish("Texture::GetSurfaceLevel", hr);
          };
          if (!ppS) return finishPeCall(D3DERR_INVALIDCALL);
          *ppS = nullptr;
          dxmt9DeviceDebugLog("texture_get_surface_level this=%p level=%u", this, level);
          if (peLevelSurfaceCacheEnabled()) {
            if (level >= levelCount_) {
              dxmt9DeviceDebugLog("texture_get_surface_level this=%p level=%u -> invalid", this,
                                  level);
              return finishPeCall(D3DERR_INVALIDCALL);
            }
            if (const auto* hit = levelSurfaces_.find(level)) {
              const PeBorrowedSurfaceHandle borrowed{&hit->wire, &hit->desc, hit->descValid};
              *ppS = peNewNoexcept<D3D9SurfaceImpl>(
                  hit->handle, device_, static_cast<IDirect3DBaseTexture9*>(this), context_,
                  diagnostics_, true, nullptr, 0, &wireObject_, level, &borrowed);
              if (!*ppS) return finishPeCall(E_OUTOFMEMORY);
              return finishPeCall(S_OK);
            }
            if (level0DescValid_ && PeLevelSurfaceCache::cacheable(level)) {
              D9CSurfaceDesc derived{};
              if (deriveTextureLevelDesc(true, level0Desc_, levelCount_, level, &derived)) {
                derived.resourceType = D3DRTYPE_SURFACE;
                derived.depth = 1u;
                const PeLazyLevelSurfaceSource lazySource{
                    t_, &levelSurfaces_, &level0Desc_, level, levelCount_, level, derived};
                *ppS = peNewNoexcept<D3D9SurfaceImpl>(
                    nullptr, device_, static_cast<IDirect3DBaseTexture9*>(this), context_,
                    diagnostics_, true, nullptr, 0, &wireObject_, level, nullptr, nullptr,
                    &lazySource);
                if (!*ppS) return finishPeCall(E_OUTOFMEMORY);
                return finishPeCall(S_OK);
              }
            }
            bool levelMissing = false;
            const auto* entry = resolveCachedLevelSurface(t_, levelSurfaces_, level, levelMissing,
                                                          level0DescValid_ ? &level0Desc_ : nullptr,
                                                          levelCount_, level);
            if (entry) {
              const PeBorrowedSurfaceHandle borrowed{&entry->wire, &entry->desc, entry->descValid};
              *ppS = peNewNoexcept<D3D9SurfaceImpl>(
                  entry->handle, device_, static_cast<IDirect3DBaseTexture9*>(this), context_,
                  diagnostics_, true, nullptr, 0, &wireObject_, level, &borrowed);
              if (!*ppS) return finishPeCall(E_OUTOFMEMORY);
              dxmt9DeviceDebugLog(
                  "texture_get_surface_level this=%p level=%u -> surface=%p (cached)", this, level,
                  *ppS);
              return finishPeCall(S_OK);
            }
            if (levelMissing) {
              dxmt9DeviceDebugLog("texture_get_surface_level this=%p level=%u -> invalid", this,
                                  level);
              return finishPeCall(D3DERR_INVALIDCALL);
            }
          }
          D9CSurface* s = dxmt9c_texture_get_surface_level(t_, level);
          if (!s) {
            dxmt9DeviceDebugLog("texture_get_surface_level this=%p level=%u -> invalid", this,
                                level);
            return finishPeCall(D3DERR_INVALIDCALL);
          }
          *ppS = peNewNoexcept<D3D9SurfaceImpl>(
              s, device_, static_cast<IDirect3DBaseTexture9*>(this), context_, diagnostics_, true,
              nullptr, 0, &wireObject_, level);
          if (!*ppS) {
            dxmt9c_surface_release(s);
            return finishPeCall(E_OUTOFMEMORY);
          }
          dxmt9DeviceDebugLog("texture_get_surface_level this=%p level=%u -> surface=%p", this,
                              level, *ppS);
          return finishPeCall(S_OK);
        });
  }
  HRESULT STDMETHODCALLTYPE LockRect(UINT level, D3DLOCKED_RECT* pLR, const RECT* pRect,
                                     DWORD flags) noexcept override {
    if (diagnostics_)
      diagnostics_->notifyFirstCallAfterPresent("Texture::LockRect", DXMT9_PE_CALLSITE_PC());
    if (!pLR) return D3DERR_INVALIDCALL;
    // Wine d3d9 conformance (test_resource_lock_error_policy /
    // check_texture_lock_policy): reject an out-of-range level, an
    // out-of-bounds / inverted rect, and a D3DLOCK_DISCARD on a
    // non-D3DUSAGE_DYNAMIC texture before reaching the recorder
    // flush. The C-side double-lock check (lockedLevels) remains
    // authoritative for the in-flight state.
    if (level >= levelCount_) return D3DERR_INVALIDCALL;
    if (level < kMaxUmaLockLevels && (umaLockedMask_ & (1u << level)) != 0u) {
      return D3DERR_INVALIDCALL;
    }
    bool isRtOrDs = false;
    D9CSurfaceDesc desc{};
    bool haveDesc = false;
    {
      haveDesc = deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, level, &desc) ||
                 SUCCEEDED(textureLevelDesc(t_, level, &desc));
      if (haveDesc) {
        isRtOrDs = (desc.usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0u;
        if (!rectWithinExtents(pRect, desc.width, desc.height)) return D3DERR_INVALIDCALL;
        if (!lockDiscardIsValid(flags, desc.usage)) return D3DERR_INVALIDCALL;
        // Wine d3d9 test_resource_access (base-pool variant): a base
        // device rejects Lock on a DEFAULT-pool resource unless it was
        // created with D3DUSAGE_DYNAMIC. The user-memory aliasing path
        // below is the SYSTEMMEM-shared-handle Ex-only short-circuit, so
        // it is unaffected. Ex devices relax this gate.
        if (!defaultPoolLockAllowed(desc.pool, desc.usage, isExtendedDevice_)) {
          return D3DERR_INVALIDCALL;
        }
        // Descriptor-only NULL is never a source of CPU-writable color bytes.
      }
    }
    // T4: user-memory aliasing path (SYSTEMMEM shared-handle). The
    // partial scope only creates level-1 textures, so level == 0 is the
    // only valid lock target.
    if (userMemory_ && level == 0) {
      pLR->Pitch = userMemoryPitch_;
      pLR->pBits = userMemory_;
      lockBits_ = userMemory_;
      lockFlags_ = flags;
      dxmt9DeviceDebugLog("texture_lock_rect (user-memory) texture=%p pitch=%d bits=%p", this,
                          userMemoryPitch_, userMemory_);
      return S_OK;
    }
    // Zero-copy in-stream UMA upload fast path: full-level write-only locks on
    // non-RT/DS direct-format MANAGED or DEFAULT|DYNAMIC textures allocate
    // directly from the low-4GB shared UMA upload ring with 0 bridge crossings.
    if (context_ && wireObject_.valid() && haveDesc && !isRtOrDs &&
        isFullExtentRect(pRect, desc.width, desc.height) && (flags & D3DLOCK_READONLY) == 0u &&
        level < kMaxUmaLockLevels && (umaLockedMask_ & (1u << level)) == 0u &&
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
          umaLocks_[level] = PeUmaTexLockSlot{
              .ringPtr = ringPtr,
              .ringOffset = ringOffset,
              .byteSize = byteSize,
              .rowPitch = rowPitch,
              .width = desc.width,
              .height = desc.height,
              .needsX8AlphaFill = needsX8,
          };
          umaLockedMask_ |= (1u << level);
          pLR->Pitch = static_cast<INT>(rowPitch);
          pLR->pBits = ringPtr;
          lockBits_ = ringPtr;
          lockFlags_ = flags;
          return S_OK;
        }
      }
    }
    if (hasPendingUmaUpload_ && lastUmaUploadSeq_ != 0u && context_ &&
        context_->CompletedSharedCommandSeqForChild() >= lastUmaUploadSeq_) {
      hasPendingUmaUpload_ = false;
      lastUmaUploadSeq_ = 0u;
    }
    if (isRtOrDs || hasPendingUmaUpload_) {
      const HRESULT flushHr = flushChildRecorder(context_);
      if (FAILED(flushHr)) return flushHr;
      hasPendingUmaUpload_ = false;
      lastUmaUploadSeq_ = 0u;
    } else if (context_ && wireObject_.valid()) {
      const HRESULT flushHr = context_->FlushPeRecorderForTextureHazardForChild(wireObject_);
      if (FAILED(flushHr)) return flushHr;
    }
    dxmt9DeviceDebugLog("texture_lock_rect texture=%p level=%u flags=0x%x rect=%s", this,
                        (unsigned)level, (unsigned)flags, pRect ? "<custom>" : "<full>");
    D9CLockedRect lr{};
    D9CRect cr{};
    if (pRect) cr = toR(*pRect);
    HRESULT hr = hr32(dxmt9c_texture_lock_rect(t_, level, &lr, pRect ? &cr : nullptr, flags));
    if (SUCCEEDED(hr)) {
      pLR->Pitch = lr.pitch;
      pLR->pBits = lr.bits;
      lockBits_ = lr.bits;
      lockFlags_ = flags;
      dxmt9DeviceDebugLog("texture_lock_rect -> pitch=%ld bits=%p", (long)pLR->Pitch, pLR->pBits);
    } else {
      dxmt9DeviceDebugLog("texture_lock_rect -> hr=0x%08x", (unsigned)hr);
    }
    return hr;
  }
  HRESULT STDMETHODCALLTYPE UnlockRect(UINT level) noexcept override {
    // Wine d3d9 conformance: Unlock-with-invalid-level returns
    // INVALIDCALL before reaching the recorder flush.
    if (level >= levelCount_) return D3DERR_INVALIDCALL;
    // T4: user-memory aliasing has no staging copy to flush.
    if (userMemory_ && level == 0) {
      lockBits_ = nullptr;
      if ((lockFlags_ & D3DLOCK_READONLY) == 0u && level == 0u) autogenState_.markDirty();
      lockFlags_ = 0u;
      return S_OK;
    }
    if (level < kMaxUmaLockLevels && (umaLockedMask_ & (1u << level)) != 0u) {
      umaLockedMask_ &= ~(1u << level);
      const auto& slot = umaLocks_[level];
      if (slot.needsX8AlphaFill) {
        fillX8AlphaInPlace(slot.ringPtr, slot.width, slot.height, slot.rowPitch);
      }
      const HRESULT hr = context_ ? context_->CommitPeTextureUmaUploadForChild(
                                        wireObject_, level, slot.width, slot.height, slot.rowPitch,
                                        slot.ringOffset, slot.byteSize)
                                  : D3DERR_INVALIDCALL;
      if (SUCCEEDED(hr)) {
        hasPendingUmaUpload_ = true;
        lastUmaUploadSeq_ = context_ ? context_->CurrentSharedCommandProducerSeqForChild() : 0u;
        if (level == 0u) autogenState_.markDirty();
        lockBits_ = nullptr;
        lockFlags_ = 0u;
      }
      return hr;
    }
    if (context_) {
      const HRESULT flushHr = context_->FlushPeRecorderForTextureHazardForChild(wireObject_);
      if (FAILED(flushHr)) return flushHr;
    }
    dxmt9DeviceDebugLog("texture_unlock_rect texture=%p level=%u", this, (unsigned)level);
    const HRESULT hr = hr32(dxmt9c_texture_unlock_rect(t_, level));
    if (FAILED(hr)) {
      dxmt9DeviceDebugLog("texture_unlock_rect -> hr=0x%08x", (unsigned)hr);
    }
    if (SUCCEEDED(hr)) {
      if ((lockFlags_ & D3DLOCK_READONLY) == 0u && level == 0u) autogenState_.markDirty();
      lockBits_ = nullptr;
      lockFlags_ = 0u;
    }
    return hr;
  }
  HRESULT STDMETHODCALLTYPE AddDirtyRect(const RECT* pRect) noexcept override {
    // visual_add_dirty_rect_policy: AddDirtyRect is only valid for
    // D3DPOOL_MANAGED textures (and SYSTEMMEM-backed Ex-defaultpool). For
    // DEFAULT-pool textures, Wine returns D3DERR_INVALIDCALL.
    if (level0DescValid_ && level0Desc_.pool != D3DPOOL_MANAGED &&
        level0Desc_.pool != D3DPOOL_SYSTEMMEM) {
      return D3DERR_INVALIDCALL;
    }
    // Inverted / empty rect rejection (Wine d3d9: AddDirtyRect validates
    // rect bounds before recording).
    if (pRect) {
      if (pRect->left < 0 || pRect->top < 0 || pRect->right <= pRect->left ||
          pRect->bottom <= pRect->top) {
        return D3DERR_INVALIDCALL;
      }
    }
    return S_OK;
  }
};

/* ── CubeTexture ────────────────────────────────────────────────────────────
 */

class D3D9CubeTextureImpl final : public IDirect3DCubeTexture9 {
  ULONG refs_ = 1;
  D9CTexture* t_;
  IDirect3DDevice9* device_;
  D3D9PeSurfaceTextureContext* context_;
  D3D9PeDiagnosticObserver* diagnostics_;
  DWORD lod_ = 0;
  D3DTEXTUREFILTERTYPE autoGenFilter_ = D3DTEXF_LINEAR;
  bool defaultPoolTracked_ = false;
  dxmt9::d3d9::pe::TextureRef wireObject_{};
  DWORD priorityShadow_ = 0;
  // Owns one unix D9CSurface handle per resolved face/level subresource; every
  // surface wrapper handed out by GetCubeMapSurface borrows from here.
  PeLevelSurfaceCache levelSurfaces_{};
  dxmt9::util::ComPrivateData privateData_{};
  D9CSurfaceDesc level0Desc_{};
  bool level0DescValid_ = false;
  bool isExtendedDevice_ = false;
  DWORD levelCount_ = 0u;
  PeAutogenMipmapState autogenState_;
  static constexpr std::size_t kMaxCubeUmaSlots = 96u;
  std::array<bool, kMaxCubeUmaSlots> umaLocked_{};
  std::array<PeUmaTexLockSlot, kMaxCubeUmaSlots> umaLocks_{};
  std::uint64_t lastUmaUploadSeq_ = 0u;
  bool hasPendingUmaUpload_ = false;

public:
  D3D9CubeTextureImpl(D9CTexture* t, IDirect3DDevice9* device,
                      D3D9PeSurfaceTextureContext* recorder = nullptr,
                      D3D9PeDiagnosticObserver* diagnostics = nullptr,
                      const D9CSurfaceDesc* seededDesc = nullptr, DWORD seededLevelCount = 0u)
      : t_(t),
        device_(device),
        context_(recorder),
        diagnostics_(diagnostics),
        level0Desc_(seededDesc ? *seededDesc : D9CSurfaceDesc{}),
        level0DescValid_(
            t_ && (seededDesc != nullptr || SUCCEEDED(textureLevelDesc(t_, 0, &level0Desc_)))),
        levelCount_(seededLevelCount != 0u ? seededLevelCount
                                           : (t_ ? dxmt9c_texture_get_level_count(t_) : 0u)),
        autogenState_(level0DescValid_ && (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) != 0u) {
    publishTextureVtable(g_cubeTextureVtable, static_cast<IDirect3DBaseTexture9*>(this));
    if (device_) {
      device_->AddRef();
      isExtendedDevice_ = deviceIsExtended(device_);
    }
    dxmt9::d3d9::pe::cacheWireObjectRef(t_, dxmt9c_texture_get_wire_identity, wireObject_);
    trackDefaultPoolResource(context_, defaultPoolTracked_,
                             level0DescValid_ && level0Desc_.pool == D3DPOOL_DEFAULT);
  }
  ~D3D9CubeTextureImpl() {
    untrackDefaultPoolResource(context_, defaultPoolTracked_);
    // Every borrower AddRef'd this container, so no surface wrapper can still
    // be alive here; the level handles may be released before the texture.
    releaseCachedLevelSurfaces(levelSurfaces_);
    dxmt9c_texture_release(t_);
    if (device_) device_->Release();
  }

  D9CTexture* raw() const { return t_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  const dxmt9::d3d9::pe::TextureRef& wireObject() const { return wireObject_; }
  PeAutogenMipmapState& autogenState() noexcept { return autogenState_; }

  bool subresourceIndex(D3DCUBEMAP_FACES face, UINT level, UINT& out) const {
    if (static_cast<UINT>(face) >= 6u || level >= levelCount_) {
      return false;
    }
    out = static_cast<UINT>(face) * levelCount_ + level;
    return true;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    ULONG r = --refs_;
    if (!r) delete this;
    return r;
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
    const DWORD previous = priorityShadow_;
    if (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) priorityShadow_ = newPriority;
    return previous;
  }
  DWORD STDMETHODCALLTYPE GetPriority() noexcept override { return priorityShadow_; }
  // stub: Wine returns S_OK; PreLoad is a hint to copy into VRAM, dxmt9 backing
  // is already Metal GPU-resident.
  void STDMETHODCALLTYPE PreLoad() noexcept override {}
  D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override { return D3DRTYPE_CUBETEXTURE; }
  DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) noexcept override {
    return setTextureLod(context_, wireObject_, t_, level0Desc_, level0DescValid_, levelCount_,
                         lod_, lod);
  }
  DWORD STDMETHODCALLTYPE GetLOD() noexcept override {
    return (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) ? lod_ : 0;
  }
  DWORD STDMETHODCALLTYPE GetLevelCount() noexcept override { return levelCount_; }
  HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE filter) noexcept override {
    return setAutoGenFilter(autoGenFilter_, filter);
  }
  D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() noexcept override {
    return autoGenFilter_;
  }
  void STDMETHODCALLTYPE GenerateMipSubLevels() noexcept override {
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
    return d3d9PeWithChildCallScope(
        diagnostics_, "CubeTexture::GetLevelDesc", DXMT9_PE_CALLSITE_PC(),
        [&](auto& peCall) __attribute__((always_inline)) noexcept -> HRESULT {
          const auto finishPeCall = [&](HRESULT hr) noexcept {
            return peCall.finish("CubeTexture::GetLevelDesc", hr);
          };
          if (!pD) return finishPeCall(D3DERR_INVALIDCALL);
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
          return finishPeCall(hr);
        });
  }
  HRESULT STDMETHODCALLTYPE GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level,
                                              IDirect3DSurface9** ppS) noexcept override {
    return d3d9PeWithChildCallScope(
        diagnostics_, "CubeTexture::GetCubeMapSurface", DXMT9_PE_CALLSITE_PC(),
        [&](auto& peCall) __attribute__((always_inline)) noexcept -> HRESULT {
          const auto finishPeCall = [&](HRESULT hr) noexcept {
            return peCall.finish("CubeTexture::GetCubeMapSurface", hr);
          };
          if (!ppS) return finishPeCall(D3DERR_INVALIDCALL);
          *ppS = nullptr;
          dxmt9DeviceDebugLog("cube_get_surface_level this=%p face=%u level=%u", this,
                              static_cast<unsigned>(face), level);
          UINT idx = 0;
          if (!subresourceIndex(face, level, idx)) {
            dxmt9DeviceDebugLog("cube_get_surface_level this=%p face=%u level=%u -> invalid", this,
                                static_cast<unsigned>(face), level);
            return finishPeCall(D3DERR_INVALIDCALL);
          }
          if (peLevelSurfaceCacheEnabled()) {
            if (const auto* hit = levelSurfaces_.find(idx)) {
              const PeBorrowedSurfaceHandle borrowed{&hit->wire, &hit->desc, hit->descValid};
              *ppS = peNewNoexcept<D3D9SurfaceImpl>(
                  hit->handle, device_, static_cast<IDirect3DBaseTexture9*>(this), context_,
                  diagnostics_, true, nullptr, 0, &wireObject_, idx, &borrowed);
              if (!*ppS) return finishPeCall(E_OUTOFMEMORY);
              return finishPeCall(S_OK);
            }
            if (level0DescValid_ && PeLevelSurfaceCache::cacheable(idx)) {
              D9CSurfaceDesc derived{};
              if (deriveTextureLevelDesc(true, level0Desc_, levelCount_, level, &derived)) {
                derived.resourceType = D3DRTYPE_SURFACE;
                derived.depth = 1u;
                const PeLazyLevelSurfaceSource lazySource{
                    t_, &levelSurfaces_, &level0Desc_, idx, levelCount_, level, derived};
                *ppS = peNewNoexcept<D3D9SurfaceImpl>(
                    nullptr, device_, static_cast<IDirect3DBaseTexture9*>(this), context_,
                    diagnostics_, true, nullptr, 0, &wireObject_, idx, nullptr, nullptr,
                    &lazySource);
                if (!*ppS) return finishPeCall(E_OUTOFMEMORY);
                return finishPeCall(S_OK);
              }
            }
            bool levelMissing = false;
            const auto* entry = resolveCachedLevelSurface(t_, levelSurfaces_, idx, levelMissing,
                                                          level0DescValid_ ? &level0Desc_ : nullptr,
                                                          levelCount_, level);
            if (entry) {
              const PeBorrowedSurfaceHandle borrowed{&entry->wire, &entry->desc, entry->descValid};
              *ppS = peNewNoexcept<D3D9SurfaceImpl>(
                  entry->handle, device_, static_cast<IDirect3DBaseTexture9*>(this), context_,
                  diagnostics_, true, nullptr, 0, &wireObject_, idx, &borrowed);
              if (!*ppS) return finishPeCall(E_OUTOFMEMORY);
              dxmt9DeviceDebugLog(
                  "cube_get_surface_level this=%p face=%u level=%u -> surface=%p "
                  "(cached)",
                  this, static_cast<unsigned>(face), level, *ppS);
              return finishPeCall(S_OK);
            }
            if (levelMissing) {
              dxmt9DeviceDebugLog("cube_get_surface_level this=%p face=%u level=%u -> invalid",
                                  this, static_cast<unsigned>(face), level);
              return finishPeCall(D3DERR_INVALIDCALL);
            }
          }
          D9CSurface* s = dxmt9c_texture_get_surface_level(t_, idx);
          if (!s) {
            dxmt9DeviceDebugLog("cube_get_surface_level this=%p face=%u level=%u -> invalid", this,
                                static_cast<unsigned>(face), level);
            return finishPeCall(D3DERR_INVALIDCALL);
          }
          *ppS = peNewNoexcept<D3D9SurfaceImpl>(s, device_,
                                                static_cast<IDirect3DBaseTexture9*>(this), context_,
                                                diagnostics_, true, nullptr, 0, &wireObject_, idx);
          if (!*ppS) {
            dxmt9c_surface_release(s);
            return finishPeCall(E_OUTOFMEMORY);
          }
          dxmt9DeviceDebugLog("cube_get_surface_level this=%p face=%u level=%u -> surface=%p", this,
                              static_cast<unsigned>(face), level, *ppS);
          return finishPeCall(S_OK);
        });
  }
  HRESULT STDMETHODCALLTYPE LockRect(D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT* pLR,
                                     const RECT* pRect, DWORD flags) noexcept override {
    if (diagnostics_)
      diagnostics_->notifyFirstCallAfterPresent("CubeTexture::LockRect", DXMT9_PE_CALLSITE_PC());
    if (!pLR) return D3DERR_INVALIDCALL;
    UINT idx = 0;
    if (!subresourceIndex(face, level, idx)) return D3DERR_INVALIDCALL;
    D9CSurfaceDesc desc{};
    const bool haveDesc =
        deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, level, &desc) ||
        SUCCEEDED(textureLevelDesc(t_, level, &desc));
    const bool isRtOrDs =
        haveDesc && (desc.usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0u;
    if (context_ && wireObject_.valid() && haveDesc && !isRtOrDs &&
        isFullExtentRect(pRect, desc.width, desc.height) && (flags & D3DLOCK_READONLY) == 0u &&
        idx < kMaxCubeUmaSlots && !umaLocked_[idx] &&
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
          umaLocks_[idx] = PeUmaTexLockSlot{
              .ringPtr = ringPtr,
              .ringOffset = ringOffset,
              .byteSize = byteSize,
              .rowPitch = rowPitch,
              .width = desc.width,
              .height = desc.height,
              .needsX8AlphaFill = needsX8,
          };
          umaLocked_[idx] = true;
          pLR->Pitch = static_cast<INT>(rowPitch);
          pLR->pBits = ringPtr;
          return S_OK;
        }
      }
    }
    if (hasPendingUmaUpload_ && lastUmaUploadSeq_ != 0u && context_ &&
        context_->CompletedSharedCommandSeqForChild() >= lastUmaUploadSeq_) {
      hasPendingUmaUpload_ = false;
      lastUmaUploadSeq_ = 0u;
    }
    if (isRtOrDs || hasPendingUmaUpload_) {
      const HRESULT flushHr = flushChildRecorder(context_);
      if (FAILED(flushHr)) return flushHr;
      hasPendingUmaUpload_ = false;
      lastUmaUploadSeq_ = 0u;
    } else if (context_ && wireObject_.valid()) {
      const HRESULT flushHr = context_->FlushPeRecorderForTextureHazardForChild(wireObject_);
      if (FAILED(flushHr)) return flushHr;
    }
    D9CLockedRect lr{};
    D9CRect cr{};
    if (pRect) cr = toR(*pRect);
    HRESULT hr = hr32(dxmt9c_texture_lock_rect(t_, idx, &lr, pRect ? &cr : nullptr, flags));
    if (SUCCEEDED(hr)) {
      pLR->Pitch = lr.pitch;
      pLR->pBits = lr.bits;
    }
    return hr;
  }
  HRESULT STDMETHODCALLTYPE UnlockRect(D3DCUBEMAP_FACES face, UINT level) noexcept override {
    UINT idx = 0;
    if (!subresourceIndex(face, level, idx)) return D3DERR_INVALIDCALL;
    if (idx < kMaxCubeUmaSlots && umaLocked_[idx]) {
      umaLocked_[idx] = false;
      const auto& slot = umaLocks_[idx];
      if (slot.needsX8AlphaFill) {
        fillX8AlphaInPlace(slot.ringPtr, slot.width, slot.height, slot.rowPitch);
      }
      const HRESULT hr = context_ ? context_->CommitPeTextureUmaUploadForChild(
                                        wireObject_, idx, slot.width, slot.height, slot.rowPitch,
                                        slot.ringOffset, slot.byteSize)
                                  : D3DERR_INVALIDCALL;
      if (SUCCEEDED(hr)) {
        hasPendingUmaUpload_ = true;
        lastUmaUploadSeq_ = context_ ? context_->CurrentSharedCommandProducerSeqForChild() : 0u;
        if (level == 0u) autogenState_.markDirty();
      }
      return hr;
    }
    if (context_) {
      const HRESULT flushHr = context_->FlushPeRecorderForTextureHazardForChild(wireObject_);
      if (FAILED(flushHr)) return flushHr;
    }
    const HRESULT hr = hr32(dxmt9c_texture_unlock_rect(t_, idx));
    if (SUCCEEDED(hr) && level == 0u) autogenState_.markDirty();

    return hr;
  }
  HRESULT STDMETHODCALLTYPE AddDirtyRect(D3DCUBEMAP_FACES, const RECT*) noexcept override {
    return S_OK;
  }
};

/* ── Volume ─────────────────────────────────────────────────────────────────
 */

class D3D9VolumeImpl final : public IDirect3DVolume9 {
  ULONG refs_ = 1;
  D9CTexture* t_;
  IDirect3DDevice9* device_;
  IUnknown* container_;
  D3D9PeSurfaceTextureContext* context_;
  D3D9PeDiagnosticObserver* diagnostics_;
  UINT level_;
  bool defaultPoolTracked_ = false;
  bool isExtendedDevice_ = false;
  dxmt9::d3d9::pe::TextureRef wireObject_{};
  dxmt9::util::ComPrivateData privateData_{};

public:
  D3D9VolumeImpl(D9CTexture* t, IDirect3DDevice9* device, IUnknown* container,
                 D3D9PeSurfaceTextureContext* recorder, D3D9PeDiagnosticObserver* diagnostics,
                 UINT level, const dxmt9::d3d9::pe::TextureRef& ownerWireObject)
      : t_(t),
        device_(device),
        container_(container),
        context_(recorder),
        diagnostics_(diagnostics),
        level_(level),
        wireObject_(ownerWireObject) {
    if (t_) dxmt9c_texture_addref(t_);
    if (device_) {
      device_->AddRef();
      isExtendedDevice_ = deviceIsExtended(device_);
    }
    if (container_) container_->AddRef();
    trackDefaultPoolResource(context_, defaultPoolTracked_, textureIsDefaultPool(t_));
  }
  ~D3D9VolumeImpl() {
    untrackDefaultPoolResource(context_, defaultPoolTracked_);
    if (t_) dxmt9c_texture_release(t_);
    if (container_) container_->Release();
    if (device_) device_->Release();
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    ULONG r = --refs_;
    if (!r) delete this;
    return r;
  }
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
    return d3d9PeWithChildCallScope(
        diagnostics_, "Volume::GetDesc", DXMT9_PE_CALLSITE_PC(),
        [&](auto& peCall) __attribute__((always_inline)) noexcept -> HRESULT {
          const auto finishPeCall = [&](HRESULT hr) noexcept {
            return peCall.finish("Volume::GetDesc", hr);
          };
          if (!pD) return finishPeCall(D3DERR_INVALIDCALL);
          D9CSurfaceDesc sd{};
          const HRESULT hr = hr32(dxmt9c_texture_get_level_desc(t_, level_, &sd));
          if (FAILED(hr)) return finishPeCall(hr);
          pD->Format = static_cast<D3DFORMAT>(sd.format);
          pD->Type = D3DRTYPE_VOLUME;
          pD->Usage = sd.usage;
          pD->Pool = static_cast<D3DPOOL>(sd.pool);
          pD->Width = sd.width;
          pD->Height = sd.height;
          pD->Depth = sd.depth;
          return finishPeCall(S_OK);
        });
  }
  HRESULT STDMETHODCALLTYPE LockBox(D3DLOCKED_BOX* locked, const D3DBOX* box,
                                    DWORD flags) noexcept override {
    if (diagnostics_)
      diagnostics_->notifyFirstCallAfterPresent("Volume::LockBox", DXMT9_PE_CALLSITE_PC());
    const HRESULT hr = lockTextureBox(t_, level_, locked, box, flags, context_);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE UnlockBox() noexcept override {
    const HRESULT hr = unlockTextureBox(t_, level_, wireObject_, context_);

    return hr;
  }
};

/* ── VolumeTexture ──────────────────────────────────────────────────────────
 */

class D3D9VolumeTextureImpl final : public IDirect3DVolumeTexture9 {
  ULONG refs_ = 1;
  D9CTexture* t_;
  IDirect3DDevice9* device_;
  D3D9PeSurfaceTextureContext* context_;
  D3D9PeDiagnosticObserver* diagnostics_;
  DWORD lod_ = 0;
  D3DTEXTUREFILTERTYPE autoGenFilter_ = D3DTEXF_LINEAR;
  bool defaultPoolTracked_ = false;
  dxmt9::d3d9::pe::TextureRef wireObject_{};
  DWORD priorityShadow_ = 0;
  dxmt9::util::ComPrivateData privateData_{};
  D9CSurfaceDesc level0Desc_{};
  bool level0DescValid_ = false;
  bool isExtendedDevice_ = false;
  DWORD levelCount_ = 0u;
  PeAutogenMipmapState autogenState_;

public:
  D3D9VolumeTextureImpl(D9CTexture* t, IDirect3DDevice9* device,
                        D3D9PeSurfaceTextureContext* recorder = nullptr,
                        D3D9PeDiagnosticObserver* diagnostics = nullptr,
                        const D9CSurfaceDesc* seededDesc = nullptr, DWORD seededLevelCount = 0u)
      : t_(t),
        device_(device),
        context_(recorder),
        diagnostics_(diagnostics),
        level0Desc_(seededDesc ? *seededDesc : D9CSurfaceDesc{}),
        level0DescValid_(
            t_ && (seededDesc != nullptr || SUCCEEDED(textureLevelDesc(t_, 0, &level0Desc_)))),
        levelCount_(seededLevelCount != 0u ? seededLevelCount
                                           : (t_ ? dxmt9c_texture_get_level_count(t_) : 0u)),
        autogenState_(level0DescValid_ && (level0Desc_.usage & D3DUSAGE_AUTOGENMIPMAP) != 0u) {
    publishTextureVtable(g_volumeTextureVtable, static_cast<IDirect3DBaseTexture9*>(this));
    if (device_) {
      device_->AddRef();
      isExtendedDevice_ = deviceIsExtended(device_);
    }
    dxmt9::d3d9::pe::cacheWireObjectRef(t_, dxmt9c_texture_get_wire_identity, wireObject_);
    trackDefaultPoolResource(context_, defaultPoolTracked_,
                             level0DescValid_ && level0Desc_.pool == D3DPOOL_DEFAULT);
  }
  ~D3D9VolumeTextureImpl() {
    untrackDefaultPoolResource(context_, defaultPoolTracked_);
    dxmt9c_texture_release(t_);
    if (device_) device_->Release();
  }

  D9CTexture* raw() const { return t_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  const dxmt9::d3d9::pe::TextureRef& wireObject() const { return wireObject_; }
  PeAutogenMipmapState& autogenState() noexcept { return autogenState_; }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    ULONG r = --refs_;
    if (!r) delete this;
    return r;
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
    const DWORD previous = priorityShadow_;
    if (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) priorityShadow_ = newPriority;
    return previous;
  }
  DWORD STDMETHODCALLTYPE GetPriority() noexcept override { return priorityShadow_; }
  // stub: Wine returns S_OK; PreLoad is a hint to copy into VRAM, dxmt9 backing
  // is already Metal GPU-resident.
  void STDMETHODCALLTYPE PreLoad() noexcept override {}
  D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override { return D3DRTYPE_VOLUMETEXTURE; }
  DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) noexcept override {
    return setTextureLod(context_, wireObject_, t_, level0Desc_, level0DescValid_, levelCount_,
                         lod_, lod);
  }
  DWORD STDMETHODCALLTYPE GetLOD() noexcept override {
    return (level0DescValid_ && level0Desc_.pool == D3DPOOL_MANAGED) ? lod_ : 0;
  }
  DWORD STDMETHODCALLTYPE GetLevelCount() noexcept override { return levelCount_; }
  HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE filter) noexcept override {
    return setAutoGenFilter(autoGenFilter_, filter);
  }
  D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() noexcept override {
    return autoGenFilter_;
  }
  void STDMETHODCALLTYPE GenerateMipSubLevels() noexcept override {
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
    return d3d9PeWithChildCallScope(
        diagnostics_, "VolumeTexture::GetLevelDesc", DXMT9_PE_CALLSITE_PC(),
        [&](auto& peCall) __attribute__((always_inline)) noexcept -> HRESULT {
          const auto finishPeCall = [&](HRESULT hr) noexcept {
            return peCall.finish("VolumeTexture::GetLevelDesc", hr);
          };
          if (!pD) return finishPeCall(D3DERR_INVALIDCALL);
          D9CSurfaceDesc sd{};
          HRESULT hr = S_OK;
          if (deriveTextureLevelDesc(level0DescValid_, level0Desc_, levelCount_, level, &sd)) {
            hr = S_OK;
          } else {
            hr = hr32(dxmt9c_texture_get_level_desc(t_, level, &sd));
          }
          if (FAILED(hr)) return finishPeCall(hr);
          pD->Format = static_cast<D3DFORMAT>(sd.format);
          pD->Type = D3DRTYPE_VOLUME;
          pD->Usage = sd.usage;
          pD->Pool = static_cast<D3DPOOL>(sd.pool);
          pD->Width = sd.width;
          pD->Height = sd.height;
          pD->Depth = sd.depth;
          return finishPeCall(S_OK);
        });
  }
  HRESULT STDMETHODCALLTYPE GetVolumeLevel(UINT level,
                                           IDirect3DVolume9** ppVolume) noexcept override {
    return d3d9PeWithChildCallScope(
        diagnostics_, "VolumeTexture::GetVolumeLevel", DXMT9_PE_CALLSITE_PC(),
        [&](auto& peCall) __attribute__((always_inline)) noexcept -> HRESULT {
          const auto finishPeCall = [&](HRESULT hr) noexcept {
            return peCall.finish("VolumeTexture::GetVolumeLevel", hr);
          };
          if (!ppVolume) return finishPeCall(D3DERR_INVALIDCALL);
          *ppVolume = nullptr;
          if (level >= levelCount_) return finishPeCall(D3DERR_INVALIDCALL);
          *ppVolume =
              peNewNoexcept<D3D9VolumeImpl>(t_, device_, static_cast<IDirect3DBaseTexture9*>(this),
                                            context_, diagnostics_, level, wireObject_);
          if (!*ppVolume) return finishPeCall(E_OUTOFMEMORY);
          return finishPeCall(S_OK);
        });
  }
  HRESULT STDMETHODCALLTYPE LockBox(UINT level, D3DLOCKED_BOX* locked, const D3DBOX* box,
                                    DWORD flags) noexcept override {
    if (diagnostics_)
      diagnostics_->notifyFirstCallAfterPresent("VolumeTexture::LockBox", DXMT9_PE_CALLSITE_PC());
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
        if (!lockDiscardIsValid(flags, desc.usage)) return D3DERR_INVALIDCALL;
        if ((flags & D3DLOCK_READONLY) && (D3DPOOL)desc.pool == D3DPOOL_DEFAULT)
          return D3DERR_INVALIDCALL;
      }
    }
    const HRESULT hr = lockTextureBox(t_, level, locked, box, flags, context_);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE UnlockBox(UINT level) noexcept override {
    if (level >= levelCount_) return D3DERR_INVALIDCALL;
    const HRESULT hr = unlockTextureBox(t_, level, wireObject_, context_);
    if (SUCCEEDED(hr) && level == 0u) autogenState_.markDirty();

    return hr;
  }
  HRESULT STDMETHODCALLTYPE AddDirtyBox(const D3DBOX*) noexcept override {
    // stub: Wine returns S_OK; dxmt9 uploads dirty regions via the chunk recorder,
    // AddDirtyBox is an optimization hint.
    return S_OK;
  }
};

/* =========================================================================
 * Public factory + trusted reference helpers for surface/texture family.
 * ========================================================================= */

namespace {

template <typename Impl>
Impl* validatedPeTextureImpl(IDirect3DBaseTexture9* texture,
                             const std::atomic<const void*>& cachedVtable) noexcept {
  const void* vptr = *reinterpret_cast<const void* const*>(texture);
  const void* expected = cachedVtable.load(std::memory_order_acquire);
  Impl* impl =
      (vptr && vptr == expected) ? static_cast<Impl*>(texture) : dynamic_cast<Impl*>(texture);
  return impl && static_cast<IDirect3DBaseTexture9*>(impl) == texture ? impl : nullptr;
}

D3D9SurfaceImpl* validatedPeSurfaceImpl(IDirect3DSurface9* surface) noexcept {
  if (!surface) return nullptr;
  const void* vptr = *reinterpret_cast<const void* const*>(surface);
  const void* expected = g_surfaceVtable.load(std::memory_order_acquire);
  auto* impl = (vptr && vptr == expected) ? static_cast<D3D9SurfaceImpl*>(surface)
                                          : dynamic_cast<D3D9SurfaceImpl*>(surface);
  return impl && static_cast<IDirect3DSurface9*>(impl) == surface ? impl : nullptr;
}

template <typename Fn>
bool withPeAutogenTexture(IDirect3DBaseTexture9* texture, Fn&& fn) noexcept {
  if (!texture) return false;
  const void* vptr = *reinterpret_cast<const void* const*>(texture);
  if (vptr && vptr == g_texture2dVtable.load(std::memory_order_acquire)) {
    fn(*static_cast<D3D9TextureImpl*>(texture));
    return true;
  }
  if (vptr && vptr == g_cubeTextureVtable.load(std::memory_order_acquire)) {
    fn(*static_cast<D3D9CubeTextureImpl*>(texture));
    return true;
  }
  if (vptr && vptr == g_volumeTextureVtable.load(std::memory_order_acquire)) {
    fn(*static_cast<D3D9VolumeTextureImpl*>(texture));
    return true;
  }
  if (auto* impl = validatedPeTextureImpl<D3D9TextureImpl>(texture, g_texture2dVtable)) {
    fn(*impl);
    return true;
  }
  if (auto* impl = validatedPeTextureImpl<D3D9CubeTextureImpl>(texture, g_cubeTextureVtable)) {
    fn(*impl);
    return true;
  }
  if (auto* impl = validatedPeTextureImpl<D3D9VolumeTextureImpl>(texture, g_volumeTextureVtable)) {
    fn(*impl);
    return true;
  }
  return false;
}

}  // namespace

bool D3D9PeAnyAutogenTextureCreated() noexcept {
  return gAnyPeAutogenTextureCreated.load(std::memory_order_acquire);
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
  auto* impl = validatedPeSurfaceImpl(surface);
  if (!impl) return;
  withPeAutogenTexture(impl->textureContainer(),
                       [](auto& texture) noexcept { texture.autogenState().markDirty(); });
}

bool D3D9PeSurfaceHasAutogenTexture(IDirect3DSurface9* surface) noexcept {
  if (!surface || !D3D9PeAnyAutogenTextureCreated()) return false;
  auto* impl = validatedPeSurfaceImpl(surface);
  if (!impl) return false;
  bool hasAutogen = false;
  withPeAutogenTexture(impl->textureContainer(), [&](auto& texture) noexcept {
    hasAutogen = texture.autogenState().value.enabled;
  });
  return hasAutogen;
}

IDirect3DSurface9* CreatePeSurface(D9CSurface* surface, IDirect3DDevice9* device,
                                   IUnknown* container, D3D9PeSurfaceTextureContext* recorder,
                                   D3D9PeDiagnosticObserver* diagnostics, bool trackDefaultPool,
                                   void* userMemory, int32_t userMemoryPitch,
                                   const D9CSurfaceDesc* seededDesc) noexcept {
  return peNewNoexcept<D3D9SurfaceImpl>(surface, device, container, recorder, diagnostics,
                                        trackDefaultPool, userMemory, userMemoryPitch, nullptr, 0u,
                                        nullptr, seededDesc);
}

void D3D9PeBackBufferCacheCredit::acquire(IDirect3DSurface9* object) noexcept {
  static_cast<D3D9SurfaceImpl*>(object)->acquireCacheCredit();
}

void D3D9PeBackBufferCacheCredit::release(IDirect3DSurface9* object) noexcept {
  static_cast<D3D9SurfaceImpl*>(object)->releaseCacheCredit();
}

IDirect3DTexture9* CreatePeTexture(D9CTexture* texture, IDirect3DDevice9* device,
                                   D3D9PeSurfaceTextureContext* recorder,
                                   D3D9PeDiagnosticObserver* diagnostics, void* userMemory,
                                   int32_t userMemoryPitch, const D9CSurfaceDesc* seededDesc,
                                   DWORD seededLevelCount) noexcept {
  return peNewNoexcept<D3D9TextureImpl>(texture, device, recorder, diagnostics, userMemory,
                                        userMemoryPitch, seededDesc, seededLevelCount);
}

IDirect3DVolumeTexture9* CreatePeVolumeTexture(D9CTexture* texture, IDirect3DDevice9* device,
                                               D3D9PeSurfaceTextureContext* recorder,
                                               D3D9PeDiagnosticObserver* diagnostics,
                                               const D9CSurfaceDesc* seededDesc,
                                               DWORD seededLevelCount) noexcept {
  return peNewNoexcept<D3D9VolumeTextureImpl>(texture, device, recorder, diagnostics, seededDesc,
                                              seededLevelCount);
}

IDirect3DCubeTexture9* CreatePeCubeTexture(D9CTexture* texture, IDirect3DDevice9* device,
                                           D3D9PeSurfaceTextureContext* recorder,
                                           D3D9PeDiagnosticObserver* diagnostics,
                                           const D9CSurfaceDesc* seededDesc,
                                           DWORD seededLevelCount) noexcept {
  return peNewNoexcept<D3D9CubeTextureImpl>(texture, device, recorder, diagnostics, seededDesc,
                                            seededLevelCount);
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
  if (vptr && vptr == g_texture2dVtable.load(std::memory_order_acquire)) {
    return validateTextureImpl(static_cast<D3D9TextureImpl*>(object), object, expectedOwnerDevice,
                               dxmt9::d3d9::pe::PeConcreteObjectKind::Texture2D, out);
  }
  if (vptr && vptr == g_cubeTextureVtable.load(std::memory_order_acquire)) {
    return validateTextureImpl(static_cast<D3D9CubeTextureImpl*>(object), object,
                               expectedOwnerDevice,
                               dxmt9::d3d9::pe::PeConcreteObjectKind::CubeTexture, out);
  }
  if (vptr && vptr == g_volumeTextureVtable.load(std::memory_order_acquire)) {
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
