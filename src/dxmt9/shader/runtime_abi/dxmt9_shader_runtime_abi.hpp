#pragma once

// Pure C++20 runtime ABI lowering over typed SSA `dxmt9::ir::IrModule` and
// conservative fragment varying liveness analysis. Zero Metal or ObjC++ deps.

#include "shader/runtime_abi/dxmt9_shader_msl_trace.hpp"
#include "shader/abi/dxmt9_shader_vsout_layout.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"

namespace dxmt9::d3d9bc {
struct ShaderIR;
}

namespace dxmt9::drawshader {
struct ShaderSourceContext;
}

namespace dxmt9::ir {

struct SamplerUsageMasks {
  u16 sampled = 0u;
  u16 declared = 0u;
};

// Derive sampler axes from the optimized IR sent to runtime ABI lowering and AIR emission.
SamplerUsageMasks collectSamplerUsageMasks(const IrModule& mod) noexcept;

// Lower runtime shader ABI features (binding mode, vertex fetch mode,
// function constants, clip planes, half-pixel fixup, point-size clamping,
// fog/alpha-test tails, FETCH4, X8 alpha=1, sampledDepth, SamplerLodBias,
// unbound texture fallback, VSOut trimming, and debug overrides) directly into
// `mod` and populate `mod.abiContract`.
void lowerRuntimeAbi(IrModule& mod, const d3d9bc::ShaderIR* decodedForLayout,
                     const drawshader::ShaderSourceContext& ctx, bool fastMath = true);

// Zero-overhead companion emitting `ABI_TRACE_V1` for `dxmt9-shader-msl-validator`.
void lowerRuntimeAbiWithTrace(IrModule& mod, const d3d9bc::ShaderIR* decodedForLayout,
                              const drawshader::ShaderSourceContext& ctx,
                              AbiTranslationTrace& outTrace, bool fastMath = true);

// Collect conservative VSOut varying liveness from a fragment IrModule
// (respecting SM1.x implicit texcoord/color reads, fog tail, and debug modes).
shaders::VSOutLayout collectIrFragmentVaryingLiveness(const IrModule& mod, bool includeFogTail);

}  // namespace dxmt9::ir
