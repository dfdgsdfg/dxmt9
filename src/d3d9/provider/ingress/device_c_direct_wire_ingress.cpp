#include "provider/ingress/device_c_provider.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "config/config.hpp"
#include "wire/generated/d3d9_resource_copy_tables.generated.hpp"
#include <cstdlib>
#include <limits>
#include <mutex>
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "tracing/dxmt9_trace_bindings.hpp"
#include "log/log.hpp"

#ifdef __APPLE__
#include <pthread.h>
#endif

#include <algorithm>
#include <chrono>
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
void directRelease(std::uint32_t kind, void* object) noexcept;
void directReleaseTexture(void* p) noexcept {
  dxmt9c_texture_release(static_cast<D9CTexture*>(p));
}
void directReleaseSurface(void* p) noexcept {
  dxmt9c_surface_release(static_cast<D9CSurface*>(p));
}
void directReleaseBuffer(void* p) noexcept {
  dxmt9c_buffer_release(static_cast<D9CBuffer*>(p));
}
void directReleaseShader(void* p) noexcept {
  dxmt9c_shader_release(static_cast<D9CShader*>(p));
}
void directReleaseVdecl(void* p) noexcept {
  dxmt9c_vdecl_release(static_cast<D9CVertexDecl*>(p));
}
void directReleaseQuery(void* p) noexcept {
  dxmt9c_query_release(static_cast<D9CQuery*>(p));
}
DirectWireOwner::Release thunkForKind(std::uint32_t kind) noexcept {
  switch (kind) {
    case D9C_CHUNK_HANDLE_KIND_TEXTURE:
      return directReleaseTexture;
    case D9C_CHUNK_HANDLE_KIND_SURFACE:
      return directReleaseSurface;
    case D9C_CHUNK_HANDLE_KIND_BUFFER:
      return directReleaseBuffer;
    case D9C_CHUNK_HANDLE_KIND_SHADER:
      return directReleaseShader;
    case D9C_CHUNK_HANDLE_KIND_VERTEX_DECL:
      return directReleaseVdecl;
    case D9C_CHUNK_HANDLE_KIND_QUERY:
      return directReleaseQuery;
    default:
      return nullptr;
  }
}
struct IngressScratch {
  std::vector<void*> objects;
  std::vector<core::ChunkHandleEntry> resources;
  std::vector<core::ChunkBufferBindingSnapshot> snapshots;
  std::vector<std::size_t> bufferIndices;
  std::vector<std::uint8_t> warmHit;
  std::vector<std::size_t> uniqueMissIndices;
  std::vector<std::size_t> missGroupIndex;
  std::vector<D9CCommandChunkWireHandleEntry> uniqueMissEntries;
  std::vector<void*> resolvedUniqueObjects;
  std::vector<std::uint8_t> attachFallbackOwner;
  template <typename T>
  static void clear(std::vector<T>& v) noexcept {
    v.clear();
    if (v.capacity() > 4096) std::vector<T>{}.swap(v);
  }
  void clear() noexcept {
    clear(objects);
    clear(resources);
    clear(snapshots);
    clear(bufferIndices);
    clear(warmHit);
    clear(uniqueMissIndices);
    clear(missGroupIndex);
    clear(uniqueMissEntries);
    clear(resolvedUniqueObjects);
    clear(attachFallbackOwner);
  }
};
struct ScratchScope {
  IngressScratch& scratch;
  ~ScratchScope() { scratch.clear(); }
};
using QueryIssueBatch = std::vector<std::pair<std::shared_ptr<D9CQueryPollState>, std::uint64_t>>;

bool prepareInStreamUploadsForChunk(D9CDevice* device, const ImportedChunkView& view,
                                    std::span<const std::uint32_t> uploadRecordIndices,
                                    std::span<void* const> resolvedObjects,
                                    ValidatedWireChunk& owned, std::uint64_t replayToken) {
  owned.inStreamUploads.clear();
  if (uploadRecordIndices.empty()) return true;
  if (!device || !device->sharedUploadRing || !device->sharedUploadRing->header ||
      !device->sharedUploadRing->data) {
    return false;
  }
  const auto& ring = device->sharedUploadRing;
  struct ParsedUploadRec {
    std::uint32_t recordIndex = 0u;
    bool isTextureUpload = false;
    std::uint32_t rangeCount = 0u;
    std::uint64_t newProducerCursor = dxmt9::d3d9::kSharedUploadNoAdvance;
    std::size_t rangeOffset = 0u;
    D9CCommandRecordUploadTextureSubresource texUpload{};
  };
  std::array<ParsedUploadRec, 32> stackRecs{};
  std::vector<ParsedUploadRec> heapRecs;
  std::size_t recCount = 0u;
  auto pushRec = [&](const ParsedUploadRec& r) {
    if (recCount < stackRecs.size() && heapRecs.empty()) {
      stackRecs[recCount++] = r;
    } else {
      if (heapRecs.empty()) {
        heapRecs.assign(stackRecs.begin(), stackRecs.begin() + recCount);
      }
      heapRecs.push_back(r);
      ++recCount;
    }
  };
  thread_local std::vector<D9CBufferRangeUpload> ranges;
  ranges.clear();
  for (const std::uint32_t i : uploadRecordIndices) {
    const auto& rec = view.records[i];
    if (rec.type == D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE) {
      if (rec.payloadOffset > view.payloadArena.size() ||
          rec.payloadSize != sizeof(D9CCommandRecordUploadTextureSubresource) ||
          rec.payloadSize > view.payloadArena.size() - rec.payloadOffset) {
        return false;
      }
      D9CCommandRecordUploadTextureSubresource texRec{};
      std::memcpy(&texRec, view.payloadArena.data() + rec.payloadOffset, sizeof(texRec));
      if (texRec.textureHandleIndex >= owned.handles.size() ||
          owned.handles[texRec.textureHandleIndex].kind != D9C_CHUNK_HANDLE_KIND_TEXTURE ||
          !owned.handles[texRec.textureHandleIndex].handle || texRec.byteSize == 0u ||
          texRec.width == 0u || texRec.height == 0u || texRec.rowPitch == 0u ||
          texRec.ringOffset > ring->capacity ||
          texRec.byteSize > ring->capacity - texRec.ringOffset || texRec.reserved0 != 0u) {
        return false;
      }
      ParsedUploadRec pr{};
      pr.recordIndex = i;
      pr.isTextureUpload = true;
      pr.newProducerCursor = texRec.newProducerCursor;
      pr.texUpload = texRec;
      pushRec(pr);
      continue;
    }
    if (rec.payloadOffset > view.payloadArena.size() ||
        rec.payloadSize < sizeof(D9CCommandRecordCommitSharedUploadRanges) ||
        rec.payloadSize > view.payloadArena.size() - rec.payloadOffset) {
      return false;
    }
    D9CCommandRecordCommitSharedUploadRanges hdr{};
    std::memcpy(&hdr, view.payloadArena.data() + rec.payloadOffset, sizeof(hdr));
    if (hdr.rangeCount == 0u || hdr.reserved0 != 0u ||
        static_cast<std::size_t>(hdr.rangeCount) >
            (std::numeric_limits<std::size_t>::max() - sizeof(hdr)) /
                sizeof(D9CBufferRangeUpload)) {
      return false;
    }
    const std::size_t expectedBytes =
        sizeof(hdr) + static_cast<std::size_t>(hdr.rangeCount) * sizeof(D9CBufferRangeUpload);
    if (rec.payloadSize != expectedBytes) {
      return false;
    }
    ParsedUploadRec pr{};
    pr.recordIndex = i;
    pr.isTextureUpload = false;
    pr.rangeCount = hdr.rangeCount;
    pr.newProducerCursor = hdr.newProducerCursor;
    pr.rangeOffset = ranges.size();
    ranges.resize(pr.rangeOffset + hdr.rangeCount);
    std::memcpy(ranges.data() + pr.rangeOffset,
                view.payloadArena.data() + rec.payloadOffset + sizeof(hdr),
                expectedBytes - sizeof(hdr));
    pushRec(pr);
  }
  if (recCount == 0u) return true;
  const ParsedUploadRec* recs = heapRecs.empty() ? stackRecs.data() : heapRecs.data();

  // Identify intra-chunk DISCARD ranges superseded by a subsequent DISCARD on
  // the same buffer in the same chunk (with no intervening NOOVERWRITE) in a
  // single O(R) reverse pass. Those slices are never visible to future chunks
  // and bind zero-copy directly from the GPU-visible shared upload ring.
  const bool ringZeroCopyCapable = ring->metalBufferHandle != 0u;
  bool anyZeroCopy = false;
  // Thread-local reusable scratch buffers avoid per-chunk heap allocations on
  // chunks containing in-stream SharedUploadRing buffer/texture uploads.
  struct InStreamUploadScratch {
    std::vector<std::uint8_t> allZcFlags;
    std::vector<SharedUploadChunkRecordInput> bufBatch;
    std::vector<std::size_t> bufRecPositions;
    std::vector<DirectInStreamUpload> preparedBufUploads;
  };
  thread_local InStreamUploadScratch scratch;
  auto& allZcFlags = scratch.allZcFlags;
  auto& bufBatch = scratch.bufBatch;
  auto& bufRecPositions = scratch.bufRecPositions;
  auto& preparedBufUploads = scratch.preparedBufUploads;
  allZcFlags.clear();
  bufBatch.clear();
  bufRecPositions.clear();
  preparedBufUploads.clear();
  if (ringZeroCopyCapable) {
    allZcFlags.assign(ranges.size(), 0u);
    // Track the immediately following upload kind per (objectId, generation)
    // in reverse chunk order. Only a DISCARD immediately followed by another
    // DISCARD (with no intervening NOOVERWRITE) may use zero-copy ring override;
    // NOOVERWRITE ranges always copy into the pool backing to prevent
    // split-backing / spanning-draw / overlapping-range corruption.
    enum class NextUploadKind : std::uint8_t { None, Discard, NoOverwrite };
    struct SeenBuf {
      std::uint64_t objectId = 0u;
      std::uint32_t generation = 0u;
      NextUploadKind nextKind = NextUploadKind::None;
    };
    std::array<SeenBuf, 64> stackSeen{};
    std::size_t seenCount = 0u;
    std::vector<SeenBuf> heapSeen;
    auto checkAndUpdateNextKind = [&](std::uint64_t objId, std::uint32_t gen,
                                      bool isDiscard) -> NextUploadKind {
      const NextUploadKind curKind =
          isDiscard ? NextUploadKind::Discard : NextUploadKind::NoOverwrite;
      auto search = [&](SeenBuf* arr, std::size_t n) -> NextUploadKind* {
        for (std::size_t k = 0u; k < n; ++k) {
          if (arr[k].objectId == objId && arr[k].generation == gen) {
            return &arr[k].nextKind;
          }
        }
        return nullptr;
      };
      if (auto* ptr = heapSeen.empty() ? search(stackSeen.data(), seenCount)
                                       : search(heapSeen.data(), heapSeen.size())) {
        const NextUploadKind prevNextKind = *ptr;
        *ptr = curKind;
        return prevNextKind;
      }
      const SeenBuf entry{objId, gen, curKind};
      if (heapSeen.empty() && seenCount < stackSeen.size()) {
        stackSeen[seenCount++] = entry;
      } else {
        if (heapSeen.empty()) {
          heapSeen.assign(stackSeen.begin(), stackSeen.begin() + seenCount);
        }
        heapSeen.push_back(entry);
      }
      return NextUploadKind::None;
    };
    for (std::size_t uRev = recCount; uRev > 0u; --uRev) {
      const std::size_t u = uRev - 1u;
      const auto& ur = recs[u];
      if (ur.isTextureUpload) continue;
      const std::size_t base = ur.rangeOffset;
      for (std::uint32_t riRev = ur.rangeCount; riRev > 0u; --riRev) {
        const std::uint32_t ri = riRev - 1u;
        const auto& r = ranges[base + ri];
        const bool isDirectSlabSwitch =
            (r.flags & D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH) != 0u;
        const bool isDiscard = (r.flags & D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD) != 0u;
        const bool isFullReplace = isDiscard || isDirectSlabSwitch;
        const NextUploadKind prevNextKind =
            checkAndUpdateNextKind(r.objectId, r.generation, isFullReplace);
        if (isDiscard && r.dstOffset == 0u && r.size != 0u &&
            prevNextKind == NextUploadKind::Discard) {
          allZcFlags[base + ri] = 1u;  // Full DISCARD zero-copy ring override
        } else if (isDirectSlabSwitch && prevNextKind == NextUploadKind::Discard) {
          allZcFlags[base + ri] = 3u;  // Superseded DirectSlabSwitch lock-free override
        }
      }
    }
  }
  bufBatch.reserve(recCount);
  bufRecPositions.reserve(recCount);
  owned.inStreamUploads.resize(recCount);
  for (std::size_t u = 0u; u < recCount; ++u) {
    const auto& ur = recs[u];
    if (ur.isTextureUpload) {
      const auto& t = ur.texUpload;
      if (t.textureHandleIndex < resolvedObjects.size() && resolvedObjects[t.textureHandleIndex]) {
        auto* d9t = static_cast<D9CTexture*>(resolvedObjects[t.textureHandleIndex]);
        if (d9t->obj) {
          d9t->obj->markExternalGpuUpload(t.subresource);
        }
        if (t.subresource < 64u) {
          d9t->writtenLevelMask.fetch_or(1ull << t.subresource, std::memory_order_release);
        }
      }
      DirectInStreamUpload upload{};
      upload.recordIndex = ur.recordIndex;
      upload.ringHeader = ring->header;
      upload.consumerTracker = &ring->consumerTracker;
      upload.ringData = ring->data;
      upload.ringCapacity = ring->capacity;
      upload.advanceConsumerCursor = ur.newProducerCursor;
      upload.totalBytes = t.byteSize;
      upload.deferConsumerAdvanceToGpu = ringZeroCopyCapable;
      upload.textureUploads.push_back(DirectTextureUploadOp{
          .texture = core::TextureHandle{owned.handles[t.textureHandleIndex].handle.value},
          .subresource = t.subresource,
          .width = t.width,
          .height = t.height,
          .rowPitch = t.rowPitch,
          .ringOffset = t.ringOffset,
          .byteSize = t.byteSize,
          .ringMetalBufferHandle = ring->metalBufferHandle,
          .ringDataBaseOffset = ring->dataBaseOffset,
      });
      anyZeroCopy |= ringZeroCopyCapable;
      owned.inStreamUploads[u] = std::move(upload);
      continue;
    }
    const std::span<const std::uint8_t> zcSpan =
        ringZeroCopyCapable
            ? std::span<const std::uint8_t>(allZcFlags.data() + ur.rangeOffset, ur.rangeCount)
            : std::span<const std::uint8_t>{};
    bufBatch.push_back(SharedUploadChunkRecordInput{
        .ranges = ranges.data() + ur.rangeOffset,
        .rangeCount = ur.rangeCount,
        .newProducerCursor = ur.newProducerCursor,
        .recordIndex = ur.recordIndex,
        .zeroCopyEligible = zcSpan,
    });
    bufRecPositions.push_back(u);
  }
  if (!bufBatch.empty()) {
    preparedBufUploads.clear();
    bool batchUsedZc = false;
    if (!prepareSharedUploadRingChunkBatchForIngress(device, bufBatch, preparedBufUploads,
                                                     &batchUsedZc, replayToken) ||
        preparedBufUploads.size() != bufBatch.size()) {
      preparedBufUploads.clear();
      return false;
    }
    anyZeroCopy |= batchUsedZc;
    for (std::size_t bi = 0u; bi < bufBatch.size(); ++bi) {
      owned.inStreamUploads[bufRecPositions[bi]] = std::move(preparedBufUploads[bi]);
    }
    preparedBufUploads.clear();
  }
  if (anyZeroCopy) {
    for (auto& up : owned.inStreamUploads) {
      up.deferConsumerAdvanceToGpu = true;
    }
  }
  return true;
}

DirectWireIngressStatus capture(const ImportedChunkView& view, const WireObjectRegistry& registry,
                                const DirectWireIngressHooks& hooks, DirectWireSlabPool* pool,
                                ValidatedWireChunk& out, QueryIssueBatch* outQueryIssues = nullptr,
                                DirectWireSlab* preAdoptedSlab = nullptr,
                                DirectWireWarmPinCache* warmPinCache = nullptr,
                                std::uint64_t completedSeqId = 0u,
                                std::vector<std::uint32_t>* outTouchedWarmSlots = nullptr,
                                D9CDevice* uploadDevice = nullptr, bool skipRecordScan = false,
                                D9CDevice* readbackDevice = nullptr) {
  ValidatedWireChunk candidate;
  candidate.inStreamUploads = std::move(out.inStreamUploads);
  candidate.updateTextureDirtySnapshots.clear();
  std::array<std::uint32_t, 32> stackQueryRecs{};
  std::vector<std::uint32_t> heapQueryRecs;
  std::size_t queryRecCount = 0u;
  std::array<std::uint32_t, 32> stackUploadRecs{};
  std::vector<std::uint32_t> heapUploadRecs;
  std::size_t uploadRecCount = 0u;
  std::vector<std::uint32_t> readbackRecs;
  std::vector<std::uint32_t> updateTextureRecs;
  std::vector<std::uint32_t> updateSurfaceRecs;
  if (!skipRecordScan) {
    const std::uint32_t recTotal = static_cast<std::uint32_t>(view.records.size());
    for (std::uint32_t ri = 0u; ri < recTotal; ++ri) {
      const auto type = view.records[ri].type;
      if (!isValidDirectWireV2Opcode(type)) return DirectWireIngressStatus::InvalidWire;
      if (type == D9C_COMMAND_RECORD_PRESENT) {
        candidate.hasPresent = true;
      } else if (type == D9C_COMMAND_RECORD_READBACK) {
        candidate.hasReadback = true;
        readbackRecs.push_back(ri);
      } else if (type == D9C_COMMAND_RECORD_UPDATE_TEXTURE) {
        updateTextureRecs.push_back(ri);
      } else if (type == D9C_COMMAND_RECORD_UPDATE_SURFACE) {
        updateSurfaceRecs.push_back(ri);
      } else if (type == D9C_COMMAND_RECORD_QUERY_ISSUE) {
        if (outQueryIssues) {
          if (queryRecCount < stackQueryRecs.size() && heapQueryRecs.empty()) {
            stackQueryRecs[queryRecCount++] = ri;
          } else {
            if (heapQueryRecs.empty()) {
              heapQueryRecs.assign(stackQueryRecs.begin(), stackQueryRecs.begin() + queryRecCount);
            }
            heapQueryRecs.push_back(ri);
            ++queryRecCount;
          }
        }
      } else if (type == D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES ||
                 type == D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE) {
        if (uploadDevice) {
          if (uploadRecCount < stackUploadRecs.size() && heapUploadRecs.empty()) {
            stackUploadRecs[uploadRecCount++] = ri;
          } else {
            if (heapUploadRecs.empty()) {
              heapUploadRecs.assign(stackUploadRecs.begin(),
                                    stackUploadRecs.begin() + uploadRecCount);
            }
            heapUploadRecs.push_back(ri);
            ++uploadRecCount;
          }
        }
      }
    }
  }
  if (!hooks.retain || !hooks.release || !hooks.project)
    return DirectWireIngressStatus::UnresolvedHandle;

  thread_local IngressScratch scratch;
  ScratchScope scope{scratch};
  auto& objects = scratch.objects;
  auto& resources = scratch.resources;
  auto& snapshots = scratch.snapshots;
  auto& bufferIndices = scratch.bufferIndices;
  const std::size_t recEnd =
      view.header.recordTableOffset + static_cast<std::size_t>(view.records.size_bytes());
  const std::size_t hdlEnd =
      view.header.handleTableOffset + static_cast<std::size_t>(view.handles.size_bytes());
  const std::size_t payEnd = view.header.payloadArenaOffset + view.header.payloadArenaSize;
  const std::size_t bytes = std::max({recEnd, hdlEnd, payEnd});
  if (preAdoptedSlab && !preAdoptedSlab->empty()) {
    if (preAdoptedSlab->size() != bytes) return DirectWireIngressStatus::InvalidWire;
    candidate.slab = std::move(*preAdoptedSlab);
  } else {
    if (!pool) return DirectWireIngressStatus::NoStorage;
    switch (pool->tryAcquire(bytes, candidate.slab)) {
      case SlabAcquireStatus::Acquired:
        break;
      case SlabAcquireStatus::InvalidSize:
        return DirectWireIngressStatus::InvalidWire;
      case SlabAcquireStatus::Exhausted:
        return DirectWireIngressStatus::NoStorage;
      case SlabAcquireStatus::AllocationFailed:
        return DirectWireIngressStatus::AllocationFailed;
    }
    auto* const slab = candidate.slab.data();
    std::memcpy(slab, &view.header, sizeof(view.header));
    std::size_t coveredEnd = sizeof(view.header);
    const auto copyZeroGap = [&](std::size_t offset, const void* data, std::size_t size) {
      if (offset > coveredEnd) {
        std::memset(slab + coveredEnd, 0, offset - coveredEnd);
      }
      if (size) {
        std::memcpy(slab + offset, data, size);
      }
      if (offset + size > coveredEnd) {
        coveredEnd = offset + size;
      }
    };
    copyZeroGap(view.header.recordTableOffset, view.records.data(), view.records.size_bytes());
    copyZeroGap(view.header.handleTableOffset, view.handles.data(), view.handles.size_bytes());
    copyZeroGap(view.header.payloadArenaOffset, view.payloadArena.data(), view.payloadArena.size());
    if (bytes > coveredEnd) {
      std::memset(slab + coveredEnd, 0, bytes - coveredEnd);
    }
  }

  const bool direct = hooks.release == directRelease;
  const bool useWarmPin = direct && warmPinCache != nullptr && outTouchedWarmSlots != nullptr;
  if (!view.handles.empty()) {
    candidate.handles.resize(view.handles.size());
    objects.resize(view.handles.size());
    std::vector<std::unique_ptr<WrapperLease>> leases;
    if (direct) {
      for (const auto& entry : view.handles)
        if (!thunkForKind(entry.kind)) return DirectWireIngressStatus::UnresolvedHandle;
    } else {
      leases.reserve(view.handles.size());
      for (const auto& entry : view.handles)
        leases.push_back(
            std::make_unique<WrapperLease>(WrapperLease{entry.kind, nullptr, hooks.release}));
    }
    if (useWarmPin) {
      warmPinCache->lookupAndBeginCapture(view.handles, objects, scratch.warmHit,
                                          *outTouchedWarmSlots, scratch.uniqueMissIndices,
                                          scratch.missGroupIndex, scratch.uniqueMissEntries);
      if (!scratch.uniqueMissEntries.empty()) {
        scratch.resolvedUniqueObjects.assign(scratch.uniqueMissEntries.size(), nullptr);
        if (!registry.resolveAndRetain(scratch.uniqueMissEntries, scratch.resolvedUniqueObjects,
                                       hooks.retain)) {
          return DirectWireIngressStatus::UnresolvedHandle;
        }
        warmPinCache->insertMissesAndBeginCapture(
            view.handles, scratch.uniqueMissIndices, scratch.resolvedUniqueObjects, thunkForKind,
            completedSeqId, objects, scratch.warmHit, *outTouchedWarmSlots, scratch.missGroupIndex,
            scratch.attachFallbackOwner);
      } else {
        scratch.attachFallbackOwner.assign(view.handles.size(), 0u);
      }
      for (std::size_t i = 0; i < objects.size(); ++i) {
        if (scratch.attachFallbackOwner[i] != 0u && objects[i]) {
          candidate.fallbackOwners.emplace_back(objects[i], thunkForKind(view.handles[i].kind));
        }
      }
    } else {
      if (!registry.resolveAndRetain(view.handles, objects, hooks.retain))
        return DirectWireIngressStatus::UnresolvedHandle;
      // Everything below this point is guarded, including projection/capture and
      // allocation failures. Installing the preallocated leases cannot throw.
      candidate.fallbackOwners.reserve(objects.size());
      for (std::size_t i = 0; i < objects.size(); ++i) {
        if (direct) {
          if (objects[i])
            candidate.fallbackOwners.emplace_back(objects[i], thunkForKind(view.handles[i].kind));
        } else {
          leases[i]->object = objects[i];
          candidate.fallbackOwners.emplace_back(leases[i].release(), releaseWrapper);
        }
      }
    }
    bufferIndices.reserve(objects.size());
    for (std::size_t i = 0; i < objects.size(); ++i) {
      if (!objects[i]) return DirectWireIngressStatus::UnresolvedHandle;
      auto& ref = candidate.handles[i];
      ref.kind = view.handles[i].kind;
      ref.objectId = static_cast<std::uint32_t>(view.handles[i].objectId);
      ref.generation = view.handles[i].generation;
      ref.handle = hooks.project(ref.kind, objects[i]);
      if (ref.kind == D9C_CHUNK_HANDLE_KIND_BUFFER) {
        if (!direct || static_cast<D9CBuffer*>(objects[i])->mayHaveVersionedBacking()) {
          bufferIndices.push_back(i);
        }
      }
      const bool arenaResource = ref.kind == D9C_CHUNK_HANDLE_KIND_TEXTURE ||
                                 ref.kind == D9C_CHUNK_HANDLE_KIND_SURFACE ||
                                 ref.kind == D9C_CHUNK_HANDLE_KIND_BUFFER;
      if (arenaResource && !ref.handle.value) return DirectWireIngressStatus::UnresolvedHandle;
      if (direct) {
        if (ref.kind == D9C_CHUNK_HANDLE_KIND_TEXTURE) {
          auto& flag = static_cast<D9CTexture*>(objects[i])->everAdmittedToDirectWire;
          if (!flag.load(std::memory_order_relaxed)) {
            flag.store(true, std::memory_order_release);
          }
        } else if (ref.kind == D9C_CHUNK_HANDLE_KIND_SURFACE) {
          auto* surf = static_cast<D9CSurface*>(objects[i]);
          if (!surf->everAdmittedToDirectWire.load(std::memory_order_relaxed)) {
            surf->everAdmittedToDirectWire.store(true, std::memory_order_release);
          }
          if (surf->ownerTex) {
            auto& ownerFlag = surf->ownerTex->everAdmittedToDirectWire;
            if (!ownerFlag.load(std::memory_order_relaxed)) {
              ownerFlag.store(true, std::memory_order_release);
            }
          }
        }
      }
    }
  }
  const bool hasBuffer = !bufferIndices.empty();
  if (hasBuffer) {
    if (bufferIndices.size() > 1u) {
      bool nonDecreasing = true;
      for (std::size_t i = 1; i < bufferIndices.size(); ++i) {
        if (candidate.handles[bufferIndices[i - 1]].handle.value >
            candidate.handles[bufferIndices[i]].handle.value) {
          nonDecreasing = false;
          break;
        }
      }
      if (!nonDecreasing) {
        std::sort(bufferIndices.begin(), bufferIndices.end(), [&](auto a, auto b) {
          return candidate.handles[a].handle.value < candidate.handles[b].handle.value;
        });
      }
    }
    resources.reserve(bufferIndices.size());
    for (const auto idx : bufferIndices) {
      const auto h = candidate.handles[idx].handle;
      if (resources.empty() || resources.back().handle != h) {
        resources.push_back({core::ChunkHandleKind::Buffer, h});
      }
    }
  }
  if (hooks.beginReplayToken && (hasBuffer || (uploadDevice && uploadRecCount != 0u))) {
    candidate.replayToken = hooks.beginReplayToken(hooks.context);
  }
  const std::uint64_t replayToken = candidate.replayToken.token();
  if (!hooks.capture || hooks.capture(hooks.context, resources, snapshots, replayToken) ==
                            core::ChunkBufferBindingCaptureResult::MissingRequired) {
    return DirectWireIngressStatus::MissingSnapshot;
  }
  if (snapshots.size() > 1u) {
    bool strictlySorted = true;
    for (std::size_t i = 1; i < snapshots.size(); ++i) {
      if (snapshots[i - 1].buffer.value >= snapshots[i].buffer.value) {
        strictlySorted = false;
        break;
      }
    }
    if (!strictlySorted) {
      std::sort(snapshots.begin(), snapshots.end(),
                [](const auto& a, const auto& b) { return a.buffer.value < b.buffer.value; });
      snapshots.erase(
          std::unique(snapshots.begin(), snapshots.end(),
                      [](const auto& a, const auto& b) { return a.buffer == b.buffer; }),
          snapshots.end());
    }
  }
  candidate.bufferSnapshots.reserve(snapshots.size());
  std::size_t bufCursor = 0u;
  for (const auto& snapshot : snapshots) {
    // Non-versioned buffers have no captured backing; the encoder resolves
    // their retained pool record. An empty entry would mask that valid record.
    if (!snapshot.requiresCapturedBacking && !snapshot.snapshot.valid()) continue;
    if (snapshot.requiresCapturedBacking && !snapshot.snapshot.valid())
      return DirectWireIngressStatus::MissingSnapshot;
    DirectWireBufferSnapshot ref;
    ref.buffer = snapshot.buffer;
    while (bufCursor < bufferIndices.size() &&
           candidate.handles[bufferIndices[bufCursor]].handle.value < ref.buffer.value) {
      ++bufCursor;
    }
    if (bufCursor == bufferIndices.size() ||
        candidate.handles[bufferIndices[bufCursor]].handle != ref.buffer)
      return DirectWireIngressStatus::MissingSnapshot;
    const auto matchedIdx = bufferIndices[bufCursor];
    ref.objectId = candidate.handles[matchedIdx].objectId;
    ref.generation = candidate.handles[matchedIdx].generation;
    ref.backingIdentity = snapshot.snapshot.metalHandle;
    ref.contentsAddress = snapshot.snapshot.contentsAddress;
    ref.gpuAddress = snapshot.snapshot.gpuAddress;
    ref.offset = snapshot.snapshot.baseOffset;
    ref.size = snapshot.snapshot.byteSize;
    ref.contentRevision = snapshot.snapshot.contentRevision;
    candidate.bufferSnapshots.push_back(std::move(ref));
  }
  candidate.recordCount = view.header.recordCount;
  candidate.handleCount = view.header.handleCount;
  if (outQueryIssues) {
    outQueryIssues->clear();
    if (direct && queryRecCount != 0u) {
      const std::uint32_t* qRecs =
          heapQueryRecs.empty() ? stackQueryRecs.data() : heapQueryRecs.data();
      for (std::size_t qi = 0u; qi < queryRecCount; ++qi) {
        const auto& record = view.records[qRecs[qi]];
        if (record.payloadOffset > view.payloadArena.size() ||
            record.payloadSize < sizeof(D9CCommandChunkWireQueryIssue) ||
            record.payloadSize > view.payloadArena.size() - record.payloadOffset) {
          return DirectWireIngressStatus::InvalidWire;
        }
        D9CCommandChunkWireQueryIssue issue{};
        std::memcpy(&issue, view.payloadArena.data() + record.payloadOffset, sizeof(issue));
        const auto globalHandleIdx = static_cast<std::size_t>(issue.queryHandleIndex);
        if (globalHandleIdx >= view.handles.size() ||
            view.handles[globalHandleIdx].kind != D9C_CHUNK_HANDLE_KIND_QUERY ||
            !objects[globalHandleIdx]) {
          return DirectWireIngressStatus::InvalidWire;
        }
        auto* q = static_cast<D9CQuery*>(objects[globalHandleIdx]);
        if (q->pollState) {
          auto it = std::find_if(outQueryIssues->begin(), outQueryIssues->end(),
                                 [&](const auto& entry) { return entry.first == q->pollState; });
          if (it != outQueryIssues->end()) {
            ++it->second;
          } else {
            outQueryIssues->emplace_back(q->pollState, 1u);
          }
        }
      }
    }
  }
  if (!readbackRecs.empty() && readbackDevice) {
    std::lock_guard rbLock(readbackDevice->pendingReadbackMutex);
    for (const std::uint32_t ri : readbackRecs) {
      const auto& record = view.records[ri];
      if (record.payloadSize < sizeof(D9CCommandChunkWireReadback) ||
          record.payloadOffset > view.payloadArena.size() ||
          record.payloadSize > view.payloadArena.size() - record.payloadOffset) {
        return DirectWireIngressStatus::InvalidWire;
      }
      D9CCommandChunkWireReadback rb{};
      std::memcpy(&rb, view.payloadArena.data() + record.payloadOffset, sizeof(rb));
      const auto dstIdx = static_cast<std::size_t>(rb.dstHandleIndex);
      if (dstIdx >= view.handles.size() ||
          view.handles[dstIdx].kind != D9C_CHUNK_HANDLE_KIND_SURFACE || !objects[dstIdx]) {
        return DirectWireIngressStatus::InvalidWire;
      }
      auto* dstSurf = static_cast<D9CSurface*>(objects[dstIdx]);
      if (dstSurf && dstSurf->obj) {
        D9CDevice::PendingReadbackDestination entry{};
        entry.surface = dstSurf->obj;
        if (dstSurf->ownerTex && dstSurf->ownerTex->obj) {
          const auto& ownerDesc = dstSurf->ownerTex->obj->desc();
          const std::uint32_t levels = std::max(1u, ownerDesc.levels);
          entry.ownerTextureHandle = dstSurf->ownerTex->obj->handle();
          entry.ownerSlice = (ownerDesc.type == dxmt9::core::TextureType::Cube)
                                 ? (dstSurf->ownerLevel / levels)
                                 : 0u;
          entry.ownerMip = (ownerDesc.type == dxmt9::core::TextureType::Cube)
                               ? (dstSurf->ownerLevel % levels)
                               : dstSurf->ownerLevel;
        }
        readbackDevice->pendingReadbackDestinations.push_back(std::move(entry));
      }
    }
  }
  if (direct && (!updateTextureRecs.empty() || !updateSurfaceRecs.empty())) {
    for (const std::uint32_t ri : updateTextureRecs) {
      const auto& record = view.records[ri];
      if (record.payloadSize < sizeof(D9CCommandChunkWireUpdateTexture) ||
          record.payloadOffset > view.payloadArena.size() ||
          record.payloadSize > view.payloadArena.size() - record.payloadOffset) {
        continue;
      }
      D9CCommandChunkWireUpdateTexture w{};
      std::memcpy(&w, view.payloadArena.data() + record.payloadOffset, sizeof(w));
      const auto dstIdx = static_cast<std::size_t>(w.dstHandleIndex);
      if (dstIdx >= view.handles.size() ||
          view.handles[dstIdx].kind != D9C_CHUNK_HANDLE_KIND_TEXTURE || !objects[dstIdx]) {
        continue;
      }
      auto* dstTex = static_cast<D9CTexture*>(objects[dstIdx]);
      if (!dstTex->obj) continue;
      bool markedPlan = false;
      const auto srcIdx = static_cast<std::size_t>(w.srcHandleIndex);
      if (srcIdx < view.handles.size() &&
          view.handles[srcIdx].kind == D9C_CHUNK_HANDLE_KIND_TEXTURE && objects[srcIdx]) {
        auto* srcTex = static_cast<D9CTexture*>(objects[srcIdx]);
        if (srcTex->obj) {
          const auto& sDesc = srcTex->obj->desc();
          const auto& dDesc = dstTex->obj->desc();
          const std::uint32_t srcFaces = sDesc.type == core::TextureType::Cube ? 6u : 1u;
          const std::uint32_t dstFaces = dDesc.type == core::TextureType::Cube ? 6u : 1u;
          const std::uint32_t srcLevels = std::max(1u, srcTex->obj->subresourceCount() / srcFaces);
          const std::uint32_t dstLevels = std::max(1u, dstTex->obj->subresourceCount() / dstFaces);
          const bool syncPalettized =
              srcTex->palettized && dstTex->palettized && srcTex->d3dFormat == dstTex->d3dFormat;
          if (const auto mipPlan = dxmt9::d3d9::generated::resolveUpdateTextureMipPlan(
                  sDesc.width, sDesc.height, std::max(1u, sDesc.depth), srcLevels, dDesc.width,
                  dDesc.height, std::max(1u, dDesc.depth), dstLevels)) {
            for (std::uint32_t face = 0u; face < std::min(srcFaces, dstFaces); ++face) {
              for (std::uint32_t m = 0u; m < mipPlan->copyLevels; ++m) {
                const std::uint32_t srcSub = face * srcLevels + mipPlan->srcBase + m;
                const std::uint32_t dstSub = face * dstLevels + mipPlan->dstBase + m;
                if (syncPalettized && srcSub < srcTex->p8Levels.size() &&
                    dstSub < dstTex->p8Levels.size()) {
                  // A57: keep DEFAULT P8/A8P8 index shadow synchronized on DirectWire UpdateTexture.
                  dstTex->p8Levels[dstSub] = srcTex->p8Levels[srcSub];
                }
                dstTex->obj->markExternalGpuUpload(dstSub);
                if (dstSub < 64u) {
                  dstTex->writtenLevelMask.fetch_or(1ull << dstSub, std::memory_order_release);
                }
              }
            }
            markedPlan = true;
          } else if (syncPalettized) {
            const std::size_t n = std::min(srcTex->p8Levels.size(), dstTex->p8Levels.size());
            for (std::size_t sub = 0u; sub < n; ++sub) {
              dstTex->p8Levels[sub] = srcTex->p8Levels[sub];
            }
          }
        }
      }
      if (!markedPlan) {
        const std::uint32_t totalSubs = dstTex->obj->subresourceCount();
        for (std::uint32_t sub = 0u; sub < totalSubs; ++sub) {
          dstTex->obj->markExternalGpuUpload(sub);
          if (sub < 64u) {
            dstTex->writtenLevelMask.fetch_or(1ull << sub, std::memory_order_release);
          }
        }
      }
    }
    for (const std::uint32_t ri : updateSurfaceRecs) {
      const auto& record = view.records[ri];
      if (record.payloadSize < sizeof(D9CCommandChunkWireUpdateSurface) ||
          record.payloadOffset > view.payloadArena.size() ||
          record.payloadSize > view.payloadArena.size() - record.payloadOffset) {
        continue;
      }
      D9CCommandChunkWireUpdateSurface w{};
      std::memcpy(&w, view.payloadArena.data() + record.payloadOffset, sizeof(w));
      const auto dstIdx = static_cast<std::size_t>(w.dstHandleIndex);
      if (dstIdx >= view.handles.size() ||
          view.handles[dstIdx].kind != D9C_CHUNK_HANDLE_KIND_SURFACE || !objects[dstIdx]) {
        continue;
      }
      auto* dstSurf = static_cast<D9CSurface*>(objects[dstIdx]);
      if (dstSurf->ownerTex && dstSurf->ownerTex->obj) {
        dstSurf->ownerTex->obj->markExternalGpuUpload(dstSurf->ownerLevel);
        if (dstSurf->ownerLevel < 64u) {
          dstSurf->ownerTex->writtenLevelMask.fetch_or(1ull << dstSurf->ownerLevel,
                                                       std::memory_order_release);
        }
      }
    }
  }
  if (uploadDevice && uploadRecCount != 0u) {
    const std::span<const std::uint32_t> upIndices(
        heapUploadRecs.empty() ? stackUploadRecs.data() : heapUploadRecs.data(), uploadRecCount);
    if (!prepareInStreamUploadsForChunk(uploadDevice, view, upIndices, objects, candidate,
                                        replayToken)) {
      return DirectWireIngressStatus::InvalidWire;
    }
  }
  if (direct && !updateTextureRecs.empty()) {
    D9CDevice* snapDevice = uploadDevice ? uploadDevice : readbackDevice;
    const auto upper =
        (snapDevice && snapDevice->coreDev) ? snapDevice->dev().upperDevice() : nullptr;
    if (upper) {
      candidate.updateTextureDirtySnapshots.reserve(updateTextureRecs.size());
      for (const std::uint32_t ri : updateTextureRecs) {
        const auto& record = view.records[ri];
        if (record.payloadSize < sizeof(D9CCommandChunkWireUpdateTexture) ||
            record.payloadOffset > view.payloadArena.size() ||
            record.payloadSize > view.payloadArena.size() - record.payloadOffset) {
          continue;
        }
        D9CCommandChunkWireUpdateTexture w{};
        std::memcpy(&w, view.payloadArena.data() + record.payloadOffset, sizeof(w));
        const auto srcIdx = static_cast<std::size_t>(w.srcHandleIndex);
        if (srcIdx >= view.handles.size() ||
            view.handles[srcIdx].kind != D9C_CHUNK_HANDLE_KIND_TEXTURE || !objects[srcIdx]) {
          continue;
        }
        auto* srcTex = static_cast<D9CTexture*>(objects[srcIdx]);
        if (!srcTex || !srcTex->obj) continue;
        direct_wire::DirectUpdateTextureDirtySnapshot snap{};
        snap.recordIndex = ri;
        snap.srcTextureHandle = srcTex->obj->handle();
        if (upper->takeTextureDirtySnapshot(srcTex->obj->handle(), snap)) {
          candidate.updateTextureDirtySnapshots.push_back(std::move(snap));
        }
      }
    }
  }
  out = std::move(candidate);
  return DirectWireIngressStatus::Accepted;
}
}  // namespace

DirectWireIngressStatus prepareDirectWireChunk(std::span<const std::byte> blob,
                                               const CommandChunkEnvelope& envelope,
                                               const WireObjectRegistry& registry,
                                               const DirectWireIngressHooks& hooks,
                                               direct_wire::DirectWireSlabPool& pool,
                                               direct_wire::ValidatedWireChunk& out) noexcept {
  try {
    ImportedChunkView view;
    if (blob.empty() || blob.size() > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES ||
        !validateCommandChunk(blob, envelope, &view).valid())
      return DirectWireIngressStatus::InvalidWire;
    return capture(view, registry, hooks, &pool, out);
  } catch (...) {
    return DirectWireIngressStatus::AllocationFailed;
  }
}
DirectWireIngressStatus submitDirectWireChunk(direct_wire::ValidatedWireChunk&& chunk,
                                              direct_wire::DirectEncodeQueue& queue,
                                              bool waitIfFull, std::uint64_t* outPresentOrdinal,
                                              std::uint64_t* outFifoOrdinal,
                                              std::uint64_t* outChunkSeqId) noexcept {
  try {
    return queue.enqueueWireChunk(std::move(chunk), waitIfFull, outPresentOrdinal, outFifoOrdinal,
                                  outChunkSeqId)
               ? DirectWireIngressStatus::Accepted
               : DirectWireIngressStatus::QueueRejected;
  } catch (...) {
    return DirectWireIngressStatus::AllocationFailed;
  }
}
DirectWireIngressStatus submitDirectWireChunk(direct_wire::ValidatedWireChunk&& chunk,
                                              direct_wire::DirectEncodeQueue& queue,
                                              bool waitIfFull, std::uint64_t* outPresentOrdinal,
                                              std::uint64_t* outFifoOrdinal) noexcept {
  return submitDirectWireChunk(std::move(chunk), queue, waitIfFull, outPresentOrdinal,
                               outFifoOrdinal, nullptr);
}
}  // namespace dxmt9::d3d9

namespace dxmt9::d3d9 {
namespace {
void retainWrapper(std::uint32_t kind, void* object) noexcept {
  if (!object) return;
  switch (kind) {
    case D9C_CHUNK_HANDLE_KIND_TEXTURE:
      dxmt9c_texture_addref(static_cast<D9CTexture*>(object));
      break;
    case D9C_CHUNK_HANDLE_KIND_SURFACE:
      dxmt9c_surface_addref(static_cast<D9CSurface*>(object));
      break;
    case D9C_CHUNK_HANDLE_KIND_BUFFER:
      dxmt9c_buffer_addref(static_cast<D9CBuffer*>(object));
      break;
    case D9C_CHUNK_HANDLE_KIND_SHADER:
      dxmt9c_shader_addref(static_cast<D9CShader*>(object));
      break;
    case D9C_CHUNK_HANDLE_KIND_VERTEX_DECL:
      dxmt9c_vdecl_addref(static_cast<D9CVertexDecl*>(object));
      break;
    case D9C_CHUNK_HANDLE_KIND_QUERY:
      dxmt9c_query_addref(static_cast<D9CQuery*>(object));
      break;
    default:
      break;
  }
}
std::uint64_t wireHandleValue(const D9CWireHandle& handle) noexcept {
  return (static_cast<std::uint64_t>(handle.hi) << 32u) | handle.lo;
}
void directRelease(std::uint32_t kind, void* object) noexcept {
  switch (kind) {
    case D9C_CHUNK_HANDLE_KIND_TEXTURE:
      dxmt9c_texture_release(static_cast<D9CTexture*>(object));
      break;
    case D9C_CHUNK_HANDLE_KIND_SURFACE:
      dxmt9c_surface_release(static_cast<D9CSurface*>(object));
      break;
    case D9C_CHUNK_HANDLE_KIND_BUFFER:
      dxmt9c_buffer_release(static_cast<D9CBuffer*>(object));
      break;
    case D9C_CHUNK_HANDLE_KIND_SHADER:
      dxmt9c_shader_release(static_cast<D9CShader*>(object));
      break;
    case D9C_CHUNK_HANDLE_KIND_VERTEX_DECL:
      dxmt9c_vdecl_release(static_cast<D9CVertexDecl*>(object));
      break;
    case D9C_CHUNK_HANDLE_KIND_QUERY:
      dxmt9c_query_release(static_cast<D9CQuery*>(object));
      break;
    default:
      break;
  }
}
core::Handle directProject(std::uint32_t kind, void* object) noexcept {
  switch (kind) {
    case D9C_CHUNK_HANDLE_KIND_TEXTURE: {
      auto* wrapper = static_cast<D9CTexture*>(object);
      return wrapper->obj ? wrapper->obj->handle() : core::Handle{};
    }
    case D9C_CHUNK_HANDLE_KIND_SURFACE: {
      auto* wrapper = static_cast<D9CSurface*>(object);
      return wrapper->obj ? wrapper->obj->handle() : core::Handle{};
    }
    case D9C_CHUNK_HANDLE_KIND_BUFFER: {
      auto* wrapper = static_cast<D9CBuffer*>(object);
      return wrapper->obj ? wrapper->obj->handle() : core::Handle{};
    }
    case D9C_CHUNK_HANDLE_KIND_SHADER: {
      auto* wrapper = static_cast<D9CShader*>(object);
      return core::Handle{wrapper->denseId != 0u ? wrapper->denseId
                                                 : static_cast<std::uint64_t>(
                                                       reinterpret_cast<std::uintptr_t>(object))};
    }
    case D9C_CHUNK_HANDLE_KIND_VERTEX_DECL: {
      auto* wrapper = static_cast<D9CVertexDecl*>(object);
      return core::Handle{wrapper->denseId != 0u ? wrapper->denseId
                                                 : static_cast<std::uint64_t>(
                                                       reinterpret_cast<std::uintptr_t>(object))};
    }
    case D9C_CHUNK_HANDLE_KIND_QUERY: {
      auto* wrapper = static_cast<D9CQuery*>(object);
      return core::Handle{wrapper->denseId != 0u ? wrapper->denseId
                                                 : static_cast<std::uint64_t>(
                                                       reinterpret_cast<std::uintptr_t>(object))};
    }
    default:
      // Fallback for any unknown wrapper kind.
      return core::Handle{reinterpret_cast<std::uintptr_t>(object)};
  }
}
core::ChunkBufferBindingCaptureResult directCapture(
    void* context, std::span<const core::ChunkHandleEntry> resources,
    std::vector<core::ChunkBufferBindingSnapshot>& snapshots, std::uint64_t replayToken) {
  auto* device = static_cast<D9CDevice*>(context);
  const auto& upper = device->dev().upperDevice();
  return upper ? upper->captureChunkBufferBindings(resources, snapshots, replayToken)
               : core::ChunkBufferBindingCaptureResult::MissingRequired;
}
resources::ReplayTokenGuard directBeginReplayToken(void* context) noexcept {
  auto* device = static_cast<D9CDevice*>(context);
  const auto& upper = device->dev().upperDevice();
  return upper ? upper->beginReplayToken() : resources::ReplayTokenGuard{};
}
DirectWireIngressHooks directHooks(D9CDevice* device) noexcept {
  return {retainWrapper, directRelease, directProject,
          directCapture, device,        directBeginReplayToken};
}
std::int32_t directResult(DirectWireIngressStatus status) noexcept {
  if (status == DirectWireIngressStatus::Accepted) return core::D3D_OK;
  if (status == DirectWireIngressStatus::AllocationFailed ||
      status == DirectWireIngressStatus::NoStorage)
    return core::E_OUTOFMEMORY;
  if (status == DirectWireIngressStatus::QueueRejected) return core::D3DERR_DEVICELOST;
  return core::D3DERR_INVALIDCALL;
}
std::span<const std::byte> directSpan(const D9CWireHandle& token, std::uint32_t size) noexcept {
  if (!size) return {};
  const auto address = wireHandleValue(token);
  if (address > std::numeric_limits<std::uintptr_t>::max() - size) return {};
  const auto* ptr = reinterpret_cast<const std::byte*>(static_cast<std::uintptr_t>(address));
  return ptr ? std::span<const std::byte>(ptr, size) : std::span<const std::byte>{};
}

struct DeferredSharedCommandIngestState {
  std::uint64_t seqToken = 0u;
  std::uint32_t slotIndex = 0u;
  std::uint32_t wireBytes = 0u;
  direct_wire::ValidatedWireChunk owned;
  QueryIssueBatch queryIssues;
  std::vector<std::uint32_t> touchedWarmSlots;
};

DirectWireIngressStatus submitPreservedChunk(
    direct_wire::ValidatedWireChunk& owned, const QueryIssueBatch& queryIssues,
    const std::vector<std::uint32_t>& touchedWarmSlots, std::uint64_t traceWork,
    direct_wire::DirectEncodeQueue& queue, bool waitIfFull, std::uint64_t* outPresentOrdinal,
    DirectWireWarmPinCache* warmPinCache, std::uint64_t* outPresentOrdInternal,
    std::atomic<std::uint64_t>* lastReadbackSeqOut,
    std::uint64_t* outAdmittedChunkSeqId = nullptr) noexcept {
  for (const auto& [state, count] : queryIssues) {
    state->admittedIssueCount.fetch_add(count, std::memory_order_release);
  }
  const bool chunkHasReadback = owned.hasReadback;
  std::uint64_t admittedOrdinal = 0;
  std::uint64_t admittedSeq = 0;
  std::uint64_t localPresentOrdinal = 0u;
  DirectWireIngressStatus status = DirectWireIngressStatus::QueueRejected;
  try {
    status = queue.enqueueWireChunkPreserve(
                 owned, waitIfFull, outPresentOrdinal ? outPresentOrdinal : &localPresentOrdinal,
                 &admittedOrdinal, &admittedSeq)
                 ? DirectWireIngressStatus::Accepted
                 : DirectWireIngressStatus::QueueRejected;
  } catch (...) {
    status = DirectWireIngressStatus::AllocationFailed;
  }
  if (outPresentOrdInternal) {
    *outPresentOrdInternal = outPresentOrdinal ? *outPresentOrdinal : localPresentOrdinal;
  }
  if (status == DirectWireIngressStatus::Accepted) {
    if (outAdmittedChunkSeqId) {
      *outAdmittedChunkSeqId = admittedSeq;
    }
    if (chunkHasReadback && lastReadbackSeqOut && admittedSeq != 0u) {
      auto cur = lastReadbackSeqOut->load(std::memory_order_relaxed);
      while (cur < admittedSeq &&
             !lastReadbackSeqOut->compare_exchange_weak(cur, admittedSeq, std::memory_order_release,
                                                        std::memory_order_relaxed)) {
      }
    }
    if (tracing::enabled() && traceWork != 0u) {
      const auto owner = tracing::owner_id(&queue);
      tracing::observe(tracing::Category::Replay, tracing::EventId::ReplayPublish, owner, traceWork,
                       admittedSeq, tracing::Phase::Instant, owner);
    }
    if (warmPinCache && !touchedWarmSlots.empty()) {
      warmPinCache->finishCapture(touchedWarmSlots, admittedSeq, true);
    }
    for (const auto& [state, _] : queryIssues) {
      auto cur = state->admittedMaxOrdinal.load(std::memory_order_relaxed);
      while (cur < admittedOrdinal &&
             !state->admittedMaxOrdinal.compare_exchange_weak(
                 cur, admittedOrdinal, std::memory_order_release, std::memory_order_relaxed)) {
      }
      auto curSeq = state->admittedMaxSeq.load(std::memory_order_relaxed);
      while (curSeq < admittedSeq &&
             !state->admittedMaxSeq.compare_exchange_weak(
                 curSeq, admittedSeq, std::memory_order_release, std::memory_order_relaxed)) {
      }
    }
  } else {
    for (const auto& [state, count] : queryIssues) {
      state->admittedIssueCount.fetch_sub(count, std::memory_order_release);
    }
  }
  return status;
}

void logIngressFailure(DirectWireIngressStatus status, std::size_t wireBytes,
                       const direct_wire::DirectWireSlabPool* pool,
                       const direct_wire::DirectEncodeQueue& queue) noexcept {
  const auto p = queue.progress();
  const std::size_t poolInUse = pool ? pool->inUseCount() : 0u;
  const std::size_t poolSlots = pool ? pool->slotCount() : 0u;
  util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
             "ingress status=%u wireBytes=%zu poolInUse=%zu poolSlots=%zu "
             "queuedItems=%zu queuedBytes=%zu pendingCompletions=%zu "
             "admitted=%llu encoded=%llu seq=%llu present=%llu completed=%llu "
             "presentCompleted=%llu stopped=%u failStop=%u",
             static_cast<unsigned>(status), wireBytes, poolInUse, poolSlots, p.queuedItems,
             p.queuedBytes, p.pendingCompletions,
             static_cast<unsigned long long>(p.lastAdmittedOrdinal),
             static_cast<unsigned long long>(p.encodedOrdinal),
             static_cast<unsigned long long>(p.lastAdmittedSeqId),
             static_cast<unsigned long long>(p.lastPresentOrdinal),
             static_cast<unsigned long long>(p.completedSeqId),
             static_cast<unsigned long long>(p.presentCompletedSeqId),
             static_cast<unsigned>(p.stopped), static_cast<unsigned>(p.failStop));
}

template <typename Prepare>
std::int32_t commitPrepared(std::size_t wireBytes, direct_wire::DirectWireSlabPool* pool,
                            direct_wire::DirectEncodeQueue& queue, bool waitIfFull,
                            std::uint64_t* outPresentOrdinal, Prepare prepare,
                            DirectWireWarmPinCache* warmPinCache = nullptr,
                            std::uint64_t* outPresentOrdInternal = nullptr,
                            std::atomic<std::uint64_t>* lastReadbackSeqOut = nullptr,
                            DirectWireIngressStatus* outStatus = nullptr,
                            std::shared_ptr<void>* outDeferredOnQueueReject = nullptr,
                            std::uint64_t deferredSeqToken = 0u,
                            std::uint64_t* outAdmittedChunkSeqId = nullptr) noexcept {
  tracing::TraceScope replay;
  std::uint64_t traceWork = 0u;
  if (tracing::enabled()) {
    traceWork = tracing::next_observation_id();
    replay = tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Replay),
                                 static_cast<std::uint16_t>(tracing::EventId::ReplayBegin),
                                 static_cast<std::uint16_t>(tracing::EventId::ReplayEnd), 0u,
                                 traceWork, tracing::owner_id(&queue));
  }
  direct_wire::ValidatedWireChunk owned;
  queue.recycleRetiredChunkVectors(owned);
  thread_local QueryIssueBatch queryIssues;
  thread_local std::vector<std::uint32_t> touchedWarmSlots;
  struct QueryBatchScope {
    QueryIssueBatch& batch;
    DirectWireWarmPinCache* cache;
    std::vector<std::uint32_t>& touched;
    std::uint64_t admittedSeq = 0u;
    bool accepted = false;
    void finishNow() noexcept {
      if (cache && !touched.empty()) {
        cache->finishCapture(touched, admittedSeq, accepted);
      }
      touched.clear();
    }
    ~QueryBatchScope() {
      finishNow();
      batch.clear();
    }
  } queryBatchScope{queryIssues, warmPinCache, touchedWarmSlots};
  DirectWireIngressStatus status;
  for (;;) {
    if (waitIfFull && !queue.waitAdmission(wireBytes)) {
      status = queue.isStoppedOrFailStopped() || (wireBytes != 0 && wireBytes <= queue.maxBytes())
                   ? DirectWireIngressStatus::QueueRejected
                   : DirectWireIngressStatus::InvalidWire;
      break;
    }
    queryIssues.clear();
    queryBatchScope.finishNow();
    status = prepare(owned, queryIssues, touchedWarmSlots);
    if (!waitIfFull || !pool || status != DirectWireIngressStatus::NoStorage ||
        pool->slotCount() == 0)
      break;
    if (queue.isStoppedOrFailStopped()) {
      status = DirectWireIngressStatus::QueueRejected;
      break;
    }
    tracing::TraceScope wait;
    if (tracing::enabled()) {
      wait = tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Wait),
                                 static_cast<std::uint16_t>(tracing::EventId::RingWaitBegin),
                                 static_cast<std::uint16_t>(tracing::EventId::RingWaitEnd), 0u,
                                 traceWork, tracing::owner_id(&queue));
    }
    pool->waitForFreeSlot(std::chrono::milliseconds(1));
  }
  if (status == DirectWireIngressStatus::Accepted) {
    status = submitPreservedChunk(owned, queryIssues, touchedWarmSlots, traceWork, queue,
                                  waitIfFull, outPresentOrdinal, warmPinCache,
                                  outPresentOrdInternal, lastReadbackSeqOut, outAdmittedChunkSeqId);
    if (status == DirectWireIngressStatus::Accepted) {
      queryBatchScope.accepted = true;
      touchedWarmSlots.clear();
    } else if (status == DirectWireIngressStatus::QueueRejected && !waitIfFull &&
               outDeferredOnQueueReject != nullptr && !queue.isStoppedOrFailStoppedFast()) {
      // Preserve the captured chunk + adopted slab (keeping slot state=2) and
      // defer warm-pin finish until the retry submits or fail-stops (A7-P0-D2).
      try {
        auto deferred = std::make_shared<DeferredSharedCommandIngestState>();
        deferred->seqToken = deferredSeqToken;
        deferred->wireBytes = static_cast<std::uint32_t>(wireBytes);
        deferred->owned = std::move(owned);
        deferred->queryIssues = std::move(queryIssues);
        deferred->touchedWarmSlots = std::move(touchedWarmSlots);
        *outDeferredOnQueueReject = std::move(deferred);
        queryIssues.clear();
        touchedWarmSlots.clear();
      } catch (...) {
        status = DirectWireIngressStatus::AllocationFailed;
      }
    }
  }
  queryBatchScope.finishNow();
  if (outStatus) {
    *outStatus = status;
  }
  if (status != DirectWireIngressStatus::Accepted &&
      !(status == DirectWireIngressStatus::QueueRejected && outDeferredOnQueueReject != nullptr &&
        *outDeferredOnQueueReject != nullptr)) {
    logIngressFailure(status, wireBytes, pool, queue);
  }
  return directResult(status);
}
DirectWireIngressStatus captureValidatedView(
    const ImportedChunkView& view, const WireObjectRegistry& registry,
    const DirectWireIngressHooks& hooks, DirectWireSlabPool* pool, ValidatedWireChunk& out,
    QueryIssueBatch& queryIssues, DirectWireSlab* preAdoptedSlab = nullptr,
    DirectWireWarmPinCache* warmPinCache = nullptr, std::uint64_t completedSeqId = 0u,
    std::vector<std::uint32_t>* outTouchedWarmSlots = nullptr, D9CDevice* uploadDevice = nullptr,
    bool skipRecordScan = false, D9CDevice* readbackDevice = nullptr) noexcept {
  try {
    return capture(view, registry, hooks, pool, out, &queryIssues, preAdoptedSlab, warmPinCache,
                   completedSeqId, outTouchedWarmSlots, uploadDevice, skipRecordScan,
                   readbackDevice);
  } catch (...) {
    return DirectWireIngressStatus::AllocationFailed;
  }
}

void releaseSharedCommandSlot(void* ctx, std::size_t slotIndex) noexcept {
  auto* ring = static_cast<D9CSharedCommandRingStorage*>(ctx);
  if (!ring || !ring->header || slotIndex >= ring->slotCount) {
    return;
  }
  std::uint32_t expected = 2u;
  __atomic_compare_exchange_n(&ring->header->slots[slotIndex].state, &expected, 0u, false,
                              __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

}  // namespace

std::int32_t commitDirectWireChunk(D9CDevice* device, const D9CCommandChunk& chunk,
                                   direct_wire::DirectWireSlabPool& pool,
                                   direct_wire::DirectEncodeQueue& queue, bool waitIfFull,
                                   std::uint64_t* outPresentOrdinal) noexcept {
  if (!device || chunk.version != D9C_COMMAND_CHUNK_VERSION || !chunk.recordBytes ||
      chunk.recordBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES)
    return core::D3DERR_INVALIDCALL;
  const CommandChunkEnvelope envelope{chunk.version, chunk.recordCount, chunk.handleCount,
                                      chunk.producerIdentity};
  const auto blob = directSpan(chunk.records, chunk.recordBytes);
  tracing::TraceScope ingress;
  if (tracing::enabled()) {
    ingress = tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Import),
                                  static_cast<std::uint16_t>(tracing::EventId::ImportBegin),
                                  static_cast<std::uint16_t>(tracing::EventId::ImportEnd), 0u,
                                  tracing::next_observation_id(), tracing::owner_id(&queue));
  }
  ImportedChunkView view;
  if (!validateCommandChunk(blob, envelope, &view).valid()) return core::D3DERR_INVALIDCALL;
  std::uint64_t observedPresentOrd = 0u;
  const auto hr = commitPrepared(
      chunk.recordBytes, &pool, queue, waitIfFull, outPresentOrdinal,
      [&](auto& owned, auto& queryIssues, auto& touchedSlots) {
        return captureValidatedView(view, device->wireObjects, directHooks(device), &pool, owned,
                                    queryIssues, nullptr, nullptr, queue.completedSeqIdFast(),
                                    &touchedSlots, device, false, device);
      },
      nullptr, &observedPresentOrd, &device->lastAdmittedReadbackSeqId);
  return hr;
}
void resetDeferredSharedCommandIngest(D9CDevice* device) noexcept {
  if (!device) return;
  if (auto deferred = std::static_pointer_cast<DeferredSharedCommandIngestState>(
          std::move(device->deferredSharedCommandIngest))) {
    if (!deferred->touchedWarmSlots.empty()) {
      device->warmPinCache.finishCapture(deferred->touchedWarmSlots, 0u, false);
      deferred->touchedWarmSlots.clear();
    }
  }
}

std::int32_t ingestPendingSharedCommandSlots(D9CDevice* device, bool waitIfFull,
                                             std::uint64_t* outPresentOrdinal,
                                             std::size_t* outIngestedCount) noexcept {
  if (outIngestedCount) *outIngestedCount = 0u;
  if (!device || !device->sharedCommandRing) return core::D3D_OK;
  const auto& ring = device->sharedCommandRing;
  if (!ring->header || !ring->data || ring->slotCount == 0u || ring->slotCapacity == 0u) {
    return core::D3D_OK;
  }
  auto* hdr = ring->header;
  if (__atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u) {
    return core::D3DERR_DEVICELOST;
  }
  if (__atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) <=
      __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE)) {
    return core::D3D_OK;
  }
  const auto& upper = device->dev().upperDevice();
  if (!upper || !upper->directEncodeQueue()) {
    return core::D3DERR_DEVICELOST;
  }
  auto& queue = *upper->directEncodeQueue();
  auto notifyIngestWaiters = [&]() noexcept {
    if (device->sharedCommandIngestWaiters.load(std::memory_order_seq_cst) != 0u) {
      std::lock_guard waitLock(device->sharedCommandIngestWaitMutex);
      device->sharedCommandIngestWaitCv.notify_all();
    }
  };
  auto failStopIngest = [&]() noexcept {
    __atomic_store_n(&hdr->failStop, 1u, __ATOMIC_RELEASE);
    upper->queue().completeDirectWireChunk(0, false, 0, false);
    notifyIngestWaiters();
  };
  auto dropDeferredOnFailStop = [&]() noexcept { resetDeferredSharedCommandIngest(device); };
  for (;;) {
    if (__atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u ||
        queue.isStoppedOrFailStoppedFast()) {
      dropDeferredOnFailStop();
      notifyIngestWaiters();
      return core::D3DERR_DEVICELOST;
    }
    if (device->deferredSharedCommandIngest) {
      auto deferred = std::static_pointer_cast<DeferredSharedCommandIngestState>(
          device->deferredSharedCommandIngest);
      if (!queue.hasAdmissionRoom(deferred->wireBytes)) {
        if (!waitIfFull) break;
        if (!queue.waitAdmission(deferred->wireBytes)) {
          util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                     "shared-ring failStop: deferred waitAdmission failed wireBytes=%u seq=%llu",
                     deferred->wireBytes, static_cast<unsigned long long>(deferred->seqToken));
          dropDeferredOnFailStop();
          failStopIngest();
          return core::D3DERR_DEVICELOST;
        }
        continue;
      }
      std::uint64_t slotPresentOrdinal = 0u;
      std::uint64_t observedPresentOrd = 0u;
      std::uint64_t admittedChunkSeqId = 0u;
      const auto retryStatus = submitPreservedChunk(
          deferred->owned, deferred->queryIssues, deferred->touchedWarmSlots, 0u, queue, waitIfFull,
          &slotPresentOrdinal, &device->warmPinCache, &observedPresentOrd,
          &device->lastAdmittedReadbackSeqId, &admittedChunkSeqId);
      if (retryStatus != DirectWireIngressStatus::Accepted) {
        if (retryStatus == DirectWireIngressStatus::QueueRejected && !waitIfFull &&
            !queue.isStoppedOrFailStoppedFast()) {
          break;
        }
        logIngressFailure(retryStatus, deferred->wireBytes, nullptr, queue);
        dropDeferredOnFailStop();
        failStopIngest();
        return directResult(retryStatus);
      }
      const std::uint64_t completedToken = deferred->seqToken;
      const std::uint32_t completedSlotIndex = deferred->slotIndex;
      device->deferredSharedCommandIngest.reset();
      if (slotPresentOrdinal != 0u) {
        device->lastIngestedPresentOrdinal.store(slotPresentOrdinal, std::memory_order_release);
      }
      queue.recordSharedSlotChunkSeq(completedToken, admittedChunkSeqId);
      releaseSharedCommandSlot(ring.get(), completedSlotIndex);
      __atomic_store_n(&hdr->consumerSeq, completedToken, __ATOMIC_SEQ_CST);
      notifyIngestWaiters();
      if (observedPresentOrd != 0u && (observedPresentOrd & 15u) == 0u) {
        device->warmPinCache.sweepIdle(queue.completedSeqIdFast(), 2u);
      }
      if (outPresentOrdinal && slotPresentOrdinal != 0u) {
        *outPresentOrdinal = slotPresentOrdinal;
      }
      if (outIngestedCount) {
        ++(*outIngestedCount);
      }
      continue;
    }
    const std::uint64_t cons = __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE);
    const std::uint64_t prod = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
    if (cons >= prod) break;
    const std::uint32_t slotIndex = static_cast<std::uint32_t>(cons % ring->slotCount);
    auto& slotMeta = hdr->slots[slotIndex];
    const std::uint32_t slotState = __atomic_load_n(&slotMeta.state, __ATOMIC_ACQUIRE);
    const std::uint64_t expectedSeq = cons + 1u;
    const std::uint64_t slotSeqToken = slotMeta.seqToken;
    const std::uint32_t wireBytes = slotMeta.byteSize;
    const std::uint32_t slotRecordCount = slotMeta.recordCount;
    const std::uint32_t slotHandleCount = slotMeta.handleCount;
    const std::uint64_t slotFlags = slotMeta.flags;
    const D9CCommandChunkProducerIdentity slotProducerIdentity = slotMeta.producerIdentity;
    if (slotState != 1u || slotSeqToken != expectedSeq) {
      util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                 "shared-ring failStop: bad slot meta slot=%u state=%u seqToken=%llu expected=%llu "
                 "prod=%llu",
                 slotIndex, slotState, static_cast<unsigned long long>(slotSeqToken),
                 static_cast<unsigned long long>(expectedSeq),
                 static_cast<unsigned long long>(prod));
      failStopIngest();
      return core::D3DERR_INVALIDCALL;
    }
    if (wireBytes == 0u || wireBytes > ring->slotCapacity ||
        wireBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) {
      util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                 "shared-ring failStop: bad wireBytes=%u cap=%u slot=%u seq=%llu", wireBytes,
                 ring->slotCapacity, slotIndex, static_cast<unsigned long long>(expectedSeq));
      failStopIngest();
      return core::D3DERR_INVALIDCALL;
    }
    if (device->hasDirtyManagedPatches.load(std::memory_order_acquire)) {
      std::size_t flushedPatches = 0u;
      bool patchesQueueFull = false;
      const bool ok = flushDirtyManagedBufferPatches(
          device, waitIfFull, &flushedPatches, &patchesQueueFull,
          /*maxAfterProducerSeq=*/expectedSeq > 0u ? (expectedSeq - 1u) : 0u);
      if (flushedPatches > 0u && outIngestedCount) {
        *outIngestedCount += flushedPatches;
      }
      if (!ok) {
        util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                   "shared-ring failStop: flushDirtyManagedBufferPatches failed seq=%llu",
                   static_cast<unsigned long long>(expectedSeq));
        failStopIngest();
        return core::D3DERR_DEVICELOST;
      }
      if (patchesQueueFull) {
        break;
      }
    }
    if (!queue.hasAdmissionRoom(wireBytes)) {
      if (!waitIfFull) break;
      const bool okWait = queue.waitAdmission(wireBytes);
      if (!okWait) {
        util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                   "shared-ring failStop: waitAdmission failed wireBytes=%u seq=%llu", wireBytes,
                   static_cast<unsigned long long>(expectedSeq));
        failStopIngest();
        return core::D3DERR_DEVICELOST;
      }
      continue;
    }
    auto& slabPool = upper->queue().directWireSlabPool();
    DirectWireSlab snapshotSlab;
    bool gotSlab = false;
    for (;;) {
      const auto acqStatus = slabPool.tryAcquire(wireBytes, snapshotSlab);
      if (acqStatus == SlabAcquireStatus::Acquired) {
        gotSlab = true;
        break;
      }
      if (acqStatus == SlabAcquireStatus::Exhausted) {
        if (!waitIfFull) break;
        if (__atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u ||
            queue.isStoppedOrFailStoppedFast()) {
          notifyIngestWaiters();
          return core::D3DERR_DEVICELOST;
        }
        slabPool.waitForFreeSlot(std::chrono::milliseconds(1));
        continue;
      }
      util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                 "shared-ring failStop: slab acquire failed status=%u wireBytes=%u seq=%llu",
                 static_cast<unsigned>(acqStatus), wireBytes,
                 static_cast<unsigned long long>(expectedSeq));
      failStopIngest();
      return acqStatus == SlabAcquireStatus::AllocationFailed ? core::E_OUTOFMEMORY
                                                              : core::D3DERR_INVALIDCALL;
    }
    if (!gotSlab) {
      break;
    }
    std::byte* slotPtr = reinterpret_cast<std::byte*>(
        ring->data + static_cast<std::size_t>(slotIndex) * ring->slotCapacity);
    tracing::TraceScope ingress;
    if (tracing::enabled()) {
      ingress = tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Import),
                                    static_cast<std::uint16_t>(tracing::EventId::ImportBegin),
                                    static_cast<std::uint16_t>(tracing::EventId::ImportEnd), 0u,
                                    expectedSeq, tracing::owner_id(&queue));
    }
    // Transition slot state and snapshot PE-writable bytes into private unix
    // memory before validating so concurrent PE writes cannot cause TOCTOU.
    __atomic_store_n(&slotMeta.state, 2u, __ATOMIC_RELEASE);
    std::memcpy(snapshotSlab.data(), slotPtr, wireBytes);
    const std::span<const std::byte> ownedBlob(snapshotSlab.data(), wireBytes);
    const CommandChunkEnvelope envelope{D9C_COMMAND_CHUNK_VERSION, slotRecordCount, slotHandleCount,
                                        slotProducerIdentity};
    const bool isPayloadFirst = (slotFlags & D9C_SHARED_COMMAND_SLOT_FLAG_PAYLOAD_FIRST) != 0u;
    const bool hasSharedHandles = (slotFlags & D9C_SHARED_COMMAND_SLOT_FLAG_SHARED_HANDLES) != 0u;
    ImportedChunkView view;
    const auto validation = isPayloadFirst ? validatePayloadFirstCommandChunk(
                                                 ownedBlob, envelope, &view, hasSharedHandles)
                                           : validateCommandChunk(ownedBlob, envelope, &view);
    if (!validation.valid()) {
      util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                 "shared-ring failStop: chunk validation failed status=%u wireBytes=%u "
                 "records=%u handles=%u payloadFirst=%u recIdx=%u secIdx=%u hdlIdx=%u seq=%llu",
                 static_cast<unsigned>(validation.status), wireBytes, slotRecordCount,
                 slotHandleCount, isPayloadFirst ? 1u : 0u, validation.failedRecordIndex,
                 validation.failedSectionIndex, validation.failedHandleIndex,
                 static_cast<unsigned long long>(expectedSeq));
      failStopIngest();
      return core::D3DERR_INVALIDCALL;
    }
    std::uint64_t slotPresentOrdinal = 0u;
    if (device->hasDrawTimeUploadBuffers.load(std::memory_order_acquire)) {
      if (!flushDrawTimeUploadBuffers(device)) {
        util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                   "shared-ring failStop: flushDrawTimeUploadBuffers failed seq=%llu",
                   static_cast<unsigned long long>(expectedSeq));
        failStopIngest();
        return core::D3DERR_DEVICELOST;
      }
    }
    std::uint64_t observedPresentOrd = 0u;
    std::uint64_t admittedChunkSeqId = 0u;
    DirectWireIngressStatus commitStatus = DirectWireIngressStatus::Accepted;
    const auto hr = commitPrepared(
        wireBytes, nullptr, queue, waitIfFull, &slotPresentOrdinal,
        [&](auto& owned, auto& queryIssues, auto& touchedSlots) {
          const auto status = captureValidatedView(
              view, device->wireObjects, directHooks(device), nullptr, owned, queryIssues,
              &snapshotSlab, &device->warmPinCache, queue.completedSeqIdFast(), &touchedSlots,
              device, /*skipRecordScan=*/false, device);
          if (status != DirectWireIngressStatus::Accepted) return status;
          owned.sectionsValidated = true;
          owned.deferredValidateFn = nullptr;
          owned.producerSeq = expectedSeq;
          return status;
        },
        &device->warmPinCache, &observedPresentOrd, &device->lastAdmittedReadbackSeqId,
        &commitStatus, &device->deferredSharedCommandIngest, expectedSeq, &admittedChunkSeqId);
    if (hr != core::D3D_OK) {
      if (commitStatus == DirectWireIngressStatus::QueueRejected && !waitIfFull &&
          device->deferredSharedCommandIngest != nullptr && !queue.isStoppedOrFailStoppedFast()) {
        // Chunk + private snapshot slab are preserved in `deferredSharedCommandIngest`
        // with `slotMeta.state == 2u`; retry on the next worker poll without
        // releasing the ring slot or re-running capture side effects (A7-P0-D2).
        std::static_pointer_cast<DeferredSharedCommandIngestState>(
            device->deferredSharedCommandIngest)
            ->slotIndex = slotIndex;
        break;
      }
      dropDeferredOnFailStop();
      failStopIngest();
      return hr;
    }
    if (slotPresentOrdinal != 0u) {
      device->lastIngestedPresentOrdinal.store(slotPresentOrdinal, std::memory_order_release);
    }
    queue.recordSharedSlotChunkSeq(expectedSeq, admittedChunkSeqId);
    releaseSharedCommandSlot(ring.get(), slotIndex);
    __atomic_store_n(&hdr->consumerSeq, expectedSeq, __ATOMIC_SEQ_CST);
    notifyIngestWaiters();
    if (observedPresentOrd != 0u && (observedPresentOrd & 15u) == 0u) {
      device->warmPinCache.sweepIdle(queue.completedSeqIdFast(), 2u);
    }
    if (outPresentOrdinal && slotPresentOrdinal != 0u) {
      *outPresentOrdinal = slotPresentOrdinal;
    }
    if (outIngestedCount) {
      ++(*outIngestedCount);
    }
  }
  return core::D3D_OK;
}

std::int32_t waitForSharedCommandRingIngested(D9CDevice* device,
                                              std::uint64_t* outPresentOrdinal) noexcept {
  if (!device || !device->sharedCommandRing) return core::D3D_OK;
  auto ring = device->sharedCommandRing;
  auto* hdr = ring->header;
  if (!hdr || !ring->data) return core::D3D_OK;
  const std::uint64_t target = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
  if (__atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) >= target) {
    if (outPresentOrdinal) {
      *outPresentOrdinal =
          std::max(device->lastIngestedPresentOrdinal.load(std::memory_order_acquire),
                   __atomic_load_n(&hdr->producerPresentOrdinal, __ATOMIC_ACQUIRE));
    }
    return __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u ? core::D3DERR_DEVICELOST
                                                                   : core::D3D_OK;
  }
  const auto upper = device->coreDev ? device->dev().upperDevice() : nullptr;
  if (!upper || !upper->directEncodeQueue()) {
    return core::D3DERR_DEVICELOST;
  }
  auto& queue = *upper->directEncodeQueue();
  if (!queue.hasActiveIngestWorker()) {
    // Only synthetic tests without a running worker thread hit this fallback.
    if (queue.isStoppedOrFailStoppedFast()) {
      return core::D3DERR_DEVICELOST;
    }
    return ingestPendingSharedCommandSlots(device, true, outPresentOrdinal, nullptr);
  }
  queue.notifyConsumer();
  for (std::uint32_t spin = 0u; spin < 64u; ++spin) {
    if (__atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) >= target) {
      if (outPresentOrdinal) {
        *outPresentOrdinal =
            std::max(device->lastIngestedPresentOrdinal.load(std::memory_order_acquire),
                     __atomic_load_n(&hdr->producerPresentOrdinal, __ATOMIC_ACQUIRE));
      }
      return __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u ? core::D3DERR_DEVICELOST
                                                                     : core::D3D_OK;
    }
    if (__atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u ||
        queue.isStoppedOrFailStoppedFast()) {
      return core::D3DERR_DEVICELOST;
    }
#if defined(__aarch64__) || defined(_M_ARM64)
    asm volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
  }
  std::unique_lock waitLock(device->sharedCommandIngestWaitMutex);
  device->sharedCommandIngestWaiters.fetch_add(1u, std::memory_order_seq_cst);
  queue.notifyConsumer();
  while (__atomic_load_n(&hdr->consumerSeq, __ATOMIC_SEQ_CST) < target &&
         __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) == 0u &&
         !queue.isStoppedOrFailStoppedFast()) {
    device->sharedCommandIngestWaitCv.wait_for(waitLock, std::chrono::milliseconds(1), [&] {
      return __atomic_load_n(&hdr->consumerSeq, __ATOMIC_SEQ_CST) >= target ||
             __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u ||
             queue.isStoppedOrFailStoppedFast();
    });
    if (__atomic_load_n(&hdr->consumerSeq, __ATOMIC_SEQ_CST) < target &&
        __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_ACQUIRE) != 0u) {
      queue.notifyConsumer();
    }
  }
  device->sharedCommandIngestWaiters.fetch_sub(1u, std::memory_order_release);
  if (__atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u ||
      queue.isStoppedOrFailStoppedFast()) {
    return core::D3DERR_DEVICELOST;
  }
  if (outPresentOrdinal) {
    *outPresentOrdinal =
        std::max(device->lastIngestedPresentOrdinal.load(std::memory_order_acquire),
                 __atomic_load_n(&hdr->producerPresentOrdinal, __ATOMIC_ACQUIRE));
  }
  return core::D3D_OK;
}

bool ingestSharedCommandRingFromWorker(void* ctx) noexcept {
  auto* device = static_cast<D9CDevice*>(ctx);
  std::size_t ingested = 0u;
  (void)ingestPendingSharedCommandSlots(device, false, nullptr, &ingested);
  return ingested > 0u;
}

std::int32_t ringDirectWireSharedCommandDoorbell(D9CDevice* device, std::uint32_t mode,
                                                 direct_wire::DirectEncodeQueue& queue,
                                                 std::uint64_t* outPresentOrdinal) noexcept {
  if (!device || !device->sharedCommandRing) return core::D3DERR_INVALIDCALL;
  const auto& ring = device->sharedCommandRing;
  if (!ring->header || !ring->data) {
    return core::D3DERR_INVALIDCALL;
  }
  __atomic_fetch_add(&ring->header->doorbellRings, 1ull, __ATOMIC_RELAXED);
  if (mode == D9C_SHARED_COMMAND_RING_DOORBELL_WAKE) {
    queue.notifyConsumer();
    return core::D3D_OK;
  }
  if (mode == D9C_SHARED_COMMAND_RING_DOORBELL_PACE_PRESENT) {
    queue.notifyConsumer();
    if (outPresentOrdinal) {
      *outPresentOrdinal =
          std::max(device->lastIngestedPresentOrdinal.load(std::memory_order_acquire),
                   __atomic_load_n(&ring->header->producerPresentOrdinal, __ATOMIC_ACQUIRE));
    }
    return core::D3D_OK;
  }
  if (mode == D9C_SHARED_COMMAND_RING_DOORBELL_SYNC) {
    return waitForSharedCommandRingIngested(device, outPresentOrdinal);
  }
  return core::D3DERR_INVALIDCALL;
}
}  // namespace dxmt9::d3d9

namespace {

void logCommitChunkEntry(D9CDevice* device, std::uint32_t recordCount, std::uint32_t handleCount) {
  if (!dxmt9::util::shouldLog(dxmt9::util::LogLevel::Debug)) return;
  std::uint64_t nativeTid = 0;
#ifdef __APPLE__
  (void)pthread_threadid_np(nullptr, &nativeTid);
#endif
  dxmt9::util::logf(dxmt9::util::LogLevel::Debug, "dxmt9-device",
                    "unix_commit_chunk_entry device=%p native_tid=0x%llx "
                    "recordCount=%u handleCount=%u",
                    static_cast<void*>(device), static_cast<unsigned long long>(nativeTid),
                    recordCount, handleCount);
}

std::int32_t waitAndMaterializePendingReadbacks(D9CDevice* d, dxmt9::Device& upper) noexcept {
  std::uint64_t readbackSeq = d->lastAdmittedReadbackSeqId.load(std::memory_order_acquire);
  if (readbackSeq == 0u ||
      readbackSeq <= d->lastDrainedReadbackSeqId.load(std::memory_order_acquire)) {
    return dxmt9::core::D3D_OK;
  }
  std::vector<D9CDevice::PendingReadbackDestination> destinations;
  for (;;) {
    if (upper.queue().completedSeqIdAcquire() < readbackSeq &&
        !upper.queue().waitDirectEncodeSeq(readbackSeq)) {
      return dxmt9::core::D3DERR_DEVICELOST;
    }
    const std::uint64_t latest = d->lastAdmittedReadbackSeqId.load(std::memory_order_acquire);
    if (latest > readbackSeq) {
      readbackSeq = latest;
      continue;
    }
    {
      std::lock_guard rbLock(d->pendingReadbackMutex);
      destinations.swap(d->pendingReadbackDestinations);
    }
    break;
  }
  int32_t firstError = dxmt9::core::D3D_OK;
  for (const auto& entry : destinations) {
    const auto& dst = entry.surface;
    if (!dst || !dst->valid()) continue;
    const auto& desc = dst->desc();
    dxmt9::core::ReadbackDesc backendDesc{};
    backendDesc.source = dst->handle();
    backendDesc.destination = dst->handle();
    backendDesc.sourceRect = {0, 0, static_cast<std::int32_t>(desc.width),
                              static_cast<std::int32_t>(desc.height)};
    dxmt9::core::ReadbackPixels pixels{};
    if (!upper.readbackSurface(backendDesc, pixels)) {
      if (firstError == dxmt9::core::D3D_OK) firstError = dxmt9::core::D3DERR_DEVICELOST;
      continue;
    }
    auto dstRegion = dst->lockRect(nullptr, 0u);
    if (!dstRegion.data) {
      if (firstError == dxmt9::core::D3D_OK) firstError = dxmt9::core::D3DERR_DEVICELOST;
      continue;
    }
    const std::uint32_t rowBytes = dxmt9::core::formatRowPitch(desc.format, desc.width);
    const std::uint32_t rowCount = dxmt9::core::formatRowCount(desc.format, desc.height);
    bool copyOk = false;
    if (rowBytes != 0u && rowCount != 0u && pixels.pitch >= rowBytes &&
        dstRegion.pitch >= rowBytes &&
        pixels.bytes.size() >= static_cast<std::size_t>(pixels.pitch) * rowCount) {
      for (std::uint32_t y = 0u; y < rowCount; ++y) {
        std::memcpy(static_cast<std::uint8_t*>(dstRegion.data) +
                        static_cast<std::size_t>(y) * static_cast<std::size_t>(dstRegion.pitch),
                    pixels.bytes.data() + static_cast<std::size_t>(y) * pixels.pitch, rowBytes);
      }
      copyOk = true;
    } else if (firstError == dxmt9::core::D3D_OK) {
      firstError = dxmt9::core::D3DERR_DEVICELOST;
    }
    dst->unlockRect();
    if (copyOk && entry.ownerTextureHandle) {
      upper.addTextureDirtyBox(entry.ownerTextureHandle, entry.ownerSlice, entry.ownerMip, false,
                               0u, 0u, 0u, 0u, 0u, 0u);
    }
  }
  std::uint64_t drained = d->lastDrainedReadbackSeqId.load(std::memory_order_acquire);
  while (readbackSeq > drained &&
         !d->lastDrainedReadbackSeqId.compare_exchange_weak(
             drained, readbackSeq, std::memory_order_acq_rel, std::memory_order_acquire)) {
  }
  return firstError;
}

}  // namespace

extern "C" int32_t dxmt9c_device_commit_chunk(D9CDevice* d, const D9CCommandChunk* chunk) {
  if (!d || !chunk) return dxmt9::core::D3DERR_INVALIDCALL;
  dxmt9::d3d9::promoteRenderThreadQosOnce();
  logCommitChunkEntry(d, chunk->recordCount, chunk->handleCount);
  const auto ingestHr = dxmt9::d3d9::waitForSharedCommandRingIngested(d);
  if (ingestHr != dxmt9::core::D3D_OK) return ingestHr;
  if (d->hasDirtyManagedPatches.load(std::memory_order_acquire)) {
    dxmt9::d3d9::flushDirtyManagedBufferPatches(d);
  }
  if (d->hasDrawTimeUploadBuffers.load(std::memory_order_acquire)) {
    dxmt9::d3d9::flushDrawTimeUploadBuffers(d);
  }
  const auto upper = d->dev().upperDevice();
  if (!upper || !upper->directEncodeQueue()) return dxmt9::core::D3DERR_DEVICELOST;
  std::uint64_t presentOrdinal = 0;
  const auto hr =
      dxmt9::d3d9::commitDirectWireChunk(d, *chunk, upper->queue().directWireSlabPool(),
                                         *upper->directEncodeQueue(), true, &presentOrdinal);
  if (hr == dxmt9::core::D3D_OK) {
    const auto rbHr = waitAndMaterializePendingReadbacks(d, *upper);
    if (rbHr != dxmt9::core::D3D_OK) return rbHr;
  }
  if (hr == dxmt9::core::D3D_OK && presentOrdinal != 0) {
    const auto& pp = d->dev().presentParameters();
    upper->waitPresentOrdinalBoundary(
        presentOrdinal, pp.backBufferCount,
        pp.presentationInterval != dxmt9::core::PresentInterval::Immediate);
  }
  return hr;
}

extern "C" int32_t dxmt9c_device_ring_doorbell(D9CDevice* d, uint32_t mode) {
  if (!d) return dxmt9::core::D3DERR_INVALIDCALL;
  dxmt9::d3d9::promoteRenderThreadQosOnce();
  if (d->hasDrawTimeUploadBuffers.load(std::memory_order_acquire)) {
    if (!dxmt9::d3d9::flushDrawTimeUploadBuffers(d)) {
      return dxmt9::core::D3DERR_DEVICELOST;
    }
  }
  const auto& upper = d->dev().upperDevice();
  if (!upper || !upper->directEncodeQueue()) return dxmt9::core::D3DERR_DEVICELOST;
  std::uint64_t presentOrdinal = 0;
  const auto hr = dxmt9::d3d9::ringDirectWireSharedCommandDoorbell(
      d, mode, *upper->directEncodeQueue(), &presentOrdinal);
  if (hr == dxmt9::core::D3D_OK && mode == D9C_SHARED_COMMAND_RING_DOORBELL_SYNC) {
    if (d->hasDirtyManagedPatches.load(std::memory_order_acquire)) {
      const std::uint64_t maxSeq =
          (d->sharedCommandRing && d->sharedCommandRing->header)
              ? __atomic_load_n(&d->sharedCommandRing->header->consumerSeq, __ATOMIC_ACQUIRE)
              : std::numeric_limits<std::uint64_t>::max();
      if (!dxmt9::d3d9::flushDirtyManagedBufferPatches(d, /*waitIfFull=*/true, nullptr, nullptr,
                                                       maxSeq)) {
        return dxmt9::core::D3DERR_DEVICELOST;
      }
    }
    const auto rbHr = waitAndMaterializePendingReadbacks(d, *upper);
    if (rbHr != dxmt9::core::D3D_OK) return rbHr;
  }
  if (hr == dxmt9::core::D3D_OK && presentOrdinal != 0) {
    const auto& pp = d->dev().presentParameters();
    upper->waitPresentOrdinalBoundary(
        presentOrdinal, pp.backBufferCount,
        pp.presentationInterval != dxmt9::core::PresentInterval::Immediate);
  }
  return hr;
}
