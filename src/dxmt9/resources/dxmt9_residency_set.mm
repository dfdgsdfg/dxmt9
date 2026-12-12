#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_residency_set.hpp"

#include <cstdlib>
#include <cstring>

namespace dxmt9 {

ResidencySetTracker::~ResidencySetTracker() {
  shutdown();
}

void ResidencySetTracker::init(WMT::Device device) noexcept {
  shutdown();
  if (!device) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    @autoreleasepool {
      id<MTLDevice> dev = (__bridge id<MTLDevice>)(void*)device.handle;
      if (!dev) {
        return;
      }
      MTLResidencySetDescriptor* desc = [[MTLResidencySetDescriptor alloc] init];
      if (!desc) {
        return;
      }
      desc.label = @"dxmt9.queue.static";
      desc.initialCapacity = 256u;
      NSError* error = nil;
      id<MTLResidencySet> staticSet = [dev newResidencySetWithDescriptor:desc error:&error];
      desc.label = @"dxmt9.queue.transient";
      desc.initialCapacity = 32u;
      id<MTLResidencySet> transientSet = [dev newResidencySetWithDescriptor:desc error:&error];
      [desc release];
      if (!staticSet || !transientSet) {
        if (staticSet) [staticSet release];
        if (transientSet) [transientSet release];
        return;
      }
      [staticSet commit];
      [staticSet requestResidency];
      [transientSet commit];
      [transientSet requestResidency];

      std::lock_guard lock(mutex_);
      staticSet_.residencySet = (void*)staticSet;
      staticSet_.dirty.store(false, std::memory_order_release);
      staticSet_.hasDeferred.store(false, std::memory_order_release);
      transientSet_.residencySet = (void*)transientSet;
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
  void* rawStatic = nullptr;
  void* rawTransient = nullptr;
  std::vector<void*> toRelease;
  {
    std::lock_guard lock(mutex_);
    active_.store(false, std::memory_order_release);
    auto drain = [&](SetState& s, void*& outRaw) {
      s.dirty.store(false, std::memory_order_release);
      s.hasDeferred.store(false, std::memory_order_release);
      outRaw = s.residencySet;
      s.residencySet = nullptr;
      for (auto& [h, e] : s.entries) {
        (void)h;
        if (e.retainedAlloc) {
          toRelease.push_back(e.retainedAlloc);
        }
      }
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
      auto releaseSet = [](void* raw) {
        if (!raw) return;
        id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)raw;
        [set removeAllAllocations];
        [set commit];
        [set endResidency];
        [set release];
      };
      if (rawStatic) {
        id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)rawStatic;
        [set removeAllAllocations];
        [set commit];
        [set endResidency];
      }
      if (rawTransient) {
        id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)rawTransient;
        [set removeAllAllocations];
        [set commit];
        [set endResidency];
      }
      for (void* p : toRelease) {
        if (p) {
          [(__bridge id<MTLAllocation>)p release];
        }
      }
      if (rawStatic) {
        [(__bridge id<MTLResidencySet>)rawStatic release];
      }
      if (rawTransient) {
        [(__bridge id<MTLResidencySet>)rawTransient release];
      }
      (void)releaseSet;
    }
  }
}

void ResidencySetTracker::attachToMetal4Queue(void* mtl4Queue) noexcept {
  if (!mtl4Queue) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    std::lock_guard lock(mutex_);
    id<MTL4CommandQueue> q = (__bridge id<MTL4CommandQueue>)mtl4Queue;
    if (staticSet_.residencySet) {
      [q addResidencySet:(__bridge id<MTLResidencySet>)staticSet_.residencySet];
    }
    if (transientSet_.residencySet) {
      [q addResidencySet:(__bridge id<MTLResidencySet>)transientSet_.residencySet];
    }
  }
}

void ResidencySetTracker::detachFromMetal4Queue(void* mtl4Queue) noexcept {
  if (!mtl4Queue) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    std::lock_guard lock(mutex_);
    id<MTL4CommandQueue> q = (__bridge id<MTL4CommandQueue>)mtl4Queue;
    if (staticSet_.residencySet) {
      [q removeResidencySet:(__bridge id<MTLResidencySet>)staticSet_.residencySet];
    }
    if (transientSet_.residencySet) {
      [q removeResidencySet:(__bridge id<MTLResidencySet>)transientSet_.residencySet];
    }
  }
}

void ResidencySetTracker::addToSet(SetState& s, obj_handle_t allocHandle) noexcept {
  if (!allocHandle || !active_.load(std::memory_order_acquire)) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    void* cancelledRetain = nullptr;
    {
      std::lock_guard lock(mutex_);
      if (!s.residencySet) {
        return;
      }
      auto& entry = s.entries[allocHandle];
      if (entry.refCount == 0u) {
        if (entry.retainedAlloc != nullptr) {
          cancelledRetain = entry.retainedAlloc;
          entry.retainedAlloc = nullptr;
          entry.retireAfterSeq = 0u;
        } else {
          id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)s.residencySet;
          id<MTLAllocation> alloc = (__bridge id<MTLAllocation>)(void*)allocHandle;
          [set addAllocation:alloc];
          s.dirty.store(true, std::memory_order_release);
        }
      }
      ++entry.refCount;
    }
    if (cancelledRetain) {
      @autoreleasepool {
        [(__bridge id<MTLAllocation>)cancelledRetain release];
      }
    }
  }
}

void ResidencySetTracker::removeFromSet(SetState& s, obj_handle_t allocHandle) noexcept {
  if (!allocHandle || !active_.load(std::memory_order_acquire)) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    std::lock_guard lock(mutex_);
    if (!s.residencySet) {
      return;
    }
    auto it = s.entries.find(allocHandle);
    if (it == s.entries.end() || it->second.refCount == 0u) {
      return;
    }
    if (--it->second.refCount == 0u) {
      id<MTLAllocation> alloc = (__bridge id<MTLAllocation>)(void*)allocHandle;
      it->second.retainedAlloc = (void*)[alloc retain];
      it->second.retireAfterSeq = currentRetireWatermark();
      if (!it->second.inDeferredList) {
        it->second.inDeferredList = true;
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

void ResidencySetTracker::commitSetLocked(SetState& s, std::vector<void*>& toRelease) noexcept {
  if (!s.dirty.load(std::memory_order_acquire) && !s.hasDeferred.load(std::memory_order_acquire)) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    if (!s.residencySet) {
      s.dirty.store(false, std::memory_order_release);
      s.hasDeferred.store(false, std::memory_order_release);
      for (auto& [h, e] : s.entries) {
        (void)h;
        if (e.retainedAlloc) {
          toRelease.push_back(e.retainedAlloc);
          e.retainedAlloc = nullptr;
        }
      }
      s.entries.clear();
      s.deferredHandles.clear();
      return;
    }
    id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)s.residencySet;
    bool needCommit = s.dirty.exchange(false, std::memory_order_acq_rel);
    if (!s.deferredHandles.empty()) {
      const std::uint64_t completed = completedSeq_.load(std::memory_order_acquire);
      std::size_t keepIdx = 0u;
      for (std::size_t i = 0u; i < s.deferredHandles.size(); ++i) {
        const obj_handle_t h = s.deferredHandles[i];
        auto it = s.entries.find(h);
        if (it == s.entries.end()) {
          continue;
        }
        if (it->second.refCount > 0u || it->second.retainedAlloc == nullptr) {
          it->second.inDeferredList = false;
          continue;
        }
        if (it->second.retireAfterSeq <= completed) {
          id<MTLAllocation> alloc = (__bridge id<MTLAllocation>)it->second.retainedAlloc;
          [set removeAllocation:alloc];
          toRelease.push_back(it->second.retainedAlloc);
          s.entries.erase(it);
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
    std::vector<void*> toRelease;
    {
      std::lock_guard lock(mutex_);
      if (staticNeedsWork) {
        commitSetLocked(staticSet_, toRelease);
      }
      if (transientNeedsWork) {
        commitSetLocked(transientSet_, toRelease);
      }
    }
    if (!toRelease.empty()) {
      @autoreleasepool {
        for (void* p : toRelease) {
          if (p) {
            [(__bridge id<MTLAllocation>)p release];
          }
        }
      }
    }
  }
}

}  // namespace dxmt9
