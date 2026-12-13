#pragma once

#include "dxmt9/device_c.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <mutex>

namespace dxmt9::d3d9 {

inline constexpr std::uint64_t kSharedUploadNoAdvance = ~std::uint64_t{0u};
inline constexpr std::uint32_t kSharedUploadMinCapacity = 64u * 1024u;

[[nodiscard]] constexpr bool sharedUploadRingCapacityValid(std::uint32_t capacity) noexcept {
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
                                                        std::uint64_t consumerCursor) noexcept {
    SharedUploadRingAllocResult out{};
    if (!sharedUploadRingCapacityValid(capacity) || allocSize == 0u || allocSize > capacity) {
      return out;
    }
    const std::uint64_t mask = static_cast<std::uint64_t>(capacity) - 1u;
    std::uint64_t cand = writeCursor;
    const std::uint32_t phys = static_cast<std::uint32_t>(cand & mask);
    if (phys + allocSize > capacity) {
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
      std::uint32_t allocSize, LoadConsumerFn&& loadConsumer) noexcept {
    SharedUploadRingAllocResult res = tryAllocate(allocSize, cachedConsumer);
    if (res.ok) return res;
    cachedConsumer = loadConsumer();
    return tryAllocate(allocSize, cachedConsumer);
  }
};

// Strict monotonic consumer-cursor release tracker bridging encode-thread
// non-deferred copy uploads and GPU-completion deferred zero-copy uploads.
//
// Invariant: a non-deferred upload completing on the encode thread MUST NEVER
// advance `hdr->consumerCursor` past any earlier GPU-deferred zero-copy upload
// that is still in flight. Once the final in-flight deferred upload retires on
// GPU completion, `consumerCursor` catches up to `max(deferred, pendingNonDeferred)`.
class SharedUploadRingConsumerTracker {
public:
  void noteDeferredUpload(std::uint64_t cursor) noexcept {
    if (cursor == kSharedUploadNoAdvance) return;
    std::lock_guard lock(mutex_);
    if (cursor <= publishedCursor_) return;
    if (inFlightDeferred_.empty() || cursor > inFlightDeferred_.back()) {
      inFlightDeferred_.push_back(cursor);
    }
  }

  std::uint64_t completeNonDeferredUpload(std::uint64_t cursor,
                                          D9CSharedUploadRingHeader* hdr) noexcept {
    if (cursor == kSharedUploadNoAdvance) return publishedCursor_;
    std::lock_guard lock(mutex_);
    if (!inFlightDeferred_.empty()) {
      if (cursor > pendingNonDeferredCursor_) {
        pendingNonDeferredCursor_ = cursor;
      }
      return publishedCursor_;
    }
    if (cursor > publishedCursor_) {
      publishedCursor_ = cursor;
      if (hdr) {
        __atomic_store_n(&hdr->consumerCursor, publishedCursor_, __ATOMIC_RELEASE);
      }
    }
    return publishedCursor_;
  }

  std::uint64_t completeDeferredUpload(std::uint64_t cursor,
                                       D9CSharedUploadRingHeader* hdr) noexcept {
    if (cursor == kSharedUploadNoAdvance) return publishedCursor_;
    std::lock_guard lock(mutex_);
    while (!inFlightDeferred_.empty() && inFlightDeferred_.front() <= cursor) {
      inFlightDeferred_.pop_front();
    }
    std::uint64_t target = cursor;
    if (inFlightDeferred_.empty() && pendingNonDeferredCursor_ > target) {
      target = pendingNonDeferredCursor_;
    }
    if (target > publishedCursor_) {
      publishedCursor_ = target;
      if (hdr) {
        __atomic_store_n(&hdr->consumerCursor, publishedCursor_, __ATOMIC_RELEASE);
      }
    }
    return publishedCursor_;
  }

  void reset() noexcept {
    std::lock_guard lock(mutex_);
    inFlightDeferred_.clear();
    pendingNonDeferredCursor_ = 0u;
    publishedCursor_ = 0u;
  }

  std::uint64_t publishedCursor() const noexcept {
    std::lock_guard lock(mutex_);
    return publishedCursor_;
  }

private:
  mutable std::mutex mutex_;
  std::deque<std::uint64_t> inFlightDeferred_;
  std::uint64_t pendingNonDeferredCursor_ = 0u;
  std::uint64_t publishedCursor_ = 0u;
};

}  // namespace dxmt9::d3d9
