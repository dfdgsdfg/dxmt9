#include "provider/wire/device_c_common.hpp"
#include "metal/state/dxmt9_direct_encode_queue.hpp"
#include "com.hpp"
#include "dxmt9/core.hpp"

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <stdexcept>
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

using namespace dxmt9::core;
using namespace dxmt9::d3d9::devicec;
using namespace dxmt9::direct_wire;

void check(bool cond, const char* msg) {
  if (!cond) {
    throw std::runtime_error(msg);
  }
}

struct InlineCmd {
  enum class Kind : std::uint8_t { Draw, Blit };
  Kind kind = Kind::Draw;
  std::uint64_t expectedVer = 0;
  std::uint64_t stagingId = 0;
};

struct StagingOwner {
  std::atomic<bool> released{false};
  std::uint64_t id = 0;
  ~StagingOwner() { released.store(true, std::memory_order_release); }
};

struct TaskCtx {
  std::shared_ptr<TextureUploadSyncState> sync;
  std::atomic<std::uint64_t>* hostVer = nullptr;
  std::atomic<int>* concurrentHostRead = nullptr;
  std::atomic<bool>* stagingStillAliveCheck = nullptr;
  std::uint32_t subresource = 0;
  std::uint64_t expectedHostVer = 0;
  std::vector<InlineCmd>* activeCb = nullptr;
  std::vector<std::shared_ptr<StagingOwner>>* cbRetained = nullptr;
  std::uint64_t* nextStagingId = nullptr;
};

bool encodeFakeInlineBlit(void* encoderCtx, TextureHandle, std::uint32_t, std::uint32_t,
                          std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
                          const std::uint8_t*, std::size_t) noexcept {
  auto* t = static_cast<TaskCtx*>(encoderCtx);
  const std::uint64_t seen = t->hostVer->load(std::memory_order_acquire);
  if (seen != t->expectedHostVer) {
    t->concurrentHostRead->fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  const std::uint64_t id = ++(*t->nextStagingId);
  auto s = std::make_shared<StagingOwner>();
  s->id = id;
  t->cbRetained->push_back(std::move(s));
  t->activeCb->push_back(InlineCmd{InlineCmd::Kind::Blit, seen, id});
  return true;
}

bool inlineTaskFn(void* rawCtx, DirectInlineTextureEncodeFn encodeFn, void* encoderCtx) noexcept {
  auto* ctx = static_cast<TaskCtx*>(rawCtx);
  (void)encoderCtx;
  const std::uint8_t dummy[4]{1, 2, 3, 4};
  const bool ok = encodeFn(ctx, TextureHandle{1}, ctx->subresource, 1, 1, 1, 4, 4, dummy, 4);
  // Relock waiter is unblocked as soon as bytes are staged into immutable staging texture.
  ctx->sync->markCompleted(ctx->subresource);
  return ok;
}

bool nonInlineFallbackFn(void*) noexcept {
  return true;
}

void testDeferredDequeueAllowsInlineTasksOnly() {
  DirectEncodeQueue queue(16u, 8u * 1024u * 1024u);

  DirectTextureUploadTask inlineTask;
  inlineTask.applyFn = &nonInlineFallbackFn;
  inlineTask.inlineApplyFn = &inlineTaskFn;
  inlineTask.uploadBytes = 64u;
  check(queue.enqueueTextureUpload(std::move(inlineTask), false), "enqueue inline");

  DirectQueueItem out{};
  const auto statusInline = queue.dequeueNextWireChunkForDeferred(
      out, std::chrono::milliseconds(10), /*lastDeferredSeq=*/1u);
  check(statusInline == DequeueStatus::Item,
        "deferred dequeue admits inline-staged texture upload into open CB");
  queue.markItemEncoded(out.fifoOrdinal);

  DirectTextureUploadTask nonInlineTask;
  nonInlineTask.applyFn = &nonInlineFallbackFn;
  nonInlineTask.inlineApplyFn = nullptr;
  nonInlineTask.uploadBytes = 64u;
  check(queue.enqueueTextureUpload(std::move(nonInlineTask), false), "enqueue non-inline");

  const auto statusFallback = queue.dequeueNextWireChunkForDeferred(
      out, std::chrono::milliseconds(10), /*lastDeferredSeq=*/2u);
  check(statusFallback == DequeueStatus::FlushRequested,
        "deferred dequeue still flushes open CB for non-inline texture upload");
}

void testRandomizedInlineStagingOrderingAndRelockSafety() {
  constexpr std::uint32_t kSubs = 4u;
  DirectEncodeQueue queue(31u, 64u * 1024u * 1024u);
  auto sync = std::make_shared<TextureUploadSyncState>();
  std::array<std::atomic<std::uint64_t>, kSubs> hostVer{};
  std::atomic<int> concurrentHostRead{0};

  // Worker maintains open activeCb without GPU drain on upload.
  std::atomic<int> gpuErrors{0};
  std::atomic<bool> stopGpu{false};
  std::vector<InlineCmd> activeCb;
  std::vector<std::shared_ptr<StagingOwner>> activeCbRetained;
  std::uint64_t nextStagingId = 0;

  struct SubmittedCb {
    std::vector<InlineCmd> cmds;
    std::vector<std::shared_ptr<StagingOwner>> retained;
    std::uint64_t seq = 0;
  };
  std::mutex gpuMutex;
  std::vector<SubmittedCb> gpuQueue;

  std::thread gpuThread([&] {
    std::uint64_t gpuMemVer = 0;
    for (;;) {
      SubmittedCb batch;
      {
        std::lock_guard lock(gpuMutex);
        if (gpuQueue.empty()) {
          if (stopGpu.load(std::memory_order_acquire)) break;
        } else {
          batch = std::move(gpuQueue.front());
          gpuQueue.erase(gpuQueue.begin());
        }
      }
      if (batch.cmds.empty() && batch.seq == 0) {
        std::this_thread::yield();
        continue;
      }
      for (const auto& cmd : batch.cmds) {
        if (cmd.kind == InlineCmd::Kind::Blit) {
          bool found = false;
          for (const auto& owner : batch.retained) {
            if (owner && owner->id == cmd.stagingId &&
                !owner->released.load(std::memory_order_acquire)) {
              found = true;
              break;
            }
          }
          if (!found) gpuErrors.fetch_add(1, std::memory_order_relaxed);
          gpuMemVer = cmd.expectedVer;
        } else {
          if (gpuMemVer != cmd.expectedVer) {
            gpuErrors.fetch_add(1, std::memory_order_relaxed);
          }
        }
      }
      batch.retained.clear();
      if (batch.seq != 0) {
        queue.advanceWaterlineAndRetire(batch.seq, 0);
      }
    }
  });

  std::uint64_t gpuTimelineVer = 0;
  std::thread worker([&] {
    DirectQueueItem item{};
    std::uint64_t lastSeq = 0;
    auto commitActiveCb = [&](std::uint64_t seq) {
      if (activeCb.empty() && seq == 0) return;
      SubmittedCb sub;
      sub.cmds = std::move(activeCb);
      sub.retained = std::move(activeCbRetained);
      sub.seq = seq;
      activeCb.clear();
      activeCbRetained.clear();
      std::lock_guard lock(gpuMutex);
      gpuQueue.push_back(std::move(sub));
    };

    while (queue.dequeueNext(item, true)) {
      if (auto* texUpload = std::get_if<DirectTextureUploadTask>(&item.payload)) {
        require(texUpload->inlineApplyFn);
        const bool ok = texUpload->inlineApplyFn(texUpload->applyCtx, &encodeFakeInlineBlit,
                                                 texUpload->applyCtx);
        require(ok);
        if (!activeCb.empty()) {
          gpuTimelineVer = activeCb.back().expectedVer;
        }
        queue.markItemEncoded(item.fifoOrdinal);
      } else if (auto* chunk = std::get_if<ValidatedWireChunk>(&item.payload)) {
        const std::uint64_t drawVer = chunk->recordCount;
        require(drawVer == gpuTimelineVer);
        activeCb.push_back(InlineCmd{InlineCmd::Kind::Draw, drawVer, 0});
        DirectWireCompletionRecord comp{};
        const std::uint64_t seq = chunk->chunkSeqId;
        require(chunk->splitForCompletion(comp));
        require(queue.recordPendingCompletion(std::move(comp)));
        lastSeq = seq;
        if ((seq % 3u) == 0u) {
          commitActiveCb(seq);
          queue.markSeqCommitted(seq);
        }
        queue.markItemEncoded(item.fifoOrdinal);
      }
    }
    commitActiveCb(lastSeq);
  });

  std::mt19937 rng(20261210u);
  for (int iter = 0; iter < 400; ++iter) {
    if ((rng() % 2u) == 0u) {
      sync->waitSubresource(0u);
      const std::uint64_t v = hostVer[0].fetch_add(1, std::memory_order_acq_rel) + 1u;
      sync->markPending(0u);
      auto owner = std::make_shared<TaskCtx>();
      owner->sync = sync;
      owner->hostVer = &hostVer[0];
      owner->concurrentHostRead = &concurrentHostRead;
      owner->subresource = 0u;
      owner->expectedHostVer = v;
      owner->activeCb = &activeCb;
      owner->cbRetained = &activeCbRetained;
      owner->nextStagingId = &nextStagingId;

      DirectTextureUploadTask t;
      t.applyFn = &nonInlineFallbackFn;
      t.inlineApplyFn = &inlineTaskFn;
      t.applyCtx = owner.get();
      t.stateOwner = owner;
      t.uploadBytes = 4u;
      check(queue.enqueueTextureUpload(std::move(t), true), "enqueue inline upload");
    } else {
      const std::uint64_t expected = hostVer[0].load(std::memory_order_acquire);
      auto* holder = new std::uint64_t(expected);
      ValidatedWireChunk chunk{};
      chunk.recordCount = static_cast<std::uint32_t>(expected);
      chunk.slab = DirectWireSlab::adoptExternal(
          reinterpret_cast<std::byte*>(holder), sizeof(std::uint64_t), sizeof(std::uint64_t), 0u,
          [](void* p, std::size_t) noexcept { delete static_cast<std::uint64_t*>(p); }, holder);
      if (!queue.enqueueWireChunk(std::move(chunk), true)) {
        queue.requestShutdown();
        worker.join();
        stopGpu.store(true, std::memory_order_release);
        gpuThread.join();
        check(false, "enqueue draw");
      }
    }
  }
  queue.requestFlush();
  check(queue.waitDrained(), "drain inline queue");
  queue.requestShutdown();
  worker.join();
  stopGpu.store(true, std::memory_order_release);
  gpuThread.join();

  check(concurrentHostRead.load(std::memory_order_acquire) == 0,
        "waitSubresource prevented host/staging race");
  check(gpuErrors.load(std::memory_order_acquire) == 0,
        "all draws observed exact timeline version and live retained staging");
}

void testShutdownUnblocksRelockWaiter() {
  DirectEncodeQueue queue(8u, 1024u * 1024u);
  auto state = std::make_shared<TaskCtx>();
  state->sync = std::make_shared<TextureUploadSyncState>();
  state->subresource = 1u;
  state->sync->markPending(1u);

  struct FailCleanup {
    std::shared_ptr<TaskCtx> ctx;
    ~FailCleanup() { ctx->sync->markCompleted(ctx->subresource); }
  };
  auto cleaner = std::make_shared<FailCleanup>();
  cleaner->ctx = state;
  DirectTextureUploadTask t;
  t.stateOwner = cleaner;
  t.applyFn = &nonInlineFallbackFn;
  t.inlineApplyFn = &inlineTaskFn;
  t.applyCtx = state.get();
  check(queue.enqueueTextureUpload(std::move(t), false), "enqueue pending");
  state.reset();
  cleaner.reset();
  queue.enterFailStop();
  queue.requestShutdown();
  // Drain clears ring and RAII releases pending mark without hanging.
  DirectQueueItem dropped{};
  while (queue.dequeueNext(dropped, false)) {
  }
  state = std::make_shared<TaskCtx>();
}

}  // namespace

int main() {
  try {
    testDeferredDequeueAllowsInlineTasksOnly();
    testRandomizedInlineStagingOrderingAndRelockSafety();
    testShutdownUnblocksRelockWaiter();
    std::printf("PASS: dxmt9-inline-texture-staging-prop-spec\n");
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
  }
}
