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
namespace {

using namespace ::dxmt9::d3d9bc;
using ::dxmt9::util::Overloaded;

bool isValidValueType(ValueType t) noexcept {
  if (t.scalar == ScalarType::Void) {
    return t.lanes == 0u;
  }
  return t.lanes >= 1u && t.lanes <= 4u;
}

std::vector<u32> collectSuccessors(const BasicBlock& bb) {
  return std::visit(Overloaded{
                        [](const Return&) -> std::vector<u32> { return {}; },
                        [](const Branch& br) -> std::vector<u32> {
                          if (!br.target.valid()) {
                            return {};
                          }
                          return {br.target.id};
                        },
                        [](const CondBranch& cbr) -> std::vector<u32> {
                          std::vector<u32> out;
                          if (cbr.thenBlock.valid()) {
                            out.push_back(cbr.thenBlock.id);
                          }
                          if (cbr.elseBlock.valid() && cbr.elseBlock != cbr.thenBlock) {
                            out.push_back(cbr.elseBlock.id);
                          }
                          return out;
                        },
                    },
                    bb.terminator);
}

}  // namespace

namespace detail {

std::string formatFloatLiteral(float v) {
  if (std::isnan(v)) {
    return "NAN";
  }
  if (std::isinf(v)) {
    return std::signbit(v) ? "-INFINITY" : "INFINITY";
  }
  std::ostringstream out;
  out << std::setprecision(9) << v;
  std::string s = out.str();
  if (s.find('.') == std::string::npos && s.find('e') == std::string::npos &&
      s.find('E') == std::string::npos) {
    s += ".0";
  }
  s += 'f';
  return s;
}

const char* scalarTypeMslName(ScalarType s, u8 lanes) {
  switch (s) {
    case ScalarType::Bool:
      switch (lanes) {
        case 1:
          return "bool";
        case 2:
          return "bool2";
        case 3:
          return "bool3";
        case 4:
          return "bool4";
        default:
          return "bool";
      }
    case ScalarType::Int32:
      switch (lanes) {
        case 1:
          return "int";
        case 2:
          return "int2";
        case 3:
          return "int3";
        case 4:
          return "int4";
        default:
          return "int";
      }
    case ScalarType::UInt32:
      switch (lanes) {
        case 1:
          return "uint";
        case 2:
          return "uint2";
        case 3:
          return "uint3";
        case 4:
          return "uint4";
        default:
          return "uint";
      }
    case ScalarType::Float16:
      switch (lanes) {
        case 1:
          return "half";
        case 2:
          return "half2";
        case 3:
          return "half3";
        case 4:
          return "half4";
        default:
          return "half";
      }
    case ScalarType::Float32:
      switch (lanes) {
        case 1:
          return "float";
        case 2:
          return "float2";
        case 3:
          return "float3";
        case 4:
          return "float4";
        default:
          return "float";
      }
    case ScalarType::Void:
    default:
      return "void";
  }
}

char laneChar(u8 idx) {
  static constexpr char kLanes[4] = {'x', 'y', 'z', 'w'};
  return kLanes[idx & 3u];
}

CfgAnalysis analyzeCfg(const IrModule& mod) {
  const u32 n = static_cast<u32>(mod.blocks.size());
  CfgAnalysis cfg;
  cfg.preds.assign(n, {});
  cfg.reachable.assign(n, false);
  cfg.idom.assign(n, kInvalidId);
  if (n == 0u) {
    return cfg;
  }

  std::vector<u32> postOrder;
  std::vector<bool> visited(n, false);
  auto dfs = [&](auto& self, u32 u) -> void {
    visited[u] = true;
    cfg.reachable[u] = true;
    for (u32 v : collectSuccessors(mod.blocks[u])) {
      if (v < n) {
        cfg.preds[v].push_back(u);
        if (!visited[v]) {
          self(self, v);
        }
      }
    }
    postOrder.push_back(u);
  };
  dfs(dfs, 0u);

  cfg.rpo.assign(postOrder.rbegin(), postOrder.rend());
  std::vector<u32> rpoIdx(n, kInvalidId);
  for (u32 i = 0; i < cfg.rpo.size(); ++i) {
    rpoIdx[cfg.rpo[i]] = i;
  }

  auto intersect = [&](u32 b1, u32 b2) -> u32 {
    u32 f1 = b1;
    u32 f2 = b2;
    while (f1 != f2) {
      while (rpoIdx[f1] > rpoIdx[f2]) {
        f1 = cfg.idom[f1];
      }
      while (rpoIdx[f2] > rpoIdx[f1]) {
        f2 = cfg.idom[f2];
      }
    }
    return f1;
  };

  cfg.idom[0] = 0u;
  bool changed = true;
  while (changed) {
    changed = false;
    for (u32 b : cfg.rpo) {
      if (b == 0u) {
        continue;
      }
      u32 newIdom = kInvalidId;
      for (u32 p : cfg.preds[b]) {
        if (cfg.idom[p] != kInvalidId) {
          newIdom = (newIdom == kInvalidId) ? p : intersect(p, newIdom);
        }
      }
      if (newIdom != kInvalidId && cfg.idom[b] != newIdom) {
        cfg.idom[b] = newIdom;
        changed = true;
      }
    }
  }
  return cfg;
}

void compactDeadInstructions(IrModule& mod, std::vector<u32>* originPreId) {
  std::vector<u32> oldToNew(mod.instructions.size(), kInvalidId);
  std::vector<IrInstruction> kept;
  kept.reserve(mod.instructions.size());
  for (u32 i = 0; i < mod.instructions.size(); ++i) {
    if (!mod.instructions[i].dead) {
      oldToNew[i] = static_cast<u32>(kept.size());
      kept.push_back(std::move(mod.instructions[i]));
    }
  }
  if (originPreId != nullptr) {
    std::vector<u32> newOrigins(kept.size(), kInvalidId);
    for (u32 i = 0; i < oldToNew.size(); ++i) {
      if (oldToNew[i] != kInvalidId && i < originPreId->size()) {
        newOrigins[oldToNew[i]] = (*originPreId)[i];
      }
    }
    *originPreId = std::move(newOrigins);
  }
  auto remapVal = [&](ValueId& v) {
    if (v.valid()) {
      v.id = (v.id < oldToNew.size()) ? oldToNew[v.id] : kInvalidId;
    }
  };
  for (u32 i = 0; i < kept.size(); ++i) {
    if (!kept[i].type.isVoid()) {
      kept[i].result = ValueId{i};
    } else {
      kept[i].result = ValueId{};
    }
    std::visit(Overloaded{
                   [&](ConstFloat&) {},
                   [&](ConstFloat4&) {},
                   [&](ConstInt&) {},
                   [&](ConstUInt&) {},
                   [&](ConstBool&) {},
                   [&](LoadInput&) {},
                   [&](LoadConstFloat& p) {
                     if (p.relAddr) remapVal(*p.relAddr);
                   },
                   [&](LoadConstInt&) {},
                   [&](LoadConstBool&) {},
                   [&](LoadScratch& p) { remapVal(p.index); },
                   [&](StoreScratch& p) {
                     remapVal(p.index);
                     remapVal(p.value);
                   },
                   [&](UnaryOp& p) { remapVal(p.src); },
                   [&](BinaryOp& p) {
                     remapVal(p.lhs);
                     remapVal(p.rhs);
                   },
                   [&](TernaryOp& p) {
                     remapVal(p.a);
                     remapVal(p.b);
                     remapVal(p.c);
                   },
                   [&](Swizzle& p) { remapVal(p.src); },
                   [&](ExtractLane& p) { remapVal(p.src); },
                   [&](ConstructVec& p) {
                     for (u8 c = 0; c < p.count && c < 4u; ++c)
                       remapVal(p.elems[c]);
                   },
                   [&](WriteMaskMerge& p) {
                     remapVal(p.base);
                     remapVal(p.value);
                   },
                   [&](SampleTex& p) {
                     remapVal(p.coord);
                     if (p.biasOrLod) remapVal(*p.biasOrLod);
                     if (p.ddx) remapVal(*p.ddx);
                     if (p.ddy) remapVal(*p.ddy);
                     if (p.ps1BumpDelta) remapVal(*p.ps1BumpDelta);
                   },
                   [&](Discard& p) {
                     if (p.condition) remapVal(*p.condition);
                   },
                   [&](StoreOutput& p) { remapVal(p.value); },
                   [&](LoadRuntimeUniform&) {},
                   [&](LoadFunctionConstant&) {},
                   [&](LoadVertexStream&) {},
                   [&](Phi& p) {
                     for (auto& [_, val] : p.incoming)
                       remapVal(val);
                   },
               },
               kept[i].payload);
  }
  for (auto& bb : mod.blocks) {
    std::vector<u32> newIndices;
    newIndices.reserve(bb.instIndices.size());
    for (u32 oldIdx : bb.instIndices) {
      if (oldIdx < oldToNew.size() && oldToNew[oldIdx] != kInvalidId) {
        newIndices.push_back(oldToNew[oldIdx]);
      }
    }
    bb.instIndices = std::move(newIndices);
    if (auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
      remapVal(cbr->cond);
    }
  }
  auto remapNode = [&](auto& self, StructuredNode& node) -> void {
    if (auto* ifn = std::get_if<IfNode>(&node)) {
      remapVal(ifn->cond);
      for (auto& ch : ifn->thenBody)
        self(self, ch);
      for (auto& ch : ifn->elseBody)
        self(self, ch);
    } else if (auto* ln = std::get_if<LoopNode>(&node)) {
      remapVal(ln->continueCond);
      for (auto& ch : ln->body)
        self(self, ch);
    } else if (auto* bn = std::get_if<BreakNode>(&node)) {
      if (bn->cond) remapVal(*bn->cond);
    } else if (auto* cn = std::get_if<CallNode>(&node)) {
      for (auto& ch : cn->body)
        self(self, ch);
    }
  };
  for (auto& n : mod.structuredBody) {
    remapNode(remapNode, n);
  }
  mod.instructions = std::move(kept);
}

void collectOperands(const InstPayload& p, std::vector<ValueId>& out) {
  std::visit(Overloaded{
                 [&](const ConstFloat&) {},
                 [&](const ConstFloat4&) {},
                 [&](const ConstInt&) {},
                 [&](const ConstUInt&) {},
                 [&](const ConstBool&) {},
                 [&](const LoadInput&) {},
                 [&](const LoadConstFloat& x) {
                   if (x.relAddr) out.push_back(*x.relAddr);
                 },
                 [&](const LoadConstInt&) {},
                 [&](const LoadConstBool&) {},
                 [&](const LoadScratch& x) { out.push_back(x.index); },
                 [&](const StoreScratch& x) {
                   out.push_back(x.index);
                   out.push_back(x.value);
                 },
                 [&](const UnaryOp& x) { out.push_back(x.src); },
                 [&](const BinaryOp& x) {
                   out.push_back(x.lhs);
                   out.push_back(x.rhs);
                 },
                 [&](const TernaryOp& x) {
                   out.push_back(x.a);
                   out.push_back(x.b);
                   out.push_back(x.c);
                 },
                 [&](const Swizzle& x) { out.push_back(x.src); },
                 [&](const ExtractLane& x) { out.push_back(x.src); },
                 [&](const ConstructVec& x) {
                   for (u8 i = 0; i < x.count && i < 4u; ++i)
                     out.push_back(x.elems[i]);
                 },
                 [&](const WriteMaskMerge& x) {
                   out.push_back(x.base);
                   out.push_back(x.value);
                 },
                 [&](const SampleTex& x) {
                   out.push_back(x.coord);
                   if (x.biasOrLod) out.push_back(*x.biasOrLod);
                   if (x.ddx) out.push_back(*x.ddx);
                   if (x.ddy) out.push_back(*x.ddy);
                   if (x.ps1BumpDelta) out.push_back(*x.ps1BumpDelta);
                 },
                 [&](const Discard& x) {
                   if (x.condition) out.push_back(*x.condition);
                 },
                 [&](const StoreOutput& x) { out.push_back(x.value); },
                 [&](const LoadRuntimeUniform&) {},
                 [&](const LoadFunctionConstant&) {},
                 [&](const LoadVertexStream&) {},
                 [&](const Phi& x) {
                   for (const auto& [_, v] : x.incoming)
                     out.push_back(v);
                 },
             },
             p);
}

bool isPureInstruction(const InstPayload& p) {
  return !std::holds_alternative<StoreScratch>(p) && !std::holds_alternative<LoadScratch>(p) &&
         !std::holds_alternative<SampleTex>(p) && !std::holds_alternative<Discard>(p) &&
         !std::holds_alternative<StoreOutput>(p) && !std::holds_alternative<Phi>(p);
}

std::optional<std::array<float, 4>> asConstFloatVec(const IrModule& mod, ValueId id) {
  const auto* inst = mod.getInst(id);
  if (!inst || inst->dead) {
    return std::nullopt;
  }
  if (const auto* cf = std::get_if<ConstFloat>(&inst->payload)) {
    return std::array<float, 4>{cf->value, cf->value, cf->value, cf->value};
  }
  if (const auto* cf4 = std::get_if<ConstFloat4>(&inst->payload)) {
    return cf4->value;
  }
  return std::nullopt;
}

std::optional<bool> asConstBool(const IrModule& mod, ValueId id) {
  const auto* inst = mod.getInst(id);
  if (!inst || inst->dead) {
    return std::nullopt;
  }
  if (const auto* cb = std::get_if<ConstBool>(&inst->payload)) {
    return cb->value;
  }
  return std::nullopt;
}

std::size_t CseKeyHash::operator()(const CseKey& k) const noexcept {
  u64 h = 14695981039346656037ull;
  auto mix = [&](u32 w) noexcept {
    h ^= static_cast<u64>(w);
    h *= 1099511628211ull;
  };
  mix(k.tag);
  for (u32 w : k.words) {
    mix(w);
  }
  h ^= h >> 33u;
  h *= 0xff51afd7ed558ccdull;
  h ^= h >> 33u;
  return static_cast<std::size_t>(h);
}

CseKey makeCseKey(const IrInstruction& inst) noexcept {
  CseKey key{};
  const u32 typeTag =
      (static_cast<u32>(inst.type.scalar) << 8u) | static_cast<u32>(inst.type.lanes);
  std::visit(Overloaded{
                 [&](const ConstFloat& x) {
                   key.tag = (1u << 16u) | typeTag;
                   key.words[0] = std::bit_cast<u32>(x.value);
                 },
                 [&](const ConstFloat4& x) {
                   key.tag = (2u << 16u) | typeTag;
                   key.words[0] = std::bit_cast<u32>(x.value[0]);
                   key.words[1] = std::bit_cast<u32>(x.value[1]);
                   key.words[2] = std::bit_cast<u32>(x.value[2]);
                   key.words[3] = std::bit_cast<u32>(x.value[3]);
                 },
                 [&](const ConstInt& x) {
                   key.tag = (3u << 16u) | typeTag;
                   key.words[0] = std::bit_cast<u32>(x.value);
                 },
                 [&](const ConstUInt& x) {
                   key.tag = (4u << 16u) | typeTag;
                   key.words[0] = x.value;
                 },
                 [&](const ConstBool& x) {
                   key.tag = (5u << 16u) | typeTag;
                   key.words[0] = x.value ? 1u : 0u;
                 },
                 [&](const LoadInput& x) {
                   key.tag = (6u << 16u) | typeTag;
                   key.words[0] = x.input.id;
                 },
                 [&](const LoadConstFloat& x) {
                   key.tag = (7u << 16u) | typeTag;
                   key.words[0] = x.index;
                   key.words[1] = x.relAddr ? x.relAddr->id : kInvalidId;
                 },
                 [&](const LoadConstInt& x) {
                   key.tag = (8u << 16u) | typeTag;
                   key.words[0] = x.index;
                 },
                 [&](const LoadConstBool& x) {
                   key.tag = (9u << 16u) | typeTag;
                   key.words[0] = x.index;
                 },
                 [&](const UnaryOp& x) {
                   key.tag = (10u << 16u) | typeTag;
                   key.words[0] = static_cast<u32>(x.op);
                   key.words[1] = x.src.id;
                 },
                 [&](const BinaryOp& x) {
                   const bool comm = x.op == BinaryKind::Add || x.op == BinaryKind::Mul ||
                                     x.op == BinaryKind::Min || x.op == BinaryKind::Max ||
                                     x.op == BinaryKind::Eq || x.op == BinaryKind::Ne ||
                                     x.op == BinaryKind::And || x.op == BinaryKind::BitAnd ||
                                     x.op == BinaryKind::Or || x.op == BinaryKind::Dp2 ||
                                     x.op == BinaryKind::Dp3 || x.op == BinaryKind::Dp4;
                   u32 lhsId = x.lhs.id;
                   u32 rhsId = x.rhs.id;
                   if (comm && lhsId > rhsId) {
                     std::swap(lhsId, rhsId);
                   }
                   key.tag = (11u << 16u) | typeTag;
                   key.words[0] = static_cast<u32>(x.op);
                   key.words[1] = lhsId;
                   key.words[2] = rhsId;
                 },
                 [&](const TernaryOp& x) {
                   u32 aId = x.a.id;
                   u32 bId = x.b.id;
                   if (x.op == TernaryKind::Mad && aId > bId) {
                     std::swap(aId, bId);
                   }
                   key.tag = (12u << 16u) | typeTag;
                   key.words[0] = static_cast<u32>(x.op);
                   key.words[1] = aId;
                   key.words[2] = bId;
                   key.words[3] = x.c.id;
                 },
                 [&](const Swizzle& x) {
                   key.tag = (13u << 16u) | typeTag;
                   key.words[0] = x.src.id;
                   key.words[1] = static_cast<u32>(x.outLanes);
                   key.words[2] = static_cast<u32>(x.lanes[0]);
                   key.words[3] = static_cast<u32>(x.lanes[1]);
                   key.words[4] = static_cast<u32>(x.lanes[2]);
                   key.words[5] = static_cast<u32>(x.lanes[3]);
                 },
                 [&](const ExtractLane& x) {
                   key.tag = (14u << 16u) | typeTag;
                   key.words[0] = x.src.id;
                   key.words[1] = static_cast<u32>(x.lane);
                 },
                 [&](const ConstructVec& x) {
                   key.tag = (15u << 16u) | typeTag;
                   key.words[0] = static_cast<u32>(x.count);
                   for (u8 i = 0; i < x.count && i < 4u; ++i) {
                     key.words[1u + i] = x.elems[i].id;
                   }
                 },
                 [&](const WriteMaskMerge& x) {
                   key.tag = (16u << 16u) | typeTag;
                   key.words[0] = x.base.id;
                   key.words[1] = x.value.id;
                   key.words[2] = static_cast<u32>(x.mask);
                 },
                 [&](const LoadRuntimeUniform& x) {
                   key.tag = (17u << 16u) | typeTag;
                   key.words[0] = static_cast<u32>(x.source);
                   key.words[1] = static_cast<u32>(x.field);
                   key.words[2] = x.index;
                 },
                 [&](const LoadFunctionConstant& x) {
                   key.tag = (18u << 16u) | typeTag;
                   key.words[0] = static_cast<u32>(x.id);
                 },
                 [&](const LoadVertexStream& x) {
                   key.tag = (19u << 16u) | typeTag;
                   key.words[0] = static_cast<u32>(x.stream);
                   key.words[1] = x.offsetBytes;
                   key.words[2] = static_cast<u32>(x.d3dType);
                   key.words[3] = x.input.id;
                 },
                 [&](const auto&) { key.tag = (0xffu << 16u) | typeTag; },
             },
             inst.payload);
  return key;
}

static std::string formatInstDump(const IrInstruction& inst) {
  std::ostringstream os;
  os << static_cast<u32>(inst.type.scalar) << ":" << static_cast<u32>(inst.type.lanes) << ":";
  std::visit(
      Overloaded{
          [&](const ConstFloat& x) { os << "cf:" << std::bit_cast<u32>(x.value); },
          [&](const ConstFloat4& x) {
            os << "cf4:" << std::bit_cast<u32>(x.value[0]) << "," << std::bit_cast<u32>(x.value[1])
               << "," << std::bit_cast<u32>(x.value[2]) << "," << std::bit_cast<u32>(x.value[3]);
          },
          [&](const ConstInt& x) { os << "ci:" << x.value; },
          [&](const ConstUInt& x) { os << "cu:" << x.value; },
          [&](const ConstBool& x) { os << "cb:" << (x.value ? 1 : 0); },
          [&](const LoadInput& x) { os << "in:" << x.input.id; },
          [&](const LoadConstFloat& x) {
            os << "lcf:" << x.index << ":" << (x.relAddr ? x.relAddr->id : kInvalidId);
          },
          [&](const LoadConstInt& x) { os << "lci:" << x.index; },
          [&](const LoadConstBool& x) { os << "lcb:" << x.index; },
          [&](const UnaryOp& x) { os << "u:" << static_cast<u32>(x.op) << ":" << x.src.id; },
          [&](const BinaryOp& x) {
            const bool comm =
                x.op == BinaryKind::Add || x.op == BinaryKind::Mul || x.op == BinaryKind::Min ||
                x.op == BinaryKind::Max || x.op == BinaryKind::Eq || x.op == BinaryKind::Ne ||
                x.op == BinaryKind::And || x.op == BinaryKind::BitAnd || x.op == BinaryKind::Or ||
                x.op == BinaryKind::Dp2 || x.op == BinaryKind::Dp3 || x.op == BinaryKind::Dp4;
            u32 lhsId = x.lhs.id;
            u32 rhsId = x.rhs.id;
            if (comm && lhsId > rhsId) {
              std::swap(lhsId, rhsId);
            }
            os << "b:" << static_cast<u32>(x.op) << ":" << lhsId << ":" << rhsId;
          },
          [&](const TernaryOp& x) {
            u32 aId = x.a.id;
            u32 bId = x.b.id;
            if (x.op == TernaryKind::Mad && aId > bId) {
              std::swap(aId, bId);
            }
            os << "t:" << static_cast<u32>(x.op) << ":" << aId << ":" << bId << ":" << x.c.id;
          },
          [&](const Swizzle& x) {
            os << "swz:" << x.src.id << ":" << static_cast<u32>(x.outLanes) << ":"
               << static_cast<u32>(x.lanes[0]) << "," << static_cast<u32>(x.lanes[1]) << ","
               << static_cast<u32>(x.lanes[2]) << "," << static_cast<u32>(x.lanes[3]);
          },
          [&](const ExtractLane& x) { os << "ex:" << x.src.id << ":" << static_cast<u32>(x.lane); },
          [&](const ConstructVec& x) {
            os << "cv:" << static_cast<u32>(x.count);
            for (u8 i = 0; i < x.count && i < 4u; ++i)
              os << ":" << x.elems[i].id;
          },
          [&](const WriteMaskMerge& x) {
            os << "wm:" << x.base.id << ":" << x.value.id << ":" << static_cast<u32>(x.mask);
          },
          [&](const LoadRuntimeUniform& x) {
            os << "lru:" << static_cast<u32>(x.source) << ":" << static_cast<u32>(x.field) << ":"
               << x.index;
          },
          [&](const LoadFunctionConstant& x) { os << "lfc:" << static_cast<u32>(x.id); },
          [&](const LoadVertexStream& x) {
            os << "lvs:" << static_cast<u32>(x.stream) << ":" << x.offsetBytes << ":"
               << static_cast<u32>(x.d3dType) << ":" << x.input.id;
          },
          [&](const auto&) { os << "impure"; },
      },
      inst.payload);
  return os.str();
}

}  // namespace detail

using detail::analyzeCfg;
using detail::CfgAnalysis;
using detail::scalarTypeMslName;
using ::dxmt9::util::Overloaded;

VerifyResult verifyIr(const IrModule& mod) {
  auto reject = [](std::string message, u32 badBlock = kInvalidId,
                   u32 badInst = kInvalidId) -> VerifyResult {
    return std::unexpected(VerifyError{std::move(message), badBlock, badInst});
  };
  if (mod.hasUnsupportedLowering) {
    return reject(mod.diagnostic.empty() ? "unsupported lowering" : mod.diagnostic);
  }
  if (mod.blocks.empty()) {
    return reject("module has no basic blocks");
  }
  const u32 numBlocks = static_cast<u32>(mod.blocks.size());
  const u32 numInsts = static_cast<u32>(mod.instructions.size());

  for (u32 b = 0; b < numBlocks; ++b) {
    if (mod.blocks[b].id.id != b) {
      return reject("block id mismatch", b);
    }
    const auto failTerm =
        std::visit(Overloaded{
                       [](const Return&) -> std::optional<std::string> { return std::nullopt; },
                       [&](const Branch& br) -> std::optional<std::string> {
                         if (!br.target.valid() || br.target.id >= numBlocks) {
                           return std::string("branch target out of range");
                         }
                         return std::nullopt;
                       },
                       [&](const CondBranch& cbr) -> std::optional<std::string> {
                         if (!cbr.thenBlock.valid() || cbr.thenBlock.id >= numBlocks ||
                             !cbr.elseBlock.valid() || cbr.elseBlock.id >= numBlocks) {
                           return std::string("condbranch target out of range");
                         }
                         if (!cbr.cond.valid() || cbr.cond.id >= numInsts) {
                           return std::string("condbranch condition invalid");
                         }
                         return std::nullopt;
                       },
                   },
                   mod.blocks[b].terminator);
    if (failTerm.has_value()) {
      return reject(*failTerm, b);
    }
  }

  u32 clipDistOutCount = 0u;
  u32 clipDistRegMask = 0u;
  for (const auto& out : mod.outputs) {
    if ((out.semantic == OutputSemantic::Position || out.semantic == OutputSemantic::Depth ||
         out.semantic == OutputSemantic::ClipDistance) &&
        out.type.scalar != ScalarType::Float32) {
      return reject("mandatory-Float output does not have Float32 scalar type");
    }
    if (out.semantic == OutputSemantic::ClipDistance) {
      if (out.type != ValueType::f32Ty(1u)) {
        return reject("ClipDistance output must be scalar Float32");
      }
      if (out.registerIndex >= core::kMaxClipPlanes) {
        return reject("ClipDistance registerIndex exceeds D3D9 maximum (6)");
      }
      const u32 bit = 1u << out.registerIndex;
      if ((clipDistRegMask & bit) != 0u) {
        return reject("duplicate ClipDistance registerIndex");
      }
      clipDistRegMask |= bit;
      ++clipDistOutCount;
      if (clipDistOutCount > core::kMaxClipPlanes) {
        return reject("ClipDistance output count exceeds D3D9 maximum (6)");
      }
    }
    if (out.semantic == OutputSemantic::SampleMask && out.type != ValueType::u32Ty(1u)) {
      return reject("SampleMask output must be scalar UInt32");
    }
  }

  std::vector<u32> defBlock(numInsts, kInvalidId);
  std::vector<u32> defPos(numInsts, kInvalidId);
  for (u32 b = 0; b < numBlocks; ++b) {
    bool seenNonPhi = false;
    for (u32 pos = 0; pos < mod.blocks[b].instIndices.size(); ++pos) {
      const u32 idx = mod.blocks[b].instIndices[pos];
      if (idx >= numInsts) {
        return reject("instruction index out of range", b, idx);
      }
      if (defBlock[idx] != kInvalidId) {
        return reject("instruction defined in multiple blocks (violates SSA single-def)", b, idx);
      }
      const auto& inst = mod.instructions[idx];
      if (inst.dead) {
        return reject("dead instruction still referenced in block", b, idx);
      }
      if (!isValidValueType(inst.type)) {
        return reject("invalid instruction ValueType", b, idx);
      }
      if (inst.type.isVoid() && inst.result.valid()) {
        return reject("void instruction must not have a ValueId result", b, idx);
      }
      if (!inst.type.isVoid() && inst.result.id != idx) {
        return reject("non-void instruction result id must match instruction index", b, idx);
      }
      if (std::holds_alternative<Phi>(inst.payload)) {
        if (seenNonPhi) {
          return reject("Phi instruction must appear at top of block", b, idx);
        }
      } else {
        seenNonPhi = true;
      }
      defBlock[idx] = b;
      defPos[idx] = pos;
    }
  }

  const CfgAnalysis cfg = analyzeCfg(mod);

  auto checkValue = [&](ValueId v, u32 useBlock, u32 usePos,
                        bool phiIncoming) -> std::expected<void, std::string_view> {
    if (!v.valid() || v.id >= numInsts) {
      return std::unexpected("operand ValueId out of range");
    }
    const u32 db = defBlock[v.id];
    if (db == kInvalidId || !cfg.reachable[db]) {
      return std::unexpected("operand ValueId is undefined or unreachable");
    }
    if (phiIncoming) {
      if (!cfg.dominates(db, useBlock)) {
        return std::unexpected("Phi incoming value does not dominate predecessor block exit");
      }
      return {};
    }
    if (db == useBlock) {
      if (defPos[v.id] >= usePos) {
        return std::unexpected("same-block operand used before definition");
      }
    } else if (!cfg.dominates(db, useBlock)) {
      return std::unexpected("cross-block operand does not dominate use");
    }
    return {};
  };

  for (u32 b = 0; b < numBlocks; ++b) {
    if (!cfg.reachable[b]) {
      continue;
    }
    const auto& bb = mod.blocks[b];
    for (u32 pos = 0; pos < bb.instIndices.size(); ++pos) {
      const u32 idx = bb.instIndices[pos];
      const auto& inst = mod.instructions[idx];
      std::string err;

      auto checkOperand = [&](ValueId v) -> bool {
        if (auto r = checkValue(v, b, pos, false); !r) {
          err = std::string(r.error());
          return false;
        }
        return true;
      };

      bool ok = std::visit(
          Overloaded{
              [&](const ConstFloat&) {
                if (inst.type != ValueType::f32Ty(1u) && inst.type != ValueType::f16Ty(1u)) {
                  err = "ConstFloat type mismatch";
                  return false;
                }
                return true;
              },
              [&](const ConstFloat4&) {
                if (inst.type != ValueType::f32Ty(4u) && inst.type != ValueType::f16Ty(4u)) {
                  err = "ConstFloat4 type mismatch";
                  return false;
                }
                return true;
              },
              [&](const ConstInt&) {
                if (inst.type != ValueType::i32Ty(1u)) {
                  err = "ConstInt type mismatch";
                  return false;
                }
                return true;
              },
              [&](const ConstUInt&) {
                if (inst.type != ValueType::u32Ty(1u)) {
                  err = "ConstUInt type mismatch";
                  return false;
                }
                return true;
              },
              [&](const ConstBool&) {
                if (inst.type != ValueType::boolTy(1u)) {
                  err = "ConstBool type mismatch";
                  return false;
                }
                return true;
              },
              [&](const LoadInput& p) {
                if (!p.input.valid() || p.input.id >= mod.inputs.size()) {
                  err = "LoadInput id out of range";
                  return false;
                }
                if (inst.type != mod.inputs[p.input.id].type) {
                  err = "LoadInput type mismatch";
                  return false;
                }
                return true;
              },
              [&](const LoadConstFloat& p) {
                if (inst.type != ValueType::f32Ty(4u)) {
                  err = "LoadConstFloat must return f32x4";
                  return false;
                }
                if (p.relAddr.has_value()) {
                  if (!checkOperand(*p.relAddr)) return false;
                  if (mod.instructions[p.relAddr->id].type != ValueType::i32Ty(1u)) {
                    err = "LoadConstFloat relAddr must be Int32 scalar";
                    return false;
                  }
                }
                return true;
              },
              [&](const LoadConstInt&) {
                if (inst.type != ValueType::i32Ty(4u)) {
                  err = "LoadConstInt must return i32x4";
                  return false;
                }
                return true;
              },
              [&](const LoadConstBool&) {
                if (inst.type != ValueType::boolTy(1u)) {
                  err = "LoadConstBool must return bool";
                  return false;
                }
                return true;
              },
              [&](const LoadScratch& p) {
                if (!p.scratch.valid() || p.scratch.id >= mod.scratches.size()) {
                  err = "LoadScratch id out of range";
                  return false;
                }
                if (!checkOperand(p.index)) return false;
                if (mod.instructions[p.index.id].type != ValueType::i32Ty(1u) ||
                    inst.type != ValueType::f32Ty(4u)) {
                  err = "LoadScratch type mismatch";
                  return false;
                }
                return true;
              },
              [&](const StoreScratch& p) {
                if (!p.scratch.valid() || p.scratch.id >= mod.scratches.size() ||
                    p.writeMask > 0xfu) {
                  err = "StoreScratch invalid id or mask";
                  return false;
                }
                if (!checkOperand(p.index) || !checkOperand(p.value)) return false;
                if (!inst.type.isVoid() ||
                    mod.instructions[p.index.id].type != ValueType::i32Ty(1u) ||
                    mod.instructions[p.value.id].type != ValueType::f32Ty(4u)) {
                  err = "StoreScratch type mismatch";
                  return false;
                }
                return true;
              },
              [&](const UnaryOp& p) {
                if (!checkOperand(p.src)) return false;
                const ValueType st = mod.instructions[p.src.id].type;
                switch (p.op) {
                  case UnaryKind::CastF32ToF16:
                    if (st.scalar != ScalarType::Float32 ||
                        inst.type != ValueType::f16Ty(st.lanes)) {
                      err = "CastF32ToF16 type mismatch";
                      return false;
                    }
                    return true;
                  case UnaryKind::CastF16ToF32:
                    if (st.scalar != ScalarType::Float16 ||
                        inst.type != ValueType::f32Ty(st.lanes)) {
                      err = "CastF16ToF32 type mismatch";
                      return false;
                    }
                    return true;
                  case UnaryKind::FloatToInt:
                    if (!st.isFloat() || inst.type != ValueType::i32Ty(st.lanes)) {
                      err = "FloatToInt type mismatch";
                      return false;
                    }
                    return true;
                  case UnaryKind::IntToFloat:
                    if ((st.scalar != ScalarType::Int32 && st.scalar != ScalarType::UInt32) ||
                        inst.type != ValueType::f32Ty(st.lanes)) {
                      err = "IntToFloat type mismatch";
                      return false;
                    }
                    return true;
                  case UnaryKind::Not:
                    if (st.scalar != ScalarType::Bool || inst.type != st) {
                      err = "Not type mismatch";
                      return false;
                    }
                    return true;
                  default:
                    if (!st.isFloat() || inst.type != st) {
                      err = "UnaryOp float type mismatch";
                      return false;
                    }
                    return true;
                }
              },
              [&](const BinaryOp& p) {
                if (!checkOperand(p.lhs) || !checkOperand(p.rhs)) return false;
                const ValueType lt = mod.instructions[p.lhs.id].type;
                const ValueType rt = mod.instructions[p.rhs.id].type;
                if (lt != rt) {
                  err = "BinaryOp operand types must match";
                  return false;
                }
                switch (p.op) {
                  case BinaryKind::Eq:
                  case BinaryKind::Ne:
                  case BinaryKind::Gt:
                  case BinaryKind::Ge:
                  case BinaryKind::Lt:
                  case BinaryKind::Le:
                    if (inst.type != ValueType::boolTy(lt.lanes)) {
                      err = "comparison BinaryOp must yield matching bool lanes";
                      return false;
                    }
                    return true;
                  case BinaryKind::BitAnd:
                  case BinaryKind::Shr:
                    if ((lt.scalar != ScalarType::Int32 && lt.scalar != ScalarType::UInt32) ||
                        inst.type != lt) {
                      err = "bitwise BinaryOp requires matching Int32 or UInt32 types";
                      return false;
                    }
                    return true;
                  case BinaryKind::And:
                  case BinaryKind::Or:
                    if (lt.scalar != ScalarType::Bool || inst.type != lt) {
                      err = "logical BinaryOp requires matching bool types";
                      return false;
                    }
                    return true;
                  case BinaryKind::Dp2:
                    if (!lt.isFloat() || lt.lanes < 2u || inst.type != ValueType{lt.scalar, 1u}) {
                      err = "Dp2 requires >=2 float lanes and scalar result";
                      return false;
                    }
                    return true;
                  case BinaryKind::Dp3:
                    if (!lt.isFloat() || lt.lanes < 3u || inst.type != ValueType{lt.scalar, 1u}) {
                      err = "Dp3 requires >=3 float lanes and scalar result";
                      return false;
                    }
                    return true;
                  case BinaryKind::Dp4:
                    if (!lt.isFloat() || lt.lanes != 4u || inst.type != ValueType{lt.scalar, 1u}) {
                      err = "Dp4 requires 4 float lanes and scalar result";
                      return false;
                    }
                    return true;
                  case BinaryKind::Crs:
                    if (!lt.isFloat() || lt.lanes < 3u || inst.type != ValueType{lt.scalar, 4u}) {
                      err = "Crs requires >=3 float lanes and 4-lane result";
                      return false;
                    }
                    return true;
                  case BinaryKind::Add:
                  case BinaryKind::Sub:
                    if ((!lt.isFloat() && lt.scalar != ScalarType::Int32) || inst.type != lt) {
                      err = "Add/Sub BinaryOp requires matching float or Int32 types";
                      return false;
                    }
                    return true;
                  default:
                    if (!lt.isFloat() || inst.type != lt) {
                      err = "arithmetic BinaryOp requires matching float types";
                      return false;
                    }
                    return true;
                }
              },
              [&](const TernaryOp& p) {
                if (!checkOperand(p.a) || !checkOperand(p.b) || !checkOperand(p.c)) return false;
                const ValueType at = mod.instructions[p.a.id].type;
                const ValueType bt = mod.instructions[p.b.id].type;
                const ValueType ct = mod.instructions[p.c.id].type;
                if (p.op == TernaryKind::Select) {
                  if (at.scalar != ScalarType::Bool || bt != ct || inst.type != bt ||
                      (at.lanes != 1u && at.lanes != bt.lanes)) {
                    err = "Select operand/result type mismatch";
                    return false;
                  }
                  return true;
                }
                if (p.op == TernaryKind::Dp2Add) {
                  if (!at.isFloat() || at != bt || at.lanes < 2u || !ct.isFloat() ||
                      inst.type != ValueType{at.scalar, 1u}) {
                    err = "Dp2Add type mismatch";
                    return false;
                  }
                  return true;
                }
                if (!at.isFloat() || at != bt || bt != ct || inst.type != at) {
                  err = "TernaryOp type mismatch";
                  return false;
                }
                return true;
              },
              [&](const Swizzle& p) {
                if (!checkOperand(p.src)) return false;
                const ValueType st = mod.instructions[p.src.id].type;
                if (p.outLanes < 1u || p.outLanes > 4u ||
                    inst.type != ValueType{st.scalar, p.outLanes}) {
                  err = "Swizzle output type mismatch";
                  return false;
                }
                for (u8 i = 0; i < p.outLanes; ++i) {
                  if (p.lanes[i] >= st.lanes) {
                    err = "Swizzle lane index out of range";
                    return false;
                  }
                }
                return true;
              },
              [&](const ExtractLane& p) {
                if (!checkOperand(p.src)) return false;
                const ValueType st = mod.instructions[p.src.id].type;
                if (p.lane >= st.lanes || inst.type != ValueType{st.scalar, 1u}) {
                  err = "ExtractLane out of range or type mismatch";
                  return false;
                }
                return true;
              },
              [&](const ConstructVec& p) {
                if (p.count < 1u || p.count > 4u || inst.type.lanes != p.count) {
                  err = "ConstructVec lane count mismatch";
                  return false;
                }
                for (u8 i = 0; i < p.count; ++i) {
                  if (!checkOperand(p.elems[i])) return false;
                  if (mod.instructions[p.elems[i].id].type != ValueType{inst.type.scalar, 1u}) {
                    err = "ConstructVec element scalar type mismatch";
                    return false;
                  }
                }
                return true;
              },
              [&](const WriteMaskMerge& p) {
                if (!checkOperand(p.base) || !checkOperand(p.value)) return false;
                const ValueType bt = mod.instructions[p.base.id].type;
                const ValueType vt = mod.instructions[p.value.id].type;
                if (!bt.isFloat() || bt != vt || inst.type != bt || p.mask > 0xfu) {
                  err = "WriteMaskMerge type or mask mismatch";
                  return false;
                }
                return true;
              },
              [&](const SampleTex& p) {
                if (!p.sampler.valid() || p.sampler.id >= mod.samplers.size()) {
                  err = "SampleTex sampler id out of range";
                  return false;
                }
                if (p.kind == SampleKind::Fetch4 &&
                    mod.samplers[p.sampler.id].textureType != core::TextureType::TwoD) {
                  err = "SampleKind::Fetch4 requires TwoD sampler";
                  return false;
                }
                if (!checkOperand(p.coord)) return false;
                const ValueType ct = mod.instructions[p.coord.id].type;
                bool resultTypeOk = (inst.type == ValueType::f32Ty(4u));
                if (!resultTypeOk && inst.type == ValueType::f16Ty(4u) &&
                    mod.abiContract.has_value()) {
                  const auto& abi = *mod.abiContract;
                  const auto& sDecl = mod.samplers[p.sampler.id];
                  const u32 stage = sDecl.index;
                  const bool isFusedTile = abi.findFusedTileInputIndex(stage) >= 0;
                  const bool isHalfSample = mod.stage == d3d9bc::D3DShaderStage::Pixel &&
                                            stage < 16u &&
                                            ((abi.halfSampleSafeMask & (1u << stage)) != 0u) &&
                                            ((abi.sampledDepthUsedMask & (1u << stage)) == 0u) &&
                                            ((abi.shadowCompareUsedMask & (1u << stage)) == 0u) &&
                                            !(p.kind == SampleKind::Fetch4 &&
                                              sDecl.textureType == core::TextureType::TwoD);
                  resultTypeOk = isFusedTile || isHalfSample;
                }
                if (!ct.isFloat() || ct.lanes < 2u || !resultTypeOk) {
                  err = "SampleTex coordinate or result type mismatch";
                  return false;
                }
                if (p.biasOrLod) {
                  if (!checkOperand(*p.biasOrLod)) return false;
                  if (!mod.instructions[p.biasOrLod->id].type.isFloat()) {
                    err = "SampleTex bias/lod must be float";
                    return false;
                  }
                }
                if (p.ddx && !checkOperand(*p.ddx)) return false;
                if (p.ddy && !checkOperand(*p.ddy)) return false;
                if (p.ps1BumpDelta) {
                  if (!checkOperand(*p.ps1BumpDelta)) return false;
                  if (!mod.instructions[p.ps1BumpDelta->id].type.isFloat()) {
                    err = "SampleTex ps1BumpDelta must be float";
                    return false;
                  }
                }
                return true;
              },
              [&](const Discard& p) {
                if (!inst.type.isVoid()) {
                  err = "Discard must be void";
                  return false;
                }
                if (p.condition) {
                  if (!checkOperand(*p.condition)) return false;
                  if (mod.instructions[p.condition->id].type != ValueType::boolTy(1u)) {
                    err = "Discard condition must be bool scalar";
                    return false;
                  }
                }
                return true;
              },
              [&](const StoreOutput& p) {
                if (!inst.type.isVoid() || !p.output.valid() || p.output.id >= mod.outputs.size()) {
                  err = "StoreOutput void or id mismatch";
                  return false;
                }
                if (!checkOperand(p.value)) return false;
                if (mod.instructions[p.value.id].type != mod.outputs[p.output.id].type) {
                  err = "StoreOutput value type mismatch";
                  return false;
                }
                return true;
              },
              [&](const LoadRuntimeUniform& p) {
                ValueType expected = ValueType::f32Ty(4u);
                switch (p.field) {
                  case RuntimeUniformField::RawFloat4:
                  case RuntimeUniformField::FfpPsTextureFactor:
                  case RuntimeUniformField::FfpPsStageConstant:
                  case RuntimeUniformField::FfpPsBumpEnvMat:
                  case RuntimeUniformField::FfpPsBumpEnvLum:
                  case RuntimeUniformField::ProgVsClipPlanes:
                  case RuntimeUniformField::FfpPsFogColor:
                    expected = ValueType::f32Ty(4u);
                    break;
                  case RuntimeUniformField::ProgVsHalfPixelFixup:
                    expected = ValueType::f32Ty(2u);
                    break;
                  case RuntimeUniformField::ProgVsPointSize:
                  case RuntimeUniformField::ProgVsPointSizeMin:
                  case RuntimeUniformField::ProgVsPointSizeMax:
                  case RuntimeUniformField::FfpPsFogStart:
                  case RuntimeUniformField::FfpPsFogEnd:
                  case RuntimeUniformField::FfpPsFogDensity:
                  case RuntimeUniformField::FsVolatileAlphaRef:
                  case RuntimeUniformField::SamplerLodBiasValue:
                    expected = ValueType::f32Ty(1u);
                    break;
                  case RuntimeUniformField::DrawVolatileVertexBaseIndex:
                    expected = ValueType::i32Ty(1u);
                    break;
                  case RuntimeUniformField::FfpVsScalarU32:
                  case RuntimeUniformField::ProgVsClipPlaneMask:
                  case RuntimeUniformField::FfpPsFogMode:
                  case RuntimeUniformField::FfpPsFogSource:
                  case RuntimeUniformField::DrawVolatileVsBoolMask:
                  case RuntimeUniformField::DrawVolatileVertexStreamOffset:
                  case RuntimeUniformField::DrawVolatileVertexStreamStride:
                  case RuntimeUniformField::DrawVolatileStreamInstanceDivisor:
                  case RuntimeUniformField::FsVolatileAlphaTest:
                  case RuntimeUniformField::FsVolatileSampleMask:
                  case RuntimeUniformField::FsVolatilePsBoolMask:
                    expected = ValueType::u32Ty(1u);
                    break;
                }
                if (inst.type != expected) {
                  err = "LoadRuntimeUniform result type mismatch for field";
                  return false;
                }
                return true;
              },
              [&](const LoadFunctionConstant&) {
                if (!mod.abiContract || !mod.abiContract->useFunctionConstants) {
                  err =
                      "LoadFunctionConstant requires abiContract with useFunctionConstants enabled";
                  return false;
                }
                const ValueType expected = ValueType::u32Ty(1u);
                if (inst.type != expected) {
                  err = "LoadFunctionConstant result type mismatch";
                  return false;
                }
                return true;
              },
              [&](const LoadVertexStream& p) {
                if (mod.stage != d3d9bc::D3DShaderStage::Vertex || !mod.abiContract ||
                    mod.abiContract->vertexFetchMode != VertexFetchMode::RawBufferPull) {
                  err = "LoadVertexStream requires Vertex stage in RawBufferPull mode";
                  return false;
                }
                if (!p.input.valid() || p.input.id >= mod.inputs.size() ||
                    inst.type != ValueType::f32Ty(4u)) {
                  err = "LoadVertexStream input id or result type mismatch";
                  return false;
                }
                return true;
              },
              [&](const Phi& p) {
                if (inst.type.isVoid()) {
                  err = "Phi cannot be void";
                  return false;
                }
                if (p.incoming.size() != cfg.preds[b].size()) {
                  err = "Phi incoming edge count does not match CFG predecessors";
                  return false;
                }
                std::set<u32> seenPreds;
                for (const auto& [predBb, inVal] : p.incoming) {
                  if (!predBb.valid() || predBb.id >= numBlocks) {
                    err = "Phi predecessor block id out of range";
                    return false;
                  }
                  if (std::find(cfg.preds[b].begin(), cfg.preds[b].end(), predBb.id) ==
                      cfg.preds[b].end()) {
                    err = "Phi incoming block is not a CFG predecessor";
                    return false;
                  }
                  if (!seenPreds.insert(predBb.id).second) {
                    err = "Phi contains duplicate predecessor";
                    return false;
                  }
                  if (auto r = checkValue(
                          inVal, predBb.id,
                          static_cast<u32>(mod.blocks[predBb.id].instIndices.size()), true);
                      !r) {
                    err = std::string(r.error());
                    return false;
                  }
                  if (mod.instructions[inVal.id].type != inst.type) {
                    err = "Phi incoming ValueType mismatch";
                    return false;
                  }
                }
                return true;
              },
          },
          inst.payload);

      if (!ok) {
        return reject(std::move(err), b, idx);
      }
    }

    if (const auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
      const u32 endPos = static_cast<u32>(bb.instIndices.size());
      if (auto r = checkValue(cbr->cond, b, endPos, false); !r) {
        return reject(std::string(r.error()), b);
      }
      if (mod.instructions[cbr->cond.id].type != ValueType::boolTy(1u)) {
        return reject("CondBranch condition must be scalar Bool", b);
      }
    }
  }

  {
    std::set<u32> usedLocs;
    if (mod.stage == D3DShaderStage::Pixel) {
      for (const auto& in : mod.inputs) {
        if (in.semantic == InputSemantic::VPos || in.semantic == InputSemantic::VFace ||
            in.semantic == InputSemantic::PointCoord) {
          continue;
        }
        if (!usedLocs.insert(in.locationIndex).second) {
          return reject("duplicate pixel input locationIndex");
        }
      }
    } else {
      for (const auto& outDecl : mod.outputs) {
        if (outDecl.semantic == OutputSemantic::Position ||
            outDecl.semantic == OutputSemantic::ClipDistance) {
          continue;
        }
        if (!usedLocs.insert(outDecl.locationIndex).second) {
          return reject("duplicate vertex output locationIndex");
        }
      }
    }
  }

  auto checkStructured = [&](auto& self, const std::vector<StructuredNode>& nodes) -> VerifyResult {
    for (const auto& node : nodes) {
      if (const auto* ifn = std::get_if<IfNode>(&node)) {
        if (!ifn->condBlock.valid() || ifn->condBlock.id >= numBlocks) {
          return reject("IfNode condBlock out of range");
        }
        const auto* cbr = std::get_if<CondBranch>(&mod.blocks[ifn->condBlock.id].terminator);
        if (!cbr) {
          return reject("IfNode condBlock terminator must be CondBranch", ifn->condBlock.id);
        }
        if (!ifn->cond.valid() || ifn->cond.id >= numInsts || ifn->cond != cbr->cond) {
          return reject("IfNode condition out of sync with CondBranch", ifn->condBlock.id);
        }
        if (auto r = self(self, ifn->thenBody); !r) return r;
        if (auto r = self(self, ifn->elseBody); !r) return r;
      } else if (const auto* ln = std::get_if<LoopNode>(&node)) {
        if (!ln->header.valid() || ln->header.id >= numBlocks) {
          return reject("LoopNode header out of range");
        }
        if (const auto* cbr = std::get_if<CondBranch>(&mod.blocks[ln->header.id].terminator)) {
          if (!ln->continueCond.valid() || ln->continueCond.id >= numInsts ||
              ln->continueCond != cbr->cond) {
            return reject("LoopNode continueCond out of sync with CondBranch", ln->header.id);
          }
        }
        if (auto r = self(self, ln->body); !r) return r;
      } else if (const auto* cn = std::get_if<CallNode>(&node)) {
        if (auto r = self(self, cn->body); !r) return r;
      } else if (const auto* bn = std::get_if<BreakNode>(&node)) {
        if (!bn->fromBlock.valid() || bn->fromBlock.id >= numBlocks || !bn->exitBlock.valid() ||
            bn->exitBlock.id >= numBlocks) {
          return reject("BreakNode block out of range");
        }
        if (bn->cond.has_value()) {
          if (!bn->condBlock.valid() || bn->condBlock.id >= numBlocks) {
            return reject("Conditional BreakNode condBlock out of range");
          }
          const auto* cbr = std::get_if<CondBranch>(&mod.blocks[bn->condBlock.id].terminator);
          if (!cbr) {
            return reject("Conditional BreakNode condBlock terminator must be CondBranch",
                          bn->condBlock.id);
          }
          if (!bn->cond->valid() || bn->cond->id >= numInsts || *bn->cond != cbr->cond) {
            return reject("BreakNode condition out of sync with CondBranch", bn->condBlock.id);
          }
        }
      }
    }
    return {};
  };
  if (auto r = checkStructured(checkStructured, mod.structuredBody); !r) {
    return r;
  }
  return {};
}

std::string dumpIrText(const IrModule& mod) {
  std::ostringstream out;
  out << "ir_module " << (mod.stage == D3DShaderStage::Vertex ? "vs" : "ps") << "_" << mod.major
      << "_" << mod.minor << " hash=0x" << std::hex << mod.hash << std::dec << "\n";
  for (const auto& bb : mod.blocks) {
    out << "bb" << bb.id.id << " (" << bb.label << "):\n";
    for (u32 idx : bb.instIndices) {
      const auto& inst = mod.instructions[idx];
      out << "  ";
      if (!inst.type.isVoid()) {
        out << "%" << inst.result.id << ": " << scalarTypeMslName(inst.type.scalar, inst.type.lanes)
            << " = ";
      }
      out << detail::formatInstDump(inst) << "\n";
    }
    std::visit(Overloaded{
                   [&](const Return&) { out << "  ret\n"; },
                   [&](const Branch& br) { out << "  br bb" << br.target.id << "\n"; },
                   [&](const CondBranch& cbr) {
                     out << "  condbr %" << cbr.cond.id << ", bb" << cbr.thenBlock.id << ", bb"
                         << cbr.elseBlock.id << "\n";
                   },
               },
               bb.terminator);
  }
  return out.str();
}

}  // namespace dxmt9::ir
