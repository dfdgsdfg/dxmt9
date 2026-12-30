/* src/d3d9/pe/d3d9_pe_device_child_buffer.cpp — PE-side child COM wrappers
 * for IDirect3DVertexBuffer9 and IDirect3DIndexBuffer9. */
// @formal-binding: domain=pe tla=formal/tla/pe/PeDynamicMirrorAndCoalesce.tla
// @formal-binding: domain=pe lean=Dxmt9Semantics.PeRecorderSemantics tla=formal/tla/pe/PeNonVolatilePlaneBoundary.tla

#include "pe/resources/d3d9_pe_child_factories.hpp"
#include "pe/abi/d3d9_pe_hresult.hpp"
#include "pe/resources/d3d9_pe_child_scopes.hpp"
#include "pe/resources/d3d9_pe_child_validation.hpp"
#include "pe/lifetime/d3d9_pe_hot_child_header.hpp"
#include "pe/abi/d3d9_pe_hot_knobs.hpp"
#include "pe/abi/d3d9_pe_nv_plane.hpp"
#include "pe/state/d3d9_pe_validated_object_writer.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"

#include "pe/resources/d3d9_pe_buffer_readonly_cache.hpp"
#include "pe/resources/d3d9_pe_buffer_hazard.hpp"
#include "wire/d3d9_lock_flags.hpp"
#include "wire/generated/d3d9_lock_flags_tables.generated.hpp"
#include "wire/d3d9_shared_ring_abi.hpp"
#include "com/com_private_data.hpp"
#include "config/config.hpp"
#include "config/runtime_config.hpp"
#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "log/log.hpp"

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <limits>
#include <new>

namespace {
DXMT9_PE_EFFECT_RING_PAYLOAD_BEGIN

[[gnu::noinline]] void copyBufferBytesNv(void* dst, const void* src, std::size_t bytes) noexcept {
  if (bytes > 0u) {
    std::memcpy(dst, src, bytes);
  }
}

[[gnu::noinline]] void overlayBufferRangeNv(std::byte* dstBuf, UINT dstOff, UINT dstSize,
                                            const std::byte* srcBuf, UINT srcOff,
                                            UINT srcSize) noexcept {
  if (!dstBuf || !srcBuf || srcSize == 0u || dstSize == 0u) return;
  const std::uint64_t dStart = dstOff;
  const std::uint64_t dEnd = dStart + dstSize;
  const std::uint64_t sStart = srcOff;
  const std::uint64_t sEnd = sStart + srcSize;
  const std::uint64_t oStart = std::max(dStart, sStart);
  const std::uint64_t oEnd = std::min(dEnd, sEnd);
  if (oEnd > oStart) {
    std::memcpy(dstBuf + (oStart - dStart), srcBuf + (oStart - sStart),
                static_cast<std::size_t>(oEnd - oStart));
  }
}

[[gnu::noinline]] void commitNestedBufferDiffBytesNv(std::byte* dstBytes, const std::byte* srcBytes,
                                                     const std::byte* baselineBytes,
                                                     UINT size) noexcept {
  for (UINT k = 0u; k < size; ++k) {
    if (srcBytes[k] != baselineBytes[k]) {
      dstBytes[k] = srcBytes[k];
    }
  }
}

DXMT9_PE_EFFECT_RING_PAYLOAD_END

}  // namespace

template <typename T, typename... Args>
T* peNewNoexcept(Args&&... args) noexcept {
  try {
    return new (std::nothrow) T(std::forward<Args>(args)...);
  } catch (...) {
    return nullptr;
  }
}
#include <span>
#include <vector>

static void dxmt9DeviceDebugLogImpl(const char* fmt, ...) noexcept {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Debug, "dxmt9-device", fmt, args);
  va_end(args);
}

static inline bool dxmt9DeviceDebugLogEnabled() noexcept {
  return dxmt9::d3d9::pe::dxmt9PeHotDebugLogEnabledDirect();
}

#define dxmt9DeviceDebugLog(...)            \
  do {                                      \
    if (dxmt9DeviceDebugLogEnabled()) {     \
      dxmt9DeviceDebugLogImpl(__VA_ARGS__); \
    }                                       \
  } while (0)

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

[[nodiscard]] static HRESULT flushChildRecorderForBufferLock(
    D3D9PeBufferContext* recorder, const dxmt9::d3d9::pe::BufferRef& buffer, DWORD flags) {
  return dxmt9::d3d9::pe::sealBufferGenerationBeforeLock(
      recorder != nullptr, flags, static_cast<HRESULT>(S_OK),
      [&] { return recorder->FlushPeRecorderForBufferHazardForChild(buffer); });
}

static bool loadBufferDesc(D9CBuffer* buffer, D9CBufferDesc& desc) {
  return buffer && SUCCEEDED(hr32(dxmt9c_buffer_get_desc(buffer, &desc)));
}

static bool bufferIsDefaultPool(const D9CBufferDesc& desc, bool valid) {
  return valid && desc.pool == D3DPOOL_DEFAULT;
}

// Wine d3d9 resource_priority_pool_policy: SetPriority only persists for
// D3DPOOL_MANAGED resources.
static bool bufferPriorityWriteable(const D9CBufferDesc& desc, bool valid) {
  return valid && desc.pool == D3DPOOL_MANAGED;
}

static bool bufferReadonlyCacheEligible(const D9CBufferDesc& desc, bool valid, DWORD flags) {
  return valid && desc.pool == D3DPOOL_MANAGED && (flags & D3DLOCK_READONLY) != 0;
}

static HRESULT cachedBufferDescOrFetch(D9CBuffer* buffer, const D9CBufferDesc& cached,
                                       bool cachedValid, D9CBufferDesc& desc) {
  if (cachedValid) {
    desc = cached;
    return S_OK;
  }
  return hr32(dxmt9c_buffer_get_desc(buffer, &desc));
}

static void fillVertexBufferDesc(const D9CBufferDesc& desc, D3DVERTEXBUFFER_DESC& out) {
  out.Format = D3DFMT_VERTEXDATA;
  out.Type = D3DRTYPE_VERTEXBUFFER;
  out.Usage = desc.usage;
  out.Pool = static_cast<D3DPOOL>(desc.pool);
  out.Size = desc.size;
  out.FVF = desc.fvf;
}

static void fillIndexBufferDesc(const D9CBufferDesc& desc, D3DINDEXBUFFER_DESC& out) {
  out.Format = static_cast<D3DFORMAT>(desc.format);
  out.Type = D3DRTYPE_INDEXBUFFER;
  out.Usage = desc.usage;
  out.Pool = static_cast<D3DPOOL>(desc.pool);
  out.Size = desc.size;
}

struct D3D9PeBufferDirectRingState {
  bool probed = false;
  bool enabled = false;
  bool active = false;
  std::uint32_t slabCount = 0u;
  std::uint32_t slabSize = 0u;
  std::uint32_t activeSlab = 0u;
  std::uint64_t activeSlabSwitchSeq = 0u;
  std::array<void*, D9C_BUFFER_DIRECT_RING_MAX_SLABS> slabPtrs{};
  std::array<std::uint64_t, D9C_BUFFER_DIRECT_RING_MAX_SLABS> slabLastProducerSeq{};
};

struct D3D9PeNestedBufferLock {
  UINT offset = 0u;
  UINT size = 0u;
  DWORD flags = 0u;
  bool writable = false;
  std::vector<std::byte> storage{};
  std::vector<std::byte> baseline{};
};

struct D3D9PeBufferLockState {
  std::uint32_t lockCount = 0u;
  dxmt9::d3d9::generated::PeBufferLockMode lockMode =
      dxmt9::d3d9::generated::PeBufferLockMode::None;
  bool directRingSwitchPending = false;
  std::uint32_t directRingSwitchSlab = 0u;
  bool stagedIsDiscard = false;
  bool descValid = false;
  bool mappingWritable = false;
  UINT validEnd = 0u;
  bool dynamicMirrorValid = false;
  D9CBufferDesc desc{};
  DWORD flags = 0;
  void* data = nullptr;
  void* mappedPtr = nullptr;
  UINT mappedOffset = 0u;
  UINT mappedSize = 0u;
  UINT offset = 0;
  UINT size = 0;
  std::uint32_t stagedSrcOffset = 0;
  std::vector<std::byte> dynamicMirror{};
  std::vector<D3D9PeNestedBufferLock> nestedLocks{};
  D3D9PeBufferReadonlyCache readonlyCache{};
  D3D9PeBufferDirectRingState directRing{};
};

[[nodiscard]] static HRESULT validateBufferLockArgs(D9CBuffer* buffer,
                                                    const D9CBufferDesc& cachedDesc,
                                                    bool cachedDescValid, UINT off, UINT size,
                                                    bool ignoreLockBounds, void** pp,
                                                    D9CBufferDesc& desc, bool& descValid) noexcept {
  if (!pp) return D3DERR_INVALIDCALL;
  descValid = false;
  if (SUCCEEDED(cachedBufferDescOrFetch(buffer, cachedDesc, cachedDescValid, desc))) {
    descValid = true;
    const UINT bufSize = desc.size;
    // Wine treats size==0 as "lock from off to end of buffer"; any non-zero
    // size must fit within [off, bufSize] unless d3d9.ignoreLockBounds is set.
    if (off > bufSize) return D3DERR_INVALIDCALL;
    if (!ignoreLockBounds && size != 0 && size > bufSize - off) return D3DERR_INVALIDCALL;
  }
  return S_OK;
}

// F-REC-1.7 Plane 1 (.textnv, eff <= RingPayload): non-volatile fast paths for
// ReadonlyCache and active-slab DirectRing (ReadOnly / NoOverwrite) Lock, plus
// lock-free / DirectRing Unlock. Zero atomics, zero fences, zero host escapes,
// zero heap allocation, and zero state mutation on NeedsFallback.
DXMT9_PE_NV_PLANE_BEGIN

static inline void clearBufferLockStateNv(D3D9PeBufferLockState& state) noexcept {
  state.lockCount = 0u;
  state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::None;
  state.directRingSwitchPending = false;
  state.directRingSwitchSlab = 0u;
  state.stagedIsDiscard = false;
  state.descValid = false;
  state.mappingWritable = false;
  state.desc = {};
  state.flags = 0;
  state.data = nullptr;
  state.mappedPtr = nullptr;
  state.mappedOffset = 0u;
  state.mappedSize = 0u;
  state.offset = 0;
  state.size = 0;
  state.stagedSrcOffset = 0;
}

DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DXMT9_PE_NV_NOINLINE_ATTR
    [[nodiscard]] static dxmt9::d3d9::pe::PeNvBufferLockOutcome
    tryLockPeBufferFastNv(const D9CBufferDesc& cachedDesc, bool cachedDescValid,
                          D3D9PeBufferLockState& state, UINT off, UINT size, DWORD flags, void** pp,
                          bool ignoreLockBounds, bool allowDiscard) noexcept {
  using Outcome = dxmt9::d3d9::pe::PeNvBufferLockOutcome;
  using Fallback = dxmt9::d3d9::pe::PeNvBufferLockFallback;
  if (!pp || !cachedDescValid) {
    return Outcome::needsFallback(Fallback::InvalidArgs);
  }
  const UINT bufSize = cachedDesc.size;
  if (off > bufSize || (!ignoreLockBounds && size != 0u && size > bufSize - off)) {
    return Outcome::needsFallback(Fallback::InvalidArgs);
  }
  if (state.lockCount > 0u) {
    return Outcome::needsFallback(Fallback::NestedLock);
  }
  const DWORD sanitizedFlags = static_cast<DWORD>(dxmt9::d3d9::sanitizeD3d9BufferLockFlags(
      static_cast<std::uint32_t>(flags), cachedDesc.pool == D3DPOOL_DEFAULT,
      (cachedDesc.usage & D3DUSAGE_DYNAMIC) != 0u, allowDiscard));
  const UINT effectiveSize =
      dxmt9::util::generated::effectiveBufferLockSize(bufSize, off, size, ignoreLockBounds);

  if (cachedDesc.pool == D3DPOOL_MANAGED && (sanitizedFlags & D3DLOCK_READONLY) != 0u &&
      state.readonlyCache.canServe(off, effectiveSize, bufSize)) {
    *pp = state.readonlyCache.dataFor(off);
    state.lockCount = 1u;
    state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::ReadonlyCache;
    state.mappingWritable = false;
    state.descValid = true;
    state.desc = cachedDesc;
    state.flags = sanitizedFlags;
    state.data = *pp;
    state.mappedPtr = state.readonlyCache.dataFor(0u);
    state.mappedOffset = 0u;
    state.mappedSize = bufSize;
    state.offset = off;
    state.size = effectiveSize;
    state.stagedSrcOffset = 0u;
    return Outcome::committedLocal();
  }

  constexpr UINT kPeDirectAndMirrorMaxBytes = 4u * 1024u * 1024u;
  const bool dynamicSizeOk = cachedDesc.pool == D3DPOOL_DEFAULT &&
                             (cachedDesc.usage & D3DUSAGE_DYNAMIC) != 0u && bufSize > 0u &&
                             bufSize <= kPeDirectAndMirrorMaxBytes && effectiveSize > 0u &&
                             off <= bufSize && effectiveSize <= bufSize - off;
  if (!dynamicSizeOk || !state.directRing.enabled || !state.directRing.active) {
    return Outcome::needsFallback(Fallback::NeedsProbeOrSlowPath);
  }

  const auto directAction = dxmt9::d3d9::generated::planPeDirectRingLock(
      cachedDesc.pool, cachedDesc.usage, true, true, true,
      static_cast<std::uint32_t>(sanitizedFlags));
  if (directAction != dxmt9::d3d9::generated::PeDirectRingLockAction::ReadActiveSlab &&
      directAction != dxmt9::d3d9::generated::PeDirectRingLockAction::WriteActiveSlabNoOverwrite) {
    return Outcome::needsFallback(Fallback::NeedsProbeOrSlowPath);
  }
  if (state.directRing.activeSlab >= state.directRing.slabCount ||
      state.directRing.slabPtrs[state.directRing.activeSlab] == nullptr ||
      state.directRing.slabSize < bufSize) {
    return Outcome::needsFallback(Fallback::NeedsProbeOrSlowPath);
  }

  const bool writable =
      directAction == dxmt9::d3d9::generated::PeDirectRingLockAction::WriteActiveSlabNoOverwrite;
  void* const basePtr = state.directRing.slabPtrs[state.directRing.activeSlab];
  void* const directPtr = static_cast<std::byte*>(basePtr) + off;
  *pp = directPtr;
  state.lockCount = 1u;
  state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::DirectRing;
  state.directRingSwitchPending = false;
  state.stagedIsDiscard = false;
  state.descValid = true;
  state.desc = cachedDesc;
  state.flags = sanitizedFlags;
  state.data = directPtr;
  state.mappedPtr = basePtr;
  state.mappedOffset = 0u;
  state.mappedSize = bufSize;
  state.mappingWritable = writable;
  state.offset = off;
  state.size = effectiveSize;
  state.stagedSrcOffset = 0u;
  if (writable) {
    state.validEnd = dxmt9::d3d9::generated::advancePeBufferValidEnd(
        state.validEnd, off, effectiveSize, bufSize, /*isDiscard=*/false);
    state.dynamicMirrorValid = false;
  }
  return Outcome::committedLocal();
}

DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DXMT9_PE_NV_NOINLINE_ATTR
    [[nodiscard]] static dxmt9::d3d9::pe::PeNvBufferUnlockOutcome
    tryUnlockPeBufferFastNv(D3D9PeBufferLockState& state) noexcept {
  using Outcome = dxmt9::d3d9::pe::PeNvBufferUnlockOutcome;
  using Commit = dxmt9::d3d9::pe::PeNvBufferUnlockCommitIntent;
  using Fallback = dxmt9::d3d9::pe::PeNvBufferUnlockFallback;
  if (state.lockCount == 0u) {
    return Outcome::committedLocal();
  }
  if (state.lockCount > 1u) {
    --state.lockCount;
    return Outcome::committedLocal();
  }
  if (!state.nestedLocks.empty()) {
    return Outcome::needsFallback(Fallback::HasNestedLocks);
  }
  if (state.lockMode == dxmt9::d3d9::generated::PeBufferLockMode::ReadonlyCache) {
    clearBufferLockStateNv(state);
    return Outcome::committedLocal();
  }
  if (state.lockMode == dxmt9::d3d9::generated::PeBufferLockMode::DirectRing) {
    if (state.directRingSwitchPending) {
      // Preserve lock state until Plane 2 commits the slab switch cleanly.
      return Outcome::needsCommit(Commit{
          .switchSlab = state.directRingSwitchSlab,
          .requiresReleaseFence = state.mappingWritable,
          .requiresSlabSwitchCommit = true,
      });
    }
    const bool needsRelease = state.mappingWritable;
    clearBufferLockStateNv(state);
    if (needsRelease) {
      return Outcome::needsCommit(Commit{
          .switchSlab = 0u,
          .requiresReleaseFence = true,
          .requiresSlabSwitchCommit = false,
      });
    }
    return Outcome::committedLocal();
  }
  return Outcome::needsFallback(Fallback::NonDirectMode);
}

DXMT9_PE_NV_PLANE_END

// F-REC-1.7 Plane 2 (.text, SyncWrite | HostEscape): cold slow path for nested
// locks, DirectRing probe/slab-rotation, DynamicMirror, StagedDynamic, and
// SyncBackend. Caller already holds the top-level recorder guard (F-REC-1.4).
DXMT9_PE_SYNC_COLD_ATTR [[nodiscard]] static HRESULT lockPeBufferSlow(
    D9CBuffer* buffer, D3D9PeBufferContext* recorder, const D9CBufferDesc& cachedDesc,
    bool cachedDescValid, const dxmt9::d3d9::pe::BufferRef& wireObject,
    D3D9PeBufferLockState& state, UINT off, UINT size, void** pp, DWORD flags) noexcept {
  const auto& rtCfg = dxmt9::util::runtimeConfig();
  D9CBufferDesc desc{};
  bool descValid = false;
  const HRESULT validationHr = validateBufferLockArgs(
      buffer, cachedDesc, cachedDescValid, off, size, rtCfg.ignoreLockBounds, pp, desc, descValid);
  if (FAILED(validationHr)) return validationHr;

  // Single source of truth for D3DLOCK_* buffer sanitization & precedence
  // (R-VERIF-20.4, R-VERIF-20.6): clears DISCARD on non-DEFAULT / allowDiscard=false
  // / NOOVERWRITE / READONLY, clears NOOVERWRITE on non-DEFAULT, and clears
  // DONOTWAIT on DYNAMIC buffers.
  flags = static_cast<DWORD>(dxmt9::d3d9::sanitizeD3d9BufferLockFlags(
      static_cast<std::uint32_t>(flags), descValid ? (desc.pool == D3DPOOL_DEFAULT) : true,
      descValid && (desc.usage & D3DUSAGE_DYNAMIC) != 0u, rtCfg.allowDiscard));
  const auto lockIntent = dxmt9::d3d9::classifyD3d9BufferLock(static_cast<std::uint32_t>(flags));
  const UINT effectiveSize = descValid ? dxmt9::util::generated::effectiveBufferLockSize(
                                             desc.size, off, size, rtCfg.ignoreLockBounds)
                                       : size;

  if (state.lockCount > 0u) {
    const bool nestedWritable = (flags & D3DLOCK_READONLY) == 0u;
    const bool withinMapped = state.mappedPtr != nullptr && off >= state.mappedOffset &&
                              effectiveSize <= state.mappedSize &&
                              (off - state.mappedOffset) <= state.mappedSize - effectiveSize;
    if (withinMapped && (!nestedWritable || state.mappingWritable)) {
      if (nestedWritable) {
        if (state.descValid) {
          state.validEnd = dxmt9::d3d9::generated::advancePeBufferValidEnd(
              state.validEnd, off, effectiveSize, state.desc.size, /*isDiscard=*/false);
        }
        if (state.lockMode == dxmt9::d3d9::generated::PeBufferLockMode::DynamicMirror &&
            !state.stagedIsDiscard && (flags & D3DLOCK_NOOVERWRITE) == 0u) {
          state.stagedIsDiscard = true;
        }
      }
      *pp = static_cast<std::byte*>(state.mappedPtr) + (off - state.mappedOffset);
      ++state.lockCount;
      return S_OK;
    }
    D3D9PeNestedBufferLock entry{};
    entry.offset = off;
    entry.size = effectiveSize;
    entry.flags = flags;
    entry.writable = nestedWritable;
    if (effectiveSize > 0u) {
      try {
        entry.storage.resize(effectiveSize);
      } catch (...) {
        return E_OUTOFMEMORY;
      }
      if ((flags & D3DLOCK_DISCARD) == 0u) {
        switch (state.lockMode) {
          case dxmt9::d3d9::generated::PeBufferLockMode::ReadonlyCache:
            if (state.readonlyCache.dataFor(off)) {
              copyBufferBytesNv(entry.storage.data(), state.readonlyCache.dataFor(off),
                                effectiveSize);
            } else {
              const HRESULT seedHr = hr32(
                  dxmt9c_buffer_read_subrange(buffer, off, effectiveSize, entry.storage.data()));
              if (FAILED(seedHr)) return seedHr;
            }
            break;
          case dxmt9::d3d9::generated::PeBufferLockMode::DirectRing:
            if (state.mappedPtr && off <= state.mappedSize &&
                effectiveSize <= state.mappedSize - off) {
              copyBufferBytesNv(entry.storage.data(),
                                static_cast<const std::byte*>(state.mappedPtr) + off,
                                effectiveSize);
            } else {
              const HRESULT seedHr = hr32(
                  dxmt9c_buffer_read_subrange(buffer, off, effectiveSize, entry.storage.data()));
              if (FAILED(seedHr)) return seedHr;
            }
            break;
          case dxmt9::d3d9::generated::PeBufferLockMode::DynamicMirror:
            if (state.dynamicMirrorValid && off <= state.dynamicMirror.size() &&
                effectiveSize <= state.dynamicMirror.size() - off) {
              copyBufferBytesNv(entry.storage.data(), state.dynamicMirror.data() + off,
                                effectiveSize);
            } else {
              const HRESULT seedHr = hr32(
                  dxmt9c_buffer_read_subrange(buffer, off, effectiveSize, entry.storage.data()));
              if (FAILED(seedHr)) return seedHr;
            }
            break;
          case dxmt9::d3d9::generated::PeBufferLockMode::None:
          case dxmt9::d3d9::generated::PeBufferLockMode::StagedDynamic:
          case dxmt9::d3d9::generated::PeBufferLockMode::SyncBackend: {
            const HRESULT seedHr =
                hr32(dxmt9c_buffer_read_subrange(buffer, off, effectiveSize, entry.storage.data()));
            if (FAILED(seedHr)) return seedHr;
            break;
          }
        }
        if (state.mappingWritable && state.mappedPtr) {
          overlayBufferRangeNv(entry.storage.data(), off, effectiveSize,
                               static_cast<const std::byte*>(state.mappedPtr), state.mappedOffset,
                               state.mappedSize);
        }
        for (const auto& prior : state.nestedLocks) {
          if (prior.writable && prior.size > 0u) {
            overlayBufferRangeNv(entry.storage.data(), off, effectiveSize, prior.storage.data(),
                                 prior.offset, prior.size);
          }
        }
        entry.baseline = entry.storage;
      }
      *pp = entry.storage.data();
    } else {
      *pp = state.mappedPtr;
    }
    try {
      state.nestedLocks.push_back(std::move(entry));
    } catch (...) {
      return E_OUTOFMEMORY;
    }
    ++state.lockCount;
    return S_OK;
  }

  const bool cacheEligible = bufferReadonlyCacheEligible(desc, descValid, flags);
  if (cacheEligible && state.readonlyCache.canServe(off, effectiveSize, desc.size)) {
    *pp = state.readonlyCache.dataFor(off);
    state.lockCount = 1u;
    state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::ReadonlyCache;
    state.mappingWritable = false;
    state.descValid = descValid;
    state.desc = desc;
    state.flags = flags;
    state.data = *pp;
    state.mappedPtr = state.readonlyCache.dataFor(0u);
    state.mappedOffset = 0u;
    state.mappedSize = desc.size;
    state.offset = off;
    state.size = effectiveSize;
    state.stagedSrcOffset = 0u;
    return S_OK;
  }

  const UINT actualSize = effectiveSize;
  constexpr UINT kPeDirectAndMirrorMaxBytes = 4u * 1024u * 1024u;
  const bool dynamicPoolUsage =
      descValid && desc.pool == D3DPOOL_DEFAULT && (desc.usage & D3DUSAGE_DYNAMIC) != 0u;
  const bool dynamicSizeOk = dynamicPoolUsage && desc.size > 0u &&
                             desc.size <= kPeDirectAndMirrorMaxBytes && actualSize > 0u &&
                             off <= desc.size && actualSize <= desc.size - off;
  const bool dynamicMutable = dynamicPoolUsage && (flags & D3DLOCK_READONLY) == 0u;
  const bool dynamicWriteOnly = dynamicMutable && (desc.usage & D3DUSAGE_WRITEONLY) != 0u;

  bool stampedActiveDirectSlab = false;
  // Direct-mapped multi-slab GPU-visible UMA ring for DEFAULT+DYNAMIC buffers.
  // Adaptive packing admits sub-256 B buffers and 2..16 slots under pressure.
  // NOOVERWRITE writes into the active slab with no staging copy or wire record
  // and zero Unix lock; DISCARD switches in-stream to the next GPU-retired slab
  // with zero chunk flush; SyncWrite rotates to a retired slab and copies only
  // [0, validEnd). All slabs use StorageModeShared so CPU reads remain coherent
  // even when D3DUSAGE_WRITEONLY is omitted.
  if (dynamicSizeOk && recorder != nullptr && wireObject.valid()) {
    const bool wantsDirectProbe = !state.directRing.probed && (flags & D3DLOCK_READONLY) == 0u;
    const bool needSeqs =
        wantsDirectProbe ||
        (state.directRing.enabled && (lockIntent == dxmt9::d3d9::BufferLockIntent::Discard ||
                                      lockIntent == dxmt9::d3d9::BufferLockIntent::SyncWrite));
    std::uint64_t curProducerSeq = 0u;
    std::uint64_t completedProducerSeq = 0u;
    bool openChunkReferencesBuffer = true;
    bool lastCommitUsedSharedRing = false;
    const bool haveSeqs = needSeqs ? recorder->QueryDirectRingCommandSeqsForChild(
                                         wireObject, curProducerSeq, completedProducerSeq,
                                         openChunkReferencesBuffer, lastCommitUsedSharedRing)
                                   : true;
    if (wantsDirectProbe && haveSeqs) {
      bool canProbe = true;
      if (state.validEnd > 0u) {
        const HRESULT stagedFlushHr = recorder->FlushStagedBufferUploadsIfPendingForChild();
        if (FAILED(stagedFlushHr)) {
          canProbe = false;
        }
      }
      if (canProbe) {
        state.directRing.probed = true;
        D9CBufferDirectRingDesc ringDesc{};
        if (SUCCEEDED(hr32(dxmt9c_buffer_try_enable_direct_ring(buffer, &ringDesc))) &&
            ringDesc.slabSize >= desc.size &&
            dxmt9::d3d9::directRingSlabsFitClient(ringDesc.slabAddrs, ringDesc.slabCount,
                                                  ringDesc.slabSize)) {
          for (std::uint32_t i = 0u; i < ringDesc.slabCount; ++i) {
            state.directRing.slabPtrs[i] =
                reinterpret_cast<void*>(static_cast<std::uintptr_t>(ringDesc.slabAddrs[i]));
          }
          state.directRing.enabled = true;
          state.directRing.active = true;
          state.directRing.slabCount = ringDesc.slabCount;
          state.directRing.slabSize = ringDesc.slabSize;
          state.directRing.activeSlab =
              ringDesc.activeSlab < ringDesc.slabCount ? ringDesc.activeSlab : 0u;
        }
      }
    }
    const auto directAction = dxmt9::d3d9::generated::planPeDirectRingLock(
        desc.pool, desc.usage, dynamicSizeOk, state.directRing.enabled, state.directRing.active,
        static_cast<std::uint32_t>(flags));
    switch (directAction) {
      case dxmt9::d3d9::generated::PeDirectRingLockAction::ReadActiveSlab:
        if (state.directRing.activeSlab < state.directRing.slabCount &&
            state.directRing.slabPtrs[state.directRing.activeSlab] != nullptr &&
            state.directRing.slabSize >= desc.size) {
          void* const basePtr = state.directRing.slabPtrs[state.directRing.activeSlab];
          void* const directPtr = static_cast<std::byte*>(basePtr) + off;
          *pp = directPtr;
          state.lockCount = 1u;
          state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::DirectRing;
          state.directRingSwitchPending = false;
          state.stagedIsDiscard = false;
          state.descValid = descValid;
          state.desc = desc;
          state.flags = flags;
          state.data = directPtr;
          state.mappedPtr = basePtr;
          state.mappedOffset = 0u;
          state.mappedSize = desc.size;
          state.mappingWritable = false;
          state.offset = off;
          state.size = actualSize;
          state.stagedSrcOffset = 0u;
          return S_OK;
        }
        break;
      case dxmt9::d3d9::generated::PeDirectRingLockAction::WriteActiveSlabNoOverwrite:
        if (state.directRing.activeSlab < state.directRing.slabCount &&
            state.directRing.slabPtrs[state.directRing.activeSlab] != nullptr &&
            state.directRing.slabSize >= desc.size) {
          void* const basePtr = state.directRing.slabPtrs[state.directRing.activeSlab];
          void* const directPtr = static_cast<std::byte*>(basePtr) + off;
          *pp = directPtr;
          state.lockCount = 1u;
          state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::DirectRing;
          state.directRingSwitchPending = false;
          state.stagedIsDiscard = false;
          state.descValid = descValid;
          state.desc = desc;
          state.flags = flags;
          state.data = directPtr;
          state.mappedPtr = basePtr;
          state.mappedOffset = 0u;
          state.mappedSize = desc.size;
          state.mappingWritable = true;
          state.offset = off;
          state.size = actualSize;
          state.stagedSrcOffset = 0u;
          state.validEnd = dxmt9::d3d9::generated::advancePeBufferValidEnd(
              state.validEnd, off, actualSize, desc.size, /*isDiscard=*/false);
          state.dynamicMirrorValid = false;
          return S_OK;
        }
        break;
      case dxmt9::d3d9::generated::PeDirectRingLockAction::RotateRetiredSlabDiscard:
      case dxmt9::d3d9::generated::PeDirectRingLockAction::RotateRetiredSlabSyncWrite:
        if (haveSeqs) {
          if (state.directRing.active) {
            const bool pendingInOpenChunk =
                openChunkReferencesBuffer || state.directRing.activeSlabSwitchSeq > curProducerSeq;
            auto& slotSeq = state.directRing.slabLastProducerSeq[state.directRing.activeSlab];
            slotSeq = dxmt9::d3d9::generated::directRingOutgoingSlabStampSeq(
                slotSeq, curProducerSeq, pendingInOpenChunk, lastCommitUsedSharedRing);
            stampedActiveDirectSlab = true;
          }
          const auto chosen = dxmt9::d3d9::pe::chooseRetiredSlab(
              {state.directRing.slabLastProducerSeq.data(), state.directRing.slabCount},
              state.directRing.activeSlab, state.directRing.active, completedProducerSeq);
          if (chosen < state.directRing.slabCount && state.directRing.slabPtrs[chosen] != nullptr &&
              state.directRing.slabSize >= desc.size) {
            void* const basePtr = state.directRing.slabPtrs[chosen];
            const bool isSyncWrite =
                directAction ==
                dxmt9::d3d9::generated::PeDirectRingLockAction::RotateRetiredSlabSyncWrite;
            const UINT prevValidEnd = std::min(state.validEnd, desc.size);
            bool seedOk = true;
            if (isSyncWrite && prevValidEnd > 0u) {
              if (state.directRing.active &&
                  state.directRing.activeSlab < state.directRing.slabCount &&
                  state.directRing.slabPtrs[state.directRing.activeSlab] != nullptr &&
                  state.directRing.slabSize >= prevValidEnd) {
                std::memcpy(basePtr, state.directRing.slabPtrs[state.directRing.activeSlab],
                            prevValidEnd);
              } else if (state.dynamicMirrorValid && state.dynamicMirror.size() >= prevValidEnd) {
                std::memcpy(basePtr, state.dynamicMirror.data(), prevValidEnd);
              } else {
                const HRESULT stagedFlushHr = recorder->FlushStagedBufferUploadsIfPendingForChild();
                if (FAILED(stagedFlushHr) ||
                    FAILED(hr32(dxmt9c_buffer_read_subrange(buffer, 0u, prevValidEnd, basePtr)))) {
                  seedOk = false;
                }
              }
            }
            if (seedOk) {
              // Commit the new active index only when Unlock admits its switch.
              void* const directPtr = static_cast<std::byte*>(basePtr) + off;
              *pp = directPtr;
              state.lockCount = 1u;
              state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::DirectRing;
              state.directRingSwitchPending = true;
              state.directRingSwitchSlab = chosen;
              state.stagedIsDiscard = false;
              state.descValid = descValid;
              state.desc = desc;
              state.flags = flags;
              state.data = directPtr;
              state.mappedPtr = basePtr;
              state.mappedOffset = 0u;
              state.mappedSize = desc.size;
              state.mappingWritable = true;
              state.offset = off;
              state.size = actualSize;
              state.stagedSrcOffset = 0u;
              state.validEnd = dxmt9::d3d9::generated::advancePeBufferValidEnd(
                  state.validEnd, off, actualSize, desc.size, /*isDiscard=*/!isSyncWrite);
              state.dynamicMirrorValid = false;
              return S_OK;
            }
          }
        }
        break;
      case dxmt9::d3d9::generated::PeDirectRingLockAction::None:
        break;
    }
  }

  // Reversible DynamicMirror fallback when DirectRing is unavailable or all
  // slabs are still in flight. Keeps directRing.enabled intact whenever the
  // exiting active slab was stamped via directRingOutgoingSlabStampSeq so a later
  // DISCARD/SyncWrite can safely return to DirectRing.
  const bool mirrorCandidates =
      dynamicSizeOk && recorder != nullptr && wireObject.valid() &&
      (state.dynamicMirrorValid || lockIntent == dxmt9::d3d9::BufferLockIntent::SyncWrite);
  const UINT mirrorNeedUploadBytes =
      descValid
          ? dxmt9::d3d9::generated::advancePeBufferValidEnd(
                lockIntent == dxmt9::d3d9::BufferLockIntent::Discard ? 0u : state.validEnd, off,
                actualSize, desc.size, lockIntent == dxmt9::d3d9::BufferLockIntent::Discard)
          : 0u;
  const bool mirrorSharedUploadReady =
      mirrorCandidates ? recorder->CanUseStagedDynamicUploadForChild(
                             mirrorNeedUploadBytes > 0u ? mirrorNeedUploadBytes : desc.size)
                       : false;
  const auto mirrorPlan = dxmt9::d3d9::generated::planPeDynamicMirrorLock(
      state.dynamicMirrorValid, descValid ? desc.pool : 0u, descValid ? desc.usage : 0u,
      dynamicSizeOk, mirrorSharedUploadReady, static_cast<std::uint32_t>(flags));
  if (mirrorPlan.useMirror && recorder != nullptr && wireObject.valid()) {
    bool mirrorReady = state.dynamicMirrorValid && state.dynamicMirror.size() == desc.size;
    if (!mirrorReady) {
      if (state.dynamicMirror.size() != desc.size) {
        try {
          state.dynamicMirror.assign(desc.size, std::byte{0});
        } catch (...) {
          state.dynamicMirror.clear();
          mirrorReady = false;
        }
      }
      if (state.dynamicMirror.size() == desc.size) {
        bool seedOk = true;
        const UINT prevValidEnd = std::min(state.validEnd, desc.size);
        if (prevValidEnd > 0u) {
          if (state.directRing.active && state.directRing.activeSlab < state.directRing.slabCount &&
              state.directRing.slabPtrs[state.directRing.activeSlab] != nullptr &&
              state.directRing.slabSize >= prevValidEnd) {
            copyBufferBytesNv(state.dynamicMirror.data(),
                              state.directRing.slabPtrs[state.directRing.activeSlab], prevValidEnd);
          } else {
            const HRESULT stagedFlushHr = recorder->FlushStagedBufferUploadsIfPendingForChild();
            if (FAILED(stagedFlushHr) ||
                FAILED(hr32(dxmt9c_buffer_read_subrange(buffer, 0u, prevValidEnd,
                                                        state.dynamicMirror.data())))) {
              seedOk = false;
            }
          }
        }
        if (seedOk) {
          if (state.directRing.active && !stampedActiveDirectSlab) {
            state.directRing.enabled = false;
          }
          state.directRing.active = false;
          state.dynamicMirrorValid = true;
          mirrorReady = true;
        } else {
          state.dynamicMirror.clear();
          state.dynamicMirrorValid = false;
        }
      }
    }
    if (mirrorReady) {
      void* const basePtr = state.dynamicMirror.data();
      void* const lockPtr = static_cast<std::byte*>(basePtr) + off;
      *pp = lockPtr;
      state.lockCount = 1u;
      state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::DynamicMirror;
      state.directRingSwitchPending = false;
      state.stagedIsDiscard = mirrorPlan.fullRenameOnUnlock;
      state.descValid = descValid;
      state.desc = desc;
      state.flags = flags;
      state.data = lockPtr;
      if (mirrorPlan.restrictMappedToLockRange) {
        state.mappedPtr = lockPtr;
        state.mappedOffset = off;
        state.mappedSize = actualSize;
      } else {
        state.mappedPtr = basePtr;
        state.mappedOffset = 0u;
        state.mappedSize = desc.size;
      }
      state.mappingWritable = mirrorPlan.writable;
      state.offset = off;
      state.size = actualSize;
      state.stagedSrcOffset = 0u;
      if (mirrorPlan.writable) {
        state.validEnd = dxmt9::d3d9::generated::advancePeBufferValidEnd(
            state.validEnd, off, actualSize, desc.size,
            lockIntent == dxmt9::d3d9::BufferLockIntent::Discard);
      }
      return S_OK;
    }
  }
  if (dynamicWriteOnly && recorder != nullptr && wireObject.valid() &&
      lockIntent == dxmt9::d3d9::BufferLockIntent::NoOverwrite && actualSize > 0u) {
    std::uint32_t stagedSrcOffset = 0u;
    void* stagedPtr = nullptr;
    if (recorder->TryAcquireStagedDynamicForChild(wireObject, off, actualSize, /*isDiscard=*/false,
                                                  &stagedPtr, stagedSrcOffset)) {
      *pp = stagedPtr;
      state.lockCount = 1u;
      state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::StagedDynamic;
      state.stagedIsDiscard = false;
      state.descValid = descValid;
      state.desc = desc;
      state.flags = flags;
      state.data = stagedPtr;
      state.mappedPtr = stagedPtr;
      state.mappedOffset = off;
      state.mappedSize = actualSize;
      state.mappingWritable = true;
      state.offset = off;
      state.size = actualSize;
      state.stagedSrcOffset = stagedSrcOffset;
      state.validEnd = dxmt9::d3d9::generated::advancePeBufferValidEnd(
          state.validEnd, off, actualSize, desc.size, /*isDiscard=*/false);
      state.dynamicMirrorValid = false;
      return S_OK;
    }
  }

  constexpr UINT kPeDiscardWholeBufferMaxBytes = 4u * 1024u * 1024u;
  if (dynamicMutable && recorder != nullptr && wireObject.valid() &&
      lockIntent == dxmt9::d3d9::BufferLockIntent::Discard && actualSize > 0u &&
      (size != 0u || actualSize <= kPeDiscardWholeBufferMaxBytes)) {
    // In-stream DISCARD rename executes at record order inside the Unix
    // encoder (and binds zero-copy from the UMA upload ring when superseded),
    // so DISCARD no longer needs to flush or fragment the open PE chunk.
    std::uint32_t stagedSrcOffset = 0u;
    void* stagedPtr = nullptr;
    if (recorder->TryAcquireStagedDynamicForChild(wireObject, off, actualSize, /*isDiscard=*/true,
                                                  &stagedPtr, stagedSrcOffset)) {
      *pp = stagedPtr;
      state.lockCount = 1u;
      state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::StagedDynamic;
      state.stagedIsDiscard = true;
      if (state.directRing.active && !stampedActiveDirectSlab) state.directRing.enabled = false;
      state.directRing.active = false;
      state.descValid = descValid;
      state.desc = desc;
      state.flags = flags;
      state.data = stagedPtr;
      state.mappedPtr = stagedPtr;
      state.mappedOffset = off;
      state.mappedSize = actualSize;
      state.mappingWritable = true;
      state.offset = off;
      state.size = actualSize;
      state.stagedSrcOffset = stagedSrcOffset;
      state.validEnd = dxmt9::d3d9::generated::advancePeBufferValidEnd(
          state.validEnd, off, actualSize, desc.size, /*isDiscard=*/true);
      state.dynamicMirrorValid = false;
      return S_OK;
    }
  }

  const HRESULT flushHr = flushChildRecorderForBufferLock(recorder, wireObject, flags);
  if (FAILED(flushHr)) return flushHr;
  if (recorder) {
    const HRESULT stagedFlushHr = recorder->FlushStagedBufferUploadsIfPendingForChild();
    if (FAILED(stagedFlushHr)) return stagedFlushHr;
  }

  // Fill the PE READONLY cache from the complete managed backing. The public
  // lock range was validated above and remains the range reported to capture
  // and diagnostics; only the internal cache-fill lock is widened.
  // A38 / A58: widen non-DISCARD synchronous locks on small/CPU-backed buffers
  // to the full buffer so overlapping nested locks share a single base pointer
  // and WoW64 subrange re-locks stay address-stable.
  const bool widenFullLock =
      cacheEligible || (descValid && desc.size > 0u && (flags & D3DLOCK_DISCARD) == 0u &&
                        (desc.pool == D3DPOOL_SYSTEMMEM ||
                         (desc.pool == D3DPOOL_DEFAULT && desc.size <= 4u * 1024u * 1024u &&
                          ((desc.usage & D3DUSAGE_DYNAMIC) != 0u || desc.size <= 256u * 1024u))));
  const UINT backendOff = widenFullLock ? 0u : off;
  const UINT backendSize = widenFullLock ? desc.size : size;
  const UINT backendEffectiveSize =
      descValid ? dxmt9::util::generated::effectiveBufferLockSize(
                      desc.size, backendOff, backendSize, rtCfg.ignoreLockBounds)
                : backendSize;
  const HRESULT lockHr = hr32(dxmt9c_buffer_lock(buffer, backendOff, backendSize, pp, flags));
  if (SUCCEEDED(lockHr)) {
    if ((flags & D3DLOCK_DISCARD) && state.directRing.active) {
      // A synchronous DISCARD can rotate to a backend-only allocation.
      // Without a sampled producer sequence the old slabs cannot be reused.
      if (!stampedActiveDirectSlab) state.directRing.enabled = false;
      state.directRing.active = false;
    }
    state.lockCount = 1u;
    state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::SyncBackend;
    state.stagedIsDiscard = false;
    state.descValid = descValid;
    state.desc = desc;
    state.flags = flags;
    void* const rawBackendPtr = *pp;
    state.mappedPtr = rawBackendPtr;
    state.mappedOffset = backendOff;
    state.mappedSize = backendEffectiveSize;
    state.mappingWritable = (flags & D3DLOCK_READONLY) == 0u;
    if (state.mappingWritable) {
      if (descValid) {
        state.validEnd = dxmt9::d3d9::generated::advancePeBufferValidEnd(
            state.validEnd, off, effectiveSize, desc.size,
            lockIntent == dxmt9::d3d9::BufferLockIntent::Discard);
      }
      state.dynamicMirrorValid = false;
    }
    if (widenFullLock && *pp) *pp = static_cast<std::byte*>(*pp) + off;
    state.data = *pp;
    state.offset = off;
    state.size = effectiveSize;
    if ((flags & D3DLOCK_READONLY) == 0) state.readonlyCache.invalidate();
    void* const backendData = cacheEligible ? rawBackendPtr : *pp;
    if (cacheEligible && backendData && state.readonlyCache.refresh(desc.size, backendData)) {
      const HRESULT unlockHr = hr32(dxmt9c_buffer_unlock(buffer));
      if (SUCCEEDED(unlockHr)) {
        *pp = state.readonlyCache.dataFor(off);
        state.mappedPtr = state.readonlyCache.dataFor(0u);
        state.mappedOffset = 0u;
        state.mappedSize = desc.size;
        state.mappingWritable = false;
        state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::ReadonlyCache;
      } else {
        state.readonlyCache.invalidate();
      }
    }
  }
  return lockHr;
}

[[nodiscard]] static HRESULT lockPeBuffer(D9CBuffer* buffer, D3D9PeBufferContext* recorder,
                                          const D9CBufferDesc& cachedDesc, bool cachedDescValid,
                                          const dxmt9::d3d9::pe::BufferRef& wireObject,
                                          D3D9PeBufferLockState& state, UINT off, UINT size,
                                          void** pp, DWORD flags, bool takeRecorderLock = true,
                                          bool ignoreLockBounds = false,
                                          bool allowDiscard = true) noexcept {
  D3D9PeChildOperationGuard operation(takeRecorderLock ? recorder : nullptr);
  const auto nvOutcome = tryLockPeBufferFastNv(cachedDesc, cachedDescValid, state, off, size, flags,
                                               pp, ignoreLockBounds, allowDiscard);
  if (__builtin_expect(nvOutcome.isCommittedLocal(), 1)) {
    return S_OK;
  }
  return lockPeBufferSlow(buffer, recorder, cachedDesc, cachedDescValid, wireObject, state, off,
                          size, pp, flags);
}

DXMT9_PE_SYNC_COLD_ATTR [[nodiscard]] static HRESULT commitUnlockPeBufferDirectSlabSwitchSync(
    D3D9PeBufferContext* recorder, const dxmt9::d3d9::pe::BufferRef& wireObject,
    D3D9PeBufferLockState& state, std::uint32_t switchSlab) noexcept {
  if (!recorder) return D3DERR_DEVICELOST;
  std::uint64_t switchChunkSeq = std::numeric_limits<std::uint64_t>::max();
  const HRESULT hr =
      recorder->CommitDirectSlabSwitchForChild(wireObject, switchSlab, &switchChunkSeq);
  if (FAILED(hr)) return hr;
  state.directRing.activeSlab = switchSlab;
  state.directRing.activeSlabSwitchSeq = switchChunkSeq;
  state.directRing.active = true;
  clearBufferLockStateNv(state);
  return S_OK;
}

DXMT9_PE_SYNC_COLD_ATTR [[nodiscard]] static HRESULT unlockPeBufferSlow(
    D9CBuffer* buffer, D3D9PeBufferContext* recorder, const dxmt9::d3d9::pe::BufferRef& wireObject,
    D3D9PeBufferLockState& state) noexcept {
  if (state.lockCount == 0u) return D3D_OK;
  if (state.lockCount > 1u) {
    --state.lockCount;
    return D3D_OK;
  }
  auto pendingNested = std::move(state.nestedLocks);
  state.nestedLocks.clear();
  bool outerSucceeded = false;
  struct RestoreNestedOnFail {
    std::vector<D3D9PeNestedBufferLock>& dst;
    std::vector<D3D9PeNestedBufferLock>& src;
    bool& ok;
    ~RestoreNestedOnFail() {
      if (!ok) dst = std::move(src);
    }
  } restoreGuard{state.nestedLocks, pendingNested, outerSucceeded};
  const bool outerWasStaged =
      state.lockMode == dxmt9::d3d9::generated::PeBufferLockMode::StagedDynamic ||
      state.lockMode == dxmt9::d3d9::generated::PeBufferLockMode::DynamicMirror;
  const UINT savedDescSize = state.descValid ? state.desc.size : 0u;
  auto clearState = [&]() noexcept {
    state.lockCount = 0u;
    state.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::None;
    state.directRingSwitchPending = false;
    state.directRingSwitchSlab = 0u;
    state.stagedIsDiscard = false;
    state.descValid = false;
    state.mappingWritable = false;
    state.desc = {};
    state.flags = 0;
    state.data = nullptr;
    state.mappedPtr = nullptr;
    state.mappedOffset = 0u;
    state.mappedSize = 0u;
    state.offset = 0;
    state.size = 0;
    state.stagedSrcOffset = 0;
  };
  auto commitPendingNested = [&]() noexcept -> HRESULT {
    bool anyWritable = false;
    for (const auto& entry : pendingNested) {
      if (entry.writable && entry.size > 0u) {
        anyWritable = true;
        break;
      }
    }
    if (!anyWritable) return S_OK;
    state.readonlyCache.invalidate();
    state.dynamicMirrorValid = false;
    if (outerWasStaged && recorder) {
      const HRESULT stagedHr = recorder->FlushStagedBufferUploadsIfPendingForChild();
      if (FAILED(stagedHr)) return stagedHr;
    }
    const HRESULT flushHr = flushChildRecorderForBufferLock(recorder, wireObject, 0u);
    if (FAILED(flushHr)) return flushHr;
    for (const auto& entry : pendingNested) {
      if (!entry.writable || entry.size == 0u) continue;
      const DWORD commitFlags = entry.flags & ~(D3DLOCK_READONLY | D3DLOCK_DISCARD);
      void* dstPtr = nullptr;
      const HRESULT lockHr =
          hr32(dxmt9c_buffer_lock(buffer, entry.offset, entry.size, &dstPtr, commitFlags));
      if (FAILED(lockHr)) return lockHr;
      if (!dstPtr) {
        (void)dxmt9c_buffer_unlock(buffer);
        return D3DERR_INVALIDCALL;
      }
      if (entry.baseline.size() == entry.size && (entry.flags & D3DLOCK_DISCARD) == 0u) {
        commitNestedBufferDiffBytesNv(static_cast<std::byte*>(dstPtr), entry.storage.data(),
                                      entry.baseline.data(), entry.size);
      } else {
        copyBufferBytesNv(dstPtr, entry.storage.data(), entry.size);
      }
      const HRESULT unlockHr = hr32(dxmt9c_buffer_unlock(buffer));
      if (FAILED(unlockHr)) return unlockHr;
      if (savedDescSize > 0u) {
        state.validEnd = dxmt9::d3d9::generated::advancePeBufferValidEnd(
            state.validEnd, entry.offset, entry.size, savedDescSize, /*isDiscard=*/false);
      }
    }
    return S_OK;
  };
  switch (state.lockMode) {
    case dxmt9::d3d9::generated::PeBufferLockMode::DirectRing:
      if (state.mappingWritable) {
        __atomic_thread_fence(__ATOMIC_RELEASE);
      }
      if (state.directRingSwitchPending) {
        if (!recorder) return D3DERR_DEVICELOST;
        std::uint64_t switchChunkSeq = std::numeric_limits<std::uint64_t>::max();
        const HRESULT hr = recorder->CommitDirectSlabSwitchForChild(
            wireObject, state.directRingSwitchSlab, &switchChunkSeq);
        if (FAILED(hr)) return hr;
        state.directRing.activeSlab = state.directRingSwitchSlab;
        state.directRing.activeSlabSwitchSeq = switchChunkSeq;
        state.directRing.active = true;
      }
      clearState();
      outerSucceeded = true;
      return commitPendingNested();
    case dxmt9::d3d9::generated::PeBufferLockMode::StagedDynamic: {
      if (!recorder) return D3DERR_DEVICELOST;
      const HRESULT hr = recorder->CommitStagedDynamicForChild(
          wireObject, state.offset, state.stagedSrcOffset, state.size, state.stagedIsDiscard);
      if (FAILED(hr)) return hr;
      clearState();
      outerSucceeded = true;
      return commitPendingNested();
    }
    case dxmt9::d3d9::generated::PeBufferLockMode::DynamicMirror: {
      if (!recorder) return D3DERR_DEVICELOST;
      if (state.mappingWritable) {
        const bool fullRename = state.stagedIsDiscard;
        const UINT clampedValidEnd = std::min(state.validEnd, state.desc.size);
        const UINT uploadOff = fullRename ? 0u : state.offset;
        const UINT uploadSize = fullRename ? clampedValidEnd : state.size;
        if (uploadSize > 0u) {
          if (!recorder->TryUploadStagedDynamicForChild(wireObject, uploadOff, uploadSize,
                                                        state.dynamicMirror.data() + uploadOff,
                                                        fullRename)) {
            const HRESULT stagedFlushHr = recorder->FlushStagedBufferUploadsIfPendingForChild();
            if (FAILED(stagedFlushHr)) return stagedFlushHr;
            const HRESULT flushHr = flushChildRecorderForBufferLock(recorder, wireObject, 0u);
            if (FAILED(flushHr)) return flushHr;
            const UINT fallbackSize = clampedValidEnd > 0u ? clampedValidEnd : state.desc.size;
            void* dstPtr = nullptr;
            const HRESULT lockHr = hr32(dxmt9c_buffer_lock(buffer, 0u, fallbackSize, &dstPtr, 0u));
            if (FAILED(lockHr)) return lockHr;
            if (!dstPtr) {
              (void)dxmt9c_buffer_unlock(buffer);
              return D3DERR_INVALIDCALL;
            }
            copyBufferBytesNv(dstPtr, state.dynamicMirror.data(), fallbackSize);
            const HRESULT unlockHr = hr32(dxmt9c_buffer_unlock(buffer));
            if (FAILED(unlockHr)) return unlockHr;
          }
        }
      }
      clearState();
      outerSucceeded = true;
      return commitPendingNested();
    }
    case dxmt9::d3d9::generated::PeBufferLockMode::ReadonlyCache:
      clearState();
      outerSucceeded = true;
      return commitPendingNested();
    case dxmt9::d3d9::generated::PeBufferLockMode::None:
    case dxmt9::d3d9::generated::PeBufferLockMode::SyncBackend:
      break;
  }
  const HRESULT flushHr = flushChildRecorderForBufferLock(recorder, wireObject, state.flags);
  if (FAILED(flushHr)) return flushHr;
  const HRESULT unlockHr = hr32(dxmt9c_buffer_unlock(buffer));
  if (SUCCEEDED(unlockHr)) {
    clearState();
    outerSucceeded = true;
    return commitPendingNested();
  }
  return unlockHr;
}

[[nodiscard]] static HRESULT unlockPeBuffer(D9CBuffer* buffer, D3D9PeBufferContext* recorder,
                                            const dxmt9::d3d9::pe::BufferRef& wireObject,
                                            D3D9PeBufferLockState& state,
                                            bool takeRecorderLock = true) noexcept {
  D3D9PeChildOperationGuard operation(takeRecorderLock ? recorder : nullptr);
  const auto nvOutcome = tryUnlockPeBufferFastNv(state);
  if (__builtin_expect(nvOutcome.isCommittedLocal(), 1)) {
    return D3D_OK;
  }
  if (__builtin_expect(nvOutcome.isNeedsCommit(), 1)) {
    if (nvOutcome.commit.requiresReleaseFence) {
      __atomic_thread_fence(__ATOMIC_RELEASE);
    }
    if (__builtin_expect(nvOutcome.commit.requiresSlabSwitchCommit, 0)) {
      return commitUnlockPeBufferDirectSlabSwitchSync(recorder, wireObject, state,
                                                      nvOutcome.commit.switchSlab);
    }
    return D3D_OK;
  }
  return unlockPeBufferSlow(buffer, recorder, wireObject, state);
}

/* ── VertexBuffer ───────────────────────────────────────────────────────────
 */

class D3D9VertexBufferImpl final : public IDirect3DVertexBuffer9 {
  dxmt9::d3d9::pe::PeHotChildHeader hot_{};
  D9CBuffer* b_;
  IDirect3DDevice9* device_;
  D3D9PeBufferContext* context_;
  const bool recorderLockRequired_;
  const bool ignoreLockBounds_;
  const bool allowDiscard_;
  D9CBufferDesc desc_{};
  bool descValid_ = false;
  bool tracksDefaultPool_ = false;
  D3D9PeBufferLockState lockState_{};
  dxmt9::d3d9::pe::BufferRef wireObject_{};
  std::atomic<DWORD> priorityShadow_{0};
  dxmt9::util::ComPrivateData privateData_{};

public:
  D3D9VertexBufferImpl(D9CBuffer* b, IDirect3DDevice9* device,
                       D3D9PeBufferContext* recorder = nullptr,
                       const D9CBufferDesc* seededDesc = nullptr,
                       const D9CWireObjectIdentity* seededIdentity = nullptr)
      : b_(b),
        device_(device),
        context_(recorder),
        recorderLockRequired_(recorder && recorder->RecorderLockRequiredForChild()),
        ignoreLockBounds_(dxmt9::util::runtimeConfig().ignoreLockBounds),
        allowDiscard_(dxmt9::util::runtimeConfig().allowDiscard) {
    dxmt9::d3d9::pe::verifyHotChildLayout(static_cast<IDirect3DVertexBuffer9*>(this), &hot_);
    hot_.ownerDevice = device;
    hot_.kind = static_cast<std::uint8_t>(D9C_CHUNK_HANDLE_KIND_BUFFER);
    dxmt9::d3d9::pe::publishHotChildVtable(dxmt9::d3d9::pe::peVertexBufferVtable,
                                           static_cast<IDirect3DVertexBuffer9*>(this));
    if (device_) device_->AddRef();
    dxmt9::d3d9::pe::cacheWireObjectRef(b_, dxmt9c_buffer_get_wire_identity, wireObject_,
                                        seededIdentity);
    hot_.wire = wireObject_;
    if (seededDesc && b_) {
      desc_ = *seededDesc;
      descValid_ = true;
    } else {
      descValid_ = loadBufferDesc(b_, desc_);
    }
    tracksDefaultPool_ = bufferIsDefaultPool(desc_, descValid_);
    if (tracksDefaultPool_ && context_) {
      context_->AddDefaultPoolResourceRefForChild();
    }
  }
  ~D3D9VertexBufferImpl() {
    if (context_) {
      D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
      if (lockState_.lockCount > 0u &&
          lockState_.lockMode == dxmt9::d3d9::generated::PeBufferLockMode::StagedDynamic) {
        lockState_.lockCount = 0u;
        lockState_.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::None;
        context_->AbortStagedDynamicForChild();
      }
      (void)context_->FlushStagedBufferUploadsIfPendingForChild();
    }
    if (context_) {
      context_->ReleaseUnixHandleDeferredForChild(D9C_CHUNK_HANDLE_KIND_BUFFER, b_);
    } else {
      dxmt9c_buffer_release(b_);
    }
  }

  D9CBuffer* raw() const { return b_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  const dxmt9::d3d9::pe::BufferRef& wireObject() const { return wireObject_; }
  void invalidateReadonlyCache() noexcept { lockState_.readonlyCache.invalidate(); }

  HRESULT readRangeWithoutRecorderLock(UINT offset, UINT size, void* dst) noexcept {
    if (size == 0u) return S_OK;
    if (!dst || !b_) return D3DERR_INVALIDCALL;
    auto& state = lockState_;
    if (state.dynamicMirrorValid && offset <= state.dynamicMirror.size() &&
        size <= state.dynamicMirror.size() - offset) {
      std::memcpy(dst, state.dynamicMirror.data() + offset, size);
    } else if (state.lockCount == 0u && state.directRing.active &&
               state.directRing.activeSlab < state.directRing.slabCount &&
               state.directRing.slabPtrs[state.directRing.activeSlab] != nullptr &&
               offset <= state.directRing.slabSize && size <= state.directRing.slabSize - offset) {
      std::memcpy(
          dst,
          static_cast<const std::byte*>(state.directRing.slabPtrs[state.directRing.activeSlab]) +
              offset,
          size);
    } else {
      if (context_) {
        const HRESULT stagedHr = context_->FlushStagedBufferUploadsIfPendingForChild();
        if (FAILED(stagedHr)) return stagedHr;
      }
      if (state.lockCount > 0u) {
        switch (state.lockMode) {
          case dxmt9::d3d9::generated::PeBufferLockMode::ReadonlyCache:
            if (state.readonlyCache.dataFor(offset) && offset <= state.mappedSize &&
                size <= state.mappedSize - offset) {
              std::memcpy(dst, state.readonlyCache.dataFor(offset), size);
            } else {
              const HRESULT seedHr = hr32(dxmt9c_buffer_read_subrange(b_, offset, size, dst));
              if (FAILED(seedHr)) return seedHr;
            }
            break;
          case dxmt9::d3d9::generated::PeBufferLockMode::DirectRing:
            if (state.mappedPtr && offset <= state.mappedSize &&
                size <= state.mappedSize - offset) {
              std::memcpy(dst, static_cast<const std::byte*>(state.mappedPtr) + offset, size);
            } else {
              const HRESULT seedHr = hr32(dxmt9c_buffer_read_subrange(b_, offset, size, dst));
              if (FAILED(seedHr)) return seedHr;
            }
            break;
          case dxmt9::d3d9::generated::PeBufferLockMode::DynamicMirror:
            if (state.dynamicMirrorValid && offset <= state.dynamicMirror.size() &&
                size <= state.dynamicMirror.size() - offset) {
              std::memcpy(dst, state.dynamicMirror.data() + offset, size);
            } else {
              const HRESULT seedHr = hr32(dxmt9c_buffer_read_subrange(b_, offset, size, dst));
              if (FAILED(seedHr)) return seedHr;
            }
            break;
          case dxmt9::d3d9::generated::PeBufferLockMode::None:
          case dxmt9::d3d9::generated::PeBufferLockMode::StagedDynamic:
          case dxmt9::d3d9::generated::PeBufferLockMode::SyncBackend: {
            const HRESULT seedHr = hr32(dxmt9c_buffer_read_subrange(b_, offset, size, dst));
            if (FAILED(seedHr)) return seedHr;
            break;
          }
        }
      } else {
        const HRESULT seedHr = hr32(dxmt9c_buffer_read_subrange(b_, offset, size, dst));
        if (FAILED(seedHr)) return seedHr;
      }
    }
    if (state.lockCount > 0u) {
      auto overlayRange = [&](UINT srcOff, UINT srcSize, const std::byte* srcBuf,
                              const std::byte* baselineBuf) noexcept {
        if (!srcBuf || srcSize == 0u) return;
        const std::uint64_t dStart = offset;
        const std::uint64_t dEnd = dStart + size;
        const std::uint64_t sStart = srcOff;
        const std::uint64_t sEnd = sStart + srcSize;
        const std::uint64_t oStart = std::max(dStart, sStart);
        const std::uint64_t oEnd = std::min(dEnd, sEnd);
        if (oEnd > oStart) {
          auto* dstBytes = static_cast<std::byte*>(dst) + (oStart - dStart);
          const auto* srcBytes = srcBuf + (oStart - sStart);
          const auto n = static_cast<std::size_t>(oEnd - oStart);
          if (baselineBuf) {
            const auto* baseBytes = baselineBuf + (oStart - sStart);
            for (std::size_t k = 0u; k < n; ++k) {
              if (srcBytes[k] != baseBytes[k]) dstBytes[k] = srcBytes[k];
            }
          } else {
            std::memcpy(dstBytes, srcBytes, n);
          }
        }
      };
      if (state.mappingWritable && state.mappedPtr) {
        overlayRange(state.mappedOffset, state.mappedSize,
                     static_cast<const std::byte*>(state.mappedPtr), nullptr);
      }
      for (const auto& prior : state.nestedLocks) {
        if (prior.writable && prior.size > 0u) {
          const std::byte* baselinePtr =
              (prior.baseline.size() == prior.size && (prior.flags & D3DLOCK_DISCARD) == 0u)
                  ? prior.baseline.data()
                  : nullptr;
          overlayRange(prior.offset, prior.size, prior.storage.data(), baselinePtr);
        }
      }
    }
    return S_OK;
  }

  HRESULT writeRangeWithoutRecorderLock(UINT offset, UINT size, const void* src) noexcept {
    if (size == 0u) return S_OK;
    if (!src || !b_) return D3DERR_INVALIDCALL;
    auto& state = lockState_;
    if (state.lockCount > 0u) {
      const bool withinMapped = state.mappedPtr != nullptr && state.mappingWritable &&
                                offset >= state.mappedOffset && size <= state.mappedSize &&
                                (offset - state.mappedOffset) <= state.mappedSize - size;
      if (withinMapped) {
        std::memcpy(static_cast<std::byte*>(state.mappedPtr) + (offset - state.mappedOffset), src,
                    size);
        if (state.descValid) {
          state.validEnd = dxmt9::d3d9::generated::advancePeBufferValidEnd(
              state.validEnd, offset, size, state.desc.size, /*isDiscard=*/false);
        }
        if (state.lockMode == dxmt9::d3d9::generated::PeBufferLockMode::DynamicMirror) {
          state.stagedIsDiscard = true;
        }
        state.readonlyCache.invalidate();
        return S_OK;
      }
      D3D9PeNestedBufferLock entry{};
      entry.offset = offset;
      entry.size = size;
      entry.flags = 0u;
      entry.writable = true;
      try {
        entry.storage.resize(size);
        std::memcpy(entry.storage.data(), src, size);
        state.nestedLocks.push_back(std::move(entry));
      } catch (...) {
        return E_OUTOFMEMORY;
      }
      state.readonlyCache.invalidate();
      return S_OK;
    }
    void* dstPtr = nullptr;
    const HRESULT lockHr =
        lockPeBuffer(b_, context_, desc_, descValid_, wireObject_, lockState_, offset, size,
                     &dstPtr, 0u, /*takeRecorderLock=*/false, ignoreLockBounds_, allowDiscard_);
    if (FAILED(lockHr) || !dstPtr) {
      return FAILED(lockHr) ? lockHr : D3DERR_INVALIDCALL;
    }
    std::memcpy(dstPtr, src, size);
    const HRESULT unlockHr =
        unlockPeBuffer(b_, context_, wireObject_, lockState_, /*takeRecorderLock=*/false);
    state.readonlyCache.invalidate();
    return unlockHr;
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
        IsEqualGUID(riid, IID_IDirect3DVertexBuffer9)) {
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
    return setPrivateData(privateData_, guid, data, size, flags, "vb", this);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data,
                                           DWORD* size) noexcept override {
    return getPrivateData(privateData_, guid, data, size, "vb", this);
  }
  HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) noexcept override {
    return freePrivateData(privateData_, guid, "vb", this);
  }
  DWORD STDMETHODCALLTYPE SetPriority(DWORD newPriority) noexcept override {
    if (bufferPriorityWriteable(desc_, descValid_)) {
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
  D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override { return D3DRTYPE_VERTEXBUFFER; }
  HRESULT STDMETHODCALLTYPE Lock(UINT off, UINT size, void** pp, DWORD flags) noexcept override {
    return lockPeBuffer(b_, context_, desc_, descValid_, wireObject_, lockState_, off, size, pp,
                        flags, recorderLockRequired_, ignoreLockBounds_, allowDiscard_);
  }
  HRESULT STDMETHODCALLTYPE Unlock() noexcept override {
    return unlockPeBuffer(b_, context_, wireObject_, lockState_, recorderLockRequired_);
  }
  HRESULT STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC* pDesc) noexcept override {
    if (!pDesc) return D3DERR_INVALIDCALL;
    D9CBufferDesc desc{};
    const HRESULT hr = cachedBufferDescOrFetch(b_, desc_, descValid_, desc);
    if (FAILED(hr)) {
      dxmt9DeviceDebugLog("vb_get_desc vb=%p -> hr=0x%08x", this, (unsigned)hr);
      return hr;
    }
    fillVertexBufferDesc(desc, *pDesc);
    dxmt9DeviceDebugLog("vb_get_desc vb=%p -> size=%u usage=0x%x pool=%u fvf=0x%x", this, desc.size,
                        desc.usage, desc.pool, desc.fvf);
    return S_OK;
  }
};

/* ── IndexBuffer ────────────────────────────────────────────────────────────
 */

class D3D9IndexBufferImpl final : public IDirect3DIndexBuffer9 {
  dxmt9::d3d9::pe::PeHotChildHeader hot_{};
  D9CBuffer* b_;
  IDirect3DDevice9* device_;
  D3D9PeBufferContext* context_;
  const bool recorderLockRequired_;
  const bool ignoreLockBounds_;
  const bool allowDiscard_;
  D9CBufferDesc desc_{};
  bool descValid_ = false;
  bool tracksDefaultPool_ = false;
  D3D9PeBufferLockState lockState_{};
  dxmt9::d3d9::pe::BufferRef wireObject_{};
  std::atomic<DWORD> priorityShadow_{0};
  dxmt9::util::ComPrivateData privateData_{};

public:
  D3D9IndexBufferImpl(D9CBuffer* b, IDirect3DDevice9* device,
                      D3D9PeBufferContext* recorder = nullptr,
                      const D9CBufferDesc* seededDesc = nullptr,
                      const D9CWireObjectIdentity* seededIdentity = nullptr)
      : b_(b),
        device_(device),
        context_(recorder),
        recorderLockRequired_(recorder && recorder->RecorderLockRequiredForChild()),
        ignoreLockBounds_(dxmt9::util::runtimeConfig().ignoreLockBounds),
        allowDiscard_(dxmt9::util::runtimeConfig().allowDiscard) {
    dxmt9::d3d9::pe::verifyHotChildLayout(static_cast<IDirect3DIndexBuffer9*>(this), &hot_);
    hot_.ownerDevice = device;
    hot_.kind = static_cast<std::uint8_t>(D9C_CHUNK_HANDLE_KIND_BUFFER);
    dxmt9::d3d9::pe::publishHotChildVtable(dxmt9::d3d9::pe::peIndexBufferVtable,
                                           static_cast<IDirect3DIndexBuffer9*>(this));
    if (device_) device_->AddRef();
    dxmt9::d3d9::pe::cacheWireObjectRef(b_, dxmt9c_buffer_get_wire_identity, wireObject_,
                                        seededIdentity);
    hot_.wire = wireObject_;
    if (seededDesc && b_) {
      desc_ = *seededDesc;
      descValid_ = true;
    } else {
      descValid_ = loadBufferDesc(b_, desc_);
    }
    tracksDefaultPool_ = bufferIsDefaultPool(desc_, descValid_);
    if (tracksDefaultPool_ && context_) {
      context_->AddDefaultPoolResourceRefForChild();
    }
  }
  ~D3D9IndexBufferImpl() {
    if (context_) {
      D3D9PeChildOperationGuard operation(recorderLockRequired_ ? context_ : nullptr);
      if (lockState_.lockCount > 0u &&
          lockState_.lockMode == dxmt9::d3d9::generated::PeBufferLockMode::StagedDynamic) {
        lockState_.lockCount = 0u;
        lockState_.lockMode = dxmt9::d3d9::generated::PeBufferLockMode::None;
        context_->AbortStagedDynamicForChild();
      }
      (void)context_->FlushStagedBufferUploadsIfPendingForChild();
    }
    if (context_) {
      context_->ReleaseUnixHandleDeferredForChild(D9C_CHUNK_HANDLE_KIND_BUFFER, b_);
    } else {
      dxmt9c_buffer_release(b_);
    }
  }

  D9CBuffer* raw() const { return b_; }
  IDirect3DDevice9* ownerDevice() const { return device_; }
  const dxmt9::d3d9::pe::BufferRef& wireObject() const { return wireObject_; }
  void invalidateReadonlyCache() noexcept { lockState_.readonlyCache.invalidate(); }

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
        IsEqualGUID(riid, IID_IDirect3DIndexBuffer9)) {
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
    return setPrivateData(privateData_, guid, data, size, flags, "ib", this);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data,
                                           DWORD* size) noexcept override {
    return getPrivateData(privateData_, guid, data, size, "ib", this);
  }
  HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) noexcept override {
    return freePrivateData(privateData_, guid, "ib", this);
  }
  DWORD STDMETHODCALLTYPE SetPriority(DWORD newPriority) noexcept override {
    if (bufferPriorityWriteable(desc_, descValid_)) {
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
  D3DRESOURCETYPE STDMETHODCALLTYPE GetType() noexcept override { return D3DRTYPE_INDEXBUFFER; }
  HRESULT STDMETHODCALLTYPE Lock(UINT off, UINT size, void** pp, DWORD flags) noexcept override {
    return lockPeBuffer(b_, context_, desc_, descValid_, wireObject_, lockState_, off, size, pp,
                        flags, recorderLockRequired_, ignoreLockBounds_, allowDiscard_);
  }
  HRESULT STDMETHODCALLTYPE Unlock() noexcept override {
    return unlockPeBuffer(b_, context_, wireObject_, lockState_, recorderLockRequired_);
  }
  HRESULT STDMETHODCALLTYPE GetDesc(D3DINDEXBUFFER_DESC* pDesc) noexcept override {
    if (!pDesc) return D3DERR_INVALIDCALL;
    D9CBufferDesc desc{};
    const HRESULT hr = cachedBufferDescOrFetch(b_, desc_, descValid_, desc);
    if (FAILED(hr)) {
      dxmt9DeviceDebugLog("ib_get_desc ib=%p -> hr=0x%08x", this, (unsigned)hr);
      return hr;
    }
    fillIndexBufferDesc(desc, *pDesc);
    dxmt9DeviceDebugLog("ib_get_desc ib=%p -> size=%u usage=0x%x pool=%u fmt=%u", this, desc.size,
                        desc.usage, desc.pool, desc.format);
    return S_OK;
  }
};

/* =========================================================================
 * Public factory + trusted reference helpers for buffer family.
 * ========================================================================= */

IDirect3DVertexBuffer9* CreatePeVertexBuffer(D9CBuffer* buffer, IDirect3DDevice9* device,
                                             D3D9PeBufferContext* recorder,
                                             const D9CBufferDesc* seededDesc,
                                             const D9CWireObjectIdentity* seededIdentity) noexcept {
  return peNewNoexcept<D3D9VertexBufferImpl>(buffer, device, recorder, seededDesc, seededIdentity);
}

IDirect3DIndexBuffer9* CreatePeIndexBuffer(D9CBuffer* buffer, IDirect3DDevice9* device,
                                           D3D9PeBufferContext* recorder,
                                           const D9CBufferDesc* seededDesc,
                                           const D9CWireObjectIdentity* seededIdentity) noexcept {
  return peNewNoexcept<D3D9IndexBufferImpl>(buffer, device, recorder, seededDesc, seededIdentity);
}

namespace {
template <typename Impl, typename Interface, typename Validated>
HRESULT validateBuffer(Interface* object, const void* expectedOwnerDevice,
                       dxmt9::d3d9::pe::PeConcreteObjectKind kind,
                       const std::atomic<const void*>& cachedVtable, Validated* out) noexcept {
  D3D9PeValidatedObjectWriter::clear(out);
  if (!object) return S_OK;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr = dxmt9::d3d9::pe::loadImmutableOncePtr(cachedVtable);
  Impl* impl =
      (vptr && vptr == expectedVptr) ? static_cast<Impl*>(object) : dynamic_cast<Impl*>(object);
  if (!impl || static_cast<Interface*>(impl) != object) {
    return D3DERR_INVALIDCALL;
  }
  const auto& wire = impl->wireObject();
  const dxmt9::d3d9::pe::PeConcreteMemberIdentity identity{
      .kind = kind,
      .ownerDevice = impl->ownerDevice(),
      .publicIdentity = static_cast<Interface*>(impl),
      .wireIdentity = wire.identity,
  };
  if (!dxmt9::d3d9::pe::validateConcreteMemberIdentity(identity, kind, expectedOwnerDevice,
                                                       object)) {
    return D3DERR_INVALIDCALL;
  }
  D3D9PeValidatedObjectWriter::assign(out, object, expectedOwnerDevice, impl->raw(), wire, 0u,
                                      kind);
  return S_OK;
}
}  // namespace

HRESULT D3D9PeValidateVertexBuffer(IDirect3DVertexBuffer9* object, const void* expectedOwnerDevice,
                                   D3D9PeValidatedVertexBuffer* out) noexcept {
  return validateBuffer<D3D9VertexBufferImpl>(object, expectedOwnerDevice,
                                              dxmt9::d3d9::pe::PeConcreteObjectKind::VertexBuffer,
                                              dxmt9::d3d9::pe::peVertexBufferVtable, out);
}

HRESULT D3D9PeValidateIndexBuffer(IDirect3DIndexBuffer9* object, const void* expectedOwnerDevice,
                                  D3D9PeValidatedIndexBuffer* out) noexcept {
  return validateBuffer<D3D9IndexBufferImpl>(object, expectedOwnerDevice,
                                             dxmt9::d3d9::pe::PeConcreteObjectKind::IndexBuffer,
                                             dxmt9::d3d9::pe::peIndexBufferVtable, out);
}

void D3D9PeInvalidateVertexBufferReadonlyCache(const D3D9PeValidatedVertexBuffer& buffer) noexcept {
  auto* pub = buffer.publicIdentity();
  if (!pub) return;
  const void* vptr = *reinterpret_cast<const void* const*>(pub);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVertexBufferVtable);
  D3D9VertexBufferImpl* impl = (vptr && vptr == expectedVptr)
                                   ? static_cast<D3D9VertexBufferImpl*>(pub)
                                   : dynamic_cast<D3D9VertexBufferImpl*>(pub);
  if (impl) impl->invalidateReadonlyCache();
}

HRESULT D3D9PeReadVertexBufferRange(IDirect3DVertexBuffer9* vb, UINT offset, UINT size,
                                    void* dst) noexcept {
  if (!vb) return D3DERR_INVALIDCALL;
  const void* vptr = *reinterpret_cast<const void* const*>(vb);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVertexBufferVtable);
  D3D9VertexBufferImpl* impl = (vptr && vptr == expectedVptr)
                                   ? static_cast<D3D9VertexBufferImpl*>(vb)
                                   : dynamic_cast<D3D9VertexBufferImpl*>(vb);
  if (!impl || static_cast<IDirect3DVertexBuffer9*>(impl) != vb) return D3DERR_INVALIDCALL;
  return impl->readRangeWithoutRecorderLock(offset, size, dst);
}

HRESULT D3D9PeWriteVertexBufferRange(IDirect3DVertexBuffer9* vb, UINT offset, UINT size,
                                     const void* src) noexcept {
  if (!vb) return D3DERR_INVALIDCALL;
  const void* vptr = *reinterpret_cast<const void* const*>(vb);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVertexBufferVtable);
  D3D9VertexBufferImpl* impl = (vptr && vptr == expectedVptr)
                                   ? static_cast<D3D9VertexBufferImpl*>(vb)
                                   : dynamic_cast<D3D9VertexBufferImpl*>(vb);
  if (!impl || static_cast<IDirect3DVertexBuffer9*>(impl) != vb) return D3DERR_INVALIDCALL;
  return impl->writeRangeWithoutRecorderLock(offset, size, src);
}

void D3D9PeAcquirePrivateVertexBuffer(IDirect3DVertexBuffer9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVertexBufferVtable);
  auto* impl = (vptr && vptr == expectedVptr) ? static_cast<D3D9VertexBufferImpl*>(object)
                                              : dynamic_cast<D3D9VertexBufferImpl*>(object);
  if (impl) {
    impl->acquirePrivateRef();
  } else {
    object->AddRef();
  }
}

void D3D9PeReleasePrivateVertexBuffer(IDirect3DVertexBuffer9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVertexBufferVtable);
  auto* impl = (vptr && vptr == expectedVptr) ? static_cast<D3D9VertexBufferImpl*>(object)
                                              : dynamic_cast<D3D9VertexBufferImpl*>(object);
  if (impl) {
    impl->releasePrivateRef();
  } else {
    object->Release();
  }
}

void D3D9PeAcquirePrivateIndexBuffer(IDirect3DIndexBuffer9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peIndexBufferVtable);
  auto* impl = (vptr && vptr == expectedVptr) ? static_cast<D3D9IndexBufferImpl*>(object)
                                              : dynamic_cast<D3D9IndexBufferImpl*>(object);
  if (impl) {
    impl->acquirePrivateRef();
  } else {
    object->AddRef();
  }
}

void D3D9PeReleasePrivateIndexBuffer(IDirect3DIndexBuffer9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peIndexBufferVtable);
  auto* impl = (vptr && vptr == expectedVptr) ? static_cast<D3D9IndexBufferImpl*>(object)
                                              : dynamic_cast<D3D9IndexBufferImpl*>(object);
  if (impl) {
    impl->releasePrivateRef();
  } else {
    object->Release();
  }
}
