#pragma once

// @formal-binding: domain=pe lean=Dxmt9Semantics.PeRecorderSemantics tla=formal/tla/pe/PeDualVtableDispatch.tla
//
// F-REC-1.6: Unified cache-line-aligned immutable-once COM vtable pointer registry
// shared by d3d9.dll and d3d8.dll. Once a slot is published nonzero, later
// publications preserve the first immutable vtable pointer (monotonicity).

#include "pe/abi/d3d9_pe_volatile_section.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace dxmt9::d3d9::pe {

template <typename KindEnum, std::size_t SlotCount>
struct alignas(64) PeVtableRegistry {
  static_assert(SlotCount * sizeof(std::atomic<const void*>) <= 64u,
                "PeVtableRegistry must fit within a single 64-byte cache line");

  std::array<std::atomic<const void*>, SlotCount> slots{};

  constexpr std::atomic<const void*>& slot(KindEnum kind) noexcept {
    return slots[static_cast<std::size_t>(kind)];
  }
  constexpr const std::atomic<const void*>& slot(KindEnum kind) const noexcept {
    return slots[static_cast<std::size_t>(kind)];
  }

  void publish(KindEnum kind, const void* comObj) noexcept {
    if (!comObj) return;
    publishImmutableOncePtr(slot(kind), *reinterpret_cast<const void* const*>(comObj));
  }

  [[nodiscard]] __attribute__((always_inline)) const void* load(KindEnum kind) const noexcept {
    return loadImmutableOncePtr(slot(kind));
  }
};

enum class PeD3d9VtableKind : std::uint8_t {
  Texture2D = 0,
  CubeTexture = 1,
  VolumeTexture = 2,
  VertexBuffer = 3,
  IndexBuffer = 4,
  VertexShader = 5,
  PixelShader = 6,
  VertexDecl = 7,
  Count = 8,
};

enum class PeD3d9ColdVtableKind : std::uint8_t {
  Surface = 0,
  Query = 1,
  Count = 2,
};

inline PeVtableRegistry<PeD3d9VtableKind, static_cast<std::size_t>(PeD3d9VtableKind::Count)>
    gPeD3d9VtableRegistry{};

inline PeVtableRegistry<PeD3d9ColdVtableKind, static_cast<std::size_t>(PeD3d9ColdVtableKind::Count)>
    gPeD3d9ColdVtableRegistry{};

}  // namespace dxmt9::d3d9::pe
