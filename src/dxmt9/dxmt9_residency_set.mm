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
      desc.label = @"dxmt9.queue";
      desc.initialCapacity = 256u;
      NSError* error = nil;
      id<MTLResidencySet> set = [dev newResidencySetWithDescriptor:desc error:&error];
      [desc release];
      if (!set) {
        return;
      }
      [set commit];
      [set requestResidency];

      std::lock_guard lock(mutex_);
      residencySet_ = (void*)set;
      dirty_.store(false, std::memory_order_release);
      hasDeferred_.store(false, std::memory_order_release);
      submittedSeq_.store(0u, std::memory_order_release);
      completedSeq_.store(0u, std::memory_order_release);
      activeRecordings_.store(0u, std::memory_order_release);
      active_.store(true, std::memory_order_release);
    }
  }
}

void ResidencySetTracker::shutdown() noexcept {
  void* rawSet = nullptr;
  std::vector<void*> toRelease;
  {
    std::lock_guard lock(mutex_);
    active_.store(false, std::memory_order_release);
    dirty_.store(false, std::memory_order_release);
    hasDeferred_.store(false, std::memory_order_release);
    rawSet = residencySet_;
    residencySet_ = nullptr;
    for (auto& [h, e] : entries_) {
      (void)h;
      if (e.retainedAlloc) {
        toRelease.push_back(e.retainedAlloc);
      }
    }
    entries_.clear();
    deferredHandles_.clear();
  }
  if (!rawSet && toRelease.empty()) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    @autoreleasepool {
      id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)rawSet;
      if (set) {
        [set removeAllAllocations];
        [set commit];
        [set endResidency];
      }
      for (void* p : toRelease) {
        if (p) {
          [(__bridge id<MTLAllocation>)p release];
        }
      }
      if (set) {
        [set release];
      }
    }
  }
}

void ResidencySetTracker::attachToMetal4Queue(void* mtl4Queue) noexcept {
  if (!mtl4Queue) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    std::lock_guard lock(mutex_);
    if (!residencySet_) {
      return;
    }
    id<MTL4CommandQueue> q = (__bridge id<MTL4CommandQueue>)mtl4Queue;
    id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)residencySet_;
    [q addResidencySet:set];
  }
}

void ResidencySetTracker::detachFromMetal4Queue(void* mtl4Queue) noexcept {
  if (!mtl4Queue) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    std::lock_guard lock(mutex_);
    if (!residencySet_) {
      return;
    }
    id<MTL4CommandQueue> q = (__bridge id<MTL4CommandQueue>)mtl4Queue;
    id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)residencySet_;
    [q removeResidencySet:set];
  }
}

void ResidencySetTracker::addAllocation(obj_handle_t allocHandle) noexcept {
  if (!allocHandle || !active_.load(std::memory_order_acquire)) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    void* cancelledRetain = nullptr;
    {
      std::lock_guard lock(mutex_);
      if (!residencySet_) {
        return;
      }
      auto& entry = entries_[allocHandle];
      if (entry.refCount == 0u) {
        if (entry.retainedAlloc != nullptr) {
          // Revive an allocation still waiting in deferred retirement: it is
          // already present in the MTLResidencySet, so just cancel its deferred
          // removal and release our extra retain outside the lock.
          cancelledRetain = entry.retainedAlloc;
          entry.retainedAlloc = nullptr;
          entry.retireAfterSeq = 0u;
        } else {
          id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)residencySet_;
          id<MTLAllocation> alloc = (__bridge id<MTLAllocation>)(void*)allocHandle;
          [set addAllocation:alloc];
          dirty_.store(true, std::memory_order_release);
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

void ResidencySetTracker::removeAllocation(obj_handle_t allocHandle) noexcept {
  if (!allocHandle || !active_.load(std::memory_order_acquire)) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    std::lock_guard lock(mutex_);
    if (!residencySet_) {
      return;
    }
    auto it = entries_.find(allocHandle);
    if (it == entries_.end() || it->second.refCount == 0u) {
      return;
    }
    if (--it->second.refCount == 0u) {
      id<MTLAllocation> alloc = (__bridge id<MTLAllocation>)(void*)allocHandle;
      // Keep the allocation both resident in MTLResidencySet and ObjC-retained
      // until all recording and in-flight Metal 4 CBs have completed on GPU.
      // This prevents both premature GPU unmapping (kIOGPUCommandBufferCallbackErrorPageFault)
      // and ObjC pointer-address ABA reuse while prior CBs are still running.
      it->second.retainedAlloc = (void*)[alloc retain];
      it->second.retireAfterSeq = currentRetireWatermark();
      if (!it->second.inDeferredList) {
        it->second.inDeferredList = true;
        deferredHandles_.push_back(allocHandle);
      }
      hasDeferred_.store(true, std::memory_order_release);
    }
  }
}

void ResidencySetTracker::commitIfDirty() noexcept {
  if (!active_.load(std::memory_order_acquire)) {
    return;
  }
  if (!dirty_.load(std::memory_order_acquire) && !hasDeferred_.load(std::memory_order_acquire)) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    std::vector<void*> toRelease;
    {
      std::lock_guard lock(mutex_);
      if (!residencySet_) {
        dirty_.store(false, std::memory_order_release);
        hasDeferred_.store(false, std::memory_order_release);
        for (auto& [h, e] : entries_) {
          (void)h;
          if (e.retainedAlloc) {
            toRelease.push_back(e.retainedAlloc);
            e.retainedAlloc = nullptr;
          }
        }
        entries_.clear();
        deferredHandles_.clear();
      } else {
        id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)residencySet_;
        bool needCommit = dirty_.exchange(false, std::memory_order_acq_rel);
        if (!deferredHandles_.empty()) {
          const std::uint64_t completed = completedSeq_.load(std::memory_order_acquire);
          std::size_t keepIdx = 0u;
          for (std::size_t i = 0u; i < deferredHandles_.size(); ++i) {
            const obj_handle_t h = deferredHandles_[i];
            auto it = entries_.find(h);
            if (it == entries_.end()) {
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
              entries_.erase(it);
              needCommit = true;
            } else {
              deferredHandles_[keepIdx++] = h;
            }
          }
          deferredHandles_.resize(keepIdx);
          if (deferredHandles_.empty()) {
            hasDeferred_.store(false, std::memory_order_release);
          }
        }
        if (needCommit) {
          [set commit];
        }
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
