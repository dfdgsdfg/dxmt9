#include "config/config.hpp"
#include "config/runtime_config.hpp"
#include "dxmt9/assert.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache_internal.hpp"
#include "pipeline/archive/dxmt9_shader_archive.hpp"
#include "pipeline/policy/dxmt9_shader_backend_adt.hpp"
#include "log/log.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "metal_base/generated/dxmt9_state_tables.generated.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "perf/dxmt9_pso_cache_diagnostics.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "shader/runtime_abi/dxmt9_shader_pp_narrow.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <exception>
#include <future>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dxmt9::pipeline {

using detail::kFnvOffset;
using detail::mix;

namespace {
constexpr u64 kFillPipelineKeyTag = 0x66696c6c5f70736full;  // "fill_pso"
}  // namespace

u64 makeShaderSourceDebugEnvKey(bool trimUnusedVaryings, bool forceFullscreenVertex,
                                bool flipTranslatedVertexY, bool forceFragmentShaderColor,
                                bool disableAlphaTest, bool disableFog, bool forceTextureWhite,
                                bool forceSampledDepthWhite, std::string_view fragmentMode,
                                bool forcePixelVFlip, bool debugFfpUv, bool debugFfpTexture,
                                bool debugFfpAlpha, bool airShaderBackend,
                                bool partialPrecisionFp16) noexcept {
  u64 hash = kFnvOffset;
  hash = mix(hash, kShaderDebugEnvSchemaVersion);
  hash = mix(hash, static_cast<u64>(trimUnusedVaryings));
  hash = mix(hash, static_cast<u64>(forceFullscreenVertex));
  hash = mix(hash, static_cast<u64>(flipTranslatedVertexY));
  hash = mix(hash, static_cast<u64>(forceFragmentShaderColor));
  hash = mix(hash, static_cast<u64>(disableAlphaTest));
  hash = mix(hash, static_cast<u64>(disableFog));
  hash = mix(hash, static_cast<u64>(forceTextureWhite));
  hash = mix(hash, static_cast<u64>(forceSampledDepthWhite));
  hash = mix(hash, core::hashString(fragmentMode));
  hash = mix(hash, static_cast<u64>(forcePixelVFlip));
  hash = mix(hash, static_cast<u64>(debugFfpUv));
  hash = mix(hash, static_cast<u64>(debugFfpTexture));
  hash = mix(hash, static_cast<u64>(debugFfpAlpha));
  hash =
      mix(hash, static_cast<u64>(pipeline::generated::archiveBackendNamespace(airShaderBackend)));
  hash = mix(hash, static_cast<u64>(partialPrecisionFp16));
  return hash;
}

u64 currentShaderSourceDebugEnvKey(std::optional<bool> forceTextureWhiteOverride) noexcept {
  struct CachedKeys {
    u64 keyDefault;
    u64 keyForceWhiteFalse;
    u64 keyForceWhiteTrue;
  };
  static const CachedKeys kCached = []() noexcept {
    const std::string fragmentMode = util::getenvString("DXMT9_DEBUG_FRAGMENT_MODE");
    const std::string_view fragmentModeView = fragmentMode;
    const bool trimUnusedVaryings = shaders::vsoutTrimEnabled();
    const bool forceFullscreenVertex = util::getenvFlag("DXMT9_DEBUG_FORCE_FULLSCREEN_VERTEX");
    const bool flipVertexY = util::getenvFlag("DXMT9_DEBUG_FLIP_VERTEX_Y");
    const bool forceFragmentColor = util::getenvFlag("DXMT9_DEBUG_FORCE_FRAGMENT_COLOR");
    const bool disableAlphaTest = util::getenvFlag("DXMT9_DISABLE_ALPHA_TEST");
    const bool disableFog = util::getenvFlag("DXMT9_DISABLE_FOG");
    const bool forceTextureWhiteEnv = util::getenvFlag("DXMT9_FORCE_TEXTURE_WHITE");
    const bool forcePixelVFlip = util::getenvFlag("DXMT9_DEBUG_FORCE_PIXEL_V_FLIP");
    const bool airShaderBackend = shaders::useAirShaderBackend();
    const bool partialPrecisionFp16 = ir::partialPrecisionFp16Enabled();
    auto compute = [&](bool forceTextureWhite) noexcept {
      return makeShaderSourceDebugEnvKey(
          trimUnusedVaryings, forceFullscreenVertex, flipVertexY, forceFragmentColor,
          disableAlphaTest, disableFog, forceTextureWhite, /*forceSampledDepthWhite=*/false,
          fragmentModeView, forcePixelVFlip, /*debugFfpUv=*/false, /*debugFfpTexture=*/false,
          /*debugFfpAlpha=*/false, airShaderBackend, partialPrecisionFp16);
    };
    const u64 keyFalse = compute(false);
    const u64 keyTrue = compute(true);
    return CachedKeys{
        .keyDefault = forceTextureWhiteEnv ? keyTrue : keyFalse,
        .keyForceWhiteFalse = keyFalse,
        .keyForceWhiteTrue = keyTrue,
    };
  }();
  if (!forceTextureWhiteOverride.has_value()) {
    return kCached.keyDefault;
  }
  return *forceTextureWhiteOverride ? kCached.keyForceWhiteTrue : kCached.keyForceWhiteFalse;
}

u64 currentShaderSourceDebugEnvKey() noexcept {
  return currentShaderSourceDebugEnvKey(std::nullopt);
}

bool shaderSourceDebugEnvIsDefault() noexcept {
  // Both MSL and Direct AIR, as well as certified `_pp` selective FP16
  // narrowing (`DXMT9_PP_FP16`), are production shader modes separated in
  // MTL4Archive by ShaderVariantKey::airBackend and debugEnvKey; neither
  // poisons archive persistence (F-BACK-4.2).
  const std::string fragmentMode = util::getenvString("DXMT9_DEBUG_FRAGMENT_MODE");
  return pipeline::generated::isProductionArchiveEligible(
      /*trimUnusedVaryings=*/shaders::vsoutTrimEnabled(),
      /*forceFullscreenVertex=*/util::getenvFlag("DXMT9_DEBUG_FORCE_FULLSCREEN_VERTEX"),
      /*flipTranslatedVertexY=*/util::getenvFlag("DXMT9_DEBUG_FLIP_VERTEX_Y"),
      /*forceFragmentShaderColor=*/util::getenvFlag("DXMT9_DEBUG_FORCE_FRAGMENT_COLOR"),
      /*disableAlphaTest=*/util::getenvFlag("DXMT9_DISABLE_ALPHA_TEST"),
      /*disableFog=*/util::getenvFlag("DXMT9_DISABLE_FOG"),
      /*forceTextureWhite=*/util::getenvFlag("DXMT9_FORCE_TEXTURE_WHITE"),
      /*forceSampledDepthWhite=*/false,
      /*hasFragmentMode=*/!fragmentMode.empty(),
      /*forcePixelVFlip=*/util::getenvFlag("DXMT9_DEBUG_FORCE_PIXEL_V_FLIP"),
      /*debugFfpUv=*/false,
      /*debugFfpTexture=*/false,
      /*debugFfpAlpha=*/false);
}

ShaderVariantKey makeShaderVariantProbeKey(ShaderVariantKey key) noexcept {
  key.vertexSourceHash = 0;
  key.fragmentSourceHash = 0;
  finalizeShaderVariantKeyHash(key);
  return key;
}

std::optional<detail::DrawShaderSources> detail::makeContainedDrawShaderSources(
    const drawshader::ShaderSourceContext& shaderSource, u64 variantHash) {
  auto shaderHash = [](const core::ShaderRef& shader) {
    if (shader.hash != 0) return shader.hash;
    const auto* bc = shader.bytecode();
    return bc ? bc->hash : 0ull;
  };
  auto logError = [&](const std::string& message) {
    util::logf(util::LogLevel::Error, "dxmt9-pipeline-cache",
               "draw shader source generation failed: %s variant=0x%llx vs=0x%llx ps=0x%llx",
               message.c_str(), static_cast<unsigned long long>(variantHash),
               static_cast<unsigned long long>(shaderHash(shaderSource.vertexShader)),
               static_cast<unsigned long long>(shaderHash(shaderSource.pixelShader)));
  };

  auto vertex = drawshader::makeDrawShaderSource(shaderSource, true);
  if (!vertex) {
    logError(vertex.error());
    return std::nullopt;
  }
  const u64 vertexHash = shaders::makeHash(*vertex);
  if (shaderSource.fragmentlessDepthOnly) {
    return detail::DrawShaderSources{
        .vertex = std::move(*vertex),
        .fragment = {},
        .vertexHash = vertexHash,
        .fragmentHash = 0,
    };
  }
  auto fragment = drawshader::makeDrawShaderSource(shaderSource, false);
  if (!fragment) {
    logError(fragment.error());
    return std::nullopt;
  }
  const u64 fragmentHash = shaders::makeHash(*fragment);
  return detail::DrawShaderSources{
      .vertex = std::move(*vertex),
      .fragment = std::move(*fragment),
      .vertexHash = vertexHash,
      .fragmentHash = fragmentHash,
  };
}

namespace {

u64 hashFfpPixelBackendIdentity(const core::FfpPixelKey& key) noexcept {
  u64 hash = kFnvOffset;
  for (const auto& stage : key.stages) {
    hash = mix(hash, stage.colorOp);
    hash = mix(hash, stage.colorArg1);
    hash = mix(hash, stage.colorArg2);
    hash = mix(hash, stage.colorArg0);
    hash = mix(hash, stage.alphaOp);
    hash = mix(hash, stage.alphaArg1);
    hash = mix(hash, stage.alphaArg2);
    hash = mix(hash, stage.alphaArg0);
    hash = mix(hash, stage.resultArg);
    hash = mix(hash, stage.texType);
    hash = mix(hash, stage.texCoordIndex);
    hash = mix(hash, stage.texTransformFlags);
  }
  hash = mix(hash, static_cast<u64>(key.fogMode));
  hash = mix(hash, 0u);
  hash = mix(hash, 0u);
  hash = mix(hash, static_cast<u64>(key.pointSpriteEnable));
  hash = mix(hash, static_cast<u64>(key.specularEnabled));
  hash = mix(hash, static_cast<u64>(key.flatShading));
  hash = mix(hash, static_cast<u64>(key.programmableVertexShader));
  return hash;
}

}  // namespace

u64 detail::makeBackendShaderIdentityHash(const core::ShaderRef& shader) noexcept {
  return std::visit(
      util::Overloaded{
          [&](const core::ShaderRef::FfpPixelPayload& p) -> u64 {
            return hashFfpPixelBackendIdentity(p.key);
          },
          [&](const core::ShaderRef::Empty&) -> u64 { return shader.hash; },
          [&](const core::ShaderRef::BytecodePayload&) -> u64 { return shader.hash; },
          [&](const core::ShaderRef::FfpVertexPayload&) -> u64 { return shader.hash; },
      },
      shader.payload);
}

template <typename StateOr>
std::array<BlendAttachmentKey, core::kMaxRenderTargets> makeBlendAttachmentKeysImpl(
    StateOr&& stateOr, bool forceVisibleDraw, bool disableAlphaBlend) {
  std::array<BlendAttachmentKey, core::kMaxRenderTargets> blendAttachments{};
  const bool blendEnabled =
      !forceVisibleDraw && !disableAlphaBlend && stateOr(core::RS_ALPHABLEND_ENABLE, 0u) != 0;
  const bool separateAlphaBlend = stateOr(core::RS_SEPARATE_ALPHA_BLEND_ENABLE, 0u) != 0;
  const u32 rgbBlendOperation = stateOr(core::RS_BLEND_OP, static_cast<u32>(core::BlendOp::Add));
  const u32 alphaBlendOperation =
      separateAlphaBlend ? stateOr(core::RS_BLEND_OP_ALPHA, rgbBlendOperation) : rgbBlendOperation;
  const u32 sourceRGBBlendFactor =
      stateOr(core::RS_SRC_BLEND, static_cast<u32>(core::BlendFactor::One));
  const u32 destinationRGBBlendFactor =
      stateOr(core::RS_DEST_BLEND, static_cast<u32>(core::BlendFactor::Zero));
  const u32 sourceAlphaBlendFactor = separateAlphaBlend
                                         ? stateOr(core::RS_SRC_BLEND_ALPHA, sourceRGBBlendFactor)
                                         : sourceRGBBlendFactor;
  const u32 destinationAlphaBlendFactor =
      separateAlphaBlend ? stateOr(core::RS_DEST_BLEND_ALPHA, destinationRGBBlendFactor)
                         : destinationRGBBlendFactor;
  constexpr std::array<u32, core::kMaxRenderTargets> kColorWriteSlots = {
      core::RS_COLOR_WRITE_ENABLE,
      core::RS_COLOR_WRITE_ENABLE1,
      core::RS_COLOR_WRITE_ENABLE2,
      core::RS_COLOR_WRITE_ENABLE3,
  };

  for (std::size_t i = 0; i < core::kMaxRenderTargets; ++i) {
    const u32 rawWriteMask = forceVisibleDraw ? 0xfu : stateOr(kColorWriteSlots[i], 0xfu);
    const auto resolved = convert::generated::resolveBlendKey(
        80u /* BGRA8Unorm blendable placeholder; caller stamps real pixelFormat and canonicalizes */
        ,
        blendEnabled, separateAlphaBlend, rgbBlendOperation, alphaBlendOperation,
        sourceRGBBlendFactor, destinationRGBBlendFactor, sourceAlphaBlendFactor,
        destinationAlphaBlendFactor, rawWriteMask);
    auto& blend = blendAttachments[i];
    blend.blendingEnabled = resolved.blendingEnabled;
    blend.rgbBlendOperation = resolved.rgbBlendOperation;
    blend.alphaBlendOperation = resolved.alphaBlendOperation;
    blend.sourceRGBBlendFactor = resolved.sourceRGBBlendFactor;
    blend.destinationRGBBlendFactor = resolved.destinationRGBBlendFactor;
    blend.sourceAlphaBlendFactor = resolved.sourceAlphaBlendFactor;
    blend.destinationAlphaBlendFactor = resolved.destinationAlphaBlendFactor;
    blend.colorWriteMask = resolved.colorWriteMask;
  }
  return blendAttachments;
}

std::array<BlendAttachmentKey, core::kMaxRenderTargets> detail::makeBlendAttachmentKeys(
    core::FlatDrawStateView state, bool forceVisibleDraw, bool disableAlphaBlend) {
  const auto& rs = state.hot->renderStates;
  return makeBlendAttachmentKeysImpl(
      [&](u32 key, u32 fallback) { return core::flatStateOr(rs, key, fallback); }, forceVisibleDraw,
      disableAlphaBlend);
}

std::array<BlendAttachmentKey, core::kMaxRenderTargets> detail::makeBlendAttachmentKeysFromRaw(
    std::span<const u32> renderStates, bool forceVisibleDraw, bool disableAlphaBlend) {
  return makeBlendAttachmentKeysImpl(
      [&](u32 key, u32 fallback) {
        return key < renderStates.size() ? renderStates[key] : fallback;
      },
      forceVisibleDraw, disableAlphaBlend);
}

BlendAttachmentKey detail::canonicalizeBlendAttachmentKey(BlendAttachmentKey key) noexcept {
  const auto canon = convert::generated::canonicalizeBlendKey(convert::generated::CanonicalBlendKey{
      .pixelFormat = key.pixelFormat,
      .blendingEnabled = key.blendingEnabled,
      .rgbBlendOperation = key.rgbBlendOperation,
      .alphaBlendOperation = key.alphaBlendOperation,
      .sourceRGBBlendFactor = key.sourceRGBBlendFactor,
      .destinationRGBBlendFactor = key.destinationRGBBlendFactor,
      .sourceAlphaBlendFactor = key.sourceAlphaBlendFactor,
      .destinationAlphaBlendFactor = key.destinationAlphaBlendFactor,
      .colorWriteMask = key.colorWriteMask,
  });
  BlendAttachmentKey out{};
  out.pixelFormat = canon.pixelFormat;
  out.blendingEnabled = canon.blendingEnabled;
  out.rgbBlendOperation = canon.rgbBlendOperation;
  out.alphaBlendOperation = canon.alphaBlendOperation;
  out.sourceRGBBlendFactor = canon.sourceRGBBlendFactor;
  out.destinationRGBBlendFactor = canon.destinationRGBBlendFactor;
  out.sourceAlphaBlendFactor = canon.sourceAlphaBlendFactor;
  out.destinationAlphaBlendFactor = canon.destinationAlphaBlendFactor;
  out.colorWriteMask = canon.colorWriteMask;
  return out;
}

ShaderVariantKey detail::makeFillPipelineKey(u32 pixelFormat, u32 sampleCount) noexcept {
  ShaderVariantKey key{};
  key.vsIdentityHash = kFillPipelineKeyTag;
  key.psIdentityHash = kFillPipelineKeyTag;
  key.colorFormats[0] = pixelFormat;
  key.blend[0].pixelFormat = pixelFormat;
  key.sampleCount = std::max(1u, sampleCount);
  finalizeShaderVariantKeyHash(key);
  return key;
}

ShaderVariantKey detail::makeDepthStencilClearPipelineKey(u32 depthFormat, u32 stencilFormat,
                                                          u32 sampleCount, bool writeDepth,
                                                          bool writeStencil) noexcept {
  constexpr u64 kDepthStencilClearPipelineKeyTag = 0x6473636c725f7073ull;
  ShaderVariantKey key{};
  key.vsIdentityHash = kDepthStencilClearPipelineKeyTag;
  key.psIdentityHash = kDepthStencilClearPipelineKeyTag ^
                       ((static_cast<u64>(writeDepth) << 1u) | static_cast<u64>(writeStencil));
  key.sampleCount = std::max(1u, sampleCount);
  key.depthFormat = depthFormat;
  key.stencilFormat = stencilFormat;
  finalizeShaderVariantKeyHash(key);
  // Like the color-fill key, the write mask and attachment formats already
  // identify the generated source. Keep this noexcept value transform
  // allocation-free; materialize MSL only on the cache-miss path.
  return key;
}

ShaderVariantKey detail::makeInPassClearPipelineKey(const std::array<u32, 4>& colorFormats,
                                                    u32 sampleCount, std::uint8_t colorWriteMask,
                                                    bool writeDepth, bool writeStencil) noexcept {
  constexpr u64 kInPassClearPipelineKeyTag = 0x6970636c725f7073ull;  // "ipclr_ps"
  const std::uint8_t cm = static_cast<std::uint8_t>(colorWriteMask & 0xfu);
  ShaderVariantKey key{};
  key.vsIdentityHash = kInPassClearPipelineKeyTag;
  key.psIdentityHash = kInPassClearPipelineKeyTag ^
                       ((static_cast<u64>(cm) << 2u) | (static_cast<u64>(writeDepth) << 1u) |
                        static_cast<u64>(writeStencil));
  key.sampleCount = std::max(1u, sampleCount);
  for (std::size_t i = 0u; i < 4u; ++i) {
    key.colorFormats[i] = colorFormats[i];
    key.blend[i].pixelFormat = colorFormats[i];
    key.blend[i].colorWriteMask = (colorFormats[i] != 0u && (cm & (1u << i)) != 0u) ? 0xfu : 0u;
  }
  finalizeShaderVariantKeyHash(key);
  return key;
}

ShaderVariantKey detail::makeStretchPipelineKey(const core::StretchRectDesc& stretch,
                                                u32 pixelFormat) noexcept {
  constexpr u64 kStretchPipelineKeyTag = 0x737472657463685full;
  ShaderVariantKey key{};
  u64 h = stretch.linear ? 1u : 0u;
  if (core::isYuvFormat(stretch.sourceFormat)) {
    h |= (static_cast<u64>(stretch.sourceFormat) << 8u);
  } else if (const auto swz = convert::generated::lookupShaderReadSwizzle(stretch.sourceFormat);
             swz.has_value()) {
    const u64 packed = (static_cast<u64>(static_cast<std::uint8_t>(swz->r)) & 0x7ull) |
                       ((static_cast<u64>(static_cast<std::uint8_t>(swz->g)) & 0x7ull) << 3u) |
                       ((static_cast<u64>(static_cast<std::uint8_t>(swz->b)) & 0x7ull) << 6u) |
                       ((static_cast<u64>(static_cast<std::uint8_t>(swz->a)) & 0x7ull) << 9u);
    h |= (1ull << 24u) | (packed << 8u);
  }
  key.vsIdentityHash = kStretchPipelineKeyTag;
  key.psIdentityHash = h;
  key.textured = true;
  key.linear = stretch.linear;
  key.sampleCount = std::max(1u, stretch.destinationSampleCount);
  key.colorFormats[0] = pixelFormat;
  key.blend[0].pixelFormat = pixelFormat;
  finalizeShaderVariantKeyHash(key);
  return key;
}

std::size_t BlendAttachmentKeyHash::operator()(const BlendAttachmentKey& key) const noexcept {
  u64 hash = kFnvOffset;
  hash = mix(hash, static_cast<u64>(key.blendingEnabled));
  hash = mix(hash, key.rgbBlendOperation);
  hash = mix(hash, key.alphaBlendOperation);
  hash = mix(hash, key.sourceRGBBlendFactor);
  hash = mix(hash, key.destinationRGBBlendFactor);
  hash = mix(hash, key.sourceAlphaBlendFactor);
  hash = mix(hash, key.destinationAlphaBlendFactor);
  hash = mix(hash, key.colorWriteMask);
  hash = mix(hash, key.pixelFormat);
  return static_cast<std::size_t>(hash);
}

std::size_t StencilFaceKeyHash::operator()(const StencilFaceKey& key) const noexcept {
  u64 hash = kFnvOffset;
  hash = mix(hash, static_cast<u64>(key.enabled));
  hash = mix(hash, key.compareFunction);
  hash = mix(hash, key.failureOperation);
  hash = mix(hash, key.depthFailureOperation);
  hash = mix(hash, key.passOperation);
  hash = mix(hash, key.readMask);
  hash = mix(hash, key.writeMask);
  return static_cast<std::size_t>(hash);
}

u64 computeCanonicalShaderVariantKeyHash(const ShaderVariantKey& key) noexcept {
  u64 hash = kFnvOffset;
  hash = mix(hash, key.vsIdentityHash);
  hash = mix(hash, key.psIdentityHash);
  hash = mix(hash, key.declLayoutHash);
  hash = mix(hash, key.fvf);
  hash = mix(hash, static_cast<u64>(key.clipPlaneMask));
  hash = mix(hash, static_cast<u64>(key.ps1ProjectedDivisorPacked));
  hash = mix(hash, key.vertexSourceHash);
  hash = mix(hash, key.fragmentSourceHash);
  hash = mix(hash, key.emitterVersion);
  hash = mix(hash, key.sourceLayoutVersion);
  hash = mix(hash, key.debugEnvSchemaVersion);
  hash = mix(hash, key.debugEnvKey);
  hash = mix(hash, static_cast<u64>(key.textured));
  hash = mix(hash, key.textureMask);
  hash = mix(hash, static_cast<u64>(key.linear));
  hash = mix(hash, static_cast<u64>(key.clipPlanes));
  // Depth-as-texture stages use depth2d<float> declarations and scalar
  // sample widening; keep them in a distinct PSO cache lane.
  hash = mix(hash, key.sampledDepthTextureMask);
  hash = mix(hash, static_cast<u64>(key.shadowCompareMask));
  // fogActive and alphaTestActive gate compile-time fragment tails (2x each):
  // opaque draws omit discard_fragment() to keep AGX Early-Z / HSR active,
  // while alpha-tested draws share one runtime fsVolatile.alphaTest switch
  // across all 8 compare funcs.
  hash = mix(hash, static_cast<u64>(key.fogActive));
  hash = mix(hash, static_cast<u64>(key.alphaTestActive));
  hash = mix(hash, static_cast<u64>(key.fogConfig));
  hash = mix(hash, static_cast<u64>(key.alphaTestFunc));
  hash = mix(hash, static_cast<u64>(key.alphaToCoverage));
  hash = mix(hash, static_cast<u64>(key.multisampleMaskActive));
  hash = mix(hash, static_cast<u64>(key.vsDirectBankedFloat));
  hash = mix(hash, static_cast<u64>(key.psDirectBankedFloat));
  // gap_d3d9 B.3: the LOD-bias gate bit participates in the key hash so the
  // bias-on (slot-4 + bias()) and bias-off (plain sample) variants of the same
  // shader hit distinct cache slots.
  hash = mix(hash, static_cast<u64>(key.samplerLodBias));
  hash = mix(hash, static_cast<u64>(key.pointSpriteActive));
  hash = mix(hash, static_cast<u64>(key.flatShading));
  hash = mix(hash, static_cast<u64>(pipeline::generated::archiveBackendNamespace(key.airBackend)));
  // ATI FETCH4 changes the fragment sampling operation and must therefore be
  // part of the PSO identity even when the underlying shader bytecode is the
  // same. GET1/ordinary numeric LOD-bias states leave this mask clear.
  hash = mix(hash, key.fetch4SamplerMask);
  // Diagnostic depth-only backend-shape probe: fragmentless and ordinary
  // draw PSOs must never alias even when their shader/input state matches.
  hash = mix(hash, static_cast<u64>(key.fragmentlessDepthOnly));
  for (std::size_t r = 0; r < key.fusedTileInputSamplers.size(); ++r) {
    hash = mix(hash, static_cast<u64>(key.fusedTileInputSamplers[r]));
    hash = mix(hash, static_cast<u64>(key.fusedTileLogicalSlots[r]));
    hash = mix(hash, static_cast<u64>(key.fusedTilePixelFormats[r]));
  }
  hash = mix(hash, static_cast<u64>(key.usesColorAttachmentMapping));
  hash = mix(hash, key.vsOutLayoutKey);
  hash = mix(hash, key.x8AlphaOneTextureMask);
  hash = mix(hash, key.floatRtOneFillPacked);
  hash = mix(hash, static_cast<u64>(key.halfSampleSafeMask));
  hash = mix(hash, static_cast<u64>(key.ditherTargetPacked));
  hash = mix(hash, static_cast<u64>(key.meshEmulationMode));
  hash = mix(hash, static_cast<u64>(key.useStageInVertexFetch));
  hash = mix(hash, key.vertexDescriptorHash);
  hash = mix(hash, key.sampleCount);
  for (auto type : key.textureTypes) {
    hash = mix(hash, type);
  }
  for (auto fmt : key.colorFormats) {
    hash = mix(hash, fmt);
  }
  for (const auto& b : key.blend) {
    hash = mix(hash, static_cast<u64>(b.blendingEnabled));
    hash = mix(hash, b.rgbBlendOperation);
    hash = mix(hash, b.alphaBlendOperation);
    hash = mix(hash, b.sourceRGBBlendFactor);
    hash = mix(hash, b.destinationRGBBlendFactor);
    hash = mix(hash, b.sourceAlphaBlendFactor);
    hash = mix(hash, b.destinationAlphaBlendFactor);
    hash = mix(hash, b.colorWriteMask);
    hash = mix(hash, b.pixelFormat);
  }
  hash = mix(hash, key.depthFormat);
  hash = mix(hash, key.stencilFormat);
  return hash;
}

void finalizeShaderVariantKeyHash(ShaderVariantKey& key) noexcept {
  key.hash = computeCanonicalShaderVariantKeyHash(key);
}

std::size_t ShaderVariantKeyHash::operator()(const ShaderVariantKey& key) const noexcept {
  const bool measure = perf::enabled() && perf::psoCacheDiagnosticsEnabled();
  const auto started =
      measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  const u64 hash = computeCanonicalShaderVariantKeyHash(key);
  if (measure) {
    perf::countShaderVariantKeyHashCpuTime(
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - started)
                                       .count()));
  }
  return static_cast<std::size_t>(hash);
}

std::size_t DepthStencilKeyHash::operator()(const DepthStencilKey& key) const noexcept {
  u64 hash = kFnvOffset;
  hash = mix(hash, static_cast<u64>(key.depthEnable));
  hash = mix(hash, static_cast<u64>(key.depthWrite));
  hash = mix(hash, key.depthFunc);
  StencilFaceKeyHash faceHash{};
  hash = mix(hash, static_cast<u64>(faceHash(key.front)));
  hash = mix(hash, static_cast<u64>(faceHash(key.back)));
  return static_cast<std::size_t>(hash);
}

std::size_t SamplerKeyHash::operator()(const SamplerKey& key) const noexcept {
  u64 hash = kFnvOffset;
  hash = mix(hash, key.states.hash);
  hash = mix(hash, key.states.count);
  hash = mix(hash, static_cast<u64>(key.states.overflow));
  const auto count = std::min<std::size_t>(key.states.count, key.states.entries.size());
  for (std::size_t i = 0; i < count; ++i) {
    hash = mix(hash, key.states.entries[i].state);
    hash = mix(hash, key.states.entries[i].value);
  }
  hash = mix(hash, key.lodMinClampBits);
  hash = mix(hash, static_cast<u64>(key.depthCompare));
  return static_cast<std::size_t>(hash);
}

ShaderVariantKey makeShaderVariantKey(core::FlatDrawStateView state,
                                      std::span<const u32> colorFormats,
                                      std::span<const BlendAttachmentKey> blendAttachments,
                                      u32 depthFormat, u32 stencilFormat,
                                      std::optional<bool> forceTextureWhiteOverride,
                                      u32 psUsedSamplerMask,
                                      std::optional<bool> airBackendOverride) {
  const auto& hot = *state.hot;
  const auto& shader = state.shaderContext();
  const auto& vertexDecl = shader.vertexDecl;
  const auto& vertexShader = shader.vertexShader;
  const auto& pixelShader = shader.pixelShader;
  ShaderVariantKey key{};
  key.emitterVersion = kShaderEmitterVersion;
  key.sourceLayoutVersion = kShaderSourceLayoutVersion;
  key.debugEnvSchemaVersion = kShaderDebugEnvSchemaVersion;
  key.debugEnvKey = currentShaderSourceDebugEnvKey(forceTextureWhiteOverride);
  const auto layout = vertexShader.isFfpVertex() ? ffp::decodeFixedFunctionVertexLayout(vertexDecl)
                                                 : std::optional<ffp::FixedFunctionVertexLayout>{};
  const u64 layoutHash = layout ? layout->hash : ffp::hashVertexDeclaration(vertexDecl);
  const u64 pixelBackendIdentity = detail::makeBackendShaderIdentityHash(pixelShader);
  if (perf::psoCacheDiagnosticsEnabled()) {
    constexpr u64 kDiagnosticFnvOffset = 1469598103934665603ull;
    constexpr u64 kDiagnosticFnvPrime = 1099511628211ull;
    const auto mixDiagnosticAxis = [](u64 hash, u64 value) noexcept {
      hash ^= value;
      return hash * kDiagnosticFnvPrime;
    };
    u64 vertexElementLayoutHash =
        mixDiagnosticAxis(kDiagnosticFnvOffset, vertexDecl.elements.size());
    for (const auto& element : vertexDecl.elements) {
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.stream);
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.offset);
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.type);
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.method);
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.usage);
      vertexElementLayoutHash = mixDiagnosticAxis(vertexElementLayoutHash, element.usageIndex);
    }
    u64 extraStreamOffsetsHash = kDiagnosticFnvOffset;
    u64 extraStreamStridesHash = kDiagnosticFnvOffset;
    for (std::size_t stream = 1; stream < vertexDecl.streams.size(); ++stream) {
      extraStreamOffsetsHash =
          mixDiagnosticAxis(extraStreamOffsetsHash, vertexDecl.streams[stream].offset);
      extraStreamStridesHash =
          mixDiagnosticAxis(extraStreamStridesHash, vertexDecl.streams[stream].stride);
    }
    diagnostics::observePsoBackendIdentityAxes(diagnostics::PsoBackendIdentityAxes{
        .vertexShaderIdentityHash = vertexShader.hash,
        .pixelShaderIdentityHash = pixelBackendIdentity,
        .clipPlaneMask = hot.clipPlaneMask,
        .vertexLayoutHash = layoutHash,
        .vertexElementLayoutHash = vertexElementLayoutHash,
        .stream0Offset = vertexDecl.streams[0].offset,
        .extraStreamOffsetsHash = extraStreamOffsetsHash,
        .stream0Stride = vertexDecl.streams[0].stride,
        .extraStreamStridesHash = extraStreamStridesHash,
        .fvf = vertexDecl.fvf,
        .depthFormat = depthFormat,
        .stencilFormat = stencilFormat,
    });
  }
  u64 variantHash = kFnvOffset;
  variantHash = mix(variantHash, vertexShader.hash);
  variantHash = mix(variantHash, pixelBackendIdentity);
  variantHash = mix(variantHash, hot.clipPlaneMask);
  variantHash = mix(variantHash, depthFormat);
  variantHash = mix(variantHash, stencilFormat);
  variantHash = mix(variantHash, layoutHash);
  variantHash = mix(variantHash, vertexDecl.fvf);
  key.hash = variantHash;
  key.vsIdentityHash = vertexShader.hash;
  key.psIdentityHash = pixelBackendIdentity;
  key.declLayoutHash = layoutHash;
  key.fvf = vertexDecl.fvf;
  key.clipPlaneMask = static_cast<std::uint8_t>(hot.clipPlaneMask);
  key.textureMask = drawshader::activeFragmentTextureMaskForShader(pixelShader, hot.textureMask);
  key.textured = key.textureMask != 0;
  // Sampler filtering is a sampler-state property, not a draw PSO property.
  // The stretch path has its own key and retains its linear bit; general draw
  // PSOs must not fan out for min/mag filter changes.
  key.linear = false;
  key.clipPlanes = hot.clipPlaneMask != 0;
  // Compile-time fragment fog and alpha-test tail gates. Read the same
  // single-source predicates as makeShaderSourceContext and state uploads
  // (dxmt9_draw_state), so emitted MSL, PSO keys, and uploaded constants
  // stay in lockstep. Alpha-test compare-func toggles reuse the alpha-active PSO.
  const bool fogAllowed = state::pixelShaderAllowsFfpFog(pixelShader);
  key.fogActive = fogAllowed && state::fragmentFogCouldApply(hot.renderStates);
  key.alphaTestFunc = state::resolveFragmentAlphaTestMode(hot.renderStates);
  key.alphaTestActive = key.alphaTestFunc != 0u;
  key.fogConfig = fogAllowed ? state::resolveFragmentFogConfig(hot.renderStates) : 0u;
  key.flatShading = core::flatStateOr(hot.renderStates, core::RS_SHADE_MODE,
                                      static_cast<u32>(core::ShadeMode::Gouraud)) ==
                    static_cast<u32>(core::ShadeMode::Flat);
  // R-FORMAT-13: alpha-to-coverage is driven by the cross-vendor render-state
  // hack on D3DRS_ADAPTIVETESS_Y. Writing the ATOC FOURCC (or the ATI A2M1
  // alias) enables it; 0, the A2M0 alias, or any other value leaves it
  // disabled and reverts the render state to its ordinary meaning. The bit is
  // mixed into ShaderVariantKeyHash, so enabled vs disabled draws hit distinct
  // PSO cache slots, and the backend stamps Metal alphaToCoverageEnabled from
  // it (the getOrBuildDrawPipeline build site sets info.alpha_to_coverage_enabled).
  const u32 adaptiveTessY = core::flatStateOr(hot.renderStates, core::RS_ADAPTIVETESS_Y, 0u);
  const u32 pointSize = core::flatStateOr(hot.renderStates, core::RS_POINTSIZE, 0u);
  key.alphaToCoverage = convert::generated::alphaToCoverageEnabled(adaptiveTessY, pointSize);
  // gap_d3d9 B.3: PSO-variant gate for D3DSAMP_MIPMAPLODBIAS. Set from the
  // single predicate so bias-on and bias-off draws hash to distinct PSOs and
  // the slot-4 SamplerLodBias param + bias() sampling are emitted only when a
  // sampler actually carries a non-zero LOD bias. The same predicate gates the
  // encoder's slot-4 bind, keeping declaration and binding in lockstep.
  {
    const auto& cfg = util::runtimeConfig();
    bool lodBiasNonzero = false;
    u32 m = psUsedSamplerMask & 0xffffu;
    while (m != 0u) {
      const u32 stage = static_cast<u32>(std::countr_zero(m));
      m &= m - 1u;
      const u32 rawBias =
          core::flatStateOr(hot.samplerStates[stage], core::SAMP_MIPMAP_LOD_BIAS, 0u);
      if (convert::computeEffectiveSamplerLodBias(rawBias, cfg.samplerLodBias,
                                                  cfg.clampNegativeLodBias) != 0.0f) {
        lodBiasNonzero = true;
        break;
      }
    }
    key.samplerLodBias = lodBiasNonzero;
  }
  key.sampleCount = std::max(1u, hot.colorAttachments[0].sampleCount);
  {
    const u32 msMask = core::flatStateOr(hot.renderStates, core::RS_MULTISAMPLE_MASK, 0xffffffffu);
    key.multisampleMaskActive = convert::generated::multisampleMaskActive(key.sampleCount, msMask);
  }
  for (std::size_t i = 0; i < core::kMaxTextureStages; ++i) {
    key.textureTypes[i] = core::flatStateOr(hot.textureStageStates[i], core::TSS_TEXTURE_TYPE,
                                            static_cast<u32>(core::TextureType::TwoD));
  }
  for (std::size_t i = 0; i < core::kMaxRenderTargets; ++i) {
    key.colorFormats[i] = i < colorFormats.size() ? colorFormats[i] : 0u;
    if (i < blendAttachments.size()) {
      // Keep backend descriptor identity canonical at the final key boundary,
      // so callers that assemble a key directly cannot accidentally re-open
      // inactive blend or unattached-RT fanout.
      key.blend[i] = detail::canonicalizeBlendAttachmentKey(blendAttachments[i]);
    }
  }
  key.depthFormat = depthFormat;
  key.stencilFormat = stencilFormat;
  key.ditherTargetPacked = convert::packDitherTargetKinds(
      core::flatStateOr(hot.renderStates, core::RS_DITHER_ENABLE, 0u) != 0u, colorFormats);
  key.airBackend = airBackendOverride ? *airBackendOverride : shaders::useAirShaderBackend();
  finalizeShaderVariantKeyHash(key);
  return key;
}

ShaderVariantKey makeDirectShaderVariantKey(const DirectShaderVariantKeyInput& input) {
  const auto stateOr = [&](u32 key, u32 fallback) noexcept -> u32 {
    return key < input.renderStates.size() ? input.renderStates[key] : fallback;
  };
  ShaderVariantKey key{};
  key.emitterVersion = kShaderEmitterVersion;
  key.sourceLayoutVersion = kShaderSourceLayoutVersion;
  key.debugEnvSchemaVersion = kShaderDebugEnvSchemaVersion;
  key.debugEnvKey = currentShaderSourceDebugEnvKey(input.forceTextureWhiteOverride);
  const u64 pixelBackendIdentity = detail::makeBackendShaderIdentityHash(input.pixelShader);
  u64 variantHash = kFnvOffset;
  variantHash = mix(variantHash, input.vertexShader.hash);
  variantHash = mix(variantHash, pixelBackendIdentity);
  variantHash = mix(variantHash, input.clipPlaneMask);
  variantHash = mix(variantHash, input.depthFormat);
  variantHash = mix(variantHash, input.stencilFormat);
  variantHash = mix(variantHash, input.declLayoutHash);
  variantHash = mix(variantHash, input.fvf);
  key.hash = variantHash;
  key.vsIdentityHash = input.vertexShader.hash;
  key.psIdentityHash = pixelBackendIdentity;
  key.declLayoutHash = input.declLayoutHash;
  key.fvf = input.fvf;
  key.clipPlaneMask = static_cast<std::uint8_t>(input.clipPlaneMask);
  const u32 maskedNonNullTex = input.nonNullTextureMask & input.psUsedSamplerMask;
  key.textureMask =
      drawshader::activeFragmentTextureMaskForShader(input.pixelShader, maskedNonNullTex);
  key.textured = key.textureMask != 0;
  key.linear = false;
  key.clipPlanes = input.clipPlaneMask != 0;
  const bool fogAllowed = state::pixelShaderAllowsFfpFog(input.pixelShader);
  key.fogActive = fogAllowed && state::fragmentFogCouldApply(input.renderStates);
  key.alphaTestFunc = state::resolveFragmentAlphaTestMode(input.renderStates);
  key.alphaTestActive = key.alphaTestFunc != 0u;
  key.fogConfig = fogAllowed ? state::resolveFragmentFogConfig(input.renderStates) : 0u;
  key.flatShading = stateOr(core::RS_SHADE_MODE, static_cast<u32>(core::ShadeMode::Gouraud)) ==
                    static_cast<u32>(core::ShadeMode::Flat);
  const u32 adaptiveTessY = stateOr(core::RS_ADAPTIVETESS_Y, 0u);
  const u32 pointSize = stateOr(core::RS_POINTSIZE, 0u);
  key.alphaToCoverage = convert::generated::alphaToCoverageEnabled(adaptiveTessY, pointSize);
  bool lodBiasNonzero = false;
  if (input.samplerStates) {
    const auto& cfg = util::runtimeConfig();
    u32 m = input.psUsedSamplerMask & 0xffffu;
    while (m != 0u) {
      const u32 stage = static_cast<u32>(std::countr_zero(m));
      m &= m - 1u;
      const u32 rawBias = (*input.samplerStates)[stage][core::SAMP_MIPMAP_LOD_BIAS];
      if (convert::computeEffectiveSamplerLodBias(rawBias, cfg.samplerLodBias,
                                                  cfg.clampNegativeLodBias) != 0.0f) {
        lodBiasNonzero = true;
        break;
      }
    }
  }
  key.samplerLodBias = lodBiasNonzero;
  key.airBackend =
      input.airBackendOverride ? *input.airBackendOverride : shaders::useAirShaderBackend();
  key.useStageInVertexFetch = input.useStageInVertexFetch;
  key.vertexDescriptorHash = input.vertexDescriptorHash;
  key.sampleCount = std::max(1u, input.sampleCount);
  {
    const u32 msMask = stateOr(core::RS_MULTISAMPLE_MASK, 0xffffffffu);
    key.multisampleMaskActive = convert::generated::multisampleMaskActive(key.sampleCount, msMask);
  }
  static_assert(static_cast<u32>(core::TextureType::TwoD) == 0u);
  if (input.psUsesTextureTypes && input.boundTexShapes) {
    u32 m = input.psUsedSamplerMask & ((1u << core::kMaxTextureStages) - 1u);
    while (m != 0u) {
      const u32 i = static_cast<u32>(std::countr_zero(m));
      m &= m - 1u;
      const std::uint8_t shape = (*input.boundTexShapes)[i];
      key.textureTypes[i] =
          (shape & 1u) != 0u ? static_cast<u32>(static_cast<core::TextureType>((shape >> 1) & 0x7u))
                             : static_cast<u32>(core::TextureType::TwoD);
    }
  }
  const bool blendEnabled = stateOr(core::RS_ALPHABLEND_ENABLE, 0u) != 0u;
  const bool separateAlphaBlend =
      blendEnabled && stateOr(core::RS_SEPARATE_ALPHA_BLEND_ENABLE, 0u) != 0u;
  const u32 rawRgbOp =
      blendEnabled ? stateOr(core::RS_BLEND_OP, static_cast<u32>(core::BlendOp::Add)) : 1u;
  const u32 rawAlphaOp = separateAlphaBlend ? stateOr(core::RS_BLEND_OP_ALPHA, rawRgbOp) : rawRgbOp;
  const u32 rawSrcRgb =
      blendEnabled ? stateOr(core::RS_SRC_BLEND, static_cast<u32>(core::BlendFactor::One)) : 2u;
  const u32 rawDstRgb =
      blendEnabled ? stateOr(core::RS_DEST_BLEND, static_cast<u32>(core::BlendFactor::Zero)) : 1u;
  const u32 rawSrcAlpha =
      separateAlphaBlend ? stateOr(core::RS_SRC_BLEND_ALPHA, rawSrcRgb) : rawSrcRgb;
  const u32 rawDstAlpha =
      separateAlphaBlend ? stateOr(core::RS_DEST_BLEND_ALPHA, rawDstRgb) : rawDstRgb;
  constexpr std::array<u32, core::kMaxRenderTargets> kColorWriteSlots = {
      core::RS_COLOR_WRITE_ENABLE,
      core::RS_COLOR_WRITE_ENABLE1,
      core::RS_COLOR_WRITE_ENABLE2,
      core::RS_COLOR_WRITE_ENABLE3,
  };
  for (std::size_t i = 0; i < core::kMaxRenderTargets; ++i) {
    const u32 fmt = i < input.colorFormats.size() ? input.colorFormats[i] : 0u;
    key.colorFormats[i] = fmt;
    if (fmt == 0u) continue;
    const auto resolved = convert::generated::resolveBlendKey(
        fmt, blendEnabled, separateAlphaBlend, rawRgbOp, rawAlphaOp, rawSrcRgb, rawDstRgb,
        rawSrcAlpha, rawDstAlpha, stateOr(kColorWriteSlots[i], 0xfu));
    auto& blend = key.blend[i];
    blend.blendingEnabled = resolved.blendingEnabled;
    blend.rgbBlendOperation = resolved.rgbBlendOperation;
    blend.alphaBlendOperation = resolved.alphaBlendOperation;
    blend.sourceRGBBlendFactor = resolved.sourceRGBBlendFactor;
    blend.destinationRGBBlendFactor = resolved.destinationRGBBlendFactor;
    blend.sourceAlphaBlendFactor = resolved.sourceAlphaBlendFactor;
    blend.destinationAlphaBlendFactor = resolved.destinationAlphaBlendFactor;
    blend.colorWriteMask = resolved.colorWriteMask;
    blend.pixelFormat = resolved.pixelFormat;
  }
  key.depthFormat = input.depthFormat;
  key.stencilFormat = input.stencilFormat;
  key.ditherTargetPacked =
      convert::packDitherTargetKinds(stateOr(core::RS_DITHER_ENABLE, 0u) != 0u, input.colorFormats);
  finalizeShaderVariantKeyHash(key);
  return key;
}

DepthStencilKey makeDepthStencilKey(core::FlatDrawStateView state) {
  const auto& rs = state.hot->renderStates;
  DepthStencilKey key;
  if (debug::forceVisibleDraw()) {
    return key;
  }
  key.depthEnable = core::flatStateOr(rs, core::RS_Z_ENABLE, 0u) != 0;
  key.depthWrite = convert::generated::depthCanWrite(
      /*hasDepth=*/true, key.depthEnable, core::flatStateOr(rs, core::RS_Z_WRITE_ENABLE, 0u) != 0);
  key.depthFunc = key.depthEnable ? core::flatStateOr(rs, core::RS_Z_FUNC,
                                                      static_cast<u32>(core::CompareFunc::Always))
                                  : static_cast<u32>(core::CompareFunc::Always);
  key.front.enabled = core::flatStateOr(rs, core::RS_STENCIL_ENABLE, 0u) != 0;
  key.front.compareFunction =
      core::flatStateOr(rs, core::RS_STENCIL_FUNC, static_cast<u32>(core::CompareFunc::Always));
  key.front.failureOperation =
      core::flatStateOr(rs, core::RS_STENCIL_FAIL, static_cast<u32>(core::StencilOp::Keep));
  key.front.depthFailureOperation =
      core::flatStateOr(rs, core::RS_STENCIL_ZFAIL, static_cast<u32>(core::StencilOp::Keep));
  key.front.passOperation =
      core::flatStateOr(rs, core::RS_STENCIL_PASS, static_cast<u32>(core::StencilOp::Keep));
  key.front.readMask = core::flatStateOr(rs, core::RS_STENCIL_MASK, 0xffu);
  key.front.writeMask = core::flatStateOr(rs, core::RS_STENCIL_WRITEMASK, 0xffu);
  const bool twoSided = convert::generated::effectiveTwoSidedStencil(
      core::flatStateOr(rs, core::RS_TWO_SIDED_STENCIL_MODE, 0u) != 0,
      core::flatStateOr(rs, core::RS_CULL_MODE, static_cast<u32>(core::CullMode::Ccw)));
  if (twoSided) {
    key.back.compareFunction =
        core::flatStateOr(rs, core::RS_STENCIL_CCW_FUNC, key.front.compareFunction);
    key.back.failureOperation =
        core::flatStateOr(rs, core::RS_STENCIL_CCW_FAIL, key.front.failureOperation);
    key.back.depthFailureOperation =
        core::flatStateOr(rs, core::RS_STENCIL_CCW_ZFAIL, key.front.depthFailureOperation);
    key.back.passOperation =
        core::flatStateOr(rs, core::RS_STENCIL_CCW_PASS, key.front.passOperation);
  } else {
    key.back.compareFunction = key.front.compareFunction;
    key.back.failureOperation = key.front.failureOperation;
    key.back.depthFailureOperation = key.front.depthFailureOperation;
    key.back.passOperation = key.front.passOperation;
  }
  key.back.readMask = key.front.readMask;
  key.back.writeMask = key.front.writeMask;
  key.back.enabled = key.front.enabled;
  return key;
}

}  // namespace dxmt9::pipeline
