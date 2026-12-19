#pragma once

// Conversion helpers from core D3D9-style enums/types to metal_base equivalents.
// Pure functions with no state — lifted out of backend_metal.mm's anonymous
// namespace so they can be reused by ResourcePool, PipelineCache, and backend
// encoders without pulling heavy backend headers in.

#include "dxmt9/core.hpp"
#include "dxmt9_objc_handle.hpp"

#include <cstdint>

namespace dxmt9::convert {

using u32 = std::uint32_t;
using u64 = std::uint64_t;

struct FormatMetalPolicy {
  metal_base::PixelFormat pixelFormat = metal_base::PixelFormat::Invalid;
  metal_base::PixelFormat srgbPixelFormat = metal_base::PixelFormat::Invalid;
  metal_base::TextureUsage usage = metal_base::TextureUsage::Unknown;
  metal_base::TextureSwizzleChannels shaderReadSwizzle{
      metal_base::TextureSwizzle::Red, metal_base::TextureSwizzle::Green,
      metal_base::TextureSwizzle::Blue, metal_base::TextureSwizzle::Alpha};
  bool needsShaderReadView = false;
  bool supportsSrgbView = false;
};

// Core format → metal_base pixel format. Depth formats consult BackendLimits to pick
// between Depth24Stencil8 / Depth32FloatStencil8 based on device support.
metal_base::PixelFormat toPixelFormat(core::Format format, const core::BackendLimits& limits);
metal_base::PixelFormat toPixelFormat(core::Format format, const core::BackendLimits& limits,
                                      bool srgb);
metal_base::PixelFormat toSrgbPixelFormat(metal_base::PixelFormat format);

// D3D9 stores DEPTHBIAS as a normalized depth offset, while Metal's constant
// factor is expressed in units of the depth format's least-representable
// value. Preserve the logical D3D9 precision when its Metal backing differs
// (notably DF24 -> Depth32Float). Convert only the constant factor; slope
// scale already has matching semantics.
float toMetalDepthBiasConstant(float normalizedBias, core::Format logicalDepthFormat,
                               metal_base::PixelFormat metalDepthFormat);

bool formatHasStencilAspect(core::Format format);
bool formatHasDepthAspect(core::Format format);

metal_base::TextureType toTextureType(core::TextureType type, bool multisample);
bool formatNeedsShaderReadSwizzle(core::Format format);
bool suppressRenderTargetPixelFormatViewEnabled();
bool suppressX8RenderTargetPixelFormatViewEnabled();
bool textureNeedsShaderReadView(const core::TextureDesc& desc,
                                bool suppressRenderTargetPixelFormatView,
                                bool suppressX8RenderTargetPixelFormatView);
bool textureNeedsShaderReadView(const core::TextureDesc& desc,
                                bool suppressRenderTargetPixelFormatView);
bool textureNeedsShaderReadView(const core::TextureDesc& desc);
metal_base::TextureSwizzleChannels toShaderReadSwizzle(core::Format format);
std::uint16_t toShaderReadViewSliceCount(core::TextureType type);
FormatMetalPolicy toFormatMetalPolicy(const core::SurfaceDesc& desc,
                                      const core::BackendLimits& limits);
FormatMetalPolicy toFormatMetalPolicy(const core::TextureDesc& desc,
                                      const core::BackendLimits& limits,
                                      bool suppressRenderTargetPixelFormatView,
                                      bool suppressX8RenderTargetPixelFormatView);
FormatMetalPolicy toFormatMetalPolicy(const core::TextureDesc& desc,
                                      const core::BackendLimits& limits,
                                      bool suppressRenderTargetPixelFormatView);
FormatMetalPolicy toFormatMetalPolicy(const core::TextureDesc& desc,
                                      const core::BackendLimits& limits);
// R-BACK-5.7: Pool/usage → Metal storage mode mapping on Metal 4 Apple
// Silicon UMA. `D3DPOOL_MANAGED` resources live directly on
// `MTLStorageModeShared` with no staging copy — both CPU and GPU share the
// same physical memory.
metal_base::ResourceOptions toResourceOptions(core::Pool pool, u32 usage);
metal_base::TextureUsage toTextureUsage(const core::SurfaceDesc& desc);
metal_base::TextureUsage toTextureUsage(const core::TextureDesc& desc,
                                        bool suppressRenderTargetPixelFormatView,
                                        bool suppressX8RenderTargetPixelFormatView);
metal_base::TextureUsage toTextureUsage(const core::TextureDesc& desc,
                                        bool suppressRenderTargetPixelFormatView);
metal_base::TextureUsage toTextureUsage(const core::TextureDesc& desc);

metal_base::PrimitiveType toPrimitiveType(core::PrimitiveType type);
metal_base::IndexType toIndexType(core::IndexType type);

metal_base::CompareFunction toCompareFunction(u32 value);
metal_base::BlendOperation toBlendOperation(u32 value);
metal_base::BlendFactor toBlendFactor(u32 value, bool alphaLane = false);
// D3D9 legacy pair rule: D3DBLEND_BOTHSRCALPHA forces (SrcAlpha, InvSrcAlpha)
// and D3DBLEND_BOTHINVSRCALPHA forces (InvSrcAlpha, SrcAlpha) regardless of dst.
inline constexpr void resolveLegacyBothBlendPair(u32& src, u32& dst) noexcept {
  if (src == static_cast<u32>(core::BlendFactor::BothSrcAlpha)) {
    src = static_cast<u32>(core::BlendFactor::SrcAlpha);
    dst = static_cast<u32>(core::BlendFactor::InvSrcAlpha);
  } else if (src == static_cast<u32>(core::BlendFactor::BothInvSrcAlpha)) {
    src = static_cast<u32>(core::BlendFactor::InvSrcAlpha);
    dst = static_cast<u32>(core::BlendFactor::SrcAlpha);
  }
}
metal_base::CullMode toCullMode(u32 value);
metal_base::StencilOperation toStencilOperation(u32 value);

// D3D9-style color-write-mask bits (RGBA = 1|2|4|8) → metal_base color-write-mask.
std::uint8_t toColorWriteMask(u32 value);

}  // namespace dxmt9::convert
