#include "device_c_direct_wire_ingress.hpp"

#include <cassert>
#include <cstring>
#include <iostream>

using namespace dxmt9::d3d9;
using namespace dxmt9::direct_wire;
namespace {
struct Object {
  int retained = 0, released = 0;
};
void retain(std::uint32_t, void* object) noexcept {
  ++static_cast<Object*>(object)->retained;
}
void release(std::uint32_t, void* object) noexcept {
  ++static_cast<Object*>(object)->released;
}
dxmt9::core::Handle project(std::uint32_t, void*) noexcept {
  return {42};
}
dxmt9::core::ChunkBufferBindingCaptureResult capture(
    void* context, std::span<const dxmt9::core::ChunkHandleEntry> resources,
    std::vector<dxmt9::core::ChunkBufferBindingSnapshot>& snapshots) {
  if (!context) {
    for (const auto& resource : resources) {
      if (resource.kind != dxmt9::core::ChunkHandleKind::Buffer) continue;
      dxmt9::core::ChunkBufferBindingSnapshot snapshot;
      snapshot.buffer = resource.handle;
      snapshot.snapshot.metalHandle = 77;
      snapshot.snapshot.byteSize = 128;
      snapshot.requiresCapturedBacking = true;
      snapshot.backingResidency = std::make_shared<int>(1);
      snapshots.push_back(snapshot);
      snapshots.push_back(snapshot);  // Capture adapter must deduplicate.
    }
  }
  return context ? dxmt9::core::ChunkBufferBindingCaptureResult::MissingRequired
                 : dxmt9::core::ChunkBufferBindingCaptureResult::Complete;
}
struct Fixture {
  std::vector<std::byte> bytes;
  CommandChunkEnvelope envelope;
  D9CCommandChunkWireHeader header{};
  Fixture(std::uint32_t opcode, std::span<const std::byte> payload,
          std::span<const D9CCommandChunkWireHandleEntry> handles = {}) {
    header.version = D9C_COMMAND_CHUNK_WIRE_VERSION;
    header.headerSize = sizeof(header);
    header.recordHeaderSize = sizeof(D9CCommandChunkWireRecordHeader);
    header.handleEntrySize = sizeof(D9CCommandChunkWireHandleEntry);
    header.recordTableOffset = sizeof(header);
    header.recordCount = 1;
    header.handleTableOffset = sizeof(header) + sizeof(D9CCommandChunkWireRecordHeader);
    header.handleCount = handles.size();
    header.payloadArenaOffset = header.handleTableOffset + handles.size_bytes();
    header.payloadArenaSize = payload.size();
    bytes.resize(header.payloadArenaOffset + payload.size());
    std::memcpy(bytes.data(), &header, sizeof(header));
    D9CCommandChunkWireRecordHeader record{};
    record.type = opcode;
    record.payloadSize = payload.size();
    record.handleCount = handles.size();
    std::memcpy(bytes.data() + header.recordTableOffset, &record, sizeof(record));
    if (!handles.empty())
      std::memcpy(bytes.data() + header.handleTableOffset, handles.data(), handles.size_bytes());
    if (!payload.empty())
      std::memcpy(bytes.data() + header.payloadArenaOffset, payload.data(), payload.size());
    envelope.recordCount = 1;
    envelope.handleCount = handles.size();
  }
  template <typename T>
  Fixture(std::uint32_t opcode, const T& payload,
          std::span<const D9CCommandChunkWireHandleEntry> handles = {})
      : Fixture(opcode, std::as_bytes(std::span(&payload, 1)), handles) {}
};
void equivalence(Fixture& fixture, WireObjectRegistry& registry, DirectWireIngressHooks hooks,
                 DirectWireSlabPool& pool) {
  ValidatedWireChunk a, b;
  // Reused slabs contain unrelated prior payloads; ingress must overwrite all
  // logical bytes and canonical padding without relying on zeroed allocation.
  {
    auto dirty = pool.tryAcquire(fixture.bytes.size());
    assert(dirty);
    std::memset(dirty->data(), 0xa5, dirty->size());
  }
  const auto validation = validateCommandChunk(fixture.bytes, fixture.envelope);
  if (!validation.valid())
    std::cerr << "invalid fixture opcode "
              << reinterpret_cast<const D9CCommandChunkWireRecordHeader*>(
                     fixture.bytes.data() + fixture.header.recordTableOffset)
                     ->type
              << " status " << static_cast<int>(validation.status) << '\n';
  assert(prepareDirectWireChunk(fixture.bytes, fixture.envelope, registry, hooks, pool, a) ==
         DirectWireIngressStatus::Accepted);
  const auto& h = fixture.header;
  D9CCommandChunkSegmentedTransportV1 transport{};
  transport.header = h;
  transport.recordBytes = h.recordCount * sizeof(D9CCommandChunkWireRecordHeader);
  transport.handleBytes = h.handleCount * sizeof(D9CCommandChunkWireHandleEntry);
  transport.payloadBytes = h.payloadArenaSize;
  const auto role = [&](std::uint32_t offset, std::uint32_t size) {
    return std::span<const std::byte>(fixture.bytes).subspan(offset, size);
  };
  const auto records = role(h.recordTableOffset, transport.recordBytes);
  const auto handles = role(h.handleTableOffset, transport.handleBytes);
  const auto payload = role(h.payloadArenaOffset, transport.payloadBytes);
  const auto token = [](const void* ptr, std::size_t size) {
    const auto value = size ? reinterpret_cast<std::uintptr_t>(ptr) : 0;
    return D9CWireHandle{static_cast<std::uint32_t>(value),
                         static_cast<std::uint32_t>(value >> 32)};
  };
  transport.records = token(records.data(), records.size());
  transport.handles = token(handles.data(), handles.size());
  transport.payload = token(payload.data(), payload.size());
  {
    auto dirty = pool.tryAcquire(fixture.bytes.size());
    assert(dirty);
    std::memset(dirty->data(), 0x5a, dirty->size());
  }
  assert(prepareDirectWireChunk(transport, records, handles, payload, registry, hooks, pool, b) ==
         DirectWireIngressStatus::Accepted);
  assert(a.slab.size() == b.slab.size());
  assert(std::memcmp(a.slab.data(), b.slab.data(), a.slab.size()) == 0);
  assert(std::memcmp(a.slab.data(), fixture.bytes.data(), a.slab.size()) == 0);
  assert(a.hasPresent == b.hasPresent && a.hasReadback == b.hasReadback);
  assert(a.bufferSnapshots.size() == b.bufferSnapshots.size());
  if (!a.bufferSnapshots.empty()) {
    assert(a.bufferSnapshots.size() == 1);
    assert(a.bufferSnapshots[0].backingIdentity == 77);
    assert(a.bufferSnapshots[0].generation == b.bufferSnapshots[0].generation);
    std::weak_ptr<void> residency = a.bufferSnapshots[0].sharedResidency;
    assert(!residency.expired());
    a.chunkSeqId = 1;
    auto completion = a.splitForCompletion();
    assert(completion && !residency.expired());
    DirectWireCompletionRecord moved = std::move(*completion);
    assert(completion->empty() && !moved.retire(0));
    assert(!residency.expired());
    assert(moved.retire(1));
    assert(residency.expired());
  }
}
}  // namespace
int main() {
  WireObjectRegistry registry;
  Object object;
  auto identity = registry.insert(D9C_CHUNK_HANDLE_KIND_QUERY, &object);
  const auto entry = wireHandleEntry(identity);
  DirectWireIngressHooks hooks{retain, release, project, capture, nullptr};
  DirectWireSlabPool pool(4);
  Fixture query(D9C_COMMAND_RECORD_QUERY_ISSUE, D9CCommandChunkWireQueryIssue{0, 1},
                std::span(&entry, 1));
  equivalence(query, registry, hooks, pool);
  assert(object.retained == 2 && object.released == 2 && pool.inUseCount() == 0);
  for (std::uint32_t opcode = 14; opcode <= 19; ++opcode) {
    Fixture constants(opcode, D9CCommandChunkWireSetConst{0, 0});
    equivalence(constants, registry, hooks, pool);
  }
  Fixture present(D9C_COMMAND_RECORD_PRESENT, D9CCommandChunkWirePresent{});
  equivalence(present, registry, hooks, pool);
  D9CCommandChunkWireClear clear{};
  clear.rectOffset = sizeof(clear);
  Fixture clearChunk(D9C_COMMAND_RECORD_CLEAR, clear);
  equivalence(clearChunk, registry, hooks, pool);
  // Sparse draw/apply-state headers share the validator's canonical section
  // table contract; no provider setters or replay carriers are involved.
  for (const auto opcode : {1u, 2u, 28u}) {
    D9CCommandChunkWireDrawHeader draw{};
    if (opcode != 28u) {
      draw.primitiveType = 4;
      draw.primitiveCount = 1;
    }
    draw.sectionTableOffset = sizeof(draw);
    draw.sectionPayloadOffset = sizeof(draw);
    Fixture fixture(opcode, draw);
    equivalence(fixture, registry, hooks, pool);
  }
  for (const auto opcode : {3u, 4u}) {
    D9CCommandChunkWireDrawHeader draw{};
    draw.primitiveType = 4;
    draw.primitiveCount = 1;
    draw.stride = 4;
    draw.numVertices = opcode == 4 ? 3 : 0;
    draw.indexFormat = opcode == 4 ? 101 : 0;
    draw.sectionCount = opcode == 4 ? 2 : 1;
    draw.sectionTableOffset = sizeof(draw);
    draw.sectionPayloadOffset =
        sizeof(draw) + draw.sectionCount * sizeof(D9CCommandChunkWireSectionDesc);
    const auto vertexOffset = draw.sectionPayloadOffset;
    std::vector<std::byte> payload(vertexOffset + 12 + (opcode == 4 ? 8 : 0));
    D9CCommandChunkWireSectionDesc vertex{};
    vertex.kind = D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA;
    vertex.elementSize = 1;
    vertex.count = 12;
    vertex.payloadOffset = vertexOffset + (opcode == 4 ? 8 : 0);
    vertex.byteSize = 12;
    std::memcpy(payload.data(), &draw, sizeof(draw));
    std::memcpy(payload.data() + sizeof(draw) + (opcode == 4 ? sizeof(vertex) : 0), &vertex,
                sizeof(vertex));
    if (opcode == 4) {
      D9CCommandChunkWireSectionDesc index{};
      index.kind = D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA;
      index.elementSize = 1;
      index.count = 6;
      index.payloadOffset = vertexOffset;
      index.byteSize = 6;
      std::memcpy(payload.data() + sizeof(draw), &index, sizeof(index));
    }
    Fixture fixture(opcode, std::span<const std::byte>(payload));
    equivalence(fixture, registry, hooks, pool);
  }
  Object texture, surface, texture2, surface2;
  const auto textureIdentity = registry.insert(D9C_CHUNK_HANDLE_KIND_TEXTURE, &texture);
  const auto surfaceIdentity = registry.insert(D9C_CHUNK_HANDLE_KIND_SURFACE, &surface);
  const auto textureEntry = wireHandleEntry(textureIdentity);
  const auto surfaceEntry = wireHandleEntry(surfaceIdentity);
  Fixture mipmaps(D9C_COMMAND_RECORD_GENERATE_MIPMAPS, D9CCommandChunkWireGenerateMipmaps{0},
                  std::span(&textureEntry, 1));
  equivalence(mipmaps, registry, hooks, pool);
  const auto surfaceEntry2 =
      wireHandleEntry(registry.insert(D9C_CHUNK_HANDLE_KIND_SURFACE, &surface2));
  const auto textureEntry2 =
      wireHandleEntry(registry.insert(D9C_CHUNK_HANDLE_KIND_TEXTURE, &texture2));
  const D9CCommandChunkWireHandleEntry pair[]{surfaceEntry, surfaceEntry2};
  Fixture readback(D9C_COMMAND_RECORD_READBACK, D9CCommandChunkWireReadback{0, 1}, std::span(pair));
  equivalence(readback, registry, hooks, pool);
  Fixture stretch(D9C_COMMAND_RECORD_STRETCH_RECT,
                  D9CCommandChunkWireStretchRect{.srcHandleIndex = 0, .dstHandleIndex = 1},
                  std::span(pair));
  equivalence(stretch, registry, hooks, pool);
  Fixture fill(D9C_COMMAND_RECORD_COLOR_FILL, D9CCommandChunkWireColorFill{.surfaceHandleIndex = 0},
               std::span(&surfaceEntry, 1));
  equivalence(fill, registry, hooks, pool);
  Fixture updateSurface(D9C_COMMAND_RECORD_UPDATE_SURFACE,
                        D9CCommandChunkWireUpdateSurface{.srcHandleIndex = 0, .dstHandleIndex = 1},
                        std::span(pair));
  equivalence(updateSurface, registry, hooks, pool);
  const D9CCommandChunkWireHandleEntry textures[]{textureEntry, textureEntry2};
  Fixture updateTexture(D9C_COMMAND_RECORD_UPDATE_TEXTURE, D9CCommandChunkWireUpdateTexture{0, 1},
                        std::span(textures));
  equivalence(updateTexture, registry, hooks, pool);
  const D9CCommandChunkWireHandleEntry resolveHandles[]{surfaceEntry, textureEntry};
  Fixture resolve(D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE, D9CCommandChunkWireReszDepthResolve{0, 1},
                  std::span(resolveHandles));
  equivalence(resolve, registry, hooks, pool);
  assert(texture.retained == texture.released && surface.retained == surface.released);
  ValidatedWireChunk out;
  const auto reject = [&](Fixture& fixture) {
    const auto retained = object.retained;
    assert(prepareDirectWireChunk(fixture.bytes, fixture.envelope, registry, hooks, pool, out) ==
           DirectWireIngressStatus::InvalidWire);
    assert(object.retained == retained && pool.inUseCount() == 0);
  };
  query.envelope.version = 0;
  reject(query);
  query.envelope.version = D9C_COMMAND_CHUNK_VERSION;
  auto saved = query.bytes;
  query.bytes.pop_back();
  reject(query);
  query.bytes = saved;
  auto* record = reinterpret_cast<D9CCommandChunkWireRecordHeader*>(query.bytes.data() +
                                                                    query.header.recordTableOffset);
  record->type = 5;
  reject(query);
  query.bytes = saved;
  auto* issue = reinterpret_cast<D9CCommandChunkWireQueryIssue*>(query.bytes.data() +
                                                                 query.header.payloadArenaOffset);
  issue->queryHandleIndex = 1;
  reject(query);
  query.bytes = saved;
  auto* handle = reinterpret_cast<D9CCommandChunkWireHandleEntry*>(query.bytes.data() +
                                                                   query.header.handleTableOffset);
  handle->kind = D9C_CHUNK_HANDLE_KIND_BUFFER;
  reject(query);
  query.bytes = saved;
  // Capture must reject versioned buffer admission transactionally, without
  // requiring the legacy raw carrier or touching provider draw state.
  Object buffer;
  const auto bufferIdentity = registry.insert(D9C_CHUNK_HANDLE_KIND_BUFFER, &buffer);
  const auto bufferEntry = wireHandleEntry(bufferIdentity);
  D9CCommandChunkWireDrawHeader state{};
  state.sectionCount = 1;
  state.sectionTableOffset = sizeof(state);
  state.sectionPayloadOffset = sizeof(state) + sizeof(D9CCommandChunkWireSectionDesc);
  D9CCommandChunkWireSectionDesc streamSection{};
  streamSection.kind = D9C_COMMAND_CHUNK_SECTION_STREAM;
  streamSection.elementSize = sizeof(D9CCommandChunkWireStreamBinding);
  streamSection.count = 1;
  streamSection.payloadOffset = state.sectionPayloadOffset;
  streamSection.byteSize = sizeof(D9CCommandChunkWireStreamBinding);
  D9CCommandChunkWireStreamBinding stream{};
  stream.valid = 1;
  stream.stride = 4;
  std::vector<std::byte> bindingBytes(state.sectionPayloadOffset + sizeof(stream));
  std::memcpy(bindingBytes.data(), &state, sizeof(state));
  std::memcpy(bindingBytes.data() + sizeof(state), &streamSection, sizeof(streamSection));
  std::memcpy(bindingBytes.data() + state.sectionPayloadOffset, &stream, sizeof(stream));
  Fixture bindings(D9C_COMMAND_RECORD_APPLY_STATE, std::span<const std::byte>(bindingBytes),
                   std::span(&bufferEntry, 1));
  equivalence(bindings, registry, hooks, pool);
  hooks.context = &buffer;
  assert(prepareDirectWireChunk(bindings.bytes, bindings.envelope, registry, hooks, pool, out) ==
         DirectWireIngressStatus::MissingSnapshot);
  assert(buffer.retained == buffer.released && pool.inUseCount() == 0);
  hooks.context = nullptr;
  DirectWireSlabPool empty(0);
  assert(prepareDirectWireChunk(query.bytes, query.envelope, registry, hooks, empty, out) ==
         DirectWireIngressStatus::NoStorage);
  hooks.context = &object;
  assert(prepareDirectWireChunk(query.bytes, query.envelope, registry, hooks, pool, out) ==
         DirectWireIngressStatus::MissingSnapshot);
  hooks.context = nullptr;
  DirectEncodeQueue queue(1);
  for (int i = 0; i < 3; ++i) {
    assert(prepareDirectWireChunk(query.bytes, query.envelope, registry, hooks, pool, out) ==
           DirectWireIngressStatus::Accepted);
    assert(submitDirectWireChunk(std::move(out), queue, false) ==
           (i == 0 ? DirectWireIngressStatus::Accepted : DirectWireIngressStatus::QueueRejected));
  }
  DirectQueueItem item;
  assert(queue.dequeueNext(item, false));
  auto& wire = std::get<ValidatedWireChunk>(item.payload);
  assert(wire.slab.finishDecode());
  auto completion = wire.splitForCompletion();
  assert(completion && queue.recordPendingCompletion(std::move(*completion)));
  assert(queue.markItemEncoded(item.fifoOrdinal));
  assert(queue.advanceWaterlineAndRetire(1, 0));
  queue.enterFailStop();
  assert(prepareDirectWireChunk(query.bytes, query.envelope, registry, hooks, pool, out) ==
         DirectWireIngressStatus::Accepted);
  assert(submitDirectWireChunk(std::move(out), queue, false) ==
         DirectWireIngressStatus::QueueRejected);
  assert(object.retained == object.released && pool.inUseCount() == 0);
  assert(registry.erase(identity, &object));
  assert(prepareDirectWireChunk(query.bytes, query.envelope, registry, hooks, pool, out) ==
         DirectWireIngressStatus::UnresolvedHandle);
  assert(pool.inUseCount() == 0);

  // Worker-deferred section validation: validateSegmentedChunkIngressHeader validates
  // envelope, handles, canonical layout/padding, and fixed records synchronously
  // while leaving sparse draw/apply section bodies for worker validation.
  {
    const auto& bh = bindings.header;
    D9CCommandChunkSegmentedTransportV1 seg{};
    seg.header = bh;
    seg.recordBytes = bh.recordCount * sizeof(D9CCommandChunkWireRecordHeader);
    seg.handleBytes = bh.handleCount * sizeof(D9CCommandChunkWireHandleEntry);
    seg.payloadBytes = bh.payloadArenaSize;
    std::vector<std::byte> corruptSparse = bindings.bytes;
    // Corrupt sectionCount inside the APPLY_STATE draw header without altering wire record size.
    auto* sparseHdr = reinterpret_cast<D9CCommandChunkWireDrawHeader*>(corruptSparse.data() +
                                                                       bh.payloadArenaOffset);
    sparseHdr->sectionCount = 99u;
    const auto recSpan =
        std::span<const std::byte>(corruptSparse).subspan(bh.recordTableOffset, seg.recordBytes);
    const auto hdlSpan =
        std::span<const std::byte>(corruptSparse).subspan(bh.handleTableOffset, seg.handleBytes);
    const auto paySpan =
        std::span<const std::byte>(corruptSparse).subspan(bh.payloadArenaOffset, seg.payloadBytes);
    ImportedChunkView hdrView{};
    assert(validateSegmentedChunkIngressHeader(seg, recSpan, hdlSpan, paySpan, bindings.envelope,
                                               &hdrView)
               .valid());
    assert(
        !validateSegmentedCommandChunk(seg, recSpan, hdlSpan, paySpan, bindings.envelope).valid());
    assert(!validateCommandChunk(corruptSparse, bindings.envelope).valid());

    // Valid sparse chunk passes both ingress-header and full worker validation.
    const auto okRec =
        std::span<const std::byte>(bindings.bytes).subspan(bh.recordTableOffset, seg.recordBytes);
    const auto okHdl =
        std::span<const std::byte>(bindings.bytes).subspan(bh.handleTableOffset, seg.handleBytes);
    const auto okPay =
        std::span<const std::byte>(bindings.bytes).subspan(bh.payloadArenaOffset, seg.payloadBytes);
    assert(
        validateSegmentedChunkIngressHeader(seg, okRec, okHdl, okPay, bindings.envelope, &hdrView)
            .valid());
    assert(validateCommandChunk(bindings.bytes, bindings.envelope).valid());

    // Fixed records (e.g. QueryIssue) are still validated synchronously on ingress.
    const auto& qh = query.header;
    D9CCommandChunkSegmentedTransportV1 qSeg{};
    qSeg.header = qh;
    qSeg.recordBytes = qh.recordCount * sizeof(D9CCommandChunkWireRecordHeader);
    qSeg.handleBytes = qh.handleCount * sizeof(D9CCommandChunkWireHandleEntry);
    qSeg.payloadBytes = qh.payloadArenaSize;
    std::vector<std::byte> corruptQuery = query.bytes;
    auto* qi = reinterpret_cast<D9CCommandChunkWireQueryIssue*>(corruptQuery.data() +
                                                                qh.payloadArenaOffset);
    qi->queryHandleIndex = 77u;
    assert(
        !validateSegmentedChunkIngressHeader(qSeg,
                                             std::span<const std::byte>(corruptQuery)
                                                 .subspan(qh.recordTableOffset, qSeg.recordBytes),
                                             std::span<const std::byte>(corruptQuery)
                                                 .subspan(qh.handleTableOffset, qSeg.handleBytes),
                                             std::span<const std::byte>(corruptQuery)
                                                 .subspan(qh.payloadArenaOffset, qSeg.payloadBytes),
                                             query.envelope)
             .valid());

    // Duplicate handle entry or count mismatch still fails synchronously on ingress.
    CommandChunkEnvelope badEnv = bindings.envelope;
    badEnv.recordCount = 2;
    assert(!validateSegmentedChunkIngressHeader(seg, okRec, okHdl, okPay, badEnv).valid());
  }
  std::cout << "direct wire ingress transaction checks passed\n";
}
