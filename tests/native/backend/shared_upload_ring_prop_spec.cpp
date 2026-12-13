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

bool tryAllocSharedRingAt(std::uint32_t writePos, std::uint32_t consumerPos, std::uint32_t capacity,
                          std::uint32_t allocSize, std::uint32_t gap, std::uint32_t& outOffset,
                          std::uint32_t& outNextWrite) noexcept {
  if (capacity == 0u || allocSize + gap >= capacity) {
    return false;
  }
  if (writePos >= consumerPos) {
    if ((consumerPos == 0u && writePos + allocSize + gap <= capacity) ||
        (consumerPos > 0u && writePos + allocSize < capacity)) {
      outOffset = writePos;
      outNextWrite = writePos + allocSize;
      return true;
    }
    if (consumerPos > 0u && writePos + allocSize == capacity) {
      outOffset = writePos;
      outNextWrite = 0u;
      return true;
    }
    if (allocSize + gap <= consumerPos) {
      outOffset = 0u;
      outNextWrite = allocSize;
      return true;
    }
    return false;
  }
  if (writePos + allocSize + gap <= consumerPos) {
    outOffset = writePos;
    outNextWrite = writePos + allocSize;
    return true;
  }
  return false;
}

}  // namespace

int main() {
  static_assert(!std::is_copy_constructible_v<DirectBufferUploadTask>);
  static_assert(std::is_nothrow_move_constructible_v<DirectBufferUploadTask>);
  static_assert(!std::is_copy_constructible_v<DirectQueueItem>);
  static_assert(std::is_nothrow_move_constructible_v<DirectQueueItem>);

  constexpr std::uint32_t kCapacity = 4096u;
  constexpr std::uint32_t kGap = 64u;
  constexpr std::uint32_t kDestSize = 512u;

  std::vector<std::uint8_t> backingMem(sizeof(D9CSharedUploadRingHeader) + kCapacity, 0u);
  auto ringOwner = std::make_shared<int>(1);
  auto* hdr = reinterpret_cast<D9CSharedUploadRingHeader*>(backingMem.data());
  auto* ringData = backingMem.data() + sizeof(D9CSharedUploadRingHeader);
  hdr->capacity = kCapacity;
  hdr->consumerOffset = 0u;
  hdr->producerOffset = 0u;
  hdr->failStop = 0u;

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
        if (upload->ringHeader && upload->advanceConsumerOffset < upload->ringCapacity) {
          __atomic_store_n(&upload->ringHeader->consumerOffset, upload->advanceConsumerOffset,
                           __ATOMIC_RELEASE);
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
  std::uint32_t writePos = 0u;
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
    task.ringData = ringData;
    task.ringCapacity = kCapacity;
    task.advanceConsumerOffset = consumerCanAdvance ? writePos : 0xffffffffu;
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

    std::uint32_t off = 0u;
    std::uint32_t nextW = 0u;
    bool acquired = false;
    std::uint32_t r = __atomic_load_n(&hdr->consumerOffset, __ATOMIC_ACQUIRE);
    if (tryAllocSharedRingAt(writePos, r, kCapacity, allocSize, kGap, off, nextW)) {
      acquired = true;
    } else if (!holdActiveLock) {
      if (!staged.empty() || needsConsumerAdvance) {
        flushStaged(true);
      }
      for (int spin = 0; spin < 10000; ++spin) {
        r = __atomic_load_n(&hdr->consumerOffset, __ATOMIC_ACQUIRE);
        if (tryAllocSharedRingAt(writePos, r, kCapacity, allocSize, kGap, off, nextW)) {
          acquired = true;
          break;
        }
        std::this_thread::yield();
      }
    }

    std::vector<std::uint8_t> pattern(rawSize);
    for (std::uint32_t i = 0; i < rawSize; ++i) {
      pattern[i] = static_cast<std::uint8_t>((step * 17u + i) & 0xffu);
    }
    if (!acquired) {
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

    require(nextW < kCapacity);
    std::memcpy(ringData + off, pattern.data(), rawSize);
    writePos = nextW;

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
  require(__atomic_load_n(&hdr->consumerOffset, __ATOMIC_ACQUIRE) == writePos);

  std::printf("shared_upload_ring_prop_spec: 300 trials, %u draws verified\n", drawsChecked.load());
  return 0;
}
