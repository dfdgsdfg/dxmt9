#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "resources/pool/dxmt9_resource_pool.hpp"
#include "resources/pool/dxmt9_resource_pool_internal.hpp"

#include "dxmt9/assert.hpp"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "perf/dxmt9_queue.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "resources/policy/dxmt9_texture_upload_outcome.hpp"
#include "config/config.hpp"
#include "util_dynamic_symbol.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <new>
#include <optional>
#include <span>
#include <sstream>
#include <vector>

#if defined(__APPLE__)
#include <mach/kern_return.h>
#include <mach/mach_init.h>
#include <mach/mach_vm.h>
#include <mach/vm_statistics.h>
#endif

namespace dxmt9::resources {

using detail::shouldLabelMetalResource;

core::BufferHandle Pool::createBuffer(metal_base::MtlDeviceRef device,
                                      const core::BufferDesc& desc) {
  BufferRecord record;
  record.desc = desc;
  // R-BACK-5.8 — DEFAULT + UsageDynamic can use the per-handle rename
  // ring. Tag at create time so the unsafe rename experiment can branch
  // without re-checking pool/usage on every DISCARD lock. Heap-backed
  // allocation is mutually exclusive with the rename ring (heap
  // classifyBuffer rejects UsageDynamic per R-BACK-14.2), so the
  // create-time allocation always lands in the ring's first slot.
  const auto poolOrd = static_cast<std::uint32_t>(desc.pool);
  record.isDynamicRename = pipeline::generated::coreBufferIsDynamicRename(poolOrd, desc.usage);
  // R-BACK-5.11 — MANAGED locks write the CPU-authoritative Buffer shadow and
  // never wait for an in-flight Metal allocation. Writable unlock rotates the
  // Shared backing before copying the full shadow.
  record.isManagedVersioned = pipeline::generated::coreBufferIsManagedVersioned(poolOrd);
  DXMT9_ASSERT(record.hasVersionedBacking() ==
               pipeline::generated::coreBufferHasVersionedBacking(poolOrd, desc.usage));
  if (desc.pool != core::Pool::SystemMem && desc.pool != core::Pool::Scratch) {
    constexpr u64 kUmaRemapPageBytes = 16384u;
    const metal_base::ResourceOptions bufferOptions =
        metal_base::ResourceOptions::StorageModeShared |
        metal_base::ResourceOptions::HazardTrackingModeUntracked;
    u64 allocatedLength = desc.size;
    {
      if (const auto family = heapManager_.classifyBuffer(desc.size, desc.pool, desc.usage)) {
        metal_base::MtlHeapRef heap{};
        void* heapContents = nullptr;
        auto heapBuf =
            heapManager_.allocBuffer(*family, desc.size, bufferOptions, heap, &heapContents);
        if (heapBuf) {
          record.buffer = std::move(heapBuf);
          record.isHeapBacked = true;
          record.heap = heap;
          record.contents = heapContents;
          allocatedLength = desc.size;
          perf::countMetalBuffer(static_cast<std::size_t>(allocatedLength));
        } else {
          perf::countHeapDirectFallback();
        }
      }
    }
    if (!record.buffer) {
      const bool wantsPageAlignedUma =
          (record.isManagedVersioned && desc.size > 0u) ||
          (record.isDynamicRename && desc.size >= 256u && desc.size <= 4u * 1024u * 1024u);
      allocatedLength = wantsPageAlignedUma
                            ? ((desc.size + kUmaRemapPageBytes - 1u) & ~(kUmaRemapPageBytes - 1u))
                            : desc.size;
      record.buffer = metal_direct::newBufferDirect(
          device, allocatedLength,
          static_cast<MTLResourceOptions>(std::to_underlying(bufferOptions)), &record.contents);
      if (record.buffer) {
        perf::countMetalBuffer(static_cast<std::size_t>(allocatedLength));
      }
    }
    if (record.buffer) {
      record.gpuAddress =
          metal_direct::bufferGpuAddress(metal_base::MtlBufferRef{record.buffer.handle});
    }
    if (record.hasVersionedBacking()) {
      BufferRenameRingEntry entry;
      entry.buffer = record.buffer;
      entry.contents = record.contents;
      entry.gpuAddress = record.gpuAddress;
      entry.allocatedBytes = allocatedLength;
      entry.isHeapBacked = record.isHeapBacked;
      entry.heap = record.heap;
      entry.lastUsedSeqId = 0;
      record.renameRing.push_back(std::move(entry));
      record.renameActiveIndex = 0;
    }
  }
  if (record.contents == nullptr) {
    record.shadow.resize(static_cast<std::size_t>(desc.size));
  }
  const bool allocatedOnHeap = record.isHeapBacked;
  const obj_handle_t allocatedHeapHandle = record.heap.handle;
  const auto handle = bufferArena_.insert(std::move(record));
  if (!handle) {
    if (allocatedOnHeap && allocatedHeapHandle != 0u) {
      heapManager_.releaseHeapMember(allocatedHeapHandle, 0);
    }
    return handle;
  }
  if (auto* stored = bufferArena_.find(handle.value); stored && stored->buffer) {
    if (shouldLabelMetalResource()) {
      @autoreleasepool {
        [metal_direct::mtlBuffer(metal_base::MtlBufferRef{stored->buffer.handle})
            setLabel:[NSString stringWithFormat:@"pool_buf_h0x%llx_len%llu",
                                                static_cast<unsigned long long>(handle.value),
                                                static_cast<unsigned long long>(desc.size)]];
      }
    }
    // HeapManager::allocBuffer already incremented liveMembers atomically under
    // HeapManager::mutex_; non-heap allocations register directly in residencySet_.
    if (!stored->isHeapBacked && residencySet_) {
      residencySet_->addAllocation(stored->buffer.handle);
    }
  }
  return handle;
}

bool Pool::exportSharedBuffer(core::BufferHandle handle, SharedBufferBacking& out) const {
  return bufferArena_.inspect(handle.value, [&](const BufferRecord& record) {
    out.buffer = record.buffer;
    out.contents = record.contents;
  });
}

core::BufferHandle Pool::importSharedBuffer(const core::BufferDesc& desc,
                                            const SharedBufferBacking& backing) {
  if (!backing.buffer) {
    return {};
  }
  BufferRecord record;
  record.desc = desc;
  record.buffer = backing.buffer;
  record.contents = backing.contents;
  record.gpuAddress =
      metal_direct::bufferGpuAddress(metal_base::MtlBufferRef{record.buffer.handle});
  if (record.contents == nullptr) {
    record.shadow.resize(static_cast<std::size_t>(desc.size));
  }
  const auto poolOrd = static_cast<std::uint32_t>(desc.pool);
  record.isDynamicRename = pipeline::generated::coreBufferIsDynamicRename(poolOrd, desc.usage);
  record.isManagedVersioned = pipeline::generated::coreBufferIsManagedVersioned(poolOrd);
  DXMT9_ASSERT(record.hasVersionedBacking() ==
               pipeline::generated::coreBufferHasVersionedBacking(poolOrd, desc.usage));
  if (record.hasVersionedBacking()) {
    BufferRenameRingEntry entry;
    entry.buffer = record.buffer;
    entry.contents = record.contents;
    entry.gpuAddress = record.gpuAddress;
    entry.allocatedBytes =
        static_cast<std::uint64_t>([metal_direct::mtlBuffer(record.buffer) length]);
    record.renameRing.push_back(std::move(entry));
  }
  const auto handle = bufferArena_.insert(std::move(record));
  if (auto* stored = bufferArena_.find(handle.value); stored && stored->buffer) {
    @autoreleasepool {
      [metal_direct::mtlBuffer(stored->buffer)
          setLabel:[NSString stringWithFormat:@"pool_shared_buf_h0x%llx_len%llu",
                                              static_cast<unsigned long long>(handle.value),
                                              static_cast<unsigned long long>(desc.size)]];
    }
    if (residencySet_) {
      residencySet_->addAllocation(stored->buffer.handle);
    }
  }
  return handle;
}

namespace {

// TLA+: ProducerMarkReclaim!StampMark(r) — this is the single reducer used by
// scalar and bounded snapshot marking. A captured backing always raises the
// logical record watermark, even when its concrete ring entry has already
// rotated away; that logical stamp is what keeps the record resident. A
// logical/current stamp additionally raises the backing that is active at the
// instant the arena lock reaches the record.
void applyBufferUseStamp(BufferRecord& rec, const BufferUseStamp& stamp, u64 seqId) {
  [[maybe_unused]] const u64 logicalAfter = rec.lastUsedSeqId.stampUpper(seqId);
  if (!rec.hasVersionedBacking()) {
    return;
  }

  if (stamp.backing == 0) {
    if (rec.renameActiveIndex < rec.renameRing.size()) {
      auto& active = rec.renameRing[rec.renameActiveIndex];
      [[maybe_unused]] const u64 activeAfter = active.lastUsedSeqId.stampUpper(seqId);
      // TLA+: BufferBackingVersioning.LogicalWatermarkCoversEveryBacking.
      DXMT9_ASSERT(activeAfter <= logicalAfter || activeAfter <= rec.lastUsedSeqId.load());
    }
    return;
  }

  for (auto& entry : rec.renameRing) {
    if (entry.buffer && entry.buffer.handle == stamp.backing &&
        entry.subOffset == stamp.subOffset) {
      [[maybe_unused]] const u64 entryAfter = entry.lastUsedSeqId.stampUpper(seqId);
      // TLA+: BufferBackingVersioning.LogicalWatermarkCoversEveryBacking.
      DXMT9_ASSERT(entryAfter <= logicalAfter || entryAfter <= rec.lastUsedSeqId.load());
      return;
    }
  }
  // A missing captured backing is intentionally a logical-only mark. The
  // caller's snapshot validation owns the validity proof; this branch keeps
  // stale/rotated snapshots from suppressing the record lifetime stamp.
}

}  // namespace

// TLA+: ProducerMarkReclaim!StampMark(r) — every mark* entry point below
// raises the atomic record watermark monotonically under a shared arena lock
// (zero exclusive contention against concurrent ingress binding capture).
void Pool::markBufferUse(core::Handle handle, u64 seqId) {
  if (!handle) return;
  bufferArena_.updateMetadataShared(handle.value, [seqId](BufferRecord& rec) {
    applyBufferUseStamp(rec, BufferUseStamp{}, seqId);
  });
}

void Pool::markBufferSnapshotUse(core::Handle handle,
                                 const core::DrawBufferBindingSnapshot& snapshot, u64 seqId) {
  if (!handle || !snapshot.valid()) return;
  const BufferUseStamp stamp{
      .handle = handle,
      .backing = snapshot.metalHandle,
      .subOffset = snapshot.baseOffset,
  };
  bufferArena_.updateMetadataShared(
      handle.value, [seqId, stamp](BufferRecord& rec) { applyBufferUseStamp(rec, stamp, seqId); });
}

void Pool::markBufferSnapshotUsesBatch(const BufferUseStampBatch& stamps, u64 seqId) {
  if (stamps.empty()) {
    return;
  }
  bufferArena_.updateManyMetadataShared(
      stamps.span(), [](const BufferUseStamp& stamp) { return stamp.handle.value; },
      [seqId](BufferRecord& rec, const BufferUseStamp& stamp) {
        applyBufferUseStamp(rec, stamp, seqId);
      });
}

core::ChunkBufferBindingSnapshot Pool::captureChunkBufferBinding(core::Handle handle,
                                                                 u64 replayToken) const noexcept {
  core::ChunkBufferBindingSnapshot capture{.buffer = handle};
  if (!handle) return capture;
  bufferArena_.inspect(handle.value, [&capture, replayToken](const BufferRecord& rec) {
    if (replayToken != 0u) {
      rec.lastReplaySeq.stampUpper(replayToken);
    }
    capture.requiresCapturedBacking = rec.hasVersionedBacking();
    if (!capture.requiresCapturedBacking || !rec.buffer) {
      return;
    }
    capture.snapshot.metalHandle = rec.buffer.handle;
    capture.snapshot.contentsAddress =
        static_cast<u64>(reinterpret_cast<std::uintptr_t>(rec.contents));
    capture.snapshot.gpuAddress = rec.gpuAddress;
    capture.snapshot.baseOffset = rec.bufferSubOffset;
    capture.snapshot.byteSize = rec.desc.size;
    capture.snapshot.contentRevision = rec.contentRevision;
    if (replayToken != 0u && rec.renameActiveIndex < rec.renameRing.size()) {
      rec.renameRing[rec.renameActiveIndex].lastReplaySeq.stampUpper(replayToken);
    }
  });
  return capture;
}

core::ChunkBufferBindingCaptureResult Pool::captureChunkBufferBindings(
    std::span<const core::ChunkHandleEntry> entries,
    std::vector<core::ChunkBufferBindingSnapshot>& snapshots, u64 replayToken) const {
  if (entries.empty()) {
    return core::ChunkBufferBindingCaptureResult::Complete;
  }
  bool missingRequired = false;
  bufferArena_.inspectMany(
      entries, [](const core::ChunkHandleEntry& entry) { return entry.handle.value; },
      [&](const BufferRecord* rec, const core::ChunkHandleEntry& entry, std::size_t) {
        if (entry.kind != core::ChunkHandleKind::Buffer) {
          return true;
        }
        core::ChunkBufferBindingSnapshot capture{.buffer = entry.handle};
        if (rec) {
          if (replayToken != 0u) {
            rec->lastReplaySeq.stampUpper(replayToken);
          }
          capture.requiresCapturedBacking = rec->hasVersionedBacking();
          if (capture.requiresCapturedBacking && rec->buffer) {
            capture.snapshot.metalHandle = rec->buffer.handle;
            capture.snapshot.contentsAddress =
                static_cast<u64>(reinterpret_cast<std::uintptr_t>(rec->contents));
            capture.snapshot.gpuAddress = rec->gpuAddress;
            capture.snapshot.baseOffset = rec->bufferSubOffset;
            capture.snapshot.byteSize = rec->desc.size;
            capture.snapshot.contentRevision = rec->contentRevision;
            if (replayToken != 0u && rec->renameActiveIndex < rec->renameRing.size()) {
              rec->renameRing[rec->renameActiveIndex].lastReplaySeq.stampUpper(replayToken);
            }
          }
        }
        missingRequired |= capture.requiresCapturedBacking && !capture.snapshot.valid();
        snapshots.push_back(std::move(capture));
        return true;
      },
      []() { return true; });
  return missingRequired ? core::ChunkBufferBindingCaptureResult::MissingRequired
                         : core::ChunkBufferBindingCaptureResult::Complete;
}

void Pool::markBufferUsesBatch(std::span<const core::Handle> handles, u64 seqId) {
  bufferArena_.updateManyMetadataShared(handles, [seqId](BufferRecord& rec) {
    [[maybe_unused]] const u64 logicalAfter = rec.lastUsedSeqId.stampUpper(seqId);
    if (rec.hasVersionedBacking() && rec.renameActiveIndex < rec.renameRing.size()) {
      auto& active = rec.renameRing[rec.renameActiveIndex];
      [[maybe_unused]] const u64 activeAfter = active.lastUsedSeqId.stampUpper(seqId);
      DXMT9_ASSERT(activeAfter <= logicalAfter || activeAfter <= rec.lastUsedSeqId.load());
    }
  });
}

u64 Pool::mapWaitSeqId(core::BufferHandle handle, u32 flags) const noexcept {
  if ((flags & core::UsageNoOverwrite) != 0) {
    return 0;
  }
  const bool discard = (flags & core::UsageDiscard) != 0;
  u64 waitSeqId = 0;
  bufferArena_.inspect(handle.value, [discard, &waitSeqId](const BufferRecord& record) {
    // R-BACK-5.11 — the core Buffer's CPU shadow is authoritative for every
    // MANAGED lock. Read-only locks only inspect it; writable locks publish it
    // into an idle/fresh backing at unlock, so neither needs a GPU wait here.
    if (record.isManagedVersioned) {
      return;
    }
    // Draw submissions snapshot the concrete Metal backing for dynamic
    // buffers, so DISCARD can rotate away from in-flight storage instead of
    // waiting for the logical BufferHandle to drain.
    if (discard && record.isDynamicRename) {
      return;
    }
    waitSeqId = record.lastUsedSeqId;
  });
  return waitSeqId;
}

// R-BACK-5.8 / 5.11 — select an idle Shared backing or append a fresh
// allocation instead of blocking on prior GPU completion. The logical
// record's lastUsedSeqId is an aggregate destruction watermark and must remain
// monotonic; each ring entry owns the concrete backing reuse watermark.
namespace {
std::optional<BufferBackingSelection> rotateBufferBacking(metal_base::MtlDeviceRef device,
                                                          BufferRecord& record, u64 completedSeqId,
                                                          u64 replayCompletedWaterline,
                                                          ResidencySetTracker* residencySet,
                                                          HeapManager* heapManager) {
  DXMT9_ASSERT(record.hasVersionedBacking());
  DXMT9_ASSERT(record.renameActiveIndex < record.renameRing.size());
  constexpr std::size_t kStackSlots = 32u;
  std::array<RenameSlotMeta, kStackSlots> stackMeta{};
  std::vector<RenameSlotMeta> heapMeta;
  const std::size_t ringSize = record.renameRing.size();
  std::span<RenameSlotMeta> metaSpan;
  if (ringSize <= kStackSlots) {
    metaSpan = std::span<RenameSlotMeta>(stackMeta.data(), ringSize);
  } else {
    try {
      heapMeta.resize(ringSize);
    } catch (const std::bad_alloc&) {
      return std::nullopt;
    }
    metaSpan = heapMeta;
  }
  for (std::size_t i = 0; i < ringSize; ++i) {
    metaSpan[i] = RenameSlotMeta{
        .lastUsedSeqId = record.renameRing[i].lastUsedSeqId,
        .replayResident = record.renameRing[i].replayResident(replayCompletedWaterline) ||
                          (i < record.directRingSlabCount),
    };
  }
  const auto choice = selectDiscardRenameSlot(
      metaSpan, static_cast<std::uint32_t>(record.renameActiveIndex), completedSeqId);
  if (choice.selection == BufferBackingSelection::ActiveIdle) {
    return BufferBackingSelection::ActiveIdle;
  }
  if (choice.selection == BufferBackingSelection::ReusedIdle) {
    DXMT9_ASSERT(record.renameRing[choice.slotIndex].lastUsedSeqId <= completedSeqId);
    record.renameActiveIndex = choice.slotIndex;
    auto& entry = record.renameRing[choice.slotIndex];
    record.buffer = entry.buffer;
    record.contents = entry.contents;
    record.gpuAddress = entry.gpuAddress;
    record.bufferSubOffset = entry.subOffset;
    record.isHeapBacked = entry.isHeapBacked;
    record.heap = entry.heap;
    return BufferBackingSelection::ReusedIdle;
  }
  // No idle entry anywhere — fresh-allocate per R-BACK-5.8. Do NOT
  // block on GPU completion; the spec explicitly requires growth over
  // wait.
  // Reserve before acquiring a heap membership or adding residency. A failed
  // overflow allocation must leave the previous backing and revision intact.
  if (ringSize == record.renameRing.capacity()) {
    try {
      record.renameRing.reserve(ringSize * 2u);
    } catch (const std::bad_alloc&) {
      return std::nullopt;
    }
  }
  BufferRenameRingEntry entry;
  const metal_base::ResourceOptions bufferOptions =
      metal_base::ResourceOptions::StorageModeShared |
      metal_base::ResourceOptions::HazardTrackingModeUntracked;
  if (heapManager) {
    if (const auto family =
            heapManager->classifyBuffer(record.desc.size, record.desc.pool, record.desc.usage)) {
      metal_base::MtlHeapRef heap{};
      void* heapContents = nullptr;
      auto heapBuf =
          heapManager->allocBuffer(*family, record.desc.size, bufferOptions, heap, &heapContents);
      if (heapBuf) {
        entry.buffer = std::move(heapBuf);
        entry.contents = heapContents;
        entry.allocatedBytes = record.desc.size;
        entry.isHeapBacked = true;
        entry.heap = heap;
      } else {
        perf::countHeapDirectFallback();
      }
    }
  }
  if (!entry.buffer) {
    constexpr u64 kUmaRemapPageBytes = 16384u;
    const bool wantsPageAlignedUma = record.isManagedVersioned && record.desc.size > 0u;
    const u64 allocLen =
        wantsPageAlignedUma
            ? ((record.desc.size + kUmaRemapPageBytes - 1u) & ~(kUmaRemapPageBytes - 1u))
            : record.desc.size;
    entry.buffer = metal_direct::newBufferDirect(
        device, allocLen, static_cast<MTLResourceOptions>(std::to_underlying(bufferOptions)),
        &entry.contents);
    entry.allocatedBytes = allocLen;
  }
  if (!entry.buffer || !entry.contents) {
    if (entry.isHeapBacked) {
      heapManager->releaseHeapMember(entry.heap.handle, 0u);
    }
    return std::nullopt;
  }
  entry.subOffset = 0u;
  entry.lastUsedSeqId = 0;
  entry.gpuAddress = metal_direct::bufferGpuAddress(metal_base::MtlBufferRef{entry.buffer.handle});
  perf::countMetalBuffer(static_cast<std::size_t>(entry.allocatedBytes));
  if (!entry.isHeapBacked && residencySet) {
    residencySet->addAllocation(entry.buffer.handle);
  }
  record.renameRing.push_back(std::move(entry));
  record.renameActiveIndex = static_cast<u32>(record.renameRing.size() - 1);
  auto& active = record.renameRing.back();
  record.buffer = active.buffer;
  record.contents = active.contents;
  record.gpuAddress = active.gpuAddress;
  record.bufferSubOffset = 0u;
  record.isHeapBacked = active.isHeapBacked;
  record.heap = active.heap;
  return BufferBackingSelection::Fresh;
}
}  // namespace

bool Pool::acquireDirectManagedUmaLock(
    metal_base::MtlDeviceRef device, u64 handleValue, u64 offset, u64 size, bool readOnly,
    u64 completedSeqId, DirectManagedUmaLockResult& out, bool forceBusy,
    std::span<const std::shared_ptr<const ManagedPendingPatchPayload>> extraPendingPayloads) {
  out = {};
  if (readOnly) {
    bufferArena_.inspect(handleValue, [&](const BufferRecord& record) {
      if (!record.isManagedVersioned || record.renameRing.empty() ||
          record.renameActiveIndex >= record.renameRing.size() || !record.contents ||
          !record.buffer || offset > record.desc.size || size > record.desc.size - offset) {
        return;
      }
      u32 liveCount = 0u;
      u64 liveBytes = 0u;
      bool overlaps = false;
      appendUniqueOrderedManagedPayloads(record.pendingPatchOverlay, extraPendingPayloads, offset,
                                         size, liveCount, liveBytes, overlaps, nullptr);
      if (liveCount > 0u &&
          planManagedUmaLockAction(record.desc.size, size, /*readOnly=*/true,
                                   /*activeBusy=*/false, liveCount, liveBytes,
                                   overlaps) == ManagedUmaLockAction::DrainAndRetry) {
        out.needsPendingPatchDrain = true;
        return;
      }
      const auto& active = record.renameRing[record.renameActiveIndex];
      out.ok = true;
      out.contents = active.contents;
      out.metalHandle = active.buffer ? active.buffer.handle : 0u;
      out.allocatedBytes = active.allocatedBytes ? active.allocatedBytes : record.desc.size;
      out.contentRevision = record.contentRevision;
      out.rotated = false;
    });
    return out.ok;
  }
  bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (!record.isManagedVersioned || record.renameRing.empty() ||
        record.renameActiveIndex >= record.renameRing.size() || !record.contents ||
        !record.buffer || offset > record.desc.size || size > record.desc.size - offset) {
      return;
    }
    record.pendingPatchOverlay.pruneCompleted();
    u32 liveCount = 0u;
    u64 liveBytes = 0u;
    bool overlaps = false;
    appendUniqueOrderedManagedPayloads(record.pendingPatchOverlay, extraPendingPayloads, offset,
                                       size, liveCount, liveBytes, overlaps, nullptr);
    const u32 prevIdx = record.renameActiveIndex;
    const auto& curActive = record.renameRing[prevIdx];
    const u64 replayCompleted = replayWaterline_.completedWaterline();
    const bool activeBusy = !convert::generated::isResourceRetired(
        curActive.lastUsedSeqId, completedSeqId, curActive.replayResident(replayCompleted));
    const bool effectiveBusy = activeBusy || forceBusy;
    const auto action = planManagedUmaLockAction(record.desc.size, size, /*readOnly=*/false,
                                                 effectiveBusy, liveCount, liveBytes, overlaps);
    if (action == ManagedUmaLockAction::DrainAndRetry) {
      out.needsPendingPatchDrain = true;
      return;
    }
    if (action == ManagedUmaLockAction::PartialPatch) {
      if (curActive.contents != nullptr && curActive.buffer) {
        if (liveCount > 0u) {
          u32 dummyCount = 0u;
          u64 dummyBytes = 0u;
          bool dummyOv = false;
          appendUniqueOrderedManagedPayloads(record.pendingPatchOverlay, extraPendingPayloads,
                                             offset, size, dummyCount, dummyBytes, dummyOv,
                                             &out.overlappingPendingPatches);
        }
        out.ok = true;
        out.partialPatch = true;
        out.hasAnyPendingPatches = (liveCount > 0u) || forceBusy;
        out.contents = curActive.contents;
        out.metalHandle = curActive.buffer.handle;
        out.allocatedBytes = curActive.allocatedBytes ? curActive.allocatedBytes : record.desc.size;
        out.contentRevision = record.contentRevision;
        out.rotated = false;
        return;
      }
      if (liveCount > 0u || forceBusy) {
        out.needsPendingPatchDrain = true;
        return;
      }
    }
    if (forceBusy) {
      out.needsPendingPatchDrain = true;
      return;
    }
    record.pendingPatchOverlay.pruneCompleted();
    DXMT9_ASSERT(record.pendingPatchOverlay.empty());
    void* prevPtr = curActive.contents;
    const auto selection = rotateBufferBacking(device, record, completedSeqId, replayCompleted,
                                               residencySet_, &heapManager_);
    if (!selection) return;
    if (selection == BufferBackingSelection::Fresh) {
      freshAllocBytesSinceReclaim_.fetch_add(record.renameRing.back().allocatedBytes,
                                             std::memory_order_relaxed);
      if (record.directRingSlabCount == 0u && record.renameRing.size() > kRenameRingKeepMinSlots) {
        noteTrimmableRenameBuffer(handleValue);
      }
    }
    // TLA+: ZeroCopyManagedUmaAndLockSplit.NoInFlightManagedOverwrite.
    DXMT9_ASSERT(record.renameActiveIndex < record.renameRing.size());
    DXMT9_ASSERT(record.renameRing[record.renameActiveIndex].lastUsedSeqId <= completedSeqId);
    auto& active = record.renameRing[record.renameActiveIndex];
    if (!active.contents || !active.buffer) {
      return;
    }
    const bool rotated = (record.renameActiveIndex != prevIdx);
    if (rotated && prevPtr != nullptr) {
      // D3DPOOL_MANAGED never uses D3DLOCK_DISCARD; apps may read-modify-write
      // or partially overwrite bytes within [offset, offset + size). Preserve
      // the full previous backing on rotation.
      const auto totalSize = static_cast<std::size_t>(record.desc.size);
      if (totalSize != 0u) {
        std::memcpy(active.contents, prevPtr, totalSize);
      }
    }
    ++record.contentRevision;
    perf::countManagedBufferUpload(size);
    switch (*selection) {
      case BufferBackingSelection::ActiveIdle:
        perf::countManagedBufferBackingInPlace();
        break;
      case BufferBackingSelection::ReusedIdle:
        perf::countManagedBufferBackingReuse();
        break;
      case BufferBackingSelection::Fresh:
        perf::countManagedBufferBackingFresh();
        break;
    }
    out.ok = true;
    out.contents = active.contents;
    out.metalHandle = active.buffer.handle;
    out.allocatedBytes = active.allocatedBytes ? active.allocatedBytes : record.desc.size;
    out.contentRevision = record.contentRevision;
    out.rotated = rotated;
  });
  return out.ok;
}

bool Pool::prepareManagedGpuPatch(u64 handleValue,
                                  std::shared_ptr<const ManagedPendingPatchPayload> payload,
                                  metal_base::MtlBufferHandle& outBuffer, u64& outSubOffset,
                                  std::shared_ptr<std::atomic<u32>>& outPendingCounter,
                                  std::shared_ptr<std::atomic<bool>>& outCompletedFlag) {
  outBuffer = {};
  outSubOffset = 0u;
  outPendingCounter.reset();
  outCompletedFlag.reset();
  if (!payload || payload->totalSliceBytes == 0u) {
    return false;
  }
  bool ok = false;
  bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (!record.isManagedVersioned || record.renameRing.empty() ||
        record.renameActiveIndex >= record.renameRing.size() ||
        payload->maxEnd > record.desc.size) {
      return;
    }
    auto& active = record.renameRing[record.renameActiveIndex];
    if (!active.buffer) {
      return;
    }
    record.pendingPatchOverlay.pruneCompleted();
    auto completedFlag = std::make_shared<std::atomic<bool>>(false);
    record.pendingPatchOverlay.push(payload, completedFlag);
    if (!record.pendingGpuPatchCounter) {
      record.pendingGpuPatchCounter = std::make_shared<std::atomic<u32>>(0u);
    }
    record.pendingGpuPatchCounter->fetch_add(1u, std::memory_order_acq_rel);
    ++record.contentRevision;
    // Option 3: report actual uploaded slice bytes, not the sparse end offset.
    perf::countManagedBufferUpload(payload->totalSliceBytes);
    outBuffer = active.buffer;
    outSubOffset = active.subOffset;
    outPendingCounter = record.pendingGpuPatchCounter;
    outCompletedFlag = std::move(completedFlag);
    ok = true;
  });
  return ok;
}

void Pool::pruneManagedPendingPatches(u64 handleValue) noexcept {
  bufferArena_.update(handleValue,
                      [](BufferRecord& record) { record.pendingPatchOverlay.pruneCompleted(); });
}

void Pool::rollbackManagedGpuPatch(ManagedGpuPatchRollbackKey, u64 handleValue,
                                   const ManagedPendingPatchPayload* payloadPtr) noexcept {
  if (!payloadPtr) return;
  bufferArena_.update(handleValue, [payloadPtr](BufferRecord& record) {
    record.pendingPatchOverlay.rollback(payloadPtr);
  });
}

bool Pool::applyManagedBufferPatchCpu(u64 handleValue, std::span<const ManagedPatchSlice> slices,
                                      std::span<const std::uint8_t> bytes) {
  if (slices.empty() || bytes.empty()) {
    return false;
  }
  bool applied = false;
  bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (record.desc.size == 0u) return;
    void* activeContents = record.contents;
    if (record.isManagedVersioned && !record.renameRing.empty() &&
        record.renameActiveIndex < record.renameRing.size() &&
        record.renameRing[record.renameActiveIndex].contents != nullptr) {
      activeContents = record.renameRing[record.renameActiveIndex].contents;
    }
    std::uint8_t* dst = static_cast<std::uint8_t*>(activeContents);
    if (!dst) {
      if (record.shadow.size() != static_cast<std::size_t>(record.desc.size)) {
        record.shadow.resize(static_cast<std::size_t>(record.desc.size));
      }
      dst = record.shadow.data();
    }
    if (!dst) return;
    for (const auto& sl : slices) {
      if (sl.size == 0u || sl.srcOffset > bytes.size() || sl.size > bytes.size() - sl.srcOffset ||
          sl.dstOffset > record.desc.size || sl.size > record.desc.size - sl.dstOffset) {
        continue;
      }
      std::memcpy(dst + sl.dstOffset, bytes.data() + sl.srcOffset, sl.size);
      applied = true;
    }
    if (applied) {
      ++record.contentRevision;
    }
  });
  return applied;
}

bool Pool::uploadBufferData(metal_base::MtlDeviceRef device, u64 handleValue,
                            const std::uint8_t* bytes, std::size_t byteCount, u64 completedSeqId) {
  // R-BACK-43.4/43.5 — arena-protected rename ring + capture read-set. This
  // is the D3D9 writable-Unlock upload path; it rotates the ring shape via
  // rotateBufferBacking and bumps contentRevision under the buffer arena's
  // unique lock, while commit-time capture uses its shared lock.
  bool accepted = false;
  const bool found = bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (record.isManagedVersioned && !record.renameRing.empty()) {
      const auto selection =
          rotateBufferBacking(device, record, completedSeqId, replayWaterline_.completedWaterline(),
                              residencySet_, &heapManager_);
      if (!selection) return;
      if (selection == BufferBackingSelection::Fresh) {
        freshAllocBytesSinceReclaim_.fetch_add(record.renameRing.back().allocatedBytes,
                                               std::memory_order_relaxed);
        if (record.directRingSlabCount == 0u &&
            record.renameRing.size() > kRenameRingKeepMinSlots) {
          noteTrimmableRenameBuffer(handleValue);
        }
      }
      // TLA+: BufferBackingVersioning.NoUploadOverwriteInFlight.
      DXMT9_ASSERT(record.renameActiveIndex < record.renameRing.size());
      DXMT9_ASSERT(record.renameRing[record.renameActiveIndex].lastUsedSeqId <= completedSeqId);
      perf::countManagedBufferUpload(static_cast<u64>(byteCount));
      switch (*selection) {
        case BufferBackingSelection::ActiveIdle:
          perf::countManagedBufferBackingInPlace();
          break;
        case BufferBackingSelection::ReusedIdle:
          perf::countManagedBufferBackingReuse();
          break;
        case BufferBackingSelection::Fresh:
          perf::countManagedBufferBackingFresh();
          break;
      }
    }

    accepted = true;
    ++record.contentRevision;
    const std::size_t copySize = std::min(byteCount, static_cast<std::size_t>(record.desc.size));
    if (record.contents == nullptr) {
      if (record.shadow.size() != static_cast<std::size_t>(record.desc.size)) {
        record.shadow.resize(static_cast<std::size_t>(record.desc.size));
      }
      if (copySize != 0) {
        std::memcpy(record.shadow.data(), bytes, copySize);
      }
      return;
    }
    if (copySize == 0) {
      return;
    }
    std::memcpy(record.contents, bytes, copySize);
  });
  return found && accepted;
}

bool Pool::readActiveBufferContents(u64 handleValue, std::span<std::uint8_t> dst) const noexcept {
  bool copied = false;
  bufferArena_.inspect(handleValue, [&](const BufferRecord& record) {
    const std::size_t copySize = std::min(dst.size(), static_cast<std::size_t>(record.desc.size));
    if (copySize == 0u) {
      copied = true;
      return;
    }
    const void* activeContents = record.contents;
    if (record.isManagedVersioned && !record.renameRing.empty() &&
        record.renameActiveIndex < record.renameRing.size() &&
        record.renameRing[record.renameActiveIndex].contents != nullptr) {
      activeContents = record.renameRing[record.renameActiveIndex].contents;
    }
    if (activeContents != nullptr) {
      std::memcpy(dst.data(), activeContents, copySize);
      copied = true;
    } else if (record.shadow.size() >= copySize) {
      std::memcpy(dst.data(), record.shadow.data(), copySize);
      copied = true;
    }
  });
  return copied;
}

bool Pool::bufferHasVersionedBacking(u64 handleValue) const noexcept {
  bool versioned = false;
  bufferArena_.inspect(handleValue, [&versioned](const BufferRecord& record) {
    versioned = record.hasVersionedBacking();
  });
  return versioned;
}

bool Pool::uploadBufferDataRange(metal_base::MtlDeviceRef device, u64 handleValue, u64 offset,
                                 const std::uint8_t* bytes, std::size_t byteCount,
                                 u64 completedSeqId) {
  (void)device;
  (void)completedSeqId;
  // R-BACK-43.4/43.5 — in-place NOOVERWRITE / range upload into a UMA Shared
  // `contents` buffer neither rotates `record.buffer` nor resizes `shadow`, so
  // try a shared lock first (zero exclusive contention, zero epoch bump) and
  // fall back to exclusive `updateMetadata` only for shadow-backed buffers.
  bool accepted = false;
  bool needsShadowExclusive = false;
  const bool foundShared =
      bufferArena_.updateMetadataShared(handleValue, [&](BufferRecord& record) {
        if (record.desc.pool != core::Pool::Default ||
            (record.desc.usage & core::UsageDynamic) == 0u ||
            record.desc.size > std::numeric_limits<std::size_t>::max() ||
            offset > record.desc.size ||
            byteCount > static_cast<std::size_t>(record.desc.size - offset) ||
            (byteCount != 0u && bytes == nullptr)) {
          return;
        }
        if (!record.contents) {
          needsShadowExclusive = true;
          return;
        }
        accepted = true;
        ++record.contentRevision;
        if (byteCount != 0u) {
          auto* contents = static_cast<std::uint8_t*>(record.contents);
          std::memcpy(contents + static_cast<std::size_t>(offset), bytes, byteCount);
        }
      });
  if (!needsShadowExclusive) {
    return foundShared && accepted;
  }
  const bool found = bufferArena_.updateMetadata(handleValue, [&](BufferRecord& record) {
    if (record.desc.pool != core::Pool::Default || (record.desc.usage & core::UsageDynamic) == 0u ||
        record.desc.size > std::numeric_limits<std::size_t>::max() || offset > record.desc.size ||
        byteCount > static_cast<std::size_t>(record.desc.size - offset) ||
        (byteCount != 0u && bytes == nullptr)) {
      return;
    }
    accepted = true;
    const auto rangeOffset = static_cast<std::size_t>(offset);
    ++record.contentRevision;
    const bool skipShadowMirror = record.contents != nullptr;
    if (!skipShadowMirror && record.shadow.size() != static_cast<std::size_t>(record.desc.size)) {
      record.shadow.resize(static_cast<std::size_t>(record.desc.size));
    }
    if (byteCount == 0u) {
      return;
    }
    if (!skipShadowMirror) {
      std::memcpy(record.shadow.data() + rangeOffset, bytes, byteCount);
    }
    if (record.contents) {
      auto* contents = static_cast<std::uint8_t*>(record.contents);
      std::memcpy(contents + rangeOffset, bytes, byteCount);
    }
  });
  return found && accepted;
}

bool Pool::enableDirectDynamicBufferRing(metal_base::MtlDeviceRef device, u64 handleValue,
                                         u32 requestedSlabs, DirectRingMapper& mapper) {
  if (!device || requestedSlabs < 2u || requestedSlabs > kDirectRingMaxSlabs) return false;

  // Keep existing allocations alive while preparing aliases without the arena
  // lock. Supports upgrading warmed-up/rotated dynamic buffers (including
  // multi-slot or heap-backed rename rings); any concurrent rename, write or
  // destroy invalidates the attempt.
  const auto eligible = [](const BufferRecord& record) {
    return record.isDynamicRename && !record.destroyPending && record.desc.size > 0u &&
           record.desc.size <= kDirectRingMaxSize && record.directRingSlabCount == 0u &&
           !record.renameRing.empty() && record.renameActiveIndex < record.renameRing.size() &&
           record.buffer && record.contents;
  };
  metal_base::MtlBufferHandle original;
  core::BufferDesc desc{};
  u64 revision = 0u;
  std::size_t origRingSize = 0u;
  bool activeHeapBacked = false;
  std::array<void*, kDirectRingMaxSlabs> contents{};
  bufferArena_.inspect(handleValue, [&](const BufferRecord& record) {
    if (!eligible(record)) return;
    original = record.buffer;
    desc = record.desc;
    revision = record.contentRevision.load();
    origRingSize = record.renameRing.size();
    activeHeapBacked = record.isHeapBacked;
    contents[0] = record.contents;
  });
  if (!original) return false;

  const auto layout = computePackedDirectRingLayout(desc.size, requestedSlabs);
  constexpr auto page = kPackedDirectRingPageBytes;
  const auto aligned = (desc.size + page - 1u) & ~(page - 1u);
  const auto isAligned = [](const void* ptr) {
    return ptr && (reinterpret_cast<std::uintptr_t>(ptr) & (kPackedDirectRingPageBytes - 1u)) == 0u;
  };
  const bool reuseActiveAsSlot0 = !layout.packed && !activeHeapBacked && isAligned(contents[0]);

  // Reserve room for every existing rename entry that may remain captured or
  // GPU-busy. No vector growth or address-space allocation can fail after the
  // commit starts.
  std::vector<BufferRenameRingEntry> slots;
  try {
    slots.reserve(requestedSlabs + origRingSize);
    slots.resize(requestedSlabs);
  } catch (const std::bad_alloc&) {
    return false;
  }
  const MTLResourceOptions opts =
      static_cast<MTLResourceOptions>(convert::toResourceOptions(desc.pool, desc.usage)) |
      MTLResourceHazardTrackingModeUntracked;
  const auto bytes = layout.packed ? layout.totalBackingBytes : aligned;
  for (u32 i = reuseActiveAsSlot0 ? 1u : 0u; i < requestedSlabs; ++i) {
    auto& entry = slots[i];
    if (layout.packed && i != 0u) {
      entry.buffer = slots[0].buffer;
      entry.gpuAddress = slots[0].gpuAddress;
      entry.subOffset = static_cast<u64>(i) * layout.subStride;
      entry.contents = static_cast<std::byte*>(contents[0]) + entry.subOffset;
    } else {
      entry.buffer = metal_direct::newBufferDirect(device, bytes, opts, &entry.contents);
      if (!entry.buffer || !isAligned(entry.contents)) return false;
      entry.gpuAddress =
          metal_direct::bufferGpuAddress(metal_base::MtlBufferRef{entry.buffer.handle});
      perf::countMetalBuffer(bytes);
    }
    entry.allocatedBytes = layout.packed ? layout.subStride : aligned;
    contents[i] = entry.contents;
  }
  if (!mapper.prepare({contents.data(), requestedSlabs}, static_cast<u32>(desc.size))) return false;

  bool installed = false;
  bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (!eligible(record) || record.buffer.handle != original.handle ||
        record.contentRevision.load() != revision || record.renameRing.size() > origRingSize ||
        record.isHeapBacked != activeHeapBacked) {
      return;
    }
    const u64 replayCompleted = replayWaterline_.completedWaterline();
    const u32 oldActiveIdx = record.renameActiveIndex;
    if (reuseActiveAsSlot0) {
      slots[0] = std::move(record.renameRing[oldActiveIdx]);
      if (residencySet_) {
        for (u32 i = 1u; i < requestedSlabs; ++i) {
          residencySet_->addAllocation(slots[i].buffer.handle);
        }
      }
    } else {
      std::memcpy(contents[0], record.contents, desc.size);
      if (residencySet_) {
        if (layout.packed) {
          residencySet_->addAllocation(slots[0].buffer.handle);
        } else {
          for (u32 i = 0u; i < requestedSlabs; ++i) {
            residencySet_->addAllocation(slots[i].buffer.handle);
          }
        }
      }
    }
    // MappingSound: retain every captured or GPU-stamped prior rename entry
    // outside the PE-managed [0, requestedSlabs) prefix; release idle ones.
    for (std::size_t i = 0u; i < record.renameRing.size(); ++i) {
      if (reuseActiveAsSlot0 && i == oldActiveIdx) {
        continue;
      }
      auto& old = record.renameRing[i];
      if (!old.buffer) {
        continue;
      }
      if (old.lastUsedSeqId.load() != 0u || old.replayResident(replayCompleted)) {
        slots.push_back(std::move(old));
      } else if (old.isHeapBacked && old.heap.handle != 0u) {
        heapManager_.releaseHeapMember(old.heap.handle, 0u);
      } else if (residencySet_) {
        residencySet_->removeAllocation(old.buffer.handle);
      }
    }
    record.renameRing.swap(slots);
    record.renameActiveIndex = 0u;
    const auto& first = record.renameRing[0];
    record.buffer = first.buffer;
    record.contents = first.contents;
    record.gpuAddress = first.gpuAddress;
    record.bufferSubOffset = first.subOffset;
    record.isHeapBacked = false;
    record.heap = {};
    record.directRingPackedPage = layout.packed;
    record.directRingSlabCount = requestedSlabs;
    std::array<DirectRingSlabMetalMeta, kDirectRingMaxSlabs> meta{};
    for (u32 i = 0u; i < requestedSlabs; ++i) {
      const auto& entry = record.renameRing[i];
      meta[i] = DirectRingSlabMetalMeta{
          .backingIdentity = entry.buffer.handle,
          .gpuAddress = entry.gpuAddress,
          .contentsAddress =
              static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(entry.contents)),
          .subOffset = entry.subOffset,
      };
    }
    mapper.recordSlabMetalMeta({meta.data(), requestedSlabs});
    installed = true;
  });
  return installed;
}

bool Pool::prepareOffloadedBufferDataRanges(
    metal_base::MtlDeviceRef device, std::span<const core::BufferRangeUploadSpec> ranges,
    const std::uint8_t* ringData, std::size_t ringCapacity, u64 completedSeqId,
    std::vector<direct_wire::DirectBufferUploadCopy>& outOffloadCopies,
    std::uint64_t& outOffloadBytes,
    std::vector<direct_wire::DirectBufferUploadOverride>* outOverrides, u64 replayToken) {
  outOffloadCopies.clear();
  outOffloadBytes = 0u;
  if (outOverrides) outOverrides->clear();
  return uploadBufferDataRangesImpl(device, ranges, ringData, ringCapacity, completedSeqId,
                                    &outOffloadCopies, &outOffloadBytes, outOverrides, replayToken);
}

bool Pool::uploadBufferDataRangesImpl(
    metal_base::MtlDeviceRef device, std::span<const core::BufferRangeUploadSpec> ranges,
    const std::uint8_t* data, std::size_t dataBytes, u64 completedSeqId,
    std::vector<direct_wire::DirectBufferUploadCopy>* outOffloadCopies,
    std::uint64_t* outOffloadBytes,
    std::vector<direct_wire::DirectBufferUploadOverride>* outOverrides, u64 replayToken) {
  if (ranges.empty()) {
    return true;
  }
  struct UnlockedCopyTask {
    metal_base::MtlBufferHandle backing{};
    std::uint8_t* dst = nullptr;
    const std::uint8_t* src = nullptr;
    std::size_t size = 0;
  };
  thread_local std::vector<UnlockedCopyTask> unlockedCopies;
  struct UnlockedCopiesCleanup {
    std::vector<UnlockedCopyTask>& tasks;
    ~UnlockedCopiesCleanup() {
      tasks.clear();
      if (tasks.capacity() > 256u) {
        std::vector<UnlockedCopyTask>{}.swap(tasks);
      }
    }
  } unlockedCopiesCleanup{unlockedCopies};
  unlockedCopies.clear();
  if (!outOffloadCopies && unlockedCopies.capacity() < ranges.size()) {
    unlockedCopies.reserve(ranges.size());
  }
  if (outOffloadCopies && outOffloadCopies->capacity() < ranges.size()) {
    outOffloadCopies->reserve(ranges.size());
  }
  std::uint64_t offloadBytesAccum = 0u;
  bool allPureNoOverwrite = true;
  for (const auto& r : ranges) {
    if ((r.flags & (1u | 4u)) != 0u) {
      allPureNoOverwrite = false;
      break;
    }
  }
  bool handledShared = false;
  bool ok = false;
  if (allPureNoOverwrite) {
    bool needsExclusiveFallback = false;
    ok = bufferArena_.runSharedBatch(UploadLockOperation::Update, [&](auto&& findByHandle) -> bool {
      for (const auto& r : ranges) {
        if (r.srcOffset > dataBytes || r.size > dataBytes - r.srcOffset ||
            (r.size != 0u && data == nullptr) || (r.flags & ~1u) != 0u) {
          return false;
        }
        auto* record = findByHandle(r.handleValue);
        if (!record || record->desc.pool != core::Pool::Default ||
            (record->desc.usage & core::UsageDynamic) == 0u ||
            record->desc.size > std::numeric_limits<std::size_t>::max() ||
            r.dstOffset > record->desc.size ||
            r.size > static_cast<std::size_t>(record->desc.size - r.dstOffset)) {
          return false;
        }
        if (!record->contents || !record->buffer) {
          needsExclusiveFallback = true;
          return false;
        }
      }
      for (const auto& r : ranges) {
        auto* record = findByHandle(r.handleValue);
        if (replayToken != 0u) {
          record->lastReplaySeq.stampUpper(replayToken);
          if (record->renameActiveIndex < record->renameRing.size()) {
            record->renameRing[record->renameActiveIndex].lastReplaySeq.stampUpper(replayToken);
          }
        }
        ++record->contentRevision;
        if (r.size == 0u) {
          continue;
        }
        const auto dstOffset = static_cast<std::size_t>(r.dstOffset);
        auto* contents = static_cast<std::uint8_t*>(record->contents);
        if (outOffloadCopies) {
          outOffloadCopies->push_back(direct_wire::DirectBufferUploadCopy{
              .dst = contents + dstOffset,
              .buffer = core::Handle{r.handleValue},
              .dstOffset = static_cast<std::uint32_t>(dstOffset),
              .srcOffset = r.srcOffset,
              .size = r.size,
          });
          offloadBytesAccum += r.size;
        } else {
          unlockedCopies.push_back(UnlockedCopyTask{
              .backing = record->buffer,
              .dst = contents + dstOffset,
              .src = data + r.srcOffset,
              .size = r.size,
          });
        }
      }
      return true;
    });
    handledShared = !needsExclusiveFallback;
  }
  if (!handledShared) {
    ok = bufferArena_.runExclusiveBatch(
        UploadLockOperation::Update, [&](auto&& findByHandle) -> bool {
          for (const auto& r : ranges) {
            const bool isDirectSlabSwitch = (r.flags & 4u) != 0u;
            if (isDirectSlabSwitch) {
              if (r.flags != 4u || r.size != 0u) {
                return false;
              }
            } else if (r.srcOffset > dataBytes || r.size > dataBytes - r.srcOffset ||
                       (r.size != 0u && data == nullptr) || (r.flags & ~1u) != 0u) {
              return false;
            }
            auto* record = findByHandle(r.handleValue);
            if (!record || record->desc.pool != core::Pool::Default ||
                (record->desc.usage & core::UsageDynamic) == 0u ||
                record->desc.size > std::numeric_limits<std::size_t>::max() ||
                (!isDirectSlabSwitch &&
                 (r.dstOffset > record->desc.size ||
                  r.size > static_cast<std::size_t>(record->desc.size - r.dstOffset)))) {
              return false;
            }
            if (isDirectSlabSwitch) {
              if (r.srcOffset >= record->directRingSlabCount ||
                  r.srcOffset >= record->renameRing.size()) {
                return false;
              }
            } else if ((r.flags & 1u) != 0u &&
                       (!record->isDynamicRename || record->renameRing.empty())) {
              return false;
            }
          }
          const u64 replayCompleted = replayWaterline_.completedWaterline();
          for (const auto& r : ranges) {
            auto* record = findByHandle(r.handleValue);
            if (replayToken != 0u) {
              record->lastReplaySeq.stampUpper(replayToken);
            }
            if ((r.flags & 4u) != 0u) {
              record->renameActiveIndex = r.srcOffset;
              auto& active = record->renameRing[record->renameActiveIndex];
              if (replayToken != 0u) {
                active.lastReplaySeq.stampUpper(replayToken);
              }
              record->buffer = active.buffer;
              record->contents = active.contents;
              record->gpuAddress = active.gpuAddress;
              record->bufferSubOffset = active.subOffset;
              ++record->contentRevision;
              if (outOverrides && record->buffer) {
                outOverrides->push_back(direct_wire::DirectBufferUploadOverride{
                    .buffer = core::Handle{r.handleValue},
                    .backingIdentity = record->buffer.handle,
                    .gpuAddress = record->gpuAddress,
                    .contentsAddress = static_cast<std::uint64_t>(
                        reinterpret_cast<std::uintptr_t>(record->contents)),
                    .offset = active.subOffset,
                    .size = record->desc.size,
                    .zeroCopyRing = true,
                    .isDiscard = true,
                });
              }
              continue;
            }
            if ((r.flags & 1u) != 0u) {
              const auto sel = rotateBufferBacking(device, *record, completedSeqId, replayCompleted,
                                                   residencySet_, &heapManager_);
              if (!sel) return false;
              if (sel == BufferBackingSelection::Fresh) {
                freshAllocBytesSinceReclaim_.fetch_add(record->renameRing.back().allocatedBytes,
                                                       std::memory_order_relaxed);
                if (record->directRingSlabCount == 0u &&
                    record->renameRing.size() > kRenameRingKeepMinSlots) {
                  noteTrimmableRenameBuffer(r.handleValue);
                }
              }
              if (replayToken != 0u && record->renameActiveIndex < record->renameRing.size()) {
                record->renameRing[record->renameActiveIndex].lastReplaySeq.stampUpper(replayToken);
              }
              if (outOverrides && record->buffer) {
                outOverrides->push_back(direct_wire::DirectBufferUploadOverride{
                    .buffer = core::Handle{r.handleValue},
                    .backingIdentity = record->buffer.handle,
                    .gpuAddress = record->gpuAddress,
                    .contentsAddress = static_cast<std::uint64_t>(
                        reinterpret_cast<std::uintptr_t>(record->contents)),
                    .offset = 0u,
                    .size = record->desc.size,
                    .zeroCopyRing = false,
                });
              }
            } else if (replayToken != 0u && record->renameActiveIndex < record->renameRing.size()) {
              record->renameRing[record->renameActiveIndex].lastReplaySeq.stampUpper(replayToken);
            }
            ++record->contentRevision;
            const bool skipShadowMirror = record->contents != nullptr;
            if (!skipShadowMirror &&
                record->shadow.size() != static_cast<std::size_t>(record->desc.size)) {
              record->shadow.resize(static_cast<std::size_t>(record->desc.size));
            }
            if (r.size == 0u) {
              continue;
            }
            const auto dstOffset = static_cast<std::size_t>(r.dstOffset);
            const auto* srcBytes = data + r.srcOffset;
            if (skipShadowMirror && record->buffer) {
              auto* contents = static_cast<std::uint8_t*>(record->contents);
              if (outOffloadCopies) {
                outOffloadCopies->push_back(direct_wire::DirectBufferUploadCopy{
                    .dst = contents + dstOffset,
                    .buffer = core::Handle{r.handleValue},
                    .dstOffset = static_cast<std::uint32_t>(dstOffset),
                    .srcOffset = r.srcOffset,
                    .size = r.size,
                });
                offloadBytesAccum += r.size;
              } else {
                unlockedCopies.push_back(UnlockedCopyTask{
                    .backing = record->buffer,
                    .dst = contents + dstOffset,
                    .src = srcBytes,
                    .size = r.size,
                });
              }
              continue;
            }
            if (!skipShadowMirror) {
              std::memcpy(record->shadow.data() + dstOffset, srcBytes, r.size);
            }
            if (record->contents) {
              auto* contents = static_cast<std::uint8_t*>(record->contents);
              std::memcpy(contents + dstOffset, srcBytes, r.size);
            }
          }
          return true;
        });
  }
  if (!ok) {
    if (outOverrides) outOverrides->clear();
    if (outOffloadCopies) {
      outOffloadCopies->clear();
    }
    return false;
  }
  if (outOffloadBytes) {
    *outOffloadBytes = offloadBytesAccum;
  }
  if (!outOffloadCopies && !unlockedCopies.empty()) {
    for (const auto& task : unlockedCopies) {
      std::memcpy(task.dst, task.src, task.size);
    }
  }
  return true;
}

void* Pool::finalizeBufferMap(metal_base::MtlDeviceRef device, core::BufferHandle handle, u32 flags,
                              u64 completedSeqId) {
  // R-BACK-43.4/43.5 — arena-protected rename ring + capture read-set. This
  // is the D3D9 Lock path (`dxmt9c_buffer_lock` → CommandQueue::mapBuffer);
  // `bufferArena_.update` holds the unique lock across any rotation and map
  // side effects.
  void* result = nullptr;
  bufferArena_.update(handle.value, [&](BufferRecord& record) {
    // R-BACK-5.8 — rotate before zero-fill so the bytes we clear belong to the
    // freshly active allocation, not the old (possibly still-in-flight) one.
    if ((flags & core::UsageDiscard) != 0 && record.isDynamicRename && !record.renameRing.empty()) {
      const auto selection =
          rotateBufferBacking(device, record, completedSeqId, replayWaterline_.completedWaterline(),
                              residencySet_, &heapManager_);
      if (!selection) return;
      if (selection == BufferBackingSelection::Fresh) {
        freshAllocBytesSinceReclaim_.fetch_add(record.renameRing.back().allocatedBytes,
                                               std::memory_order_relaxed);
        if (record.directRingSlabCount == 0u &&
            record.renameRing.size() > kRenameRingKeepMinSlots) {
          noteTrimmableRenameBuffer(handle.value);
        }
      }
    }
    // MANAGED DISCARD still operates on the CPU-authoritative core shadow.
    // Touching the live Metal contents here would corrupt an in-flight draw;
    // its fresh/idle backing is selected only when writable unlock uploads.
    if ((flags & core::UsageDiscard) != 0 && !record.isManagedVersioned) {
      ++record.contentRevision;
      const bool skipDiscardZeroFill = record.desc.pool == core::Pool::Default &&
                                       (record.desc.usage & core::UsageDynamic) != 0u &&
                                       (record.desc.usage & core::UsageWriteOnly) != 0u &&
                                       record.contents != nullptr;
      if (!skipDiscardZeroFill) {
        if (record.contents) {
          std::memset(record.contents, 0, static_cast<std::size_t>(record.desc.size));
        } else {
          std::fill(record.shadow.begin(), record.shadow.end(), 0);
        }
      }
    }
    result = record.contents ? record.contents
                             : (record.shadow.empty() ? nullptr : record.shadow.data());
  });
  return result;
}

}  // namespace dxmt9::resources
