#pragma once

#include "dxmt9_objc_handle.hpp"

#include <cstddef>

namespace dxmt9::metal4 {

/// Active Metal 4 recording borrowed from `Metal4Context` between `beginCommandBuffer`
/// and `commitCommandBuffer` / `abortCommandBuffer`. All ObjC pointers remain
/// owned by `Metal4Context`.
struct Metal4ActiveRecording {
  void* commandBuffer = nullptr;  // id<MTL4CommandBuffer>
  std::size_t allocatorSlot = 0;
  void* vsTable = nullptr;     // id<MTL4ArgumentTable>
  void* fsTable = nullptr;     // id<MTL4ArgumentTable>
  void* auxFsTable = nullptr;  // dedicated id<MTL4ArgumentTable> for clear/blit/present
  bool ended = false;

  bool valid() const noexcept { return commandBuffer != nullptr; }
};

class Metal4LayerResidencyTarget {
public:
  virtual ~Metal4LayerResidencyTarget() = default;
  virtual void* queueHandle() const noexcept = 0;
  virtual void ensureLayerResidencyAttached(obj_handle_t caMetalLayer) noexcept = 0;
  virtual void addResidentAllocation(obj_handle_t allocation) noexcept = 0;
  virtual void removeResidentAllocation(obj_handle_t allocation) noexcept = 0;
  virtual void waitUntilGpuIdle() noexcept = 0;
};

}  // namespace dxmt9::metal4
