#include "device_c_direct_wire_ingress.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>

namespace dxmt9::d3d9 {
namespace {
using namespace direct_wire;
struct WrapperLease {
  std::uint32_t kind = 0;
  void* object = nullptr;
  void (*release)(std::uint32_t, void*) noexcept = nullptr;
};
void releaseWrapper(void* token) noexcept {
  std::unique_ptr<WrapperLease> lease(static_cast<WrapperLease*>(token));
  lease->release(lease->kind, lease->object);
}
void releaseBacking(void* token) noexcept {
  delete static_cast<std::shared_ptr<void>*>(token);
}
DirectWireIngressStatus capture(const ImportedChunkView& view,
    const WireObjectRegistry& registry, const DirectWireIngressHooks& hooks,
    DirectWireSlabPool& pool, ValidatedWireChunk& out) {
  for (const auto& record : view.records) {
    if (!isValidDirectWireV2Opcode(record.type)) return DirectWireIngressStatus::InvalidWire;
  }
  if (!hooks.retain || !hooks.release || !hooks.project)
    return DirectWireIngressStatus::UnresolvedHandle;

  ValidatedWireChunk candidate;
  const auto bytes = static_cast<std::size_t>(view.header.payloadArenaOffset) +
      view.header.payloadArenaSize;
  auto slab = pool.tryAcquire(bytes);
  if (!slab) return DirectWireIngressStatus::NoStorage;
  candidate.slab = std::move(*slab);
  std::memset(candidate.slab.data(), 0, bytes);
  std::memcpy(candidate.slab.data(), &view.header, sizeof(view.header));
  const auto copy = [&](std::size_t offset, const void* data, std::size_t size) {
    if (size) std::memcpy(candidate.slab.data() + offset, data, size);
  };
  copy(view.header.recordTableOffset, view.records.data(), view.records.size_bytes());
  copy(view.header.handleTableOffset, view.handles.data(), view.handles.size_bytes());
  copy(view.header.payloadArenaOffset, view.payloadArena.data(), view.payloadArena.size());

  candidate.handles.resize(view.handles.size());
  std::vector<void*> objects(view.handles.size());
  std::vector<std::unique_ptr<WrapperLease>> leases;
  leases.reserve(view.handles.size());
  for (const auto& entry : view.handles)
    leases.push_back(std::make_unique<WrapperLease>(WrapperLease{entry.kind, nullptr, hooks.release}));
  if (!registry.resolveAndRetain(view.handles, objects, hooks.retain))
    return DirectWireIngressStatus::UnresolvedHandle;
  // Everything below this point is guarded, including projection/capture and
  // allocation failures. Installing the preallocated leases cannot throw.
  for (std::size_t i = 0; i < objects.size(); ++i) {
    leases[i]->object = objects[i];
    candidate.handles[i].retainedOwner = DirectWireOwner(leases[i].release(), releaseWrapper);
  }
  std::vector<core::ChunkHandleEntry> resources;
  resources.reserve(objects.size());
  for (std::size_t i = 0; i < objects.size(); ++i) {
    if (!objects[i]) return DirectWireIngressStatus::UnresolvedHandle;
    auto& ref = candidate.handles[i];
    ref.kind = view.handles[i].kind;
    ref.objectId = static_cast<std::uint32_t>(view.handles[i].objectId);
    ref.generation = view.handles[i].generation;
    ref.handle = hooks.project(ref.kind, objects[i]);
    const bool arenaResource = ref.kind == D9C_CHUNK_HANDLE_KIND_TEXTURE ||
        ref.kind == D9C_CHUNK_HANDLE_KIND_SURFACE || ref.kind == D9C_CHUNK_HANDLE_KIND_BUFFER;
    if (arenaResource && !ref.handle.value) return DirectWireIngressStatus::UnresolvedHandle;
    if (arenaResource)
      resources.push_back({static_cast<core::ChunkHandleKind>(ref.kind), ref.handle});
  }
  std::sort(resources.begin(), resources.end(), [](const auto& a, const auto& b) {
    return a.handle.value < b.handle.value ||
        (a.handle == b.handle && a.kind < b.kind);
  });
  resources.erase(std::unique(resources.begin(), resources.end(), [](const auto& a, const auto& b) {
    return a.handle == b.handle && a.kind == b.kind;
  }), resources.end());
  std::vector<core::ChunkBufferBindingSnapshot> snapshots;
  const bool hasBuffer = std::any_of(view.handles.begin(), view.handles.end(), [](const auto& h) {
    return h.kind == D9C_CHUNK_HANDLE_KIND_BUFFER;
  });
  if ((!hooks.capture && hasBuffer) || (hooks.capture &&
      hooks.capture(hooks.context, resources, snapshots) ==
          core::ChunkBufferBindingCaptureResult::MissingRequired))
    return DirectWireIngressStatus::MissingSnapshot;
  std::sort(snapshots.begin(), snapshots.end(), [](const auto& a, const auto& b) {
    return a.buffer.value < b.buffer.value;
  });
  snapshots.erase(std::unique(snapshots.begin(), snapshots.end(), [](const auto& a, const auto& b) {
    return a.buffer == b.buffer;
  }), snapshots.end());
  candidate.bufferSnapshots.reserve(snapshots.size());
  for (const auto& snapshot : snapshots) {
    // Non-versioned buffers have no captured backing; the encoder resolves
    // their retained pool record. An empty entry would mask that valid record.
    if (!snapshot.requiresCapturedBacking && !snapshot.snapshot.valid()) continue;
    if (snapshot.requiresCapturedBacking &&
        (!snapshot.snapshot.valid() || !snapshot.backingResidency))
      return DirectWireIngressStatus::MissingSnapshot;
    DirectWireBufferSnapshot ref;
    ref.buffer = snapshot.buffer;
    const auto handle = std::find_if(candidate.handles.begin(), candidate.handles.end(),
        [&](const auto& h) { return h.kind == D9C_CHUNK_HANDLE_KIND_BUFFER && h.handle == ref.buffer; });
    if (handle == candidate.handles.end()) return DirectWireIngressStatus::MissingSnapshot;
    ref.objectId = handle->objectId;
    ref.generation = handle->generation;
    ref.backingIdentity = snapshot.snapshot.metalHandle;
    ref.contentsAddress = snapshot.snapshot.contentsAddress;
    ref.size = snapshot.snapshot.byteSize;
    ref.contentRevision = snapshot.snapshot.contentRevision;
    if (snapshot.backingResidency)
      ref.residency = DirectWireOwner(new std::shared_ptr<void>(snapshot.backingResidency), releaseBacking);
    candidate.bufferSnapshots.push_back(std::move(ref));
  }
  candidate.recordCount = view.header.recordCount;
  candidate.handleCount = view.header.handleCount;
  for (const auto& record : view.records) {
    candidate.hasPresent |= record.type == D9C_COMMAND_RECORD_PRESENT;
    candidate.hasReadback |= record.type == D9C_COMMAND_RECORD_READBACK;
  }
  out = std::move(candidate);
  return DirectWireIngressStatus::Accepted;
}
} // namespace

DirectWireIngressStatus prepareDirectWireChunk(std::span<const std::byte> blob,
    const CommandChunkEnvelope& envelope, const WireObjectRegistry& registry,
    const DirectWireIngressHooks& hooks, direct_wire::DirectWireSlabPool& pool,
    direct_wire::ValidatedWireChunk& out) noexcept {
  try {
    ImportedChunkView view;
    if (blob.empty() || blob.size() > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES ||
        !validateCommandChunk(blob, envelope, &view).valid())
      return DirectWireIngressStatus::InvalidWire;
    return capture(view, registry, hooks, pool, out);
  } catch (...) { return DirectWireIngressStatus::AllocationFailed; }
}
DirectWireIngressStatus prepareDirectWireChunk(
    const D9CCommandChunkSegmentedTransportV1& transport,
    std::span<const std::byte> records, std::span<const std::byte> handles,
    std::span<const std::byte> payload, const WireObjectRegistry& registry,
    const DirectWireIngressHooks& hooks, direct_wire::DirectWireSlabPool& pool,
    direct_wire::ValidatedWireChunk& out) noexcept {
  try {
    ImportedChunkView view;
    const CommandChunkEnvelope envelope{D9C_COMMAND_CHUNK_VERSION,
        transport.header.recordCount, transport.header.handleCount, transport.producerIdentity};
    if (!validateSegmentedCommandChunk(transport, records, handles, payload, envelope, &view).valid())
      return DirectWireIngressStatus::InvalidWire;
    return capture(view, registry, hooks, pool, out);
  } catch (...) { return DirectWireIngressStatus::AllocationFailed; }
}
DirectWireIngressStatus submitDirectWireChunk(direct_wire::ValidatedWireChunk&& chunk,
    direct_wire::DirectEncodeQueue& queue, bool waitIfFull) noexcept {
  try {
    return queue.enqueueWireChunk(std::move(chunk), waitIfFull)
        ? DirectWireIngressStatus::Accepted : DirectWireIngressStatus::QueueRejected;
  } catch (...) { return DirectWireIngressStatus::AllocationFailed; }
}
} // namespace dxmt9::d3d9
