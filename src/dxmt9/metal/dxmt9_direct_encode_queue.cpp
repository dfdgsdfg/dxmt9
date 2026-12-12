#include "dxmt9_direct_encode_queue.hpp"

#include <algorithm>
#include <limits>
#include <thread>
#include <utility>

namespace dxmt9::direct_wire {

namespace {
inline void cpuRelax() noexcept {
#if defined(__aarch64__) || defined(_M_ARM64) || defined(__arm64ec__) || defined(_M_ARM64EC)
  asm volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
  __builtin_ia32_pause();
#endif
}

// Adaptive spin window before the worker parks on consumerCv_ and sets
// consumerSleeping=1. Tight pause spin for the first 25 us covers immediate
// burst chunks, followed by yield-assisted polling up to 100 us to suppress
// mid-frame PE->Unix doorbell syscalls without burning thermal headroom.
constexpr std::uint32_t kSharedRingSpinInnerBatch = 64u;
constexpr std::int64_t kSharedRingTightSpinUs = 25;
constexpr std::int64_t kSharedRingSpinWindowUs = 100;

// Encode-worker thread-local direct-handoff target: when the worker polls
// SharedCommandRing while DirectEncodeQueue is empty, the first admitted wire
// chunk moves directly into the worker's output slot instead of pushing to
// ring_[] and immediately re-locking to pop it.
thread_local DirectEncodeQueue* gWorkerDirectQueue = nullptr;
thread_local DirectQueueItem* gWorkerDirectOut = nullptr;
thread_local bool gWorkerTookDirect = false;
}  // namespace

DirectEncodeQueue::DirectEncodeQueue(std::size_t maxItems, std::size_t maxBytes)
    : maxBytes_(maxBytes), ring_(std::min(maxItems, kDefaultMaxItems)) {}

bool DirectEncodeQueue::enqueueWireChunk(ValidatedWireChunk&& chunk, bool waitIfFull,
                                         std::uint64_t* outPresentOrdinal,
                                         std::uint64_t* outFifoOrdinal,
                                         std::uint64_t* outChunkSeqId) {
  DirectQueueItem item;
  item.chargedBytes = chunk.slab.size();
  item.payload = std::move(chunk);
  const auto& wire = std::get<ValidatedWireChunk>(item.payload);
  if (wire.slab.empty() || wire.chunkSeqId != 0 || wire.presentOrdinal != 0) return false;
  return enqueue(std::move(item), waitIfFull, outPresentOrdinal, outFifoOrdinal, outChunkSeqId);
}

void DirectEncodeQueue::setSharedProgress(D9CSharedQueueProgress* ptr,
                                          std::shared_ptr<void> lifetimeOwner) noexcept {
  std::lock_guard lock(mutex_);
  sharedProgressOwner_ = std::move(lifetimeOwner);
  sharedProgress_ = ptr;
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->completedSeqId, progress_.completedSeqId, __ATOMIC_RELEASE);
    __atomic_store_n(&sharedProgress_->encodedOrdinal, progress_.encodedOrdinal, __ATOMIC_RELEASE);
    __atomic_store_n(&sharedProgress_->lastAdmittedOrdinal, progress_.lastAdmittedOrdinal,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&sharedProgress_->deviceEpoch,
                     deviceEpochAtomic_.load(std::memory_order_acquire), __ATOMIC_RELEASE);
    __atomic_store_n(&sharedProgress_->failStopOrLost,
                     (progress_.stopped || progress_.failStop) ? 1u : 0u, __ATOMIC_RELEASE);
  }
}

void DirectEncodeQueue::bumpSharedProgressEpoch() noexcept {
  std::lock_guard lock(mutex_);
  const std::uint32_t next = deviceEpochAtomic_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->deviceEpoch, next, __ATOMIC_RELEASE);
  }
}

bool DirectEncodeQueue::enqueueManagedMutation(DirectManagedMutationTask&& task, bool waitIfFull) {
  DirectQueueItem item;
  item.chargedBytes = task.stagedBytes.size();
  item.payload = std::move(task);
  const auto& mutation = std::get<DirectManagedMutationTask>(item.payload);
  if (!mutation.applyFn || mutation.size != mutation.stagedBytes.size() ||
      mutation.offset > std::numeric_limits<std::uint64_t>::max() - mutation.size)
    return false;
  return enqueue(std::move(item), waitIfFull);
}

bool DirectEncodeQueue::enqueueBufferUpload(DirectBufferUploadTask&& task, bool waitIfFull) {
  if (task.advanceConsumerOffset != 0xffffffffu &&
      task.advanceConsumerOffset >= task.ringCapacity) {
    return false;
  }
  for (const auto& c : task.copies) {
    if (c.srcOffset > task.ringCapacity || c.size > task.ringCapacity - c.srcOffset ||
        (c.size != 0u && (!c.dst || !task.ringData))) {
      return false;
    }
  }
  DirectQueueItem item;
  item.chargedBytes =
      std::max<std::size_t>(64u, task.copies.size() * sizeof(DirectBufferUploadCopy));
  if (item.chargedBytes > maxBytes_) {
    item.chargedBytes = maxBytes_;
  }
  item.payload = std::move(task);
  return enqueue(std::move(item), waitIfFull);
}

bool DirectEncodeQueue::enqueueTextureUpload(DirectTextureUploadTask&& task, bool waitIfFull) {
  if (!task.applyFn) {
    return false;
  }
  DirectQueueItem item;
  item.chargedBytes = std::clamp<std::size_t>(task.uploadBytes, 64u, maxBytes_);
  item.payload = std::move(task);
  return enqueue(std::move(item), waitIfFull);
}

bool DirectEncodeQueue::isStoppedOrFailStopped() const {
  std::lock_guard lock(mutex_);
  return progress_.stopped || progress_.failStop;
}
bool DirectEncodeQueue::waitAdmission(std::size_t bytes) {
  std::unique_lock lock(mutex_);
  if (bytes == 0 || bytes > maxBytes_ || ring_.empty()) return false;
  ++admissionWaiters_;
  admissionCv_.wait(lock, [&] {
    return progress_.stopped || progress_.failStop ||
           (progress_.queuedItems < ring_.size() && bytes <= maxBytes_ - progress_.queuedBytes);
  });
  --admissionWaiters_;
  return !progress_.stopped && !progress_.failStop;
}

bool DirectEncodeQueue::hasAdmissionRoom(std::size_t bytes) const noexcept {
  if (bytes == 0 || bytes > maxBytes_ || ring_.empty()) return false;
  if (stoppedAtomic_.load(std::memory_order_acquire) ||
      failStopAtomic_.load(std::memory_order_acquire)) {
    return false;
  }
  const std::size_t qItems = queuedItemsAtomic_.load(std::memory_order_acquire);
  const std::size_t qBytes = queuedBytesAtomic_.load(std::memory_order_acquire);
  return qItems < ring_.size() && qBytes <= maxBytes_ && bytes <= maxBytes_ - qBytes;
}

void DirectEncodeQueue::setSharedCommandIngestCallback(SharedCommandIngestFn fn, void* ctx,
                                                       D9CSharedCommandRingHeader* hdr) noexcept {
  ingestEnabled_.store(false, std::memory_order_seq_cst);
  sharedRingHeaderAtomic_.store(nullptr, std::memory_order_release);
  while (ingestActiveCount_.load(std::memory_order_acquire) != 0u) {
    cpuRelax();
  }
  ingestFn_ = fn;
  ingestCtx_ = ctx;
  sharedRingHeaderAtomic_.store(hdr, std::memory_order_release);
  if (fn && ctx && hdr) {
    ingestEnabled_.store(true, std::memory_order_release);
  }
  {
    std::lock_guard lock(mutex_);
    acknowledgedSharedFlushSeq_ = 0u;
    acknowledgedSharedFlushSeqAtomic_.store(0u, std::memory_order_release);
  }
  notifyConsumer();
}

void DirectEncodeQueue::publishCompletedPresentOrdinal(
    std::uint64_t completedPresentOrdinal) noexcept {
  if (auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
    std::uint64_t prev = __atomic_load_n(&hdr->completedPresentOrdinal, __ATOMIC_RELAXED);
    while (completedPresentOrdinal > prev &&
           !__atomic_compare_exchange_n(&hdr->completedPresentOrdinal, &prev,
                                        completedPresentOrdinal, true, __ATOMIC_RELEASE,
                                        __ATOMIC_RELAXED)) {
    }
  }
}

void DirectEncodeQueue::syncSharedFlushRequestLocked(D9CSharedCommandRingHeader* hdr) noexcept {
  if (!hdr) return;
  const auto reqFlush = __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_ACQUIRE);
  if (reqFlush <= acknowledgedSharedFlushSeq_) return;
  const auto cons = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE);
  if (cons < reqFlush) return;
  acknowledgedSharedFlushSeq_ = reqFlush;
  acknowledgedSharedFlushSeqAtomic_.store(reqFlush, std::memory_order_release);
  if (progress_.lastAdmittedSeqId > committedSeqId_ &&
      progress_.lastAdmittedSeqId > progress_.completedSeqId &&
      progress_.lastAdmittedSeqId > flushThroughSeqId_) {
    flushThroughSeqId_ = progress_.lastAdmittedSeqId;
    flushThroughSeqAtomic_.store(flushThroughSeqId_, std::memory_order_release);
  }
}

bool DirectEncodeQueue::spinWaitSharedCommandRing(D9CSharedCommandRingHeader* hdr,
                                                  bool checkFlushRequests) const noexcept {
  if (!hdr) return false;
  const auto ackFlush = acknowledgedSharedFlushSeqAtomic_.load(std::memory_order_acquire);
  const auto pollOnce = [&]() noexcept -> bool {
    if (stoppedAtomic_.load(std::memory_order_acquire) ||
        failStopAtomic_.load(std::memory_order_acquire) ||
        queuedItemsAtomic_.load(std::memory_order_acquire) != 0u ||
        sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr ||
        __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) >
            __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE)) {
      return true;
    }
    if (checkFlushRequests) {
      if (flushRequestedAtomic_.load(std::memory_order_acquire) ||
          __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_ACQUIRE) > ackFlush) {
        return true;
      }
      const auto fts = flushThroughSeqAtomic_.load(std::memory_order_acquire);
      if (fts > committedSeqAtomic_.load(std::memory_order_acquire) &&
          fts > completedSeqAtomic_.load(std::memory_order_acquire)) {
        return true;
      }
    }
    return false;
  };
  for (std::uint32_t i = 0u; i < kSharedRingSpinInnerBatch; ++i) {
    if (pollOnce()) return true;
    cpuRelax();
  }
  const auto start = std::chrono::steady_clock::now();
  const auto tightDeadline = start + std::chrono::microseconds(kSharedRingTightSpinUs);
  const auto deadline = start + std::chrono::microseconds(kSharedRingSpinWindowUs);
  while (true) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) break;
    if (now < tightDeadline) {
      for (std::uint32_t i = 0u; i < kSharedRingSpinInnerBatch; ++i) {
        if (pollOnce()) return true;
        cpuRelax();
      }
    } else {
      if (pollOnce()) return true;
      std::this_thread::yield();
    }
  }
  return false;
}

void DirectEncodeQueue::clearSharedCommandIngestCallback() noexcept {
  ingestEnabled_.store(false, std::memory_order_seq_cst);
  sharedRingHeaderAtomic_.store(nullptr, std::memory_order_release);
  notifyConsumer();
  while (ingestActiveCount_.load(std::memory_order_acquire) != 0u) {
    std::this_thread::yield();
  }
  ingestFn_ = nullptr;
  ingestCtx_ = nullptr;
}

bool DirectEncodeQueue::pollSharedCommandIngest(DirectQueueItem* directOut,
                                                bool* tookDirect) noexcept {
  if (tookDirect) *tookDirect = false;
  auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
  if (!hdr) return false;
  if (__atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) <=
      __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE)) {
    return false;
  }
  ingestActiveCount_.fetch_add(1u, std::memory_order_acq_rel);
  struct ActiveGuard {
    std::atomic<std::uint32_t>& count;
    DirectEncodeQueue* prevQueue;
    DirectQueueItem* prevOut;
    bool prevTook;
    bool* outTook;
    ~ActiveGuard() noexcept {
      if (outTook) *outTook = gWorkerTookDirect;
      gWorkerDirectQueue = prevQueue;
      gWorkerDirectOut = prevOut;
      gWorkerTookDirect = prevTook;
      count.fetch_sub(1u, std::memory_order_release);
    }
  } guard{ingestActiveCount_, gWorkerDirectQueue, gWorkerDirectOut, gWorkerTookDirect, tookDirect};
  if (directOut && tookDirect) {
    gWorkerDirectQueue = this;
    gWorkerDirectOut = directOut;
    gWorkerTookDirect = false;
  }
  if (!ingestEnabled_.load(std::memory_order_acquire) ||
      !sharedRingHeaderAtomic_.load(std::memory_order_acquire) || !ingestFn_ || !ingestCtx_) {
    return false;
  }
  return ingestFn_(ingestCtx_);
}

void DirectEncodeQueue::notifyConsumer() noexcept {
  std::lock_guard lock(mutex_);
  if (auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
    __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
  }
  consumerCv_.notify_one();
}

bool DirectEncodeQueue::enqueue(DirectQueueItem&& item, bool waitIfFull,
                                std::uint64_t* outPresentOrdinal, std::uint64_t* outFifoOrdinal,
                                std::uint64_t* outChunkSeqId) {
  std::unique_lock lock(mutex_);
  if (item.chargedBytes == 0 || item.chargedBytes > maxBytes_ || ring_.empty()) return false;
  const auto full = [&] {
    return progress_.queuedItems == ring_.size() ||
           item.chargedBytes > maxBytes_ - progress_.queuedBytes;
  };
  if (waitIfFull) {
    ++admissionWaiters_;
    admissionCv_.wait(lock, [&] { return progress_.stopped || progress_.failStop || !full(); });
    --admissionWaiters_;
  }
  if (!canAdmitDirectWireIngress(true, true, true, progress_.stopped || progress_.failStop, full()))
    return false;
  // Check overflow before publishing ANY of the three independent identities.
  const auto max = std::numeric_limits<std::uint64_t>::max();
  auto* wire = std::get_if<ValidatedWireChunk>(&item.payload);
  if (progress_.lastAdmittedOrdinal == max ||
      (wire && (progress_.lastAdmittedSeqId == max ||
                (wire->hasPresent && progress_.lastPresentOrdinal == max))))
    return false;
  item.fifoOrdinal = ++progress_.lastAdmittedOrdinal;
  lastAdmittedOrdinalAtomic_.store(item.fifoOrdinal, std::memory_order_release);
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->lastAdmittedOrdinal, item.fifoOrdinal, __ATOMIC_RELEASE);
  }
  if (wire) {
    wire->chunkSeqId = ++progress_.lastAdmittedSeqId;
    lastAdmittedSeqAtomic_.store(progress_.lastAdmittedSeqId, std::memory_order_release);
    if (wire->hasPresent) wire->presentOrdinal = ++progress_.lastPresentOrdinal;
  }
  if (outPresentOrdinal) *outPresentOrdinal = wire ? wire->presentOrdinal : 0;
  if (outFifoOrdinal) *outFifoOrdinal = item.fifoOrdinal;
  if (outChunkSeqId) *outChunkSeqId = wire ? wire->chunkSeqId : 0;
  // Direct worker handoff: bypass ring_[] push+pop when the encode worker is
  // polling SharedCommandRing into an empty idle queue. Subsequent chunks in
  // the same poll batch still land in ring_[] for multi-chunk TBDR lookahead.
  if (wire && gWorkerDirectQueue == this && gWorkerDirectOut != nullptr && !gWorkerTookDirect &&
      progress_.queuedItems == 0 && executingOrdinal_ == 0 &&
      canExecuteDirectWireFifoItem(nextExecuteOrdinal_, item.fifoOrdinal,
                                   progress_.stopped || progress_.failStop)) {
    flushRequested_ = false;
    flushRequestedAtomic_.store(false, std::memory_order_release);
    executingOrdinal_ = item.fifoOrdinal;
    *gWorkerDirectOut = std::move(item);
    gWorkerTookDirect = true;
    return true;
  }
  progress_.queuedBytes += item.chargedBytes;
  ring_[(head_ + progress_.queuedItems) % ring_.size()].emplace(std::move(item));
  ++progress_.queuedItems;
  queuedBytesAtomic_.store(progress_.queuedBytes, std::memory_order_release);
  queuedItemsAtomic_.store(progress_.queuedItems, std::memory_order_release);
  const bool shouldNotify = consumerWaitingAtomic_.load(std::memory_order_relaxed);
  lock.unlock();
  if (shouldNotify) {
    consumerCv_.notify_one();
  }
  return true;
}

bool DirectEncodeQueue::dequeueNext(DirectQueueItem& out, bool waitIfEmpty) {
  for (;;) {
    {
      std::unique_lock lock(mutex_);
      if (progress_.stopped || progress_.failStop) {
        flushRequested_ = false;
        flushRequestedAtomic_.store(false, std::memory_order_release);
        return false;
      }
      if (progress_.queuedItems != 0 && executingOrdinal_ == 0) {
        flushRequested_ = false;
        flushRequestedAtomic_.store(false, std::memory_order_release);
        auto& item = *ring_[head_];
        if (!canExecuteDirectWireFifoItem(nextExecuteOrdinal_, item.fifoOrdinal,
                                          progress_.stopped || progress_.failStop))
          return false;
        executingOrdinal_ = item.fifoOrdinal;
        progress_.queuedBytes -= item.chargedBytes;
        out = std::move(item);
        ring_[head_].reset();
        head_ = (head_ + 1) % ring_.size();
        --progress_.queuedItems;
        queuedBytesAtomic_.store(progress_.queuedBytes, std::memory_order_release);
        queuedItemsAtomic_.store(progress_.queuedItems, std::memory_order_release);
        if (admissionWaiters_ != 0u) {
          admissionCv_.notify_all();
        }
        return true;
      }
      if (!waitIfEmpty) {
        flushRequested_ = false;
        flushRequestedAtomic_.store(false, std::memory_order_release);
        return false;
      }
    }
    bool tookDirect = false;
    if (pollSharedCommandIngest(&out, &tookDirect)) {
      if (tookDirect) return true;
      continue;
    }
    if (auto* spinHdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
        spinHdr != nullptr && spinWaitSharedCommandRing(spinHdr, false)) {
      continue;
    }
    std::unique_lock lock(mutex_);
    if (progress_.stopped || progress_.failStop) {
      flushRequested_ = false;
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return false;
    }
    if (progress_.queuedItems != 0 && executingOrdinal_ == 0) {
      continue;
    }
    auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
    if (hdr != nullptr && executingOrdinal_ == 0) {
      syncSharedFlushRequestLocked(hdr);
      const auto prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
      const auto cons = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE);
      if (prod > cons) {
        consumerWaitingAtomic_.store(true, std::memory_order_relaxed);
        consumerCv_.wait_for(lock, std::chrono::milliseconds(1), [&] {
          return progress_.stopped || progress_.failStop ||
                 (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
                 sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
        });
        consumerWaitingAtomic_.store(false, std::memory_order_relaxed);
        continue;
      }
      __atomic_store_n(&hdr->consumerSleeping, 1u, __ATOMIC_SEQ_CST);
      const auto prod2 = __atomic_load_n(&hdr->producerSeq, __ATOMIC_SEQ_CST);
      const auto cons2 = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_SEQ_CST);
      if (prod2 > cons2 || (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
          progress_.stopped || progress_.failStop) {
        __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
        continue;
      }
      consumerWaitingAtomic_.store(true, std::memory_order_relaxed);
      consumerCv_.wait(lock, [&] {
        return progress_.stopped || progress_.failStop ||
               (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
               __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_ACQUIRE) == 0u ||
               __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) >
                   __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) ||
               sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
      consumerWaitingAtomic_.store(false, std::memory_order_relaxed);
      __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
      continue;
    }
    consumerWaitingAtomic_.store(true, std::memory_order_relaxed);
    consumerCv_.wait(lock, [&] {
      return progress_.stopped || progress_.failStop ||
             (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
             sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
    });
    consumerWaitingAtomic_.store(false, std::memory_order_relaxed);
  }
}

void DirectEncodeQueue::requestFlush() {
  std::lock_guard lock(mutex_);
  flushRequested_ = true;
  flushRequestedAtomic_.store(true, std::memory_order_release);
  consumerCv_.notify_one();
}

bool DirectEncodeQueue::isFlushRequested() const {
  return flushRequestedAtomic_.load(std::memory_order_acquire);
}

void DirectEncodeQueue::requestFlushThroughSeq(std::uint64_t targetSeqId) {
  if (targetSeqId == 0 || targetSeqId <= committedSeqAtomic_.load(std::memory_order_acquire) ||
      targetSeqId <= completedSeqAtomic_.load(std::memory_order_acquire) ||
      targetSeqId <= flushThroughSeqAtomic_.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard lock(mutex_);
  if (targetSeqId <= committedSeqId_ || targetSeqId <= progress_.completedSeqId ||
      targetSeqId <= flushThroughSeqId_) {
    return;
  }
  flushThroughSeqId_ = targetSeqId;
  flushThroughSeqAtomic_.store(targetSeqId, std::memory_order_release);
  consumerCv_.notify_one();
}

void DirectEncodeQueue::markSeqCommitted(std::uint64_t committedSeqId) {
  if (committedSeqId <= committedSeqAtomic_.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard lock(mutex_);
  if (committedSeqId > committedSeqId_) {
    committedSeqId_ = committedSeqId;
    committedSeqAtomic_.store(committedSeqId_, std::memory_order_release);
  }
}

bool DirectEncodeQueue::isFlushRequestedForSeq(std::uint64_t seqId) const {
  if (flushRequestedAtomic_.load(std::memory_order_acquire)) return true;
  const std::uint64_t fts = flushThroughSeqAtomic_.load(std::memory_order_acquire);
  return fts > committedSeqAtomic_.load(std::memory_order_acquire) &&
         fts > completedSeqAtomic_.load(std::memory_order_acquire) && seqId >= fts;
}

DequeueStatus DirectEncodeQueue::dequeueNextWireChunkForDeferred(DirectQueueItem& out,
                                                                 std::chrono::milliseconds timeout,
                                                                 std::uint64_t lastDeferredSeq,
                                                                 bool allowManagedMutation) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  const auto seqFlushPending = [&] {
    return flushThroughSeqId_ > committedSeqId_ && flushThroughSeqId_ > progress_.completedSeqId;
  };
  for (;;) {
    {
      std::unique_lock lock(mutex_);
      if (progress_.stopped || progress_.failStop) return DequeueStatus::Stopped;
      syncSharedFlushRequestLocked(sharedRingHeaderAtomic_.load(std::memory_order_acquire));
      if (lastDeferredSeq != 0 && seqFlushPending() && lastDeferredSeq >= flushThroughSeqId_) {
        return DequeueStatus::FlushRequested;
      }
      if (progress_.queuedItems != 0 && executingOrdinal_ == 0) {
        auto& item = *ring_[head_];
        const auto* texTask = std::get_if<DirectTextureUploadTask>(&item.payload);
        if ((!allowManagedMutation &&
             std::holds_alternative<DirectManagedMutationTask>(item.payload)) ||
            (texTask && !texTask->inlineApplyFn)) {
          flushRequested_ = false;
          flushRequestedAtomic_.store(false, std::memory_order_release);
          return DequeueStatus::FlushRequested;
        }
        if (!canExecuteDirectWireFifoItem(nextExecuteOrdinal_, item.fifoOrdinal,
                                          progress_.stopped || progress_.failStop))
          return DequeueStatus::Stopped;
        flushRequested_ = false;
        flushRequestedAtomic_.store(false, std::memory_order_release);
        executingOrdinal_ = item.fifoOrdinal;
        progress_.queuedBytes -= item.chargedBytes;
        out = std::move(item);
        ring_[head_].reset();
        head_ = (head_ + 1) % ring_.size();
        --progress_.queuedItems;
        queuedBytesAtomic_.store(progress_.queuedBytes, std::memory_order_release);
        queuedItemsAtomic_.store(progress_.queuedItems, std::memory_order_release);
        if (admissionWaiters_ != 0u) {
          admissionCv_.notify_all();
        }
        return DequeueStatus::Item;
      }
      if (flushRequested_ || (seqFlushPending() && progress_.queuedItems == 0)) {
        flushRequested_ = false;
        flushRequestedAtomic_.store(false, std::memory_order_release);
        return DequeueStatus::FlushRequested;
      }
    }
    bool tookDirect = false;
    if (pollSharedCommandIngest(&out, &tookDirect)) {
      if (tookDirect) return DequeueStatus::Item;
      continue;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return DequeueStatus::Timeout;
    }
    if (auto* spinHdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
        spinHdr != nullptr && spinWaitSharedCommandRing(spinHdr, true)) {
      continue;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return DequeueStatus::Timeout;
    }
    std::unique_lock lock(mutex_);
    if (progress_.stopped || progress_.failStop) return DequeueStatus::Stopped;
    auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
    syncSharedFlushRequestLocked(hdr);
    if (lastDeferredSeq != 0 && seqFlushPending() && lastDeferredSeq >= flushThroughSeqId_) {
      return DequeueStatus::FlushRequested;
    }
    if (progress_.queuedItems != 0 && executingOrdinal_ == 0) {
      continue;
    }
    if (flushRequested_ || (seqFlushPending() && progress_.queuedItems == 0)) {
      flushRequested_ = false;
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return DequeueStatus::FlushRequested;
    }
    bool timedOut = false;
    if (hdr != nullptr && executingOrdinal_ == 0) {
      const auto prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
      const auto cons = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE);
      if (prod > cons) {
        const auto wakeDeadline =
            std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(1));
        consumerWaitingAtomic_.store(true, std::memory_order_relaxed);
        timedOut = !consumerCv_.wait_until(lock, wakeDeadline, [&] {
          return progress_.stopped || progress_.failStop || flushRequested_ ||
                 (seqFlushPending() &&
                  (lastDeferredSeq >= flushThroughSeqId_ || progress_.queuedItems == 0)) ||
                 (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
                 __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_ACQUIRE) >
                     acknowledgedSharedFlushSeq_ ||
                 sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
        });
        consumerWaitingAtomic_.store(false, std::memory_order_relaxed);
        if (!timedOut || std::chrono::steady_clock::now() < deadline) continue;
        return DequeueStatus::Timeout;
      }
      __atomic_store_n(&hdr->consumerSleeping, 1u, __ATOMIC_SEQ_CST);
      const auto prod2 = __atomic_load_n(&hdr->producerSeq, __ATOMIC_SEQ_CST);
      const auto cons2 = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_SEQ_CST);
      const auto reqFlush2 = __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_SEQ_CST);
      if (prod2 > cons2 || reqFlush2 > acknowledgedSharedFlushSeq_ || progress_.stopped ||
          progress_.failStop || flushRequested_ ||
          (seqFlushPending() &&
           (lastDeferredSeq >= flushThroughSeqId_ || progress_.queuedItems == 0)) ||
          (progress_.queuedItems != 0 && executingOrdinal_ == 0)) {
        __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
        continue;
      }
      consumerWaitingAtomic_.store(true, std::memory_order_relaxed);
      timedOut = !consumerCv_.wait_until(lock, deadline, [&] {
        return progress_.stopped || progress_.failStop || flushRequested_ ||
               (seqFlushPending() &&
                (lastDeferredSeq >= flushThroughSeqId_ || progress_.queuedItems == 0)) ||
               (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
               __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_ACQUIRE) == 0u ||
               __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) >
                   __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) ||
               __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_ACQUIRE) >
                   acknowledgedSharedFlushSeq_ ||
               sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
      consumerWaitingAtomic_.store(false, std::memory_order_relaxed);
      __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
    } else {
      consumerWaitingAtomic_.store(true, std::memory_order_relaxed);
      timedOut = !consumerCv_.wait_until(lock, deadline, [&] {
        return progress_.stopped || progress_.failStop || flushRequested_ ||
               (seqFlushPending() &&
                (lastDeferredSeq >= flushThroughSeqId_ || progress_.queuedItems == 0)) ||
               (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
               sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
      consumerWaitingAtomic_.store(false, std::memory_order_relaxed);
    }
    if (progress_.stopped || progress_.failStop) return DequeueStatus::Stopped;
    if (lastDeferredSeq != 0 && seqFlushPending() && lastDeferredSeq >= flushThroughSeqId_) {
      return DequeueStatus::FlushRequested;
    }
    if (progress_.queuedItems != 0 && executingOrdinal_ == 0) continue;
    if (flushRequested_ || (seqFlushPending() && progress_.queuedItems == 0)) {
      flushRequested_ = false;
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return DequeueStatus::FlushRequested;
    }
    if (timedOut) {
      bool tookDirect = false;
      if (pollSharedCommandIngest(&out, &tookDirect)) {
        if (tookDirect) return DequeueStatus::Item;
        continue;
      }
      return DequeueStatus::Timeout;
    }
  }
}

bool DirectEncodeQueue::hasNextWireChunkReady() const {
  std::lock_guard lock(mutex_);
  return progress_.queuedItems > 0 && !progress_.stopped && !progress_.failStop &&
         ring_[head_].has_value() &&
         std::holds_alternative<ValidatedWireChunk>(ring_[head_]->payload);
}

std::size_t DirectEncodeQueue::peekQueuedWireChunkLookahead(
    std::span<ChunkLookaheadView> out) const noexcept {
  if (out.empty()) return 0u;
  std::lock_guard lock(mutex_);
  if (progress_.stopped || progress_.failStop || progress_.queuedItems == 0u) {
    return 0u;
  }
  const std::size_t limit = std::min(progress_.queuedItems, out.size());
  std::size_t count = 0u;
  for (std::size_t idx = 0u; idx < limit; ++idx) {
    const auto& slot = ring_[(head_ + idx) % ring_.size()];
    if (!slot || !std::holds_alternative<ValidatedWireChunk>(slot->payload)) {
      break;
    }
    const auto& wire = std::get<ValidatedWireChunk>(slot->payload);
    out[count++] = ChunkLookaheadView{
        std::span<const std::byte>(wire.slab.data(), wire.slab.size()),
        std::span<const DirectWireHandleRef>(wire.handles),
        wire.recordCount,
        wire.hasPresent,
        wire.hasReadback,
        wire.chunkSeqId,
    };
    if (wire.hasReadback) {
      break;
    }
  }
  return count;
}

bool DirectEncodeQueue::markItemEncoded(std::uint64_t fifoOrdinal) {
  std::lock_guard lock(mutex_);
  if (progress_.stopped || progress_.failStop || fifoOrdinal == 0 ||
      fifoOrdinal != executingOrdinal_ || fifoOrdinal != progress_.encodedOrdinal + 1)
    return false;
  progress_.encodedOrdinal = fifoOrdinal;
  encodedOrdinalAtomic_.store(fifoOrdinal, std::memory_order_release);
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->encodedOrdinal, fifoOrdinal, __ATOMIC_RELEASE);
  }
  nextExecuteOrdinal_ = fifoOrdinal + 1;
  executingOrdinal_ = 0;
  if (drainWaiters_ != 0u) {
    drainCv_.notify_all();
  }
  if (consumerWaitingAtomic_.load(std::memory_order_relaxed)) {
    consumerCv_.notify_one();
  }
  return true;
}

void DirectEncodeQueue::recycleRetiredChunkVectors(ValidatedWireChunk& chunk) noexcept {
  std::lock_guard lock(mutex_);
  if (retiredCompletions_.empty()) return;
  auto rec = std::move(retiredCompletions_.back());
  retiredCompletions_.pop_back();
  rec.swapVectorsInto(chunk);
}

bool DirectEncodeQueue::recordPendingCompletion(DirectWireCompletionRecord&& completion) {
  std::unique_lock lock(mutex_);
  const auto seq = completion.chunkSeqId;
  if (completion.empty() || seq == 0 || seq > progress_.lastAdmittedSeqId) return false;
  // Monotonic fast path: O(1) append when strictly greater than current tail.
  const bool appendBack = pending_.empty() || seq > pending_.back().chunkSeqId;
  auto insertPos = pending_.end();
  if (!appendBack) {
    insertPos = std::lower_bound(pending_.begin(), pending_.end(), seq,
                                 [](const DirectWireCompletionRecord& rec, std::uint64_t target) {
                                   return rec.chunkSeqId < target;
                                 });
    if (insertPos != pending_.end() && insertPos->chunkSeqId == seq) {
      return false;
    }
  }
  // Tail callbacks may publish before Encode transfers its ownership record.
  if (seq <= progress_.completedSeqId) {
    if (completion.terminalFailure) return false;
    const auto completed = progress_.completedSeqId;
    ++retiringCompletions_;
    lock.unlock();
    const bool ok = completion.retire(completed);
    lock.lock();
    --retiringCompletions_;
    return ok;
  }
  const bool isTerminal = completion.terminalFailure;
  if (appendBack) {
    pending_.push_back(std::move(completion));
  } else {
    pending_.insert(insertPos, std::move(completion));
  }
  if (isTerminal) {
    failedSeqId_ = failedSeqId_ == 0 ? seq : std::min(failedSeqId_, seq);
    progress_.failStop = true;
    failStopAtomic_.store(true, std::memory_order_release);
    if (sharedProgress_) {
      __atomic_store_n(&sharedProgress_->failStopOrLost, 1u, __ATOMIC_RELEASE);
    }
    broadcast();
  }
  return true;
}

bool DirectEncodeQueue::markFailedPrefixDrained(std::uint64_t chunkSeqId) {
  std::lock_guard lock(mutex_);
  auto it = std::lower_bound(pending_.begin(), pending_.end(), chunkSeqId,
                             [](const DirectWireCompletionRecord& rec, std::uint64_t target) {
                               return rec.chunkSeqId < target;
                             });
  if (it == pending_.end() || it->chunkSeqId != chunkSeqId || !it->terminalFailure) return false;
  it->prefixDrained = true;
  return true;
}

void DirectEncodeQueue::markFailedPrefixDrainedFrom(std::uint64_t firstSeqId) {
  std::lock_guard lock(mutex_);
  failedSeqId_ = failedSeqId_ == 0 ? firstSeqId : std::min(failedSeqId_, firstSeqId);
  progress_.failStop = true;
  failStopAtomic_.store(true, std::memory_order_release);
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->failStopOrLost, 1u, __ATOMIC_RELEASE);
  }
  auto it = std::lower_bound(pending_.begin(), pending_.end(), firstSeqId,
                             [](const DirectWireCompletionRecord& rec, std::uint64_t target) {
                               return rec.chunkSeqId < target;
                             });
  for (; it != pending_.end(); ++it) {
    it->terminalFailure = true;
    it->prefixDrained = true;
  }
  broadcast();
}

bool DirectEncodeQueue::advanceWaterlineAndRetire(std::uint64_t completedSeqId,
                                                  std::uint64_t presentCompletedSeqId) {
  std::array<std::optional<DirectWireCompletionRecord>, 8> inlineRetire{};
  std::size_t inlineCount = 0u;
  std::vector<DirectWireCompletionRecord> extraRetire;
  std::uint64_t maxRetiredProducerSeq = 0u;
  auto pushRetire = [&](DirectWireCompletionRecord&& rec) {
    if (rec.producerSeq > maxRetiredProducerSeq) {
      maxRetiredProducerSeq = rec.producerSeq;
    }
    if (inlineCount < inlineRetire.size()) {
      inlineRetire[inlineCount++].emplace(std::move(rec));
    } else {
      extraRetire.push_back(std::move(rec));
    }
  };
  std::unique_lock lock(mutex_);
  if (!directWireWaterlinesValid(presentCompletedSeqId, completedSeqId,
                                 progress_.lastAdmittedSeqId) ||
      completedSeqId < progress_.completedSeqId ||
      presentCompletedSeqId < progress_.presentCompletedSeqId ||
      (failedSeqId_ != 0 && completedSeqId >= failedSeqId_))
    return false;
  progress_.completedSeqId = completedSeqId;
  completedSeqAtomic_.store(completedSeqId, std::memory_order_release);
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->completedSeqId, completedSeqId, __ATOMIC_RELEASE);
  }
  progress_.presentCompletedSeqId = presentCompletedSeqId;
  presentCompletedSeqAtomic_.store(presentCompletedSeqId, std::memory_order_release);
  // O(1) front-pop fast path for monotonically completed chunks.
  while (!pending_.empty() && canRetireChunkCompletion(completedSeqId, pending_.front().chunkSeqId,
                                                       pending_.front().terminalFailure,
                                                       pending_.front().prefixDrained)) {
    pushRetire(std::move(pending_.front()));
    pending_.pop_front();
  }
  // Rare failure path: retire any drained terminal-failure records beyond front.
  if (failedSeqId_ != 0u && !pending_.empty()) {
    std::size_t writeIdx = 0u;
    for (std::size_t readIdx = 0u; readIdx < pending_.size(); ++readIdx) {
      auto& rec = pending_[readIdx];
      if (canRetireChunkCompletion(completedSeqId, rec.chunkSeqId, rec.terminalFailure,
                                   rec.prefixDrained)) {
        pushRetire(std::move(rec));
      } else {
        if (writeIdx != readIdx) {
          pending_[writeIdx] = std::move(rec);
        }
        ++writeIdx;
      }
    }
    pending_.resize(writeIdx);
  }
  const std::size_t totalRetired = inlineCount + extraRetire.size();
  retiringCompletions_ += totalRetired;
  lock.unlock();
  // Retire outside queue locks: ~D9CTexture/~D9CBuffer destroy hooks re-enter
  // CommandQueue::mutex_ via DeviceImpl::destroy*().
  for (std::size_t i = 0u; i < inlineCount; ++i) {
    (void)inlineRetire[i]->retire(completedSeqId);
  }
  for (auto& record : extraRetire) {
    (void)record.retire(completedSeqId);
  }
  if (maxRetiredProducerSeq != 0u) {
    if (auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
      std::uint64_t prev = __atomic_load_n(&hdr->completedProducerSeq, __ATOMIC_RELAXED);
      while (maxRetiredProducerSeq > prev &&
             !__atomic_compare_exchange_n(&hdr->completedProducerSeq, &prev, maxRetiredProducerSeq,
                                          true, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
      }
    }
  }
  if (totalRetired != 0u) {
    lock.lock();
    retiringCompletions_ -= totalRetired;
    constexpr std::size_t kMaxRecycledCompletions = 16u;
    for (std::size_t i = 0u;
         i < inlineCount && retiredCompletions_.size() < kMaxRecycledCompletions; ++i) {
      if (inlineRetire[i] && inlineRetire[i]->empty()) {
        retiredCompletions_.push_back(std::move(*inlineRetire[i]));
      }
    }
    for (auto& rec : extraRetire) {
      if (retiredCompletions_.size() >= kMaxRecycledCompletions) break;
      if (rec.empty()) {
        retiredCompletions_.push_back(std::move(rec));
      }
    }
  }
  return true;
}

bool DirectEncodeQueue::waitOrdinalLocked(std::unique_lock<std::mutex>& lock,
                                          std::uint64_t target) {
  if (target > progress_.lastAdmittedOrdinal) return false;
  ++drainWaiters_;
  drainCv_.wait(lock, [&] {
    return progress_.encodedOrdinal >= target || progress_.stopped || progress_.failStop;
  });
  --drainWaiters_;
  return progress_.encodedOrdinal >= target;
}
bool DirectEncodeQueue::waitDrained() {
  std::unique_lock lock(mutex_);
  return waitOrdinalLocked(lock, progress_.lastAdmittedOrdinal);
}
bool DirectEncodeQueue::waitOrdinalEncoded(std::uint64_t targetOrdinal) {
  std::unique_lock lock(mutex_);
  return waitOrdinalLocked(lock, targetOrdinal);
}
void DirectEncodeQueue::broadcast() {
  admissionCv_.notify_all();
  consumerCv_.notify_all();
  drainCv_.notify_all();
}
void DirectEncodeQueue::enterFailStop() {
  std::lock_guard lock(mutex_);
  progress_.failStop = true;
  failStopAtomic_.store(true, std::memory_order_release);
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->failStopOrLost, 1u, __ATOMIC_RELEASE);
  }
  broadcast();
}
void DirectEncodeQueue::requestShutdown() {
  std::lock_guard lock(mutex_);
  progress_.stopped = true;
  stoppedAtomic_.store(true, std::memory_order_release);
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->failStopOrLost, 1u, __ATOMIC_RELEASE);
  }
  broadcast();
}
DirectQueueProgress DirectEncodeQueue::progress() const {
  std::lock_guard lock(mutex_);
  auto result = progress_;
  result.pendingCompletions = pending_.size() + retiringCompletions_;
  return result;
}

}  // namespace dxmt9::direct_wire
