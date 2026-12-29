#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "dxmt9/device_c.h"

#include <chrono>
#include <future>
#include <cstdlib>
#include <iostream>
#include <type_traits>
#include <utility>

namespace dw = dxmt9::direct_wire;
namespace {
unsigned checks = 0;
void check(bool value, const char* message) {
  ++checks;
  if (!value) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}
void released(void* counter) noexcept {
  ++*static_cast<unsigned*>(counter);
}

void slabWaits() {
  using namespace std::chrono_literals;
  dw::DirectWireSlabPool pool(1), empty(0);
  check(pool.slotCount() == 1 && empty.slotCount() == 0, "fixed slot counts");
  dw::DirectWireSlab slab, rejected;
  check(pool.tryAcquire(0, rejected) == dw::SlabAcquireStatus::InvalidSize,
        "detailed invalid size");
  check(pool.tryAcquire(8, slab) == dw::SlabAcquireStatus::Acquired, "detailed acquire");
  check(pool.tryAcquire(8, rejected) == dw::SlabAcquireStatus::Exhausted,
        "exhaustion distinct from allocation failure");
  check(!pool.waitForFreeSlot(10ms), "full pool times out");
  auto waiter = std::async(std::launch::async, [&] { return pool.waitForFreeSlot(2s); });
  check(waiter.wait_for(20ms) == std::future_status::timeout, "wait parks while full");
  check(slab.finishDecode() && pool.release(std::move(slab)), "release wakes waiter");
  check(waiter.wait_for(200ms) == std::future_status::ready && waiter.get(),
        "free slot wakes promptly");
  check(pool.waitForFreeSlot(0ms) && !empty.waitForFreeSlot(0ms), "immediate predicate");
}

void slabs() {
  dw::DirectWireSlabPool pool(2), wrongPool(1);
  check(pool.freeCount() == 2 && pool.inUseCount() == 0, "bounded initially empty pool");
  check(!pool.tryAcquire(0) && !pool.tryAcquire(D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES + 1ull),
        "invalid size rejected before allocation");
  check(pool.allocationCount() == 0, "invalid requests have no effects");
  auto a = pool.tryAcquire(128), b = pool.tryAcquire(256);
  check(a && b && a->size() == 128 && a->capacity() >= 128 && a->data(), "acquire storage");
  check(a->slabId() != b->slabId(), "unique live identities");
  check(pool.inUseCount() == 2 && pool.freeCount() == 0 && !pool.tryAcquire(1), "exhaustion");
  a->data()[0] = std::byte{42};
  check(!pool.release(std::move(*a)), "decode not finished rejects release");
  check(a->beginRead() && !a->beginRead(), "single active reader");
  check(!a->finishDecode() && !pool.release(std::move(*a)), "premature-slab-reuse blocked");
  check(!pool.tryAcquire(1) && pool.inUseCount() == 2, "reader retains pool slot");
  check(a->endRead() && !a->endRead() && a->finishDecode(), "decode finishes without reader");
  check(!wrongPool.release(std::move(*a)) && !a->empty(), "foreign pool cannot steal slab");
  const auto id = a->slabId();
  const auto* data = a->data();
  check(pool.release(std::move(*a)) && a->empty(), "release disarms slab");
  check(!pool.release(std::move(*a)), "double release rejected");
  a = pool.tryAcquire(100);
  check(a && a->slabId() == id && a->data() == data && a->capacity() == 128,
        "recycle allocation identity and capacity");
  a.reset();
  b.reset();  // ingress rollback is local RAII
  const auto allocations = pool.allocationCount();
  for (unsigned i = 0; i < 100; ++i) {
    auto x = pool.tryAcquire(128), y = pool.tryAcquire(256);
    check(x && y, "warm acquire");
    check(x->finishDecode() && y->finishDecode(), "warm decode");
    check(pool.release(std::move(*x)) && pool.release(std::move(*y)), "warm release");
  }
  check(pool.allocationCount() == allocations && allocations == 2, "zero warm heap growth");
  auto big = pool.tryAcquire(D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES);
  check(big && big->size() == D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES, "inclusive maximum");
  dw::DirectWireSlab moved(std::move(*big));
  check(big->empty() && !moved.empty(), "move disarms source slab");
  dw::DirectWireSlab overwritten;
  overwritten = std::move(moved);
  check(moved.empty() && !overwritten.empty(),  // NOLINT(bugprone-use-after-move)
        "move assignment transfers slab");
}

void chunks() {
  dw::DirectWireSlabPool pool(1);
  unsigned handleReleases = 0, snapshotReleases = 0;
  dw::DirectWireCompletionRecord completion;
  {
    dw::ValidatedWireChunk chunk;
    chunk.slab = std::move(*pool.tryAcquire(64));
    chunk.handles.resize(1);
    chunk.bufferSnapshots.resize(1);
    chunk.handles[0].handle = {123};
    chunk.handles[0].kind = 2;
    chunk.handles[0].objectId = 3;
    chunk.handles[0].generation = 4;
    chunk.fallbackOwners.emplace_back(&handleReleases, released);
    auto& snapshot = chunk.bufferSnapshots[0];
    snapshot.buffer = {123};
    snapshot.generation = 4;
    snapshot.backingIdentity = 567;
    snapshot.offset = 16;
    snapshot.size = 32;
    snapshot.contentRevision = 9;
    snapshot.residency = {&snapshotReleases, released};
    chunk.chunkSeqId = 17;
    chunk.presentOrdinal = 6;
    chunk.hasPresent = chunk.hasReadback = true;
    chunk.recordCount = 3;
    chunk.handleCount = 1;
    check(chunk.slab.beginRead(), "encode starts reading");
    check(!chunk.splitForCompletion(completion) && completion.empty(),
          "split rejects active reader");
    check(chunk.slab.endRead() && chunk.splitForCompletion(completion), "split after decode");
    check(chunk.slab.empty() && pool.inUseCount() == 0 && pool.tryAcquire(64).has_value(),
          "wire slab recycles before GPU completion");
    check(completion.chunkSeqId == 17 && completion.presentOrdinal == 6 && completion.hasPresent,
          "completion identity preserved");
    check(completion.handles()[0].handle.value == 123 && completion.handles()[0].generation == 4 &&
              completion.bufferSnapshots()[0].backingIdentity == 567 &&
              completion.bufferSnapshots()[0].offset == 16 &&
              completion.bufferSnapshots()[0].size == 32 &&
              completion.bufferSnapshots()[0].contentRevision == 9,
          "immutable captured backing preserved");
    check(!chunk.splitForCompletion(completion), "cannot split twice");
  }
  check(handleReleases == 0 && snapshotReleases == 0, "chunk destruction retains GPU leases");
  check(!completion.retire(16) && !completion.empty(), "premature waterline rejected");
  dw::DirectWireCompletionRecord moved(std::move(completion));
  check(completion.empty() && completion.retire(100),  // NOLINT(bugprone-use-after-move)
        "moved-from completion harmless");
  completion = std::move(moved);
  check(moved.empty() && completion.retire(17),  // NOLINT(bugprone-use-after-move)
        "exact waterline retirement");
  check(completion.retire(18) && handleReleases == 1 && snapshotReleases == 1,
        "retirement idempotent across move and destruction");

  for (unsigned prefixCount : {0u, 1u, 3u}) {
    dw::ValidatedWireChunk chunk;
    chunk.slab = std::move(*pool.tryAcquire(64));
    chunk.chunkSeqId = 20 + prefixCount;
    chunk.handles.resize(1);
    chunk.fallbackOwners.emplace_back(&handleReleases, released);
    auto failed = chunk.splitForCompletion();
    check(failed.has_value(), "value-returning split");
    failed->terminalFailure = true;
    check(!failed->retire(1000), "post-effect-skip-drain rejected even above waterline");
    failed->prefixDrained = true;
    check(failed->retire(0), "same-queue failure fence permits release without success waterline");
  }
  check(handleReleases == 4 && snapshotReleases == 1, "all failure owners released exactly once");
  {
    dw::ValidatedWireChunk rollback;
    rollback.slab = std::move(*pool.tryAcquire(64));
    rollback.handles.resize(1);
    rollback.fallbackOwners.emplace_back(&handleReleases, released);
    rollback.bufferSnapshots.resize(1);
    rollback.bufferSnapshots[0].residency = {&snapshotReleases, released};
    dw::ValidatedWireChunk movedRollback(std::move(rollback));
    rollback = std::move(movedRollback);
  }
  check(handleReleases == 5 && snapshotReleases == 2 && pool.inUseCount() == 0,
        "pre-admission rollback releases move-only owners");
  dw::ValidatedWireChunk reusable;
  reusable.handles.reserve(2);
  reusable.bufferSnapshots.reserve(2);
  // Prime both sides of the capacity exchange, then circulate the same arrays.
  reusable.slab = std::move(*pool.tryAcquire(64));
  check(reusable.splitForCompletion(completion) && completion.retire(0), "prime completion arrays");
  reusable.handles.reserve(2);
  reusable.bufferSnapshots.reserve(2);
  reusable.handles.resize(1);
  reusable.bufferSnapshots.resize(1);
  const auto* handleStorage = reusable.handles.data();
  const auto* snapshotStorage = reusable.bufferSnapshots.data();
  reusable.handles.clear();
  reusable.bufferSnapshots.clear();
  const auto allocations = pool.allocationCount();
  for (unsigned i = 0; i < 10; ++i) {
    reusable.slab = std::move(*pool.tryAcquire(64));
    reusable.chunkSeqId = i + 1;
    reusable.handles.resize(1);
    reusable.bufferSnapshots.resize(1);
    check(reusable.splitForCompletion(completion) && completion.retire(i + 1), "reuse completion");
  }
  reusable.handles.resize(1);
  reusable.bufferSnapshots.resize(1);
  check(reusable.handles.data() == handleStorage &&
            reusable.bufferSnapshots.data() == snapshotStorage &&
            pool.allocationCount() == allocations,
        "warm ownership arrays circulate without allocation");
}
}  // namespace

int main() {
  static_assert(!std::is_copy_constructible_v<dw::DirectWireSlab>);
  static_assert(!std::is_copy_assignable_v<dw::DirectWireSlab>);
  static_assert(std::is_trivially_destructible_v<dw::DirectWireHandleRef>);
  static_assert(!std::is_copy_constructible_v<dw::DirectWireOwner>);
  static_assert(!std::is_copy_constructible_v<dw::DirectWireBufferSnapshot>);
  static_assert(!std::is_copy_constructible_v<dw::ValidatedWireChunk>);
  static_assert(!std::is_copy_constructible_v<dw::DirectWireCompletionRecord>);
  static_assert(std::is_nothrow_move_constructible_v<dw::ValidatedWireChunk>);
  static_assert(std::is_nothrow_move_constructible_v<dw::DirectWireCompletionRecord>);
  slabWaits();
  slabs();
  chunks();
  std::cout << "direct wire storage: " << checks << " checks passed\n";
}
