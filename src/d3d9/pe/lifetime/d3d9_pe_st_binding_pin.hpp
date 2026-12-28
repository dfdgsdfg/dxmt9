#pragma once

// @formal-binding: domain=pe lean=Dxmt9Semantics.PeRecorderSemantics tla=formal/tla/pe/PeStBindingEpochPin.tla
//
// F-REC-1.8: ST Epoch-Pinned Child Binding Non-Volatile Plane (`PeStBindingEpochPin`).
//
// Caches one private internal reference (`DualComLifetime::acquirePrivate`) per
// recently bound hot PE child wrapper on single-threaded devices
// (`D3D9DeviceStImpl` / `Dxmt9InternalD3D9DeviceStTearOff`). Warm rebinds and
// borrowed-slot null unbinds execute inside Plane 1 (`.textnv`) with zero
// atomics, zero fences, and zero locks.
//
// Invariants:
//   1. `privRefs(o) == pinBit(o) + directSlotCount(o)` across all transitions.
//   2. Every live borrowed slot has `hdr->stPinEpoch != 0u`.
//   3. Eviction / drainAll ALWAYS clears `hdr->stPinEpoch = 0u` strictly BEFORE
//      invoking `releasePrivate`.
//   4. Wraparound at `kMaxEpoch` (`0x7FFFFFFFu`) remaps surviving stamps
//      `kMaxEpoch -> 2u`, `kMaxEpoch - 1u -> 1u`, and sets `currentEpoch_ = 3u`,
//      preserving exact `kWarmEpochs == 1u` eviction semantics.

#include "pe/lifetime/d3d9_pe_hot_child_header.hpp"
#include "dxmt9/assert.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace dxmt9::d3d9::pe {

enum class PeStBindingPinKind : std::uint8_t {
  Texture = 0u,
  VertexBuffer = 1u,
  IndexBuffer = 2u,
  VertexShader = 3u,
  PixelShader = 4u,
  VertexDecl = 5u,
};

struct PeStBindingPinEntry {
  PeStBindingPinKind kind = PeStBindingPinKind::Texture;
  void* comPtr = nullptr;
  PeHotChildHeader* hdr = nullptr;
};

class PeStBindingPinCache final {
public:
  static constexpr std::size_t kMaxPins = 4096u;
  static constexpr std::uint32_t kWarmEpochs = 1u;
  static constexpr std::uint32_t kMaxEpoch = 0x7FFFFFFFu;
  static constexpr std::uint32_t kKeepBit = 0x80000000u;

  static constexpr std::uint8_t kSingleVs = 1u << 0u;
  static constexpr std::uint8_t kSinglePs = 1u << 1u;
  static constexpr std::uint8_t kSingleIb = 1u << 2u;
  static constexpr std::uint8_t kSingleVdecl = 1u << 3u;

  struct EpochForTesting {
    std::uint32_t value = 1u;
  };

  PeStBindingPinCache() noexcept = default;
  explicit PeStBindingPinCache(EpochForTesting testingEpoch) noexcept
      : currentEpoch_(
            testingEpoch.value == 0u ? 1u : (testingEpoch.value & ~kKeepBit)) {}

  PeStBindingPinCache(const PeStBindingPinCache&) = delete;
  PeStBindingPinCache& operator=(const PeStBindingPinCache&) = delete;

  std::uint32_t borrowedTextureMask = 0u;
  std::uint16_t borrowedStreamMask = 0u;
  std::uint8_t borrowedSingleMask = 0u;

  // --- Plane 1 (.textnv, zero atomics) pure helpers ---

  [[nodiscard]] constexpr std::uint32_t currentEpoch() const noexcept { return currentEpoch_; }

  [[nodiscard]] constexpr bool isTextureBorrowed(std::size_t slot) const noexcept {
    return (borrowedTextureMask & (std::uint32_t{1u} << slot)) != 0u;
  }
  [[nodiscard]] constexpr bool isStreamBorrowed(std::size_t slot) const noexcept {
    return (borrowedStreamMask & static_cast<std::uint16_t>(1u << slot)) != 0u;
  }
  [[nodiscard]] constexpr bool isSingleBorrowed(std::uint8_t bit) const noexcept {
    return (borrowedSingleMask & bit) != 0u;
  }

  constexpr bool takeTextureBorrowed(std::size_t slot) noexcept {
    const std::uint32_t bit = std::uint32_t{1u} << slot;
    const bool was = (borrowedTextureMask & bit) != 0u;
    borrowedTextureMask &= ~bit;
    return was;
  }
  constexpr bool takeStreamBorrowed(std::size_t slot) noexcept {
    const auto bit = static_cast<std::uint16_t>(1u << slot);
    const bool was = (borrowedStreamMask & bit) != 0u;
    borrowedStreamMask &= static_cast<std::uint16_t>(~bit);
    return was;
  }
  constexpr bool takeSingleBorrowed(std::uint8_t bit) noexcept {
    const bool was = (borrowedSingleMask & bit) != 0u;
    borrowedSingleMask &= static_cast<std::uint8_t>(~bit);
    return was;
  }

  [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
  [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }
  [[nodiscard]] bool anyBorrowed() const noexcept {
    return borrowedTextureMask != 0u || borrowedStreamMask != 0u || borrowedSingleMask != 0u;
  }

  // --- Plane 2 (.text) pin management ---

  template <typename MarkLiveBorrowedFn, typename ReleasePrivateFn>
  bool pinIfNeeded(PeStBindingPinKind kind, void* comPtr, PeHotChildHeader* hdr,
                   MarkLiveBorrowedFn&& markLiveBorrowed,
                   ReleasePrivateFn&& releasePrivate) noexcept {
    if (!comPtr || !hdr) return false;
    if (hdr->stPinEpoch != 0u) {
      hdr->stPinEpoch = currentEpoch_;
      return true;
    }
    if (entries_.size() >= kMaxPins) {
      evictUnbound(markLiveBorrowed, releasePrivate);
      if (entries_.size() >= kMaxPins) {
        return false;
      }
    }
    try {
      entries_.push_back(PeStBindingPinEntry{kind, comPtr, hdr});
    } catch (...) {
      return false;
    }
    hdr->acquirePrivate();
    hdr->stPinEpoch = currentEpoch_;
    return true;
  }

  template <typename MarkLiveBorrowedFn, typename ReleasePrivateFn>
  void endEpoch(MarkLiveBorrowedFn&& markLiveBorrowed,
                ReleasePrivateFn&& releasePrivate) noexcept {
    if (entries_.empty()) {
      advanceEpochNoEntries();
      return;
    }
    const std::uint32_t closingEpoch = currentEpoch_;
    markLiveBorrowed([closingEpoch](PeHotChildHeader* hdr) noexcept {
      if (hdr) hdr->stPinEpoch = closingEpoch;
    });
    std::size_t writeIdx = 0u;
    for (std::size_t i = 0u; i < entries_.size(); ++i) {
      PeStBindingPinEntry entry = entries_[i];
      const std::uint32_t stamp = entry.hdr->stPinEpoch;
      DXMT9_ASSERT(stamp != 0u && stamp <= closingEpoch);
      if (closingEpoch - stamp > kWarmEpochs) {
        entry.hdr->stPinEpoch = 0u;
        releasePrivate(entry.kind, entry.comPtr, entry.hdr);
      } else {
        entries_[writeIdx++] = entry;
      }
    }
    entries_.resize(writeIdx);
    if (closingEpoch == kMaxEpoch) {
      for (auto& entry : entries_) {
        const std::uint32_t stamp = entry.hdr->stPinEpoch;
        if (stamp == kMaxEpoch) {
          entry.hdr->stPinEpoch = 2u;
        } else {
          DXMT9_ASSERT(stamp == kMaxEpoch - 1u);
          entry.hdr->stPinEpoch = 1u;
        }
      }
      currentEpoch_ = 3u;
    } else {
      currentEpoch_ = closingEpoch + 1u;
    }
  }

  template <typename MarkLiveBorrowedFn, typename ReleasePrivateFn>
  void evictUnbound(MarkLiveBorrowedFn&& markLiveBorrowed,
                    ReleasePrivateFn&& releasePrivate) noexcept {
    if (entries_.empty()) return;
    const std::uint32_t epoch = currentEpoch_;
    markLiveBorrowed([](PeHotChildHeader* hdr) noexcept {
      if (hdr) hdr->stPinEpoch |= kKeepBit;
    });
    std::size_t writeIdx = 0u;
    for (std::size_t i = 0u; i < entries_.size(); ++i) {
      PeStBindingPinEntry entry = entries_[i];
      if ((entry.hdr->stPinEpoch & kKeepBit) != 0u) {
        entry.hdr->stPinEpoch = epoch;
        entries_[writeIdx++] = entry;
      } else {
        entry.hdr->stPinEpoch = 0u;
        releasePrivate(entry.kind, entry.comPtr, entry.hdr);
      }
    }
    entries_.resize(writeIdx);
  }

  template <typename ReleasePrivateFn>
  void drainAll(ReleasePrivateFn&& releasePrivate) noexcept {
    DXMT9_ASSERT(!anyBorrowed());
    borrowedTextureMask = 0u;
    borrowedStreamMask = 0u;
    borrowedSingleMask = 0u;
    for (auto& entry : entries_) {
      entry.hdr->stPinEpoch = 0u;
      releasePrivate(entry.kind, entry.comPtr, entry.hdr);
    }
    entries_.clear();
  }

private:
  void advanceEpochNoEntries() noexcept {
    currentEpoch_ = (currentEpoch_ == kMaxEpoch) ? 3u : (currentEpoch_ + 1u);
  }

  std::uint32_t currentEpoch_ = 1u;
  std::vector<PeStBindingPinEntry> entries_{};
};

}  // namespace dxmt9::d3d9::pe
