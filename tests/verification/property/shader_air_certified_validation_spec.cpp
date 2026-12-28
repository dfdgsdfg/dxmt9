// End-to-end certified translation validation spec (`F-SHADER-3.1`..`3.4`).
// Pipes real D3DBC SM1/SM2/SM3 VS & PS shaders through the full production
// pipeline (`decodeD3D9Bytecode -> lowerD3dbcToSsaIr -> optimizeSsaIr ->
// [Standalone / RuntimeDirect+lowerRuntimeAbi] -> emitSsaIrToMetallibWithTrace`)
// and validates every pre-bitstream `TRACE_V1` certificate against the Lean 4
// executable validator (`dxmt9-shader-air-validator`), plus >= 7 programmatic
// mutations verifying fail-closed `REJECT`.

#include "dxmt9/core.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/air/dxmt9_shader_air_validator_client.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace dxmt9::air;
using namespace dxmt9::core;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::drawshader;
using namespace dxmt9::ir;

[[noreturn]] void fail(const std::string& msg) {
  std::fprintf(stderr, "shader_air_certified_validation_spec FAILED: %s\n", msg.c_str());
  std::exit(1);
}

void check(bool cond, const std::string& msg) {
  if (!cond) {
    fail(msg);
  }
}

struct ScopedEnvVar {
  std::string name;
  bool hadValue = false;
  std::string oldValue;

  explicit ScopedEnvVar(const char* envName) : name(envName) {
    if (const char* cur = std::getenv(envName)) {
      hadValue = true;
      oldValue = cur;
    }
  }
  ~ScopedEnvVar() {
    if (hadValue) {
      ::setenv(name.c_str(), oldValue.c_str(), 1);
    } else {
      ::unsetenv(name.c_str());
    }
  }
  ScopedEnvVar(const ScopedEnvVar&) = delete;
  ScopedEnvVar& operator=(const ScopedEnvVar&) = delete;
};

// D3DBC encoding helpers.
constexpr u32 kCmpGt = 1u;
constexpr u32 kCmpEq = 2u;
constexpr u32 kCmpGe = 3u;
constexpr u32 kCmpLt = 4u;
constexpr u32 kCmpNe = 5u;
constexpr u32 kCmpLe = 6u;

constexpr u32 kUsagePos = 0u;
constexpr u32 kUsageNormal = 3u;
constexpr u32 kUsageTexcoord = 5u;
constexpr u32 kUsageColor = 10u;

u32 encodeRegType(u32 regType) {
  return ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11);
}

u32 verTok(bool vertex, u32 major, u32 minor) {
  return ((vertex ? 0xfffeu : 0xffffu) << 16) | ((major & 0xffu) << 8) | (minor & 0xffu);
}

u32 opTok(u32 opcode, u32 operandCount, u32 controls = 0u) {
  return (opcode & 0xffffu) | ((operandCount & 0xfu) << 24) | ((controls & 0xffu) << 16);
}

u32 dstTok(u32 regType, u32 index, u32 writeMask = 0xfu, u32 modifier = 0u) {
  return (1u << 31) | encodeRegType(regType) | ((modifier & 0xfu) << 20) |
         ((writeMask & 0xfu) << 16) | (index & 0x7ffu);
}

u32 dstRelTok(u32 regType, u32 index, u32 writeMask = 0xfu) {
  return dstTok(regType, index, writeMask) | (1u << 13);
}

u32 srcTok(u32 regType, u32 index, u32 swizzle = 0xe4u, u32 modifier = 0u) {
  return (1u << 31) | encodeRegType(regType) | ((modifier & 0xfu) << 24) |
         ((swizzle & 0xffu) << 16) | (index & 0x7ffu);
}

u32 srcRelTok(u32 regType, u32 index, u32 swizzle = 0xe4u) {
  return srcTok(regType, index, swizzle) | (1u << 13);
}

u32 swz(u8 x, u8 y, u8 z, u8 w) {
  return static_cast<u32>(x & 3u) | (static_cast<u32>(y & 3u) << 2) |
         (static_cast<u32>(z & 3u) << 4) | (static_cast<u32>(w & 3u) << 6);
}

u32 dclTok(u32 usage, u32 usageIndex, bool sampler = false, u32 texType = 2u) {
  if (sampler) {
    return (1u << 31) | (texType << 27);
  }
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16);
}

void pushDef(std::vector<u32>& w, u32 idx, float x, float y, float z, float ww) {
  w.push_back(opTok(kD3DSIO_DEF, 5u));
  w.push_back(dstTok(kD3DSPR_CONST, idx));
  w.push_back(std::bit_cast<u32>(x));
  w.push_back(std::bit_cast<u32>(y));
  w.push_back(std::bit_cast<u32>(z));
  w.push_back(std::bit_cast<u32>(ww));
}

void pushDefi(std::vector<u32>& w, u32 idx, int32_t x, int32_t y, int32_t z, int32_t ww) {
  w.push_back(opTok(kD3DSIO_DEFI, 5u));
  w.push_back(dstTok(kD3DSPR_CONSTINT, idx));
  w.push_back(std::bit_cast<u32>(x));
  w.push_back(std::bit_cast<u32>(y));
  w.push_back(std::bit_cast<u32>(z));
  w.push_back(std::bit_cast<u32>(ww));
}

void pushDefb(std::vector<u32>& w, u32 idx, bool b) {
  w.push_back(opTok(kD3DSIO_DEFB, 2u));
  w.push_back(dstTok(kD3DSPR_CONSTBOOL, idx));
  w.push_back(b ? 1u : 0u);
}

ShaderRef makeShaderRef(std::uint64_t hash, const std::vector<u32>& words) {
  ShaderBytecode code;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  const auto* last = reinterpret_cast<const u8*>(words.data() + words.size());
  code.bytes.assign(first, last);
  code.hash = hash;
  return ShaderRef::makeBytecode(hash, std::move(code));
}

struct ShaderCase {
  std::string name;
  bool vertex = false;
  std::vector<u32> words;
  AirEmitOptions emitOpts{};
  bool useRuntimeAbi = false;
  ShaderSourceContext abiCtx{};
};

std::string formatVerdict(const AirValidatorVerdict& v) {
  return v.valid ? std::string("VALID") : ("REJECT " + v.reason);
}

std::string compileAndValidate(AirValidatorClient& validator, const ShaderCase& sc,
                               std::string* outTrace = nullptr) {
  const std::uint64_t hash = 0xC0DEC0DE00000000ull ^ std::hash<std::string>{}(sc.name);
  const ShaderRef ref = makeShaderRef(hash, sc.words);
  IrModule ir;
  if (sc.useRuntimeAbi) {
    ShaderSourceContext ctx = sc.abiCtx;
    if (sc.vertex) {
      ctx.vertexShader = ref;
    } else {
      ctx.pixelShader = ref;
    }
    const auto dec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ref, sc.vertex, ctx);
    ir = lowerD3dbcToSsaIr(dec, /*strictFloatEmulation=*/!sc.emitOpts.fastMath);
    optimizeSsaIr(ir);
    lowerRuntimeAbi(ir, &dec, ctx);
  } else {
    ShaderSourceContext emptyCtx;
    const auto dec =
        dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ref, sc.vertex, emptyCtx);
    ir = lowerD3dbcToSsaIr(dec, /*strictFloatEmulation=*/!sc.emitOpts.fastMath);
    optimizeSsaIr(ir);
  }
  const auto vr = verifyIr(ir);
  check(vr.has_value(), sc.name + ": verifyIr failed: " + (vr ? "" : vr.error().message));

  const auto emitted = emitSsaIrToMetallibWithTrace(ir, sc.emitOpts);
  check(emitted.has_value(),
        sc.name + ": emitSsaIrToMetallibWithTrace failed: " + (emitted ? "" : emitted.error()));
  check(!emitted->emit.metallibBytes.empty(), sc.name + ": metallibBytes is empty");
  check(!emitted->trace.traceV1Text.empty(), sc.name + ": traceV1Text is empty");
  if (outTrace != nullptr) {
    *outTrace = emitted->trace.traceV1Text;
  }
  return formatVerdict(validator.validateTrace(emitted->trace.traceV1Text));
}

std::vector<std::string> splitLines(const std::string& text) {
  std::vector<std::string> lines;
  std::istringstream iss(text);
  std::string line;
  while (std::getline(iss, line)) {
    lines.push_back(line);
  }
  return lines;
}

std::string joinLines(const std::vector<std::string>& lines) {
  std::ostringstream oss;
  for (const auto& ln : lines) {
    oss << ln << '\n';
  }
  return oss.str();
}

std::vector<std::string> splitTokens(const std::string& line) {
  std::vector<std::string> toks;
  std::istringstream iss(line);
  std::string t;
  while (iss >> t) {
    toks.push_back(t);
  }
  return toks;
}

std::string joinTokens(const std::vector<std::string>& toks) {
  std::ostringstream oss;
  for (size_t i = 0; i < toks.size(); ++i) {
    if (i > 0) oss << ' ';
    oss << toks[i];
  }
  return oss.str();
}

std::vector<ShaderCase> buildRealShaderCorpus() {
  std::vector<ShaderCase> cases;

  // 1. vs_2_0 passthrough (fastMath)
  cases.push_back(ShaderCase{
      .name = "vs_2_0_passthrough",
      .vertex = true,
      .words = {verTok(true, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_RASTOUT, 0),
                srcTok(kD3DSPR_INPUT, 0), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 2. vs_2_0 passthrough (strict)
  cases.push_back(ShaderCase{
      .name = "vs_2_0_passthrough_strict",
      .vertex = true,
      .words = {verTok(true, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_RASTOUT, 0),
                srcTok(kD3DSPR_INPUT, 0), kD3DSIO_END},
      .emitOpts = {.fastMath = false, .abiMode = AirAbiMode::Standalone},
  });

  // 3. ps_2_0 passthrough color
  cases.push_back(ShaderCase{
      .name = "ps_2_0_passthrough_color",
      .vertex = false,
      .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_COLOROUT, 0),
                srcTok(kD3DSPR_INPUT, 0), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 4. vs_2_0 vector ALU (add, sub, mul, mad, min, max, abs, neg, saturate)
  cases.push_back(ShaderCase{
      .name = "vs_2_0_alu_vec",
      .vertex = true,
      .words = {verTok(true, 2, 0),
                opTok(kD3DSIO_DCL, 2),
                dclTok(kUsagePos, 0),
                dstTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_DCL, 2),
                dclTok(kUsageNormal, 0),
                dstTok(kD3DSPR_INPUT, 1),
                opTok(kD3DSIO_ADD, 3),
                dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_INPUT, 1),
                opTok(kD3DSIO_SUB, 3),
                dstTok(kD3DSPR_TEMP, 1),
                srcTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 1),
                opTok(kD3DSIO_MUL, 3),
                dstTok(kD3DSPR_TEMP, 2),
                srcTok(kD3DSPR_TEMP, 1),
                srcTok(kD3DSPR_CONST, 0),
                opTok(kD3DSIO_MAD, 4),
                dstTok(kD3DSPR_TEMP, 3, 0xf, 1u),
                srcTok(kD3DSPR_TEMP, 2),
                srcTok(kD3DSPR_CONST, 1),
                srcTok(kD3DSPR_TEMP, 0),
                opTok(kD3DSIO_MIN, 3),
                dstTok(kD3DSPR_TEMP, 4),
                srcTok(kD3DSPR_TEMP, 3),
                srcTok(kD3DSPR_CONST, 2),
                opTok(kD3DSIO_MAX, 3),
                dstTok(kD3DSPR_TEMP, 5),
                srcTok(kD3DSPR_TEMP, 4),
                srcTok(kD3DSPR_TEMP, 1, 0xe4, 1u),
                opTok(kD3DSIO_ABS, 2),
                dstTok(kD3DSPR_RASTOUT, 0),
                srcTok(kD3DSPR_TEMP, 5),
                kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 5. vs_2_0 dot, crs, lrp, slt, sge, frc
  cases.push_back(ShaderCase{
      .name = "vs_2_0_dot_crs_lrp",
      .vertex = true,
      .words = {verTok(true, 2, 0),         opTok(kD3DSIO_DCL, 2),        dclTok(kUsagePos, 0),
                dstTok(kD3DSPR_INPUT, 0),   opTok(kD3DSIO_DCL, 2),        dclTok(kUsageNormal, 0),
                dstTok(kD3DSPR_INPUT, 1),   opTok(kD3DSIO_DP3, 3),        dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 0),   srcTok(kD3DSPR_INPUT, 1),     opTok(kD3DSIO_DP4, 3),
                dstTok(kD3DSPR_TEMP, 1),    srcTok(kD3DSPR_TEMP, 0),      srcTok(kD3DSPR_CONST, 0),
                opTok(kD3DSIO_CRS, 3),      dstTok(kD3DSPR_TEMP, 2, 0x7), srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_INPUT, 1),   opTok(kD3DSIO_LRP, 4),        dstTok(kD3DSPR_TEMP, 3),
                srcTok(kD3DSPR_TEMP, 1),    srcTok(kD3DSPR_TEMP, 2),      srcTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_SLT, 3),      dstTok(kD3DSPR_TEMP, 4),      srcTok(kD3DSPR_TEMP, 3),
                srcTok(kD3DSPR_INPUT, 1),   opTok(kD3DSIO_SGE, 3),        dstTok(kD3DSPR_TEMP, 5),
                srcTok(kD3DSPR_TEMP, 4),    srcTok(kD3DSPR_CONST, 1),     opTok(kD3DSIO_FRC, 2),
                dstTok(kD3DSPR_RASTOUT, 0), srcTok(kD3DSPR_TEMP, 5),      kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 6. vs_2_0 transcendentals (rcp, rsq, exp, log, pow, sincos, sgn)
  {
    std::vector<u32> w = {verTok(true, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                          dstTok(kD3DSPR_INPUT, 0)};
    pushDef(w, 0, 1.5f, 2.0f, 3.0f, 4.0f);
    w.insert(w.end(), {opTok(kD3DSIO_RCP, 2),
                       dstTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                       opTok(kD3DSIO_RSQ, 2),
                       dstTok(kD3DSPR_TEMP, 1),
                       srcTok(kD3DSPR_INPUT, 0, swz(1, 1, 1, 1)),
                       opTok(kD3DSIO_EXP, 2),
                       dstTok(kD3DSPR_TEMP, 2),
                       srcTok(kD3DSPR_INPUT, 0, swz(2, 2, 2, 2)),
                       opTok(kD3DSIO_LOG, 2),
                       dstTok(kD3DSPR_TEMP, 3),
                       srcTok(kD3DSPR_INPUT, 0, swz(3, 3, 3, 3)),
                       opTok(kD3DSIO_POW, 3),
                       dstTok(kD3DSPR_TEMP, 4),
                       srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                       srcTok(kD3DSPR_CONST, 0),
                       opTok(kD3DSIO_SINCOS, 2),
                       dstTok(kD3DSPR_TEMP, 5, 0x3),
                       srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                       opTok(kD3DSIO_SGN, 4),
                       dstTok(kD3DSPR_TEMP, 6),
                       srcTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_TEMP, 1),
                       srcTok(kD3DSPR_TEMP, 2),
                       opTok(kD3DSIO_ADD, 3),
                       dstTok(kD3DSPR_TEMP, 7),
                       srcTok(kD3DSPR_TEMP, 3),
                       srcTok(kD3DSPR_TEMP, 4),
                       opTok(kD3DSIO_ADD, 3),
                       dstTok(kD3DSPR_TEMP, 7),
                       srcTok(kD3DSPR_TEMP, 7),
                       srcTok(kD3DSPR_TEMP, 5),
                       opTok(kD3DSIO_ADD, 3),
                       dstTok(kD3DSPR_RASTOUT, 0),
                       srcTok(kD3DSPR_TEMP, 7),
                       srcTok(kD3DSPR_TEMP, 6),
                       kD3DSIO_END});
    cases.push_back(ShaderCase{
        .name = "vs_2_0_transcendentals",
        .vertex = true,
        .words = std::move(w),
        .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
    });
  }

  // 7. vs_2_0 transcendentals (strict)
  cases.push_back(ShaderCase{
      .name = "vs_2_0_transcendentals_strict",
      .vertex = true,
      .words = cases.back().words,
      .emitOpts = {.fastMath = false, .abiMode = AirAbiMode::Standalone},
  });

  // 8. ps_2_0 swizzle + partial writemask narrowing
  cases.push_back(ShaderCase{
      .name = "ps_2_0_alu_swizzle_narrow",
      .vertex = false,
      .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_TEMP, 0, 0x3),
                srcTok(kD3DSPR_TEXTURE, 0, swz(2, 1, 0, 3)), srcTok(kD3DSPR_CONST, 0),
                opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_COLOROUT, 0),
                srcTok(kD3DSPR_TEMP, 0, swz(0, 1, 0, 1)), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 9. ps_2_0 sparse `.yw` narrowing
  cases.push_back(ShaderCase{
      .name = "ps_2_0_sparse_yw_narrow",
      .vertex = false,
      .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 1),
                dstTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_MUL, 3), dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_MOV, 2),
                dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0, swz(1, 3, 1, 3)), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 10. ps_2_0 cmp, dp2add, dsx, dsy
  cases.push_back(ShaderCase{
      .name = "ps_2_0_cmp_dp2add_dsx_dsy",
      .vertex = false,
      .words = {verTok(false, 3, 0),         opTok(kD3DSIO_DCL, 2),
                dclTok(kUsageTexcoord, 0),   dstTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_DCL, 2),       dclTok(kUsageColor, 0),
                dstTok(kD3DSPR_INPUT, 1),    opTok(kD3DSIO_DP2ADD, 4),
                dstTok(kD3DSPR_TEMP, 0),     srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_INPUT, 1),    srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)),
                opTok(kD3DSIO_CMP, 4),       dstTok(kD3DSPR_TEMP, 1),
                srcTok(kD3DSPR_TEMP, 0),     srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_INPUT, 1),    opTok(kD3DSIO_DSX, 2),
                dstTok(kD3DSPR_TEMP, 2),     srcTok(kD3DSPR_TEMP, 1),
                opTok(kD3DSIO_DSY, 2),       dstTok(kD3DSPR_TEMP, 3),
                srcTok(kD3DSPR_TEMP, 1),     opTok(kD3DSIO_ADD, 3),
                dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 2),
                srcTok(kD3DSPR_TEMP, 3),     kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 11. ps_1_4 cnd
  cases.push_back(ShaderCase{
      .name = "ps_1_4_cnd_color",
      .vertex = false,
      .words = {verTok(false, 1, 4), opTok(kD3DSIO_CND, 4), dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 0, swz(3, 3, 3, 3)), srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_CONST, 0), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 12. vs_1_1 basic transform
  cases.push_back(ShaderCase{
      .name = "vs_1_1_basic_transform",
      .vertex = true,
      .words = {verTok(true, 1, 1),
                opTok(kD3DSIO_DP4, 3),
                dstTok(kD3DSPR_RASTOUT, 0, 0x1),
                srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_CONST, 0),
                opTok(kD3DSIO_DP4, 3),
                dstTok(kD3DSPR_RASTOUT, 0, 0x2),
                srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_CONST, 1),
                opTok(kD3DSIO_DP4, 3),
                dstTok(kD3DSPR_RASTOUT, 0, 0x4),
                srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_CONST, 2),
                opTok(kD3DSIO_DP4, 3),
                dstTok(kD3DSPR_RASTOUT, 0, 0x8),
                srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_CONST, 3),
                opTok(kD3DSIO_MOV, 2),
                dstTok(kD3DSPR_ATTROUT, 0),
                srcTok(kD3DSPR_INPUT, 1),
                opTok(kD3DSIO_MOV, 2),
                dstTok(kD3DSPR_TEXCRDOUT, 0),
                srcTok(kD3DSPR_INPUT, 2),
                kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 13. ps_2_0 tex2d plain
  cases.push_back(ShaderCase{
      .name = "ps_2_0_tex2d_plain",
      .vertex = false,
      .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_DCL, 2), dclTok(0, 0, true, 2u),
                dstTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_TEX, 3), dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_TEXTURE, 0), srcTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_MOV, 2),
                dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 14. ps_2_0 tex2d project + bias
  cases.push_back(ShaderCase{
      .name = "ps_2_0_tex2d_project_bias",
      .vertex = false,
      .words = {verTok(false, 2, 0),         opTok(kD3DSIO_DCL, 2),
                dclTok(kUsageTexcoord, 0),   dstTok(kD3DSPR_TEXTURE, 0),
                opTok(kD3DSIO_DCL, 2),       dclTok(0, 0, true, 2u),
                dstTok(kD3DSPR_SAMPLER, 0),  opTok(kD3DSIO_TEX, 3, kD3DSI_TEXLD_PROJECT),
                dstTok(kD3DSPR_TEMP, 0),     srcTok(kD3DSPR_TEXTURE, 0),
                srcTok(kD3DSPR_SAMPLER, 0),  opTok(kD3DSIO_TEX, 3, kD3DSI_TEXLD_BIAS),
                dstTok(kD3DSPR_TEMP, 1),     srcTok(kD3DSPR_TEXTURE, 0),
                srcTok(kD3DSPR_SAMPLER, 0),  opTok(kD3DSIO_ADD, 3),
                dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_TEMP, 1),     kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 15. ps_3_0 texldl + texldd
  cases.push_back(ShaderCase{
      .name = "ps_3_0_texldl_texldd",
      .vertex = false,
      .words = {verTok(false, 3, 0),         opTok(kD3DSIO_DCL, 2),
                dclTok(kUsageTexcoord, 0),   dstTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_DCL, 2),       dclTok(0, 0, true, 2u),
                dstTok(kD3DSPR_SAMPLER, 0),  opTok(kD3DSIO_TEXLDL, 3),
                dstTok(kD3DSPR_TEMP, 0),     srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_SAMPLER, 0),  opTok(kD3DSIO_TEXLDD, 5),
                dstTok(kD3DSPR_TEMP, 1),     srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_SAMPLER, 0),  srcTok(kD3DSPR_CONST, 0),
                srcTok(kD3DSPR_CONST, 1),    opTok(kD3DSIO_ADD, 3),
                dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_TEMP, 1),     kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 16. ps_2_0 texcube + tex3d
  cases.push_back(ShaderCase{
      .name = "ps_2_0_texcube_and_volume",
      .vertex = false,
      .words = {verTok(false, 2, 0),
                opTok(kD3DSIO_DCL, 2),
                dclTok(kUsageTexcoord, 0),
                dstTok(kD3DSPR_TEXTURE, 0),
                opTok(kD3DSIO_DCL, 2),
                dclTok(0, 0, true, 3u),
                dstTok(kD3DSPR_SAMPLER, 0),
                opTok(kD3DSIO_DCL, 2),
                dclTok(0, 0, true, 4u),
                dstTok(kD3DSPR_SAMPLER, 1),
                opTok(kD3DSIO_TEX, 3),
                dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_TEXTURE, 0),
                srcTok(kD3DSPR_SAMPLER, 0),
                opTok(kD3DSIO_TEX, 3),
                dstTok(kD3DSPR_TEMP, 1),
                srcTok(kD3DSPR_TEXTURE, 0),
                srcTok(kD3DSPR_SAMPLER, 1),
                opTok(kD3DSIO_ADD, 3),
                dstTok(kD3DSPR_COLOROUT, 0),
                srcTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_TEMP, 1),
                kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 17. ps_2_0 texkill conditional discard
  cases.push_back(ShaderCase{
      .name = "ps_2_0_texkill_cond_discard",
      .vertex = false,
      .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXKILL, 1), dstTok(kD3DSPR_TEXTURE, 0),
                opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEXTURE, 0),
                kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 18. ps_3_0 texkill + structured if/else Phi remapping
  cases.push_back(ShaderCase{
      .name = "ps_3_0_texkill_with_phi",
      .vertex = false,
      .words = {verTok(false, 3, 0),
                opTok(kD3DSIO_DCL, 2),
                dclTok(kUsageTexcoord, 0),
                dstTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_DCL, 2),
                dclTok(kUsageColor, 0),
                dstTok(kD3DSPR_INPUT, 1),
                opTok(kD3DSIO_IFC, 2, kCmpGt),
                srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)),
                opTok(kD3DSIO_TEXKILL, 1),
                dstTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_MOV, 2),
                dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 1),
                opTok(kD3DSIO_ELSE, 0),
                opTok(kD3DSIO_MOV, 2),
                dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_CONST, 1),
                opTok(kD3DSIO_ENDIF, 0),
                opTok(kD3DSIO_MOV, 2),
                dstTok(kD3DSPR_COLOROUT, 0),
                srcTok(kD3DSPR_TEMP, 0),
                kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 19. ps_3_0 ifc all 6 float predicates (eq, ne, gt, ge, lt, le)
  {
    std::vector<u32> w = {verTok(false, 3, 0),      opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                          dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0)};
    for (u32 cmp : {kCmpEq, kCmpNe, kCmpGt, kCmpGe, kCmpLt, kCmpLe}) {
      w.insert(w.end(), {opTok(kD3DSIO_IFC, 2, cmp), srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                         srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)), opTok(kD3DSIO_ADD, 3),
                         dstTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_CONST, 1),
                         opTok(kD3DSIO_ENDIF, 0)});
    }
    w.insert(w.end(), {opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0),
                       kD3DSIO_END});
    cases.push_back(ShaderCase{
        .name = "ps_3_0_ifc_eq_ne_gt_ge_lt_le",
        .vertex = false,
        .words = std::move(w),
        .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
    });
  }

  // 20. ps_3_0 if/else Phi merge
  cases.push_back(ShaderCase{
      .name = "ps_3_0_if_else_phi_merge",
      .vertex = false,
      .words = {verTok(false, 3, 0),
                opTok(kD3DSIO_DCL, 2),
                dclTok(kUsageColor, 0),
                dstTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_IFC, 2, kCmpLt),
                srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)),
                opTok(kD3DSIO_MUL, 3),
                dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_CONST, 1),
                opTok(kD3DSIO_ELSE, 0),
                opTok(kD3DSIO_ADD, 3),
                dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_CONST, 2),
                opTok(kD3DSIO_ENDIF, 0),
                opTok(kD3DSIO_MOV, 2),
                dstTok(kD3DSPR_COLOROUT, 0),
                srcTok(kD3DSPR_TEMP, 0),
                kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 21. vs_3_0 rep loop with Phi backedge + defi
  {
    std::vector<u32> w = {verTok(true, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                          dstTok(kD3DSPR_INPUT, 0)};
    pushDefi(w, 0, 4, 0, 0, 0);
    w.insert(w.end(), {opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_INPUT, 0),
                       opTok(kD3DSIO_REP, 1), srcTok(kD3DSPR_CONSTINT, 0), opTok(kD3DSIO_ADD, 3),
                       dstTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_CONST, 0),
                       opTok(kD3DSIO_ENDREP, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_RASTOUT, 0),
                       srcTok(kD3DSPR_TEMP, 0), kD3DSIO_END});
    cases.push_back(ShaderCase{
        .name = "vs_3_0_rep_loop_phi",
        .vertex = true,
        .words = std::move(w),
        .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
    });
  }

  // 22. vs_3_0 defb + if b0
  {
    std::vector<u32> w = {verTok(true, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                          dstTok(kD3DSPR_INPUT, 0)};
    pushDefb(w, 0, true);
    w.insert(w.end(), {opTok(kD3DSIO_IF, 1), srcTok(kD3DSPR_CONSTBOOL, 0), opTok(kD3DSIO_MOV, 2),
                       dstTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_ELSE, 0),
                       opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_CONST, 0),
                       opTok(kD3DSIO_ENDIF, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_RASTOUT, 0),
                       srcTok(kD3DSPR_TEMP, 0), kD3DSIO_END});
    cases.push_back(ShaderCase{
        .name = "vs_3_0_if_defb_const",
        .vertex = true,
        .words = std::move(w),
        .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
    });
  }

  // 23. vs_2_0 def constants strict
  {
    std::vector<u32> w = {verTok(true, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                          dstTok(kD3DSPR_INPUT, 0)};
    pushDef(w, 0, 0.5f, 1.0f, 2.0f, 1.0f);
    pushDef(w, 1, 1.0f, -1.0f, 0.0f, 0.25f);
    w.insert(w.end(), {opTok(kD3DSIO_MAD, 4), dstTok(kD3DSPR_RASTOUT, 0), srcTok(kD3DSPR_INPUT, 0),
                       srcTok(kD3DSPR_CONST, 0), srcTok(kD3DSPR_CONST, 1), kD3DSIO_END});
    cases.push_back(ShaderCase{
        .name = "vs_2_0_def_constants_strict",
        .vertex = true,
        .words = std::move(w),
        .emitOpts = {.fastMath = false, .abiMode = AirAbiMode::Standalone},
    });
  }

  // 24. vs_2_0 relative constant indexing a0.x
  cases.push_back(ShaderCase{
      .name = "vs_2_0_rel_addr_a0",
      .vertex = true,
      .words = {verTok(true, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOVA, 2), dstTok(kD3DSPR_ADDR, 0, 0x1),
                srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)), opTok(kD3DSIO_ADD, 3),
                dstTok(kD3DSPR_RASTOUT, 0), srcTok(kD3DSPR_INPUT, 0), srcRelTok(kD3DSPR_CONST, 4),
                srcTok(kD3DSPR_ADDR, 0, swz(0, 0, 0, 0)), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 25. vs_3_0 scratch array partial/full write + dynamic load
  cases.push_back(ShaderCase{
      .name = "vs_3_0_scratch_array_partial",
      .vertex = true,
      .words = {verTok(true, 3, 0),
                opTok(kD3DSIO_DCL, 2),
                dclTok(kUsagePos, 0),
                dstTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_MOVA, 2),
                dstTok(kD3DSPR_ADDR, 0, 0x1),
                srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                opTok(kD3DSIO_MOV, 2),
                dstRelTok(kD3DSPR_TEMP, 0, 0x3),
                srcTok(kD3DSPR_ADDR, 0, swz(0, 0, 0, 0)),
                srcTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_MOV, 2),
                dstRelTok(kD3DSPR_TEMP, 0, 0xf),
                srcTok(kD3DSPR_ADDR, 0, swz(0, 0, 0, 0)),
                srcTok(kD3DSPR_CONST, 0),
                opTok(kD3DSIO_MOV, 2),
                dstTok(kD3DSPR_RASTOUT, 0),
                srcRelTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_ADDR, 0, swz(0, 0, 0, 0)),
                kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 26. ps_2_0 MRT oC0..oC3
  cases.push_back(ShaderCase{
      .name = "ps_2_0_mrt_oC0_oC3",
      .vertex = false,
      .words = {verTok(false, 2, 0),         opTok(kD3DSIO_DCL, 2),
                dclTok(kUsageColor, 0),      dstTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_DCL, 2),       dclTok(kUsageColor, 1),
                dstTok(kD3DSPR_INPUT, 1),    opTok(kD3DSIO_MOV, 2),
                dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_MOV, 2),       dstTok(kD3DSPR_COLOROUT, 1),
                srcTok(kD3DSPR_INPUT, 1),    opTok(kD3DSIO_ADD, 3),
                dstTok(kD3DSPR_COLOROUT, 2), srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_INPUT, 1),    opTok(kD3DSIO_MUL, 3),
                dstTok(kD3DSPR_COLOROUT, 3), srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_INPUT, 1),    kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 27. ps_2_0 oDepth + oC0
  cases.push_back(ShaderCase{
      .name = "ps_2_0_depth_output",
      .vertex = false,
      .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_COLOROUT, 0),
                srcTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_DEPTHOUT, 0, 0x1),
                srcTok(kD3DSPR_INPUT, 0, swz(2, 2, 2, 2)), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 28. vs_2_0 RuntimeDirect StageIn + banked floats
  {
    ShaderSourceContext ctx;
    ctx.useStageInVertexFetch = true;
    ctx.vsDirectBankedFloat = true;
    ctx.vsOutLayout = dxmt9::shaders::fullVSOutLayout();
    ctx.vertexDecl.elements.count = 1u;
    ctx.vertexDecl.elements[0] = VertexElement{
        .stream = 0u,
        .offset = 0u,
        .type = 2u,  // FLOAT3
        .method = 0u,
        .usage = 0u,  // POSITION
        .usageIndex = 0u,
    };
    cases.push_back(ShaderCase{
        .name = "vs_2_0_runtime_direct_stagein",
        .vertex = true,
        .words = {verTok(true, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                  dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_RASTOUT, 0),
                  srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_CONST, 0), kD3DSIO_END},
        .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::RuntimeDirect},
        .useRuntimeAbi = true,
        .abiCtx = ctx,
    });
  }

  // 29. vs_3_0 RuntimeDirect RawBufferPull
  {
    ShaderSourceContext ctx;
    ctx.useStageInVertexFetch = false;
    ctx.vsOutLayout = dxmt9::shaders::fullVSOutLayout();
    ctx.vertexDecl.elements.count = 1u;
    ctx.vertexDecl.elements[0] = VertexElement{
        .stream = 0u,
        .offset = 0u,
        .type = 3u,  // FLOAT4
        .method = 0u,
        .usage = 0u,  // POSITION
        .usageIndex = 0u,
    };
    cases.push_back(ShaderCase{
        .name = "vs_3_0_runtime_raw_pull",
        .vertex = true,
        .words = {verTok(true, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                  dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_RASTOUT, 0),
                  srcTok(kD3DSPR_INPUT, 0), kD3DSIO_END},
        .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::RuntimeDirect},
        .useRuntimeAbi = true,
        .abiCtx = ctx,
    });
  }

  // 30. ps_2_0 RuntimeDirect function constants + fog + alpha test tail
  {
    ShaderSourceContext ctx;
    ctx.textures[0] = true;
    ctx.textureTypes[0] = TextureType::TwoD;
    ctx.useFunctionConstants = true;
    ctx.alphaTestActive = true;
    ctx.fogActive = true;
    ctx.psDirectBankedFloat = true;
    ctx.vsOutLayout = dxmt9::shaders::fullVSOutLayout();
    cases.push_back(ShaderCase{
        .name = "ps_2_0_runtime_fc_fog_alpha",
        .vertex = false,
        .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                  dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_DCL, 2), dclTok(0, 0, true, 2u),
                  dstTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_TEX, 3), dstTok(kD3DSPR_TEMP, 0),
                  srcTok(kD3DSPR_TEXTURE, 0), srcTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_ADD, 3),
                  dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_CONST, 0),
                  kD3DSIO_END},
        .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::RuntimeDirect},
        .useRuntimeAbi = true,
        .abiCtx = ctx,
    });
  }

  // 31. ps_2_0 RuntimeDirect sampled depth + shadow compare
  {
    ShaderSourceContext ctx;
    ctx.textures[0] = true;
    ctx.textureTypes[0] = TextureType::TwoD;
    ctx.sampledDepthTextureMask = 1u;
    ctx.shadowCompareMask = 1u;
    ctx.fogActive = false;
    ctx.vsOutLayout = dxmt9::shaders::fullVSOutLayout();
    cases.push_back(ShaderCase{
        .name = "ps_2_0_runtime_depth_shadow",
        .vertex = false,
        .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                  dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_DCL, 2), dclTok(0, 0, true, 2u),
                  dstTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_TEX, 3), dstTok(kD3DSPR_TEMP, 0),
                  srcTok(kD3DSPR_TEXTURE, 0), srcTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_MOV, 2),
                  dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0), kD3DSIO_END},
        .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::RuntimeDirect},
        .useRuntimeAbi = true,
        .abiCtx = ctx,
    });
  }

  // 32. ps_2_0 RuntimeDirect half sample + fetch4
  {
    ShaderSourceContext ctx;
    ctx.textures[0] = true;
    ctx.textureTypes[0] = TextureType::TwoD;
    ctx.textures[1] = true;
    ctx.textureTypes[1] = TextureType::TwoD;
    ctx.halfSampleSafeMask = 1u;
    ctx.fetch4SamplerMask = 2u;
    ctx.fogActive = false;
    ctx.vsOutLayout = dxmt9::shaders::fullVSOutLayout();
    cases.push_back(ShaderCase{
        .name = "ps_2_0_runtime_half_fetch4",
        .vertex = false,
        .words = {verTok(false, 2, 0),
                  opTok(kD3DSIO_DCL, 2),
                  dclTok(kUsageTexcoord, 0),
                  dstTok(kD3DSPR_TEXTURE, 0),
                  opTok(kD3DSIO_DCL, 2),
                  dclTok(0, 0, true, 2u),
                  dstTok(kD3DSPR_SAMPLER, 0),
                  opTok(kD3DSIO_DCL, 2),
                  dclTok(0, 0, true, 2u),
                  dstTok(kD3DSPR_SAMPLER, 1),
                  opTok(kD3DSIO_TEX, 3),
                  dstTok(kD3DSPR_TEMP, 0),
                  srcTok(kD3DSPR_TEXTURE, 0),
                  srcTok(kD3DSPR_SAMPLER, 0),
                  opTok(kD3DSIO_TEX, 3),
                  dstTok(kD3DSPR_TEMP, 1),
                  srcTok(kD3DSPR_TEXTURE, 0),
                  srcTok(kD3DSPR_SAMPLER, 1),
                  opTok(kD3DSIO_ADD, 3),
                  dstTok(kD3DSPR_COLOROUT, 0),
                  srcTok(kD3DSPR_TEMP, 0),
                  srcTok(kD3DSPR_TEMP, 1),
                  kD3DSIO_END},
        .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::RuntimeDirect},
        .useRuntimeAbi = true,
        .abiCtx = ctx,
    });
  }

  // 33. ps_2_0 RuntimeDirect fused tile input
  {
    ShaderSourceContext ctx;
    ctx.textures[0] = true;
    ctx.textureTypes[0] = TextureType::TwoD;
    ctx.fusedTileInputSamplers[0] = 0u;
    ctx.fusedTileLogicalSlots[0] = 0u;
    ctx.fogActive = false;
    ctx.vsOutLayout = dxmt9::shaders::fullVSOutLayout();
    cases.push_back(ShaderCase{
        .name = "ps_2_0_runtime_fused_tile",
        .vertex = false,
        .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                  dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_DCL, 2), dclTok(0, 0, true, 2u),
                  dstTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_TEX, 3), dstTok(kD3DSPR_COLOROUT, 0),
                  srcTok(kD3DSPR_TEXTURE, 0), srcTok(kD3DSPR_SAMPLER, 0), kD3DSIO_END},
        .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::RuntimeDirect},
        .useRuntimeAbi = true,
        .abiCtx = ctx,
    });
  }

  return cases;
}

bool mutateCmpUneToOne(std::string& trace) {
  auto lines = splitLines(trace);
  bool changed = false;
  for (auto& ln : lines) {
    auto t = splitTokens(ln);
    if (t.size() == 5 && t[1] == "CMP2" && t[4] == "14") {
      t[4] = "6";
      ln = joinTokens(t);
      changed = true;
      break;
    }
  }
  if (changed) trace = joinLines(lines);
  return changed;
}

bool mutateNarrowShuffleLane(std::string& trace) {
  auto lines = splitLines(trace);
  bool inAir = false;
  size_t cBase = 0u;
  bool haveCfg = false;
  std::vector<size_t> constLines;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (lines[i] == "AIR") {
      inAir = true;
      continue;
    }
    if (lines[i] == "END_AIR") {
      break;
    }
    if (!inAir) continue;
    auto t = splitTokens(lines[i]);
    if (t.size() == 5 && t[0] == "AIR_CFG") {
      cBase = static_cast<size_t>(std::stoul(t[2])) + static_cast<size_t>(std::stoul(t[3]));
      haveCfg = true;
    } else if (!t.empty() && t[0] == "CONST") {
      constLines.push_back(i);
    } else if (haveCfg && t.size() == 5 && t[1] == "SHUF") {
      const size_t maskId = static_cast<size_t>(std::stoul(t[4]));
      if (maskId < cBase) continue;
      const size_t constIdx = maskId - cBase;
      if (constIdx >= constLines.size()) continue;
      auto ct = splitTokens(lines[constLines[constIdx]]);
      if (ct.size() >= 5 && ct[0] == "CONST" && ct[1] == "AGG") {
        const size_t n = static_cast<size_t>(std::stoul(ct[2]));
        if (n >= 2u && ct.size() == 3u + n) {
          if (ct[ct.size() - 2] != ct[ct.size() - 1]) {
            std::swap(ct[ct.size() - 2], ct[ct.size() - 1]);
          } else {
            ct.back() = std::to_string(std::stoul(ct.back()) + 1ul);
          }
          lines[constLines[constIdx]] = joinTokens(ct);
          trace = joinLines(lines);
          return true;
        }
      }
    }
  }
  return false;
}

bool mutateSwapVSelect(std::string& trace) {
  auto lines = splitLines(trace);
  bool changed = false;
  for (auto& ln : lines) {
    auto t = splitTokens(ln);
    if (t.size() == 5 && t[1] == "VSEL" && t[2] != t[3]) {
      std::swap(t[2], t[3]);
      ln = joinTokens(t);
      changed = true;
      break;
    }
  }
  if (changed) trace = joinLines(lines);
  return changed;
}

bool mutateDeleteDiscardCall(std::string& trace) {
  auto lines = splitLines(trace);
  int blockHeaderIdx = -1;
  bool deleted = false;
  for (size_t i = 0; i < lines.size(); ++i) {
    auto t = splitTokens(lines[i]);
    if (t.size() == 2 && t[0] == "AIR_BLOCK") {
      blockHeaderIdx = static_cast<int>(i);
    } else if (t.size() >= 3 && t[1] == "CALL" && t[2] == "air.discard_fragment" &&
               blockHeaderIdx >= 0) {
      auto hdr = splitTokens(lines[static_cast<size_t>(blockHeaderIdx)]);
      const unsigned long cnt = std::stoul(hdr[1]);
      hdr[1] = std::to_string(cnt - 1ul);
      lines[static_cast<size_t>(blockHeaderIdx)] = joinTokens(hdr);
      lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
      deleted = true;
      break;
    }
  }
  if (deleted) trace = joinLines(lines);
  return deleted;
}

bool mutateReplaceRcpWithFastFdiv(std::string& trace) {
  auto lines = splitLines(trace);
  bool inAir = false;
  bool changed = false;
  for (auto& ln : lines) {
    if (ln == "AIR") inAir = true;
    if (ln == "END_AIR") inAir = false;
    if (!inAir) continue;
    auto t = splitTokens(ln);
    if (t.size() == 6 && t[1] == "BINOP" && t[2] == "4") {
      t[5] = "31";
      ln = joinTokens(t);
      changed = true;
      break;
    }
  }
  if (changed) trace = joinLines(lines);
  return changed;
}

bool mutateSwapMrtInsertVal(std::string& trace) {
  auto lines = splitLines(trace);
  int first = -1;
  int second = -1;
  for (size_t i = 0; i < lines.size(); ++i) {
    auto t = splitTokens(lines[i]);
    if (t.size() == 5 && t[1] == "INSVAL") {
      if (t[4] == "0" && first < 0) first = static_cast<int>(i);
      if (t[4] == "1" && second < 0) second = static_cast<int>(i);
    }
  }
  if (first >= 0 && second >= 0) {
    auto t0 = splitTokens(lines[static_cast<size_t>(first)]);
    auto t1 = splitTokens(lines[static_cast<size_t>(second)]);
    t0[4] = "1";
    t1[4] = "0";
    lines[static_cast<size_t>(first)] = joinTokens(t0);
    lines[static_cast<size_t>(second)] = joinTokens(t1);
    trace = joinLines(lines);
    return true;
  }
  return false;
}

bool mutateCorruptPhiPred(std::string& trace) {
  auto lines = splitLines(trace);
  bool inExpIr = false;
  bool changed = false;
  for (auto& ln : lines) {
    if (ln == "EXP_IR") {
      inExpIr = true;
      continue;
    }
    if (ln == "END_IR" && inExpIr) {
      break;
    }
    if (!inExpIr) continue;
    auto t = splitTokens(ln);
    if (t.size() >= 9 && t[0] == "INST" && t[5] == "PHI") {
      const unsigned long pred = std::stoul(t[7]);
      t[7] = std::to_string(pred + 99ul);
      ln = joinTokens(t);
      changed = true;
      break;
    }
  }
  if (changed) trace = joinLines(lines);
  return changed;
}

bool decodeHexBytesLocal(std::string_view hex, std::vector<u8>& out) {
  if ((hex.size() & 1u) != 0u) return false;
  auto nib = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  out.clear();
  out.reserve(hex.size() / 2u);
  for (size_t i = 0; i < hex.size(); i += 2u) {
    const int hi = nib(hex[i]);
    const int lo = nib(hex[i + 1u]);
    if (hi < 0 || lo < 0) return false;
    out.push_back(static_cast<u8>((hi << 4) | lo));
  }
  return true;
}

std::string encodeHexBytesLocal(const std::vector<u8>& bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2u);
  for (u8 b : bytes) {
    out.push_back(kHex[(b >> 4) & 0xfu]);
    out.push_back(kHex[b & 0xfu]);
  }
  return out;
}

u64 readU64LeLocal(const std::vector<u8>& bs, size_t off) {
  u64 v = 0u;
  for (size_t i = 0; i < 8u; ++i) {
    v |= static_cast<u64>(bs[off + i]) << (i * 8u);
  }
  return v;
}

bool mutateMtlbHexImpl(std::string& trace, int targetKind) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("MTLB_HEX ", 0) != 0) continue;
    std::vector<u8> bs;
    if (!decodeHexBytesLocal(std::string_view(ln).substr(9u), bs) || bs.size() < 88u) return false;
    if (targetKind == 0) {
      bs[0] ^= 0x01u;  // corrupt MTLB magic
    } else if (targetKind == 1) {
      const size_t flOff = static_cast<size_t>(readU64LeLocal(bs, 24u));
      const size_t flSize = static_cast<size_t>(readU64LeLocal(bs, 32u));
      const size_t flEnd = std::min(bs.size(), flOff + 4u + flSize);
      bool found = false;
      for (size_t i = flOff; i + 6u + 32u <= flEnd; ++i) {
        if (bs[i] == 'H' && bs[i + 1u] == 'A' && bs[i + 2u] == 'S' && bs[i + 3u] == 'H') {
          bs[i + 6u] ^= 0x01u;  // corrupt SHA-256 digest
          found = true;
          break;
        }
      }
      if (!found) return false;
    } else if (targetKind == 2) {
      const size_t bcOff = static_cast<size_t>(readU64LeLocal(bs, 72u));
      if (bcOff + 25u > bs.size()) return false;
      bs[bcOff + 24u] ^= 0x01u;  // corrupt raw LLVM bitcode payload
    } else if (targetKind == 3) {
      const size_t flOff = static_cast<size_t>(readU64LeLocal(bs, 24u));
      const size_t flSize = static_cast<size_t>(readU64LeLocal(bs, 32u));
      const size_t flEnd = std::min(bs.size(), flOff + 4u + flSize);
      bool found = false;
      for (size_t i = flOff; i + 6u + 8u <= flEnd; ++i) {
        if (bs[i] == 'V' && bs[i + 1u] == 'E' && bs[i + 2u] == 'R' && bs[i + 3u] == 'S') {
          bs[i + 6u + 4u] ^= 0x01u;  // corrupt VERS metalMajor (SHA-256 unchanged!)
          found = true;
          break;
        }
      }
      if (!found) return false;
    } else if (targetKind == 4 || targetKind == 5) {
      const size_t pubOff = static_cast<size_t>(readU64LeLocal(bs, 40u));
      const size_t pubSize = static_cast<size_t>(readU64LeLocal(bs, 48u));
      const size_t pubEnd = std::min(bs.size(), pubOff + pubSize);
      bool found = false;
      const char* tag = (targetKind == 4) ? "VATT" : "VATY";
      for (size_t i = pubOff + 4u; i + 6u <= pubEnd; ++i) {
        if (bs[i] == tag[0] && bs[i + 1u] == tag[1] && bs[i + 2u] == tag[2] &&
            bs[i + 3u] == tag[3]) {
          const size_t payloadLen =
              static_cast<size_t>(bs[i + 4u]) | (static_cast<size_t>(bs[i + 5u]) << 8u);
          if (i + 6u + payloadLen > pubEnd || payloadLen < 3u) return false;
          if (targetKind == 4) {
            // Clear active bit (bit 15) on the last VATT entry (SHA-256 unchanged!).
            bs[i + 6u + payloadLen - 1u] &= 0x7fu;
          } else {
            // Corrupt first VATY typeCode (SHA-256 unchanged!).
            bs[i + 6u + 2u] ^= 0x01u;
          }
          found = true;
          break;
        }
      }
      if (!found) return false;
    }
    ln = "MTLB_HEX " + encodeHexBytesLocal(bs);
    trace = joinLines(lines);
    return true;
  }
  return false;
}

bool mutateMtlbMagic(std::string& trace) {
  return mutateMtlbHexImpl(trace, 0);
}
bool mutateMtlbSha256(std::string& trace) {
  return mutateMtlbHexImpl(trace, 1);
}
bool mutateMtlbBitcodeByte(std::string& trace) {
  return mutateMtlbHexImpl(trace, 2);
}
bool mutateMtlbVers(std::string& trace) {
  return mutateMtlbHexImpl(trace, 3);
}
bool mutateMtlbVattActiveBit(std::string& trace) {
  return mutateMtlbHexImpl(trace, 4);
}
bool mutateMtlbVatyTypeCode(std::string& trace) {
  return mutateMtlbHexImpl(trace, 5);
}
bool mutateStripMtlbHexLine(std::string& trace) {
  auto lines = splitLines(trace);
  bool removed = false;
  std::vector<std::string> out;
  out.reserve(lines.size());
  for (auto& ln : lines) {
    if (ln.rfind("MTLB_HEX ", 0) == 0) {
      removed = true;
      continue;
    }
    out.push_back(std::move(ln));
  }
  if (!removed) return false;
  trace = joinLines(out);
  return true;
}

}  // namespace

void testFuzzHuntRegressionCases(AirValidatorClient& validator) {
  auto makeBasePs = [](std::uint64_t hash) {
    IrModule m;
    m.stage = D3DShaderStage::Pixel;
    m.major = 3u;
    m.minor = 0u;
    m.hash = hash;
    m.inputs.push_back(InputDecl{InputId{0u}, 0u, 0u, InputSemantic::Texcoord, 0u, 0u, false,
                                 ValueType::f32Ty(4u)});
    m.inputs.push_back(InputDecl{InputId{1u}, 1u, 1u, InputSemantic::Texcoord, 1u, 0u, false,
                                 ValueType::f32Ty(4u)});
    m.outputs.push_back(
        OutputDecl{OutputId{0u}, 0u, 0u, OutputSemantic::Color, 0u, 0u, ValueType::f32Ty(4u)});
    return m;
  };
  auto pushInst = [](IrModule& m, std::vector<u32>& ids, ValueType ty, InstPayload p) {
    const u32 id = static_cast<u32>(m.instructions.size());
    const bool isVoid = (ty.scalar == ScalarType::Void);
    m.instructions.push_back(IrInstruction{isVoid ? ValueId{} : ValueId{id}, ty,
                                           PrecisionHint::Full, false, std::move(p)});
    ids.push_back(id);
    return ValueId{id};
  };
  auto emitAndValidate = [&](const std::string& label, const IrModule& ir, AirEmitOptions opts) {
    const auto vr = verifyIr(ir);
    check(vr.has_value(), label + ": verifyIr failed: " + (vr ? "" : vr.error().message));
    const auto emitted = emitSsaIrToMetallibWithTrace(ir, opts);
    check(emitted.has_value(),
          label + ": emitSsaIrToMetallibWithTrace failed: " + (emitted ? "" : emitted.error()));
    const auto verdict = validator.validateTrace(emitted->trace.traceV1Text);
    check(verdict.valid, label + ": " + formatVerdict(verdict));
  };

  // 1) Round(Round(x)) and Round(Floor(x)) feeding FloatToInt
  {
    IrModule m = makeBasePs(0xA1F00001ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto vR1 = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Round, v0});
    const auto vR2 = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Round, vR1});
    const auto vI1 = pushInst(m, ids, ValueType::i32Ty(4u), UnaryOp{UnaryKind::FloatToInt, vR2});
    const auto vF1 = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::IntToFloat, vI1});
    const auto vFl = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Floor, v0});
    const auto vRF = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Round, vFl});
    const auto vI2 = pushInst(m, ids, ValueType::i32Ty(4u), UnaryOp{UnaryKind::FloatToInt, vRF});
    const auto vF2 = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::IntToFloat, vI2});
    const auto vSum = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, vF1, vF2});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, vSum});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    emitAndValidate("fuzz_round_round_floor_ftoi", m,
                    {.fastMath = true, .abiMode = AirAbiMode::Standalone});
  }

  // 2) Mad(Sub(b, a), t, a) (mix4 / FFP fog) and Lrp(t, -0.0f, a) (mkFma .un .fneg)
  {
    IrModule m = makeBasePs(0xA1F00002ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto v1 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    const auto vNeg0 =
        pushInst(m, ids, ValueType::f32Ty(4u), ConstFloat4{{-0.0f, -0.0f, -0.0f, -0.0f}});
    const auto vSub = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, v1, v0});
    const auto vMix =
        pushInst(m, ids, ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, vSub, v0, v0});
    const auto vLrp =
        pushInst(m, ids, ValueType::f32Ty(4u), TernaryOp{TernaryKind::Lrp, v1, vNeg0, v0});
    const auto vSum = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, vMix, vLrp});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, vSum});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    emitAndValidate("fuzz_mad_sub_mix4_and_lrp_negzero", m,
                    {.fastMath = true, .abiMode = AirAbiMode::Standalone});
  }

  // 3) Sub(-0.0f, x) (mkFsub parity between IR and AIR)
  {
    IrModule m = makeBasePs(0xA1F00003ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto vNeg0 =
        pushInst(m, ids, ValueType::f32Ty(4u), ConstFloat4{{-0.0f, -0.0f, -0.0f, -0.0f}});
    const auto vSub = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, vNeg0, v0});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, vSub});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    emitAndValidate("fuzz_sub_negzero_mkfsub", m,
                    {.fastMath = true, .abiMode = AirAbiMode::Standalone});
  }

  // 4) Pow(x, ConstFloat4{-1.0f, -0.0f, -1.0f, 0.5f}) masked to .yzw (mkSelect .bin .pow)
  {
    IrModule m = makeBasePs(0xA1F00004ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto vExp =
        pushInst(m, ids, ValueType::f32Ty(4u), ConstFloat4{{-1.0f, -0.0f, -1.0f, 0.5f}});
    const auto vPow = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Pow, v0, vExp});
    const auto vMsk = pushInst(m, ids, ValueType::f32Ty(4u), WriteMaskMerge{v0, vPow, 0xeu});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, vMsk});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    emitAndValidate("fuzz_pow_mixed_zero_const_yzw", m,
                    {.fastMath = true, .abiMode = AirAbiMode::Standalone});
  }

  // 5) Multi-block PS (alphaTest Discard split) with narrowed scalar-constant 1.0f live across discard
  {
    IrModule m = makeBasePs(0xA1F00005ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto vOne4 =
        pushInst(m, ids, ValueType::f32Ty(4u), ConstFloat4{{1.0f, 1.0f, 1.0f, 1.0f}});
    const auto vOneS = pushInst(m, ids, ValueType::f32Ty(1u), ExtractLane{vOne4, 3u});
    const auto vOneSw =
        pushInst(m, ids, ValueType::f32Ty(4u), Swizzle{vOneS, {0u, 0u, 0u, 0u}, 4u});
    const auto vZero = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, v0, v0});
    const auto vMad =
        pushInst(m, ids, ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, vZero, vOneSw, v0});
    const auto vOut = pushInst(m, ids, ValueType::f32Ty(4u), WriteMaskMerge{v0, vMad, 0x8u});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, vOut});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    ShaderSourceContext ctx;
    ctx.alphaTestActive = true;
    ctx.fogActive = false;
    ctx.vsOutLayout = dxmt9::shaders::fullVSOutLayout();
    lowerRuntimeAbi(m, nullptr, ctx);
    emitAndValidate("fuzz_alpha_discard_live_scalar_const", m,
                    {.fastMath = true, .abiMode = AirAbiMode::RuntimeDirect});
  }

  // 6) FloatToInt on 2- and 3-lane float vectors emits matching air.fast_round.v2f32/.v3f32.
  {
    IrModule m = makeBasePs(0xA1F00006ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto v2 = pushInst(m, ids, ValueType::f32Ty(2u), Swizzle{v0, {0u, 1u, 0u, 0u}, 2u});
    const auto v3 = pushInst(m, ids, ValueType::f32Ty(3u), Swizzle{v0, {0u, 1u, 2u, 0u}, 3u});
    const auto i2 = pushInst(m, ids, ValueType::i32Ty(2u), UnaryOp{UnaryKind::FloatToInt, v2});
    const auto i3 = pushInst(m, ids, ValueType::i32Ty(3u), UnaryOp{UnaryKind::FloatToInt, v3});
    const auto f2 = pushInst(m, ids, ValueType::f32Ty(2u), UnaryOp{UnaryKind::IntToFloat, i2});
    const auto f3 = pushInst(m, ids, ValueType::f32Ty(3u), UnaryOp{UnaryKind::IntToFloat, i3});
    const auto x = pushInst(m, ids, ValueType::f32Ty(1u), ExtractLane{f2, 0u});
    const auto y = pushInst(m, ids, ValueType::f32Ty(1u), ExtractLane{f2, 1u});
    const auto z = pushInst(m, ids, ValueType::f32Ty(1u), ExtractLane{f3, 2u});
    const auto out = pushInst(m, ids, ValueType::f32Ty(4u), ConstructVec{{x, y, z, x}, 4u});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, out});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    emitAndValidate("wave4a_ftoi_v2_v3", m, {.fastMath = true, .abiMode = AirAbiMode::Standalone});
  }

  // 7) StoreOutput before conditional Discard must be rejected (no silent undef return).
  {
    IrModule m = makeBasePs(0xA1F00007ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto c0 = pushInst(m, ids, ValueType::f32Ty(1u), ExtractLane{v0, 0u});
    const auto z = pushInst(m, ids, ValueType::f32Ty(1u), ConstFloat{0.0f});
    const auto lt = pushInst(m, ids, ValueType::boolTy(1u), BinaryOp{BinaryKind::Lt, c0, z});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, v0});
    pushInst(m, ids, ValueType::voidTy(), Discard{lt});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    const auto res = emitSsaIrToMetallib(m, {.fastMath = true, .abiMode = AirAbiMode::Standalone});
    check(!res.has_value(), "StoreOutput before conditional Discard must be rejected by AIR emit");
  }

  // 8) Shadow-compare SampleTex with SampleKind::Bias passes bias into AIR & validator.
  {
    IrModule m = makeBasePs(0xA1F00008ull);
    m.samplers.push_back(SamplerDecl{SamplerId{0u}, 0u, TextureType::TwoD});
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto b = pushInst(m, ids, ValueType::f32Ty(1u), ConstFloat{1.0f});
    const auto smp = pushInst(m, ids, ValueType::f32Ty(4u),
                              SampleTex{SamplerId{0u}, SampleKind::Bias, v0, b, std::nullopt,
                                        std::nullopt, false, false});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, smp});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    ShaderSourceContext ctx;
    ctx.textures[0] = true;
    ctx.textureTypes[0] = TextureType::TwoD;
    ctx.sampledDepthTextureMask = 1u;
    ctx.shadowCompareMask = 1u;
    ctx.vsOutLayout = dxmt9::shaders::fullVSOutLayout();
    lowerRuntimeAbi(m, nullptr, ctx);
    emitAndValidate("wave4a_shadow_compare_bias", m,
                    {.fastMath = true, .abiMode = AirAbiMode::RuntimeDirect});
  }

  // 9) Tier-1 self-dot (-1.0f lane, intra-block & cross-block), Tier-2 dynamic self-dot, and
  //    negative-control unknown-sign rsq(c0.x).
  auto countSubstr = [](std::string_view text, std::string_view needle) -> size_t {
    size_t count = 0u;
    size_t pos = 0u;
    while ((pos = text.find(needle, pos)) != std::string_view::npos) {
      ++count;
      pos += needle.size();
    }
    return count;
  };
  {
    IrModule m = makeBasePs(0xA1F00009ull);
    std::vector<u32> ids;
    const auto v = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto vx = pushInst(m, ids, ValueType::f32Ty(1u), ExtractLane{v, 0u});
    const auto vy = pushInst(m, ids, ValueType::f32Ty(1u), ExtractLane{v, 1u});
    const auto negOne = pushInst(m, ids, ValueType::f32Ty(1u), ConstFloat{-1.0f});
    const auto dir = pushInst(m, ids, ValueType::f32Ty(3u), ConstructVec{{vx, vy, negOne}, 3u});
    const auto dp = pushInst(m, ids, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, dir, dir});
    const auto r = pushInst(m, ids, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, dp});
    const auto out = pushInst(m, ids, ValueType::f32Ty(4u), Swizzle{r, {0u, 0u, 0u, 0u}, 4u});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, out});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    const auto emitted = emitSsaIrToMetallibWithTrace(
        m, {.fastMath = true, .abiMode = AirAbiMode::Standalone});
    check(emitted.has_value(), "tier1_self_dot_intrablock emit failed");
    check(countSubstr(emitted->trace.traceV1Text, "CALL air.fast_rsqrt") == 1u &&
              countSubstr(emitted->trace.traceV1Text, "CALL air.fast_fmin") == 0u &&
              countSubstr(emitted->trace.traceV1Text, "VSEL ") == 0u,
          "tier1_self_dot_intrablock must emit 1-op air.fast_rsqrt with zero fmin/select");
    const auto verdict = validator.validateTrace(emitted->trace.traceV1Text);
    check(verdict.valid, "tier1_self_dot_intrablock: " + formatVerdict(verdict));
  }
  {
    IrModule m = makeBasePs(0xA1F0000Aull);
    std::vector<u32> ids0, ids1, ids2;
    const auto v = pushInst(m, ids0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto vx = pushInst(m, ids0, ValueType::f32Ty(1u), ExtractLane{v, 0u});
    const auto zero = pushInst(m, ids0, ValueType::f32Ty(1u), ConstFloat{0.0f});
    const auto negOne4 =
        pushInst(m, ids0, ValueType::f32Ty(4u), ConstFloat4{{-1.0f, -1.0f, -1.0f, -1.0f}});
    const auto merged =
        pushInst(m, ids0, ValueType::f32Ty(4u), WriteMaskMerge{v, negOne4, 0x4u});
    const auto cond = pushInst(m, ids0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, vx, zero});
    const auto dp =
        pushInst(m, ids1, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, merged, merged});
    const auto r = pushInst(m, ids1, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, dp});
    const auto res =
        pushInst(m, ids2, ValueType::f32Ty(1u), Phi{{{BlockId{0u}, zero}, {BlockId{1u}, r}}});
    const auto out = pushInst(m, ids2, ValueType::f32Ty(4u), Swizzle{res, {0u, 0u, 0u, 0u}, 4u});
    pushInst(m, ids2, ValueType::voidTy(), StoreOutput{OutputId{0u}, out});
    m.blocks.push_back(
        BasicBlock{BlockId{0u}, "entry", ids0, CondBranch{cond, BlockId{1u}, BlockId{2u}}});
    m.blocks.push_back(BasicBlock{BlockId{1u}, "then", ids1, Branch{BlockId{2u}}});
    m.blocks.push_back(BasicBlock{BlockId{2u}, "merge", ids2, Return{}});
    m.structuredBody = {
        IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {}, BlockId{2u}},
        BlockNode{BlockId{2u}},
    };
    const auto emitted = emitSsaIrToMetallibWithTrace(
        m, {.fastMath = true, .abiMode = AirAbiMode::Standalone});
    check(emitted.has_value(), "tier1_self_dot_crossblock emit failed");
    check(countSubstr(emitted->trace.traceV1Text, "CALL air.fast_rsqrt") == 1u &&
              countSubstr(emitted->trace.traceV1Text, "CALL air.fast_fmin") == 0u &&
              countSubstr(emitted->trace.traceV1Text, "VSEL ") == 0u,
          "tier1_self_dot_crossblock must emit 1-op air.fast_rsqrt with zero fmin/select");
    const auto verdict = validator.validateTrace(emitted->trace.traceV1Text);
    check(verdict.valid, "tier1_self_dot_crossblock: " + formatVerdict(verdict));
  }
  {
    IrModule m = makeBasePs(0xA1F0000Bull);
    std::vector<u32> ids;
    const auto v = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto dp = pushInst(m, ids, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, v, v});
    const auto r = pushInst(m, ids, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, dp});
    const auto out = pushInst(m, ids, ValueType::f32Ty(4u), Swizzle{r, {0u, 0u, 0u, 0u}, 4u});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, out});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    const auto emitted = emitSsaIrToMetallibWithTrace(
        m, {.fastMath = true, .abiMode = AirAbiMode::Standalone});
    check(emitted.has_value(), "tier2_self_dot_dynamic emit failed");
    check(countSubstr(emitted->trace.traceV1Text, "CALL air.fast_rsqrt") == 1u &&
              countSubstr(emitted->trace.traceV1Text, "CALL air.fast_fmin") == 1u &&
              countSubstr(emitted->trace.traceV1Text, "VSEL ") == 0u,
          "tier2_self_dot_dynamic must emit 2-op fmin(rsqrt, FLT_MAX) with zero select");
    const auto verdict = validator.validateTrace(emitted->trace.traceV1Text);
    check(verdict.valid, "tier2_self_dot_dynamic: " + formatVerdict(verdict));
  }
  {
    IrModule m = makeBasePs(0xA1F0000Cull);
    std::vector<u32> ids;
    const auto c0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadConstFloat{0u, std::nullopt});
    const auto c0x = pushInst(m, ids, ValueType::f32Ty(1u), ExtractLane{c0, 0u});
    const auto r = pushInst(m, ids, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, c0x});
    const auto out = pushInst(m, ids, ValueType::f32Ty(4u), Swizzle{r, {0u, 0u, 0u, 0u}, 4u});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, out});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    const auto emitted = emitSsaIrToMetallibWithTrace(
        m, {.fastMath = true, .abiMode = AirAbiMode::Standalone});
    check(emitted.has_value(), "rsq_unknown_sign_strict emit failed");
    check(countSubstr(emitted->trace.traceV1Text, "VSEL ") >= 3u,
          "rsq(c0.x) must preserve strict 3-select guard");
    const auto verdict = validator.validateTrace(emitted->trace.traceV1Text);
    check(verdict.valid, "rsq_unknown_sign_strict: " + formatVerdict(verdict));
  }
}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <path-to-dxmt9-shader-air-validator>\n",
                 argc > 0 ? argv[0] : "dxmt9-shader-air-certified-validation-spec");
    return 2;
  }

  AirValidatorClient validator;
  std::string startErr;
  check(validator.start(argv[1], &startErr),
        std::string("failed to launch validator: ") + argv[1] + " (" + startErr + ")");

  const auto corpus = buildRealShaderCorpus();
  check(corpus.size() >= 25u, "corpus must contain >= 25 distinct real D3DBC shaders");

  std::string traceNe;
  std::string traceNarrow;
  std::string traceVsel;
  std::string traceDiscard;
  std::string traceRcp;
  std::string traceMrt;
  std::string tracePhi;

  std::size_t validCount = 0u;
  for (const auto& sc : corpus) {
    std::string trace;
    const std::string reply = compileAndValidate(validator, sc, &trace);
    if (reply != "VALID") {
      std::fprintf(stderr, "[REJECT] shader=%s reply=%s\n", sc.name.c_str(), reply.c_str());
      fail("real D3DBC shader rejected by Lean validator: " + sc.name + " -> " + reply);
    }
    ++validCount;
    if (sc.name == "ps_3_0_ifc_eq_ne_gt_ge_lt_le") traceNe = trace;
    if (sc.name == "ps_2_0_sparse_yw_narrow") traceNarrow = trace;
    if (sc.name == "ps_3_0_cmp_dp2add_dsx_dsy" || sc.name == "ps_2_0_cmp_dp2add_dsx_dsy") {
      traceVsel = trace;
    }
    if (sc.name == "ps_2_0_texkill_cond_discard") traceDiscard = trace;
    if (sc.name == "vs_2_0_transcendentals") traceRcp = trace;
    if (sc.name == "ps_2_0_mrt_oC0_oC3") traceMrt = trace;
    if (sc.name == "ps_3_0_texkill_with_phi") tracePhi = trace;
  }

  if (traceVsel.empty()) traceVsel = traceNe;

  testFuzzHuntRegressionCases(validator);

  struct MutationCase {
    const char* name;
    std::string base;
    bool (*fn)(std::string&);
  };
  const std::array<MutationCase, 14> mutations = {{
      {"cmp_une_to_one", traceNe, mutateCmpUneToOne},
      {"wrong_narrow_shuffle_lane", traceNarrow, mutateNarrowShuffleLane},
      {"flipped_vselect_operands", traceVsel, mutateSwapVSelect},
      {"deleted_discard_fragment", traceDiscard, mutateDeleteDiscardCall},
      {"unguarded_fast_fdiv_rcp", traceRcp, mutateReplaceRcpWithFastFdiv},
      {"swapped_mrt_insertval_fields", traceMrt, mutateSwapMrtInsertVal},
      {"corrupted_phi_predecessor", tracePhi, mutateCorruptPhiPred},
      {"mtlb_corrupted_magic", traceNe, mutateMtlbMagic},
      {"mtlb_corrupted_sha256", traceNe, mutateMtlbSha256},
      {"mtlb_corrupted_bitcode_byte", traceNe, mutateMtlbBitcodeByte},
      {"mtlb_missing_hex_line", traceNe, mutateStripMtlbHexLine},
      {"mtlb_corrupted_vers", traceNe, mutateMtlbVers},
      {"mtlb_corrupted_vatt_active_bit", traceRcp, mutateMtlbVattActiveBit},
      {"mtlb_corrupted_vaty_typecode", traceRcp, mutateMtlbVatyTypeCode},
  }};

  std::size_t rejectCount = 0u;
  for (const auto& mc : mutations) {
    check(!mc.base.empty(), std::string("missing base trace for mutation: ") + mc.name);
    std::string mutated = mc.base;
    check(mc.fn(mutated), std::string("mutation did not match target record: ") + mc.name);
    const std::string reply = formatVerdict(validator.validateTrace(mutated));
    check(reply.rfind("REJECT", 0) == 0,
          std::string("mutation was not rejected: ") + mc.name + " reply=" + reply);
    ++rejectCount;
  }

  // Verify shared opt-in runtime certification API and env parsing.
  {
    ScopedEnvVar savedMode("DXMT9_CERTIFY_AIR");
    ScopedEnvVar savedPath("DXMT9_CERTIFY_AIR_VALIDATOR");
    ::unsetenv("DXMT9_CERTIFY_AIR");
    check(runtimeAirCertifyMode() == RuntimeAirCertifyMode::Off, "unset must be Off");
    ::setenv("DXMT9_CERTIFY_AIR", "0", 1);
    check(runtimeAirCertifyMode() == RuntimeAirCertifyMode::Off, "0 must be Off");
    ::setenv("DXMT9_CERTIFY_AIR", "1", 1);
    check(runtimeAirCertifyMode() == RuntimeAirCertifyMode::Fallback, "1 must be Fallback");
    ::setenv("DXMT9_CERTIFY_AIR", "fallback", 1);
    check(runtimeAirCertifyMode() == RuntimeAirCertifyMode::Fallback, "fallback must be Fallback");
    ::setenv("DXMT9_CERTIFY_AIR", "strict", 1);
    check(runtimeAirCertifyMode() == RuntimeAirCertifyMode::Strict, "strict must be Strict");
    ::setenv("DXMT9_CERTIFY_AIR", "abort", 1);
    check(runtimeAirCertifyMode() == RuntimeAirCertifyMode::Strict, "abort must be Strict");

    ::setenv("DXMT9_CERTIFY_AIR_VALIDATOR", argv[1], 1);
    resetRuntimeAirCertifyStatsForTest();
    const auto okVerdict = certifyRuntimeAirTrace(traceNe);
    check(okVerdict.valid, "runtime certify valid trace failed: " + okVerdict.reason);
    std::string badTrace = traceNe;
    check(mutateCmpUneToOne(badTrace), "runtime certify mutation failed to apply");
    const auto badVerdict = certifyRuntimeAirTrace(badTrace);
    check(!badVerdict.valid, "runtime certify accepted mutated trace");
    const auto stats = runtimeAirCertifyStats();
    check(stats.validated == 1u && stats.rejected == 1u && stats.validatorErrors == 0u,
          "runtime certify stats mismatch");
  }

  validator.close();
  std::printf("PASS: %zu/%zu real D3DBC shaders VALID, %zu/%zu mutations REJECT\n", validCount,
              corpus.size(), rejectCount, mutations.size());
  return 0;
}
