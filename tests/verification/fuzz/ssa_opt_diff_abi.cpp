// SPDX-License-Identifier: LGPL-2.1-or-later
#include "ssa_opt_diff_abi.h"

#include "shader/ir/dxmt9_shader_ssa_ir.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <utility>
#include <variant>
#include <vector>

namespace {

using namespace dxmt9::ir;

struct SplitMix64 {
  u64 state = 1ull;
  explicit SplitMix64(u64 seed) : state(seed ? seed : 0x9e3779b97f4a7c15ull) {}
  u64 next() noexcept {
    u64 z = (state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
  }
  u32 nextU32(u32 bound) noexcept { return bound ? static_cast<u32>(next() % bound) : 0u; }
  bool nextBool() noexcept { return (next() & 1ull) != 0ull; }
};

struct VmVal {
  std::array<float, 4> f{};
  std::array<i32, 4> i{};
  u32 u = 0u;
  bool b = false;
  std::array<bool, 4> bv{};
};

struct EvalInputs {
  std::array<std::array<float, 4>, 2> inputs{};
  std::array<std::array<float, 4>, 4> consts{};
};

std::array<float, 4> evalModule(const IrModule& mod, const EvalInputs& in, bool& hitStepLimit,
                                bool& sawNonFiniteDiscontinuity) {
  std::vector<VmVal> vals(mod.instructions.size());
  std::array<float, 4> colorOut{};
  hitStepLimit = false;
  sawNonFiniteDiscontinuity = false;
  if (mod.blocks.empty()) {
    return colorOut;
  }

  u32 prevBb = kInvalidId;
  u32 curBb = 0u;
  constexpr u32 kMaxBlockSteps = 256u;
  for (u32 step = 0u; step < kMaxBlockSteps; ++step) {
    if (curBb >= mod.blocks.size()) {
      hitStepLimit = true;
      return colorOut;
    }
    const auto& bb = mod.blocks[curBb];
    // Evaluate Phis simultaneously using values captured before this block's updates.
    std::vector<std::pair<u32, VmVal>> phiResults;
    for (u32 idx : bb.instIndices) {
      const auto& inst = mod.instructions[idx];
      if (inst.dead) {
        continue;
      }
      if (const auto* phi = std::get_if<Phi>(&inst.payload)) {
        VmVal out{};
        for (const auto& [pred, val] : phi->incoming) {
          if (pred.id == prevBb) {
            out = vals[val.id];
            break;
          }
        }
        phiResults.emplace_back(inst.result.id, out);
      }
    }
    for (const auto& [resId, val] : phiResults) {
      vals[resId] = val;
    }

    for (u32 idx : bb.instIndices) {
      const auto& inst = mod.instructions[idx];
      if (inst.dead || std::holds_alternative<Phi>(inst.payload)) {
        continue;
      }
      VmVal out{};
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
              out.bv = {p.value, p.value, p.value, p.value};
            } else if constexpr (std::is_same_v<T, LoadInput>) {
              const u32 r = mod.inputs[p.input.id].registerIndex % 2u;
              out.f = in.inputs[r];
            } else if constexpr (std::is_same_v<T, LoadConstFloat>) {
              const u32 c = p.index % 4u;
              out.f = in.consts[c];
            } else if constexpr (std::is_same_v<T, UnaryOp>) {
              const auto& s = vals[p.src.id];
              if (p.op == UnaryKind::FloatToInt) {
                for (u8 c = 0u; c < inst.type.lanes; ++c) {
                  if (!std::isfinite(s.f[c])) sawNonFiniteDiscontinuity = true;
                  out.i[c] = static_cast<i32>(std::round(s.f[c]));
                }
              } else if (p.op == UnaryKind::IntToFloat) {
                for (u8 c = 0u; c < inst.type.lanes; ++c) {
                  out.f[c] = static_cast<float>(s.i[c]);
                }
              } else if (p.op == UnaryKind::Not) {
                for (u8 c = 0u; c < inst.type.lanes; ++c) {
                  out.bv[c] = !s.bv[c];
                }
                out.b = out.bv[0];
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
                    case UnaryKind::Sqrt:
                      out.f[c] = std::sqrt(x);
                      break;
                    case UnaryKind::Exp2:
                      out.f[c] = std::exp2(x);
                      break;
                    case UnaryKind::Exp:
                      out.f[c] = std::exp(x);
                      break;
                    case UnaryKind::Log2:
                      out.f[c] = std::log2(std::fabs(x));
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
                      if (!std::isfinite(x)) sawNonFiniteDiscontinuity = true;
                      out.f[c] = std::isnan(x) ? 0.0f : std::clamp(x, 0.0f, 1.0f);
                      break;
                    case UnaryKind::Sgn:
                      if (!std::isfinite(x)) sawNonFiniteDiscontinuity = true;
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
              const u8 lanes = inst.type.lanes;
              switch (p.op) {
                case BinaryKind::Add:
                  for (u8 c = 0u; c < lanes; ++c) {
                    if (isI) {
                      out.i[c] =
                          static_cast<i32>(static_cast<u32>(a.i[c]) + static_cast<u32>(b.i[c]));
                    } else {
                      out.f[c] = a.f[c] + b.f[c];
                    }
                  }
                  break;
                case BinaryKind::Sub:
                  for (u8 c = 0u; c < lanes; ++c) {
                    if (isI) {
                      out.i[c] =
                          static_cast<i32>(static_cast<u32>(a.i[c]) - static_cast<u32>(b.i[c]));
                    } else {
                      out.f[c] = a.f[c] - b.f[c];
                    }
                  }
                  break;
                case BinaryKind::Mul:
                  for (u8 c = 0u; c < lanes; ++c) {
                    out.f[c] = a.f[c] * b.f[c];
                  }
                  break;
                case BinaryKind::Div:
                  for (u8 c = 0u; c < lanes; ++c) {
                    out.f[c] = a.f[c] / b.f[c];
                  }
                  break;
                case BinaryKind::Min:
                  for (u8 c = 0u; c < lanes; ++c) {
                    out.f[c] = std::fmin(a.f[c], b.f[c]);
                  }
                  break;
                case BinaryKind::Max:
                  for (u8 c = 0u; c < lanes; ++c) {
                    out.f[c] = std::fmax(a.f[c], b.f[c]);
                  }
                  break;
                case BinaryKind::Pow:
                  for (u8 c = 0u; c < lanes; ++c) {
                    out.f[c] = std::pow(std::fabs(a.f[c]), b.f[c]);
                  }
                  break;
                case BinaryKind::Slt:
                  for (u8 c = 0u; c < lanes; ++c) {
                    if (!std::isfinite(a.f[c]) || !std::isfinite(b.f[c])) {
                      sawNonFiniteDiscontinuity = true;
                    }
                    out.f[c] = (a.f[c] < b.f[c]) ? 1.0f : 0.0f;
                  }
                  break;
                case BinaryKind::Sge:
                  for (u8 c = 0u; c < lanes; ++c) {
                    if (!std::isfinite(a.f[c]) || !std::isfinite(b.f[c])) {
                      sawNonFiniteDiscontinuity = true;
                    }
                    out.f[c] = (a.f[c] >= b.f[c]) ? 1.0f : 0.0f;
                  }
                  break;
                case BinaryKind::Eq:
                  for (u8 c = 0u; c < lanes; ++c) {
                    if (!isI && (!std::isfinite(a.f[c]) || !std::isfinite(b.f[c]))) {
                      sawNonFiniteDiscontinuity = true;
                    }
                    out.bv[c] = isI ? (a.i[c] == b.i[c]) : (a.f[c] == b.f[c]);
                  }
                  out.b = out.bv[0];
                  break;
                case BinaryKind::Ne:
                  for (u8 c = 0u; c < lanes; ++c) {
                    if (!isI && (!std::isfinite(a.f[c]) || !std::isfinite(b.f[c]))) {
                      sawNonFiniteDiscontinuity = true;
                    }
                    out.bv[c] = isI ? (a.i[c] != b.i[c]) : (a.f[c] != b.f[c]);
                  }
                  out.b = out.bv[0];
                  break;
                case BinaryKind::Gt:
                  for (u8 c = 0u; c < lanes; ++c) {
                    if (!isI && (!std::isfinite(a.f[c]) || !std::isfinite(b.f[c]))) {
                      sawNonFiniteDiscontinuity = true;
                    }
                    out.bv[c] = isI ? (a.i[c] > b.i[c]) : (a.f[c] > b.f[c]);
                  }
                  out.b = out.bv[0];
                  break;
                case BinaryKind::Ge:
                  for (u8 c = 0u; c < lanes; ++c) {
                    if (!isI && (!std::isfinite(a.f[c]) || !std::isfinite(b.f[c]))) {
                      sawNonFiniteDiscontinuity = true;
                    }
                    out.bv[c] = isI ? (a.i[c] >= b.i[c]) : (a.f[c] >= b.f[c]);
                  }
                  out.b = out.bv[0];
                  break;
                case BinaryKind::Lt:
                  for (u8 c = 0u; c < lanes; ++c) {
                    if (!isI && (!std::isfinite(a.f[c]) || !std::isfinite(b.f[c]))) {
                      sawNonFiniteDiscontinuity = true;
                    }
                    out.bv[c] = isI ? (a.i[c] < b.i[c]) : (a.f[c] < b.f[c]);
                  }
                  out.b = out.bv[0];
                  break;
                case BinaryKind::Le:
                  for (u8 c = 0u; c < lanes; ++c) {
                    if (!isI && (!std::isfinite(a.f[c]) || !std::isfinite(b.f[c]))) {
                      sawNonFiniteDiscontinuity = true;
                    }
                    out.bv[c] = isI ? (a.i[c] <= b.i[c]) : (a.f[c] <= b.f[c]);
                  }
                  out.b = out.bv[0];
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
                case BinaryKind::Crs:
                  out.f[0] = a.f[1] * b.f[2] - a.f[2] * b.f[1];
                  out.f[1] = a.f[2] * b.f[0] - a.f[0] * b.f[2];
                  out.f[2] = a.f[0] * b.f[1] - a.f[1] * b.f[0];
                  break;
                case BinaryKind::And:
                  for (u8 c = 0u; c < lanes; ++c) {
                    out.bv[c] = a.bv[c] && b.bv[c];
                  }
                  out.b = out.bv[0];
                  break;
                case BinaryKind::Or:
                  for (u8 c = 0u; c < lanes; ++c) {
                    out.bv[c] = a.bv[c] || b.bv[c];
                  }
                  out.b = out.bv[0];
                  break;
                default:
                  break;
              }
            } else if constexpr (std::is_same_v<T, TernaryOp>) {
              const auto& a = vals[p.a.id];
              const auto& b = vals[p.b.id];
              const auto& c = vals[p.c.id];
              const u8 lanes = inst.type.lanes;
              switch (p.op) {
                case TernaryKind::Mad:
                  for (u8 i = 0u; i < lanes; ++i) {
                    out.f[i] = a.f[i] * b.f[i] + c.f[i];
                  }
                  break;
                case TernaryKind::Lrp:
                  for (u8 i = 0u; i < lanes; ++i) {
                    out.f[i] = c.f[i] + (b.f[i] - c.f[i]) * a.f[i];
                  }
                  break;
                case TernaryKind::Cmp:
                  for (u8 i = 0u; i < lanes; ++i) {
                    if (!std::isfinite(a.f[i])) sawNonFiniteDiscontinuity = true;
                    out.f[i] = (a.f[i] >= 0.0f) ? b.f[i] : c.f[i];
                  }
                  break;
                case TernaryKind::Cnd:
                  for (u8 i = 0u; i < lanes; ++i) {
                    if (!std::isfinite(a.f[i])) sawNonFiniteDiscontinuity = true;
                    out.f[i] = (a.f[i] > 0.5f) ? b.f[i] : c.f[i];
                  }
                  break;
                case TernaryKind::Dp2Add:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + c.f[0];
                  break;
                case TernaryKind::Select:
                  if (mod.instructions[p.a.id].type.lanes == 1u) {
                    out = a.b ? b : c;
                  } else {
                    for (u8 i = 0u; i < lanes; ++i) {
                      out.f[i] = a.bv[i] ? b.f[i] : c.f[i];
                      out.i[i] = a.bv[i] ? b.i[i] : c.i[i];
                      out.bv[i] = a.bv[i] ? b.bv[i] : c.bv[i];
                    }
                    out.b = out.bv[0];
                  }
                  break;
              }
            } else if constexpr (std::is_same_v<T, Swizzle>) {
              for (u8 i = 0u; i < p.outLanes; ++i) {
                out.f[i] = vals[p.src.id].f[p.lanes[i]];
              }
            } else if constexpr (std::is_same_v<T, ExtractLane>) {
              out.f[0] = vals[p.src.id].f[p.lane];
              out.i[0] = vals[p.src.id].i[p.lane];
            } else if constexpr (std::is_same_v<T, ConstructVec>) {
              for (u8 i = 0u; i < p.count; ++i) {
                out.f[i] = vals[p.elems[i].id].f[0];
              }
            } else if constexpr (std::is_same_v<T, WriteMaskMerge>) {
              out.f = vals[p.base.id].f;
              for (u8 i = 0u; i < 4u; ++i) {
                if ((p.mask & (1u << i)) != 0u) {
                  out.f[i] = vals[p.value.id].f[i];
                }
              }
            } else if constexpr (std::is_same_v<T, StoreOutput>) {
              colorOut = vals[p.value.id].f;
            }
          },
          inst.payload);
      if (!inst.type.isVoid()) {
        vals[inst.result.id] = out;
      }
    }

    if (std::holds_alternative<Return>(bb.terminator)) {
      return colorOut;
    }
    if (const auto* br = std::get_if<Branch>(&bb.terminator)) {
      prevBb = curBb;
      curBb = br->target.id;
    } else if (const auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
      prevBb = curBb;
      curBb = vals[cbr->cond.id].b ? cbr->thenBlock.id : cbr->elseBlock.id;
    } else {
      break;
    }
  }
  hitStepLimit = true;
  return colorOut;
}

bool floatsClose(float a, float b, bool allowFastMathZeroOrInf) noexcept {
  if (std::isnan(a) && std::isnan(b)) {
    return true;
  }
  if (std::isnan(a) || std::isnan(b)) {
    // Under D3D9 shader algebraic identities (x * 0 -> 0, min/max, cmp), non-finite NaN inputs
    // may legitimately fold to a finite result when allowFastMathZeroOrInf is true.
    return allowFastMathZeroOrInf;
  }
  if (std::isinf(a) && std::isinf(b)) {
    return std::signbit(a) == std::signbit(b) || allowFastMathZeroOrInf;
  }
  if (std::isinf(a) || std::isinf(b)) {
    return allowFastMathZeroOrInf;
  }
  const float diff = std::fabs(a - b);
  const float scale = std::max({1.0f, std::fabs(a), std::fabs(b)});
  return diff <= 1.0e-3f * scale;
}

struct ModuleBuilder {
  IrModule mod;

  ModuleBuilder() {
    mod.stage = dxmt9::d3d9bc::D3DShaderStage::Pixel;
    mod.major = 3u;
    mod.minor = 0u;
    for (u32 r = 0u; r < 2u; ++r) {
      InputDecl inDecl{};
      inDecl.id = InputId{r};
      inDecl.registerIndex = r;
      inDecl.locationIndex = r;
      inDecl.semantic = InputSemantic::Texcoord;
      inDecl.usage = 5u;
      inDecl.usageIndex = r;
      inDecl.type = ValueType::f32Ty(4u);
      mod.inputs.push_back(inDecl);
    }
    OutputDecl outDecl{};
    outDecl.id = OutputId{0u};
    outDecl.semantic = OutputSemantic::Color;
    outDecl.type = ValueType::f32Ty(4u);
    mod.outputs.push_back(outDecl);
  }

  BlockId newBlock(std::string label) {
    const u32 id = static_cast<u32>(mod.blocks.size());
    BasicBlock bb{};
    bb.id = BlockId{id};
    bb.label = std::move(label);
    mod.blocks.push_back(std::move(bb));
    return BlockId{id};
  }

  ValueId addInst(BlockId bb, ValueType ty, InstPayload payload) {
    const u32 id = static_cast<u32>(mod.instructions.size());
    IrInstruction inst{};
    inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
    inst.type = ty;
    inst.payload = std::move(payload);
    mod.instructions.push_back(std::move(inst));
    mod.blocks[bb.id].instIndices.push_back(id);
    return ValueId{id};
  }
};

float pickConstScalar(SplitMix64& rng) {
  static constexpr float kVals[] = {
      0.0f, -0.0f, 1.0f, -1.0f, 0.5f, -0.5f, 0.25f, 2.0f, -2.0f, 0.125f, 3.0f, 0.75f,
  };
  return kVals[rng.nextU32(static_cast<u32>(std::size(kVals)))];
}

void emitRandomBlockOps(ModuleBuilder& b, BlockId bb, SplitMix64& rng, u32 count,
                        std::vector<ValueId>& f4Pool, std::vector<ValueId>& f1Pool,
                        std::vector<ValueId>& i1Pool, std::vector<ValueId>& b1Pool) {
  auto pickF4 = [&]() -> ValueId { return f4Pool[rng.nextU32(static_cast<u32>(f4Pool.size()))]; };
  auto pickF1 = [&]() -> ValueId { return f1Pool[rng.nextU32(static_cast<u32>(f1Pool.size()))]; };
  auto pickI1 = [&]() -> ValueId { return i1Pool[rng.nextU32(static_cast<u32>(i1Pool.size()))]; };
  auto pickB1 = [&]() -> ValueId { return b1Pool[rng.nextU32(static_cast<u32>(b1Pool.size()))]; };

  for (u32 i = 0u; i < count; ++i) {
    const u32 kind = rng.nextU32(100u);
    if (kind < 12u) {
      // Constant float4 or float1 (also exercises constant folding & algebraic identities).
      if (rng.nextBool()) {
        std::array<float, 4> c{pickConstScalar(rng), pickConstScalar(rng), pickConstScalar(rng),
                               pickConstScalar(rng)};
        f4Pool.push_back(b.addInst(bb, ValueType::f32Ty(4u), ConstFloat4{c}));
      } else {
        f1Pool.push_back(b.addInst(bb, ValueType::f32Ty(1u), ConstFloat{pickConstScalar(rng)}));
      }
    } else if (kind < 28u) {
      // Unary float4 ops (safe domain for Rcp/Rsq/Sqrt/Log2/Exp2 via abs/clamp when needed).
      static constexpr UnaryKind kUnary[] = {
          UnaryKind::Neg,      UnaryKind::Abs,  UnaryKind::Frc,  UnaryKind::Floor, UnaryKind::Round,
          UnaryKind::Saturate, UnaryKind::Sgn,  UnaryKind::Sin,  UnaryKind::Cos,   UnaryKind::Rcp,
          UnaryKind::Rsq,      UnaryKind::Sqrt, UnaryKind::Exp2, UnaryKind::Log2,
      };
      const UnaryKind op = kUnary[rng.nextU32(static_cast<u32>(std::size(kUnary)))];
      ValueId src = pickF4();
      if (op == UnaryKind::Rcp || op == UnaryKind::Rsq || op == UnaryKind::Sqrt ||
          op == UnaryKind::Log2) {
        const ValueId absV = b.addInst(bb, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, src});
        const ValueId bias =
            b.addInst(bb, ValueType::f32Ty(4u), ConstFloat4{{1.0f, 1.0f, 1.0f, 1.0f}});
        src = b.addInst(bb, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, absV, bias});
      } else if (op == UnaryKind::Exp2) {
        src = b.addInst(bb, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, src});
      }
      f4Pool.push_back(b.addInst(bb, ValueType::f32Ty(4u), UnaryOp{op, src}));
    } else if (kind < 50u) {
      // Binary float4 ops.
      static constexpr BinaryKind kBin[] = {
          BinaryKind::Add, BinaryKind::Sub, BinaryKind::Mul, BinaryKind::Min,
          BinaryKind::Max, BinaryKind::Slt, BinaryKind::Sge,
      };
      const BinaryKind op = kBin[rng.nextU32(static_cast<u32>(std::size(kBin)))];
      const ValueId lhs = pickF4();
      const ValueId rhs = rng.nextU32(5u) == 0u ? lhs : pickF4();  // exercise x-x, min(x,x), etc.
      f4Pool.push_back(b.addInst(bb, ValueType::f32Ty(4u), BinaryOp{op, lhs, rhs}));
    } else if (kind < 64u) {
      // Ternary float4 ops (Mad, Lrp, Cmp, Cnd, Select).
      const u32 tPick = rng.nextU32(5u);
      if (tPick == 4u) {
        f4Pool.push_back(b.addInst(bb, ValueType::f32Ty(4u),
                                   TernaryOp{TernaryKind::Select, pickB1(), pickF4(), pickF4()}));
      } else {
        static constexpr TernaryKind kTern[] = {
            TernaryKind::Mad,
            TernaryKind::Lrp,
            TernaryKind::Cmp,
            TernaryKind::Cnd,
        };
        f4Pool.push_back(b.addInst(bb, ValueType::f32Ty(4u),
                                   TernaryOp{kTern[tPick], pickF4(), pickF4(), pickF4()}));
      }
    } else if (kind < 76u) {
      // Swizzle / WriteMaskMerge (key SSA-opt simplification targets).
      if (rng.nextBool()) {
        std::array<u8, 4> swz{static_cast<u8>(rng.nextU32(4u)), static_cast<u8>(rng.nextU32(4u)),
                              static_cast<u8>(rng.nextU32(4u)), static_cast<u8>(rng.nextU32(4u))};
        f4Pool.push_back(b.addInst(bb, ValueType::f32Ty(4u), Swizzle{pickF4(), swz, 4u}));
      } else {
        const u8 mask = static_cast<u8>(1u + rng.nextU32(15u));
        f4Pool.push_back(
            b.addInst(bb, ValueType::f32Ty(4u), WriteMaskMerge{pickF4(), pickF4(), mask}));
      }
    } else if (kind < 86u) {
      // Scalar dot products, Dp2Add, ExtractLane, ConstructVec.
      const u32 sPick = rng.nextU32(6u);
      if (sPick == 0u) {
        f1Pool.push_back(
            b.addInst(bb, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp2, pickF4(), pickF4()}));
      } else if (sPick == 1u) {
        f1Pool.push_back(
            b.addInst(bb, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, pickF4(), pickF4()}));
      } else if (sPick == 2u) {
        f1Pool.push_back(
            b.addInst(bb, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp4, pickF4(), pickF4()}));
      } else if (sPick == 3u) {
        f1Pool.push_back(b.addInst(bb, ValueType::f32Ty(1u),
                                   TernaryOp{TernaryKind::Dp2Add, pickF4(), pickF4(), pickF1()}));
      } else if (sPick == 4u) {
        f1Pool.push_back(b.addInst(bb, ValueType::f32Ty(1u),
                                   ExtractLane{pickF4(), static_cast<u8>(rng.nextU32(4u))}));
      } else {
        f4Pool.push_back(b.addInst(bb, ValueType::f32Ty(4u),
                                   ConstructVec{{pickF1(), pickF1(), pickF1(), pickF1()}, 4u}));
      }
    } else if (kind < 94u) {
      // Duplicate CSE expression (intentional identical op).
      const ValueId lhs = pickF4();
      const ValueId rhs = pickF4();
      const ValueId a = b.addInst(bb, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, lhs, rhs});
      const ValueId aDup = b.addInst(bb, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, rhs, lhs});
      f4Pool.push_back(b.addInst(bb, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, a, aDup}));
    } else {
      // Integer comparison / Select -> float lane (exercises int const-fold & Select).
      static constexpr BinaryKind kCmp[] = {
          BinaryKind::Lt, BinaryKind::Le, BinaryKind::Gt,
          BinaryKind::Ge, BinaryKind::Eq, BinaryKind::Ne,
      };
      const BinaryKind cmp = kCmp[rng.nextU32(static_cast<u32>(std::size(kCmp)))];
      const ValueId cond = b.addInst(bb, ValueType::boolTy(1u), BinaryOp{cmp, pickI1(), pickI1()});
      b1Pool.push_back(cond);
      const ValueId selI = b.addInst(bb, ValueType::i32Ty(1u),
                                     TernaryOp{TernaryKind::Select, cond, pickI1(), pickI1()});
      i1Pool.push_back(selI);
      f1Pool.push_back(b.addInst(bb, ValueType::f32Ty(1u), UnaryOp{UnaryKind::IntToFloat, selI}));
    }
  }
}

IrModule buildRandomModule(const Dxmt9SsaOptDiffCommand& cmd) {
  SplitMix64 rng(cmd.seed);
  ModuleBuilder b;
  const u32 opCount = std::clamp(cmd.op_count, 4u, 32u);
  const u32 topology = cmd.topology % 4u;
  const bool constBranch = (cmd.flags & 0x4u) != 0u;

  const BlockId entry = b.newBlock("entry");
  std::vector<ValueId> f4Pool;
  std::vector<ValueId> f1Pool;
  std::vector<ValueId> i1Pool;
  std::vector<ValueId> b1Pool;

  const ValueId in0 = b.addInst(entry, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  const ValueId in1 = b.addInst(entry, ValueType::f32Ty(4u), LoadInput{InputId{1u}});
  const ValueId c0 = b.addInst(entry, ValueType::f32Ty(4u), LoadConstFloat{0u, std::nullopt});
  const ValueId c1 = b.addInst(entry, ValueType::f32Ty(4u), LoadConstFloat{1u, std::nullopt});
  f4Pool.push_back(in0);
  f4Pool.push_back(in1);
  f4Pool.push_back(c0);
  f4Pool.push_back(c1);
  f1Pool.push_back(b.addInst(entry, ValueType::f32Ty(1u), ExtractLane{in0, 0u}));
  f1Pool.push_back(b.addInst(entry, ValueType::f32Ty(1u), ExtractLane{in1, 1u}));
  const ValueId i0 = b.addInst(entry, ValueType::i32Ty(1u), ConstInt{0});
  const ValueId i1 = b.addInst(entry, ValueType::i32Ty(1u), ConstInt{1});
  const ValueId i3 = b.addInst(entry, ValueType::i32Ty(1u), ConstInt{3});
  i1Pool.push_back(i0);
  i1Pool.push_back(i1);
  i1Pool.push_back(i3);
  const ValueId dynCond =
      b.addInst(entry, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, f1Pool[0], f1Pool[1]});
  b1Pool.push_back(dynCond);
  b1Pool.push_back(b.addInst(entry, ValueType::boolTy(1u), ConstBool{rng.nextBool()}));

  if (topology == 0u) {
    emitRandomBlockOps(b, entry, rng, opCount, f4Pool, f1Pool, i1Pool, b1Pool);
    (void)b.addInst(entry, ValueType::voidTy(), StoreOutput{OutputId{0u}, f4Pool.back()});
    b.mod.blocks[entry.id].terminator = Return{};
    b.mod.structuredBody.push_back(BlockNode{entry});
    return std::move(b.mod);
  }

  if (topology == 1u) {
    emitRandomBlockOps(b, entry, rng, opCount / 3u + 1u, f4Pool, f1Pool, i1Pool, b1Pool);
    const ValueId cond = constBranch ? b1Pool.back() : dynCond;
    const BlockId thenBb = b.newBlock("then");
    const BlockId elseBb = b.newBlock("else");
    const BlockId mergeBb = b.newBlock("merge");
    b.mod.blocks[entry.id].terminator = CondBranch{cond, thenBb, elseBb};

    auto thenF4 = f4Pool;
    auto thenF1 = f1Pool;
    auto thenI1 = i1Pool;
    auto thenB1 = b1Pool;
    emitRandomBlockOps(b, thenBb, rng, opCount / 3u + 1u, thenF4, thenF1, thenI1, thenB1);
    b.mod.blocks[thenBb.id].terminator = Branch{mergeBb};

    auto elseF4 = f4Pool;
    auto elseF1 = f1Pool;
    auto elseI1 = i1Pool;
    auto elseB1 = b1Pool;
    emitRandomBlockOps(b, elseBb, rng, opCount / 3u + 1u, elseF4, elseF1, elseI1, elseB1);
    b.mod.blocks[elseBb.id].terminator = Branch{mergeBb};

    const ValueId merged = b.addInst(mergeBb, ValueType::f32Ty(4u),
                                     Phi{{{thenBb, thenF4.back()}, {elseBb, elseF4.back()}}});
    f4Pool.push_back(merged);
    emitRandomBlockOps(b, mergeBb, rng, 2u, f4Pool, f1Pool, i1Pool, b1Pool);
    (void)b.addInst(mergeBb, ValueType::voidTy(), StoreOutput{OutputId{0u}, f4Pool.back()});
    b.mod.blocks[mergeBb.id].terminator = Return{};

    IfNode ifNode{};
    ifNode.condBlock = entry;
    ifNode.cond = cond;
    ifNode.thenBody.push_back(BlockNode{thenBb});
    ifNode.elseBody.push_back(BlockNode{elseBb});
    ifNode.mergeBlock = mergeBb;
    b.mod.structuredBody.push_back(BlockNode{entry});
    b.mod.structuredBody.push_back(std::move(ifNode));
    b.mod.structuredBody.push_back(BlockNode{mergeBb});
    return std::move(b.mod);
  }

  if (topology == 2u) {
    // Nested If inside outer Then branch.
    emitRandomBlockOps(b, entry, rng, opCount / 4u + 1u, f4Pool, f1Pool, i1Pool, b1Pool);
    const ValueId condOuter = constBranch ? b1Pool.back() : dynCond;
    const ValueId condInner =
        b.addInst(entry, ValueType::boolTy(1u), BinaryOp{BinaryKind::Ge, f1Pool[1], f1Pool[0]});
    const BlockId outerThen = b.newBlock("outer_then");
    const BlockId innerThen = b.newBlock("inner_then");
    const BlockId innerElse = b.newBlock("inner_else");
    const BlockId innerMerge = b.newBlock("inner_merge");
    const BlockId outerElse = b.newBlock("outer_else");
    const BlockId outerMerge = b.newBlock("outer_merge");

    b.mod.blocks[entry.id].terminator = CondBranch{condOuter, outerThen, outerElse};
    b.mod.blocks[outerThen.id].terminator = CondBranch{condInner, innerThen, innerElse};

    auto itF4 = f4Pool;
    auto itF1 = f1Pool;
    auto itI1 = i1Pool;
    auto itB1 = b1Pool;
    emitRandomBlockOps(b, innerThen, rng, opCount / 4u + 1u, itF4, itF1, itI1, itB1);
    b.mod.blocks[innerThen.id].terminator = Branch{innerMerge};

    auto ieF4 = f4Pool;
    auto ieF1 = f1Pool;
    auto ieI1 = i1Pool;
    auto ieB1 = b1Pool;
    emitRandomBlockOps(b, innerElse, rng, opCount / 4u + 1u, ieF4, ieF1, ieI1, ieB1);
    b.mod.blocks[innerElse.id].terminator = Branch{innerMerge};

    const ValueId innerPhi = b.addInst(innerMerge, ValueType::f32Ty(4u),
                                       Phi{{{innerThen, itF4.back()}, {innerElse, ieF4.back()}}});
    b.mod.blocks[innerMerge.id].terminator = Branch{outerMerge};

    auto oeF4 = f4Pool;
    auto oeF1 = f1Pool;
    auto oeI1 = i1Pool;
    auto oeB1 = b1Pool;
    emitRandomBlockOps(b, outerElse, rng, opCount / 4u + 1u, oeF4, oeF1, oeI1, oeB1);
    b.mod.blocks[outerElse.id].terminator = Branch{outerMerge};

    const ValueId outerPhi = b.addInst(outerMerge, ValueType::f32Ty(4u),
                                       Phi{{{innerMerge, innerPhi}, {outerElse, oeF4.back()}}});
    (void)b.addInst(outerMerge, ValueType::voidTy(), StoreOutput{OutputId{0u}, outerPhi});
    b.mod.blocks[outerMerge.id].terminator = Return{};

    IfNode innerIf{};
    innerIf.condBlock = outerThen;
    innerIf.cond = condInner;
    innerIf.thenBody.push_back(BlockNode{innerThen});
    innerIf.elseBody.push_back(BlockNode{innerElse});
    innerIf.mergeBlock = innerMerge;

    IfNode outerIf{};
    outerIf.condBlock = entry;
    outerIf.cond = condOuter;
    outerIf.thenBody.push_back(BlockNode{outerThen});
    outerIf.thenBody.push_back(std::move(innerIf));
    outerIf.thenBody.push_back(BlockNode{innerMerge});
    outerIf.elseBody.push_back(BlockNode{outerElse});
    outerIf.mergeBlock = outerMerge;

    b.mod.structuredBody.push_back(BlockNode{entry});
    b.mod.structuredBody.push_back(std::move(outerIf));
    b.mod.structuredBody.push_back(BlockNode{outerMerge});
    return std::move(b.mod);
  }

  // Topology 3: Counted bounded loop (0..3 iterations) with counter Phi + accumulator Phi.
  const i32 tripCount = static_cast<i32>(1u + rng.nextU32(3u));
  const ValueId limitVal = b.addInst(entry, ValueType::i32Ty(1u), ConstInt{tripCount});
  const BlockId header = b.newBlock("loop_header");
  const BlockId body = b.newBlock("loop_body");
  const BlockId exitBb = b.newBlock("loop_exit");
  b.mod.blocks[entry.id].terminator = Branch{header};

  // Placeholders for Phi backedges (patched after body emits updated values).
  const ValueId iterPhi = b.addInst(header, ValueType::i32Ty(1u), Phi{{{entry, i0}}});
  const ValueId accPhi = b.addInst(header, ValueType::f32Ty(4u), Phi{{{entry, in0}}});
  const ValueId keepGoing =
      b.addInst(header, ValueType::boolTy(1u), BinaryOp{BinaryKind::Lt, iterPhi, limitVal});
  b.mod.blocks[header.id].terminator = CondBranch{keepGoing, body, exitBb};

  auto bodyF4 = f4Pool;
  auto bodyF1 = f1Pool;
  auto bodyI1 = i1Pool;
  auto bodyB1 = b1Pool;
  bodyF4.push_back(accPhi);
  bodyI1.push_back(iterPhi);
  emitRandomBlockOps(b, body, rng, opCount / 2u + 1u, bodyF4, bodyF1, bodyI1, bodyB1);
  // Keep loop accumulator bounded so repeated iterations don't overflow to Inf.
  const ValueId half = b.addInst(body, ValueType::f32Ty(4u), ConstFloat4{{0.5f, 0.5f, 0.5f, 0.5f}});
  const ValueId stepVal =
      b.addInst(body, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, bodyF4.back()});
  const ValueId nextAcc =
      b.addInst(body, ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, accPhi, half, stepVal});
  const ValueId nextIter =
      b.addInst(body, ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, iterPhi, i1});
  b.mod.blocks[body.id].terminator = Branch{header};

  std::get<Phi>(b.mod.instructions[iterPhi.id].payload).incoming.emplace_back(body, nextIter);
  std::get<Phi>(b.mod.instructions[accPhi.id].payload).incoming.emplace_back(body, nextAcc);

  (void)b.addInst(exitBb, ValueType::voidTy(), StoreOutput{OutputId{0u}, accPhi});
  b.mod.blocks[exitBb.id].terminator = Return{};

  LoopNode loopNode{};
  loopNode.header = header;
  loopNode.continueCond = keepGoing;
  loopNode.body.push_back(BlockNode{body});
  loopNode.latch = body;
  loopNode.exitBlock = exitBb;

  b.mod.structuredBody.push_back(BlockNode{entry});
  b.mod.structuredBody.push_back(std::move(loopNode));
  b.mod.structuredBody.push_back(BlockNode{exitBb});
  return std::move(b.mod);
}

std::vector<std::pair<EvalInputs, bool>> makeEvalSuite(bool includeSpecial) {
  std::vector<std::pair<EvalInputs, bool>> suite;
  // 4 regular finite vectors covering positive, negative, mixed, and near-zero regimes.
  suite.push_back({{{{{{0.75f, -0.5f, 1.25f, 0.25f}}, {{-0.25f, 1.5f, -0.75f, 2.0f}}}},
                    {{{{0.5f, 0.25f, -1.0f, 1.5f}},
                      {{-0.5f, 2.0f, 0.125f, -0.75f}},
                      {{1.0f, 1.0f, 1.0f, 1.0f}},
                      {{0.0f, 0.0f, 0.0f, 0.0f}}}}},
                   false});
  suite.push_back({{{{{{-1.25f, 0.125f, -2.0f, 3.0f}}, {{0.5f, -0.75f, 0.25f, -1.5f}}}},
                    {{{{-1.5f, 0.5f, 0.75f, -0.25f}},
                      {{0.25f, -1.25f, 1.5f, 0.5f}},
                      {{0.5f, -0.5f, 0.5f, -0.5f}},
                      {{2.0f, -2.0f, 0.25f, -0.25f}}}}},
                   false});
  suite.push_back({{{{{{0.0f, -0.0f, 0.5f, 0.5f}}, {{0.0f, 0.0f, -0.5f, 0.5f}}}},
                    {{{{0.0f, -0.0f, 1.0f, -1.0f}},
                      {{1.0f, -1.0f, 0.0f, -0.0f}},
                      {{0.5f, 0.5f, 0.5f, 0.5f}},
                      {{0.0f, 0.0f, 0.0f, 0.0f}}}}},
                   false});
  suite.push_back({{{{{{2.5f, 1.75f, 0.0625f, -0.0625f}}, {{1.25f, -2.25f, 0.5f, 0.75f}}}},
                    {{{{0.75f, -0.125f, 2.0f, 0.5f}},
                      {{-2.0f, 0.25f, -0.5f, 1.25f}},
                      {{0.25f, 0.75f, 1.25f, -0.75f}},
                      {{1.0f, 0.0f, -1.0f, 0.5f}}}}},
                   false});
  if (includeSpecial) {
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();
    suite.push_back({{{{{{qnan, -0.0f, pinf, ninf}}, {{-0.0f, qnan, -1.0f, 1.0f}}}},
                      {{{{0.0f, 1.0f, -1.0f, 0.5f}},
                        {{pinf, ninf, qnan, 1.0e-30f}},
                        {{1.0f, 1.0f, 1.0f, 1.0f}},
                        {{0.0f, 0.0f, 0.0f, 0.0f}}}}},
                     true});
  }
  return suite;
}

}  // namespace

extern "C" Dxmt9SsaOptDiffResult dxmt9_ephyra_ssa_opt_diff(const Dxmt9SsaOptDiffCommand* commands,
                                                           size_t count) {
  Dxmt9SsaOptDiffResult res{};
  if (commands == nullptr && count > 0u) {
    res.error = 1u;
    return res;
  }

  for (size_t i = 0u; i < count; ++i) {
    const auto& cmd = commands[i];
    if (cmd.topology > 3u) {
      res.error = 1u;
      res.failed_step = static_cast<u32>(i);
      return res;
    }

    IrModule preOpt = buildRandomModule(cmd);
    if (!verifyIr(preOpt).has_value()) {
      res.error = 2u;
      res.failed_step = static_cast<u32>(i);
      return res;
    }

    IrOptOptions opts{};
    if (cmd.pass_mask != 0u) {
      opts.enableConstantFolding = (cmd.pass_mask & 0x1u) != 0u;
      opts.enableAlgebraicSimplification = (cmd.pass_mask & 0x2u) != 0u;
      opts.enableCse = (cmd.pass_mask & 0x4u) != 0u;
      opts.enableDeadBranchElimination = (cmd.pass_mask & 0x8u) != 0u;
      opts.enableDce = (cmd.pass_mask & 0x10u) != 0u;
    }

    IrModule postOpt = preOpt;
    const IrOptStats st = optimizeSsaIr(postOpt, opts);
    if (!verifyIr(postOpt).has_value()) {
      res.error = 3u;
      res.failed_step = static_cast<u32>(i);
      return res;
    }

    const bool checkIdempotent = (cmd.flags & 0x2u) != 0u;
    IrModule postOpt2;
    if (checkIdempotent) {
      postOpt2 = postOpt;
      (void)optimizeSsaIr(postOpt2, opts);
      if (!verifyIr(postOpt2).has_value()) {
        res.error = 4u;
        res.failed_step = static_cast<u32>(i);
        return res;
      }
    }

    const bool includeSpecial = (cmd.flags & 0x1u) != 0u;
    const auto suite = makeEvalSuite(includeSpecial);
    for (const auto& [evalIn, isSpecial] : suite) {
      bool preLimit = false;
      bool postLimit = false;
      bool preNonFiniteDisc = false;
      bool postNonFiniteDisc = false;
      const auto preVal = evalModule(preOpt, evalIn, preLimit, preNonFiniteDisc);
      const auto postVal = evalModule(postOpt, evalIn, postLimit, postNonFiniteDisc);
      if (preLimit || postLimit) {
        res.error = 5u;
        res.failed_step = static_cast<u32>(i);
        return res;
      }
      if (!(isSpecial && (preNonFiniteDisc || postNonFiniteDisc))) {
        for (u32 lane = 0u; lane < 4u; ++lane) {
          if (!floatsClose(preVal[lane], postVal[lane], isSpecial)) {
            res.error = 6u;
            res.failed_step = static_cast<u32>(i);
            return res;
          }
        }
      }
      if (checkIdempotent) {
        bool post2Limit = false;
        bool post2NonFiniteDisc = false;
        const auto postVal2 = evalModule(postOpt2, evalIn, post2Limit, post2NonFiniteDisc);
        if (post2Limit) {
          res.error = 7u;
          res.failed_step = static_cast<u32>(i);
          return res;
        }
        for (u32 lane = 0u; lane < 4u; ++lane) {
          if (!floatsClose(postVal[lane], postVal2[lane], isSpecial)) {
            res.error = 8u;
            res.failed_step = static_cast<u32>(i);
            return res;
          }
        }
      }
      ++res.total_evals;
      if (isSpecial) {
        ++res.special_float_evals;
      }
    }

    ++res.modules_checked;
    switch (cmd.topology % 4u) {
      case 0u:
        ++res.dag_modules;
        break;
      case 1u:
        ++res.branch_modules;
        break;
      case 2u:
        ++res.nested_branch_modules;
        break;
      case 3u:
        ++res.loop_modules;
        break;
    }
    res.total_folded += st.foldedConstants;
    res.total_algebra += st.simplifiedAlgebra;
    res.total_cse += st.cseEliminated;
    res.total_dead_branches += st.deadBranchesFolded;
    res.total_dce += st.dceEliminated;
  }

  return res;
}
