// SPDX-License-Identifier: MIT
#include "segmented_transport_registry_abi.h"

#include "device_c_chunk_registry.hpp"
#include "device_c_chunk_validate.hpp"
#include "dxmt9_segmented_slot_table.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

namespace {

using namespace dxmt9::d3d9;

constexpr size_t kNumLocalSlots = 16u;

struct DummyObject {
  uint32_t kind = 0u;
  uint32_t seq = 0u;
  int64_t refCount = 0;
};

struct SlotTracker {
  bool occupied = false;
  D9CWireObjectIdentity id{};
  DummyObject* obj = nullptr;
};

thread_local int64_t gRetainCount = 0;
thread_local uint64_t gReentrantGuardsVerified = 0;
thread_local const WireObjectRegistry* gActiveRegistry = nullptr;
thread_local D9CWireObjectIdentity gProbeId{};

void retainCallback(uint32_t kind, void* object) noexcept {
  auto* obj = static_cast<DummyObject*>(object);
  if (obj && obj->kind == kind) {
    obj->refCount += 1;
    gRetainCount += 1;
  }
  // Verify re-entrant registry calls inside RetainFn fail closed.
  if (gActiveRegistry != nullptr && gProbeId.objectId != 0u) {
    if (!gActiveRegistry->contains(gProbeId) &&
        gActiveRegistry->activeCount() == 0u) {
      gReentrantGuardsVerified += 1u;
    }
  }
}

D9CWireHandle makeWireHandle(const void* ptr) noexcept {
  const auto addr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ptr));
  return D9CWireHandle{
      static_cast<uint32_t>(addr & 0xffffffffu),
      static_cast<uint32_t>(addr >> 32u),
  };
}

void buildValidSegmentedUpdateTexture(
    uint32_t value, D9CCommandChunkSegmentedTransportV1& transport,
    std::array<std::byte, sizeof(D9CCommandChunkWireRecordHeader)>& recBytes,
    std::array<std::byte, 2u * sizeof(D9CCommandChunkWireHandleEntry)>&
        handleBytes,
    std::array<std::byte, sizeof(D9CCommandChunkWireUpdateTexture)>& payBytes,
    CommandChunkEnvelope& envelope) noexcept {
  std::memset(&transport, 0, sizeof(transport));
  recBytes.fill(std::byte{0});
  handleBytes.fill(std::byte{0});
  payBytes.fill(std::byte{0});

  const std::array<D9CCommandChunkWireHandleEntry, 2u> rawHandles{{
      {D9C_CHUNK_HANDLE_KIND_TEXTURE, 1u, 0x810000001ull + value},
      {D9C_CHUNK_HANDLE_KIND_TEXTURE, 2u, 0x810000002ull + value},
  }};
  std::memcpy(handleBytes.data(), rawHandles.data(), handleBytes.size());

  const D9CCommandChunkWireUpdateTexture update{0u, 1u};
  std::memcpy(payBytes.data(), &update, sizeof(update));

  D9CCommandChunkWireRecordHeader rec{};
  rec.type = D9C_COMMAND_RECORD_UPDATE_TEXTURE;
  rec.flags = 0u;
  rec.payloadOffset = 0u;
  rec.payloadSize = sizeof(D9CCommandChunkWireUpdateTexture);
  rec.firstHandle = 0u;
  rec.handleCount = 2u;
  std::memcpy(recBytes.data(), &rec, sizeof(rec));

  const uint32_t recordOffset = sizeof(D9CCommandChunkWireHeader);
  const uint32_t handleOffset =
      recordOffset + sizeof(D9CCommandChunkWireRecordHeader);
  const uint32_t payloadOffset =
      handleOffset + 2u * sizeof(D9CCommandChunkWireHandleEntry);

  auto& h = transport.header;
  h.version = D9C_COMMAND_CHUNK_VERSION;
  h.headerSize = sizeof(D9CCommandChunkWireHeader);
  h.recordHeaderSize = sizeof(D9CCommandChunkWireRecordHeader);
  h.handleEntrySize = sizeof(D9CCommandChunkWireHandleEntry);
  h.recordTableOffset = recordOffset;
  h.recordCount = 1u;
  h.handleTableOffset = handleOffset;
  h.handleCount = 2u;
  h.payloadArenaOffset = payloadOffset;
  h.payloadArenaSize = sizeof(D9CCommandChunkWireUpdateTexture);

  transport.records = makeWireHandle(recBytes.data());
  transport.recordBytes = static_cast<uint32_t>(recBytes.size());
  transport.handles = makeWireHandle(handleBytes.data());
  transport.handleBytes = static_cast<uint32_t>(handleBytes.size());
  transport.payload = makeWireHandle(payBytes.data());
  transport.payloadBytes = static_cast<uint32_t>(payBytes.size());
  transport.producerIdentity = {1u, 1u, 1u, 1u};

  envelope = CommandChunkEnvelope{};
  envelope.version = D9C_COMMAND_CHUNK_VERSION;
  envelope.recordCount = 1u;
  envelope.handleCount = 2u;
  envelope.producerIdentity = transport.producerIdentity;
}

}  // namespace

Dxmt9WireRegistryResult dxmt9_ephyra_segmented_transport_registry(
    const Dxmt9WireRegistryCommand* commands, size_t count) {
  Dxmt9WireRegistryResult res{};
  WireObjectRegistry registry;
  std::array<DummyObject, kNumLocalSlots * 4u> storage{};
  std::array<SlotTracker, kNumLocalSlots> slots{};
  std::vector<D9CWireObjectIdentity> staleIds;
  dxmt9::detail::SegmentedImmutableSlotTable<uint64_t, 8u, uint16_t> slotTable;
  std::vector<uint64_t> expectedSlotValues;

  size_t nextStorage = 0u;
  size_t activeModelCount = 0u;

  gRetainCount = 0;
  gReentrantGuardsVerified = 0;

  auto fail = [&](uint32_t err, size_t step) {
    gActiveRegistry = nullptr;
    res.error = err;
    res.failed_step = static_cast<uint32_t>(step);
    return res;
  };

  // Verify generation advancement edge invariants once up front.
  {
    const auto g0 = WireObjectRegistry::advanceGeneration(0u);
    const auto gMax = WireObjectRegistry::advanceGeneration(
        std::numeric_limits<uint32_t>::max());
    const auto gNormal = WireObjectRegistry::advanceGeneration(7u);
    if (!g0.retired || !gMax.retired || gNormal.retired ||
        gNormal.generation != 8u) {
      return fail(2u, 0u);
    }
  }

  for (size_t i = 0; i < count; ++i) {
    const auto& cmd = commands[i];
    res.steps += 1u;

    switch (cmd.op) {
      case 0u: {
        // Insert into slot (erasing previous occupant if any)
        const uint32_t s = cmd.slot % kNumLocalSlots;
        const uint32_t kind = cmd.kind % (D9C_CHUNK_HANDLE_KIND_QUERY + 1u);
        if (slots[s].occupied) {
          if (!registry.erase(slots[s].id, slots[s].obj)) return fail(3u, i);
          staleIds.push_back(slots[s].id);
          slots[s].occupied = false;
          activeModelCount -= 1u;
          res.erases += 1u;
        }
        auto* obj = &storage[nextStorage % storage.size()];
        nextStorage += 1u;
        obj->kind = kind;
        obj->seq = cmd.value;
        const auto id = registry.insert(kind, obj);
        if (id.objectId == 0u || id.kind != kind ||
            !registry.contains(id, obj)) {
          return fail(3u, i);
        }
        slots[s].occupied = true;
        slots[s].id = id;
        slots[s].obj = obj;
        activeModelCount += 1u;
        res.inserts += 1u;
        if (registry.activeCount() != activeModelCount) return fail(3u, i);
        break;
      }
      case 1u: {
        // Erase + test stale ABA identity rejection
        const uint32_t s = cmd.slot % kNumLocalSlots;
        if (slots[s].occupied) {
          const auto stale = slots[s].id;
          auto* oldObj = slots[s].obj;
          if (!registry.erase(stale, oldObj)) return fail(4u, i);
          slots[s].occupied = false;
          activeModelCount -= 1u;
          staleIds.push_back(stale);
          res.erases += 1u;
          if (registry.contains(stale) || registry.erase(stale, oldObj)) {
            return fail(4u, i);
          }
          res.aba_rejects += 1u;
        }
        if (!staleIds.empty()) {
          const auto& probeStale = staleIds[cmd.value % staleIds.size()];
          if (registry.contains(probeStale)) return fail(4u, i);
          res.aba_rejects += 1u;
        }
        if (registry.activeCount() != activeModelCount) return fail(4u, i);
        break;
      }
      case 2u: {
        // resolveBorrowedBatch + resolveAndRetain + re-entrancy guard check
        std::vector<D9CBufferRangeUpload> rangeEntries;
        std::vector<D9CCommandChunkWireHandleEntry> wireEntries;
        for (size_t s = 0; s < kNumLocalSlots; ++s) {
          if (slots[s].occupied) {
            wireEntries.push_back(wireHandleEntry(slots[s].id));
            if (slots[s].id.kind == D9C_CHUNK_HANDLE_KIND_BUFFER) {
              D9CBufferRangeUpload r{};
              r.objectId = slots[s].id.objectId;
              r.generation = slots[s].id.generation;
              rangeEntries.push_back(r);
            }
          }
        }
        if (!rangeEntries.empty()) {
          std::vector<void*> resolved(rangeEntries.size(), nullptr);
          if (!registry.resolveBorrowedBatch(D9C_CHUNK_HANDLE_KIND_BUFFER,
                                             rangeEntries, resolved)) {
            return fail(5u, i);
          }
        }
        if (!wireEntries.empty()) {
          std::vector<void*> resolved(wireEntries.size(), nullptr);
          gActiveRegistry = &registry;
          gProbeId = slots[wireEntries[0].objectId & 0u].id;
          for (size_t s = 0; s < kNumLocalSlots; ++s) {
            if (slots[s].occupied) {
              gProbeId = slots[s].id;
              break;
            }
          }
          const int64_t before = gRetainCount;
          const uint64_t guardsBefore = gReentrantGuardsVerified;
          const bool ok =
              registry.resolveAndRetain(wireEntries, resolved, &retainCallback);
          gActiveRegistry = nullptr;
          if (!ok ||
              gRetainCount != before + static_cast<int64_t>(wireEntries.size()) ||
              gReentrantGuardsVerified <= guardsBefore) {
            return fail(5u, i);
          }
          for (size_t k = 0; k < resolved.size(); ++k) {
            auto* obj = static_cast<DummyObject*>(resolved[k]);
            obj->refCount -= 1;
            gRetainCount -= 1;
          }
          res.retains += wireEntries.size();
          res.reentrant_guards += 1u;
        }
        // Reject resolveAndRetain if any entry is stale or wrong kind
        if (!staleIds.empty()) {
          const auto badEntry = wireHandleEntry(staleIds[cmd.value % staleIds.size()]);
          void* outPtr = nullptr;
          if (registry.resolveAndRetain(
                  std::span<const D9CCommandChunkWireHandleEntry>(&badEntry, 1u),
                  std::span<void*>(&outPtr, 1u), &retainCallback)) {
            return fail(5u, i);
          }
          res.aba_rejects += 1u;
        }
        break;
      }
      case 3u: {
        // snapshotAndRetainKind + strict zero-leak / limit-overflow contract
        const uint32_t kind = cmd.kind % (D9C_CHUNK_HANDLE_KIND_QUERY + 1u);
        const size_t limit = (cmd.value % 8u) + 1u;
        size_t expectedKindCount = 0u;
        for (size_t s = 0; s < kNumLocalSlots; ++s) {
          if (slots[s].occupied && slots[s].id.kind == kind) {
            expectedKindCount += 1u;
          }
        }
        std::vector<WireObjectRegistry::RetainedEntry> snap;
        gActiveRegistry = nullptr;
        const int64_t before = gRetainCount;
        const bool snapOk =
            registry.snapshotAndRetainKind(kind, limit, snap, &retainCallback);
        if (expectedKindCount <= limit) {
          if (!snapOk || snap.size() != expectedKindCount ||
              gRetainCount != before + static_cast<int64_t>(snap.size())) {
            return fail(6u, i);
          }
          for (const auto& entry : snap) {
            if (entry.identity.kind != kind) return fail(6u, i);
            auto* obj = static_cast<DummyObject*>(entry.object);
            obj->refCount -= 1;
            gRetainCount -= 1;
          }
        } else {
          if (snapOk || !snap.empty() || gRetainCount != before) {
            return fail(6u, i);
          }
        }
        res.snapshots += 1u;
        break;
      }
      case 4u: {
        // SegmentedTransportV1 validation (valid vs adversarial mutation)
        D9CCommandChunkSegmentedTransportV1 transport{};
        std::array<std::byte, sizeof(D9CCommandChunkWireRecordHeader)> recBytes{};
        std::array<std::byte, 2u * sizeof(D9CCommandChunkWireHandleEntry)>
            handleBytes{};
        std::array<std::byte, sizeof(D9CCommandChunkWireUpdateTexture)>
            payBytes{};
        CommandChunkEnvelope envelope{};
        buildValidSegmentedUpdateTexture(cmd.value, transport, recBytes,
                                         handleBytes, payBytes, envelope);

        if (cmd.mutate_mode == 0u) {
          ImportedChunkView view{};
          const auto envCheck = validateSegmentedCommandChunkEnvelope(
              transport, recBytes, handleBytes, payBytes, envelope);
          const auto fullCheck = validateSegmentedCommandChunk(
              transport, recBytes, handleBytes, payBytes, envelope, &view);
          if (!envCheck.valid() || !fullCheck.valid() ||
              view.records.size() != 1u || view.handles.size() != 2u) {
            return fail(7u, i);
          }
          ImportedChunkView reimported{};
          if (!importPrevalidatedSegmentedCommandChunk(
                  transport.header, recBytes, handleBytes, payBytes, envelope,
                  reimported) ||
              reimported.records.size() != 1u ||
              reimported.handles.size() != 2u) {
            return fail(7u, i);
          }
          res.segmented_valid += 1u;
        } else {
          switch (cmd.mutate_mode % 5u) {
            case 1u:
              transport.header.version ^= 1u;
              break;
            case 2u:
              transport.recordBytes += 4u;
              break;
            case 3u:
              transport.header.handleTableOffset += 4u;
              break;
            case 4u:
              transport.producerIdentity.lastEventOrdinal += 1u;
              break;
            default:
              transport.payloadBytes -= 4u;
              break;
          }
          const auto badCheck = validateSegmentedCommandChunk(
              transport, recBytes, handleBytes, payBytes, envelope);
          if (badCheck.valid()) return fail(7u, i);
          res.segmented_rejected += 1u;
        }
        break;
      }
      case 5u: {
        // SegmentedImmutableSlotTable append & lookup invariance
        const uint64_t val =
            (static_cast<uint64_t>(cmd.slot) << 32u) | cmd.value;
        const size_t prevSize = slotTable.size();
        const auto idx = slotTable.append(val);
        if (prevSize < decltype(slotTable)::kCapacity) {
          if (!idx.has_value() || *idx != prevSize ||
              slotTable.size() != prevSize + 1u) {
            return fail(8u, i);
          }
          expectedSlotValues.push_back(val);
          res.slot_table_appends += 1u;
        }
        if (slotTable.lookup(decltype(slotTable)::kInvalidIndex) != nullptr) {
          return fail(8u, i);
        }
        if (!expectedSlotValues.empty()) {
          const uint16_t probe =
              static_cast<uint16_t>(cmd.value % expectedSlotValues.size());
          const uint64_t* got = slotTable.lookup(probe);
          if (!got || *got != expectedSlotValues[probe]) return fail(8u, i);
        }
        break;
      }
      default:
        return fail(1u, i);
    }
  }

  for (size_t s = 0; s < kNumLocalSlots; ++s) {
    if (slots[s].occupied) {
      if (!registry.erase(slots[s].id, slots[s].obj)) return fail(9u, count);
      slots[s].occupied = false;
      activeModelCount -= 1u;
    }
  }
  if (registry.activeCount() != 0u || activeModelCount != 0u ||
      gRetainCount != 0) {
    return fail(9u, count);
  }
  return res;
}
