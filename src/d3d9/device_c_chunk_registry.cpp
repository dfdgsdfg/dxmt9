#include "device_c_provider.hpp"
#include "device_c_chunk_registry.hpp"

#include <atomic>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace dxmt9::d3d9 {

namespace {

std::atomic<std::uint64_t> gNextWireRegistryId{1u};

// Retain callbacks run while the registry mutex is held so the resolved raw
// pointer cannot race with erase/destruction.  They are deliberately a
// non-reentrant contract: returning false before taking the mutex turns an
// accidental callback re-entry into a safe fail-closed result rather than a
// self-deadlock in every build type.
thread_local bool gWireRegistryRetainCallbackActive = false;

bool wireRegistryRetainCallbackActive() noexcept {
  return gWireRegistryRetainCallbackActive;
}

class WireRegistryRetainCallbackScope {
public:
  WireRegistryRetainCallbackScope() noexcept { gWireRegistryRetainCallbackActive = true; }
  ~WireRegistryRetainCallbackScope() { gWireRegistryRetainCallbackActive = false; }
};

std::uint32_t allocateWireRegistryId() {
  const auto id = gNextWireRegistryId.fetch_add(1u, std::memory_order_relaxed);
  if (id == 0u || id > std::numeric_limits<std::uint32_t>::max()) {
    throw std::overflow_error("wire object registry ID space exhausted");
  }
  return static_cast<std::uint32_t>(id);
}

}  // namespace

WireObjectRegistry::WireObjectRegistry() : registryId_(allocateWireRegistryId()) {}

WireObjectRegistry::~WireObjectRegistry() {
  for (auto& p : pages_) {
    delete p.load(std::memory_order_relaxed);
  }
}

bool WireObjectRegistry::identityMatchesLocked(const Slot& slot, std::uint32_t kind,
                                               std::uint32_t generation) noexcept {
  if (generation == 0u || kind > D9C_CHUNK_HANDLE_KIND_QUERY) return false;
  const std::uint64_t expected = packMeta(kind, generation, true, false);
  return slot.meta.load(std::memory_order_relaxed) == expected &&
         slot.object.load(std::memory_order_relaxed) != nullptr;
}

bool WireObjectRegistry::readVerifiedObjectLockFree(const Slot& slot, std::uint32_t kind,
                                                    std::uint32_t generation,
                                                    void*& outObject) noexcept {
  if (generation == 0u || kind > D9C_CHUNK_HANDLE_KIND_QUERY) return false;
  const std::uint64_t expected = packMeta(kind, generation, true, false);
  if (slot.meta.load(std::memory_order_acquire) != expected) {
    return false;
  }
  void* obj = slot.object.load(std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_acquire);
  if (slot.meta.load(std::memory_order_relaxed) != expected || !obj) {
    return false;
  }
  outObject = obj;
  return true;
}

D9CWireObjectIdentity WireObjectRegistry::insert(std::uint32_t kind, void* object) {
  if (wireRegistryRetainCallbackActive()) {
    return {};
  }
  if (!object || kind > D9C_CHUNK_HANDLE_KIND_QUERY) {
    return {};
  }

  std::lock_guard lock(mutex_);
  std::uint32_t slotIndex = 0u;
  if (!freeSlots_.empty()) {
    slotIndex = freeSlots_.back();
    freeSlots_.pop_back();
  } else {
    if (nextSlot_ >= kMaxPages * kPageSize) {
      return {};
    }
    slotIndex = nextSlot_++;
  }

  const std::size_t pageIdx = static_cast<std::size_t>(slotIndex) >> kPageShift;
  SlotPage* page = pages_[pageIdx].load(std::memory_order_relaxed);
  if (!page) {
    page = new (std::nothrow) SlotPage();
    if (!page) {
      return {};
    }
    pages_[pageIdx].store(page, std::memory_order_release);
  }

  auto& slot = page->slots[slotIndex & kPageMask];
  const std::uint64_t curMeta = slot.meta.load(std::memory_order_relaxed);
  const bool retired = (curMeta & kMetaRetiredBit) != 0u;
  const bool occupied = (curMeta & kMetaOccupiedBit) != 0u;
  const std::uint32_t generation = static_cast<std::uint32_t>(curMeta & 0xffffffffu);
  if (retired || occupied || generation == 0u ||
      slot.object.load(std::memory_order_relaxed) != nullptr) {
    return {};
  }

  slot.object.store(object, std::memory_order_relaxed);
  slot.meta.store(packMeta(kind, generation, true, false), std::memory_order_release);
  ++activeCount_;
  return D9CWireObjectIdentity{
      .kind = kind,
      .generation = generation,
      .objectId = (static_cast<std::uint64_t>(registryId_) << 32u) |
                  (static_cast<std::uint64_t>(slotIndex) + 1u),
  };
}

bool WireObjectRegistry::erase(const D9CWireObjectIdentity& identity, const void* object) {
  if (wireRegistryRetainCallbackActive()) {
    return false;
  }
  if (!object || identity.objectId == 0u || identity.generation == 0u) {
    return false;
  }

  std::lock_guard lock(mutex_);
  auto* slot = findLocked(identity.objectId);
  if (!slot || !identityMatchesLocked(*slot, identity.kind, identity.generation) ||
      slot->object.load(std::memory_order_relaxed) != object) {
    return false;
  }

  const auto advance = advanceGeneration(identity.generation);
  // Publish unoccupied + bumped generation BEFORE clearing object pointer.
  slot->meta.store(packMeta(0u, advance.generation, false, advance.retired),
                   std::memory_order_release);
  slot->object.store(nullptr, std::memory_order_relaxed);
  --activeCount_;
  if (!advance.retired) {
    freeSlots_.push_back(static_cast<std::uint32_t>((identity.objectId & 0xffffffffu) - 1u));
  }
  return true;
}

bool WireObjectRegistry::contains(const D9CWireObjectIdentity& identity, const void* object) const {
  if (wireRegistryRetainCallbackActive()) {
    return false;
  }
  const auto* slot = findLockFree(identity.objectId);
  void* resolved = nullptr;
  if (!slot || !readVerifiedObjectLockFree(*slot, identity.kind, identity.generation, resolved)) {
    return false;
  }
  return !object || resolved == object;
}

bool WireObjectRegistry::resolveBorrowedBatch(std::uint32_t kind,
                                              std::span<const D9CBufferRangeUpload> entries,
                                              std::span<void*> objects) const {
  if (wireRegistryRetainCallbackActive() || objects.size() != entries.size()) {
    return false;
  }
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto* slot = findLockFree(entries[i].objectId);
    void* resolved = nullptr;
    if (!slot || !readVerifiedObjectLockFree(*slot, kind, entries[i].generation, resolved)) {
      return false;
    }
    objects[i] = resolved;
  }
  return true;
}

bool WireObjectRegistry::resolveAndRetain(std::span<const D9CCommandChunkWireHandleEntry> entries,
                                          std::span<void*> objects, RetainFn retain) const {
  if (wireRegistryRetainCallbackActive()) {
    return false;
  }
  if (objects.size() != entries.size() || (!entries.empty() && !retain)) {
    return false;
  }

  std::lock_guard lock(mutex_);
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto* slot = findLocked(entries[i].objectId);
    if (!slot || !identityMatchesLocked(*slot, entries[i].kind, entries[i].generation)) {
      return false;
    }
  }

  WireRegistryRetainCallbackScope callbackScope;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto* slot = findLocked(entries[i].objectId);
    objects[i] = slot->object.load(std::memory_order_relaxed);
    retain(entries[i].kind, objects[i]);
  }
  return true;
}

std::size_t WireObjectRegistry::activeCount() const {
  if (wireRegistryRetainCallbackActive()) {
    return 0u;
  }
  std::lock_guard lock(mutex_);
  return activeCount_;
}

bool WireObjectRegistry::snapshotAndRetainKind(std::uint32_t kind, std::size_t limit,
                                               std::vector<RetainedEntry>& out,
                                               RetainFn retain) const {
  if (!out.empty() || !retain || kind > D9C_CHUNK_HANDLE_KIND_QUERY ||
      wireRegistryRetainCallbackActive())
    return false;
  std::lock_guard lock(mutex_);
  std::vector<RetainedEntry> pending;
  for (std::uint32_t i = 0u; i < nextSlot_; ++i) {
    const SlotPage* page = pages_[i >> kPageShift].load(std::memory_order_relaxed);
    if (!page) continue;
    const auto& slot = page->slots[i & kPageMask];
    const std::uint64_t m = slot.meta.load(std::memory_order_relaxed);
    if ((m & kMetaRetiredBit) != 0u || (m & kMetaOccupiedBit) == 0u) continue;
    const std::uint32_t slotKind = static_cast<std::uint32_t>((m >> 32u) & 0xffu);
    const std::uint32_t slotGen = static_cast<std::uint32_t>(m & 0xffffffffu);
    void* obj = slot.object.load(std::memory_order_relaxed);
    if (slotKind != kind || slotGen == 0u || !obj) continue;
    if (pending.size() == limit) return false;
    pending.push_back({{kind, slotGen,
                        (std::uint64_t(registryId_) << 32u) | (static_cast<std::uint64_t>(i) + 1u)},
                       obj});
  }
  WireRegistryRetainCallbackScope callbackScope;
  for (const auto& entry : pending)
    retain(kind, entry.object);
  out = std::move(pending);
  return true;
}

const WireObjectRegistry::Slot* WireObjectRegistry::findLockFree(
    std::uint64_t objectId) const noexcept {
  if (objectId == 0u) {
    return nullptr;
  }
  const auto registryId = static_cast<std::uint32_t>(objectId >> 32u);
  const auto slotId = static_cast<std::uint32_t>(objectId & 0xffffffffu);
  if (registryId != registryId_ || slotId == 0u) {
    return nullptr;
  }
  const std::uint32_t slotIndex = slotId - 1u;
  const std::size_t pageIdx = static_cast<std::size_t>(slotIndex) >> kPageShift;
  if (pageIdx >= kMaxPages) {
    return nullptr;
  }
  const SlotPage* page = pages_[pageIdx].load(std::memory_order_acquire);
  if (!page) {
    return nullptr;
  }
  return &page->slots[slotIndex & kPageMask];
}

const WireObjectRegistry::Slot* WireObjectRegistry::findLocked(std::uint64_t objectId) const {
  if (objectId == 0u) {
    return nullptr;
  }
  const auto registryId = static_cast<std::uint32_t>(objectId >> 32u);
  const auto slotId = static_cast<std::uint32_t>(objectId & 0xffffffffu);
  if (registryId != registryId_ || slotId == 0u || slotId > nextSlot_) {
    return nullptr;
  }
  const std::uint32_t slotIndex = slotId - 1u;
  const SlotPage* page =
      pages_[static_cast<std::size_t>(slotIndex) >> kPageShift].load(std::memory_order_relaxed);
  if (!page) {
    return nullptr;
  }
  return &page->slots[slotIndex & kPageMask];
}

WireObjectRegistry::Slot* WireObjectRegistry::findLocked(std::uint64_t objectId) {
  return const_cast<Slot*>(static_cast<const WireObjectRegistry*>(this)->findLocked(objectId));
}

}  // namespace dxmt9::d3d9

namespace {

template <typename Object>
int32_t copyWireIdentity(Object* object, std::uint32_t expectedKind, D9CWireObjectIdentity* out) {
  if (!out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  std::memset(out, 0, sizeof(*out));
  if (!object || !object->device || object->wireIdentity.kind != expectedKind ||
      !object->device->wireObjects.contains(object->wireIdentity, object)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  *out = object->wireIdentity;
  return dxmt9::core::D3D_OK;
}

}  // namespace

extern "C" int32_t dxmt9c_device_negotiate_command_chunk(D9CDevice* device,
                                                         D9CCommandChunkNegotiation* negotiation) {
  if (!device || !negotiation) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }

  const auto peSupportedVersions = negotiation->peSupportedVersions;
  const auto pePreferredVersion = negotiation->pePreferredVersion;
  const auto peSupportedTransports = negotiation->peSupportedTransports;
  const auto pePreferredTransport = negotiation->pePreferredTransport;
  negotiation->unixSupportedVersions = D9C_COMMAND_CHUNK_CAP_CURRENT;
  negotiation->selectedVersion = 0u;
  negotiation->unixSupportedTransports =
      D9C_COMMAND_CHUNK_TRANSPORT_CONTIGUOUS | D9C_COMMAND_CHUNK_TRANSPORT_SEGMENTED_V1;
  negotiation->selectedTransport = 0u;

  if (device->commandChunkNegotiated &&
      (device->commandChunkPeSupportedVersions != peSupportedVersions ||
       device->commandChunkPePreferredVersion != pePreferredVersion ||
       device->commandChunkPeSupportedTransports != peSupportedTransports ||
       device->commandChunkPePreferredTransport != pePreferredTransport)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }

  const auto common = peSupportedVersions & negotiation->unixSupportedVersions;
  if (pePreferredVersion != D9C_COMMAND_CHUNK_VERSION ||
      (common & D9C_COMMAND_CHUNK_CAP_CURRENT) == 0u) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }

  negotiation->selectedVersion = D9C_COMMAND_CHUNK_VERSION;
  const auto transportCommon = peSupportedTransports & negotiation->unixSupportedTransports;
  // Zero is the legacy PE shape: retain contiguous as the compatibility
  // default. A nonzero preference is forced and must be jointly supported.
  const auto preferred = pePreferredTransport;
  if (preferred != 0u && (preferred & transportCommon) == 0u) {
    negotiation->selectedTransport = 0u;
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  const auto selected = preferred != 0u
                            ? preferred
                            : ((transportCommon & D9C_COMMAND_CHUNK_TRANSPORT_CONTIGUOUS) != 0u
                                   ? D9C_COMMAND_CHUNK_TRANSPORT_CONTIGUOUS
                               : (transportCommon & D9C_COMMAND_CHUNK_TRANSPORT_SEGMENTED_V1)
                                   ? D9C_COMMAND_CHUNK_TRANSPORT_SEGMENTED_V1
                                   : D9C_COMMAND_CHUNK_TRANSPORT_CONTIGUOUS);
  if (selected != D9C_COMMAND_CHUNK_TRANSPORT_CONTIGUOUS &&
      selected != D9C_COMMAND_CHUNK_TRANSPORT_SEGMENTED_V1) {
    negotiation->selectedTransport = 0u;
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  negotiation->selectedTransport = selected;
  if (!device->commandChunkNegotiated) {
    device->commandChunkNegotiated = true;
    device->commandChunkPeSupportedVersions = peSupportedVersions;
    device->commandChunkPePreferredVersion = pePreferredVersion;
    device->commandChunkPeSupportedTransports = peSupportedTransports;
    device->commandChunkPePreferredTransport = pePreferredTransport;
  }
  device->commandChunkTransport = selected;
  return dxmt9::core::D3D_OK;
}

extern "C" int32_t dxmt9c_texture_get_wire_identity(D9CTexture* texture,
                                                    D9CWireObjectIdentity* out) {
  return copyWireIdentity(texture, D9C_CHUNK_HANDLE_KIND_TEXTURE, out);
}

extern "C" int32_t dxmt9c_buffer_get_wire_identity(D9CBuffer* buffer, D9CWireObjectIdentity* out) {
  return copyWireIdentity(buffer, D9C_CHUNK_HANDLE_KIND_BUFFER, out);
}

extern "C" int32_t dxmt9c_surface_get_wire_identity(D9CSurface* surface,
                                                    D9CWireObjectIdentity* out) {
  return copyWireIdentity(surface, D9C_CHUNK_HANDLE_KIND_SURFACE, out);
}

extern "C" int32_t dxmt9c_shader_get_wire_identity(D9CShader* shader, D9CWireObjectIdentity* out) {
  return copyWireIdentity(shader, D9C_CHUNK_HANDLE_KIND_SHADER, out);
}

extern "C" int32_t dxmt9c_vdecl_get_wire_identity(D9CVertexDecl* declaration,
                                                  D9CWireObjectIdentity* out) {
  return copyWireIdentity(declaration, D9C_CHUNK_HANDLE_KIND_VERTEX_DECL, out);
}

extern "C" int32_t dxmt9c_query_get_wire_identity(D9CQuery* query, D9CWireObjectIdentity* out) {
  return copyWireIdentity(query, D9C_CHUNK_HANDLE_KIND_QUERY, out);
}
