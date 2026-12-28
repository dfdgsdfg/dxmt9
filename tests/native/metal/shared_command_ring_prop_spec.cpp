#include "metal/state/dxmt9_direct_encode_queue.hpp"
#include "metal/state/dxmt9_direct_encode_state.hpp"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "wire/device_c_chunk_schema.hpp"
#include "dxmt9/device_c.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <thread>
#include <vector>

namespace {

using namespace dxmt9;
using namespace dxmt9::direct_wire;

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "shared_command_ring_prop_spec failed: %s\n", msg);
    std::abort();
  }
}

struct SharedRingMem {
  D9CSharedCommandRingHeader header{};
  std::vector<std::byte> arena;
  std::uint32_t slotCapacity = 4096u;
};

void releaseRingSlot(void* ctx, std::size_t slotIdx) noexcept {
  auto* mem = static_cast<SharedRingMem*>(ctx);
  if (!mem || slotIdx >= D9C_SHARED_COMMAND_RING_SLOTS) return;
  __atomic_store_n(&mem->header.slots[slotIdx].state, 0u, __ATOMIC_RELEASE);
}

void testAdoptExternalZeroCopyAndRelease() {
  auto mem = std::make_shared<SharedRingMem>();
  mem->header.slotCount = D9C_SHARED_COMMAND_RING_SLOTS;
  mem->header.slotCapacity = mem->slotCapacity;
  mem->arena.resize(static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOTS) * mem->slotCapacity);

  constexpr std::size_t kSlot = 5u;
  std::byte* slotPtr = mem->arena.data() + kSlot * mem->slotCapacity;
  std::memset(slotPtr, 0x5a, 256u);
  __atomic_store_n(&mem->header.slots[kSlot].state, 1u, __ATOMIC_RELEASE);

  {
    ValidatedWireChunk chunk;
    chunk.chunkSeqId = 11u;
    chunk.slab = DirectWireSlab::adoptExternal(slotPtr, 256u, mem->slotCapacity, kSlot,
                                               &releaseRingSlot, mem.get());
    require(!chunk.slab.empty(), "adoptExternal must produce non-empty slab");
    require(chunk.slab.data() == slotPtr, "adoptExternal must be zero-copy pointer identity");
    require(chunk.slab.size() == 256u, "adoptExternal size mismatch");
    require(__atomic_load_n(&mem->header.slots[kSlot].state, __ATOMIC_ACQUIRE) == 1u,
            "slot state must stay Submitted while decoding");

    require(chunk.slab.beginRead(), "beginRead on external slab failed");
    require(chunk.slab.data()[0] == std::byte{0x5a}, "zero-copy read mismatch");
    require(chunk.slab.endRead(), "endRead on external slab failed");
    require(__atomic_load_n(&mem->header.slots[kSlot].state, __ATOMIC_ACQUIRE) == 1u,
            "slot state must remain Submitted until finishDecode/splitForCompletion");

    DirectWireCompletionRecord rec;
    require(chunk.splitForCompletion(rec), "splitForCompletion on external slab failed");
    require(chunk.slab.empty(), "slab must be released after splitForCompletion");
    require(__atomic_load_n(&mem->header.slots[kSlot].state, __ATOMIC_ACQUIRE) == 0u,
            "slot state must transition to Free once decode finishes");
    require(rec.retire(11u), "completion record retire failed");
  }
}

void testRaiiRollbackOnRejection() {
  auto mem = std::make_shared<SharedRingMem>();
  mem->header.slotCount = D9C_SHARED_COMMAND_RING_SLOTS;
  mem->header.slotCapacity = mem->slotCapacity;
  mem->arena.resize(static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOTS) * mem->slotCapacity);

  constexpr std::size_t kSlot = 12u;
  std::byte* slotPtr = mem->arena.data() + kSlot * mem->slotCapacity;
  __atomic_store_n(&mem->header.slots[kSlot].state, 1u, __ATOMIC_RELEASE);

  {
    DirectWireSlab unadmitted = DirectWireSlab::adoptExternal(slotPtr, 128u, mem->slotCapacity,
                                                              kSlot, &releaseRingSlot, mem.get());
    require(!unadmitted.empty(), "adoptExternal failed for rollback test");
    require(__atomic_load_n(&mem->header.slots[kSlot].state, __ATOMIC_ACQUIRE) == 1u,
            "slot must stay Submitted until unadmitted slab drops");
  }
  require(__atomic_load_n(&mem->header.slots[kSlot].state, __ATOMIC_ACQUIRE) == 0u,
          "RAII destruction of unadmitted slab must release slot back to Free");
}

template <class T>
std::vector<std::byte> toBytes(const T& v) {
  std::vector<std::byte> out(sizeof(v));
  std::memcpy(out.data(), &v, sizeof(v));
  return out;
}

void testSinglePassValidatedDecodeEquivalence() {
  DirectEncodeState refState;
  DirectEncodeState fastState;
  refState.bindToCurrentThread();
  fastState.bindToCurrentThread();

  std::vector<DirectWireHandleRef> handles(6u);
  for (std::size_t i = 0u; i < handles.size(); ++i) {
    handles[i].handle = core::Handle{100u + i};
  }

  struct Sec {
    std::uint16_t kind;
    std::uint16_t elemSize;
    std::uint32_t count;
    std::vector<std::byte> data;
  };
  auto buildPayload = [&](std::vector<Sec> secs) {
    D9CCommandChunkWireDrawHeader h{};
    h.primitiveType = 4u;
    h.primitiveCount = 2u;
    h.sectionCount = static_cast<std::uint32_t>(secs.size());
    h.sectionTableOffset = sizeof(h);
    h.sectionPayloadOffset = sizeof(h) + static_cast<std::uint32_t>(secs.size()) *
                                             sizeof(D9CCommandChunkWireSectionDesc);
    auto out = toBytes(h);
    out.resize(h.sectionPayloadOffset);
    for (std::size_t i = 0u; i < secs.size(); ++i) {
      while (out.size() % 4u != 0u)
        out.push_back(std::byte{});
      D9CCommandChunkWireSectionDesc d{secs[i].kind, secs[i].elemSize, secs[i].count,
                                       static_cast<std::uint32_t>(out.size()),
                                       static_cast<std::uint32_t>(secs[i].data.size())};
      std::memcpy(out.data() + h.sectionTableOffset + i * sizeof(d), &d, sizeof(d));
      out.insert(out.end(), secs[i].data.begin(), secs[i].data.end());
    }
    return out;
  };

  D9CViewport vp{10u, 20u, 640u, 480u, 0.0f, 1.0f};
  D9CRect sc{0, 0, 320, 240};
  const auto p = buildPayload({
      {D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, sizeof(D9CCommandChunkWireRenderState), 1u,
       toBytes(D9CCommandChunkWireRenderState{core::RS_Z_ENABLE, 1u})},
      {D9C_COMMAND_CHUNK_SECTION_TEXTURE, sizeof(D9CCommandChunkWireTextureBinding), 1u,
       toBytes(D9CCommandChunkWireTextureBinding{0u, 1u, 1u, 0u})},
      {D9C_COMMAND_CHUNK_SECTION_STREAM, sizeof(D9CCommandChunkWireStreamBinding), 1u,
       toBytes(D9CCommandChunkWireStreamBinding{0u, 1u, 2u, 16u, 32u, 1u, 0u})},
      {D9C_COMMAND_CHUNK_SECTION_SHADER, sizeof(D9CCommandChunkWireShaderBinding), 1u,
       toBytes(D9CCommandChunkWireShaderBinding{1u, 1u, 3u, 0u})},
      {D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT, sizeof(D9CCommandChunkWireVertexInput), 1u,
       toBytes(D9CCommandChunkWireVertexInput{1u, 1u, 0u, 4u})},
      {D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER, sizeof(D9CCommandChunkWireIndexBinding), 1u,
       toBytes(D9CCommandChunkWireIndexBinding{1u, 5u})},
      {D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, sizeof(D9CCommandChunkWireRenderTargetBinding), 1u,
       toBytes(D9CCommandChunkWireRenderTargetBinding{0u, 1u, 0u, 0u})},
      {D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL, sizeof(D9CCommandChunkWireDepthStencilBinding), 1u,
       toBytes(D9CCommandChunkWireDepthStencilBinding{1u, 2u})},
      {D9C_COMMAND_CHUNK_SECTION_VIEWPORT, sizeof(D9CViewport), 1u, toBytes(vp)},
      {D9C_COMMAND_CHUNK_SECTION_SCISSOR, sizeof(D9CRect), 1u, toBytes(sc)},
  });

  require(refState.applySparseSections(p, handles), "2-pass applySparseSections failed");
  require(fastState.applyValidatedSparseSections(p, handles),
          "1-pass applyValidatedSparseSections failed");
  require(refState.stateDirty == fastState.stateDirty, "dirty mask mismatch");
  require(refState.renderStates == fastState.renderStates, "renderStates mismatch");
  require(refState.textures == fastState.textures, "textures mismatch");
  require(refState.nonNullTextureMask == fastState.nonNullTextureMask,
          "nonNullTextureMask mismatch");
  require(refState.pixelShader == fastState.pixelShader, "pixelShader mismatch");
  require(refState.vertexDeclaration == fastState.vertexDeclaration, "vdecl mismatch");
  require(refState.indexBuffer == fastState.indexBuffer, "indexBuffer mismatch");
  require(refState.renderTargets == fastState.renderTargets, "renderTargets mismatch");
  require(refState.depthStencil == fastState.depthStencil, "depthStencil mismatch");
  require(refState.viewport.width == fastState.viewport.width &&
              refState.scissorRect.right == fastState.scissorRect.right,
          "viewport/scissor mismatch");
}

void testSpscStressAndFallback() {
  auto mem = std::make_shared<SharedRingMem>();
  mem->header.slotCount = D9C_SHARED_COMMAND_RING_SLOTS;
  mem->header.slotCapacity = mem->slotCapacity;
  mem->arena.resize(static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOTS) * mem->slotCapacity);

  DirectEncodeQueue queue;
  DirectWireSlabPool fallbackPool(64u);
  constexpr std::uint32_t kTotalChunks = 5000u;

  std::atomic<std::uint64_t> sharedUsed{0u};
  std::atomic<std::uint64_t> fallbackUsed{0u};
  std::atomic<std::uint64_t> verifiedChunks{0u};

  std::thread producer([&]() {
    std::mt19937_64 rng(0x5a5a1234ULL);
    std::uint32_t cursor = 0u;
    for (std::uint32_t seq = 1u; seq <= kTotalChunks; ++seq) {
      const std::uint32_t payloadLen = static_cast<std::uint32_t>(128u + (rng() % 1024u));
      const std::uint8_t tag = static_cast<std::uint8_t>((seq * 37u) & 0xffu);

      std::uint32_t claimed = D9C_SHARED_QUERY_INVALID_SLOT;
      for (std::uint32_t p = 0u; p < D9C_SHARED_COMMAND_RING_SLOTS; ++p) {
        const std::uint32_t idx = (cursor + p) % D9C_SHARED_COMMAND_RING_SLOTS;
        if (__atomic_load_n(&mem->header.slots[idx].state, __ATOMIC_ACQUIRE) == 0u) {
          claimed = idx;
          break;
        }
      }

      ValidatedWireChunk chunk;
      if (claimed != D9C_SHARED_QUERY_INVALID_SLOT) {
        std::byte* slotPtr = mem->arena.data() + claimed * mem->slotCapacity;
        std::memset(slotPtr, tag, payloadLen);
        std::memcpy(slotPtr, &seq, sizeof(seq));
        mem->header.slots[claimed].byteSize = payloadLen;
        mem->header.slots[claimed].seqToken = seq;
        __atomic_store_n(&mem->header.slots[claimed].state, 1u, __ATOMIC_RELEASE);
        cursor = (claimed + 1u) % D9C_SHARED_COMMAND_RING_SLOTS;

        chunk.slab = DirectWireSlab::adoptExternal(slotPtr, payloadLen, mem->slotCapacity, claimed,
                                                   &releaseRingSlot, mem.get());
        sharedUsed.fetch_add(1u, std::memory_order_relaxed);
      } else {
        while (fallbackPool.tryAcquire(payloadLen, chunk.slab) != SlabAcquireStatus::Acquired) {
          fallbackPool.waitForFreeSlot(std::chrono::milliseconds(1));
        }
        std::memset(chunk.slab.data(), tag, payloadLen);
        std::memcpy(chunk.slab.data(), &seq, sizeof(seq));
        fallbackUsed.fetch_add(1u, std::memory_order_relaxed);
      }
      chunk.recordCount = 1u;
      std::uint64_t outSeq = 0u;
      require(queue.enqueueWireChunk(std::move(chunk), true, nullptr, nullptr, &outSeq),
              "enqueueWireChunk failed during SPSC stress");
    }
    require(queue.waitDrained(), "waitDrained failed");
    queue.requestShutdown();
  });

  std::thread consumer([&]() {
    DirectQueueItem item;
    std::uint32_t count = 0u;
    while (queue.dequeueNext(item, true)) {
      auto* chunk = std::get_if<ValidatedWireChunk>(&item.payload);
      require(chunk != nullptr, "expected ValidatedWireChunk");
      ++count;
      // Periodically pause so all 32 ring slots fill up and force fallback path.
      if ((count % 120u) == 0u) {
        std::this_thread::sleep_for(std::chrono::microseconds(250));
      }
      require(chunk->slab.beginRead(), "beginRead failed");
      std::uint32_t encodedSeq = 0u;
      std::memcpy(&encodedSeq, chunk->slab.data(), sizeof(encodedSeq));
      require(encodedSeq == count, "chunk sequence corruption in SPSC ring");
      const std::byte expectedTag = static_cast<std::byte>((count * 37u) & 0xffu);
      for (std::size_t off = sizeof(encodedSeq); off < chunk->slab.size(); ++off) {
        require(chunk->slab.data()[off] == expectedTag, "payload byte corruption in SPSC ring");
      }
      require(chunk->slab.endRead(), "endRead failed");

      DirectWireCompletionRecord rec;
      require(chunk->splitForCompletion(rec), "splitForCompletion failed");
      const std::uint64_t seqId = rec.chunkSeqId;
      require(queue.recordPendingCompletion(std::move(rec)), "recordPendingCompletion failed");
      require(queue.markItemEncoded(item.fifoOrdinal), "markItemEncoded failed");
      require(queue.advanceWaterlineAndRetire(seqId, 0u), "advanceWaterlineAndRetire failed");
      verifiedChunks.fetch_add(1u, std::memory_order_relaxed);
    }
  });

  producer.join();
  consumer.join();

  require(verifiedChunks.load() == kTotalChunks, "missing verified chunks");
  require(sharedUsed.load() > 0u && fallbackUsed.load() > 0u,
          "expected both zero-copy shared slots and fallback path to be exercised");
  for (std::size_t i = 0u; i < D9C_SHARED_COMMAND_RING_SLOTS; ++i) {
    require(__atomic_load_n(&mem->header.slots[i].state, __ATOMIC_ACQUIRE) == 0u,
            "leaked non-Free shared command slot after drain");
  }
  std::printf("shared_command_ring_prop_spec: %u chunks passed (shared=%llu fallback=%llu)\n",
              kTotalChunks, static_cast<unsigned long long>(sharedUsed.load()),
              static_cast<unsigned long long>(fallbackUsed.load()));
}

void releaseRingSlotCas(void* ctx, std::size_t slotIdx) noexcept {
  auto* mem = static_cast<SharedRingMem*>(ctx);
  if (!mem || slotIdx >= D9C_SHARED_COMMAND_RING_SLOTS) return;
  std::uint32_t expected = 2u;
  __atomic_compare_exchange_n(&mem->header.slots[slotIdx].state, &expected, 0u, false,
                              __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

void testEventlessDoorbellAndDekkerStress() {
  struct Context {
    std::shared_ptr<SharedRingMem> mem = std::make_shared<SharedRingMem>();
    DirectEncodeQueue queue;
    DirectWireSlabPool fallbackPool{64u};
    std::mutex ingestMutex;
    std::atomic<std::uint64_t> eventlessSubmitted{0u};
    std::atomic<std::uint64_t> doorbellWakes{0u};
    std::atomic<std::uint64_t> fallbackSubmitted{0u};
    std::atomic<std::uint64_t> barrierIngests{0u};
    std::atomic<std::uint64_t> verifiedCount{0u};
    std::atomic<std::uint64_t> lastVerifiedTag{0u};
  } ctx;

  ctx.mem->header.slotCount = D9C_SHARED_COMMAND_RING_SLOTS;
  ctx.mem->header.slotCapacity = ctx.mem->slotCapacity;
  ctx.mem->arena.resize(static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOTS) *
                        ctx.mem->slotCapacity);

  auto ingest = [&](bool waitIfFull, std::size_t* outIngested = nullptr) -> bool {
    if (outIngested) *outIngested = 0u;
    auto& hdr = ctx.mem->header;
    if (__atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE) <=
        __atomic_load_n(&hdr.consumerSeq, __ATOMIC_ACQUIRE)) {
      return true;
    }
    std::unique_lock<std::mutex> lock(ctx.ingestMutex, std::defer_lock);
    if (waitIfFull) {
      lock.lock();
    } else if (!lock.try_lock()) {
      return true;
    }
    for (;;) {
      const std::uint64_t cons = __atomic_load_n(&hdr.consumerSeq, __ATOMIC_ACQUIRE);
      const std::uint64_t prod = __atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE);
      if (cons >= prod) break;
      const std::uint32_t idx = static_cast<std::uint32_t>(cons % hdr.slotCount);
      auto& meta = hdr.slots[idx];
      require(__atomic_load_n(&meta.state, __ATOMIC_ACQUIRE) == 1u,
              "FIFO slot must be Published before ingest");
      require(meta.seqToken == cons + 1u, "FIFO slot seqToken mismatch");
      const std::uint32_t bytes = meta.byteSize;
      if (!ctx.queue.hasAdmissionRoom(bytes)) {
        if (!waitIfFull) break;
        lock.unlock();
        require(ctx.queue.waitAdmission(bytes), "waitAdmission failed");
        lock.lock();
        continue;
      }
      std::byte* slotPtr =
          ctx.mem->arena.data() + static_cast<std::size_t>(idx) * ctx.mem->slotCapacity;
      ValidatedWireChunk chunk;
      chunk.slab = DirectWireSlab::adoptExternal(slotPtr, bytes, ctx.mem->slotCapacity, idx,
                                                 &releaseRingSlotCas, ctx.mem.get());
      chunk.recordCount = meta.recordCount;
      __atomic_store_n(&meta.state, 2u, __ATOMIC_RELEASE);
      if (!ctx.queue.enqueueWireChunk(std::move(chunk), waitIfFull)) {
        if (!waitIfFull && !ctx.queue.isStoppedOrFailStoppedFast()) {
          __atomic_store_n(&meta.state, 1u, __ATOMIC_RELEASE);
          break;
        }
        return false;
      }
      __atomic_store_n(&hdr.consumerSeq, cons + 1u, __ATOMIC_RELEASE);
      if (outIngested) ++(*outIngested);
    }
    return true;
  };

  struct WorkerHook {
    decltype(ingest)* fn;
  } hook{&ingest};

  auto workerPoll = [](void* raw) noexcept -> bool {
    auto* h = static_cast<WorkerHook*>(raw);
    std::size_t ingested = 0u;
    (*h->fn)(false, &ingested);
    return ingested > 0u;
  };
  ctx.queue.setSharedCommandIngestCallback(workerPoll, &hook, &ctx.mem->header);

  std::mutex retireMutex;
  std::condition_variable retireCv;
  std::uint64_t encodedHighSeq = 0u;
  std::uint64_t retiredHighSeq = 0u;
  bool workerDone = false;

  std::thread gpuRetireThread([&]() {
    for (;;) {
      std::uint64_t target = 0u;
      {
        std::unique_lock lock(retireMutex);
        retireCv.wait(lock, [&]() { return workerDone || encodedHighSeq > retiredHighSeq; });
        target = encodedHighSeq;
        if (workerDone && target <= retiredHighSeq) break;
      }
      require(ctx.queue.advanceWaterlineAndRetire(target, 0u),
              "advanceWaterlineAndRetire failed in gpuRetireThread");
      {
        std::lock_guard lock(retireMutex);
        retiredHighSeq = target;
      }
    }
  });

  constexpr std::uint32_t kTotal = 5000u;
  std::thread workerThread([&]() {
    DirectQueueItem item;
    std::uint64_t lastDeferredSeq = 0u;
    std::uint64_t step = 0u;
    for (;;) {
      bool got = false;
      if (lastDeferredSeq != 0u) {
        const auto dq = ctx.queue.dequeueNextWireChunkForDeferred(
            item, std::chrono::milliseconds(1), lastDeferredSeq);
        if (dq == DequeueStatus::Stopped) break;
        if (dq == DequeueStatus::FlushRequested || dq == DequeueStatus::Timeout) {
          ctx.queue.markSeqCommitted(lastDeferredSeq);
          lastDeferredSeq = 0u;
          continue;
        }
        got = (dq == DequeueStatus::Item);
      } else {
        if (!ctx.queue.dequeueNext(item, true)) break;
        got = true;
      }
      if (!got) continue;
      auto* chunk = std::get_if<ValidatedWireChunk>(&item.payload);
      require(chunk != nullptr, "worker expected ValidatedWireChunk");
      require(chunk->slab.beginRead(), "beginRead failed");
      std::uint64_t tag = 0u;
      std::memcpy(&tag, chunk->slab.data(), sizeof(tag));
      const std::uint64_t expectedTag = ctx.lastVerifiedTag.load(std::memory_order_relaxed) + 1u;
      require(tag == expectedTag, "out-of-order chunk tag under Dekker ring");
      ctx.lastVerifiedTag.store(tag, std::memory_order_relaxed);
      const std::byte fillByte = static_cast<std::byte>((tag * 19u) & 0xffu);
      for (std::size_t off = sizeof(tag); off < chunk->slab.size(); ++off) {
        require(chunk->slab.data()[off] == fillByte, "corrupted payload byte in eventless ring");
      }
      require(chunk->slab.endRead(), "endRead failed");

      DirectWireCompletionRecord rec;
      require(chunk->splitForCompletion(rec), "splitForCompletion failed");
      const std::uint64_t seqId = rec.chunkSeqId;
      require(ctx.queue.recordPendingCompletion(std::move(rec)), "recordPendingCompletion failed");
      require(ctx.queue.markItemEncoded(item.fifoOrdinal), "markItemEncoded failed");
      ctx.verifiedCount.fetch_add(1u, std::memory_order_release);
      if ((++step % 4u) != 0u) {
        lastDeferredSeq = seqId;
      } else {
        ctx.queue.markSeqCommitted(seqId);
        lastDeferredSeq = 0u;
      }
      {
        std::lock_guard lock(retireMutex);
        encodedHighSeq = seqId;
      }
      retireCv.notify_one();
    }
  });

  std::thread producerThread([&]() {
    std::mt19937_64 rng(0xdec0de1234ULL);
    std::uint64_t ringSeqToken = 0u;
    for (std::uint64_t tag = 1u; tag <= kTotal; ++tag) {
      // Periodically pause long enough for worker to enter Dekker sleep.
      if ((tag % 250u) == 0u) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      const std::uint32_t bytes = static_cast<std::uint32_t>(128u + (rng() % 512u));
      const std::byte fillByte = static_cast<std::byte>((tag * 19u) & 0xffu);
      const std::uint32_t idx =
          static_cast<std::uint32_t>(ringSeqToken % ctx.mem->header.slotCount);
      auto& slotMeta = ctx.mem->header.slots[idx];

      if (__atomic_load_n(&slotMeta.state, __ATOMIC_ACQUIRE) != 0u &&
          ringSeqToken > __atomic_load_n(&ctx.mem->header.consumerSeq, __ATOMIC_ACQUIRE)) {
        ingest(true);
        ctx.queue.notifyConsumer();
      }
      if (__atomic_load_n(&slotMeta.state, __ATOMIC_ACQUIRE) == 0u) {
        std::byte* slotPtr =
            ctx.mem->arena.data() + static_cast<std::size_t>(idx) * ctx.mem->slotCapacity;
        std::memset(slotPtr, static_cast<int>(fillByte), bytes);
        std::memcpy(slotPtr, &tag, sizeof(tag));

        const std::uint64_t nextSeq = ++ringSeqToken;
        slotMeta.byteSize = bytes;
        slotMeta.recordCount = 1u;
        slotMeta.seqToken = nextSeq;
        __atomic_store_n(&slotMeta.state, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&ctx.mem->header.producerSeq, nextSeq, __ATOMIC_SEQ_CST);

        const bool sleeping =
            __atomic_load_n(&ctx.mem->header.consumerSleeping, __ATOMIC_SEQ_CST) != 0u;
        const bool explicitBarrier = (tag % 311u) == 0u;
        if (sleeping || explicitBarrier) {
          if (sleeping) ctx.doorbellWakes.fetch_add(1u, std::memory_order_relaxed);
          if (explicitBarrier) ctx.barrierIngests.fetch_add(1u, std::memory_order_relaxed);
          require(ingest(true), "barrier/doorbell ingest failed");
          ctx.queue.notifyConsumer();
        } else {
          ctx.eventlessSubmitted.fetch_add(1u, std::memory_order_relaxed);
        }
      } else {
        // Fallback preserves strict FIFO by ingesting pending shared slots first.
        require(ingest(true), "fallback pre-ingest failed");
        ValidatedWireChunk chunk;
        while (ctx.fallbackPool.tryAcquire(bytes, chunk.slab) != SlabAcquireStatus::Acquired) {
          ctx.fallbackPool.waitForFreeSlot(std::chrono::milliseconds(1));
        }
        std::memset(chunk.slab.data(), static_cast<int>(fillByte), bytes);
        std::memcpy(chunk.slab.data(), &tag, sizeof(tag));
        chunk.recordCount = 1u;
        require(ctx.queue.enqueueWireChunk(std::move(chunk), true), "fallback enqueue failed");
        ctx.fallbackSubmitted.fetch_add(1u, std::memory_order_relaxed);
      }
    }
    require(ingest(true), "final barrier ingest failed");
    ctx.queue.notifyConsumer();
    require(ctx.queue.waitDrained(), "waitDrained failed");
    ctx.queue.clearSharedCommandIngestCallback();
    ctx.queue.requestShutdown();
  });

  producerThread.join();
  workerThread.join();
  {
    std::lock_guard lock(retireMutex);
    workerDone = true;
  }
  retireCv.notify_all();
  gpuRetireThread.join();

  require(ctx.verifiedCount.load(std::memory_order_acquire) == kTotal,
          "not all eventless chunks were decoded");
  require(ctx.eventlessSubmitted.load(std::memory_order_relaxed) > 0u,
          "expected eventless doorbell-skipped submissions");
  for (std::size_t i = 0u; i < D9C_SHARED_COMMAND_RING_SLOTS; ++i) {
    require(__atomic_load_n(&ctx.mem->header.slots[i].state, __ATOMIC_ACQUIRE) == 0u,
            "shared command slot leaked after eventless/Dekker drain");
  }
  std::printf(
      "shared_command_ring_prop_spec (Dekker/eventless): %u chunks passed "
      "(eventless=%llu wakes=%llu barriers=%llu fallback=%llu)\n",
      kTotal, static_cast<unsigned long long>(ctx.eventlessSubmitted.load()),
      static_cast<unsigned long long>(ctx.doorbellWakes.load()),
      static_cast<unsigned long long>(ctx.barrierIngests.load()),
      static_cast<unsigned long long>(ctx.fallbackSubmitted.load()));
}

void testZeroCrossingFlushAndCompletedPresentOrdinal() {
  auto mem = std::make_shared<SharedRingMem>();
  mem->header.slotCount = D9C_SHARED_COMMAND_RING_SLOTS;
  mem->header.slotCapacity = mem->slotCapacity;
  mem->arena.resize(static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOTS) * mem->slotCapacity);

  DirectEncodeQueue queue;
  std::mutex ingestMutex;

  auto ingest = [&]() -> bool {
    std::lock_guard lock(ingestMutex);
    bool any = false;
    while (true) {
      const std::uint64_t cons = __atomic_load_n(&mem->header.consumerSeq, __ATOMIC_ACQUIRE);
      const std::uint64_t prod = __atomic_load_n(&mem->header.producerSeq, __ATOMIC_ACQUIRE);
      if (cons >= prod) break;
      const std::uint32_t idx = static_cast<std::uint32_t>(cons % D9C_SHARED_COMMAND_RING_SLOTS);
      auto& slotMeta = mem->header.slots[idx];
      require(__atomic_load_n(&slotMeta.state, __ATOMIC_ACQUIRE) == 1u,
              "expected Submitted slot in zero-crossing flush test");
      std::byte* slotPtr = mem->arena.data() + idx * mem->slotCapacity;
      __atomic_store_n(&slotMeta.state, 2u, __ATOMIC_RELEASE);
      ValidatedWireChunk chunk;
      chunk.slab = DirectWireSlab::adoptExternal(slotPtr, slotMeta.byteSize, mem->slotCapacity, idx,
                                                 &releaseRingSlot, mem.get());
      chunk.recordCount = 1u;
      require(queue.enqueueWireChunk(std::move(chunk), true),
              "enqueueWireChunk failed in zero-crossing flush test");
      __atomic_store_n(&mem->header.consumerSeq, cons + 1u, __ATOMIC_RELEASE);
      any = true;
    }
    return any;
  };
  auto ingestThunk = [](void* raw) noexcept -> bool {
    return (*static_cast<decltype(ingest)*>(raw))();
  };
  queue.setSharedCommandIngestCallback(ingestThunk, &ingest, &mem->header);

  // Verify completedPresentOrdinal monotonic mirroring into shared header.
  queue.publishCompletedPresentOrdinal(7u);
  require(__atomic_load_n(&mem->header.completedPresentOrdinal, __ATOMIC_ACQUIRE) == 7u,
          "completedPresentOrdinal did not publish 7");
  queue.publishCompletedPresentOrdinal(3u);
  require(__atomic_load_n(&mem->header.completedPresentOrdinal, __ATOMIC_ACQUIRE) == 7u,
          "completedPresentOrdinal regressed on stale ordinal");
  queue.publishCompletedPresentOrdinal(12u);
  require(__atomic_load_n(&mem->header.completedPresentOrdinal, __ATOMIC_ACQUIRE) == 12u,
          "completedPresentOrdinal did not advance to 12");

  // Publish 1 chunk via shared ring and let worker encode it into an open deferred CB.
  std::atomic<bool> chunkEncoded{false};
  std::atomic<bool> flushObserved{false};
  std::thread worker([&]() {
    DirectQueueItem item;
    require(queue.dequeueNext(item, true), "worker dequeueNext failed");
    auto* chunk = std::get_if<ValidatedWireChunk>(&item.payload);
    require(chunk != nullptr, "expected ValidatedWireChunk");
    const std::uint64_t seqId = chunk->chunkSeqId;
    DirectWireCompletionRecord rec;
    require(chunk->splitForCompletion(rec), "splitForCompletion failed");
    require(queue.recordPendingCompletion(std::move(rec)), "recordPendingCompletion failed");
    require(queue.markItemEncoded(item.fifoOrdinal), "markItemEncoded failed");
    chunkEncoded.store(true, std::memory_order_release);

    // Wait in deferred mode with a long timeout (2s): zero-crossing flush MUST
    // wake us promptly as DequeueStatus::FlushRequested, not Timeout.
    const auto t0 = std::chrono::steady_clock::now();
    const auto status =
        queue.dequeueNextWireChunkForDeferred(item, std::chrono::milliseconds(2000), seqId);
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();
    require(status == DequeueStatus::FlushRequested,
            "zero-crossing requestedFlushProducerSeq did not return FlushRequested");
    require(elapsedMs < 1500, "zero-crossing flush timed out instead of waking promptly");
    queue.markSeqCommitted(seqId);
    require(queue.advanceWaterlineAndRetire(seqId, 0u), "retire failed");
    flushObserved.store(true, std::memory_order_release);
  });

  // Producer publishes chunk #1.
  std::byte* slot0 = mem->arena.data();
  std::memset(slot0, 0x33, 128u);
  mem->header.slots[0].byteSize = 128u;
  mem->header.slots[0].seqToken = 1u;
  __atomic_store_n(&mem->header.slots[0].state, 1u, __ATOMIC_RELEASE);
  __atomic_store_n(&mem->header.producerSeq, 1u, __ATOMIC_SEQ_CST);
  if (__atomic_load_n(&mem->header.consumerSleeping, __ATOMIC_SEQ_CST) != 0u) {
    queue.notifyConsumer();
  }

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (!chunkEncoded.load(std::memory_order_acquire) ||
         !__atomic_load_n(&mem->header.consumerSleeping, __ATOMIC_SEQ_CST)) {
    require(std::chrono::steady_clock::now() < deadline, "worker did not reach deferred sleep");
    std::this_thread::yield();
  }
  // Acquire the queue mutex once so the worker has completed its final
  // ring recheck and released the mutex inside the predicate wait.
  (void)queue.progress();

  // Issue zero-crossing flush for producerSeq == 1 (ring doorbell only if sleeping).
  __atomic_store_n(&mem->header.requestedFlushProducerSeq, 1u, __ATOMIC_SEQ_CST);
  if (__atomic_load_n(&mem->header.consumerSleeping, __ATOMIC_SEQ_CST) != 0u) {
    queue.notifyConsumer();
  }

  worker.join();
  require(flushObserved.load(std::memory_order_acquire),
          "worker did not observe zero-crossing flush");
  queue.clearSharedCommandIngestCallback();
  queue.requestShutdown();
  std::printf("shared_command_ring_prop_spec (zero-crossing flush & present ordinal): PASSED\n");
}

void testPreserveSlabOnQueueRejectAndRetry() {
  // Regression for A7-P0-D2: non-blocking QueueRejected must keep the adopted
  // ring slab alive (slot state == 2) so PE cannot reuse the slot, and a
  // subsequent retry must admit the preserved chunk without re-adoption.
  auto mem = std::make_shared<SharedRingMem>();
  mem->header.slotCount = D9C_SHARED_COMMAND_RING_SLOTS;
  mem->header.slotCapacity = mem->slotCapacity;
  mem->arena.resize(static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOTS) * mem->slotCapacity);

  DirectEncodeQueue queue(/*maxItems=*/1u, /*maxBytes=*/1024u * 1024u);

  // Fill the single queue slot with chunk 0.
  std::byte* slot0 = mem->arena.data();
  std::memset(slot0, 0x11, 64u);
  __atomic_store_n(&mem->header.slots[0].state, 2u, __ATOMIC_RELEASE);
  ValidatedWireChunk chunk0;
  chunk0.slab = DirectWireSlab::adoptExternal(slot0, 64u, mem->slotCapacity, 0u,
                                              &releaseRingSlotCas, mem.get());
  require(queue.enqueueWireChunkPreserve(chunk0, false), "first chunk must admit");

  // Second chunk hits non-blocking QueueRejected: slab must stay owned (state == 2).
  std::byte* slot1 = mem->arena.data() + mem->slotCapacity;
  std::memset(slot1, 0x22, 64u);
  __atomic_store_n(&mem->header.slots[1].state, 2u, __ATOMIC_RELEASE);
  ValidatedWireChunk chunk1;
  chunk1.slab = DirectWireSlab::adoptExternal(slot1, 64u, mem->slotCapacity, 1u,
                                              &releaseRingSlotCas, mem.get());
  require(!queue.enqueueWireChunkPreserve(chunk1, false),
          "second chunk must reject while queue is full");
  require(!chunk1.slab.empty(), "rejected chunk must preserve adopted slab");
  require(__atomic_load_n(&mem->header.slots[1].state, __ATOMIC_ACQUIRE) == 2u,
          "rejected chunk must NOT prematurely release ring slot state to 0");

  // Drain chunk 0 to free room, then retry chunk 1 directly.
  DirectQueueItem item;
  require(queue.dequeueNext(item, false), "dequeue chunk 0");
  auto* w0 = std::get_if<ValidatedWireChunk>(&item.payload);
  require(w0 != nullptr, "expected chunk 0");
  DirectWireCompletionRecord rec0;
  require(w0->splitForCompletion(rec0), "split chunk 0");
  const std::uint64_t seq0 = rec0.chunkSeqId;
  require(queue.recordPendingCompletion(std::move(rec0)), "record chunk 0 completion");
  require(queue.markItemEncoded(item.fifoOrdinal), "mark chunk 0 encoded");

  require(queue.enqueueWireChunkPreserve(chunk1, false),
          "retrying preserved chunk after room frees must succeed");
  require(chunk1.slab.empty(), "accepted retry must transfer slab ownership");
  require(__atomic_load_n(&mem->header.slots[1].state, __ATOMIC_ACQUIRE) == 2u,
          "admitted chunk 1 must remain protected until GPU retire");

  require(queue.dequeueNext(item, false), "dequeue chunk 1");
  auto* w1 = std::get_if<ValidatedWireChunk>(&item.payload);
  require(w1 != nullptr && w1->slab.data()[0] == std::byte{0x22}, "chunk 1 payload intact");
  require(__atomic_load_n(&mem->header.slots[1].state, __ATOMIC_ACQUIRE) == 2u,
          "slot 1 still protected while chunk 1 is being decoded");
  DirectWireCompletionRecord rec1;
  require(w1->splitForCompletion(rec1), "split chunk 1");
  const std::uint64_t seq1 = rec1.chunkSeqId;
  require(queue.recordPendingCompletion(std::move(rec1)), "record chunk 1 completion");
  require(queue.markItemEncoded(item.fifoOrdinal), "mark chunk 1 encoded");
  require(queue.advanceWaterlineAndRetire(seq0, 0u), "retire chunk 0");
  require(__atomic_load_n(&mem->header.slots[0].state, __ATOMIC_ACQUIRE) == 0u,
          "slot 0 released after decode/retire");
  require(queue.advanceWaterlineAndRetire(seq1, 0u), "retire chunk 1");
  require(__atomic_load_n(&mem->header.slots[1].state, __ATOMIC_ACQUIRE) == 0u,
          "slot 1 released after decode/retire");
  queue.requestShutdown();
  std::printf("shared_command_ring_prop_spec (preserve slab on QueueRejected retry): PASSED\n");
}

}  // namespace

int main() {
  testAdoptExternalZeroCopyAndRelease();
  testRaiiRollbackOnRejection();
  testSinglePassValidatedDecodeEquivalence();
  testSpscStressAndFallback();
  testEventlessDoorbellAndDekkerStress();
  testZeroCrossingFlushAndCompletedPresentOrdinal();
  testPreserveSlabOnQueueRejectAndRetry();
  return 0;
}
