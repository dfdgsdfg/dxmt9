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

constexpr std::uint32_t toSuppressibleRawD3dFormat(Format format) noexcept {
  switch (format) {
    case Format::X8R8G8B8:
      return 22u;
    case Format::X8B8G8R8:
      return 33u;
    case Format::R16F:
      return 111u;
    case Format::G16R16F:
      return 112u;
    case Format::R32F:
      return 114u;
    case Format::G32R32F:
      return 115u;
    default:
      return 0u;
  }
}

constexpr Format normalizeDepthBiasLogicalFormat(Format logicalDepthFormat) noexcept {
  switch (logicalDepthFormat) {
    case Format::D16:
    case Format::DF16:
    case Format::DF24:
    case Format::D24X8:
    case Format::D24S8:
    case Format::D32:
    case Format::D32F_LOCKABLE:
    case Format::INTZ:
      return logicalDepthFormat;
    default:
      return Format::D32F_LOCKABLE;
  }
}

bool isRenderTargetTexture(const TextureDesc& desc) {
  return (desc.usage & UsageRenderTarget) != 0 || (desc.usage & UsageDepthStencil) != 0;
}

bool suppressesTexturePixelFormatViews(const TextureDesc& desc,
                                       bool suppressRenderTargetPixelFormatView,
                                       bool suppressX8RenderTargetPixelFormatView) {
  return generated::resolveSuppressedSwizzleKindOrd(
             toSuppressibleRawD3dFormat(desc.format), isRenderTargetTexture(desc),
             suppressRenderTargetPixelFormatView,
             suppressX8RenderTargetPixelFormatView) != generated::SuppressedSwizzleKind::None;
}

bool pixelFormatSupportsColorRenderTarget(PixelFormat format) noexcept {
  switch (format) {
    case PixelFormat::R8Unorm:
    case PixelFormat::R8Unorm_sRGB:
    case PixelFormat::R8Snorm:
    case PixelFormat::R8Uint:
    case PixelFormat::R8Sint:
    case PixelFormat::R16Unorm:
    case PixelFormat::R16Snorm:
    case PixelFormat::R16Uint:
    case PixelFormat::R16Sint:
    case PixelFormat::R16Float:
    case PixelFormat::RG8Unorm:
    case PixelFormat::RG8Unorm_sRGB:
    case PixelFormat::RG8Snorm:
    case PixelFormat::RG8Uint:
    case PixelFormat::RG8Sint:
    case PixelFormat::B5G6R5Unorm:
    case PixelFormat::A1BGR5Unorm:
    case PixelFormat::ABGR4Unorm:
    case PixelFormat::BGR5A1Unorm:
    case PixelFormat::R32Uint:
    case PixelFormat::R32Sint:
    case PixelFormat::R32Float:
    case PixelFormat::RG16Unorm:
    case PixelFormat::RG16Snorm:
    case PixelFormat::RG16Uint:
    case PixelFormat::RG16Sint:
    case PixelFormat::RG16Float:
    case PixelFormat::RGBA8Unorm:
    case PixelFormat::RGBA8Unorm_sRGB:
    case PixelFormat::RGBA8Snorm:
    case PixelFormat::RGBA8Uint:
    case PixelFormat::RGBA8Sint:
    case PixelFormat::BGRA8Unorm:
    case PixelFormat::BGRA8Unorm_sRGB:
    case PixelFormat::RGB10A2Unorm:
    case PixelFormat::RGB10A2Uint:
    case PixelFormat::RG11B10Float:
    case PixelFormat::BGR10A2Unorm:
    case PixelFormat::BGR10_XR:
    case PixelFormat::BGR10_XR_sRGB:
    case PixelFormat::RG32Uint:
    case PixelFormat::RG32Sint:
    case PixelFormat::RG32Float:
    case PixelFormat::RGBA16Unorm:
    case PixelFormat::RGBA16Snorm:
    case PixelFormat::RGBA16Uint:
    case PixelFormat::RGBA16Sint:
    case PixelFormat::RGBA16Float:
    case PixelFormat::BGRA10_XR:
    case PixelFormat::BGRA10_XR_sRGB:
    case PixelFormat::RGBA32Uint:
    case PixelFormat::RGBA32Sint:
    case PixelFormat::RGBA32Float:
      return true;
    default:
      return false;
  }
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
  // DF24/D24X8/D24S8/D32/INTZ are fixed-point D3D9 depth formats even when Apple Silicon
  // backs them with Depth32Float / Depth32Float_Stencil8.
  // Delegates to Lean-extracted `CoordSemantics.depthBiasScale` (R-VERIF-18.4).
  const std::uint32_t scale = generated::lookupDepthBiasScale(
      normalizeDepthBiasLogicalFormat(logicalDepthFormat), metalDepthFormat);
  return normalizedBias * static_cast<float>(scale);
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
  return generated::lookupShaderReadSwizzle(format).has_value();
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
  return generated::lookupShaderReadSwizzle(format).value_or(kIdentitySwizzle);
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
  if (desc.renderTarget || desc.depthStencil ||
      (desc.pool == Pool::Default && pixelFormatSupportsColorRenderTarget(policy.pixelFormat))) {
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
  policy.shaderReadSwizzle = swizzlePolicy.value_or(kIdentitySwizzle);

  const auto viewPolicy = generated::resolveTextureViewPolicy(
      swizzlePolicy.has_value(), policy.srgbPixelFormat != policy.pixelFormat,
      isRenderTargetTexture(desc), suppressRenderTargetPixelFormatView,
      suppressX8RenderTargetPixelFormatView, toSuppressibleRawD3dFormat(desc.format));
  policy.needsShaderReadView = viewPolicy.needsShaderReadView;
  policy.supportsSrgbView = viewPolicy.supportsSrgbView;
  policy.suppressedSwizzle = viewPolicy.suppressedSwizzle;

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
  const auto pIdx = static_cast<std::size_t>(pool);
  const std::size_t dynIdx = (usage & UsageDynamic) != 0 ? 1u : 0u;
  return pIdx < generated::kPoolStorageModeTable.size()
             ? generated::kPoolStorageModeTable[pIdx][dynIdx]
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
