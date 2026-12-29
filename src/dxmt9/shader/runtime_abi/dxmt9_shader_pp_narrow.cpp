// @formal-binding: domain=shader lean=Dxmt9Semantics.PpNarrowPolicySemantics
// @formal-binding: domain=shader lean=Dxmt9MslValidator.PpNarrowValidator
#include "shader/runtime_abi/dxmt9_shader_pp_narrow.hpp"

#include "config/config.hpp"
#include "shader/generated/dxmt9_pp_narrow_tables.generated.hpp"
#include "shader/ir/dxmt9_shader_ir_trace.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstddef>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace dxmt9::ir {
namespace {

using ::dxmt9::util::Overloaded;

static_assert(static_cast<std::uint32_t>(UnaryKind::Neg) == 0u);
static_assert(static_cast<std::uint32_t>(UnaryKind::Rcp) == 2u);
static_assert(static_cast<std::uint32_t>(UnaryKind::Saturate) == 13u);
static_assert(static_cast<std::uint32_t>(UnaryKind::CastF32ToF16) == 17u);
static_assert(static_cast<std::uint32_t>(UnaryKind::IntToFloat) == 20u);
static_assert(static_cast<std::uint32_t>(UnaryKind::Not) == 21u);
static_assert(static_cast<std::uint32_t>(BinaryKind::Add) == 0u);
static_assert(static_cast<std::uint32_t>(BinaryKind::Div) == 3u);
static_assert(static_cast<std::uint32_t>(BinaryKind::Pow) == 6u);
static_assert(static_cast<std::uint32_t>(BinaryKind::Slt) == 7u);
static_assert(static_cast<std::uint32_t>(BinaryKind::Eq) == 9u);
static_assert(static_cast<std::uint32_t>(BinaryKind::Le) == 14u);
static_assert(static_cast<std::uint32_t>(BinaryKind::Dp2) == 15u);
static_assert(static_cast<std::uint32_t>(BinaryKind::Crs) == 18u);
static_assert(static_cast<std::uint32_t>(TernaryKind::Mad) == 0u);
static_assert(static_cast<std::uint32_t>(TernaryKind::Dp2Add) == 4u);
static_assert(static_cast<std::uint32_t>(TernaryKind::Select) == 5u);

bool parseEnvBoolDefaultTrue(const char* name) noexcept {
  const auto val = util::getenvOptionalString(name);
  if (!val || val->empty()) return true;
  std::string lower;
  lower.reserve(val->size());
  for (unsigned char c : *val) {
    lower.push_back(static_cast<char>(std::tolower(c)));
  }
  return !(lower == "0" || lower == "false" || lower == "off" || lower == "no");
}

bool isCmpBinary(BinaryKind op) noexcept {
  return generated::ppIsCmpBinaryOrd(static_cast<std::uint32_t>(op));
}

bool isFp16SafeUnary(UnaryKind op) noexcept {
  return generated::ppIsFp16SafeUnaryOrd(static_cast<std::uint32_t>(op));
}

bool isFp16SafeBinary(BinaryKind op) noexcept {
  return generated::ppIsFp16SafeBinaryOrd(static_cast<std::uint32_t>(op));
}

bool isFp16SafeTernary(TernaryKind op) noexcept {
  return generated::ppIsFp16SafeTernaryOrd(static_cast<std::uint32_t>(op));
}

bool isPrecisionHazardUnary(UnaryKind op) noexcept {
  return generated::ppIsPrecisionHazardUnaryOrd(static_cast<std::uint32_t>(op));
}

bool isPrecisionHazardBinary(BinaryKind op) noexcept {
  return generated::ppIsPrecisionHazardBinaryOrd(static_cast<std::uint32_t>(op));
}

bool isUnboundedProducer(const InstPayload& payload) noexcept {
  if (const auto* u = std::get_if<UnaryOp>(&payload)) {
    return generated::ppIsUnboundedUnaryOrd(static_cast<std::uint32_t>(u->op));
  }
  if (const auto* b = std::get_if<BinaryOp>(&payload)) {
    return generated::ppIsUnboundedBinaryOrd(static_cast<std::uint32_t>(b->op));
  }
  return false;
}

bool isRangeClampBarrier(const InstPayload& payload) noexcept {
  if (const auto* u = std::get_if<UnaryOp>(&payload)) {
    return generated::ppIsRangeClampUnaryOrd(static_cast<std::uint32_t>(u->op));
  }
  if (const auto* b = std::get_if<BinaryOp>(&payload)) {
    return generated::ppIsRangeClampBinaryOrd(static_cast<std::uint32_t>(b->op));
  }
  return false;
}

bool isSampleHalfEligible(const IrModule& mod, const SampleTex& st) noexcept {
  if (!mod.abiContract.has_value() || !st.sampler.valid() || st.sampler.id >= mod.samplers.size()) {
    return false;
  }
  const auto& abi = *mod.abiContract;
  const auto& sd = mod.samplers[st.sampler.id];
  const u32 stage = sd.index;
  const bool hasFusedTile = abi.findFusedTileInputIndex(stage) >= 0;
  const bool isHalfSafe = mod.stage == d3d9bc::D3DShaderStage::Pixel && stage < 16u &&
                          ((abi.halfSampleSafeMask & (1u << stage)) != 0u);
  const bool isDepth = stage < 16u && ((abi.sampledDepthUsedMask & (1u << stage)) != 0u);
  const bool isShadow = stage < 16u && ((abi.shadowCompareUsedMask & (1u << stage)) != 0u);
  const bool isFetch4TwoD =
      st.kind == SampleKind::Fetch4 && sd.textureType == core::TextureType::TwoD;
  return generated::ppSampleHalfEligible(hasFusedTile, isHalfSafe, isDepth, isShadow, isFetch4TwoD);
}

bool isExactHalfConst(const IrInstruction& inst) noexcept {
  if (const auto* cf = std::get_if<ConstFloat>(&inst.payload)) {
    return isExactHalfFloat(cf->value);
  }
  if (const auto* cf4 = std::get_if<ConstFloat4>(&inst.payload)) {
    for (u32 k = 0u; k < 4u; ++k) {
      if (!isExactHalfFloat(cf4->value[k])) return false;
    }
    return true;
  }
  return false;
}

bool isConstFloatInst(const IrInstruction& inst) noexcept {
  return std::holds_alternative<ConstFloat>(inst.payload) ||
         std::holds_alternative<ConstFloat4>(inst.payload);
}

bool isAluClusterOp(const IrInstruction& inst) noexcept {
  return std::visit(Overloaded{
                        [](const UnaryOp& u) { return isFp16SafeUnary(u.op); },
                        [](const BinaryOp& b) { return isFp16SafeBinary(b.op); },
                        [](const TernaryOp& t) { return isFp16SafeTernary(t.op); },
                        [](const auto&) { return false; },
                    },
                    inst.payload);
}

template <typename Fn>
void forEachPayloadOperand(const InstPayload& payload, Fn&& fn) {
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

// Mirrors `Dxmt9MslValidator.computePpHazardMask` exactly.
std::vector<u8> computeHazardMask(const IrModule& mod) {
  const size_t n = mod.instructions.size();
  std::vector<u8> hazardLanes(n, 0u);
  std::vector<u32> worklist;
  auto mark = [&](ValueId v, u8 laneMask = 0xfu) {
    const u8 m4 = static_cast<u8>(laneMask & 0xfu);
    if (m4 != 0u && v.valid() && v.id < n) {
      const u8 next = static_cast<u8>(hazardLanes[v.id] | m4);
      if (next != hazardLanes[v.id]) {
        hazardLanes[v.id] = next;
        worklist.push_back(v.id);
      }
    }
  };
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    std::visit(Overloaded{
                   [&](const SampleTex& st) {
                     mark(st.coord);
                     if (st.biasOrLod) mark(*st.biasOrLod);
                     if (st.ddx) mark(*st.ddx);
                     if (st.ddy) mark(*st.ddy);
                     if (st.ps1BumpDelta) mark(*st.ps1BumpDelta);
                   },
                   [&](const StoreOutput& so) {
                     if (so.output.valid() && so.output.id < mod.outputs.size() &&
                         mod.outputs[so.output.id].semantic == OutputSemantic::Depth) {
                       mark(so.value);
                     }
                   },
                   [&](const Discard& d) {
                     if (d.condition) mark(*d.condition);
                   },
                   [&](const LoadScratch& ls) { mark(ls.index); },
                   [&](const StoreScratch& ss) {
                     mark(ss.index);
                     mark(ss.value);
                   },
                   [&](const LoadConstFloat& lcf) {
                     if (lcf.relAddr) mark(*lcf.relAddr);
                   },
                   [&](const UnaryOp& u) {
                     if (isPrecisionHazardUnary(u.op)) mark(u.src);
                   },
                   [&](const BinaryOp& b) {
                     if (isPrecisionHazardBinary(b.op)) {
                       mark(b.lhs);
                       mark(b.rhs);
                     }
                   },
                   [](const auto&) {},
               },
               inst.payload);
  }
  for (const auto& bb : mod.blocks) {
    if (const auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
      mark(cbr->cond);
    }
  }
  // Lane-aware transitive backward closure over live instructions.
  // Mirrors `Dxmt9MslValidator.ppBackPropOperands` exactly.
  while (!worklist.empty()) {
    const u32 id = worklist.back();
    worklist.pop_back();
    const auto& inst = mod.instructions[id];
    const u8 m4 = static_cast<u8>(hazardLanes[id] & 0xfu);
    if (inst.dead || m4 == 0u) continue;
    std::visit(
        Overloaded{
            [&](const ExtractLane& ex) {
              mark(ex.src, generated::ppExtractLaneBackpropMask(m4, ex.lane));
            },
            [&](const ConstructVec& cv) {
              for (u8 k = 0u; k < cv.count && k < 4u; ++k) {
                if ((m4 & (1u << k)) != 0u) {
                  mark(cv.elems[k], 0x1u);
                }
              }
            },
            [&](const WriteMaskMerge& wm) {
              mark(wm.base, generated::ppWriteMaskMergeBackpropBase(m4, wm.mask));
              mark(wm.value, generated::ppWriteMaskMergeBackpropVal(m4, wm.mask));
            },
            [&](const Swizzle& sw) {
              mark(sw.src, generated::ppSwizzleBackpropMask(m4, sw.lanes[0], sw.lanes[1],
                                                            sw.lanes[2], sw.lanes[3], sw.outLanes));
            },
            [&](const UnaryOp& u) {
              mark(u.src, generated::ppUnaryBackpropMask(static_cast<std::uint32_t>(u.op), m4));
            },
            [&](const BinaryOp& b) {
              const u8 lm = generated::ppBinaryBackpropMask(static_cast<std::uint32_t>(b.op), m4);
              mark(b.lhs, lm);
              mark(b.rhs, lm);
            },
            [&](const TernaryOp& t) {
              const auto ms =
                  generated::ppTernaryBackpropMasks(static_cast<std::uint32_t>(t.op), m4);
              mark(t.a, ms.aMask);
              mark(t.b, ms.bMask);
              mark(t.c, ms.cMask);
            },
            [&](const Phi& p) {
              for (const auto& [bb, v] : p.incoming) {
                (void)bb;
                mark(v, m4);
              }
            },
            [&](const auto& other) {
              forEachPayloadOperand(other, [&](ValueId op) { mark(op, 0xfu); });
            },
        },
        inst.payload);
  }
  // Forward unbounded-magnitude closure from rcp/rsq/exp2/exp/div/pow stopped
  // at range-clamping barriers (saturate/slt/sge).
  std::vector<u8> unbounded(n, 0u);
  for (u32 i = 0u; i < n; ++i) {
    if (!mod.instructions[i].dead && isUnboundedProducer(mod.instructions[i].payload)) {
      unbounded[i] = 1u;
    }
  }
  bool changed = true;
  while (changed) {
    changed = false;
    for (u32 i = 0u; i < n; ++i) {
      const auto& inst = mod.instructions[i];
      if (inst.dead || unbounded[i] != 0u || isRangeClampBarrier(inst.payload)) {
        continue;
      }
      bool readsUnbounded = false;
      forEachPayloadOperand(inst.payload, [&](ValueId op) {
        if (op.valid() && op.id < n && unbounded[op.id] != 0u) {
          readsUnbounded = true;
        }
      });
      if (readsUnbounded) {
        unbounded[i] = 1u;
        changed = true;
      }
    }
  }
  std::vector<u8> hazard(n, 0u);
  for (u32 i = 0u; i < n; ++i) {
    if (hazardLanes[i] != 0u || unbounded[i] != 0u) {
      hazard[i] = 1u;
    }
  }
  return hazard;
}

bool isCandidateAllowed(const IrModule& mod, const std::vector<u8>& hazard,
                        const std::vector<u8>& ppHints, u32 i) noexcept {
  const auto& inst = mod.instructions[i];
  if (inst.dead || inst.type.scalar != ScalarType::Float32 || hazard[i] != 0u) {
    return false;
  }
  if (isConstFloatInst(inst)) {
    return isExactHalfConst(inst);
  }
  if (ppHints[i] == 0u) return false;
  return std::visit(Overloaded{
                        [](const UnaryOp& u) { return isFp16SafeUnary(u.op); },
                        [](const BinaryOp& b) { return isFp16SafeBinary(b.op); },
                        [](const TernaryOp& t) { return isFp16SafeTernary(t.op); },
                        [](const Swizzle&) { return true; },
                        [](const ExtractLane&) { return true; },
                        [](const ConstructVec&) { return true; },
                        [](const WriteMaskMerge&) { return true; },
                        [](const Phi&) { return true; },
                        [&](const SampleTex& st) { return isSampleHalfEligible(mod, st); },
                        [](const auto&) { return false; },
                    },
                    inst.payload);
}

struct UnionFind {
  std::vector<u32> parent;
  explicit UnionFind(size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), 0u); }
  u32 find(u32 x) noexcept {
    while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
    }
    return x;
  }
  void unite(u32 a, u32 b) noexcept {
    a = find(a);
    b = find(b);
    if (a != b) parent[b] = a;
  }
};

std::string serializePpTraceV1(bool fastMath, const IrModule& preIr, const IrModule& postIr,
                               const std::vector<u8>& ppHints, const std::vector<u8>& narrowedPre,
                               const std::vector<std::optional<u32>>& postToPreVal) {
  std::ostringstream os;
  os << "PP_TRACE_V1\n";
  os << "MODE " << (fastMath ? "fastMath" : "strict") << '\n';
  os << "PRE_IR\n";
  serializeIrModuleToTrace(os, preIr, /*postAbi=*/true);
  os << "POST_IR\n";
  serializeIrModuleToTrace(os, postIr, /*postAbi=*/true);
  os << "PP_WITNESS\n";
  os << "PP_HINTS " << ppHints.size();
  for (u8 h : ppHints) {
    os << ' ' << (h != 0u ? 1u : 0u);
  }
  os << '\n';
  os << "NARROWED_PRE " << narrowedPre.size();
  for (u8 n : narrowedPre) {
    os << ' ' << (n != 0u ? 1u : 0u);
  }
  os << '\n';
  os << "POST_TO_PRE_VAL " << postToPreVal.size();
  for (const auto& p : postToPreVal) {
    if (p.has_value()) {
      os << ' ' << *p;
    } else {
      os << " -";
    }
  }
  os << '\n';
  os << "END_PP_WITNESS\n";
  return os.str();
}

void emitIdentityTrace(const IrModule& mod, bool fastMath, const std::vector<u8>& ppHints,
                       PpTranslationTrace* outTrace) {
  if (!outTrace) return;
  const size_t n = mod.instructions.size();
  std::vector<u8> narrowedPre(n, 0u);
  std::vector<std::optional<u32>> postToPreVal(n);
  for (size_t i = 0u; i < n; ++i) {
    postToPreVal[i] = static_cast<u32>(i);
  }
  outTrace->fastMath = fastMath;
  outTrace->ppTraceV1Text =
      serializePpTraceV1(fastMath, mod, mod, ppHints, narrowedPre, postToPreVal);
}

}  // namespace

bool partialPrecisionFp16Enabled() noexcept {
  static const bool kEnabled = parseEnvBoolDefaultTrue("DXMT9_PP_FP16");
  return kEnabled;
}

PpNarrowResult narrowPartialPrecisionFp16(IrModule& mod, bool enabled, bool fastMath,
                                          PpTranslationTrace* outTrace) {
  const size_t preN = mod.instructions.size();
  std::vector<u8> ppHints(preN, 0u);
  for (size_t i = 0u; i < preN; ++i) {
    if (mod.instructions[i].precision == PrecisionHint::Partial) {
      ppHints[i] = 1u;
    }
  }

  if (!enabled || !fastMath || preN == 0u) {
    emitIdentityTrace(mod, fastMath, ppHints, outTrace);
    return {};
  }

  const std::vector<u8> hazard = computeHazardMask(mod);
  std::vector<u8> candidate(preN, 0u);
  std::vector<u8> isConstCand(preN, 0u);
  bool anyNonConstCand = false;
  for (u32 i = 0u; i < preN; ++i) {
    if (isCandidateAllowed(mod, hazard, ppHints, i)) {
      candidate[i] = 1u;
      if (isConstFloatInst(mod.instructions[i])) {
        isConstCand[i] = 1u;
      } else {
        anyNonConstCand = true;
      }
    }
  }
  if (!anyNonConstCand) {
    emitIdentityTrace(mod, fastMath, ppHints, outTrace);
    return {};
  }

  // Build connected components over non-constant candidates using def-use
  // edges (plus same-comparison operand edges for `Eq..Le` zero-cast pairing).
  UnionFind uf(preN);
  for (u32 i = 0u; i < preN; ++i) {
    const auto& inst = mod.instructions[i];
    if (inst.dead) continue;
    if (candidate[i] != 0u && isConstCand[i] == 0u) {
      forEachPayloadOperand(inst.payload, [&](ValueId op) {
        if (op.valid() && op.id < preN && candidate[op.id] != 0u && isConstCand[op.id] == 0u) {
          uf.unite(i, op.id);
        }
      });
    } else if (const auto* bin = std::get_if<BinaryOp>(&inst.payload);
               bin != nullptr && isCmpBinary(bin->op)) {
      if (bin->lhs.valid() && bin->lhs.id < preN && bin->rhs.valid() && bin->rhs.id < preN &&
          candidate[bin->lhs.id] != 0u && isConstCand[bin->lhs.id] == 0u &&
          candidate[bin->rhs.id] != 0u && isConstCand[bin->rhs.id] == 0u) {
        uf.unite(bin->lhs.id, bin->rhs.id);
      }
    }
  }

  // Profit model per component with monotone fixed-point pruning: keep cluster
  // iff `aluOps >= 2 && aluOps >= boundaryCasts`. An eligible exact-f16 constant
  // adds 0 incoming casts only when every live use belongs to an accepted
  // cluster; shared constants (`constHasWideUse != 0`) stay FP32 and charge
  // incoming boundary casts to every consuming cluster.
  std::vector<u32> compAlu(preN, 0u);
  std::vector<u8> clusterAccepted(preN, 0u);
  for (u32 i = 0u; i < preN; ++i) {
    const auto& inst = mod.instructions[i];
    if (!inst.dead && candidate[i] != 0u && isConstCand[i] == 0u && isAluClusterOp(inst)) {
      ++compAlu[uf.find(i)];
    }
  }
  for (u32 i = 0u; i < preN; ++i) {
    if (candidate[i] != 0u && isConstCand[i] == 0u) {
      const u32 root = uf.find(i);
      if (compAlu[root] >= 2u) {
        clusterAccepted[root] = 1u;
      }
    }
  }
  auto isAcceptedNonConst = [&](u32 id) noexcept {
    return id < preN && candidate[id] != 0u && isConstCand[id] == 0u &&
           clusterAccepted[uf.find(id)] != 0u;
  };

  // Precompute all live Float32 exact-f16 constants (including shared or
  // hazard-referenced ones) so `_pp` consumers can clone zero-cost `Float16`
  // literals instead of emitting runtime `CastF32ToF16`.
  std::vector<u8> isExactHalfConstPre(preN, 0u);
  for (u32 i = 0u; i < preN; ++i) {
    const auto& inst = mod.instructions[i];
    if (!inst.dead && inst.type.scalar == ScalarType::Float32 && isExactHalfConst(inst)) {
      isExactHalfConstPre[i] = 1u;
    }
  }

  std::vector<u8> constHasLiveUse(preN, 0u);
  std::vector<u8> constHasWideUse(preN, 0u);
  auto constNarrowable = [&](u32 id) noexcept {
    return id < preN && isConstCand[id] != 0u && constHasLiveUse[id] != 0u &&
           constHasWideUse[id] == 0u;
  };

  std::vector<u32> compCasts(preN, 0u);
  std::unordered_set<u64> seenIncomingCasts;
  std::unordered_set<u64> seenOutgoingCasts;
  auto addIncomingCast = [&](u32 root, u32 opId) {
    const u64 key = (static_cast<u64>(root) << 32u) | static_cast<u64>(opId);
    if (seenIncomingCasts.insert(key).second) {
      ++compCasts[root];
    }
  };
  auto addOutgoingCast = [&](u32 root, u32 opId) {
    const u64 key = (static_cast<u64>(root) << 32u) | static_cast<u64>(opId);
    if (seenOutgoingCasts.insert(key).second) {
      ++compCasts[root];
    }
  };

  bool pruned = true;
  while (pruned) {
    std::fill(constHasLiveUse.begin(), constHasLiveUse.end(), 0u);
    std::fill(constHasWideUse.begin(), constHasWideUse.end(), 0u);
    for (u32 i = 0u; i < preN; ++i) {
      const auto& inst = mod.instructions[i];
      if (inst.dead) continue;
      forEachPayloadOperand(inst.payload, [&](ValueId op) {
        if (op.valid() && op.id < preN && isConstCand[op.id] != 0u) {
          constHasLiveUse[op.id] = 1u;
          if (!isAcceptedNonConst(i)) {
            constHasWideUse[op.id] = 1u;
          }
        }
      });
    }
    for (const auto& bb : mod.blocks) {
      if (const auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
        if (cbr->cond.valid() && cbr->cond.id < preN && isConstCand[cbr->cond.id] != 0u) {
          constHasLiveUse[cbr->cond.id] = 1u;
          constHasWideUse[cbr->cond.id] = 1u;
        }
      }
    }

    std::fill(compCasts.begin(), compCasts.end(), 0u);
    seenIncomingCasts.clear();
    seenOutgoingCasts.clear();
    for (u32 i = 0u; i < preN; ++i) {
      const auto& inst = mod.instructions[i];
      if (inst.dead) continue;
      if (isAcceptedNonConst(i)) {
        const u32 root = uf.find(i);
        // Half-sample `SampleTex` candidates keep coord/bias/grad/bump in FP32
        // with zero boundary casts; skip operand-cast penalties for them.
        if (std::holds_alternative<SampleTex>(inst.payload)) {
          continue;
        }
        // Check operand edges entering this accepted cluster from outside.
        const bool isSelect = std::holds_alternative<TernaryOp>(inst.payload) &&
                              std::get<TernaryOp>(inst.payload).op == TernaryKind::Select;
        size_t opIdx = 0u;
        forEachPayloadOperand(inst.payload, [&](ValueId op) {
          const bool isCond = isSelect && opIdx == 0u;
          ++opIdx;
          if (isCond || !op.valid() || op.id >= preN) return;
          const auto& defInst = mod.instructions[op.id];
          if (defInst.type.scalar != ScalarType::Float32) return;
          const bool haveIsF16 = isAcceptedNonConst(op.id) || constNarrowable(op.id);
          const auto action = generated::ppResolveBoundaryAction(haveIsF16, /*wantIsF16=*/true,
                                                                 isExactHalfConstPre[op.id] != 0u);
          if (generated::ppBoundaryActionInsertsCast(action)) {
            addIncomingCast(root, op.id);
          }
        });
      } else {
        auto needsCastToF32 = [](bool srcIsF16) noexcept {
          return generated::ppBoundaryActionInsertsCast(
              generated::ppResolveBoundaryAction(srcIsF16, /*wantIsF16=*/false,
                                                 /*isExactF16Const=*/false));
        };
        // Check edges leaving an accepted cluster into a non-accepted user.
        if (const auto* bin = std::get_if<BinaryOp>(&inst.payload);
            bin != nullptr && isCmpBinary(bin->op)) {
          const bool lAcc = bin->lhs.valid() && isAcceptedNonConst(bin->lhs.id);
          const bool rAcc = bin->rhs.valid() && isAcceptedNonConst(bin->rhs.id);
          if (lAcc && rAcc) {
            // Both narrowed -> 0 boundary casts.
            continue;
          }
          if (needsCastToF32(lAcc)) addOutgoingCast(uf.find(bin->lhs.id), bin->lhs.id);
          if (needsCastToF32(rAcc)) addOutgoingCast(uf.find(bin->rhs.id), bin->rhs.id);
          continue;
        }
        if (const auto* so = std::get_if<StoreOutput>(&inst.payload);
            so != nullptr && so->output.valid() && so->output.id < mod.outputs.size() &&
            mod.outputs[so->output.id].type.scalar == ScalarType::Float16) {
          continue;
        }
        if (const auto* u = std::get_if<UnaryOp>(&inst.payload);
            u != nullptr && u->src.valid() &&
            generated::ppCanElidePreCastF32ToF16(u->op == UnaryKind::CastF32ToF16,
                                                 isAcceptedNonConst(u->src.id))) {
          continue;
        }
        forEachPayloadOperand(inst.payload, [&](ValueId op) {
          if (op.valid() && op.id < preN && needsCastToF32(isAcceptedNonConst(op.id))) {
            addOutgoingCast(uf.find(op.id), op.id);
          }
        });
      }
    }
    for (const auto& bb : mod.blocks) {
      if (const auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
        const bool condIsF16 = cbr->cond.valid() && isAcceptedNonConst(cbr->cond.id);
        if (generated::ppBoundaryActionInsertsCast(
                generated::ppResolveBoundaryAction(condIsF16, /*wantIsF16=*/false,
                                                   /*isExactF16Const=*/false))) {
          addOutgoingCast(uf.find(cbr->cond.id), cbr->cond.id);
        }
      }
    }

    pruned = false;
    for (u32 r = 0u; r < preN; ++r) {
      if (clusterAccepted[r] != 0u && compAlu[r] < compCasts[r]) {
        clusterAccepted[r] = 0u;
        pruned = true;
      }
    }
  }

  std::vector<u8> narrowedPre(preN, 0u);
  u32 narrowedCount = 0u;
  for (u32 i = 0u; i < preN; ++i) {
    if (isAcceptedNonConst(i) || constNarrowable(i)) {
      narrowedPre[i] = 1u;
      ++narrowedCount;
    }
  }
  if (narrowedCount == 0u) {
    emitIdentityTrace(mod, fastMath, ppHints, outTrace);
    return {};
  }

  // Save pre-IR snapshot for both PP_TRACE_V1 and fail-closed rollback on verifyIr failure.
  IrModule preIr = mod;

  // Locate each pre-IR instruction's defining block (and check it exists).
  std::vector<u32> defBlock(preN, UINT32_MAX);
  for (u32 b = 0u; b < mod.blocks.size(); ++b) {
    for (u32 instIdx : mod.blocks[b].instIndices) {
      if (instIdx < preN) {
        defBlock[instIdx] = b;
      }
    }
  }

  // Track blocks covered by structuredBody so boundary casts are never placed in an unemitted block.
  std::vector<u8> structuredCovered(mod.blocks.size(), 0u);
  auto markStructuredCovered = [&](auto& self, const std::vector<StructuredNode>& nodes) -> void {
    for (const auto& node : nodes) {
      std::visit(Overloaded{
                     [&](const BlockNode& bn) {
                       if (bn.block.valid() && bn.block.id < structuredCovered.size()) {
                         structuredCovered[bn.block.id] = 1u;
                       }
                     },
                     [&](const IfNode& ifn) {
                       self(self, ifn.thenBody);
                       self(self, ifn.elseBody);
                     },
                     [&](const LoopNode& ln) {
                       if (ln.header.valid() && ln.header.id < structuredCovered.size()) {
                         structuredCovered[ln.header.id] = 1u;
                       }
                       self(self, ln.body);
                     },
                     [&](const CallNode& cn) { self(self, cn.body); },
                     [&](const BreakNode&) {},
                     [&](const CallRetNode&) {},
                     [&](const ReturnNode&) {},
                 },
                 node);
    }
  };
  markStructuredCovered(markStructuredCovered, mod.structuredBody);

  // Change narrowed instruction types from Float32 -> Float16.
  for (u32 i = 0u; i < preN; ++i) {
    if (narrowedPre[i] != 0u) {
      mod.instructions[i].type.scalar = ScalarType::Float16;
    }
  }

  // Elide redundant pre-existing `CastF32ToF16` whose source is now `Float16`.
  std::vector<u8> elidedCast(preN, 0u);
  for (u32 i = 0u; i < preN; ++i) {
    auto& inst = mod.instructions[i];
    if (inst.dead) continue;
    if (const auto* u = std::get_if<UnaryOp>(&inst.payload);
        u != nullptr && u->src.valid() && u->src.id < preN &&
        generated::ppCanElidePreCastF32ToF16(u->op == UnaryKind::CastF32ToF16,
                                             narrowedPre[u->src.id] != 0u)) {
      elidedCast[i] = 1u;
      inst.dead = true;
    }
  }
  auto resolveElided = [&](ValueId v) noexcept -> ValueId {
    if (v.valid() && v.id < preN && elidedCast[v.id] != 0u) {
      return std::get<UnaryOp>(preIr.instructions[v.id].payload).src;
    }
    return v;
  };

  // Memoized boundary casts keyed by original `preId` (never chained).
  // Newly created casts are staged in `newCasts` so `mod.instructions` never
  // reallocates while the rewrite loop holds references into `inst.payload`.
  std::vector<u32> castToF16(preN, UINT32_MAX);
  std::vector<u32> castToF32(preN, UINT32_MAX);
  std::vector<IrInstruction> newCasts;
  std::vector<std::optional<u32>> postToPreVal(preN);
  for (u32 i = 0u; i < preN; ++i) {
    postToPreVal[i] = i;
  }
  // Pending casts to insert right after each pre-IR instruction (or after
  // leading Phis of the defining block when the def itself is a Phi).
  std::vector<std::vector<u32>> castsAfterInst(preN);
  std::vector<std::vector<u32>> castsAfterBlockPhis(mod.blocks.size());
  u32 insertedCasts = 0u;
  bool placementError = false;

  auto getOrMakeCast = [&](ValueId origId, ScalarType wantScalar) -> ValueId {
    if (!origId.valid() || origId.id >= preN) return origId;
    const ScalarType haveScalar = mod.instructions[origId.id].type.scalar;
    if ((haveScalar != ScalarType::Float16 && haveScalar != ScalarType::Float32) ||
        (wantScalar != ScalarType::Float16 && wantScalar != ScalarType::Float32)) {
      return origId;
    }
    const auto action = generated::ppResolveBoundaryAction(haveScalar == ScalarType::Float16,
                                                           wantScalar == ScalarType::Float16,
                                                           isExactHalfConstPre[origId.id] != 0u);
    const u8 lanes = mod.instructions[origId.id].type.lanes;
    switch (action) {
      case generated::PpBoundaryAction::Keep:
        return origId;
      case generated::PpBoundaryAction::CloneExactF16Literal: {
        if (castToF16[origId.id] != UINT32_MAX) return ValueId{castToF16[origId.id]};
        const u32 b = defBlock[origId.id];
        if (b >= mod.blocks.size() || structuredCovered[b] == 0u) {
          placementError = true;
          return origId;
        }
        const u32 cid = static_cast<u32>(preN + newCasts.size());
        IrInstruction castInst{};
        castInst.result = ValueId{cid};
        castInst.type = ValueType::f16Ty(lanes);
        castInst.precision = PrecisionHint::Partial;
        castInst.payload = preIr.instructions[origId.id].payload;
        newCasts.push_back(std::move(castInst));
        postToPreVal.push_back(std::nullopt);
        castToF16[origId.id] = cid;
        castsAfterInst[origId.id].push_back(cid);
        return ValueId{cid};
      }
      case generated::PpBoundaryAction::InsertCastF32ToF16: {
        if (castToF16[origId.id] != UINT32_MAX) return ValueId{castToF16[origId.id]};
        const u32 b = defBlock[origId.id];
        if (b >= mod.blocks.size() || structuredCovered[b] == 0u) {
          placementError = true;
          return origId;
        }
        const u32 cid = static_cast<u32>(preN + newCasts.size());
        IrInstruction castInst{};
        castInst.result = ValueId{cid};
        castInst.type = ValueType::f16Ty(lanes);
        castInst.precision = PrecisionHint::Partial;
        castInst.payload = UnaryOp{UnaryKind::CastF32ToF16, origId};
        newCasts.push_back(std::move(castInst));
        postToPreVal.push_back(std::nullopt);
        castToF16[origId.id] = cid;
        if (std::holds_alternative<Phi>(mod.instructions[origId.id].payload)) {
          castsAfterBlockPhis[b].push_back(cid);
        } else {
          castsAfterInst[origId.id].push_back(cid);
        }
        ++insertedCasts;
        return ValueId{cid};
      }
      case generated::PpBoundaryAction::InsertCastF16ToF32: {
        if (castToF32[origId.id] != UINT32_MAX) return ValueId{castToF32[origId.id]};
        const u32 b = defBlock[origId.id];
        if (b >= mod.blocks.size() || structuredCovered[b] == 0u) {
          placementError = true;
          return origId;
        }
        const u32 cid = static_cast<u32>(preN + newCasts.size());
        IrInstruction castInst{};
        castInst.result = ValueId{cid};
        castInst.type = ValueType::f32Ty(lanes);
        castInst.precision = PrecisionHint::Full;
        castInst.payload = UnaryOp{UnaryKind::CastF16ToF32, origId};
        newCasts.push_back(std::move(castInst));
        postToPreVal.push_back(std::nullopt);
        castToF32[origId.id] = cid;
        if (std::holds_alternative<Phi>(mod.instructions[origId.id].payload)) {
          castsAfterBlockPhis[b].push_back(cid);
        } else {
          castsAfterInst[origId.id].push_back(cid);
        }
        ++insertedCasts;
        return ValueId{cid};
      }
    }
    return origId;
  };

  // Rewrite operands of pre-IR live instructions to match scalar contracts.
  for (u32 i = 0u; i < preN; ++i) {
    auto& inst = mod.instructions[i];
    if (inst.dead) continue;
    const ScalarType selfScalar = inst.type.scalar;
    std::visit(Overloaded{
                   [&](UnaryOp& u) {
                     u.src = resolveElided(u.src);
                     if (u.op == UnaryKind::CastF32ToF16) {
                       u.src = getOrMakeCast(u.src, ScalarType::Float32);
                     } else if (isFp16SafeUnary(u.op)) {
                       u.src = getOrMakeCast(u.src, selfScalar);
                     } else if (u.op != UnaryKind::CastF16ToF32 &&
                                mod.instructions[u.src.id].type.isFloat()) {
                       u.src = getOrMakeCast(u.src, ScalarType::Float32);
                     }
                   },
                   [&](BinaryOp& b) {
                     b.lhs = resolveElided(b.lhs);
                     b.rhs = resolveElided(b.rhs);
                     if (isCmpBinary(b.op)) {
                       const ScalarType ls = mod.instructions[b.lhs.id].type.scalar;
                       const ScalarType rs = mod.instructions[b.rhs.id].type.scalar;
                       if (ls == ScalarType::Float16 && rs == ScalarType::Float16) {
                         return;
                       }
                       if (ls == ScalarType::Float16 || ls == ScalarType::Float32) {
                         b.lhs = getOrMakeCast(b.lhs, ScalarType::Float32);
                       }
                       if (rs == ScalarType::Float16 || rs == ScalarType::Float32) {
                         b.rhs = getOrMakeCast(b.rhs, ScalarType::Float32);
                       }
                     } else if (isFp16SafeBinary(b.op)) {
                       b.lhs = getOrMakeCast(b.lhs, selfScalar);
                       b.rhs = getOrMakeCast(b.rhs, selfScalar);
                     } else if (b.op == BinaryKind::Div || b.op == BinaryKind::Pow) {
                       b.lhs = getOrMakeCast(b.lhs, ScalarType::Float32);
                       b.rhs = getOrMakeCast(b.rhs, ScalarType::Float32);
                     }
                   },
                   [&](TernaryOp& t) {
                     t.a = resolveElided(t.a);
                     t.b = resolveElided(t.b);
                     t.c = resolveElided(t.c);
                     if (t.op == TernaryKind::Select) {
                       t.b = getOrMakeCast(t.b, selfScalar);
                       t.c = getOrMakeCast(t.c, selfScalar);
                     } else {
                       t.a = getOrMakeCast(t.a, selfScalar);
                       t.b = getOrMakeCast(t.b, selfScalar);
                       t.c = getOrMakeCast(t.c, selfScalar);
                     }
                   },
                   [&](Swizzle& sw) {
                     sw.src = resolveElided(sw.src);
                     if (mod.instructions[sw.src.id].type.isFloat()) {
                       sw.src = getOrMakeCast(sw.src, selfScalar);
                     }
                   },
                   [&](ExtractLane& ex) {
                     ex.src = resolveElided(ex.src);
                     if (mod.instructions[ex.src.id].type.isFloat()) {
                       ex.src = getOrMakeCast(ex.src, selfScalar);
                     }
                   },
                   [&](ConstructVec& cv) {
                     for (u8 k = 0u; k < cv.count && k < 4u; ++k) {
                       cv.elems[k] = resolveElided(cv.elems[k]);
                     }
                     if (selfScalar == ScalarType::Float16 || selfScalar == ScalarType::Float32) {
                       for (u8 k = 0u; k < cv.count && k < 4u; ++k) {
                         cv.elems[k] = getOrMakeCast(cv.elems[k], selfScalar);
                       }
                     }
                   },
                   [&](WriteMaskMerge& wm) {
                     wm.base = resolveElided(wm.base);
                     wm.value = resolveElided(wm.value);
                     wm.base = getOrMakeCast(wm.base, selfScalar);
                     wm.value = getOrMakeCast(wm.value, selfScalar);
                   },
                   [&](StoreOutput& so) {
                     so.value = resolveElided(so.value);
                     if (so.output.valid() && so.output.id < mod.outputs.size()) {
                       const ScalarType outScalar = mod.outputs[so.output.id].type.scalar;
                       if (outScalar == ScalarType::Float16 || outScalar == ScalarType::Float32) {
                         so.value = getOrMakeCast(so.value, outScalar);
                       }
                     }
                   },
                   [&](Phi& p) {
                     if (selfScalar == ScalarType::Float16 || selfScalar == ScalarType::Float32) {
                       for (auto& [bb, v] : p.incoming) {
                         (void)bb;
                         v = resolveElided(v);
                         v = getOrMakeCast(v, selfScalar);
                       }
                     } else {
                       for (auto& [bb, v] : p.incoming) {
                         (void)bb;
                         v = resolveElided(v);
                       }
                     }
                   },
                   [](const auto&) {},
               },
               inst.payload);
  }

  // Append all newly materialized boundary casts after the rewrite loop.
  if (!newCasts.empty()) {
    mod.instructions.reserve(preN + newCasts.size());
    for (auto& c : newCasts) {
      mod.instructions.push_back(std::move(c));
    }
  }

  // Materialize inserted boundary casts in each block immediately after their
  // defining instruction (or after all leading Phis of the defining block) and
  // remove dead elided pre-existing `CastF32ToF16` entries from `instIndices`.
  for (u32 b = 0u; b < mod.blocks.size(); ++b) {
    auto& origList = mod.blocks[b].instIndices;
    if (castsAfterBlockPhis[b].empty()) {
      bool anyInBlock = false;
      for (u32 id : origList) {
        if (id < preN && (!castsAfterInst[id].empty() || elidedCast[id] != 0u)) {
          anyInBlock = true;
          break;
        }
      }
      if (!anyInBlock) continue;
    }
    std::vector<u32> rebuilt;
    rebuilt.reserve(origList.size() + castsAfterBlockPhis[b].size() + 4u);
    size_t pos = 0u;
    while (pos < origList.size() &&
           std::holds_alternative<Phi>(mod.instructions[origList[pos]].payload)) {
      rebuilt.push_back(origList[pos]);
      ++pos;
    }
    for (u32 cid : castsAfterBlockPhis[b]) {
      rebuilt.push_back(cid);
    }
    for (; pos < origList.size(); ++pos) {
      const u32 id = origList[pos];
      if (id < preN && elidedCast[id] != 0u) continue;
      rebuilt.push_back(id);
      if (id < preN) {
        for (u32 cid : castsAfterInst[id]) {
          rebuilt.push_back(cid);
        }
      }
    }
    origList = std::move(rebuilt);
  }

  if (placementError || !verifyIr(mod)) {
    mod = std::move(preIr);
    emitIdentityTrace(mod, fastMath, ppHints, outTrace);
    return {};
  }

  if (outTrace) {
    outTrace->fastMath = fastMath;
    outTrace->ppTraceV1Text =
        serializePpTraceV1(fastMath, preIr, mod, ppHints, narrowedPre, postToPreVal);
  }
  return PpNarrowResult{
      .narrowedInsts = narrowedCount,
      .insertedCasts = insertedCasts,
      .changed = true,
  };
}

}  // namespace dxmt9::ir
