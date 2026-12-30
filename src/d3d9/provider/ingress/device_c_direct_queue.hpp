#pragma once

#include "provider/wire/device_c_common.hpp"

#include <limits>

namespace dxmt9::d3d9 {

struct DirectQueueFailure {
  operator std::int32_t() const noexcept { return core::D3DERR_DEVICELOST; }
  operator std::uint32_t() const noexcept { return 0u; }
  template <typename T>
  operator T*() const noexcept {
    return nullptr;
  }
};

bool drainDirectQueue(D9CDevice* device);
bool flushDirtyManagedBufferPatches(
    D9CDevice* device, bool waitIfFull = true, std::size_t* outFlushedCount = nullptr,
    bool* outQueueFull = nullptr,
    std::uint64_t maxAfterProducerSeq = std::numeric_limits<std::uint64_t>::max()) noexcept;
bool flushManagedBufferDirtyPatches(D9CBuffer* buffer) noexcept;
bool flushDrawTimeUploadBuffers(D9CDevice* device) noexcept;
bool directQueueTerminal(D9CDevice* device) noexcept;

inline D9CDevice* directQueueOwner(D9CDevice* d) {
  return d;
}
inline D9CDevice* directQueueOwner(D9CSwapChain* s) {
  return s ? s->owner : nullptr;
}
template <typename T>
D9CDevice* directQueueOwner(T* object) {
  return object ? object->device : nullptr;
}
template <typename T>
bool drainDirectQueue(T* object, const char* = nullptr) {
  return drainDirectQueue(directQueueOwner(object));
}
template <typename T>
bool directQueueTerminal(T* object) noexcept {
  return directQueueTerminal(directQueueOwner(object));
}

bool drainDirectQueueForBufferLock(D9CBuffer* buffer, std::uint32_t lockFlags);
bool drainDirectQueueForBufferUnlock(D9CBuffer* buffer);
bool drainDirectQueueForTextureLock(D9CTexture* texture, std::uint32_t lockFlags);
bool drainDirectQueueForTextureUnlock(D9CTexture* texture, std::uint32_t level = ~0u);
bool drainDirectQueueForSurfaceLock(D9CSurface* surface, std::uint32_t lockFlags);
bool drainDirectQueueForSurfaceUnlock(D9CSurface* surface);
std::int32_t pollDirectWireQueryData(D9CQuery* query, void* data, std::uint32_t size,
                                     std::uint32_t flags);
std::int32_t pollDirectWireQueryDataWithHint(D9CQuery* query, void* data, std::uint32_t size,
                                             std::uint32_t flags, std::uint64_t* outWaitTarget,
                                             std::uint32_t* outWaitKind, std::uint32_t* outEpoch);

}  // namespace dxmt9::d3d9
