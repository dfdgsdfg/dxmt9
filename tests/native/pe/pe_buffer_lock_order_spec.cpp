#include "dxmt9/formal_fsm.hpp"
#include "pe/resources/d3d9_pe_buffer_hazard.hpp"
#include "pe/resources/d3d9_pe_direct_ring_lease.hpp"
#include "wire/generated/d3d9_lock_flags_tables.generated.hpp"

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

enum class EventKind {
  Draw,
  Seal,
  BridgeLock,
  LockRename,
  BridgeUnlock,
  UnlockUploadRename,
};

struct Event {
  EventKind kind;
  std::uint32_t generation;

  bool operator==(const Event&) const = default;
};

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void check(bool condition, std::string_view message) {
  if (!condition) {
    throw TestFailure(std::string(message));
  }
}

struct FakePeRecorderBridge {
  std::uint32_t generation = 0u;
  std::vector<Event> events;
  std::vector<std::vector<std::uint32_t>> rawChunks{{}};

  void draw() {
    events.push_back({EventKind::Draw, generation});
    rawChunks.back().push_back(generation);
  }

  int seal() {
    events.push_back({EventKind::Seal, generation});
    if (!rawChunks.back().empty()) {
      rawChunks.emplace_back();
    }
    return 0;
  }

  int lock(std::uint32_t flags, bool renameAtLock, bool renameAtUnlock) {
    const int sealStatus =
        dxmt9::d3d9::pe::sealBufferGenerationBeforeLock(true, flags, 0, [&] { return seal(); });
    if (sealStatus != 0) {
      return sealStatus;
    }
    events.push_back({EventKind::BridgeLock, generation});
    if (renameAtLock) {
      ++generation;
      events.push_back({EventKind::LockRename, generation});
    }
    events.push_back({EventKind::BridgeUnlock, generation});
    if (renameAtUnlock) {
      ++generation;
      events.push_back({EventKind::UnlockUploadRename, generation});
    }
    return 0;
  }
};

void testDynamicDiscardSealsG0BeforeLockRename() {
  FakePeRecorderBridge sink;
  sink.draw();
  check(sink.lock(0x00002000u, true, false) == 0, "DEFAULT+DYNAMIC DISCARD lock succeeds");
  sink.draw();

  const std::vector<Event> expected{
      {EventKind::Draw, 0u},       {EventKind::Seal, 0u},         {EventKind::BridgeLock, 0u},
      {EventKind::LockRename, 1u}, {EventKind::BridgeUnlock, 1u}, {EventKind::Draw, 1u},
  };
  check(sink.events == expected, "DISCARD seals G0 before bridge lock changes the backing to G1");
  check(sink.rawChunks == std::vector<std::vector<std::uint32_t>>{{0u}, {1u}},
        "G0 and G1 draws occupy distinct PE raw chunks");
}

void testNoOverwriteKeepsOneGenerationAndChunk() {
  FakePeRecorderBridge sink;
  sink.draw();
  check(sink.lock(0x00001000u, false, false) == 0, "NOOVERWRITE lock succeeds");
  sink.draw();

  const std::vector<Event> expected{
      {EventKind::Draw, 0u},
      {EventKind::BridgeLock, 0u},
      {EventKind::BridgeUnlock, 0u},
      {EventKind::Draw, 0u},
  };
  check(sink.events == expected, "NOOVERWRITE neither seals nor rotates the backing");
  check(sink.rawChunks == std::vector<std::vector<std::uint32_t>>{{0u, 0u}},
        "NOOVERWRITE draws retain G0 in one PE raw chunk");
}

void testDynamicDefaultFlagsZeroSealsWithoutDiscard() {
  // A6/A18: D3DPOOL_DEFAULT | D3DUSAGE_DYNAMIC with flags=0 seals prior draws
  // (plain writable lock) without triggering a DISCARD rename/content wipe.
  FakePeRecorderBridge sink;
  sink.draw();
  check(sink.lock(0u, false, false) == 0, "DEFAULT+DYNAMIC flags=0 lock succeeds");
  sink.draw();

  const std::vector<Event> expected{
      {EventKind::Draw, 0u},         {EventKind::Seal, 0u}, {EventKind::BridgeLock, 0u},
      {EventKind::BridgeUnlock, 0u}, {EventKind::Draw, 0u},
  };
  check(sink.events == expected,
        "flags=0 lock seals prior draws and preserves generation without DISCARD rename");
  check(sink.rawChunks == std::vector<std::vector<std::uint32_t>>{{0u}, {0u}},
        "flags=0 lock keeps prior draws and subsequent draws in G0 across separate chunks");
  // Verify the shared predicate returns non-zero (seal invoked) for flags=0.
  check(dxmt9::d3d9::pe::sealBufferGenerationBeforeLock(true, 0u, 0,
                                                        [&] {
                                                          sink.seal();
                                                          return 1;
                                                        }) == 1,
        "seal predicate must invoke seal for plain writable flags=0");
}

void testManagedWritableSealsBeforeUnlockUploadRename() {
  FakePeRecorderBridge sink;
  sink.draw();
  check(sink.lock(0u, false, true) == 0, "MANAGED writable lock/unlock succeeds");
  sink.draw();

  const std::vector<Event> expected{
      {EventKind::Draw, 0u},
      {EventKind::Seal, 0u},
      {EventKind::BridgeLock, 0u},
      {EventKind::BridgeUnlock, 0u},
      {EventKind::UnlockUploadRename, 1u},
      {EventKind::Draw, 1u},
  };
  check(sink.events == expected, "MANAGED G0 seals before unlock publishes G1");
  check(sink.rawChunks == std::vector<std::vector<std::uint32_t>>{{0u}, {1u}},
        "MANAGED upload rotation preserves one generation per raw chunk");
}

void testDiscardPlusNoOverwriteAndReadonlyDiscardDoNotSeal() {
  for (std::uint32_t flags : {0x00003000u, 0x00002010u, 0x00003010u}) {
    FakePeRecorderBridge sink;
    sink.draw();
    check(sink.lock(flags, false, false) == 0, "combined lock flags succeed");
    sink.draw();

    const std::vector<Event> expected{
        {EventKind::Draw, 0u},
        {EventKind::BridgeLock, 0u},
        {EventKind::BridgeUnlock, 0u},
        {EventKind::Draw, 0u},
    };
    check(sink.events == expected,
          "NOOVERWRITE/READONLY dominate DISCARD so PE hazard seal is not forced");
    check(sink.rawChunks == std::vector<std::vector<std::uint32_t>>{{0u, 0u}},
          "dominated DISCARD draws retain G0 in one PE raw chunk");
  }
}

void testDynamicMirrorLockPlanPolicy() {
  using dxmt9::d3d9::generated::planPeDynamicMirrorLock;
  constexpr std::uint32_t kPoolDefault = 0u;
  constexpr std::uint32_t kPoolManaged = 1u;
  constexpr std::uint32_t kUsageDynamic = 0x200u;
  constexpr std::uint32_t kUsageWriteOnly = 0x8u;
  constexpr std::uint32_t kReadOnly = 0x10u;
  constexpr std::uint32_t kNoOverwrite = 0x1000u;
  constexpr std::uint32_t kDiscard = 0x2000u;

  // Non-mirrored fast paths remain on DirectRing / StagedDynamic / SyncBackend.
  for (std::uint32_t flags : {kDiscard, kNoOverwrite, kReadOnly, kDiscard | kNoOverwrite,
                              kDiscard | kReadOnly, kDiscard | kNoOverwrite | kReadOnly}) {
    const auto p = planPeDynamicMirrorLock(false, kPoolDefault, kUsageDynamic, true, true, flags);
    check(!p.useMirror && !p.writable && !p.uploadOnUnlock && !p.fullRenameOnUnlock &&
              !p.restrictMappedToLockRange,
          "non-mirrored fast-path flags must not promote to DynamicMirror");
  }

  // Non-mirrored plain write (flags=0) promotes to DynamicMirror with full rename.
  {
    const auto p = planPeDynamicMirrorLock(false, kPoolDefault, kUsageDynamic, true, true, 0u);
    check(p.useMirror && p.writable && p.uploadOnUnlock && p.fullRenameOnUnlock &&
              !p.restrictMappedToLockRange,
          "non-mirrored flags=0 promotes to DynamicMirror with full rename");
  }

  // Already-mirrored behavior across all lock intents.
  for (std::uint32_t flags : {0u, kDiscard}) {
    const auto p = planPeDynamicMirrorLock(true, kPoolDefault, kUsageDynamic, true, true, flags);
    check(p.useMirror && p.writable && p.uploadOnUnlock && p.fullRenameOnUnlock &&
              !p.restrictMappedToLockRange,
          "mirrored SyncWrite/DISCARD uses full rename upload without restricting mapping");
  }
  for (std::uint32_t flags : {kNoOverwrite, kDiscard | kNoOverwrite}) {
    const auto p = planPeDynamicMirrorLock(true, kPoolDefault, kUsageDynamic, true, true, flags);
    check(p.useMirror && p.writable && p.uploadOnUnlock && !p.fullRenameOnUnlock &&
              p.restrictMappedToLockRange,
          "mirrored NOOVERWRITE uses range upload and restricts mapping to lock range");
  }
  for (std::uint32_t flags : {kReadOnly, kDiscard | kReadOnly, kNoOverwrite | kReadOnly}) {
    const auto p = planPeDynamicMirrorLock(true, kPoolDefault, kUsageDynamic, true, true, flags);
    check(p.useMirror && !p.writable && !p.uploadOnUnlock && !p.fullRenameOnUnlock &&
              !p.restrictMappedToLockRange,
          "mirrored READONLY reads mirror without uploading or restricting mapping");
  }

  // Ineligible pool, usage, size, or shared-upload state never uses DynamicMirror.
  check(!planPeDynamicMirrorLock(true, kPoolManaged, kUsageDynamic, true, true, 0u).useMirror,
        "MANAGED buffer never uses DynamicMirror");
  check(!planPeDynamicMirrorLock(true, kPoolDefault, kUsageWriteOnly, true, true, 0u).useMirror,
        "non-DYNAMIC buffer never uses DynamicMirror");
  check(!planPeDynamicMirrorLock(true, kPoolDefault, kUsageDynamic, false, true, 0u).useMirror,
        "size-ineligible buffer never uses DynamicMirror");
  check(!planPeDynamicMirrorLock(true, kPoolDefault, kUsageDynamic, true, false, 0u).useMirror,
        "unavailable shared upload ring disables DynamicMirror");
}

void testDirectRingLockPlanPolicy() {
  using dxmt9::d3d9::generated::PeDirectRingLockAction;
  using dxmt9::d3d9::generated::planPeDirectRingLock;
  constexpr std::uint32_t kPoolDefault = 0u;
  constexpr std::uint32_t kPoolManaged = 1u;
  constexpr std::uint32_t kUsageDynamic = 0x200u;
  constexpr std::uint32_t kUsageWriteOnly = 0x8u;
  constexpr std::uint32_t kReadOnly = 0x10u;
  constexpr std::uint32_t kNoOverwrite = 0x1000u;
  constexpr std::uint32_t kDiscard = 0x2000u;

  // Enabled and active DirectRing handles all lock intents directly.
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, true, true, true, kReadOnly) ==
            PeDirectRingLockAction::ReadActiveSlab,
        "active DirectRing serves READONLY from active slab");
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, true, true, true, kDiscard | kReadOnly) ==
            PeDirectRingLockAction::ReadActiveSlab,
        "active DirectRing prioritizes READONLY over DISCARD");
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, true, true, true, kNoOverwrite) ==
            PeDirectRingLockAction::WriteActiveSlabNoOverwrite,
        "active DirectRing serves NOOVERWRITE on active slab");
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, true, true, true,
                             kDiscard | kNoOverwrite) ==
            PeDirectRingLockAction::WriteActiveSlabNoOverwrite,
        "active DirectRing prioritizes NOOVERWRITE over DISCARD");
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, true, true, true, kDiscard) ==
            PeDirectRingLockAction::RotateRetiredSlabDiscard,
        "active DirectRing rotates retired slab for DISCARD");
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, true, true, true, 0u) ==
            PeDirectRingLockAction::RotateRetiredSlabSyncWrite,
        "active DirectRing rotates retired slab for SyncWrite");

  // Enabled but inactive DirectRing allows reversible return on DISCARD and SyncWrite only.
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, true, true, false, kDiscard) ==
            PeDirectRingLockAction::RotateRetiredSlabDiscard,
        "inactive enabled DirectRing allows return on DISCARD");
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, true, true, false, 0u) ==
            PeDirectRingLockAction::RotateRetiredSlabSyncWrite,
        "inactive enabled DirectRing allows return on SyncWrite");
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, true, true, false, kNoOverwrite) ==
            PeDirectRingLockAction::None,
        "inactive enabled DirectRing does not serve NOOVERWRITE directly");
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, true, true, false, kReadOnly) ==
            PeDirectRingLockAction::None,
        "inactive enabled DirectRing does not serve READONLY directly");

  // Disabled or ineligible buffers always return None.
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, true, false, true, 0u) ==
            PeDirectRingLockAction::None,
        "disabled DirectRing returns None");
  check(planPeDirectRingLock(kPoolManaged, kUsageDynamic, true, true, true, 0u) ==
            PeDirectRingLockAction::None,
        "MANAGED buffer never uses DirectRing");
  check(planPeDirectRingLock(kPoolDefault, kUsageWriteOnly, true, true, true, 0u) ==
            PeDirectRingLockAction::None,
        "non-DYNAMIC buffer never uses DirectRing");
  check(planPeDirectRingLock(kPoolDefault, kUsageDynamic, false, true, true, 0u) ==
            PeDirectRingLockAction::None,
        "size-ineligible buffer never uses DirectRing");
}

void testDirectRingOutgoingSlabStampSeq() {
  using dxmt9::d3d9::generated::directRingOutgoingSlabStampSeq;
  using dxmt9::d3d9::generated::isDirectRingRetiredSlab;

  // Unreferenced in open chunk after a shared-ring commit stamps curProducerSeq
  // so completion of that prior commit retires the slab without a +1 delay.
  const std::uint64_t exact = directRingOutgoingSlabStampSeq(0u, 10u, false, true);
  check(exact == 10u, "unreferenced open chunk with shared commit stamps curProducerSeq");
  check(isDirectRingRetiredSlab(0u, 0u, false, exact, 10u),
        "exact curProducerSeq stamp retires once prior commit completes");
  check(!isDirectRingRetiredSlab(0u, 0u, false, exact, 9u),
        "exact curProducerSeq stamp stays busy before prior commit completes");

  // Referenced in open chunk must stamp curProducerSeq + 1.
  const std::uint64_t openRef = directRingOutgoingSlabStampSeq(0u, 10u, true, true);
  check(openRef == 11u, "open-chunk-referenced slab stamps curProducerSeq + 1");
  check(!isDirectRingRetiredSlab(0u, 0u, false, openRef, 10u),
        "open-chunk-referenced slab stays busy at curProducerSeq completion");
  check(isDirectRingRetiredSlab(0u, 0u, false, openRef, 11u),
        "open-chunk-referenced slab retires at curProducerSeq + 1 completion");

  // Legacy non-shared commit must also stamp curProducerSeq + 1.
  const std::uint64_t legacy = directRingOutgoingSlabStampSeq(0u, 10u, false, false);
  check(legacy == 11u, "non-shared legacy commit stamps curProducerSeq + 1");
  check(!isDirectRingRetiredSlab(0u, 0u, false, legacy, 10u),
        "non-shared legacy commit stays busy at curProducerSeq completion");

  // Monotonicity: never lower an existing higher retirement watermark.
  check(directRingOutgoingSlabStampSeq(15u, 10u, false, true) == 15u,
        "monotonic clamp preserves prior higher stamp on unreferenced path");
  check(directRingOutgoingSlabStampSeq(15u, 10u, true, true) == 15u,
        "monotonic clamp preserves prior higher stamp on open-ref path");
}

void testValidEndAndStagedFlushPredicates() {
  using dxmt9::d3d9::generated::advancePeBufferValidEnd;
  using dxmt9::d3d9::generated::peStagedUploadFlushRequired;

  // Monotonic growth on non-discard writes, reset on discard.
  std::uint32_t validEnd = 0u;
  validEnd = advancePeBufferValidEnd(validEnd, 0u, 64u, 4096u, false);
  check(validEnd == 64u, "validEnd advances from 0 to 64");
  validEnd = advancePeBufferValidEnd(validEnd, 16u, 32u, 4096u, false);
  check(validEnd == 64u, "validEnd stays monotonic on smaller write");
  validEnd = advancePeBufferValidEnd(validEnd, 64u, 128u, 4096u, false);
  check(validEnd == 192u, "validEnd grows to 192");
  validEnd = advancePeBufferValidEnd(validEnd, 0u, 32u, 4096u, true);
  check(validEnd == 32u, "validEnd resets to 32 on discard");

  // Clamping and overflow safety.
  check(advancePeBufferValidEnd(5000u, 0u, 16u, 4096u, false) == 4096u,
        "validEnd clamps oversized previous watermark to bufSize");
  check(advancePeBufferValidEnd(0u, std::numeric_limits<std::uint32_t>::max() - 8u, 100u, 4096u,
                                false) == 4096u,
        "validEnd handles near-UINT32_MAX offset without overflow");
  check(advancePeBufferValidEnd(0u, 4000u, 200u, 4096u, true) == 4096u,
        "validEnd clamps off + size to bufSize on discard");

  // Staged upload flush predicate includes chunkHasInStreamUploadCommit (Bug 2 regression).
  check(!peStagedUploadFlushRequired(0u, false, false),
        "no flush required when queue, advance, and chunk commit are all clear");
  check(peStagedUploadFlushRequired(1u, false, false),
        "flush required when staged ranges are pending");
  check(peStagedUploadFlushRequired(0u, true, false),
        "flush required when consumer advance is pending");
  check(peStagedUploadFlushRequired(0u, false, true),
        "flush required when open chunk has in-stream upload commit");
}

void testPeStagedUploadAlignAndBounds() {
  using dxmt9::d3d9::generated::peStagedUploadAllocBytes;
  using dxmt9::d3d9::generated::peUploadSliceInBounds;
  constexpr std::uint32_t kMax = std::numeric_limits<std::uint32_t>::max();
  constexpr std::uint32_t kCap = 1024u;

  check(peStagedUploadAllocBytes(0u, kCap) == 0u, "zero size rejected");
  check(peStagedUploadAllocBytes(1u, kCap) == 16u, "1 rounds up to 16");
  check(peStagedUploadAllocBytes(15u, kCap) == 16u, "15 rounds up to 16");
  check(peStagedUploadAllocBytes(16u, kCap) == 16u, "16 stays 16");
  check(peStagedUploadAllocBytes(17u, kCap) == 32u, "17 rounds up to 32");
  check(peStagedUploadAllocBytes(kCap / 2u - 16u, kCap) == kCap / 2u - 16u,
        "aligned cap/2 - 16 accepted");
  check(peStagedUploadAllocBytes(kCap / 2u, kCap) == 0u, "aligned cap/2 rejected");
  check(peStagedUploadAllocBytes(kCap / 2u - 15u, kCap) == 0u,
        "unaligned size rounding to cap/2 rejected");
  check(peStagedUploadAllocBytes(kMax - 15u, kMax) == 0u,
        "kMax - 15 rejected against half ring capacity");
  check(peStagedUploadAllocBytes(kMax - 14u, kMax) == 0u, "kMax - 14 overflow rejected");
  check(peStagedUploadAllocBytes(kMax, kMax) == 0u, "kMax overflow rejected");
  check(peStagedUploadAllocBytes(1u, 0u) == 0u, "zero ring capacity rejected");
  check(peStagedUploadAllocBytes(1u, 31u) == 0u, "ring capacity 31 (half=15) rejects 16");
  check(peStagedUploadAllocBytes(1u, 32u) == 0u, "ring capacity 32 (half=16) rejects 16");
  check(peStagedUploadAllocBytes(1u, 34u) == 16u, "ring capacity 34 (half=17) accepts 16");

  check(peUploadSliceInBounds(0u, 0u, 0u), "empty slice at 0 fits in 0");
  check(peUploadSliceInBounds(0u, 16u, 16u), "exact full slice fits");
  check(!peUploadSliceInBounds(16u, 1u, 16u), "slice starting at end with size 1 rejected");
  check(!peUploadSliceInBounds(kMax, 1u, kMax), "kMax + 1 overflow rejected");
  check(peUploadSliceInBounds(kMax - 15u, 15u, kMax), "kMax - 15 + 15 fits");
  check(!peUploadSliceInBounds(kMax - 15u, 16u, kMax), "kMax - 15 + 16 rejected");
}

void testPeDirectRingSlabLeaseLifecycle() {
  using dxmt9::d3d9::pe::DirectRingClockSnapshot;
  using dxmt9::d3d9::pe::PeDirectRingSlabLease;

  std::array<std::byte, 64> slab0{};
  std::array<std::byte, 64> slab1{};
  std::array<std::byte, 64> slab2{};

  auto makeValidDesc = [&]() {
    D9CBufferDirectRingDesc desc{};
    desc.slabCount = 3u;
    desc.slabSize = 64u;
    desc.activeSlab = 0u;
    desc.slabAddrs[0] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(slab0.data()));
    desc.slabAddrs[1] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(slab1.data()));
    desc.slabAddrs[2] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(slab2.data()));
    return desc;
  };

  // 1. configureFromDesc validation and bounds checks.
  {
    PeDirectRingSlabLease lease{};
    auto badSize = makeValidDesc();
    check(!lease.configureFromDesc(badSize, 65u), "undersized slabSize rejected");
    check(!lease.isEnabled() && !lease.isActive(), "failed configure leaves lease disabled");

    auto badZeroCount = makeValidDesc();
    badZeroCount.slabCount = 0u;
    check(!lease.configureFromDesc(badZeroCount, 64u), "zero slabCount rejected");

    auto badOneCount = makeValidDesc();
    badOneCount.slabCount = 1u;
    check(!lease.configureFromDesc(badOneCount, 64u), "slabCount == 1 rejected");
    check(!lease.isEnabled() && !lease.isActive() && lease.slabBase(0u) == nullptr,
          "rejected slabCount == 1 does not mutate slab storage");

    auto badMaxCount = makeValidDesc();
    badMaxCount.slabCount = D9C_BUFFER_DIRECT_RING_MAX_SLABS + 1u;
    check(!lease.configureFromDesc(badMaxCount, 64u), "oversized slabCount rejected");

    auto badAddr = makeValidDesc();
    badAddr.slabAddrs[1] = 0u;
    check(!lease.configureFromDesc(badAddr, 64u), "zero slab address rejected");

    auto valid = makeValidDesc();
    valid.activeSlab = 99u;
    check(lease.configureFromDesc(valid, 64u), "valid 3-slab descriptor accepted");
    check(lease.isEnabled() && lease.isActive(), "configured lease is enabled and active");
    check(lease.activeSlab() == 0u, "out-of-range activeSlab clamps to 0");
    check(lease.canUseActiveSlab(64u) && !lease.canUseActiveSlab(65u),
          "canUseActiveSlab enforces minSize");
    check(lease.activeSlabBase() == slab0.data(), "activeSlabBase returns slab 0");
    check(lease.canUseSlab(1u, 64u) && !lease.canUseSlab(3u, 1u),
          "canUseSlab validates slot index");
    check(lease.canReadActiveRange(16u, 48u) && !lease.canReadActiveRange(16u, 49u) &&
              !lease.canReadActiveRange(65u, 0u),
          "canReadActiveRange enforces overflow-safe bounds");

    // Re-configuring an already-enabled lease must fail without clobbering slabPtrs.
    std::array<std::byte, 64> altSlab0{};
    std::array<std::byte, 64> altSlab1{};
    auto secondDesc = makeValidDesc();
    secondDesc.slabCount = 2u;
    secondDesc.slabAddrs[0] =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(altSlab0.data()));
    secondDesc.slabAddrs[1] =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(altSlab1.data()));
    check(!lease.configureFromDesc(secondDesc, 64u),
          "second configureFromDesc on already-enabled lease rejected");
    check(lease.slabCount() == 3u && lease.slabBase(0u) == slab0.data() &&
              lease.slabBase(1u) == slab1.data() && lease.slabBase(2u) == slab2.data(),
          "rejected re-configure preserves original slabCount and slabPtrs");
  }

  // 2. Unreferenced open chunk with shared commit stamps exact producerSeq.
  {
    PeDirectRingSlabLease lease{};
    check(lease.configureFromDesc(makeValidDesc(), 64u), "configure succeeds");
    const DirectRingClockSnapshot clock{
        .producerSeq = 10u,
        .completedProducerSeq = 10u,
        .openChunkReferencesBuffer = false,
        .lastCommitUsedSharedRing = true,
    };
    check(lease.stampOutgoingSlab(clock), "active lease stamps outgoing slab");
    check(lease.slabLastProducerSeq()[0] == 10u,
          "unreferenced shared commit stamps exact producerSeq");
    const auto retired = lease.selectRetiredSlab(clock);
    check(retired == 1u, "selectRetiredSlab picks next retired slab");

    // Stamp slabs 1 and 2 to test full in-flight return == slabCount.
    check(lease.commitSlabSwitch(1u, 10u), "commit switch to slab 1");
    check(lease.stampOutgoingSlab(DirectRingClockSnapshot{
              .producerSeq = 10u,
              .completedProducerSeq = 9u,
              .openChunkReferencesBuffer = false,
              .lastCommitUsedSharedRing = true,
          }),
          "stamp slab 1");
    check(lease.commitSlabSwitch(2u, 10u), "commit switch to slab 2");
    check(lease.stampOutgoingSlab(DirectRingClockSnapshot{
              .producerSeq = 10u,
              .completedProducerSeq = 9u,
              .openChunkReferencesBuffer = false,
              .lastCommitUsedSharedRing = true,
          }),
          "stamp slab 2");
    check(lease.selectRetiredSlab(DirectRingClockSnapshot{
              .producerSeq = 10u,
              .completedProducerSeq = 9u,
              .openChunkReferencesBuffer = false,
              .lastCommitUsedSharedRing = true,
          }) == lease.slabCount(),
          "selectRetiredSlab returns slabCount when all slabs are in flight");
    check(lease.selectRetiredSlab(DirectRingClockSnapshot{
              .producerSeq = 10u,
              .completedProducerSeq = 10u,
              .openChunkReferencesBuffer = false,
              .lastCommitUsedSharedRing = true,
          }) == 0u,
          "slab 0 retires once completedProducerSeq reaches exact stamp");
  }

  // 3. Referenced open chunk or non-shared commit stamps producerSeq + 1.
  {
    PeDirectRingSlabLease lease{};
    check(lease.configureFromDesc(makeValidDesc(), 64u), "configure succeeds");
    check(lease.stampOutgoingSlab(DirectRingClockSnapshot{
              .producerSeq = 10u,
              .completedProducerSeq = 10u,
              .openChunkReferencesBuffer = true,
              .lastCommitUsedSharedRing = true,
          }),
          "stamp with open-chunk ref");
    check(lease.slabLastProducerSeq()[0] == 11u, "open-chunk ref stamps producerSeq + 1");

    check(lease.commitSlabSwitch(1u, 10u), "commit switch to slab 1");
    check(lease.stampOutgoingSlab(DirectRingClockSnapshot{
              .producerSeq = 10u,
              .completedProducerSeq = 10u,
              .openChunkReferencesBuffer = false,
              .lastCommitUsedSharedRing = false,
          }),
          "stamp with non-shared last commit");
    check(lease.slabLastProducerSeq()[1] == 11u, "non-shared commit stamps producerSeq + 1");
  }

  // 4. TLC counterexample regression: activeSlabSwitchSeq > producerSeq must stamp + 1.
  {
    PeDirectRingSlabLease lease{};
    check(lease.configureFromDesc(makeValidDesc(), 64u), "configure succeeds");
    check(lease.commitSlabSwitch(1u, /*switchChunkSeq=*/11u), "commit switch to slab 1");
    check(lease.isActive() && lease.activeSlab() == 1u && lease.activeSlabSwitchSeq() == 11u,
          "commitSlabSwitch records active slab and switch seq");
    check(!lease.commitSlabSwitch(3u, /*switchChunkSeq=*/12u),
          "out-of-bounds commitSlabSwitch rejected");
    check(lease.activeSlab() == 1u && lease.activeSlabSwitchSeq() == 11u,
          "rejected out-of-bounds switch preserves activeSlab and switchSeq");
    check(lease.stampOutgoingSlab(DirectRingClockSnapshot{
              .producerSeq = 10u,
              .completedProducerSeq = 10u,
              .openChunkReferencesBuffer = false,
              .lastCommitUsedSharedRing = true,
          }),
          "stamp after uncommitted switch");
    check(lease.slabLastProducerSeq()[1] == 11u,
          "activeSlabSwitchSeq > producerSeq stamps producerSeq + 1");
  }

  // 5. exitToFallback preserves/clears enabled properly, and inactive stamp returns false.
  {
    PeDirectRingSlabLease lease{};
    check(lease.configureFromDesc(makeValidDesc(), 64u), "configure succeeds");
    lease.exitToFallback(/*stampedOutgoing=*/true);
    check(lease.isEnabled() && !lease.isActive(),
          "stamped fallback exit keeps enabled for later return");
    check(!lease.stampOutgoingSlab(DirectRingClockSnapshot{}),
          "inactive lease stampOutgoingSlab returns false");
    lease.exitToFallback(/*stampedOutgoing=*/false);
    check(lease.isEnabled() && !lease.isActive(),
          "exitToFallback(false) while already inactive does not clear enabled");

    check(lease.commitSlabSwitch(0u, 12u), "re-enter active slab 0");
    lease.exitToFallback(/*stampedOutgoing=*/false);
    check(!lease.isEnabled() && !lease.isActive(),
          "unstamped active exit permanently clears enabled and active");
    check(!lease.commitSlabSwitch(0u, 13u),
          "commitSlabSwitch after permanent exitToFallback(false) rejected");
    check(!lease.isEnabled() && !lease.isActive(),
          "rejected switch after permanent fallback stays disabled and inactive");
  }

  // 6. Pilot 2: FormalFsm<PeDirectRingLeaseModel, MockOps> + concept/SeqId negative checks.
  {
    struct IncompleteLeaseOps {
      bool onNone() noexcept { return true; }
    };
    static_assert(!dxmt9::d3d9::pe::PeDirectRingLeaseModel::Handles<IncompleteLeaseOps>);
    static_assert(!dxmt9::formal::EffectHandlerFor<IncompleteLeaseOps,
                                                   dxmt9::d3d9::pe::PeDirectRingLeaseModel>);
    static_assert(
        !std::is_convertible_v<dxmt9::formal::ProducerSeq, dxmt9::formal::CompletedProducerSeq>);
    static_assert(!std::is_convertible_v<std::uint64_t, dxmt9::formal::ProducerSeq>);

    struct RecordingLeaseOps {
      std::uint32_t noneCount = 0u;
      std::uint32_t rejectCfgCount = 0u;
      std::uint32_t applyCfgCount = 0u;
      std::uint32_t stampRejectCount = 0u;
      std::uint32_t writeStampCount = 0u;
      std::uint32_t rejectSlabSwitchCount = 0u;
      std::uint32_t rejectInvalidEventCount = 0u;
      std::uint32_t lastSlab = 0u;
      std::uint64_t lastStamp = 0u;

      bool onNone() noexcept {
        ++noneCount;
        return true;
      }
      bool onRejectConfigure() noexcept {
        ++rejectCfgCount;
        return false;
      }
      bool onApplyConfigure() noexcept {
        ++applyCfgCount;
        return true;
      }
      bool onStampRejected() noexcept {
        ++stampRejectCount;
        return false;
      }
      bool onWriteSlabStamp(std::uint32_t slabIndex, dxmt9::formal::ProducerSeq stampSeq) noexcept {
        ++writeStampCount;
        lastSlab = slabIndex;
        lastStamp = stampSeq.raw();
        return true;
      }
      bool onRejectSlabSwitch() noexcept {
        ++rejectSlabSwitchCount;
        return false;
      }
      bool onRejectInvalidEvent() noexcept {
        ++rejectInvalidEventCount;
        return false;
      }
    };
    static_assert(dxmt9::formal::EffectHandlerFor<RecordingLeaseOps,
                                                  dxmt9::d3d9::pe::PeDirectRingLeaseModel>);

    using Model = dxmt9::d3d9::pe::PeDirectRingLeaseModel;
    dxmt9::formal::FormalFsm<Model, RecordingLeaseOps> fsm{};
    check(!fsm.dispatch(Model::Event{.tag = Model::EventTag::StampOutgoing}),
          "MockOps rejects stamp before configure");
    check(!fsm.dispatch(Model::Event{
              .tag = Model::EventTag::Configure,
              .slabCount = 0u,
              .slabSize = 64u,
              .minSize = 64u,
              .slabsValid = true,
          }),
          "MockOps rejects zero-slab configure");
    check(fsm.dispatch(Model::Event{.tag = Model::EventTag::NoteWritableLock}),
          "MockOps records warmup write");
    check(fsm.dispatch(Model::Event{.tag = Model::EventTag::NoteWritableLock}),
          "MockOps saturates warmup write");
    check(fsm.state().priorWritableLocks == 1u, "FSM saturates priorWritableLocks at 1");
    check(fsm.dispatch(Model::Event{
              .tag = Model::EventTag::Configure,
              .slabCount = 3u,
              .slabSize = 64u,
              .requestedActiveSlab = 2u,
              .minSize = 64u,
              .slabsValid = true,
          }),
          "MockOps accepts valid configure");
    check(!fsm.dispatch(Model::Event{
              .tag = Model::EventTag::Configure,
              .slabCount = 3u,
              .slabSize = 64u,
              .requestedActiveSlab = 0u,
              .minSize = 64u,
              .slabsValid = true,
          }),
          "MockOps rejects duplicate configure");
    check(!fsm.dispatch(Model::Event{
              .tag = Model::EventTag::CommitSlabSwitch,
              .newSlab = 3u,
              .switchChunkSeq = 24u,
          }),
          "MockOps rejects out-of-bounds switch");
    check(fsm.dispatch(Model::Event{
              .tag = Model::EventTag::CommitSlabSwitch,
              .newSlab = 1u,
              .switchChunkSeq = 25u,
          }),
          "MockOps commits switch");
    check(fsm.dispatch(Model::Event{
              .tag = Model::EventTag::StampOutgoing,
              .prevSlotSeq = 0u,
              .producerSeq = 20u,
              .openChunkReferencesBuffer = false,
              .lastCommitUsedSharedRing = true,
          }),
          "MockOps stamps outgoing slab after uncommitted switch");
    check(fsm.dispatch(Model::Event{
              .tag = Model::EventTag::ExitToFallback,
              .stampedOutgoing = false,
          }),
          "MockOps exits unstamped");
    check(!fsm.state().enabled && !fsm.state().active, "MockOps unstamped exit disables lease");
    check(!fsm.dispatch(Model::Event{
              .tag = Model::EventTag::CommitSlabSwitch,
              .newSlab = 0u,
              .switchChunkSeq = 26u,
          }),
          "MockOps rejects switch after permanent exit");
    check(fsm.ops().noneCount == 4u && fsm.ops().rejectCfgCount == 2u &&
              fsm.ops().applyCfgCount == 1u && fsm.ops().stampRejectCount == 1u &&
              fsm.ops().writeStampCount == 1u && fsm.ops().rejectSlabSwitchCount == 2u &&
              fsm.ops().rejectInvalidEventCount == 0u && fsm.ops().lastSlab == 1u &&
              fsm.ops().lastStamp == 21u,
          "MockOps observed exact effect trace and stampSeq=21");
  }
}

void testPeDirectRingWarmupProbePolicy() {
  using dxmt9::d3d9::generated::kPeDirectRingWarmupWrites;
  using dxmt9::d3d9::generated::shouldProbePeDirectRing;
  constexpr std::uint32_t kReadOnly = 0x10u;
  constexpr std::uint32_t kNoOverwrite = 0x1000u;
  constexpr std::uint32_t kDiscard = 0x2000u;

  check(kPeDirectRingWarmupWrites == 1u, "warmup writes threshold matches Lean SSOT (1)");
  // 1-shot writable locks must never probe DirectRing.
  check(!shouldProbePeDirectRing(false, 0u, 0u), "first SyncWrite defers probe");
  check(!shouldProbePeDirectRing(false, kDiscard, 0u), "first DISCARD defers probe");
  check(!shouldProbePeDirectRing(false, kNoOverwrite, 0u), "first NOOVERWRITE defers probe");
  check(!shouldProbePeDirectRing(false, kReadOnly, 0u), "first READONLY never probes");
  // READONLY or already-probed locks never probe even after warmup.
  check(!shouldProbePeDirectRing(false, kReadOnly, 1u), "READONLY after warmup never probes");
  check(!shouldProbePeDirectRing(true, kDiscard, 5u), "already probed never re-probes");
  // Second writable lock probes DirectRing.
  check(shouldProbePeDirectRing(false, kDiscard, 1u), "second DISCARD probes DirectRing");
  check(shouldProbePeDirectRing(false, kNoOverwrite, 1u), "second NOOVERWRITE probes DirectRing");
  check(shouldProbePeDirectRing(false, 0u, 1u), "second SyncWrite probes DirectRing");
}

struct VoidModel {
  enum class EventKind : std::uint8_t { Advance, Reset };
  enum class EffectKind : std::uint8_t { None, Issued, ResetDone };

  struct State {
    dxmt9::formal::QuerySeq seq{};
    dxmt9::formal::FrameEpoch epoch{};
  };
  struct Event {
    EventKind kind{EventKind::Advance};
  };
  struct Effect {
    EffectKind kind{EffectKind::None};
    dxmt9::formal::QuerySeq seq{};
    dxmt9::formal::FrameEpoch epoch{};
  };
  struct StepResult {
    State next{};
    Effect effect{};
  };

  template <typename Ops>
  static constexpr bool Handles =
      requires(Ops& ops, dxmt9::formal::QuerySeq seq, dxmt9::formal::FrameEpoch epoch) {
        { ops.onNone() } noexcept -> std::same_as<void>;
        { ops.onIssued(seq) } noexcept -> std::same_as<void>;
        { ops.onResetDone(epoch) } noexcept -> std::same_as<void>;
      };

  static constexpr StepResult step(const State& state, const Event& event) noexcept {
    if (event.kind == EventKind::Advance) {
      State next = state;
      next.seq = state.seq.next();
      return StepResult{next, Effect{EffectKind::Issued, next.seq, next.epoch}};
    }
    State next{};
    next.epoch = state.epoch.next();
    return StepResult{next, Effect{EffectKind::ResetDone, next.seq, next.epoch}};
  }

  template <typename Ops>
    requires Handles<Ops>
  static constexpr void dispatchEffect(const Effect& effect, Ops& ops) noexcept {
    switch (effect.kind) {
      case EffectKind::None:
        ops.onNone();
        return;
      case EffectKind::Issued:
        ops.onIssued(effect.seq);
        return;
      case EffectKind::ResetDone:
        ops.onResetDone(effect.epoch);
        return;
    }
  }
};

struct IncompleteVoidOps {
  void onNone() noexcept {}
};

struct VoidMockOps {
  std::uint32_t noneCount = 0u;
  std::uint32_t issuedCount = 0u;
  std::uint32_t resetCount = 0u;
  dxmt9::formal::QuerySeq lastIssued{};
  dxmt9::formal::FrameEpoch lastResetEpoch{};

  constexpr void onNone() noexcept { ++noneCount; }
  constexpr void onIssued(dxmt9::formal::QuerySeq seq) noexcept {
    ++issuedCount;
    lastIssued = seq;
  }
  constexpr void onResetDone(dxmt9::formal::FrameEpoch epoch) noexcept {
    ++resetCount;
    lastResetEpoch = epoch;
  }
};

void testFormalFsmDomainTagsAndVoidEffect() {
  using dxmt9::formal::EffectHandlerFor;
  using dxmt9::formal::FormalFsm;
  using dxmt9::formal::FormalFsmModel;
  using dxmt9::formal::FrameEpoch;
  using dxmt9::formal::GpuWaterlineSeq;
  using dxmt9::formal::PresentSeq;
  using dxmt9::formal::ProducerSeq;
  using dxmt9::formal::QuerySeq;

  // Strong-typed domain SeqId aliases: size, triviality, and cross-domain non-convertibility.
  static_assert(sizeof(QuerySeq) == sizeof(std::uint64_t));
  static_assert(sizeof(PresentSeq) == sizeof(std::uint64_t));
  static_assert(sizeof(FrameEpoch) == sizeof(std::uint64_t));
  static_assert(std::is_trivially_copyable_v<QuerySeq>);
  static_assert(std::is_trivially_copyable_v<PresentSeq>);
  static_assert(std::is_trivially_copyable_v<FrameEpoch>);
  static_assert(!std::is_convertible_v<QuerySeq, ProducerSeq>);
  static_assert(!std::is_convertible_v<ProducerSeq, QuerySeq>);
  static_assert(!std::is_convertible_v<QuerySeq, GpuWaterlineSeq>);
  static_assert(!std::is_convertible_v<GpuWaterlineSeq, QuerySeq>);
  static_assert(!std::is_convertible_v<QuerySeq, PresentSeq>);
  static_assert(!std::is_convertible_v<PresentSeq, QuerySeq>);
  static_assert(!std::is_convertible_v<QuerySeq, FrameEpoch>);
  static_assert(!std::is_convertible_v<FrameEpoch, QuerySeq>);
  static_assert(!std::is_convertible_v<PresentSeq, ProducerSeq>);
  static_assert(!std::is_convertible_v<ProducerSeq, PresentSeq>);
  static_assert(!std::is_convertible_v<PresentSeq, GpuWaterlineSeq>);
  static_assert(!std::is_convertible_v<GpuWaterlineSeq, PresentSeq>);
  static_assert(!std::is_convertible_v<PresentSeq, FrameEpoch>);
  static_assert(!std::is_convertible_v<FrameEpoch, PresentSeq>);
  static_assert(!std::is_convertible_v<FrameEpoch, ProducerSeq>);
  static_assert(!std::is_convertible_v<ProducerSeq, FrameEpoch>);
  static_assert(!std::is_convertible_v<FrameEpoch, GpuWaterlineSeq>);
  static_assert(!std::is_convertible_v<GpuWaterlineSeq, FrameEpoch>);
  static_assert(!std::is_convertible_v<std::uint64_t, QuerySeq>);
  static_assert(!std::is_convertible_v<QuerySeq, std::uint64_t>);
  static_assert(!std::is_convertible_v<std::uint64_t, PresentSeq>);
  static_assert(!std::is_convertible_v<PresentSeq, std::uint64_t>);
  static_assert(!std::is_convertible_v<std::uint64_t, FrameEpoch>);
  static_assert(!std::is_convertible_v<FrameEpoch, std::uint64_t>);
  static_assert(!std::equality_comparable_with<QuerySeq, PresentSeq>);
  static_assert(!std::equality_comparable_with<PresentSeq, FrameEpoch>);
  static_assert(!std::equality_comparable_with<FrameEpoch, ProducerSeq>);

  constexpr QuerySeq q0{};
  constexpr QuerySeq q1 = q0.next();
  static_assert(q0.raw() == 0u && q1.raw() == 1u && q0 < q1);

  constexpr PresentSeq p5{5u};
  static_assert(p5.raw() == 5u && p5.next() == PresentSeq{6u});

  constexpr FrameEpoch e2{2u};
  static_assert(e2.raw() == 2u && e2.next() == FrameEpoch{3u});

  // Void-returning FormalFsm<VoidModel, VoidMockOps> model + encapsulated Reset event.
  static_assert(FormalFsmModel<VoidModel>);
  static_assert(!VoidModel::Handles<IncompleteVoidOps>);
  static_assert(!EffectHandlerFor<IncompleteVoidOps, VoidModel>);
  static_assert(EffectHandlerFor<VoidMockOps, VoidModel>);
  static_assert(std::is_same_v<decltype(std::declval<FormalFsm<VoidModel, VoidMockOps>&>().dispatch(
                                   std::declval<const VoidModel::Event&>())),
                               void>);

  FormalFsm<VoidModel, VoidMockOps> fsm{};
  fsm.dispatch(VoidModel::Event{VoidModel::EventKind::Advance});
  fsm.dispatch(VoidModel::Event{VoidModel::EventKind::Advance});
  check(fsm.state().seq == QuerySeq{2u} && fsm.state().epoch == FrameEpoch{0u},
        "void-effect FormalFsm advances QuerySeq through dispatch");
  check(fsm.ops().issuedCount == 2u && fsm.ops().lastIssued == QuerySeq{2u},
        "void-effect FormalFsm invokes onIssued with strong QuerySeq");

  fsm.dispatch(VoidModel::Event{VoidModel::EventKind::Reset});
  check(fsm.state().seq == QuerySeq{0u} && fsm.state().epoch == FrameEpoch{1u},
        "void-effect FormalFsm resets state via Reset event while advancing FrameEpoch");
  check(std::as_const(fsm).ops().resetCount == 1u &&
            std::as_const(fsm).ops().lastResetEpoch == FrameEpoch{1u} &&
            std::as_const(fsm).ops().noneCount == 0u,
        "void-effect FormalFsm records exact ResetDone effect");
}

}  // namespace

int main() {
  try {
    testDynamicDiscardSealsG0BeforeLockRename();
    testNoOverwriteKeepsOneGenerationAndChunk();
    testDynamicDefaultFlagsZeroSealsWithoutDiscard();
    testManagedWritableSealsBeforeUnlockUploadRename();
    testDiscardPlusNoOverwriteAndReadonlyDiscardDoNotSeal();
    testDynamicMirrorLockPlanPolicy();
    testDirectRingLockPlanPolicy();
    testDirectRingOutgoingSlabStampSeq();
    testValidEndAndStagedFlushPredicates();
    testPeStagedUploadAlignAndBounds();
    testPeDirectRingSlabLeaseLifecycle();
    testPeDirectRingWarmupProbePolicy();
    testFormalFsmDomainTagsAndVoidEffect();
  } catch (const TestFailure& error) {
    std::cerr << "pe_buffer_lock_order_spec failed: " << error.what() << '\n';
    return 1;
  }
  std::cout << "pe_buffer_lock_order_spec passed\n";
  return 0;
}
