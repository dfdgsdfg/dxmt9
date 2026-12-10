#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_resource_pool.hpp"

#include "dxmt9/assert.hpp"
#include "dxmt9/copy_materialization_ledger.hpp"
#include "dxmt9_buffer_rename_ring.hpp"
#include "dxmt9_debug_trace.hpp"
#include "dxmt9_format_convert.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_metal_labels.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_queue.hpp"
#include "dxmt9_texture_upload_outcome.hpp"
#include "util/config/config.hpp"
#include "util/dynamic_symbol.hpp"
#include "util/log/log.hpp"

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

bool directMapDynamicBuffersEnabled() noexcept {
  static const bool enabled =
      dxmt9::util::getenvFlag("DXMT9_DYNAMIC_BUFFER_DIRECT_MAP");
  return enabled;
}

#if defined(__APPLE__)
using NtAllocVmFn =
    int32_t (*)(void* process, void** baseAddress, uintptr_t zeroBits,
                size_t* regionSize, uint32_t allocationType, uint32_t protect);
using NtFreeVmFn =
    int32_t (*)(void* process, void** baseAddress, size_t* regionSize, uint32_t freeType);

NtAllocVmFn resolvePoolNtAllocateVm() noexcept {
  static const auto fn =
      dxmt9::util::resolveDefaultSymbol<NtAllocVmFn>(
          "NtAllocateVirtualMemory", "_NtAllocateVirtualMemory");
  return fn;
}

NtFreeVmFn resolvePoolNtFreeVm() noexcept {
  static const auto fn =
      dxmt9::util::resolveDefaultSymbol<NtFreeVmFn>(
          "NtFreeVirtualMemory", "_NtFreeVirtualMemory");
  return fn;
}

constexpr size_t kMaxSingleDirectMapBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxTotalDirectMapBytes = 128u * 1024u * 1024u;
std::atomic<size_t> g_activeDirectMapBytes{0u};
std::atomic<uintptr_t> g_directMapNtHint{0x20000000u};

void releaseDirectDynamicBackingMem(void* ptr, size_t alignedSize, bool viaNt) noexcept {
  if (!ptr || alignedSize == 0) {
    return;
  }
  if (viaNt) {
    if (auto ntFree = resolvePoolNtFreeVm()) {
      void* base = ptr;
      size_t freeSize = 0;
      ntFree(reinterpret_cast<void*>(static_cast<intptr_t>(-1)),
             &base, &freeSize, 0x8000u);
    }
  } else {
    mach_vm_deallocate(mach_task_self(),
                       static_cast<mach_vm_address_t>(reinterpret_cast<uintptr_t>(ptr)),
                       static_cast<mach_vm_size_t>(alignedSize));
  }
  g_activeDirectMapBytes.fetch_sub(alignedSize, std::memory_order_relaxed);
}
#endif

WMT::Reference<WMT::Buffer> allocateDirectDynamicBuffer(
    WMT::Device device, u64 size, void*& outContents) {
  outContents = nullptr;
#if defined(__APPLE__)
  if (!device || !directMapDynamicBuffersEnabled() ||
      size == 0 || size > kMaxSingleDirectMapBytes) {
    return {};
  }
  const size_t pageAlign = std::max<size_t>(16384u, static_cast<size_t>(vm_page_size));
  const size_t alignedSize =
      (static_cast<size_t>(size) + pageAlign - 1u) & ~(pageAlign - 1u);
  size_t prevTotal = g_activeDirectMapBytes.load(std::memory_order_relaxed);
  for (;;) {
    if (prevTotal > kMaxTotalDirectMapBytes ||
        alignedSize > kMaxTotalDirectMapBytes - prevTotal) {
      return {};
    }
    if (g_activeDirectMapBytes.compare_exchange_weak(
            prevTotal, prevTotal + alignedSize,
            std::memory_order_relaxed, std::memory_order_relaxed)) {
      break;
    }
  }

  void* ptr = nullptr;
  bool viaNt = false;
  if (auto ntAlloc = resolvePoolNtAllocateVm()) {
    const auto ntFree = resolvePoolNtFreeVm();
    constexpr uintptr_t kMinHint = 0x20000000u;
    constexpr uintptr_t kMaxLimit = 0xf8000000u;
    const uintptr_t step = std::max<uintptr_t>(
        0x10000u, (alignedSize + 0xffffu) & ~0xffffull);
    auto tryNtAt = [&](uintptr_t attempt) -> void* {
      void* base = reinterpret_cast<void*>(attempt);
      size_t region = alignedSize;
      const int32_t st = ntAlloc(
          reinterpret_cast<void*>(static_cast<intptr_t>(-1)),
          &base, 0, &region, 0x3000u, 0x04u);
      if (st != 0) {
        return nullptr;
      }
      const uintptr_t addr = reinterpret_cast<uintptr_t>(base);
      if (addr != 0 && (addr & (pageAlign - 1u)) == 0 &&
          addr <= 0x100000000ull - alignedSize && region >= alignedSize) {
        return base;
      }
      if (ntFree) {
        size_t freeSize = 0;
        ntFree(reinterpret_cast<void*>(static_cast<intptr_t>(-1)),
               &base, &freeSize, 0x8000u);
      }
      return nullptr;
    };
    uintptr_t hint = g_directMapNtHint.load(std::memory_order_relaxed);
    if (hint < kMinHint || hint + alignedSize > kMaxLimit) {
      hint = kMinHint;
    }
    for (uintptr_t attempt = hint; attempt + alignedSize <= kMaxLimit; attempt += step) {
      ptr = tryNtAt(attempt);
      if (ptr) {
        g_directMapNtHint.store(attempt + step, std::memory_order_relaxed);
        viaNt = true;
        break;
      }
    }
    if (!ptr && hint != kMinHint) {
      for (uintptr_t attempt = kMinHint;
           attempt < hint && attempt + alignedSize <= kMaxLimit; attempt += step) {
        ptr = tryNtAt(attempt);
        if (ptr) {
          g_directMapNtHint.store(attempt + step, std::memory_order_relaxed);
          viaNt = true;
          break;
        }
      }
    }
  }
  if (!ptr) {
    mach_vm_address_t addr = 0;
    if (mach_vm_allocate(mach_task_self(), &addr, alignedSize,
                         VM_FLAGS_ANYWHERE | VM_FLAGS_4GB_CHUNK) == KERN_SUCCESS) {
      if (addr != 0 && (addr & (pageAlign - 1u)) == 0 &&
          addr <= 0x100000000ull - alignedSize) {
        ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(addr));
      } else {
        mach_vm_deallocate(mach_task_self(), addr, alignedSize);
      }
    }
  }
  if (!ptr) {
    mach_vm_address_t addr = 0;
    if (mach_vm_allocate(mach_task_self(), &addr, alignedSize,
                         VM_FLAGS_ANYWHERE) == KERN_SUCCESS) {
      if (addr != 0 && (addr & (pageAlign - 1u)) == 0) {
        ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(addr));
      } else {
        mach_vm_deallocate(mach_task_self(), addr, alignedSize);
      }
    }
  }
  if (!ptr) {
    g_activeDirectMapBytes.fetch_sub(alignedSize, std::memory_order_relaxed);
    return {};
  }

  id<MTLBuffer> mtlBuf = [metal_direct::mtlDevice(device)
      newBufferWithBytesNoCopy:ptr
                        length:static_cast<NSUInteger>(alignedSize)
                       options:MTLResourceStorageModeShared |
                               MTLResourceHazardTrackingModeUntracked
                   deallocator:^(void* pointer, NSUInteger /*len*/) {
                     releaseDirectDynamicBackingMem(pointer, alignedSize, viaNt);
                   }];
  if (!mtlBuf) {
    releaseDirectDynamicBackingMem(ptr, alignedSize, viaNt);
    return {};
  }
  outContents = ptr;
  return metal_direct::adoptNewRetained<WMT::Buffer>(mtlBuf);
#else
  (void)device;
  (void)size;
  return {};
#endif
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
                        bool hasMetalTexture, bool needsStagingBlit,
                        bool isManagedDiscrete) {
  if (!shouldTraceResourceHandle(handle)) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-resource] texture create handle=0x" << std::hex << handle.value
      << std::dec << " size=" << desc.width << "x" << desc.height << "x" << desc.depth
      << " levels=" << desc.levels
      << " usage=0x" << std::hex << static_cast<u32>(desc.usage) << std::dec
      << " fmt=" << static_cast<u32>(desc.format)
      << " pool=" << static_cast<u32>(desc.pool)
      << " type=" << static_cast<u32>(desc.type)
      << " metal=" << (hasMetalTexture ? 1 : 0)
      << " staging_blit=" << (needsStagingBlit ? 1 : 0)
      << " managed_discrete=" << (isManagedDiscrete ? 1 : 0);
  core::metalqueue::emitTextureTraceLine(out.str());
}

void traceSurfaceCreate(core::SurfaceHandle handle, const core::SurfaceDesc& desc,
                        bool hasMetalTexture) {
  if (!core::metalqueue::queueTraceEnabled()) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-resource] surface create handle=0x" << std::hex << handle.value
      << std::dec << " size=" << desc.width << "x" << desc.height
      << " usage=0x" << std::hex << static_cast<u32>(desc.usage) << std::dec
      << " fmt=" << static_cast<u32>(desc.format)
      << " pool=" << static_cast<u32>(desc.pool)
      << " msaa=" << static_cast<u32>(desc.multiSampleType)
      << " metal=" << (hasMetalTexture ? 1 : 0);
  core::metalqueue::emitTextureTraceLine(out.str());
}

void traceSurfaceAlias(core::SurfaceHandle handle,
                       core::TextureHandle texture,
                       u32 subresource,
                       TextureSubresource decoded,
                       const core::SurfaceDesc& desc,
                       bool usedParentTexture,
                       bool hasMetalTexture) {
  if (!shouldTraceResourceHandle(texture)) {
    return;
  }
  std::ostringstream out;
  out << "[dxmt9-resource] surface alias handle=0x" << std::hex << handle.value
      << " texture=0x" << texture.value << std::dec
      << " subresource=" << subresource
      << " mip=" << decoded.mipLevel
      << " slice=" << decoded.slice
      << " size=" << desc.width << "x" << desc.height
      << " usage=0x" << std::hex << static_cast<u32>(desc.usage) << std::dec
      << " fmt=" << static_cast<u32>(desc.format)
      << " parent=" << (usedParentTexture ? 1 : 0)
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
  if (!residencySet) {
    return;
  }
  for (const auto& cached : record.reorderedIndexCache) {
    if (cached.buffer) {
      residencySet->removeAllocation(cached.buffer.handle);
    }
  }
  if (record.isHeapBacked) {
    return;
  }
  if (record.renameRing.empty()) {
    if (record.buffer) {
      residencySet->removeAllocation(record.buffer.handle);
    }
    return;
  }
  for (const auto& entry : record.renameRing) {
    if (entry.buffer) {
      residencySet->removeAllocation(entry.buffer.handle);
    }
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
void reclaimArenaPending(Arena& arena, u64 completedSeqId,
                         HeapManager* heapManager,
                         ResidencySetTracker* residencySet) {
  arena.reclaimTrackedPending(completedSeqId, [heapManager, residencySet, completedSeqId](const auto& record) {
    (void)completedSeqId;
    DXMT_ASSERT(record.lastUsedSeqId <= completedSeqId);
    untrackRecordResidency(residencySet, record);
    releaseHeapIfBacked(heapManager, record);
  });
}
}  // namespace

void Pool::reclaimCompleted(u64 completedSeqId) {
  if (!retiredTextures_.empty()) {
    std::erase_if(retiredTextures_, [completedSeqId](const RetiredTexture& rt) {
      return rt.lastUsedSeqId <= completedSeqId;
    });
  }
  if (bufferArena_.hasPendingDestroy() ||
      textureArena_.hasPendingDestroy() ||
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
  retiredTextures_.clear();
  bufferArena_.clear([&](const BufferRecord& record) {
    untrackRecordResidency(residencySet_, record);
  });
  textureArena_.clear([&](const TextureRecord& record) {
    untrackRecordResidency(residencySet_, record);
  });
  surfaceArena_.clear([&](const SurfaceRecord& record) {
    untrackRecordResidency(residencySet_, record);
  });
  heapManager_.purgeAll();
}

bool Pool::markBufferDestroyAndGc(u64 handleValue, u64 completedSeqId) {
  bool heapRetired = false;
  const bool found = bufferArena_.markDestroyAndTryReclaim(
      handleValue, completedSeqId,
      [&](const BufferRecord& record) {
        if (record.isHeapBacked && record.heap.handle != 0) {
          heapRetired = true;
        }
        untrackRecordResidency(residencySet_, record);
        releaseHeapIfBacked(&heapManager_, record);
      });
  if (!found) {
    return false;
  }
  if (bufferArena_.hasPendingDestroy() ||
      textureArena_.hasPendingDestroy() ||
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
      handleValue, completedSeqId,
      [&](const TextureRecord& record) {
        if (record.isHeapBacked && record.heap.handle != 0) {
          heapRetired = true;
        }
        untrackRecordResidency(residencySet_, record);
        releaseHeapIfBacked(&heapManager_, record);
      });
  if (!found) {
    return false;
  }
  if (bufferArena_.hasPendingDestroy() ||
      textureArena_.hasPendingDestroy() ||
      surfaceArena_.hasPendingDestroy()) {
    reclaimCompleted(completedSeqId);
  } else if (heapRetired) {
    heapManager_.retireFreedHeaps(completedSeqId);
  }
  return true;
}

bool Pool::markSurfaceDestroyAndGc(u64 handleValue, u64 completedSeqId) {
  const bool found = surfaceArena_.markDestroyAndTryReclaim(
      handleValue, completedSeqId, [&](const SurfaceRecord& record) {
        untrackRecordResidency(residencySet_, record);
      });
  if (!found) {
    return false;
  }
  if (bufferArena_.hasPendingDestroy() ||
      textureArena_.hasPendingDestroy() ||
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
  const bool tryDirectMap =
      record.isDynamicRename && (desc.usage & core::UsageWriteOnly) != 0u;
  if (desc.pool != core::Pool::SystemMem && desc.pool != core::Pool::Scratch) {
    WMTBufferInfo info{};
    info.length = desc.size;
    info.options = static_cast<WMTResourceOptions>(
        WMTResourceStorageModeShared | WMTResourceHazardTrackingModeUntracked);
    if (tryDirectMap) {
      void* directPtr = nullptr;
      auto directBuf = allocateDirectDynamicBuffer(device, desc.size, directPtr);
      if (directBuf && directPtr) {
        record.buffer = std::move(directBuf);
        record.contents = directPtr;
        record.isDirectMapped = true;
        perf::countMetalBuffer(static_cast<std::size_t>(info.length));
        perf::countUseResource();
      }
    }
    if (!record.buffer) {
      const auto eligibility =
          heapManager_.classifyBuffer(info.length, desc.pool, desc.usage);
      if (eligibility.eligible) {
        WMT::Heap heap{};
        void* heapContents = nullptr;
        auto heapBuf = heapManager_.allocBuffer(eligibility.family, info.length,
                                                  info.options, heap, &heapContents);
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
          device, info.length, static_cast<MTLResourceOptions>(info.options),
          &record.contents);
      if (record.buffer) {
        perf::countMetalBuffer(static_cast<std::size_t>(info.length));
        perf::countUseResource();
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
      entry.lastUsedSeqId = 0;
      entry.isDirectMapped = record.isDirectMapped;
      record.renameRing.push_back(std::move(entry));
      record.renameActiveIndex = 0;
    }
  }
  if (record.contents == nullptr) {
    record.shadow.resize(static_cast<std::size_t>(desc.size));
  }
  const auto handle = bufferArena_.insert(std::move(record));
  if (auto* stored = bufferArena_.find(handle.value); stored && stored->buffer) {
    @autoreleasepool {
      [metal_direct::mtlBuffer(WMT::Buffer{stored->buffer.handle})
          setLabel:[NSString stringWithFormat:@"pool_buf_h0x%llx_len%llu",
                                              static_cast<unsigned long long>(handle.value),
                                              static_cast<unsigned long long>(desc.size)]];
    }
    if (stored->isHeapBacked) {
      heapManager_.retainHeapMember(stored->heap.handle, 0);
    } else if (residencySet_) {
      residencySet_->addAllocation(stored->buffer.handle);
    }
  }
  return handle;
}

bool Pool::exportSharedBuffer(core::BufferHandle handle,
                              SharedBufferBacking& out) const {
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

core::TextureHandle Pool::createTexture(WMT::Device device,
                                          const core::BackendLimits& limits,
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
    info.options = desc.shared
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
    const auto footprint = static_cast<std::uint64_t>(bpp) *
                            static_cast<std::uint64_t>(info.width) *
                            static_cast<std::uint64_t>(info.height) *
                            static_cast<std::uint64_t>(info.depth);
    if (convert::formatNeedsShaderReadSwizzle(desc.format) &&
        !formatPolicy.needsShaderReadView &&
        ((desc.usage & core::UsageRenderTarget) != 0 ||
         (desc.usage & core::UsageDepthStencil) != 0)) {
      perf::countTexturePixelFormatViewSuppressedRt(footprint);
    }
    const auto eligibility = heapManager_.classifyTexture(footprint, desc.pool, desc.usage);
    if (eligibility.eligible) {
      WMT::Heap heap{};
      auto heapTex = heapManager_.allocTexture(eligibility.family, info, heap);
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
    if (record.texture && formatPolicy.needsShaderReadView) {
      record.shaderReadTexture = metal_direct::newTextureViewDirect(
          WMT::Texture{record.texture.handle}, info.pixel_format, info.type,
          0, info.mipmap_level_count, 0,
          convert::toShaderReadViewSliceCount(desc.type),
          formatPolicy.shaderReadSwizzle);
    }
    if (record.texture && formatPolicy.supportsSrgbView) {
      record.srgbShaderReadTexture = metal_direct::newTextureViewDirect(
          WMT::Texture{record.texture.handle}, formatPolicy.srgbPixelFormat, info.type,
          0, info.mipmap_level_count, 0,
          convert::toShaderReadViewSliceCount(desc.type),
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
    record.gpuResourceId = metal_direct::textureGpuResourceId(
        WMT::Texture{record.texture.handle});
    record.shaderReadGpuResourceId = metal_direct::textureGpuResourceId(
        WMT::Texture{record.shaderReadTexture.handle});
    record.srgbShaderReadGpuResourceId = metal_direct::textureGpuResourceId(
        WMT::Texture{record.srgbShaderReadTexture.handle});
  }
  const auto handle = textureArena_.insert(std::move(record));
  auto* stored = textureArena_.find(handle.value);
  @autoreleasepool {
    if (stored && stored->texture) {
      [metal_direct::mtlTexture(WMT::Texture{stored->texture.handle})
          setLabel:[NSString stringWithFormat:@"pool_tex_h0x%llx_fmt%u_%ux%ux%u_l%u",
                                              static_cast<unsigned long long>(handle.value),
                                              static_cast<unsigned>(desc.format),
                                              std::max(1u, desc.width),
                                              std::max(1u, desc.height),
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
  if (stored && stored->isHeapBacked) {
    heapManager_.retainHeapMember(stored->heap.handle, 0);
  } else if (stored && stored->texture && residencySet_) {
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

bool Pool::exportSharedTexture(core::TextureHandle handle,
                               SharedTextureBacking& out) const {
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
  record.gpuResourceId = metal_direct::textureGpuResourceId(
      WMT::Texture{record.texture.handle});
  record.shaderReadGpuResourceId = metal_direct::textureGpuResourceId(
      WMT::Texture{record.shaderReadTexture.handle});
  record.srgbShaderReadGpuResourceId = metal_direct::textureGpuResourceId(
      WMT::Texture{record.srgbShaderReadTexture.handle});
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

core::SurfaceHandle Pool::createSurface(WMT::Device device,
                                          const core::BackendLimits& limits,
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
    info.options = desc.shared
        ? baseStorage
        : static_cast<WMTResourceOptions>(baseStorage | WMTResourceHazardTrackingModeUntracked);
    info.usage = formatPolicy.usage;
    const bool eligibleMemoryless =
        hasUnifiedMemory_ && supportsApple3_ && desc.discardable && !desc.lockable &&
        !desc.shared && (desc.depthStencil || sc > 1u) &&
        baseStorage == WMTResourceStorageModePrivate;
    if (eligibleMemoryless) {
      WMTTextureInfo mlInfo = info;
      mlInfo.options = static_cast<WMTResourceOptions>(MTLResourceStorageModeMemoryless);
      mlInfo.usage = WMTTextureUsageRenderTarget;
      record.texture = metal_direct::newTextureDirect(device, mlInfo);
      if (record.texture) {
        record.isMemoryless = true;
      }
    }
    if (!record.texture) {
      record.texture = metal_direct::newTextureDirect(device, info);
      if (record.texture && formatPolicy.supportsSrgbView) {
        WMTTextureSwizzleChannels swizzle{
            WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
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
    record.undefinedAspectMask = !desc.shared ? 0x7u : 0u;
  }
  const auto handle = surfaceArena_.insert(std::move(record));
  auto* stored = surfaceArena_.find(handle.value);
  if (stored) {
    @autoreleasepool {
      if (stored->texture) {
        [metal_direct::mtlTexture(WMT::Texture{stored->texture.handle})
            setLabel:[NSString stringWithFormat:@"pool_rt_h0x%llx_fmt%u_%ux%u_msaa%u%s",
                                                static_cast<unsigned long long>(handle.value),
                                                static_cast<unsigned>(desc.format),
                                                std::max(1u, desc.width),
                                                std::max(1u, desc.height),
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

bool Pool::exportSharedSurface(core::SurfaceHandle handle,
                               SharedSurfaceBacking& out) const {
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

core::SurfaceHandle Pool::createSurfaceForTexture(core::TextureHandle textureHandle,
                                                    u32 level,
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
  if (textureRecord->desc.type != core::TextureType::Cube &&
      subresource.mipLevel == 0 && desc.width == textureRecord->desc.width &&
      desc.height == textureRecord->desc.height) {
    record.texture = WMT::Reference<WMT::Texture>(parentTexture);
    usedParentTexture = true;
  } else {
    WMTTextureSwizzleChannels swizzle{
        WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
        WMTTextureSwizzleBlue, WMTTextureSwizzleAlpha};
    id<MTLTexture> parentMtl = metal_direct::mtlTexture(parentTexture);
    const auto parentType = static_cast<WMTTextureType>([parentMtl textureType]);
    const auto parentFormat = static_cast<WMTPixelFormat>([parentMtl pixelFormat]);
    const auto viewType = textureRecord->desc.type == core::TextureType::Cube
                              ? WMTTextureType2D
                              : parentType;
    auto view = metal_direct::newTextureViewDirect(
        parentTexture, parentFormat, viewType,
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
      WMTTextureSwizzleChannels swizzle{
          WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
          WMTTextureSwizzleBlue, WMTTextureSwizzleAlpha};
      const auto parentType = static_cast<WMTTextureType>([parentMtl textureType]);
      const auto viewType = textureRecord->desc.type == core::TextureType::Cube
                                ? WMTTextureType2D
                                : parentType;
      record.srgbTexture = metal_direct::newTextureViewDirect(
          parentTexture, srgbFormat, viewType,
          subresource.mipLevel, 1, subresource.slice, 1, swizzle);
    }
  }
  const auto handle = surfaceArena_.insert(std::move(record));
  const auto* stored = surfaceArena_.find(handle.value);
  traceSurfaceAlias(handle, textureHandle, level, subresource, desc, usedParentTexture,
                    stored && stored->texture);
  return handle;
}

bool Pool::promoteMemorylessSurfaceToPrivate(WMT::Device device,
                                           const core::BackendLimits& limits,
                                           core::Handle handle,
                                           u64 retireSeqId) {
  bool promoted = false;
  surfaceArena_.update(handle.value, [&](SurfaceRecord& record) {
    if (!record.isMemoryless) {
      promoted = static_cast<bool>(record.texture);
      return;
    }
    const auto formatPolicy = convert::toFormatMetalPolicy(record.desc, limits);
    const uint32_t sc = std::max(1u, core::sampleCount(record.desc.multiSampleType));
    WMTTextureInfo info{};
    info.type = convert::toTextureType(
        core::TextureType::TwoD, record.desc.multiSampleType != core::MultiSampleType::None);
    info.pixel_format = formatPolicy.pixelFormat;
    info.width = std::max(1u, record.desc.width);
    info.height = std::max(1u, record.desc.height);
    info.depth = 1;
    info.mipmap_level_count = 1;
    info.sample_count = sc;
    info.array_length = 1;
    info.options = record.desc.shared
        ? WMTResourceStorageModePrivate
        : static_cast<WMTResourceOptions>(
              WMTResourceStorageModePrivate | WMTResourceHazardTrackingModeUntracked);
    info.usage = formatPolicy.usage;
    auto privTex = metal_direct::newTextureDirect(device, info);
    if (!privTex) {
      return;
    }
    WMT::Reference<WMT::Texture> privSrgb{};
    if (formatPolicy.supportsSrgbView) {
      WMTTextureSwizzleChannels swizzle{
          WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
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
                                              std::max(1u, record.desc.height),
                                              sc]];
    }
    if (record.texture) {
      retiredTextures_.push_back(
          RetiredTexture{std::move(record.texture), std::max(retireSeqId, record.lastUsedSeqId)});
    }
    record.texture = std::move(privTex);
    record.srgbTexture = std::move(privSrgb);
    record.isMemoryless = false;
    record.undefinedAspectMask = 0x7u;
    if (residencySet_) {
      residencySet_->addAllocation(record.texture.handle);
    }
    promoted = true;
  });
  return promoted;
}

void Pool::setSurfaceUndefinedAspectMask(core::Handle handle,
                                         std::uint8_t mask) noexcept {
  surfaceArena_.update(handle.value, [mask](SurfaceRecord& record) {
    if (!record.aliasTexture && !record.desc.shared) {
      record.undefinedAspectMask = static_cast<std::uint8_t>(mask & 0x7u);
    }
  });
}

void Pool::updateSurfaceUndefinedAspectMask(core::Handle handle,
                                            std::uint8_t clearBits,
                                            std::uint8_t setBits) noexcept {
  surfaceArena_.update(handle.value, [clearBits, setBits](SurfaceRecord& record) {
    if (!record.aliasTexture && !record.desc.shared) {
      record.undefinedAspectMask = static_cast<std::uint8_t>(
          ((record.undefinedAspectMask & ~clearBits) | setBits) & 0x7u);
    }
  });
}

bool Pool::readbackSharedTextureLevel(core::TextureHandle handle,
                                      u32 level,
                                      u32 width,
                                      u32 height,
                                      u32 depth,
                                      u32 pitch,
                                      u32 slicePitch,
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
  const u32 readImagePitch =
      desc.type == core::TextureType::Volume ? imagePitch : 0u;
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
    core::Format format, u32 width, u32 height, u32 depth, u32 pitch,
    u32 slicePitch, std::span<const std::uint8_t> bytes,
    std::vector<std::uint8_t>& scratch) {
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
          auto* row = reinterpret_cast<std::uint16_t*>(
              slice + static_cast<std::size_t>(y) * rowBytes);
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

Pool::InlineTextureUploadTarget Pool::inspectTextureForInlineUpload(
    core::TextureHandle handle, u32 level) const {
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

Pool::TextureUploadStageResult
Pool::stageTextureUploadWithOutcome(WMT::Device device,
                                    core::TextureHandle handle,
                                    u32 level,
                                    u32 width,
                                    u32 height,
                                    u32 depth,
                                    u32 pitch,
                                    u32 slicePitch,
                                    const std::uint8_t* bytes,
                                    std::size_t byteCount,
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
      result.destinationPresent &&
      textureUploadSubresourceValid(desc.type, desc.levels, level);
  if (!result.destinationPresent || !result.physicalBackingPresent ||
      !result.subresourceValid || byteCount == 0) {
    return result;
  }

  thread_local std::vector<u8> tlsScratch;
  const auto normalized =
      normalizeTextureUploadBytes(desc.format, width, height, depth, pitch,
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
      slicePitch != 0 ? slicePitch
                      : pitch * core::formatRowCount(desc.format, height);
  const u32 uploadImagePitch =
      desc.type == core::TextureType::Volume ? imagePitch : 0u;

  if (!needsStagingBlit && !forceStagingBlit) {
    [metal_direct::mtlTexture(texture)
        replaceRegion:MTLRegionMake3D(0, 0, 0, mipWidth, mipHeight, mipDepth)
          mipmapLevel:mipLevel
                slice:slice
            withBytes:normalized.data()
          bytesPerRow:pitch
        bytesPerImage:uploadImagePitch];
    if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
            dxmt9::core::CopyMaterializationOwner::Unix)) {
      ledger->record(dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
                     normalized.size());
    }
    return result;
  }

  if (isManagedDiscrete) {
    perf::countManagedTextureUploadBlit(byteCount);
  }
  id<MTLTexture> destMtlTex = metal_direct::mtlTexture(texture);
  WMTTextureInfo stagingInfo{};
  stagingInfo.type = desc.type == core::TextureType::Volume
                         ? WMTTextureType3D
                         : WMTTextureType2D;
  stagingInfo.pixel_format = static_cast<WMTPixelFormat>([destMtlTex pixelFormat]);
  stagingInfo.width = mipWidth;
  stagingInfo.height = mipHeight;
  stagingInfo.depth = mipDepth;
  stagingInfo.mipmap_level_count = 1;
  stagingInfo.sample_count = 1;
  stagingInfo.array_length = 1;
  stagingInfo.options = WMTResourceStorageModeShared;
  stagingInfo.usage = WMTTextureUsageShaderRead;
  auto stagingTexture = metal_direct::newTextureDirect(device, stagingInfo);
  if (!stagingTexture) {
    return result;
  }
  id<MTLTexture> stagingMtlTex =
      metal_direct::mtlTexture(WMT::Texture{stagingTexture.handle});
  if (dxmt9::util::shouldLog(dxmt9::util::LogLevel::Debug)) {
    @autoreleasepool {
      [stagingMtlTex setLabel:[NSString stringWithFormat:@"pool_staging_h0x%llx_l%u_%ux%u",
                                                         static_cast<unsigned long long>(
                                                             textureRef.handle),
                                                         mipLevel, mipWidth, mipHeight]];
    }
  }
  {
    [stagingMtlTex
        replaceRegion:MTLRegionMake3D(0, 0, 0, mipWidth, mipHeight, mipDepth)
          mipmapLevel:0
                slice:0
            withBytes:normalized.data()
          bytesPerRow:pitch
        bytesPerImage:uploadImagePitch];
    if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
            dxmt9::core::CopyMaterializationOwner::Unix)) {
      ledger->record(dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
                     normalized.size());
    }
  }
  StagingCopy out;
  out.stagingTexture = std::move(stagingTexture);
  out.destTexture = textureRef;
  // TLA+: ResourceLifetime!StageInitializerUpload / NoUseAfterFree.
  // The initializer upload is outside the chunk seqId timeline, so its
  // retained destination is the production owner represented by
  // initializerState = "Pending" in the model.
  DXMT_ASSERT(lifetime::pendingInitializerReferenceSafe(
      true, out.destTexture.handle != 0));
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

std::optional<Pool::StagingCopy>
Pool::stageTextureUpload(WMT::Device device,
                          core::TextureHandle handle,
                          u32 level,
                          u32 width,
                          u32 height,
                          u32 depth,
                          u32 pitch,
                          u32 slicePitch,
                          const std::uint8_t* bytes,
                          std::size_t byteCount) {
  return stageTextureUploadWithOutcome(device, handle, level, width, height, depth,
                                       pitch, slicePitch, bytes, byteCount)
      .staging;
}

namespace {

// TLA+: ProducerMarkReclaim!StampMark(r) — this is the single reducer used by
// scalar and bounded snapshot marking. A captured backing always raises the
// logical record watermark, even when its concrete ring entry has already
// rotated away; that logical stamp is what keeps the record resident. A
// logical/current stamp additionally raises the backing that is active at the
// instant the arena lock reaches the record.
void applyBufferUseStamp(BufferRecord& rec, const BufferUseStamp& stamp,
                         u64 seqId) {
  rec.lastUsedSeqId = markStampUpper(rec.lastUsedSeqId, seqId);
  if (!rec.hasVersionedBacking()) {
    return;
  }

  if (stamp.backing == 0) {
    if (rec.renameActiveIndex < rec.renameRing.size()) {
      auto& active = rec.renameRing[rec.renameActiveIndex];
      active.lastUsedSeqId = markStampUpper(active.lastUsedSeqId, seqId);
      // TLA+: BufferBackingVersioning.LogicalWatermarkCoversEveryBacking.
      DXMT_ASSERT(active.lastUsedSeqId <= rec.lastUsedSeqId);
    }
    return;
  }

  for (auto& entry : rec.renameRing) {
    if (entry.buffer && entry.buffer.handle == stamp.backing) {
      entry.lastUsedSeqId = markStampUpper(entry.lastUsedSeqId, seqId);
      // TLA+: BufferBackingVersioning.LogicalWatermarkCoversEveryBacking.
      DXMT_ASSERT(entry.lastUsedSeqId <= rec.lastUsedSeqId);
      return;
    }
  }
  // A missing captured backing is intentionally a logical-only mark. The
  // caller's snapshot validation owns the validity proof; this branch keeps
  // stale/rotated snapshots from suppressing the record lifetime stamp.
}

}  // namespace

// TLA+: ProducerMarkReclaim!StampMark(r) — every mark* entry point below
// writes the record watermark through the shared `markStampUpper` predicate,
// which is the model's monotone max. The producer↔queue concurrency track
// moves these call sites off `CommandQueue::mutex_` (T2a); the value they
// compute must be identical when it does.
void Pool::markBufferUse(core::Handle handle, u64 seqId) {
  if (!handle) return;
  bufferArena_.update(handle.value, [seqId](BufferRecord& rec) {
    applyBufferUseStamp(rec, BufferUseStamp{}, seqId);
  });
}

void Pool::markBufferSnapshotUse(core::Handle handle,
                                 const core::DrawBufferBindingSnapshot& snapshot,
                                 u64 seqId) {
  if (!handle || !snapshot.valid()) return;
  const BufferUseStamp stamp{
      .handle = handle,
      .backing = snapshot.metalHandle,
  };
  bufferArena_.update(handle.value, [seqId, stamp](BufferRecord& rec) {
    applyBufferUseStamp(rec, stamp, seqId);
  });
}

void Pool::markBufferSnapshotUsesBatch(const BufferUseStampBatch& stamps,
                                       u64 seqId) {
  if (stamps.empty()) {
    return;
  }
  bufferArena_.updateMany(
      stamps.span(),
      [](const BufferUseStamp& stamp) { return stamp.handle.value; },
      [seqId](BufferRecord& rec, const BufferUseStamp& stamp) {
        applyBufferUseStamp(rec, stamp, seqId);
      });
}

core::ChunkBufferBindingSnapshot
Pool::captureChunkBufferBinding(core::Handle handle) const noexcept {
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
    capture.snapshot.byteSize = rec.desc.size;
    capture.snapshot.contentRevision = rec.contentRevision;
    if (rec.renameActiveIndex < rec.renameRing.size()) {
      capture.backingResidency =
          rec.renameRing[rec.renameActiveIndex].replayResidency;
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
      entries,
      [](const core::ChunkHandleEntry& entry) { return entry.handle.value; },
      [&](const BufferRecord* rec, const core::ChunkHandleEntry& entry,
          std::size_t) {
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
            capture.snapshot.byteSize = rec->desc.size;
            capture.snapshot.contentRevision = rec->contentRevision;
            if (rec->renameActiveIndex < rec->renameRing.size()) {
              capture.backingResidency =
                  rec->renameRing[rec->renameActiveIndex].replayResidency;
            }
          }
        }
        missingRequired |= capture.requiresCapturedBacking &&
                           !capture.snapshot.valid();
        snapshots.push_back(std::move(capture));
        return true;
      },
      []() { return true; });
  return missingRequired
             ? core::ChunkBufferBindingCaptureResult::MissingRequired
             : core::ChunkBufferBindingCaptureResult::Complete;
}

CapturedBufferSnapshotStatus Pool::validateCapturedBufferSnapshot(
    core::Handle handle,
    const core::DrawBufferBindingSnapshot& snapshot) const noexcept {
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
      if (entry.buffer && entry.buffer.handle == snapshot.metalHandle) {
        status = CapturedBufferSnapshotStatus::Valid;
        return;
      }
    }
  });
  return status;
}

core::DrawBufferBindingSnapshot
Pool::snapshotBufferBinding(core::Handle handle) const noexcept {
  return captureChunkBufferBinding(handle).snapshot;
}

BufferVersionObservation Pool::observeBufferVersion(core::Handle handle) const noexcept {
  using Status = BufferVersionObservationStatus;
  BufferVersionObservation observation;
  if (!handle) return observation;
  try {
    observation.status = Status::MissingBuffer;
    bufferArena_.inspect(handle.value, [&](const BufferRecord& record) {
      if (!record.desc.size ||
          record.desc.size > std::numeric_limits<std::size_t>::max() ||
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
        if (!active.buffer || active.buffer.handle != record.buffer.handle ||
            !active.contents || active.contents != record.contents) {
          observation.status = Status::InvalidBacking;
          return;
        }
      }
      // Assign facts only after complete qualification; rejection exposes no
      // partial logical identity/revision that could be mistaken for evidence.
      observation = {.status = Status::Valid,
                     .buffer = handle,
                     .byteSize = record.desc.size,
                     .contentRevision = record.contentRevision,
                     .hasVersionedBacking = versioned,
                     .currentBacking = {.metalHandle = record.buffer.handle,
                                        .byteSize = record.desc.size}};
    });
  } catch (...) {
    observation = {.status = Status::InspectionFailed};
  }
  return observation;
}

namespace {

BufferReadProofResult bufferReadRequestShape(const BufferReadProofRequest& request) noexcept {
  if (!request.buffer || !request.sourceSequence ||
      request.completedSequence >= request.sourceSequence ||
      !request.limits.maxRanges ||
      request.limits.maxRanges > std::numeric_limits<std::uint32_t>::max() ||
      !request.limits.maxReadBytes ||
      request.limits.maxReadBytes > std::numeric_limits<std::size_t>::max() ||
      request.ranges.empty()) return {};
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

ValidatedBufferRead validateLockedBufferRead(
    const BufferReadProofRequest& request, const BufferRecord& record) noexcept {
  using Status = BufferReadProofStatus;
  const auto reject = [](Status status, std::uint32_t range =
      std::numeric_limits<std::uint32_t>::max()) -> ValidatedBufferRead {
    return {.status = status, .failedRange = range};
  };
  if (record.hasVersionedBacking() != request.snapshot.has_value())
    return reject(Status::BackingRouteMismatch);
  if (!record.desc.size ||
      record.desc.size > std::numeric_limits<std::size_t>::max() ||
      request.expectedBytes.size() != record.desc.size)
    return reject(Status::InvalidExpectedExtent);
  if (record.lastUsedSeqId < request.sourceSequence)
    return reject(Status::UnretainedBacking);
  const std::uint8_t* actual = nullptr;
  if (request.snapshot) {
    const auto& snapshot = *request.snapshot;
    if (!snapshot.valid() || snapshot.byteSize != record.desc.size ||
        !snapshot.contentsAddress) return reject(Status::InvalidSnapshot);
    for (const auto& entry : record.renameRing) {
      if (!entry.buffer || entry.buffer.handle != snapshot.metalHandle) continue;
      if (!entry.contents ||
          snapshot.contentsAddress != static_cast<std::uint64_t>(
              reinterpret_cast<std::uintptr_t>(entry.contents)))
        return reject(Status::InvalidSnapshot);
      if (entry.lastUsedSeqId < request.sourceSequence)
        return reject(Status::UnretainedBacking);
      actual = static_cast<const std::uint8_t*>(entry.contents);
      break;
    }
    if (!actual) return reject(Status::InvalidSnapshot);
    // NOOVERWRITE can change this backing outside the old footprint.
    // A current logical revision is not an old ring-entry content epoch.
  } else {
    if (!record.buffer || !record.contents)
      return reject(Status::BackingUnavailable);
    actual = static_cast<const std::uint8_t*>(record.contents);
  }
  const auto actualAddress = reinterpret_cast<std::uintptr_t>(actual);
  const auto expectedAddress = reinterpret_cast<std::uintptr_t>(request.expectedBytes.data());
  if (!expectedAddress) return reject(Status::InvalidRequest);
  if (record.desc.size - 1u >
          std::numeric_limits<std::uintptr_t>::max() - actualAddress ||
      record.desc.size - 1u >
          std::numeric_limits<std::uintptr_t>::max() - expectedAddress)
    return reject(Status::ArithmeticOverflow);
  std::uint64_t total = 0u;
  for (std::size_t index = 0u; index < request.ranges.size(); ++index) {
    const auto range = request.ranges[index];
    const auto failedRange = static_cast<std::uint32_t>(index);
    if (!range.byteSize) return reject(Status::InvalidRequest, failedRange);
    if (range.byteOffset > std::numeric_limits<std::uint64_t>::max() - range.byteSize ||
        total > std::numeric_limits<std::uint64_t>::max() - range.byteSize)
      return reject(Status::ArithmeticOverflow, failedRange);
    if (range.byteOffset > record.desc.size ||
        range.byteSize > record.desc.size - range.byteOffset)
      return reject(Status::InvalidRange, failedRange);
    total += range.byteSize;
    if (total > request.limits.maxReadBytes)
      return reject(Status::CapacityExceeded, failedRange);
  }
  return {.status = Status::Valid, .actual = actual, .bytes = total};
}

BufferReadProofResult compareLockedBufferRead(
    const BufferReadProofRequest& request, const ValidatedBufferRead& validated) noexcept {
  if (validated.status != BufferReadProofStatus::Valid)
    return {.status = validated.status, .failedRange = validated.failedRange};
  for (std::size_t index = 0u; index < request.ranges.size(); ++index) {
    const auto range = request.ranges[index];
    const auto offset = static_cast<std::size_t>(range.byteOffset);
    const auto bytes = static_cast<std::size_t>(range.byteSize);
    if (std::memcmp(validated.actual + offset,
                    request.expectedBytes.data() + offset, bytes) != 0)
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
  const auto reject = [](Status status, std::uint32_t request =
      std::numeric_limits<std::uint32_t>::max(), std::uint32_t range =
      std::numeric_limits<std::uint32_t>::max()) -> BufferReadProofBatchResult {
    return {.status = status, .failedRequest = request, .failedRange = range};
  };
  if (requests.empty() || !limits.maxRequests ||
      limits.maxRequests > kBufferReadProofBatchMaxRequests || !limits.maxRanges ||
      limits.maxRanges > kBufferReadProofBatchMaxRanges || !limits.maxReadBytes ||
      limits.maxReadBytes > std::numeric_limits<std::size_t>::max()) return {};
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
              result = reject(compared.status, static_cast<std::uint32_t>(index), compared.failedRange);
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
  textureArena_.update(handle.value, [seqId](TextureRecord& rec) {
    rec.lastUsedSeqId = markStampUpper(rec.lastUsedSeqId, seqId);
  });
}

void Pool::markSurfaceUse(core::Handle handle, u64 seqId) {
  if (!handle) return;
  core::Handle aliasTex{};
  surfaceArena_.update(handle.value, [seqId, &aliasTex](SurfaceRecord& rec) {
    rec.lastUsedSeqId = markStampUpper(rec.lastUsedSeqId, seqId);
    aliasTex = rec.aliasTexture;
  });
  if (aliasTex) {
    markTextureUse(aliasTex, seqId);
  }
}

u64 Pool::textureLastUsedSeqId(core::Handle handle) const noexcept {
  if (!handle) return 0;
  u64 seq = 0;
  textureArena_.inspect(handle.value, [&seq](const TextureRecord& rec) {
    seq = rec.lastUsedSeqId;
  });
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

void Pool::markDrawResources(const core::FlatDrawStateRecord& hot, u64 seqId) {
  markBufferUse(hot.indexBuffer, seqId);
  for (auto handle : hot.streamBuffers) {
    markBufferUse(handle, seqId);
  }
  for (auto handle : hot.textures) {
    markTextureUse(handle, seqId);
  }
  for (const auto& rt : hot.colorAttachments) {
    markSurfaceUse(rt.handle, seqId);
  }
  markSurfaceUse(hot.depthStencil.handle, seqId);
}

void Pool::markBufferUsesBatch(std::span<const core::Handle> handles,
                               u64 seqId) {
  bufferArena_.updateMany(handles, [seqId](BufferRecord& rec) {
    rec.lastUsedSeqId = markStampUpper(rec.lastUsedSeqId, seqId);
    if (rec.hasVersionedBacking() && rec.renameActiveIndex < rec.renameRing.size()) {
      auto& active = rec.renameRing[rec.renameActiveIndex];
      active.lastUsedSeqId = markStampUpper(active.lastUsedSeqId, seqId);
      DXMT_ASSERT(active.lastUsedSeqId <= rec.lastUsedSeqId);
    }
  });
}

void Pool::markTextureUsesBatch(std::span<const core::Handle> handles,
                                u64 seqId) {
  textureArena_.updateMany(handles, [seqId](TextureRecord& rec) {
    rec.lastUsedSeqId = markStampUpper(rec.lastUsedSeqId, seqId);
  });
}

void Pool::markSurfaceUsesBatch(std::span<const core::Handle> handles,
                                u64 seqId) {
  if (handles.empty()) {
    return;
  }
  std::array<core::Handle, 64> stackAliases{};
  std::size_t stackCount = 0u;
  std::vector<core::Handle> overflowAliases;
  surfaceArena_.updateMany(handles, [seqId, &stackAliases, &stackCount, &overflowAliases](SurfaceRecord& rec) {
    rec.lastUsedSeqId = markStampUpper(rec.lastUsedSeqId, seqId);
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

void Pool::markClearResources(const core::ClearDesc& desc, u64 seqId) {
  if (desc.clearColor) {
    for (const auto& attachment : desc.colorAttachments) {
      markSurfaceUse(attachment.handle, seqId);
    }
  }
  if (desc.clearDepth || desc.clearStencil) {
    markSurfaceUse(desc.depthStencil.handle, seqId);
  }
}

void Pool::markSurfaceCopyResources(const core::SurfaceCopyDesc& desc, u64 seqId) {
  markSurfaceUse(desc.source, seqId);
  markSurfaceUse(desc.destination, seqId);
}

void Pool::markStretchResources(const core::StretchRectDesc& desc, u64 seqId) {
  markSurfaceUse(desc.source, seqId);
  markSurfaceUse(desc.destination, seqId);
}

void Pool::markReadbackResources(const core::ReadbackDesc& desc, u64 seqId) {
  markSurfaceUse(desc.source, seqId);
  markSurfaceUse(desc.destination, seqId);
}

void Pool::markColorFillResources(const core::ColorFillDesc& desc, u64 seqId) {
  markSurfaceUse(desc.destination, seqId);
}

void Pool::markDepthResolveResources(const core::DepthResolveDesc& desc, u64 seqId) {
  // R-FORMAT-11: both endpoints resolve through the surface table — the
  // encoder calls findSurface() on each (msaaDepth = render-pass depth
  // texture, intzDest = the INTZ texture's level-0 surface used as the
  // resolve target). Mirrors markStretchResources / markReadbackResources.
  markSurfaceUse(desc.msaaDepth, seqId);
  markSurfaceUse(desc.intzDest, seqId);
}

void Pool::markGenerateMipmapsResources(
    const core::GenerateMipmapsDesc& desc, u64 seqId) {
  markTextureUse(desc.texture, seqId);
}

ReorderedIndexBufferLookup Pool::findReorderedIndexBuffer(
    u64 sourceHandle,
    ReorderedIndexBufferCacheKey key,
    u64 seqId,
    u64 completedSeqId) {
  ReorderedIndexBufferLookup result{};
  if (sourceHandle == 0) {
    return result;
  }

  bufferArena_.update(sourceHandle, [&](BufferRecord& record) {
    if (key.sourceRevision == 0) {
      key.sourceRevision = record.contentRevision;
    }

    auto& entries = record.reorderedIndexCache;
    entries.erase(
        std::remove_if(entries.begin(), entries.end(), [&](const auto& entry) {
          const bool evict =
              ((!entry.buffer && !entry.rejected) ||
               entry.key.sourceRevision != record.contentRevision) &&
              entry.lastUsedSeqId <= completedSeqId;
          if (evict && residencySet_ && entry.buffer) {
            residencySet_->removeAllocation(entry.buffer.handle);
          }
          return evict;
        }),
        entries.end());

    for (auto& entry : entries) {
      if (entry.key == key && (entry.buffer || entry.rejected)) {
        entry.lastUsedSeqId = std::max(entry.lastUsedSeqId, seqId);
        result.buffer = WMT::Buffer{entry.buffer.handle};
        result.byteCount = entry.byteCount;
        result.hit = true;
        result.rejected = entry.rejected;
        return;
      }
    }
  });

  return result;
}

bool Pool::rememberRejectedReorderedIndexBuffer(
    u64 sourceHandle,
    ReorderedIndexBufferCacheKey key,
    u64 seqId,
    u64 completedSeqId) {
  bool remembered = false;
  if (sourceHandle == 0) {
    return remembered;
  }

  bufferArena_.update(sourceHandle, [&](BufferRecord& record) {
    if (key.sourceRevision == 0) {
      key.sourceRevision = record.contentRevision;
    }

    auto& entries = record.reorderedIndexCache;
    entries.erase(
        std::remove_if(entries.begin(), entries.end(), [&](const auto& entry) {
          const bool evict =
              ((!entry.buffer && !entry.rejected) ||
               entry.key.sourceRevision != record.contentRevision) &&
              entry.lastUsedSeqId <= completedSeqId;
          if (evict && residencySet_ && entry.buffer) {
            residencySet_->removeAllocation(entry.buffer.handle);
          }
          return evict;
        }),
        entries.end());

    for (auto& entry : entries) {
      if (entry.key == key) {
        entry.lastUsedSeqId = std::max(entry.lastUsedSeqId, seqId);
        if (!entry.buffer) {
          entry.byteCount = 0;
          entry.rejected = true;
        }
        remembered = true;
        return;
      }
    }

    ReorderedIndexBufferCacheEntry entry{};
    entry.key = key;
    entry.lastUsedSeqId = seqId;
    entry.rejected = true;
    entries.push_back(std::move(entry));
    remembered = true;

    constexpr std::size_t kMaxReorderedIndexEntriesPerSource = 64;
    if (entries.size() > kMaxReorderedIndexEntriesPerSource) {
      entries.erase(
          std::remove_if(entries.begin(), entries.end(), [&](const auto& oldEntry) {
            return oldEntry.lastUsedSeqId <= completedSeqId &&
                   oldEntry.key != key;
          }),
          entries.end());
    }
    if (entries.size() > kMaxReorderedIndexEntriesPerSource) {
      const auto oldestRejected = std::min_element(
          entries.begin(), entries.end(), [&](const auto& lhs, const auto& rhs) {
            if (lhs.key == key) {
              return false;
            }
            if (rhs.key == key) {
              return true;
            }
            if (lhs.rejected != rhs.rejected) {
              return lhs.rejected;
            }
            return lhs.lastUsedSeqId < rhs.lastUsedSeqId;
          });
      if (oldestRejected != entries.end() &&
          oldestRejected->rejected &&
          oldestRejected->key != key) {
        entries.erase(oldestRejected);
      }
    }
  });

  return remembered;
}

ReorderedIndexBufferLookup Pool::getOrCreateReorderedIndexBuffer(
    WMT::Device device,
    u64 sourceHandle,
    ReorderedIndexBufferCacheKey key,
    std::span<const std::uint8_t> bytes,
    u64 seqId,
    u64 completedSeqId) {
  ReorderedIndexBufferLookup result{};
  if (!device || sourceHandle == 0 || bytes.empty()) {
    return result;
  }

  bufferArena_.update(sourceHandle, [&](BufferRecord& record) {
    if (key.sourceRevision == 0) {
      key.sourceRevision = record.contentRevision;
    }

    auto& entries = record.reorderedIndexCache;
    entries.erase(
        std::remove_if(entries.begin(), entries.end(), [&](const auto& entry) {
          const bool evict =
              ((!entry.buffer && !entry.rejected) ||
               entry.key.sourceRevision != record.contentRevision) &&
              entry.lastUsedSeqId <= completedSeqId;
          if (evict && residencySet_ && entry.buffer) {
            residencySet_->removeAllocation(entry.buffer.handle);
          }
          return evict;
        }),
        entries.end());

    ReorderedIndexBufferCacheEntry* rejectedEntry = nullptr;
    for (auto& entry : entries) {
      if (entry.key != key) {
        continue;
      }
      if (entry.buffer) {
        entry.lastUsedSeqId = std::max(entry.lastUsedSeqId, seqId);
        result.buffer = WMT::Buffer{entry.buffer.handle};
        result.byteCount = entry.byteCount;
        result.hit = true;
        return;
      }
      if (entry.rejected) {
        rejectedEntry = &entry;
        break;
      }
    }

    auto buffer = metal_direct::newBufferWithBytesDirect(
        device, bytes.data(), bytes.size(),
        MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked);
    if (!buffer) {
      return;
    }
    if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
            dxmt9::core::CopyMaterializationOwner::Unix)) {
      ledger->record(dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
                     bytes.size());
    }
    perf::countMetalBuffer(bytes.size());
    perf::countUseResource();
    @autoreleasepool {
      [metal_direct::mtlBuffer(WMT::Buffer{buffer.handle})
          setLabel:[NSString stringWithFormat:@"pool_reordered_ib_h0x%llx_s%u_n%llu",
                                              static_cast<unsigned long long>(sourceHandle),
                                              key.startIndex,
                                              static_cast<unsigned long long>(key.indexCount)]];
    }

    ReorderedIndexBufferCacheEntry entry{};
    auto& targetEntry = rejectedEntry ? *rejectedEntry : entry;
    targetEntry.key = key;
    targetEntry.buffer = std::move(buffer);
    if (residencySet_ && targetEntry.buffer) {
      residencySet_->addAllocation(targetEntry.buffer.handle);
    }
    targetEntry.byteCount = static_cast<u64>(bytes.size());
    targetEntry.lastUsedSeqId = seqId;
    targetEntry.rejected = false;
    result.buffer = WMT::Buffer{targetEntry.buffer.handle};
    result.byteCount = targetEntry.byteCount;
    result.created = true;
    if (!rejectedEntry) {
      entries.push_back(std::move(entry));
    }

    constexpr std::size_t kMaxReorderedIndexEntriesPerSource = 64;
    if (entries.size() > kMaxReorderedIndexEntriesPerSource) {
      entries.erase(
          std::remove_if(entries.begin(), entries.end(), [&](const auto& oldEntry) {
            return oldEntry.lastUsedSeqId <= completedSeqId &&
                   oldEntry.key != key;
          }),
          entries.end());
    }
  });

  return result;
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
BufferBackingSelection rotateBufferBacking(WMT::Device device,
                                            BufferRecord& record,
                                            u64 completedSeqId,
                                            ResidencySetTracker* residencySet) {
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
        .replayResident = record.renameRing[i].replayResident(),
    };
  }
  const auto choice = selectDiscardRenameSlot(
      metaSpan, static_cast<std::uint32_t>(record.renameActiveIndex),
      completedSeqId);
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
    record.isDirectMapped = entry.isDirectMapped;
    return BufferBackingSelection::ReusedIdle;
  }
  // No idle entry anywhere — fresh-allocate per R-BACK-5.8. Do NOT
  // block on GPU completion; the spec explicitly requires growth over
  // wait.
  BufferRenameRingEntry entry;
  if (record.isDynamicRename && (record.desc.usage & core::UsageWriteOnly) != 0u) {
    void* directPtr = nullptr;
    auto directBuf = allocateDirectDynamicBuffer(device, record.desc.size, directPtr);
    if (directBuf && directPtr) {
      entry.buffer = std::move(directBuf);
      entry.contents = directPtr;
      entry.isDirectMapped = true;
    }
  }
  if (!entry.buffer) {
    entry.buffer = metal_direct::newBufferDirect(
        device, record.desc.size,
        MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked,
        &entry.contents);
  }
  entry.lastUsedSeqId = 0;
  if (entry.buffer) {
    entry.gpuAddress = metal_direct::bufferGpuAddress(WMT::Buffer{entry.buffer.handle});
    perf::countMetalBuffer(static_cast<std::size_t>(record.desc.size));
    perf::countUseResource();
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
  record.isDirectMapped = active.isDirectMapped;
  return BufferBackingSelection::Fresh;
}
}  // namespace

bool Pool::uploadBufferData(WMT::Device device,
                            u64 handleValue,
                            const std::uint8_t* bytes,
                            std::size_t byteCount,
                            u64 completedSeqId) {
  // R-BACK-43.4/43.5 — arena-protected rename ring + capture read-set. This
  // is the D3D9 writable-Unlock upload path; it rotates the ring shape via
  // rotateBufferBacking and bumps contentRevision under the buffer arena's
  // unique lock, while commit-time capture uses its shared lock.
  return bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (record.isManagedVersioned && !record.renameRing.empty()) {
      const auto selection =
          rotateBufferBacking(device, record, completedSeqId, residencySet_);
      // TLA+: BufferBackingVersioning.NoUploadOverwriteInFlight.
      DXMT_ASSERT(record.renameActiveIndex < record.renameRing.size());
      DXMT_ASSERT(record.renameRing[record.renameActiveIndex].lastUsedSeqId <=
                  completedSeqId);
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
    const std::size_t copySize =
        std::min(byteCount, static_cast<std::size_t>(record.desc.size));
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
    if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
            dxmt9::core::CopyMaterializationOwner::Unix)) {
      dxmt9::core::CopyMaterializationEvent uploadEvent(
          ledger, dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
          copySize);
      std::memcpy(record.contents, bytes, copySize);
    } else {
      std::memcpy(record.contents, bytes, copySize);
    }
  });
}

bool Pool::bufferHasVersionedBacking(u64 handleValue) const noexcept {
  bool versioned = false;
  bufferArena_.inspect(handleValue, [&versioned](const BufferRecord& record) {
    versioned = record.hasVersionedBacking();
  });
  return versioned;
}

ManagedBufferMutationLease Pool::rotateManagedBufferForMutation(
    WMT::Device device, u64 handleValue, u64 completedSeqId) {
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
    // TLA+: BufferBackingVersioning.NoUploadOverwriteInFlight — unchanged by
    // deferring the copy, because the selection logic itself is unchanged and
    // the task's residency lease keeps the chosen entry out of the next
    // rotation's idle set until the bytes have landed.
    DXMT_ASSERT(record.renameActiveIndex < record.renameRing.size());
    DXMT_ASSERT(record.renameRing[record.renameActiveIndex].lastUsedSeqId <=
                completedSeqId);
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
    u64 handleValue,
    const ManagedBufferMutationLease& lease,
    u64 offset,
    const std::uint8_t* bytes,
    std::size_t byteCount) {
  ManagedBufferMutationApplyResult result;
  if (!lease.valid) {
    return result;
  }
  bufferArena_.update(handleValue, [&](BufferRecord& record) {
    if (!record.isManagedVersioned ||
        lease.renameIndex >= record.renameRing.size()) {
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
    const auto patchOffset =
        std::min(static_cast<std::size_t>(offset), size);
    const auto patchLength = std::min(byteCount, size - patchOffset);
    const auto tailOffset = patchOffset + patchLength;
    const auto tailLength = size - tailOffset;
    auto* contents = static_cast<std::uint8_t*>(entry.contents);
    if (contents != nullptr) {
      if (lease.prevRenameIndex != lease.renameIndex) {
        const auto* prevBytes =
            static_cast<const std::uint8_t*>(lease.prevContents);
        if (prevBytes != nullptr) {
          if (patchOffset != 0u) {
            if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
                    dxmt9::core::CopyMaterializationOwner::Unix)) {
              dxmt9::core::CopyMaterializationEvent uploadEvent(
                  ledger, dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
                  patchOffset);
              std::memcpy(contents, prevBytes, patchOffset);
            } else {
              std::memcpy(contents, prevBytes, patchOffset);
            }
          }
          if (tailLength != 0u) {
            if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
                    dxmt9::core::CopyMaterializationOwner::Unix)) {
              dxmt9::core::CopyMaterializationEvent uploadEvent(
                  ledger, dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
                  tailLength);
              std::memcpy(contents + tailOffset, prevBytes + tailOffset, tailLength);
            } else {
              std::memcpy(contents + tailOffset, prevBytes + tailOffset, tailLength);
            }
          }
          result.copyForwardBytes = patchOffset + tailLength;
        }
      }
      if (patchLength != 0u && bytes != nullptr) {
        if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
                dxmt9::core::CopyMaterializationOwner::Unix)) {
          dxmt9::core::CopyMaterializationEvent uploadEvent(
              ledger, dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
              patchLength);
          std::memcpy(contents + patchOffset, bytes, patchLength);
        } else {
          std::memcpy(contents + patchOffset, bytes, patchLength);
        }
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

bool Pool::uploadBufferDataRange(WMT::Device device,
                                 u64 handleValue,
                                 u64 offset,
                                 const std::uint8_t* bytes,
                                 std::size_t byteCount,
                                 u64 completedSeqId) {
  (void)device;
  (void)completedSeqId;
  // R-BACK-43.4/43.5 — arena-protected capture read-set writer
  // (NOOVERWRITE range upload; bumps contentRevision and writes `contents`
  // in place under the buffer arena's unique lock).
  bool accepted = false;
  const bool found = bufferArena_.update(handleValue, [&](BufferRecord& record) {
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
    if (record.desc.pool != core::Pool::Default ||
        (record.desc.usage & core::UsageDynamic) == 0u ||
        record.desc.size > std::numeric_limits<std::size_t>::max() ||
        offset > record.desc.size ||
        byteCount > static_cast<std::size_t>(record.desc.size - offset) ||
        (byteCount != 0u && bytes == nullptr)) {
      return;
    }
    accepted = true;
    const auto rangeOffset = static_cast<std::size_t>(offset);
    ++record.contentRevision;
    const bool skipShadowMirror = record.contents != nullptr;
    if (!skipShadowMirror &&
        record.shadow.size() != static_cast<std::size_t>(record.desc.size)) {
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
      if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
              dxmt9::core::CopyMaterializationOwner::Unix)) {
        dxmt9::core::CopyMaterializationEvent uploadEvent(
            ledger, dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
            byteCount);
        std::memcpy(contents + rangeOffset, bytes, byteCount);
      } else {
        std::memcpy(contents + rangeOffset, bytes, byteCount);
      }
    }
  });
  return found && accepted;
}

bool Pool::uploadBufferDataRanges(
    WMT::Device device,
    std::span<const core::BufferRangeUploadSpec> ranges,
    const std::uint8_t* data,
    std::size_t dataBytes,
    u64 completedSeqId) {
  return uploadBufferDataRangesImpl(
      device, ranges, data, dataBytes, completedSeqId, nullptr, nullptr, nullptr);
}

bool Pool::prepareOffloadedBufferDataRanges(
    WMT::Device device,
    std::span<const core::BufferRangeUploadSpec> ranges,
    const std::uint8_t* ringData,
    std::size_t ringCapacity,
    u64 completedSeqId,
    std::vector<direct_wire::DirectBufferUploadCopy>& outOffloadCopies,
    std::uint64_t& outOffloadBytes,
    std::vector<direct_wire::DirectBufferUploadOverride>* outOverrides) {
  outOffloadCopies.clear();
  outOffloadBytes = 0u;
  if (outOverrides) outOverrides->clear();
  return uploadBufferDataRangesImpl(
      device, ranges, ringData, ringCapacity, completedSeqId,
      &outOffloadCopies, &outOffloadBytes, outOverrides);
}

bool Pool::uploadBufferDataRangesImpl(
    WMT::Device device,
    std::span<const core::BufferRangeUploadSpec> ranges,
    const std::uint8_t* data,
    std::size_t dataBytes,
    u64 completedSeqId,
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
  const bool ok = bufferArena_.runExclusiveBatch(
      UploadLockOperation::Update, [&](auto&& findByHandle) -> bool {
        for (const auto& r : ranges) {
          if (r.srcOffset > dataBytes || r.size > dataBytes - r.srcOffset ||
              (r.size != 0u && data == nullptr) ||
              (r.flags & ~1u) != 0u) {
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
          if ((r.flags & 1u) != 0u &&
              (!record->isDynamicRename || !dynamicBufferRenameEnabled() ||
               record->renameRing.empty())) {
            return false;
          }
        }
        std::size_t lockedUploadBytes = 0u;
        for (const auto& r : ranges) {
          auto* record = findByHandle(r.handleValue);
          if ((r.flags & 1u) != 0u) {
            rotateBufferBacking(device, *record, completedSeqId, residencySet_);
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
              record->shadow.size() !=
                  static_cast<std::size_t>(record->desc.size)) {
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
                backingOwner =
                    record->renameRing[record->renameActiveIndex].replayResidency;
              }
              if (!backingOwner) {
                backingOwner =
                    std::make_shared<WMT::Reference<WMT::Buffer>>(record->buffer);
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
            lockedUploadBytes += r.size;
          }
        }
        if (lockedUploadBytes != 0u) {
          if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
                  dxmt9::core::CopyMaterializationOwner::Unix)) {
            dxmt9::core::CopyMaterializationEvent uploadEvent(
                ledger, dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
                lockedUploadBytes);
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
    std::size_t unlockedUploadBytes = 0u;
    for (const auto& task : unlockedCopies) {
      std::memcpy(task.dst, task.src, task.size);
      unlockedUploadBytes += task.size;
    }
    if (unlockedUploadBytes != 0u) {
      if (auto* ledger = dxmt9::core::activeCopyMaterializationLedger(
              dxmt9::core::CopyMaterializationOwner::Unix)) {
        dxmt9::core::CopyMaterializationEvent uploadEvent(
            ledger, dxmt9::core::CopyMaterializationClass::GpuUploadCopy,
            unlockedUploadBytes);
      }
    }
  }
  return true;
}

void* Pool::finalizeBufferMap(WMT::Device device,
                              core::BufferHandle handle,
                              u32 flags,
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
        dynamicBufferRenameEnabled() &&
        !record.renameRing.empty()) {
      rotateBufferBacking(device, record, completedSeqId, residencySet_);
    }
    // MANAGED DISCARD still operates on the CPU-authoritative core shadow.
    // Touching the live Metal contents here would corrupt an in-flight draw;
    // its fresh/idle backing is selected only when writable unlock uploads.
    if ((flags & core::UsageDiscard) != 0 && !record.isManagedVersioned) {
      ++record.contentRevision;
      const bool skipDiscardZeroFill =
          record.desc.pool == core::Pool::Default &&
          (record.desc.usage & core::UsageDynamic) != 0u &&
          (record.desc.usage & core::UsageWriteOnly) != 0u &&
          record.contents != nullptr;
      if (!skipDiscardZeroFill) {
        if (record.contents) {
          std::memset(record.contents, 0,
                      static_cast<std::size_t>(record.desc.size));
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
