#include "provider/wire/device_c_chunk_registry.hpp"
#include "provider/wire/device_c_dense_table.hpp"
#include "metal/state/dxmt9_direct_encode_queue.hpp"
#include "resources/policy/dxmt9_replay_waterline.hpp"
#include "wire/d3d9_shared_upload_ring.hpp"

#include <atomic>
#include <cstdlib>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <latch>
#include <memory>
#include <random>
#include <thread>
#include <vector>

namespace {
[[maybe_unused]] inline void requireCheck(bool cond, const char* expr, int line) noexcept {
  if (!cond) {
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, line, expr);
    std::abort();
  }
}
}  // namespace

#define require(...) requireCheck(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)

namespace {

using namespace dxmt9::d3d9;
using namespace dxmt9::direct_wire;

struct DummyObj {
  std::uint64_t magic = 0;
  std::uint64_t id = 0;
};

void testDenseDeviceSlotTableAbaAndPaging() {
  DenseDeviceSlotTable<DummyObj> table;
  require(table.insert(nullptr) == 0u);
  require(table.findLockFree(0u) == nullptr);

  // Grow past 2 pages (600 objects).
  std::vector<std::unique_ptr<DummyObj>> objs;
  objs.reserve(600);
  for (std::uint64_t i = 0; i < 600; ++i) {
    auto o = std::make_unique<DummyObj>();
    o->magic = 0xCAFE0000ull + i;
    o->id = table.insert(o.get());
    require(o->id != 0u);
    require(table.findLockFree(o->id) == o.get());
    objs.push_back(std::move(o));
  }

  // Erase odd indices, verify ABA immunity when re-inserting into recycled slots.
  std::vector<std::uint64_t> staleIds;
  for (std::size_t i = 1; i < objs.size(); i += 2) {
    staleIds.push_back(objs[i]->id);
    require(table.erase(objs[i]->id, objs[i].get()));
    require(!table.erase(objs[i]->id, objs[i].get()));  // Double erase rejected.
    require(table.findLockFree(objs[i]->id) == nullptr);
  }

  std::vector<std::unique_ptr<DummyObj>> replacements;
  for (std::size_t i = 0; i < staleIds.size(); ++i) {
    auto r = std::make_unique<DummyObj>();
    r->magic = 0xBEEF0000ull + i;
    r->id = table.insert(r.get());
    require(r->id != 0u);
    require(table.findLockFree(r->id) == r.get());
    replacements.push_back(std::move(r));
  }

  // Every stale ID MUST still fail lock-free lookup even though its slot was recycled!
  for (const auto stale : staleIds) {
    require(table.findLockFree(stale) == nullptr);
  }

  // Even indices remained undisturbed.
  for (std::size_t i = 0; i < objs.size(); i += 2) {
    require(table.findLockFree(objs[i]->id) == objs[i].get());
    require(table.erase(objs[i]->id, objs[i].get()));
  }
  for (auto& r : replacements) {
    require(table.erase(r->id, r.get()));
  }
}

void testDenseDeviceSlotTableConcurrentStress() {
  DenseDeviceSlotTable<DummyObj> table;
  constexpr std::size_t kPoolSize = 128;
  std::vector<DummyObj> storage(kPoolSize);
  for (std::size_t i = 0; i < kPoolSize; ++i) {
    storage[i].magic = 0x10000000ull + i;
  }

  std::array<std::atomic<std::uint64_t>, kPoolSize> publishedIds{};
  for (std::size_t i = 0; i < kPoolSize; ++i) {
    const auto id = table.insert(&storage[i]);
    require(id != 0u);
    publishedIds[i].store(id, std::memory_order_release);
  }

  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> totalReads{0};
  std::latch readersStarted{2};

  auto readerFn = [&](std::uint32_t seed) {
    std::mt19937 rng(seed);
    bool firstRead = true;
    while (!stop.load(std::memory_order_acquire)) {
      const std::size_t idx = rng() % kPoolSize;
      const auto id = publishedIds[idx].load(std::memory_order_acquire);
      if (id == 0u) continue;
      DummyObj* p = table.findLockFree(id);
      if (p != nullptr) {
        // Must NEVER observe a wrong slot or uninitialized memory.
        require(p >= storage.data() && p < storage.data() + kPoolSize);
        const std::size_t resolvedIdx = static_cast<std::size_t>(p - storage.data());
        require(p->magic == 0x10000000ull + resolvedIdx);
      }
      totalReads.fetch_add(1u, std::memory_order_relaxed);
      if (firstRead) {
        require(p == &storage[idx]);
        firstRead = false;
        readersStarted.count_down();
      }
    }
  };

  std::thread r1(readerFn, 11u);
  std::thread r2(readerFn, 29u);

  // A fast writer can finish all 4,000 mutations before either reader is scheduled.
  readersStarted.wait();
  std::mt19937 wrng(77u);
  for (int iter = 0; iter < 4000; ++iter) {
    const std::size_t idx = wrng() % kPoolSize;
    const auto oldId = publishedIds[idx].exchange(0u, std::memory_order_acq_rel);
    if (oldId != 0u) {
      require(table.erase(oldId, &storage[idx]));
      const auto newId = table.insert(&storage[idx]);
      require(newId != 0u && newId != oldId);
      publishedIds[idx].store(newId, std::memory_order_release);
      require(table.findLockFree(oldId) == nullptr);
    }
  }

  stop.store(true, std::memory_order_release);
  r1.join();
  r2.join();
  require(totalReads.load() > 0u);
}

void testDenseHandleMetadataTable() {
  DenseHandleMetadataTable<std::uint32_t> table;
  std::uint32_t out = 0u;
  require(!table.findLockFree(0u, out));
  require(!table.findLockFree(1u, out));

  // Inline dense pages (across multiple 512-entry pages).
  for (std::uint64_t h = 1; h <= 2000; ++h) {
    table.set(h, static_cast<std::uint32_t>(h * 7u));
  }
  for (std::uint64_t h = 1; h <= 2000; ++h) {
    require(table.findLockFree(h, out));
    require(out == static_cast<std::uint32_t>(h * 7u));
  }
  table.erase(1024u);
  require(!table.findLockFree(1024u, out));

  // Overflow map fallback beyond kInlineCapacity.
  const std::uint64_t bigHandle = DenseHandleMetadataTable<std::uint32_t>::kInlineCapacity + 42u;
  table.set(bigHandle, 0x55AAu);
  require(table.findLockFree(bigHandle, out));
  require(out == 0x55AAu);
  table.erase(bigHandle);
  require(!table.findLockFree(bigHandle, out));
}

void testWireObjectRegistryLockFreeResolve() {
  WireObjectRegistry registry;
  std::vector<DummyObj> objs(320);
  std::vector<D9CWireObjectIdentity> ids(320);

  for (std::size_t i = 0; i < objs.size(); ++i) {
    objs[i].magic = i + 1;
    ids[i] = registry.insert(D9C_CHUNK_HANDLE_KIND_BUFFER, &objs[i]);
    require(ids[i].objectId != 0u);
    require(registry.contains(ids[i], &objs[i]));
  }

  // Batch lock-free resolve across 2 pages.
  std::vector<D9CBufferRangeUpload> batch(320);
  std::vector<void*> resolved(320, nullptr);
  for (std::size_t i = 0; i < 320; ++i) {
    batch[i].objectId = ids[i].objectId;
    batch[i].generation = ids[i].generation;
  }
  require(registry.resolveBorrowedBatch(D9C_CHUNK_HANDLE_KIND_BUFFER, batch, resolved));
  for (std::size_t i = 0; i < 320; ++i) {
    require(resolved[i] == &objs[i]);
  }

  // Erase one entry and re-insert into recycled slot: old batch must fail.
  require(registry.erase(ids[260], &objs[260]));
  require(!registry.contains(ids[260], &objs[260]));
  require(!registry.resolveBorrowedBatch(D9C_CHUNK_HANDLE_KIND_BUFFER, batch, resolved));

  DummyObj fresh{};
  const auto freshId = registry.insert(D9C_CHUNK_HANDLE_KIND_BUFFER, &fresh);
  require(freshId.objectId == ids[260].objectId);
  require(freshId.generation == ids[260].generation + 1u);
  // Stale generation still rejected.
  require(!registry.contains(ids[260]));
  require(registry.contains(freshId, &fresh));
}

ValidatedWireChunk makeDummyChunk(DirectWireSlabPool& pool, std::size_t bytes = 64u) {
  ValidatedWireChunk chunk;
  const auto st = pool.tryAcquire(bytes, chunk.slab);
  require(st == SlabAcquireStatus::Acquired);
  chunk.recordCount = 1u;
  return chunk;
}

void testDirectEncodeQueueDequeAndFastPaths() {
  DirectWireSlabPool pool;
  DirectEncodeQueue queue(16, 4096);

  require(queue.hasAdmissionRoom(64u));
  require(!queue.hasAdmissionRoom(0u));
  require(!queue.hasAdmissionRoom(8192u));
  require(!queue.isFlushRequested());
  require(queue.completedSeqIdFast() == 0u);
  require(queue.presentCompletedSeqIdFast() == 0u);

  // Admit 12 chunks and record pending completions (including out-of-order + >8 inline retire).
  std::atomic<int> retiredCount{0};
  auto releaseCount = [](void* p) noexcept {
    static_cast<std::atomic<int>*>(p)->fetch_add(1, std::memory_order_acq_rel);
  };

  for (int i = 0; i < 12; ++i) {
    std::uint64_t seq = 0;
    require(queue.enqueueWireChunk(makeDummyChunk(pool, 64u), false, nullptr, nullptr, &seq));
    require(seq == static_cast<std::uint64_t>(i + 1));
    DirectQueueItem item;
    require(queue.dequeueNext(item, false));
    require(queue.markItemEncoded(item.fifoOrdinal));
  }

  // Record seq 1..10 in order, then 12, then 11 (out-of-order sorted insert), plus duplicate 5.
  auto makeRec = [&](std::uint64_t seq) {
    ValidatedWireChunk c = makeDummyChunk(pool, 64u);
    c.chunkSeqId = seq;
    DirectWireHandleRef ref;
    ref.kind = D9C_CHUNK_HANDLE_KIND_BUFFER;
    c.handles.push_back(ref);
    c.fallbackOwners.emplace_back(&retiredCount, releaseCount);
    auto recOpt = c.splitForCompletion();
    require(recOpt.has_value());
    return std::move(*recOpt);
  };
  for (std::uint64_t s = 1; s <= 10; ++s) {
    require(queue.recordPendingCompletion(makeRec(s)));
  }
  require(queue.recordPendingCompletion(makeRec(12)));
  require(queue.recordPendingCompletion(makeRec(11)));

  // Duplicate seq=5 MUST be rejected without destroying caller's ownership.
  DirectWireCompletionRecord dup = makeRec(5);
  require(!queue.recordPendingCompletion(std::move(dup)));
  require(!dup.empty());  // NOLINT(bugprone-use-after-move)
  require(retiredCount.load() == 0);
  // Explicitly retire caller's rejected record before destruction.
  require(dup.retire(5));  // NOLINT(bugprone-use-after-move)
  require(retiredCount.load() == 1);
  retiredCount.store(0);

  // Advance waterline to 10 (exceeds inline buffer of 8 -> exercises inline + overflow).
  require(queue.advanceWaterlineAndRetire(10, 4));
  require(queue.completedSeqIdFast() == 10u);
  require(queue.presentCompletedSeqIdFast() == 4u);
  require(retiredCount.load() == 10);
  require(queue.progress().pendingCompletions == 2u);

  // Advance waterline to 12.
  require(queue.advanceWaterlineAndRetire(12, 12));
  require(retiredCount.load() == 12);
  require(queue.progress().pendingCompletions == 0u);
}

void testDirectEncodeQueueSpscWakeupStress() {
  DirectWireSlabPool pool;
  DirectEncodeQueue queue(16, 64u * 1024u);
  constexpr int kTotalChunks = 2000;
  std::atomic<int> consumed{0};

  std::thread consumer([&]() {
    DirectQueueItem item;
    std::uint64_t expectedOrd = 1u;
    while (queue.dequeueNext(item, true)) {
      require(item.fifoOrdinal == expectedOrd++);
      require(queue.markItemEncoded(item.fifoOrdinal));
      consumed.fetch_add(1, std::memory_order_release);
    }
  });

  for (int i = 0; i < kTotalChunks; ++i) {
    std::uint64_t seq = 0u;
    require(queue.enqueueWireChunk(makeDummyChunk(pool, 64u), true, nullptr, nullptr, &seq));
    require(seq == static_cast<std::uint64_t>(i + 1));
    if ((i % 97) == 0) {
      // Force consumer to occasionally enter sleep state so wakeup handshake is stressed.
      std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
  }
  require(queue.waitDrained());
  queue.requestShutdown();
  consumer.join();
  require(consumed.load() == kTotalChunks);
}

void testReplayWaterlineLockFreeConcurrentStress() {
  dxmt9::resources::ReplayWaterlineTracker tracker;
  // Exercise >256 overflow window deterministically first.
  std::vector<std::uint64_t> held;
  held.reserve(320u);
  for (int i = 0; i < 320; ++i) {
    held.push_back(tracker.beginToken());
  }
  for (int i = 319; i >= 1; --i) {
    tracker.endToken(held[static_cast<std::size_t>(i)]);
    require(tracker.completedWaterline() == 0u);
    require(tracker.isResident(held[0]));
  }
  tracker.endToken(held[0]);
  require(tracker.completedWaterline() == 320u);

  // 4-thread concurrent out-of-order acquire/retire stress.
  constexpr int kThreads = 4;
  constexpr int kPerThread = 512;
  std::vector<std::thread> workers;
  workers.reserve(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    workers.emplace_back([&, t]() {
      std::mt19937 rng(static_cast<std::uint32_t>(0xA510u + t));
      std::vector<std::uint64_t> batch;
      batch.reserve(16u);
      for (int i = 0; i < kPerThread; ++i) {
        const std::uint64_t tok = tracker.beginToken();
        require(tracker.isResident(tok));
        batch.push_back(tok);
        if (batch.size() == 8u || i + 1 == kPerThread) {
          std::shuffle(batch.begin(), batch.end(), rng);
          for (std::uint64_t r : batch) {
            require(tracker.isResident(r));
            tracker.endToken(r);
          }
          batch.clear();
        }
      }
    });
  }
  for (auto& w : workers)
    w.join();
  require(tracker.completedWaterline() == 320u + static_cast<std::uint64_t>(kThreads * kPerThread));
}

void testSharedUploadRingConsumerTrackerLockFreeStress() {
  SharedUploadRingConsumerTracker tracker;
  D9CSharedUploadRingHeader hdr{};
  constexpr std::uint64_t kTotalOps = 4000u;
  constexpr std::size_t kQueueCap = 64u;
  std::array<std::atomic<std::uint64_t>, kQueueCap> deferredPipe{};
  for (auto& s : deferredPipe)
    s.store(0u, std::memory_order_relaxed);
  std::atomic<std::uint64_t> pipeHead{0u};
  std::atomic<std::uint64_t> pipeTail{0u};
  std::atomic<bool> encodeDone{false};

  std::thread gpuThread([&]() {
    std::uint64_t h = 0u;
    while (!encodeDone.load(std::memory_order_acquire) ||
           h < pipeTail.load(std::memory_order_acquire)) {
      if (h < pipeTail.load(std::memory_order_acquire)) {
        const std::uint64_t c = deferredPipe[h & (kQueueCap - 1u)].load(std::memory_order_acquire);
        if (c != 0u) {
          deferredPipe[h & (kQueueCap - 1u)].store(0u, std::memory_order_release);
          pipeHead.store(++h, std::memory_order_release);
          tracker.completeDeferredUpload(c, &hdr);
          continue;
        }
      }
      std::this_thread::yield();
    }
  });

  std::uint64_t t = 0u;
  std::uint64_t lastPublished = 0u;
  for (std::uint64_t c = 1u; c <= kTotalOps; ++c) {
    if ((c % 3u) == 1u) {
      while (t - pipeHead.load(std::memory_order_acquire) >= kQueueCap) {
        std::this_thread::yield();
      }
      tracker.noteDeferredUpload(c);
      deferredPipe[t & (kQueueCap - 1u)].store(c, std::memory_order_release);
      pipeTail.store(++t, std::memory_order_release);
    } else {
      const std::uint64_t pub = tracker.completeNonDeferredUpload(c, &hdr);
      require(pub >= lastPublished);
      lastPublished = pub;
    }
    // Check monotonicity & that publishedCursor never overtakes the oldest
    // still-queued deferred cursor (which GPU has not popped yet).
    const std::uint64_t hNow = pipeHead.load(std::memory_order_acquire);
    if (hNow < t) {
      const std::uint64_t oldestDeferred =
          deferredPipe[hNow & (kQueueCap - 1u)].load(std::memory_order_acquire);
      // Sample inside the two head loads. The GPU can retire the slot after the second load.
      const auto published = tracker.publishedCursor();
      if (oldestDeferred != 0u && pipeHead.load(std::memory_order_acquire) == hNow) {
        require(published <= oldestDeferred);
      }
    }
  }
  encodeDone.store(true, std::memory_order_release);
  gpuThread.join();
  require(tracker.publishedCursor() == kTotalOps);
  require(__atomic_load_n(&hdr.consumerCursor, __ATOMIC_ACQUIRE) == kTotalOps);
}

void testDirectEncodeQueueMpscAndPendingRingStress() {
  DirectWireSlabPool pool(32u);
  DirectEncodeQueue queue(16u, 1024u * 1024u);
  constexpr int kChunks = 600;
  constexpr int kUploads = 600;
  std::atomic<int> retiredCount{0};
  auto releaseCount = [](void* p) noexcept {
    static_cast<std::atomic<int>*>(p)->fetch_add(1, std::memory_order_acq_rel);
  };
  std::atomic<std::uint64_t> encodedChunks{0u};
  std::atomic<bool> consumerDone{false};

  std::thread gpuRetire([&]() {
    std::uint64_t lastComp = 0u;
    while (!consumerDone.load(std::memory_order_acquire) ||
           lastComp < encodedChunks.load(std::memory_order_acquire)) {
      const std::uint64_t target = encodedChunks.load(std::memory_order_acquire);
      if (target > lastComp) {
        require(queue.advanceWaterlineAndRetire(target, target));
        lastComp = target;
      } else {
        std::this_thread::yield();
      }
    }
  });

  std::thread consumer([&]() {
    DirectQueueItem item;
    std::uint64_t expectedOrd = 1u;
    while (queue.dequeueNext(item, true)) {
      require(item.fifoOrdinal == expectedOrd++);
      if (auto* wire = std::get_if<ValidatedWireChunk>(&item.payload)) {
        const std::uint64_t seq = wire->chunkSeqId;
        wire->fallbackOwners.emplace_back(&retiredCount, releaseCount);
        auto recOpt = wire->splitForCompletion();
        require(recOpt.has_value());
        require(queue.recordPendingCompletion(std::move(*recOpt)));
        queue.markSeqCommitted(seq);
        encodedChunks.store(seq, std::memory_order_release);
      }
      require(queue.markItemEncoded(item.fifoOrdinal));
    }
    consumerDone.store(true, std::memory_order_release);
  });

  std::thread uploadProducer([&]() {
    for (int i = 0; i < kUploads; ++i) {
      DirectBufferUploadTask task{};
      require(queue.enqueueBufferUpload(std::move(task), true));
    }
  });

  for (int i = 0; i < kChunks; ++i) {
    std::uint64_t seq = 0u;
    require(queue.enqueueWireChunk(makeDummyChunk(pool, 64u), true, nullptr, nullptr, &seq));
    require(seq == static_cast<std::uint64_t>(i + 1));
  }
  uploadProducer.join();
  require(queue.waitDrained());
  queue.requestShutdown();
  consumer.join();
  gpuRetire.join();
  require(retiredCount.load(std::memory_order_acquire) == kChunks);
  require(queue.progress().pendingCompletions == 0u);
}

void testDekkerIngestTeardownAndDenseSeqLockStress() {
  // 1. Dekker callback teardown vs. concurrent pollSharedCommandIngest stress.
  DirectEncodeQueue queue;
  D9CSharedCommandRingHeader hdr{};
  hdr.producerSeq = 1u;
  hdr.consumerSeq = 0u;
  std::atomic<std::uint64_t> activeCalls{0u};
  std::atomic<bool> stopReader{false};
  auto ingestCb = [](void* ctx) noexcept -> bool {
    auto* c = static_cast<std::atomic<std::uint64_t>*>(ctx);
    c->fetch_add(1u, std::memory_order_relaxed);
    return false;
  };
  std::thread reader([&]() {
    while (!stopReader.load(std::memory_order_acquire)) {
      (void)queue.pollSharedCommandIngest(nullptr, nullptr);
    }
  });
  for (int i = 0; i < 4000; ++i) {
    queue.setSharedCommandIngestCallback(ingestCb, &activeCalls, &hdr);
    queue.setSharedCommandIngestCallback(nullptr, nullptr, nullptr);
  }
  stopReader.store(true, std::memory_order_release);
  reader.join();

  // 2. DenseDeviceSlotTable concurrent insert/erase/reuse vs. findLockFree:
  //    an erased handle must NEVER observe the reused slot's new pointer.
  DenseDeviceSlotTable<DummyObj> table;
  DummyObj objA{0xAAAAu};
  DummyObj objB{0xBBBBu};
  std::atomic<std::uint64_t> publishedId{0u};
  std::atomic<bool> done{false};
  std::thread lookupThread([&]() {
    while (!done.load(std::memory_order_acquire)) {
      const std::uint64_t id = publishedId.load(std::memory_order_acquire);
      if (id == 0u) continue;
      DummyObj* p = table.findLockFree(id);
      if (p != nullptr) {
        require(p == &objA);
      }
    }
  });
  for (int i = 0; i < 10000; ++i) {
    const std::uint64_t idA = table.insert(&objA);
    require(idA != 0u);
    publishedId.store(idA, std::memory_order_release);
    require(table.erase(idA, &objA));
    const std::uint64_t idB = table.insert(&objB);
    require(idB != 0u);
    require(table.erase(idB, &objB));
  }
  done.store(true, std::memory_order_release);
  lookupThread.join();
}

}  // namespace

int main() {
  testDenseDeviceSlotTableAbaAndPaging();
  testDenseDeviceSlotTableConcurrentStress();
  testDenseHandleMetadataTable();
  testWireObjectRegistryLockFreeResolve();
  testDirectEncodeQueueDequeAndFastPaths();
  testDirectEncodeQueueSpscWakeupStress();
  testReplayWaterlineLockFreeConcurrentStress();
  testSharedUploadRingConsumerTrackerLockFreeStress();
  testDirectEncodeQueueMpscAndPendingRingStress();
  testDekkerIngestTeardownAndDenseSeqLockStress();
  std::printf("dense_resource_id_spsc_prop_spec: ALL PASS\n");
  return 0;
}
