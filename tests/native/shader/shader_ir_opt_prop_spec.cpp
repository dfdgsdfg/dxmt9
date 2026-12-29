#include "dxmt9_shader_test_helpers.hpp"
#include "dxmt9/core.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_trace.hpp"
#include "shader/runtime_abi/dxmt9_shader_pp_narrow.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"
#include "shader/generated/dxmt9_pp_narrow_tables.generated.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "ssa_opt_diff_abi.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::ir;

namespace {

[[noreturn]] void fail(std::string message) {
  throw std::runtime_error(std::move(message));
}

void check(bool condition, std::string_view message) {
  if (!condition) {
    fail(std::string(message));
  }
}

void checkContains(std::string_view haystack, std::string_view needle, std::string_view msg) {
  if (haystack.find(needle) == std::string_view::npos) {
    fail(std::string(msg) + " (missing '" + std::string(needle) + "')");
  }
}

void checkNotContains(std::string_view haystack, std::string_view needle, std::string_view msg) {
  if (haystack.find(needle) != std::string_view::npos) {
    fail(std::string(msg) + " (unexpected '" + std::string(needle) + "')");
  }
}

u32 encodeRegisterType(u32 regType) {
  return ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11);
}

u32 makeVersionToken(bool vertex, u32 major, u32 minor) {
  return ((vertex ? 0xfffeu : 0xffffu) << 16) | ((major & 0xffu) << 8) | (minor & 0xffu);
}

u32 makeInst(u32 opcode, u32 operandCount, u32 controls = 0u) {
  return (opcode & 0xffffu) | ((operandCount & 0xfu) << 24) | ((controls & 0xffu) << 16);
}

u32 makeDst(u32 regType, u32 index, u32 writeMask = 0xfu, u32 modifier = 0u) {
  return (1u << 31) | encodeRegisterType(regType) | ((modifier & 0xfu) << 20) |
         ((writeMask & 0xfu) << 16) | (index & 0x7ffu);
}

u32 makeSrc(u32 regType, u32 index, u32 swizzle = 0xe4u, u32 modifier = 0u, bool rel = false) {
  return (1u << 31) | encodeRegisterType(regType) | ((modifier & 0xfu) << 24) |
         (rel ? (1u << 13) : 0u) | ((swizzle & 0xffu) << 16) | (index & 0x7ffu);
}

u32 makeSwizzle(u8 x, u8 y, u8 z, u8 w) {
  return static_cast<u32>(x & 3u) | (static_cast<u32>(y & 3u) << 2) |
         (static_cast<u32>(z & 3u) << 4) | (static_cast<u32>(w & 3u) << 6);
}

u32 makeDcl(u32 usage, u32 usageIndex, bool texSampler = false) {
  if (texSampler) {
    return (1u << 31) | (2u << 27);
  }
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16);
}

void emitDef(std::vector<u32>& words, u32 regIdx, float x, float y, float z, float w) {
  words.push_back(makeInst(kD3DSIO_DEF, 5u));
  words.push_back(makeDst(kD3DSPR_CONST, regIdx));
  words.push_back(std::bit_cast<u32>(x));
  words.push_back(std::bit_cast<u32>(y));
  words.push_back(std::bit_cast<u32>(z));
  words.push_back(std::bit_cast<u32>(w));
}

ShaderRef makeShaderRef(u64 hash, std::span<const u32> words) {
  ShaderBytecode code;
  code.hash = hash;
  const auto* p = reinterpret_cast<const std::uint8_t*>(words.data());
  code.bytes.assign(p, p + words.size() * sizeof(u32));
  return ShaderRef::makeBytecode(hash, std::move(code));
}

struct IrVmVal {
  std::array<float, 4> f{};
  std::array<i32, 4> i{};
  u32 u = 0u;
  bool b = false;
};

std::map<OutputSemantic, std::array<float, 4>> evalSsaIr(
    const IrModule& mod, const std::array<std::array<float, 4>, 4>& inputVecs,
    const std::array<std::array<float, 4>, 8>& constFloats) {
  std::vector<IrVmVal> vals(mod.instructions.size());
  std::map<OutputSemantic, std::array<float, 4>> outs;
  std::vector<std::array<float, 4>> scratches;
  u32 totalScratch = 0u;
  for (const auto& s : mod.scratches)
    totalScratch += s.count;
  scratches.assign(std::max(1u, totalScratch), {});

  u32 prevBb = kInvalidId;
  u32 curBb = 0u;
  for (u32 step = 0u; step < 4096u; ++step) {
    const auto& bb = mod.blocks[curBb];
    for (u32 idx : bb.instIndices) {
      const auto& inst = mod.instructions[idx];
      if (inst.dead) continue;
      IrVmVal out{};
      std::visit(
          [&](const auto& p) {
            using T = std::decay_t<decltype(p)>;
            if constexpr (std::is_same_v<T, ConstFloat>) {
              out.f[0] = p.value;
            } else if constexpr (std::is_same_v<T, ConstFloat4>) {
              out.f = p.value;
            } else if constexpr (std::is_same_v<T, ConstInt>) {
              out.i[0] = p.value;
            } else if constexpr (std::is_same_v<T, ConstUInt>) {
              out.u = p.value;
            } else if constexpr (std::is_same_v<T, ConstBool>) {
              out.b = p.value;
            } else if constexpr (std::is_same_v<T, LoadInput>) {
              const u32 r = mod.inputs[p.input.id].registerIndex % 4u;
              out.f = inputVecs[r];
            } else if constexpr (std::is_same_v<T, LoadConstFloat>) {
              i32 cIdx = static_cast<i32>(p.index);
              if (p.relAddr.has_value()) cIdx += vals[p.relAddr->id].i[0];
              cIdx = std::clamp<i32>(cIdx, 0, 7);
              out.f = constFloats[static_cast<size_t>(cIdx)];
            } else if constexpr (std::is_same_v<T, LoadConstInt>) {
              if (auto it = mod.defInts.find(p.index); it != mod.defInts.end()) out.i = it->second;
            } else if constexpr (std::is_same_v<T, LoadConstBool>) {
              if (auto it = mod.defBools.find(p.index); it != mod.defBools.end())
                out.b = it->second;
            } else if constexpr (std::is_same_v<T, UnaryOp>) {
              const auto& s = vals[p.src.id];
              if (p.op == UnaryKind::FloatToInt) {
                for (u8 c = 0u; c < inst.type.lanes; ++c)
                  out.i[c] = static_cast<i32>(std::round(s.f[c]));
              } else if (p.op == UnaryKind::IntToFloat) {
                for (u8 c = 0u; c < inst.type.lanes; ++c)
                  out.f[c] = static_cast<float>(s.i[c]);
              } else if (p.op == UnaryKind::Not) {
                out.b = !s.b;
              } else {
                for (u8 c = 0u; c < inst.type.lanes; ++c) {
                  const float x = s.f[c];
                  switch (p.op) {
                    case UnaryKind::Neg:
                      out.f[c] = -x;
                      break;
                    case UnaryKind::Abs:
                      out.f[c] = std::fabs(x);
                      break;
                    case UnaryKind::Rcp:
                      out.f[c] = 1.0f / x;
                      break;
                    case UnaryKind::Rsq:
                      out.f[c] = 1.0f / std::sqrt(std::fabs(x));
                      break;
                    case UnaryKind::Exp2:
                      out.f[c] = std::exp2(x);
                      break;
                    case UnaryKind::Exp:
                      out.f[c] = std::exp(x);
                      break;
                    case UnaryKind::Log2:
                      out.f[c] = std::log2(x);
                      break;
                    case UnaryKind::Frc:
                      out.f[c] = x - std::floor(x);
                      break;
                    case UnaryKind::Sin:
                      out.f[c] = std::sin(x);
                      break;
                    case UnaryKind::Cos:
                      out.f[c] = std::cos(x);
                      break;
                    case UnaryKind::Floor:
                      out.f[c] = std::floor(x);
                      break;
                    case UnaryKind::Round:
                      out.f[c] = std::round(x);
                      break;
                    case UnaryKind::Saturate:
                      out.f[c] = std::clamp(x, 0.0f, 1.0f);
                      break;
                    case UnaryKind::Sgn:
                      out.f[c] = (x > 0.0f) ? 1.0f : ((x < 0.0f) ? -1.0f : 0.0f);
                      break;
                    default:
                      out.f[c] = x;
                      break;
                  }
                }
              }
            } else if constexpr (std::is_same_v<T, BinaryOp>) {
              const auto& a = vals[p.lhs.id];
              const auto& b = vals[p.rhs.id];
              const bool isI = (mod.instructions[p.lhs.id].type.scalar == ScalarType::Int32);
              switch (p.op) {
                case BinaryKind::Add:
                  for (u8 c = 0u; c < 4u; ++c)
                    isI ? (void)(out.i[c] = a.i[c] + b.i[c]) : (void)(out.f[c] = a.f[c] + b.f[c]);
                  break;
                case BinaryKind::Sub:
                  for (u8 c = 0u; c < 4u; ++c)
                    isI ? (void)(out.i[c] = a.i[c] - b.i[c]) : (void)(out.f[c] = a.f[c] - b.f[c]);
                  break;
                case BinaryKind::Mul:
                  for (u8 c = 0u; c < 4u; ++c)
                    out.f[c] = a.f[c] * b.f[c];
                  break;
                case BinaryKind::Div:
                  for (u8 c = 0u; c < 4u; ++c)
                    out.f[c] = a.f[c] / b.f[c];
                  break;
                case BinaryKind::Min:
                  for (u8 c = 0u; c < 4u; ++c)
                    out.f[c] = std::min(a.f[c], b.f[c]);
                  break;
                case BinaryKind::Max:
                  for (u8 c = 0u; c < 4u; ++c)
                    out.f[c] = std::max(a.f[c], b.f[c]);
                  break;
                case BinaryKind::Pow:
                  for (u8 c = 0u; c < 4u; ++c)
                    out.f[c] = std::pow(std::fabs(a.f[c]), b.f[c]);
                  break;
                case BinaryKind::Slt:
                  for (u8 c = 0u; c < 4u; ++c)
                    out.f[c] = (a.f[c] < b.f[c]) ? 1.0f : 0.0f;
                  break;
                case BinaryKind::Sge:
                  for (u8 c = 0u; c < 4u; ++c)
                    out.f[c] = (a.f[c] >= b.f[c]) ? 1.0f : 0.0f;
                  break;
                case BinaryKind::Eq:
                  out.b = isI ? (a.i[0] == b.i[0]) : (a.f[0] == b.f[0]);
                  break;
                case BinaryKind::Ne:
                  out.b = isI ? (a.i[0] != b.i[0]) : (a.f[0] != b.f[0]);
                  break;
                case BinaryKind::Gt:
                  out.b = isI ? (a.i[0] > b.i[0]) : (a.f[0] > b.f[0]);
                  break;
                case BinaryKind::Ge:
                  out.b = isI ? (a.i[0] >= b.i[0]) : (a.f[0] >= b.f[0]);
                  break;
                case BinaryKind::Lt:
                  out.b = isI ? (a.i[0] < b.i[0]) : (a.f[0] < b.f[0]);
                  break;
                case BinaryKind::Le:
                  out.b = isI ? (a.i[0] <= b.i[0]) : (a.f[0] <= b.f[0]);
                  break;
                case BinaryKind::Dp2:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1];
                  break;
                case BinaryKind::Dp3:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + a.f[2] * b.f[2];
                  break;
                case BinaryKind::Dp4:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + a.f[2] * b.f[2] + a.f[3] * b.f[3];
                  break;
                case BinaryKind::And:
                  out.b = a.b && b.b;
                  break;
                case BinaryKind::Or:
                  out.b = a.b || b.b;
                  break;
                default:
                  break;
              }
            } else if constexpr (std::is_same_v<T, TernaryOp>) {
              const auto& a = vals[p.a.id];
              const auto& b = vals[p.b.id];
              const auto& c = vals[p.c.id];
              switch (p.op) {
                case TernaryKind::Mad:
                  for (u8 i = 0u; i < 4u; ++i)
                    out.f[i] = a.f[i] * b.f[i] + c.f[i];
                  break;
                case TernaryKind::Lrp:
                  for (u8 i = 0u; i < 4u; ++i)
                    out.f[i] = c.f[i] + (b.f[i] - c.f[i]) * a.f[i];
                  break;
                case TernaryKind::Cmp:
                  for (u8 i = 0u; i < 4u; ++i)
                    out.f[i] = (a.f[i] >= 0.0f) ? b.f[i] : c.f[i];
                  break;
                case TernaryKind::Cnd:
                  for (u8 i = 0u; i < 4u; ++i)
                    out.f[i] = (a.f[i] > 0.5f) ? b.f[i] : c.f[i];
                  break;
                case TernaryKind::Dp2Add:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + c.f[0];
                  break;
                case TernaryKind::Select:
                  out = a.b ? b : c;
                  break;
              }
            } else if constexpr (std::is_same_v<T, Swizzle>) {
              for (u8 i = 0u; i < p.outLanes; ++i)
                out.f[i] = vals[p.src.id].f[p.lanes[i]];
            } else if constexpr (std::is_same_v<T, ExtractLane>) {
              out.f[0] = vals[p.src.id].f[p.lane];
              out.i[0] = vals[p.src.id].i[p.lane];
            } else if constexpr (std::is_same_v<T, ConstructVec>) {
              for (u8 i = 0u; i < p.count; ++i)
                out.f[i] = vals[p.elems[i].id].f[0];
            } else if constexpr (std::is_same_v<T, WriteMaskMerge>) {
              out.f = vals[p.base.id].f;
              for (u8 i = 0u; i < 4u; ++i)
                if ((p.mask & (1u << i)) != 0u) out.f[i] = vals[p.value.id].f[i];
            } else if constexpr (std::is_same_v<T, StoreOutput>) {
              outs[mod.outputs[p.output.id].semantic] = vals[p.value.id].f;
            } else if constexpr (std::is_same_v<T, Phi>) {
              for (const auto& [pred, val] : p.incoming) {
                if (pred.id == prevBb) {
                  out = vals[val.id];
                  break;
                }
              }
            }
          },
          inst.payload);
      if (!inst.type.isVoid()) vals[inst.result.id] = out;
    }
    if (std::holds_alternative<Return>(bb.terminator)) break;
    if (const auto* br = std::get_if<Branch>(&bb.terminator)) {
      prevBb = curBb;
      curBb = br->target.id;
    } else if (const auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
      prevBb = curBb;
      curBb = vals[cbr->cond.id].b ? cbr->thenBlock.id : cbr->elseBlock.id;
    }
  }
  return outs;
}

void runDifferentialVmPropertyTests() {
  std::mt19937 rng(0x5EED1234u);
  auto randFloat = [&](float lo, float hi) {
    std::uniform_real_distribution<float> dist(lo, hi);
    return std::round(dist(rng) * 16.0f) / 16.0f;
  };
  auto randNonZero = [&]() {
    float v = 0.0f;
    while (std::fabs(v) < 0.25f)
      v = randFloat(-2.0f, 2.0f);
    return v;
  };
  auto randSwz = [&]() { return makeSwizzle(rng() & 3u, rng() & 3u, rng() & 3u, rng() & 3u); };

  IrOptStats totalStats{};

  for (u32 iter = 0u; iter < 240u; ++iter) {
    const bool isVs = (iter % 2u) == 0u;
    std::vector<u32> words;
    words.push_back(makeVersionToken(isVs, 3u, 0u));

    if (isVs) {
      words.push_back(makeInst(kD3DSIO_DCL, 2u));
      words.push_back(makeDcl(0u, 0u));
      words.push_back(makeDst(kD3DSPR_INPUT, 0u));
      words.push_back(makeInst(kD3DSIO_DCL, 2u));
      words.push_back(makeDcl(5u, 0u));
      words.push_back(makeDst(kD3DSPR_INPUT, 1u));
    } else {
      words.push_back(makeInst(kD3DSIO_DCL, 2u));
      words.push_back(makeDcl(5u, 0u));
      words.push_back(makeDst(kD3DSPR_INPUT, 0u));
    }

    emitDef(words, 0u, std::fabs(randNonZero()), std::fabs(randNonZero()), std::fabs(randNonZero()),
            std::fabs(randNonZero()));
    emitDef(words, 1u, randNonZero(), randNonZero(), randNonZero(), randNonZero());
    emitDef(words, 2u, randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f),
            randFloat(-2.0f, 2.0f));
    emitDef(words, 3u, 0.25f, 0.5f, 0.75f, 1.0f);
    emitDef(words, 6u, 0.0f, 0.0f, 0.0f, 0.0f);
    emitDef(words, 7u, 1.0f, 1.0f, 1.0f, 1.0f);

    words.push_back(makeInst(kD3DSIO_MOV, 2u));
    words.push_back(makeDst(kD3DSPR_TEMP, 0u));
    words.push_back(makeSrc(kD3DSPR_CONST, 0u));
    words.push_back(makeInst(kD3DSIO_MOV, 2u));
    words.push_back(makeDst(kD3DSPR_TEMP, 1u));
    words.push_back(makeSrc(kD3DSPR_CONST, 1u));
    words.push_back(makeInst(kD3DSIO_MOV, 2u));
    words.push_back(makeDst(kD3DSPR_TEMP, 2u));
    words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
    words.push_back(makeInst(kD3DSIO_MOV, 2u));
    words.push_back(makeDst(kD3DSPR_TEMP, 3u));
    words.push_back(makeSrc(kD3DSPR_CONST, 2u));

    // Dead op in r3 + dynamic algebraic identities (v0 + 0, r2 * 1) + identity MOV.
    words.push_back(makeInst(kD3DSIO_ADD, 3u));
    words.push_back(makeDst(kD3DSPR_TEMP, 3u));
    words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
    words.push_back(makeSrc(kD3DSPR_CONST, 2u));
    words.push_back(makeInst(kD3DSIO_ADD, 3u));
    words.push_back(makeDst(kD3DSPR_TEMP, 2u));
    words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
    words.push_back(makeSrc(kD3DSPR_CONST, 6u));
    words.push_back(makeInst(kD3DSIO_MUL, 3u));
    words.push_back(makeDst(kD3DSPR_TEMP, 2u));
    words.push_back(makeSrc(kD3DSPR_TEMP, 2u));
    words.push_back(makeSrc(kD3DSPR_CONST, 7u));
    words.push_back(makeInst(kD3DSIO_MOV, 2u));
    words.push_back(makeDst(kD3DSPR_TEMP, 2u, 0x7u));
    words.push_back(makeSrc(kD3DSPR_TEMP, 2u));

    static constexpr u32 kOps[] = {
        kD3DSIO_MOV, kD3DSIO_ADD, kD3DSIO_SUB, kD3DSIO_MUL, kD3DSIO_MAD,
        kD3DSIO_MIN, kD3DSIO_MAX, kD3DSIO_DP3, kD3DSIO_DP4, kD3DSIO_DP2ADD,
        kD3DSIO_FRC, kD3DSIO_ABS, kD3DSIO_SGN, kD3DSIO_LRP, kD3DSIO_SLT,
        kD3DSIO_SGE, kD3DSIO_CMP, kD3DSIO_CND, kD3DSIO_RCP, kD3DSIO_RSQ,
    };
    const u32 bodyCount = 8u + (rng() % 8u);
    for (u32 step = 0u; step < bodyCount; ++step) {
      const u32 op = kOps[rng() % std::size(kOps)];
      const u32 dstReg = rng() % 4u;
      const u32 dstMask = 1u + (rng() % 15u);
      auto pickSrc = [&](bool safePos) {
        if (safePos) return makeSrc(kD3DSPR_CONST, 0u, randSwz(), 0u);
        const u32 r = rng() % 6u;
        if (r < 2u) return makeSrc(kD3DSPR_CONST, r, randSwz(), 0u);
        if (r == 2u) return makeSrc(kD3DSPR_CONST, 4u + (rng() % 2u), randSwz(), 0u);
        if (r == 3u) return makeSrc(kD3DSPR_INPUT, 0u, randSwz(), 0u);
        return makeSrc(kD3DSPR_TEMP, rng() % 3u, randSwz(), 0u);
      };
      const bool unary = (op == kD3DSIO_MOV || op == kD3DSIO_FRC || op == kD3DSIO_ABS ||
                          op == kD3DSIO_SGN || op == kD3DSIO_RCP || op == kD3DSIO_RSQ);
      const bool ternary = (op == kD3DSIO_MAD || op == kD3DSIO_DP2ADD || op == kD3DSIO_LRP ||
                            op == kD3DSIO_CMP || op == kD3DSIO_CND);
      words.push_back(makeInst(op, unary ? 2u : (ternary ? 4u : 3u)));
      words.push_back(makeDst(kD3DSPR_TEMP, dstReg, dstMask, 0u));
      words.push_back(pickSrc(op == kD3DSIO_RCP || op == kD3DSIO_RSQ));
      if (!unary) words.push_back(pickSrc(false));
      if (ternary) words.push_back(pickSrc(false));
    }

    if ((iter % 4u) == 0u) {
      words.push_back(makeInst(kD3DSIO_DP3, 3u));
      words.push_back(makeDst(kD3DSPR_TEMP, 3u));
      words.push_back(makeSrc(kD3DSPR_CONST, 4u));
      words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
      words.push_back(makeInst(kD3DSIO_IFC, 2u, 1u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 3u));
      words.push_back(makeSrc(kD3DSPR_CONST, 3u, makeSwizzle(1, 1, 1, 1)));
      words.push_back(makeInst(kD3DSIO_ADD, 3u));
      words.push_back(makeDst(kD3DSPR_TEMP, 0u, 0x3u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 3u, makeSwizzle(0, 1, 0, 1)));
      words.push_back(makeSrc(kD3DSPR_CONST, 2u));
      words.push_back(makeInst(kD3DSIO_ELSE, 0u));
      words.push_back(makeInst(kD3DSIO_SUB, 3u));
      words.push_back(makeDst(kD3DSPR_TEMP, 0u, 0x3u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 3u, makeSwizzle(0, 1, 0, 1)));
      words.push_back(makeSrc(kD3DSPR_CONST, 2u));
      words.push_back(makeInst(kD3DSIO_ENDIF, 0u));
    }

    if (isVs) {
      words.push_back(makeInst(kD3DSIO_ADD, 3u));
      words.push_back(makeDst(kD3DSPR_RASTOUT, 0u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 2u, makeSwizzle(0, 1, 2, 2)));
      words.push_back(makeInst(kD3DSIO_MOV, 2u));
      words.push_back(makeDst(kD3DSPR_TEXCRDOUT, 0u, 0x3u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 1u, makeSwizzle(0, 1, 0, 1)));
    } else {
      words.push_back(makeInst(kD3DSIO_ADD, 3u));
      words.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 1u, makeSwizzle(0, 1, 0, 1)));
    }
    words.push_back(kD3DSIO_END);

    const auto ref = makeShaderRef(0x9000u + iter, words);
    DrawDesc desc{};
    const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(ref, isVs, desc);
    const IrModule origIr = lowerD3dbcToSsaIr(dec);
    const auto vrOrig = verifyIr(origIr);
    check(vrOrig.has_value(), "origIr failed verifyIr: " + (vrOrig ? "" : vrOrig.error().message));
    IrModule optIr = origIr;
    const auto stats = optimizeSsaIr(optIr);
    const auto vrOpt = verifyIr(optIr);
    check(vrOpt.has_value(), "optIr failed verifyIr: " + (vrOpt ? "" : vrOpt.error().message));

    totalStats.foldedConstants += stats.foldedConstants;
    totalStats.simplifiedAlgebra += stats.simplifiedAlgebra;
    totalStats.cseEliminated += stats.cseEliminated;
    totalStats.dceEliminated += stats.dceEliminated;

    for (u32 trial = 0u; trial < 2u; ++trial) {
      std::array<std::array<float, 4>, 4> inputs{};
      for (auto& v : inputs) {
        v = {randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f),
             randFloat(-2.0f, 2.0f)};
      }
      std::array<std::array<float, 4>, 8> constFloats{};
      for (auto& c : constFloats) {
        c = {randFloat(-1.5f, 1.5f), randFloat(-1.5f, 1.5f), randFloat(-1.5f, 1.5f),
             randFloat(-1.5f, 1.5f)};
      }

      const auto origOut = evalSsaIr(origIr, inputs, constFloats);
      const auto optOut = evalSsaIr(optIr, inputs, constFloats);
      const OutputSemantic key = isVs ? OutputSemantic::Position : OutputSemantic::Color;
      const auto& a = origOut.at(key);
      const auto& b = optOut.at(key);
      for (u32 c = 0u; c < 4u; ++c) {
        if (std::isfinite(a[c]) || std::isfinite(b[c])) {
          check(std::fabs(a[c] - b[c]) <= 1e-4f,
                "SSA opt VM mismatch on iter=" + std::to_string(iter));
        }
      }
    }
  }

  check(totalStats.foldedConstants > 0u, "expected foldedConstants > 0");
  check(totalStats.simplifiedAlgebra > 0u, "expected simplifiedAlgebra > 0");
  check(totalStats.cseEliminated > 0u, "expected cseEliminated > 0");
  check(totalStats.dceEliminated > 0u, "expected dceEliminated > 0");
}

void runFunctionConstantDedupTests() {
  std::vector<u32> words;
  words.push_back(makeVersionToken(false, 2u, 0u));
  words.push_back(makeInst(kD3DSIO_DCL, 2u));
  words.push_back(makeDcl(0u, 0u));
  words.push_back(makeDst(kD3DSPR_TEXTURE, 0u));
  words.push_back(makeInst(kD3DSIO_DCL, 2u));
  words.push_back(makeDcl(0u, 0u, true));
  words.push_back(makeDst(kD3DSPR_SAMPLER, 0u));
  words.push_back(makeInst(kD3DSIO_TEX, 3u));
  words.push_back(makeDst(kD3DSPR_TEMP, 0u));
  words.push_back(makeSrc(kD3DSPR_TEXTURE, 0u));
  words.push_back(makeSrc(kD3DSPR_SAMPLER, 0u));
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  words.push_back(kD3DSIO_END);

  dxmt9::drawshader::ShaderSourceContext base{};
  base.pixelShader = makeShaderRef(0xBEEF0001ull, words);
  base.textures[0] = true;
  base.textureTypes[0] = TextureType::TwoD;
  base.useFunctionConstants = true;
  base.vsOutLayout = dxmt9::shaders::fullVSOutLayout();

  for (const bool fogActive : {false, true}) {
    std::string translatedRef;
    for (const bool alphaTestActive : {false, true}) {
      auto ctx = base;
      ctx.x8AlphaOneTextureMask = 0u;
      ctx.alphaTestActive = alphaTestActive;
      ctx.fogActive = fogActive;
      const auto dec =
          dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
      IrModule ir = lowerD3dbcToSsaIr(dec);
      optimizeSsaIr(ir);
      lowerRuntimeAbi(ir, &dec, ctx);
      check(verifyIr(ir).has_value(), "FC post-ABI verifyIr failed");
      const std::string msl = tryEmitRuntimeMsl(ir).value();
      if (!alphaTestActive) {
        translatedRef = msl;
        check(msl.find("dxmt9_fc_x8_mask") == std::string::npos,
              "dead dxmt9_fc_x8_mask must not be emitted when hardware X8 swizzle is active");
        checkContains(msl, "dxmt9_fc_alpha_test [[function_constant(1)]]", "translated FC1");
        checkContains(msl, "dxmt9_fc_fog [[function_constant(2)]]", "translated FC2");
        if (!fogActive) {
          check(msl.find("ffpPs [[buffer(3)]]") == std::string::npos,
                "non-fog DirectSlots PS must omit FfpPsConsts buffer(3)");
        }
      } else {
        check(msl == translatedRef,
              "unified PS with useFunctionConstants must have byte-identical L1 MSL across "
              "alphaTestActive");
      }
    }
  }

  // D3D9 spec: ps_3_0+ never applies fixed-function fog regardless of RS_FOG_ENABLE.
  std::vector<u32> ps30Words;
  ps30Words.push_back(makeVersionToken(false, 3u, 0u));
  ps30Words.push_back(makeInst(kD3DSIO_DCL, 2u));
  ps30Words.push_back(makeDcl(5u, 0u));
  ps30Words.push_back(makeDst(kD3DSPR_INPUT, 0u));
  ps30Words.push_back(makeInst(kD3DSIO_DCL, 2u));
  ps30Words.push_back(makeDcl(0u, 0u, true));
  ps30Words.push_back(makeDst(kD3DSPR_SAMPLER, 0u));
  ps30Words.push_back(makeInst(kD3DSIO_TEX, 3u));
  ps30Words.push_back(makeDst(kD3DSPR_TEMP, 0u));
  ps30Words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  ps30Words.push_back(makeSrc(kD3DSPR_SAMPLER, 0u));
  ps30Words.push_back(makeInst(kD3DSIO_MOV, 2u));
  ps30Words.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
  ps30Words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  ps30Words.push_back(kD3DSIO_END);

  auto ps30Ctx = base;
  ps30Ctx.pixelShader = makeShaderRef(0xBEEF0002ull, ps30Words);
  ps30Ctx.fogActive = true;
  ps30Ctx.alphaTestActive = true;
  const auto ps30Dec = dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(
      ps30Ctx.pixelShader, false, ps30Ctx);
  IrModule ps30Ir = lowerD3dbcToSsaIr(ps30Dec);
  optimizeSsaIr(ps30Ir);
  check(!collectIrFragmentVaryingLiveness(ps30Ir, /*includeFogTail=*/true).fogFactor,
        "ps_3_0 must not request fogFactor from VSOut");
  lowerRuntimeAbi(ps30Ir, &ps30Dec, ps30Ctx);
  check(verifyIr(ps30Ir).has_value(), "ps_3_0 post-ABI verifyIr failed");
  check(!ps30Ir.abiContract->fogActive, "ps_3_0 must not enable abiContract->fogActive");
  const std::string ps30Msl = tryEmitRuntimeMsl(ps30Ir).value();
  checkNotContains(ps30Msl, "ffpPs [[buffer(3)]]", "ps_3_0 must omit FfpPsConsts buffer(3)");
}

void runEndToEndTranslationOptTests() {
  std::vector<u32> words;
  words.push_back(makeVersionToken(false, 2u, 0u));
  words.push_back(makeInst(kD3DSIO_DCL, 2u));
  words.push_back(makeDcl(5u, 0u));
  words.push_back(makeDst(kD3DSPR_INPUT, 0u));
  emitDef(words, 0u, 0.25f, 0.5f, 0.75f, 1.0f);
  emitDef(words, 1u, 0.5f, 0.25f, 0.25f, 0.5f);
  words.push_back(makeInst(kD3DSIO_ADD, 3u));
  words.push_back(makeDst(kD3DSPR_TEMP, 0u, 0xfu, 1u));
  words.push_back(makeSrc(kD3DSPR_CONST, 0u));
  words.push_back(makeSrc(kD3DSPR_CONST, 1u));
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_TEMP, 0u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  words.push_back(makeInst(kD3DSIO_MUL, 3u));
  words.push_back(makeDst(kD3DSPR_TEMP, 2u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  words.push_back(makeSrc(kD3DSPR_CONST, 0u));
  words.push_back(makeInst(kD3DSIO_MUL, 3u));
  words.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  words.push_back(kD3DSIO_END);

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.pixelShader = makeShaderRef(0xFEED0001ull, words);
  const auto dec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
  IrModule unopt = lowerD3dbcToSsaIr(dec);
  IrModule opt = unopt;
  const auto stats = optimizeSsaIr(opt);
  check(stats.foldedConstants > 0u || stats.dceEliminated > 0u, "expected SSA opts");
  check(opt.instructions.size() < unopt.instructions.size(),
        "optimizeSsaIr should shrink instruction count");

  lowerRuntimeAbi(opt, &dec, ctx);
  check(verifyIr(opt).has_value(), "post-ABI opt IR invalid");
  const auto optMsl = tryEmitRuntimeMsl(opt).value();
  checkContains(optMsl, "float4(0.75f, 0.75f, 1.0f, 1.0f)", "saturated fold literal expected");

  ctx.halfColorOutputMask = 1u;
  IrModule halfIr = lowerD3dbcToSsaIr(dec);
  optimizeSsaIr(halfIr);
  lowerRuntimeAbi(halfIr, &dec, ctx);
  const auto halfMsl = tryEmitRuntimeMsl(halfIr).value();
  checkContains(halfMsl, "half4 color0 [[color(0)]];",
                "halfColorOutputMask bit 0 should emit half4 color0");
}

void runWave2MovaAndVsOutDceTests() {
  std::vector<u32> words;
  words.push_back(makeVersionToken(true, 2u, 0u));
  words.push_back(makeInst(kD3DSIO_DCL, 2u));
  words.push_back(makeDcl(0u, 0u));
  words.push_back(makeDst(kD3DSPR_INPUT, 0u));
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_TEMP, 1u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  words.push_back(makeInst(kD3DSIO_MOVA, 2u));
  words.push_back(makeDst(kD3DSPR_ADDR, 0u, 0x1u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 1u, makeSwizzle(0, 0, 0, 0)));
  words.push_back(makeInst(kD3DSIO_MUL, 4u));
  words.push_back(makeDst(kD3DSPR_TEMP, 2u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  words.push_back(makeSrc(kD3DSPR_CONST, 0u, 0xe4u, 0u, true));
  words.push_back(makeSrc(kD3DSPR_ADDR, 0u, makeSwizzle(0, 0, 0, 0)));
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_ATTROUT, 1u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 2u));
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_RASTOUT, 0u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  words.push_back(kD3DSIO_END);

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexShader = makeShaderRef(0xFEED0002ull, words);
  ctx.vsOutLayout = dxmt9::shaders::minimalVSOutLayout();
  ctx.vsOutLayout.color = false;
  ctx.vsOutLayout.secondaryColor = false;
  ctx.vsOutLayout.fogFactor = false;
  ctx.vsOutLayout.pointSize = false;

  const auto dec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.vertexShader, true, ctx);
  IrModule ir = lowerD3dbcToSsaIr(dec);
  optimizeSsaIr(ir);
  lowerRuntimeAbi(ir, &dec, ctx);
  check(verifyIr(ir).has_value(), "post-ABI MOVA/VSOut IR invalid");
  for (const auto& inst : ir.instructions) {
    check(!std::holds_alternative<LoadConstFloat>(inst.payload),
          "trimmed oD1 must DCE relative c[a0.x] load feeding only oD1");
  }
  const auto msl = tryEmitRuntimeMsl(ir).value();
  checkNotContains(msl, "[[point_size]]",
                   "trimmed VSOut without pointSize must omit [[point_size]]");
}

void runPhase3ScalarIrAndDceTests() {
  // 1) Scalar RCP/RSQ/EXP/LOG/POW must lower to f32Ty(1u) ops (not 4-lane vector SFU ops).
  std::vector<u32> words;
  words.push_back(makeVersionToken(false, 3u, 0u));
  words.push_back(makeInst(kD3DSIO_DCL, 2u));
  words.push_back(makeDcl(5u, 0u));
  words.push_back(makeDst(kD3DSPR_INPUT, 0u));
  // rcp r0, v0.x
  words.push_back(makeInst(kD3DSIO_RCP, 2u));
  words.push_back(makeDst(kD3DSPR_TEMP, 0u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u, 0x00u));
  // rsq r1, r0.x
  words.push_back(makeInst(kD3DSIO_RSQ, 2u));
  words.push_back(makeDst(kD3DSPR_TEMP, 1u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 0u, 0x00u));
  // mov oC0, r1
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 1u));
  words.push_back(0x0000ffffu);

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.pixelShader = makeShaderRef(0xBEEF0002ull, words);
  const auto dec =
      dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ctx.pixelShader, false, ctx);
  IrModule ir = lowerD3dbcToSsaIr(dec);
  optimizeSsaIr(ir);
  check(verifyIr(ir).has_value(), "scalar RCP/RSQ verifyIr failed");
  bool sawScalarRcp = false;
  bool sawScalarRsq = false;
  for (const auto& inst : ir.instructions) {
    if (inst.dead) continue;
    if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
      if (u->op == UnaryKind::Rcp) {
        check(inst.type == ValueType::f32Ty(1u), "RCP must be lowered as scalar f32Ty(1u)");
        sawScalarRcp = true;
      }
      if (u->op == UnaryKind::Rsq) {
        check(inst.type == ValueType::f32Ty(1u), "RSQ must be lowered as scalar f32Ty(1u)");
        sawScalarRsq = true;
      }
    }
  }
  check(sawScalarRcp && sawScalarRsq, "expected live scalar RCP and RSQ instructions");

  // 2) Dead SampleTex must be eliminated by DCE.
  {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    mod.samplers.push_back(SamplerDecl{SamplerId{0u}, 0u, dxmt9::core::TextureType::TwoD});
    OutputDecl outDecl{};
    outDecl.id = OutputId{0u};
    outDecl.semantic = OutputSemantic::Color;
    outDecl.type = ValueType::f32Ty(4u);
    mod.outputs.push_back(outDecl);
    BasicBlock bb;
    bb.id = BlockId{0u};
    bb.label = "entry";
    IrInstruction coord;
    coord.result = ValueId{0u};
    coord.type = ValueType::f32Ty(4u);
    coord.payload = ConstFloat4{{0.5f, 0.5f, 0.0f, 1.0f}};
    IrInstruction deadSample;
    deadSample.result = ValueId{1u};
    deadSample.type = ValueType::f32Ty(4u);
    SampleTex deadSampleOp{};
    deadSampleOp.sampler = SamplerId{0u};
    deadSampleOp.kind = SampleKind::Plain;
    deadSampleOp.coord = ValueId{0u};
    deadSample.payload = deadSampleOp;
    IrInstruction outColor;
    outColor.result = ValueId{2u};
    outColor.type = ValueType::f32Ty(4u);
    outColor.payload = ConstFloat4{{1.0f, 0.0f, 0.0f, 1.0f}};
    IrInstruction store;
    store.result = ValueId{3u};
    store.type = ValueType::voidTy();
    store.payload = StoreOutput{OutputId{0u}, ValueId{2u}};
    mod.instructions = {coord, deadSample, outColor, store};
    bb.instIndices = {0u, 1u, 2u, 3u};
    bb.terminator = Return{};
    mod.blocks.push_back(std::move(bb));
    const auto stats = optimizeSsaIr(mod);
    check(stats.dceEliminated >= 2u, "dead SampleTex and its coord must be eliminated by DCE");
    for (const auto& inst : mod.instructions) {
      check(inst.dead || !std::holds_alternative<SampleTex>(inst.payload),
            "dead SampleTex must not survive DCE");
    }
  }

  // 3) FP16 BinaryKind::Crs emits half(0.0h) and StoreOutput casts half4 -> float4 cleanly.
  {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    InputDecl in0{};
    in0.id = InputId{0u};
    in0.registerIndex = 0u;
    in0.locationIndex = 0u;
    in0.semantic = InputSemantic::Texcoord;
    in0.usage = 5u;
    in0.usageIndex = 0u;
    in0.type = ValueType::f32Ty(4u);
    InputDecl in1{};
    in1.id = InputId{1u};
    in1.registerIndex = 1u;
    in1.locationIndex = 1u;
    in1.semantic = InputSemantic::Texcoord;
    in1.usage = 5u;
    in1.usageIndex = 1u;
    in1.type = ValueType::f32Ty(4u);
    mod.inputs = {in0, in1};
    OutputDecl outDecl{};
    outDecl.id = OutputId{0u};
    outDecl.semantic = OutputSemantic::Color;
    outDecl.type = ValueType::f32Ty(4u);
    mod.outputs.push_back(outDecl);
    BasicBlock bb;
    bb.id = BlockId{0u};
    bb.label = "entry";
    IrInstruction a;
    a.result = ValueId{0u};
    a.type = ValueType::f32Ty(4u);
    a.payload = LoadInput{InputId{0u}};
    IrInstruction b;
    b.result = ValueId{1u};
    b.type = ValueType::f32Ty(4u);
    b.payload = LoadInput{InputId{1u}};
    IrInstruction crs;
    crs.result = ValueId{2u};
    crs.type = ValueType::f32Ty(4u);
    crs.precision = PrecisionHint::Partial;
    crs.payload = BinaryOp{BinaryKind::Crs, ValueId{0u}, ValueId{1u}};
    IrInstruction store;
    store.result = ValueId{3u};
    store.type = ValueType::voidTy();
    store.payload = StoreOutput{OutputId{0u}, ValueId{2u}};
    mod.instructions = {a, b, crs, store};
    bb.instIndices = {0u, 1u, 2u, 3u};
    bb.terminator = Return{};
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});
    dxmt9::drawshader::ShaderSourceContext fp32Ctx{};
    fp32Ctx.vsOutLayout.texcoordMask = 0x3u;
    lowerRuntimeAbi(mod, nullptr, fp32Ctx);
    const auto msl = tryEmitRuntimeMsl(mod).value();
    checkContains(msl, "float4(cross(", "_pp Crs must emit exact FP32 float4(cross(...))");
    checkNotContains(msl, "half(0.0h)", "_pp Crs must not demote ALU to FP16");
  }
}

void runSignMinMaxAbsNormalizationTests() {
  IrModule mod;
  mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
  mod.major = 3u;
  mod.minor = 0u;
  InputDecl in0{};
  in0.id = InputId{0u};
  in0.registerIndex = 0u;
  in0.locationIndex = 0u;
  in0.semantic = InputSemantic::Texcoord;
  in0.usage = 5u;
  in0.usageIndex = 0u;
  in0.type = ValueType::f32Ty(4u);
  InputDecl in1 = in0;
  in1.id = InputId{1u};
  in1.registerIndex = 1u;
  in1.locationIndex = 1u;
  in1.usageIndex = 1u;
  mod.inputs = {in0, in1};
  OutputDecl out0{};
  out0.id = OutputId{0u};
  out0.semantic = OutputSemantic::Color;
  out0.type = ValueType::f32Ty(4u);
  mod.outputs.push_back(out0);

  BasicBlock bb;
  bb.id = BlockId{0u};
  bb.label = "entry";
  auto addInst = [&](ValueType ty, InstPayload payload) -> ValueId {
    const u32 id = static_cast<u32>(mod.instructions.size());
    IrInstruction ins{};
    ins.result = ValueId{id};
    ins.type = ty;
    ins.payload = std::move(payload);
    mod.instructions.push_back(std::move(ins));
    bb.instIndices.push_back(id);
    return ValueId{id};
  };
  const ValueId a = addInst(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  const ValueId b = addInst(ValueType::f32Ty(4u), LoadInput{InputId{1u}});
  const ValueId negA = addInst(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, a});
  const ValueId negB = addInst(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, b});
  // -max(-a, -b) -> min(a, b)
  const ValueId maxNeg = addInst(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Max, negA, negB});
  const ValueId negMaxNeg = addInst(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, maxNeg});
  // -min(-a, -b) -> max(a, b)
  const ValueId minNeg = addInst(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Min, negA, negB});
  const ValueId negMinNeg = addInst(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, minNeg});
  // abs(-a) -> abs(a), min(absA, absA) -> absA
  const ValueId absNegA = addInst(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, negA});
  const ValueId minSelf =
      addInst(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Min, absNegA, absNegA});
  const ValueId sum1 =
      addInst(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, negMaxNeg, negMinNeg});
  const ValueId sum2 = addInst(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, sum1, minSelf});
  (void)addInst(ValueType::voidTy(), StoreOutput{OutputId{0u}, sum2});
  bb.terminator = Return{};
  mod.blocks.push_back(std::move(bb));
  mod.structuredBody.push_back(BlockNode{BlockId{0u}});

  const IrOptStats st = optimizeSsaIr(mod);
  if (st.simplifiedAlgebra < 4u) {
    throw std::runtime_error("expected >= 4 sign/minmax/abs simplifications");
  }
  for (const auto& ins : mod.instructions) {
    if (ins.dead) continue;
    if (const auto* u = std::get_if<UnaryOp>(&ins.payload); u && u->op == UnaryKind::Neg) {
      throw std::runtime_error(
          "all Neg instructions should have been eliminated by sign normalization");
    }
  }
}

void runRcpSqrtAndLowerBoundTests() {
  IrModule mod;
  mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
  mod.major = 3u;
  mod.minor = 0u;
  InputDecl in0{};
  in0.id = InputId{0u};
  in0.registerIndex = 0u;
  in0.locationIndex = 0u;
  in0.semantic = InputSemantic::Texcoord;
  in0.usage = 5u;
  in0.usageIndex = 0u;
  in0.type = ValueType::f32Ty(4u);
  mod.inputs = {in0};
  OutputDecl out0{};
  out0.id = OutputId{0u};
  out0.semantic = OutputSemantic::Color;
  out0.type = ValueType::f32Ty(4u);
  mod.outputs.push_back(out0);

  BasicBlock bb;
  bb.id = BlockId{0u};
  bb.label = "entry";
  auto addInst = [&](ValueType ty, InstPayload payload) -> ValueId {
    const u32 id = static_cast<u32>(mod.instructions.size());
    IrInstruction ins{};
    ins.result = ty.isVoid() ? ValueId{} : ValueId{id};
    ins.type = ty;
    ins.payload = std::move(payload);
    mod.instructions.push_back(std::move(ins));
    bb.instIndices.push_back(id);
    return ValueId{id};
  };

  const ValueId v = addInst(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  const ValueId vx = addInst(ValueType::f32Ty(1u), ExtractLane{v, 0u});
  // Pattern 1 (CoP combine_1 SSAO length): dp3(v, v) -> abs -> rsq -> rcp => sqrt(dp3(v, v)).
  const ValueId dp = addInst(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, v, v});
  const ValueId absDp = addInst(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, dp});
  const ValueId rsqDp = addInst(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, absDp});
  const ValueId lenV = addInst(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, rsqDp});
  // Pattern 2 (CoP depth clamp): rcp(max(v.x, 1.3f)) => proven >= 1.3f.
  const ValueId c13 = addInst(ValueType::f32Ty(1u), ConstFloat{1.3f});
  const ValueId clampedDepth = addInst(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Max, vx, c13});
  const ValueId invDepth = addInst(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, clampedDepth});
  // Pattern 3 (CoP SSAO weight): rcp(saturate(lenV) + 0.1f) => proven >= 0.1f.
  const ValueId satLen = addInst(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, lenV});
  const ValueId c01 = addInst(ValueType::f32Ty(1u), ConstFloat{0.1f});
  const ValueId satPlus01 = addInst(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, satLen, c01});
  const ValueId invSat = addInst(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, satPlus01});
  // Pattern 4 (CoP SSAO weight accumulator): fma(satLen, invDepth, 0.1f) => proven >= 0.1f.
  const ValueId acc =
      addInst(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Mad, satLen, invDepth, c01});
  // Pattern 5 (fail-closed unknown input & zero-bound): MUST NOT be proven >= 1e-6f.
  const ValueId cZero = addInst(ValueType::f32Ty(1u), ConstFloat{0.0f});
  const ValueId maxZero = addInst(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Max, vx, cZero});
  const ValueId invUnknown = addInst(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, vx});
  const ValueId combined = addInst(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, acc, maxZero});
  const ValueId resVec =
      addInst(ValueType::f32Ty(4u), ConstructVec{{lenV, invDepth, invSat, invUnknown}, 4u});
  const ValueId comb4 = addInst(ValueType::f32Ty(4u), Swizzle{combined, {0u, 0u, 0u, 0u}, 4u});
  const ValueId finalOut = addInst(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, resVec, comb4});
  (void)addInst(ValueType::voidTy(), StoreOutput{OutputId{0u}, finalOut});
  bb.terminator = Return{};
  mod.blocks.push_back(std::move(bb));
  mod.structuredBody.push_back(BlockNode{BlockId{0u}});

  const auto vrPre = verifyIr(mod);
  check(vrPre.has_value(), "pre-opt IR verify failed");
  (void)optimizeSsaIr(mod);
  const auto vrPost = verifyIr(mod);
  check(vrPost.has_value(), "post-opt IR verify failed");

  u32 liveAbs = 0u;
  u32 liveRsq = 0u;
  u32 liveSqrt = 0u;
  u32 liveRcp = 0u;
  u32 provenSafeRcp = 0u;
  u32 provenSafeMad = 0u;
  u32 checkedMaxZero = 0u;
  for (u32 idx = 0u; idx < mod.instructions.size(); ++idx) {
    const auto& ins = mod.instructions[idx];
    if (ins.dead) continue;
    if (const auto* u = std::get_if<UnaryOp>(&ins.payload)) {
      if (u->op == UnaryKind::Abs) ++liveAbs;
      if (u->op == UnaryKind::Rsq) ++liveRsq;
      if (u->op == UnaryKind::Sqrt) ++liveSqrt;
      if (u->op == UnaryKind::Rcp) {
        ++liveRcp;
        if (isProvenLowerBoundAtLeast(mod, u->src, 0x1u, 1.0e-6f)) {
          ++provenSafeRcp;
        }
      }
    } else if (const auto* t = std::get_if<TernaryOp>(&ins.payload);
               t && t->op == TernaryKind::Mad) {
      if (isProvenLowerBoundAtLeast(mod, ValueId{idx}, 0x1u, 0.099f)) {
        ++provenSafeMad;
      }
    } else if (const auto* bin = std::get_if<BinaryOp>(&ins.payload);
               bin && bin->op == BinaryKind::Max) {
      const auto lb = provenLowerBoundForLane(mod, ValueId{idx}, 0u);
      if (lb && *lb == 0.0f) {
        ++checkedMaxZero;
        check(!isProvenLowerBoundAtLeast(mod, ValueId{idx}, 0x1u, 1.0e-6f),
              "max(x, 0.0f) must NOT prove positive lower bound >= 1e-6");
      }
    }
  }
  check(liveAbs == 0u, "abs(dp3(v, v)) must be eliminated");
  check(liveRsq == 0u, "dead rsq after rcp(rsq(dp3)) -> sqrt(dp3) must be eliminated");
  check(liveSqrt == 1u, "rcp(rsq(abs(dp3(v, v)))) must simplify to exactly 1 Sqrt");
  check(liveRcp == 3u, "expected 3 live Rcp ops (invDepth, invSat, invUnknown)");
  check(provenSafeRcp == 2u,
        "expected exactly 2 proven-safe Rcp ops and 1 fail-closed unknown Rcp");
  check(provenSafeMad == 1u, "fma(saturate, rcp(>=1.3), 0.1) must prove lower bound >= 0.1");
  check(checkedMaxZero == 1u, "expected live max(x, 0.0f) for negative fail-closed check");

  dxmt9::drawshader::ShaderSourceContext mslCtx{};
  mslCtx.vsOutLayout.texcoordMask = 0x1u;
  lowerRuntimeAbi(mod, nullptr, mslCtx);
  const auto msl = tryEmitRuntimeMsl(mod).value();
  checkContains(msl, "sqrt(", "MSL must emit sqrt() for rcp(rsq(abs(dp3)))");
  checkContains(msl, "(1.0f / (", "MSL must emit fast reciprocal for proven-positive Rcp");
  checkContains(msl, "3.402823466e+38f", "MSL must keep strict FLT_MAX guard for unknown Rcp");
}

void runSelfDotAndTier2RsqTests() {
  // 1) Tier-1 self-dot with -1.0f constant lane -> proven >= 1e-6f -> 1-op rsqrt (no fmin/select).
  {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    InputDecl in0{};
    in0.id = InputId{0u};
    in0.registerIndex = 0u;
    in0.locationIndex = 0u;
    in0.semantic = InputSemantic::Texcoord;
    in0.usage = 5u;
    in0.usageIndex = 0u;
    in0.type = ValueType::f32Ty(4u);
    mod.inputs = {in0};
    OutputDecl out0{};
    out0.id = OutputId{0u};
    out0.semantic = OutputSemantic::Color;
    out0.type = ValueType::f32Ty(4u);
    mod.outputs = {out0};

    BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
    auto add = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                               PrecisionHint::Full, false, std::move(p)});
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId v = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId vx = add(ValueType::f32Ty(1u), ExtractLane{v, 0u});
    const ValueId vy = add(ValueType::f32Ty(1u), ExtractLane{v, 1u});
    const ValueId negOne = add(ValueType::f32Ty(1u), ConstFloat{-1.0f});
    const ValueId dir = add(ValueType::f32Ty(3u), ConstructVec{{vx, vy, negOne}, 3u});
    const ValueId dp = add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, dir, dir});
    const ValueId r = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, dp});
    const ValueId out = add(ValueType::f32Ty(4u), Swizzle{r, {0u, 0u, 0u, 0u}, 4u});
    (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, out});
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});

    check(verifyIr(mod).has_value(), "Tier-1 self-dot IR invalid");
    check(isProvenLowerBoundAtLeast(mod, dp, 0x1u, 1.0e-6f),
          "self-dot with -1.0f lane must prove lower bound >= 1e-6f");
    dxmt9::drawshader::ShaderSourceContext mslCtx{};
    mslCtx.vsOutLayout.texcoordMask = 0x1u;
    lowerRuntimeAbi(mod, nullptr, mslCtx);
    const auto msl = tryEmitRuntimeMsl(mod).value();
    checkContains(msl, "rsqrt(", "Tier-1 self-dot Rsq must emit rsqrt()");
    checkNotContains(msl, "fmin(rsqrt(", "Tier-1 self-dot Rsq must not emit fmin()");
    checkNotContains(msl, "3.402823466e+38f", "Tier-1 self-dot Rsq must not emit FLT_MAX guard");
  }

  // 2) Tier-2 dynamic self-dot -> >= 0.0f only -> 2-op fmin(rsqrt(s), FLT_MAX) (no select).
  {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    InputDecl in0{};
    in0.id = InputId{0u};
    in0.registerIndex = 0u;
    in0.locationIndex = 0u;
    in0.semantic = InputSemantic::Texcoord;
    in0.usage = 5u;
    in0.usageIndex = 0u;
    in0.type = ValueType::f32Ty(4u);
    mod.inputs = {in0};
    OutputDecl out0{};
    out0.id = OutputId{0u};
    out0.semantic = OutputSemantic::Color;
    out0.type = ValueType::f32Ty(4u);
    mod.outputs = {out0};

    BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
    auto add = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                               PrecisionHint::Full, false, std::move(p)});
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId v = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId dp = add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, v, v});
    const ValueId r = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, dp});
    const ValueId out = add(ValueType::f32Ty(4u), Swizzle{r, {0u, 0u, 0u, 0u}, 4u});
    (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, out});
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});

    check(verifyIr(mod).has_value(), "Tier-2 self-dot IR invalid");
    check(isProvenLowerBoundAtLeast(mod, dp, 0x1u, 0.0f),
          "dynamic self-dot must prove lower bound >= 0.0f");
    check(!isProvenLowerBoundAtLeast(mod, dp, 0x1u, 1.0e-6f),
          "dynamic self-dot must NOT prove lower bound >= 1e-6f");
    dxmt9::drawshader::ShaderSourceContext mslCtx{};
    mslCtx.vsOutLayout.texcoordMask = 0x1u;
    lowerRuntimeAbi(mod, nullptr, mslCtx);
    const auto msl = tryEmitRuntimeMsl(mod).value();
    checkContains(msl, "fmin(rsqrt(", "Tier-2 dynamic self-dot Rsq must emit fmin(rsqrt())");
    checkNotContains(msl, "clamp(rsqrt(", "Tier-2 dynamic self-dot Rsq must not emit select/clamp");
  }

  // 3) Negative control: rsq(c0.x) unknown sign -> preserves strict select/clamp guard.
  {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    OutputDecl out0{};
    out0.id = OutputId{0u};
    out0.semantic = OutputSemantic::Color;
    out0.type = ValueType::f32Ty(4u);
    mod.outputs = {out0};

    BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
    auto add = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                               PrecisionHint::Full, false, std::move(p)});
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId c0 = add(ValueType::f32Ty(4u), LoadConstFloat{0u, std::nullopt});
    const ValueId c0x = add(ValueType::f32Ty(1u), ExtractLane{c0, 0u});
    const ValueId r = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, c0x});
    const ValueId out = add(ValueType::f32Ty(4u), Swizzle{r, {0u, 0u, 0u, 0u}, 4u});
    (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, out});
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});

    check(!isProvenLowerBoundAtLeast(mod, c0x, 0x1u, 0.0f),
          "rsq(c0.x) must NOT prove non-negative lower bound");
    dxmt9::drawshader::ShaderSourceContext mslCtx{};
    lowerRuntimeAbi(mod, nullptr, mslCtx);
    const auto msl = tryEmitRuntimeMsl(mod).value();
    checkContains(msl, "clamp(rsqrt(select(", "unknown-sign rsq(c0.x) must keep strict guard");
  }

  // 4) Cross-block positive control: WriteMaskMerge(-1.0f) in block 0, dp3 + rsq in block 1.
  {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    InputDecl in0{};
    in0.id = InputId{0u};
    in0.registerIndex = 0u;
    in0.locationIndex = 0u;
    in0.semantic = InputSemantic::Texcoord;
    in0.usage = 5u;
    in0.usageIndex = 0u;
    in0.type = ValueType::f32Ty(4u);
    mod.inputs = {in0};
    OutputDecl out0{};
    out0.id = OutputId{0u};
    out0.semantic = OutputSemantic::Color;
    out0.type = ValueType::f32Ty(4u);
    mod.outputs = {out0};

    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "then", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "merge", {}, Return{}};
    auto add = [&](BasicBlock& bb, ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                               PrecisionHint::Full, false, std::move(p)});
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId v = add(b0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId vx = add(b0, ValueType::f32Ty(1u), ExtractLane{v, 0u});
    const ValueId zero = add(b0, ValueType::f32Ty(1u), ConstFloat{0.0f});
    const ValueId negOne4 =
        add(b0, ValueType::f32Ty(4u), ConstFloat4{{-1.0f, -1.0f, -1.0f, -1.0f}});
    const ValueId merged = add(b0, ValueType::f32Ty(4u), WriteMaskMerge{v, negOne4, 0x4u});
    const ValueId cond = add(b0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, vx, zero});
    b0.terminator = CondBranch{cond, BlockId{1u}, BlockId{2u}};
    const ValueId dp = add(b1, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, merged, merged});
    const ValueId r = add(b1, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, dp});
    b1.terminator = Branch{BlockId{2u}};
    const ValueId res = add(b2, ValueType::f32Ty(1u), Phi{{{BlockId{0u}, zero}, {BlockId{1u}, r}}});
    const ValueId out = add(b2, ValueType::f32Ty(4u), Swizzle{res, {0u, 0u, 0u, 0u}, 4u});
    (void)add(b2, ValueType::voidTy(), StoreOutput{OutputId{0u}, out});
    b2.terminator = Return{};
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2)};
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {}, BlockId{2u}},
        BlockNode{BlockId{2u}},
    };
    check(verifyIr(mod).has_value(), "cross-block Tier-1 self-dot IR invalid");
    check(isProvenLowerBoundAtLeast(mod, dp, 0x1u, 1.0e-6f),
          "cross-block self-dot with WriteMaskMerge(-1.0f) must prove >= 1e-6f");
  }
}

void runSincosCmpSwizzleAndIntFoldTests() {
  IrModule mod;
  mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
  mod.major = 3u;
  mod.minor = 0u;
  InputDecl inDecl{};
  inDecl.id = InputId{0u};
  inDecl.registerIndex = 0u;
  inDecl.locationIndex = 0u;
  inDecl.semantic = InputSemantic::Texcoord;
  inDecl.usage = 5u;
  inDecl.usageIndex = 0u;
  inDecl.type = ValueType::f32Ty(4u);
  mod.inputs = {inDecl};
  OutputDecl outDecl{};
  outDecl.id = OutputId{0u};
  outDecl.semantic = OutputSemantic::Color;
  outDecl.type = ValueType::f32Ty(4u);
  mod.outputs.push_back(outDecl);

  BasicBlock bb;
  bb.id = BlockId{0u};
  bb.label = "entry";
  auto add = [&](ValueType ty, InstPayload payload) -> ValueId {
    const u32 id = static_cast<u32>(mod.instructions.size());
    IrInstruction inst{};
    inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
    inst.type = ty;
    inst.payload = std::move(payload);
    mod.instructions.push_back(std::move(inst));
    bb.instIndices.push_back(id);
    return ValueId{id};
  };

  // 1) D3D9 fxc SINCOS range-reduction preamble through WriteMaskMerge + Swizzle:
  //    mad(frc(mad(x, 1/(2*pi), 0.5)), 2*pi, -pi) -> sin/cos(x)
  const ValueId in0 = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  const ValueId inv2Pi = add(ValueType::f32Ty(4u),
                             ConstFloat4{{0.159154937f, 0.159154937f, 0.159154937f, 0.159154937f}});
  const ValueId half4 = add(ValueType::f32Ty(4u), ConstFloat4{{0.5f, 0.5f, 0.5f, 0.5f}});
  const ValueId twoPi =
      add(ValueType::f32Ty(4u), ConstFloat4{{6.28318548f, 6.28318548f, 6.28318548f, 6.28318548f}});
  const ValueId negPi = add(ValueType::f32Ty(4u),
                            ConstFloat4{{-3.14159274f, -3.14159274f, -3.14159274f, -3.14159274f}});
  const ValueId xSplat = add(ValueType::f32Ty(4u), Swizzle{in0, {0u, 0u, 0u, 0u}, 4u});
  const ValueId scaled =
      add(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, xSplat, inv2Pi, half4});
  const ValueId fr = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Frc, scaled});
  const ValueId merged = add(ValueType::f32Ty(4u), WriteMaskMerge{in0, fr, 0x4u});
  const ValueId frZ = add(ValueType::f32Ty(4u), Swizzle{merged, {2u, 2u, 2u, 2u}, 4u});
  const ValueId wrapped = add(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, frZ, twoPi, negPi});
  const ValueId angle = add(ValueType::f32Ty(1u), ExtractLane{wrapped, 2u});
  const ValueId sinV = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Sin, angle});
  const ValueId cosV = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Cos, angle});

  // 2) CoP combine_2 Cmp idiom: (-in0.z + 0.0001f).wwww >= 0 ? constFar : in0.z
  const ValueId zSplat = add(ValueType::f32Ty(4u), Swizzle{in0, {2u, 2u, 2u, 2u}, 4u});
  const ValueId negZ = add(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, zSplat});
  const ValueId eps = add(ValueType::f32Ty(4u), ConstFloat4{{1.0e-4f, 1.0e-4f, 1.0e-4f, 1.0e-4f}});
  const ValueId diff = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, negZ, eps});
  const ValueId mergedCmp = add(ValueType::f32Ty(4u), WriteMaskMerge{in0, diff, 0x8u});
  const ValueId condW = add(ValueType::f32Ty(4u), Swizzle{mergedCmp, {3u, 3u, 3u, 3u}, 4u});
  const ValueId farC = add(ValueType::f32Ty(4u), ConstFloat4{{100.0f, 100.0f, 100.0f, 100.0f}});
  const ValueId selFar =
      add(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Cmp, condW, farC, zSplat});
  const ValueId selFarW = add(ValueType::f32Ty(1u), ExtractLane{selFar, 3u});

  // 3) ConstInt comparison & Select folding (CoP steep parallax rep bound: 255 < 0 ? 0 : 255).
  const ValueId c255 = add(ValueType::i32Ty(1u), ConstInt{255});
  const ValueId c0 = add(ValueType::i32Ty(1u), ConstInt{0});
  const ValueId ltBool = add(ValueType::boolTy(1u), BinaryOp{BinaryKind::Lt, c255, c0});
  const ValueId selInt =
      add(ValueType::i32Ty(1u), TernaryOp{TernaryKind::Select, ltBool, c0, c255});
  const ValueId intAsF = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::IntToFloat, selInt});

  const ValueId outVec = add(ValueType::f32Ty(4u), ConstructVec{{sinV, cosV, selFarW, intAsF}, 4u});
  (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, outVec});
  bb.terminator = Return{};
  mod.blocks.push_back(std::move(bb));
  mod.structuredBody.push_back(BlockNode{BlockId{0u}});

  check(verifyIr(mod).has_value(), "pre-opt sincos/cmp/int module invalid");
  optimizeSsaIr(mod);
  check(verifyIr(mod).has_value(), "post-opt sincos/cmp/int module invalid");

  u32 liveFrc = 0u;
  u32 liveCmp = 0u;
  u32 liveGe = 0u;
  u32 liveSelect = 0u;
  u32 liveNeg = 0u;
  u32 liveLt = 0u;
  ValueId sinSrc{};
  ValueId cosSrc{};
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
      if (u->op == UnaryKind::Frc) ++liveFrc;
      if (u->op == UnaryKind::Neg) ++liveNeg;
      if (u->op == UnaryKind::Sin) sinSrc = u->src;
      if (u->op == UnaryKind::Cos) cosSrc = u->src;
    } else if (const auto* b = std::get_if<BinaryOp>(&inst.payload)) {
      if (b->op == BinaryKind::Ge) ++liveGe;
      if (b->op == BinaryKind::Lt) ++liveLt;
    } else if (const auto* t = std::get_if<TernaryOp>(&inst.payload)) {
      if (t->op == TernaryKind::Cmp) ++liveCmp;
      if (t->op == TernaryKind::Select) ++liveSelect;
    }
  }
  check(liveFrc == 0u, "SINCOS range-reduction Frc must be eliminated");
  check(sinSrc.valid() && sinSrc == cosSrc,
        "Sin and Cos must share deduplicated unwrapped angle operand");
  check(liveCmp == 0u && liveNeg == 0u, "Cmp((-z + eps).wwww, far, z) must fold away Cmp and Neg");
  check(liveGe == 1u && liveSelect == 1u,
        "Cmp fold must emit one Ge + Select (and fold away int Select)");
  check(liveLt == 0u, "ConstInt 255 < 0 comparison must constant-fold away");

  dxmt9::drawshader::ShaderSourceContext mslCtx{};
  mslCtx.vsOutLayout.texcoordMask = 0x1u;
  lowerRuntimeAbi(mod, nullptr, mslCtx);
  const auto msl = tryEmitRuntimeMsl(mod).value();
  checkContains(msl, "sincos(", "unwrapped Sin/Cos pair must still fuse into MSL sincos()");
  checkNotContains(msl, "fract(", "MSL must not contain dead SINCOS range-reduction fract()");
}

void runRandomSsaIrOptDifferentialFuzzTests() {
  std::vector<Dxmt9SsaOptDiffCommand> cmds;
  cmds.reserve(1200u);
  for (u32 i = 0u; i < 1200u; ++i) {
    Dxmt9SsaOptDiffCommand c{};
    c.topology = i % 4u;
    c.op_count = 8u + (i % 20u);
    c.pass_mask = ((i % 7u) == 0u) ? (1u + (i % 31u)) : 0x1fu;
    c.flags =
        0x3u |
        (((i % 5u) == 0u) ? 0x4u : 0u);  // special floats + idempotency + periodic const branch
    c.seed = 0x51a07d1ff0000000ull + static_cast<u64>(i) * 0x9e3779b97f4a7c15ull;
    cmds.push_back(c);
  }
  const Dxmt9SsaOptDiffResult res = dxmt9_ephyra_ssa_opt_diff(cmds.data(), cmds.size());
  check(res.error == 0u,
        "random SSA-IR opt differential fuzz failed: error=" + std::to_string(res.error) +
            " failed_step=" + std::to_string(res.failed_step));
  check(res.modules_checked == 1200u, "expected 1200 random SSA-IR modules checked");
  check(res.dag_modules == 300u && res.branch_modules == 300u &&
            res.nested_branch_modules == 300u && res.loop_modules == 300u,
        "expected balanced coverage across DAG, If/Else, Nested If, and Loop topologies");
  check(res.special_float_evals == 1200u, "expected special IEEE-754 float evals on every module");
  check(res.total_folded > 0u && res.total_algebra > 0u && res.total_cse > 0u &&
            res.total_dead_branches > 0u && res.total_dce > 0u,
        "expected every SSA optimizer pass family to fire across the 1200-module fuzz campaign");
}

void runAudit7BreakNodeAndCmpReallocInvariants() {
  // 1) verifyIr negative control: out-of-sync BreakNode::cond must be rejected (A7-P0-S2).
  {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    OutputDecl out0{};
    out0.id = OutputId{0u};
    out0.semantic = OutputSemantic::Color;
    out0.type = ValueType::f32Ty(4u);
    mod.outputs.push_back(out0);

    BasicBlock b0{BlockId{0u}, "cond", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "break_do", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "break_cont", {}, Return{}};
    BasicBlock b3{BlockId{3u}, "exit", {}, Return{}};
    IrInstruction c0{ValueId{0u}, ValueType::boolTy(1u), PrecisionHint::Full, false,
                     ConstBool{true}};
    IrInstruction c1{ValueId{1u}, ValueType::boolTy(1u), PrecisionHint::Full, false,
                     ConstBool{false}};
    IrInstruction col{ValueId{2u}, ValueType::f32Ty(4u), PrecisionHint::Full, false,
                      ConstFloat4{{1.0f, 0.0f, 0.0f, 1.0f}}};
    IrInstruction st{ValueId{}, ValueType::voidTy(), PrecisionHint::Full, false,
                     StoreOutput{OutputId{0u}, ValueId{2u}}};
    mod.instructions = {c0, c1, col, st};
    b0.instIndices = {0u, 1u};
    b0.terminator = CondBranch{ValueId{0u}, BlockId{1u}, BlockId{2u}};
    b1.terminator = Branch{BlockId{3u}};
    b2.terminator = Branch{BlockId{3u}};
    b3.instIndices = {2u, 3u};
    b3.terminator = Return{};
    mod.blocks = {b0, b1, b2, b3};
    // Mismatched BreakNode::cond (c1 != CondBranch::cond c0) MUST be rejected by verifyIr.
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        BreakNode{BlockId{1u}, BlockId{3u}, ValueId{1u}, BlockId{0u}},
        BlockNode{BlockId{2u}},
        BlockNode{BlockId{3u}},
    };
    check(!verifyIr(mod).has_value(),
          "verifyIr must reject BreakNode::cond out of sync with CondBranch");

    // Synchronize BreakNode::cond -> verifyIr passes, and optimizeSsaIr folds the
    // constant-true conditional break into BlockNode + unconditional BreakNode
    // without leaving a dead/invalidated ValueId in BreakNode::cond!
    std::get<BreakNode>(mod.structuredBody[1]).cond = ValueId{0u};
    check(verifyIr(mod).has_value(), "synchronized BreakNode must pass verifyIr");
    optimizeSsaIr(mod);
    check(verifyIr(mod).has_value(),
          "folded constant-true BreakNode must still pass verifyIr after optimizeSsaIr");
    dxmt9::drawshader::ShaderSourceContext breakCtx{};
    lowerRuntimeAbi(mod, nullptr, breakCtx);
    const auto msl = tryEmitRuntimeMsl(mod).value();
    checkNotContains(msl, "v4294967295", "folded BreakNode must never emit invalidated kInvalidId");
  }

  // 2) CMP-to-Select `(k - x) >= 0` with forced vector reallocation (A7-P0-S1)
  //    plus vector Rcp/Pow MSL select literal typing (A7-P1-S2).
  {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    InputDecl in0{};
    in0.id = InputId{0u};
    in0.registerIndex = 0u;
    in0.locationIndex = 0u;
    in0.semantic = InputSemantic::Texcoord;
    in0.usage = 5u;
    in0.usageIndex = 0u;
    in0.type = ValueType::f32Ty(4u);
    mod.inputs = {in0};
    OutputDecl out0{};
    out0.id = OutputId{0u};
    out0.semantic = OutputSemantic::Color;
    out0.type = ValueType::f32Ty(4u);
    mod.outputs.push_back(out0);

    BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
    auto addInst = [&](ValueType ty, InstPayload payload) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      IrInstruction ins{};
      ins.result = ty.isVoid() ? ValueId{} : ValueId{id};
      ins.type = ty;
      ins.payload = std::move(payload);
      mod.instructions.push_back(std::move(ins));
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId x = addInst(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId k = addInst(ValueType::f32Ty(4u), ConstFloat4{{0.5f, 0.5f, 0.5f, 0.5f}});
    const ValueId a = addInst(ValueType::f32Ty(4u), ConstFloat4{{1.0f, 0.0f, 0.0f, 1.0f}});
    const ValueId b = addInst(ValueType::f32Ty(4u), ConstFloat4{{0.0f, 1.0f, 0.0f, 1.0f}});
    const ValueId subKx = addInst(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, k, x});
    const ValueId cmpSel = addInst(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Cmp, subKx, a, b});
    const ValueId vecRcp = addInst(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Rcp, x});
    const ValueId vecPow = addInst(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Pow, vecRcp, x});
    const ValueId combined =
        addInst(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, cmpSel, vecPow});
    (void)addInst(ValueType::voidTy(), StoreOutput{OutputId{0u}, combined});
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});
    // Force `size() == capacity()` so `makeConst` triggers vector reallocation (A7-P0-S1).
    mod.instructions.shrink_to_fit();

    optimizeSsaIr(mod);
    check(verifyIr(mod).has_value(), "CMP (k-x) >= 0 reallocation rewrite must pass verifyIr");
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vsOutLayout.texcoordMask = 0x1u;
    lowerRuntimeAbi(mod, nullptr, ctx);
    const auto rtMsl = tryEmitRuntimeMsl(mod).value();
    checkContains(rtMsl, "float4(3.402823466e+38f)",
                  "runtime MSL vector Rcp select must wrap fallback literal in float4(...)");
    checkContains(rtMsl, "float4(1.0f)",
                  "runtime MSL vector Pow select must wrap fallback literal in float4(...)");
  }
}

void runOptionAOptimizationTests() {
  const std::array<std::array<float, 4>, 4> sampleInputs{{
      {0.3f, 0.7f, -0.4f, 1.2f},
      {0.6f, 0.2f, 0.9f, -1.5f},
      {-0.8f, 0.4f, 0.5f, 0.1f},
      {1.1f, -0.2f, 0.3f, 0.8f},
  }};
  const std::array<std::array<float, 4>, 8> sampleConsts{};
  auto makePs = []() -> IrModule {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    InputDecl in0{};
    in0.id = InputId{0u};
    in0.registerIndex = 0u;
    in0.locationIndex = 0u;
    in0.semantic = InputSemantic::Texcoord;
    in0.usage = 5u;
    in0.usageIndex = 0u;
    in0.type = ValueType::f32Ty(4u);
    InputDecl in1 = in0;
    in1.id = InputId{1u};
    in1.registerIndex = 1u;
    in1.locationIndex = 1u;
    in1.usageIndex = 1u;
    mod.inputs = {in0, in1};
    OutputDecl out0{};
    out0.id = OutputId{0u};
    out0.semantic = OutputSemantic::Color;
    out0.type = ValueType::f32Ty(4u);
    mod.outputs.push_back(out0);
    return mod;
  };
  auto checkVecClose = [](const std::array<float, 4>& a, const std::array<float, 4>& b,
                          std::string_view msg) {
    for (u8 c = 0u; c < 4u; ++c) {
      check(std::fabs(a[c] - b[c]) <= 1.0e-5f, std::string(msg) + " lane " + std::to_string(c));
    }
  };

  // 1) Pass 2C splat/uniform-lane reduction (mirroring 3DMark05 4-lane splatted MAD).
  {
    IrModule mod = makePs();
    BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
    auto add = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                               PrecisionHint::Full, false, std::move(p)});
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId v0 = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId v1 = add(ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    const ValueId aSplat = add(ValueType::f32Ty(4u), Swizzle{v0, {0u, 0u, 0u, 0u}, 4u});
    const ValueId bSplat = add(ValueType::f32Ty(4u), Swizzle{v1, {1u, 1u, 1u, 1u}, 4u});
    const ValueId cSplat = add(ValueType::f32Ty(4u), ConstFloat4{{0.25f, 0.25f, 0.25f, 0.25f}});
    const ValueId mad4 =
        add(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, aSplat, bSplat, cSplat});
    (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, mad4});
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});
    check(verifyIr(mod).has_value(), "splat MAD pre-opt invalid");
    const auto preOut = evalSsaIr(mod, sampleInputs, sampleConsts).at(OutputSemantic::Color);

    optimizeSsaIr(mod);
    check(verifyIr(mod).has_value(), "splat MAD post-opt invalid");
    const auto postOut = evalSsaIr(mod, sampleInputs, sampleConsts).at(OutputSemantic::Color);
    checkVecClose(preOut, postOut, "splat MAD VM parity mismatch");

    u32 scalarMad = 0u;
    u32 vecMad = 0u;
    u32 construct4 = 0u;
    for (const auto& ins : mod.instructions) {
      if (ins.dead) continue;
      if (const auto* t = std::get_if<TernaryOp>(&ins.payload); t && t->op == TernaryKind::Mad) {
        if (ins.type.lanes == 1u) {
          ++scalarMad;
        } else {
          ++vecMad;
        }
      } else if (const auto* cv = std::get_if<ConstructVec>(&ins.payload); cv && cv->count == 4u) {
        ++construct4;
      }
    }
    check(scalarMad == 1u && vecMad == 0u && construct4 == 1u,
          "4-lane splatted MAD must reduce to 1 scalar MAD + ConstructVec4");
  }

  // 2) FloatInterval [lb, ub] lattice & redundant clamp elimination + negative controls.
  {
    IrModule mod = makePs();
    BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
    auto add = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                               PrecisionHint::Full, false, std::move(p)});
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId v0 = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId v1 = add(ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    const ValueId x = add(ValueType::f32Ty(1u), ExtractLane{v0, 0u});
    const ValueId y = add(ValueType::f32Ty(1u), ExtractLane{v1, 0u});
    const ValueId tUnknown = add(ValueType::f32Ty(1u), ExtractLane{v0, 2u});
    const ValueId cZero = add(ValueType::f32Ty(1u), ConstFloat{0.0f});
    const ValueId cOne = add(ValueType::f32Ty(1u), ConstFloat{1.0f});

    const ValueId satX = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, x});
    const ValueId satY = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, y});
    const ValueId satMul = add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, satX, satY});
    check(isProvenUnit01(mod, satMul, 0x1u), "sat(x)*sat(y) must be proven in [0, 1]");
    const ValueId redSatMul = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, satMul});

    const ValueId oneMinusSat = add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Sub, cOne, satX});
    check(isProvenUnit01(mod, oneMinusSat, 0x1u), "1.0 - sat(x) must be proven in [0, 1]");
    const ValueId redSatSub = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, oneMinusSat});

    const ValueId absX = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, x});
    const ValueId redMaxAbs = add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Max, absX, cZero});
    const ValueId redMinSat = add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Min, satY, cOne});

    const ValueId convexLrp =
        add(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Lrp, satX, satY, oneMinusSat});
    check(isProvenUnit01(mod, convexLrp, 0x1u),
          "lrp(sat(x), sat(y), 1-sat(x)) must be proven in [0, 1]");
    const ValueId redSatLrp = add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, convexLrp});

    const ValueId extrapLrp =
        add(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Lrp, tUnknown, satX, satY});
    check(!isProvenUnit01(mod, extrapLrp, 0x1u),
          "extrapolating lrp(unknown, sat, sat) must NOT be proven in [0, 1]");
    const ValueId keptSatExtrap =
        add(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, extrapLrp});

    const ValueId s0 = add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, redSatMul, redSatSub});
    const ValueId s1 = add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, redMaxAbs, redMinSat});
    const ValueId s2 =
        add(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, redSatLrp, keptSatExtrap});
    const ValueId outV = add(ValueType::f32Ty(4u), ConstructVec{{s0, s1, s2, cOne}, 4u});
    (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, outV});
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});

    check(verifyIr(mod).has_value(), "interval test pre-opt invalid");
    optimizeSsaIr(mod);
    check(verifyIr(mod).has_value(), "interval test post-opt invalid");

    u32 liveMax = 0u;
    u32 liveMin = 0u;
    u32 liveSat = 0u;
    for (const auto& ins : mod.instructions) {
      if (ins.dead) continue;
      if (const auto* u = std::get_if<UnaryOp>(&ins.payload); u && u->op == UnaryKind::Saturate) {
        ++liveSat;
      } else if (const auto* b = std::get_if<BinaryOp>(&ins.payload)) {
        if (b->op == BinaryKind::Max) ++liveMax;
        if (b->op == BinaryKind::Min) ++liveMin;
      }
    }
    check(liveMax == 0u, "max(abs(x), 0) must be eliminated");
    check(liveMin == 0u, "min(sat(y), 1) must be eliminated");
    // Only sat(x), sat(y), and sat(extrapLrp) must survive (3 total).
    check(liveSat == 3u,
          "expected exactly 3 live Saturate ops (sat(x), sat(y), sat(extrapLrp)), got " +
              std::to_string(liveSat));
  }

  // 2b) Acyclic Phi vs cyclic Phi interval lattice check.
  {
    IrModule mod = makePs();
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "then", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "else", {}, Return{}};
    BasicBlock b3{BlockId{3u}, "merge", {}, Return{}};
    auto addTo = [&](BasicBlock& bb, ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                               PrecisionHint::Full, false, std::move(p)});
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId v0 = addTo(b0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId x = addTo(b0, ValueType::f32Ty(1u), ExtractLane{v0, 0u});
    const ValueId cZero = addTo(b0, ValueType::f32Ty(1u), ConstFloat{0.0f});
    const ValueId cond = addTo(b0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, x, cZero});
    b0.terminator = CondBranch{cond, BlockId{1u}, BlockId{2u}};
    const ValueId satT = addTo(b1, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, x});
    b1.terminator = Branch{BlockId{3u}};
    const ValueId satF = addTo(b2, ValueType::f32Ty(1u), ConstFloat{0.5f});
    b2.terminator = Branch{BlockId{3u}};
    const ValueId acyclicPhi =
        addTo(b3, ValueType::f32Ty(1u), Phi{{{BlockId{1u}, satT}, {BlockId{2u}, satF}}});
    const ValueId outV =
        addTo(b3, ValueType::f32Ty(4u), ConstructVec{{acyclicPhi, cZero, cZero, cZero}, 4u});
    (void)addTo(b3, ValueType::voidTy(), StoreOutput{OutputId{0u}, outV});
    mod.blocks = {b0, b1, b2, b3};
    check(isProvenUnit01(mod, acyclicPhi, 0x1u),
          "acyclic Phi merging sat(x) and 0.5 must be proven in [0, 1]");

    // Cyclic Phi negative control: self-referential backedge must fail closed without hanging.
    IrModule cyc = makePs();
    BasicBlock cb0{BlockId{0u}, "entry", {}, Branch{BlockId{1u}}};
    BasicBlock cb1{BlockId{1u}, "loop", {}, Branch{BlockId{1u}}};
    const ValueId seed{0u};
    cyc.instructions.push_back(
        IrInstruction{seed, ValueType::f32Ty(1u), PrecisionHint::Full, false, ConstFloat{0.5f}});
    cb0.instIndices.push_back(0u);
    const ValueId cycPhi{1u};
    cyc.instructions.push_back(IrInstruction{cycPhi, ValueType::f32Ty(1u), PrecisionHint::Full,
                                             false,
                                             Phi{{{BlockId{0u}, seed}, {BlockId{1u}, cycPhi}}}});
    cb1.instIndices.push_back(1u);
    cyc.blocks = {cb0, cb1};
    const FloatInterval iv = provenIntervalForLane(cyc, cycPhi, 0u);
    check(!iv.lb.has_value() && !iv.ub.has_value(),
          "cyclic Phi must fail closed with unbounded interval");
  }

  // 3) Pass 3.5 Sub(Mul(a, b), k) and Sub(c, Mul(a, k)) FMA fusion.
  {
    IrModule mod = makePs();
    BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
    auto add = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                               PrecisionHint::Full, false, std::move(p)});
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId a = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId b = add(ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    const ValueId k025 = add(ValueType::f32Ty(4u), ConstFloat4{{0.25f, 0.25f, 0.25f, 0.25f}});
    const ValueId k050 = add(ValueType::f32Ty(4u), ConstFloat4{{0.5f, 0.5f, 0.5f, 0.5f}});
    const ValueId m1 = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, a, b});
    const ValueId s1 = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, m1, k025});
    const ValueId m2 = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, a, k050});
    const ValueId s2 = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, b, m2});
    const ValueId sum = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, s1, s2});
    (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, sum});
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});
    check(verifyIr(mod).has_value(), "Pass 3.5 FMA test pre-opt invalid");
    const auto preOut = evalSsaIr(mod, sampleInputs, sampleConsts).at(OutputSemantic::Color);

    optimizeSsaIr(mod);
    check(verifyIr(mod).has_value(), "Pass 3.5 FMA test post-opt invalid");
    const auto postOut = evalSsaIr(mod, sampleInputs, sampleConsts).at(OutputSemantic::Color);
    checkVecClose(preOut, postOut, "Pass 3.5 Sub/Mul FMA VM parity mismatch");

    u32 liveMul = 0u;
    u32 liveSub = 0u;
    u32 liveMad = 0u;
    for (const auto& ins : mod.instructions) {
      if (ins.dead) continue;
      if (const auto* bin = std::get_if<BinaryOp>(&ins.payload)) {
        if (bin->op == BinaryKind::Mul) ++liveMul;
        if (bin->op == BinaryKind::Sub) ++liveSub;
      } else if (const auto* t = std::get_if<TernaryOp>(&ins.payload);
                 t && t->op == TernaryKind::Mad) {
        ++liveMad;
      }
    }
    check(liveMul == 0u && liveSub == 0u && liveMad == 2u,
          "Sub(Mul(a,b), 0.25) and Sub(b, Mul(a, 0.5)) must fuse into 2 Mad ops");
  }

  // 4) Splatted 4-lane Cmp & Slt reduced to scalar must emit scalar literals in both MSL emitters.
  {
    IrModule mod = makePs();
    BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
    auto add = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(mod.instructions.size());
      mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                               PrecisionHint::Full, false, std::move(p)});
      bb.instIndices.push_back(id);
      return ValueId{id};
    };
    const ValueId v0 = add(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId v1 = add(ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    const ValueId aSplat = add(ValueType::f32Ty(4u), Swizzle{v0, {0u, 0u, 0u, 0u}, 4u});
    const ValueId bSplat = add(ValueType::f32Ty(4u), Swizzle{v1, {1u, 1u, 1u, 1u}, 4u});
    const ValueId cSplat = add(ValueType::f32Ty(4u), ConstFloat4{{0.25f, 0.25f, 0.25f, 0.25f}});
    const ValueId cmp4 =
        add(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Cmp, aSplat, bSplat, cSplat});
    const ValueId slt4 = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Slt, aSplat, bSplat});
    const ValueId outV = add(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, cmp4, slt4});
    (void)add(ValueType::voidTy(), StoreOutput{OutputId{0u}, outV});
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});

    optimizeSsaIr(mod);
    check(verifyIr(mod).has_value(), "splat Cmp/Slt post-opt invalid");
    u32 scalarCmp = 0u;
    u32 scalarSlt = 0u;
    for (const auto& ins : mod.instructions) {
      if (ins.dead) continue;
      if (const auto* t = std::get_if<TernaryOp>(&ins.payload);
          t && t->op == TernaryKind::Cmp && ins.type.lanes == 1u) {
        ++scalarCmp;
      } else if (const auto* b = std::get_if<BinaryOp>(&ins.payload);
                 b && b->op == BinaryKind::Slt && ins.type.lanes == 1u) {
        ++scalarSlt;
      }
    }
    check(scalarCmp == 1u && scalarSlt == 1u,
          "splatted 4-lane Cmp and Slt must reduce to 1-lane ops");

    const std::string standaloneMsl = emitSsaIrToMsl(mod);
    checkNotContains(standaloneMsl, ">= float4(0.0f)",
                     "standalone MSL scalar Cmp must not compare against float4(0.0f)");
    checkNotContains(standaloneMsl, "select(float4(0.0f), float4(1.0f)",
                     "standalone MSL scalar Slt must not select float4 literals");

    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vsOutLayout.texcoordMask = 0x3u;
    lowerRuntimeAbi(mod, nullptr, ctx);
    const std::string runtimeMsl = tryEmitRuntimeMsl(mod).value();
    checkNotContains(runtimeMsl, ">= float4(0.0f)",
                     "runtime MSL scalar Cmp must not compare against float4(0.0f)");
    checkNotContains(runtimeMsl, "select(float4(0.0f), float4(1.0f)",
                     "runtime MSL scalar Slt must not select float4 literals");
  }
}

void runLeanExtractedKernelTests() {
  namespace opt_gen = dxmt9::ir::generated;
  namespace sh_gen = dxmt9::shaders::generated;

  // 1) sampleTexDemandedCoordMaskForPass: SM3 pre-ABI 2D non-shadow preserves .z for Splat/Dce/AirOps
  //    and drops .z only for VaryingLiveness; SM1 pre-ABI preserves .z for all 4 pass kinds.
  check(opt_gen::sampleTexDemandedCoordMaskForPass(opt_gen::OptDemandPassKind::Splat, true, 3u,
                                                   false, 0u, false, 0u, false, false) == 0x7u,
        "Splat pre-ABI SM3 2D must preserve .z");
  check(opt_gen::sampleTexDemandedCoordMaskForPass(opt_gen::OptDemandPassKind::Dce, true, 3u, false,
                                                   0u, false, 0u, false, false) == 0x7u,
        "Dce pre-ABI SM3 2D must preserve .z");
  check(opt_gen::sampleTexDemandedCoordMaskForPass(opt_gen::OptDemandPassKind::AirOps, true, 3u,
                                                   false, 0u, false, 0u, false, false) == 0x7u,
        "AirOps pre-ABI SM3 2D must preserve .z");
  check(
      opt_gen::sampleTexDemandedCoordMaskForPass(opt_gen::OptDemandPassKind::VaryingLiveness, true,
                                                 3u, false, 0u, false, 0u, false, false) == 0x3u,
      "VaryingLiveness pre-ABI SM3 2D non-shadow must drop .z");
  for (auto pass :
       {opt_gen::OptDemandPassKind::Splat, opt_gen::OptDemandPassKind::Dce,
        opt_gen::OptDemandPassKind::VaryingLiveness, opt_gen::OptDemandPassKind::AirOps}) {
    check(opt_gen::sampleTexDemandedCoordMaskForPass(pass, true, 1u, false, 0u, false, 0u, false,
                                                     false) == 0x7u,
          "SM1 pre-ABI must preserve .z for all pass kinds");
  }

  // 2) vlkFromConstF32Bits: -0.0f, +0.0f, 1.0e-6f, NaN.
  const u8 vNegZero = opt_gen::vlkFromConstF32Bits(0x80000000u);
  check(!opt_gen::vlkSatisfiesGe0(vNegZero) && opt_gen::vlkSatisfiesLe1(vNegZero) &&
            !opt_gen::vlkSatisfiesUnit01(vNegZero),
        "vlk(-0.0f) must satisfy !Ge0 && Le1 && !Unit01");
  const u8 vPosZero = opt_gen::vlkFromConstF32Bits(0x00000000u);
  check(opt_gen::vlkSatisfiesGe0(vPosZero) && opt_gen::vlkSatisfiesLe1(vPosZero) &&
            opt_gen::vlkSatisfiesUnit01(vPosZero) && !opt_gen::vlkSatisfiesGe1e6(vPosZero),
        "vlk(+0.0f) must satisfy Ge0 && Le1 && Unit01 && !Ge1e6");
  const u8 v1e6 = opt_gen::vlkFromConstF32Bits(0x358637bdu);
  check(opt_gen::vlkSatisfiesGe1e6(v1e6) && opt_gen::vlkSatisfiesUnit01(v1e6),
        "vlk(1.0e-6f) must satisfy Ge1e6 && Unit01");
  const u8 vNan = opt_gen::vlkFromConstF32Bits(0x7fc00000u);
  check(!opt_gen::vlkSatisfiesGe0(vNan) && !opt_gen::vlkSatisfiesGe1e6(vNan) &&
            !opt_gen::vlkSatisfiesLe1(vNan) && !opt_gen::vlkSatisfiesUnit01(vNan),
        "vlk(NaN) must fail closed on all predicates");

  // 3) canonicalBufferSlot: VS (30 slots < 30), PS (11 slots < 13), pairwise disjoint, cross-stage
  //    rejected.
  std::array<bool, 32> vsSeen{};
  auto recordVs = [&](std::optional<u32> s, std::string_view label) {
    check(s.has_value() && *s < 30u, label);
    check(!vsSeen[*s], label);
    vsSeen[*s] = true;
  };
  recordVs(sh_gen::canonicalBufferSlot(true, sh_gen::MslBufferRole::VsConsts, 0u), "VsConsts slot");
  recordVs(sh_gen::canonicalBufferSlot(true, sh_gen::MslBufferRole::FfpVs, 0u), "FfpVs slot");
  recordVs(sh_gen::canonicalBufferSlot(true, sh_gen::MslBufferRole::DrawVolatile, 0u),
           "DrawVolatile slot");
  for (u32 st = 0u; st < 16u; ++st) {
    recordVs(sh_gen::canonicalBufferSlot(true, sh_gen::MslBufferRole::RawStream, st),
             "RawStream slot");
  }
  for (u32 b = 0u; b < 11u; ++b) {
    recordVs(sh_gen::canonicalBufferSlot(true, sh_gen::MslBufferRole::VsBank, b), "VsBank slot");
  }
  check(!sh_gen::canonicalBufferSlot(true, sh_gen::MslBufferRole::PsConsts, 0u).has_value(),
        "VS query for PsConsts must return nullopt");

  std::array<bool, 16> psSeen{};
  auto recordPs = [&](std::optional<u32> s, std::string_view label) {
    check(s.has_value() && *s < 13u, label);
    check(!psSeen[*s], label);
    psSeen[*s] = true;
  };
  recordPs(sh_gen::canonicalBufferSlot(false, sh_gen::MslBufferRole::PsConsts, 0u),
           "PsConsts slot");
  recordPs(sh_gen::canonicalBufferSlot(false, sh_gen::MslBufferRole::FfpPs, 0u), "FfpPs slot");
  recordPs(sh_gen::canonicalBufferSlot(false, sh_gen::MslBufferRole::SamplerLodBias, 0u),
           "SamplerLodBias slot");
  recordPs(sh_gen::canonicalBufferSlot(false, sh_gen::MslBufferRole::FsVolatile, 0u),
           "FsVolatile slot");
  for (u32 b = 0u; b < 7u; ++b) {
    recordPs(sh_gen::canonicalBufferSlot(false, sh_gen::MslBufferRole::PsBank, b), "PsBank slot");
  }
  check(!sh_gen::canonicalBufferSlot(false, sh_gen::MslBufferRole::VsConsts, 0u).has_value(),
        "PS query for VsConsts must return nullopt");

  // 4) computeRuntimeAbiSamplerMasks: disjointness, subset invariants, LOD-bias gating.
  const auto psMasks = sh_gen::computeRuntimeAbiSamplerMasks(true, 0x00ffu, 0x00ffu, 0x0003u,
                                                             0x0002u, 0x0004u, 0x0008u, true);
  check((psMasks.halfSampleSafeMask & psMasks.sampledDepthUsedMask) == 0u,
        "halfSampleSafeMask must be disjoint from sampledDepthUsedMask");
  check((psMasks.halfSampleSafeMask & psMasks.shadowCompareUsedMask) == 0u,
        "halfSampleSafeMask must be disjoint from shadowCompareUsedMask");
  check((psMasks.halfSampleSafeMask & psMasks.fetch4SamplerMask) == 0u,
        "halfSampleSafeMask must be disjoint from fetch4SamplerMask");
  check((psMasks.halfSampleSafeMask & 0x0008u) == 0u,
        "halfSampleSafeMask must exclude pixel fusedTileMask");
  check((psMasks.shadowCompareUsedMask & psMasks.sampledDepthUsedMask) ==
            psMasks.shadowCompareUsedMask,
        "shadowCompareUsedMask must be subset of sampledDepthUsedMask");
  check((psMasks.sampledDepthUsedMask & psMasks.usedSamplerMask) == psMasks.sampledDepthUsedMask,
        "sampledDepthUsedMask must be subset of usedSamplerMask");
  check(psMasks.usesSamplerLodBias, "PS with active samplers and ctxLodBias must set lod bias");

  const auto emptyPsMasks =
      sh_gen::computeRuntimeAbiSamplerMasks(true, 0x0003u, 0x0003u, 0u, 0u, 0u, 0x0003u, true);
  check(emptyPsMasks.usedSamplerMask == 0u && !emptyPsMasks.usesSamplerLodBias,
        "PS with all samplers fused away must disable samplerLodBias");
  const auto vsMasks = sh_gen::computeRuntimeAbiSamplerMasks(false, 0x000fu, 0x000fu, 0x0003u,
                                                             0x0002u, 0x0004u, 0x000fu, true);
  check(!vsMasks.usesSamplerLodBias && vsMasks.usedSamplerMask == 0x000fu &&
            vsMasks.sampledDepthTextureMask == 0u && vsMasks.sampledDepthUsedMask == 0u &&
            vsMasks.shadowCompareUsedMask == 0u && vsMasks.halfSampleSafeMask == 0u &&
            vsMasks.fetch4SamplerMask == 0u,
        "VS must ignore fusedTileMask, pixel sampler masks, and disable samplerLodBias");
}

void runExactPow2DivAndPostAbiDeadBranchTests() {
  auto makeBasePs = []() -> IrModule {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    InputDecl in0{};
    in0.id = InputId{0u};
    in0.registerIndex = 0u;
    in0.locationIndex = 0u;
    in0.semantic = InputSemantic::Texcoord;
    in0.usage = 5u;
    in0.usageIndex = 0u;
    in0.type = ValueType::f32Ty(4u);
    mod.inputs = {in0};
    OutputDecl out0{};
    out0.id = OutputId{0u};
    out0.semantic = OutputSemantic::Color;
    out0.type = ValueType::f32Ty(4u);
    mod.outputs.push_back(out0);
    return mod;
  };
  auto addInst = [](IrModule& mod, BasicBlock& bb, ValueType ty, InstPayload p) -> ValueId {
    const u32 id = static_cast<u32>(mod.instructions.size());
    mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                             PrecisionHint::Full, false, std::move(p)});
    bb.instIndices.push_back(id);
    return ValueId{id};
  };

  // 1) Scalar and vector exact pow2 divisions rewrite to Mul by exact reciprocal,
  // and Add(Div(x, 2.0), c) contracts downstream to Mad(x, 0.5, c).
  {
    IrModule mod = makeBasePs();
    BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
    const ValueId x4 = addInst(mod, bb, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId x = addInst(mod, bb, ValueType::f32Ty(1u), ExtractLane{x4, 0u});
    const ValueId c2 = addInst(mod, bb, ValueType::f32Ty(1u), ConstFloat{2.0f});
    const ValueId cNeg4 = addInst(mod, bb, ValueType::f32Ty(1u), ConstFloat{-4.0f});
    const ValueId cHalf = addInst(mod, bb, ValueType::f32Ty(1u), ConstFloat{0.5f});
    const ValueId cAdd = addInst(mod, bb, ValueType::f32Ty(1u), ConstFloat{3.0f});
    const ValueId d2 = addInst(mod, bb, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, x, c2});
    const ValueId mad = addInst(mod, bb, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, d2, cAdd});
    const ValueId dNeg4 =
        addInst(mod, bb, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, x, cNeg4});
    const ValueId dHalf =
        addInst(mod, bb, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, x, cHalf});
    const ValueId mixDiv =
        addInst(mod, bb, ValueType::f32Ty(4u), ConstFloat4{{2.0f, -4.0f, 0.25f, 1.0f}});
    const ValueId dVec =
        addInst(mod, bb, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Div, x4, mixDiv});
    const ValueId s0 =
        addInst(mod, bb, ValueType::f32Ty(4u), ConstructVec{{mad, dNeg4, dHalf, x}, 4u});
    const ValueId outV =
        addInst(mod, bb, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, s0, dVec});
    (void)addInst(mod, bb, ValueType::voidTy(), StoreOutput{OutputId{0u}, outV});
    mod.blocks.push_back(std::move(bb));
    mod.structuredBody.push_back(BlockNode{BlockId{0u}});

    optimizeSsaIr(mod);
    check(verifyIr(mod).has_value(), "exact pow2 Div rewrite produced invalid IR");
    bool sawMadHalf = false;
    bool sawVecRecip = false;
    for (const auto& ins : mod.instructions) {
      if (ins.dead) continue;
      if (const auto* b = std::get_if<BinaryOp>(&ins.payload)) {
        check(b->op != BinaryKind::Div, "exact pow2 Div must all be rewritten to Mul");
      }
      if (const auto* t = std::get_if<TernaryOp>(&ins.payload); t && t->op == TernaryKind::Mad) {
        if (const auto* cf = std::get_if<ConstFloat>(&mod.instructions[t->b.id].payload)) {
          if (std::bit_cast<u32>(cf->value) == 0x3f000000u) sawMadHalf = true;
        }
        if (const auto* cf = std::get_if<ConstFloat>(&mod.instructions[t->a.id].payload)) {
          if (std::bit_cast<u32>(cf->value) == 0x3f000000u) sawMadHalf = true;
        }
      }
      if (const auto* cf4 = std::get_if<ConstFloat4>(&ins.payload)) {
        if (std::bit_cast<u32>(cf4->value[0]) == 0x3f000000u &&
            std::bit_cast<u32>(cf4->value[1]) == 0xbe800000u &&
            std::bit_cast<u32>(cf4->value[2]) == 0x40800000u &&
            std::bit_cast<u32>(cf4->value[3]) == 0x3f800000u) {
          sawVecRecip = true;
        }
      }
    }
    check(sawMadHalf, "Add(Div(x, 2.0), c) must fold to Mad(x, 0.5, c)");
    check(sawVecRecip, "mixed vector exact pow2 Div must materialize exact reciprocals");
  }

  // 2) Non-pow2 (3.0), zero (0.0), subnormal (0x00400000), and 2^127 (0x7f000000) stay Div.
  {
    const std::array<u32, 4> rejectedBits{0x40400000u, 0x00000000u, 0x00400000u, 0x7f000000u};
    for (u32 bits : rejectedBits) {
      IrModule mod = makeBasePs();
      BasicBlock bb{BlockId{0u}, "entry", {}, Return{}};
      const ValueId x4 = addInst(mod, bb, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
      const ValueId x = addInst(mod, bb, ValueType::f32Ty(1u), ExtractLane{x4, 0u});
      const ValueId d =
          addInst(mod, bb, ValueType::f32Ty(1u), ConstFloat{std::bit_cast<float>(bits)});
      const ValueId q = addInst(mod, bb, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, x, d});
      const ValueId outV = addInst(mod, bb, ValueType::f32Ty(4u), ConstructVec{{q, q, q, q}, 4u});
      (void)addInst(mod, bb, ValueType::voidTy(), StoreOutput{OutputId{0u}, outV});
      mod.blocks.push_back(std::move(bb));
      mod.structuredBody.push_back(BlockNode{BlockId{0u}});

      optimizeSsaIr(mod);
      bool sawDiv = false;
      for (const auto& ins : mod.instructions) {
        if (ins.dead) continue;
        if (const auto* b = std::get_if<BinaryOp>(&ins.payload); b && b->op == BinaryKind::Div) {
          sawDiv = true;
        }
      }
      check(sawDiv, "non-pow2, zero, subnormal, or exp=254 divisor must NOT rewrite to Mul");
    }
  }

  // 3) Post-ABI dead branch elimination removes constant-condition CondBranch and verifies.
  {
    IrModule mod = makeBasePs();
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "then", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "else", {}, Return{}};
    BasicBlock b3{BlockId{3u}, "merge", {}, Return{}};
    const ValueId cond = addInst(mod, b0, ValueType::boolTy(1u), ConstBool{true});
    b0.terminator = CondBranch{cond, BlockId{1u}, BlockId{2u}};
    const ValueId cT =
        addInst(mod, b1, ValueType::f32Ty(4u), ConstFloat4{{1.0f, 0.0f, 0.0f, 1.0f}});
    b1.terminator = Branch{BlockId{3u}};
    const ValueId cF =
        addInst(mod, b2, ValueType::f32Ty(4u), ConstFloat4{{0.0f, 1.0f, 0.0f, 1.0f}});
    b2.terminator = Branch{BlockId{3u}};
    const ValueId phi =
        addInst(mod, b3, ValueType::f32Ty(4u), Phi{{{BlockId{1u}, cT}, {BlockId{2u}, cF}}});
    (void)addInst(mod, b3, ValueType::voidTy(), StoreOutput{OutputId{0u}, phi});
    b3.terminator = Return{};
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2), std::move(b3)};
    mod.structuredBody = {
        IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {BlockNode{BlockId{2u}}}, BlockId{3u}},
        BlockNode{BlockId{3u}},
    };
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.vsOutLayout.texcoordMask = 0x1u;
    lowerRuntimeAbi(mod, nullptr, ctx);
    check(verifyIr(mod).has_value(), "post-ABI dead branch elimination produced invalid IR");
    for (const auto& bb : mod.blocks) {
      check(!std::holds_alternative<CondBranch>(bb.terminator),
            "constant-condition CondBranch must be eliminated post-ABI");
    }
  }
}

void runSplitHeavyCondBlocksTests() {
  auto makeTwoInputPs = []() -> IrModule {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    for (u32 r = 0u; r < 2u; ++r) {
      InputDecl in{};
      in.id = InputId{r};
      in.registerIndex = r;
      in.locationIndex = r;
      in.semantic = InputSemantic::Texcoord;
      in.usage = 5u;
      in.usageIndex = r;
      in.type = ValueType::f32Ty(4u);
      mod.inputs.push_back(in);
    }
    OutputDecl out0{};
    out0.id = OutputId{0u};
    out0.semantic = OutputSemantic::Color;
    out0.type = ValueType::f32Ty(4u);
    mod.outputs.push_back(out0);
    return mod;
  };
  auto addInst = [](IrModule& mod, BasicBlock& bb, ValueType ty, InstPayload p) -> ValueId {
    const u32 id = static_cast<u32>(mod.instructions.size());
    mod.instructions.push_back(IrInstruction{ty.isVoid() ? ValueId{} : ValueId{id}, ty,
                                             PrecisionHint::Full, false, std::move(p)});
    bb.instIndices.push_back(id);
    return ValueId{id};
  };
  auto runMslOptValidator = [](const std::string& optTraceV1Text) {
    const char* envBin = std::getenv("DXMT9_MSL_VALIDATOR_BIN");
    const std::string bin = (envBin != nullptr && envBin[0] != '\0')
                                ? std::string(envBin)
                                : std::string("formal/lean/.lake/build/bin/"
                                              "dxmt9-shader-msl-validator");
    if (envBin != nullptr && envBin[0] != '\0') {
      check(std::filesystem::exists(bin), "DXMT9_MSL_VALIDATOR_BIN missing: " + bin);
    } else if (!std::filesystem::exists(bin)) {
      return;
    }
    const auto tmpPath =
        std::filesystem::temp_directory_path() / "dxmt9_split_opt_trace_test.txt";
    {
      std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
      check(bool(out), "failed to write temp OPT_TRACE_V1 file");
      out << "BEGIN_OPT_TRACE\n" << optTraceV1Text;
      if (!optTraceV1Text.empty() && optTraceV1Text.back() != '\n') out << '\n';
      out << "END_OPT_TRACE\nQUIT\n";
    }
    const std::string cmd = "\"" + bin + "\" < \"" + tmpPath.string() + "\" 2>&1";
    FILE* pipe = popen(cmd.c_str(), "r");
    check(pipe != nullptr, "popen failed for dxmt9-shader-msl-validator");
    std::string output;
    char buf[512];
    while (std::fgets(buf, sizeof(buf), pipe) != nullptr) {
      output += buf;
    }
    const int rc = pclose(pipe);
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);
    check(rc == 0, "dxmt9-shader-msl-validator failed: " + output);
    check(output.find("VALID") != std::string::npos && output.find("REJECT") == std::string::npos,
          "dxmt9-shader-msl-validator rejected split trace: " + output);
  };
  auto checkEvalEq = [](const IrModule& pre, const IrModule& post, std::string_view label) {
    const std::array<std::array<float, 4>, 8> consts{};
    for (float condVal : {-1.0f, 1.0f}) {
      const std::array<std::array<float, 4>, 4> inputs{{
          {0.3f, 0.7f, -0.2f, 1.0f},
          {condVal, 0.0f, 0.0f, 0.0f},
          {0.0f, 0.0f, 0.0f, 0.0f},
          {0.0f, 0.0f, 0.0f, 0.0f},
      }};
      const auto outPre = evalSsaIr(pre, inputs, consts);
      const auto outPost = evalSsaIr(post, inputs, consts);
      const auto itPre = outPre.find(OutputSemantic::Color);
      const auto itPost = outPost.find(OutputSemantic::Color);
      check(itPre != outPre.end() && itPost != outPost.end(),
            std::string(label) + ": missing Color output");
      for (u32 c = 0u; c < 4u; ++c) {
        check(std::fabs(itPre->second[c] - itPost->second[c]) <= 1e-5f,
              std::string(label) + ": output mismatch between pre and post split IR");
      }
    }
  };

  // 1) heavy_if_block_splits_and_certifies (non-empty else arm).
  {
    IrModule mod = makeTwoInputPs();
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "then", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "else", {}, Return{}};
    BasicBlock b3{BlockId{3u}, "merge", {}, Return{}};
    const ValueId x4 = addInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId c4 = addInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    const ValueId cx = addInst(mod, b0, ValueType::f32Ty(1u), ExtractLane{c4, 0u});
    const ValueId zero = addInst(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.0f});
    const ValueId cond = addInst(mod, b0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, cx, zero});
    b0.terminator = CondBranch{cond, BlockId{1u}, BlockId{2u}};

    ValueId acc = x4;
    for (u32 i = 0u; i < 150u; ++i) {
      const ValueId s = addInst(mod, b1, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Sin, acc});
      acc = addInst(mod, b1, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, s, x4});
    }
    b1.terminator = Branch{BlockId{3u}};

    const ValueId elseVal =
        addInst(mod, b2, ValueType::f32Ty(4u), ConstFloat4{{0.25f, 0.5f, 0.75f, 1.0f}});
    b2.terminator = Branch{BlockId{3u}};

    const ValueId phi =
        addInst(mod, b3, ValueType::f32Ty(4u), Phi{{{BlockId{1u}, acc}, {BlockId{2u}, elseVal}}});
    (void)addInst(mod, b3, ValueType::voidTy(), StoreOutput{OutputId{0u}, phi});
    b3.terminator = Return{};
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2), std::move(b3)};
    mod.structuredBody = {
        IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {BlockNode{BlockId{2u}}}, BlockId{3u}},
        BlockNode{BlockId{3u}},
    };
    const IrModule preMod = mod;
    OptTranslationTrace trace{};
    const IrOptStats stats = optimizeSsaIrWithTrace(mod, trace, {}, /*fastMath=*/false);
    check(stats.heavyBranchesSplit > 0u,
          "heavy_if_block_splits_and_certifies: expected heavyBranchesSplit > 0");
    check(verifyIr(mod).has_value(),
          "heavy_if_block_splits_and_certifies: verifyIr failed after split");
    checkContains(trace.optTraceV1Text, "PRE_SPLIT_IR",
                  "heavy_if_block_splits_and_certifies: trace missing PRE_SPLIT_IR");
    checkContains(trace.optTraceV1Text, "SPLIT_STEPS",
                  "heavy_if_block_splits_and_certifies: trace missing SPLIT_STEPS");
    checkEvalEq(preMod, mod, "heavy_if_block_splits_and_certifies");
    runMslOptValidator(trace.optTraceV1Text);
  }

  // 2) heavy_if_empty_else_remaps_condbb_phi (eBb == mergeBb, merge Phi reads headVal & condBb).
  {
    IrModule mod = makeTwoInputPs();
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "then", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "merge", {}, Return{}};
    const ValueId x4 = addInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId c4 = addInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    const ValueId cx = addInst(mod, b0, ValueType::f32Ty(1u), ExtractLane{c4, 0u});
    const ValueId zero = addInst(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.0f});
    const ValueId cond = addInst(mod, b0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, cx, zero});
    const ValueId outerVal =
        addInst(mod, b0, ValueType::f32Ty(4u), ConstFloat4{{1.0f, 2.0f, 3.0f, 4.0f}});
    b0.terminator = CondBranch{cond, BlockId{1u}, BlockId{2u}};

    ValueId acc = x4;
    ValueId headVal{};
    for (u32 i = 0u; i < 150u; ++i) {
      const ValueId s = addInst(mod, b1, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Sin, acc});
      acc = addInst(mod, b1, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, s, x4});
      if (i == 10u) headVal = acc;
    }
    b1.terminator = Branch{BlockId{2u}};

    const ValueId phiTail =
        addInst(mod, b2, ValueType::f32Ty(4u), Phi{{{BlockId{1u}, acc}, {BlockId{0u}, outerVal}}});
    const ValueId phiHead = addInst(
        mod, b2, ValueType::f32Ty(4u), Phi{{{BlockId{1u}, headVal}, {BlockId{0u}, x4}}});
    const ValueId sum =
        addInst(mod, b2, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, phiTail, phiHead});
    (void)addInst(mod, b2, ValueType::voidTy(), StoreOutput{OutputId{0u}, sum});
    b2.terminator = Return{};
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2)};
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {}, BlockId{2u}},
        BlockNode{BlockId{2u}},
    };
    const IrModule preMod = mod;
    OptTranslationTrace trace{};
    const IrOptStats stats = optimizeSsaIrWithTrace(mod, trace, {}, /*fastMath=*/false);
    check(stats.heavyBranchesSplit > 0u,
          "heavy_if_empty_else_remaps_condbb_phi: expected heavyBranchesSplit > 0");
    check(verifyIr(mod).has_value(),
          "heavy_if_empty_else_remaps_condbb_phi: verifyIr failed after split");
    bool sawJoinEdge = false;
    bool sawThen1Edge = false;
    for (u32 id : mod.blocks[2].instIndices) {
      if (const auto* phi = std::get_if<Phi>(&mod.instructions[id].payload)) {
        for (const auto& [pred, val] : phi->incoming) {
          check(pred.id != 0u && pred.id != 1u,
                "heavy_if_empty_else_remaps_condbb_phi: stale pred 0/1 left in merge Phi");
          if (pred.id == 3u) sawJoinEdge = true;
          if (pred.id == 4u) sawThen1Edge = true;
        }
      }
    }
    check(sawJoinEdge && sawThen1Edge,
          "heavy_if_empty_else_remaps_condbb_phi: expected remapped joinBb/then1Bb Phi edges");
    checkEvalEq(preMod, mod, "heavy_if_empty_else_remaps_condbb_phi");
    runMslOptValidator(trace.optTraceV1Text);
  }

  // 3) small_if_block_not_split.
  {
    IrModule mod = makeTwoInputPs();
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "then", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "merge", {}, Return{}};
    const ValueId x4 = addInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId c4 = addInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    const ValueId cx = addInst(mod, b0, ValueType::f32Ty(1u), ExtractLane{c4, 0u});
    const ValueId zero = addInst(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.0f});
    const ValueId cond = addInst(mod, b0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, cx, zero});
    b0.terminator = CondBranch{cond, BlockId{1u}, BlockId{2u}};
    const ValueId s = addInst(mod, b1, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Sin, x4});
    b1.terminator = Branch{BlockId{2u}};
    const ValueId phi =
        addInst(mod, b2, ValueType::f32Ty(4u), Phi{{{BlockId{1u}, s}, {BlockId{0u}, x4}}});
    (void)addInst(mod, b2, ValueType::voidTy(), StoreOutput{OutputId{0u}, phi});
    b2.terminator = Return{};
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2)};
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {}, BlockId{2u}},
        BlockNode{BlockId{2u}},
    };
    const IrOptStats stats = optimizeSsaIr(mod);
    check(stats.heavyBranchesSplit == 0u,
          "small_if_block_not_split: expected heavyBranchesSplit == 0");
  }

  // 4) discard_in_then_not_split.
  {
    IrModule mod = makeTwoInputPs();
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "then", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "merge", {}, Return{}};
    const ValueId x4 = addInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId c4 = addInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}});
    const ValueId cx = addInst(mod, b0, ValueType::f32Ty(1u), ExtractLane{c4, 0u});
    const ValueId zero = addInst(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.0f});
    const ValueId cond = addInst(mod, b0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, cx, zero});
    b0.terminator = CondBranch{cond, BlockId{1u}, BlockId{2u}};
    ValueId acc = x4;
    for (u32 i = 0u; i < 150u; ++i) {
      if (i == 75u) {
        (void)addInst(mod, b1, ValueType::voidTy(), Discard{std::nullopt});
      }
      const ValueId s = addInst(mod, b1, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Sin, acc});
      acc = addInst(mod, b1, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, s, x4});
    }
    b1.terminator = Branch{BlockId{2u}};
    const ValueId phi =
        addInst(mod, b2, ValueType::f32Ty(4u), Phi{{{BlockId{1u}, acc}, {BlockId{0u}, x4}}});
    (void)addInst(mod, b2, ValueType::voidTy(), StoreOutput{OutputId{0u}, phi});
    b2.terminator = Return{};
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2)};
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {}, BlockId{2u}},
        BlockNode{BlockId{2u}},
    };
    const IrOptStats stats = optimizeSsaIr(mod);
    check(stats.heavyBranchesSplit == 0u,
          "discard_in_then_not_split: expected heavyBranchesSplit == 0");
  }
}

void runPartialPrecisionFp16UnitTests() {
  // 1) Bit-exact IEEE-754 RNE helpers matching `Oracle.lean`.
  check(floatToHalfBits(0.0f) == 0x0000u, "fp16 +0");
  check(floatToHalfBits(0x80000000u) == 0x8000u, "fp16 -0");
  check(floatToHalfBits(1.0f) == 0x3c00u && halfBitsToFloat(0x3c00u) == 1.0f, "fp16 1.0");
  check(floatToHalfBits(0.5f) == 0x3800u && halfBitsToFloat(0x3800u) == 0.5f, "fp16 0.5");
  check(floatToHalfBits(65504.0f) == 0x7bffu && isExactHalfFloat(65504.0f), "fp16 max normal");
  check(!isExactHalfFloat(1.0f / 3.0f), "fp16 1/3 is not exact");
  check(!isExactHalfFloat(std::numeric_limits<float>::infinity()), "fp16 +inf not exact");
  check(!isExactHalfFloat(std::numeric_limits<float>::quiet_NaN()), "fp16 NaN not exact");
  check(floatToHalfBits(65536.0f) == 0x7c00u, "fp16 overflow to +inf");
  // Smallest normal (2^-14) and smallest subnormal (2^-24).
  const float minSub = std::bit_cast<float>(0x33800000u);
  check(floatToHalfBits(minSub) == 0x0001u && halfBitsToFloatBits(0x0001u) == 0x33800000u &&
            isExactHalfFloat(minSub),
        "fp16 min subnormal round-trip");
  // RNE tie-to-even: 1.0 + 2^-11 (odd mantissa? 0x3f801000 -> rounds to 0x3c00 even).
  check(floatToHalfBits(0x3f801000u) == 0x3c00u, "fp16 RNE tie to even (0)");
  // 1.0 + 2^-10 + 2^-11 (0x3f803000 -> rounds up to 0x3c02 even).
  check(floatToHalfBits(0x3f803000u) == 0x3c02u, "fp16 RNE tie to even (up)");

  auto makePsBase = []() {
    IrModule mod;
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    mod.inputs.push_back(InputDecl{.id = InputId{0u},
                                   .registerIndex = 0u,
                                   .locationIndex = 0u,
                                   .semantic = InputSemantic::Texcoord,
                                   .type = ValueType::f32Ty(4u)});
    mod.inputs.push_back(InputDecl{.id = InputId{1u},
                                   .registerIndex = 1u,
                                   .locationIndex = 1u,
                                   .semantic = InputSemantic::Color,
                                   .type = ValueType::f32Ty(4u)});
    mod.inputs.push_back(InputDecl{.id = InputId{2u},
                                   .registerIndex = 2u,
                                   .locationIndex = 2u,
                                   .semantic = InputSemantic::Color,
                                   .type = ValueType::f32Ty(4u)});
    mod.outputs.push_back(OutputDecl{.id = OutputId{0u},
                                     .registerIndex = 0u,
                                     .locationIndex = 0u,
                                     .semantic = OutputSemantic::Color,
                                     .type = ValueType::f32Ty(4u)});
    mod.samplers.push_back(SamplerDecl{SamplerId{0u}, 0u, dxmt9::core::TextureType::TwoD});
    IrAbiContract abi{};
    abi.halfSampleSafeMask = 1u;
    abi.colorOutputCount = 1u;
    mod.abiContract = abi;
    return mod;
  };
  auto pushPp = [&](IrModule& mod, BasicBlock& bb, ValueType ty, InstPayload p,
                    PrecisionHint ph = PrecisionHint::Partial) {
    const u32 id = static_cast<u32>(mod.instructions.size());
    IrInstruction inst{};
    inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
    inst.type = ty;
    inst.precision = ph;
    inst.payload = std::move(p);
    mod.instructions.push_back(std::move(inst));
    bb.instIndices.push_back(id);
    return ValueId{id};
  };

  // 2) Profitable `_pp` cluster with half-safe sample + exact constants + both-f16 cmp.
  {
    IrModule mod = makePsBase();
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    const ValueId uv = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{0u}},
                              PrecisionHint::Full);
    const ValueId c0 = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                              PrecisionHint::Full);
    const ValueId cHalf = pushPp(mod, b0, ValueType::f32Ty(4u),
                                 ConstFloat4{{0.5f, 0.5f, 0.5f, 0.5f}}, PrecisionHint::Full);
    const ValueId tex = pushPp(mod, b0, ValueType::f32Ty(4u),
                               SampleTex{SamplerId{0u}, SampleKind::Plain, uv});
    const ValueId a1 = pushPp(mod, b0, ValueType::f32Ty(4u),
                              BinaryOp{BinaryKind::Mul, tex, cHalf});
    const ValueId a2 = pushPp(mod, b0, ValueType::f32Ty(4u),
                              BinaryOp{BinaryKind::Add, a1, tex});
    const ValueId a3 = pushPp(mod, b0, ValueType::f32Ty(4u),
                              UnaryOp{UnaryKind::Saturate, a2});
    const ValueId cmp = pushPp(mod, b0, ValueType::boolTy(4u),
                               BinaryOp{BinaryKind::Gt, a3, a1}, PrecisionHint::Full);
    const ValueId sel = pushPp(mod, b0, ValueType::f32Ty(4u),
                               TernaryOp{TernaryKind::Select, cmp, a3, a2});
    (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, sel}, PrecisionHint::Full);
    (void)c0;
    mod.blocks = {std::move(b0)};
    mod.structuredBody = {BlockNode{BlockId{0u}}};
    check(verifyIr(mod).has_value(), "pp preIr verify failed");

    IrModule strictIr = mod;
    PpTranslationTrace strictTrace;
    const auto strictRes = narrowPartialPrecisionFp16(strictIr, true, /*fastMath=*/false,
                                                      &strictTrace);
    check(!strictRes.changed && strictRes.narrowedInsts == 0u,
          "strict mode must not narrow FP16");
    check(strictTrace.ppTraceV1Text.find("MODE strict\n") != std::string::npos,
          "strict trace header mismatch");

    PpTranslationTrace ppTrace;
    const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true, &ppTrace);
    check(res.changed && res.narrowedInsts >= 5u,
          "profitable _pp cluster should narrow (got " + std::to_string(res.narrowedInsts) + ")");
    check(verifyIr(mod).has_value(), "pp postIr verify failed");
    check(mod.instructions[uv.id].type.scalar == ScalarType::Float32,
          "texture UV must stay Float32");
    check(mod.instructions[tex.id].type.scalar == ScalarType::Float16,
          "half-safe _pp SampleTex should narrow");
    check(mod.instructions[cHalf.id].type.scalar == ScalarType::Float16,
          "exact FP16 const used only by narrowed ops should narrow");
    check(mod.instructions[a1.id].type.scalar == ScalarType::Float16 &&
              mod.instructions[a2.id].type.scalar == ScalarType::Float16 &&
              mod.instructions[a3.id].type.scalar == ScalarType::Float16 &&
              mod.instructions[sel.id].type.scalar == ScalarType::Float16,
          "cluster ALU ops should narrow to Float16");
    check(ppTrace.ppTraceV1Text.find("PP_TRACE_V1\n") == 0u &&
              ppTrace.ppTraceV1Text.find("END_PP_WITNESS\n") != std::string::npos,
          "pp trace framing mismatch");
  }

  // 3) Hazard-tainted oDepth chain and 1-hop SFU operands stay Float32.
  {
    IrModule mod = makePsBase();
    mod.outputs.push_back(OutputDecl{.id = OutputId{1u},
                                     .registerIndex = 1u,
                                     .locationIndex = 1u,
                                     .semantic = OutputSemantic::Depth,
                                     .type = ValueType::f32Ty(1u)});
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    const ValueId x = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                             PrecisionHint::Full);
    const ValueId d1 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, x, x});
    const ValueId d2 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, d1, d1});
    const ValueId d3 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, d2, d1});
    const ValueId ds = pushPp(mod, b0, ValueType::f32Ty(1u), ExtractLane{d3, 0u});
    (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{1u}, ds}, PrecisionHint::Full);
    (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, d3}, PrecisionHint::Full);
    mod.blocks = {std::move(b0)};
    const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true);
    check(!res.changed && res.narrowedInsts == 0u, "oDepth hazard chain must stay Float32");
  }

  // 4) Unprofitable 1-op island stays Float32.
  {
    IrModule mod = makePsBase();
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    const ValueId x = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                             PrecisionHint::Full);
    const ValueId y = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{2u}},
                             PrecisionHint::Full);
    const ValueId solo = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, x, y});
    (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, solo}, PrecisionHint::Full);
    mod.blocks = {std::move(b0)};
    const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true);
    check(!res.changed && res.narrowedInsts == 0u, "1-op _pp island must stay Float32");
  }

  // 5) Phi loop back-edge + halfColorOutputMask CastF32ToF16 consumer + mixed cmp.
  {
    IrModule mod = makePsBase();
    mod.abiContract->halfColorOutputMask = 1u;
    mod.outputs[0].type = ValueType::f16Ty(4u);
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "loop", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "exit", {}, Return{}};
    const ValueId init = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                                PrecisionHint::Full);
    const ValueId cndVal = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{2u}},
                                  PrecisionHint::Full);
    const ValueId cndX = pushPp(mod, b0, ValueType::f32Ty(1u), ExtractLane{cndVal, 0u},
                                PrecisionHint::Full);
    const ValueId zero = pushPp(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.0f},
                                PrecisionHint::Full);
    const ValueId brCond = pushPp(mod, b0, ValueType::boolTy(1u),
                                  BinaryOp{BinaryKind::Gt, cndX, zero}, PrecisionHint::Full);
    b0.terminator = CondBranch{brCond, BlockId{1u}, BlockId{2u}};
    const ValueId step1 = pushPp(mod, b1, ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Add, init, init});
    const ValueId step2 = pushPp(mod, b1, ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Mul, step1, init});
    const ValueId step3 = pushPp(mod, b1, ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Saturate, step2});
    // Mixed comparison: narrowed step3 vs full-precision init -> must widen step3.
    const ValueId mCmp = pushPp(mod, b1, ValueType::boolTy(4u),
                                BinaryOp{BinaryKind::Lt, step3, init}, PrecisionHint::Full);
    const ValueId step4 = pushPp(mod, b1, ValueType::f32Ty(4u),
                                 TernaryOp{TernaryKind::Select, mCmp, step3, step1});
    b1.terminator = Branch{BlockId{2u}};
    const ValueId phi = pushPp(mod, b2, ValueType::f32Ty(4u),
                               Phi{{{BlockId{0u}, init}, {BlockId{1u}, step4}}});
    const ValueId outCast = pushPp(mod, b2, ValueType::f16Ty(4u),
                                   UnaryOp{UnaryKind::CastF32ToF16, phi}, PrecisionHint::Full);
    (void)pushPp(mod, b2, ValueType::voidTy(), StoreOutput{OutputId{0u}, outCast},
                 PrecisionHint::Full);
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2)};
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        IfNode{BlockId{0u}, brCond, {BlockNode{BlockId{1u}}}, {}, BlockId{2u}},
        BlockNode{BlockId{2u}},
    };
    check(verifyIr(mod).has_value(), "pp branch/cast preIr verify failed");
    PpTranslationTrace tr;
    const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true, &tr);
    check(verifyIr(mod).has_value(), "pp branch/cast postIr verify failed");
    check(res.changed && res.narrowedInsts >= 4u,
          "expected _pp cluster with Phi & CastF32ToF16 consumer to narrow");
  }

  // 6) Regression: splitHeavyCondBlocks joinBb must be in structuredBody so casts of
  // joinBb Phis are emitted before uses in then1Bb and pass runtime MSL emission.
  {
    IrModule mod = makePsBase();
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "then", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "merge", {}, Return{}};
    const ValueId x4 = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                              PrecisionHint::Full);
    const ValueId c4 = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{2u}},
                              PrecisionHint::Full);
    const ValueId cx = pushPp(mod, b0, ValueType::f32Ty(1u), ExtractLane{c4, 0u},
                              PrecisionHint::Full);
    const ValueId zero = pushPp(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.0f},
                                PrecisionHint::Full);
    const ValueId cond = pushPp(mod, b0, ValueType::boolTy(1u),
                                BinaryOp{BinaryKind::Gt, cx, zero}, PrecisionHint::Full);
    b0.terminator = CondBranch{cond, BlockId{1u}, BlockId{2u}};

    ValueId acc = x4;
    for (u32 i = 0u; i < 150u; ++i) {
      const ValueId s =
          pushPp(mod, b1, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Sin, acc}, PrecisionHint::Full);
      acc = pushPp(mod, b1, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, s, x4},
                   PrecisionHint::Full);
    }
    b1.terminator = Branch{BlockId{2u}};
    const ValueId phi = pushPp(mod, b2, ValueType::f32Ty(4u),
                               Phi{{{BlockId{1u}, acc}, {BlockId{0u}, x4}}}, PrecisionHint::Full);
    (void)pushPp(mod, b2, ValueType::voidTy(), StoreOutput{OutputId{0u}, phi},
                 PrecisionHint::Full);
    b2.terminator = Return{};
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2)};
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {}, BlockId{2u}},
        BlockNode{BlockId{2u}},
    };

    const IrOptStats optStats = optimizeSsaIr(mod);
    check(optStats.heavyBranchesSplit > 0u,
          "pp split joinBb regression: expected heavyBranchesSplit > 0");
    bool foundJoinBlockNode = false;
    u32 joinBbId = 3u;
    for (const auto& node : mod.structuredBody) {
      if (const auto* bn = std::get_if<BlockNode>(&node)) {
        if (bn->block.id == joinBbId) foundJoinBlockNode = true;
      }
    }
    check(foundJoinBlockNode,
          "pp split joinBb regression: BlockNode{joinBb} missing from structuredBody");

    // Pick a Phi defined in joinBb (block 3) and append a profitable _pp cluster in then1Bb
    // (block 4) consuming it so narrowPartialPrecisionFp16 places CastF32ToF16 in joinBb.
    ValueId joinPhi{};
    for (u32 id : mod.blocks[joinBbId].instIndices) {
      if (!mod.instructions[id].dead &&
          std::holds_alternative<Phi>(mod.instructions[id].payload)) {
        joinPhi = ValueId{id};
        break;
      }
    }
    check(joinPhi.valid(), "pp split joinBb regression: expected a Phi in joinBb");
    const u32 then1BbId = 4u;
    const ValueId pp1 = pushPp(mod, mod.blocks[then1BbId], ValueType::f32Ty(4u),
                               BinaryOp{BinaryKind::Add, joinPhi, joinPhi});
    const ValueId pp2 = pushPp(mod, mod.blocks[then1BbId], ValueType::f32Ty(4u),
                               BinaryOp{BinaryKind::Mul, pp1, joinPhi});
    const ValueId pp3 = pushPp(mod, mod.blocks[then1BbId], ValueType::f32Ty(4u),
                               UnaryOp{UnaryKind::Saturate, pp2});
    for (u32 id : mod.blocks[2u].instIndices) {
      if (auto* mPhi = std::get_if<Phi>(&mod.instructions[id].payload)) {
        for (auto& [pred, val] : mPhi->incoming) {
          if (pred.id == then1BbId) val = pp3;
        }
      }
    }
    check(verifyIr(mod).has_value(), "pp split joinBb regression: pre-narrow verifyIr failed");

    PpTranslationTrace ppTrace{};
    const auto ppRes = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true, &ppTrace);
    check(ppRes.changed && ppRes.insertedCasts > 0u,
          "pp split joinBb regression: expected _pp narrowing with inserted boundary cast");
    check(verifyIr(mod).has_value(), "pp split joinBb regression: post-narrow verifyIr failed");

    u32 joinCastId = UINT32_MAX;
    for (u32 id : mod.blocks[joinBbId].instIndices) {
      const auto& inst = mod.instructions[id];
      if (!inst.dead) {
        if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
          if (u->op == UnaryKind::CastF32ToF16 && u->src == joinPhi) {
            joinCastId = id;
            break;
          }
        }
      }
    }
    check(joinCastId != UINT32_MAX,
          "pp split joinBb regression: expected CastF32ToF16 of joinPhi inside joinBb");

    const auto mslRes = tryEmitRuntimeMsl(mod);
    check(mslRes.has_value(),
          "pp split joinBb regression: tryEmitRuntimeMsl failed: " +
              (mslRes ? "" : mslRes.error()));
    const std::string castDecl = "half4 v" + std::to_string(joinCastId) + " = half4(";
    const std::string castUse = "v" + std::to_string(joinCastId);
    const size_t declPos = mslRes->find(castDecl);
    const size_t usePos = mslRes->find(castUse, declPos == std::string::npos ? 0u : declPos + 1u);
    check(declPos != std::string::npos && usePos != std::string::npos && declPos < usePos,
          "pp split joinBb regression: cast in joinBb not declared before use in then1Bb");
  }

  // 7) Regression: transitive backward SFU closure blocks multi-hop ExtractLane -> Exp2
  // chains, and forward unbounded-magnitude closure blocks Rcp consumers until Saturate.
  {
    {
      IrModule mod = makePsBase();
      BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
      const ValueId x = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                               PrecisionHint::Full);
      const ValueId m1 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, x, x});
      const ValueId m2 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, m1, x});
      const ValueId m3 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, m2, m1});
      const ValueId s = pushPp(mod, b0, ValueType::f32Ty(1u), ExtractLane{m3, 0u},
                               PrecisionHint::Full);
      const ValueId e = pushPp(mod, b0, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Exp2, s},
                               PrecisionHint::Full);
      const ValueId e4 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                Swizzle{e, {0u, 0u, 0u, 0u}, 4u}, PrecisionHint::Full);
      (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, e4},
                   PrecisionHint::Full);
      mod.blocks = {std::move(b0)};
      mod.structuredBody = {BlockNode{BlockId{0u}}};
      const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true);
      check(!res.changed && res.narrowedInsts == 0u,
            "multi-hop ExtractLane -> Exp2 hazard chain must stay Float32");
    }
    {
      IrModule mod = makePsBase();
      BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
      const ValueId x = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                               PrecisionHint::Full);
      const ValueId sx = pushPp(mod, b0, ValueType::f32Ty(1u), ExtractLane{x, 0u},
                                PrecisionHint::Full);
      const ValueId r = pushPp(mod, b0, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, sx},
                               PrecisionHint::Full);
      const ValueId r4 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                Swizzle{r, {0u, 0u, 0u, 0u}, 4u}, PrecisionHint::Full);
      const ValueId k100 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                  ConstFloat4{{100.0f, 100.0f, 100.0f, 100.0f}},
                                  PrecisionHint::Full);
      const ValueId u1 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, r4, k100});
      const ValueId u2 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, u1, x});
      (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, u2},
                   PrecisionHint::Full);
      mod.blocks = {std::move(b0)};
      mod.structuredBody = {BlockNode{BlockId{0u}}};
      const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true);
      check(!res.changed && res.narrowedInsts == 0u,
            "unbounded Rcp consumer chain must stay Float32");
    }
    {
      IrModule mod = makePsBase();
      BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
      const ValueId x = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                               PrecisionHint::Full);
      const ValueId sx = pushPp(mod, b0, ValueType::f32Ty(1u), ExtractLane{x, 0u},
                                PrecisionHint::Full);
      const ValueId r = pushPp(mod, b0, ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, sx},
                               PrecisionHint::Full);
      const ValueId r4 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                Swizzle{r, {0u, 0u, 0u, 0u}, 4u}, PrecisionHint::Full);
      const ValueId k100 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                  ConstFloat4{{100.0f, 100.0f, 100.0f, 100.0f}},
                                  PrecisionHint::Full);
      const ValueId u1 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, r4, k100});
      const ValueId sat = pushPp(mod, b0, ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Saturate, u1});
      const ValueId d1 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, sat, sat});
      const ValueId d2 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, d1, sat});
      const ValueId d3 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                UnaryOp{UnaryKind::Saturate, d2});
      (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, d3},
                   PrecisionHint::Full);
      mod.blocks = {std::move(b0)};
      mod.structuredBody = {BlockNode{BlockId{0u}}};
      const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true);
      check(res.changed && res.narrowedInsts >= 3u,
            "post-Saturate _pp cluster should still narrow");
      check(mod.instructions[r.id].type.scalar == ScalarType::Float32 &&
                mod.instructions[u1.id].type.scalar == ScalarType::Float32,
            "Rcp and pre-Saturate ops must stay Float32");
      check(mod.instructions[sat.id].type.scalar == ScalarType::Float16 &&
                mod.instructions[d1.id].type.scalar == ScalarType::Float16 &&
                mod.instructions[d2.id].type.scalar == ScalarType::Float16 &&
                mod.instructions[d3.id].type.scalar == ScalarType::Float16,
            "Saturate barrier and downstream cluster should narrow to Float16");
    }
  }

  // 8) Regression: shared exact-f16 constants clone as zero-cost `Float16`
  // literals instead of charging `CastF32ToF16`, while shared inexact constants
  // still charge an incoming boundary cast during profitability pruning.
  {
    // 8a: 2-op _pp cluster reads 1 FP32 input + 1 exact-f16 const ALSO read by a
    // Full-precision op -> clones 0.5h as Float16 literal (0 cast penalty on cHalf),
    // so compAlu=2 == compCasts=2 -> narrows with insertedCasts == 2 and cHalf stays Float32.
    {
      IrModule mod = makePsBase();
      BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
      const ValueId x = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                               PrecisionHint::Full);
      const ValueId cHalf = pushPp(mod, b0, ValueType::f32Ty(4u),
                                   ConstFloat4{{0.5f, 0.5f, 0.5f, 0.5f}}, PrecisionHint::Full);
      const ValueId p1 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Add, x, cHalf});
      const ValueId p2 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Mul, p1, cHalf});
      const ValueId wide = pushPp(mod, b0, ValueType::f32Ty(4u),
                                  BinaryOp{BinaryKind::Add, p2, cHalf}, PrecisionHint::Full);
      (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, wide},
                   PrecisionHint::Full);
      mod.blocks = {std::move(b0)};
      mod.structuredBody = {BlockNode{BlockId{0u}}};
      check(verifyIr(mod).has_value(), "shared-const 8a preIr verify failed");
      const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true);
      check(res.changed && res.insertedCasts == 2u &&
                mod.instructions[cHalf.id].type.scalar == ScalarType::Float32 &&
                mod.instructions[p1.id].type.scalar == ScalarType::Float16 &&
                mod.instructions[p2.id].type.scalar == ScalarType::Float16,
            "shared exact-f16 const 8a should clone literal without runtime CastF32ToF16(cHalf)");
      bool sawHalfClone = false;
      for (const auto& inst : mod.instructions) {
        if (inst.dead) continue;
        if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
          check(!(u->op == UnaryKind::CastF32ToF16 && u->src == cHalf),
                "shared exact-f16 const 8a must not emit CastF32ToF16(cHalf)");
        }
        if (inst.type == ValueType::f16Ty(4u) &&
            std::holds_alternative<ConstFloat4>(inst.payload)) {
          sawHalfClone = true;
        }
      }
      check(sawHalfClone && verifyIr(mod).has_value(),
            "shared exact-f16 const 8a expected Float16 ConstFloat4 clone and valid IR");
    }
    // 8b: Same 2-op _pp cluster with NO wide use of cHalf -> compAlu=2 == compCasts=2
    // -> cluster and cHalf narrow together in place with <= 2 boundary casts.
    {
      IrModule mod = makePsBase();
      BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
      const ValueId x = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                               PrecisionHint::Full);
      const ValueId cHalf = pushPp(mod, b0, ValueType::f32Ty(4u),
                                   ConstFloat4{{0.5f, 0.5f, 0.5f, 0.5f}}, PrecisionHint::Full);
      const ValueId p1 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Add, x, cHalf});
      const ValueId p2 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Mul, p1, cHalf});
      (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, p2},
                   PrecisionHint::Full);
      mod.blocks = {std::move(b0)};
      mod.structuredBody = {BlockNode{BlockId{0u}}};
      check(verifyIr(mod).has_value(), "exclusive-const 8b preIr verify failed");
      const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true);
      check(res.changed && res.insertedCasts <= 2u &&
                mod.instructions[cHalf.id].type.scalar == ScalarType::Float16,
            "exclusive exact-f16 const cluster (compAlu=2 == compCasts=2) should narrow");
    }
    // 8c: Same 2-op _pp cluster with a shared INEXACT constant (1/3) -> compAlu=2 <
    // compCasts=3 -> cluster must stay Float32 with 0 casts.
    {
      IrModule mod = makePsBase();
      BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
      const ValueId x = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                               PrecisionHint::Full);
      const ValueId cInexact =
          pushPp(mod, b0, ValueType::f32Ty(4u),
                 ConstFloat4{{1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f}},
                 PrecisionHint::Full);
      const ValueId p1 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Add, x, cInexact});
      const ValueId p2 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Mul, p1, cInexact});
      const ValueId wide = pushPp(mod, b0, ValueType::f32Ty(4u),
                                  BinaryOp{BinaryKind::Add, p2, cInexact}, PrecisionHint::Full);
      (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, wide},
                   PrecisionHint::Full);
      mod.blocks = {std::move(b0)};
      mod.structuredBody = {BlockNode{BlockId{0u}}};
      check(verifyIr(mod).has_value(), "shared-inexact-const 8c preIr verify failed");
      const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true);
      check(!res.changed && res.narrowedInsts == 0u && res.insertedCasts == 0u,
            "shared inexact const cluster (compAlu=2 < compCasts=3) must not narrow");
    }
  }

  // 9) Regression: redundant pre-existing `CastF32ToF16` on a narrowed `_pp` output
  // (`halfColorOutputMask`) must be elided instead of emitting `half -> float -> half`.
  {
    IrModule mod = makePsBase();
    mod.abiContract->halfColorOutputMask = 1u;
    mod.outputs[0].type = ValueType::f16Ty(4u);
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    const ValueId x = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                             PrecisionHint::Full);
    const ValueId p1 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, x, x});
    const ValueId p2 = pushPp(mod, b0, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, p1, x});
    const ValueId outCast = pushPp(mod, b0, ValueType::f16Ty(4u),
                                   UnaryOp{UnaryKind::CastF32ToF16, p2}, PrecisionHint::Full);
    const ValueId st = pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, outCast},
                              PrecisionHint::Full);
    mod.blocks = {std::move(b0)};
    mod.structuredBody = {BlockNode{BlockId{0u}}};
    check(verifyIr(mod).has_value(), "hint1 elide preIr verify failed");
    PpTranslationTrace ppTrace{};
    const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true, &ppTrace);
    check(res.changed && mod.instructions[p2.id].type.scalar == ScalarType::Float16,
          "hint1 elide: expected _pp tail to narrow");
    check(mod.instructions[outCast.id].dead,
          "hint1 elide: redundant CastF32ToF16 should be marked dead");
    check(std::get<StoreOutput>(mod.instructions[st.id].payload).value == p2,
          "hint1 elide: StoreOutput should read narrowed p2 directly");
    for (const auto& inst : mod.instructions) {
      if (inst.dead) continue;
      if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
        check(!(u->op == UnaryKind::CastF16ToF32 && u->src == p2),
              "hint1 elide: unexpected CastF16ToF32 round-trip on narrowed p2");
      }
    }
    check(verifyIr(mod).has_value(), "hint1 elide postIr verify failed");
    check(tryEmitRuntimeMslWithTrace(mod, /*fastMath=*/true).has_value(),
          "hint1 elide: tryEmitRuntimeMslWithTrace failed");
  }

  // 10) Regression: lane-aware backward hazard closure isolates `.a` discard
  // tests from `.rgb` `_pp` clusters across `WriteMaskMerge` and `ConstructVec`.
  {
    {
      IrModule mod = makePsBase();
      BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
      const ValueId rgbIn = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                                   PrecisionHint::Full);
      const ValueId aIn = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{2u}},
                                 PrecisionHint::Full);
      const ValueId p1 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Add, rgbIn, rgbIn});
      const ValueId p2 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Mul, p1, rgbIn});
      const ValueId p3 = pushPp(mod, b0, ValueType::f32Ty(4u),
                                UnaryOp{UnaryKind::Saturate, p2});
      const ValueId aOp = pushPp(mod, b0, ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Add, aIn, aIn});
      const ValueId merged = pushPp(mod, b0, ValueType::f32Ty(4u),
                                    WriteMaskMerge{p3, aOp, 0x8u}, PrecisionHint::Full);
      const ValueId alpha = pushPp(mod, b0, ValueType::f32Ty(1u), ExtractLane{merged, 3u},
                                   PrecisionHint::Full);
      const ValueId ref = pushPp(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.5f},
                                 PrecisionHint::Full);
      const ValueId dCond = pushPp(mod, b0, ValueType::boolTy(1u),
                                   BinaryOp{BinaryKind::Lt, alpha, ref}, PrecisionHint::Full);
      (void)pushPp(mod, b0, ValueType::voidTy(), Discard{dCond}, PrecisionHint::Full);
      (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, merged},
                   PrecisionHint::Full);
      mod.blocks = {std::move(b0)};
      mod.structuredBody = {BlockNode{BlockId{0u}}};
      check(verifyIr(mod).has_value(), "hint2 WriteMaskMerge preIr verify failed");
      const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true);
      check(res.changed && mod.instructions[p1.id].type.scalar == ScalarType::Float16 &&
                mod.instructions[p2.id].type.scalar == ScalarType::Float16 &&
                mod.instructions[p3.id].type.scalar == ScalarType::Float16,
            "hint2 WriteMaskMerge: expected .rgb _pp cluster to narrow");
      check(mod.instructions[aOp.id].type.scalar == ScalarType::Float32,
            "hint2 WriteMaskMerge: .a producer feeding discard must stay Float32");
      check(verifyIr(mod).has_value(), "hint2 WriteMaskMerge postIr verify failed");
    }
    {
      IrModule mod = makePsBase();
      BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
      const ValueId c0 = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}},
                                PrecisionHint::Full);
      const ValueId c1 = pushPp(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{2u}},
                                PrecisionHint::Full);
      const ValueId sx = pushPp(mod, b0, ValueType::f32Ty(1u), ExtractLane{c0, 0u});
      const ValueId r1 = pushPp(mod, b0, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, sx, sx});
      const ValueId r2 = pushPp(mod, b0, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, r1, sx});
      const ValueId r3 = pushPp(mod, b0, ValueType::f32Ty(1u),
                                UnaryOp{UnaryKind::Saturate, r2});
      const ValueId sa = pushPp(mod, b0, ValueType::f32Ty(1u), ExtractLane{c1, 3u});
      const ValueId a1 = pushPp(mod, b0, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, sa, sa});
      const ValueId a2 = pushPp(mod, b0, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, a1, sa});
      const ValueId vec = pushPp(mod, b0, ValueType::f32Ty(4u),
                                 ConstructVec{{r3, r3, r3, a2}, 4u}, PrecisionHint::Full);
      const ValueId alpha = pushPp(mod, b0, ValueType::f32Ty(1u), ExtractLane{vec, 3u},
                                   PrecisionHint::Full);
      const ValueId ref = pushPp(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.5f},
                                 PrecisionHint::Full);
      const ValueId dCond = pushPp(mod, b0, ValueType::boolTy(1u),
                                   BinaryOp{BinaryKind::Lt, alpha, ref}, PrecisionHint::Full);
      (void)pushPp(mod, b0, ValueType::voidTy(), Discard{dCond}, PrecisionHint::Full);
      (void)pushPp(mod, b0, ValueType::voidTy(), StoreOutput{OutputId{0u}, vec},
                   PrecisionHint::Full);
      mod.blocks = {std::move(b0)};
      mod.structuredBody = {BlockNode{BlockId{0u}}};
      check(verifyIr(mod).has_value(), "hint2 ConstructVec preIr verify failed");
      const auto res = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true);
      check(res.changed && mod.instructions[r1.id].type.scalar == ScalarType::Float16 &&
                mod.instructions[r2.id].type.scalar == ScalarType::Float16 &&
                mod.instructions[r3.id].type.scalar == ScalarType::Float16,
            "hint2 ConstructVec: expected .rgb scalar _pp cluster to narrow");
      check(mod.instructions[a1.id].type.scalar == ScalarType::Float32 &&
                mod.instructions[a2.id].type.scalar == ScalarType::Float32,
            "hint2 ConstructVec: .a producer feeding discard must stay Float32");
      check(verifyIr(mod).has_value(), "hint2 ConstructVec postIr verify failed");
    }
  }
}

void runPpNarrowPolicyKernelTests() {
  using namespace generated;
  for (std::uint32_t op = 0u; op <= 21u; ++op) {
    check(!(ppIsFp16SafeUnaryOrd(op) && ppIsPrecisionHazardUnaryOrd(op)),
          "pp unary safe and hazard sets must be disjoint");
    check(!(ppIsFp16SafeUnaryOrd(op) && ppIsUnboundedUnaryOrd(op)),
          "pp unary safe and unbounded sets must be disjoint");
  }
  for (std::uint32_t op = 0u; op <= 22u; ++op) {
    check(!(ppIsFp16SafeBinaryOrd(op) && ppIsPrecisionHazardBinaryOrd(op)),
          "pp binary safe and hazard sets must be disjoint");
    check(!(ppIsFp16SafeBinaryOrd(op) && ppIsUnboundedBinaryOrd(op)),
          "pp binary safe and unbounded sets must be disjoint");
  }
  // Lane-aware backprop masks.
  check(ppExtractLaneBackpropMask(0x5u, 3u) == 0x8u, "pp extract lane backprop");
  check(ppExtractLaneBackpropMask(0x0u, 3u) == 0x0u, "pp extract lane empty");
  check(ppWriteMaskMergeBackpropBase(0xfu, 0x8u) == 0x7u &&
            ppWriteMaskMergeBackpropVal(0xfu, 0x8u) == 0x8u,
        "pp WriteMaskMerge lane partition");
  check(ppSwizzleBackpropMask(0x7u, 2u, 1u, 0u, 3u, 4u) == 0x7u,
        "pp Swizzle .rgb->.bgr backprop");
  check(ppSwizzleBackpropMask(0x8u, 3u, 3u, 3u, 3u, 4u) == 0x8u,
        "pp Swizzle .a backprop");
  check(ppSwizzleBackpropMask(0x0u, 0u, 1u, 2u, 3u, 4u) == 0x0u,
        "pp Swizzle empty backprop");
  check(ppUnaryBackpropMask(static_cast<std::uint32_t>(UnaryKind::Saturate), 0x7u) == 0x7u,
        "pp Unary saturate preserves lane mask");
  check(ppUnaryBackpropMask(static_cast<std::uint32_t>(UnaryKind::Rcp), 0x1u) == 0xfu,
        "pp Unary rcp widens lane mask");
  check(ppBinaryBackpropMask(static_cast<std::uint32_t>(BinaryKind::Dp2), 0x1u) == 0x3u,
        "pp Binary dp2 mask");
  check(ppBinaryBackpropMask(static_cast<std::uint32_t>(BinaryKind::Dp3), 0x1u) == 0x7u,
        "pp Binary dp3 mask");
  const auto selMasks =
      ppTernaryBackpropMasks(static_cast<std::uint32_t>(TernaryKind::Select), 0x5u);
  check(selMasks.aMask == 0xfu && selMasks.bMask == 0x5u && selMasks.cMask == 0x5u,
        "pp Ternary select masks");
  const auto dp2aMasks =
      ppTernaryBackpropMasks(static_cast<std::uint32_t>(TernaryKind::Dp2Add), 0x1u);
  check(dp2aMasks.aMask == 0x3u && dp2aMasks.bMask == 0x3u && dp2aMasks.cMask == 0x1u,
        "pp Ternary dp2Add masks");

  // Half-sample, pre-cast elision, and all 4 PpBoundaryAction outcomes.
  check(ppSampleHalfEligible(true, false, true, true, true),
        "pp fused tile sample eligible");
  check(!ppSampleHalfEligible(false, true, true, false, false),
        "pp depth sample rejected");
  check(!ppSampleHalfEligible(false, true, false, true, false),
        "pp shadow sample rejected");
  check(!ppSampleHalfEligible(false, true, false, false, true),
        "pp fetch4 2D sample rejected");
  check(ppSampleHalfEligible(false, true, false, false, false),
        "pp safe half sample accepted");
  check(ppCanElidePreCastF32ToF16(true, true) && !ppCanElidePreCastF32ToF16(true, false) &&
            !ppCanElidePreCastF32ToF16(false, true),
        "pp pre-cast elision gate");

  check(ppResolveBoundaryAction(false, false, false) == PpBoundaryAction::Keep &&
            !ppBoundaryActionInsertsCast(PpBoundaryAction::Keep),
        "pp boundary Keep f32");
  check(ppResolveBoundaryAction(true, true, true) == PpBoundaryAction::Keep,
        "pp boundary Keep f16");
  check(ppResolveBoundaryAction(false, true, true) == PpBoundaryAction::CloneExactF16Literal &&
            !ppBoundaryActionInsertsCast(PpBoundaryAction::CloneExactF16Literal),
        "pp boundary CloneExactF16Literal");
  check(ppResolveBoundaryAction(false, true, false) == PpBoundaryAction::InsertCastF32ToF16 &&
            ppBoundaryActionInsertsCast(PpBoundaryAction::InsertCastF32ToF16),
        "pp boundary InsertCastF32ToF16");
  check(ppResolveBoundaryAction(true, false, true) == PpBoundaryAction::InsertCastF16ToF32 &&
            ppBoundaryActionInsertsCast(PpBoundaryAction::InsertCastF16ToF32),
        "pp boundary InsertCastF16ToF32");
}

}  // namespace

int main() {
  try {
    runDifferentialVmPropertyTests();
    runFunctionConstantDedupTests();
    runEndToEndTranslationOptTests();
    runWave2MovaAndVsOutDceTests();
    runPhase3ScalarIrAndDceTests();
    runSignMinMaxAbsNormalizationTests();
    runRcpSqrtAndLowerBoundTests();
    runSelfDotAndTier2RsqTests();
    runSincosCmpSwizzleAndIntFoldTests();
    runRandomSsaIrOptDifferentialFuzzTests();
    runAudit7BreakNodeAndCmpReallocInvariants();
    runOptionAOptimizationTests();
    runLeanExtractedKernelTests();
    runExactPow2DivAndPostAbiDeadBranchTests();
    runSplitHeavyCondBlocksTests();
    runPartialPrecisionFp16UnitTests();
    runPpNarrowPolicyKernelTests();
    std::cout << "shader_ir_opt_prop_spec: ALL PASSED\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "shader_ir_opt_prop_spec FAILED: " << ex.what() << "\n";
    return 1;
  }
}
