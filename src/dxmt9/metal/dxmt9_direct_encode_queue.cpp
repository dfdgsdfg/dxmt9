#include "dxmt9_direct_encode_queue.hpp"
#include "../tracing/dxmt9_trace_bindings.hpp"

#include <algorithm>
#include <limits>
#include <thread>
#include <utility>
#ifdef __APPLE__
#include <mach/mach_time.h>
#endif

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
// burst chunks, followed by yield-assisted polling up to 100 us using
// zero-syscall mach_approximate_time() to suppress PE->Unix doorbell syscalls
// without burning clock_gettime overhead.
constexpr std::uint32_t kSharedRingSpinInnerBatch = 128u;
constexpr std::int64_t kSharedRingTightSpinUs = 25;
constexpr std::int64_t kSharedRingSpinWindowUs = 100;

#ifdef __APPLE__
struct MachTimebaseScale {
  std::uint32_t numer = 1u;
  std::uint32_t denom = 1u;
  MachTimebaseScale() noexcept {
    mach_timebase_info_data_t info{};
    if (mach_timebase_info(&info) == KERN_SUCCESS && info.numer != 0u && info.denom != 0u) {
      numer = info.numer;
      denom = info.denom;
    }
  }
};

inline std::uint64_t microsecondsToMachTicks(std::int64_t us) noexcept {
  static const MachTimebaseScale scale{};
  const std::uint64_t ns = static_cast<std::uint64_t>(us > 0 ? us : 0) * 1000ull;
  return (ns * static_cast<std::uint64_t>(scale.denom)) / static_cast<std::uint64_t>(scale.numer);
}
#endif

// Encode-worker thread-local direct-handoff target: when the worker polls
// SharedCommandRing while DirectEncodeQueue is empty, the first admitted wire
// chunk moves directly into the worker's output slot instead of pushing to
// ring_[] and immediately re-locking to pop it.
thread_local DirectEncodeQueue* gWorkerDirectQueue = nullptr;
thread_local DirectQueueItem* gWorkerDirectOut = nullptr;
thread_local bool gWorkerTookDirect = false;

tracing::TraceScope queueWaitScope(tracing::EventId begin, tracing::EventId end,
                                   const DirectEncodeQueue* queue,
                                   std::uint64_t workId = 0u) noexcept {
  if (!tracing::enabled()) return {};
  return tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                             static_cast<std::uint16_t>(begin),
                             static_cast<std::uint16_t>(end), 0u,
                             workId, tracing::owner_id(queue));
}

bool isUploadTask(const DirectQueueItem& item) noexcept {
  return std::holds_alternative<DirectManagedMutationTask>(item.payload) ||
         std::holds_alternative<DirectBufferUploadTask>(item.payload) ||
         std::holds_alternative<DirectTextureUploadTask>(item.payload);
}

void recordQueuePublish(const DirectEncodeQueue* queue, std::uint64_t chunkSeqId) noexcept {
  if (!tracing::enabled()) return;
  tracing::TraceEvent ev{};
  ev.timestamp_ns = tracing::now_ns();
  ev.work_id = chunkSeqId;
  ev.arg0 = tracing::owner_id(queue);
  ev.event_id = static_cast<std::uint16_t>(tracing::EventId::QueuePublish);
  ev.category = static_cast<std::uint8_t>(tracing::Category::Queue);
  ev.phase = static_cast<std::uint8_t>(tracing::Phase::Instant);
  (void)tracing::emit(ev);
}
}  // namespace

DirectEncodeQueue::DirectEncodeQueue(std::size_t maxItems, std::size_t maxBytes)
    : effectiveMaxItems_(std::min(maxItems, kDefaultMaxItems)), maxBytes_(maxBytes) {}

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
  sharedProgressAtomic_.store(ptr, std::memory_order_release);
  if (ptr) {
    __atomic_store_n(&ptr->completedSeqId, completedSeqAtomic_.load(std::memory_order_acquire),
                     __ATOMIC_RELEASE);
    __atomic_store_n(&ptr->encodedOrdinal, encodedOrdinalAtomic_.load(std::memory_order_acquire),
                     __ATOMIC_RELEASE);
    __atomic_store_n(&ptr->lastAdmittedOrdinal,
                     lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire), __ATOMIC_RELEASE);
    __atomic_store_n(&ptr->deviceEpoch, deviceEpochAtomic_.load(std::memory_order_acquire),
                     __ATOMIC_RELEASE);
    __atomic_store_n(&ptr->failStopOrLost, isStoppedOrFailStoppedFast() ? 1u : 0u,
                     __ATOMIC_RELEASE);
  }
}

void DirectEncodeQueue::bumpSharedProgressEpoch() noexcept {
  std::lock_guard lock(mutex_);
  const std::uint32_t next = deviceEpochAtomic_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
  if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
    __atomic_store_n(&sp->deviceEpoch, next, __ATOMIC_RELEASE);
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

bool DirectEncodeQueue::enqueueBufferPatch(DirectBufferPatchTask&& task, bool waitIfFull) {
  if (!task.buffer || task.dstMetalHandle == 0u || task.bytes.empty()) {
    return false;
  }
  DirectQueueItem item;
  item.chargedBytes = std::clamp<std::size_t>(task.bytes.size(), 64u, maxBytes_);
  item.payload = std::move(task);
  return enqueue(std::move(item), waitIfFull);
}

bool DirectEncodeQueue::isStoppedOrFailStopped() const {
  return isStoppedOrFailStoppedFast();
}
bool DirectEncodeQueue::waitAdmission(std::size_t bytes) {
  if (bytes == 0 || bytes > maxBytes_ || effectiveMaxItems_ == 0u) return false;
  if (isStoppedOrFailStoppedFast()) return false;
  if (queuedItemsFast() < effectiveMaxItems_ &&
      bytes <= maxBytes_ - queuedBytesAtomic_.load(std::memory_order_acquire)) {
    return true;
  }
  std::unique_lock lock(mutex_);
  admissionWaitersAtomic_.fetch_add(1u, std::memory_order_seq_cst);
  auto waitScope = queueWaitScope(tracing::EventId::RingWaitBegin,
                                  tracing::EventId::RingWaitEnd, this);
  admissionCv_.wait(lock, [&] {
    const std::size_t qBytes = queuedBytesAtomic_.load(std::memory_order_seq_cst);
    const std::uint64_t h = spscHead_.load(std::memory_order_seq_cst);
    const std::uint64_t t = spscTail_.load(std::memory_order_acquire);
    const std::size_t qItems = t >= h ? static_cast<std::size_t>(t - h) : 0u;
    return isStoppedOrFailStoppedFast() ||
           (qItems < effectiveMaxItems_ && qBytes <= maxBytes_ &&
            bytes <= maxBytes_ - qBytes);
  });
  admissionWaitersAtomic_.fetch_sub(1u, std::memory_order_release);
  return !isStoppedOrFailStoppedFast();
}

bool DirectEncodeQueue::hasAdmissionRoom(std::size_t bytes) const noexcept {
  if (bytes == 0 || bytes > maxBytes_ || effectiveMaxItems_ == 0u) return false;
  if (isStoppedOrFailStoppedFast()) {
    return false;
  }
  const std::size_t qItems = queuedItemsFast();
  const std::size_t qBytes = queuedBytesAtomic_.load(std::memory_order_acquire);
  return qItems < effectiveMaxItems_ && qBytes <= maxBytes_ && bytes <= maxBytes_ - qBytes;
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
  const std::uint64_t admittedSeq = lastAdmittedSeqAtomic_.load(std::memory_order_acquire);
  if (admittedSeq > committedSeqId_ && admittedSeq > progress_.completedSeqId &&
      admittedSeq > flushThroughSeqId_) {
    flushThroughSeqId_ = admittedSeq;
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
        queuedItemsFast() != 0u ||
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
#ifdef __APPLE__
  const std::uint64_t start = mach_approximate_time();
  const std::uint64_t tightDeadline = start + microsecondsToMachTicks(kSharedRingTightSpinUs);
  const std::uint64_t deadline = start + microsecondsToMachTicks(kSharedRingSpinWindowUs);
  while (true) {
    const std::uint64_t now = mach_approximate_time();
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
#else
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
#endif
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
  if (item.chargedBytes == 0 || item.chargedBytes > maxBytes_ || effectiveMaxItems_ == 0u) {
    return false;
  }
  // Serialize cold/hot producers against each other without ever touching the
  // consumer/completion mutex in steady state.
  std::lock_guard producerLock(producerMutex_);
  auto isFull = [&]() noexcept {
    const std::uint64_t h = spscHead_.load(std::memory_order_seq_cst);
    const std::uint64_t t = spscTail_.load(std::memory_order_relaxed);
    const std::size_t qItems = t >= h ? static_cast<std::size_t>(t - h) : 0u;
    const std::size_t qBytes = queuedBytesAtomic_.load(std::memory_order_seq_cst);
    return qItems >= effectiveMaxItems_ || qBytes > maxBytes_ ||
           item.chargedBytes > maxBytes_ - qBytes;
  };
  if (waitIfFull && !isStoppedOrFailStoppedFast() && isFull()) {
    std::unique_lock lock(mutex_);
    admissionWaitersAtomic_.fetch_add(1u, std::memory_order_seq_cst);
    const auto waitKind = isUploadTask(item) ? tracing::EventId::UploadWaitBegin
                                             : tracing::EventId::RingWaitBegin;
    const auto waitEnd = isUploadTask(item) ? tracing::EventId::UploadWaitEnd
                                            : tracing::EventId::RingWaitEnd;
    auto waitScope = queueWaitScope(waitKind, waitEnd, this);
    admissionCv_.wait(lock, [&] { return isStoppedOrFailStoppedFast() || !isFull(); });
    admissionWaitersAtomic_.fetch_sub(1u, std::memory_order_release);
  }
  const bool terminal = isStoppedOrFailStoppedFast();
  if (!canAdmitDirectWireIngress(true, true, true, terminal, isFull())) {
    return false;
  }
  // Check overflow before publishing ANY of the three independent identities.
  const auto maxVal = std::numeric_limits<std::uint64_t>::max();
  auto* wire = std::get_if<ValidatedWireChunk>(&item.payload);
  const std::uint64_t curOrd = lastAdmittedOrdinalAtomic_.load(std::memory_order_relaxed);
  const std::uint64_t curSeq = lastAdmittedSeqAtomic_.load(std::memory_order_relaxed);
  const std::uint64_t curPres = lastPresentOrdinalAtomic_.load(std::memory_order_relaxed);
  if (curOrd == maxVal ||
      (wire && (curSeq == maxVal || (wire->hasPresent && curPres == maxVal)))) {
    return false;
  }
  item.fifoOrdinal = curOrd + 1u;
  lastAdmittedOrdinalAtomic_.store(item.fifoOrdinal, std::memory_order_release);
  if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
    __atomic_store_n(&sp->lastAdmittedOrdinal, item.fifoOrdinal, __ATOMIC_RELEASE);
  }
  if (wire) {
    wire->chunkSeqId = curSeq + 1u;
    lastAdmittedSeqAtomic_.store(wire->chunkSeqId, std::memory_order_release);
    if (wire->hasPresent) {
      wire->presentOrdinal = curPres + 1u;
      lastPresentOrdinalAtomic_.store(wire->presentOrdinal, std::memory_order_release);
    }
  }
  if (outPresentOrdinal) *outPresentOrdinal = wire ? wire->presentOrdinal : 0;
  if (outFifoOrdinal) *outFifoOrdinal = item.fifoOrdinal;
  if (outChunkSeqId) *outChunkSeqId = wire ? wire->chunkSeqId : 0;
  const std::uint64_t publishChunkSeqId = wire ? wire->chunkSeqId : 0u;
  // Direct worker handoff: bypass spscRing_[] push+pop when the encode worker
  // is polling SharedCommandRing into an empty idle queue.
  const std::uint64_t tail = spscTail_.load(std::memory_order_relaxed);
  if (wire && gWorkerDirectQueue == this && gWorkerDirectOut != nullptr && !gWorkerTookDirect &&
      tail == spscHead_.load(std::memory_order_acquire) &&
      executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u &&
      canExecuteDirectWireFifoItem(nextExecuteOrdinalAtomic_.load(std::memory_order_relaxed),
                                   item.fifoOrdinal, isStoppedOrFailStoppedFast())) {
    flushRequestedAtomic_.store(false, std::memory_order_release);
    executingOrdinalAtomic_.store(item.fifoOrdinal, std::memory_order_release);
    recordQueuePublish(this, wire->chunkSeqId);
    *gWorkerDirectOut = std::move(item);
    gWorkerTookDirect = true;
    return true;
  }
  queuedBytesAtomic_.fetch_add(item.chargedBytes, std::memory_order_acq_rel);
  spscRing_[static_cast<std::size_t>(tail & kSpscRingMask)].emplace(std::move(item));
  if (publishChunkSeqId != 0u) recordQueuePublish(this, publishChunkSeqId);
  // Release-store with seq_cst Dekker check against consumerWaitingAtomic_.
  spscTail_.store(tail + 1u, std::memory_order_seq_cst);
  if (consumerWaitingAtomic_.load(std::memory_order_seq_cst)) {
    std::lock_guard lock(mutex_);
    consumerCv_.notify_one();
  }
  return true;
}

bool DirectEncodeQueue::dequeueNext(DirectQueueItem& out, bool waitIfEmpty) {
  for (;;) {
    // Lock-free SPSC consumer fast path.
    if (isStoppedOrFailStoppedFast()) {
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return false;
    }
    const std::uint64_t head = spscHead_.load(std::memory_order_relaxed);
    const std::uint64_t tail = spscTail_.load(std::memory_order_acquire);
    if (head != tail && executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u) {
      flushRequestedAtomic_.store(false, std::memory_order_release);
      auto& slot = spscRing_[static_cast<std::size_t>(head & kSpscRingMask)];
      auto& item = *slot;
      if (!canExecuteDirectWireFifoItem(nextExecuteOrdinalAtomic_.load(std::memory_order_relaxed),
                                        item.fifoOrdinal, isStoppedOrFailStoppedFast())) {
        return false;
      }
      executingOrdinalAtomic_.store(item.fifoOrdinal, std::memory_order_release);
      const std::size_t bytes = item.chargedBytes;
      out = std::move(item);
      slot.reset();
      queuedBytesAtomic_.fetch_sub(bytes, std::memory_order_acq_rel);
      spscHead_.store(head + 1u, std::memory_order_seq_cst);
      if (admissionWaitersAtomic_.load(std::memory_order_seq_cst) != 0u) {
        std::lock_guard lock(mutex_);
        admissionCv_.notify_all();
      }
      return true;
    }
    if (!waitIfEmpty) {
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return false;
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
    if (isStoppedOrFailStoppedFast()) {
      flushRequested_ = false;
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return false;
    }
    const auto hasReady = [&]() noexcept {
      return spscHead_.load(std::memory_order_relaxed) !=
                 spscTail_.load(std::memory_order_seq_cst) &&
             executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u;
    };
    if (hasReady()) {
      continue;
    }
    auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
    if (hdr != nullptr && executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u) {
      syncSharedFlushRequestLocked(hdr);
      const auto prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
      const auto cons = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE);
      if (prod > cons) {
        consumerWaitingAtomic_.store(true, std::memory_order_seq_cst);
        auto waitScope = queueWaitScope(tracing::EventId::WorkerWaitBegin,
                                        tracing::EventId::WorkerWaitEnd, this, cons + 1u);
        consumerCv_.wait_for(lock, std::chrono::milliseconds(1), [&] {
          return isStoppedOrFailStoppedFast() || hasReady() ||
                 sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
        });
        consumerWaitingAtomic_.store(false, std::memory_order_release);
        continue;
      }
      __atomic_store_n(&hdr->consumerSleeping, 1u, __ATOMIC_SEQ_CST);
      consumerWaitingAtomic_.store(true, std::memory_order_seq_cst);
      const auto prod2 = __atomic_load_n(&hdr->producerSeq, __ATOMIC_SEQ_CST);
      const auto cons2 = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_SEQ_CST);
      if (prod2 > cons2 || hasReady() || isStoppedOrFailStoppedFast()) {
        consumerWaitingAtomic_.store(false, std::memory_order_release);
        __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
        continue;
      }
      auto waitScope = queueWaitScope(tracing::EventId::WorkerWaitBegin,
                                      tracing::EventId::WorkerWaitEnd, this);
      consumerCv_.wait(lock, [&] {
        return isStoppedOrFailStoppedFast() || hasReady() ||
               __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_ACQUIRE) == 0u ||
               __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) >
                   __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) ||
               sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
      consumerWaitingAtomic_.store(false, std::memory_order_release);
      __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
      continue;
    }
    consumerWaitingAtomic_.store(true, std::memory_order_seq_cst);
    if (!hasReady() && !isStoppedOrFailStoppedFast()) {
      auto waitScope = queueWaitScope(tracing::EventId::WorkerWaitBegin,
                                      tracing::EventId::WorkerWaitEnd, this);
      consumerCv_.wait(lock, [&] {
        return isStoppedOrFailStoppedFast() || hasReady() ||
               sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
    }
    consumerWaitingAtomic_.store(false, std::memory_order_release);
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
  const auto seqFlushPendingFast = [&]() noexcept {
    const std::uint64_t fts = flushThroughSeqAtomic_.load(std::memory_order_acquire);
    return fts > committedSeqAtomic_.load(std::memory_order_acquire) &&
           fts > completedSeqAtomic_.load(std::memory_order_acquire);
  };
  const auto hasReady = [&]() noexcept {
    return spscHead_.load(std::memory_order_relaxed) != spscTail_.load(std::memory_order_seq_cst) &&
           executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u;
  };
  for (;;) {
    // Lock-free SPSC consumer fast path for deferred chunk chaining.
    if (isStoppedOrFailStoppedFast()) return DequeueStatus::Stopped;
    if (auto* hdrFast = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
      const std::uint64_t reqSeq =
          __atomic_load_n(&hdrFast->requestedFlushProducerSeq, __ATOMIC_ACQUIRE);
      if (reqSeq > acknowledgedSharedFlushSeqAtomic_.load(std::memory_order_acquire)) {
        std::lock_guard lock(mutex_);
        syncSharedFlushRequestLocked(hdrFast);
      }
    }
    if (lastDeferredSeq != 0 && seqFlushPendingFast() &&
        lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_acquire)) {
      return DequeueStatus::FlushRequested;
    }
    if (hasReady()) {
      const std::uint64_t head = spscHead_.load(std::memory_order_relaxed);
      auto& slot = spscRing_[static_cast<std::size_t>(head & kSpscRingMask)];
      auto& item = *slot;
      const auto* texTask = std::get_if<DirectTextureUploadTask>(&item.payload);
      if ((!allowManagedMutation &&
           std::holds_alternative<DirectManagedMutationTask>(item.payload)) ||
          (texTask && !texTask->inlineApplyFn)) {
        flushRequestedAtomic_.store(false, std::memory_order_release);
        return DequeueStatus::FlushRequested;
      }
      if (!canExecuteDirectWireFifoItem(nextExecuteOrdinalAtomic_.load(std::memory_order_relaxed),
                                        item.fifoOrdinal, isStoppedOrFailStoppedFast())) {
        return DequeueStatus::Stopped;
      }
      flushRequestedAtomic_.store(false, std::memory_order_release);
      executingOrdinalAtomic_.store(item.fifoOrdinal, std::memory_order_release);
      const std::size_t bytes = item.chargedBytes;
      out = std::move(item);
      slot.reset();
      queuedBytesAtomic_.fetch_sub(bytes, std::memory_order_acq_rel);
      spscHead_.store(head + 1u, std::memory_order_seq_cst);
      if (admissionWaitersAtomic_.load(std::memory_order_seq_cst) != 0u) {
        std::lock_guard lock(mutex_);
        admissionCv_.notify_all();
      }
      return DequeueStatus::Item;
    }
    if (flushRequestedAtomic_.load(std::memory_order_acquire) ||
        (seqFlushPendingFast() && !hasReady())) {
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return DequeueStatus::FlushRequested;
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
    if (isStoppedOrFailStoppedFast()) return DequeueStatus::Stopped;
    auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
    syncSharedFlushRequestLocked(hdr);
    if (lastDeferredSeq != 0 && seqFlushPendingFast() &&
        lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_acquire)) {
      return DequeueStatus::FlushRequested;
    }
    if (hasReady()) {
      continue;
    }
    if (flushRequestedAtomic_.load(std::memory_order_acquire) ||
        (seqFlushPendingFast() && !hasReady())) {
      flushRequested_ = false;
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return DequeueStatus::FlushRequested;
    }
    bool timedOut = false;
    if (hdr != nullptr && executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u) {
      const auto prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
      const auto cons = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE);
      if (prod > cons) {
        const auto wakeDeadline =
            std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(1));
        consumerWaitingAtomic_.store(true, std::memory_order_seq_cst);
        auto waitScope = queueWaitScope(tracing::EventId::WorkerWaitBegin,
                                        tracing::EventId::WorkerWaitEnd, this,
                                        lastDeferredSeq);
        timedOut = !consumerCv_.wait_until(lock, wakeDeadline, [&] {
          return isStoppedOrFailStoppedFast() ||
                 flushRequestedAtomic_.load(std::memory_order_acquire) ||
                 (seqFlushPendingFast() &&
                  (lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_acquire) ||
                   !hasReady())) ||
                 hasReady() ||
                 __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_ACQUIRE) >
                     acknowledgedSharedFlushSeq_ ||
                 sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
        });
        consumerWaitingAtomic_.store(false, std::memory_order_release);
        if (!timedOut || std::chrono::steady_clock::now() < deadline) continue;
        return DequeueStatus::Timeout;
      }
      __atomic_store_n(&hdr->consumerSleeping, 1u, __ATOMIC_SEQ_CST);
      consumerWaitingAtomic_.store(true, std::memory_order_seq_cst);
      const auto prod2 = __atomic_load_n(&hdr->producerSeq, __ATOMIC_SEQ_CST);
      const auto cons2 = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_SEQ_CST);
      const auto reqFlush2 = __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_SEQ_CST);
      if (prod2 > cons2 || reqFlush2 > acknowledgedSharedFlushSeq_ ||
          isStoppedOrFailStoppedFast() || flushRequestedAtomic_.load(std::memory_order_acquire) ||
          (seqFlushPendingFast() &&
           (lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_acquire) ||
            !hasReady())) ||
          hasReady()) {
        consumerWaitingAtomic_.store(false, std::memory_order_release);
        __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
        continue;
      }
      auto waitScope = queueWaitScope(tracing::EventId::WorkerWaitBegin,
                                      tracing::EventId::WorkerWaitEnd, this,
                                      lastDeferredSeq);
      timedOut = !consumerCv_.wait_until(lock, deadline, [&] {
        return isStoppedOrFailStoppedFast() ||
               flushRequestedAtomic_.load(std::memory_order_acquire) ||
               (seqFlushPendingFast() &&
                (lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_acquire) ||
                 !hasReady())) ||
               hasReady() ||
               __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_ACQUIRE) == 0u ||
               __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) >
                   __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) ||
               __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_ACQUIRE) >
                   acknowledgedSharedFlushSeq_ ||
               sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
      consumerWaitingAtomic_.store(false, std::memory_order_release);
      __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
    } else {
      consumerWaitingAtomic_.store(true, std::memory_order_seq_cst);
      auto waitScope = queueWaitScope(tracing::EventId::WorkerWaitBegin,
                                      tracing::EventId::WorkerWaitEnd, this,
                                      lastDeferredSeq);
      timedOut = !consumerCv_.wait_until(lock, deadline, [&] {
        return isStoppedOrFailStoppedFast() ||
               flushRequestedAtomic_.load(std::memory_order_acquire) ||
               (seqFlushPendingFast() &&
                (lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_acquire) ||
                 !hasReady())) ||
               hasReady() || sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
      consumerWaitingAtomic_.store(false, std::memory_order_release);
    }
    if (isStoppedOrFailStoppedFast()) return DequeueStatus::Stopped;
    if (lastDeferredSeq != 0 && seqFlushPendingFast() &&
        lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_acquire)) {
      return DequeueStatus::FlushRequested;
    }
    if (hasReady()) continue;
    if (flushRequestedAtomic_.load(std::memory_order_acquire) ||
        (seqFlushPendingFast() && !hasReady())) {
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
  if (isStoppedOrFailStoppedFast()) return false;
  const std::uint64_t head = spscHead_.load(std::memory_order_relaxed);
  const std::uint64_t tail = spscTail_.load(std::memory_order_acquire);
  if (head == tail) return false;
  const auto& slot = spscRing_[static_cast<std::size_t>(head & kSpscRingMask)];
  return slot.has_value() && std::holds_alternative<ValidatedWireChunk>(slot->payload);
}

std::size_t DirectEncodeQueue::peekQueuedWireChunkLookahead(
    std::span<ChunkLookaheadView> out) const noexcept {
  if (out.empty() || isStoppedOrFailStoppedFast()) return 0u;
  const std::uint64_t head = spscHead_.load(std::memory_order_relaxed);
  const std::uint64_t tail = spscTail_.load(std::memory_order_acquire);
  if (tail <= head) return 0u;
  const std::size_t avail = static_cast<std::size_t>(tail - head);
  const std::size_t limit = std::min(avail, out.size());
  std::size_t count = 0u;
  for (std::size_t idx = 0u; idx < limit; ++idx) {
    const auto& slot = spscRing_[static_cast<std::size_t>((head + idx) & kSpscRingMask)];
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
  if (isStoppedOrFailStoppedFast() || fifoOrdinal == 0 ||
      fifoOrdinal != executingOrdinalAtomic_.load(std::memory_order_relaxed) ||
      fifoOrdinal != encodedOrdinalAtomic_.load(std::memory_order_relaxed) + 1u) {
    return false;
  }
  nextExecuteOrdinalAtomic_.store(fifoOrdinal + 1u, std::memory_order_release);
  executingOrdinalAtomic_.store(0u, std::memory_order_release);
  encodedOrdinalAtomic_.store(fifoOrdinal, std::memory_order_seq_cst);
  if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
    __atomic_store_n(&sp->encodedOrdinal, fifoOrdinal, __ATOMIC_RELEASE);
  }
  if (drainWaitersAtomic_.load(std::memory_order_seq_cst) != 0u) {
    std::lock_guard lock(mutex_);
    drainCv_.notify_all();
  }
  if (consumerWaitingAtomic_.load(std::memory_order_seq_cst)) {
    std::lock_guard lock(mutex_);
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
  if (completion.empty() || seq == 0 || seq > lastAdmittedSeqAtomic_.load(std::memory_order_acquire))
    return false;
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
    if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
      __atomic_store_n(&sp->failStopOrLost, 1u, __ATOMIC_RELEASE);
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
  if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
    __atomic_store_n(&sp->failStopOrLost, 1u, __ATOMIC_RELEASE);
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
                                 lastAdmittedSeqAtomic_.load(std::memory_order_acquire)) ||
      completedSeqId < progress_.completedSeqId ||
      presentCompletedSeqId < progress_.presentCompletedSeqId ||
      (failedSeqId_ != 0 && completedSeqId >= failedSeqId_))
    return false;
  progress_.completedSeqId = completedSeqId;
  completedSeqAtomic_.store(completedSeqId, std::memory_order_release);
  if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
    __atomic_store_n(&sp->completedSeqId, completedSeqId, __ATOMIC_RELEASE);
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
  if (target > lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire)) return false;
  if (encodedOrdinalAtomic_.load(std::memory_order_acquire) >= target) return true;
  drainWaitersAtomic_.fetch_add(1u, std::memory_order_seq_cst);
  auto waitScope = queueWaitScope(tracing::EventId::DrainWaitBegin,
                                  tracing::EventId::DrainWaitEnd, this, target);
  drainCv_.wait(lock, [&] {
    return encodedOrdinalAtomic_.load(std::memory_order_seq_cst) >= target ||
           isStoppedOrFailStoppedFast();
  });
  drainWaitersAtomic_.fetch_sub(1u, std::memory_order_release);
  return encodedOrdinalAtomic_.load(std::memory_order_acquire) >= target;
}
bool DirectEncodeQueue::waitDrained() {
  const std::uint64_t target = lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire);
  if (encodedOrdinalAtomic_.load(std::memory_order_acquire) >= target) return true;
  std::unique_lock lock(mutex_);
  return waitOrdinalLocked(lock, target);
}
bool DirectEncodeQueue::waitOrdinalEncoded(std::uint64_t targetOrdinal) {
  if (targetOrdinal > lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire)) return false;
  if (encodedOrdinalAtomic_.load(std::memory_order_acquire) >= targetOrdinal) return true;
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
  failStopAtomic_.store(true, std::memory_order_seq_cst);
  if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
    __atomic_store_n(&sp->failStopOrLost, 1u, __ATOMIC_RELEASE);
  }
  broadcast();
}
void DirectEncodeQueue::requestShutdown() {
  std::lock_guard lock(mutex_);
  progress_.stopped = true;
  stoppedAtomic_.store(true, std::memory_order_seq_cst);
  if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
    __atomic_store_n(&sp->failStopOrLost, 1u, __ATOMIC_RELEASE);
  }
  broadcast();
}
DirectQueueProgress DirectEncodeQueue::progress() const {
  std::lock_guard lock(mutex_);
  DirectQueueProgress result = progress_;
  result.lastAdmittedOrdinal = lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire);
  result.encodedOrdinal = encodedOrdinalAtomic_.load(std::memory_order_acquire);
  result.lastAdmittedSeqId = lastAdmittedSeqAtomic_.load(std::memory_order_acquire);
  result.lastPresentOrdinal = lastPresentOrdinalAtomic_.load(std::memory_order_acquire);
  result.completedSeqId = completedSeqAtomic_.load(std::memory_order_acquire);
  result.presentCompletedSeqId = presentCompletedSeqAtomic_.load(std::memory_order_acquire);
  result.queuedItems = queuedItemsFast();
  result.queuedBytes = queuedBytesAtomic_.load(std::memory_order_acquire);
  result.pendingCompletions = pending_.size() + retiringCompletions_;
  result.stopped = stoppedAtomic_.load(std::memory_order_acquire);
  result.failStop = failStopAtomic_.load(std::memory_order_acquire);
  return result;
}

}  // namespace dxmt9::direct_wire
