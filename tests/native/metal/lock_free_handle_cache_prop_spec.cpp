#include "pe/state/d3d9_pe_const_shadow.hpp"
#include "pe/state/d3d9_pe_state_shadow.hpp"
#include "metal/state/dxmt9_direct_binding_shadow.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

using namespace dxmt9::core;
using namespace dxmt9::direct_wire;
using namespace dxmt9::resources;

void check(bool cond, const char* msg) {
  if (!cond) {
    throw std::runtime_error(msg);
  }
}

struct DummyRecord {
  std::uint64_t tag = 0;
  std::uint64_t lastUsedSeqId = 0;
  bool destroyPending = false;
};

using TestArena =
    dxmt9::resources::detail::HandleArena<DummyRecord,
                                          dxmt9::resources::detail::ResourceHandleKind::Buffer>;
using TestCache = HandleEncodeCache<DummyRecord>;

void testHandleCacheLifecycleAndAba() {
  TestArena arena;
  TestCache cache;
  check(arena.structureEpoch() == 0u, "arena starts at even epoch 0");

  const Handle h1 = arena.insert(DummyRecord{.tag = 101u, .lastUsedSeqId = 5u});
  check(static_cast<bool>(h1), "first insert succeeds");
  check((arena.structureEpoch() & 1u) == 0u, "epoch returns to even after insert");

  auto* r1 = arena.findCached(h1.value, cache);
  check(r1 && r1->tag == 101u, "initial lookup populates cache");
  check(cache.observedEpoch == arena.structureEpoch(), "cache synced to arena epoch");

  // Lock-free hit while epoch is unchanged.
  auto* r1Hit = arena.findCached(h1.value, cache);
  check(r1Hit == r1 && r1Hit->tag == 101u, "fast hit returns identical record pointer");

  // Update bumps epoch -> cache invalidates and sees mutated field.
  const std::uint64_t preUpdateEpoch = arena.structureEpoch();
  check(arena.update(h1.value, [](DummyRecord& rec) { rec.tag = 202u; }), "update succeeds");
  check(arena.structureEpoch() == preUpdateEpoch + 2u, "update advances epoch by 2");
  auto* r1Updated = arena.findCached(h1.value, cache);
  check(r1Updated && r1Updated->tag == 202u, "post-update lookup observes new tag");

  // Metadata-only updates (lastUsedSeqId / undefinedAspectMask) and no-op
  // pending destroy / reclaim sweeps must NOT bump structureEpoch_ or wipe
  // HandleEncodeCache entries.
  const std::uint64_t preMetaEpoch = arena.structureEpoch();
  const std::uint32_t preMetaGen = cache.cacheGen;
  check(arena.updateMetadata(h1.value, [](DummyRecord& rec) { rec.lastUsedSeqId = 6u; }),
        "updateMetadata succeeds");
  const std::array<Handle, 1> batchHandles{h1};
  check(arena.updateManyMetadata(batchHandles, [](DummyRecord& rec) { rec.lastUsedSeqId = 7u; }) ==
            1u,
        "updateManyMetadata succeeds");
  check(arena.structureEpoch() == preMetaEpoch, "metadata updates must not bump structureEpoch");
  auto* r1MetaHit = arena.findCached(h1.value, cache);
  check(r1MetaHit == r1Updated && r1MetaHit->lastUsedSeqId == 7u && cache.cacheGen == preMetaGen,
        "cache survives metadata updates without invalidation");

  // Mark destroy while GPU watermark has not passed -> still resolvable and
  // does NOT bump structureEpoch_ until actually reclaimed.
  bool reclaimed = false;
  check(arena.markDestroyAndTryReclaim(
            h1.value, 6u, [](const DummyRecord&) {}, &reclaimed),
        "markDestroy succeeds");
  check(!reclaimed, "in-flight record is not reclaimed early");
  check(arena.structureEpoch() == preMetaEpoch,
        "deferred markDestroy does not bump structureEpoch");
  check(arena.reclaimTrackedPending(6u, [](const DummyRecord&) {}) == 0u,
        "no-op reclaimTrackedPending returns 0");
  check(arena.structureEpoch() == preMetaEpoch,
        "no-op reclaimTrackedPending does not bump structureEpoch");
  auto* r1Pending = arena.findCached(h1.value, cache);
  check(r1Pending && r1Pending->destroyPending, "pending record remains visible");

  // Reclaim pending -> stale handle must return nullptr even through cache!
  const std::size_t freed = arena.reclaimTrackedPending(7u, [](const DummyRecord&) {});
  check(freed == 1u, "reclaimTrackedPending frees completed record");
  check(arena.structureEpoch() == preMetaEpoch + 2u,
        "reclaimTrackedPending bumps epoch on actual erase");
  check(arena.findCached(h1.value, cache) == nullptr, "stale handle returns nullptr after reclaim");

  // ABA: re-inserting reuses slot 0 with bumped generation; stale h1 still nullptr.
  const Handle h2 = arena.insert(DummyRecord{.tag = 303u, .lastUsedSeqId = 10u});
  check(static_cast<bool>(h2) && h2.value != h1.value, "re-insert bumps generation");
  check(arena.findCached(h1.value, cache) == nullptr, "old ABA handle stays nullptr");
  auto* r2 = arena.findCached(h2.value, cache);
  check(r2 && r2->tag == 303u, "new generation handle resolves cleanly");

  // Clear invalidates everything.
  arena.clear();
  check(arena.findCached(h2.value, cache) == nullptr, "clear invalidates cache");
}

void testConcurrentWriterEncodeReader() {
  TestArena arena;
  TestCache cache;
  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> activeHandle{0};
  std::atomic<std::uint64_t> activeExpectedTag{0};

  // Seed one handle that rotates its tag without destruction while other
  // slots are continuously inserted, stamped, destroyed, and reclaimed.
  const Handle stable = arena.insert(DummyRecord{.tag = 1u, .lastUsedSeqId = 1u});
  activeHandle.store(stable.value, std::memory_order_release);
  activeExpectedTag.store(1u, std::memory_order_release);

  std::thread writer([&]() {
    std::mt19937_64 rng(0x5eed1234u);
    std::vector<std::pair<Handle, std::uint64_t>> live;
    std::uint64_t seq = 2u;
    for (int iter = 0; iter < 4000; ++iter) {
      ++seq;
      if (iter % 16 == 0) {
        arena.update(stable.value, [seq](DummyRecord& r) { r.lastUsedSeqId = seq; });
      }
      if (live.size() < 64u && (rng() % 3u) != 0u) {
        const std::uint64_t tag = seq * 17u + (rng() & 0xffu);
        const Handle h = arena.insert(DummyRecord{.tag = tag, .lastUsedSeqId = seq});
        if (h) {
          live.emplace_back(h, seq);
        }
      } else if (!live.empty()) {
        const std::size_t idx = rng() % live.size();
        const auto [h, usedSeq] = live[idx];
        live[idx] = live.back();
        live.pop_back();
        arena.markDestroyAndTryReclaim(h.value, usedSeq, [](const DummyRecord&) {});
      }
      if (iter % 32 == 0) {
        arena.reclaimTrackedPending(seq, [](const DummyRecord&) {});
      }
    }
    stop.store(true, std::memory_order_release);
  });

  std::uint64_t checks = 0u;
  const std::uint64_t hVal = activeHandle.load(std::memory_order_acquire);
  const std::uint64_t expectedTag = activeExpectedTag.load(std::memory_order_acquire);
  while (!stop.load(std::memory_order_acquire) || checks < 1000u) {
    const auto* rec = arena.findCached(hVal, cache);
    check(rec != nullptr, "live stable handle must never resolve nullptr");
    check(rec->tag == expectedTag, "live stable handle tag must never corrupt");
    ++checks;
  }
  writer.join();
  check((arena.structureEpoch() & 1u) == 0u, "epoch ends even after writer exits");
}

void testRasterizerPerFieldDelta() {
  DirectBindingShadow shadow;
  // First bind in pass sets every sub-field.
  const auto d0 = shadow.decideRasterizerBindDelta(0u, 1u, 0u, 0u);
  check(d0.any() && d0.initClipWinding && d0.fillChanged && d0.cullChanged && d0.biasChanged,
        "initial rasterizer bind marks all fields");

  // Duplicate emits nothing.
  const auto d1 = shadow.decideRasterizerBindDelta(0u, 1u, 0u, 0u);
  check(!d1.any(), "identical rasterizer state emits nothing");

  // Fill-only change.
  const auto d2 = shadow.decideRasterizerBindDelta(1u, 1u, 0u, 0u);
  check(d2.any() && !d2.initClipWinding && d2.fillChanged && !d2.cullChanged && !d2.biasChanged,
        "fill-only change marks only fillChanged");

  // Cull-only change.
  const auto d3 = shadow.decideRasterizerBindDelta(1u, 2u, 0u, 0u);
  check(d3.any() && !d3.initClipWinding && !d3.fillChanged && d3.cullChanged && !d3.biasChanged,
        "cull-only change marks only cullChanged");

  // Depth/slope bias-only change.
  const auto d4 = shadow.decideRasterizerBindDelta(1u, 2u, 0x3f800000u, 0u);
  check(d4.any() && !d4.initClipWinding && !d4.fillChanged && !d4.cullChanged && d4.biasChanged,
        "bias-only change marks only biasChanged");

  // Pass reset invalidates all fields cleanly.
  shadow.resetPass();
  const auto d5 = shadow.decideRasterizerBindDelta(1u, 2u, 0x3f800000u, 0u);
  check(d5.any() && d5.initClipWinding && d5.fillChanged && d5.cullChanged && d5.biasChanged,
        "post-reset rasterizer bind re-emits all fields");
}

void testConstShadowBitmaskProperty() {
  std::mt19937 rng(0xc0a57u);
  ConstShadow shadow;
  std::array<bool, ConstShadow::kMaxRegisters> ref{};

  const auto verifyParity = [&]() {
    for (std::uint32_t i = 0u; i < ConstShadow::kMaxRegisters; ++i) {
      check(shadow.isDirty(i) == ref[i], "bitmask parity mismatch");
    }
    for (std::uint32_t s = 0u; s <= ConstShadow::kMaxRegisters; s += 31u) {
      for (std::uint32_t e = s; e <= ConstShadow::kMaxRegisters; e += 37u) {
        std::uint32_t expected = 0u;
        for (std::uint32_t i = s; i < e; ++i) {
          expected += ref[i] ? 1u : 0u;
        }
        check(shadow.countDirtyInRange(s, e) == expected, "countDirtyInRange mismatch");
      }
    }
  };

  // Probe word boundary transitions explicitly: 63/64, 127/128, 191/192, 255.
  for (std::uint32_t b : {0u, 63u, 64u, 127u, 128u, 191u, 192u, 255u}) {
    shadow.markDirty(b);
    ref[b] = true;
  }
  verifyParity();
  shadow.clear();
  ref.fill(false);
  verifyParity();

  for (int step = 0; step < 500; ++step) {
    const std::uint32_t a = rng() % ConstShadow::kMaxRegisters;
    const std::uint32_t b = rng() % (ConstShadow::kMaxRegisters + 1u);
    const std::uint32_t lo = std::min(a, b);
    const std::uint32_t hi = std::max(a, b);
    shadow.markDirtyRange(lo, hi);
    for (std::uint32_t i = lo; i < hi; ++i) {
      ref[i] = true;
    }
    if ((step % 5) == 0) {
      verifyParity();
    }
    if ((step % 17) == 0) {
      shadow.clear();
      ref.fill(false);
      verifyParity();
    }
  }
}

void testFixedStateMatrixRowMaskProperty() {
  constexpr std::size_t kRows = 16u;
  constexpr std::size_t kSlots = 32u;
  FixedStateMatrix<kRows, kSlots> mat;
  std::array<std::array<std::optional<std::uint32_t>, kSlots>, kRows> ref{};

  const auto checkMatrix = [&]() {
    std::uint32_t refCount = 0u;
    std::uint32_t expectedRowMask = 0u;
    std::unordered_map<std::uint64_t, std::uint32_t> expectedEntries;
    for (std::uint32_t r = 0u; r < kRows; ++r) {
      for (std::uint32_t c = 0u; c < kSlots; ++c) {
        std::uint32_t v = 0u;
        const bool got = mat.get(r, c, v);
        check(got == ref[r][c].has_value(), "FixedStateMatrix::get presence mismatch");
        if (ref[r][c].has_value()) {
          check(v == *ref[r][c], "FixedStateMatrix::get value mismatch");
          ++refCount;
          expectedRowMask |= (std::uint32_t{1} << r);
          expectedEntries.emplace((std::uint64_t(r) << 32) | c, *ref[r][c]);
        }
      }
    }
    check(mat.size() == refCount && mat.empty() == (refCount == 0u),
          "FixedStateMatrix size/empty mismatch");
    check(mat.nonEmptyRowMask == expectedRowMask, "FixedStateMatrix nonEmptyRowMask mismatch");

    std::unordered_map<std::uint64_t, std::uint32_t> visited;
    mat.forEach([&](std::uint32_t r, std::uint32_t c, std::uint32_t v) {
      visited.emplace((std::uint64_t(r) << 32) | c, v);
    });
    check(visited == expectedEntries, "FixedStateMatrix::forEach mismatch");
  };

  std::mt19937 rng(0xf17ed123u);
  for (int step = 0; step < 500; ++step) {
    const std::uint32_t op = rng() % 10u;
    const std::uint32_t r = rng() % kRows;
    const std::uint32_t c = rng() % kSlots;
    if (op < 5u) {
      const std::uint32_t v = rng();
      mat.set(r, c, v);
      ref[r][c] = v;
    } else if (op < 8u) {
      mat.erase(r, c);
      ref[r][c].reset();
    } else if (op == 8u) {
      std::uint32_t pr = 0u, pc = 0u, pv = 0u;
      const bool popped = mat.popFirst(pr, pc, pv);
      bool found = false;
      for (std::uint32_t rr = 0u; rr < kRows && !found; ++rr) {
        for (std::uint32_t cc = 0u; cc < kSlots; ++cc) {
          if (ref[rr][cc].has_value()) {
            check(popped && pr == rr && pc == cc && pv == *ref[rr][cc],
                  "popFirst returned unexpected entry");
            ref[rr][cc].reset();
            found = true;
            break;
          }
        }
      }
      if (!found) {
        check(!popped, "popFirst should fail on empty matrix");
      }
    } else {
      mat.clear();
      for (auto& row : ref) {
        for (auto& cell : row)
          cell.reset();
      }
    }
    checkMatrix();
  }
}

}  // namespace

int main() {
  testHandleCacheLifecycleAndAba();
  testConcurrentWriterEncodeReader();
  testRasterizerPerFieldDelta();
  testConstShadowBitmaskProperty();
  testFixedStateMatrixRowMaskProperty();
  std::cout << "lock_free_handle_cache_prop_spec: ALL PASSED\n";
  return 0;
}
