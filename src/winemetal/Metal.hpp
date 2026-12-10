#pragma once

#include "./winemetal.h"
#include <cstddef>
#include <string>
#include <cstring>
#include <vector>

namespace WMT {

class String;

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

class String : public Object {
public:
};

class Error : public Object {
public:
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

class BlitCommandEncoder : public CommandEncoder {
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

inline void
InitializeRenderPassInfo(WMTRenderPassInfo &info) {
  std::memset(&info, 0, sizeof(WMTRenderPassInfo));
  for (unsigned i = 0; i < 8; i++) {
    info.colors[i].store_action = WMTStoreActionStore;
    info.colors[i].clear_color.a = 1.0f;
  }
  info.stencil.load_action = WMTLoadActionClear;
  info.depth.load_action = WMTLoadActionClear;
  info.depth.clear_depth = 1.0f;
};

inline void
InitializeRenderPipelineInfo(WMTRenderPipelineInfo &info) {
  for (unsigned i = 0; i < 8; i++) {
    info.colors[i].pixel_format = WMTPixelFormatInvalid;
    info.colors[i].write_mask = WMTColorWriteMaskAll;
    info.colors[i].blending_enabled = false;
    info.colors[i].alpha_blend_operation = WMTBlendOperationAdd;
    info.colors[i].rgb_blend_operation = WMTBlendOperationAdd;
    info.colors[i].dst_alpha_blend_factor = WMTBlendFactorZero;
    info.colors[i].dst_rgb_blend_factor = WMTBlendFactorZero;
    info.colors[i].src_alpha_blend_factor = WMTBlendFactorOne;
    info.colors[i].src_rgb_blend_factor = WMTBlendFactorOne;
  }
  info.alpha_to_coverage_enabled = false;
  info.rasterization_enabled = true;
  info.raster_sample_count = 1;
  info.depth_pixel_format = WMTPixelFormatInvalid;
  info.stencil_pixel_format = WMTPixelFormatInvalid;
  info.logic_operation_enabled = false;
  info.logic_operation = WMTLogicOperationClear;

  info.input_primitive_topology = WMTPrimitiveTopologyClassUnspecified;
  info.max_tessellation_factor = 16.0f;
  info.tessellation_factor_step = WMTTessellationFactorStepFunctionConstant;
  info.tessellation_partition_mode = WMTTessellationPartitionModePow2;
  info.tessellation_output_winding_order = WMTWindingClockwise;

  info.vertex_function = NULL_OBJECT_HANDLE;
  info.fragment_function = NULL_OBJECT_HANDLE;
  info.immutable_vertex_buffers = 0;
  info.immutable_fragment_buffers = 0;
  info.binary_archive_for_serialization = NULL_OBJECT_HANDLE;
  info.binary_archives_for_lookup.set(nullptr);
  info.num_binary_archives_for_lookup = 0;
  info.fail_on_binary_archive_miss = false;
}

} // namespace WMT
