#pragma once

// @formal-binding: domain=formats lean=Dxmt9Semantics.StateFormatSemantics

// Conversion helpers from core D3D9-style enums/types to metal_base equivalents.
// Pure functions with no state — lifted out of backend_metal.mm's anonymous
// namespace so they can be reused by ResourcePool, PipelineCache, and backend
// encoders without pulling heavy backend headers in.

#include "dxmt9/core.hpp"
#include "dxmt9_objc_handle.hpp"
#include "generated/dxmt9_state_tables.generated.hpp"

#include <array>
#include <cstdint>
#include <span>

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
  generated::SuppressedSwizzleKind suppressedSwizzle = generated::SuppressedSwizzleKind::None;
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

[[nodiscard]] inline constexpr std::uint8_t packDitherTargetKinds(
    bool ditherEnable, std::span<const std::uint32_t> colorFormats) noexcept {
  if (!ditherEnable) return 0u;
  std::uint8_t packed = 0u;
  const std::size_t n =
      colorFormats.size() < core::kMaxRenderTargets ? colorFormats.size() : core::kMaxRenderTargets;
  for (std::size_t i = 0u; i < n; ++i) {
    const std::uint8_t kind = generated::ditherTargetKindRaw(colorFormats[i]);
    packed = static_cast<std::uint8_t>(packed | ((kind & 0x3u) << (i * 2u)));
  }
  return packed;
}

[[nodiscard]] inline constexpr std::uint8_t packDitherTargetKinds(
    bool ditherEnable,
    const std::array<std::uint32_t, core::kMaxRenderTargets>& colorFormats) noexcept {
  return packDitherTargetKinds(ditherEnable, std::span<const std::uint32_t>(colorFormats));
}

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
// Reflected from Lean 4 (`StateFormatSemantics.lean`, R-VERIF-20.2 / R-VERIF-22).
inline constexpr void resolveLegacyBothBlendPair(u32& src, u32& dst) noexcept {
  if (const auto pair = generated::lookupLegacyBothBlendPair(src)) {
    src = pair->src;
    dst = pair->dst;
  }
}
metal_base::CullMode toCullMode(u32 value);
metal_base::StencilOperation toStencilOperation(u32 value);

// D3D9-style color-write-mask bits (RGBA = 1|2|4|8) → metal_base color-write-mask.
std::uint8_t toColorWriteMask(u32 value);

// Lean-reflected D3D9 sampler state conversions (SamplerSemantics.lean, R-VERIF-24).
[[nodiscard]] inline constexpr metal_base::SamplerAddressMode toSamplerAddressMode(
    u32 value) noexcept {
  return value < generated::kSamplerAddressModeTable.size()
             ? generated::kSamplerAddressModeTable[value]
             : metal_base::SamplerAddressMode::ClampToEdge;
}

[[nodiscard]] inline constexpr metal_base::SamplerMinMagFilter toSamplerMinMagFilter(
    u32 value) noexcept {
  return value < generated::kSamplerMinMagFilterTable.size()
             ? generated::kSamplerMinMagFilterTable[value]
             : metal_base::SamplerMinMagFilter::Linear;
}

[[nodiscard]] inline constexpr metal_base::SamplerMipFilter toSamplerMipFilter(u32 value) noexcept {
  return value < generated::kSamplerMipFilterTable.size() ? generated::kSamplerMipFilterTable[value]
                                                          : metal_base::SamplerMipFilter::Linear;
}

[[nodiscard]] inline constexpr metal_base::SamplerBorderColor toSamplerBorderColor(
    u32 argb) noexcept {
  return generated::lookupSamplerBorderColor(argb);
}

[[nodiscard]] inline constexpr u32 toEffectiveMaxAnisotropy(u32 minFilter, u32 magFilter,
                                                            u32 rawMaxAniso,
                                                            bool depthCompare) noexcept {
  return generated::lookupEffectiveAnisotropy(minFilter, magFilter, rawMaxAniso, depthCompare);
}

// R-BACK-3.23: forced anisotropic filtering override preserving pure POINT,
// shadow PCF (`depthCompare`), and ATI Fetch4 (`isFetch4`) samplers.
[[nodiscard]] inline constexpr u32 toEffectiveMaxAnisotropyWithOverride(
    u32 minFilter, u32 magFilter, u32 rawMaxAniso, bool depthCompare, bool isFetch4,
    std::int32_t overrideAniso) noexcept {
  const bool hasOverride = overrideAniso >= 0;
  const std::uint32_t overrideLevel = hasOverride ? static_cast<std::uint32_t>(overrideAniso) : 0u;
  return generated::resolveEffectiveAnisotropyWithOverride(
      minFilter, magFilter, rawMaxAniso, depthCompare, isFetch4, hasOverride, overrideLevel);
}

// R-BACK-3.24: global mipmap LOD bias + optional negative-bias clamp while
// preserving ATI Fetch4 sentinel DWORDs (`GET4` / `GET1`) at 0.0f.
[[nodiscard]] inline constexpr float computeEffectiveSamplerLodBias(u32 rawBias, float globalBias,
                                                                    bool clampNegative) noexcept {
  if (generated::isFetch4Sentinel(rawBias)) {
    return 0.0f;
  }
  const float raw = std::bit_cast<float>(rawBias);
  if (globalBias == 0.0f && !clampNegative) {
    return raw;
  }
  const float effective = raw + globalBias;
  return (clampNegative && effective < 0.0f) ? 0.0f : effective;
}

}  // namespace dxmt9::convert
