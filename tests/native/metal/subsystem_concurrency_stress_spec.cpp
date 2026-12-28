// SPDX-License-Identifier: LGPL-2.1-or-later
// Real 4-thread concurrency stress hunter for Area 5 lock-free / concurrent
// PE & resource primitives:
//   - DualComLifetime (64-bit packed CAS public/private COM refcounts)
//   - ContainerSubresourceTable (lock-free inline slots + mutex overflow)
//   - LevelSurfaceCache (concurrent find/store with pointer stability)
//   - SegmentedImmutableSlotTable (single-writer append + concurrent lock-free readers)

#include "pe/lifetime/d3d9_pe_dual_com_lifetime.hpp"
#include "pe/resources/d3d9_pe_level_surface_cache.hpp"
#include "resources/policy/dxmt9_segmented_slot_table.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace {

using dxmt9::d3d9::pe::ContainerSubresourceTable;
using dxmt9::d3d9::pe::DualComAction;
using dxmt9::d3d9::pe::DualComLifetime;
using dxmt9::d3d9::pe::LevelSurfaceCache;
using dxmt9::detail::SegmentedImmutableSlotTable;

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "subsystem_concurrency_stress_spec failed: %s\n", msg);
    std::abort();
  }
}

void runDualComConcurrencyStress(std::uint64_t itersPerThread) {
  // Hold a permanent base private ref while 4 threads hammer public/private
  // acquire/release concurrently, then release the base ref and verify exact
  // terminal destruction + balanced parent edges.
  DualComLifetime lifetime(1u, 1u);
  std::atomic<std::int64_t> parentEdgeBalance{1};
  std::atomic<std::uint64_t> destroyCount{0u};

  std::array<std::thread, 4> workers;
  for (std::size_t t = 0u; t < workers.size(); ++t) {
    workers[t] = std::thread([&, t] {
      for (std::uint64_t i = 0u; i < itersPerThread; ++i) {
        if (((i + t) & 1u) == 0u) {
          const auto acq = lifetime.transition(DualComAction::AcquirePublic);
          if (acq.acquireParents) parentEdgeBalance.fetch_add(1, std::memory_order_acq_rel);
          const auto rel = lifetime.transition(DualComAction::ReleasePublic);
          if (rel.releaseParents) parentEdgeBalance.fetch_sub(1, std::memory_order_acq_rel);
          if (rel.destroy) destroyCount.fetch_add(1u, std::memory_order_relaxed);
        } else {
          (void)lifetime.transition(DualComAction::AcquirePrivate);
          if (!lifetime.tryReleasePrivateNonTerminal()) {
            const auto rel = lifetime.transition(DualComAction::ReleasePrivate);
            if (rel.destroy) destroyCount.fetch_add(1u, std::memory_order_relaxed);
          }
        }
      }
    });
  }
  for (auto& w : workers)
    w.join();

  require(destroyCount.load() == 0u, "object destroyed prematurely while base refs held");
  require(lifetime.publicRefs() == 1u && lifetime.privateRefs() == 1u,
          "DualComLifetime refcount imbalance after concurrent churn");

  const auto relPub = lifetime.transition(DualComAction::ReleasePublic);
  if (relPub.releaseParents) parentEdgeBalance.fetch_sub(1, std::memory_order_acq_rel);
  require(relPub.releaseParents && !relPub.destroy, "public release should release parent only");
  require(parentEdgeBalance.load() == 0, "unbalanced parent acquire/release edges");

  require(!lifetime.tryReleasePrivateNonTerminal(), "final private ref must signal terminal");
  const auto relPriv = lifetime.transition(DualComAction::ReleasePrivate);
  require(relPriv.destroy && lifetime.publicRefs() == 0u && lifetime.privateRefs() == 0u,
          "final private release must destroy cleanly");
}

void runSubresourceAndCacheConcurrencyStress(std::uint64_t itersPerThread) {
  struct Sub {
    std::uint32_t id;
  };
  ContainerSubresourceTable<Sub, 16u> subTable;
  LevelSurfaceCache<std::uint64_t> levelCache;
  std::atomic<std::uint64_t> created{0u};
  std::atomic<std::uint64_t> destroyed{0u};

  constexpr std::uint32_t kIndices = 32u;  // 0..15 inline + 16..31 overflow
  std::array<std::atomic<Sub*>, kIndices> observedPtrs{};
  for (auto& p : observedPtrs)
    p.store(nullptr, std::memory_order_relaxed);

  std::array<std::thread, 4> workers;
  for (std::size_t t = 0u; t < workers.size(); ++t) {
    workers[t] = std::thread([&, t] {
      for (std::uint64_t i = 0u; i < itersPerThread; ++i) {
        const std::uint32_t idx = static_cast<std::uint32_t>((i * 7u + t * 5u) % kIndices);
        Sub* ptr = subTable.getOrCreate(
            idx,
            [&]() noexcept -> Sub* {
              created.fetch_add(1u, std::memory_order_relaxed);
              return new Sub{idx};
            },
            [&](Sub* p) noexcept {
              destroyed.fetch_add(1u, std::memory_order_relaxed);
              delete p;
            });
        require(ptr != nullptr && ptr->id == idx, "subresource pointer invalid");
        Sub* expected = nullptr;
        if (!observedPtrs[idx].compare_exchange_strong(expected, ptr, std::memory_order_acq_rel)) {
          require(expected == ptr, "ContainerSubresourceTable returned non-canonical pointer");
        }

        const std::uint64_t expectedVal = 0xabcd0000ull + idx;
        if (const auto* found = levelCache.find(idx)) {
          require(*found == expectedVal, "LevelSurfaceCache value mismatch on find");
        } else {
          const auto* stored = levelCache.store(idx, expectedVal);
          require(stored != nullptr && *stored == expectedVal,
                  "LevelSurfaceCache value mismatch on store");
        }
      }
    });
  }
  for (auto& w : workers)
    w.join();

  subTable.destroyAll([&](Sub* p) noexcept {
    destroyed.fetch_add(1u, std::memory_order_relaxed);
    delete p;
  });
  require(created.load() == destroyed.load() && created.load() == kIndices,
          "ContainerSubresourceTable create/destroy leak or mismatch");

  std::size_t released = 0u;
  levelCache.releaseAll([&](std::uint64_t&) { ++released; });
  require(released == kIndices && levelCache.resolvedCount() == 0u,
          "LevelSurfaceCache releaseAll count mismatch");
}

void runSegmentedSlotTableConcurrencyStress(std::uint64_t totalEntries) {
  SegmentedImmutableSlotTable<std::uint64_t, 32u, std::uint16_t> table;
  const std::uint64_t cap = std::min<std::uint64_t>(totalEntries, 4096u);
  std::atomic<bool> writerDone{false};

  // 3 concurrent lock-free readers hammering lookup() while 1 writer appends across segments.
  std::array<std::thread, 3> readers;
  for (std::size_t r = 0u; r < readers.size(); ++r) {
    readers[r] = std::thread([&, r] {
      std::uint64_t step = r + 1u;
      while (!writerDone.load(std::memory_order_acquire)) {
        const std::size_t sz = table.size();
        if (sz == 0u) continue;
        const std::uint16_t idx = static_cast<std::uint16_t>((step * 131u) % sz);
        const std::uint64_t* val = table.lookup(idx);
        require(val != nullptr && *val == (0x1234567800000000ull | idx),
                "SegmentedImmutableSlotTable reader observed torn or missing published slot");
        ++step;
      }
    });
  }

  for (std::uint64_t i = 0u; i < cap; ++i) {
    const auto idx = table.append(0x1234567800000000ull | i);
    require(idx.has_value() && *idx == i, "SegmentedImmutableSlotTable append index mismatch");
  }
  writerDone.store(true, std::memory_order_release);
  for (auto& r : readers)
    r.join();

  require(table.size() == cap, "SegmentedImmutableSlotTable final size mismatch");
  for (std::uint64_t i = 0u; i < cap; ++i) {
    const auto* val = table.lookup(static_cast<std::uint16_t>(i));
    require(val != nullptr && *val == (0x1234567800000000ull | i),
            "SegmentedImmutableSlotTable final verify mismatch");
  }
}

void runDualComParentEdgeConcurrencyStress(std::uint64_t itersPerThread) {
  DualComLifetime first(0u, 1u);
  const auto acquired = first.acquirePublicWithParents([&]() noexcept {
    require(first.publicRefs() == 0u, "public reference visible before parent acquisition");
    require(first.tryReleasePrivateNonTerminal(), "parent acquisition needs a temporary pin");
  });
  require(acquired == 1u && first.privateRefs() == 0u, "parent acquisition leaked a pin");
  bool destroyed = false;
  first.releasePublicWithParents([]() noexcept {}, [&]() noexcept { destroyed = true; });
  require(destroyed, "final public release must destroy after pin handoff");

  // Exercise concurrent 0<->1 public parent-edge transitions alongside private
  // acquire/release and a reentrant private-release during releaseParents.
  DualComLifetime lifetime(0u, 2u);
  std::atomic<std::int64_t> parentRefs{0};
  std::atomic<std::uint64_t> destroyCount{0u};
  std::atomic<std::uint64_t> acquireEdgeCount{0u};
  std::atomic<std::uint64_t> releaseEdgeCount{0u};
  std::atomic<bool> violatedInvariant{false};

  std::array<std::thread, 4> workers;
  for (std::size_t t = 0u; t < workers.size(); ++t) {
    workers[t] = std::thread([&, t] {
      for (std::uint64_t i = 0u; i < itersPerThread; ++i) {
        if (((i + t) & 1u) == 0u) {
          // Each thread pairs its own acquire with its own release, so while
          // this thread holds a public ref, parentRefs must be strictly > 0.
          (void)lifetime.acquirePublicWithParents([&]() noexcept {
            const auto prev = parentRefs.fetch_add(1, std::memory_order_acq_rel);
            if (prev != 0) violatedInvariant.store(true, std::memory_order_release);
            acquireEdgeCount.fetch_add(1u, std::memory_order_relaxed);
          });
          if (parentRefs.load(std::memory_order_acquire) != 1) {
            violatedInvariant.store(true, std::memory_order_release);
          }
          (void)lifetime.releasePublicWithParents(
              [&]() noexcept {
                const auto prev = parentRefs.fetch_sub(1, std::memory_order_acq_rel);
                if (prev != 1) violatedInvariant.store(true, std::memory_order_release);
                releaseEdgeCount.fetch_add(1u, std::memory_order_relaxed);
              },
              [&]() noexcept { destroyCount.fetch_add(1u, std::memory_order_relaxed); });
        } else {
          (void)lifetime.transition(DualComAction::AcquirePrivate);
          if (!lifetime.tryReleasePrivateNonTerminal()) {
            const auto rel = lifetime.transition(DualComAction::ReleasePrivate);
            if (rel.destroy) destroyCount.fetch_add(1u, std::memory_order_relaxed);
          }
        }
      }
    });
  }
  for (auto& w : workers)
    w.join();

  require(!violatedInvariant.load(std::memory_order_acquire),
          "DualComLifetime parent edge underflow or missing hold during public ref");
  require(destroyCount.load() == 0u,
          "DualComLifetime parent-edge stress destroyed object while private refs held");
  require(parentRefs.load(std::memory_order_acquire) == 0,
          "DualComLifetime parentRefs leaked after concurrent 0<->1 churn");
  require(acquireEdgeCount.load() == releaseEdgeCount.load(),
          "DualComLifetime acquire/release parent edge count mismatch");

  // Reentrant private release inside releaseParents must NOT destroy before
  // releasePublicWithParents returns and releases its parent-edge lock.
  DualComLifetime reentrant(1u, 1u);
  bool reentrantDestroyedEarly = false;
  bool reentrantDestroyedAtEnd = false;
  std::int64_t reentrantParent = 1;
  (void)reentrant.releasePublicWithParents(
      [&]() noexcept {
        --reentrantParent;
        if (!reentrant.tryReleasePrivateNonTerminal()) {
          const auto rel = reentrant.transition(DualComAction::ReleasePrivate);
          reentrantDestroyedEarly = rel.destroy;
        }
      },
      [&]() noexcept { reentrantDestroyedAtEnd = true; });
  require(reentrantParent == 0 && !reentrantDestroyedEarly && reentrantDestroyedAtEnd,
          "reentrant private release during releaseParents must defer destruction");
  require(reentrant.publicRefs() == 0u && reentrant.privateRefs() == 0u,
          "reentrant DualComLifetime must end at (0, 0)");
}

}  // namespace

int main(int argc, char** argv) {
  std::uint64_t iters = 5000u;
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::strcmp(argv[i], "--iters") == 0) {
      iters = std::strtoull(argv[i + 1], nullptr, 10);
      if (iters < 100u) iters = 100u;
    }
  }
  runDualComConcurrencyStress(iters);
  runDualComParentEdgeConcurrencyStress(iters);
  runSubresourceAndCacheConcurrencyStress(iters);
  runSegmentedSlotTableConcurrencyStress(iters);
  std::printf("subsystem_concurrency_stress_spec ok (iters=%llu)\n",
              static_cast<unsigned long long>(iters));
  return 0;
}
