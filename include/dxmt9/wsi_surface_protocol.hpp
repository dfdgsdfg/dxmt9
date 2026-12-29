#pragma once

#include "winemetal/winemac_surface_escape.h"
#include "generated/d3d9_present_params_tables.generated.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

namespace dxmt9::wsi {

enum class SurfaceProtocol : std::uint32_t {
  Unsupported = 0u,
  ExtEscapeV1 = 1u,
  LegacyMacdrvSymbols = 2u,
  Headless = 3u,
  OwnedLayer = 4u,
};
static_assert(static_cast<std::uint32_t>(SurfaceProtocol::Unsupported) == 0u &&
                  static_cast<std::uint32_t>(SurfaceProtocol::ExtEscapeV1) == 1u &&
                  static_cast<std::uint32_t>(SurfaceProtocol::LegacyMacdrvSymbols) == 2u &&
                  static_cast<std::uint32_t>(SurfaceProtocol::Headless) == 3u &&
                  static_cast<std::uint32_t>(SurfaceProtocol::OwnedLayer) == 4u,
              "SurfaceProtocol ordinals must match WsiLifecycleSemantics.lean");

// Pure classifier for explicit headless targets (NULL HWND, the Win32
// desktop window, or a HWND_MESSAGE message-only window which has no visible
// host presentation surface). Normal application HWNDs are never headless
// targets and remain subject to R-CORE-WSI-1.1 fail-closed protocol checks.
constexpr bool isHeadlessWindowTarget(std::uint64_t hwnd, std::uint64_t desktopHwnd,
                                      bool messageOnlyWindow = false) noexcept {
  return hwnd == 0u || (desktopHwnd != 0u && hwnd == desktopHwnd) || messageOnlyWindow;
}

struct SurfaceBindingState {
  SurfaceProtocol protocol = SurfaceProtocol::Unsupported;
  std::uint64_t hwnd = 0u;
  std::uint64_t surfaceToken = 0u;
  std::uint64_t layerToken = 0u;
  bool unixAdopted = false;
  bool releaseAttempted = false;
};

inline constexpr std::string_view kLegacyProtocolPrefix = "legacy-macdrv-symbols:";
inline constexpr std::string_view kOwnedLayerProtocolPrefix = "winehq-owned-layer:";

constexpr bool isLegacyProtocolDeclaration(std::string_view value,
                                           std::string_view runtimeId) noexcept {
  return !runtimeId.empty() && value.size() == kLegacyProtocolPrefix.size() + runtimeId.size() &&
         value.starts_with(kLegacyProtocolPrefix) &&
         value.substr(kLegacyProtocolPrefix.size()) == runtimeId;
}

constexpr bool isOwnedLayerProtocolDeclaration(std::string_view value,
                                               std::string_view runtimeId) noexcept {
  return !runtimeId.empty() &&
         value.size() == kOwnedLayerProtocolPrefix.size() + runtimeId.size() &&
         value.starts_with(kOwnedLayerProtocolPrefix) &&
         value.substr(kOwnedLayerProtocolPrefix.size()) == runtimeId;
}

constexpr SurfaceProtocol selectSurfaceProtocol(bool escapeQuerySupported, bool legacyQualified,
                                                bool ownedLayerQualified = false) noexcept {
  return static_cast<SurfaceProtocol>(d3d9::generated::selectCurrentSurfaceProtocolOrd(
      escapeQuerySupported, legacyQualified, ownedLayerQualified));
}

// `cbOutput` is the size passed into ExtEscape, not a returned byte count.
// Callers value-initialize `response` before the call so a positive result
// must also have replaced both zero fields with valid tokens.
constexpr bool validGetSurfaceEscapeCall(int escapeResult, std::size_t cbOutput,
                                         const macdrv_escape_surface& response) noexcept {
  return escapeResult > 0 && cbOutput == sizeof(macdrv_escape_surface) && response.surface != 0u &&
         response.layer != 0u;
}

enum class QuiescenceDisposition : std::uint8_t {
  Complete,
  ActiveArena,
  AlreadyActive,
  QueueStopped,
};

struct LegacyHostViewClaimRelease {
  std::size_t remainingClaims = 0u;
  bool releaseHostView = false;
  bool valid = false;
};

// Wine's legacy macdrv helper returns the already-installed WineMetalView
// without retaining it when the same client Cocoa view is rebound.  Treat the
// returned pointer as one physical host view with dxmt9-local logical claims;
// only the final claim may call macdrv_view_release_metal_view().
constexpr LegacyHostViewClaimRelease releaseLegacyHostViewClaim(
    std::size_t currentClaims) noexcept {
  if (currentClaims == 0u) {
    return {};
  }
  return {
      .remainingClaims = currentClaims - 1u,
      .releaseHostView = currentClaims == 1u,
      .valid = true,
  };
}

inline constexpr std::uint32_t kFinalWsiTeardownAttemptLimit = 8u;

constexpr bool mayRetryFinalWsiTeardown(std::uint32_t completedAttempts) noexcept {
  return completedAttempts < kFinalWsiTeardownAttemptLimit;
}

constexpr bool quiescenceComplete(QuiescenceDisposition value) noexcept {
  return value == QuiescenceDisposition::Complete;
}

constexpr bool presenterReplacementMayCommit(bool candidateValid, bool candidateRegistered,
                                             QuiescenceDisposition quiescence) noexcept {
  return candidateValid && candidateRegistered && quiescenceComplete(quiescence);
}

constexpr bool validAdoptionCandidate(const SurfaceBindingState& binding) noexcept {
  return d3d9::generated::validWsiAdoptionCandidate(static_cast<std::uint32_t>(binding.protocol),
                                                    binding.hwnd, binding.surfaceToken,
                                                    binding.layerToken, binding.releaseAttempted);
}

constexpr bool validPresenterRestoreBinding(SurfaceProtocol protocol, std::uint64_t hwnd,
                                            std::uint64_t layerToken) noexcept {
  return d3d9::generated::validWsiPresenterRestore(static_cast<std::uint32_t>(protocol), hwnd,
                                                   layerToken);
}

constexpr bool hasWineReleaseObligation(const SurfaceBindingState& binding) noexcept {
  return binding.protocol == SurfaceProtocol::ExtEscapeV1 && binding.surfaceToken != 0u;
}

constexpr bool hasRetainedReleaseCapability(const SurfaceBindingState& binding,
                                            bool hasAcquisitionDc) noexcept {
  return hasWineReleaseObligation(binding) && hasAcquisitionDc;
}

constexpr bool canAttemptWineRelease(const SurfaceBindingState& binding, bool hasAcquisitionDc,
                                     bool unixQuiescent) noexcept {
  return d3d9::generated::canAttemptWsiWineRelease(static_cast<std::uint32_t>(binding.protocol),
                                                   binding.surfaceToken, hasAcquisitionDc,
                                                   unixQuiescent, binding.releaseAttempted);
}

enum class WineReleaseDisposition : std::uint8_t {
  NothingOwned,
  MissingCapability,
  AwaitingUnixQuiescence,
  DcBalanced,
  SurfaceAttemptedAndDcBalanced,
};

// Production-bound cold release seam. The PE passes the retained acquisition
// HDC through the callbacks; native tests inject counters. A retained DC is
// balanced exactly once even when the protocol state is partial and no token
// remains. A live token is never consumed without both unix quiescence and the
// matching retained capability.
template <typename ReleaseSurface, typename ReleaseDc>
WineReleaseDisposition dischargeWineRelease(SurfaceBindingState& binding, bool hasAcquisitionDc,
                                            bool unixQuiescent, ReleaseSurface&& releaseSurface,
                                            ReleaseDc&& releaseDc) {
  const bool hasToken = hasWineReleaseObligation(binding);
  if (!hasAcquisitionDc) {
    return hasToken ? WineReleaseDisposition::MissingCapability
                    : WineReleaseDisposition::NothingOwned;
  }
  if (hasToken && !unixQuiescent) {
    return WineReleaseDisposition::AwaitingUnixQuiescence;
  }
  if (hasToken && !binding.releaseAttempted) {
    binding.releaseAttempted = true;
    releaseSurface();
    releaseDc();
    return WineReleaseDisposition::SurfaceAttemptedAndDcBalanced;
  }
  releaseDc();
  return WineReleaseDisposition::DcBalanced;
}

constexpr bool preserveCurrentBindingOnAdoptionFailure(const SurfaceBindingState& current,
                                                       const SurfaceBindingState& candidate,
                                                       bool adoptionSucceeded) noexcept {
  return !adoptionSucceeded && current.unixAdopted && validAdoptionCandidate(current) &&
         validAdoptionCandidate(candidate);
}

struct FullscreenWindowRect {
  std::int32_t x = 0;
  std::int32_t y = 0;
  std::int32_t width = 0;
  std::int32_t height = 0;
};

// Fullscreen D3D9 windows on macOS Wine must cover the target monitor rect so
// win32u sets WINE_SWP_FULLSCREEN and CAMetalLayer stretches smaller (or
// clamps supersampled) backbuffers to fill the display without switching the
// host macOS display mode. Falls back to backBufferWidth x backBufferHeight
// only when monitor bounds are unavailable or non-positive.
constexpr FullscreenWindowRect resolveFullscreenWindowRect(
    bool hasMonitorRect, std::int32_t monLeft, std::int32_t monTop, std::int32_t monRight,
    std::int32_t monBottom, std::uint32_t backBufferWidth,
    std::uint32_t backBufferHeight) noexcept {
  const auto fallbackW = static_cast<std::int32_t>(backBufferWidth);
  const auto fallbackH = static_cast<std::int32_t>(backBufferHeight);
  if (!hasMonitorRect) {
    return {0, 0, fallbackW, fallbackH};
  }
  const std::int64_t monW =
      static_cast<std::int64_t>(monRight) - static_cast<std::int64_t>(monLeft);
  const std::int64_t monH =
      static_cast<std::int64_t>(monBottom) - static_cast<std::int64_t>(monTop);
  constexpr auto kMaxI32 = static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max());
  if (monW <= 0 || monH <= 0 || monW > kMaxI32 || monH > kMaxI32) {
    return {monLeft, monTop, fallbackW, fallbackH};
  }
  return {monLeft, monTop, static_cast<std::int32_t>(monW), static_cast<std::int32_t>(monH)};
}

}  // namespace dxmt9::wsi
