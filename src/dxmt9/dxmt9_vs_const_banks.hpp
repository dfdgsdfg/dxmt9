#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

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

}  // namespace dxmt9::uniform
