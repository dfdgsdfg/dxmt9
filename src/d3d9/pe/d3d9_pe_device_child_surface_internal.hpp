#pragma once

/* Internal shared definitions for d3d9_pe_device_child_surface.cpp and
 * d3d9_pe_device_child_texture.cpp. Neither TU may include d3d9_pe_device_child.hpp
 * or reference recorder_. */

#include "d3d9_pe_child_factories.hpp"
#include "d3d9_pe_cached_com_lifetime.hpp"
#include "d3d9_pe_autogen_mipmap.hpp"
#include "d3d9_pe_child_scopes.hpp"
#include "d3d9_pe_child_validation.hpp"
#include "d3d9_pe_hot_child_header.hpp"
#include "d3d9_pe_hot_knobs.hpp"
#include "d3d9_pe_validated_object_writer.hpp"

#include "d3d9_pe_level_surface_cache.hpp"
#include "com/com_private_data.hpp"
#include "config/config.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <limits>
#include <new>
#include <cstring>
#include <vector>

template <typename T, typename... Args>
T* peNewNoexcept(Args&&... args) noexcept {
  try {
    return new (std::nothrow) T(std::forward<Args>(args)...);
  } catch (...) {
    return nullptr;
  }
}

inline void publishVtable(std::atomic<const void*>& slot, const void* iface) noexcept {
  if (!iface) return;
  if (slot.load(std::memory_order_relaxed) == nullptr) {
    slot.store(*reinterpret_cast<const void* const*>(iface), std::memory_order_release);
  }
}

inline void publishTextureVtable(std::atomic<const void*>& slot,
                                 IDirect3DBaseTexture9* iface) noexcept {
  publishVtable(slot, iface);
}

inline HRESULT hr32(int32_t r) {
  return (HRESULT)r;
}

inline void dxmt9DeviceDebugLogImpl(const char* fmt, ...) noexcept {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Debug, "dxmt9-device", fmt, args);
  va_end(args);
}

inline bool dxmt9DeviceDebugLogEnabled() noexcept {
  return dxmt9::d3d9::pe::dxmt9PeHotDebugLogEnabledDirect();
}

#define dxmt9DeviceDebugLog(...)            \
  do {                                      \
    if (dxmt9DeviceDebugLogEnabled()) {     \
      dxmt9DeviceDebugLogImpl(__VA_ARGS__); \
    }                                       \
  } while (0)

[[nodiscard]] inline HRESULT setPrivateData(dxmt9::util::ComPrivateData& storage, REFGUID guid,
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

[[nodiscard]] inline HRESULT getPrivateData(dxmt9::util::ComPrivateData& storage, REFGUID guid,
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

[[nodiscard]] inline HRESULT freePrivateData(dxmt9::util::ComPrivateData& storage, REFGUID guid,
                                             const char* label, const void* self) {
  HRESULT hr = storage.removeData(guid);
  dxmt9DeviceDebugLog("%s_free_private_data this=%p -> hr=0x%08x", label, self, (unsigned)hr);
  return hr;
}

inline D9CRect toR(const RECT& r) {
  D9CRect c;
  c.left = r.left;
  c.top = r.top;
  c.right = r.right;
  c.bottom = r.bottom;
  return c;
}

inline D9CRect toR(const D3DBOX& b) {
  D9CRect c;
  c.left = static_cast<int32_t>(b.Left);
  c.top = static_cast<int32_t>(b.Top);
  c.right = static_cast<int32_t>(b.Right);
  c.bottom = static_cast<int32_t>(b.Bottom);
  return c;
}

[[nodiscard]] inline HRESULT flushChildRecorder(D3D9PeSurfaceTextureContext* recorder) {
  return recorder ? recorder->FlushPeRecorderForChild() : S_OK;
}

[[nodiscard]] inline HRESULT textureLevelDesc(D9CTexture* texture, UINT level,
                                              D9CSurfaceDesc* desc) {
  if (!texture || !desc) return D3DERR_INVALIDCALL;
  return hr32(dxmt9c_texture_get_level_desc(texture, level, desc));
}

[[nodiscard]] inline bool deriveTextureLevelDesc(bool level0DescValid,
                                                 const D9CSurfaceDesc& level0Desc, UINT levelCount,
                                                 UINT level, D9CSurfaceDesc* out) noexcept {
  if (!level0DescValid || !out || level >= levelCount) return false;
  *out = level0Desc;
  const UINT shift = std::min<UINT>(level, 31u);
  out->width = std::max<uint32_t>(1u, level0Desc.width >> shift);
  out->height = std::max<uint32_t>(1u, level0Desc.height >> shift);
  return true;
}

inline bool textureIsManaged(D9CTexture* texture) {
  D9CSurfaceDesc desc{};
  return SUCCEEDED(textureLevelDesc(texture, 0, &desc)) && desc.pool == D3DPOOL_MANAGED;
}

inline bool textureIsAutogen(D9CTexture* texture) {
  D9CSurfaceDesc desc{};
  return SUCCEEDED(textureLevelDesc(texture, 0, &desc)) &&
         (desc.usage & D3DUSAGE_AUTOGENMIPMAP) != 0u;
}

// Wine d3d9 conformance: rect/box bounds check shared by surface and
// texture/cube/volume Lock paths. Returns false when the rect is
// degenerate (right<=left, bottom<=top), has negative origins, or
// exceeds the surface dimensions. Matches wined3d's
// wined3d_resource_check_box_dimensions for the 2D case.
inline bool rectWithinExtents(const RECT* r, UINT width, UINT height) {
  if (!r) return true;
  if (r->left < 0 || r->top < 0) return false;
  if (r->right <= r->left || r->bottom <= r->top) return false;
  if (static_cast<UINT>(r->right) > width || static_cast<UINT>(r->bottom) > height) {
    return false;
  }
  return true;
}

inline bool boxWithinExtents(const D3DBOX* b, UINT width, UINT height, UINT depth) {
  if (!b) return true;
  if (b->Right <= b->Left || b->Bottom <= b->Top || b->Back <= b->Front) return false;
  if (b->Right > width || b->Bottom > height || b->Back > depth) return false;
  return true;
}

inline bool formatIsBlockCompressed(uint32_t fmt);

// D3DLOCK_DISCARD is only valid on textures created with D3DUSAGE_DYNAMIC.
inline bool lockDiscardIsValid(DWORD flags, DWORD usage) {
  if ((flags & D3DLOCK_DISCARD) == 0) return true;
  return (usage & D3DUSAGE_DYNAMIC) != 0;
}

// Wine d3d9 test_resource_access (base-pool variant, device.c:13659): on a
// non-Ex device, a DEFAULT-pool surface is only lockable if the underlying
// resource was created with D3DUSAGE_DYNAMIC. RENDERTARGET / DEPTHSTENCIL /
// 0-usage DEFAULT surfaces return D3DERR_INVALIDCALL from Lock. Ex devices
// relax the 0-usage case (covered by test_resource_access_ex_pool_policy).
// Callers pass `is_ex=true` to skip the gate entirely.
inline bool defaultPoolLockAllowed(uint32_t pool, DWORD usage, bool is_ex) {
  if (is_ex) return true;
  if (pool != D3DPOOL_DEFAULT) return true;
  return (usage & D3DUSAGE_DYNAMIC) != 0;
}

// Returns true if the device that owns this child resource was created via
// IDirect3D9Ex::CreateDeviceEx (i.e. the COM object exposes
// IID_IDirect3DDevice9Ex). Used to gate the base-vs-Ex Lock policy split.
inline bool deviceIsExtended(IDirect3DDevice9* device) {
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
inline bool formatIsBlockCompressed(uint32_t fmt) {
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
inline uint32_t formatBytesPerPixel(uint32_t fmt) {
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

inline bool loadSurfaceDesc(D9CSurface* surface, D9CSurfaceDesc& desc) {
  return surface && SUCCEEDED(hr32(dxmt9c_surface_get_desc(surface, &desc)));
}

inline bool surfaceIsDefaultPool(const D9CSurfaceDesc& desc, bool valid) {
  return valid && desc.pool == D3DPOOL_DEFAULT;
}

inline bool textureIsDefaultPool(D9CTexture* texture) {
  if (!texture) return false;
  D9CSurfaceDesc desc{};
  return SUCCEEDED(textureLevelDesc(texture, 0, &desc)) && desc.pool == D3DPOOL_DEFAULT;
}

// Wine d3d9 resource_priority_pool_policy: SetPriority only stores the
// value on D3DPOOL_MANAGED resources; DEFAULT / SYSTEMMEM / SCRATCH ignore
// the new value but still return the previous shadow.
inline bool surfacePriorityWriteable(const D9CSurfaceDesc& desc, bool valid) {
  return valid && desc.pool == D3DPOOL_MANAGED;
}

inline void trackDefaultPoolResource(D3D9PeSurfaceTextureContext* recorder, bool& tracked,
                                     bool shouldTrack) {
  if (!recorder || !shouldTrack || tracked) return;
  tracked = true;
  recorder->AddDefaultPoolResourceRefForChild();
}

inline void untrackDefaultPoolResource(D3D9PeSurfaceTextureContext* recorder, bool& tracked) {
  if (!recorder || !tracked) return;
  tracked = false;
  recorder->ReleaseDefaultPoolResourceRefForChild();
}

inline HRESULT cachedSurfaceDescOrFetch(D9CSurface* surface, const D9CSurfaceDesc& cached,
                                        bool cachedValid, D9CSurfaceDesc& desc) {
  if (cachedValid) {
    desc = cached;
    return S_OK;
  }
  return hr32(dxmt9c_surface_get_desc(surface, &desc));
}

inline void fillSurfaceDesc(const D9CSurfaceDesc& src, D3DSURFACE_DESC& dst) {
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

constexpr bool peLevelSurfaceCacheEnabled() noexcept {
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
inline const PeLevelSurfaceEntry* resolveCachedLevelSurface(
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
  D9CWireObjectIdentity wireId{};
  entry.handle = dxmt9c_texture_get_surface_level(texture, index, &wireId);
  if (!entry.handle) {
    levelMissing = true;
    return nullptr;
  }
  dxmt9::d3d9::pe::cacheWireObjectRef(entry.handle, dxmt9c_surface_get_wire_identity, entry.wire,
                                      &wireId);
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
inline void releaseCachedLevelSurfaces(PeLevelSurfaceCache& cache,
                                       D3D9PeSurfaceTextureContext* context = nullptr) noexcept {
  cache.releaseAll([context](PeLevelSurfaceEntry& entry) noexcept {
    if (context) {
      context->ReleaseUnixHandleDeferredForChild(D9C_CHUNK_HANDLE_KIND_SURFACE, entry.handle);
    } else {
      dxmt9c_surface_release(entry.handle);
    }
  });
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

namespace dxmt9::d3d9::pe::surface_child_detail {

IDirect3DSurface9* createPeChildLevelSurface(
    D9CSurface* s, IDirect3DDevice9* device, IUnknown* container,
    D3D9PeSurfaceTextureContext* context = nullptr, bool trackDefaultPool = true,
    void* userMemory = nullptr, int32_t userMemoryPitch = 0,
    const dxmt9::d3d9::pe::TextureRef* parentTexture = nullptr,
    std::uint32_t parentSubresourceIndex = 0u, const PeBorrowedSurfaceHandle* borrowed = nullptr,
    const D9CSurfaceDesc* seededDesc = nullptr,
    const PeLazyLevelSurfaceSource* lazySource = nullptr,
    const D9CWireObjectIdentity* seededIdentity = nullptr) noexcept;

IDirect3DBaseTexture9* getPeSurfaceTextureContainer(IDirect3DSurface9* surface) noexcept;

}  // namespace dxmt9::d3d9::pe::surface_child_detail
