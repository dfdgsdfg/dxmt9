#pragma once

#include "../winemetal/Metal.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace dxmt9 {

// Queue-wide MTLResidencySet tracker (macOS 15+, pure C++ header surface).
// Tracks long-lived heaps, standalone buffers/textures/surfaces, transient
// slabs, and direct-wire backend buffers so per-draw/per-pass useResource/useHeap
// calls can be elided while keeping resources resident across all command buffers.
class ResidencySetTracker {
 public:
  ResidencySetTracker() = default;
  ~ResidencySetTracker();
  ResidencySetTracker(const ResidencySetTracker&) = delete;
  ResidencySetTracker& operator=(const ResidencySetTracker&) = delete;

  void init(WMT::Device device, WMT::CommandQueue queue) noexcept;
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
  void* queue_ = nullptr;
  std::unordered_map<obj_handle_t, std::uint32_t> refCounts_{};
  std::vector<void*> pendingRelease_{};
  std::atomic<bool> active_{false};
  std::atomic<bool> dirty_{false};
};

}  // namespace dxmt9
