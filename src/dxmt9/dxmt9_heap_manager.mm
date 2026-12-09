#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_heap_manager.hpp"

#include "dxmt9/assert.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_perf_counters.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dxmt9::resources {

namespace {

// R-BACK-14.1: a family's storage profile drives both newHeapWithDescriptor
// and the WMTResourceOptions used when suballocating from the heap. The
// classify() entry points map (pool, usage, hasUnifiedMemory) onto exactly
// one of these — never cross-allocated.
WMTResourceOptions familyStorageOptions(HeapFamily family) noexcept {
  switch (family) {
    case HeapFamily::PrivateTexture:
      return WMTResourceStorageModePrivate;
    case HeapFamily::SharedTextureUm:
    case HeapFamily::SharedBuffer:
      return WMTResourceStorageModeShared;
    case HeapFamily::Count:
      break;
  }
  return WMTResourceStorageModeShared;
}

WMTResourceStorageMode storageModeOf(WMTResourceOptions opts) noexcept {
  // WMTResourceOptions storage bits are 0 / 16 / 32 / 48 — see winemetal.h.
  switch (opts) {
    case WMTResourceStorageModePrivate:
      return WMTStorageModePrivate;
    case WMTResourceStorageModeShared:
      return WMTStorageModeShared;
    case WMTResourceStorageModeManaged:
      return WMTStorageModeManaged;
    case WMTResourceStorageModeMemoryless:
      return WMTStorageModeMemoryless;
    default:
      return WMTStorageModeShared;
  }
}

// R-BACK-14.2 — usage flags incompatible with heap allocation: render
// targets, depth/stencil, and dynamic-rename buffers always go direct.
bool usageBlocksHeap(u32 usage) noexcept {
  return (usage & core::UsageRenderTarget) != 0 ||
         (usage & core::UsageDepthStencil) != 0 ||
         (usage & core::UsageDynamic) != 0;
}

bool residencySetDisabled() noexcept {
  static const bool disabled = []() noexcept {
    const char* value = std::getenv("DXMT9_DISABLE_RESIDENCY_SET");
    return value && value[0] != '\0' && std::strcmp(value, "0") != 0;
  }();
  return disabled;
}

}  // namespace

HeapManager::~HeapManager() {
  purgeAll();
  if (residencySet_) {
    if (@available(macOS 15.0, *)) {
      @autoreleasepool {
        id<MTLResidencySet> set =
            metal_direct::mtlResidencySet(WMT::ResidencySet{residencySet_.handle});
        if (queue_) {
          [metal_direct::mtlCommandQueue(queue_) removeResidencySet:set];
        }
        [set endResidency];
      }
    }
    residencySet_ = nullptr;
  }
  sharedResidency_ = nullptr;
}

void HeapManager::init(WMT::Device device, bool hasUnifiedMemory,
                       WMT::CommandQueue queue,
                       ResidencySetTracker* sharedResidency) noexcept {
  if (residencySet_) {
    if (@available(macOS 15.0, *)) {
      @autoreleasepool {
        id<MTLResidencySet> set =
            metal_direct::mtlResidencySet(WMT::ResidencySet{residencySet_.handle});
        if (queue_) {
          [metal_direct::mtlCommandQueue(queue_) removeResidencySet:set];
        }
        [set endResidency];
      }
    }
    residencySet_ = nullptr;
  }
  device_ = device;
  queue_ = queue;
  sharedResidency_ = sharedResidency;
  hasUnifiedMemory_ = hasUnifiedMemory;
  initialized_ = true;
  for (std::size_t i = 0; i < families_.size(); ++i) {
    families_[i].nextHeapBytes = kHeapInitialBytes;
    families_[i].storageOptions = familyStorageOptions(static_cast<HeapFamily>(i));
  }
  if (!sharedResidency_ && device_ && queue_ && !residencySetDisabled()) {
    if (@available(macOS 15.0, *)) {
      @autoreleasepool {
        MTLResidencySetDescriptor* desc = [[MTLResidencySetDescriptor alloc] init];
        if (desc) {
          desc.label = @"dxmt9.heaps";
          desc.initialCapacity = 32u;
          NSError* error = nil;
          id<MTLResidencySet> set = [metal_direct::mtlDevice(device_)
              newResidencySetWithDescriptor:desc
                                      error:&error];
          [desc release];
          if (set) {
            [set commit];
            [set requestResidency];
            [metal_direct::mtlCommandQueue(queue_) addResidencySet:set];
            residencySet_ = metal_direct::adoptNewRetained<WMT::ResidencySet>(set);
          }
        }
      }
    }
  }
}

HeapEligibility HeapManager::classifyTexture(u64 footprintBytes,
                                              core::Pool pool,
                                              u32 usage) const noexcept {
  if (!initialized_) {
    return {};
  }
  if (footprintBytes == 0 || footprintBytes > kHeapEligibilityFootprintBytes) {
    return {};
  }
  if (usageBlocksHeap(usage)) {
    return {};
  }
  switch (pool) {
    case core::Pool::Default:
      // R-BACK-14.1 PrivateTexture family: D3DPOOL_DEFAULT non-RT non-DS
      // small textures. Storage is Private regardless of unified-memory
      // probe — DEFAULT textures never live on Shared (R-BACK-5.7).
      return {true, HeapFamily::PrivateTexture};
    case core::Pool::Managed:
      // R-BACK-14.1 SharedTextureUm: MANAGED textures only land in a
      // shared heap on a unified-memory device. On discrete the storage
      // mode is Managed and the heap profile (Shared) does not match.
      if (hasUnifiedMemory_) {
        return {true, HeapFamily::SharedTextureUm};
      }
      return {};
    case core::Pool::SystemMem:
    case core::Pool::Scratch:
      // SystemMem / Scratch never allocate WMT textures (Pool::createTexture
      // skips the device.newTexture call), so heap-eligibility doesn't
      // apply.
      return {};
  }
  return {};
}

HeapEligibility HeapManager::classifyBuffer(u64 footprintBytes,
                                             core::Pool pool,
                                             u32 usage) const noexcept {
  // R-BACK-14.* — heap-backed buffer suballocations are temporarily
  // disabled. The bridge does not expose the host-mapped pointer of a
  // heap-suballocated MTLBuffer (heap.makeBuffer returns the buffer
  // reference but not `info.memory.ptr`), so `Pool::createBuffer`
  // pins `record.contents = nullptr` on the heap path. The intended
  // shadow-fallback in `uploadBufferData` was never wired: when
  // `record.contents` is null the writer short-circuits, leaving the
  // CPU-side write to never reach the GPU. The visible failure was
  // every D3DPOOL_DEFAULT vertex/index buffer smaller than the heap
  // footprint threshold ending up zero-filled at draw time —
  // conf-d3d9-triangle's 36-byte VB landed exactly here, the GPU
  // sampled (0,0,0,0) for every vertex, and the triangle collapsed
  // to a degenerate point. Falling back to direct allocation puts
  // the buffer on the same `device.newBuffer` path the encoder has
  // always relied on, which does populate `info.memory.ptr`. Restore
  // the heap-buffer fast path once the bridge exposes a Shared-mode
  // `MTLBuffer.contents()` (or equivalent) so contents stays non-null.
  (void)footprintBytes;
  (void)pool;
  (void)usage;
  return {};
}

HeapManager::Instance* HeapManager::growFamily(Family& family) {
  if (!initialized_) {
    return nullptr;
  }
  WMT::Reference<WMT::Heap> heap{};
  const auto heapSize = family.nextHeapBytes;
  @autoreleasepool {
    MTLHeapDescriptor* desc = [[MTLHeapDescriptor alloc] init];
    if (desc) {
      desc.size = static_cast<NSUInteger>(heapSize);
      desc.type = MTLHeapTypeAutomatic;
      desc.storageMode =
          static_cast<MTLStorageMode>(storageModeOf(family.storageOptions));
      desc.cpuCacheMode = MTLCPUCacheModeDefaultCache;
      desc.hazardTrackingMode = MTLHazardTrackingModeTracked;
      id<MTLHeap> mtlHeap = [metal_direct::mtlDevice(device_) newHeapWithDescriptor:desc];
      [desc release];
      if (mtlHeap) {
        [mtlHeap setLabel:[NSString stringWithFormat:@"dxmt9_heap_f%u_h0x%llx_sz%llu",
                                                     static_cast<unsigned>(&family - &families_[0]),
                                                     static_cast<unsigned long long>(
                                                         reinterpret_cast<std::uintptr_t>(mtlHeap)),
                                                     static_cast<unsigned long long>(heapSize)]];
        heap = metal_direct::adoptNewRetained<WMT::Heap>(mtlHeap);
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
  } else if (residencySet_) {
    if (@available(macOS 15.0, *)) {
      id<MTLResidencySet> set =
          metal_direct::mtlResidencySet(WMT::ResidencySet{residencySet_.handle});
      [set addAllocation:metal_direct::mtlHeap(WMT::Heap{heap.handle})];
      [set commit];
    }
  }
  perf::countHeapInstance();
  Instance instance;
  instance.heap = std::move(heap);
  family.heaps.push_back(std::move(instance));
  // R-BACK-5.10 — geometric doubling capped at kHeapMaxBytesPerFamily.
  if (family.nextHeapBytes < kHeapMaxBytesPerFamily) {
    family.nextHeapBytes = std::min(family.nextHeapBytes * 2u,
                                     kHeapMaxBytesPerFamily);
  }
  return &family.heaps.back();
}

WMT::Reference<WMT::Buffer> HeapManager::allocBuffer(HeapFamily f, u64 length,
                                                      WMTResourceOptions options,
                                                      WMT::Heap& outHeap) {
  if (!initialized_) {
    return {};
  }
  auto& family = familyRef(f);
  const MTLResourceOptions mtlOpts = static_cast<MTLResourceOptions>(options);
  // R-BACK-14.5 — fragmentation walk: try every existing heap before
  // growing. heap.makeBuffer returning nil while usedSize <
  // currentAllocatedSize is the canonical fragmentation signal.
  for (auto& instance : family.heaps) {
    if (!instance.heap) {
      continue;
    }
    id<MTLHeap> mtlHeap = metal_direct::mtlHeap(WMT::Heap{instance.heap.handle});
    id<MTLBuffer> buf = [mtlHeap newBufferWithLength:static_cast<NSUInteger>(length)
                                             options:mtlOpts];
    if (buf) {
      outHeap = WMT::Heap{instance.heap.handle};
      perf::countHeapAlloc(length);
      return metal_direct::adoptNewRetained<WMT::Buffer>(buf);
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
  id<MTLHeap> freshHeap = metal_direct::mtlHeap(WMT::Heap{fresh->heap.handle});
  id<MTLBuffer> buf = [freshHeap newBufferWithLength:static_cast<NSUInteger>(length)
                                             options:mtlOpts];
  if (!buf) {
    // Brand-new heap rejected the suballocation. Treat as alloc failure
    // (the caller will direct-allocate); leave the empty heap in place
    // — retireFreedHeaps will clean it up once liveMembers stays at 0.
    perf::countHeapAllocFailure();
    return {};
  }
  outHeap = WMT::Heap{fresh->heap.handle};
  perf::countHeapAlloc(length);
  return metal_direct::adoptNewRetained<WMT::Buffer>(buf);
}

WMT::Reference<WMT::Texture> HeapManager::allocTexture(HeapFamily f,
                                                        WMTTextureInfo& info,
                                                        WMT::Heap& outHeap) {
  if (!initialized_) {
    return {};
  }
  auto& family = familyRef(f);
  MTLTextureDescriptor* texDesc = metal_direct::newMtlTextureDescriptor(info);
  if (!texDesc) {
    return {};
  }
  for (auto& instance : family.heaps) {
    if (!instance.heap) {
      continue;
    }
    id<MTLHeap> mtlHeap = metal_direct::mtlHeap(WMT::Heap{instance.heap.handle});
    id<MTLTexture> tex = [mtlHeap newTextureWithDescriptor:texDesc];
    if (tex) {
      [texDesc release];
      outHeap = WMT::Heap{instance.heap.handle};
      perf::countHeapAlloc(info.width * info.height *
                           std::max<u64>(1u, info.depth));
      return metal_direct::adoptNewRetained<WMT::Texture>(tex);
    }
    const auto used = [mtlHeap usedSize];
    const auto current = [mtlHeap currentAllocatedSize];
    if (used < current) {
      perf::countHeapFragmentationFailure();
    }
  }
  Instance* fresh = growFamily(family);
  if (!fresh) {
    [texDesc release];
    return {};
  }
  id<MTLHeap> freshHeap = metal_direct::mtlHeap(WMT::Heap{fresh->heap.handle});
  id<MTLTexture> tex = [freshHeap newTextureWithDescriptor:texDesc];
  [texDesc release];
  if (!tex) {
    perf::countHeapAllocFailure();
    return {};
  }
  outHeap = WMT::Heap{fresh->heap.handle};
  perf::countHeapAlloc(info.width * info.height *
                       std::max<u64>(1u, info.depth));
  return metal_direct::adoptNewRetained<WMT::Texture>(tex);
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
  auto* instance = findInstance(heapHandle);
  if (!instance) {
    return;
  }
  ++instance->liveMembers;
  instance->lastUsedSeqId = std::max(instance->lastUsedSeqId, seqId);
}

void HeapManager::releaseHeapMember(obj_handle_t heapHandle, u64 seqId) noexcept {
  auto* instance = findInstance(heapHandle);
  if (!instance) {
    return;
  }
  if (instance->liveMembers > 0) {
    --instance->liveMembers;
  }
  instance->lastUsedSeqId = std::max(instance->lastUsedSeqId, seqId);
}

u32 HeapManager::retireFreedHeaps(u64 completedSeqId) {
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
      if (it->liveMembers == 0 && it->lastUsedSeqId <= completedSeqId) {
        if (it->heap) {
          if (sharedResidency_ && sharedResidency_->active()) {
            sharedResidency_->removeAllocation(it->heap.handle);
          } else if (residencySet_) {
            if (@available(macOS 15.0, *)) {
              id<MTLResidencySet> set =
                  metal_direct::mtlResidencySet(WMT::ResidencySet{residencySet_.handle});
              [set removeAllocation:metal_direct::mtlHeap(WMT::Heap{it->heap.handle})];
            }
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
  if (retired > 0 && residencySet_) {
    if (@available(macOS 15.0, *)) {
      [metal_direct::mtlResidencySet(WMT::ResidencySet{residencySet_.handle}) commit];
    }
  }
  return retired;
}

void HeapManager::purgeAll() noexcept {
  if (residencySet_) {
    if (@available(macOS 15.0, *)) {
      id<MTLResidencySet> set =
          metal_direct::mtlResidencySet(WMT::ResidencySet{residencySet_.handle});
      [set removeAllAllocations];
      [set commit];
    }
  }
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
}

u32 HeapManager::instanceCount(HeapFamily family) const noexcept {
  return static_cast<u32>(familyRef(family).heaps.size());
}

u32 HeapManager::totalInstanceCount() const noexcept {
  u32 total = 0;
  for (const auto& family : families_) {
    total += static_cast<u32>(family.heaps.size());
  }
  return total;
}

}  // namespace dxmt9::resources
