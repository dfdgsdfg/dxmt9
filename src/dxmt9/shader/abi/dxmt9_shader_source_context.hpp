#pragma once

// Minimal shader-source input contract shared across ABI, decoder, IR,
// runtime lowering, AIR, MSL, and draw-shader service layers.

#include "dxmt9/core.hpp"
#include "shader/abi/dxmt9_shader_vsout_layout.hpp"
#include "shader/abi/dxmt9_vertex_descriptor.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"

#include <array>
#include <cstdint>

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
  // Fragment sampler stages bound to hardware PCF depth textures
  // (D24X8/D24S8/D16/D32/D24FS8). Subset of sampledDepthTextureMask that uses
  // depth2d<float>::sample_compare with MTLCompareFunctionLessEqual and
  // clamped reference coord.z (NVIDIA HWSMAP).
  std::uint16_t shadowCompareMask = 0u;
  std::uint32_t sampleCount = 1;
  std::uint32_t clipPlaneMask = 0;
  bool unboundTextureFallback = false;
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
  // Diagnostic alpha-test source stripper. When DXMT9_DISABLE_ALPHA_TEST is set,
  // generated fragment shaders omit the alpha-test discard path instead of only
  // guarding it with a runtime uniform. This isolates Metal backend shape
  // changes caused by possible discard.
  bool stripAlphaTestForDebug = false;
  // Diagnostic fog source stripper. When DXMT9_DISABLE_FOG is set, generated
  // fragment shaders omit the D3D9 fog blend path. This isolates backend shape
  // changes caused by fog-source reads and fog blending.
  bool stripFogForDebug = false;
  // Diagnostic texture source classifier. When DXMT9_FORCE_TEXTURE_WHITE is set,
  // generated fragment shaders keep their normal body shape but replace texture
  // sample results with float4(1), isolating sample/texture source effects.
  bool forceTextureWhiteForDebug = false;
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
  // Packed 2-bit per-stage (0..19, including vertex textures 16..19)
  // missing-channel 1.0 fill for float render targets whose swizzled
  // PixelFormatView was suppressed for FBC
  // (0=none, 1=R->(r,1,1,1), 2=RG->(r,g,1,1)).
  std::uint64_t floatRtOneFillPacked = 0ull;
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
  // Certified `_pp` (`D3DSPDM_PARTIALPRECISION`) selective FP16 ALU cluster
  // lowering (opt-in via `DXMT9_PP_FP16=1`; default OFF to match desktop D3D9
  // FP32 semantics and avoid unnecessary boundary casts on Apple Silicon).
  bool enablePartialPrecisionFp16 = false;
  // Packed 2-bit per-stage (0..7) D3DTTFF_PROJECTED divisor lane for PS 1.0-1.3
  // `tex` instructions: 0=none, 1=y, 2=z, 3=w.
  std::uint16_t ps1ProjectedDivisorPacked = 0u;
  // Packed 2-bit per-RT (0..3) 16-bit Bayer dither target kind when
  // D3DRS_DITHERENABLE is active (0=none, 1=B5G6R5, 2=BGR5A1, 3=ABGR4).
  std::uint8_t ditherTargetPacked = 0u;
  // Metal 4 mesh shader primitive emulation mode (0=none, 1=FillPoint,
  // 2=CylindricalWrapTri, 3=CylindricalWrapLine).
  std::uint8_t meshEmulationMode = 0u;
  // True when drawing D3DPT_POINTLIST (or conservative offline/test context);
  // false for triangle/line draws so VSOut drops [[point_size]].
  bool isPointPrimitive = true;
  // True when drawing D3DPT_POINTLIST with D3DRS_POINTSPRITEENABLE != 0.
  // Replaces programmable PS TEXCOORD inputs with Metal [[point_coord]].
  bool pointSpriteEnable = false;
  // True when D3DRS_SHADEMODE == D3DSHADE_FLAT. Applies [[flat]] / air.flat
  // to COLOR0 and COLOR1 fragment inputs for both FFP and programmable PS.
  bool flatShading = false;
  // Direct Metal 4 argument-table 8x32 VS float constant banks at [[buffer(21..28)]].
  // Default false so offline/test translators keep legacy VsConsts slot-0 MSL unless requested.
  bool vsDirectBankedFloat = false;
  // Direct Metal 4 argument-table 7x32 PS float constant banks at [[buffer(6..12)]].
  bool psDirectBankedFloat = false;
  // Metal 4 TBDR subpass fusion: lowers up to 4 eligible fragment samplers to
  // on-chip tile memory `[[color(logicalSlot)]]` (logicalSlot in [0..7]).
  static constexpr std::uint8_t kMaxFusedTileInputs = 4u;
  std::array<std::uint8_t, kMaxFusedTileInputs> fusedTileInputSamplers{0xffu, 0xffu, 0xffu, 0xffu};
  std::array<std::uint8_t, kMaxFusedTileInputs> fusedTileLogicalSlots{0xffu, 0xffu, 0xffu, 0xffu};
};

// Shared D3D9 projected texture-coordinate divisor lane resolver for FFP PS,
// ps_1_x, DirectPsoMemo, and makeShaderSourceContext (R25, R35, R36).
// Returns 0=none, 1=y, 2=z, 3=w.
[[nodiscard]] inline constexpr std::uint32_t resolveProjectedDivisorLane(
    bool programmableVs, std::uint32_t rawFlags, std::uint32_t rawTexType) noexcept {
  if ((rawFlags & 0x100u) == 0u || rawTexType == 1u) return 0u;
  if (programmableVs) return 3u;
  const std::uint32_t lane = shaders::generated::ffpPsProjDivisorLane(rawFlags, rawTexType);
  return lane == 0u ? 3u : lane;
}

}  // namespace dxmt9::drawshader
