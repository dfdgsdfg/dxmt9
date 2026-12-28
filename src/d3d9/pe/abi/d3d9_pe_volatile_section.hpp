#pragma once

// @formal-binding: domain=pe lean=Dxmt9Semantics.PeRecorderSemantics

// PE Memory-Order & Effect Lattice helpers (proved in
// Dxmt9Semantics.PeRecorderSemantics):
//
//   Pure ⊑ RingPayload ⊑ ImmutableOnce ⊑ ReleasePublish ⊑ ConcurrentRmw
//
// Places verified Pure / RingPayload x86/x64 PE code into a dedicated executable
// `.textnv` section so `scripts/tools/stamp_volatile_metadata.py` can emit a sound
// PE `IMAGE_VOLATILE_METADATA` `VolatileInfoRangeTable` without risking unmarked
// plain-`mov` `std::atomic` / `__atomic_*` accesses in `.text`.
//
// Also provides `ImmutableOnce` helpers for link-time-immutable `.rdata`
// addresses (such as C++ COM vtable pointers): `loadImmutableOncePtr` lowers to a
// relaxed load (`ldr` on ARM64X instead of `ldar`), preserving compiler
// optimization boundaries while remaining sound for `⊥ -> c` monotonic slots.

#include <atomic>

#if defined(_WIN32) && defined(__clang__) && (defined(__i386__) || defined(__x86_64__))
#define DXMT9_PE_NON_VOLATILE_SECTION_BEGIN _Pragma("clang section text=\".textnv\"")
#define DXMT9_PE_NON_VOLATILE_SECTION_END _Pragma("clang section text=\"\"")
#define DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR __attribute__((section(".textnv")))
#else
#define DXMT9_PE_NON_VOLATILE_SECTION_BEGIN
#define DXMT9_PE_NON_VOLATILE_SECTION_END
#define DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR
#endif

// Effect Lattice section aliases (both satisfy `eff ⊑ RingPayload`).
#define DXMT9_PE_EFFECT_PURE_BEGIN DXMT9_PE_NON_VOLATILE_SECTION_BEGIN
#define DXMT9_PE_EFFECT_PURE_END DXMT9_PE_NON_VOLATILE_SECTION_END
#define DXMT9_PE_EFFECT_RING_PAYLOAD_BEGIN DXMT9_PE_NON_VOLATILE_SECTION_BEGIN
#define DXMT9_PE_EFFECT_RING_PAYLOAD_END DXMT9_PE_NON_VOLATILE_SECTION_END

namespace dxmt9::d3d9::pe {

// Publishes a non-null link-time-immutable address (e.g. `.rdata` COM vtable)
// into a monotonic `nullptr -> c` slot. Never use for mutable/heap pointers.
inline void publishImmutableOncePtr(std::atomic<const void*>& slot,
                                    const void* immutableAddr) noexcept {
  if (!immutableAddr) return;
  if (__builtin_expect(slot.load(std::memory_order_relaxed) == nullptr, 0)) {
    slot.store(immutableAddr, std::memory_order_release);
  }
}

// Loads a monotonic `nullptr -> c` link-time-immutable pointer without an
// `acquire` barrier (bound to `immutable_once_relaxed_load_sound`).
[[nodiscard]] inline __attribute__((always_inline)) const void* loadImmutableOncePtr(
    const std::atomic<const void*>& slot) noexcept {
  return slot.load(std::memory_order_relaxed);
}

}  // namespace dxmt9::d3d9::pe
