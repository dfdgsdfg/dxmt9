#pragma once

// @formal-binding: domain=shader lean=Dxmt9Semantics.AirCacheFp16Semantics tla=formal/tla/pipeline/ShaderDualBackendCache.tla

#include "shader/abi/dxmt9_shader_source_context.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"

#include <array>
#include <cstdint>

namespace dxmt9::ir {

struct AirSamplerCacheAxes {
  std::uint16_t sampledSamplers = 0u;
  std::uint16_t declaredSamplers = 0u;
  std::uint16_t boundTextureMask = 0u;
  std::uint16_t halfSampleSafeMask = 0u;
  std::uint16_t fetch4SamplerMask = 0u;
  std::uint16_t x8AlphaOneTextureMask = 0u;
  std::uint32_t floatRtOneFillPacked = 0u;
  std::uint16_t ps1ProjectedDivisorPacked = 0u;
  std::uint16_t sampledDepthTextureMask = 0u;
  std::uint16_t shadowCompareMask = 0u;
  bool unboundTextureFallback = false;
  std::array<std::uint8_t, core::kMaxTextures> legacyTextureTypes{};

  friend bool operator==(const AirSamplerCacheAxes&, const AirSamplerCacheAxes&) = default;
};

// Retain only source-context sampler axes that the current AIR lowering can
// observe. `declaredSamplers` remains distinct from `sampledSamplers` because
// AIR currently emits a typed argument and metadata for every declaration.
inline AirSamplerCacheAxes makeAirSamplerCacheAxes(const drawshader::ShaderSourceContext& context,
                                                   std::uint16_t sampledSamplers,
                                                   std::uint16_t declaredSamplers,
                                                   bool pixelShaderModel1) noexcept {
  AirSamplerCacheAxes axes{};
  axes.sampledSamplers = sampledSamplers;
  axes.declaredSamplers = declaredSamplers;
  axes.unboundTextureFallback = context.unboundTextureFallback && sampledSamplers != 0u;
  if (axes.unboundTextureFallback) {
    for (std::uint32_t sampler = 0u; sampler < core::kMaxFragmentSamplers; ++sampler) {
      if ((sampledSamplers & (1u << sampler)) != 0u && context.textures[sampler]) {
        axes.boundTextureMask |= static_cast<std::uint16_t>(1u << sampler);
      }
    }
  }
  axes.halfSampleSafeMask = shaders::generated::normalizeHalfSampleSafeMask(
      context.halfSampleSafeMask, context.sampledDepthTextureMask, context.shadowCompareMask,
      context.fetch4SamplerMask, declaredSamplers);
  axes.fetch4SamplerMask = static_cast<std::uint16_t>(context.fetch4SamplerMask & declaredSamplers);
  axes.x8AlphaOneTextureMask =
      static_cast<std::uint16_t>(context.x8AlphaOneTextureMask & sampledSamplers);
  axes.floatRtOneFillPacked = shaders::generated::maskFloatRtOneFill16(
      static_cast<std::uint32_t>(context.floatRtOneFillPacked), sampledSamplers);
  axes.sampledDepthTextureMask = shaders::generated::normalizeSampledDepthMask(
      context.sampledDepthTextureMask, context.shadowCompareMask, sampledSamplers);
  axes.shadowCompareMask = static_cast<std::uint16_t>(context.shadowCompareMask & sampledSamplers);
  if (pixelShaderModel1) {
    axes.ps1ProjectedDivisorPacked = context.ps1ProjectedDivisorPacked;
    for (std::uint32_t sampler = 0u; sampler < core::kMaxFragmentSamplers; ++sampler) {
      if ((declaredSamplers & (1u << sampler)) != 0u) {
        axes.legacyTextureTypes[sampler] = static_cast<std::uint8_t>(context.textureTypes[sampler]);
      }
    }
  }
  return axes;
}

}  // namespace dxmt9::ir
