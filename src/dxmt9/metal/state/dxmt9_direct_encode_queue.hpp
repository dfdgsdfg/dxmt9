#pragma once

#include "metal/abi/dxmt9_direct_wire_predicates.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "resources/policy/dxmt9_managed_mutation_lease.hpp"
#include "dxmt9/device_c.h"
#include "dxmt9/thread_safety.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <variant>

namespace dxmt9::direct_wire {

struct DirectBufferUploadTask {
  DirectBufferUploadTask() = default;
  DirectBufferUploadTask(const DirectBufferUploadTask&) = delete;
  DirectBufferUploadTask& operator=(const DirectBufferUploadTask&) = delete;
  DirectBufferUploadTask(DirectBufferUploadTask&&) noexcept = default;
  DirectBufferUploadTask& operator=(DirectBufferUploadTask&&) noexcept = default;
  D9CSharedUploadRingHeader* ringHeader = nullptr;
  d3d9::SharedUploadRingConsumerTracker* consumerTracker = nullptr;
  const std::uint8_t* ringData = nullptr;
  std::uint32_t ringCapacity = 0u;
  std::uint64_t advanceConsumerCursor = d3d9::kSharedUploadNoAdvance;
  std::vector<DirectBufferUploadCopy> copies;
  std::uint64_t totalBytes = 0u;
  resources::ReplayTokenGuard replayToken;
};

using DirectInlineTextureEncodeFn = bool (*)(void* encoderCtx, core::TextureHandle handle,
                                             std::uint32_t level, std::uint32_t width,
                                             std::uint32_t height, std::uint32_t depth,
                                             std::uint32_t pitch, std::uint32_t slicePitch,
                                             const std::uint8_t* bytes,
                                             std::size_t byteCount) noexcept;

struct DirectTextureUploadTask {
  DirectTextureUploadTask() = default;
  DirectTextureUploadTask(const DirectTextureUploadTask&) = delete;
  DirectTextureUploadTask& operator=(const DirectTextureUploadTask&) = delete;
  DirectTextureUploadTask(DirectTextureUploadTask&&) noexcept = default;
  DirectTextureUploadTask& operator=(DirectTextureUploadTask&&) noexcept = default;
  std::shared_ptr<void> stateOwner;
  bool (*applyFn)(void* ctx) noexcept = nullptr;
  bool (*inlineApplyFn)(void* ctx, DirectInlineTextureEncodeFn encodeFn,
                        void* encoderCtx) noexcept = nullptr;
  bool (*recoverOnFailStopFn)(void* ctx) noexcept = nullptr;
  void* applyCtx = nullptr;
  std::size_t uploadBytes = 0u;
};

struct DirectBufferPatchTask {
  DirectBufferPatchTask() = default;
  DirectBufferPatchTask(const DirectBufferPatchTask&) = delete;
  DirectBufferPatchTask& operator=(const DirectBufferPatchTask&) = delete;
  DirectBufferPatchTask(DirectBufferPatchTask&&) noexcept = default;
  DirectBufferPatchTask& operator=(DirectBufferPatchTask&&) noexcept = default;
  core::Handle buffer{};
  std::uint64_t dstMetalHandle = 0u;
  std::uint64_t dstSubOffset = 0u;
  std::uint64_t dstOffset = 0u;
  std::shared_ptr<const resources::ManagedPendingPatchPayload> payload;
  std::shared_ptr<void> completionToken;
};

struct FailStopDroppedWork {
  std::vector<DirectBufferPatchTask> bufferPatches;
  std::vector<DirectTextureUploadTask> textureUploads;
  std::vector<DirectUpdateTextureDirtySnapshot> dirtySnapshots;
};

struct DirectQueueItem {
  std::variant<ValidatedWireChunk, DirectBufferUploadTask, DirectTextureUploadTask,
               DirectBufferPatchTask>
      payload;
  std::uint64_t fifoOrdinal = 0;
  std::size_t chargedBytes = 0;
};

enum class DequeueStatus { Item, FlushRequested, Timeout, Stopped };

struct DirectQueryFastProgress {
  std::uint64_t lastAdmittedSeqId = 0;
  std::uint64_t completedSeqId = 0;
  bool failStop = false;
};
struct DirectQueueProgress {
  std::uint64_t lastAdmittedOrdinal = 0, encodedOrdinal = 0;
  std::uint64_t lastAdmittedSeqId = 0, lastPresentOrdinal = 0;
  std::uint64_t completedSeqId = 0, presentCompletedSeqId = 0;
  std::size_t queuedItems = 0, queuedBytes = 0, pendingCompletions = 0;
  bool stopped = false, failStop = false;
};

// Queue-shared (R-BACK-43.4). One Encode consumer, one FIFO drain fence.
// Shutdown/fail-stop never fabricates GPU completion: the owner MUST drain and
// retire pending completion records before destruction (as for storage owners).
class DirectEncodeQueue {
public:
  static constexpr std::size_t kDefaultMaxItems = 31;
  static constexpr std::size_t kDefaultMaxBytes = 64u * 1024u * 1024u;
  explicit DirectEncodeQueue(std::size_t maxItems = kDefaultMaxItems,
                             std::size_t maxBytes = kDefaultMaxBytes);
  DirectEncodeQueue(const DirectEncodeQueue&) = delete;
  DirectEncodeQueue& operator=(const DirectEncodeQueue&) = delete;
  // Consumes ownership even on rejection; sequence identities change only on success.
  bool enqueueWireChunk(ValidatedWireChunk&& chunk, bool waitIfFull,
                        std::uint64_t* outPresentOrdinal = nullptr,
                        std::uint64_t* outFifoOrdinal = nullptr,
                        std::uint64_t* outChunkSeqId = nullptr);
  // Preserves `chunk` intact when rejected (e.g. non-blocking full queue), so
  // callers owning adopted shared-ring slabs can retry without releasing slot
  // ownership or re-running capture side effects (A7-P0-D2).
  bool enqueueWireChunkPreserve(ValidatedWireChunk& chunk, bool waitIfFull,
                                std::uint64_t* outPresentOrdinal = nullptr,
                                std::uint64_t* outFifoOrdinal = nullptr,
                                std::uint64_t* outChunkSeqId = nullptr);
  void setSharedProgress(D9CSharedQueueProgress* ptr, std::shared_ptr<void> lifetimeOwner) noexcept;
  void bumpSharedProgressEpoch() noexcept;
  std::uint32_t sharedProgressEpochFast() const noexcept DXMT9_NONBLOCKING {
    return deviceEpochAtomic_.load(std::memory_order_acquire);
  }
  std::size_t maxBytes() const noexcept { return maxBytes_; }
  bool isStoppedOrFailStopped() const;
  bool waitAdmission(std::size_t bytes);
  bool enqueueBufferUpload(DirectBufferUploadTask&& task, bool waitIfFull);
  // Preserves `task` intact when rejected so synchronous fallback copy and
  // replay-token lifetime remain valid.
  bool enqueueBufferUploadPreserve(DirectBufferUploadTask& task, bool waitIfFull);
  bool enqueueTextureUpload(DirectTextureUploadTask&& task, bool waitIfFull);
  bool enqueueBufferPatch(DirectBufferPatchTask&& task, bool waitIfFull);
  bool dequeueNext(DirectQueueItem& out, bool waitIfEmpty);
  void requestFlush();
  bool isFlushRequested() const;
  void requestFlushThroughSeq(std::uint64_t targetSeqId);
  void markSeqCommitted(std::uint64_t committedSeqId);
  bool isFlushRequestedForSeq(std::uint64_t seqId) const;
  using SharedCommandIngestFn = bool (*)(void* ctx) noexcept;
  using FailStopNotifierFn = void (*)(void* ctx) noexcept;
  using PacingWakeObserverFn = void (*)(void* ctx) noexcept;
  void setSharedCommandIngestCallback(SharedCommandIngestFn fn, void* ctx,
                                      D9CSharedCommandRingHeader* hdr) noexcept;
  void clearSharedCommandIngestCallback() noexcept;
  void setFailStopNotifier(FailStopNotifierFn fn, void* ctx) noexcept {
    std::lock_guard lock(mutex_);
    failStopNotifierFn_ = fn;
    failStopNotifierCtx_ = ctx;
  }
  void clearFailStopNotifier() noexcept {
    std::lock_guard lock(mutex_);
    failStopNotifierFn_ = nullptr;
    failStopNotifierCtx_ = nullptr;
  }
  void setFlightFailStopObserver(FailStopNotifierFn fn, void* ctx) noexcept {
    std::lock_guard lock(mutex_);
    flightFailStopFn_ = fn;
    flightFailStopCtx_ = ctx;
  }
  void clearFlightFailStopObserver() noexcept {
    std::lock_guard lock(mutex_);
    flightFailStopFn_ = nullptr;
    flightFailStopCtx_ = nullptr;
  }
  void setPacingWakeObserver(PacingWakeObserverFn fn, void* ctx) noexcept;
  void clearPacingWakeObserver() noexcept;
  void setPacingWaitActive(bool active) noexcept DXMT9_NONBLOCKING {
    pacingWaitActiveAtomic_.store(active, std::memory_order_seq_cst);
  }
  [[nodiscard]] bool hasSharedCommandsPendingFast() const noexcept DXMT9_NONBLOCKING;
  [[nodiscard]] bool hasSharedCommandsPendingSeqCst() const noexcept DXMT9_NONBLOCKING;
  bool pollSharedCommandIngest(DirectQueueItem* directOut = nullptr,
                               bool* tookDirect = nullptr) noexcept;
  void syncSharedFlushRequestNow() noexcept {
    if (auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
      syncSharedFlushRequestFast(hdr);
    }
  }
  void recordSharedSlotChunkSeq(std::uint64_t producerSeq,
                                std::uint64_t admittedChunkSeqId) noexcept;
  std::uint64_t acknowledgedSharedFlushSeqFast() const noexcept DXMT9_NONBLOCKING {
    return acknowledgedSharedFlushSeqAtomic_.load(std::memory_order_acquire);
  }
  std::uint64_t flushThroughSeqFast() const noexcept DXMT9_NONBLOCKING {
    return flushThroughSeqAtomic_.load(std::memory_order_acquire);
  }
  std::uint32_t spinMissStreakForTest() const noexcept DXMT9_NONBLOCKING {
    return spinMissStreak_.load(std::memory_order_acquire);
  }
  void notifyConsumer() noexcept;
  bool hasActiveIngestWorker() const noexcept DXMT9_NONBLOCKING {
    return ingestEnabled_.load(std::memory_order_acquire) &&
           sharedRingHeaderAtomic_.load(std::memory_order_acquire) != nullptr;
  }
  bool hasAdmissionRoom(std::size_t bytes) const noexcept DXMT9_NONBLOCKING;
  DequeueStatus dequeueNextWireChunkForDeferred(DirectQueueItem& out,
                                                std::chrono::milliseconds timeout,
                                                std::uint64_t lastDeferredSeq = 0);
  bool hasNextWireChunkReady() const;
  std::size_t peekQueuedWireChunkLookahead(std::span<ChunkLookaheadView> out) const noexcept;
  bool markItemEncoded(std::uint64_t fifoOrdinal);
  // On rejection ownership stays with the caller; never drops live GPU leases.
  bool recordPendingCompletion(DirectWireCompletionRecord&& completion);
  void recycleRetiredChunkVectors(ValidatedWireChunk& chunk) noexcept;
  bool markFailedPrefixDrained(std::uint64_t chunkSeqId);
  void markFailedPrefixDrainedFrom(std::uint64_t firstSeqId);
  bool advanceWaterlineAndRetire(std::uint64_t completedSeqId, std::uint64_t presentCompletedSeqId);
  void publishCompletedPresentOrdinal(std::uint64_t completedPresentOrdinal) noexcept
      DXMT9_NONBLOCKING;
  void advancePresentOrdinalFloor(std::uint64_t ordinalFloor) noexcept;
  bool waitDrained();
  bool waitOrdinalEncoded(std::uint64_t targetOrdinal);
  void enterFailStop();
  bool resetAfterFailStop(void (*onDroppedPatch)(void*,
                                                 const DirectBufferPatchTask&) noexcept = nullptr,
                          void* onDroppedPatchCtx = nullptr,
                          FailStopDroppedWork* outDropped = nullptr);
  void requestShutdown();
  DirectQueueProgress progress() const;
  DirectQueryFastProgress queryProgressFast() const noexcept DXMT9_NONBLOCKING {
    return {
        lastAdmittedSeqAtomic_.load(std::memory_order_acquire),
        completedSeqAtomic_.load(std::memory_order_acquire),
        failStopAtomic_.load(std::memory_order_acquire),
    };
  }
  std::uint64_t lastAdmittedSeqFast() const noexcept DXMT9_NONBLOCKING {
    return lastAdmittedSeqAtomic_.load(std::memory_order_acquire);
  }
  std::uint64_t lastAdmittedOrdinalFast() const noexcept DXMT9_NONBLOCKING {
    return lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire);
  }
  std::uint64_t encodedOrdinalFast() const noexcept DXMT9_NONBLOCKING {
    return encodedOrdinalAtomic_.load(std::memory_order_acquire);
  }
  std::uint64_t completedSeqIdFast() const noexcept DXMT9_NONBLOCKING {
    return completedSeqAtomic_.load(std::memory_order_acquire);
  }
  std::uint64_t presentCompletedSeqIdFast() const noexcept DXMT9_NONBLOCKING {
    return presentCompletedSeqAtomic_.load(std::memory_order_acquire);
  }
  bool isStoppedOrFailStoppedFast() const noexcept DXMT9_NONBLOCKING {
    return stoppedAtomic_.load(std::memory_order_acquire) ||
           failStopAtomic_.load(std::memory_order_acquire);
  }

private:
  struct FailStopNotification {
    FailStopNotifierFn fn = nullptr;
    void* ctx = nullptr;
    FailStopNotifierFn flightFn = nullptr;
    void* flightCtx = nullptr;
    PacingWakeObserverFn pacingWakeFn = nullptr;
    void* pacingWakeCtx = nullptr;
    void dispatch() const noexcept {
      if (flightFn) flightFn(flightCtx);
      if (fn) fn(ctx);
      if (pacingWakeFn) pacingWakeFn(pacingWakeCtx);
    }
  };
  void publishHealthWordLocked() noexcept DXMT9_REQUIRES(mutex_);
  [[nodiscard]] FailStopNotification enterFailStopLocked(bool shutdown = false) noexcept
      DXMT9_REQUIRES(mutex_);
  bool enqueue(DirectQueueItem& item, bool waitIfFull, std::uint64_t* outPresentOrdinal = nullptr,
               std::uint64_t* outFifoOrdinal = nullptr, std::uint64_t* outChunkSeqId = nullptr);
  bool waitOrdinalLocked(ScopedUniqueLock& lock, std::uint64_t target) DXMT9_REQUIRES(mutex_);
  void syncSharedFlushRequestFast(D9CSharedCommandRingHeader* hdr) noexcept DXMT9_NONBLOCKING;
  bool spinWaitSharedCommandRing(D9CSharedCommandRingHeader* hdr, bool checkFlushRequests) noexcept;
  void advancePendingRingHead() noexcept;
  bool tryPushRetiredPool(DirectWireCompletionRecord&& rec) noexcept;
  bool tryPopRetiredPool(DirectWireCompletionRecord& out) noexcept;
  std::size_t queuedItemsFast() const noexcept DXMT9_NONBLOCKING {
    const std::uint64_t h = spscHead_.load(std::memory_order_acquire);
    const std::uint64_t t = spscTail_.load(std::memory_order_acquire);
    return t >= h ? static_cast<std::size_t>(t - h) : 0u;
  }
  void broadcast();

  static constexpr std::size_t kSpscRingCapacity = 32u;
  static constexpr std::size_t kSpscRingMask = kSpscRingCapacity - 1u;
  static_assert((kSpscRingCapacity & kSpscRingMask) == 0u && kSpscRingCapacity > kDefaultMaxItems,
                "MPSC ring capacity must be a power of 2 > kDefaultMaxItems");

  static constexpr std::size_t kPendingRingCapacity = 128u;
  static constexpr std::size_t kPendingRingMask = kPendingRingCapacity - 1u;
  static constexpr std::size_t kRetiredPoolCapacity = 16u;
  static constexpr std::size_t kRetiredPoolMask = kRetiredPoolCapacity - 1u;

  struct MpscRingSlot {
    std::atomic<std::uint64_t> seq{0u};
    std::optional<DirectQueueItem> item;
  };

  struct PendingRingSlot {
    static_assert(kPendingRingCapacity >= 4u && (kPendingRingCapacity & kPendingRingMask) == 0u);
    static constexpr std::uint64_t ready(std::uint64_t index) noexcept {
      return (index & ~kPendingRingMask) | 1u;
    }
    static constexpr std::uint64_t claimed(std::uint64_t index) noexcept {
      return (index & ~kPendingRingMask) | 2u;
    }
    static constexpr std::uint64_t retired(std::uint64_t index) noexcept {
      return (index & ~kPendingRingMask) | 3u;
    }
    std::atomic<std::uint64_t> state{0u};
    std::atomic<std::uint64_t> chunkSeqId{0u};
    std::optional<DirectWireCompletionRecord> rec;
  };

  struct RetiredPoolSlot {
    std::atomic<std::uint64_t> seq{0u};
    std::optional<DirectWireCompletionRecord> rec;
  };

  static constexpr std::size_t kSharedSlotSeqMapSize = 64u;
  static constexpr std::size_t kSharedSlotSeqMapMask = kSharedSlotSeqMapSize - 1u;
  struct SharedSlotSeqMapEntry {
    std::atomic<std::uint64_t> producerSeq{0u};
    std::atomic<std::uint64_t> chunkSeqId{0u};
  };

  const std::size_t effectiveMaxItems_;
  const std::size_t maxBytes_;
  // Cold sleep/wake, fail-stop, shutdown, and out-of-order completion fallback mutex.
  // Never acquired on steady-state enqueue, dequeue, commit, retire, or recycle.
  mutable std::mutex mutex_;
  // Innermost leaf mutex serializing waterline advances against fail-stop / failedSeqId
  // transitions (lock order: mutex_ -> waterlineMutex_; never invokes callbacks).
  mutable std::mutex waterlineMutex_ DXMT9_ACQUIRED_AFTER(mutex_);
  std::condition_variable admissionCv_, consumerCv_, drainCv_;
  std::array<MpscRingSlot, kSpscRingCapacity> spscRing_{};
  alignas(128) std::atomic<std::uint64_t> spscTail_{0u};
  alignas(128) std::atomic<std::uint64_t> spscHead_{0u};
  std::atomic<std::uint64_t> nextExecuteOrdinalAtomic_{1u};
  std::atomic<std::uint64_t> executingOrdinalAtomic_{0u};
  std::atomic<std::uint64_t> failedSeqIdAtomic_{0u};  // Never advance success across a failed tail.
  std::atomic<std::size_t> retiringCompletionsAtomic_{0u};
  std::atomic<std::size_t> fastPendingCountAtomic_{0u};
  std::atomic<std::size_t> coldPendingActiveAtomic_{0u};
  std::atomic<std::uint32_t> admissionWaitersAtomic_{0u};
  std::atomic<std::uint32_t> drainWaitersAtomic_{0u};
  // Lock-free monotonic completion ring (fast path).
  std::array<PendingRingSlot, kPendingRingCapacity> pendingRing_{};
  alignas(64) std::atomic<std::uint64_t> pendingTail_{0u};
  alignas(64) std::atomic<std::uint64_t> pendingHead_{0u};
  std::atomic<std::uint64_t> lastFastPendingSeqAtomic_{0u};
  // Lock-free bounded MPMC recycling pool for retired completion vectors.
  std::array<RetiredPoolSlot, kRetiredPoolCapacity> retiredPool_{};
  alignas(64) std::atomic<std::uint64_t> retiredTail_{0u};
  alignas(64) std::atomic<std::uint64_t> retiredHead_{0u};
  std::atomic<std::uint64_t> lastAdmittedSeqAtomic_{0};
  std::atomic<std::uint64_t> lastAdmittedOrdinalAtomic_{0};
  std::atomic<std::uint64_t> lastPresentOrdinalAtomic_{0};
  std::atomic<std::uint64_t> encodedOrdinalAtomic_{0};
  std::atomic<std::uint64_t> completedSeqAtomic_{0};
  std::atomic<std::uint64_t> presentCompletedSeqAtomic_{0};
  std::atomic<std::uint64_t> committedSeqAtomic_{0};
  std::atomic<std::uint64_t> flushThroughSeqAtomic_{0};
  std::atomic<std::uint64_t> acknowledgedSharedFlushSeqAtomic_{0};
  std::array<SharedSlotSeqMapEntry, kSharedSlotSeqMapSize> sharedSlotSeqMap_{};
  std::atomic<std::size_t> queuedBytesAtomic_{0};
  std::atomic<std::uint32_t> deviceEpochAtomic_{0};
  std::atomic<bool> flushRequestedAtomic_{false};
  std::atomic<bool> consumerWaitingAtomic_{false};
  std::atomic<bool> pacingWaitActiveAtomic_{false};
  std::atomic<bool> failStopAtomic_{false};
  std::atomic<bool> stoppedAtomic_{false};
  std::atomic<bool> ingestEnabled_{false};
  std::atomic<std::uint32_t> ingestActiveCount_{0u};
  SharedCommandIngestFn ingestFn_ = nullptr;
  void* ingestCtx_ = nullptr;
  std::atomic<std::uint32_t> spinMissStreak_{0u};
  FailStopNotifierFn failStopNotifierFn_ DXMT9_GUARDED_BY(mutex_) = nullptr;
  void* failStopNotifierCtx_ DXMT9_GUARDED_BY(mutex_) = nullptr;
  FailStopNotifierFn flightFailStopFn_ DXMT9_GUARDED_BY(mutex_) = nullptr;
  void* flightFailStopCtx_ DXMT9_GUARDED_BY(mutex_) = nullptr;
  PacingWakeObserverFn pacingWakeFn_ DXMT9_GUARDED_BY(mutex_) = nullptr;
  void* pacingWakeCtx_ DXMT9_GUARDED_BY(mutex_) = nullptr;
  std::atomic<D9CSharedCommandRingHeader*> sharedRingHeaderAtomic_{nullptr};
  std::shared_ptr<void> sharedProgressOwner_;
  std::atomic<D9CSharedQueueProgress*> sharedProgressAtomic_{nullptr};
  // Cold fallback for out-of-order/terminal completion records (protected by mutex_).
  std::deque<DirectWireCompletionRecord> pending_ DXMT9_GUARDED_BY(mutex_);
};

}  // namespace dxmt9::direct_wire
