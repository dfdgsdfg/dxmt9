#include "dxmt9/device_c.h"
#include "dxmt9_direct_encode_queue.hpp"

#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <thread>
#include <type_traits>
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

using dxmt9::direct_wire::DirectBufferUploadCopy;
using dxmt9::direct_wire::DirectBufferUploadTask;
using dxmt9::direct_wire::DirectEncodeQueue;
using dxmt9::direct_wire::DirectQueueItem;
using dxmt9::direct_wire::DirectWireSlab;
using dxmt9::direct_wire::DirectWireSlabPool;
using dxmt9::direct_wire::ValidatedWireChunk;

}  // namespace

int main() {
  static_assert(!std::is_copy_constructible_v<DirectBufferUploadTask>);
  static_assert(std::is_nothrow_move_constructible_v<DirectBufferUploadTask>);
  static_assert(!std::is_copy_constructible_v<DirectQueueItem>);
  static_assert(std::is_nothrow_move_constructible_v<DirectQueueItem>);

  constexpr std::uint32_t kCapacity = 65536u;
  constexpr std::uint32_t kDestSize = 512u;

  std::vector<std::uint8_t> backingMem(sizeof(D9CSharedUploadRingHeader) + kCapacity, 0u);
  auto ringOwner = std::make_shared<int>(1);
  auto* hdr = reinterpret_cast<D9CSharedUploadRingHeader*>(backingMem.data());
  auto* ringData = backingMem.data() + sizeof(D9CSharedUploadRingHeader);
  hdr->capacity = kCapacity;
  hdr->consumerCursor = 0u;
  hdr->producerCursor = 0u;
  hdr->failStop = 0u;
  dxmt9::d3d9::SharedUploadRingConsumerTracker tracker;

  std::vector<std::uint8_t> gpuDest(kDestSize, 0u);
  std::vector<std::uint8_t> modelBuf(kDestSize, 0u);

  DirectWireSlabPool slabPool(64);
  DirectEncodeQueue queue(31, 4u * 1024u * 1024u);
  std::atomic<bool> workerFailed{false};
  std::atomic<std::uint32_t> drawsChecked{0u};

  std::thread worker([&]() {
    DirectQueueItem item;
    std::uint64_t expectedOrd = 1u;
    while (queue.dequeueNext(item, true)) {
      if (item.fifoOrdinal != expectedOrd++) {
        std::fprintf(stderr, "ORD mismatch got=%llu exp=%llu\n",
                     (unsigned long long)item.fifoOrdinal, (unsigned long long)(expectedOrd - 1));
        workerFailed.store(true);
        break;
      }
      if (auto* upload = std::get_if<DirectBufferUploadTask>(&item.payload)) {
        for (const auto& c : upload->copies) {
          require(c.srcOffset <= upload->ringCapacity);
          require(c.size <= upload->ringCapacity - c.srcOffset);
          if (c.size != 0u) {
            std::memcpy(c.dst, upload->ringData + c.srcOffset, c.size);
          }
        }
        if (upload->ringHeader &&
            upload->advanceConsumerCursor != dxmt9::d3d9::kSharedUploadNoAdvance) {
          tracker.completeNonDeferredUpload(upload->advanceConsumerCursor, upload->ringHeader);
        }
        if (!queue.markItemEncoded(item.fifoOrdinal)) {
          std::fprintf(stderr, "markItemEncoded failed for upload\n");
          workerFailed.store(true);
          break;
        }
      } else {
        auto& chunk = std::get<ValidatedWireChunk>(item.payload);
        require(chunk.slab.size() == kDestSize);
        if (std::memcmp(gpuDest.data(), chunk.slab.data(), kDestSize) != 0) {
          std::fprintf(stderr, "MEMCMP mismatch at draw seq=%llu checked=%u\n",
                       (unsigned long long)chunk.chunkSeqId, drawsChecked.load());
          workerFailed.store(true);
          break;
        }
        drawsChecked.fetch_add(1u, std::memory_order_release);
        const std::uint64_t seq = chunk.chunkSeqId;
        require(queue.markItemEncoded(item.fifoOrdinal));
        require(queue.advanceWaterlineAndRetire(seq, 0u));
      }
      item = DirectQueueItem{};
    }
  });

  std::mt19937_64 rng(0x501ad2uLL);
  dxmt9::d3d9::SharedUploadRingAllocator alloc{};
  alloc.capacity = kCapacity;
  struct PendingRange {
    std::uint32_t dstOff;
    std::uint32_t srcOff;
    std::uint32_t size;
  };
  std::vector<PendingRange> staged;
  bool holdActiveLock = false;
  bool needsConsumerAdvance = false;
  std::uint32_t heldOff = 0u;
  std::uint32_t heldDst = 0u;
  std::uint32_t heldSize = 0u;
  std::vector<std::uint8_t> heldBytes;

  auto flushStaged = [&](bool consumerCanAdvance) {
    if (staged.empty() && !(consumerCanAdvance && needsConsumerAdvance)) return;
    DirectBufferUploadTask task;
    task.ringOwner = ringOwner;
    task.ringHeader = hdr;
    task.consumerTracker = &tracker;
    task.ringData = ringData;
    task.ringCapacity = kCapacity;
    task.advanceConsumerCursor =
        consumerCanAdvance ? alloc.writeCursor : dxmt9::d3d9::kSharedUploadNoAdvance;
    for (const auto& s : staged) {
      task.copies.push_back(DirectBufferUploadCopy{
          .backingOwner = ringOwner,
          .dst = gpuDest.data() + s.dstOff,
          .srcOffset = s.srcOff,
          .size = s.size,
      });
      task.totalBytes += s.size;
    }
    staged.clear();
    needsConsumerAdvance = !consumerCanAdvance;
    require(queue.enqueueBufferUpload(std::move(task), true));
  };

  for (int step = 0; step < 300; ++step) {
    const std::uint32_t rawSize = 16u + static_cast<std::uint32_t>(rng() % 400u);
    const std::uint32_t allocSize = (rawSize + 15u) & ~15u;
    const std::uint32_t dstOff = static_cast<std::uint32_t>(rng() % (kDestSize - rawSize + 1u));

    auto loadConsumer = [&]() noexcept {
      return __atomic_load_n(&hdr->consumerCursor, __ATOMIC_ACQUIRE);
    };
    auto allocRes = alloc.tryAllocateCached(allocSize, loadConsumer);
    if (!allocRes.ok && !holdActiveLock) {
      if (!staged.empty() || needsConsumerAdvance) {
        flushStaged(true);
      }
      for (int spin = 0; spin < 10000; ++spin) {
        allocRes = alloc.tryAllocateCached(allocSize, loadConsumer);
        if (allocRes.ok) {
          break;
        }
        std::this_thread::yield();
      }
    }

    std::vector<std::uint8_t> pattern(rawSize);
    for (std::uint32_t i = 0; i < rawSize; ++i) {
      pattern[i] = static_cast<std::uint8_t>((step * 17u + i) & 0xffu);
    }
    if (!allocRes.ok) {
      // Simulate direct-lock fallback after draining staged writes up to date.
      if (holdActiveLock) {
        staged.push_back({heldDst, heldOff, heldSize});
        std::memcpy(modelBuf.data() + heldDst, heldBytes.data(), heldSize);
        holdActiveLock = false;
      }
      flushStaged(true);
      require(queue.waitDrained());
      std::memcpy(gpuDest.data() + dstOff, pattern.data(), rawSize);
      std::memcpy(modelBuf.data() + dstOff, pattern.data(), rawSize);
      continue;
    }

    const std::uint32_t off = allocRes.physOffset;
    require(off + allocSize <= kCapacity);
    std::memcpy(ringData + off, pattern.data(), rawSize);

    // Occasionally simulate flushing while an active lock is still open (passing 0xffffffffu)
    if (!holdActiveLock && (rng() % 7u) == 0u && !staged.empty()) {
      holdActiveLock = true;
      heldOff = off;
      heldDst = dstOff;
      heldSize = rawSize;
      heldBytes = pattern;
      flushStaged(false);
    } else {
      staged.push_back({dstOff, off, rawSize});
      std::memcpy(modelBuf.data() + dstOff, pattern.data(), rawSize);
    }

    if (holdActiveLock && (rng() % 3u) == 0u) {
      staged.push_back({heldDst, heldOff, heldSize});
      std::memcpy(modelBuf.data() + heldDst, heldBytes.data(), heldSize);
      holdActiveLock = false;
    }

    if (!holdActiveLock && (rng() % 4u) == 0u) {
      flushStaged(true);
      ValidatedWireChunk draw;
      auto slab = slabPool.tryAcquire(kDestSize);
      while (!slab) {
        slabPool.waitForFreeSlot(std::chrono::milliseconds(5));
        slab = slabPool.tryAcquire(kDestSize);
      }
      std::memcpy(slab->data(), modelBuf.data(), kDestSize);
      draw.slab = std::move(*slab);
      draw.recordCount = 1;
      require(queue.enqueueWireChunk(std::move(draw), true));
    }
  }

  if (holdActiveLock) {
    staged.push_back({heldDst, heldOff, heldSize});
    std::memcpy(modelBuf.data() + heldDst, heldBytes.data(), heldSize);
    holdActiveLock = false;
  }
  flushStaged(true);
  ValidatedWireChunk finalDraw;
  auto finalSlab = slabPool.tryAcquire(kDestSize);
  while (!finalSlab) {
    slabPool.waitForFreeSlot(std::chrono::milliseconds(5));
    finalSlab = slabPool.tryAcquire(kDestSize);
  }
  std::memcpy(finalSlab->data(), modelBuf.data(), kDestSize);
  finalDraw.slab = std::move(*finalSlab);
  finalDraw.recordCount = 1;
  require(queue.enqueueWireChunk(std::move(finalDraw), true));

  require(queue.waitDrained());
  queue.requestShutdown();
  worker.join();
  require(!workerFailed.load());
  require(drawsChecked.load() > 0u);
  require(std::memcmp(gpuDest.data(), modelBuf.data(), kDestSize) == 0);
  require(__atomic_load_n(&hdr->consumerCursor, __ATOMIC_ACQUIRE) == alloc.writeCursor);

  std::printf("shared_upload_ring_prop_spec: 300 trials, %u draws verified\n", drawsChecked.load());
  return 0;
}
