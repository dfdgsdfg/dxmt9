#pragma once

#include "../metal_base/dxmt9_metal_handle.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>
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

  void init(WMT::Device device) noexcept;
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

private:
  struct Entry {
    std::uint32_t refCount = 0u;
    void* retainedAlloc = nullptr;
    std::uint64_t retireAfterSeq = 0u;
    bool inDeferredList = false;
  };

  std::uint64_t currentRetireWatermark() const noexcept {
    const std::uint64_t sub = submittedSeq_.load(std::memory_order_acquire);
    const std::uint32_t rec = activeRecordings_.load(std::memory_order_acquire);
    return sub + static_cast<std::uint64_t>(rec);
  }

  // Isolated to Apple Silicon 128-byte cache lines to eliminate false sharing
  // between long-lived staticSet_ mutations and hot per-CB transientSet_ ops.
  struct alignas(128) SetState {
    mutable std::mutex mutex{};
    void* residencySet = nullptr;
    std::unordered_map<obj_handle_t, Entry> entries{};
    std::vector<obj_handle_t> deferredHandles{};
    std::atomic<bool> dirty{false};
    std::atomic<bool> hasDeferred{false};
  };

  void addToSet(SetState& s, obj_handle_t allocHandle) noexcept;
  void removeFromSet(SetState& s, obj_handle_t allocHandle) noexcept;
  void commitSetLocked(SetState& s, std::vector<void*>& toRelease) noexcept;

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

}  // namespace dxmt9
