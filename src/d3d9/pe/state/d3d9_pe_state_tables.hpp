#pragma once

#include "pe/state/d3d9_pe_const_shadow.hpp"
#include "pe/abi/d3d9_pe_transition_algebra.hpp"
#include "dxmt9/device_c.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

class D3D9DeviceImpl;

template <typename Public, typename Raw, typename Wire>
class D3D9PeValidatedObject;

// D3D9 constant mirrors. This header is compiled natively (no windows.h /
// d3d9.h) so the sparse-state producer and its differential test can run
// without Wine, so the values are inlined from the D3D9 SDK headers rather
// than included. Verified against wine/include/d3d9types.h and d3d9.h;
// core_constants.hpp's XFORM_WORLD_BASE block sets the precedent for
// mirroring the D3DTS_WORLDMATRIX range this way.
static constexpr std::uint32_t kD3dTsView = 2u;         // D3DTS_VIEW
static constexpr std::uint32_t kD3dTsProjection = 3u;   // D3DTS_PROJECTION
static constexpr std::uint32_t kD3dTsTexture0 = 16u;    // D3DTS_TEXTURE0
static constexpr std::uint32_t kD3dTsTexture7 = 23u;    // D3DTS_TEXTURE7
static constexpr std::uint32_t kD3dTsWorld = 256u;      // D3DTS_WORLDMATRIX(0)
static constexpr std::uint32_t kD3dDmapSampler = 256u;  // D3DDMAPSAMPLER
static constexpr std::uint32_t kD3dVertexTextureSampler0 = kD3dDmapSampler + 1u;
static constexpr std::uint32_t kD3dVertexTextureSampler3 = kD3dDmapSampler + 4u;

static constexpr std::uint32_t kPeRenderStateSlots = 256;
static constexpr std::uint32_t kPeTextureStageSlots = 8;
static constexpr std::uint32_t kPeTextureStageStateSlots = 64;
static constexpr std::uint32_t kPeFragmentSamplerSlots = 16;
static constexpr std::uint32_t kPeVertexTextureSamplerSlots = 4;
static constexpr std::uint32_t kPeTextureSlots =
    kPeFragmentSamplerSlots + kPeVertexTextureSamplerSlots;
static constexpr std::uint32_t kPeSamplerSlots = kPeTextureSlots;
// D3DSAMP_* ordinals occupy 1..13. Keep the PE-side identity-mapped shadow
// compact while preserving all public sampler-state slots.
static constexpr std::uint32_t kPeSamplerStateSlots = 16;
static constexpr std::uint32_t kPeTransformTextureSlots = 8;
static constexpr std::uint32_t kPeTransformWorldSlots = 256;
static constexpr std::uint32_t kPeTransformTextureBaseSlot = 2;
static constexpr std::uint32_t kPeTransformWorldBaseSlot =
    kPeTransformTextureBaseSlot + kPeTransformTextureSlots;
static constexpr std::uint32_t kPeTransformSlots =
    kPeTransformWorldBaseSlot + kPeTransformWorldSlots;

template <std::size_t Slots>
class FixedStateTable {
public:
  using Word =
      std::conditional_t<(Slots <= 16u), std::uint16_t,
                         std::conditional_t<(Slots <= 32u), std::uint32_t, std::uintptr_t>>;
  static constexpr std::size_t kWordBits = sizeof(Word) * 8u;
  static constexpr std::size_t kWordShift =
      (kWordBits == 16u) ? 4u : ((kWordBits == 32u) ? 5u : 6u);
  static constexpr std::size_t kWordMask = kWordBits - 1u;
  static constexpr std::size_t kWordCount = (Slots + kWordBits - 1u) / kWordBits;

  static constexpr bool valid(std::uint32_t slot) noexcept { return slot < Slots; }
  static constexpr Word bit(std::uint32_t slot) noexcept {
    return static_cast<Word>(Word{1} << (slot & kWordMask));
  }
  static constexpr std::size_t word(std::uint32_t slot) noexcept { return slot >> kWordShift; }
  bool contains(std::uint32_t slot) const noexcept {
    return valid(slot) && (occupied[word(slot)] & bit(slot)) != 0u;
  }
  bool empty() const noexcept { return count == 0; }
  std::uint32_t size() const noexcept { return count; }
  bool get(std::uint32_t slot, std::uint32_t& value) const noexcept {
    if (!contains(slot)) {
      return false;
    }
    value = values[slot];
    return true;
  }
  void set(std::uint32_t slot, std::uint32_t value) noexcept {
    if (!valid(slot)) {
      return;
    }
    const auto w = word(slot);
    const auto b = bit(slot);
    if ((occupied[w] & b) == 0u) {
      occupied[w] = static_cast<Word>(occupied[w] | b);
      ++count;
    }
    values[slot] = value;
  }
  void erase(std::uint32_t slot) noexcept {
    if (!contains(slot)) {
      return;
    }
    occupied[word(slot)] = static_cast<Word>(occupied[word(slot)] & ~bit(slot));
    --count;
  }
  void clear() noexcept {
    if (count == 0u) {
      return;
    }
    occupied = {};
    count = 0;
  }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    for (std::size_t w = 0; w < occupied.size(); ++w) {
      Word bits = occupied[w];
      while (bits != 0u) {
        const auto b = static_cast<std::uint32_t>(std::countr_zero(bits));
        const auto slot = static_cast<std::uint32_t>(w * kWordBits + b);
        if (slot < Slots) {
          fn(slot, values[slot]);
        }
        bits = static_cast<Word>(bits & static_cast<Word>(bits - 1u));
      }
    }
  }
  bool popFirst(std::uint32_t& slot, std::uint32_t& value) noexcept {
    for (std::size_t w = 0; w < occupied.size(); ++w) {
      const Word bits = occupied[w];
      if (bits == 0u) {
        continue;
      }
      const auto b = static_cast<std::uint32_t>(std::countr_zero(bits));
      slot = static_cast<std::uint32_t>(w * kWordBits + b);
      value = values[slot];
      occupied[w] = static_cast<Word>(occupied[w] & ~bit(slot));
      --count;
      return true;
    }
    return false;
  }

private:
  std::array<std::uint32_t, Slots> values{};
  std::array<Word, kWordCount> occupied{};
  std::uint32_t count = 0;
  template <std::size_t>
  friend struct SplitFixedStateTable;
  template <std::size_t, std::size_t>
  friend struct SplitFixedStateMatrix;
};

template <std::size_t Rows, std::size_t Slots>
struct FixedStateMatrix {
  static_assert(Rows <= 32u, "FixedStateMatrix nonEmptyRowMask requires Rows <= 32");
  std::array<FixedStateTable<Slots>, Rows> rows{};
  std::uint32_t nonEmptyRowMask = 0u;
  std::uint32_t count = 0;

  static constexpr bool valid(std::uint32_t row, std::uint32_t slot) noexcept {
    return row < Rows && slot < Slots;
  }
  bool contains(std::uint32_t row, std::uint32_t slot) const noexcept {
    return valid(row, slot) && rows[row].contains(slot);
  }
  bool empty() const noexcept { return count == 0; }
  std::uint32_t size() const noexcept { return count; }
  bool get(std::uint32_t row, std::uint32_t slot, std::uint32_t& value) const noexcept {
    return valid(row, slot) && rows[row].get(slot, value);
  }
  void set(std::uint32_t row, std::uint32_t slot, std::uint32_t value) noexcept {
    if (!valid(row, slot)) {
      return;
    }
    if (!rows[row].contains(slot)) {
      ++count;
    }
    rows[row].set(slot, value);
    nonEmptyRowMask |= (std::uint32_t{1} << row);
  }
  void erase(std::uint32_t row, std::uint32_t slot) noexcept {
    if (!contains(row, slot)) {
      return;
    }
    rows[row].erase(slot);
    --count;
    if (rows[row].empty()) {
      nonEmptyRowMask &= ~(std::uint32_t{1} << row);
    }
  }
  void clear() noexcept {
    if (count == 0u) {
      return;
    }
    std::uint32_t mask = nonEmptyRowMask;
    while (mask != 0u) {
      const auto row = static_cast<std::uint32_t>(std::countr_zero(mask));
      rows[row].clear();
      mask &= mask - 1u;
    }
    nonEmptyRowMask = 0u;
    count = 0;
  }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    std::uint32_t mask = nonEmptyRowMask;
    while (mask != 0u) {
      const auto row = static_cast<std::uint32_t>(std::countr_zero(mask));
      rows[row].forEach([&](std::uint32_t slot, std::uint32_t value) { fn(row, slot, value); });
      mask &= mask - 1u;
    }
  }
  bool popFirst(std::uint32_t& row, std::uint32_t& slot, std::uint32_t& value) noexcept {
    while (nonEmptyRowMask != 0u) {
      const auto r = static_cast<std::uint32_t>(std::countr_zero(nonEmptyRowMask));
      if (rows[r].popFirst(slot, value)) {
        row = r;
        --count;
        if (rows[r].empty()) {
          nonEmptyRowMask &= ~(std::uint32_t{1} << r);
        }
        return true;
      }
      nonEmptyRowMask &= ~(std::uint32_t{1} << r);
    }
    return false;
  }

  template <std::size_t, std::size_t>
  friend struct SplitFixedStateMatrix;
};

struct FixedTransformTable {
  std::array<D9CMatrix, kPeTransformSlots> values{};
  std::array<std::uint64_t, (kPeTransformSlots + 63u) / 64u> occupied{};
  std::uint32_t count = 0;

  static constexpr bool validSlot(std::uint32_t slot) noexcept { return slot < kPeTransformSlots; }
  static constexpr std::uint64_t bit(std::uint32_t slot) noexcept { return 1ull << (slot & 63u); }
  static constexpr std::size_t word(std::uint32_t slot) noexcept { return slot >> 6; }
  static bool slotForState(std::uint32_t state, std::uint32_t& slot) noexcept {
    if (state == kD3dTsView) {
      slot = 0;
      return true;
    }
    if (state == kD3dTsProjection) {
      slot = 1;
      return true;
    }
    if (state >= kD3dTsTexture0 && state <= kD3dTsTexture7) {
      slot = kPeTransformTextureBaseSlot + (state - kD3dTsTexture0);
      return true;
    }
    if (state >= kD3dTsWorld && state < kD3dTsWorld + kPeTransformWorldSlots) {
      slot = kPeTransformWorldBaseSlot + (state - kD3dTsWorld);
      return true;
    }
    return false;
  }
  static std::uint32_t stateForSlot(std::uint32_t slot) noexcept {
    if (slot == 0) {
      return kD3dTsView;
    }
    if (slot == 1) {
      return kD3dTsProjection;
    }
    if (slot < kPeTransformWorldBaseSlot) {
      return kD3dTsTexture0 + (slot - kPeTransformTextureBaseSlot);
    }
    return kD3dTsWorld + (slot - kPeTransformWorldBaseSlot);
  }
  bool containsSlot(std::uint32_t slot) const noexcept {
    return validSlot(slot) && (occupied[word(slot)] & bit(slot)) != 0;
  }
  bool contains(std::uint32_t state) const noexcept {
    std::uint32_t slot = 0;
    return slotForState(state, slot) && containsSlot(slot);
  }
  bool empty() const noexcept { return count == 0; }
  std::uint32_t size() const noexcept { return count; }
  bool get(std::uint32_t state, D9CMatrix& value) const noexcept {
    std::uint32_t slot = 0;
    if (!slotForState(state, slot) || !containsSlot(slot)) {
      return false;
    }
    value = values[slot];
    return true;
  }
  void set(std::uint32_t state, const D9CMatrix& value) noexcept {
    std::uint32_t slot = 0;
    if (!slotForState(state, slot)) {
      return;
    }
    const auto w = word(slot);
    const auto b = bit(slot);
    if ((occupied[w] & b) == 0) {
      occupied[w] |= b;
      ++count;
    }
    values[slot] = value;
  }
  void erase(std::uint32_t state) noexcept {
    std::uint32_t slot = 0;
    if (!slotForState(state, slot) || !containsSlot(slot)) {
      return;
    }
    occupied[word(slot)] &= ~bit(slot);
    --count;
  }
  void clear() noexcept {
    if (count == 0u) {
      return;
    }
    occupied = {};
    count = 0;
  }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    for (std::size_t w = 0; w < occupied.size(); ++w) {
      std::uint64_t bits = occupied[w];
      while (bits != 0) {
        const auto b = static_cast<std::uint32_t>(std::countr_zero(bits));
        const auto slot = static_cast<std::uint32_t>(w * 64u + b);
        if (slot < kPeTransformSlots) {
          fn(stateForSlot(slot), values[slot]);
        }
        bits &= bits - 1u;
      }
    }
  }
  bool popFirst(std::uint32_t& state, D9CMatrix& value) noexcept {
    for (std::size_t w = 0; w < occupied.size(); ++w) {
      std::uint64_t bits = occupied[w];
      if (bits == 0) {
        continue;
      }
      const auto b = static_cast<std::uint32_t>(std::countr_zero(bits));
      const auto slot = static_cast<std::uint32_t>(w * 64u + b);
      state = stateForSlot(slot);
      value = values[slot];
      occupied[w] &= ~bit(slot);
      --count;
      return true;
    }
    return false;
  }
};

// Unified live+pending storage backed by a single value array so PeHotStateShadow
// never stores duplicate 21+ KB state copies while live & pending remain independent
// occupancy domains.
enum class SplitStateFastSetStatus : std::uint8_t {
  Unchanged,
  Applied,
  NeedBarrier,
};

template <std::size_t Slots>
struct SplitFixedStateTable {
  using Word = typename FixedStateTable<Slots>::Word;
  static constexpr std::size_t kWordBits = FixedStateTable<Slots>::kWordBits;
  static constexpr std::size_t kWordCount = FixedStateTable<Slots>::kWordCount;

  FixedStateTable<Slots> live{};
  std::array<Word, kWordCount> pendingOccupied{};
  std::uint32_t pendingCount = 0u;

  static constexpr bool valid(std::uint32_t slot) noexcept { return slot < Slots; }
  static constexpr Word bit(std::uint32_t slot) noexcept {
    return FixedStateTable<Slots>::bit(slot);
  }
  static constexpr std::size_t word(std::uint32_t slot) noexcept {
    return FixedStateTable<Slots>::word(slot);
  }
  SplitStateFastSetStatus trySetLiveAndPending(std::uint32_t slot, std::uint32_t value,
                                               std::uint32_t maxPending) noexcept {
    if (__builtin_expect(!valid(slot), 0)) return SplitStateFastSetStatus::Unchanged;
    const auto w = word(slot);
    const auto b = bit(slot);
    const bool livePresent = (live.occupied[w] & b) != 0u;
    if (livePresent && live.values[slot] == value) {
      return SplitStateFastSetStatus::Unchanged;
    }
    const bool pendingPresent = (pendingOccupied[w] & b) != 0u;
    if (__builtin_expect(!pendingPresent && pendingCount >= maxPending, 0)) {
      return SplitStateFastSetStatus::NeedBarrier;
    }
    if (!livePresent) {
      live.occupied[w] = static_cast<Word>(live.occupied[w] | b);
      ++live.count;
    }
    if (!pendingPresent) {
      pendingOccupied[w] = static_cast<Word>(pendingOccupied[w] | b);
      ++pendingCount;
    }
    live.values[slot] = value;
    return SplitStateFastSetStatus::Applied;
  }
  bool pendingContains(std::uint32_t slot) const noexcept {
    return valid(slot) && (pendingOccupied[word(slot)] & bit(slot)) != 0u;
  }
  bool pendingEmpty() const noexcept { return pendingCount == 0u; }
  std::uint32_t pendingSize() const noexcept { return pendingCount; }
  bool pendingGet(std::uint32_t slot, std::uint32_t& value) const noexcept {
    if (!pendingContains(slot)) return false;
    value = live.values[slot];
    return true;
  }
  void pendingSet(std::uint32_t slot, std::uint32_t value) noexcept {
    if (!valid(slot)) return;
    const auto w = word(slot);
    const auto b = bit(slot);
    if ((pendingOccupied[w] & b) == 0u) {
      pendingOccupied[w] = static_cast<Word>(pendingOccupied[w] | b);
      ++pendingCount;
    }
    live.values[slot] = value;
  }
  void setBoth(std::uint32_t slot, std::uint32_t value) noexcept {
    if (!valid(slot)) return;
    const auto w = word(slot);
    const auto b = bit(slot);
    if ((live.occupied[w] & b) == 0u) {
      live.occupied[w] = static_cast<Word>(live.occupied[w] | b);
      ++live.count;
    }
    if ((pendingOccupied[w] & b) == 0u) {
      pendingOccupied[w] = static_cast<Word>(pendingOccupied[w] | b);
      ++pendingCount;
    }
    live.values[slot] = value;
  }
  void pendingErase(std::uint32_t slot) noexcept {
    if (!pendingContains(slot)) return;
    pendingOccupied[word(slot)] = static_cast<Word>(pendingOccupied[word(slot)] & ~bit(slot));
    --pendingCount;
  }
  void clearPending() noexcept {
    if (pendingCount == 0u) return;
    pendingOccupied = {};
    pendingCount = 0u;
  }
  template <typename Fn>
  void pendingForEach(Fn&& fn) const {
    for (std::size_t w = 0; w < pendingOccupied.size(); ++w) {
      Word bits = pendingOccupied[w];
      while (bits != 0u) {
        const auto b = static_cast<std::uint32_t>(std::countr_zero(bits));
        const auto slot = static_cast<std::uint32_t>(w * kWordBits + b);
        if (slot < Slots) {
          fn(slot, live.values[slot]);
        }
        bits = static_cast<Word>(bits & static_cast<Word>(bits - 1u));
      }
    }
  }
};

template <std::size_t Rows, std::size_t Slots>
struct SplitFixedStateMatrix {
  static_assert(Rows <= 32u, "SplitFixedStateMatrix pendingNonEmptyRowMask requires Rows <= 32");
  using Word = typename FixedStateTable<Slots>::Word;
  static constexpr std::size_t kWordBits = FixedStateTable<Slots>::kWordBits;
  static constexpr std::size_t kRowWords = FixedStateTable<Slots>::kWordCount;

  FixedStateMatrix<Rows, Slots> live{};
  std::array<std::array<Word, kRowWords>, Rows> pendingOccupied{};
  std::uint32_t pendingNonEmptyRowMask = 0u;
  std::uint32_t pendingCount = 0u;

  static constexpr bool valid(std::uint32_t row, std::uint32_t slot) noexcept {
    return row < Rows && slot < Slots;
  }
  static constexpr Word bit(std::uint32_t slot) noexcept {
    return FixedStateTable<Slots>::bit(slot);
  }
  static constexpr std::size_t word(std::uint32_t slot) noexcept {
    return FixedStateTable<Slots>::word(slot);
  }
  SplitStateFastSetStatus trySetLiveAndPending(std::uint32_t row, std::uint32_t slot,
                                               std::uint32_t value,
                                               std::uint32_t maxPending) noexcept {
    if (__builtin_expect(!valid(row, slot), 0)) return SplitStateFastSetStatus::Unchanged;
    const auto w = word(slot);
    const auto b = bit(slot);
    auto& liveRow = live.rows[row];
    const bool livePresent = (liveRow.occupied[w] & b) != 0u;
    if (livePresent && liveRow.values[slot] == value) {
      return SplitStateFastSetStatus::Unchanged;
    }
    const bool pendingPresent = (pendingOccupied[row][w] & b) != 0u;
    if (__builtin_expect(!pendingPresent && pendingCount >= maxPending, 0)) {
      return SplitStateFastSetStatus::NeedBarrier;
    }
    const auto rowBit = std::uint32_t{1} << row;
    if (!livePresent) {
      liveRow.occupied[w] = static_cast<Word>(liveRow.occupied[w] | b);
      ++liveRow.count;
      ++live.count;
      live.nonEmptyRowMask |= rowBit;
    }
    if (!pendingPresent) {
      pendingOccupied[row][w] = static_cast<Word>(pendingOccupied[row][w] | b);
      ++pendingCount;
      pendingNonEmptyRowMask |= rowBit;
    }
    liveRow.values[slot] = value;
    return SplitStateFastSetStatus::Applied;
  }
  bool pendingContains(std::uint32_t row, std::uint32_t slot) const noexcept {
    return valid(row, slot) && (pendingOccupied[row][word(slot)] & bit(slot)) != 0u;
  }
  bool pendingEmpty() const noexcept { return pendingCount == 0u; }
  std::uint32_t pendingSize() const noexcept { return pendingCount; }
  bool pendingGet(std::uint32_t row, std::uint32_t slot, std::uint32_t& value) const noexcept {
    if (!pendingContains(row, slot)) return false;
    value = live.rows[row].values[slot];
    return true;
  }
  void pendingSet(std::uint32_t row, std::uint32_t slot, std::uint32_t value) noexcept {
    if (!valid(row, slot)) return;
    const auto w = word(slot);
    const auto b = bit(slot);
    if ((pendingOccupied[row][w] & b) == 0u) {
      pendingOccupied[row][w] = static_cast<Word>(pendingOccupied[row][w] | b);
      ++pendingCount;
      pendingNonEmptyRowMask |= (std::uint32_t{1} << row);
    }
    live.rows[row].values[slot] = value;
  }
  void setBoth(std::uint32_t row, std::uint32_t slot, std::uint32_t value) noexcept {
    if (!valid(row, slot)) return;
    const auto w = word(slot);
    const auto b = bit(slot);
    auto& liveRow = live.rows[row];
    if ((liveRow.occupied[w] & b) == 0u) {
      liveRow.occupied[w] = static_cast<Word>(liveRow.occupied[w] | b);
      ++liveRow.count;
      ++live.count;
      live.nonEmptyRowMask |= (std::uint32_t{1} << row);
    }
    if ((pendingOccupied[row][w] & b) == 0u) {
      pendingOccupied[row][w] = static_cast<Word>(pendingOccupied[row][w] | b);
      ++pendingCount;
      pendingNonEmptyRowMask |= (std::uint32_t{1} << row);
    }
    liveRow.values[slot] = value;
  }
  void pendingErase(std::uint32_t row, std::uint32_t slot) noexcept {
    if (!pendingContains(row, slot)) return;
    pendingOccupied[row][word(slot)] =
        static_cast<Word>(pendingOccupied[row][word(slot)] & ~bit(slot));
    --pendingCount;
    bool any = false;
    for (const auto mask : pendingOccupied[row]) {
      if (mask != 0u) {
        any = true;
        break;
      }
    }
    if (!any) {
      pendingNonEmptyRowMask &= ~(std::uint32_t{1} << row);
    }
  }
  void clearPending() noexcept {
    if (pendingCount == 0u) return;
    std::uint32_t mask = pendingNonEmptyRowMask;
    while (mask != 0u) {
      const auto row = static_cast<std::uint32_t>(std::countr_zero(mask));
      pendingOccupied[row] = {};
      mask &= mask - 1u;
    }
    pendingNonEmptyRowMask = 0u;
    pendingCount = 0u;
  }
  template <typename Fn>
  void pendingForEach(Fn&& fn) const {
    std::uint32_t mask = pendingNonEmptyRowMask;
    while (mask != 0u) {
      const auto row = static_cast<std::uint32_t>(std::countr_zero(mask));
      for (std::size_t w = 0; w < kRowWords; ++w) {
        Word bits = pendingOccupied[row][w];
        while (bits != 0u) {
          const auto b = static_cast<std::uint32_t>(std::countr_zero(bits));
          const auto slot = static_cast<std::uint32_t>(w * kWordBits + b);
          if (slot < Slots) {
            fn(row, slot, live.rows[row].values[slot]);
          }
          bits = static_cast<Word>(bits & static_cast<Word>(bits - 1u));
        }
      }
      mask &= mask - 1u;
    }
  }
};

struct SplitFixedTransformTable {
  FixedTransformTable live{};
  std::array<std::uint64_t, (kPeTransformSlots + 63u) / 64u> pendingOccupied{};
  std::uint32_t pendingCount = 0u;

  static constexpr bool validSlot(std::uint32_t slot) noexcept {
    return FixedTransformTable::validSlot(slot);
  }
  static constexpr std::uint64_t bit(std::uint32_t slot) noexcept {
    return FixedTransformTable::bit(slot);
  }
  static constexpr std::size_t word(std::uint32_t slot) noexcept {
    return FixedTransformTable::word(slot);
  }
  bool pendingContainsSlot(std::uint32_t slot) const noexcept {
    return validSlot(slot) && (pendingOccupied[word(slot)] & bit(slot)) != 0u;
  }
  bool pendingContains(std::uint32_t state) const noexcept {
    std::uint32_t slot = 0;
    return FixedTransformTable::slotForState(state, slot) && pendingContainsSlot(slot);
  }
  bool pendingEmpty() const noexcept { return pendingCount == 0u; }
  std::uint32_t pendingSize() const noexcept { return pendingCount; }
  bool pendingGet(std::uint32_t state, D9CMatrix& value) const noexcept {
    std::uint32_t slot = 0;
    if (!FixedTransformTable::slotForState(state, slot) || !pendingContainsSlot(slot)) {
      return false;
    }
    value = live.values[slot];
    return true;
  }
  void pendingSet(std::uint32_t state, const D9CMatrix& value) noexcept {
    std::uint32_t slot = 0;
    if (!FixedTransformTable::slotForState(state, slot)) return;
    const auto w = word(slot);
    const auto b = bit(slot);
    if ((pendingOccupied[w] & b) == 0u) {
      pendingOccupied[w] |= b;
      ++pendingCount;
    }
    live.values[slot] = value;
  }
  void setBoth(std::uint32_t state, const D9CMatrix& value) noexcept {
    std::uint32_t slot = 0;
    if (!FixedTransformTable::slotForState(state, slot)) return;
    const auto w = word(slot);
    const auto b = bit(slot);
    if ((live.occupied[w] & b) == 0u) {
      live.occupied[w] |= b;
      ++live.count;
    }
    if ((pendingOccupied[w] & b) == 0u) {
      pendingOccupied[w] |= b;
      ++pendingCount;
    }
    live.values[slot] = value;
  }
  void pendingErase(std::uint32_t state) noexcept {
    std::uint32_t slot = 0;
    if (!FixedTransformTable::slotForState(state, slot) || !pendingContainsSlot(slot)) {
      return;
    }
    pendingOccupied[word(slot)] &= ~bit(slot);
    --pendingCount;
  }
  void clearPending() noexcept {
    if (pendingCount == 0u) return;
    pendingOccupied = {};
    pendingCount = 0u;
  }
  template <typename Fn>
  void pendingForEach(Fn&& fn) const {
    for (std::size_t w = 0; w < pendingOccupied.size(); ++w) {
      std::uint64_t bits = pendingOccupied[w];
      while (bits != 0u) {
        const auto b = static_cast<std::uint32_t>(std::countr_zero(bits));
        const auto slot = static_cast<std::uint32_t>(w * 64u + b);
        if (slot < kPeTransformSlots) {
          fn(FixedTransformTable::stateForSlot(slot), live.values[slot]);
        }
        bits &= bits - 1u;
      }
    }
  }
};

// A state-block candidate is deliberately value-only and fixed-size.  Pointer
// members below are non-owning observations; the PE owner takes/releases the
// corresponding COM reference at the recording boundary.  Keeping ownership
// out of this native-buildable header is what lets the category truth table
// exercise the same candidate without windows.h or a COM ABI.
template <typename T, std::size_t Slots>
class FixedTrackedState {
public:
  using value_type = T;

  bool contains(std::size_t slot) const noexcept {
    return slot < Slots && (occupied[slot >> 6u] & (1ull << (slot & 63u))) != 0u;
  }
  bool get(std::size_t slot, T& value) const noexcept {
    if (!contains(slot)) return false;
    value = values[slot];
    return true;
  }
  void set(std::size_t slot, const T& value) noexcept {
    if (slot >= Slots) return;
    const auto word = slot >> 6u;
    const auto bit = 1ull << (slot & 63u);
    if ((occupied[word] & bit) == 0u) {
      occupied[word] |= bit;
      ++count;
    }
    values[slot] = value;
  }
  void erase(std::size_t slot) noexcept {
    if (!contains(slot)) return;
    occupied[slot >> 6u] &= ~(1ull << (slot & 63u));
    --count;
  }
  void clear() noexcept {
    occupied = {};
    count = 0u;
  }
  std::uint32_t size() const noexcept { return count; }
  bool empty() const noexcept { return count == 0u; }
  template <typename Fn>
  void forEach(Fn&& fn) const {
    for (std::size_t word = 0; word < occupied.size(); ++word) {
      auto bits = occupied[word];
      while (bits != 0u) {
        const auto bit = static_cast<std::size_t>(std::countr_zero(bits));
        const auto slot = word * 64u + bit;
        if (slot < Slots) fn(slot, values[slot]);
        bits &= bits - 1u;
      }
    }
  }

private:
  std::array<T, Slots> values{};
  std::array<std::uint64_t, (Slots + 63u) / 64u> occupied{};
  std::uint32_t count = 0u;
};
