#pragma once

// Resource upload service. Owns a metal_base::MtlSharedEventRef to coordinate
// deferred staging uploads with the render queue: callers enqueue
// texture-level uploads (shared-mode bypasses the event; private-mode
// queues a staging→private blit) and the encode thread flushes the
// batch before each chunk via flushToWait(), which returns the
// (event, value) pair for the render command buffer to wait on.

#include "metal_base/dxmt9_objc_handle.hpp"
#include "dxmt9/core.hpp"
#include "resources/policy/dxmt9_query_upload_tracker.hpp"
#include "resources/pool/dxmt9_resource_pool.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace dxmt9 {

class CommandQueue;
struct SchedulingProgressTestAccess;

namespace resources {

class Initializer {
public:
  Initializer(CommandQueue& queue, Pool& pool, metal_base::MtlDeviceHandle device);
  Initializer(const Initializer&) = delete;
  Initializer& operator=(const Initializer&) = delete;

  // Upload a texture level. Shared-mode textures get an immediate
  // CPU-direct replaceRegion; private-mode textures get a staging
  // upload queued for the next flushToWait() call.
  void uploadTextureLevel(core::TextureHandle handle, std::uint32_t level, std::uint32_t width,
                          std::uint32_t height, std::uint32_t depth, std::uint32_t pitch,
                          std::uint32_t slicePitch, std::span<const std::uint8_t> bytes);

  // Queue an initial zero fill for backend-owned render target textures.
  // Private-mode textures use the same deferred staging path as app uploads;
  // shared-mode textures are written immediately by Pool::stageTextureUpload.
  void initializeTextureZero(core::TextureHandle handle);

  // Queue asynchronous GPU mipmap generation behind pending staging uploads
  // for `handle`; flushed with SharedEvent before the next render chunk.
  core::HResult enqueueGenerateMipmaps(core::TextureHandle handle);

  // Result of flushing any pending deferred uploads.
  //   event: the SharedEvent that will be signaled by our command
  //          buffer when the uploads finish on the GPU. Empty if the
  //          queue was constructed on a null device.
  //   value: the signal value produced by this flush (equal to our
  //          monotonic counter after any new flush, or the last
  //          previously-signaled value if no new work). 0 means no
  //          flush has ever happened — the caller should skip the
  //          wait-for-event encode.
  //   didFlush: true only when this call encoded and committed new
  //             staging work. Render encoders should wait only for new
  //             work; synchronous callers may still wait on value to
  //             join a previously flushed initializer command buffer.
  struct FlushResult {
    metal_base::MtlEventRef event{};
    std::uint64_t value = 0;
    bool didFlush = false;
  };
  FlushResult flushToWait();

  // Track C.1: extract all queued initializer ops (zero-init clears, deferred
  // staging blits, mipgen) so the DirectWire encoder can inline them into its
  // active Metal 4 command buffer without splitting CBs or emitting MTLStageAll.
  // Returns true iff at least one op was moved into `out`.
  bool takePendingOps(std::vector<Pool::StagingCopy>& out);

  // Caller must hold CommandQueue::mutex_. This is a queue-side boundary
  // predicate for EncodeSession append decisions; it does not flush work.
  bool hasPendingUploadsUnlocked() const noexcept;
  bool hasPendingUploadsAcquire() const noexcept {
    return hasPendingUploads_.load(std::memory_order_acquire);
  }
  struct QueryProgress {
    std::uint64_t published = 0, completed = 0;
    bool failed = false;
  };
  QueryProgress queryProgressUnlocked() noexcept;

private:
  FlushResult flushToWaitUnlocked();
  void failTextureUploadUnlocked() noexcept;
  void enqueuePendingUploadUnlocked(Pool::StagingCopy staging);

  friend struct dxmt9::SchedulingProgressTestAccess;

  CommandQueue* queue_;
  Pool* pool_;
  metal_base::MtlDeviceHandle device_;

  // Created with a real device; absent only on the null-device test path.
  metal_base::MtlSharedEventHandle event_;
  std::uint64_t nextEventValue_ = 1;
  std::uint64_t lastSignaledValue_ = 0;
  std::atomic<std::uint64_t> lastSignaledValueAtomic_{0};
  std::atomic<bool> hasPendingUploads_{false};
  std::vector<Pool::StagingCopy> pendingUploads_;
  // Async query mode retains a bounded FIFO of upload submissions so
  // shared-event signaling cannot hide an errored command buffer. Each entry
  // stores a tiny atomic status (0=Pending, 1=Complete, 2=Failed) updated by
  // Metal 4 commit feedback without capturing Initializer/Query lifetime.
  bool queryTrackingEnabled_ = false;
  query::UploadTracker<std::shared_ptr<std::atomic<std::uint8_t>>, 64> queryUploads_;

  // Reusable MTL4RenderPassDescriptor + 16-slot lock-free completion pool so
  // standalone initializer flushes avoid per-flush ObjC and heap allocations.
  metal_base::RetainedObjC<metal_base::Mtl4RenderPassDescTag> reusableClearDesc4_{};
  struct FlushCompletionSlot {
    Initializer* owner = nullptr;
    CommandQueue* queue = nullptr;
    std::int32_t poolIndex = -1;
    std::vector<Pool::StagingCopy> uploads;
    std::shared_ptr<std::atomic<std::uint8_t>> status;
  };
  static constexpr std::size_t kFlushPoolSize = 16u;
  std::array<FlushCompletionSlot, kFlushPoolSize> flushPool_{};
  std::atomic<std::uint32_t> flushFreeMask_{(1u << kFlushPoolSize) - 1u};
  FlushCompletionSlot* acquireFlushSlot() noexcept;
  void releaseFlushSlot(FlushCompletionSlot* slot) noexcept;
};

}  // namespace resources
}  // namespace dxmt9
