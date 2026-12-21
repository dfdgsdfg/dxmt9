// @formal-binding: domain=shader lean=Dxmt9Semantics.OptSemantics
// @formal-binding: domain=shader lean=Dxmt9MslValidator.OptValidator
#include "dxmt9_shader_msl_trace.hpp"
#include "generated/dxmt9_opt_tables.generated.hpp"
#include "dxmt9_shader_ssa_ir.hpp"
#include "dxmt9_shader_ssa_internal.hpp"

#include "dxmt9_shader_decoder.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <expected>
#include <iomanip>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dxmt9::ir {

using d3d9bc::D3DShaderStage;
using detail::analyzeCfg;
using detail::asConstBool;
using detail::asConstFloatVec;
using detail::CfgAnalysis;
using detail::collectOperands;
using detail::compactDeadInstructions;
using detail::isPureInstruction;
using detail::makeCseKey;
using ::dxmt9::util::Overloaded;

std::vector<u8> computeIrDemandedLaneMasks(const IrModule& mod, bool preserveShadowCompareZ) {
  std::vector<u8> demanded(mod.instructions.size(), 0u);
  if (mod.blocks.empty() || mod.instructions.empty()) {
    return demanded;
  }
  const CfgAnalysis cfg = analyzeCfg(mod);
  std::queue<u32> worklist;
  auto fullMaskFor = [&](ValueId v) noexcept -> u8 {
    if (!v.valid() || v.id >= mod.instructions.size()) return 0u;
    const u8 lanes = mod.instructions[v.id].type.lanes;
    return lanes >= 4u ? 0xfu : static_cast<u8>((1u << lanes) - 1u);
  };
  auto markDemand = [&](ValueId v, u8 mask) {
    if (!v.valid() || v.id >= demanded.size() || mod.instructions[v.id].dead || mask == 0u) return;
    // Scalar (1-lane) operands broadcast across all vector lanes: any non-zero
    // demanded lane mask on the consumer demands lane 0 of a scalar operand.
    const u8 full = fullMaskFor(v);
    const u8 clamped =
        (mod.instructions[v.id].type.lanes == 1u) ? 0x1u : static_cast<u8>(mask & full);
    if (clamped == 0u) return;
    const u8 merged = static_cast<u8>(demanded[v.id] | clamped);
    if (merged != demanded[v.id]) {
      demanded[v.id] = merged;
      worklist.push(v.id);
    }
  };
  auto sampleCoordMask = [&](const SampleTex& st) noexcept -> u8 {
    core::TextureType tt = core::TextureType::TwoD;
    u32 samplerIndex = 0u;
    if (st.sampler.valid() && st.sampler.id < mod.samplers.size()) {
      tt = mod.samplers[st.sampler.id].textureType;
      samplerIndex = mod.samplers[st.sampler.id].index;
    }
    const bool isPixelStage = mod.stage == D3DShaderStage::Pixel;
    const bool hasAbi = mod.abiContract.has_value();
    const bool abiShadowBit =
        hasAbi && samplerIndex < 16u &&
        ((mod.abiContract->shadowCompareUsedMask & (1u << samplerIndex)) != 0u);
    return generated::sampleTexDemandedCoordMaskFull(
        isPixelStage, mod.major, hasAbi, static_cast<std::uint32_t>(tt), abiShadowBit,
        preserveShadowCompareZ, static_cast<std::uint32_t>(st.kind), st.projected,
        st.biasOrLod.has_value());
  };
  auto sampleDerivMask = [&](const SampleTex& st) noexcept -> u8 {
    core::TextureType tt = core::TextureType::TwoD;
    if (st.sampler.valid() && st.sampler.id < mod.samplers.size()) {
      tt = mod.samplers[st.sampler.id].textureType;
    }
    return generated::sampleTexDemandedDerivMaskEx(mod.stage == D3DShaderStage::Pixel, mod.major,
                                                   mod.abiContract.has_value(),
                                                   static_cast<std::uint32_t>(tt));
  };

  std::vector<ValueId> ops;
  for (u32 b = 0u; b < mod.blocks.size(); ++b) {
    if (!cfg.reachable[b]) continue;
    for (u32 instIdx : mod.blocks[b].instIndices) {
      const auto& inst = mod.instructions[instIdx];
      if (inst.dead) continue;
      if (inst.type.isVoid() || std::holds_alternative<LoadScratch>(inst.payload)) {
        ops.clear();
        collectOperands(inst.payload, ops);
        for (ValueId v : ops) {
          markDemand(v, 0xfu);
        }
      }
    }
    if (const auto* cbr = std::get_if<CondBranch>(&mod.blocks[b].terminator)) {
      markDemand(cbr->cond, 0x1u);
    }
  }

  while (!worklist.empty()) {
    const u32 idx = worklist.front();
    worklist.pop();
    const auto& inst = mod.instructions[idx];
    const u8 dmask = demanded[idx];
    if (dmask == 0u || inst.dead) continue;
    std::visit(
        Overloaded{
            [&](const ExtractLane& x) { markDemand(x.src, static_cast<u8>(1u << (x.lane & 3u))); },
            [&](const Swizzle& x) {
              u8 srcMask = 0u;
              for (u8 k = 0u; k < x.outLanes && k < 4u; ++k) {
                if ((dmask & static_cast<u8>(1u << k)) != 0u) {
                  srcMask |= static_cast<u8>(1u << (x.lanes[k] & 3u));
                }
              }
              markDemand(x.src, srcMask);
            },
            [&](const ConstructVec& x) {
              for (u8 k = 0u; k < x.count && k < 4u; ++k) {
                if ((dmask & static_cast<u8>(1u << k)) != 0u) {
                  markDemand(x.elems[k], 0x1u);
                }
              }
            },
            [&](const WriteMaskMerge& x) {
              markDemand(x.base, static_cast<u8>(dmask & static_cast<u8>(~x.mask)));
              markDemand(x.value, static_cast<u8>(dmask & x.mask));
            },
            [&](const UnaryOp& x) { markDemand(x.src, dmask); },
            [&](const BinaryOp& x) {
              u8 opMask = dmask;
              if (x.op == BinaryKind::Dp2) {
                opMask = 0x3u;
              } else if (x.op == BinaryKind::Dp3 || x.op == BinaryKind::Crs) {
                opMask = 0x7u;
              } else if (x.op == BinaryKind::Dp4) {
                opMask = 0xfu;
              }
              markDemand(x.lhs, opMask);
              markDemand(x.rhs, opMask);
            },
            [&](const TernaryOp& x) {
              if (x.op == TernaryKind::Dp2Add) {
                markDemand(x.a, 0x3u);
                markDemand(x.b, 0x3u);
                markDemand(x.c, 0x1u);
                return;
              }
              if (x.op == TernaryKind::Select) {
                const u8 condMask = (x.a.valid() && x.a.id < mod.instructions.size() &&
                                     mod.instructions[x.a.id].type.lanes == 1u)
                                        ? 0x1u
                                        : dmask;
                markDemand(x.a, condMask);
              } else {
                markDemand(x.a, dmask);
              }
              markDemand(x.b, dmask);
              markDemand(x.c, dmask);
            },
            [&](const SampleTex& x) {
              markDemand(x.coord, sampleCoordMask(x));
              if (x.biasOrLod) markDemand(*x.biasOrLod, 0xfu);
              if (x.ddx) markDemand(*x.ddx, sampleDerivMask(x));
              if (x.ddy) markDemand(*x.ddy, sampleDerivMask(x));
            },
            [&](const Phi& x) {
              for (const auto& [_, val] : x.incoming) {
                markDemand(val, dmask);
              }
            },
            [&](const auto&) {
              ops.clear();
              collectOperands(inst.payload, ops);
              for (ValueId v : ops) {
                markDemand(v, 0xfu);
              }
            },
        },
        inst.payload);
  }
  return demanded;
}

std::optional<float> provenLowerBoundForLane(const IrModule& mod, ValueId v, u8 lane,
                                             int depth) noexcept {
  if (depth > 12 || !v.valid() || v.id >= mod.instructions.size()) {
    return std::nullopt;
  }
  const auto& inst = mod.instructions[v.id];
  if (inst.dead || !inst.type.isFloat() || lane >= inst.type.lanes) {
    return std::nullopt;
  }
  return std::visit(
      Overloaded{
          [&](const ConstFloat& c) -> std::optional<float> {
            return std::isfinite(c.value) ? std::optional<float>{c.value} : std::nullopt;
          },
          [&](const ConstFloat4& c) -> std::optional<float> {
            const float val = c.value[lane];
            return std::isfinite(val) ? std::optional<float>{val} : std::nullopt;
          },
          [&](const Swizzle& swz) -> std::optional<float> {
            if (lane >= swz.outLanes) return std::nullopt;
            return provenLowerBoundForLane(mod, swz.src, swz.lanes[lane], depth + 1);
          },
          [&](const ExtractLane& ex) -> std::optional<float> {
            return provenLowerBoundForLane(mod, ex.src, ex.lane, depth + 1);
          },
          [&](const ConstructVec& cv) -> std::optional<float> {
            if (lane >= cv.count) return std::nullopt;
            return provenLowerBoundForLane(mod, cv.elems[lane], 0u, depth + 1);
          },
          [&](const WriteMaskMerge& wm) -> std::optional<float> {
            const ValueId src = ((wm.mask & (1u << lane)) != 0u) ? wm.value : wm.base;
            return provenLowerBoundForLane(mod, src, lane, depth + 1);
          },
          [&](const UnaryOp& u) -> std::optional<float> {
            switch (u.op) {
              case UnaryKind::Abs:
              case UnaryKind::Saturate:
              case UnaryKind::Exp2:
              case UnaryKind::Exp:
              case UnaryKind::Frc:
                return 0.0f;
              case UnaryKind::Sqrt: {
                // R-VERIF-28.2 (lb_transfer_functions_sound, buggy_unconditional_sqrt_lb_refuted):
                // sqrt(x) is NaN when x < 0, so only certify lower bound 0.0f when x >= 0.0f.
                const auto srcLb = provenLowerBoundForLane(mod, u.src, lane, depth + 1);
                if (srcLb && *srcLb >= 0.0f) {
                  return 0.0f;
                }
                return std::nullopt;
              }
              case UnaryKind::Rsq:
              case UnaryKind::Rcp: {
                const auto srcLb = provenLowerBoundForLane(mod, u.src, lane, depth + 1);
                if (srcLb && *srcLb >= 1.0e-6f) {
                  return 0.0f;
                }
                return std::nullopt;
              }
              default:
                return std::nullopt;
            }
          },
          [&](const BinaryOp& bin) -> std::optional<float> {
            switch (bin.op) {
              case BinaryKind::Dp2:
              case BinaryKind::Dp3:
              case BinaryKind::Dp4:
                return (bin.lhs == bin.rhs) ? std::optional<float>{0.0f} : std::nullopt;
              case BinaryKind::Mul: {
                if (bin.lhs == bin.rhs) return 0.0f;
                const auto lbA = provenLowerBoundForLane(mod, bin.lhs, lane, depth + 1);
                const auto lbB = provenLowerBoundForLane(mod, bin.rhs, lane, depth + 1);
                if (lbA && lbB && *lbA >= 0.0f && *lbB >= 0.0f) {
                  const float prod = (*lbA) * (*lbB);
                  if (std::isfinite(prod)) return prod;
                }
                return std::nullopt;
              }
              case BinaryKind::Max: {
                const auto lbA = provenLowerBoundForLane(mod, bin.lhs, lane, depth + 1);
                const auto lbB = provenLowerBoundForLane(mod, bin.rhs, lane, depth + 1);
                if (lbA && lbB) return std::max(*lbA, *lbB);
                if (lbA) return *lbA;
                if (lbB) return *lbB;
                return std::nullopt;
              }
              case BinaryKind::Min: {
                const auto lbA = provenLowerBoundForLane(mod, bin.lhs, lane, depth + 1);
                const auto lbB = provenLowerBoundForLane(mod, bin.rhs, lane, depth + 1);
                if (lbA && lbB) return std::min(*lbA, *lbB);
                return std::nullopt;
              }
              case BinaryKind::Add: {
                const auto lbA = provenLowerBoundForLane(mod, bin.lhs, lane, depth + 1);
                const auto lbB = provenLowerBoundForLane(mod, bin.rhs, lane, depth + 1);
                if (lbA && lbB) {
                  const float sum = (*lbA) + (*lbB);
                  if (std::isfinite(sum)) return sum;
                }
                return std::nullopt;
              }
              case BinaryKind::Sub: {
                const auto lbA = provenLowerBoundForLane(mod, bin.lhs, lane, depth + 1);
                const auto rv = asConstFloatVec(mod, bin.rhs);
                if (lbA && rv && std::isfinite((*rv)[lane])) {
                  const float diff = (*lbA) - (*rv)[lane];
                  if (std::isfinite(diff)) return diff;
                }
                return std::nullopt;
              }
              default:
                return std::nullopt;
            }
          },
          [&](const TernaryOp& t) -> std::optional<float> {
            switch (t.op) {
              case TernaryKind::Mad: {
                const auto lbC = provenLowerBoundForLane(mod, t.c, lane, depth + 1);
                if (!lbC) return std::nullopt;
                if (t.a == t.b) return *lbC;
                const auto lbA = provenLowerBoundForLane(mod, t.a, lane, depth + 1);
                const auto lbB = provenLowerBoundForLane(mod, t.b, lane, depth + 1);
                if (lbA && lbB && *lbA >= 0.0f && *lbB >= 0.0f) {
                  const float res = (*lbA) * (*lbB) + (*lbC);
                  if (std::isfinite(res)) return res;
                }
                return std::nullopt;
              }
              case TernaryKind::Select:
              case TernaryKind::Cmp:
              case TernaryKind::Cnd: {
                const auto lbB = provenLowerBoundForLane(mod, t.b, lane, depth + 1);
                const auto lbC = provenLowerBoundForLane(mod, t.c, lane, depth + 1);
                if (lbB && lbC) return std::min(*lbB, *lbC);
                return std::nullopt;
              }
              default:
                return std::nullopt;
            }
          },
          [](const auto&) -> std::optional<float> { return std::nullopt; },
      },
      inst.payload);
}

bool isProvenLowerBoundAtLeast(const IrModule& mod, ValueId v, u8 laneMask,
                               float minBound) noexcept {
  if (laneMask == 0u || !v.valid() || v.id >= mod.instructions.size()) {
    return false;
  }
  const auto& inst = mod.instructions[v.id];
  if (inst.dead || !inst.type.isFloat() || inst.type.lanes == 0u) {
    return false;
  }
  bool checkedAny = false;
  for (u8 c = 0u; c < inst.type.lanes && c < 4u; ++c) {
    if ((laneMask & (1u << c)) == 0u) continue;
    checkedAny = true;
    const auto lb = provenLowerBoundForLane(mod, v, c, 0);
    if (!lb || *lb < minBound) {
      return false;
    }
  }
  return checkedAny;
}

// --- SSA Optimizer ----------------------------------------------------------

IrOptStats optimizeSsaIrOnce(IrModule& mod, const IrOptOptions& opts,
                             std::vector<u32>* originPreId = nullptr) {
  IrOptStats stats{};
  if (mod.hasUnsupportedLowering || mod.blocks.empty()) {
    return stats;
  }

  // Pass 1: Constant folding & algebraic simplification.
  if (opts.enableConstantFolding || opts.enableAlgebraicSimplification) {
    for (u32 b = 0; b < mod.blocks.size(); ++b) {
      for (u32 instIdx : mod.blocks[b].instIndices) {
        auto& inst = mod.instructions[instIdx];
        if (inst.dead) {
          continue;
        }
        auto replaceWithFloat4 = [&](const std::array<float, 4>& v) {
          if (inst.type == ValueType::f32Ty(1u)) {
            inst.payload = ConstFloat{v[0]};
          } else {
            inst.payload = ConstFloat4{v};
          }
          ++stats.foldedConstants;
        };

        if (opts.enableConstantFolding) {
          if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
            if (auto sv = asConstFloatVec(mod, u->src)) {
              std::array<float, 4> out{};
              bool ok = true;
              for (u8 c = 0; c < inst.type.lanes; ++c) {
                float x = (*sv)[c];
                switch (u->op) {
                  case UnaryKind::Neg:
                    out[c] = -x;
                    break;
                  case UnaryKind::Abs:
                    out[c] = std::fabs(x);
                    break;
                  case UnaryKind::Rcp:
                    if (x == 0.0f)
                      ok = false;
                    else
                      out[c] = 1.0f / x;
                    break;
                  case UnaryKind::Rsq:
                    if (x == 0.0f)
                      ok = false;
                    else
                      out[c] = 1.0f / std::sqrt(std::fabs(x));
                    break;
                  case UnaryKind::Sqrt:
                    if (x < 0.0f)
                      ok = false;
                    else
                      out[c] = std::sqrt(x);
                    break;
                  case UnaryKind::Exp2:
                    out[c] = std::exp2(x);
                    break;
                  case UnaryKind::Log2:
                    if (x == 0.0f)
                      ok = false;
                    else
                      out[c] = std::log2(std::fabs(x));
                    break;
                  case UnaryKind::Frc:
                    out[c] = x - std::floor(x);
                    break;
                  case UnaryKind::Floor:
                    out[c] = std::floor(x);
                    break;
                  case UnaryKind::Round:
                    out[c] = std::round(x);
                    break;
                  case UnaryKind::Sin:
                    out[c] = std::sin(x);
                    break;
                  case UnaryKind::Cos:
                    out[c] = std::cos(x);
                    break;
                  case UnaryKind::Saturate:
                    out[c] = std::clamp(x, 0.0f, 1.0f);
                    break;
                  case UnaryKind::Sgn:
                    out[c] = (x > 0.0f) ? 1.0f : ((x < 0.0f) ? -1.0f : 0.0f);
                    break;
                  default:
                    ok = false;
                    break;
                }
                if (ok && !std::isfinite(out[c])) {
                  ok = false;
                }
              }
              if (ok) {
                replaceWithFloat4(out);
                continue;
              }
            }
          } else if (const auto* bin = std::get_if<BinaryOp>(&inst.payload)) {
            auto lv = asConstFloatVec(mod, bin->lhs);
            auto rv = asConstFloatVec(mod, bin->rhs);
            if (lv && rv) {
              std::array<float, 4> out{};
              bool ok = true;
              bool isBoolRes = false;
              bool boolRes = false;
              switch (bin->op) {
                case BinaryKind::Add:
                  for (u8 c = 0; c < 4u; ++c)
                    out[c] = (*lv)[c] + (*rv)[c];
                  break;
                case BinaryKind::Sub:
                  for (u8 c = 0; c < 4u; ++c)
                    out[c] = (*lv)[c] - (*rv)[c];
                  break;
                case BinaryKind::Mul:
                  for (u8 c = 0; c < 4u; ++c)
                    out[c] = (*lv)[c] * (*rv)[c];
                  break;
                case BinaryKind::Div:
                  for (u8 c = 0; c < 4u; ++c) {
                    if ((*rv)[c] == 0.0f)
                      ok = false;
                    else
                      out[c] = (*lv)[c] / (*rv)[c];
                  }
                  break;
                case BinaryKind::Min:
                  for (u8 c = 0; c < 4u; ++c)
                    out[c] = std::min((*lv)[c], (*rv)[c]);
                  break;
                case BinaryKind::Max:
                  for (u8 c = 0; c < 4u; ++c)
                    out[c] = std::max((*lv)[c], (*rv)[c]);
                  break;
                case BinaryKind::Slt:
                  for (u8 c = 0; c < 4u; ++c)
                    out[c] = ((*lv)[c] < (*rv)[c]) ? 1.0f : 0.0f;
                  break;
                case BinaryKind::Sge:
                  for (u8 c = 0; c < 4u; ++c)
                    out[c] = ((*lv)[c] >= (*rv)[c]) ? 1.0f : 0.0f;
                  break;
                case BinaryKind::Dp2:
                  out[0] = (*lv)[0] * (*rv)[0] + (*lv)[1] * (*rv)[1];
                  break;
                case BinaryKind::Dp3:
                  out[0] = (*lv)[0] * (*rv)[0] + (*lv)[1] * (*rv)[1] + (*lv)[2] * (*rv)[2];
                  break;
                case BinaryKind::Dp4:
                  out[0] = (*lv)[0] * (*rv)[0] + (*lv)[1] * (*rv)[1] + (*lv)[2] * (*rv)[2] +
                           (*lv)[3] * (*rv)[3];
                  break;
                case BinaryKind::Eq:
                case BinaryKind::Ne:
                case BinaryKind::Gt:
                case BinaryKind::Ge:
                case BinaryKind::Lt:
                case BinaryKind::Le:
                  if (inst.type == ValueType::boolTy(1u)) {
                    isBoolRes = true;
                    float a = (*lv)[0], d = (*rv)[0];
                    switch (bin->op) {
                      case BinaryKind::Eq:
                        boolRes = a == d;
                        break;
                      case BinaryKind::Ne:
                        boolRes = a != d;
                        break;
                      case BinaryKind::Gt:
                        boolRes = a > d;
                        break;
                      case BinaryKind::Ge:
                        boolRes = a >= d;
                        break;
                      case BinaryKind::Lt:
                        boolRes = a < d;
                        break;
                      case BinaryKind::Le:
                        boolRes = a <= d;
                        break;
                      default:
                        break;
                    }
                  } else {
                    ok = false;
                  }
                  break;
                default:
                  ok = false;
                  break;
              }
              if (ok) {
                if (isBoolRes) {
                  inst.payload = ConstBool{boolRes};
                  ++stats.foldedConstants;
                  continue;
                }
                bool allFinite = true;
                for (u8 c = 0; c < inst.type.lanes; ++c) {
                  if (!std::isfinite(out[c])) {
                    allFinite = false;
                  }
                }
                if (allFinite) {
                  replaceWithFloat4(out);
                  continue;
                }
              }
            } else {
              // Fold integer comparisons on ConstInt operands (e.g. D3D9 `rep` loop bounds).
              const auto* li = std::get_if<ConstInt>(&mod.instructions[bin->lhs.id].payload);
              const auto* ri = std::get_if<ConstInt>(&mod.instructions[bin->rhs.id].payload);
              if (li && ri && inst.type == ValueType::boolTy(1u)) {
                bool matched = true;
                bool boolRes = false;
                switch (bin->op) {
                  case BinaryKind::Eq:
                    boolRes = li->value == ri->value;
                    break;
                  case BinaryKind::Ne:
                    boolRes = li->value != ri->value;
                    break;
                  case BinaryKind::Gt:
                    boolRes = li->value > ri->value;
                    break;
                  case BinaryKind::Ge:
                    boolRes = li->value >= ri->value;
                    break;
                  case BinaryKind::Lt:
                    boolRes = li->value < ri->value;
                    break;
                  case BinaryKind::Le:
                    boolRes = li->value <= ri->value;
                    break;
                  default:
                    matched = false;
                    break;
                }
                if (matched) {
                  inst.payload = ConstBool{boolRes};
                  ++stats.foldedConstants;
                  continue;
                }
              }
            }
          } else if (const auto* tern = std::get_if<TernaryOp>(&inst.payload)) {
            if (tern->op == TernaryKind::Select) {
              if (auto cb = asConstBool(mod, tern->a)) {
                ValueId chosen = *cb ? tern->b : tern->c;
                if (auto cv = asConstFloatVec(mod, chosen)) {
                  replaceWithFloat4(*cv);
                  continue;
                }
                if (const auto* ci = std::get_if<ConstInt>(&mod.instructions[chosen.id].payload)) {
                  inst.payload = *ci;
                  ++stats.foldedConstants;
                  continue;
                }
                if (const auto* cu = std::get_if<ConstUInt>(&mod.instructions[chosen.id].payload)) {
                  inst.payload = *cu;
                  ++stats.foldedConstants;
                  continue;
                }
              }
            } else {
              auto av = asConstFloatVec(mod, tern->a);
              auto bv = asConstFloatVec(mod, tern->b);
              auto cv = asConstFloatVec(mod, tern->c);
              if (av && bv && cv) {
                std::array<float, 4> out{};
                bool ok = true;
                switch (tern->op) {
                  case TernaryKind::Mad:
                    for (u8 c = 0; c < 4u; ++c)
                      out[c] = (*av)[c] * (*bv)[c] + (*cv)[c];
                    break;
                  case TernaryKind::Lrp:
                    for (u8 c = 0; c < 4u; ++c)
                      out[c] = (*cv)[c] + ((*bv)[c] - (*cv)[c]) * (*av)[c];
                    break;
                  case TernaryKind::Cmp:
                    for (u8 c = 0; c < 4u; ++c)
                      out[c] = ((*av)[c] >= 0.0f) ? (*bv)[c] : (*cv)[c];
                    break;
                  case TernaryKind::Cnd:
                    for (u8 c = 0; c < 4u; ++c)
                      out[c] = ((*av)[c] > 0.5f) ? (*bv)[c] : (*cv)[c];
                    break;
                  case TernaryKind::Dp2Add:
                    out[0] = (*av)[0] * (*bv)[0] + (*av)[1] * (*bv)[1] + (*cv)[0];
                    break;
                  default:
                    ok = false;
                    break;
                }
                if (ok) {
                  bool allFinite = true;
                  for (u8 c = 0; c < inst.type.lanes; ++c) {
                    if (!std::isfinite(out[c])) allFinite = false;
                  }
                  if (allFinite) {
                    replaceWithFloat4(out);
                    continue;
                  }
                }
              }
            }
          } else if (const auto* swz = std::get_if<Swizzle>(&inst.payload)) {
            if (auto sv = asConstFloatVec(mod, swz->src)) {
              std::array<float, 4> out{};
              for (u8 c = 0; c < swz->outLanes; ++c) {
                out[c] = (*sv)[swz->lanes[c] & 3u];
              }
              replaceWithFloat4(out);
              continue;
            }
          } else if (const auto* ex = std::get_if<ExtractLane>(&inst.payload)) {
            if (auto sv = asConstFloatVec(mod, ex->src)) {
              inst.payload = ConstFloat{(*sv)[ex->lane & 3u]};
              ++stats.foldedConstants;
              continue;
            }
          } else if (const auto* cv = std::get_if<ConstructVec>(&inst.payload)) {
            std::array<float, 4> out{};
            bool allConst = true;
            for (u8 c = 0; c < cv->count && c < 4u; ++c) {
              if (auto ev = asConstFloatVec(mod, cv->elems[c])) {
                out[c] = (*ev)[0];
              } else {
                allConst = false;
                break;
              }
            }
            if (allConst && inst.type.scalar == ScalarType::Float32) {
              replaceWithFloat4(out);
              continue;
            }
          } else if (const auto* wm = std::get_if<WriteMaskMerge>(&inst.payload)) {
            auto bv = asConstFloatVec(mod, wm->base);
            auto vv = asConstFloatVec(mod, wm->value);
            if (bv && vv) {
              std::array<float, 4> out = *bv;
              for (u8 c = 0; c < 4u; ++c) {
                if ((wm->mask & (1u << c)) != 0u) out[c] = (*vv)[c];
              }
              replaceWithFloat4(out);
              continue;
            }
          }
        }
      }
    }
  }

  // Pass 2: Dominator-scoped CSE + simple value forwarding.
  if (opts.enableCse || opts.enableAlgebraicSimplification) {
    const CfgAnalysis cfg = analyzeCfg(mod);
    std::vector<ValueId> replacement(mod.instructions.size(), ValueId{});
    auto resolve = [&](ValueId v) -> ValueId {
      while (v.valid() && v.id < replacement.size() && replacement[v.id].valid()) {
        v = replacement[v.id];
      }
      return v;
    };

    auto rewriteUses = [&](IrInstruction& inst) {
      std::visit(Overloaded{
                     [](ConstFloat&) {},
                     [](ConstFloat4&) {},
                     [](ConstInt&) {},
                     [](ConstUInt&) {},
                     [](ConstBool&) {},
                     [](LoadInput&) {},
                     [&](LoadConstFloat& x) {
                       if (x.relAddr) *x.relAddr = resolve(*x.relAddr);
                     },
                     [](LoadConstInt&) {},
                     [](LoadConstBool&) {},
                     [&](LoadScratch& x) { x.index = resolve(x.index); },
                     [&](StoreScratch& x) {
                       x.index = resolve(x.index);
                       x.value = resolve(x.value);
                     },
                     [&](UnaryOp& x) { x.src = resolve(x.src); },
                     [&](BinaryOp& x) {
                       x.lhs = resolve(x.lhs);
                       x.rhs = resolve(x.rhs);
                     },
                     [&](TernaryOp& x) {
                       x.a = resolve(x.a);
                       x.b = resolve(x.b);
                       x.c = resolve(x.c);
                     },
                     [&](Swizzle& x) { x.src = resolve(x.src); },
                     [&](ExtractLane& x) { x.src = resolve(x.src); },
                     [&](ConstructVec& x) {
                       for (u8 i = 0; i < x.count && i < 4u; ++i)
                         x.elems[i] = resolve(x.elems[i]);
                     },
                     [&](WriteMaskMerge& x) {
                       x.base = resolve(x.base);
                       x.value = resolve(x.value);
                     },
                     [&](SampleTex& x) {
                       x.coord = resolve(x.coord);
                       if (x.biasOrLod) *x.biasOrLod = resolve(*x.biasOrLod);
                       if (x.ddx) *x.ddx = resolve(*x.ddx);
                       if (x.ddy) *x.ddy = resolve(*x.ddy);
                     },
                     [&](Discard& x) {
                       if (x.condition) *x.condition = resolve(*x.condition);
                     },
                     [&](StoreOutput& x) { x.value = resolve(x.value); },
                     [&](LoadRuntimeUniform&) {},
                     [&](LoadFunctionConstant&) {},
                     [&](LoadVertexStream&) {},
                     [&](Phi& x) {
                       for (auto& [_, v] : x.incoming)
                         v = resolve(v);
                     },
                 },
                 inst.payload);
    };

    // Phase 2A: Algebraic strength reduction for small integer Pow(x, 3/4/8/16)
    // before the CSE/dominator pass so SFU log2+mul+exp2 chains become 2-4 ALU
    // muls and participate in CSE/DCE on both MSL and Direct AIR backends.
    if (opts.enableAlgebraicSimplification) {
      auto isAllConstVal = [&](ValueId v, float target) -> bool {
        const auto cv = asConstFloatVec(mod, v);
        if (!cv) return false;
        const u8 lanes = mod.instructions[v.id].type.lanes;
        for (u8 c = 0u; c < lanes && c < 4u; ++c) {
          if ((*cv)[c] != target) return false;
        }
        return true;
      };
      for (u32 b = 0u; b < mod.blocks.size(); ++b) {
        if (!cfg.reachable[b]) continue;
        std::vector<u32> rebuilt;
        rebuilt.reserve(mod.blocks[b].instIndices.size());
        bool blockMutated = false;
        for (u32 instIdx : mod.blocks[b].instIndices) {
          const auto& instSnap = mod.instructions[instIdx];
          if (!instSnap.dead && instSnap.type.isFloat()) {
            if (const auto* bin = std::get_if<BinaryOp>(&instSnap.payload);
                bin && bin->op == BinaryKind::Pow) {
              const ValueId base = bin->lhs;
              const ValueId expVal = bin->rhs;
              const ValueType ty = instSnap.type;
              const PrecisionHint prec = instSnap.precision;
              auto emitMulBefore = [&](ValueId lhs, ValueId rhs) -> ValueId {
                const u32 newId = static_cast<u32>(mod.instructions.size());
                IrInstruction mulInst{};
                mulInst.result = ValueId{newId};
                mulInst.type = ty;
                mulInst.precision = prec;
                mulInst.payload = BinaryOp{BinaryKind::Mul, lhs, rhs};
                mod.instructions.push_back(std::move(mulInst));
                if (originPreId != nullptr) originPreId->push_back(kInvalidId);
                replacement.push_back(ValueId{});
                rebuilt.push_back(newId);
                return ValueId{newId};
              };
              // R-VERIF-28.3 (opt_pow_strength_reduction_sound,
              // buggy_unguarded_pow_negative_base_refuted): Metal pow(x, k) = exp2(k*log2(x))
              // is NaN for x < 0, so strength-reduce only when base is proven >= 0.0f.
              if (isProvenLowerBoundAtLeast(mod, base, 0xfu, 0.0f)) {
                auto constIntExpKind = [&](ValueId v) -> generated::PowStrengthReduceKind {
                  const auto cv = asConstFloatVec(mod, v);
                  if (!cv) return generated::PowStrengthReduceKind::Keep;
                  const float f = (*cv)[0];
                  if (!std::isfinite(f) || f < 1.0f || f > 16.0f || std::floor(f) != f) {
                    return generated::PowStrengthReduceKind::Keep;
                  }
                  if (!isAllConstVal(v, f)) return generated::PowStrengthReduceKind::Keep;
                  return generated::classifyPowStrengthReduce(static_cast<u32>(f));
                };
                switch (constIntExpKind(expVal)) {
                  case generated::PowStrengthReduceKind::Cube: {
                    const ValueId x2 = emitMulBefore(base, base);
                    mod.instructions[instIdx].payload = BinaryOp{BinaryKind::Mul, x2, base};
                    ++stats.simplifiedAlgebra;
                    blockMutated = true;
                    break;
                  }
                  case generated::PowStrengthReduceKind::Pow4: {
                    const ValueId x2 = emitMulBefore(base, base);
                    mod.instructions[instIdx].payload = BinaryOp{BinaryKind::Mul, x2, x2};
                    ++stats.simplifiedAlgebra;
                    blockMutated = true;
                    break;
                  }
                  case generated::PowStrengthReduceKind::Pow8: {
                    const ValueId x2 = emitMulBefore(base, base);
                    const ValueId x4 = emitMulBefore(x2, x2);
                    mod.instructions[instIdx].payload = BinaryOp{BinaryKind::Mul, x4, x4};
                    ++stats.simplifiedAlgebra;
                    blockMutated = true;
                    break;
                  }
                  case generated::PowStrengthReduceKind::Pow16: {
                    const ValueId x2 = emitMulBefore(base, base);
                    const ValueId x4 = emitMulBefore(x2, x2);
                    const ValueId x8 = emitMulBefore(x4, x4);
                    mod.instructions[instIdx].payload = BinaryOp{BinaryKind::Mul, x8, x8};
                    ++stats.simplifiedAlgebra;
                    blockMutated = true;
                    break;
                  }
                  default:
                    break;
                }
              }
            }
          }
          rebuilt.push_back(instIdx);
        }
        if (blockMutated) {
          mod.blocks[b].instIndices = std::move(rebuilt);
        }
      }

      // Phase 2B: Eliminate D3D9 fxc SINCOS [-pi, pi] range-reduction preamble
      // (`mad(frc(mad(x, 1/(2*pi), 0.5)), 2*pi, -pi)`) feeding Sin/Cos, and fold
      // `Cmp(x +/- const, b, c)` / `Cmp(-x + const, b, c)` into direct `Select(Ge(...), b, c)`.
      auto traceFloatLane = [&](ValueId v, u8 lane) -> std::pair<ValueId, u8> {
        for (int hop = 0; hop < 8; ++hop) {
          if (!v.valid() || v.id >= mod.instructions.size()) break;
          const auto& p = mod.instructions[v.id].payload;
          if (const auto* ex = std::get_if<ExtractLane>(&p)) {
            v = ex->src;
            lane = ex->lane & 3u;
          } else if (const auto* swz = std::get_if<Swizzle>(&p)) {
            if (lane >= swz->outLanes) break;
            v = swz->src;
            lane = swz->lanes[lane] & 3u;
          } else if (const auto* wm = std::get_if<WriteMaskMerge>(&p)) {
            v = ((wm->mask & (1u << lane)) != 0u) ? wm->value : wm->base;
          } else if (const auto* cv = std::get_if<ConstructVec>(&p)) {
            if (lane >= cv->count) break;
            v = cv->elems[lane];
            lane = 0u;
          } else {
            break;
          }
        }
        return {v, lane};
      };
      auto constFloatAtLane = [&](ValueId v, u8 lane) -> std::optional<float> {
        const auto [tv, tl] = traceFloatLane(v, lane);
        if (!tv.valid() || tv.id >= mod.instructions.size()) return std::nullopt;
        const auto cv = asConstFloatVec(mod, tv);
        if (!cv) return std::nullopt;
        const u8 lanes = mod.instructions[tv.id].type.lanes;
        const float val = (lanes == 1u) ? (*cv)[0] : (*cv)[tl & 3u];
        return std::isfinite(val) ? std::optional<float>{val} : std::nullopt;
      };
      auto matchLinearAtLane = [&](ValueId v, u8 lane, float wantScale, float scaleTol,
                                   float wantBias,
                                   float biasTol) -> std::optional<std::pair<ValueId, u8>> {
        const auto [tv, tl] = traceFloatLane(v, lane);
        if (!tv.valid() || tv.id >= mod.instructions.size()) return std::nullopt;
        const auto& payload = mod.instructions[tv.id].payload;
        auto matchMul = [&](ValueId a, ValueId b) -> std::optional<std::pair<ValueId, u8>> {
          if (auto ca = constFloatAtLane(a, tl); ca && std::fabs(*ca - wantScale) <= scaleTol) {
            return traceFloatLane(b, tl);
          }
          if (auto cb = constFloatAtLane(b, tl); cb && std::fabs(*cb - wantScale) <= scaleTol) {
            return traceFloatLane(a, tl);
          }
          return std::nullopt;
        };
        if (const auto* tern = std::get_if<TernaryOp>(&payload);
            tern && tern->op == TernaryKind::Mad) {
          const auto cc = constFloatAtLane(tern->c, tl);
          if (cc && std::fabs(*cc - wantBias) <= biasTol) {
            return matchMul(tern->a, tern->b);
          }
        } else if (const auto* bin = std::get_if<BinaryOp>(&payload)) {
          auto matchAddSide = [&](ValueId mulCand, ValueId biasCand,
                                  float sign) -> std::optional<std::pair<ValueId, u8>> {
            const auto cb = constFloatAtLane(biasCand, tl);
            if (!cb || std::fabs((*cb) * sign - wantBias) > biasTol) return std::nullopt;
            const auto [mv, ml] = traceFloatLane(mulCand, tl);
            if (!mv.valid() || mv.id >= mod.instructions.size()) return std::nullopt;
            if (const auto* mbin = std::get_if<BinaryOp>(&mod.instructions[mv.id].payload);
                mbin && mbin->op == BinaryKind::Mul) {
              if (auto ca = constFloatAtLane(mbin->lhs, ml);
                  ca && std::fabs(*ca - wantScale) <= scaleTol) {
                return traceFloatLane(mbin->rhs, ml);
              }
              if (auto cb2 = constFloatAtLane(mbin->rhs, ml);
                  cb2 && std::fabs(*cb2 - wantScale) <= scaleTol) {
                return traceFloatLane(mbin->lhs, ml);
              }
            }
            return std::nullopt;
          };
          if (bin->op == BinaryKind::Add) {
            if (auto r = matchAddSide(bin->lhs, bin->rhs, 1.0f)) return r;
            if (auto r = matchAddSide(bin->rhs, bin->lhs, 1.0f)) return r;
          } else if (bin->op == BinaryKind::Sub) {
            if (auto r = matchAddSide(bin->lhs, bin->rhs, -1.0f)) return r;
          }
        }
        return std::nullopt;
      };
      auto matchSincosRangeReduce = [&](ValueId arg) -> std::optional<std::pair<ValueId, u8>> {
        constexpr float kTwoPi = 6.2831853071795864769f;
        constexpr float kNegPi = -3.1415926535897932385f;
        constexpr float kInvTwoPi = 0.15915494309189533577f;
        const auto afterTwoPi = matchLinearAtLane(arg, 0u, kTwoPi, 1.0e-4f, kNegPi, 1.0e-4f);
        if (!afterTwoPi) return std::nullopt;
        const auto [frcV, frcL] = *afterTwoPi;
        if (!frcV.valid() || frcV.id >= mod.instructions.size()) return std::nullopt;
        const auto* frcU = std::get_if<UnaryOp>(&mod.instructions[frcV.id].payload);
        if (!frcU || frcU->op != UnaryKind::Frc) return std::nullopt;
        const auto orig = matchLinearAtLane(frcU->src, frcL, kInvTwoPi, 1.0e-5f, 0.5f, 1.0e-6f);
        if (!orig) return std::nullopt;
        if (!orig->first.valid() || orig->first.id >= mod.instructions.size() ||
            !mod.instructions[orig->first.id].type.isFloat()) {
          return std::nullopt;
        }
        return orig;
      };
      auto isSafeCmpConst = [&](ValueId v, u8 lanes) -> std::optional<std::array<float, 4>> {
        const auto cv = asConstFloatVec(mod, v);
        if (!cv) return std::nullopt;
        for (u8 c = 0u; c < lanes && c < 4u; ++c) {
          const float val = (*cv)[c];
          if (!std::isfinite(val)) return std::nullopt;
          if (val != 0.0f && std::fabs(val) < 1.0e-30f) return std::nullopt;
        }
        return cv;
      };

      for (u32 b = 0u; b < mod.blocks.size(); ++b) {
        if (!cfg.reachable[b]) continue;
        std::vector<u32> rebuilt;
        rebuilt.reserve(mod.blocks[b].instIndices.size());
        bool blockMutated = false;
        auto appendNewInst = [&](ValueType ty, PrecisionHint prec, auto payload) -> ValueId {
          const u32 newId = static_cast<u32>(mod.instructions.size());
          IrInstruction ni{};
          ni.result = ValueId{newId};
          ni.type = ty;
          ni.precision = prec;
          ni.payload = std::move(payload);
          mod.instructions.push_back(std::move(ni));
          if (originPreId != nullptr) originPreId->push_back(kInvalidId);
          replacement.push_back(ValueId{});
          rebuilt.push_back(newId);
          return ValueId{newId};
        };
        for (u32 instIdx : mod.blocks[b].instIndices) {
          const auto instSnap = mod.instructions[instIdx];
          if (!instSnap.dead && instSnap.type.isFloat()) {
            if (const auto* un = std::get_if<UnaryOp>(&instSnap.payload);
                un && (un->op == UnaryKind::Sin || un->op == UnaryKind::Cos) &&
                instSnap.type == ValueType::f32Ty(1u)) {
              if (const auto rawAngle = matchSincosRangeReduce(un->src)) {
                ValueId srcVal = rawAngle->first;
                if (mod.instructions[srcVal.id].type.lanes != 1u) {
                  srcVal = appendNewInst(ValueType::f32Ty(1u), instSnap.precision,
                                         ExtractLane{rawAngle->first, rawAngle->second});
                }
                mod.instructions[instIdx].payload = UnaryOp{un->op, srcVal};
                ++stats.simplifiedAlgebra;
                blockMutated = true;
              }
            } else if (const auto* tern = std::get_if<TernaryOp>(&instSnap.payload);
                       tern && tern->op == TernaryKind::Cmp &&
                       mod.instructions[tern->a.id].type == instSnap.type) {
              // Peel a single Swizzle on `tern->a` (after Swizzle/WriteMaskMerge forwarding
              // exposes `Swizzle(Add/Sub, swz)` such as `(-depth + 0.0001f).wwww`).
              ValueId condBase = tern->a;
              std::optional<Swizzle> outerSwz;
              if (const auto* swz = std::get_if<Swizzle>(&mod.instructions[condBase.id].payload);
                  swz && swz->outLanes == instSnap.type.lanes &&
                  mod.instructions[swz->src.id].type == instSnap.type) {
                outerSwz = *swz;
                condBase = swz->src;
              }
              if (const auto* cbinPtr =
                      std::get_if<BinaryOp>(&mod.instructions[condBase.id].payload);
                  cbinPtr && (cbinPtr->op == BinaryKind::Add || cbinPtr->op == BinaryKind::Sub) &&
                  mod.instructions[cbinPtr->lhs.id].type == instSnap.type &&
                  mod.instructions[cbinPtr->rhs.id].type == instSnap.type) {
                // Copy by value before `makeConst`/`wrapVar` call `appendNewInst` and may
                // reallocate `mod.instructions` (A7-P0-S1).
                const BinaryOp cbin = *cbinPtr;
                const u8 lanes = instSnap.type.lanes;
                auto makeConst = [&](std::array<float, 4> vals, bool negate) -> ValueId {
                  std::array<float, 4> out{};
                  for (u8 c = 0u; c < lanes && c < 4u; ++c) {
                    const u8 srcL = outerSwz ? (outerSwz->lanes[c] & 3u) : c;
                    out[c] = negate ? -vals[srcL] : vals[srcL];
                  }
                  if (lanes == 1u) {
                    return appendNewInst(instSnap.type, instSnap.precision, ConstFloat{out[0]});
                  }
                  return appendNewInst(instSnap.type, instSnap.precision, ConstFloat4{out});
                };
                auto wrapVar = [&](ValueId x) -> ValueId {
                  if (!outerSwz) return x;
                  Swizzle s = *outerSwz;
                  s.src = x;
                  return appendNewInst(instSnap.type, instSnap.precision, s);
                };
                auto tryUnwrapNeg = [&](ValueId x) -> std::optional<ValueId> {
                  if (const auto* nu = std::get_if<UnaryOp>(&mod.instructions[x.id].payload);
                      nu && nu->op == UnaryKind::Neg &&
                      mod.instructions[nu->src.id].type == instSnap.type) {
                    return nu->src;
                  }
                  return std::nullopt;
                };

                ValueId geLhs{};
                ValueId geRhs{};
                if (cbin.op == BinaryKind::Add) {
                  if (auto rk = isSafeCmpConst(cbin.rhs, lanes)) {
                    if (auto nx = tryUnwrapNeg(cbin.lhs)) {
                      // (-x + k) >= 0  <=>  k >= x
                      geLhs = makeConst(*rk, false);
                      geRhs = wrapVar(*nx);
                    } else {
                      // (x + k) >= 0   <=>  x >= -k
                      geLhs = wrapVar(cbin.lhs);
                      geRhs = makeConst(*rk, true);
                    }
                  } else if (auto lk = isSafeCmpConst(cbin.lhs, lanes)) {
                    if (auto nx = tryUnwrapNeg(cbin.rhs)) {
                      // (k + -x) >= 0  <=>  k >= x
                      geLhs = makeConst(*lk, false);
                      geRhs = wrapVar(*nx);
                    } else {
                      // (k + x) >= 0   <=>  x >= -k
                      geLhs = wrapVar(cbin.rhs);
                      geRhs = makeConst(*lk, true);
                    }
                  }
                } else if (cbin.op == BinaryKind::Sub) {
                  if (auto rk = isSafeCmpConst(cbin.rhs, lanes)) {
                    // (x - k) >= 0  <=>  x >= k
                    geLhs = wrapVar(cbin.lhs);
                    geRhs = makeConst(*rk, false);
                  } else if (auto lk = isSafeCmpConst(cbin.lhs, lanes)) {
                    // (k - x) >= 0  <=>  k >= x
                    geLhs = makeConst(*lk, false);
                    geRhs = wrapVar(cbin.rhs);
                  }
                }
                if (geLhs.valid() && geRhs.valid()) {
                  const ValueId geVal = appendNewInst(ValueType::boolTy(lanes), instSnap.precision,
                                                      BinaryOp{BinaryKind::Ge, geLhs, geRhs});
                  mod.instructions[instIdx].payload =
                      TernaryOp{TernaryKind::Select, geVal, tern->b, tern->c};
                  ++stats.simplifiedAlgebra;
                  blockMutated = true;
                }
              }
            }
          }
          rebuilt.push_back(instIdx);
        }
        if (blockMutated) {
          mod.blocks[b].instIndices = std::move(rebuilt);
        }
      }
    }

    // Build dominator tree children for scoped CSE.
    std::vector<std::vector<u32>> domChildren(mod.blocks.size());
    for (u32 b = 1u; b < mod.blocks.size(); ++b) {
      if (cfg.reachable[b] && cfg.idom[b] != kInvalidId && cfg.idom[b] != b) {
        domChildren[cfg.idom[b]].push_back(b);
      }
    }

    std::unordered_map<std::string, ValueId> cseTable;
    auto visitDom = [&](auto& self, u32 b) -> void {
      std::vector<std::string> pushedKeys;
      for (u32 instIdx : mod.blocks[b].instIndices) {
        auto& inst = mod.instructions[instIdx];
        if (inst.dead) {
          continue;
        }
        rewriteUses(inst);

        if (opts.enableAlgebraicSimplification && !inst.type.isVoid()) {
          auto isAllVal = [&](ValueId v, float target) -> bool {
            const auto cv = asConstFloatVec(mod, v);
            if (!cv) return false;
            const u8 lanes = mod.instructions[v.id].type.lanes;
            for (u8 c = 0u; c < lanes && c < 4u; ++c) {
              if ((*cv)[c] != target) return false;
            }
            return true;
          };
          if (auto* swz = std::get_if<Swizzle>(&inst.payload)) {
            bool forwarded = true;
            for (u32 hop = 0u; hop < 8u && forwarded; ++hop) {
              forwarded = false;
              const auto& srcPayload = mod.instructions[swz->src.id].payload;
              if (const auto* inner = std::get_if<Swizzle>(&srcPayload)) {
                bool validCompose = true;
                for (u8 k = 0u; k < swz->outLanes && k < 4u; ++k) {
                  if ((swz->lanes[k] & 3u) >= inner->outLanes) {
                    validCompose = false;
                    break;
                  }
                }
                if (validCompose) {
                  for (u8 k = 0u; k < swz->outLanes && k < 4u; ++k) {
                    swz->lanes[k] = inner->lanes[swz->lanes[k] & 3u];
                  }
                  swz->src = inner->src;
                  forwarded = true;
                  ++stats.simplifiedAlgebra;
                }
              } else if (const auto* wm = std::get_if<WriteMaskMerge>(&srcPayload)) {
                bool allFromVal = true;
                bool allFromBase = true;
                for (u8 k = 0u; k < swz->outLanes && k < 4u; ++k) {
                  const u8 bit = static_cast<u8>(1u << (swz->lanes[k] & 3u));
                  if ((wm->mask & bit) != 0u) {
                    allFromBase = false;
                  } else {
                    allFromVal = false;
                  }
                }
                if (allFromVal) {
                  swz->src = wm->value;
                  forwarded = true;
                  ++stats.simplifiedAlgebra;
                } else if (allFromBase) {
                  swz->src = wm->base;
                  forwarded = true;
                  ++stats.simplifiedAlgebra;
                }
              }
            }
            if (swz->outLanes == mod.instructions[swz->src.id].type.lanes) {
              bool isIdentity = true;
              for (u8 k = 0u; k < swz->outLanes && k < 4u; ++k) {
                if (swz->lanes[k] != k) {
                  isIdentity = false;
                  break;
                }
              }
              if (isIdentity) {
                replacement[instIdx] = swz->src;
                ++stats.simplifiedAlgebra;
                continue;
              }
            }
          } else if (auto* wm = std::get_if<WriteMaskMerge>(&inst.payload)) {
            if (wm->mask == 0xfu) {
              replacement[instIdx] = wm->value;
              ++stats.simplifiedAlgebra;
              continue;
            }
            if (wm->mask == 0u || wm->base == wm->value) {
              replacement[instIdx] = wm->base;
              ++stats.simplifiedAlgebra;
              continue;
            }
            // R-VERIF-28.1 (writeMaskMerge_reductions_exact):
            // 1) Outer write shadows inner WriteMaskMerge in `base`: drop inner write.
            if (wm->base.valid() && wm->base.id < mod.instructions.size()) {
              if (const auto* innerBase =
                      std::get_if<WriteMaskMerge>(&mod.instructions[wm->base.id].payload);
                  innerBase && generated::writeMaskShadowsInner(innerBase->mask, wm->mask)) {
                wm->base = innerBase->base;
                ++stats.simplifiedAlgebra;
              }
            }
            // 2) Inner WriteMaskMerge in `value` covers every lane of `wm->mask`: bypass inner base.
            if (wm->value.valid() && wm->value.id < mod.instructions.size()) {
              if (const auto* innerVal =
                      std::get_if<WriteMaskMerge>(&mod.instructions[wm->value.id].payload);
                  innerVal && generated::writeMaskShadowsInner(wm->mask, innerVal->mask)) {
                wm->value = innerVal->value;
                ++stats.simplifiedAlgebra;
              }
            }
            if (wm->base == wm->value) {
              replacement[instIdx] = wm->base;
              ++stats.simplifiedAlgebra;
              continue;
            }
          } else if (auto* ex = std::get_if<ExtractLane>(&inst.payload)) {
            // Chase through WriteMaskMerge and Swizzle chains to expose direct ConstructVec lanes.
            bool forwarded = true;
            for (u32 hop = 0u; hop < 8u && forwarded; ++hop) {
              forwarded = false;
              const auto& srcPayload = mod.instructions[ex->src.id].payload;
              if (const auto* wm = std::get_if<WriteMaskMerge>(&srcPayload)) {
                ex->src = ((wm->mask & (1u << ex->lane)) != 0u) ? wm->value : wm->base;
                forwarded = true;
                ++stats.simplifiedAlgebra;
              } else if (const auto* swz = std::get_if<Swizzle>(&srcPayload)) {
                if (ex->lane < swz->outLanes) {
                  ex->lane = swz->lanes[ex->lane];
                  ex->src = swz->src;
                  forwarded = true;
                  ++stats.simplifiedAlgebra;
                }
              }
            }
            if (const auto* cv = std::get_if<ConstructVec>(&mod.instructions[ex->src.id].payload)) {
              if (ex->lane < cv->count) {
                replacement[instIdx] = cv->elems[ex->lane];
                ++stats.simplifiedAlgebra;
                continue;
              }
            }
          } else if (const auto* un = std::get_if<UnaryOp>(&inst.payload)) {
            const u8 fullMask = static_cast<u8>((1u << inst.type.lanes) - 1u);
            if (un->op == UnaryKind::Abs && inst.type.isFloat() &&
                mod.instructions[un->src.id].type == inst.type &&
                isProvenLowerBoundAtLeast(mod, un->src, fullMask, 0.0f)) {
              // abs(x) -> x when x is statically proven >= 0 (e.g. dot(v, v), saturate, sqr).
              replacement[instIdx] = un->src;
              ++stats.simplifiedAlgebra;
              continue;
            }
            if (const auto* inner = std::get_if<UnaryOp>(&mod.instructions[un->src.id].payload)) {
              if (un->op == UnaryKind::Neg && inner->op == UnaryKind::Neg) {
                replacement[instIdx] = inner->src;
                ++stats.simplifiedAlgebra;
                continue;
              }
              if ((un->op == UnaryKind::Abs && inner->op == UnaryKind::Abs) ||
                  (un->op == UnaryKind::Saturate && inner->op == UnaryKind::Saturate)) {
                replacement[instIdx] = un->src;
                ++stats.simplifiedAlgebra;
                continue;
              }
              if (un->op == UnaryKind::Abs && inner->op == UnaryKind::Neg &&
                  mod.instructions[inner->src.id].type == inst.type) {
                // abs(-x) -> abs(x) (bit-exact IEEE-754 identity, exposes CSE with abs(x)).
                inst.payload = UnaryOp{UnaryKind::Abs, inner->src};
                ++stats.simplifiedAlgebra;
              } else if (un->op == UnaryKind::Rcp && inner->op == UnaryKind::Rsq &&
                         inst.type.isFloat() && mod.instructions[inner->src.id].type == inst.type &&
                         isProvenLowerBoundAtLeast(mod, inner->src, fullMask, 0.0f)) {
                // D3D9 SM2/3 length(v) idiom: rcp(rsq(x)) -> sqrt(x) for proven x >= 0.
                // Handles x == 0 identically (rcp(rsq(0)) = rcp(+inf) = 0 = sqrt(0))
                // and replaces the 7-op IEEE RCP guard + serial dependency with 1 fast_sqrt.
                inst.payload = UnaryOp{UnaryKind::Sqrt, inner->src};
                ++stats.simplifiedAlgebra;
              }
            } else if (un->op == UnaryKind::Neg && inst.type.isFloat()) {
              if (const auto* innerBin =
                      std::get_if<BinaryOp>(&mod.instructions[un->src.id].payload);
                  innerBin &&
                  (innerBin->op == BinaryKind::Min || innerBin->op == BinaryKind::Max) &&
                  mod.instructions[un->src.id].type == inst.type) {
                const auto* negL =
                    std::get_if<UnaryOp>(&mod.instructions[innerBin->lhs.id].payload);
                const auto* negR =
                    std::get_if<UnaryOp>(&mod.instructions[innerBin->rhs.id].payload);
                if (negL && negL->op == UnaryKind::Neg && negR && negR->op == UnaryKind::Neg &&
                    mod.instructions[negL->src.id].type == inst.type &&
                    mod.instructions[negR->src.id].type == inst.type) {
                  // -max(-a, -b) -> min(a, b) and -min(-a, -b) -> max(a, b).
                  const BinaryKind flipped =
                      (innerBin->op == BinaryKind::Max) ? BinaryKind::Min : BinaryKind::Max;
                  inst.payload = BinaryOp{flipped, negL->src, negR->src};
                  ++stats.simplifiedAlgebra;
                }
              }
            }
          } else if (const auto* bin = std::get_if<BinaryOp>(&inst.payload)) {
            if (inst.type.isFloat()) {
              if (bin->op == BinaryKind::Add) {
                if (isAllVal(bin->rhs, 0.0f)) {
                  replacement[instIdx] = bin->lhs;
                  ++stats.simplifiedAlgebra;
                  continue;
                }
                if (isAllVal(bin->lhs, 0.0f)) {
                  replacement[instIdx] = bin->rhs;
                  ++stats.simplifiedAlgebra;
                  continue;
                }
              } else if (bin->op == BinaryKind::Sub) {
                if (isAllVal(bin->rhs, 0.0f)) {
                  replacement[instIdx] = bin->lhs;
                  ++stats.simplifiedAlgebra;
                  continue;
                }
              } else if (bin->op == BinaryKind::Min) {
                if (bin->lhs == bin->rhs) {
                  replacement[instIdx] = bin->lhs;
                  ++stats.simplifiedAlgebra;
                  continue;
                }
                // Min(Max(x, 0), 1) -> Saturate(x) (free .sat modifier on Apple AGX).
                auto tryMinMaxSat = [&](ValueId maybeMax, ValueId maybeOne) -> bool {
                  if (!isAllVal(maybeOne, 1.0f)) return false;
                  const auto& mInst = mod.instructions[maybeMax.id];
                  if (mInst.type != inst.type) return false;
                  if (const auto* mx = std::get_if<BinaryOp>(&mInst.payload);
                      mx && mx->op == BinaryKind::Max) {
                    if (isAllVal(mx->rhs, 0.0f)) {
                      inst.payload = UnaryOp{UnaryKind::Saturate, mx->lhs};
                      ++stats.simplifiedAlgebra;
                      return true;
                    }
                    if (isAllVal(mx->lhs, 0.0f)) {
                      inst.payload = UnaryOp{UnaryKind::Saturate, mx->rhs};
                      ++stats.simplifiedAlgebra;
                      return true;
                    }
                  }
                  return false;
                };
                if (!tryMinMaxSat(bin->lhs, bin->rhs)) {
                  (void)tryMinMaxSat(bin->rhs, bin->lhs);
                }
              } else if (bin->op == BinaryKind::Max) {
                if (bin->lhs == bin->rhs) {
                  replacement[instIdx] = bin->lhs;
                  ++stats.simplifiedAlgebra;
                  continue;
                }
                // Max(Min(x, 1), 0) -> Saturate(x).
                auto tryMaxMinSat = [&](ValueId maybeMin, ValueId maybeZero) -> bool {
                  if (!isAllVal(maybeZero, 0.0f)) return false;
                  const auto& mInst = mod.instructions[maybeMin.id];
                  if (mInst.type != inst.type) return false;
                  if (const auto* mn = std::get_if<BinaryOp>(&mInst.payload);
                      mn && mn->op == BinaryKind::Min) {
                    if (isAllVal(mn->rhs, 1.0f)) {
                      inst.payload = UnaryOp{UnaryKind::Saturate, mn->lhs};
                      ++stats.simplifiedAlgebra;
                      return true;
                    }
                    if (isAllVal(mn->lhs, 1.0f)) {
                      inst.payload = UnaryOp{UnaryKind::Saturate, mn->rhs};
                      ++stats.simplifiedAlgebra;
                      return true;
                    }
                  }
                  return false;
                };
                if (!tryMaxMinSat(bin->lhs, bin->rhs)) {
                  (void)tryMaxMinSat(bin->rhs, bin->lhs);
                }
              } else if (bin->op == BinaryKind::Pow) {
                // R-VERIF-28.3 (opt_pow_strength_reduction_sound): only sound on Metal
                // when base is proven >= 0.0f.
                if (isProvenLowerBoundAtLeast(mod, bin->lhs, 0xfu, 0.0f)) {
                  const auto cv = asConstFloatVec(mod, bin->rhs);
                  if (cv) {
                    const float f = (*cv)[0];
                    if (std::isfinite(f) && f >= 1.0f && f <= 16.0f && std::floor(f) == f &&
                        isAllVal(bin->rhs, f)) {
                      const auto kind = generated::classifyPowStrengthReduce(static_cast<u32>(f));
                      if (kind == generated::PowStrengthReduceKind::Identity) {
                        replacement[instIdx] = bin->lhs;
                        ++stats.simplifiedAlgebra;
                        continue;
                      }
                      if (kind == generated::PowStrengthReduceKind::Square) {
                        inst.payload = BinaryOp{BinaryKind::Mul, bin->lhs, bin->lhs};
                        ++stats.simplifiedAlgebra;
                      }
                    }
                  }
                }
              } else if (bin->op == BinaryKind::Mul) {
                if (isAllVal(bin->rhs, 1.0f)) {
                  replacement[instIdx] = bin->lhs;
                  ++stats.simplifiedAlgebra;
                  continue;
                }
                if (isAllVal(bin->lhs, 1.0f)) {
                  replacement[instIdx] = bin->rhs;
                  ++stats.simplifiedAlgebra;
                  continue;
                }
              }
            }
          } else if (const auto* tern = std::get_if<TernaryOp>(&inst.payload)) {
            if (tern->op == TernaryKind::Select) {
              if (auto cb = asConstBool(mod, tern->a)) {
                replacement[instIdx] = *cb ? tern->b : tern->c;
                ++stats.simplifiedAlgebra;
                continue;
              }
              if (tern->b == tern->c) {
                replacement[instIdx] = tern->b;
                ++stats.simplifiedAlgebra;
                continue;
              }
            } else if (tern->op == TernaryKind::Mad) {
              if (isAllVal(tern->a, 0.0f) || isAllVal(tern->b, 0.0f)) {
                replacement[instIdx] = tern->c;
                ++stats.simplifiedAlgebra;
                continue;
              }
              if (isAllVal(tern->c, 0.0f)) {
                inst.payload = BinaryOp{BinaryKind::Mul, tern->a, tern->b};
                ++stats.simplifiedAlgebra;
              }
            } else if (tern->op == TernaryKind::Lrp) {
              if (isAllVal(tern->a, 0.0f)) {
                replacement[instIdx] = tern->c;
                ++stats.simplifiedAlgebra;
                continue;
              }
              if (isAllVal(tern->a, 1.0f) || tern->b == tern->c) {
                replacement[instIdx] = tern->b;
                ++stats.simplifiedAlgebra;
                continue;
              }
            }
          }
        }

        if (opts.enableCse && !inst.type.isVoid() && isPureInstruction(inst.payload)) {
          const std::string key = makeCseKey(inst);
          auto it = cseTable.find(key);
          if (it != cseTable.end()) {
            replacement[instIdx] = it->second;
            ++stats.cseEliminated;
            continue;
          }
          cseTable.emplace(key, inst.result);
          pushedKeys.push_back(key);
        }
      }
      if (auto* cbr = std::get_if<CondBranch>(&mod.blocks[b].terminator)) {
        cbr->cond = resolve(cbr->cond);
      }
      for (u32 child : domChildren[b]) {
        self(self, child);
      }
      for (const auto& k : pushedKeys) {
        cseTable.erase(k);
      }
    };

    visitDom(visitDom, 0u);
    // Final pass over Phis in case back/forward edges resolved later in dom walk.
    for (auto& bb : mod.blocks) {
      for (u32 instIdx : bb.instIndices) {
        if (std::holds_alternative<Phi>(mod.instructions[instIdx].payload)) {
          rewriteUses(mod.instructions[instIdx]);
        }
      }
    }
  }

  auto syncStructuredIfConds = [&](auto& self, std::vector<StructuredNode>& nodes) -> void {
    for (auto& node : nodes) {
      if (auto* ifn = std::get_if<IfNode>(&node)) {
        if (ifn->condBlock.valid() && ifn->condBlock.id < mod.blocks.size()) {
          if (const auto* cbr =
                  std::get_if<CondBranch>(&mod.blocks[ifn->condBlock.id].terminator)) {
            ifn->cond = cbr->cond;
          }
        }
        self(self, ifn->thenBody);
        self(self, ifn->elseBody);
      } else if (auto* ln = std::get_if<LoopNode>(&node)) {
        if (ln->header.valid() && ln->header.id < mod.blocks.size()) {
          if (const auto* cbr = std::get_if<CondBranch>(&mod.blocks[ln->header.id].terminator)) {
            ln->continueCond = cbr->cond;
          }
        }
        self(self, ln->body);
      } else if (auto* bn = std::get_if<BreakNode>(&node)) {
        if (bn->cond.has_value() && bn->condBlock.valid() && bn->condBlock.id < mod.blocks.size()) {
          if (const auto* cbr = std::get_if<CondBranch>(&mod.blocks[bn->condBlock.id].terminator)) {
            *bn->cond = cbr->cond;
          }
        }
      } else if (auto* cn = std::get_if<CallNode>(&node)) {
        self(self, cn->body);
      }
    }
  };
  syncStructuredIfConds(syncStructuredIfConds, mod.structuredBody);

  // Pass 3: Dead-branch folding for CondBranch on constant Bool.
  if (opts.enableDeadBranchElimination) {
    bool foldedAny = false;
    std::map<u32, bool> foldedIfDecision;
    for (u32 b = 0; b < mod.blocks.size(); ++b) {
      if (auto* cbr = std::get_if<CondBranch>(&mod.blocks[b].terminator)) {
        if (auto cb = asConstBool(mod, cbr->cond)) {
          // Do not fold loop-header condition away cleanly unless supported; skip LoopNode headers safely.
          bool isLoopHdr = false;
          auto checkHdr = [&](auto& self, const std::vector<StructuredNode>& ns) -> void {
            for (const auto& sn : ns) {
              if (const auto* l = std::get_if<LoopNode>(&sn)) {
                if (l->header.id == b) isLoopHdr = true;
                self(self, l->body);
              } else if (const auto* i = std::get_if<IfNode>(&sn)) {
                self(self, i->thenBody);
                self(self, i->elseBody);
              } else if (const auto* c = std::get_if<CallNode>(&sn)) {
                self(self, c->body);
              }
            }
          };
          checkHdr(checkHdr, mod.structuredBody);
          if (!isLoopHdr) {
            foldedIfDecision[b] = *cb;
            const BlockId liveTarget = *cb ? cbr->thenBlock : cbr->elseBlock;
            mod.blocks[b].terminator = Branch{liveTarget};
            ++stats.deadBranchesFolded;
            foldedAny = true;
          }
        }
      }
    }
    if (foldedAny) {
      const CfgAnalysis cfg = analyzeCfg(mod);
      auto simplifyNodes = [&](auto& self, std::vector<StructuredNode>& nodes) -> void {
        std::vector<StructuredNode> outNodes;
        outNodes.reserve(nodes.size());
        for (auto& node : nodes) {
          if (auto* bn = std::get_if<BlockNode>(&node)) {
            if (bn->block.valid() && bn->block.id < cfg.reachable.size() &&
                !cfg.reachable[bn->block.id]) {
              continue;
            }
          } else if (auto* ifn = std::get_if<IfNode>(&node)) {
            if (ifn->condBlock.valid() && ifn->condBlock.id < cfg.reachable.size() &&
                !cfg.reachable[ifn->condBlock.id]) {
              continue;
            }
            self(self, ifn->thenBody);
            self(self, ifn->elseBody);
            if (ifn->condBlock.valid()) {
              if (auto dit = foldedIfDecision.find(ifn->condBlock.id);
                  dit != foldedIfDecision.end()) {
                auto& chosen = dit->second ? ifn->thenBody : ifn->elseBody;
                for (auto& ch : chosen) {
                  outNodes.push_back(std::move(ch));
                }
                continue;
              }
            }
          } else if (auto* ln = std::get_if<LoopNode>(&node)) {
            if (ln->header.valid() && ln->header.id < cfg.reachable.size() &&
                !cfg.reachable[ln->header.id]) {
              continue;
            }
            self(self, ln->body);
          } else if (auto* cn = std::get_if<CallNode>(&node)) {
            self(self, cn->body);
            if (cn->body.empty()) {
              continue;
            }
          } else if (auto* crn = std::get_if<CallRetNode>(&node)) {
            if (crn->fromBlock.valid() && crn->fromBlock.id < cfg.reachable.size() &&
                !cfg.reachable[crn->fromBlock.id]) {
              continue;
            }
          } else if (auto* rn = std::get_if<ReturnNode>(&node)) {
            if (rn->fromBlock.valid() && rn->fromBlock.id < cfg.reachable.size() &&
                !cfg.reachable[rn->fromBlock.id]) {
              continue;
            }
          } else if (auto* bn = std::get_if<BreakNode>(&node)) {
            if (bn->fromBlock.valid() && bn->fromBlock.id < cfg.reachable.size() &&
                !cfg.reachable[bn->fromBlock.id]) {
              continue;
            }
            if (bn->cond.has_value() && bn->condBlock.valid()) {
              if (auto dit = foldedIfDecision.find(bn->condBlock.id);
                  dit != foldedIfDecision.end() && dit->second) {
                // Folded constant-true conditional break: emit `BlockNode{fromBlock}` so its
                // `Branch{exitBlock}` emits the break-edge phi copies, then an unconditional break.
                outNodes.push_back(BlockNode{bn->fromBlock});
                outNodes.push_back(
                    BreakNode{bn->fromBlock, bn->exitBlock, std::nullopt, BlockId{}});
                continue;
              }
            }
          }
          outNodes.push_back(std::move(node));
        }
        nodes = std::move(outNodes);
      };
      simplifyNodes(simplifyNodes, mod.structuredBody);

      std::vector<ValueId> singlePhiRepl(mod.instructions.size(), ValueId{});
      for (u32 b = 0; b < mod.blocks.size(); ++b) {
        if (!cfg.reachable[b]) {
          mod.blocks[b].instIndices.clear();
          mod.blocks[b].terminator = Return{};
          continue;
        }
        for (u32 instIdx : mod.blocks[b].instIndices) {
          if (auto* phi = std::get_if<Phi>(&mod.instructions[instIdx].payload)) {
            std::vector<std::pair<BlockId, ValueId>> filtered;
            for (const auto& edge : phi->incoming) {
              if (std::find(cfg.preds[b].begin(), cfg.preds[b].end(), edge.first.id) !=
                  cfg.preds[b].end()) {
                filtered.push_back(edge);
              }
            }
            phi->incoming = std::move(filtered);
            if (phi->incoming.size() == 1u) {
              singlePhiRepl[instIdx] = phi->incoming[0].second;
            }
          }
        }
      }
      auto resolvePhi = [&](ValueId& v) {
        while (v.valid() && v.id < singlePhiRepl.size() && singlePhiRepl[v.id].valid()) {
          v = singlePhiRepl[v.id];
        }
      };
      for (auto& inst : mod.instructions) {
        std::visit(Overloaded{
                       [](ConstFloat&) {},
                       [](ConstFloat4&) {},
                       [](ConstInt&) {},
                       [](ConstUInt&) {},
                       [](ConstBool&) {},
                       [](LoadInput&) {},
                       [&](LoadConstFloat& x) {
                         if (x.relAddr) resolvePhi(*x.relAddr);
                       },
                       [](LoadConstInt&) {},
                       [](LoadConstBool&) {},
                       [&](LoadScratch& x) { resolvePhi(x.index); },
                       [&](StoreScratch& x) {
                         resolvePhi(x.index);
                         resolvePhi(x.value);
                       },
                       [&](UnaryOp& x) { resolvePhi(x.src); },
                       [&](BinaryOp& x) {
                         resolvePhi(x.lhs);
                         resolvePhi(x.rhs);
                       },
                       [&](TernaryOp& x) {
                         resolvePhi(x.a);
                         resolvePhi(x.b);
                         resolvePhi(x.c);
                       },
                       [&](Swizzle& x) { resolvePhi(x.src); },
                       [&](ExtractLane& x) { resolvePhi(x.src); },
                       [&](ConstructVec& x) {
                         for (u8 i = 0; i < x.count && i < 4u; ++i)
                           resolvePhi(x.elems[i]);
                       },
                       [&](WriteMaskMerge& x) {
                         resolvePhi(x.base);
                         resolvePhi(x.value);
                       },
                       [&](SampleTex& x) {
                         resolvePhi(x.coord);
                         if (x.biasOrLod) resolvePhi(*x.biasOrLod);
                         if (x.ddx) resolvePhi(*x.ddx);
                         if (x.ddy) resolvePhi(*x.ddy);
                       },
                       [&](Discard& x) {
                         if (x.condition) resolvePhi(*x.condition);
                       },
                       [&](StoreOutput& x) { resolvePhi(x.value); },
                       [&](LoadRuntimeUniform&) {},
                       [&](LoadFunctionConstant&) {},
                       [&](LoadVertexStream&) {},
                       [&](Phi& x) {
                         for (auto& [_, val] : x.incoming)
                           resolvePhi(val);
                       },
                   },
                   inst.payload);
      }
      for (auto& bb : mod.blocks) {
        if (auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
          resolvePhi(cbr->cond);
        }
      }
    }
  }
  syncStructuredIfConds(syncStructuredIfConds, mod.structuredBody);

  // Pass 3.5: Single-use Mul + Add/Sub -> FMA (TernaryKind::Mad) fusion.
  if (opts.enableAlgebraicSimplification) {
    std::vector<u32> useCount(mod.instructions.size(), 0u);
    std::vector<ValueId> ops;
    for (u32 b = 0; b < mod.blocks.size(); ++b) {
      for (u32 instIdx : mod.blocks[b].instIndices) {
        const auto& inst = mod.instructions[instIdx];
        if (inst.dead) continue;
        ops.clear();
        collectOperands(inst.payload, ops);
        for (ValueId v : ops) {
          if (v.valid() && v.id < useCount.size()) {
            ++useCount[v.id];
          }
        }
      }
      if (const auto* cbr = std::get_if<CondBranch>(&mod.blocks[b].terminator)) {
        if (cbr->cond.valid() && cbr->cond.id < useCount.size()) {
          ++useCount[cbr->cond.id];
        }
      }
    }
    auto matchSingleUseMul = [&](ValueId v, const IrInstruction& user, ValueId& outA,
                                 ValueId& outB) -> bool {
      if (!v.valid() || v.id >= mod.instructions.size() || useCount[v.id] != 1u) {
        return false;
      }
      const auto& prod = mod.instructions[v.id];
      if (prod.dead || prod.type != user.type || prod.precision != user.precision) {
        return false;
      }
      const auto* bin = std::get_if<BinaryOp>(&prod.payload);
      if (!bin || bin->op != BinaryKind::Mul) {
        return false;
      }
      outA = bin->lhs;
      outB = bin->rhs;
      return true;
    };
    for (u32 b = 0; b < mod.blocks.size(); ++b) {
      for (u32 instIdx : mod.blocks[b].instIndices) {
        auto& inst = mod.instructions[instIdx];
        if (inst.dead || !inst.type.isFloat()) continue;
        const auto* bin = std::get_if<BinaryOp>(&inst.payload);
        if (!bin) continue;
        ValueId a{};
        ValueId bm{};
        if (bin->op == BinaryKind::Add) {
          if (matchSingleUseMul(bin->lhs, inst, a, bm)) {
            useCount[bin->lhs.id] = 0u;
            inst.payload = TernaryOp{TernaryKind::Mad, a, bm, bin->rhs};
            ++stats.simplifiedAlgebra;
          } else if (matchSingleUseMul(bin->rhs, inst, a, bm)) {
            useCount[bin->rhs.id] = 0u;
            inst.payload = TernaryOp{TernaryKind::Mad, a, bm, bin->lhs};
            ++stats.simplifiedAlgebra;
          }
        } else if (bin->op == BinaryKind::Sub && matchSingleUseMul(bin->lhs, inst, a, bm) &&
                   bin->rhs.valid() && bin->rhs.id < mod.instructions.size()) {
          const auto& rhsInst = mod.instructions[bin->rhs.id];
          const auto* neg = std::get_if<UnaryOp>(&rhsInst.payload);
          if (!rhsInst.dead && neg && neg->op == UnaryKind::Neg && rhsInst.type == inst.type &&
              rhsInst.precision == inst.precision) {
            useCount[bin->lhs.id] = 0u;
            inst.payload = TernaryOp{TernaryKind::Mad, a, bm, neg->src};
            ++stats.simplifiedAlgebra;
          }
        } else if (bin->op == BinaryKind::Sub && matchSingleUseMul(bin->rhs, inst, a, bm)) {
          const auto& aInst = mod.instructions[a.id];
          const auto& bInst = mod.instructions[bm.id];
          if (const auto* negA = std::get_if<UnaryOp>(&aInst.payload);
              !aInst.dead && negA && negA->op == UnaryKind::Neg &&
              mod.instructions[negA->src.id].type == inst.type &&
              aInst.precision == inst.precision) {
            useCount[bin->rhs.id] = 0u;
            inst.payload = TernaryOp{TernaryKind::Mad, negA->src, bm, bin->lhs};
            ++stats.simplifiedAlgebra;
          } else if (const auto* negB = std::get_if<UnaryOp>(&bInst.payload);
                     !bInst.dead && negB && negB->op == UnaryKind::Neg &&
                     mod.instructions[negB->src.id].type == inst.type &&
                     bInst.precision == inst.precision) {
            useCount[bin->rhs.id] = 0u;
            inst.payload = TernaryOp{TernaryKind::Mad, a, negB->src, bin->lhs};
            ++stats.simplifiedAlgebra;
          }
        }
      }
    }
  }

  // Pass 3.75: Backward Demanded-Lanes Propagation & Dead-Lane Pruning.
  // Eliminates unused vector lanes across WriteMaskMerge / ConstructVec before
  // Pass 4 DCE so dead `.zw` UV math or unused alpha calculations disappear.
  if (opts.enableDce && opts.enableAlgebraicSimplification) {
    const std::vector<u8> demanded = computeIrDemandedLaneMasks(mod);
    std::vector<ValueId> laneReplace(mod.instructions.size(), ValueId{});
    ValueId zeroF32Id{};
    bool createdZeroF32 = false;
    auto ensureZeroF32 = [&]() -> ValueId {
      if (zeroF32Id.valid()) return zeroF32Id;
      const u32 id = static_cast<u32>(mod.instructions.size());
      IrInstruction zeroInst{};
      zeroInst.result = ValueId{id};
      zeroInst.type = ValueType::f32Ty(1u);
      zeroInst.payload = ConstFloat{0.0f};
      mod.instructions.push_back(std::move(zeroInst));
      if (originPreId != nullptr) originPreId->push_back(kInvalidId);
      laneReplace.push_back(ValueId{});
      zeroF32Id = ValueId{id};
      createdZeroF32 = true;
      return zeroF32Id;
    };

    bool anyRewrite = false;
    for (u32 b = 0u; b < mod.blocks.size(); ++b) {
      for (u32 instIdx : mod.blocks[b].instIndices) {
        if (instIdx >= demanded.size()) continue;
        auto& inst = mod.instructions[instIdx];
        if (inst.dead) continue;
        const u8 dmask = demanded[instIdx];
        if (dmask == 0u) continue;
        if (const auto* wm = std::get_if<WriteMaskMerge>(&inst.payload)) {
          const u8 baseDemanded = static_cast<u8>(dmask & static_cast<u8>(~wm->mask));
          const u8 valDemanded = static_cast<u8>(dmask & wm->mask);
          if (baseDemanded == 0u && wm->value.valid() &&
              mod.instructions[wm->value.id].type == inst.type) {
            laneReplace[instIdx] = wm->value;
            anyRewrite = true;
            ++stats.deadLanesPruned;
          } else if (valDemanded == 0u && wm->base.valid() &&
                     mod.instructions[wm->base.id].type == inst.type) {
            laneReplace[instIdx] = wm->base;
            anyRewrite = true;
            ++stats.deadLanesPruned;
          }
        } else if (std::holds_alternative<ConstructVec>(inst.payload) &&
                   inst.type.scalar == ScalarType::Float32) {
          const u8 cnt = std::get<ConstructVec>(inst.payload).count;
          for (u8 k = 0u; k < cnt && k < 4u; ++k) {
            if ((dmask & static_cast<u8>(1u << k)) != 0u) continue;
            const ValueId elem = std::get<ConstructVec>(mod.instructions[instIdx].payload).elems[k];
            if (!elem.valid() || elem.id >= mod.instructions.size()) continue;
            if (std::holds_alternative<ConstFloat>(mod.instructions[elem.id].payload)) continue;
            const ValueId z = ensureZeroF32();
            std::get<ConstructVec>(mod.instructions[instIdx].payload).elems[k] = z;
            ++stats.deadLanesPruned;
          }
        }
      }
    }
    if (createdZeroF32) {
      mod.blocks[0].instIndices.insert(mod.blocks[0].instIndices.begin(), zeroF32Id.id);
    }
    if (anyRewrite) {
      auto resolveLane = [&](ValueId& v) {
        while (v.valid() && v.id < laneReplace.size() && laneReplace[v.id].valid()) {
          v = laneReplace[v.id];
        }
      };
      for (auto& inst : mod.instructions) {
        if (inst.dead) continue;
        std::visit(Overloaded{
                       [&](ConstFloat&) {},
                       [&](ConstFloat4&) {},
                       [&](ConstInt&) {},
                       [&](ConstUInt&) {},
                       [&](ConstBool&) {},
                       [&](LoadInput&) {},
                       [&](LoadConstFloat& x) {
                         if (x.relAddr) resolveLane(*x.relAddr);
                       },
                       [&](LoadConstInt&) {},
                       [&](LoadConstBool&) {},
                       [&](LoadScratch& x) { resolveLane(x.index); },
                       [&](StoreScratch& x) {
                         resolveLane(x.index);
                         resolveLane(x.value);
                       },
                       [&](UnaryOp& x) { resolveLane(x.src); },
                       [&](BinaryOp& x) {
                         resolveLane(x.lhs);
                         resolveLane(x.rhs);
                       },
                       [&](TernaryOp& x) {
                         resolveLane(x.a);
                         resolveLane(x.b);
                         resolveLane(x.c);
                       },
                       [&](Swizzle& x) { resolveLane(x.src); },
                       [&](ExtractLane& x) { resolveLane(x.src); },
                       [&](ConstructVec& x) {
                         for (u8 i = 0; i < x.count; ++i)
                           resolveLane(x.elems[i]);
                       },
                       [&](WriteMaskMerge& x) {
                         resolveLane(x.base);
                         resolveLane(x.value);
                       },
                       [&](SampleTex& x) {
                         resolveLane(x.coord);
                         if (x.biasOrLod) resolveLane(*x.biasOrLod);
                         if (x.ddx) resolveLane(*x.ddx);
                         if (x.ddy) resolveLane(*x.ddy);
                       },
                       [&](Discard& x) {
                         if (x.condition) resolveLane(*x.condition);
                       },
                       [&](StoreOutput& x) { resolveLane(x.value); },
                       [&](LoadRuntimeUniform&) {},
                       [&](LoadFunctionConstant&) {},
                       [&](LoadVertexStream&) {},
                       [&](Phi& x) {
                         for (auto& [_, val] : x.incoming)
                           resolveLane(val);
                       },
                   },
                   inst.payload);
      }
      for (auto& bb : mod.blocks) {
        if (auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
          resolveLane(cbr->cond);
        }
      }
    }
  }
  syncStructuredIfConds(syncStructuredIfConds, mod.structuredBody);

  // Pass 4: Worklist DCE from side-effecting roots.
  if (opts.enableDce) {
    const CfgAnalysis cfg = analyzeCfg(mod);
    std::vector<bool> alive(mod.instructions.size(), false);
    std::queue<u32> worklist;

    auto markAlive = [&](ValueId v) {
      if (v.valid() && v.id < alive.size() && !alive[v.id]) {
        alive[v.id] = true;
        worklist.push(v.id);
      }
    };

    for (u32 b = 0; b < mod.blocks.size(); ++b) {
      if (!cfg.reachable[b]) {
        continue;
      }
      for (u32 instIdx : mod.blocks[b].instIndices) {
        const auto& inst = mod.instructions[instIdx];
        if (inst.type.isVoid() || std::holds_alternative<LoadScratch>(inst.payload)) {
          alive[instIdx] = true;
          worklist.push(instIdx);
        }
      }
      if (const auto* cbr = std::get_if<CondBranch>(&mod.blocks[b].terminator)) {
        markAlive(cbr->cond);
      }
    }

    std::vector<ValueId> ops;
    while (!worklist.empty()) {
      const u32 idx = worklist.front();
      worklist.pop();
      ops.clear();
      collectOperands(mod.instructions[idx].payload, ops);
      for (ValueId v : ops) {
        markAlive(v);
      }
    }

    for (u32 i = 0; i < mod.instructions.size(); ++i) {
      if (!alive[i]) {
        mod.instructions[i].dead = true;
        ++stats.dceEliminated;
      }
    }
  }

  compactDeadInstructions(mod, originPreId);
  return stats;
}

IrOptStats optimizeSsaIrTracked(IrModule& mod, const IrOptOptions& opts,
                                std::vector<u32>* originPreId,
                                std::vector<u32>* outBlockToPre) {
  if (originPreId != nullptr) {
    originPreId->resize(mod.instructions.size());
    for (u32 i = 0u; i < mod.instructions.size(); ++i) {
      (*originPreId)[i] = i;
    }
  }
  if (outBlockToPre != nullptr) {
    outBlockToPre->resize(mod.blocks.size());
    for (u32 b = 0u; b < mod.blocks.size(); ++b) {
      (*outBlockToPre)[b] = b;
    }
  }
  IrOptStats total{};
  for (int iter = 0; iter < 2; ++iter) {
    const IrOptStats s = optimizeSsaIrOnce(mod, opts, originPreId);
    total.foldedConstants += s.foldedConstants;
    total.simplifiedAlgebra += s.simplifiedAlgebra;
    total.cseEliminated += s.cseEliminated;
    total.deadBranchesFolded += s.deadBranchesFolded;
    total.deadLanesPruned += s.deadLanesPruned;
    total.dceEliminated += s.dceEliminated;
    if (s.foldedConstants == 0u && s.simplifiedAlgebra == 0u && s.cseEliminated == 0u &&
        s.deadBranchesFolded == 0u && s.deadLanesPruned == 0u && s.dceEliminated == 0u) {
      break;
    }
  }
  return total;
}

IrOptStats optimizeSsaIr(IrModule& mod, const IrOptOptions& opts) {
  return optimizeSsaIrTracked(mod, opts, nullptr, nullptr);
}

IrOptStats optimizeSsaIrWithTrace(IrModule& mod, OptTranslationTrace& outTrace,
                                  const IrOptOptions& opts, bool fastMath) {
  const IrModule preIr = mod;
  std::vector<u32> originPreId;
  std::vector<u32> postToPreBlock;
  const IrOptStats stats = optimizeSsaIrTracked(mod, opts, &originPreId, &postToPreBlock);
  const std::vector<u8> demandedPost = computeIrDemandedLaneMasks(mod);
  const std::vector<std::vector<u32>> domPre = computeIrDominators(preIr);
  outTrace.fastMath = fastMath;
  outTrace.optTraceV1Text =
      serializeOptTraceV1(fastMath, preIr, mod, postToPreBlock, originPreId, demandedPost, domPre);
  return stats;
}

}  // namespace dxmt9::ir
