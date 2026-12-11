#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace dxmt9::uniform {

inline constexpr std::uint32_t kVsConstBankCount = 8u;
inline constexpr std::uint32_t kVsConstBankRegs = 32u;
// Direct MTL4ArgumentTable vertex buffer slots 21..28 for the 8x32 VS float banks
// (slot 0 = VsConsts/vsIntConsts, slot 1 = stream0, slot 3 = FfpVs, slot 5 = DrawVolatile,
// slots 6..20 = stream1..15).
inline constexpr std::uint32_t kVsConstBankDirectBaseSlot = 21u;
inline constexpr std::size_t kVsConstBankMaxBytes =
    static_cast<std::size_t>(kVsConstBankRegs) * 16u;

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

}  // namespace dxmt9::uniform
