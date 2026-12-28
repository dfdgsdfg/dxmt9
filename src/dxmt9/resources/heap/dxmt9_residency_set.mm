#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "resources/heap/dxmt9_residency_set.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"

#include <cstdlib>
#include <cstring>
#include <utility>

namespace dxmt9 {

ResidencySetTracker::~ResidencySetTracker() {
  shutdown();
}

void ResidencySetTracker::init(metal_base::MtlDeviceRef device) noexcept {
  shutdown();
  if (!device) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    @autoreleasepool {
      id<MTLDevice> dev = metal_direct::mtlDevice(device);
      if (!dev) {
        return;
      }
      auto desc = metal_direct::adoptObjC([[MTLResidencySetDescriptor alloc] init]);
      if (!desc) {
        return;
      }
      desc.get().label = @"dxmt9.queue.static";
      desc.get().initialCapacity = 256u;
      NSError* error = nil;
      auto staticSet = metal_direct::adoptRetainedObjC<metal_base::MtlResidencySetTag>(
          [dev newResidencySetWithDescriptor:desc.get() error:&error]);
      desc.get().label = @"dxmt9.queue.transient";
      desc.get().initialCapacity = 32u;
      auto transientSet = metal_direct::adoptRetainedObjC<metal_base::MtlResidencySetTag>(
          [dev newResidencySetWithDescriptor:desc.get() error:&error]);
      if (!staticSet || !transientSet) {
        return;
      }
      id<MTLResidencySet> staticObj = metal_direct::objcGet<id<MTLResidencySet>>(staticSet);
      id<MTLResidencySet> transientObj = metal_direct::objcGet<id<MTLResidencySet>>(transientSet);
      [staticObj commit];
      [staticObj requestResidency];
      [transientObj commit];
      [transientObj requestResidency];

      std::scoped_lock lock(staticSet_.mutex, transientSet_.mutex);
      staticSet_.residencySet = std::move(staticSet);
      staticSet_.dirty.store(false, std::memory_order_release);
      staticSet_.hasDeferred.store(false, std::memory_order_release);
      transientSet_.residencySet = std::move(transientSet);
      transientSet_.dirty.store(false, std::memory_order_release);
      transientSet_.hasDeferred.store(false, std::memory_order_release);
      submittedSeq_.store(0u, std::memory_order_release);
      completedSeq_.store(0u, std::memory_order_release);
      activeRecordings_.store(0u, std::memory_order_release);
      active_.store(true, std::memory_order_release);
    }
  }
}

void ResidencySetTracker::shutdown() noexcept {
  metal_base::RetainedObjC<metal_base::MtlResidencySetTag> rawStatic;
  metal_base::RetainedObjC<metal_base::MtlResidencySetTag> rawTransient;
  std::vector<metal_base::RetainedObjC<metal_base::MtlAllocationTag>> toRelease;
  {
    std::scoped_lock lock(staticSet_.mutex, transientSet_.mutex);
    active_.store(false, std::memory_order_release);
    auto drain = [&](SetState& s,
                     metal_base::RetainedObjC<metal_base::MtlResidencySetTag>& outRaw) {
      s.dirty.store(false, std::memory_order_release);
      s.hasDeferred.store(false, std::memory_order_release);
      outRaw = std::move(s.residencySet);
      s.entries.forEachOccupied([&](obj_handle_t, Entry& e) noexcept {
        if (e.retainedAlloc) {
          toRelease.push_back(std::move(e.retainedAlloc));
        }
      });
      s.entries.clear();
      s.deferredHandles.clear();
    };
    drain(staticSet_, rawStatic);
    drain(transientSet_, rawTransient);
  }
  if (!rawStatic && !rawTransient && toRelease.empty()) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    @autoreleasepool {
      if (rawStatic) {
        id<MTLResidencySet> set = metal_direct::objcGet<id<MTLResidencySet>>(rawStatic);
        [set removeAllAllocations];
        [set commit];
        [set endResidency];
      }
      if (rawTransient) {
        id<MTLResidencySet> set = metal_direct::objcGet<id<MTLResidencySet>>(rawTransient);
        [set removeAllAllocations];
        [set commit];
        [set endResidency];
      }
      toRelease.clear();
      rawStatic.reset();
      rawTransient.reset();
    }
  }
}

void ResidencySetTracker::attachToMetal4Queue(void* mtl4Queue) noexcept {
  if (!mtl4Queue) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    std::scoped_lock lock(staticSet_.mutex, transientSet_.mutex);
    id<MTL4CommandQueue> q = metal_direct::objcCast<id<MTL4CommandQueue>>(mtl4Queue);
    if (staticSet_.residencySet) {
      [q addResidencySet:metal_direct::objcGet<id<MTLResidencySet>>(staticSet_.residencySet)];
    }
    if (transientSet_.residencySet) {
      [q addResidencySet:metal_direct::objcGet<id<MTLResidencySet>>(transientSet_.residencySet)];
    }
  }
}

void ResidencySetTracker::detachFromMetal4Queue(void* mtl4Queue) noexcept {
  if (!mtl4Queue) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    std::scoped_lock lock(staticSet_.mutex, transientSet_.mutex);
    id<MTL4CommandQueue> q = metal_direct::objcCast<id<MTL4CommandQueue>>(mtl4Queue);
    if (staticSet_.residencySet) {
      [q removeResidencySet:metal_direct::objcGet<id<MTLResidencySet>>(staticSet_.residencySet)];
    }
    if (transientSet_.residencySet) {
      [q removeResidencySet:metal_direct::objcGet<id<MTLResidencySet>>(transientSet_.residencySet)];
    }
  }
}

void ResidencySetTracker::addToSet(SetState& s, obj_handle_t allocHandle) noexcept {
  if (!allocHandle || !active_.load(std::memory_order_acquire)) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    metal_base::RetainedObjC<metal_base::MtlAllocationTag> cancelledRetain;
    {
      std::lock_guard lock(s.mutex);
      if (!s.residencySet) {
        return;
      }
      auto& entry = s.entries.findOrInsert(allocHandle);
      if (entry.refCount == 0u) {
        if (entry.retainedAlloc) {
          cancelledRetain = std::move(entry.retainedAlloc);
          entry.retireAfterSeq = 0u;
        } else {
          id<MTLResidencySet> set = metal_direct::objcGet<id<MTLResidencySet>>(s.residencySet);
          id<MTLAllocation> alloc = metal_direct::objcCast<id<MTLAllocation>>(allocHandle);
          [set addAllocation:alloc];
          s.dirty.store(true, std::memory_order_release);
        }
      }
      ++entry.refCount;
    }
    if (cancelledRetain) {
      @autoreleasepool {
        cancelledRetain.reset();
      }
    }
  }
}

void ResidencySetTracker::removeFromSet(SetState& s, obj_handle_t allocHandle) noexcept {
  if (!allocHandle || !active_.load(std::memory_order_acquire)) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    std::lock_guard lock(s.mutex);
    if (!s.residencySet) {
      return;
    }
    auto* entry = s.entries.find(allocHandle);
    if (!entry || entry->refCount == 0u) {
      return;
    }
    if (--entry->refCount == 0u) {
      id<MTLAllocation> alloc = metal_direct::objcCast<id<MTLAllocation>>(allocHandle);
      entry->retainedAlloc = metal_direct::retainObjC<metal_base::MtlAllocationTag>(alloc);
      entry->retireAfterSeq = currentRetireWatermark();
      if (!entry->inDeferredList) {
        entry->inDeferredList = true;
        s.deferredHandles.push_back(allocHandle);
      }
      s.hasDeferred.store(true, std::memory_order_release);
    }
  }
}

void ResidencySetTracker::addAllocation(obj_handle_t allocHandle) noexcept {
  addToSet(staticSet_, allocHandle);
}

void ResidencySetTracker::removeAllocation(obj_handle_t allocHandle) noexcept {
  removeFromSet(staticSet_, allocHandle);
}

void ResidencySetTracker::addTransientAllocation(obj_handle_t allocHandle) noexcept {
  addToSet(transientSet_, allocHandle);
}

void ResidencySetTracker::removeTransientAllocation(obj_handle_t allocHandle) noexcept {
  removeFromSet(transientSet_, allocHandle);
}

void ResidencySetTracker::commitSetLocked(
    SetState& s,
    std::vector<metal_base::RetainedObjC<metal_base::MtlAllocationTag>>& toRelease) noexcept {
  if (!s.dirty.load(std::memory_order_acquire) && !s.hasDeferred.load(std::memory_order_acquire)) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    if (!s.residencySet) {
      s.dirty.store(false, std::memory_order_release);
      s.hasDeferred.store(false, std::memory_order_release);
      s.entries.forEachOccupied([&](obj_handle_t, Entry& e) noexcept {
        if (e.retainedAlloc) {
          toRelease.push_back(std::move(e.retainedAlloc));
        }
      });
      s.entries.clear();
      s.deferredHandles.clear();
      return;
    }
    id<MTLResidencySet> set = metal_direct::objcGet<id<MTLResidencySet>>(s.residencySet);
    bool needCommit = s.dirty.exchange(false, std::memory_order_acq_rel);
    if (!s.deferredHandles.empty()) {
      const std::uint64_t completed = completedSeq_.load(std::memory_order_acquire);
      std::size_t keepIdx = 0u;
      for (std::size_t i = 0u; i < s.deferredHandles.size(); ++i) {
        const obj_handle_t h = s.deferredHandles[i];
        auto* entry = s.entries.find(h);
        if (!entry) {
          continue;
        }
        if (entry->refCount > 0u || !entry->retainedAlloc) {
          entry->inDeferredList = false;
          continue;
        }
        if (entry->retireAfterSeq <= completed) {
          id<MTLAllocation> alloc = metal_direct::objcGet<id<MTLAllocation>>(entry->retainedAlloc);
          [set removeAllocation:alloc];
          toRelease.push_back(std::move(entry->retainedAlloc));
          s.entries.erase(h);
          needCommit = true;
        } else {
          s.deferredHandles[keepIdx++] = h;
        }
      }
      s.deferredHandles.resize(keepIdx);
      if (s.deferredHandles.empty()) {
        s.hasDeferred.store(false, std::memory_order_release);
      }
    }
    if (needCommit) {
      [set commit];
    }
  }
}

void ResidencySetTracker::commitIfDirty() noexcept {
  if (!active_.load(std::memory_order_acquire)) {
    return;
  }
  const bool staticNeedsWork = staticSet_.dirty.load(std::memory_order_acquire) ||
                               staticSet_.hasDeferred.load(std::memory_order_acquire);
  const bool transientNeedsWork = transientSet_.dirty.load(std::memory_order_acquire) ||
                                  transientSet_.hasDeferred.load(std::memory_order_acquire);
  if (!staticNeedsWork && !transientNeedsWork) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    thread_local std::vector<metal_base::RetainedObjC<metal_base::MtlAllocationTag>> toRelease;
    toRelease.clear();
    if (staticNeedsWork) {
      std::lock_guard lock(staticSet_.mutex);
      commitSetLocked(staticSet_, toRelease);
    }
    if (transientNeedsWork) {
      std::lock_guard lock(transientSet_.mutex);
      commitSetLocked(transientSet_, toRelease);
    }
    if (!toRelease.empty()) {
      @autoreleasepool {
        toRelease.clear();
      }
    }
  }
}

}  // namespace dxmt9
