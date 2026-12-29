// @formal-binding: domain=shader lean=Dxmt9AirValidator.Validator
#include "shader/air/dxmt9_shader_air_internal.hpp"

#include "shader/abi/dxmt9_ffp_vertex_layout.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"
#include "shader/generated/dxmt9_opt_tables.generated.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace dxmt9::air::detail {

using ::dxmt9::d3d9bc::D3DShaderStage;
using ::dxmt9::util::Overloaded;

bool AirEmitState::isDepthSampler(const SamplerDecl& sd) const noexcept {
  return !isVs && sd.textureType == core::TextureType::TwoD && sd.index < 16u &&
         ((sampledDepthMask & (1u << sd.index)) != 0u);
}

bool AirEmitState::isShadowCompareSampler(const SamplerDecl& sd) const noexcept {
  return !isVs && sd.textureType == core::TextureType::TwoD && sd.index < 16u &&
         ((shadowCompareMask & (1u << sd.index)) != 0u);
}

bool AirEmitState::isHalfSampler(const SamplerDecl& sd) const noexcept {
  return !isVs && sd.index < 16u && !isDepthSampler(sd) &&
         ((fetch4UsedMask & (1u << sd.index)) == 0u) && ((halfSampleMask & (1u << sd.index)) != 0u);
}

const char* AirEmitState::airTexSuffix(core::TextureType tt, bool isDepth) const noexcept {
  if (isDepth) return "depth_2d";
  switch (tt) {
    case core::TextureType::Cube:
      return "texture_cube";
    case core::TextureType::Volume:
      return "texture_3d";
    case core::TextureType::TwoD:
    case core::TextureType::Array2D:
    default:
      return "texture_2d";
  }
}

u32 AirEmitState::llvmTypeForIr(ValueType t) {
  switch (t.scalar) {
    case ScalarType::Void:
      return b.voidTy;
    case ScalarType::Bool:
      return b.getVectorTy(b.i1Ty, t.lanes);
    case ScalarType::Int32:
    case ScalarType::UInt32:
      return b.getVectorTy(b.i32Ty, t.lanes);
    case ScalarType::Float16:
      return b.getVectorTy(b.f16Ty, t.lanes);
    case ScalarType::Float32:
      return b.getVectorTy(b.f32Ty, t.lanes);
  }
  return b.f32Ty;
}

std::optional<u8> AirEmitState::fusedTileSlotForSampler(u32 samplerStage) const noexcept {
  if (!isVs && mod.abiContract.has_value()) {
    const i32 idx = mod.abiContract->findFusedTileInputIndex(samplerStage);
    if (idx >= 0) {
      return mod.abiContract->fusedTileLogicalSlots[static_cast<size_t>(idx)];
    }
  }
  return std::nullopt;
}

std::optional<u8> AirEmitState::stageInD3dTypeForInput(const InputDecl& in) const noexcept {
  if (isVs && mod.abiContract && mod.abiContract->vertexFetchMode == VertexFetchMode::StageIn &&
      in.registerIndex < mod.abiContract->vertexInputs.size() &&
      mod.abiContract->vertexInputs[in.registerIndex].valid) {
    return mod.abiContract->vertexInputs[in.registerIndex].d3dType;
  }
  return std::nullopt;
}

std::string AirEmitState::floatSuffixForInst(u32 id) const {
  const auto& inst = mod.instructions[id];
  const char* sc = (inst.type.scalar == ScalarType::Float16) ? "f16" : "f32";
  const u8 lanes = emittedLanesForInst(id);
  return (lanes > 1u) ? (".v" + std::to_string(lanes) + sc) : (std::string(".") + sc);
}

std::string AirEmitState::floatVecSuffix(u32 lanes) {
  return (lanes > 1u) ? (".v" + std::to_string(lanes) + "f32") : std::string(".f32");
}

u32 AirEmitState::requireIntrinsicFn(std::string_view name) {
  const auto it = intrinsicFnIndices.find(std::string(name));
  if (it == intrinsicFnIndices.end() || it->second == 0u || it->second >= b.functions.size()) {
    if (bodyEmitError.empty()) {
      bodyEmitError = "undeclared AIR intrinsic: " + std::string(name);
    }
    return kInvalidId;
  }
  return it->second;
}

u8 AirEmitState::laneCountForMask(u8 mask) noexcept {
  return static_cast<u8>(std::popcount(static_cast<unsigned>(mask & 0xfu)));
}

u8 AirEmitState::compactLaneIndex(u8 mask, u8 origLane) noexcept {
  const u8 below = static_cast<u8>((mask & 0xfu) & ((1u << (origLane & 3u)) - 1u));
  return static_cast<u8>(std::popcount(static_cast<unsigned>(below)));
}

u32 AirEmitState::narrowShuffleKey(u8 wantLanes, u8 i0, u8 i1, u8 i2, u8 i3) noexcept {
  return static_cast<u32>(wantLanes) | (static_cast<u32>(i0) << 4u) | (static_cast<u32>(i1) << 8u) |
         (static_cast<u32>(i2) << 12u) | (static_cast<u32>(i3) << 16u);
}

u8 AirEmitState::fullMaskForInst(u32 id) const noexcept {
  if (id >= mod.instructions.size()) return 0u;
  const u8 lanes = mod.instructions[id].type.lanes;
  if (lanes == 0u) return 0u;
  return lanes >= 4u ? 0xfu : static_cast<u8>((1u << lanes) - 1u);
}

u8 AirEmitState::emittedMaskForInst(u32 id) const noexcept {
  if (id < effectiveLaneMask.size() && effectiveLaneMask[id] != 0u) {
    return effectiveLaneMask[id];
  }
  return fullMaskForInst(id);
}

u8 AirEmitState::emittedLanesForInst(u32 id) const noexcept {
  if (id >= mod.instructions.size()) return 0u;
  if ((mod.instructions[id].type == ValueType::f32Ty(4u) ||
       mod.instructions[id].type == ValueType::f16Ty(4u) ||
       mod.instructions[id].type == ValueType::boolTy(4u)) &&
      id < effectiveLaneMask.size() && effectiveLaneMask[id] != 0u) {
    return laneCountForMask(effectiveLaneMask[id]);
  }
  return mod.instructions[id].type.lanes;
}

u32 AirEmitState::emittedLlvmTypeForInst(u32 id) {
  const auto& t = mod.instructions[id].type;
  return llvmTypeForIr(ValueType{t.scalar, emittedLanesForInst(id)});
}

bool AirEmitState::isNarrowableInst(u32 id) const noexcept {
  if (id >= mod.instructions.size()) return false;
  const auto& inst = mod.instructions[id];
  if (inst.dead) return false;
  if (inst.type == ValueType::boolTy(4u)) {
    if (const auto* bin = std::get_if<BinaryOp>(&inst.payload)) {
      switch (bin->op) {
        case BinaryKind::Eq:
        case BinaryKind::Ne:
        case BinaryKind::Gt:
        case BinaryKind::Ge:
        case BinaryKind::Lt:
        case BinaryKind::Le:
          return bin->lhs.valid() && bin->rhs.valid() && bin->lhs.id < mod.instructions.size() &&
                 bin->rhs.id < mod.instructions.size() &&
                 ((mod.instructions[bin->lhs.id].type == ValueType::f32Ty(4u) &&
                   mod.instructions[bin->rhs.id].type == ValueType::f32Ty(4u)) ||
                  (mod.instructions[bin->lhs.id].type == ValueType::f16Ty(4u) &&
                   mod.instructions[bin->rhs.id].type == ValueType::f16Ty(4u)));
        default:
          return false;
      }
    }
    return false;
  }
  if (inst.type != ValueType::f32Ty(4u) && inst.type != ValueType::f16Ty(4u)) return false;
  return std::visit(Overloaded{
                        [](const ConstFloat4&) { return true; },
                        [&](const LoadConstFloat& x) {
                          return !x.relAddr.has_value() && !mod.hasRuntimeConstWrites;
                        },
                        [](const UnaryOp& u) {
                          switch (u.op) {
                            case UnaryKind::Neg:
                            case UnaryKind::Abs:
                            case UnaryKind::Rcp:
                            case UnaryKind::Rsq:
                            case UnaryKind::Sqrt:
                            case UnaryKind::Exp2:
                            case UnaryKind::Exp:
                            case UnaryKind::Log2:
                            case UnaryKind::Frc:
                            case UnaryKind::Sin:
                            case UnaryKind::Cos:
                            case UnaryKind::Floor:
                            case UnaryKind::Round:
                            case UnaryKind::Saturate:
                            case UnaryKind::Sgn:
                            case UnaryKind::Ddx:
                            case UnaryKind::Ddy:
                              return true;
                            default:
                              return false;
                          }
                        },
                        [](const BinaryOp& bin) {
                          switch (bin.op) {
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
                        },
                        [&](const TernaryOp& t) {
                          switch (t.op) {
                            case TernaryKind::Mad:
                            case TernaryKind::Lrp:
                            case TernaryKind::Cmp:
                            case TernaryKind::Cnd:
                              return true;
                            case TernaryKind::Select:
                              return t.a.valid() && t.a.id < mod.instructions.size() &&
                                     (mod.instructions[t.a.id].type.lanes == 1u ||
                                      (mod.instructions[t.a.id].type == ValueType::boolTy(4u) &&
                                       isNarrowableInst(t.a.id)));
                            default:
                              return false;
                          }
                        },
                        [&](const Swizzle& swz) {
                          return swz.src.valid() && swz.src.id < mod.instructions.size() &&
                                 mod.instructions[swz.src.id].type.isFloat();
                        },
                        [](const ConstructVec&) { return true; },
                        [](const WriteMaskMerge&) { return true; },
                        [](const Phi&) { return true; },
                        [](const auto&) { return false; },
                    },
                    inst.payload);
}

bool AirEmitState::isScalarConstBankLoad(u32 id) const noexcept {
  if (id >= mod.instructions.size()) return false;
  const auto& inst = mod.instructions[id];
  if (inst.dead || inst.type != ValueType::f32Ty(4u)) return false;
  const auto* lcf = std::get_if<LoadConstFloat>(&inst.payload);
  if (!lcf || lcf->relAddr.has_value() || mod.hasRuntimeConstWrites) return false;
  if (mod.defFloats.contains(lcf->index)) return false;
  return laneCountForMask(emittedMaskForInst(id)) == 1u;
}

namespace {

struct FxcLaneRef {
  u32 id = kInvalidId;
  u8 lane = 0u;
  bool operator==(const FxcLaneRef&) const = default;
};

// Matches FXC's SM3 `trunc(x)` lowering used before `MOVA`:
//   fma(slt(x, -x), slt(-frc(x), frc(x)), x + -frc(x))
// optionally wrapped by `round`, tracing `(ValueId, lane)` through same-block
// lane/swizzle/merge/construct ops so all 6 occurrences resolve to one lane.
std::optional<FxcLaneRef> tryMatchFxcTruncSource(const IrModule& mod,
                                                 const std::vector<u32>& instBb, u32 startId,
                                                 u32 curBb) {
  if (curBb == kInvalidId || startId >= mod.instructions.size()) return std::nullopt;
  auto inBlock = [&](FxcLaneRef r) -> bool {
    return r.id < mod.instructions.size() && !mod.instructions[r.id].dead && instBb[r.id] == curBb;
  };
  auto resolveLane = [&](u32 id, u8 lane) -> FxcLaneRef {
    for (u32 step = 0u; step < 12u; ++step) {
      if (id >= mod.instructions.size() || mod.instructions[id].dead || instBb[id] != curBb) {
        break;
      }
      const auto& p = mod.instructions[id].payload;
      if (const auto* ex = std::get_if<ExtractLane>(&p)) {
        if (!ex->src.valid() || ex->src.id >= mod.instructions.size()) break;
        lane = static_cast<u8>(ex->lane & 3u);
        id = ex->src.id;
      } else if (const auto* swz = std::get_if<Swizzle>(&p)) {
        if (!swz->src.valid() || swz->src.id >= mod.instructions.size()) break;
        lane = (mod.instructions[swz->src.id].type.lanes == 1u)
                   ? 0u
                   : static_cast<u8>(swz->lanes[lane & 3u] & 3u);
        id = swz->src.id;
      } else if (const auto* wm = std::get_if<WriteMaskMerge>(&p)) {
        const ValueId next = ((wm->mask & (1u << (lane & 3u))) != 0u) ? wm->value : wm->base;
        if (!next.valid() || next.id >= mod.instructions.size()) break;
        id = next.id;
      } else if (const auto* cv = std::get_if<ConstructVec>(&p)) {
        if (lane < cv->count && cv->elems[lane].valid() &&
            cv->elems[lane].id < mod.instructions.size()) {
          id = cv->elems[lane].id;
          lane = 0u;
        } else {
          break;
        }
      } else {
        break;
      }
    }
    return FxcLaneRef{id, lane};
  };
  auto matchNegFrc = [&](FxcLaneRef n) -> std::optional<FxcLaneRef> {
    if (!inBlock(n)) return std::nullopt;
    const auto* neg = std::get_if<UnaryOp>(&mod.instructions[n.id].payload);
    if (!neg || neg->op != UnaryKind::Neg || !neg->src.valid()) return std::nullopt;
    const FxcLaneRef f = resolveLane(neg->src.id, n.lane);
    if (!inBlock(f)) return std::nullopt;
    const auto* frc = std::get_if<UnaryOp>(&mod.instructions[f.id].payload);
    if (!frc || frc->op != UnaryKind::Frc || !frc->src.valid()) return std::nullopt;
    return resolveLane(frc->src.id, f.lane);
  };
  auto matchLt0 = [&](FxcLaneRef n, FxcLaneRef x) -> bool {
    if (!inBlock(n)) return false;
    const auto* slt = std::get_if<BinaryOp>(&mod.instructions[n.id].payload);
    if (!slt || slt->op != BinaryKind::Slt || !slt->lhs.valid() || !slt->rhs.valid()) return false;
    if (resolveLane(slt->lhs.id, n.lane) != x) return false;
    const FxcLaneRef r = resolveLane(slt->rhs.id, n.lane);
    if (!inBlock(r)) return false;
    const auto* neg = std::get_if<UnaryOp>(&mod.instructions[r.id].payload);
    if (!neg || neg->op != UnaryKind::Neg || !neg->src.valid()) return false;
    return resolveLane(neg->src.id, r.lane) == x;
  };
  auto matchFrcNz = [&](FxcLaneRef n, FxcLaneRef x) -> bool {
    if (!inBlock(n)) return false;
    const auto* slt = std::get_if<BinaryOp>(&mod.instructions[n.id].payload);
    if (!slt || slt->op != BinaryKind::Slt || !slt->lhs.valid() || !slt->rhs.valid()) return false;
    if (matchNegFrc(resolveLane(slt->lhs.id, n.lane)) != x) return false;
    const FxcLaneRef r = resolveLane(slt->rhs.id, n.lane);
    if (!inBlock(r)) return false;
    const auto* frc = std::get_if<UnaryOp>(&mod.instructions[r.id].payload);
    if (!frc || frc->op != UnaryKind::Frc || !frc->src.valid()) return false;
    return resolveLane(frc->src.id, r.lane) == x;
  };

  FxcLaneRef cur = resolveLane(startId, 0u);
  if (inBlock(cur)) {
    if (const auto* ru = std::get_if<UnaryOp>(&mod.instructions[cur.id].payload);
        ru && ru->op == UnaryKind::Round && ru->src.valid()) {
      cur = resolveLane(ru->src.id, cur.lane);
    }
  }
  if (!inBlock(cur)) return std::nullopt;
  const auto* mad = std::get_if<TernaryOp>(&mod.instructions[cur.id].payload);
  if (!mad || mad->op != TernaryKind::Mad || !mad->a.valid() || !mad->b.valid() ||
      !mad->c.valid()) {
    return std::nullopt;
  }
  const FxcLaneRef cRes = resolveLane(mad->c.id, cur.lane);
  if (!inBlock(cRes)) return std::nullopt;
  const auto* add = std::get_if<BinaryOp>(&mod.instructions[cRes.id].payload);
  if (!add || add->op != BinaryKind::Add || !add->lhs.valid() || !add->rhs.valid()) {
    return std::nullopt;
  }
  const FxcLaneRef cL = resolveLane(add->lhs.id, cRes.lane);
  const FxcLaneRef cR = resolveLane(add->rhs.id, cRes.lane);
  FxcLaneRef x{};
  if (matchNegFrc(cR) == cL) {
    x = cL;
  } else if (matchNegFrc(cL) == cR) {
    x = cR;
  } else {
    return std::nullopt;
  }
  const FxcLaneRef aRes = resolveLane(mad->a.id, cur.lane);
  const FxcLaneRef bRes = resolveLane(mad->b.id, cur.lane);
  if (!((matchLt0(aRes, x) && matchFrcNz(bRes, x)) || (matchLt0(bRes, x) && matchFrcNz(aRes, x)))) {
    return std::nullopt;
  }
  if (x.id >= mod.instructions.size() || mod.instructions[x.id].dead ||
      mod.instructions[x.id].type.scalar != ScalarType::Float32 ||
      x.lane >= mod.instructions[x.id].type.lanes || x.id == startId) {
    return std::nullopt;
  }
  return x;
}

}  // namespace

void AirEmitState::computeNarrowPlans() {
  const size_t n = mod.instructions.size();
  effectiveLaneMask.assign(n, 0u);
  output.narrowedInstructionCount = 0u;
  output.scalarConstLoadCount = 0u;
  if (n == 0u) return;

  std::vector<u32> instBb(n, kInvalidId);
  for (u32 b = 0u; b < static_cast<u32>(mod.blocks.size()); ++b) {
    for (u32 id : mod.blocks[b].instIndices) {
      if (id < n) instBb[id] = b;
    }
  }

  const std::vector<u8> demanded =
      ir::computeIrDemandedLaneMasks(mod, ir::generated::OptDemandPassKind::AirOps);

  auto normalizeMask = [&](u32 id, u8 rawMask) -> u8 {
    const auto& inst = mod.instructions[id];
    if (inst.dead) return 0u;
    const u8 full = fullMaskForInst(id);
    if (!isNarrowableInst(id)) return full;
    const u8 m = static_cast<u8>(rawMask & full);
    if (m == 0u || m == full) return full;
    if (const auto* lcf = std::get_if<LoadConstFloat>(&inst.payload)) {
      // Static `def` floats narrow for any 1..3 lanes; constant-buffer loads
      // narrow to a scalar `load float` when exactly 1 lane is demanded, while
      // 2/3-lane loads keep a single 16-byte `<4 x float>` load.
      if (!mod.defFloats.contains(lcf->index) && laneCountForMask(m) != 1u) {
        return full;
      }
    }
    return m;
  };

  for (u32 i = 0u; i < n; ++i) {
    if (mod.instructions[i].dead) continue;
    effectiveLaneMask[i] = normalizeMask(i, demanded[i]);
  }

  // Monotone fixpoint closure: ensure every operand's `effectiveLaneMask` is a
  // bitwise superset of every lane mask that `emitBody()` will request from it.
  // Narrowable `Phi` nodes unify `effectiveLaneMask` across the Phi and all of
  // its incoming operands so every edge carries an identical LLVM vector type
  // with zero extra shuffles. Any non-narrowable consumer (including
  // `CastF32ToF16`, `FloatToInt`, vector-bool comparisons/selects,
  // `StoreOutput`, `StoreScratch`) demands the full IR mask of its operands.
  std::vector<std::vector<u32>> phiConsumers(n);
  for (u32 i = 0u; i < n; ++i) {
    const auto& inst = mod.instructions[i];
    if (inst.dead || !isNarrowableInst(i)) continue;
    if (const auto* p = std::get_if<Phi>(&inst.payload)) {
      for (const auto& [_, val] : p->incoming) {
        if (val.valid() && val.id < n && !mod.instructions[val.id].dead) {
          phiConsumers[val.id].push_back(i);
        }
      }
    }
  }

  std::queue<u32> wl;
  std::vector<bool> inQueue(n, false);
  for (u32 i = 0u; i < n; ++i) {
    if (!mod.instructions[i].dead) {
      wl.push(i);
      inQueue[i] = true;
    }
  }

  auto enqueue = [&](u32 id) {
    if (!inQueue[id]) {
      inQueue[id] = true;
      wl.push(id);
    }
  };

  auto requireOpMask = [&](ValueId v, u8 wantMask) {
    if (!v.valid() || v.id >= n || mod.instructions[v.id].dead || wantMask == 0u) return;
    const u8 full = fullMaskForInst(v.id);
    const u8 clamped =
        (mod.instructions[v.id].type.lanes == 1u) ? 0x1u : static_cast<u8>(wantMask & full);
    if (clamped == 0u) return;
    const u8 cur = effectiveLaneMask[v.id];
    if ((cur & clamped) == clamped) return;
    const u8 next = normalizeMask(v.id, static_cast<u8>(cur | clamped));
    if (next != cur) {
      effectiveLaneMask[v.id] = next;
      enqueue(v.id);
      for (u32 phiId : phiConsumers[v.id]) {
        enqueue(phiId);
      }
    }
  };

  while (!wl.empty()) {
    const u32 idx = wl.front();
    wl.pop();
    inQueue[idx] = false;
    const auto& inst = mod.instructions[idx];
    if (inst.dead) continue;
    const u8 eff = effectiveLaneMask[idx];
    std::visit(
        Overloaded{
            [&](const ExtractLane& ex) {
              if (ex.src.valid() && ex.src.id < n && mod.instructions[ex.src.id].type.isFloat()) {
                requireOpMask(ex.src, static_cast<u8>(1u << (ex.lane & 3u)));
              } else {
                requireOpMask(ex.src, fullMaskForInst(ex.src.id));
              }
            },
            [&](const Swizzle& swz) {
              u8 srcMask = 0u;
              for (u8 k = 0u; k < swz.outLanes && k < 4u; ++k) {
                if ((eff & (1u << k)) != 0u) {
                  srcMask |= static_cast<u8>(1u << (swz.lanes[k] & 3u));
                }
              }
              requireOpMask(swz.src, srcMask);
            },
            [&](const ConstructVec& cv) {
              for (u8 k = 0u; k < cv.count && k < 4u; ++k) {
                if ((eff & (1u << k)) != 0u) {
                  requireOpMask(cv.elems[k], 0x1u);
                }
              }
            },
            [&](const WriteMaskMerge& wm) {
              requireOpMask(wm.base, static_cast<u8>(eff & static_cast<u8>(~wm.mask)));
              requireOpMask(wm.value, static_cast<u8>(eff & wm.mask));
            },
            [&](const UnaryOp& u) {
              if (isNarrowableInst(idx)) {
                requireOpMask(u.src, eff);
              } else {
                requireOpMask(u.src, fullMaskForInst(u.src.id));
                if (u.op == UnaryKind::FloatToInt && inst.type.lanes == 1u && u.src.valid() &&
                    u.src.id < n && mod.instructions[u.src.id].type == ValueType::f32Ty(1u)) {
                  if (const auto fxcX =
                          tryMatchFxcTruncSource(mod, instBb, u.src.id, instBb[idx])) {
                    requireOpMask(ValueId{fxcX->id}, static_cast<u8>(1u << fxcX->lane));
                  }
                }
              }
            },
            [&](const BinaryOp& bin) {
              if (bin.op == BinaryKind::Dp2) {
                requireOpMask(bin.lhs, 0x3u);
                requireOpMask(bin.rhs, 0x3u);
              } else if (bin.op == BinaryKind::Dp3 || bin.op == BinaryKind::Crs) {
                requireOpMask(bin.lhs, 0x7u);
                requireOpMask(bin.rhs, 0x7u);
              } else if (bin.op == BinaryKind::Dp4) {
                requireOpMask(bin.lhs, 0xfu);
                requireOpMask(bin.rhs, 0xfu);
              } else if (isNarrowableInst(idx)) {
                requireOpMask(bin.lhs, eff);
                requireOpMask(bin.rhs, eff);
              } else {
                requireOpMask(bin.lhs, fullMaskForInst(bin.lhs.id));
                requireOpMask(bin.rhs, fullMaskForInst(bin.rhs.id));
              }
            },
            [&](const TernaryOp& t) {
              if (t.op == TernaryKind::Dp2Add) {
                requireOpMask(t.a, 0x3u);
                requireOpMask(t.b, 0x3u);
                requireOpMask(t.c, 0x1u);
              } else if (isNarrowableInst(idx)) {
                const u8 condMask =
                    (t.op == TernaryKind::Select && mod.instructions[t.a.id].type.lanes == 1u)
                        ? 0x1u
                        : eff;
                requireOpMask(t.a, condMask);
                requireOpMask(t.b, eff);
                requireOpMask(t.c, eff);
              } else {
                requireOpMask(t.a, fullMaskForInst(t.a.id));
                requireOpMask(t.b, fullMaskForInst(t.b.id));
                requireOpMask(t.c, fullMaskForInst(t.c.id));
              }
            },
            [&](const SampleTex& st) {
              if (st.sampler.id < mod.samplers.size()) {
                const auto& sd = mod.samplers[st.sampler.id];
                if (!fusedTileSlotForSampler(sd.index).has_value()) {
                  const auto tt = sd.textureType;
                  const u32 texTypeCode =
                      (tt == core::TextureType::TwoD || tt == core::TextureType::Array2D)
                          ? 0u
                          : (tt == core::TextureType::Cube ? 1u : 2u);
                  const bool isPs = (mod.stage == D3DShaderStage::Pixel);
                  const bool shadowCmp = isShadowCompareSampler(sd);
                  const u8 needMask = ir::generated::sampleTexDemandedDerivMaskEx(
                      isPs, mod.major, mod.abiContract.has_value(), texTypeCode);
                  u8 coordWant = ir::generated::sampleTexDemandedCoordMaskFull(
                      isPs, mod.major, mod.abiContract.has_value(), texTypeCode, shadowCmp,
                      shadowCmp, static_cast<u32>(st.kind), st.projected, st.biasOrLod.has_value());
                  if ((st.projected || st.kind == SampleKind::Project) && shadowCmp) {
                    coordWant = static_cast<u8>(coordWant | 0x8u);
                  }
                  requireOpMask(st.coord, coordWant);
                  if (st.biasOrLod.has_value()) {
                    requireOpMask(*st.biasOrLod, 0x1u);
                  }
                  if (st.kind == SampleKind::Grad) {
                    if (st.ddx.has_value()) requireOpMask(*st.ddx, needMask);
                    if (st.ddy.has_value()) requireOpMask(*st.ddy, needMask);
                  }
                }
              }
            },
            [&](const Phi& p) {
              if (isNarrowableInst(idx)) {
                u8 unified = eff;
                for (const auto& [_, val] : p.incoming) {
                  if (val.valid() && val.id < n && !mod.instructions[val.id].dead) {
                    unified = static_cast<u8>(unified | effectiveLaneMask[val.id]);
                  }
                }
                unified = normalizeMask(idx, unified);
                if (unified != eff) {
                  effectiveLaneMask[idx] = unified;
                  enqueue(idx);
                  for (u32 phiId : phiConsumers[idx]) {
                    enqueue(phiId);
                  }
                }
                for (const auto& [_, val] : p.incoming) {
                  requireOpMask(val, unified);
                }
              } else {
                for (const auto& [_, val] : p.incoming) {
                  requireOpMask(val, fullMaskForInst(val.id));
                }
              }
            },
            [&](const StoreOutput& so) { requireOpMask(so.value, fullMaskForInst(so.value.id)); },
            [&](const StoreScratch& ss) {
              requireOpMask(ss.index, fullMaskForInst(ss.index.id));
              requireOpMask(ss.value, fullMaskForInst(ss.value.id));
            },
            [&](const LoadScratch& ls) { requireOpMask(ls.index, fullMaskForInst(ls.index.id)); },
            [&](const LoadConstFloat& lcf) {
              if (lcf.relAddr.has_value()) requireOpMask(*lcf.relAddr, 0x1u);
            },
            [&](const Discard& d) {
              if (d.condition.has_value()) requireOpMask(*d.condition, 0x1u);
            },
            [](const auto&) {},
        },
        inst.payload);
  }

  for (u32 i = 0u; i < n; ++i) {
    const auto& inst = mod.instructions[i];
    if (inst.dead || inst.type != ValueType::f32Ty(4u)) continue;
    if (laneCountForMask(effectiveLaneMask[i]) < 4u) {
      ++output.narrowedInstructionCount;
      if (isScalarConstBankLoad(i)) {
        ++output.scalarConstLoadCount;
      }
    }
  }
}

u32 AirEmitState::registerNarrowShuffle(u8 srcMask, u8 wantMask) {
  const u8 srcLanes = laneCountForMask(srcMask);
  const u8 wantLanes = laneCountForMask(wantMask);
  if (srcMask == wantMask || srcLanes <= 1u || wantLanes <= 1u) {
    return kInvalidId;
  }
  std::array<u8, 4> idx{};
  std::vector<i32> vec;
  vec.reserve(wantLanes);
  u8 outPos = 0u;
  for (u8 c = 0u; c < 4u; ++c) {
    if ((wantMask & (1u << c)) != 0u) {
      const u8 ci = compactLaneIndex(srcMask, c);
      idx[outPos++] = ci;
      vec.push_back(static_cast<i32>(ci));
    }
  }
  if (wantLanes == srcLanes) {
    bool isIdentity = true;
    for (u8 c = 0u; c < wantLanes; ++c) {
      if (idx[c] != c) {
        isIdentity = false;
        break;
      }
    }
    if (isIdentity) return kInvalidId;
  }
  const u32 key = narrowShuffleKey(wantLanes, idx[0], idx[1], idx[2], idx[3]);
  auto [it, inserted] = narrowShuffleCache.emplace(key, kInvalidId);
  if (inserted) {
    it->second = b.getOrAddConstIntVec(vec);
  }
  return it->second;
}

u32 AirEmitState::zeroF32ForLanes(u8 lanes) const noexcept {
  switch (lanes) {
    case 1u:
      return cZeroF32;
    case 2u:
      return cZeroF32x2;
    case 3u:
      return cZeroF32x3;
    default:
      return cZeroF32x4;
  }
}

u32 AirEmitState::oneF32ForLanes(u8 lanes) const noexcept {
  switch (lanes) {
    case 1u:
      return cOneF32;
    case 2u:
      return cOneF32x2;
    case 3u:
      return cOneF32x3;
    default:
      return cOneF32x4;
  }
}

u32 AirEmitState::halfF32ForLanes(u8 lanes) const noexcept {
  switch (lanes) {
    case 1u:
      return cZeroHalfF32;
    case 2u:
      return cHalfF32x2;
    case 3u:
      return cHalfF32x3;
    default:
      return cHalfF32x4;
  }
}

u32 AirEmitState::negZeroF32ForLanes(u8 lanes) const noexcept {
  switch (lanes) {
    case 1u:
      return cNegZeroF32;
    case 2u:
      return cNegZeroF32x2;
    case 3u:
      return cNegZeroF32x3;
    default:
      return cNegZeroF32x4;
  }
}

u32 AirEmitState::log2eF32ForLanes(u8 lanes) const noexcept {
  switch (lanes) {
    case 1u:
      return cLog2EF32;
    case 2u:
      return cLog2EF32x2;
    case 3u:
      return cLog2EF32x3;
    default:
      return cLog2EF32x4;
  }
}

u32 AirEmitState::fltMaxF32ForLanes(u8 lanes) const noexcept {
  switch (lanes) {
    case 1u:
      return cFltMaxF32;
    case 2u:
      return cFltMaxF32x2;
    case 3u:
      return cFltMaxF32x3;
    default:
      return cFltMaxF32x4;
  }
}

u32 AirEmitState::negFltMaxF32ForLanes(u8 lanes) const noexcept {
  switch (lanes) {
    case 1u:
      return cNegFltMaxF32;
    case 2u:
      return cNegFltMaxF32x2;
    case 3u:
      return cNegFltMaxF32x3;
    default:
      return cNegFltMaxF32x4;
  }
}

u32 AirEmitState::undefF32ForLanes(u8 lanes) const noexcept {
  switch (lanes) {
    case 2u:
      return cUndefF32x2;
    case 3u:
      return cUndefF32x3;
    default:
      return cUndefF32x4;
  }
}

u32 AirEmitState::zeroFloatForLanes(u8 lanes, bool isF16) const noexcept {
  if (!isF16) return zeroF32ForLanes(lanes);
  switch (lanes) {
    case 1u:
      return cZeroF16;
    case 2u:
      return cZeroF16x2;
    case 3u:
      return cZeroF16x3;
    default:
      return cZeroF16x4;
  }
}

u32 AirEmitState::oneFloatForLanes(u8 lanes, bool isF16) const noexcept {
  if (!isF16) return oneF32ForLanes(lanes);
  switch (lanes) {
    case 1u:
      return cOneF16;
    case 2u:
      return cOneF16x2;
    case 3u:
      return cOneF16x3;
    default:
      return cOneF16x4;
  }
}

u32 AirEmitState::halfFloatForLanes(u8 lanes, bool isF16) const noexcept {
  if (!isF16) return halfF32ForLanes(lanes);
  switch (lanes) {
    case 1u:
      return cHalfF16;
    case 2u:
      return cHalfF16x2;
    case 3u:
      return cHalfF16x3;
    default:
      return cHalfF16x4;
  }
}

u32 AirEmitState::negZeroFloatForLanes(u8 lanes, bool isF16) const noexcept {
  if (!isF16) return negZeroF32ForLanes(lanes);
  switch (lanes) {
    case 1u:
      return cNegZeroF16;
    case 2u:
      return cNegZeroF16x2;
    case 3u:
      return cNegZeroF16x3;
    default:
      return cNegZeroF16x4;
  }
}

u32 AirEmitState::undefFloatForLanes(u8 lanes, bool isF16) const noexcept {
  if (!isF16) return undefF32ForLanes(lanes);
  switch (lanes) {
    case 2u:
      return cUndefF16x2;
    case 3u:
      return cUndefF16x3;
    default:
      return cUndefF16x4;
  }
}

u32 AirEmitState::getValForMask(u32 bbIdx, u32 id, u8 wantMask, bool preserveFloat16) {
  const auto& srcTy = mod.instructions[id].type;
  const u32 val = srcTy.isFloat()
                      ? (preserveFloat16 ? getValAsF16(bbIdx, id) : getValAsF32(bbIdx, id))
                      : irValToLlvmVal[id];
  const u8 srcMask = emittedMaskForInst(id);
  const u8 srcLanes = emittedLanesForInst(id);
  const u8 wantLanes = laneCountForMask(wantMask);
  if (srcMask == wantMask || wantLanes == 0u) {
    return val;
  }
  if (srcLanes == 1u) {
    if (wantLanes == 1u) return val;
    const ScalarType sc = srcTy.scalar;
    if (sc == ScalarType::Bool) {
      return emitSplatBool(bbIdx, val, wantLanes);
    }
    if (sc == ScalarType::Int32 || sc == ScalarType::UInt32) {
      return emitSplatInt(bbIdx, val, wantLanes);
    }
    return emitSplatFloat(bbIdx, val, wantLanes, preserveFloat16);
  }
  if (wantLanes == 1u) {
    const u8 origLane = static_cast<u8>(std::countr_zero(wantMask));
    const u8 cIdx = compactLaneIndex(srcMask, origLane);
    return emitInstr(bbIdx, kFuncInstExtractElt, true, {val, b.constValueId(laneConstI32(cIdx))},
                     {true, true});
  }
  std::array<u8, 4> idx{};
  u8 outPos = 0u;
  for (u8 c = 0u; c < 4u; ++c) {
    if ((wantMask & (1u << c)) != 0u) {
      idx[outPos++] = compactLaneIndex(srcMask, c);
    }
  }
  if (wantLanes == srcLanes) {
    bool isIdentity = true;
    for (u8 c = 0u; c < wantLanes; ++c) {
      if (idx[c] != c) {
        isIdentity = false;
        break;
      }
    }
    if (isIdentity) return val;
  }
  const u32 key = narrowShuffleKey(wantLanes, idx[0], idx[1], idx[2], idx[3]);
  const u32 maskConst = narrowShuffleCache.at(key);
  return emitInstr(bbIdx, kFuncInstShuffleVec, true, {val, val, b.constValueId(maskConst)},
                   {true, true, true});
}

u32 AirEmitState::laneConstI32(u32 idx) {
  return b.getOrAddConstInt(b.i32Ty, static_cast<i64>(idx));
}

u32 AirEmitState::emitInstr(u32 bbIdx, u32 code, bool producesVal, std::vector<u64> rawOps,
                            std::vector<bool> relFlags) {
  LlvmInstrRecord rec;
  rec.code = code;
  rec.producesValue = producesVal;
  rec.rawOps = std::move(rawOps);
  rec.isRelValOp = std::move(relFlags);
  u32 valId = kInvalidId;
  if (producesVal) {
    valId = nextInstValId++;
    rec.resultValueId = valId;
  }
  fnBlocks[bbIdx].push_back(std::move(rec));
  return valId;
}

u32 AirEmitState::emitCall(u32 bbIdx, u32 fnIdx, bool producesVal,
                           std::initializer_list<u32> argAbsVals) {
  if (fnIdx == kInvalidId || fnIdx == 0u || fnIdx >= b.functions.size()) {
    if (bodyEmitError.empty()) {
      bodyEmitError = "invalid AIR intrinsic function index during emitCall";
    }
    return producesVal ? b.constValueId(cZeroF32) : kInvalidId;
  }
  std::vector<u64> ops;
  std::vector<bool> rel;
  ops.push_back(0u);
  rel.push_back(false);
  ops.push_back(1u << 15);
  rel.push_back(false);
  ops.push_back(b.functions[fnIdx].fnTypeId);
  rel.push_back(false);
  ops.push_back(b.functionValueId(fnIdx));
  rel.push_back(true);
  for (u32 a : argAbsVals) {
    ops.push_back(a);
    rel.push_back(true);
  }
  return emitInstr(bbIdx, kFuncInstCall, producesVal, std::move(ops), std::move(rel));
}

u32 AirEmitState::emitBinop(u32 bbIdx, u32 binopCode, u32 lhsAbs, u32 rhsAbs, bool fpFastMath) {
  if (fpFastMath && opts.fastMath) {
    return emitInstr(bbIdx, kFuncInstBinop, true, {lhsAbs, rhsAbs, binopCode, 0x1fu},
                     {true, true, false, false});
  }
  return emitInstr(bbIdx, kFuncInstBinop, true, {lhsAbs, rhsAbs, binopCode}, {true, true, false});
}

u32 AirEmitState::emitFneg(u32 bbIdx, u32 srcAbs, u8 lanes, bool isF16) {
  const u32 zeroAbs = b.constValueId(negZeroFloatForLanes(lanes, isF16));
  return emitBinop(bbIdx, kBinopSub, zeroAbs, srcAbs, true);
}

u32 AirEmitState::emitSelect(u32 bbIdx, u32 condAbs, u32 trueAbs, u32 falseAbs) {
  return emitInstr(bbIdx, kFuncInstVSelect, true, {trueAbs, falseAbs, condAbs}, {true, true, true});
}

u32 AirEmitState::emitFcmp(u32 bbIdx, u32 pred, u32 lhsAbs, u32 rhsAbs) {
  return emitInstr(bbIdx, kFuncInstCmp2, true, {lhsAbs, rhsAbs, pred}, {true, true, false});
}

u32 AirEmitState::emitIcmp(u32 bbIdx, u32 pred, u32 lhsAbs, u32 rhsAbs) {
  return emitInstr(bbIdx, kFuncInstCmp2, true, {lhsAbs, rhsAbs, pred}, {true, true, false});
}

u32 AirEmitState::emitSplatFloat(u32 bbIdx, u32 scalarAbs, u8 lanes, bool isF16) {
  if (lanes == 1u) return scalarAbs;
  u32 vec = b.constValueId(undefFloatForLanes(lanes, isF16));
  for (u8 c = 0; c < lanes; ++c) {
    vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                    {vec, scalarAbs, b.constValueId(laneConstI32(c))}, {true, true, true});
  }
  return vec;
}

u32 AirEmitState::emitSplatBool(u32 bbIdx, u32 scalarAbs, u8 lanes) {
  if (lanes == 1u) return scalarAbs;
  u32 vec = b.constValueId(cUndefI1Vec[std::clamp<u8>(lanes, 2u, 4u) - 2u]);
  for (u8 c = 0; c < lanes; ++c) {
    vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                    {vec, scalarAbs, b.constValueId(laneConstI32(c))}, {true, true, true});
  }
  return vec;
}

u32 AirEmitState::emitSplatInt(u32 bbIdx, u32 scalarAbs, u8 lanes) {
  if (lanes == 1u) return scalarAbs;
  u32 vec = b.constValueId(cUndefI32Vec[std::clamp<u8>(lanes, 2u, 4u) - 2u]);
  for (u8 c = 0; c < lanes; ++c) {
    vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                    {vec, scalarAbs, b.constValueId(laneConstI32(c))}, {true, true, true});
  }
  return vec;
}

u32 AirEmitState::getValAsF32(u32 bbIdx, u32 id) {
  const u32 v = irValToLlvmVal[id];
  if (mod.instructions[id].type.scalar != ScalarType::Float16) return v;
  const u32 dstTy = b.getVectorTy(b.f32Ty, emittedLanesForInst(id));
  return emitInstr(bbIdx, kFuncInstCast, true, {v, dstTy, kCastFpExt}, {true, false, false});
}

u32 AirEmitState::getValAsF16(u32 bbIdx, u32 id) {
  const u32 v = irValToLlvmVal[id];
  if (!mod.instructions[id].type.isFloat() ||
      mod.instructions[id].type.scalar == ScalarType::Float16) {
    return v;
  }
  const u32 dstTy = b.getVectorTy(b.f16Ty, emittedLanesForInst(id));
  return emitInstr(bbIdx, kFuncInstCast, true, {v, dstTy, kCastFpTrunc}, {true, false, false});
}

u32 AirEmitState::clampIntRange(u32 bbIdx, u32 valAbs, u32 minAbs, u32 maxAbs) {
  const u32 ltMin =
      emitInstr(bbIdx, kFuncInstCmp2, true, {valAbs, minAbs, kIcmpSlt}, {true, true, false});
  const u32 lowClamped = emitSelect(bbIdx, ltMin, minAbs, valAbs);
  const u32 gtMax =
      emitInstr(bbIdx, kFuncInstCmp2, true, {lowClamped, maxAbs, kIcmpSgt}, {true, true, false});
  return emitSelect(bbIdx, gtMax, maxAbs, lowClamped);
}

void AirEmitState::emitBody() {
  scratchAllocaVals.assign(mod.scratches.size(), kInvalidId);
  if (!mod.scratches.empty()) {
    for (size_t s = 0; s < mod.scratches.size(); ++s) {
      const u32 allocaVal = emitInstr(0u, kFuncInstAlloca, true,
                                      {scratchArrayTys[s], b.i32Ty, b.constValueId(cOneI32), 69u},
                                      {false, false, false, false});
      scratchAllocaVals[s] = allocaVal;
      for (u32 j = 0; j < mod.scratches[s].count; ++j) {
        const u32 gep = emitInstr(0u, kFuncInstGep, true,
                                  {1u, scratchArrayTys[s], allocaVal, b.constValueId(cZeroI32),
                                   b.constValueId(laneConstI32(j))},
                                  {false, false, true, true, true});
        (void)emitInstr(0u, kFuncInstStore, false, {gep, b.constValueId(cZeroF32x4), 5u, 0u},
                        {true, true, false, false});
      }
    }
  }

  rawStreamBaseVals.fill(kInvalidId);
  if (isRawBufferPull && !fnBlocks.empty()) {
    const auto& abi = *mod.abiContract;
    const u32 dvPtr = paramBaseValId + drawVolatilePtrParamIndex;
    const u32 dv0Gep =
        emitInstr(0u, kFuncInstGep, true, {1u, f32x4Ty, dvPtr, b.constValueId(cZeroI32)},
                  {false, false, true, true});
    const u32 dv0 =
        emitInstr(0u, kFuncInstLoad, true, {dv0Gep, f32x4Ty, 5u, 0u}, {true, false, false, false});
    auto extractDvI32 = [&](u32 vec, u32 lane) -> u32 {
      const u32 f = emitInstr(0u, kFuncInstExtractElt, true,
                              {vec, b.constValueId(laneConstI32(lane))}, {true, true});
      return emitInstr(0u, kFuncInstCast, true, {f, b.i32Ty, kCastBitcast}, {true, false, false});
    };
    const u32 vBaseIdx = extractDvI32(dv0, 0u);
    const u32 vStreamOff = extractDvI32(dv0, 1u);
    const u32 vStreamStride = extractDvI32(dv0, 2u);
    const u32 hasDynStride = emitIcmp(0u, kIcmpNe, vStreamStride, b.constValueId(cZeroI32));
    const u32 stride0 =
        emitSelect(0u, hasDynStride, vStreamStride, b.constValueId(cDefaultStrideI32));
    const u32 vidVal = paramBaseValId + vertexIdParamIndex;
    const u32 vIdxSum = emitBinop(0u, kBinopAdd, vidVal, vBaseIdx);
    const u32 vIdxNeg = emitIcmp(0u, kIcmpSlt, vIdxSum, b.constValueId(cZeroI32));
    const u32 vertexIndex = emitSelect(0u, vIdxNeg, b.constValueId(cZeroI32), vIdxSum);
    const u32 vMulStride0 = emitBinop(0u, kBinopMul, vertexIndex, stride0);
    rawStreamBaseVals[0] = emitBinop(0u, kBinopAdd, vStreamOff, vMulStride0);

    std::array<u32, 4> divVecs{};
    divVecs.fill(kInvalidId);
    for (u32 s = 1u; s < 16u; ++s) {
      if ((abi.vertexStreamMask & (1u << s)) == 0u) continue;
      const u32 vecSlot = s >> 2u;
      if (divVecs[vecSlot] == kInvalidId) {
        const u32 gep = emitInstr(0u, kFuncInstGep, true,
                                  {1u, f32x4Ty, dvPtr, b.constValueId(laneConstI32(1u + vecSlot))},
                                  {false, false, true, true});
        divVecs[vecSlot] =
            emitInstr(0u, kFuncInstLoad, true, {gep, f32x4Ty, 5u, 0u}, {true, false, false, false});
      }
      const u32 divS = extractDvI32(divVecs[vecSlot], s & 3u);
      const u32 hasDiv = emitIcmp(0u, kIcmpNe, divS, b.constValueId(cZeroI32));
      const u32 safeDiv = emitSelect(0u, hasDiv, divS, b.constValueId(cOneI32));
      const u32 iidVal = paramBaseValId + instanceIdParamIndex;
      const u32 instElem = emitBinop(0u, kBinopUDiv, iidVal, safeDiv);
      const u32 elemS = emitSelect(0u, hasDiv, instElem, vertexIndex);
      rawStreamBaseVals[s] = emitBinop(0u, kBinopMul, elemS, b.constValueId(cStreamStrideI32[s]));
    }
  }

  fetch4OfsVal.assign(mod.samplers.size(), kInvalidId);
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* st = std::get_if<SampleTex>(&inst.payload)) {
      if (st->kind == SampleKind::Fetch4 && st->sampler.id < mod.samplers.size() &&
          texParamIndices[st->sampler.id] != kInvalidId &&
          fetch4OfsVal[st->sampler.id] == kInvalidId) {
        const auto& sd = mod.samplers[st->sampler.id];
        if (sd.textureType == core::TextureType::TwoD) {
          const bool isDepth = isDepthSampler(sd);
          const u32 texArg = paramBaseValId + texParamIndices[st->sampler.id];
          const std::string suffix = isDepth ? "depth_2d" : "texture_2d";
          const u32 wInt = emitCall(0u, requireIntrinsicFn("air.get_width_" + suffix), true,
                                    {texArg, b.constValueId(cZeroI32)});
          const u32 hInt = emitCall(0u, requireIntrinsicFn("air.get_height_" + suffix), true,
                                    {texArg, b.constValueId(cZeroI32)});
          const u32 wFlt = emitInstr(0u, kFuncInstCast, true, {wInt, b.f32Ty, kCastUiToFp},
                                     {true, false, false});
          const u32 hFlt = emitInstr(0u, kFuncInstCast, true, {hInt, b.f32Ty, kCastUiToFp},
                                     {true, false, false});
          u32 szVec = b.constValueId(cUndefF32x2);
          szVec = emitInstr(0u, kFuncInstInsertElt, true, {szVec, wFlt, b.constValueId(cZeroI32)},
                            {true, true, true});
          szVec = emitInstr(0u, kFuncInstInsertElt, true, {szVec, hFlt, b.constValueId(cOneI32)},
                            {true, true, true});
          fetch4OfsVal[st->sampler.id] =
              emitBinop(0u, kBinopFDiv, b.constValueId(cFetch4OfsF32x2), szVec, true);
        }
      }
    }
  }

  std::vector<u32> instEmitBb(mod.instructions.size(), kInvalidId);
  for (u32 bbIdx = 0; bbIdx < static_cast<u32>(rpoOrder.size()); ++bbIdx) {
    for (u32 instIdx : mod.blocks[rpoOrder[bbIdx]].instIndices) {
      if (instIdx < instEmitBb.size()) {
        instEmitBb[instIdx] = bbIdx;
      }
    }
  }
  auto isAlreadyRoundedInBlock = [&](auto& self, u32 id, u32 curBb, u32 depth) -> bool {
    if (depth >= 8u || id >= mod.instructions.size()) return false;
    const auto& ri = mod.instructions[id];
    if (ri.dead || ri.type.scalar != ScalarType::Float32 || instEmitBb[id] != curBb) {
      return false;
    }
    if (const auto* ru = std::get_if<UnaryOp>(&ri.payload)) {
      return ru->op == UnaryKind::Round || ru->op == UnaryKind::Floor;
    }
    if (const auto* ex = std::get_if<ExtractLane>(&ri.payload)) {
      return ex->src.valid() && self(self, ex->src.id, curBb, depth + 1u);
    }
    if (const auto* swz = std::get_if<Swizzle>(&ri.payload)) {
      return swz->src.valid() && self(self, swz->src.id, curBb, depth + 1u);
    }
    return false;
  };

  for (u32 bbIdx = 0; bbIdx < static_cast<u32>(rpoOrder.size()); ++bbIdx) {
    const auto& bb = mod.blocks[rpoOrder[bbIdx]];
    u32 outAggVal = b.constValueId(cUndefOutStruct);
    std::unordered_map<u64, u32> blockVolatileVecCache;
    u32 blockBoolMaskVal = kInvalidId;
    auto loadVolatileVecCached = [&](u32 ptrParam, u32 idxAbs) -> u32 {
      const u64 key = (static_cast<u64>(ptrParam) << 32u) | static_cast<u64>(idxAbs);
      if (const auto it = blockVolatileVecCache.find(key); it != blockVolatileVecCache.end()) {
        return it->second;
      }
      const u32 gepVal = emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                                   {false, false, true, true});
      const u32 loaded = emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                                   {true, false, false, false});
      blockVolatileVecCache.emplace(key, loaded);
      return loaded;
    };

    for (u32 instIdx : bb.instIndices) {
      const auto& inst = mod.instructions[instIdx];
      if (inst.dead) continue;
      const u32 irTy = emittedLlvmTypeForInst(instIdx);
      const u8 eff = emittedMaskForInst(instIdx);
      const u8 effLanes = emittedLanesForInst(instIdx);
      const std::string suffix = floatSuffixForInst(instIdx);

      std::visit(
          Overloaded{
              [&](const ConstFloat&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstFloat4&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstInt&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstUInt&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstBool&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const LoadInput& x) {
                if (isRawBufferPull) {
                  if (mod.inputs[x.input.id].registerIndex == 0u &&
                      vertexIdParamIndex != kInvalidId) {
                    const u32 vidVal = paramBaseValId + vertexIdParamIndex;
                    const u32 q = emitBinop(bbIdx, kBinopUDiv, vidVal, b.constValueId(cThreeI32));
                    const u32 q3 = emitBinop(bbIdx, kBinopMul, q, b.constValueId(cThreeI32));
                    const u32 rem = emitBinop(bbIdx, kBinopSub, vidVal, q3);
                    const u32 is0 = emitIcmp(bbIdx, kIcmpEq, rem, b.constValueId(cZeroI32));
                    const u32 is1 = emitIcmp(bbIdx, kIcmpEq, rem, b.constValueId(cOneI32));
                    const u32 v12 = emitSelect(bbIdx, is1, b.constValueId(cFsTri1F32x4),
                                               b.constValueId(cFsTri2F32x4));
                    irValToLlvmVal[instIdx] =
                        emitSelect(bbIdx, is0, b.constValueId(cFsTri0F32x4), v12);
                  } else {
                    irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                  }
                  return;
                }
                if (!isVs) {
                  const auto& res = inputResolutions[x.input.id];
                  if (res.kind == PsInputBindingKind::ConstZero) {
                    irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                    return;
                  }
                  if (res.kind == PsInputBindingKind::ConstOne) {
                    irValToLlvmVal[instIdx] = b.constValueId(cOneF32x4);
                    return;
                  }
                  if (res.kind == PsInputBindingKind::ConstTexDefault) {
                    irValToLlvmVal[instIdx] = b.constValueId(cPosInitF32x4);
                    return;
                  }
                  if (inputParamIndices[x.input.id] == kInvalidId) {
                    irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                    return;
                  }
                  const u32 pVal = paramBaseValId + inputParamIndices[x.input.id];
                  if (res.kind == PsInputBindingKind::VPos) {
                    // VPos in D3D9 is integer center: float4(pos.xy - 0.5, pos.zw).
                    const u32 halfC = b.constValueId(cVPosOffsetF32x4);
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopSub, pVal, halfC);
                  } else if (res.kind == PsInputBindingKind::VFace) {
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, pVal, b.constValueId(cOneF32x4),
                                                         b.constValueId(cNegOneF32x4));
                  } else if (res.kind == PsInputBindingKind::LocnScalarF32 &&
                             mod.inputs[x.input.id].type.lanes == 4u) {
                    irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, pVal, 4u);
                  } else {
                    irValToLlvmVal[instIdx] = pVal;
                  }
                  return;
                }
                if (inputParamIndices[x.input.id] == kInvalidId) {
                  irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                  return;
                }
                const u32 pVal = paramBaseValId + inputParamIndices[x.input.id];
                const auto d3dType = stageInD3dTypeForInput(mod.inputs[x.input.id]);
                if (d3dType && *d3dType == 5u) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x4Ty, kCastUiToFp},
                                {true, false, false});
                } else if (d3dType && *d3dType == 7u) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x4Ty, kCastSiToFp},
                                {true, false, false});
                } else if (d3dType && *d3dType == 13u) {
                  // UDEC3: unpack 10/10/10 unsigned integer components with w = 1.0.
                  const u32 xInt = emitBinop(bbIdx, kBinopAnd, pVal, b.constValueId(cMask10I32));
                  const u32 ySh = emitBinop(bbIdx, kBinopLshr, pVal, b.constValueId(cTenI32));
                  const u32 yInt = emitBinop(bbIdx, kBinopAnd, ySh, b.constValueId(cMask10I32));
                  const u32 zSh = emitBinop(bbIdx, kBinopLshr, pVal, b.constValueId(cTwentyI32));
                  const u32 zInt = emitBinop(bbIdx, kBinopAnd, zSh, b.constValueId(cMask10I32));
                  const u32 xf = emitInstr(bbIdx, kFuncInstCast, true, {xInt, b.f32Ty, kCastUiToFp},
                                           {true, false, false});
                  const u32 yf = emitInstr(bbIdx, kFuncInstCast, true, {yInt, b.f32Ty, kCastUiToFp},
                                           {true, false, false});
                  const u32 zf = emitInstr(bbIdx, kFuncInstCast, true, {zInt, b.f32Ty, kCastUiToFp},
                                           {true, false, false});
                  u32 vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                      {b.constValueId(cPosInitF32x4), xf, b.constValueId(cZeroI32)},
                                      {true, true, true});
                  vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                  {vec, yf, b.constValueId(cOneI32)}, {true, true, true});
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstInsertElt, true, {vec, zf, b.constValueId(cTwoI32)},
                                {true, true, true});
                } else if (d3dType && *d3dType == 16u) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x4Ty, kCastFpExt},
                                {true, false, false});
                } else if (d3dType && (*d3dType == 6u || *d3dType == 15u)) {
                  const u32 castOp = (*d3dType == 6u) ? kCastSiToFp : kCastFpExt;
                  const u32 f2 = emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x2Ty, castOp},
                                           {true, false, false});
                  const u32 e0 = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                           {f2, b.constValueId(cZeroI32)}, {true, true});
                  const u32 e1 = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                           {f2, b.constValueId(cOneI32)}, {true, true});
                  u32 vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                      {b.constValueId(cPosInitF32x4), e0, b.constValueId(cZeroI32)},
                                      {true, true, true});
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstInsertElt, true, {vec, e1, b.constValueId(cOneI32)},
                                {true, true, true});
                } else if (d3dType && *d3dType == 14u) {
                  // DEC3N: override .w = 1.0f.
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstInsertElt, true,
                                {pVal, b.constValueId(cOneF32), b.constValueId(cThreeI32)},
                                {true, true, true});
                } else {
                  irValToLlvmVal[instIdx] = pVal;
                }
              },
              [&](const LoadVertexStream& lvs) {
                const u32 streamPtr = paramBaseValId + rawStreamParamIndices[lvs.stream];
                const u32 elemBase = emitBinop(bbIdx, kBinopAdd, rawStreamBaseVals[lvs.stream],
                                               b.constValueId(loadConstIdxConstIdx[instIdx]));
                auto loadTypedAt = [&](u32 byteDeltaConstIdx, u32 elemTy, u32 elemPtrTy) -> u32 {
                  const u32 off = (byteDeltaConstIdx == cZeroI32)
                                      ? elemBase
                                      : emitBinop(bbIdx, kBinopAdd, elemBase,
                                                  b.constValueId(byteDeltaConstIdx));
                  const u32 bytePtr =
                      emitInstr(bbIdx, kFuncInstGep, true, {1u, b.i8Ty, streamPtr, off},
                                {false, false, true, true});
                  const u32 typedPtr =
                      (elemPtrTy == i8DevPtrTy)
                          ? bytePtr
                          : emitInstr(bbIdx, kFuncInstCast, true,
                                      {bytePtr, elemPtrTy, kCastBitcast}, {true, false, false});
                  return emitInstr(bbIdx, kFuncInstLoad, true,
                                   {typedPtr, elemTy, 1u /* align 1 */, 0u},
                                   {true, false, false, false});
                };
                auto loadF32At = [&](u32 deltaConst) -> u32 {
                  return loadTypedAt(deltaConst, b.f32Ty, f32DevPtrTy);
                };
                auto loadU8FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.i8Ty, i8DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastUiToFp},
                                   {true, false, false});
                };
                auto loadI16FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.i16Ty, i16DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastSiToFp},
                                   {true, false, false});
                };
                auto loadU16FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.i16Ty, i16DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastUiToFp},
                                   {true, false, false});
                };
                auto loadF16FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.f16Ty, f16DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastFpExt},
                                   {true, false, false});
                };
                auto clampSnorm = [&](u32 val) -> u32 {
                  const u32 hi = emitCall(bbIdx, requireIntrinsicFn("air.fast_fmin.f32"), true,
                                          {val, b.constValueId(cOneF32)});
                  return emitCall(bbIdx, requireIntrinsicFn("air.fast_fmax.f32"), true,
                                  {hi, b.constValueId(cNegOneF32)});
                };
                auto pack4 = [&](u32 x, u32 y, u32 z, u32 w) -> u32 {
                  u32 v = b.constValueId(cUndefF32x4);
                  v = emitInstr(bbIdx, kFuncInstInsertElt, true, {v, x, b.constValueId(cZeroI32)},
                                {true, true, true});
                  v = emitInstr(bbIdx, kFuncInstInsertElt, true, {v, y, b.constValueId(cOneI32)},
                                {true, true, true});
                  v = emitInstr(bbIdx, kFuncInstInsertElt, true, {v, z, b.constValueId(cTwoI32)},
                                {true, true, true});
                  return emitInstr(bbIdx, kFuncInstInsertElt, true,
                                   {v, w, b.constValueId(cThreeI32)}, {true, true, true});
                };
                const u32 z0 = b.constValueId(cZeroF32);
                const u32 o1 = b.constValueId(cOneF32);
                switch (lvs.d3dType) {
                  case 0u:  // FLOAT1
                    irValToLlvmVal[instIdx] = pack4(loadF32At(cZeroI32), z0, z0, o1);
                    break;
                  case 1u:  // FLOAT2
                    irValToLlvmVal[instIdx] =
                        pack4(loadF32At(cZeroI32), loadF32At(cFourI32), z0, o1);
                    break;
                  case 2u:  // FLOAT3
                    irValToLlvmVal[instIdx] =
                        pack4(loadF32At(cZeroI32), loadF32At(cFourI32), loadF32At(cEightI32), o1);
                    break;
                  case 3u:  // FLOAT4
                    irValToLlvmVal[instIdx] = pack4(loadF32At(cZeroI32), loadF32At(cFourI32),
                                                    loadF32At(cEightI32), loadF32At(cTwelveI32));
                    break;
                  case 4u: {  // D3DCOLOR (BGRA unorm)
                    const u32 r = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cTwoI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 g = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cOneI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 bl = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cZeroI32),
                                             b.constValueId(cInv255F32), true);
                    const u32 a = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cThreeI32),
                                            b.constValueId(cInv255F32), true);
                    irValToLlvmVal[instIdx] = pack4(r, g, bl, a);
                    break;
                  }
                  case 5u:  // UBYTE4
                    irValToLlvmVal[instIdx] =
                        pack4(loadU8FloatAt(cZeroI32), loadU8FloatAt(cOneI32),
                              loadU8FloatAt(cTwoI32), loadU8FloatAt(cThreeI32));
                    break;
                  case 6u:  // SHORT2
                    irValToLlvmVal[instIdx] =
                        pack4(loadI16FloatAt(cZeroI32), loadI16FloatAt(cTwoI32), z0, o1);
                    break;
                  case 7u:  // SHORT4
                    irValToLlvmVal[instIdx] =
                        pack4(loadI16FloatAt(cZeroI32), loadI16FloatAt(cTwoI32),
                              loadI16FloatAt(cFourI32), loadI16FloatAt(cSixI32));
                    break;
                  case 8u: {  // UBYTE4N
                    const u32 x = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cZeroI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 y = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cOneI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 z = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cTwoI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 w = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cThreeI32),
                                            b.constValueId(cInv255F32), true);
                    irValToLlvmVal[instIdx] = pack4(x, y, z, w);
                    break;
                  }
                  case 9u: {  // SHORT2N
                    const u32 x = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cZeroI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 y = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cTwoI32),
                                                       b.constValueId(cInv32767F32), true));
                    irValToLlvmVal[instIdx] = pack4(x, y, z0, o1);
                    break;
                  }
                  case 10u: {  // SHORT4N
                    const u32 x = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cZeroI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 y = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cTwoI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 z = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cFourI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 w = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cSixI32),
                                                       b.constValueId(cInv32767F32), true));
                    irValToLlvmVal[instIdx] = pack4(x, y, z, w);
                    break;
                  }
                  case 11u: {  // USHORT2N
                    const u32 x = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cZeroI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 y = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cTwoI32),
                                            b.constValueId(cInv65535F32), true);
                    irValToLlvmVal[instIdx] = pack4(x, y, z0, o1);
                    break;
                  }
                  case 12u: {  // USHORT4N
                    const u32 x = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cZeroI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 y = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cTwoI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 z = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cFourI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 w = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cSixI32),
                                            b.constValueId(cInv65535F32), true);
                    irValToLlvmVal[instIdx] = pack4(x, y, z, w);
                    break;
                  }
                  case 13u: {  // UDEC3
                    const u32 raw = loadTypedAt(cZeroI32, b.i32Ty, i32DevPtrTy);
                    const u32 xi = emitBinop(bbIdx, kBinopAnd, raw, b.constValueId(cMask10I32));
                    const u32 ySh = emitBinop(bbIdx, kBinopLshr, raw, b.constValueId(cTenI32));
                    const u32 yi = emitBinop(bbIdx, kBinopAnd, ySh, b.constValueId(cMask10I32));
                    const u32 zSh = emitBinop(bbIdx, kBinopLshr, raw, b.constValueId(cTwentyI32));
                    const u32 zi = emitBinop(bbIdx, kBinopAnd, zSh, b.constValueId(cMask10I32));
                    const u32 x = emitInstr(bbIdx, kFuncInstCast, true, {xi, b.f32Ty, kCastUiToFp},
                                            {true, false, false});
                    const u32 y = emitInstr(bbIdx, kFuncInstCast, true, {yi, b.f32Ty, kCastUiToFp},
                                            {true, false, false});
                    const u32 z = emitInstr(bbIdx, kFuncInstCast, true, {zi, b.f32Ty, kCastUiToFp},
                                            {true, false, false});
                    irValToLlvmVal[instIdx] = pack4(x, y, z, o1);
                    break;
                  }
                  case 14u: {  // DEC3N (signed 10/10/10 normalized)
                    const u32 raw = loadTypedAt(cZeroI32, b.i32Ty, i32DevPtrTy);
                    auto decodeSnorm10 = [&](u32 shlConst) -> u32 {
                      const u32 shifted =
                          emitBinop(bbIdx, kBinopShl, raw, b.constValueId(shlConst));
                      const u32 sext =
                          emitBinop(bbIdx, kBinopAshr, shifted, b.constValueId(cTwentyTwoI32));
                      const u32 flt = emitInstr(bbIdx, kFuncInstCast, true,
                                                {sext, b.f32Ty, kCastSiToFp}, {true, false, false});
                      return clampSnorm(
                          emitBinop(bbIdx, kBinopMul, flt, b.constValueId(cInv511F32), true));
                    };
                    irValToLlvmVal[instIdx] =
                        pack4(decodeSnorm10(cTwentyTwoI32), decodeSnorm10(cTwelveI32),
                              decodeSnorm10(cTwoI32), o1);
                    break;
                  }
                  case 15u:  // FLOAT16_2
                    irValToLlvmVal[instIdx] =
                        pack4(loadF16FloatAt(cZeroI32), loadF16FloatAt(cTwoI32), z0, o1);
                    break;
                  case 16u:  // FLOAT16_4
                    irValToLlvmVal[instIdx] =
                        pack4(loadF16FloatAt(cZeroI32), loadF16FloatAt(cTwoI32),
                              loadF16FloatAt(cFourI32), loadF16FloatAt(cSixI32));
                    break;
                  default:
                    irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                    break;
                }
              },
              [&](const LoadConstFloat& x) {
                if (!x.relAddr.has_value() && !mod.hasRuntimeConstWrites &&
                    irConstToConstIdx[instIdx] != kInvalidId) {
                  irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
                  return;
                }
                if (useDirectBanks) {
                  if (!x.relAddr.has_value()) {
                    const u32 c = std::min(x.index, maxConstIdx);
                    const u32 bi = isVs ? uniform::vsDirectBankForReg(c) : (c >> 5u);
                    const u32 ptrParam = paramBaseValId + bankParamIndices[bi];
                    const u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                    const u32 gepVal =
                        emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                                  {false, false, true, true});
                    const u32 loaded = emitInstr(bbIdx, kFuncInstLoad, true,
                                                 {gepVal, f32x4Ty, 5u /* align 16 */, 0u},
                                                 {true, false, false, false});
                    if (isScalarConstBankLoad(instIdx)) {
                      const u32 lane = static_cast<u32>(std::countr_zero(eff));
                      irValToLlvmVal[instIdx] =
                          emitInstr(bbIdx, kFuncInstExtractElt, true,
                                    {loaded, b.constValueId(laneConstI32(lane))}, {true, true});
                      return;
                    }
                    irValToLlvmVal[instIdx] = loaded;
                  } else {
                    u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                    idxAbs = emitBinop(bbIdx, kBinopAdd, idxAbs, irValToLlvmVal[x.relAddr->id]);
                    idxAbs = clampIntRange(bbIdx, idxAbs, b.constValueId(cZeroI32),
                                           b.constValueId(cMaxConstIdxI32));
                    const u32 coarseBank =
                        emitBinop(bbIdx, kBinopLshr, idxAbs, b.constValueId(cFiveI32));
                    const u32 coarseLocal =
                        emitBinop(bbIdx, kBinopAnd, idxAbs, b.constValueId(cThirtyOneI32));
                    u32 bankIdx = coarseBank;
                    u32 useLocal = coarseLocal;
                    if (isVs) {
                      const u32 isSub =
                          emitIcmp(bbIdx, kIcmpUlt, idxAbs, b.constValueId(cThirtyTwoI32));
                      const u32 subBank =
                          emitBinop(bbIdx, kBinopLshr, idxAbs, b.constValueId(cThreeI32));
                      const u32 highBank =
                          emitBinop(bbIdx, kBinopAdd, coarseBank, b.constValueId(cThreeI32));
                      bankIdx = emitSelect(bbIdx, isSub, subBank, highBank);
                      const u32 subLocal =
                          emitBinop(bbIdx, kBinopAnd, idxAbs, b.constValueId(cSevenI32));
                      useLocal = emitSelect(bbIdx, isSub, subLocal, coarseLocal);
                    }
                    u32 selectedPtr = paramBaseValId + bankParamIndices[0];
                    for (u32 bi = 1u; bi < bankCount; ++bi) {
                      const u32 eq =
                          emitIcmp(bbIdx, kIcmpEq, bankIdx, b.constValueId(cBankIdxI32[bi]));
                      selectedPtr =
                          emitSelect(bbIdx, eq, paramBaseValId + bankParamIndices[bi], selectedPtr);
                    }
                    const u32 gepVal =
                        emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, selectedPtr, useLocal},
                                  {false, false, true, true});
                    u32 acc = emitInstr(bbIdx, kFuncInstLoad, true,
                                        {gepVal, f32x4Ty, 5u /* align 16 */, 0u},
                                        {true, false, false, false});
                    for (const auto& [kConst, vConst] : defFloatDynConsts) {
                      const u32 eq = emitIcmp(bbIdx, kIcmpEq, idxAbs, b.constValueId(kConst));
                      acc = emitSelect(bbIdx, eq, b.constValueId(vConst), acc);
                    }
                    irValToLlvmVal[instIdx] = acc;
                  }
                  return;
                }
                const u32 ptrParam = paramBaseValId + constPtrParamIndex;
                u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                if (isScalarConstBankLoad(instIdx)) {
                  const u32 gepVal =
                      emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                                {false, false, true, true});
                  const u32 loaded = emitInstr(bbIdx, kFuncInstLoad, true,
                                               {gepVal, f32x4Ty, 5u /* align 16 */, 0u},
                                               {true, false, false, false});
                  const u32 lane = static_cast<u32>(std::countr_zero(eff));
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstExtractElt, true,
                                {loaded, b.constValueId(laneConstI32(lane))}, {true, true});
                  return;
                }
                if (x.relAddr.has_value()) {
                  idxAbs = emitBinop(bbIdx, kBinopAdd, idxAbs, irValToLlvmVal[x.relAddr->id]);
                  idxAbs = clampIntRange(bbIdx, idxAbs, b.constValueId(cZeroI32),
                                         b.constValueId(cMaxConstIdxI32));
                }
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                              {false, false, true, true});
                u32 acc =
                    emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u /* align 16 */, 0u},
                              {true, false, false, false});
                if (x.relAddr.has_value()) {
                  for (const auto& [kConst, vConst] : defFloatDynConsts) {
                    const u32 eq = emitIcmp(bbIdx, kIcmpEq, idxAbs, b.constValueId(kConst));
                    acc = emitSelect(bbIdx, eq, b.constValueId(vConst), acc);
                  }
                }
                irValToLlvmVal[instIdx] = acc;
              },
              [&](const LoadFunctionConstant& lfc) {
                const u32 gvIdx =
                    (lfc.id == FunctionConstantId::AlphaTestEnable) ? fcAlphaTestGvIdx : fcFogGvIdx;
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstLoad, true,
                              {b.globalValueId(gvIdx), b.i32Ty, 3u /* align 4 */, 0u},
                              {true, false, false, false});
              },
              [&](const LoadRuntimeUniform& lru) {
                u32 ptrParamIdx = ffpPsPtrParamIndex;
                switch (lru.source) {
                  case RuntimeUniformSource::ProgVsFixupConsts:
                    ptrParamIdx = progVsFixupPtrParamIndex;
                    break;
                  case RuntimeUniformSource::FfpVsConsts:
                    ptrParamIdx = ffpVsPtrParamIndex;
                    break;
                  case RuntimeUniformSource::FfpPsConsts:
                    ptrParamIdx = ffpPsPtrParamIndex;
                    break;
                  case RuntimeUniformSource::SamplerLodBias:
                    ptrParamIdx = lodBiasPtrParamIndex;
                    break;
                  case RuntimeUniformSource::DrawVolatile:
                    ptrParamIdx = drawVolatilePtrParamIndex;
                    break;
                  case RuntimeUniformSource::FsVolatile:
                    ptrParamIdx = fsVolatilePtrParamIndex;
                    break;
                  default:
                    break;
                }
                const u32 ptrParam = paramBaseValId + ptrParamIdx;
                const u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                const u32 loaded = loadVolatileVecCached(ptrParam, idxAbs);
                auto extractF32 = [&](u32 lane) -> u32 {
                  return emitInstr(bbIdx, kFuncInstExtractElt, true,
                                   {loaded, b.constValueId(laneConstI32(lane))}, {true, true});
                };
                auto extractU32 = [&](u32 lane) -> u32 {
                  const u32 f = extractF32(lane);
                  return emitInstr(bbIdx, kFuncInstCast, true, {f, b.i32Ty, kCastBitcast},
                                   {true, false, false});
                };
                switch (lru.field) {
                  case RuntimeUniformField::RawFloat4:
                  case RuntimeUniformField::FfpPsTextureFactor:
                  case RuntimeUniformField::FfpPsStageConstant:
                  case RuntimeUniformField::FfpPsBumpEnvMat:
                  case RuntimeUniformField::ProgVsClipPlanes:
                  case RuntimeUniformField::FfpPsFogColor:
                    irValToLlvmVal[instIdx] = loaded;
                    break;
                  case RuntimeUniformField::FfpVsScalarU32:
                    irValToLlvmVal[instIdx] = extractU32(lru.index & 3u);
                    break;
                  case RuntimeUniformField::FfpPsBumpEnvLum: {
                    const u32 baseLane = (lru.index & 1u) * 2u;
                    const u32 e0 = extractF32(baseLane);
                    const u32 e1 = extractF32(baseLane + 1u);
                    u32 vec = b.constValueId(cZeroF32x4);
                    vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                    {vec, e0, b.constValueId(cZeroI32)}, {true, true, true});
                    vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                    {vec, e1, b.constValueId(cOneI32)}, {true, true, true});
                    irValToLlvmVal[instIdx] = vec;
                    break;
                  }
                  case RuntimeUniformField::ProgVsHalfPixelFixup: {
                    u32 vec2 = b.constValueId(cUndefF32x2);
                    vec2 = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                     {vec2, extractF32(0u), b.constValueId(cZeroI32)},
                                     {true, true, true});
                    vec2 = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                     {vec2, extractF32(1u), b.constValueId(cOneI32)},
                                     {true, true, true});
                    irValToLlvmVal[instIdx] = vec2;
                    break;
                  }
                  case RuntimeUniformField::ProgVsClipPlaneMask:
                  case RuntimeUniformField::FfpPsFogMode:
                    irValToLlvmVal[instIdx] = extractU32(2u);
                    break;
                  case RuntimeUniformField::ProgVsPointSize:
                  case RuntimeUniformField::FfpPsFogDensity:
                  case RuntimeUniformField::FfpPsFogEnd:
                    irValToLlvmVal[instIdx] =
                        extractF32(lru.field == RuntimeUniformField::FfpPsFogEnd ? 2u : 3u);
                    break;
                  case RuntimeUniformField::ProgVsPointSizeMin:
                    irValToLlvmVal[instIdx] = extractF32(0u);
                    break;
                  case RuntimeUniformField::FfpPsFogStart:
                  case RuntimeUniformField::FsVolatileAlphaRef:
                    irValToLlvmVal[instIdx] = extractF32(1u);
                    break;
                  case RuntimeUniformField::ProgVsPointSizeMax:
                    irValToLlvmVal[instIdx] = extractF32(1u);
                    break;
                  case RuntimeUniformField::FfpPsFogSource:
                  case RuntimeUniformField::DrawVolatileVsBoolMask:
                  case RuntimeUniformField::FsVolatilePsBoolMask:
                    irValToLlvmVal[instIdx] = extractU32(3u);
                    break;
                  case RuntimeUniformField::DrawVolatileVertexBaseIndex:
                  case RuntimeUniformField::FsVolatileAlphaTest:
                    irValToLlvmVal[instIdx] = extractU32(0u);
                    break;
                  case RuntimeUniformField::DrawVolatileVertexStreamOffset:
                    irValToLlvmVal[instIdx] = extractU32(1u);
                    break;
                  case RuntimeUniformField::DrawVolatileVertexStreamStride:
                  case RuntimeUniformField::FsVolatileSampleMask:
                    irValToLlvmVal[instIdx] = extractU32(2u);
                    break;
                  case RuntimeUniformField::DrawVolatileStreamInstanceDivisor:
                  case RuntimeUniformField::SamplerLodBiasValue:
                    irValToLlvmVal[instIdx] =
                        (lru.field == RuntimeUniformField::SamplerLodBiasValue)
                            ? extractF32(lru.index & 3u)
                            : extractU32(lru.index & 3u);
                    break;
                }
              },
              [&](const LoadConstInt&) {
                const u32 ptrParam = paramBaseValId + constPtrParamIndex;
                const u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                              {false, false, true, true});
                const u32 loaded = emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                                             {true, false, false, false});
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstCast, true, {loaded, i32x4Ty, kCastBitcast},
                              {true, false, false});
              },
              [&](const LoadConstBool&) {
                if (blockBoolMaskVal == kInvalidId) {
                  const u32 ptrParam =
                      paramBaseValId + (isVs ? drawVolatilePtrParamIndex : fsVolatilePtrParamIndex);
                  const u32 loaded = loadVolatileVecCached(ptrParam, b.constValueId(cZeroI32));
                  const u32 f = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                          {loaded, b.constValueId(cThreeI32)}, {true, true});
                  blockBoolMaskVal = emitInstr(bbIdx, kFuncInstCast, true,
                                               {f, b.i32Ty, kCastBitcast}, {true, false, false});
                }
                const u32 shifted = emitBinop(bbIdx, kBinopLshr, blockBoolMaskVal,
                                              b.constValueId(loadConstIdxConstIdx[instIdx]));
                const u32 bit = emitBinop(bbIdx, kBinopAnd, shifted, b.constValueId(cOneI32));
                irValToLlvmVal[instIdx] = emitIcmp(bbIdx, kIcmpNe, bit, b.constValueId(cZeroI32));
              },
              [&](const LoadScratch& x) {
                const u32 clampedIdx =
                    clampIntRange(bbIdx, irValToLlvmVal[x.index.id], b.constValueId(cZeroI32),
                                  b.constValueId(scratchMaxIdxConstIdx[x.scratch.id]));
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true,
                              {1u, scratchArrayTys[x.scratch.id], scratchAllocaVals[x.scratch.id],
                               b.constValueId(cZeroI32), clampedIdx},
                              {false, false, true, true, true});
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                              {true, false, false, false});
              },
              [&](const StoreScratch& x) {
                if (x.writeMask == 0u) return;
                const u32 clampedIdx =
                    clampIntRange(bbIdx, irValToLlvmVal[x.index.id], b.constValueId(cZeroI32),
                                  b.constValueId(scratchMaxIdxConstIdx[x.scratch.id]));
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true,
                              {1u, scratchArrayTys[x.scratch.id], scratchAllocaVals[x.scratch.id],
                               b.constValueId(cZeroI32), clampedIdx},
                              {false, false, true, true, true});
                u32 storeVal = getValAsF32(bbIdx, x.value.id);
                if (x.writeMask != 0xfu) {
                  const u32 cur = emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                                            {true, false, false, false});
                  storeVal =
                      emitInstr(bbIdx, kFuncInstShuffleVec, true,
                                {cur, storeVal, b.constValueId(writeMaskShuffleConstIdx[instIdx])},
                                {true, true, true});
                }
                (void)emitInstr(bbIdx, kFuncInstStore, false, {gepVal, storeVal, 5u, 0u},
                                {true, true, false, false});
              },
              [&](const UnaryOp& u) {
                const bool isF16 = (inst.type.scalar == ScalarType::Float16);
                const bool narrow = isNarrowableInst(instIdx);
                const u32 s = (u.op == UnaryKind::CastF16ToF32) ? getValAsF16(bbIdx, u.src.id)
                              : (u.op == UnaryKind::CastF32ToF16)
                                  ? getValAsF32(bbIdx, u.src.id)
                                  : (narrow && mod.instructions[u.src.id].type.isFloat()
                                         ? getValForMask(bbIdx, u.src.id, eff, isF16)
                                         : (mod.instructions[u.src.id].type.isFloat()
                                                ? (isF16 ? getValAsF16(bbIdx, u.src.id)
                                                         : getValAsF32(bbIdx, u.src.id))
                                                : irValToLlvmVal[u.src.id]));
                switch (u.op) {
                  case UnaryKind::Neg:
                    irValToLlvmVal[instIdx] = emitFneg(bbIdx, s, effLanes, isF16);
                    break;
                  case UnaryKind::Abs:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.fabs" + suffix), true, {s});
                    break;
                  case UnaryKind::Rcp: {
                    // When all demanded denominator lanes are statically proven
                    // >= 1e-6f (e.g. `max(depth, 1.3f)` or `saturate(x) + 0.1f`),
                    // 1.0f / s cannot divide by zero or overflow FLT_MAX; emit a
                    // single fast-math reciprocal instead of the 7-op IEEE guard.
                    const u32 one = b.constValueId(oneF32ForLanes(effLanes));
                    if (opts.fastMath && ir::isProvenLowerBoundAtLeast(mod, u.src, eff, 1.0e-6f)) {
                      irValToLlvmVal[instIdx] =
                          emitBinop(bbIdx, kBinopFDiv, one, s, /*fpFastMath=*/true);
                      ++output.fastRcpCount;
                      break;
                    }
                    // D3D9 SM2/3 RCP(±0.0) = +FLT_MAX and overflow clamps to ±FLT_MAX;
                    // `arcp`-only (`0x10`, no ninf/nnan) lowers to hardware `rcp` while
                    // preserving exact IEEE ±inf for downstream clamps.
                    const u32 zero = b.constValueId(zeroF32ForLanes(effLanes));
                    const u32 fltMax = b.constValueId(fltMaxF32ForLanes(effLanes));
                    const u32 negFltMax = b.constValueId(negFltMaxF32ForLanes(effLanes));
                    const u32 rawDiv =
                        opts.fastMath
                            ? emitInstr(bbIdx, kFuncInstBinop, true, {one, s, kBinopFDiv, 0x10u},
                                        {true, true, false, false})
                            : emitBinop(bbIdx, kBinopFDiv, one, s, /*fpFastMath=*/false);
                    const u32 tooHigh = emitFcmp(bbIdx, kFcmpOgt, rawDiv, fltMax);
                    const u32 clampedHi = emitSelect(bbIdx, tooHigh, fltMax, rawDiv);
                    const u32 tooLow = emitFcmp(bbIdx, kFcmpOlt, clampedHi, negFltMax);
                    const u32 clamped = emitSelect(bbIdx, tooLow, negFltMax, clampedHi);
                    const u32 isZero = emitFcmp(bbIdx, kFcmpOeq, s, zero);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, isZero, fltMax, clamped);
                    break;
                  }
                  case UnaryKind::Rsq: {
                    if (opts.fastMath && ir::isProvenLowerBoundAtLeast(mod, u.src, eff, 1.0e-6f)) {
                      irValToLlvmVal[instIdx] =
                          emitCall(bbIdx, requireIntrinsicFn("air.fast_rsqrt" + suffix), true, {s});
                      break;
                    }
                    if (opts.fastMath && ir::isProvenLowerBoundAtLeast(mod, u.src, eff, 0.0f)) {
                      const u32 fltMax = b.constValueId(fltMaxF32ForLanes(effLanes));
                      const u32 rawRsq =
                          emitCall(bbIdx, requireIntrinsicFn("air.fast_rsqrt" + suffix), true, {s});
                      irValToLlvmVal[instIdx] =
                          emitCall(bbIdx, requireIntrinsicFn("air.fast_fmin" + suffix), true,
                                   {rawRsq, fltMax});
                      break;
                    }
                    const u32 zero = b.constValueId(zeroF32ForLanes(effLanes));
                    const u32 one = b.constValueId(oneF32ForLanes(effLanes));
                    const u32 fltMax = b.constValueId(fltMaxF32ForLanes(effLanes));
                    const u32 isPos = emitFcmp(bbIdx, kFcmpOgt, s, zero);
                    const u32 safeS = emitSelect(bbIdx, isPos, s, one);
                    const u32 rawRsq = emitCall(
                        bbIdx, requireIntrinsicFn("air.fast_rsqrt" + suffix), true, {safeS});
                    const u32 tooHigh = emitFcmp(bbIdx, kFcmpOgt, rawRsq, fltMax);
                    const u32 clampedHi = emitSelect(bbIdx, tooHigh, fltMax, rawRsq);
                    const u32 tooLow = emitFcmp(bbIdx, kFcmpOlt, clampedHi, zero);
                    const u32 clamped = emitSelect(bbIdx, tooLow, zero, clampedHi);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, isPos, clamped, fltMax);
                    break;
                  }
                  case UnaryKind::Sqrt:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.fast_sqrt" + suffix), true, {s});
                    break;
                  case UnaryKind::Exp2:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.fast_exp2" + suffix), true, {s});
                    break;
                  case UnaryKind::Exp: {
                    const u32 l2e = b.constValueId(log2eF32ForLanes(effLanes));
                    const u32 scaled = emitBinop(bbIdx, kBinopMul, s, l2e, true);
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, requireIntrinsicFn("air.fast_exp2" + suffix), true, {scaled});
                    break;
                  }
                  case UnaryKind::Log2: {
                    if (opts.fastMath && ir::isProvenLowerBoundAtLeast(mod, u.src, eff, 1.0e-6f)) {
                      irValToLlvmVal[instIdx] =
                          emitCall(bbIdx, requireIntrinsicFn("air.fast_log2" + suffix), true, {s});
                      break;
                    }
                    const u32 zero = b.constValueId(zeroF32ForLanes(effLanes));
                    const u32 one = b.constValueId(oneF32ForLanes(effLanes));
                    const u32 fltMax = b.constValueId(fltMaxF32ForLanes(effLanes));
                    const u32 negFltMax = b.constValueId(negFltMaxF32ForLanes(effLanes));
                    const u32 isPos = emitFcmp(bbIdx, kFcmpOgt, s, zero);
                    const u32 safeS = emitSelect(bbIdx, isPos, s, one);
                    const u32 rawLog = emitCall(bbIdx, requireIntrinsicFn("air.fast_log2" + suffix),
                                                true, {safeS});
                    const u32 tooHigh = emitFcmp(bbIdx, kFcmpOgt, rawLog, fltMax);
                    const u32 clampedHi = emitSelect(bbIdx, tooHigh, fltMax, rawLog);
                    const u32 tooLow = emitFcmp(bbIdx, kFcmpOlt, clampedHi, negFltMax);
                    const u32 clamped = emitSelect(bbIdx, tooLow, negFltMax, clampedHi);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, isPos, clamped, negFltMax);
                    break;
                  }
                  case UnaryKind::Frc:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.fast_fract" + suffix), true, {s});
                    break;
                  case UnaryKind::Sin:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.fast_sin" + suffix), true, {s});
                    break;
                  case UnaryKind::Cos:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.fast_cos" + suffix), true, {s});
                    break;
                  case UnaryKind::Floor:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.fast_floor" + suffix), true, {s});
                    break;
                  case UnaryKind::Round:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.fast_round" + suffix), true, {s});
                    break;
                  case UnaryKind::Saturate:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.saturate" + suffix), true, {s});
                    break;
                  case UnaryKind::Ddx:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.dfdx" + suffix), true, {s});
                    break;
                  case UnaryKind::Ddy:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.dfdy" + suffix), true, {s});
                    break;
                  case UnaryKind::Sgn: {
                    const u32 zero = b.constValueId(zeroF32ForLanes(effLanes));
                    const u32 one = b.constValueId(oneF32ForLanes(effLanes));
                    const u32 negOne = emitFneg(bbIdx, one, effLanes);
                    const u32 gt0 = emitFcmp(bbIdx, kFcmpOgt, s, zero);
                    const u32 lt0 = emitFcmp(bbIdx, kFcmpOlt, s, zero);
                    const u32 negPart = emitSelect(bbIdx, lt0, negOne, zero);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, gt0, one, negPart);
                    break;
                  }
                  case UnaryKind::CastF32ToF16:
                    irValToLlvmVal[instIdx] = emitInstr(
                        bbIdx, kFuncInstCast, true, {s, irTy, kCastFpTrunc}, {true, false, false});
                    break;
                  case UnaryKind::CastF16ToF32:
                    irValToLlvmVal[instIdx] = emitInstr(
                        bbIdx, kFuncInstCast, true, {s, irTy, kCastFpExt}, {true, false, false});
                    break;
                  case UnaryKind::FloatToInt: {
                    if (inst.type.lanes == 1u &&
                        mod.instructions[u.src.id].type == ValueType::f32Ty(1u)) {
                      if (const auto fxcX =
                              tryMatchFxcTruncSource(mod, instEmitBb, u.src.id, bbIdx)) {
                        const u32 xScalar =
                            getValForMask(bbIdx, fxcX->id, static_cast<u8>(1u << fxcX->lane));
                        irValToLlvmVal[instIdx] =
                            emitInstr(bbIdx, kFuncInstCast, true, {xScalar, irTy, kCastFpToSi},
                                      {true, false, false});
                        break;
                      }
                    }
                    u32 rounded = s;
                    if (!isAlreadyRoundedInBlock(isAlreadyRoundedInBlock, u.src.id, bbIdx, 0u)) {
                      const u32 srcLanes = mod.instructions[u.src.id].type.lanes;
                      const std::string srcSuffix = floatVecSuffix(srcLanes);
                      rounded = emitCall(bbIdx, requireIntrinsicFn("air.fast_round" + srcSuffix),
                                         true, {s});
                    }
                    irValToLlvmVal[instIdx] =
                        emitInstr(bbIdx, kFuncInstCast, true, {rounded, irTy, kCastFpToSi},
                                  {true, false, false});
                    break;
                  }
                  case UnaryKind::IntToFloat: {
                    const u32 castOp =
                        (mod.instructions[u.src.id].type.scalar == ScalarType::UInt32)
                            ? kCastUiToFp
                            : kCastSiToFp;
                    irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstCast, true,
                                                        {s, irTy, castOp}, {true, false, false});
                    break;
                  }
                  case UnaryKind::Not: {
                    const u32 tr = emitSplatBool(bbIdx, b.constValueId(cTrueI1), effLanes);
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopXor, s, tr);
                    break;
                  }
                }
              },
              [&](const BinaryOp& bin) {
                const bool isF16 = (inst.type.scalar == ScalarType::Float16);
                if (bin.op == BinaryKind::Dp2 || bin.op == BinaryKind::Dp3 ||
                    bin.op == BinaryKind::Dp4) {
                  const u8 wantMask = (bin.op == BinaryKind::Dp2)
                                          ? 0x3u
                                          : (bin.op == BinaryKind::Dp3 ? 0x7u : 0xfu);
                  const u32 wantLanes =
                      (bin.op == BinaryKind::Dp2) ? 2u : (bin.op == BinaryKind::Dp3 ? 3u : 4u);
                  const u32 lhsVec = getValForMask(bbIdx, bin.lhs.id, wantMask, isF16);
                  const u32 rhsVec = getValForMask(bbIdx, bin.rhs.id, wantMask, isF16);
                  const std::string dSuf =
                      ".v" + std::to_string(wantLanes) + (isF16 ? "f16" : "f32");
                  irValToLlvmVal[instIdx] =
                      emitCall(bbIdx, requireIntrinsicFn("air.dot" + dSuf), true, {lhsVec, rhsVec});
                  return;
                }
                if (bin.op == BinaryKind::Crs) {
                  // cross(a.xyz, b.xyz) = a.yzx * b.zxy - a.zxy * b.yzx, padded with 0.0.
                  const u32 a3 = getValForMask(bbIdx, bin.lhs.id, 0x7u, isF16);
                  const u32 b3 = getValForMask(bbIdx, bin.rhs.id, 0x7u, isF16);
                  const u32 mYzx = b.constValueId(crsShuffleCache[0]);
                  const u32 mZxy = b.constValueId(crsShuffleCache[1]);
                  const u32 aYzx = emitInstr(bbIdx, kFuncInstShuffleVec, true, {a3, a3, mYzx},
                                             {true, true, true});
                  const u32 aZxy = emitInstr(bbIdx, kFuncInstShuffleVec, true, {a3, a3, mZxy},
                                             {true, true, true});
                  const u32 bYzx = emitInstr(bbIdx, kFuncInstShuffleVec, true, {b3, b3, mYzx},
                                             {true, true, true});
                  const u32 bZxy = emitInstr(bbIdx, kFuncInstShuffleVec, true, {b3, b3, mZxy},
                                             {true, true, true});
                  const u32 p1 = emitBinop(bbIdx, kBinopMul, aYzx, bZxy, true);
                  const u32 p2 = emitBinop(bbIdx, kBinopMul, aZxy, bYzx, true);
                  const u32 sub3 = emitBinop(bbIdx, kBinopSub, p1, p2, true);
                  u32 res = b.constValueId(isF16 ? cUndefF16x4 : cUndefF32x4);
                  for (u32 c = 0; c < 3u; ++c) {
                    const u32 el = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                             {sub3, b.constValueId(laneConstI32(c))}, {true, true});
                    res = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                    {res, el, b.constValueId(laneConstI32(c))}, {true, true, true});
                  }
                  res = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                  {res, b.constValueId(isF16 ? cZeroF16 : cZeroF32),
                                   b.constValueId(laneConstI32(3u))},
                                  {true, true, true});
                  irValToLlvmVal[instIdx] = res;
                  return;
                }
                const bool isCmp = bin.op == BinaryKind::Eq || bin.op == BinaryKind::Ne ||
                                   bin.op == BinaryKind::Gt || bin.op == BinaryKind::Ge ||
                                   bin.op == BinaryKind::Lt || bin.op == BinaryKind::Le;
                const bool cmpF16 =
                    isCmp && mod.instructions[bin.lhs.id].type.scalar == ScalarType::Float16 &&
                    mod.instructions[bin.rhs.id].type.scalar == ScalarType::Float16;
                const bool useF16 = isF16 || cmpF16;
                const bool narrow = isNarrowableInst(instIdx);
                auto fetchBinOp = [&](u32 id) -> u32 {
                  if (!mod.instructions[id].type.isFloat()) return irValToLlvmVal[id];
                  return narrow ? getValForMask(bbIdx, id, eff, useF16)
                                : (useF16 ? getValAsF16(bbIdx, id) : getValAsF32(bbIdx, id));
                };
                const u32 a = fetchBinOp(bin.lhs.id);
                const u32 rhs = fetchBinOp(bin.rhs.id);
                switch (bin.op) {
                  case BinaryKind::Add:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopAdd, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Sub:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopSub, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Mul:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopMul, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Div:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopFDiv, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Min:
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, requireIntrinsicFn("air.fast_fmin" + suffix), true, {a, rhs});
                    break;
                  case BinaryKind::Max:
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, requireIntrinsicFn("air.fast_fmax" + suffix), true, {a, rhs});
                    break;
                  case BinaryKind::Pow: {
                    bool rhsIsHalf = false;
                    bool rhsIsNegHalf = false;
                    bool rhsIsNegThreeHalves = false;
                    bool rhsIsNonZeroConst = false;
                    if (const auto* rhsInst = mod.getInst(bin.rhs)) {
                      if (const auto* cf = std::get_if<ConstFloat>(&rhsInst->payload)) {
                        rhsIsHalf = (cf->value == 0.5f);
                        rhsIsNegHalf = (cf->value == -0.5f);
                        rhsIsNegThreeHalves = (cf->value == -1.5f);
                        rhsIsNonZeroConst = (cf->value != 0.0f && !std::isnan(cf->value));
                      } else if (const auto* cf4 = std::get_if<ConstFloat4>(&rhsInst->payload)) {
                        const u8 lanes = inst.type.lanes;
                        rhsIsHalf = (lanes != 0u);
                        rhsIsNegHalf = (lanes != 0u);
                        rhsIsNegThreeHalves = (lanes != 0u);
                        rhsIsNonZeroConst = (lanes != 0u);
                        for (u8 k = 0u; k < lanes && k < 4u; ++k) {
                          if (cf4->value[k] != 0.5f) rhsIsHalf = false;
                          if (cf4->value[k] != -0.5f) rhsIsNegHalf = false;
                          if (cf4->value[k] != -1.5f) rhsIsNegThreeHalves = false;
                          if (cf4->value[k] == 0.0f || std::isnan(cf4->value[k])) {
                            rhsIsNonZeroConst = false;
                          }
                        }
                      }
                    }
                    if (rhsIsHalf) {
                      const u32 absA =
                          emitCall(bbIdx, requireIntrinsicFn("air.fabs" + suffix), true, {a});
                      irValToLlvmVal[instIdx] = emitCall(
                          bbIdx, requireIntrinsicFn("air.fast_sqrt" + suffix), true, {absA});
                    } else if (rhsIsNegHalf) {
                      const u32 absA =
                          emitCall(bbIdx, requireIntrinsicFn("air.fabs" + suffix), true, {a});
                      irValToLlvmVal[instIdx] = emitCall(
                          bbIdx, requireIntrinsicFn("air.fast_rsqrt" + suffix), true, {absA});
                    } else if (rhsIsNegThreeHalves) {
                      const u32 absA =
                          emitCall(bbIdx, requireIntrinsicFn("air.fabs" + suffix), true, {a});
                      const u32 r = emitCall(bbIdx, requireIntrinsicFn("air.fast_rsqrt" + suffix),
                                             true, {absA});
                      const u32 r2 = emitBinop(bbIdx, kBinopMul, r, r, /*fpFastMath=*/false);
                      irValToLlvmVal[instIdx] =
                          emitBinop(bbIdx, kBinopMul, r2, r, /*fpFastMath=*/false);
                    } else {
                      const u32 lg =
                          emitCall(bbIdx, requireIntrinsicFn("air.fast_log2" + suffix), true, {a});
                      const u32 prod = emitBinop(bbIdx, kBinopMul, rhs, lg, true);
                      const u32 rawPow = emitCall(
                          bbIdx, requireIntrinsicFn("air.fast_exp2" + suffix), true, {prod});
                      if (shaders::generated::powExponentNeedsZeroGuard(rhsIsHalf,
                                                                        rhsIsNonZeroConst)) {
                        const u32 zero = b.constValueId(zeroF32ForLanes(effLanes));
                        const u32 one = b.constValueId(oneF32ForLanes(effLanes));
                        const u32 isZero = emitFcmp(bbIdx, kFcmpOeq, rhs, zero);
                        irValToLlvmVal[instIdx] = emitSelect(bbIdx, isZero, one, rawPow);
                      } else {
                        irValToLlvmVal[instIdx] = rawPow;
                      }
                    }
                    break;
                  }
                  case BinaryKind::Slt: {
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOlt, a, rhs);
                    const u32 one = b.constValueId(oneFloatForLanes(effLanes, isF16));
                    const u32 zero = b.constValueId(zeroFloatForLanes(effLanes, isF16));
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, one, zero);
                    break;
                  }
                  case BinaryKind::Sge: {
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOge, a, rhs);
                    const u32 one = b.constValueId(oneFloatForLanes(effLanes, isF16));
                    const u32 zero = b.constValueId(zeroFloatForLanes(effLanes, isF16));
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, one, zero);
                    break;
                  }
                  case BinaryKind::Eq:
                  case BinaryKind::Ne:
                  case BinaryKind::Gt:
                  case BinaryKind::Ge:
                  case BinaryKind::Lt:
                  case BinaryKind::Le: {
                    const bool isFloat = mod.instructions[bin.lhs.id].type.isFloat();
                    if (isFloat) {
                      // R-VERIF-36.3: Single-source LLVM FCMP predicate table from Lean
                      // `ShaderSemantics.d3dCompareControlToLlvmFcmp` (maps Ne/5 -> FCMP_UNE=14).
                      u32 d3dCmpControl = 2u;
                      switch (bin.op) {
                        case BinaryKind::Gt:
                          d3dCmpControl = 1u;
                          break;
                        case BinaryKind::Eq:
                          d3dCmpControl = 2u;
                          break;
                        case BinaryKind::Ge:
                          d3dCmpControl = 3u;
                          break;
                        case BinaryKind::Lt:
                          d3dCmpControl = 4u;
                          break;
                        case BinaryKind::Ne:
                          d3dCmpControl = 5u;
                          break;
                        case BinaryKind::Le:
                          d3dCmpControl = 6u;
                          break;
                        default:
                          break;
                      }
                      const u32 fp = shaders::generated::d3dCompareControlToLlvmFcmp(d3dCmpControl);
                      irValToLlvmVal[instIdx] = emitFcmp(bbIdx, fp, a, rhs);
                    } else {
                      const bool isUnsigned =
                          (mod.instructions[bin.lhs.id].type.scalar == ScalarType::UInt32);
                      u32 ip = kIcmpEq;
                      switch (bin.op) {
                        case BinaryKind::Eq:
                          ip = kIcmpEq;
                          break;
                        case BinaryKind::Ne:
                          ip = kIcmpNe;
                          break;
                        case BinaryKind::Gt:
                          ip = isUnsigned ? kIcmpUgt : kIcmpSgt;
                          break;
                        case BinaryKind::Ge:
                          ip = isUnsigned ? kIcmpUge : kIcmpSge;
                          break;
                        case BinaryKind::Lt:
                          ip = isUnsigned ? kIcmpUlt : kIcmpSlt;
                          break;
                        case BinaryKind::Le:
                          ip = isUnsigned ? kIcmpUle : kIcmpSle;
                          break;
                        default:
                          break;
                      }
                      irValToLlvmVal[instIdx] = emitIcmp(bbIdx, ip, a, rhs);
                    }
                    break;
                  }
                  case BinaryKind::And:
                  case BinaryKind::BitAnd:
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopAnd, a, rhs);
                    break;
                  case BinaryKind::Or:
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopOr, a, rhs);
                    break;
                  case BinaryKind::Shr:
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopLshr, a, rhs);
                    break;
                  case BinaryKind::Dp2:
                  case BinaryKind::Dp3:
                  case BinaryKind::Dp4:
                  case BinaryKind::Crs:
                    break;
                }
              },
              [&](const TernaryOp& t) {
                const bool isF16 = (inst.type.scalar == ScalarType::Float16);
                if (t.op == TernaryKind::Dp2Add) {
                  const u32 a2 = getValForMask(bbIdx, t.a.id, 0x3u, isF16);
                  const u32 b2 = getValForMask(bbIdx, t.b.id, 0x3u, isF16);
                  const u32 dp =
                      emitCall(bbIdx, requireIntrinsicFn(isF16 ? "air.dot.v2f16" : "air.dot.v2f32"),
                               true, {a2, b2});
                  const u32 c0 = getValForMask(bbIdx, t.c.id, 0x1u, isF16);
                  irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopAdd, dp, c0, true);
                  return;
                }
                const bool narrow = isNarrowableInst(instIdx);
                auto fetchOp = [&](u32 id, bool isCond) -> u32 {
                  if (isCond) {
                    if (narrow && mod.instructions[id].type == ValueType::boolTy(4u)) {
                      return getValForMask(bbIdx, id, eff);
                    }
                    return irValToLlvmVal[id];
                  }
                  if (!mod.instructions[id].type.isFloat()) return irValToLlvmVal[id];
                  return narrow ? getValForMask(bbIdx, id, eff, isF16)
                                : (isF16 ? getValAsF16(bbIdx, id) : getValAsF32(bbIdx, id));
                };
                const u32 av = fetchOp(t.a.id, t.op == TernaryKind::Select);
                const u32 bv = fetchOp(t.b.id, false);
                const u32 cv = fetchOp(t.c.id, false);
                switch (t.op) {
                  case TernaryKind::Mad:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, requireIntrinsicFn("air.fma" + suffix), true, {av, bv, cv});
                    break;
                  case TernaryKind::Lrp: {
                    const u32 diff = emitBinop(bbIdx, kBinopSub, bv, cv, true);
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, requireIntrinsicFn("air.fma" + suffix), true, {diff, av, cv});
                    break;
                  }
                  case TernaryKind::Cmp: {
                    const u32 zero = b.constValueId(zeroFloatForLanes(effLanes, isF16));
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOge, av, zero);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, bv, cv);
                    break;
                  }
                  case TernaryKind::Cnd: {
                    const u32 half = b.constValueId(halfFloatForLanes(effLanes, isF16));
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOgt, av, half);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, bv, cv);
                    break;
                  }
                  case TernaryKind::Dp2Add:
                    break;
                  case TernaryKind::Select:
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, av, bv, cv);
                    break;
                }
              },
              [&](const Swizzle& swz) {
                const bool isF16 = (inst.type.scalar == ScalarType::Float16);
                const u32 s =
                    mod.instructions[swz.src.id].type.isFloat()
                        ? (isF16 ? getValAsF16(bbIdx, swz.src.id) : getValAsF32(bbIdx, swz.src.id))
                        : irValToLlvmVal[swz.src.id];
                const u8 srcMask = emittedMaskForInst(swz.src.id);
                const u8 srcLanes = emittedLanesForInst(swz.src.id);
                if (srcLanes == 1u) {
                  if (effLanes == 1u) {
                    irValToLlvmVal[instIdx] = s;
                  } else if (inst.type.scalar == ScalarType::Bool) {
                    irValToLlvmVal[instIdx] = emitSplatBool(bbIdx, s, effLanes);
                  } else if (inst.type.scalar == ScalarType::Int32 ||
                             inst.type.scalar == ScalarType::UInt32) {
                    irValToLlvmVal[instIdx] = emitSplatInt(bbIdx, s, effLanes);
                  } else {
                    irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, s, effLanes, isF16);
                  }
                } else if (effLanes == 1u) {
                  const u8 outBit = static_cast<u8>(std::countr_zero(eff));
                  const u8 cIdx = compactLaneIndex(srcMask, swz.lanes[outBit]);
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstExtractElt, true,
                                {s, b.constValueId(laneConstI32(cIdx))}, {true, true});
                } else {
                  bool isIdentity = (effLanes == srcLanes);
                  if (isIdentity) {
                    u8 pos = 0u;
                    for (u8 c = 0u; c < swz.outLanes; ++c) {
                      if ((eff & (1u << c)) == 0u) continue;
                      if (compactLaneIndex(srcMask, swz.lanes[c]) != pos++) {
                        isIdentity = false;
                        break;
                      }
                    }
                  }
                  if (isIdentity) {
                    irValToLlvmVal[instIdx] = s;
                  } else {
                    const u32 undefSrc = b.constValueId(instUndefConstIdx[instIdx]);
                    const u32 maskVal = b.constValueId(swizzleMaskConstIdx[instIdx]);
                    irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstShuffleVec, true,
                                                        {s, undefSrc, maskVal}, {true, true, true});
                  }
                }
              },
              [&](const ExtractLane& ex) {
                const bool isF16 = (inst.type.scalar == ScalarType::Float16);
                if (mod.instructions[ex.src.id].type.isFloat()) {
                  irValToLlvmVal[instIdx] =
                      getValForMask(bbIdx, ex.src.id, static_cast<u8>(1u << (ex.lane & 3u)), isF16);
                } else {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstExtractElt, true,
                                {irValToLlvmVal[ex.src.id], b.constValueId(laneConstI32(ex.lane))},
                                {true, true});
                }
              },
              [&](const ConstructVec& cv) {
                const bool isF16 = (inst.type.scalar == ScalarType::Float16);
                if (effLanes == 1u) {
                  const u8 k0 = static_cast<u8>(std::countr_zero(eff));
                  irValToLlvmVal[instIdx] = mod.instructions[cv.elems[k0].id].type.isFloat()
                                                ? (isF16 ? getValAsF16(bbIdx, cv.elems[k0].id)
                                                         : getValAsF32(bbIdx, cv.elems[k0].id))
                                                : irValToLlvmVal[cv.elems[k0].id];
                  return;
                }
                u32 vec = b.constValueId(instUndefConstIdx[instIdx]);
                u8 dstPos = 0u;
                for (u8 c = 0; c < cv.count; ++c) {
                  if ((eff & (1u << c)) == 0u) continue;
                  const u32 el = mod.instructions[cv.elems[c].id].type.isFloat()
                                     ? (isF16 ? getValAsF16(bbIdx, cv.elems[c].id)
                                              : getValAsF32(bbIdx, cv.elems[c].id))
                                     : irValToLlvmVal[cv.elems[c].id];
                  vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                  {vec, el, b.constValueId(laneConstI32(dstPos++))},
                                  {true, true, true});
                }
                irValToLlvmVal[instIdx] = vec;
              },
              [&](const WriteMaskMerge& wm) {
                const bool isF16 = (inst.type.scalar == ScalarType::Float16);
                const u8 baseWant = static_cast<u8>(eff & static_cast<u8>(~wm.mask));
                const u8 valWant = static_cast<u8>(eff & wm.mask);
                if (baseWant == 0u) {
                  irValToLlvmVal[instIdx] = getValForMask(bbIdx, wm.value.id, eff, isF16);
                  return;
                }
                if (valWant == 0u) {
                  irValToLlvmVal[instIdx] = getValForMask(bbIdx, wm.base.id, eff, isF16);
                  return;
                }
                const u8 bLanes = emittedLanesForInst(wm.base.id);
                const u8 vLanes = emittedLanesForInst(wm.value.id);
                if (bLanes == vLanes && bLanes > 1u &&
                    writeMaskShuffleConstIdx[instIdx] != kInvalidId) {
                  const u32 bv = mod.instructions[wm.base.id].type.isFloat()
                                     ? (isF16 ? getValAsF16(bbIdx, wm.base.id)
                                              : getValAsF32(bbIdx, wm.base.id))
                                     : irValToLlvmVal[wm.base.id];
                  const u32 vv = mod.instructions[wm.value.id].type.isFloat()
                                     ? (isF16 ? getValAsF16(bbIdx, wm.value.id)
                                              : getValAsF32(bbIdx, wm.value.id))
                                     : irValToLlvmVal[wm.value.id];
                  const u32 maskVal = b.constValueId(writeMaskShuffleConstIdx[instIdx]);
                  irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstShuffleVec, true,
                                                      {bv, vv, maskVal}, {true, true, true});
                  return;
                }
                u32 vec = b.constValueId(undefFloatForLanes(effLanes, isF16));
                u8 dstPos = 0u;
                for (u8 c = 0u; c < 4u; ++c) {
                  if ((eff & (1u << c)) == 0u) continue;
                  const u32 srcId = ((wm.mask & (1u << c)) != 0u) ? wm.value.id : wm.base.id;
                  const u32 el = getValForMask(bbIdx, srcId, static_cast<u8>(1u << c), isF16);
                  vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                  {vec, el, b.constValueId(laneConstI32(dstPos++))},
                                  {true, true, true});
                }
                irValToLlvmVal[instIdx] = vec;
              },
              [&](const SampleTex& st) {
                const auto& sd = mod.samplers[st.sampler.id];
                if (const auto tileSlot = fusedTileSlotForSampler(sd.index); tileSlot.has_value()) {
                  const u32 tileVal = paramBaseValId + tileColorParamIndices[*tileSlot];
                  if (inst.type.scalar == ScalarType::Float16) {
                    irValToLlvmVal[instIdx] =
                        emitInstr(bbIdx, kFuncInstCast, true, {tileVal, f16x4Ty, kCastFpTrunc},
                                  {true, false, false});
                  } else {
                    irValToLlvmVal[instIdx] = tileVal;
                  }
                  return;
                }
                const auto tt = sd.textureType;
                const bool isDepth = isDepthSampler(sd);
                const bool isHalf = isHalfSampler(sd);
                const u32 texArg = paramBaseValId + texParamIndices[st.sampler.id];
                const u32 smpArg = paramBaseValId + smpParamIndices[st.sampler.id];
                const u32 needLanes =
                    shaders::generated::sampleCoordLaneCount(static_cast<u32>(tt));
                const u8 needMask = (needLanes == 2u) ? 0x3u : 0x7u;
                const u32 origCoordLanes = mod.instructions[st.coord.id].type.lanes;
                const bool isProjected = shaders::generated::shouldProjectTextureCoord(
                    st.kind == SampleKind::Project, st.projected, false);
                u32 coordVec = kInvalidId;
                u32 shadowRawRef = b.constValueId(cZeroF32);
                if (isShadowCompareSampler(sd)) {
                  if (isProjected) {
                    const u32 c3 = getValForMask(bbIdx, st.coord.id, 0x7u);
                    const u32 w = getValForMask(bbIdx, st.coord.id, 0x8u);
                    const u32 wVec3 = emitSplatFloat(bbIdx, w, 3u);
                    const u32 div3 = emitBinop(bbIdx, kBinopFDiv, c3, wVec3, true);
                    coordVec = emitInstr(bbIdx, kFuncInstShuffleVec, true,
                                         {div3, div3, b.constValueId(crsShuffleCache[2])},
                                         {true, true, true});
                    shadowRawRef = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                             {div3, b.constValueId(cTwoI32)}, {true, true});
                  } else {
                    coordVec = getValForMask(bbIdx, st.coord.id, 0x3u);
                    shadowRawRef = (origCoordLanes >= 3u) ? getValForMask(bbIdx, st.coord.id, 0x4u)
                                                          : b.constValueId(cZeroF32);
                  }
                } else {
                  coordVec = getValForMask(bbIdx, st.coord.id, needMask);
                  if (shaders::generated::shouldProjectTextureCoord(
                          st.kind == SampleKind::Project, st.projected,
                          tt == core::TextureType::Cube)) {
                    const u32 w = getValForMask(bbIdx, st.coord.id, 0x8u);
                    const u32 wVec = emitSplatFloat(bbIdx, w, static_cast<u8>(needLanes));
                    coordVec = emitBinop(bbIdx, kBinopFDiv, coordVec, wVec, true);
                  }
                }
                if (st.flip2D &&
                    (tt == core::TextureType::TwoD || tt == core::TextureType::Array2D)) {
                  const u32 oldY = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                             {coordVec, b.constValueId(cOneI32)}, {true, true});
                  const u32 flippedY =
                      emitBinop(bbIdx, kBinopSub, b.constValueId(cOneF32), oldY, true);
                  coordVec =
                      emitInstr(bbIdx, kFuncInstInsertElt, true,
                                {coordVec, flippedY, b.constValueId(cOneI32)}, {true, true, true});
                }
                if (st.kind == SampleKind::Fetch4 && tt == core::TextureType::TwoD) {
                  const u32 ofs = fetch4OfsVal[st.sampler.id];
                  const u32 gatherCoord = emitBinop(bbIdx, kBinopAdd, coordVec, ofs, true);
                  u32 callAgg = kInvalidId;
                  if (isDepth) {
                    const u32 fnIdx = requireIntrinsicFn("air.gather_depth_2d.v4f32");
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, b.constValueId(cOneI32), gatherCoord,
                                        b.constValueId(cTrueI1), b.constValueId(cZeroI32x2),
                                        b.constValueId(cZeroI32)});
                  } else {
                    const u32 fnIdx = requireIntrinsicFn("air.gather_texture_2d.v4f32");
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, gatherCoord, b.constValueId(cTrueI1),
                                        b.constValueId(cZeroI32x2), b.constValueId(cZeroI32),
                                        b.constValueId(cZeroI32)});
                  }
                  const u32 gathered =
                      emitInstr(bbIdx, kFuncInstExtractVal, true, {callAgg, 0u}, {true, false});
                  irValToLlvmVal[instIdx] = emitInstr(
                      bbIdx, kFuncInstShuffleVec, true,
                      {gathered, gathered, b.constValueId(cFetch4ZxywI32x4)}, {true, true, true});
                  return;
                }
                if (isShadowCompareSampler(sd)) {
                  const u32 ref =
                      emitCall(bbIdx, requireIntrinsicFn("air.saturate.f32"), true, {shadowRawRef});
                  // Metal depth2d::sample_compare has no gradient2d overload; Grad uses default LOD.
                  u32 args1 = b.constValueId(cZeroF32);
                  if ((st.kind == SampleKind::Lod || st.kind == SampleKind::Bias) &&
                      st.biasOrLod.has_value()) {
                    args1 = getValForMask(bbIdx, st.biasOrLod->id, 0x1u);
                  }
                  const u32 isLod =
                      b.constValueId((st.kind == SampleKind::Lod) ? cTrueI1 : cFalseI1);
                  const u32 fnIdx = requireIntrinsicFn("air.sample_compare_depth_2d.f32");
                  const u32 callAgg =
                      emitCall(bbIdx, fnIdx, true,
                               {texArg, smpArg, b.constValueId(cOneI32), coordVec, ref,
                                b.constValueId(cTrueI1), b.constValueId(cZeroI32x2), isLod, args1,
                                b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  const u32 rawTexel =
                      emitInstr(bbIdx, kFuncInstExtractVal, true, {callAgg, 0u}, {true, false});
                  irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, rawTexel, 4u);
                  return;
                }
                const std::string fnBase = std::string("air.sample_") + airTexSuffix(tt, isDepth);
                const std::string retSuffix = isDepth ? ".f32" : (isHalf ? ".v4f16" : ".v4f32");
                u32 callAgg = kInvalidId;
                if (st.kind == SampleKind::Grad) {
                  const u32 ddx = getValForMask(bbIdx, st.ddx->id, needMask);
                  const u32 ddy = getValForMask(bbIdx, st.ddy->id, needMask);
                  const u32 fnIdx = requireIntrinsicFn(fnBase + "_grad" + retSuffix);
                  if (tt == core::TextureType::Cube) {
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, coordVec, ddx, ddy,
                                        b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  } else if (isDepth) {
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, b.constValueId(cOneI32), coordVec, ddx, ddy,
                                        b.constValueId(cZeroF32), b.constValueId(cTrueI1),
                                        b.constValueId(cZeroI32x2), b.constValueId(cZeroI32)});
                  } else {
                    const u32 zeroOff =
                        b.constValueId(tt == core::TextureType::Volume ? cZeroI32x3 : cZeroI32x2);
                    callAgg =
                        emitCall(bbIdx, fnIdx, true,
                                 {texArg, smpArg, coordVec, ddx, ddy, b.constValueId(cZeroF32),
                                  b.constValueId(cTrueI1), zeroOff, b.constValueId(cZeroI32)});
                  }
                } else {
                  u32 args1 = b.constValueId(cZeroF32);
                  if (st.biasOrLod.has_value()) {
                    args1 = getValForMask(bbIdx, st.biasOrLod->id, 0x1u);
                  }
                  const u32 isLod =
                      b.constValueId((st.kind == SampleKind::Lod) ? cTrueI1 : cFalseI1);
                  const u32 fnIdx = requireIntrinsicFn(fnBase + retSuffix);
                  if (tt == core::TextureType::Cube) {
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, coordVec, isLod, args1,
                                        b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  } else if (isDepth) {
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, b.constValueId(cOneI32), coordVec,
                                        b.constValueId(cTrueI1), b.constValueId(cZeroI32x2), isLod,
                                        args1, b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  } else {
                    const u32 zeroOff =
                        b.constValueId(tt == core::TextureType::Volume ? cZeroI32x3 : cZeroI32x2);
                    callAgg =
                        emitCall(bbIdx, fnIdx, true,
                                 {texArg, smpArg, coordVec, b.constValueId(cTrueI1), zeroOff, isLod,
                                  args1, b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  }
                }
                const u32 rawTexel =
                    emitInstr(bbIdx, kFuncInstExtractVal, true, {callAgg, 0u}, {true, false});
                if (isDepth) {
                  irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, rawTexel, 4u);
                } else if (isHalf && inst.type.scalar != ScalarType::Float16) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstCast, true, {rawTexel, f32x4Ty, kCastFpExt},
                                {true, false, false});
                } else {
                  irValToLlvmVal[instIdx] = rawTexel;
                }
              },
              [&](const Discard& d) {
                if (!d.condition.has_value()) {
                  (void)emitCall(bbIdx, requireIntrinsicFn("air.discard_fragment"), false, {});
                }
              },
              [&](const StoreOutput& so) {
                const auto outScalar = mod.outputs[so.output.id].type.scalar;
                const u32 valAbs =
                    (outScalar == ScalarType::Float16)
                        ? getValAsF16(bbIdx, so.value.id)
                        : (outScalar == ScalarType::Float32 ? getValAsF32(bbIdx, so.value.id)
                                                            : irValToLlvmVal[so.value.id]);
                const u32 fieldIdx = outFieldIndex[so.output.id];
                outAggVal = emitInstr(bbIdx, kFuncInstInsertVal, true,
                                      {outAggVal, valAbs, fieldIdx}, {true, true, false});
              },
              [&](const Phi&) {
                LlvmInstrRecord rec;
                rec.isPhi = true;
                rec.producesValue = true;
                rec.resultValueId = nextInstValId++;
                rec.phiTypeId = irTy;
                irValToLlvmVal[instIdx] = rec.resultValueId;
                deferredPhis.push_back({bbIdx, fnBlocks[bbIdx].size(), instIdx});
                fnBlocks[bbIdx].push_back(std::move(rec));
              },
              [&](const auto&) {},
          },
          inst.payload);
    }

    // Emit block terminator.
    std::visit(
        Overloaded{
            [&](const Return&) {
              if (extraVsPosField != kInvalidId) {
                outAggVal = emitInstr(bbIdx, kFuncInstInsertVal, true,
                                      {outAggVal, b.constValueId(cPosInitF32x4), extraVsPosField},
                                      {true, true, false});
              }
              if (extraFsColorField != kInvalidId) {
                outAggVal = emitInstr(bbIdx, kFuncInstInsertVal, true,
                                      {outAggVal, b.constValueId(cZeroF32x4), extraFsColorField},
                                      {true, true, false});
              }
              (void)emitInstr(bbIdx, kFuncInstRet, false, {outAggVal}, {true});
            },
            [&](const Branch& br) {
              (void)emitInstr(bbIdx, kFuncInstBr, false, {bbToEmitIdx[br.target.id]}, {false});
            },
            [&](const CondBranch& cbr) {
              (void)emitInstr(bbIdx, kFuncInstBr, false,
                              {bbToEmitIdx[cbr.thenBlock.id], bbToEmitIdx[cbr.elseBlock.id],
                               irValToLlvmVal[cbr.cond.id]},
                              {false, false, true});
            },
        },
        bb.terminator);
  }
}

}  // namespace dxmt9::air::detail
