// @formal-binding: domain=shader lean=Dxmt9Semantics.OptSemantics
// @formal-binding: domain=shader lean=Dxmt9MslValidator.OptValidator
#include "shader/ir/dxmt9_shader_ir_trace.hpp"
#include "shader/generated/dxmt9_opt_tables.generated.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/ir/dxmt9_shader_ssa_internal.hpp"

#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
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
using detail::CseKey;
using detail::CseKeyHash;
using detail::isPureInstruction;
using detail::makeCseKey;
using ::dxmt9::util::Overloaded;

namespace {

std::vector<u8> computeIrDemandedLaneMasksWithCfg(const IrModule& mod, const CfgAnalysis& cfg,
                                                  generated::OptDemandPassKind pass) {
  std::vector<u8> demanded(mod.instructions.size(), 0u);
  if (mod.blocks.empty() || mod.instructions.empty()) {
    return demanded;
  }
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
    if (isPixelStage && mod.major == 1u && mod.minor < 4u && !hasAbi &&
        st.allowPs1StageProjection) {
      return 0xfu;
    }
    return generated::sampleTexDemandedCoordMaskForPass(
        pass, isPixelStage, mod.major, hasAbi, static_cast<std::uint32_t>(tt), abiShadowBit,
        static_cast<std::uint32_t>(st.kind), st.projected, st.biasOrLod.has_value());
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
              if (x.ps1BumpDelta) markDemand(*x.ps1BumpDelta, 0x3u);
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

bool isConstOneAt(const IrModule& mod, ValueId id, u8 lane) noexcept {
  if (!id.valid() || id.id >= mod.instructions.size()) {
    return false;
  }
  const auto& inst = mod.instructions[id.id];
  if (inst.dead || !inst.type.isFloat()) {
    return false;
  }
  constexpr u32 kOneBits = 0x3f800000u;
  if (const auto* c = std::get_if<ConstFloat>(&inst.payload)) {
    return std::bit_cast<u32>(c->value) == kOneBits;
  }
  if (const auto* c4 = std::get_if<ConstFloat4>(&inst.payload)) {
    return lane < 4u && std::bit_cast<u32>(c4->value[lane]) == kOneBits;
  }
  return false;
}

FloatInterval joinInterval(FloatInterval a, FloatInterval b) noexcept {
  FloatInterval out{};
  if (a.lb && b.lb) {
    out.lb = std::min(*a.lb, *b.lb);
  }
  if (a.ub && b.ub) {
    out.ub = std::max(*a.ub, *b.ub);
  }
  out.noNaN = a.noNaN && b.noNaN;
  return out;
}

bool isProvenAbsGe1e3ForLane(const IrModule& mod, ValueId v, u8 lane, int depth = 0) noexcept {
  if (depth > 12 || !v.valid() || v.id >= mod.instructions.size()) {
    return false;
  }
  const auto& inst = mod.instructions[v.id];
  if (inst.dead || inst.type.scalar != ScalarType::Float32 || lane >= inst.type.lanes) {
    return false;
  }
  return std::visit(
      Overloaded{
          [&](const ConstFloat& c) noexcept -> bool {
            return generated::f32BitsAbsGe1e3(std::bit_cast<u32>(c.value));
          },
          [&](const ConstFloat4& c) noexcept -> bool {
            return lane < 4u && generated::f32BitsAbsGe1e3(std::bit_cast<u32>(c.value[lane]));
          },
          [&](const LoadConstFloat& lcf) noexcept -> bool {
            if (lcf.relAddr.has_value() || mod.hasRuntimeConstWrites || lane >= 4u) {
              return false;
            }
            const auto it = mod.defFloats.find(lcf.index);
            if (it == mod.defFloats.end()) {
              return false;
            }
            return generated::f32BitsAbsGe1e3(std::bit_cast<u32>(it->second[lane]));
          },
          [&](const Swizzle& swz) noexcept -> bool {
            if (lane >= swz.outLanes || !swz.src.valid() || swz.src.id >= mod.instructions.size()) {
              return false;
            }
            const u8 sl = (mod.instructions[swz.src.id].type.lanes == 1u) ? 0u : swz.lanes[lane];
            return isProvenAbsGe1e3ForLane(mod, swz.src, sl, depth + 1);
          },
          [&](const ExtractLane& ex) noexcept -> bool {
            return isProvenAbsGe1e3ForLane(mod, ex.src, ex.lane, depth + 1);
          },
          [&](const ConstructVec& cv) noexcept -> bool {
            if (lane >= cv.count) return false;
            return isProvenAbsGe1e3ForLane(mod, cv.elems[lane], 0u, depth + 1);
          },
          [&](const WriteMaskMerge& wm) noexcept -> bool {
            const ValueId src = ((wm.mask & (1u << lane)) != 0u) ? wm.value : wm.base;
            return isProvenAbsGe1e3ForLane(mod, src, lane, depth + 1);
          },
          [&](const UnaryOp& u) noexcept -> bool {
            if (u.op == UnaryKind::Neg || u.op == UnaryKind::Abs) {
              return isProvenAbsGe1e3ForLane(mod, u.src, lane, depth + 1);
            }
            return false;
          },
          [](const auto&) noexcept -> bool { return false; },
      },
      inst.payload);
}

FloatInterval provenIntervalForLaneImpl(const IrModule& mod, ValueId v, u8 lane, int depth,
                                        std::array<u32, 16>& visited, u32 visitedCount) noexcept {
  if (depth > 12 || !v.valid() || v.id >= mod.instructions.size()) {
    return {};
  }
  const auto& inst = mod.instructions[v.id];
  if (inst.dead || inst.type.scalar != ScalarType::Float32 || lane >= inst.type.lanes) {
    return {};
  }
  auto constInterval = [](float val) noexcept -> FloatInterval {
    if (!std::isfinite(val)) {
      return {};
    }
    // Negative zero (-0.0f) has sign bit 1 and is not bit-exact non-negative
    // (e.g. abs(-0.0f) = +0.0f != -0.0f); keep ub = -0.0f but omit lb.
    if (!generated::f32BitsGe0(std::bit_cast<u32>(val)) && val == 0.0f) {
      return {std::nullopt, val, true};
    }
    return {val, val, true};
  };
  auto rec = [&](ValueId src, u8 srcLane) noexcept -> FloatInterval {
    return provenIntervalForLaneImpl(mod, src, srcLane, depth + 1, visited, visitedCount);
  };
  return std::visit(
      Overloaded{
          [&](const ConstFloat& c) noexcept -> FloatInterval { return constInterval(c.value); },
          [&](const ConstFloat4& c) noexcept -> FloatInterval {
            return constInterval(c.value[lane]);
          },
          [&](const LoadConstFloat& lcf) noexcept -> FloatInterval {
            if (lcf.relAddr.has_value() || mod.hasRuntimeConstWrites) {
              return {};
            }
            const auto it = mod.defFloats.find(lcf.index);
            if (it == mod.defFloats.end()) {
              return {};
            }
            return constInterval(it->second[lane]);
          },
          [&](const Swizzle& swz) noexcept -> FloatInterval {
            if (lane >= swz.outLanes || !swz.src.valid() || swz.src.id >= mod.instructions.size()) {
              return {};
            }
            const u8 sl = (mod.instructions[swz.src.id].type.lanes == 1u) ? 0u : swz.lanes[lane];
            return rec(swz.src, sl);
          },
          [&](const ExtractLane& ex) noexcept -> FloatInterval { return rec(ex.src, ex.lane); },
          [&](const ConstructVec& cv) noexcept -> FloatInterval {
            if (lane >= cv.count) return {};
            return rec(cv.elems[lane], 0u);
          },
          [&](const WriteMaskMerge& wm) noexcept -> FloatInterval {
            const ValueId src = ((wm.mask & (1u << lane)) != 0u) ? wm.value : wm.base;
            return rec(src, lane);
          },
          [&](const UnaryOp& u) noexcept -> FloatInterval {
            switch (u.op) {
              case UnaryKind::Saturate:
                return {0.0f, 1.0f, true};
              case UnaryKind::Frc:
                return {0.0f, 1.0f, false};
              case UnaryKind::Abs:
              case UnaryKind::Exp2:
              case UnaryKind::Exp:
                return {0.0f, std::nullopt, rec(u.src, lane).noNaN};
              case UnaryKind::Sqrt: {
                // R-VERIF-28.2 (lb_transfer_functions_sound, buggy_unconditional_sqrt_lb_refuted):
                // sqrt(x) is NaN when x < 0, so only certify lower bound 0.0f when x >= 0.0f.
                const FloatInterval srcIv = rec(u.src, lane);
                if (srcIv.lb && *srcIv.lb >= 0.0f) {
                  return {0.0f, std::nullopt, srcIv.noNaN};
                }
                return {};
              }
              case UnaryKind::Rsq:
              case UnaryKind::Rcp: {
                const FloatInterval srcIv = rec(u.src, lane);
                if (srcIv.lb && *srcIv.lb >= 1.0e-6f) {
                  return {0.0f, std::nullopt, srcIv.noNaN};
                }
                return {};
              }
              default:
                return {};
            }
          },
          [&](const BinaryOp& bin) noexcept -> FloatInterval {
            switch (bin.op) {
              case BinaryKind::Slt:
              case BinaryKind::Sge:
                return {0.0f, 1.0f, true};
              case BinaryKind::Dp2:
              case BinaryKind::Dp3:
              case BinaryKind::Dp4: {
                if (bin.lhs != bin.rhs) {
                  return {};
                }
                const u8 n = (bin.op == BinaryKind::Dp2) ? 2u
                                                         : (bin.op == BinaryKind::Dp3 ? 3u : 4u);
                for (u8 k = 0u; k < n; ++k) {
                  if (isProvenAbsGe1e3ForLane(mod, bin.lhs, k)) {
                    return {1.0e-6f, std::nullopt, false};
                  }
                }
                return {0.0f, std::nullopt, false};
              }
              case BinaryKind::Mul: {
                const FloatInterval ia = rec(bin.lhs, lane);
                const FloatInterval ib = rec(bin.rhs, lane);
                FloatInterval out{};
                // Match Lean `computeVlkStep`: `mul` only certifies `>= 0.0f` (never `>= 1e-6f`).
                if (bin.lhs == bin.rhs || (ia.lb && ib.lb && *ia.lb >= 0.0f && *ib.lb >= 0.0f)) {
                  out.lb = 0.0f;
                }
                if (ia.lb && *ia.lb >= 0.0f && ia.ub && *ia.ub <= 1.0f && ib.lb && *ib.lb >= 0.0f &&
                    ib.ub && *ib.ub <= 1.0f) {
                  out.ub = 1.0f;
                }
                out.noNaN = ia.noNaN && ib.noNaN && ia.lb.has_value() && ia.ub.has_value() &&
                            ib.lb.has_value() && ib.ub.has_value();
                return out;
              }
              case BinaryKind::Max: {
                const FloatInterval ia = rec(bin.lhs, lane);
                const FloatInterval ib = rec(bin.rhs, lane);
                FloatInterval out{};
                if (ia.lb && ib.lb) {
                  out.lb = std::max(*ia.lb, *ib.lb);
                } else if (ia.lb) {
                  out.lb = ia.lb;
                } else if (ib.lb) {
                  out.lb = ib.lb;
                }
                if (ia.ub && ib.ub) {
                  out.ub = std::max(*ia.ub, *ib.ub);
                }
                out.noNaN = ia.noNaN || ib.noNaN;
                return out;
              }
              case BinaryKind::Min: {
                const FloatInterval ia = rec(bin.lhs, lane);
                const FloatInterval ib = rec(bin.rhs, lane);
                FloatInterval out{};
                if (ia.lb && ib.lb) {
                  out.lb = std::min(*ia.lb, *ib.lb);
                }
                if (ia.ub && ib.ub) {
                  out.ub = std::min(*ia.ub, *ib.ub);
                } else if (ia.ub) {
                  out.ub = ia.ub;
                } else if (ib.ub) {
                  out.ub = ib.ub;
                }
                out.noNaN = ia.noNaN || ib.noNaN;
                return out;
              }
              case BinaryKind::Add: {
                const FloatInterval ia = rec(bin.lhs, lane);
                const FloatInterval ib = rec(bin.rhs, lane);
                if (ia.lb && ib.lb && *ia.lb >= 0.0f && *ib.lb >= 0.0f) {
                  const bool nn = ia.noNaN && ib.noNaN;
                  if (*ia.lb >= 1.0e-6f || *ib.lb >= 1.0e-6f) {
                    const float sum = (*ia.lb) + (*ib.lb);
                    if (std::isfinite(sum)) {
                      return {sum, std::nullopt, nn};
                    }
                  }
                  return {0.0f, std::nullopt, nn};
                }
                return {};
              }
              case BinaryKind::Sub: {
                // Match Lean `computeVlkStep`: only certify `1.0f - r` interval.
                if (isConstOneAt(mod, bin.lhs, lane)) {
                  const FloatInterval ir = rec(bin.rhs, lane);
                  FloatInterval out{};
                  if (ir.ub && *ir.ub <= 1.0f) {
                    out.lb = 0.0f;
                  }
                  if (ir.lb && *ir.lb >= 0.0f) {
                    out.ub = 1.0f;
                  }
                  return out;
                }
                return {};
              }
              default:
                return {};
            }
          },
          [&](const TernaryOp& t) noexcept -> FloatInterval {
            switch (t.op) {
              case TernaryKind::Mad: {
                const FloatInterval ic = rec(t.c, lane);
                if (!ic.lb || *ic.lb < 0.0f) return {};
                const FloatInterval ia = rec(t.a, lane);
                const FloatInterval ib = rec(t.b, lane);
                const bool nn = ic.noNaN && ia.noNaN && ib.noNaN && ia.lb.has_value() &&
                                ia.ub.has_value() && ib.lb.has_value() && ib.ub.has_value() &&
                                ic.ub.has_value();
                if (t.a == t.b) return {*ic.lb, std::nullopt, nn};
                if (ia.lb && ib.lb && *ia.lb >= 0.0f && *ib.lb >= 0.0f) {
                  return {*ic.lb, std::nullopt, nn};
                }
                return {};
              }
              case TernaryKind::Lrp: {
                const FloatInterval it = rec(t.a, lane);
                if (it.lb && *it.lb >= 0.0f && it.ub && *it.ub <= 1.0f) {
                  FloatInterval j = joinInterval(rec(t.b, lane), rec(t.c, lane));
                  j.noNaN = j.noNaN && it.noNaN;
                  return j;
                }
                return {};
              }
              case TernaryKind::Select:
              case TernaryKind::Cmp:
              case TernaryKind::Cnd:
                return joinInterval(rec(t.b, lane), rec(t.c, lane));
              default:
                return {};
            }
          },
          [&](const Phi& phi) noexcept -> FloatInterval {
            if (phi.incoming.empty() || visitedCount >= visited.size()) {
              return {};
            }
            for (u32 i = 0u; i < visitedCount; ++i) {
              if (visited[i] == v.id) {
                return {};
              }
            }
            visited[visitedCount] = v.id;
            const u32 nextCount = visitedCount + 1u;
            FloatInterval acc = provenIntervalForLaneImpl(mod, phi.incoming[0].second, lane,
                                                          depth + 1, visited, nextCount);
            if (!acc.lb && !acc.ub && !acc.noNaN) {
              return {};
            }
            for (std::size_t i = 1u; i < phi.incoming.size(); ++i) {
              acc = joinInterval(acc, provenIntervalForLaneImpl(mod, phi.incoming[i].second, lane,
                                                                depth + 1, visited, nextCount));
              if (!acc.lb && !acc.ub && !acc.noNaN) {
                return {};
              }
            }
            return acc;
          },
          [](const auto&) noexcept -> FloatInterval { return {}; },
      },
      inst.payload);
}

u8 provenVlkForLaneImpl(const IrModule& mod, ValueId v, u8 lane, int depth,
                        std::array<u32, 16>& visited, u32 visitedCount) noexcept {
  if (depth > 12 || !v.valid() || v.id >= mod.instructions.size()) {
    return 0u;
  }
  const auto& inst = mod.instructions[v.id];
  if (inst.dead || inst.type.scalar != ScalarType::Float32 || lane >= inst.type.lanes) {
    return 0u;
  }
  auto rec = [&](ValueId src, u8 srcLane) noexcept -> u8 {
    return provenVlkForLaneImpl(mod, src, srcLane, depth + 1, visited, visitedCount);
  };
  return std::visit(
      Overloaded{
          [&](const ConstFloat& c) noexcept -> u8 {
            return generated::vlkFromConstF32Bits(std::bit_cast<u32>(c.value));
          },
          [&](const ConstFloat4& c) noexcept -> u8 {
            return generated::vlkFromConstF32Bits(std::bit_cast<u32>(c.value[lane]));
          },
          [&](const LoadConstFloat& lcf) noexcept -> u8 {
            if (lcf.relAddr.has_value() || mod.hasRuntimeConstWrites) {
              return 0u;
            }
            const auto it = mod.defFloats.find(lcf.index);
            if (it == mod.defFloats.end()) {
              return 0u;
            }
            return generated::vlkFromConstF32Bits(std::bit_cast<u32>(it->second[lane]));
          },
          [&](const Swizzle& swz) noexcept -> u8 {
            if (lane >= swz.outLanes || !swz.src.valid() || swz.src.id >= mod.instructions.size()) {
              return 0u;
            }
            const u8 sl = (mod.instructions[swz.src.id].type.lanes == 1u) ? 0u : swz.lanes[lane];
            return rec(swz.src, sl);
          },
          [&](const ExtractLane& ex) noexcept -> u8 { return rec(ex.src, ex.lane); },
          [&](const ConstructVec& cv) noexcept -> u8 {
            if (lane >= cv.count) return 0u;
            return rec(cv.elems[lane], 0u);
          },
          [&](const WriteMaskMerge& wm) noexcept -> u8 {
            const ValueId src = ((wm.mask & (1u << lane)) != 0u) ? wm.value : wm.base;
            return rec(src, lane);
          },
          [&](const UnaryOp& u) noexcept -> u8 {
            const u8 srcVlk =
                (u.op == UnaryKind::Sqrt || u.op == UnaryKind::Rsq || u.op == UnaryKind::Rcp)
                    ? rec(u.src, lane)
                    : 0u;
            return generated::vlkTransferUnary(static_cast<u32>(u.op), srcVlk);
          },
          [&](const BinaryOp& bin) noexcept -> u8 {
            switch (bin.op) {
              case BinaryKind::Slt:
              case BinaryKind::Sge:
                return generated::vlkTransferBinary(static_cast<u32>(bin.op), 0u, 0u, false, false);
              case BinaryKind::Dp2:
              case BinaryKind::Dp3:
              case BinaryKind::Dp4: {
                if (bin.lhs == bin.rhs) {
                  const u8 n = (bin.op == BinaryKind::Dp2) ? 2u
                                                           : (bin.op == BinaryKind::Dp3 ? 3u : 4u);
                  for (u8 k = 0u; k < n; ++k) {
                    if (isProvenAbsGe1e3ForLane(mod, bin.lhs, k)) {
                      return generated::mkVlk(2u, false);
                    }
                  }
                }
                return generated::vlkTransferBinary(static_cast<u32>(bin.op), 0u, 0u,
                                                    bin.lhs == bin.rhs, false);
              }
              case BinaryKind::Mul:
              case BinaryKind::Add:
              case BinaryKind::Max:
              case BinaryKind::Min:
                return generated::vlkTransferBinary(static_cast<u32>(bin.op), rec(bin.lhs, lane),
                                                    rec(bin.rhs, lane), bin.lhs == bin.rhs, false);
              case BinaryKind::Sub: {
                const bool lhsIsOne = isConstOneAt(mod, bin.lhs, lane);
                const u8 rhsVlk = lhsIsOne ? rec(bin.rhs, lane) : 0u;
                return generated::vlkTransferBinary(static_cast<u32>(bin.op), 0u, rhsVlk, false,
                                                    lhsIsOne);
              }
              default:
                return 0u;
            }
          },
          [&](const TernaryOp& t) noexcept -> u8 {
            switch (t.op) {
              case TernaryKind::Dp2Add:
                return generated::vlkTransferTernary(static_cast<u32>(t.op), 0u, 0u, rec(t.c, lane),
                                                     t.a == t.b);
              case TernaryKind::Mad: {
                const u8 cv = rec(t.c, lane);
                if (generated::vlkLb(cv) == 0u) return 0u;
                const bool sameAB = (t.a == t.b);
                const u8 av = sameAB ? 0u : rec(t.a, lane);
                const u8 bv = sameAB ? 0u : rec(t.b, lane);
                return generated::vlkTransferTernary(static_cast<u32>(t.op), av, bv, cv, sameAB);
              }
              case TernaryKind::Lrp: {
                const u8 av = rec(t.a, lane);
                if (!generated::vlkSatisfiesUnit01(av)) return 0u;
                return generated::vlkTransferTernary(static_cast<u32>(t.op), av, rec(t.b, lane),
                                                     rec(t.c, lane), false);
              }
              case TernaryKind::Select:
              case TernaryKind::Cmp:
              case TernaryKind::Cnd:
                return generated::vlkTransferTernary(static_cast<u32>(t.op), 0u, rec(t.b, lane),
                                                     rec(t.c, lane), false);
              default:
                return 0u;
            }
          },
          [&](const Phi& phi) noexcept -> u8 {
            if (phi.incoming.empty() || visitedCount >= visited.size()) {
              return 0u;
            }
            for (u32 i = 0u; i < visitedCount; ++i) {
              if (visited[i] == v.id) {
                return 0u;
              }
            }
            visited[visitedCount] = v.id;
            const u32 nextCount = visitedCount + 1u;
            u8 acc = provenVlkForLaneImpl(mod, phi.incoming[0].second, lane, depth + 1, visited,
                                          nextCount);
            if (acc == 0u) {
              return 0u;
            }
            for (std::size_t i = 1u; i < phi.incoming.size(); ++i) {
              acc = generated::vlkJoin(acc, provenVlkForLaneImpl(mod, phi.incoming[i].second, lane,
                                                                 depth + 1, visited, nextCount));
              if (acc == 0u) {
                return 0u;
              }
            }
            return acc;
          },
          [](const auto&) noexcept -> u8 { return 0u; },
      },
      inst.payload);
}

u8 provenVlkForLane(const IrModule& mod, ValueId v, u8 lane, int depth = 0) noexcept {
  std::array<u32, 16> visited{};
  return provenVlkForLaneImpl(mod, v, lane, depth, visited, 0u);
}

}  // namespace

std::vector<u8> computeIrDemandedLaneMasks(const IrModule& mod, generated::OptDemandPassKind pass) {
  if (mod.blocks.empty() || mod.instructions.empty()) {
    return std::vector<u8>(mod.instructions.size(), 0u);
  }
  const CfgAnalysis cfg = analyzeCfg(mod);
  return computeIrDemandedLaneMasksWithCfg(mod, cfg, pass);
}

FloatInterval provenIntervalForLane(const IrModule& mod, ValueId v, u8 lane, int depth) noexcept {
  std::array<u32, 16> visited{};
  return provenIntervalForLaneImpl(mod, v, lane, depth, visited, 0u);
}

std::optional<float> provenLowerBoundForLane(const IrModule& mod, ValueId v, u8 lane,
                                             int depth) noexcept {
  return provenIntervalForLane(mod, v, lane, depth).lb;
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
  const bool useVlkGe0 = (minBound == 0.0f && !std::signbit(minBound));
  const bool useVlkGe1e6 = (minBound == 1.0e-6f);
  bool checkedAny = false;
  for (u8 c = 0u; c < inst.type.lanes && c < 4u; ++c) {
    if ((laneMask & (1u << c)) == 0u) continue;
    checkedAny = true;
    if (useVlkGe0) {
      if (!generated::vlkSatisfiesGe0(provenVlkForLane(mod, v, c, 0))) return false;
    } else if (useVlkGe1e6) {
      if (!generated::vlkSatisfiesGe1e6(provenVlkForLane(mod, v, c, 0))) return false;
    } else {
      const FloatInterval iv = provenIntervalForLane(mod, v, c, 0);
      if (!iv.lb || *iv.lb < minBound) {
        return false;
      }
    }
  }
  return checkedAny;
}

bool isProvenUpperBoundAtMost(const IrModule& mod, ValueId v, u8 laneMask,
                              float maxBound) noexcept {
  if (laneMask == 0u || !v.valid() || v.id >= mod.instructions.size()) {
    return false;
  }
  const auto& inst = mod.instructions[v.id];
  if (inst.dead || !inst.type.isFloat() || inst.type.lanes == 0u) {
    return false;
  }
  const bool useVlkLe1 = (maxBound == 1.0f);
  bool checkedAny = false;
  for (u8 c = 0u; c < inst.type.lanes && c < 4u; ++c) {
    if ((laneMask & (1u << c)) == 0u) continue;
    checkedAny = true;
    if (useVlkLe1) {
      if (!generated::vlkSatisfiesLe1(provenVlkForLane(mod, v, c, 0))) return false;
    } else {
      const FloatInterval iv = provenIntervalForLane(mod, v, c, 0);
      if (!iv.ub || *iv.ub > maxBound) {
        return false;
      }
    }
  }
  return checkedAny;
}

bool isProvenUnit01(const IrModule& mod, ValueId v, u8 laneMask) noexcept {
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
    if (!generated::vlkSatisfiesUnit01(provenVlkForLane(mod, v, c, 0))) {
      return false;
    }
  }
  return checkedAny;
}

bool isProvenNoNaN(const IrModule& mod, ValueId v, u8 laneMask) noexcept {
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
    if (!provenIntervalForLane(mod, v, c, 0).noNaN) {
      return false;
    }
  }
  return checkedAny;
}

// Disable FMA contraction so constant folding matches IEEE-754 float32 rounding across targets
// (ARM64 vs x86_64 Rosetta) and the Lean OptOracle.
float foldDot2F32(const std::array<float, 4>& a, const std::array<float, 4>& b) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
  return a[0] * b[0] + a[1] * b[1];
}

float foldDot3F32(const std::array<float, 4>& a, const std::array<float, 4>& b) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
  return (a[0] * b[0] + a[1] * b[1]) + a[2] * b[2];
}

float foldDot4F32(const std::array<float, 4>& a, const std::array<float, 4>& b) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
  return ((a[0] * b[0] + a[1] * b[1]) + a[2] * b[2]) + a[3] * b[3];
}

float foldMadF32(float a, float b, float c) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
  return a * b + c;
}

float foldLrpF32(float t, float b, float c) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
  return c + (b - c) * t;
}

float foldDp2AddF32(const std::array<float, 4>& a, const std::array<float, 4>& b,
                    float c) noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
  return (a[0] * b[0] + a[1] * b[1]) + c;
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
          } else if (inst.type == ValueType::f32Ty(4u)) {
            inst.payload = ConstFloat4{v};
          } else {
            return;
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
                    if (x <= 0.0f || std::isnan(x))
                      ok = false;
                    else
                      out[c] = 1.0f / std::sqrt(x);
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
                    if (x <= 0.0f || std::isnan(x))
                      ok = false;
                    else
                      out[c] = std::log2(x);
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
                  out[0] = foldDot2F32(*lv, *rv);
                  break;
                case BinaryKind::Dp3:
                  out[0] = foldDot3F32(*lv, *rv);
                  break;
                case BinaryKind::Dp4:
                  out[0] = foldDot4F32(*lv, *rv);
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
                      out[c] = foldMadF32((*av)[c], (*bv)[c], (*cv)[c]);
                    break;
                  case TernaryKind::Lrp:
                    for (u8 c = 0; c < 4u; ++c)
                      out[c] = foldLrpF32((*av)[c], (*bv)[c], (*cv)[c]);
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
                    out[0] = foldDp2AddF32(*av, *bv, (*cv)[0]);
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

  CfgAnalysis cfg = analyzeCfg(mod);

  // Pass 2: Dominator-scoped CSE + simple value forwarding.
  if (opts.enableCse || opts.enableAlgebraicSimplification) {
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
                       if (x.ps1BumpDelta) *x.ps1BumpDelta = resolve(*x.ps1BumpDelta);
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
                bin && bin->op == BinaryKind::Div && instSnap.type.scalar == ScalarType::Float32 &&
                (instSnap.type.lanes == 1u || instSnap.type.lanes == 4u) &&
                mod.instructions[bin->lhs.id].type == instSnap.type &&
                mod.instructions[bin->rhs.id].type == instSnap.type) {
              // Exact IEEE-754 float32 power-of-two division -> reciprocal multiply:
              // normal powers of two with exp in [1, 253] have exact normal reciprocals
              // with exp' = 254 - exp in [1, 253] (matches OptSemantics.isExactPow2F32Bits).
              if (const auto cv = asConstFloatVec(mod, bin->rhs)) {
                auto isExactPow2F32 = [](u32 bits) noexcept -> bool {
                  const u32 mant = bits & 0x007fffffu;
                  const u32 exp = (bits >> 23u) & 0xffu;
                  return mant == 0u && exp >= 1u && exp <= 253u;
                };
                auto recipPow2F32 = [](u32 bits) noexcept -> float {
                  const u32 exp = (bits >> 23u) & 0xffu;
                  const u32 recipBits = (bits & 0x80000000u) | ((254u - exp) << 23u);
                  return std::bit_cast<float>(recipBits);
                };
                const u8 lanes = instSnap.type.lanes;
                bool allExact = true;
                std::array<float, 4> recipVec{1.0f, 1.0f, 1.0f, 1.0f};
                for (u8 c = 0u; c < lanes && c < 4u; ++c) {
                  const u32 bits = std::bit_cast<u32>((*cv)[c]);
                  if (!isExactPow2F32(bits)) {
                    allExact = false;
                    break;
                  }
                  recipVec[c] = recipPow2F32(bits);
                }
                if (allExact) {
                  const ValueId lhs = bin->lhs;
                  const ValueType ty = instSnap.type;
                  const PrecisionHint prec = instSnap.precision;
                  const u32 newId = static_cast<u32>(mod.instructions.size());
                  IrInstruction cInst{};
                  cInst.result = ValueId{newId};
                  cInst.type = ty;
                  cInst.precision = prec;
                  if (ty.lanes == 1u) {
                    cInst.payload = ConstFloat{recipVec[0]};
                  } else {
                    cInst.payload = ConstFloat4{recipVec};
                  }
                  mod.instructions.push_back(std::move(cInst));
                  if (originPreId != nullptr) originPreId->push_back(kInvalidId);
                  replacement.push_back(ValueId{});
                  rebuilt.push_back(newId);
                  mod.instructions[instIdx].payload =
                      BinaryOp{BinaryKind::Mul, lhs, ValueId{newId}};
                  ++stats.simplifiedAlgebra;
                  blockMutated = true;
                }
              }
            } else if (const auto* bin = std::get_if<BinaryOp>(&instSnap.payload);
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

    std::unordered_map<CseKey, ValueId, CseKeyHash> cseTable;
    auto visitDom = [&](auto& self, u32 b) -> void {
      std::vector<CseKey> pushedKeys;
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
          auto isAllBits = [&](ValueId v, u32 bits) -> bool {
            const auto cv = asConstFloatVec(mod, v);
            if (!cv) return false;
            const u8 lanes = mod.instructions[v.id].type.lanes;
            for (u8 c = 0u; c < lanes && c < 4u; ++c) {
              if (std::bit_cast<u32>((*cv)[c]) != bits) return false;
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
            if (un->op == UnaryKind::Saturate && inst.type.isFloat() &&
                mod.instructions[un->src.id].type == inst.type &&
                isProvenUnit01(mod, un->src, fullMask) &&
                (opts.fastMath || isProvenNoNaN(mod, un->src, fullMask))) {
              // sat(x) -> x when x is statically proven in [0, 1] (and non-NaN in strict mode).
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
              } else if (opts.fastMath && un->op == UnaryKind::Rcp && inner->op == UnaryKind::Rsq &&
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
                const bool rhsIdentity =
                    opts.fastMath ? isAllVal(bin->rhs, 0.0f) : isAllBits(bin->rhs, 0x80000000u);
                const bool lhsIdentity =
                    opts.fastMath ? isAllVal(bin->lhs, 0.0f) : isAllBits(bin->lhs, 0x80000000u);
                if (rhsIdentity) {
                  replacement[instIdx] = bin->lhs;
                  ++stats.simplifiedAlgebra;
                  continue;
                }
                if (lhsIdentity) {
                  replacement[instIdx] = bin->rhs;
                  ++stats.simplifiedAlgebra;
                  continue;
                }
              } else if (bin->op == BinaryKind::Sub) {
                const bool rhsIdentity =
                    opts.fastMath ? isAllVal(bin->rhs, 0.0f) : isAllBits(bin->rhs, 0x00000000u);
                if (rhsIdentity) {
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
                if (!tryMinMaxSat(bin->lhs, bin->rhs) && !tryMinMaxSat(bin->rhs, bin->lhs)) {
                  const u8 fullMask = static_cast<u8>((1u << inst.type.lanes) - 1u);
                  if (isAllVal(bin->rhs, 1.0f) && mod.instructions[bin->lhs.id].type == inst.type &&
                      isProvenUpperBoundAtMost(mod, bin->lhs, fullMask, 1.0f) &&
                      (opts.fastMath || isProvenNoNaN(mod, bin->lhs, fullMask))) {
                    replacement[instIdx] = bin->lhs;
                    ++stats.simplifiedAlgebra;
                    continue;
                  }
                  if (isAllVal(bin->lhs, 1.0f) && mod.instructions[bin->rhs.id].type == inst.type &&
                      isProvenUpperBoundAtMost(mod, bin->rhs, fullMask, 1.0f) &&
                      (opts.fastMath || isProvenNoNaN(mod, bin->rhs, fullMask))) {
                    replacement[instIdx] = bin->rhs;
                    ++stats.simplifiedAlgebra;
                    continue;
                  }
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
                if (!tryMaxMinSat(bin->lhs, bin->rhs) && !tryMaxMinSat(bin->rhs, bin->lhs)) {
                  const u8 fullMask = static_cast<u8>((1u << inst.type.lanes) - 1u);
                  if (isAllVal(bin->rhs, 0.0f) && mod.instructions[bin->lhs.id].type == inst.type &&
                      isProvenLowerBoundAtLeast(mod, bin->lhs, fullMask, 0.0f) &&
                      (opts.fastMath || isProvenNoNaN(mod, bin->lhs, fullMask))) {
                    replacement[instIdx] = bin->lhs;
                    ++stats.simplifiedAlgebra;
                    continue;
                  }
                  if (isAllVal(bin->lhs, 0.0f) && mod.instructions[bin->rhs.id].type == inst.type &&
                      isProvenLowerBoundAtLeast(mod, bin->rhs, fullMask, 0.0f) &&
                      (opts.fastMath || isProvenNoNaN(mod, bin->rhs, fullMask))) {
                    replacement[instIdx] = bin->rhs;
                    ++stats.simplifiedAlgebra;
                    continue;
                  }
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
            } else if (opts.fastMath && tern->op == TernaryKind::Mad) {
              if (isAllVal(tern->a, 0.0f) || isAllVal(tern->b, 0.0f)) {
                replacement[instIdx] = tern->c;
                ++stats.simplifiedAlgebra;
                continue;
              }
              if (isAllVal(tern->c, 0.0f)) {
                inst.payload = BinaryOp{BinaryKind::Mul, tern->a, tern->b};
                ++stats.simplifiedAlgebra;
              }
            } else if (opts.fastMath && tern->op == TernaryKind::Lrp) {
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
          const CseKey key = makeCseKey(inst);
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

  // Pass 2C: Splat / uniform-lane reduction for Float32 vector lane-wise ops.
  if (opts.enableAlgebraicSimplification) {
    const std::vector<u8> demanded =
        computeIrDemandedLaneMasksWithCfg(mod, cfg, generated::OptDemandPassKind::Splat);
    struct ChasedFloatOp {
      bool isConst = false;
      u32 constBits = 0u;
      u32 baseId = kInvalidId;
      u8 baseLane = 0u;
      bool operator==(const ChasedFloatOp&) const = default;
    };
    auto chaseFloatLane = [&](ValueId v, u8 lane) -> std::optional<ChasedFloatOp> {
      u32 id = v.id;
      u8 curLane = lane;
      for (u32 hop = 0u; hop < 8u; ++hop) {
        if (id >= mod.instructions.size()) return std::nullopt;
        const auto& cur = mod.instructions[id];
        if (cur.dead || cur.type.scalar != ScalarType::Float32) return std::nullopt;
        if (const auto* swz = std::get_if<Swizzle>(&cur.payload)) {
          if (curLane >= swz->outLanes || !swz->src.valid() ||
              swz->src.id >= mod.instructions.size()) {
            return std::nullopt;
          }
          const u8 srcLanes = mod.instructions[swz->src.id].type.lanes;
          curLane = (srcLanes == 1u) ? 0u : (swz->lanes[curLane] & 3u);
          id = swz->src.id;
        } else if (const auto* wm = std::get_if<WriteMaskMerge>(&cur.payload)) {
          const ValueId src = ((wm->mask & (1u << curLane)) != 0u) ? wm->value : wm->base;
          if (!src.valid() || src.id >= mod.instructions.size()) return std::nullopt;
          if (mod.instructions[src.id].type.lanes == 1u) curLane = 0u;
          id = src.id;
        } else if (const auto* ex = std::get_if<ExtractLane>(&cur.payload)) {
          if (!ex->src.valid() || ex->src.id >= mod.instructions.size()) return std::nullopt;
          const u8 srcLanes = mod.instructions[ex->src.id].type.lanes;
          curLane = (srcLanes == 1u) ? 0u : (ex->lane & 3u);
          id = ex->src.id;
        } else if (const auto* cv = std::get_if<ConstructVec>(&cur.payload)) {
          if (curLane >= cv->count || !cv->elems[curLane].valid()) return std::nullopt;
          id = cv->elems[curLane].id;
          curLane = 0u;
        } else {
          break;
        }
      }
      if (id >= mod.instructions.size()) return std::nullopt;
      const auto& base = mod.instructions[id];
      if (base.dead || base.type.scalar != ScalarType::Float32 || curLane >= base.type.lanes) {
        return std::nullopt;
      }
      if (const auto* cf = std::get_if<ConstFloat>(&base.payload)) {
        return ChasedFloatOp{true, std::bit_cast<u32>(cf->value), kInvalidId, 0u};
      }
      if (const auto* cf4 = std::get_if<ConstFloat4>(&base.payload)) {
        return ChasedFloatOp{true, std::bit_cast<u32>(cf4->value[curLane]), kInvalidId, 0u};
      }
      return ChasedFloatOp{false, 0u, id, curLane};
    };
    auto matchUniformFloatOperand = [&](ValueId v, u8 lanes,
                                        u8 dmask) -> std::optional<ChasedFloatOp> {
      if (!v.valid() || v.id >= mod.instructions.size()) return std::nullopt;
      if (mod.instructions[v.id].type.scalar != ScalarType::Float32) return std::nullopt;
      std::optional<ChasedFloatOp> first;
      for (u8 l = 0u; l < lanes && l < 4u; ++l) {
        if ((dmask & static_cast<u8>(1u << l)) == 0u) continue;
        const u8 opLane = (mod.instructions[v.id].type.lanes == 1u) ? 0u : l;
        const auto cur = chaseFloatLane(v, opLane);
        if (!cur) return std::nullopt;
        if (!first) {
          first = cur;
        } else if (*first != *cur) {
          return std::nullopt;
        }
      }
      return first;
    };
    auto isSupportedSplatUnary = [](UnaryKind op) noexcept -> bool {
      switch (op) {
        case UnaryKind::CastF32ToF16:
        case UnaryKind::CastF16ToF32:
        case UnaryKind::FloatToInt:
        case UnaryKind::IntToFloat:
        case UnaryKind::Not:
        case UnaryKind::Ddx:
        case UnaryKind::Ddy:
          return false;
        default:
          return true;
      }
    };
    auto isSupportedSplatBinary = [](BinaryKind op) noexcept -> bool {
      switch (op) {
        case BinaryKind::Add:
        case BinaryKind::Sub:
        case BinaryKind::Mul:
        case BinaryKind::Div:
        case BinaryKind::Min:
        case BinaryKind::Max:
        case BinaryKind::Pow:
        case BinaryKind::Slt:
        case BinaryKind::Sge:
          return true;
        default:
          return false;
      }
    };

    for (u32 b = 0u; b < mod.blocks.size(); ++b) {
      if (!cfg.reachable[b]) continue;
      std::vector<u32> newIndices;
      newIndices.reserve(mod.blocks[b].instIndices.size());
      bool blockMutated = false;
      auto emitHelper = [&](ValueType ty, PrecisionHint prec, InstPayload payload) -> ValueId {
        const u32 newId = static_cast<u32>(mod.instructions.size());
        IrInstruction ni{};
        ni.result = ValueId{newId};
        ni.type = ty;
        ni.precision = prec;
        ni.payload = std::move(payload);
        mod.instructions.push_back(std::move(ni));
        if (originPreId != nullptr) originPreId->push_back(kInvalidId);
        newIndices.push_back(newId);
        return ValueId{newId};
      };
      auto materializeScalar = [&](const ChasedFloatOp& op, PrecisionHint prec) -> ValueId {
        if (op.isConst) {
          return emitHelper(ValueType::f32Ty(1u), prec,
                            ConstFloat{std::bit_cast<float>(op.constBits)});
        }
        if (mod.instructions[op.baseId].type.lanes == 1u) {
          return ValueId{op.baseId};
        }
        return emitHelper(ValueType::f32Ty(1u), prec, ExtractLane{ValueId{op.baseId}, op.baseLane});
      };

      for (u32 instIdx : mod.blocks[b].instIndices) {
        if (instIdx >= demanded.size()) {
          newIndices.push_back(instIdx);
          continue;
        }
        const IrInstruction instSnap = mod.instructions[instIdx];
        const u8 dmask = demanded[instIdx];
        if (instSnap.dead || instSnap.type.scalar != ScalarType::Float32 ||
            instSnap.type.lanes < 2u || std::popcount(static_cast<unsigned>(dmask)) < 2) {
          newIndices.push_back(instIdx);
          continue;
        }
        bool reduced = false;
        if (const auto* u = std::get_if<UnaryOp>(&instSnap.payload);
            u && isSupportedSplatUnary(u->op)) {
          const auto op0 = matchUniformFloatOperand(u->src, instSnap.type.lanes, dmask);
          if (op0 && !op0->isConst) {
            const ValueId s0 = materializeScalar(*op0, instSnap.precision);
            const ValueId sRes =
                emitHelper(ValueType::f32Ty(1u), instSnap.precision, UnaryOp{u->op, s0});
            mod.instructions[instIdx].payload =
                ConstructVec{{sRes, sRes, sRes, sRes}, instSnap.type.lanes};
            ++stats.simplifiedAlgebra;
            reduced = true;
          }
        } else if (const auto* bin = std::get_if<BinaryOp>(&instSnap.payload);
                   bin && isSupportedSplatBinary(bin->op)) {
          const auto op0 = matchUniformFloatOperand(bin->lhs, instSnap.type.lanes, dmask);
          const auto op1 = matchUniformFloatOperand(bin->rhs, instSnap.type.lanes, dmask);
          if (op0 && op1 && !(op0->isConst && op1->isConst)) {
            const ValueId s0 = materializeScalar(*op0, instSnap.precision);
            const ValueId s1 = materializeScalar(*op1, instSnap.precision);
            const ValueId sRes =
                emitHelper(ValueType::f32Ty(1u), instSnap.precision, BinaryOp{bin->op, s0, s1});
            mod.instructions[instIdx].payload =
                ConstructVec{{sRes, sRes, sRes, sRes}, instSnap.type.lanes};
            ++stats.simplifiedAlgebra;
            reduced = true;
          }
        } else if (const auto* t = std::get_if<TernaryOp>(&instSnap.payload);
                   t && t->op != TernaryKind::Dp2Add) {
          if (t->op == TernaryKind::Select) {
            const bool condScalarBool = t->a.valid() && t->a.id < mod.instructions.size() &&
                                        !mod.instructions[t->a.id].dead &&
                                        mod.instructions[t->a.id].type == ValueType::boolTy(1u);
            if (condScalarBool) {
              const auto opB = matchUniformFloatOperand(t->b, instSnap.type.lanes, dmask);
              const auto opC = matchUniformFloatOperand(t->c, instSnap.type.lanes, dmask);
              if (opB && opC && !(opB->isConst && opC->isConst)) {
                const ValueId sB = materializeScalar(*opB, instSnap.precision);
                const ValueId sC = materializeScalar(*opC, instSnap.precision);
                const ValueId sRes = emitHelper(ValueType::f32Ty(1u), instSnap.precision,
                                                TernaryOp{t->op, t->a, sB, sC});
                mod.instructions[instIdx].payload =
                    ConstructVec{{sRes, sRes, sRes, sRes}, instSnap.type.lanes};
                ++stats.simplifiedAlgebra;
                reduced = true;
              }
            }
          } else {
            const auto opA = matchUniformFloatOperand(t->a, instSnap.type.lanes, dmask);
            const auto opB = matchUniformFloatOperand(t->b, instSnap.type.lanes, dmask);
            const auto opC = matchUniformFloatOperand(t->c, instSnap.type.lanes, dmask);
            if (opA && opB && opC && !(opA->isConst && opB->isConst && opC->isConst)) {
              const ValueId sA = materializeScalar(*opA, instSnap.precision);
              const ValueId sB = materializeScalar(*opB, instSnap.precision);
              const ValueId sC = materializeScalar(*opC, instSnap.precision);
              const ValueId sRes = emitHelper(ValueType::f32Ty(1u), instSnap.precision,
                                              TernaryOp{t->op, sA, sB, sC});
              mod.instructions[instIdx].payload =
                  ConstructVec{{sRes, sRes, sRes, sRes}, instSnap.type.lanes};
              ++stats.simplifiedAlgebra;
              reduced = true;
            }
          }
        }
        if (reduced) blockMutated = true;
        newIndices.push_back(instIdx);
      }
      if (blockMutated) {
        mod.blocks[b].instIndices = std::move(newIndices);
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
      cfg = analyzeCfg(mod);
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
                         if (x.ps1BumpDelta) resolvePhi(*x.ps1BumpDelta);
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
  if (opts.fastMath && opts.enableAlgebraicSimplification) {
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
    auto matchFiniteConstForType = [&](ValueId v,
                                       ValueType wantTy) -> std::optional<std::array<float, 4>> {
      if (!v.valid() || v.id >= mod.instructions.size() || wantTy.scalar != ScalarType::Float32 ||
          (wantTy.lanes != 1u && wantTy.lanes != 4u)) {
        return std::nullopt;
      }
      const auto& ci = mod.instructions[v.id];
      if (ci.dead || ci.type != wantTy) {
        return std::nullopt;
      }
      std::array<float, 4> vals{};
      if (const auto* cf = std::get_if<ConstFloat>(&ci.payload)) {
        vals = {cf->value, cf->value, cf->value, cf->value};
      } else if (const auto* cf4 = std::get_if<ConstFloat4>(&ci.payload)) {
        vals = cf4->value;
      } else if (const auto* lcf = std::get_if<LoadConstFloat>(&ci.payload);
                 lcf && !lcf->relAddr.has_value() && !mod.hasRuntimeConstWrites) {
        const auto it = mod.defFloats.find(lcf->index);
        if (it == mod.defFloats.end()) return std::nullopt;
        vals = it->second;
      } else {
        return std::nullopt;
      }
      for (u8 c = 0u; c < wantTy.lanes && c < 4u; ++c) {
        if (!std::isfinite(vals[c])) return std::nullopt;
      }
      return vals;
    };
    for (u32 b = 0; b < mod.blocks.size(); ++b) {
      std::vector<u32> newIndices;
      newIndices.reserve(mod.blocks[b].instIndices.size());
      bool blockMutated = false;
      auto emitNegConst = [&](const std::array<float, 4>& vals, ValueType ty,
                              PrecisionHint prec) -> ValueId {
        const u32 newId = static_cast<u32>(mod.instructions.size());
        IrInstruction ni{};
        ni.result = ValueId{newId};
        ni.type = ty;
        ni.precision = prec;
        if (ty.lanes == 1u) {
          ni.payload = ConstFloat{-vals[0]};
        } else {
          ni.payload = ConstFloat4{{-vals[0], -vals[1], -vals[2], -vals[3]}};
        }
        mod.instructions.push_back(std::move(ni));
        if (originPreId != nullptr) originPreId->push_back(kInvalidId);
        useCount.push_back(0u);
        newIndices.push_back(newId);
        blockMutated = true;
        return ValueId{newId};
      };
      for (u32 instIdx : mod.blocks[b].instIndices) {
        const auto& instRef = mod.instructions[instIdx];
        if (!instRef.dead && instRef.type.isFloat()) {
          if (const auto* bin = std::get_if<BinaryOp>(&instRef.payload)) {
            const BinaryOp binSnap = *bin;
            const ValueType instType = instRef.type;
            const PrecisionHint instPrec = instRef.precision;
            ValueId a{};
            ValueId bm{};
            if (binSnap.op == BinaryKind::Add) {
              if (matchSingleUseMul(binSnap.lhs, instRef, a, bm)) {
                useCount[binSnap.lhs.id] = 0u;
                mod.instructions[instIdx].payload = TernaryOp{TernaryKind::Mad, a, bm, binSnap.rhs};
                ++stats.simplifiedAlgebra;
              } else if (matchSingleUseMul(binSnap.rhs, instRef, a, bm)) {
                useCount[binSnap.rhs.id] = 0u;
                mod.instructions[instIdx].payload = TernaryOp{TernaryKind::Mad, a, bm, binSnap.lhs};
                ++stats.simplifiedAlgebra;
              }
            } else if (binSnap.op == BinaryKind::Sub &&
                       matchSingleUseMul(binSnap.lhs, instRef, a, bm) && binSnap.rhs.valid() &&
                       binSnap.rhs.id < mod.instructions.size()) {
              const auto& rhsInst = mod.instructions[binSnap.rhs.id];
              const auto* neg = std::get_if<UnaryOp>(&rhsInst.payload);
              if (!rhsInst.dead && neg && neg->op == UnaryKind::Neg && rhsInst.type == instType &&
                  rhsInst.precision == instPrec) {
                useCount[binSnap.lhs.id] = 0u;
                mod.instructions[instIdx].payload = TernaryOp{TernaryKind::Mad, a, bm, neg->src};
                ++stats.simplifiedAlgebra;
              } else if (const auto kVals = matchFiniteConstForType(binSnap.rhs, instType)) {
                const ValueId negK = emitNegConst(*kVals, instType, instPrec);
                useCount[binSnap.lhs.id] = 0u;
                mod.instructions[instIdx].payload = TernaryOp{TernaryKind::Mad, a, bm, negK};
                ++stats.simplifiedAlgebra;
              }
            } else if (binSnap.op == BinaryKind::Sub &&
                       matchSingleUseMul(binSnap.rhs, instRef, a, bm)) {
              const auto& aInst = mod.instructions[a.id];
              const auto& bInst = mod.instructions[bm.id];
              if (const auto* negA = std::get_if<UnaryOp>(&aInst.payload);
                  !aInst.dead && negA && negA->op == UnaryKind::Neg &&
                  mod.instructions[negA->src.id].type == instType && aInst.precision == instPrec) {
                useCount[binSnap.rhs.id] = 0u;
                mod.instructions[instIdx].payload =
                    TernaryOp{TernaryKind::Mad, negA->src, bm, binSnap.lhs};
                ++stats.simplifiedAlgebra;
              } else if (const auto* negB = std::get_if<UnaryOp>(&bInst.payload);
                         !bInst.dead && negB && negB->op == UnaryKind::Neg &&
                         mod.instructions[negB->src.id].type == instType &&
                         bInst.precision == instPrec) {
                useCount[binSnap.rhs.id] = 0u;
                mod.instructions[instIdx].payload =
                    TernaryOp{TernaryKind::Mad, a, negB->src, binSnap.lhs};
                ++stats.simplifiedAlgebra;
              } else if (const auto kVals = matchFiniteConstForType(a, instType)) {
                const ValueId negK = emitNegConst(*kVals, instType, instPrec);
                useCount[binSnap.rhs.id] = 0u;
                mod.instructions[instIdx].payload =
                    TernaryOp{TernaryKind::Mad, negK, bm, binSnap.lhs};
                ++stats.simplifiedAlgebra;
              } else if (const auto kVals = matchFiniteConstForType(bm, instType)) {
                const ValueId negK = emitNegConst(*kVals, instType, instPrec);
                useCount[binSnap.rhs.id] = 0u;
                mod.instructions[instIdx].payload =
                    TernaryOp{TernaryKind::Mad, a, negK, binSnap.lhs};
                ++stats.simplifiedAlgebra;
              }
            }
          }
        }
        newIndices.push_back(instIdx);
      }
      if (blockMutated) {
        mod.blocks[b].instIndices = std::move(newIndices);
      }
    }
  }

  // Pass 3.75: Backward Demanded-Lanes Propagation & Dead-Lane Pruning.
  // Eliminates unused vector lanes across WriteMaskMerge / ConstructVec before
  // Pass 4 DCE so dead `.zw` UV math or unused alpha calculations disappear.
  if (opts.enableDce && opts.enableAlgebraicSimplification) {
    const std::vector<u8> demanded =
        computeIrDemandedLaneMasksWithCfg(mod, cfg, generated::OptDemandPassKind::Dce);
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
                         if (x.ps1BumpDelta) resolveLane(*x.ps1BumpDelta);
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

// ============================================================================
// Pass 5: Certified Conditional-Block Scheduling Split (`splitHeavyCondBlocks`)
// Matches `Dxmt9MslValidator.SplitCondBlock` bit-for-bit.
// ============================================================================

namespace {

constexpr u32 kSplitTriggerSamples = 16u;
constexpr u32 kSplitTriggerInsts = 256u;
constexpr u32 kSplitTargetSamples = 8u;
constexpr u32 kSplitTargetInsts = 160u;
constexpr u32 kSplitMinTailSamples = 4u;
constexpr u32 kSplitMinTailInsts = 80u;
constexpr u32 kSplitCutSearchHalfWindow = 32u;
constexpr u32 kSplitMaxSplitsPerModule = 24u;

void collectTermSuccIds(const Terminator& term, std::vector<u32>& out) {
  out.clear();
  if (const auto* br = std::get_if<Branch>(&term)) {
    if (br->target.valid()) out.push_back(br->target.id);
  } else if (const auto* cbr = std::get_if<CondBranch>(&term)) {
    if (cbr->thenBlock.valid()) out.push_back(cbr->thenBlock.id);
    if (cbr->elseBlock.valid()) out.push_back(cbr->elseBlock.id);
  }
}

void collectInstNonPhiUses(const InstPayload& p, std::vector<ValueId>& out) {
  out.clear();
  if (std::holds_alternative<Phi>(p)) return;
  collectOperands(p, out);
}

bool isPureSplittablePayload(const InstPayload& p) noexcept {
  return !std::holds_alternative<Phi>(p) && !std::holds_alternative<Discard>(p) &&
         !std::holds_alternative<StoreScratch>(p) && !std::holds_alternative<StoreOutput>(p);
}

bool isSupportedZeroType(ValueType t) noexcept {
  if (t.scalar == ScalarType::Float32) {
    return t.lanes >= 1u && t.lanes <= 4u;
  }
  return t.lanes == 1u && (t.scalar == ScalarType::Int32 || t.scalar == ScalarType::UInt32 ||
                           t.scalar == ScalarType::Bool);
}

bool isLiveNonVoid(const IrModule& mod, u32 v) noexcept {
  if (v >= mod.instructions.size()) return false;
  const auto& inst = mod.instructions[v];
  return !inst.dead && inst.type.scalar != ScalarType::Void;
}

ValueId substValIdMap(const std::unordered_map<u32, u32>& phiLookup, ValueId v) noexcept {
  if (auto it = phiLookup.find(v.id); it != phiLookup.end()) {
    return ValueId{it->second};
  }
  return v;
}

InstPayload substSplitPayload(const std::unordered_map<u32, u32>& phiLookup,
                              const InstPayload& p) {
  auto sv = [&](ValueId v) noexcept { return substValIdMap(phiLookup, v); };
  auto so = [&](const std::optional<ValueId>& opt) noexcept -> std::optional<ValueId> {
    if (!opt.has_value()) return std::nullopt;
    return sv(*opt);
  };
  return std::visit(
      Overloaded{
          [&](const LoadConstFloat& x) -> InstPayload {
            return LoadConstFloat{x.index, so(x.relAddr)};
          },
          [&](const LoadScratch& x) -> InstPayload { return LoadScratch{x.scratch, sv(x.index)}; },
          [&](const StoreScratch& x) -> InstPayload {
            return StoreScratch{x.scratch, sv(x.index), sv(x.value), x.writeMask};
          },
          [&](const UnaryOp& x) -> InstPayload { return UnaryOp{x.op, sv(x.src)}; },
          [&](const BinaryOp& x) -> InstPayload { return BinaryOp{x.op, sv(x.lhs), sv(x.rhs)}; },
          [&](const TernaryOp& x) -> InstPayload {
            return TernaryOp{x.op, sv(x.a), sv(x.b), sv(x.c)};
          },
          [&](const Swizzle& x) -> InstPayload {
            return Swizzle{sv(x.src), x.lanes, x.outLanes};
          },
          [&](const ExtractLane& x) -> InstPayload { return ExtractLane{sv(x.src), x.lane}; },
          [&](const ConstructVec& x) -> InstPayload {
            ConstructVec out = x;
            for (u8 k = 0u; k < x.count && k < 4u; ++k) {
              out.elems[k] = sv(x.elems[k]);
            }
            return out;
          },
          [&](const WriteMaskMerge& x) -> InstPayload {
            return WriteMaskMerge{sv(x.base), sv(x.value), x.mask};
          },
          [&](const SampleTex& x) -> InstPayload {
            return SampleTex{x.sampler,
                             x.kind,
                             sv(x.coord),
                             so(x.biasOrLod),
                             so(x.ddx),
                             so(x.ddy),
                             x.projected,
                             x.flip2D,
                             x.allowPs1StageProjection,
                             so(x.ps1BumpDelta)};
          },
          [&](const Discard& x) -> InstPayload { return Discard{so(x.condition)}; },
          [&](const StoreOutput& x) -> InstPayload { return StoreOutput{x.output, sv(x.value)}; },
          [&](const auto& other) -> InstPayload { return other; },
      },
      p);
}

bool wfSplitCondStepCheck(const IrModule& mod, u32 condBb, u32 thenBb, u32 cutPos) {
  const u32 nBlk = static_cast<u32>(mod.blocks.size());
  const u32 nInst = static_cast<u32>(mod.instructions.size());
  if (nBlk == 0u || condBb >= nBlk || thenBb >= nBlk || thenBb == 0u || condBb == thenBb) {
    return false;
  }
  const auto* cbr = std::get_if<CondBranch>(&mod.blocks[condBb].terminator);
  const auto* tbr = std::get_if<Branch>(&mod.blocks[thenBb].terminator);
  if (!cbr || !tbr) return false;
  if (!cbr->thenBlock.valid() || !cbr->elseBlock.valid() || !cbr->cond.valid() ||
      !tbr->target.valid()) {
    return false;
  }
  const u32 cond = cbr->cond.id;
  const u32 eBb = cbr->elseBlock.id;
  const u32 mergeBb = tbr->target.id;
  const auto& thenInsts = mod.blocks[thenBb].instIndices;
  if (cbr->thenBlock.id != thenBb || eBb == thenBb || eBb == 0u || eBb == condBb || eBb >= nBlk ||
      mergeBb >= nBlk || mergeBb == 0u || mergeBb == thenBb || mergeBb == condBb ||
      cond >= nInst || mod.instructions[cond].dead || cutPos == 0u ||
      cutPos >= thenInsts.size()) {
    return false;
  }

  std::vector<bool> inThen(nInst, false);
  std::vector<bool> inHead(nInst, false);
  std::vector<bool> inTail(nInst, false);
  for (size_t i = 0u; i < thenInsts.size(); ++i) {
    const u32 id = thenInsts[i];
    if (id >= nInst || id == cond || inThen[id]) return false;
    inThen[id] = true;
    if (i < cutPos) {
      inHead[id] = true;
    } else {
      inTail[id] = true;
    }
    const auto& inst = mod.instructions[id];
    const u32 resId = inst.result.valid() ? inst.result.id : id;
    if (!inst.dead && (resId != id || !isPureSplittablePayload(inst.payload))) {
      return false;
    }
  }

  // entryNoPhi
  for (u32 idx : mod.blocks[0].instIndices) {
    if (idx < nInst && !mod.instructions[idx].dead &&
        std::holds_alternative<Phi>(mod.instructions[idx].payload)) {
      return false;
    }
  }

  // allInstResOk (void instructions leave `result` invalid and serialize as `i`)
  for (u32 i = 0u; i < nInst; ++i) {
    const auto& inst = mod.instructions[i];
    if (!inst.dead && inst.result.valid() && inst.result.id != i) return false;
  }

  std::vector<u32> succs;
  std::vector<ValueId> ops;
  std::vector<u32> livePhiOwner(nInst, kInvalidId);
  for (u32 b = 0u; b < nBlk; ++b) {
    const auto& bb = mod.blocks[b];
    collectTermSuccIds(bb.terminator, succs);
    for (u32 s : succs) {
      if (s >= nBlk || s == 0u) return false;
      if (s == thenBb && b != condBb) return false;
    }
    if (const auto* bcbr = std::get_if<CondBranch>(&bb.terminator)) {
      if (!bcbr->cond.valid() || bcbr->cond.id >= nInst) return false;
      if (b != thenBb && inHead[bcbr->cond.id]) return false;
    }
    for (u32 id : bb.instIndices) {
      if (id >= nInst) return false;
      if (b != thenBb && (inHead[id] || inTail[id])) return false;
      const auto& inst = mod.instructions[id];
      if (inst.dead) continue;
      if (const auto* phi = std::get_if<Phi>(&inst.payload)) {
        if (livePhiOwner[id] != kInvalidId && livePhiOwner[id] != b) return false;
        livePhiOwner[id] = b;
        for (const auto& [pred, val] : phi->incoming) {
          if (!pred.valid() || pred.id >= nBlk || !val.valid() || val.id >= nInst) return false;
          if (b != thenBb && inHead[val.id] && !(b == mergeBb && pred.id == thenBb)) {
            return false;
          }
          if (b == mergeBb && pred.id == thenBb && inHead[val.id] &&
              !isLiveNonVoid(mod, val.id)) {
            return false;
          }
        }
      } else {
        collectInstNonPhiUses(inst.payload, ops);
        for (ValueId u : ops) {
          if (!u.valid() || u.id >= nInst) return false;
          if (b != thenBb && inHead[u.id]) return false;
        }
      }
    }
  }

  // tailReadsInBounds + noDeadHeadInTail
  for (size_t i = cutPos; i < thenInsts.size(); ++i) {
    const auto& inst = mod.instructions[thenInsts[i]];
    if (inst.dead) continue;
    collectInstNonPhiUses(inst.payload, ops);
    for (ValueId u : ops) {
      if (!u.valid() || u.id >= nInst) return false;
      if (inHead[u.id] && !isLiveNonVoid(mod, u.id)) return false;
    }
  }

  // headNoFwd (live-only defs) + zeroTysOk for exported head values
  std::vector<bool> defs(nInst, false);
  for (size_t i = 0u; i < cutPos; ++i) {
    const u32 id = thenInsts[i];
    const auto& inst = mod.instructions[id];
    if (inst.dead) continue;
    collectInstNonPhiUses(inst.payload, ops);
    for (ValueId u : ops) {
      if (!u.valid() || u.id >= nInst) return false;
      if (inHead[u.id] && !defs[u.id]) return false;
    }
    defs[id] = true;
  }

  // Check supported zero types for exported values.
  std::vector<bool> usedOutside(nInst, false);
  for (size_t i = cutPos; i < thenInsts.size(); ++i) {
    const auto& inst = mod.instructions[thenInsts[i]];
    if (inst.dead) continue;
    collectInstNonPhiUses(inst.payload, ops);
    for (ValueId u : ops) {
      if (u.valid() && u.id < nInst && inHead[u.id]) usedOutside[u.id] = true;
    }
  }
  for (u32 mid : mod.blocks[mergeBb].instIndices) {
    const auto& inst = mod.instructions[mid];
    if (inst.dead) continue;
    if (const auto* phi = std::get_if<Phi>(&inst.payload)) {
      for (const auto& [pred, val] : phi->incoming) {
        if (pred.valid() && pred.id == thenBb && val.valid() && val.id < nInst &&
            inHead[val.id]) {
          usedOutside[val.id] = true;
        }
      }
    }
  }
  for (size_t i = 0u; i < cutPos; ++i) {
    const u32 id = thenInsts[i];
    if (isLiveNonVoid(mod, id) && usedOutside[id] &&
        !isSupportedZeroType(mod.instructions[id].type)) {
      return false;
    }
  }

  return true;
}

bool applySplitOneCondBlock(IrModule& mod, u32 condBb, u32 thenBb, u32 cutPos) {
  if (!wfSplitCondStepCheck(mod, condBb, thenBb, cutPos)) return false;

  const auto cbr = std::get<CondBranch>(mod.blocks[condBb].terminator);
  const auto tbr = std::get<Branch>(mod.blocks[thenBb].terminator);
  const ValueId cond = cbr.cond;
  const u32 eBb = cbr.elseBlock.id;
  const u32 mergeBb = tbr.target.id;
  const u32 oldBlockCount = static_cast<u32>(mod.blocks.size());
  const u32 joinBb = oldBlockCount;
  const u32 then1Bb = oldBlockCount + 1u;

  const auto& thenInsts = mod.blocks[thenBb].instIndices;
  std::vector<u32> head(thenInsts.begin(), thenInsts.begin() + cutPos);
  std::vector<u32> tail(thenInsts.begin() + cutPos, thenInsts.end());

  const u32 oldInstCount = static_cast<u32>(mod.instructions.size());
  std::vector<bool> inHead(oldInstCount, false);
  for (u32 id : head) inHead[id] = true;

  std::vector<bool> usedOutside(oldInstCount, false);
  std::vector<ValueId> ops;
  for (u32 tid : tail) {
    const auto& inst = mod.instructions[tid];
    if (inst.dead) continue;
    collectInstNonPhiUses(inst.payload, ops);
    for (ValueId u : ops) {
      if (u.valid() && u.id < oldInstCount && inHead[u.id]) usedOutside[u.id] = true;
    }
  }
  for (u32 mid : mod.blocks[mergeBb].instIndices) {
    const auto& inst = mod.instructions[mid];
    if (inst.dead) continue;
    if (const auto* phi = std::get_if<Phi>(&inst.payload)) {
      for (const auto& [pred, val] : phi->incoming) {
        if (pred.valid() && pred.id == thenBb && val.valid() && val.id < oldInstCount &&
            inHead[val.id]) {
          usedOutside[val.id] = true;
        }
      }
    }
  }

  std::vector<u32> exported;
  for (u32 v : head) {
    if (isLiveNonVoid(mod, v) && usedOutside[v]) {
      exported.push_back(v);
    }
  }

  // Exact interleaved zero-cache + join-Phi emission matching Lean `buildJoinPhis`.
  std::vector<u32> zeroPrependIds;
  std::map<std::pair<u32, u8>, u32> zeroCache;
  std::vector<u32> joinPhiIds;
  std::unordered_map<u32, u32> phiLookup;

  auto pushInst = [&](ValueType ty, InstPayload payload) -> u32 {
    const u32 id = static_cast<u32>(mod.instructions.size());
    mod.instructions.push_back(
        IrInstruction{ValueId{id}, ty, PrecisionHint::Full, false, std::move(payload)});
    return id;
  };

  auto emitZeroCached = [&](ValueType ty) -> u32 {
    const std::pair<u32, u8> key{static_cast<u32>(ty.scalar), ty.lanes};
    if (auto it = zeroCache.find(key); it != zeroCache.end()) return it->second;
    u32 zid = kInvalidId;
    if (ty.scalar == ScalarType::Float32 && ty.lanes == 1u) {
      zid = pushInst(ty, ConstFloat{0.0f});
      zeroPrependIds.push_back(zid);
    } else if (ty.scalar == ScalarType::Float32 && ty.lanes == 4u) {
      zid = pushInst(ty, ConstFloat4{{0.0f, 0.0f, 0.0f, 0.0f}});
      zeroPrependIds.push_back(zid);
    } else if (ty.scalar == ScalarType::Int32 && ty.lanes == 1u) {
      zid = pushInst(ty, ConstInt{0});
      zeroPrependIds.push_back(zid);
    } else if (ty.scalar == ScalarType::UInt32 && ty.lanes == 1u) {
      zid = pushInst(ty, ConstUInt{0u});
      zeroPrependIds.push_back(zid);
    } else if (ty.scalar == ScalarType::Bool && ty.lanes == 1u) {
      zid = pushInst(ty, ConstBool{false});
      zeroPrependIds.push_back(zid);
    } else if (ty.scalar == ScalarType::Float32 && (ty.lanes == 2u || ty.lanes == 3u)) {
      const u32 zs = [&]() -> u32 {
        const std::pair<u32, u8> skey{static_cast<u32>(ScalarType::Float32), 1u};
        if (auto sit = zeroCache.find(skey); sit != zeroCache.end()) return sit->second;
        const u32 z0 = pushInst(ValueType::f32Ty(1u), ConstFloat{0.0f});
        zeroPrependIds.push_back(z0);
        zeroCache[skey] = z0;
        return z0;
      }();
      ConstructVec cv{};
      cv.count = ty.lanes;
      for (u8 k = 0u; k < ty.lanes; ++k) cv.elems[k] = ValueId{zs};
      zid = pushInst(ty, cv);
      zeroPrependIds.push_back(zid);
    }
    zeroCache[key] = zid;
    return zid;
  };

  for (u32 v : exported) {
    const ValueType ty = mod.instructions[v].type;
    const u32 zId = emitZeroCached(ty);
    const u32 phiId =
        pushInst(ty, Phi{{{BlockId{thenBb}, ValueId{v}}, {BlockId{condBb}, ValueId{zId}}}});
    phiLookup[v] = phiId;
    joinPhiIds.push_back(phiId);
  }

  // Rewrite live instructions in `tail`.
  for (u32 tid : tail) {
    auto& inst = mod.instructions[tid];
    if (inst.dead) continue;
    inst.payload = substSplitPayload(phiLookup, inst.payload);
  }

  // Rewrite all live Phis across blocks `0 .. oldBlockCount - 1`.
  for (u32 b = 0u; b < oldBlockCount; ++b) {
    for (u32 id : mod.blocks[b].instIndices) {
      auto& inst = mod.instructions[id];
      if (inst.dead) continue;
      if (auto* phi = std::get_if<Phi>(&inst.payload)) {
        for (auto& [pred, val] : phi->incoming) {
          if (pred.id == thenBb) {
            pred = BlockId{then1Bb};
            val = substValIdMap(phiLookup, val);
          } else if (b == eBb && pred.id == condBb) {
            pred = BlockId{joinBb};
          }
        }
      }
    }
  }

  // Update blocks (prepend zeros to block 0 BEFORE updating condBb terminator when condBb == 0).
  if (!zeroPrependIds.empty()) {
    auto& b0 = mod.blocks[0].instIndices;
    b0.insert(b0.begin(), zeroPrependIds.begin(), zeroPrependIds.end());
  }
  mod.blocks[condBb].terminator = CondBranch{cond, BlockId{thenBb}, BlockId{joinBb}};
  mod.blocks[thenBb].id = BlockId{thenBb};
  mod.blocks[thenBb].instIndices = std::move(head);
  mod.blocks[thenBb].terminator = Branch{BlockId{joinBb}};
  mod.blocks.push_back(BasicBlock{BlockId{joinBb}, "split_join_" + std::to_string(joinBb),
                                  std::move(joinPhiIds),
                                  CondBranch{cond, BlockId{then1Bb}, BlockId{eBb}}});
  mod.blocks.push_back(BasicBlock{BlockId{then1Bb}, "split_then_" + std::to_string(then1Bb),
                                  std::move(tail), Branch{BlockId{mergeBb}}});
  return true;
}

std::optional<u32> chooseSplitCutPos(const IrModule& mod, u32 thenBb, u32 mergeBb) {
  const auto& thenInsts = mod.blocks[thenBb].instIndices;
  const size_t n = thenInsts.size();
  if (n < 2u) return std::nullopt;

  std::vector<u32> prefSamples(n + 1u, 0u);
  std::vector<u32> prefInsts(n + 1u, 0u);
  for (size_t i = 0u; i < n; ++i) {
    prefSamples[i + 1u] = prefSamples[i];
    prefInsts[i + 1u] = prefInsts[i];
    const u32 id = thenInsts[i];
    if (id >= mod.instructions.size()) return std::nullopt;
    const auto& inst = mod.instructions[id];
    if (!inst.dead) {
      ++prefInsts[i + 1u];
      if (std::holds_alternative<SampleTex>(inst.payload)) {
        ++prefSamples[i + 1u];
      }
    }
  }

  const u32 totalSamples = prefSamples[n];
  const u32 totalInsts = prefInsts[n];
  const bool sampleTriggered = totalSamples >= kSplitTriggerSamples;
  const bool instTriggered = totalInsts >= kSplitTriggerInsts;
  if (!sampleTriggered && !instTriggered) return std::nullopt;

  size_t anchor = 1u;
  bool foundAnchor = false;
  if (sampleTriggered) {
    for (size_t i = 1u; i < n; ++i) {
      if (prefSamples[i] >= kSplitTargetSamples &&
          totalSamples - prefSamples[i] >= kSplitMinTailSamples) {
        anchor = i;
        foundAnchor = true;
        break;
      }
    }
  } else {
    for (size_t i = 1u; i < n; ++i) {
      if (prefInsts[i] >= kSplitTargetInsts && totalInsts - prefInsts[i] >= kSplitMinTailInsts) {
        anchor = i;
        foundAnchor = true;
        break;
      }
    }
  }
  if (!foundAnchor) return std::nullopt;

  const u32 nInst = static_cast<u32>(mod.instructions.size());
  std::vector<bool> inThen(nInst, false);
  for (u32 id : thenInsts) {
    if (id < nInst) inThen[id] = true;
  }
  std::vector<int> lastUsePos(nInst, -1);
  std::vector<ValueId> ops;
  for (size_t i = 0u; i < n; ++i) {
    const auto& inst = mod.instructions[thenInsts[i]];
    if (inst.dead) continue;
    collectInstNonPhiUses(inst.payload, ops);
    for (ValueId u : ops) {
      if (u.valid() && u.id < nInst && inThen[u.id]) {
        lastUsePos[u.id] = static_cast<int>(i);
      }
    }
  }
  std::vector<bool> usedInMergePhi(nInst, false);
  for (u32 mid : mod.blocks[mergeBb].instIndices) {
    if (mid >= nInst) continue;
    const auto& inst = mod.instructions[mid];
    if (inst.dead) continue;
    if (const auto* phi = std::get_if<Phi>(&inst.payload)) {
      for (const auto& [pred, val] : phi->incoming) {
        if (pred.valid() && pred.id == thenBb && val.valid() && val.id < nInst && inThen[val.id]) {
          usedInMergePhi[val.id] = true;
        }
      }
    }
  }

  const size_t lo = anchor > kSplitCutSearchHalfWindow ? anchor - kSplitCutSearchHalfWindow : 1u;
  const size_t hi = std::min(n - 1u, anchor + kSplitCutSearchHalfWindow);
  std::optional<u32> bestCut;
  u32 bestLanes = 0xffffffffu;
  size_t bestDist = static_cast<size_t>(-1);
  for (size_t cut = lo; cut <= hi; ++cut) {
    if (sampleTriggered) {
      if (prefSamples[cut] == 0u || totalSamples - prefSamples[cut] < kSplitMinTailSamples) {
        continue;
      }
    }
    if (instTriggered) {
      if (prefInsts[cut] == 0u || totalInsts - prefInsts[cut] < kSplitMinTailInsts) {
        continue;
      }
    }
    u32 lanes = 0u;
    for (size_t i = 0u; i < cut; ++i) {
      const u32 id = thenInsts[i];
      if (isLiveNonVoid(mod, id) &&
          (lastUsePos[id] >= static_cast<int>(cut) || usedInMergePhi[id])) {
        lanes += mod.instructions[id].type.lanes;
      }
    }
    const size_t dist = cut > anchor ? cut - anchor : anchor - cut;
    if (!bestCut.has_value() || lanes < bestLanes || (lanes == bestLanes && dist < bestDist)) {
      bestCut = static_cast<u32>(cut);
      bestLanes = lanes;
      bestDist = dist;
    }
  }
  return bestCut;
}

u32 splitHeavyCondBlocks(IrModule& mod, std::vector<SplitCondStep>* outSteps = nullptr) {
  u32 splits = 0u;
  auto visitNodes = [&](auto& self, std::vector<StructuredNode>& nodes) -> void {
    for (size_t idx = 0u; idx < nodes.size() && splits < kSplitMaxSplitsPerModule;) {
      if (auto* ifn = std::get_if<IfNode>(&nodes[idx])) {
        if (ifn->thenBody.size() == 1u && std::holds_alternative<BlockNode>(ifn->thenBody[0]) &&
            ifn->condBlock.valid() && ifn->condBlock.id < mod.blocks.size() &&
            ifn->mergeBlock.valid() && ifn->mergeBlock.id < mod.blocks.size()) {
          const u32 condBb = ifn->condBlock.id;
          const u32 thenBb = std::get<BlockNode>(ifn->thenBody[0]).block.id;
          if (thenBb < mod.blocks.size()) {
            const auto* cbr = std::get_if<CondBranch>(&mod.blocks[condBb].terminator);
            const auto* tbr = std::get_if<Branch>(&mod.blocks[thenBb].terminator);
            if (cbr && tbr && cbr->thenBlock.valid() && cbr->thenBlock.id == thenBb &&
                tbr->target.valid() && tbr->target.id == ifn->mergeBlock.id) {
              const auto cutOpt = chooseSplitCutPos(mod, thenBb, ifn->mergeBlock.id);
              if (cutOpt.has_value() && wfSplitCondStepCheck(mod, condBb, thenBb, *cutOpt)) {
                const u32 joinBb = static_cast<u32>(mod.blocks.size());
                const u32 then1Bb = joinBb + 1u;
                const ValueId cond = cbr->cond;
                const BlockId origMerge = ifn->mergeBlock;
                std::vector<StructuredNode> origElse = std::move(ifn->elseBody);
                if (applySplitOneCondBlock(mod, condBb, thenBb, *cutOpt)) {
                  if (outSteps != nullptr) {
                    outSteps->push_back(SplitCondStep{condBb, thenBb, *cutOpt});
                  }
                  ++splits;
                  nodes[idx] = IfNode{BlockId{condBb},
                                      cond,
                                      {BlockNode{BlockId{thenBb}}},
                                      {},
                                      BlockId{joinBb}};
                  nodes.insert(nodes.begin() + static_cast<std::ptrdiff_t>(idx + 1u),
                               BlockNode{BlockId{joinBb}});
                  nodes.insert(nodes.begin() + static_cast<std::ptrdiff_t>(idx + 2u),
                               IfNode{BlockId{joinBb},
                                      cond,
                                      {BlockNode{BlockId{then1Bb}}},
                                      std::move(origElse),
                                      origMerge});
                  // Advance to the newly created second IfNode so heavy tails continue splitting.
                  idx += 2u;
                  continue;
                }
                ifn->elseBody = std::move(origElse);
              }
            }
          }
        }
        self(self, ifn->thenBody);
        self(self, ifn->elseBody);
      } else if (auto* ln = std::get_if<LoopNode>(&nodes[idx])) {
        self(self, ln->body);
      } else if (auto* cn = std::get_if<CallNode>(&nodes[idx])) {
        self(self, cn->body);
      }
      ++idx;
    }
  };
  visitNodes(visitNodes, mod.structuredBody);
  return splits;
}

}  // namespace

IrOptStats optimizeSsaIrTracked(IrModule& mod, const IrOptOptions& opts,
                                std::vector<u32>* originPreId, std::vector<u32>* outBlockToPre) {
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
  if (opts.enableHeavyBranchSplit) {
    total.heavyBranchesSplit = splitHeavyCondBlocks(mod);
  }
  return total;
}

IrOptStats optimizeSsaIr(IrModule& mod, const IrOptOptions& opts) {
  return optimizeSsaIrTracked(mod, opts, nullptr, nullptr);
}

IrOptStats optimizeSsaIrWithTrace(IrModule& mod, OptTranslationTrace& outTrace,
                                  const IrOptOptions& opts, bool fastMath) {
  const IrModule preIr = mod;
  IrOptOptions effOpts = opts;
  effOpts.fastMath = fastMath;
  IrOptOptions preSplitOpts = effOpts;
  preSplitOpts.enableHeavyBranchSplit = false;
  std::vector<u32> originPreId;
  std::vector<u32> postToPreBlock;
  IrOptStats stats = optimizeSsaIrTracked(mod, preSplitOpts, &originPreId, &postToPreBlock);
  IrModule midIr;
  std::vector<u8> demandedPreSplit;
  std::vector<SplitCondStep> splitSteps;
  if (effOpts.enableHeavyBranchSplit) {
    midIr = mod;
    stats.heavyBranchesSplit = splitHeavyCondBlocks(mod, &splitSteps);
    if (!splitSteps.empty()) {
      demandedPreSplit = computeIrDemandedLaneMasks(midIr, generated::OptDemandPassKind::Dce);
    }
  }
  const std::vector<u8> demandedPost =
      computeIrDemandedLaneMasks(mod, generated::OptDemandPassKind::Dce);
  const std::vector<std::vector<u32>> domPre = computeIrDominators(preIr);
  outTrace.fastMath = fastMath;
  outTrace.optTraceV1Text =
      serializeOptTraceV1(fastMath, preIr, mod, postToPreBlock, originPreId, demandedPost, domPre,
                          splitSteps.empty() ? nullptr : &midIr,
                          splitSteps.empty() ? nullptr : &demandedPreSplit,
                          splitSteps.empty() ? nullptr : &splitSteps);
  return stats;
}

}  // namespace dxmt9::ir
