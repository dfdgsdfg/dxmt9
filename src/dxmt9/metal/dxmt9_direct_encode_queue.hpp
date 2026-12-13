#pragma once

#include "dxmt9_direct_wire_predicates.hpp"
#include "dxmt9_direct_wire_storage.hpp"
#include "dxmt9/device_c.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <variant>

namespace dxmt9::direct_wire {

struct DirectManagedMutationTask {
  DirectManagedMutationTask() = default;
  DirectManagedMutationTask(const DirectManagedMutationTask&) = delete;
  DirectManagedMutationTask& operator=(const DirectManagedMutationTask&) = delete;
  DirectManagedMutationTask(DirectManagedMutationTask&&) noexcept = default;
  DirectManagedMutationTask& operator=(DirectManagedMutationTask&&) noexcept = default;
  core::Handle buffer{};
  std::vector<std::byte> stagedBytes;
  std::uint64_t offset = 0, size = 0;
  bool (*applyFn)(void* ctx, const DirectManagedMutationTask&) noexcept = nullptr;
  void* applyCtx = nullptr;
  DirectWireOwner residencyLease;
};

struct DirectBufferUploadTask {
  DirectBufferUploadTask() = default;
  DirectBufferUploadTask(const DirectBufferUploadTask&) = delete;
  DirectBufferUploadTask& operator=(const DirectBufferUploadTask&) = delete;
  DirectBufferUploadTask(DirectBufferUploadTask&&) noexcept = default;
  DirectBufferUploadTask& operator=(DirectBufferUploadTask&&) noexcept = default;
  std::shared_ptr<void> ringOwner;
  D9CSharedUploadRingHeader* ringHeader = nullptr;
  d3d9::SharedUploadRingConsumerTracker* consumerTracker = nullptr;
  const std::uint8_t* ringData = nullptr;
  std::uint32_t ringCapacity = 0u;
  std::uint64_t advanceConsumerCursor = d3d9::kSharedUploadNoAdvance;
  std::vector<DirectBufferUploadCopy> copies;
  std::uint64_t totalBytes = 0u;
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
  std::vector<std::uint8_t> bytes;
  std::shared_ptr<void> completionToken;
};

struct DirectQueueItem {
  std::variant<ValidatedWireChunk, DirectManagedMutationTask, DirectBufferUploadTask,
               DirectTextureUploadTask, DirectBufferPatchTask>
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
  void setSharedProgress(D9CSharedQueueProgress* ptr, std::shared_ptr<void> lifetimeOwner) noexcept;
  void bumpSharedProgressEpoch() noexcept;
  std::uint32_t sharedProgressEpochFast() const noexcept {
    return deviceEpochAtomic_.load(std::memory_order_acquire);
  }
  std::size_t maxBytes() const noexcept { return maxBytes_; }
  bool isStoppedOrFailStopped() const;
  bool waitAdmission(std::size_t bytes);
  bool enqueueManagedMutation(DirectManagedMutationTask&& task, bool waitIfFull);
  bool enqueueBufferUpload(DirectBufferUploadTask&& task, bool waitIfFull);
  bool enqueueTextureUpload(DirectTextureUploadTask&& task, bool waitIfFull);
  bool enqueueBufferPatch(DirectBufferPatchTask&& task, bool waitIfFull);
  bool dequeueNext(DirectQueueItem& out, bool waitIfEmpty);
  void requestFlush();
  bool isFlushRequested() const;
  void requestFlushThroughSeq(std::uint64_t targetSeqId);
  void markSeqCommitted(std::uint64_t committedSeqId);
  bool isFlushRequestedForSeq(std::uint64_t seqId) const;
  using SharedCommandIngestFn = bool (*)(void* ctx) noexcept;
  void setSharedCommandIngestCallback(SharedCommandIngestFn fn, void* ctx,
                                      D9CSharedCommandRingHeader* hdr) noexcept;
  void clearSharedCommandIngestCallback() noexcept;
  bool pollSharedCommandIngest(DirectQueueItem* directOut = nullptr,
                               bool* tookDirect = nullptr) noexcept;
  void notifyConsumer() noexcept;
  bool hasAdmissionRoom(std::size_t bytes) const noexcept;
  DequeueStatus dequeueNextWireChunkForDeferred(DirectQueueItem& out,
                                                std::chrono::milliseconds timeout,
                                                std::uint64_t lastDeferredSeq = 0,
                                                bool allowManagedMutation = false);
  bool hasNextWireChunkReady() const;
  std::size_t peekQueuedWireChunkLookahead(std::span<ChunkLookaheadView> out) const noexcept;
  bool markItemEncoded(std::uint64_t fifoOrdinal);
  // On rejection ownership stays with the caller; never drops live GPU leases.
  bool recordPendingCompletion(DirectWireCompletionRecord&& completion);
  void recycleRetiredChunkVectors(ValidatedWireChunk& chunk) noexcept;
  bool markFailedPrefixDrained(std::uint64_t chunkSeqId);
  void markFailedPrefixDrainedFrom(std::uint64_t firstSeqId);
  bool advanceWaterlineAndRetire(std::uint64_t completedSeqId, std::uint64_t presentCompletedSeqId);
  void publishCompletedPresentOrdinal(std::uint64_t completedPresentOrdinal) noexcept;
  bool waitDrained();
  bool waitOrdinalEncoded(std::uint64_t targetOrdinal);
  void enterFailStop();
  void requestShutdown();
  DirectQueueProgress progress() const;
  DirectQueryFastProgress queryProgressFast() const noexcept {
    return {
        lastAdmittedSeqAtomic_.load(std::memory_order_acquire),
        completedSeqAtomic_.load(std::memory_order_acquire),
        failStopAtomic_.load(std::memory_order_acquire),
    };
  }
  std::uint64_t lastAdmittedSeqFast() const noexcept {
    return lastAdmittedSeqAtomic_.load(std::memory_order_acquire);
  }
  std::uint64_t lastAdmittedOrdinalFast() const noexcept {
    return lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire);
  }
  std::uint64_t encodedOrdinalFast() const noexcept {
    return encodedOrdinalAtomic_.load(std::memory_order_acquire);
  }
  std::uint64_t completedSeqIdFast() const noexcept {
    return completedSeqAtomic_.load(std::memory_order_acquire);
  }
  std::uint64_t presentCompletedSeqIdFast() const noexcept {
    return presentCompletedSeqAtomic_.load(std::memory_order_acquire);
  }
  bool isStoppedOrFailStoppedFast() const noexcept {
    return stoppedAtomic_.load(std::memory_order_acquire) ||
           failStopAtomic_.load(std::memory_order_acquire);
  }

private:
  bool enqueue(DirectQueueItem&& item, bool waitIfFull, std::uint64_t* outPresentOrdinal = nullptr,
               std::uint64_t* outFifoOrdinal = nullptr, std::uint64_t* outChunkSeqId = nullptr);
  bool waitOrdinalLocked(std::unique_lock<std::mutex>& lock, std::uint64_t target);
  void syncSharedFlushRequestLocked(D9CSharedCommandRingHeader* hdr) noexcept;
  bool spinWaitSharedCommandRing(D9CSharedCommandRingHeader* hdr,
                                 bool checkFlushRequests) const noexcept;
  std::size_t queuedItemsFast() const noexcept {
    const std::uint64_t h = spscHead_.load(std::memory_order_acquire);
    const std::uint64_t t = spscTail_.load(std::memory_order_acquire);
    return t >= h ? static_cast<std::size_t>(t - h) : 0u;
  }
  void broadcast();

  static constexpr std::size_t kSpscRingCapacity = 32u;
  static constexpr std::size_t kSpscRingMask = kSpscRingCapacity - 1u;
  static_assert((kSpscRingCapacity & kSpscRingMask) == 0u && kSpscRingCapacity > kDefaultMaxItems,
                "SPSC ring capacity must be a power of 2 > kDefaultMaxItems");

  const std::size_t effectiveMaxItems_;
  const std::size_t maxBytes_;
  // Serializes cold multi-producer uploads against hot worker ring polls
  // without ever blocking lock-free consumer dequeue/markItemEncoded/lookahead
  // or GPU completion retirement.
  mutable std::mutex producerMutex_;
  // Cold sleep/wake, flush-request, and GPU completion-retirement mutex.
  mutable std::mutex mutex_;
  std::condition_variable admissionCv_, consumerCv_, drainCv_;
  std::array<std::optional<DirectQueueItem>, kSpscRingCapacity> spscRing_{};
  alignas(128) std::atomic<std::uint64_t> spscTail_{0u};
  alignas(128) std::atomic<std::uint64_t> spscHead_{0u};
  std::atomic<std::uint64_t> nextExecuteOrdinalAtomic_{1u};
  std::atomic<std::uint64_t> executingOrdinalAtomic_{0u};
  bool flushRequested_ = false;
  std::uint64_t flushThroughSeqId_ = 0;
  std::uint64_t committedSeqId_ = 0;
  std::uint64_t acknowledgedSharedFlushSeq_ = 0;
  std::uint64_t failedSeqId_ = 0;  // Never advance success across a failed tail.
  std::size_t retiringCompletions_ = 0;
  std::atomic<std::uint32_t> admissionWaitersAtomic_{0u};
  std::atomic<std::uint32_t> drainWaitersAtomic_{0u};
  std::vector<DirectWireCompletionRecord> retiredCompletions_;
  std::atomic<std::uint64_t> lastAdmittedSeqAtomic_{0};
  std::atomic<std::uint64_t> lastAdmittedOrdinalAtomic_{0};
  std::atomic<std::uint64_t> lastPresentOrdinalAtomic_{0};
  std::atomic<std::uint64_t> encodedOrdinalAtomic_{0};
  std::atomic<std::uint64_t> completedSeqAtomic_{0};
  std::atomic<std::uint64_t> presentCompletedSeqAtomic_{0};
  std::atomic<std::uint64_t> committedSeqAtomic_{0};
  std::atomic<std::uint64_t> flushThroughSeqAtomic_{0};
  std::atomic<std::uint64_t> acknowledgedSharedFlushSeqAtomic_{0};
  std::atomic<std::size_t> queuedBytesAtomic_{0};
  std::atomic<std::uint32_t> deviceEpochAtomic_{0};
  std::atomic<bool> flushRequestedAtomic_{false};
  std::atomic<bool> consumerWaitingAtomic_{false};
  std::atomic<bool> failStopAtomic_{false};
  std::atomic<bool> stoppedAtomic_{false};
  std::atomic<bool> ingestEnabled_{false};
  std::atomic<std::uint32_t> ingestActiveCount_{0u};
  SharedCommandIngestFn ingestFn_ = nullptr;
  void* ingestCtx_ = nullptr;
  std::atomic<D9CSharedCommandRingHeader*> sharedRingHeaderAtomic_{nullptr};
  std::shared_ptr<void> sharedProgressOwner_;
  std::atomic<D9CSharedQueueProgress*> sharedProgressAtomic_{nullptr};
  DirectQueueProgress progress_;
  std::deque<DirectWireCompletionRecord> pending_;
};

}  // namespace dxmt9::direct_wire
