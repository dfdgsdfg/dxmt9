#include "provider/ingress/device_c_direct_queue.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "provider/wire/device_c_common.hpp"
#include "provider/wire/device_c_chunk_validate.hpp"
#include "metal/runtime/dxmt9_device.hpp"

#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <chrono>
#include <future>
#include <thread>

namespace {
[[maybe_unused]] inline void requireCheck(bool cond, const char* expr, int line) noexcept {
  if (!cond) {
    std::fprintf(stderr, "Assertion failed: %s (line %d)\n", expr, line);
    std::abort();
  }
}
}  // namespace
#define require(expr) requireCheck(static_cast<bool>(expr), #expr, __LINE__)

using namespace dxmt9;
using namespace dxmt9::direct_wire;

int main() {
  unsetenv("DXMT9_EXECUTION_LANE");
  unsetenv("DXMT9_CPU_READY_TAPE");
  unsetenv("DXMT9_RENDER_TAPE_CAPTURE");
  unsetenv("DXMT9_TRACE_RENDER");
  unsetenv("DXMT9_RENDER_PARTITION_MODE");
  D9CPresentParams params{};
  params.backBufferWidth = 4;
  params.backBufferHeight = 4;
  params.backBufferFormat = 21;
  params.backBufferCount = 1;
  params.swapEffect = 1;
  params.windowed = 1;
  params.presentationInterval = 0x80000000u;
  auto* factory = dxmt9c_factory_create();
  if (!factory) {
    std::fprintf(stderr, "SKIP: Metal 4 device unavailable\n");
    return 77;
  }
  auto* legacy = ([&]() -> D9CDevice* {
    D9CDevice* _dev = nullptr;
    return dxmt9c_factory_create_device2(factory, 0, &params, 0, nullptr, 1u, &_dev) == 0 ? _dev
                                                                                          : nullptr;
  }());
  require(legacy && legacy->directWireEnabled);
  dxmt9c_device_release(legacy);
  dxmt9c_factory_release(factory);

  setenv("DXMT9_EXECUTION_LANE", "direct-wire", 1);
  factory = dxmt9c_factory_create();
  require(factory);
  auto* device = ([&]() -> D9CDevice* {
    D9CDevice* _dev = nullptr;
    return dxmt9c_factory_create_device2(factory, 0, &params, 0, nullptr, 1u, &_dev) == 0 ? _dev
                                                                                          : nullptr;
  }());
  require(device && device->directWireEnabled);
  auto upper = device->dev().upperDevice();
  require(upper != nullptr);
  D9CWireObjectIdentity rtSeededId{};
  auto* rt = dxmt9c_device_get_render_target(device, 0, &rtSeededId);
  D9CWireObjectIdentity querySeededId{};
  uint32_t querySeededSlot = D9C_SHARED_QUERY_INVALID_SLOT;
  auto* query = dxmt9c_device_create_query(device, 8, &querySeededId, &querySeededSlot);
  require(rt && query);
  D9CWireObjectIdentity rtFetchedId{};
  D9CWireObjectIdentity queryFetchedId{};
  require(dxmt9c_surface_get_wire_identity(rt, &rtFetchedId) == core::D3D_OK);
  require(dxmt9c_query_get_wire_identity(query, &queryFetchedId) == core::D3D_OK);
  require(rtSeededId.kind == rtFetchedId.kind && rtSeededId.generation == rtFetchedId.generation &&
          rtSeededId.objectId == rtFetchedId.objectId);
  require(querySeededId.kind == queryFetchedId.kind &&
          querySeededId.generation == queryFetchedId.generation &&
          querySeededId.objectId == queryFetchedId.objectId);
  require(querySeededSlot == dxmt9c_query_get_shared_slot(query));

  D9CCommandChunkWireDrawHeader state{};
  state.sectionCount = 2;
  state.sectionTableOffset = sizeof(state);
  state.sectionPayloadOffset = sizeof(state) + 2 * sizeof(D9CCommandChunkWireSectionDesc);
  const D9CCommandChunkWireRenderTargetBinding binding{0, 1, 0, 0};
  const D9CViewport viewport{0, 0, 4, 4, 0, 1};
  const std::array<D9CCommandChunkWireSectionDesc, 2> sections{
      {{7, sizeof(binding), 1, state.sectionPayloadOffset, sizeof(binding)},
       {9, sizeof(viewport), 1, state.sectionPayloadOffset + static_cast<unsigned>(sizeof(binding)),
        sizeof(viewport)}}};
  const auto stateBytes = state.sectionPayloadOffset + sizeof(binding) + sizeof(viewport);
  const D9CCommandChunkWireClear clear{1, 0xff336699, 1, 0, 0, sizeof(D9CCommandChunkWireClear)};
  const D9CCommandChunkWireQueryIssue issue{1, 1};
  struct Vertex {
    float x, y, z, rhw;
    std::uint32_t color;
  };
  const std::array<Vertex, 3> vertices{
      {{0, 0, 0, 1, 0xffff0000}, {4, 0, 0, 1, 0xffff0000}, {0, 4, 0, 1, 0xffff0000}}};
  D9CCommandChunkWireDrawHeader draw{};
  draw.primitiveType = 4;
  draw.primitiveCount = 1;
  draw.stride = sizeof(Vertex);
  draw.sectionCount = 3;
  draw.sectionTableOffset = sizeof(draw);
  draw.sectionPayloadOffset = sizeof(draw) + 3 * sizeof(D9CCommandChunkWireSectionDesc);
  const D9CCommandChunkWireRenderState cull{22, 1};
  const D9CCommandChunkWireVertexInput input{1, 0, 0x44, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX};
  const auto vertexOffset = draw.sectionPayloadOffset + sizeof(cull) + sizeof(input);
  const std::array<D9CCommandChunkWireSectionDesc, 3> drawSections{
      {{1, sizeof(cull), 1, draw.sectionPayloadOffset, sizeof(cull)},
       {5, sizeof(input), 1, draw.sectionPayloadOffset + static_cast<unsigned>(sizeof(cull)),
        sizeof(input)},
       {25, 1, sizeof(vertices), static_cast<unsigned>(vertexOffset), sizeof(vertices)}}};
  const auto drawBytes = vertexOffset + sizeof(vertices);
  const std::array<D9CCommandChunkWireRecordHeader, 4> records{
      {{28, 0, 0, static_cast<unsigned>(stateBytes), 0, 1, 0, 0},
       {20, 0, static_cast<unsigned>(stateBytes), sizeof(clear), 1, 0, 0, 0},
       {3, 0, static_cast<unsigned>(stateBytes + sizeof(clear)), static_cast<unsigned>(drawBytes),
        1, 0, 0, 0},
       {26, 0, static_cast<unsigned>(stateBytes + sizeof(clear) + drawBytes), sizeof(issue), 1, 1,
        0, 0}}};
  const std::array<D9CCommandChunkWireHandleEntry, 2> handles{
      {{D9C_CHUNK_HANDLE_KIND_SURFACE, rt->wireIdentity.generation, rt->wireIdentity.objectId},
       {D9C_CHUNK_HANDLE_KIND_QUERY, query->wireIdentity.generation,
        query->wireIdentity.objectId}}};
  const D9CCommandChunkWireHeader header{
      2,
      48,
      32,
      16,
      48,
      4,
      48 + sizeof(records),
      2,
      48 + sizeof(records) + sizeof(handles),
      static_cast<unsigned>(stateBytes + sizeof(clear) + drawBytes + sizeof(issue)),
      0,
      0};
  std::vector<std::byte> blob(header.payloadArenaOffset + header.payloadArenaSize);
  std::memcpy(blob.data(), &header, sizeof(header));
  std::memcpy(blob.data() + header.recordTableOffset, records.data(), sizeof(records));
  std::memcpy(blob.data() + header.handleTableOffset, handles.data(), sizeof(handles));
  auto* payload = blob.data() + header.payloadArenaOffset;
  std::memcpy(payload, &state, sizeof(state));
  std::memcpy(payload + state.sectionTableOffset, sections.data(), sizeof(sections));
  std::memcpy(payload + state.sectionPayloadOffset, &binding, sizeof(binding));
  std::memcpy(payload + state.sectionPayloadOffset + sizeof(binding), &viewport, sizeof(viewport));
  std::memcpy(payload + stateBytes, &clear, sizeof(clear));
  auto* drawPayload = payload + stateBytes + sizeof(clear);
  std::memcpy(drawPayload, &draw, sizeof(draw));
  std::memcpy(drawPayload + draw.sectionTableOffset, drawSections.data(), sizeof(drawSections));
  std::memcpy(drawPayload + draw.sectionPayloadOffset, &cull, sizeof(cull));
  std::memcpy(drawPayload + draw.sectionPayloadOffset + sizeof(cull), &input, sizeof(input));
  std::memcpy(drawPayload + vertexOffset, vertices.data(), sizeof(vertices));
  std::memcpy(drawPayload + drawBytes, &issue, sizeof(issue));
  const auto address = reinterpret_cast<std::uintptr_t>(blob.data());
  D9CCommandChunk chunk{};
  chunk.version = D9C_COMMAND_CHUNK_VERSION;
  chunk.recordCount = records.size();
  chunk.handleCount = handles.size();
  chunk.recordBytes = blob.size();
  chunk.records = {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>(address >> 32)};
  const auto validation = d3d9::validateCommandChunk(
      blob, {chunk.version, chunk.recordCount, chunk.handleCount, chunk.producerIdentity});
  if (!validation.valid())
    std::fprintf(stderr, "validation=%u record=%u section=%u handle=%u\n",
                 static_cast<unsigned>(validation.status), validation.failedRecordIndex,
                 validation.failedSectionIndex, validation.failedHandleIndex);
  require(dxmt9c_device_commit_chunk(device, &chunk) == core::D3D_OK);
  require(d3d9::drainDirectQueue(device, "routing-spec"));
  require(upper->queue().directWireSlabPool().inUseCount() == 0);
  require(upper->directEncodeQueue()->progress().completedSeqId == 1);
  require(query->obj->backendFence().sequence == 1);
  core::ReadbackDesc readback{};
  readback.source = rt->obj->handle();
  core::ReadbackPixels pixels;
  require(upper->readbackSurface(readback, pixels));
  require(pixels.bytes.size() >= pixels.pitch * 4);
  [[maybe_unused]] bool sawClear = false, sawDraw = false;
  for (unsigned y = 0; y < 4; ++y) {
    for (unsigned x = 0; x < 4; ++x) {
      const auto* p = pixels.bytes.data() + y * pixels.pitch + x * 4;
      sawClear |= p[0] == 0x99 && p[1] == 0x66 && p[2] == 0x33;
      sawDraw |= p[0] == 0 && p[1] == 0 && p[2] == 0xff;
    }
  }
  require(sawClear && sawDraw);
  upper->resetDirectEncodeState();
  require(dxmt9c_device_commit_chunk(device, &chunk) == core::D3D_OK);
  require(d3d9::drainDirectQueue(device, "routing-after-reset"));
  require(upper->directEncodeQueue()->progress().completedSeqId == 2);
  require(query->obj->backendFence().sequence == 2);
  auto* managed = dxmt9c_device_create_vertex_buffer_shared(device, 16, 0, 0, 1, nullptr, nullptr);
  require(managed);
  void* mapped = nullptr;
  require(dxmt9c_buffer_lock(managed, 0, 16, &mapped, 0) == core::D3D_OK);
  std::memset(mapped, 0x5a, 16);
  require(dxmt9c_buffer_unlock(managed) == core::D3D_OK);
  require(d3d9::drainDirectQueue(device, "routing-managed-mutation"));
  [[maybe_unused]] auto* record = upper->pool()->findBuffer(managed->obj->handle().value);
  require(record && record->contents);
  require(static_cast<const unsigned char*>(record->contents)[15] == 0x5a);
  // Hold the encode worker on CPU-only work: bypasses return while a true
  // drain waits. Always release the gate before asserting to keep failures bounded.
  auto checkDrain = [&](auto operation, [[maybe_unused]] bool bypass, int line = 0) {
    struct Gate {
      std::atomic<bool> entered{false}, release{false};
    } gate;
    DirectTextureUploadTask task;
    task.uploadBytes = 1u;
    task.applyCtx = &gate;
    task.applyFn = [](void* p) noexcept {
      auto& g = *static_cast<Gate*>(p);
      g.entered.store(true);
      while (!g.release.load())
        std::this_thread::yield();
      return true;
    };
    require(upper->directEncodeQueue()->enqueueTextureUpload(std::move(task), true));
    while (!gate.entered.load())
      std::this_thread::yield();
    auto result = std::async(std::launch::async, operation);
    [[maybe_unused]] const bool ready =
        result.wait_for(std::chrono::milliseconds(100)) == std::future_status::ready;
    gate.release.store(true);
    require(result.get());
    if (ready != bypass) {
      std::fprintf(stderr, "checkDrain mismatch at line %d: ready=%d bypass=%d\n", line,
                   ready ? 1 : 0, bypass ? 1 : 0);
    }
    require(ready == bypass);
    require(d3d9::drainDirectQueue(device));
  };
  D9CCaps caps{};
  checkDrain([&] { return dxmt9c_device_get_caps(device, &caps) == core::D3D_OK; }, true);
  checkDrain([&] { return dxmt9c_device_test_cooperative_level(device) == core::D3D_OK; }, true);
  checkDrain([&] { return dxmt9c_device_check_device_state(device, 0) == core::D3D_OK; }, true);
  checkDrain([&] { return dxmt9c_device_get_swap_chain_count(device) == 1; }, true);
  checkDrain(
      [&] {
        auto* swapchain = dxmt9c_device_get_swap_chain(device, 0);
        if (!swapchain) return false;
        dxmt9c_swapchain_release(swapchain);
        return true;
      },
      true);
  // More than the entire slab pool must survive a stalled encode consumer.
  std::atomic<unsigned> accepted{0};
  checkDrain(
      [&] {
        for (unsigned i = 0; i < 36; ++i) {
          if (dxmt9c_device_commit_chunk(device, &chunk) != core::D3D_OK) return false;
          ++accepted;
        }
        return true;
      },
      false);
  require(accepted == 36);

  // Exercise the slab-wait branch independently of admission (a different
  // producer can consume the last slab between admission and capture).
  {
    DirectWireSlabPool fullPool(1);
    auto held = fullPool.tryAcquire(8);
    DirectEncodeQueue queue;
    auto producer = std::async(std::launch::async, [&] {
      return d3d9::commitDirectWireChunk(device, chunk, fullPool, queue, true);
    });
    const auto blocked = producer.wait_for(std::chrono::milliseconds(50));
    (void)blocked;
    // A malformed wire must reject without joining this otherwise blocked wait.
    auto malformed = chunk;
    malformed.recordCount = 0;
    require(d3d9::commitDirectWireChunk(device, malformed, fullPool, queue, true) ==
            core::D3DERR_INVALIDCALL);
    queue.enterFailStop();
    require(blocked == std::future_status::timeout);
    require(producer.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    require(producer.get() == core::D3DERR_DEVICELOST);
  }

  {
    DirectWireSlabPool pool(1), empty(0);
    DirectEncodeQueue queue;
    auto held = pool.tryAcquire(8);
    auto producer = std::async(std::launch::async, [&] {
      return d3d9::commitDirectWireChunk(device, chunk, pool, queue, true);
    });
    const auto blocked = producer.wait_for(std::chrono::milliseconds(50));
    (void)blocked;
    held.reset();
    require(blocked == std::future_status::timeout);
    require(producer.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    require(producer.get() == core::D3D_OK);
    DirectQueueItem item;
    require(queue.dequeueNext(item, false));
    require(queue.markItemEncoded(item.fifoOrdinal));
    require(d3d9::commitDirectWireChunk(device, chunk, empty, queue, true) == core::E_OUTOFMEMORY);
  }

  // Null-Metal queue isolates ordinal wake policy from driver timing.
  {
    DirectWireSlabPool pool;
    CommandQueue queue(dxmt9::metal_base::MtlDeviceRef{}, {});
    ValidatedWireChunk wire;
    wire.slab = std::move(*pool.tryAcquire(8));
    wire.hasPresent = true;
    require(queue.directEncodeQueue().enqueueWireChunk(std::move(wire), false));
    auto paced =
        std::async(std::launch::async, [&] { queue.waitPresentOrdinalBoundary(2, 1, 1, true); });
    require(paced.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout);
    queue.completeDirectWireChunk(1, true, 1, true);
    require(paced.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    paced.get();
    auto aborted =
        std::async(std::launch::async, [&] { queue.waitPresentOrdinalBoundary(3, 1, 1, true); });
    require(aborted.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout);
    queue.abortPresentOrdinalWaits();
    require(aborted.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    aborted.get();
  }

  // Worker GPU in-flight pacing must stay responsive to SharedCommandRing
  // ingestion without busy-spinning when DirectEncodeQueue cannot admit.
  {
    DirectWireSlabPool pool;
    CommandQueue queue(dxmt9::metal_base::MtlDeviceRef{}, {});
    ValidatedWireChunk wire;
    wire.slab = std::move(*pool.tryAcquire(8));
    wire.hasPresent = true;
    require(queue.directEncodeQueue().enqueueWireChunk(std::move(wire), false));

    struct MockIngestCtx {
      D9CSharedCommandRingHeader hdr{};
      std::atomic<std::uint32_t> ingestCalls{0u};
      std::atomic<bool> stall{false};
      std::atomic<std::uint32_t> stalledCalls{0u};
    } ctx{};

    const auto ingestFn = [](void* raw) noexcept -> bool {
      auto* state = static_cast<MockIngestCtx*>(raw);
      if (state->stall.load(std::memory_order_acquire)) {
        state->stalledCalls.fetch_add(1u, std::memory_order_relaxed);
        return false;
      }
      const auto prod = __atomic_load_n(&state->hdr.producerSeq, __ATOMIC_ACQUIRE);
      __atomic_store_n(&state->hdr.consumerSeq, prod, __ATOMIC_RELEASE);
      state->ingestCalls.fetch_add(1u, std::memory_order_release);
      return true;
    };

    queue.directEncodeQueue().setSharedCommandIngestCallback(ingestFn, &ctx, &ctx.hdr);

    // Case 1: wake-and-ingest while parked waiting on GPU present ordinal 1.
    auto pacing =
        std::async(std::launch::async, [&] { queue.waitWorkerGpuInFlightPresentLimit(3u, 2u); });
    require(pacing.wait_for(std::chrono::milliseconds(30)) == std::future_status::timeout);
    __atomic_store_n(&ctx.hdr.producerSeq, 1u, __ATOMIC_SEQ_CST);
    queue.directEncodeQueue().notifyConsumer();
    const auto ingestDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (__atomic_load_n(&ctx.hdr.consumerSeq, __ATOMIC_ACQUIRE) < 1u &&
           std::chrono::steady_clock::now() < ingestDeadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(__atomic_load_n(&ctx.hdr.consumerSeq, __ATOMIC_ACQUIRE) == 1u);
    require(ctx.ingestCalls.load(std::memory_order_acquire) == 1u);
    require(pacing.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout);
    queue.completeDirectWireChunk(1, true, 1, true);
    require(pacing.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    pacing.get();

    // Case 2: queue-full anti-spin guard stops re-polling when ingest stalls.
    ctx.stall.store(true, std::memory_order_release);
    __atomic_store_n(&ctx.hdr.producerSeq, 2u, __ATOMIC_SEQ_CST);
    auto stalled =
        std::async(std::launch::async, [&] { queue.waitWorkerGpuInFlightPresentLimit(4u, 2u); });
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    require(ctx.stalledCalls.load(std::memory_order_relaxed) <= 2u);
    require(stalled.wait_for(std::chrono::milliseconds(10)) == std::future_status::timeout);
    queue.abortPresentOrdinalWaits();
    require(stalled.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    stalled.get();

    queue.directEncodeQueue().clearSharedCommandIngestCallback();
  }
  auto* plain = dxmt9c_device_create_vertex_buffer_shared(device, 16, 0, 0, 0, nullptr, nullptr);
  auto* dynamic =
      dxmt9c_device_create_vertex_buffer_shared(device, 16, 0x200, 0, 0, nullptr, nullptr);
  require(plain && dynamic);
  require(d3d9::drainDirectQueueForBufferLock(nullptr, 0));
  require(d3d9::drainDirectQueueForBufferUnlock(nullptr));
  for (const auto flags : {0x10u, 0x1000u})
    checkDrain([&] { return d3d9::drainDirectQueueForBufferLock(plain, flags); }, true);
  checkDrain([&] { return d3d9::drainDirectQueueForBufferLock(dynamic, 0x2000); }, true);
  checkDrain([&] { return d3d9::drainDirectQueueForBufferLock(managed, 0); }, true);
  checkDrain([&] { return d3d9::drainDirectQueueForBufferLock(plain, 0); }, false);
  checkDrain([&] { return d3d9::drainDirectQueueForBufferLock(plain, 0x2000); }, false);
  for (const auto flags : {0x10u, 0x1000u, 0x2000u, 0u}) {
    dynamic->lastLockSucceeded = true;
    dynamic->lastLockReadOnly = flags == 0x10u;
    dynamic->lastLockFlags = flags;
    checkDrain([&] { return d3d9::drainDirectQueueForBufferUnlock(dynamic); },
               flags == 0x10u || flags == 0x1000u || flags == 0x2000u);
  }
  dynamic->lastLockSucceeded = false;
  checkDrain([&] { return d3d9::drainDirectQueueForBufferUnlock(dynamic); }, false);
  managed->lastLockSucceeded = true;
  managed->lastLockReadOnly = false;
  managed->lastLockFlags = 0x1000;
  checkDrain([&] { return d3d9::drainDirectQueueForBufferUnlock(managed); }, false);
  // A real writable managed lock on Apple Silicon maps UMA backing zero-copy
  // directly (`ProviderBufferLockMode::DirectUmaManaged`, zero core::Buffer::storage_ shadow) and
  // needs no synchronous queue drain on unlock.
  require(dxmt9c_buffer_lock(managed, 0, 16, &mapped, 0) == core::D3D_OK);
  checkDrain([&] { return d3d9::drainDirectQueueForBufferUnlock(managed); }, true);
  require(managed->lockMode == dxmt9::d3d9::generated::ProviderBufferLockMode::DirectUmaManaged);
  require(!managed->obj->hasCpuStorage());
  require(dxmt9c_buffer_unlock(managed) == core::D3D_OK);
  require(d3d9::drainDirectQueue(device));
  checkDrain(
      [&] {
        auto* t = dxmt9c_device_create_texture_shared(device, 4, 4, 1, 0, 21, 1, nullptr, nullptr);
        if (!t) return false;
        dxmt9c_texture_release(t);
        return true;
      },
      true);
  checkDrain(
      [&] {
        auto* s = dxmt9c_device_create_offscreen_surface(device, 4, 4, 21, 2, nullptr, nullptr);
        if (!s) return false;
        dxmt9c_surface_release(s);
        return true;
      },
      true);
  checkDrain(
      [&] {
        auto* b = dxmt9c_device_create_vertex_buffer_shared(device, 16, 0, 0, 0, nullptr, nullptr);
        if (!b) return false;
        dxmt9c_buffer_release(b);
        return true;
      },
      true);
  auto* managedTex =
      dxmt9c_device_create_texture_shared(device, 4, 4, 1, 0, 21, 1, nullptr, nullptr);
  auto* managedSurf =
      managedTex ? dxmt9c_texture_get_surface_level(managedTex, 0, nullptr) : nullptr;
  auto* sysmemSurf = dxmt9c_device_create_offscreen_surface(device, 4, 4, 21, 2, nullptr, nullptr);
  require(managedTex && managedSurf && sysmemSurf);
  D9CLockedRect texLr{};
  checkDrain(
      [&] { return dxmt9c_texture_lock_rect(managedTex, 0, &texLr, nullptr, 0) == core::D3D_OK; },
      true, __LINE__);
  checkDrain([&] { return dxmt9c_texture_unlock_rect(managedTex, 0) == core::D3D_OK; }, true,
             __LINE__);
  checkDrain(
      [&] { return dxmt9c_surface_lock_rect(managedSurf, &texLr, nullptr, 0) == core::D3D_OK; },
      true, __LINE__);
  checkDrain([&] { return dxmt9c_surface_unlock_rect(managedSurf) == core::D3D_OK; }, true,
             __LINE__);
  checkDrain(
      [&] { return dxmt9c_surface_lock_rect(sysmemSurf, &texLr, nullptr, 0) == core::D3D_OK; },
      true, __LINE__);
  checkDrain([&] { return dxmt9c_surface_unlock_rect(sysmemSurf) == core::D3D_OK; }, true,
             __LINE__);
  checkDrain(
      [&] {
        if (dxmt9c_surface_lock_rect(rt, &texLr, nullptr, 0) != core::D3D_OK) return false;
        return true;
      },
      false, __LINE__);
  checkDrain([&] { return dxmt9c_surface_unlock_rect(rt) == core::D3D_OK; }, true, __LINE__);
  // Admitting managedTex in a chunk arms per-resource GPU idle gating on unlock.
  {
    D9CCommandChunkWireDrawHeader bindState{};
    bindState.sectionCount = 1;
    bindState.sectionTableOffset = sizeof(bindState);
    bindState.sectionPayloadOffset = sizeof(bindState) + sizeof(D9CCommandChunkWireSectionDesc);
    const D9CCommandChunkWireTextureBinding texBind{0, 1, 0, 0};
    const D9CCommandChunkWireSectionDesc texSec{2, sizeof(texBind), 1,
                                                bindState.sectionPayloadOffset, sizeof(texBind)};
    const auto bindBytes = bindState.sectionPayloadOffset + sizeof(texBind);
    const D9CCommandChunkWireRecordHeader bindRec{28, 0, 0, static_cast<unsigned>(bindBytes),
                                                  0,  1, 0, 0};
    const D9CCommandChunkWireHandleEntry texHandle{D9C_CHUNK_HANDLE_KIND_TEXTURE,
                                                   managedTex->wireIdentity.generation,
                                                   managedTex->wireIdentity.objectId};
    const D9CCommandChunkWireHeader bindHeader{2,
                                               48,
                                               32,
                                               16,
                                               48,
                                               1,
                                               48 + sizeof(bindRec),
                                               1,
                                               48 + sizeof(bindRec) + sizeof(texHandle),
                                               static_cast<unsigned>(bindBytes),
                                               0,
                                               0};
    std::vector<std::byte> texBlob(bindHeader.payloadArenaOffset + bindHeader.payloadArenaSize);
    std::memcpy(texBlob.data(), &bindHeader, sizeof(bindHeader));
    std::memcpy(texBlob.data() + bindHeader.recordTableOffset, &bindRec, sizeof(bindRec));
    std::memcpy(texBlob.data() + bindHeader.handleTableOffset, &texHandle, sizeof(texHandle));
    auto* bp = texBlob.data() + bindHeader.payloadArenaOffset;
    std::memcpy(bp, &bindState, sizeof(bindState));
    std::memcpy(bp + bindState.sectionTableOffset, &texSec, sizeof(texSec));
    std::memcpy(bp + bindState.sectionPayloadOffset, &texBind, sizeof(texBind));
    const auto bindAddr = reinterpret_cast<std::uintptr_t>(texBlob.data());
    D9CCommandChunk bindChunk{};
    bindChunk.version = D9C_COMMAND_CHUNK_VERSION;
    bindChunk.recordCount = 1;
    bindChunk.handleCount = 1;
    bindChunk.recordBytes = texBlob.size();
    bindChunk.records = {static_cast<std::uint32_t>(bindAddr),
                         static_cast<std::uint32_t>(bindAddr >> 32)};
    require(dxmt9c_device_commit_chunk(device, &bindChunk) == core::D3D_OK);
    require(d3d9::drainDirectQueue(device, "admit-managed-tex"));
  }
  require(managedTex->everAdmittedToDirectWire.load());
  checkDrain([&] { return d3d9::drainDirectQueueForTextureLock(managedTex, 0); }, true, __LINE__);
  // Eligible <=16 MiB non-RT/DS textures with a valid level bypass GPU-idle drain via inline staging.
  checkDrain([&] { return d3d9::drainDirectQueueForTextureUnlock(managedTex, 0); }, true, __LINE__);
  // Unknown level (~0u) falls back to per-resource GPU-idle gating.
  checkDrain([&] { return d3d9::drainDirectQueueForTextureUnlock(managedTex); }, false, __LINE__);
  checkDrain([&] { return d3d9::drainDirectQueueForSurfaceLock(managedSurf, 0); }, true, __LINE__);
  checkDrain([&] { return d3d9::drainDirectQueueForSurfaceUnlock(managedSurf); }, true, __LINE__);
  // Ineligible (e.g. sharedOpened) admitted textures still arm per-resource GPU-idle gating.
  managedTex->sharedOpened = true;
  checkDrain([&] { return d3d9::drainDirectQueueForTextureUnlock(managedTex, 0); }, false,
             __LINE__);
  checkDrain([&] { return d3d9::drainDirectQueueForSurfaceUnlock(managedSurf); }, false, __LINE__);
  managedTex->sharedOpened = false;
  upper->directEncodeQueue()->enterFailStop();
  require(dxmt9c_device_get_caps(device, &caps) == core::D3DERR_DEVICELOST);
  require(dxmt9c_device_test_cooperative_level(device) == core::D3D_OK);
  require(dxmt9c_device_check_device_state(device, 0) == core::D3DERR_DEVICELOST);
  require(dxmt9c_device_get_swap_chain_count(device) == 0);
  require(dxmt9c_device_get_swap_chain(device, 0) == nullptr);
  for (const auto flags : {0u, 0x10u, 0x1000u, 0x2000u}) {
    require(!d3d9::drainDirectQueueForBufferLock(dynamic, flags));
    dynamic->lastLockSucceeded = true;
    dynamic->lastLockReadOnly = flags == 0x10u;
    dynamic->lastLockFlags = flags;
    require(!d3d9::drainDirectQueueForBufferUnlock(dynamic));
    mapped = dynamic;
    require(dxmt9c_buffer_lock(dynamic, 0, 16, &mapped, flags) == core::D3DERR_DEVICELOST);
    require(mapped == nullptr);
    require(dxmt9c_buffer_unlock(dynamic) == core::D3DERR_DEVICELOST);
  }
  require(dxmt9c_device_create_texture_shared(device, 4, 4, 1, 0, 21, 1, nullptr, nullptr) ==
          nullptr);
  texLr.bits = managedTex;
  require(dxmt9c_texture_lock_rect(managedTex, 0, &texLr, nullptr, 0) == core::D3DERR_DEVICELOST);
  require(texLr.bits == nullptr && texLr.pitch == 0);
  texLr.bits = sysmemSurf;
  require(dxmt9c_surface_lock_rect(sysmemSurf, &texLr, nullptr, 0) == core::D3DERR_DEVICELOST);
  require(texLr.bits == nullptr && texLr.pitch == 0);
  dxmt9c_surface_release(sysmemSurf);
  dxmt9c_surface_release(managedSurf);
  dxmt9c_texture_release(managedTex);
  dxmt9c_buffer_release(plain);
  dxmt9c_buffer_release(dynamic);
  dxmt9c_buffer_release(managed);
  dxmt9c_query_release(query);
  dxmt9c_surface_release(rt);
  dxmt9c_device_release(device);
  dxmt9c_factory_release(factory);
  setenv("DXMT9_RENDER_TAPE_CAPTURE", "1", 1);
  factory = dxmt9c_factory_create();
  require(factory);
  auto* conflict = ([&]() -> D9CDevice* {
    D9CDevice* _dev = nullptr;
    return dxmt9c_factory_create_device2(factory, 0, &params, 0, nullptr, 1u, &_dev) == 0 ? _dev
                                                                                          : nullptr;
  }());
  require(conflict && conflict->directWireEnabled);
  dxmt9c_device_release(conflict);
  dxmt9c_factory_release(factory);
  unsetenv("DXMT9_RENDER_TAPE_CAPTURE");
  unsetenv("DXMT9_EXECUTION_LANE");
  // Regression test: D9CBuffer::desc stores raw D3D9 D3DPOOL_* and D3DUSAGE_*
  // (D3DUSAGE_DYNAMIC=0x200, D3DUSAGE_WRITEONLY=0x8), NOT core::Usage* bits.
  {
    constexpr uint32_t kD3DPoolDefault = 0u;
    constexpr uint32_t kD3DPoolManaged = 1u;
    constexpr uint32_t kD3DPoolSystemMem = 2u;
    constexpr uint32_t kD3DPoolScratch = 3u;
    constexpr uint32_t kD3DUsageWriteOnly = 0x00000008u;
    constexpr uint32_t kD3DUsageDynamic = 0x00000200u;
    D9CBuffer buf(nullptr, nullptr);
    buf.desc.pool = kD3DPoolDefault;
    buf.desc.usage = kD3DUsageDynamic;
    require(buf.mayHaveVersionedBacking());
    buf.desc.usage = kD3DUsageDynamic | kD3DUsageWriteOnly;
    require(buf.mayHaveVersionedBacking());
    buf.desc.usage = kD3DUsageWriteOnly;
    require(!buf.mayHaveVersionedBacking());
    buf.desc.usage = 0u;
    require(!buf.mayHaveVersionedBacking());
    buf.desc.pool = kD3DPoolManaged;
    buf.desc.usage = 0u;
    require(buf.mayHaveVersionedBacking());
    buf.desc.pool = kD3DPoolSystemMem;
    buf.desc.usage = kD3DUsageDynamic;
    require(!buf.mayHaveVersionedBacking());
    buf.desc.pool = kD3DPoolScratch;
    buf.desc.usage = 0u;
    require(!buf.mayHaveVersionedBacking());
    require(d3d9::generated::d3d9BufferMayHaveVersionedBacking(0u, 0x200u));
    require(!d3d9::generated::d3d9BufferMayHaveVersionedBacking(0u, 0x8u));
  }
  std::puts(
      "PASS: selector, unconditional DirectWire routing, query fence, Metal clear/draw pixels, "
      "drain/reset/teardown");
}
