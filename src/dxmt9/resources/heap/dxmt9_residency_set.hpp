#pragma once

#include "metal_base/dxmt9_objc_handle.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

namespace dxmt9 {

// Queue-wide MTLResidencySet tracker (macOS 26+ Metal 4, pure C++ header surface).
// Tracks long-lived heaps, standalone buffers/textures/surfaces (staticSet_), and
// transient slabs/staging allocations (transientSet_) under disjoint cache-line-
// isolated locks so hot per-frame transient pinning/committing never contends with
// static resource creation/teardown.
//
// Canonical lock order when both sets are locked (lifecycle ops only):
//   `staticSet_.mutex` before `transientSet_.mutex` via `std::scoped_lock`.
class ResidencySetTracker {
public:
  ResidencySetTracker() = default;
  ~ResidencySetTracker();
  ResidencySetTracker(const ResidencySetTracker&) = delete;
  ResidencySetTracker& operator=(const ResidencySetTracker&) = delete;

  void init(metal_base::MtlDeviceRef device) noexcept;
  void attachToMetal4Queue(void* mtl4Queue) noexcept;
  void detachFromMetal4Queue(void* mtl4Queue) noexcept;
  void shutdown() noexcept;

  bool active() const noexcept { return active_.load(std::memory_order_acquire); }

  void addAllocation(obj_handle_t allocHandle) noexcept;
  void removeAllocation(obj_handle_t allocHandle) noexcept;
  void addTransientAllocation(obj_handle_t allocHandle) noexcept;
  void removeTransientAllocation(obj_handle_t allocHandle) noexcept;
  void commitIfDirty() noexcept;

  // Epoch tracking from Metal4Context so allocations removed while a Metal 4
  // command buffer is recording or in-flight remain resident and retained
  // until the GPU completes past that submission watermark.
  void noteRecordingStarted() noexcept {
    activeRecordings_.fetch_add(1u, std::memory_order_acq_rel);
  }
  void noteRecordingEnded() noexcept { activeRecordings_.fetch_sub(1u, std::memory_order_acq_rel); }
  void noteSubmittedSeq(std::uint64_t seq) noexcept {
    std::uint64_t cur = submittedSeq_.load(std::memory_order_acquire);
    while (seq > cur && !submittedSeq_.compare_exchange_weak(cur, seq, std::memory_order_acq_rel,
                                                             std::memory_order_acquire)) {
    }
  }
  void noteCompletedSeq(std::uint64_t seq) noexcept {
    std::uint64_t cur = completedSeq_.load(std::memory_order_acquire);
    while (seq > cur && !completedSeq_.compare_exchange_weak(cur, seq, std::memory_order_acq_rel,
                                                             std::memory_order_acquire)) {
    }
  }

  std::size_t deferredRemovalCountForTest() const noexcept {
    std::scoped_lock lock(staticSet_.mutex, transientSet_.mutex);
    return staticSet_.deferredHandles.size() + transientSet_.deferredHandles.size();
  }
  std::uint64_t currentRetireWatermarkForTest() const noexcept { return currentRetireWatermark(); }

private:
  struct Entry {
    std::uint32_t refCount = 0u;
    metal_base::RetainedObjC<metal_base::MtlAllocationTag> retainedAlloc{};
    std::uint64_t retireAfterSeq = 0u;
    bool inDeferredList = false;
  };

  // Flat open-addressed hash table (power-of-2 with tombstones) replacing
  // `std::unordered_map<obj_handle_t, Entry>` so hot transient pin/unpin
  // performs zero per-entry heap node allocations.
  class FlatEntryTable {
  public:
    struct Slot {
      obj_handle_t key = 0u;
      Entry value{};
      std::uint8_t state = 0u;  // 0 = empty, 1 = occupied, 2 = tombstone
    };

    void clear() noexcept {
      for (auto& s : slots_) {
        s.key = 0u;
        s.value = {};
        s.state = 0u;
      }
      occupied_ = 0u;
      tombstones_ = 0u;
    }

    Entry* find(obj_handle_t key) noexcept {
      if (occupied_ == 0u || slots_.empty()) return nullptr;
      const std::size_t mask = slots_.size() - 1u;
      std::size_t idx = hashKey(key) & mask;
      for (std::size_t probes = 0u; probes < slots_.size(); ++probes) {
        auto& s = slots_[idx];
        if (s.state == 0u) return nullptr;
        if (s.state == 1u && s.key == key) return &s.value;
        idx = (idx + 1u) & mask;
      }
      return nullptr;
    }

    Entry& findOrInsert(obj_handle_t key) {
      if (slots_.empty()) {
        rehash(64u);
      } else if ((occupied_ + tombstones_ + 1u) * 10u >= slots_.size() * 7u) {
        const std::size_t nextCap =
            (occupied_ * 2u >= slots_.size()) ? (slots_.size() << 1u) : slots_.size();
        rehash(nextCap);
      }
      const std::size_t mask = slots_.size() - 1u;
      std::size_t idx = hashKey(key) & mask;
      std::size_t firstTomb = slots_.size();
      for (;;) {
        auto& s = slots_[idx];
        if (s.state == 0u) {
          const std::size_t dstIdx = (firstTomb < slots_.size()) ? firstTomb : idx;
          auto& dst = slots_[dstIdx];
          if (dst.state == 2u) {
            --tombstones_;
          }
          dst.key = key;
          dst.value = {};
          dst.state = 1u;
          ++occupied_;
          return dst.value;
        }
        if (s.state == 1u && s.key == key) {
          return s.value;
        }
        if (s.state == 2u && firstTomb == slots_.size()) {
          firstTomb = idx;
        }
        idx = (idx + 1u) & mask;
      }
    }

    void erase(obj_handle_t key) noexcept {
      if (occupied_ == 0u || slots_.empty()) return;
      const std::size_t mask = slots_.size() - 1u;
      std::size_t idx = hashKey(key) & mask;
      for (std::size_t probes = 0u; probes < slots_.size(); ++probes) {
        auto& s = slots_[idx];
        if (s.state == 0u) return;
        if (s.state == 1u && s.key == key) {
          s.key = 0u;
          s.value = {};
          s.state = 2u;
          --occupied_;
          ++tombstones_;
          return;
        }
        idx = (idx + 1u) & mask;
      }
    }

    template <typename Fn>
    void forEachOccupied(Fn&& fn) noexcept {
      for (auto& s : slots_) {
        if (s.state == 1u) {
          fn(s.key, s.value);
        }
      }
    }

  private:
    static std::size_t hashKey(obj_handle_t k) noexcept {
      std::uint64_t x = static_cast<std::uint64_t>(k);
      x ^= x >> 33u;
      x *= 0xff51afd7ed558ccdull;
      x ^= x >> 33u;
      x *= 0xc4ceb9fe1a85ec53ull;
      x ^= x >> 33u;
      return static_cast<std::size_t>(x);
    }

    void rehash(std::size_t newCap) {
      std::vector<Slot> next(newCap);
      const std::size_t mask = newCap - 1u;
      for (auto& old : slots_) {
        if (old.state != 1u) continue;
        std::size_t idx = hashKey(old.key) & mask;
        while (next[idx].state != 0u) {
          idx = (idx + 1u) & mask;
        }
        next[idx] = std::move(old);
      }
      slots_.swap(next);
      tombstones_ = 0u;
    }

    std::vector<Slot> slots_{};
    std::size_t occupied_ = 0u;
    std::size_t tombstones_ = 0u;
  };

  std::uint64_t currentRetireWatermark() const noexcept {
    const std::uint32_t rec = activeRecordings_.load(std::memory_order_acquire);
    const std::uint64_t sub = submittedSeq_.load(std::memory_order_acquire);
    return sub + static_cast<std::uint64_t>(rec);
  }

  // Isolated to Apple Silicon 128-byte cache lines to eliminate false sharing
  // between long-lived staticSet_ mutations and hot per-CB transientSet_ ops.
  struct alignas(128) SetState {
    mutable std::mutex mutex{};
    metal_base::RetainedObjC<metal_base::MtlResidencySetTag> residencySet{};
    FlatEntryTable entries{};
    std::vector<obj_handle_t> deferredHandles{};
    std::atomic<bool> dirty{false};
    std::atomic<bool> hasDeferred{false};
  };

  void addToSet(SetState& s, obj_handle_t allocHandle) noexcept;
  void removeFromSet(SetState& s, obj_handle_t allocHandle) noexcept;
  void commitSetLocked(
      SetState& s,
      std::vector<metal_base::RetainedObjC<metal_base::MtlAllocationTag>>& toRelease) noexcept;

  SetState staticSet_{};
  SetState transientSet_{};
  std::atomic<bool> active_{false};
  std::atomic<std::uint64_t> submittedSeq_{0u};
  std::atomic<std::uint64_t> completedSeq_{0u};
  std::atomic<std::uint32_t> activeRecordings_{0u};
};

// RAII pin for temporary Metal 4 allocations (readback/capture/seed buffers &
// staging textures) that must remain resident until GPU completion.
// Inline small-buffer storage avoids heap allocation for <= 8 pinned handles.
class ScopedResidencyPin {
public:
  explicit ScopedResidencyPin(ResidencySetTracker* tracker) noexcept : tracker_(tracker) {}
  ~ScopedResidencyPin() { releaseAll(); }
  ScopedResidencyPin(const ScopedResidencyPin&) = delete;
  ScopedResidencyPin& operator=(const ScopedResidencyPin&) = delete;

  void pin(obj_handle_t handle) noexcept {
    if (!tracker_ || !handle) return;
    tracker_->addTransientAllocation(handle);
    if (inlineCount_ < inlineHandles_.size()) {
      inlineHandles_[inlineCount_++] = handle;
    } else {
      overflowHandles_.push_back(handle);
    }
  }

  void releaseAll() noexcept {
    if (!tracker_) {
      inlineCount_ = 0u;
      overflowHandles_.clear();
      return;
    }
    for (std::uint8_t i = 0u; i < inlineCount_; ++i) {
      tracker_->removeTransientAllocation(inlineHandles_[i]);
    }
    for (obj_handle_t h : overflowHandles_) {
      tracker_->removeTransientAllocation(h);
    }
    inlineCount_ = 0u;
    overflowHandles_.clear();
  }

private:
  ResidencySetTracker* tracker_ = nullptr;
  std::array<obj_handle_t, 8> inlineHandles_{};
  std::uint8_t inlineCount_ = 0u;
  std::vector<obj_handle_t> overflowHandles_{};
};

// RAII pin for static Metal 4 allocations (textures/heaps) that must remain
// resident in the static residency set until GPU completion.
class ScopedStaticResidencyPin {
public:
  explicit ScopedStaticResidencyPin(ResidencySetTracker* tracker) noexcept : tracker_(tracker) {}
  ~ScopedStaticResidencyPin() { releaseAll(); }
  ScopedStaticResidencyPin(const ScopedStaticResidencyPin&) = delete;
  ScopedStaticResidencyPin& operator=(const ScopedStaticResidencyPin&) = delete;

  void pin(obj_handle_t handle) noexcept {
    if (!tracker_ || !handle) return;
    tracker_->addAllocation(handle);
    if (inlineCount_ < inlineHandles_.size()) {
      inlineHandles_[inlineCount_++] = handle;
    } else {
      overflowHandles_.push_back(handle);
    }
  }

  void releaseAll() noexcept {
    if (!tracker_) {
      inlineCount_ = 0u;
      overflowHandles_.clear();
      return;
    }
    for (std::uint8_t i = 0u; i < inlineCount_; ++i) {
      tracker_->removeAllocation(inlineHandles_[i]);
    }
    for (obj_handle_t h : overflowHandles_) {
      tracker_->removeAllocation(h);
    }
    inlineCount_ = 0u;
    overflowHandles_.clear();
  }

private:
  ResidencySetTracker* tracker_ = nullptr;
  std::array<obj_handle_t, 8> inlineHandles_{};
  std::uint8_t inlineCount_ = 0u;
  std::vector<obj_handle_t> overflowHandles_{};
};

}  // namespace dxmt9
