#pragma once

// dxmt9-native opaque RAII wrapper for retained Objective-C / Metal objects.
// Pure C++ header: zero Objective-C/Metal framework imports and zero legacy
// WMT:: dependencies.

#include "dxmt9_metal_types.h"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace dxmt9::metal_base {

struct ObjcBlockTag {};
struct MtlDeviceTag {};
struct Mtl4CommandQueueTag {};
struct Mtl4CommandAllocatorTag {};
struct Mtl4CommandBufferTag {};
struct Mtl4ArgumentTableTag {};
struct MtlSharedEventTag {};
struct MtlResidencySetTag {};
struct MtlAllocationTag {};
struct Mtl4RenderPassDescTag {};
struct Mtl4RenderEncoderTag {};
struct Mtl4ComputeEncoderTag {};
struct MtlFenceTag {};
struct Mtl4CounterHeapTag {};

// Move-only RAII holder owning a single retained Objective-C object pointer (+1).
template <typename Tag>
class RetainedObjC {
public:
  constexpr RetainedObjC() noexcept = default;
  constexpr RetainedObjC(std::nullptr_t) noexcept {}
  RetainedObjC(const RetainedObjC&) = delete;
  RetainedObjC& operator=(const RetainedObjC&) = delete;

  RetainedObjC(RetainedObjC&& other) noexcept : ptr_(other.release()) {}
  RetainedObjC& operator=(RetainedObjC&& other) noexcept {
    if (this != &other) {
      reset(other.release());
    }
    return *this;
  }
  RetainedObjC& operator=(std::nullptr_t) noexcept {
    reset();
    return *this;
  }

  ~RetainedObjC() noexcept { reset(); }

  static RetainedObjC adopt(void* retainedPtr) noexcept {
    RetainedObjC h;
    h.ptr_ = retainedPtr;
    return h;
  }

  static RetainedObjC retain(void* unretainedPtr) noexcept {
    if (unretainedPtr) {
      NSObject_retain(static_cast<obj_handle_t>(reinterpret_cast<std::uintptr_t>(unretainedPtr)));
    }
    return adopt(unretainedPtr);
  }

  RetainedObjC clone() const noexcept { return retain(ptr_); }

  void reset(void* retainedPtr = nullptr) noexcept {
    if (ptr_) {
      NSObject_release(static_cast<obj_handle_t>(reinterpret_cast<std::uintptr_t>(ptr_)));
    }
    ptr_ = retainedPtr;
  }

  void* release() noexcept { return std::exchange(ptr_, nullptr); }
  void* get() const noexcept { return ptr_; }
  explicit operator bool() const noexcept { return ptr_ != nullptr; }

private:
  void* ptr_ = nullptr;
};

}  // namespace dxmt9::metal_base
