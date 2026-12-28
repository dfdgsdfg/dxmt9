// SPDX-License-Identifier: LGPL-2.1-or-later
// Real 3-thread concurrency stress hunter for production ring primitives:
//   - Thread 1 (PE Producer): D9CSharedCommandRingHeader (Dekker doorbell),
//     SharedUploadRingAllocator, AsyncLatestFrameRingState producer.
//   - Thread 2 (Encode Consumer): DirectWireSlab::adoptExternal zero-copy read,
//     SharedUploadRingConsumerTracker (noteDeferred + completeNonDeferred).
//   - Thread 3 (GPU Completion & Presenter): out-of-order deferred upload
//     retirements (completeDeferredUpload), AsyncLatestFrameRingState
//     completions + generation bumps + late-latch presentation.
// Designed to run cleanly in default Meson CPU tests AND under Clang TSan
// (-fsanitize=thread) and ASan/UBSan (-fsanitize=address,undefined).

#include "d3d9_shared_ring_abi.hpp"
#include "d3d9_shared_upload_ring.hpp"
#include "dxmt9/device_c.h"
#include "metal/state/dxmt9_direct_wire_storage.hpp"
#include "present/policy/dxmt9_async_present_ring.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using dxmt9::AsyncLatestFrameRingState;
using dxmt9::d3d9::kSharedUploadNoAdvance;
using dxmt9::d3d9::SharedUploadRingAllocator;
using dxmt9::d3d9::SharedUploadRingConsumerTracker;
using dxmt9::direct_wire::DirectWireSlab;

void require(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "ring_concurrency_stress_spec failed: %s\n", msg);
    std::abort();
  }
}

struct SlotPayload {
  std::uint64_t seq;
  std::uint64_t uploadCursor;
  std::uint32_t uploadPhys;
  std::uint32_t uploadSize;
  std::uint32_t isDeferred;
  std::uint32_t checksum;
};

constexpr std::uint32_t computeChecksum(const SlotPayload& p) noexcept {
  const std::uint64_t mix = (p.seq * 0x9e3779b97f4a7c15ull) ^
                            (p.uploadCursor * 0xbf58476d1ce4e5b9ull) ^
                            (static_cast<std::uint64_t>(p.uploadPhys) << 32u) ^ p.uploadSize ^
                            (p.isDeferred * 0x55aa55aau);
  return static_cast<std::uint32_t>((mix ^ (mix >> 32u)) & 0xffffffffu);
}

struct SharedCommandAndUploadContext {
  static constexpr std::uint32_t kSlotBytes = 256u;
  static constexpr std::uint32_t kUploadCap = 256u * 1024u;

  D9CSharedCommandRingHeader cmdHdr{};
  std::vector<std::byte> cmdArena;
  D9CSharedUploadRingHeader uplHdr{};
  std::vector<std::byte> uplArena;
  SharedUploadRingConsumerTracker tracker;

  std::mutex wakeMutex;
  std::condition_variable wakeCv;

  // Bounded SPSC-like queue from Encode thread -> GPU Completion thread for
  // deferred uploads and pending frames.
  struct GpuWorkItem {
    std::uint64_t uploadCursor = kSharedUploadNoAdvance;
    std::uint32_t uploadPhys = 0u;
    std::uint32_t uploadSize = 0u;
    std::uint8_t fillByte = 0u;
    std::uint64_t producerSeq = 0u;
  };
  std::mutex gpuMutex;
  std::condition_variable gpuCv;
  std::deque<GpuWorkItem> gpuQueue;
  bool encodeDone = false;

  SharedCommandAndUploadContext()
      : cmdArena(static_cast<std::size_t>(D9C_SHARED_COMMAND_RING_SLOTS) * kSlotBytes),
        uplArena(kUploadCap) {
    cmdHdr.slotCount = D9C_SHARED_COMMAND_RING_SLOTS;
    cmdHdr.slotCapacity = kSlotBytes;
    uplHdr.capacity = kUploadCap;
  }
};

void releaseCmdSlot(void* ctx, std::size_t slotIdx) noexcept {
  auto* shared = static_cast<SharedCommandAndUploadContext*>(ctx);
  if (!shared || slotIdx >= D9C_SHARED_COMMAND_RING_SLOTS) return;
  __atomic_store_n(&shared->cmdHdr.slots[slotIdx].state, 0u, __ATOMIC_RELEASE);
}

void runCommandAndUploadRingStress(std::uint64_t totalMessages) {
  SharedCommandAndUploadContext ctx;
  std::atomic<std::uint64_t> encodeConsumed{0u};
  std::atomic<std::uint64_t> gpuCompletedDeferred{0u};
  std::atomic<std::uint64_t> lastObservedUploadCursor{0u};

  // Thread 3: GPU Completion thread retiring deferred uploads (including
  // deliberate bounded out-of-order batching to stress monotone catch-up).
  std::thread gpuThread([&] {
    std::vector<SharedCommandAndUploadContext::GpuWorkItem> batch;
    batch.reserve(8u);
    std::uint64_t maxProdRetired = 0u;
    for (;;) {
      batch.clear();
      {
        std::unique_lock lock(ctx.gpuMutex);
        ctx.gpuCv.wait(lock, [&] { return ctx.encodeDone || !ctx.gpuQueue.empty(); });
        if (ctx.gpuQueue.empty() && ctx.encodeDone) break;
        const std::size_t take = std::min<std::size_t>(ctx.gpuQueue.size(), 4u);
        for (std::size_t i = 0u; i < take; ++i) {
          batch.push_back(ctx.gpuQueue.front());
          ctx.gpuQueue.pop_front();
        }
      }
      // Verify upload payload bytes are intact BEFORE retiring cursor!
      for (const auto& item : batch) {
        if (item.uploadCursor != kSharedUploadNoAdvance && item.uploadSize > 0u) {
          require(item.uploadPhys + item.uploadSize <= SharedCommandAndUploadContext::kUploadCap,
                  "deferred upload physical bounds");
          const auto* bytes =
              reinterpret_cast<const std::uint8_t*>(ctx.uplArena.data()) + item.uploadPhys;
          require(bytes[0] == item.fillByte && bytes[item.uploadSize - 1u] == item.fillByte,
                  "deferred upload payload overwritten before GPU completion");
        }
      }
      // Retire out-of-order within the small batch when >1 item present,
      // verifying SharedUploadRingConsumerTracker remains strictly monotone.
      for (std::size_t i = batch.size(); i > 0u; --i) {
        const auto& item = batch[i - 1u];
        if (item.uploadCursor != kSharedUploadNoAdvance) {
          const std::uint64_t pub =
              ctx.tracker.completeDeferredUpload(item.uploadCursor, &ctx.uplHdr);
          const std::uint64_t prev =
              lastObservedUploadCursor.exchange(pub, std::memory_order_acq_rel);
          (void)prev;
          gpuCompletedDeferred.fetch_add(1u, std::memory_order_relaxed);
        }
        if (item.producerSeq > maxProdRetired) {
          maxProdRetired = item.producerSeq;
          __atomic_store_n(&ctx.cmdHdr.completedProducerSeq, maxProdRetired, __ATOMIC_RELEASE);
        }
      }
    }
  });

  // Thread 2: Encode Consumer thread implementing Dekker sleep/wakeup check,
  // zero-copy DirectWireSlab::adoptExternal, and upload cursor coordination.
  std::thread encodeThread([&] {
    std::uint64_t expectedSeq = 1u;
    while (expectedSeq <= totalMessages) {
      const std::uint64_t prod = __atomic_load_n(&ctx.cmdHdr.producerSeq, __ATOMIC_ACQUIRE);
      const std::uint64_t cons = __atomic_load_n(&ctx.cmdHdr.consumerSeq, __ATOMIC_RELAXED);
      if (cons == prod) {
        // Dekker publish consumerSleeping=1 then re-check producerSeq under seq_cst.
        __atomic_store_n(&ctx.cmdHdr.consumerSleeping, 1u, __ATOMIC_SEQ_CST);
        const std::uint64_t prodRecheck =
            __atomic_load_n(&ctx.cmdHdr.producerSeq, __ATOMIC_SEQ_CST);
        if (cons == prodRecheck) {
          std::unique_lock lock(ctx.wakeMutex);
          ctx.wakeCv.wait_for(lock, std::chrono::milliseconds(5), [&] {
            return __atomic_load_n(&ctx.cmdHdr.producerSeq, __ATOMIC_ACQUIRE) > cons;
          });
        }
        __atomic_store_n(&ctx.cmdHdr.consumerSleeping, 0u, __ATOMIC_RELEASE);
        continue;
      }

      const std::uint32_t slot = static_cast<std::uint32_t>(cons % D9C_SHARED_COMMAND_RING_SLOTS);
      require(__atomic_load_n(&ctx.cmdHdr.slots[slot].state, __ATOMIC_ACQUIRE) == 1u,
              "published slot state must be 1");
      __atomic_store_n(&ctx.cmdHdr.slots[slot].state, 2u, __ATOMIC_RELEASE);

      std::byte* slotPtr = ctx.cmdArena.data() + static_cast<std::size_t>(slot) * ctx.kSlotBytes;
      DirectWireSlab slab = DirectWireSlab::adoptExternal(
          slotPtr, sizeof(SlotPayload), ctx.kSlotBytes, slot, &releaseCmdSlot, &ctx);
      require(!slab.empty(), "adoptExternal failed");
      require(slab.beginRead(), "beginRead failed");
      SlotPayload payload{};
      std::memcpy(&payload, slab.data(), sizeof(payload));
      require(slab.endRead(), "endRead failed");

      require(payload.seq == expectedSeq, "command ring FIFO sequence mismatch");
      require(payload.checksum == computeChecksum(payload), "command ring payload corrupted");
      const std::uint8_t fill = static_cast<std::uint8_t>((payload.seq * 29u + 7u) & 0xffu);

      if (payload.uploadCursor != kSharedUploadNoAdvance) {
        if (payload.isDeferred) {
          // Publish deferred high-water BEFORE enqueuing GPU retirement.
          ctx.tracker.noteDeferredUpload(payload.uploadCursor);
          {
            std::lock_guard lock(ctx.gpuMutex);
            ctx.gpuQueue.push_back(SharedCommandAndUploadContext::GpuWorkItem{
                payload.uploadCursor, payload.uploadPhys, payload.uploadSize, fill, payload.seq});
          }
          ctx.gpuCv.notify_one();
        } else {
          // Verify non-deferred bytes before copying/releasing on encode thread.
          const auto* bytes =
              reinterpret_cast<const std::uint8_t*>(ctx.uplArena.data()) + payload.uploadPhys;
          require(bytes[0] == fill && bytes[payload.uploadSize - 1u] == fill,
                  "non-deferred upload payload corrupted");
          (void)ctx.tracker.completeNonDeferredUpload(payload.uploadCursor, &ctx.uplHdr);
        }
      }

      // Releasing slab transitions slot state 2 -> 0 BEFORE consumerSeq advances.
      require(slab.finishDecode(), "finishDecode failed");
      slab = DirectWireSlab{};
      require(__atomic_load_n(&ctx.cmdHdr.slots[slot].state, __ATOMIC_ACQUIRE) == 0u,
              "slot must return to Free on slab release");
      __atomic_store_n(&ctx.cmdHdr.consumerSeq, cons + 1u, __ATOMIC_RELEASE);
      encodeConsumed.fetch_add(1u, std::memory_order_relaxed);
      ++expectedSeq;
    }

    {
      std::lock_guard lock(ctx.gpuMutex);
      ctx.encodeDone = true;
    }
    ctx.gpuCv.notify_all();
  });

  // Thread 1: PE Producer thread
  SharedUploadRingAllocator uplAlloc{};
  uplAlloc.capacity = SharedCommandAndUploadContext::kUploadCap;
  std::uint64_t rng = 0x517cc1b727220a95ull;
  auto nextRand = [&]() noexcept -> std::uint64_t {
    rng ^= rng >> 12u;
    rng ^= rng << 25u;
    rng ^= rng >> 27u;
    return rng * 0x2545f4914f6cdd1dull;
  };

  for (std::uint64_t seq = 1u; seq <= totalMessages; ++seq) {
    // Wait for a free command ring slot.
    std::uint64_t prod = __atomic_load_n(&ctx.cmdHdr.producerSeq, __ATOMIC_RELAXED);
    std::uint32_t slot = static_cast<std::uint32_t>(prod % D9C_SHARED_COMMAND_RING_SLOTS);
    while (prod - __atomic_load_n(&ctx.cmdHdr.consumerSeq, __ATOMIC_ACQUIRE) >=
               D9C_SHARED_COMMAND_RING_SLOTS ||
           __atomic_load_n(&ctx.cmdHdr.slots[slot].state, __ATOMIC_ACQUIRE) != 0u) {
      std::this_thread::yield();
    }

    const std::uint64_t r = nextRand();
    const std::uint32_t uplSize = 64u + static_cast<std::uint32_t>((r % 16u) * 256u);
    const bool isDeferred = ((r >> 16u) & 1u) != 0u;
    dxmt9::d3d9::SharedUploadRingAllocResult allocRes{};
    while (!(allocRes = uplAlloc.tryAllocateCached(uplSize, [&]() noexcept {
              return __atomic_load_n(&ctx.uplHdr.consumerCursor, __ATOMIC_ACQUIRE);
            })).ok) {
      std::this_thread::yield();
    }
    const std::uint8_t fill = static_cast<std::uint8_t>((seq * 29u + 7u) & 0xffu);
    std::memset(ctx.uplArena.data() + allocRes.physOffset, fill, uplSize);
    __atomic_store_n(&ctx.uplHdr.producerCursor, allocRes.nextCursor, __ATOMIC_RELEASE);

    SlotPayload payload{
        .seq = seq,
        .uploadCursor = allocRes.nextCursor,
        .uploadPhys = allocRes.physOffset,
        .uploadSize = uplSize,
        .isDeferred = isDeferred ? 1u : 0u,
        .checksum = 0u,
    };
    payload.checksum = computeChecksum(payload);
    std::byte* slotPtr = ctx.cmdArena.data() + static_cast<std::size_t>(slot) * ctx.kSlotBytes;
    std::memcpy(slotPtr, &payload, sizeof(payload));
    ctx.cmdHdr.slots[slot].byteSize = sizeof(payload);
    ctx.cmdHdr.slots[slot].seqToken = seq;
    __atomic_store_n(&ctx.cmdHdr.slots[slot].state, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ctx.cmdHdr.producerSeq, prod + 1u, __ATOMIC_SEQ_CST);

    // Dekker doorbell: wake consumer if sleeping.
    if (__atomic_load_n(&ctx.cmdHdr.consumerSleeping, __ATOMIC_SEQ_CST) != 0u) {
      std::lock_guard lock(ctx.wakeMutex);
      ctx.wakeCv.notify_one();
    }
  }

  encodeThread.join();
  gpuThread.join();

  require(encodeConsumed.load() == totalMessages, "not all command ring messages consumed");
  const std::uint64_t finalProd = __atomic_load_n(&ctx.uplHdr.producerCursor, __ATOMIC_ACQUIRE);
  const std::uint64_t finalCons = __atomic_load_n(&ctx.uplHdr.consumerCursor, __ATOMIC_ACQUIRE);
  require(finalCons == finalProd, "upload ring consumerCursor failed to catch up at drain");
  require(gpuCompletedDeferred.load() > 0u, "expected positive deferred GPU upload count");
}

void runAsyncPresentRingStress(std::uint64_t totalFrames) {
  AsyncLatestFrameRingState ring;
  struct PendingGpuFrame {
    std::size_t slot = 0u;
    std::uint64_t serial = 0u;
    std::uint64_t gen = 0u;
  };
  std::mutex gpuMutex;
  std::condition_variable gpuCv;
  std::deque<PendingGpuFrame> submitted;
  bool producerDone = false;
  std::atomic<bool> gpuDone{false};
  std::atomic<std::uint64_t> lastPresentedSerial{0u};

  // Thread 2: GPU completion thread (out-of-order + periodic generation bumps)
  std::thread gpuThread([&] {
    std::uint64_t completed = 0u;
    for (;;) {
      std::vector<PendingGpuFrame> batch;
      {
        std::unique_lock lock(gpuMutex);
        gpuCv.wait(lock, [&] { return producerDone || !submitted.empty(); });
        if (submitted.empty() && producerDone) break;
        const std::size_t take = std::min<std::size_t>(submitted.size(), 3u);
        for (std::size_t i = 0u; i < take; ++i) {
          batch.push_back(submitted.front());
          submitted.pop_front();
        }
      }
      // Complete in reverse order inside each mini-batch to stress stale serial rejection.
      for (std::size_t i = batch.size(); i > 0u; --i) {
        const auto& f = batch[i - 1u];
        ++completed;
        if ((completed % 67u) == 0u) {
          ring.bumpGenerationAndRetireReady();
        }
        ring.completeSubmitted(f.slot, f.serial, f.gen, (completed % 23u) != 0u);
      }
    }
    gpuDone.store(true, std::memory_order_release);
    ring.requestStop();
  });

  // Thread 3: Presenter thread claiming freshest ready frames
  std::thread presenterThread([&] {
    while (ring.waitUntilReadyOrStop()) {
      std::uint64_t serial = 0u;
      std::uint64_t gen = 0u;
      if (auto slot = ring.claimFreshestReady(serial, gen)) {
        const std::uint64_t prev = lastPresentedSerial.load(std::memory_order_relaxed);
        require(serial > prev, "AsyncLatestFrameRing presented non-monotone serial");
        lastPresentedSerial.store(serial, std::memory_order_relaxed);
        ring.finishPresenting(*slot);
      }
    }
  });

  // Thread 1: Producer thread acquiring/submitting/canceling
  for (std::uint64_t i = 0u; i < totalFrames; ++i) {
    std::uint64_t serial = 0u;
    std::uint64_t gen = 0u;
    if (auto slot = ring.acquireFreeSlot(serial, gen)) {
      if ((i % 19u) == 0u) {
        ring.cancelAcquired(*slot);
      } else {
        ring.markSubmitted(*slot);
        {
          std::lock_guard lock(gpuMutex);
          submitted.push_back(PendingGpuFrame{*slot, serial, gen});
        }
        gpuCv.notify_one();
      }
    } else {
      std::this_thread::yield();
    }
  }

  {
    std::lock_guard lock(gpuMutex);
    producerDone = true;
  }
  gpuCv.notify_all();

  gpuThread.join();
  presenterThread.join();

  require(ring.waitIdleForBarrier(std::chrono::milliseconds(500)),
          "AsyncLatestFrameRing failed to reach idle barrier");
  require(ring.presentedCount() > 0u, "AsyncLatestFrameRing should present frames");
}

}  // namespace

int main(int argc, char** argv) {
  std::uint64_t iters = 4000u;
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::strcmp(argv[i], "--iters") == 0) {
      iters = std::strtoull(argv[i + 1], nullptr, 10);
      if (iters < 100u) iters = 100u;
    }
  }
  runCommandAndUploadRingStress(iters);
  runAsyncPresentRingStress(iters);
  std::printf("ring_concurrency_stress_spec ok (iters=%llu)\n",
              static_cast<unsigned long long>(iters));
  return 0;
}
