#pragma once

// Common hot prefix placed as the very first data member right after the COM
// vtable pointer on PE child COM wrappers (Texture2D, VertexBuffer,
// IndexBuffer, VertexShader, PixelShader, VertexDecl).
//
// Invariant:
//   - On every participating single-inheritance COM wrapper `T`, `hot_` is the
//     first non-static data member, so its byte offset from `this` is strictly
//     `kPeHotChildHeaderOffset` (`max(sizeof(void*), alignof(PeHotChildHeader))`).
//   - `hot_.refs` is the wrapper's sole COM reference count (`AddRef`/`Release`
//     mutate `hot_.refs` directly).
//   - A caller may ONLY read `PeHotChildHeader` from an arbitrary COM pointer
//     after proving `*(const void* const*)ptr == loadImmutableOncePtr(expectedVtable)`.
//     Foreign COM objects, Cube/Volume textures, or unrecognized pointers miss
//     the vtable equality check and fall back to out-of-line `D3D9PeValidate*`.

#include "pe/lifetime/d3d9_pe_dual_com_lifetime.hpp"
#include "pe/abi/d3d9_pe_vtable_registry.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"
#include "pe/lifetime/d3d9_pe_wire_types.hpp"
#include "pe/abi/d3d9_pe_shader_const_meta.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9/device_c.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

struct IDirect3DDevice9;

namespace dxmt9::d3d9::pe {

struct PeHotChildHeader {
  static constexpr std::uint8_t kFlagAutogenMip = 1u << 1u;

  DualComLifetime lifetime{};
  std::uint8_t flags = 0u;
  std::uint8_t kind = 0u;
  // ST-device-thread-confined epoch pin stamp (F-REC-1.8):
  //   0           = unpinned
  //   1..0x7FFFFF = last touched epoch
  //   bit 31      = transient evictUnbound keep mark
  // Plain non-atomic word; never accessed under D3DCREATE_MULTITHREADED.
  std::uint32_t stPinEpoch = 0u;
  IDirect3DDevice9* ownerDevice = nullptr;
  PeWireObjectRef wire{};

  DualComTransition acquirePublic() noexcept {
    return lifetime.transition(DualComAction::AcquirePublic);
  }
  DualComTransition releasePublic() noexcept {
    return lifetime.transition(DualComAction::ReleasePublic);
  }
  template <typename AcquireParentsFn>
  std::uint32_t acquirePublicWithParents(AcquireParentsFn&& acquireParents) noexcept {
    return lifetime.acquirePublicWithParents(std::forward<AcquireParentsFn>(acquireParents));
  }
  template <typename ReleaseParentsFn, typename DestroyFn>
  std::uint32_t releasePublicWithParents(ReleaseParentsFn&& releaseParents,
                                         DestroyFn&& destroy) noexcept {
    return lifetime.releasePublicWithParents(std::forward<ReleaseParentsFn>(releaseParents),
                                             std::forward<DestroyFn>(destroy));
  }
  void acquirePrivate() noexcept { lifetime.acquirePrivate(); }
  DualComTransition releasePrivate() noexcept {
    DualComTransition out{};
    out.destroy = lifetime.releasePrivate();
    out.valid = true;
    return out;
  }
  bool tryReleasePrivateNonTerminal() noexcept { return lifetime.tryReleasePrivateNonTerminal(); }

  constexpr bool autogenMip() const noexcept { return (flags & kFlagAutogenMip) != 0u; }

  template <std::uint32_t Kind>
  PeLocalObjectRef<Kind> wireAs() const noexcept {
    PeLocalObjectRef<Kind> out{};
    static_cast<PeWireObjectRef&>(out) = wire;
    return out;
  }
};

// Only the two validated shader vtables carry the extended prefix.
struct PeHotShaderHeader final : PeHotChildHeader {
  PeShaderConstMeta constMeta{};
};
static_assert(alignof(PeHotShaderHeader) == alignof(PeHotChildHeader));

inline constexpr std::ptrdiff_t kPeHotChildHeaderOffset = static_cast<std::ptrdiff_t>(
    (sizeof(void*) < alignof(PeHotChildHeader)) ? alignof(PeHotChildHeader) : sizeof(void*));

// Process-wide published COM vtable pointers backed by the single cache-line
// `gPeD3d9VtableRegistry` (F-REC-1.6).
inline std::atomic<const void*>& peTexture2DVtable =
    gPeD3d9VtableRegistry.slot(PeD3d9VtableKind::Texture2D);
inline std::atomic<const void*>& peCubeTextureVtable =
    gPeD3d9VtableRegistry.slot(PeD3d9VtableKind::CubeTexture);
inline std::atomic<const void*>& peVolumeTextureVtable =
    gPeD3d9VtableRegistry.slot(PeD3d9VtableKind::VolumeTexture);
inline std::atomic<const void*>& peVertexBufferVtable =
    gPeD3d9VtableRegistry.slot(PeD3d9VtableKind::VertexBuffer);
inline std::atomic<const void*>& peIndexBufferVtable =
    gPeD3d9VtableRegistry.slot(PeD3d9VtableKind::IndexBuffer);
inline std::atomic<const void*>& peVertexShaderVtable =
    gPeD3d9VtableRegistry.slot(PeD3d9VtableKind::VertexShader);
inline std::atomic<const void*>& pePixelShaderVtable =
    gPeD3d9VtableRegistry.slot(PeD3d9VtableKind::PixelShader);
inline std::atomic<const void*>& peVertexDeclVtable =
    gPeD3d9VtableRegistry.slot(PeD3d9VtableKind::VertexDecl);
inline std::atomic<const void*>& peSurfaceVtable =
    gPeD3d9ColdVtableRegistry.slot(PeD3d9ColdVtableKind::Surface);
inline std::atomic<const void*>& peQueryVtable =
    gPeD3d9ColdVtableRegistry.slot(PeD3d9ColdVtableKind::Query);

inline void publishHotChildVtable(std::atomic<const void*>& slot, const void* comObj) noexcept {
  if (!comObj) return;
  publishImmutableOncePtr(slot, *reinterpret_cast<const void* const*>(comObj));
}

inline void verifyHotChildLayout(const void* self, const PeHotChildHeader* hotPtr) noexcept {
  const auto actual = reinterpret_cast<const char*>(hotPtr) - reinterpret_cast<const char*>(self);
  DXMT9_ASSERT(actual == kPeHotChildHeaderOffset);
  (void)actual;
}

inline __attribute__((always_inline)) PeHotChildHeader* tryHotChildHeader(
    void* comObj, const std::atomic<const void*>& expectedVtable) noexcept {
  if (!comObj) return nullptr;
  const void* const vt = loadImmutableOncePtr(expectedVtable);
  if (__builtin_expect(vt == nullptr || *reinterpret_cast<const void* const*>(comObj) != vt, 0)) {
    return nullptr;
  }
  return reinterpret_cast<PeHotChildHeader*>(reinterpret_cast<char*>(comObj) +
                                             kPeHotChildHeaderOffset);
}

inline __attribute__((always_inline)) PeHotChildHeader* tryHotTextureHeader(void* comObj) noexcept {
  if (!comObj) return nullptr;
  const void* const actual = *reinterpret_cast<const void* const*>(comObj);
  if (__builtin_expect(actual == nullptr, 0)) return nullptr;
  const void* const vt2d = loadImmutableOncePtr(peTexture2DVtable);
  if (__builtin_expect(actual == vt2d, 1) ||
      actual == loadImmutableOncePtr(peCubeTextureVtable) ||
      actual == loadImmutableOncePtr(peVolumeTextureVtable)) {
    return reinterpret_cast<PeHotChildHeader*>(reinterpret_cast<char*>(comObj) +
                                               kPeHotChildHeaderOffset);
  }
  return nullptr;
}

inline __attribute__((always_inline)) PeHotChildHeader* tryFastValidateHotTexture(
    void* comObj, const IDirect3DDevice9* expectedOwner) noexcept {
  auto* const hdr = tryHotTextureHeader(comObj);
  if (__builtin_expect(hdr == nullptr, 0)) return nullptr;
  if (__builtin_expect(hdr->ownerDevice != expectedOwner ||
                           !hdr->wire.valid(D9C_CHUNK_HANDLE_KIND_TEXTURE),
                       0)) {
    return nullptr;
  }
  return hdr;
}

inline __attribute__((always_inline)) PeHotChildHeader* tryFastValidateHotChild(
    void* comObj, const std::atomic<const void*>& expectedVtable,
    const IDirect3DDevice9* expectedOwner, std::uint32_t expectedKind) noexcept {
  auto* const hdr = tryHotChildHeader(comObj, expectedVtable);
  if (__builtin_expect(hdr == nullptr, 0)) return nullptr;
  if (__builtin_expect(hdr->ownerDevice != expectedOwner || !hdr->wire.valid(expectedKind), 0)) {
    return nullptr;
  }
  return hdr;
}

// Inline non-virtual private-ref swap for device-bound PE child wrappers.
// Acquires `newHdr`'s private ref directly and releases `oldHdr`'s private ref
// inline whenever it is non-terminal (`publicRefs > 0 || privateRefs > 1`);
// only falls back to the cold concrete release helper on final destruction or
// non-fast subtypes (e.g., CubeTexture / VolumeTexture).
template <typename Interface, typename AcquireFallback, typename ReleaseFallback>
inline __attribute__((always_inline)) void swapHotChildRef(
    Interface*& slot, Interface* next, PeHotChildHeader* nextHdr,
    const std::atomic<const void*>& expectedVtable, AcquireFallback&& acquireFallback,
    ReleaseFallback&& releaseFallback) noexcept {
  if (nextHdr != nullptr) {
    nextHdr->acquirePrivate();
  } else if (next != nullptr) {
    acquireFallback(next);
  }
  Interface* const prev = slot;
  slot = next;
  if (prev != nullptr) {
    auto* const prevHdr = tryHotChildHeader(prev, expectedVtable);
    if (__builtin_expect(prevHdr != nullptr, 1)) {
      if (__builtin_expect(!prevHdr->tryReleasePrivateNonTerminal(), 0)) {
        releaseFallback(prev);
      }
    } else {
      releaseFallback(prev);
    }
  }
}

// Same contract as `swapHotChildRef`, except the caller tracks in a slot trust
// bitmask whether `slot` already holds a pointer proven to match
// `expectedVtable` (and thus `kPeHotChildHeaderOffset` layout). Trusted
// unbinds skip the vtable load and pointer dereference on `prev`.
template <typename Interface, typename AcquireFallback, typename ReleaseFallback>
inline __attribute__((always_inline)) void swapHotChildRefTrusted(
    Interface*& slot, Interface* next, PeHotChildHeader* nextHdr, bool prevTrusted,
    const std::atomic<const void*>& expectedVtable, AcquireFallback&& acquireFallback,
    ReleaseFallback&& releaseFallback) noexcept {
  if (nextHdr != nullptr) {
    nextHdr->acquirePrivate();
  } else if (next != nullptr) {
    acquireFallback(next);
  }
  Interface* const prev = slot;
  slot = next;
  if (prev != nullptr) {
    PeHotChildHeader* prevHdr = nullptr;
    if (__builtin_expect(prevTrusted, 1)) {
      DXMT9_ASSERT(tryHotChildHeader(prev, expectedVtable) != nullptr);
      prevHdr = reinterpret_cast<PeHotChildHeader*>(reinterpret_cast<char*>(prev) +
                                                    kPeHotChildHeaderOffset);
    } else {
      prevHdr = tryHotChildHeader(prev, expectedVtable);
    }
    if (__builtin_expect(prevHdr != nullptr, 1)) {
      if (__builtin_expect(!prevHdr->tryReleasePrivateNonTerminal(), 0)) {
        releaseFallback(prev);
      }
    } else {
      releaseFallback(prev);
    }
  }
}

template <typename Interface, typename AcquireFallback, typename ReleaseFallback>
inline __attribute__((always_inline)) void swapHotTextureRefTrusted(
    Interface*& slot, Interface* next, PeHotChildHeader* nextHdr, bool prevTrusted,
    AcquireFallback&& acquireFallback, ReleaseFallback&& releaseFallback) noexcept {
  if (nextHdr != nullptr) {
    nextHdr->acquirePrivate();
  } else if (next != nullptr) {
    acquireFallback(next);
  }
  Interface* const prev = slot;
  slot = next;
  if (prev != nullptr) {
    PeHotChildHeader* prevHdr = nullptr;
    if (__builtin_expect(prevTrusted, 1)) {
      DXMT9_ASSERT(tryHotTextureHeader(prev) != nullptr);
      prevHdr = reinterpret_cast<PeHotChildHeader*>(reinterpret_cast<char*>(prev) +
                                                    kPeHotChildHeaderOffset);
    } else {
      prevHdr = tryHotTextureHeader(prev);
    }
    if (__builtin_expect(prevHdr != nullptr, 1)) {
      if (__builtin_expect(!prevHdr->tryReleasePrivateNonTerminal(), 0)) {
        releaseFallback(prev);
      }
    } else {
      releaseFallback(prev);
    }
  }
}

}  // namespace dxmt9::d3d9::pe
