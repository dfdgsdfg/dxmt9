#pragma once

#include "dxmt9_metal_types.h"

#include <cstddef>
#include <cstdint>

namespace WMT {

class MacdrvMetalDevice {
public:
  obj_handle_t handle;

  MacdrvMetalDevice() noexcept : handle(NULL_OBJECT_HANDLE) {}
  MacdrvMetalDevice(obj_handle_t h) noexcept : handle(h) {}

  void release() noexcept { MacdrvMetalDevice_release(handle); }

  operator bool() const noexcept { return handle != 0; }
  operator obj_handle_t() const noexcept { return handle; }
};

class MacdrvMetalView {
public:
  obj_handle_t handle;

  MacdrvMetalView() noexcept : handle(NULL_OBJECT_HANDLE) {}
  MacdrvMetalView(obj_handle_t h) noexcept : handle(h) {}

  void release() noexcept { ReleaseMetalView(handle); }

  operator bool() const noexcept { return handle != 0; }
  operator obj_handle_t() const noexcept { return handle; }
};

class Object {
public:
  obj_handle_t handle;

  Object() noexcept : handle(NULL_OBJECT_HANDLE) {}
  Object(obj_handle_t h) noexcept : handle(h) {}

  void retain() noexcept { NSObject_retain(handle); }
  void release() noexcept { NSObject_release(handle); }

  bool operator==(std::nullptr_t) const noexcept { return handle == 0; }
  bool operator!=(std::nullptr_t) const noexcept { return handle != 0; }
  bool operator==(Object obj) const noexcept { return handle == obj.handle; }
  bool operator!=(Object obj) const noexcept { return handle != obj.handle; }

  operator bool() const noexcept { return handle != 0; }
  operator obj_handle_t() const noexcept { return handle; }
};

template <typename Class>
class Reference : public Class {
public:
  Reference() noexcept { this->handle = NULL_OBJECT_HANDLE; }
  Reference(const Reference& copy) noexcept {
    this->handle = copy.handle;
    this->retain();
  }
  Reference(Reference&& move) noexcept {
    this->handle = move.handle;
    move.handle = NULL_OBJECT_HANDLE;
  }
  Reference(Class non_retained) noexcept {
    this->handle = non_retained.handle;
    this->retain();
  }
  Reference(obj_handle_t retained) noexcept { this->handle = retained; }

  Reference& operator=(const Reference& copy) noexcept {
    if (this->handle != NULL_OBJECT_HANDLE) this->release();
    this->handle = copy.handle;
    this->retain();
    return *this;
  }
  Reference& operator=(Class non_retained) noexcept {
    if (this->handle != NULL_OBJECT_HANDLE) this->release();
    this->handle = non_retained.handle;
    this->retain();
    return *this;
  }
  Reference& operator=(Reference&& move) noexcept {
    if (this->handle != NULL_OBJECT_HANDLE) this->release();
    this->handle = move.handle;
    move.handle = NULL_OBJECT_HANDLE;
    return *this;
  }
  Reference& operator=(std::nullptr_t) noexcept {
    if (this->handle != NULL_OBJECT_HANDLE) this->release();
    this->handle = NULL_OBJECT_HANDLE;
    return *this;
  }

  ~Reference() {
    if (this->handle == NULL_OBJECT_HANDLE) return;
    this->release();
    this->handle = NULL_OBJECT_HANDLE;
  }
};

class Event : public Object {};
class SharedEvent : public Event {};
class CounterSampleBuffer : public Object {};
class Texture : public Object {};
class Buffer : public Object {};
class SamplerState : public Object {};
class DepthStencilState : public Object {};
class Heap : public Object {};
class RenderPipelineState : public Object {};
class MetalDrawable : public Object {};
class MetalLayer : public Object {};
class CommandBuffer : public Object {};
class ResidencySet : public Object {};
class Function : public Object {};
class Library : public Object {};
class BinaryArchive : public Object {};
class Device : public Object {};

inline Reference<Device> CopyDefaultDevice() noexcept {
  return Reference<Device>(dxmt9CopyDefaultMetalDevice());
}

inline MacdrvMetalDevice CreateMacdrvMetalDevice() noexcept {
  return {::MacdrvMetalDevice_create()};
}

inline MacdrvMetalView CreateMetalViewFromHWND(intptr_t hwnd, MacdrvMetalDevice device,
                                               MetalLayer& layer) noexcept {
  return {::CreateMetalViewFromHWND(hwnd, device.handle, &layer.handle)};
}

}  // namespace WMT
