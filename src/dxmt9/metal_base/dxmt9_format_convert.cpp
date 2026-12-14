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
using metal_base::BlendOperation;
using metal_base::ColorWriteMask;
using metal_base::CompareFunction;
using metal_base::PixelFormat;
using metal_base::ResourceOptions;
using metal_base::StencilOperation;
using metal_base::TextureSwizzle;
using metal_base::TextureSwizzleChannels;
using metal_base::TextureUsage;

namespace {

constexpr TextureSwizzleChannels kIdentitySwizzle{TextureSwizzle::Red, TextureSwizzle::Green,
                                                  TextureSwizzle::Blue, TextureSwizzle::Alpha};

struct ShaderReadSwizzlePolicy {
  bool needsSwizzle = false;
  TextureSwizzleChannels swizzle = kIdentitySwizzle;
};

ShaderReadSwizzlePolicy shaderReadSwizzlePolicy(Format format) {
  switch (format) {
    case Format::X8R8G8B8:
    case Format::X8B8G8R8:
      return {true, TextureSwizzleChannels{TextureSwizzle::Red, TextureSwizzle::Green,
                                           TextureSwizzle::Blue, TextureSwizzle::One}};
    case Format::R16F:
    case Format::R32F:
      return {true, TextureSwizzleChannels{TextureSwizzle::Red, TextureSwizzle::One,
                                           TextureSwizzle::One, TextureSwizzle::One}};
    case Format::G16R16F:
    case Format::G32R32F:
    case Format::G16R16:
      return {true, TextureSwizzleChannels{TextureSwizzle::Red, TextureSwizzle::Green,
                                           TextureSwizzle::One, TextureSwizzle::One}};
    case Format::L8:
    case Format::L16:
      return {true, TextureSwizzleChannels{TextureSwizzle::Red, TextureSwizzle::Red,
                                           TextureSwizzle::Red, TextureSwizzle::One}};
    case Format::A8L8:
      return {true, TextureSwizzleChannels{TextureSwizzle::Red, TextureSwizzle::Red,
                                           TextureSwizzle::Red, TextureSwizzle::Green}};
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

TextureUsage textureUsageWithPixelFormatView(TextureUsage usage, bool needsPixelFormatView) {
  if (!needsPixelFormatView) {
    return usage;
  }
  return usage | TextureUsage::PixelFormatView;
}

}  // namespace

PixelFormat toPixelFormat(Format format, const core::BackendLimits& limits) {
  switch (format) {
    case Format::A8R8G8B8:
    case Format::X8R8G8B8:
      return PixelFormat::BGRA8Unorm;
    case Format::A8B8G8R8:
    case Format::X8B8G8R8:
      return PixelFormat::RGBA8Unorm;
    case Format::R5G6B5:
      return PixelFormat::B5G6R5Unorm;
    case Format::A1R5G5B5:
    case Format::X1R5G5B5:
      return PixelFormat::BGR5A1Unorm;
    case Format::A4R4G4B4:
      return PixelFormat::ABGR4Unorm;
    case Format::A8:
      return PixelFormat::A8Unorm;
    case Format::A16B16G16R16F:
      return PixelFormat::RGBA16Float;
    case Format::A32B32G32R32F:
      return PixelFormat::RGBA32Float;
    case Format::G16R16F:
      return PixelFormat::RG16Float;
    case Format::R16F:
      return PixelFormat::R16Float;
    case Format::G32R32F:
      return PixelFormat::RG32Float;
    case Format::R32F:
      return PixelFormat::R32Float;
    case Format::A16B16G16R16:
      return PixelFormat::RGBA16Unorm;
    case Format::Q16W16V16U16:
      // Signed twin of A16B16G16R16: 4x16-bit signed normalized.
      return PixelFormat::RGBA16Snorm;
    case Format::G16R16:
      return PixelFormat::RG16Unorm;
    case Format::A2R10G10B10:
      return PixelFormat::RGB10A2Unorm;
    case Format::A2B10G10R10:
      return PixelFormat::BGR10A2Unorm;
    case Format::L8:
      return PixelFormat::R8Unorm;
    case Format::L16:
      return PixelFormat::R16Unorm;
    case Format::A8L8:
      return PixelFormat::RG8Unorm;
    case Format::V8U8:
      return PixelFormat::RG8Snorm;
    case Format::Q8W8V8U8:
      return PixelFormat::RGBA8Snorm;
    case Format::V16U16:
      return PixelFormat::RG16Snorm;
    case Format::DXT1:
      return PixelFormat::BC1_RGBA;
    case Format::DXT2:
    case Format::DXT3:
      return PixelFormat::BC2_RGBA;
    case Format::DXT4:
    case Format::DXT5:
      return PixelFormat::BC3_RGBA;
    case Format::ATI1:
    case Format::BC4:
      return PixelFormat::BC4_RUnorm;
    case Format::ATI2:
    case Format::BC5:
      return PixelFormat::BC5_RGUnorm;
    case Format::D24S8:
      if (limits.supportsDepth24Stencil8) {
        return PixelFormat::Depth24Unorm_Stencil8;
      }
      return limits.supportsDepth32FloatStencil8 ? PixelFormat::Depth32Float_Stencil8
                                                 : PixelFormat::Depth32Float;
    case Format::D24X8:
      // D24X8 has no stencil aspect (X8 is unused padding). On Apple Silicon
      // (supportsDepth24Stencil8 == false), back it with 4-byte Depth32Float
      // rather than 8-byte Depth32Float_Stencil8 (matching D9VK) to halve
      // shadow-map VRAM and read/write bandwidth.
      return limits.supportsDepth24Stencil8 ? PixelFormat::Depth24Unorm_Stencil8
                                            : PixelFormat::Depth32Float;
    case Format::D16:
    case Format::D16_LOCKABLE:
    case Format::DF16:
      return PixelFormat::Depth16Unorm;
    case Format::D32:
    case Format::D32F_LOCKABLE:
    case Format::D32_LOCKABLE:
    case Format::INTZ:
    case Format::DF24:
      // INTZ/DF16/DF24: vendor depth-as-color sampler formats. Backed by Depth32Float
      // on Metal; shader samples receive the depth value in .r. Texture
      // usage must include both ShaderRead and RenderTarget — handled
      // by toTextureUsage() via the UsageDepthStencil branch.
      return PixelFormat::Depth32Float;
    case Format::D24FS8:
      return PixelFormat::Depth32Float_Stencil8;
    default:
      return PixelFormat::BGRA8Unorm;
  }
}

PixelFormat toSrgbPixelFormat(PixelFormat format) {
  switch (format) {
    case PixelFormat::R8Unorm:
      return PixelFormat::R8Unorm_sRGB;
    case PixelFormat::RG8Unorm:
      return PixelFormat::RG8Unorm_sRGB;
    case PixelFormat::RGBA8Unorm:
      return PixelFormat::RGBA8Unorm_sRGB;
    case PixelFormat::BGRA8Unorm:
      return PixelFormat::BGRA8Unorm_sRGB;
    case PixelFormat::BGRX8Unorm:
      return PixelFormat::BGRX8Unorm_sRGB;
    case PixelFormat::BC1_RGBA:
      return PixelFormat::BC1_RGBA_sRGB;
    case PixelFormat::BC2_RGBA:
      return PixelFormat::BC2_RGBA_sRGB;
    case PixelFormat::BC3_RGBA:
      return PixelFormat::BC3_RGBA_sRGB;
    default:
      return format;
  }
}

PixelFormat toPixelFormat(Format format, const core::BackendLimits& limits, bool srgb) {
  const auto pixelFormat = toPixelFormat(format, limits);
  return srgb ? toSrgbPixelFormat(pixelFormat) : pixelFormat;
}

float toMetalDepthBiasConstant(float normalizedBias, Format logicalDepthFormat,
                               PixelFormat metalDepthFormat) {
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
    case PixelFormat::Depth16Unorm:
      scale = 65536.0f;
      break;
    case PixelFormat::Depth24Unorm_Stencil8:
      scale = 16777216.0f;
      break;
    case PixelFormat::Depth32Float:
    case PixelFormat::Depth32Float_Stencil8:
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

metal_base::TextureType toTextureType(TextureType type, bool multisample) {
  switch (type) {
    case TextureType::TwoD:
      return multisample ? metal_base::TextureType::Type2DMultisample
                         : metal_base::TextureType::Type2D;
    case TextureType::Cube:
      return metal_base::TextureType::TypeCube;
    case TextureType::Volume:
      return metal_base::TextureType::Type3D;
    case TextureType::Array2D:
      return multisample ? metal_base::TextureType::Type2DMultisampleArray
                         : metal_base::TextureType::Type2DArray;
  }
  return multisample ? metal_base::TextureType::Type2DMultisample : metal_base::TextureType::Type2D;
}

bool formatNeedsShaderReadSwizzle(Format format) {
  return shaderReadSwizzlePolicy(format).needsSwizzle;
}

bool suppressRenderTargetPixelFormatViewEnabled() {
  // Default-on for float RTs (R32F/R16F/G16R16F/G32R32F, which have no sRGB
  // view) so Apple Silicon retains lossless framebuffer compression (FBC).
  // Opt out via DXMT9_SUPPRESS_RT_PIXEL_FORMAT_VIEW=0.
  static const bool enabled = !util::getenvEquals("DXMT9_SUPPRESS_RT_PIXEL_FORMAT_VIEW", "0");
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

TextureSwizzleChannels toShaderReadSwizzle(Format format) {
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
  TextureUsage usage = isMsaaSurface ? TextureUsage::RenderTarget : TextureUsage::ShaderRead;
  if (desc.renderTarget || desc.depthStencil) {
    usage = static_cast<TextureUsage>(usage | TextureUsage::RenderTarget);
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

  TextureUsage usage = TextureUsage::ShaderRead;
  if (isRenderTargetTexture(desc)) {
    usage = static_cast<TextureUsage>(usage | TextureUsage::RenderTarget);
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

ResourceOptions toResourceOptions(Pool pool, u32 usage, bool hasUnifiedMemory) {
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
    return ResourceOptions::StorageModeShared;
  }
  if (pool == Pool::Managed) {
    return hasUnifiedMemory ? ResourceOptions::StorageModeShared
                            : ResourceOptions::StorageModeManaged;
  }
  return (usage & UsageDynamic) != 0 ? ResourceOptions::StorageModeShared
                                     : ResourceOptions::StorageModePrivate;
}

TextureUsage toTextureUsage(const SurfaceDesc& desc) {
  return toFormatMetalPolicy(desc, core::BackendLimits{}).usage;
}

TextureUsage toTextureUsage(const TextureDesc& desc, bool suppressRenderTargetPixelFormatView,
                            bool suppressX8RenderTargetPixelFormatView) {
  return toFormatMetalPolicy(desc, core::BackendLimits{}, suppressRenderTargetPixelFormatView,
                             suppressX8RenderTargetPixelFormatView)
      .usage;
}

TextureUsage toTextureUsage(const TextureDesc& desc, bool suppressRenderTargetPixelFormatView) {
  return toTextureUsage(desc, suppressRenderTargetPixelFormatView, false);
}

TextureUsage toTextureUsage(const TextureDesc& desc) {
  return toTextureUsage(desc, suppressRenderTargetPixelFormatViewEnabled(),
                        suppressX8RenderTargetPixelFormatViewEnabled());
}

metal_base::PrimitiveType toPrimitiveType(PrimitiveType type) {
  switch (type) {
    case PrimitiveType::PointList:
      return metal_base::PrimitiveType::Point;
    case PrimitiveType::LineList:
      return metal_base::PrimitiveType::Line;
    case PrimitiveType::LineStrip:
      return metal_base::PrimitiveType::LineStrip;
    case PrimitiveType::TriangleList:
    case PrimitiveType::TriangleFan:
      return metal_base::PrimitiveType::Triangle;
    case PrimitiveType::TriangleStrip:
      return metal_base::PrimitiveType::TriangleStrip;
  }
  return metal_base::PrimitiveType::Triangle;
}

metal_base::IndexType toIndexType(IndexType type) {
  return type == IndexType::UInt32 ? metal_base::IndexType::UInt32 : metal_base::IndexType::UInt16;
}

CompareFunction toCompareFunction(u32 value) {
  switch (static_cast<CompareFunc>(value)) {
    case CompareFunc::Never:
      return CompareFunction::Never;
    case CompareFunc::Less:
      return CompareFunction::Less;
    case CompareFunc::Equal:
      return CompareFunction::Equal;
    case CompareFunc::LessEqual:
      return CompareFunction::LessEqual;
    case CompareFunc::Greater:
      return CompareFunction::Greater;
    case CompareFunc::NotEqual:
      return CompareFunction::NotEqual;
    case CompareFunc::GreaterEqual:
      return CompareFunction::GreaterEqual;
    case CompareFunc::Always:
      return CompareFunction::Always;
  }
  return CompareFunction::Always;
}

BlendOperation toBlendOperation(u32 value) {
  switch (static_cast<BlendOp>(value)) {
    case BlendOp::Add:
      return BlendOperation::Add;
    case BlendOp::Subtract:
      return BlendOperation::Subtract;
    case BlendOp::RevSubtract:
      return BlendOperation::ReverseSubtract;
    case BlendOp::Min:
      return BlendOperation::Min;
    case BlendOp::Max:
      return BlendOperation::Max;
  }
  return BlendOperation::Add;
}

metal_base::BlendFactor toBlendFactor(u32 value, bool alphaLane) {
  switch (static_cast<BlendFactor>(value)) {
    case BlendFactor::Zero:
      return metal_base::BlendFactor::Zero;
    case BlendFactor::One:
      return metal_base::BlendFactor::One;
    case BlendFactor::SrcColor:
      return metal_base::BlendFactor::SourceColor;
    case BlendFactor::InvSrcColor:
      return metal_base::BlendFactor::OneMinusSourceColor;
    case BlendFactor::SrcAlpha:
      return metal_base::BlendFactor::SourceAlpha;
    case BlendFactor::InvSrcAlpha:
      return metal_base::BlendFactor::OneMinusSourceAlpha;
    case BlendFactor::DestAlpha:
      return metal_base::BlendFactor::DestinationAlpha;
    case BlendFactor::InvDestAlpha:
      return metal_base::BlendFactor::OneMinusDestinationAlpha;
    case BlendFactor::DestColor:
      return metal_base::BlendFactor::DestinationColor;
    case BlendFactor::InvDestColor:
      return metal_base::BlendFactor::OneMinusDestinationColor;
    case BlendFactor::SrcAlphaSat:
      // D3DBLEND_SRCALPHASAT is (f, f, f, 1), where
      // f = min(src.a, 1 - dst.a). Metal's SourceAlphaSaturated factor is
      // valid for the RGB lanes; the alpha lane must use One to preserve
      // D3D9 destination-alpha feedback for repeated additive light passes.
      return alphaLane ? metal_base::BlendFactor::One
                       : metal_base::BlendFactor::SourceAlphaSaturated;
    case BlendFactor::BothSrcAlpha:
      return metal_base::BlendFactor::SourceAlpha;
    case BlendFactor::BothInvSrcAlpha:
      return metal_base::BlendFactor::OneMinusSourceAlpha;
    case BlendFactor::BlendFactor:
      return alphaLane ? metal_base::BlendFactor::BlendAlpha : metal_base::BlendFactor::BlendColor;
    case BlendFactor::InvBlendFactor:
      return alphaLane ? metal_base::BlendFactor::OneMinusBlendAlpha
                       : metal_base::BlendFactor::OneMinusBlendColor;
  }
  return metal_base::BlendFactor::One;
}

metal_base::CullMode toCullMode(u32 value) {
  switch (static_cast<CullMode>(value)) {
    case CullMode::None:
      return metal_base::CullMode::None;
    // The draw encoder sets front-facing winding to clockwise to match D3D9.
    // Therefore D3DCULL_CW culls front faces and D3DCULL_CCW culls back faces.
    case CullMode::Cw:
      return metal_base::CullMode::Front;
    case CullMode::Ccw:
      return metal_base::CullMode::Back;
  }
  return metal_base::CullMode::None;
}

StencilOperation toStencilOperation(u32 value) {
  switch (static_cast<StencilOp>(value)) {
    case StencilOp::Keep:
      return StencilOperation::Keep;
    case StencilOp::Zero:
      return StencilOperation::Zero;
    case StencilOp::Replace:
      return StencilOperation::Replace;
    case StencilOp::IncrSat:
      return StencilOperation::IncrementClamp;
    case StencilOp::DecrSat:
      return StencilOperation::DecrementClamp;
    case StencilOp::Invert:
      return StencilOperation::Invert;
    case StencilOp::Incr:
      return StencilOperation::IncrementWrap;
    case StencilOp::Decr:
      return StencilOperation::DecrementWrap;
  }
  return StencilOperation::Keep;
}

std::uint8_t toColorWriteMask(u32 value) {
  std::uint8_t mask = 0;
  if ((value & 0x1u) != 0) mask |= std::to_underlying(ColorWriteMask::Red);
  if ((value & 0x2u) != 0) mask |= std::to_underlying(ColorWriteMask::Green);
  if ((value & 0x4u) != 0) mask |= std::to_underlying(ColorWriteMask::Blue);
  if ((value & 0x8u) != 0) mask |= std::to_underlying(ColorWriteMask::Alpha);
  return mask;
}

}  // namespace dxmt9::convert
