#import <Metal/Metal.h>

#include "metal/hal/dxmt9_blit_encoders.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "dxmt9/device_c.h"
#include "perf/dxmt9_perf_counters.hpp"
#include "metal/encoder/dxmt9_direct_metal_backend_internal.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"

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
}  // namespace

int main() {
  @autoreleasepool {
    setenv("DXMT9_PERF_COUNTERS", "1", 1);
    auto native = dxmt9::metal_direct::adoptObjC(MTLCreateSystemDefaultDevice());
    require(static_cast<bool>(native));
    dxmt9::metal_base::MtlDeviceRef device{reinterpret_cast<obj_handle_t>(native.get())};
    CommandQueue queue(device, {});
    require(queue.started());
    require(queue.started());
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
    DirectTextureUploadTask cpuWrite;
    cpuWrite.uploadBytes = 4u;
    cpuWrite.applyCtx = managedRecord->contents;
    cpuWrite.applyFn = [](void* p) noexcept {
      const std::byte data[4] = {std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
      std::memcpy(p, data, 4);
      return true;
    };
    require(queue.directEncodeQueue().enqueueTextureUpload(std::move(cpuWrite), true));

    // APPLY_STATE binds a real attachment and full viewport, then a clear-only
    // chunk exercises lazy load-action fusion without shader compilation.
    D9CCommandChunkWireDrawHeader draw{};
    draw.sectionCount = 2;
    draw.sectionTableOffset = sizeof(draw);
    draw.sectionPayloadOffset = sizeof(draw) + 2 * sizeof(D9CCommandChunkWireSectionDesc);
    const D9CCommandChunkWireRenderTargetBinding binding{0, 1, 0, 0};
    const D9CViewport viewport{0, 0, 4, 4, 0, 1};
    const std::array<D9CCommandChunkWireSectionDesc, 2> sections{
        {{7, sizeof(binding), 1, draw.sectionPayloadOffset, sizeof(binding)},
         {9, sizeof(viewport), 1,
          draw.sectionPayloadOffset + static_cast<unsigned>(sizeof(binding)), sizeof(viewport)}}};
    const auto drawBytes = draw.sectionPayloadOffset + sizeof(binding) + sizeof(viewport);
    const D9CCommandChunkWireClear clear{1, 0xff336699, 1, 0, 0, 0};
    std::array<D9CCommandChunkWireRecordHeader, 2> records{
        {{28, 0, 0, static_cast<unsigned>(drawBytes), 0, 0, 0, 0},
         {20, 0, static_cast<unsigned>(drawBytes), sizeof(clear), 0, 0, 0, 0}}};
    const D9CCommandChunkWireHandleEntry wireHandle{D9C_CHUNK_HANDLE_KIND_SURFACE, 1, rt.value};
    D9CCommandChunkWireHeader header{2,
                                     48,
                                     32,
                                     16,
                                     48,
                                     2,
                                     48 + sizeof(records),
                                     1,
                                     48 + sizeof(records) + sizeof(wireHandle),
                                     static_cast<unsigned>(drawBytes + sizeof(clear)),
                                     0,
                                     0};
    ValidatedWireChunk chunk;
    auto slab =
        queue.directWireSlabPool().tryAcquire(header.payloadArenaOffset + header.payloadArenaSize);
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
        bad.type = 5;  // Internal malformed chunk fails before any successful tail.
        std::memcpy(next.slab.data() + header.recordTableOffset, &bad, sizeof(bad));
      }
      next.recordCount = 2;
      next.handleCount = 1;
      DirectWireHandleRef ref;
      ref.handle = core::Handle{rt.value};
      ref.kind = D9C_CHUNK_HANDLE_KIND_SURFACE;
      coalescedLeases.fetch_add(1);
      next.handles.push_back(ref);
      next.fallbackOwners.emplace_back(&coalescedLeases, releaseOwner);
      return next;
    };
    std::atomic<unsigned> leases{1};
    DirectWireHandleRef handle;
    handle.handle = core::Handle{rt.value};
    handle.kind = D9C_CHUNK_HANDLE_KIND_SURFACE;
    chunk.handles.push_back(handle);
    chunk.fallbackOwners.emplace_back(&leases, releaseOwner);
    // A captured managed backing must stamp that backing, even after the
    // producer rotates its logical buffer to a new version. The chunk's
    // ReplayTokenGuard keeps the captured backing replay-resident until
    // encodeChunk completes, preventing premature reuse.
    auto versioned = queue.pool().createBuffer(device, bufferDesc);
    chunk.replayToken = queue.pool().beginReplayToken();
    const auto captured = queue.pool().captureChunkBufferBinding(core::Handle{versioned.value},
                                                                 chunk.replayToken.token());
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
    resources::DirectManagedUmaLockResult rotated{};
    require(queue.pool().acquireDirectManagedUmaLock(device, versioned.value, 0u, 4u, false, 0u,
                                                     rotated) &&
            rotated.ok && rotated.rotated);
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
    DirectTextureUploadTask blocked;
    blocked.uploadBytes = 1u;
    blocked.applyCtx = &release;
    blocked.applyFn = [](void* p) noexcept {
      auto* gate = static_cast<std::atomic<bool>*>(p);
      while (!gate->load())
        std::this_thread::yield();
      return true;
    };
    // FIFO ensures the gate is active before the map's completion is tested.
    require(queue.directEncodeQueue().enqueueTextureUpload(std::move(blocked), true));
    auto mapped = std::async(std::launch::async, [&] {
      entered.store(true);
      return queue.mapBuffer(plain, 0);
    });
    while (!entered.load())
      std::this_thread::yield();
    const bool scoped = mapped.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    release.store(true);
    require(mapped.get() != nullptr);
    require(scoped);
    require(queue.drainDirectEncodeQueue());
    // Private Pool render targets require a GPU blit into shared storage.
    core::ReadbackPixels rbPixels{};
    core::ReadbackDesc rbDesc{};
    rbDesc.source = rt;
    rbDesc.sourceRect = core::Rect{0, 0, 4, 4};
    require(encoders::readbackSurface(queue, queue.pool(), queue.device(), queue.limits(), rbDesc,
                                      rbPixels));
    require(rbPixels.pitch == 16u && rbPixels.bytes.size() == 64u);
    for (unsigned y = 0; y < 4; ++y)
      for (unsigned x = 0; x < 4; ++x) {
        const auto* p = rbPixels.bytes.data() + y * 16 + x * 4;
        require(p[0] == 0x99 && p[1] == 0x66 && p[2] == 0x33 && p[3] == 0xff);
      }
    // Gate the worker so all compatible chunks are ready before it starts.
    const auto enqueueGated = [&](unsigned count, bool failLast) {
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
      require(queue.directEncodeQueue().enqueueTextureUpload(std::move(task), true));
      while (!gate.entered.load())
        std::this_thread::yield();
      for (unsigned i = 0; i < count; ++i)
        require(queue.directEncodeQueue().enqueueWireChunk(
            makeClearChunk(failLast && i + 1 == count), true));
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
      struct Vertex {
        float x, y, z, rhw;
        unsigned color;
      };
      const std::array<Vertex, 3> vertices{
          {{-1, -1, .5f, 1, 0xff224488}, {9, -1, .5f, 1, 0xff224488}, {-1, 9, .5f, 1, 0xff224488}}};
      D9CCommandChunkWireDrawHeader h{};
      h.primitiveType = 4;
      h.primitiveCount = 1;
      h.stride = sizeof(Vertex);
      h.sectionCount = 3;
      h.sectionTableOffset = sizeof(h);
      h.sectionPayloadOffset = sizeof(h) + 3 * sizeof(D9CCommandChunkWireSectionDesc);
      const D9CCommandChunkWireRenderState cull{core::RS_CULL_MODE, 1};
      const D9CCommandChunkWireVertexInput input{1, 0, 0x44, D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX};
      std::vector<std::byte> payload(h.sectionPayloadOffset);
      std::memcpy(payload.data(), &h, sizeof(h));
      unsigned sectionIndex = 0;
      const auto append = [&](unsigned kind, unsigned width, unsigned count, const void* data,
                              unsigned size) {
        const D9CCommandChunkWireSectionDesc s{static_cast<std::uint16_t>(kind),
                                               static_cast<std::uint16_t>(width), count,
                                               static_cast<unsigned>(payload.size()), size};
        std::memcpy(payload.data() + h.sectionTableOffset + sectionIndex++ * sizeof(s), &s,
                    sizeof(s));
        const auto old = payload.size();
        payload.resize(old + size);
        std::memcpy(payload.data() + old, data, size);
      };
      append(1, sizeof(cull), 1, &cull, sizeof(cull));
      append(5, sizeof(input), 1, &input, sizeof(input));
      append(25, 1, sizeof(vertices), vertices.data(), sizeof(vertices));
      D9CCommandChunkWireHeader wire{
          2, 48, 32, 16, 48, 1, 80, 0, 80, static_cast<unsigned>(payload.size()), 0, 0};
      D9CCommandChunkWireRecordHeader record{3, 0, 0, static_cast<unsigned>(payload.size()),
                                             0, 0, 0, 0};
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
        ops.beginChunk(i + 1, true);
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
      core::ReadbackPixels drawRb{};
      core::ReadbackDesc drawRbDesc{};
      drawRbDesc.source = rt;
      drawRbDesc.sourceRect = core::Rect{0, 0, 4, 4};
      require(encoders::readbackSurface(queue, queue.pool(), queue.device(), queue.limits(),
                                        drawRbDesc, drawRb));
      for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x) {
          const auto* p = drawRb.bytes.data() + y * 16 + x * 4;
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
      reentrantChunk.handles.push_back(extra);
      reentrantChunk.fallbackOwners.emplace_back(&probe, [](void* p) noexcept {
        auto* state = static_cast<ReentrantProbe*>(p);
        state->queue->abortPresentOrdinalWaits();
        const auto pWhileRetiring = state->queue->directEncodeQueue().progress();
        state->observedPending.store(pWhileRetiring.pendingCompletions >= 1);
        state->leases->fetch_sub(1);
        state->reentered.store(true);
      });
      require(queue.directEncodeQueue().enqueueWireChunk(std::move(reentrantChunk), true));
      require(queue.drainDirectEncodeQueue());
      const auto reentrantDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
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
    {
      CommandQueue rbQueue(device, {});
      require(rbQueue.started());
      auto clearSurfaceM4 = [&](core::SurfaceHandle target, double r, double g, double b,
                                double a) {
        auto* surf = rbQueue.pool().findSurface(target.value);
        require(surf != nullptr && static_cast<bool>(surf->texture));
        auto* m4 = rbQueue.metal4();
        require(m4 != nullptr);
        rbQueue.commitResidencySetIfDirty();
        auto rec = m4->beginCommandBuffer();
        require(rec.valid());
        if (@available(macOS 26.0, *)) {
          @autoreleasepool {
            id<MTL4CommandBuffer> cb4 =
                metal_direct::objcCast<id<MTL4CommandBuffer>>(rec.commandBuffer);
            MTL4RenderPassDescriptor* rpd = [[MTL4RenderPassDescriptor alloc] init];
            rpd.colorAttachments[0].texture = metal_direct::mtlTexture(surf->texture);
            rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
            rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
            rpd.colorAttachments[0].clearColor = MTLClearColorMake(r, g, b, a);
            id<MTL4RenderCommandEncoder> enc = [cb4 renderCommandEncoderWithDescriptor:rpd];
            require(enc != nil);
            [enc endEncoding];
          }
        }
        const std::uint64_t seq = m4->commitCommandBuffer(rec, kNullObjHandle, 0.0, {});
        require(seq != 0u && m4->waitForSeq(seq));
      };

      // 1) 16 consecutive 16x16 (1 KiB) readbacks reuse a single 4 KiB pooled slot.
      core::SurfaceDesc smallDesc{};
      smallDesc.width = 16u;
      smallDesc.height = 16u;
      smallDesc.format = core::Format::A8R8G8B8;
      smallDesc.renderTarget = true;
      auto smallRt = rbQueue.pool().createSurface(device, {}, smallDesc);
      require(static_cast<bool>(smallRt));

      const auto metalBufBefore = perf::readMetalBufferCount();
      const auto statsBefore = rbQueue.pool().readbackStagingPoolStatsForTest();
      for (unsigned i = 0u; i < 16u; ++i) {
        const std::uint8_t eb = (i & 1u) ? 0xffu : 0x00u;
        const std::uint8_t eg = (i & 2u) ? 0xffu : 0x00u;
        const std::uint8_t er = (i & 4u) ? 0xffu : 0x00u;
        clearSurfaceM4(smallRt, er ? 1.0 : 0.0, eg ? 1.0 : 0.0, eb ? 1.0 : 0.0, 1.0);
        core::ReadbackPixels px{};
        core::ReadbackDesc req{};
        req.source = smallRt;
        req.sourceRect = core::Rect{0, 0, 16, 16};
        require(encoders::readbackSurface(rbQueue, rbQueue.pool(), rbQueue.device(),
                                          rbQueue.limits(), req, px));
        require(px.pitch == 64u && px.bytes.size() == 1024u);
        for (unsigned y = 0u; y < 16u; ++y) {
          for (unsigned x = 0u; x < 16u; ++x) {
            const auto* p = px.bytes.data() + y * 64u + x * 4u;
            require(p[0] == eb && p[1] == eg && p[2] == er && p[3] == 0xffu);
          }
        }
      }
      const auto statsAfter = rbQueue.pool().readbackStagingPoolStatsForTest();
      require(statsAfter.misses - statsBefore.misses == 1u);
      require(statsAfter.hits - statsBefore.hits == 15u);
      require(statsAfter.transientFallbacks - statsBefore.transientFallbacks == 0u);
      require(statsAfter.liveSlots == 1u);
      require(statsAfter.liveBytes == resources::kReadbackStagingMinSlotBytes);
      require(perf::readMetalBufferCount() - metalBufBefore == 1u);

      // 2) Alias mip-0 (StaticDirect/StaticHeap) and mip-1 view (TransientView).
      core::TextureDesc texDesc{};
      texDesc.type = core::TextureType::TwoD;
      texDesc.format = core::Format::A8R8G8B8;
      texDesc.width = 32u;
      texDesc.height = 32u;
      texDesc.depth = 1u;
      texDesc.levels = 2u;
      texDesc.usage = core::UsageRenderTarget;
      texDesc.pool = core::Pool::Default;
      auto tex = rbQueue.pool().createTexture(device, {}, texDesc);
      require(static_cast<bool>(tex));
      core::SurfaceDesc s0Desc{};
      s0Desc.width = 32u;
      s0Desc.height = 32u;
      s0Desc.format = core::Format::A8R8G8B8;
      s0Desc.renderTarget = true;
      core::SurfaceDesc s1Desc = s0Desc;
      s1Desc.width = 16u;
      s1Desc.height = 16u;
      auto mip0 = rbQueue.pool().createSurfaceForTexture(tex, 0u, s0Desc);
      auto mip1 = rbQueue.pool().createSurfaceForTexture(tex, 1u, s1Desc);
      require(static_cast<bool>(mip0) && static_cast<bool>(mip1));
      clearSurfaceM4(mip0, 0.0, 1.0, 0.0, 1.0);
      clearSurfaceM4(mip1, 1.0, 0.0, 0.0, 1.0);
      core::ReadbackPixels mip0Px{}, mip1Px{};
      require(encoders::readbackSurface(rbQueue, rbQueue.pool(), rbQueue.device(), rbQueue.limits(),
                                        core::ReadbackDesc{.source = mip0}, mip0Px));
      require(encoders::readbackSurface(rbQueue, rbQueue.pool(), rbQueue.device(), rbQueue.limits(),
                                        core::ReadbackDesc{.source = mip1}, mip1Px));
      require(mip0Px.pitch == 128u && mip0Px.bytes.size() == 32u * 128u);
      require(mip1Px.pitch == 64u && mip1Px.bytes.size() == 16u * 64u);
      for (std::size_t off = 0u; off < mip0Px.bytes.size(); off += 4u) {
        require(mip0Px.bytes[off + 0u] == 0x00u && mip0Px.bytes[off + 1u] == 0xffu &&
                mip0Px.bytes[off + 2u] == 0x00u && mip0Px.bytes[off + 3u] == 0xffu);
      }
      for (std::size_t off = 0u; off < mip1Px.bytes.size(); off += 4u) {
        require(mip1Px.bytes[off + 0u] == 0x00u && mip1Px.bytes[off + 1u] == 0x00u &&
                mip1Px.bytes[off + 2u] == 0xffu && mip1Px.bytes[off + 3u] == 0xffu);
      }

      // 3) Oversized 1025x1025 (> 4 MiB) falls back to transient pinning safely.
      core::SurfaceDesc bigDesc{};
      bigDesc.width = 1025u;
      bigDesc.height = 1025u;
      bigDesc.format = core::Format::A8R8G8B8;
      bigDesc.renderTarget = true;
      auto bigRt = rbQueue.pool().createSurface(device, {}, bigDesc);
      require(static_cast<bool>(bigRt));
      clearSurfaceM4(bigRt, 0.0, 0.0, 1.0, 1.0);
      core::ReadbackPixels bigPx{};
      require(encoders::readbackSurface(rbQueue, rbQueue.pool(), rbQueue.device(), rbQueue.limits(),
                                        core::ReadbackDesc{.source = bigRt}, bigPx));
      require(bigPx.pitch == 1025u * 4u && bigPx.bytes.size() == 1025u * 1025u * 4u);
      for (const std::size_t idx :
           {std::size_t{0u}, std::size_t{1024u}, std::size_t{512u * 1025u + 512u},
            std::size_t{1024u * 1025u + 1024u}}) {
        const auto* p = bigPx.bytes.data() + idx * 4u;
        require(p[0] == 0xffu && p[1] == 0x00u && p[2] == 0x00u && p[3] == 0xffu);
      }
      const auto statsOver = rbQueue.pool().readbackStagingPoolStatsForTest();
      require(statsOver.transientFallbacks >= 1u);
      require(statsOver.liveBytes <= resources::kReadbackStagingMaxTotalBytes);
    }

    // Zero-work EVENT query tail chunks must elide empty MTL4CommandBuffers and
    // piggyback their completion waterline on the preceding real CB.
    {
      struct EventProbe {
        std::atomic<std::uint64_t> lastSeq{0u};
        std::atomic<std::uint32_t> calls{0u};
      } eventProbe;
      DirectQueryIssueAdapter queryAdapter{};
      queryAdapter.userdata = &eventProbe;
      queryAdapter.issue = [](void* userdata, std::uint64_t /*queryIdentity*/,
                              std::uint32_t /*flags*/,
                              std::uint64_t chunkSeqId) noexcept -> DirectQueryIssueOutcome {
        auto* probe = static_cast<EventProbe*>(userdata);
        probe->lastSeq.store(chunkSeqId, std::memory_order_release);
        probe->calls.fetch_add(1u, std::memory_order_acq_rel);
        return DirectQueryIssueOutcome{.ok = true};
      };
      queryAdapter.isOcclusionQuery = [](void*, std::uint64_t) noexcept { return false; };

      CommandQueue evQueue(device, {});
      require(evQueue.started());
      evQueue.registerDirectAdapters({}, queryAdapter, {});

      core::SurfaceDesc evDesc{};
      evDesc.width = evDesc.height = 4u;
      evDesc.renderTarget = true;
      auto evRt = evQueue.pool().createSurface(device, {}, evDesc);
      require(static_cast<bool>(evRt));

      const auto makeEvClearChunk = [&] {
        D9CCommandChunkWireDrawHeader d{};
        d.sectionCount = 2u;
        d.sectionTableOffset = sizeof(d);
        d.sectionPayloadOffset = sizeof(d) + 2u * sizeof(D9CCommandChunkWireSectionDesc);
        const D9CCommandChunkWireRenderTargetBinding b{0u, 1u, 0u, 0u};
        const D9CViewport vp{0, 0, 4, 4, 0, 1};
        const std::array<D9CCommandChunkWireSectionDesc, 2> secs{
            {{7u, sizeof(b), 1u, d.sectionPayloadOffset, sizeof(b)},
             {9u, sizeof(vp), 1u, d.sectionPayloadOffset + static_cast<unsigned>(sizeof(b)),
              sizeof(vp)}}};
        const auto dBytes = d.sectionPayloadOffset + sizeof(b) + sizeof(vp);
        const D9CCommandChunkWireClear clr{1u, 0xff112233u, 1.0f, 0u, 0u, 0u};
        std::array<D9CCommandChunkWireRecordHeader, 2> recs{
            {{28u, 0u, 0u, static_cast<unsigned>(dBytes), 0u, 0u, 0u, 0u},
             {20u, 0u, static_cast<unsigned>(dBytes), sizeof(clr), 0u, 0u, 0u, 0u}}};
        const D9CCommandChunkWireHandleEntry wh{D9C_CHUNK_HANDLE_KIND_SURFACE, 1u, evRt.value};
        D9CCommandChunkWireHeader hdr{2u,
                                      48u,
                                      32u,
                                      16u,
                                      48u,
                                      2u,
                                      48u + sizeof(recs),
                                      1u,
                                      48u + sizeof(recs) + sizeof(wh),
                                      static_cast<unsigned>(dBytes + sizeof(clr)),
                                      0u,
                                      0u};
        ValidatedWireChunk next;
        auto storage =
            evQueue.directWireSlabPool().tryAcquire(hdr.payloadArenaOffset + hdr.payloadArenaSize);
        require(storage.has_value());
        next.slab = std::move(*storage);
        auto* dst = next.slab.data();
        std::memcpy(dst, &hdr, sizeof(hdr));
        std::memcpy(dst + hdr.recordTableOffset, recs.data(), sizeof(recs));
        std::memcpy(dst + hdr.handleTableOffset, &wh, sizeof(wh));
        auto* p = dst + hdr.payloadArenaOffset;
        std::memcpy(p, &d, sizeof(d));
        std::memcpy(p + d.sectionTableOffset, secs.data(), sizeof(secs));
        std::memcpy(p + d.sectionPayloadOffset, &b, sizeof(b));
        std::memcpy(p + d.sectionPayloadOffset + sizeof(b), &vp, sizeof(vp));
        std::memcpy(p + dBytes, &clr, sizeof(clr));
        next.recordCount = 2u;
        next.handleCount = 1u;
        DirectWireHandleRef ref;
        ref.handle = core::Handle{evRt.value};
        ref.kind = D9C_CHUNK_HANDLE_KIND_SURFACE;
        next.handles.push_back(ref);
        return next;
      };

      const auto makeEventChunk = [&] {
        const D9CCommandChunkWireQueryIssue issue{0u, 1u};
        const D9CCommandChunkWireRecordHeader rec{
            D9C_COMMAND_RECORD_QUERY_ISSUE, 0u, 0u, sizeof(issue), 0u, 0u, 0u, 0u};
        const D9CCommandChunkWireHandleEntry wh{D9C_CHUNK_HANDLE_KIND_QUERY, 1u, 0x9001ull};
        const D9CCommandChunkWireHeader hdr{2u,  48u, 32u, 16u,           48u, 1u,
                                            80u, 1u,  96u, sizeof(issue), 0u,  0u};
        ValidatedWireChunk next;
        auto storage = evQueue.directWireSlabPool().tryAcquire(96u + sizeof(issue));
        require(storage.has_value());
        next.slab = std::move(*storage);
        auto* dst = next.slab.data();
        std::memcpy(dst, &hdr, sizeof(hdr));
        std::memcpy(dst + hdr.recordTableOffset, &rec, sizeof(rec));
        std::memcpy(dst + hdr.handleTableOffset, &wh, sizeof(wh));
        std::memcpy(dst + hdr.payloadArenaOffset, &issue, sizeof(issue));
        next.recordCount = 1u;
        next.handleCount = 1u;
        DirectWireHandleRef ref;
        ref.handle = core::Handle{0x9001ull};
        ref.kind = D9C_CHUNK_HANDLE_KIND_QUERY;
        next.handles.push_back(ref);
        return next;
      };

      const auto cbBeforePair = perf::snapshot().commandBuffers;
      const auto seqBeforePair = evQueue.directEncodeQueue().progress().lastAdmittedSeqId;
      require(evQueue.directEncodeQueue().enqueueWireChunk(makeEvClearChunk(), true));
      require(evQueue.directEncodeQueue().enqueueWireChunk(makeEventChunk(), true));
      evQueue.directEncodeQueue().requestFlush();
      require(evQueue.drainDirectEncodeQueue());
      const auto afterPair = evQueue.directEncodeQueue().progress();
      require(perf::snapshot().commandBuffers - cbBeforePair == 1u);
      require(afterPair.completedSeqId >= seqBeforePair + 2u);
      require(afterPair.pendingCompletions == 0u);
      require(eventProbe.calls.load(std::memory_order_acquire) == 1u);
      require(eventProbe.lastSeq.load(std::memory_order_acquire) == seqBeforePair + 2u);

      const auto cbBeforeIdle = perf::snapshot().commandBuffers;
      require(evQueue.directEncodeQueue().enqueueWireChunk(makeEventChunk(), true));
      require(evQueue.drainDirectEncodeQueue());
      const auto afterIdle = evQueue.directEncodeQueue().progress();
      require(perf::snapshot().commandBuffers - cbBeforeIdle == 0u);
      require(afterIdle.completedSeqId >= seqBeforePair + 3u);
      require(afterIdle.pendingCompletions == 0u);
      require(eventProbe.calls.load(std::memory_order_acquire) == 2u);
      require(eventProbe.lastSeq.load(std::memory_order_acquire) == seqBeforePair + 3u);

      evQueue.unregisterDirectAdapters();
    }
    std::puts(
        "PASS: direct Metal pixels, coalesced tails, failure drain, slab recycling and retirement");
  }
}
