#pragma once

// dxmt9-native opaque RAII wrappers for Objective-C / Metal objects.
// Pure C++ header: zero Objective-C/Metal framework imports and zero legacy WMT wrappers.

#include "dxmt9_metal_types.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace dxmt9::metal_base {

struct ObjcBlockTag {};
struct ObjcObjectTag {};
struct MtlDeviceTag {};
struct MtlCommandQueueTag {};
struct Mtl4CommandQueueTag {};
struct Mtl4CommandAllocatorTag {};
struct Mtl4CommandBufferTag {};
struct Mtl4CommitOptionsTag {};
struct Mtl4ArgumentTableTag {};
struct MtlEventTag {};
struct MtlSharedEventTag {};
struct MtlResidencySetTag {};
struct MtlAllocationTag {};
struct Mtl4RenderPassDescTag {};
struct Mtl4RenderEncoderTag {};
struct Mtl4ComputeEncoderTag {};
struct MtlFenceTag {};
struct Mtl4CounterHeapTag {};
struct MtlBufferTag {};
struct MtlTextureTag {};
struct MtlSamplerStateTag {};
struct MtlDepthStencilStateTag {};
struct MtlHeapTag {};
struct MtlRenderPipelineStateTag {};
struct MtlLibraryTag {};
struct MtlArchiveTag {};
struct MtlDrawableTag {};
struct MtlLayerTag {};
struct Mtl4CompilerTag {};
struct Mtl4FxSpatialScalerTag {};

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

// Non-owning typed 64-bit handle to an Objective-C / Metal object.
template <typename Tag>
class ObjCRef {
public:
  obj_handle_t handle = kNullObjHandle;

  constexpr ObjCRef() noexcept = default;
  constexpr ObjCRef(obj_handle_t h) noexcept : handle(h) {}
  static ObjCRef fromPtr(void* p) noexcept {
    return ObjCRef(static_cast<obj_handle_t>(reinterpret_cast<std::uintptr_t>(p)));
  }

  void retain() const noexcept {
    if (handle != kNullObjHandle) NSObject_retain(handle);
  }
  void release() const noexcept {
    if (handle != kNullObjHandle) NSObject_release(handle);
  }

  void* ptr() const noexcept {
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(handle));
  }

  constexpr bool operator==(std::nullptr_t) const noexcept { return handle == kNullObjHandle; }
  constexpr bool operator!=(std::nullptr_t) const noexcept { return handle != kNullObjHandle; }
  constexpr bool operator==(ObjCRef other) const noexcept { return handle == other.handle; }
  constexpr bool operator!=(ObjCRef other) const noexcept { return handle != other.handle; }

  constexpr explicit operator bool() const noexcept { return handle != kNullObjHandle; }
  constexpr operator obj_handle_t() const noexcept { return handle; }
};

// Shared-ownership intrusive-refcounted handle inheriting ObjCRef<Tag>.
template <typename Tag>
class SharedObjC : public ObjCRef<Tag> {
public:
  constexpr SharedObjC() noexcept = default;

  SharedObjC(const SharedObjC& copy) noexcept : ObjCRef<Tag>(copy.handle) { this->retain(); }
  SharedObjC(SharedObjC&& move) noexcept
      : ObjCRef<Tag>(std::exchange(move.handle, kNullObjHandle)) {}
  SharedObjC(ObjCRef<Tag> nonRetained) noexcept : ObjCRef<Tag>(nonRetained.handle) {
    this->retain();
  }

  static SharedObjC adopt(obj_handle_t retained) noexcept {
    SharedObjC out;
    out.handle = retained;
    return out;
  }

  static SharedObjC adoptPtr(void* retainedPtr) noexcept {
    return adopt(static_cast<obj_handle_t>(reinterpret_cast<std::uintptr_t>(retainedPtr)));
  }

  static SharedObjC retainHandle(obj_handle_t nonRetained) noexcept {
    return SharedObjC(ObjCRef<Tag>(nonRetained));
  }

  SharedObjC& operator=(const SharedObjC& copy) noexcept {
    const obj_handle_t next = copy.handle;
    if (next != kNullObjHandle) NSObject_retain(next);
    reset(next);
    return *this;
  }

  SharedObjC& operator=(ObjCRef<Tag> nonRetained) noexcept {
    const obj_handle_t next = nonRetained.handle;
    if (next != kNullObjHandle) NSObject_retain(next);
    reset(next);
    return *this;
  }

  SharedObjC& operator=(SharedObjC&& move) noexcept {
    if (this != &move) {
      reset(std::exchange(move.handle, kNullObjHandle));
    }
    return *this;
  }

  SharedObjC& operator=(std::nullptr_t) noexcept {
    reset();
    return *this;
  }

  ~SharedObjC() noexcept { reset(); }

  void reset(obj_handle_t retained = kNullObjHandle) noexcept {
    if (this->handle != kNullObjHandle) {
      NSObject_release(this->handle);
    }
    this->handle = retained;
  }
};

using MtlEventRef = ObjCRef<MtlEventTag>;
using MtlEventHandle = SharedObjC<MtlEventTag>;
using MtlSharedEventRef = ObjCRef<MtlSharedEventTag>;
using MtlSharedEventHandle = SharedObjC<MtlSharedEventTag>;
using MtlTextureRef = ObjCRef<MtlTextureTag>;
using MtlTextureHandle = SharedObjC<MtlTextureTag>;
using MtlBufferRef = ObjCRef<MtlBufferTag>;
using MtlBufferHandle = SharedObjC<MtlBufferTag>;
using MtlSamplerRef = ObjCRef<MtlSamplerStateTag>;
using MtlSamplerHandle = SharedObjC<MtlSamplerStateTag>;
using MtlDepthStencilRef = ObjCRef<MtlDepthStencilStateTag>;
using MtlDepthStencilHandle = SharedObjC<MtlDepthStencilStateTag>;
using MtlHeapRef = ObjCRef<MtlHeapTag>;
using MtlHeapHandle = SharedObjC<MtlHeapTag>;
using MtlRenderPipelineRef = ObjCRef<MtlRenderPipelineStateTag>;
using MtlRenderPipelineHandle = SharedObjC<MtlRenderPipelineStateTag>;
using MtlDrawableRef = ObjCRef<MtlDrawableTag>;
using MtlDrawableHandle = SharedObjC<MtlDrawableTag>;
using MtlLayerRef = ObjCRef<MtlLayerTag>;
using MtlLayerHandle = SharedObjC<MtlLayerTag>;
using MtlLibraryRef = ObjCRef<MtlLibraryTag>;
using MtlLibraryHandle = SharedObjC<MtlLibraryTag>;
using MtlArchiveRef = ObjCRef<MtlArchiveTag>;
using MtlArchiveHandle = SharedObjC<MtlArchiveTag>;
using MtlDeviceRef = ObjCRef<MtlDeviceTag>;
using MtlDeviceHandle = SharedObjC<MtlDeviceTag>;

inline MtlDeviceHandle copyDefaultMetalDevice() noexcept {
  return MtlDeviceHandle::adopt(dxmt9CopyDefaultMetalDevice());
}

}  // namespace dxmt9::metal_base
