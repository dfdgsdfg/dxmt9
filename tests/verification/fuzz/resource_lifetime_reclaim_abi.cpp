// SPDX-License-Identifier: LGPL-2.1-or-later
#include "resource_lifetime_reclaim_abi.h"

#include "provider/wire/device_c_low4gb_pool.hpp"
#include "resources/policy/dxmt9_mark_reclaim_predicates.hpp"
#include "resources/policy/dxmt9_resource_lifetime.hpp"
#include "wire/d3d9_lock_flags.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>

namespace {

thread_local bool measuring = false;
thread_local uint64_t allocations = 0;

struct AllocMeasureGuard {
  explicit AllocMeasureGuard(bool enable) noexcept {
    allocations = 0;
    measuring = enable;
  }
  ~AllocMeasureGuard() noexcept { measuring = false; }
};

constexpr size_t kNumSlots = 16u;

struct TrackedResource {
  bool alive = false;
  bool destroyPending = false;
  bool pendingInitUpload = false;
  bool retainedDestination = false;
  uint64_t lastUsedSeqId = 0;
  uint64_t allocatedBlockCap = 0;
  uint64_t blockToken = 0;
};

}  // namespace

void* operator new(size_t n) {
  if (measuring) ++allocations;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc{};
}
void* operator new[](size_t n) {
  return ::operator new(n);
}
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete[](void* p) noexcept {
  std::free(p);
}
void operator delete(void* p, size_t) noexcept {
  std::free(p);
}
void operator delete[](void* p, size_t) noexcept {
  std::free(p);
}

Dxmt9ResourceLifetimeResult dxmt9_ephyra_resource_lifetime_reclaim(
    const Dxmt9ResourceLifetimeCommand* commands, size_t count) {
  Dxmt9ResourceLifetimeResult res{};
  using Pool = dxmt9::d3d9::devicec::Low4GBBlockPool<uint64_t>;
  Pool pool;

  // Pre-warm every bucket vector capacity up to kMaxBlocksPerBucket so steady-state
  // recycling/eviction performs zero heap allocations.
  for (size_t cap = Pool::kMinBucketBytes; cap <= Pool::kMaxBucketBytes; cap <<= 1) {
    for (size_t k = 0; k < Pool::kMaxBlocksPerBucket; ++k) {
      (void)pool.tryRelease(cap, k + 1u);
    }
    for (size_t k = 0; k < Pool::kMaxBlocksPerBucket; ++k) {
      (void)pool.tryAcquire(cap);
    }
  }
  Pool warmBaseline{};
  // Reset pool metrics using a fresh pre-warmed state by recreating or tracking delta:
  const size_t baseHits = pool.hits();
  const size_t baseMisses = pool.misses();
  const size_t baseEvictions = pool.evictions();
  (void)warmBaseline;

  std::array<TrackedResource, kNumSlots> slots{};
  for (size_t s = 0; s < kNumSlots; ++s) {
    slots[s].alive = true;
  }

  uint64_t nextSeq = 1u;
  uint64_t completedSeq = 0u;
  uint64_t liveRefBlocks = 0u;
  uint64_t nextToken = 100u;

  size_t refPoolBytes = 0u;
  std::array<size_t, Pool::kNumBuckets> refBucketCounts{};

  auto fail = [&](uint32_t err, size_t step) {
    pool.releaseAll([](uint64_t&) {});
    res.error = err;
    res.failed_step = static_cast<uint32_t>(step);
    res.warm_heap_allocs = allocations;
    return res;
  };

  AllocMeasureGuard measure(true);

  for (size_t i = 0; i < count; ++i) {
    const auto& cmd = commands[i];
    res.steps += 1u;

    switch (cmd.op) {
      case 0u: {
        // Initializer upload / LockScopeRefinement destination check
        if (cmd.slot >= kNumSlots) return fail(1u, i);
        auto& r = slots[cmd.slot];
        if (!r.alive) {
          r = TrackedResource{};
          r.alive = true;
        }
        const bool pendingUpload = (cmd.flags & 1u) != 0u;
        const bool retained = (cmd.flags & 2u) != 0u;
        const bool safe =
            dxmt9::resources::lifetime::pendingInitializerReferenceSafe(pendingUpload, retained);
        if (pendingUpload && !retained && safe) return fail(2u, i);
        if ((!pendingUpload || retained) && !safe) return fail(2u, i);
        if (safe) {
          r.pendingInitUpload = pendingUpload;
          r.retainedDestination = retained;
        }
        // Live D3D9 lock-flag normalization check (NoOverwriteByteRange / R-VERIF-20.4)
        std::uint32_t rawLockFlags = 0u;
        if ((cmd.flags & 4u) != 0u) rawLockFlags |= dxmt9::d3d9::kD3DLockReadOnly;
        if ((cmd.flags & 8u) != 0u) rawLockFlags |= dxmt9::d3d9::kD3DLockNoOverwrite;
        if ((cmd.flags & 16u) != 0u) rawLockFlags |= dxmt9::d3d9::kD3DLockDiscard;
        const std::uint32_t normFlags = dxmt9::d3d9::normalizeD3d9LockFlags(rawLockFlags);
        const bool hasReadOnly = (rawLockFlags & dxmt9::d3d9::kD3DLockReadOnly) != 0u;
        const bool hasNoOverwrite = (rawLockFlags & dxmt9::d3d9::kD3DLockNoOverwrite) != 0u;
        const bool hasDiscard = (rawLockFlags & dxmt9::d3d9::kD3DLockDiscard) != 0u;
        if ((hasReadOnly || hasNoOverwrite) && (normFlags & dxmt9::d3d9::kD3DLockDiscard) != 0u) {
          return fail(3u, i);
        }
        const auto intent = dxmt9::d3d9::classifyD3d9BufferLock(rawLockFlags);
        const bool needsFlush = dxmt9::d3d9::d3d9BufferLockRequiresHazardFlush(rawLockFlags);
        if (hasReadOnly && (intent != dxmt9::d3d9::BufferLockIntent::ReadOnly || needsFlush)) {
          return fail(3u, i);
        }
        if (!hasReadOnly && hasNoOverwrite &&
            (intent != dxmt9::d3d9::BufferLockIntent::NoOverwrite || needsFlush)) {
          return fail(3u, i);
        }
        if (!hasReadOnly && !hasNoOverwrite && hasDiscard &&
            (intent != dxmt9::d3d9::BufferLockIntent::Discard || !needsFlush)) {
          return fail(3u, i);
        }
        res.init_checks += 1u;
        break;
      }
      case 1u: {
        // Mark resource used by GPU chunk (monotonic markStampUpper)
        if (cmd.slot >= kNumSlots) return fail(1u, i);
        auto& r = slots[cmd.slot];
        if (!r.alive || r.destroyPending) break;
        const uint64_t candidate = nextSeq + (cmd.size % 8u);
        const uint64_t prev = r.lastUsedSeqId;
        const uint64_t next = dxmt9::resources::markStampUpper(prev, candidate);
        if (next < prev || next < candidate) return fail(4u, i);
        r.lastUsedSeqId = next;
        if (candidate >= nextSeq) nextSeq = candidate + 1u;
        res.marks += 1u;
        break;
      }
      case 2u: {
        // Request destruction & clear initializer pending upload if retired
        if (cmd.slot >= kNumSlots) return fail(1u, i);
        auto& r = slots[cmd.slot];
        if (!r.alive) break;
        r.destroyPending = true;
        if ((cmd.flags & 1u) != 0u) {
          r.pendingInitUpload = false;
        }
        break;
      }
      case 3u: {
        // Advance completed GPU waterline
        const uint64_t delta = (cmd.size % 16u) + 1u;
        completedSeq += delta;
        if (completedSeq > nextSeq + 1000u) completedSeq = nextSeq + 1000u;
        break;
      }
      case 4u: {
        // Check / execute ProducerMarkReclaim!CanReclaimRecord
        if (cmd.slot >= kNumSlots) return fail(1u, i);
        auto& r = slots[cmd.slot];
        const bool canReclaim =
            dxmt9::resources::canReclaimRecord(r.destroyPending, r.lastUsedSeqId, completedSeq);
        const bool expected = r.destroyPending && (r.lastUsedSeqId <= completedSeq);
        if (canReclaim != expected) return fail(5u, i);
        if (canReclaim && r.alive && !r.pendingInitUpload) {
          r.alive = false;
          r.destroyPending = false;
          r.retainedDestination = false;
          res.reclaims += 1u;
        }
        break;
      }
      case 5u: {
        // Offer block to Low4GBBlockPool (tryRelease)
        const size_t rawSize = static_cast<size_t>(cmd.size);
        const size_t cap = Pool::bucketCapacityFor(rawSize);
        if (cap == 0u) {
          // Verify non-poolable release fails & bumps evictions
          const size_t beforeEv = pool.evictions();
          if (pool.tryRelease(rawSize, ++nextToken)) return fail(6u, i);
          if (pool.evictions() != beforeEv + 1u) return fail(6u, i);
          break;
        }
        const int idx = Pool::bucketIndexForCapacity(cap);
        if (idx < 0) return fail(6u, i);
        const bool shouldAccept =
            refBucketCounts[static_cast<size_t>(idx)] < Pool::kMaxBlocksPerBucket &&
            refPoolBytes + cap <= Pool::kMaxTotalBytes;
        const bool accepted = pool.tryRelease(cap, ++nextToken);
        if (accepted != shouldAccept) return fail(6u, i);
        if (accepted) {
          refBucketCounts[static_cast<size_t>(idx)] += 1u;
          refPoolBytes += cap;
          liveRefBlocks += 1u;
        }
        if (pool.totalBytes() != refPoolBytes || pool.totalBytes() > Pool::kMaxTotalBytes ||
            pool.blockCountForTest(cap) != refBucketCounts[static_cast<size_t>(idx)]) {
          return fail(6u, i);
        }
        break;
      }
      case 6u: {
        // Acquire block from Low4GBBlockPool (tryAcquire)
        const size_t reqSize = static_cast<size_t>(cmd.size);
        const size_t cap = Pool::bucketCapacityFor(reqSize);
        const auto got = pool.tryAcquire(reqSize);
        if (cap == 0u) {
          if (got.has_value()) return fail(7u, i);
          break;
        }
        const int idx = Pool::bucketIndexForCapacity(cap);
        const bool expectedHit = refBucketCounts[static_cast<size_t>(idx)] > 0u;
        if (got.has_value() != expectedHit) return fail(7u, i);
        if (got.has_value()) {
          if (*got == 0u) return fail(7u, i);
          refBucketCounts[static_cast<size_t>(idx)] -= 1u;
          refPoolBytes -= cap;
          liveRefBlocks -= 1u;
        }
        if (pool.totalBytes() != refPoolBytes) return fail(7u, i);
        break;
      }
      default:
        return fail(1u, i);
    }
  }

  size_t drained = 0u;
  pool.releaseAll([&](uint64_t&) { ++drained; });
  if (drained != liveRefBlocks || pool.totalBytes() != 0u) {
    return fail(8u, count);
  }

  res.pool_hits = pool.hits() - baseHits;
  res.pool_misses = pool.misses() - baseMisses;
  res.pool_evictions = pool.evictions() - baseEvictions;
  res.warm_heap_allocs = allocations;
  return res;
}
