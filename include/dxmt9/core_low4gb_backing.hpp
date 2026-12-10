#pragma once

#include <atomic>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace dxmt9::core {

struct Low4GBBackingBlock {
  void* ptr = nullptr;
  std::size_t capacity = 0;
  std::uint64_t opaque0 = 0;
  std::uint64_t opaque1 = 0;

  bool valid() const noexcept { return ptr != nullptr && capacity != 0; }
};

struct Low4GBBackingOps {
  bool (*acquire)(std::size_t bytes, Low4GBBackingBlock& out) noexcept = nullptr;
  void (*release)(Low4GBBackingBlock& block) noexcept = nullptr;
};

void setLow4GBBackingOps(const Low4GBBackingOps& ops) noexcept;
Low4GBBackingOps getLow4GBBackingOps() noexcept;

bool low4GBTextureBackingEnabled() noexcept;
std::size_t low4GBTextureBackingBudgetBytes() noexcept;

class Low4GBBackingBudget final {
 public:
  constexpr Low4GBBackingBudget() noexcept = default;
  Low4GBBackingBudget(const Low4GBBackingBudget&) = delete;
  Low4GBBackingBudget& operator=(const Low4GBBackingBudget&) = delete;

  bool tryReserve(std::size_t bytes, std::size_t capBytes) noexcept {
    if (bytes == 0u) return true;
    std::size_t cur = usedBytes_.load(std::memory_order_relaxed);
    while (true) {
      if (bytes > capBytes || cur > capBytes - bytes) return false;
      if (usedBytes_.compare_exchange_weak(
              cur, cur + bytes, std::memory_order_acq_rel,
              std::memory_order_relaxed)) {
        return true;
      }
    }
  }

  void release(std::size_t bytes) noexcept {
    if (bytes == 0u) return;
    usedBytes_.fetch_sub(bytes, std::memory_order_release);
  }

  std::size_t usedBytes() const noexcept {
    return usedBytes_.load(std::memory_order_acquire);
  }

  void resetForTesting() noexcept {
    usedBytes_.store(0u, std::memory_order_release);
  }

 private:
  std::atomic<std::size_t> usedBytes_{0};
};

Low4GBBackingBudget& low4GBTextureBackingBudget() noexcept;

// Container for D3D9 texture/surface CPU level bytes supporting lazy,
// lock-safe promotion from 64-bit std::vector heap into WoW64-addressable
// (<4 GiB) backing memory. Never shrinks below logicalSize_ while promoted
// unless bytes grow beyond low4gb_.capacity, in which case it safely demotes
// back to heapBytes_ and releases its low-4GB budget reservation.
class LevelByteStorage final {
 public:
  LevelByteStorage() noexcept = default;
  ~LevelByteStorage() { releaseLow4GB(); }

  LevelByteStorage(const LevelByteStorage& other)
      : heapBytes_(other.data(), other.data() + other.size()),
        logicalSize_(other.size()) {}

  LevelByteStorage& operator=(const LevelByteStorage& other) {
    if (this == &other) return *this;
    copyFrom(other.constSpan());
    return *this;
  }

  LevelByteStorage(LevelByteStorage&& other) noexcept
      : heapBytes_(std::move(other.heapBytes_)),
        low4gb_(other.low4gb_),
        logicalSize_(other.logicalSize_),
        promoted_(other.promoted_),
        budgetAccounted_(other.budgetAccounted_),
        ops_(other.ops_),
        budget_(other.budget_) {
    other.low4gb_ = {};
    other.logicalSize_ = 0;
    other.promoted_ = false;
    other.budgetAccounted_ = false;
    other.ops_ = {};
    other.budget_ = nullptr;
  }

  LevelByteStorage& operator=(LevelByteStorage&& other) noexcept {
    if (this == &other) return *this;
    releaseLow4GB();
    heapBytes_ = std::move(other.heapBytes_);
    low4gb_ = other.low4gb_;
    logicalSize_ = other.logicalSize_;
    promoted_ = other.promoted_;
    budgetAccounted_ = other.budgetAccounted_;
    ops_ = other.ops_;
    budget_ = other.budget_;
    other.low4gb_ = {};
    other.logicalSize_ = 0;
    other.promoted_ = false;
    other.budgetAccounted_ = false;
    other.ops_ = {};
    other.budget_ = nullptr;
    return *this;
  }

  std::uint8_t* data() noexcept {
    return promoted_ ? static_cast<std::uint8_t*>(low4gb_.ptr) : heapBytes_.data();
  }

  const std::uint8_t* data() const noexcept {
    return promoted_ ? static_cast<const std::uint8_t*>(low4gb_.ptr)
                     : heapBytes_.data();
  }

  std::size_t size() const noexcept {
    return promoted_ ? logicalSize_ : heapBytes_.size();
  }

  std::size_t backingCapacity() const noexcept {
    return promoted_ ? low4gb_.capacity : heapBytes_.capacity();
  }

  bool empty() const noexcept { return size() == 0u; }
  bool isLow4GBPromoted() const noexcept { return promoted_; }

  std::span<std::uint8_t> span() noexcept {
    return {data(), size()};
  }

  std::span<const std::uint8_t> constSpan() const noexcept {
    return {data(), size()};
  }

  std::uint8_t& operator[](std::size_t idx) noexcept { return data()[idx]; }
  const std::uint8_t& operator[](std::size_t idx) const noexcept {
    return data()[idx];
  }

  void resize(std::size_t n, std::uint8_t val = 0u) {
    if (promoted_) {
      if (n <= low4gb_.capacity) {
        if (n > logicalSize_) {
          std::memset(static_cast<std::uint8_t*>(low4gb_.ptr) + logicalSize_, val,
                      n - logicalSize_);
        }
        logicalSize_ = n;
        return;
      }
      demoteToHeap(true);
    }
    heapBytes_.resize(n, val);
    logicalSize_ = n;
  }

  void assign(std::size_t n, std::uint8_t val = 0u) {
    if (promoted_) {
      if (n <= low4gb_.capacity) {
        if (n != 0u) {
          std::memset(low4gb_.ptr, val, n);
        }
        logicalSize_ = n;
        return;
      }
      demoteToHeap(false);
    }
    heapBytes_.assign(n, val);
    logicalSize_ = n;
  }

  void releaseHeap() noexcept {
    if (!promoted_) {
      std::vector<std::uint8_t>().swap(heapBytes_);
      logicalSize_ = 0u;
    }
  }

  void copyFrom(std::span<const std::uint8_t> src) {
    if (promoted_) {
      if (src.size() <= low4gb_.capacity) {
        if (!src.empty()) {
          std::memcpy(low4gb_.ptr, src.data(), src.size());
        }
        logicalSize_ = src.size();
        return;
      }
      demoteToHeap(false);
    }
    heapBytes_.assign(src.begin(), src.end());
    logicalSize_ = src.size();
  }

  bool tryPromoteToLow4GB(
      std::size_t minCapacityBytes, bool preserveBytes,
      std::size_t budgetCapBytes = low4GBTextureBackingBudgetBytes(),
      Low4GBBackingBudget* budgetOverride = nullptr) noexcept {
    const std::size_t curSize = size();
    const std::size_t reqBytes = std::max(curSize, minCapacityBytes);
    if (reqBytes == 0u) return false;
    if (promoted_ && low4gb_.capacity >= reqBytes) {
      return true;
    }
    const auto ops = getLow4GBBackingOps();
    if (!ops.acquire || !ops.release) return false;
    auto& budget =
        budgetOverride ? *budgetOverride : low4GBTextureBackingBudget();
    const std::size_t oldReserved =
        (promoted_ && budgetAccounted_) ? low4gb_.capacity : 0u;
    const std::size_t reqDelta =
        reqBytes > oldReserved ? reqBytes - oldReserved : 0u;
    if (reqDelta != 0u && !budget.tryReserve(reqDelta, budgetCapBytes)) {
      return false;
    }
    Low4GBBackingBlock next{};
    if (!ops.acquire(reqBytes, next) || !next.valid() ||
        next.capacity < reqBytes) {
      if (next.valid()) ops.release(next);
      budget.release(reqDelta);
      return false;
    }
    const std::size_t reservedAfterReq = oldReserved + reqDelta;
    const std::size_t extraDelta =
        next.capacity > reservedAfterReq ? next.capacity - reservedAfterReq : 0u;
    if (extraDelta != 0u && !budget.tryReserve(extraDelta, budgetCapBytes)) {
      ops.release(next);
      budget.release(reqDelta);
      return false;
    }
    if (preserveBytes && curSize != 0u && data() != nullptr) {
      std::memcpy(next.ptr, data(), curSize);
      if (next.capacity > curSize) {
        std::memset(static_cast<std::uint8_t*>(next.ptr) + curSize, 0,
                    next.capacity - curSize);
      }
    } else {
      std::memset(next.ptr, 0, next.capacity);
    }
    if (promoted_) {
      if (ops_.release && low4gb_.valid()) {
        ops_.release(low4gb_);
      }
      if (oldReserved > next.capacity) {
        budget.release(oldReserved - next.capacity);
      }
    } else {
      std::vector<std::uint8_t>{}.swap(heapBytes_);
    }
    low4gb_ = next;
    logicalSize_ = curSize;
    promoted_ = true;
    budgetAccounted_ = true;
    ops_ = ops;
    budget_ = &budget;
    return true;
  }

 private:
  void releaseLow4GB() noexcept {
    if (!promoted_) return;
    const std::size_t reserved = budgetAccounted_ ? low4gb_.capacity : 0u;
    if (ops_.release && low4gb_.valid()) {
      ops_.release(low4gb_);
    }
    if (reserved != 0u && budget_) {
      budget_->release(reserved);
    }
    low4gb_ = {};
    promoted_ = false;
    budgetAccounted_ = false;
    ops_ = {};
    budget_ = nullptr;
  }

  void demoteToHeap(bool preserveBytes) {
    if (!promoted_) return;
    if (preserveBytes && logicalSize_ != 0u && low4gb_.ptr != nullptr) {
      const auto* src = static_cast<const std::uint8_t*>(low4gb_.ptr);
      heapBytes_.assign(src, src + logicalSize_);
    } else {
      heapBytes_.clear();
    }
    releaseLow4GB();
  }

  std::vector<std::uint8_t> heapBytes_{};
  Low4GBBackingBlock low4gb_{};
  std::size_t logicalSize_ = 0;
  bool promoted_ = false;
  bool budgetAccounted_ = false;
  Low4GBBackingOps ops_{};
  Low4GBBackingBudget* budget_ = nullptr;
};

}  // namespace dxmt9::core
