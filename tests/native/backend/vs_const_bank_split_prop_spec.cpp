#include "dxmt9_vs_const_banks.hpp"
#include "dxmt9_shader_sources.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

namespace {

using namespace dxmt9::uniform;

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "vs_const_bank_split_prop_spec failed: %s\n", msg);
    std::abort();
  }
}

struct GpuSlice {
  std::uint64_t epoch = 0u;
  std::vector<std::array<float, 4>> regs;
};

void testUnitDecisionHelpers() {
  static_assert(kVsConstBankCount == dxmt9::shaders::kArgbufVsBankCount);
  static_assert(kVsConstBankRegs == dxmt9::shaders::kArgbufVsBankRegs);

  std::array<std::uint64_t, 4> mask{};
  setVsBankMaskBit(mask, 0u);
  setVsBankMaskBit(mask, 31u);
  setVsBankMaskBit(mask, 32u);
  setVsBankMaskBit(mask, 255u);
  require(extractVsBankMask(mask, 0u) == 0x80000001u, "bank 0 extract mismatch");
  require(extractVsBankMask(mask, 1u) == 0x00000001u, "bank 1 extract mismatch");
  require(extractVsBankMask(mask, 7u) == 0x80000000u, "bank 7 extract mismatch");
  require(extractVsBankMask(mask, 3u) == 0u, "bank 3 should be 0");

  clearVsBankMaskPrefix(mask, 0u, 16u);
  require(extractVsBankMask(mask, 0u) == 0x80000000u,
          "clearVsBankMaskPrefix must not clear lane >= floatCount");
  require(extractVsBankMask(mask, 1u) == 0x00000001u,
          "clearVsBankMaskPrefix must not affect neighbor bank");

  const auto dummyUnused = decideVsBankUpload(0u, 0xffffffffu, false, true, false, 0u);
  require(dummyUnused.useDummy && !dummyUnused.needUpload,
          "unused bank should select dummy without upload");

  const auto dummyIndexedUnwritten = decideVsBankUpload(0xffffffffu, 0u, true, false, false, 0u);
  require(dummyIndexedUnwritten.useDummy && !dummyIndexedUnwritten.needUpload,
          "unwritten bank on indexed shader should bind dummy zero slice");

  const auto needUploadSparse = decideVsBankUpload(0x100u, 0x100u, false, true, true, 512u);
  require(!needUploadSparse.useDummy && needUploadSparse.needUpload &&
              needUploadSparse.floatCount == 9u && needUploadSparse.uploadBytes == 144u,
          "dirty bit inside used bank must trigger minimal prefix upload");

  const auto freshDisjoint = decideVsBankUpload(0x1u, 0x80000000u, false, true, true, 16u);
  require(!freshDisjoint.useDummy && !freshDisjoint.needUpload,
          "dirty high lane outside usedMask must not trigger bank re-upload");
}

void testRandomized10kDrawsEquivalenceAndReduction() {
  std::mt19937_64 rng(0xB417C0FFEEULL);

  std::array<std::array<float, 4>, 256> host{};
  std::array<std::uint64_t, 4> dirtyMask{};
  std::uint8_t everWrittenMask = 0u;
  std::uint64_t cbEpoch = 1u;

  std::array<GpuSlice, kVsConstBankCount> uploaded{};
  std::array<std::size_t, kVsConstBankCount> uploadedBytes{};
  std::array<std::uint64_t, kVsConstBankCount> uploadedSeq{};

  std::uint64_t bankedUploadBytes = 0u;
  std::uint64_t monolithicBytes = 0u;
  std::uint64_t dummyBindings = 0u;
  std::uint64_t reusedSlices = 0u;

  const std::array<float, 4> zeroVec{0.0f, 0.0f, 0.0f, 0.0f};
  auto resetDevice = [&]() {
    host.fill(zeroVec);
    dirtyMask.fill(~0ull);
    everWrittenMask = 0u;
    ++cbEpoch;
    for (std::uint32_t b = 0u; b < kVsConstBankCount; ++b) {
      uploaded[b] = {};
      uploadedBytes[b] = 0u;
      uploadedSeq[b] = 0u;
    }
  };

  constexpr std::uint32_t kDraws = 10000u;
  for (std::uint32_t draw = 0u; draw < kDraws; ++draw) {
    // Host constant updates (sparse hotspots in Bank 0 + disjoint high constants).
    const std::uint32_t writes = 1u + static_cast<std::uint32_t>(rng() % 3u);
    for (std::uint32_t w = 0u; w < writes; ++w) {
      const bool hotLow = (rng() % 5u) != 0u;
      const std::uint32_t reg = hotLow ? static_cast<std::uint32_t>(rng() % 16u)
                                       : static_cast<std::uint32_t>((rng() % 64u) * 4u);
      const float base = static_cast<float>((draw * 13u + reg) & 0xfffu) * 0.25f;
      host[reg] = {base, base + 1.0f, base + 2.0f, base + 3.0f};
      setVsBankMaskBit(dirtyMask, reg);
      everWrittenMask |= static_cast<std::uint8_t>(1u << (reg >> 5u));
    }

    if ((draw % 37u) == 0u) {
      ++cbEpoch;
    }
    if ((draw % 1500u) == 0u && draw > 0u) {
      resetDevice();
      // Write a small subset after Reset so unwritten banks exercise dummy zeroing too.
      host[1] = {3.0f, 4.0f, 5.0f, 6.0f};
      setVsBankMaskBit(dirtyMask, 1u);
      everWrittenMask |= 1u;
    }

    // Build shader usage profile: 80% sparse non-indexed (low + disjoint high bank),
    // 20% indexed skinning reading low bone palette banks (0..2) plus arbitrary banks.
    const bool isIndexed = (rng() % 5u) == 0u;
    std::array<std::uint64_t, 4> usedMask{};
    if (isIndexed) {
      usedMask.fill(~0ull);
      monolithicBytes += sizeof(host);
    } else {
      const std::uint32_t loReg = static_cast<std::uint32_t>(rng() % 20u);
      setVsBankMaskBit(usedMask, loReg);
      std::uint32_t highReg = loReg;
      if ((rng() % 2u) == 0u) {
        highReg = 200u + static_cast<std::uint32_t>(rng() % 56u);
        setVsBankMaskBit(usedMask, highReg);
      }
      monolithicBytes += static_cast<std::size_t>(std::max(loReg, highReg) + 1u) * 16u;
    }

    std::array<const GpuSlice*, kVsConstBankCount> bound{};
    const GpuSlice dummySlice{0u, {}};
    for (std::uint32_t b = 0u; b < kVsConstBankCount; ++b) {
      const std::uint32_t bankUsed = isIndexed ? 0xffffffffu : extractVsBankMask(usedMask, b);
      const std::uint32_t bankStale = extractVsBankMask(dirtyMask, b);
      const bool epochValid = uploadedSeq[b] == cbEpoch;
      const auto dec =
          decideVsBankUpload(bankUsed, bankStale, isIndexed, (everWrittenMask & (1u << b)) != 0u,
                             epochValid, uploadedBytes[b]);
      if (dec.useDummy) {
        bound[b] = &dummySlice;
        ++dummyBindings;
        continue;
      }
      if (dec.needUpload) {
        uploaded[b].epoch = cbEpoch;
        uploaded[b].regs.assign(host.begin() + b * kVsConstBankRegs,
                                host.begin() + b * kVsConstBankRegs + dec.floatCount);
        uploadedBytes[b] = dec.uploadBytes;
        uploadedSeq[b] = cbEpoch;
        clearVsBankMaskPrefix(dirtyMask, b, dec.floatCount);
        bankedUploadBytes += dec.uploadBytes;
      } else {
        ++reusedSlices;
      }
      require(uploaded[b].epoch == cbEpoch,
              "bound non-dummy VS bank slice must belong to current CB epoch");
      bound[b] = &uploaded[b];
    }

    // Verify every register the shader could read matches host bit-for-bit.
    for (std::uint32_t reg = 0u; reg < 256u; ++reg) {
      const bool read =
          isIndexed || ((extractVsBankMask(usedMask, reg >> 5u) & (1u << (reg & 31u))) != 0u);
      if (!read) continue;
      const std::uint32_t bank = reg >> 5u;
      const std::uint32_t lane = reg & 31u;
      const GpuSlice* slice = bound[bank];
      const std::array<float, 4> observed = (slice == &dummySlice) ? zeroVec : slice->regs.at(lane);
      require(std::memcmp(&observed, &host[reg], sizeof(zeroVec)) == 0,
              "GPU VS bank read diverged from host constant state");
    }
  }

  require(dummyBindings > 0u && reusedSlices > 0u,
          "expected both dummy bank bindings and in-epoch slice reuse");
  // Typical sparse + indexed mix uploads far less than monolithic high-water copies.
  require(bankedUploadBytes * 2u < monolithicBytes,
          "expected >= 50% upload byte reduction vs monolithic prefix");

  std::printf(
      "vs_const_bank_split_prop_spec: %u draws passed (banked=%llu B vs monolithic=%llu B, "
      "reuse=%llu, dummy=%llu)\n",
      kDraws, static_cast<unsigned long long>(bankedUploadBytes),
      static_cast<unsigned long long>(monolithicBytes),
      static_cast<unsigned long long>(reusedSlices),
      static_cast<unsigned long long>(dummyBindings));
}

}  // namespace

int main() {
  testUnitDecisionHelpers();
  testRandomized10kDrawsEquivalenceAndReduction();
  return 0;
}
