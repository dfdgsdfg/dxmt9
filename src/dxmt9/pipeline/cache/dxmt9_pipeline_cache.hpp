#pragma once

// Pipeline state cache — keys draw/fill/stretch render pipelines by their
// variant signature, plus depth/stencil states by their D3D9 key. Lifted
// out of backend_metal.mm's anonymous namespace so the cache has a named
// home matching dxmt's architecture (dxmt has equivalents scattered across
// dxmt_pipeline.cpp / dxmt_sampler.cpp / dxmt_depth_stencil_state.cpp).
//
// The pipeline-builder CLOSURES still live on MetalBackendDevice (they
// capture wrappedDevice_ / shaderArchive_); this class is the storage +
// the depth/stencil state builder.

#include "dxmt9/core.hpp"
#include "dxmt9/thread_safety.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "metal_base/dxmt9_objc_handle.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace dxmt9 {
namespace resources {
class Pool;
}
}  // namespace dxmt9

namespace dxmt9::pipeline {

using u32 = std::uint32_t;
using u64 = std::uint64_t;

// Shader-source identity that is orthogonal to D3D9 input state. Bump the
// emitter/layout versions when MSL text or host-visible source layout changes;
// debugEnvKey covers source-affecting env toggles for the current process.
// v10: MSL 3.2 compile profile upgrade (MTLLanguageVersion3_2 on macOS 15+).
// v9: Default-on pair-local VSOut trimming + scalarized non-indexed VS temps/texcoords.
// v8: AGX scalar SFU/sincos/saturate/swizzle lowering + conditional Early-Z
// sample_mask and alphaTestActive gating.
// v7/layout v4: DrawVolatile.vsBoolMask / FsVolatile.psBoolMask carry bool
// constants (b0..b15) so constant-buffer-0 uploads never need the trailing
// bool array.
// v6: D3D9 RCP/RSQ preserve signed/zero edge semantics without epsilon clamps.
// v28: Direct AIR zero-bitcast scalar const-bank loads, `arcp`-only guarded
// `Rcp`, and FXC `trunc` + `MOVA` direct `fptosi` lowering.
// v27: Pass 5 certified conditional-block scheduling split (`splitHeavyCondBlocks`)
// eliminates register spills in heavy pure `if` arms (e.g. Unigine Heaven SSDO).
// v5: D3DSPDM_PARTIALPRECISION remains decoded metadata but no longer forces
// an eager float4(half4(...)) destination conversion.
// v5: certified `_pp` selective FP16 ALU cluster lowering (`DXMT9_PP_FP16`,
// default OFF; opt-in via `DXMT9_PP_FP16=1`).
// v4: depth-as-texture fragment resources use Metal depth2d declarations and
// scalar-to-float4 sample widening (DF16/DF24/INTZ).
// v3: H228 single-variant alpha test — the fragment alpha-test tail reads the
// per-draw FsVolatile immediate at fragment buffer 5 (new prelude struct +
// entry-point param) instead of FfpPsConsts, and the alpha-test variant-key
// bit is gone.
// Debug-env schema v3 retires four rejected translated-VS/VSOut diagnostic
// axes; the remaining key covers only live source-affecting env surfaces.
inline constexpr u32 kShaderEmitterVersion = 28u;
inline constexpr u32 kShaderSourceLayoutVersion = 6u;
inline constexpr u32 kShaderDebugEnvSchemaVersion = 5u;

struct BlendAttachmentKey {
  bool blendingEnabled = false;
  u32 rgbBlendOperation = static_cast<u32>(core::BlendOp::Add);
  u32 alphaBlendOperation = static_cast<u32>(core::BlendOp::Add);
  u32 sourceRGBBlendFactor = static_cast<u32>(core::BlendFactor::One);
  u32 destinationRGBBlendFactor = static_cast<u32>(core::BlendFactor::Zero);
  u32 sourceAlphaBlendFactor = static_cast<u32>(core::BlendFactor::One);
  u32 destinationAlphaBlendFactor = static_cast<u32>(core::BlendFactor::Zero);
  u32 colorWriteMask = 0xfu;
  u32 pixelFormat = 0;

  friend bool operator==(const BlendAttachmentKey&, const BlendAttachmentKey&) = default;
};

struct BlendAttachmentKeyHash {
  std::size_t operator()(const BlendAttachmentKey& key) const noexcept;
};

struct StencilFaceKey {
  bool enabled = false;
  u32 compareFunction = static_cast<u32>(core::CompareFunc::Always);
  u32 failureOperation = static_cast<u32>(core::StencilOp::Keep);
  u32 depthFailureOperation = static_cast<u32>(core::StencilOp::Keep);
  u32 passOperation = static_cast<u32>(core::StencilOp::Keep);
  u32 readMask = 0xffu;
  u32 writeMask = 0xffu;

  friend bool operator==(const StencilFaceKey&, const StencilFaceKey&) = default;
};

struct StencilFaceKeyHash {
  std::size_t operator()(const StencilFaceKey& key) const noexcept;
};

// PSO cache key. The FFP variant-key contribution is indirect: when the
// PE state contains a fixed-function shader stage the corresponding
// `core::FfpVertexKey` / `core::FfpPixelKey` is wrapped in a
// `core::ShaderRef`, the shader-source generator (`dxmt9_ffp_shaders.cpp`)
// emits MSL text that is content-hashed into `vertexSourceHash` /
// `fragmentSourceHash` here. The determinism contract on the FFP keys
// (same `DeviceState` -> same key -> same source text -> same source
// hash) is therefore load-bearing for the PSO cache hit rate. See the
// header comments on `core::FfpVertexKey` / `core::FfpPixelKey` in
// `include/dxmt9/core_constants.hpp` for the canonical builders and the
// dedicated regression tests.
struct ShaderVariantKey {
  u64 hash = 0;
  u64 vsIdentityHash = 0;
  u64 psIdentityHash = 0;
  u64 declLayoutHash = 0;
  u32 fvf = 0;
  std::uint8_t clipPlaneMask = 0u;
  u64 vertexSourceHash = 0;
  u64 fragmentSourceHash = 0;
  u32 emitterVersion = kShaderEmitterVersion;
  u32 sourceLayoutVersion = kShaderSourceLayoutVersion;
  u32 debugEnvSchemaVersion = kShaderDebugEnvSchemaVersion;
  u64 debugEnvKey = 0;
  bool textured = false;
  u32 textureMask = 0;
  // Fragment stages bound to DF16/DF24/INTZ depth resources. This changes the
  // Metal resource declaration and therefore is part of PSO identity.
  u32 sampledDepthTextureMask = 0;
  std::uint16_t shadowCompareMask = 0u;
  bool linear = false;
  bool clipPlanes = false;
  // H224 — fragment fog-tail PSO-variant gate. True iff the resolved draw
  // state can produce a non-zero ffpPs.fogMode at upload time
  // (state::fragmentFogCouldApply: D3DRS_FOGENABLE plus a non-None
  // table/vertex fog mode). When clear, the generated fragment source omits
  // the dxmt9_apply_fog tail and its per-fragment FfpPsConsts loads; when
  // set, the tail keeps the historical runtime ffpPs.fogMode switch. Fog
  // params stay runtime uniform loads, bounding the fog fan-out at 2x per
  // shader. alphaTestActive likewise splits only on enabled vs disabled (2x)
  // so opaque draws omit discard_fragment() for AGX Early-Z/HSR, while all 8
  // compare funcs share one runtime fsVolatile.alphaTest switch.
  bool fogActive = false;
  bool alphaTestActive = false;
  // Encoded uint function-constant specialization tokens (0 = off/unset;
  // alphaTestFunc: 2..7 = D3DCMPFUNC; fogConfig: 1..3 = table, 4 = vertex).
  std::uint8_t fogConfig = 0u;
  std::uint8_t alphaTestFunc = 0u;
  bool alphaToCoverage = false;
  bool multisampleMaskActive = false;
  // Direct Metal 4 argument-table 8x32 VS float constant banks at [[buffer(21..28)]].
  bool vsDirectBankedFloat = false;
  // Direct Metal 4 argument-table 7x32 PS float constant banks at [[buffer(6..12)]].
  bool psDirectBankedFloat = false;
  // D3DSAMP_MIPMAPLODBIAS (gap_d3d9 B.3) PSO-variant gate. Set by
  // makeShaderVariantKey from state::anySamplerLodBiasNonzero — true iff some
  // active sampler stage has a non-zero mip LOD bias. When set, the fragment
  // emitters declare `constant SamplerLodBias& samplerLodBias [[buffer(4)]]`
  // and thread bias() through every implicit-gradient sample, and the encoder
  // binds the slot-4 uniform. When clear, none of that is emitted or bound —
  // the MSL is byte-identical to the pre-MIPMAPLODBIAS plain-sample form, and
  // the common no-bias draw skips the per-draw slot-4 upload + bind. bias-on
  // and bias-off draws therefore hash to distinct PSOs.
  bool samplerLodBias = false;
  // Clean-room Direct AIR metallib backend (default ON; opt-out via
  // `DXMT9_SHADER_AIR_BACKEND=0`). Always partitions PSO & archive keys from MSL.
  // Participates in the hash so AIR-backed and MSL-backed PSOs never alias.
  bool airBackend = false;
  // ATI FETCH4 compatibility mask. Bits identify active fragment samplers
  // whose raw MIPMAPLODBIAS state is GET4, whose texture is a supported
  // single-channel format, and whose MAGFILTER is POINT. GET1 and ordinary
  // numeric LOD bias never set this mask.
  u32 fetch4SamplerMask = 0;
  // D3DRS_POINTSPRITEENABLE active on a D3DPT_POINTLIST draw. Replaces
  // programmable PS TEXCOORD inputs with Metal [[point_coord]].
  bool pointSpriteActive = false;
  // D3DRS_SHADEMODE == D3DSHADE_FLAT: applies [[flat]] / air.flat to COLOR0
  // and COLOR1 fragment inputs (both FFP and programmable PS).
  bool flatShading = false;
  // Diagnostic depth-only backend-shape probe. When set, the render PSO uses
  // the ordinary vertex stage but omits the fragment function. This bit is
  // separate from source hashes so fragmentless and normal PSOs cannot alias.
  bool fragmentlessDepthOnly = false;
  // Pair-local VSOut layout selected from fragment liveness when
  // DXMT9_TRIM_UNUSED_VARYINGS is enabled. Participates in the probe key so
  // two shader pairs with different stage-in structs never share a stale PSO.
  u64 vsOutLayoutKey = 0;
  // Fragment sampler mask for the X8 alpha-fill shader variant. This is
  // separate from textureTypes because it is format/contract state, not Metal
  // dimensionality state.
  u32 x8AlphaOneTextureMask = 0;
  u64 floatRtOneFillPacked = 0;
  std::uint16_t halfSampleSafeMask = 0u;
  std::uint16_t ps1ProjectedDivisorPacked = 0u;
  std::uint8_t ditherTargetPacked = 0u;
  std::uint8_t meshEmulationMode = 0u;
  bool useStageInVertexFetch = false;
  u64 vertexDescriptorHash = 0;
  u32 sampleCount = 1;
  std::array<u32, core::kMaxTextureStages> textureTypes{};
  std::array<u32, core::kMaxRenderTargets> colorFormats{};
  std::array<BlendAttachmentKey, core::kMaxRenderTargets> blend{};
  u32 depthFormat = 0;
  u32 stencilFormat = 0;
  // Metal 4 TBDR subpass fusion PSO identity (up to 4 tile-read inputs across logical slots 0..7).
  std::array<std::uint8_t, 4> fusedTileInputSamplers{0xffu, 0xffu, 0xffu, 0xffu};
  std::array<std::uint8_t, 4> fusedTileLogicalSlots{0xffu, 0xffu, 0xffu, 0xffu};
  std::array<u32, 4> fusedTilePixelFormats{};
  bool usesColorAttachmentMapping = false;

  bool operator==(const ShaderVariantKey& rhs) const noexcept {
    // Exclude cached `hash` so equality and hashing obey the canonical contract
    // over semantic fields only.
    return vsIdentityHash == rhs.vsIdentityHash && psIdentityHash == rhs.psIdentityHash &&
           declLayoutHash == rhs.declLayoutHash && fvf == rhs.fvf &&
           clipPlaneMask == rhs.clipPlaneMask && vertexSourceHash == rhs.vertexSourceHash &&
           fragmentSourceHash == rhs.fragmentSourceHash && emitterVersion == rhs.emitterVersion &&
           sourceLayoutVersion == rhs.sourceLayoutVersion &&
           debugEnvSchemaVersion == rhs.debugEnvSchemaVersion && debugEnvKey == rhs.debugEnvKey &&
           textured == rhs.textured && textureMask == rhs.textureMask &&
           sampledDepthTextureMask == rhs.sampledDepthTextureMask &&
           shadowCompareMask == rhs.shadowCompareMask && linear == rhs.linear &&
           clipPlanes == rhs.clipPlanes && fogActive == rhs.fogActive &&
           alphaTestActive == rhs.alphaTestActive && fogConfig == rhs.fogConfig &&
           alphaTestFunc == rhs.alphaTestFunc && alphaToCoverage == rhs.alphaToCoverage &&
           multisampleMaskActive == rhs.multisampleMaskActive &&
           vsDirectBankedFloat == rhs.vsDirectBankedFloat &&
           psDirectBankedFloat == rhs.psDirectBankedFloat && samplerLodBias == rhs.samplerLodBias &&
           airBackend == rhs.airBackend && fetch4SamplerMask == rhs.fetch4SamplerMask &&
           pointSpriteActive == rhs.pointSpriteActive && flatShading == rhs.flatShading &&
           fragmentlessDepthOnly == rhs.fragmentlessDepthOnly &&
           vsOutLayoutKey == rhs.vsOutLayoutKey &&
           x8AlphaOneTextureMask == rhs.x8AlphaOneTextureMask &&
           floatRtOneFillPacked == rhs.floatRtOneFillPacked &&
           halfSampleSafeMask == rhs.halfSampleSafeMask &&
           ps1ProjectedDivisorPacked == rhs.ps1ProjectedDivisorPacked &&
           ditherTargetPacked == rhs.ditherTargetPacked &&
           meshEmulationMode == rhs.meshEmulationMode &&
           useStageInVertexFetch == rhs.useStageInVertexFetch &&
           vertexDescriptorHash == rhs.vertexDescriptorHash && sampleCount == rhs.sampleCount &&
           textureTypes == rhs.textureTypes && colorFormats == rhs.colorFormats &&
           blend == rhs.blend && depthFormat == rhs.depthFormat &&
           stencilFormat == rhs.stencilFormat &&
           fusedTileInputSamplers == rhs.fusedTileInputSamplers &&
           fusedTileLogicalSlots == rhs.fusedTileLogicalSlots &&
           fusedTilePixelFormats == rhs.fusedTilePixelFormats &&
           usesColorAttachmentMapping == rhs.usesColorAttachmentMapping;
  }
};

// Canonical hash over every semantic field of ShaderVariantKey (excluding `key.hash`).
u64 computeCanonicalShaderVariantKeyHash(const ShaderVariantKey& key) noexcept;
void finalizeShaderVariantKeyHash(ShaderVariantKey& key) noexcept;

struct ShaderVariantKeyHash {
  std::size_t operator()(const ShaderVariantKey& key) const noexcept;
};

// Canonical probe key used as a fast index into a previously published
// source-backed PSO key. The returned key deliberately drops actual MSL source
// hashes; it is never authoritative for correctness and only avoids source
// generation when it maps to an existing final key in Cache::draw.
ShaderVariantKey makeShaderVariantProbeKey(ShaderVariantKey key) noexcept;

// Stable value transform for source-affecting debug flags. Kept public so
// native tests can verify the key shape without mutating process env.
u64 makeShaderSourceDebugEnvKey(bool trimUnusedVaryings, bool forceFullscreenVertex,
                                bool flipTranslatedVertexY, bool forceFragmentShaderColor,
                                bool disableAlphaTest, bool disableFog, bool forceTextureWhite,
                                bool forceSampledDepthWhite, std::string_view fragmentMode,
                                bool forcePixelVFlip, bool debugFfpUv, bool debugFfpTexture,
                                bool debugFfpAlpha, bool airShaderBackend = false,
                                bool partialPrecisionFp16 = false) noexcept;

// Reads the current process env knobs that can change emitted draw MSL.
u64 currentShaderSourceDebugEnvKey() noexcept;
u64 currentShaderSourceDebugEnvKey(std::optional<bool> forceTextureWhiteOverride) noexcept;

// R-BACK-3.11 — true when the process's current shader debug-env key
// equals the default (no DXMT9_DISABLE_*/DXMT9_FORCE_* debug classifier env
// active). Exposed so archive persistence (dxmt9_command_queue.cpp, at
// CommandQueue construction) can gate the R-BACK-3.11 pollution guard without
// duplicating makeShaderSourceDebugEnvKey()'s default-argument shape.
bool shaderSourceDebugEnvIsDefault() noexcept;

struct DirectShaderVariantKeyInput {
  std::span<const u32> renderStates{};
  const std::array<std::array<u32, 14>, 20>* samplerStates = nullptr;
  const std::array<std::uint8_t, 20>* boundTexShapes = nullptr;
  u32 nonNullTextureMask = 0;
  core::ShaderRef vertexShader{};
  core::ShaderRef pixelShader{};
  u64 declLayoutHash = 0;
  u32 fvf = 0;
  u32 clipPlaneMask = 0;
  u32 depthFormat = 0;
  u32 stencilFormat = 0;
  u32 sampleCount = 1;
  std::span<const u32> colorFormats{};
  std::optional<bool> forceTextureWhiteOverride = false;
  bool useStageInVertexFetch = false;
  u64 vertexDescriptorHash = 0;
  u32 psUsedSamplerMask = 0xffffu;
  bool psUsesTextureTypes = true;
  std::optional<bool> airBackendOverride{};
};

ShaderVariantKey makeDirectShaderVariantKey(const DirectShaderVariantKeyInput& input);

namespace detail {

std::array<BlendAttachmentKey, core::kMaxRenderTargets> makeBlendAttachmentKeysFromRaw(
    std::span<const u32> renderStates, bool forceVisibleDraw = false,
    bool disableAlphaBlend = false);

struct DrawShaderSources {
  std::string vertex;
  std::string fragment;
  u64 vertexHash = 0;
  u64 fragmentHash = 0;
};

// Generate VS+FS draw sources while containing translator failures. Returns
// std::nullopt when a bytecode translator or source emitter throws so async
// PSO builders can resolve to "no pipeline" instead of rethrowing through
// shared_future::get().
std::optional<DrawShaderSources> makeContainedDrawShaderSources(
    const drawshader::ShaderSourceContext& shaderSource, u64 variantHash);

// Render-state-only blend attachment key mapping. Pixel formats are resolved
// by Cache::getOrBuildDrawPipelineForState after surface lookup.
std::array<BlendAttachmentKey, core::kMaxRenderTargets> makeBlendAttachmentKeys(
    core::FlatDrawStateView state, bool forceVisibleDraw = false, bool disableAlphaBlend = false);

// Canonicalize the backend descriptor identity after attachment formats have
// been resolved.  An invalid format is not a Metal color attachment at all;
// its complete blend entry must therefore be the no-attachment value.  For a
// real attachment, inactive blend factors/operations are descriptor-ignored
// and are folded to their defaults.  The semantic render-state shadow remains
// untouched.
BlendAttachmentKey canonicalizeBlendAttachmentKey(BlendAttachmentKey key) noexcept;

// Return the shader identity used by the backend PSO key. Portable FFP emits
// one alpha-test-capable source and evaluates the predicate from per-draw
// state, so alpha-test fields are intentionally omitted from that identity.
u64 makeBackendShaderIdentityHash(const core::ShaderRef& shader) noexcept;

// Uniform-color fill PSOs read color from constant float4& fillColor [[buffer(0)]],
// so the immutable pipeline key depends only on target pixel format and sample count.
ShaderVariantKey makeFillPipelineKey(u32 pixelFormat, u32 sampleCount = 1u) noexcept;

// Key for the clipped depth/stencil clear pipeline. Clear depth is passed at
// draw time via constant float& clearDepth [[buffer(0)]], while the attachment
// formats/sample count and write masks are pipeline descriptor state.
ShaderVariantKey makeDepthStencilClearPipelineKey(u32 depthFormat, u32 stencilFormat,
                                                  u32 sampleCount, bool writeDepth,
                                                  bool writeStencil) noexcept;

// Key for an in-pass clear pipeline matching the open render pass's attached
// color formats and sample count (Metal 4 decouples DS pixel formats).
ShaderVariantKey makeInPassClearPipelineKey(const std::array<u32, 4>& colorFormats, u32 sampleCount,
                                            std::uint8_t colorWriteMask, bool writeDepth,
                                            bool writeStencil) noexcept;

// Stretch/blit filtering is a separate pipeline concern: unlike general draw
// PSOs, its linear-vs-nearest choice is part of the generated shader behavior.
ShaderVariantKey makeStretchPipelineKey(const core::StretchRectDesc& stretch,
                                        u32 pixelFormat) noexcept;

}  // namespace detail

struct DepthStencilKey {
  bool depthEnable = false;
  bool depthWrite = false;
  u32 depthFunc = static_cast<u32>(core::CompareFunc::Always);
  StencilFaceKey front{};
  StencilFaceKey back{};

  friend bool operator==(const DepthStencilKey&, const DepthStencilKey&) = default;
};

struct DepthStencilKeyHash {
  std::size_t operator()(const DepthStencilKey& key) const noexcept;
};

struct SamplerKey {
  core::FlatStateSet<core::kMaxSamplerStates> states{};
  u32 lodMinClampBits = 0;
  bool depthCompare = false;

  friend bool operator==(const SamplerKey&, const SamplerKey&) = default;
};

struct SamplerKeyHash {
  std::size_t operator()(const SamplerKey& key) const noexcept;
};

struct Entry {
  std::shared_future<metal_base::MtlRenderPipelineHandle> future;
};

struct SourceLibraryEntry {
  std::shared_future<metal_base::MtlLibraryHandle> future;
  u64 lastUsedTick = 0u;
};

using PipelineMap = std::unordered_map<ShaderVariantKey, Entry, ShaderVariantKeyHash>;
using DrawProbeMap = std::unordered_map<ShaderVariantKey, ShaderVariantKey, ShaderVariantKeyHash>;
using SourceLibraryMap = std::unordered_map<u64, SourceLibraryEntry>;
using DepthMap =
    std::unordered_map<DepthStencilKey, metal_base::MtlDepthStencilHandle, DepthStencilKeyHash>;
using SamplerMap = std::unordered_map<SamplerKey, metal_base::MtlSamplerHandle, SamplerKeyHash>;

struct StageShaderCacheStats {
  u64 irHits = 0;
  u64 irMisses = 0;
  u64 airHits = 0;
  u64 airMisses = 0;
  u64 irEvictions = 0;
  u64 airEvictions = 0;
  std::size_t irSize = 0;
  std::size_t airSize = 0;
  u64 airPsoMslFallbackAttempts = 0;
  u64 airPsoMslFallbackSuccesses = 0;
  u64 mslFallbackLibraryHits = 0;
  u64 mslFallbackLibraryMisses = 0;
};

struct StageShaderCacheImpl;

// Container for the draw-side pipeline caches + the depth/stencil state
// cache. Members are public (same shape as the earlier in-file struct) so
// existing callers in backend_metal.mm can reach .draw / .fill / .stretch /
// .depth / .mutex unchanged.
class Cache {
public:
  Cache();
  ~Cache();
  Cache(const Cache&) = delete;
  Cache& operator=(const Cache&) = delete;

  void shutdown() noexcept;
  StageShaderCacheStats stageCacheStatsForTest() const noexcept;
  void setStageCacheCapacityForTest(std::size_t maxIrEntries, std::size_t maxAirEntries) noexcept;
  void setAirPsoStageLibraryOverrideForTest(
      metal_base::MtlLibraryHandle vertexLibraryOverride,
      metal_base::MtlLibraryHandle fragmentLibraryOverride) noexcept;

  // Look up or construct the depth/stencil state for a given D3D9 key.
  // Thread-safe; builds the Metal state object under `mutex`.
  metal_base::MtlDepthStencilHandle depthStencilStateFor(metal_base::MtlDeviceRef& device,
                                                         const DepthStencilKey& key);

  // Immutable Metal sampler states are cached by the full D3D9 sampler state
  // set plus LOD clamp and depth-compare flag (Metal 4 argument tables always
  // enable `supportArgumentBuffers = YES`).
  metal_base::MtlSamplerHandle samplerStateFor(
      metal_base::MtlDeviceHandle device, const core::FlatStateSet<core::kMaxSamplerStates>& states,
      float lodMinClamp, bool depthCompare = false);

  // Look up or build a uniform-color fill pipeline keyed by (pixelFormat, sampleCount).
  // `archive` is a borrowed pointer for cache persistence; pass nullptr to skip
  // archive lookup.
  std::shared_future<metal_base::MtlRenderPipelineHandle> getOrBuildFillPipeline(
      metal_base::MtlDeviceHandle device, u32 pixelFormat, metal_base::MtlArchiveHandle* archive,
      u32 sampleCount = 1u);

  // Build a depth/stencil-capable fullscreen clear pipeline.  The caller
  // selects depth/stencil load actions, binds the matching depth-stencil
  // state, and provides clearDepth at buffer(0) when writeDepth is true.
  std::shared_future<metal_base::MtlRenderPipelineHandle> getOrBuildDepthStencilClearPipeline(
      metal_base::MtlDeviceHandle device, u32 depthFormat, u32 stencilFormat, u32 sampleCount,
      bool writeDepth, bool writeStencil, metal_base::MtlArchiveHandle* archive);

  // Build an in-pass clear pipeline compatible with an already-open Metal 4 render
  // pass whose color attachments carry `colorFormats` and `sampleCount`.
  std::shared_future<metal_base::MtlRenderPipelineHandle> getOrBuildInPassClearPipeline(
      metal_base::MtlDeviceHandle device, const std::array<u32, 4>& colorFormats, u32 sampleCount,
      std::uint8_t colorWriteMask, bool writeDepth, bool writeStencil,
      metal_base::MtlArchiveHandle* archive);

  // Look up or build a textured-blit (stretch-rect) pipeline keyed by
  // (linear, sampleCount, pixelFormat).
  std::shared_future<metal_base::MtlRenderPipelineHandle> getOrBuildStretchPipeline(
      metal_base::MtlDeviceHandle device, const core::StretchRectDesc& stretch, u32 pixelFormat,
      metal_base::MtlArchiveHandle* archive);

  // Look up or build a D3D9 draw pipeline keyed by the fully-resolved
  // ShaderVariantKey (caller computes color-formats, blend, depth/stencil
  // formats, etc.). The closure invokes dxmt9::drawshader::makeDrawShaderSource
  // for VS+FS source generation.
  std::shared_future<metal_base::MtlRenderPipelineHandle> getOrBuildDrawPipeline(
      metal_base::MtlDeviceHandle device, const ShaderVariantKey& key,
      drawshader::ShaderSourceContext shaderSource, metal_base::MtlArchiveHandle* archive);

  metal_base::MtlRenderPipelineHandle findCachedDrawPipeline(const ShaderVariantKey& key);

  bool prefetchDrawPipeline(metal_base::MtlDeviceHandle device, const ShaderVariantKey& key,
                            drawshader::ShaderSourceContext shaderSource,
                            metal_base::MtlArchiveHandle* archive);

  std::mutex mutex{};
  PipelineMap draw DXMT9_GUARDED_BY(mutex){};
  DrawProbeMap drawProbe DXMT9_GUARDED_BY(mutex){};
  static constexpr std::size_t kMaxSourceLibraries = 2048u;
  SourceLibraryMap sourceLibraries DXMT9_GUARDED_BY(mutex){};
  std::uint64_t sourceLibraryClock_ DXMT9_GUARDED_BY(mutex) = 0u;
  PipelineMap fill DXMT9_GUARDED_BY(mutex){};
  PipelineMap stretch DXMT9_GUARDED_BY(mutex){};
  DepthMap depth DXMT9_GUARDED_BY(mutex){};
  SamplerMap sampler DXMT9_GUARDED_BY(mutex){};
  std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
  std::mutex prefetchWaitMutex_ DXMT9_ACQUIRED_AFTER(mutex){};
  std::condition_variable prefetchWaitCv_{};
  std::size_t activePrefetches_ DXMT9_GUARDED_BY(prefetchWaitMutex_) = 0u;
  std::size_t activeAsyncBuilds_ DXMT9_GUARDED_BY(prefetchWaitMutex_) = 0u;
  std::shared_ptr<StageShaderCacheImpl> stageCache_{};
};

// Build the textured blit (present) pipeline on a background task. Used by
// dxmt9::Presenter. opaqueAlpha=true forces the fragment shader to output
// alpha=1 for X8R8G8B8 / X8B8G8R8 swap chains. `archive` is a borrowed pointer
// to DeviceImpl-owned state (nullptr allowed = no archive lookup).
std::shared_future<metal_base::MtlRenderPipelineHandle> buildPresentPipeline(
    metal_base::MtlDeviceHandle device, bool opaqueAlpha, metal_base::MtlArchiveHandle* archive,
    metal_base::PixelFormat dstPixelFormat = metal_base::PixelFormat::BGRA8Unorm);

// Build the gamma-apply present pipeline variant. Same vertex shader as
// the textured blit pipeline above; the fragment shader runs a 256-entry
// per-channel LUT lookup against the source texture sample. Bound only
// when SwapDesc::gammaRampIsIdentity is false — the existing
// buildPresentPipeline variant is the identity fast-path.
std::shared_future<metal_base::MtlRenderPipelineHandle> buildGammaApplyPresentPipeline(
    metal_base::MtlDeviceHandle device, bool opaqueAlpha, metal_base::MtlArchiveHandle* archive,
    metal_base::PixelFormat dstPixelFormat = metal_base::PixelFormat::BGRA8Unorm);

std::shared_future<metal_base::MtlRenderPipelineHandle> buildHdrPresentPipeline(
    metal_base::MtlDeviceHandle device, bool opaqueAlpha, bool sourceIsFloat, bool applyGamma,
    metal_base::MtlArchiveHandle* archive);

// Compose a ShaderVariantKey from a flat draw state view + pre-resolved attachment
// state. The layoutHash incorporates the FFP layout hash or, if not FFP,
// a vertex-declaration hash.
ShaderVariantKey makeShaderVariantKey(core::FlatDrawStateView state,
                                      std::span<const u32> colorFormats,
                                      std::span<const BlendAttachmentKey> blendAttachments,
                                      u32 depthFormat, u32 stencilFormat,
                                      std::optional<bool> forceTextureWhiteOverride = std::nullopt,
                                      u32 psUsedSamplerMask = 0xffffu,
                                      std::optional<bool> airBackendOverride = std::nullopt);

// Compose a depth/stencil cache key from flat render-state storage.
DepthStencilKey makeDepthStencilKey(core::FlatDrawStateView state);

}  // namespace dxmt9::pipeline
