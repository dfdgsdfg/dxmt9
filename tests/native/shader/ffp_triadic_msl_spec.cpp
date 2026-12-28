// specs/d3d9/gap_d3d9.md §B.10#10 / §B.2 — FFP triadic texture-stage args.
//
// Covers the third argument (`D3DTSS_COLORARG0` / `D3DTSS_ALPHAARG0`)
// consumed by the triadic texture ops `D3DTOP_MULTIPLYADD` (25) and
// `D3DTOP_LERP` (26):
//
//   - Key sensitivity: perturbing colorArg0 / alphaArg0 in a DeviceState
//     flips both `operator==` and the cached hash (so the PSO + shader
//     source caches do not silently merge two variants that read a
//     different third argument).
//   - Source emission: makeFfpPixelSource() emits a `colorArg0_<stage>`
//     selector and feeds it to the triadic op helper, and the helper
//     itself emits the MULTIPLYADD (`arg1 * arg2 + arg0`) and LERP
//     (`mix(arg2, arg1, arg0.<channel>)`) bodies that read arg0 rather
//     than the previous-stage `current` fallback.
//
// Pure source-level / value assertions; no Metal device is created.
// Mirrors tile_ffp_msl_spec.cpp's grep-for-substring style.

#include <cstdint>
#include <exception>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "core_state_fixture.hpp"
#include "dxmt9/core.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/ir/dxmt9_ffp_ir_lower.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;

namespace {

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(std::string message) {
  throw TestFailure(std::move(message));
}

void check(bool condition, std::string_view message) {
  if (!condition) {
    fail(std::string(message));
  }
}

void checkContains(const std::string& haystack, std::string_view needle, std::string_view message) {
  if (haystack.find(needle) == std::string::npos) {
    std::ostringstream out;
    out << message << " (expected substring '" << needle << "' not found)";
    fail(out.str());
  }
}

void checkNotContains(const std::string& haystack, std::string_view needle,
                      std::string_view message) {
  if (haystack.find(needle) != std::string::npos) {
    std::ostringstream out;
    out << message << " (unexpected substring '" << needle << "' found)";
    fail(out.str());
  }
}

// Build a ShaderSourceContext for a single-texture FFP pixel program from a
// pixel key. A bound texture on stage 0 is needed so the generator samples
// `texColor0` and runs the texop dispatch.
dxmt9::drawshader::ShaderSourceContext makeContext(const FfpPixelKey& key) {
  DrawDesc desc{};
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
  auto layout = makeDrawShaderLayoutContext(desc);
  auto hot = makeFlatDrawStateRecord(desc);
  auto ctx = dxmt9::drawshader::makeShaderSourceContext(layout, hot);
  ctx.textures[0] = true;
  return ctx;
}

dxmt9::drawshader::ShaderSourceContext makeUnboundContext(const FfpPixelKey& key) {
  DrawDesc desc{};
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
  auto layout = makeDrawShaderLayoutContext(desc);
  auto hot = makeFlatDrawStateRecord(desc);
  return dxmt9::drawshader::makeShaderSourceContext(layout, hot);
}

dxmt9::drawshader::ShaderSourceContext makeSingleStageContext(const FfpPixelKey& key,
                                                              size_t stage) {
  DrawDesc desc{};
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
  auto layout = makeDrawShaderLayoutContext(desc);
  auto hot = makeFlatDrawStateRecord(desc);
  auto ctx = dxmt9::drawshader::makeShaderSourceContext(layout, hot);
  ctx.textures[stage] = true;
  return ctx;
}

// A DeviceState whose stage-0 color/alpha ops are the triadic MULTIPLYADD,
// with arg1/arg2/arg0 all set to distinct selectors.
DeviceState makeTriadicState() {
  DeviceState state;
  state.reset();
  state.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::MultiplyAdd);
  state.textureStageStates[0][TSS_COLOR_ARG1] = 2u;  // D3DTA_TEXTURE
  state.textureStageStates[0][TSS_COLOR_ARG2] = 0u;  // D3DTA_DIFFUSE
  state.textureStageStates[0][TSS_COLOR_ARG0] = 1u;  // D3DTA_CURRENT
  state.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::MultiplyAdd);
  state.textureStageStates[0][TSS_ALPHA_ARG1] = 2u;
  state.textureStageStates[0][TSS_ALPHA_ARG2] = 0u;
  state.textureStageStates[0][TSS_ALPHA_ARG0] = 1u;
  return state;
}

// Case 1: colorArg0 / alphaArg0 are captured into the key and participate in
// both operator== and the cached hash. A single-bit perturbation of either
// must flip the key.
void testArg0KeysAreSensitive() {
  const auto base = makeTriadicState();
  const auto baseKey = makeFfpPixelKey(base);
  check(baseKey.hash != 0, "triadic base key hash is nonzero");
  check(baseKey.stages[0].colorArg0 == 1u, "colorArg0 captured into the pixel key stage");
  check(baseKey.stages[0].alphaArg0 == 1u, "alphaArg0 captured into the pixel key stage");

  auto colorArg0Changed = base;
  colorArg0Changed.textureStageStates[0][TSS_COLOR_ARG0] = 3u;  // D3DTA_TFACTOR
  const auto colorKey = makeFfpPixelKey(colorArg0Changed);
  check(!(colorKey == baseKey), "pixel key insensitive to TSS_COLOR_ARG0 change");
  check(colorKey.hash != baseKey.hash, "pixel key hash insensitive to TSS_COLOR_ARG0 change");

  auto alphaArg0Changed = base;
  alphaArg0Changed.textureStageStates[0][TSS_ALPHA_ARG0] = 3u;
  const auto alphaKey = makeFfpPixelKey(alphaArg0Changed);
  check(!(alphaKey == baseKey), "pixel key insensitive to TSS_ALPHA_ARG0 change");
  check(alphaKey.hash != baseKey.hash, "pixel key hash insensitive to TSS_ALPHA_ARG0 change");
}

// Case 2: the triadic op helper emits MULTIPLYADD and LERP bodies that read
// an explicit arg0, and the per-stage code emits colorArg0_/alphaArg0_
// selectors threaded into the helper call.
void testTriadicSourceEmission() {
  const auto baseState = makeTriadicState();
  const auto key = makeFfpPixelKey(baseState);
  const auto ctx = makeContext(key);
  const auto src = dxmt9::ffp::makeFfpPixelSource(key, ctx);

  // MULTIPLYADD (op 25): saturate(fma(arg1, arg2, arg0)) emitted through SSA IR.
  checkContains(src, "fma(", "MULTIPLYADD emits fused multiply-add reading arg0");
  checkContains(src, "saturate(", "MULTIPLYADD saturates its result");
  checkNotContains(src, "ffpPs.textureFactor",
                   "default D3DTA_CURRENT arg0 does not load textureFactor");

  // Perturbing COLORARG0/ALPHAARG0 to D3DTA_TFACTOR must change emitted MSL and
  // load ffpPs.textureFactor rather than falling back to current.
  auto tfState = baseState;
  tfState.textureStageStates[0][TSS_COLOR_ARG0] = 3u;  // D3DTA_TFACTOR
  const auto tfKey = makeFfpPixelKey(tfState);
  const auto tfSrc = dxmt9::ffp::makeFfpPixelSource(tfKey, makeContext(tfKey));
  checkContains(tfSrc, "ffpPs.textureFactor",
                "COLORARG0=D3DTA_TFACTOR loads ffpPs.textureFactor in SSA IR MSL");
  check(tfSrc != src, "perturbing COLORARG0 changes emitted FFP MSL");

  // LERP (op 26): mix(arg2, arg1, arg0) = fma(arg1 - arg2, arg0, arg2).
  auto lerpState = baseState;
  lerpState.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::Lerp);
  lerpState.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::Lerp);
  lerpState.textureStageStates[0][TSS_COLOR_ARG0] = 3u;  // D3DTA_TFACTOR
  const auto lerpKey = makeFfpPixelKey(lerpState);
  const auto lerpSrc = dxmt9::ffp::makeFfpPixelSource(lerpKey, makeContext(lerpKey));
  checkContains(lerpSrc, "ffpPs.textureFactor", "LERP reads arg0 (D3DTA_TFACTOR)");
  checkContains(lerpSrc, "fma(", "LERP emits fused blend reading arg0");
  check(lerpSrc != tfSrc, "LERP emits distinct MSL from MULTIPLYADD");
}

void testUnboundEnabledStageStillEmitsCombiner() {
  DeviceState state;
  state.reset();
  state.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::SelectArg1);
  state.textureStageStates[0][TSS_COLOR_ARG1] = 3u;  // D3DTA_TFACTOR
  state.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::SelectArg1);
  state.textureStageStates[0][TSS_ALPHA_ARG1] = 3u;

  const auto key = makeFfpPixelKey(state);
  const auto src = dxmt9::ffp::makeFfpPixelSource(key, makeUnboundContext(key));

  checkContains(src, "ffpPs.textureFactor",
                "unbound enabled FFP stage still resolves D3DTA_TFACTOR");
  checkContains(src, "result.color0 =", "unbound enabled FFP stage writes the combiner result");
  checkNotContains(src, "[[sample_mask]]",
                   "unbound enabled single-sample FFP stage omits [[sample_mask]] attribute");
  checkNotContains(src, "[[texture(0)]]",
                   "unbound enabled FFP stage must not declare texture params");
  checkNotContains(src, "tex0.sample", "unbound enabled FFP stage must not sample texture 0");
}

void testNonzeroTextureStageEmitsMatchingTextureParameter() {
  DeviceState state;
  state.reset();
  state.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::SelectArg1);
  state.textureStageStates[0][TSS_COLOR_ARG1] = 0u;  // D3DTA_DIFFUSE
  state.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::SelectArg1);
  state.textureStageStates[0][TSS_ALPHA_ARG1] = 0u;
  state.textureStageStates[1][TSS_COLOR_OP] = static_cast<u32>(TextureOp::SelectArg1);
  state.textureStageStates[1][TSS_COLOR_ARG1] = 2u;  // D3DTA_TEXTURE
  state.textureStageStates[1][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::SelectArg1);
  state.textureStageStates[1][TSS_ALPHA_ARG1] = 2u;

  const auto key = makeFfpPixelKey(state);
  const auto src = dxmt9::ffp::makeFfpPixelSource(key, makeSingleStageContext(key, 1u));

  checkContains(src, "texture2d<float> tex1 [[texture(1)]], sampler samp1 [[sampler(1)]]",
                "nonzero FFP texture stage declares matching texture/sampler params");
  checkContains(src, "tex1.sample(samp1",
                "nonzero FFP texture stage samples the matching texture slot");
  checkNotContains(src, "[[texture(0)]]",
                   "nonzero-only FFP texture stage must not declare texture 0");
  checkNotContains(src, "tex0.sample", "nonzero-only FFP texture stage must not sample texture 0");
}

void testDisableColorOpTerminatesHigherStages() {
  // Stage 1 D3DTSS_COLOROP = D3DTOP_DISABLE must terminate the cascade at stage 1
  // and ignore both stage 1 ALPHAOP and stage 2+, matching D3D9 FFP semantics.
  {
    DeviceState state;
    state.reset();
    state.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::Modulate);
    state.textureStageStates[0][TSS_COLOR_ARG1] = 2u;  // D3DTA_TEXTURE
    state.textureStageStates[0][TSS_COLOR_ARG2] = 0u;  // D3DTA_DIFFUSE
    state.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::Modulate);
    state.textureStageStates[0][TSS_ALPHA_ARG1] = 2u;
    state.textureStageStates[0][TSS_ALPHA_ARG2] = 0u;
    state.textureStageStates[1][TSS_COLOR_OP] = static_cast<u32>(TextureOp::Disable);
    state.textureStageStates[1][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::SelectArg1);
    state.textureStageStates[1][TSS_ALPHA_ARG1] = 2u;
    state.textureStageStates[2][TSS_COLOR_OP] = static_cast<u32>(TextureOp::Add);
    state.textureStageStates[2][TSS_COLOR_ARG1] = 2u;
    state.textureStageStates[2][TSS_COLOR_ARG2] = 1u;
    state.textureStageStates[2][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::Add);

    const auto key = makeFfpPixelKey(state);
    auto ctx = makeContext(key);
    ctx.textures[0] = true;
    ctx.textures[1] = true;
    ctx.textures[2] = true;

    const auto src = dxmt9::ffp::makeFfpPixelSource(key, ctx);
    checkContains(src, "tex0.sample", "stage 0 samples tex0 before stage 1 Disable");
    checkNotContains(src, "tex1.sample", "stage 1 Disable must not sample tex1 for alphaOp");
    checkNotContains(src, "tex2.sample", "stage 1 Disable must terminate stage 2 sampling");
    checkNotContains(src, "[[texture(1)]]", "stage 1 Disable must not declare texture 1");
    checkNotContains(src, "[[texture(2)]]", "stage 1 Disable must not declare texture 2");

    const auto ir = dxmt9::ir::lowerFfpPixelToSsaIr(key, ctx);
    check(ir.has_value(), "lowerFfpPixelToSsaIr produces IR module");
    check(ir->samplers.size() == 1u && ir->samplers[0].index == 0u,
          "SSA IR FFP pixel lowers only stage 0 sampler before stage 1 Disable");

    const std::uint32_t texMask =
        dxmt9::drawshader::activeFragmentTextureMaskForShader(ctx.pixelShader, 0x7u);
    check(texMask == 0x1u, "activeFragmentTextureMaskForShader masks off stage 1 and 2");

    const auto vsOut = dxmt9::drawshader::resolveFfpPixelVaryingLiveness(key, 0x7u, false, false);
    check(vsOut.texcoordMask == 0x1u, "resolveFfpPixelVaryingLiveness keeps only stage 0 texcoord");
  }

  // Stage 0 D3DTSS_COLOROP = D3DTOP_DISABLE disables all stages even if ALPHAOP
  // or stage 1 COLOROP are non-disable.
  {
    DeviceState state;
    state.reset();
    state.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::Disable);
    state.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::SelectArg1);
    state.textureStageStates[1][TSS_COLOR_OP] = static_cast<u32>(TextureOp::SelectArg1);
    state.textureStageStates[1][TSS_COLOR_ARG1] = 2u;

    const auto key = makeFfpPixelKey(state);
    auto ctx = makeContext(key);
    ctx.textures[0] = true;
    ctx.textures[1] = true;

    const auto src = dxmt9::ffp::makeFfpPixelSource(key, ctx);
    checkNotContains(src, "tex0.sample", "stage 0 Disable must not sample tex0");
    checkNotContains(src, "tex1.sample", "stage 0 Disable must terminate stage 1 sampling");
    checkNotContains(src, "[[texture(0)]]", "stage 0 Disable must not declare texture 0");
    checkNotContains(src, "[[texture(1)]]", "stage 0 Disable must not declare texture 1");

    const auto ir = dxmt9::ir::lowerFfpPixelToSsaIr(key, ctx);
    check(ir.has_value(), "lowerFfpPixelToSsaIr produces IR module for stage 0 Disable");
    check(ir->samplers.empty(), "stage 0 Disable declares zero samplers in SSA IR");

    const std::uint32_t texMask =
        dxmt9::drawshader::activeFragmentTextureMaskForShader(ctx.pixelShader, 0x3u);
    check(texMask == 0u, "stage 0 Disable masks off all texture stages");
  }
}

void testFusedTileFloatRtOneFill() {
  DeviceState state;
  state.reset();
  state.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::SelectArg1);
  state.textureStageStates[0][TSS_COLOR_ARG1] = 2u;  // D3DTA_TEXTURE
  state.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::SelectArg1);
  state.textureStageStates[0][TSS_ALPHA_ARG1] = 2u;
  const auto key = makeFfpPixelKey(state);

  auto ctxBase = makeContext(key);
  ctxBase.fusedTileInputSamplers[0] = 0u;
  ctxBase.fusedTileLogicalSlots[0] = 0u;
  const auto srcBase = dxmt9::ffp::makeFfpPixelSource(key, ctxBase);
  checkContains(srcBase, "dxmt9_tile_color_in", "fused-tile FFP reads tile color input");

  auto ctxR = ctxBase;
  ctxR.floatRtOneFillPacked = 1ull;  // stage 0 -> R one-fill (r,1,1,1)
  const auto srcR = dxmt9::ffp::makeFfpPixelSource(key, ctxR);
  checkContains(srcR, "dxmt9_tile_color_in", "R one-fill fused-tile FFP reads tile color input");
  checkContains(srcR, "1.0f, 1.0f, 1.0f, 1.0f", "R one-fill fused-tile FFP merges 1.0f lanes");
  check(srcR != srcBase, "R one-fill changes emitted fused-tile FFP MSL");

  auto ctxRG = ctxBase;
  ctxRG.floatRtOneFillPacked = 2ull;  // stage 0 -> RG one-fill (r,g,1,1)
  const auto srcRG = dxmt9::ffp::makeFfpPixelSource(key, ctxRG);
  checkContains(srcRG, "dxmt9_tile_color_in", "RG one-fill fused-tile FFP reads tile color input");
  checkContains(srcRG, "1.0f, 1.0f, 1.0f, 1.0f", "RG one-fill fused-tile FFP merges 1.0f lanes");
  check(srcRG != srcBase, "RG one-fill changes emitted fused-tile FFP MSL");
  check(srcRG != srcR, "RG one-fill differs from R one-fill in fused-tile FFP MSL");
}

}  // namespace

int main() {
  try {
    testArg0KeysAreSensitive();
    testTriadicSourceEmission();
    testUnboundEnabledStageStillEmitsCombiner();
    testNonzeroTextureStageEmitsMatchingTextureParameter();
    testDisableColorOpTerminatesHigherStages();
    testFusedTileFloatRtOneFill();
  } catch (const TestFailure& failure) {
    std::cerr << "ffp_triadic_msl_spec failed: " << failure.what() << '\n';
    return 1;
  } catch (const std::exception& ex) {
    std::cerr << "ffp_triadic_msl_spec unexpected exception: " << ex.what() << '\n';
    return 1;
  }

  std::cout << "ffp_triadic_msl_spec passed\n";
  return 0;
}
