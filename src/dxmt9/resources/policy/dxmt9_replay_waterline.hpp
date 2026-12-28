#pragma once

#include "dxmt9/thread_safety.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

namespace dxmt9::resources {

// Lock-free monotonic replay-residency waterline replacing per-snapshot
// `std::shared_ptr<void>` atomic refcounts and eliminating hot-path mutexes.
//
// Protocol:
//   1. At chunk capture or offloaded upload admission, the producer acquires a
//      single monotonic `token = beginToken()` (wait-free `fetch_add`) wrapped
//      in a move-only RAII `ReplayTokenGuard`.
//   2. Every captured/overridden `BufferRecord` and `BufferRenameRingEntry`
//      stamps `lastReplaySeq.stampUpper(token)` (zero heap allocations, zero
//      per-buffer atomic refcounts).
//   3. A slot/record is replay-resident iff `lastReplaySeq > completedWaterline()`.
//   4. Once the encode worker has stamped `lastUsedSeqId = chunkSeqId` and
//      finished encoding/copying all records for `token` (or if ingress/enqueue
//      aborts early), `ReplayTokenGuard` calls `endToken(token)`.
//   5. `endToken(token)` publishes `token` into a 256-slot atomic ring
//      (`seq_cst` Dekker ordering so concurrent out-of-order retirers never drop
//      a contiguous advance) and CAS-advances `completedWaterline_` lock-free.
//      Only adversarial spans > 256 concurrent active tokens spill to the cold
//      `overflowMutex_` path.
class ReplayWaterlineTracker {
public:
  static constexpr std::size_t kRingSize = 256u;
  static constexpr std::size_t kRingMask = kRingSize - 1u;

  ReplayWaterlineTracker() noexcept {
    for (auto& slot : retiredSlots_) {
      slot.store(0u, std::memory_order_relaxed);
    }
  }

  [[nodiscard]] std::uint64_t beginToken() noexcept DXMT9_NONBLOCKING {
    return nextToken_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
  }

  void endToken(std::uint64_t token) noexcept {
    if (token == 0u) {
      return;
    }
    std::uint64_t cur = completedWaterline_.load(std::memory_order_seq_cst);
    if (token <= cur) {
      return;
    }
    if (token - cur <= kRingSize) {
      retiredSlots_[static_cast<std::size_t>(token & kRingMask)].store(token,
                                                                       std::memory_order_seq_cst);
      advanceContiguousLockFree();
      return;
    }
    // Cold overflow path (> 256 concurrent active tokens).
    bool promotedSelf = false;
    {
      std::lock_guard lock(overflowMutex_);
      cur = completedWaterline_.load(std::memory_order_seq_cst);
      if (token <= cur) {
        return;
      }
      if (token - cur <= kRingSize) {
        retiredSlots_[static_cast<std::size_t>(token & kRingMask)].store(token,
                                                                         std::memory_order_seq_cst);
        promotedSelf = true;
      } else {
        overflowRetired_.push_back(token);
        overflowCount_.fetch_add(1u, std::memory_order_seq_cst);
        // Dekker re-check after publishing overflowCount_: if the waterline
        // advanced into window concurrently, promote immediately.
        const std::uint64_t cur2 = completedWaterline_.load(std::memory_order_seq_cst);
        if (token <= cur2 || (token - cur2 <= kRingSize)) {
          promoteOverflowLocked(cur2);
          promotedSelf = true;
        }
      }
    }
    if (promotedSelf) {
      advanceContiguousLockFree();
    }
  }

  [[nodiscard]] std::uint64_t completedWaterline() const noexcept DXMT9_NONBLOCKING {
    return completedWaterline_.load(std::memory_order_acquire);
  }

  [[nodiscard]] bool isResident(std::uint64_t lastReplaySeq) const noexcept DXMT9_NONBLOCKING {
    return lastReplaySeq > completedWaterline();
  }

  [[nodiscard]] std::uint64_t nextTokenForTest() const noexcept DXMT9_NONBLOCKING {
    return nextToken_.load(std::memory_order_acquire);
  }

private:
  void promoteOverflowLocked(std::uint64_t cur) noexcept DXMT9_REQUIRES(overflowMutex_) {
    std::size_t removed = 0u;
    for (std::size_t i = 0u; i < overflowRetired_.size();) {
      const std::uint64_t t = overflowRetired_[i];
      if (t <= cur) {
        overflowRetired_[i] = overflowRetired_.back();
        overflowRetired_.pop_back();
        ++removed;
      } else if (t - cur <= kRingSize) {
        retiredSlots_[static_cast<std::size_t>(t & kRingMask)].store(t, std::memory_order_seq_cst);
        overflowRetired_[i] = overflowRetired_.back();
        overflowRetired_.pop_back();
        ++removed;
      } else {
        ++i;
      }
    }
    if (removed != 0u) {
      overflowCount_.fetch_sub(static_cast<std::uint32_t>(removed), std::memory_order_seq_cst);
    }
  }

  void advanceContiguousLockFree() noexcept {
    for (;;) {
      std::uint64_t cur = completedWaterline_.load(std::memory_order_seq_cst);
      std::uint64_t next = cur;
      while (retiredSlots_[static_cast<std::size_t>((next + 1u) & kRingMask)].load(
                 std::memory_order_seq_cst) == next + 1u) {
        ++next;
      }
      if (next > cur) {
        if (!completedWaterline_.compare_exchange_weak(cur, next, std::memory_order_seq_cst,
                                                       std::memory_order_seq_cst)) {
          continue;
        }
        if (overflowCount_.load(std::memory_order_seq_cst) != 0u) {
          std::lock_guard lock(overflowMutex_);
          promoteOverflowLocked(completedWaterline_.load(std::memory_order_seq_cst));
        }
        continue;
      }
      if (overflowCount_.load(std::memory_order_seq_cst) != 0u) {
        std::size_t before = 0u;
        std::size_t after = 0u;
        {
          std::lock_guard lock(overflowMutex_);
          before = overflowRetired_.size();
          promoteOverflowLocked(completedWaterline_.load(std::memory_order_seq_cst));
          after = overflowRetired_.size();
        }
        if (after < before) {
          continue;
        }
      }
      break;
    }
  }

  alignas(64) std::atomic<std::uint64_t> nextToken_{0u};
  alignas(64) std::atomic<std::uint64_t> completedWaterline_{0u};
  alignas(64) std::array<std::atomic<std::uint64_t>, kRingSize> retiredSlots_{};
  std::atomic<std::uint32_t> overflowCount_{0u};
  mutable std::mutex overflowMutex_;
  std::vector<std::uint64_t> overflowRetired_ DXMT9_GUARDED_BY(overflowMutex_);
};

// Move-only RAII guard owning one active admission token on a
// `ReplayWaterlineTracker`.
class ReplayTokenGuard {
public:
  ReplayTokenGuard() noexcept = default;
  ReplayTokenGuard(ReplayWaterlineTracker* tracker, std::uint64_t token) noexcept
      : tracker_(tracker), token_(token) {}
  ~ReplayTokenGuard() noexcept { release(); }

  ReplayTokenGuard(const ReplayTokenGuard&) = delete;
  ReplayTokenGuard& operator=(const ReplayTokenGuard&) = delete;

  ReplayTokenGuard(ReplayTokenGuard&& other) noexcept
      : tracker_(std::exchange(other.tracker_, nullptr)), token_(std::exchange(other.token_, 0u)) {}

  ReplayTokenGuard& operator=(ReplayTokenGuard&& other) noexcept {
    if (this != &other) {
      release();
      tracker_ = std::exchange(other.tracker_, nullptr);
      token_ = std::exchange(other.token_, 0u);
    }
    return *this;
  }

  void release() noexcept {
    if (tracker_ && token_ != 0u) {
      tracker_->endToken(token_);
    }
    tracker_ = nullptr;
    token_ = 0u;
  }

  [[nodiscard]] std::uint64_t token() const noexcept { return token_; }
  [[nodiscard]] explicit operator bool() const noexcept {
    return tracker_ != nullptr && token_ != 0u;
  }

private:
  ReplayWaterlineTracker* tracker_ = nullptr;
  std::uint64_t token_ = 0u;
};

}  // namespace dxmt9::resources
