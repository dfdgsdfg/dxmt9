#include "../../../src/dxmt9/dxmt9_direct_encode_queue.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <future>
#include <iostream>
#include <type_traits>

using namespace dxmt9::direct_wire;
using namespace std::chrono_literals;

namespace {
void release(void* ctx) noexcept {
  ++*static_cast<std::atomic<unsigned>*>(ctx);
}
bool apply(void* ctx, const DirectManagedMutationTask& task) noexcept {
  *static_cast<std::byte*>(ctx) = task.stagedBytes[0];
  return true;
}
DirectManagedMutationTask mutation(std::atomic<unsigned>& releases,
                                   std::byte* destination = nullptr) {
  DirectManagedMutationTask task;
  task.stagedBytes = {std::byte{42}};
  task.size = 1;
  task.applyFn = apply;
  task.applyCtx = destination;
  task.residencyLease = DirectWireOwner(&releases, release);
  return task;
}
ValidatedWireChunk chunk(DirectWireSlabPool& pool, std::atomic<unsigned>& releases,
                         bool present = false, std::size_t bytes = 8) {
  ValidatedWireChunk result;
  result.slab = std::move(*pool.tryAcquire(bytes));
  result.hasPresent = present;
  DirectWireHandleRef handle;
  handle.retainedOwner = DirectWireOwner(&releases, release);
  result.handles.push_back(std::move(handle));
  return result;
}
void admissionAndPresentOrdinals() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue(1, 8);
  assert(queue.maxBytes() == 8);
  assert(!queue.waitAdmission(0) && !queue.waitAdmission(9));
  DirectEncodeQueue empty(0, 8);
  assert(!empty.waitAdmission(1));
  for (std::uint64_t i = 0; i < 3; ++i) {
    std::uint64_t ordinal = 99;
    assert(queue.enqueueWireChunk(chunk(pool, releases, i != 0), false, &ordinal));
    assert(ordinal == i);
    auto waiter = std::async(std::launch::async, [&] { return queue.waitAdmission(8); });
    assert(waiter.wait_for(20ms) == std::future_status::timeout);
    DirectQueueItem item;
    assert(queue.dequeueNext(item, false));
    assert(waiter.get());
    assert(queue.markItemEncoded(i + 1));
  }
  for (bool fail : {false, true}) {
    DirectEncodeQueue terminal(1, 8);
    assert(terminal.enqueueWireChunk(chunk(pool, releases), false));
    auto waiter = std::async(std::launch::async, [&] { return terminal.waitAdmission(8); });
    assert(waiter.wait_for(20ms) == std::future_status::timeout);
    if (fail)
      terminal.enterFailStop();
    else
      terminal.requestShutdown();
    assert(waiter.wait_for(200ms) == std::future_status::ready && !waiter.get());
    assert(terminal.isStoppedOrFailStopped());
  }
}
void deferredDequeue() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue;
  DirectQueueItem item;
  assert(queue.dequeueNextWireChunkForDeferred(item, 1ms) == DequeueStatus::Timeout);
  auto waiter = std::async(std::launch::async,
                           [&] { return queue.dequeueNextWireChunkForDeferred(item, 1s); });
  assert(waiter.wait_for(20ms) == std::future_status::timeout);
  queue.requestFlush();
  assert(waiter.wait_for(200ms) == std::future_status::ready);
  assert(waiter.get() == DequeueStatus::FlushRequested);
  assert(!queue.isFlushRequested());
  assert(queue.enqueueWireChunk(chunk(pool, releases), false));
  queue.requestFlush();
  assert(queue.dequeueNextWireChunkForDeferred(item, 1ms) == DequeueStatus::Item);
  assert(!queue.isFlushRequested());
  assert(item.fifoOrdinal == 1 && queue.progress().queuedBytes == 0);
  assert(queue.markItemEncoded(1));
  assert(queue.enqueueManagedMutation(mutation(releases), false));
  assert(queue.dequeueNextWireChunkForDeferred(item, 1ms) == DequeueStatus::FlushRequested);
  assert(queue.progress().queuedItems == 1 && queue.progress().encodedOrdinal == 1);
  queue.requestFlush();
  assert(queue.dequeueNext(item, false));
  assert(!queue.isFlushRequested());
  assert(item.fifoOrdinal == 2 && queue.markItemEncoded(2));
  for (bool fail : {false, true}) {
    DirectEncodeQueue terminal;
    auto stopped = std::async(std::launch::async, [&] {
      DirectQueueItem next;
      return terminal.dequeueNextWireChunkForDeferred(next, 1s);
    });
    assert(stopped.wait_for(20ms) == std::future_status::timeout);
    if (fail)
      terminal.enterFailStop();
    else
      terminal.requestShutdown();
    assert(stopped.wait_for(200ms) == std::future_status::ready);
    assert(stopped.get() == DequeueStatus::Stopped);
  }
}
void fifoAndDrain() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue;
  std::byte backing{};
  assert(queue.enqueueManagedMutation(mutation(releases, &backing), false));
  assert(queue.enqueueWireChunk(chunk(pool, releases, true), false));
  assert(queue.enqueueManagedMutation(mutation(releases, &backing), false));
  assert(queue.enqueueWireChunk(chunk(pool, releases), false));
  auto drain = std::async(std::launch::async, [&] { return queue.waitDrained(); });
  auto fence = std::async(std::launch::async, [&] { return queue.waitOrdinalEncoded(2); });
  assert(drain.wait_for(20ms) == std::future_status::timeout);
  DirectQueueItem item;
  for (std::uint64_t ordinal = 1; ordinal <= 4; ++ordinal) {
    assert(queue.dequeueNext(item, false));
    assert(item.fifoOrdinal == ordinal);
    DirectQueueItem forbidden;
    assert(!queue.dequeueNext(forbidden, false));  // Only one outstanding consumer item.
    assert(!queue.markItemEncoded(ordinal + 1));
    if (auto* task = std::get_if<DirectManagedMutationTask>(&item.payload)) {
      assert(task->applyFn(task->applyCtx, *task));
    } else {
      const auto& wire = std::get<ValidatedWireChunk>(item.payload);
      assert(backing == std::byte{42});  // MutationBeforeDraw.
      assert(wire.chunkSeqId == ordinal / 2);
      assert(wire.presentOrdinal == (ordinal == 2 ? 1 : 0));
    }
    assert(drain.wait_for(10ms) == std::future_status::timeout);
    if (ordinal <= 2) assert(fence.wait_for(10ms) == std::future_status::timeout);
    assert(queue.markItemEncoded(ordinal));
    if (ordinal == 2) assert(fence.get());
  }
  assert(drain.get());
  assert(!queue.waitOrdinalEncoded(5));
  assert(queue.waitOrdinalEncoded(4));
  assert(queue.progress().lastAdmittedSeqId == 2);
}
void backPressureAndRollback() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue(1, 8);
  assert(queue.enqueueWireChunk(chunk(pool, releases, true), false));
  assert(!queue.enqueueWireChunk(chunk(pool, releases, true), false));
  assert(releases == 1 && pool.inUseCount() == 1);
  assert(queue.progress().lastAdmittedSeqId == 1);
  assert(queue.progress().lastPresentOrdinal == 1);
  auto producer = std::async(
      std::launch::async, [&] { return queue.enqueueManagedMutation(mutation(releases), true); });
  assert(producer.wait_for(20ms) == std::future_status::timeout);
  DirectQueueItem item;
  assert(queue.dequeueNext(item, false));
  assert(producer.get());  // Space frees at dequeue, NOT at GPU completion.
  assert(queue.markItemEncoded(1));
  assert(queue.dequeueNext(item, false));
  assert(item.fifoOrdinal == 2);
  assert(queue.markItemEncoded(2));
  assert(!queue.enqueueWireChunk(chunk(pool, releases, false, 9), true));
  auto before = queue.progress();
  queue.requestShutdown();
  assert(!queue.enqueueWireChunk(chunk(pool, releases, true), true));
  assert(!queue.enqueueManagedMutation(mutation(releases), true));
  auto after = queue.progress();
  assert(before.lastAdmittedSeqId == after.lastAdmittedSeqId);
  assert(before.lastAdmittedOrdinal == after.lastAdmittedOrdinal);

  // Byte cap back-pressure independently of item cap.
  DirectEncodeQueue bytes(4, 8);
  assert(bytes.enqueueWireChunk(chunk(pool, releases), false));
  assert(!bytes.enqueueManagedMutation(mutation(releases), false));
  assert(bytes.progress().lastAdmittedOrdinal == 1);
}
void terminalBroadcast(bool failStop) {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue full(1, 8), empty;
  assert(full.enqueueWireChunk(chunk(pool, releases), false));
  auto producer = std::async(
      std::launch::async, [&] { return full.enqueueWireChunk(chunk(pool, releases, true), true); });
  auto drain = std::async(std::launch::async, [&] { return full.waitDrained(); });
  auto consumer = std::async(std::launch::async, [&] {
    DirectQueueItem item;
    return empty.dequeueNext(item, true);
  });
  assert(producer.wait_for(20ms) == std::future_status::timeout);
  assert(drain.wait_for(20ms) == std::future_status::timeout);
  assert(consumer.wait_for(20ms) == std::future_status::timeout);
  if (failStop) {
    full.enterFailStop();
    empty.enterFailStop();
  } else {
    full.requestShutdown();
    empty.requestShutdown();
  }
  assert(!producer.get() && !drain.get() && !consumer.get());
  assert(releases == 1);
  assert(!full.enqueueManagedMutation(mutation(releases), false));
  assert(!full.enqueueWireChunk(chunk(pool, releases, true), false));
  const auto progress = full.progress();
  assert(progress.lastAdmittedOrdinal == 1 && progress.lastAdmittedSeqId == 1);
  assert(progress.lastPresentOrdinal == 0);
  DirectQueueItem item;
  assert(!full.dequeueNext(item, false));
}
void validationAndLateCompletion() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue;
  assert(!queue.enqueueWireChunk(ValidatedWireChunk{}, false));
  auto invalid = mutation(releases);
  invalid.size = 2;
  assert(!queue.enqueueManagedMutation(std::move(invalid), false));
  assert(releases == 1);
  assert(queue.progress().lastAdmittedOrdinal == 0);
  assert(queue.enqueueWireChunk(chunk(pool, releases), false));
  DirectQueueItem item;
  assert(queue.dequeueNext(item, false));
  auto completion = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
  assert(completion && queue.markItemEncoded(1));
  assert(queue.advanceWaterlineAndRetire(1, 0));
  assert(releases == 1);
  // A fast tail callback can beat the Encode ownership handoff.
  assert(queue.recordPendingCompletion(std::move(*completion)));
  assert(releases == 2 && queue.progress().pendingCompletions == 0);
}
void completionRetirement() {
  DirectWireSlabPool pool;
  std::atomic<unsigned> releases{0};
  DirectEncodeQueue queue;
  for (unsigned i = 0; i != 3; ++i)
    assert(queue.enqueueWireChunk(chunk(pool, releases, i == 0), false));
  for (unsigned i = 1; i <= 3; ++i) {
    DirectQueueItem item;
    assert(queue.dequeueNext(item, false));
    auto completion = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
    assert(completion);
    if (i == 3) completion->terminalFailure = true;
    assert(queue.recordPendingCompletion(std::move(*completion)));
    if (i < 3) assert(queue.markItemEncoded(i));
  }
  assert(pool.inUseCount() == 0 && releases == 0);
  assert(!queue.advanceWaterlineAndRetire(4, 0));
  assert(!queue.advanceWaterlineAndRetire(1, 2));
  assert(queue.advanceWaterlineAndRetire(1, 1));
  assert(releases == 1);
  assert(!queue.advanceWaterlineAndRetire(0, 0));
  assert(!queue.advanceWaterlineAndRetire(2, 0));  // Present watermark cannot regress.
  assert(queue.advanceWaterlineAndRetire(2, 1));
  assert(releases == 2 && queue.progress().pendingCompletions == 1);
  assert(!queue.advanceWaterlineAndRetire(3, 1));  // Failed tail is never success.
  assert(queue.advanceWaterlineAndRetire(2, 1));
  assert(releases == 2);  // terminalFailure alone does not permit release.
  assert(queue.markFailedPrefixDrained(3));
  assert(queue.advanceWaterlineAndRetire(2, 1));
  assert(releases == 3 && queue.progress().pendingCompletions == 0);
  assert(!queue.advanceWaterlineAndRetire(3, 1));  // Remember failed tail after retirement.
  assert(queue.progress().completedSeqId == 2);
  assert(!queue.waitDrained());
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
  assert(!queue.isFlushRequestedForSeq(3));
  assert(queue.dequeueNextWireChunkForDeferred(item, 1ms, 2) == DequeueStatus::Timeout);

  // Target seq ahead of committed boundary wakes deferred wait once lastDeferredSeq covers it.
  queue.requestFlushThroughSeq(4);
  assert(!queue.isFlushRequestedForSeq(3));
  assert(queue.isFlushRequestedForSeq(4));
  assert(queue.isFlushRequestedForSeq(5));
  assert(queue.dequeueNextWireChunkForDeferred(item, 1s, 4) == DequeueStatus::FlushRequested);

  // When a target chunk is queued ahead of lastDeferredSeq, Item dequeues first.
  assert(queue.enqueueWireChunk(chunk(pool, releases), false));  // seq=1
  assert(queue.enqueueWireChunk(chunk(pool, releases), false));  // seq=2
  DirectEncodeQueue seqQueue;
  assert(seqQueue.enqueueWireChunk(chunk(pool, releases), false));  // seq=1
  assert(seqQueue.enqueueWireChunk(chunk(pool, releases), false));  // seq=2
  assert(seqQueue.dequeueNext(item, false));
  assert(seqQueue.markItemEncoded(1));
  seqQueue.requestFlushThroughSeq(2);
  assert(seqQueue.dequeueNextWireChunkForDeferred(item, 1ms, 1) == DequeueStatus::Item);
  assert(std::get<ValidatedWireChunk>(item.payload).chunkSeqId == 2);
  assert(seqQueue.markItemEncoded(2));
  seqQueue.markSeqCommitted(2);
  assert(!seqQueue.isFlushRequestedForSeq(3));
  assert(seqQueue.dequeueNextWireChunkForDeferred(item, 1ms, 2) == DequeueStatus::Timeout);

  // Lock-free query fast-progress & idempotent flush request checks.
  DirectEncodeQueue fastQueue;
  auto fast0 = fastQueue.queryProgressFast();
  assert(fast0.lastAdmittedSeqId == 0 && fast0.completedSeqId == 0 && !fast0.failStop);
  assert(fastQueue.lastAdmittedSeqFast() == 0);
  assert(fastQueue.enqueueWireChunk(chunk(pool, releases), false));  // seq=1
  assert(fastQueue.enqueueWireChunk(chunk(pool, releases), false));  // seq=2
  assert(fastQueue.lastAdmittedSeqFast() == 2);
  auto fast1 = fastQueue.queryProgressFast();
  assert(fast1.lastAdmittedSeqId == 2 && fast1.completedSeqId == 0 && !fast1.failStop);
  fastQueue.requestFlushThroughSeq(2);
  fastQueue.requestFlushThroughSeq(1);
  fastQueue.requestFlushThroughSeq(2);
  assert(fastQueue.isFlushRequestedForSeq(2));
  assert(fastQueue.dequeueNext(item, false));
  assert(fastQueue.markItemEncoded(1));
  assert(fastQueue.dequeueNext(item, false));
  assert(fastQueue.markItemEncoded(2));
  fastQueue.markSeqCommitted(2);
  assert(!fastQueue.isFlushRequestedForSeq(3));
  assert(fastQueue.advanceWaterlineAndRetire(2, 0));
  auto fast2 = fastQueue.queryProgressFast();
  assert(fast2.completedSeqId == 2);

  // Shared progress table mirrors lastAdmittedOrdinal, encodedOrdinal, completedSeqId,
  // deviceEpoch, failStopOrLost, and lock-free isStoppedOrFailStoppedFast().
  DirectEncodeQueue sharedQueue;
  auto shared = std::make_shared<D9CSharedQueueProgress>();
  sharedQueue.setSharedProgress(shared.get(), shared);
  assert(!sharedQueue.isStoppedOrFailStoppedFast());
  assert(shared->deviceEpoch == 0 && shared->failStopOrLost == 0);
  std::uint64_t fifoOrd = 0;
  assert(sharedQueue.enqueueWireChunk(chunk(pool, releases), false, nullptr, &fifoOrd));
  assert(fifoOrd == 1 && shared->lastAdmittedOrdinal == 1);
  assert(sharedQueue.lastAdmittedOrdinalFast() == 1);
  assert(sharedQueue.dequeueNext(item, false));
  assert(sharedQueue.markItemEncoded(fifoOrd));
  assert(shared->encodedOrdinal == 1 && sharedQueue.encodedOrdinalFast() == 1);
  assert(sharedQueue.advanceWaterlineAndRetire(1, 0));
  assert(shared->completedSeqId == 1);
  sharedQueue.bumpSharedProgressEpoch();
  assert(shared->deviceEpoch == 1 && sharedQueue.sharedProgressEpochFast() == 1);
  sharedQueue.enterFailStop();
  assert(sharedQueue.isStoppedOrFailStoppedFast());
  assert(shared->failStopOrLost == 1);
}
}  // namespace

int main() {
  static_assert(!std::is_copy_constructible_v<DirectManagedMutationTask>);
  static_assert(!std::is_copy_constructible_v<DirectQueueItem>);
  static_assert(std::is_nothrow_move_constructible_v<DirectQueueItem>);
  admissionAndPresentOrdinals();
  deferredDequeue();
  fifoAndDrain();
  backPressureAndRollback();
  terminalBroadcast(false);
  terminalBroadcast(true);
  completionRetirement();
  validationAndLateCompletion();
  perSeqFlushAndCommit();
  std::cout << "direct wire queue: FIFO, rollback, back-pressure, drain and retirement passed\n";
}
