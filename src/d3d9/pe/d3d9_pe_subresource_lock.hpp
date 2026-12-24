#pragma once

#include "dxmt9/generated/dxmt9_api_constants.generated.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace dxmt9::d3d9::pe {

struct PeUmaTexLockSlot {
  void* ringPtr = nullptr;
  std::uint32_t ringOffset = 0u;
  std::uint32_t byteSize = 0u;
  std::uint32_t rowPitch = 0u;
  std::uint32_t width = 0u;
  std::uint32_t height = 0u;
  bool needsX8AlphaFill = false;
};

struct PeSubresourceLockSlot {
  bool locked = false;
  bool umaLocked = false;
  bool written = false;
  bool dcActive = false;
  std::uint32_t lockFlags = 0u;
  void* lockBits = nullptr;
  PeUmaTexLockSlot umaSlot{};

  // Gothic 3 initializes managed mip levels through full READONLY locks.
  // Correct the intent before choosing UMA or the WoW64 shadow path. Keep
  // subsequent reads read-only.
  [[nodiscard]] std::uint32_t initialLockFlags(std::uint32_t flags, std::uint32_t pool,
                                               bool fullLevel,
                                               bool writableInitialLock) const noexcept {
    if (writableInitialLock && !written && fullLevel && pool == api_constants::kD3DPOOL_MANAGED &&
        flags == api_constants::kD3DLOCK_READONLY) {
      return 0u;
    }
    return flags;
  }
};

struct PeTextureUmaSyncState {
  std::uint64_t lastUmaUploadSeq = 0u;
  bool hasPendingUmaUpload = false;
};

// Shared PE-side lock/written/DC state per texture subresource so container
// LockRect/UnlockRect and GetSurfaceLevel/GetCubeMapSurface wrappers observe
// one authoritative state without desynchronizing (A2, A5).
template <std::size_t N>
struct PeSubresourceLockTable {
  std::array<PeSubresourceLockSlot, N> slots{};
  PeTextureUmaSyncState umaSync{};

  [[nodiscard]] PeSubresourceLockSlot* slot(std::uint32_t idx) noexcept {
    return idx < N ? &slots[idx] : nullptr;
  }

  [[nodiscard]] const PeSubresourceLockSlot* slot(std::uint32_t idx) const noexcept {
    return idx < N ? &slots[idx] : nullptr;
  }

  void markWritten(std::uint32_t idx) noexcept {
    if (idx < N) {
      slots[idx].written = true;
    }
  }

  void markAllWritten() noexcept {
    for (auto& s : slots) {
      s.written = true;
    }
  }

  [[nodiscard]] bool allowFreshOrDiscardUma(std::uint32_t idx, bool isDiscard) const noexcept {
    return isDiscard || (idx < N && !slots[idx].written);
  }

  template <typename AbortFn>
  void abortActiveUmaLocks(AbortFn&& abortFn) noexcept {
    for (auto& s : slots) {
      if (s.umaLocked) {
        s.umaLocked = false;
        s.locked = false;
        abortFn();
      }
    }
  }
};

struct GdiSurfaceDibLayout {
  std::uint16_t bitCount = 0u;
  std::uint32_t compression = 0u;  // 0 = BI_RGB, 3 = BI_BITFIELDS
  std::uint32_t masks[3]{};
  std::uint32_t bytesPerPixel = 0u;
  std::uint32_t rowCopyBytes = 0u;
  std::uint32_t dibPitch = 0u;
};

// Maps D3D9 uncompressed RGB surface formats to top-down GDI DIB section
// descriptors for IDirect3DSurface9::GetDC/ReleaseDC backing copies (A4).
[[nodiscard]] inline std::optional<GdiSurfaceDibLayout> describeGdiSurfaceDibLayout(
    std::uint32_t d3dFormat, std::uint32_t width, std::uint32_t height) noexcept {
  if (width == 0u || height == 0u || width > 65535u || height > 65535u) {
    return std::nullopt;
  }
  constexpr std::uint32_t kBiRgb = 0u;
  constexpr std::uint32_t kBiBitfields = 3u;
  GdiSurfaceDibLayout layout{};
  switch (d3dFormat) {
    case 20u:  // D3DFMT_R8G8B8
      layout.bitCount = 24u;
      layout.compression = kBiRgb;
      layout.bytesPerPixel = 3u;
      break;
    case 21u:  // D3DFMT_A8R8G8B8
    case 22u:  // D3DFMT_X8R8G8B8
      layout.bitCount = 32u;
      layout.compression = kBiRgb;
      layout.bytesPerPixel = 4u;
      break;
    case 23u:  // D3DFMT_R5G6B5
      layout.bitCount = 16u;
      layout.compression = kBiBitfields;
      layout.masks[0] = 0xF800u;
      layout.masks[1] = 0x07E0u;
      layout.masks[2] = 0x001Fu;
      layout.bytesPerPixel = 2u;
      break;
    case 24u:  // D3DFMT_X1R5G5B5
    case 25u:  // D3DFMT_A1R5G5B5
      layout.bitCount = 16u;
      layout.compression = kBiRgb;
      layout.bytesPerPixel = 2u;
      break;
    default:
      return std::nullopt;
  }
  layout.rowCopyBytes = width * layout.bytesPerPixel;
  layout.dibPitch = (layout.rowCopyBytes + 3u) & ~3u;
  return layout;
}

}  // namespace dxmt9::d3d9::pe
