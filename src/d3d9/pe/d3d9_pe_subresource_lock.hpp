#pragma once

// @formal-binding: domain=resources lean=Dxmt9Semantics.SubresourceLockFsmSemantics

#include "dxmt9/generated/dxmt9_api_constants.generated.hpp"
#include "wire/generated/d3d9_lock_flags_tables.generated.hpp"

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
  d3d9::generated::SubresourceLockTag state = d3d9::generated::SubresourceLockTag::Idle;
  d3d9::generated::SubresourceLockTag stateBeforeDc = d3d9::generated::SubresourceLockTag::Idle;
  bool written = false;
  std::uint32_t lockFlags = 0u;
  void* lockBits = nullptr;
  PeUmaTexLockSlot umaSlot{};

  [[nodiscard]] bool isLocked() const noexcept {
    return state == d3d9::generated::SubresourceLockTag::BridgeLocked ||
           state == d3d9::generated::SubresourceLockTag::UmaLocked ||
           state == d3d9::generated::SubresourceLockTag::UserMemoryLocked;
  }

  [[nodiscard]] bool isUmaLocked() const noexcept {
    return state == d3d9::generated::SubresourceLockTag::UmaLocked;
  }

  [[nodiscard]] bool isDcActive() const noexcept {
    return state == d3d9::generated::SubresourceLockTag::DcActive;
  }

  [[nodiscard]] bool isBusy() const noexcept {
    return state != d3d9::generated::SubresourceLockTag::Idle;
  }

  void transitionToIdle() noexcept {
    state = d3d9::generated::SubresourceLockTag::Idle;
    stateBeforeDc = d3d9::generated::SubresourceLockTag::Idle;
    lockFlags = 0u;
    lockBits = nullptr;
  }

  void transitionTo(d3d9::generated::SubresourceLockTag next) noexcept {
    if (next == d3d9::generated::SubresourceLockTag::Idle) {
      transitionToIdle();
      return;
    }
    state = next;
  }

  void transitionTo(d3d9::generated::SubresourceLockTag next, std::uint32_t flags,
                    void* bits) noexcept {
    state = next;
    stateBeforeDc = d3d9::generated::SubresourceLockTag::Idle;
    lockFlags = flags;
    lockBits = bits;
  }

  void enterDc() noexcept {
    if (state != d3d9::generated::SubresourceLockTag::DcActive) {
      stateBeforeDc = state;
      state = d3d9::generated::SubresourceLockTag::DcActive;
    }
  }

  void leaveDc() noexcept {
    if (state == d3d9::generated::SubresourceLockTag::DcActive) {
      state = stateBeforeDc;
      stateBeforeDc = d3d9::generated::SubresourceLockTag::Idle;
    }
  }

  // Gothic 3 initializes managed mip levels through full READONLY locks.
  // Correct the intent before choosing UMA or the WoW64 shadow path. Keep
  // subsequent reads read-only.
  [[nodiscard]] std::uint32_t initialLockFlags(
      std::uint32_t flags, std::uint32_t pool, bool fullLevel, bool writableInitialLock,
      d3d9::generated::PeSubresourceKind kind =
          d3d9::generated::PeSubresourceKind::Texture2D) const noexcept {
    return d3d9::generated::applyInitialManagedLockRule(kind, /*haveDesc=*/true, written, fullLevel,
                                                        pool, flags, writableInitialLock);
  }
};

struct PeTextureUmaSyncState {
  std::uint64_t lastUmaUploadSeq = 0u;
  bool hasPendingUmaUpload = false;
};

struct PeSubresourceLockParams {
  d3d9::generated::PeSubresourceKind kind = d3d9::generated::PeSubresourceKind::Texture2D;
  bool hasUserMemory = false;
  bool hasWireObject = false;
  bool haveDesc = false;
  bool isRtOrDs = false;
  std::uint32_t pool = 0u;
  std::uint32_t usage = 0u;
  bool isFullExtent = false;
  std::uint32_t sanitizedFlags = 0u;
  bool sanitizeOk = true;
  bool defaultPoolAllowed = true;
  bool allowUmaFastPath = false;
  bool writableInitialManagedLock = false;
  bool umaUploadCompleted = false;
  void* userMemoryPtr = nullptr;
  std::int32_t userMemoryPitch = 0;
};

struct PeSubresourceUnlockParams {
  d3d9::generated::PeSubresourceKind kind = d3d9::generated::PeSubresourceKind::Texture2D;
  bool hasUserMemory = false;
  bool isLevel0 = false;
  std::uint32_t pool = 0u;
  bool useSurfaceHazardFlush = false;
};

template <typename TryUmaFn, typename FlushFn, typename BridgeLockFn>
[[nodiscard]] inline std::int32_t executePeSubresourceLock(PeSubresourceLockSlot& slot,
                                                           PeTextureUmaSyncState& umaSync,
                                                           const PeSubresourceLockParams& params,
                                                           std::int32_t& outPitch, void*& outBits,
                                                           TryUmaFn&& tryUmaFn, FlushFn&& flushFn,
                                                           BridgeLockFn&& bridgeLockFn) noexcept {
  constexpr std::int32_t kD3dOk = 0;
  constexpr std::int32_t kD3dErrInvalidCall = static_cast<std::int32_t>(0x8876086Cu);

  auto plan = d3d9::generated::planPeSubresourceLock(
      params.kind, slot.state, params.hasUserMemory, params.hasWireObject, params.haveDesc,
      params.isRtOrDs, params.pool, params.usage, params.isFullExtent, params.sanitizedFlags,
      params.sanitizeOk, params.defaultPoolAllowed, slot.written, params.allowUmaFastPath,
      params.writableInitialManagedLock, umaSync.hasPendingUmaUpload, params.umaUploadCompleted);
  if (plan.rejectInvalidCall) {
    return kD3dErrInvalidCall;
  }
  switch (plan.route) {
    case d3d9::generated::PeSubresourceLockRoute::UserMemory:
      slot.transitionTo(d3d9::generated::SubresourceLockTag::UserMemoryLocked, plan.effectiveFlags,
                        params.userMemoryPtr);
      outPitch = params.userMemoryPitch;
      outBits = params.userMemoryPtr;
      return kD3dOk;
    case d3d9::generated::PeSubresourceLockRoute::TryUmaFastPath: {
      std::int32_t umaPitch = 0;
      void* umaBits = nullptr;
      PeUmaTexLockSlot umaSlot{};
      if (tryUmaFn(plan.effectiveFlags, umaPitch, umaBits, umaSlot)) {
        slot.umaSlot = umaSlot;
        slot.transitionTo(d3d9::generated::SubresourceLockTag::UmaLocked, plan.effectiveFlags,
                          umaBits);
        outPitch = umaPitch;
        outBits = umaBits;
        return kD3dOk;
      }
      // Fall back to the bridge path using the same Lean-computed flush policy.
      plan = d3d9::generated::planPeSubresourceLock(
          params.kind, slot.state, params.hasUserMemory, params.hasWireObject, params.haveDesc,
          params.isRtOrDs, params.pool, params.usage, params.isFullExtent, params.sanitizedFlags,
          params.sanitizeOk, params.defaultPoolAllowed, slot.written,
          /*allowUmaFastPath=*/false, params.writableInitialManagedLock,
          umaSync.hasPendingUmaUpload, params.umaUploadCompleted);
      if (plan.rejectInvalidCall || plan.route != d3d9::generated::PeSubresourceLockRoute::Bridge) {
        return kD3dErrInvalidCall;
      }
      break;
    }
    case d3d9::generated::PeSubresourceLockRoute::Bridge:
      break;
    case d3d9::generated::PeSubresourceLockRoute::Reject:
      return kD3dErrInvalidCall;
  }
  if (plan.clearPendingUmaSync && !params.umaUploadCompleted) {
    const std::int32_t flushHr = static_cast<std::int32_t>(flushFn(plan.bridgeFlush));
    if (flushHr < 0) return flushHr;
    umaSync.hasPendingUmaUpload = false;
    umaSync.lastUmaUploadSeq = 0u;
  } else {
    if (plan.clearPendingUmaSync) {
      umaSync.hasPendingUmaUpload = false;
      umaSync.lastUmaUploadSeq = 0u;
    }
    const std::int32_t flushHr = static_cast<std::int32_t>(flushFn(plan.bridgeFlush));
    if (flushHr < 0) return flushHr;
  }
  std::int32_t bridgePitch = 0;
  void* bridgeBits = nullptr;
  const std::int32_t hr =
      static_cast<std::int32_t>(bridgeLockFn(plan.effectiveFlags, bridgePitch, bridgeBits));
  if (hr >= 0) {
    slot.transitionTo(d3d9::generated::SubresourceLockTag::BridgeLocked, plan.effectiveFlags,
                      bridgeBits);
    if ((plan.effectiveFlags & api_constants::kD3DLOCK_READONLY) == 0u) {
      slot.written = true;
    }
    outPitch = bridgePitch;
    outBits = bridgeBits;
  }
  return hr;
}

template <typename UmaCommitFn, typename CurrentSeqFn, typename FlushFn, typename BridgeUnlockFn,
          typename AutogenDirtyFn>
[[nodiscard]] inline std::int32_t executePeSubresourceUnlock(
    PeSubresourceLockSlot& slot, PeTextureUmaSyncState& umaSync,
    const PeSubresourceUnlockParams& params, UmaCommitFn&& umaCommitFn, CurrentSeqFn&& currentSeqFn,
    FlushFn&& flushFn, BridgeUnlockFn&& bridgeUnlockFn, AutogenDirtyFn&& autogenDirtyFn) noexcept {
  constexpr std::int32_t kD3dOk = 0;
  constexpr std::int32_t kD3dErrInvalidCall = static_cast<std::int32_t>(0x8876086Cu);

  const auto plan = d3d9::generated::planPeSubresourceUnlock(
      params.kind, slot.state, params.hasUserMemory, params.isLevel0, slot.lockFlags, params.pool,
      params.useSurfaceHazardFlush);
  switch (plan.route) {
    case d3d9::generated::PeSubresourceUnlockRoute::RejectInvalidCall:
      return kD3dErrInvalidCall;
    case d3d9::generated::PeSubresourceUnlockRoute::NoopOk:
      return kD3dOk;
    case d3d9::generated::PeSubresourceUnlockRoute::UserMemory:
      slot.transitionToIdle();
      if (plan.markAutogenDirty) autogenDirtyFn();
      return kD3dOk;
    case d3d9::generated::PeSubresourceUnlockRoute::UmaCommit: {
      slot.written = true;
      const std::int32_t hr = static_cast<std::int32_t>(umaCommitFn(slot.umaSlot));
      if (hr >= 0) {
        umaSync.hasPendingUmaUpload = true;
        umaSync.lastUmaUploadSeq = currentSeqFn();
        slot.transitionToIdle();
        if (plan.markAutogenDirty) autogenDirtyFn();
      } else {
        slot.transitionTo(plan.nextStateOnFailure);
      }
      return hr;
    }
    case d3d9::generated::PeSubresourceUnlockRoute::Bridge: {
      const std::int32_t flushHr = static_cast<std::int32_t>(flushFn(plan.bridgeFlush));
      if (flushHr < 0) return flushHr;
      std::int32_t hr = static_cast<std::int32_t>(bridgeUnlockFn());
      if (hr == kD3dErrInvalidCall && plan.acceptRedundantBridgeInvalidCallAsOk) {
        hr = kD3dOk;
      }
      if (hr >= 0) {
        slot.transitionToIdle();
        if (plan.markAutogenDirty) autogenDirtyFn();
      } else {
        slot.transitionTo(plan.nextStateOnFailure);
      }
      return hr;
    }
  }
  return kD3dErrInvalidCall;
}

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
      if (s.isUmaLocked()) {
        s.transitionToIdle();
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
