#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_resource_pool.hpp"
#include "dxmt9_resource_pool_internal.hpp"

#include "dxmt9/assert.hpp"
#include "dxmt9_buffer_rename_ring.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "perf/dxmt9_queue.hpp"
#include "dxmt9_texture_upload_outcome.hpp"
#include "config/config.hpp"
#include "dynamic_symbol.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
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
  record.isDynamicRename =
      desc.pool == core::Pool::Default && (desc.usage & core::UsageDynamic) != 0u;
  // R-BACK-5.11 — MANAGED locks write the CPU-authoritative Buffer shadow and
  // never wait for an in-flight Metal allocation. Writable unlock rotates the
  // Shared backing before copying the full shadow.
  record.isManagedVersioned = desc.pool == core::Pool::Managed;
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
  record.isDynamicRename =
      desc.pool == core::Pool::Default && (desc.usage & core::UsageDynamic) != 0u;
  record.isManagedVersioned = desc.pool == core::Pool::Managed;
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

CapturedBufferSnapshotStatus Pool::validateCapturedBufferSnapshot(
    core::Handle handle, const core::DrawBufferBindingSnapshot& snapshot) const noexcept {
  if (!handle) {
    return CapturedBufferSnapshotStatus::NotRequired;
  }
  auto status = CapturedBufferSnapshotStatus::Invalid;
  bufferArena_.inspect(handle.value, [&](const BufferRecord& rec) {
    if (!rec.hasVersionedBacking()) {
      status = CapturedBufferSnapshotStatus::NotRequired;
      return;
    }
    if (!snapshot.valid()) {
      return;
    }
    for (const auto& entry : rec.renameRing) {
      if (entry.buffer && entry.buffer.handle == snapshot.metalHandle &&
          entry.subOffset == snapshot.baseOffset) {
        status = CapturedBufferSnapshotStatus::Valid;
        return;
      }
    }
  });
  return status;
}

core::DrawBufferBindingSnapshot Pool::snapshotBufferBinding(core::Handle handle) const noexcept {
  return captureChunkBufferBinding(handle).snapshot;
}

BufferVersionObservation Pool::observeBufferVersion(core::Handle handle) const noexcept {
  using Status = BufferVersionObservationStatus;
  BufferVersionObservation observation;
  if (!handle) return observation;
  try {
    observation.status = Status::MissingBuffer;
    bufferArena_.inspect(handle.value, [&](const BufferRecord& record) {
      if (!record.desc.size || record.desc.size > std::numeric_limits<std::size_t>::max() ||
          !record.contentRevision) {
        observation.status = Status::InvalidBacking;
        return;
      }
      if (!record.buffer || !record.contents) {
        observation.status = Status::BackingUnavailable;
        return;
      }
      const bool versioned = record.hasVersionedBacking();
      if (versioned) {
        if (record.renameActiveIndex >= record.renameRing.size()) {
          observation.status = Status::InvalidBacking;
          return;
        }
        const auto& active = record.renameRing[record.renameActiveIndex];
        if (!active.buffer || active.buffer.handle != record.buffer.handle || !active.contents ||
            active.contents != record.contents) {
          observation.status = Status::InvalidBacking;
          return;
        }
      }
      // Assign facts only after complete qualification; rejection exposes no
      // partial logical identity/revision that could be mistaken for evidence.
      observation = {
          .status = Status::Valid,
          .buffer = handle,
          .byteSize = record.desc.size,
          .contentRevision = record.contentRevision,
          .hasVersionedBacking = versioned,
          .currentBacking = {.metalHandle = record.buffer.handle, .byteSize = record.desc.size}};
    });
  } catch (...) {
    observation = {.status = Status::InspectionFailed};
  }
  return observation;
}

namespace {

BufferReadProofResult bufferReadRequestShape(const BufferReadProofRequest& request) noexcept {
  if (!request.buffer || !request.sourceSequence ||
      request.completedSequence >= request.sourceSequence || !request.limits.maxRanges ||
      request.limits.maxRanges > std::numeric_limits<std::uint32_t>::max() ||
      !request.limits.maxReadBytes ||
      request.limits.maxReadBytes > std::numeric_limits<std::size_t>::max() ||
      request.ranges.empty())
    return {};
  if (request.ranges.size() > request.limits.maxRanges)
    return {.status = BufferReadProofStatus::CapacityExceeded};
  return {.status = BufferReadProofStatus::Valid};
}

// These descriptors are synchronous lock-local borrows only. Neither a record
// nor a contents pointer appears in any public proof result.
struct ValidatedBufferRead {
  BufferReadProofStatus status = BufferReadProofStatus::InvalidRequest;
  std::uint32_t failedRange = std::numeric_limits<std::uint32_t>::max();
  const std::uint8_t* actual = nullptr;
  std::uint64_t bytes = 0u;
};

ValidatedBufferRead validateLockedBufferRead(const BufferReadProofRequest& request,
                                             const BufferRecord& record) noexcept {
  using Status = BufferReadProofStatus;
  const auto reject = [](Status status,
                         std::uint32_t range =
                             std::numeric_limits<std::uint32_t>::max()) -> ValidatedBufferRead {
    return {.status = status, .failedRange = range};
  };
  if (record.hasVersionedBacking() != request.snapshot.has_value())
    return reject(Status::BackingRouteMismatch);
  if (!record.desc.size || record.desc.size > std::numeric_limits<std::size_t>::max() ||
      request.expectedBytes.size() != record.desc.size)
    return reject(Status::InvalidExpectedExtent);
  if (record.lastUsedSeqId < request.sourceSequence) return reject(Status::UnretainedBacking);
  const std::uint8_t* actual = nullptr;
  if (request.snapshot) {
    const auto& snapshot = *request.snapshot;
    if (!snapshot.valid() || snapshot.byteSize != record.desc.size || !snapshot.contentsAddress)
      return reject(Status::InvalidSnapshot);
    for (const auto& entry : record.renameRing) {
      if (!entry.buffer || entry.buffer.handle != snapshot.metalHandle ||
          entry.subOffset != snapshot.baseOffset)
        continue;
      if (!entry.contents ||
          snapshot.contentsAddress !=
              static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(entry.contents)))
        return reject(Status::InvalidSnapshot);
      if (entry.lastUsedSeqId < request.sourceSequence) return reject(Status::UnretainedBacking);
      actual = static_cast<const std::uint8_t*>(entry.contents);
      break;
    }
    if (!actual) return reject(Status::InvalidSnapshot);
    // NOOVERWRITE can change this backing outside the old footprint.
    // A current logical revision is not an old ring-entry content epoch.
  } else {
    if (!record.buffer || !record.contents) return reject(Status::BackingUnavailable);
    actual = static_cast<const std::uint8_t*>(record.contents);
  }
  const auto actualAddress = reinterpret_cast<std::uintptr_t>(actual);
  const auto expectedAddress = reinterpret_cast<std::uintptr_t>(request.expectedBytes.data());
  if (!expectedAddress) return reject(Status::InvalidRequest);
  if (record.desc.size - 1u > std::numeric_limits<std::uintptr_t>::max() - actualAddress ||
      record.desc.size - 1u > std::numeric_limits<std::uintptr_t>::max() - expectedAddress)
    return reject(Status::ArithmeticOverflow);
  std::uint64_t total = 0u;
  for (std::size_t index = 0u; index < request.ranges.size(); ++index) {
    const auto range = request.ranges[index];
    const auto failedRange = static_cast<std::uint32_t>(index);
    if (!range.byteSize) return reject(Status::InvalidRequest, failedRange);
    if (range.byteOffset > std::numeric_limits<std::uint64_t>::max() - range.byteSize ||
        total > std::numeric_limits<std::uint64_t>::max() - range.byteSize)
      return reject(Status::ArithmeticOverflow, failedRange);
    if (range.byteOffset > record.desc.size || range.byteSize > record.desc.size - range.byteOffset)
      return reject(Status::InvalidRange, failedRange);
    total += range.byteSize;
    if (total > request.limits.maxReadBytes) return reject(Status::CapacityExceeded, failedRange);
  }
  return {.status = Status::Valid, .actual = actual, .bytes = total};
}

BufferReadProofResult compareLockedBufferRead(const BufferReadProofRequest& request,
                                              const ValidatedBufferRead& validated) noexcept {
  if (validated.status != BufferReadProofStatus::Valid)
    return {.status = validated.status, .failedRange = validated.failedRange};
  for (std::size_t index = 0u; index < request.ranges.size(); ++index) {
    const auto range = request.ranges[index];
    const auto offset = static_cast<std::size_t>(range.byteOffset);
    const auto bytes = static_cast<std::size_t>(range.byteSize);
    if (std::memcmp(validated.actual + offset, request.expectedBytes.data() + offset, bytes) != 0)
      return {.status = BufferReadProofStatus::ByteMismatch,
              .failedRange = static_cast<std::uint32_t>(index)};
  }
  return {.status = BufferReadProofStatus::Valid,
          .provedRanges = static_cast<std::uint32_t>(request.ranges.size()),
          .provedBytes = validated.bytes};
}

}  // namespace

BufferReadProofResult Pool::proveBufferReadFootprint(
    const BufferReadProofRequest& request) const noexcept {
  auto result = bufferReadRequestShape(request);
  if (!result.proved()) return result;
  try {
    result = {.status = BufferReadProofStatus::MissingBuffer};
    bufferArena_.inspect(request.buffer.value, [&](const BufferRecord& record) {
      const auto validated = validateLockedBufferRead(request, record);
      result = compareLockedBufferRead(request, validated);
    });
  } catch (...) {
    result = {.status = BufferReadProofStatus::InspectionFailed};
  }
  return result;
}

BufferReadProofBatchResult Pool::proveBufferReadFootprints(
    std::span<const BufferReadProofRequest> requests,
    BufferReadProofBatchLimits limits) const noexcept {
  using Status = BufferReadProofStatus;
  const auto reject =
      [](Status status, std::uint32_t request = std::numeric_limits<std::uint32_t>::max(),
         std::uint32_t range =
             std::numeric_limits<std::uint32_t>::max()) -> BufferReadProofBatchResult {
    return {.status = status, .failedRequest = request, .failedRange = range};
  };
  if (requests.empty() || !limits.maxRequests ||
      limits.maxRequests > kBufferReadProofBatchMaxRequests || !limits.maxRanges ||
      limits.maxRanges > kBufferReadProofBatchMaxRanges || !limits.maxReadBytes ||
      limits.maxReadBytes > std::numeric_limits<std::size_t>::max())
    return {};
  if (requests.size() > limits.maxRequests)
    return reject(Status::CapacityExceeded, static_cast<std::uint32_t>(limits.maxRequests));

  std::size_t totalRanges = 0u;
  std::uint64_t totalBytes = 0u;
  // Bound every aggregate dimension and arithmetic BEFORE any backing read or
  // comparison. Physical extents/routes are then qualified as one transaction.
  for (std::size_t index = 0u; index < requests.size(); ++index) {
    const auto& request = requests[index];
    const auto failedRequest = static_cast<std::uint32_t>(index);
    const auto shape = bufferReadRequestShape(request);
    if (!shape.proved()) return reject(shape.status, failedRequest, shape.failedRange);
    if (request.sourceSequence != requests[0].sourceSequence ||
        request.completedSequence != requests[0].completedSequence)
      return reject(Status::InvalidRequest, failedRequest);
    if (totalRanges > std::numeric_limits<std::size_t>::max() - request.ranges.size())
      return reject(Status::ArithmeticOverflow, failedRequest);
    const auto previousRanges = totalRanges;
    totalRanges += request.ranges.size();
    if (totalRanges > limits.maxRanges)
      return reject(Status::CapacityExceeded, failedRequest,
                    static_cast<std::uint32_t>(limits.maxRanges - previousRanges));
    for (std::size_t rangeIndex = 0u; rangeIndex < request.ranges.size(); ++rangeIndex) {
      const auto range = request.ranges[rangeIndex];
      const auto failedRange = static_cast<std::uint32_t>(rangeIndex);
      if (!range.byteSize) return reject(Status::InvalidRequest, failedRequest, failedRange);
      if (range.byteOffset > std::numeric_limits<std::uint64_t>::max() - range.byteSize ||
          totalBytes > std::numeric_limits<std::uint64_t>::max() - range.byteSize)
        return reject(Status::ArithmeticOverflow, failedRequest, failedRange);
      totalBytes += range.byteSize;
      if (totalBytes > limits.maxReadBytes)
        return reject(Status::CapacityExceeded, failedRequest, failedRange);
    }
  }

  BufferReadProofBatchResult result;
  try {
    std::array<ValidatedBufferRead, kBufferReadProofBatchMaxRequests> validated{};
    bufferArena_.inspectMany(
        requests, [](const BufferReadProofRequest& request) { return request.buffer.value; },
        [&](const BufferRecord* record, const BufferReadProofRequest& request, std::size_t index) {
          const auto failedRequest = static_cast<std::uint32_t>(index);
          if (!record) {
            result = reject(Status::MissingBuffer, failedRequest);
            return false;
          }
          validated[index] = validateLockedBufferRead(request, *record);
          if (validated[index].status != Status::Valid) {
            result = reject(validated[index].status, failedRequest, validated[index].failedRange);
            return false;
          }
          return true;
        },
        [&]() {
          // Every complete record/snapshot/range has passed before this phase.
          // The SAME arena lock still excludes upload, rotation and reclaim.
          for (std::size_t index = 0u; index < requests.size(); ++index) {
            const auto compared = compareLockedBufferRead(requests[index], validated[index]);
            if (!compared.proved()) {
              result =
                  reject(compared.status, static_cast<std::uint32_t>(index), compared.failedRange);
              return false;
            }
          }
          result = {.status = Status::Valid,
                    .provedRequests = static_cast<std::uint32_t>(requests.size()),
                    .provedRanges = static_cast<std::uint32_t>(totalRanges),
                    .provedBytes = totalBytes};
          return true;
        });
  } catch (...) {
    result = reject(Status::InspectionFailed);
  }
  return result;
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
BufferBackingSelection rotateBufferBacking(metal_base::MtlDeviceRef device, BufferRecord& record,
                                           u64 completedSeqId, u64 replayCompletedWaterline,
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
    heapMeta.resize(ringSize);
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
  entry.subOffset = 0u;
  entry.lastUsedSeqId = 0;
  if (entry.buffer) {
    entry.gpuAddress =
        metal_direct::bufferGpuAddress(metal_base::MtlBufferRef{entry.buffer.handle});
    perf::countMetalBuffer(static_cast<std::size_t>(entry.allocatedBytes));
    if (!entry.isHeapBacked && residencySet) {
      residencySet->addAllocation(entry.buffer.handle);
    }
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

bool Pool::acquireDirectManagedUmaLock(metal_base::MtlDeviceRef device, u64 handleValue, u64 offset,
                                       u64 size, bool readOnly, u64 completedSeqId,
                                       DirectManagedUmaLockResult& out) {
  out = {};
  if (!hasUnifiedMemory_) {
    return false;
  }
  if (readOnly) {
    bufferArena_.inspect(handleValue, [&](const BufferRecord& record) {
      if (!record.isManagedVersioned || record.renameRing.empty() ||
          record.renameActiveIndex >= record.renameRing.size() || !record.contents ||
          !record.buffer || offset > record.desc.size || size > record.desc.size - offset) {
        return;
      }
      if (record.pendingGpuPatchCounter &&
          record.pendingGpuPatchCounter->load(std::memory_order_acquire) != 0u) {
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
    if (record.pendingGpuPatchCounter &&
        record.pendingGpuPatchCounter->load(std::memory_order_acquire) != 0u) {
      out.needsPendingPatchDrain = true;
      return;
    }
    const u32 prevIdx = record.renameActiveIndex;
    const auto& curActive = record.renameRing[prevIdx];
    const u64 replayCompleted = replayWaterline_.completedWaterline();
    const bool activeBusy =
        (curActive.lastUsedSeqId > completedSeqId) || curActive.replayResident(replayCompleted);
    if (shouldUseManagedPartialGpuPatch(record.desc.size, size, activeBusy) &&
        curActive.contents != nullptr && curActive.buffer) {
      out.ok = true;
      out.partialPatch = true;
      out.contents = curActive.contents;
      out.metalHandle = curActive.buffer.handle;
      out.allocatedBytes = curActive.allocatedBytes ? curActive.allocatedBytes : record.desc.size;
      out.contentRevision = record.contentRevision;
      out.rotated = false;
      return;
    }
    void* prevPtr = curActive.contents;
    const auto selection = rotateBufferBacking(device, record, completedSeqId, replayCompleted,
                                               residencySet_, &heapManager_);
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
    switch (selection) {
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

bool Pool::prepareManagedGpuPatch(u64 handleValue, u64 offset, u64 size,
                                  metal_base::MtlBufferHandle& outBuffer, u64& outSubOffset,
                                  std::shared_ptr<std::atomic<u32>>& outPendingCounter) {
  outBuffer = {};
  outSubOffset = 0u;
  outPendingCounter.reset();
  bool ok = false;
  bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (!record.isManagedVersioned || record.renameRing.empty() ||
        record.renameActiveIndex >= record.renameRing.size() || offset > record.desc.size ||
        size == 0u || size > record.desc.size - offset) {
      return;
    }
    auto& active = record.renameRing[record.renameActiveIndex];
    if (!active.buffer) {
      return;
    }
    if (!record.pendingGpuPatchCounter) {
      record.pendingGpuPatchCounter = std::make_shared<std::atomic<u32>>(0u);
    }
    record.pendingGpuPatchCounter->fetch_add(1u, std::memory_order_acq_rel);
    ++record.contentRevision;
    perf::countManagedBufferUpload(size);
    outBuffer = active.buffer;
    outSubOffset = active.subOffset;
    outPendingCounter = record.pendingGpuPatchCounter;
    ok = true;
  });
  return ok;
}

bool Pool::uploadBufferData(metal_base::MtlDeviceRef device, u64 handleValue,
                            const std::uint8_t* bytes, std::size_t byteCount, u64 completedSeqId) {
  // R-BACK-43.4/43.5 — arena-protected rename ring + capture read-set. This
  // is the D3D9 writable-Unlock upload path; it rotates the ring shape via
  // rotateBufferBacking and bumps contentRevision under the buffer arena's
  // unique lock, while commit-time capture uses its shared lock.
  return bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (record.isManagedVersioned && !record.renameRing.empty()) {
      const auto selection =
          rotateBufferBacking(device, record, completedSeqId, replayWaterline_.completedWaterline(),
                              residencySet_, &heapManager_);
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
      switch (selection) {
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
  // R-BACK-43.4/43.5 — in-place NOOVERWRITE / range upload writes `contents`
  // without rotating `record.buffer` / `record.gpuAddress`, so we use
  // `updateMetadata` (no `structureEpoch_` bump) to avoid flushing the encode
  // thread's `HandleEncodeCache` on every dynamic range write.
  bool accepted = false;
  const bool found = bufferArena_.updateMetadata(handleValue, [&](BufferRecord& record) {
    // This entry point is intentionally narrow. A range upload is valid for
    // the D3D9 DEFAULT+DYNAMIC ring under two admitted contracts: the
    // NOOVERWRITE contract, whose disjoint-range promise keeps the
    // application-provided range disjoint from in-flight reads, and a DISCARD
    // lock whose backing was already rotated at lock time (finalizeBufferMap,
    // R-BACK-5.8), so a range write on the fresh backing is a strict subset of
    // what the full-shadow path would write. This predicate does not itself
    // inspect lock flags; the caller (Buffer::unlock) is what decides whether
    // the range call is admitted. MANAGED and plain locks retain the
    // full-shadow path above.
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

bool Pool::uploadBufferDataRanges(metal_base::MtlDeviceRef device,
                                  std::span<const core::BufferRangeUploadSpec> ranges,
                                  const std::uint8_t* data, std::size_t dataBytes,
                                  u64 completedSeqId) {
  return uploadBufferDataRangesImpl(device, ranges, data, dataBytes, completedSeqId, nullptr,
                                    nullptr, nullptr);
}

bool Pool::enableDirectDynamicBufferRing(metal_base::MtlDeviceRef device, u64 handleValue,
                                         u32 requestedSlabs,
                                         std::array<void*, kDirectDynamicRingMaxSlabs>& outContents,
                                         u32& outSlabCount, u32& outSlabSize, u32& outActiveSlab) {
  outContents = {};
  outSlabCount = 0u;
  outSlabSize = 0u;
  outActiveSlab = 0u;
  if (!device || requestedSlabs < 2u || requestedSlabs > kDirectDynamicRingMaxSlabs) {
    return false;
  }
  constexpr std::size_t pageSize = 16384u;
  bool ok = false;
  bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (!record.isDynamicRename || record.isHeapBacked || record.desc.size == 0u ||
        record.desc.size > 4u * 1024u * 1024u || record.renameRing.empty() || !record.contents) {
      return;
    }
    if (record.directRingSlabCount >= 2u &&
        record.directRingSlabCount <= kDirectDynamicRingMaxSlabs) {
      for (u32 i = 0u; i < record.directRingSlabCount; ++i) {
        outContents[i] = record.renameRing[i].contents;
      }
      outSlabCount = record.directRingSlabCount;
      outSlabSize = static_cast<u32>(record.desc.size);
      outActiveSlab =
          record.renameActiveIndex < record.directRingSlabCount ? record.renameActiveIndex : 0u;
      ok = true;
      return;
    }
    if (record.renameRing.size() != 1u || record.renameActiveIndex != 0u) {
      return;
    }
    if ((reinterpret_cast<std::uintptr_t>(record.renameRing[0].contents) & (pageSize - 1u)) != 0u) {
      return;
    }
    const MTLResourceOptions opts = static_cast<MTLResourceOptions>(convert::toResourceOptions(
                                        record.desc.pool, record.desc.usage, true)) |
                                    MTLResourceHazardTrackingModeUntracked;
    const auto packedLayout = computePackedDirectRingLayout(record.desc.size, requestedSlabs);
    if (packedLayout.packed) {
      void* baseContents = nullptr;
      auto sharedBuf = metal_direct::newBufferDirect(
          device, static_cast<std::size_t>(packedLayout.totalBackingBytes), opts, &baseContents);
      if (!sharedBuf || !baseContents ||
          (reinterpret_cast<std::uintptr_t>(baseContents) & (pageSize - 1u)) != 0u) {
        return;
      }
      const u64 baseGpuAddr =
          metal_direct::bufferGpuAddress(metal_base::MtlBufferRef{sharedBuf.handle});
      perf::countMetalBuffer(static_cast<std::size_t>(packedLayout.totalBackingBytes));
      if (record.renameRing[0].contents != nullptr && record.desc.size > 0u) {
        std::memcpy(baseContents, record.renameRing[0].contents,
                    static_cast<std::size_t>(record.desc.size));
      }
      // Safely retire the create-time slot-0 buffer so any already-encoded draw
      // referencing it completes before release.
      auto oldEntry = std::move(record.renameRing[0]);
      if (oldEntry.buffer) {
        const u64 oldLastUsed = oldEntry.lastUsedSeqId.load();
        const u64 oldLastReplay = oldEntry.lastReplaySeq.load();
        const u64 replayCompleted = replayWaterline_.completedWaterline();
        if (oldLastUsed == 0u && oldLastReplay <= replayCompleted) {
          if (residencySet_ && !record.isHeapBacked) {
            residencySet_->removeAllocation(oldEntry.buffer.handle);
          }
        } else {
          std::lock_guard lock(retiredBuffersMutex_);
          retiredBuffers_.push_back(RetiredBuffer{
              .buffer = std::move(oldEntry.buffer),
              .lastUsedSeqId = oldLastUsed,
              .lastReplaySeq = oldLastReplay,
              .removeResidency = !record.isHeapBacked,
          });
          hasRetiredBuffers_.store(true, std::memory_order_release);
        }
      }
      if (residencySet_) {
        residencySet_->addAllocation(sharedBuf.handle);
      }
      record.renameRing.clear();
      record.renameRing.reserve(requestedSlabs);
      for (u32 i = 0u; i < requestedSlabs; ++i) {
        const u64 subOff = static_cast<u64>(i) * static_cast<u64>(packedLayout.subStride);
        BufferRenameRingEntry entry{};
        entry.buffer = sharedBuf;
        entry.contents = static_cast<std::byte*>(baseContents) + subOff;
        entry.gpuAddress = baseGpuAddr;
        entry.subOffset = subOff;
        entry.allocatedBytes = packedLayout.subStride;
        entry.lastUsedSeqId = 0u;
        record.renameRing.push_back(std::move(entry));
      }
      record.renameActiveIndex = 0u;
      record.buffer = record.renameRing[0].buffer;
      record.contents = record.renameRing[0].contents;
      record.gpuAddress = record.renameRing[0].gpuAddress;
      record.bufferSubOffset = 0u;
      record.directRingPackedPage = true;
      record.directRingSlabCount = requestedSlabs;
      for (u32 i = 0u; i < requestedSlabs; ++i) {
        outContents[i] = record.renameRing[i].contents;
      }
      outSlabCount = requestedSlabs;
      outSlabSize = static_cast<u32>(record.desc.size);
      outActiveSlab = 0u;
      ok = true;
      return;
    }
    const std::size_t alignedLen =
        (static_cast<std::size_t>(record.desc.size) + pageSize - 1u) & ~(pageSize - 1u);
    std::array<BufferRenameRingEntry, kDirectDynamicRingMaxSlabs> freshEntries{};
    for (u32 i = 1u; i < requestedSlabs; ++i) {
      void* contents = nullptr;
      auto buf = metal_direct::newBufferDirect(device, alignedLen, opts, &contents);
      if (!buf || !contents ||
          (reinterpret_cast<std::uintptr_t>(contents) & (pageSize - 1u)) != 0u) {
        return;
      }
      freshEntries[i].buffer = std::move(buf);
      freshEntries[i].contents = contents;
      freshEntries[i].gpuAddress =
          metal_direct::bufferGpuAddress(metal_base::MtlBufferRef{freshEntries[i].buffer.handle});
      freshEntries[i].subOffset = 0u;
      freshEntries[i].allocatedBytes = alignedLen;
      freshEntries[i].lastUsedSeqId = 0u;
      perf::countMetalBuffer(alignedLen);
    }
    for (u32 i = 1u; i < requestedSlabs; ++i) {
      if (residencySet_) {
        residencySet_->addAllocation(freshEntries[i].buffer.handle);
      }
      record.renameRing.push_back(std::move(freshEntries[i]));
    }
    record.directRingSlabCount = requestedSlabs;
    for (u32 i = 0u; i < requestedSlabs; ++i) {
      outContents[i] = record.renameRing[i].contents;
    }
    outSlabCount = requestedSlabs;
    outSlabSize = static_cast<u32>(record.desc.size);
    outActiveSlab = record.renameActiveIndex;
    ok = true;
  });
  return ok;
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
  const bool ok =
      bufferArena_.runExclusiveBatch(UploadLockOperation::Update, [&](auto&& findByHandle) -> bool {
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
  if (!ok) {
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
