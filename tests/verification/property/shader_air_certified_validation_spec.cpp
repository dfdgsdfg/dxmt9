// End-to-end certified translation validation spec (`F-SHADER-3.1`..`3.4`).
// Pipes real D3DBC SM1/SM2/SM3 VS & PS shaders through the full production
// pipeline (`decodeD3D9Bytecode -> lowerD3dbcToSsaIr -> optimizeSsaIr ->
// [Standalone / RuntimeDirect+lowerRuntimeAbi] -> emitSsaIrToMetallibWithTrace`)
// and validates every pre-bitstream `TRACE_V1` certificate against the Lean 4
// executable validator (`dxmt9-shader-air-validator`), plus >= 7 programmatic
// mutations verifying fail-closed `REJECT`.

#include "dxmt9/core.hpp"
#include "shader/dxmt9_d3d9_bytecode.hpp"
#include "shader/dxmt9_draw_shader.hpp"
#include "shader/dxmt9_shader_air_emitter.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "shader/dxmt9_shader_runtime_abi.hpp"
#include "shader/dxmt9_shader_ssa_ir.hpp"
#include "shader/dxmt9_shader_translator.hpp"

#include <sys/wait.h>
#include <unistd.h>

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

class ValidatorClient {
public:
  ValidatorClient() = default;
  ~ValidatorClient() { close(); }

  ValidatorClient(const ValidatorClient&) = delete;
  ValidatorClient& operator=(const ValidatorClient&) = delete;

  bool start(const std::string& path) {
    if (::access(path.c_str(), X_OK) != 0) {
      return false;
    }
    int toChild[2]{-1, -1};
    int fromChild[2]{-1, -1};
    if (::pipe(toChild) != 0) return false;
    if (::pipe(fromChild) != 0) {
      ::close(toChild[0]);
      ::close(toChild[1]);
      return false;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
      ::close(toChild[0]);
      ::close(toChild[1]);
      ::close(fromChild[0]);
      ::close(fromChild[1]);
      return false;
    }
    if (pid == 0) {
      ::dup2(toChild[0], STDIN_FILENO);
      ::dup2(fromChild[1], STDOUT_FILENO);
      ::close(toChild[0]);
      ::close(toChild[1]);
      ::close(fromChild[0]);
      ::close(fromChild[1]);
      std::vector<char> argv0(path.begin(), path.end());
      argv0.push_back('\0');
      char* argv[] = {argv0.data(), nullptr};
      ::execv(path.c_str(), argv);
      ::_exit(127);
    }
    ::close(toChild[0]);
    ::close(fromChild[1]);
    pid_ = pid;
    writeFp_ = ::fdopen(toChild[1], "w");
    readFp_ = ::fdopen(fromChild[0], "r");
    if (!writeFp_ || !readFp_) {
      if (!writeFp_) ::close(toChild[1]);
      if (!readFp_) ::close(fromChild[0]);
      close();
      return false;
    }
    return sendLineAndRead("PING") == "PONG";
  }

  std::string validateTrace(const std::string& traceV1Text) {
    check(writeFp_ != nullptr && readFp_ != nullptr, "validator pipe not open");
    check(std::fputs("BEGIN_TRACE\n", writeFp_) >= 0, "write BEGIN_TRACE");
    if (!traceV1Text.empty()) {
      check(std::fwrite(traceV1Text.data(), 1, traceV1Text.size(), writeFp_) == traceV1Text.size(),
            "write trace payload");
      if (traceV1Text.back() != '\n') {
        check(std::fputc('\n', writeFp_) == '\n', "write trailing newline");
      }
    }
    check(std::fputs("END_TRACE\n", writeFp_) >= 0, "write END_TRACE");
    check(std::fflush(writeFp_) == 0, "fflush trace");
    return readLine();
  }

  void close() {
    if (writeFp_) {
      std::fputs("QUIT\n", writeFp_);
      std::fflush(writeFp_);
      std::fclose(writeFp_);
      writeFp_ = nullptr;
    }
    if (readFp_) {
      std::fclose(readFp_);
      readFp_ = nullptr;
    }
    if (pid_ > 0) {
      int status = 0;
      (void)::waitpid(pid_, &status, 0);
      pid_ = -1;
    }
  }

private:
  std::string sendLineAndRead(const char* line) {
    check(writeFp_ != nullptr && readFp_ != nullptr, "validator pipe not open");
    check(std::fprintf(writeFp_, "%s\n", line) >= 0, "write line");
    check(std::fflush(writeFp_) == 0, "fflush line");
    return readLine();
  }

  std::string readLine() {
    std::string out;
    char buf[4096];
    while (std::fgets(buf, sizeof(buf), readFp_) != nullptr) {
      out.append(buf);
      if (!out.empty() && out.back() == '\n') {
        out.pop_back();
        break;
      }
    }
    if (!out.empty() && out.back() == '\r') out.pop_back();
    return out;
  }

  pid_t pid_ = -1;
  std::FILE* writeFp_ = nullptr;
  std::FILE* readFp_ = nullptr;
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

std::string compileAndValidate(ValidatorClient& validator, const ShaderCase& sc,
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
  return validator.validateTrace(emitted->trace.traceV1Text);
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
      .words = {verTok(true, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageNormal, 0),
                dstTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_SUB, 3),
                dstTok(kD3DSPR_TEMP, 1), srcTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_INPUT, 1),
                opTok(kD3DSIO_MUL, 3), dstTok(kD3DSPR_TEMP, 2), srcTok(kD3DSPR_TEMP, 1),
                srcTok(kD3DSPR_CONST, 0), opTok(kD3DSIO_MAD, 4), dstTok(kD3DSPR_TEMP, 3, 0xf, 1u),
                srcTok(kD3DSPR_TEMP, 2), srcTok(kD3DSPR_CONST, 1), srcTok(kD3DSPR_TEMP, 0),
                opTok(kD3DSIO_MIN, 3), dstTok(kD3DSPR_TEMP, 4), srcTok(kD3DSPR_TEMP, 3),
                srcTok(kD3DSPR_CONST, 2), opTok(kD3DSIO_MAX, 3), dstTok(kD3DSPR_TEMP, 5),
                srcTok(kD3DSPR_TEMP, 4), srcTok(kD3DSPR_TEMP, 1, 0xe4, 1u), opTok(kD3DSIO_ABS, 2),
                dstTok(kD3DSPR_RASTOUT, 0), srcTok(kD3DSPR_TEMP, 5), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 5. vs_2_0 dot, crs, lrp, slt, sge, frc
  cases.push_back(ShaderCase{
      .name = "vs_2_0_dot_crs_lrp",
      .vertex = true,
      .words = {verTok(true, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageNormal, 0),
                dstTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_DP3, 3), dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_DP4, 3),
                dstTok(kD3DSPR_TEMP, 1), srcTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_CONST, 0),
                opTok(kD3DSIO_CRS, 3), dstTok(kD3DSPR_TEMP, 2, 0x7), srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_LRP, 4), dstTok(kD3DSPR_TEMP, 3),
                srcTok(kD3DSPR_TEMP, 1), srcTok(kD3DSPR_TEMP, 2), srcTok(kD3DSPR_INPUT, 0),
                opTok(kD3DSIO_SLT, 3), dstTok(kD3DSPR_TEMP, 4), srcTok(kD3DSPR_TEMP, 3),
                srcTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_SGE, 3), dstTok(kD3DSPR_TEMP, 5),
                srcTok(kD3DSPR_TEMP, 4), srcTok(kD3DSPR_CONST, 1), opTok(kD3DSIO_FRC, 2),
                dstTok(kD3DSPR_RASTOUT, 0), srcTok(kD3DSPR_TEMP, 5), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 6. vs_2_0 transcendentals (rcp, rsq, exp, log, pow, sincos, sgn)
  {
    std::vector<u32> w = {verTok(true, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                          dstTok(kD3DSPR_INPUT, 0)};
    pushDef(w, 0, 1.5f, 2.0f, 3.0f, 4.0f);
    w.insert(w.end(), {opTok(kD3DSIO_RCP, 2), dstTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)), opTok(kD3DSIO_RSQ, 2),
                       dstTok(kD3DSPR_TEMP, 1), srcTok(kD3DSPR_INPUT, 0, swz(1, 1, 1, 1)),
                       opTok(kD3DSIO_EXP, 2), dstTok(kD3DSPR_TEMP, 2),
                       srcTok(kD3DSPR_INPUT, 0, swz(2, 2, 2, 2)), opTok(kD3DSIO_LOG, 2),
                       dstTok(kD3DSPR_TEMP, 3), srcTok(kD3DSPR_INPUT, 0, swz(3, 3, 3, 3)),
                       opTok(kD3DSIO_POW, 3), dstTok(kD3DSPR_TEMP, 4),
                       srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)), srcTok(kD3DSPR_CONST, 0),
                       opTok(kD3DSIO_SINCOS, 2), dstTok(kD3DSPR_TEMP, 5, 0x3),
                       srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)), opTok(kD3DSIO_SGN, 4),
                       dstTok(kD3DSPR_TEMP, 6), srcTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_TEMP, 1),
                       srcTok(kD3DSPR_TEMP, 2), opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_TEMP, 7),
                       srcTok(kD3DSPR_TEMP, 3), srcTok(kD3DSPR_TEMP, 4), opTok(kD3DSIO_ADD, 3),
                       dstTok(kD3DSPR_TEMP, 7), srcTok(kD3DSPR_TEMP, 7), srcTok(kD3DSPR_TEMP, 5),
                       opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_RASTOUT, 0), srcTok(kD3DSPR_TEMP, 7),
                       srcTok(kD3DSPR_TEMP, 6), kD3DSIO_END});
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
      .words = {verTok(false, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                dstTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_DP2ADD, 4), dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_INPUT, 1),
                srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)), opTok(kD3DSIO_CMP, 4),
                dstTok(kD3DSPR_TEMP, 1), srcTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_DSX, 2), dstTok(kD3DSPR_TEMP, 2),
                srcTok(kD3DSPR_TEMP, 1), opTok(kD3DSIO_DSY, 2), dstTok(kD3DSPR_TEMP, 3),
                srcTok(kD3DSPR_TEMP, 1), opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_COLOROUT, 0),
                srcTok(kD3DSPR_TEMP, 2), srcTok(kD3DSPR_TEMP, 3), kD3DSIO_END},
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
      .words = {verTok(true, 1, 1), opTok(kD3DSIO_DP4, 3), dstTok(kD3DSPR_RASTOUT, 0, 0x1),
                srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_CONST, 0), opTok(kD3DSIO_DP4, 3),
                dstTok(kD3DSPR_RASTOUT, 0, 0x2), srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_CONST, 1), opTok(kD3DSIO_DP4, 3), dstTok(kD3DSPR_RASTOUT, 0, 0x4),
                srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_CONST, 2), opTok(kD3DSIO_DP4, 3),
                dstTok(kD3DSPR_RASTOUT, 0, 0x8), srcTok(kD3DSPR_INPUT, 0),
                srcTok(kD3DSPR_CONST, 3), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_ATTROUT, 0),
                srcTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_TEXCRDOUT, 0),
                srcTok(kD3DSPR_INPUT, 2), kD3DSIO_END},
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
      .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_DCL, 2), dclTok(0, 0, true, 2u),
                dstTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_TEX, 3, kD3DSI_TEXLD_PROJECT),
                dstTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_TEXTURE, 0), srcTok(kD3DSPR_SAMPLER, 0),
                opTok(kD3DSIO_TEX, 3, kD3DSI_TEXLD_BIAS), dstTok(kD3DSPR_TEMP, 1),
                srcTok(kD3DSPR_TEXTURE, 0), srcTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_ADD, 3),
                dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_TEMP, 1),
                kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 15. ps_3_0 texldl + texldd
  cases.push_back(ShaderCase{
      .name = "ps_3_0_texldl_texldd",
      .vertex = false,
      .words = {verTok(false, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_DCL, 2), dclTok(0, 0, true, 2u),
                dstTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_TEXLDL, 3), dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_TEXLDD, 5),
                dstTok(kD3DSPR_TEMP, 1), srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_SAMPLER, 0),
                srcTok(kD3DSPR_CONST, 0), srcTok(kD3DSPR_CONST, 1), opTok(kD3DSIO_ADD, 3),
                dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_TEMP, 1),
                kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 16. ps_2_0 texcube + tex3d
  cases.push_back(ShaderCase{
      .name = "ps_2_0_texcube_and_volume",
      .vertex = false,
      .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_DCL, 2), dclTok(0, 0, true, 3u),
                dstTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_DCL, 2), dclTok(0, 0, true, 4u),
                dstTok(kD3DSPR_SAMPLER, 1), opTok(kD3DSIO_TEX, 3), dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_TEXTURE, 0), srcTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_TEX, 3),
                dstTok(kD3DSPR_TEMP, 1), srcTok(kD3DSPR_TEXTURE, 0), srcTok(kD3DSPR_SAMPLER, 1),
                opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_TEMP, 1), kD3DSIO_END},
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
      .words = {verTok(false, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                dstTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_IFC, 2, kCmpGt),
                srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)), opTok(kD3DSIO_TEXKILL, 1),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_ELSE, 0), opTok(kD3DSIO_MOV, 2),
                dstTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_CONST, 1), opTok(kD3DSIO_ENDIF, 0),
                opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0),
                kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 19. ps_3_0 ifc all 6 float predicates (eq, ne, gt, ge, lt, le)
  {
    std::vector<u32> w = {verTok(false, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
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
      .words = {verTok(false, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_IFC, 2, kCmpLt),
                srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)), opTok(kD3DSIO_MUL, 3),
                dstTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_CONST, 1),
                opTok(kD3DSIO_ELSE, 0), opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_CONST, 2), opTok(kD3DSIO_ENDIF, 0),
                opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0),
                kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 21. vs_3_0 rep loop with Phi backedge + defi
  {
    std::vector<u32> w = {verTok(true, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                          dstTok(kD3DSPR_INPUT, 0)};
    pushDefi(w, 0, 4, 0, 0, 0);
    w.insert(w.end(),
             {opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_INPUT, 0),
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
    w.insert(w.end(),
             {opTok(kD3DSIO_IF, 1), srcTok(kD3DSPR_CONSTBOOL, 0), opTok(kD3DSIO_MOV, 2),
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
                dstTok(kD3DSPR_RASTOUT, 0), srcTok(kD3DSPR_INPUT, 0),
                srcRelTok(kD3DSPR_CONST, 4), srcTok(kD3DSPR_ADDR, 0, swz(0, 0, 0, 0)), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 25. vs_3_0 scratch array partial/full write + dynamic load
  cases.push_back(ShaderCase{
      .name = "vs_3_0_scratch_array_partial",
      .vertex = true,
      .words = {verTok(true, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOVA, 2), dstTok(kD3DSPR_ADDR, 0, 0x1),
                srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)), opTok(kD3DSIO_MOV, 2),
                dstRelTok(kD3DSPR_TEMP, 0, 0x3), srcTok(kD3DSPR_ADDR, 0, swz(0, 0, 0, 0)),
                srcTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOV, 2), dstRelTok(kD3DSPR_TEMP, 0, 0xf),
                srcTok(kD3DSPR_ADDR, 0, swz(0, 0, 0, 0)), srcTok(kD3DSPR_CONST, 0),
                opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_RASTOUT, 0), srcRelTok(kD3DSPR_TEMP, 0),
                srcTok(kD3DSPR_ADDR, 0, swz(0, 0, 0, 0)), kD3DSIO_END},
      .emitOpts = {.fastMath = true, .abiMode = AirAbiMode::Standalone},
  });

  // 26. ps_2_0 MRT oC0..oC3
  cases.push_back(ShaderCase{
      .name = "ps_2_0_mrt_oC0_oC3",
      .vertex = false,
      .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                dstTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 1),
                dstTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_COLOROUT, 0),
                srcTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_COLOROUT, 1),
                srcTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_COLOROUT, 2),
                srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_INPUT, 1), opTok(kD3DSIO_MUL, 3),
                dstTok(kD3DSPR_COLOROUT, 3), srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_INPUT, 1),
                kD3DSIO_END},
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
        .words = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
                  dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_DCL, 2), dclTok(0, 0, true, 2u),
                  dstTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_DCL, 2), dclTok(0, 0, true, 2u),
                  dstTok(kD3DSPR_SAMPLER, 1), opTok(kD3DSIO_TEX, 3), dstTok(kD3DSPR_TEMP, 0),
                  srcTok(kD3DSPR_TEXTURE, 0), srcTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_TEX, 3),
                  dstTok(kD3DSPR_TEMP, 1), srcTok(kD3DSPR_TEXTURE, 0), srcTok(kD3DSPR_SAMPLER, 1),
                  opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEMP, 0),
                  srcTok(kD3DSPR_TEMP, 1), kD3DSIO_END},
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

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <path-to-dxmt9-shader-air-validator>\n",
                 argc > 0 ? argv[0] : "dxmt9-shader-air-certified-validation-spec");
    return 2;
  }

  ValidatorClient validator;
  check(validator.start(argv[1]), std::string("failed to launch validator: ") + argv[1]);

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

  struct MutationCase {
    const char* name;
    std::string base;
    bool (*fn)(std::string&);
  };
  const std::array<MutationCase, 7> mutations = {{
      {"cmp_une_to_one", traceNe, mutateCmpUneToOne},
      {"wrong_narrow_shuffle_lane", traceNarrow, mutateNarrowShuffleLane},
      {"flipped_vselect_operands", traceVsel, mutateSwapVSelect},
      {"deleted_discard_fragment", traceDiscard, mutateDeleteDiscardCall},
      {"unguarded_fast_fdiv_rcp", traceRcp, mutateReplaceRcpWithFastFdiv},
      {"swapped_mrt_insertval_fields", traceMrt, mutateSwapMrtInsertVal},
      {"corrupted_phi_predecessor", tracePhi, mutateCorruptPhiPred},
  }};

  std::size_t rejectCount = 0u;
  for (const auto& mc : mutations) {
    check(!mc.base.empty(), std::string("missing base trace for mutation: ") + mc.name);
    std::string mutated = mc.base;
    check(mc.fn(mutated), std::string("mutation did not match target record: ") + mc.name);
    const std::string reply = validator.validateTrace(mutated);
    check(reply.rfind("REJECT", 0) == 0,
          std::string("mutation was not rejected: ") + mc.name + " reply=" + reply);
    ++rejectCount;
  }

  validator.close();
  std::printf("PASS: %zu/%zu real D3DBC shaders VALID, %zu/%zu mutations REJECT\n", validCount,
              corpus.size(), rejectCount, mutations.size());
  return 0;
}
