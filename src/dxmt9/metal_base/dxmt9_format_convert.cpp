#include "dxmt9_format_convert.hpp"
#include "config/config.hpp"

namespace dxmt9::convert {

using core::Format;
using core::IndexType;
using core::Pool;
using core::PrimitiveType;
using core::SurfaceDesc;
using core::TextureDesc;
using core::TextureType;
using core::UsageDepthStencil;
using core::UsageDynamic;
using core::UsageRenderTarget;
using metal_base::BlendOperation;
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

bool isRenderTargetTexture(const TextureDesc& desc) {
  return (desc.usage & UsageRenderTarget) != 0 || (desc.usage & UsageDepthStencil) != 0;
}

bool suppressesTexturePixelFormatViews(const TextureDesc& desc,
                                       bool suppressRenderTargetPixelFormatView,
                                       bool suppressX8RenderTargetPixelFormatView) {
  if (!isRenderTargetTexture(desc)) {
    return false;
  }
  return (suppressRenderTargetPixelFormatView &&
          generated::lookupSuppressibleFloatRtFormat(desc.format)) ||
         (suppressX8RenderTargetPixelFormatView &&
          generated::lookupSuppressibleX8RtFormat(desc.format));
}

TextureUsage textureUsageWithPixelFormatView(TextureUsage usage, bool needsPixelFormatView) {
  if (!needsPixelFormatView) {
    return usage;
  }
  return usage | TextureUsage::PixelFormatView;
}

}  // namespace

PixelFormat toPixelFormat(Format format, const core::BackendLimits& limits) {
  return generated::lookupMetalPixelFormat(format, limits.supportsDepth24Stencil8,
                                           limits.supportsDepth32FloatStencil8);
}

PixelFormat toSrgbPixelFormat(PixelFormat format) {
  return generated::lookupSrgbPixelFormat(format);
}

PixelFormat toPixelFormat(Format format, const core::BackendLimits& limits, bool srgb) {
  const auto pixelFormat = toPixelFormat(format, limits);
  return srgb ? toSrgbPixelFormat(pixelFormat) : pixelFormat;
}

float toMetalDepthBiasConstant(float normalizedBias, Format logicalDepthFormat,
                               PixelFormat metalDepthFormat) {
  // DF24/D24X8/D24S8/D32 are fixed-point D3D9 depth formats even when Apple Silicon
  // backs them with Depth32Float / Depth32Float_Stencil8. Applications choose
  // their normalized bias against 24-bit fixed precision (while float D32F_LOCKABLE
  // uses Depth32Float's 2^23 scale), so using 2^23 on fixed depth halves the bias.
  if (logicalDepthFormat == Format::DF24 || logicalDepthFormat == Format::D24X8 ||
      logicalDepthFormat == Format::D24S8 || logicalDepthFormat == Format::D32) {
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
  return generated::lookupFormatHasStencilAspect(format);
}

bool formatHasDepthAspect(Format format) {
  return generated::lookupFormatHasDepthAspect(format);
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
  return generated::lookupShaderReadSwizzle(format).needsSwizzle;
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
  return generated::lookupShaderReadSwizzle(format).swizzle;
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
  const auto swizzlePolicy = generated::lookupShaderReadSwizzle(desc.format);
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

ResourceOptions toResourceOptions(Pool pool, u32 usage) {
  // R-BACK-5.7: Pool/Usage → Metal storage mode on Apple Silicon UMA.
  //
  //   D3D9 pool         Usage          Metal 4 (Apple Silicon UMA)
  //   ─────────         ─────          ───────────────────────────
  //   SYSTEMMEM/SCRATCH any            Shared (host slab)
  //   MANAGED           any            Shared (no staging)
  //   DEFAULT           DYNAMIC        Shared (rename ring)
  //   DEFAULT           RT/DS / other  Private
  if (pool == Pool::SystemMem || pool == Pool::Scratch || pool == Pool::Managed) {
    return ResourceOptions::StorageModeShared;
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
  return value < generated::kCompareFunctionTable.size() ? generated::kCompareFunctionTable[value]
                                                         : generated::kCompareFunctionTable[0];
}

BlendOperation toBlendOperation(u32 value) {
  return value < generated::kBlendOperationTable.size() ? generated::kBlendOperationTable[value]
                                                        : generated::kBlendOperationTable[0];
}

metal_base::BlendFactor toBlendFactor(u32 value, bool alphaLane) {
  const std::size_t lane = alphaLane ? 1u : 0u;
  return value < generated::kBlendFactorTable.size() ? generated::kBlendFactorTable[value][lane]
                                                     : generated::kBlendFactorTable[0][lane];
}

metal_base::CullMode toCullMode(u32 value) {
  return value < generated::kCullModeTable.size() ? generated::kCullModeTable[value]
                                                  : generated::kCullModeTable[0];
}

StencilOperation toStencilOperation(u32 value) {
  return value < generated::kStencilOperationTable.size() ? generated::kStencilOperationTable[value]
                                                          : generated::kStencilOperationTable[0];
}

std::uint8_t toColorWriteMask(u32 value) {
  return generated::kColorWriteMaskTable[value & 0xFu];
}

}  // namespace dxmt9::convert
