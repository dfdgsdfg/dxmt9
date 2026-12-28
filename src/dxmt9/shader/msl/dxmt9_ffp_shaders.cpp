#include "shader/msl/dxmt9_ffp_shaders.hpp"

#include "shader/ir/dxmt9_ffp_ir_lower.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"

#include <bit>
#include <sstream>

namespace dxmt9::ffp {

using namespace dxmt9::core;

namespace {

bool useStrictFloatEmulation() noexcept {
  return util::generated::usesStrictFloatEmulation(
      static_cast<util::generated::FloatEmulationMode>(util::runtimeConfig().floatEmulation));
}

std::string makeFfpFallbackFullscreenVertexSource(const FfpVertexKey& key,
                                                  const drawshader::ShaderSourceContext& context) {
  const bool anyClipPlane =
      shaders::generated::ffpClipPlanesEnabled(key.clipPlaneMask, context.clipPlaneMask);
  const u32 activeClipMask =
      (key.clipPlaneMask | context.clipPlaneMask) & ((1u << core::kMaxClipPlanes) - 1u);
  const u32 activeClipCount = anyClipPlane ? static_cast<u32>(std::popcount(activeClipMask)) : 0u;
  shaders::ShaderPreludeOptions preludeOptions{};
  preludeOptions.withClipDistances = (activeClipCount != 0u);
  preludeOptions.withClipDistanceArray = (activeClipCount >= 2u);
  preludeOptions.vsOutLayout = context.vsOutLayout;
  std::ostringstream out;
  out << shaders::makeShaderPrelude(preludeOptions);
  out << "vertex VSOut dxmt9_vs(uint vid [[vertex_id]], "
         "constant VsConsts& vsConsts [[buffer(0)]], "
         "constant FfpVsConsts& ffpVs [[buffer(3)]], "
         "constant DrawVolatile& drawVolatile [[buffer(5)]]) {\n";
  out << "  (void)vsConsts; (void)ffpVs; (void)drawVolatile;\n";
  out << "  VSOut out;\n";
  out << "  float2 p[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };\n";
  out << "  out.position = float4(p[vid % 3], 0.0, 1.0);\n";
  out << "  out.position.xy += ffpVs.halfPixelFixup * out.position.w;\n";
  if (shaders::vsoutEmitColor(context.vsOutLayout)) {
    out << "  out.color = float4(1.0);\n";
  }
  if (shaders::vsoutEmitSecondaryColor(context.vsOutLayout)) {
    out << "  out.secondaryColor = float4(0.0);\n";
  }
  if (shaders::vsoutEmitTexcoord(context.vsOutLayout, 0u)) {
    const std::uint8_t w0 = shaders::vsoutTexcoordWidth(context.vsOutLayout, 0u);
    out << "  out.texcoord0 = float4(float2(vid & 1u, (vid >> 1u) & 1u), 0.0f, 1.0f)"
        << shaders::vsoutTexcoordSwizzle(w0) << ";\n";
  }
  for (size_t i = 1; i < kMaxTextureStages; ++i) {
    if (!shaders::vsoutEmitTexcoord(context.vsOutLayout, i)) continue;
    const std::uint8_t wi = shaders::vsoutTexcoordWidth(context.vsOutLayout, i);
    if (shaders::vsoutEmitTexcoord(context.vsOutLayout, 0u)) {
      const std::uint8_t w0 = shaders::vsoutTexcoordWidth(context.vsOutLayout, 0u);
      out << "  out.texcoord" << i << " = (" << shaders::vsoutWidenTexcoordExpr("out.texcoord0", w0)
          << ")" << shaders::vsoutTexcoordSwizzle(wi) << ";\n";
    } else {
      out << "  out.texcoord" << i << " = float4(0.0f, 0.0f, 0.0f, 1.0f)"
          << shaders::vsoutTexcoordSwizzle(wi) << ";\n";
    }
  }
  if (shaders::vsoutEmitFogFactor(context.vsOutLayout)) {
    out << "  out.fogFactor = 1.0;\n";
  }
  if (shaders::vsoutEmitPointSize(context.vsOutLayout)) {
    out << "  out.pointSize = clamp(ffpVs.pointSize, ffpVs.pointSizeMin, ffpVs.pointSizeMax);\n";
  }
  if (activeClipCount == 1u) {
    const u32 p = static_cast<u32>(std::countr_zero(activeClipMask));
    out << "  out.clipDistance0 = ((ffpVs.clipPlaneMask & (1u << " << p
        << "u)) != 0u) ? dot(ffpVs.clipPlanes[" << p << "u], out.position) : 1.0f;\n";
  } else if (activeClipCount >= 2u) {
    out << "  for (uint i = 0u; i < 6u; ++i) {\n";
    out << "    out.clipDistance[i] = ((ffpVs.clipPlaneMask & (1u << i)) != 0u) "
           "? dot(ffpVs.clipPlanes[i], out.position) : 1.0f;\n";
    out << "  }\n";
  }
  out << "  return out;\n";
  out << "}\n";
  out << "// decoded d3d hash " << key.hash << "\n";
  return out.str();
}

}  // namespace

std::string makeFfpVertexSource(const FfpVertexKey& key,
                                const drawshader::ShaderSourceContext& context) {
  auto lowered = ir::lowerFfpVertexToSsaIr(key, context, /*allowDebugOverrides=*/true);
  if (lowered && ir::verifyIr(*lowered)) {
    ir::optimizeSsaIr(*lowered, ir::IrOptOptions{.fastMath = !useStrictFloatEmulation()});
    if (auto msl = ir::tryEmitRuntimeMsl(*lowered)) {
      return std::move(*msl);
    }
  }
  return makeFfpFallbackFullscreenVertexSource(key, context);
}

std::string makeFfpPixelSource(const FfpPixelKey& key,
                               const drawshader::ShaderSourceContext& context) {
  auto lowered = ir::lowerFfpPixelToSsaIr(key, context, /*allowDebugOverrides=*/true);
  if (lowered && ir::verifyIr(*lowered)) {
    ir::optimizeSsaIr(*lowered, ir::IrOptOptions{.fastMath = !useStrictFloatEmulation()});
    if (auto msl = ir::tryEmitRuntimeMsl(*lowered)) {
      return std::move(*msl);
    }
  }
  shaders::ShaderPreludeOptions preludeOptions{};
  preludeOptions.withClipDistances = false;
  preludeOptions.vsOutLayout = context.vsOutLayout;
  std::ostringstream out;
  out << shaders::makeShaderPrelude(preludeOptions);
  out << "struct FSOut { float4 color0 [[color(0)]]; };\n";
  out << "fragment FSOut dxmt9_fs(VSOut in [[stage_in]]) {\n";
  out << "  (void)in;\n";
  out << "  FSOut result;\n";
  out << "  result.color0 = float4(1.0f, 0.0f, 1.0f, 1.0f);\n";
  out << "  return result;\n";
  out << "}\n";
  out << "// decoded d3d hash " << key.hash << "\n";
  return out.str();
}

}  // namespace dxmt9::ffp
