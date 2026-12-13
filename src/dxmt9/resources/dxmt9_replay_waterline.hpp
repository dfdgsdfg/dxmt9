#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

namespace dxmt9::resources {

// Lock-free-read monotonic replay-residency waterline replacing per-snapshot
// `std::shared_ptr<void>` atomic refcounts.
//
// Protocol:
//   1. At chunk capture or offloaded upload admission, the producer acquires a
//      single monotonic `token = beginToken()` wrapped in a move-only RAII
//      `ReplayTokenGuard`.
//   2. Every captured/overridden `BufferRecord` and `BufferRenameRingEntry`
//      stamps `lastReplaySeq.stampUpper(token)` (zero heap allocations, zero
//      per-buffer atomic refcounts).
//   3. A slot/record is replay-resident iff `lastReplaySeq > completedWaterline()`.
//   4. Once the encode worker has stamped `lastUsedSeqId = chunkSeqId` and
//      finished encoding/copying all records for `token` (or if ingress/enqueue
//      aborts early), `ReplayTokenGuard` calls `endToken(token)`.
//   5. `endToken(token)` retires `token` in a 64-bit sliding bitmask (with cold
//      vector overflow for >64 concurrent tokens) and advances
//      `completedWaterline_` monotonically across all contiguous retired tokens,
//      never overtaking an earlier still-active token even under out-of-order
//      admission or abort.
class ReplayWaterlineTracker {
public:
  [[nodiscard]] std::uint64_t beginToken() noexcept {
    std::lock_guard lock(mutex_);
    return ++nextToken_;
  }

  void endToken(std::uint64_t token) noexcept {
    if (token == 0u) {
      return;
    }
    std::lock_guard lock(mutex_);
    std::uint64_t cur = completedWaterline_.load(std::memory_order_relaxed);
    if (token <= cur) {
      return;
    }
    const std::uint64_t delta = token - cur;
    if (delta <= 64u) {
      retiredMask_ |= (std::uint64_t{1u} << (delta - 1u));
    } else {
      overflowRetired_.push_back(token);
    }
    while ((retiredMask_ & std::uint64_t{1u}) != 0u) {
      ++cur;
      retiredMask_ >>= 1u;
      if (!overflowRetired_.empty()) {
        for (std::size_t i = 0u; i < overflowRetired_.size();) {
          const std::uint64_t t = overflowRetired_[i];
          if (t <= cur) {
            overflowRetired_[i] = overflowRetired_.back();
            overflowRetired_.pop_back();
          } else if (t - cur <= 64u) {
            retiredMask_ |= (std::uint64_t{1u} << ((t - cur) - 1u));
            overflowRetired_[i] = overflowRetired_.back();
            overflowRetired_.pop_back();
          } else {
            ++i;
          }
        }
      }
    }
    completedWaterline_.store(cur, std::memory_order_release);
  }

  [[nodiscard]] std::uint64_t completedWaterline() const noexcept {
    return completedWaterline_.load(std::memory_order_acquire);
  }

  [[nodiscard]] bool isResident(std::uint64_t lastReplaySeq) const noexcept {
    return lastReplaySeq > completedWaterline();
  }

  [[nodiscard]] std::uint64_t nextTokenForTest() const noexcept {
    std::lock_guard lock(mutex_);
    return nextToken_;
  }

private:
  mutable std::mutex mutex_;
  std::uint64_t nextToken_ = 0u;
  std::uint64_t retiredMask_ = 0u;
  std::vector<std::uint64_t> overflowRetired_;
  alignas(64) std::atomic<std::uint64_t> completedWaterline_{0u};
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
      : tracker_(std::exchange(other.tracker_, nullptr)),
        token_(std::exchange(other.token_, 0u)) {}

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
