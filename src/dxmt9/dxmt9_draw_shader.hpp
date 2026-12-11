#pragma once

// Dispatches a ShaderSourceContext to the appropriate MSL source generator:
//   - Translated D3D bytecode → dxmt9::translator
//   - Fixed-function D3D9 pipeline → dxmt9::ffp
//   - Minimal passthrough (no user shader) → dxmt9::shaders
//
// Extracted from backend_metal.mm. Callers are the draw pipeline builder
// in dxmt9::pipeline::Cache + the WinemetalShaderCompileRequest service.

#include "dxmt9/core.hpp"
#include "dxmt9_shader_sources.hpp"
#include "dxmt9_vertex_descriptor.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace dxmt9::drawshader {

// Minimal shader-source inputs. This intentionally omits draw payload,
// attachment handles, viewport state, and other encode-time data so pipeline
// construction does not need a full DrawDesc on the hot path.
struct ShaderSourceContext {
  core::VertexDeclSnapshot vertexDecl{};
  core::ShaderRef vertexShader{};
  core::ShaderRef pixelShader{};
  std::array<bool, core::kMaxTextures> textures{};
  std::array<core::TextureType, core::kMaxTextures> textureTypes{};
  // Fragment sampler stages whose bound D3D9 resource is a depth-as-texture
  // format (DF16/DF24/INTZ).  These stages use Metal's depth2d<float>
  // declaration and scalar sample result, which the emitter widens back to
  // the D3D9 float4 contract.  The mask is resolved from the pool at PSO
  // construction time; zero is the ordinary color-texture path.
  std::uint32_t sampledDepthTextureMask = 0;
  std::uint32_t sampleCount = 1;
  std::uint32_t clipPlaneMask = 0;
  bool unboundTextureFallback = false;
  // R-BACK-12.22..12.26 — when true, the FFP and DXBC->MSL emitters route
  // per-stage uniform reads through `ArgbufLayout` at slot 30 instead of
  // dedicated slots 0/3 and individual texture/sampler slots. The vertex
  // stream (slot 1) and `DrawVolatile` (slot 5) stay direct (spec.md
  // §11.4). This is set from `ShaderVariantKey::argbufHybridMode`.
  bool argbufHybridMode = false;
  // R-BACK-12.22..12.26 (resource-array sub-mode) — when true AND
  // argbufHybridMode is also true, the FFP and DXBC->MSL fragment/vertex
  // emitters additionally route the per-stage texture/sampler resources
  // through the slot-30 `ArgbufLayout` (texture/sampler array members at
  // [[id(4..)]]) instead of the direct `[[texture(N)]]` / `[[sampler(N)]]`
  // param lane. Default OFF — when off the emitted MSL is byte-identical
  // to the constants-only Stage 2 form. Set from
  // `ShaderVariantKey::argbufResourceArray`, which makeShaderVariantKey
  // computes from the `DXMT9_ARGBUF_RESOURCE_ARRAY` opt-in env flag. This
  // bit is meaningless unless argbufHybridMode is also set.
  bool argbufResourceArray = false;
  // D3DSAMP_MIPMAPLODBIAS (gap_d3d9 B.3) PSO-variant gate. When true the FFP
  // and DXBC->MSL fragment emitters declare
  // `constant SamplerLodBias& samplerLodBias [[buffer(4)]]` and thread bias()
  // through every implicit-gradient sample; when false neither the param nor
  // bias() is emitted (the MSL is byte-identical to the pre-MIPMAPLODBIAS
  // plain-sample form). Set from `ShaderVariantKey::samplerLodBias`, which is
  // computed by makeShaderVariantKey from state::anySamplerLodBiasNonzero — the
  // same predicate gates the encoder's slot-4 bind, keeping declaration and
  // binding in lockstep.
  bool samplerLodBias = false;
  // ATI FETCH4 sampler mask resolved by the pipeline cache. A set bit routes
  // fragment samples on that stage through Metal gather; the mask is clear
  // for GET1, numeric LOD bias, unsupported formats, and non-point MAGFILTER.
  std::uint32_t fetch4SamplerMask = 0;
  // R-BACK-13.1 — tile-FFP base-colour pass gate. When true the FFP pixel
  // emitter produces the *base-colour* variant: it computes the same FFP
  // texture-stage / vertex colour but emits NEITHER the fog blend NOR the
  // alpha-test `discard_fragment()`. Those effects move to the tile kernel
  // (`makeFfpTilePixelSource`), which post-processes the rasterized base
  // colour in the imageblock. Alpha-to-coverage is likewise stripped from
  // the base PSO (the descriptor's `alpha_to_coverage_enabled` is forced
  // off on the base-colour build). Only ever set alongside a tile-FFP draw
  // selection; default off keeps the portable FFP fragment byte-identical.
  bool stripFogAlphaTestForTileBase = false;
  // H224 — compile-time fragment fog tail gate resolved from the draw's
  // render state: fogActive mirrors the resolved ffpPs.fogMode upload
  // predicate (state::fragmentFogCouldApply: D3DRS_FOGENABLE plus a non-None
  // table/vertex fog mode). When false the fragment emitters omit the fog
  // tail and its per-fragment FfpPsConsts loads entirely — SFIV H224 showed
  // the runtime-guarded tails' serialized cbuf loads dominating scene-pass
  // GPU time. When true the emitted tail keeps the historical runtime-uniform
  // switch, so fog params never enter the PSO key. Both
  // makeShaderSourceContext overloads resolve this from state; the
  // conservative enabled default keeps bare contexts (offline
  // WinemetalShaderCompileRequest compiles) on the legacy full-tail shape.
  // The paired PSO-key bit is ShaderVariantKey::fogActive.
  bool fogActive = true;
  // Compile-time fragment alpha-test gate resolved from D3DRS_ALPHATESTENABLE.
  // Splits opaque draws (false: omit discard_fragment() and, when
  // sampleCount <= 1, omit [[sample_mask]] so AGX keeps hardware Early-Z / HSR
  // active) from alpha-tested draws (true: keep one shared runtime
  // fsVolatile.alphaTest switch across all 8 compare funcs so func toggles do
  // not split the PSO). Paired PSO-key bit: ShaderVariantKey::alphaTestActive.
  bool alphaTestActive = false;
  // Compile-time [[sample_mask]] gate when sampleCount > 1. Bare contexts
  // default true for conservative compatibility; runtime state builders clear
  // this when D3DRS_MULTISAMPLEMASK covers all active samples so AGX keeps
  // Early-Z / HSR active on ordinary MSAA draws.
  bool multisampleMaskActive = true;
  // Diagnostic alpha-test source stripper. When DXMT_DISABLE_ALPHA_TEST is set,
  // generated fragment shaders omit the alpha-test discard path instead of only
  // guarding it with a runtime uniform. This isolates Metal backend shape
  // changes caused by possible discard.
  bool stripAlphaTestForDebug = false;
  // Diagnostic fog source stripper. When DXMT_DISABLE_FOG is set, generated
  // fragment shaders omit the D3D9 fog blend path. This isolates backend shape
  // changes caused by fog-source reads and fog blending.
  bool stripFogForDebug = false;
  // Diagnostic texture source classifier. When DXMT_FORCE_TEXTURE_WHITE is set,
  // generated fragment shaders keep their normal body shape but replace texture
  // sample results with float4(1), isolating sample/texture source effects.
  bool forceTextureWhiteForDebug = false;
  // Zero keeps the historical all-sampler white probe. Otherwise only the
  // named sampler stages are substituted.
  std::uint32_t forceTextureWhiteSamplerMaskForDebug = 0u;
  // Diagnostic sampled-depth source classifier. Unlike the broad white-texture
  // probe, this replaces only stages named by sampledDepthTextureMask and keeps
  // all material/color texture samples intact.
  bool forceSampledDepthWhiteForDebug = false;
  // Pair-local VSOut layout selected from fragment-input liveness when
  // DXMT9_TRIM_UNUSED_VARYINGS is enabled. Full layout by default.
  shaders::VSOutLayout vsOutLayout{};
  // Diagnostic depth-only backend-shape probe. When true, the draw PSO is
  // built with the vertex function only and no fragment function. The pipeline
  // cache sets this only after encoder state gates and a fragment-source safety
  // scan have proven the fragment has no discard/depth-output side effects.
  bool fragmentlessDepthOnly = false;
  // Opt-in X8 render-target compression probe. Bits mark fragment samplers
  // whose D3D format has no alpha channel and therefore need `sample.a = 1`
  // when the backend binds the raw Metal texture instead of a swizzled
  // PixelFormatView.
  std::uint32_t x8AlphaOneTextureMask = 0;
  // Emit Metal [[function_constant(0..2)]] specialization points for
  // x8AlphaOneTextureMask, alphaTestActive, and fogActive so distinct L2 PSO
  // variants share one L1 MTLLibrary compilation.
  bool useFunctionConstants = false;
  // Hardware MTLVertexDescriptor + [[stage_in]] vertex fetch + native
  // baseVertex/vertexStart (replaces manual stream byte pulling on VS).
  bool useStageInVertexFetch = false;
  shaders::VertexDescriptorSpec vertexDescriptor{};
  // Per-RT bitmask (bits 0..3) requesting half4 [[color(N)]] FSOut fields for
  // 8-bpc UNORM/sRGB, 16-bit packed UNORM, and 16-bit float color targets.
  std::uint8_t halfColorOutputMask = 0u;
  // Bitmask of fragment samplers [0..15] backed by UNORM8/sRGB/BC1-3/FP16
  // textures that can be sampled directly via `texture*<half>` with zero loss.
  std::uint16_t halfSampleSafeMask = 0u;
  // True when drawing D3DPT_POINTLIST (or conservative offline/test context);
  // false for triangle/line draws so VSOut drops [[point_size]].
  bool isPointPrimitive = true;
  // Direct Metal 4 argument-table 8x32 VS float constant banks at [[buffer(21..28)]].
  // Default false so offline/test translators keep legacy VsConsts slot-0 MSL unless requested.
  bool vsDirectBankedFloat = false;
  // Direct Metal 4 argument-table 7x32 PS float constant banks at [[buffer(6..12)]].
  bool psDirectBankedFloat = false;
  // Metal 4 1:1 TBDR subpass fusion: when fusedTileInputSampler < 16 and
  // fusedTileLogicalSlot < 4, the pixel shader lowers SampleTex on
  // fusedTileInputSampler to on-chip tile memory [[color(fusedTileLogicalSlot)]].
  std::uint8_t fusedTileInputSampler = 0xffu;
  std::uint8_t fusedTileLogicalSlot = 0xffu;
};

ShaderSourceContext makeShaderSourceContext(const core::DrawShaderLayoutContext& layout,
                                            const core::FlatDrawStateRecord& hot);
// Fixture bridge for tests and offline compile requests that still start from
// a DrawDesc-shaped state fixture. Hot pipeline code uses the flat overload.
ShaderSourceContext makeShaderSourceContext(const core::fixture::DrawDesc& desc);

// Fragment texture slots that the current pixel shader can actually read.
// For programmable shaders this is the bound fragment mask; for FFP we trim
// disabled texture stages so stale D3D texture bindings are not materialized as
// Metal shader params or encoder bindings.
std::uint32_t activeFragmentTextureMaskForShader(const core::ShaderRef& pixelShader,
                                                 std::uint32_t textureMask);

// Returns the VSOut layout that the current VS/FS pair must share. With
// DXMT9_TRIM_UNUSED_VARYINGS=0 this is the full legacy layout. By default,
// the layout keeps only fields that the emitted fragment MSL can read
// (plus texcoord0 as the helper fallback lane and fogFactor when fogActive).
shaders::VSOutLayout resolveVSOutLayoutForShaderPair(const ShaderSourceContext& context);
shaders::VSOutLayout resolveFfpPixelVaryingLiveness(const core::FfpPixelKey& key,
                                                    std::uint32_t textureMask, bool fogActive,
                                                    bool stripFogForDebug = false);
bool vsoutTrimAllowlistMatches(std::uint64_t vsHash, std::uint64_t psHash);

// Returns a complete MSL translation unit for either the vertex or pixel
// shader corresponding to `context`. Also writes the source to
// $DXMT_DUMP_SHADER_DIR/<label>-shader-<shaderHash>-source-<sourceHash>.metal
// if the env var is set.
std::string makeDrawShaderSource(const ShaderSourceContext& context, bool vertex);

}  // namespace dxmt9::drawshader
