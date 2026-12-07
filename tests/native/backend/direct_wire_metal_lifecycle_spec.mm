#import <Metal/Metal.h>

#include "../../../src/dxmt9/dxmt9_command_queue.hpp"
#include "dxmt9/device_c.h"
#include "../../../src/dxmt9/dxmt9_perf_counters.hpp"
#include "../../../src/dxmt9/dxmt9_direct_metal_backend_internal.hpp"

#include <array>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <future>
#include <source_location>
#include <thread>

using namespace dxmt9;
using namespace dxmt9::direct_wire;

namespace {
void releaseOwner(void* p) noexcept {
  static_cast<std::atomic<unsigned>*>(p)->fetch_sub(1);
}
void require(bool value, std::source_location where = std::source_location::current()) {
  if (!value) {
    std::fprintf(stderr, "check failed at %s:%u\n", where.file_name(), where.line());
    std::abort();
  }
}
}

int main() {
  @autoreleasepool {
    setenv("DXMT_PERF_COUNTERS", "1", 1);
    id<MTLDevice> native = MTLCreateSystemDefaultDevice();
    require(native != nil);
    WMT::Device device{reinterpret_cast<obj_handle_t>(native)};
    CommandQueue queue(device, {});
    require(queue.started());
    require(queue.executionLane() == ExecutionLane::DirectWireEncode);
    DirectEncodeDefaults initialDefaults;
    initialDefaults.viewport = {0, 0, 4, 4, 0, 1};
    initialDefaults.scissorRect = {0, 0, 4, 4};
    initialDefaults.zEnable = false;
    DirectEncodeState state;
    state.applyDefaults(initialDefaults);
    require(state.viewport.width == 4 && state.scissorRect.right == 4);
    require(state.renderStates[core::RS_Z_ENABLE] == 0);
    require(state.stateDirty == kAllEncoderDirtyBits && state.encoderDirty == kAllEncoderDirtyBits);
    const auto emptyCount = perf::snapshot().commandBuffers;
    queue.resetDirectEncodeState(initialDefaults);
    require(queue.drainDirectEncodeQueue());
    require(perf::snapshot().commandBuffers == emptyCount);
    core::SurfaceDesc desc;
    desc.width = desc.height = 4;
    desc.renderTarget = true;
    auto rt = queue.pool().createSurface(device, {}, desc);
    require(bool(rt));
    core::BufferDesc bufferDesc;
    bufferDesc.size = 4;
    bufferDesc.pool = core::Pool::Managed;
    auto managed = queue.pool().createBuffer(device, bufferDesc);
    auto* managedRecord = queue.pool().findBuffer(managed.value);
    require(managedRecord && managedRecord->contents);
    std::memset(managedRecord->contents, 0, 4);
    DirectManagedMutationTask mutation;
    mutation.stagedBytes = {std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    mutation.size = 4;
    mutation.buffer = core::Handle{managed.value};
    mutation.applyCtx = managedRecord->contents;
    mutation.applyFn = [](void* p, const DirectManagedMutationTask& task) noexcept {
      std::memcpy(p, task.stagedBytes.data(), task.size);
      return true;
    };
    require(queue.directEncodeQueue().enqueueManagedMutation(std::move(mutation), true));

    // APPLY_STATE binds a real attachment and full viewport, then a clear-only
    // chunk exercises lazy load-action fusion without shader compilation.
    D9CCommandChunkWireDrawHeader draw{};
    draw.sectionCount = 2;
    draw.sectionTableOffset = sizeof(draw);
    draw.sectionPayloadOffset = sizeof(draw) + 2 * sizeof(D9CCommandChunkWireSectionDesc);
    const D9CCommandChunkWireRenderTargetBinding binding{0, 1, 0, 0};
    const D9CViewport viewport{0, 0, 4, 4, 0, 1};
    const std::array<D9CCommandChunkWireSectionDesc, 2> sections{{
        {7, sizeof(binding), 1, draw.sectionPayloadOffset, sizeof(binding)},
        {9, sizeof(viewport), 1, draw.sectionPayloadOffset + static_cast<unsigned>(sizeof(binding)), sizeof(viewport)}}};
    const auto drawBytes = draw.sectionPayloadOffset + sizeof(binding) + sizeof(viewport);
    const D9CCommandChunkWireClear clear{1, 0xff336699, 1, 0, 0, 0};
    std::array<D9CCommandChunkWireRecordHeader, 2> records{{
        {28, 0, 0, static_cast<unsigned>(drawBytes), 0, 0, 0, 0},
        {20, 0, static_cast<unsigned>(drawBytes), sizeof(clear), 0, 0, 0, 0}}};
    const D9CCommandChunkWireHandleEntry wireHandle{D9C_CHUNK_HANDLE_KIND_SURFACE, 1, rt.value};
    D9CCommandChunkWireHeader header{2, 48, 32, 16, 48, 2,
        48 + sizeof(records), 1, 48 + sizeof(records) + sizeof(wireHandle),
        static_cast<unsigned>(drawBytes + sizeof(clear)), 0, 0};
    ValidatedWireChunk chunk;
    auto slab = queue.directWireSlabPool().tryAcquire(header.payloadArenaOffset + header.payloadArenaSize);
    require(slab.has_value());
    chunk.slab = std::move(*slab);
    auto* bytes = chunk.slab.data();
    std::memcpy(bytes, &header, sizeof(header));
    std::memcpy(bytes + header.recordTableOffset, records.data(), sizeof(records));
    std::memcpy(bytes + header.handleTableOffset, &wireHandle, sizeof(wireHandle));
    chunk.recordCount = 2;
    chunk.handleCount = 1;
    auto* payload = bytes + header.payloadArenaOffset;
    std::memcpy(payload, &draw, sizeof(draw));
    std::memcpy(payload + draw.sectionTableOffset, sections.data(), sizeof(sections));
    std::memcpy(payload + draw.sectionPayloadOffset, &binding, sizeof(binding));
    std::memcpy(payload + draw.sectionPayloadOffset + sizeof(binding), &viewport, sizeof(viewport));
    std::memcpy(payload + drawBytes, &clear, sizeof(clear));
    std::atomic<unsigned> coalescedLeases{0};
    const std::vector<std::byte> clearBytes(bytes, bytes + chunk.slab.size());
    const auto makeClearChunk = [&](bool invalid = false) {
      ValidatedWireChunk next;
      auto storage = queue.directWireSlabPool().tryAcquire(clearBytes.size());
      require(storage.has_value());
      next.slab = std::move(*storage);
      std::memcpy(next.slab.data(), clearBytes.data(), clearBytes.size());
      if (invalid) {
        auto bad = records[0];
        bad.type = 5; // Internal malformed chunk fails before any successful tail.
        std::memcpy(next.slab.data() + header.recordTableOffset, &bad, sizeof(bad));
      }
      next.recordCount = 2;
      next.handleCount = 1;
      DirectWireHandleRef ref;
      ref.handle = core::Handle{rt.value};
      ref.kind = D9C_CHUNK_HANDLE_KIND_SURFACE;
      coalescedLeases.fetch_add(1);
      ref.retainedOwner = DirectWireOwner(&coalescedLeases, releaseOwner);
      next.handles.push_back(std::move(ref));
      return next;
    };
    std::atomic<unsigned> leases{1};
    DirectWireHandleRef handle;
    handle.handle = core::Handle{rt.value};
    handle.kind = D9C_CHUNK_HANDLE_KIND_SURFACE;
    handle.retainedOwner = DirectWireOwner(&leases, releaseOwner);
    chunk.handles.push_back(std::move(handle));
    // A captured managed backing must stamp that backing, even after the
    // producer rotates its logical buffer to a new version. capture retains
    // replayResidency until this scope exits, preventing premature reuse.
    auto versioned = queue.pool().createBuffer(device, bufferDesc);
    const auto captured = queue.pool().captureChunkBufferBinding(core::Handle{versioned.value});
    require(captured.snapshot.valid());
    DirectWireBufferSnapshot snapshot;
    snapshot.buffer = core::Handle{versioned.value};
    snapshot.backingIdentity = captured.snapshot.metalHandle;
    snapshot.contentsAddress = captured.snapshot.contentsAddress;
    snapshot.size = captured.snapshot.byteSize;
    snapshot.contentRevision = captured.snapshot.contentRevision;
    chunk.bufferSnapshots.push_back(std::move(snapshot));
    DirectWireHandleRef versionedHandle;
    versionedHandle.handle = core::Handle{versioned.value};
    versionedHandle.kind = D9C_CHUNK_HANDLE_KIND_BUFFER;
    chunk.handles.push_back(std::move(versionedHandle));
    auto rotated = queue.pool().rotateManagedBufferForMutation(device, versioned.value, 0);
    require(rotated.valid);
    auto* versionedRecord = queue.pool().findBuffer(versioned.value);
    require(versionedRecord->buffer.handle != captured.snapshot.metalHandle);
    require(queue.directEncodeQueue().enqueueWireChunk(std::move(chunk), true));
    require(queue.directEncodeQueue().waitDrained());
    require(queue.directWireSlabPool().inUseCount() == 0);
    require(queue.drainDirectEncodeQueue());
    const auto encodedCount = perf::snapshot().commandBuffers;
    require(queue.drainDirectEncodeQueue());
    require(perf::snapshot().commandBuffers == encodedCount);
    require(versionedRecord->lastUsedSeqId == 1);
    require(versionedRecord->renameRing[versionedRecord->renameActiveIndex].lastUsedSeqId == 0);
    bool stampedCaptured = false;
    for (const auto& backing : versionedRecord->renameRing)
      if (backing.buffer.handle == captured.snapshot.metalHandle)
        stampedCaptured = backing.lastUsedSeqId == 1;
    require(stampedCaptured);
    require(static_cast<const std::byte*>(managedRecord->contents)[3] == std::byte{4});
    require(leases.load() == 0);
    const auto progress = queue.directEncodeQueue().progress();
    require(progress.completedSeqId == 1 && progress.pendingCompletions == 0);
    auto* surface = queue.pool().findSurface(rt.value);
    require(surface != nullptr && surface->lastUsedSeqId == 1);

    // Re-seeding after completion must not emit an empty command buffer.
    initialDefaults.renderTarget0 = core::Handle{rt.value};
    const auto beforeReset = perf::snapshot().commandBuffers;
    queue.resetDirectEncodeState(initialDefaults);
    require(perf::snapshot().commandBuffers == beforeReset);

    // A completed resource wait must not drain unrelated CPU mutation work.
    core::BufferDesc plainDesc;
    plainDesc.size = 4;
    auto plain = queue.pool().createBuffer(device, plainDesc);
    queue.pool().markBufferUse(core::Handle{plain.value}, 1);
    std::atomic<bool> entered{false}, release{false};
    DirectManagedMutationTask blocked;
    blocked.size = 1;
    blocked.stagedBytes.resize(1);
    blocked.applyCtx = &release;
    blocked.applyFn = [](void* p, const DirectManagedMutationTask&) noexcept {
      auto* gate = static_cast<std::atomic<bool>*>(p);
      while (!gate->load()) std::this_thread::yield();
      return true;
    };
    // FIFO ensures the gate is active before the map's completion is tested.
    require(queue.directEncodeQueue().enqueueManagedMutation(std::move(blocked), true));
    auto mapped = std::async(std::launch::async, [&] {
      entered.store(true);
      return queue.mapBuffer(plain, 0);
    });
    while (!entered.load()) std::this_thread::yield();
    const bool scoped = mapped.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    release.store(true);
    require(mapped.get() != nullptr);
    require(scoped);
    require(queue.drainDirectEncodeQueue());
    // Private Pool render targets require a GPU blit into shared storage.
    WMTBufferInfo readInfo{};
    readInfo.length = 4 * 256;
    readInfo.options = WMTResourceStorageModeShared;
    auto read = device.newBuffer(readInfo);
    auto cb = queue.newCommandBuffer();
    auto blit = cb.blitCommandEncoder();
    id<MTLBlitCommandEncoder> nativeBlit = (__bridge id<MTLBlitCommandEncoder>)(void*)blit.handle;
    id<MTLTexture> texture = (__bridge id<MTLTexture>)(void*)surface->texture.handle;
    id<MTLBuffer> buffer = (__bridge id<MTLBuffer>)(void*)read.handle;
    [nativeBlit copyFromTexture:texture sourceSlice:0 sourceLevel:0
        sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(4, 4, 1)
        toBuffer:buffer destinationOffset:0 destinationBytesPerRow:256 destinationBytesPerImage:1024];
    blit.endEncoding();
    cb.commit();
    cb.waitUntilCompleted();
    require(cb.status() == WMTCommandBufferStatusCompleted);
    const auto* pixels = static_cast<const unsigned char*>(readInfo.memory.ptr);
    for (unsigned y = 0; y < 4; ++y)
      for (unsigned x = 0; x < 4; ++x) {
        const auto* p = pixels + y * 256 + x * 4;
        require(p[0] == 0x99 && p[1] == 0x66 && p[2] == 0x33 && p[3] == 0xff);
      }
    // Gate the worker so all compatible chunks are ready before it starts.
    const auto enqueueGated = [&](unsigned count, bool failLast) {
      struct Gate { std::atomic<bool> entered{false}, release{false}; } gate;
      DirectManagedMutationTask task;
      task.size = 1;
      task.stagedBytes.resize(1);
      task.applyCtx = &gate;
      task.applyFn = [](void* p, const DirectManagedMutationTask&) noexcept {
        auto& g = *static_cast<Gate*>(p);
        g.entered.store(true);
        while (!g.release.load()) std::this_thread::yield();
        return true;
      };
      require(queue.directEncodeQueue().enqueueManagedMutation(std::move(task), true));
      while (!gate.entered.load()) std::this_thread::yield();
      for (unsigned i = 0; i < count; ++i)
        require(queue.directEncodeQueue().enqueueWireChunk(makeClearChunk(failLast && i + 1 == count), true));
      gate.release.store(true);
      // Keep the stack gate alive until the mutation has returned.
      const auto ordinal = queue.directEncodeQueue().progress().lastAdmittedOrdinal - count;
      require(queue.directEncodeQueue().waitOrdinalEncoded(ordinal));
    };
    const auto baseline = queue.directEncodeQueue().progress().completedSeqId;
    const auto beforeCoalescing = perf::snapshot().commandBuffers;
    enqueueGated(4, false);
    require(queue.drainDirectEncodeQueue());
    require(perf::snapshot().commandBuffers - beforeCoalescing < 4);
    auto coalesced = queue.directEncodeQueue().progress();
    require(coalesced.completedSeqId >= baseline + 4);
    require(coalescedLeases.load() == 0);
    require(coalesced.pendingCompletions == 0);
    require(queue.directWireSlabPool().inUseCount() == 0);

    // Producer gaps shorter than the adaptive timeout retain the open CB.
    const auto beforeGaps = perf::snapshot().commandBuffers;
    const auto beforeGapSeq = queue.directEncodeQueue().progress().lastAdmittedSeqId;
    for (unsigned i = 0; i < 3; ++i) {
      require(queue.directEncodeQueue().enqueueWireChunk(makeClearChunk(), true));
      require(queue.directEncodeQueue().waitDrained());
      if (i != 2) std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    const auto drainStart = std::chrono::steady_clock::now();
    require(queue.drainDirectEncodeQueue());
    const auto drainElapsed = std::chrono::steady_clock::now() - drainStart;
    // Finishing a deferred clear now creates the pass here; Metal validation
    // setup is not bounded by the old two-millisecond CPU-only flush budget.
    require(drainElapsed < std::chrono::seconds(1));
    require(perf::snapshot().commandBuffers == beforeGaps + 1);
    coalesced = queue.directEncodeQueue().progress();
    require(coalesced.completedSeqId == beforeGapSeq + 3);
    require(coalesced.pendingCompletions == 0 && coalescedLeases.load() == 0);

    // Exercise the real sink synchronously so producer scheduling cannot hide
    // a pass reopen, and inspect the exact pixels after its deferred tail.
    const auto makeDrawChunk = [&] {
      struct Vertex { float x, y, z, rhw; unsigned color; };
      const std::array<Vertex, 3> vertices{{
          {-1, -1, .5f, 1, 0xff224488}, {9, -1, .5f, 1, 0xff224488},
          {-1, 9, .5f, 1, 0xff224488}}};
      D9CCommandChunkWireDrawHeader h{};
      h.primitiveType = 4; h.primitiveCount = 1;
      h.stride = sizeof(Vertex);
      h.sectionCount = 3; h.sectionTableOffset = sizeof(h);
      h.sectionPayloadOffset = sizeof(h) + 3 * sizeof(D9CCommandChunkWireSectionDesc);
      const D9CCommandChunkWireRenderState cull{core::RS_CULL_MODE, 1};
      const D9CCommandChunkWireVertexInput input{1, 0, 0x44, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX};
      std::vector<std::byte> payload(h.sectionPayloadOffset);
      std::memcpy(payload.data(), &h, sizeof(h));
      unsigned sectionIndex = 0;
      const auto append = [&](unsigned kind, unsigned width, unsigned count,
          const void* data, unsigned size) {
        const D9CCommandChunkWireSectionDesc s{static_cast<std::uint16_t>(kind),
            static_cast<std::uint16_t>(width), count, static_cast<unsigned>(payload.size()), size};
        std::memcpy(payload.data() + h.sectionTableOffset + sectionIndex++ * sizeof(s), &s, sizeof(s));
        const auto old = payload.size();
        payload.resize(old + size);
        std::memcpy(payload.data() + old, data, size);
      };
      append(1, sizeof(cull), 1, &cull, sizeof(cull));
      append(5, sizeof(input), 1, &input, sizeof(input));
      append(25, 1, sizeof(vertices), vertices.data(), sizeof(vertices));
      D9CCommandChunkWireHeader wire{2, 48, 32, 16, 48, 1, 80, 0, 80,
          static_cast<unsigned>(payload.size()), 0, 0};
      D9CCommandChunkWireRecordHeader record{3, 0, 0,
          static_cast<unsigned>(payload.size()), 0, 0, 0, 0};
      ValidatedWireChunk next;
      auto storage = queue.directWireSlabPool().tryAcquire(80 + payload.size());
      require(storage.has_value());
      next.slab = std::move(*storage);
      std::memcpy(next.slab.data(), &wire, sizeof(wire));
      std::memcpy(next.slab.data() + 48, &record, sizeof(record));
      std::memcpy(next.slab.data() + 80, payload.data(), payload.size());
      next.recordCount = 1;
      return next;
    };
    core::TextureDesc uploadDesc;
    uploadDesc.width = uploadDesc.height = 4;
    auto upload = queue.pool().createTexture(device, {}, uploadDesc);
    require(bool(upload));
    for (bool insertUpload : {false, true}) {
      DirectMetalEncoder encoder;
      encoder.state().bindToCurrentThread();
      encoder.state().applyDefaults(initialDefaults);
      MetalDirectBackendOps ops(queue);
      DirectEncodeChunkOptions options;
      options.midChunkPolicy = MidChunkCommitPolicy::Off;
      options.deferEndOfChunkClose = true;
      const auto before = perf::snapshot();
      for (unsigned i = 0; i < 3; ++i) {
        if (insertUpload && i == 1) {
          const std::array<std::uint8_t, 64> texels{};
          queue.uploadTextureLevel(upload, 0, 4, 4, 1, 16, 64, texels);
        }
        ops.setDeferTailCommit(true);
        ops.beginChunk(i + 1, true, false);
        if (encoder.state().passOpen && !ops.hasOpenRenderPass())
          encoder.noteExternalRenderPassClosed();
        auto next = makeDrawChunk();
        next.chunkSeqId = i + 1;
        const auto result = encoder.encodeWireChunk(next, ops, options);
        require(result.succeeded && result.openedPasses == (i == 0 || (insertUpload && i == 1)));
        require(next.slab.finishDecode());
        require(queue.directWireSlabPool().release(std::move(next.slab)));
      }
      require(encoder.finishDeferredPass(ops));
      require(!ops.hasOpenRenderPass() && ops.flushDeferredTail(3));
      const auto after = perf::snapshot();
      require(after.renderPassBegin - before.renderPassBegin == (insertUpload ? 2u : 1u));
      if (!insertUpload) require(after.commandBuffers - before.commandBuffers == 1);
      auto readCb = queue.newCommandBuffer();
      auto readBlit = readCb.blitCommandEncoder();
      id<MTLBlitCommandEncoder> reader = (__bridge id<MTLBlitCommandEncoder>)(void*)readBlit.handle;
      [reader copyFromTexture:texture sourceSlice:0 sourceLevel:0
          sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(4, 4, 1)
          toBuffer:buffer destinationOffset:0 destinationBytesPerRow:256 destinationBytesPerImage:1024];
      readBlit.endEncoding(); readCb.commit(); readCb.waitUntilCompleted();
      require(readCb.status() == WMTCommandBufferStatusCompleted);
      for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x) {
          const auto* p = pixels + y * 256 + x * 4;
          require(p[0] == 0x88 && p[1] == 0x44 && p[2] == 0x22 && p[3] == 0xff);
        }
    }

    // Regression test: completion retirement callbacks (such as ~D9CTexture ->
    // DeviceImpl::destroyTexture) may lock CommandQueue::mutex_ and query
    // DirectEncodeQueue::progress(). Retiring without queue locks avoids
    // self-deadlock while keeping pendingCompletions non-zero until done.
    {
      struct ReentrantProbe {
        CommandQueue* queue;
        std::atomic<unsigned>* leases;
        std::atomic<bool> reentered{false};
        std::atomic<bool> observedPending{false};
      };
      ReentrantProbe probe{&queue, &coalescedLeases};
      auto reentrantChunk = makeClearChunk();
      DirectWireHandleRef extra;
      extra.handle = core::Handle{rt.value};
      extra.kind = D9C_CHUNK_HANDLE_KIND_SURFACE;
      coalescedLeases.fetch_add(1);
      extra.retainedOwner = DirectWireOwner(&probe, [](void* p) noexcept {
        auto* state = static_cast<ReentrantProbe*>(p);
        state->queue->abortPresentOrdinalWaits();
        const auto pWhileRetiring = state->queue->directEncodeQueue().progress();
        state->observedPending.store(pWhileRetiring.pendingCompletions >= 1);
        state->leases->fetch_sub(1);
        state->reentered.store(true);
      });
      reentrantChunk.handles.push_back(std::move(extra));
      require(queue.directEncodeQueue().enqueueWireChunk(std::move(reentrantChunk), true));
      require(queue.drainDirectEncodeQueue());
      const auto reentrantDeadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      do {
        coalesced = queue.directEncodeQueue().progress();
        if (coalesced.pendingCompletions == 0 && probe.reentered.load()) break;
        std::this_thread::yield();
      } while (std::chrono::steady_clock::now() < reentrantDeadline);
      require(probe.reentered.load());
      require(probe.observedPending.load());
      require(coalesced.pendingCompletions == 0);
    }

    // The first chunk's unsubmitted GPU work is discarded on the second's
    // failure; both ownership records retire without publishing success.
    const auto beforeFailure = coalesced.completedSeqId;
    enqueueGated(2, true);
    require(!queue.drainDirectEncodeQueue());
    // waitDrained wakes at fail-stop publication, before retirement completes.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
      coalesced = queue.directEncodeQueue().progress();
      if (coalesced.pendingCompletions == 0) break;
      std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    require(coalesced.failStop && coalesced.pendingCompletions == 0);
    require(coalesced.completedSeqId == beforeFailure);
    require(coalescedLeases.load() == 0);
    require(queue.directWireSlabPool().inUseCount() == 0);
    std::puts("PASS: direct Metal pixels, coalesced tails, failure drain, slab recycling and retirement");
    [native release];
  }
}
