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
namespace detail {

bool shouldLabelMetalResource() noexcept {
  static const bool kEnabled = []() noexcept {
    return util::getenvFlag("DXMT9_METAL_CAPTURE_DESTINATION") ||
           util::getenvFlag("MTL_DEBUG_LAYER") || util::getenvFlag("DXMT9_TRACE_RENDER") ||
           util::shouldLog(util::LogLevel::Debug);
  }();
  return kEnabled;
}

}  // namespace detail

BufferRecord* Pool::findBuffer(u64 handle) noexcept {
  return bufferArena_.find(handle);
}

const BufferRecord* Pool::findBuffer(u64 handle) const noexcept {
  return bufferArena_.find(handle);
}

TextureRecord* Pool::findTexture(u64 handle) noexcept {
  return textureArena_.find(handle);
}

const TextureRecord* Pool::findTexture(u64 handle) const noexcept {
  return textureArena_.find(handle);
}

SurfaceRecord* Pool::findSurface(u64 handle) noexcept {
  return surfaceArena_.find(handle);
}

const SurfaceRecord* Pool::findSurface(u64 handle) const noexcept {
  return surfaceArena_.find(handle);
}

BufferRecord* Pool::findBuffer(u64 handle, BufferHandleCache& cache) noexcept {
  return bufferArena_.findCached(handle, cache);
}

const BufferRecord* Pool::findBuffer(u64 handle, BufferHandleCache& cache) const noexcept {
  return bufferArena_.findCached(handle, cache);
}

TextureRecord* Pool::findTexture(u64 handle, TextureHandleCache& cache) noexcept {
  return textureArena_.findCached(handle, cache);
}

const TextureRecord* Pool::findTexture(u64 handle, TextureHandleCache& cache) const noexcept {
  return textureArena_.findCached(handle, cache);
}

SurfaceRecord* Pool::findSurface(u64 handle, SurfaceHandleCache& cache) noexcept {
  return surfaceArena_.findCached(handle, cache);
}

const SurfaceRecord* Pool::findSurface(u64 handle, SurfaceHandleCache& cache) const noexcept {
  return surfaceArena_.findCached(handle, cache);
}

namespace {
// R-BACK-14.4 — heap-backed records propagate their last-used seqId
// back to HeapManager before the SharedObjC releases the
// suballocation. Surfaces never live on a heap (RT/DS attachments
// always allocate direct per R-BACK-14.2), so the surface overload
// is a no-op.
template <typename Record>
void releaseHeapIfBacked(HeapManager* /*heapManager*/, const Record& /*record*/) {
  // SurfaceRecord (and any future record type without isHeapBacked)
  // hits this default — no heap accounting needed.
}

void releaseHeapIfBacked(HeapManager* heapManager, const BufferRecord& record) {
  if (!heapManager) {
    return;
  }
  if (!record.renameRing.empty()) {
    const u64 recordSeq = record.lastUsedSeqId.load();
    for (const auto& entry : record.renameRing) {
      if (entry.isHeapBacked && entry.heap.handle != 0) {
        heapManager->releaseHeapMember(entry.heap.handle,
                                       std::max(entry.lastUsedSeqId.load(), recordSeq));
      }
    }
    return;
  }
  if (record.isHeapBacked && record.heap.handle != 0) {
    heapManager->releaseHeapMember(record.heap.handle, record.lastUsedSeqId);
  }
}

void releaseHeapIfBacked(HeapManager* heapManager, const TextureRecord& record) {
  if (heapManager && record.isHeapBacked && record.heap.handle != 0) {
    heapManager->releaseHeapMember(record.heap.handle, record.lastUsedSeqId);
  }
}

template <typename Record>
void untrackRecordResidency(ResidencySetTracker* /*residencySet*/,
                            const Record& /*record*/) noexcept {}

void untrackRecordResidency(ResidencySetTracker* residencySet,
                            const BufferRecord& record) noexcept {
  if (!residencySet) {
    return;
  }
  if (record.renameRing.empty()) {
    if (!record.isHeapBacked && record.buffer) {
      residencySet->removeAllocation(record.buffer.handle);
    }
    return;
  }
  // Deduplicate MTLBuffer handles so single-page packed direct rings only
  // untrack their shared backing buffer once, skipping heap-backed slots
  // whose owning MTLHeap is tracked separately by HeapManager.
  std::array<u64, 32> seenHandles{};
  std::size_t seenCount = 0u;
  for (const auto& entry : record.renameRing) {
    if (entry.isHeapBacked || !entry.buffer) continue;
    const u64 h = entry.buffer.handle;
    bool duplicate = false;
    for (std::size_t i = 0u; i < seenCount; ++i) {
      if (seenHandles[i] == h) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) continue;
    if (seenCount < seenHandles.size()) {
      seenHandles[seenCount++] = h;
    }
    residencySet->removeAllocation(h);
  }
}

void untrackRecordResidency(ResidencySetTracker* residencySet,
                            const TextureRecord& record) noexcept {
  if (!residencySet) {
    return;
  }
  if (!record.isHeapBacked && record.texture) {
    residencySet->removeAllocation(record.texture.handle);
  }
  if (record.shaderReadTexture) {
    residencySet->removeAllocation(record.shaderReadTexture.handle);
  }
  if (record.srgbShaderReadTexture) {
    residencySet->removeAllocation(record.srgbShaderReadTexture.handle);
  }
}

void untrackRecordResidency(ResidencySetTracker* residencySet,
                            const SurfaceRecord& record) noexcept {
  if (!residencySet) {
    return;
  }
  if (record.texture && !record.isMemoryless && !record.aliasTexture) {
    residencySet->removeAllocation(record.texture.handle);
  }
  if (record.srgbTexture && !record.isMemoryless) {
    residencySet->removeAllocation(record.srgbTexture.handle);
  }
  if (record.resolveTexture) {
    residencySet->removeAllocation(record.resolveTexture.handle);
  }
  if (record.srgbResolveTexture) {
    residencySet->removeAllocation(record.srgbResolveTexture.handle);
  }
  if (record.planeTexture1) {
    residencySet->removeAllocation(record.planeTexture1.handle);
  }
  if (record.planeTexture2) {
    residencySet->removeAllocation(record.planeTexture2.handle);
  }
}

void releaseRecordMachPort(const BufferRecord&) noexcept {}
void releaseRecordMachPort(const SurfaceRecord&) noexcept {}
void releaseRecordMachPort(const TextureRecord& record) noexcept {
#if defined(__APPLE__)
  if (record.sharedMachPort != 0u) {
    mach_port_deallocate(mach_task_self(), static_cast<mach_port_t>(record.sharedMachPort));
  }
#else
  (void)record;
#endif
}

template <typename Arena>
void reclaimArenaPending(Arena& arena, u64 completedSeqId, HeapManager* heapManager,
                         ResidencySetTracker* residencySet,
                         u64 replayCompletedWaterline = ~u64{0u}) {
  arena.reclaimTrackedPending(
      completedSeqId,
      [heapManager, residencySet, completedSeqId](const auto& record) {
        (void)completedSeqId;
        DXMT9_ASSERT(record.lastUsedSeqId <= completedSeqId);
        untrackRecordResidency(residencySet, record);
        releaseRecordMachPort(record);
        releaseHeapIfBacked(heapManager, record);
      },
      replayCompletedWaterline);
}
}  // namespace

void Pool::noteTrimmableRenameBuffer(u64 handleValue) {
  std::lock_guard lock(trimmableRenameMutex_);
  if (std::find(trimmableRenameHandles_.begin(), trimmableRenameHandles_.end(), handleValue) ==
      trimmableRenameHandles_.end()) {
    trimmableRenameHandles_.push_back(handleValue);
    hasTrimmableRenameBuffers_.store(true, std::memory_order_release);
  }
}

std::uint32_t Pool::trimIdleRenameRings(u64 completedSeqId, u64 ttlSeqs) {
  std::vector<u64> candidates;
  {
    std::lock_guard lock(trimmableRenameMutex_);
    if (trimmableRenameHandles_.empty()) {
      hasTrimmableRenameBuffers_.store(false, std::memory_order_release);
      return 0u;
    }
    candidates = trimmableRenameHandles_;
  }
  std::uint32_t totalTrimmed = 0u;
  std::vector<u64> stillOverMin;
  stillOverMin.reserve(candidates.size());
  for (const u64 handleValue : candidates) {
    bool keepTracking = false;
    bufferArena_.update(handleValue, [&](BufferRecord& record) {
      if (record.directRingSlabCount != 0u || record.renameRing.size() <= kRenameRingKeepMinSlots) {
        return;
      }
      std::array<RenameSlotMeta, 32> stackMeta{};
      std::vector<RenameSlotMeta> heapMeta;
      const std::size_t ringSize = record.renameRing.size();
      std::span<RenameSlotMeta> metaSpan;
      if (ringSize <= stackMeta.size()) {
        metaSpan = std::span<RenameSlotMeta>(stackMeta.data(), ringSize);
      } else {
        heapMeta.resize(ringSize);
        metaSpan = heapMeta;
      }
      const u64 replayCompleted = replayWaterline_.completedWaterline();
      for (std::size_t i = 0u; i < ringSize; ++i) {
        metaSpan[i] = RenameSlotMeta{
            .lastUsedSeqId = record.renameRing[i].lastUsedSeqId,
            .replayResident = record.renameRing[i].replayResident(replayCompleted),
        };
      }
      const std::uint32_t trimCount =
          computeRenameRingTrimCount(metaSpan, record.renameActiveIndex, record.directRingSlabCount,
                                     completedSeqId, kRenameRingKeepMinSlots, ttlSeqs);
      for (std::uint32_t t = 0u; t < trimCount; ++t) {
        auto& tail = record.renameRing.back();
        if (tail.isHeapBacked && tail.heap.handle != 0u) {
          heapManager_.releaseHeapMember(tail.heap.handle, tail.lastUsedSeqId.load());
        } else if (residencySet_ && tail.buffer) {
          const u64 tailHandle = tail.buffer.handle;
          bool stillUsedByEarlier = false;
          for (std::size_t i = 0u; i + 1u < record.renameRing.size(); ++i) {
            if (!record.renameRing[i].isHeapBacked && record.renameRing[i].buffer &&
                record.renameRing[i].buffer.handle == tailHandle) {
              stillUsedByEarlier = true;
              break;
            }
          }
          if (!stillUsedByEarlier) {
            residencySet_->removeAllocation(tailHandle);
          }
        }
        record.renameRing.pop_back();
        ++totalTrimmed;
      }
      keepTracking = record.renameRing.size() > kRenameRingKeepMinSlots;
    });
    if (keepTracking) {
      stillOverMin.push_back(handleValue);
    }
  }
  {
    std::lock_guard lock(trimmableRenameMutex_);
    std::erase_if(trimmableRenameHandles_, [&](u64 h) {
      const bool wasCandidate =
          std::find(candidates.begin(), candidates.end(), h) != candidates.end();
      if (!wasCandidate) return false;
      return std::find(stillOverMin.begin(), stillOverMin.end(), h) == stillOverMin.end();
    });
    hasTrimmableRenameBuffers_.store(!trimmableRenameHandles_.empty(), std::memory_order_release);
  }
  return totalTrimmed;
}

void Pool::reclaimCompleted(u64 completedSeqId) {
  freshAllocBytesSinceReclaim_.store(0u, std::memory_order_relaxed);
  if (hasRetiredTextures_.load(std::memory_order_acquire)) {
    std::lock_guard lock(retiredTexturesMutex_);
    if (!retiredTextures_.empty()) {
      std::erase_if(retiredTextures_, [completedSeqId](const RetiredTexture& rt) {
        return rt.lastUsedSeqId <= completedSeqId;
      });
    }
    if (retiredTextures_.empty()) {
      hasRetiredTextures_.store(false, std::memory_order_release);
    }
  }
  const u64 replayCompleted = replayWaterline_.completedWaterline();
  if (hasTrimmableRenameBuffers_.load(std::memory_order_acquire)) {
    const u64 nextSeq = nextRenameTrimSeq_.load(std::memory_order_relaxed);
    if (completedSeqId >= nextSeq) {
      nextRenameTrimSeq_.store(completedSeqId + 64u, std::memory_order_relaxed);
      (void)trimIdleRenameRings(completedSeqId);
    }
  }
  if (bufferArena_.hasPendingDestroy() || textureArena_.hasPendingDestroy() ||
      surfaceArena_.hasPendingDestroy()) {
    reclaimArenaPending(bufferArena_, completedSeqId, &heapManager_, residencySet_,
                        replayCompleted);
    reclaimArenaPending(textureArena_, completedSeqId, &heapManager_, residencySet_);
    reclaimArenaPending(surfaceArena_, completedSeqId, nullptr, residencySet_);
  }
  // R-BACK-14.4 / 14.5 — retire heap instances whose live-member count
  // reached zero AND whose final member's lastUsedSeqId has been
  // GPU-completed. Each retirement bumps `heap_compaction_count`.
  heapManager_.retireFreedHeaps(completedSeqId);
}

void Pool::purgeAll() noexcept {
  {
    std::lock_guard lock(retiredTexturesMutex_);
    retiredTextures_.clear();
    hasRetiredTextures_.store(false, std::memory_order_release);
  }
  std::array<metal_base::MtlBufferHandle, kReadbackStagingMaxSlots> droppedStaging{};
  std::size_t droppedStagingCount = 0u;
  {
    std::lock_guard lock(readbackStagingMutex_);
    ReadbackStagingPoolTable::SlotIndexList occupied{};
    readbackStagingTable_.purgeAll(occupied);
    for (std::uint32_t i = 0u; i < occupied.count; ++i) {
      const std::uint32_t idx = occupied.items[i];
      if (idx < readbackStagingBackings_.size()) {
        if (readbackStagingBackings_[idx].buffer && droppedStagingCount < droppedStaging.size()) {
          droppedStaging[droppedStagingCount++] = std::move(readbackStagingBackings_[idx].buffer);
        }
        readbackStagingBackings_[idx] = {};
      }
    }
    hasRetiredReadbackStaging_.store(false, std::memory_order_release);
  }
  for (std::size_t i = 0u; i < droppedStagingCount; ++i) {
    if (residencySet_ && droppedStaging[i]) {
      residencySet_->removeAllocation(droppedStaging[i].handle);
    }
    droppedStaging[i].reset();
  }
  {
    std::lock_guard lock(trimmableRenameMutex_);
    trimmableRenameHandles_.clear();
    hasTrimmableRenameBuffers_.store(false, std::memory_order_release);
  }
  freshAllocBytesSinceReclaim_.store(0u, std::memory_order_relaxed);
  bufferArena_.clear(
      [&](const BufferRecord& record) { untrackRecordResidency(residencySet_, record); });
  textureArena_.clear([&](const TextureRecord& record) {
    untrackRecordResidency(residencySet_, record);
    releaseRecordMachPort(record);
  });
  surfaceArena_.clear(
      [&](const SurfaceRecord& record) { untrackRecordResidency(residencySet_, record); });
  heapManager_.purgeAll();
}

Pool::ReadbackStagingLease Pool::acquireReadbackStagingBuffer(metal_base::MtlDeviceRef device,
                                                              u64 requestedBytes,
                                                              u64 metal4CompletedSeq) {
  if (!device || requestedBytes == 0u || requestedBytes > std::numeric_limits<std::size_t>::max()) {
    return {};
  }
  ReadbackStagingPoolTable::AcquirePlan plan{};
  metal_base::MtlBufferHandle reuseBuf{};
  void* reuseContents = nullptr;
  u64 reuseCap = 0u;
  std::array<metal_base::MtlBufferHandle, kReadbackStagingMaxSlots> dropped{};
  std::size_t droppedCount = 0u;
  {
    std::lock_guard lock(readbackStagingMutex_);
    plan = readbackStagingTable_.planAcquire(requestedBytes, metal4CompletedSeq);
    for (std::uint32_t i = 0u; i < plan.reclaimedSlots.count; ++i) {
      const std::uint32_t idx = plan.reclaimedSlots.items[i];
      if (idx < readbackStagingBackings_.size()) {
        if (readbackStagingBackings_[idx].buffer && droppedCount < dropped.size()) {
          dropped[droppedCount++] = std::move(readbackStagingBackings_[idx].buffer);
        }
        readbackStagingBackings_[idx] = {};
      }
    }
    for (std::uint32_t i = 0u; i < plan.evictedSlots.count; ++i) {
      const std::uint32_t idx = plan.evictedSlots.items[i];
      if (idx < readbackStagingBackings_.size()) {
        if (readbackStagingBackings_[idx].buffer && droppedCount < dropped.size()) {
          dropped[droppedCount++] = std::move(readbackStagingBackings_[idx].buffer);
        }
        readbackStagingBackings_[idx] = {};
      }
    }
    hasRetiredReadbackStaging_.store(readbackStagingTable_.hasRetired(), std::memory_order_release);
    if (plan.kind == ReadbackStagingAcquireKind::ReuseSlot &&
        plan.slotIndex < readbackStagingBackings_.size()) {
      auto& backing = readbackStagingBackings_[plan.slotIndex];
      reuseBuf = backing.buffer;
      reuseContents = backing.contents;
      reuseCap = backing.capacityBytes;
    }
  }
  for (std::size_t i = 0u; i < droppedCount; ++i) {
    if (residencySet_ && dropped[i]) {
      residencySet_->removeAllocation(dropped[i].handle);
    }
    dropped[i].reset();
  }

  if (plan.kind == ReadbackStagingAcquireKind::ReuseSlot) {
    if (!reuseBuf || !reuseContents) {
      releaseReadbackStagingBuffer(plan.slotIndex, 0u, true);
      return {};
    }
    return ReadbackStagingLease(this, std::move(reuseBuf), reuseContents, reuseCap, plan.slotIndex,
                                /*pooled=*/true);
  }

  if (plan.kind == ReadbackStagingAcquireKind::AllocateSlot) {
    void* ptr = nullptr;
    auto buf = metal_direct::newBufferDirect(
        device, static_cast<std::size_t>(plan.bucketBytes),
        MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked, &ptr);
    if (!buf || !ptr) {
      std::lock_guard lock(readbackStagingMutex_);
      readbackStagingTable_.abortAllocation(plan.slotIndex);
      hasRetiredReadbackStaging_.store(readbackStagingTable_.hasRetired(),
                                       std::memory_order_release);
      return {};
    }
    perf::countMetalBuffer(static_cast<std::size_t>(plan.bucketBytes));
    if (residencySet_) {
      residencySet_->addAllocation(buf.handle);
    }
    bool installed = false;
    {
      std::lock_guard lock(readbackStagingMutex_);
      if (plan.slotIndex < readbackStagingBackings_.size() &&
          readbackStagingTable_.slotState(plan.slotIndex) == ReadbackStagingSlotState::CheckedOut) {
        readbackStagingBackings_[plan.slotIndex] = ReadbackStagingBacking{
            .buffer = buf,
            .contents = ptr,
            .capacityBytes = plan.bucketBytes,
        };
        installed = true;
      }
    }
    if (!installed) {
      if (residencySet_) {
        residencySet_->removeAllocation(buf.handle);
      }
      buf.reset();
      return {};
    }
    return ReadbackStagingLease(this, std::move(buf), ptr, plan.bucketBytes, plan.slotIndex,
                                /*pooled=*/true);
  }

  void* ptr = nullptr;
  auto transientBuf = metal_direct::newBufferDirect(
      device, static_cast<std::size_t>(requestedBytes),
      MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked, &ptr);
  if (!transientBuf || !ptr) {
    return {};
  }
  perf::countMetalBuffer(static_cast<std::size_t>(requestedBytes));
  return ReadbackStagingLease(this, std::move(transientBuf), ptr, requestedBytes, 0u,
                              /*pooled=*/false);
}

void Pool::releaseReadbackStagingBuffer(u32 slotIndex, u64 submittedSeq,
                                        bool gpuCompleted) noexcept {
  std::lock_guard lock(readbackStagingMutex_);
  readbackStagingTable_.release(slotIndex, submittedSeq, gpuCompleted);
  hasRetiredReadbackStaging_.store(readbackStagingTable_.hasRetired(), std::memory_order_release);
}

void Pool::reclaimRetiredReadbackStaging(u64 metal4CompletedSeq) noexcept {
  if (!hasRetiredReadbackStaging_.load(std::memory_order_acquire)) {
    return;
  }
  std::array<metal_base::MtlBufferHandle, kReadbackStagingMaxSlots> dropped{};
  std::size_t droppedCount = 0u;
  {
    std::lock_guard lock(readbackStagingMutex_);
    ReadbackStagingPoolTable::SlotIndexList reclaimed{};
    readbackStagingTable_.reclaimRetired(metal4CompletedSeq, reclaimed);
    for (std::uint32_t i = 0u; i < reclaimed.count; ++i) {
      const std::uint32_t idx = reclaimed.items[i];
      if (idx < readbackStagingBackings_.size()) {
        if (readbackStagingBackings_[idx].buffer && droppedCount < dropped.size()) {
          dropped[droppedCount++] = std::move(readbackStagingBackings_[idx].buffer);
        }
        readbackStagingBackings_[idx] = {};
      }
    }
    hasRetiredReadbackStaging_.store(readbackStagingTable_.hasRetired(), std::memory_order_release);
  }
  for (std::size_t i = 0u; i < droppedCount; ++i) {
    if (residencySet_ && dropped[i]) {
      residencySet_->removeAllocation(dropped[i].handle);
    }
    dropped[i].reset();
  }
}

ReadbackStagingPoolStats Pool::readbackStagingPoolStatsForTest() const noexcept {
  std::lock_guard lock(readbackStagingMutex_);
  return readbackStagingTable_.stats();
}

bool Pool::markBufferDestroyAndGc(u64 handleValue, u64 completedSeqId) {
  bool heapRetired = false;
  const u64 replayCompleted = replayWaterline_.completedWaterline();
  const bool found = bufferArena_.markDestroyAndTryReclaim(
      handleValue, completedSeqId,
      [&](const BufferRecord& record) {
        if (record.isHeapBacked && record.heap.handle != 0) {
          heapRetired = true;
        }
        for (const auto& entry : record.renameRing) {
          if (entry.isHeapBacked && entry.heap.handle != 0) {
            heapRetired = true;
            break;
          }
        }
        untrackRecordResidency(residencySet_, record);
        releaseRecordMachPort(record);
        releaseHeapIfBacked(&heapManager_, record);
      },
      nullptr, replayCompleted);
  if (!found) {
    return false;
  }
  if (bufferArena_.hasPendingDestroy() || textureArena_.hasPendingDestroy() ||
      surfaceArena_.hasPendingDestroy()) {
    reclaimCompleted(completedSeqId);
  } else if (heapRetired) {
    heapManager_.retireFreedHeaps(completedSeqId);
  }
  return true;
}

bool Pool::markTextureDestroyAndGc(u64 handleValue, u64 completedSeqId) {
  bool heapRetired = false;
  const bool found = textureArena_.markDestroyAndTryReclaim(
      handleValue, completedSeqId, [&](const TextureRecord& record) {
        if (record.isHeapBacked && record.heap.handle != 0) {
          heapRetired = true;
        }
        untrackRecordResidency(residencySet_, record);
        releaseRecordMachPort(record);
        releaseHeapIfBacked(&heapManager_, record);
      });
  if (!found) {
    return false;
  }
  if (bufferArena_.hasPendingDestroy() || textureArena_.hasPendingDestroy() ||
      surfaceArena_.hasPendingDestroy()) {
    reclaimCompleted(completedSeqId);
  } else if (heapRetired) {
    heapManager_.retireFreedHeaps(completedSeqId);
  }
  return true;
}

bool Pool::markSurfaceDestroyAndGc(u64 handleValue, u64 completedSeqId) {
  const bool found = surfaceArena_.markDestroyAndTryReclaim(
      handleValue, completedSeqId,
      [&](const SurfaceRecord& record) { untrackRecordResidency(residencySet_, record); });
  if (!found) {
    return false;
  }
  if (bufferArena_.hasPendingDestroy() || textureArena_.hasPendingDestroy() ||
      surfaceArena_.hasPendingDestroy()) {
    reclaimCompleted(completedSeqId);
  }
  return true;
}

}  // namespace dxmt9::resources
