#pragma once

#include "metal_base/dxmt9_objc_handle.hpp"
#include "metal_base/dxmt9_metal4_recording.hpp"
#include "resources/policy/dxmt9_replay_waterline.hpp"
#include "resources/heap/dxmt9_residency_set.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>

namespace dxmt9::metal4 {

/// Returns true when the OS is macOS 26.0+ and `device` supports
/// `MTLGPUFamilyMetal4`.
bool metal4SupportedOnDevice(metal_base::MtlDeviceRef device) noexcept;

/// Enables or disables dynamic logical-to-physical color attachment remapping
/// (`supportColorAttachmentMapping`) on an `MTL4RenderPassDescriptor*`.
bool setRenderPassSupportColorAttachmentMapping(void* renderPassDesc4, bool enable) noexcept;

/// Sets `MTL4RenderPipelineDescriptor.colorAttachmentMappingState` to
/// `Inherited` (dynamic subpass remapping) or `Identity`.
bool setPipelineColorAttachmentMappingInherited(void* renderPipelineDesc4, bool inherited) noexcept;

/// Applies a logical-to-physical color attachment mapping on an active
/// `id<MTL4RenderCommandEncoder>`. Entries equal to `0xff` are skipped.
bool applyColorAttachmentMap(void* renderEncoder4,
                             const std::array<std::uint8_t, 8>& logicalToPhysical,
                             std::uint8_t entryCount) noexcept;

/// Pure C++ state machine modeling `formal/tla/Metal4CommandAllocatorAndSync.tla`.
/// Tracks allocator lifecycle (`Free`, `Recording`, `InFlight(seq)`), enforcing
/// `NoResetWhileInFlight` (`lastSubmittedSeq <= completedSeq` before reuse) and
/// `SingleRecordingPerAllocator`.
class Metal4AllocatorRingPolicy {
public:
  enum class SlotState : std::uint8_t {
    Free = 0,
    Recording = 1,
    InFlight = 2,
  };

  struct Slot {
    SlotState state = SlotState::Free;
    std::uint64_t lastSubmittedSeq = 0;
  };

  explicit Metal4AllocatorRingPolicy(std::size_t initialSlots = 4u,
                                     std::size_t maxSlots = 16u) noexcept {
    init(initialSlots, maxSlots);
  }

  void init(std::size_t initialSlots, std::size_t maxSlots) noexcept {
    maxSlots_ = std::max<std::size_t>(1u, maxSlots);
    const std::size_t count = std::clamp<std::size_t>(initialSlots, 1u, maxSlots_);
    slots_.assign(count, Slot{});
  }

  std::optional<std::size_t> tryAcquire(std::uint64_t completedSeq, bool& outNeedsReset,
                                        bool& outGrew) noexcept {
    outNeedsReset = false;
    outGrew = false;

    for (std::size_t i = 0; i < slots_.size(); ++i) {
      if (slots_[i].state == SlotState::Free) {
        slots_[i].state = SlotState::Recording;
        return i;
      }
    }

    std::optional<std::size_t> reclaimIdx;
    for (std::size_t i = 0; i < slots_.size(); ++i) {
      if (slots_[i].state == SlotState::InFlight && slots_[i].lastSubmittedSeq <= completedSeq) {
        if (!reclaimIdx || slots_[i].lastSubmittedSeq < slots_[*reclaimIdx].lastSubmittedSeq) {
          reclaimIdx = i;
        }
      }
    }
    if (reclaimIdx) {
      slots_[*reclaimIdx].state = SlotState::Recording;
      slots_[*reclaimIdx].lastSubmittedSeq = 0;
      outNeedsReset = true;
      return *reclaimIdx;
    }

    if (slots_.size() < maxSlots_) {
      slots_.push_back(Slot{SlotState::Recording, 0});
      outGrew = true;
      return slots_.size() - 1u;
    }

    return std::nullopt;
  }

  void markSubmitted(std::size_t slot, std::uint64_t seq) noexcept {
    if (slot < slots_.size() && slots_[slot].state == SlotState::Recording) {
      slots_[slot].state = SlotState::InFlight;
      slots_[slot].lastSubmittedSeq = seq;
    }
  }

  void abortRecording(std::size_t slot) noexcept {
    if (slot < slots_.size() && slots_[slot].state == SlotState::Recording) {
      slots_[slot].state = SlotState::Free;
      slots_[slot].lastSubmittedSeq = 0;
    }
  }

  std::uint64_t oldestInFlightSeq() const noexcept {
    std::uint64_t oldest = std::numeric_limits<std::uint64_t>::max();
    bool found = false;
    for (const auto& s : slots_) {
      if (s.state == SlotState::InFlight) {
        oldest = std::min(oldest, s.lastSubmittedSeq);
        found = true;
      }
    }
    return found ? oldest : 0u;
  }

  std::size_t recordingCount() const noexcept {
    std::size_t n = 0;
    for (const auto& s : slots_) {
      if (s.state == SlotState::Recording) {
        ++n;
      }
    }
    return n;
  }

  std::size_t inFlightCount() const noexcept {
    std::size_t n = 0;
    for (const auto& s : slots_) {
      if (s.state == SlotState::InFlight) {
        ++n;
      }
    }
    return n;
  }

  std::size_t slotCount() const noexcept { return slots_.size(); }
  const Slot& slotAt(std::size_t idx) const noexcept { return slots_[idx]; }

private:
  std::size_t maxSlots_ = 16u;
  std::vector<Slot> slots_;
};

/// Owns the macOS 26+ `MTL4CommandQueue`, allocator ring, reusable command
/// buffers/argument tables, and completion feedback watermark. Pure C++ header.
class Metal4Context final : public Metal4LayerResidencyTarget {
  struct Passkey {};

public:
  explicit Metal4Context(Passkey) noexcept {}
  static std::unique_ptr<Metal4Context> create(metal_base::MtlDeviceRef device,
                                               ResidencySetTracker* residencySet) noexcept;

  ~Metal4Context() override;
  Metal4Context(const Metal4Context&) = delete;
  Metal4Context& operator=(const Metal4Context&) = delete;

  void* queueHandle() const noexcept override { return queue_.get(); }
  void ensureLayerResidencyAttached(obj_handle_t caMetalLayer) noexcept override;
  void addResidentAllocation(obj_handle_t allocation) noexcept override;
  void removeResidentAllocation(obj_handle_t allocation) noexcept override;
  void waitUntilGpuIdle() noexcept override { waitUntilIdle(); }
  void* createArgumentTable(std::uint32_t maxBuffers, std::uint32_t maxTextures,
                            std::uint32_t maxSamplers,
                            bool supportAttributeStrides = false) const noexcept;

  Metal4ActiveRecording beginCommandBuffer() noexcept;
  /// Ends encoding on `rec` so it can be staged in a multi-CB commit batch
  /// before calling `commitCommandBuffers`. Idempotent if already ended.
  void endCommandBuffer(Metal4ActiveRecording& rec) noexcept;
  void abortCommandBuffer(Metal4ActiveRecording& rec) noexcept;

  static constexpr std::size_t kMaxCommitBatch = 8u;

  /// Zero-allocation POD completion callback invoked from Metal 4 commit feedback.
  struct CommitCompletionCallback {
    using Fn = void (*)(void* userData, bool ok, double gpuStart, double gpuEnd) noexcept;
    Fn fn = nullptr;
    void* userData = nullptr;

    constexpr CommitCompletionCallback() noexcept = default;
    constexpr CommitCompletionCallback(Fn f, void* u) noexcept : fn(f), userData(u) {}

    explicit constexpr operator bool() const noexcept { return fn != nullptr; }
    void invoke(bool ok, double gpuStart, double gpuEnd) const noexcept {
      if (fn) fn(userData, ok, gpuStart, gpuEnd);
    }
  };
  static_assert(std::is_trivially_copyable_v<CommitCompletionCallback>,
                "CommitCompletionCallback must remain trivially copyable POD");

  struct BatchCommitEntry {
    Metal4ActiveRecording* recording = nullptr;
    CommitCompletionCallback onComplete{};
  };

  /// Commits a batch of `N` command buffers (`[q commit:cbs count:N options:]`)
  /// onto the single `MTL4CommandQueue`, sharing one pooled `MTL4CommitOptions`
  /// and feedback handler for the batch. Returns the last assigned sequence ID.
  std::uint64_t commitCommandBuffers(std::span<const BatchCommitEntry> entries,
                                     obj_handle_t drawable = kNullObjHandle,
                                     double minPresentDuration = 0.0,
                                     obj_handle_t extraSignalEvent = kNullObjHandle,
                                     std::uint64_t extraSignalValue = 0u,
                                     bool serializeWithPrevious = true,
                                     double presentAtTime = 0.0) noexcept;

  /// Commits `rec` onto the single `MTL4CommandQueue`. Thread-safe (serialized
  /// via `commitMutex_`): when `serializeWithPrevious` is false (DirectWire
  /// passes tracked by `CbHazardTracker`), CBs overlap on GPU with per-resource
  /// `barrierAfterQueueStages:` synchronization instead of full-queue drains;
  /// `queryCompletedSeq()` strictly follows `contiguousCompletedSeq_`.
  std::uint64_t commitCommandBuffer(Metal4ActiveRecording& rec, obj_handle_t drawable,
                                    double minPresentDuration, CommitCompletionCallback onComplete,
                                    obj_handle_t extraSignalEvent = kNullObjHandle,
                                    std::uint64_t extraSignalValue = 0u,
                                    bool serializeWithPrevious = true,
                                    double presentAtTime = 0.0) noexcept;

  std::uint64_t completedSeqLockFree() const noexcept {
    const std::uint64_t c = completedSeq_.load(std::memory_order_acquire);
    const std::uint64_t g = gpuCompletedSeq_.load(std::memory_order_acquire);
    return c > g ? c : g;
  }
  std::uint64_t queryCompletedSeq() const noexcept;
  std::uint64_t submittedSeq() const noexcept {
    return submittedSeq_.load(std::memory_order_acquire);
  }
  bool waitForGpuSeq(std::uint64_t targetSeq) noexcept;
  bool waitForSeq(std::uint64_t targetSeq) noexcept;
  void waitUntilIdle() noexcept;

private:
  struct AllocatorObj {
    metal_base::RetainedObjC<metal_base::Mtl4CommandAllocatorTag> allocator;
    metal_base::RetainedObjC<metal_base::Mtl4CommandBufferTag> commandBuffer;
    metal_base::RetainedObjC<metal_base::MtlSharedEventTag> doneEvent;
    std::uint64_t lastSubmittedSeq = 0;
  };

  metal_base::RetainedObjC<metal_base::MtlDeviceTag> device_;
  metal_base::RetainedObjC<metal_base::Mtl4CommandQueueTag> queue_;
  metal_base::RetainedObjC<metal_base::MtlSharedEventTag> completionEvent_;
  metal_base::RetainedObjC<metal_base::Mtl4ArgumentTableTag> vsTable_;
  metal_base::RetainedObjC<metal_base::Mtl4ArgumentTableTag> fsTable_;
  metal_base::RetainedObjC<metal_base::Mtl4ArgumentTableTag> auxFsTable_;
  ResidencySetTracker* residencySet_ = nullptr;

  std::mutex layerMutex_;
  // (CAMetalLayer*, retained MTLResidencySet*)
  std::vector<std::pair<void*, metal_base::RetainedObjC<metal_base::MtlResidencySetTag>>>
      attachedLayers_;

  std::mutex commitMutex_;
  mutable std::mutex allocMutex_;
  Metal4AllocatorRingPolicy ringPolicy_{4u, 16u};
  std::vector<AllocatorObj> allocators_;

  std::atomic<std::uint64_t> submittedSeq_{0};
  std::atomic<std::uint64_t> gpuCompletedSeq_{0};
  std::atomic<std::uint64_t> completedSeq_{0};
  resources::ReplayWaterlineTracker gpuCompletedWaterline_{};
  resources::ReplayWaterlineTracker completedWaterline_{};
  std::atomic<std::uint32_t> completionWaitersAtomic_{0u};
  std::mutex completionMutex_;
  std::condition_variable completionCv_;

  struct CommitFeedbackSlot {
    Metal4Context* ctx = nullptr;
    std::uint64_t firstSeq = 0;
    std::uint32_t count = 0;
    std::int32_t poolIndex = -1;  // >= 0: pooled slot; -1: heap-allocated fallback
    std::array<CommitCompletionCallback, kMaxCommitBatch> onCompletes{};
  };
  static_assert(std::is_trivially_copyable_v<CommitFeedbackSlot>,
                "CommitFeedbackSlot must remain trivially copyable POD");
  static constexpr std::size_t kFeedbackPoolSize = 64u;
  std::array<CommitFeedbackSlot, kFeedbackPoolSize> feedbackPool_{};
  // Per-slot cached heap-copied MTL4CommitFeedbackHandler block and
  // MTL4CommitOptions pointing at &feedbackPool_[idx] (retained +1, released in
  // ~Metal4Context()). Eliminates both per-CB block copies and per-CB
  // MTL4CommitOptions ObjC allocations on macOS 26 Metal 4.
  std::array<metal_base::RetainedObjC<metal_base::ObjcBlockTag>, kFeedbackPoolSize>
      feedbackHandlerBlocks_{};
  std::array<metal_base::RetainedObjC<metal_base::Mtl4CommitOptionsTag>, kFeedbackPoolSize>
      feedbackCommitOptions_{};
  std::atomic<std::uint64_t> feedbackFreeMask_{~0ull};

  CommitFeedbackSlot* acquireFeedbackSlot(
      std::uint64_t firstSeq, std::uint32_t count,
      std::span<const CommitCompletionCallback> onCompletes) noexcept;
  void releaseFeedbackSlot(CommitFeedbackSlot* slot) noexcept;

  void finishBatchCommitFeedback(
      std::uint64_t firstSeq, std::uint32_t count, bool ok, double gpuStart, double gpuEnd,
      const std::array<CommitCompletionCallback, kMaxCommitBatch>& onCompletes) noexcept;
};

}  // namespace dxmt9::metal4
