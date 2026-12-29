#include "core_spec_fixtures.hpp"
#include "config/runtime_config.hpp"
#include "dxmt9/device_c.h"

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::core::spec;

namespace {

D9CRuntimeConfig toWireRuntimeConfig(const dxmt9::util::RuntimeConfig& cfg) noexcept {
  D9CRuntimeConfig wire{};
  wire.structSize = sizeof(D9CRuntimeConfig);
  wire.presentInterval = cfg.presentInterval;
  wire.maxFrameRate = cfg.maxFrameRate;
  wire.maxFrameLatency = cfg.maxFrameLatency;
  wire.customVendorId = cfg.customVendorId;
  wire.customDeviceId = cfg.customDeviceId;
  wire.maxAvailableMemoryMiB = cfg.maxAvailableMemoryMiB;
  wire.frameLimiterMode = cfg.frameLimiterMode;
  wire.hudDetail = cfg.hudDetail;
  wire.shaderModel = cfg.shaderModel;
  wire.handleAltTab = cfg.handleAltTab ? 1u : 0u;
  wire.hud = cfg.hud ? 1u : 0u;
  wire.hasCustomVendorId = cfg.hasCustomVendorId ? 1u : 0u;
  wire.hasCustomDeviceId = cfg.hasCustomDeviceId ? 1u : 0u;
  wire.hideNvidiaGpu = cfg.hideNvidiaGpu ? 1u : 0u;
  wire.hideAmdGpu = cfg.hideAmdGpu ? 1u : 0u;
  wire.hideIntelGpu = cfg.hideIntelGpu ? 1u : 0u;
  wire.dpiAware = cfg.dpiAware ? 1u : 0u;
  wire.deferSurfaceCreation = cfg.deferSurfaceCreation ? 1u : 0u;
  wire.clearShaderCache = cfg.clearShaderCache ? 1u : 0u;
  wire.borderless = cfg.borderless ? 1u : 0u;
  wire.retinaMode = cfg.retinaMode ? 1u : 0u;
  wire.supportDFFormats = cfg.supportDFFormats ? 1u : 0u;
  wire.samplerAnisotropy = cfg.samplerAnisotropy;
  wire.samplerLodBias = cfg.samplerLodBias;
  wire.metalFxSpatialFactor = cfg.metalFxSpatialFactor;
  wire.clampNegativeLodBias = cfg.clampNegativeLodBias ? 1u : 0u;
  wire.metalFxSpatial = cfg.metalFxSpatial ? 1u : 0u;
  wire.ignoreLockBounds = cfg.ignoreLockBounds ? 1u : 0u;
  wire.drawTimeUpload = cfg.drawTimeUpload ? 1u : 0u;
  wire.aliasSameSizeDepth = cfg.aliasSameSizeDepth ? 1u : 0u;
  wire.queryEventImmediate = cfg.queryEventImmediate ? 1u : 0u;
  wire.queryFlushImmediate = cfg.queryFlushImmediate ? 1u : 0u;
  wire.detectedAppProfile = cfg.detectedAppProfile;
  wire.appDetectSource = cfg.appDetectSource;
  wire.maxDisplayResolutions = cfg.maxDisplayResolutions;
  wire.textureMemoryMiB = cfg.textureMemoryMiB;
  wire.floatEmulation = cfg.floatEmulation;
  wire.lenientClear = cfg.lenientClear ? 1u : 0u;
  wire.countLosableResources = cfg.countLosableResources ? 1u : 0u;
  wire.deviceLossOnFocusLoss = cfg.deviceLossOnFocusLoss ? 1u : 0u;
  wire.allowDiscard = cfg.allowDiscard ? 1u : 0u;
  wire.allowDirectBufferMapping = cfg.allowDirectBufferMapping ? 1u : 0u;
  wire.modeCountCompatibility = cfg.modeCountCompatibility ? 1u : 0u;
  wire.memoryTrackTest = cfg.memoryTrackTest ? 1u : 0u;
  wire.disableA8RT = cfg.disableA8RT ? 1u : 0u;
  wire.supportX4R4G4B4 = cfg.supportX4R4G4B4 ? 1u : 0u;
  wire.cachedWriteOnlyBuffers = cfg.cachedWriteOnlyBuffers ? 1u : 0u;
  wire.forceSamplerTypeSpecConstants = cfg.forceSamplerTypeSpecConstants ? 1u : 0u;
  wire.extraFrontbuffer = cfg.extraFrontbuffer ? 1u : 0u;
  wire.asyncPresentDisplaySync = cfg.asyncPresentDisplaySync ? 1u : 0u;
  std::memcpy(wire.detectedAppProfileName, cfg.detectedAppProfileName,
              sizeof(wire.detectedAppProfileName));
  std::memcpy(wire.customDeviceDesc, cfg.customDeviceDesc, sizeof(wire.customDeviceDesc));
  std::memcpy(wire.customDriver, cfg.customDriver, sizeof(wire.customDriver));
  std::memcpy(wire.forceAspectRatio, cfg.forceAspectRatio, sizeof(wire.forceAspectRatio));
  std::memcpy(wire.exeBasename, cfg.exeBasename, sizeof(wire.exeBasename));
  wire.exeFileSize = cfg.exeFileSize;
  return wire;
}

void testFormatAndCaps() {
  const auto* a8r8g8b8 = findFormatInfo(Format::A8R8G8B8);
  check(a8r8g8b8 != nullptr, "A8R8G8B8 format info missing");
  checkEq(a8r8g8b8->backendFormat, BackendPixelFormat::BGRA8Unorm, "A8R8G8B8 backend format");
  checkEq(a8r8g8b8->support, FormatClass::Required, "A8R8G8B8 support class");
  checkEq(a8r8g8b8->bytesPerPixel, 4u, "A8R8G8B8 bytes per pixel");
  check(a8r8g8b8->renderTarget, "A8R8G8B8 should be renderable");

  const auto* l8 = findFormatInfo(Format::L8);
  check(l8 != nullptr, "L8 format info missing");
  check(!l8->renderTarget, "L8 must not be reported as a render target");

  const auto* a4r4g4b4 = findFormatInfo(Format::A4R4G4B4);
  check(a4r4g4b4 != nullptr, "A4R4G4B4 format info missing");
  check(!a4r4g4b4->renderTarget, "R29: A4R4G4B4 must not be reported as a render target");
  check(formatSupportsUsage(Format::A4R4G4B4, UsageTexture, BackendLimits{}),
        "R29: A4R4G4B4 must remain usable as a sampled texture");
  check(!formatSupportsUsage(Format::A4R4G4B4, UsageRenderTarget, BackendLimits{}),
        "R29: A4R4G4B4 must reject UsageRenderTarget");

  const auto* r8g8b8 = findFormatInfo(Format::R8G8B8);
  check(r8g8b8 != nullptr, "R8G8B8 format info missing");
  checkEq(r8g8b8->support, FormatClass::Unsupported, "R8G8B8 support class");

  const auto* dxt1 = findFormatInfo(Format::DXT1);
  check(dxt1 != nullptr, "DXT1 format info missing");
  checkEq(dxt1->backendFormat, BackendPixelFormat::BC1_RGBA, "DXT1 backend format");
  checkEq(dxmt9::convert::toPixelFormat(Format::DXT1, BackendLimits{}),
          dxmt9::metal_base::PixelFormat::BC1_RGBA, "DXT1 Metal format");
  checkEq(dxmt9::convert::toCullMode(static_cast<u32>(CullMode::Cw)),
          dxmt9::metal_base::CullMode::Front, "D3DCULL_CW culls clockwise front faces");
  checkEq(dxmt9::convert::toCullMode(static_cast<u32>(CullMode::Ccw)),
          dxmt9::metal_base::CullMode::Back, "D3DCULL_CCW culls counter-clockwise back faces");

  BackendLimits limits{};
  limits.maxTextureSize = 4096;
  limits.maxColorAttachments = 2;
  limits.maxAnisotropy = 8;
  limits.supportsBgr10A2 = false;
  limits.supportsDepth32FloatStencil8 = false;

  Factory factory(limits);
  checkEq(factory.adapterCount(), size_t{1}, "adapter count");
  checkEq(factory.caps(0).maxTextureWidth, 4096u, "max texture width");
  checkEq(factory.caps(0).maxTextureHeight, 4096u, "max texture height");
  checkEq(factory.caps(0).numSimultaneousRTs, 2u, "simultaneous RT count");
  checkEq(factory.caps(0).maxAnisotropy, 8u, "max anisotropy");

  checkEq(factory.checkDeviceType(0, DeviceType::Hal, Format::A8R8G8B8, Format::A8R8G8B8, true),
          D3D_OK, "HAL windowed device type");
  checkEq(factory.checkDeviceType(0, DeviceType::Hal, Format::A8R8G8B8, Format::A8R8G8B8, false),
          D3D_OK, "HAL fullscreen device type");
  checkEq(factory.checkDeviceType(0, DeviceType::Ref, Format::A8R8G8B8, Format::A8R8G8B8, true),
          D3DERR_NOTAVAILABLE, "non-HAL device type");
  const auto modes = factory.enumAdapterModes(0, Format::A8R8G8B8);
  check(!modes.empty(), "adapter modes");
  checkEq(modes.front().width, 640u, "first adapter mode width");
  checkEq(modes.front().height, 480u, "first adapter mode height");
  checkEq(modes.front().format, Format::A8R8G8B8, "first adapter mode format");
  const auto displayMode = factory.getAdapterDisplayMode(0);
  checkEq(displayMode.width, 1920u, "adapter display width");
  checkEq(displayMode.height, 1080u, "adapter display height");
  checkEq(displayMode.format, Format::A8R8G8B8, "adapter display format");
  const auto identifier = factory.getAdapterIdentifier(0);
  checkEq(identifier.description, std::string("NVIDIA GeForce GTX 480"), "adapter description");
  checkEq(identifier.monitor, 1u, "adapter monitor");
  checkEq(factory.getAdapterMonitor(0), 1u, "adapter monitor lookup");

  // specs/d3d9/gap_d3d9.md §C.7 — D3DCAPS9::AlphaCmpCaps must be sourced from the
  // dedicated alphaCmpCaps slot (not from alphaBlendCaps) and must
  // expose the standard D3D9 comparison set. Every Metal-capable GPU
  // supports all eight comparison ops.
  constexpr u32 kD3DPCMPCAPS_NEVER = 0x00000001u;
  constexpr u32 kD3DPCMPCAPS_LESS = 0x00000002u;
  constexpr u32 kD3DPCMPCAPS_EQUAL = 0x00000004u;
  constexpr u32 kD3DPCMPCAPS_LESSEQUAL = 0x00000008u;
  constexpr u32 kD3DPCMPCAPS_GREATER = 0x00000010u;
  constexpr u32 kD3DPCMPCAPS_NOTEQUAL = 0x00000020u;
  constexpr u32 kD3DPCMPCAPS_GREATEREQUAL = 0x00000040u;
  constexpr u32 kD3DPCMPCAPS_ALWAYS = 0x00000080u;
  constexpr u32 kAlphaCmpRequired = kD3DPCMPCAPS_NEVER | kD3DPCMPCAPS_LESS | kD3DPCMPCAPS_EQUAL |
                                    kD3DPCMPCAPS_LESSEQUAL | kD3DPCMPCAPS_GREATER |
                                    kD3DPCMPCAPS_NOTEQUAL | kD3DPCMPCAPS_GREATEREQUAL |
                                    kD3DPCMPCAPS_ALWAYS;
  const auto& caps0 = factory.caps(0);
  constexpr u32 kD3DPRASTERCAPS_DITHER = 0x00000001u;
  check((caps0.rasterCaps & kD3DPRASTERCAPS_DITHER) != 0u,
        "RasterCaps must advertise D3DPRASTERCAPS_DITHER for 16-bit Bayer dithering");
  constexpr u32 kD3DPTADDRESSCAPS_MIRRORONCE = 0x00000020u;
  check((caps0.textureAddressCaps & kD3DPTADDRESSCAPS_MIRRORONCE) != 0u &&
            (caps0.volumeTextureAddressCaps & kD3DPTADDRESSCAPS_MIRRORONCE) != 0u,
        "TextureAddressCaps must advertise D3DPTADDRESSCAPS_MIRRORONCE");
  // R-CAPS-9: PE cursor methods drive a Win32 color HCURSOR via
  // CreateIconIndirect / SetCursor / SetCursorPos, so D3DCURSORCAPS_COLOR
  // (0x1) is advertised while D3DCURSORCAPS_LOWRES remains clear.
  checkEq(caps0.cursorCaps, 0x00000001u,
          "CursorCaps must advertise D3DCURSORCAPS_COLOR for Win32 HCURSOR integration");
  checkEq(caps0.presentationIntervals, 0x80000000u | 0x00000001u | 0x00000002u,
          "PresentationIntervals must advertise IMMEDIATE | ONE | TWO matching PresentInterval");
  check(caps0.alphaCmpCaps != 0u,
        "AlphaCmpCaps must be non-zero (zero GUID-equivalent for legacy apps)");
  check((caps0.alphaCmpCaps & kAlphaCmpRequired) == kAlphaCmpRequired,
        "AlphaCmpCaps must expose the full eight-op comparison set");
  // Cross-check via the C ABI marshaller. fillCCaps populates both
  // the legacy alphaBlendCaps carrier slot and the dedicated
  // alphaCmpCaps slot; both must agree, and the dedicated slot is
  // the canonical source for D3DCAPS9::AlphaCmpCaps.
  D9CCaps cCaps{};
  dxmt9::d3d9::devicec::fillCCaps(caps0, &cCaps);
  checkEq(cCaps.cursorCaps, 0x00000001u,
          "fillCCaps must preserve D3DCURSORCAPS_COLOR cursor capability policy");
  checkEq(cCaps.alphaCmpCaps, caps0.alphaCmpCaps,
          "fillCCaps must mirror core::DeviceCaps::alphaCmpCaps into the "
          "dedicated D9CCaps::alphaCmpCaps slot (specs/d3d9/gap_d3d9.md §C.7 fix)");
  checkEq(cCaps.alphaBlendCaps, caps0.alphaCmpCaps,
          "fillCCaps must keep the legacy alphaBlendCaps carrier in sync "
          "for back-compat with older PE bridge reads");

  // specs/d3d9/gap_d3d9.md §C.9 — D3DADAPTER_IDENTIFIER9::DeviceIdentifier must be a
  // non-zero, byte-stable per-adapter GUID. Several legacy D3D9
  // titles refuse to launch when it's the zero GUID (they use it as
  // an installation fingerprint).
  bool anyNonZero = false;
  for (auto byte : identifier.deviceIdentifier) {
    if (byte != 0u) {
      anyNonZero = true;
      break;
    }
  }
  check(anyNonZero, "AdapterIdentifier::deviceIdentifier must not be the zero GUID");

  // Two consecutive calls must return byte-equal GUIDs (determinism
  // contract — used as an installation fingerprint).
  const auto identifier2 = factory.getAdapterIdentifier(0);
  checkEq(identifier2.deviceIdentifier == identifier.deviceIdentifier, true,
          "AdapterIdentifier::deviceIdentifier must be byte-stable across "
          "consecutive GetAdapterIdentifier calls");

  // WHQL level intentionally stays 0 — Apple Silicon GPUs are not
  // WHQL-certified, which the D3D9 spec allows.
  checkEq(identifier.whqlLevel, 0u, "AdapterIdentifier::whqlLevel stays 0 on Apple Silicon");

  checkEq(factory.checkDeviceFormat(0, Format::A8R8G8B8, UsageTexture), D3D_OK,
          "A8R8G8B8 texture support");
  checkEq(factory.checkDeviceFormat(0, Format::A16B16G16R16F,
                                    UsageTexture | UsageRenderTarget | UsageAutoGenMipmap),
          D3D_OK, "RGBA16Float render-target AUTOGEN support");
  checkEq(factory.checkDeviceFormat(0, Format::DXT1, UsageTexture | UsageAutoGenMipmap),
          D3DOK_NOAUTOGEN, "compressed AUTOGEN reports D3DOK_NOAUTOGEN (A37)");
  checkEq(factory.checkDeviceFormat(0, Format::DXT1, UsageRenderTarget | UsageAutoGenMipmap),
          D3DERR_NOTAVAILABLE, "compressed render-target AUTOGEN remains unavailable");
  checkEq(factory.checkDeviceFormat(0, Format::D24S8, UsageTexture | UsageAutoGenMipmap),
          D3DOK_NOAUTOGEN, "depth AUTOGEN reports D3DOK_NOAUTOGEN (A37)");
  checkEq(factory.checkDeviceFormat(0, Format::A32B32G32R32F, UsageTexture | UsageAutoGenMipmap),
          D3DOK_NOAUTOGEN, "non-filterable 32-bit float AUTOGEN reports D3DOK_NOAUTOGEN (A37)");
  checkEq(factory.checkDeviceFormat(0, Format::YV12, UsageTexture | UsageAutoGenMipmap),
          D3DERR_NOTAVAILABLE, "YUV AUTOGEN remains unavailable");
  checkEq(factory.checkDeviceFormat(0, Format::L8, UsageRenderTarget), D3DERR_NOTAVAILABLE,
          "L8 render-target support");
  checkEq(factory.checkDeviceFormat(0, Format::A8R8G8B8,
                                    UsageRenderTarget | UsageQueryPostPixelShaderBlending),
          D3D_OK, "A8R8G8B8 post-pixel blending query support");
  checkEq(factory.checkDeviceFormat(0, Format::R32F,
                                    UsageRenderTarget | UsageQueryPostPixelShaderBlending),
          D3D_OK, "R32F post-pixel blending query support");
  checkEq(factory.checkDeviceFormat(0, Format::G32R32F,
                                    UsageRenderTarget | UsageQueryPostPixelShaderBlending),
          D3DERR_NOTAVAILABLE, "G32R32F post-pixel blending query is unavailable");
  check((dxmt9::d3d9::devicec::checkDeviceFormatUsageFromD3D(0x00080000u) &
         UsageQueryPostPixelShaderBlending) != 0u,
        "D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING reaches CheckDeviceFormat core usage");
  checkEq(factory.checkDeviceFormat(0, Format::A2R10G10B10, UsageTexture), D3DERR_NOTAVAILABLE,
          "A2R10G10B10 BGR10A2 support gate");
  checkEq(factory.checkDeviceFormat(0, Format::A2B10G10R10, UsageTexture), D3D_OK,
          "A2B10G10R10 maps to required RGB10A2Unorm");
  checkEq(factory.checkDeviceFormat(1, Format::A8R8G8B8, UsageTexture), D3DERR_INVALIDCALL,
          "invalid adapter index");
  checkEq(factory.checkDeviceMultiSampleType(0, Format::A8R8G8B8, MultiSampleType::Four), D3D_OK,
          "4x MSAA support");
  checkEq(factory.checkDeviceMultiSampleType(0, Format::A8R8G8B8, MultiSampleType::Eight),
          D3DERR_NOTAVAILABLE, "8x MSAA support");
}

void testSigned3DcAndUnsupportedFormatCaps() {
  BackendLimits limits{};
  limits.supportsBgr10A2 = true;
  limits.supportsDepth24Stencil8 = true;
  limits.supportsDepth32FloatStencil8 = true;
  Factory factory(limits);

  const auto* v8u8 = findFormatInfo(Format::V8U8);
  check(v8u8 != nullptr, "V8U8 format info missing");
  checkEq(v8u8->backendFormat, BackendPixelFormat::RG8Snorm, "V8U8 backend format");
  checkEq(v8u8->support, FormatClass::Required, "V8U8 support class");
  checkEq(v8u8->bytesPerPixel, 2u, "V8U8 bytes per pixel");
  checkEq(dxmt9::convert::toPixelFormat(Format::V8U8, limits),
          dxmt9::metal_base::PixelFormat::RG8Snorm, "V8U8 Metal signed-normal pixel format");
  checkEq(factory.checkDeviceFormat(0, Format::V8U8, UsageTexture), D3D_OK, "V8U8 texture caps");

  const auto* q8w8v8u8 = findFormatInfo(Format::Q8W8V8U8);
  check(q8w8v8u8 != nullptr, "Q8W8V8U8 format info missing");
  checkEq(q8w8v8u8->backendFormat, BackendPixelFormat::RGBA8Snorm, "Q8W8V8U8 backend format");
  checkEq(q8w8v8u8->bytesPerPixel, 4u, "Q8W8V8U8 bytes per pixel");
  checkEq(dxmt9::convert::toPixelFormat(Format::Q8W8V8U8, limits),
          dxmt9::metal_base::PixelFormat::RGBA8Snorm, "Q8W8V8U8 Metal signed-normal pixel format");

  const auto* v16u16 = findFormatInfo(Format::V16U16);
  check(v16u16 != nullptr, "V16U16 format info missing");
  checkEq(v16u16->backendFormat, BackendPixelFormat::RG16Snorm, "V16U16 backend format");
  checkEq(v16u16->bytesPerPixel, 4u, "V16U16 bytes per pixel");
  checkEq(dxmt9::convert::toPixelFormat(Format::V16U16, limits),
          dxmt9::metal_base::PixelFormat::RG16Snorm, "V16U16 Metal signed-normal pixel format");

  const auto* ati2 = findFormatInfo(Format::ATI2);
  check(ati2 != nullptr, "ATI2 format info missing");
  checkEq(ati2->backendFormat, BackendPixelFormat::BC5_RGUnorm, "ATI2 backend format");
  checkEq(dxmt9::d3d9::devicec::fmtFromD3D(843666497u), Format::ATI2,
          "ATI2 FOURCC maps to core format");
  checkEq(dxmt9::d3d9::devicec::fmtToD3D(Format::BC5), 843666497u, "BC5 maps to ATI2 D3D FOURCC");
  checkEq(dxmt9::convert::toPixelFormat(Format::ATI2, limits),
          dxmt9::metal_base::PixelFormat::BC5_RGUnorm, "ATI2 Metal BC5 pixel format");
  checkEq(formatBlockBytes(Format::ATI2), 16u, "ATI2 block bytes");
  checkEq(formatRowPitch(Format::ATI2, 5u), 32u, "ATI2 row pitch rounds to 4-wide blocks");
  checkEq(formatByteSize(Format::ATI2, 5u, 7u), std::size_t{64},
          "ATI2 byte size rounds to 4x4 blocks");
  checkEq(factory.checkDeviceFormat(0, Format::ATI2, UsageTexture), D3D_OK, "ATI2 texture caps");
  checkEq(factory.checkDeviceFormat(0, Format::ATI2, UsageRenderTarget), D3DERR_NOTAVAILABLE,
          "ATI2 render-target caps rejected");

  const auto* cxv8u8 = findFormatInfo(Format::CxV8U8);
  check(cxv8u8 != nullptr, "CxV8U8 format info missing");
  checkEq(cxv8u8->support, FormatClass::Required, "CxV8U8 supported format class");
  checkEq(cxv8u8->backendFormat, BackendPixelFormat::RGBA16Float, "CxV8U8 expands to RGBA16Float");
  checkEq(dxmt9::d3d9::devicec::fmtFromD3D(117u), Format::CxV8U8,
          "CxV8U8 D3DFORMAT maps to core Format::CxV8U8");
  checkEq(factory.checkDeviceFormat(0, Format::CxV8U8, UsageTexture), D3D_OK,
          "CxV8U8 texture caps accepted");
  for (const auto [d3dFmt, coreFmt, metalFmt] :
       std::array<std::tuple<u32, Format, dxmt9::metal_base::PixelFormat>, 4>{{
           {30u, Format::X4R4G4B4, dxmt9::metal_base::PixelFormat::ABGR4Unorm},
           {52u, Format::A4L4, dxmt9::metal_base::PixelFormat::RG8Unorm},
           {61u, Format::L6V5U5, dxmt9::metal_base::PixelFormat::RGBA16Float},
           {62u, Format::X8L8V8U8, dxmt9::metal_base::PixelFormat::RGBA16Float},
       }}) {
    checkEq(dxmt9::d3d9::devicec::fmtFromD3D(d3dFmt), coreFmt, "legacy D3DFORMAT -> core");
    checkEq(dxmt9::d3d9::devicec::fmtToD3D(coreFmt), d3dFmt, "legacy core -> D3DFORMAT");
    checkEq(dxmt9::convert::toPixelFormat(coreFmt, BackendLimits{}), metalFmt,
            "legacy format Metal backing");
    checkEq(factory.checkDeviceFormat(0, coreFmt, UsageTexture), D3D_OK,
            "legacy texture caps accepted");
    checkEq(factory.checkDeviceFormat(0, coreFmt, UsageRenderTarget), D3DERR_NOTAVAILABLE,
            "legacy texture format rejects RenderTarget");
  }
  checkEq(factory.checkDeviceFormat(0, Format::Unknown, UsageTexture), D3DERR_NOTAVAILABLE,
          "unknown/null-like format caps rejected");
}

void testVendorDepthPseudoFormats() {
  // specs/d3d9/gap_d3d9.md §C.5 — DF16/DF24 are vendor depth-as-texture pseudo-
  // formats (FOURCC 'DF16'/'DF24'), handled exactly like INTZ: a
  // depth-stencil texture that is also sampleable. They previously fell
  // through fmtFromD3D to Format::Unknown -> NOTAVAILABLE.
  //
  // FOURCC bytes (little-endian, matching the INTZ literal convention):
  //   'DF16' = 'D'|'F'<<8|'1'<<16|'6'<<24 = 0x36314644 = 909198916
  //   'DF24' = 'D'|'F'<<8|'2'<<16|'4'<<24 = 0x34324644 = 875710020
  constexpr u32 kD3DFmtDF16 = 909198916u;  // 0x36314644
  constexpr u32 kD3DFmtDF24 = 875710020u;  // 0x34324644

  checkEq(dxmt9::d3d9::devicec::fmtFromD3D(kD3DFmtDF16), Format::DF16,
          "DF16 FOURCC maps to core Format::DF16");
  checkEq(dxmt9::d3d9::devicec::fmtFromD3D(kD3DFmtDF24), Format::DF24,
          "DF24 FOURCC maps to core Format::DF24");
  checkEq(dxmt9::d3d9::devicec::fmtToD3D(Format::DF16), kD3DFmtDF16,
          "DF16 core format round-trips back to FOURCC");
  checkEq(dxmt9::d3d9::devicec::fmtToD3D(Format::DF24), kD3DFmtDF24,
          "DF24 core format round-trips back to FOURCC");

  // Mirror INTZ's format-table shape: sampleable depth-stencil texture,
  // not a color render target.
  const auto* df16 = findFormatInfo(Format::DF16);
  check(df16 != nullptr, "DF16 format info missing");
  if (df16 != nullptr) {
    check(df16->depthStencil, "DF16 is a depth-stencil format");
    check(!df16->renderTarget, "DF16 is not a color render target");
    checkEq(df16->backendFormat, BackendPixelFormat::Depth16Unorm,
            "DF16 backend pixel format is Depth16Unorm");
  }
  const auto* df24 = findFormatInfo(Format::DF24);
  check(df24 != nullptr, "DF24 format info missing");
  if (df24 != nullptr) {
    check(df24->depthStencil, "DF24 is a depth-stencil format");
    check(!df24->renderTarget, "DF24 is not a color render target");
    checkEq(df24->backendFormat, BackendPixelFormat::Depth32Float,
            "DF24 backend pixel format is Depth32Float");
  }

  // CheckDeviceFormat: NVIDIA (0x10de default) rejects ATI DF16/DF24 (matching
  // D9VK `m_dfSupport = !isNvidia`), while non-NVIDIA adapters (e.g. AMD 0x1002)
  // advertise DF16/DF24 for depth-stencil usage and reject color render-target usage.
  BackendLimits limits{};
  limits.supportsDepth24Stencil8 = true;
  limits.supportsDepth32FloatStencil8 = true;
  {
    Factory nvFactory(limits);
    checkEq(nvFactory.checkDeviceFormat(0, Format::DF16, UsageDepthStencil), D3DERR_NOTAVAILABLE,
            "NVIDIA default adapter rejects ATI DF16");
    checkEq(nvFactory.checkDeviceFormat(0, Format::DF24, UsageDepthStencil), D3DERR_NOTAVAILABLE,
            "NVIDIA default adapter rejects ATI DF24");
    checkEq(nvFactory.checkDeviceFormat(0, Format::D24X8, UsageDepthStencil), D3D_OK,
            "NVIDIA default adapter supports D24X8 hardware shadow map");
    checkEq(nvFactory.checkDeviceFormat(0, Format::D24S8, UsageDepthStencil), D3D_OK,
            "NVIDIA default adapter supports D24S8 hardware shadow map");
  }
  {
    const auto savedCfg = dxmt9::util::runtimeConfig();
    const auto amdCfg = dxmt9::util::parseRuntimeConfig(
        "", "", "", [](std::string_view name) -> std::optional<std::string> {
          if (name == "DXMT9_ADAPTER_VENDOR_ID") return std::string("0x1002");
          return std::nullopt;
        });
    const auto amdWire = toWireRuntimeConfig(amdCfg);
    checkEq(dxmt9c_set_runtime_config(&amdWire), 0, "dxmt9c_set_runtime_config(AMD) succeeded");
    dxmt9::util::setProcessRuntimeConfig(amdCfg);
    Factory amdFactory(limits);
    checkEq(amdFactory.checkDeviceFormat(0, Format::DF16, UsageDepthStencil), D3D_OK,
            "AMD adapter advertises DF16 depth-stencil texture support");
    checkEq(amdFactory.checkDeviceFormat(0, Format::DF24, UsageDepthStencil), D3D_OK,
            "AMD adapter advertises DF24 depth-stencil texture support");
    checkEq(amdFactory.checkDeviceFormat(0, Format::DF16, UsageRenderTarget), D3DERR_NOTAVAILABLE,
            "DF16 color render-target usage rejected");
    checkEq(amdFactory.checkDeviceFormat(0, Format::DF24, UsageRenderTarget), D3DERR_NOTAVAILABLE,
            "DF24 color render-target usage rejected");
    // A31: DF16/DF24 are single-sample depth textures only.
    checkEq(amdFactory.checkDeviceMultiSampleType(0, Format::DF16, MultiSampleType::Two),
            D3DERR_NOTAVAILABLE, "DF16 rejects 2x MSAA");
    checkEq(amdFactory.checkDeviceMultiSampleType(0, Format::DF16, MultiSampleType::Four),
            D3DERR_NOTAVAILABLE, "DF16 rejects 4x MSAA");
    checkEq(amdFactory.checkDeviceMultiSampleType(0, Format::DF24, MultiSampleType::Two),
            D3DERR_NOTAVAILABLE, "DF24 rejects 2x MSAA");
    checkEq(amdFactory.checkDeviceMultiSampleType(0, Format::DF24, MultiSampleType::Four),
            D3DERR_NOTAVAILABLE, "DF24 rejects 4x MSAA");

    const auto amdNoDfCfg =
        dxmt9::util::parseRuntimeConfig("d3d9.supportDFFormats = False\n", "", "",
                                        [](std::string_view name) -> std::optional<std::string> {
                                          if (name == "DXMT9_ADAPTER_VENDOR_ID")
                                            return std::string("0x1002");
                                          return std::nullopt;
                                        });
    check(!amdNoDfCfg.supportDFFormats, "d3d9.supportDFFormats = False parsed");
    const auto amdNoDfWire = toWireRuntimeConfig(amdNoDfCfg);
    checkEq(dxmt9c_set_runtime_config(&amdNoDfWire), 0,
            "dxmt9c_set_runtime_config(AMD no-DF) succeeded");
    dxmt9::util::setProcessRuntimeConfig(amdNoDfCfg);
    checkEq(amdFactory.checkDeviceFormat(0, Format::DF16, UsageDepthStencil), D3DERR_NOTAVAILABLE,
            "d3d9.supportDFFormats=False hides DF16 on AMD adapter");
    checkEq(amdFactory.checkDeviceFormat(0, Format::DF24, UsageDepthStencil), D3DERR_NOTAVAILABLE,
            "d3d9.supportDFFormats=False hides DF24 on AMD adapter");

    const auto savedWire = toWireRuntimeConfig(savedCfg);
    checkEq(dxmt9c_set_runtime_config(&savedWire), 0,
            "dxmt9c_set_runtime_config(restore) succeeded");
    dxmt9::util::setProcessRuntimeConfig(savedCfg);
  }
}

void testD32LockableAndQ16W16V16U16Formats() {
  // specs/d3d9/gap_d3d9.md §C.12 #7 — D3DFMT_D32_LOCKABLE (code 84) and
  // D3DFMT_Q16W16V16U16 (code 110) previously fell through fmtFromD3D to
  // Format::Unknown -> NOTAVAILABLE. D32_LOCKABLE mirrors the existing
  // D32F_LOCKABLE (lockable 32-bit depth; Metal has no 32-bit-int depth so
  // both target Depth32Float). Q16W16V16U16 is a 4x16-bit SIGNED normalized
  // color format mirroring the existing (unsigned) A16B16G16R16, but mapped
  // to the signed Metal pixel format RGBA16Snorm.
  constexpr u32 kD3DFmtD32Lockable = 84u;
  constexpr u32 kD3DFmtQ16W16V16U16 = 110u;

  checkEq(dxmt9::d3d9::devicec::fmtFromD3D(kD3DFmtD32Lockable), Format::D32_LOCKABLE,
          "D32_LOCKABLE code 84 maps to Format::D32_LOCKABLE");
  checkEq(dxmt9::d3d9::devicec::fmtFromD3D(kD3DFmtQ16W16V16U16), Format::Q16W16V16U16,
          "Q16W16V16U16 code 110 maps to Format::Q16W16V16U16");
  checkEq(dxmt9::d3d9::devicec::fmtToD3D(Format::D32_LOCKABLE), kD3DFmtD32Lockable,
          "D32_LOCKABLE round-trips back to code 84");
  checkEq(dxmt9::d3d9::devicec::fmtToD3D(Format::Q16W16V16U16), kD3DFmtQ16W16V16U16,
          "Q16W16V16U16 round-trips back to code 110");

  // D32_LOCKABLE: depth-stencil, lockable, not a color render target.
  // Mirrors D32F_LOCKABLE onto Depth32Float (Metal has no 32-bit-int depth).
  const auto* d32l = findFormatInfo(Format::D32_LOCKABLE);
  check(d32l != nullptr, "D32_LOCKABLE format info missing");
  if (d32l != nullptr) {
    check(d32l->depthStencil, "D32_LOCKABLE is a depth-stencil format");
    check(!d32l->renderTarget, "D32_LOCKABLE is not a color render target");
    check(d32l->lockable, "D32_LOCKABLE is lockable");
    checkEq(d32l->bytesPerPixel, 4u, "D32_LOCKABLE is 4 bytes per pixel");
    checkEq(d32l->backendFormat, BackendPixelFormat::Depth32Float,
            "D32_LOCKABLE backend pixel format mirrors D32F_LOCKABLE's Depth32Float");
  }

  // Q16W16V16U16: 4x16-bit signed normalized color, lockable, 8 bpp.
  const auto* q16 = findFormatInfo(Format::Q16W16V16U16);
  check(q16 != nullptr, "Q16W16V16U16 format info missing");
  if (q16 != nullptr) {
    check(!q16->depthStencil, "Q16W16V16U16 is a color format, not depth-stencil");
    check(q16->lockable, "Q16W16V16U16 is lockable");
    checkEq(q16->bytesPerPixel, 8u, "Q16W16V16U16 is 8 bytes per pixel");
    checkEq(q16->backendFormat, BackendPixelFormat::RGBA16Snorm,
            "Q16W16V16U16 backend pixel format is the signed RGBA16Snorm");
  }

  // Runtime Metal pixel-format mapping.
  checkEq(dxmt9::convert::toPixelFormat(Format::D32_LOCKABLE, BackendLimits{}),
          dxmt9::metal_base::PixelFormat::Depth32Float,
          "D32_LOCKABLE -> Depth32Float Metal format");
  checkEq(dxmt9::convert::toPixelFormat(Format::Q16W16V16U16, BackendLimits{}),
          dxmt9::metal_base::PixelFormat::RGBA16Snorm, "Q16W16V16U16 -> RGBA16Snorm Metal format");

  // Depth aspect: D32_LOCKABLE has a depth aspect; Q16W16V16U16 does not.
  check(dxmt9::convert::formatHasDepthAspect(Format::D32_LOCKABLE),
        "D32_LOCKABLE has a depth aspect");
  check(!dxmt9::convert::formatHasDepthAspect(Format::Q16W16V16U16),
        "Q16W16V16U16 has no depth aspect");

  // CheckDeviceFormat outcomes mirror the analogs: D32_LOCKABLE accepts
  // depth-stencil usage like D32F_LOCKABLE; Q16W16V16U16 is a sampleable
  // color texture and rejects depth-stencil usage.
  BackendLimits limits{};
  limits.supportsDepth24Stencil8 = true;
  limits.supportsDepth32FloatStencil8 = true;
  Factory factory(limits);
  checkEq(factory.checkDeviceFormat(0, Format::D32_LOCKABLE, UsageDepthStencil), D3D_OK,
          "D32_LOCKABLE depth-stencil texture support");
  checkEq(factory.checkDeviceFormat(0, Format::D32_LOCKABLE, UsageTexture), D3D_OK,
          "D32_LOCKABLE texture usage support");
  checkEq(factory.checkDeviceFormat(0, Format::Q16W16V16U16, UsageTexture), D3D_OK,
          "Q16W16V16U16 texture usage support");
  checkEq(factory.checkDeviceFormat(0, Format::Q16W16V16U16, UsageDepthStencil),
          D3DERR_NOTAVAILABLE, "Q16W16V16U16 depth-stencil usage rejected");
}

void testMetalDepthBiasConversion() {
  constexpr float kShadowBias = 0.00045f;
  checkNear(dxmt9::convert::toMetalDepthBiasConstant(kShadowBias, Format::D16,
                                                     dxmt9::metal_base::PixelFormat::Depth16Unorm),
            kShadowBias * 65536.0f, 0.001f, "D16 normalized depth bias converts to Metal units");
  checkNear(dxmt9::convert::toMetalDepthBiasConstant(
                kShadowBias, Format::D24S8, dxmt9::metal_base::PixelFormat::Depth24Unorm_Stencil8),
            kShadowBias * 16777216.0f, 0.01f, "D24 normalized depth bias converts to Metal units");
  checkNear(dxmt9::convert::toMetalDepthBiasConstant(
                kShadowBias, Format::D32F_LOCKABLE,
                dxmt9::metal_base::PixelFormat::Depth32Float_Stencil8),
            kShadowBias * 8388608.0f, 0.01f, "D32F normalized depth bias converts to Metal units");
  checkNear(dxmt9::convert::toMetalDepthBiasConstant(-kShadowBias, Format::D32F_LOCKABLE,
                                                     dxmt9::metal_base::PixelFormat::Depth32Float),
            -kShadowBias * 8388608.0f, 0.01f, "negative normalized depth bias preserves its sign");
  checkNear(dxmt9::convert::toMetalDepthBiasConstant(kShadowBias, Format::DF24,
                                                     dxmt9::metal_base::PixelFormat::Depth32Float),
            kShadowBias * 16777216.0f, 0.01f,
            "DF24 keeps logical 24-bit bias units on Depth32Float backing");
  checkNear(dxmt9::convert::toMetalDepthBiasConstant(kShadowBias, Format::D32,
                                                     dxmt9::metal_base::PixelFormat::Depth32Float),
            kShadowBias * 16777216.0f, 0.01f,
            "D32 keeps fixed-point bias units on Depth32Float backing");
  checkNear(dxmt9::convert::toMetalDepthBiasConstant(kShadowBias, Format::D24X8,
                                                     dxmt9::metal_base::PixelFormat::Depth32Float),
            kShadowBias * 16777216.0f, 0.01f,
            "D24X8 keeps logical 24-bit bias units on Depth32Float backing");
  checkEq(dxmt9::convert::toMetalDepthBiasConstant(kShadowBias, Format::A8R8G8B8,
                                                   dxmt9::metal_base::PixelFormat::BGRA8Unorm),
          0.0f, "non-depth formats reject depth bias conversion");
}

void testFourccPseudoFormatClassification() {
  // specs/d3d9/formats/requirements.md R-FORMAT-11..14 — classification of
  // five vendor FOURCC pseudo-formats. CLASSIFICATION ONLY: the runtime
  // behaviour (RESZ depth resolve, NULL colorless pass, ATOC
  // alpha-to-coverage render state) is wired by separate follow-up agents.
  //
  // FOURCC bytes (little-endian, matching the INTZ literal convention
  //   value = c0 | c1<<8 | c2<<16 | c3<<24):
  //   'RESZ' = 'R'|'E'<<8|'S'<<16|'Z'<<24 = 0x5A534552 = 1515406674
  //   'NULL' = 'N'|'U'<<8|'L'<<16|'L'<<24 = 0x4C4C554E = 1280070990
  //   'ATOC' = 'A'|'T'<<8|'O'<<16|'C'<<24 = 0x434F5441 = 1129272385
  //   'NVDB' = 'N'|'V'<<8|'D'<<16|'B'<<24 = 0x4244564E = 1111774798
  //   'RAWZ' = 'R'|'A'<<8|'W'<<16|'Z'<<24 = 0x5A574152 = 1515667794
  constexpr u32 kD3DFmtResz = 1515406674u;  // 0x5A534552
  constexpr u32 kD3DFmtNull = 1280070990u;  // 0x4C4C554E
  constexpr u32 kD3DFmtAtoc = 1129272385u;  // 0x434F5441
  constexpr u32 kD3DFmtNvdb = 1111774798u;  // 0x4244564E
  constexpr u32 kD3DFmtRawz = 1515667794u;  // 0x5A574152

  // fmtFromD3D / fmtToD3D round-trips.
  checkEq(dxmt9::d3d9::devicec::fmtFromD3D(kD3DFmtResz), Format::Resz,
          "RESZ FOURCC maps to core Format::Resz");
  checkEq(dxmt9::d3d9::devicec::fmtFromD3D(kD3DFmtNull), Format::NullRt,
          "NULL FOURCC maps to core Format::NullRt");
  checkEq(dxmt9::d3d9::devicec::fmtFromD3D(kD3DFmtAtoc), Format::Atoc,
          "ATOC FOURCC maps to core Format::Atoc");
  checkEq(dxmt9::d3d9::devicec::fmtFromD3D(kD3DFmtNvdb), Format::Nvdb,
          "NVDB FOURCC maps to core Format::Nvdb");
  checkEq(dxmt9::d3d9::devicec::fmtFromD3D(kD3DFmtRawz), Format::Rawz,
          "RAWZ FOURCC maps to core Format::Rawz");
  checkEq(dxmt9::d3d9::devicec::fmtToD3D(Format::Resz), kD3DFmtResz,
          "RESZ core format round-trips back to FOURCC");
  checkEq(dxmt9::d3d9::devicec::fmtToD3D(Format::NullRt), kD3DFmtNull,
          "NULL core format round-trips back to FOURCC");
  checkEq(dxmt9::d3d9::devicec::fmtToD3D(Format::Atoc), kD3DFmtAtoc,
          "ATOC core format round-trips back to FOURCC");
  checkEq(dxmt9::d3d9::devicec::fmtToD3D(Format::Nvdb), kD3DFmtNvdb,
          "NVDB core format round-trips back to FOURCC");
  checkEq(dxmt9::d3d9::devicec::fmtToD3D(Format::Rawz), kD3DFmtRawz,
          "RAWZ core format round-trips back to FOURCC");

  // R-FORMAT-12: NULL is a render-target-capable classification (no real
  // color storage; colorless-pass behaviour deferred to a follow-up agent).
  const auto* nullRt = findFormatInfo(Format::NullRt);
  check(nullRt != nullptr, "NULL format info missing");
  if (nullRt != nullptr) {
    check(nullRt->renderTarget, "NULL is render-target capable");
    check(!nullRt->depthStencil, "NULL is not a depth-stencil format");
    check(!nullRt->compressed, "NULL is not compressed");
  }

  // R-FORMAT-14 + RAWZ: explicitly classified Unsupported so they cannot
  // slip through as ordinary color formats (R-FORMAT-7). No Metal mapping.
  const auto* nvdb = findFormatInfo(Format::Nvdb);
  check(nvdb != nullptr, "NVDB format info missing");
  if (nvdb != nullptr) {
    checkEq(nvdb->support, FormatClass::Unsupported, "NVDB is Unsupported");
    checkEq(nvdb->backendFormat, BackendPixelFormat::Unknown, "NVDB has no Metal pixel format");
  }
  const auto* rawz = findFormatInfo(Format::Rawz);
  check(rawz != nullptr, "RAWZ format info missing");
  if (rawz != nullptr) {
    checkEq(rawz->support, FormatClass::Unsupported, "RAWZ is Unsupported");
    checkEq(rawz->backendFormat, BackendPixelFormat::Unknown, "RAWZ has no Metal pixel format");
  }

  BackendLimits limits{};
  limits.supportsDepth24Stencil8 = true;
  limits.supportsDepth32FloatStencil8 = true;
  Factory factory(limits);

  // R-FORMAT-12: CheckDeviceFormat(NULL, RENDERTARGET) -> D3D_OK,
  // R-VERIF-35.2: NULL sentinel must reject AutoGenMipmap and PostPixelShaderBlending.
  checkEq(factory.checkDeviceFormat(0, Format::NullRt, UsageRenderTarget), D3D_OK,
          "NULL render-target usage supported");
  checkEq(factory.checkDeviceFormat(0, Format::NullRt, UsageAutoGenMipmap), D3DERR_NOTAVAILABLE,
          "NULL sentinel must reject AutoGenMipmap");
  checkEq(factory.checkDeviceFormat(0, Format::NullRt, UsageQueryPostPixelShaderBlending),
          D3DERR_NOTAVAILABLE, "NULL sentinel must reject PostPixelShaderBlending");

  // R-FORMAT-11: CheckDeviceFormat(RESZ) -> D3DERR_NOTAVAILABLE. RESZ is a
  // write-only MSAA-depth-resolve trigger (the D3DRS_POINTSIZE sentinel), NOT
  // a queryable/creatable surface, so the cap query must report no support
  // (Wine vendor_policy_resz_caps). The resolve trigger path is separate and
  // does not consult CheckDeviceFormat.
  checkEq(factory.checkDeviceFormat(0, Format::Resz, 0u), D3DERR_NOTAVAILABLE,
          "RESZ CheckDeviceFormat reports NOTAVAILABLE");

  // R-FORMAT-13: CheckDeviceFormat(ATOC) -> D3D_OK consistently. ATOC is a
  // render-state hack surfaced as a creatable-looking FOURCC; classification
  // reports support, the alpha-to-coverage behaviour is a follow-up agent.
  checkEq(factory.checkDeviceFormat(0, Format::Atoc, 0u), D3D_OK, "ATOC usage supported");

  // R-FORMAT-14 + RAWZ: both probes report NOTAVAILABLE for any usage.
  checkEq(factory.checkDeviceFormat(0, Format::Nvdb, 0u), D3DERR_NOTAVAILABLE,
          "NVDB reports NOTAVAILABLE");
  checkEq(factory.checkDeviceFormat(0, Format::Rawz, 0u), D3DERR_NOTAVAILABLE,
          "RAWZ reports NOTAVAILABLE");
  checkEq(factory.checkDeviceFormat(0, Format::Nvdb, UsageTexture), D3DERR_NOTAVAILABLE,
          "NVDB texture usage rejected");
  checkEq(factory.checkDeviceFormat(0, Format::Rawz, UsageTexture), D3DERR_NOTAVAILABLE,
          "RAWZ texture usage rejected");
}

void testHelpers() {
  const Viewport viewport{0, 0, 800, 600, 0.0f, 1.0f};
  const auto fixup = halfPixelFixup(viewport);
  checkNear(fixup[0], 1.0f / 800.0f, 1.0e-6f, "half-pixel X fixup");
  checkNear(fixup[1], -1.0f / 600.0f, 1.0e-6f, "half-pixel Y fixup");

  const auto zeroFixup = halfPixelFixup(Viewport{});
  checkEq(zeroFixup[0], 0.0f, "zero viewport X fixup");
  checkEq(zeroFixup[1], 0.0f, "zero viewport Y fixup");

  const std::vector<u8> upload{0x22, 0x33, 0x44, 0x55};
  const auto converted = convertTextureUpload(Format::A8R8G8B8, 1, 1, upload);
  checkBytes(std::span<const u8>(converted.data(), converted.size()),
             std::span<const u8>(upload.data(), upload.size()), "texture upload conversion");

  check(hashString("dxmt9") != 0, "hashString should not be zero");
}

void testDeviceCPresentIntervalMapping() {
  constexpr u32 kD3DPRESENT_INTERVAL_DEFAULT = 0x00000000u;
  constexpr u32 kD3DPRESENT_INTERVAL_ONE = 0x00000001u;
  constexpr u32 kD3DPRESENT_INTERVAL_TWO = 0x00000002u;
  constexpr u32 kD3DPRESENT_INTERVAL_IMMEDIATE = 0x80000000u;

  using dxmt9::d3d9::devicec::presentIntervalFromD3D;
  using dxmt9::d3d9::devicec::presentIntervalToD3D;

  checkEq(presentIntervalFromD3D(kD3DPRESENT_INTERVAL_DEFAULT), PresentInterval::Default,
          "default present interval bridge");
  checkEq(presentIntervalFromD3D(kD3DPRESENT_INTERVAL_ONE), PresentInterval::Default,
          "one present interval bridge");
  checkEq(presentIntervalFromD3D(kD3DPRESENT_INTERVAL_TWO), PresentInterval::Two,
          "two present interval bridge");
  checkEq(presentIntervalFromD3D(kD3DPRESENT_INTERVAL_IMMEDIATE), PresentInterval::Immediate,
          "immediate present interval bridge");

  checkEq(presentIntervalToD3D(PresentInterval::Immediate), kD3DPRESENT_INTERVAL_IMMEDIATE,
          "immediate present interval bridge return");
  checkEq(presentIntervalToD3D(PresentInterval::Default), kD3DPRESENT_INTERVAL_ONE,
          "default present interval bridge return");
  checkEq(presentIntervalToD3D(PresentInterval::Two), kD3DPRESENT_INTERVAL_TWO,
          "two present interval bridge return");

  D9CPresentParams cParams{};
  cParams.presentationInterval = kD3DPRESENT_INTERVAL_IMMEDIATE;
  checkEq(dxmt9::d3d9::devicec::ppFromC(cParams).presentationInterval, PresentInterval::Immediate,
          "present params preserve immediate interval");

  // specs/d3d9/gap_d3d9.md C.12: MultiSampleQuality / Flags / FullScreen_RefreshRateInHz must
  // propagate from the C ABI struct into core::PresentParameters via ppFromC.
  D9CPresentParams cMs{};
  cMs.multiSampleQuality = 3u;
  cMs.flags = 0x800u;  // D3DPRESENTFLAG_LOCKABLE_BACKBUFFER
  cMs.fullScreenRefreshRateHz = 60u;
  auto pMs = dxmt9::d3d9::devicec::ppFromC(cMs);
  checkEq(pMs.multiSampleQuality, 3u, "present params copy multiSampleQuality");
  checkEq(pMs.flags, 0x800u, "present params copy flags");
  checkEq(pMs.fullScreenRefreshRateInHz, 60u, "present params copy fullscreen refresh rate");
}

}  // namespace

int main() {
  try {
    testFormatAndCaps();
    testSigned3DcAndUnsupportedFormatCaps();
    testVendorDepthPseudoFormats();
    testD32LockableAndQ16W16V16U16Formats();
    testMetalDepthBiasConversion();
    testFourccPseudoFormatClassification();
    testHelpers();
    testDeviceCPresentIntervalMapping();
  } catch (const TestFailure& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  } catch (const std::exception& error) {
    std::cerr << "unexpected exception: " << error.what() << '\n';
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
