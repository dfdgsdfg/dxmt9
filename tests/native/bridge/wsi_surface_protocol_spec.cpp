#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "dxmt9/device_c.h"
#include "dxmt9/wsi_surface_protocol.hpp"

namespace {

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void check(bool condition, std::string_view message) {
  if (!condition) {
    throw TestFailure(std::string(message));
  }
}

using dxmt9::wsi::SurfaceBindingState;
using dxmt9::wsi::SurfaceProtocol;

SurfaceBindingState escapeBinding() {
  return SurfaceBindingState{
      .protocol = SurfaceProtocol::ExtEscapeV1,
      .hwnd = 0x100u,
      .surfaceToken = 0x200u,
      .layerToken = 0x300u,
  };
}

void testWireLayoutAndEscapeValidation() {
  static_assert(MACDRV_ESCAPE_GET_SURFACE == 6790);
  static_assert(MACDRV_ESCAPE_RELEASE_SURFACE == 6791);
  static_assert(sizeof(macdrv_escape_surface) == 2u * sizeof(std::uint64_t));
  static_assert(sizeof(D9CWsiSurfaceBinding) == 32u);

  const macdrv_escape_surface valid{0x200u, 0x300u};
  check(dxmt9::wsi::validGetSurfaceEscapeCall(1, sizeof(valid), valid),
        "positive fixed-cbOutput call with both tokens is valid");
  check(!dxmt9::wsi::validGetSurfaceEscapeCall(0, sizeof(valid), valid),
        "failed get escape is rejected");
  check(!dxmt9::wsi::validGetSurfaceEscapeCall(1, sizeof(valid) - 1u, valid),
        "incorrect cbOutput call shape is rejected");
  check(!dxmt9::wsi::validGetSurfaceEscapeCall(1, sizeof(valid),
                                               macdrv_escape_surface{0u, valid.layer}),
        "zero surface token is rejected");
  check(!dxmt9::wsi::validGetSurfaceEscapeCall(1, sizeof(valid),
                                               macdrv_escape_surface{valid.surface, 0u}),
        "zero layer token is rejected");
}

void testUnsupportedQueryAndLegacySelection() {
  check(dxmt9::wsi::selectSurfaceProtocol(false, false) == SurfaceProtocol::Unsupported,
        "unsupported query without qualification fails closed");
  check(dxmt9::wsi::selectSurfaceProtocol(false, true) == SurfaceProtocol::LegacyMacdrvSymbols,
        "unsupported query selects the explicitly qualified legacy path");
  check(dxmt9::wsi::selectSurfaceProtocol(true, true) == SurfaceProtocol::ExtEscapeV1,
        "ExtEscape takes precedence over legacy qualification");
  check(dxmt9::wsi::isLegacyProtocolDeclaration("legacy-macdrv-symbols:fixture-a", "fixture-a"),
        "identity-qualified legacy manifest value is accepted");
  check(!dxmt9::wsi::isLegacyProtocolDeclaration("legacy-macdrv-symbols", "fixture-a"),
        "unqualified legacy declaration is rejected");
  check(!dxmt9::wsi::isLegacyProtocolDeclaration("legacy-macdrv-symbols:fixture-b", "fixture-a"),
        "legacy declaration for a different runtime is rejected");
  check(!dxmt9::wsi::isLegacyProtocolDeclaration("macdrv_functions", "fixture-a"),
        "generic aggregate-table discovery is not manifest qualification");
  check(!dxmt9::wsi::isLegacyProtocolDeclaration("legacy-macdrv-symbols-v2:fixture-a", "fixture-a"),
        "near-match legacy declaration is rejected");
}

void testCandidateFailureAndQuiescenceDisposition() {
  using dxmt9::wsi::QuiescenceDisposition;
  check(!dxmt9::wsi::presenterReplacementMayCommit(false, false, QuiescenceDisposition::Complete),
        "candidate construction failure preserves the current Presenter");
  check(!dxmt9::wsi::presenterReplacementMayCommit(true, false, QuiescenceDisposition::Complete),
        "candidate registry failure preserves the current PresentId");
  check(!dxmt9::wsi::presenterReplacementMayCommit(true, true, QuiescenceDisposition::ActiveArena),
        "active arena cannot masquerade as WSI quiescence");
  check(!dxmt9::wsi::presenterReplacementMayCommit(true, true, QuiescenceDisposition::QueueStopped),
        "stopped queue cannot acknowledge WSI quiescence");
  check(dxmt9::wsi::presenterReplacementMayCommit(true, true, QuiescenceDisposition::Complete),
        "only a valid registered candidate plus actual quiescence may commit");
}

void testLegacyHostViewClaimsAndFinalizerBound() {
  auto release = dxmt9::wsi::releaseLegacyHostViewClaim(2u);
  check(release.valid && release.remainingClaims == 1u && !release.releaseHostView,
        "releasing the old Presenter keeps an aliased Wine host view live");
  release = dxmt9::wsi::releaseLegacyHostViewClaim(1u);
  check(release.valid && release.remainingClaims == 0u && release.releaseHostView,
        "only the final Presenter claim releases the Wine host view");
  release = dxmt9::wsi::releaseLegacyHostViewClaim(0u);
  check(!release.valid && !release.releaseHostView,
        "an unknown host-view claim never authorizes a raw release");

  check(dxmt9::wsi::mayRetryFinalWsiTeardown(1u) &&
            dxmt9::wsi::mayRetryFinalWsiTeardown(dxmt9::wsi::kFinalWsiTeardownAttemptLimit - 1u) &&
            !dxmt9::wsi::mayRetryFinalWsiTeardown(dxmt9::wsi::kFinalWsiTeardownAttemptLimit),
        "terminal bridge retries have a finite production bound");
}

void testAdoptionRollbackPredicate() {
  SurfaceBindingState current = escapeBinding();
  current.unixAdopted = true;
  SurfaceBindingState candidate = escapeBinding();
  candidate.surfaceToken = 0x400u;
  candidate.layerToken = 0x500u;

  check(dxmt9::wsi::preserveCurrentBindingOnAdoptionFailure(current, candidate, false),
        "failed candidate adoption preserves the current valid binding");
  check(!dxmt9::wsi::preserveCurrentBindingOnAdoptionFailure(current, candidate, true),
        "successful adoption does not request rollback");
  candidate.layerToken = 0u;
  check(!dxmt9::wsi::preserveCurrentBindingOnAdoptionFailure(current, candidate, false),
        "malformed candidate cannot enter adoption rollback");
}

void testTypedOutputRestoreKeepsExtEscapeLayer() {
  SurfaceBindingState binding = escapeBinding();
  binding.unixAdopted = true;
  check(
      dxmt9::wsi::validPresenterRestoreBinding(binding.protocol, binding.hwnd, binding.layerToken),
      "typed PresentOutput restore accepts the persisted ExtEscape layer");

  binding.surfaceToken = 0u;
  check(
      dxmt9::wsi::validPresenterRestoreBinding(binding.protocol, binding.hwnd, binding.layerToken),
      "unix restore does not revalidate the PE-owned surface token");
}

void testReleaseIsExactlyOnceAfterQuiescence() {
  SurfaceBindingState binding = escapeBinding();
  check(!binding.unixAdopted, "fresh Wine acquisition models a failed unix adoption candidate");
  check(dxmt9::wsi::hasRetainedReleaseCapability(binding, true),
        "acquisition HDC remains a deterministic release capability");
  check(!dxmt9::wsi::canAttemptWineRelease(binding, true, false),
        "failed-adoption release is forbidden before unix acknowledgement");
  check(dxmt9::wsi::canAttemptWineRelease(binding, true, true),
        "acquired surface remains releasable when unix adoption fails");
  binding.releaseAttempted = true;
  check(!dxmt9::wsi::canAttemptWineRelease(binding, true, true),
        "failed-adoption release consumes the obligation exactly once");

  binding = escapeBinding();
  check(dxmt9::wsi::validAdoptionCandidate(binding) &&
            !dxmt9::wsi::canAttemptWineRelease(binding, false, true),
        "protocol validity is separate from the PE-only release capability");

  binding = escapeBinding();
  binding.unixAdopted = true;
  check(dxmt9::wsi::canAttemptWineRelease(binding, true, true),
        "adopted surface is releasable after presenter quiescence");

  SurfaceBindingState legacy{
      .protocol = SurfaceProtocol::LegacyMacdrvSymbols,
      .hwnd = 0x100u,
      .unixAdopted = true,
  };
  check(!dxmt9::wsi::hasWineReleaseObligation(legacy),
        "legacy provider-owned acquisition has no ExtEscape release token");
}

void testProductionReleaseSeamBalancesCounts() {
  using dxmt9::wsi::WineReleaseDisposition;
  SurfaceBindingState binding = escapeBinding();
  std::uint32_t escapeCalls = 0;
  std::uint32_t releaseDcCalls = 0;
  auto disposition = dxmt9::wsi::dischargeWineRelease(
      binding, true, true, [&] { ++escapeCalls; }, [&] { ++releaseDcCalls; });
  check(disposition == WineReleaseDisposition::SurfaceAttemptedAndDcBalanced && escapeCalls == 1u &&
            releaseDcCalls == 1u && binding.releaseAttempted,
        "live token attempts 6791 once and balances its retained DC once");

  disposition = dxmt9::wsi::dischargeWineRelease(
      binding, false, true, [&] { ++escapeCalls; }, [&] { ++releaseDcCalls; });
  check(disposition == WineReleaseDisposition::MissingCapability && escapeCalls == 1u &&
            releaseDcCalls == 1u,
        "missing HDC keeps the live token as a visible obligation");

  SurfaceBindingState partial{};
  partial.hwnd = 0x100u;
  disposition = dxmt9::wsi::dischargeWineRelease(
      partial, true, true, [&] { ++escapeCalls; }, [&] { ++releaseDcCalls; });
  check(disposition == WineReleaseDisposition::DcBalanced && escapeCalls == 1u &&
            releaseDcCalls == 2u,
        "partial state still balances a retained acquisition DC exactly once");
}

void testHeadlessProtocolPredicates() {
  static_assert(D9C_WSI_SURFACE_PROTOCOL_HEADLESS == 3u);
  check(dxmt9::wsi::isHeadlessWindowTarget(0u, 0x100u),
        "NULL HWND is classified as a headless target");
  check(dxmt9::wsi::isHeadlessWindowTarget(0x100u, 0x100u),
        "desktop HWND is classified as a headless target");
  check(!dxmt9::wsi::isHeadlessWindowTarget(0x200u, 0x100u),
        "normal application HWND is not a headless target");
  check(!dxmt9::wsi::isHeadlessWindowTarget(0x200u, 0u),
        "non-null HWND with unknown desktop HWND is not a headless target");
  check(dxmt9::wsi::isHeadlessWindowTarget(0x200u, 0x100u, true),
        "message-only HWND_MESSAGE window is classified as a headless target");
  check(!dxmt9::wsi::isHeadlessWindowTarget(0x200u, 0x100u, false),
        "non-message-only application HWND remains non-headless");

  SurfaceBindingState nullHeadless{
      .protocol = SurfaceProtocol::Headless,
      .hwnd = 0u,
  };
  check(dxmt9::wsi::validAdoptionCandidate(nullHeadless),
        "NULL-window Headless binding is a valid adoption candidate");
  check(dxmt9::wsi::validPresenterRestoreBinding(nullHeadless.protocol, nullHeadless.hwnd,
                                                 nullHeadless.layerToken),
        "NULL-window Headless binding is restorable");
  check(!dxmt9::wsi::hasWineReleaseObligation(nullHeadless),
        "Headless target has no Wine surface release obligation");

  SurfaceBindingState desktopHeadless{
      .protocol = SurfaceProtocol::Headless,
      .hwnd = 0x100u,
  };
  check(dxmt9::wsi::validAdoptionCandidate(desktopHeadless),
        "desktop-window Headless binding is a valid adoption candidate");
  check(dxmt9::wsi::validPresenterRestoreBinding(desktopHeadless.protocol, desktopHeadless.hwnd,
                                                 desktopHeadless.layerToken),
        "desktop-window Headless binding is restorable");

  SurfaceBindingState malformedHeadless = desktopHeadless;
  malformedHeadless.layerToken = 0x300u;
  check(!dxmt9::wsi::validAdoptionCandidate(malformedHeadless),
        "Headless binding with stray layer token is rejected");
  check(!dxmt9::wsi::validPresenterRestoreBinding(
            malformedHeadless.protocol, malformedHeadless.hwnd, malformedHeadless.layerToken),
        "Headless restore with stray layer token is rejected");

  malformedHeadless = desktopHeadless;
  malformedHeadless.surfaceToken = 0x200u;
  check(!dxmt9::wsi::validAdoptionCandidate(malformedHeadless),
        "Headless binding with stray surface token is rejected");
}

void testOwnedLayerProtocolPredicates() {
  static_assert(D9C_WSI_SURFACE_PROTOCOL_OWNED_LAYER == 4u);
  check(dxmt9::wsi::selectSurfaceProtocol(true, true, true) == SurfaceProtocol::ExtEscapeV1,
        "ExtEscape takes precedence over legacy and owned-layer");
  check(dxmt9::wsi::selectSurfaceProtocol(false, true, true) ==
            SurfaceProtocol::LegacyMacdrvSymbols,
        "legacy qualification takes precedence over owned-layer");
  check(dxmt9::wsi::selectSurfaceProtocol(false, false, true) == SurfaceProtocol::OwnedLayer,
        "owned-layer is selected when neither ExtEscape nor legacy is qualified");
  check(dxmt9::wsi::selectSurfaceProtocol(false, false, false) == SurfaceProtocol::Unsupported,
        "no qualification still fails closed to Unsupported");

  check(dxmt9::wsi::isOwnedLayerProtocolDeclaration("winehq-owned-layer:fixture-a", "fixture-a"),
        "identity-qualified owned-layer manifest value is accepted");
  check(!dxmt9::wsi::isOwnedLayerProtocolDeclaration("winehq-owned-layer", "fixture-a"),
        "unqualified owned-layer declaration is rejected");
  check(!dxmt9::wsi::isOwnedLayerProtocolDeclaration("winehq-owned-layer:fixture-b", "fixture-a"),
        "owned-layer declaration for a different runtime is rejected");
  check(
      !dxmt9::wsi::isOwnedLayerProtocolDeclaration("winehq-owned-layer-v2:fixture-a", "fixture-a"),
      "near-match owned-layer declaration is rejected");

  SurfaceBindingState owned{
      .protocol = SurfaceProtocol::OwnedLayer,
      .hwnd = 0x100u,
  };
  check(dxmt9::wsi::validAdoptionCandidate(owned),
        "OwnedLayer binding with nonzero hwnd and zero tokens is valid");
  check(dxmt9::wsi::validPresenterRestoreBinding(owned.protocol, owned.hwnd, owned.layerToken),
        "OwnedLayer binding is restorable with zero layer token");
  check(!dxmt9::wsi::hasWineReleaseObligation(owned),
        "OwnedLayer binding has no Wine ExtEscape release obligation");
  check(!dxmt9::wsi::canAttemptWineRelease(owned, true, true),
        "OwnedLayer binding never attempts Wine ExtEscape release");

  SurfaceBindingState bad = owned;
  bad.hwnd = 0u;
  check(!dxmt9::wsi::validAdoptionCandidate(bad), "OwnedLayer rejects zero hwnd");
  check(!dxmt9::wsi::validPresenterRestoreBinding(bad.protocol, bad.hwnd, bad.layerToken),
        "OwnedLayer restore rejects zero hwnd");

  bad = owned;
  bad.surfaceToken = 0x200u;
  check(!dxmt9::wsi::validAdoptionCandidate(bad), "OwnedLayer rejects stray surface token");

  bad = owned;
  bad.layerToken = 0x300u;
  check(!dxmt9::wsi::validAdoptionCandidate(bad), "OwnedLayer rejects stray layer token");
  check(!dxmt9::wsi::validPresenterRestoreBinding(bad.protocol, bad.hwnd, bad.layerToken),
        "OwnedLayer restore rejects stray layer token");

  bad = owned;
  bad.releaseAttempted = true;
  check(!dxmt9::wsi::validAdoptionCandidate(bad), "OwnedLayer rejects releaseAttempted binding");
}

void testFullscreenWindowRectResolution() {
  const auto lowRes = dxmt9::wsi::resolveFullscreenWindowRect(true, 0, 0, 1440, 900, 1280u, 800u);
  check(lowRes.x == 0 && lowRes.y == 0 && lowRes.width == 1440 && lowRes.height == 900,
        "low-res fullscreen backbuffer must fill the monitor bounds");

  const auto hiRes = dxmt9::wsi::resolveFullscreenWindowRect(true, 0, 0, 1440, 900, 2560u, 1600u);
  check(hiRes.x == 0 && hiRes.y == 0 && hiRes.width == 1440 && hiRes.height == 900,
        "supersampled fullscreen backbuffer must clamp to the monitor bounds");

  const auto secondary =
      dxmt9::wsi::resolveFullscreenWindowRect(true, -1920, 0, 0, 1080, 1280u, 720u);
  check(secondary.x == -1920 && secondary.y == 0 && secondary.width == 1920 &&
            secondary.height == 1080,
        "secondary monitor offset and dimensions must be preserved");

  const auto missing = dxmt9::wsi::resolveFullscreenWindowRect(false, 10, 20, 100, 200, 1280u, 800u);
  check(missing.x == 0 && missing.y == 0 && missing.width == 1280 && missing.height == 800,
        "missing monitor info falls back to origin + backbuffer size");

  const auto invalid = dxmt9::wsi::resolveFullscreenWindowRect(true, 10, 20, 10, 900, 1280u, 800u);
  check(invalid.x == 10 && invalid.y == 20 && invalid.width == 1280 && invalid.height == 800,
        "non-positive monitor extent falls back to monitor origin + backbuffer size");
}

}  // namespace

int main() {
  try {
    testWireLayoutAndEscapeValidation();
    testUnsupportedQueryAndLegacySelection();
    testCandidateFailureAndQuiescenceDisposition();
    testLegacyHostViewClaimsAndFinalizerBound();
    testAdoptionRollbackPredicate();
    testTypedOutputRestoreKeepsExtEscapeLayer();
    testReleaseIsExactlyOnceAfterQuiescence();
    testProductionReleaseSeamBalancesCounts();
    testHeadlessProtocolPredicates();
    testOwnedLayerProtocolPredicates();
    testFullscreenWindowRectResolution();
  } catch (const std::exception& error) {
    std::cerr << "wsi_surface_protocol_spec failed: " << error.what() << '\n';
    return EXIT_FAILURE;
  }
  std::cout << "wsi_surface_protocol_spec passed\n";
  return EXIT_SUCCESS;
}
