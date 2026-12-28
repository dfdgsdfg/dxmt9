#pragma once

// @formal-binding: domain=rings lean=Dxmt9Rings.UmaConstRing tla=formal/tla/rings/ZeroCopyUmaRingAndRename.tla

#include "dxmt9/thread_safety.hpp"
#include "generated/d3d9_chunk_layout_tables.generated.hpp"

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
  return generated::umaBankCount(stage);
}

[[nodiscard]] constexpr std::uint32_t umaBankStartReg(std::uint32_t stage,
                                                      std::uint32_t bank) noexcept {
  return generated::umaBankStartReg(stage, bank);
}

[[nodiscard]] constexpr std::uint32_t umaBankRegCount(std::uint32_t stage,
                                                      std::uint32_t bank) noexcept {
  return generated::umaBankRegCount(stage, bank);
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
  return generated::umaBankForReg(stage, reg);
}

[[nodiscard]] constexpr bool umaBankValid(std::uint32_t stage, std::uint32_t bank,
                                          std::uint32_t regCount) noexcept {
  return generated::umaBankValid(stage, bank, regCount);
}

[[nodiscard]] constexpr bool umaConstRingCapacityValid(std::uint32_t capacity) noexcept
    DXMT9_NONBLOCKING {
  return generated::umaConstRingCapacityValid(capacity);
}

// Anti-deadlock static-bank promotion predicate: once the monotonic write high-
// water mark advances at least capacity/4 past an UmaLive bank's cursor, the
// encode thread snapshots that bank into DirectEncodeState::{vs,ps}ConstF and
// unpins it from the UMA ring so gpuCompletedCursor always makes forward progress.
[[nodiscard]] constexpr bool shouldPromoteStaticUmaBank(
    std::uint64_t highWaterCursor, std::uint64_t bankCursor,
    std::uint32_t capacity) noexcept DXMT9_NONBLOCKING {
  return generated::shouldPromoteStaticUmaBank(highWaterCursor, bankCursor, capacity);
}

struct UmaUpLayout {
  std::uint32_t indexOffset = 0u;
  std::uint32_t span = 0u;

  [[nodiscard]] constexpr bool fits(std::uint64_t cursor,
                                    std::uint32_t capacity) const noexcept DXMT9_NONBLOCKING {
    return generated::umaUpFits(span, cursor, capacity);
  }

  [[nodiscard]] constexpr bool live(std::uint64_t cursor, std::uint32_t capacity,
                                    std::uint64_t completed,
                                    std::uint64_t published) const noexcept DXMT9_NONBLOCKING {
    return generated::umaUpLive(span, cursor, capacity, completed, published);
  }
};

[[nodiscard]] constexpr UmaUpLayout umaUpLayout(
    std::uint64_t vertexBytes, std::uint64_t indexBytes) noexcept DXMT9_NONBLOCKING {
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

  [[nodiscard]] UmaConstRingAllocResult tryAllocate(
      std::uint32_t alignedBytes, std::uint64_t gpuCompletedCursor) noexcept DXMT9_NONBLOCKING {
    UmaConstRingAllocResult out{};
    if (!umaConstRingCapacityValid(capacity) || alignedBytes == 0u ||
        (alignedBytes & (kUmaConstRingAlign - 1u)) != 0u || alignedBytes > capacity) {
      return out;
    }
    const auto reserved =
        generated::tryReserveMonotonicRing(writeCursor, gpuCompletedCursor, capacity, alignedBytes);
    if (!reserved.ok) {
      return out;
    }
    writeCursor = reserved.nextCursor;
    out.ok = true;
    out.cursor = reserved.cursor;
    out.physOffset = reserved.physOffset;
    out.alignedBytes = alignedBytes;
    return out;
  }

  // F-REC-1.9 Plane 1 (.textnv): zero-atomic cached allocation against
  // `cachedCompleted` (caller refreshes strictly in Plane 2 on miss).
  [[nodiscard]] inline __attribute__((always_inline)) UmaConstRingAllocResult
  tryAllocateFastCachedNv(std::uint32_t alignedBytes) noexcept DXMT9_NONBLOCKING {
    return tryAllocate(alignedBytes, cachedCompleted);
  }

  inline void refreshCachedCompleted(std::uint64_t gpuCompletedCursor) noexcept DXMT9_NONBLOCKING {
    if (gpuCompletedCursor > cachedCompleted) {
      cachedCompleted = gpuCompletedCursor;
    }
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
