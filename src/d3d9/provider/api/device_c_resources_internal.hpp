#pragma once

// Internal helpers and shared-handle registries shared across
// src/d3d9/provider/device_c_resources*.cpp.

#include "provider/ingress/device_c_provider.hpp"
#include "wire/d3d9_lock_flags.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace dxmt9::d3d9::devicec::resources_detail {

inline constexpr uint32_t kD3DLockDiscard = dxmt9::d3d9::kD3DLockDiscard;
inline constexpr uint32_t kD3DLockNoOverwrite = dxmt9::d3d9::kD3DLockNoOverwrite;
inline constexpr uint32_t kD3DLockReadOnly = dxmt9::d3d9::kD3DLockReadOnly;
inline constexpr uint32_t kD3DUsageAutoGenMipmap = 0x00000400u;
inline constexpr uint32_t kD3DFmtA8R8G8B8 = 21u;
inline constexpr uint32_t kD3DFmtA8P8 = 40u;
inline constexpr uint32_t kD3DFmtP8 = 41u;

struct SharedTextureSignature {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t depth = 0;
  uint32_t levels = 0;
  uint32_t usage = 0;
  uint32_t format = 0;
  uint32_t pool = 0;
  uint32_t type = 0;
  bool operator==(const SharedTextureSignature&) const = default;
};

struct SharedBufferSignature {
  uint32_t length = 0;
  uint32_t usage = 0;
  uint32_t formatOrFvf = 0;
  uint32_t pool = 0;
  uint32_t type = 0;
  bool operator==(const SharedBufferSignature&) const = default;
};

struct SharedSurfaceSignature {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t format = 0;
  uint32_t multiSampleType = 0;
  uint32_t multiSampleQuality = 0;
  uint32_t flags = 0;
  uint32_t pool = 0;
  uint32_t type = 0;
  bool operator==(const SharedSurfaceSignature&) const = default;
};

struct SharedTextureEntry {
  SharedTextureSignature signature;
  std::shared_ptr<dxmt9::core::Texture> resource;
};

struct SharedBufferEntry {
  SharedBufferSignature signature;
  std::shared_ptr<dxmt9::core::Buffer> resource;
};

struct SharedSurfaceEntry {
  SharedSurfaceSignature signature;
  std::shared_ptr<dxmt9::core::Surface> resource;
};

inline uint32_t mipDimension(uint32_t base, uint32_t level) noexcept {
  return std::max(1u, base >> std::min(level, 31u));
}

void clearShadowLockState(ShadowLock& lock) noexcept;
uint32_t lockFlagsToCore(uint32_t flags);

std::mutex& sharedResourceMutex();
std::unordered_map<uint64_t, SharedTextureEntry>& sharedTextures();
std::unordered_map<uint64_t, SharedBufferEntry>& sharedBuffers();
std::unordered_map<uint64_t, SharedSurfaceEntry>& sharedSurfaces();
bool isDxmtSharedHandle(uint64_t handle);
bool isDxmtIoSurfaceSharedHandle(uint64_t handle);
uint64_t encodeIoSurfaceSharedHandle(uint32_t ioSurfaceId);
uint32_t decodeIoSurfaceSharedHandle(uint64_t handle);
uint64_t allocateSharedHandleLocked();

bool isPalettizedD3DFormat(uint32_t format);
uint32_t palettizedTexelBytes(uint32_t format);
void initPalettizedTexture(D9CTexture* texture, uint32_t d3dFormat);
void expandP8SubresourceToBackend(D9CTexture* texture, uint32_t subresource);

}  // namespace dxmt9::d3d9::devicec::resources_detail
