// End-to-end certified translation validation spec for the D3DBC front-end
// (`decodeD3DBytecode` + `lowerD3dbcToSsaIr`, `F-SHADER-5.1`..`5.4`).
// Validates 19 real assembled SM1/SM2/SM3 VS & PS shaders (`LOWER_TRACE_V1`)
// against `dxmt9-shader-d3dbc-validator`, verifies 12 live trace mutations
// fail closed with `REJECT`, and checks `DXMT9_CERTIFY_D3DBC` env parsing & stats.

#include "dxmt9/core.hpp"
#include "dxmt9_shader_test_helpers.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/ir/dxmt9_shader_d3dbc_trace.hpp"
#include "shader/ir/dxmt9_shader_d3dbc_validator_client.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace dxmt9::core;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::d3dbc;
using namespace dxmt9::drawshader;
using namespace dxmt9::ir;

[[noreturn]] void fail(const std::string& msg) {
  std::fprintf(stderr, "shader_d3dbc_certified_validation_spec FAILED: %s\n", msg.c_str());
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

constexpr u32 kCmpGt = 1u;
constexpr u32 kCmpEq = 2u;
constexpr u32 kCmpLe = 6u;

constexpr u32 kUsagePos = 0u;
constexpr u32 kUsageTexcoord = 5u;
constexpr u32 kUsageColor = 10u;

constexpr u32 kRelAddrBit = 1u << 13;
constexpr u32 kPredFlagBit = 1u << 28;
constexpr u32 kDstSat = 1u;
constexpr u32 kSrcNeg = 1u;
constexpr u32 kSrcAbs = 11u;
constexpr u32 kSrcNot = 13u;

u32 encodeRegType(u32 regType) {
  return ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11);
}

u32 verTok(bool vertex, u32 major, u32 minor) {
  return ((vertex ? 0xfffeu : 0xffffu) << 16) | ((major & 0xffu) << 8) | (minor & 0xffu);
}

u32 opTok(u32 opcode, u32 wordCount, u32 controls = 0u, bool predicated = false) {
  return (opcode & 0xffffu) | ((wordCount & 0xfu) << 24) | ((controls & 0xffu) << 16) |
         (predicated ? kPredFlagBit : 0u);
}

u32 dstTok(u32 regType, u32 index, u32 writeMask = 0xfu, u32 modifier = 0u, u32 shift = 0u,
           bool relAddr = false) {
  return (1u << 31) | encodeRegType(regType) | ((shift & 0xfu) << 24) | ((modifier & 0xfu) << 20) |
         ((writeMask & 0xfu) << 16) | (relAddr ? kRelAddrBit : 0u) | (index & 0x7ffu);
}

u32 srcTok(u32 regType, u32 index, u32 swizzle = 0xe4u, u32 modifier = 0u, bool relAddr = false) {
  return (1u << 31) | encodeRegType(regType) | ((modifier & 0xfu) << 24) |
         ((swizzle & 0xffu) << 16) | (relAddr ? kRelAddrBit : 0u) | (index & 0x7ffu);
}

u32 labelTok(u32 index) {
  return (1u << 31) | encodeRegType(kD3DSPR_LABEL) | (index & 0x7ffu);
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

void pushDefI(std::vector<u32>& w, u32 idx, i32 x, i32 y, i32 z, i32 ww) {
  w.push_back(opTok(kD3DSIO_DEFI, 5u));
  w.push_back(dstTok(kD3DSPR_CONSTINT, idx));
  w.push_back(std::bit_cast<u32>(x));
  w.push_back(std::bit_cast<u32>(y));
  w.push_back(std::bit_cast<u32>(z));
  w.push_back(std::bit_cast<u32>(ww));
}

void pushDefB(std::vector<u32>& w, u32 idx, bool b) {
  w.push_back(opTok(kD3DSIO_DEFB, 2u));
  w.push_back(dstTok(kD3DSPR_CONSTBOOL, idx));
  w.push_back(b ? 1u : 0u);
}

void pushDcl(std::vector<u32>& w, u32 usage, u32 usageIdx, u32 regType, u32 regIdx,
             bool sm1 = false) {
  w.push_back(opTok(kD3DSIO_DCL, sm1 ? 0u : 2u));
  w.push_back(dclTok(usage, usageIdx));
  w.push_back(dstTok(regType, regIdx));
}

void pushDclSampler(std::vector<u32>& w, u32 regIdx, u32 texType = 2u) {
  w.push_back(opTok(kD3DSIO_DCL, 2u));
  w.push_back(dclTok(0u, 0u, /*sampler=*/true, texType));
  w.push_back(dstTok(kD3DSPR_SAMPLER, regIdx));
}

struct ShaderCase {
  const char* name;
  bool isVertex;
  bool strictFloat;
  std::vector<u32> words;
};

LowerTranslationTrace lowerWithTraceForCase(const ShaderCase& sc) {
  ShaderBytecode bc;
  std::vector<u8> rawBytes(sc.words.size() * sizeof(u32));
  if (!sc.words.empty()) {
    std::memcpy(rawBytes.data(), sc.words.data(), rawBytes.size());
  }
  bc.bytes = std::move(rawBytes);
  const u64 hash = 0x123456789abcdef0ull ^ sc.words.size();
  bc.hash = hash;
  const ShaderRef ref = ShaderRef::makeBytecode(hash, std::move(bc));
  const ShaderIR dec = dxmt9::translator::test::decodeD3DBytecodeForTest(ref, sc.isVertex, {});
  check(!dec.instructions.empty(), std::string("decode returned empty for ") + sc.name);
  LowerTranslationTrace trace;
  const IrModule ir = lowerD3dbcToSsaIrWithTrace(sc.words, dec, trace, sc.strictFloat);
  check(!ir.hasUnsupportedLowering,
        std::string("lowering failed for ") + sc.name + ": " + ir.diagnostic);
  return trace;
}

std::vector<ShaderCase> buildCorpus() {
  std::vector<ShaderCase> cases;

  // 1. vs_2_0 basic ALU + DEF + oPos / oD0 (output sat)
  {
    std::vector<u32> w = {verTok(true, 2, 0)};
    pushDcl(w, kUsagePos, 0, kD3DSPR_INPUT, 0);
    pushDcl(w, kUsageColor, 0, kD3DSPR_INPUT, 1);
    pushDef(w, 0, 1.0f, 2.0f, 0.5f, 1.0f);
    w.insert(w.end(), {
                          opTok(kD3DSIO_ADD, 3),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          srcTok(kD3DSPR_CONST, 0),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_RASTOUT, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          opTok(kD3DSIO_MUL, 3),
                          dstTok(kD3DSPR_ATTROUT, 0),
                          srcTok(kD3DSPR_INPUT, 1),
                          srcTok(kD3DSPR_CONST, 0),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"vs20_alu_def_sat", true, false, std::move(w)});
  }

  // 2. vs_3_0 o0..o1 (no color output sat) + M4x4, M4x3, M3x4, M3x3, M3x2
  {
    std::vector<u32> w = {verTok(true, 3, 0)};
    pushDcl(w, kUsagePos, 0, kD3DSPR_INPUT, 0);
    pushDcl(w, kUsagePos, 0, kD3DSPR_TEXCRDOUT, 0);
    pushDcl(w, kUsageColor, 0, kD3DSPR_TEXCRDOUT, 1);
    w.insert(w.end(),
             {
                 opTok(kD3DSIO_M4x4, 3),       dstTok(kD3DSPR_TEMP, 0),   srcTok(kD3DSPR_INPUT, 0),
                 srcTok(kD3DSPR_CONST, 0),     opTok(kD3DSIO_M4x3, 3),    dstTok(kD3DSPR_TEMP, 1),
                 srcTok(kD3DSPR_TEMP, 0),      srcTok(kD3DSPR_CONST, 4),  opTok(kD3DSIO_M3x4, 3),
                 dstTok(kD3DSPR_TEMP, 2),      srcTok(kD3DSPR_TEMP, 1),   srcTok(kD3DSPR_CONST, 8),
                 opTok(kD3DSIO_M3x3, 3),       dstTok(kD3DSPR_TEMP, 3),   srcTok(kD3DSPR_TEMP, 2),
                 srcTok(kD3DSPR_CONST, 12),    opTok(kD3DSIO_M3x2, 3),    dstTok(kD3DSPR_TEMP, 4),
                 srcTok(kD3DSPR_TEMP, 3),      srcTok(kD3DSPR_CONST, 16), opTok(kD3DSIO_MOV, 2),
                 dstTok(kD3DSPR_TEXCRDOUT, 0), srcTok(kD3DSPR_TEMP, 0),   opTok(kD3DSIO_MOV, 2),
                 dstTok(kD3DSPR_TEXCRDOUT, 1), srcTok(kD3DSPR_TEMP, 4),   opTok(kD3DSIO_END, 0),
             });
    cases.push_back({"vs30_matrix_ops", true, false, std::move(w)});
  }

  // 3. ps_2_0 strict float emulation (MUL/MAD/DP3/DP4/DP2ADD)
  {
    std::vector<u32> w = {verTok(false, 2, 0)};
    pushDcl(w, kUsageColor, 0, kD3DSPR_INPUT, 0);
    pushDcl(w, kUsageTexcoord, 0, kD3DSPR_TEXCRDOUT, 0);
    w.insert(w.end(), {
                          opTok(kD3DSIO_MUL, 3),         dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),      srcTok(kD3DSPR_CONST, 0),
                          opTok(kD3DSIO_MAD, 4),         dstTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_TEMP, 0),       srcTok(kD3DSPR_TEXCRDOUT, 0),
                          srcTok(kD3DSPR_CONST, 1),      opTok(kD3DSIO_DP3, 3),
                          dstTok(kD3DSPR_TEMP, 2, 0x1u), srcTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_INPUT, 0),      opTok(kD3DSIO_DP4, 3),
                          dstTok(kD3DSPR_TEMP, 2, 0x2u), srcTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_CONST, 0),      opTok(kD3DSIO_DP2ADD, 4),
                          dstTok(kD3DSPR_TEMP, 2, 0x4u), srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),      srcTok(kD3DSPR_CONST, 1, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_MOV, 2),         dstTok(kD3DSPR_COLOROUT, 0),
                          srcTok(kD3DSPR_TEMP, 2),       opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps20_strict_float_mul_dp", false, true, std::move(w)});
  }

  // 4. ps_2_0 RCP/RSQ/EXP/LOGP/POW (broadcast, single-lane, and vector paths)
  {
    std::vector<u32> w = {verTok(false, 2, 0)};
    pushDcl(w, kUsageColor, 0, kD3DSPR_INPUT, 0);
    w.insert(w.end(), {
                          opTok(kD3DSIO_RCP, 2),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_RSQ, 2),
                          dstTok(kD3DSPR_TEMP, 1, 0x2u),
                          srcTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_EXP, 2),
                          dstTok(kD3DSPR_TEMP, 2),
                          srcTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_LOGP, 2),
                          dstTok(kD3DSPR_TEMP, 3, 0x4u),
                          srcTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_POW, 3),
                          dstTok(kD3DSPR_TEMP, 4),
                          srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                          srcTok(kD3DSPR_INPUT, 0, swz(1, 1, 1, 1)),
                          opTok(kD3DSIO_POW, 3),
                          dstTok(kD3DSPR_TEMP, 5),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEMP, 2),
                          opTok(kD3DSIO_ADD, 3),
                          dstTok(kD3DSPR_TEMP, 6),
                          srcTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_TEMP, 3),
                          opTok(kD3DSIO_ADD, 3),
                          dstTok(kD3DSPR_TEMP, 6),
                          srcTok(kD3DSPR_TEMP, 6),
                          srcTok(kD3DSPR_TEMP, 4),
                          opTok(kD3DSIO_ADD, 3),
                          dstTok(kD3DSPR_COLOROUT, 0),
                          srcTok(kD3DSPR_TEMP, 6),
                          srcTok(kD3DSPR_TEMP, 5),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps20_scalar_fast_and_vec_transcendentals", false, false, std::move(w)});
  }

  // 5. vs_1_1 EXPP + LOG (scalar) + LOGP (4-component) + Address a0 floor + rel-addr c[a0+4]
  {
    std::vector<u32> w = {verTok(true, 1, 1)};
    w.insert(w.end(), {
                          opTok(kD3DSIO_EXPP, 0),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_LOG, 0),
                          dstTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_INPUT, 0, swz(1, 1, 1, 1)),
                          opTok(kD3DSIO_LOGP, 0),
                          dstTok(kD3DSPR_TEMP, 3),
                          srcTok(kD3DSPR_INPUT, 0, swz(2, 2, 2, 2)),
                          opTok(kD3DSIO_MOV, 0),
                          dstTok(kD3DSPR_ADDR, 0, 0x1u),
                          srcTok(kD3DSPR_TEMP, 0),
                          opTok(kD3DSIO_MOV, 0),
                          dstTok(kD3DSPR_TEMP, 2),
                          srcTok(kD3DSPR_CONST, 4, 0xe4u, 0u, true),
                          opTok(kD3DSIO_ADD, 0),
                          dstTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_TEMP, 3),
                          opTok(kD3DSIO_ADD, 0),
                          dstTok(kD3DSPR_RASTOUT, 0),
                          srcTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_TEMP, 2),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"vs11_expp_log_implicit_reladdr", true, false, std::move(w)});
  }

  // 6. vs_3_0 LIT + DST + NRM + SINCOS + CRS + FRC + ABS + SGN + SLT + SGE
  {
    std::vector<u32> w = {verTok(true, 3, 0)};
    pushDcl(w, kUsagePos, 0, kD3DSPR_INPUT, 0);
    pushDcl(w, kUsagePos, 0, kD3DSPR_TEXCRDOUT, 0);
    pushDcl(w, kUsageTexcoord, 0, kD3DSPR_TEXCRDOUT, 1);
    w.insert(w.end(), {
                          opTok(kD3DSIO_LIT, 2),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_DST, 3),
                          dstTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_INPUT, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          opTok(kD3DSIO_NRM, 2),
                          dstTok(kD3DSPR_TEMP, 2),
                          srcTok(kD3DSPR_TEMP, 1),
                          opTok(kD3DSIO_SINCOS, 2),
                          dstTok(kD3DSPR_TEMP, 3, 0x3u),
                          srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_CRS, 3),
                          dstTok(kD3DSPR_TEMP, 4),
                          srcTok(kD3DSPR_TEMP, 2),
                          srcTok(kD3DSPR_TEMP, 3),
                          opTok(kD3DSIO_FRC, 2),
                          dstTok(kD3DSPR_TEMP, 5),
                          srcTok(kD3DSPR_TEMP, 4),
                          opTok(kD3DSIO_ABS, 2),
                          dstTok(kD3DSPR_TEMP, 5),
                          srcTok(kD3DSPR_TEMP, 5, 0xe4u, kSrcNeg),
                          opTok(kD3DSIO_SGN, 2),
                          dstTok(kD3DSPR_TEMP, 6),
                          srcTok(kD3DSPR_TEMP, 5),
                          opTok(kD3DSIO_SLT, 3),
                          dstTok(kD3DSPR_TEMP, 7),
                          srcTok(kD3DSPR_TEMP, 6),
                          srcTok(kD3DSPR_CONST, 0, 0xe4u, kSrcAbs),
                          opTok(kD3DSIO_SGE, 3),
                          dstTok(kD3DSPR_TEMP, 7),
                          srcTok(kD3DSPR_TEMP, 7),
                          srcTok(kD3DSPR_CONST, 1),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_TEXCRDOUT, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_TEXCRDOUT, 1),
                          srcTok(kD3DSPR_TEMP, 7),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"vs30_lit_dst_nrm_sincos_crs_math", true, false, std::move(w)});
  }

  // 7. ps_3_0 IF/ELSE/ENDIF with DEFB + IFC + merge Phis
  {
    std::vector<u32> w = {verTok(false, 3, 0)};
    pushDcl(w, kUsageColor, 0, kD3DSPR_INPUT, 0);
    pushDefB(w, 0, true);
    w.insert(w.end(), {
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_IF, 1),
                          srcTok(kD3DSPR_CONSTBOOL, 0),
                          opTok(kD3DSIO_IFC, 2, kCmpGt),
                          srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                          srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_ADD, 3),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          srcTok(kD3DSPR_CONST, 0),
                          opTok(kD3DSIO_ELSE, 0),
                          opTok(kD3DSIO_SUB, 3),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          srcTok(kD3DSPR_CONST, 0),
                          opTok(kD3DSIO_ENDIF, 0),
                          opTok(kD3DSIO_ENDIF, 0),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_COLOROUT, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps30_if_else_ifc_defb_phi", false, false, std::move(w)});
  }

  // 8. ps_3_0 LOOP/ENDLOOP with DEFI + aL rel-addr const read + BREAKC
  {
    std::vector<u32> w = {verTok(false, 3, 0)};
    pushDcl(w, kUsageColor, 0, kD3DSPR_INPUT, 0);
    pushDefI(w, 0, 4, 0, 1, 0);
    w.insert(w.end(), {
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_LOOP, 2),
                          srcTok(kD3DSPR_LOOP, 0),
                          srcTok(kD3DSPR_CONSTINT, 0),
                          opTok(kD3DSIO_ADD, 4),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 0, 0xe4u, 0u, true),
                          srcTok(kD3DSPR_LOOP, 0, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_BREAKC, 2, kCmpGt),
                          srcTok(kD3DSPR_TEMP, 0, swz(0, 0, 0, 0)),
                          srcTok(kD3DSPR_CONST, 1, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_ENDLOOP, 0),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_COLOROUT, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps30_loop_defi_al_breakc", false, false, std::move(w)});
  }

  // 9. ps_3_0 LOOP/ENDLOOP with uniform (non-DEFI) i0 + unconditional BREAK
  {
    std::vector<u32> w = {verTok(false, 3, 0)};
    pushDcl(w, kUsageColor, 0, kD3DSPR_INPUT, 0);
    w.insert(w.end(), {
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_LOOP, 2),
                          srcTok(kD3DSPR_LOOP, 0),
                          srcTok(kD3DSPR_CONSTINT, 0),
                          opTok(kD3DSIO_ADD, 3),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 0),
                          opTok(kD3DSIO_IFC, 2, kCmpEq),
                          srcTok(kD3DSPR_TEMP, 0, swz(0, 0, 0, 0)),
                          srcTok(kD3DSPR_CONST, 1, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_BREAK, 0),
                          opTok(kD3DSIO_ENDIF, 0),
                          opTok(kD3DSIO_ENDLOOP, 0),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_COLOROUT, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps30_loop_uniform_i0_break", false, false, std::move(w)});
  }

  // 10. ps_3_0 REP/ENDREP + BREAKP + SETP (partial mask) + predicated ALU (p0 & !p0)
  {
    std::vector<u32> w = {verTok(false, 3, 0)};
    pushDcl(w, kUsageColor, 0, kD3DSPR_INPUT, 0);
    pushDefI(w, 0, 3, 0, 0, 0);
    w.insert(w.end(), {
                          opTok(kD3DSIO_SETP, 3, kCmpGt),
                          dstTok(kD3DSPR_PREDICATE, 0, 0x3u),
                          srcTok(kD3DSPR_INPUT, 0),
                          srcTok(kD3DSPR_CONST, 0),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_ADD, 4, 0u, true),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_PREDICATE, 0, 0xe4u),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 0),
                          opTok(kD3DSIO_SUB, 4, 0u, true),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_PREDICATE, 0, 0xe4u, kSrcNot),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 1),
                          opTok(kD3DSIO_REP, 1),
                          srcTok(kD3DSPR_CONSTINT, 0),
                          opTok(kD3DSIO_BREAKP, 1),
                          srcTok(kD3DSPR_PREDICATE, 0, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_ENDREP, 0),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_COLOROUT, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps30_rep_breakp_setp_predicated", false, false, std::move(w)});
  }

  // 11. ps_3_0 CALL / CALLNZ / LABEL / RET (acyclic inlining + early CALL_RET)
  {
    std::vector<u32> w = {verTok(false, 3, 0)};
    pushDcl(w, kUsageColor, 0, kD3DSPR_INPUT, 0);
    pushDefB(w, 0, true);
    w.insert(w.end(), {
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_CALL, 1),
                          labelTok(0),
                          opTok(kD3DSIO_CALLNZ, 2),
                          labelTok(1),
                          srcTok(kD3DSPR_CONSTBOOL, 0),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_COLOROUT, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          opTok(kD3DSIO_RET, 0),
                          opTok(kD3DSIO_LABEL, 1),
                          labelTok(0),
                          opTok(kD3DSIO_IFC, 2, kCmpLe),
                          srcTok(kD3DSPR_TEMP, 0, swz(0, 0, 0, 0)),
                          srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_RET, 0),
                          opTok(kD3DSIO_ENDIF, 0),
                          opTok(kD3DSIO_ADD, 3),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 0),
                          opTok(kD3DSIO_RET, 0),
                          opTok(kD3DSIO_LABEL, 1),
                          labelTok(1),
                          opTok(kD3DSIO_MUL, 3),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 1),
                          opTok(kD3DSIO_RET, 0),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps30_call_callnz_early_ret", false, false, std::move(w)});
  }

  // 12. vs_3_0 relative-indexed Temp (Scratch Load/Store) + relative input v#[aL]
  {
    std::vector<u32> w = {verTok(true, 3, 0)};
    pushDcl(w, kUsagePos, 0, kD3DSPR_INPUT, 0);
    pushDcl(w, kUsageTexcoord, 0, kD3DSPR_INPUT, 1);
    pushDcl(w, kUsagePos, 0, kD3DSPR_TEXCRDOUT, 0);
    pushDefI(w, 0, 2, 0, 1, 0);
    w.insert(w.end(), {
                          opTok(kD3DSIO_MOVA, 2),
                          dstTok(kD3DSPR_ADDR, 0, 0x1u),
                          srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_MOV, 3),
                          dstTok(kD3DSPR_TEMP, 0, 0xfu, 0u, 0u, true),
                          srcTok(kD3DSPR_ADDR, 0, swz(0, 0, 0, 0)),
                          srcTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_LOOP, 2),
                          srcTok(kD3DSPR_LOOP, 0),
                          srcTok(kD3DSPR_CONSTINT, 0),
                          opTok(kD3DSIO_ADD, 5),
                          dstTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_TEMP, 0, 0xe4u, 0u, true),
                          srcTok(kD3DSPR_ADDR, 0, swz(0, 0, 0, 0)),
                          srcTok(kD3DSPR_INPUT, 0, 0xe4u, 0u, true),
                          srcTok(kD3DSPR_LOOP, 0, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_ENDLOOP, 0),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_TEXCRDOUT, 0),
                          srcTok(kD3DSPR_TEMP, 1),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"vs30_scratch_temp_and_rel_input", true, false, std::move(w)});
  }

  // 13. ps_2_0 TEX (plain, project, bias) + TEXKILL (SM2 full mask) + DSX/DSY
  {
    std::vector<u32> w = {verTok(false, 2, 0)};
    pushDcl(w, kUsageTexcoord, 0, kD3DSPR_TEXCRDOUT, 0);
    pushDclSampler(w, 0, 2u);
    w.insert(w.end(), {
                          opTok(kD3DSIO_TEX, 3, 0u),    dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEXCRDOUT, 0), srcTok(kD3DSPR_SAMPLER, 0),
                          opTok(kD3DSIO_TEX, 3, 1u),    dstTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_TEXCRDOUT, 0), srcTok(kD3DSPR_SAMPLER, 0),
                          opTok(kD3DSIO_TEX, 3, 2u),    dstTok(kD3DSPR_TEMP, 2),
                          srcTok(kD3DSPR_TEXCRDOUT, 0), srcTok(kD3DSPR_SAMPLER, 0),
                          opTok(kD3DSIO_TEXKILL, 1),    dstTok(kD3DSPR_TEMP, 0, 0xfu),
                          opTok(kD3DSIO_DSX, 2),        dstTok(kD3DSPR_TEMP, 3),
                          srcTok(kD3DSPR_TEMP, 1),      opTok(kD3DSIO_DSY, 2),
                          dstTok(kD3DSPR_TEMP, 4),      srcTok(kD3DSPR_TEMP, 2),
                          opTok(kD3DSIO_ADD, 3),        dstTok(kD3DSPR_COLOROUT, 0),
                          srcTok(kD3DSPR_TEMP, 3),      srcTok(kD3DSPR_TEMP, 4),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps20_tex_variants_texkill_deriv", false, false, std::move(w)});
  }

  // 14. vs_3_0 TEXLDL
  {
    std::vector<u32> w = {verTok(true, 3, 0)};
    pushDcl(w, kUsagePos, 0, kD3DSPR_INPUT, 0);
    pushDcl(w, kUsagePos, 0, kD3DSPR_TEXCRDOUT, 0);
    pushDclSampler(w, 0, 2u);
    w.insert(w.end(), {
                          opTok(kD3DSIO_TEXLDL, 3),
                          dstTok(kD3DSPR_TEXCRDOUT, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          srcTok(kD3DSPR_SAMPLER, 0),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"vs30_texldl", true, false, std::move(w)});
  }

  // 15. ps_3_0 TEXLDD + CMP + LRP + CND
  {
    std::vector<u32> w = {verTok(false, 3, 0)};
    pushDcl(w, kUsageTexcoord, 0, kD3DSPR_INPUT, 0);
    pushDclSampler(w, 0, 2u);
    w.insert(w.end(),
             {
                 opTok(kD3DSIO_TEXLDD, 5),   dstTok(kD3DSPR_TEMP, 0),  srcTok(kD3DSPR_INPUT, 0),
                 srcTok(kD3DSPR_SAMPLER, 0), srcTok(kD3DSPR_CONST, 0), srcTok(kD3DSPR_CONST, 1),
                 opTok(kD3DSIO_CMP, 4),      dstTok(kD3DSPR_TEMP, 1),  srcTok(kD3DSPR_TEMP, 0),
                 srcTok(kD3DSPR_CONST, 0),   srcTok(kD3DSPR_CONST, 1), opTok(kD3DSIO_LRP, 4),
                 dstTok(kD3DSPR_TEMP, 2),    srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_TEMP, 1),
                 srcTok(kD3DSPR_TEMP, 0),    opTok(kD3DSIO_CND, 4),    dstTok(kD3DSPR_COLOROUT, 0),
                 srcTok(kD3DSPR_TEMP, 2),    srcTok(kD3DSPR_TEMP, 1),  srcTok(kD3DSPR_TEMP, 0),
                 opTok(kD3DSIO_END, 0),
             });
    cases.push_back({"ps30_texldd_cmp_lrp_cnd", false, false, std::move(w)});
  }

  // 16. ps_1_1 TEXCOORD, TEX, TEXKILL (SM1 .xyz), shift (_x2/_d2), _sat, r0 -> oC0
  {
    std::vector<u32> w = {verTok(false, 1, 1)};
    w.insert(w.end(), {
                          opTok(kD3DSIO_TEXCOORD, 0),
                          dstTok(kD3DSPR_TEXTURE, 0),
                          opTok(kD3DSIO_TEX, 0),
                          dstTok(kD3DSPR_TEXTURE, 1),
                          opTok(kD3DSIO_TEXKILL, 0),
                          dstTok(kD3DSPR_TEXTURE, 0, 0xfu),
                          opTok(kD3DSIO_ADD, 0),
                          dstTok(kD3DSPR_TEMP, 0, 0xfu, kDstSat, 1u),
                          srcTok(kD3DSPR_TEXTURE, 0),
                          srcTok(kD3DSPR_TEXTURE, 1),
                          opTok(kD3DSIO_MUL, 0),
                          dstTok(kD3DSPR_TEMP, 0, 0xfu, 0u, 15u),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 0),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps11_texcoord_tex_texkill_shift_sat", false, false, std::move(w)});
  }

  // 17. ps_1_1 TEXBEM + TEXBEML + TEXREG2AR + TEXREG2GB
  {
    std::vector<u32> w = {verTok(false, 1, 1)};
    w.insert(
        w.end(),
        {
            opTok(kD3DSIO_TEX, 0),      dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXBEM, 0),
            dstTok(kD3DSPR_TEXTURE, 1), srcTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXBEML, 0),
            dstTok(kD3DSPR_TEXTURE, 2), srcTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXREG2AR, 0),
            dstTok(kD3DSPR_TEXTURE, 3), srcTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXREG2GB, 0),
            dstTok(kD3DSPR_TEXTURE, 4), srcTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_ADD, 0),
            dstTok(kD3DSPR_TEMP, 0),    srcTok(kD3DSPR_TEXTURE, 1), srcTok(kD3DSPR_TEXTURE, 2),
            opTok(kD3DSIO_ADD, 0),      dstTok(kD3DSPR_TEMP, 0),    srcTok(kD3DSPR_TEMP, 0),
            srcTok(kD3DSPR_TEXTURE, 3), opTok(kD3DSIO_ADD, 0),      dstTok(kD3DSPR_TEMP, 0),
            srcTok(kD3DSPR_TEMP, 0),    srcTok(kD3DSPR_TEXTURE, 4), opTok(kD3DSIO_END, 0),
        });
    cases.push_back({"ps11_texbem_texreg2", false, false, std::move(w)});
  }

  // 18. ps_1_3 TEXM3x2PAD + TEXM3x2TEX + TEXM3x2DEPTH + TEXDP3 + TEXDP3TEX
  {
    std::vector<u32> w = {verTok(false, 1, 3)};
    w.insert(
        w.end(),
        {
            opTok(kD3DSIO_TEX, 0),      dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXM3x2PAD, 0),
            dstTok(kD3DSPR_TEXTURE, 1), srcTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXM3x2TEX, 0),
            dstTok(kD3DSPR_TEXTURE, 2), srcTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXM3x2PAD, 0),
            dstTok(kD3DSPR_TEXTURE, 3), srcTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXM3x2DEPTH, 0),
            dstTok(kD3DSPR_TEXTURE, 4), srcTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXDP3, 0),
            dstTok(kD3DSPR_TEXTURE, 5), srcTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXDP3TEX, 0),
            dstTok(kD3DSPR_TEXTURE, 6), srcTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_ADD, 0),
            dstTok(kD3DSPR_TEMP, 0),    srcTok(kD3DSPR_TEXTURE, 2), srcTok(kD3DSPR_TEXTURE, 5),
            opTok(kD3DSIO_ADD, 0),      dstTok(kD3DSPR_TEMP, 0),    srcTok(kD3DSPR_TEMP, 0),
            srcTok(kD3DSPR_TEXTURE, 6), opTok(kD3DSIO_END, 0),
        });
    cases.push_back({"ps13_texm3x2_texdp3", false, false, std::move(w)});
  }

  // 19. ps_1_3 TEXM3x3PAD (x2) + TEXM3x3TEX + TEXM3x3SPEC + TEXM3x3VSPEC + TEXM3x3
  {
    std::vector<u32> w = {verTok(false, 1, 3)};
    w.insert(w.end(), {
                          opTok(kD3DSIO_TEX, 0),        dstTok(kD3DSPR_TEXTURE, 0),
                          opTok(kD3DSIO_TEXM3x3PAD, 0), dstTok(kD3DSPR_TEXTURE, 1),
                          srcTok(kD3DSPR_TEXTURE, 0),   opTok(kD3DSIO_TEXM3x3PAD, 0),
                          dstTok(kD3DSPR_TEXTURE, 2),   srcTok(kD3DSPR_TEXTURE, 0),
                          opTok(kD3DSIO_TEXM3x3TEX, 0), dstTok(kD3DSPR_TEXTURE, 3),
                          srcTok(kD3DSPR_TEXTURE, 0),   opTok(kD3DSIO_TEXM3x3PAD, 0),
                          dstTok(kD3DSPR_TEXTURE, 1),   srcTok(kD3DSPR_TEXTURE, 0),
                          opTok(kD3DSIO_TEXM3x3PAD, 0), dstTok(kD3DSPR_TEXTURE, 2),
                          srcTok(kD3DSPR_TEXTURE, 0),   opTok(kD3DSIO_TEXM3x3SPEC, 0),
                          dstTok(kD3DSPR_TEXTURE, 4),   srcTok(kD3DSPR_TEXTURE, 0),
                          srcTok(kD3DSPR_CONST, 0),     opTok(kD3DSIO_TEXM3x3PAD, 0),
                          dstTok(kD3DSPR_TEXTURE, 1),   srcTok(kD3DSPR_TEXTURE, 0),
                          opTok(kD3DSIO_TEXM3x3PAD, 0), dstTok(kD3DSPR_TEXTURE, 2),
                          srcTok(kD3DSPR_TEXTURE, 0),   opTok(kD3DSIO_TEXM3x3VSPEC, 0),
                          dstTok(kD3DSPR_TEXTURE, 5),   srcTok(kD3DSPR_TEXTURE, 0),
                          opTok(kD3DSIO_TEXM3x3PAD, 0), dstTok(kD3DSPR_TEXTURE, 1),
                          srcTok(kD3DSPR_TEXTURE, 0),   opTok(kD3DSIO_TEXM3x3PAD, 0),
                          dstTok(kD3DSPR_TEXTURE, 2),   srcTok(kD3DSPR_TEXTURE, 0),
                          opTok(kD3DSIO_TEXM3x3, 0),    dstTok(kD3DSPR_TEXTURE, 6),
                          srcTok(kD3DSPR_TEXTURE, 0),   opTok(kD3DSIO_ADD, 0),
                          dstTok(kD3DSPR_TEMP, 0),      srcTok(kD3DSPR_TEXTURE, 3),
                          srcTok(kD3DSPR_TEXTURE, 4),   opTok(kD3DSIO_ADD, 0),
                          dstTok(kD3DSPR_TEMP, 0),      srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEXTURE, 5),   opTok(kD3DSIO_ADD, 0),
                          dstTok(kD3DSPR_TEMP, 0),      srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEXTURE, 6),   opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps13_texm3x3_suite", false, false, std::move(w)});
  }

  // 20. ps_1_4 TEXCOORD + BEM + TEXDEPTH + TEXREG2RGB
  {
    std::vector<u32> w = {verTok(false, 1, 4)};
    w.insert(w.end(), {
                          opTok(kD3DSIO_TEXCOORD, 0),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEXTURE, 0),
                          opTok(kD3DSIO_BEM, 0),
                          dstTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 0),
                          opTok(kD3DSIO_TEXDEPTH, 0),
                          dstTok(kD3DSPR_TEMP, 1),
                          opTok(kD3DSIO_TEXREG2RGB, 0),
                          dstTok(kD3DSPR_TEMP, 2),
                          srcTok(kD3DSPR_TEMP, 0),
                          opTok(kD3DSIO_ADD, 0),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_TEMP, 2),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps14_texcoord_bem_texdepth_reg2rgb", false, false, std::move(w)});
  }

  // Strict float emulation: kD3DSIO_CRS (0*Inf=0 guards) and kD3DSIO_POW (exp==0 -> 1.0 guard).
  {
    std::vector<u32> w = {verTok(false, 2, 0)};
    w.insert(w.end(), {
                          opTok(kD3DSIO_CRS, 3),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 0),
                          srcTok(kD3DSPR_CONST, 1),
                          opTok(kD3DSIO_POW, 3),
                          dstTok(kD3DSPR_TEMP, 1, 0x1u),
                          srcTok(kD3DSPR_CONST, 2, swz(0, 0, 0, 0)),
                          srcTok(kD3DSPR_CONST, 3, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_POW, 3),
                          dstTok(kD3DSPR_TEMP, 2),
                          srcTok(kD3DSPR_CONST, 2),
                          srcTok(kD3DSPR_CONST, 3),
                          opTok(kD3DSIO_ADD, 3),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEMP, 2),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_COLOROUT, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          opTok(kD3DSIO_END, 0),
                      });
    cases.push_back({"ps20_strict_crs_and_pow", false, true, std::move(w)});
  }

  return cases;
}

bool mutateLinePrefix(std::string& trace, std::string_view prefix,
                      const std::function<bool(std::vector<std::string>&)>& fn) {
  std::istringstream iss(trace);
  std::ostringstream oss;
  std::string line;
  bool mutated = false;
  while (std::getline(iss, line)) {
    if (!mutated && line.starts_with(prefix)) {
      std::istringstream ls(line);
      std::vector<std::string> toks;
      std::string tok;
      while (ls >> tok)
        toks.push_back(tok);
      if (fn(toks)) {
        for (size_t k = 0; k < toks.size(); ++k) {
          if (k > 0u) oss << ' ';
          oss << toks[k];
        }
        oss << '\n';
        mutated = true;
        continue;
      }
    }
    oss << line << '\n';
  }
  if (mutated) trace = oss.str();
  return mutated;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    fail("usage: dxmt9-shader-d3dbc-certified-validation-spec <validator-bin>");
  }

  D3dbcValidatorClient validator;
  std::string err;
  if (!validator.start(argv[1], &err)) {
    fail("failed to start D3DBC validator: " + err);
  }

  const auto corpus = buildCorpus();
  check(corpus.size() >= 18u, "expected >= 18 shaders in corpus");

  std::string traceVsDef;
  std::string traceIfDefb;
  std::string traceLoopDefi;
  std::string traceTex;
  std::string tracePs1Sat;

  size_t validCount = 0u;
  for (const auto& sc : corpus) {
    const auto trace = lowerWithTraceForCase(sc);
    const auto verdict = validator.validateLowerTrace(trace.lowerTraceV1Text);
    check(verdict.valid, std::string("shader rejected: ") + sc.name + " reason=" + verdict.reason);
    ++validCount;
    const std::string_view name(sc.name);
    if (name == "vs20_alu_def_sat") traceVsDef = trace.lowerTraceV1Text;
    if (name == "ps30_if_else_ifc_defb_phi") traceIfDefb = trace.lowerTraceV1Text;
    if (name == "ps30_loop_defi_al_breakc") traceLoopDefi = trace.lowerTraceV1Text;
    if (name == "ps20_tex_variants_texkill_deriv") traceTex = trace.lowerTraceV1Text;
    if (name == "ps11_texcoord_tex_texkill_shift_sat") tracePs1Sat = trace.lowerTraceV1Text;
  }

  struct MutationCase {
    const char* name;
    const std::string& base;
    std::function<bool(std::string&)> fn;
  };

  const std::vector<MutationCase> mutations = {
      {"raw_word_flip", traceVsDef,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "RAW_WORDS ", [](auto& t) {
           if (t.size() < 3u) return false;
           t[2] = std::to_string(std::stoul(t[2]) ^ 1u);
           return true;
         });
       }},
      {"decoded_opcode_flip", traceVsDef,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "DINST ", [](auto& t) {
           if (t.size() < 2u) return false;
           t[1] = "999";
           return true;
         });
       }},
      {"def_float_drift", traceVsDef,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "DEF_FLOAT ", [](auto& t) {
           if (t.size() < 3u) return false;
           t[2] = std::to_string(std::stoul(t[2]) ^ 1u);
           return true;
         });
       }},
      {"def_int_drift", traceLoopDefi,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "DEF_I ", [](auto& t) {
           if (t.size() < 3u) return false;
           t[2] = std::to_string(std::stoul(t[2]) + 1u);
           return true;
         });
       }},
      {"def_bool_drift", traceIfDefb,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "DEF_B ", [](auto& t) {
           if (t.size() < 3u) return false;
           t[2] = (t[2] == "0") ? "1" : "0";
           return true;
         });
       }},
      {"in_meta_count_drift", traceVsDef,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "SMP_META ",
                                 [](auto& t) {
                                   (void)t;
                                   return false;
                                 }) ||
                [&]() {
                  const auto pos = tr.find("IN_META ");
                  if (pos == std::string::npos) return false;
                  const auto end = tr.find('\n', pos);
                  tr.erase(pos, (end == std::string::npos) ? tr.size() - pos : (end - pos + 1u));
                  return true;
                }();
       }},
      {"smp_meta_textype_drift", traceTex,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "SMP_META ", [](auto& t) {
           if (t.size() < 4u) return false;
           t[3] = (t[3] == "0") ? "1" : "0";
           return true;
         });
       }},
      {"step_written_val_swap", traceVsDef,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "STEP ", [](auto& t) {
           if (t.size() < 7u || t[6] == "-") return false;
           t[6] = "0";
           return true;
         });
       }},
      {"missing_dst_sat_ir", tracePs1Sat,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "INST ", [](auto& t) {
           if (t.size() < 8u || t[5] != "UN" || t[6] != "13") return false;
           t[6] = "1";  // Change Saturate (13) to Abs (1)
           return true;
         });
       }},
      {"if_cond_val_swap", traceIfDefb,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "IF ", [](auto& t) {
           if (t.size() < 4u) return false;
           t[3] = "0";
           return true;
         });
       }},
      {"loop_missing_dirty_phi", traceLoopDefi,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "DIRTY_PHIS ", [](auto& t) {
           if (t.size() < 5u || t[1] == "0") return false;
           t = {"DIRTY_PHIS", "0"};
           return true;
         });
       }},
      {"loop_clamp_const_drift", traceLoopDefi,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "INST ", [](auto& t) {
           if (t.size() < 7u || t[5] != "CONST_I" || t[6] != "255") return false;
           t[6] = "256";
           return true;
         });
       }},
      {"epilogue_store_output_swap", traceVsDef,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "INST ", [](auto& t) {
           if (t.size() < 8u || t[5] != "STORE_OUT") return false;
           t[7] = "0";
           return true;
         });
       }},
      {"f15_if_swapped_cbr_targets", traceIfDefb,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "BLOCK ", [](auto& t) {
           for (size_t i = 0u; i + 3u < t.size(); ++i) {
             if (t[i] == "TERM_CBR" && t[i + 2u] != t[i + 3u]) {
               std::swap(t[i + 2u], t[i + 3u]);
               return true;
             }
           }
           return false;
         });
       }},
      {"f15_intra_block_use_before_def", traceVsDef,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "BLOCK ", [](auto& t) {
           if (t.size() < 6u) return false;
           const size_t cnt = static_cast<size_t>(std::stoul(t[2]));
           if (cnt < 2u || t.size() < 3u + cnt) return false;
           // Swap last two instructions (storeOutput uses its immediately preceding producer).
           std::swap(t[3u + cnt - 2u], t[3u + cnt - 1u]);
           return true;
         });
       }},
      {"f15_loop_bad_preheader_target", traceLoopDefi,
       [](std::string& tr) {
         return mutateLinePrefix(tr, "BLOCK 0 ", [](auto& t) {
           for (size_t i = 0u; i + 1u < t.size(); ++i) {
             if (t[i] == "TERM_BR") {
               t[i + 1u] = "0";
               return true;
             }
           }
           return false;
         });
       }},
  };

  size_t rejectCount = 0u;
  for (const auto& mc : mutations) {
    check(!mc.base.empty(), std::string("missing base trace for mutation: ") + mc.name);
    std::string mutated = mc.base;
    check(mc.fn(mutated), std::string("mutation did not match target record: ") + mc.name);
    const auto verdict = validator.validateLowerTrace(mutated);
    check(!verdict.valid, std::string("mutation was not rejected: ") + mc.name);
    ++rejectCount;
  }

  // Verify DXMT9_CERTIFY_D3DBC env parsing and stats.
  {
    ScopedEnvVar savedMode("DXMT9_CERTIFY_D3DBC");
    ScopedEnvVar savedPath("DXMT9_CERTIFY_D3DBC_VALIDATOR");
    ::unsetenv("DXMT9_CERTIFY_D3DBC");
    check(runtimeD3dbcCertifyMode() == RuntimeD3dbcCertifyMode::Off, "unset must be Off");
    ::setenv("DXMT9_CERTIFY_D3DBC", "0", 1);
    check(runtimeD3dbcCertifyMode() == RuntimeD3dbcCertifyMode::Off, "0 must be Off");
    ::setenv("DXMT9_CERTIFY_D3DBC", "1", 1);
    check(runtimeD3dbcCertifyMode() == RuntimeD3dbcCertifyMode::Log, "1 must be Log");
    ::setenv("DXMT9_CERTIFY_D3DBC", "log", 1);
    check(runtimeD3dbcCertifyMode() == RuntimeD3dbcCertifyMode::Log, "log must be Log");
    ::setenv("DXMT9_CERTIFY_D3DBC", "strict", 1);
    check(runtimeD3dbcCertifyMode() == RuntimeD3dbcCertifyMode::Strict, "strict must be Strict");
    ::setenv("DXMT9_CERTIFY_D3DBC", "abort", 1);
    check(runtimeD3dbcCertifyMode() == RuntimeD3dbcCertifyMode::Strict, "abort must be Strict");

    ::setenv("DXMT9_CERTIFY_D3DBC_VALIDATOR", argv[1], 1);
    resetRuntimeD3dbcCertifyStatsForTest();
    check(certifyRuntimeLowerTrace(traceVsDef).valid, "runtime lower certify failed");
    std::string bad = traceVsDef;
    check(mutateLinePrefix(bad, "RAW_WORDS ",
                           [](auto& t) {
                             if (t.size() < 3u) return false;
                             t[2] = std::to_string(std::stoul(t[2]) ^ 1u);
                             return true;
                           }),
          "runtime certify mutation failed");
    check(!certifyRuntimeLowerTrace(bad).valid, "runtime lower certify accepted mutated trace");
    const auto stats = runtimeD3dbcCertifyStats();
    check(stats.validated == 1u && stats.rejected == 1u && stats.validatorErrors == 0u,
          "runtime D3DBC certify stats mismatch");
  }

  // R26 regression: SM3.0 PS with >12 input declarations (`inputMeta.length == 13`, `symDepth == 29`).
  {
    std::vector<u32> w = {verTok(false, 3, 0)};
    for (u32 i = 0u; i < 10u; ++i) {
      pushDcl(w, 5u /*TEXCOORD*/, i, kD3DSPR_INPUT, i);
    }
    pushDcl(w, kUsageColor, 0u, kD3DSPR_INPUT, 10u);
    pushDcl(w, kUsageColor, 1u, kD3DSPR_INPUT, 11u);
    pushDcl(w, kUsagePos, 0u, kD3DSPR_MISCTYPE, 0u);
    w.insert(w.end(), {
                          opTok(kD3DSIO_ADD, 3u),
                          dstTok(kD3DSPR_TEMP, 0u),
                          srcTok(kD3DSPR_INPUT, 0u),
                          srcTok(kD3DSPR_INPUT, 11u),
                          opTok(kD3DSIO_MOV, 2u),
                          dstTok(kD3DSPR_COLOROUT, 0u),
                          srcTok(kD3DSPR_TEMP, 0u),
                          opTok(kD3DSIO_END, 0u),
                      });
    ShaderCase manyInputs{"ps30_r26_13_inputs", false, false, std::move(w)};
    const auto trace = lowerWithTraceForCase(manyInputs);
    const auto verdict = validator.validateLowerTrace(trace.lowerTraceV1Text);
    check(verdict.valid, "R26 >12 input D3DBC shader rejected: " + verdict.reason);
  }

  validator.close();
  std::printf("PASS: %zu/%zu shaders VALID across SM1/SM2/SM3 VS+PS, %zu/%zu mutations REJECT\n",
              validCount, corpus.size(), rejectCount, mutations.size());
  return 0;
}
