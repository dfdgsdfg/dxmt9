#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "wire/d3d9_uma_const_ring.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <span>
#include <vector>

namespace {

using dxmt9::d3d9::kUmaConstRingAlign;
using dxmt9::d3d9::kUmaFlatBank;
using dxmt9::d3d9::umaBankRegCount;
using dxmt9::direct_wire::DirectDirtyMask;
using dxmt9::direct_wire::DirectEncodeState;
using RegisterBits = std::array<std::uint32_t, 4>;

constexpr std::uint32_t kVsFloatRecord = D9C_COMMAND_RECORD_SET_VS_CONST_F;
constexpr std::uint32_t kPsFloatRecord = D9C_COMMAND_RECORD_SET_PS_CONST_F;
constexpr std::uint64_t kPropertySeed = 0x4f5645524c415931ull;
constexpr std::uint32_t kRingCapacity = 16u * 1024u;

[[noreturn]] void fail(std::uint32_t caseId, std::uint32_t step, std::uint32_t stage,
                       const char* property) {
  std::fprintf(stderr,
               "UMA flat overlay property failed: seed=0x%llx case=%u step=%u stage=%u: %s\n",
               static_cast<unsigned long long>(kPropertySeed), caseId, step, stage, property);
  std::abort();
}

void check(bool condition, std::uint32_t caseId, std::uint32_t step, std::uint32_t stage,
           const char* property) {
  if (!condition) fail(caseId, step, stage, property);
}

template <class T>
void append(std::vector<std::byte>& bytes, const T& value) {
  const auto oldSize = bytes.size();
  bytes.resize(oldSize + sizeof(T));
  std::memcpy(bytes.data() + oldSize, &value, sizeof(T));
}

std::vector<std::byte> constantRecord(std::uint32_t start, std::span<const RegisterBits> values) {
  const D9CCommandChunkWireConstantRange range{start, static_cast<std::uint32_t>(values.size())};
  std::vector<std::byte> payload;
  payload.reserve(sizeof(range) + values.size_bytes());
  append(payload, range);
  const auto oldSize = payload.size();
  payload.resize(oldSize + values.size_bytes());
  if (!values.empty()) std::memcpy(payload.data() + oldSize, values.data(), values.size_bytes());
  return payload;
}

std::vector<std::byte> sparseUmaRecord(std::uint32_t stage, std::uint32_t bank,
                                       std::uint64_t cursor, std::uint32_t registerCount) {
  D9CCommandChunkWireDrawHeader header{};
  header.sectionCount = 1u;
  header.sectionTableOffset = sizeof(header);
  header.sectionPayloadOffset = sizeof(header) + sizeof(D9CCommandChunkWireSectionDesc);
  D9CCommandChunkWireSectionDesc desc{
      D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK,
      sizeof(D9CCommandChunkWireUmaConstBank),
      1u,
      header.sectionPayloadOffset,
      sizeof(D9CCommandChunkWireUmaConstBank),
  };
  const D9CCommandChunkWireUmaConstBank uma{cursor, static_cast<std::uint16_t>(stage),
                                            static_cast<std::uint16_t>(bank),
                                            static_cast<std::uint16_t>(registerCount), 0u};
  std::vector<std::byte> payload;
  payload.reserve(header.sectionPayloadOffset + sizeof(uma));
  append(payload, header);
  append(payload, desc);
  append(payload, uma);
  return payload;
}

using SerialConstants = std::array<RegisterBits, 256>;

struct SerialReference {
  std::array<SerialConstants, 2> floats{};

  void flat(std::uint32_t stage, std::span<const RegisterBits> registers) {
    std::copy(registers.begin(), registers.end(), floats[stage].begin());
    std::fill(floats[stage].begin() + registers.size(), floats[stage].end(), RegisterBits{});
  }

  void update(std::uint32_t stage, std::uint32_t start, std::span<const RegisterBits> registers) {
    std::copy(registers.begin(), registers.end(), floats[stage].begin() + start);
  }

  void reset() { floats = {}; }
};

std::uint32_t stageCapacity(std::uint32_t stage) {
  return umaBankRegCount(stage, kUmaFlatBank);
}

std::uint32_t floatRecordType(std::uint32_t stage) {
  return stage == 0u ? kVsFloatRecord : kPsFloatRecord;
}

std::span<const std::array<float, 4>> logicalFloatFile(const DirectEncodeState& state,
                                                       std::uint32_t stage) {
  if (stage == 0u) return state.vsConstF;
  return state.psConstF;
}

void compareLogical(DirectEncodeState& state, const SerialReference& reference,
                    std::uint32_t caseId, std::uint32_t step, std::uint32_t stage) {
  DirectEncodeState snapshot;
  snapshot.bindToCurrentThread();
  snapshot.copyLogicalStateFrom(state);
  check(!snapshot.umaFlat[stage].live && !snapshot.umaFlatOverlay[stage].maxDirtyReg, caseId, step,
        stage, "planning snapshot owns all float values");
  const auto actual = logicalFloatFile(snapshot, stage);
  for (std::uint32_t reg = 0u; reg < stageCapacity(stage); ++reg) {
    for (std::uint32_t lane = 0u; lane < 4u; ++lane) {
      const auto bits = std::bit_cast<std::uint32_t>(actual[reg][lane]);
      if (bits != reference.floats[stage][reg][lane]) {
        fail(caseId, step, stage, "snapshot register bits diverged from serial reference");
      }
    }
  }
}

std::uint32_t randomBits(std::mt19937_64& rng, std::uint32_t serial) {
  constexpr std::array<std::uint32_t, 8> kSpecial{
      0x7fc00001u, 0xffc12345u, 0x7f800000u, 0xff800000u,
      0x80000000u, 0x00000000u, 0x3f800000u, 0xbf000000u,
  };
  if ((serial % 7u) == 0u) return kSpecial[(serial / 7u) % kSpecial.size()];
  return static_cast<std::uint32_t>(rng());
}

RegisterBits randomRegister(std::mt19937_64& rng, std::uint32_t serial) {
  RegisterBits result{};
  for (auto& lane : result)
    lane = randomBits(rng, serial++);
  return result;
}

std::vector<RegisterBits> randomRegisters(std::mt19937_64& rng, std::uint32_t count,
                                          std::uint32_t& serial) {
  std::vector<RegisterBits> values(count);
  for (auto& value : values)
    value = randomRegister(rng, serial++);
  return values;
}

void applyFlat(DirectEncodeState& state, std::uint32_t stage,
               std::span<const RegisterBits> registers, std::uint64_t cursor,
               std::vector<std::byte>& ring, SerialReference& reference, std::uint32_t caseId,
               std::uint32_t step) {
  const std::uint32_t offset = static_cast<std::uint32_t>(cursor & (kRingCapacity - 1u));
  const std::size_t bytes = registers.size_bytes();
  check(offset <= ring.size() && bytes <= ring.size() - offset, caseId, step, stage,
        "test UMA flat slice fits backing ring");
  if (bytes != 0u) std::memcpy(ring.data() + offset, registers.data(), bytes);
  state.setUmaConstRing(ring.data(), static_cast<std::uint32_t>(ring.size()));
  const auto payload =
      sparseUmaRecord(stage, kUmaFlatBank, cursor, static_cast<std::uint32_t>(registers.size()));
  check(state.applySparseSections(payload, std::span<const dxmt9::core::Handle>{}), caseId, step,
        stage, "valid flat UMA sparse section is accepted");
  reference.flat(stage, registers);
  compareLogical(state, reference, caseId, step, stage);
  check(state.umaFlat[stage].live, caseId, step, stage, "flat UMA alias remains live");
}

void applyInline(DirectEncodeState& state, std::uint32_t stage, std::uint32_t start,
                 std::span<const RegisterBits> values, SerialReference& reference,
                 std::uint32_t caseId, std::uint32_t step) {
  const auto payload = constantRecord(start, values);
  check(state.applyConstantRecord(floatRecordType(stage), payload), caseId, step, stage,
        "valid inline constant record is accepted");
  reference.update(stage, start, values);
  compareLogical(state, reference, caseId, step, stage);
}

void oneStageProperty(std::uint32_t stage, std::uint32_t caseId) {
  constexpr std::uint32_t kCapacity = kRingCapacity;
  static_assert((kCapacity & (kCapacity - 1u)) == 0u && kCapacity >= 4096u);
  std::mt19937_64 rng(kPropertySeed ^ (0x9e3779b97f4a7c15ull * (stage + 1u)));
  std::uint32_t valueSerial = 1u;
  DirectEncodeState state;
  state.bindToCurrentThread();
  state.countConstCopies = true;
  std::vector<std::byte> ring(kCapacity);
  state.setUmaConstRing(ring.data(), kCapacity);
  SerialReference reference{};

  auto initial = randomRegisters(rng, stageCapacity(stage), valueSerial);
  applyFlat(state, stage, initial, 0u, ring, reference, caseId, 0u);
  check(state.flatShadowBytes == 0u, caseId, 0u, stage,
        "initial flat alias does not materialize to the flat shadow");
  check(state.umaFlatOverlay[stage].maxDirtyReg == 0u, caseId, 0u, stage,
        "initial flat alias has no overlay range");

  // Identical raw bits, including NaN payloads, preserve direct aliasing.
  const std::array<RegisterBits, 2> identical{initial[2], initial[3]};
  state.stateDirty = DirectDirtyMask::None;
  state.constDirtyRanges = {};
  applyInline(state, stage, 2u, identical, reference, caseId, 1u);
  check(state.flatShadowBytes == 0u && state.umaFlat[stage].live &&
            state.umaFlatOverlay[stage].maxDirtyReg == 0u,
        caseId, 1u, stage, "identical inline write leaves direct flat alias untouched");

  // One range changes and then returns to the aliased bytes: the overlay must disappear.
  const std::array<RegisterBits, 3> originalRange{initial[8], initial[9], initial[10]};
  std::array<RegisterBits, 3> changedRange = originalRange;
  for (auto& reg : changedRange)
    reg = randomRegister(rng, valueSerial++);
  applyInline(state, stage, 8u, changedRange, reference, caseId, 2u);
  check(state.umaFlat[stage].live && state.flatShadowBytes == 0u &&
            state.umaFlatOverlay[stage].maxDirtyReg != 0u,
        caseId, 2u, stage, "narrow changed range uses bounded overlay");
  applyInline(state, stage, 8u, originalRange, reference, caseId, 3u);
  check(state.umaFlat[stage].live && state.flatShadowBytes == 0u &&
            state.umaFlatOverlay[stage].maxDirtyReg == 0u,
        caseId, 3u, stage, "A-to-B-to-A full range revert restores direct aliasing");

  // Disjoint and overlapping edits remain a contiguous overlay while the covered span is small.
  const std::array<RegisterBits, 2> left{randomRegister(rng, valueSerial++),
                                         randomRegister(rng, valueSerial++)};
  const std::array<RegisterBits, 2> right{randomRegister(rng, valueSerial++),
                                          randomRegister(rng, valueSerial++)};
  const std::array<RegisterBits, 3> overlap{randomRegister(rng, valueSerial++),
                                            randomRegister(rng, valueSerial++),
                                            randomRegister(rng, valueSerial++)};
  applyInline(state, stage, 1u, left, reference, caseId, 4u);
  const std::uint64_t copiedBeforeDisjoint = state.flatShadowBytes;
  applyInline(state, stage, 12u, right, reference, caseId, 5u);
  check(state.flatShadowBytes - copiedBeforeDisjoint == (12u - 3u) * 16ull, caseId, 5u, stage,
        "disjoint updates materialize only the gap between dirty ranges");
  applyInline(state, stage, 2u, overlap, reference, caseId, 6u);
  check(state.umaFlat[stage].live, caseId, 6u, stage,
        "disjoint/overlapping narrow writes retain the flat alias");
  check(state.umaFlatOverlay[stage].minDirtyReg <= 1u &&
            state.umaFlatOverlay[stage].maxDirtyReg <= 14u,
        caseId, 6u, stage, "disjoint/overlapping narrow writes stay in bounded overlay");

  // Randomized disjoint and overlapping ranges are deliberately confined to one 16-register
  // window. Periodic identical rewrites and exact A-to-B-to-A pairs exercise compare-and-revert.
  for (std::uint32_t step = 0u; step < 384u; ++step) {
    std::uint32_t start = static_cast<std::uint32_t>(rng() % 16u);
    const std::uint32_t count =
        std::min<std::uint32_t>(1u + static_cast<std::uint32_t>(rng() % 4u), 16u - start);
    std::vector<RegisterBits> values(count);
    if ((step % 11u) == 0u) {
      for (std::uint32_t i = 0u; i < count; ++i)
        values[i] = reference.floats[stage][start + i];
    } else if ((step % 17u) == 0u) {
      std::vector<RegisterBits> before(count);
      for (std::uint32_t i = 0u; i < count; ++i)
        before[i] = reference.floats[stage][start + i];
      values = randomRegisters(rng, count, valueSerial);
      applyInline(state, stage, start, values, reference, caseId, 7u + step * 2u);
      applyInline(state, stage, start, before, reference, caseId, 8u + step * 2u);
      continue;
    } else {
      values = randomRegisters(rng, count, valueSerial);
    }
    applyInline(state, stage, start, values, reference, caseId, 100u + step);
    const auto& overlay = state.umaFlatOverlay[stage];
    check(state.umaFlat[stage].live && overlay.maxDirtyReg - overlay.minDirtyReg <= 16u, caseId,
          100u + step, stage, "bounded random history preserves a narrow live overlay");
  }

  // A rejected record must not partially mutate either the overlay or the aliased values.
  const auto overlayBefore = state.umaFlatOverlay[stage];
  const std::array<RegisterBits, 1> badValue{randomRegister(rng, valueSerial++)};
  auto rejected = constantRecord(stageCapacity(stage), badValue);
  const auto vsVersion = state.vsConstVersion;
  const auto psVersion = state.psConstVersion;
  check(!state.applyConstantRecord(floatRecordType(stage), rejected), caseId, 500u, stage,
        "out-of-bounds constant record is rejected");
  check(state.umaFlatOverlay[stage].minDirtyReg == overlayBefore.minDirtyReg &&
            state.umaFlatOverlay[stage].maxDirtyReg == overlayBefore.maxDirtyReg &&
            state.vsConstVersion == vsVersion && state.psConstVersion == psVersion,
        caseId, 500u, stage, "rejected record preserves overlay and versions");
  compareLogical(state, reference, caseId, 500u, stage);

  // Replacement resets the old overlay and binds a new complete logical image.
  auto replacement = randomRegisters(rng, stageCapacity(stage), valueSerial);
  const std::uint64_t copiedBeforeReplacement = state.flatShadowBytes;
  constexpr std::uint32_t kReplacementOffset = 4096u;
  applyFlat(state, stage, replacement, kReplacementOffset, ring, reference, caseId, 501u);
  check(state.umaFlatOverlay[stage].maxDirtyReg == 0u &&
            state.flatShadowBytes == copiedBeforeReplacement,
        caseId, 501u, stage, "flat replacement discards stale overlay without materializing");

  const std::array<RegisterBits, 4> replaceOverlay{
      randomRegister(rng, valueSerial++), randomRegister(rng, valueSerial++),
      randomRegister(rng, valueSerial++), randomRegister(rng, valueSerial++)};
  const std::array<RegisterBits, 2> replaceOverlayTail{randomRegister(rng, valueSerial++),
                                                       randomRegister(rng, valueSerial++)};
  applyInline(state, stage, 20u, replaceOverlay, reference, caseId, 502u);
  applyInline(state, stage, 28u, replaceOverlayTail, reference, caseId, 502u);
  check(state.umaFlatOverlay[stage].minDirtyReg == 20u &&
            state.umaFlatOverlay[stage].maxDirtyReg == 30u,
        caseId, 502u, stage,
        "disjoint updates retain the partial prefix and suffix around a contiguous overlay span");
  const std::uint64_t flatBytes =
      static_cast<std::uint64_t>(stageCapacity(stage)) * sizeof(RegisterBits);
  const std::uint64_t overlayBytes = (30u - 20u) * sizeof(RegisterBits);
  const std::uint64_t copiedPrefixAndSuffix = flatBytes - overlayBytes;
  const std::uint64_t copiedBeforePromotion = state.flatShadowBytes;
  check(state.materializeUmaFlatToShadow(stage), caseId, 503u, stage,
        "explicit promotion materializes a live flat alias");
  check(!state.umaFlat[stage].live &&
            state.flatShadowBytes - copiedBeforePromotion == copiedPrefixAndSuffix,
        caseId, 503u, stage,
        "promotion counts only the untouched prefix and suffix copied from the flat ring");
  std::fill(ring.begin() + kReplacementOffset,
            ring.begin() + kReplacementOffset + static_cast<std::ptrdiff_t>(flatBytes),
            std::byte{0xa5});
  compareLogical(state, reference, caseId, 504u, stage);

  // Snapshot and restore logical state before rebinding the ring allocation. The new allocation
  // then receives a fresh flat alias, proving that no snapshot retains a stale backing pointer.
  DirectEncodeState carried;
  carried.bindToCurrentThread();
  carried.copyLogicalStateFrom(state);
  state.copyLogicalStateFrom(carried);
  check(!state.umaFlat[stage].live && state.umaFlatOverlay[stage].maxDirtyReg == 0u, caseId, 505u,
        stage, "logical snapshot materializes and clears overlay metadata");
  std::vector<std::byte> newRing(kRingCapacity, std::byte{0x5a});
  state.setUmaConstRing(newRing.data(), kRingCapacity);
  auto rebound = randomRegisters(rng, stageCapacity(stage), valueSerial);
  applyFlat(state, stage, rebound, 2ull * kUmaConstRingAlign, newRing, reference, caseId, 506u);
  check(state.umaFlat[stage].live && state.umaFlatOverlay[stage].maxDirtyReg == 0u, caseId, 506u,
        stage, "new ring allocation owns a fresh flat alias");

  // Rebinding while an alias is live must copy it into owned shadow storage before the old
  // mapping can be replaced. The next ring gets a distinct, fresh alias.
  std::vector<std::byte> reboundRing(kRingCapacity, std::byte{0x3c});
  const auto high = randomRegisters(rng, 1u, valueSerial);
  applyInline(state, stage, stageCapacity(stage) - 1u, high, reference, caseId, 506u);
  const std::uint64_t copiedBeforeRebind = state.flatShadowBytes;
  state.setUmaConstRing(reboundRing.data(), kRingCapacity);
  std::fill(newRing.begin(), newRing.end(), std::byte{0xa5});
  check(!state.umaFlat[stage].live &&
            state.flatShadowBytes - copiedBeforeRebind == flatBytes - sizeof(RegisterBits),
        caseId, 506u, stage, "ring rebind materializes a live flat alias exactly once");
  compareLogical(state, reference, caseId, 506u, stage);
  auto reboundAgain = randomRegisters(rng, stageCapacity(stage), valueSerial);
  applyFlat(state, stage, reboundAgain, 3ull * kUmaConstRingAlign, reboundRing, reference, caseId,
            506u);

  // A banked slice promotes the flat image before replacing a subsection, preserving the
  // serially observed values outside the bank range.
  const std::uint32_t bank = stage == 0u ? 4u : 1u;
  const std::uint32_t bankStart = dxmt9::d3d9::umaBankStartReg(stage, bank);
  const std::uint32_t bankCount = umaBankRegCount(stage, bank);
  std::vector<RegisterBits> bankValues(bankCount);
  for (std::uint32_t i = 0u; i < bankCount; ++i)
    bankValues[i] = randomRegister(rng, valueSerial++);
  const std::uint32_t bankOffset = 20u * kUmaConstRingAlign;
  const std::uint32_t bankBytes = bankCount * sizeof(RegisterBits);
  const std::uint64_t flatStart = state.umaFlat[stage].physOffset;
  const std::uint64_t flatEnd = flatStart + state.umaFlat[stage].bytes;
  const std::uint64_t copiedBeforeBank = state.flatShadowBytes;
  check(bankOffset >= flatEnd || static_cast<std::uint64_t>(bankOffset) + bankBytes <= flatStart,
        caseId, 507u, stage, "bank ring slot does not overlap the live flat backing range");
  std::memcpy(reboundRing.data() + bankOffset, bankValues.data(), bankBytes);
  auto bankPayload = sparseUmaRecord(stage, bank, bankOffset, bankCount);
  check(state.applySparseSections(bankPayload, std::span<const dxmt9::core::Handle>{}), caseId,
        507u, stage, "valid banked UMA sparse section is accepted");
  reference.update(stage, bankStart, bankValues);
  check(!state.umaFlat[stage].live && state.flatShadowBytes - copiedBeforeBank == flatBytes, caseId,
        507u, stage, "banked replacement materializes the previous flat alias exactly once");
  compareLogical(state, reference, caseId, 507u, stage);

  // Reset is a new serial epoch and drops both flat aliases and their overlay ranges.
  state.reset();
  reference.reset();
  check(!state.umaFlat[stage].live && state.umaFlatOverlay[stage].maxDirtyReg == 0u, caseId, 508u,
        stage, "reset clears flat alias and overlay range");
  compareLogical(state, reference, caseId, 508u, stage);
}

// Clear the same dirty metadata consumed by draws while preserving ownership.
// Interleave VS and PS writes across every mask word, both sides of the inline
// threshold, and an alias change before the first consuming draw.
void mixedStageProperty() {
  constexpr std::uint32_t kCaseId = 2u;
  std::mt19937_64 rng(kPropertySeed);
  DirectEncodeState state;
  state.bindToCurrentThread();
  SerialReference reference{};
  std::vector<std::byte> ring(kRingCapacity);
  std::uint32_t serial = 42u;
  for (std::uint32_t epoch = 0; epoch < 64u; ++epoch) {
    const std::uint64_t cursor = static_cast<std::uint64_t>(epoch) * kRingCapacity;
    for (unsigned stage : {0u, 1u}) {
      auto file = randomRegisters(rng, stageCapacity(stage), serial);
      applyFlat(state, stage, file, cursor + 4096ull * stage, ring, reference, kCaseId, epoch);
    }
    for (std::uint32_t edit = 0; edit < 24u; ++edit) {
      const auto stage = static_cast<std::uint32_t>(rng() & 1u);
      const auto limit = stageCapacity(stage);
      const auto step = 24u * epoch + edit;
      const auto count = edit == 23u ? 17u : (edit < 4u ? 16u : 1u + std::uint32_t(rng() % 16u));
      const auto start = edit == 0u  ? limit - count
                         : edit < 4u ? 64u * edit - 1u
                                     : std::uint32_t(rng() % (limit - count + 1u));
      auto values = randomRegisters(rng, count, serial);
      if (edit % 5u == 4u)
        std::copy_n(reference.floats[stage].begin() + start, count, values.begin());
      state.dirtyConstFloatMask = {};
      state.constDirtyRanges = {};
      applyInline(state, stage, start, values, reference, kCaseId, step);
      compareLogical(state, reference, kCaseId, step, 1u - stage);
      check(state.umaFlat[stage].live == (count <= 16u), kCaseId, step, stage,
            "wide fallback owns the merged file after a narrow history");
    }
    for (unsigned stage : {0u, 1u}) {
      (void)state.materializeAllUmaBanksToShadow(stage);
      compareLogical(state, reference, kCaseId, epoch, stage);
    }
    std::fill(ring.begin(), ring.end(), std::byte{0xee});
  }
}

}  // namespace

int main() {
  mixedStageProperty();
  oneStageProperty(0u, 0u);
  oneStageProperty(1u, 1u);
  std::puts("dxmt9-uma-flat-overlay-prop-spec: PASS");
  return 0;
}
