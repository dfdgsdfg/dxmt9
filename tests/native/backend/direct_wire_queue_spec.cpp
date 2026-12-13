#include "../../../src/dxmt9/metal/dxmt9_direct_encode_queue.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <future>
#include <iostream>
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
  require(queue.enqueueManagedMutation(mutation(releases), false));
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
  require(queue.enqueueManagedMutation(mutation(releases, &backing), false));
  require(queue.enqueueWireChunk(chunk(pool, releases, true), false));
  require(queue.enqueueManagedMutation(mutation(releases, &backing), false));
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
    if (auto* task = std::get_if<DirectManagedMutationTask>(&item.payload)) {
      require(task->applyFn(task->applyCtx, *task));
    } else {
      const auto& wire = std::get<ValidatedWireChunk>(item.payload);
      require(backing == std::byte{42});  // MutationBeforeDraw.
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
      std::launch::async, [&] { return queue.enqueueManagedMutation(mutation(releases), true); });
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
  require(!queue.enqueueManagedMutation(mutation(releases), true));
  auto after = queue.progress();
  require(before.lastAdmittedSeqId == after.lastAdmittedSeqId);
  require(before.lastAdmittedOrdinal == after.lastAdmittedOrdinal);

  // Byte cap back-pressure independently of item cap.
  DirectEncodeQueue bytes(4, 8);
  require(bytes.enqueueWireChunk(chunk(pool, releases), false));
  require(!bytes.enqueueManagedMutation(mutation(releases), false));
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
  require(!full.enqueueManagedMutation(mutation(releases), false));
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
  auto invalid = mutation(releases);
  invalid.size = 2;
  require(!queue.enqueueManagedMutation(std::move(invalid), false));
  require(releases == 1);
  require(queue.progress().lastAdmittedOrdinal == 0);
  require(queue.enqueueWireChunk(chunk(pool, releases), false));
  DirectQueueItem item;
  require(queue.dequeueNext(item, false));
  auto completion = std::get<ValidatedWireChunk>(item.payload).splitForCompletion();
  require(completion && queue.markItemEncoded(1));
  require(queue.advanceWaterlineAndRetire(1, 0));
  require(releases == 1);
  // A fast tail callback can beat the Encode ownership handoff.
  require(queue.recordPendingCompletion(std::move(*completion)));
  require(releases == 2 && queue.progress().pendingCompletions == 0);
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
