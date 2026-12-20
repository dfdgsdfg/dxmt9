// Factory HRESULT / enum validation parity spec.
//
// Locks the shared dxmt9::com / dxmt9::core::Factory validation contract
// that backs the PE-side IDirect3D9 / IDirect3D9Ex wrapper
// (src/d3d9/pe/d3d9_pe_factory.cpp). The Wine behavioral oracle for these
// outcomes is encoded by the PE conformance functions in
// tests/conformance/d3d9 (read, not modified by this spec):
//   - test_factory_validation_return_codes      (CheckDeviceType / MS-type)
//   - test_invalid_multisample_render_target_quality
//   - test_check_device_format_conversion_matrix
//   - test_ex_create_reset_mode_validation       (CreateDeviceEx mode)
//   - test_ex_get_adapter_display_mode_ex_policy
//   - test_ex_get_adapter_luid_policy
//
// The core C++ enums (DeviceType, MultiSampleType) cannot represent the
// out-of-domain values the PE oracle pokes (0xdead, 65536, 15_SAMPLES);
// those invalid-enum cases are covered by the PE conformance exe. This
// spec covers the in-domain shared contract: invalid adapter ordinal,
// valid-but-unavailable device type, the D3DMULTISAMPLE_NONE quality
// level, unsupported sample-count rejection, and Ex adapter-ordinal
// validation for EnumAdapterModesEx / GetAdapterDisplayModeEx /
// GetAdapterLUID.

#include "core_spec_fixtures.hpp"
#include "wire/d3d9_sdk_version.hpp"

#include <array>
#include <memory>

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::core::spec;

namespace {

// CheckDeviceType: adapter-ordinal + device-type availability parity.
// Oracle: test_factory_validation_return_codes (invalid adapter ->
// INVALIDCALL) and the HAL-only availability policy.
void testCheckDeviceTypeValidation() {
  using namespace dxmt9::com;

  auto* d3d = Direct3DCreate9(D3D_SDK_VERSION);
  check(d3d != nullptr, "Direct3DCreate9");
  const size_t adapterCount = d3d->GetAdapterCount();
  check(adapterCount > 0, "adapter count positive");

  // Valid HAL on the default adapter -> D3D_OK (windowed and fullscreen).
  checkEq(d3d->CheckDeviceType(0, DeviceType::Hal, Format::X8R8G8B8, Format::X8R8G8B8, true),
          D3D_OK, "CheckDeviceType HAL windowed default");
  checkEq(d3d->CheckDeviceType(0, DeviceType::Hal, Format::X8R8G8B8, Format::X8R8G8B8, false),
          D3D_OK, "CheckDeviceType HAL fullscreen default");

  // Invalid adapter ordinal -> D3DERR_INVALIDCALL (oracle line ~60).
  checkEq(
      d3d->CheckDeviceType(adapterCount, DeviceType::Hal, Format::X8R8G8B8, Format::X8R8G8B8, true),
      D3DERR_INVALIDCALL, "CheckDeviceType invalid adapter");

  // Valid-but-unavailable device type (REF / NULLREF) -> D3DERR_NOTAVAILABLE.
  // dxmt9 only exposes HAL; the PE layer maps the same policy after its
  // known-enum gate.
  checkEq(d3d->CheckDeviceType(0, DeviceType::Ref, Format::X8R8G8B8, Format::X8R8G8B8, true),
          D3DERR_NOTAVAILABLE, "CheckDeviceType REF unavailable");
  checkEq(d3d->CheckDeviceType(0, DeviceType::NullRef, Format::X8R8G8B8, Format::X8R8G8B8, true),
          D3DERR_NOTAVAILABLE, "CheckDeviceType NULLREF unavailable");

  // Fullscreen display-format parity: a non-display-mode adapter format
  // (compressed DXT1 is not a scan-out format) is not a valid fullscreen
  // mode -> D3DERR_NOTAVAILABLE. (The PE layer additionally narrows the
  // fullscreen scan-out set to X8R8G8B8 / R5G6B5; that tighter PE rule is
  // covered by test_check_device_type_display_format_policy in the PE
  // conformance exe.)
  checkEq(d3d->CheckDeviceType(0, DeviceType::Hal, Format::DXT1, Format::DXT1, false),
          D3DERR_NOTAVAILABLE, "CheckDeviceType fullscreen non-display format");

  checkEq(d3d->Release(), 0u, "factory release");
}

// CheckDeviceMultiSampleType: D3DMULTISAMPLE_NONE quality level + the
// unsupported sample-count rejection. Oracle:
// test_factory_validation_return_codes (NONE -> success, quality 1) and
// test_invalid_multisample_render_target_quality (unsupported count).
void testCheckDeviceMultiSampleTypeValidation() {
  using namespace dxmt9::com;

  // The stub factory uses the default BackendLimits, which deterministically
  // expose sample counts 2 and 4 but not 8 (supportsSampleCount8 == false).
  // This pins both the available and the NOTAVAILABLE branches without
  // depending on host GPU caps.
  auto* d3d = Direct3DCreate9Ex(D3D_SDK_VERSION);
  check(d3d != nullptr, "Direct3DCreate9Ex");
  const size_t adapterCount = d3d->GetAdapterCount();
  check(adapterCount > 0, "adapter count positive");

  // D3DMULTISAMPLE_NONE always reports a single quality level -> D3D_OK.
  checkEq(d3d->CheckDeviceMultiSampleType(0, Format::X8R8G8B8, MultiSampleType::None), D3D_OK,
          "MultiSampleType NONE always available");

  // Supported sample count on a render-target-capable format -> D3D_OK.
  checkEq(d3d->CheckDeviceMultiSampleType(0, Format::X8R8G8B8, MultiSampleType::Two), D3D_OK,
          "MultiSampleType 2x supported");
  checkEq(d3d->CheckDeviceMultiSampleType(0, Format::X8R8G8B8, MultiSampleType::Four), D3D_OK,
          "MultiSampleType 4x supported");

  // Unsupported sample count -> D3DERR_NOTAVAILABLE (oracle:
  // CreateRenderTarget with an unavailable MS type is rejected; the
  // factory cap query reports NOTAVAILABLE up front).
  checkEq(d3d->CheckDeviceMultiSampleType(0, Format::X8R8G8B8, MultiSampleType::Eight),
          D3DERR_NOTAVAILABLE, "MultiSampleType 8x unsupported");

  // Invalid adapter ordinal -> D3DERR_INVALIDCALL.
  checkEq(d3d->CheckDeviceMultiSampleType(adapterCount, Format::X8R8G8B8, MultiSampleType::Two),
          D3DERR_INVALIDCALL, "MultiSampleType invalid adapter");

  checkEq(d3d->Release(), 0u, "factory release");
}

// Ex adapter-ordinal validation for EnumAdapterModesEx /
// GetAdapterDisplayModeEx / GetAdapterLUID, plus the rotation/structure
// outcomes. Oracle: test_ex_get_adapter_display_mode_ex_policy and
// test_ex_get_adapter_luid_policy.
void testExFactoryValidation() {
  using namespace dxmt9::com;

  auto* d3d = Direct3DCreate9Ex(D3D_SDK_VERSION);
  check(d3d != nullptr, "Direct3DCreate9Ex");
  const size_t adapterCount = d3d->GetAdapterCount();
  check(adapterCount > 0, "adapter count positive");

  // GetAdapterDisplayModeEx default adapter: succeeds, rotation IDENTITY,
  // non-degenerate mode, NULL rotation is allowed.
  DisplayModeEx mode{};
  DisplayRotation rotation = DisplayRotation::Rotate90;
  check(d3d->GetAdapterDisplayModeEx(0, &mode, &rotation), "GetAdapterDisplayModeEx default");
  checkEq(rotation, DisplayRotation::Identity, "GetAdapterDisplayModeEx rotation IDENTITY");
  check(mode.width > 0, "GetAdapterDisplayModeEx width positive");
  check(mode.height > 0, "GetAdapterDisplayModeEx height positive");
  check(d3d->GetAdapterDisplayModeEx(0, &mode, nullptr), "GetAdapterDisplayModeEx NULL rotation");

  // Invalid adapter ordinal -> failure.
  DisplayModeEx badMode{};
  check(!d3d->GetAdapterDisplayModeEx(adapterCount, &badMode, &rotation),
        "GetAdapterDisplayModeEx invalid adapter rejected");
  // NULL out-pointer -> failure.
  check(!d3d->GetAdapterDisplayModeEx(0, nullptr, &rotation),
        "GetAdapterDisplayModeEx NULL mode rejected");

  // EnumAdapterModesEx: valid index on default adapter succeeds; invalid
  // adapter ordinal and NULL out-pointer are rejected.
  DisplayModeFilter filter{};
  filter.format = Format::X8R8G8B8;
  DisplayModeEx enumMode{};
  check(d3d->EnumAdapterModesEx(0, &filter, 0, &enumMode), "EnumAdapterModesEx default");
  checkEq(enumMode.scanLineOrdering, DisplayScanLineOrdering::Progressive,
          "EnumAdapterModesEx progressive scanline");
  check(!d3d->EnumAdapterModesEx(adapterCount, &filter, 0, &enumMode),
        "EnumAdapterModesEx invalid adapter rejected");
  check(!d3d->EnumAdapterModesEx(0, &filter, 0, nullptr), "EnumAdapterModesEx NULL mode rejected");

  // GetAdapterLUID: default adapter succeeds with a non-zero, stable LUID;
  // invalid adapter ordinal and NULL out-pointer are rejected.
  Luid luid0{};
  Luid luid1{};
  check(d3d->GetAdapterLUID(0, &luid0), "GetAdapterLUID default");
  check(luid0.lowPart != 0 || luid0.highPart != 0, "GetAdapterLUID non-zero");
  check(d3d->GetAdapterLUID(0, &luid1), "GetAdapterLUID stable call");
  checkEq(luid0.lowPart, luid1.lowPart, "GetAdapterLUID low stable");
  checkEq(luid0.highPart, luid1.highPart, "GetAdapterLUID high stable");
  check(!d3d->GetAdapterLUID(adapterCount, &luid0), "GetAdapterLUID invalid adapter rejected");
  check(!d3d->GetAdapterLUID(0, nullptr), "GetAdapterLUID NULL out rejected");

  checkEq(d3d->Release(), 0u, "factory ex release");
}

// CreateDeviceEx fullscreen-mode relation validation. Oracle:
// test_ex_create_reset_mode_validation — a windowed present-parameters
// block paired with a fullscreen mode, or a fullscreen block with no
// mode / a mode whose dimensions disagree with the back buffer, all fail.
void testCreateDeviceExModeValidation() {
  using namespace dxmt9::com;

  auto* d3d = Direct3DCreate9Ex(D3D_SDK_VERSION);
  check(d3d != nullptr, "Direct3DCreate9Ex");

  // Fullscreen params with a mode whose dimensions match the back buffer
  // succeed (control case).
  PresentParameters fsParams{};
  fsParams.windowed = false;
  fsParams.backBufferWidth = 1024;
  fsParams.backBufferHeight = 768;
  fsParams.backBufferFormat = Format::A8R8G8B8;
  fsParams.presentationInterval = PresentInterval::Default;
  fsParams.deviceWindow = Handle{404};
  DisplayModeEx fsMode{};
  fsMode.width = 1024;
  fsMode.height = 768;
  fsMode.format = Format::A8R8G8B8;
  auto* ok = d3d->CreateDeviceEx(0, fsParams, &fsMode);
  check(ok != nullptr, "CreateDeviceEx fullscreen matching mode");
  if (ok) {
    checkEq(ok->Release(), 0u, "CreateDeviceEx control device release");
  }

  // NB: the fullscreen-params-without-mode rejection (oracle
  // test_ex_create_reset_mode_validation line ~361) is enforced at the
  // PE factory layer (d3d9_pe_factory.cpp CreateDeviceEx), not in the
  // shared core fullscreen-mode-relation helper, so it is exercised by
  // the PE conformance exe rather than asserted here.

  // Fullscreen params with a mode whose dimensions disagree with the
  // back buffer -> rejected.
  DisplayModeEx mismatch = fsMode;
  mismatch.width = 800;
  check(d3d->CreateDeviceEx(0, fsParams, &mismatch) == nullptr,
        "CreateDeviceEx fullscreen mismatched mode rejected");

  // Windowed params paired with a fullscreen mode -> rejected.
  PresentParameters winParams{};
  winParams.windowed = true;
  winParams.backBufferWidth = 320;
  winParams.backBufferHeight = 240;
  winParams.backBufferFormat = Format::A8R8G8B8;
  winParams.presentationInterval = PresentInterval::Default;
  winParams.deviceWindow = Handle{405};
  check(d3d->CreateDeviceEx(0, winParams, &fsMode) == nullptr,
        "CreateDeviceEx windowed with fullscreen mode rejected");

  // An out-of-range adapter ordinal is rejected (PE layer returns
  // D3DERR_INVALIDCALL up front; the shared core
  // createDeviceValidated mirrors the same bounds gate). Oracle:
  // test_factory_validation_return_codes adapter-ordinal precedence
  // applied at CreateDevice / CreateDeviceEx.
  const size_t adapterCount = d3d->GetAdapterCount();
  check(d3d->CreateDeviceEx(adapterCount, winParams, nullptr) == nullptr,
        "CreateDeviceEx out-of-range adapter rejected");

  checkEq(d3d->Release(), 0u, "factory ex release");
}

void testWineFullscreenTarget() {
  BackendLimits limits{};
  limits.maxTextureSize = 2048;
  Factory factory(limits, std::make_shared<RecordingBackend>());
  PresentParameters pp{};
  pp.windowed = false;
  pp.backBufferWidth = 1280;
  pp.backBufferHeight = 800;
  pp.backBufferFormat = Format::A8R8G8B8;
  DisplayModeEx mode{};
  mode.width = 1280;
  mode.height = 800;
  mode.format = Format::X8R8G8B8;
  mode.refreshRate = 75;
  checkEq(factory.checkDeviceType(0, DeviceType::Hal, mode.format, pp.backBufferFormat, false),
          D3D_OK, "alpha back buffer on an XRGB display");
  auto device = factory.createDeviceEx(0, pp, &mode);
  check(device != nullptr, "Wine-only size reaches the provider");
  checkEq(device->presentParameters().backBufferFormat, Format::A8R8G8B8,
          "display format does not overwrite the back buffer");
  checkEq(device->presentParameters().fullScreenRefreshRateInHz, 75u, "explicit Ex refresh");
  pp.backBufferWidth = 2049;
  check(!factory.createDevice(0, pp), "oversized fullscreen surface rejected");
  checkEq(device->reset(pp), D3DERR_INVALIDCALL, "reset enforces backend size limit");
  checkEq(device->presentParameters().backBufferWidth, 1280u, "failed reset preserves extent");
  pp.backBufferWidth = 1440;
  pp.backBufferHeight = 900;
  checkEq(device->reset(pp), D3D_OK, "reset accepts a Wine-only size");
}

void testSdkVersionValidation() {
  using namespace dxmt9::com;

  // Accepted SDK versions:
  //   - 32 (D3D_SDK_VERSION, DX9.0c)
  //   - 0x80000020 (D3D_SDK_VERSION | 0x80000000: D3D_DEBUG_INFO / SDL2 2.0.x)
  //   - 31 (D3D9b_SDK_VERSION, DX9.0 / 9.0b)
  //   - 0x8000001f (D3D9b_SDK_VERSION | 0x80000000)
  constexpr std::array<u32, 4> kAccepted = {
      kD3d9SdkVersion,
      kD3d9SdkVersion | kD3d9SdkVersionFlagMask,
      kD3d9bSdkVersion,
      kD3d9bSdkVersion | kD3d9SdkVersionFlagMask,
  };
  for (u32 version : kAccepted) {
    check(isSupportedD3d9SdkVersion(version), "isSupportedD3d9SdkVersion accepts valid version");
    auto* d3d = Direct3DCreate9(version);
    check(d3d != nullptr, "Direct3DCreate9 accepts valid sdkVersion");
    if (d3d) {
      checkEq(d3d->Release(), 0u, "Direct3DCreate9 release");
    }
    auto* d3dEx = Direct3DCreate9Ex(version);
    check(d3dEx != nullptr, "Direct3DCreate9Ex accepts valid sdkVersion");
    if (d3dEx) {
      checkEq(d3dEx->Release(), 0u, "Direct3DCreate9Ex release");
    }
  }

  // Rejected SDK versions: zero, out-of-range base versions, unexpected high bits.
  constexpr std::array<u32, 6> kRejected = {
      0u, 30u, 33u, kD3d9SdkVersionFlagMask, 0x40000020u, 0xffffffffu,
  };
  for (u32 version : kRejected) {
    check(!isSupportedD3d9SdkVersion(version),
          "isSupportedD3d9SdkVersion rejects unsupported version");
    check(Direct3DCreate9(version) == nullptr, "Direct3DCreate9 rejects unsupported sdkVersion");
    check(Direct3DCreate9Ex(version) == nullptr,
          "Direct3DCreate9Ex rejects unsupported sdkVersion");
  }
}

void testFactoryNoThrowBoundsQueries() {
  Factory factory(BackendLimits{});
  const size_t count = factory.adapterCount();
  check(count > 0, "factory exposes at least one adapter");
  check(factory.tryAdapter(0) != nullptr, "tryAdapter(0) succeeds");
  check(factory.tryAdapter(count) == nullptr, "tryAdapter(count) returns nullptr without throwing");
  check(factory.tryCaps(0) != nullptr, "tryCaps(0) succeeds");
  check(factory.tryCaps(count) == nullptr, "tryCaps(count) returns nullptr without throwing");
  check(factory.getAdapterIdentifier(count).description.empty(),
        "getAdapterIdentifier out-of-range returns empty identifier without throwing");
  checkEq(factory.getAdapterDisplayMode(count).width, 0u,
          "getAdapterDisplayMode out-of-range returns empty mode without throwing");
  checkEq(factory.getAdapterMonitor(count), 0u,
          "getAdapterMonitor out-of-range returns 0 without throwing");
}

void testFactoryCreateDeviceWithStatusHResultPropagation() {
  Factory factory(BackendLimits{});
  PresentParameters valid{};
  valid.backBufferWidth = 640u;
  valid.backBufferHeight = 480u;
  valid.backBufferFormat = Format::X8R8G8B8;
  valid.backBufferCount = 0u;
  valid.swapEffect = 1u;  // D3DSWAPEFFECT_DISCARD
  valid.windowed = true;

  HRESULT hr = D3DERR_INVALIDCALL;
  auto dev = factory.createDeviceWithStatus(0u, valid, nullptr, 0u, false, hr);
  check(dev != nullptr, "createDeviceWithStatus succeeds for valid windowed params");
  checkEq(hr, D3D_OK, "createDeviceWithStatus returns D3D_OK on success");

  // Unsupported backbuffer format must propagate D3DERR_NOTAVAILABLE (not collapse to INVALIDCALL).
  PresentParameters unsupportedFmt = valid;
  unsupportedFmt.backBufferFormat = Format::DXT1;
  hr = D3D_OK;
  auto badFmtDev = factory.createDeviceWithStatus(0u, unsupportedFmt, nullptr, 0u, false, hr);
  check(badFmtDev == nullptr, "createDeviceWithStatus rejects non-renderable backbuffer format");
  checkEq(hr, D3DERR_NOTAVAILABLE,
          "createDeviceWithStatus preserves D3DERR_NOTAVAILABLE from checkDeviceType");

  // Out-of-range adapter and mismatched fullscreen DisplayModeEx return D3DERR_INVALIDCALL.
  hr = D3D_OK;
  check(factory.createDeviceWithStatus(factory.adapterCount(), valid, nullptr, 0u, true, hr) ==
            nullptr,
        "createDeviceWithStatus rejects out-of-range adapter");
  checkEq(hr, D3DERR_INVALIDCALL, "out-of-range adapter returns D3DERR_INVALIDCALL");

  PresentParameters fs = valid;
  fs.windowed = false;
  DisplayModeEx mismatch{};
  mismatch.width = 800u;
  mismatch.height = 600u;
  mismatch.refreshRate = 60u;
  mismatch.format = Format::X8R8G8B8;
  hr = D3D_OK;
  check(factory.createDeviceWithStatus(0u, fs, &mismatch, 0u, true, hr) == nullptr,
        "createDeviceWithStatus rejects mismatched fullscreen DisplayModeEx");
  checkEq(hr, D3DERR_INVALIDCALL, "fullscreen mode mismatch returns D3DERR_INVALIDCALL");
}

void testYuvVideoFormatsAndConversion() {
  BackendLimits limits{};
  limits.maxTextureSize = 2048;
  Factory factory(limits, std::make_shared<RecordingBackend>());

  for (const Format fmt : {Format::YV12, Format::NV12, Format::YUY2, Format::UYVY}) {
    checkEq(factory.checkDeviceFormat(0u, fmt, 0u), D3D_OK, "YUV CheckDeviceFormat usage=0");
    checkEq(factory.checkDeviceFormat(0u, fmt, UsageRenderTarget), D3DERR_NOTAVAILABLE,
            "YUV rejects UsageRenderTarget");
    checkEq(factory.checkDeviceFormat(0u, fmt, UsageDepthStencil), D3DERR_NOTAVAILABLE,
            "YUV rejects UsageDepthStencil");
    checkEq(factory.checkDeviceFormat(0u, fmt, UsageAutoGenMipmap), D3DERR_NOTAVAILABLE,
            "YUV rejects UsageAutoGenMipmap");
  }
  checkEq(formatRowPitch(Format::YV12, 16u), 16u, "YV12 pitch 16");
  checkEq(formatByteSize(Format::YV12, 16u, 8u), std::size_t{192u}, "YV12 size 16x8");
  checkEq(formatRowPitch(Format::NV12, 16u), 16u, "NV12 pitch 16");
  checkEq(formatByteSize(Format::NV12, 16u, 8u), std::size_t{192u}, "NV12 size 16x8");
  checkEq(formatRowPitch(Format::YUY2, 16u), 32u, "YUY2 pitch 16");
  checkEq(formatByteSize(Format::YUY2, 16u, 8u), std::size_t{256u}, "YUY2 size 16x8");
  checkEq(formatRowPitch(Format::UYVY, 15u), 32u, "UYVY pitch odd 15");
}

}  // namespace

int main() {
  try {
    testCheckDeviceTypeValidation();
    testCheckDeviceMultiSampleTypeValidation();
    testExFactoryValidation();
    testCreateDeviceExModeValidation();
    testWineFullscreenTarget();
    testSdkVersionValidation();
    testFactoryNoThrowBoundsQueries();
    testFactoryCreateDeviceWithStatusHResultPropagation();
    testYuvVideoFormatsAndConversion();
  } catch (const TestFailure& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  } catch (const std::exception& error) {
    std::cerr << "unexpected exception: " << error.what() << '\n';
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
