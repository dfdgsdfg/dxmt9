#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "resources/heap/dxmt9_heap_manager.hpp"

#include "dxmt9/assert.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "perf/dxmt9_perf_counters.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dxmt9::resources {

namespace {

// Compile-time lockstep between Lean-reflected usageBlocksHeapAllocation (F-BACK-3.4)
// and dxmt9::core::Usage* bitmasks so D3DUSAGE_* vs core::Usage* bit-drift cannot recur.
static_assert(pipeline::generated::usageBlocksHeapAllocation(core::UsageRenderTarget),
              "usageBlocksHeapAllocation must block core::UsageRenderTarget");
static_assert(pipeline::generated::usageBlocksHeapAllocation(core::UsageDepthStencil),
              "usageBlocksHeapAllocation must block core::UsageDepthStencil");
static_assert(pipeline::generated::usageBlocksHeapAllocation(core::UsageDynamic),
              "usageBlocksHeapAllocation must block core::UsageDynamic");
static_assert(!pipeline::generated::usageBlocksHeapAllocation(core::UsageTexture),
              "usageBlocksHeapAllocation must not block core::UsageTexture");
static_assert(!pipeline::generated::usageBlocksHeapAllocation(core::UsageWriteOnly),
              "usageBlocksHeapAllocation must not block core::UsageWriteOnly");

// R-BACK-14.1: a family's storage profile drives both newHeapWithDescriptor
// and the metal_base::ResourceOptions used when suballocating from the heap. The
// classify() entry points map (pool, usage) onto exactly
// one of these — never cross-allocated.
metal_base::ResourceOptions familyStorageOptions(HeapFamily family) noexcept {
  switch (family) {
    case HeapFamily::PrivateTexture:
      return metal_base::ResourceOptions::StorageModePrivate;
    case HeapFamily::SharedTextureUm:
    case HeapFamily::SharedBuffer:
      return metal_base::ResourceOptions::StorageModeShared;
    case HeapFamily::Count:
      break;
  }
  return metal_base::ResourceOptions::StorageModeShared;
}

metal_base::StorageMode storageModeOf(metal_base::ResourceOptions opts) noexcept {
  // metal_base::ResourceOptions storage bits are 0 / 16 / 32 / 48 (mask 0x30) — see winemetal.h.
  switch (opts & metal_base::ResourceOptions::StorageModeMemoryless) {
    case metal_base::ResourceOptions::StorageModePrivate:
      return metal_base::StorageMode::Private;
    case metal_base::ResourceOptions::StorageModeShared:
      return metal_base::StorageMode::Shared;
    case metal_base::ResourceOptions::StorageModeMemoryless:
      return metal_base::StorageMode::Memoryless;
    default:
      return metal_base::StorageMode::Shared;
  }
}

}  // namespace

HeapManager::~HeapManager() {
  purgeAll();
  sharedResidency_ = nullptr;
}

void HeapManager::init(metal_base::MtlDeviceRef device,
                       ResidencySetTracker* sharedResidency) noexcept {
  std::lock_guard lock(mutex_);
  device_ = device;
  sharedResidency_ = sharedResidency;
  initialized_.store(true, std::memory_order_release);
  for (std::size_t i = 0; i < families_.size(); ++i) {
    families_[i].nextHeapBytes = kHeapInitialBytes;
    families_[i].storageOptions = familyStorageOptions(static_cast<HeapFamily>(i));
  }
  earliestEmptyHeapSeq_.store(std::numeric_limits<u64>::max(), std::memory_order_release);
}

std::optional<HeapFamily> HeapManager::classifyTexture(u64 footprintBytes, core::Pool pool,
                                                       u32 usage, bool isShared) const noexcept {
  if (!initialized_.load(std::memory_order_acquire)) {
    return std::nullopt;
  }
  const std::uint8_t fam = pipeline::generated::classifyTextureHeapFamily(
      footprintBytes, static_cast<std::uint32_t>(pool), usage, isShared);
  if (fam == 0xFFu) {
    return std::nullopt;
  }
  return static_cast<HeapFamily>(fam);
}

std::optional<HeapFamily> HeapManager::classifyBuffer(u64 footprintBytes, core::Pool pool,
                                                      u32 usage) const noexcept {
  if (!initialized_.load(std::memory_order_acquire)) {
    return std::nullopt;
  }
  const std::uint8_t fam = pipeline::generated::classifyBufferHeapFamily(
      footprintBytes, static_cast<std::uint32_t>(pool), usage);
  if (fam == 0xFFu) {
    return std::nullopt;
  }
  return static_cast<HeapFamily>(fam);
}

void HeapManager::recomputeRetireGateLocked() noexcept {
  u64 earliest = std::numeric_limits<u64>::max();
  for (const auto& family : families_) {
    for (const auto& instance : family.heaps) {
      if (instance.liveMembers == 0u) {
        earliest = std::min(earliest, instance.lastUsedSeqId);
      }
    }
  }
  earliestEmptyHeapSeq_.store(earliest, std::memory_order_release);
}

HeapManager::Instance* HeapManager::growFamily(Family& family) {
  if (!initialized_.load(std::memory_order_acquire)) {
    return nullptr;
  }
  metal_base::MtlHeapHandle heap{};
  const auto heapSize = family.nextHeapBytes;
  @autoreleasepool {
    auto desc = metal_direct::adoptObjC([[MTLHeapDescriptor alloc] init]);
    if (desc) {
      desc.get().size = static_cast<NSUInteger>(heapSize);
      desc.get().type = MTLHeapTypeAutomatic;
      desc.get().storageMode = static_cast<MTLStorageMode>(storageModeOf(family.storageOptions));
      desc.get().cpuCacheMode = MTLCPUCacheModeDefaultCache;
      desc.get().hazardTrackingMode = MTLHazardTrackingModeUntracked;
      id<MTLHeap> mtlHeap = [metal_direct::mtlDevice(device_) newHeapWithDescriptor:desc.get()];
      if (mtlHeap) {
        [mtlHeap setLabel:[NSString stringWithFormat:@"dxmt9_heap_f%u_h0x%llx_sz%llu",
                                                     static_cast<unsigned>(&family - &families_[0]),
                                                     static_cast<unsigned long long>(
                                                         reinterpret_cast<std::uintptr_t>(mtlHeap)),
                                                     static_cast<unsigned long long>(heapSize)]];
        heap = metal_direct::adoptNewRetained<metal_base::MtlHeapHandle>(mtlHeap);
      }
    }
  }
  if (!heap) {
    // R-BACK-14.6 — newHeapWithDescriptor failure → caller falls through
    // to direct allocation. Counter advance lives at the call site (so
    // tests can distinguish per-family failure from total fallback).
    perf::countHeapAllocFailure();
    return nullptr;
  }
  if (sharedResidency_ && sharedResidency_->active()) {
    sharedResidency_->addAllocation(heap.handle);
  }
  perf::countHeapInstance();
  Instance instance;
  instance.heap = std::move(heap);
  family.heaps.push_back(std::move(instance));
  // R-BACK-5.10 — geometric doubling capped at kHeapMaxBytesPerFamily.
  if (family.nextHeapBytes < kHeapMaxBytesPerFamily) {
    family.nextHeapBytes = std::min(family.nextHeapBytes * 2u, kHeapMaxBytesPerFamily);
  }
  return &family.heaps.back();
}

metal_base::MtlBufferHandle HeapManager::allocBuffer(HeapFamily f, u64 length,
                                                     metal_base::ResourceOptions options,
                                                     metal_base::MtlHeapRef& outHeap,
                                                     void** outContents) {
  if (outContents) {
    *outContents = nullptr;
  }
  std::lock_guard lock(mutex_);
  if (!initialized_.load(std::memory_order_acquire)) {
    return {};
  }
  auto& family = familyRef(f);
  const MTLResourceOptions mtlOpts =
      (static_cast<MTLResourceOptions>(options) & ~MTLResourceHazardTrackingModeMask) |
      MTLResourceHazardTrackingModeUntracked;
  // R-BACK-14.5 — fragmentation walk: try every existing heap before
  // growing. heap.makeBuffer returning nil while usedSize <
  // currentAllocatedSize is the canonical fragmentation signal.
  for (auto& instance : family.heaps) {
    if (!instance.heap) {
      continue;
    }
    id<MTLHeap> mtlHeap = metal_direct::mtlHeap(metal_base::MtlHeapRef{instance.heap.handle});
    id<MTLBuffer> buf = [mtlHeap newBufferWithLength:static_cast<NSUInteger>(length)
                                             options:mtlOpts];
    if (buf) {
      const bool wasEmpty = (instance.liveMembers == 0u);
      ++instance.liveMembers;
      if (wasEmpty) {
        recomputeRetireGateLocked();
      }
      outHeap = metal_base::MtlHeapRef{instance.heap.handle};
      if (outContents) {
        *outContents = ([buf storageMode] == MTLStorageModePrivate) ? nullptr : [buf contents];
      }
      perf::countHeapAlloc(length);
      return metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(buf);
    }
    const auto used = [mtlHeap usedSize];
    const auto current = [mtlHeap currentAllocatedSize];
    if (used < current) {
      perf::countHeapFragmentationFailure();
    }
  }
  // No existing heap satisfied the request — grow.
  Instance* fresh = growFamily(family);
  if (!fresh) {
    return {};
  }
  id<MTLHeap> freshHeap = metal_direct::mtlHeap(metal_base::MtlHeapRef{fresh->heap.handle});
  id<MTLBuffer> buf = [freshHeap newBufferWithLength:static_cast<NSUInteger>(length)
                                             options:mtlOpts];
  if (!buf) {
    // Brand-new heap rejected the suballocation. Treat as alloc failure
    // (the caller will direct-allocate); leave the empty heap in place
    // — retireFreedHeaps will clean it up once liveMembers stays at 0.
    perf::countHeapAllocFailure();
    recomputeRetireGateLocked();
    return {};
  }
  ++fresh->liveMembers;
  outHeap = metal_base::MtlHeapRef{fresh->heap.handle};
  if (outContents) {
    *outContents = ([buf storageMode] == MTLStorageModePrivate) ? nullptr : [buf contents];
  }
  perf::countHeapAlloc(length);
  return metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(buf);
}

metal_base::MtlTextureHandle HeapManager::allocTexture(HeapFamily f, metal_base::TextureDesc& info,
                                                       metal_base::MtlHeapRef& outHeap) {
  std::lock_guard lock(mutex_);
  if (!initialized_.load(std::memory_order_acquire)) {
    return {};
  }
  auto& family = familyRef(f);
  if (!pipeline::generated::heapStorageModeCompatible(
          static_cast<std::uint32_t>(storageModeOf(family.storageOptions)),
          static_cast<std::uint32_t>(storageModeOf(info.options)))) {
    perf::countHeapAllocFailure();
    return {};
  }
  auto texDesc = metal_direct::adoptObjC(metal_direct::newMtlTextureDescriptor(info));
  if (!texDesc) {
    return {};
  }
  texDesc.get().hazardTrackingMode = MTLHazardTrackingModeUntracked;
  for (auto& instance : family.heaps) {
    if (!instance.heap) {
      continue;
    }
    id<MTLHeap> mtlHeap = metal_direct::mtlHeap(metal_base::MtlHeapRef{instance.heap.handle});
    id<MTLTexture> tex = [mtlHeap newTextureWithDescriptor:texDesc.get()];
    if (tex) {
      const bool wasEmpty = (instance.liveMembers == 0u);
      ++instance.liveMembers;
      if (wasEmpty) {
        recomputeRetireGateLocked();
      }
      outHeap = metal_base::MtlHeapRef{instance.heap.handle};
      perf::countHeapAlloc(info.width * info.height * std::max<u64>(1u, info.depth));
      return metal_direct::adoptNewRetained<metal_base::MtlTextureHandle>(tex);
    }
    const auto used = [mtlHeap usedSize];
    const auto current = [mtlHeap currentAllocatedSize];
    if (used < current) {
      perf::countHeapFragmentationFailure();
    }
  }
  Instance* fresh = growFamily(family);
  if (!fresh) {
    return {};
  }
  id<MTLHeap> freshHeap = metal_direct::mtlHeap(metal_base::MtlHeapRef{fresh->heap.handle});
  id<MTLTexture> tex = [freshHeap newTextureWithDescriptor:texDesc.get()];
  if (!tex) {
    perf::countHeapAllocFailure();
    recomputeRetireGateLocked();
    return {};
  }
  ++fresh->liveMembers;
  outHeap = metal_base::MtlHeapRef{fresh->heap.handle};
  perf::countHeapAlloc(info.width * info.height * std::max<u64>(1u, info.depth));
  return metal_direct::adoptNewRetained<metal_base::MtlTextureHandle>(tex);
}

HeapManager::Instance* HeapManager::findInstance(obj_handle_t heapHandle) noexcept {
  if (heapHandle == 0) {
    return nullptr;
  }
  for (auto& family : families_) {
    for (auto& instance : family.heaps) {
      if (instance.heap.handle == heapHandle) {
        return &instance;
      }
    }
  }
  return nullptr;
}

void HeapManager::retainHeapMember(obj_handle_t heapHandle, u64 seqId) noexcept {
  std::lock_guard lock(mutex_);
  auto* instance = findInstance(heapHandle);
  if (!instance) {
    return;
  }
  const bool wasEmpty = (instance->liveMembers == 0u);
  ++instance->liveMembers;
  instance->lastUsedSeqId = std::max(instance->lastUsedSeqId, seqId);
  if (wasEmpty) {
    recomputeRetireGateLocked();
  }
}

void HeapManager::releaseHeapMember(obj_handle_t heapHandle, u64 seqId) noexcept {
  std::lock_guard lock(mutex_);
  auto* instance = findInstance(heapHandle);
  if (!instance) {
    return;
  }
  if (instance->liveMembers > 0) {
    --instance->liveMembers;
  }
  instance->lastUsedSeqId = std::max(instance->lastUsedSeqId, seqId);
  if (instance->liveMembers == 0u) {
    recomputeRetireGateLocked();
  }
}

u32 HeapManager::retireFreedHeaps(u64 completedSeqId) {
  const u64 earliest = earliestEmptyHeapSeq_.load(std::memory_order_acquire);
  if (earliest == std::numeric_limits<u64>::max() || completedSeqId < earliest) {
    return 0u;
  }
  std::lock_guard lock(mutex_);
  u32 retired = 0;
  for (auto& family : families_) {
    auto& heaps = family.heaps;
    auto it = heaps.begin();
    while (it != heaps.end()) {
      // R-BACK-14.4 — retire only when no live members AND the heap's
      // last-used seqId has been GPU-completed. The first condition
      // alone does not satisfy the deferred-destroy gate because a
      // freshly destroyed member might still be in flight on the GPU
      // (member's seqId propagated to instance->lastUsedSeqId via
      // releaseHeapMember).
      if (pipeline::generated::heapEligibleForReclaim(it->liveMembers, it->lastUsedSeqId,
                                                      completedSeqId)) {
        if (it->heap) {
          if (sharedResidency_ && sharedResidency_->active()) {
            sharedResidency_->removeAllocation(it->heap.handle);
          }
        }
        it = heaps.erase(it);
        perf::countHeapCompaction();
        ++retired;
        continue;
      }
      ++it;
    }
  }
  recomputeRetireGateLocked();
  return retired;
}

void HeapManager::purgeAll() noexcept {
  std::lock_guard lock(mutex_);
  if (sharedResidency_ && sharedResidency_->active()) {
    for (const auto& family : families_) {
      for (const auto& instance : family.heaps) {
        if (instance.heap) {
          sharedResidency_->removeAllocation(instance.heap.handle);
        }
      }
    }
  }
  for (auto& family : families_) {
    family.heaps.clear();
    family.nextHeapBytes = kHeapInitialBytes;
  }
  earliestEmptyHeapSeq_.store(std::numeric_limits<u64>::max(), std::memory_order_release);
}

u32 HeapManager::instanceCount(HeapFamily family) const noexcept {
  std::lock_guard lock(mutex_);
  return static_cast<u32>(familyRef(family).heaps.size());
}

u32 HeapManager::totalInstanceCount() const noexcept {
  std::lock_guard lock(mutex_);
  u32 total = 0;
  for (const auto& family : families_) {
    total += static_cast<u32>(family.heaps.size());
  }
  return total;
}

}  // namespace dxmt9::resources
