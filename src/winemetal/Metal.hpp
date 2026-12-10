#pragma once

#include "./winemetal.h"
#include <cstddef>
#include <string>
#include <cstring>
#include <vector>

namespace WMT {

class MacdrvMetalDevice {
public:
  obj_handle_t handle;

  MacdrvMetalDevice() {
    handle = NULL_OBJECT_HANDLE;
  }

  MacdrvMetalDevice(obj_handle_t h) {
    handle = h;
  }

  void
  release() {
    MacdrvMetalDevice_release(handle);
  }

  operator bool() const {
    return handle != 0;
  }

  operator obj_handle_t() const {
    return handle;
  }
};

class MacdrvMetalView {
public:
  obj_handle_t handle;

  MacdrvMetalView() {
    handle = NULL_OBJECT_HANDLE;
  }

  MacdrvMetalView(obj_handle_t h) {
    handle = h;
  }

  void
  release() {
    ReleaseMetalView(handle);
  }

  operator bool() const {
    return handle != 0;
  }

  operator obj_handle_t() const {
    return handle;
  }
};

class Object {
public:
  obj_handle_t handle;

  Object() {
    handle = NULL_OBJECT_HANDLE;
  }

  Object(obj_handle_t h) {
    handle = h;
  }

  void
  retain() {
    NSObject_retain(handle);
  }

  void
  release() {
    NSObject_release(handle);
  }

  bool
  operator==(std::nullptr_t) const {
    return handle == 0;
  }
  bool
  operator!=(std::nullptr_t) const {
    return handle != 0;
  }
  bool
  operator==(Object obj) const {
    return handle == obj.handle;
  }
  bool
  operator!=(Object obj) const {
    return handle != obj.handle;
  }

  operator bool() const {
    return handle != 0;
  }

  operator obj_handle_t() const {
    return handle;
  }
};

template <typename Class> class Reference : public Class {
public:
  Reference() {
    this->handle = NULL_OBJECT_HANDLE;
  }
  Reference(const Reference &copy) {
    this->handle = copy.handle;
    this->retain();
  }
  Reference(Reference &&move) {
    this->handle = move.handle;
    move.handle = NULL_OBJECT_HANDLE;
  }
  Reference(Class non_retained) {
    this->handle = non_retained.handle;
    this->retain();
  }
  Reference(obj_handle_t retained) {
    this->handle = retained;
  }

  Reference &
  operator=(const Reference &copy) {
    if (this->handle != NULL_OBJECT_HANDLE)
      this->release();
    this->handle = copy.handle;
    this->retain();
    return *this;
  }
  Reference &
  operator=(Class non_retained) {
    if (this->handle != NULL_OBJECT_HANDLE)
      this->release();
    this->handle = non_retained.handle;
    this->retain();
    return *this;
  }
  Reference &
  operator=(Reference &&move) {
    if (this->handle != NULL_OBJECT_HANDLE)
      this->release();
    this->handle = move.handle;
    move.handle = NULL_OBJECT_HANDLE;
    return *this;
  }
  Reference &
  operator=(std::nullptr_t) {
    if (this->handle != NULL_OBJECT_HANDLE)
      this->release();
    this->handle = NULL_OBJECT_HANDLE;
    return *this;
  }

  ~Reference() {
    if (this->handle == NULL_OBJECT_HANDLE)
      return;
    this->release();
    this->handle = NULL_OBJECT_HANDLE;
  }
};

template <typename Class> class Array : public Object {
public:
  uint64_t
  count() const {
    return NSArray_count(handle);
  }

  Class
  object(uint64_t index) const {
    return Class{NSArray_object(handle, index)};
  }
};

class Event : public Object {
public:
};

class SharedEvent : public Event {
public:
};

class CounterSampleBuffer : public Object {
public:
};

class Resource : public Object {
public:
};

class Texture : public Resource {
public:
};

class Buffer : public Resource {
public:
};

class SamplerState : public Object {
public:
};

class DepthStencilState : public Object {
public:
};

class Heap : public Object {
public:
};

class CommandEncoder : public Object {
public:
};

class RenderPipelineState : public Object {
public:
};

class RenderCommandEncoder : public CommandEncoder {
public:
};

class MetalDrawable : public Object {
public:
};

class MetalLayer : public Object {
public:
};

class CommandBuffer : public Object {
public:
};

class ResidencySet : public Object {
public:
};

class CommandQueue : public Object {
public:
};

class Function : public Object {};

class Library : public Object {
public:
};

class BinaryArchive : public Object {
public:
};

class Device : public Object {
public:
};

inline Reference<Array<Device>>
CopyAllDevices() {
  return Reference<Array<Device>>(WMTCopyAllDevices());
}

inline MacdrvMetalDevice
CreateMacdrvMetalDevice() {
  return {::MacdrvMetalDevice_create()};
}

inline MacdrvMetalView
CreateMetalViewFromHWND(intptr_t hwnd, MacdrvMetalDevice device, MetalLayer &layer) {
  return {::CreateMetalViewFromHWND(hwnd, device.handle, &layer.handle)};
}

inline void
ReleaseMetalView(MacdrvMetalView view) {
  return ::ReleaseMetalView(view.handle);
}

} // namespace WMT
