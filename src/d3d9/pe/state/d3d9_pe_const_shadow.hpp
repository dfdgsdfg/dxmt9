#pragma once

#include "pe/abi/d3d9_pe_transition_algebra.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"

#include "dxmt9/device_c.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>
#if defined(__SSE2__)
#include <emmintrin.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#endif

struct InlineConstByteStorage {
  std::uint8_t* inlinePtr_ = nullptr;
  std::size_t inlineCap_ = 0u;
  std::vector<std::uint8_t> overflow_{};
  std::size_t size_ = 0u;
  bool usingOverflow_ = false;

  InlineConstByteStorage() noexcept = default;
  InlineConstByteStorage(const InlineConstByteStorage& rhs) { copyFrom(rhs); }
  InlineConstByteStorage& operator=(const InlineConstByteStorage& rhs) {
    if (this != &rhs) copyFrom(rhs);
    return *this;
  }
  InlineConstByteStorage(InlineConstByteStorage&& rhs) noexcept { moveFrom(std::move(rhs)); }
  InlineConstByteStorage& operator=(InlineConstByteStorage&& rhs) noexcept {
    if (this != &rhs) moveFrom(std::move(rhs));
    return *this;
  }

  void bindInlineBuffer(std::uint8_t* ptr, std::size_t cap) noexcept {
    if (size_ > 0u && ptr != nullptr && size_ <= cap) {
      if (data() != ptr) {
        std::memcpy(ptr, data(), size_);
      }
      overflow_.clear();
      usingOverflow_ = false;
    } else if (size_ > 0u && !usingOverflow_ && inlinePtr_ != nullptr) {
      overflow_.assign(inlinePtr_, inlinePtr_ + size_);
      usingOverflow_ = true;
    }
    inlinePtr_ = ptr;
    inlineCap_ = cap;
  }

  std::uint8_t* data() noexcept {
    return (!usingOverflow_ && inlinePtr_ != nullptr) ? inlinePtr_ : overflow_.data();
  }
  const std::uint8_t* data() const noexcept {
    return (!usingOverflow_ && inlinePtr_ != nullptr) ? inlinePtr_ : overflow_.data();
  }
  std::size_t size() const noexcept { return size_; }
  std::size_t capacity() const noexcept {
    return (!usingOverflow_ && inlinePtr_ != nullptr) ? inlineCap_ : overflow_.capacity();
  }
  bool empty() const noexcept { return size_ == 0u; }
  std::uint8_t* begin() noexcept { return data(); }
  std::uint8_t* end() noexcept { return data() + size_; }
  const std::uint8_t* begin() const noexcept { return data(); }
  const std::uint8_t* end() const noexcept { return data() + size_; }
  void clear() noexcept {
    size_ = 0u;
    if (usingOverflow_) {
      overflow_.clear();
      usingOverflow_ = false;
    }
  }
  void reserve(std::size_t cap) {
    if (inlinePtr_ == nullptr || cap > inlineCap_) {
      overflow_.reserve(cap);
    }
  }
  void resize(std::size_t newSize, std::uint8_t fillValue = 0u) {
    if (!usingOverflow_ && inlinePtr_ != nullptr && newSize <= inlineCap_) {
      if (newSize > size_) {
        std::memset(inlinePtr_ + size_, fillValue, newSize - size_);
      }
      size_ = newSize;
      return;
    }
    if (!usingOverflow_) {
      overflow_.resize(newSize, fillValue);
      if (size_ > 0u && inlinePtr_ != nullptr) {
        std::memcpy(overflow_.data(), inlinePtr_, std::min(size_, newSize));
      }
      usingOverflow_ = true;
      size_ = newSize;
      return;
    }
    overflow_.resize(newSize, fillValue);
    size_ = newSize;
  }
  [[gnu::noinline]] bool resizeNoexcept(std::size_t newSize, std::uint8_t fillValue = 0u) noexcept {
    try {
      resize(newSize, fillValue);
      return true;
    } catch (...) {
      return false;
    }
  }
  void assign(std::size_t count, std::uint8_t value) {
    if (!usingOverflow_ && inlinePtr_ != nullptr && count <= inlineCap_) {
      if (count > 0u) {
        std::memset(inlinePtr_, value, count);
      }
      size_ = count;
      return;
    }
    overflow_.assign(count, value);
    usingOverflow_ = true;
    size_ = count;
  }
  bool operator==(const InlineConstByteStorage& rhs) const noexcept {
    return size_ == rhs.size_ && (size_ == 0u || std::memcmp(data(), rhs.data(), size_) == 0);
  }
  bool operator==(const std::vector<std::uint8_t>& rhs) const noexcept {
    return size_ == rhs.size() && (size_ == 0u || std::memcmp(data(), rhs.data(), size_) == 0);
  }
  std::uint8_t& operator[](std::size_t idx) noexcept { return data()[idx]; }
  const std::uint8_t& operator[](std::size_t idx) const noexcept { return data()[idx]; }

private:
  void copyFrom(const InlineConstByteStorage& rhs) {
    if (inlinePtr_ != nullptr && rhs.size_ <= inlineCap_) {
      if (rhs.size_ > 0u) {
        std::memcpy(inlinePtr_, rhs.data(), rhs.size_);
      }
      overflow_.clear();
      usingOverflow_ = false;
      size_ = rhs.size_;
      return;
    }
    if (rhs.size_ > 0u) {
      overflow_.assign(rhs.data(), rhs.data() + rhs.size_);
    } else {
      overflow_.clear();
    }
    usingOverflow_ = true;
    size_ = rhs.size_;
  }
  void moveFrom(InlineConstByteStorage&& rhs) noexcept {
    if (inlinePtr_ != nullptr && rhs.size_ <= inlineCap_) {
      if (rhs.size_ > 0u) {
        std::memcpy(inlinePtr_, rhs.data(), rhs.size_);
      }
      overflow_.clear();
      usingOverflow_ = false;
      size_ = rhs.size_;
      rhs.clear();
      return;
    }
    if (rhs.usingOverflow_) {
      overflow_ = std::move(rhs.overflow_);
      usingOverflow_ = true;
      size_ = rhs.size_;
      rhs.size_ = 0u;
      rhs.usingOverflow_ = false;
      return;
    }
    if (rhs.size_ > 0u) {
      try {
        overflow_.assign(rhs.data(), rhs.data() + rhs.size_);
        usingOverflow_ = true;
        size_ = rhs.size_;
      } catch (...) {
        size_ = 0u;
      }
    } else {
      overflow_.clear();
      usingOverflow_ = false;
      size_ = 0u;
    }
    rhs.clear();
  }
};

struct ConstShadow {
  static constexpr std::size_t kMaxRegisters = 256u;
  using DirtyWord = std::uintptr_t;
  static constexpr std::uint32_t kDirtyWordBits =
      static_cast<std::uint32_t>(sizeof(DirtyWord) * 8u);
  static constexpr std::uint32_t kDirtyWordShift = (kDirtyWordBits == 64u) ? 6u : 5u;
  static constexpr std::uint32_t kDirtyWordMask = kDirtyWordBits - 1u;
  static constexpr std::size_t kDirtyWordCount = kMaxRegisters / kDirtyWordBits;

  InlineConstByteStorage values{};
  std::array<DirtyWord, kDirtyWordCount> dirtyWords{};
  std::uint32_t dirtyStart = 0;
  std::uint32_t dirtyEnd = 0;

  bool isDirty(std::uint32_t reg) const noexcept {
    return reg < kMaxRegisters &&
           ((dirtyWords[reg >> kDirtyWordShift] >> (reg & kDirtyWordMask)) & DirtyWord{1}) != 0u;
  }
  void markDirtyUnchecked(std::uint32_t reg) noexcept {
    dirtyWords[reg >> kDirtyWordShift] |= (DirtyWord{1} << (reg & kDirtyWordMask));
  }
  void markDirty(std::uint32_t reg) noexcept {
    if (reg < kMaxRegisters) {
      markDirtyUnchecked(reg);
    }
  }
  void markDirtyRange(std::uint32_t start, std::uint32_t end) noexcept {
    const std::uint32_t clampedEnd =
        std::min<std::uint32_t>(end, static_cast<std::uint32_t>(kMaxRegisters));
    if (start >= clampedEnd) return;
    const std::uint32_t firstWord = start >> kDirtyWordShift;
    const std::uint32_t lastWord = (clampedEnd - 1u) >> kDirtyWordShift;
    for (std::uint32_t w = firstWord; w <= lastWord; ++w) {
      const std::uint32_t lo = (w == firstWord) ? (start & kDirtyWordMask) : 0u;
      const std::uint32_t hi =
          (w == lastWord) ? (((clampedEnd - 1u) & kDirtyWordMask) + 1u) : kDirtyWordBits;
      const DirtyWord mask = (hi == kDirtyWordBits)
                                 ? (~DirtyWord{0} << lo)
                                 : (((DirtyWord{1} << hi) - 1u) & (~DirtyWord{0} << lo));
      dirtyWords[w] |= mask;
    }
  }
  std::uint32_t countDirtyInRange(std::uint32_t start, std::uint32_t end) const noexcept {
    const std::uint32_t clampedEnd =
        std::min<std::uint32_t>(end, static_cast<std::uint32_t>(kMaxRegisters));
    if (start >= clampedEnd) return 0u;
    std::uint32_t count = 0u;
    const std::uint32_t firstWord = start >> kDirtyWordShift;
    const std::uint32_t lastWord = (clampedEnd - 1u) >> kDirtyWordShift;
    for (std::uint32_t w = firstWord; w <= lastWord; ++w) {
      const std::uint32_t lo = (w == firstWord) ? (start & kDirtyWordMask) : 0u;
      const std::uint32_t hi =
          (w == lastWord) ? (((clampedEnd - 1u) & kDirtyWordMask) + 1u) : kDirtyWordBits;
      const DirtyWord mask = (hi == kDirtyWordBits)
                                 ? (~DirtyWord{0} << lo)
                                 : (((DirtyWord{1} << hi) - 1u) & (~DirtyWord{0} << lo));
      count += static_cast<std::uint32_t>(std::popcount(dirtyWords[w] & mask));
    }
    return count;
  }

  // Returns true iff at least one dirty register exists in [0, limit), and
  // writes the tight [outStart, outEnd) bounding range strictly inside [0, limit).
  bool dirtyRangeBelow(std::uint32_t limit, std::uint32_t& outStart,
                       std::uint32_t& outEnd) const noexcept {
    if (dirtyEnd <= dirtyStart || limit == 0u) return false;
    const std::uint32_t capped =
        std::min<std::uint32_t>(limit, static_cast<std::uint32_t>(kMaxRegisters));
    if (dirtyStart >= capped) return false;
    if (dirtyEnd <= capped) {
      outStart = dirtyStart;
      outEnd = dirtyEnd;
      return true;
    }
    std::uint32_t first = capped;
    std::uint32_t last = 0u;
    const std::uint32_t lastWord = (capped - 1u) >> kDirtyWordShift;
    for (std::uint32_t w = 0u; w <= lastWord; ++w) {
      DirtyWord bits = dirtyWords[w];
      if (w == lastWord) {
        const std::uint32_t rem = ((capped - 1u) & kDirtyWordMask) + 1u;
        if (rem < kDirtyWordBits) {
          bits &= (DirtyWord{1} << rem) - 1u;
        }
      }
      if (bits == 0u) continue;
      if (first == capped) {
        first = (w << kDirtyWordShift) + static_cast<std::uint32_t>(std::countr_zero(bits));
      }
      last = (w << kDirtyWordShift) +
             (kDirtyWordBits - static_cast<std::uint32_t>(std::countl_zero(bits)));
    }
    if (first >= last) return false;
    outStart = first;
    outEnd = last;
    return true;
  }

  // Clear dirty bits in [start, end) without recomputing bounds; callers
  // clearing multiple banks must follow with one `recomputeDirtyBounds()`.
  bool clearDirtyBitsNoRecompute(std::uint32_t start, std::uint32_t end) noexcept {
    if (dirtyEnd <= dirtyStart) return false;
    const std::uint32_t clampedEnd =
        std::min<std::uint32_t>(end, static_cast<std::uint32_t>(kMaxRegisters));
    if (start >= clampedEnd) return false;
    if (start <= dirtyStart && clampedEnd >= dirtyEnd) {
      clear();
      return false;
    }
    const std::uint32_t firstWord = start >> kDirtyWordShift;
    const std::uint32_t lastWord = (clampedEnd - 1u) >> kDirtyWordShift;
    for (std::uint32_t w = firstWord; w <= lastWord; ++w) {
      const std::uint32_t lo = (w == firstWord) ? (start & kDirtyWordMask) : 0u;
      const std::uint32_t hi =
          (w == lastWord) ? (((clampedEnd - 1u) & kDirtyWordMask) + 1u) : kDirtyWordBits;
      const DirtyWord mask = (hi == kDirtyWordBits)
                                 ? (~DirtyWord{0} << lo)
                                 : (((DirtyWord{1} << hi) - 1u) & (~DirtyWord{0} << lo));
      dirtyWords[w] &= ~mask;
    }
    return true;
  }

  // Clear dirty bits in [start, end) while preserving all dirty bits outside
  // [start, end), and tighten [dirtyStart, dirtyEnd) to match remaining bits.
  void clearDirtyRange(std::uint32_t start, std::uint32_t end) noexcept {
    if (clearDirtyBitsNoRecompute(start, end)) {
      recomputeDirtyBounds();
    }
  }

  void recomputeDirtyBounds() noexcept {
    std::uint32_t first = static_cast<std::uint32_t>(kMaxRegisters);
    std::uint32_t last = 0u;
    for (std::uint32_t w = 0u; w < kDirtyWordCount; ++w) {
      const DirtyWord bits = dirtyWords[w];
      if (bits == 0u) continue;
      if (first == kMaxRegisters) {
        first = (w << kDirtyWordShift) + static_cast<std::uint32_t>(std::countr_zero(bits));
      }
      last = (w << kDirtyWordShift) +
             (kDirtyWordBits - static_cast<std::uint32_t>(std::countl_zero(bits)));
    }
    if (first < last) {
      dirtyStart = first;
      dirtyEnd = last;
    } else {
      dirtyStart = 0u;
      dirtyEnd = 0u;
    }
  }

  bool dirty() const noexcept { return dirtyEnd > dirtyStart; }
  void clear() noexcept {
    dirtyWords = {};
    dirtyStart = dirtyEnd = 0;
  }
  void reset() noexcept {
    values.clear();
    dirtyWords = {};
    dirtyStart = dirtyEnd = 0;
  }

  // Pre-allocate storage capacity (not size) to the caller-supplied
  // D3D9 register-file cap, without changing values.size() or dirty state.
  void reserveCapacity(std::size_t byteCap, std::size_t = 0u) { values.reserve(byteCap); }
};

// Single-scan dirty constant summary computed once per draw in
// `appendDrawRecordFast` and threaded directly into UMA staging, wide-run
// splitting, byte estimation, and `tryAppendDirectSparseDrawRecord`.
struct PeConstDirtySummary {
  struct Range {
    std::uint32_t start = 0u;
    std::uint32_t end = 0u;
    bool active = false;
  };
  std::array<Range, D9C_DRAW_PACKET_CONST_DELTA_COUNT> ranges{};
  std::uint8_t activeMask = 0u;

  bool anyActive() const noexcept { return activeMask != 0u; }
  void clearBank(std::uint32_t idx) noexcept {
    ranges[idx] = {};
    activeMask &= static_cast<std::uint8_t>(~(1u << idx));
  }
};

struct PeConstShadowBlock {
  static constexpr std::size_t kVsConstFInlineBytes = 256u * 16u;
  static constexpr std::size_t kVsConstIInlineBytes = 16u * 16u;
  static constexpr std::size_t kVsConstBInlineBytes = 16u * 4u;
  static constexpr std::size_t kPsConstFInlineBytes = 224u * 16u;
  static constexpr std::size_t kPsConstIInlineBytes = 16u * 16u;
  static constexpr std::size_t kPsConstBInlineBytes = 16u * 4u;

  ConstShadow vsConstF{};
  ConstShadow vsConstI{};
  ConstShadow vsConstB{};
  ConstShadow psConstF{};
  ConstShadow psConstI{};
  ConstShadow psConstB{};

  // Exact D3D9 register-file inline storage (8,320 B total vs former 24,576 B)
  // keeping alignof(D3D9DeviceImpl) == 8 across x64 and 32-bit x86.
  std::array<std::uint8_t, kVsConstFInlineBytes> vsConstFStorage_{};
  std::array<std::uint8_t, kPsConstFInlineBytes> psConstFStorage_{};
  std::array<std::uint8_t, kVsConstIInlineBytes> vsConstIStorage_{};
  std::array<std::uint8_t, kPsConstIInlineBytes> psConstIStorage_{};
  std::array<std::uint8_t, kVsConstBInlineBytes> vsConstBStorage_{};
  std::array<std::uint8_t, kPsConstBInlineBytes> psConstBStorage_{};

  void bindAllInlineStorage() noexcept {
    vsConstF.values.bindInlineBuffer(vsConstFStorage_.data(), vsConstFStorage_.size());
    vsConstI.values.bindInlineBuffer(vsConstIStorage_.data(), vsConstIStorage_.size());
    vsConstB.values.bindInlineBuffer(vsConstBStorage_.data(), vsConstBStorage_.size());
    psConstF.values.bindInlineBuffer(psConstFStorage_.data(), psConstFStorage_.size());
    psConstI.values.bindInlineBuffer(psConstIStorage_.data(), psConstIStorage_.size());
    psConstB.values.bindInlineBuffer(psConstBStorage_.data(), psConstBStorage_.size());
  }

  PeConstShadowBlock() noexcept { bindAllInlineStorage(); }
  PeConstShadowBlock(const PeConstShadowBlock& rhs) {
    bindAllInlineStorage();
    copyShadowsFrom(rhs);
  }
  PeConstShadowBlock& operator=(const PeConstShadowBlock& rhs) {
    if (this != &rhs) copyShadowsFrom(rhs);
    return *this;
  }
  PeConstShadowBlock(PeConstShadowBlock&& rhs) noexcept {
    bindAllInlineStorage();
    moveShadowsFrom(std::move(rhs));
  }
  PeConstShadowBlock& operator=(PeConstShadowBlock&& rhs) noexcept {
    if (this != &rhs) moveShadowsFrom(std::move(rhs));
    return *this;
  }

  void reset() {
    vsConstF.reset();
    vsConstI.reset();
    vsConstB.reset();
    psConstF.reset();
    psConstI.reset();
    psConstB.reset();
  }

  bool anyDirty() const noexcept {
    return vsConstF.dirty() || vsConstI.dirty() || vsConstB.dirty() || psConstF.dirty() ||
           psConstI.dirty() || psConstB.dirty();
  }

  bool anyDirtyForLimits(std::uint32_t vsFloatLimit, std::uint32_t psFloatLimit) const noexcept {
    std::uint32_t s = 0u;
    std::uint32_t e = 0u;
    return vsConstF.dirtyRangeBelow(vsFloatLimit, s, e) || vsConstI.dirty() || vsConstB.dirty() ||
           psConstF.dirtyRangeBelow(psFloatLimit, s, e) || psConstI.dirty() || psConstB.dirty();
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR static void scanDirtySummarySlot(PeConstDirtySummary& summary,
                                                                     std::uint32_t idx,
                                                                     const ConstShadow& s,
                                                                     std::uint32_t limit) noexcept {
    std::uint32_t st = 0u;
    std::uint32_t en = 0u;
    if (s.dirtyRangeBelow(limit, st, en)) {
      summary.ranges[idx] = {st, en, true};
      summary.activeMask |= static_cast<std::uint8_t>(1u << idx);
    }
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR PeConstDirtySummary
  computeDirtySummary(std::uint32_t vsFloatLimit, std::uint32_t psFloatLimit) const noexcept {
    PeConstDirtySummary summary{};
    scanDirtySummarySlot(summary, 0u, vsConstF, vsFloatLimit);
    if (__builtin_expect(vsConstI.dirty(), 0)) scanDirtySummarySlot(summary, 1u, vsConstI, 16u);
    if (__builtin_expect(vsConstB.dirty(), 0)) scanDirtySummarySlot(summary, 2u, vsConstB, 16u);
    scanDirtySummarySlot(summary, 3u, psConstF, psFloatLimit);
    if (__builtin_expect(psConstI.dirty(), 0)) scanDirtySummarySlot(summary, 4u, psConstI, 16u);
    if (__builtin_expect(psConstB.dirty(), 0)) scanDirtySummarySlot(summary, 5u, psConstB, 16u);
    return summary;
  }

private:
  void copyShadowsFrom(const PeConstShadowBlock& rhs) {
    vsConstF = rhs.vsConstF;
    vsConstI = rhs.vsConstI;
    vsConstB = rhs.vsConstB;
    psConstF = rhs.psConstF;
    psConstI = rhs.psConstI;
    psConstB = rhs.psConstB;
  }
  void moveShadowsFrom(PeConstShadowBlock&& rhs) noexcept {
    vsConstF = std::move(rhs.vsConstF);
    vsConstI = std::move(rhs.vsConstI);
    vsConstB = std::move(rhs.vsConstB);
    psConstF = std::move(rhs.psConstF);
    psConstI = std::move(rhs.psConstI);
    psConstB = std::move(rhs.psConstB);
  }
};

// R-CORE-REC-7.43: empty flush dispatch is observable only through the
// decimated flush-scope diagnostic. Keep that policy as a pure predicate so
// the production sequence and its native exhaustive test share the same
// decision table.
constexpr bool peConstFlushDispatchRequired(bool observeEmpty, bool dirty) noexcept {
  return observeEmpty || dirty;
}

// R-CORE-REC-7.43: visit the six constant shadows in wire/API order. The
// callback is only entered for dirty shadows unless the caller is observing
// empty flushes; the caller-owned failure predicate stops at the first failed
// dispatch. Dirtiness is checked immediately before each callback, so a
// callback-side mutation is visible to the later families.
template <typename Flush, typename Failure>
auto dispatchPeConstFlushes(PeConstShadowBlock& shadows, bool observeEmpty, Flush&& flush,
                            Failure&& failed) -> decltype(flush(shadows.vsConstF, std::size_t{})) {
  using Result = decltype(flush(shadows.vsConstF, std::size_t{}));
  const auto dispatch = [&](ConstShadow& shadow, std::size_t family) -> Result {
    if (!peConstFlushDispatchRequired(observeEmpty, shadow.dirty())) {
      return Result{};
    }
    return flush(shadow, family);
  };

  Result result = dispatch(shadows.vsConstF, 0u);
  if (failed(result)) return result;
  result = dispatch(shadows.vsConstI, 1u);
  if (failed(result)) return result;
  result = dispatch(shadows.vsConstB, 2u);
  if (failed(result)) return result;
  result = dispatch(shadows.psConstF, 3u);
  if (failed(result)) return result;
  result = dispatch(shadows.psConstI, 4u);
  if (failed(result)) return result;
  return dispatch(shadows.psConstB, 5u);
}

// Wrapper-owned state-block constant snapshot.  `trackedElems` fixes the
// register set at EndStateBlock; Capture refreshes bytes for those registers
// only and never grows the set.  Values are byte-shaped so all six D3D9
// constant kinds share one fixed-capacity, allocation-free adapter.
struct StateBlockConstShadow {
  static constexpr std::size_t kMaxBytes = 4096u;
  static constexpr std::size_t kMaxElems = 256u;
  std::array<std::uint8_t, kMaxBytes> values{};
  std::array<std::uint8_t, kMaxElems> trackedElems{};
  std::uint32_t valueSize = 0u;
  std::uint32_t trackedSize = 0u;

  void reserveCapacity(std::size_t, std::size_t) noexcept {}

  void clear() noexcept {
    valueSize = 0u;
    trackedSize = 0u;
    values.fill(0u);
    trackedElems.fill(0u);
  }

  bool empty() const noexcept {
    return std::none_of(trackedElems.begin(), trackedElems.begin() + trackedSize,
                        [](std::uint8_t value) { return value != 0u; });
  }

  std::size_t size() const noexcept { return valueSize; }

  bool contains(std::uint32_t reg) const noexcept {
    return reg < trackedSize && trackedElems[reg] != 0u;
  }

  void record(std::uint32_t start, std::uint32_t count, const void* data, std::size_t elemSize) {
    if (count == 0u) {
      return;
    }
    const std::size_t end = static_cast<std::size_t>(start) + count;
    const std::size_t byteEnd = end * elemSize;
    if (byteEnd > kMaxBytes || end > kMaxElems) return;
    valueSize = std::max<std::uint32_t>(valueSize, static_cast<std::uint32_t>(byteEnd));
    trackedSize = std::max<std::uint32_t>(trackedSize, static_cast<std::uint32_t>(end));
    const auto byteCount = static_cast<std::size_t>(count) * elemSize;
    std::memcpy(values.data() + static_cast<std::size_t>(start) * elemSize, data, byteCount);
    std::fill(trackedElems.begin() + start, trackedElems.begin() + end, std::uint8_t{1});
  }

  void captureFullFile(const ConstShadow& live, std::uint32_t maxCount,
                       std::size_t elemSize) noexcept {
    const std::uint32_t count =
        std::min<std::uint32_t>(maxCount, static_cast<std::uint32_t>(kMaxElems));
    const std::size_t totalBytes = static_cast<std::size_t>(count) * elemSize;
    if (count == 0u || totalBytes > kMaxBytes) return;
    valueSize = static_cast<std::uint32_t>(totalBytes);
    trackedSize = count;
    std::fill(trackedElems.begin(), trackedElems.begin() + count, std::uint8_t{1});
    const std::size_t copyBytes = std::min(live.values.size(), totalBytes);
    if (copyBytes != 0u) {
      std::memcpy(values.data(), live.values.data(), copyBytes);
    }
    if (copyBytes < totalBytes) {
      std::memset(values.data() + copyBytes, 0, totalBytes - copyBytes);
    }
  }

  void refreshFrom(const ConstShadow& live, std::size_t elemSize) {
    for (std::size_t reg = 0; reg < trackedSize; ++reg) {
      if (trackedElems[reg] == 0u) {
        continue;
      }
      const std::size_t offset = reg * elemSize;
      if (valueSize < offset + elemSize) {
        valueSize = static_cast<std::uint32_t>(offset + elemSize);
      }
      if (live.values.size() >= offset + elemSize) {
        std::memcpy(values.data() + offset, live.values.data() + offset, elemSize);
      } else {
        std::memset(values.data() + offset, 0, elemSize);
      }
    }
  }

  template <typename Fn>
  bool forEachRange(std::size_t elemSize, Fn&& fn) const {
    std::size_t begin = 0u;
    while (begin < trackedSize) {
      while (begin < trackedSize && trackedElems[begin] == 0u) {
        ++begin;
      }
      if (begin == trackedSize) {
        break;
      }
      std::size_t end = begin + 1u;
      while (end < trackedSize && trackedElems[end] != 0u) {
        ++end;
      }
      if (!fn(static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(end - begin),
              values.data() + begin * elemSize)) {
        return false;
      }
      begin = end;
    }
    return true;
  }
};

struct PeStateBlockConstRecorded {
  StateBlockConstShadow vsConstF{};
  StateBlockConstShadow vsConstI{};
  StateBlockConstShadow vsConstB{};
  StateBlockConstShadow psConstF{};
  StateBlockConstShadow psConstI{};
  StateBlockConstShadow psConstB{};

  void clearForBegin() noexcept {
    vsConstF.clear();
    vsConstI.clear();
    vsConstB.clear();
    psConstF.clear();
    psConstI.clear();
    psConstB.clear();
  }
};

enum class ConstShadowTransitionMode : std::uint8_t {
  Observe,
  Apply,
};

struct ConstShadowTransitionResult {
  // Aggregate model permissions, not changed-byte counters. In particular
  // an absent zero register permits materialization without becoming dirty.
  bool valid = true;
  bool writeLive = false;
  bool writePending = false;
  bool writeRecorded = false;

  bool writesLive() const noexcept { return writeLive; }
  bool writesPending() const noexcept { return writePending; }
  bool writesRecorded() const noexcept { return writeRecorded; }
};

inline bool constShadowTransitionElemEquals(const ConstShadow& shadow, std::size_t offset,
                                            bool liveContains, const std::uint8_t* source,
                                            std::size_t elemSize) noexcept {
  if (liveContains) {
    return std::memcmp(shadow.values.data() + offset, source, elemSize) == 0;
  }
  for (std::size_t i = 0; i < elemSize; ++i) {
    if (source[i] != 0u) return false;
  }
  return true;
}

// The six normal PE constant setters use only 4-byte BOOL or 16-byte float /
// integer registers.  Keep this Live/Apply reducer separate from the checked
// reference reducer below: the fixed-width path has no aggregate transition
// result to construct, and its fixed-word operations are explicit so a release PE
// build does not leave an external memcmp/memcpy call in the per-register
// loop. StateWritePlan remains the sole authority for the transition policy.
// Project the actual Live/Apply byte-write effect, not its unused aggregate
// permissions. A table change that makes this effect depend on old extent or
// pending membership must fail compilation rather than silently drift.
inline constexpr bool kConstShadowLiveWritesChangedValue = []() consteval {
  constexpr bool changed = dxmt9::d3d9::pe::planRecorderStateWrite(
                               dxmt9::d3d9::pe::StateWriteFacts{
                                   .phase = dxmt9::d3d9::pe::RecorderPhase::Live,
                                   .origin = dxmt9::d3d9::pe::WriteOrigin::ExplicitSet,
                                   .liveContains = true,
                                   .liveEquals = false,
                                   .pendingContains = false,
                               })
                               .writePending();
  for (const bool contains : {false, true}) {
    for (const bool equals : {false, true}) {
      for (const bool pending : {false, true}) {
        const auto plan = dxmt9::d3d9::pe::planRecorderStateWrite(dxmt9::d3d9::pe::StateWriteFacts{
            .phase = dxmt9::d3d9::pe::RecorderPhase::Live,
            .origin = dxmt9::d3d9::pe::WriteOrigin::ExplicitSet,
            .liveContains = contains,
            .liveEquals = equals,
            .pendingContains = pending,
        });
        if (!plan.valid() || (plan.writePending() && !equals) != (changed && !equals)) {
          throw "constant Live/Apply effect no longer projects to equality";
        }
      }
    }
  }
  return changed;
}();

inline std::uint32_t constShadowFixedLoadWord(const std::uint8_t* source) noexcept {
  std::uint32_t value = 0u;
  __builtin_memcpy(&value, source, sizeof(value));
  return value;
}

inline void constShadowFixedStoreWord(std::uint8_t* destination, std::uint32_t value) noexcept {
  __builtin_memcpy(destination, &value, sizeof(value));
}

inline std::uint64_t constShadowFixedLoadQword(const std::uint8_t* source) noexcept {
  std::uint64_t value = 0u;
  __builtin_memcpy(&value, source, sizeof(value));
  return value;
}

template <std::size_t ElemSize>
inline bool constShadowFixedElemEquals(const std::uint8_t* destination,
                                       const std::uint8_t* source) noexcept {
  static_assert(ElemSize == 4u || ElemSize == 16u);
  if constexpr (ElemSize == 4u) {
    return constShadowFixedLoadWord(destination) == constShadowFixedLoadWord(source);
  } else {
#if defined(__SSE2__)
    const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(destination));
    const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source));
    return _mm_movemask_epi8(_mm_cmpeq_epi32(a, b)) == 0xffff;
#elif defined(__ARM_NEON)
    const uint32x4_t a = vld1q_u32(reinterpret_cast<const std::uint32_t*>(destination));
    const uint32x4_t b = vld1q_u32(reinterpret_cast<const std::uint32_t*>(source));
    return vmaxvq_u32(veorq_u32(a, b)) == 0u;
#else
    const auto difference =
        (constShadowFixedLoadQword(destination) ^ constShadowFixedLoadQword(source)) |
        (constShadowFixedLoadQword(destination + 8u) ^ constShadowFixedLoadQword(source + 8u));
    return difference == 0u;
#endif
  }
}

template <std::size_t ElemSize>
inline void constShadowFixedElemCopy(std::uint8_t* destination,
                                     const std::uint8_t* source) noexcept {
  static_assert(ElemSize == 4u || ElemSize == 16u);
  if constexpr (ElemSize == 4u) {
    constShadowFixedStoreWord(destination, constShadowFixedLoadWord(source));
  } else {
#if defined(__SSE2__)
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(destination), v);
#elif defined(__ARM_NEON)
    const uint32x4_t v = vld1q_u32(reinterpret_cast<const std::uint32_t*>(source));
    vst1q_u32(reinterpret_cast<std::uint32_t*>(destination), v);
#else
    // Setter input and the private Live shadow are separate ranges.
    // Preserve all bits and unaligned access while exposing one bounded
    // transfer to the target compiler; exact self-alias skips this copy.
    __builtin_memcpy(destination, source, ElemSize);
#endif
  }
}

// Call-local validation authority, not persistent shadow or wire storage.
// Only the checked visitor can issue a nonempty range. Keep the payload and
// extent together so a consumer cannot substitute independently checked data.
template <std::size_t ElemSize>
class ValidatedConstWrite {
  static_assert(ElemSize == 4u || ElemSize == 16u);

public:
  ValidatedConstWrite(const ValidatedConstWrite&) = delete;
  ValidatedConstWrite& operator=(const ValidatedConstWrite&) = delete;

  template <std::uint32_t MaxRegisters, typename Visit, typename Empty, typename Invalid>
  // This visitor replaces the inlined public validator. Outlining it would
  // materialize its three call-local closures at every public setter.
  static
      __attribute__((always_inline)) decltype(auto) withCheckedRange(std::uint32_t start,
                                                                     std::uint32_t count,
                                                                     const void* data,
                                                                     Visit&& visit, Empty&& empty,
                                                                     Invalid&& invalid) {
    static_assert(MaxRegisters <= 0xffffffffull / ElemSize);
    if (count == 0u) return std::forward<Empty>(empty)();
    if (!data) return std::forward<Invalid>(invalid)();
    if (start > MaxRegisters || count > MaxRegisters - start) {
      return std::forward<Invalid>(invalid)();
    }
    const ValidatedConstWrite write(start, start + count, data);
    return std::forward<Visit>(visit)(write);
  }

  __attribute__((always_inline)) void applyLive(ConstShadow& shadow) const noexcept {
    applyNonEmpty(shadow, start_, end_, data_);
  }

private:
  ValidatedConstWrite(std::uint32_t start, std::uint32_t end, const void* data) noexcept
      : start_(start), end_(end), data_(data) {}

  static __attribute__((always_inline)) void applyNonEmpty(ConstShadow& shadow, std::uint32_t start,
                                                           std::uint32_t end,
                                                           const void* data) noexcept;

  const std::uint32_t start_;
  const std::uint32_t end_;
  const void* const data_;
};

template <std::size_t ElemSize>
inline __attribute__((always_inline)) void ValidatedConstWrite<ElemSize>::applyNonEmpty(
    ConstShadow& shadow, std::uint32_t start, std::uint32_t end, const void* data) noexcept {
  const std::uint32_t count = end - start;
  const std::size_t needed = static_cast<std::size_t>(end) * ElemSize;
  if (__builtin_expect(shadow.values.size() < needed, 0)) {
    if (!shadow.values.usingOverflow_ && shadow.values.inlinePtr_ != nullptr &&
        needed <= shadow.values.inlineCap_) {
      std::memset(shadow.values.inlinePtr_ + shadow.values.size_, 0, needed - shadow.values.size_);
      shadow.values.size_ = needed;
    } else if (!shadow.values.resizeNoexcept(needed)) {
      return;
    }
  }

  // Storage is stable after materialization: the loop neither grows
  // storage nor calls out. Keep these borrows local to this one write.
  auto* dst = shadow.values.data() + static_cast<std::size_t>(start) * ElemSize;
  const auto* src = static_cast<const std::uint8_t*>(data);
  std::uint32_t firstChanged = count;
  std::uint32_t lastChanged = 0u;
  const bool inBitmapRange = end <= ConstShadow::kMaxRegisters;
  if constexpr (kConstShadowLiveWritesChangedValue) {
    for (std::uint32_t i = 0u; i < count; ++i, dst += ElemSize, src += ElemSize) {
      if constexpr (ElemSize == 16u) {
#if defined(__SSE2__)
        const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
        const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst));
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(a, b)) == 0xffff) continue;
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), b);
#elif defined(__ARM_NEON)
        const uint32x4_t b = vld1q_u32(reinterpret_cast<const std::uint32_t*>(src));
        const uint32x4_t a = vld1q_u32(reinterpret_cast<const std::uint32_t*>(dst));
        if (vmaxvq_u32(veorq_u32(a, b)) == 0u) continue;
        vst1q_u32(reinterpret_cast<std::uint32_t*>(dst), b);
#else
        if (constShadowFixedElemEquals<16u>(dst, src)) continue;
        constShadowFixedElemCopy<16u>(dst, src);
#endif
      } else {
        const std::uint32_t sv = constShadowFixedLoadWord(src);
        if (constShadowFixedLoadWord(dst) == sv) continue;
        constShadowFixedStoreWord(dst, sv);
      }
      if (__builtin_expect(inBitmapRange, 1)) {
        shadow.markDirtyUnchecked(start + i);
      } else {
        shadow.markDirty(start + i);
      }
      if (firstChanged == count) firstChanged = i;
      lastChanged = i + 1u;
    }
  }

  // count is outside the visited index range, so it also represents the
  // unchanged case without a second per-loop reduction flag.
  if (firstChanged == count) return;
  const std::uint32_t changedStart = start + firstChanged;
  const std::uint32_t changedEnd = start + lastChanged;
  if (!shadow.dirty()) {
    shadow.dirtyStart = changedStart;
    shadow.dirtyEnd = changedEnd;
  } else {
    shadow.dirtyStart = std::min(shadow.dirtyStart, changedStart);
    shadow.dirtyEnd = std::max(shadow.dirtyEnd, changedEnd);
  }
}

// Portable non-volatile status returned by `.textnv` constant fast setters.
enum class ConstWriteNvStatus : std::uint8_t {
  Ok = 0u,
  InvalidCall = 1u,
};

template <std::size_t ElemSize, std::uint32_t MaxRegisters>
[[gnu::noinline]] DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR inline ConstWriteNvStatus
applyConstShadowLiveNonVolatile(ConstShadow& live, std::uint32_t start, std::uint32_t count,
                                const void* data) noexcept {
  return ValidatedConstWrite<ElemSize>::template withCheckedRange<MaxRegisters>(
      start, count, data,
      [&](const auto& write) __attribute__((always_inline)) noexcept -> ConstWriteNvStatus {
        write.applyLive(live);
        return ConstWriteNvStatus::Ok;
      },
      []() noexcept -> ConstWriteNvStatus { return ConstWriteNvStatus::Ok; },
      []() noexcept -> ConstWriteNvStatus { return ConstWriteNvStatus::InvalidCall; });
}

// Checked generic/native entry retains its original null/empty/overflow
// behavior. Public setters can reuse their stricter register-cap admission.
template <std::size_t ElemSize>
inline void applyConstShadowLiveFixedWidth(ConstShadow& shadow, std::uint32_t start,
                                           std::uint32_t count, const void* data) {
  ValidatedConstWrite<ElemSize>::template withCheckedRange<0xffffffffu / ElemSize>(
      start, count, data, [&](const auto& write) { write.applyLive(shadow); }, [] {}, [] {});
}

// Reduce and, in Apply mode, commit one constant-setter transition. Observe
// mode is used by state-block recording: it evaluates the same model facts
// without touching the live shadow. Apply mode materializes the requested
// extent first (resize is allocation-free after PeConstShadowBlock's bounded
// warm reservation), then copies only differing QueueDelta elements while
// reducing. This generic helper may allocate for an unreserved test shadow;
// keep the former touch helper's exception contract, not an implicit terminate.
inline ConstShadowTransitionResult reduceConstShadowTransitionUnobserved(
    ConstShadow& shadow, dxmt9::d3d9::pe::RecorderPhase phase, ConstShadowTransitionMode mode,
    std::uint32_t start, std::uint32_t count, const void* data, std::size_t elemSize) {
  ConstShadowTransitionResult result{};
  if (count == 0u) return result;
  if (!data || elemSize == 0u) {
    result.valid = false;
    return result;
  }
  if (mode == ConstShadowTransitionMode::Apply && phase != dxmt9::d3d9::pe::RecorderPhase::Live) {
    result.valid = false;
    return result;
  }

  const auto* source = static_cast<const std::uint8_t*>(data);
  const std::uint64_t end64 = static_cast<std::uint64_t>(start) + count;
  if (end64 > 0xffffffffull || elemSize > 0xffffffffull / end64) {
    result.valid = false;
    return result;
  }
  const std::uint64_t needed64 = end64 * elemSize;
  const std::size_t oldValueSize = shadow.values.size();
  const std::size_t needed = static_cast<std::size_t>(needed64);
  if (mode == ConstShadowTransitionMode::Apply) {
    if (shadow.values.size() < needed) shadow.values.resize(needed);
  }

  bool changed = false;
  std::uint32_t firstChanged = count;
  std::uint32_t lastChanged = 0u;
  for (std::uint32_t i = 0u; i < count; ++i) {
    const std::uint32_t reg = start + i;
    const std::size_t offset = static_cast<std::size_t>(reg) * elemSize;
    const bool liveContains = oldValueSize >= offset + elemSize;
    // One comparison serves both the old wrapper's permission decision
    // and touch's byte update. An absent zero register requests extent
    // materialization through the model, but matches resize's zero fill
    // and must not gain a pending dirty bit.
    const bool equals = constShadowTransitionElemEquals(
        shadow, offset, mode == ConstShadowTransitionMode::Apply || liveContains,
        source + static_cast<std::size_t>(i) * elemSize, elemSize);
    const auto plan = dxmt9::d3d9::pe::planRecorderStateWrite(dxmt9::d3d9::pe::StateWriteFacts{
        .phase = phase,
        .origin = dxmt9::d3d9::pe::WriteOrigin::ExplicitSet,
        .liveContains = liveContains,
        .liveEquals = equals,
        .pendingContains = shadow.isDirty(reg),
    });
    result.valid = result.valid && plan.valid();
    result.writeLive = result.writeLive || plan.writeLive();
    result.writePending = result.writePending || plan.writePending();
    result.writeRecorded = result.writeRecorded || plan.writeRecorded();

    if (mode != ConstShadowTransitionMode::Apply || !plan.writePending() || equals) {
      continue;
    }
    const auto* element = source + static_cast<std::size_t>(i) * elemSize;
    std::memcpy(shadow.values.data() + offset, element, elemSize);
    shadow.markDirty(reg);
    changed = true;
    firstChanged = std::min(firstChanged, i);
    lastChanged = i + 1u;
  }

  if (mode == ConstShadowTransitionMode::Apply && changed) {
    const std::uint32_t changedStart = start + firstChanged;
    const std::uint32_t changedEnd = start + lastChanged;
    if (!shadow.dirty()) {
      shadow.dirtyStart = changedStart;
      shadow.dirtyEnd = changedEnd;
    } else {
      shadow.dirtyStart = std::min(shadow.dirtyStart, changedStart);
      shadow.dirtyEnd = std::max(shadow.dirtyEnd, changedEnd);
    }
  }
  return result;
}

inline ConstShadowTransitionResult reduceConstShadowTransition(
    ConstShadow& shadow, dxmt9::d3d9::pe::RecorderPhase phase, ConstShadowTransitionMode mode,
    std::uint32_t start, std::uint32_t count, const void* data, std::size_t elemSize) {
  return reduceConstShadowTransitionUnobserved(shadow, phase, mode, start, count, data, elemSize);
}

inline void touchConstShadow(ConstShadow& shadow, std::uint32_t start, std::uint32_t count,
                             const void* data, std::size_t elemSize) {
  (void)reduceConstShadowTransition(shadow, dxmt9::d3d9::pe::RecorderPhase::Live,
                                    ConstShadowTransitionMode::Apply, start, count, data, elemSize);
}

// R-BACK-2.52(b),(d) (inline const-delta fold): consume `shadow`'s
// merged dirty range directly into a draw packet's inline const-delta
// section header plus the caller-owned trailing payload buffer, instead of
// emitting a standalone D9C_COMMAND_RECORD_SET_*_CONST_* record. This MUST
// produce EXACTLY the same [dirtyStart, dirtyEnd) merged range and the same
// per-register `elemSize` that flushConstShadow would have emitted as one
// record —
// that equivalence is what makes the fold path's server-side effective
// state match the standalone-record wire (R-BACK-2.52(d)).
//
// On success (returns true): if `shadow` was clean, `section` is left fully
// zeroed (valid=0) and `payloadBytesInOut` is untouched — nothing to fold.
// If `shadow` was dirty, `section` is populated with the merged range,
// `count * elemSize` bytes are copied from `shadow.values` into `payload`
// starting at the current `payloadBytesInOut` offset, `payloadBytesInOut`
// is advanced by that many bytes, and `shadow` is cleared (dirty range
// reset) exactly like a successful flushConstShadow.
//
// On failure (returns false): `section` is left at valid=0 and `shadow` is
// left UNTOUCHED (still dirty) so the caller can fall back to the
// standalone flushConstShadow for this shadow instead of silently dropping
// the pending bytes. Failure happens when the merged range fails
// d9c_draw_packet_const_delta_section_range_valid for `kind` (should be
// unreachable in production — the Set* fast paths already bound ranges to
// the D3D9 register-file limit before touchConstShadow runs) or when the
// payload wouldn't fit in the caller-supplied `payloadCapacity` (defensive;
// callers size their scratch buffer to the sum of every section's
// register-file cap, so this should also be unreachable).
