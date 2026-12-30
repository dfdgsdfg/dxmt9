#include "resources/policy/dxmt9_readback_staging_pool.hpp"
#include "resources/policy/dxmt9_resource_lifetime.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(std::string message) {
  throw TestFailure(std::move(message));
}

void check(bool condition, std::string_view message) {
  if (!condition) {
    fail(std::string(message));
  }
}

void resourceLifetimePredicateTruthTables() {
  std::size_t cases = 0;

  for (const bool destroyPending : {false, true}) {
    for (std::uint64_t lastUsed = 0; lastUsed <= 2; ++lastUsed) {
      for (std::uint64_t completed = 0; completed <= 2; ++completed) {
        const bool expected = destroyPending && lastUsed <= completed;
        check(dxmt9::resources::canReclaimRecord(destroyPending, lastUsed, completed) == expected,
              "ResourceLifetime FreeResource guard matches production predicate");
        ++cases;
      }
    }
  }

  for (const bool pending : {false, true}) {
    for (const bool retainedDestination : {false, true}) {
      check(dxmt9::resources::lifetime::pendingInitializerReferenceSafe(
                pending, retainedDestination) == (!pending || retainedDestination),
            "ResourceLifetime Initializer ownership guard matches production predicate");
      ++cases;
    }
  }

  check(cases == 22u, "resource lifetime truth-table domain remains exhaustive");
}

struct ArenaRecord {
  int identity = 0;
  bool destroyPending = false;
  std::uint64_t lastUsedSeqId = 0;
};

constexpr std::uint32_t handleSlot(std::uint64_t handle) noexcept {
  return static_cast<std::uint32_t>(handle & 0xffffffffull);
}

constexpr std::uint32_t handleGeneration(std::uint64_t handle) noexcept {
  return static_cast<std::uint32_t>((handle >> 32u) & 0x00ffffffull);
}

void handleArenaGenerationAndSlotAbaSafety() {
  using Arena =
      dxmt9::resources::detail::HandleArena<ArenaRecord,
                                            dxmt9::resources::detail::ResourceHandleKind::Buffer>;
  using WrongKindArena =
      dxmt9::resources::detail::HandleArena<ArenaRecord,
                                            dxmt9::resources::detail::ResourceHandleKind::Texture>;

  Arena arena;
  WrongKindArena wrongKindArena;
  const auto first = arena.insert(ArenaRecord{.identity = 11});
  const auto sibling = arena.insert(ArenaRecord{.identity = 22});
  check(first && sibling && first != sibling, "HandleArena issues distinct nonzero handles");
  check(arena.find(first.value) && arena.find(first.value)->identity == 11,
        "HandleArena resolves the exact first slot occupant");
  check(arena.find(sibling.value) && arena.find(sibling.value)->identity == 22,
        "HandleArena does not cross-alias sibling slots");
  check(wrongKindArena.find(first.value) == nullptr,
        "HandleArena rejects a handle encoded for another resource kind");

  check(arena.update(first.value,
                     [](ArenaRecord& record) {
                       record.destroyPending = true;
                       record.lastUsedSeqId = 2;
                     }),
        "HandleArena updates a live generation");
  std::size_t erased = 0;
  arena.reclaimCompleted(1, [&](const ArenaRecord&) { ++erased; });
  check(erased == 0u && arena.find(first.value) != nullptr,
        "HandleArena preserves a destroy-pending in-flight record");
  arena.reclaimCompleted(2, [&](const ArenaRecord& record) {
    check(record.identity == 11, "HandleArena reclaims the intended occupant");
    ++erased;
  });
  check(erased == 1u && arena.find(first.value) == nullptr,
        "HandleArena stale generation resolves null after reclaim");

  const auto replacement = arena.insert(ArenaRecord{.identity = 33});
  check(replacement && handleSlot(replacement.value) == handleSlot(first.value),
        "HandleArena deterministically reuses the released LIFO slot");
  check(handleGeneration(replacement.value) != handleGeneration(first.value),
        "HandleArena advances generation before slot reuse");
  check(arena.find(first.value) == nullptr,
        "HandleArena old generation never aliases the replacement");
  check(arena.find(replacement.value) && arena.find(replacement.value)->identity == 33,
        "HandleArena new generation resolves the replacement");
  check(arena.find(sibling.value) && arena.find(sibling.value)->identity == 22,
        "HandleArena slot reuse leaves the sibling mapping unchanged");
}

void handleArenaMarkDestroyAndReclaimTrackedPending() {
  using Arena =
      dxmt9::resources::detail::HandleArena<ArenaRecord,
                                            dxmt9::resources::detail::ResourceHandleKind::Surface>;

  Arena arena;
  const auto ready = arena.insert(ArenaRecord{.identity = 101, .lastUsedSeqId = 3});
  const auto inFlight = arena.insert(ArenaRecord{.identity = 102, .lastUsedSeqId = 8});
  const auto kept = arena.insert(ArenaRecord{.identity = 103, .lastUsedSeqId = 9});
  check(ready && inFlight && kept, "HandleArena tracked pending handles valid");

  std::size_t readyReclaimedCount = 0;
  bool wasReclaimed = false;
  check(arena.markDestroyAndTryReclaim(
            ready.value, 5,
            [&](const ArenaRecord& rec) {
              check(rec.identity == 101, "O(1) immediate reclaim sees right record");
              ++readyReclaimedCount;
            },
            &wasReclaimed) &&
            wasReclaimed && readyReclaimedCount == 1u,
        "HandleArena immediately reclaims record already behind completedSeqId");
  check(arena.find(ready.value) == nullptr && !arena.hasPendingDestroy(),
        "HandleArena has no pending list entry after immediate reclaim");

  std::size_t deferredReclaimedCount = 0;
  wasReclaimed = true;
  check(arena.markDestroyAndTryReclaim(
            inFlight.value, 5, [&](const ArenaRecord&) { ++deferredReclaimedCount; },
            &wasReclaimed) &&
            !wasReclaimed && deferredReclaimedCount == 0u && arena.hasPendingDestroy(),
        "HandleArena tracks in-flight destroy without immediate reclaim");

  // Duplicate mark keeps a single pending slot and still preserves it before watermark.
  check(arena.markDestroyAndTryReclaim(
            inFlight.value, 5, [&](const ArenaRecord&) { ++deferredReclaimedCount; },
            &wasReclaimed) &&
            !wasReclaimed,
        "Duplicate markDestroyAndTryReclaim preserves pending record");

  arena.reclaimTrackedPending(7, [&](const ArenaRecord&) { ++deferredReclaimedCount; });
  check(deferredReclaimedCount == 0u && arena.hasPendingDestroy() &&
            arena.find(inFlight.value) != nullptr,
        "reclaimTrackedPending keeps record before completedSeqId reaches lastUsedSeqId");

  arena.reclaimTrackedPending(8, [&](const ArenaRecord& rec) {
    check(rec.identity == 102, "reclaimTrackedPending frees tracked occupant");
    ++deferredReclaimedCount;
  });
  check(deferredReclaimedCount == 1u && !arena.hasPendingDestroy() &&
            arena.find(inFlight.value) == nullptr && arena.find(kept.value) != nullptr,
        "reclaimTrackedPending clears pending state cleanly and preserves live sibling");
}

}  // namespace

void readbackStagingPoolTableLifecycleAndBounds() {
  using dxmt9::resources::kReadbackStagingMaxPooledBytes;
  using dxmt9::resources::kReadbackStagingMaxSlots;
  using dxmt9::resources::kReadbackStagingMaxTotalBytes;
  using dxmt9::resources::kReadbackStagingMinSlotBytes;
  using dxmt9::resources::ReadbackSourceResidencyMode;
  using dxmt9::resources::ReadbackStagingAcquireKind;
  using dxmt9::resources::ReadbackStagingPoolTable;
  using dxmt9::resources::ReadbackStagingSlotState;

  // 1) FFXI 1 KiB repeated readbacks reuse a single 4 KiB slot.
  {
    ReadbackStagingPoolTable table;
    auto p0 = table.planAcquire(1024u, 0u);
    check(p0.kind == ReadbackStagingAcquireKind::AllocateSlot, "first 1 KiB allocates slot");
    check(p0.bucketBytes == kReadbackStagingMinSlotBytes, "1 KiB rounds up to 4 KiB");
    table.release(p0.slotIndex, 1u, true);
    for (std::uint64_t seq = 2u; seq <= 16u; ++seq) {
      auto p = table.planAcquire(1024u, seq - 1u);
      check(p.kind == ReadbackStagingAcquireKind::ReuseSlot && p.slotIndex == p0.slotIndex,
            "repeated 1 KiB readbacks reuse the single pooled slot");
      table.release(p.slotIndex, seq, true);
    }
    const auto st = table.stats();
    check(st.misses == 1u && st.hits == 15u && st.transientFallbacks == 0u && st.liveSlots == 1u &&
              st.liveBytes == kReadbackStagingMinSlotBytes,
          "FFXI 1 KiB hit/miss/live stats match");
  }

  // 2) 2x bucket reuse vs >2x isolation and oversized (>4 MiB) transient fallback.
  {
    ReadbackStagingPoolTable table;
    auto p8k = table.planAcquire(8192u, 0u);
    check(p8k.kind == ReadbackStagingAcquireKind::AllocateSlot && p8k.bucketBytes == 8192u,
          "8 KiB allocates 8 KiB slot");
    table.release(p8k.slotIndex, 1u, true);

    auto p4k = table.planAcquire(4096u, 1u);
    check(p4k.kind == ReadbackStagingAcquireKind::ReuseSlot && p4k.slotIndex == p8k.slotIndex,
          "4 KiB reuses 8 KiB slot (within 2x bound)");
    table.release(p4k.slotIndex, 2u, true);

    auto p1k = table.planAcquire(1024u, 2u);
    check(p1k.kind == ReadbackStagingAcquireKind::ReuseSlot && p1k.slotIndex == p8k.slotIndex,
          "1 KiB bucket (4 KiB) reuses 8 KiB slot (within 2x bound)");
    table.release(p1k.slotIndex, 3u, true);

    auto p32k = table.planAcquire(32768u, 3u);
    check(p32k.kind == ReadbackStagingAcquireKind::AllocateSlot && p32k.slotIndex != p8k.slotIndex,
          "32 KiB allocates separate slot");
    table.release(p32k.slotIndex, 4u, true);

    // 4 KiB must NOT reuse 32 KiB (32 KiB > 2 * 4 KiB); it must pick 8 KiB.
    auto p4kAgain = table.planAcquire(4096u, 4u);
    check(p4kAgain.kind == ReadbackStagingAcquireKind::ReuseSlot &&
              p4kAgain.slotIndex == p8k.slotIndex,
          "4 KiB skips 32 KiB (>2x) and reuses 8 KiB");
    table.release(p4kAgain.slotIndex, 5u, true);

    auto pOver = table.planAcquire(kReadbackStagingMaxPooledBytes + 1u, 5u);
    check(pOver.kind == ReadbackStagingAcquireKind::TransientFallback,
          "oversized >4 MiB falls back to transient");
    auto pZero = table.planAcquire(0u, 5u);
    check(pZero.kind == ReadbackStagingAcquireKind::TransientFallback,
          "0-byte request falls back to transient");
  }

  // 3) LRU eviction under 4-slot and 8 MiB caps.
  {
    ReadbackStagingPoolTable table;
    std::array<std::uint32_t, 4> slots{};
    const std::array<std::uint64_t, 4> sizes{4096u, 16384u, 65536u, 262144u};
    for (std::size_t i = 0u; i < 4u; ++i) {
      auto p = table.planAcquire(sizes[i], i);
      check(p.kind == ReadbackStagingAcquireKind::AllocateSlot, "fill 4-slot pool");
      slots[i] = p.slotIndex;
      table.release(p.slotIndex, i + 1u, true);
    }
    auto p5 = table.planAcquire(1048576u, 10u);
    check(p5.kind == ReadbackStagingAcquireKind::AllocateSlot && p5.evictedSlots.count == 1u &&
              p5.evictedSlots.items[0] == slots[0],
          "5th distinct bucket evicts oldest idle LRU slot");
    table.release(p5.slotIndex, 11u, true);

    // Byte-cap eviction: two concurrently held 4 MiB slots fill the 8 MiB cap;
    // once released in order (b1 older than b2), a 4 KiB request evicts b1.
    ReadbackStagingPoolTable byteTable;
    auto b1 = byteTable.planAcquire(kReadbackStagingMaxPooledBytes, 0u);
    auto b2 = byteTable.planAcquire(kReadbackStagingMaxPooledBytes, 0u);
    byteTable.release(b1.slotIndex, 1u, true);
    byteTable.release(b2.slotIndex, 2u, true);
    check(byteTable.stats().liveBytes == kReadbackStagingMaxTotalBytes, "two 4 MiB hit 8 MiB cap");
    auto b3 = byteTable.planAcquire(4096u, 2u);
    check(b3.kind == ReadbackStagingAcquireKind::AllocateSlot && b3.evictedSlots.count == 1u &&
              b3.evictedSlots.items[0] == b1.slotIndex,
          "4 KiB after two 4 MiB evicts oldest LRU slot");
    byteTable.release(b3.slotIndex, 3u, true);
  }

  // 4) Fail-closed retirement & waterline reclaim, plus 5-way concurrent transient fallback.
  {
    ReadbackStagingPoolTable table;
    auto p = table.planAcquire(1024u, 0u);
    table.release(p.slotIndex, 5u, false);
    check(table.slotState(p.slotIndex) == ReadbackStagingSlotState::Retired,
          "incomplete submitted release retires slot fail-closed");
    check(table.hasRetired(), "hasRetired reflects retired slot");

    ReadbackStagingPoolTable::SlotIndexList reclaimed{};
    table.reclaimRetired(4u, reclaimed);
    check(
        reclaimed.count == 0u && table.slotState(p.slotIndex) == ReadbackStagingSlotState::Retired,
        "cannot reclaim retired slot before GPU waterline");
    table.reclaimRetired(5u, reclaimed);
    check(reclaimed.count == 1u && reclaimed.items[0] == p.slotIndex && !table.hasRetired(),
          "reclaims retired slot once GPU waterline passes");

    std::array<std::uint32_t, kReadbackStagingMaxSlots> held{};
    for (std::uint32_t i = 0u; i < kReadbackStagingMaxSlots; ++i) {
      auto h = table.planAcquire(1024u, 10u);
      check(h.kind == ReadbackStagingAcquireKind::AllocateSlot, "concurrent checkout fills slot");
      held[i] = h.slotIndex;
    }
    auto fifth = table.planAcquire(1024u, 10u);
    check(fifth.kind == ReadbackStagingAcquireKind::TransientFallback,
          "5th concurrent checkout falls back to transient without evicting live slots");

    table.abortAllocation(held[0]);
    check(table.slotState(held[0]) == ReadbackStagingSlotState::Empty,
          "abortAllocation restores slot to Empty");
    check(table.stats().liveSlots == kReadbackStagingMaxSlots - 1u,
          "abortAllocation decrements live slot count");

    ReadbackStagingPoolTable::SlotIndexList purged{};
    table.purgeAll(purged);
    check(purged.count == kReadbackStagingMaxSlots - 1u && table.stats().liveSlots == 0u &&
              table.stats().liveBytes == 0u,
          "purgeAll returns all occupied slots and zeroes budget counters");
  }

  // 5) Source residency mode classification sanity.
  check(dxmt9::resources::classifyReadbackSourceResidencyMode(false, false, false, false, false) ==
            ReadbackSourceResidencyMode::StaticDirect,
        "standalone surface uses StaticDirect");
  check(dxmt9::resources::classifyReadbackSourceResidencyMode(true, false, true, true, true) ==
            ReadbackSourceResidencyMode::StaticHeap,
        "heap-backed mip0 alias uses StaticHeap");
  check(dxmt9::resources::classifyReadbackSourceResidencyMode(true, false, false, false, false) ==
            ReadbackSourceResidencyMode::TransientView,
        "subresource view alias uses TransientView");
}

int main() {
  try {
    resourceLifetimePredicateTruthTables();
    handleArenaGenerationAndSlotAbaSafety();
    handleArenaMarkDestroyAndReclaimTrackedPending();
    readbackStagingPoolTableLifecycleAndBounds();
  } catch (const TestFailure& failure) {
    std::cerr << "resource_lifetime_spec failed: " << failure.what() << '\n';
    return 1;
  } catch (const std::exception& ex) {
    std::cerr << "resource_lifetime_spec unexpected exception: " << ex.what() << '\n';
    return 1;
  }
  std::cout << "resource_lifetime_spec passed\n";
  return 0;
}
