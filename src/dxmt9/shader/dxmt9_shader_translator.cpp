#include "dxmt9_shader_translator.hpp"

#include "dxmt9_shader_decoder.hpp"
#include "dxmt9_shader_runtime_abi.hpp"
#include "dxmt9_shader_runtime_msl.hpp"
#include "dxmt9_shader_ssa_ir.hpp"
#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace dxmt9::translator {

namespace {

std::expected<std::string, std::string> translateViaUnifiedPipeline(
    const ::dxmt9::core::ShaderRef& shader, bool vertex,
    const ::dxmt9::drawshader::ShaderSourceContext& context) {
  const auto dec = detail_::translateD3DBytecodeToShaderIR(shader, vertex, context);
  ir::IrModule ir;
  if (dec.instructions.empty()) {
    ir.stage = vertex ? d3d9bc::D3DShaderStage::Vertex : d3d9bc::D3DShaderStage::Pixel;
    ir.major = 2u;
    ir.minor = 0u;
    ir.hash = dec.hash;
    ir::BasicBlock entry;
    entry.id = ir::BlockId{0u};
    entry.label = "entry";
    entry.terminator = ir::Return{};
    ir.blocks.push_back(std::move(entry));
  } else {
    const bool strictFloat = util::generated::usesStrictFloatEmulation(
        static_cast<util::generated::FloatEmulationMode>(util::runtimeConfig().floatEmulation));
    ir = ir::lowerD3dbcToSsaIr(dec, strictFloat);
    ir::optimizeSsaIr(ir);
  }
  ir::lowerRuntimeAbi(ir, &dec, context);
  return ir::tryEmitRuntimeMsl(ir);
}

}  // namespace

std::expected<std::string, std::string> emitTranslatedMslFromOptimizedIr(
    ir::IrModule ir, const d3d9bc::ShaderIR& dec, bool vertex,
    const ::dxmt9::drawshader::ShaderSourceContext& context) {
  (void)vertex;
  ir::lowerRuntimeAbi(ir, &dec, context);
  return ir::tryEmitRuntimeMsl(ir);
}

std::expected<std::string, std::string> makeTranslatedVertexSource(
    const ::dxmt9::core::ShaderRef& shader,
    const ::dxmt9::drawshader::ShaderSourceContext& context) {
  return translateViaUnifiedPipeline(shader, /*vertex=*/true, context);
}

std::expected<std::string, std::string> makeTranslatedFragmentSource(
    const ::dxmt9::core::ShaderRef& shader,
    const ::dxmt9::drawshader::ShaderSourceContext& context) {
  return translateViaUnifiedPipeline(shader, /*vertex=*/false, context);
}

::dxmt9::shaders::VSOutLayout collectTranslatedFragmentVaryingLiveness(
    const ::dxmt9::core::ShaderRef& shader,
    const ::dxmt9::drawshader::ShaderSourceContext& context) {
  const auto dec = detail_::translateD3DBytecodeToShaderIR(shader, /*vertex=*/false, context);
  return collectTranslatedFragmentVaryingLiveness(
      dec, context.fogActive && !context.stripFogForDebug && dec.major < 3u);
}

::dxmt9::shaders::VSOutLayout collectTranslatedFragmentVaryingLiveness(
    const ::dxmt9::d3d9bc::ShaderIR& module, bool includeFogTail) {
  ir::IrModule ir = ir::lowerD3dbcToSsaIr(module);
  ir::optimizeSsaIr(ir);
  return ir::collectIrFragmentVaryingLiveness(ir, includeFogTail);
}

namespace test {

::dxmt9::d3d9bc::D3DRegisterRef decodeRegisterRefForTest(std::uint32_t token,
                                                         ::dxmt9::d3d9bc::D3DShaderStage stage) {
  return detail_::decodeRegisterRef(token, stage);
}

std::array<std::uint8_t, 4> decodeSwizzleForTest(std::uint32_t token) {
  return detail_::decodeSwizzle(token);
}

std::uint32_t decodeSourceModifierForTest(std::uint32_t token) {
  return detail_::decodeSourceModifier(token);
}

std::uint32_t decodeDestModifierForTest(std::uint32_t token) {
  return detail_::decodeDestModifier(token);
}

std::uint32_t decodeWriteMaskForTest(std::uint32_t token) {
  return detail_::decodeWriteMask(token);
}

bool tokenHasRelativeAddressingForTest(std::uint32_t token) {
  return detail_::tokenHasRelativeAddressing(token);
}

std::string formatFloatLiteralBitsForTest(std::uint32_t bits) {
  return ir::formatMslFloatLiteralBits(bits);
}

}  // namespace test

}  // namespace dxmt9::translator
