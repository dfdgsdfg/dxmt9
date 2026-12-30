// @formal-binding: domain=direct_wire lean=Dxmt9State.BindingShadow tla=formal/tla/direct_wire/DirectWireEncodeLifecycle.tla
#include "d3d9_shared_ring_abi.hpp"
#include "metal/state/dxmt9_direct_encode_queue.hpp"
#include "metal/abi/dxmt9_shared_ring_spin_policy.hpp"
#include "metal/abi/dxmt9_progress_ledger.hpp"
#include "dxmt9/assert.hpp"
#include "tracing/dxmt9_trace_bindings.hpp"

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
// consumerSleeping=1. Tight pause/yield-instruction burst polling (no
// std::this_thread::yield() swtch_pri storm) runs only while the Lean-bounded
// miss streak is below backoff; sustained idle parks immediately on CV.
constexpr std::uint32_t kSharedRingSpinInnerBatch = 128u;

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
thread_local DirectEncodeQueue* workerDirectQueue = nullptr;
thread_local DirectQueueItem* workerDirectOut = nullptr;
thread_local bool workerTookDirect = false;

tracing::TraceScope queueWaitScope(tracing::EventId begin, tracing::EventId end,
                                   const DirectEncodeQueue* queue,
                                   std::uint64_t workId = 0u) noexcept {
  if (!tracing::enabled()) return {};
  return tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                             static_cast<std::uint16_t>(begin), static_cast<std::uint16_t>(end), 0u,
                             workId, tracing::owner_id(queue));
}

bool isUploadTask(const DirectQueueItem& item) noexcept {
  return std::holds_alternative<DirectBufferUploadTask>(item.payload) ||
         std::holds_alternative<DirectTextureUploadTask>(item.payload) ||
         std::holds_alternative<DirectBufferPatchTask>(item.payload);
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
void fetchMaxAtomic(std::atomic<std::uint64_t>& dst, std::uint64_t val,
                    std::memory_order order = std::memory_order_acq_rel) noexcept
    DXMT9_NONBLOCKING {
  std::uint64_t prev = dst.load(std::memory_order_acquire);
  while (val > prev && !dst.compare_exchange_weak(prev, val, order, std::memory_order_acquire)) {
  }
}

bool sharedCommandsPending(const D9CSharedCommandRingHeader& ring) noexcept DXMT9_NONBLOCKING {
  const auto producer = __atomic_load_n(&ring.producerSeq, __ATOMIC_ACQUIRE);
  return producer > __atomic_load_n(&ring.consumerSeq, __ATOMIC_ACQUIRE);
}

void fetchMaxRaw(std::uint64_t* dst, std::uint64_t val) noexcept DXMT9_NONBLOCKING {
  if (!dst) return;
  std::uint64_t prev = __atomic_load_n(dst, __ATOMIC_RELAXED);
  while (val > prev &&
         !__atomic_compare_exchange_n(dst, &prev, val, true, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
  }
}
}  // namespace

DirectEncodeQueue::DirectEncodeQueue(std::size_t maxItems, std::size_t maxBytes)
    : effectiveMaxItems_(std::min(maxItems, kDefaultMaxItems)), maxBytes_(maxBytes) {
  for (std::size_t i = 0u; i < kSpscRingCapacity; ++i) {
    spscRing_[i].seq.store(i, std::memory_order_relaxed);
  }
  for (std::size_t i = 0u; i < kPendingRingCapacity; ++i) {
    pendingRing_[i].state.store(0u, std::memory_order_relaxed);
  }
  for (std::size_t i = 0u; i < kRetiredPoolCapacity; ++i) {
    retiredPool_[i].seq.store(i, std::memory_order_relaxed);
  }
}

bool DirectEncodeQueue::enqueueWireChunk(ValidatedWireChunk&& chunk, bool waitIfFull,
                                         std::uint64_t* outPresentOrdinal,
                                         std::uint64_t* outFifoOrdinal,
                                         std::uint64_t* outChunkSeqId) {
  ValidatedWireChunk owned = std::move(chunk);
  return enqueueWireChunkPreserve(owned, waitIfFull, outPresentOrdinal, outFifoOrdinal,
                                  outChunkSeqId);
}

bool DirectEncodeQueue::enqueueWireChunkPreserve(ValidatedWireChunk& chunk, bool waitIfFull,
                                                 std::uint64_t* outPresentOrdinal,
                                                 std::uint64_t* outFifoOrdinal,
                                                 std::uint64_t* outChunkSeqId) {
  if (chunk.slab.empty() || chunk.chunkSeqId != 0 || chunk.presentOrdinal != 0) return false;
  DirectQueueItem item;
  item.chargedBytes = chunk.slab.size();
  item.payload = std::move(chunk);
  if (enqueue(item, waitIfFull, outPresentOrdinal, outFifoOrdinal, outChunkSeqId)) {
    return true;
  }
  chunk = std::move(std::get<ValidatedWireChunk>(item.payload));
  return false;
}

void DirectEncodeQueue::publishHealthWordLocked() noexcept {
  if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
    std::uint16_t flags = 0u;
    if (failStopAtomic_.load(std::memory_order_acquire)) {
      flags |= dxmt9::d3d9::kDeviceHealthFlagFailStop;
    }
    if (stoppedAtomic_.load(std::memory_order_acquire)) {
      flags |= dxmt9::d3d9::kDeviceHealthFlagStopped;
    }
    dxmt9::d3d9::storeDeviceHealthWord(sp, deviceEpochAtomic_.load(std::memory_order_acquire),
                                       /*phase=*/0u, flags);
  }
}

DirectEncodeQueue::FailStopNotification DirectEncodeQueue::enterFailStopLocked(
    bool shutdown) noexcept {
  if (shutdown) {
    stoppedAtomic_.store(true, std::memory_order_seq_cst);
  } else {
    failStopAtomic_.store(true, std::memory_order_seq_cst);
  }
  publishHealthWordLocked();
  broadcast();
  return FailStopNotification{
      failStopNotifierFn_,
      failStopNotifierCtx_,
      shutdown ? nullptr : flightFailStopFn_,
      shutdown ? nullptr : flightFailStopCtx_,
      pacingWakeFn_,
      pacingWakeCtx_,
  };
}

void DirectEncodeQueue::setSharedProgress(D9CSharedQueueProgress* ptr,
                                          std::shared_ptr<void> lifetimeOwner) noexcept {
  std::lock_guard lock(mutex_);
  sharedProgressOwner_ = std::move(lifetimeOwner);
  sharedProgressAtomic_.store(ptr, std::memory_order_release);
  if (ptr) {
    publishToSharedProgress(
        ptr, ChunkSeqId{completedSeqAtomic_.load(std::memory_order_acquire)},
        FifoOrdinal{encodedOrdinalAtomic_.load(std::memory_order_acquire)},
        FifoOrdinal{lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire)});
    publishHealthWordLocked();
  }
}

void DirectEncodeQueue::bumpSharedProgressEpoch() noexcept {
  std::lock_guard lock(mutex_);
  (void)deviceEpochAtomic_.fetch_add(1u, std::memory_order_acq_rel);
  publishHealthWordLocked();
}

bool DirectEncodeQueue::enqueueBufferUpload(DirectBufferUploadTask&& task, bool waitIfFull) {
  DirectBufferUploadTask owned = std::move(task);
  return enqueueBufferUploadPreserve(owned, waitIfFull);
}

bool DirectEncodeQueue::enqueueBufferUploadPreserve(DirectBufferUploadTask& task, bool waitIfFull) {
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
  if (enqueue(item, waitIfFull)) {
    return true;
  }
  task = std::move(std::get<DirectBufferUploadTask>(item.payload));
  return false;
}

bool DirectEncodeQueue::enqueueTextureUpload(DirectTextureUploadTask&& task, bool waitIfFull) {
  if (!task.applyFn) {
    return false;
  }
  DirectQueueItem item;
  const std::size_t minCharge = std::min<std::size_t>(64u, maxBytes_);
  item.chargedBytes = std::clamp<std::size_t>(task.uploadBytes, minCharge, maxBytes_);
  item.payload = std::move(task);
  return enqueue(item, waitIfFull);
}

bool DirectEncodeQueue::enqueueBufferPatch(DirectBufferPatchTask&& task, bool waitIfFull) {
  if (!task.buffer || task.dstMetalHandle == 0u || !task.payload || task.payload->bytes.empty()) {
    return false;
  }
  DirectQueueItem item;
  item.chargedBytes = std::clamp<std::size_t>(task.payload->bytes.size(), 64u, maxBytes_);
  item.payload = std::move(task);
  return enqueue(item, waitIfFull);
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
  auto waitScope =
      queueWaitScope(tracing::EventId::RingWaitBegin, tracing::EventId::RingWaitEnd, this);
  admissionCv_.wait(lock, [&] {
    const std::size_t qBytes = queuedBytesAtomic_.load(std::memory_order_seq_cst);
    const std::uint64_t h = spscHead_.load(std::memory_order_seq_cst);
    const std::uint64_t t = spscTail_.load(std::memory_order_acquire);
    const std::size_t qItems = t >= h ? static_cast<std::size_t>(t - h) : 0u;
    return isStoppedOrFailStoppedFast() ||
           (qItems < effectiveMaxItems_ && qBytes <= maxBytes_ && bytes <= maxBytes_ - qBytes);
  });
  admissionWaitersAtomic_.fetch_sub(1u, std::memory_order_release);
  return !isStoppedOrFailStoppedFast();
}

bool DirectEncodeQueue::hasAdmissionRoom(std::size_t bytes) const noexcept DXMT9_NONBLOCKING {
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
  // Dekker barrier paired with pollSharedCommandIngest(): both sides must use
  // seq_cst store+load so Reader cannot miss ingestEnabled_=false while Writer
  // observes ingestActiveCount_==0 and mutates non-atomic ingestFn_/ingestCtx_.
  ingestEnabled_.store(false, std::memory_order_seq_cst);
  sharedRingHeaderAtomic_.store(nullptr, std::memory_order_seq_cst);
  while (ingestActiveCount_.load(std::memory_order_seq_cst) != 0u) {
    cpuRelax();
  }
  ingestFn_ = fn;
  ingestCtx_ = ctx;
  sharedRingHeaderAtomic_.store(hdr, std::memory_order_release);
  if (fn && ctx && hdr) {
    ingestEnabled_.store(true, std::memory_order_release);
  }
  acknowledgedSharedFlushSeqAtomic_.store(0u, std::memory_order_release);
  notifyConsumer();
}

void DirectEncodeQueue::publishCompletedPresentOrdinal(
    std::uint64_t completedPresentOrdinal) noexcept DXMT9_NONBLOCKING {
  if (auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
    fetchMaxRaw(&hdr->completedPresentOrdinal, completedPresentOrdinal);
  }
}

void DirectEncodeQueue::advancePresentOrdinalFloor(std::uint64_t ordinalFloor) noexcept {
  std::uint64_t prev = lastPresentOrdinalAtomic_.load(std::memory_order_acquire);
  while (true) {
    const std::uint64_t next =
        advanceWatermark(PresentOrdinal{prev}, PresentOrdinal{ordinalFloor}).value;
    if (next == prev || lastPresentOrdinalAtomic_.compare_exchange_weak(
                            prev, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
      break;
    }
  }
  publishCompletedPresentOrdinal(ordinalFloor);
}

void DirectEncodeQueue::syncSharedFlushRequestFast(D9CSharedCommandRingHeader* hdr) noexcept
    DXMT9_NONBLOCKING {
  if (!hdr) return;
  const auto reqFlush = __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_ACQUIRE);
  if (reqFlush <= acknowledgedSharedFlushSeqAtomic_.load(std::memory_order_acquire)) return;
  const auto cons = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE);
  if (cons < reqFlush) return;
  std::uint64_t targetSeq = lastAdmittedSeqAtomic_.load(std::memory_order_acquire);
  const auto& slot = sharedSlotSeqMap_[static_cast<std::size_t>(reqFlush & kSharedSlotSeqMapMask)];
  const std::uint64_t p1 = slot.producerSeq.load(std::memory_order_acquire);
  const std::uint64_t mappedChunk = slot.chunkSeqId.load(std::memory_order_acquire);
  const std::uint64_t p2 = slot.producerSeq.load(std::memory_order_acquire);
  if (p1 == reqFlush && p2 == reqFlush && mappedChunk != 0u) {
    targetSeq = mappedChunk;
  }
  fetchMaxAtomic(acknowledgedSharedFlushSeqAtomic_, reqFlush, std::memory_order_acq_rel);
  if (targetSeq > committedSeqAtomic_.load(std::memory_order_acquire) &&
      targetSeq > completedSeqAtomic_.load(std::memory_order_acquire)) {
    fetchMaxAtomic(flushThroughSeqAtomic_, targetSeq, std::memory_order_acq_rel);
  }
}

void DirectEncodeQueue::recordSharedSlotChunkSeq(std::uint64_t producerSeq,
                                                 std::uint64_t admittedChunkSeqId) noexcept {
  if (producerSeq == 0u || admittedChunkSeqId == 0u) return;
  auto& slot = sharedSlotSeqMap_[static_cast<std::size_t>(producerSeq & kSharedSlotSeqMapMask)];
  slot.producerSeq.store(0u, std::memory_order_release);
  slot.chunkSeqId.store(admittedChunkSeqId, std::memory_order_release);
  slot.producerSeq.store(producerSeq, std::memory_order_release);
}

bool DirectEncodeQueue::spinWaitSharedCommandRing(D9CSharedCommandRingHeader* hdr,
                                                  bool checkFlushRequests) noexcept {
  if (!hdr) return false;
  const auto ackFlush = acknowledgedSharedFlushSeqAtomic_.load(std::memory_order_acquire);
  const auto pollOnce = [&]() noexcept DXMT9_NONBLOCKING -> bool {
    if (stoppedAtomic_.load(std::memory_order_acquire) ||
        failStopAtomic_.load(std::memory_order_acquire) || queuedItemsFast() != 0u ||
        sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr ||
        sharedCommandsPending(*hdr)) {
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
  std::uint32_t streak = spinMissStreak_.load(std::memory_order_relaxed);
  for (std::uint32_t i = 0u; i < kSharedRingSpinInnerBatch; ++i) {
    if (pollOnce()) {
      spinMissStreak_.store(stepSpinMissStreak(streak, true), std::memory_order_relaxed);
      return true;
    }
    cpuRelax();
  }
  const std::uint32_t windowUs = sharedRingSpinWindowUs(streak);
  if (windowUs == 0u) {
    spinMissStreak_.store(stepSpinMissStreak(streak, false), std::memory_order_relaxed);
    return false;
  }
#ifdef __APPLE__
  const std::uint64_t deadline =
      mach_approximate_time() + microsecondsToMachTicks(static_cast<std::int64_t>(windowUs));
  while (mach_approximate_time() < deadline) {
    for (std::uint32_t i = 0u; i < kSharedRingSpinInnerBatch; ++i) {
      if (pollOnce()) {
        spinMissStreak_.store(stepSpinMissStreak(streak, true), std::memory_order_relaxed);
        return true;
      }
      cpuRelax();
    }
  }
#else
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(windowUs);
  while (std::chrono::steady_clock::now() < deadline) {
    for (std::uint32_t i = 0u; i < kSharedRingSpinInnerBatch; ++i) {
      if (pollOnce()) {
        spinMissStreak_.store(stepSpinMissStreak(streak, true), std::memory_order_relaxed);
        return true;
      }
      cpuRelax();
    }
  }
#endif
  spinMissStreak_.store(stepSpinMissStreak(streak, false), std::memory_order_relaxed);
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
  if (!sharedCommandsPending(*hdr)) {
    return false;
  }
  ingestActiveCount_.fetch_add(1u, std::memory_order_seq_cst);
  struct ActiveGuard {
    std::atomic<std::uint32_t>& count;
    DirectEncodeQueue* prevQueue;
    DirectQueueItem* prevOut;
    bool prevTook;
    bool* outTook;
    ~ActiveGuard() noexcept {
      if (outTook) *outTook = workerTookDirect;
      workerDirectQueue = prevQueue;
      workerDirectOut = prevOut;
      workerTookDirect = prevTook;
      count.fetch_sub(1u, std::memory_order_release);
    }
  } guard{ingestActiveCount_, workerDirectQueue, workerDirectOut, workerTookDirect, tookDirect};
  if (directOut && tookDirect) {
    workerDirectQueue = this;
    workerDirectOut = directOut;
    workerTookDirect = false;
  }
  if (!ingestEnabled_.load(std::memory_order_seq_cst) ||
      !sharedRingHeaderAtomic_.load(std::memory_order_acquire) || !ingestFn_ || !ingestCtx_) {
    return false;
  }
  return ingestFn_(ingestCtx_);
}

void DirectEncodeQueue::setPacingWakeObserver(PacingWakeObserverFn fn, void* ctx) noexcept {
  std::lock_guard lock(mutex_);
  pacingWakeFn_ = fn;
  pacingWakeCtx_ = ctx;
}

void DirectEncodeQueue::clearPacingWakeObserver() noexcept {
  std::lock_guard lock(mutex_);
  pacingWaitActiveAtomic_.store(false, std::memory_order_seq_cst);
  pacingWakeFn_ = nullptr;
  pacingWakeCtx_ = nullptr;
}

bool DirectEncodeQueue::hasSharedCommandsPendingFast() const noexcept DXMT9_NONBLOCKING {
  auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
  return hdr != nullptr && sharedCommandsPending(*hdr);
}

bool DirectEncodeQueue::hasSharedCommandsPendingSeqCst() const noexcept DXMT9_NONBLOCKING {
  auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_seq_cst);
  if (!hdr) return false;
  const auto producer = __atomic_load_n(&hdr->producerSeq, __ATOMIC_SEQ_CST);
  return producer > __atomic_load_n(&hdr->consumerSeq, __ATOMIC_SEQ_CST);
}

void DirectEncodeQueue::notifyConsumer() noexcept {
  PacingWakeObserverFn wakeFn = nullptr;
  void* wakeCtx = nullptr;
  {
    std::lock_guard lock(mutex_);
    if (auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
      __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
    }
    consumerCv_.notify_one();
    if (pacingWaitActiveAtomic_.load(std::memory_order_seq_cst)) {
      wakeFn = pacingWakeFn_;
      wakeCtx = pacingWakeCtx_;
    }
  }
  if (wakeFn) {
    wakeFn(wakeCtx);
  }
}

bool DirectEncodeQueue::enqueue(DirectQueueItem& item, bool waitIfFull,
                                std::uint64_t* outPresentOrdinal, std::uint64_t* outFifoOrdinal,
                                std::uint64_t* outChunkSeqId) {
  if (item.chargedBytes == 0 || item.chargedBytes > maxBytes_ || effectiveMaxItems_ == 0u) {
    return false;
  }
  const auto maxVal = std::numeric_limits<std::uint64_t>::max();
  auto* wire = std::get_if<ValidatedWireChunk>(&item.payload);

  // Direct worker handoff: bypass ring push+pop when the encode worker is
  // polling SharedCommandRing into an empty idle queue. Atomically advances
  // spscTail_/spscHead_ so concurrent MPSC producers get strictly ordered
  // subsequent fifoOrdinals without taking any mutex.
  if (wire && workerDirectQueue == this && workerDirectOut != nullptr && !workerTookDirect &&
      !isStoppedOrFailStoppedFast()) {
    std::uint64_t pos = spscHead_.load(std::memory_order_relaxed);
    if (spscTail_.load(std::memory_order_acquire) == pos &&
        executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u &&
        canExecuteDirectWireFifoItem(nextExecuteOrdinalAtomic_.load(std::memory_order_relaxed),
                                     pos + 1u, false)) {
      if (spscTail_.compare_exchange_strong(pos, pos + 1u, std::memory_order_acq_rel,
                                            std::memory_order_relaxed)) {
        auto& skippedSlot = spscRing_[static_cast<std::size_t>(pos & kSpscRingMask)];
        skippedSlot.seq.store(pos + kSpscRingCapacity, std::memory_order_release);
        spscHead_.store(pos + 1u, std::memory_order_seq_cst);
        item.fifoOrdinal = pos + 1u;
        fetchMaxAtomic(lastAdmittedOrdinalAtomic_, item.fifoOrdinal, std::memory_order_release);
        if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
          fetchMaxRaw(&sp->lastAdmittedOrdinal, item.fifoOrdinal);
        }
        wire->chunkSeqId = lastAdmittedSeqAtomic_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
        if (wire->hasPresent) {
          wire->presentOrdinal =
              lastPresentOrdinalAtomic_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
        }
        if (outPresentOrdinal) *outPresentOrdinal = wire->presentOrdinal;
        if (outFifoOrdinal) *outFifoOrdinal = item.fifoOrdinal;
        if (outChunkSeqId) *outChunkSeqId = wire->chunkSeqId;
        flushRequestedAtomic_.store(false, std::memory_order_release);
        executingOrdinalAtomic_.store(item.fifoOrdinal, std::memory_order_release);
        recordQueuePublish(this, wire->chunkSeqId);
        *workerDirectOut = std::move(item);
        workerTookDirect = true;
        return true;
      }
    }
  }

  auto tryReserveBytes = [&](std::size_t need) noexcept -> bool {
    std::size_t cur = queuedBytesAtomic_.load(std::memory_order_acquire);
    for (;;) {
      if (cur > maxBytes_ || need > maxBytes_ - cur) {
        return false;
      }
      if (queuedBytesAtomic_.compare_exchange_weak(cur, cur + need, std::memory_order_acq_rel,
                                                   std::memory_order_acquire)) {
        return true;
      }
    }
  };

  auto hasSpaceHint = [&]() noexcept -> bool {
    const std::uint64_t h = spscHead_.load(std::memory_order_seq_cst);
    const std::uint64_t t = spscTail_.load(std::memory_order_seq_cst);
    const std::size_t qItems = t >= h ? static_cast<std::size_t>(t - h) : 0u;
    const std::size_t qBytes = queuedBytesAtomic_.load(std::memory_order_seq_cst);
    return qItems < effectiveMaxItems_ && qBytes <= maxBytes_ &&
           item.chargedBytes <= maxBytes_ - qBytes;
  };

  std::uint64_t pos = 0u;
  for (;;) {
    if (isStoppedOrFailStoppedFast()) {
      return false;
    }
    bool reserved = false;
    if (tryReserveBytes(item.chargedBytes)) {
      pos = spscTail_.load(std::memory_order_relaxed);
      for (;;) {
        if (isStoppedOrFailStoppedFast()) {
          break;
        }
        const std::uint64_t head = spscHead_.load(std::memory_order_acquire);
        if (pos >= head && static_cast<std::size_t>(pos - head) >= effectiveMaxItems_) {
          break;
        }
        if (pos == maxVal) {
          break;
        }
        auto& slot = spscRing_[static_cast<std::size_t>(pos & kSpscRingMask)];
        const std::uint64_t slotSeq = slot.seq.load(std::memory_order_acquire);
        const std::int64_t diff =
            static_cast<std::int64_t>(slotSeq) - static_cast<std::int64_t>(pos);
        if (diff == 0) {
          if (spscTail_.compare_exchange_weak(pos, pos + 1u, std::memory_order_acq_rel,
                                              std::memory_order_relaxed)) {
            reserved = true;
            break;
          }
        } else if (diff < 0) {
          break;
        } else {
          pos = spscTail_.load(std::memory_order_relaxed);
        }
      }
      if (!reserved) {
        // Dekker barrier paired with waitAdmission()/enqueue() waiter path:
        // fetch_sub MUST be seq_cst so SC order prevents lost wakeup.
        queuedBytesAtomic_.fetch_sub(item.chargedBytes, std::memory_order_seq_cst);
        if (admissionWaitersAtomic_.load(std::memory_order_seq_cst) != 0u) {
          std::lock_guard lock(mutex_);
          admissionCv_.notify_all();
        }
      }
    }
    if (reserved) {
      break;
    }
    if (!waitIfFull || isStoppedOrFailStoppedFast()) {
      return false;
    }
    std::unique_lock lock(mutex_);
    admissionWaitersAtomic_.fetch_add(1u, std::memory_order_seq_cst);
    const auto waitKind =
        isUploadTask(item) ? tracing::EventId::UploadWaitBegin : tracing::EventId::RingWaitBegin;
    const auto waitEnd =
        isUploadTask(item) ? tracing::EventId::UploadWaitEnd : tracing::EventId::RingWaitEnd;
    auto waitScope = queueWaitScope(waitKind, waitEnd, this);
    admissionCv_.wait(lock, [&] { return isStoppedOrFailStoppedFast() || hasSpaceHint(); });
    admissionWaitersAtomic_.fetch_sub(1u, std::memory_order_release);
  }

  item.fifoOrdinal = pos + 1u;
  fetchMaxAtomic(lastAdmittedOrdinalAtomic_, item.fifoOrdinal, std::memory_order_release);
  if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
    fetchMaxRaw(&sp->lastAdmittedOrdinal, item.fifoOrdinal);
  }
  if (wire) {
    wire->chunkSeqId = lastAdmittedSeqAtomic_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    if (wire->hasPresent) {
      wire->presentOrdinal =
          lastPresentOrdinalAtomic_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    }
  }
  if (outPresentOrdinal) *outPresentOrdinal = wire ? wire->presentOrdinal : 0;
  if (outFifoOrdinal) *outFifoOrdinal = item.fifoOrdinal;
  if (outChunkSeqId) *outChunkSeqId = wire ? wire->chunkSeqId : 0;
  const std::uint64_t publishChunkSeqId = wire ? wire->chunkSeqId : 0u;
  auto& slot = spscRing_[static_cast<std::size_t>(pos & kSpscRingMask)];
  slot.item.emplace(std::move(item));
  if (publishChunkSeqId != 0u) recordQueuePublish(this, publishChunkSeqId);
  // Release-store with seq_cst Dekker check against consumerWaitingAtomic_.
  slot.seq.store(pos + 1u, std::memory_order_seq_cst);
  if (consumerWaitingAtomic_.load(std::memory_order_seq_cst)) {
    std::lock_guard lock(mutex_);
    consumerCv_.notify_one();
  }
  return true;
}

bool DirectEncodeQueue::dequeueNext(DirectQueueItem& out, bool waitIfEmpty) {
  const auto stoppedOrFailStoppedSeqCst = [&]() noexcept {
    return stoppedAtomic_.load(std::memory_order_seq_cst) ||
           failStopAtomic_.load(std::memory_order_seq_cst);
  };
  const auto hasReady = [&]() noexcept {
    const std::uint64_t h = spscHead_.load(std::memory_order_relaxed);
    return spscRing_[static_cast<std::size_t>(h & kSpscRingMask)].seq.load(
               std::memory_order_seq_cst) == h + 1u &&
           executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u;
  };
  bool missedSpin = false;
  for (;;) {
    // Lock-free MPSC consumer fast path.
    if (isStoppedOrFailStoppedFast()) {
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return false;
    }
    const std::uint64_t head = spscHead_.load(std::memory_order_relaxed);
    auto& slot = spscRing_[static_cast<std::size_t>(head & kSpscRingMask)];
    if (slot.seq.load(std::memory_order_acquire) == head + 1u &&
        executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u) {
      flushRequestedAtomic_.store(false, std::memory_order_release);
      auto& item = *slot.item;
      if (!canExecuteDirectWireFifoItem(nextExecuteOrdinalAtomic_.load(std::memory_order_relaxed),
                                        item.fifoOrdinal, isStoppedOrFailStoppedFast())) {
        return false;
      }
      executingOrdinalAtomic_.store(item.fifoOrdinal, std::memory_order_release);
      const std::size_t bytes = item.chargedBytes;
      out = std::move(item);
      slot.item.reset();
      queuedBytesAtomic_.fetch_sub(bytes, std::memory_order_seq_cst);
      slot.seq.store(head + kSpscRingCapacity, std::memory_order_seq_cst);
      spscHead_.store(head + 1u, std::memory_order_seq_cst);
      if (admissionWaitersAtomic_.load(std::memory_order_seq_cst) != 0u) {
        std::lock_guard lock(mutex_);
        admissionCv_.notify_all();
      }
      if (!missedSpin) {
        spinMissStreak_.store(0u, std::memory_order_relaxed);
      }
      return true;
    }
    if (!waitIfEmpty) {
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return false;
    }
    bool tookDirect = false;
    if (pollSharedCommandIngest(&out, &tookDirect)) {
      if (tookDirect) {
        if (!missedSpin) {
          spinMissStreak_.store(0u, std::memory_order_relaxed);
        }
        return true;
      }
      continue;
    }
    if (auto* spinHdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
        spinHdr != nullptr && !sharedCommandsPending(*spinHdr)) {
      if (spinWaitSharedCommandRing(spinHdr, false)) {
        missedSpin = false;
        continue;
      }
      missedSpin = true;
    }
    std::unique_lock lock(mutex_);
    if (isStoppedOrFailStoppedFast()) {
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return false;
    }
    if (hasReady()) {
      continue;
    }
    auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
    if (hdr != nullptr && executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u) {
      syncSharedFlushRequestFast(hdr);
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
      if (prod2 > cons2 || hasReady() || stoppedOrFailStoppedSeqCst()) {
        consumerWaitingAtomic_.store(false, std::memory_order_release);
        __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
        continue;
      }
      auto waitScope =
          queueWaitScope(tracing::EventId::WorkerWaitBegin, tracing::EventId::WorkerWaitEnd, this);
      consumerCv_.wait(lock, [&] {
        return stoppedOrFailStoppedSeqCst() || hasReady() ||
               __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_ACQUIRE) == 0u ||
               sharedCommandsPending(*hdr) ||
               sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
      consumerWaitingAtomic_.store(false, std::memory_order_release);
      __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
      continue;
    }
    consumerWaitingAtomic_.store(true, std::memory_order_seq_cst);
    if (!hasReady() && !stoppedOrFailStoppedSeqCst()) {
      auto waitScope =
          queueWaitScope(tracing::EventId::WorkerWaitBegin, tracing::EventId::WorkerWaitEnd, this);
      consumerCv_.wait(lock, [&] {
        return stoppedOrFailStoppedSeqCst() || hasReady() ||
               sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
    }
    consumerWaitingAtomic_.store(false, std::memory_order_release);
  }
}

void DirectEncodeQueue::requestFlush() {
  flushRequestedAtomic_.store(true, std::memory_order_seq_cst);
  if (consumerWaitingAtomic_.load(std::memory_order_seq_cst)) {
    std::lock_guard lock(mutex_);
    consumerCv_.notify_one();
  }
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
  fetchMaxAtomic(flushThroughSeqAtomic_, targetSeqId, std::memory_order_seq_cst);
  if (consumerWaitingAtomic_.load(std::memory_order_seq_cst)) {
    std::lock_guard lock(mutex_);
    consumerCv_.notify_one();
  }
}

void DirectEncodeQueue::markSeqCommitted(std::uint64_t committedSeqId) {
  if (committedSeqId <= committedSeqAtomic_.load(std::memory_order_acquire)) {
    return;
  }
  fetchMaxAtomic(committedSeqAtomic_, committedSeqId, std::memory_order_release);
}

bool DirectEncodeQueue::isFlushRequestedForSeq(std::uint64_t seqId) const {
  if (flushRequestedAtomic_.load(std::memory_order_acquire) && !hasNextWireChunkReady()) {
    return true;
  }
  const std::uint64_t fts = flushThroughSeqAtomic_.load(std::memory_order_acquire);
  return fts > committedSeqAtomic_.load(std::memory_order_acquire) &&
         fts > completedSeqAtomic_.load(std::memory_order_acquire) && seqId >= fts;
}

DequeueStatus DirectEncodeQueue::dequeueNextWireChunkForDeferred(DirectQueueItem& out,
                                                                 std::chrono::milliseconds timeout,
                                                                 std::uint64_t lastDeferredSeq) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  const auto seqFlushPendingFast = [&]() noexcept {
    const std::uint64_t fts = flushThroughSeqAtomic_.load(std::memory_order_acquire);
    return fts > committedSeqAtomic_.load(std::memory_order_acquire) &&
           fts > completedSeqAtomic_.load(std::memory_order_acquire);
  };
  const auto hasReady = [&]() noexcept {
    const std::uint64_t h = spscHead_.load(std::memory_order_relaxed);
    return spscRing_[static_cast<std::size_t>(h & kSpscRingMask)].seq.load(
               std::memory_order_seq_cst) == h + 1u &&
           executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u;
  };
  bool missedSpin = false;
  for (;;) {
    // Lock-free MPSC consumer fast path for deferred chunk chaining.
    if (isStoppedOrFailStoppedFast()) return DequeueStatus::Stopped;
    if (auto* hdrFast = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
      syncSharedFlushRequestFast(hdrFast);
    }
    if (lastDeferredSeq != 0 && seqFlushPendingFast() &&
        lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_acquire)) {
      return DequeueStatus::FlushRequested;
    }
    if (hasReady()) {
      const std::uint64_t head = spscHead_.load(std::memory_order_relaxed);
      auto& slot = spscRing_[static_cast<std::size_t>(head & kSpscRingMask)];
      auto& item = *slot.item;
      const auto* texTask = std::get_if<DirectTextureUploadTask>(&item.payload);
      if (texTask && !texTask->inlineApplyFn) {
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
      slot.item.reset();
      queuedBytesAtomic_.fetch_sub(bytes, std::memory_order_seq_cst);
      slot.seq.store(head + kSpscRingCapacity, std::memory_order_seq_cst);
      spscHead_.store(head + 1u, std::memory_order_seq_cst);
      if (admissionWaitersAtomic_.load(std::memory_order_seq_cst) != 0u) {
        std::lock_guard lock(mutex_);
        admissionCv_.notify_all();
      }
      if (!missedSpin) {
        spinMissStreak_.store(0u, std::memory_order_relaxed);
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
      if (tookDirect) {
        if (!missedSpin) {
          spinMissStreak_.store(0u, std::memory_order_relaxed);
        }
        return DequeueStatus::Item;
      }
      continue;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return DequeueStatus::Timeout;
    }
    if (auto* spinHdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
        spinHdr != nullptr && !sharedCommandsPending(*spinHdr)) {
      if (spinWaitSharedCommandRing(spinHdr, true)) {
        missedSpin = false;
        continue;
      }
      missedSpin = true;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return DequeueStatus::Timeout;
    }
    std::unique_lock lock(mutex_);
    if (isStoppedOrFailStoppedFast()) return DequeueStatus::Stopped;
    auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire);
    syncSharedFlushRequestFast(hdr);
    if (lastDeferredSeq != 0 && seqFlushPendingFast() &&
        lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_acquire)) {
      return DequeueStatus::FlushRequested;
    }
    if (hasReady()) {
      continue;
    }
    if (flushRequestedAtomic_.load(std::memory_order_acquire) ||
        (seqFlushPendingFast() && !hasReady())) {
      flushRequestedAtomic_.store(false, std::memory_order_release);
      return DequeueStatus::FlushRequested;
    }
    bool timedOut = false;
    const auto stoppedOrFailStoppedSeqCst = [&]() noexcept {
      return stoppedAtomic_.load(std::memory_order_seq_cst) ||
             failStopAtomic_.load(std::memory_order_seq_cst);
    };
    const auto seqFlushPendingSeqCst = [&]() noexcept {
      const std::uint64_t fts = flushThroughSeqAtomic_.load(std::memory_order_seq_cst);
      return fts > committedSeqAtomic_.load(std::memory_order_seq_cst) &&
             fts > completedSeqAtomic_.load(std::memory_order_seq_cst);
    };
    if (hdr != nullptr && executingOrdinalAtomic_.load(std::memory_order_relaxed) == 0u) {
      const auto prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
      const auto cons = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE);
      if (prod > cons) {
        const auto wakeDeadline =
            std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(1));
        consumerWaitingAtomic_.store(true, std::memory_order_seq_cst);
        auto waitScope = queueWaitScope(tracing::EventId::WorkerWaitBegin,
                                        tracing::EventId::WorkerWaitEnd, this, lastDeferredSeq);
        timedOut = !consumerCv_.wait_until(lock, wakeDeadline, [&] {
          return stoppedOrFailStoppedSeqCst() ||
                 flushRequestedAtomic_.load(std::memory_order_seq_cst) ||
                 (seqFlushPendingSeqCst() &&
                  (lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_seq_cst) ||
                   !hasReady())) ||
                 hasReady() ||
                 __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_ACQUIRE) >
                     acknowledgedSharedFlushSeqAtomic_.load(std::memory_order_acquire) ||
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
      if (prod2 > cons2 ||
          reqFlush2 > acknowledgedSharedFlushSeqAtomic_.load(std::memory_order_acquire) ||
          stoppedOrFailStoppedSeqCst() || flushRequestedAtomic_.load(std::memory_order_seq_cst) ||
          (seqFlushPendingSeqCst() &&
           (lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_seq_cst) ||
            !hasReady())) ||
          hasReady()) {
        consumerWaitingAtomic_.store(false, std::memory_order_release);
        __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
        continue;
      }
      auto waitScope = queueWaitScope(tracing::EventId::WorkerWaitBegin,
                                      tracing::EventId::WorkerWaitEnd, this, lastDeferredSeq);
      timedOut = !consumerCv_.wait_until(lock, deadline, [&] {
        return stoppedOrFailStoppedSeqCst() ||
               flushRequestedAtomic_.load(std::memory_order_seq_cst) ||
               (seqFlushPendingSeqCst() &&
                (lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_seq_cst) ||
                 !hasReady())) ||
               hasReady() || __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_ACQUIRE) == 0u ||
               sharedCommandsPending(*hdr) ||
               __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_ACQUIRE) >
                   acknowledgedSharedFlushSeqAtomic_.load(std::memory_order_acquire) ||
               sharedRingHeaderAtomic_.load(std::memory_order_acquire) != hdr;
      });
      consumerWaitingAtomic_.store(false, std::memory_order_release);
      __atomic_store_n(&hdr->consumerSleeping, 0u, __ATOMIC_RELEASE);
    } else {
      consumerWaitingAtomic_.store(true, std::memory_order_seq_cst);
      auto waitScope = queueWaitScope(tracing::EventId::WorkerWaitBegin,
                                      tracing::EventId::WorkerWaitEnd, this, lastDeferredSeq);
      timedOut = !consumerCv_.wait_until(lock, deadline, [&] {
        return stoppedOrFailStoppedSeqCst() ||
               flushRequestedAtomic_.load(std::memory_order_seq_cst) ||
               (seqFlushPendingSeqCst() &&
                (lastDeferredSeq >= flushThroughSeqAtomic_.load(std::memory_order_seq_cst) ||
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
  const auto& slot = spscRing_[static_cast<std::size_t>(head & kSpscRingMask)];
  if (slot.seq.load(std::memory_order_acquire) != head + 1u) return false;
  return slot.item.has_value() && std::holds_alternative<ValidatedWireChunk>(slot.item->payload);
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
    if (slot.seq.load(std::memory_order_acquire) != head + idx + 1u) {
      break;
    }
    if (!slot.item || !std::holds_alternative<ValidatedWireChunk>(slot.item->payload)) {
      break;
    }
    const auto& wire = std::get<ValidatedWireChunk>(slot.item->payload);
    out[count++] = ChunkLookaheadView{
        std::span<const std::byte>(wire.slab.data(), wire.slab.size()),
        std::span<const DirectWireHandleRef>(wire.handles),
        wire.recordCount,
        wire.hasPresent,
        wire.hasReadback,
        wire.chunkSeqId,
        wire.sectionsValidated,
        std::span<const DirectWireBufferSnapshot>(wire.bufferSnapshots),
        std::span<const DirectInStreamUpload>(wire.inStreamUploads),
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

bool DirectEncodeQueue::tryPushRetiredPool(DirectWireCompletionRecord&& rec) noexcept {
  if (!rec.empty()) return false;
  std::uint64_t pos = retiredTail_.load(std::memory_order_relaxed);
  for (;;) {
    auto& slot = retiredPool_[static_cast<std::size_t>(pos & kRetiredPoolMask)];
    const std::uint64_t slotSeq = slot.seq.load(std::memory_order_acquire);
    const std::int64_t diff = static_cast<std::int64_t>(slotSeq) - static_cast<std::int64_t>(pos);
    if (diff == 0) {
      if (retiredTail_.compare_exchange_weak(pos, pos + 1u, std::memory_order_acq_rel,
                                             std::memory_order_relaxed)) {
        slot.rec.emplace(std::move(rec));
        slot.seq.store(pos + 1u, std::memory_order_release);
        return true;
      }
    } else if (diff < 0) {
      return false;  // pool full; drop excess best-effort
    } else {
      pos = retiredTail_.load(std::memory_order_relaxed);
    }
  }
}

bool DirectEncodeQueue::tryPopRetiredPool(DirectWireCompletionRecord& out) noexcept {
  std::uint64_t pos = retiredHead_.load(std::memory_order_relaxed);
  for (;;) {
    auto& slot = retiredPool_[static_cast<std::size_t>(pos & kRetiredPoolMask)];
    const std::uint64_t slotSeq = slot.seq.load(std::memory_order_acquire);
    const std::int64_t diff =
        static_cast<std::int64_t>(slotSeq) - static_cast<std::int64_t>(pos + 1u);
    if (diff == 0) {
      if (retiredHead_.compare_exchange_weak(pos, pos + 1u, std::memory_order_acq_rel,
                                             std::memory_order_relaxed)) {
        out = std::move(*slot.rec);
        slot.rec.reset();
        slot.seq.store(pos + kRetiredPoolCapacity, std::memory_order_release);
        return true;
      }
    } else if (diff < 0) {
      return false;
    } else {
      pos = retiredHead_.load(std::memory_order_relaxed);
    }
  }
}

void DirectEncodeQueue::advancePendingRingHead() noexcept {
  for (;;) {
    const std::uint64_t h = pendingHead_.load(std::memory_order_seq_cst);
    const std::uint64_t t = pendingTail_.load(std::memory_order_seq_cst);
    if (h >= t) break;
    auto& slot = pendingRing_[static_cast<std::size_t>(h & kPendingRingMask)];
    auto st = PendingRingSlot::retired(h);
    if (!slot.state.compare_exchange_strong(st, 0u, std::memory_order_acq_rel,
                                            std::memory_order_relaxed)) {
      break;
    }
    pendingHead_.store(h + 1u, std::memory_order_seq_cst);
  }
}

void DirectEncodeQueue::recycleRetiredChunkVectors(ValidatedWireChunk& chunk) noexcept {
  DirectWireCompletionRecord rec;
  if (tryPopRetiredPool(rec)) {
    rec.swapVectorsInto(chunk);
  }
}

bool DirectEncodeQueue::recordPendingCompletion(DirectWireCompletionRecord&& completion) {
  const auto seq = completion.chunkSeqId;
  if (completion.empty() || seq == 0 ||
      seq > lastAdmittedSeqAtomic_.load(std::memory_order_acquire)) {
    return false;
  }

  // Fast lock-free path for strictly monotonic non-terminal completions.
  if (!completion.terminalFailure && failedSeqIdAtomic_.load(std::memory_order_acquire) == 0u &&
      coldPendingActiveAtomic_.load(std::memory_order_acquire) == 0u) {
    const std::uint64_t completed = completedSeqAtomic_.load(std::memory_order_seq_cst);
    if (seq <= completed) {
      retiringCompletionsAtomic_.fetch_add(1u, std::memory_order_seq_cst);
      const std::uint64_t prodSeq = completion.producerSeq;
      const bool ok = completion.retire(completed);
      if (prodSeq != 0u) {
        if (auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
          fetchMaxRaw(&hdr->completedProducerSeq, prodSeq);
        }
      }
      retiringCompletionsAtomic_.fetch_sub(1u, std::memory_order_release);
      if (ok && completion.empty()) {
        (void)tryPushRetiredPool(std::move(completion));
      }
      return ok;
    }

    const std::uint64_t lastFast = lastFastPendingSeqAtomic_.load(std::memory_order_relaxed);
    const std::uint64_t tail = pendingTail_.load(std::memory_order_relaxed);
    const std::uint64_t head = pendingHead_.load(std::memory_order_acquire);
    if (seq > lastFast && (tail - head) < kPendingRingCapacity) {
      auto& slot = pendingRing_[static_cast<std::size_t>(tail & kPendingRingMask)];
      if (slot.state.load(std::memory_order_acquire) == 0u) {
        lastFastPendingSeqAtomic_.store(seq, std::memory_order_release);
        slot.chunkSeqId.store(seq, std::memory_order_release);
        slot.rec.emplace(std::move(completion));
        fastPendingCountAtomic_.fetch_add(1u, std::memory_order_seq_cst);
        slot.state.store(PendingRingSlot::ready(tail), std::memory_order_seq_cst);
        pendingTail_.store(tail + 1u, std::memory_order_seq_cst);
        // Dekker check: if GPU already advanced completedSeqAtomic_ past seq
        // before observing slot.state == 1, claim and retire immediately.
        const std::uint64_t completed2 = completedSeqAtomic_.load(std::memory_order_seq_cst);
        if (seq <= completed2) {
          auto expected = PendingRingSlot::ready(tail);
          if (slot.state.compare_exchange_strong(expected, PendingRingSlot::claimed(tail),
                                                 std::memory_order_acq_rel,
                                                 std::memory_order_relaxed)) {
            DirectWireCompletionRecord rec = std::move(*slot.rec);
            slot.rec.reset();
            const std::uint64_t prodSeq = rec.producerSeq;
            (void)rec.retire(completed2);
            if (prodSeq != 0u) {
              if (auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
                fetchMaxRaw(&hdr->completedProducerSeq, prodSeq);
              }
            }
            fastPendingCountAtomic_.fetch_sub(1u, std::memory_order_release);
            slot.state.store(PendingRingSlot::retired(tail), std::memory_order_seq_cst);
            advancePendingRingHead();
            if (rec.empty()) {
              (void)tryPushRetiredPool(std::move(rec));
            }
          }
        }
        return true;
      }
    }
  }

  // Cold path: out-of-order, duplicate, terminal failure, or ring full.
  std::uint64_t completed = 0u;
  FailStopNotification failStopNotify{};
  DirectWireCompletionRecord immediateRetire{};
  bool shouldRetire = false;
  {
    std::lock_guard lock(mutex_);
    // Reject duplicates already living in pendingRing_.
    const std::uint64_t fastHead = pendingHead_.load(std::memory_order_acquire);
    const std::uint64_t fastTail = pendingTail_.load(std::memory_order_acquire);
    for (std::uint64_t idx = fastHead; idx < fastTail; ++idx) {
      const auto& slot = pendingRing_[static_cast<std::size_t>(idx & kPendingRingMask)];
      const auto st = slot.state.load(std::memory_order_acquire);
      if ((st == PendingRingSlot::ready(idx) || st == PendingRingSlot::claimed(idx)) &&
          slot.chunkSeqId.load(std::memory_order_relaxed) == seq) {
        return false;
      }
    }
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
    completed = completedSeqAtomic_.load(std::memory_order_seq_cst);
    if (seq <= completed) {
      if (completion.terminalFailure) return false;
      retiringCompletionsAtomic_.fetch_add(1u, std::memory_order_seq_cst);
      immediateRetire = std::move(completion);
      shouldRetire = true;
    } else {
      const bool isTerminal = completion.terminalFailure;
      if (appendBack) {
        pending_.push_back(std::move(completion));
      } else {
        pending_.insert(insertPos, std::move(completion));
      }
      coldPendingActiveAtomic_.store(pending_.size(), std::memory_order_seq_cst);
      if (isTerminal) {
        std::uint64_t prevFail = failedSeqIdAtomic_.load(std::memory_order_acquire);
        while (prevFail == 0u || seq < prevFail) {
          if (failedSeqIdAtomic_.compare_exchange_weak(prevFail, seq, std::memory_order_acq_rel,
                                                       std::memory_order_acquire)) {
            break;
          }
        }
        failStopNotify = enterFailStopLocked(/*shutdown=*/false);
      }
    }
  }
  if (shouldRetire) {
    const std::uint64_t prodSeq = immediateRetire.producerSeq;
    const bool ok = immediateRetire.retire(completed);
    if (prodSeq != 0u) {
      if (auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
        fetchMaxRaw(&hdr->completedProducerSeq, prodSeq);
      }
    }
    retiringCompletionsAtomic_.fetch_sub(1u, std::memory_order_release);
    return ok;
  }
  failStopNotify.dispatch();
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
  FailStopNotification failStopNotify{};
  {
    std::lock_guard lock(mutex_);
    std::uint64_t prevFail = failedSeqIdAtomic_.load(std::memory_order_acquire);
    while (prevFail == 0u || firstSeqId < prevFail) {
      if (failedSeqIdAtomic_.compare_exchange_weak(prevFail, firstSeqId, std::memory_order_acq_rel,
                                                   std::memory_order_acquire)) {
        break;
      }
    }
    failStopNotify = enterFailStopLocked(/*shutdown=*/false);
    // Migrate any matching fast-ring records into cold pending_ so terminal
    // failure drainage retires them cleanly under mutex_.
    const std::uint64_t fastHead = pendingHead_.load(std::memory_order_acquire);
    const std::uint64_t fastTail = pendingTail_.load(std::memory_order_acquire);
    for (std::uint64_t idx = fastHead; idx < fastTail; ++idx) {
      auto& slot = pendingRing_[static_cast<std::size_t>(idx & kPendingRingMask)];
      auto st = slot.state.load(std::memory_order_acquire);
      if (st == PendingRingSlot::ready(idx) &&
          slot.chunkSeqId.load(std::memory_order_relaxed) >= firstSeqId) {
        if (slot.state.compare_exchange_strong(st, PendingRingSlot::claimed(idx),
                                               std::memory_order_acq_rel,
                                               std::memory_order_relaxed)) {
          DirectWireCompletionRecord rec = std::move(*slot.rec);
          slot.rec.reset();
          fastPendingCountAtomic_.fetch_sub(1u, std::memory_order_release);
          slot.state.store(PendingRingSlot::retired(idx), std::memory_order_seq_cst);
          rec.terminalFailure = true;
          rec.prefixDrained = true;
          auto pos = std::lower_bound(pending_.begin(), pending_.end(), rec.chunkSeqId,
                                      [](const DirectWireCompletionRecord& r,
                                         std::uint64_t target) { return r.chunkSeqId < target; });
          if (pos == pending_.end() || pos->chunkSeqId != rec.chunkSeqId) {
            pending_.insert(pos, std::move(rec));
          }
        }
      }
    }
    advancePendingRingHead();
    auto it = std::lower_bound(pending_.begin(), pending_.end(), firstSeqId,
                               [](const DirectWireCompletionRecord& rec, std::uint64_t target) {
                                 return rec.chunkSeqId < target;
                               });
    for (; it != pending_.end(); ++it) {
      it->terminalFailure = true;
      it->prefixDrained = true;
    }
    coldPendingActiveAtomic_.store(pending_.size(), std::memory_order_seq_cst);
    broadcast();
  }
  failStopNotify.dispatch();
}

bool DirectEncodeQueue::advanceWaterlineAndRetire(std::uint64_t completedSeqId,
                                                  std::uint64_t presentCompletedSeqId) {
  if (!directWireWaterlinesValid(presentCompletedSeqId, completedSeqId,
                                 lastAdmittedSeqAtomic_.load(std::memory_order_acquire))) {
    return false;
  }
  const std::uint64_t failedSeq = failedSeqIdAtomic_.load(std::memory_order_seq_cst);
  if (failedSeq != 0u && completedSeqId >= failedSeq) {
    return false;
  }
  if (completedSeqId < completedSeqAtomic_.load(std::memory_order_acquire) ||
      presentCompletedSeqId < presentCompletedSeqAtomic_.load(std::memory_order_acquire)) {
    return false;
  }
  // Atomically advance waterlines without regression or crossing failedSeqIdAtomic_.
  {
    std::uint64_t curComp = completedSeqAtomic_.load(std::memory_order_seq_cst);
    while (completedSeqId > curComp) {
      const std::uint64_t curFail = failedSeqIdAtomic_.load(std::memory_order_seq_cst);
      if (curFail != 0u && completedSeqId >= curFail) {
        return false;
      }
      if (curFail == 0u && (failStopAtomic_.load(std::memory_order_seq_cst) ||
                            stoppedAtomic_.load(std::memory_order_seq_cst))) {
        return false;
      }
      if (completedSeqAtomic_.compare_exchange_weak(
              curComp, completedSeqId, std::memory_order_seq_cst, std::memory_order_seq_cst)) {
        break;
      }
    }
    if (completedSeqId < curComp) {
      return false;
    }
  }
  if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
    fetchMaxRaw(&sp->completedSeqId, completedSeqId);
  }
  {
    std::uint64_t curPres = presentCompletedSeqAtomic_.load(std::memory_order_seq_cst);
    while (presentCompletedSeqId > curPres) {
      const std::uint64_t curFail = failedSeqIdAtomic_.load(std::memory_order_seq_cst);
      if (curFail != 0u && presentCompletedSeqId >= curFail) {
        return false;
      }
      if (curFail == 0u && (failStopAtomic_.load(std::memory_order_seq_cst) ||
                            stoppedAtomic_.load(std::memory_order_seq_cst))) {
        return false;
      }
      if (presentCompletedSeqAtomic_.compare_exchange_weak(curPres, presentCompletedSeqId,
                                                           std::memory_order_seq_cst,
                                                           std::memory_order_seq_cst)) {
        break;
      }
    }
    if (presentCompletedSeqId < curPres) {
      return false;
    }
  }

  struct ClaimedFastSlot {
    PendingRingSlot* slot = nullptr;
    std::uint64_t index = 0u;
    DirectWireCompletionRecord rec;
  };
  std::array<std::optional<ClaimedFastSlot>, 8> inlineFast{};
  std::size_t inlineFastCount = 0u;
  std::vector<ClaimedFastSlot> extraFast;
  std::uint64_t maxRetiredProducerSeq = 0u;

  auto pushFast = [&](PendingRingSlot* slot, std::uint64_t index,
                      DirectWireCompletionRecord&& rec) {
    if (rec.producerSeq > maxRetiredProducerSeq) {
      maxRetiredProducerSeq = rec.producerSeq;
    }
    if (inlineFastCount < inlineFast.size()) {
      inlineFast[inlineFastCount++].emplace(ClaimedFastSlot{slot, index, std::move(rec)});
    } else {
      extraFast.push_back(ClaimedFastSlot{slot, index, std::move(rec)});
    }
  };

  // Lock-free scan of monotonic pendingRing_.
  bool sawConcurrentRetirer = false;
  const std::uint64_t scanHead = pendingHead_.load(std::memory_order_seq_cst);
  const std::uint64_t scanTail = pendingTail_.load(std::memory_order_seq_cst);
  for (std::uint64_t idx = scanHead; idx < scanTail; ++idx) {
    auto& slot = pendingRing_[static_cast<std::size_t>(idx & kPendingRingMask)];
    auto st = slot.state.load(std::memory_order_seq_cst);
    if (st == PendingRingSlot::ready(idx)) {
      if (slot.chunkSeqId.load(std::memory_order_acquire) > completedSeqId) {
        if (slot.state.load(std::memory_order_acquire) != st) continue;
        break;  // pendingRing_ is strictly monotonic
      }
      if (slot.state.compare_exchange_strong(st, PendingRingSlot::claimed(idx),
                                             std::memory_order_acq_rel,
                                             std::memory_order_relaxed)) {
        DirectWireCompletionRecord rec = std::move(*slot.rec);
        slot.rec.reset();
        DXMT9_ASSERT(rec.chunkSeqId <= completedSeqId && "NoStalePendingClaim");
        pushFast(&slot, idx, std::move(rec));
      } else if (st == PendingRingSlot::claimed(idx)) {
        sawConcurrentRetirer = true;
      }
    } else if (st == PendingRingSlot::claimed(idx)) {
      sawConcurrentRetirer = true;
    }
  }

  // Retire fast-ring records outside all queue locks.
  for (std::size_t i = 0u; i < inlineFastCount; ++i) {
    auto& claimed = *inlineFast[i];
    (void)claimed.rec.retire(completedSeqId);
    fastPendingCountAtomic_.fetch_sub(1u, std::memory_order_release);
    claimed.slot->state.store(PendingRingSlot::retired(claimed.index), std::memory_order_seq_cst);
  }
  for (auto& claimed : extraFast) {
    (void)claimed.rec.retire(completedSeqId);
    fastPendingCountAtomic_.fetch_sub(1u, std::memory_order_release);
    claimed.slot->state.store(PendingRingSlot::retired(claimed.index), std::memory_order_seq_cst);
  }
  if (inlineFastCount != 0u || !extraFast.empty()) {
    advancePendingRingHead();
  }

  // Cold path: drain out-of-order/terminal pending_ deque only if active.
  std::vector<DirectWireCompletionRecord> coldRetire;
  if (coldPendingActiveAtomic_.load(std::memory_order_seq_cst) != 0u) {
    std::lock_guard lock(mutex_);
    while (!pending_.empty() &&
           canRetireChunkCompletion(completedSeqId, pending_.front().chunkSeqId,
                                    pending_.front().terminalFailure,
                                    pending_.front().prefixDrained)) {
      if (pending_.front().producerSeq > maxRetiredProducerSeq) {
        maxRetiredProducerSeq = pending_.front().producerSeq;
      }
      coldRetire.push_back(std::move(pending_.front()));
      pending_.pop_front();
    }
    if (failedSeqIdAtomic_.load(std::memory_order_acquire) != 0u && !pending_.empty()) {
      std::size_t writeIdx = 0u;
      for (std::size_t readIdx = 0u; readIdx < pending_.size(); ++readIdx) {
        auto& rec = pending_[readIdx];
        if (canRetireChunkCompletion(completedSeqId, rec.chunkSeqId, rec.terminalFailure,
                                     rec.prefixDrained)) {
          if (rec.producerSeq > maxRetiredProducerSeq) {
            maxRetiredProducerSeq = rec.producerSeq;
          }
          coldRetire.push_back(std::move(rec));
        } else {
          if (writeIdx != readIdx) {
            pending_[writeIdx] = std::move(rec);
          }
          ++writeIdx;
        }
      }
      pending_.resize(writeIdx);
    }
    coldPendingActiveAtomic_.store(pending_.size(), std::memory_order_seq_cst);
    if (!coldRetire.empty()) {
      retiringCompletionsAtomic_.fetch_add(coldRetire.size(), std::memory_order_seq_cst);
    }
  }
  if (!coldRetire.empty()) {
    for (auto& rec : coldRetire) {
      (void)rec.retire(completedSeqId);
    }
    retiringCompletionsAtomic_.fetch_sub(coldRetire.size(), std::memory_order_release);
  }

  // Drain guarantee: if another thread was mid-retire on an earlier slot <=
  // completedSeqId, wait until those slots finish retiring before returning so
  // teardown/drain callers never observe in-flight retire() callbacks.
  if (sawConcurrentRetirer) {
    for (;;) {
      bool stillRetiring = false;
      const std::uint64_t h = pendingHead_.load(std::memory_order_seq_cst);
      const std::uint64_t t = std::min(scanTail, pendingTail_.load(std::memory_order_seq_cst));
      for (std::uint64_t idx = h; idx < t; ++idx) {
        const auto& slot = pendingRing_[static_cast<std::size_t>(idx & kPendingRingMask)];
        const auto st = slot.state.load(std::memory_order_seq_cst);
        if (st == PendingRingSlot::claimed(idx) &&
            slot.chunkSeqId.load(std::memory_order_relaxed) <= completedSeqId) {
          stillRetiring = true;
          break;
        }
      }
      if (!stillRetiring) break;
      std::this_thread::yield();
    }
    advancePendingRingHead();
  }

  if (maxRetiredProducerSeq != 0u) {
    if (auto* hdr = sharedRingHeaderAtomic_.load(std::memory_order_acquire)) {
      fetchMaxRaw(&hdr->completedProducerSeq, maxRetiredProducerSeq);
    }
  }

  for (std::size_t i = 0u; i < inlineFastCount; ++i) {
    if (inlineFast[i]->rec.empty()) {
      (void)tryPushRetiredPool(std::move(inlineFast[i]->rec));
    }
  }
  for (auto& claimed : extraFast) {
    if (claimed.rec.empty()) {
      (void)tryPushRetiredPool(std::move(claimed.rec));
    }
  }
  for (auto& rec : coldRetire) {
    if (rec.empty()) {
      (void)tryPushRetiredPool(std::move(rec));
    }
  }
  return true;
}

bool DirectEncodeQueue::waitOrdinalLocked(ScopedUniqueLock& lock, std::uint64_t target) {
  if (target > lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire)) return false;
  if (encodedOrdinalAtomic_.load(std::memory_order_acquire) >= target) return true;
  drainWaitersAtomic_.fetch_add(1u, std::memory_order_seq_cst);
  auto waitScope = queueWaitScope(tracing::EventId::DrainWaitBegin, tracing::EventId::DrainWaitEnd,
                                  this, target);
  drainCv_.wait(lock.native(), [&] {
    return encodedOrdinalAtomic_.load(std::memory_order_seq_cst) >= target ||
           isStoppedOrFailStoppedFast();
  });
  drainWaitersAtomic_.fetch_sub(1u, std::memory_order_release);
  return encodedOrdinalAtomic_.load(std::memory_order_acquire) >= target;
}
bool DirectEncodeQueue::waitDrained() {
  const std::uint64_t target = lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire);
  if (encodedOrdinalAtomic_.load(std::memory_order_acquire) >= target) return true;
  ScopedUniqueLock lock(mutex_);
  return waitOrdinalLocked(lock, target);
}
bool DirectEncodeQueue::waitOrdinalEncoded(std::uint64_t targetOrdinal) {
  if (targetOrdinal > lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire)) return false;
  if (encodedOrdinalAtomic_.load(std::memory_order_acquire) >= targetOrdinal) return true;
  ScopedUniqueLock lock(mutex_);
  return waitOrdinalLocked(lock, targetOrdinal);
}
void DirectEncodeQueue::broadcast() {
  admissionCv_.notify_all();
  consumerCv_.notify_all();
  drainCv_.notify_all();
}
void DirectEncodeQueue::enterFailStop() {
  FailStopNotification notify{};
  {
    std::lock_guard lock(mutex_);
    notify = enterFailStopLocked(/*shutdown=*/false);
  }
  notify.dispatch();
}
bool DirectEncodeQueue::resetAfterFailStop(
    void (*onDroppedPatch)(void*, const DirectBufferPatchTask&) noexcept, void* onDroppedPatchCtx,
    FailStopDroppedWork* outDropped) {
  std::lock_guard lock(mutex_);
  if (stoppedAtomic_.load(std::memory_order_acquire)) {
    return false;
  }
  if (!failStopAtomic_.load(std::memory_order_acquire)) {
    return true;
  }
  const std::uint64_t lastOrd = lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire);
  const std::uint64_t lastSeq = lastAdmittedSeqAtomic_.load(std::memory_order_acquire);
  if (onDroppedPatch != nullptr || outDropped != nullptr) {
    const std::uint64_t head = spscHead_.load(std::memory_order_acquire);
    const std::uint64_t tail = spscTail_.load(std::memory_order_acquire);
    const std::uint64_t count =
        tail >= head ? std::min<std::uint64_t>(tail - head, kSpscRingCapacity) : 0u;
    for (std::uint64_t i = 0u; i < count; ++i) {
      const std::uint64_t pos = head + i;
      auto& slot = spscRing_[static_cast<std::size_t>(pos & kSpscRingMask)];
      if (!slot.item.has_value()) continue;
      if (auto* patch = std::get_if<DirectBufferPatchTask>(&slot.item->payload)) {
        if (onDroppedPatch != nullptr) {
          onDroppedPatch(onDroppedPatchCtx, *patch);
        } else if (outDropped != nullptr) {
          try {
            outDropped->bufferPatches.push_back(std::move(*patch));
          } catch (...) {
          }
        }
      } else if (outDropped != nullptr) {
        if (auto* texUpload = std::get_if<DirectTextureUploadTask>(&slot.item->payload)) {
          if (texUpload->recoverOnFailStopFn != nullptr) {
            try {
              outDropped->textureUploads.push_back(std::move(*texUpload));
            } catch (...) {
            }
          }
        } else if (auto* chunk = std::get_if<ValidatedWireChunk>(&slot.item->payload)) {
          for (auto& snap : chunk->updateTextureDirtySnapshots) {
            try {
              outDropped->dirtySnapshots.push_back(std::move(snap));
            } catch (...) {
            }
          }
          chunk->updateTextureDirtySnapshots.clear();
        }
      }
    }
  }
  for (std::size_t i = 0u; i < kSpscRingCapacity; ++i) {
    const std::uint64_t pos = lastOrd + i;
    auto& slot = spscRing_[static_cast<std::size_t>(pos & kSpscRingMask)];
    slot.item.reset();
    slot.seq.store(pos, std::memory_order_relaxed);
  }
  const std::uint64_t curPresentOrd = lastPresentOrdinalAtomic_.load(std::memory_order_acquire);
  const auto rebase =
      planFailStopRebase(ChunkSeqId{completedSeqAtomic_.load(std::memory_order_acquire)},
                         ChunkSeqId{presentCompletedSeqAtomic_.load(std::memory_order_acquire)},
                         ChunkSeqId{committedSeqAtomic_.load(std::memory_order_acquire)},
                         PresentOrdinal{curPresentOrd}, ChunkSeqId{lastSeq}, FifoOrdinal{lastOrd},
                         PresentOrdinal{curPresentOrd});
  spscHead_.store(rebase.spscHead.value, std::memory_order_release);
  spscTail_.store(rebase.spscTail.value, std::memory_order_release);
  for (std::size_t i = 0u; i < kPendingRingCapacity; ++i) {
    pendingRing_[i].rec.reset();
    pendingRing_[i].chunkSeqId.store(0u, std::memory_order_relaxed);
    pendingRing_[i].state.store(0u, std::memory_order_relaxed);
  }
  pendingHead_.store(0u, std::memory_order_release);
  pendingTail_.store(0u, std::memory_order_release);
  lastFastPendingSeqAtomic_.store(0u, std::memory_order_release);
  pending_.clear();
  coldPendingActiveAtomic_.store(0u, std::memory_order_release);
  retiringCompletionsAtomic_.store(0u, std::memory_order_release);
  fastPendingCountAtomic_.store(0u, std::memory_order_release);
  queuedBytesAtomic_.store(0u, std::memory_order_release);
  failedSeqIdAtomic_.store(0u, std::memory_order_release);
  executingOrdinalAtomic_.store(0u, std::memory_order_release);
  nextExecuteOrdinalAtomic_.store(rebase.nextExecuteOrdinal.value, std::memory_order_release);
  encodedOrdinalAtomic_.store(rebase.encodedOrdinal.value, std::memory_order_release);
  completedSeqAtomic_.store(rebase.completedSeq.value, std::memory_order_release);
  presentCompletedSeqAtomic_.store(rebase.presentCompletedSeq.value, std::memory_order_release);
  committedSeqAtomic_.store(rebase.directEncodedSeq.value, std::memory_order_release);
  flushThroughSeqAtomic_.store(0u, std::memory_order_release);
  flushRequestedAtomic_.store(false, std::memory_order_release);
  for (auto& entry : sharedSlotSeqMap_) {
    entry.producerSeq.store(0u, std::memory_order_relaxed);
    entry.chunkSeqId.store(0u, std::memory_order_relaxed);
  }
  spinMissStreak_.store(0u, std::memory_order_relaxed);
  failStopAtomic_.store(false, std::memory_order_seq_cst);
  (void)deviceEpochAtomic_.fetch_add(1u, std::memory_order_acq_rel);
  if (auto* sp = sharedProgressAtomic_.load(std::memory_order_acquire)) {
    publishToSharedProgress(sp, rebase.completedSeq, rebase.encodedOrdinal, FifoOrdinal{lastOrd});
  }
  publishHealthWordLocked();
  broadcast();
  return true;
}
void DirectEncodeQueue::requestShutdown() {
  FailStopNotification notify{};
  {
    std::lock_guard lock(mutex_);
    notify = enterFailStopLocked(/*shutdown=*/true);
  }
  notify.dispatch();
}
DirectQueueProgress DirectEncodeQueue::progress() const {
  std::lock_guard lock(mutex_);
  DirectQueueProgress result{};
  result.lastAdmittedOrdinal = lastAdmittedOrdinalAtomic_.load(std::memory_order_acquire);
  result.encodedOrdinal = encodedOrdinalAtomic_.load(std::memory_order_acquire);
  result.lastAdmittedSeqId = lastAdmittedSeqAtomic_.load(std::memory_order_acquire);
  result.lastPresentOrdinal = lastPresentOrdinalAtomic_.load(std::memory_order_acquire);
  result.completedSeqId = completedSeqAtomic_.load(std::memory_order_acquire);
  result.presentCompletedSeqId = presentCompletedSeqAtomic_.load(std::memory_order_acquire);
  result.queuedItems = queuedItemsFast();
  result.queuedBytes = queuedBytesAtomic_.load(std::memory_order_acquire);
  result.pendingCompletions = pending_.size() +
                              fastPendingCountAtomic_.load(std::memory_order_acquire) +
                              retiringCompletionsAtomic_.load(std::memory_order_acquire);
  result.stopped = stoppedAtomic_.load(std::memory_order_acquire);
  result.failStop = failStopAtomic_.load(std::memory_order_acquire);
  return result;
}

}  // namespace dxmt9::direct_wire
