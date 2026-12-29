// SPDX-License-Identifier: LGPL-2.1-or-later
// Generative FP16 certified `_pp` narrowing fuzz hunter.
// Exercises `narrowPartialPrecisionFp16` across:
//   - Mode 0: random typed PS 3.0 SSA IR (DAG / if-else / nested / counted loop + Phi)
//   - Mode 1: heavy conditional split (`splitHeavyCondBlocks`) + joinBb Phi `_pp` cluster
//   - Mode 2: end-to-end D3DBC (ps_2_0 / ps_3_0) -> SSA -> opt -> ABI -> PP -> MSL & AIR
//   - Mode 3: adversarial FP16 cast-churn and cost-boundary shapes
// Verified by 5 independent oracles:
//   1. Strict-mode soundness + Lean `PP_TRACE_V1`
//   2. `verifyIr` + structural / cast-chaining / orphan-cast invariants + cost-churn metrics
//   3. Lean `PP_TRACE_V1` certificate + live `"MODE strict"` negative tamper control
//   4. Runtime MSL emission + Lean `MSL_TRACE_V1` (+ joinBb cast ordering in Mode 1)
//   5. Direct AIR `.metallib` emission + determinism + Lean `TRACE_V1` (+ `ABI_TRACE_V1` in Mode 2)
// Plus FP16-aware differential IR VM with subnormal-poisoning hazard checks (Modes 0 & 3).

#include "fp16_pp_certified_abi.h"

#include "dxmt9/core.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/air/dxmt9_shader_air_validator_client.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_trace.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_validator_client.hpp"
#include "shader/runtime_abi/dxmt9_shader_pp_narrow.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "util_overloaded.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

using namespace dxmt9;
using namespace dxmt9::air;
using namespace dxmt9::core;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::drawshader;
using namespace dxmt9::ir;
using namespace dxmt9::msl;
using ::dxmt9::util::Overloaded;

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

std::mutex gValidatorMutex;
MslValidatorClient gMslValidator;
AirValidatorClient gAirValidator;

bool ensureValidatorsLocked() {
  if (!gMslValidator.isRunning()) {
    std::vector<std::string> candidates;
    if (const char* env = std::getenv("DXMT9_CERTIFY_MSL_VALIDATOR")) {
      if (*env != '\0') candidates.emplace_back(env);
    }
    candidates.emplace_back("formal/lean/.lake/build/bin/dxmt9-shader-msl-validator");
    candidates.emplace_back("../formal/lean/.lake/build/bin/dxmt9-shader-msl-validator");
    candidates.emplace_back("../../formal/lean/.lake/build/bin/dxmt9-shader-msl-validator");
    candidates.emplace_back("../../../formal/lean/.lake/build/bin/dxmt9-shader-msl-validator");
    for (const auto& path : candidates) {
      if (::access(path.c_str(), X_OK) == 0) {
        std::string err;
        if (gMslValidator.start(path, &err)) break;
      }
    }
  }
  if (!gAirValidator.isRunning()) {
    std::vector<std::string> candidates;
    if (const char* env = std::getenv("DXMT9_CERTIFY_AIR_VALIDATOR")) {
      if (*env != '\0') candidates.emplace_back(env);
    }
    candidates.emplace_back("formal/lean/.lake/build/bin/dxmt9-shader-air-validator");
    candidates.emplace_back("../formal/lean/.lake/build/bin/dxmt9-shader-air-validator");
    candidates.emplace_back("../../formal/lean/.lake/build/bin/dxmt9-shader-air-validator");
    candidates.emplace_back("../../../formal/lean/.lake/build/bin/dxmt9-shader-air-validator");
    for (const auto& path : candidates) {
      if (::access(path.c_str(), X_OK) == 0) {
        std::string err;
        if (gAirValidator.start(path, &err)) break;
      }
    }
  }
  return gMslValidator.isRunning() && gAirValidator.isRunning();
}

float roundHalf(float x) noexcept {
  return halfBitsToFloat(floatToHalfBits(x));
}

bool checkValidMetallibBytes(const std::vector<u8>& bytes) noexcept {
  return bytes.size() >= 16u && bytes[0] == 'M' && bytes[1] == 'T' && bytes[2] == 'L' &&
         bytes[3] == 'B';
}

bool isFp16SafeUnaryOp(UnaryKind op) noexcept {
  return op == UnaryKind::Neg || op == UnaryKind::Abs || op == UnaryKind::Saturate;
}

bool isFp16SafeBinaryOp(BinaryKind op) noexcept {
  switch (op) {
    case BinaryKind::Add:
    case BinaryKind::Sub:
    case BinaryKind::Mul:
    case BinaryKind::Min:
    case BinaryKind::Max:
    case BinaryKind::Slt:
    case BinaryKind::Sge:
    case BinaryKind::Dp2:
    case BinaryKind::Dp3:
    case BinaryKind::Dp4:
    case BinaryKind::Crs:
      return true;
    default:
      return false;
  }
}

bool isFp16SafeTernaryOp(TernaryKind) noexcept {
  return true;
}

bool isAluClusterOpLocal(const IrInstruction& inst) noexcept {
  return std::visit(Overloaded{
                        [](const UnaryOp& u) { return isFp16SafeUnaryOp(u.op); },
                        [](const BinaryOp& b) { return isFp16SafeBinaryOp(b.op); },
                        [](const TernaryOp& t) { return isFp16SafeTernaryOp(t.op); },
                        [](const auto&) { return false; },
                    },
                    inst.payload);
}

ValueId emitInst(IrModule& mod, BasicBlock& bb, ValueType ty, InstPayload payload,
                 PrecisionHint ph = PrecisionHint::Full) {
  const u32 id = static_cast<u32>(mod.instructions.size());
  IrInstruction inst{};
  inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
  inst.type = ty;
  inst.precision = ph;
  inst.payload = std::move(payload);
  mod.instructions.push_back(std::move(inst));
  bb.instIndices.push_back(id);
  return ValueId{id};
}

template <typename Fn>
void forEachOperand(const InstPayload& payload, Fn&& fn) {
  std::visit(Overloaded{
                 [&](const ConstFloat&) {},
                 [&](const ConstFloat4&) {},
                 [&](const ConstInt&) {},
                 [&](const ConstUInt&) {},
                 [&](const ConstBool&) {},
                 [&](const LoadInput&) {},
                 [&](const LoadConstFloat& x) {
                   if (x.relAddr) fn(*x.relAddr);
                 },
                 [&](const LoadConstInt&) {},
                 [&](const LoadConstBool&) {},
                 [&](const LoadRuntimeUniform&) {},
                 [&](const LoadFunctionConstant&) {},
                 [&](const LoadVertexStream&) {},
                 [&](const LoadScratch& x) { fn(x.index); },
                 [&](const StoreScratch& x) {
                   fn(x.index);
                   fn(x.value);
                 },
                 [&](const UnaryOp& x) { fn(x.src); },
                 [&](const BinaryOp& x) {
                   fn(x.lhs);
                   fn(x.rhs);
                 },
                 [&](const TernaryOp& x) {
                   fn(x.a);
                   fn(x.b);
                   fn(x.c);
                 },
                 [&](const Swizzle& x) { fn(x.src); },
                 [&](const ExtractLane& x) { fn(x.src); },
                 [&](const ConstructVec& x) {
                   for (u8 i = 0u; i < x.count && i < 4u; ++i) {
                     fn(x.elems[i]);
                   }
                 },
                 [&](const WriteMaskMerge& x) {
                   fn(x.base);
                   fn(x.value);
                 },
                 [&](const SampleTex& x) {
                   fn(x.coord);
                   if (x.biasOrLod) fn(*x.biasOrLod);
                   if (x.ddx) fn(*x.ddx);
                   if (x.ddy) fn(*x.ddy);
                   if (x.ps1BumpDelta) fn(*x.ps1BumpDelta);
                 },
                 [&](const Discard& x) {
                   if (x.condition) fn(*x.condition);
                 },
                 [&](const StoreOutput& x) { fn(x.value); },
                 [&](const Phi& x) {
                   for (const auto& [bb, v] : x.incoming) {
                     (void)bb;
                     fn(v);
                   }
                 },
             },
             payload);
}

bool moduleHasHazardOp(const IrModule& mod) noexcept {
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
      if (u->op == UnaryKind::Rcp || u->op == UnaryKind::Rsq || u->op == UnaryKind::Sqrt ||
          u->op == UnaryKind::Exp2 || u->op == UnaryKind::Log2 || u->op == UnaryKind::Exp ||
          u->op == UnaryKind::Frc || u->op == UnaryKind::Sin || u->op == UnaryKind::Cos ||
          u->op == UnaryKind::Floor || u->op == UnaryKind::Round || u->op == UnaryKind::Sgn ||
          u->op == UnaryKind::Ddx || u->op == UnaryKind::Ddy || u->op == UnaryKind::FloatToInt) {
        return true;
      }
    } else if (const auto* b = std::get_if<BinaryOp>(&inst.payload)) {
      if (b->op == BinaryKind::Div || b->op == BinaryKind::Pow) return true;
    }
  }
  return false;
}

// --- FP16-aware differential IR VM ------------------------------------------

struct VmVal {
  std::array<float, 4> f{};
  std::array<i32, 4> i{};
  u32 u = 0u;
  bool b = false;
  std::array<bool, 4> bv{};
};

struct EvalInputs {
  std::array<std::array<float, 4>, 3> inputs{};
  std::array<std::array<float, 4>, 4> consts{};
};

struct EvalOut {
  std::array<float, 4> colorOut{};
  std::array<float, 4> colorOut1{};
  float depthOut = 0.0f;
  bool hasDepthWrite = false;
  bool discarded = false;
  bool hitStepLimit = false;
  bool sawDiscontinuity = false;
  bool sawNonFinite = false;
  float maxAbs = 0.0f;
};

EvalOut evalFp16Module(const IrModule& mod, const EvalInputs& in) {
  EvalOut res{};
  std::vector<VmVal> vals(mod.instructions.size());
  if (mod.blocks.empty()) return res;

  u32 prevBb = kInvalidId;
  u32 curBb = 0u;
  constexpr u32 kMaxBlockSteps = 256u;

  auto trackFloat = [&](float x) noexcept {
    if (!std::isfinite(x)) {
      res.sawNonFinite = true;
    } else {
      const float ax = std::fabs(x);
      if (ax > res.maxAbs) res.maxAbs = ax;
    }
  };

  for (u32 step = 0u; step < kMaxBlockSteps; ++step) {
    if (curBb >= mod.blocks.size()) {
      res.hitStepLimit = true;
      return res;
    }
    const auto& bb = mod.blocks[curBb];

    std::vector<std::pair<u32, VmVal>> phiResults;
    for (u32 idx : bb.instIndices) {
      const auto& inst = mod.instructions[idx];
      if (inst.dead) continue;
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
      if (inst.dead || std::holds_alternative<Phi>(inst.payload)) continue;

      VmVal out{};
      const u8 lanes = inst.type.lanes;
      std::visit(
          Overloaded{
              [&](const ConstFloat& p) { out.f[0] = p.value; },
              [&](const ConstFloat4& p) { out.f = p.value; },
              [&](const ConstInt& p) { out.i[0] = p.value; },
              [&](const ConstUInt& p) { out.u = p.value; },
              [&](const ConstBool& p) {
                out.b = p.value;
                out.bv = {p.value, p.value, p.value, p.value};
              },
              [&](const LoadInput& p) {
                const u32 r = mod.inputs[p.input.id].registerIndex % 3u;
                out.f = in.inputs[r];
              },
              [&](const LoadConstFloat& p) { out.f = in.consts[p.index % 4u]; },
              [&](const UnaryOp& p) {
                const auto& s = vals[p.src.id];
                if (p.op == UnaryKind::FloatToInt) {
                  for (u8 c = 0u; c < lanes; ++c) {
                    if (!std::isfinite(s.f[c])) res.sawDiscontinuity = true;
                    out.i[c] = static_cast<i32>(std::round(s.f[c]));
                  }
                } else if (p.op == UnaryKind::IntToFloat) {
                  for (u8 c = 0u; c < lanes; ++c) out.f[c] = static_cast<float>(s.i[c]);
                } else if (p.op == UnaryKind::Not) {
                  for (u8 c = 0u; c < lanes; ++c) out.bv[c] = !s.bv[c];
                  out.b = out.bv[0];
                } else {
                  for (u8 c = 0u; c < lanes; ++c) {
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
                        out.f[c] = std::sqrt(std::fabs(x));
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
                        if (!std::isfinite(x) || std::fabs(x - std::round(x)) < 0.02f) {
                          res.sawDiscontinuity = true;
                        }
                        out.f[c] = x - std::floor(x);
                        break;
                      case UnaryKind::Sin:
                        out.f[c] = std::sin(x);
                        break;
                      case UnaryKind::Cos:
                        out.f[c] = std::cos(x);
                        break;
                      case UnaryKind::Floor:
                        if (!std::isfinite(x) || std::fabs(x - std::round(x)) < 0.02f) {
                          res.sawDiscontinuity = true;
                        }
                        out.f[c] = std::floor(x);
                        break;
                      case UnaryKind::Round:
                        if (!std::isfinite(x) ||
                            std::fabs(std::fabs(x - std::floor(x)) - 0.5f) < 0.02f) {
                          res.sawDiscontinuity = true;
                        }
                        out.f[c] = std::round(x);
                        break;
                      case UnaryKind::Saturate:
                        if (!std::isfinite(x)) res.sawDiscontinuity = true;
                        out.f[c] = std::isnan(x) ? 0.0f : std::clamp(x, 0.0f, 1.0f);
                        break;
                      case UnaryKind::Sgn:
                        if (!std::isfinite(x) || std::fabs(x) < 0.02f) res.sawDiscontinuity = true;
                        out.f[c] = (x > 0.0f) ? 1.0f : ((x < 0.0f) ? -1.0f : 0.0f);
                        break;
                      case UnaryKind::Ddx:
                      case UnaryKind::Ddy:
                        out.f[c] = 0.0f;
                        break;
                      case UnaryKind::CastF32ToF16:
                        out.f[c] = roundHalf(x);
                        break;
                      case UnaryKind::CastF16ToF32:
                        out.f[c] = x;
                        break;
                      default:
                        out.f[c] = x;
                        break;
                    }
                  }
                }
              },
              [&](const BinaryOp& p) {
                const auto& a = vals[p.lhs.id];
                const auto& b = vals[p.rhs.id];
                const bool isI = (mod.instructions[p.lhs.id].type.scalar == ScalarType::Int32);
                auto markCmpEdge = [&](float lhs, float rhs) {
                  if (!std::isfinite(lhs) || !std::isfinite(rhs)) {
                    res.sawDiscontinuity = true;
                  } else {
                    const float scale = std::max({1.0f, std::fabs(lhs), std::fabs(rhs)});
                    if (std::fabs(lhs - rhs) <= 0.02f * scale) res.sawDiscontinuity = true;
                  }
                };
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
                    for (u8 c = 0u; c < lanes; ++c) out.f[c] = a.f[c] * b.f[c];
                    break;
                  case BinaryKind::Div:
                    for (u8 c = 0u; c < lanes; ++c) out.f[c] = a.f[c] / b.f[c];
                    break;
                  case BinaryKind::Min:
                    for (u8 c = 0u; c < lanes; ++c) out.f[c] = std::fmin(a.f[c], b.f[c]);
                    break;
                  case BinaryKind::Max:
                    for (u8 c = 0u; c < lanes; ++c) out.f[c] = std::fmax(a.f[c], b.f[c]);
                    break;
                  case BinaryKind::Pow:
                    for (u8 c = 0u; c < lanes; ++c) {
                      out.f[c] = std::pow(std::fabs(a.f[c]), b.f[c]);
                    }
                    break;
                  case BinaryKind::Slt:
                    for (u8 c = 0u; c < lanes; ++c) {
                      markCmpEdge(a.f[c], b.f[c]);
                      out.f[c] = (a.f[c] < b.f[c]) ? 1.0f : 0.0f;
                    }
                    break;
                  case BinaryKind::Sge:
                    for (u8 c = 0u; c < lanes; ++c) {
                      markCmpEdge(a.f[c], b.f[c]);
                      out.f[c] = (a.f[c] >= b.f[c]) ? 1.0f : 0.0f;
                    }
                    break;
                  case BinaryKind::Eq:
                    for (u8 c = 0u; c < lanes; ++c) {
                      if (!isI) markCmpEdge(a.f[c], b.f[c]);
                      out.bv[c] = isI ? (a.i[c] == b.i[c]) : (a.f[c] == b.f[c]);
                    }
                    out.b = out.bv[0];
                    break;
                  case BinaryKind::Ne:
                    for (u8 c = 0u; c < lanes; ++c) {
                      if (!isI) markCmpEdge(a.f[c], b.f[c]);
                      out.bv[c] = isI ? (a.i[c] != b.i[c]) : (a.f[c] != b.f[c]);
                    }
                    out.b = out.bv[0];
                    break;
                  case BinaryKind::Gt:
                    for (u8 c = 0u; c < lanes; ++c) {
                      if (!isI) markCmpEdge(a.f[c], b.f[c]);
                      out.bv[c] = isI ? (a.i[c] > b.i[c]) : (a.f[c] > b.f[c]);
                    }
                    out.b = out.bv[0];
                    break;
                  case BinaryKind::Ge:
                    for (u8 c = 0u; c < lanes; ++c) {
                      if (!isI) markCmpEdge(a.f[c], b.f[c]);
                      out.bv[c] = isI ? (a.i[c] >= b.i[c]) : (a.f[c] >= b.f[c]);
                    }
                    out.b = out.bv[0];
                    break;
                  case BinaryKind::Lt:
                    for (u8 c = 0u; c < lanes; ++c) {
                      if (!isI) markCmpEdge(a.f[c], b.f[c]);
                      out.bv[c] = isI ? (a.i[c] < b.i[c]) : (a.f[c] < b.f[c]);
                    }
                    out.b = out.bv[0];
                    break;
                  case BinaryKind::Le:
                    for (u8 c = 0u; c < lanes; ++c) {
                      if (!isI) markCmpEdge(a.f[c], b.f[c]);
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
                    out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + a.f[2] * b.f[2] +
                               a.f[3] * b.f[3];
                    break;
                  case BinaryKind::Crs:
                    out.f[0] = a.f[1] * b.f[2] - a.f[2] * b.f[1];
                    out.f[1] = a.f[2] * b.f[0] - a.f[0] * b.f[2];
                    out.f[2] = a.f[0] * b.f[1] - a.f[1] * b.f[0];
                    break;
                  case BinaryKind::And:
                    for (u8 c = 0u; c < lanes; ++c) out.bv[c] = a.bv[c] && b.bv[c];
                    out.b = out.bv[0];
                    break;
                  case BinaryKind::Or:
                    for (u8 c = 0u; c < lanes; ++c) out.bv[c] = a.bv[c] || b.bv[c];
                    out.b = out.bv[0];
                    break;
                  default:
                    break;
                }
              },
              [&](const TernaryOp& p) {
                const auto& a = vals[p.a.id];
                const auto& b = vals[p.b.id];
                const auto& c = vals[p.c.id];
                switch (p.op) {
                  case TernaryKind::Mad:
                    for (u8 k = 0u; k < lanes; ++k) out.f[k] = a.f[k] * b.f[k] + c.f[k];
                    break;
                  case TernaryKind::Lrp:
                    for (u8 k = 0u; k < lanes; ++k) {
                      out.f[k] = c.f[k] + (b.f[k] - c.f[k]) * a.f[k];
                    }
                    break;
                  case TernaryKind::Cmp:
                    for (u8 k = 0u; k < lanes; ++k) {
                      if (!std::isfinite(a.f[k]) || std::fabs(a.f[k]) < 0.02f) {
                        res.sawDiscontinuity = true;
                      }
                      out.f[k] = (a.f[k] >= 0.0f) ? b.f[k] : c.f[k];
                    }
                    break;
                  case TernaryKind::Cnd:
                    for (u8 k = 0u; k < lanes; ++k) {
                      if (!std::isfinite(a.f[k]) || std::fabs(a.f[k] - 0.5f) < 0.02f) {
                        res.sawDiscontinuity = true;
                      }
                      out.f[k] = (a.f[k] > 0.5f) ? b.f[k] : c.f[k];
                    }
                    break;
                  case TernaryKind::Dp2Add:
                    out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + c.f[0];
                    break;
                  case TernaryKind::Select:
                    for (u8 k = 0u; k < lanes; ++k) out.f[k] = a.bv[k] ? b.f[k] : c.f[k];
                    break;
                }
              },
              [&](const Swizzle& p) {
                const auto& s = vals[p.src.id];
                const bool isB = (inst.type.scalar == ScalarType::Bool);
                for (u8 k = 0u; k < p.outLanes && k < 4u; ++k) {
                  if (isB) {
                    out.bv[k] = s.bv[p.lanes[k] & 3u];
                  } else {
                    out.f[k] = s.f[p.lanes[k] & 3u];
                  }
                }
                out.b = out.bv[0];
              },
              [&](const ExtractLane& p) {
                const auto& s = vals[p.src.id];
                if (inst.type.scalar == ScalarType::Bool) {
                  out.b = s.bv[p.lane & 3u];
                  out.bv[0] = out.b;
                } else {
                  out.f[0] = s.f[p.lane & 3u];
                }
              },
              [&](const ConstructVec& p) {
                for (u8 k = 0u; k < p.count && k < 4u; ++k) {
                  out.f[k] = vals[p.elems[k].id].f[0];
                }
              },
              [&](const WriteMaskMerge& p) {
                out = vals[p.base.id];
                const auto& src = vals[p.value.id];
                for (u8 k = 0u; k < lanes; ++k) {
                  if ((p.mask & (1u << k)) != 0u) out.f[k] = src.f[k];
                }
              },
              [&](const SampleTex& p) {
                const auto& uv = vals[p.coord.id];
                const u32 st =
                    (p.sampler.valid() && p.sampler.id < mod.samplers.size())
                        ? mod.samplers[p.sampler.id].index
                        : 0u;
                const float phase = static_cast<float>(st) * 0.61f;
                const float u = std::isfinite(uv.f[0]) ? uv.f[0] : 0.0f;
                const float v = std::isfinite(uv.f[1]) ? uv.f[1] : 0.0f;
                out.f[0] = 0.5f + 0.375f * std::sin(u * 1.7f + phase);
                out.f[1] = 0.5f + 0.375f * std::cos(v * 1.3f + phase);
                out.f[2] = 0.5f + 0.25f * std::sin((u + v) * 0.9f + phase);
                out.f[3] = 0.5f + 0.25f * std::cos((u - v) * 1.1f + phase);
              },
              [&](const Discard& p) {
                if (!p.condition.has_value() || vals[p.condition->id].b) {
                  res.discarded = true;
                }
              },
              [&](const StoreOutput& p) {
                if (p.output.valid() && p.output.id < mod.outputs.size()) {
                  const auto& od = mod.outputs[p.output.id];
                  const auto& v = vals[p.value.id];
                  if (od.semantic == OutputSemantic::Color) {
                    if (od.registerIndex == 0u) res.colorOut = v.f;
                    if (od.registerIndex == 1u) res.colorOut1 = v.f;
                  } else if (od.semantic == OutputSemantic::Depth) {
                    res.depthOut = v.f[0];
                    res.hasDepthWrite = true;
                  }
                }
              },
              [&](const auto&) {},
          },
          inst.payload);

      if (!inst.type.isVoid() && inst.type.isFloat()) {
        if (inst.type.scalar == ScalarType::Float16) {
          for (u8 c = 0u; c < lanes; ++c) {
            out.f[c] = roundHalf(out.f[c]);
            trackFloat(out.f[c]);
          }
        } else {
          for (u8 c = 0u; c < lanes; ++c) {
            trackFloat(out.f[c]);
          }
        }
      }
      if (!inst.type.isVoid()) {
        vals[inst.result.id] = out;
      }
    }

    if (std::holds_alternative<Return>(bb.terminator)) {
      return res;
    }
    if (const auto* br = std::get_if<Branch>(&bb.terminator)) {
      prevBb = curBb;
      curBb = br->target.id;
    } else if (const auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
      prevBb = curBb;
      curBb = vals[cbr->cond.id].b ? cbr->thenBlock.id : cbr->elseBlock.id;
    }
  }
  res.hitStepLimit = true;
  return res;
}

// --- Structural & cost invariants on postIr --------------------------------

struct PostIrStats {
  u64 narrowedAluOps = 0u;
  bool ok = true;
  const char* reason = "";
};

PostIrStats checkPostIrInvariants(const IrModule& preIr, const IrModule& postIr,
                                  const PpNarrowResult& ppRes) {
  PostIrStats st{};
  const size_t preN = preIr.instructions.size();
  const size_t postN = postIr.instructions.size();

  if (ppRes.insertedCasts > preN * 2u) {
    st.ok = false;
    st.reason = "insertedCasts exceeded preN*2";
    return st;
  }

  for (size_t i = 0u; i < preN && i < postN; ++i) {
    if (!postIr.instructions[i].dead &&
        preIr.instructions[i].type.scalar == ScalarType::Float32 &&
        postIr.instructions[i].type.scalar == ScalarType::Float16 &&
        isAluClusterOpLocal(postIr.instructions[i])) {
      ++st.narrowedAluOps;
    }
  }

  if (postN == preN) return st;

  // Count live uses of every newly materialized boundary cast in [preN, postN).
  std::vector<u32> castUses(postN - preN, 0u);
  for (u32 i = 0u; i < postN; ++i) {
    const auto& inst = postIr.instructions[i];
    if (inst.dead) continue;
    forEachOperand(inst.payload, [&](ValueId op) {
      if (op.valid() && op.id >= preN && op.id < postN) {
        ++castUses[op.id - preN];
      }
    });
  }
  for (const auto& bb : postIr.blocks) {
    if (const auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
      if (cbr->cond.valid() && cbr->cond.id >= preN && cbr->cond.id < postN) {
        ++castUses[cbr->cond.id - preN];
      }
    }
  }

  for (size_t j = preN; j < postN; ++j) {
    const auto& inst = postIr.instructions[j];
    if (inst.dead) {
      st.ok = false;
      st.reason = "dead cast materialized in [preN, postN)";
      return st;
    }
    const auto* u = std::get_if<UnaryOp>(&inst.payload);
    const bool isBoundaryCast =
        u != nullptr && (u->op == UnaryKind::CastF32ToF16 || u->op == UnaryKind::CastF16ToF32);
    bool isExactF16Clone = false;
    if (!isBoundaryCast && inst.type.scalar == ScalarType::Float16) {
      if (const auto* cf = std::get_if<ConstFloat>(&inst.payload)) {
        isExactF16Clone = isExactHalfFloat(cf->value);
      } else if (const auto* cf4 = std::get_if<ConstFloat4>(&inst.payload)) {
        isExactF16Clone = isExactHalfFloat(cf4->value[0]) && isExactHalfFloat(cf4->value[1]) &&
                          isExactHalfFloat(cf4->value[2]) && isExactHalfFloat(cf4->value[3]);
      }
    }
    if (!isBoundaryCast && !isExactF16Clone) {
      st.ok = false;
      st.reason = "non-cast, non-exact-f16-clone instruction appended in [preN, postN)";
      return st;
    }
    if (castUses[j - preN] == 0u) {
      st.ok = false;
      st.reason = "orphan unused boundary cast or literal clone in [preN, postN)";
      return st;
    }
    if (isBoundaryCast && u->src.valid() && u->src.id >= preN && u->src.id < postN) {
      st.ok = false;
      st.reason = "chained boundary cast detected";
      return st;
    }
  }
  return st;
}

// --- Shared PS 3.0 base module setup ---------------------------------------

IrModule makeBasePsModule(u64 hash, bool halfRt0, bool halfRt1, bool mrt, bool withDepth,
                          u32 s0Mode, u32 s1Mode) {
  IrModule mod;
  mod.stage = D3DShaderStage::Pixel;
  mod.major = 3u;
  mod.minor = 0u;
  mod.hash = hash;

  mod.inputs.push_back(InputDecl{.id = InputId{0u},
                                 .registerIndex = 0u,
                                 .locationIndex = 0u,
                                 .semantic = InputSemantic::Texcoord,
                                 .usage = 5u,
                                 .usageIndex = 0u,
                                 .type = ValueType::f32Ty(4u)});
  mod.inputs.push_back(InputDecl{.id = InputId{1u},
                                 .registerIndex = 1u,
                                 .locationIndex = 1u,
                                 .semantic = InputSemantic::Color,
                                 .usage = 10u,
                                 .usageIndex = 0u,
                                 .type = ValueType::f32Ty(4u)});
  mod.inputs.push_back(InputDecl{.id = InputId{2u},
                                 .registerIndex = 2u,
                                 .locationIndex = 2u,
                                 .semantic = InputSemantic::Color,
                                 .usage = 10u,
                                 .usageIndex = 1u,
                                 .type = ValueType::f32Ty(4u)});

  mod.outputs.push_back(OutputDecl{.id = OutputId{0u},
                                   .registerIndex = 0u,
                                   .locationIndex = 0u,
                                   .semantic = OutputSemantic::Color,
                                   .type = halfRt0 ? ValueType::f16Ty(4u) : ValueType::f32Ty(4u)});
  if (mrt) {
    mod.outputs.push_back(
        OutputDecl{.id = OutputId{1u},
                   .registerIndex = 1u,
                   .locationIndex = 1u,
                   .semantic = OutputSemantic::Color,
                   .type = halfRt1 ? ValueType::f16Ty(4u) : ValueType::f32Ty(4u)});
  }
  if (withDepth) {
    const u32 depthId = static_cast<u32>(mod.outputs.size());
    mod.outputs.push_back(OutputDecl{.id = OutputId{depthId},
                                     .registerIndex = 0u,
                                     .locationIndex = 0u,
                                     .semantic = OutputSemantic::Depth,
                                     .type = ValueType::f32Ty(1u)});
  }

  mod.samplers.push_back(SamplerDecl{SamplerId{0u}, 0u, TextureType::TwoD});
  mod.samplers.push_back(SamplerDecl{SamplerId{1u}, 1u, TextureType::TwoD});

  IrAbiContract abi{};
  abi.bindingMode = BindingMode::DirectSlots;
  abi.vsOutLayout = shaders::fullVSOutLayout();
  abi.usedSamplerMask = 0x3u;
  abi.boundTextureMask = 0xffffu;
  abi.colorOutputCount = mrt ? 2u : 1u;
  abi.halfColorOutputMask =
      static_cast<u8>((halfRt0 ? 1u : 0u) | ((mrt && halfRt1) ? 2u : 0u));
  abi.writesDepth = withDepth;

  // s0Mode: 0=halfSampleSafe, 1=fusedTile, 2=plain full-precision
  if (s0Mode == 0u) {
    abi.halfSampleSafeMask |= 1u;
  } else if (s0Mode == 1u) {
    abi.fusedTileInputCount = 1u;
    abi.fusedTileInputSamplers[0] = 0u;
    abi.fusedTileLogicalSlots[0] = 0u;
  }
  // s1Mode: 0=plain full, 1=sampledDepth, 2=fetch4, 3=halfSampleSafe
  if (s1Mode == 1u) {
    abi.sampledDepthTextureMask |= 2u;
    abi.sampledDepthUsedMask |= 2u;
  } else if (s1Mode == 2u) {
    abi.fetch4SamplerMask |= 2u;
  } else if (s1Mode == 3u) {
    abi.halfSampleSafeMask |= 2u;
  }
  // Enforce strict disjointness invariant on halfSampleSafeMask.
  abi.halfSampleSafeMask &=
      static_cast<u16>(~(abi.sampledDepthUsedMask | abi.shadowCompareUsedMask |
                         abi.fetch4SamplerMask));
  for (u8 ti = 0u; ti < abi.fusedTileInputCount; ++ti) {
    if (abi.fusedTileInputSamplers[ti] < 16u) {
      abi.halfSampleSafeMask &= static_cast<u16>(~(1u << abi.fusedTileInputSamplers[ti]));
    }
  }
  mod.abiContract = abi;
  return mod;
}

void emitColorStore(IrModule& mod, BasicBlock& bb, u32 outputIdx, ValueId val) {
  const auto& od = mod.outputs[outputIdx];
  ValueId toStore = val;
  if (od.type.scalar == ScalarType::Float16) {
    toStore = emitInst(mod, bb, ValueType::f16Ty(4u), UnaryOp{UnaryKind::CastF32ToF16, val},
                       PrecisionHint::Full);
  }
  (void)emitInst(mod, bb, ValueType::voidTy(), StoreOutput{OutputId{outputIdx}, toStore},
                 PrecisionHint::Full);
}

ValueId emitRandomVec4Op(IrModule& mod, BasicBlock& bb, SplitMix64& rng,
                         const std::vector<ValueId>& vecPool,
                         const std::vector<ValueId>& boolPool, bool allowHazard,
                         ValueId kExact, ValueId kInexact, PrecisionHint ph) {
  auto pickVec = [&]() -> ValueId { return vecPool[rng.nextU32(static_cast<u32>(vecPool.size()))]; };
  const u32 roll = rng.nextU32(allowHazard ? 24u : 18u);
  switch (roll) {
    case 0u:
      return emitInst(mod, bb, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, pickVec()}, ph);
    case 1u:
      return emitInst(mod, bb, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, pickVec()}, ph);
    case 2u:
      return emitInst(mod, bb, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, pickVec()}, ph);
    case 3u:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Add, pickVec(), pickVec()}, ph);
    case 4u:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Sub, pickVec(), pickVec()}, ph);
    case 5u:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Mul, pickVec(), rng.nextBool() ? kExact : pickVec()}, ph);
    case 6u:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Min, pickVec(), pickVec()}, ph);
    case 7u:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Max, pickVec(), pickVec()}, ph);
    case 8u:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Slt, pickVec(), pickVec()}, ph);
    case 9u:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Sge, pickVec(), pickVec()}, ph);
    case 10u:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      TernaryOp{TernaryKind::Mad, pickVec(), kExact, pickVec()}, ph);
    case 11u:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      TernaryOp{TernaryKind::Lrp, kInexact, pickVec(), pickVec()}, ph);
    case 12u:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      TernaryOp{TernaryKind::Cmp, pickVec(), pickVec(), pickVec()}, ph);
    case 13u:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      TernaryOp{TernaryKind::Cnd, pickVec(), pickVec(), pickVec()}, ph);
    case 14u: {
      const ValueId cond = boolPool.empty()
                               ? emitInst(mod, bb, ValueType::boolTy(4u),
                                          BinaryOp{BinaryKind::Gt, pickVec(), pickVec()},
                                          PrecisionHint::Full)
                               : boolPool[rng.nextU32(static_cast<u32>(boolPool.size()))];
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      TernaryOp{TernaryKind::Select, cond, pickVec(), pickVec()}, ph);
    }
    case 15u: {
      const u8 s0 = static_cast<u8>(rng.nextU32(4u));
      const u8 s1 = static_cast<u8>(rng.nextU32(4u));
      const u8 s2 = static_cast<u8>(rng.nextU32(4u));
      const u8 s3 = static_cast<u8>(rng.nextU32(4u));
      return emitInst(mod, bb, ValueType::f32Ty(4u), Swizzle{pickVec(), {s0, s1, s2, s3}, 4u}, ph);
    }
    case 16u: {
      const u8 mask = static_cast<u8>(1u + rng.nextU32(15u));
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      WriteMaskMerge{pickVec(), pickVec(), mask}, ph);
    }
    case 17u: {
      const ValueId d =
          emitInst(mod, bb, ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, pickVec(), pickVec()},
                   ph);
      return emitInst(mod, bb, ValueType::f32Ty(4u), Swizzle{d, {0u, 0u, 0u, 0u}, 4u}, ph);
    }
    case 18u:
      return emitInst(mod, bb, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Rcp, pickVec()},
                      PrecisionHint::Full);
    case 19u:
      return emitInst(mod, bb, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Rsq, pickVec()},
                      PrecisionHint::Full);
    case 20u:
      return emitInst(mod, bb, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Exp2, pickVec()},
                      PrecisionHint::Full);
    case 21u:
      return emitInst(mod, bb, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Log2, pickVec()},
                      PrecisionHint::Full);
    case 22u:
      return emitInst(mod, bb, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Sin, pickVec()},
                      PrecisionHint::Full);
    default:
      return emitInst(mod, bb, ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Div, pickVec(), kExact}, PrecisionHint::Full);
  }
}

void emitCluster(IrModule& mod, BasicBlock& bb, SplitMix64& rng, std::vector<ValueId>& vecPool,
                 std::vector<ValueId>& boolPool, u32 count, bool allowHazard, bool biasPartial,
                 ValueId kExact, ValueId kInexact) {
  for (u32 k = 0u; k < count; ++k) {
    const PrecisionHint ph =
        (biasPartial ? (rng.nextU32(10u) < 8u) : (rng.nextU32(10u) < 5u)) ? PrecisionHint::Partial
                                                                          : PrecisionHint::Full;
    // Periodically inject a comparison feeding Select or later consumers.
    if ((k & 3u) == 2u && vecPool.size() >= 2u) {
      static constexpr std::array<BinaryKind, 6> kCmps = {
          BinaryKind::Eq, BinaryKind::Ne, BinaryKind::Gt,
          BinaryKind::Ge, BinaryKind::Lt, BinaryKind::Le};
      const ValueId a = vecPool[rng.nextU32(static_cast<u32>(vecPool.size()))];
      const ValueId b = vecPool[rng.nextU32(static_cast<u32>(vecPool.size()))];
      boolPool.push_back(emitInst(mod, bb, ValueType::boolTy(4u),
                                  BinaryOp{kCmps[rng.nextU32(6u)], a, b}, PrecisionHint::Full));
    }
    const ValueId v =
        emitRandomVec4Op(mod, bb, rng, vecPool, boolPool, allowHazard, kExact, kInexact, ph);
    vecPool.push_back(v);
  }
}

// --- Mode 0: Random typed PS 3.0 SSA IR ------------------------------------

IrModule buildMode0Module(const Dxmt9Fp16PpCommand& cmd, SplitMix64& rng) {
  const bool halfRt0 = (cmd.flags & 1u) != 0u;
  const bool mrt = (cmd.flags & 2u) != 0u;
  const bool halfRt1 = (cmd.flags & 4u) != 0u;
  const bool withDepth = (cmd.flags & 8u) != 0u;
  const u32 s0Mode = (cmd.aux >> 2u) % 3u;  // 0=halfSafe, 1=fusedTile, 2=plain
  const u32 s1Mode = (cmd.aux >> 4u) % 4u;  // 0=plain, 1=depth, 2=fetch4, 3=halfSafe
  const u32 topo = cmd.aux % 4u;
  const u32 opCount = std::clamp(cmd.op_count, 6u, 24u);

  IrModule mod = makeBasePsModule(cmd.seed ^ 0x10000ull, halfRt0, halfRt1, mrt, withDepth, s0Mode,
                                  s1Mode);
  const bool allowHazard = (cmd.flags & 16u) != 0u || withDepth || (rng.nextU32(3u) == 0u);
  const bool withDiscard = (rng.nextU32(6u) == 0u);

  auto addPrelude = [&](BasicBlock& bb, std::vector<ValueId>& vecPool,
                        std::vector<ValueId>& boolPool, ValueId& kExact, ValueId& kInexact,
                        ValueId& uv) {
    uv = emitInst(mod, bb, ValueType::f32Ty(4u), LoadInput{InputId{0u}}, PrecisionHint::Full);
    const ValueId c0 =
        emitInst(mod, bb, ValueType::f32Ty(4u), LoadInput{InputId{1u}}, PrecisionHint::Full);
    const ValueId c1 =
        emitInst(mod, bb, ValueType::f32Ty(4u), LoadInput{InputId{2u}}, PrecisionHint::Full);
    static constexpr std::array<float, 6> kExacts = {0.5f, 1.0f, 0.25f, 2.0f, -0.5f, 4.0f};
    const float ke = kExacts[rng.nextU32(static_cast<u32>(kExacts.size()))];
    kExact = emitInst(mod, bb, ValueType::f32Ty(4u), ConstFloat4{{ke, ke, ke, ke}},
                      PrecisionHint::Full);
    kInexact = emitInst(mod, bb, ValueType::f32Ty(4u),
                        ConstFloat4{{1.0f / 3.0f, 0.1f, 0.2f, 0.7f}}, PrecisionHint::Full);
    const ValueId tex0 = emitInst(mod, bb, ValueType::f32Ty(4u),
                                  SampleTex{SamplerId{0u}, SampleKind::Plain, uv},
                                  PrecisionHint::Partial);
    const SampleKind s1Kind = (s1Mode == 2u) ? SampleKind::Fetch4 : SampleKind::Plain;
    const ValueId tex1 = emitInst(mod, bb, ValueType::f32Ty(4u),
                                  SampleTex{SamplerId{1u}, s1Kind, uv}, PrecisionHint::Partial);
    vecPool.push_back(c0);
    vecPool.push_back(c1);
    vecPool.push_back(tex0);
    vecPool.push_back(tex1);
    // Guarantee a profitable _pp cluster exists on most modules.
    const ValueId p1 = emitInst(mod, bb, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Add, tex0, kExact}, PrecisionHint::Partial);
    const ValueId p2 = emitInst(mod, bb, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Mul, p1, tex0}, PrecisionHint::Partial);
    const ValueId p3 = emitInst(mod, bb, ValueType::f32Ty(4u),
                                UnaryOp{UnaryKind::Saturate, p2}, PrecisionHint::Partial);
    vecPool.push_back(p1);
    vecPool.push_back(p2);
    vecPool.push_back(p3);
    if (withDiscard) {
      ValueId discardSrc = c0;
      u8 discardLane = 0u;
      if (rng.nextBool()) {
        // Exercise lane-aware backward hazard closure: `.rgb` stays `_pp` while `.a` feeds Discard.
        const ValueId alphaOp = emitInst(mod, bb, ValueType::f32Ty(4u),
                                         BinaryOp{BinaryKind::Add, c1, kInexact},
                                         PrecisionHint::Full);
        discardSrc = emitInst(mod, bb, ValueType::f32Ty(4u), WriteMaskMerge{p3, alphaOp, 0x8u},
                              PrecisionHint::Full);
        vecPool.push_back(discardSrc);
        discardLane = 3u;
      }
      const ValueId dx = emitInst(mod, bb, ValueType::f32Ty(1u),
                                  ExtractLane{discardSrc, discardLane}, PrecisionHint::Full);
      const ValueId negTwo = emitInst(mod, bb, ValueType::f32Ty(1u), ConstFloat{-2.0f},
                                      PrecisionHint::Full);
      const ValueId dCond = emitInst(mod, bb, ValueType::boolTy(1u),
                                     BinaryOp{BinaryKind::Lt, dx, negTwo}, PrecisionHint::Full);
      (void)emitInst(mod, bb, ValueType::voidTy(), Discard{dCond}, PrecisionHint::Full);
    }
    (void)boolPool;
  };

  auto emitFinalStores = [&](BasicBlock& bb, const std::vector<ValueId>& vecPool) {
    const ValueId out0 = vecPool.back();
    if (withDepth) {
      const u32 depthOutIdx = static_cast<u32>(mod.outputs.size() - 1u);
      const ValueId dSrc = vecPool[vecPool.size() > 2u ? vecPool.size() - 2u : 0u];
      const ValueId ds =
          emitInst(mod, bb, ValueType::f32Ty(1u), ExtractLane{dSrc, 0u}, PrecisionHint::Full);
      (void)emitInst(mod, bb, ValueType::voidTy(), StoreOutput{OutputId{depthOutIdx}, ds},
                     PrecisionHint::Full);
    }
    emitColorStore(mod, bb, 0u, out0);
    if (mrt) {
      const ValueId out1 = vecPool[vecPool.size() / 2u];
      emitColorStore(mod, bb, 1u, out1);
    }
  };

  if (topo == 0u) {
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    std::vector<ValueId> vecPool, boolPool;
    ValueId kExact{}, kInexact{}, uv{};
    addPrelude(b0, vecPool, boolPool, kExact, kInexact, uv);
    emitCluster(mod, b0, rng, vecPool, boolPool, opCount, allowHazard, true, kExact, kInexact);
    // Optional post-hazard clamp barrier + trailing _pp cluster.
    if (allowHazard) {
      const ValueId sat = emitInst(mod, b0, ValueType::f32Ty(4u),
                                   UnaryOp{UnaryKind::Saturate, vecPool.back()},
                                   PrecisionHint::Partial);
      const ValueId t1 = emitInst(mod, b0, ValueType::f32Ty(4u),
                                  BinaryOp{BinaryKind::Add, sat, sat}, PrecisionHint::Partial);
      const ValueId t2 = emitInst(mod, b0, ValueType::f32Ty(4u),
                                  BinaryOp{BinaryKind::Mul, t1, sat}, PrecisionHint::Partial);
      vecPool.push_back(t2);
    }
    emitFinalStores(b0, vecPool);
    mod.blocks = {std::move(b0)};
    mod.structuredBody = {BlockNode{BlockId{0u}}};
  } else if (topo == 1u) {
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "then", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "else", {}, Return{}};
    BasicBlock b3{BlockId{3u}, "merge", {}, Return{}};
    std::vector<ValueId> vecPool, boolPool;
    ValueId kExact{}, kInexact{}, uv{};
    addPrelude(b0, vecPool, boolPool, kExact, kInexact, uv);
    const ValueId cx = emitInst(mod, b0, ValueType::f32Ty(1u), ExtractLane{vecPool[1], 0u},
                                PrecisionHint::Full);
    const ValueId z = emitInst(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.0f}, PrecisionHint::Full);
    const ValueId cond = emitInst(mod, b0, ValueType::boolTy(1u),
                                  BinaryOp{BinaryKind::Gt, cx, z}, PrecisionHint::Full);
    b0.terminator = CondBranch{cond, BlockId{1u}, BlockId{2u}};

    std::vector<ValueId> thenPool = vecPool, thenBools = boolPool;
    emitCluster(mod, b1, rng, thenPool, thenBools, std::max(3u, opCount / 2u), allowHazard, true,
                kExact, kInexact);
    b1.terminator = Branch{BlockId{3u}};

    std::vector<ValueId> elsePool = vecPool, elseBools = boolPool;
    emitCluster(mod, b2, rng, elsePool, elseBools, std::max(3u, opCount / 2u), allowHazard, true,
                kExact, kInexact);
    b2.terminator = Branch{BlockId{3u}};

    const ValueId phi = emitInst(mod, b3, ValueType::f32Ty(4u),
                                 Phi{{{BlockId{1u}, thenPool.back()},
                                      {BlockId{2u}, elsePool.back()}}},
                                 PrecisionHint::Partial);
    std::vector<ValueId> mergePool = vecPool;
    mergePool.push_back(phi);
    std::vector<ValueId> mergeBools;
    emitCluster(mod, b3, rng, mergePool, mergeBools, 3u, false, true, kExact, kInexact);
    emitFinalStores(b3, mergePool);
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2), std::move(b3)};
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {BlockNode{BlockId{2u}}}, BlockId{3u}},
        BlockNode{BlockId{3u}},
    };
  } else if (topo == 2u) {
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "outer_then", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "inner_then", {}, Return{}};
    BasicBlock b3{BlockId{3u}, "inner_else", {}, Return{}};
    BasicBlock b4{BlockId{4u}, "inner_merge", {}, Return{}};
    BasicBlock b5{BlockId{5u}, "outer_else", {}, Return{}};
    BasicBlock b6{BlockId{6u}, "outer_merge", {}, Return{}};
    std::vector<ValueId> vecPool, boolPool;
    ValueId kExact{}, kInexact{}, uv{};
    addPrelude(b0, vecPool, boolPool, kExact, kInexact, uv);
    const ValueId cx = emitInst(mod, b0, ValueType::f32Ty(1u), ExtractLane{vecPool[0], 0u},
                                PrecisionHint::Full);
    const ValueId cy = emitInst(mod, b0, ValueType::f32Ty(1u), ExtractLane{vecPool[1], 1u},
                                PrecisionHint::Full);
    const ValueId z = emitInst(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.0f}, PrecisionHint::Full);
    const ValueId cOuter = emitInst(mod, b0, ValueType::boolTy(1u),
                                    BinaryOp{BinaryKind::Gt, cx, z}, PrecisionHint::Full);
    const ValueId cInner = emitInst(mod, b0, ValueType::boolTy(1u),
                                    BinaryOp{BinaryKind::Ge, cy, z}, PrecisionHint::Full);
    b0.terminator = CondBranch{cOuter, BlockId{1u}, BlockId{5u}};
    b1.terminator = CondBranch{cInner, BlockId{2u}, BlockId{3u}};

    std::vector<ValueId> pIt = vecPool, bIt;
    emitCluster(mod, b2, rng, pIt, bIt, 4u, allowHazard, true, kExact, kInexact);
    b2.terminator = Branch{BlockId{4u}};

    std::vector<ValueId> pIe = vecPool, bIe;
    emitCluster(mod, b3, rng, pIe, bIe, 4u, false, true, kExact, kInexact);
    b3.terminator = Branch{BlockId{4u}};

    const ValueId inPhi = emitInst(mod, b4, ValueType::f32Ty(4u),
                                   Phi{{{BlockId{2u}, pIt.back()}, {BlockId{3u}, pIe.back()}}},
                                   PrecisionHint::Partial);
    b4.terminator = Branch{BlockId{6u}};

    std::vector<ValueId> pOe = vecPool, bOe;
    emitCluster(mod, b5, rng, pOe, bOe, 4u, allowHazard, true, kExact, kInexact);
    b5.terminator = Branch{BlockId{6u}};

    const ValueId outPhi = emitInst(mod, b6, ValueType::f32Ty(4u),
                                    Phi{{{BlockId{4u}, inPhi}, {BlockId{5u}, pOe.back()}}},
                                    PrecisionHint::Partial);
    std::vector<ValueId> pM = vecPool;
    pM.push_back(outPhi);
    emitFinalStores(b6, pM);
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2), std::move(b3),
                  std::move(b4), std::move(b5), std::move(b6)};
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        IfNode{BlockId{0u},
               cOuter,
               {BlockNode{BlockId{1u}},
                IfNode{BlockId{1u}, cInner, {BlockNode{BlockId{2u}}}, {BlockNode{BlockId{3u}}},
                       BlockId{4u}},
                BlockNode{BlockId{4u}}},
               {BlockNode{BlockId{5u}}},
               BlockId{6u}},
        BlockNode{BlockId{6u}},
    };
  } else {
    // Counted loop: 3 iterations with Phi counter (Int32) and Phi accumulator (Float32x4).
    BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
    BasicBlock b1{BlockId{1u}, "header", {}, Return{}};
    BasicBlock b2{BlockId{2u}, "body", {}, Return{}};
    BasicBlock b3{BlockId{3u}, "exit", {}, Return{}};
    std::vector<ValueId> vecPool, boolPool;
    ValueId kExact{}, kInexact{}, uv{};
    addPrelude(b0, vecPool, boolPool, kExact, kInexact, uv);
    const ValueId i0 = emitInst(mod, b0, ValueType::i32Ty(1u), ConstInt{0}, PrecisionHint::Full);
    const ValueId i1 = emitInst(mod, b0, ValueType::i32Ty(1u), ConstInt{1}, PrecisionHint::Full);
    const ValueId iLimit =
        emitInst(mod, b0, ValueType::i32Ty(1u), ConstInt{3}, PrecisionHint::Full);
    const ValueId accInit = vecPool.back();
    b0.terminator = Branch{BlockId{1u}};

    // Loop header Phis must come first; allocate placeholders and patch back-edges after body.
    const ValueId phiIdx = emitInst(mod, b1, ValueType::i32Ty(1u), Phi{}, PrecisionHint::Full);
    const ValueId phiAcc = emitInst(mod, b1, ValueType::f32Ty(4u), Phi{}, PrecisionHint::Partial);
    const ValueId loopCond = emitInst(mod, b1, ValueType::boolTy(1u),
                                      BinaryOp{BinaryKind::Lt, phiIdx, iLimit},
                                      PrecisionHint::Full);
    b1.terminator = CondBranch{loopCond, BlockId{2u}, BlockId{3u}};

    std::vector<ValueId> bodyPool = vecPool;
    bodyPool.push_back(phiAcc);
    std::vector<ValueId> bodyBools;
    emitCluster(mod, b2, rng, bodyPool, bodyBools, std::max(3u, opCount / 2u), false, true, kExact,
                kInexact);
    const ValueId nextIdx =
        emitInst(mod, b2, ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, phiIdx, i1},
                 PrecisionHint::Full);
    b2.terminator = Branch{BlockId{1u}};

    std::get<Phi>(mod.instructions[phiIdx.id].payload).incoming = {
        {BlockId{0u}, i0}, {BlockId{2u}, nextIdx}};
    std::get<Phi>(mod.instructions[phiAcc.id].payload).incoming = {
        {BlockId{0u}, accInit}, {BlockId{2u}, bodyPool.back()}};

    std::vector<ValueId> exitPool = vecPool;
    exitPool.push_back(phiAcc);
    emitFinalStores(b3, exitPool);

    mod.blocks = {std::move(b0), std::move(b1), std::move(b2), std::move(b3)};
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        LoopNode{BlockId{1u}, loopCond, {BlockNode{BlockId{2u}}}, BlockId{2u}, BlockId{3u}},
        BlockNode{BlockId{3u}},
    };
  }
  return mod;
}

// --- Mode 1: splitHeavyCondBlocks joinBb Phi + _pp cluster -----------------

struct Mode1Build {
  IrModule mod;
  u32 joinBbId = kInvalidId;
  ValueId joinPhi{};
  bool splitOk = false;
};

Mode1Build buildMode1Module(const Dxmt9Fp16PpCommand& cmd, SplitMix64& rng) {
  Mode1Build out{};
  const bool halfRt0 = (cmd.flags & 1u) != 0u;
  const bool halfSafe = (cmd.flags & 2u) != 0u;
  const bool withElse = (cmd.flags & 4u) != 0u;
  IrModule mod = makeBasePsModule(cmd.seed ^ 0x20000ull, halfRt0, false, false, false,
                                  halfSafe ? 0u : 2u, 0u);
  BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
  BasicBlock b1{BlockId{1u}, "then", {}, Return{}};
  BasicBlock b2{BlockId{2u}, "merge", {}, Return{}};
  BasicBlock bElse{BlockId{3u}, "else", {}, Return{}};

  const ValueId uv = emitInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  const ValueId x4 = emitInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}});
  const ValueId c4 = emitInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{2u}});
  const ValueId cx = emitInst(mod, b0, ValueType::f32Ty(1u), ExtractLane{c4, 0u});
  const ValueId zero = emitInst(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.0f});
  const ValueId cond = emitInst(mod, b0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, cx, zero});
  b0.terminator = CondBranch{cond, BlockId{1u}, withElse ? BlockId{3u} : BlockId{2u}};

  const u32 heavyPairs = std::clamp(cmd.op_count, 140u, 170u);
  ValueId acc = x4;
  for (u32 k = 0u; k < heavyPairs; ++k) {
    const UnaryKind uOp = rng.nextBool() ? UnaryKind::Sin : UnaryKind::Cos;
    const BinaryKind bOp = rng.nextBool() ? BinaryKind::Add : BinaryKind::Mul;
    const ValueId s = emitInst(mod, b1, ValueType::f32Ty(4u), UnaryOp{uOp, acc});
    acc = emitInst(mod, b1, ValueType::f32Ty(4u), BinaryOp{bOp, s, x4});
  }
  b1.terminator = Branch{BlockId{2u}};

  ValueId altVal = x4;
  if (withElse) {
    altVal = emitInst(mod, bElse, ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, uv, x4});
    bElse.terminator = Branch{BlockId{2u}};
  }
  const ValueId mPhi = emitInst(mod, b2, ValueType::f32Ty(4u),
                                Phi{{{BlockId{1u}, acc},
                                     {withElse ? BlockId{3u} : BlockId{0u}, altVal}}});
  emitColorStore(mod, b2, 0u, mPhi);
  b2.terminator = Return{};

  if (withElse) {
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2), std::move(bElse)};
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {BlockNode{BlockId{3u}}}, BlockId{2u}},
        BlockNode{BlockId{2u}},
    };
  } else {
    mod.blocks = {std::move(b0), std::move(b1), std::move(b2)};
    mod.structuredBody = {
        BlockNode{BlockId{0u}},
        IfNode{BlockId{0u}, cond, {BlockNode{BlockId{1u}}}, {}, BlockId{2u}},
        BlockNode{BlockId{2u}},
    };
  }

  const IrOptStats optStats = optimizeSsaIr(mod);
  if (optStats.heavyBranchesSplit == 0u) {
    out.mod = std::move(mod);
    return out;
  }

  // Locate joinBb via structuredBody (any BlockNode other than entry=0 and merge=2 that defines a Phi).
  for (const auto& node : mod.structuredBody) {
    if (const auto* bn = std::get_if<BlockNode>(&node)) {
      const u32 bid = bn->block.id;
      if (bid != 0u && bid != 2u && bid < mod.blocks.size()) {
        for (u32 id : mod.blocks[bid].instIndices) {
          if (!mod.instructions[id].dead &&
              std::holds_alternative<Phi>(mod.instructions[id].payload)) {
            out.joinBbId = bid;
            out.joinPhi = ValueId{id};
            break;
          }
        }
        if (out.joinPhi.valid()) break;
      }
    }
  }
  // Also search nested IfNode bodies when `withElse` wraps the split.
  if (!out.joinPhi.valid()) {
    auto findJoin = [&](auto& self, const std::vector<StructuredNode>& nodes) -> void {
      for (const auto& node : nodes) {
        if (out.joinPhi.valid()) return;
        if (const auto* bn = std::get_if<BlockNode>(&node)) {
          const u32 bid = bn->block.id;
          if (bid >= 3u && bid < mod.blocks.size()) {
            for (u32 id : mod.blocks[bid].instIndices) {
              if (!mod.instructions[id].dead &&
                  std::holds_alternative<Phi>(mod.instructions[id].payload)) {
                out.joinBbId = bid;
                out.joinPhi = ValueId{id};
                return;
              }
            }
          }
        } else if (const auto* ifn = std::get_if<IfNode>(&node)) {
          self(self, ifn->thenBody);
          self(self, ifn->elseBody);
        }
      }
    };
    findJoin(findJoin, mod.structuredBody);
  }

  if (!out.joinPhi.valid()) {
    out.mod = std::move(mod);
    return out;
  }

  // Pick the unique successor block of joinBb's CondBranch (then1Bb) that feeds mergeBb.
  u32 then1BbId = kInvalidId;
  if (const auto* cbr = std::get_if<CondBranch>(&mod.blocks[out.joinBbId].terminator)) {
    then1BbId = cbr->thenBlock.id;
  }
  if (then1BbId >= mod.blocks.size()) {
    out.mod = std::move(mod);
    return out;
  }

  // Append a randomized profitable _pp cluster consuming joinPhi in then1Bb.
  const ValueId pp1 = emitInst(mod, mod.blocks[then1BbId], ValueType::f32Ty(4u),
                               BinaryOp{BinaryKind::Add, out.joinPhi, out.joinPhi},
                               PrecisionHint::Partial);
  const ValueId pp2 = emitInst(mod, mod.blocks[then1BbId], ValueType::f32Ty(4u),
                               BinaryOp{BinaryKind::Mul, pp1, out.joinPhi}, PrecisionHint::Partial);
  const ValueId pp3 = emitInst(mod, mod.blocks[then1BbId], ValueType::f32Ty(4u),
                               UnaryOp{UnaryKind::Saturate, pp2}, PrecisionHint::Partial);
  const ValueId pp4 = emitInst(mod, mod.blocks[then1BbId], ValueType::f32Ty(4u),
                               BinaryOp{BinaryKind::Sub, pp3, pp1}, PrecisionHint::Partial);
  for (u32 id : mod.blocks[2u].instIndices) {
    if (auto* mp = std::get_if<Phi>(&mod.instructions[id].payload)) {
      for (auto& [pred, val] : mp->incoming) {
        if (pred.id == then1BbId) val = pp4;
      }
    }
  }
  out.mod = std::move(mod);
  out.splitOk = true;
  return out;
}

// --- Mode 2: End-to-end generative D3DBC (ps_2_0 / ps_3_0) -----------------

u32 encRegType(u32 regType) noexcept {
  return ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11);
}
u32 verTokPs(u32 major, u32 minor) noexcept {
  return (0xffffu << 16) | ((major & 0xffu) << 8) | (minor & 0xffu);
}
u32 opTokPs(u32 opcode, u32 operandCount, u32 controls = 0u) noexcept {
  return (opcode & 0xffffu) | ((operandCount & 0xfu) << 24) | ((controls & 0xffu) << 16);
}
u32 dstTokPs(u32 regType, u32 index, u32 writeMask = 0xfu, u32 modifier = 0u) noexcept {
  return (1u << 31) | encRegType(regType) | ((modifier & 0xfu) << 20) |
         ((writeMask & 0xfu) << 16) | (index & 0x7ffu);
}
u32 srcTokPs(u32 regType, u32 index, u32 swizzle = 0xe4u, u32 modifier = 0u) noexcept {
  return (1u << 31) | encRegType(regType) | ((modifier & 0xfu) << 24) |
         ((swizzle & 0xffu) << 16) | (index & 0x7ffu);
}
u32 dclTokPs(u32 usage, u32 usageIndex, bool sampler = false, u32 texType = 2u) noexcept {
  if (sampler) return (1u << 31) | (texType << 27);
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16);
}
void pushDefPs(std::vector<u32>& w, u32 idx, float x, float y, float z, float ww) {
  w.push_back(opTokPs(kD3DSIO_DEF, 5u));
  w.push_back(dstTokPs(kD3DSPR_CONST, idx));
  w.push_back(std::bit_cast<u32>(x));
  w.push_back(std::bit_cast<u32>(y));
  w.push_back(std::bit_cast<u32>(z));
  w.push_back(std::bit_cast<u32>(ww));
}

struct Mode2Build {
  ShaderRef ref{};
  ShaderSourceContext ctx{};
};

Mode2Build buildMode2D3dbc(const Dxmt9Fp16PpCommand& cmd, SplitMix64& rng) {
  const bool ps3 = (cmd.aux & 1u) != 0u;
  const bool withHazard = (cmd.flags & 1u) != 0u;
  const bool withTexKill = (cmd.flags & 2u) != 0u;
  const bool withIf = ps3 && (cmd.flags & 4u) != 0u;
  const bool withMrt = (cmd.flags & 8u) != 0u;
  const bool withDepth = (cmd.flags & 16u) != 0u;

  std::vector<u32> w;
  w.push_back(verTokPs(ps3 ? 3u : 2u, 0u));

  // DCL inputs: in PS 2.0 texcoords live in TEXTURE (t0) and color in INPUT (v0);
  // in PS 3.0 both live in INPUT (v0=texcoord, v1=color).
  if (ps3) {
    w.push_back(opTokPs(kD3DSIO_DCL, 2u));
    w.push_back(dclTokPs(5u, 0u));
    w.push_back(dstTokPs(kD3DSPR_INPUT, 0u));
    w.push_back(opTokPs(kD3DSIO_DCL, 2u));
    w.push_back(dclTokPs(10u, 0u));
    w.push_back(dstTokPs(kD3DSPR_INPUT, 1u));
  } else {
    w.push_back(opTokPs(kD3DSIO_DCL, 2u));
    w.push_back(dclTokPs(5u, 0u));
    w.push_back(dstTokPs(kD3DSPR_TEXTURE, 0u));
    w.push_back(opTokPs(kD3DSIO_DCL, 2u));
    w.push_back(dclTokPs(10u, 0u));
    w.push_back(dstTokPs(kD3DSPR_INPUT, 0u));
  }
  w.push_back(opTokPs(kD3DSIO_DCL, 2u));
  w.push_back(dclTokPs(0u, 0u, true, 2u));
  w.push_back(dstTokPs(kD3DSPR_SAMPLER, 0u));
  w.push_back(opTokPs(kD3DSIO_DCL, 2u));
  w.push_back(dclTokPs(0u, 0u, true, 2u));
  w.push_back(dstTokPs(kD3DSPR_SAMPLER, 1u));

  // Exact & inexact FP16 constants.
  pushDefPs(w, 0u, 0.5f, 1.0f, 0.25f, 2.0f);
  pushDefPs(w, 1u, 1.0f / 3.0f, 0.1f, 0.7f, 0.2f);
  if (withIf) {
    w.push_back(opTokPs(kD3DSIO_DEFB, 2u));
    w.push_back(dstTokPs(kD3DSPR_CONSTBOOL, 0u));
    w.push_back(1u);
  }

  const u32 uvType = ps3 ? kD3DSPR_INPUT : kD3DSPR_TEXTURE;
  const u32 colType = kD3DSPR_INPUT;
  const u32 colIdx = ps3 ? 1u : 0u;

  // texld r0_pp, uv, s0 / texld r1_pp, uv, s1
  w.push_back(opTokPs(kD3DSIO_TEX, 3u));
  w.push_back(dstTokPs(kD3DSPR_TEMP, 0u, 0xfu, 2u));  // _pp
  w.push_back(srcTokPs(uvType, 0u));
  w.push_back(srcTokPs(kD3DSPR_SAMPLER, 0u));

  w.push_back(opTokPs(kD3DSIO_TEX, 3u));
  w.push_back(dstTokPs(kD3DSPR_TEMP, 1u, 0xfu, 2u));  // _pp
  w.push_back(srcTokPs(uvType, 0u));
  w.push_back(srcTokPs(kD3DSPR_SAMPLER, 1u));

  if (withTexKill) {
    w.push_back(opTokPs(kD3DSIO_TEXKILL, 1u));
    w.push_back(dstTokPs(kD3DSPR_TEMP, 0u));
  }

  // Guaranteed profitable _pp cluster seed: r2_pp = sat_pp(r0 * c0 + r1).
  w.push_back(opTokPs(kD3DSIO_MAD, 4u));
  w.push_back(dstTokPs(kD3DSPR_TEMP, 2u, 0xfu, 3u));  // _pp_sat
  w.push_back(srcTokPs(kD3DSPR_TEMP, 0u));
  w.push_back(srcTokPs(kD3DSPR_CONST, 0u));
  w.push_back(srcTokPs(kD3DSPR_TEMP, 1u));

  w.push_back(opTokPs(kD3DSIO_ADD, 3u));
  w.push_back(dstTokPs(kD3DSPR_TEMP, 3u, 0xfu, 2u));
  w.push_back(srcTokPs(kD3DSPR_TEMP, 2u));
  w.push_back(srcTokPs(kD3DSPR_TEMP, 0u));

  w.push_back(opTokPs(kD3DSIO_MUL, 3u));
  w.push_back(dstTokPs(kD3DSPR_TEMP, 2u, 0xfu, 2u));
  w.push_back(srcTokPs(kD3DSPR_TEMP, 3u));
  w.push_back(srcTokPs(kD3DSPR_CONST, 0u));

  // Occasionally isolate `.rgb` `_pp` ops from a full-precision `.w` alpha write
  // so `alphaTestActive` exercises lane-aware `WriteMaskMerge(..., 0x8)` isolation.
  if (rng.nextBool()) {
    w.push_back(opTokPs(kD3DSIO_ADD, 3u));
    w.push_back(dstTokPs(kD3DSPR_TEMP, 2u, 0x7u, 2u));
    w.push_back(srcTokPs(kD3DSPR_TEMP, 2u));
    w.push_back(srcTokPs(kD3DSPR_TEMP, 0u));
    w.push_back(opTokPs(kD3DSIO_MOV, 2u));
    w.push_back(dstTokPs(kD3DSPR_TEMP, 2u, 0x8u, 0u));
    w.push_back(srcTokPs(kD3DSPR_TEMP, 1u));
  }

  auto emitRandAlu = [&](bool insideIf) {
    const u32 ops = std::clamp(cmd.op_count, 4u, 14u) / (insideIf ? 2u : 1u);
    static constexpr std::array<u32, 13> kBinOrUn = {
        kD3DSIO_ADD, kD3DSIO_SUB, kD3DSIO_MUL, kD3DSIO_MAD, kD3DSIO_DP3,
        kD3DSIO_DP4, kD3DSIO_LRP, kD3DSIO_MIN, kD3DSIO_MAX, kD3DSIO_MOV,
        kD3DSIO_SLT, kD3DSIO_SGE, kD3DSIO_CMP};
    for (u32 k = 0u; k < ops; ++k) {
      const u32 opc = kBinOrUn[rng.nextU32(static_cast<u32>(kBinOrUn.size()))];
      const u32 dstIdx = rng.nextU32(4u);
      const u32 dstMod = rng.nextU32(4u);  // 0, 1=_sat, 2=_pp, 3=_pp_sat
      const u32 sA = rng.nextU32(4u);
      const u32 sB = rng.nextU32(4u);
      if (opc == kD3DSIO_MOV) {
        w.push_back(opTokPs(opc, 2u));
        w.push_back(dstTokPs(kD3DSPR_TEMP, dstIdx, 0xfu, dstMod));
        w.push_back(srcTokPs(kD3DSPR_TEMP, sA));
      } else if (opc == kD3DSIO_MAD || opc == kD3DSIO_LRP || opc == kD3DSIO_CMP) {
        w.push_back(opTokPs(opc, 4u));
        w.push_back(dstTokPs(kD3DSPR_TEMP, dstIdx, 0xfu, dstMod));
        w.push_back(srcTokPs(kD3DSPR_TEMP, sA));
        w.push_back(srcTokPs(rng.nextBool() ? kD3DSPR_CONST : kD3DSPR_TEMP,
                             rng.nextBool() ? 0u : sB));
        w.push_back(srcTokPs(kD3DSPR_TEMP, rng.nextU32(4u)));
      } else {
        w.push_back(opTokPs(opc, 3u));
        w.push_back(dstTokPs(kD3DSPR_TEMP, dstIdx, 0xfu, dstMod));
        w.push_back(srcTokPs(kD3DSPR_TEMP, sA));
        w.push_back(srcTokPs(rng.nextBool() ? kD3DSPR_CONST : kD3DSPR_TEMP,
                             rng.nextBool() ? 1u : sB));
      }
    }
  };

  if (withIf) {
    w.push_back(opTokPs(kD3DSIO_IF, 1u));
    w.push_back(srcTokPs(kD3DSPR_CONSTBOOL, 0u));
    emitRandAlu(true);
    w.push_back(opTokPs(kD3DSIO_ELSE, 0u));
    w.push_back(opTokPs(kD3DSIO_ADD, 3u));
    w.push_back(dstTokPs(kD3DSPR_TEMP, 2u, 0xfu, 2u));
    w.push_back(srcTokPs(kD3DSPR_TEMP, 0u));
    w.push_back(srcTokPs(colType, colIdx));
    w.push_back(opTokPs(kD3DSIO_ENDIF, 0u));
  } else {
    emitRandAlu(false);
  }

  if (withHazard) {
    static constexpr std::array<u32, 6> kSfu = {
        kD3DSIO_RCP, kD3DSIO_RSQ, kD3DSIO_EXP, kD3DSIO_LOG, kD3DSIO_POW, kD3DSIO_FRC};
    const u32 sop = kSfu[rng.nextU32(static_cast<u32>(kSfu.size()))];
    if (sop == kD3DSIO_POW) {
      w.push_back(opTokPs(sop, 3u));
      w.push_back(dstTokPs(kD3DSPR_TEMP, 3u, 0xfu, 2u));
      w.push_back(srcTokPs(kD3DSPR_TEMP, 2u, 0x00u));
      w.push_back(srcTokPs(kD3DSPR_CONST, 0u, 0x00u));
    } else {
      w.push_back(opTokPs(sop, 2u));
      w.push_back(dstTokPs(kD3DSPR_TEMP, 3u, 0xfu, 2u));
      w.push_back(srcTokPs(kD3DSPR_TEMP, 2u, 0x00u));
    }
    if (withDepth) {
      w.push_back(opTokPs(kD3DSIO_MOV, 2u));
      w.push_back(dstTokPs(kD3DSPR_DEPTHOUT, 0u, 0x1u));
      w.push_back(srcTokPs(kD3DSPR_TEMP, 3u, 0x00u));
    }
  } else if (withDepth) {
    w.push_back(opTokPs(kD3DSIO_MOV, 2u));
    w.push_back(dstTokPs(kD3DSPR_DEPTHOUT, 0u, 0x1u));
    w.push_back(srcTokPs(kD3DSPR_TEMP, 1u, 0x00u));
  }

  // Final color output(s)
  w.push_back(opTokPs(kD3DSIO_MOV, 2u));
  w.push_back(dstTokPs(kD3DSPR_COLOROUT, 0u, 0xfu, 2u));
  w.push_back(srcTokPs(kD3DSPR_TEMP, 2u));
  if (withMrt) {
    w.push_back(opTokPs(kD3DSIO_MOV, 2u));
    w.push_back(dstTokPs(kD3DSPR_COLOROUT, 1u, 0xfu, 2u));
    w.push_back(srcTokPs(kD3DSPR_TEMP, 3u));
  }
  w.push_back(kD3DSIO_END);

  Mode2Build out{};
  ShaderBytecode code{};
  const auto* first = reinterpret_cast<const u8*>(w.data());
  const auto* last = reinterpret_cast<const u8*>(w.data() + w.size());
  code.bytes.assign(first, last);
  code.hash = cmd.seed ^ 0x30000ull;
  out.ref = ShaderRef::makeBytecode(code.hash, std::move(code));

  ShaderSourceContext ctx{};
  ctx.textures[0] = true;
  ctx.textureTypes[0] = TextureType::TwoD;
  ctx.textures[1] = true;
  ctx.textureTypes[1] = TextureType::TwoD;
  ctx.vsOutLayout = shaders::fullVSOutLayout();
  ctx.enablePartialPrecisionFp16 = true;
  ctx.fogActive = rng.nextBool();
  ctx.alphaTestActive = rng.nextBool();
  ctx.halfColorOutputMask =
      static_cast<u8>((rng.nextBool() ? 1u : 0u) | (withMrt && rng.nextBool() ? 2u : 0u));
  ctx.x8AlphaOneTextureMask = rng.nextU32(4u);
  const u32 s1Roll = rng.nextU32(4u);
  if (s1Roll == 1u) {
    ctx.sampledDepthTextureMask = 2u;
  } else if (s1Roll == 2u) {
    ctx.fetch4SamplerMask = 2u;
  }
  // Keep halfSampleSafeMask strictly disjoint from depth/shadow/fetch4/fusedTile.
  u16 rawSafe = static_cast<u16>(rng.nextU32(4u) | 1u);
  rawSafe &= static_cast<u16>(~(ctx.sampledDepthTextureMask | ctx.shadowCompareMask |
                                ctx.fetch4SamplerMask));
  if (rng.nextU32(3u) == 0u) {
    ctx.fusedTileInputSamplers[0] = 0u;
    ctx.fusedTileLogicalSlots[0] = 0u;
    rawSafe &= static_cast<u16>(~1u);
  }
  ctx.halfSampleSafeMask = rawSafe;
  ctx.pixelShader = out.ref;
  out.ctx = std::move(ctx);
  return out;
}

// --- Mode 3: Adversarial FP16 cast-churn & cost-boundary generator ---------

IrModule buildMode3Module(const Dxmt9Fp16PpCommand& cmd, SplitMix64& rng) {
  const bool halfRt0 = (cmd.flags & 1u) != 0u;
  const bool mrt = (cmd.flags & 2u) != 0u;
  const bool halfRt1 = (cmd.flags & 4u) != 0u;
  const bool fusedTile = (cmd.flags & 8u) != 0u;
  IrModule mod = makeBasePsModule(cmd.seed ^ 0x40000ull, halfRt0, halfRt1, mrt, false,
                                  fusedTile ? 1u : 0u, 0u);

  BasicBlock b0{BlockId{0u}, "entry", {}, Return{}};
  BasicBlock b1{BlockId{1u}, "left", {}, Return{}};
  BasicBlock b2{BlockId{2u}, "right", {}, Return{}};
  BasicBlock b3{BlockId{3u}, "merge", {}, Return{}};

  const ValueId uv = emitInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{0u}});
  const ValueId c0 = emitInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{1u}});
  const ValueId c1 = emitInst(mod, b0, ValueType::f32Ty(4u), LoadInput{InputId{2u}});
  const ValueId kShared =
      emitInst(mod, b0, ValueType::f32Ty(4u), ConstFloat4{{0.5f, 0.5f, 0.5f, 0.5f}});
  const ValueId kShared2 =
      emitInst(mod, b0, ValueType::f32Ty(4u), ConstFloat4{{0.25f, 0.25f, 0.25f, 0.25f}});
  const ValueId tex0 = emitInst(mod, b0, ValueType::f32Ty(4u),
                                SampleTex{SamplerId{0u}, SampleKind::Plain, uv},
                                PrecisionHint::Partial);
  // Fan tex0 to BOTH a Full hazard sink and a _pp ALU chain.
  const ValueId hzSink = emitInst(mod, b0, ValueType::f32Ty(4u), UnaryOp{UnaryKind::Sin, tex0});

  // Interleaved _pp / Full diamonds sharing kShared & kShared2.
  const u32 diamonds = std::clamp(cmd.op_count / 4u, 2u, 6u);
  ValueId ppCur = tex0;
  ValueId fullCur = c0;
  for (u32 d = 0u; d < diamonds; ++d) {
    const ValueId pA = emitInst(mod, b0, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Add, ppCur, kShared}, PrecisionHint::Partial);
    const ValueId pB = emitInst(mod, b0, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Mul, pA, kShared2}, PrecisionHint::Partial);
    const ValueId fA = emitInst(mod, b0, ValueType::f32Ty(4u),
                                BinaryOp{BinaryKind::Add, fullCur, kShared}, PrecisionHint::Full);
    // Mixed comparison (_pp vs Full).
    const ValueId mCmp = emitInst(mod, b0, ValueType::boolTy(4u),
                                  BinaryOp{rng.nextBool() ? BinaryKind::Gt : BinaryKind::Lt, pB,
                                           fA},
                                  PrecisionHint::Full);
    const ValueId ppCmp = emitInst(mod, b0, ValueType::boolTy(4u),
                                   BinaryOp{BinaryKind::Ge, pA, pB}, PrecisionHint::Full);
    ppCur = emitInst(mod, b0, ValueType::f32Ty(4u),
                     TernaryOp{TernaryKind::Select, rng.nextBool() ? mCmp : ppCmp, pB, pA},
                     PrecisionHint::Partial);
    fullCur = emitInst(mod, b0, ValueType::f32Ty(4u),
                       BinaryOp{BinaryKind::Sub, fA, ppCur}, PrecisionHint::Full);
  }

  const ValueId cx = emitInst(mod, b0, ValueType::f32Ty(1u), ExtractLane{c1, 0u});
  const ValueId z = emitInst(mod, b0, ValueType::f32Ty(1u), ConstFloat{0.0f});
  const ValueId brCond =
      emitInst(mod, b0, ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, cx, z});
  b0.terminator = CondBranch{brCond, BlockId{1u}, BlockId{2u}};

  const ValueId l1 = emitInst(mod, b1, ValueType::f32Ty(4u),
                              BinaryOp{BinaryKind::Mul, ppCur, kShared}, PrecisionHint::Partial);
  const ValueId l2 = emitInst(mod, b1, ValueType::f32Ty(4u),
                              UnaryOp{UnaryKind::Saturate, l1}, PrecisionHint::Partial);
  b1.terminator = Branch{BlockId{3u}};

  const ValueId r1 = emitInst(mod, b2, ValueType::f32Ty(4u),
                              BinaryOp{BinaryKind::Add, ppCur, hzSink}, PrecisionHint::Partial);
  const ValueId r2 = emitInst(mod, b2, ValueType::f32Ty(4u),
                              BinaryOp{BinaryKind::Min, r1, fullCur}, PrecisionHint::Partial);
  b2.terminator = Branch{BlockId{3u}};

  const ValueId phi = emitInst(mod, b3, ValueType::f32Ty(4u),
                               Phi{{{BlockId{1u}, l2}, {BlockId{2u}, r2}}},
                               PrecisionHint::Partial);
  emitColorStore(mod, b3, 0u, phi);
  if (mrt) {
    emitColorStore(mod, b3, 1u, fullCur);
  }
  b3.terminator = Return{};

  mod.blocks = {std::move(b0), std::move(b1), std::move(b2), std::move(b3)};
  mod.structuredBody = {
      BlockNode{BlockId{0u}},
      IfNode{BlockId{0u}, brCond, {BlockNode{BlockId{1u}}}, {BlockNode{BlockId{2u}}}, BlockId{3u}},
      BlockNode{BlockId{3u}},
  };
  return mod;
}

}  // namespace

extern "C" Dxmt9Fp16PpResult dxmt9_ephyra_fp16_pp_certified(const Dxmt9Fp16PpCommand* commands,
                                                            size_t count) {
  Dxmt9Fp16PpResult res{};
  if (!commands && count != 0u) {
    res.error = 1u;
    return res;
  }

  auto fail = [&](u32 code, size_t step, const Dxmt9Fp16PpCommand& cmd, const char* msg) {
    std::fprintf(stderr,
                 "fp16_pp_certified FAIL code=%u step=%zu mode=%u op_count=%u flags=0x%x aux=%u "
                 "seed=%llu msg=%s\n",
                 code, step, cmd.mode, cmd.op_count, cmd.flags, cmd.aux,
                 static_cast<unsigned long long>(cmd.seed), msg ? msg : "");
    res.error = code;
    res.failed_step = static_cast<u32>(step);
    return res;
  };

  std::lock_guard<std::mutex> lock(gValidatorMutex);
  if (!ensureValidatorsLocked()) {
    Dxmt9Fp16PpCommand dummy{};
    return fail(17u, 0u, dummy, "failed to start Lean MSL or AIR validator binary");
  }

  for (size_t i = 0u; i < count; ++i) {
    const auto& cmd = commands[i];
    if (cmd.mode > 3u) {
      return fail(1u, i, cmd, "invalid mode");
    }
    ++res.cases_checked;
    SplitMix64 rng(cmd.seed ^ (static_cast<u64>(i + 1u) * 0x9e3779b97f4a7c15ull));

    IrModule mod;
    u32 joinBbId = kInvalidId;
    ValueId joinPhi{};
    bool checkSplitJoin = false;
    bool runVm = false;
    bool isMode2 = false;

    if (cmd.mode == 0u) {
      mod = buildMode0Module(cmd, rng);
      runVm = true;
    } else if (cmd.mode == 1u) {
      auto built = buildMode1Module(cmd, rng);
      mod = std::move(built.mod);
      joinBbId = built.joinBbId;
      joinPhi = built.joinPhi;
      checkSplitJoin = built.splitOk;
    } else if (cmd.mode == 2u) {
      isMode2 = true;
      auto built = buildMode2D3dbc(cmd, rng);
      const auto dec =
          dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(built.ref, false, built.ctx);
      if (dec.instructions.empty()) {
        return fail(2u, i, cmd, "D3DBC decode returned empty instructions");
      }
      mod = lowerD3dbcToSsaIr(dec, /*strictFloatEmulation=*/false);
      (void)optimizeSsaIr(mod);
      AbiTranslationTrace abiTrace{};
      lowerRuntimeAbiWithTrace(mod, &dec, built.ctx, abiTrace, /*fastMath=*/true);
      const auto abiVerdict = gMslValidator.validateAbiTrace(abiTrace.abiTraceV1Text);
      if (!abiVerdict.valid) {
        return fail(15u, i, cmd, abiVerdict.reason.c_str());
      }
      ++res.abi_lean_certified;
    } else {
      mod = buildMode3Module(cmd, rng);
      runVm = true;
    }

    if (const auto preVr = verifyIr(mod); !preVr.has_value()) {
      return fail(2u, i, cmd, preVr.error().message.c_str());
    }

    // Oracle 1: Strict-mode soundness + Lean PP_TRACE_V1.
    {
      IrModule strictCopy = mod;
      PpTranslationTrace strictTrace{};
      const auto strictRes =
          narrowPartialPrecisionFp16(strictCopy, true, /*fastMath=*/false, &strictTrace);
      if (strictRes.changed || strictRes.narrowedInsts != 0u || strictRes.insertedCasts != 0u) {
        return fail(3u, i, cmd, "strict mode modified IR");
      }
      if (!verifyIr(strictCopy).has_value()) {
        return fail(3u, i, cmd, "strict mode post-IR invalid");
      }
      const auto strictVerdict = gMslValidator.validatePpTrace(strictTrace.ppTraceV1Text);
      if (!strictVerdict.valid) {
        return fail(3u, i, cmd, strictVerdict.reason.c_str());
      }
      ++res.strict_mode_checks;
    }

    // Save preIr for VM differential and post-IR structural checks.
    const IrModule preIr = mod;
    PpTranslationTrace ppTrace{};
    const auto ppRes = narrowPartialPrecisionFp16(mod, true, /*fastMath=*/true, &ppTrace);
    if (isMode2) ++res.d3dbc_pp_lowered;
    if (ppRes.changed) ++res.modules_narrowed;
    if (checkSplitJoin && ppRes.changed) ++res.split_cond_narrowed;

    // Oracle 2: Post-IR verification + structural / cast invariants + cost-churn metrics.
    if (const auto postVr = verifyIr(mod); !postVr.has_value()) {
      return fail(4u, i, cmd, postVr.error().message.c_str());
    }
    const auto inv = checkPostIrInvariants(preIr, mod, ppRes);
    if (!inv.ok) {
      return fail(7u, i, cmd, inv.reason);
    }
    res.total_narrowed_insts += ppRes.narrowedInsts;
    res.total_inserted_casts += ppRes.insertedCasts;
    res.total_narrowed_alu_ops += inv.narrowedAluOps;
    if (inv.narrowedAluOps > 0u) {
      if (ppRes.insertedCasts > res.max_inserted_casts) {
        res.max_inserted_casts = ppRes.insertedCasts;
      }
      const u64 ratioX100 = (static_cast<u64>(ppRes.insertedCasts) * 100ull) / inv.narrowedAluOps;
      if (ratioX100 > res.max_cast_to_alu_x100) {
        res.max_cast_to_alu_x100 = ratioX100;
        res.worst_cost_seed = cmd.seed;
      }
      if (ppRes.insertedCasts > inv.narrowedAluOps) {
        ++res.casts_exceeded_alu_count;
      }
    }

    // Oracle 3: Lean PP_TRACE_V1 certificate + live negative tamper control.
    const auto ppVerdict = gMslValidator.validatePpTrace(ppTrace.ppTraceV1Text);
    if (!ppVerdict.valid) {
      return fail(5u, i, cmd, ppVerdict.reason.c_str());
    }
    ++res.pp_lean_certified;
    if (ppRes.changed && (res.pp_negative_rejected == 0u || (i & 15u) == 0u)) {
      std::string tampered = ppTrace.ppTraceV1Text;
      const size_t pos = tampered.find("MODE fastMath\n");
      if (pos == std::string::npos) {
        return fail(6u, i, cmd, "MODE fastMath header missing from PP_TRACE_V1");
      }
      tampered.replace(pos, 14u, "MODE strict\n");
      const auto negVerdict = gMslValidator.validatePpTrace(tampered);
      if (negVerdict.valid) {
        return fail(6u, i, cmd, "tampered MODE strict PP_TRACE_V1 was accepted");
      }
      ++res.pp_negative_rejected;
    }

    // Differential FP16-aware IR VM checks (Modes 0 & 3).
    if (runVm) {
      static constexpr std::array<EvalInputs, 3> kNormalInputs = {
          EvalInputs{
              .inputs = {{{0.25f, 0.75f, 0.5f, 1.0f},
                          {0.5f, -0.25f, 0.75f, 1.0f},
                          {0.125f, 0.625f, -0.5f, 0.875f}}},
              .consts = {{{0.5f, 1.0f, 0.25f, 0.75f},
                          {1.0f, 0.5f, 0.25f, 1.0f},
                          {-0.5f, 0.5f, 1.0f, 0.25f},
                          {0.75f, 0.25f, 0.5f, 1.0f}}},
          },
          EvalInputs{
              .inputs = {{{1.25f, 0.125f, -0.75f, 0.5f},
                          {-1.0f, 1.5f, 0.25f, 0.5f},
                          {0.875f, -0.375f, 1.125f, 0.25f}}},
              .consts = {{{0.25f, 0.5f, 1.0f, 1.5f},
                          {1.25f, -0.5f, 0.75f, 0.25f},
                          {0.5f, 0.5f, 0.5f, 0.5f},
                          {1.0f, 0.25f, -0.25f, 0.75f}}},
          },
          EvalInputs{
              .inputs = {{{-0.5f, 0.875f, 0.375f, 0.625f},
                          {0.375f, 0.125f, 0.9375f, 1.0f},
                          {-0.75f, 0.5f, 0.25f, 1.25f}}},
              .consts = {{{0.75f, -0.25f, 0.5f, 1.0f},
                          {0.5f, 1.0f, -0.75f, 0.5f},
                          {0.25f, 0.25f, 0.75f, 1.0f},
                          {1.0f, 0.5f, 0.5f, 0.5f}}},
          },
      };
      for (const auto& inp : kNormalInputs) {
        const EvalOut preOut = evalFp16Module(preIr, inp);
        const EvalOut postOut = evalFp16Module(mod, inp);
        ++res.vm_evals;
        if (!ppRes.changed) {
          if (std::memcmp(preOut.colorOut.data(), postOut.colorOut.data(), 16u) != 0 ||
              std::memcmp(&preOut.depthOut, &postOut.depthOut, 4u) != 0 ||
              preOut.discarded != postOut.discarded) {
            return fail(8u, i, cmd, "unchanged IR VM mismatch");
          }
        } else if (!preOut.hitStepLimit && !postOut.hitStepLimit && !preOut.sawNonFinite &&
                   preOut.maxAbs <= 2048.0f && !preOut.sawDiscontinuity &&
                   !postOut.sawDiscontinuity) {
          if (postOut.sawNonFinite) {
            return fail(9u, i, cmd, "FP16 narrowing introduced NaN/Inf on bounded finite input");
          }
          if (preOut.discarded != postOut.discarded) {
            return fail(9u, i, cmd, "FP16 narrowing altered Discard decision");
          }
          const float tol = 0.1f * std::max(1.0f, preOut.maxAbs);
          for (size_t c = 0u; c < 4u; ++c) {
            if (!std::isfinite(postOut.colorOut[c]) ||
                std::fabs(preOut.colorOut[c] - postOut.colorOut[c]) > tol) {
              return fail(9u, i, cmd, "FP16 narrowing exceeded differential tolerance");
            }
          }
        }
      }

      // Subnormal-poisoning hazard test (non-zero in FP32, flushes to 0.0 in FP16).
      EvalInputs subIn{};
      subIn.inputs[0] = {1e-5f, 5e-6f, 2e-5f, 1e-5f};
      subIn.inputs[1] = {5e-6f, 2e-5f, 1e-5f, 5e-6f};
      subIn.inputs[2] = {2e-5f, 1e-5f, 5e-6f, 2e-5f};
      subIn.consts[0] = {1e-5f, 5e-6f, 2e-5f, 1e-5f};
      subIn.consts[1] = {1.0f, 0.5f, 0.25f, 1.0f};
      subIn.consts[2] = {2e-5f, 1e-5f, 5e-6f, 1e-5f};
      subIn.consts[3] = {0.5f, 1.0f, 0.5f, 1.0f};
      const EvalOut preSub = evalFp16Module(preIr, subIn);
      const EvalOut postSub = evalFp16Module(mod, subIn);
      ++res.vm_subnormal_hazard_checks;
      if (preSub.hasDepthWrite && std::memcmp(&preSub.depthOut, &postSub.depthOut, 4u) != 0) {
        return fail(10u, i, cmd, "subnormal test altered oDepth output");
      }
      if (preSub.discarded != postSub.discarded) {
        return fail(10u, i, cmd, "subnormal test altered Discard decision");
      }
      if (moduleHasHazardOp(preIr) && !preSub.hitStepLimit && !postSub.hitStepLimit &&
          !preSub.sawNonFinite && !preSub.sawDiscontinuity && preSub.maxAbs <= 2048.0f &&
          postSub.sawNonFinite) {
        return fail(10u, i, cmd, "subnormal hazard leaked NaN/Inf after FP16 narrowing");
      }
    }

    // Oracle 4: Runtime MSL emission + Lean MSL_TRACE_V1.
    const auto mslRes = tryEmitRuntimeMslWithTrace(mod, /*fastMath=*/true);
    if (!mslRes.has_value()) {
      return fail(11u, i, cmd, mslRes.error().c_str());
    }
    const auto mslVerdict = gMslValidator.validateMslTrace(mslRes->trace.mslTraceV1Text);
    if (!mslVerdict.valid) {
      return fail(12u, i, cmd, mslVerdict.reason.c_str());
    }
    ++res.msl_lean_certified;

    if (checkSplitJoin && ppRes.changed && joinBbId < mod.blocks.size()) {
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
      if (joinCastId != UINT32_MAX) {
        const std::string castDecl = "half4 v" + std::to_string(joinCastId) + " = half4(";
        const std::string castUse = "v" + std::to_string(joinCastId);
        const size_t declPos = mslRes->mslSource.find(castDecl);
        const size_t usePos =
            mslRes->mslSource.find(castUse, declPos == std::string::npos ? 0u : declPos + 1u);
        if (declPos == std::string::npos || usePos == std::string::npos || declPos >= usePos) {
          return fail(16u, i, cmd, "joinBb CastF32ToF16 declaration did not precede use in MSL");
        }
      }
    }

    // Oracle 5: Direct AIR .metallib emission + determinism + Lean TRACE_V1.
    AirEmitOptions airOpts{};
    airOpts.abiMode = AirAbiMode::RuntimeDirect;
    airOpts.fastMath = true;
    const auto airRes = emitSsaIrToMetallibWithTrace(mod, airOpts);
    if (!airRes.has_value()) {
      return fail(13u, i, cmd, airRes.error().c_str());
    }
    if (!checkValidMetallibBytes(airRes->emit.metallibBytes)) {
      return fail(13u, i, cmd, "AIR emitter produced invalid MTLB header");
    }
    if ((i & 3u) == 0u) {
      const auto airDet = emitSsaIrToMetallib(mod, airOpts);
      if (!airDet.has_value() || airDet->hash != airRes->emit.hash ||
          airDet->metallibBytes != airRes->emit.metallibBytes) {
        return fail(13u, i, cmd, "AIR emitter nondeterministic output");
      }
    }
    const auto airVerdict = gAirValidator.validateTrace(airRes->trace.traceV1Text);
    if (!airVerdict.valid) {
      return fail(14u, i, cmd, airVerdict.reason.c_str());
    }
    ++res.air_lean_certified;
  }
  return res;
}
