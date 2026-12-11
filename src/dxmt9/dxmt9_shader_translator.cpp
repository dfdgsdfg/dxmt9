#include "dxmt9_shader_translator.hpp"

#include "dxmt9_shader_decoder.hpp"
#include "dxmt9_shader_runtime_abi.hpp"
#include "dxmt9_shader_runtime_msl.hpp"
#include "dxmt9_shader_ssa_ir.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace dxmt9::translator {

namespace {

bool shaderFp16Enabled() noexcept {
  static const bool enabled = []() noexcept {
    const char* env = std::getenv("DXMT9_SHADER_FP16");
    return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
  }();
  return enabled;
}

std::string translateViaUnifiedPipeline(const ::dxmt9::core::ShaderRef& shader, bool vertex,
                                        const ::dxmt9::drawshader::ShaderSourceContext& context) {
  const auto dec = detail_::translateD3DBytecodeToSpirv(shader, vertex, context);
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
    ir = ir::lowerD3dbcToSsaIr(dec);
    ir::optimizeSsaIr(ir);
  }
  ir::lowerRuntimeAbi(ir, &dec, context);
  ir::RuntimeMslOptions mslOpts{};
  mslOpts.emitHalfPrecision = !vertex && shaderFp16Enabled();
  return ir::emitRuntimeMsl(ir, mslOpts);
}

}  // namespace

std::string emitTranslatedMslFromOptimizedIr(
    ir::IrModule ir, const d3d9bc::SpirvModule& dec, bool vertex,
    const ::dxmt9::drawshader::ShaderSourceContext& context) {
  ir::lowerRuntimeAbi(ir, &dec, context);
  ir::RuntimeMslOptions mslOpts{};
  mslOpts.emitHalfPrecision = !vertex && shaderFp16Enabled();
  return ir::emitRuntimeMsl(ir, mslOpts);
}

std::string makeTranslatedVertexSource(const ::dxmt9::core::ShaderRef& shader,
                                       const ::dxmt9::drawshader::ShaderSourceContext& context) {
  return translateViaUnifiedPipeline(shader, /*vertex=*/true, context);
}

std::string makeTranslatedFragmentSource(const ::dxmt9::core::ShaderRef& shader,
                                         const ::dxmt9::drawshader::ShaderSourceContext& context) {
  return translateViaUnifiedPipeline(shader, /*vertex=*/false, context);
}

::dxmt9::shaders::VSOutLayout collectTranslatedFragmentVaryingLiveness(
    const ::dxmt9::core::ShaderRef& shader,
    const ::dxmt9::drawshader::ShaderSourceContext& context) {
  const auto dec = detail_::translateD3DBytecodeToSpirv(shader, /*vertex=*/false, context);
  return collectTranslatedFragmentVaryingLiveness(dec,
                                                  context.fogActive && !context.stripFogForDebug);
}

::dxmt9::shaders::VSOutLayout collectTranslatedFragmentVaryingLiveness(
    const ::dxmt9::d3d9bc::SpirvModule& module, bool includeFogTail) {
  ir::IrModule ir = ir::lowerD3dbcToSsaIr(module);
  ir::optimizeSsaIr(ir);
  return ir::collectIrFragmentVaryingLiveness(ir, includeFogTail);
}

namespace test {

::dxmt9::d3d9bc::SpirvModule decodeD3DBytecodeForTest(
    const ::dxmt9::core::ShaderRef& shader, bool vertex,
    const ::dxmt9::core::fixture::DrawDesc& desc) {
  return detail_::translateD3DBytecodeToSpirv(shader, vertex,
                                              ::dxmt9::drawshader::makeShaderSourceContext(desc));
}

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
