#pragma once

// @formal-binding: domain=pipeline lean=Dxmt9State.PsoMemo

#include "metal/state/dxmt9_direct_pso_memo.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/abi/dxmt9_shader_varying_linkage.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <span>

namespace dxmt9::direct_wire {

inline constexpr std::uint32_t kDirectDrawHotRenderStateKeys[] = {
    7,   8,   9,   14,  15,  16,  19,  20,  22,  23,  24,  25,  26,  27,  28,  29,  34,
    35,  36,  37,  38,  48,  52,  53,  54,  55,  56,  57,  58,  59,  60,  128, 129, 130,
    131, 132, 133, 134, 135, 136, 137, 139, 140, 141, 142, 143, 145, 146, 147, 148, 151,
    152, 154, 155, 156, 157, 158, 159, 160, 161, 162, 163, 166, 167, 168, 170, 171, 172,
    173, 174, 175, 176, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 189, 190,
    191, 192, 193, 194, 195, 198, 199, 200, 201, 202, 203, 204, 205, 206, 207, 208, 209};

struct SuppressedSwizzleMasks {
  std::uint32_t x8AlphaOneTextureMask = 0u;
  std::uint64_t floatRtOneFillPacked = 0ull;
};

[[nodiscard]] inline SuppressedSwizzleMasks computeSuppressedSwizzleMasks(
    std::uint32_t textureMask, const std::array<core::Handle, core::kMaxSamplers>& textures,
    const std::array<std::uint8_t, core::kMaxSamplers>& suppressedSwizzles) noexcept {
  SuppressedSwizzleMasks out{};
  for (std::uint32_t stage = 0u; stage < core::kMaxFragmentSamplers; ++stage) {
    const std::uint32_t bit = 1u << stage;
    if ((textureMask & bit) == 0u) continue;
    const std::uint8_t supSwz = suppressedSwizzles[stage];
    if (supSwz == 1u) {
      out.x8AlphaOneTextureMask |= bit;
    } else if (supSwz == 2u) {
      out.floatRtOneFillPacked |= (1ull << (stage * 2u));
    } else if (supSwz == 3u) {
      out.floatRtOneFillPacked |= (2ull << (stage * 2u));
    }
  }
  for (std::uint32_t stage = core::kMaxFragmentSamplers; stage < core::kMaxSamplers; ++stage) {
    if (!textures[stage]) continue;
    const std::uint8_t supSwz = suppressedSwizzles[stage];
    if (supSwz == 1u) {
      out.x8AlphaOneTextureMask |= (1u << stage);
    } else if (supSwz == 2u) {
      out.floatRtOneFillPacked |= (1ull << (stage * 2u));
    } else if (supSwz == 3u) {
      out.floatRtOneFillPacked |= (2ull << (stage * 2u));
    }
  }
  return out;
}

struct DirectDrawVariantFacts {
  const DirectEncodeState* state = nullptr;
  const core::ShaderRef* vertexShader = nullptr;
  const core::ShaderRef* pixelShader = nullptr;
  const std::array<std::uint8_t, core::kMaxSamplers>* boundTexShapes = nullptr;
  const std::array<std::uint8_t, core::kMaxSamplers>* boundTexSuppressedSwizzle = nullptr;
  std::array<std::uint32_t, core::kMaxRenderTargets> colorFormats{};
  bool hasDepthOrStencil = false;
  bool isPointPrimitive = false;
  bool hasProgrammableVertexShader = false;
  bool hasProgrammablePixelShader = false;
  bool vsDirectBankedFloat = false;
  bool psDirectBankedFloat = false;
  bool trimVsOut = false;
  bool disableFog = false;
  bool forceFragmentShaderColor = false;
  bool psHasLiveness = false;
  shaders::VSOutLayout psLivenessWithFog{};
  shaders::VSOutLayout psLivenessNoFog{};
  std::uint32_t psUsedSamplerMask = 0u;
  bool psWritesDepth = false;
  bool psUsesDiscard = false;
  std::uint8_t meshEmulationMode = 0u;
  bool fusedSubpassActive = false;
  std::array<std::uint8_t, 4> fusedTileInputSamplers{0xffu, 0xffu, 0xffu, 0xffu};
  std::array<std::uint8_t, 4> fusedTileLogicalSlots{0xffu, 0xffu, 0xffu, 0xffu};
  std::array<std::uint32_t, 4> fusedTilePixelFormats{};
};

struct ResolvedDrawVariant {
  pipeline::ShaderVariantKey key{};
  shaders::VSOutLayout resolvedVsOut{};
  bool pointSpriteActive = false;
  bool fragmentlessDepthOnly = false;
};

[[nodiscard]] inline ResolvedDrawVariant resolveDirectDrawVariant(
    pipeline::ShaderVariantKey key, const DirectDrawVariantFacts& facts) noexcept {
  ResolvedDrawVariant out{};
  const DirectEncodeState& s = *facts.state;
  const auto& boundShapes = *facts.boundTexShapes;
  const auto& boundSupSwz = *facts.boundTexSuppressedSwizzle;

  shaders::VSOutLayout resolvedVsOut = shaders::fullVSOutLayout();
  if (facts.trimVsOut) {
    if (facts.hasProgrammablePixelShader && facts.psHasLiveness) {
      resolvedVsOut = (key.fogActive && key.fogConfig == 4u && !facts.disableFog)
                          ? facts.psLivenessWithFog
                          : facts.psLivenessNoFog;
      resolvedVsOut.pointSize = facts.isPointPrimitive;
    } else if (!facts.hasProgrammablePixelShader && facts.pixelShader &&
               facts.pixelShader->pixelKey() != nullptr) {
      resolvedVsOut = drawshader::resolveFfpPixelVaryingLiveness(
          *facts.pixelShader->pixelKey(), s.nonNullTextureMask, key.fogActive, facts.disableFog);
      resolvedVsOut.pointSize = facts.isPointPrimitive;
    }
  } else if (facts.hasProgrammablePixelShader && facts.psHasLiveness) {
    resolvedVsOut = shaders::mergeUntrimmedVsOutLayout(facts.psLivenessNoFog);
  }
  key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
  key.pointSpriteActive = shaders::generated::pointSpriteActive(
      facts.isPointPrimitive, s.renderStates[core::RS_POINT_SPRITE_ENABLE] != 0u);

  const SuppressedSwizzleMasks swz =
      computeSuppressedSwizzleMasks(key.textureMask, s.textures, boundSupSwz);
  std::uint32_t fetch4Mask = 0u;
  std::uint32_t depthMask = 0u;
  std::uint16_t shadowMask = 0u;
  for (std::uint32_t stage = 0u; stage < core::kMaxFragmentSamplers; ++stage) {
    const std::uint32_t bit = 1u << stage;
    if ((key.textureMask & bit) == 0u) continue;
    const std::uint8_t shape = boundShapes[stage];
    if ((shape & 1u) == 0u) continue;
    const auto type = static_cast<core::TextureType>((shape >> 1) & 0x7u);
    const bool isFetch4 = (shape & 0x80u) != 0u &&
                          (type == core::TextureType::TwoD || type == core::TextureType::Array2D) &&
                          s.samplerStates[stage][core::SAMP_MIPMAP_LOD_BIAS] == core::kFourCcGet4 &&
                          s.samplerStates[stage][core::SAMP_MAG_FILTER] == 1u;
    if (isFetch4) {
      fetch4Mask |= bit;
    }
    if ((shape & 0x40u) != 0u && type == core::TextureType::TwoD) {
      depthMask |= bit;
      if (!isFetch4 && (shape & 0x10u) != 0u) {
        shadowMask |= static_cast<std::uint16_t>(bit);
      }
    }
  }
  key.fetch4SamplerMask = fetch4Mask;
  key.x8AlphaOneTextureMask = swz.x8AlphaOneTextureMask;
  key.floatRtOneFillPacked = swz.floatRtOneFillPacked;
  key.sampledDepthTextureMask = depthMask;
  key.shadowCompareMask = shadowMask;
  if (key.shadowCompareMask != 0u) {
    for (std::uint32_t tc = 0u; tc < shaders::kMaxVsOutTexcoords; ++tc) {
      if ((resolvedVsOut.texcoordMask & (1u << tc)) != 0u && resolvedVsOut.texcoordWidth[tc] < 3u) {
        resolvedVsOut.texcoordWidth[tc] = 3u;
      }
    }
    key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
  }
  key.vsDirectBankedFloat = facts.vsDirectBankedFloat;
  key.psDirectBankedFloat = facts.psDirectBankedFloat;
  key.ditherTargetPacked = convert::packDitherTargetKinds(
      s.renderStates[core::RS_DITHER_ENABLE] != 0u, facts.colorFormats);
  key.meshEmulationMode = facts.meshEmulationMode;
  if (facts.hasProgrammablePixelShader) {
    std::uint16_t halfMask = 0u;
    std::uint32_t psSamp = facts.psUsedSamplerMask & 0xffffu;
    while (psSamp != 0u) {
      const std::uint32_t st = static_cast<std::uint32_t>(std::countr_zero(psSamp));
      psSamp &= psSamp - 1u;
      const std::uint8_t shape = boundShapes[st];
      if ((shape & 0x20u) != 0u && (shape & 0x40u) == 0u &&
          (key.fetch4SamplerMask & (1u << st)) == 0u) {
        halfMask |= static_cast<std::uint16_t>(1u << st);
      }
    }
    key.halfSampleSafeMask = halfMask;
    key.ps1ProjectedDivisorPacked = computePs1ProjectedDivisorPackedForVs(
        s, facts.hasProgrammableVertexShader, key.textureMask, boundShapes);
  }
  bool allColorWritesMasked = true;
  for (unsigned ci = 0u; ci < core::kMaxRenderTargets; ++ci) {
    if (facts.colorFormats[ci] != 0u && (key.blend[ci].colorWriteMask & 0xfu) != 0u) {
      allColorWritesMasked = false;
      break;
    }
  }
  const bool psSideEffectFree =
      !key.alphaTestActive && !key.alphaToCoverage && !key.multisampleMaskActive &&
      !facts.forceFragmentShaderColor &&
      (!facts.hasProgrammablePixelShader || (!facts.psWritesDepth && !facts.psUsesDiscard));
  if (allColorWritesMasked && psSideEffectFree && facts.hasDepthOrStencil) {
    key.fragmentlessDepthOnly = true;
    resolvedVsOut = shaders::positionOnlyVSOutLayout();
    resolvedVsOut.pointSize = facts.isPointPrimitive;
    key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
  }
  if (facts.meshEmulationMode == 1u) {
    resolvedVsOut.pointSize = true;
    key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
  } else if (facts.meshEmulationMode >= 2u) {
    resolvedVsOut.pointSize = false;
    key.vsOutLayoutKey = shaders::vsoutLayoutKey(resolvedVsOut);
  }
  if (facts.fusedSubpassActive) {
    key.usesColorAttachmentMapping = true;
    key.fusedTileInputSamplers = facts.fusedTileInputSamplers;
    key.fusedTileLogicalSlots = facts.fusedTileLogicalSlots;
    key.fusedTilePixelFormats = facts.fusedTilePixelFormats;
  }
  key.vertexSourceHash = 0u;
  key.fragmentSourceHash = 0u;
  pipeline::finalizeShaderVariantKeyHash(key);

  out.key = std::move(key);
  out.resolvedVsOut = resolvedVsOut;
  out.pointSpriteActive = out.key.pointSpriteActive;
  out.fragmentlessDepthOnly = out.key.fragmentlessDepthOnly;
  return out;
}

inline void applyResolvedVariantToSourceContext(drawshader::ShaderSourceContext& source,
                                                const ResolvedDrawVariant& resolved,
                                                bool isPointPrimitive, bool useStageIn,
                                                const shaders::VertexDescriptorSpec* stageInSpec) {
  const auto& key = resolved.key;
  source.vsOutLayout = resolved.resolvedVsOut;
  source.isPointPrimitive = isPointPrimitive;
  source.pointSpriteEnable = key.pointSpriteActive;
  source.flatShading = key.flatShading;
  source.useStageInVertexFetch = useStageIn;
  if (useStageIn && stageInSpec != nullptr) {
    source.vertexDescriptor = *stageInSpec;
  }
  source.fetch4SamplerMask = key.fetch4SamplerMask;
  source.x8AlphaOneTextureMask = key.x8AlphaOneTextureMask;
  source.floatRtOneFillPacked = key.floatRtOneFillPacked;
  source.sampledDepthTextureMask = key.sampledDepthTextureMask;
  source.shadowCompareMask = key.shadowCompareMask;
  source.samplerLodBias = key.samplerLodBias;
  source.vsDirectBankedFloat = key.vsDirectBankedFloat;
  source.psDirectBankedFloat = key.psDirectBankedFloat;
  source.halfSampleSafeMask = key.halfSampleSafeMask;
  source.ps1ProjectedDivisorPacked = key.ps1ProjectedDivisorPacked;
  source.ditherTargetPacked = key.ditherTargetPacked;
  source.meshEmulationMode = key.meshEmulationMode;
  source.fragmentlessDepthOnly = key.fragmentlessDepthOnly;
  source.multisampleMaskActive = key.multisampleMaskActive;
  if (key.usesColorAttachmentMapping) {
    source.fusedTileInputSamplers = key.fusedTileInputSamplers;
    source.fusedTileLogicalSlots = key.fusedTileLogicalSlots;
  }
}

}  // namespace dxmt9::direct_wire
