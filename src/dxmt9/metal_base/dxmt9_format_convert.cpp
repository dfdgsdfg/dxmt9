#include "dxmt9_format_convert.hpp"
#include "config/config.hpp"

namespace dxmt9::convert {

using core::BlendFactor;
using core::BlendOp;
using core::CompareFunc;
using core::CullMode;
using core::Format;
using core::IndexType;
using core::Pool;
using core::PrimitiveType;
using core::StencilOp;
using core::SurfaceDesc;
using core::TextureDesc;
using core::TextureType;
using core::UsageDepthStencil;
using core::UsageDynamic;
using core::UsageRenderTarget;

namespace {

constexpr WMTTextureSwizzleChannels kIdentitySwizzle{WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
                                                     WMTTextureSwizzleBlue, WMTTextureSwizzleAlpha};

struct ShaderReadSwizzlePolicy {
  bool needsSwizzle = false;
  WMTTextureSwizzleChannels swizzle = kIdentitySwizzle;
};

ShaderReadSwizzlePolicy shaderReadSwizzlePolicy(Format format) {
  switch (format) {
    case Format::X8R8G8B8:
    case Format::X8B8G8R8:
      return {true, WMTTextureSwizzleChannels{WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
                                              WMTTextureSwizzleBlue, WMTTextureSwizzleOne}};
    case Format::R16F:
    case Format::R32F:
      return {true, WMTTextureSwizzleChannels{WMTTextureSwizzleRed, WMTTextureSwizzleOne,
                                              WMTTextureSwizzleOne, WMTTextureSwizzleOne}};
    case Format::G16R16F:
    case Format::G32R32F:
    case Format::G16R16:
      return {true, WMTTextureSwizzleChannels{WMTTextureSwizzleRed, WMTTextureSwizzleGreen,
                                              WMTTextureSwizzleOne, WMTTextureSwizzleOne}};
    case Format::L8:
    case Format::L16:
      return {true, WMTTextureSwizzleChannels{WMTTextureSwizzleRed, WMTTextureSwizzleRed,
                                              WMTTextureSwizzleRed, WMTTextureSwizzleOne}};
    case Format::A8L8:
      return {true, WMTTextureSwizzleChannels{WMTTextureSwizzleRed, WMTTextureSwizzleRed,
                                              WMTTextureSwizzleRed, WMTTextureSwizzleGreen}};
    default:
      return {};
  }
}

bool isRenderTargetTexture(const TextureDesc& desc) {
  return (desc.usage & UsageRenderTarget) != 0 || (desc.usage & UsageDepthStencil) != 0;
}

bool suppressesTexturePixelFormatViews(const TextureDesc& desc,
                                       bool suppressRenderTargetPixelFormatView,
                                       bool suppressX8RenderTargetPixelFormatView) {
  if (!isRenderTargetTexture(desc)) {
    return false;
  }
  const bool suppressibleFloatRtFormat =
      desc.format == Format::R32F || desc.format == Format::R16F ||
      desc.format == Format::G16R16F || desc.format == Format::G32R32F;
  const bool suppressibleX8RtFormat =
      desc.format == Format::X8R8G8B8 || desc.format == Format::X8B8G8R8;
  return (suppressRenderTargetPixelFormatView && suppressibleFloatRtFormat) ||
         (suppressX8RenderTargetPixelFormatView && suppressibleX8RtFormat);
}

WMTTextureUsage textureUsageWithPixelFormatView(WMTTextureUsage usage, bool needsPixelFormatView) {
  if (!needsPixelFormatView) {
    return usage;
  }
  return static_cast<WMTTextureUsage>(usage | WMTTextureUsagePixelFormatView);
}

}  // namespace

WMTPixelFormat toPixelFormat(Format format, const core::BackendLimits& limits) {
  switch (format) {
    case Format::A8R8G8B8:
    case Format::X8R8G8B8:
      return WMTPixelFormatBGRA8Unorm;
    case Format::A8B8G8R8:
    case Format::X8B8G8R8:
      return WMTPixelFormatRGBA8Unorm;
    case Format::R5G6B5:
      return WMTPixelFormatB5G6R5Unorm;
    case Format::A1R5G5B5:
    case Format::X1R5G5B5:
      return WMTPixelFormatBGR5A1Unorm;
    case Format::A4R4G4B4:
      return WMTPixelFormatABGR4Unorm;
    case Format::A8:
      return WMTPixelFormatA8Unorm;
    case Format::A16B16G16R16F:
      return WMTPixelFormatRGBA16Float;
    case Format::A32B32G32R32F:
      return WMTPixelFormatRGBA32Float;
    case Format::G16R16F:
      return WMTPixelFormatRG16Float;
    case Format::R16F:
      return WMTPixelFormatR16Float;
    case Format::G32R32F:
      return WMTPixelFormatRG32Float;
    case Format::R32F:
      return WMTPixelFormatR32Float;
    case Format::A16B16G16R16:
      return WMTPixelFormatRGBA16Unorm;
    case Format::Q16W16V16U16:
      // Signed twin of A16B16G16R16: 4x16-bit signed normalized.
      return WMTPixelFormatRGBA16Snorm;
    case Format::G16R16:
      return WMTPixelFormatRG16Unorm;
    case Format::A2R10G10B10:
      return WMTPixelFormatRGB10A2Unorm;
    case Format::A2B10G10R10:
      return WMTPixelFormatBGR10A2Unorm;
    case Format::L8:
      return WMTPixelFormatR8Unorm;
    case Format::L16:
      return WMTPixelFormatR16Unorm;
    case Format::A8L8:
      return WMTPixelFormatRG8Unorm;
    case Format::V8U8:
      return WMTPixelFormatRG8Snorm;
    case Format::Q8W8V8U8:
      return WMTPixelFormatRGBA8Snorm;
    case Format::V16U16:
      return WMTPixelFormatRG16Snorm;
    case Format::DXT1:
      return WMTPixelFormatBC1_RGBA;
    case Format::DXT2:
    case Format::DXT3:
      return WMTPixelFormatBC2_RGBA;
    case Format::DXT4:
    case Format::DXT5:
      return WMTPixelFormatBC3_RGBA;
    case Format::ATI1:
    case Format::BC4:
      return WMTPixelFormatBC4_RUnorm;
    case Format::ATI2:
    case Format::BC5:
      return WMTPixelFormatBC5_RGUnorm;
    case Format::D24S8:
      if (limits.supportsDepth24Stencil8) {
        return WMTPixelFormatDepth24Unorm_Stencil8;
      }
      return limits.supportsDepth32FloatStencil8 ? WMTPixelFormatDepth32Float_Stencil8
                                                 : WMTPixelFormatDepth32Float;
    case Format::D24X8:
      // D24X8 has no stencil aspect (X8 is unused padding). On Apple Silicon
      // (supportsDepth24Stencil8 == false), back it with 4-byte Depth32Float
      // rather than 8-byte Depth32Float_Stencil8 (matching D9VK) to halve
      // shadow-map VRAM and read/write bandwidth.
      return limits.supportsDepth24Stencil8 ? WMTPixelFormatDepth24Unorm_Stencil8
                                            : WMTPixelFormatDepth32Float;
    case Format::D16:
    case Format::D16_LOCKABLE:
    case Format::DF16:
      return WMTPixelFormatDepth16Unorm;
    case Format::D32:
    case Format::D32F_LOCKABLE:
    case Format::D32_LOCKABLE:
    case Format::INTZ:
    case Format::DF24:
      // INTZ/DF16/DF24: vendor depth-as-color sampler formats. Backed by Depth32Float
      // on Metal; shader samples receive the depth value in .r. Texture
      // usage must include both ShaderRead and RenderTarget — handled
      // by toTextureUsage() via the UsageDepthStencil branch.
      return WMTPixelFormatDepth32Float;
    case Format::D24FS8:
      return WMTPixelFormatDepth32Float_Stencil8;
    default:
      return WMTPixelFormatBGRA8Unorm;
  }
}

WMTPixelFormat toSrgbPixelFormat(WMTPixelFormat format) {
  switch (format) {
    case WMTPixelFormatR8Unorm:
      return WMTPixelFormatR8Unorm_sRGB;
    case WMTPixelFormatRG8Unorm:
      return WMTPixelFormatRG8Unorm_sRGB;
    case WMTPixelFormatRGBA8Unorm:
      return WMTPixelFormatRGBA8Unorm_sRGB;
    case WMTPixelFormatBGRA8Unorm:
      return WMTPixelFormatBGRA8Unorm_sRGB;
    case WMTPixelFormatBGRX8Unorm:
      return WMTPixelFormatBGRX8Unorm_sRGB;
    case WMTPixelFormatBC1_RGBA:
      return WMTPixelFormatBC1_RGBA_sRGB;
    case WMTPixelFormatBC2_RGBA:
      return WMTPixelFormatBC2_RGBA_sRGB;
    case WMTPixelFormatBC3_RGBA:
      return WMTPixelFormatBC3_RGBA_sRGB;
    default:
      return format;
  }
}

WMTPixelFormat toPixelFormat(Format format, const core::BackendLimits& limits, bool srgb) {
  const auto pixelFormat = toPixelFormat(format, limits);
  return srgb ? toSrgbPixelFormat(pixelFormat) : pixelFormat;
}

float toMetalDepthBiasConstant(float normalizedBias, Format logicalDepthFormat,
                               WMTPixelFormat metalDepthFormat) {
  // DF24/D24X8/D24S8 are fixed 24-bit D3D9 depth formats even when Apple Silicon
  // backs them with Depth32Float / Depth32Float_Stencil8. Applications choose
  // their normalized bias against the advertised 24-bit precision, so using the
  // physical float format's 2^23 unit would halve the requested offset and
  // reintroduce shadow acne.
  if (logicalDepthFormat == Format::DF24 || logicalDepthFormat == Format::D24X8 ||
      logicalDepthFormat == Format::D24S8) {
    return normalizedBias * 16777216.0f;
  }

  float scale = 0.0f;
  switch (metalDepthFormat) {
    case WMTPixelFormatDepth16Unorm:
      scale = 65536.0f;
      break;
    case WMTPixelFormatDepth24Unorm_Stencil8:
      scale = 16777216.0f;
      break;
    case WMTPixelFormatDepth32Float:
    case WMTPixelFormatDepth32Float_Stencil8:
      // Metal uses the floating-point format's least-representable-value
      // representation. 2^23 preserves D3D9's normalized constant near the
      // far plane and matches the established D32-float emulation policy.
      scale = 8388608.0f;
      break;
    default:
      break;
  }
  return normalizedBias * scale;
}

bool formatHasStencilAspect(Format format) {
  switch (format) {
    case Format::D24S8:
    case Format::D24FS8:
      return true;
    default:
      return false;
  }
}

bool formatHasDepthAspect(Format format) {
  switch (format) {
    case Format::D24S8:
    case Format::D24X8:
    case Format::D16:
    case Format::D32:
    case Format::D32F_LOCKABLE:
    case Format::D32_LOCKABLE:
    case Format::D16_LOCKABLE:
    case Format::D24FS8:
    case Format::INTZ:
    case Format::DF16:
    case Format::DF24:
      return true;
    default:
      return false;
  }
}

WMTTextureType toTextureType(TextureType type, bool multisample) {
  switch (type) {
    case TextureType::TwoD:
      return multisample ? WMTTextureType2DMultisample : WMTTextureType2D;
    case TextureType::Cube:
      return WMTTextureTypeCube;
    case TextureType::Volume:
      return WMTTextureType3D;
    case TextureType::Array2D:
      return multisample ? WMTTextureType2DMultisampleArray : WMTTextureType2DArray;
  }
  return multisample ? WMTTextureType2DMultisample : WMTTextureType2D;
}

bool formatNeedsShaderReadSwizzle(Format format) {
  return shaderReadSwizzlePolicy(format).needsSwizzle;
}

bool suppressRenderTargetPixelFormatViewEnabled() {
  // Default-on for float RTs (R32F/R16F/G16R16F/G32R32F, which have no sRGB
  // view) so Apple Silicon retains lossless framebuffer compression (FBC).
  // Opt out via DXMT9_SUPPRESS_RT_PIXEL_FORMAT_VIEW=0.
  static const bool enabled = []() noexcept {
    const char* env = std::getenv("DXMT9_SUPPRESS_RT_PIXEL_FORMAT_VIEW");
    if (!env || env[0] == '\0') return true;
    return env[0] != '0' || env[1] != '\0';
  }();
  return enabled;
}

bool suppressX8RenderTargetPixelFormatViewEnabled() {
  static const bool enabled = util::getenvFlag("DXMT9_SUPPRESS_X8_RT_PIXEL_FORMAT_VIEW");
  return enabled;
}

bool textureNeedsShaderReadView(const TextureDesc& desc, bool suppressRenderTargetPixelFormatView,
                                bool suppressX8RenderTargetPixelFormatView) {
  return formatNeedsShaderReadSwizzle(desc.format) &&
         !suppressesTexturePixelFormatViews(desc, suppressRenderTargetPixelFormatView,
                                            suppressX8RenderTargetPixelFormatView);
}

bool textureNeedsShaderReadView(const TextureDesc& desc, bool suppressRenderTargetPixelFormatView) {
  return textureNeedsShaderReadView(desc, suppressRenderTargetPixelFormatView, false);
}

bool textureNeedsShaderReadView(const TextureDesc& desc) {
  return textureNeedsShaderReadView(desc, suppressRenderTargetPixelFormatViewEnabled(),
                                    suppressX8RenderTargetPixelFormatViewEnabled());
}

WMTTextureSwizzleChannels toShaderReadSwizzle(Format format) {
  return shaderReadSwizzlePolicy(format).swizzle;
}

std::uint16_t toShaderReadViewSliceCount(TextureType type) {
  return type == TextureType::Cube ? 6u : 1u;
}

FormatMetalPolicy toFormatMetalPolicy(const SurfaceDesc& desc, const core::BackendLimits& limits) {
  FormatMetalPolicy policy{};
  policy.pixelFormat = toPixelFormat(desc.format, limits);
  policy.srgbPixelFormat = toSrgbPixelFormat(policy.pixelFormat);
  policy.shaderReadSwizzle = kIdentitySwizzle;
  policy.needsShaderReadView = false;
  policy.supportsSrgbView = policy.srgbPixelFormat != policy.pixelFormat;

  // Standalone MSAA surfaces are resolved into resolveTexture (which carries
  // ShaderRead) and are never sampled directly by shaders; omitting ShaderRead
  // preserves Apple Silicon lossless MSAA framebuffer compression.
  const bool isMsaaSurface = desc.multiSampleType != core::MultiSampleType::None;
  WMTTextureUsage usage = isMsaaSurface ? WMTTextureUsageRenderTarget : WMTTextureUsageShaderRead;
  if (desc.renderTarget || desc.depthStencil) {
    usage = static_cast<WMTTextureUsage>(usage | WMTTextureUsageRenderTarget);
  }
  policy.usage = textureUsageWithPixelFormatView(usage, policy.supportsSrgbView);
  return policy;
}

FormatMetalPolicy toFormatMetalPolicy(const TextureDesc& desc, const core::BackendLimits& limits,
                                      bool suppressRenderTargetPixelFormatView,
                                      bool suppressX8RenderTargetPixelFormatView) {
  FormatMetalPolicy policy{};
  policy.pixelFormat = toPixelFormat(desc.format, limits);
  policy.srgbPixelFormat = toSrgbPixelFormat(policy.pixelFormat);
  const auto swizzlePolicy = shaderReadSwizzlePolicy(desc.format);
  policy.shaderReadSwizzle = swizzlePolicy.swizzle;

  const bool suppressPixelFormatViews = suppressesTexturePixelFormatViews(
      desc, suppressRenderTargetPixelFormatView, suppressX8RenderTargetPixelFormatView);
  policy.needsShaderReadView = swizzlePolicy.needsSwizzle && !suppressPixelFormatViews;
  policy.supportsSrgbView =
      policy.srgbPixelFormat != policy.pixelFormat && !suppressPixelFormatViews;

  WMTTextureUsage usage = WMTTextureUsageShaderRead;
  if (isRenderTargetTexture(desc)) {
    usage = static_cast<WMTTextureUsage>(usage | WMTTextureUsageRenderTarget);
  }
  policy.usage =
      textureUsageWithPixelFormatView(usage, policy.needsShaderReadView || policy.supportsSrgbView);
  return policy;
}

FormatMetalPolicy toFormatMetalPolicy(const TextureDesc& desc, const core::BackendLimits& limits,
                                      bool suppressRenderTargetPixelFormatView) {
  return toFormatMetalPolicy(desc, limits, suppressRenderTargetPixelFormatView, false);
}

FormatMetalPolicy toFormatMetalPolicy(const TextureDesc& desc, const core::BackendLimits& limits) {
  return toFormatMetalPolicy(desc, limits, suppressRenderTargetPixelFormatViewEnabled(),
                             suppressX8RenderTargetPixelFormatViewEnabled());
}

WMTResourceOptions toResourceOptions(Pool pool, u32 usage, bool hasUnifiedMemory) {
  // R-BACK-5.7: Pool/Usage → Metal storage mode.
  //
  //   D3D9 pool       Usage             Apple Silicon (UM)   Discrete
  //   ─────────       ─────             ──────────────────   ────────────
  //   SYSTEMMEM/SCRATCH any              Shared (host slab)   Shared (host slab)
  //   MANAGED         any                Shared (no staging)  Managed (staging)
  //   DEFAULT         DYNAMIC            Shared (rename ring) Shared (rename ring)
  //   DEFAULT         RT/DS / other      Private              Private
  //
  // SystemMem/Scratch upload-side allocations stay Shared (the actual
  // backing is host malloc; only a shared upload buffer reaches the GPU).
  // The `hasUnifiedMemory` branch is intentionally only on MANAGED — the
  // other rows are identical between unified and discrete paths.
  if (pool == Pool::SystemMem || pool == Pool::Scratch) {
    return WMTResourceStorageModeShared;
  }
  if (pool == Pool::Managed) {
    return hasUnifiedMemory ? WMTResourceStorageModeShared : WMTResourceStorageModeManaged;
  }
  return (usage & UsageDynamic) != 0 ? WMTResourceStorageModeShared : WMTResourceStorageModePrivate;
}

WMTTextureUsage toTextureUsage(const SurfaceDesc& desc) {
  return toFormatMetalPolicy(desc, core::BackendLimits{}).usage;
}

WMTTextureUsage toTextureUsage(const TextureDesc& desc, bool suppressRenderTargetPixelFormatView,
                               bool suppressX8RenderTargetPixelFormatView) {
  return toFormatMetalPolicy(desc, core::BackendLimits{}, suppressRenderTargetPixelFormatView,
                             suppressX8RenderTargetPixelFormatView)
      .usage;
}

WMTTextureUsage toTextureUsage(const TextureDesc& desc, bool suppressRenderTargetPixelFormatView) {
  return toTextureUsage(desc, suppressRenderTargetPixelFormatView, false);
}

WMTTextureUsage toTextureUsage(const TextureDesc& desc) {
  return toTextureUsage(desc, suppressRenderTargetPixelFormatViewEnabled(),
                        suppressX8RenderTargetPixelFormatViewEnabled());
}

WMTPrimitiveType toPrimitiveType(PrimitiveType type) {
  switch (type) {
    case PrimitiveType::PointList:
      return WMTPrimitiveTypePoint;
    case PrimitiveType::LineList:
      return WMTPrimitiveTypeLine;
    case PrimitiveType::LineStrip:
      return WMTPrimitiveTypeLineStrip;
    case PrimitiveType::TriangleList:
    case PrimitiveType::TriangleFan:
      return WMTPrimitiveTypeTriangle;
    case PrimitiveType::TriangleStrip:
      return WMTPrimitiveTypeTriangleStrip;
  }
  return WMTPrimitiveTypeTriangle;
}

WMTIndexType toIndexType(IndexType type) {
  return type == IndexType::UInt32 ? WMTIndexTypeUInt32 : WMTIndexTypeUInt16;
}

WMTCompareFunction toCompareFunction(u32 value) {
  switch (static_cast<CompareFunc>(value)) {
    case CompareFunc::Never:
      return WMTCompareFunctionNever;
    case CompareFunc::Less:
      return WMTCompareFunctionLess;
    case CompareFunc::Equal:
      return WMTCompareFunctionEqual;
    case CompareFunc::LessEqual:
      return WMTCompareFunctionLessEqual;
    case CompareFunc::Greater:
      return WMTCompareFunctionGreater;
    case CompareFunc::NotEqual:
      return WMTCompareFunctionNotEqual;
    case CompareFunc::GreaterEqual:
      return WMTCompareFunctionGreaterEqual;
    case CompareFunc::Always:
      return WMTCompareFunctionAlways;
  }
  return WMTCompareFunctionAlways;
}

WMTBlendOperation toBlendOperation(u32 value) {
  switch (static_cast<BlendOp>(value)) {
    case BlendOp::Add:
      return WMTBlendOperationAdd;
    case BlendOp::Subtract:
      return WMTBlendOperationSubtract;
    case BlendOp::RevSubtract:
      return WMTBlendOperationReverseSubtract;
    case BlendOp::Min:
      return WMTBlendOperationMin;
    case BlendOp::Max:
      return WMTBlendOperationMax;
  }
  return WMTBlendOperationAdd;
}

WMTBlendFactor toBlendFactor(u32 value, bool alphaLane) {
  switch (static_cast<BlendFactor>(value)) {
    case BlendFactor::Zero:
      return WMTBlendFactorZero;
    case BlendFactor::One:
      return WMTBlendFactorOne;
    case BlendFactor::SrcColor:
      return WMTBlendFactorSourceColor;
    case BlendFactor::InvSrcColor:
      return WMTBlendFactorOneMinusSourceColor;
    case BlendFactor::SrcAlpha:
      return WMTBlendFactorSourceAlpha;
    case BlendFactor::InvSrcAlpha:
      return WMTBlendFactorOneMinusSourceAlpha;
    case BlendFactor::DestAlpha:
      return WMTBlendFactorDestinationAlpha;
    case BlendFactor::InvDestAlpha:
      return WMTBlendFactorOneMinusDestinationAlpha;
    case BlendFactor::DestColor:
      return WMTBlendFactorDestinationColor;
    case BlendFactor::InvDestColor:
      return WMTBlendFactorOneMinusDestinationColor;
    case BlendFactor::SrcAlphaSat:
      // D3DBLEND_SRCALPHASAT is (f, f, f, 1), where
      // f = min(src.a, 1 - dst.a). Metal's SourceAlphaSaturated factor is
      // valid for the RGB lanes; the alpha lane must use One to preserve
      // D3D9 destination-alpha feedback for repeated additive light passes.
      return alphaLane ? WMTBlendFactorOne : WMTBlendFactorSourceAlphaSaturated;
    case BlendFactor::BothSrcAlpha:
      return WMTBlendFactorSourceAlpha;
    case BlendFactor::BothInvSrcAlpha:
      return WMTBlendFactorOneMinusSourceAlpha;
    case BlendFactor::BlendFactor:
      return alphaLane ? WMTBlendFactorBlendAlpha : WMTBlendFactorBlendColor;
    case BlendFactor::InvBlendFactor:
      return alphaLane ? WMTBlendFactorOneMinusBlendAlpha : WMTBlendFactorOneMinusBlendColor;
  }
  return WMTBlendFactorOne;
}

WMTCullMode toCullMode(u32 value) {
  switch (static_cast<CullMode>(value)) {
    case CullMode::None:
      return WMTCullModeNone;
    // The draw encoder sets front-facing winding to clockwise to match D3D9.
    // Therefore D3DCULL_CW culls front faces and D3DCULL_CCW culls back faces.
    case CullMode::Cw:
      return WMTCullModeFront;
    case CullMode::Ccw:
      return WMTCullModeBack;
  }
  return WMTCullModeNone;
}

WMTStencilOperation toStencilOperation(u32 value) {
  switch (static_cast<StencilOp>(value)) {
    case StencilOp::Keep:
      return WMTStencilOperationKeep;
    case StencilOp::Zero:
      return WMTStencilOperationZero;
    case StencilOp::Replace:
      return WMTStencilOperationReplace;
    case StencilOp::IncrSat:
      return WMTStencilOperationIncrementClamp;
    case StencilOp::DecrSat:
      return WMTStencilOperationDecrementClamp;
    case StencilOp::Invert:
      return WMTStencilOperationInvert;
    case StencilOp::Incr:
      return WMTStencilOperationIncrementWrap;
    case StencilOp::Decr:
      return WMTStencilOperationDecrementWrap;
  }
  return WMTStencilOperationKeep;
}

std::uint8_t toColorWriteMask(u32 value) {
  std::uint8_t mask = 0;
  if ((value & 0x1u) != 0) mask |= WMTColorWriteMaskRed;
  if ((value & 0x2u) != 0) mask |= WMTColorWriteMaskGreen;
  if ((value & 0x4u) != 0) mask |= WMTColorWriteMaskBlue;
  if ((value & 0x8u) != 0) mask |= WMTColorWriteMaskAlpha;
  return mask;
}

}  // namespace dxmt9::convert
