#include "provider/wire/device_c_common.hpp"
#include "metal/state/dxmt9_direct_encode_queue.hpp"
#include "com.hpp"
#include "dxmt9/core.hpp"

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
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

using namespace dxmt9::core;
using namespace dxmt9::d3d9::devicec;
using namespace dxmt9::direct_wire;

constexpr std::uint32_t kNumSubresources = 8u;
constexpr std::uint32_t kDrawMagic = 0x52445739u;

struct DrawPayload {
  std::uint32_t magic = kDrawMagic;
  std::uint32_t subresource = 0u;
  std::uint64_t expectedVersion = 0u;
};

struct OffloadSimState {
  std::shared_ptr<TextureUploadSyncState> sync = std::make_shared<TextureUploadSyncState>();
  std::atomic<int> liveShadows{0};
  std::atomic<int> peakShadows{0};
  std::atomic<int> concurrentRaceCount{0};
  std::atomic<int> staleDrawCount{0};
  std::array<std::atomic<int>, kNumSubresources> activeWriter{};
  std::array<std::uint64_t, kNumSubresources> shadowVersion{};
  std::array<std::uint64_t, kNumSubresources> gpuVersion{};
};

struct SimTaskContext {
  OffloadSimState* sim = nullptr;
  std::uint32_t subresource = 0u;
  std::uint64_t version = 0u;
  bool holdsShadow = false;
  bool completed = false;

  void releaseOnce() noexcept {
    if (holdsShadow && sim) {
      holdsShadow = false;
      sim->liveShadows.fetch_sub(1, std::memory_order_release);
    }
    if (!completed && sim) {
      completed = true;
      sim->sync->markCompleted(subresource);
    }
  }

  ~SimTaskContext() { releaseOnce(); }
};

bool runSimUploadTask(void* rawCtx) noexcept {
  auto* ctx = static_cast<SimTaskContext*>(rawCtx);
  auto* sim = ctx->sim;
  const std::uint32_t sub = ctx->subresource;
  if (sim->activeWriter[sub].fetch_add(1, std::memory_order_acq_rel) != 0) {
    sim->concurrentRaceCount.fetch_add(1, std::memory_order_relaxed);
  }
  require(sim->shadowVersion[sub] == ctx->version);
  sim->gpuVersion[sub] = ctx->version;
  sim->activeWriter[sub].fetch_sub(1, std::memory_order_release);
  ctx->releaseOnce();
  return true;
}

void updatePeak(std::atomic<int>& peak, int current) noexcept {
  int prev = peak.load(std::memory_order_relaxed);
  while (current > prev && !peak.compare_exchange_weak(prev, current, std::memory_order_relaxed)) {
  }
}

void testConcurrentFifoAndPerSubresourceBarrier() {
  OffloadSimState sim{};
  DirectEncodeQueue queue(31u, 64u * 1024u * 1024u);

  std::thread worker([&] {
    DirectQueueItem item{};
    while (queue.dequeueNext(item, /*waitIfEmpty=*/true)) {
      if (auto* texUpload = std::get_if<DirectTextureUploadTask>(&item.payload)) {
        const bool ok = texUpload->applyFn && texUpload->applyFn(texUpload->applyCtx);
        require(ok);
      } else if (auto* chunk = std::get_if<ValidatedWireChunk>(&item.payload)) {
        require(chunk->slab.size() == sizeof(DrawPayload));
        DrawPayload draw{};
        std::memcpy(&draw, chunk->slab.data(), sizeof(draw));
        require(draw.magic == kDrawMagic);
        require(draw.subresource < kNumSubresources);
        if (sim.gpuVersion[draw.subresource] < draw.expectedVersion) {
          sim.staleDrawCount.fetch_add(1, std::memory_order_relaxed);
        }
      }
      require(queue.markItemEncoded(item.fifoOrdinal));
      item.payload = ValidatedWireChunk{};
    }
  });

  std::array<std::uint64_t, kNumSubresources> cpuEpoch{};
  std::mt19937_64 rng(0x50424533u);

  for (int step = 0; step < 2000; ++step) {
    const std::uint32_t sub = static_cast<std::uint32_t>(rng() % kNumSubresources);
    if ((rng() % 3u) != 0u) {
      // Lock -> Write -> UnlockOffload
      sim.sync->waitSubresource(sub);
      if (sim.activeWriter[sub].fetch_add(1, std::memory_order_acq_rel) != 0) {
        sim.concurrentRaceCount.fetch_add(1, std::memory_order_relaxed);
      }
      const int curLive = sim.liveShadows.fetch_add(1, std::memory_order_acq_rel) + 1;
      updatePeak(sim.peakShadows, curLive);
      const std::uint64_t nextVer = ++cpuEpoch[sub];
      sim.shadowVersion[sub] = nextVer;
      sim.activeWriter[sub].fetch_sub(1, std::memory_order_release);

      auto taskCtx = std::make_shared<SimTaskContext>();
      taskCtx->sim = &sim;
      taskCtx->subresource = sub;
      taskCtx->version = nextVer;
      taskCtx->holdsShadow = true;

      sim.sync->markPending(sub);
      DirectTextureUploadTask task{};
      task.stateOwner = taskCtx;
      task.applyFn = &runSimUploadTask;
      task.applyCtx = taskCtx.get();
      task.uploadBytes = 4096u;
      require(queue.enqueueTextureUpload(std::move(task), /*waitIfFull=*/true));
    } else {
      // Draw referencing sub at current cpuEpoch[sub]
      auto* drawHolder = new DrawPayload{kDrawMagic, sub, cpuEpoch[sub]};
      ValidatedWireChunk chunk{};
      chunk.slab = DirectWireSlab::adoptExternal(
          reinterpret_cast<std::byte*>(drawHolder), sizeof(DrawPayload), sizeof(DrawPayload), 0u,
          [](void* p, std::size_t) noexcept { delete static_cast<DrawPayload*>(p); }, drawHolder);
      require(queue.enqueueWireChunk(std::move(chunk), /*waitIfFull=*/true));
    }
  }

  require(queue.waitDrained());
  sim.sync->waitAll();
  queue.requestShutdown();
  worker.join();

  require(sim.staleDrawCount.load() == 0);
  require(sim.concurrentRaceCount.load() == 0);
  require(sim.liveShadows.load() == 0);
  require(sim.peakShadows.load() <= 32);
  for (std::uint32_t sub = 0; sub < kNumSubresources; ++sub) {
    require(sim.gpuVersion[sub] == cpuEpoch[sub]);
  }
}

void testFailStopAndShutdownRaiiCleanup() {
  OffloadSimState sim{};
  {
    DirectEncodeQueue queue(31u, 64u * 1024u * 1024u);
    for (std::uint32_t i = 0; i < 12u; ++i) {
      const std::uint32_t sub = i % kNumSubresources;
      sim.liveShadows.fetch_add(1, std::memory_order_acq_rel);
      auto taskCtx = std::make_shared<SimTaskContext>();
      taskCtx->sim = &sim;
      taskCtx->subresource = sub;
      taskCtx->version = i + 1u;
      taskCtx->holdsShadow = true;
      sim.sync->markPending(sub);

      DirectTextureUploadTask task{};
      task.stateOwner = taskCtx;
      task.applyFn = &runSimUploadTask;
      task.applyCtx = taskCtx.get();
      task.uploadBytes = 1024u;
      require(queue.enqueueTextureUpload(std::move(task), /*waitIfFull=*/false));
    }
    require(sim.liveShadows.load() == 12);
    require(sim.sync->totalPending.load() == 12u);

    queue.enterFailStop();
    queue.requestShutdown();
  }
  require(sim.liveShadows.load() == 0);
  require(sim.sync->totalPending.load() == 0u);
  sim.sync->waitAll();
}

void testLazyTextureAllocationAndDeferredBackingEquivalence() {
  auto* d3d = dxmt9::com::Direct3DCreate9(dxmt9::com::D3D_SDK_VERSION);
  require(d3d != nullptr);
  PresentParameters params{};
  params.backBufferWidth = 64u;
  params.backBufferHeight = 64u;
  params.windowed = true;
  auto* comDevice = d3d->CreateDevice(0u, params);
  require(comDevice != nullptr);
  auto& dev = comDevice->coreDevice();

  // 1) 2D texture with mips: unallocated at creation, exact expected sizes.
  TextureDesc d2{};
  d2.type = TextureType::TwoD;
  d2.width = 64u;
  d2.height = 64u;
  d2.levels = 4u;
  d2.format = Format::A8R8G8B8;
  d2.pool = Pool::Managed;
  auto texEager = dev.createTexture(d2);
  auto texDeferred = dev.createTexture(d2);
  require(texEager && texDeferred);
  for (std::uint32_t lvl = 0; lvl < texEager->subresourceCount(); ++lvl) {
    require(!texEager->isLevelAllocated(lvl));
    require(!texDeferred->isLevelAllocated(lvl));
    require(texEager->levelExpectedByteSize(lvl) > 0u);
  }

  // Write identical deterministic pattern through eager LockRect vs deferred path.
  const std::uint32_t pitch = 64u * 4u;
  std::vector<std::uint8_t> pattern(64u * pitch);
  for (std::size_t i = 0; i < pattern.size(); ++i) {
    pattern[i] = static_cast<std::uint8_t>((i * 37u + 11u) & 0xffu);
  }
  auto rEager = texEager->lockRect(0u, nullptr, 0u);
  require(rEager.data != nullptr && rEager.pitch == pitch);
  require(texEager->isLevelAllocated(0u));
  std::memcpy(rEager.data, pattern.data(), pattern.size());
  texEager->unlockRect(0u);

  auto rDef = texDeferred->lockRectDeferredBacking(0u, 0u);
  require(rDef.data == nullptr && rDef.pitch == pitch);
  require(!texDeferred->isLevelAllocated(0u));
  texDeferred->unlockRectDeferred(0u);
  auto* deferredDst = texDeferred->ensureAndGetLevelData(0u);
  require(deferredDst != nullptr && texDeferred->isLevelAllocated(0u));
  std::memcpy(deferredDst, pattern.data(), pattern.size());
  texDeferred->finishOffloadedUnlock(0u);

  const auto bEager = texEager->levelBytes(0u);
  const auto bDeferred = texDeferred->levelBytes(0u);
  require(bEager.size() == bDeferred.size());
  require(std::memcmp(bEager.data(), bDeferred.data(), bEager.size()) == 0);

  // Reading untouched mip level lazily materializes zeroed bytes of exact size.
  require(!texDeferred->isLevelAllocated(2u));
  const auto mip2 = texDeferred->levelBytes(2u);
  require(texDeferred->isLevelAllocated(2u));
  require(mip2.size() == texDeferred->levelExpectedByteSize(2u));
  for (std::uint8_t byte : mip2) {
    require(byte == 0u);
  }

  // 2) Cube & Volume & DXT5 creation also stays lazy until touched.
  TextureDesc dCube{};
  dCube.type = TextureType::Cube;
  dCube.width = 16u;
  dCube.height = 16u;
  dCube.levels = 2u;
  dCube.format = Format::DXT5;
  dCube.pool = Pool::Managed;
  auto cube = dev.createTexture(dCube);
  require(cube != nullptr);
  require(cube->subresourceCount() == 12u);
  for (std::uint32_t s = 0; s < cube->subresourceCount(); ++s) {
    require(!cube->isLevelAllocated(s));
  }
  require(cube->levelBytes(5u).size() == cube->levelExpectedByteSize(5u));
  require(cube->isLevelAllocated(5u));
  require(!cube->isLevelAllocated(0u));

  TextureDesc dVol{};
  dVol.type = TextureType::Volume;
  dVol.width = 8u;
  dVol.height = 8u;
  dVol.depth = 4u;
  dVol.levels = 2u;
  dVol.format = Format::DXT1;
  dVol.pool = Pool::Managed;
  auto vol = dev.createTexture(dVol);
  require(vol != nullptr);
  require(!vol->isLevelAllocated(0u));
  require(vol->levelBytes(1u).size() == vol->levelExpectedByteSize(1u));
  require(vol->isLevelAllocated(1u));

  comDevice->Release();
  d3d->Release();
}

}  // namespace

int main() {
  testConcurrentFifoAndPerSubresourceBarrier();
  testFailStopAndShutdownRaiiCleanup();
  testLazyTextureAllocationAndDeferredBackingEquivalence();
  std::printf("surface_upload_ring_prop_spec: all properties passed\n");
  return 0;
}
