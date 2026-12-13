#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_resource_pool.hpp"

#include "dxmt9/assert.hpp"
#include "dxmt9_buffer_rename_ring.hpp"
#include "../perf/dxmt9_debug_trace.hpp"
#include "../metal_base/dxmt9_format_convert.hpp"
#include "../metal_base/dxmt9_metal_direct.hpp"
#include "../metal_base/dxmt9_metal_labels.hpp"
#include "../perf/dxmt9_perf_counters.hpp"
#include "../perf/dxmt9_queue.hpp"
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

bool dynamicBufferRenameEnabled() noexcept {
  return true;
}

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
struct TextureSubresource {
  u32 mipLevel = 0;
  u32 slice = 0;
  bool valid = true;
};

TextureSubresource decodeTextureSubresource(const core::TextureDesc& desc, u32 subresource) {
  const u32 mipLevels = std::max(1u, desc.levels);
  if (desc.type == core::TextureType::Cube) {
    const u32 slice = subresource / mipLevels;
    if (slice >= 6u) {
      return {.mipLevel = 0, .slice = 0, .valid = false};
    }
    return {.mipLevel = subresource % mipLevels, .slice = slice, .valid = true};
  }
  if (subresource >= mipLevels) {
    return {.mipLevel = 0, .slice = 0, .valid = false};
  }
  return {.mipLevel = subresource, .slice = 0, .valid = true};
}

bool shouldTraceResourceHandle(core::Handle handle) {
  return core::metalqueue::queueTraceEnabled() || dxmt9::debug::shouldTraceTexture(handle);
}

void traceTextureCreate(core::TextureHandle handle, const core::TextureDesc& desc,
                        bool hasMetalTexture, bool needsStagingBlit, bool isManagedDiscrete) {
  if (!shouldTraceResourceHandle(handle)) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-resource] texture create handle=0x" << std::hex << handle.value << std::dec
      << " size=" << desc.width << "x" << desc.height << "x" << desc.depth
      << " levels=" << desc.levels << " usage=0x" << std::hex << static_cast<u32>(desc.usage)
      << std::dec << " fmt=" << static_cast<u32>(desc.format)
      << " pool=" << static_cast<u32>(desc.pool) << " type=" << static_cast<u32>(desc.type)
      << " metal=" << (hasMetalTexture ? 1 : 0) << " staging_blit=" << (needsStagingBlit ? 1 : 0)
      << " managed_discrete=" << (isManagedDiscrete ? 1 : 0);
  core::metalqueue::emitTextureTraceLine(out.str());
}

void traceSurfaceCreate(core::SurfaceHandle handle, const core::SurfaceDesc& desc,
                        bool hasMetalTexture) {
  if (!core::metalqueue::queueTraceEnabled()) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-resource] surface create handle=0x" << std::hex << handle.value << std::dec
      << " size=" << desc.width << "x" << desc.height << " usage=0x" << std::hex
      << static_cast<u32>(desc.usage) << std::dec << " fmt=" << static_cast<u32>(desc.format)
      << " pool=" << static_cast<u32>(desc.pool)
      << " msaa=" << static_cast<u32>(desc.multiSampleType)
      << " metal=" << (hasMetalTexture ? 1 : 0);
  core::metalqueue::emitTextureTraceLine(out.str());
}

void traceSurfaceAlias(core::SurfaceHandle handle, core::TextureHandle texture, u32 subresource,
                       TextureSubresource decoded, const core::SurfaceDesc& desc,
                       bool usedParentTexture, bool hasMetalTexture) {
  if (!shouldTraceResourceHandle(texture)) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-resource] surface alias handle=0x" << std::hex << handle.value << " texture=0x"
      << texture.value << std::dec << " subresource=" << subresource << " mip=" << decoded.mipLevel
      << " slice=" << decoded.slice << " size=" << desc.width << "x" << desc.height << " usage=0x"
      << std::hex << static_cast<u32>(desc.usage) << std::dec
      << " fmt=" << static_cast<u32>(desc.format) << " parent=" << (usedParentTexture ? 1 : 0)
      << " metal=" << (hasMetalTexture ? 1 : 0);
  core::metalqueue::emitTextureTraceLine(out.str());
}

// R-BACK-14.4 — heap-backed records propagate their last-used seqId
// back to HeapManager before the WMT::Reference releases the
// suballocation. Surfaces never live on a heap (RT/DS attachments
// always allocate direct per R-BACK-14.2), so the surface overload
// is a no-op.
template <typename Record>
void releaseHeapIfBacked(HeapManager* /*heapManager*/, const Record& /*record*/) {
  // SurfaceRecord (and any future record type without isHeapBacked)
  // hits this default — no heap accounting needed.
}

void releaseHeapIfBacked(HeapManager* heapManager, const BufferRecord& record) {
  if (heapManager && record.isHeapBacked && record.heap.handle != 0) {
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
  if (!residencySet || record.isHeapBacked) {
    return;
  }
  if (record.renameRing.empty()) {
    if (record.buffer) {
      residencySet->removeAllocation(record.buffer.handle);
    }
    return;
  }
  // Deduplicate MTLBuffer handles so single-page packed direct rings only
  // untrack their shared backing buffer once.
  std::array<u64, 32> seenHandles{};
  std::size_t seenCount = 0u;
  for (const auto& entry : record.renameRing) {
    if (!entry.buffer) continue;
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
  if (record.texture && !record.isMemoryless) {
    residencySet->removeAllocation(record.texture.handle);
  }
  if (record.resolveTexture) {
    residencySet->removeAllocation(record.resolveTexture.handle);
  }
}

template <typename Arena>
void reclaimArenaPending(Arena& arena, u64 completedSeqId, HeapManager* heapManager,
                         ResidencySetTracker* residencySet) {
  arena.reclaimTrackedPending(completedSeqId,
                              [heapManager, residencySet, completedSeqId](const auto& record) {
                                (void)completedSeqId;
                                DXMT_ASSERT(record.lastUsedSeqId <= completedSeqId);
                                untrackRecordResidency(residencySet, record);
                                releaseHeapIfBacked(heapManager, record);
                              });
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
      if (record.directRingSlabCount != 0u ||
          record.renameRing.size() <= kRenameRingKeepMinSlots) {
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
      for (std::size_t i = 0u; i < ringSize; ++i) {
        metaSpan[i] = RenameSlotMeta{
            .lastUsedSeqId = record.renameRing[i].lastUsedSeqId,
            .replayResident = record.renameRing[i].replayResident(),
        };
      }
      const std::uint32_t trimCount = computeRenameRingTrimCount(
          metaSpan, record.renameActiveIndex, record.directRingSlabCount, completedSeqId,
          kRenameRingKeepMinSlots, ttlSeqs);
      for (std::uint32_t t = 0u; t < trimCount; ++t) {
        auto& tail = record.renameRing.back();
        if (residencySet_ && tail.buffer && !record.isHeapBacked) {
          const u64 tailHandle = tail.buffer.handle;
          bool stillUsedByEarlier = false;
          for (std::size_t i = 0u; i + 1u < record.renameRing.size(); ++i) {
            if (record.renameRing[i].buffer && record.renameRing[i].buffer.handle == tailHandle) {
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
      const bool wasCandidate = std::find(candidates.begin(), candidates.end(), h) != candidates.end();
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
  if (hasRetiredBuffers_.load(std::memory_order_acquire)) {
    std::lock_guard lock(retiredBuffersMutex_);
    if (!retiredBuffers_.empty()) {
      std::erase_if(retiredBuffers_, [this, completedSeqId](const RetiredBuffer& rb) {
        if (rb.lastUsedSeqId > completedSeqId) return false;
        if (rb.removeResidency && residencySet_ && rb.buffer) {
          residencySet_->removeAllocation(rb.buffer.handle);
        }
        return true;
      });
    }
    if (retiredBuffers_.empty()) {
      hasRetiredBuffers_.store(false, std::memory_order_release);
    }
  }
  if (hasTrimmableRenameBuffers_.load(std::memory_order_acquire)) {
    const u64 nextSeq = nextRenameTrimSeq_.load(std::memory_order_relaxed);
    if (completedSeqId >= nextSeq) {
      nextRenameTrimSeq_.store(completedSeqId + 64u, std::memory_order_relaxed);
      (void)trimIdleRenameRings(completedSeqId);
    }
  }
  if (bufferArena_.hasPendingDestroy() || textureArena_.hasPendingDestroy() ||
      surfaceArena_.hasPendingDestroy()) {
    reclaimArenaPending(bufferArena_, completedSeqId, &heapManager_, residencySet_);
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
  {
    std::lock_guard lock(retiredBuffersMutex_);
    for (const auto& rb : retiredBuffers_) {
      if (rb.removeResidency && residencySet_ && rb.buffer) {
        residencySet_->removeAllocation(rb.buffer.handle);
      }
    }
    retiredBuffers_.clear();
    hasRetiredBuffers_.store(false, std::memory_order_release);
  }
  {
    std::lock_guard lock(trimmableRenameMutex_);
    trimmableRenameHandles_.clear();
    hasTrimmableRenameBuffers_.store(false, std::memory_order_release);
  }
  freshAllocBytesSinceReclaim_.store(0u, std::memory_order_relaxed);
  bufferArena_.clear(
      [&](const BufferRecord& record) { untrackRecordResidency(residencySet_, record); });
  textureArena_.clear(
      [&](const TextureRecord& record) { untrackRecordResidency(residencySet_, record); });
  surfaceArena_.clear(
      [&](const SurfaceRecord& record) { untrackRecordResidency(residencySet_, record); });
  heapManager_.purgeAll();
}

bool Pool::markBufferDestroyAndGc(u64 handleValue, u64 completedSeqId) {
  bool heapRetired = false;
  const bool found = bufferArena_.markDestroyAndTryReclaim(
      handleValue, completedSeqId, [&](const BufferRecord& record) {
        if (record.isHeapBacked && record.heap.handle != 0) {
          heapRetired = true;
        }
        untrackRecordResidency(residencySet_, record);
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

bool Pool::markTextureDestroyAndGc(u64 handleValue, u64 completedSeqId) {
  bool heapRetired = false;
  const bool found = textureArena_.markDestroyAndTryReclaim(
      handleValue, completedSeqId, [&](const TextureRecord& record) {
        if (record.isHeapBacked && record.heap.handle != 0) {
          heapRetired = true;
        }
        untrackRecordResidency(residencySet_, record);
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

core::BufferHandle Pool::createBuffer(WMT::Device device, const core::BufferDesc& desc) {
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
    WMTBufferInfo info{};
    constexpr u64 kUmaRemapPageBytes = 16384u;
    const bool wantsPageAlignedUma =
        (record.isManagedVersioned && desc.size > 0u) ||
        (record.isDynamicRename && desc.size >= 256u && desc.size <= 4u * 1024u * 1024u);
    info.length = wantsPageAlignedUma
                      ? ((desc.size + kUmaRemapPageBytes - 1u) & ~(kUmaRemapPageBytes - 1u))
                      : desc.size;
    info.options = static_cast<WMTResourceOptions>(WMTResourceStorageModeShared |
                                                   WMTResourceHazardTrackingModeUntracked);
    {
      if (const auto family = heapManager_.classifyBuffer(info.length, desc.pool, desc.usage)) {
        WMT::Heap heap{};
        void* heapContents = nullptr;
        auto heapBuf =
            heapManager_.allocBuffer(*family, info.length, info.options, heap, &heapContents);
        if (heapBuf) {
          record.buffer = std::move(heapBuf);
          record.isHeapBacked = true;
          record.heap = heap;
          record.contents = heapContents;
          perf::countMetalBuffer(static_cast<std::size_t>(info.length));
        } else {
          perf::countHeapDirectFallback();
        }
      }
    }
    if (!record.buffer) {
      record.buffer = metal_direct::newBufferDirect(
          device, info.length, static_cast<MTLResourceOptions>(info.options), &record.contents);
      if (record.buffer) {
        perf::countMetalBuffer(static_cast<std::size_t>(info.length));
      }
    }
    if (record.buffer) {
      record.gpuAddress = metal_direct::bufferGpuAddress(WMT::Buffer{record.buffer.handle});
    }
    if (record.hasVersionedBacking()) {
      BufferRenameRingEntry entry;
      entry.buffer = record.buffer;
      entry.contents = record.contents;
      entry.gpuAddress = record.gpuAddress;
      entry.allocatedBytes = info.length;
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
    static const bool kResourceLabels = []() noexcept {
      const char* cap = std::getenv("DXMT_METAL_CAPTURE_DESTINATION");
      const char* dbg = std::getenv("MTL_DEBUG_LAYER");
      const char* tr = std::getenv("DXMT_TRACE_RENDER");
      return (cap && cap[0] != '\0') || (dbg && dbg[0] != '\0' && std::strcmp(dbg, "0") != 0) ||
             (tr && tr[0] != '\0' && std::strcmp(tr, "0") != 0) ||
             util::shouldLog(util::LogLevel::Debug);
    }();
    if (kResourceLabels) {
      @autoreleasepool {
        [metal_direct::mtlBuffer(WMT::Buffer{stored->buffer.handle})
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

core::TextureHandle Pool::createTexture(WMT::Device device, const core::BackendLimits& limits,
                                        const core::TextureDesc& desc) {
  TextureRecord record;
  record.desc = desc;
  record.physicalMipLevels = physicalTextureMipLevelCount(desc);
  // R-BACK-5.7 / R-BACK-5.10: every pool — including SYSTEMMEM and
  // SCRATCH — gets a Shared-mode Metal texture backing. SYSTEMMEM in
  // particular is the standard D3D9 staging path: app does
  // `CreateTexture(SYSTEMMEM)` → `LockRect/Unlock` → `UpdateTexture(sysmem,
  // default)`. UpdateTexture funnels into `submitSurfaceCopy`, which
  // does a GPU blit between two Metal textures and early-returns if
  // either side is null. Skipping the SYSTEMMEM Metal allocation here
  // (the previous behavior) silently dropped every UpdateTexture upload,
  // leaving the destination DEFAULT texture uninitialized — visible as
  // black/garbage triangles in conf-d3d9-triangle and equivalent SDK
  // samples. `toResourceOptions` already returns Shared for SYSTEMMEM,
  // so the storage mode is correct on both unified and discrete devices.
  {
    const auto formatPolicy = convert::toFormatMetalPolicy(desc, limits);
    WMTTextureInfo info{};
    info.type = convert::toTextureType(desc.type, false);
    info.pixel_format = formatPolicy.pixelFormat;
    info.width = std::max(1u, desc.width);
    info.height = std::max(1u, desc.height);
    info.depth = std::max(1u, desc.depth);
    info.mipmap_level_count = record.physicalMipLevels;
    info.sample_count = 1;
    info.array_length = 1;
    // R-BACK-5.7: select storage mode from the cached unified-memory
    // probe. On Apple Silicon, MANAGED collapses to Shared (no staging);
    // on discrete, MANAGED becomes Managed (staging blit is wired up
    // below). Selection is one-shot at create time.
    const auto baseStorage = convert::toResourceOptions(desc.pool, desc.usage, hasUnifiedMemory_);
    info.options =
        desc.shared
            ? baseStorage
            : static_cast<WMTResourceOptions>(baseStorage | WMTResourceHazardTrackingModeUntracked);
    info.usage = formatPolicy.usage;
    // R-BACK-14.* — heap-eligibility probe. The footprint estimate uses
    // bytesPerPixel + width*height*depth (compressed-format rows are
    // tiny in absolute terms — well under the 64 KB threshold either
    // way), giving a portable upper bound for the per-mip-0 footprint
    // without consulting Metal. classifyTexture rejects RT/DS, Dynamic,
    // and footprints above kHeapEligibilityFootprintBytes; on a
    // discrete-memory device the MANAGED branch is also rejected
    // (Shared heap profile would mismatch).
    const auto bpp = core::bytesPerPixel(desc.format);
    const auto footprint =
        static_cast<std::uint64_t>(bpp) * static_cast<std::uint64_t>(info.width) *
        static_cast<std::uint64_t>(info.height) * static_cast<std::uint64_t>(info.depth);
    if (convert::formatNeedsShaderReadSwizzle(desc.format) && !formatPolicy.needsShaderReadView &&
        ((desc.usage & core::UsageRenderTarget) != 0 ||
         (desc.usage & core::UsageDepthStencil) != 0)) {
      perf::countTexturePixelFormatViewSuppressedRt(footprint);
    }
    if (const auto family = heapManager_.classifyTexture(footprint, desc.pool, desc.usage)) {
      WMT::Heap heap{};
      auto heapTex = heapManager_.allocTexture(*family, info, heap);
      if (heapTex) {
        record.texture = std::move(heapTex);
        record.isHeapBacked = true;
        record.heap = heap;
      } else {
        perf::countHeapDirectFallback();
      }
    }
    if (!record.texture) {
      record.texture = metal_direct::newTextureDirect(device, info);
    }
    const bool canShaderSample = (desc.pool != core::Pool::Scratch);
    const bool canSrgbSample =
        (desc.pool != core::Pool::Scratch && desc.pool != core::Pool::SystemMem);
    if (record.texture && canShaderSample && formatPolicy.needsShaderReadView) {
      record.shaderReadTexture = metal_direct::newTextureViewDirect(
          WMT::Texture{record.texture.handle}, info.pixel_format, info.type, 0,
          info.mipmap_level_count, 0, convert::toShaderReadViewSliceCount(desc.type),
          formatPolicy.shaderReadSwizzle);
    }
    if (record.texture && canSrgbSample && formatPolicy.supportsSrgbView) {
      record.srgbShaderReadTexture = metal_direct::newTextureViewDirect(
          WMT::Texture{record.texture.handle}, formatPolicy.srgbPixelFormat, info.type, 0,
          info.mipmap_level_count, 0, convert::toShaderReadViewSliceCount(desc.type),
          formatPolicy.needsShaderReadView
              ? formatPolicy.shaderReadSwizzle
              : WMTTextureSwizzleChannels{WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
                                          WMTTextureSwizzleBlue, WMTTextureSwizzleAlpha});
    }
    // Both Private and Managed (discrete) reach the texture through a
    // staging-blit upload path — for Private because the CPU cannot
    // directly write to it, for Managed-discrete because we must pump
    // bytes across the device-local-memory boundary once and have an
    // observable counter (`countManagedTextureUploadBlit`) for the
    // R-BACK-5.7 regression check (Apple Silicon must keep that counter
    // at 0). Shared storage uses `replaceRegion` directly — no blit.
    record.needsStagingBlit = (baseStorage == WMTResourceStorageModePrivate) ||
                              (baseStorage == WMTResourceStorageModeManaged);
    record.isManagedDiscrete = (baseStorage == WMTResourceStorageModeManaged);
    record.gpuResourceId = metal_direct::textureGpuResourceId(WMT::Texture{record.texture.handle});
    record.shaderReadGpuResourceId =
        metal_direct::textureGpuResourceId(WMT::Texture{record.shaderReadTexture.handle});
    record.srgbShaderReadGpuResourceId =
        metal_direct::textureGpuResourceId(WMT::Texture{record.srgbShaderReadTexture.handle});
  }
  const bool allocatedOnHeap = record.isHeapBacked;
  const obj_handle_t allocatedHeapHandle = record.heap.handle;
  const auto handle = textureArena_.insert(std::move(record));
  if (!handle) {
    if (allocatedOnHeap && allocatedHeapHandle != 0u) {
      heapManager_.releaseHeapMember(allocatedHeapHandle, 0);
    }
    return handle;
  }
  auto* stored = textureArena_.find(handle.value);
  static const bool kTexLabels = []() noexcept {
    const char* cap = std::getenv("DXMT_METAL_CAPTURE_DESTINATION");
    const char* dbg = std::getenv("MTL_DEBUG_LAYER");
    const char* tr = std::getenv("DXMT_TRACE_RENDER");
    return (cap && cap[0] != '\0') || (dbg && dbg[0] != '\0' && std::strcmp(dbg, "0") != 0) ||
           (tr && tr[0] != '\0' && std::strcmp(tr, "0") != 0) ||
           util::shouldLog(util::LogLevel::Debug);
  }();
  if (kTexLabels) {
    @autoreleasepool {
      if (stored && stored->texture) {
        [metal_direct::mtlTexture(WMT::Texture{stored->texture.handle})
            setLabel:[NSString stringWithFormat:@"pool_tex_h0x%llx_fmt%u_%ux%ux%u_l%u",
                                                static_cast<unsigned long long>(handle.value),
                                                static_cast<unsigned>(desc.format),
                                                std::max(1u, desc.width), std::max(1u, desc.height),
                                                std::max(1u, desc.depth),
                                                stored->physicalMipLevels]];
      }
      if (stored && stored->shaderReadTexture) {
        [metal_direct::mtlTexture(WMT::Texture{stored->shaderReadTexture.handle})
            setLabel:[NSString stringWithFormat:@"pool_tex_shader_view_h0x%llx_fmt%u",
                                                static_cast<unsigned long long>(handle.value),
                                                static_cast<unsigned>(desc.format)]];
      }
      if (stored && stored->srgbShaderReadTexture) {
        [metal_direct::mtlTexture(WMT::Texture{stored->srgbShaderReadTexture.handle})
            setLabel:[NSString stringWithFormat:@"pool_tex_srgb_shader_view_h0x%llx_fmt%u",
                                                static_cast<unsigned long long>(handle.value),
                                                static_cast<unsigned>(desc.format)]];
      }
    }
  }
  // HeapManager::allocTexture already incremented liveMembers atomically under
  // HeapManager::mutex_; non-heap textures register directly in residencySet_.
  if (stored && !stored->isHeapBacked && stored->texture && residencySet_) {
    residencySet_->addAllocation(stored->texture.handle);
  }
  if (stored && residencySet_) {
    if (stored->shaderReadTexture) {
      residencySet_->addAllocation(stored->shaderReadTexture.handle);
    }
    if (stored->srgbShaderReadTexture) {
      residencySet_->addAllocation(stored->srgbShaderReadTexture.handle);
    }
  }
  traceTextureCreate(handle, desc, stored && stored->texture,
                     stored ? stored->needsStagingBlit : false,
                     stored ? stored->isManagedDiscrete : false);
  return handle;
}

bool Pool::exportSharedTexture(core::TextureHandle handle, SharedTextureBacking& out) const {
  return textureArena_.inspect(handle.value, [&](const TextureRecord& record) {
    out.texture = record.texture;
    out.shaderReadTexture = record.shaderReadTexture;
    out.srgbShaderReadTexture = record.srgbShaderReadTexture;
    out.needsStagingBlit = record.needsStagingBlit;
    out.isManagedDiscrete = record.isManagedDiscrete;
  });
}

core::TextureHandle Pool::importSharedTexture(const core::TextureDesc& desc,
                                              const SharedTextureBacking& backing) {
  if (!backing.texture) {
    return {};
  }
  TextureRecord record;
  record.desc = desc;
  record.physicalMipLevels = physicalTextureMipLevelCount(desc);
  record.texture = backing.texture;
  record.shaderReadTexture = backing.shaderReadTexture;
  record.srgbShaderReadTexture = backing.srgbShaderReadTexture;
  record.needsStagingBlit = backing.needsStagingBlit;
  record.isManagedDiscrete = backing.isManagedDiscrete;
  record.gpuResourceId = metal_direct::textureGpuResourceId(WMT::Texture{record.texture.handle});
  record.shaderReadGpuResourceId =
      metal_direct::textureGpuResourceId(WMT::Texture{record.shaderReadTexture.handle});
  record.srgbShaderReadGpuResourceId =
      metal_direct::textureGpuResourceId(WMT::Texture{record.srgbShaderReadTexture.handle});
  const auto handle = textureArena_.insert(std::move(record));
  if (auto* stored = textureArena_.find(handle.value); stored && stored->texture) {
    @autoreleasepool {
      [metal_direct::mtlTexture(stored->texture)
          setLabel:[NSString stringWithFormat:@"pool_shared_tex_h0x%llx_fmt%u",
                                              static_cast<unsigned long long>(handle.value),
                                              static_cast<unsigned>(desc.format)]];
    }
    if (residencySet_) {
      residencySet_->addAllocation(stored->texture.handle);
      if (stored->shaderReadTexture) {
        residencySet_->addAllocation(stored->shaderReadTexture.handle);
      }
      if (stored->srgbShaderReadTexture) {
        residencySet_->addAllocation(stored->srgbShaderReadTexture.handle);
      }
    }
  }
  return handle;
}

core::SurfaceHandle Pool::createSurface(WMT::Device device, const core::BackendLimits& limits,
                                        const core::SurfaceDesc& desc) {
  SurfaceRecord record;
  record.desc = desc;
  // R-FORMAT-12: a D3DFMT_NULL render target is colorless — it has no
  // color storage. Allocate no Metal texture; the record exists only as a
  // zero-cost marker so SetRenderTarget can bind it and the render-pass
  // builder (dxmt9_render_pass_encoder.mm::beginRenderPass) omits its color
  // attachment, leaving the bound depth/stencil as the effective target.
  if (desc.format == core::Format::NullRt) {
    const auto handle = surfaceArena_.insert(std::move(record));
    traceSurfaceCreate(handle, desc, /*hasTexture=*/false);
    return handle;
  }
  // Surfaces match the texture storage policy (R-BACK-5.7): every pool
  // gets a Metal texture so `submitSurfaceCopy` can blit between any
  // pair, including SYSTEMMEM-side staging surfaces. Storage mode comes
  // from `toResourceOptions` — Shared for SYSTEMMEM/SCRATCH on every
  // device, so a CPU-driven `replaceRegion` works on Lock/Unlock.
  {
    const auto formatPolicy = convert::toFormatMetalPolicy(desc, limits);
    const uint32_t sc = std::max(1u, core::sampleCount(desc.multiSampleType));
    WMTTextureInfo info{};
    info.type = convert::toTextureType(core::TextureType::TwoD,
                                       desc.multiSampleType != core::MultiSampleType::None);
    info.pixel_format = formatPolicy.pixelFormat;
    info.width = std::max(1u, desc.width);
    info.height = std::max(1u, desc.height);
    info.depth = 1;
    info.mipmap_level_count = 1;
    info.sample_count = sc;
    info.array_length = 1;
    // Surfaces are RT/DS attachments; the storage mode is independent of
    // pool/usage and effectively always Private on every device. The
    // hasUnifiedMemory_ branch only matters for the MANAGED case which
    // surfaces never carry, but we pass the flag for symmetry with the
    // texture path so a future surface category change picks the right
    // mode automatically.
    const auto baseStorage = convert::toResourceOptions(desc.pool, desc.usage, hasUnifiedMemory_);
    info.options =
        desc.shared
            ? baseStorage
            : static_cast<WMTResourceOptions>(baseStorage | WMTResourceHazardTrackingModeUntracked);
    info.usage = formatPolicy.usage;
    const bool tbdrOpts = allowTbdrSurfaceOpts();
    const bool eligibleMemoryless = tbdrOpts && hasUnifiedMemory_ && supportsApple3_ &&
                                    desc.discardable && !desc.lockable && !desc.shared &&
                                    (desc.depthStencil || sc > 1u) &&
                                    baseStorage == WMTResourceStorageModePrivate;
    if (eligibleMemoryless) {
      WMTTextureInfo mlInfo = info;
      mlInfo.options = static_cast<WMTResourceOptions>(MTLResourceStorageModeMemoryless |
                                                       MTLResourceHazardTrackingModeUntracked);
      mlInfo.usage = WMTTextureUsageRenderTarget;
      record.texture = metal_direct::newTextureDirect(device, mlInfo);
      if (record.texture) {
        record.isMemoryless = true;
        memorylessSurfacesCreated_.fetch_add(1u, std::memory_order_relaxed);
      }
    }
    if (!record.texture) {
      record.texture = metal_direct::newTextureDirect(device, info);
      if (record.texture && formatPolicy.supportsSrgbView) {
        WMTTextureSwizzleChannels swizzle{WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
                                          WMTTextureSwizzleBlue, WMTTextureSwizzleAlpha};
        record.srgbTexture = metal_direct::newTextureViewDirect(
            WMT::Texture{record.texture.handle}, formatPolicy.srgbPixelFormat,
            static_cast<WMTTextureType>(
                [metal_direct::mtlTexture(WMT::Texture{record.texture.handle}) textureType]),
            0, 1, 0, 1, swizzle);
      }
    }
    if (sc > 1u && !desc.depthStencil) {
      WMTTextureInfo resolveInfo = info;
      resolveInfo.sample_count = 1;
      resolveInfo.type = WMTTextureType2D;
      resolveInfo.usage =
          static_cast<WMTTextureUsage>(WMTTextureUsageShaderRead | WMTTextureUsageRenderTarget);
      record.resolveTexture = metal_direct::newTextureDirect(device, resolveInfo);
    }
    record.undefinedAspectMask = (tbdrOpts && !desc.shared) ? 0x7u : 0u;
  }
  const auto handle = surfaceArena_.insert(std::move(record));
  auto* stored = surfaceArena_.find(handle.value);
  if (stored) {
    static const bool kSurfLabels = []() noexcept {
      const char* cap = std::getenv("DXMT_METAL_CAPTURE_DESTINATION");
      const char* dbg = std::getenv("MTL_DEBUG_LAYER");
      const char* tr = std::getenv("DXMT_TRACE_RENDER");
      return (cap && cap[0] != '\0') || (dbg && dbg[0] != '\0' && std::strcmp(dbg, "0") != 0) ||
             (tr && tr[0] != '\0' && std::strcmp(tr, "0") != 0) ||
             util::shouldLog(util::LogLevel::Debug);
    }();
    if (kSurfLabels) {
      @autoreleasepool {
        if (stored->texture) {
          [metal_direct::mtlTexture(WMT::Texture{stored->texture.handle})
              setLabel:[NSString
                           stringWithFormat:@"pool_rt_h0x%llx_fmt%u_%ux%u_msaa%u%s",
                                            static_cast<unsigned long long>(handle.value),
                                            static_cast<unsigned>(desc.format),
                                            std::max(1u, desc.width), std::max(1u, desc.height),
                                            std::max(1u, core::sampleCount(desc.multiSampleType)),
                                            stored->isMemoryless ? "_ml" : ""]];
        }
        if (stored->resolveTexture) {
          [metal_direct::mtlTexture(WMT::Texture{stored->resolveTexture.handle})
              setLabel:[NSString stringWithFormat:@"pool_rt_resolve_h0x%llx_fmt%u_%ux%u",
                                                  static_cast<unsigned long long>(handle.value),
                                                  static_cast<unsigned>(desc.format),
                                                  std::max(1u, desc.width),
                                                  std::max(1u, desc.height)]];
        }
      }
    }
    if (residencySet_) {
      if (stored->texture && !stored->isMemoryless) {
        residencySet_->addAllocation(stored->texture.handle);
      }
      if (stored->resolveTexture) {
        residencySet_->addAllocation(stored->resolveTexture.handle);
      }
    }
  }
  traceSurfaceCreate(handle, desc, stored && stored->texture);
  return handle;
}

bool Pool::exportSharedSurface(core::SurfaceHandle handle, SharedSurfaceBacking& out) const {
  return surfaceArena_.inspect(handle.value, [&](const SurfaceRecord& record) {
    out.texture = record.texture;
    out.srgbTexture = record.srgbTexture;
    out.resolveTexture = record.resolveTexture;
  });
}

core::SurfaceHandle Pool::importSharedSurface(const core::SurfaceDesc& desc,
                                              const SharedSurfaceBacking& backing) {
  if (!backing.texture && desc.format != core::Format::NullRt) {
    return {};
  }
  SurfaceRecord record;
  record.desc = desc;
  record.texture = backing.texture;
  record.srgbTexture = backing.srgbTexture;
  record.resolveTexture = backing.resolveTexture;
  const auto handle = surfaceArena_.insert(std::move(record));
  if (residencySet_) {
    if (auto* stored = surfaceArena_.find(handle.value)) {
      if (stored->texture) {
        residencySet_->addAllocation(stored->texture.handle);
      }
      if (stored->resolveTexture) {
        residencySet_->addAllocation(stored->resolveTexture.handle);
      }
    }
  }
  traceSurfaceCreate(handle, desc, static_cast<bool>(backing.texture));
  return handle;
}

core::SurfaceHandle Pool::createSurfaceForTexture(core::TextureHandle textureHandle, u32 level,
                                                  const core::SurfaceDesc& desc) {
  auto* textureRecord = findTexture(textureHandle.value);
  if (!textureRecord || !textureRecord->texture) {
    return {};
  }
  SurfaceRecord record;
  record.desc = desc;
  record.aliasTexture = textureHandle;
  const auto subresource = decodeTextureSubresource(textureRecord->desc, level);
  if (!subresource.valid) {
    return {};
  }
  record.level = 0;
  record.slice = 0;
  bool usedParentTexture = false;
  WMT::Texture parentTexture{textureRecord->texture.handle};
  if (textureRecord->desc.type != core::TextureType::Cube && subresource.mipLevel == 0 &&
      desc.width == textureRecord->desc.width && desc.height == textureRecord->desc.height) {
    record.texture = WMT::Reference<WMT::Texture>(parentTexture);
    usedParentTexture = true;
  } else {
    WMTTextureSwizzleChannels swizzle{WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
                                      WMTTextureSwizzleBlue, WMTTextureSwizzleAlpha};
    id<MTLTexture> parentMtl = metal_direct::mtlTexture(parentTexture);
    const auto parentType = static_cast<WMTTextureType>([parentMtl textureType]);
    const auto parentFormat = static_cast<WMTPixelFormat>([parentMtl pixelFormat]);
    const auto viewType =
        textureRecord->desc.type == core::TextureType::Cube ? WMTTextureType2D : parentType;
    auto view =
        metal_direct::newTextureViewDirect(parentTexture, parentFormat, viewType,
                                           subresource.mipLevel, 1, subresource.slice, 1, swizzle);
    if (!view && textureRecord->desc.type == core::TextureType::Cube) {
      return {};
    }
    record.texture = view ? std::move(view) : WMT::Reference<WMT::Texture>(parentTexture);
    usedParentTexture = !view;
  }
  if (record.texture && desc.renderTarget) {
    id<MTLTexture> parentMtl = metal_direct::mtlTexture(parentTexture);
    const auto parentFormat = static_cast<WMTPixelFormat>([parentMtl pixelFormat]);
    const auto srgbFormat = convert::toSrgbPixelFormat(parentFormat);
    if (srgbFormat != parentFormat) {
      WMTTextureSwizzleChannels swizzle{WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
                                        WMTTextureSwizzleBlue, WMTTextureSwizzleAlpha};
      const auto parentType = static_cast<WMTTextureType>([parentMtl textureType]);
      const auto viewType =
          textureRecord->desc.type == core::TextureType::Cube ? WMTTextureType2D : parentType;
      record.srgbTexture = metal_direct::newTextureViewDirect(parentTexture, srgbFormat, viewType,
                                                              subresource.mipLevel, 1,
                                                              subresource.slice, 1, swizzle);
    }
  }
  const auto handle = surfaceArena_.insert(std::move(record));
  const auto* stored = surfaceArena_.find(handle.value);
  traceSurfaceAlias(handle, textureHandle, level, subresource, desc, usedParentTexture,
                    stored && stored->texture);
  return handle;
}

bool Pool::promoteMemorylessSurfaceToPrivate(WMT::Device device, const core::BackendLimits& limits,
                                             core::Handle handle, u64 retireSeqId) {
  bool promoted = false;
  surfaceArena_.update(handle.value, [&](SurfaceRecord& record) {
    if (!record.isMemoryless) {
      promoted = static_cast<bool>(record.texture);
      return;
    }
    const auto formatPolicy = convert::toFormatMetalPolicy(record.desc, limits);
    const uint32_t sc = std::max(1u, core::sampleCount(record.desc.multiSampleType));
    WMTTextureInfo info{};
    info.type = convert::toTextureType(core::TextureType::TwoD,
                                       record.desc.multiSampleType != core::MultiSampleType::None);
    info.pixel_format = formatPolicy.pixelFormat;
    info.width = std::max(1u, record.desc.width);
    info.height = std::max(1u, record.desc.height);
    info.depth = 1;
    info.mipmap_level_count = 1;
    info.sample_count = sc;
    info.array_length = 1;
    info.options = record.desc.shared
                       ? WMTResourceStorageModePrivate
                       : static_cast<WMTResourceOptions>(WMTResourceStorageModePrivate |
                                                         WMTResourceHazardTrackingModeUntracked);
    info.usage = formatPolicy.usage;
    auto privTex = metal_direct::newTextureDirect(device, info);
    if (!privTex) {
      return;
    }
    WMT::Reference<WMT::Texture> privSrgb{};
    if (formatPolicy.supportsSrgbView) {
      WMTTextureSwizzleChannels swizzle{WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
                                        WMTTextureSwizzleBlue, WMTTextureSwizzleAlpha};
      privSrgb = metal_direct::newTextureViewDirect(
          WMT::Texture{privTex.handle}, formatPolicy.srgbPixelFormat,
          static_cast<WMTTextureType>(
              [metal_direct::mtlTexture(WMT::Texture{privTex.handle}) textureType]),
          0, 1, 0, 1, swizzle);
    }
    @autoreleasepool {
      [metal_direct::mtlTexture(WMT::Texture{privTex.handle})
          setLabel:[NSString stringWithFormat:@"pool_rt_h0x%llx_fmt%u_%ux%u_msaa%u_prom",
                                              static_cast<unsigned long long>(handle.value),
                                              static_cast<unsigned>(record.desc.format),
                                              std::max(1u, record.desc.width),
                                              std::max(1u, record.desc.height), sc]];
    }
    if (record.texture) {
      std::lock_guard lock(retiredTexturesMutex_);
      retiredTextures_.push_back(
          RetiredTexture{std::move(record.texture),
                         std::max<u64>(retireSeqId, record.lastUsedSeqId.load())});
      hasRetiredTextures_.store(true, std::memory_order_release);
    }
    record.texture = std::move(privTex);
    record.srgbTexture = std::move(privSrgb);
    record.isMemoryless = false;
    record.undefinedAspectMask.store(0x7u);
    if (residencySet_) {
      residencySet_->addAllocation(record.texture.handle);
    }
    promoted = true;
  });
  return promoted;
}

void Pool::setSurfaceUndefinedAspectMask(core::Handle handle, std::uint8_t mask) noexcept {
  surfaceArena_.updateMetadataShared(handle.value, [mask](SurfaceRecord& record) {
    if (!record.aliasTexture && !record.desc.shared) {
      record.undefinedAspectMask.store(static_cast<std::uint8_t>(mask & 0xFu));
    }
  });
}

void Pool::updateSurfaceUndefinedAspectMask(core::Handle handle, std::uint8_t clearBits,
                                            std::uint8_t setBits) noexcept {
  const std::uint8_t effClear =
      static_cast<std::uint8_t>(clearBits | ((clearBits & 1u) != 0u ? 8u : 0u));
  surfaceArena_.updateMetadataShared(handle.value, [effClear, setBits](SurfaceRecord& record) {
    if (!record.aliasTexture && !record.desc.shared) {
      record.undefinedAspectMask.update(effClear, setBits);
    }
  });
}

bool Pool::readbackSharedTextureLevel(core::TextureHandle handle, u32 level, u32 width, u32 height,
                                      u32 depth, u32 pitch, u32 slicePitch,
                                      std::span<u8> dst) const {
  if (!handle || dst.empty() || pitch == 0) {
    return false;
  }
  core::TextureDesc desc{};
  WMT::Reference<WMT::Texture> textureRef{};
  bool needsStagingBlit = true;
  textureArena_.inspect(handle.value, [&](const TextureRecord& rec) {
    desc = rec.desc;
    textureRef = rec.texture;
    needsStagingBlit = rec.needsStagingBlit;
  });
  if (!textureRef || needsStagingBlit ||
      !textureUploadSubresourceValid(desc.type, desc.levels, level)) {
    return false;
  }
  const auto subresource = decodeTextureSubresource(desc, level);
  if (!subresource.valid) {
    return false;
  }
  const u32 mipWidth = std::max(1u, width);
  const u32 mipHeight = std::max(1u, height);
  const u32 mipDepth = std::max(1u, depth);
  const u32 rowCount = core::formatRowCount(desc.format, mipHeight);
  const u32 imagePitch = slicePitch != 0 ? slicePitch : pitch * rowCount;
  const std::size_t expectedBytes =
      static_cast<std::size_t>(imagePitch) * static_cast<std::size_t>(mipDepth);
  if (expectedBytes == 0 || dst.size() < expectedBytes) {
    return false;
  }
  const u32 readImagePitch = desc.type == core::TextureType::Volume ? imagePitch : 0u;
  [metal_direct::mtlTexture(WMT::Texture{textureRef.handle})
           getBytes:dst.data()
        bytesPerRow:pitch
      bytesPerImage:readImagePitch
         fromRegion:MTLRegionMake3D(0, 0, 0, mipWidth, mipHeight, mipDepth)
        mipmapLevel:subresource.mipLevel
              slice:subresource.slice];
  return true;
}

std::span<const std::uint8_t> Pool::normalizeTextureUploadBytes(
    core::Format format, u32 width, u32 height, u32 depth, u32 pitch, u32 slicePitch,
    std::span<const std::uint8_t> bytes, std::vector<std::uint8_t>& scratch) {
  if (bytes.empty()) {
    return bytes;
  }
  switch (format) {
    case core::Format::X8R8G8B8:
    case core::Format::X8B8G8R8: {
      const std::size_t rowBytes = static_cast<std::size_t>(pitch);
      const std::size_t imageBytes = static_cast<std::size_t>(slicePitch);
      const std::size_t expected = imageBytes * static_cast<std::size_t>(depth);
      if (expected == 0 || bytes.size() < expected) {
        return bytes;
      }
      scratch.assign(bytes.begin(), bytes.begin() + expected);
      for (u32 z = 0; z < depth; ++z) {
        auto* slice = scratch.data() + static_cast<std::size_t>(z) * imageBytes;
        for (u32 y = 0; y < height; ++y) {
          std::uint8_t* row = slice + static_cast<std::size_t>(y) * rowBytes;
          for (u32 x = 0; x < width; ++x) {
            row[static_cast<std::size_t>(x) * 4 + 3] = 0xffu;
          }
        }
      }
      return scratch;
    }
    case core::Format::X1R5G5B5: {
      const std::size_t rowBytes = static_cast<std::size_t>(pitch);
      const std::size_t imageBytes = static_cast<std::size_t>(slicePitch);
      const std::size_t expected = imageBytes * static_cast<std::size_t>(depth);
      if (expected == 0 || bytes.size() < expected) {
        return bytes;
      }
      scratch.assign(bytes.begin(), bytes.begin() + expected);
      for (u32 z = 0; z < depth; ++z) {
        auto* slice = scratch.data() + static_cast<std::size_t>(z) * imageBytes;
        for (u32 y = 0; y < height; ++y) {
          auto* row =
              reinterpret_cast<std::uint16_t*>(slice + static_cast<std::size_t>(y) * rowBytes);
          for (u32 x = 0; x < width; ++x) {
            row[x] |= 0x8000u;
          }
        }
      }
      return scratch;
    }
    default:
      return bytes;
  }
}

Pool::InlineTextureUploadTarget Pool::inspectTextureForInlineUpload(core::TextureHandle handle,
                                                                    u32 level) const {
  InlineTextureUploadTarget out{};
  textureArena_.inspect(handle.value, [&](const TextureRecord& rec) {
    out.destinationPresent = true;
    out.physicalBackingPresent = static_cast<bool>(rec.texture);
    out.desc = rec.desc;
    out.texture = rec.texture;
    out.lastUsedSeqId = rec.lastUsedSeqId;
    out.needsStagingBlit = rec.needsStagingBlit;
    out.isManagedDiscrete = rec.isManagedDiscrete;
    out.isHeapBacked = rec.isHeapBacked;
    out.heap = rec.heap;
  });
  if (!out.destinationPresent || !out.physicalBackingPresent) {
    return out;
  }
  out.subresourceValid = textureUploadSubresourceValid(out.desc.type, out.desc.levels, level);
  if (!out.subresourceValid) {
    return out;
  }
  const auto subresource = decodeTextureSubresource(out.desc, level);
  if (!subresource.valid) {
    out.subresourceValid = false;
    return out;
  }
  out.mipLevel = subresource.mipLevel;
  out.slice = subresource.slice;
  return out;
}

Pool::TextureUploadStageResult Pool::stageTextureUploadWithOutcome(
    WMT::Device device, core::TextureHandle handle, u32 level, u32 width, u32 height, u32 depth,
    u32 pitch, u32 slicePitch, const std::uint8_t* bytes, std::size_t byteCount,
    bool forceStagingBlit) {
  TextureUploadStageResult result{};
  core::TextureDesc desc{};
  WMT::Reference<WMT::Texture> textureRef{};
  bool needsStagingBlit = false;
  bool isManagedDiscrete = false;
  bool isHeapBacked = false;
  WMT::Heap heap{};
  textureArena_.inspect(handle.value, [&](const TextureRecord& rec) {
    result.destinationPresent = true;
    result.physicalBackingPresent = static_cast<bool>(rec.texture);
    desc = rec.desc;
    textureRef = rec.texture;
    needsStagingBlit = rec.needsStagingBlit;
    isManagedDiscrete = rec.isManagedDiscrete;
    isHeapBacked = rec.isHeapBacked;
    heap = rec.heap;
  });
  result.stagingRequired = needsStagingBlit || forceStagingBlit;
  result.subresourceValid =
      result.destinationPresent && textureUploadSubresourceValid(desc.type, desc.levels, level);
  if (!result.destinationPresent || !result.physicalBackingPresent || !result.subresourceValid ||
      byteCount == 0) {
    return result;
  }

  thread_local std::vector<u8> tlsScratch;
  const auto normalized = normalizeTextureUploadBytes(desc.format, width, height, depth, pitch,
                                                      slicePitch, {bytes, byteCount}, tlsScratch);

  const auto subresource = decodeTextureSubresource(desc, level);
  if (!subresource.valid) {
    result.subresourceValid = false;
    return result;
  }
  WMT::Texture texture{textureRef.handle};
  const u32 mipLevel = subresource.mipLevel;
  const u32 slice = subresource.slice;
  const u32 mipWidth = std::max(1u, width);
  const u32 mipHeight = std::max(1u, height);
  const u32 mipDepth = std::max(1u, depth);
  const u32 imagePitch =
      slicePitch != 0 ? slicePitch : pitch * core::formatRowCount(desc.format, height);
  const u32 uploadImagePitch = desc.type == core::TextureType::Volume ? imagePitch : 0u;

  if (!needsStagingBlit && !forceStagingBlit) {
    [metal_direct::mtlTexture(texture)
        replaceRegion:MTLRegionMake3D(0, 0, 0, mipWidth, mipHeight, mipDepth)
          mipmapLevel:mipLevel
                slice:slice
            withBytes:normalized.data()
          bytesPerRow:pitch
        bytesPerImage:uploadImagePitch];
    return result;
  }

  if (isManagedDiscrete) {
    perf::countManagedTextureUploadBlit(byteCount);
  }
  id<MTLTexture> destMtlTex = metal_direct::mtlTexture(texture);
  WMTTextureInfo stagingInfo{};
  stagingInfo.type = desc.type == core::TextureType::Volume ? WMTTextureType3D : WMTTextureType2D;
  stagingInfo.pixel_format = static_cast<WMTPixelFormat>([destMtlTex pixelFormat]);
  stagingInfo.width = mipWidth;
  stagingInfo.height = mipHeight;
  stagingInfo.depth = mipDepth;
  stagingInfo.mipmap_level_count = 1;
  stagingInfo.sample_count = 1;
  stagingInfo.array_length = 1;
  stagingInfo.options = static_cast<WMTResourceOptions>(WMTResourceStorageModeShared |
                                                        WMTResourceHazardTrackingModeUntracked);
  stagingInfo.usage = WMTTextureUsageShaderRead;
  auto stagingTexture = metal_direct::newTextureDirect(device, stagingInfo);
  if (!stagingTexture) {
    return result;
  }
  id<MTLTexture> stagingMtlTex = metal_direct::mtlTexture(WMT::Texture{stagingTexture.handle});
  if (dxmt9::util::shouldLog(dxmt9::util::LogLevel::Debug)) {
    @autoreleasepool {
      [stagingMtlTex
          setLabel:[NSString stringWithFormat:@"pool_staging_h0x%llx_l%u_%ux%u",
                                              static_cast<unsigned long long>(textureRef.handle),
                                              mipLevel, mipWidth, mipHeight]];
    }
  }
  {
    [stagingMtlTex replaceRegion:MTLRegionMake3D(0, 0, 0, mipWidth, mipHeight, mipDepth)
                     mipmapLevel:0
                           slice:0
                       withBytes:normalized.data()
                     bytesPerRow:pitch
                   bytesPerImage:uploadImagePitch];
  }
  StagingCopy out;
  out.stagingTexture = std::move(stagingTexture);
  out.destTexture = textureRef;
  // TLA+: ResourceLifetime!StageInitializerUpload / NoUseAfterFree.
  // The initializer upload is outside the chunk seqId timeline, so its
  // retained destination is the production owner represented by
  // initializerState = "Pending" in the model.
  DXMT_ASSERT(lifetime::pendingInitializerReferenceSafe(true, out.destTexture.handle != 0));
  out.mipLevel = mipLevel;
  out.slice = slice;
  out.width = mipWidth;
  out.height = mipHeight;
  out.depth = mipDepth;
  out.destIsHeapBacked = isHeapBacked;
  out.destHeap = heap;
  result.staging = std::move(out);
  return result;
}

std::optional<Pool::StagingCopy> Pool::stageTextureUpload(
    WMT::Device device, core::TextureHandle handle, u32 level, u32 width, u32 height, u32 depth,
    u32 pitch, u32 slicePitch, const std::uint8_t* bytes, std::size_t byteCount) {
  return stageTextureUploadWithOutcome(device, handle, level, width, height, depth, pitch,
                                       slicePitch, bytes, byteCount)
      .staging;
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
      DXMT_ASSERT(activeAfter <= logicalAfter || activeAfter <= rec.lastUsedSeqId.load());
    }
    return;
  }

  for (auto& entry : rec.renameRing) {
    if (entry.buffer && entry.buffer.handle == stamp.backing &&
        entry.subOffset == stamp.subOffset) {
      [[maybe_unused]] const u64 entryAfter = entry.lastUsedSeqId.stampUpper(seqId);
      // TLA+: BufferBackingVersioning.LogicalWatermarkCoversEveryBacking.
      DXMT_ASSERT(entryAfter <= logicalAfter || entryAfter <= rec.lastUsedSeqId.load());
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

core::ChunkBufferBindingSnapshot Pool::captureChunkBufferBinding(
    core::Handle handle) const noexcept {
  core::ChunkBufferBindingSnapshot capture{.buffer = handle};
  if (!handle) return capture;
  bufferArena_.inspect(handle.value, [&capture](const BufferRecord& rec) {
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
    if (rec.renameActiveIndex < rec.renameRing.size()) {
      capture.backingResidency = rec.renameRing[rec.renameActiveIndex].replayResidency;
    }
  });
  return capture;
}

core::ChunkBufferBindingCaptureResult Pool::captureChunkBufferBindings(
    std::span<const core::ChunkHandleEntry> entries,
    std::vector<core::ChunkBufferBindingSnapshot>& snapshots) const {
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
          capture.requiresCapturedBacking = rec->hasVersionedBacking();
          if (capture.requiresCapturedBacking && rec->buffer) {
            capture.snapshot.metalHandle = rec->buffer.handle;
            capture.snapshot.contentsAddress =
                static_cast<u64>(reinterpret_cast<std::uintptr_t>(rec->contents));
            capture.snapshot.gpuAddress = rec->gpuAddress;
            capture.snapshot.baseOffset = rec->bufferSubOffset;
            capture.snapshot.byteSize = rec->desc.size;
            capture.snapshot.contentRevision = rec->contentRevision;
            if (rec->renameActiveIndex < rec->renameRing.size()) {
              capture.backingResidency = rec->renameRing[rec->renameActiveIndex].replayResidency;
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
          entry.subOffset != snapshot.baseOffset) continue;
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

void Pool::markTextureUse(core::Handle handle, u64 seqId) {
  if (!handle) return;
  textureArena_.updateMetadataShared(handle.value,
                                     [seqId](TextureRecord& rec) { rec.lastUsedSeqId.stampUpper(seqId); });
}

void Pool::markSurfaceUse(core::Handle handle, u64 seqId) {
  if (!handle) return;
  core::Handle aliasTex{};
  surfaceArena_.updateMetadataShared(handle.value, [seqId, &aliasTex](SurfaceRecord& rec) {
    rec.lastUsedSeqId.stampUpper(seqId);
    aliasTex = rec.aliasTexture;
  });
  if (aliasTex) {
    markTextureUse(aliasTex, seqId);
  }
}

u64 Pool::textureLastUsedSeqId(core::Handle handle) const noexcept {
  if (!handle) return 0;
  u64 seq = 0;
  textureArena_.inspect(handle.value,
                        [&seq](const TextureRecord& rec) { seq = rec.lastUsedSeqId; });
  return seq;
}

u64 Pool::surfaceLastUsedSeqId(core::Handle handle) const noexcept {
  if (!handle) return 0;
  u64 seq = 0;
  core::Handle aliasTex{};
  surfaceArena_.inspect(handle.value, [&seq, &aliasTex](const SurfaceRecord& rec) {
    seq = rec.lastUsedSeqId;
    aliasTex = rec.aliasTexture;
  });
  return aliasTex ? std::max(seq, textureLastUsedSeqId(aliasTex)) : seq;
}

void Pool::markBufferUsesBatch(std::span<const core::Handle> handles, u64 seqId) {
  bufferArena_.updateManyMetadataShared(handles, [seqId](BufferRecord& rec) {
    [[maybe_unused]] const u64 logicalAfter = rec.lastUsedSeqId.stampUpper(seqId);
    if (rec.hasVersionedBacking() && rec.renameActiveIndex < rec.renameRing.size()) {
      auto& active = rec.renameRing[rec.renameActiveIndex];
      [[maybe_unused]] const u64 activeAfter = active.lastUsedSeqId.stampUpper(seqId);
      DXMT_ASSERT(activeAfter <= logicalAfter || activeAfter <= rec.lastUsedSeqId.load());
    }
  });
}

void Pool::markTextureUsesBatch(std::span<const core::Handle> handles, u64 seqId) {
  textureArena_.updateManyMetadataShared(
      handles, [seqId](TextureRecord& rec) { rec.lastUsedSeqId.stampUpper(seqId); });
}

void Pool::markSurfaceUsesBatch(std::span<const core::Handle> handles, u64 seqId) {
  if (handles.empty()) {
    return;
  }
  std::array<core::Handle, 64> stackAliases{};
  std::size_t stackCount = 0u;
  std::vector<core::Handle> overflowAliases;
  surfaceArena_.updateManyMetadataShared(
      handles, [seqId, &stackAliases, &stackCount, &overflowAliases](SurfaceRecord& rec) {
        rec.lastUsedSeqId.stampUpper(seqId);
        if (rec.aliasTexture) {
          if (stackCount < stackAliases.size()) {
            stackAliases[stackCount++] = rec.aliasTexture;
          } else {
            overflowAliases.push_back(rec.aliasTexture);
          }
        }
      });
  if (stackCount != 0u) {
    markTextureUsesBatch({stackAliases.data(), stackCount}, seqId);
  }
  if (!overflowAliases.empty()) {
    markTextureUsesBatch(overflowAliases, seqId);
  }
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
    if (discard && record.isDynamicRename && dynamicBufferRenameEnabled()) {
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
BufferBackingSelection rotateBufferBacking(WMT::Device device, BufferRecord& record,
                                           u64 completedSeqId, ResidencySetTracker* residencySet) {
  DXMT_ASSERT(record.hasVersionedBacking());
  DXMT_ASSERT(record.renameActiveIndex < record.renameRing.size());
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
        .replayResident = record.renameRing[i].replayResident() || (i < record.directRingSlabCount),
    };
  }
  const auto choice = selectDiscardRenameSlot(
      metaSpan, static_cast<std::uint32_t>(record.renameActiveIndex), completedSeqId);
  if (choice.selection == BufferBackingSelection::ActiveIdle) {
    return BufferBackingSelection::ActiveIdle;
  }
  if (choice.selection == BufferBackingSelection::ReusedIdle) {
    DXMT_ASSERT(record.renameRing[choice.slotIndex].lastUsedSeqId <= completedSeqId);
    record.renameActiveIndex = choice.slotIndex;
    auto& entry = record.renameRing[choice.slotIndex];
    record.buffer = entry.buffer;
    record.contents = entry.contents;
    record.gpuAddress = entry.gpuAddress;
    record.bufferSubOffset = entry.subOffset;
    return BufferBackingSelection::ReusedIdle;
  }
  // No idle entry anywhere — fresh-allocate per R-BACK-5.8. Do NOT
  // block on GPU completion; the spec explicitly requires growth over
  // wait.
  constexpr u64 kUmaRemapPageBytes = 16384u;
  const bool wantsPageAlignedUma = record.isManagedVersioned && record.desc.size > 0u;
  const u64 allocLen =
      wantsPageAlignedUma
          ? ((record.desc.size + kUmaRemapPageBytes - 1u) & ~(kUmaRemapPageBytes - 1u))
          : record.desc.size;
  BufferRenameRingEntry entry;
  entry.buffer = metal_direct::newBufferDirect(
      device, allocLen,
      MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked, &entry.contents);
  entry.allocatedBytes = allocLen;
  entry.subOffset = 0u;
  entry.lastUsedSeqId = 0;
  if (entry.buffer) {
    entry.gpuAddress = metal_direct::bufferGpuAddress(WMT::Buffer{entry.buffer.handle});
    perf::countMetalBuffer(static_cast<std::size_t>(allocLen));
    if (residencySet) {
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
  return BufferBackingSelection::Fresh;
}
}  // namespace

bool Pool::acquireDirectManagedUmaLock(WMT::Device device, u64 handleValue, u64 offset, u64 size,
                                       bool readOnly, u64 completedSeqId,
                                       DirectManagedUmaLockResult& out) {
  out = {};
  if (!hasUnifiedMemory_) {
    return false;
  }
  if (readOnly) {
    bufferArena_.inspect(handleValue, [&](const BufferRecord& record) {
      if (!record.isManagedVersioned || record.isHeapBacked || record.renameRing.empty() ||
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
    if (!record.isManagedVersioned || record.isHeapBacked || record.renameRing.empty() ||
        record.renameActiveIndex >= record.renameRing.size() || !record.contents || !record.buffer ||
        offset > record.desc.size || size > record.desc.size - offset) {
      return;
    }
    if (record.pendingGpuPatchCounter &&
        record.pendingGpuPatchCounter->load(std::memory_order_acquire) != 0u) {
      out.needsPendingPatchDrain = true;
      return;
    }
    const u32 prevIdx = record.renameActiveIndex;
    const auto& curActive = record.renameRing[prevIdx];
    const bool activeBusy =
        (curActive.lastUsedSeqId > completedSeqId) || curActive.replayResident();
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
    const auto selection = rotateBufferBacking(device, record, completedSeqId, residencySet_);
    if (selection == BufferBackingSelection::Fresh) {
      freshAllocBytesSinceReclaim_.fetch_add(record.renameRing.back().allocatedBytes,
                                             std::memory_order_relaxed);
      if (record.directRingSlabCount == 0u && record.renameRing.size() > kRenameRingKeepMinSlots) {
        noteTrimmableRenameBuffer(handleValue);
      }
    }
    // TLA+: ZeroCopyManagedUmaAndLockSplit.NoInFlightManagedOverwrite.
    DXMT_ASSERT(record.renameActiveIndex < record.renameRing.size());
    DXMT_ASSERT(record.renameRing[record.renameActiveIndex].lastUsedSeqId <= completedSeqId);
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
                                  WMT::Reference<WMT::Buffer>& outBuffer, u64& outSubOffset,
                                  std::shared_ptr<std::atomic<u32>>& outPendingCounter) {
  outBuffer = {};
  outSubOffset = 0u;
  outPendingCounter.reset();
  bool ok = false;
  bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (!record.isManagedVersioned || record.isHeapBacked || record.renameRing.empty() ||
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

bool Pool::uploadBufferData(WMT::Device device, u64 handleValue, const std::uint8_t* bytes,
                            std::size_t byteCount, u64 completedSeqId) {
  // R-BACK-43.4/43.5 — arena-protected rename ring + capture read-set. This
  // is the D3D9 writable-Unlock upload path; it rotates the ring shape via
  // rotateBufferBacking and bumps contentRevision under the buffer arena's
  // unique lock, while commit-time capture uses its shared lock.
  return bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (record.isManagedVersioned && !record.renameRing.empty()) {
      const auto selection = rotateBufferBacking(device, record, completedSeqId, residencySet_);
      if (selection == BufferBackingSelection::Fresh) {
        freshAllocBytesSinceReclaim_.fetch_add(record.renameRing.back().allocatedBytes,
                                               std::memory_order_relaxed);
        if (record.directRingSlabCount == 0u &&
            record.renameRing.size() > kRenameRingKeepMinSlots) {
          noteTrimmableRenameBuffer(handleValue);
        }
      }
      // TLA+: BufferBackingVersioning.NoUploadOverwriteInFlight.
      DXMT_ASSERT(record.renameActiveIndex < record.renameRing.size());
      DXMT_ASSERT(record.renameRing[record.renameActiveIndex].lastUsedSeqId <= completedSeqId);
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

ManagedBufferMutationLease Pool::rotateManagedBufferForMutation(WMT::Device device, u64 handleValue,
                                                                u64 completedSeqId) {
  // R-BACK-44.2 step 2. Everything `uploadBufferData` does above EXCEPT the
  // two `std::memcpy`s — which is precisely the split the mode exists to make:
  // the parts a later synchronous observer can see (backing identity, content
  // revision) stay on the producer thread, the byte motion does not.
  ManagedBufferMutationLease lease;
  bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (!record.isManagedVersioned || record.renameRing.empty()) {
      return;
    }
    const u32 prevIdx = record.renameActiveIndex;
    void* prevPtr = record.renameRing[prevIdx].contents;
    const auto selection = rotateBufferBacking(device, record, completedSeqId, residencySet_);
    if (selection == BufferBackingSelection::Fresh) {
      freshAllocBytesSinceReclaim_.fetch_add(record.renameRing.back().allocatedBytes,
                                             std::memory_order_relaxed);
      if (record.directRingSlabCount == 0u && record.renameRing.size() > kRenameRingKeepMinSlots) {
        noteTrimmableRenameBuffer(handleValue);
      }
    }
    // TLA+: BufferBackingVersioning.NoUploadOverwriteInFlight — unchanged by
    // deferring the copy, because the selection logic itself is unchanged and
    // the task's residency lease keeps the chosen entry out of the next
    // rotation's idle set until the bytes have landed.
    DXMT_ASSERT(record.renameActiveIndex < record.renameRing.size());
    DXMT_ASSERT(record.renameRing[record.renameActiveIndex].lastUsedSeqId <= completedSeqId);
    // Counted here rather than at apply so the managed-upload family keeps
    // meaning "bytes this unlock committed to publish", which is what it meant
    // on the synchronous path.
    perf::countManagedBufferUpload(static_cast<u64>(record.desc.size));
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
    ++record.contentRevision;
    auto& active = record.renameRing[record.renameActiveIndex];
    lease.valid = true;
    lease.renameIndex = record.renameActiveIndex;
    lease.metalHandle = active.buffer ? active.buffer.handle : 0u;
    lease.contents = active.contents;
    lease.contentRevision = record.contentRevision;
    lease.byteSize = record.desc.size;
    lease.backingResidency = active.replayResidency;
    lease.prevRenameIndex = prevIdx;
    lease.prevContents = prevPtr;
    if (prevIdx != record.renameActiveIndex && prevIdx < record.renameRing.size()) {
      lease.prevBackingResidency = record.renameRing[prevIdx].replayResidency;
    }
  });
  return lease;
}

ManagedBufferMutationApplyResult Pool::applyManagedBufferMutation(
    u64 handleValue, const ManagedBufferMutationLease& lease, u64 offset, const std::uint8_t* bytes,
    std::size_t byteCount) {
  ManagedBufferMutationApplyResult result;
  if (!lease.valid) {
    return result;
  }
  bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (!record.isManagedVersioned || lease.renameIndex >= record.renameRing.size()) {
      return;
    }
    auto& entry = record.renameRing[lease.renameIndex];
    const u64 entryHandle = entry.buffer ? entry.buffer.handle : 0u;
    // The lease names a concrete allocation, not "whatever is active now".
    // A mismatch is not recoverable by retargeting: the bytes belong to that
    // allocation and nothing else, so the caller fail-stops.
    if (entryHandle != lease.metalHandle || entry.contents != lease.contents) {
      return;
    }
    const auto size = static_cast<std::size_t>(record.desc.size);
    const auto patchOffset = std::min(static_cast<std::size_t>(offset), size);
    const auto patchLength = std::min(byteCount, size - patchOffset);
    const auto tailOffset = patchOffset + patchLength;
    const auto tailLength = size - tailOffset;
    auto* contents = static_cast<std::uint8_t*>(entry.contents);
    if (contents != nullptr) {
      if (lease.prevRenameIndex != lease.renameIndex) {
        const auto* prevBytes = static_cast<const std::uint8_t*>(lease.prevContents);
        if (prevBytes != nullptr) {
          if (patchOffset != 0u) {
            std::memcpy(contents, prevBytes, patchOffset);
          }
          if (tailLength != 0u) {
            std::memcpy(contents + tailOffset, prevBytes + tailOffset, tailLength);
          }
          result.copyForwardBytes = patchOffset + tailLength;
        }
      }
      if (patchLength != 0u && bytes != nullptr) {
        std::memcpy(contents + patchOffset, bytes, patchLength);
        result.patchBytes = patchLength;
      }
    } else {
      if (record.shadow.size() != size) {
        record.shadow.resize(size);
      }
      if (patchLength != 0u && bytes != nullptr) {
        std::memcpy(record.shadow.data() + patchOffset, bytes, patchLength);
        result.patchBytes = patchLength;
      }
    }
    result.applied = true;
  });
  return result;
}

bool Pool::uploadBufferDataRange(WMT::Device device, u64 handleValue, u64 offset,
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
    // application-provided range disjoint from in-flight reads, and — behind
    // DXMT9_DISCARD_RANGE_UPLOAD (R-237.5, present-pacing-bridge-crossing-
    // decomposition.237) — a DISCARD lock, which is safe here because the
    // backing was already rotated at lock time (finalizeBufferMap,
    // R-BACK-5.8), so a range write on the fresh backing is a strict subset
    // of what the full-shadow path would write. This predicate does not
    // itself inspect lock flags; the caller (Buffer::unlock) is what decides
    // whether the range call is admitted. MANAGED and plain locks retain the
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

bool Pool::uploadBufferDataRanges(WMT::Device device,
                                  std::span<const core::BufferRangeUploadSpec> ranges,
                                  const std::uint8_t* data, std::size_t dataBytes,
                                  u64 completedSeqId) {
  return uploadBufferDataRangesImpl(device, ranges, data, dataBytes, completedSeqId, nullptr,
                                    nullptr, nullptr);
}

bool Pool::enableDirectDynamicBufferRing(WMT::Device device, u64 handleValue, u32 requestedSlabs,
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
    const MTLResourceOptions opts =
        static_cast<MTLResourceOptions>(
            convert::toResourceOptions(record.desc.pool, record.desc.usage, true)) |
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
      const u64 baseGpuAddr = metal_direct::bufferGpuAddress(WMT::Buffer{sharedBuf.handle});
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
        if (oldLastUsed == 0u && !oldEntry.replayResident()) {
          if (residencySet_ && !record.isHeapBacked) {
            residencySet_->removeAllocation(oldEntry.buffer.handle);
          }
        } else {
          std::lock_guard lock(retiredBuffersMutex_);
          retiredBuffers_.push_back(RetiredBuffer{
              .buffer = std::move(oldEntry.buffer),
              .lastUsedSeqId = oldLastUsed,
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
        const u64 subOff =
            static_cast<u64>(i) * static_cast<u64>(packedLayout.subStride);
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
          metal_direct::bufferGpuAddress(WMT::Buffer{freshEntries[i].buffer.handle});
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
    WMT::Device device, std::span<const core::BufferRangeUploadSpec> ranges,
    const std::uint8_t* ringData, std::size_t ringCapacity, u64 completedSeqId,
    std::vector<direct_wire::DirectBufferUploadCopy>& outOffloadCopies,
    std::uint64_t& outOffloadBytes,
    std::vector<direct_wire::DirectBufferUploadOverride>* outOverrides) {
  outOffloadCopies.clear();
  outOffloadBytes = 0u;
  if (outOverrides) outOverrides->clear();
  return uploadBufferDataRangesImpl(device, ranges, ringData, ringCapacity, completedSeqId,
                                    &outOffloadCopies, &outOffloadBytes, outOverrides);
}

bool Pool::uploadBufferDataRangesImpl(
    WMT::Device device, std::span<const core::BufferRangeUploadSpec> ranges,
    const std::uint8_t* data, std::size_t dataBytes, u64 completedSeqId,
    std::vector<direct_wire::DirectBufferUploadCopy>* outOffloadCopies,
    std::uint64_t* outOffloadBytes,
    std::vector<direct_wire::DirectBufferUploadOverride>* outOverrides) {
  if (ranges.empty()) {
    return true;
  }
  struct UnlockedCopyTask {
    WMT::Reference<WMT::Buffer> backing{};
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
                     (!record->isDynamicRename || !dynamicBufferRenameEnabled() ||
                      record->renameRing.empty())) {
            return false;
          }
        }
        for (const auto& r : ranges) {
          auto* record = findByHandle(r.handleValue);
          if ((r.flags & 4u) != 0u) {
            record->renameActiveIndex = r.srcOffset;
            auto& active = record->renameRing[record->renameActiveIndex];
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
                  .sharedResidency = active.replayResidency,
                  .zeroCopyRing = true,
                  .isDiscard = true,
              });
            }
            continue;
          }
          if ((r.flags & 1u) != 0u) {
            const auto sel = rotateBufferBacking(device, *record, completedSeqId, residencySet_);
            if (sel == BufferBackingSelection::Fresh) {
              freshAllocBytesSinceReclaim_.fetch_add(record->renameRing.back().allocatedBytes,
                                                     std::memory_order_relaxed);
              if (record->directRingSlabCount == 0u &&
                  record->renameRing.size() > kRenameRingKeepMinSlots) {
                noteTrimmableRenameBuffer(r.handleValue);
              }
            }
            if (outOverrides && record->buffer) {
              std::shared_ptr<void> res;
              if (record->renameActiveIndex < record->renameRing.size()) {
                res = record->renameRing[record->renameActiveIndex].replayResidency;
              }
              outOverrides->push_back(direct_wire::DirectBufferUploadOverride{
                  .buffer = core::Handle{r.handleValue},
                  .backingIdentity = record->buffer.handle,
                  .gpuAddress = record->gpuAddress,
                  .contentsAddress = static_cast<std::uint64_t>(
                      reinterpret_cast<std::uintptr_t>(record->contents)),
                  .offset = 0u,
                  .size = record->desc.size,
                  .sharedResidency = std::move(res),
                  .zeroCopyRing = false,
              });
            }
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
              std::shared_ptr<void> backingOwner;
              if (record->renameActiveIndex < record->renameRing.size()) {
                backingOwner = record->renameRing[record->renameActiveIndex].replayResidency;
              }
              if (!backingOwner) {
                backingOwner = std::make_shared<WMT::Reference<WMT::Buffer>>(record->buffer);
              }
              outOffloadCopies->push_back(direct_wire::DirectBufferUploadCopy{
                  .backingOwner = std::move(backingOwner),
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

void* Pool::finalizeBufferMap(WMT::Device device, core::BufferHandle handle, u32 flags,
                              u64 completedSeqId) {
  // R-BACK-43.4/43.5 — arena-protected rename ring + capture read-set. This
  // is the D3D9 Lock path (`dxmt9c_buffer_lock` → CommandQueue::mapBuffer);
  // `bufferArena_.update` holds the unique lock across any rotation and map
  // side effects.
  void* result = nullptr;
  bufferArena_.update(handle.value, [&](BufferRecord& record) {
    // R-BACK-5.8 — rotate before zero-fill so the bytes we clear belong to the
    // freshly active allocation, not the old (possibly still-in-flight) one.
    if ((flags & core::UsageDiscard) != 0 && record.isDynamicRename &&
        dynamicBufferRenameEnabled() && !record.renameRing.empty()) {
      const auto selection = rotateBufferBacking(device, record, completedSeqId, residencySet_);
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
