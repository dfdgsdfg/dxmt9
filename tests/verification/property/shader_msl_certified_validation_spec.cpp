// End-to-end certified translation validation spec for shared SSA IR front-end
// (`optimizeSsaIr`, `lowerRuntimeAbi`) and runtime MSL backend (`tryEmitRuntimeMsl`)
// (`F-SHADER-4.1`..`4.4`). Validates `OPT_TRACE_V1`, `ABI_TRACE_V1`, and
// `MSL_TRACE_V1` against `dxmt9-shader-msl-validator`, tests non-monotonic-ID
// `sincos` fusion ordering, verifies >= 10 live trace mutations fail closed with
// `REJECT`, and checks `DXMT9_CERTIFY_MSL` env parsing & stats.

#include "dxmt9/core.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_trace.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_validator_client.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"
#include "util/dxmt9_lean_validator_process.hpp"

#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace dxmt9::core;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::drawshader;
using namespace dxmt9::ir;
using namespace dxmt9::msl;

[[noreturn]] void fail(const std::string& msg) {
  std::fprintf(stderr, "shader_msl_certified_validation_spec FAILED: %s\n", msg.c_str());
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
constexpr u32 kCmpGe = 3u;
constexpr u32 kCmpLt = 4u;

constexpr u32 kUsagePos = 0u;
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

u32 srcTok(u32 regType, u32 index, u32 swizzle = 0xe4u, u32 modifier = 0u) {
  return (1u << 31) | encodeRegType(regType) | ((modifier & 0xfu) << 24) |
         ((swizzle & 0xffu) << 16) | (index & 0x7ffu);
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

ShaderRef makeShaderRef(std::uint64_t hash, const std::vector<u32>& words) {
  ShaderBytecode code;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  const auto* last = reinterpret_cast<const u8*>(words.data() + words.size());
  code.bytes.assign(first, last);
  code.hash = hash;
  return ShaderRef::makeBytecode(hash, std::move(code));
}

struct CapturedTraces {
  std::string opt;
  std::string abi;
  std::string msl;
};

struct ShaderCase {
  std::string name;
  bool vertex = false;
  bool fastMath = true;
  std::vector<u32> words;
  ShaderSourceContext abiCtx{};
};

std::string formatVerdict(const MslValidatorVerdict& v) {
  return v.valid ? std::string("VALID") : ("REJECT " + v.reason);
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

CapturedTraces compileAndValidateAll(MslValidatorClient& validator, const ShaderCase& sc) {
  const std::uint64_t hash = 0x5EED5EED00000000ull ^ std::hash<std::string>{}(sc.name);
  const ShaderRef ref = makeShaderRef(hash, sc.words);
  ShaderSourceContext ctx = sc.abiCtx;
  if (sc.vertex) {
    ctx.vertexShader = ref;
  } else {
    ctx.pixelShader = ref;
  }

  const auto dec = dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ref, sc.vertex, ctx);
  check(!dec.instructions.empty(), sc.name + ": decoded instructions empty");

  IrModule ir = lowerD3dbcToSsaIr(dec, /*strictFloatEmulation=*/!sc.fastMath);
  const auto vr0 = verifyIr(ir);
  check(vr0.has_value(),
        sc.name + ": pre-opt verifyIr failed: " + (vr0 ? "" : vr0.error().message));

  OptTranslationTrace optTrace;
  optimizeSsaIrWithTrace(ir, optTrace, {}, sc.fastMath);
  const auto vr1 = verifyIr(ir);
  check(vr1.has_value(),
        sc.name + ": post-opt verifyIr failed: " + (vr1 ? "" : vr1.error().message));

  const auto optVerdict = validator.validateOptTrace(optTrace.optTraceV1Text);
  if (!optVerdict.valid) {
    fail(sc.name + " [OPT]: " + formatVerdict(optVerdict));
  }

  AbiTranslationTrace abiTrace;
  lowerRuntimeAbiWithTrace(ir, &dec, ctx, abiTrace, sc.fastMath);
  const auto vr2 = verifyIr(ir);
  check(vr2.has_value(),
        sc.name + ": post-abi verifyIr failed: " + (vr2 ? "" : vr2.error().message));

  const auto abiVerdict = validator.validateAbiTrace(abiTrace.abiTraceV1Text);
  if (!abiVerdict.valid) {
    fail(sc.name + " [ABI]: " + formatVerdict(abiVerdict));
  }

  auto mslRes = tryEmitRuntimeMslWithTrace(ir, sc.fastMath);
  check(mslRes.has_value(),
        sc.name + ": tryEmitRuntimeMslWithTrace failed: " + (mslRes ? "" : mslRes.error()));
  check(!mslRes->mslSource.empty(), sc.name + ": mslSource empty");

  const auto mslVerdict = validator.validateMslTrace(mslRes->trace.mslTraceV1Text);
  if (!mslVerdict.valid) {
    fail(sc.name + " [MSL]: " + formatVerdict(mslVerdict));
  }

  return CapturedTraces{
      .opt = std::move(optTrace.optTraceV1Text),
      .abi = std::move(abiTrace.abiTraceV1Text),
      .msl = std::move(mslRes->trace.mslTraceV1Text),
  };
}

// Programmatic regression test for the `sinCosPairs` ordering fix:
// higher-ID `Sin` appears BEFORE lower-ID `Cos` in `block.instIndices`.
void testNonMonotonicSinCosFusion(MslValidatorClient& validator) {
  IrModule mod;
  mod.stage = D3DShaderStage::Pixel;
  mod.major = 3u;
  mod.minor = 0u;
  mod.hash = 0x123456789abcdef0ull;

  InputDecl in0;
  in0.id = InputId{0u};
  in0.registerIndex = 0u;
  in0.type = ValueType::f32Ty(4u);
  in0.semantic = InputSemantic::Texcoord;
  mod.inputs.push_back(in0);

  OutputDecl out0;
  out0.id = OutputId{0u};
  out0.registerIndex = 0u;
  out0.type = ValueType::f32Ty(4u);
  out0.semantic = OutputSemantic::Color;
  mod.outputs.push_back(out0);

  // inst 0: LoadInput(0)
  mod.instructions.push_back(IrInstruction{ValueId{0u}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, LoadInput{InputId{0u}}});
  // inst 1: Cos(v0) (lower ID, placed LATER in block!)
  mod.instructions.push_back(IrInstruction{ValueId{1u}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, UnaryOp{UnaryKind::Cos, ValueId{0u}}});
  // inst 2: Sin(v0) (higher ID, placed EARLIER in block!)
  mod.instructions.push_back(IrInstruction{ValueId{2u}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, UnaryOp{UnaryKind::Sin, ValueId{0u}}});
  // inst 3: Add(sin=v2, cos=v1)
  mod.instructions.push_back(IrInstruction{ValueId{3u}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false,
                                           BinaryOp{BinaryKind::Add, ValueId{2u}, ValueId{1u}}});
  // inst 4: StoreOutput(0, v3)
  mod.instructions.push_back(IrInstruction{ValueId{}, ValueType::voidTy(), PrecisionHint::Full,
                                           false, StoreOutput{OutputId{0u}, ValueId{3u}}});

  BasicBlock bb0;
  bb0.id = BlockId{0u};
  bb0.label = "entry";
  bb0.instIndices = {0u, 2u, 1u, 3u, 4u};  // Note: 2 (Sin) precedes 1 (Cos)!
  bb0.terminator = Return{};
  mod.blocks.push_back(std::move(bb0));
  mod.structuredBody.push_back(BlockNode{BlockId{0u}});

  IrAbiContract abi;
  abi.colorOutputCount = 1u;
  abi.vsOutLayout.texcoordMask = 1u;
  abi.vsOutLayout.texcoordWidth[0] = 4u;
  mod.abiContract = abi;

  auto vr = verifyIr(mod);
  check(vr.has_value(), "nonmonotonic_sincos: verifyIr failed: " + (vr ? "" : vr.error().message));
  auto res = tryEmitRuntimeMslWithTrace(mod, /*fastMath=*/true);
  check(res.has_value(),
        "nonmonotonic_sincos: tryEmitRuntimeMslWithTrace failed: " + (res ? "" : res.error()));
  check(res->mslSource.find("sincos(") != std::string::npos,
        "nonmonotonic_sincos: expected sincos() fusion in MSL output");
  const auto verdict = validator.validateMslTrace(res->trace.mslTraceV1Text);
  check(verdict.valid, "nonmonotonic_sincos: validator rejected: " + verdict.reason);
}

ShaderSourceContext makeDefaultPsCtx();

void testFuzzHuntRegressionCases(MslValidatorClient& validator) {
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
  auto checkOptAndAbi = [&](const std::string& label, const IrModule& preIr, bool fastMath,
                            bool runAbi = true) {
    check(verifyIr(preIr).has_value(), label + ": pre-opt verifyIr failed");
    IrModule postOpt = preIr;
    OptTranslationTrace optTrace;
    optimizeSsaIrWithTrace(postOpt, optTrace, {}, fastMath);
    check(verifyIr(postOpt).has_value(), label + ": post-opt verifyIr failed");
    const auto ov = validator.validateOptTrace(optTrace.optTraceV1Text);
    check(ov.valid, label + " [OPT]: " + formatVerdict(ov));
    if (runAbi) {
      IrModule postAbi = preIr;
      AbiTranslationTrace abiTrace;
      ShaderSourceContext ctx = makeDefaultPsCtx();
      lowerRuntimeAbiWithTrace(postAbi, nullptr, ctx, abiTrace, fastMath);
      check(verifyIr(postAbi).has_value(), label + ": post-abi verifyIr failed");
      const auto av = validator.validateAbiTrace(abiTrace.abiTraceV1Text);
      check(av.valid, label + " [ABI]: " + formatVerdict(av));
    }
  };
  auto pushInst = [](IrModule& m, std::vector<u32>& ids, ValueType ty, InstPayload p) {
    const u32 id = static_cast<u32>(m.instructions.size());
    const bool isVoid = (ty.scalar == ScalarType::Void);
    m.instructions.push_back(IrInstruction{isVoid ? ValueId{} : ValueId{id}, ty,
                                           PrecisionHint::Full, false, std::move(p)});
    ids.push_back(id);
    return ValueId{id};
  };

  // 1) Abs(Neg(Abs(x))) -> Abs(x)
  {
    IrModule m = makeBasePs(0xF0010001ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto v1 = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, v0});
    const auto v2 = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, v1});
    const auto v3 = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, v2});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, v3});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    checkOptAndAbi("fuzz_abs_neg_abs_fm", m, true);
    checkOptAndAbi("fuzz_abs_neg_abs_st", m, false);
  }

  // 2) Pass 3.5 mixed -0/+0/1/-1/0.25 FMA + confluent add(mul) + strict sat(1 - sat(sat(x)^2))
  {
    IrModule m = makeBasePs(0xF0010002ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto vMix =
        pushInst(m, ids, ValueType::f32Ty(4u), ConstFloat4{{-0.0f, 0.0f, 1.0f, 0.25f}});
    const auto vNeg1 =
        pushInst(m, ids, ValueType::f32Ty(4u), ConstFloat4{{-1.0f, -1.0f, -1.0f, -1.0f}});
    const auto vMul = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, v0, vMix});
    const auto vSub = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, v0, vMul});
    const auto vMad =
        pushInst(m, ids, ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, v0, vNeg1, v0});
    const auto vSq = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, v0, v0});
    const auto vCube = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, v0, vSq});
    const auto vAdd = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, vSq, vCube});
    const auto vOut0 =
        pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, vSub, vMad});
    const auto vOut1 =
        pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, vOut0, vAdd});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, vOut1});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    checkOptAndAbi("fuzz_pass35_mixed_zero_confluent_fma", m, true);
  }
  {
    IrModule m = makeBasePs(0xF0010003ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto vSat0 = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, v0});
    const auto vTwo = pushInst(m, ids, ValueType::f32Ty(4u), ConstFloat4{{2.0f, 2.0f, 2.0f, 2.0f}});
    const auto vPow =
        pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Pow, vSat0, vTwo});
    const auto vSat1 = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, vPow});
    const auto vOne = pushInst(m, ids, ValueType::f32Ty(4u), ConstFloat4{{1.0f, 1.0f, 1.0f, 1.0f}});
    const auto vSub =
        pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, vOne, vSat1});
    const auto vSat2 = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, vSub});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, vSat2});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    checkOptAndAbi("fuzz_strict_sat_one_minus_pow2_sat", m, false);
  }

  // 3) Pass 2C cross-lane scalarization + Pass 2B Cmp(k - x, b, c) / Cmp(k + (-x), b, c)
  {
    IrModule m = makeBasePs(0xF0010004ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto vSplat = pushInst(m, ids, ValueType::f32Ty(4u), Swizzle{v0, {1u, 1u, 1u, 1u}, 4u});
    const auto vOne = pushInst(m, ids, ValueType::f32Ty(4u), ConstFloat4{{1.0f, 1.0f, 1.0f, 1.0f}});
    const auto vSub =
        pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, vOne, vSplat});
    const auto vCmp0 =
        pushInst(m, ids, ValueType::f32Ty(4u), TernaryOp{TernaryKind::Cmp, vSub, v0, vOne});
    const auto vNeg = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, vSplat});
    const auto vAdd = pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, vOne, vNeg});
    const auto vCmp1 =
        pushInst(m, ids, ValueType::f32Ty(4u), TernaryOp{TernaryKind::Cmp, vAdd, v0, vOne});
    const auto vOut =
        pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, vCmp0, vCmp1});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, vOut});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    checkOptAndAbi("fuzz_pass2c_scalarize_and_pass2b_cmp_offsets", m, true);
  }

  // 4) Deep (>8 op) constant-fold chain & dead-branch fold (depth-18 fallback)
  {
    IrModule m = makeBasePs(0xF0010005ull);
    std::vector<u32> ids0, ids1, ids2, ids3;
    const auto v0 = pushInst(m, ids0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto vOne = pushInst(m, ids0, ValueType::f32Ty(1u), ConstFloat{1.0f});
    ValueId acc = vOne;
    for (u32 step = 0u; step < 12u; ++step) {
      acc = pushInst(m, ids0, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, acc, vOne});
    }
    const auto vZero = pushInst(m, ids0, ValueType::f32Ty(1u), ConstFloat{0.0f});
    const auto vCond =
        pushInst(m, ids0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, acc, vZero});
    const auto vThen =
        pushInst(m, ids1, ValueType::f32Ty(4u), ConstFloat4{{1.0f, 0.0f, 0.0f, 1.0f}});
    const auto vElse = pushInst(m, ids2, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, v0});
    const auto vPhi =
        pushInst(m, ids3, ValueType::f32Ty(4u), Phi{{{BlockId{1u}, vThen}, {BlockId{2u}, vElse}}});
    pushInst(m, ids3, ValueType::voidTy(), StoreOutput{OutputId{0u}, vPhi});
    m.blocks.push_back(
        BasicBlock{BlockId{0u}, "entry", ids0, CondBranch{vCond, BlockId{1u}, BlockId{2u}}});
    m.blocks.push_back(BasicBlock{BlockId{1u}, "then", ids1, Branch{BlockId{3u}}});
    m.blocks.push_back(BasicBlock{BlockId{2u}, "else", ids2, Branch{BlockId{3u}}});
    m.blocks.push_back(BasicBlock{BlockId{3u}, "merge", ids3, Return{}});
    IfNode ifn{};
    ifn.condBlock = BlockId{0u};
    ifn.cond = vCond;
    ifn.thenBody.push_back(BlockNode{BlockId{1u}});
    ifn.elseBody.push_back(BlockNode{BlockId{2u}});
    ifn.mergeBlock = BlockId{3u};
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    m.structuredBody.push_back(std::move(ifn));
    m.structuredBody.push_back(BlockNode{BlockId{3u}});
    checkOptAndAbi("fuzz_deep_const_fold_dead_branch", m, true);
  }

  // 5) Dead LoadConstBool DCE'd during lowerRuntimeAbi (usesFsVolatile == false on postIr)
  {
    IrModule m = makeBasePs(0xF0010006ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    (void)pushInst(m, ids, ValueType::boolTy(1u), LoadConstBool{0u});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, v0});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    checkOptAndAbi("fuzz_dead_loadconstbool_abi_dce", m, true);
  }

  // 6) Non-contracted IEEE-754 float32 constant folding for Dp3 (1/3 norm & 2.25e-5 * -1e-5)
  {
    IrModule m = makeBasePs(0xF0010007ull);
    std::vector<u32> ids;
    const auto vThree = pushInst(m, ids, ValueType::f32Ty(1u), ConstFloat{3.0f});
    const auto vThird = pushInst(m, ids, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, vThree});
    const auto vThird4 =
        pushInst(m, ids, ValueType::f32Ty(4u), Swizzle{vThird, {0u, 0u, 0u, 0u}, 4u});
    const auto vDpA =
        pushInst(m, ids, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, vThird4, vThird4});
    const auto vRsq = pushInst(m, ids, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, vDpA});
    const auto vNorm =
        pushInst(m, ids, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, vThird, vRsq});
    const auto vC =
        pushInst(m, ids, ValueType::f32Ty(4u), ConstFloat4{{1e-5f, 1e-5f, 1e-5f, 1e-5f}});
    const auto vNegC = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, vC});
    const auto vWeights =
        pushInst(m, ids, ValueType::f32Ty(4u), ConstFloat4{{-1.0f, 2.0f, 0.25f, 1.0f}});
    const auto vDp4 =
        pushInst(m, ids, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp4, vNegC, vWeights});
    const auto vAbsDp4 = pushInst(m, ids, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, vDp4});
    const auto vAbsDp4_4 =
        pushInst(m, ids, ValueType::f32Ty(4u), Swizzle{vAbsDp4, {0u, 0u, 0u, 0u}, 4u});
    const auto vDpB =
        pushInst(m, ids, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, vAbsDp4_4, vNegC});
    const auto vSum =
        pushInst(m, ids, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, vNorm, vDpB});
    const auto vOut = pushInst(m, ids, ValueType::f32Ty(4u), Swizzle{vSum, {0u, 0u, 0u, 0u}, 4u});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, vOut});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    checkOptAndAbi("fuzz_ieee_dp3_no_fma_contract_fm", m, true);
    checkOptAndAbi("fuzz_ieee_dp3_no_fma_contract_st", m, false);
  }

  // 7) ABI lowering with dead ConstBool{false} branch where Phi survives in postAbi
  {
    IrModule m = makeBasePs(0xF0010008ull);
    std::vector<u32> ids0, ids1, ids2, ids3;
    const auto v0 = pushInst(m, ids0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto v1 = pushInst(m, ids0, ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    const auto vCond = pushInst(m, ids0, ValueType::boolTy(1u), ConstBool{false});
    const auto vThen = pushInst(m, ids1, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, v0});
    const auto vElse = pushInst(m, ids2, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, v0, v1});
    const auto vPhi =
        pushInst(m, ids3, ValueType::f32Ty(4u), Phi{{{BlockId{1u}, vThen}, {BlockId{2u}, vElse}}});
    const auto vSgn = pushInst(m, ids3, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Sgn, vPhi});
    const auto vNeg = pushInst(m, ids3, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, vPhi});
    const auto vAbs = pushInst(m, ids3, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, vNeg});
    const auto vOut =
        pushInst(m, ids3, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, vSgn, vAbs});
    pushInst(m, ids3, ValueType::voidTy(), StoreOutput{OutputId{0u}, vOut});
    m.blocks.push_back(
        BasicBlock{BlockId{0u}, "entry", ids0, CondBranch{vCond, BlockId{1u}, BlockId{2u}}});
    m.blocks.push_back(BasicBlock{BlockId{1u}, "then", ids1, Branch{BlockId{3u}}});
    m.blocks.push_back(BasicBlock{BlockId{2u}, "else", ids2, Branch{BlockId{3u}}});
    m.blocks.push_back(BasicBlock{BlockId{3u}, "merge", ids3, Return{}});
    IfNode ifn{};
    ifn.condBlock = BlockId{0u};
    ifn.cond = vCond;
    ifn.thenBody.push_back(BlockNode{BlockId{1u}});
    ifn.elseBody.push_back(BlockNode{BlockId{2u}});
    ifn.mergeBlock = BlockId{3u};
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    m.structuredBody.push_back(std::move(ifn));
    m.structuredBody.push_back(BlockNode{BlockId{3u}});
    check(verifyIr(m).has_value(), "fuzz_abi_surviving_phi_dead_branch: pre-abi verifyIr failed");
    AbiTranslationTrace abiTrace;
    ShaderSourceContext ctx = makeDefaultPsCtx();
    lowerRuntimeAbiWithTrace(m, nullptr, ctx, abiTrace, /*fastMath=*/true);
    check(verifyIr(m).has_value(), "fuzz_abi_surviving_phi_dead_branch: post-abi verifyIr failed");
    bool sawLivePhi = false;
    for (const auto& inst : m.instructions) {
      if (!inst.dead && std::holds_alternative<Phi>(inst.payload)) {
        sawLivePhi = true;
      }
    }
    check(!sawLivePhi,
          "fuzz_abi_surviving_phi_dead_branch: dead ConstBool{false} branch Phi must collapse "
          "under post-ABI dead-branch elimination");
    const auto av = validator.validateAbiTrace(abiTrace.abiTraceV1Text);
    check(av.valid, "fuzz_abi_surviving_phi_dead_branch [ABI]: " + formatVerdict(av));
  }
  // 7b) ABI lowering with dynamic branch condition where Phi survives in postAbi
  {
    IrModule m = makeBasePs(0xF0010018ull);
    std::vector<u32> ids0, ids1, ids2, ids3;
    const auto v0 = pushInst(m, ids0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto v1 = pushInst(m, ids0, ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    const auto v0x = pushInst(m, ids0, ValueType::f32Ty(1u), ExtractLane{v0, 0u});
    const auto vZero = pushInst(m, ids0, ValueType::f32Ty(1u), ConstFloat{0.0f});
    const auto vCond =
        pushInst(m, ids0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, v0x, vZero});
    const auto vThen = pushInst(m, ids1, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, v0});
    const auto vElse = pushInst(m, ids2, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, v0, v1});
    const auto vPhi =
        pushInst(m, ids3, ValueType::f32Ty(4u), Phi{{{BlockId{1u}, vThen}, {BlockId{2u}, vElse}}});
    const auto vSgn = pushInst(m, ids3, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Sgn, vPhi});
    const auto vNeg = pushInst(m, ids3, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, vPhi});
    const auto vAbs = pushInst(m, ids3, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, vNeg});
    const auto vOut =
        pushInst(m, ids3, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, vSgn, vAbs});
    pushInst(m, ids3, ValueType::voidTy(), StoreOutput{OutputId{0u}, vOut});
    m.blocks.push_back(
        BasicBlock{BlockId{0u}, "entry", ids0, CondBranch{vCond, BlockId{1u}, BlockId{2u}}});
    m.blocks.push_back(BasicBlock{BlockId{1u}, "then", ids1, Branch{BlockId{3u}}});
    m.blocks.push_back(BasicBlock{BlockId{2u}, "else", ids2, Branch{BlockId{3u}}});
    m.blocks.push_back(BasicBlock{BlockId{3u}, "merge", ids3, Return{}});
    IfNode ifn{};
    ifn.condBlock = BlockId{0u};
    ifn.cond = vCond;
    ifn.thenBody.push_back(BlockNode{BlockId{1u}});
    ifn.elseBody.push_back(BlockNode{BlockId{2u}});
    ifn.mergeBlock = BlockId{3u};
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    m.structuredBody.push_back(std::move(ifn));
    m.structuredBody.push_back(BlockNode{BlockId{3u}});
    check(verifyIr(m).has_value(), "fuzz_abi_surviving_phi_dynamic: pre-abi verifyIr failed");
    AbiTranslationTrace abiTrace;
    ShaderSourceContext ctx = makeDefaultPsCtx();
    lowerRuntimeAbiWithTrace(m, nullptr, ctx, abiTrace, /*fastMath=*/true);
    check(verifyIr(m).has_value(), "fuzz_abi_surviving_phi_dynamic: post-abi verifyIr failed");
    bool sawLivePhi = false;
    for (const auto& inst : m.instructions) {
      if (!inst.dead && std::holds_alternative<Phi>(inst.payload)) {
        sawLivePhi = true;
      }
    }
    check(sawLivePhi, "fuzz_abi_surviving_phi_dynamic: expected surviving Phi in postAbi");
    const auto av = validator.validateAbiTrace(abiTrace.abiTraceV1Text);
    check(av.valid, "fuzz_abi_surviving_phi_dynamic [ABI]: " + formatVerdict(av));
  }

  // 8) Pass 2C router-anchor symmetry: WMM(base, Sat(Slt(Neg(swz(deepA, 3)), Neg(Abs(swz(deepB, 3))))), 0xC)
  {
    IrModule m = makeBasePs(0xF0010009ull);
    std::vector<u32> ids;
    const auto v0 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto v1 = pushInst(m, ids, ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    ValueId deepA = v0;
    ValueId deepB = v1;
    for (u32 step = 0u; step < 5u; ++step) {
      const auto aMul = pushInst(m, ids, ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Mul, deepA, (step & 1u) ? v0 : v1});
      deepA = pushInst(m, ids, ValueType::f32Ty(4u),
                       BinaryOp{BinaryKind::Add, aMul, (step & 1u) ? v1 : v0});
      const auto bSub = pushInst(m, ids, ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Sub, deepB, (step & 1u) ? v1 : v0});
      deepB = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, bSub});
    }
    const auto vSwzA = pushInst(m, ids, ValueType::f32Ty(4u), Swizzle{deepA, {3u, 3u, 3u, 3u}, 4u});
    const auto vSwzB = pushInst(m, ids, ValueType::f32Ty(4u), Swizzle{deepB, {3u, 3u, 3u, 3u}, 4u});
    const auto vNegA = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, vSwzA});
    const auto vAbsB = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, vSwzB});
    const auto vNegAbsB = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, vAbsB});
    const auto vSlt =
        pushInst(m, ids, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Slt, vNegA, vNegAbsB});
    const auto vSat = pushInst(m, ids, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, vSlt});
    const auto vOut = pushInst(m, ids, ValueType::f32Ty(4u), WriteMaskMerge{v0, vSat, 0xCu});
    pushInst(m, ids, ValueType::voidTy(), StoreOutput{OutputId{0u}, vOut});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    checkOptAndAbi("fuzz_pass2c_router_anchor_sat_slt", m, /*fastMath=*/false);
  }

  // 9) Negative-zero (-0.0f) in Phi must NOT be misclassified as >= +0.0f (abs(-0.0f) == +0.0f)
  {
    IrModule m = makeBasePs(0xF001000Aull);
    std::vector<u32> ids0, ids1, ids2, ids3;
    const auto v0 = pushInst(m, ids0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const auto vCond = pushInst(m, ids0, ValueType::boolTy(1u), ConstBool{false});
    const auto vC =
        pushInst(m, ids1, ValueType::f32Ty(4u), ConstFloat4{{0.125f, 0.125f, 0.125f, 0.125f}});
    const auto vPos = pushInst(m, ids1, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Max, vC, v0});
    const auto vNegZero =
        pushInst(m, ids2, ValueType::f32Ty(4u), ConstFloat4{{-0.0f, -0.0f, -0.0f, -0.0f}});
    const auto vPhi = pushInst(m, ids3, ValueType::f32Ty(4u),
                               Phi{{{BlockId{1u}, vPos}, {BlockId{2u}, vNegZero}}});
    const auto vAbs = pushInst(m, ids3, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, vPhi});
    pushInst(m, ids3, ValueType::voidTy(), StoreOutput{OutputId{0u}, vAbs});
    m.blocks.push_back(
        BasicBlock{BlockId{0u}, "entry", ids0, CondBranch{vCond, BlockId{1u}, BlockId{2u}}});
    m.blocks.push_back(BasicBlock{BlockId{1u}, "then", ids1, Branch{BlockId{3u}}});
    m.blocks.push_back(BasicBlock{BlockId{2u}, "else", ids2, Branch{BlockId{3u}}});
    m.blocks.push_back(BasicBlock{BlockId{3u}, "merge", ids3, Return{}});
    IfNode ifn{};
    ifn.condBlock = BlockId{0u};
    ifn.cond = vCond;
    ifn.thenBody.push_back(BlockNode{BlockId{1u}});
    ifn.elseBody.push_back(BlockNode{BlockId{2u}});
    ifn.mergeBlock = BlockId{3u};
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    m.structuredBody.push_back(std::move(ifn));
    m.structuredBody.push_back(BlockNode{BlockId{3u}});
    checkOptAndAbi("fuzz_neg_zero_phi_abs_preserved_fm", m, /*fastMath=*/true);
    checkOptAndAbi("fuzz_neg_zero_phi_abs_preserved_st", m, /*fastMath=*/false);

    IrModule opt = m;
    optimizeSsaIr(opt);
    bool sawStore = false;
    for (const auto& inst : opt.instructions) {
      if (inst.dead) continue;
      if (const auto* so = std::get_if<StoreOutput>(&inst.payload)) {
        sawStore = true;
        const auto& src = opt.instructions[so->value.id];
        if (const auto* cf = std::get_if<ConstFloat>(&src.payload)) {
          check(std::bit_cast<u32>(cf->value) == 0x00000000u,
                "fuzz_neg_zero_phi_abs_preserved: expected +0.0f bit pattern (not -0.0f)");
        } else if (const auto* cf4 = std::get_if<ConstFloat4>(&src.payload)) {
          for (u32 lane = 0u; lane < 4u; ++lane) {
            check(std::bit_cast<u32>(cf4->value[lane]) == 0x00000000u,
                  "fuzz_neg_zero_phi_abs_preserved: expected +0.0f bit pattern on all lanes");
          }
        } else {
          check(false, "fuzz_neg_zero_phi_abs_preserved: expected folded +0.0f constant");
        }
      }
    }
    check(sawStore, "fuzz_neg_zero_phi_abs_preserved: StoreOutput must remain live");
  }
}

ShaderSourceContext makeDefaultPsCtx() {
  ShaderSourceContext ctx;
  ctx.fogActive = false;
  ctx.alphaTestActive = false;
  ctx.multisampleMaskActive = false;
  return ctx;
}

ShaderSourceContext makeDefaultVsCtx() {
  ShaderSourceContext ctx;
  ctx.fogActive = false;
  ctx.alphaTestActive = false;
  ctx.multisampleMaskActive = false;
  ctx.useStageInVertexFetch = true;
  ctx.vertexDecl.elements.count = 2u;
  ctx.vertexDecl.elements.data[0] = {
      .stream = 0u, .offset = 0u, .type = 2u, .usage = 0u, .usageIndex = 0u};
  ctx.vertexDecl.elements.data[1] = {
      .stream = 0u, .offset = 12u, .type = 2u, .usage = 3u, .usageIndex = 0u};
  return ctx;
}

std::vector<ShaderCase> buildCorpus() {
  std::vector<ShaderCase> cases;

  // 1. vs_1_1 basic transform (fastMath & strict)
  {
    std::vector<u32> w = {verTok(true, 1, 1),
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
                          kD3DSIO_END};
    cases.push_back({"vs_1_1_basic_fast", true, true, w, makeDefaultVsCtx()});
    cases.push_back({"vs_1_1_basic_strict", true, false, w, makeDefaultVsCtx()});
  }

  // 2. ps_1_4 CND + output clamp
  cases.push_back({
      "ps_1_4_cnd",
      false,
      true,
      {verTok(false, 1, 4), opTok(kD3DSIO_CND, 4), dstTok(kD3DSPR_TEMP, 0),
       srcTok(kD3DSPR_INPUT, 0, swz(3, 3, 3, 3)), srcTok(kD3DSPR_INPUT, 0),
       srcTok(kD3DSPR_CONST, 0), kD3DSIO_END},
      makeDefaultPsCtx(),
  });

  // 3. ps_2_0 const folding + algebraic + CSE + DCE
  {
    std::vector<u32> w = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                          dstTok(kD3DSPR_INPUT, 0)};
    pushDef(w, 0, 1.0f, 2.0f, 3.0f, 4.0f);
    pushDef(w, 1, 0.5f, 0.5f, 0.5f, 0.5f);
    pushDef(w, 2, 0.0f, 0.0f, 0.0f, 0.0f);
    w.insert(w.end(), {opTok(kD3DSIO_ADD, 3),    dstTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_CONST, 2),  // x + 0
                       opTok(kD3DSIO_ADD, 3),    dstTok(kD3DSPR_TEMP, 1),
                       srcTok(kD3DSPR_TEMP, 0),  srcTok(kD3DSPR_CONST, 0),
                       opTok(kD3DSIO_ADD, 3),    dstTok(kD3DSPR_TEMP, 2),
                       srcTok(kD3DSPR_TEMP, 0),  srcTok(kD3DSPR_CONST, 0),  // CSE
                       opTok(kD3DSIO_MUL, 3),    dstTok(kD3DSPR_TEMP, 3),
                       srcTok(kD3DSPR_CONST, 0), srcTok(kD3DSPR_CONST, 1),  // const fold
                       opTok(kD3DSIO_ADD, 3),    dstTok(kD3DSPR_TEMP, 4),
                       srcTok(kD3DSPR_TEMP, 1),  srcTok(kD3DSPR_TEMP, 2),
                       opTok(kD3DSIO_MAD, 4),    dstTok(kD3DSPR_COLOROUT, 0),
                       srcTok(kD3DSPR_TEMP, 4),  srcTok(kD3DSPR_TEMP, 3),
                       srcTok(kD3DSPR_CONST, 1), kD3DSIO_END});
    cases.push_back({"ps_2_0_opt_fold_cse_mad", false, true, w, makeDefaultPsCtx()});
  }

  // 4. ps_3_0 Pass 3 dead-branch folding (IFC on constant condition)
  {
    std::vector<u32> w = {verTok(false, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                          dstTok(kD3DSPR_INPUT, 0)};
    pushDef(w, 0, 2.0f, 1.0f, 0.0f, 1.0f);
    w.insert(w.end(), {opTok(kD3DSIO_IFC, 2, kCmpGt), srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)),
                       srcTok(kD3DSPR_CONST, 0, swz(1, 1, 1, 1)), opTok(kD3DSIO_MOV, 2),
                       dstTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_INPUT, 0), opTok(kD3DSIO_ELSE, 0),
                       opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_TEMP, 0), srcTok(kD3DSPR_CONST, 0),
                       opTok(kD3DSIO_ENDIF, 0), opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_COLOROUT, 0),
                       srcTok(kD3DSPR_TEMP, 0), kD3DSIO_END});
    cases.push_back({"ps_3_0_dead_branch_fold", false, true, w, makeDefaultPsCtx()});
  }

  // 5. ps_3_0 IF/ELSE with explicit ELSE & empty-ELSE edge PHIs + hoisted defs
  {
    std::vector<u32> w = {verTok(false, 3, 0),
                          opTok(kD3DSIO_DCL, 2),
                          dclTok(kUsageColor, 0),
                          dstTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_DCL, 2),
                          dclTok(kUsageTexcoord, 0),
                          dstTok(kD3DSPR_INPUT, 1),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_IFC, 2, kCmpGt),
                          srcTok(kD3DSPR_INPUT, 1, swz(0, 0, 0, 0)),
                          srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)),
                          opTok(kD3DSIO_ADD, 3),
                          dstTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 1),
                          opTok(kD3DSIO_ENDIF, 0),
                          opTok(kD3DSIO_IFC, 2, kCmpLt),
                          srcTok(kD3DSPR_INPUT, 1, swz(1, 1, 1, 1)),
                          srcTok(kD3DSPR_CONST, 0, swz(1, 1, 1, 1)),
                          opTok(kD3DSIO_MUL, 3),
                          dstTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 2),
                          opTok(kD3DSIO_ELSE, 0),
                          opTok(kD3DSIO_SUB, 3),
                          dstTok(kD3DSPR_TEMP, 1),
                          srcTok(kD3DSPR_TEMP, 0),
                          srcTok(kD3DSPR_CONST, 3),
                          opTok(kD3DSIO_ENDIF, 0),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_COLOROUT, 0),
                          srcTok(kD3DSPR_TEMP, 1),
                          kD3DSIO_END};
    cases.push_back({"ps_3_0_if_else_and_empty_else_phi", false, true, w, makeDefaultPsCtx()});
  }

  // 6. ps_3_0 REP + BREAKC + CALL/RET inside nested LOOP
  {
    std::vector<u32> w = {verTok(false, 3, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                          dstTok(kD3DSPR_INPUT, 0)};
    pushDefi(w, 0, 4, 0, 0, 0);
    pushDefi(w, 1, 3, 0, 1, 0);
    pushDef(w, 0, 0.25f, 0.5f, 1.0f, 2.0f);
    w.insert(w.end(), {opTok(kD3DSIO_MOV, 2),
                       dstTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_INPUT, 0),
                       opTok(kD3DSIO_CALL, 1),
                       srcTok(kD3DSPR_LABEL, 0),
                       opTok(kD3DSIO_REP, 1),
                       srcTok(kD3DSPR_CONSTINT, 0),
                       opTok(kD3DSIO_ADD, 3),
                       dstTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)),
                       opTok(kD3DSIO_BREAKC, 2, kCmpGt),
                       srcTok(kD3DSPR_TEMP, 0, swz(0, 0, 0, 0)),
                       srcTok(kD3DSPR_CONST, 0, swz(3, 3, 3, 3)),
                       opTok(kD3DSIO_ENDREP, 0),
                       opTok(kD3DSIO_MOV, 2),
                       dstTok(kD3DSPR_COLOROUT, 0),
                       srcTok(kD3DSPR_TEMP, 0),
                       opTok(kD3DSIO_RET, 0),
                       opTok(kD3DSIO_LABEL, 1),
                       srcTok(kD3DSPR_LABEL, 0),
                       opTok(kD3DSIO_LOOP, 2),
                       srcTok(kD3DSPR_LOOP, 0),
                       srcTok(kD3DSPR_CONSTINT, 1),
                       opTok(kD3DSIO_IFC, 2, kCmpGe),
                       srcTok(kD3DSPR_TEMP, 0, swz(0, 0, 0, 0)),
                       srcTok(kD3DSPR_CONST, 0, swz(2, 2, 2, 2)),
                       opTok(kD3DSIO_RET, 0),
                       opTok(kD3DSIO_ENDIF, 0),
                       opTok(kD3DSIO_ADD, 3),
                       dstTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_CONST, 0, swz(1, 1, 1, 1)),
                       opTok(kD3DSIO_ENDLOOP, 0),
                       opTok(kD3DSIO_RET, 0),
                       kD3DSIO_END});
    cases.push_back({"ps_3_0_rep_breakc_call_nested_loop", false, true, w, makeDefaultPsCtx()});
  }

  // 7. ps_2_0 TEXKILL
  cases.push_back({
      "ps_2_0_texkill",
      false,
      true,
      {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageTexcoord, 0),
       dstTok(kD3DSPR_TEXTURE, 0), opTok(kD3DSIO_TEXKILL, 1), dstTok(kD3DSPR_TEXTURE, 0),
       opTok(kD3DSIO_MOV, 2), dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_TEXTURE, 0), kD3DSIO_END},
      makeDefaultPsCtx(),
  });

  // 8. vs_2_0 sincos + RCP (proven >= 1e-6 fast vs strict) + POW (0.5, non-zero, general)
  {
    std::vector<u32> w = {verTok(true, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                          dstTok(kD3DSPR_INPUT, 0)};
    pushDef(w, 0, 2.0f, 0.5f, 3.0f, 0.0f);
    w.insert(w.end(), {opTok(kD3DSIO_ABS, 2),
                       dstTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_INPUT, 0),
                       opTok(kD3DSIO_ADD, 3),
                       dstTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_TEMP, 0),
                       srcTok(kD3DSPR_CONST, 0, swz(0, 0, 0, 0)),  // >= 2.0 -> vlk == 2!
                       opTok(kD3DSIO_RCP, 2),
                       dstTok(kD3DSPR_TEMP, 1),
                       srcTok(kD3DSPR_TEMP, 0, swz(0, 0, 0, 0)),
                       opTok(kD3DSIO_RCP, 2),
                       dstTok(kD3DSPR_TEMP, 2),
                       srcTok(kD3DSPR_INPUT, 0, swz(1, 1, 1, 1)),  // unguarded -> RCP_SAFE
                       opTok(kD3DSIO_POW, 3),
                       dstTok(kD3DSPR_TEMP, 3),
                       srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                       srcTok(kD3DSPR_CONST, 0, swz(1, 1, 1, 1)),  // pow 0.5
                       opTok(kD3DSIO_POW, 3),
                       dstTok(kD3DSPR_TEMP, 4),
                       srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                       srcTok(kD3DSPR_CONST, 0, swz(2, 2, 2, 2)),  // pow 3.0 (noz)
                       opTok(kD3DSIO_POW, 3),
                       dstTok(kD3DSPR_TEMP, 5),
                       srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                       srcTok(kD3DSPR_CONST, 1, swz(0, 0, 0, 0)),  // pow runtime (safe)
                       opTok(kD3DSIO_SINCOS, 2),
                       dstTok(kD3DSPR_TEMP, 6, 0x3),
                       srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                       opTok(kD3DSIO_ADD, 3),
                       dstTok(kD3DSPR_TEMP, 7),
                       srcTok(kD3DSPR_TEMP, 1),
                       srcTok(kD3DSPR_TEMP, 2),
                       opTok(kD3DSIO_ADD, 3),
                       dstTok(kD3DSPR_TEMP, 7),
                       srcTok(kD3DSPR_TEMP, 7),
                       srcTok(kD3DSPR_TEMP, 3),
                       opTok(kD3DSIO_ADD, 3),
                       dstTok(kD3DSPR_TEMP, 7),
                       srcTok(kD3DSPR_TEMP, 7),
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
    cases.push_back({"vs_2_0_rcp_pow_sincos_fast", true, true, w, makeDefaultVsCtx()});
    cases.push_back({"vs_2_0_rcp_pow_sincos_strict", true, false, w, makeDefaultVsCtx()});
  }

  // 9. VS RawBufferPull + DirectBanks + CompactInt + FlipY + ClipPlanes + PointSize
  {
    ShaderSourceContext ctx = makeDefaultVsCtx();
    ctx.useStageInVertexFetch = false;
    ctx.vsDirectBankedFloat = true;
    ctx.clipPlaneMask = 0x3fu;
    ctx.isPointPrimitive = true;
    std::vector<u32> w = {verTok(true, 3, 0),          opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                          dstTok(kD3DSPR_INPUT, 0),    opTok(kD3DSIO_DCL, 2), dclTok(kUsagePos, 0),
                          dstTok(kD3DSPR_TEXCRDOUT, 0)};
    pushDefi(w, 0, 1, 2, 3, 4);
    w.insert(w.end(), {opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_TEXCRDOUT, 0),
                       srcTok(kD3DSPR_INPUT, 0), srcTok(kD3DSPR_CONST, 200), kD3DSIO_END});
    cases.push_back({"vs_3_0_rawpull_banks_clip_ptsize", true, true, w, ctx});
  }

  // 10. PS DirectBanks + CompactInt + AlphaTest before Fog (with & without FC)
  {
    std::vector<u32> w = {verTok(false, 2, 0), opTok(kD3DSIO_DCL, 2), dclTok(kUsageColor, 0),
                          dstTok(kD3DSPR_INPUT, 0)};
    pushDefi(w, 0, 1, 0, 0, 0);
    w.insert(w.end(), {opTok(kD3DSIO_ADD, 3), dstTok(kD3DSPR_COLOROUT, 0), srcTok(kD3DSPR_INPUT, 0),
                       srcTok(kD3DSPR_CONST, 100), kD3DSIO_END});
    ShaderSourceContext ctxFc = makeDefaultPsCtx();
    ctxFc.psDirectBankedFloat = true;
    ctxFc.alphaTestActive = true;
    ctxFc.fogActive = true;
    ctxFc.useFunctionConstants = true;
    cases.push_back({"ps_2_0_banks_alpha_fog_fc", false, true, w, ctxFc});

    ShaderSourceContext ctxNoFc = ctxFc;
    ctxNoFc.useFunctionConstants = false;
    cases.push_back({"ps_2_0_banks_alpha_fog_nofc", false, true, w, ctxNoFc});
  }

  // 11. PS Samplers: HalfSampleSafe, SampledDepth, ShadowCompare, Fetch4, X8AlphaOne, LodBias,
  // FusedTileInput
  {
    std::vector<u32> w = {
        verTok(false, 3, 0),        opTok(kD3DSIO_DCL, 2),      dclTok(kUsageTexcoord, 0),
        dstTok(kD3DSPR_INPUT, 0),   opTok(kD3DSIO_DCL, 2),      dclTok(0, 0, true, 2u),
        dstTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_DCL, 2),      dclTok(0, 0, true, 2u),
        dstTok(kD3DSPR_SAMPLER, 1), opTok(kD3DSIO_DCL, 2),      dclTok(0, 0, true, 2u),
        dstTok(kD3DSPR_SAMPLER, 2), opTok(kD3DSIO_DCL, 2),      dclTok(0, 0, true, 2u),
        dstTok(kD3DSPR_SAMPLER, 3), opTok(kD3DSIO_TEX, 3),      dstTok(kD3DSPR_TEMP, 0),
        srcTok(kD3DSPR_INPUT, 0),   srcTok(kD3DSPR_SAMPLER, 0), opTok(kD3DSIO_TEX, 3),
        dstTok(kD3DSPR_TEMP, 1),    srcTok(kD3DSPR_INPUT, 0),   srcTok(kD3DSPR_SAMPLER, 1),
        opTok(kD3DSIO_TEX, 3),      dstTok(kD3DSPR_TEMP, 2),    srcTok(kD3DSPR_INPUT, 0),
        srcTok(kD3DSPR_SAMPLER, 2), opTok(kD3DSIO_TEX, 3),      dstTok(kD3DSPR_TEMP, 3),
        srcTok(kD3DSPR_INPUT, 0),   srcTok(kD3DSPR_SAMPLER, 3), opTok(kD3DSIO_ADD, 3),
        dstTok(kD3DSPR_TEMP, 0),    srcTok(kD3DSPR_TEMP, 0),    srcTok(kD3DSPR_TEMP, 1),
        opTok(kD3DSIO_ADD, 3),      dstTok(kD3DSPR_TEMP, 0),    srcTok(kD3DSPR_TEMP, 0),
        srcTok(kD3DSPR_TEMP, 2),    opTok(kD3DSIO_ADD, 3),      dstTok(kD3DSPR_COLOROUT, 0),
        srcTok(kD3DSPR_TEMP, 0),    srcTok(kD3DSPR_TEMP, 3),    kD3DSIO_END};
    ShaderSourceContext ctx = makeDefaultPsCtx();
    ctx.textures[0] = ctx.textures[1] = ctx.textures[2] = ctx.textures[3] = true;
    ctx.halfSampleSafeMask = (1u << 0u);
    ctx.sampledDepthTextureMask = (1u << 1u) | (1u << 2u);
    ctx.shadowCompareMask = (1u << 2u);
    ctx.x8AlphaOneTextureMask = (1u << 0u);
    ctx.samplerLodBias = true;
    ctx.fusedTileInputSamplers[0] = 3u;
    ctx.fusedTileLogicalSlots[0] = 0u;
    cases.push_back({"ps_3_0_sampler_abi_matrix", false, true, w, ctx});

    ShaderSourceContext ctxFetch4 = makeDefaultPsCtx();
    ctxFetch4.textures[0] = ctxFetch4.textures[1] = true;
    ctxFetch4.fetch4SamplerMask = (1u << 0u);
    ctxFetch4.textures[2] = ctxFetch4.textures[3] = true;
    cases.push_back({"ps_3_0_fetch4", false, true, w, ctxFetch4});
  }

  // 12. PS MRT half4 + oDepth + sampleMask + PointCoord + VPos + VFace
  {
    std::vector<u32> w = {verTok(false, 3, 0),
                          opTok(kD3DSIO_DCL, 2),
                          dclTok(kUsageTexcoord, 0),
                          dstTok(kD3DSPR_INPUT, 0),
                          opTok(kD3DSIO_DCL, 2),
                          dclTok(0, 0),
                          dstTok(kD3DSPR_MISCTYPE, 0),
                          opTok(kD3DSIO_DCL, 2),
                          dclTok(0, 0),
                          dstTok(kD3DSPR_MISCTYPE, 1),
                          opTok(kD3DSIO_ADD, 3),
                          dstTok(kD3DSPR_COLOROUT, 0),
                          srcTok(kD3DSPR_INPUT, 0),
                          srcTok(kD3DSPR_MISCTYPE, 0),
                          opTok(kD3DSIO_MUL, 3),
                          dstTok(kD3DSPR_COLOROUT, 1),
                          srcTok(kD3DSPR_INPUT, 0),
                          srcTok(kD3DSPR_MISCTYPE, 1),
                          opTok(kD3DSIO_MOV, 2),
                          dstTok(kD3DSPR_DEPTHOUT, 0, 0x1),
                          srcTok(kD3DSPR_INPUT, 0, swz(0, 0, 0, 0)),
                          kD3DSIO_END};
    ShaderSourceContext ctx = makeDefaultPsCtx();
    ctx.halfColorOutputMask = 0x3u;
    ctx.sampleCount = 4u;
    ctx.multisampleMaskActive = true;
    ctx.pointSpriteEnable = true;
    cases.push_back({"ps_3_0_mrt_half_depth_msaa_vpos_vface_ptcoord", false, true, w, ctx});
  }

  return cases;
}

// Live trace mutation helpers (must all produce `REJECT`).
bool mutateOptPostToPreVal(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("POST_TO_PRE_VAL ", 0) == 0) {
      auto t = splitTokens(ln);
      if (t.size() >= 3u) {
        t[2] = "9999";
        ln = joinTokens(t);
        trace = joinLines(lines);
        return true;
      }
    }
  }
  return false;
}

bool mutateOptDemandedPost(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("DEMANDED_POST ", 0) == 0) {
      auto t = splitTokens(ln);
      if (t.size() >= 3u) {
        t[2] = (t[2] == "0") ? "1" : "0";
        ln = joinTokens(t);
        trace = joinLines(lines);
        return true;
      }
    }
  }
  return false;
}

bool mutateOptDomPre(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("DOM ", 0) == 0) {
      auto t = splitTokens(ln);
      if (t.size() >= 4u) {
        t[3] = "99";
        ln = joinTokens(t);
        trace = joinLines(lines);
        return true;
      }
    }
  }
  return false;
}

bool mutateAbiOverlapHalfDepth(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("ABI_CONTRACT ", 0) == 0) {
      auto t = splitTokens(ln);
      if (t.size() >= 6u) {
        t[2] = "1";  // sampledDepthUsedMask |= 1
        t[5] = "1";  // halfSampleSafeMask |= 1 (illegal overlap!)
        ln = joinTokens(t);
        trace = joinLines(lines);
        return true;
      }
    }
  }
  return false;
}

bool mutateAbiDropUsedSampler(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("ABI_CONTRACT ", 0) == 0) {
      auto t = splitTokens(ln);
      if (t.size() >= 2u && t[1] != "0") {
        t[1] = "0";
        ln = joinTokens(t);
        trace = joinLines(lines);
        return true;
      }
    }
  }
  return false;
}

bool mutateAbiWrongColorCount(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("ABI_CONTRACT ", 0) == 0) {
      auto t = splitTokens(ln);
      if (t.size() >= 15u) {
        t[14] = "7";
        ln = joinTokens(t);
        trace = joinLines(lines);
        return true;
      }
    }
  }
  return false;
}

bool mutateMslCollideBufSlot(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("PARAM BUF ", 0) == 0) {
      auto t = splitTokens(ln);
      if (t.size() == 5u && t[4] != "3") {
        t[4] = "3";  // Collide with ffpVs / ffpPs slot 3
        ln = joinTokens(t);
        trace = joinLines(lines);
        return true;
      }
    }
  }
  return false;
}

bool mutateMslForgeRcpFastStrict(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    auto pos = ln.find("UN RCP_SAFE ");
    if (pos != std::string::npos) {
      ln.replace(pos, std::string_view("UN RCP_SAFE ").size(), "UN RCP_FAST ");
      trace = joinLines(lines);
      return true;
    }
  }
  return false;
}

bool mutateMslCorruptElsePhis(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("ELSE_PHIS ", 0) == 0 || ln.rfind("PHI_COPIES ", 0) == 0) {
      auto t = splitTokens(ln);
      if (t.size() >= 4u) {
        t[3] = "9999";
        ln = joinTokens(t);
        trace = joinLines(lines);
        return true;
      }
    }
  }
  return false;
}

bool mutateMslDropPredecl(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("PREDECL ", 0) == 0) {
      auto t = splitTokens(ln);
      if (t.size() >= 3u) {
        ln = "PREDECL 0";
        trace = joinLines(lines);
        return true;
      }
    }
  }
  return false;
}

bool mutateMslOutOfScopeRead(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("STORE_OUT ", 0) == 0) {
      auto t = splitTokens(ln);
      if (t.size() == 3u) {
        t[2] = "8888";
        ln = joinTokens(t);
        trace = joinLines(lines);
        return true;
      }
    }
  }
  return false;
}

bool mutateMslSincosCollision(std::string& trace) {
  auto lines = splitLines(trace);
  for (auto& ln : lines) {
    if (ln.rfind("SINCOS ", 0) == 0) {
      auto t = splitTokens(ln);
      if (t.size() == 8u) {
        t[2] = t[1];  // cosDst == sinDst!
        ln = joinTokens(t);
        trace = joinLines(lines);
        return true;
      }
    }
  }
  return false;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <path-to-dxmt9-shader-msl-validator>\n",
                 argc > 0 ? argv[0] : "dxmt9-shader-msl-certified-validation-spec");
    return 2;
  }

  MslValidatorClient validator;
  std::string startErr;
  check(validator.start(argv[1], &startErr),
        std::string("failed to launch MSL validator: ") + argv[1] + " (" + startErr + ")");

  const auto corpus = buildCorpus();
  CapturedTraces sampleOpt;
  CapturedTraces sampleIf;
  CapturedTraces sampleStrictRcp;
  CapturedTraces sampleSampler;
  CapturedTraces sampleBanks;

  std::size_t validCount = 0u;
  for (const auto& sc : corpus) {
    const auto traces = compileAndValidateAll(validator, sc);
    ++validCount;
    if (sc.name == "ps_2_0_opt_fold_cse_mad") sampleOpt = traces;
    if (sc.name == "ps_3_0_if_else_and_empty_else_phi") sampleIf = traces;
    if (sc.name == "vs_2_0_rcp_pow_sincos_strict") sampleStrictRcp = traces;
    if (sc.name == "ps_3_0_sampler_abi_matrix") sampleSampler = traces;
    if (sc.name == "ps_2_0_banks_alpha_fog_fc") sampleBanks = traces;
  }

  testNonMonotonicSinCosFusion(validator);
  testFuzzHuntRegressionCases(validator);

  enum class TraceKind { Opt, Abi, Msl };
  struct MutationCase {
    const char* name;
    TraceKind kind;
    std::string base;
    bool (*fn)(std::string&);
  };
  // F14 live ABI_TRACE_V1 mutations on MID_ABI_IR:
  auto mutateMidSection = [](std::string& trace, auto&& fn) -> bool {
    const auto secPos = trace.find("MID_ABI_IR\n");
    if (secPos == std::string::npos) return false;
    const auto endPos = trace.find("END_IR\n", secPos);
    if (endPos == std::string::npos) return false;
    std::string sub = trace.substr(secPos, endPos - secPos);
    if (!fn(sub)) return false;
    trace.replace(secPos, endPos - secPos, sub);
    return true;
  };
  auto mutateAbiMutatedBinOp = [&](std::string& trace) -> bool {
    return mutateMidSection(trace, [](std::string& sub) {
      auto lines = splitLines(sub);
      for (auto& ln : lines) {
        auto toks = splitTokens(ln);
        if (toks.size() >= 8u && toks[0] == "INST" && toks[4] == "0" && toks[5] == "BIN") {
          toks[6] = (toks[6] == "0") ? "2" : "0";
          ln = joinTokens(toks);
          sub = joinLines(lines);
          return true;
        }
      }
      return false;
    });
  };
  auto mutateAbiSwappedBinOperands = [&](std::string& trace) -> bool {
    return mutateMidSection(trace, [](std::string& sub) {
      auto lines = splitLines(sub);
      for (auto& ln : lines) {
        auto toks = splitTokens(ln);
        if (toks.size() >= 9u && toks[0] == "INST" && toks[4] == "0" && toks[5] == "BIN" &&
            toks[7] != toks[8]) {
          std::swap(toks[7], toks[8]);
          ln = joinTokens(toks);
          sub = joinLines(lines);
          return true;
        }
      }
      return false;
    });
  };
  auto mutateAbiKilledNonAllowlisted = [&](std::string& trace) -> bool {
    return mutateMidSection(trace, [](std::string& sub) {
      auto lines = splitLines(sub);
      for (auto& ln : lines) {
        auto toks = splitTokens(ln);
        if (toks.size() >= 8u && toks[0] == "INST" && toks[4] == "0" && toks[5] == "BIN") {
          toks[4] = "1";
          ln = joinTokens(toks);
          sub = joinLines(lines);
          return true;
        }
      }
      return false;
    });
  };
  auto mutateAbiUseBeforeDef = [&](std::string& trace) -> bool {
    return mutateMidSection(trace, [](std::string& sub) {
      auto lines = splitLines(sub);
      for (auto& ln : lines) {
        auto toks = splitTokens(ln);
        if (toks.size() >= 5u && toks[0] == "BLOCK") {
          const size_t cnt = static_cast<size_t>(std::stoul(toks[2]));
          if (cnt >= 2u && toks.size() >= 3u + cnt) {
            std::string binInstId;
            std::string useIdxStr;
            for (const auto& iln : lines) {
              auto itoks = splitTokens(iln);
              if (itoks.size() >= 9u && itoks[0] == "INST" && itoks[4] == "0" &&
                  itoks[5] == "BIN") {
                binInstId = itoks[1];
                useIdxStr = itoks[7];
                break;
              }
            }
            if (!binInstId.empty()) {
              size_t pUse = toks.size(), pBin = toks.size();
              for (size_t i = 0u; i < cnt; ++i) {
                if (toks[3u + i] == useIdxStr) pUse = i;
                if (toks[3u + i] == binInstId) pBin = i;
              }
              if (pUse < pBin && pBin < cnt) {
                std::swap(toks[3u + pUse], toks[3u + pBin]);
                ln = joinTokens(toks);
                sub = joinLines(lines);
                return true;
              }
            }
          }
        }
      }
      return false;
    });
  };
  const std::array<MutationCase, 12> mutations = {{
      {"opt_post_to_pre_val", TraceKind::Opt, sampleOpt.opt, mutateOptPostToPreVal},
      {"opt_demanded_post", TraceKind::Opt, sampleOpt.opt, mutateOptDemandedPost},
      {"opt_dom_pre", TraceKind::Opt, sampleOpt.opt, mutateOptDomPre},
      {"abi_overlap_half_depth", TraceKind::Abi, sampleSampler.abi, mutateAbiOverlapHalfDepth},
      {"abi_drop_used_sampler", TraceKind::Abi, sampleSampler.abi, mutateAbiDropUsedSampler},
      {"abi_wrong_color_count", TraceKind::Abi, sampleSampler.abi, mutateAbiWrongColorCount},
      {"msl_collide_buf_slot", TraceKind::Msl, sampleBanks.msl, mutateMslCollideBufSlot},
      {"msl_forge_rcp_fast_strict", TraceKind::Msl, sampleStrictRcp.msl,
       mutateMslForgeRcpFastStrict},
      {"msl_corrupt_else_phis", TraceKind::Msl, sampleIf.msl, mutateMslCorruptElsePhis},
      {"msl_drop_predecl", TraceKind::Msl, sampleIf.msl, mutateMslDropPredecl},
      {"msl_out_of_scope_read", TraceKind::Msl, sampleOpt.msl, mutateMslOutOfScopeRead},
      {"msl_sincos_collision", TraceKind::Msl, sampleStrictRcp.msl, mutateMslSincosCollision},
  }};

  std::size_t rejectCount = 0u;
  for (const auto& mc : mutations) {
    check(!mc.base.empty(), std::string("missing base trace for mutation: ") + mc.name);
    std::string mutated = mc.base;
    check(mc.fn(mutated), std::string("mutation did not match target record: ") + mc.name);
    MslValidatorVerdict verdict;
    if (mc.kind == TraceKind::Opt)
      verdict = validator.validateOptTrace(mutated);
    else if (mc.kind == TraceKind::Abi)
      verdict = validator.validateAbiTrace(mutated);
    else
      verdict = validator.validateMslTrace(mutated);
    const std::string reply = formatVerdict(verdict);
    check(reply.rfind("REJECT", 0) == 0,
          std::string("mutation was not rejected: ") + mc.name + " reply=" + reply);
    ++rejectCount;
  }

  for (const auto& [name, fn] :
       std::vector<std::pair<const char*, std::function<bool(std::string&)>>>{
           {"abi_mutated_binary_op", mutateAbiMutatedBinOp},
           {"abi_swapped_bin_operands", mutateAbiSwappedBinOperands},
           {"abi_killed_non_allowlisted", mutateAbiKilledNonAllowlisted},
           {"abi_intra_block_use_before_def", mutateAbiUseBeforeDef},
       }) {
    std::string mutated = sampleOpt.abi;
    check(fn(mutated), std::string("F14 mutation did not match target record: ") + name);
    const auto verdict = validator.validateAbiTrace(mutated);
    const std::string reply = formatVerdict(verdict);
    check(reply.rfind("REJECT", 0) == 0,
          std::string("F14 mutation was not rejected: ") + name + " reply=" + reply);
    ++rejectCount;
  }

  // Verify DXMT9_CERTIFY_MSL env parsing and stats.
  {
    ScopedEnvVar savedMode("DXMT9_CERTIFY_MSL");
    ScopedEnvVar savedPath("DXMT9_CERTIFY_MSL_VALIDATOR");
    ::unsetenv("DXMT9_CERTIFY_MSL");
    check(runtimeMslCertifyMode() == RuntimeMslCertifyMode::Off, "unset must be Off");
    ::setenv("DXMT9_CERTIFY_MSL", "0", 1);
    check(runtimeMslCertifyMode() == RuntimeMslCertifyMode::Off, "0 must be Off");
    ::setenv("DXMT9_CERTIFY_MSL", "1", 1);
    check(runtimeMslCertifyMode() == RuntimeMslCertifyMode::Log, "1 must be Log");
    ::setenv("DXMT9_CERTIFY_MSL", "log", 1);
    check(runtimeMslCertifyMode() == RuntimeMslCertifyMode::Log, "log must be Log");
    ::setenv("DXMT9_CERTIFY_MSL", "strict", 1);
    check(runtimeMslCertifyMode() == RuntimeMslCertifyMode::Strict, "strict must be Strict");
    ::setenv("DXMT9_CERTIFY_MSL", "abort", 1);
    check(runtimeMslCertifyMode() == RuntimeMslCertifyMode::Strict, "abort must be Strict");

    ::setenv("DXMT9_CERTIFY_MSL_VALIDATOR", argv[1], 1);
    resetRuntimeMslCertifyStatsForTest();
    check(certifyRuntimeOptTrace(sampleOpt.opt).valid, "runtime opt certify failed");
    check(certifyRuntimeAbiTrace(sampleSampler.abi).valid, "runtime abi certify failed");
    check(certifyRuntimeMslTrace(sampleBanks.msl).valid, "runtime msl certify failed");
    std::string bad = sampleOpt.opt;
    check(mutateOptDemandedPost(bad), "runtime certify mutation failed");
    check(!certifyRuntimeOptTrace(bad).valid, "runtime opt certify accepted mutated trace");
    const auto stats = runtimeMslCertifyStats();
    check(stats.optValidated == 1u && stats.abiValidated == 1u && stats.mslValidated == 1u &&
              stats.rejected == 1u && stats.validatorErrors == 0u,
          "runtime MSL certify stats mismatch");
  }

  // F27 regression: validator client enforces DXMT9_CERTIFY_TIMEOUT_MS and fails closed.
  {
    const char* tmpDir = std::getenv("TMPDIR");
    const std::string baseTmp = (tmpDir && tmpDir[0] != '\0') ? std::string(tmpDir) : "/tmp";
    const std::string sep = (!baseTmp.empty() && baseTmp.back() == '/') ? "" : "/";
    const std::string mockPath = baseTmp + sep + "dxmt9_mock_slow_validator_" +
                                 std::to_string(static_cast<unsigned long>(::getpid())) + ".sh";
    std::FILE* fp = std::fopen(mockPath.c_str(), "w");
    check(fp != nullptr, "F27 failed to create mock slow validator script");
    std::fputs("#!/bin/sh\nread line\nif [ \"$line\" = \"PING\" ]; then echo PONG; fi\nsleep 5\n",
               fp);
    std::fclose(fp);
    check(::chmod(mockPath.c_str(), 0755) == 0, "F27 failed to chmod mock slow validator");
    ScopedEnvVar savedTimeout("DXMT9_CERTIFY_TIMEOUT_MS");
    ::setenv("DXMT9_CERTIFY_TIMEOUT_MS", "2000", 1);
    MslValidatorClient slowClient;
    std::string slowErr;
    const bool started = slowClient.start(mockPath, &slowErr);
    check(started, "F27 mock slow validator failed PING handshake: " + slowErr);
    ::setenv("DXMT9_CERTIFY_TIMEOUT_MS", "150", 1);
    const auto t0 = std::chrono::steady_clock::now();
    const auto verdict = slowClient.validateOptTrace(sampleOpt.opt);
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();
    slowClient.close();
    ::unlink(mockPath.c_str());
    check(!verdict.valid, "F27 timed-out validator must fail closed");
    check(elapsedMs < 1500,
          "F27 client timeout took too long: " + std::to_string(elapsedMs) + "ms");
  }

  // W0.3: VS 3.0 VTF with float R/RG and X8 one-fill passes Dxmt9MslValidator,
  // and PS depth sampler on slot 0 never leaks isDepthSample onto VS VTF slot 0.
  {
    std::vector<u32> vsWords;
    vsWords.push_back(verTok(true, 3u, 0u));
    vsWords.push_back(opTok(kD3DSIO_DCL, 2u));
    vsWords.push_back(dclTok(kUsagePos, 0u));
    vsWords.push_back(dstTok(kD3DSPR_INPUT, 0u));
    vsWords.push_back(opTok(kD3DSIO_DCL, 2u));
    vsWords.push_back(dclTok(kUsageTexcoord, 0u));
    vsWords.push_back(dstTok(kD3DSPR_INPUT, 1u));
    vsWords.push_back(opTok(kD3DSIO_DCL, 2u));
    vsWords.push_back(dclTok(0u, 0u, /*sampler=*/true, 2u));
    vsWords.push_back(dstTok(kD3DSPR_SAMPLER, 0u));
    vsWords.push_back(opTok(kD3DSIO_DCL, 2u));
    vsWords.push_back(dclTok(kUsagePos, 0u));
    vsWords.push_back(dstTok(dxmt9::api_constants::kD3DSPR_OUTPUT, 0u));
    vsWords.push_back(opTok(kD3DSIO_TEXLDL, 3u));
    vsWords.push_back(dstTok(dxmt9::api_constants::kD3DSPR_OUTPUT, 0u));
    vsWords.push_back(srcTok(kD3DSPR_INPUT, 1u));
    vsWords.push_back(srcTok(kD3DSPR_SAMPLER, 0u));
    vsWords.push_back(opTok(kD3DSIO_END, 0u));

    const ShaderRef vtfRef = makeShaderRef(0x5EED030100000001ull, vsWords);
    ShaderSourceContext vtfCtx = makeDefaultVsCtx();
    vtfCtx.vertexDecl.elements.data[1].usage = kUsageTexcoord;
    vtfCtx.vertexShader = vtfRef;
    vtfCtx.sampledDepthTextureMask = 1u;  // PS slot 0 depth must NOT leak to VS VTF slot 0
    vtfCtx.x8AlphaOneTextureMask = (1u << 16u);
    vtfCtx.floatRtOneFillPacked = (1ull << 32u);
    const auto vtfDec = dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(
        vtfRef, /*isVertex=*/true, vtfCtx);
    check(!vtfDec.instructions.empty(), "W0.3 VS VTF decode failed");

    IrModule vtfIr = lowerD3dbcToSsaIr(vtfDec, /*strictFloatEmulation=*/false);
    AbiTranslationTrace vtfAbiTrace;
    lowerRuntimeAbiWithTrace(vtfIr, &vtfDec, vtfCtx, vtfAbiTrace, /*fastMath=*/true);
    const auto vtfMsl = tryEmitRuntimeMslWithTrace(vtfIr, /*fastMath=*/true);
    check(vtfMsl.has_value() && !vtfAbiTrace.abiTraceV1Text.empty(),
          "W0.3 VS VTF trace emission failed");
    const auto vtfVerdict = validator.validateAbiTrace(vtfAbiTrace.abiTraceV1Text);
    check(vtfVerdict.valid,
          "W0.3 VS VTF R32F+X8 one-fill ABI trace rejected: " + vtfVerdict.reason);
    const auto vtfMslVerdict = validator.validateMslTrace(vtfMsl->trace.mslTraceV1Text);
    check(vtfMslVerdict.valid,
          "W0.3 VS VTF R32F+X8 one-fill MSL trace rejected: " + vtfMslVerdict.reason);
    check(vtfAbiTrace.abiTraceV1Text.find("VEC ") != std::string::npos,
          "W0.3 VS VTF ABI trace missing VEC one-fill");
    check(vtfAbiTrace.abiTraceV1Text.find("SAMPLER 0 0 0 0 0 -") != std::string::npos,
          "W0.3 VS VTF sampler 0 trace missing expected non-depth line");
    check(vtfAbiTrace.abiTraceV1Text.find("SAMPLER 0 0 1 ") == std::string::npos,
          "W0.3 PS depth slot 0 leaked onto VS VTF slot 0");
    // Also verify G16R16F (code 2) on VS VTF slot 0.
    vtfCtx.x8AlphaOneTextureMask = 0u;
    vtfCtx.floatRtOneFillPacked = (2ull << 32u);
    IrModule vtfRgIr = lowerD3dbcToSsaIr(vtfDec, /*strictFloatEmulation=*/false);
    AbiTranslationTrace vtfRgAbiTrace;
    lowerRuntimeAbiWithTrace(vtfRgIr, &vtfDec, vtfCtx, vtfRgAbiTrace, /*fastMath=*/true);
    const auto vtfRgMsl = tryEmitRuntimeMslWithTrace(vtfRgIr, /*fastMath=*/true);
    check(vtfRgMsl.has_value() && validator.validateAbiTrace(vtfRgAbiTrace.abiTraceV1Text).valid &&
              validator.validateMslTrace(vtfRgMsl->trace.mslTraceV1Text).valid,
          "W0.3 VS VTF G16R16F one-fill ABI/MSL trace rejected");
  }

  // W1.5: LeanValidatorProcess resilience (missing binary, PING, child crash EOF).
  {
    dxmt9::util::LeanValidatorProcess proc;
    std::string err;
    check(!proc.start("/nonexistent/dxmt9-missing-validator", &err) && !proc.isRunning(),
          "W1.5 missing validator must fail closed");
    check(proc.start(argv[1], &err) && proc.isRunning(),
          "W1.5 LeanValidatorProcess PING handshake failed: " + err);
    std::string pong;
    check(proc.sendLineAndRead("PING", pong) && pong == "PONG",
          "W1.5 LeanValidatorProcess PING/PONG failed");
    proc.close();
    check(!proc.isRunning(), "W1.5 closed LeanValidatorProcess must not report running");

    const char* tmpDir = std::getenv("TMPDIR");
    const std::string baseTmp = (tmpDir && tmpDir[0] != '\0') ? std::string(tmpDir) : "/tmp";
    const std::string sep = (!baseTmp.empty() && baseTmp.back() == '/') ? "" : "/";
    const std::string crashPath = baseTmp + sep + "dxmt9_mock_crash_validator_" +
                                  std::to_string(static_cast<unsigned long>(::getpid())) + ".sh";
    std::FILE* fp = std::fopen(crashPath.c_str(), "w");
    check(fp != nullptr, "W1.5 failed to create mock crashing validator script");
    std::fputs("#!/bin/sh\nread line\necho PONG\nread line\nexit 1\n", fp);
    std::fclose(fp);
    check(::chmod(crashPath.c_str(), 0755) == 0, "W1.5 failed to chmod mock crash script");
    check(proc.start(crashPath, &err), "W1.5 mock crash script failed PING: " + err);
    const auto crashReply = proc.sendBlock("BEGIN_OPT_TRACE", "END_OPT_TRACE", "DUMMY\n");
    ::unlink(crashPath.c_str());
    check(!crashReply.valid && !proc.isRunning(),
          "W1.5 crashed validator must fail closed and close cleanly");
  }

  validator.close();
  std::printf(
      "PASS: %zu/%zu shaders VALID across OPT/ABI/MSL + nonmonotonic sincos, %zu/%zu mutations "
      "REJECT\n",
      validCount, corpus.size(), rejectCount, mutations.size() + 4u);
  return 0;
}
