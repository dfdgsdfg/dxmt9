#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dxmt9::uniform {

inline constexpr std::uint32_t kVsConstBankCount = 8u;
inline constexpr std::uint32_t kVsConstBankRegs = 32u;
// Direct MTL4ArgumentTable vertex buffer slots for the 11-bank direct VS float
// layout: Bank 0 (c0..c31) is split into 4x8-reg (128 B) sub-banks on slots
// {21, 2, 4, 29}, isolating per-draw matrices (c0..c7) from per-frame constants
// (c8..c31), while banks 4..10 (c32..c255, 32 regs each) occupy slots 22..28.
// (slot 0 = VsConsts/vsIntConsts, slot 1 = stream0, slot 3 = FfpVs,
//  slot 5 = DrawVolatile, slots 6..20 = stream1..15, slot 30 = argbuf).
inline constexpr std::uint32_t kVsConstBankDirectBaseSlot = 21u;
inline constexpr std::uint32_t kVsDirectBankCount = 11u;
inline constexpr std::uint32_t kVsDirectSubBankCount = 4u;
inline constexpr std::uint32_t kVsDirectSubBankRegs = 8u;
inline constexpr std::array<std::uint32_t, kVsDirectBankCount> kVsDirectBankMetalSlots{
    21u, 2u, 4u, 29u, 22u, 23u, 24u, 25u, 26u, 27u, 28u};
inline constexpr std::size_t kVsConstBankMaxBytes =
    static_cast<std::size_t>(kVsConstBankRegs) * 16u;

[[nodiscard]] constexpr std::uint32_t vsDirectBankForReg(std::uint32_t reg) noexcept {
  return (reg < 32u) ? (reg >> 3u) : (3u + (reg >> 5u));
}

[[nodiscard]] constexpr std::uint32_t vsDirectBankStartReg(std::uint32_t bank) noexcept {
  return (bank < kVsDirectSubBankCount) ? (bank * kVsDirectSubBankRegs)
                                        : ((bank - 3u) * kVsConstBankRegs);
}

[[nodiscard]] constexpr std::uint32_t vsDirectBankRegCount(std::uint32_t bank) noexcept {
  return (bank < kVsDirectSubBankCount) ? kVsDirectSubBankRegs : kVsConstBankRegs;
}

[[nodiscard]] constexpr std::size_t vsDirectBankMaxBytes(std::uint32_t bank) noexcept {
  return static_cast<std::size_t>(vsDirectBankRegCount(bank)) * 16u;
}

[[nodiscard]] constexpr std::uint32_t vsDirectBankLocalOffset(std::uint32_t reg) noexcept {
  return (reg < 32u) ? (reg & 7u) : (reg & 31u);
}

[[nodiscard]] constexpr std::uint32_t vsDirectBankMetalSlot(std::uint32_t bank) noexcept {
  return bank < kVsDirectBankCount ? kVsDirectBankMetalSlots[bank] : kVsConstBankDirectBaseSlot;
}

[[nodiscard]] constexpr std::uint32_t extractVsDirectBankMask(
    const std::array<std::uint64_t, 4>& mask, std::uint32_t bank) noexcept {
  if (bank >= kVsDirectBankCount) return 0u;
  if (bank < kVsDirectSubBankCount) {
    return static_cast<std::uint32_t>((mask[0] >> (bank * kVsDirectSubBankRegs)) & 0xffu);
  }
  const std::uint32_t coarse = bank - 3u;
  const std::uint64_t word = mask[coarse >> 1u];
  return static_cast<std::uint32_t>(word >> ((coarse & 1u) * 32u));
}

constexpr void clearVsDirectBankMaskPrefix(std::array<std::uint64_t, 4>& mask, std::uint32_t bank,
                                           std::uint32_t floatCount) noexcept {
  if (bank >= kVsDirectBankCount || floatCount == 0u) return;
  if (bank < kVsDirectSubBankCount) {
    const std::uint32_t clamped =
        floatCount >= kVsDirectSubBankRegs ? kVsDirectSubBankRegs : floatCount;
    const std::uint64_t localClear =
        (clamped == kVsDirectSubBankRegs) ? 0xffull : ((1ull << clamped) - 1ull);
    mask[0] &= ~(localClear << (bank * kVsDirectSubBankRegs));
    return;
  }
  const std::uint32_t coarse = bank - 3u;
  const std::uint32_t clamped = floatCount >= kVsConstBankRegs ? kVsConstBankRegs : floatCount;
  const std::uint64_t localClear =
      (clamped == kVsConstBankRegs) ? 0xffffffffull : ((1ull << clamped) - 1ull);
  mask[coarse >> 1u] &= ~(localClear << ((coarse & 1u) * 32u));
}

[[nodiscard]] constexpr std::uint32_t vsDirectBankFullMask(std::uint32_t bank) noexcept {
  return (bank < kVsDirectSubBankCount) ? 0xffu : 0xffffffffu;
}

inline constexpr std::uint32_t kPsConstBankCount = 7u;
inline constexpr std::uint32_t kPsConstBankRegs = 32u;
// Direct MTL4ArgumentTable fragment buffer slots 6..12 for the 7x32 PS float banks
// (slot 0 = PsConsts/psIntConsts, slot 3 = FfpPs, slot 4 = SamplerLodBias, slot 5 = FsVolatile).
inline constexpr std::uint32_t kPsConstBankDirectBaseSlot = 6u;
inline constexpr std::size_t kPsConstBankMaxBytes =
    static_cast<std::size_t>(kPsConstBankRegs) * 16u;

struct VsBankUploadDecision {
  bool useDummy = true;
  bool needUpload = false;
  std::uint32_t floatCount = 0u;
  std::size_t uploadBytes = 0u;
};

[[nodiscard]] constexpr std::uint32_t extractVsBankMask(const std::array<std::uint64_t, 4>& mask,
                                                        std::uint32_t bank) noexcept {
  if (bank >= kVsConstBankCount) return 0u;
  const std::uint64_t word = mask[bank >> 1u];
  return static_cast<std::uint32_t>(word >> ((bank & 1u) * 32u));
}

constexpr void setVsBankMaskBit(std::array<std::uint64_t, 4>& mask, std::uint32_t reg) noexcept {
  if (reg >= kVsConstBankCount * kVsConstBankRegs) return;
  mask[reg >> 6u] |= (1ull << (reg & 63u));
}

constexpr void clearVsBankMaskPrefix(std::array<std::uint64_t, 4>& mask, std::uint32_t bank,
                                     std::uint32_t floatCount) noexcept {
  if (bank >= kVsConstBankCount || floatCount == 0u) return;
  const std::uint32_t clamped = floatCount >= kVsConstBankRegs ? kVsConstBankRegs : floatCount;
  const std::uint64_t localClear =
      (clamped == kVsConstBankRegs) ? 0xffffffffull : ((1ull << clamped) - 1ull);
  const std::uint64_t wordClear = localClear << ((bank & 1u) * 32u);
  mask[bank >> 1u] &= ~wordClear;
}

[[nodiscard]] constexpr VsBankUploadDecision decideVsBankUpload(
    std::uint32_t bankUsedMask, std::uint32_t bankStaleMask, bool indexedOrUnknown,
    bool bankEverWritten, bool sliceValidInEpoch, std::size_t uploadedBytes) noexcept {
  if (bankUsedMask == 0u) {
    return VsBankUploadDecision{
        .useDummy = true,
        .needUpload = false,
        .floatCount = 0u,
        .uploadBytes = 0u,
    };
  }
  if (indexedOrUnknown && !bankEverWritten) {
    return VsBankUploadDecision{
        .useDummy = true,
        .needUpload = false,
        .floatCount = 0u,
        .uploadBytes = 0u,
    };
  }
  const std::uint32_t floatCount =
      indexedOrUnknown
          ? kVsConstBankRegs
          : (kVsConstBankRegs - static_cast<std::uint32_t>(std::countl_zero(bankUsedMask)));
  const std::size_t uploadBytes = static_cast<std::size_t>(floatCount) * 16u;
  const bool fresh =
      sliceValidInEpoch && uploadedBytes >= uploadBytes && ((bankStaleMask & bankUsedMask) == 0u);
  return VsBankUploadDecision{
      .useDummy = false,
      .needUpload = !fresh,
      .floatCount = floatCount,
      .uploadBytes = uploadBytes,
  };
}

[[nodiscard]] constexpr VsBankUploadDecision decideVsDirectBankUpload(
    std::uint32_t bank, std::uint32_t bankUsedMask, std::uint32_t bankStaleMask,
    bool indexedOrUnknown, bool bankEverWritten, bool sliceValidInEpoch,
    std::size_t uploadedBytes) noexcept {
  if (bankUsedMask == 0u) {
    return VsBankUploadDecision{
        .useDummy = true,
        .needUpload = false,
        .floatCount = 0u,
        .uploadBytes = 0u,
    };
  }
  if (indexedOrUnknown && !bankEverWritten) {
    return VsBankUploadDecision{
        .useDummy = true,
        .needUpload = false,
        .floatCount = 0u,
        .uploadBytes = 0u,
    };
  }
  const std::uint32_t bankRegs = vsDirectBankRegCount(bank);
  const std::uint32_t floatCount =
      indexedOrUnknown ? bankRegs
                       : (32u - static_cast<std::uint32_t>(std::countl_zero(bankUsedMask)));
  const std::size_t uploadBytes = static_cast<std::size_t>(floatCount) * 16u;
  const bool fresh =
      sliceValidInEpoch && uploadedBytes >= uploadBytes && ((bankStaleMask & bankUsedMask) == 0u);
  return VsBankUploadDecision{
      .useDummy = false,
      .needUpload = !fresh,
      .floatCount = floatCount,
      .uploadBytes = uploadBytes,
  };
}

// 16-entry (4 sets x 4 ways) content-hash ring-slice cache for hot constant banks.
// Because `constRing_` is CPU-readable UMA memory and monotonically bump-allocated
// within a single `wrapEpoch`, hits verify bit-exact equality via `std::memcmp`
// (zero hash-collision risk) and reuse the existing GPU slice without allocating
// or copying. Callers MUST invoke `constRing_.noteReusedSlice(...)` whenever a
// hit's `cbEpoch != activeCbEpoch_`.
class ConstBankSliceCache {
public:
  static constexpr std::size_t kNumSets = 4u;
  static constexpr std::size_t kWays = 4u;

  struct Hit {
    std::uint64_t offset = 0u;
    std::uint64_t gpuAddr = 0u;
    std::uint32_t bytes = 0u;
    std::uint64_t cbEpoch = 0u;
    std::size_t setIdx = 0u;
    std::size_t wayIdx = 0u;
  };

  void clear() noexcept {
    for (auto& set : sets_) {
      for (auto& e : set) {
        e = {};
      }
    }
    wayCursor_.fill(0u);
  }

  static std::uint64_t hashBytes(const void* data, std::size_t bytes) noexcept {
    const auto* p = static_cast<const std::byte*>(data);
    std::uint64_t h = 14695981039346656037ull ^ bytes;
    const std::size_t words = bytes >> 3u;
    for (std::size_t i = 0u; i < words; ++i) {
      std::uint64_t w = 0u;
      std::memcpy(&w, p + (i << 3u), sizeof(w));
      h ^= w;
      h *= 1099511628211ull;
    }
    return h ^ (h >> 33u);
  }

  bool lookup(std::uint64_t wrapEpoch, std::uint64_t hash, const void* srcData,
              std::size_t uploadBytes, const std::byte* ringContents, std::size_t ringCapacity,
              Hit& outHit) const noexcept {
    if (!ringContents || uploadBytes == 0u) return false;
    const std::size_t setIdx = static_cast<std::size_t>(hash & (kNumSets - 1u));
    const auto& set = sets_[setIdx];
    for (std::size_t w = 0u; w < kWays; ++w) {
      const auto& e = set[w];
      if (e.wrapEpoch == wrapEpoch && e.hash == hash && e.bytes >= uploadBytes &&
          e.offset <= ringCapacity && uploadBytes <= ringCapacity - e.offset &&
          std::memcmp(ringContents + e.offset, srcData, uploadBytes) == 0) {
        outHit = Hit{e.offset, e.gpuAddr, e.bytes, e.cbEpoch, setIdx, w};
        return true;
      }
    }
    return false;
  }

  void updateHitCbEpoch(const Hit& hit, std::uint64_t cbEpoch) noexcept {
    if (hit.setIdx < kNumSets && hit.wayIdx < kWays) {
      sets_[hit.setIdx][hit.wayIdx].cbEpoch = cbEpoch;
    }
  }

  void insert(std::uint64_t wrapEpoch, std::uint64_t hash, std::uint64_t offset,
              std::uint64_t gpuAddr, std::uint32_t bytes, std::uint64_t cbEpoch) noexcept {
    const std::size_t setIdx = static_cast<std::size_t>(hash & (kNumSets - 1u));
    const std::size_t wayIdx = wayCursor_[setIdx]++ & (kWays - 1u);
    sets_[setIdx][wayIdx] = Entry{
        .hash = hash,
        .wrapEpoch = wrapEpoch,
        .offset = offset,
        .gpuAddr = gpuAddr,
        .cbEpoch = cbEpoch,
        .bytes = bytes,
    };
  }

private:
  struct Entry {
    std::uint64_t hash = 0u;
    std::uint64_t wrapEpoch = 0u;
    std::uint64_t offset = 0u;
    std::uint64_t gpuAddr = 0u;
    std::uint64_t cbEpoch = 0u;
    std::uint32_t bytes = 0u;
  };

  std::array<std::array<Entry, kWays>, kNumSets> sets_{};
  std::array<std::uint8_t, kNumSets> wayCursor_{};
};

}  // namespace dxmt9::uniform
