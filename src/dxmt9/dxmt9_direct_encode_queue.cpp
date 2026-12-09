#include "dxmt9_direct_encode_queue.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace dxmt9::direct_wire {

DirectEncodeQueue::DirectEncodeQueue(std::size_t maxItems, std::size_t maxBytes)
    : maxBytes_(maxBytes), ring_(std::min(maxItems, kDefaultMaxItems)) {}

bool DirectEncodeQueue::enqueueWireChunk(ValidatedWireChunk&& chunk, bool waitIfFull,
    std::uint64_t* outPresentOrdinal, std::uint64_t* outFifoOrdinal,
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
    __atomic_store_n(&sharedProgress_->completedSeqId, progress_.completedSeqId,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&sharedProgress_->encodedOrdinal, progress_.encodedOrdinal,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&sharedProgress_->lastAdmittedOrdinal,
                     progress_.lastAdmittedOrdinal, __ATOMIC_RELEASE);
    __atomic_store_n(&sharedProgress_->deviceEpoch,
                     deviceEpochAtomic_.load(std::memory_order_acquire),
                     __ATOMIC_RELEASE);
    __atomic_store_n(&sharedProgress_->failStopOrLost,
                     (progress_.stopped || progress_.failStop) ? 1u : 0u,
                     __ATOMIC_RELEASE);
  }
}

void DirectEncodeQueue::bumpSharedProgressEpoch() noexcept {
  std::lock_guard lock(mutex_);
  const std::uint32_t next =
      deviceEpochAtomic_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->deviceEpoch, next, __ATOMIC_RELEASE);
  }
}

bool DirectEncodeQueue::enqueueManagedMutation(DirectManagedMutationTask&& task,
    bool waitIfFull) {
  DirectQueueItem item;
  item.chargedBytes = task.stagedBytes.size();
  item.payload = std::move(task);
  const auto& mutation = std::get<DirectManagedMutationTask>(item.payload);
  if (!mutation.applyFn || mutation.size != mutation.stagedBytes.size() ||
      mutation.offset > std::numeric_limits<std::uint64_t>::max() - mutation.size)
    return false;
  return enqueue(std::move(item), waitIfFull);
}

bool DirectEncodeQueue::enqueueBufferUpload(DirectBufferUploadTask&& task,
    bool waitIfFull) {
  if (task.advanceConsumerOffset != 0xffffffffu &&
      task.advanceConsumerOffset >= task.ringCapacity) {
    return false;
  }
  for (const auto& c : task.copies) {
    if (c.srcOffset > task.ringCapacity ||
        c.size > task.ringCapacity - c.srcOffset ||
        (c.size != 0u && (!c.dst || !task.ringData))) {
      return false;
    }
  }
  DirectQueueItem item;
  item.chargedBytes = std::max<std::size_t>(
      64u, task.copies.size() * sizeof(DirectBufferUploadCopy));
  if (item.chargedBytes > maxBytes_) {
    item.chargedBytes = maxBytes_;
  }
  item.payload = std::move(task);
  return enqueue(std::move(item), waitIfFull);
}

bool DirectEncodeQueue::enqueueTextureUpload(DirectTextureUploadTask&& task,
    bool waitIfFull) {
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
  admissionCv_.wait(lock, [&] {
    return progress_.stopped || progress_.failStop ||
        (progress_.queuedItems < ring_.size() && bytes <= maxBytes_ - progress_.queuedBytes);
  });
  return !progress_.stopped && !progress_.failStop;
}

bool DirectEncodeQueue::hasAdmissionRoom(std::size_t bytes) const noexcept {
  if (bytes == 0 || bytes > maxBytes_) return false;
  std::lock_guard lock(mutex_);
  return !progress_.stopped && !progress_.failStop && !ring_.empty() &&
      progress_.queuedItems < ring_.size() &&
      bytes <= maxBytes_ - progress_.queuedBytes;
}

void DirectEncodeQueue::setSharedCommandIngestCallback(
    SharedCommandIngestFn fn, void* ctx, D9CSharedCommandRingHeader* hdr) noexcept {
  {
    std::lock_guard lock(ingestCallbackMutex_);
    ingestFn_ = fn;
    ingestCtx_ = ctx;
    sharedRingHeaderAtomic_.store(hdr, std::memory_order_release);
  }
  notifyConsumer();
}

void DirectEncodeQueue::clearSharedCommandIngestCallback() noexcept {
  sharedRingHeaderAtomic_.store(nullptr, std::memory_order_release);
  notifyConsumer();
  std::lock_guard lock(ingestCallbackMutex_);
  ingestFn_ = nullptr;
  ingestCtx_ = nullptr;
}

bool DirectEncodeQueue::pollSharedCommandIngest() noexcept {
  auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
  if (!hdr) return false;
  if (__atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) <=
      __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE)) {
    return false;
  }
  std::lock_guard lock(ingestCallbackMutex_);
  if (!ingestFn_ || !ingestCtx_ || !sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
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
  if (waitIfFull) admissionCv_.wait(lock, [&] {
    return progress_.stopped || progress_.failStop || !full();
  });
  if (!canAdmitDirectWireIngress(true, true, true,
      progress_.stopped || progress_.failStop, full())) return false;
  // Check overflow before publishing ANY of the three independent identities.
  const auto max = std::numeric_limits<std::uint64_t>::max();
  auto* wire = std::get_if<ValidatedWireChunk>(&item.payload);
  if (progress_.lastAdmittedOrdinal == max || (wire &&
      (progress_.lastAdmittedSeqId == max || (wire->hasPresent && progress_.lastPresentOrdinal == max))))
    return false;
  item.fifoOrdinal = ++progress_.lastAdmittedOrdinal;
  lastAdmittedOrdinalAtomic_.store(item.fifoOrdinal, std::memory_order_release);
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->lastAdmittedOrdinal, item.fifoOrdinal,
                     __ATOMIC_RELEASE);
  }
  if (wire) {
    wire->chunkSeqId = ++progress_.lastAdmittedSeqId;
    lastAdmittedSeqAtomic_.store(progress_.lastAdmittedSeqId,
                                 std::memory_order_release);
    if (wire->hasPresent) wire->presentOrdinal = ++progress_.lastPresentOrdinal;
  }
  if (outPresentOrdinal) *outPresentOrdinal = wire ? wire->presentOrdinal : 0;
  if (outFifoOrdinal) *outFifoOrdinal = item.fifoOrdinal;
  if (outChunkSeqId) *outChunkSeqId = wire ? wire->chunkSeqId : 0;
  progress_.queuedBytes += item.chargedBytes;
  ring_[(head_ + progress_.queuedItems) % ring_.size()].emplace(std::move(item));
  ++progress_.queuedItems;
  lock.unlock();
  consumerCv_.notify_one();
  return true;
}

bool DirectEncodeQueue::dequeueNext(DirectQueueItem& out, bool waitIfEmpty) {
  for (;;) {
    {
      std::unique_lock lock(mutex_);
      if (progress_.stopped || progress_.failStop) {
        flushRequested_ = false;
        return false;
      }
      if (progress_.queuedItems != 0 && executingOrdinal_ == 0) {
        flushRequested_ = false;
        auto& item = *ring_[head_];
        if (!canExecuteDirectWireFifoItem(nextExecuteOrdinal_, item.fifoOrdinal,
            progress_.stopped || progress_.failStop)) return false;
        executingOrdinal_ = item.fifoOrdinal;
        progress_.queuedBytes -= item.chargedBytes;
        out = std::move(item);
        ring_[head_].reset();
        head_ = (head_ + 1) % ring_.size();
        --progress_.queuedItems;
        admissionCv_.notify_all();
        return true;
      }
      if (!waitIfEmpty) {
        flushRequested_ = false;
        return false;
      }
    }
    if (pollSharedCommandIngest()) {
      continue;
    }
    std::unique_lock lock(mutex_);
    if (progress_.stopped || progress_.failStop) {
      flushRequested_ = false;
      return false;
    }
    if (progress_.queuedItems != 0 && executingOrdinal_ == 0) {
      continue;
    }
    auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
    if (hdr != nullptr && executingOrdinal_ == 0) {
      const auto prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
      const auto cons = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE);
      if (prod > cons) {
        consumerCv_.wait_for(lock, std::chrono::milliseconds(1), [&] {
          return progress_.stopped || progress_.failStop ||
              (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
              sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
        });
        continue;
      }
      __atomic_store_n(&hdr->consumerSleeping, 1u, __ATOMIC_SEQ_CST);
      const auto prod2 = __atomic_load_n(&hdr->producerSeq, __ATOMIC_SEQ_CST);
      const auto cons2 = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_SEQ_CST);
      if (prod2 > cons2 ||
          (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
          progress_.stopped || progress_.failStop) {
        __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
        continue;
      }
      consumerCv_.wait(lock, [&] {
        return progress_.stopped || progress_.failStop ||
            (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
            __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_ACQUIRE) == 0u ||
            __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) >
                __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) ||
            sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
      __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
      continue;
    }
    consumerCv_.wait(lock, [&] {
      return progress_.stopped || progress_.failStop ||
          (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
          sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
    });
  }
}

void DirectEncodeQueue::requestFlush() {
  std::lock_guard lock(mutex_);
  flushRequested_ = true;
  consumerCv_.notify_one();
}

bool DirectEncodeQueue::isFlushRequested() const {
  std::lock_guard lock(mutex_);
  return flushRequested_;
}

void DirectEncodeQueue::requestFlushThroughSeq(std::uint64_t targetSeqId) {
  if (targetSeqId == 0 ||
      targetSeqId <= committedSeqAtomic_.load(std::memory_order_acquire) ||
      targetSeqId <= completedSeqAtomic_.load(std::memory_order_acquire) ||
      targetSeqId <= flushThroughSeqAtomic_.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard lock(mutex_);
  if (targetSeqId <= committedSeqId_ ||
      targetSeqId <= progress_.completedSeqId ||
      targetSeqId <= flushThroughSeqId_) {
    return;
  }
  flushThroughSeqId_ = targetSeqId;
  flushThroughSeqAtomic_.store(targetSeqId, std::memory_order_release);
  consumerCv_.notify_one();
}

void DirectEncodeQueue::markSeqCommitted(std::uint64_t committedSeqId) {
  std::lock_guard lock(mutex_);
  if (committedSeqId > committedSeqId_) {
    committedSeqId_ = committedSeqId;
    committedSeqAtomic_.store(committedSeqId_, std::memory_order_release);
  }
}

bool DirectEncodeQueue::isFlushRequestedForSeq(std::uint64_t seqId) const {
  std::lock_guard lock(mutex_);
  if (flushRequested_) return true;
  return flushThroughSeqId_ > committedSeqId_ &&
      flushThroughSeqId_ > progress_.completedSeqId &&
      seqId >= flushThroughSeqId_;
}

DequeueStatus DirectEncodeQueue::dequeueNextWireChunkForDeferred(DirectQueueItem& out,
    std::chrono::milliseconds timeout, std::uint64_t lastDeferredSeq,
    bool allowManagedMutation) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  const auto seqFlushPending = [&] {
    return flushThroughSeqId_ > committedSeqId_ &&
        flushThroughSeqId_ > progress_.completedSeqId;
  };
  for (;;) {
    {
      std::unique_lock lock(mutex_);
      if (progress_.stopped || progress_.failStop) return DequeueStatus::Stopped;
      if (lastDeferredSeq != 0 && seqFlushPending() &&
          lastDeferredSeq >= flushThroughSeqId_) {
        return DequeueStatus::FlushRequested;
      }
      if (progress_.queuedItems != 0 && executingOrdinal_ == 0) {
        auto& item = *ring_[head_];
        const auto* texTask = std::get_if<DirectTextureUploadTask>(&item.payload);
        if ((!allowManagedMutation &&
             std::holds_alternative<DirectManagedMutationTask>(item.payload)) ||
            (texTask && !texTask->inlineApplyFn)) {
          flushRequested_ = false;
          return DequeueStatus::FlushRequested;
        }
        if (!canExecuteDirectWireFifoItem(nextExecuteOrdinal_, item.fifoOrdinal,
            progress_.stopped || progress_.failStop)) return DequeueStatus::Stopped;
        flushRequested_ = false;
        executingOrdinal_ = item.fifoOrdinal;
        progress_.queuedBytes -= item.chargedBytes;
        out = std::move(item);
        ring_[head_].reset();
        head_ = (head_ + 1) % ring_.size();
        --progress_.queuedItems;
        admissionCv_.notify_all();
        return DequeueStatus::Item;
      }
      if (flushRequested_ || (seqFlushPending() && progress_.queuedItems == 0)) {
        flushRequested_ = false;
        return DequeueStatus::FlushRequested;
      }
    }
    if (pollSharedCommandIngest()) {
      continue;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return DequeueStatus::Timeout;
    }
    std::unique_lock lock(mutex_);
    if (progress_.stopped || progress_.failStop) return DequeueStatus::Stopped;
    if (lastDeferredSeq != 0 && seqFlushPending() &&
        lastDeferredSeq >= flushThroughSeqId_) {
      return DequeueStatus::FlushRequested;
    }
    if (progress_.queuedItems != 0 && executingOrdinal_ == 0) {
      continue;
    }
    if (flushRequested_ || (seqFlushPending() && progress_.queuedItems == 0)) {
      flushRequested_ = false;
      return DequeueStatus::FlushRequested;
    }
    auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
    bool timedOut = false;
    if (hdr != nullptr && executingOrdinal_ == 0) {
      const auto prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
      const auto cons = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE);
      if (prod > cons) {
        const auto wakeDeadline = std::min(
            deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(1));
        timedOut = !consumerCv_.wait_until(lock, wakeDeadline, [&] {
          return progress_.stopped || progress_.failStop || flushRequested_ ||
              (seqFlushPending() &&
               (lastDeferredSeq >= flushThroughSeqId_ || progress_.queuedItems == 0)) ||
              (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
              sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
        });
        if (!timedOut || std::chrono::steady_clock::now() < deadline) continue;
        return DequeueStatus::Timeout;
      }
      __atomic_store_n(&hdr->consumerSleeping, 1u, __ATOMIC_SEQ_CST);
      const auto prod2 = __atomic_load_n(&hdr->producerSeq, __ATOMIC_SEQ_CST);
      const auto cons2 = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_SEQ_CST);
      if (prod2 > cons2 ||
          progress_.stopped || progress_.failStop || flushRequested_ ||
          (seqFlushPending() &&
           (lastDeferredSeq >= flushThroughSeqId_ || progress_.queuedItems == 0)) ||
          (progress_.queuedItems != 0 && executingOrdinal_ == 0)) {
        __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
        continue;
      }
      timedOut = !consumerCv_.wait_until(lock, deadline, [&] {
        return progress_.stopped || progress_.failStop || flushRequested_ ||
            (seqFlushPending() &&
             (lastDeferredSeq >= flushThroughSeqId_ || progress_.queuedItems == 0)) ||
            (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
            __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_ACQUIRE) == 0u ||
            __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) >
                __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) ||
            sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
      __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
    } else {
      timedOut = !consumerCv_.wait_until(lock, deadline, [&] {
        return progress_.stopped || progress_.failStop || flushRequested_ ||
            (seqFlushPending() &&
             (lastDeferredSeq >= flushThroughSeqId_ || progress_.queuedItems == 0)) ||
            (progress_.queuedItems != 0 && executingOrdinal_ == 0) ||
            sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
    }
    if (progress_.stopped || progress_.failStop) return DequeueStatus::Stopped;
    if (lastDeferredSeq != 0 && seqFlushPending() &&
        lastDeferredSeq >= flushThroughSeqId_) {
      return DequeueStatus::FlushRequested;
    }
    if (progress_.queuedItems != 0 && executingOrdinal_ == 0) continue;
    if (flushRequested_ || (seqFlushPending() && progress_.queuedItems == 0)) {
      flushRequested_ = false;
      return DequeueStatus::FlushRequested;
    }
    if (timedOut) {
      if (pollSharedCommandIngest()) continue;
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
      fifoOrdinal != executingOrdinal_ || fifoOrdinal != progress_.encodedOrdinal + 1) return false;
  progress_.encodedOrdinal = fifoOrdinal;
  encodedOrdinalAtomic_.store(fifoOrdinal, std::memory_order_release);
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->encodedOrdinal, fifoOrdinal,
                     __ATOMIC_RELEASE);
  }
  nextExecuteOrdinal_ = fifoOrdinal + 1;
  executingOrdinal_ = 0;
  drainCv_.notify_all();
  consumerCv_.notify_one();
  return true;
}

bool DirectEncodeQueue::recordPendingCompletion(DirectWireCompletionRecord&& completion) {
  std::unique_lock lock(mutex_);
  if (completion.empty() || completion.chunkSeqId == 0 ||
      completion.chunkSeqId > progress_.lastAdmittedSeqId || pending_.contains(completion.chunkSeqId))
    return false;
  // Tail callbacks may publish before Encode transfers its ownership record.
  if (completion.chunkSeqId <= progress_.completedSeqId) {
    if (completion.terminalFailure) return false;
    const auto completed = progress_.completedSeqId;
    ++retiringCompletions_;
    lock.unlock();
    const bool ok = completion.retire(completed);
    lock.lock();
    --retiringCompletions_;
    return ok;
  }
  const auto seq = completion.chunkSeqId;
  // Allocate the map node BEFORE moving live ownership (allocation may throw).
  auto [it, inserted] = pending_.try_emplace(seq);
  if (!inserted) return false;
  it->second = std::move(completion);
  if (it->second.terminalFailure) {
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
  auto it = pending_.find(chunkSeqId);
  if (it == pending_.end() || !it->second.terminalFailure) return false;
  it->second.prefixDrained = true;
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
  for (auto& [seq, record] : pending_) {
    if (seq < firstSeqId) continue;
    record.terminalFailure = true;
    record.prefixDrained = true;
  }
  broadcast();
}

bool DirectEncodeQueue::advanceWaterlineAndRetire(std::uint64_t completedSeqId,
    std::uint64_t presentCompletedSeqId) {
  std::vector<DirectWireCompletionRecord> toRetire;
  std::unique_lock lock(mutex_);
  if (!directWireWaterlinesValid(presentCompletedSeqId, completedSeqId,
      progress_.lastAdmittedSeqId) || completedSeqId < progress_.completedSeqId ||
      presentCompletedSeqId < progress_.presentCompletedSeqId ||
      (failedSeqId_ != 0 && completedSeqId >= failedSeqId_)) return false;
  progress_.completedSeqId = completedSeqId;
  completedSeqAtomic_.store(completedSeqId, std::memory_order_release);
  if (sharedProgress_) {
    __atomic_store_n(&sharedProgress_->completedSeqId, completedSeqId,
                     __ATOMIC_RELEASE);
  }
  progress_.presentCompletedSeqId = presentCompletedSeqId;
  for (auto it = pending_.begin(); it != pending_.end();) {
    if (canRetireChunkCompletion(completedSeqId, it->second.chunkSeqId,
        it->second.terminalFailure, it->second.prefixDrained)) {
      toRetire.push_back(std::move(it->second));
      it = pending_.erase(it);
    } else {
      ++it;
    }
  }
  retiringCompletions_ += toRetire.size();
  lock.unlock();
  // Retire outside queue locks: ~D9CTexture/~D9CBuffer destroy hooks re-enter
  // CommandQueue::mutex_ via DeviceImpl::destroy*().
  for (auto& record : toRetire) {
    (void)record.retire(completedSeqId);
  }
  if (!toRetire.empty()) {
    lock.lock();
    retiringCompletions_ -= toRetire.size();
  }
  return true;
}

bool DirectEncodeQueue::waitOrdinalLocked(std::unique_lock<std::mutex>& lock, std::uint64_t target) {
  if (target > progress_.lastAdmittedOrdinal) return false;
  drainCv_.wait(lock, [&] {
    return progress_.encodedOrdinal >= target || progress_.stopped || progress_.failStop;
  });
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

} // namespace dxmt9::direct_wire
