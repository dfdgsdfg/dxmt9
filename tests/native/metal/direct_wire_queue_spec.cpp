#include "metal/state/dxmt9_direct_encode_queue.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <future>
#include <iostream>
#include <thread>
#include <type_traits>

namespace {
[[maybe_unused]] inline void requireCheck(bool cond, const char* expr, int line) noexcept {
  if (!cond) {
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, line, expr);
    std::abort();
  }
}
}  // namespace

#define require(...) requireCheck(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

using namespace dxmt9::direct_wire;
using namespace std::chrono_literals;

namespace {
void release(void* ctx) noexcept {
  ++*static_cast<std::atomic<unsigned>*>(ctx);
}
bool applyUploadTask(void* ctx) noexcept {
  if (ctx) {
    *static_cast<std::byte*>(ctx) = std::byte{42};
  }
  return true;
}
DirectTextureUploadTask uploadTask(std::atomic<unsigned>& releases,
                                   std::byte* destination = nullptr, std::size_t bytes = 1u) {
  DirectTextureUploadTask task;
  task.uploadBytes = bytes;
  task.applyFn = applyUploadTask;
  task.applyCtx = destination;
  task.stateOwner = std::shared_ptr<void>(&releases, [](void* p) noexcept { release(p); });
  return task;
}
ValidatedWireChunk chunk(DirectWireSlabPool& pool, std::atomic<unsigned>& releases,
                         bool present = false, std::size_t bytes = 8) {
  ValidatedWireChunk result;
  result.slab = std::move(*pool.tryAcquire(bytes));
  result.hasPresent = present;
  DirectWireHandleRef handle;
  result.handles.push_back(handle);
  result.fallbackOwners.emplace_back(&releases, release);
  return result;
}
void admissionAndPresentOrdinals() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue(1, 8);
  require(queue.maxBytes() == 8);
  require(!queue.waitAdmission(0) && !queue.waitAdmission(9));
  DirectEncodeQueue empty(0, 8);
  require(!empty.waitAdmission(1));
  for (std::uint64_t i = 0; i < 3; ++i) {
    std::uint64_t ordinal = 99;
    require(queue.enqueueWireChunk(chunk(pool, releases, i != 0), false, &ordinal));
    require(ordinal == i);
    auto waiter = std::async(std::launch::async, [&] { return queue.waitAdmission(8); });
    require(waiter.wait_for(20ms) == std::future_status::timeout);
    DirectQueueItem item;
    require(queue.dequeueNext(item, false));
    require(waiter.get());
    require(queue.markItemEncoded(i + 1));
  }
  for (bool fail : {false, true}) {
    DirectEncodeQueue terminal(1, 8);
    require(terminal.enqueueWireChunk(chunk(pool, releases), false));
    auto waiter = std::async(std::launch::async, [&] { return terminal.waitAdmission(8); });
    require(waiter.wait_for(20ms) == std::future_status::timeout);
    if (fail)
      terminal.enterFailStop();
    else
      terminal.requestShutdown();
    require(waiter.wait_for(200ms) == std::future_status::ready && !waiter.get());
    require(terminal.isStoppedOrFailStopped());
  }
}
void deferredDequeue() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue;
  DirectQueueItem item;
  require(queue.dequeueNextWireChunkForDeferred(item, 1ms) == DequeueStatus::Timeout);
  auto waiter = std::async(std::launch::async,
                           [&] { return queue.dequeueNextWireChunkForDeferred(item, 1s); });
  require(waiter.wait_for(20ms) == std::future_status::timeout);
  queue.requestFlush();
  require(waiter.wait_for(200ms) == std::future_status::ready);
  require(waiter.get() == DequeueStatus::FlushRequested);
  require(!queue.isFlushRequested());
  require(queue.enqueueWireChunk(chunk(pool, releases), false));
  queue.requestFlush();
  require(queue.dequeueNextWireChunkForDeferred(item, 1ms) == DequeueStatus::Item);
  require(!queue.isFlushRequested());
  require(item.fifoOrdinal == 1 && queue.progress().queuedBytes == 0);
  require(queue.markItemEncoded(1));
  require(queue.enqueueTextureUpload(uploadTask(releases), false));
  require(queue.dequeueNextWireChunkForDeferred(item, 1ms) == DequeueStatus::FlushRequested);
  require(queue.progress().queuedItems == 1 && queue.progress().encodedOrdinal == 1);
  queue.requestFlush();
  require(queue.dequeueNext(item, false));
  require(!queue.isFlushRequested());
  require(item.fifoOrdinal == 2 && queue.markItemEncoded(2));
  for (bool fail : {false, true}) {
    DirectEncodeQueue terminal;
    auto stopped = std::async(std::launch::async, [&] {
      DirectQueueItem next;
      return terminal.dequeueNextWireChunkForDeferred(next, 1s);
    });
    require(stopped.wait_for(20ms) == std::future_status::timeout);
    if (fail)
      terminal.enterFailStop();
    else
      terminal.requestShutdown();
    require(stopped.wait_for(200ms) == std::future_status::ready);
    require(stopped.get() == DequeueStatus::Stopped);
  }
}
void fifoAndDrain() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue;
  std::byte backing{};
  require(queue.enqueueTextureUpload(uploadTask(releases, &backing), false));
  require(queue.enqueueWireChunk(chunk(pool, releases, true), false));
  require(queue.enqueueTextureUpload(uploadTask(releases, &backing), false));
  require(queue.enqueueWireChunk(chunk(pool, releases), false));
  auto drain = std::async(std::launch::async, [&] { return queue.waitDrained(); });
  auto fence = std::async(std::launch::async, [&] { return queue.waitOrdinalEncoded(2); });
  require(drain.wait_for(20ms) == std::future_status::timeout);
  DirectQueueItem item;
  for (std::uint64_t ordinal = 1; ordinal <= 4; ++ordinal) {
    require(queue.dequeueNext(item, false));
    require(item.fifoOrdinal == ordinal);
    DirectQueueItem forbidden;
    require(!queue.dequeueNext(forbidden, false));  // Only one outstanding consumer item.
    require(!queue.markItemEncoded(ordinal + 1));
    if (auto* task = std::get_if<DirectTextureUploadTask>(&item.payload)) {
      require(task->applyFn(task->applyCtx));
    } else {
      const auto& wire = std::get<ValidatedWireChunk>(item.payload);
      require(backing == std::byte{42});  // UploadBeforeDraw.
      require(wire.chunkSeqId == ordinal / 2);
      require(wire.presentOrdinal == (ordinal == 2 ? 1 : 0));
    }
    require(drain.wait_for(10ms) == std::future_status::timeout);
    if (ordinal <= 2) require(fence.wait_for(10ms) == std::future_status::timeout);
    require(queue.markItemEncoded(ordinal));
    if (ordinal == 2) require(fence.get());
  }
  require(drain.get());
  require(!queue.waitOrdinalEncoded(5));
  require(queue.waitOrdinalEncoded(4));
  require(queue.progress().lastAdmittedSeqId == 2);
}
void backPressureAndRollback() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue(1, 8);
  require(queue.enqueueWireChunk(chunk(pool, releases, true), false));
  require(!queue.enqueueWireChunk(chunk(pool, releases, true), false));
  require(releases == 1 && pool.inUseCount() == 1);
  require(queue.progress().lastAdmittedSeqId == 1);
  require(queue.progress().lastPresentOrdinal == 1);
  auto producer = std::async(
      std::launch::async, [&] { return queue.enqueueTextureUpload(uploadTask(releases), true); });
  require(producer.wait_for(20ms) == std::future_status::timeout);
  DirectQueueItem item;
  require(queue.dequeueNext(item, false));
  require(producer.get());  // Space frees at dequeue, NOT at GPU completion.
  require(queue.markItemEncoded(1));
  require(queue.dequeueNext(item, false));
  require(item.fifoOrdinal == 2);
  require(queue.markItemEncoded(2));
  require(!queue.enqueueWireChunk(chunk(pool, releases, false, 9), true));
  auto before = queue.progress();
  queue.requestShutdown();
  require(!queue.enqueueWireChunk(chunk(pool, releases, true), true));
  require(!queue.enqueueTextureUpload(uploadTask(releases), true));
  auto after = queue.progress();
  require(before.lastAdmittedSeqId == after.lastAdmittedSeqId);
  require(before.lastAdmittedOrdinal == after.lastAdmittedOrdinal);

  // Byte cap back-pressure independently of item cap.
  DirectEncodeQueue bytes(4, 8);
  require(bytes.enqueueWireChunk(chunk(pool, releases), false));
  require(!bytes.enqueueTextureUpload(uploadTask(releases), false));
  require(bytes.progress().lastAdmittedOrdinal == 1);
}
void terminalBroadcast(bool failStop) {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue full(1, 8), empty;
  require(full.enqueueWireChunk(chunk(pool, releases), false));
  auto producer = std::async(
      std::launch::async, [&] { return full.enqueueWireChunk(chunk(pool, releases, true), true); });
  auto drain = std::async(std::launch::async, [&] { return full.waitDrained(); });
  auto consumer = std::async(std::launch::async, [&] {
    DirectQueueItem item;
    return empty.dequeueNext(item, true);
  });
  require(producer.wait_for(20ms) == std::future_status::timeout);
  require(drain.wait_for(20ms) == std::future_status::timeout);
  require(consumer.wait_for(20ms) == std::future_status::timeout);
  if (failStop) {
    full.enterFailStop();
    empty.enterFailStop();
  } else {
    full.requestShutdown();
    empty.requestShutdown();
  }
  require(!producer.get() && !drain.get() && !consumer.get());
  require(releases == 1);
  require(!full.enqueueWireChunk(chunk(pool, releases, true), false));
  const auto progress = full.progress();
  require(progress.lastAdmittedOrdinal == 1 && progress.lastAdmittedSeqId == 1);
  require(progress.lastPresentOrdinal == 0);
  DirectQueueItem item;
  require(!full.dequeueNext(item, false));
}
void validationAndLateCompletion() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue;
  require(!queue.enqueueWireChunk(ValidatedWireChunk{}, false));
  require(releases == 0);
  require(queue.progress().lastAdmittedOrdinal == 0);
  require(queue.enqueueWireChunk(chunk(pool, releases), false));
  DirectQueueItem item;
  require(queue.dequeueNext(item, false));
  auto completion = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
  require(completion && queue.markItemEncoded(1));
  require(queue.advanceWaterlineAndRetire(1, 0));
  require(releases == 0);
  // A fast tail callback can beat the Encode ownership handoff.
  require(queue.recordPendingCompletion(std::move(*completion)));
  require(releases == 1 && queue.progress().pendingCompletions == 0);
}
void completionRetirement() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue;
  for (unsigned i = 0; i != 3; ++i)
    require(queue.enqueueWireChunk(chunk(pool, releases, i == 0), false));
  for (unsigned i = 1; i <= 3; ++i) {
    DirectQueueItem item;
    require(queue.dequeueNext(item, false));
    auto completion = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
    require(completion);
    if (i == 3) completion->terminalFailure = true;
    require(queue.recordPendingCompletion(std::move(*completion)));
    if (i < 3) require(queue.markItemEncoded(i));
  }
  require(pool.inUseCount() == 0 && releases == 0);
  require(!queue.advanceWaterlineAndRetire(4, 0));
  require(!queue.advanceWaterlineAndRetire(1, 2));
  require(queue.advanceWaterlineAndRetire(1, 1));
  require(releases == 1);
  require(!queue.advanceWaterlineAndRetire(0, 0));
  require(!queue.advanceWaterlineAndRetire(2, 0));  // Present watermark cannot regress.
  require(queue.advanceWaterlineAndRetire(2, 1));
  require(releases == 2 && queue.progress().pendingCompletions == 1);
  require(!queue.advanceWaterlineAndRetire(3, 1));  // Failed tail is never success.
  require(queue.advanceWaterlineAndRetire(2, 1));
  require(releases == 2);  // terminalFailure alone does not permit release.
  require(queue.markFailedPrefixDrained(3));
  require(queue.advanceWaterlineAndRetire(2, 1));
  require(releases == 3 && queue.progress().pendingCompletions == 0);
  require(!queue.advanceWaterlineAndRetire(3, 1));  // Remember failed tail after retirement.
  require(queue.progress().completedSeqId == 2);
  require(!queue.waitDrained());
}
void perSeqFlushAndCommit() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue;
  DirectQueueItem item;

  // Already-committed or completed seq flush requests do not wake deferred wait.
  queue.markSeqCommitted(2);
  queue.requestFlushThroughSeq(1);
  queue.requestFlushThroughSeq(2);
  require(!queue.isFlushRequestedForSeq(3));
  require(queue.dequeueNextWireChunkForDeferred(item, 1ms, 2) == DequeueStatus::Timeout);

  // Target seq ahead of committed boundary wakes deferred wait once lastDeferredSeq covers it.
  queue.requestFlushThroughSeq(4);
  require(!queue.isFlushRequestedForSeq(3));
  require(queue.isFlushRequestedForSeq(4));
  require(queue.isFlushRequestedForSeq(5));
  require(queue.dequeueNextWireChunkForDeferred(item, 1s, 4) == DequeueStatus::FlushRequested);

  // When a target chunk is queued ahead of lastDeferredSeq, Item dequeues first.
  require(queue.enqueueWireChunk(chunk(pool, releases), false));  // seq=1
  require(queue.enqueueWireChunk(chunk(pool, releases), false));  // seq=2
  DirectEncodeQueue seqQueue;
  require(seqQueue.enqueueWireChunk(chunk(pool, releases), false));  // seq=1
  require(seqQueue.enqueueWireChunk(chunk(pool, releases), false));  // seq=2
  require(seqQueue.dequeueNext(item, false));
  require(seqQueue.markItemEncoded(1));
  seqQueue.requestFlushThroughSeq(2);
  require(seqQueue.dequeueNextWireChunkForDeferred(item, 1ms, 1) == DequeueStatus::Item);
  require(std::get<ValidatedWireChunk>(item.payload).chunkSeqId == 2);
  require(seqQueue.markItemEncoded(2));
  seqQueue.markSeqCommitted(2);
  require(!seqQueue.isFlushRequestedForSeq(3));
  require(seqQueue.dequeueNextWireChunkForDeferred(item, 1ms, 2) == DequeueStatus::Timeout);

  // Lock-free query fast-progress & idempotent flush request checks.
  DirectEncodeQueue fastQueue;
  auto fast0 = fastQueue.queryProgressFast();
  require(fast0.lastAdmittedSeqId == 0 && fast0.completedSeqId == 0 && !fast0.failStop);
  require(fastQueue.lastAdmittedSeqFast() == 0);
  require(fastQueue.enqueueWireChunk(chunk(pool, releases), false));  // seq=1
  require(fastQueue.enqueueWireChunk(chunk(pool, releases), false));  // seq=2
  require(fastQueue.lastAdmittedSeqFast() == 2);
  auto fast1 = fastQueue.queryProgressFast();
  require(fast1.lastAdmittedSeqId == 2 && fast1.completedSeqId == 0 && !fast1.failStop);
  fastQueue.requestFlushThroughSeq(2);
  fastQueue.requestFlushThroughSeq(1);
  fastQueue.requestFlushThroughSeq(2);
  require(fastQueue.isFlushRequestedForSeq(2));
  require(fastQueue.dequeueNext(item, false));
  require(fastQueue.markItemEncoded(1));
  require(fastQueue.dequeueNext(item, false));
  require(fastQueue.markItemEncoded(2));
  fastQueue.markSeqCommitted(2);
  require(!fastQueue.isFlushRequestedForSeq(3));
  require(fastQueue.advanceWaterlineAndRetire(2, 0));
  auto fast2 = fastQueue.queryProgressFast();
  require(fast2.completedSeqId == 2);

  // Shared progress table mirrors lastAdmittedOrdinal, encodedOrdinal, completedSeqId,
  // deviceEpoch, failStopOrLost, and lock-free isStoppedOrFailStoppedFast().
  DirectEncodeQueue sharedQueue;
  auto shared = std::make_shared<D9CSharedQueueProgress>();
  sharedQueue.setSharedProgress(shared.get(), shared);
  require(!sharedQueue.isStoppedOrFailStoppedFast());
  require(shared->deviceEpoch == 0 && shared->failStopOrLost == 0);
  std::uint64_t fifoOrd = 0;
  require(sharedQueue.enqueueWireChunk(chunk(pool, releases), false, nullptr, &fifoOrd));
  require(fifoOrd == 1 && shared->lastAdmittedOrdinal == 1);
  require(sharedQueue.lastAdmittedOrdinalFast() == 1);
  require(sharedQueue.dequeueNext(item, false));
  require(sharedQueue.markItemEncoded(fifoOrd));
  require(shared->encodedOrdinal == 1 && sharedQueue.encodedOrdinalFast() == 1);
  require(sharedQueue.advanceWaterlineAndRetire(1, 0));
  require(shared->completedSeqId == 1);
  sharedQueue.bumpSharedProgressEpoch();
  require(shared->deviceEpoch == 1 && sharedQueue.sharedProgressEpochFast() == 1);
  sharedQueue.enterFailStop();
  require(sharedQueue.isStoppedOrFailStoppedFast());
  require(shared->failStopOrLost == 1);
}
void resetAfterFailStopWithPriorWork() {
  // C1 regression: after prior = {0, 1, 31, 32, 33}, fail-stop + recovery must
  // align spscHead_/spscTail_/slot seq with lastOrd and clear executingOrdinal.
  for (const std::uint64_t prior : {0ull, 1ull, 31ull, 32ull, 33ull}) {
    DirectWireSlabPool pool;
    std::atomic<unsigned> releases{0};
    DirectEncodeQueue queue;
    DirectQueueItem item;
    for (std::uint64_t i = 1u; i <= prior; ++i) {
      require(queue.enqueueWireChunk(chunk(pool, releases), false));
      require(queue.dequeueNext(item, false));
      require(queue.markItemEncoded(i));
      require(queue.advanceWaterlineAndRetire(i, 0));
    }
    queue.enterFailStop();
    require(queue.resetAfterFailStop());
    std::uint64_t fifoOrd = 0;
    require(queue.enqueueWireChunk(chunk(pool, releases), false, nullptr, &fifoOrd));
    require(fifoOrd == prior + 1u);
    require(queue.progress().queuedItems == 1u);
    require(queue.dequeueNext(item, false));
    require(queue.progress().queuedItems == 0u);
    require(queue.markItemEncoded(fifoOrd));
    require(queue.advanceWaterlineAndRetire(fifoOrd, prior));
    require(queue.waitDrained());
    require(queue.progress().encodedOrdinal == prior + 1u);
  }

  // C10/C14/C16: post-fail-stop recovery keeps present ordinals monotonic and
  // allows subsequent present chunks to admit, encode, and retire cleanly.
  {
    DirectWireSlabPool pool;
    std::atomic<unsigned> releases{0};
    DirectEncodeQueue queue;
    DirectQueueItem item;
    require(queue.enqueueWireChunk(chunk(pool, releases, /*present=*/true), false));
    require(queue.progress().lastPresentOrdinal == 1u);
    queue.enterFailStop();
    require(queue.isStoppedOrFailStoppedFast());
    require(queue.resetAfterFailStop());
    require(!queue.isStoppedOrFailStoppedFast());
    queue.publishCompletedPresentOrdinal(1u);
    queue.advancePresentOrdinalFloor(5u);
    require(queue.progress().lastPresentOrdinal == 5u);
    std::uint64_t fifoOrd = 0u;
    require(
        queue.enqueueWireChunk(chunk(pool, releases, /*present=*/true), false, nullptr, &fifoOrd));
    require(queue.progress().lastPresentOrdinal == 6u);
    require(queue.dequeueNext(item, false));
    require(queue.markItemEncoded(fifoOrd));
    require(queue.advanceWaterlineAndRetire(fifoOrd, fifoOrd));
    require(queue.waitDrained());
    require(queue.progress().lastPresentOrdinal == 6u);
    require(queue.completedSeqIdFast() == fifoOrd);
  }
}

void bufferUploadPreserveOnRejection() {
  dxmt9::resources::ReplayWaterlineTracker tracker;
  std::uint8_t srcBuf[16]{};
  std::uint8_t dstBuf[16]{};
  auto makeUpload = [&]() {
    DirectBufferUploadTask task;
    task.ringData = srcBuf;
    task.ringCapacity = sizeof(srcBuf);
    DirectBufferUploadCopy copy{};
    copy.srcOffset = 4u;
    copy.size = 8u;
    copy.dst = dstBuf;
    task.copies.push_back(copy);
    task.totalBytes = 8u;
    task.replayToken = dxmt9::resources::ReplayTokenGuard(&tracker, tracker.beginToken());
    return task;
  };

  // Non-blocking rejection when queue is full preserves copies and replayToken.
  {
    DirectEncodeQueue fullQueue(1u, 64u);
    DirectWireSlabPool pool;
    std::atomic<unsigned> releases{0};
    require(fullQueue.enqueueWireChunk(chunk(pool, releases), false));
    DirectBufferUploadTask task = makeUpload();
    const auto tok = task.replayToken.token();
    require(!fullQueue.enqueueBufferUploadPreserve(task, false));
    require(task.copies.size() == 1u);
    require(task.copies[0].srcOffset == 4u && task.copies[0].size == 8u &&
            task.copies[0].dst == dstBuf);
    require(static_cast<bool>(task.replayToken) && task.replayToken.token() == tok);
    DirectQueueItem item;
    require(fullQueue.dequeueNext(item, false));
    require(fullQueue.markItemEncoded(item.fifoOrdinal));
    require(fullQueue.advanceWaterlineAndRetire(item.fifoOrdinal, 0u));
    require(fullQueue.waitDrained());
  }

  // Rejection after stop/fail-stop also preserves copies and replayToken.
  {
    DirectEncodeQueue stoppedQueue;
    stoppedQueue.enterFailStop();
    DirectBufferUploadTask task = makeUpload();
    const auto tok = task.replayToken.token();
    require(!stoppedQueue.enqueueBufferUploadPreserve(task, false));
    require(task.copies.size() == 1u);
    require(task.copies[0].srcOffset == 4u && task.copies[0].size == 8u &&
            task.copies[0].dst == dstBuf);
    require(static_cast<bool>(task.replayToken) && task.replayToken.token() == tok);
  }
}

void exactPerSlotSharedFlushAck() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue;
  D9CSharedCommandRingHeader hdr{};
  hdr.producerSeq = 11u;
  hdr.consumerSeq = 9u;
  hdr.requestedFlushProducerSeq = 0u;
  auto noopIngest = [](void*) noexcept -> bool { return false; };
  queue.setSharedCommandIngestCallback(noopIngest, &hdr, &hdr);
  std::uint64_t seqA = 0u;
  std::uint64_t seqB = 0u;
  require(queue.enqueueWireChunk(chunk(pool, releases), false, nullptr, nullptr, &seqA));
  queue.recordSharedSlotChunkSeq(10u, seqA);
  hdr.consumerSeq = 10u;
  require(queue.enqueueWireChunk(chunk(pool, releases), false, nullptr, nullptr, &seqB));
  queue.recordSharedSlotChunkSeq(11u, seqB);
  hdr.consumerSeq = 11u;
  // Recording slot mappings must not advance acked flush during adopt.
  require(queue.acknowledgedSharedFlushSeqFast() == 0u);
  // Late reqFlush = 10 arriving after both slots 10 and 11 were ingested still
  // resolves strictly to seqA rather than lastAdmittedSeq (seqB).
  hdr.requestedFlushProducerSeq = 10u;
  require(queue.acknowledgedSharedFlushSeqFast() == 0u);
  queue.syncSharedFlushRequestNow();
  require(queue.acknowledgedSharedFlushSeqFast() == 10u);
  require(queue.isFlushRequestedForSeq(seqA));
  // After committing chunk A (exact flush target), chunk B stays deferrable.
  queue.markSeqCommitted(seqA);
  require(!queue.isFlushRequestedForSeq(seqB));
  // Repeated sync poll must not bump flushThroughSeq past seqB because reqFlush(10) <= acked(10).
  queue.syncSharedFlushRequestNow();
  require(!queue.isFlushRequestedForSeq(seqB));
  DirectQueueItem item;
  require(queue.dequeueNext(item, false));
  require(queue.markItemEncoded(item.fifoOrdinal));
  require(queue.dequeueNext(item, false));
  require(queue.markItemEncoded(item.fifoOrdinal));
  require(queue.advanceWaterlineAndRetire(seqB, 0u));
  queue.clearSharedCommandIngestCallback();
}

void adaptiveSpinBackoffWiring() {
  for (const bool deferredMode : {false, true}) {
    DirectWireSlabPool pool;
    std::atomic<unsigned> releases{0};
    DirectEncodeQueue queue;
    D9CSharedCommandRingHeader hdr{};
    hdr.slotCount = 4u;
    hdr.slotCapacity = 64u;
    struct IngestCtx {
      DirectEncodeQueue* q;
      D9CSharedCommandRingHeader* hdr;
      DirectWireSlabPool* pool;
      std::atomic<unsigned>* releases;
    } ctx{&queue, &hdr, &pool, &releases};
    auto ingestFn = [](void* raw) noexcept -> bool {
      auto* c = static_cast<IngestCtx*>(raw);
      const auto prod = __atomic_load_n(&c->hdr->producerSeq, __ATOMIC_ACQUIRE);
      const auto cons = __atomic_load_n(&c->hdr->consumerSeq, __ATOMIC_ACQUIRE);
      if (cons >= prod) return false;
      __atomic_store_n(&c->hdr->consumerSeq, cons + 1u, __ATOMIC_RELEASE);
      auto wire = chunk(*c->pool, *c->releases);
      return c->q->enqueueWireChunk(std::move(wire), false);
    };
    queue.setSharedCommandIngestCallback(ingestFn, &ctx, &hdr);

    // Sparse arrivals force a spin miss + CV park before each chunk arrives:
    // streak must climb 1 -> 2 -> 3 -> 4 -> 4 across both dequeue paths.
    std::uint64_t nextProd = 0u;
    for (const std::uint32_t expected : {1u, 2u, 3u, 4u, 4u}) {
      auto fut = std::async(std::launch::async, [&] {
        DirectQueueItem item;
        if (deferredMode) {
          require(queue.dequeueNextWireChunkForDeferred(item, 500ms) == DequeueStatus::Item);
        } else {
          require(queue.dequeueNext(item, true));
        }
        const auto streak = queue.spinMissStreakForTest();
        require(queue.markItemEncoded(item.fifoOrdinal));
        return streak;
      });
      const auto sleepDeadline = std::chrono::steady_clock::now() + 200ms;
      while (__atomic_load_n(&hdr.consumerSleeping, __ATOMIC_ACQUIRE) == 0u &&
             std::chrono::steady_clock::now() < sleepDeadline) {
        std::this_thread::sleep_for(200us);
      }
      require(__atomic_load_n(&hdr.consumerSleeping, __ATOMIC_ACQUIRE) != 0u);
      std::this_thread::sleep_for(2ms);
      __atomic_store_n(&hdr.producerSeq, ++nextProd, __ATOMIC_RELEASE);
      queue.notifyConsumer();
      require(fut.get() == expected);
    }

    // Back-to-back burst already published before dequeue resets streak to 0.
    __atomic_store_n(&hdr.producerSeq, ++nextProd, __ATOMIC_RELEASE);
    DirectQueueItem burstItem;
    if (deferredMode) {
      require(queue.dequeueNextWireChunkForDeferred(burstItem, 50ms) == DequeueStatus::Item);
    } else {
      require(queue.dequeueNext(burstItem, true));
    }
    require(queue.spinMissStreakForTest() == 0u);
    require(queue.markItemEncoded(burstItem.fifoOrdinal));
    queue.clearSharedCommandIngestCallback();
  }
}

void failStopBlocksAdvanceAndColdRetireUpdatesProducerSeq() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  D9CSharedCommandRingHeader hdr{};
  DirectEncodeQueue queue;
  queue.setSharedCommandIngestCallback([](void*) noexcept { return false; }, &hdr, &hdr);

  // Enqueue and encode chunk 1 (producerSeq=7) and chunk 2 (producerSeq=8).
  std::uint64_t seq1 = 0u, seq2 = 0u;
  auto c1 = chunk(pool, releases);
  c1.producerSeq = 7u;
  require(queue.enqueueWireChunk(std::move(c1), false, nullptr, nullptr, &seq1));
  auto c2 = chunk(pool, releases);
  c2.producerSeq = 8u;
  require(queue.enqueueWireChunk(std::move(c2), false, nullptr, nullptr, &seq2));

  DirectQueueItem item;
  require(queue.dequeueNext(item, false));
  auto comp1 = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
  require(comp1.has_value());
  require(queue.markItemEncoded(item.fifoOrdinal));

  require(queue.dequeueNext(item, false));
  auto comp2 = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
  require(comp2.has_value());
  require(queue.markItemEncoded(item.fifoOrdinal));

  // Advance waterline to seq1, then enter fail-stop: advancing to seq2 must fail
  // while same-waterline retireFailed drain succeeds.
  require(queue.recordPendingCompletion(std::move(*comp1)));
  require(queue.advanceWaterlineAndRetire(seq1, 0u));
  require(__atomic_load_n(&hdr.completedProducerSeq, __ATOMIC_ACQUIRE) == 7u);

  // Late cold-path completion with seq <= completed must update completedProducerSeq.
  auto c0 = chunk(pool, releases);
  c0.producerSeq = 9u;
  require(queue.enqueueWireChunk(std::move(c0), false));
  require(queue.dequeueNext(item, false));
  auto compLate = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
  require(compLate.has_value());
  require(queue.markItemEncoded(item.fifoOrdinal));
  // Push a terminal record first so coldPendingActiveAtomic_ > 0 routes into cold path.
  comp2->terminalFailure = true;
  require(queue.recordPendingCompletion(std::move(*comp2)));
  compLate->chunkSeqId = seq1;
  compLate->producerSeq = 9u;
  require(queue.recordPendingCompletion(std::move(*compLate)));
  require(__atomic_load_n(&hdr.completedProducerSeq, __ATOMIC_ACQUIRE) == 9u);

  // Fail-stop rejects advancing past seq1, but allows same-waterline drain.
  require(!queue.advanceWaterlineAndRetire(seq2, 0u));
  require(queue.completedSeqIdFast() == seq1);
  queue.markFailedPrefixDrainedFrom(seq2);
  require(queue.advanceWaterlineAndRetire(seq1, 0u));
  queue.clearSharedCommandIngestCallback();
}

void enterFailStopWithoutFailedSeqBlocksAdvanceAndAtomicWaterline() {
  std::atomic<unsigned> releases{0};
  {
    DirectWireSlabPool pool1;
    DirectEncodeQueue queue;
    std::uint64_t seq1 = 0u, seq2 = 0u;
    require(queue.enqueueWireChunk(chunk(pool1, releases), false, nullptr, nullptr, &seq1));
    require(queue.enqueueWireChunk(chunk(pool1, releases), false, nullptr, nullptr, &seq2));

    DirectQueueItem item;
    require(queue.dequeueNext(item, false));
    auto comp1 = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
    require(comp1.has_value());
    require(queue.markItemEncoded(item.fifoOrdinal));
    require(queue.dequeueNext(item, false));
    auto comp2 = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
    require(comp2.has_value());
    require(queue.markItemEncoded(item.fifoOrdinal));

    require(queue.recordPendingCompletion(std::move(*comp1)));
    require(queue.advanceWaterlineAndRetire(seq1, 0u));
    require(queue.completedSeqIdFast() == seq1);

    // Enter fail-stop with failedSeqId == 0: advancing past seq1 must fail,
    // while same-waterline drain still succeeds.
    queue.enterFailStop();
    require(!queue.advanceWaterlineAndRetire(seq2, 0u));
    require(queue.completedSeqIdFast() == seq1);
    require(queue.advanceWaterlineAndRetire(seq1, 0u));
    // Retire comp2 cleanly before resetAfterFailStop and pool1 teardown.
    require(queue.recordPendingCompletion(std::move(*comp2)));
    queue.markFailedPrefixDrainedFrom(seq2);
    require(queue.advanceWaterlineAndRetire(seq1, 0u));
    require(queue.progress().pendingCompletions == 0u);
    require(queue.resetAfterFailStop());
  }
  {
    DirectWireSlabPool pool2;
    DirectEncodeQueue queue;
    std::uint64_t seq1 = 0u, seq2 = 0u, seq3 = 0u;
    require(queue.enqueueWireChunk(chunk(pool2, releases, true), false, nullptr, nullptr, &seq1));
    require(queue.enqueueWireChunk(chunk(pool2, releases, true), false, nullptr, nullptr, &seq2));
    require(queue.enqueueWireChunk(chunk(pool2, releases, true), false, nullptr, nullptr, &seq3));

    DirectQueueItem item;
    require(queue.dequeueNext(item, false));
    auto comp1 = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
    require(comp1.has_value());
    require(queue.markItemEncoded(item.fifoOrdinal));
    require(queue.dequeueNext(item, false));
    auto comp2 = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
    require(comp2.has_value());
    require(queue.markItemEncoded(item.fifoOrdinal));
    require(queue.dequeueNext(item, false));
    auto comp3 = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
    require(comp3.has_value());
    require(queue.markItemEncoded(item.fifoOrdinal));

    require(queue.recordPendingCompletion(std::move(*comp1)));
    comp2->terminalFailure = true;
    require(queue.recordPendingCompletion(std::move(*comp2)));

    // Atomic rejection: completedSeqId == seq2 >= failedSeqId must not
    // partially advance completedSeqIdFast() or presentCompletedSeqIdFast().
    require(!queue.advanceWaterlineAndRetire(seq2, seq1));
    require(queue.completedSeqIdFast() == 0u);
    require(queue.presentCompletedSeqIdFast() == 0u);
    require(!queue.advanceWaterlineAndRetire(seq2, seq2));
    require(queue.completedSeqIdFast() == 0u);
    require(queue.presentCompletedSeqIdFast() == 0u);

    // Prefix retirement strictly below failedSeqId (seq1 < seq2) still succeeds.
    require(queue.advanceWaterlineAndRetire(seq1, seq1));
    require(queue.completedSeqIdFast() == seq1);
    require(queue.presentCompletedSeqIdFast() == seq1);

    // Drain remaining completion records before resetAfterFailStop and pool2 teardown.
    require(queue.recordPendingCompletion(std::move(*comp3)));
    queue.markFailedPrefixDrainedFrom(seq2);
    require(queue.advanceWaterlineAndRetire(seq1, seq1));
    require(queue.progress().pendingCompletions == 0u);
    require(queue.resetAfterFailStop());
  }
  require(releases.load() == 5u);
}
}  // namespace

int main() {
  static_assert(!std::is_copy_constructible_v<DirectBufferPatchTask>);
  static_assert(!std::is_copy_constructible_v<DirectQueueItem>);
  static_assert(std::is_nothrow_move_constructible_v<DirectQueueItem>);
  admissionAndPresentOrdinals();
  bufferUploadPreserveOnRejection();
  deferredDequeue();
  fifoAndDrain();
  backPressureAndRollback();
  terminalBroadcast(false);
  terminalBroadcast(true);
  completionRetirement();
  validationAndLateCompletion();
  perSeqFlushAndCommit();
  exactPerSlotSharedFlushAck();
  adaptiveSpinBackoffWiring();
  resetAfterFailStopWithPriorWork();
  failStopBlocksAdvanceAndColdRetireUpdatesProducerSeq();
  enterFailStopWithoutFailedSeqBlocksAdvanceAndAtomicWaterline();
  std::cout << "direct wire queue: FIFO, rollback, back-pressure, drain and retirement passed\n";
}
