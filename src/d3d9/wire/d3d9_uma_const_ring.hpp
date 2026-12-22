#pragma once

#include "dxmt9/thread_safety.hpp"
#include "generated/d3d9_fvf_topology_tables.generated.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace dxmt9::d3d9 {

inline constexpr std::uint32_t kUmaVsBankCount = 11u;
inline constexpr std::uint32_t kUmaVsSubBankCount = 4u;
inline constexpr std::uint32_t kUmaVsSubBankRegs = 8u;
inline constexpr std::uint32_t kUmaCoarseBankRegs = 32u;
inline constexpr std::uint32_t kUmaPsBankCount = 7u;
inline constexpr std::uint16_t kUmaFlatBank = 0xffffu;
inline constexpr std::uint32_t kUmaInlineFloatRegisters = 16u;
inline constexpr std::uint32_t kUmaVsFlatRegs = 256u;
inline constexpr std::uint32_t kUmaPsFlatRegs = 224u;
inline constexpr std::uint32_t kUmaMaxBanksPerDraw = kUmaVsBankCount + kUmaPsBankCount;
inline constexpr std::uint32_t kUmaConstRingAlign = 256u;
inline constexpr std::uint32_t kUmaConstRingDefaultCapacity = 8u * 1024u * 1024u;

[[nodiscard]] constexpr bool umaIsFlatBank(std::uint32_t bank) noexcept {
  return bank == kUmaFlatBank;
}

[[nodiscard]] constexpr std::uint32_t umaBankCount(std::uint32_t stage) noexcept {
  return stage == 0u ? kUmaVsBankCount : (stage == 1u ? kUmaPsBankCount : 0u);
}

[[nodiscard]] constexpr std::uint32_t umaBankStartReg(std::uint32_t stage,
                                                      std::uint32_t bank) noexcept {
  if (umaIsFlatBank(bank)) return 0u;
  if (stage == 0u) {
    return bank < kUmaVsSubBankCount ? (bank * kUmaVsSubBankRegs)
                                     : ((bank - 3u) * kUmaCoarseBankRegs);
  }
  return bank * kUmaCoarseBankRegs;
}

[[nodiscard]] constexpr std::uint32_t umaBankRegCount(std::uint32_t stage,
                                                      std::uint32_t bank) noexcept {
  if (umaIsFlatBank(bank)) {
    return stage == 0u ? kUmaVsFlatRegs : (stage == 1u ? kUmaPsFlatRegs : 0u);
  }
  if (stage == 0u) {
    return bank < kUmaVsSubBankCount ? kUmaVsSubBankRegs : kUmaCoarseBankRegs;
  }
  return kUmaCoarseBankRegs;
}

[[nodiscard]] constexpr std::uint32_t umaBankByteSize(std::uint32_t stage,
                                                      std::uint32_t bank) noexcept {
  return umaBankRegCount(stage, bank) * 16u;
}

[[nodiscard]] constexpr std::uint32_t umaBankAlignedSpan(std::uint32_t stage,
                                                         std::uint32_t bank) noexcept {
  const std::uint32_t bytes = umaBankByteSize(stage, bank);
  return (bytes + kUmaConstRingAlign - 1u) & ~(kUmaConstRingAlign - 1u);
}

[[nodiscard]] constexpr std::uint32_t umaBankForReg(std::uint32_t stage,
                                                    std::uint32_t reg) noexcept {
  if (stage == 0u) {
    return reg < 32u ? (reg >> 3u) : (3u + (reg >> 5u));
  }
  return reg >> 5u;
}

[[nodiscard]] constexpr bool umaBankValid(std::uint32_t stage, std::uint32_t bank,
                                          std::uint32_t regCount) noexcept {
  if (stage > 1u) return false;
  if (umaIsFlatBank(bank)) {
    return regCount == umaBankRegCount(stage, bank);
  }
  if (bank >= umaBankCount(stage)) return false;
  return regCount == umaBankRegCount(stage, bank);
}

[[nodiscard]] constexpr bool umaConstRingCapacityValid(std::uint32_t capacity) noexcept
    DXMT9_NONBLOCKING {
  return capacity >= 4096u && (capacity & (capacity - 1u)) == 0u;
}

// Anti-deadlock static-bank promotion predicate: once the monotonic write high-
// water mark advances at least capacity/4 past an UmaLive bank's cursor, the
// encode thread snapshots that bank into DirectEncodeState::{vs,ps}ConstF and
// unpins it from the UMA ring so gpuCompletedCursor always makes forward progress.
[[nodiscard]] constexpr bool shouldPromoteStaticUmaBank(std::uint64_t highWaterCursor,
                                                        std::uint64_t bankCursor,
                                                        std::uint32_t capacity) noexcept
    DXMT9_NONBLOCKING {
  if (capacity == 0u || highWaterCursor <= bankCursor) return false;
  return (highWaterCursor - bankCursor) >= (static_cast<std::uint64_t>(capacity) >> 2u);
}

struct UmaUpLayout {
  std::uint32_t indexOffset = 0u;
  std::uint32_t span = 0u;

  [[nodiscard]] constexpr bool fits(std::uint64_t cursor, std::uint32_t capacity) const noexcept
      DXMT9_NONBLOCKING {
    return span && umaConstRingCapacityValid(capacity) && span <= capacity &&
           (cursor & (kUmaConstRingAlign - 1u)) == 0u && cursor <= UINT64_MAX - span &&
           (cursor & (capacity - 1u)) <= capacity - span;
  }

  [[nodiscard]] constexpr bool live(std::uint64_t cursor, std::uint32_t capacity,
                                    std::uint64_t completed,
                                    std::uint64_t published) const noexcept DXMT9_NONBLOCKING {
    return fits(cursor, capacity) && cursor >= completed && cursor + span <= published &&
           published - completed <= capacity;
  }
};

[[nodiscard]] constexpr UmaUpLayout umaUpLayout(std::uint64_t vertexBytes,
                                                std::uint64_t indexBytes) noexcept
    DXMT9_NONBLOCKING {
  if (!vertexBytes || vertexBytes > UINT32_MAX || indexBytes > UINT32_MAX) return {};
  const auto offset = (vertexBytes + 15u) & ~std::uint64_t{15u};
  const auto mask = std::uint64_t{kUmaConstRingAlign - 1u};
  const auto span = (offset + indexBytes + mask) & ~mask;
  if (span > UINT32_MAX) return {};
  return {static_cast<std::uint32_t>(offset), static_cast<std::uint32_t>(span)};
}

struct UmaConstRingAllocResult {
  bool ok = false;
  std::uint64_t cursor = 0u;
  std::uint32_t physOffset = 0u;
  std::uint32_t alignedBytes = 0u;
};

// Pure lock-free monotonic 64-bit ring bump allocator for 256B-aligned bank
// slices. Never straddles physical offset 0 (skips tail padding to next wrap
// boundary), and never overwrites bytes beyond gpuCompletedCursor + capacity.
struct UmaConstRingAllocator {
  std::uint64_t writeCursor = 0u;
  std::uint64_t cachedCompleted = 0u;
  std::uint32_t capacity = 0u;

  [[nodiscard]] UmaConstRingAllocResult tryAllocate(std::uint32_t alignedBytes,
                                                    std::uint64_t gpuCompletedCursor) noexcept
      DXMT9_NONBLOCKING {
    UmaConstRingAllocResult out{};
    if (!umaConstRingCapacityValid(capacity) || alignedBytes == 0u ||
        (alignedBytes & (kUmaConstRingAlign - 1u)) != 0u || alignedBytes > capacity) {
      return out;
    }
    const std::uint64_t mask = static_cast<std::uint64_t>(capacity) - 1u;
    std::uint64_t cand = writeCursor;
    const std::uint32_t phys = static_cast<std::uint32_t>(cand & mask);
    if (generated::ringTailNeedsWrap(phys, alignedBytes, capacity)) {
      const auto pad = capacity - phys;
      if (cand > UINT64_MAX - pad) return out;
      cand += pad;
    }
    if (cand > UINT64_MAX - alignedBytes || writeCursor < gpuCompletedCursor) {
      return out;
    }
    if ((cand + alignedBytes) - gpuCompletedCursor > static_cast<std::uint64_t>(capacity)) {
      return out;
    }
    writeCursor = cand + alignedBytes;
    out.ok = true;
    out.cursor = cand;
    out.physOffset = static_cast<std::uint32_t>(cand & mask);
    out.alignedBytes = alignedBytes;
    return out;
  }

  template <typename LoadCompletedFn>
  [[nodiscard]] UmaConstRingAllocResult tryAllocateCached(
      std::uint32_t alignedBytes, LoadCompletedFn&& loadCompleted) noexcept DXMT9_NONBLOCKING {
    UmaConstRingAllocResult res = tryAllocate(alignedBytes, cachedCompleted);
    if (res.ok) return res;
    cachedCompleted = loadCompleted();
    return tryAllocate(alignedBytes, cachedCompleted);
  }
};

}  // namespace dxmt9::d3d9
