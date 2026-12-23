#pragma once

#include "dxmt9/device_c.h"
#include "dxmt9/thread_safety.hpp"
#include "d3d9_shared_ring_abi.hpp"
#include "generated/d3d9_fvf_topology_tables.generated.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace dxmt9::d3d9 {

inline constexpr std::uint64_t kSharedUploadNoAdvance = ~std::uint64_t{0u};
inline constexpr std::uint32_t kSharedUploadMinCapacity = 64u * 1024u;

[[nodiscard]] constexpr bool sharedUploadRingCapacityValid(std::uint32_t capacity) noexcept
    DXMT9_NONBLOCKING {
  return capacity >= kSharedUploadMinCapacity && (capacity & (capacity - 1u)) == 0u;
}

struct SharedUploadRingAllocResult {
  bool ok = false;
  std::uint64_t cursor = 0u;
  std::uint32_t physOffset = 0u;
  std::uint64_t nextCursor = 0u;
};

// Pure lock-free 64-bit monotonic cursor allocator for the shared PE->Unix
// upload ring. Never straddles physical offset 0 (skips tail padding to the
// next capacity boundary), and caches `consumerCursor` locally on the PE
// producer thread (Venus `vn_ring` pattern) so remote cache-line acquire loads
// occur only when cached free space is insufficient.
struct SharedUploadRingAllocator {
  std::uint64_t writeCursor = 0u;
  std::uint64_t cachedConsumer = 0u;
  std::uint32_t capacity = 0u;

  [[nodiscard]] SharedUploadRingAllocResult tryAllocate(std::uint32_t allocSize,
                                                        std::uint64_t consumerCursor) noexcept
      DXMT9_NONBLOCKING {
    SharedUploadRingAllocResult out{};
    if (!sharedUploadRingCapacityValid(capacity) || allocSize == 0u || allocSize > capacity) {
      return out;
    }
    const std::uint64_t mask = static_cast<std::uint64_t>(capacity) - 1u;
    std::uint64_t cand = writeCursor;
    const std::uint32_t phys = static_cast<std::uint32_t>(cand & mask);
    if (generated::ringTailNeedsWrap(phys, allocSize, capacity)) {
      cand += static_cast<std::uint64_t>(capacity - phys);
    }
    if (cand + allocSize < consumerCursor) {
      return out;
    }
    if ((cand + allocSize) - consumerCursor > static_cast<std::uint64_t>(capacity)) {
      return out;
    }
    writeCursor = cand + allocSize;
    out.ok = true;
    out.cursor = cand;
    out.physOffset = static_cast<std::uint32_t>(cand & mask);
    out.nextCursor = writeCursor;
    return out;
  }

  template <typename LoadConsumerFn>
  [[nodiscard]] SharedUploadRingAllocResult tryAllocateCached(
      std::uint32_t allocSize, LoadConsumerFn&& loadConsumer) noexcept DXMT9_NONBLOCKING {
    SharedUploadRingAllocResult res = tryAllocate(allocSize, cachedConsumer);
    if (res.ok) return res;
    cachedConsumer = loadConsumer();
    return tryAllocate(allocSize, cachedConsumer);
  }
};

// Lock-free strict monotonic consumer-cursor release tracker bridging
// encode-thread non-deferred copy uploads and GPU-completion deferred
// zero-copy uploads (zero mutexes, zero heap allocations).
//
// Invariant: a non-deferred upload completing on the encode thread MUST NEVER
// advance `hdr->consumerCursor` past any earlier GPU-deferred zero-copy upload
// that is still in flight. Once the final in-flight deferred upload retires on
// GPU completion, `consumerCursor` catches up to `max(deferred, pendingNonDeferred)`.
//
// Caller precondition (proved necessary in UploadRing.lean / F4 / F10):
//   - `noteDeferredUpload(c)` is invoked either with a strictly new cursor
//     above `maxNotedDeferred_` and `publishedCursor_`, OR idempotently with
//     an already-noted cursor `c <= maxNotedDeferred_` (which is a no-op,
//     e.g. when transferring an encode-time cursor to a completion record).
//   - `completeDeferredUpload(c)` retires deferred cursors in FIFO waterline
//     order (each `c` is the minimum currently in-flight deferred cursor).
//     Retiring out-of-order (e.g. `note(10)`, `note(20)`, `completeDeferred(20)`)
//     cannot be represented by a single max-completed cursor and can overtake
//     in-flight cursor 10.
//
// Ordering invariant (verified in SharedUploadRingConsumerTracker.tla):
//   - Encode thread publishes `maxNotedDeferred_` BEFORE `pendingNonDeferred_`
//     (`seq_cst`).
//   - GPU completion thread loads `pendingNonDeferred_` FIRST and
//     `maxNotedDeferred_` SECOND (`seq_cst`). Thus if GPU observes a newer
//     `pendingNonDeferred_` P > D, it is guaranteed to observe `maxNotedDeferred_
//     >= D`, preventing GPU from advancing `publishedCursor_` past in-flight D.
class SharedUploadRingConsumerTracker {
public:
  void noteDeferredUpload(std::uint64_t cursor) noexcept DXMT9_NONBLOCKING {
    if (cursor == kSharedUploadNoAdvance) return;
    if (cursor <= publishedCursor_.load(std::memory_order_acquire)) return;
    fetchMaxSeqCst(maxNotedDeferred_, cursor);
  }

  std::uint64_t completeNonDeferredUpload(std::uint64_t cursor,
                                          D9CSharedUploadRingHeader* hdr) noexcept
      DXMT9_NONBLOCKING {
    if (cursor == kSharedUploadNoAdvance) {
      return publishedCursor_.load(std::memory_order_acquire);
    }
    fetchMaxSeqCst(pendingNonDeferred_, cursor);
    const std::uint64_t noted = maxNotedDeferred_.load(std::memory_order_seq_cst);
    const std::uint64_t done = maxCompletedDeferred_.load(std::memory_order_seq_cst);
    if (done < noted) {
      return publishedCursor_.load(std::memory_order_acquire);
    }
    return publishMax(cursor, hdr);
  }

  std::uint64_t completeDeferredUpload(std::uint64_t cursor,
                                       D9CSharedUploadRingHeader* hdr) noexcept DXMT9_NONBLOCKING {
    if (cursor == kSharedUploadNoAdvance) {
      return publishedCursor_.load(std::memory_order_acquire);
    }
    fetchMaxSeqCst(maxCompletedDeferred_, cursor);
    // CRITICAL ORDERING: load `pendingNonDeferred_` BEFORE `maxNotedDeferred_`
    // under `seq_cst` so observing any post-D non-deferred cursor implies
    // observing `maxNotedDeferred_ >= D`.
    const std::uint64_t pending = pendingNonDeferred_.load(std::memory_order_seq_cst);
    const std::uint64_t noted = maxNotedDeferred_.load(std::memory_order_seq_cst);
    const std::uint64_t done = maxCompletedDeferred_.load(std::memory_order_seq_cst);
    std::uint64_t target = cursor;
    if (done >= noted && pending > target) {
      target = pending;
    }
    return publishMax(target, hdr);
  }

  void reset(std::uint64_t initialCursor = 0u) noexcept DXMT9_NONBLOCKING {
    maxNotedDeferred_.store(initialCursor, std::memory_order_seq_cst);
    pendingNonDeferred_.store(initialCursor, std::memory_order_seq_cst);
    maxCompletedDeferred_.store(initialCursor, std::memory_order_seq_cst);
    publishedCursor_.store(initialCursor, std::memory_order_seq_cst);
  }

  std::uint64_t publishedCursor() const noexcept DXMT9_NONBLOCKING {
    return publishedCursor_.load(std::memory_order_acquire);
  }

private:
  static void fetchMaxSeqCst(std::atomic<std::uint64_t>& dst, std::uint64_t val) noexcept
      DXMT9_NONBLOCKING {
    std::uint64_t prev = dst.load(std::memory_order_seq_cst);
    while (val > prev && !dst.compare_exchange_weak(prev, val, std::memory_order_seq_cst,
                                                    std::memory_order_seq_cst)) {
    }
  }

  std::uint64_t publishMax(std::uint64_t target, D9CSharedUploadRingHeader* hdr) noexcept
      DXMT9_NONBLOCKING {
    std::uint64_t prev = publishedCursor_.load(std::memory_order_acquire);
    while (target > prev &&
           !publishedCursor_.compare_exchange_weak(prev, target, std::memory_order_acq_rel,
                                                   std::memory_order_acquire)) {
    }
    const std::uint64_t cur = std::max(prev, target);
    if (hdr) {
      std::uint64_t hdrPrev = __atomic_load_n(&hdr->consumerCursor, __ATOMIC_RELAXED);
      while (cur > hdrPrev &&
             !__atomic_compare_exchange_n(&hdr->consumerCursor, &hdrPrev, cur, true,
                                          __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
      }
    }
    return cur;
  }

  alignas(64) std::atomic<std::uint64_t> maxNotedDeferred_{0u};
  std::atomic<std::uint64_t> pendingNonDeferred_{0u};
  alignas(64) std::atomic<std::uint64_t> maxCompletedDeferred_{0u};
  std::atomic<std::uint64_t> publishedCursor_{0u};
};

}  // namespace dxmt9::d3d9
