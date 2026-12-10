#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_residency_set.hpp"

#include <cstdlib>
#include <cstring>

namespace dxmt9 {

namespace {

bool residencySetDisabled() noexcept {
  static const bool disabled = []() noexcept {
    const char* value = std::getenv("DXMT9_DISABLE_RESIDENCY_SET");
    return value && value[0] != '\0' && std::strcmp(value, "0") != 0;
  }();
  return disabled;
}

}  // namespace

ResidencySetTracker::~ResidencySetTracker() {
  shutdown();
}

void ResidencySetTracker::init(WMT::Device device, WMT::CommandQueue queue) noexcept {
  shutdown();
  if (!device || !queue || residencySetDisabled()) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    @autoreleasepool {
      id<MTLDevice> dev = (__bridge id<MTLDevice>)(void*)device.handle;
      id<MTLCommandQueue> mtlQueue = (__bridge id<MTLCommandQueue>)(void*)queue.handle;
      if (!dev || !mtlQueue) {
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
      [mtlQueue addResidencySet:set];

      std::lock_guard lock(mutex_);
      residencySet_ = (void*)set;
      queue_ = (void*)[mtlQueue retain];
      dirty_.store(false, std::memory_order_release);
      active_.store(true, std::memory_order_release);
    }
  }
}

void ResidencySetTracker::shutdown() noexcept {
  void* rawSet = nullptr;
  void* rawQueue = nullptr;
  std::vector<void*> toRelease;
  {
    std::lock_guard lock(mutex_);
    active_.store(false, std::memory_order_release);
    dirty_.store(false, std::memory_order_release);
    rawSet = residencySet_;
    rawQueue = queue_;
    residencySet_ = nullptr;
    queue_ = nullptr;
    refCounts_.clear();
    toRelease.swap(pendingRelease_);
  }
  if (!rawSet && !rawQueue && toRelease.empty()) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    @autoreleasepool {
      id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)rawSet;
      id<MTLCommandQueue> mtlQueue = (__bridge id<MTLCommandQueue>)rawQueue;
      if (set) {
        if (mtlQueue) {
          [mtlQueue removeResidencySet:set];
        }
        [set removeAllAllocations];
        [set commit];
        [set endResidency];
      }
      for (void* p : toRelease) {
        if (p) {
          [(__bridge id<MTLAllocation>)p release];
        }
      }
      if (mtlQueue) {
        [mtlQueue release];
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
    std::lock_guard lock(mutex_);
    if (!residencySet_) {
      return;
    }
    auto& count = refCounts_[allocHandle];
    if (count++ == 0u) {
      id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)residencySet_;
      id<MTLAllocation> alloc = (__bridge id<MTLAllocation>)(void*)allocHandle;
      [set addAllocation:alloc];
      dirty_.store(true, std::memory_order_release);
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
    auto it = refCounts_.find(allocHandle);
    if (it == refCounts_.end()) {
      return;
    }
    if (--it->second == 0u) {
      refCounts_.erase(it);
      id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)residencySet_;
      id<MTLAllocation> alloc = (__bridge id<MTLAllocation>)(void*)allocHandle;
      pendingRelease_.push_back((void*)[alloc retain]);
      [set removeAllocation:alloc];
      dirty_.store(true, std::memory_order_release);
    }
  }
}

void ResidencySetTracker::commitIfDirty() noexcept {
  if (!active_.load(std::memory_order_acquire) ||
      !dirty_.load(std::memory_order_acquire)) {
    return;
  }
  if (@available(macOS 15.0, *)) {
    std::vector<void*> toRelease;
    {
      std::lock_guard lock(mutex_);
      if (!residencySet_) {
        dirty_.store(false, std::memory_order_release);
        toRelease.swap(pendingRelease_);
      } else {
        const bool wasDirty = dirty_.exchange(false, std::memory_order_acq_rel);
        if (wasDirty || !pendingRelease_.empty()) {
          id<MTLResidencySet> set = (__bridge id<MTLResidencySet>)residencySet_;
          [set commit];
          toRelease.swap(pendingRelease_);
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
