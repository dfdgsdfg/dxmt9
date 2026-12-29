#include "shader/service/dxmt9_shader_translator.hpp"

#include "shader/ir/dxmt9_shader_d3dbc_trace.hpp"
#include "shader/ir/dxmt9_shader_d3dbc_validator_client.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_trace.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_validator_client.hpp"
#include "shader/runtime_abi/dxmt9_shader_pp_narrow.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"
#include "log/log.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace dxmt9::translator {

namespace {

bool useStrictFloatEmulation() noexcept {
  return util::generated::usesStrictFloatEmulation(
      static_cast<util::generated::FloatEmulationMode>(util::runtimeConfig().floatEmulation));
}

std::vector<std::uint32_t> extractRawWords(const ::dxmt9::core::ShaderRef& shader) {
  const auto* bc = shader.bytecode();
  if (!bc) return {};
  const size_t nWords = bc->bytes.size() / sizeof(std::uint32_t);
  std::vector<std::uint32_t> words(nWords);
  if (nWords > 0u) {
    std::memcpy(words.data(), bc->bytes.data(), nWords * sizeof(std::uint32_t));
  }
  return words;
}

void handleD3dbcCertifyVerdict(bool vertex, std::uint64_t hash,
                               const d3dbc::D3dbcValidatorVerdict& verdict,
                               d3dbc::RuntimeD3dbcCertifyMode mode) {
  if (verdict.valid) return;
  util::logf(util::LogLevel::Error, "dxmt9-shader-translator",
             "d3dbc-certify REJECT isVertex=%u hash=0x%016llx reason=%s", vertex ? 1u : 0u,
             static_cast<unsigned long long>(hash), verdict.reason.c_str());
  if (mode == d3dbc::RuntimeD3dbcCertifyMode::Strict) {
    std::abort();
  }
}

void handleMslCertifyVerdict(const char* stageName, bool vertex, std::uint64_t hash,
                             const msl::MslValidatorVerdict& verdict,
                             msl::RuntimeMslCertifyMode mode) {
  if (verdict.valid) return;
  util::logf(util::LogLevel::Error, "dxmt9-shader-translator",
             "%s-certify REJECT isVertex=%u hash=0x%016llx reason=%s", stageName, vertex ? 1u : 0u,
             static_cast<unsigned long long>(hash), verdict.reason.c_str());
  if (mode == msl::RuntimeMslCertifyMode::Strict) {
    std::abort();
  }
}

std::expected<std::string, std::string> emitPostOptWithOptionalCertify(
    ir::IrModule& ir, const d3d9bc::ShaderIR& dec, bool vertex,
    const ::dxmt9::drawshader::ShaderSourceContext& context, bool strictFloat) {
  const auto certifyMode = msl::runtimeMslCertifyMode();
  if (certifyMode == msl::RuntimeMslCertifyMode::Off) {
    ir::lowerRuntimeAbi(ir, &dec, context, !strictFloat);
    ir::narrowPartialPrecisionFp16(ir, context.enablePartialPrecisionFp16, !strictFloat);
    return ir::tryEmitRuntimeMsl(ir);
  }
  ir::AbiTranslationTrace abiTrace;
  ir::lowerRuntimeAbiWithTrace(ir, &dec, context, abiTrace, !strictFloat);
  handleMslCertifyVerdict("abi", vertex, ir.hash,
                          msl::certifyRuntimeAbiTrace(abiTrace.abiTraceV1Text), certifyMode);
  ir::PpTranslationTrace ppTrace;
  ir::narrowPartialPrecisionFp16(ir, context.enablePartialPrecisionFp16, !strictFloat, &ppTrace);
  handleMslCertifyVerdict("pp", vertex, ir.hash,
                          msl::certifyRuntimePpTrace(ppTrace.ppTraceV1Text), certifyMode);
  auto mslRes = ir::tryEmitRuntimeMslWithTrace(ir, !strictFloat);
  if (!mslRes) {
    return std::unexpected(mslRes.error());
  }
  handleMslCertifyVerdict("msl", vertex, ir.hash,
                          msl::certifyRuntimeMslTrace(mslRes->trace.mslTraceV1Text), certifyMode);
  return std::move(mslRes->mslSource);
}

std::expected<std::string, std::string> translateViaUnifiedPipeline(
    const ::dxmt9::core::ShaderRef& shader, bool vertex,
    const ::dxmt9::drawshader::ShaderSourceContext& context) {
  const auto dec = detail_::translateD3DBytecodeToShaderIR(shader, vertex, context);
  const bool strictFloat = useStrictFloatEmulation();
  const ir::IrOptOptions optOpts{.fastMath = !strictFloat};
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
    const auto d3dbcCertifyMode = d3dbc::runtimeD3dbcCertifyMode();
    if (d3dbcCertifyMode == d3dbc::RuntimeD3dbcCertifyMode::Off) {
      ir = ir::lowerD3dbcToSsaIr(dec, strictFloat);
    } else {
      const auto rawWords = extractRawWords(shader);
      ir::LowerTranslationTrace lowerTrace;
      ir = ir::lowerD3dbcToSsaIrWithTrace(rawWords, dec, lowerTrace, strictFloat);
      handleD3dbcCertifyVerdict(vertex, ir.hash,
                                d3dbc::certifyRuntimeLowerTrace(lowerTrace.lowerTraceV1Text),
                                d3dbcCertifyMode);
    }
    const auto certifyMode = msl::runtimeMslCertifyMode();
    if (certifyMode == msl::RuntimeMslCertifyMode::Off) {
      ir::optimizeSsaIr(ir, optOpts);
    } else {
      ir::OptTranslationTrace optTrace;
      ir::optimizeSsaIrWithTrace(ir, optTrace, optOpts, !strictFloat);
      handleMslCertifyVerdict("opt", vertex, ir.hash,
                              msl::certifyRuntimeOptTrace(optTrace.optTraceV1Text), certifyMode);
    }
  }
  return emitPostOptWithOptionalCertify(ir, dec, vertex, context, strictFloat);
}

}  // namespace

std::expected<std::string, std::string> emitTranslatedMslFromOptimizedIr(
    ir::IrModule ir, const d3d9bc::ShaderIR& dec, bool vertex,
    const ::dxmt9::drawshader::ShaderSourceContext& context) {
  return emitPostOptWithOptionalCertify(ir, dec, vertex, context, useStrictFloatEmulation());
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
  const bool strictFloat = useStrictFloatEmulation();
  ir::IrModule ir = ir::lowerD3dbcToSsaIr(module, strictFloat);
  ir::optimizeSsaIr(ir, ir::IrOptOptions{.fastMath = !strictFloat});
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
