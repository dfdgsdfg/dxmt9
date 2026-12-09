#include "dxmt9_direct_encode_queue.hpp"
#include "dxmt9_direct_encode_state.hpp"
#include "dxmt9_direct_wire_storage.hpp"
#include "../d3d9/device_c_chunk_schema.hpp"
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
  mem->arena.resize(
      static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOTS) * mem->slotCapacity);

  constexpr std::size_t kSlot = 5u;
  std::byte* slotPtr = mem->arena.data() + kSlot * mem->slotCapacity;
  std::memset(slotPtr, 0x5a, 256u);
  __atomic_store_n(&mem->header.slots[kSlot].state, 1u, __ATOMIC_RELEASE);

  {
    ValidatedWireChunk chunk;
    chunk.chunkSeqId = 11u;
    chunk.slab = DirectWireSlab::adoptExternal(
        slotPtr, 256u, mem->slotCapacity, kSlot, &releaseRingSlot, mem.get(), mem);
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
  mem->arena.resize(
      static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOTS) * mem->slotCapacity);

  constexpr std::size_t kSlot = 12u;
  std::byte* slotPtr = mem->arena.data() + kSlot * mem->slotCapacity;
  __atomic_store_n(&mem->header.slots[kSlot].state, 1u, __ATOMIC_RELEASE);

  {
    DirectWireSlab unadmitted = DirectWireSlab::adoptExternal(
        slotPtr, 128u, mem->slotCapacity, kSlot, &releaseRingSlot, mem.get(), mem);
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
    h.sectionPayloadOffset =
        sizeof(h) +
        static_cast<std::uint32_t>(secs.size()) *
            sizeof(D9CCommandChunkWireSectionDesc);
    auto out = toBytes(h);
    out.resize(h.sectionPayloadOffset);
    for (std::size_t i = 0u; i < secs.size(); ++i) {
      while (out.size() % 4u != 0u) out.push_back(std::byte{});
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

  require(refState.applySparseSections(p, handles, false),
          "2-pass applySparseSections failed");
  require(fastState.applyValidatedSparseSections(p, handles, false),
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
  mem->arena.resize(
      static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOTS) * mem->slotCapacity);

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
      const std::uint32_t payloadLen =
          static_cast<std::uint32_t>(128u + (rng() % 1024u));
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

        chunk.slab = DirectWireSlab::adoptExternal(
            slotPtr, payloadLen, mem->slotCapacity, claimed,
            &releaseRingSlot, mem.get(), mem);
        sharedUsed.fetch_add(1u, std::memory_order_relaxed);
      } else {
        while (fallbackPool.tryAcquire(payloadLen, chunk.slab) !=
               SlabAcquireStatus::Acquired) {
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
      require(queue.recordPendingCompletion(std::move(rec)),
              "recordPendingCompletion failed");
      require(queue.markItemEncoded(item.fifoOrdinal), "markItemEncoded failed");
      require(queue.advanceWaterlineAndRetire(seqId, 0u),
              "advanceWaterlineAndRetire failed");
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
  std::printf(
      "shared_command_ring_prop_spec: %u chunks passed (shared=%llu fallback=%llu)\n",
      kTotalChunks,
      static_cast<unsigned long long>(sharedUsed.load()),
      static_cast<unsigned long long>(fallbackUsed.load()));
}

}  // namespace

int main() {
  testAdoptExternalZeroCopyAndRelease();
  testRaiiRollbackOnRejection();
  testSinglePassValidatedDecodeEquivalence();
  testSpscStressAndFallback();
  return 0;
}
