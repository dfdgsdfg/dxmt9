#pragma once

#include "../winemetal/Metal.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace dxmt9 {

// Queue-wide MTLResidencySet tracker (macOS 26+ Metal 4, pure C++ header surface).
// Tracks long-lived heaps, standalone buffers/textures/surfaces, transient
// slabs, and direct-wire backend buffers so resources stay resident across all
// MTL4CommandBuffer submissions on the single MTL4CommandQueue.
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

  bool active() const noexcept {
    return active_.load(std::memory_order_acquire);
  }

  void addAllocation(obj_handle_t allocHandle) noexcept;
  void removeAllocation(obj_handle_t allocHandle) noexcept;
  void commitIfDirty() noexcept;

 private:
  std::mutex mutex_{};
  void* residencySet_ = nullptr;
  std::unordered_map<obj_handle_t, std::uint32_t> refCounts_{};
  std::vector<void*> pendingRelease_{};
  std::atomic<bool> active_{false};
  std::atomic<bool> dirty_{false};
};

// RAII pin for temporary Metal 4 allocations (readback/capture/seed buffers &
// staging textures) that must remain resident until GPU completion.
class ScopedResidencyPin {
 public:
  explicit ScopedResidencyPin(ResidencySetTracker* tracker) noexcept
      : tracker_(tracker) {}
  ~ScopedResidencyPin() { releaseAll(); }
  ScopedResidencyPin(const ScopedResidencyPin&) = delete;
  ScopedResidencyPin& operator=(const ScopedResidencyPin&) = delete;

  void pin(obj_handle_t handle) noexcept {
    if (!tracker_ || !handle) return;
    tracker_->addAllocation(handle);
    handles_.push_back(handle);
  }

  void releaseAll() noexcept {
    if (!tracker_) {
      handles_.clear();
      return;
    }
    for (obj_handle_t h : handles_) {
      tracker_->removeAllocation(h);
    }
    handles_.clear();
  }

 private:
  ResidencySetTracker* tracker_ = nullptr;
  std::vector<obj_handle_t> handles_{};
};

}  // namespace dxmt9
