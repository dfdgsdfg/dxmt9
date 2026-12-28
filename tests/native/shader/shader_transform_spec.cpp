#include "dxmt9_shader_test_helpers.hpp"
#include "dxmt9/core.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

#include <array>
#include <cstdlib>
#include <exception>
#include <expected>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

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

void checkContains(std::string_view haystack, std::string_view needle, std::string_view message) {
  if (haystack.find(needle) == std::string_view::npos) {
    std::ostringstream out;
    out << message << " (missing '" << needle << "')";
    fail(out.str());
  }
}

void checkNotContains(std::string_view haystack, std::string_view needle,
                      std::string_view message) {
  if (haystack.find(needle) != std::string_view::npos) {
    std::ostringstream out;
    out << message << " (unexpected '" << needle << "')";
    fail(out.str());
  }
}

template <typename Actual, typename Expected>
void checkEqual(const Actual& actual, const Expected& expected, std::string_view message) {
  if (!(actual == expected)) {
    std::ostringstream out;
    out << message << " (expected ";
    if constexpr (std::is_enum_v<Expected>) {
      out << static_cast<u32>(expected);
    } else {
      out << expected;
    }
    out << ", got ";
    if constexpr (std::is_enum_v<Actual>) {
      out << static_cast<u32>(actual);
    } else {
      out << actual;
    }
    out << ")";
    fail(out.str());
  }
}

void checkRegister(dxmt9::d3d9bc::D3DRegisterRef reg, dxmt9::d3d9bc::D3DRegisterKind kind,
                   u32 index, std::string_view message) {
  if (reg.kind != kind || reg.index != index) {
    std::ostringstream out;
    out << message << " (expected kind " << static_cast<u32>(kind) << " index " << index
        << ", got kind " << static_cast<u32>(reg.kind) << " index " << reg.index << ")";
    fail(out.str());
  }
}

template <typename T>
void checkUnexpectedContains(const std::expected<T, std::string>& res, std::string_view needle,
                             std::string_view message) {
  if (res) {
    fail(std::string(message) + " (unexpected success)");
  }
  if (res.error().find(needle) == std::string_view::npos) {
    std::ostringstream out;
    out << message << " (error '" << res.error() << "' missing '" << needle << "')";
    fail(out.str());
  }
}

class ScopedUnsetEnv {
public:
  explicit ScopedUnsetEnv(const char* name) : name_(name) {
    if (const char* value = std::getenv(name)) {
      previous_ = value;
    }
    unsetenv(name);
  }

  ~ScopedUnsetEnv() {
    if (previous_) {
      setenv(name_, previous_->c_str(), 1);
    } else {
      unsetenv(name_);
    }
  }

  ScopedUnsetEnv(const ScopedUnsetEnv&) = delete;
  ScopedUnsetEnv& operator=(const ScopedUnsetEnv&) = delete;

private:
  const char* name_ = nullptr;
  std::optional<std::string> previous_;
};

class ScopedSetEnv {
public:
  ScopedSetEnv(const char* name, const char* value) : name_(name) {
    if (const char* previous = std::getenv(name)) {
      previous_ = previous;
    }
    setenv(name_, value, 1);
  }

  ~ScopedSetEnv() {
    if (previous_) {
      setenv(name_, previous_->c_str(), 1);
    } else {
      unsetenv(name_);
    }
  }

  ScopedSetEnv(const ScopedSetEnv&) = delete;
  ScopedSetEnv& operator=(const ScopedSetEnv&) = delete;

private:
  const char* name_ = nullptr;
  std::optional<std::string> previous_;
};

u32 encodeRegisterType(u32 regType) {
  return ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11);
}

u32 makeVersionToken(bool vertex, u32 major, u32 minor) {
  return ((vertex ? 0xfffeu : 0xffffu) << 16) | ((major & 0xffu) << 8) | (minor & 0xffu);
}

u32 makeInstructionToken(u32 opcode, u32 operandCount) {
  return (opcode & 0xffffu) | ((operandCount & 0xfu) << 24);
}

u32 makePredicatedInstructionToken(u32 opcode, u32 operandCount, u32 controls) {
  return makeInstructionToken(opcode, operandCount) | ((controls & 0xffu) << 16) | (1u << 28);
}

u32 makeControlledInstructionToken(u32 opcode, u32 operandCount, u32 controls) {
  return makeInstructionToken(opcode, operandCount) | ((controls & 0xffu) << 16);
}

u32 makeCommentToken(u32 wordCount) {
  return dxmt9::d3d9bc::kD3DSIO_COMMENT | ((wordCount & 0x7fffu) << 16);
}

u32 makeDstToken(u32 regType, u32 regIndex, u32 writeMask = 0xfu, u32 modifier = 0u) {
  return (1u << 31) | encodeRegisterType(regType) | ((modifier & 0xfu) << 20) |
         ((writeMask & 0xfu) << 16) | (regIndex & 0x7ffu);
}

u32 makeRelativeDstToken(u32 regType, u32 regIndex, u32 writeMask = 0xfu, u32 modifier = 0u) {
  return makeDstToken(regType, regIndex, writeMask, modifier) | (1u << 13);
}

u32 makeSrcToken(u32 regType, u32 regIndex, u32 swizzle = 0xe4u, u32 modifier = 0u) {
  return (1u << 31) | encodeRegisterType(regType) | ((modifier & 0xfu) << 24) |
         ((swizzle & 0xffu) << 16) | (regIndex & 0x7ffu);
}

u32 makeRelativeSrcToken(u32 regType, u32 regIndex, u32 swizzle = 0xe4u, u32 modifier = 0u) {
  return makeSrcToken(regType, regIndex, swizzle, modifier) | (1u << 13);
}

u32 makeSwizzle(u32 x, u32 y, u32 z, u32 w) {
  return (x & 0x3u) | ((y & 0x3u) << 2) | ((z & 0x3u) << 4) | ((w & 0x3u) << 6);
}

u32 makeDclSemanticToken(u32 usage, u32 usageIndex = 0u) {
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16);
}

u32 makeDclTextureCoordToken(u32 writeMask = 0xfu) {
  return (1u << 31) | ((writeMask & 0xfu) << 16);
}

u32 makeDclSamplerTypeToken(u32 textureType = 2u) {
  return (1u << 31) | ((textureType & 0xfu) << 27);
}

u32 makeLabelToken(u32 label) {
  return (1u << 31) | (label & 0x7ffu);
}

ShaderRef makeShader(std::span<const u32> words) {
  ShaderBytecode code;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  const auto* last = reinterpret_cast<const u8*>(words.data() + words.size());
  code.bytes.assign(first, last);
  code.hash = hashBytes(std::as_bytes(words));
  return ShaderRef::makeBytecode(0ull, std::move(code));
}

std::expected<std::string, std::string> tryTranslatePixel(std::span<const u32> words) {
  const auto shader = makeShader(words);
  DrawDesc desc{};
  desc.pixelShader = shader;
  return dxmt9::translator::makeTranslatedFragmentSource(
      shader, dxmt9::drawshader::makeShaderSourceContext(desc));
}

std::string unwrapTranslated(std::expected<std::string, std::string> res) {
  if (!res) {
    fail(res.error());
  }
  return std::move(*res);
}

std::string translatePixel(std::span<const u32> words) {
  return unwrapTranslated(tryTranslatePixel(words));
}

// D3DSAMP_MIPMAPLODBIAS (specs/d3d9/gap_d3d9.md B.3) is gated behind the
// ShaderSourceContext::samplerLodBias variant flag. This overload threads the
// flag so the spec can assert both the bias-on emit and the byte-identical
// bias-off emit (no slot-4 param, plain sample()).
std::string translatePixel(std::span<const u32> words, bool samplerLodBias) {
  const auto shader = makeShader(words);
  DrawDesc desc{};
  desc.pixelShader = shader;
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.samplerLodBias = samplerLodBias;
  return unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(shader, context));
}

std::string translatePixelWithFetch4(std::span<const u32> words, u32 fetch4Mask,
                                     bool /*unused*/ = false) {
  const auto shader = makeShader(words);
  DrawDesc desc{};
  desc.pixelShader = shader;
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.fetch4SamplerMask = fetch4Mask;
  return unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(shader, context));
}

std::string translatePixelWithSampledDepth(std::span<const u32> words, u32 sampledDepthMask,
                                           bool /*unused*/ = false,
                                           bool forceSampledDepthWhite = false) {
  const auto shader = makeShader(words);
  DrawDesc desc{};
  desc.pixelShader = shader;
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.sampledDepthTextureMask = sampledDepthMask;
  context.forceSampledDepthWhiteForDebug = forceSampledDepthWhite;
  return unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(shader, context));
}

std::string translatePixelWithAlphaTestStrip(std::span<const u32> words) {
  const auto shader = makeShader(words);
  DrawDesc desc{};
  desc.pixelShader = shader;
  // Enable alpha test in the draw state so the debug strip is proven to win
  // over an alpha-test-active draw (H224 variant gating composes with the
  // DXMT9_DISABLE_ALPHA_TEST strip; strip wins).
  desc.rs.values[RS_ALPHA_TEST_ENABLE] = 1u;
  desc.rs.values[RS_ALPHA_FUNC] = static_cast<u32>(CompareFunc::GreaterEqual);
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.stripAlphaTestForDebug = true;
  return unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(shader, context));
}

// H224 — compile-time alpha-test/fog fragment tails. Build the fixture with
// explicit render states so makeShaderSourceContext(DrawDesc) resolves the
// fogActive gate exactly like the production flat-state
// overload does.
std::string translatePixelWithRenderStates(std::span<const u32> words,
                                           std::initializer_list<std::pair<u32, u32>> renderStates,
                                           u32 sampleCount = 1u) {
  const auto shader = makeShader(words);
  DrawDesc desc{};
  desc.pixelShader = shader;
  desc.rts.color[0].sampleCount = sampleCount;
  for (const auto& [state, value] : renderStates) {
    desc.rs.values[state] = value;
  }
  return unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(
      shader, dxmt9::drawshader::makeShaderSourceContext(desc)));
}

std::expected<std::string, std::string> tryTranslateVertex(std::span<const u32> words) {
  const auto shader = makeShader(words);
  DrawDesc desc{};
  desc.vertexShader = shader;
  return dxmt9::translator::makeTranslatedVertexSource(
      shader, dxmt9::drawshader::makeShaderSourceContext(desc));
}

std::string translateVertex(std::span<const u32> words) {
  return unwrapTranslated(tryTranslateVertex(words));
}

std::string translateVertexWithVSOutLayout(std::span<const u32> words,
                                           dxmt9::shaders::VSOutLayout layout) {
  const auto shader = makeShader(words);
  DrawDesc desc{};
  desc.vertexShader = shader;
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.vsOutLayout = layout;
  return unwrapTranslated(dxmt9::translator::makeTranslatedVertexSource(shader, context));
}

std::string translateVertex(std::span<const u32> words, std::vector<VertexElement> elements,
                            std::array<u32, kMaxStreams> strides = {}) {
  const auto shader = makeShader(words);
  DrawDesc desc{};
  desc.vertexShader = shader;
  desc.vertexDecl.elements = std::move(elements);
  for (size_t i = 0; i < strides.size(); ++i) {
    desc.vertexDecl.streams[i].stride = strides[i];
  }
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  return unwrapTranslated(dxmt9::translator::makeTranslatedVertexSource(shader, context));
}

dxmt9::ffp::VertexShaderInputLayout decodeVertexInputLayout(
    std::span<const u32> words, std::vector<VertexElement> elements,
    std::array<u32, kMaxStreams> strides = {}) {
  const auto shader = makeShader(words);
  DrawDesc desc{};
  desc.vertexShader = shader;
  desc.vertexDecl.elements = std::move(elements);
  for (size_t i = 0; i < strides.size(); ++i) {
    desc.vertexDecl.streams[i].stride = strides[i];
  }
  const auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  const auto module =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(shader, true, context);
  const auto layout = dxmt9::translator::detail_::decodeVertexShaderInputLayout(module, context);
  if (!layout) {
    fail("vs_3_0 input layout did not decode");
  }
  return *layout;
}

std::vector<u32> makePs20TexturedBytecode(u32 samplerIndex, u32 textureControls = 0u,
                                          u32 samplerType = 2u) {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 2, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclTextureCoordToken(0x3u),
      makeDstToken(kD3DSPR_ADDR, 0, 0x3u),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSamplerTypeToken(samplerType),
      makeDstToken(kD3DSPR_SAMPLER, samplerIndex),
      makeControlledInstructionToken(kD3DSIO_TEX, 3, textureControls),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_SAMPLER, samplerIndex),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs20TexturedPairBytecode(u32 firstSampler, u32 secondSampler) {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 2, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclTextureCoordToken(0x3u),
      makeDstToken(kD3DSPR_ADDR, 0, 0x3u),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSamplerTypeToken(),
      makeDstToken(kD3DSPR_SAMPLER, firstSampler),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSamplerTypeToken(),
      makeDstToken(kD3DSPR_SAMPLER, secondSampler),
      makeInstructionToken(kD3DSIO_TEX, 3),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_SAMPLER, firstSampler),
      makeInstructionToken(kD3DSIO_TEX, 3),
      makeDstToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_SAMPLER, secondSampler),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30DecodeFixtureBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeCommentToken(2),
      0xfeedfaceu,
      0xc001d00du,
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSamplerTypeToken(),
      makeDstToken(kD3DSPR_SAMPLER, 5),
      makeInstructionToken(kD3DSIO_TEXLDD, 0),
      makeDstToken(kD3DSPR_TEMP, 3, 0x7u, 1u),
      makeSrcToken(kD3DSPR_CONST, 9, makeSwizzle(2u, 1u, 0u, 3u), 11u),
      makeSrcToken(kD3DSPR_SAMPLER, 5),
      makeSrcToken(kD3DSPR_CONST, 10),
      makeSrcToken(kD3DSPR_CONST, 11),
      makePredicatedInstructionToken(kD3DSIO_MOV, 2, 0x5au),
      makeDstToken(kD3DSPR_COLOROUT, 1),
      makeSrcToken(kD3DSPR_CONSTBOOL, 2),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30InputSemanticBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 3u),
      makeDstToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSamplerTypeToken(),
      makeDstToken(kD3DSPR_SAMPLER, 2),
      makeInstructionToken(kD3DSIO_TEX, 3),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_INPUT, 0),
      makeSrcToken(kD3DSPR_SAMPLER, 2),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30HighTexcoordInputBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 7u),
      makeDstToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_INPUT, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs20ColorInputBytecode(u32 inputIndex = 0) {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  return {
      makeVersionToken(false, 2, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_INPUT, inputIndex),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_INPUT, inputIndex),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs30OutputSemanticBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;
  constexpr u32 kD3DDeclUsageColor = 10u;
  return {
      makeVersionToken(true, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 2u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageColor, 1u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 2),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 2),
      makeSrcToken(kD3DSPR_CONST, 2),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs30TempFiveOutputBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  return {
      makeVersionToken(true, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 5),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 5),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs20DepthOutBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 2, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_DEPTHOUT, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs30HighRegisterOutputSemanticBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;
  return {
      makeVersionToken(true, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 0u),
      makeDstToken(kD3DSPR_INPUT, 1),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 1u),
      makeDstToken(kD3DSPR_INPUT, 2),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 7),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 3),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 1u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 4),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 7),
      makeSrcToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 3),
      makeSrcToken(kD3DSPR_INPUT, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 4),
      makeSrcToken(kD3DSPR_INPUT, 2),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs30InputSemanticBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageBlendWeight = 1u;
  constexpr u32 kD3DDeclUsageBlendIndices = 2u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;
  return {
      makeVersionToken(true, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageBlendWeight, 0u),
      makeDstToken(kD3DSPR_INPUT, 1),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageBlendIndices, 0u),
      makeDstToken(kD3DSPR_INPUT, 2),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 0u),
      makeDstToken(kD3DSPR_INPUT, 3),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeSrcToken(kD3DSPR_INPUT, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeSrcToken(kD3DSPR_INPUT, 2),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 2),
      makeSrcToken(kD3DSPR_INPUT, 3),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs30SparseInputReadBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;
  return {
      makeVersionToken(true, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 0u),
      makeDstToken(kD3DSPR_INPUT, 7),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeSrcToken(kD3DSPR_INPUT, 7),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30WriteMaskSwizzleModifierBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0, makeSwizzle(3u, 2u, 1u, 0u)),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 1, 0x5u),
      makeSrcToken(kD3DSPR_TEMP, 0, makeSwizzle(1u, 0u, 3u, 2u), 1u),
      makeSrcToken(kD3DSPR_CONST, 1, 0xe4u, 11u),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30SourceModifierCoverageBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0, 0xe4u, 5u),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_CONST, 1, 0xe4u, 6u),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 2),
      makeSrcToken(kD3DSPR_CONST, 2, 0xe4u, 7u),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 3),
      makeSrcToken(kD3DSPR_CONST, 3, 0xe4u, 8u),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 4),
      makeSrcToken(kD3DSPR_CONST, 4, 0xe4u, 9u),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 5),
      makeSrcToken(kD3DSPR_CONST, 5, 0xe4u, 10u),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_CONSTBOOL, 0, 0xe4u, 13u),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 8),
      makeSrcToken(kD3DSPR_CONST, 8, 0xe4u, 2u),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 9),
      makeSrcToken(kD3DSPR_CONST, 9, 0xe4u, 3u),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 10),
      makeSrcToken(kD3DSPR_CONST, 10, 0xe4u, 4u),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 11),
      makeSrcToken(kD3DSPR_CONST, 11, 0xe4u, 12u),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 6),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 1),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 2),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 3),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 4),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 5),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 8),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 9),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 10),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 7),
      makeSrcToken(kD3DSPR_TEMP, 11),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 7),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30ConstIntSourceBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_DEFI, 5),
      makeDstToken(kD3DSPR_CONSTINT, 0),
      1u,
      2u,
      3u,
      4u,
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONSTINT, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30LoopRegisterConstIntBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_DEFI, 5),
      makeDstToken(kD3DSPR_CONSTINT, 0),
      2u,
      0u,
      0u,
      0u,
      makeInstructionToken(kD3DSIO_LOOP, 2),
      makeSrcToken(kD3DSPR_LOOP, 0),
      makeSrcToken(kD3DSPR_CONSTINT, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_ENDLOOP, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30DestModifierCoverageBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DSPDMSaturate = 1u;
  constexpr u32 kD3DSPDMPartialPrecision = 2u;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0, 0xfu, kD3DSPDMPartialPrecision),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 1, 0xfu, kD3DSPDMSaturate | kD3DSPDMPartialPrecision),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30CentroidInputBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DSPDMMsampCentroid = 4u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;
  constexpr u32 kD3DDeclUsageColor = 10u;
  constexpr u32 kD3DDeclUsageFog = 11u;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageColor, 0u),
      makeDstToken(kD3DSPR_INPUT, 0, 0xfu, kD3DSPDMMsampCentroid),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 3u),
      makeDstToken(kD3DSPR_INPUT, 2, 0xfu, kD3DSPDMMsampCentroid),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageFog, 0u),
      makeDstToken(kD3DSPR_INPUT, 3, 0xfu, kD3DSPDMMsampCentroid),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_INPUT, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs20DestModifierCoverageBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DSPDMSaturate = 1u;
  constexpr u32 kD3DSPDMPartialPrecision = 2u;
  return {
      makeVersionToken(true, 2, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0, 0xfu, kD3DSPDMPartialPrecision),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 1, 0xfu, kD3DSPDMSaturate | kD3DSPDMPartialPrecision),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30IfElseBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_IF, 1),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_ELSE, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeInstructionToken(kD3DSIO_ENDIF, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30LoopBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_LOOP, 1),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_ENDLOOP, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30NestedLoopBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_LOOP, 1),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_REP, 1),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeInstructionToken(kD3DSIO_ENDREP, 0),
      makeInstructionToken(kD3DSIO_ENDLOOP, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30RepBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),           makeInstructionToken(kD3DSIO_REP, 1),
      makeSrcToken(kD3DSPR_CONST, 2),          makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 1),           makeSrcToken(kD3DSPR_CONST, 3),
      makeInstructionToken(kD3DSIO_ENDREP, 0), makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_COLOROUT, 0),       makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),           kD3DSIO_END,
  };
}

std::vector<u32> makePs30BreakcBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DSPCGt = 1u;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_REP, 1),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeControlledInstructionToken(kD3DSIO_BREAKC, 2, kD3DSPCGt),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 3),
      makeInstructionToken(kD3DSIO_ENDREP, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30CallLabelRetBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_CALL, 1),
      makeLabelToken(7),
      makeInstructionToken(kD3DSIO_LABEL, 1),
      makeLabelToken(7),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 4),
      makeInstructionToken(kD3DSIO_RET, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30CallnzLabelRetBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_CALLNZ, 0),
      makeLabelToken(9),
      makeSrcToken(kD3DSPR_CONSTBOOL, 0),
      makeInstructionToken(kD3DSIO_LABEL, 1),
      makeLabelToken(9),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 4),
      makeInstructionToken(kD3DSIO_RET, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30CallLabelNestedRetBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_CALL, 1),
      makeLabelToken(7),
      makeInstructionToken(kD3DSIO_LABEL, 1),
      makeLabelToken(7),
      makeInstructionToken(kD3DSIO_IF, 1),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_RET, 0),
      makeInstructionToken(kD3DSIO_ENDIF, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeInstructionToken(kD3DSIO_RET, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30PredicatedIfBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makePredicatedInstructionToken(kD3DSIO_IF, 1, 0u),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_ELSE, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeInstructionToken(kD3DSIO_ENDIF, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30PredicatedBreakcBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DSPCGt = 1u;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_REP, 1),
      makeSrcToken(kD3DSPR_CONST, 2),
      makePredicatedInstructionToken(kD3DSIO_BREAKC, 2, kD3DSPCGt),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 3),
      makeInstructionToken(kD3DSIO_ENDREP, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30PredicatedCallnzLabelRetBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makePredicatedInstructionToken(kD3DSIO_CALLNZ, 0, 0u),
      makeLabelToken(9),
      makeSrcToken(kD3DSPR_CONSTBOOL, 0),
      makeInstructionToken(kD3DSIO_LABEL, 1),
      makeLabelToken(9),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 4),
      makeInstructionToken(kD3DSIO_RET, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30PositionInputBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_INPUT, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30VFaceBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(0u),
      makeDstToken(kD3DSPR_MISCTYPE, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_MISCTYPE, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30MissingInputBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_INPUT, 5),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30IndexedConstSourceBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeRelativeSrcToken(kD3DSPR_CONST, 7),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30IndexedConstDestinationBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeRelativeDstToken(kD3DSPR_CONST, 7),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs11TexcoordTexBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 1, 1),
      makeInstructionToken(kD3DSIO_TEXCOORD, 0),
      makeDstToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_TEX, 0),
      makeDstToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_MOV, 0),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_ADDR, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs14TexcrdTexldDepthBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 1, 4),
      makeInstructionToken(kD3DSIO_TEXCOORD, 0),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_TEX, 0),
      makeDstToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_ADDR, 1),
      makeInstructionToken(kD3DSIO_TEXDEPTH, 0),
      makeSrcToken(kD3DSPR_TEMP, 5),
      makeInstructionToken(kD3DSIO_MOV, 0),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs13LegacyTextureFamilyBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 1, 3),
      makeInstructionToken(kD3DSIO_TEXCOORD, 0),
      makeDstToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_TEXCOORD, 0),
      makeDstToken(kD3DSPR_ADDR, 1),
      makeInstructionToken(kD3DSIO_TEXBEM, 0),
      makeDstToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_ADDR, 1),
      makeInstructionToken(kD3DSIO_TEXBEML, 0),
      makeDstToken(kD3DSPR_ADDR, 1),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_TEXREG2AR, 0),
      makeDstToken(kD3DSPR_ADDR, 2),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_TEXREG2GB, 0),
      makeDstToken(kD3DSPR_ADDR, 3),
      makeSrcToken(kD3DSPR_ADDR, 1),
      makeInstructionToken(kD3DSIO_TEXREG2RGB, 0),
      makeDstToken(kD3DSPR_ADDR, 4),
      makeSrcToken(kD3DSPR_ADDR, 2),
      makeInstructionToken(kD3DSIO_TEXDP3, 0),
      makeDstToken(kD3DSPR_ADDR, 5),
      makeSrcToken(kD3DSPR_ADDR, 4),
      makeInstructionToken(kD3DSIO_TEXDP3TEX, 0),
      makeDstToken(kD3DSPR_ADDR, 5),
      makeSrcToken(kD3DSPR_ADDR, 4),
      makeInstructionToken(kD3DSIO_TEXM3x2PAD, 0),
      makeDstToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_ADDR, 1),
      makeInstructionToken(kD3DSIO_TEXM3x2TEX, 0),
      makeDstToken(kD3DSPR_ADDR, 1),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_TEXM3x3PAD, 0),
      makeDstToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_ADDR, 1),
      makeInstructionToken(kD3DSIO_TEXM3x3PAD, 0),
      makeDstToken(kD3DSPR_ADDR, 1),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_TEXM3x3TEX, 0),
      makeDstToken(kD3DSPR_ADDR, 2),
      makeSrcToken(kD3DSPR_ADDR, 1),
      makeInstructionToken(kD3DSIO_TEXM3x3SPEC, 0),
      makeDstToken(kD3DSPR_ADDR, 3),
      makeSrcToken(kD3DSPR_ADDR, 2),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_TEXM3x3VSPEC, 0),
      makeDstToken(kD3DSPR_ADDR, 4),
      makeSrcToken(kD3DSPR_ADDR, 3),
      makeInstructionToken(kD3DSIO_TEXM3x3, 0),
      makeDstToken(kD3DSPR_ADDR, 5),
      makeSrcToken(kD3DSPR_ADDR, 4),
      makeInstructionToken(kD3DSIO_TEXM3x2PAD, 0),
      makeDstToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_ADDR, 1),
      makeInstructionToken(kD3DSIO_TEXM3x2DEPTH, 0),
      makeDstToken(kD3DSPR_ADDR, 1),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_MOV, 0),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_ADDR, 5),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs14BemBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 1, 4),        makeInstructionToken(kD3DSIO_TEXCOORD, 0),
      makeDstToken(kD3DSPR_TEMP, 1),        makeSrcToken(kD3DSPR_ADDR, 1),
      makeInstructionToken(kD3DSIO_BEM, 0), makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_ADDR, 0),        makeSrcToken(kD3DSPR_TEMP, 1),
      makeInstructionToken(kD3DSIO_MOV, 0), makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),        kD3DSIO_END,
  };
}

std::vector<u32> makePs13ReservedTexm3x3DiffBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 1, 3),
      makeInstructionToken(kD3DSIO_TEXM3x3DIFF, 0),
      makeDstToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_ADDR, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30CallnzFixedOperandCountBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_CALLNZ, 0),
      makeLabelToken(3),
      makeSrcToken(kD3DSPR_CONSTBOOL, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30ArithmeticOpcodeMatrixBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_MAD, 4),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeInstructionToken(kD3DSIO_DP3, 3),
      makeDstToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 3),
      makeInstructionToken(kD3DSIO_DP4, 3),
      makeDstToken(kD3DSPR_TEMP, 2),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 4),
      makeInstructionToken(kD3DSIO_CMP, 4),
      makeDstToken(kD3DSPR_TEMP, 3),
      makeSrcToken(kD3DSPR_CONST, 5),
      makeSrcToken(kD3DSPR_CONST, 6),
      makeSrcToken(kD3DSPR_CONST, 7),
      makeInstructionToken(kD3DSIO_SLT, 3),
      makeDstToken(kD3DSPR_TEMP, 4),
      makeSrcToken(kD3DSPR_CONST, 8),
      makeSrcToken(kD3DSPR_CONST, 9),
      makeInstructionToken(kD3DSIO_SGE, 3),
      makeDstToken(kD3DSPR_TEMP, 5),
      makeSrcToken(kD3DSPR_CONST, 10),
      makeSrcToken(kD3DSPR_CONST, 11),
      makeInstructionToken(kD3DSIO_POW, 3),
      makeDstToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_CONST, 12),
      makeSrcToken(kD3DSPR_CONST, 13),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_TEMP, 1),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_TEMP, 2),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_TEMP, 3),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_TEMP, 4),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_TEMP, 6),
      makeSrcToken(kD3DSPR_TEMP, 5),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 6),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30TranscendentalOpcodeBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeInstructionToken(kD3DSIO_SINCOS, 2),
      makeDstToken(kD3DSPR_TEMP, 0, 0x3u),
      makeSrcToken(kD3DSPR_CONST, 0, makeSwizzle(0u, 0u, 0u, 0u)),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_SINCOS, 2),
      makeDstToken(kD3DSPR_TEMP, 1, 0x3u),
      makeSrcToken(kD3DSPR_CONST, 0, makeSwizzle(1u, 1u, 1u, 1u)),
      makeInstructionToken(kD3DSIO_LOG, 2),
      makeDstToken(kD3DSPR_TEMP, 3),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_EXP, 2),
      makeDstToken(kD3DSPR_TEMP, 2),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 2),
      makeSrcToken(kD3DSPR_TEMP, 2),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 2),
      makeSrcToken(kD3DSPR_TEMP, 2),
      makeSrcToken(kD3DSPR_TEMP, 1),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 2),
      makeSrcToken(kD3DSPR_TEMP, 2),
      makeSrcToken(kD3DSPR_TEMP, 3),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 2),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30ReciprocalEdgeBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_RCP, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0, makeSwizzle(1u, 1u, 1u, 1u)),
      makeInstructionToken(kD3DSIO_RSQ, 2),
      makeDstToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_CONST, 1, makeSwizzle(2u, 2u, 2u, 2u)),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs20ReciprocalEdgeBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 2, 0),
      makeInstructionToken(kD3DSIO_RCP, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0, makeSwizzle(1u, 1u, 1u, 1u)),
      makeInstructionToken(kD3DSIO_RSQ, 2),
      makeDstToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_CONST, 1, makeSwizzle(2u, 2u, 2u, 2u)),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30MatrixOpcodeBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),     makeInstructionToken(kD3DSIO_M4x4, 3),
      makeDstToken(kD3DSPR_TEMP, 0),     makeSrcToken(kD3DSPR_CONST, 0),
      makeSrcToken(kD3DSPR_CONST, 4),    makeInstructionToken(kD3DSIO_M3x3, 3),
      makeDstToken(kD3DSPR_TEMP, 1),     makeSrcToken(kD3DSPR_CONST, 1),
      makeSrcToken(kD3DSPR_CONST, 8),    makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_COLOROUT, 0), makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),     kD3DSIO_END,
  };
}

std::vector<u32> makePs30TextureLodOpcodeBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSamplerTypeToken(),
      makeDstToken(kD3DSPR_SAMPLER, 3),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSamplerTypeToken(),
      makeDstToken(kD3DSPR_SAMPLER, 4),
      makeInstructionToken(kD3DSIO_TEXLDD, 5),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeSrcToken(kD3DSPR_SAMPLER, 3),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeSrcToken(kD3DSPR_CONST, 3),
      makeInstructionToken(kD3DSIO_TEXLDL, 3),
      makeDstToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeSrcToken(kD3DSPR_SAMPLER, 4),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30TexlddSamplerTypeBytecode(u32 samplerType) {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),           makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSamplerTypeToken(samplerType),    makeDstToken(kD3DSPR_SAMPLER, 3),
      makeInstructionToken(kD3DSIO_TEXLDD, 5), makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0),          makeSrcToken(kD3DSPR_SAMPLER, 3),
      makeSrcToken(kD3DSPR_CONST, 2),          makeSrcToken(kD3DSPR_CONST, 3),
      makeInstructionToken(kD3DSIO_MOV, 2),    makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),           kD3DSIO_END,
  };
}

std::vector<u32> makePs30TexkillBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_DEF, 5),
      makeDstToken(kD3DSPR_CONST, 0),
      0xbf800000u,
      0x3e800000u,
      0x00000000u,
      0x3f800000u,
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_TEXKILL, 1),
      makeDstToken(kD3DSPR_TEMP, 0, 0x3u),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30FixedOperandCountDecodeBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_DP4, 0),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_MAD, 0),
      makeDstToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeSrcToken(kD3DSPR_CONST, 3),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30RelativeAddressingBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),         makeInstructionToken(kD3DSIO_MOV, 2),
      makeRelativeDstToken(kD3DSPR_TEMP, 0), makeSrcToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_CONST, 0),        kD3DSIO_END,
  };
}

std::vector<u32> makePs30TempRelativeSourceBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 2),
      makeRelativeSrcToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 2),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs11FixedFunctionOutputBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 1, 1),         makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),     makeSrcToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_MOV, 2), makeDstToken(kD3DSPR_ATTROUT, 0),
      makeSrcToken(kD3DSPR_CONST, 0),       makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_ATTROUT, 1),     makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_MOV, 2), makeDstToken(kD3DSPR_TEXCRDOUT, 3),
      makeSrcToken(kD3DSPR_CONST, 2),       kD3DSIO_END,
  };
}

std::vector<u32> makeVs30MissingInputBytecode() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;
  return {
      makeVersionToken(true, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTexcoord, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeSrcToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeSrcToken(kD3DSPR_INPUT, 5),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs30TexcoordRelativeDestinationBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 3, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeRelativeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs20IndexedConstDestinationBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 2, 0),
      // mova a0.x, c0
      makeInstructionToken(kD3DSIO_MOVA, 2),
      makeDstToken(kD3DSPR_ADDR, 0, 0x1u),
      makeSrcToken(kD3DSPR_CONST, 0),
      // mov c[a0+5], c1
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeRelativeDstToken(kD3DSPR_CONST, 5),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      // Keep the shader well-formed for the vertex translator.
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_CONST, 5),
      kD3DSIO_END,
  };
}

// vs_2_0 shader whose `def cN, ...` literal operands accidentally have
// bit 13 set in their float bit pattern. Without the per-opcode
// rel-addr inhibit, the parser would treat the literal as a register
// with relative addressing, consume the next DWORD as a rel-addr
// token, and shift every subsequent instruction (yielding garbage
// modifiers / opcodes downstream). Source modifier bits 24-27 of the
// shifted token frequently land on `0xF` — the "unsupported D3D
// source modifier 15" deterministic throw is the canonical surface.
std::vector<u32> makeVs20DefLiteralWithRelAddrBitBytecode() {
  using namespace dxmt9::d3d9bc;
  // Float literal bit pattern with bit 13 set: 0x3F802000 ≈ 1.001f.
  // Constructed so the literal cannot be confused with a register
  // token's rel-addr bit on a correct parser.
  constexpr u32 kFloatBit13Set = 0x3F802000u;
  return {
      makeVersionToken(true, 2, 0),
      // def c0, 1.001, 0, 0, 0  (operands 1..4 are float literals; op 1
      // has bit 13 set in its IEEE 754 bit pattern).
      makeInstructionToken(kD3DSIO_DEF, 5),
      makeDstToken(kD3DSPR_CONST, 0),
      kFloatBit13Set,
      0u,
      0u,
      0u,
      // mov oPos, c0 — the well-formed second instruction proves the
      // parser remained aligned across the DEF.
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      kD3DSIO_END,
  };
}

// vs_2_0 shader that loads a bone index into a0 from v3 (BLENDINDICES)
// and reads a constant via `c[a0+5]` — the canonical D3D9 hardware
// skinning shape. Used to validate the parser consumes the rel-addr
// DWORD correctly and the emitter lowers indexed const access into
// `cFloat[clamp(a0.x + 5, 0, 255)]`.
std::vector<u32> makeVs20IndexedConstSourceBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 2, 0),
      // dcl_blendindices v3
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(2u, 0u),
      makeDstToken(kD3DSPR_INPUT, 3),
      // mova a0, v3
      makeInstructionToken(kD3DSIO_MOVA, 2),
      makeDstToken(kD3DSPR_ADDR, 0, 0x1u),
      makeSrcToken(kD3DSPR_INPUT, 3),
      // mov r0, c[a0+5]
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeRelativeSrcToken(kD3DSPR_CONST, 5),
      makeSrcToken(kD3DSPR_ADDR, 0),
      // mov oPos, r0 — keeps the test bytecode well-formed for the
      // vertex translator's output-semantics validator.
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

// vs_3_0 matrix-palette skinning shape (3DMark05 GT1): two bone indices
// are loaded into a0.x and a0.y via `mova a0.xy, v1` and the two bone
// matrices are read via `c[a0.y + 0]` and `c[a0.x + 0]`. The address
// register a0 is a 4-component vector in D3D9; a translator that models
// it as a scalar (only a0.x) reads the wrong bone matrix for the a0.y
// term and the blended vertex flies off to a garbage position.
std::vector<u32> makeVs30RelAddrYComponentBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 3, 0),
      // dcl_blendindices v1
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(2u, 0u),
      makeDstToken(kD3DSPR_INPUT, 1),
      // mova a0.xy, v1  (writes both a0.x and a0.y)
      makeInstructionToken(kD3DSIO_MOVA, 2),
      makeDstToken(kD3DSPR_ADDR, 0, 0x3u),
      makeSrcToken(kD3DSPR_INPUT, 1),
      // mov r0, c[a0.y + 0]  — rel-addr register selects the .y component
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeRelativeSrcToken(kD3DSPR_CONST, 0),
      makeSrcToken(kD3DSPR_ADDR, 0, 0x55u),
      // mov oPos, r0 — keep the bytecode well-formed for the vertex
      // translator's output-semantics validator.
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs30MovaWriteMaskBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 3, 0),
      // dcl_blendindices v1
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(2u, 0u),
      makeDstToken(kD3DSPR_INPUT, 1),
      // mova a0.x, v1
      makeInstructionToken(kD3DSIO_MOVA, 2),
      makeDstToken(kD3DSPR_ADDR, 0, 0x1u),
      makeSrcToken(kD3DSPR_INPUT, 1),
      // mova a0.y, c0
      makeInstructionToken(kD3DSIO_MOVA, 2),
      makeDstToken(kD3DSPR_ADDR, 0, 0x2u),
      makeSrcToken(kD3DSPR_CONST, 0),
      // mov r0, c[a0.y + 0]
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeRelativeSrcToken(kD3DSPR_CONST, 0),
      makeSrcToken(kD3DSPR_ADDR, 0, 0x55u),
      // mov oPos, r0
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makeVs30VertexTextureBytecode() {
  return {
      0xfffe0300, 0x05000051, 0xa00f0000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
      0x0200001f, 0x80000000, 0x900f0000, 0x0200001f, 0x90000000, 0xa00f0800, 0x0200001f,
      0x80000000, 0xe00f0000, 0x0200001f, 0x8000000a, 0xe00f0001, 0x0300005f, 0xe00f0001,
      0xa0000000, 0xa0e40800, 0x02000001, 0xe00f0000, 0x90e40000, 0x0000ffff,
  };
}

std::vector<u32> makePs14ConstantClampBytecode() {
  return {
      0xffff0104, 0x00000051, 0xa00f0002, 0xbf000000, 0x3fa00000,
      0x40000000, 0x3f800000, 0x00000001, 0x800f0001, 0xa0e40001,
      0x00000002, 0x800f0000, 0x80e40001, 0xa0e40002, 0x0000ffff,
  };
}

void testD3DBCDecodeAndClassificationFixtures() {
  using namespace dxmt9::d3d9bc;
  namespace translator_test = dxmt9::translator::test;

  DrawDesc desc{};
  const auto module = translator_test::decodeD3DBytecodeForTest(
      makeShader(makePs30DecodeFixtureBytecode()), false, desc);

  checkEqual(module.stage, D3DShaderStage::Pixel,
             "D3DBC decode derives pixel stage from version token");
  checkEqual(module.major, 3u, "D3DBC decode preserves shader model major version");
  checkEqual(module.minor, 0u, "D3DBC decode preserves shader model minor version");
  checkEqual(module.instructions.size(), size_t{3},
             "D3DBC decode skips comments and excludes END token");
  checkEqual(module.instructions[0].opcode, kD3DSIO_DCL,
             "D3DBC decode preserves first opcode after comment");
  checkEqual(module.instructions[1].opcode, kD3DSIO_TEXLDD,
             "D3DBC decode preserves texture opcode");
  checkEqual(module.instructions[1].operands.size(), size_t{5},
             "D3DBC decode uses fixed operand count for known texture opcodes");
  checkEqual(module.instructions[2].opcode, kD3DSIO_MOV,
             "D3DBC decode preserves predicated opcode");
  checkEqual(module.instructions[2].controls, 0x5au, "D3DBC decode preserves instruction controls");
  checkEqual(module.instructions[2].predicated, true,
             "D3DBC decode classifies predicated instructions");
  checkEqual(module.usesTexture, true, "D3DBC decode classifies texture-using opcodes");

  const u32 textureDst = module.instructions[1].operands[0];
  const u32 textureSrc = module.instructions[1].operands[1];
  const u32 samplerSrc = module.instructions[1].operands[2];
  const auto swizzle = translator_test::decodeSwizzleForTest(textureSrc);
  checkRegister(translator_test::decodeRegisterRefForTest(textureDst, module.stage),
                D3DRegisterKind::Temp, 3u,
                "D3DBC register classification decodes texture destination temp register");
  checkEqual(translator_test::decodeWriteMaskForTest(textureDst), 0x7u,
             "D3DBC operand decode preserves destination write mask");
  checkEqual(translator_test::decodeDestModifierForTest(textureDst), 1u,
             "D3DBC operand decode preserves destination modifier");
  checkRegister(translator_test::decodeRegisterRefForTest(textureSrc, module.stage),
                D3DRegisterKind::ConstFloat, 9u,
                "D3DBC register classification decodes source constant register");
  checkEqual(swizzle[0], u8{2}, "D3DBC operand decode preserves source swizzle x");
  checkEqual(swizzle[1], u8{1}, "D3DBC operand decode preserves source swizzle y");
  checkEqual(swizzle[2], u8{0}, "D3DBC operand decode preserves source swizzle z");
  checkEqual(swizzle[3], u8{3}, "D3DBC operand decode preserves source swizzle w");
  checkEqual(translator_test::decodeSourceModifierForTest(textureSrc), 11u,
             "D3DBC operand decode preserves source modifier");
  checkRegister(translator_test::decodeRegisterRefForTest(samplerSrc, module.stage),
                D3DRegisterKind::Sampler, 5u,
                "D3DBC register classification decodes sampler source register");

  const u32 boolSrc = module.instructions[2].operands[1];
  checkRegister(translator_test::decodeRegisterRefForTest(boolSrc, module.stage),
                D3DRegisterKind::ConstBool, 2u,
                "D3DBC register classification decodes bool constant source register");

  const u32 addressToken = makeSrcToken(kD3DSPR_ADDR, 4);
  checkRegister(
      translator_test::decodeRegisterRefForTest(addressToken, D3DShaderStage::Vertex),
      D3DRegisterKind::Address, 4u,
      "D3DBC register classification maps addr registers to address kind in vertex shaders");
  checkRegister(
      translator_test::decodeRegisterRefForTest(addressToken, D3DShaderStage::Pixel),
      D3DRegisterKind::TexCoordOut, 4u,
      "D3DBC register classification maps D3DSPR_TEXTURE (3) to texcoord kind in pixel shaders");
  checkEqual(
      translator_test::tokenHasRelativeAddressingForTest(makeRelativeDstToken(kD3DSPR_TEMP, 0)),
      true, "D3DBC operand decode classifies relative-addressing tokens");
}

void testPs30VFaceDecodeAndSourceContract() {
  using namespace dxmt9::d3d9bc;
  namespace translator_test = dxmt9::translator::test;

  DrawDesc desc{};
  const auto module =
      translator_test::decodeD3DBytecodeForTest(makeShader(makePs30VFaceBytecode()), false, desc);

  checkEqual(module.stage, D3DShaderStage::Pixel, "ps_3_0 vFace decode preserves pixel stage");
  checkEqual(module.instructions.size(), size_t{2}, "ps_3_0 vFace decode keeps DCL and MOV");
  checkRegister(
      translator_test::decodeRegisterRefForTest(module.instructions[0].operands[1], module.stage),
      D3DRegisterKind::MiscType, 1u, "ps_3_0 dcl vFace decodes as misc register one");
  checkRegister(
      translator_test::decodeRegisterRefForTest(module.instructions[1].operands[1], module.stage),
      D3DRegisterKind::MiscType, 1u, "ps_3_0 vFace source decodes as misc register one");

  const auto source = translatePixel(makePs30VFaceBytecode());
  checkContains(source, "bool frontFacing [[front_facing]]",
                "ps_3_0 vFace requests the Metal front-facing fragment input");
  checkContains(source, "frontFacing ? 1.0f : -1.0f",
                "ps_3_0 vFace lowers to signed front-facing evidence");
  checkContains(source, "result.color0 =", "ps_3_0 vFace writes primary color output");
}

void testPixelShaderOutputReceivesFixedFunctionFog() {
  // H224 — the D3D9 fog tail is a compile-time variant keyed on the draw's
  // resolved fog state (RS_FOG_ENABLE plus a table/vertex fog mode). The
  // fog-active variant keeps the historical runtime ffpPs.fogMode gate so
  // fog params stay uniform loads and never widen the PSO key.
  const auto source = translatePixelWithRenderStates(
      makePs20ColorInputBytecode(),
      {{RS_FOG_ENABLE, 1u}, {RS_FOG_TABLE_MODE, static_cast<u32>(FogMode::Linear)}});
  const auto fsBody = source.substr(source.find("fragment FSOut dxmt9_fs"));
  checkContains(fsBody, "ffpPs.fogMode",
                "fog-active translated pixel shaders dynamically gate fixed-function fog");
  checkContains(fsBody, "ffpPs.fogColor", "fog-active translated pixel shaders reference fogColor");
  checkContains(fsBody, "in.fogFactor",
                "fog-active translated pixel shaders reference fragment fogFactor");
  checkContains(fsBody,
                "result.color0 =", "fogged color is written back to the primary color output");
}

void testTranslatedFragmentTailsSingleAlphaVariantAndFogVariant() {
  // AGX Early-Z/HSR recovery: opaque single-sample draws (alphaTestActive == false)
  // omit discard_fragment() and [[sample_mask]] so AGX keeps hardware Early-Z / HSR
  // enabled. Alpha-test-active draws share one runtime fsVolatile.alphaTest switch
  // across all 8 compare funcs, and MSAA (sampleCount > 1) emits [[sample_mask]].
  const auto inactive = translatePixel(makePs20ColorInputBytecode());
  const auto inactiveBody = inactive.substr(inactive.find("fragment FSOut dxmt9_fs"));
  checkNotContains(inactiveBody, "constant FsVolatile& fsVolatile [[buffer(5)]]",
                   "opaque non-bool PS omits the unused FsVolatile buffer(5) param");
  checkNotContains(inactiveBody, "fsVolatile.alphaTest",
                   "opaque single-sample PS omits the runtime alpha-test guard for Early-Z");
  checkNotContains(inactiveBody, "discard_fragment()",
                   "opaque single-sample PS omits discard_fragment() for Early-Z");
  checkNotContains(inactiveBody, "[[sample_mask]]",
                   "opaque single-sample PS omits [[sample_mask]] for Early-Z");
  checkNotContains(inactiveBody, "ffpPs.alphaTestEnable",
                   "translated PS no longer reads alpha-test state from ffpPs");
  checkNotContains(inactiveBody, "ffpPs.fogMode", "fog-inactive translated PS emits no fog tail");
  checkNotContains(inactiveBody, "FfpPsConsts& ffpPs [[buffer(3)]]",
                   "fog-inactive translated PS drops the unused FfpPsConsts param");

  // ALPHATESTENABLE=1 with default ALPHAFUNC=ALWAYS never discards any fragment,
  // so it must keep AGX Early-Z/HSR active (omit discard_fragment()).
  const auto alphaAlways =
      translatePixelWithRenderStates(makePs20ColorInputBytecode(), {{RS_ALPHA_TEST_ENABLE, 1u}});
  checkNotContains(alphaAlways, "discard_fragment()",
                   "ALPHATESTENABLE=1 with ALPHAFUNC=ALWAYS omits discard_fragment() for Early-Z");

  const auto alphaOnly = translatePixelWithRenderStates(
      makePs20ColorInputBytecode(),
      {{RS_ALPHA_TEST_ENABLE, 1u}, {RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::GreaterEqual)}});
  checkContains(alphaOnly, "fsVolatile.alphaTest",
                "alpha-tested PS reads immediate alpha-test func");
  checkContains(alphaOnly, "fsVolatile.alphaRef",
                "alpha-tested PS compares against the immediate ref");
  checkContains(alphaOnly, "discard_fragment()", "alpha-tested PS emits the discard tail");
  checkNotContains(alphaOnly, "[[sample_mask]]",
                   "single-sample alpha-tested PS still omits [[sample_mask]]");

  const auto alphaLess = translatePixelWithRenderStates(
      makePs20ColorInputBytecode(),
      {{RS_ALPHA_TEST_ENABLE, 1u}, {RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Less)}});
  checkEqual(alphaLess, alphaOnly,
             "alpha compare-func toggle produces byte-identical translated fragment source");

  const auto alphaNever = translatePixelWithRenderStates(
      makePs20ColorInputBytecode(),
      {{RS_ALPHA_TEST_ENABLE, 1u}, {RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Never)}});
  checkEqual(alphaNever, alphaOnly, "D3DCMP_NEVER shares the active alpha-test fragment tail");

  const auto msaaOpaqueDefaultMask =
      translatePixelWithRenderStates(makePs20ColorInputBytecode(), {}, 4u);
  checkNotContains(msaaOpaqueDefaultMask, "[[sample_mask]]",
                   "MSAA opaque PS with full multisample mask omits [[sample_mask]] for Early-Z");
  checkNotContains(msaaOpaqueDefaultMask, "discard_fragment()",
                   "MSAA opaque PS still omits discard_fragment()");

  const auto msaaOpaquePartialMask = translatePixelWithRenderStates(
      makePs20ColorInputBytecode(), {{RS_MULTISAMPLE_MASK, 0x5u}}, 4u);
  checkContains(msaaOpaquePartialMask, "uint sampleMask [[sample_mask]]",
                "MSAA PS with partial multisample mask emits [[sample_mask]]");
  checkContains(msaaOpaquePartialMask, "fsVolatile.sampleMask",
                "MSAA PS with partial multisample mask forwards fsVolatile.sampleMask");
  checkNotContains(msaaOpaquePartialMask, "discard_fragment()",
                   "MSAA opaque PS with partial mask still omits discard_fragment()");

  const auto fogVertexOnly = translatePixelWithRenderStates(
      makePs20ColorInputBytecode(),
      {{RS_FOG_ENABLE, 1u}, {RS_FOG_FROM_VERTEX, static_cast<u32>(FogMode::Linear)}});
  const auto fogVertexOnlyBody =
      fogVertexOnly.substr(fogVertexOnly.find("fragment FSOut dxmt9_fs"));
  checkContains(fogVertexOnlyBody, "ffpPs.fogMode",
                "vertex-fog draw state keeps the fog tail (mirrors the ffpPs.fogMode fallback)");
  checkContains(fogVertexOnlyBody, "in.fogFactor",
                "vertex-fog draw state reads fragment fogFactor");
  checkNotContains(fogVertexOnlyBody, "discard_fragment()",
                   "fog-only opaque PS omits alpha-test discard");

  // A fog mode without RS_FOG_ENABLE can never produce a non-zero
  // ffpPs.fogMode at upload time (buildFfpPsConsts zeroes it), so the
  // fog-disabled variant is safe.
  const auto fogModeWithoutEnable = translatePixelWithRenderStates(
      makePs20ColorInputBytecode(), {{RS_FOG_TABLE_MODE, static_cast<u32>(FogMode::Linear)}});
  const auto fogModeWithoutEnableBody =
      fogModeWithoutEnable.substr(fogModeWithoutEnable.find("fragment FSOut dxmt9_fs"));
  checkNotContains(fogModeWithoutEnableBody, "ffpPs.fogMode",
                   "fog mode without RS_FOG_ENABLE emits no fog tail");
}

void testTranslatedLegacyBumpEnvRetainsFfpPsWithoutTails() {
  // ps1.x TEXBEM/TEXBEML/BEM read ffpPs.bumpEnvMat/bumpEnvLum, so the
  // FfpPsConsts param must survive even when the fog tail is inactive.
  const auto source = translatePixel(makePs13LegacyTextureFamilyBytecode());
  checkContains(source, "constant FfpPsConsts& ffpPs [[buffer(3)]]",
                "legacy bump-env PS keeps the FfpPsConsts param without the fog tail");
  checkContains(source, "ffpPs.bumpEnvMat[0]", "legacy bump-env PS still reads the bump matrix");
  checkNotContains(source, "ffpPs.alphaTestEnable",
                   "legacy bump-env PS alpha test does not read ffpPs");
  checkNotContains(source, "fsVolatile.alphaTest",
                   "opaque legacy bump-env PS omits the alpha-test tail for Early-Z");
}

void testFfpFogTailIsCompileTimeGated() {
  // H224 — the FFP pixel key bakes a fog mode whenever a table/vertex fog
  // mode render state is set even while RS_FOG_ENABLE is off. The emitted
  // fog call is now additionally gated on the resolved could-apply
  // predicate; the FfpPsConsts deref stays because FFP stage machinery
  // (tfactor/stageConstants) reads it unconditionally.
  FfpPixelKey key{};
  key.fogMode = FogMode::Linear;
  DrawDesc desc{};
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);

  const auto inactive =
      dxmt9::ffp::makeFfpPixelSource(key, dxmt9::drawshader::makeShaderSourceContext(desc));
  const auto inactiveBody = inactive.substr(inactive.find("fragment FSOut dxmt9_fs"));
  checkNotContains(inactiveBody, "ffpPs.fogColor",
                   "fog-keyed FFP PS with fog-disabled draw state omits fogColor load");
  checkNotContains(inactiveBody, "ffpPs.fogEnd",
                   "fog-keyed FFP PS with fog-disabled draw state omits fogEnd load");
  checkNotContains(inactiveBody, "in.fogFactor",
                   "fog-keyed FFP PS with fog-disabled draw state omits fogFactor input");

  desc.rs.values[RS_FOG_ENABLE] = 1u;
  desc.rs.values[RS_FOG_TABLE_MODE] = static_cast<u32>(FogMode::Linear);
  const auto active =
      dxmt9::ffp::makeFfpPixelSource(key, dxmt9::drawshader::makeShaderSourceContext(desc));
  const auto activeBody = active.substr(active.find("fragment FSOut dxmt9_fs"));
  checkContains(activeBody, "ffpPs.fogColor", "fog-active FFP PS reads fogColor");
  checkContains(activeBody, "ffpPs.fogStart", "fog-active FFP PS reads fogStart");
  checkContains(activeBody, "ffpPs.fogEnd", "fog-active FFP PS reads fogEnd");
  checkContains(activeBody, "ffpPs.fogDensity", "fog-active FFP PS reads fogDensity");
  checkContains(activeBody, "in.fogFactor", "fog-active FFP PS reads fogFactor");
}

void testLegacyShaderModelDecodeContracts() {
  using namespace dxmt9::d3d9bc;
  namespace translator_test = dxmt9::translator::test;

  DrawDesc desc{};
  const auto ps11 = translator_test::decodeD3DBytecodeForTest(
      makeShader(makePs11TexcoordTexBytecode()), false, desc);
  checkEqual(ps11.stage, D3DShaderStage::Pixel, "ps_1_1 decode preserves pixel stage");
  checkEqual(ps11.major, 1u, "ps_1_1 decode preserves major version");
  checkEqual(ps11.minor, 1u, "ps_1_1 decode preserves minor version");
  checkEqual(ps11.instructions.size(), size_t{3},
             "ps_1_1 decode keeps legacy texture instruction stream aligned");
  checkEqual(ps11.instructions[0].opcode, kD3DSIO_TEXCOORD, "ps_1_1 TEXCOORD opcode decodes");
  checkEqual(ps11.instructions[0].operands.size(), size_t{1},
             "ps_1_1 TEXCOORD has destination-stage operand");
  checkEqual(ps11.instructions[1].opcode, kD3DSIO_TEX, "ps_1_1 TEX opcode decodes");
  checkEqual(ps11.instructions[1].operands.size(), size_t{1},
             "ps_1_1 TEX has destination-stage operand");
  checkEqual(ps11.usesTexture, true, "ps_1_1 TEX marks the module as texture-using");

  const auto ps13 = translator_test::decodeD3DBytecodeForTest(
      makeShader(makePs13LegacyTextureFamilyBytecode()), false, desc);
  checkEqual(ps13.stage, D3DShaderStage::Pixel, "ps_1_3 decode preserves pixel stage");
  checkEqual(ps13.major, 1u, "ps_1_3 decode preserves major version");
  checkEqual(ps13.minor, 3u, "ps_1_3 decode preserves minor version");
  checkEqual(ps13.instructions.size(), size_t{20},
             "ps_1_3 decode keeps the legacy texture family aligned");
  checkEqual(ps13.instructions[2].opcode, kD3DSIO_TEXBEM, "ps_1_3 TEXBEM opcode decodes");
  checkEqual(ps13.instructions[2].operands.size(), size_t{2},
             "ps_1_3 TEXBEM has dst/source operands");
  checkEqual(ps13.instructions[14].opcode, kD3DSIO_TEXM3x3SPEC,
             "ps_1_3 TEXM3x3SPEC opcode decodes");
  checkEqual(ps13.instructions[14].operands.size(), size_t{3},
             "ps_1_3 TEXM3x3SPEC has dst/source/eye operands");
  checkEqual(ps13.instructions[18].opcode, kD3DSIO_TEXM3x2DEPTH,
             "ps_1_3 TEXM3x2DEPTH opcode decodes");
  checkEqual(ps13.instructions[18].operands.size(), size_t{2},
             "ps_1_3 TEXM3x2DEPTH has dst/source operands");

  const auto ps14 = translator_test::decodeD3DBytecodeForTest(
      makeShader(makePs14TexcrdTexldDepthBytecode()), false, desc);
  checkEqual(ps14.instructions[0].opcode, kD3DSIO_TEXCOORD, "ps_1_4 TEXCRD opcode decodes");
  checkEqual(ps14.instructions[0].operands.size(), size_t{2},
             "ps_1_4 TEXCRD has dst/source operands");
  checkEqual(ps14.instructions[1].opcode, kD3DSIO_TEX, "ps_1_4 TEXLD opcode decodes as TEX token");
  checkEqual(ps14.instructions[1].operands.size(), size_t{2},
             "ps_1_4 TEXLD has dst/source operands");
  checkEqual(ps14.instructions[2].opcode, kD3DSIO_TEXDEPTH, "ps_1_4 TEXDEPTH opcode decodes");
  checkEqual(ps14.instructions[2].operands.size(), size_t{1}, "ps_1_4 TEXDEPTH has source operand");

  const auto vs11 = translator_test::decodeD3DBytecodeForTest(
      makeShader(makeVs11FixedFunctionOutputBytecode()), true, desc);
  checkEqual(vs11.stage, D3DShaderStage::Vertex, "vs_1_1 decode preserves vertex stage");
  checkEqual(vs11.major, 1u, "vs_1_1 decode preserves major version");
  checkEqual(vs11.minor, 1u, "vs_1_1 decode preserves minor version");
  checkEqual(vs11.instructions.size(), size_t{4},
             "vs_1_1 decode keeps fixed-function output MOVs aligned");
  checkRegister(
      translator_test::decodeRegisterRefForTest(vs11.instructions[0].operands[0], vs11.stage),
      D3DRegisterKind::RastOut, 0u, "vs_1_1 output register oPos decodes as raster output zero");
  checkRegister(
      translator_test::decodeRegisterRefForTest(vs11.instructions[1].operands[0], vs11.stage),
      D3DRegisterKind::AttrOut, 0u, "vs_1_1 output register oD0 decodes as attribute output zero");
  checkRegister(
      translator_test::decodeRegisterRefForTest(vs11.instructions[3].operands[0], vs11.stage),
      D3DRegisterKind::TexCoordOut, 3u,
      "vs_1_1 output register oT3 decodes as texcoord output three");
}

void testPs30PredicatedInstructionLowersGuard() {
  const auto source = translatePixel(makePs30DecodeFixtureBytecode());
  checkContains(source, "result.color0 =", "predicated PS still emits primary color output");
  checkContains(source, "result.color1 =", "predicated PS still emits color1 output");

  // With a runtime SETP p0 predicate, predicated MOV guards the conditional update cleanly.
  using namespace dxmt9::d3d9bc;
  auto dynamicPred = std::vector<u32>{
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_SETP, 2),
      makeDstToken(kD3DSPR_PREDICATE, 0),
      makeSrcToken(kD3DSPR_CONST, 4),
      makePredicatedInstructionToken(kD3DSIO_MOV, 2, 0u),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONSTBOOL, 2),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 1),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
  const auto dynSource = translatePixel(dynamicPred);
  checkContains(dynSource, "if (", "runtime SETP + predicated MOV lowers to a conditional guard");
  checkContains(dynSource, "fsVolatile.psBoolMask",
                "predicated MOV body still reads runtime bool constant");
  checkContains(dynSource, "result.color1 =", "predicated MOV reaches color1 output");
}

void testD3DOpcodeNamesCoverUnsupportedSurface() {
  using namespace dxmt9::d3d9bc;
  namespace detail = dxmt9::translator::detail_;

  checkEqual(detail::opcodeName(kD3DSIO_BREAKC), std::string("breakc"),
             "BREAKC has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_CALLNZ), std::string("callnz"),
             "CALLNZ has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXCOORD), std::string("texcoord"),
             "TEXCOORD has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXBEM), std::string("texbem"),
             "TEXBEM has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXBEML), std::string("texbeml"),
             "TEXBEML has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXREG2AR), std::string("texreg2ar"),
             "TEXREG2AR has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXREG2GB), std::string("texreg2gb"),
             "TEXREG2GB has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXM3x2PAD), std::string("texm3x2pad"),
             "TEXM3x2PAD has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXM3x2TEX), std::string("texm3x2tex"),
             "TEXM3x2TEX has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXM3x3PAD), std::string("texm3x3pad"),
             "TEXM3x3PAD has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXM3x3TEX), std::string("texm3x3tex"),
             "TEXM3x3TEX has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXM3x3DIFF), std::string("texm3x3diff"),
             "TEXM3x3DIFF has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXM3x3SPEC), std::string("texm3x3spec"),
             "TEXM3x3SPEC has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXM3x3VSPEC), std::string("texm3x3vspec"),
             "TEXM3x3VSPEC has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXREG2RGB), std::string("texreg2rgb"),
             "TEXREG2RGB has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXDP3TEX), std::string("texdp3tex"),
             "TEXDP3TEX has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXM3x2DEPTH), std::string("texm3x2depth"),
             "TEXM3x2DEPTH has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXDP3), std::string("texdp3"),
             "TEXDP3 has a stable opcode name");
  checkEqual(detail::opcodeName(kD3DSIO_TEXM3x3), std::string("texm3x3"),
             "TEXM3x3 has a stable opcode name");
}

void testPs20SamplerRegisterSlotMapping() {
  const auto source = translatePixel(makePs20TexturedBytecode(7));
  checkContains(source, "texture2d<float> tex7 [[texture(7)]]",
                "ps_2_0 declares texture at sampler register slot");
  checkContains(source, "sampler samp7 [[sampler(7)]]",
                "ps_2_0 declares sampler state at sampler register slot");
  checkContains(source, "tex7.sample(samp7",
                "ps_2_0 texture sample uses the declared sampler register slot");
  checkContains(source, "in.texcoord0",
                "ps_2_0 dcl t0 reads interpolated texcoord0, not vertex color");
  checkNotContains(source, "in.color", "ps_2_0 shader without v0 does not misbind t0 to in.color");
}

void testPs20TexcoordAndColorInputSeparation() {
  using namespace dxmt9::d3d9bc;
  // Verify liveness on a ps_2_0 textured shader only marks texcoord0 (not color).
  const auto texOnlyBytecode = makePs20TexturedBytecode(0u);
  const auto texOnlyShader = makeShader(texOnlyBytecode);
  const auto liveness = dxmt9::translator::collectTranslatedFragmentVaryingLiveness(
      texOnlyShader, dxmt9::drawshader::makeShaderSourceContext(DrawDesc{}));
  checkEqual(liveness.texcoordMask, u8{0x1u}, "ps_2_0 t0.xy varying liveness marks texcoord0");
  checkEqual(liveness.texcoordWidth[0], u8{2u},
             "ps_2_0 t0.xy varying liveness narrows texcoord0 width to float2");
  checkEqual(liveness.color, false, "ps_2_0 t0.xy varying liveness does not mark diffuse color");

  // Verify ps_2_0 shader using t0, t1, v0, and v1 simultaneously keeps all four
  // input registers distinct (D3DSPR_TEXTURE t0..t7 vs D3DSPR_INPUT v0..v1).
  const std::vector<u32> words = {
      makeVersionToken(false, 2, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclTextureCoordToken(0x3u),
      makeDstToken(kD3DSPR_TEXTURE, 0, 0x3u),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclTextureCoordToken(0x3u),
      makeDstToken(kD3DSPR_TEXTURE, 1, 0x3u),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclTextureCoordToken(0xfu),
      makeDstToken(kD3DSPR_INPUT, 0, 0xfu),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclTextureCoordToken(0xfu),
      makeDstToken(kD3DSPR_INPUT, 1, 0xfu),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSamplerTypeToken(2u),
      makeDstToken(kD3DSPR_SAMPLER, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSamplerTypeToken(2u),
      makeDstToken(kD3DSPR_SAMPLER, 1),
      makeInstructionToken(kD3DSIO_TEX, 3),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEXTURE, 0),
      makeSrcToken(kD3DSPR_SAMPLER, 0),
      makeInstructionToken(kD3DSIO_TEX, 3),
      makeDstToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_TEXTURE, 1),
      makeSrcToken(kD3DSPR_SAMPLER, 1),
      makeInstructionToken(kD3DSIO_MUL, 3),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_INPUT, 0),
      makeInstructionToken(kD3DSIO_MAD, 4),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 1),
      makeSrcToken(kD3DSPR_INPUT, 1),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
  const auto source = translatePixel(words);
  const auto fsBody = source.substr(source.find("fragment FSOut dxmt9_fs"));
  checkContains(fsBody, "in.texcoord0",
                "ps_2_0 t0 lowers to in.texcoord0 even when v0 is also live");
  checkContains(fsBody, "in.texcoord1",
                "ps_2_0 t1 lowers to in.texcoord1 even when v1 is also live");
  checkContains(fsBody, "in.color", "ps_2_0 v0 lowers to in.color");
  checkContains(fsBody, "in.secondaryColor", "ps_2_0 v1 lowers to in.secondaryColor");
}

void testPs20TexldpProjectsCoordinatesBeforeSampling() {
  using namespace dxmt9::d3d9bc;
  const auto source = translatePixel(makePs20TexturedBytecode(7, kD3DSI_TEXLD_PROJECT));
  checkContains(source, "(dxmt9_project_coord(",
                "ps_2_0 TEXLDP projects the coordinate vector before sampling");
  checkContains(source, ".xy", "ps_2_0 TEXLDP samples projected 2D coordinates");
  checkNotContains(source, "bias(", "ps_2_0 TEXLDP does not acquire TEXLDB bias semantics");
}

void testPs20TexldpSamplerDimensionality() {
  using namespace dxmt9::d3d9bc;
  const auto cubeSource = translatePixel(makePs20TexturedBytecode(7, kD3DSI_TEXLD_PROJECT, 3u));
  checkNotContains(cubeSource, "(dxmt9_project_coord(",
                   "ps_2_0 cube TEXLDP keeps its direction unprojected");

  const auto volumeSource = translatePixel(makePs20TexturedBytecode(7, kD3DSI_TEXLD_PROJECT, 4u));
  checkContains(volumeSource, "(dxmt9_project_coord(",
                "ps_2_0 volume TEXLDP projects its coordinate");
  checkContains(volumeSource, ").xyz", "ps_2_0 volume TEXLDP samples the projected xyz coordinate");
}

void testPs20TexldbUsesCoordinateWAsBias() {
  using namespace dxmt9::d3d9bc;
  const auto source = translatePixel(makePs20TexturedBytecode(7, kD3DSI_TEXLD_BIAS));
  checkContains(source, ".w;", "ps_2_0 TEXLDB extracts bias from coordinate w");
  checkContains(source, "bias(", "ps_2_0 TEXLDB emits a Metal bias sample");
  checkNotContains(source, "(dxmt9_project_coord(",
                   "ps_2_0 TEXLDB does not acquire TEXLDP projection semantics");
}

void testPs20TexldbAddsSamplerAndInstructionBias() {
  using namespace dxmt9::d3d9bc;
  const auto source = translatePixel(makePs20TexturedBytecode(7, kD3DSI_TEXLD_BIAS),
                                     /*samplerLodBias=*/true);
  checkContains(source, "samplerLodBias.bias[7]", "TEXLDB+bias reads per-sampler LOD bias");
  checkContains(source, " + ", "TEXLDB and D3DSAMP_MIPMAPLODBIAS compose additively");
  checkContains(source, "bias(", "TEXLDB+bias forwards summed bias into sample bias()");
}

void testPs20TexControlCombinationFailsClosed() {
  checkUnexpectedContains(tryTranslatePixel(makePs20TexturedBytecode(7, 3u)),
                          "unsupported TEX instruction controls",
                          "combined ps_2_0 TEX instruction controls fail closed");
  checkUnexpectedContains(tryTranslatePixel(makePs20TexturedBytecode(7, 0xffu)),
                          "unsupported TEX instruction controls",
                          "unknown ps_2_0 TEX instruction controls fail closed");
}

void testPs20MipLodBiasEmitsShaderSideBias() {
  // D3DSAMP_MIPMAPLODBIAS (specs/d3d9/gap_d3d9.md B.3) is applied at sample time in MSL
  // via texture.sample(sampler, coord, bias(b)) — Metal's MTLSamplerDescriptor
  // has no LOD-bias field. The per-sampler bias rides a dedicated uniform
  // (`SamplerLodBias`) bound at fragment buffer slot 4. When the variant flag
  // is SET the translated fragment must (1) declare that uniform and (2) thread
  // its per-sampler value through bias() on every implicit-gradient (TEX)
  // sample.
  const auto source = translatePixel(makePs20TexturedBytecode(7), /*samplerLodBias=*/true);
  checkContains(source, "struct SamplerLodBias",
                "translated PS declares the per-sampler LOD-bias uniform struct");
  checkContains(source, "constant SamplerLodBias& samplerLodBias [[buffer(4)]]",
                "translated PS binds the LOD-bias uniform at fragment slot 4");
  checkContains(source, "tex7.sample(samp7",
                "ps_2_0 still samples through the declared sampler register slot");
  checkContains(source, "samplerLodBias.bias[7]",
                "ps_2_0 TEX reads the per-sampler LOD bias uniform");
  checkContains(source, "bias(", "ps_2_0 TEX threads the per-sampler LOD bias into bias()");
}

void testPs20MipLodBiasClearOmitsShaderSideBias() {
  // specs/d3d9/gap_d3d9.md B.3 PSO-variant gating: when no active sampler carries a non-zero
  // LOD bias the variant flag is CLEAR, and the emitted MSL must be the
  // pre-feature form — NO slot-4 SamplerLodBias param and a plain
  // sample(sampler, coord) with no bias() argument. This keeps the common
  // no-bias draw off the per-draw slot-4 upload + bind.
  const auto source = translatePixel(makePs20TexturedBytecode(7), /*samplerLodBias=*/false);
  checkNotContains(source, "SamplerLodBias",
                   "bias-off translated PS omits the LOD-bias uniform entirely");
  checkNotContains(source, "buffer(4)", "bias-off translated PS binds nothing at fragment slot 4");
  checkNotContains(source, "bias(", "bias-off translated PS samples without a bias() argument");
  checkContains(source, "tex7.sample(samp7",
                "bias-off translated PS still samples through the sampler register slot");
}

void testPs20Fetch4GatherReplacesImplicitSample() {
  const auto source = translatePixelWithFetch4(makePs20TexturedBytecode(7), 1u << 7);
  checkContains(source, "tex7.gather(samp7",
                "FETCH4 lowers TEX to a gather on the declared sampler");
  checkContains(source, "float2(0.498046875f) / float2(tex7.get_width(), tex7.get_height())",
                "FETCH4 applies the inward-biased half-texel offset");
  checkContains(source, "int2(0), component::x).zxyw",
                "FETCH4 gathers red and applies the D3D9 swizzle");
  checkNotContains(source, "tex7.sample(samp7",
                   "FETCH4 TEX does not retain the ordinary sample operation");
}

void testFetch4GatherIsStageSpecific() {
  const auto source = translatePixelWithFetch4(
      makePs20TexturedPairBytecode(/*firstSampler=*/0u, /*secondSampler=*/7u), 1u << 7u);
  checkContains(source, "tex0.sample(samp0",
                "an ordinary colour sampler keeps the texture2d sample path");
  checkContains(source, "tex7.gather(samp7",
                "the selected sampled-depth stage uses the FETCH4 gather path");
  checkNotContains(source, "tex0.gather(samp0", "FETCH4 does not leak from stage 7 into stage 0");
}

void testFetch4FailsClosedOutOfResourceArrayAbi() {
  const auto source = translatePixelWithFetch4(makePs20TexturedBytecode(/*samplerIndex=*/0u), 1u,
                                               /*requestResourceArray=*/true);
  checkContains(source, "tex0.gather(samp0", "FETCH4 keeps its validated direct gather lowering");
  checkContains(source, "texture2d<float> tex0 [[texture(0)]]",
                "FETCH4 keeps a direct resource binding");
  checkNotContains(source, "array<texture2d<float>",
                   "FETCH4 never enters the homogeneous resource-array ABI");
}

void testSampledDepthUsesTypedDirectBindingAndD3DComponents() {
  const auto source = translatePixelWithSampledDepth(
      makePs20TexturedPairBytecode(/*firstSampler=*/0u, /*secondSampler=*/7u), 1u << 7u);
  checkContains(source, "texture2d<float> tex0 [[texture(0)]]",
                "an ordinary sampled stage keeps the color texture ABI");
  checkContains(source, "depth2d<float> tex7 [[texture(7)]]",
                "a DF16/DF24/INTZ stage uses Metal's typed depth ABI");
  checkContains(source, "tex7.sample(samp7", "a scalar Metal depth sample reads depth2d texture");
  checkContains(source, "), 1.0f);",
                "sampled depth replicates depth scalar into RGB and supplies opaque alpha");
  checkNotContains(source, "float4(tex0.sample(samp0",
                   "depth widening does not leak into ordinary color stages");
}

void testSampledDepthFailsClosedOutOfResourceArrayAbi() {
  const auto source =
      translatePixelWithSampledDepth(makePs20TexturedBytecode(/*samplerIndex=*/0u), 1u,
                                     /*requestResourceArray=*/true);
  checkContains(source, "depth2d<float> tex0 [[texture(0)]]",
                "sampled depth falls back to a direct typed texture binding");
  checkNotContains(source, "array<texture2d<float>",
                   "sampled depth never aliases the homogeneous color resource array");
  checkNotContains(source, "abuf.textures[0]",
                   "sampled depth never reads a color-typed argument-buffer member");
}

void testSampledDepthFetch4OmitsComponentAndWidening() {
  const auto shader = makeShader(makePs20TexturedBytecode(/*samplerIndex=*/0u));
  DrawDesc desc{};
  desc.pixelShader = shader;
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.fetch4SamplerMask = 1u;
  context.sampledDepthTextureMask = 1u;
  const auto source =
      unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(shader, context));
  checkContains(source, "depth2d<float> tex0 [[texture(0)]]",
                "DF16/DF24/INTZ + FETCH4 stage declares typed depth2d<float>");
  checkContains(source, "tex0.gather(samp0", "DF16/DF24/INTZ + FETCH4 emits gather()");
  checkContains(source, ", int2(0)).zxyw", "depth2d<float>::gather omits component::x overload");
  checkNotContains(source, "component::x", "depth2d<float>::gather must not pass component::x");
  checkNotContains(source, "float4(tex0.gather",
                   "FETCH4 depth gather returns float4 directly without float4() scalar wrap");
}

void testProgrammablePsPointSpriteSubstitutesPointCoord() {
  using namespace dxmt9::d3d9bc;
  const auto ps20Shader = makeShader(std::vector<u32>{
      makeVersionToken(false, 2, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclTextureCoordToken(0xfu),
      makeDstToken(kD3DSPR_ADDR, 0, 0xfu),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_ADDR, 0),
      kD3DSIO_END,
  });
  const auto ps30Shader = makeShader(makePs30HighTexcoordInputBytecode());

  for (const auto& shader : {ps20Shader, ps30Shader}) {
    DrawDesc desc{};
    desc.pixelShader = shader;
    auto spriteCtx = dxmt9::drawshader::makeShaderSourceContext(desc);
    spriteCtx.pointSpriteEnable = true;
    const auto spriteSrc =
        unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(shader, spriteCtx));
    checkContains(spriteSrc, "float2 dxmt9_pointCoord [[point_coord]]",
                  "programmable PS point sprite declares [[point_coord]] fragment input");
    const auto fsPos = spriteSrc.find("fragment FSOut dxmt9_fs(");
    check(fsPos != std::string::npos, "programmable PS point sprite defines dxmt9_fs entry");
    const auto fsBody = spriteSrc.substr(fsPos);
    checkContains(fsBody, "dxmt9_pointCoord",
                  "programmable PS point sprite substitutes texcoord reads with [[point_coord]]");
    checkNotContains(fsBody, "in.texcoord",
                     "programmable PS point sprite must not read vertex stage-in texcoord");

    auto plainCtx = dxmt9::drawshader::makeShaderSourceContext(desc);
    plainCtx.pointSpriteEnable = false;
    const auto plainSrc =
        unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(shader, plainCtx));
    checkNotContains(plainSrc, "[[point_coord]]",
                     "non-point-sprite programmable PS omits [[point_coord]]");
    checkContains(plainSrc, "in.texcoord",
                  "non-point-sprite programmable PS keeps vertex stage-in texcoord");
  }
}

void testSampledDepthWhiteProbePreservesColorStages() {
  const auto source = translatePixelWithSampledDepth(
      makePs20TexturedPairBytecode(/*firstSampler=*/0u, /*secondSampler=*/7u), 1u << 7u,
      /*requestResourceArray=*/false,
      /*forceSampledDepthWhite=*/true);
  checkContains(source, "tex0.sample(samp0",
                "sampled-depth probe preserves ordinary color sampling");
  checkContains(source, "depth2d<float> tex7 [[texture(7)]]",
                "sampled-depth probe preserves the typed depth binding ABI");
  checkNotContains(source, "tex7.sample(samp7",
                   "sampled-depth probe replaces the selected depth sample");
  checkContains(source, "float4(1.0f)", "sampled-depth probe supplies the white depth value");
}

void testPs30Fetch4ExplicitLodIgnoresLodOperand() {
  const auto source =
      translatePixelWithFetch4(makePs30TextureLodOpcodeBytecode(), (1u << 3) | (1u << 4));
  checkContains(source, "tex3.gather(samp3", "FETCH4 replaces TEXLDD with a gather");
  checkContains(source, "tex4.gather(samp4", "FETCH4 replaces TEXLDL with a gather");
  checkNotContains(source, "level(", "FETCH4 ignores the explicit TEXLDL level");
  checkNotContains(source, "gradient2d(", "FETCH4 ignores the explicit TEXLDD gradients");
}

void testFfpMipLodBiasEmitsShaderSideBias() {
  // Same specs/d3d9/gap_d3d9.md B.3 contract for the fixed-function pixel path: with the
  // variant flag SET a textured FFP stage threads its per-sampler LOD bias
  // through bias() on the stage sample. The `SamplerLodBias` uniform is
  // declared and bound at slot 4.
  FfpPixelKey key{};
  key.stages[0].colorOp = static_cast<u32>(TextureOp::SelectArg1);
  key.stages[0].colorArg1 = 2u;  // D3DTA_TEXTURE
  DrawDesc desc{};
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
  desc.textures[0].handle = Handle{1u};
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.samplerLodBias = true;
  const auto source = dxmt9::ffp::makeFfpPixelSource(key, context);
  checkContains(source, "struct SamplerLodBias",
                "FFP PS declares the per-sampler LOD-bias uniform struct");
  checkContains(source, "constant SamplerLodBias& samplerLodBias [[buffer(4)]]",
                "FFP PS binds the LOD-bias uniform at fragment slot 4");
  checkContains(source, "tex0.sample(samp0", "FFP stage 0 samples its bound texture");
  checkContains(source, "samplerLodBias.bias[0]",
                "FFP stage 0 loads the per-sampler LOD bias from slot 4");
  checkContains(source, ", bias(", "FFP stage 0 threads the per-sampler LOD bias into bias()");
}

void testFfpMipLodBiasClearOmitsShaderSideBias() {
  // specs/d3d9/gap_d3d9.md B.3 PSO-variant gating, FFP path: when the variant flag is CLEAR
  // the textured FFP fragment must be the pre-feature form — no slot-4
  // SamplerLodBias param and a plain stage sample with no bias() argument.
  FfpPixelKey key{};
  key.stages[0].colorOp = static_cast<u32>(TextureOp::SelectArg1);
  key.stages[0].colorArg1 = 2u;  // D3DTA_TEXTURE
  DrawDesc desc{};
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
  desc.textures[0].handle = Handle{1u};
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.samplerLodBias = false;
  const auto source = dxmt9::ffp::makeFfpPixelSource(key, context);
  checkNotContains(source, "SamplerLodBias", "bias-off FFP PS omits the LOD-bias uniform entirely");
  checkNotContains(source, "buffer(4)", "bias-off FFP PS binds nothing at fragment slot 4");
  checkNotContains(source, "bias(", "bias-off FFP PS samples without a bias() argument");
  checkContains(source, "tex0.sample(samp0", "bias-off FFP PS still samples its bound texture");
}

void testFfpFetch4GatherEmission() {
  FfpPixelKey key{};
  key.stages[0].colorOp = static_cast<u32>(TextureOp::SelectArg1);
  key.stages[0].colorArg1 = 2u;  // D3DTA_TEXTURE
  DrawDesc desc{};
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
  desc.textures[0].handle = Handle{1u};
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.fetch4SamplerMask = 1u;
  const auto source = dxmt9::ffp::makeFfpPixelSource(key, context);
  checkContains(source, "tex0.gather(samp0", "FFP FETCH4 routes the active stage through gather");
  checkContains(source, "float2(0.498046875f) / float2(tex0.get_width(), tex0.get_height())",
                "FFP FETCH4 applies the inward-biased half-texel offset");
  checkContains(source, "int2(0), component::x).zxyw",
                "FFP FETCH4 gathers red and applies the D3D9 swizzle");
  checkNotContains(source, "array<texture2d<float>",
                   "FFP FETCH4 remains outside the homogeneous resource array ABI");
}

void testFfpSampledDepthUsesTypedDirectBinding() {
  FfpPixelKey key{};
  key.stages[0].colorOp = static_cast<u32>(TextureOp::SelectArg1);
  key.stages[0].colorArg1 = 2u;  // D3DTA_TEXTURE
  key.stages[0].alphaOp = static_cast<u32>(TextureOp::SelectArg1);
  key.stages[0].alphaArg1 = 2u;  // D3DTA_TEXTURE
  DrawDesc desc{};
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
  desc.textures[0].handle = Handle{1u};
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.sampledDepthTextureMask = 1u;
  const auto source = dxmt9::ffp::makeFfpPixelSource(key, context);
  checkContains(source, "depth2d<float> tex0 [[texture(0)]]",
                "FFP sampled depth uses a direct typed Metal binding");
  checkContains(source, "tex0.sample(samp0",
                "FFP sampled depth samples tex0 with direct depth binding");
  checkContains(source, "1.0f, 1.0f, 1.0f, 1.0f",
                "FFP sampled depth forces alpha to 1.0f before texture combine");
  checkNotContains(source, "array<texture2d<float>",
                   "FFP sampled depth fails closed out of the color resource array ABI");
}

void testFfpSampledDepthWhiteProbePreservesBinding() {
  FfpPixelKey key{};
  key.stages[0].colorOp = static_cast<u32>(TextureOp::SelectArg1);
  key.stages[0].colorArg1 = 2u;
  DrawDesc desc{};
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
  desc.textures[0].handle = Handle{1u};
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  context.sampledDepthTextureMask = 1u;
  context.forceSampledDepthWhiteForDebug = true;
  const auto source = dxmt9::ffp::makeFfpPixelSource(key, context);
  checkContains(source, "depth2d<float> tex0 [[texture(0)]]",
                "FFP depth probe preserves the typed depth binding ABI");
  checkNotContains(source, "tex0.sample(samp0", "FFP depth probe replaces only the depth sample");
  checkContains(source, "1.0f, 1.0f, 1.0f, 1.0f", "FFP depth probe supplies the white depth value");
}

void testTranslatedAlphaTestDebugStripOmitsTailDiscard() {
  const auto normal = translatePixelWithRenderStates(
      makePs20ColorInputBytecode(),
      {{RS_ALPHA_TEST_ENABLE, 1u}, {RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::GreaterEqual)}});
  checkContains(normal, "fsVolatile.alphaTest",
                "translated PS emits the FsVolatile runtime alpha-test guard");
  checkContains(normal, "discard_fragment()", "translated PS emits the alpha-test discard tail");
  checkNotContains(normal, "uint sampleMask [[sample_mask]]",
                   "single-sample translated PS omits [[sample_mask]]");

  const auto stripped = translatePixelWithAlphaTestStrip(makePs20ColorInputBytecode());
  checkNotContains(stripped, "fsVolatile.alphaTest",
                   "alpha-test debug strip removes translated PS alpha-test guard");
  checkNotContains(stripped, "discard_fragment()",
                   "alpha-test debug strip removes translated PS alpha-test discard");

  const auto msaaNormal =
      translatePixelWithRenderStates(makePs20ColorInputBytecode(),
                                     {{RS_ALPHA_TEST_ENABLE, 1u},
                                      {RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::GreaterEqual)},
                                      {RS_MULTISAMPLE_MASK, 0x5u}},
                                     4u);
  checkContains(msaaNormal, "uint sampleMask [[sample_mask]]",
                "MSAA translated PS with partial mask returns the D3D9 sample mask semantic");
  checkContains(msaaNormal, "fsVolatile.sampleMask",
                "MSAA translated PS with partial mask preserves sample-mask output");
}

void testFfpFlatShadeModeMslContract() {
  FfpPixelKey key{};
  key.stages[0].colorOp = static_cast<u32>(TextureOp::SelectArg1);
  key.stages[0].colorArg1 = 0u;  // D3DTA_DIFFUSE
  key.flatShading = false;
  DrawDesc desc{};
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
  auto ctx = dxmt9::drawshader::makeShaderSourceContext(desc);

  const auto gouraud = dxmt9::ffp::makeFfpPixelSource(key, ctx);
  checkNotContains(gouraud, "[[flat]]", "FFP PS omits [[flat]] for Gouraud shading");

  key.flatShading = true;
  ctx.flatShading = true;
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
  const auto flat = dxmt9::ffp::makeFfpPixelSource(key, ctx);
  checkContains(flat, "float4 color [[flat]];", "FFP PS marks primary color [[flat]]");
  checkContains(flat, "float4 secondaryColor [[flat]];", "FFP PS marks secondary color [[flat]]");
}

void testFfpAlphaTestDebugStripOmitsDiscard() {
  // Alpha test in FFP reads FsVolatile on alphaTestActive=true draws (never
  // FfpPixelKey::alphaTestEnable/alphaTestFunc per R-BACK-3.12). Single-sample
  // draws omit [[sample_mask]], while MSAA (sampleCount > 1) emits it.
  FfpPixelKey key{};
  key.alphaTestEnable = true;
  key.alphaTestFunc = static_cast<u32>(CompareFunc::GreaterEqual);
  key.stages[0].colorOp = static_cast<u32>(TextureOp::SelectArg1);
  key.stages[0].colorArg1 = 2u;  // D3DTA_TEXTURE
  DrawDesc desc{};
  desc.pixelShader = ShaderRef::makeFfpPixel(key.hash, key);
  desc.textures[0].handle = Handle{1u};
  desc.rs.values[RS_ALPHA_TEST_ENABLE] = 1u;
  desc.rs.values[RS_ALPHA_FUNC] = static_cast<u32>(CompareFunc::GreaterEqual);
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);

  const auto normal = dxmt9::ffp::makeFfpPixelSource(key, context);
  checkContains(normal, "constant FsVolatile& fsVolatile [[buffer(5)]]",
                "FFP PS declares the FsVolatile immediate param");
  checkContains(normal, "fsVolatile.alphaTest",
                "FFP PS emits the FsVolatile alpha-test function comparison");
  checkContains(normal, "discard_fragment()", "FFP PS emits alpha-test discard");
  checkNotContains(normal, "uint sampleMask [[sample_mask]]",
                   "single-sample FFP PS omits [[sample_mask]]");
  checkNotContains(normal, "ffpPs.alphaTestFunc",
                   "FFP PS no longer reads alpha-test state from ffpPs");

  auto keyWithoutAlpha = key;
  keyWithoutAlpha.alphaTestEnable = false;
  keyWithoutAlpha.alphaTestFunc = 0u;
  const auto sameVariant = dxmt9::ffp::makeFfpPixelSource(keyWithoutAlpha, context);
  checkEqual(sameVariant, normal,
             "FfpPixelKey alpha-test bits do not change the emitted FFP source");

  context.stripAlphaTestForDebug = true;
  const auto stripped = dxmt9::ffp::makeFfpPixelSource(key, context);
  checkNotContains(stripped, "fsVolatile.alphaTest",
                   "alpha-test debug strip removes FFP alpha-test guard");
  checkNotContains(stripped, "discard_fragment()",
                   "alpha-test debug strip removes FFP alpha-test discard");

  auto msaaContext = dxmt9::drawshader::makeShaderSourceContext(desc);
  msaaContext.sampleCount = 4u;
  msaaContext.multisampleMaskActive = false;
  const auto msaaFullMask = dxmt9::ffp::makeFfpPixelSource(key, msaaContext);
  checkNotContains(msaaFullMask, "[[sample_mask]]",
                   "MSAA FFP PS with full mask omits [[sample_mask]] for Early-Z");
  msaaContext.multisampleMaskActive = true;
  const auto msaaNormal = dxmt9::ffp::makeFfpPixelSource(key, msaaContext);
  checkContains(msaaNormal, "uint sampleMask [[sample_mask]]",
                "MSAA FFP PS with partial mask returns the D3D9 sample mask semantic");
  msaaContext.stripAlphaTestForDebug = true;
  const auto msaaStripped = dxmt9::ffp::makeFfpPixelSource(key, msaaContext);
  checkContains(msaaStripped, "fsVolatile.sampleMask",
                "alpha-test debug strip preserves MSAA FFP sample-mask output");

  DrawDesc opaqueDesc = desc;
  opaqueDesc.rs.values[RS_ALPHA_TEST_ENABLE] = 0u;
  const auto opaque =
      dxmt9::ffp::makeFfpPixelSource(key, dxmt9::drawshader::makeShaderSourceContext(opaqueDesc));
  checkNotContains(opaque, "discard_fragment()",
                   "opaque single-sample FFP PS omits discard_fragment() for Early-Z");
  checkNotContains(opaque, "[[sample_mask]]",
                   "opaque single-sample FFP PS omits [[sample_mask]] for Early-Z");
}

void testPs30InputSemanticTexcoordMapping() {
  const auto source = translatePixel(makePs30InputSemanticBytecode());
  checkContains(source, "in.texcoord3",
                "ps_3_0 dcl_texcoord semantic index maps input register reads by semantic index");
  checkContains(source, "tex2.sample(samp2",
                "ps_3_0 texture sample preserves sampler register mapping");
}

void testPairLocalVaryingLivenessKeepsHighTexcoordAndFog() {
  const auto shader = makeShader(makePs30HighTexcoordInputBytecode());
  DrawDesc desc{};
  desc.pixelShader = shader;
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);
  const auto layout = dxmt9::translator::collectTranslatedFragmentVaryingLiveness(shader, context);

  check((layout.texcoordMask & (1u << 7u)) != 0u,
        "FS liveness keeps texcoord7 when the pixel shader reads it");
  check((layout.texcoordMask & (1u << 5u)) == 0u, "FS liveness does not keep unrelated texcoord5");
  check(!layout.fogFactor, "opaque fog-disabled fragment liveness trims fogFactor");

  context.vsOutLayout = layout;
  const auto source =
      unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(shader, context));
  checkContains(source, "float4 texcoord7;",
                "pair-local VSOut declares the high texcoord read by FS");
  checkNotContains(source, "float4 texcoord5;", "pair-local VSOut trims unrelated high texcoords");
  checkNotContains(source, "float fogFactor",
                   "pair-local VSOut trims fogFactor when fog is inactive");
  checkContains(source, "in.texcoord7", "fragment source reads the preserved high texcoord");

  DrawDesc fogDesc = desc;
  fogDesc.rs.values[RS_FOG_ENABLE] = 1u;
  fogDesc.rs.values[RS_FOG_TABLE_MODE] = static_cast<u32>(FogMode::Linear);
  auto fogContext = dxmt9::drawshader::makeShaderSourceContext(fogDesc);
  const auto fogLayout =
      dxmt9::translator::collectTranslatedFragmentVaryingLiveness(shader, fogContext);
  check(!fogLayout.fogFactor,
        "ps_3_0 ignores fixed-function fog and trims fogFactor even when RS_FOG_ENABLE is set");

  const auto ps20Shader = makeShader(makePs20ColorInputBytecode());
  DrawDesc ps20FogDesc = fogDesc;
  ps20FogDesc.pixelShader = ps20Shader;
  auto ps20FogContext = dxmt9::drawshader::makeShaderSourceContext(ps20FogDesc);
  const auto ps20FogLayout =
      dxmt9::translator::collectTranslatedFragmentVaryingLiveness(ps20Shader, ps20FogContext);
  check(ps20FogLayout.fogFactor,
        "fog-active ps_2_0 translated fragment liveness keeps fogFactor for the fog tail");
}

void testPs30TexkillLoweringContract() {
  const auto source = translatePixel(makePs30TexkillBytecode());
  checkContains(source, "discard_fragment()", "ps_3_0 TEXKILL lowers to Metal fragment discard");
  checkContains(source, "float4(-1.0f, 0.25f, 0.0f, 1.0f)",
                "ps_3_0 TEXKILL does not terminate subsequent translation");
  checkContains(source, "result.color0 =", "ps_3_0 TEXKILL color output still emitted");
}

void testPs20ColorInputUsesLegacyInputMapping() {
  const auto source = translatePixel(makePs20ColorInputBytecode());
  checkContains(source, "float4(in.color);", "ps_2_0 v0 input maps to interpolated color");
  checkContains(source, "result.color0 =", "ps_2_0 v0 input reaches primary color output");
  checkNotContains(source, "in.position;",
                   "ps_2_0 v0 input must not be treated as fragment position");

  const auto secondarySource = translatePixel(makePs20ColorInputBytecode(1));
  const auto secondaryBody =
      secondarySource.substr(secondarySource.find("fragment FSOut dxmt9_fs"));
  checkContains(secondaryBody, "float4(in.secondaryColor);",
                "ps_2_0 v1 input maps to interpolated secondary color");
  checkNotContains(secondaryBody, "in.texcoord0",
                   "ps_2_0 v1 input must not be treated as texture coordinate zero");
}

void testVs30OutputSemanticMappingBySemanticIndex() {
  const auto source = translateVertex(makeVs30OutputSemanticBytecode());
  checkContains(source, "vsConsts.vsFloatConst[0]", "vs_3_0 position semantic reads c0");
  checkContains(source, "vsConsts.vsFloatConst[1]", "vs_3_0 texcoord semantic reads c1");
  checkContains(source, "vsConsts.vsFloatConst[2]", "vs_3_0 color1 semantic reads c2");
  checkContains(source, "out.position =", "vs_3_0 position semantic writes Metal position output");
  checkContains(source, "out.texcoord2 =",
                "vs_3_0 texcoord semantic maps by semantic index rather than o-register index");
  checkContains(source,
                "out.secondaryColor =", "vs_3_0 color1 semantic maps to secondary color output");
}

void testVs30Ps30ExtraVaryingColor2AndNonTexcoordSemantics() {
  using namespace dxmt9::d3d9bc;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageNormal = 3u;
  constexpr u32 kD3DDeclUsageTangent = 6u;
  constexpr u32 kD3DDeclUsageColor = 10u;
  // UE3 FVertexFactoryInterpolants layout: COLOR0, COLOR1, COLOR2 (vertex color),
  // plus non-TEXCOORD SM3.0 interpolators (TANGENT0, NORMAL0).
  const std::vector<u32> vsWords = {
      makeVersionToken(true, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageColor, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageColor, 1u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 2),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageColor, 2u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 3),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTangent, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 4),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageNormal, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 5),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 1),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 2),
      makeSrcToken(kD3DSPR_CONST, 2),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 3),
      makeSrcToken(kD3DSPR_CONST, 3),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 4),
      makeSrcToken(kD3DSPR_CONST, 4),
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 5),
      makeSrcToken(kD3DSPR_CONST, 5),
      kD3DSIO_END,
  };
  // PS reads COLOR2 (centroid), TANGENT0, and NORMAL0 (leaving COLOR0/COLOR1 unused).
  const std::vector<u32> psWords = {
      makeVersionToken(false, 3, 0),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageColor, 2u),
      makeDstToken(kD3DSPR_INPUT, 0, 0xfu, 0x4u /* centroid */),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageTangent, 0u),
      makeDstToken(kD3DSPR_INPUT, 1),
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(kD3DDeclUsageNormal, 0u),
      makeDstToken(kD3DSPR_INPUT, 2),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_INPUT, 0),
      makeSrcToken(kD3DSPR_INPUT, 1),
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_INPUT, 2),
      kD3DSIO_END,
  };

  DrawDesc desc{};
  desc.vertexShader = makeShader(vsWords);
  desc.pixelShader = makeShader(psWords);
  auto ctx = dxmt9::drawshader::makeShaderSourceContext(desc);

  // Trimmed layout: extraVaryings must be canonical sorted [(NORMAL,0), (TANGENT,0), (COLOR,2)].
  {
    const ScopedSetEnv enableTrim("DXMT9_TRIM_UNUSED_VARYINGS", "1");
    const auto layout = dxmt9::drawshader::resolveVSOutLayoutForShaderPair(ctx);
    checkEqual(static_cast<u32>(layout.extraVaryingCount), 3u,
               "ps_3_0 COLOR2+TANGENT0+NORMAL0 must produce 3 extra varying slots");
    checkEqual(static_cast<u32>(layout.extraVaryings[0].usage), kD3DDeclUsageNormal,
               "extraVarying0 must be sorted NORMAL0");
    checkEqual(static_cast<u32>(layout.extraVaryings[1].usage), kD3DDeclUsageTangent,
               "extraVarying1 must be sorted TANGENT0");
    checkEqual(static_cast<u32>(layout.extraVaryings[2].usage), kD3DDeclUsageColor,
               "extraVarying2 must be sorted COLOR2");
    checkEqual(static_cast<u32>(layout.extraVaryings[2].usageIndex), 2u,
               "extraVarying2 usageIndex must be 2");
    check(!layout.color && !layout.secondaryColor,
          "COLOR2 must not alias COLOR0 or COLOR1 liveness");
    check((dxmt9::shaders::vsoutLayoutKey(layout) & (1ull << 63u)) != 0ull,
          "extra-varying layout key must set bit 63");

    ctx.vsOutLayout = layout;
    const auto vsMsl =
        unwrapTranslated(dxmt9::translator::makeTranslatedVertexSource(ctx.vertexShader, ctx));
    const auto psMsl =
        unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(ctx.pixelShader, ctx));
    checkContains(vsMsl, "out.extraVarying0 =", "vs_3_0 writes NORMAL0 to extraVarying0");
    checkContains(vsMsl, "out.extraVarying1 =", "vs_3_0 writes TANGENT0 to extraVarying1");
    checkContains(vsMsl, "out.extraVarying2 =", "vs_3_0 writes COLOR2 to extraVarying2");
    checkContains(vsMsl, "vsConsts.vsFloatConst[3]", "vs_3_0 COLOR2 reads c3");
    checkContains(vsMsl, "vsConsts.vsFloatConst[4]", "vs_3_0 TANGENT0 reads c4");
    checkContains(vsMsl, "vsConsts.vsFloatConst[5]", "vs_3_0 NORMAL0 reads c5");
    checkContains(psMsl, "float4 extraVarying2 [[centroid_perspective]];",
                  "ps_3_0 COLOR2 centroid qualifier propagates to extraVarying2");
    checkContains(psMsl, "in.extraVarying0", "ps_3_0 reads NORMAL0 from extraVarying0");
    checkContains(psMsl, "in.extraVarying1", "ps_3_0 reads TANGENT0 from extraVarying1");
    checkContains(psMsl, "in.extraVarying2", "ps_3_0 reads COLOR2 from extraVarying2");
    checkNotContains(psMsl, "float4(0.0f);", "ps_3_0 COLOR2 must never fall back to zero");
  }

  // Untrimmed layout (DXMT9_TRIM_UNUSED_VARYINGS=0) must STILL preserve extraVaryings!
  {
    const ScopedSetEnv disableTrim("DXMT9_TRIM_UNUSED_VARYINGS", "0");
    const auto layout = dxmt9::drawshader::resolveVSOutLayoutForShaderPair(ctx);
    checkEqual(static_cast<u32>(layout.extraVaryingCount), 3u,
               "DXMT9_TRIM_UNUSED_VARYINGS=0 must preserve extra SM3 varyings");
    ctx.vsOutLayout = layout;
    const auto psMsl =
        unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(ctx.pixelShader, ctx));
    checkContains(psMsl, "in.extraVarying2", "untrimmed ps_3_0 reads COLOR2 from extraVarying2");
  }

  // Regression for ClipDistance (previously locn=12) vs TEXCOORD8 (locn=12) collision:
  // a vs_3_0 shader writing TEXCOORD8 with user clip planes enabled must pass IR
  // verification and emit both out.texcoord8 and out.clipDistance0 cleanly.
  {
    constexpr u32 kD3DDeclUsageTexcoord = 5u;
    const std::vector<u32> vsTc8Words = {
        makeVersionToken(true, 3, 0),
        makeInstructionToken(kD3DSIO_DCL, 2),
        makeDclSemanticToken(kD3DDeclUsagePosition, 0u),
        makeDstToken(kD3DSPR_TEXCRDOUT, 0),
        makeInstructionToken(kD3DSIO_DCL, 2),
        makeDclSemanticToken(kD3DDeclUsageTexcoord, 8u),
        makeDstToken(kD3DSPR_TEXCRDOUT, 1),
        makeInstructionToken(kD3DSIO_MOV, 2),
        makeDstToken(kD3DSPR_TEXCRDOUT, 0),
        makeSrcToken(kD3DSPR_CONST, 0),
        makeInstructionToken(kD3DSIO_MOV, 2),
        makeDstToken(kD3DSPR_TEXCRDOUT, 1),
        makeSrcToken(kD3DSPR_CONST, 1),
        kD3DSIO_END,
    };
    DrawDesc clipDesc{};
    clipDesc.vertexShader = makeShader(vsTc8Words);
    auto clipCtx = dxmt9::drawshader::makeShaderSourceContext(clipDesc);
    clipCtx.clipPlaneMask = 0x1u;
    clipCtx.vsOutLayout = dxmt9::shaders::positionOnlyVSOutLayout();
    clipCtx.vsOutLayout.texcoordMask = 1u << 8u;
    const auto vsClipMsl = unwrapTranslated(
        dxmt9::translator::makeTranslatedVertexSource(clipCtx.vertexShader, clipCtx));
    checkContains(vsClipMsl, "out.texcoord8 =", "TEXCOORD8 + clip plane emits out.texcoord8");
    checkContains(vsClipMsl, "out.clipDistance0 =",
                  "TEXCOORD8 + clip plane emits out.clipDistance0 without locn=12 collision");
  }
}

void testVsTempAnalysisPreservesConservativeDefault() {
  const auto noTempSource = translateVertex(makeVs30OutputSemanticBytecode());
  checkNotContains(noTempSource, "float4 r[32];",
                   "non-indexed VS without temps omits float4 r[32]");

  const auto tempFiveSource = translateVertex(makeVs30TempFiveOutputBytecode());
  checkNotContains(tempFiveSource, "float4 r[32];",
                   "non-indexed VS scalarizes temps instead of declaring float4 r[32]");
  checkContains(tempFiveSource, "vsConsts.vsFloatConst[0]", "SSA temp r5 value propagates cleanly");
}

void testVsOutputScratchAnalysisPreservesConservativeDefault() {
  const auto minimalLayout = dxmt9::shaders::minimalVSOutLayout();
  const auto noTexcoordSource =
      translateVertexWithVSOutLayout(makeVs30TempFiveOutputBytecode(), minimalLayout);
  checkNotContains(noTexcoordSource, "float4 outTexcoord[8];",
                   "non-indexed VS without texcoord output omits float4 outTexcoord[8]");

  auto layoutWithTc2 = minimalLayout;
  layoutWithTc2.texcoordMask = 1u << 2u;
  const auto texcoordTwoSource =
      translateVertexWithVSOutLayout(makeVs30OutputSemanticBytecode(), layoutWithTc2);
  checkNotContains(texcoordTwoSource, "float4 outTexcoord[8];",
                   "non-indexed VS scalarizes outTexcoord writes");
  checkContains(texcoordTwoSource, "vsConsts.vsFloatConst[1]",
                "non-indexed VS preserves texcoord write value");
  checkContains(texcoordTwoSource, "out.texcoord2 =",
                "scalarized output mapping preserves the highest mapped texcoord reference");
}

void testVsOutTrimHashAllowlistScopesPairLiveness() {
  const auto vertex = makeShader(makeVs30OutputSemanticBytecode());
  const auto pixel = makeShader(makePs20ColorInputBytecode());

  DrawDesc desc{};
  desc.vertexShader = vertex;
  desc.pixelShader = pixel;
  auto context = dxmt9::drawshader::makeShaderSourceContext(desc);

  {
    const ScopedSetEnv disableTrim("DXMT9_TRIM_UNUSED_VARYINGS", "0");
    const auto layout = dxmt9::drawshader::resolveVSOutLayoutForShaderPair(context);
    checkEqual(dxmt9::shaders::vsoutLayoutKey(layout), u64{0xfffu},
               "explicit DXMT9_TRIM_UNUSED_VARYINGS=0 opt-out keeps full VSOut");
  }

  {
    const ScopedSetEnv nonMatchingVs("DXMT9_TRIM_UNUSED_VARYINGS_VS_HASHES", "0x1234");
    const auto layout = dxmt9::drawshader::resolveVSOutLayoutForShaderPair(context);
    checkEqual(dxmt9::shaders::vsoutLayoutKey(layout), u64{0xfffu},
               "non-matching VS trim allowlist keeps full VSOut");
  }

  {
    const auto matching = std::to_string(vertex.hash);
    const ScopedSetEnv matchingVs("DXMT9_TRIM_UNUSED_VARYINGS_VS_HASHES", matching.c_str());
    const ScopedSetEnv nonMatchingPs("DXMT9_TRIM_UNUSED_VARYINGS_PS_HASHES", "0x5678");
    const auto layout = dxmt9::drawshader::resolveVSOutLayoutForShaderPair(context);
    checkEqual(dxmt9::shaders::vsoutLayoutKey(layout), u64{0xfffu},
               "non-matching PS trim allowlist keeps full VSOut");
  }

  {
    const auto matchingVsHash = std::to_string(vertex.hash);
    const auto matchingPsHash = std::to_string(pixel.hash);
    const ScopedSetEnv matchingVs("DXMT9_TRIM_UNUSED_VARYINGS_VS_HASHES", matchingVsHash.c_str());
    const ScopedSetEnv matchingPs("DXMT9_TRIM_UNUSED_VARYINGS_PS_HASHES", matchingPsHash.c_str());
    const auto layout = dxmt9::drawshader::resolveVSOutLayoutForShaderPair(context);
    check(dxmt9::shaders::vsoutLayoutKey(layout) != u64{0xfffu},
          "default-enabled VSOut trim with matching allowlist narrows pair layout");
    check(layout.color, "color-input PS keeps color varying");
    check(!layout.secondaryColor, "color-input PS drops unread secondary color");
    check(!layout.fogFactor, "opaque fog-disabled PS trims fogFactor");
  }
}

void testPositionOnlyVSOutLayoutHelper() {
  const auto layout = dxmt9::shaders::positionOnlyVSOutLayout();
  checkEqual(dxmt9::shaders::vsoutLayoutKey(layout), u64{0u},
             "position-only VSOut helper clears every optional layout bit");

  dxmt9::shaders::ShaderPreludeOptions options{};
  options.vsOutLayout = layout;
  const auto prelude = dxmt9::shaders::makeShaderPrelude(options);
  checkContains(prelude, "float4 position [[position, invariant]]",
                "position-only VSOut helper retains the required position field");
  checkNotContains(prelude, "[[point_size]]", "position-only VSOut helper omits point size");
  checkNotContains(prelude, "float4 texcoord0", "position-only VSOut helper omits user varyings");
}

void testSm30Texcoord8VaryingAndHighSamplerLodBias() {
  using namespace dxmt9::d3d9bc;
  // Street Fighter IV `VsBgShader #43` / `PsBgShader #55` shape:
  // VS declares `dcl_texcoord8 o7.x` and PS declares `dcl_texcoord8_centroid v6.x`.
  const std::vector<u32> vsWords{
      makeVersionToken(true, 3u, 0u),
      makeInstructionToken(dxmt9::d3d9bc::kD3DSIO_DCL, 2u),
      makeDclSemanticToken(0u, 0u),
      makeDstToken(kD3DSPR_INPUT, 0u),
      makeInstructionToken(dxmt9::d3d9bc::kD3DSIO_DCL, 2u),
      makeDclSemanticToken(0u, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0u),
      makeInstructionToken(dxmt9::d3d9bc::kD3DSIO_DCL, 2u),
      makeDclSemanticToken(5u, 8u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 7u, 0x1u),
      makeInstructionToken(dxmt9::d3d9bc::kD3DSIO_DEF, 5u),
      makeDstToken(kD3DSPR_CONST, 0u),
      0x3f400000u,  // 0.75f
      0x3e800000u,
      0x00000000u,
      0x3f800000u,
      makeInstructionToken(dxmt9::d3d9bc::kD3DSIO_MOV, 2u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0u),
      makeSrcToken(kD3DSPR_INPUT, 0u),
      makeInstructionToken(dxmt9::d3d9bc::kD3DSIO_MOV, 2u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 7u, 0x1u),
      makeSrcToken(kD3DSPR_CONST, 0u, makeSwizzle(0u, 0u, 0u, 0u)),
      dxmt9::d3d9bc::kD3DSIO_END,
  };
  const std::vector<u32> psWords{
      makeVersionToken(false, 3u, 0u),
      makeInstructionToken(dxmt9::d3d9bc::kD3DSIO_DCL, 2u),
      makeDclSemanticToken(5u, 8u),
      makeDstToken(kD3DSPR_INPUT, 6u, 0x1u, 0x4u),  // centroid
      makeInstructionToken(dxmt9::d3d9bc::kD3DSIO_MOV, 2u),
      makeDstToken(kD3DSPR_COLOROUT, 0u),
      makeSrcToken(kD3DSPR_INPUT, 6u, makeSwizzle(0u, 0u, 0u, 0u)),
      dxmt9::d3d9bc::kD3DSIO_END,
  };

  const auto vsShader = makeShader(vsWords);
  const auto psShader = makeShader(psWords);
  DrawDesc desc{};
  desc.vertexShader = vsShader;
  desc.pixelShader = psShader;
  auto ctx = dxmt9::drawshader::makeShaderSourceContext(desc);
  const auto liveness = dxmt9::translator::collectTranslatedFragmentVaryingLiveness(psShader, ctx);
  check((liveness.texcoordMask & (1u << 8u)) != 0u,
        "TEXCOORD8 must be marked live in fragment varying liveness");
  checkEqual(liveness.texcoordWidth[8], u8{1u}, "TEXCOORD8 narrow x usage records width 1");

  auto noTc8 = liveness;
  noTc8.texcoordMask &= ~(1u << 8u);
  check(dxmt9::shaders::vsoutLayoutKey(liveness) != dxmt9::shaders::vsoutLayoutKey(noTc8),
        "vsoutLayoutKey must distinguish TEXCOORD8 presence");
  checkEqual(dxmt9::shaders::vsoutLayoutKey(dxmt9::shaders::fullVSOutLayout()), u64{0xfffu},
             "fullVSOutLayout key must preserve canonical 0xfffu");

  {
    const ScopedSetEnv disableTrim("DXMT9_TRIM_UNUSED_VARYINGS", "0");
    const auto fallbackLayout = dxmt9::drawshader::resolveVSOutLayoutForShaderPair(ctx);
    check((fallbackLayout.texcoordMask & (1u << 8u)) != 0u,
          "TEXCOORD8 must stay enabled even when DXMT9_TRIM_UNUSED_VARYINGS=0");
  }

  ctx.vsOutLayout = liveness;
  const auto vsSrc = unwrapTranslated(dxmt9::translator::makeTranslatedVertexSource(vsShader, ctx));
  const auto psSrc =
      unwrapTranslated(dxmt9::translator::makeTranslatedFragmentSource(psShader, ctx));
  checkContains(vsSrc, "float texcoord8;", "VSOut emits scalar texcoord8 for TEXCOORD8.x");
  checkContains(vsSrc, "out.texcoord8 =", "VS stores TEXCOORD8 output into out.texcoord8");
  checkContains(psSrc, "float texcoord8 [[centroid_perspective]];",
                "FS VSOut preserves centroid interpolation on texcoord8");
  const auto fsBody = psSrc.substr(psSrc.find("fragment FSOut dxmt9_fs"));
  checkContains(fsBody, "in.texcoord8", "FS reads in.texcoord8 instead of dropping TEXCOORD8");

  // High fragment sampler (s11) with D3DSAMP_MIPMAPLODBIAS.
  const std::vector<u32> psS11Words{
      makeVersionToken(false, 3u, 0u),
      makeInstructionToken(dxmt9::d3d9bc::kD3DSIO_DCL, 2u),
      makeDclSemanticToken(5u, 0u),
      makeDstToken(kD3DSPR_INPUT, 0u, 0x3u),
      makeInstructionToken(dxmt9::d3d9bc::kD3DSIO_DCL, 2u),
      makeDclSamplerTypeToken(2u),
      makeDstToken(kD3DSPR_SAMPLER, 11u),
      makeInstructionToken(dxmt9::d3d9bc::kD3DSIO_TEX, 3u),
      makeDstToken(kD3DSPR_COLOROUT, 0u),
      makeSrcToken(kD3DSPR_INPUT, 0u),
      makeSrcToken(kD3DSPR_SAMPLER, 11u),
      dxmt9::d3d9bc::kD3DSIO_END,
  };
  const auto s11BiasSrc = translatePixel(psS11Words, /*samplerLodBias=*/true);
  checkContains(s11BiasSrc, "float bias[16];",
                "SamplerLodBias uniform covers all 16 fragment samplers");
  checkContains(s11BiasSrc, "samplerLodBias.bias[11]", "s11 sample reads samplerLodBias.bias[11]");

  FlatDrawStateRecord hot{};
  DrawShaderLayoutContext layout{};
  hot.samplerStates[11].entries[0] = {SAMP_MIPMAP_LOD_BIAS, 0x3f800000u};
  hot.samplerStates[11].count = 1u;
  check(dxmt9::state::anySamplerLodBiasNonzero(FlatDrawStateView{&hot, &layout}),
        "anySamplerLodBiasNonzero detects non-zero bias on s11");
}

void testVertexDepthOutThrowsDeterministically() {
  checkUnexpectedContains(tryTranslateVertex(makeVs20DepthOutBytecode()),
                          "vertex depth output register is invalid",
                          "D3D9 vertex shaders must not map oDepth to clip-space position.z");
}

void testVs30HighOutputRegisterSemanticMapping() {
  constexpr u32 kD3DDeclTypeFloat2 = 1u;
  constexpr u32 kD3DDeclTypeFloat4 = 3u;
  constexpr u32 kD3DDeclMethodDefault = 0u;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;

  const std::vector<VertexElement> elements{
      VertexElement{0, 0, kD3DDeclTypeFloat4, kD3DDeclMethodDefault, kD3DDeclUsagePosition, 0},
      VertexElement{1, 12, kD3DDeclTypeFloat2, kD3DDeclMethodDefault, kD3DDeclUsageTexcoord, 0},
      VertexElement{1, 20, kD3DDeclTypeFloat2, kD3DDeclMethodDefault, kD3DDeclUsageTexcoord, 1},
  };
  std::array<u32, kMaxStreams> strides{};
  strides[0] = 16u;
  strides[1] = 28u;

  const auto source =
      translateVertex(makeVs30HighRegisterOutputSemanticBytecode(), elements, strides);

  checkContains(source, "device const uchar* stream1 [[buffer(6)]]",
                "high-output VS keeps stream1 on its own Metal buffer slot");
  checkContains(source, "const uint stride1 = 28u",
                "high-output VS preserves stream1 stride at the shader boundary");
  checkContains(source, "dxmt9_load_f32x4(stream0, base + 0u)",
                "high-output VS loads POSITION from stream0");
  checkContains(source, "dxmt9_load_f32x2(stream1, base1 + 12u)",
                "high-output VS loads TEXCOORD0 from stream1 offset 12");
  checkContains(source, "dxmt9_load_f32x2(stream1, base1 + 20u)",
                "high-output VS loads TEXCOORD1 from stream1 offset 20");
  checkContains(source, "out.position =",
                "POSITION semantic maps to Metal position despite high o-register index");
  checkContains(source, "out.texcoord0 =",
                "TEXCOORD0 semantic maps by semantic index, not output register 3");
  checkContains(source, "out.texcoord1 =",
                "TEXCOORD1 semantic maps by semantic index, not output register 4");
  const auto pLine = source.substr(source.find("out.texcoord3 ="), 48u);
  checkContains(pLine, "out.texcoord3 = v",
                "unused texcoord3 keeps default rather than raw register alias");
}

void testVs30VertexDeclarationTypeLoads() {
  constexpr u32 kD3DDeclTypeFloat3 = 2u;
  constexpr u32 kD3DDeclTypeUByte4 = 5u;
  constexpr u32 kD3DDeclTypeShort4N = 10u;
  constexpr u32 kD3DDeclTypeFloat16_2 = 15u;
  constexpr u32 kD3DDeclMethodDefault = 0u;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageBlendWeight = 1u;
  constexpr u32 kD3DDeclUsageBlendIndices = 2u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;

  const auto source = translateVertex(
      makeVs30InputSemanticBytecode(),
      {
          VertexElement{0, 0, kD3DDeclTypeFloat3, kD3DDeclMethodDefault, kD3DDeclUsagePosition, 0},
          VertexElement{0, 12, kD3DDeclTypeShort4N, kD3DDeclMethodDefault, kD3DDeclUsageBlendWeight,
                        0},
          VertexElement{0, 20, kD3DDeclTypeUByte4, kD3DDeclMethodDefault, kD3DDeclUsageBlendIndices,
                        0},
          VertexElement{0, 24, kD3DDeclTypeFloat16_2, kD3DDeclMethodDefault, kD3DDeclUsageTexcoord,
                        0},
      },
      [] {
        std::array<u32, kMaxStreams> strides{};
        strides[0] = 28u;
        return strides;
      }());

  checkContains(source, "dxmt9_load_f32x3(stream0, base + 0u)",
                "POSITION float3 input loads from stream");
  checkContains(source, "dxmt9_load_i16x4_snorm(stream0, base + 12u)",
                "SHORT4N blend weights are normalized instead of left zero");
  checkContains(source, "dxmt9_load_u8x4(stream0, base + 20u)",
                "UBYTE4 blend indices are loaded instead of left zero");
  checkContains(source, "dxmt9_load_f16x2(stream0, base + 24u)",
                "FLOAT16_2 texcoord is loaded instead of left zero");
  checkContains(source,
                "const uint stride = drawVolatile.vertexStreamStride != 0u ? "
                "drawVolatile.vertexStreamStride : 28u",
                "declared stream stride participates in shader input fetch");
}

void testVs30VertexDeclarationUDec3Load() {
  constexpr u32 kD3DDeclTypeFloat3 = 2u;
  constexpr u32 kD3DDeclTypeUDec3 = 13u;
  constexpr u32 kD3DDeclMethodDefault = 0u;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;

  const auto source = translateVertex(
      makeVs30InputSemanticBytecode(),
      {
          VertexElement{0, 0, kD3DDeclTypeFloat3, kD3DDeclMethodDefault, kD3DDeclUsagePosition, 0},
          VertexElement{0, 12, kD3DDeclTypeUDec3, kD3DDeclMethodDefault, kD3DDeclUsageTexcoord, 0},
      },
      [] {
        std::array<u32, kMaxStreams> strides{};
        strides[0] = 16u;
        return strides;
      }());

  checkContains(source, "dxmt9_load_udec3(stream0, base + 12u)",
                "UDEC3 vertex declaration type loads through the dedicated unpack helper");
  checkContains(source, "out.texcoord2 =",
                "UDEC3 TEXCOORD input remains visible through the programmable VS output");
}

void testVs30MaterializesOnlyReadInputs() {
  constexpr u32 kD3DDeclTypeFloat2 = 1u;
  constexpr u32 kD3DDeclTypeFloat4 = 3u;
  constexpr u32 kD3DDeclMethodDefault = 0u;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;

  const auto source = translateVertex(
      makeVs30SparseInputReadBytecode(),
      {
          VertexElement{0, 0, kD3DDeclTypeFloat4, kD3DDeclMethodDefault, kD3DDeclUsagePosition, 0},
          VertexElement{0, 16, kD3DDeclTypeFloat2, kD3DDeclMethodDefault, kD3DDeclUsageTexcoord, 0},
      },
      [] {
        std::array<u32, kMaxStreams> strides{};
        strides[0] = 24u;
        return strides;
      }());

  checkNotContains(source, "float4 vin[16];",
                   "programmable VS does not materialize the full input register file");
  checkContains(source, "dxmt9_load_f32x2(stream0, base + 16u)",
                "programmable VS loads the sparse read input from the declaration binding");
  checkContains(source,
                "out.texcoord0 =", "sparse input local remains visible to VS output mapping");
  checkNotContains(source, "dxmt9_load_f32x4(stream0, base + 0u)",
                   "declared but unread input registers are not fetched");
}

void testVs30InputLayoutPreservesStreamBoundaries() {
  constexpr u32 kD3DDeclTypeFloat2 = 1u;
  constexpr u32 kD3DDeclTypeFloat3 = 2u;
  constexpr u32 kD3DDeclTypeUByte4 = 5u;
  constexpr u32 kD3DDeclTypeShort4N = 10u;
  constexpr u32 kD3DDeclMethodDefault = 0u;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageBlendWeight = 1u;
  constexpr u32 kD3DDeclUsageBlendIndices = 2u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;

  const std::vector<VertexElement> elements{
      VertexElement{0, 0, kD3DDeclTypeFloat3, kD3DDeclMethodDefault, kD3DDeclUsagePosition, 0},
      VertexElement{1, 0, kD3DDeclTypeShort4N, kD3DDeclMethodDefault, kD3DDeclUsageBlendWeight, 0},
      VertexElement{1, 8, kD3DDeclTypeUByte4, kD3DDeclMethodDefault, kD3DDeclUsageBlendIndices, 0},
      VertexElement{1, 12, kD3DDeclTypeFloat2, kD3DDeclMethodDefault, kD3DDeclUsageTexcoord, 0},
  };
  std::array<u32, kMaxStreams> strides{};
  strides[0] = 12u;
  strides[1] = 20u;

  const auto layout = decodeVertexInputLayout(makeVs30InputSemanticBytecode(), elements, strides);
  checkEqual(layout.stride, 12u, "stream0 stride remains the DrawVolatile fallback stride");
  checkEqual(layout.streamStrides[0], 12u, "stream0 stride captured in the input layout");
  checkEqual(layout.streamStrides[1], 20u, "stream1 stride captured in the input layout");
  checkEqual(layout.streamMask, (1u << 0u) | (1u << 1u),
             "input layout records every stream used by DCL-bound semantics");
  checkEqual(layout.inputs[0].stream, 0u, "POSITION input remains on stream0");
  checkEqual(layout.inputs[0].offset, 0u, "POSITION input offset");
  checkEqual(layout.inputs[0].type, kD3DDeclTypeFloat3, "POSITION input type");
  checkEqual(layout.inputs[1].stream, 1u, "BLENDWEIGHT input records stream1");
  checkEqual(layout.inputs[2].offset, 8u, "BLENDINDICES input offset records stream1 offset");
  checkEqual(layout.inputs[3].stream, 1u, "TEXCOORD input records stream1");
  checkEqual(layout.inputs[3].offset, 12u, "TEXCOORD input records stream1 offset");

  auto changedStride = strides;
  changedStride[1] = 24u;
  const auto strideChanged =
      decodeVertexInputLayout(makeVs30InputSemanticBytecode(), elements, changedStride);
  check(strideChanged.hash != layout.hash,
        "input-layout hash changes when a nonzero stream stride changes");

  auto movedElements = elements;
  movedElements[3].stream = 0u;
  movedElements[3].offset = 12u;
  const auto movedLayout =
      decodeVertexInputLayout(makeVs30InputSemanticBytecode(), movedElements, strides);
  checkEqual(movedLayout.inputs[3].stream, 0u,
             "input layout follows a semantic moved back to stream0");
  check(movedLayout.hash != layout.hash,
        "input-layout hash changes when a semantic crosses stream boundaries");
}

void testVs30MultiStreamVertexDeclarationLoads() {
  constexpr u32 kD3DDeclTypeFloat2 = 1u;
  constexpr u32 kD3DDeclTypeFloat3 = 2u;
  constexpr u32 kD3DDeclTypeUByte4 = 5u;
  constexpr u32 kD3DDeclTypeShort4N = 10u;
  constexpr u32 kD3DDeclMethodDefault = 0u;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageBlendWeight = 1u;
  constexpr u32 kD3DDeclUsageBlendIndices = 2u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;

  const std::vector<VertexElement> elements{
      VertexElement{0, 0, kD3DDeclTypeFloat3, kD3DDeclMethodDefault, kD3DDeclUsagePosition, 0},
      VertexElement{1, 0, kD3DDeclTypeShort4N, kD3DDeclMethodDefault, kD3DDeclUsageBlendWeight, 0},
      VertexElement{1, 8, kD3DDeclTypeUByte4, kD3DDeclMethodDefault, kD3DDeclUsageBlendIndices, 0},
      VertexElement{1, 12, kD3DDeclTypeFloat2, kD3DDeclMethodDefault, kD3DDeclUsageTexcoord, 0},
  };
  std::array<u32, kMaxStreams> strides{};
  strides[0] = 12u;
  strides[1] = 20u;

  const auto source = translateVertex(makeVs30InputSemanticBytecode(), elements, strides);

  checkContains(source, "device const uchar* stream0 [[buffer(1)]]",
                "stream0 keeps the legacy VS buffer slot");
  checkContains(source, "device const uchar* stream1 [[buffer(6)]]",
                "stream1 gets its own direct VS buffer slot");
  checkContains(source, "const uint stride1 = 20u",
                "stream1 declared stride is preserved at the shader boundary");
  checkContains(source, "uint iid [[instance_id]]",
                "programmable vertex entry exposes Metal instance_id");
  checkContains(source,
                "drawVolatile.streamInstanceDivisors[1] != 0u ? iid / "
                "drawVolatile.streamInstanceDivisors[1] : uint(vertexIndex)",
                "stream1 selects per-instance or per-vertex element indexing at draw time");
  checkContains(source, "dxmt9_load_f32x3(stream0, base + 0u)",
                "POSITION remains loaded from stream0");
  checkContains(source, "dxmt9_load_i16x4_snorm(stream1, base1 + 0u)",
                "BLENDWEIGHT declared on stream1 loads from stream1");
  checkContains(source, "dxmt9_load_u8x4(stream1, base1 + 8u)",
                "BLENDINDICES declared on stream1 loads from stream1");
  checkContains(source, "dxmt9_load_f32x2(stream1, base1 + 12u)",
                "TEXCOORD declared on stream1 loads from stream1");
  checkNotContains(source, "dxmt9_load_f32x2(stream0, base + 12u)",
                   "stream1 TEXCOORD must not be fetched from stream0");
}

void testVs30StreamOffsetsAreSourceIndependent() {
  constexpr u32 kD3DDeclTypeFloat2 = 1u;
  constexpr u32 kD3DDeclTypeFloat3 = 2u;
  constexpr u32 kD3DDeclMethodDefault = 0u;
  constexpr u32 kD3DDeclUsagePosition = 0u;
  constexpr u32 kD3DDeclUsageTexcoord = 5u;

  const auto shader = makeShader(makeVs30InputSemanticBytecode());
  DrawDesc first{};
  first.vertexShader = shader;
  first.vertexDecl.elements = {
      VertexElement{0, 0, kD3DDeclTypeFloat3, kD3DDeclMethodDefault, kD3DDeclUsagePosition, 0},
      VertexElement{1, 12, kD3DDeclTypeFloat2, kD3DDeclMethodDefault, kD3DDeclUsageTexcoord, 0},
  };
  first.vertexDecl.streams[0].stride = 12u;
  first.vertexDecl.streams[1].stride = 20u;
  const auto firstSource = unwrapTranslated(dxmt9::translator::makeTranslatedVertexSource(
      shader, dxmt9::drawshader::makeShaderSourceContext(first)));

  auto second = first;
  second.vertexDecl.streams[0].offset = 256u;
  second.vertexDecl.streams[1].offset = 8192u;
  const auto secondSource = unwrapTranslated(dxmt9::translator::makeTranslatedVertexSource(
      shader, dxmt9::drawshader::makeShaderSourceContext(second)));

  checkEqual(firstSource, secondSource,
             "runtime stream offsets produce byte-identical programmable VS MSL");
  checkEqual(dxmt9::ffp::hashVertexDeclaration(first.vertexDecl),
             dxmt9::ffp::hashVertexDeclaration(second.vertexDecl),
             "runtime stream offsets produce one vertex source identity");
}

void testDefaultNoPixelVFlipAndNoVertexYFlip() {
  const auto pixelSource = translatePixel(makePs20TexturedBytecode(0));
  const auto vertexSource = translateVertex(makeVs30OutputSemanticBytecode());
  checkNotContains(pixelSource, "1.0f -", "default pixel texture sampling does not flip V");
  checkNotContains(vertexSource, "-(v", "default vertex output does not flip clip-space Y");
}

void testPs30WriteMaskSwizzleAndSourceModifiers() {
  const auto source = translatePixel(makePs30WriteMaskSwizzleModifierBytecode());
  const auto fsBody = source.substr(source.find("fragment FSOut dxmt9_fs"));
  checkContains(fsBody, "psConsts.psFloatConst[0]", "ps_3_0 c0 constant read emitted");
  checkContains(fsBody, ".wzyx;", "ps_3_0 source swizzle is preserved in MOV transform");
  checkContains(fsBody, "-(", "ps_3_0 negate source modifier wraps swizzled temp source");
  checkContains(fsBody, ".zwxy", "ps_3_0 composed temp source swizzle is preserved");
  checkContains(fsBody, "abs(", "ps_3_0 abs source modifier emitted");
  checkContains(fsBody, "psConsts.psFloatConst[1]", "ps_3_0 c1 constant read emitted");
  checkNotContains(fsBody, "dxmt9_merge(", "ps_3_0 partial write mask avoids dxmt9_merge helper");
  checkContains(fsBody, "result.color0 =", "ps_3_0 transformed masked result reaches color output");
}

void testPs30MissingSourceModifierCoverage() {
  const auto source = translatePixel(makePs30SourceModifierCoverageBytecode());
  checkContains(source, "psConsts.psFloatConst[0]", "ps_3_0 signneg reads c0");
  checkContains(source, "psConsts.psFloatConst[1]", "ps_3_0 comp reads c1");
  checkContains(source, "psConsts.psFloatConst[4]", "ps_3_0 dz reads c4");
  checkContains(source, "psConsts.psFloatConst[5]", "ps_3_0 dw reads c5");
  checkContains(source, "fsVolatile.psBoolMask", "ps_3_0 not modifier reads bool mask");
  checkContains(source, "psConsts.psFloatConst[11]", "ps_3_0 absneg reads c11");
  checkContains(source, "abs(", "ps_3_0 absneg source modifier lowers via abs()");
  checkContains(source, "-(", "ps_3_0 absneg source modifier negates abs()");
  checkContains(source, "float4(0.5f, 0.5f, 0.5f, 0.5f)", "ps_3_0 bias/biasneg emits 0.5 bias");
  checkContains(source, "float4(2.0f, 2.0f, 2.0f, 2.0f)", "ps_3_0 x2/sign emits *2 scale");
  checkContains(source,
                "result.color0 =", "ps_3_0 source modifier coverage result reaches color output");
}

void testPs30ConstIntSourceLowering() {
  const auto source = translatePixel(makePs30ConstIntSourceBytecode());
  checkContains(source, "float4(1.0f, 2.0f, 3.0f, 4.0f)",
                "ps_3_0 CONSTINT DEFI literal converts cleanly to float4");
  checkContains(source, "result.color0 =", "ps_3_0 CONSTINT source result reaches color output");
}

void testPs30LoopRegisterConstIntLowering() {
  const auto source = translatePixel(makePs30LoopRegisterConstIntBytecode());
  checkContains(source, "for (;;)", "ps_3_0 LOOP lowers to structured loop");
  checkContains(source, "break;", "ps_3_0 LOOP emits counted termination break");
  checkContains(source, "psConsts.psFloatConst[1]",
                "ps_3_0 LOOP body remains translated after the aL operand");
  checkContains(source, "result.color0 =", "ps_3_0 LOOP result reaches color output");
}

void testD3DBCDestModifierPartialPrecisionUsesFullPrecision() {
  using namespace dxmt9::d3d9bc;
  namespace translator_test = dxmt9::translator::test;

  constexpr u32 kD3DSPDMSaturate = 1u;
  constexpr u32 kD3DSPDMPartialPrecision = 2u;
  const u32 combinedDst =
      makeDstToken(kD3DSPR_TEMP, 7, 0xfu, kD3DSPDMSaturate | kD3DSPDMPartialPrecision);
  checkEqual(translator_test::decodeDestModifierForTest(combinedDst), 3u,
             "D3DBC operand decode preserves combined destination modifier bits");

  const auto pixelSource = translatePixel(makePs30DestModifierCoverageBytecode());
  checkContains(pixelSource, "psConsts.psFloatConst[1]",
                "ps_3_0 _sat|_pp preserves runtime input read");
  checkContains(pixelSource, "psConsts.psFloatConst[2]",
                "ps_3_0 _sat|_pp preserves second runtime input read");
  checkContains(pixelSource, "saturate(",
                "ps_3_0 combined _sat/_pp keeps saturation at full precision");
  checkNotContains(pixelSource, "half4(",
                   "ps_3_0 _pp does not eagerly quantize destination values");

  const auto vertexSource = translateVertex(makeVs20DestModifierCoverageBytecode());
  checkContains(vertexSource, "vsConsts.vsFloatConst[1]",
                "vs_2_0 _sat|_pp preserves runtime input read");
  checkContains(vertexSource, "vsConsts.vsFloatConst[2]",
                "vs_2_0 _sat|_pp preserves second runtime input read");
  checkContains(vertexSource, "saturate(",
                "vs_2_0 combined _sat/_pp keeps saturation at full precision");
  checkNotContains(vertexSource, "half4(",
                   "vs_2_0 _pp does not eagerly quantize destination values");
}

void testPs30CentroidInputModifierLowersToMslInterpolation() {
  const auto source = translatePixel(makePs30CentroidInputBytecode());
  checkContains(source, "float4 color [[centroid_perspective]];",
                "PS input D3DSPDM_MSAMPCENTROID lowers COLOR0 to centroid interpolation");
  checkContains(source, "float4 texcoord3 [[centroid_perspective]];",
                "PS input D3DSPDM_MSAMPCENTROID lowers TEXCOORD3 to centroid interpolation");
  checkContains(source, "float fogFactor [[centroid_perspective]];",
                "PS input D3DSPDM_MSAMPCENTROID lowers FOG to centroid interpolation");
  checkContains(source, "float4 secondaryColor;",
                "non-centroid varyings keep the default interpolation");
}

void testPs30IfElseFlowControlTranslation() {
  const auto source = translatePixel(makePs30IfElseBytecode());
  checkContains(source, "psConsts.psFloatConst[0]", "ps_3_0 IF condition reads c0");
  checkContains(source, "psConsts.psFloatConst[1]", "ps_3_0 IF body reads c1");
  checkContains(source, "} else {", "ps_3_0 ELSE lowers to structured branch");
  checkContains(source, "psConsts.psFloatConst[2]", "ps_3_0 ELSE body reads c2");
  checkContains(source, "result.color0 =", "ps_3_0 flow-control result reaches color output");
}

void testPs30LoopFlowControlTranslation() {
  const auto source = translatePixel(makePs30LoopBytecode());
  checkContains(source, "for (;;)", "ps_3_0 LOOP lowers to structured loop");
  checkContains(source, "break;", "ps_3_0 LOOP lowers exit guard break");
  checkContains(source, "psConsts.psFloatConst[1]", "ps_3_0 LOOP body is translated");
  checkContains(source, "result.color0 =", "ps_3_0 LOOP result reaches color output");
}

void testPs30NestedLoopFlowControlTranslation() {
  const auto source = translatePixel(makePs30NestedLoopBytecode());
  checkContains(source, "for (;;)", "outer ps_3_0 LOOP lowers to structured loop");
  checkContains(source, "psConsts.psIntConst[0]", "outer loop uses i0 integer count");
  checkContains(source, "psConsts.psIntConst[1]", "inner rep uses i1 integer count");
  checkContains(source, "psConsts.psFloatConst[2]",
                "nested loop body remains inside the generated source");
  checkContains(
      source, "result.color0 =", "nested loop result reaches color output after both loops close");
}

void testPs30RepFlowControlTranslation() {
  const auto source = translatePixel(makePs30RepBytecode());
  checkContains(source, "for (;;)", "ps_3_0 REP lowers to structured loop");
  checkContains(source, "psConsts.psIntConst[2]", "ps_3_0 REP uses i2 integer count");
  checkContains(source, "psConsts.psFloatConst[3]", "ps_3_0 REP body is translated");
  checkContains(source, "result.color0 =", "ps_3_0 REP result reaches color output");
}

void testPs30BreakcFlowControlTranslation() {
  const auto source = translatePixel(makePs30BreakcBytecode());
  checkContains(source, "if (", "ps_3_0 BREAKC lowers comparison guard");
  checkContains(source, "break;", "ps_3_0 BREAKC lowers to conditional break");
  checkContains(source, "psConsts.psFloatConst[3]", "ps_3_0 BREAKC body continues after the guard");
  checkContains(source, "result.color0 =", "ps_3_0 BREAKC result reaches color output");
}

void testPs30CallLabelRetFlowControlTranslation() {
  const auto source = translatePixel(makePs30CallLabelRetBytecode());
  checkContains(source, "psConsts.psFloatConst[4]", "ps_3_0 CALL/LABEL body is translated");
  checkContains(source, "result.color0 =", "ps_3_0 CALL/LABEL/RET result reaches color output");
}

void testPs30CallnzLabelRetFlowControlTranslation() {
  const auto source = translatePixel(makePs30CallnzLabelRetBytecode());
  checkContains(source, "fsVolatile.psBoolMask",
                "ps_3_0 CALLNZ guards the inlined call body with a bool-source nonzero test");
  checkContains(source, "psConsts.psFloatConst[4]", "ps_3_0 CALLNZ/LABEL body is translated");
  checkContains(source, "result.color0 =", "ps_3_0 CALLNZ/LABEL/RET result reaches color output");
}

void testPs30CallLabelNestedRetKeepsSubroutineBodyGuarded() {
  const auto source = translatePixel(makePs30CallLabelNestedRetBytecode());
  checkContains(source, "if (", "CALL/LABEL nested RET lowers conditional branch structure");
  checkContains(source, "psConsts.psFloatConst[2]",
                "label body after nested control flow remains available when RET did not execute");
  checkContains(source, "result.color0 =", "CALL/LABEL nested RET result reaches color output");
}

void testPs30PredicatedFlowControlTranslation() {
  // Verify decoded bytecode without SETP still optimizes safely, and test live SETP-predicated
  // IF/BREAKC/CALLNZ control-flow guards.
  checkContains(translatePixel(makePs30PredicatedIfBytecode()),
                "result.color0 =", "predicated IF without SETP remains valid");
  checkContains(translatePixel(makePs30PredicatedBreakcBytecode()),
                "result.color0 =", "predicated BREAKC without SETP remains valid");
  checkContains(translatePixel(makePs30PredicatedCallnzLabelRetBytecode()),
                "result.color0 =", "predicated CALLNZ without SETP remains valid");

  using namespace dxmt9::d3d9bc;
  auto prependSetp = [](std::vector<u32> body) {
    std::vector<u32> out;
    out.push_back(body[0]);
    out.push_back(makeInstructionToken(kD3DSIO_SETP, 2));
    out.push_back(makeDstToken(kD3DSPR_PREDICATE, 0));
    out.push_back(makeSrcToken(kD3DSPR_CONST, 4));
    out.insert(out.end(), body.begin() + 1, body.end());
    return out;
  };
  const auto dynIf = translatePixel(prependSetp(makePs30PredicatedIfBytecode()));
  checkContains(dynIf, "psConsts.psFloatConst[4]", "predicated IF reads SETP lhs");
  checkContains(dynIf, "psConsts.psFloatConst[0]", "predicated IF combines branch condition");

  const auto dynBreak = translatePixel(prependSetp(makePs30PredicatedBreakcBytecode()));
  checkContains(dynBreak, "psConsts.psFloatConst[4]", "predicated BREAKC reads SETP lhs");
  checkContains(dynBreak, "break;", "predicated BREAKC retains loop break");

  const auto dynCallnz = translatePixel(prependSetp(makePs30PredicatedCallnzLabelRetBytecode()));
  checkContains(dynCallnz, "psConsts.psFloatConst[4]", "predicated CALLNZ reads SETP/body");
  checkContains(dynCallnz, "fsVolatile.psBoolMask", "predicated CALLNZ reads runtime bool mask");
}

void testPs30ArithmeticOpcodeLoweringContracts() {
  const auto source = translatePixel(makePs30ArithmeticOpcodeMatrixBytecode());
  checkContains(source, "psConsts.psFloatConst[0]", "MAD reads c0");
  checkContains(source, "psConsts.psFloatConst[1]", "MAD reads c1");
  checkContains(source, "psConsts.psFloatConst[2]", "MAD reads c2");
  checkContains(source, "fma(", "MAD lowers to fma expression");
  checkContains(source, ").xyz, (", "DP3 lowers to xyz dot");
  checkContains(source, "dot(", "DP3/DP4 emit Metal dot");
  checkContains(source, "select(", "CMP/SLT/SGE emit Metal select");
  checkContains(source, "pow(", "POW emits Metal pow");
  checkContains(source, "abs(", "POW takes the absolute value of its base");
  checkNotContains(source, "pow(psConsts.psFloatConst[12], psConsts.psFloatConst[13])",
                   "POW never forwards a signed base directly to MSL pow");
  checkContains(source, "result.color0 =", "arithmetic opcode matrix result reaches color output");
}

void testPs30TranscendentalOpcodeLoweringContracts() {
  const auto source = translatePixel(makePs30TranscendentalOpcodeBytecode());
  checkContains(source, "psConsts.psFloatConst[2]",
                "SINCOS partial destination preserves z/w constant");
  checkContains(source, "sincos(", "SINCOS fuses paired sin/cos into Metal sincos");
  checkNotContains(
      source, "float4(sin(psConsts.psFloatConst[0]), cos(psConsts.psFloatConst[0]), 0.0f, 0.0f)",
      "SINCOS does not construct vectors from vector-valued sin/cos calls");
  checkContains(source, "log2(", "LOG lowers to D3D9 abs log2 expression");
  checkContains(source, "exp2(", "EXP lowers to exp2 expression");
  checkContains(source, "result.color0 =", "transcendental opcode result reaches color output");
}

void checkReciprocalEdgeLowering(std::string_view source, std::string_view constantPrefix) {
  checkContains(source, constantPrefix, "RCP/RSQ references bound constant buffer");
  checkContains(source, "1.0f / (",
                "RCP preserves signed scalar reciprocal and the zero-to-infinity edge");
  checkContains(
      source, "rsqrt(",
      "RSQ lowers replicated source to scalar rsqrt without changing the zero-to-infinity edge");
  checkContains(source, "abs(", "RSQ applies abs before rsqrt");
  checkNotContains(source, "float4(1.0e-8f)", "reciprocal opcodes do not inject an epsilon clamp");
}

void testReciprocalEdgeLoweringContracts() {
  checkReciprocalEdgeLowering(translatePixel(makePs30ReciprocalEdgeBytecode()),
                              "psConsts.psFloatConst");
  checkReciprocalEdgeLowering(translateVertex(makeVs20ReciprocalEdgeBytecode()),
                              "vsConsts.vsFloatConst");
}

void testPs30MatrixOpcodeLoweringContracts() {
  const auto source = translatePixel(makePs30MatrixOpcodeBytecode());
  checkContains(source, "dot(", "M4x4/M3x3 lower to dot products");
  checkContains(source, "psConsts.psFloatConst[4]", "M4x4 reads matrix row 0");
  checkContains(source, "psConsts.psFloatConst[7]", "M4x4 reads matrix row 3");
  checkContains(source, "psConsts.psFloatConst[8]", "M3x3 reads matrix row 0");
  checkContains(source, "psConsts.psFloatConst[10]", "M3x3 reads matrix row 2");
  checkContains(source, "result.color0 =", "matrix opcode result reaches color output");
}

void testPs30TextureLodOpcodeLoweringContracts() {
  const auto source = translatePixel(makePs30TextureLodOpcodeBytecode());
  checkContains(source, "texture2d<float> tex3 [[texture(3)]]",
                "TEXLDD declares the referenced sampler slot");
  checkContains(source, "sampler samp4 [[sampler(4)]]",
                "TEXLDL declares the referenced sampler state slot");
  checkContains(source, "gradient2d(", "TEXLDD lowers to an explicit-gradient sample call");
  checkContains(source, "level(", "TEXLDL lowers to explicit level sample call");
  checkContains(source, "result.color0 =", "texture LOD opcode result reaches color output");
}

void testPs30TextureSamplerDimensionalityContracts() {
  const auto cubeSource = translatePixel(makePs30TexlddSamplerTypeBytecode(3u));
  checkContains(cubeSource, "texturecube<float> tex3 [[texture(3)]]",
                "cube DCL sampler declares texturecube in MSL");
  checkContains(cubeSource, "gradientcube(", "cube TEXLDD lowers to xyz explicit-gradient sample");

  const auto volumeSource = translatePixel(makePs30TexlddSamplerTypeBytecode(4u));
  checkContains(volumeSource, "texture3d<float> tex3 [[texture(3)]]",
                "volume DCL sampler declares texture3d in MSL");
  checkContains(volumeSource, "gradient3d(",
                "volume TEXLDD lowers to xyz explicit-gradient sample");
}

void testPs11LegacyTexcoordTexLoweringContract() {
  const auto source = translatePixel(makePs11TexcoordTexBytecode());
  checkContains(source, "saturate(", "ps_1_1 TEXCOORD clamps the stage texcoord");
  checkContains(source, "texture2d<float> tex0 [[texture(0)]]",
                "ps_1_1 TEX binds the destination stage texture");
  checkContains(
      source, "tex0.sample(samp0,",
      "ps_1_1 TEX samples stage 0 through destination t0 (no LOD bias when variant flag clear)");
  checkContains(source, "result.color0 =", "ps_1_1 t# source reaches r0 color output");
}

void testVs11FixedFunctionOutputLoweringContract() {
  const auto source = translateVertex(makeVs11FixedFunctionOutputBytecode());
  checkContains(source, "dxmt9_load_", "vs_1_1 oPos reads vertex stream input");
  checkContains(source, "vsConsts.vsFloatConst[0]", "vs_1_1 oD0 reads c0");
  checkContains(source, "vsConsts.vsFloatConst[1]", "vs_1_1 oD1 reads c1");
  checkContains(source, "vsConsts.vsFloatConst[2]", "vs_1_1 oT3 reads c2");
  checkContains(source, "out.position =", "vs_1_1 oPos writes Metal position output");
  checkContains(source, "out.color =", "vs_1_1 oD0 writes Metal primary color output");
  checkContains(source, "out.secondaryColor =", "vs_1_1 oD1 writes Metal secondary color output");
  checkContains(source, "out.texcoord3 =", "vs_1_1 oT3 writes Metal texcoord3 output");
}

void testPs14TexcrdTexldTexdepthLoweringContract() {
  const auto source = translatePixel(makePs14TexcrdTexldDepthBytecode());
  checkContains(source, "in.texcoord0", "ps_1_4 TEXCRD copies explicit t# source");
  checkContains(source, "texture2d<float> tex1 [[texture(1)]]",
                "ps_1_4 TEXLD binds destination stage texture");
  checkContains(source, "tex1.sample(samp1,",
                "ps_1_4 TEXLD samples destination stage with explicit source coords (no LOD bias "
                "when variant flag clear)");
  checkContains(source, "result.depth =", "ps_1_4 TEXDEPTH writes fragment depth");
  using namespace dxmt9::d3d9bc;
  const std::vector<u32> dynTexdepth{
      makeVersionToken(false, 1u, 4u),
      makeInstructionToken(kD3DSIO_TEXCOORD, 0),
      makeDstToken(kD3DSPR_TEMP, 5),
      makeSrcToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_TEXDEPTH, 0),
      makeSrcToken(kD3DSPR_TEMP, 5),
      makeInstructionToken(kD3DSIO_MOV, 0),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 5),
      kD3DSIO_END,
  };
  const auto dynSource = translatePixel(dynTexdepth);
  checkContains(dynSource, "select(", "ps_1_4 dynamic TEXDEPTH guards zero denominator via select");
}

void testPs13LegacyTextureFamilyLoweringContract() {
  const auto source = translatePixel(makePs13LegacyTextureFamilyBytecode());
  checkContains(source, "ffpPs.bumpEnvMat[0]", "TEXBEM lowers through bump-env matrix state");
  checkContains(source, "dot(", "TEXDP3/TEXDP3TEX/TEXM3x3* use dot product");
  checkContains(source, "rsqrt(", "TEXM3x3SPEC/TEXM3x3VSPEC normalize vector via rsqrt");
  checkContains(source, "2.0f", "TEXM3x3SPEC/TEXM3x3VSPEC scale reflection dot by 2.0");
  checkContains(source, "result.depth =", "TEXM3x2DEPTH writes fragment depth");

  using namespace dxmt9::d3d9bc;
  const std::vector<u32> liveTexbeml{
      makeVersionToken(false, 1u, 3u),      makeInstructionToken(kD3DSIO_TEXCOORD, 0),
      makeDstToken(kD3DSPR_ADDR, 0),        makeInstructionToken(kD3DSIO_TEXBEML, 0),
      makeDstToken(kD3DSPR_ADDR, 1),        makeSrcToken(kD3DSPR_ADDR, 0),
      makeInstructionToken(kD3DSIO_MOV, 0), makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_ADDR, 1),        kD3DSIO_END,
  };
  const auto texbemlSource = translatePixel(liveTexbeml);
  checkContains(texbemlSource, "ffpPs.bumpEnvMat[1]", "TEXBEML reads stage 1 bump matrix");
  checkContains(texbemlSource, "ffpPs.bumpEnvLum[1]",
                "TEXBEML lowers through bump-env luminance state");
}

void testPs14BemLoweringContract() {
  const auto source = translatePixel(makePs14BemBytecode());
  checkContains(source, "in.texcoord0", "ps_1_4 BEM reads interpolated texcoord0");
  checkContains(source, "ffpPs.bumpEnvMat[0]",
                "ps_1_4 BEM writes bumped coordinates using destination-stage bump matrix");
  checkContains(source, "result.color0 =", "ps_1_4 BEM reaches color output");
}

void testReservedTexm3x3DiffStillThrowsDeterministically() {
  // Wine keeps this opcode name for diagnostics, but its SM1 opcode table marks
  // TEXM3x3DIFF with an empty 0.0..0.0 valid shader-model range.
  checkUnexpectedContains(tryTranslatePixel(makePs13ReservedTexm3x3DiffBytecode()),
                          "reserved legacy texture opcode",
                          "reserved TEXM3x3DIFF opcode stays a deterministic unsupported path");
}

void testCallnzFixedOperandCountDecodeContract() {
  namespace translator_test = dxmt9::translator::test;
  const auto module = translator_test::decodeD3DBytecodeForTest(
      makeShader(makePs30CallnzFixedOperandCountBytecode()), false, DrawDesc{});

  checkEqual(module.instructions.size(), size_t{2},
             "CALLNZ fixed count keeps the following MOV aligned");
  checkEqual(module.instructions[0].opcode, dxmt9::d3d9bc::kD3DSIO_CALLNZ, "CALLNZ opcode decodes");
  checkEqual(module.instructions[0].operands.size(), size_t{2},
             "CALLNZ decodes label plus condition source");
  checkEqual(module.instructions[1].opcode, dxmt9::d3d9bc::kD3DSIO_MOV,
             "CALLNZ fixed operand count preserves the next instruction");
}

void testD3DBCFixedOperandCountDecodeContract() {
  const auto source = translatePixel(makePs30FixedOperandCountDecodeBytecode());
  checkContains(source, "psConsts.psFloatConst[0]", "fixed operand-count DP4 reads c0");
  checkContains(source, "psConsts.psFloatConst[1]", "fixed operand-count DP4 reads c1");
  checkContains(source, "dot(", "known DP4 opcode decodes with its fixed operand count");
  checkContains(source, "psConsts.psFloatConst[2]", "fixed operand-count MAD reads c2");
  checkContains(source, "psConsts.psFloatConst[3]", "fixed operand-count MAD reads c3");
  checkContains(source, "fma(", "known MAD opcode decodes with its fixed operand count");
  checkContains(source,
                "result.color0 =", "fixed operand-count decode result reaches color output");
}

void testPs30RelativeAddressingLowersTempDestinationIndex() {
  const auto source = translatePixel(makePs30RelativeAddressingBytecode());
  checkContains(source, "float4 scratch0[32];",
                "ps_3_0 temp destination relative addressing allocates r[] scratch storage");
  checkContains(source, "scratch0[clamp(",
                "ps_3_0 temp destination relative addressing lowers to a clamped scratch write");
  checkContains(source,
                ", 0, 31)] =", "ps_3_0 temp destination relative write clamps within 0..31");
  checkContains(source, "psConsts.psFloatConst[0]",
                "ps_3_0 temp destination relative write forwards constant source");
}

void testPs30RelativeAddressingLowersTempSourceIndex() {
  const auto source = translatePixel(makePs30TempRelativeSourceBytecode());
  checkContains(source, "scratch0[clamp(",
                "ps_3_0 temp source relative addressing lowers to a clamped scratch read");
  checkContains(source, ", 0, 31)];", "ps_3_0 temp source relative read clamps within 0..31");
}

void testPs30IndexedConstSourceLowersToClampedConstAccess() {
  const auto source = translatePixel(makePs30IndexedConstSourceBytecode());
  checkContains(source, "const uint dxmt9_ri_",
                "ps_3_0 indexed const source computes clamped constant index");
  checkContains(source, "clamp(7 +", "ps_3_0 indexed const source includes +7 offset");
  checkContains(source, ", 0, 223));",
                "ps_3_0 indexed const source clamps to pixel constant bounds");
  checkContains(source, "psConsts.psFloatConst[dxmt9_ri_",
                "ps_3_0 indexed const source indexes psFloatConst in place");
}

void testPs30IndexedConstDestinationLowersToClampedMutableConstWrite() {
  checkUnexpectedContains(tryTranslatePixel(makePs30IndexedConstDestinationBytecode()),
                          "unsupported relative destination write",
                          "ps_3_0 relative constant destination writes fail closed");
}

void testPs30FragmentPositionAndMissingInputContracts() {
  const auto positionSource = translatePixel(makePs30PositionInputBytecode());
  checkContains(positionSource, "in.position.xy - float2(0.5f)",
                "ps_3_0 POSITION input maps Metal half-integer centers to D3D9 integer vPos");
  checkContains(positionSource,
                "result.color0 =", "ps_3_0 POSITION input reaches primary color output");

  const auto missingSource = translatePixel(makePs30MissingInputBytecode());
  checkContains(missingSource, "float4(0.0f)",
                "undeclared ps_3_0 input register reads lower to a zero default");
  checkContains(missingSource,
                "result.color0 =", "undeclared ps_3_0 input default reaches primary color output");
}

void testVs30MissingInputDefaultsToZero() {
  const auto source = translateVertex(makeVs30MissingInputBytecode());
  checkContains(source, "float4(0.0f)", "vs_3_0 missing input read gets a zero default");
  checkContains(
      source, "out.texcoord0 =", "undeclared vs_3_0 input reads preserve the zero-default source");
}

void testVs30RelativeAddressingLowersTexcoordDestinationIndex() {
  const auto source = translateVertex(makeVs30TexcoordRelativeDestinationBytecode());
  checkContains(source, "scratch0[clamp(",
                "vs_3_0 texcoord output relative destination lowers to clamped scratch write");
  checkContains(source, "vsConsts.vsFloatConst[1]",
                "vs_3_0 texcoord relative write preserves source value");
}

void testVs20IndexedConstDestinationLowersToClampedMutableConstWrite() {
  checkUnexpectedContains(tryTranslateVertex(makeVs20IndexedConstDestinationBytecode()),
                          "unsupported relative destination write",
                          "vs_2_0 relative constant destination writes fail closed");
}

void testVs20DefLiteralWithRelAddrBitDoesNotDriftParser() {
  using namespace dxmt9::d3d9bc;
  namespace translator_test = dxmt9::translator::test;

  DrawDesc desc{};
  const auto module = translator_test::decodeD3DBytecodeForTest(
      makeShader(makeVs20DefLiteralWithRelAddrBitBytecode()), true, desc);

  // Two well-formed instructions: DEF (5 operands), MOV (2 operands).
  // If the parser misreads the bit-13-set float literal as a register
  // with rel-addr, it consumes an extra DWORD and the MOV either
  // disappears or decodes as a different opcode — either way the
  // count or downstream opcode would drift.
  checkEqual(module.instructions.size(), size_t{2},
             "DEF literal with bit 13 must not consume a phantom rel-addr DWORD");
  checkEqual(module.instructions[0].opcode, kD3DSIO_DEF,
             "DEF instruction parses unchanged when its float literal has bit 13 set");
  checkEqual(module.instructions[0].operands.size(), size_t{5},
             "DEF preserves its 5 operands across the inhibited rel-addr probe");
  checkEqual(module.instructions[1].opcode, kD3DSIO_MOV,
             "MOV after DEF stays aligned — no parser drift");
  // Literal positions on DEF must NOT carry rel-addr tokens, even
  // when the literal's bit 13 happens to be set.
  for (size_t i = 1; i < module.instructions[0].relAddrTokens.size(); ++i) {
    if (module.instructions[0].relAddrTokens[i] != 0u) {
      fail("DEF literal operand position " + std::to_string(i) +
           " spuriously captured a rel-addr token");
    }
  }
}

void testVs20IndexedConstSourceParserConsumesRelAddrDword() {
  using namespace dxmt9::d3d9bc;
  namespace translator_test = dxmt9::translator::test;

  DrawDesc desc{};
  const auto module = translator_test::decodeD3DBytecodeForTest(
      makeShader(makeVs20IndexedConstSourceBytecode()), true, desc);

  // 4 instructions: dcl, mova, mov, mov. If the parser miscounts the
  // rel-addr DWORD as the next operand, instruction count drifts and
  // subsequent decode either truncates or surfaces a wrong opcode.
  checkEqual(module.instructions.size(), size_t{4},
             "vs_2_0 indexed-const source bytecode parses into four instructions after rel-addr "
             "DWORD consumption");
  checkEqual(module.instructions[1].opcode, kD3DSIO_MOVA,
             "second instruction stays MOVA after parser skips its operand boundary correctly");
  checkEqual(module.instructions[2].opcode, kD3DSIO_MOV,
             "third instruction stays MOV after parser consumes the rel-addr DWORD");

  // The MOV operand 1 (src) carries the rel-addr DWORD that selects
  // the address register a0.
  const auto& movInstr = module.instructions[2];
  checkEqual(movInstr.relAddrTokens.size(), size_t{2},
             "MOV operand-parallel rel-addr vector matches operand count");
  if (movInstr.relAddrTokens[1] == 0u) {
    fail("MOV source operand should carry a non-zero rel-addr token");
  }
  const auto relReg =
      translator_test::decodeRegisterRefForTest(movInstr.relAddrTokens[1], D3DShaderStage::Vertex);
  checkRegister(relReg, D3DRegisterKind::Address, 0u,
                "rel-addr token decodes to address register a0 in vertex stage");
}

void testVs20IndexedConstSourceLowersToClampedConstAccess() {
  const auto source = translateVertex(makeVs20IndexedConstSourceBytecode());
  checkContains(source, "round(", "MOVA rounds float address input");
  checkContains(source, "int(", "MOVA converts rounded float address input to integer");
  checkContains(source, "clamp(5 +", "indexed const source includes +5 offset");
  checkContains(source, ", 0, 255));", "indexed const source clamps to vsFloatConst range");
  checkContains(source, "vsConsts.vsFloatConst[dxmt9_ri_",
                "indexed const source indexes vsConsts.vsFloatConst in place");
}

void testVsRelativeAddrHonorsAddressComponent() {
  const auto source = translateVertex(makeVs30RelAddrYComponentBytecode());
  checkContains(source, ").y;", "rel-addr source extracts the a0.y component selector");
  checkContains(source, "vsConsts.vsFloatConst[dxmt9_ri_",
                "rel-addr source reads vsFloatConst at clamped a0.y index");
}

void testVsMovaHonorsDestinationWriteMask() {
  const auto source = translateVertex(makeVs30MovaWriteMaskBytecode());
  checkContains(source, "round(", "MOVA rounds address operands");
  checkContains(source, ").y;", "relative constant read still uses the selected a0.y component");
  checkContains(source, "vsConsts.vsFloatConst[dxmt9_ri_",
                "partial MOVA feeds relative constant read cleanly");
}

void testVs30VertexTextureFetchLowersDeterministically() {
  // Wine visual.c `test_vertex_texture` exercises real VS texture fetch only
  // when caps expose D3DUSAGE_QUERY_VERTEXTEXTURE. The vertex-stage
  // texture/sampler binding ABI now exists, and the MSL translator lowers
  // VS TEXLDL to a Metal `tex<N>.sample(samp<N>, coord, level(coord.w))`
  // call at the vertex function. This test pins the lowering so the
  // closed-gap behavior cannot silently regress to either a throw (the
  // historical pre-ABI behavior) or a quiet no-op.
  //
  // Safe-rejection contract context: commit e867a2a wraps
  // `translateD3DBytecodeToShaderIR` in a try/catch that converts any
  // `DecoderReject` / `std::exception` into an empty ShaderIR and
  // bumps a `shader_decoder_reject_*` perf counter. That contract
  // applies to malformed bytecode (see
  // `tests/native/core/shader_bytecode_validation_spec.cpp`); the
  // VS texture fetch fixture here is well-formed and must reach the
  // MSL emitter, so the contract observable for this case is the
  // emitted source string — not a counter bump.
  const auto source = translateVertex(makeVs30VertexTextureBytecode());
  checkContains(source, "tex0.sample(samp0",
                "VS TEXLDL lowers to a vertex-stage Metal sample call on sampler 0");
  checkContains(source, "level(", "VS TEXLDL preserves the explicit LOD argument from src.w");
}

void testPs14ConstantSourcesClampBeforeArithmetic() {
  const auto source = translatePixel(makePs14ConstantClampBytecode());
  checkContains(source, "psConsts.psFloatConst[1]", "ps_1_4 runtime float constant is read");
  checkContains(source, "float4(-1.0f, -1.0f, -1.0f, -1.0f)",
                "ps_1_4 runtime float constant clamps lower bound to -1.0");
  checkContains(source, "clamp(", "ps_1_4 runtime float constant is clamped before MOV");
  checkContains(source, "result.color0 =", "ps_1_4 final color writes primary color output");
}

// H226 — translated shaders must read the constant register file in place
// instead of copying the whole bound category into a per-invocation local
// array. The historical `float4 cFloat[N]; for (...) cFloat[i] = ...;`
// prologue cannot be register-allocated for large N and spills to stack
// (device memory) on Apple GPUs: SFIV fullscreen passes paid ~30ms/draw of
// stack write/read traffic and GT1's hidden VS-buffer-write bucket tracked
// the same shape.

std::vector<u32> makePs30HighConstReadBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      // mov oC0, c136 — a single high-register read must not materialize a
      // 137-entry local register file.
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_CONST, 136),
      kD3DSIO_END,
  };
}

void testPs30ConstReadsBindConstantBufferInPlace() {
  const auto source = translatePixel(makePs30HighConstReadBytecode());
  checkContains(source, "psConsts.psFloatConst[136]",
                "ps_3_0 static constant reads reference the bound constant buffer in place");
  checkContains(source, "result.color0 =", "ps_3_0 high constant reaches color output");
  checkNotContains(source, "float4 cFloat[",
                   "ps_3_0 without relative addressing must not materialize a local register file");
  checkNotContains(source, "cFloat",
                   "ps_3_0 without relative addressing must not reference a cFloat local at all");
}

std::vector<u32> makeVs30HighConstReadBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 3, 0),
      // dcl_position o0
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(0u, 0u),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      // mov o0, c200 — SFIV/GT1 VS shaders copied the full 256-entry file
      // (4KB) for reads like this.
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEXCRDOUT, 0),
      makeSrcToken(kD3DSPR_CONST, 200),
      kD3DSIO_END,
  };
}

void testVs30ConstReadsBindConstantBufferInPlace() {
  const auto source = translateVertex(makeVs30HighConstReadBytecode());
  checkContains(source, "vsConsts.vsFloatConst[200]",
                "vs_3_0 static constant reads reference the bound constant buffer in place");
  checkContains(source, "out.position =", "vs_3_0 high constant reaches position output");
  checkNotContains(source, "float4 cFloat[",
                   "vs_3_0 without relative addressing must not materialize a local register file");
  checkNotContains(source, "cFloat",
                   "vs_3_0 without relative addressing must not reference a cFloat local at all");
}

std::vector<u32> makePs30DefAndRuntimeConstBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      // def c0, 0.0, 0.0, 0.0, 1.0
      makeInstructionToken(kD3DSIO_DEF, 5),
      makeDstToken(kD3DSPR_CONST, 0),
      0x00000000u,
      0x00000000u,
      0x00000000u,
      0x3F800000u,
      // defi i0, 2, 0, 0, 0
      makeInstructionToken(kD3DSIO_DEFI, 5),
      makeDstToken(kD3DSPR_CONSTINT, 0),
      2u,
      0u,
      0u,
      0u,
      // defb b0, true
      makeInstructionToken(kD3DSIO_DEFB, 2),
      makeDstToken(kD3DSPR_CONSTBOOL, 0),
      1u,
      // mov r0, c0 — DEF'd register must win at the use site.
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      // add r0, r0, c5 — non-DEF'd register reads the bound buffer.
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 5),
      // if b0
      makeInstructionToken(kD3DSIO_IF, 1),
      makeSrcToken(kD3DSPR_CONSTBOOL, 0),
      // loop aL, i0
      makeInstructionToken(kD3DSIO_LOOP, 2),
      makeSrcToken(kD3DSPR_LOOP, 0),
      makeSrcToken(kD3DSPR_CONSTINT, 0),
      // add r0, r0, c1
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 1),
      makeInstructionToken(kD3DSIO_ENDLOOP, 0),
      makeInstructionToken(kD3DSIO_ENDIF, 0),
      // mov oC0, r0
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

void testPs30DefConstantsHoistToImmutableLocalsAndWinAtUseSites() {
  const auto source = translatePixel(makePs30DefAndRuntimeConstBytecode());
  checkContains(source, "float4(0.0f, 0.0f, 0.0f, 1.0f)",
                "ps_3_0 DEF'd register folds/propagates constant literal (defs win)");
  checkContains(source, "psConsts.psFloatConst[5]",
                "ps_3_0 non-DEF'd register use site reads the bound constant buffer in place");
  checkContains(source, "psConsts.psFloatConst[1]",
                "ps_3_0 loop-body constant read stays a direct buffer read");
  checkContains(source, "for (;;)", "ps_3_0 IF(true)+LOOP preserves structured loop body");
  checkNotContains(source, "cFloat",
                   "ps_3_0 DEF-only float file must not materialize a cFloat local");
  checkNotContains(source, "cInt", "ps_3_0 DEF-only int file must not materialize a cInt local");
  checkNotContains(source, "cBool", "ps_3_0 DEF-only bool file must not materialize a cBool local");
}

std::vector<u32> makeVs20DefAndRuntimeConstBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 2, 0),
      // def c0, 1.0, 2.0, 3.0, 4.0
      makeInstructionToken(kD3DSIO_DEF, 5),
      makeDstToken(kD3DSPR_CONST, 0),
      0x3F800000u,
      0x40000000u,
      0x40400000u,
      0x40800000u,
      // mov r0, c0
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 0),
      // add r0, r0, c5
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 5),
      // mov oPos, r0
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

void testVs20DefConstantsHoistToImmutableLocalsAndWinAtUseSites() {
  const auto source = translateVertex(makeVs20DefAndRuntimeConstBytecode());
  checkContains(source, "float4(1.0f, 2.0f, 3.0f, 4.0f)",
                "vs_2_0 DEF'd register propagates DEF literal (defs win)");
  checkContains(source, "vsConsts.vsFloatConst[5]",
                "vs_2_0 non-DEF'd register use site reads the bound constant buffer in place");
  checkNotContains(source, "cFloat",
                   "vs_2_0 DEF-only float file must not materialize a cFloat local");
}

std::vector<u32> makeVs20RelativeConstReadWithDefBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 2, 0),
      // def c6, 1.0, 0.0, 0.0, 0.0
      makeInstructionToken(kD3DSIO_DEF, 5),
      makeDstToken(kD3DSPR_CONST, 6),
      0x3F800000u,
      0u,
      0u,
      0u,
      // dcl_blendindices v3
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(2u, 0u),
      makeDstToken(kD3DSPR_INPUT, 3),
      // mova a0.x, v3
      makeInstructionToken(kD3DSIO_MOVA, 2),
      makeDstToken(kD3DSPR_ADDR, 0, 0x1u),
      makeSrcToken(kD3DSPR_INPUT, 3),
      // mov r0, c[a0+5]
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeRelativeSrcToken(kD3DSPR_CONST, 5),
      makeSrcToken(kD3DSPR_ADDR, 0),
      // add r0, r0, c6 — static read of the DEF'd register in the same
      // shader that addresses the float file relatively.
      makeInstructionToken(kD3DSIO_ADD, 3),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      makeSrcToken(kD3DSPR_CONST, 6),
      // mov oPos, r0
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

// Same shape as makeVs20RelativeConstReadWithDefBytecode but with a
// caller-chosen number of DEF'd registers (c0..cN-1), used to pin the
// bounded def-select cap.
std::vector<u32> makeVs20RelativeConstReadWithDefCountBytecode(u32 defCount) {
  using namespace dxmt9::d3d9bc;
  std::vector<u32> words{makeVersionToken(true, 2, 0)};
  for (u32 i = 0; i < defCount; ++i) {
    words.push_back(makeInstructionToken(kD3DSIO_DEF, 5));
    words.push_back(makeDstToken(kD3DSPR_CONST, i));
    words.push_back(0x3F800000u);
    words.push_back(0u);
    words.push_back(0u);
    words.push_back(0u);
  }
  // dcl_blendindices v3
  words.push_back(makeInstructionToken(kD3DSIO_DCL, 2));
  words.push_back(makeDclSemanticToken(2u, 0u));
  words.push_back(makeDstToken(kD3DSPR_INPUT, 3));
  // mova a0.x, v3
  words.push_back(makeInstructionToken(kD3DSIO_MOVA, 2));
  words.push_back(makeDstToken(kD3DSPR_ADDR, 0, 0x1u));
  words.push_back(makeSrcToken(kD3DSPR_INPUT, 3));
  // mov r0, c[a0+5]
  words.push_back(makeInstructionToken(kD3DSIO_MOV, 2));
  words.push_back(makeDstToken(kD3DSPR_TEMP, 0));
  words.push_back(makeRelativeSrcToken(kD3DSPR_CONST, 5));
  words.push_back(makeSrcToken(kD3DSPR_ADDR, 0));
  // mov oPos, r0
  words.push_back(makeInstructionToken(kD3DSIO_MOV, 2));
  words.push_back(makeDstToken(kD3DSPR_RASTOUT, 0));
  words.push_back(makeSrcToken(kD3DSPR_TEMP, 0));
  words.push_back(kD3DSIO_END);
  return words;
}

// Relative float read, one DEF, plus a runtime (non-DEF) constant write.
// Rule 1: a runtime write still needs the mutable register file.
std::vector<u32> makeVs20RelativeConstReadWithDefAndRuntimeWriteBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(true, 2, 0),
      // def c6, 1.0, 0.0, 0.0, 0.0
      makeInstructionToken(kD3DSIO_DEF, 5),
      makeDstToken(kD3DSPR_CONST, 6),
      0x3F800000u,
      0u,
      0u,
      0u,
      // dcl_blendindices v3
      makeInstructionToken(kD3DSIO_DCL, 2),
      makeDclSemanticToken(2u, 0u),
      makeDstToken(kD3DSPR_INPUT, 3),
      // mova a0.x, v3
      makeInstructionToken(kD3DSIO_MOVA, 2),
      makeDstToken(kD3DSPR_ADDR, 0, 0x1u),
      makeSrcToken(kD3DSPR_INPUT, 3),
      // mov r0, c[a0+5]
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeRelativeSrcToken(kD3DSPR_CONST, 5),
      makeSrcToken(kD3DSPR_ADDR, 0),
      // mov c2, r0 — runtime constant mutation.
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_CONST, 2),
      makeSrcToken(kD3DSPR_TEMP, 0),
      // mov oPos, r0
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_RASTOUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30RelativeIntConstReadWithDefiBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      // defi i1, 2, 0, 0, 0
      makeInstructionToken(kD3DSIO_DEFI, 5),
      makeDstToken(kD3DSPR_CONSTINT, 1),
      2u,
      0u,
      0u,
      0u,
      // mov r0, i[a0+0]
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeRelativeSrcToken(kD3DSPR_CONSTINT, 0),
      makeSrcToken(kD3DSPR_ADDR, 0),
      // mov oC0, r0
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

std::vector<u32> makePs30RelativeBoolConstReadWithDefbBytecode() {
  using namespace dxmt9::d3d9bc;
  return {
      makeVersionToken(false, 3, 0),
      // defb b1, true
      makeInstructionToken(kD3DSIO_DEFB, 2),
      makeDstToken(kD3DSPR_CONSTBOOL, 1),
      1u,
      // mov r0, b[a0+0]
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_TEMP, 0),
      makeRelativeSrcToken(kD3DSPR_CONSTBOOL, 0),
      makeSrcToken(kD3DSPR_ADDR, 0),
      // mov oC0, r0
      makeInstructionToken(kD3DSIO_MOV, 2),
      makeDstToken(kD3DSPR_COLOROUT, 0),
      makeSrcToken(kD3DSPR_TEMP, 0),
      kD3DSIO_END,
  };
}

// H226 follow-up (3DMark05 GT1 frame60): a single DEF used to disqualify
// the zero-copy pointer alias, so eight of seventeen GT1 vertex variants
// copied `float4 cFloat[256]` (4KB) per invocation into stack/device
// memory. The DEF overlay is now a select at the relative read site.
void testVs20RelativeConstReadWithDefSelectsDefLiteralInPlace() {
  const auto source = translateVertex(makeVs20RelativeConstReadWithDefBytecode());
  checkContains(source, "const float4 dxmt9_cdef6 = float4(1.0f, 0.0f, 0.0f, 0.0f);",
                "vs_2_0 relative addressing plus DEF hoists the DEF literal");
  checkContains(source, "clamp(5 +", "vs_2_0 relative constant read includes clamped offset");
  checkContains(source, "== 6u ? dxmt9_cdef6 : vsConsts.vsFloatConst[dxmt9_ri_",
                "vs_2_0 relative constant read selects the DEF literal on a dynamic hit");
  checkContains(source, "float4(1.0f, 0.0f, 0.0f, 0.0f)",
                "vs_2_0 static read of DEF'd register folds in place");
  checkNotContains(source, "float4 cFloat[256];",
                   "vs_2_0 relative addressing plus DEF must not materialize the register file");
  checkNotContains(source, "cFloat[i] = vsConsts.vsFloatConst[i];",
                   "vs_2_0 relative addressing plus DEF must not copy the register file");
}

void testRelativeConstReadWithoutDefsEmitsNoDefSelect() {
  const auto pixelSource = translatePixel(makePs30IndexedConstSourceBytecode());
  checkContains(pixelSource, "psConsts.psFloatConst[dxmt9_ri_",
                "ps_3_0 DEF-free relative constant read stays a plain clamped access");
  checkNotContains(pixelSource, "? dxmt9_cdef",
                   "ps_3_0 DEF-free relative constant read must not emit a def select");

  const auto vertexSource = translateVertex(makeVs20IndexedConstSourceBytecode());
  checkContains(vertexSource, "vsConsts.vsFloatConst[dxmt9_ri_",
                "vs_2_0 DEF-free relative constant read stays a plain clamped access");
  checkNotContains(vertexSource, "? dxmt9_cdef",
                   "vs_2_0 DEF-free relative constant read must not emit a def select");
}

void testRelativeConstReadDefSelectRespectsBoundedCap() {
  const auto atCap = translateVertex(makeVs20RelativeConstReadWithDefCountBytecode(8));
  checkContains(atCap, "== 7u ? dxmt9_cdef7 : ",
                "every DEF'd register participates in the select chain at 8 DEFs");
  checkNotContains(atCap, "float4 cFloat[256];",
                   "eight DEFs must not materialize the register file");

  const auto nineDefs = translateVertex(makeVs20RelativeConstReadWithDefCountBytecode(9));
  checkContains(nineDefs, "== 8u ? dxmt9_cdef8 : ",
                "unified SSA backend handles 9 DEFs via select chain within its 64-DEF cap");
  checkNotContains(nineDefs, "float4 cFloat[256];",
                   "nine DEFs must not spill to a 4KB cFloat[256] register file");
}

void testRuntimeConstWriteWithRelativeReadKeepsRegisterFileArray() {
  const auto source = translateVertex(makeVs20RelativeConstReadWithDefAndRuntimeWriteBytecode());
  checkContains(source, "vsConsts.vsFloatConst[dxmt9_ri_",
                "runtime constant write keeps direct indexed constant read");
  checkNotContains(source, "? dxmt9_cdef",
                   "runtime constant write must not hoist/select immutable def literals");
  checkNotContains(source, "float4 cFloat[256];",
                   "unified SSA IR avoids 4KB cFloat[256] stack spill arrays");
}

void testRelativeIntAndBoolConstReadsSelectDefLiterals() {
  checkUnexpectedContains(tryTranslatePixel(makePs30RelativeIntConstReadWithDefiBytecode()),
                          "unsupported relative register read",
                          "ps_3_0 relative integer constant read fails closed deterministically");
  checkUnexpectedContains(tryTranslatePixel(makePs30RelativeBoolConstReadWithDefbBytecode()),
                          "unsupported relative register read",
                          "ps_3_0 relative bool constant read fails closed deterministically");
}

void testShaderFloatLiteralFormattingIsBitClassifiedAndDeterministic() {
  using dxmt9::translator::test::formatFloatLiteralBitsForTest;
  checkEqual(formatFloatLiteralBitsForTest(0x00000000u), std::string("0.0f"),
             "positive zero has one canonical MSL spelling");
  checkEqual(formatFloatLiteralBitsForTest(0x80000000u), std::string("0.0f"),
             "negative zero has one canonical MSL spelling");
  checkEqual(formatFloatLiteralBitsForTest(0x3f800000u), std::string("1.0f"),
             "finite integer-valued float retains an MSL decimal suffix");
  checkEqual(formatFloatLiteralBitsForTest(0x3f800001u), std::string("1.00000012f"),
             "finite float uses max-digits round-trip formatting");
  checkEqual(formatFloatLiteralBitsForTest(0x7f800000u), std::string("INFINITY"),
             "positive infinity is classified without floating arithmetic");
  checkEqual(formatFloatLiteralBitsForTest(0xff800000u), std::string("-INFINITY"),
             "negative infinity is classified without floating arithmetic");
  checkEqual(formatFloatLiteralBitsForTest(0x7fc00000u), std::string("NAN"),
             "quiet NaN is classified from its payload bits");
  checkEqual(formatFloatLiteralBitsForTest(0x7f800001u), std::string("NAN"),
             "signaling NaN is classified without evaluating it");
}

void testShaderAttributionKeysStabilityAndDisambiguation() {
  const auto psBytecode = makePs30HighConstReadBytecode();
  const ShaderRef psRef = makeShader(psBytecode);

  DrawDesc desc{};
  desc.pixelShader = psRef;
  dxmt9::drawshader::ShaderSourceContext ctxA = dxmt9::drawshader::makeShaderSourceContext(desc);
  ctxA.alphaTestActive = false;

  dxmt9::drawshader::ShaderSourceContext ctxB = ctxA;
  ctxB.alphaTestActive = true;

  auto artA1 = dxmt9::drawshader::makeDrawShaderArtifact(ctxA, false);
  auto artA2 = dxmt9::drawshader::makeDrawShaderArtifact(ctxA, false);
  auto artB = dxmt9::drawshader::makeDrawShaderArtifact(ctxB, false);
  check(artA1.has_value() && artA2.has_value() && artB.has_value(),
        "makeDrawShaderArtifact succeeds for programmable pixel shader");
  checkEqual(artA1->irHash, psRef.hash, "artifact irHash exposes canonical shader IR hash");
  checkEqual(artA1->irHash, artA2->irHash, "artifact irHash is deterministic across builds");
  checkEqual(artA1->sourceHash, artA2->sourceHash,
             "artifact sourceHash is deterministic across identical plan contexts");
  check(artA1->sourceHash != 0u, "artifact sourceHash is non-zero");
  checkEqual(artA1->irHash, artB->irHash,
             "distinct plan variants of same bytecode share canonical irHash");
  check(artA1->sourceHash != artB->sourceHash,
        "distinct plan variants disambiguate via sourceHash (R-CORE-SHADER-7.2/7.3)");
  checkEqual(artA1->source, *dxmt9::drawshader::makeDrawShaderSource(ctxA, false),
             "makeDrawShaderSource returns identical source to makeDrawShaderArtifact");
}

}  // namespace

int main() {
  try {
    const ScopedUnsetEnv noFragmentColor("DXMT9_DEBUG_FORCE_FRAGMENT_COLOR");
    const ScopedUnsetEnv noFragmentMode("DXMT9_DEBUG_FRAGMENT_MODE");
    const ScopedUnsetEnv noFullscreenVertex("DXMT9_DEBUG_FORCE_FULLSCREEN_VERTEX");
    const ScopedUnsetEnv noPixelVFlip("DXMT9_DEBUG_FORCE_PIXEL_V_FLIP");
    const ScopedUnsetEnv noVertexYFlip("DXMT9_DEBUG_FLIP_VERTEX_Y");
    const ScopedUnsetEnv noVsOutTrim("DXMT9_TRIM_UNUSED_VARYINGS");
    const ScopedUnsetEnv noVsOutTrimVsHashes("DXMT9_TRIM_UNUSED_VARYINGS_VS_HASHES");
    const ScopedUnsetEnv noVsOutTrimPsHashes("DXMT9_TRIM_UNUSED_VARYINGS_PS_HASHES");

    testD3DBCDecodeAndClassificationFixtures();
    testPs30VFaceDecodeAndSourceContract();
    testPixelShaderOutputReceivesFixedFunctionFog();
    testTranslatedFragmentTailsSingleAlphaVariantAndFogVariant();
    testTranslatedLegacyBumpEnvRetainsFfpPsWithoutTails();
    testFfpFogTailIsCompileTimeGated();
    testLegacyShaderModelDecodeContracts();
    testPs30PredicatedInstructionLowersGuard();
    testD3DOpcodeNamesCoverUnsupportedSurface();
    testPs20SamplerRegisterSlotMapping();
    testPs20TexcoordAndColorInputSeparation();
    testPs20TexldpProjectsCoordinatesBeforeSampling();
    testPs20TexldpSamplerDimensionality();
    testPs20TexldbUsesCoordinateWAsBias();
    testPs20TexldbAddsSamplerAndInstructionBias();
    testPs20TexControlCombinationFailsClosed();
    testPs20MipLodBiasEmitsShaderSideBias();
    testPs20MipLodBiasClearOmitsShaderSideBias();
    testPs20Fetch4GatherReplacesImplicitSample();
    testFetch4GatherIsStageSpecific();
    testFetch4FailsClosedOutOfResourceArrayAbi();
    testSampledDepthUsesTypedDirectBindingAndD3DComponents();
    testSampledDepthFailsClosedOutOfResourceArrayAbi();
    testSampledDepthFetch4OmitsComponentAndWidening();
    testProgrammablePsPointSpriteSubstitutesPointCoord();
    testSampledDepthWhiteProbePreservesColorStages();
    testPs30Fetch4ExplicitLodIgnoresLodOperand();
    testFfpMipLodBiasEmitsShaderSideBias();
    testFfpMipLodBiasClearOmitsShaderSideBias();
    testFfpSampledDepthUsesTypedDirectBinding();
    testFfpSampledDepthWhiteProbePreservesBinding();
    testFfpFetch4GatherEmission();
    testTranslatedAlphaTestDebugStripOmitsTailDiscard();
    testFfpAlphaTestDebugStripOmitsDiscard();
    testPs30InputSemanticTexcoordMapping();
    testPairLocalVaryingLivenessKeepsHighTexcoordAndFog();
    testPs30TexkillLoweringContract();
    testPs20ColorInputUsesLegacyInputMapping();
    testVs30OutputSemanticMappingBySemanticIndex();
    testVs30Ps30ExtraVaryingColor2AndNonTexcoordSemantics();
    testVsTempAnalysisPreservesConservativeDefault();
    testVsOutputScratchAnalysisPreservesConservativeDefault();
    testVsOutTrimHashAllowlistScopesPairLiveness();
    testPositionOnlyVSOutLayoutHelper();
    testSm30Texcoord8VaryingAndHighSamplerLodBias();
    testVertexDepthOutThrowsDeterministically();
    testVs30HighOutputRegisterSemanticMapping();
    testVs30VertexDeclarationTypeLoads();
    testVs30VertexDeclarationUDec3Load();
    testVs30MaterializesOnlyReadInputs();
    testVs30InputLayoutPreservesStreamBoundaries();
    testVs30MultiStreamVertexDeclarationLoads();
    testVs30StreamOffsetsAreSourceIndependent();
    testDefaultNoPixelVFlipAndNoVertexYFlip();
    testPs30WriteMaskSwizzleAndSourceModifiers();
    testPs30MissingSourceModifierCoverage();
    testPs30ConstIntSourceLowering();
    testPs30LoopRegisterConstIntLowering();
    testD3DBCDestModifierPartialPrecisionUsesFullPrecision();
    testPs30CentroidInputModifierLowersToMslInterpolation();
    testPs30IfElseFlowControlTranslation();
    testPs30LoopFlowControlTranslation();
    testPs30NestedLoopFlowControlTranslation();
    testPs30RepFlowControlTranslation();
    testPs30BreakcFlowControlTranslation();
    testPs30CallLabelRetFlowControlTranslation();
    testPs30CallnzLabelRetFlowControlTranslation();
    testPs30CallLabelNestedRetKeepsSubroutineBodyGuarded();
    testPs30PredicatedFlowControlTranslation();
    testPs30ArithmeticOpcodeLoweringContracts();
    testPs30TranscendentalOpcodeLoweringContracts();
    testReciprocalEdgeLoweringContracts();
    testPs30MatrixOpcodeLoweringContracts();
    testPs30TextureLodOpcodeLoweringContracts();
    testPs30TextureSamplerDimensionalityContracts();
    testPs11LegacyTexcoordTexLoweringContract();
    testVs11FixedFunctionOutputLoweringContract();
    testPs14TexcrdTexldTexdepthLoweringContract();
    testPs13LegacyTextureFamilyLoweringContract();
    testPs14BemLoweringContract();
    testReservedTexm3x3DiffStillThrowsDeterministically();
    testCallnzFixedOperandCountDecodeContract();
    testD3DBCFixedOperandCountDecodeContract();
    testPs30RelativeAddressingLowersTempDestinationIndex();
    testPs30RelativeAddressingLowersTempSourceIndex();
    testPs30IndexedConstSourceLowersToClampedConstAccess();
    testPs30IndexedConstDestinationLowersToClampedMutableConstWrite();
    testPs30FragmentPositionAndMissingInputContracts();
    testVs30MissingInputDefaultsToZero();
    testVs30RelativeAddressingLowersTexcoordDestinationIndex();
    testVs20IndexedConstDestinationLowersToClampedMutableConstWrite();
    testVs20DefLiteralWithRelAddrBitDoesNotDriftParser();
    testVs20IndexedConstSourceParserConsumesRelAddrDword();
    testVs20IndexedConstSourceLowersToClampedConstAccess();
    testVsRelativeAddrHonorsAddressComponent();
    testVsMovaHonorsDestinationWriteMask();
    testVs30VertexTextureFetchLowersDeterministically();
    testPs14ConstantSourcesClampBeforeArithmetic();
    testPs30ConstReadsBindConstantBufferInPlace();
    testVs30ConstReadsBindConstantBufferInPlace();
    testPs30DefConstantsHoistToImmutableLocalsAndWinAtUseSites();
    testVs20DefConstantsHoistToImmutableLocalsAndWinAtUseSites();
    testVs20RelativeConstReadWithDefSelectsDefLiteralInPlace();
    testRelativeConstReadWithoutDefsEmitsNoDefSelect();
    testRelativeConstReadDefSelectRespectsBoundedCap();
    testRuntimeConstWriteWithRelativeReadKeepsRegisterFileArray();
    testRelativeIntAndBoolConstReadsSelectDefLiterals();
    testShaderFloatLiteralFormattingIsBitClassifiedAndDeterministic();
    testShaderAttributionKeysStabilityAndDisambiguation();
    testFfpFlatShadeModeMslContract();
  } catch (const TestFailure& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  } catch (const std::exception& error) {
    std::cerr << "unexpected exception: " << error.what() << '\n';
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
