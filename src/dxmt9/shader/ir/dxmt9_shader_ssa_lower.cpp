// @formal-binding: domain=shader lean=Dxmt9Semantics.ShaderAluParitySemantics
// @formal-binding: domain=shader lean=Dxmt9D3dbcValidator.LowerValidator
#include "shader/ir/dxmt9_shader_d3dbc_trace.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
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
using translator::detail_::decodeDestModifier;
using translator::detail_::decodeRegisterIndex;
using translator::detail_::decodeRegisterRef;
using translator::detail_::decodeRegisterType;
using translator::detail_::decodeSourceModifier;
using translator::detail_::decodeSwizzle;
using translator::detail_::decodeWriteMask;
using translator::detail_::kD3DDeclUsageColor;
using translator::detail_::kD3DDeclUsageDepth;
using translator::detail_::kD3DDeclUsageFog;
using translator::detail_::kD3DDeclUsageNormal;
using translator::detail_::kD3DDeclUsagePosition;
using translator::detail_::kD3DDeclUsagePositionT;
using translator::detail_::kD3DDeclUsagePSize;
using translator::detail_::kD3DDeclUsageTexcoord;
using translator::detail_::opcodeWritesFirstOperand;
using translator::detail_::tokenHasRelativeAddressing;

struct RegKey {
  D3DRegisterKind kind = D3DRegisterKind::Unknown;
  u32 index = 0;
  auto operator<=>(const RegKey&) const = default;
};

InputSemantic classifyInputSemantic(D3DShaderStage stage, D3DRegisterKind kind, u32 regIndex,
                                    u32 usage, u32 usageIndex, bool hasDcl) {
  if (kind == D3DRegisterKind::MiscType) {
    return (regIndex == 0u) ? InputSemantic::VPos : InputSemantic::VFace;
  }
  if (stage == D3DShaderStage::Pixel) {
    if (hasDcl) {
      switch (shaders::classifySm3Varying(static_cast<u8>(usage), static_cast<u8>(usageIndex))) {
        case shaders::Sm3VaryingKind::Position0:
          return InputSemantic::VPos;
        case shaders::Sm3VaryingKind::PointSize0:
          return InputSemantic::PointSize;
        case shaders::Sm3VaryingKind::Color0:
        case shaders::Sm3VaryingKind::Color1:
          return InputSemantic::Color;
        case shaders::Sm3VaryingKind::Texcoord:
          return InputSemantic::Texcoord;
        case shaders::Sm3VaryingKind::Fog0:
          return InputSemantic::Fog;
        case shaders::Sm3VaryingKind::Extra:
          return (usage == kD3DDeclUsageColor) ? InputSemantic::Color : InputSemantic::Other;
      }
    }
    if (kind == D3DRegisterKind::Input) {
      return InputSemantic::Color;
    }
    if (kind == D3DRegisterKind::TexCoordOut) {
      return InputSemantic::Texcoord;
    }
    return InputSemantic::Other;
  }
  if (hasDcl) {
    switch (usage) {
      case kD3DDeclUsagePosition:
      case kD3DDeclUsagePositionT:
        return InputSemantic::Position;
      case kD3DDeclUsageNormal:
        return InputSemantic::Normal;
      case kD3DDeclUsageColor:
        return InputSemantic::Color;
      case kD3DDeclUsageTexcoord:
        return InputSemantic::Texcoord;
      case kD3DDeclUsageFog:
        return InputSemantic::Fog;
      case kD3DDeclUsagePSize:
        return InputSemantic::PointSize;
      default:
        return InputSemantic::Other;
    }
  }
  (void)usageIndex;
  return InputSemantic::Other;
}

// --- Lowering Builder -------------------------------------------------------

struct SsaBuilder {
  IrModule mod;
  std::vector<BlockId> blockStack;
  std::map<RegKey, ValueId> currentRegs;
  std::map<RegKey, ScratchId> scratchMap;
  std::map<u32, InputId> inputByReg;
  std::map<RegKey, OutputId> outputByReg;
  std::map<u32, SamplerId> samplerByReg;
  BlockId activeBlock{};
  bool activeTerminated = false;

  ValueId legacyTexmVal{};
  u32 legacyM3x3PadCount = 0u;
  u32 nextCallId = 1u;
  bool strictFloatEmulation = false;
  const std::map<RegKey, ValueId>* coissueReadRegs = nullptr;
  LowerTraceCollector* trace = nullptr;
  std::optional<std::pair<u32, u32>> lastStepDstReg;
  std::optional<u32> lastStepWrittenVal;

  static std::vector<std::array<u32, 3>> snapshotRegMap(const std::map<RegKey, ValueId>& m) {
    std::vector<std::array<u32, 3>> out;
    out.reserve(m.size());
    for (const auto& [k, v] : m) {
      if (v.valid()) {
        out.push_back({static_cast<u32>(k.kind), k.index, v.id});
      }
    }
    return out;
  }

  struct BreakEdge {
    BlockId predBlock{};
    std::map<RegKey, ValueId> regs;
    ValueId legacyTexm{};
    u32 legacyPadCount = 0u;
  };
  struct LoopScope {
    BlockId exitBlock{};
    std::vector<BreakEdge> breakEdges;
  };
  std::vector<LoopScope> loopStack;

  struct CallRetEdge {
    BlockId predBlock{};
    std::map<RegKey, ValueId> regs;
    ValueId legacyTexm{};
    u32 legacyPadCount = 0u;
  };
  struct CallScope {
    u32 callId = 0u;
    BlockId exitBlock{};
    std::vector<CallRetEdge> retEdges;
  };
  std::vector<CallScope> callStack;

  explicit SsaBuilder(const ShaderIR& decoded, bool strictFloat = false)
      : strictFloatEmulation(strictFloat) {
    mod.stage = decoded.stage;
    mod.major = decoded.major;
    mod.minor = decoded.minor;
    mod.hash = decoded.hash;
  }

  // Enforces D3D9 zero-times-non-finite (0 * Inf/NaN = 0) per lane.
  ValueId emitStrictMul4(ValueId lhs, ValueId rhs, PrecisionHint hint = PrecisionHint::Full) {
    ValueId zero4 = constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
    ValueId prod = emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, lhs, rhs}, hint);
    ValueId lZero = emitValue(ValueType::boolTy(4u), BinaryOp{BinaryKind::Eq, lhs, zero4}, hint);
    ValueId rZero = emitValue(ValueType::boolTy(4u), BinaryOp{BinaryKind::Eq, rhs, zero4}, hint);
    ValueId anyZero =
        emitValue(ValueType::boolTy(4u), BinaryOp{BinaryKind::Or, lZero, rZero}, hint);
    return emitValue(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Select, anyZero, zero4, prod},
                     hint);
  }

  ValueId emitStrictMul1(ValueId lhs, ValueId rhs, PrecisionHint hint = PrecisionHint::Full) {
    ValueId zero = constFloat(0.0f);
    ValueId prod = emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, lhs, rhs}, hint);
    ValueId lZero = emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, lhs, zero}, hint);
    ValueId rZero = emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, rhs, zero}, hint);
    ValueId anyZero =
        emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Or, lZero, rZero}, hint);
    return emitValue(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, anyZero, zero, prod},
                     hint);
  }

  ValueId emitDot3(ValueId a, ValueId rhs, PrecisionHint hint = PrecisionHint::Full) {
    if (strictFloatEmulation) {
      ValueId prod = emitStrictMul4(a, rhs, hint);
      ValueId x = emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 0u}, hint);
      ValueId y = emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 1u}, hint);
      ValueId z = emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 2u}, hint);
      ValueId xy = emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, x, y}, hint);
      return emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, xy, z}, hint);
    }
    return emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, a, rhs}, hint);
  }

  ValueId emitDot4(ValueId a, ValueId rhs, PrecisionHint hint = PrecisionHint::Full) {
    if (strictFloatEmulation) {
      ValueId prod = emitStrictMul4(a, rhs, hint);
      ValueId x = emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 0u}, hint);
      ValueId y = emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 1u}, hint);
      ValueId z = emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 2u}, hint);
      ValueId w = emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 3u}, hint);
      ValueId xy = emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, x, y}, hint);
      ValueId zw = emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, z, w}, hint);
      return emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, xy, zw}, hint);
    }
    return emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp4, a, rhs}, hint);
  }

  BlockId createBlock(std::string label) {
    BlockId id{static_cast<u32>(mod.blocks.size())};
    BasicBlock bb;
    bb.id = id;
    bb.label = std::move(label);
    bb.terminator = Return{};
    mod.blocks.push_back(std::move(bb));
    return id;
  }

  void setInsertBlock(BlockId bb) {
    activeBlock = bb;
    activeTerminated = false;
  }

  ValueId emitValue(ValueType ty, InstPayload payload, PrecisionHint hint = PrecisionHint::Full) {
    const u32 idx = static_cast<u32>(mod.instructions.size());
    ValueId res = ty.isVoid() ? ValueId{} : ValueId{idx};
    IrInstruction inst;
    inst.result = res;
    inst.type = ty;
    inst.precision = hint;
    inst.payload = std::move(payload);
    mod.instructions.push_back(std::move(inst));
    mod.blocks[activeBlock.id].instIndices.push_back(idx);
    return res;
  }

  ValueId emitPhi(BlockId targetBlock, ValueType ty,
                  std::vector<std::pair<BlockId, ValueId>> incoming,
                  PrecisionHint hint = PrecisionHint::Full) {
    const u32 idx = static_cast<u32>(mod.instructions.size());
    ValueId res{idx};
    IrInstruction inst;
    inst.result = res;
    inst.type = ty;
    inst.precision = hint;
    inst.payload = Phi{std::move(incoming)};
    mod.instructions.push_back(std::move(inst));
    auto& indices = mod.blocks[targetBlock.id].instIndices;
    auto insertPos = indices.begin();
    while (insertPos != indices.end() &&
           std::holds_alternative<Phi>(mod.instructions[*insertPos].payload)) {
      ++insertPos;
    }
    indices.insert(insertPos, idx);
    return res;
  }

  void emitVoid(InstPayload payload) {
    (void)emitValue(ValueType::voidTy(), std::move(payload), PrecisionHint::Full);
  }

  ValueId constFloat(float v) { return emitValue(ValueType::f32Ty(1u), ConstFloat{v}); }

  ValueId constFloat4(float x, float y, float z, float w) {
    return emitValue(ValueType::f32Ty(4u), ConstFloat4{{x, y, z, w}});
  }

  ValueId constInt(i32 v) { return emitValue(ValueType::i32Ty(1u), ConstInt{v}); }

  ValueId constBool(bool v) { return emitValue(ValueType::boolTy(1u), ConstBool{v}); }

  ValueId splat4(ValueId scalar) {
    const auto* inst = mod.getInst(scalar);
    if (inst && inst->type.lanes == 4u) {
      return scalar;
    }
    const PrecisionHint hint = inst ? inst->precision : PrecisionHint::Full;
    return emitValue(ValueType::f32Ty(4u), ConstructVec{{scalar, scalar, scalar, scalar}, 4u},
                     hint);
  }

  InputId ensureInput(u32 regIndex, D3DRegisterKind kind, InputSemantic sem, u32 usage,
                      u32 usageIndex, bool centroid) {
    const u32 key = (static_cast<u32>(kind) << 16) | (regIndex & 0xffffu);
    auto it = inputByReg.find(key);
    if (it != inputByReg.end()) {
      return it->second;
    }
    InputId id{static_cast<u32>(mod.inputs.size())};
    u32 loc = regIndex;
    auto isInputLocUsed = [&](u32 candidate) {
      for (const auto& existing : mod.inputs) {
        if (mod.stage == D3DShaderStage::Pixel && (existing.semantic == InputSemantic::VPos ||
                                                   existing.semantic == InputSemantic::VFace)) {
          continue;
        }
        if (existing.locationIndex == candidate) {
          return true;
        }
      }
      return false;
    };
    if (mod.stage == D3DShaderStage::Pixel && kind == D3DRegisterKind::TexCoordOut) {
      loc = (regIndex < 8u) ? (2u + regIndex) : (12u + (regIndex - 8u));
    } else if (mod.stage == D3DShaderStage::Pixel && kind == D3DRegisterKind::Input) {
      if (sem == InputSemantic::Color) {
        if (mod.major >= 3u) {
          loc = (usageIndex < 2u) ? usageIndex : (20u + usageIndex);
        } else {
          loc = regIndex;
        }
      } else if (sem == InputSemantic::Texcoord) {
        loc = (usageIndex < 8u) ? (2u + usageIndex) : (12u + (usageIndex - 8u));
      } else if (sem == InputSemantic::Fog) {
        loc = 10u;
      } else if (sem == InputSemantic::PointSize) {
        loc = 11u;
      } else if (sem != InputSemantic::VPos && sem != InputSemantic::VFace) {
        loc = 20u + usageIndex;
      }
    }
    if (mod.stage == D3DShaderStage::Pixel && sem != InputSemantic::VPos &&
        sem != InputSemantic::VFace) {
      if (isInputLocUsed(loc)) {
        loc = std::max(loc + 1u, 20u);
        while (isInputLocUsed(loc)) {
          ++loc;
        }
      }
    }
    InputDecl decl;
    decl.id = id;
    decl.registerIndex = regIndex;
    decl.locationIndex = loc;
    decl.semantic = sem;
    decl.usage = usage;
    decl.usageIndex = usageIndex;
    decl.centroid = centroid;
    decl.type = ValueType::f32Ty(4u);
    mod.inputs.push_back(decl);
    inputByReg[key] = id;
    return id;
  }

  OutputId ensureOutput(D3DRegisterKind kind, u32 regIndex, OutputSemantic sem, u32 usage,
                        u32 usageIndex) {
    RegKey rk{kind, regIndex};
    auto it = outputByReg.find(rk);
    if (it != outputByReg.end()) {
      return it->second;
    }
    OutputId id{static_cast<u32>(mod.outputs.size())};
    u32 loc = 0u;
    auto isOutputLocUsed = [&](u32 candidate) {
      for (const auto& existing : mod.outputs) {
        if (existing.semantic == OutputSemantic::Position) {
          continue;
        }
        if (existing.locationIndex == candidate) {
          return true;
        }
      }
      return false;
    };
    if (mod.stage == D3DShaderStage::Vertex) {
      switch (sem) {
        case OutputSemantic::Position:
          loc = 0u;
          break;
        case OutputSemantic::Color:
          loc = 0u;
          break;
        case OutputSemantic::SecondaryColor:
          loc = 1u;
          break;
        case OutputSemantic::Texcoord:
          loc = (usageIndex < 8u) ? (2u + usageIndex) : (12u + (usageIndex - 8u));
          break;
        case OutputSemantic::Fog:
          loc = 10u;
          break;
        case OutputSemantic::PointSize:
          loc = 11u;
          break;
        default:
          loc = 20u + usageIndex;
          break;
      }
      if (sem != OutputSemantic::Position && isOutputLocUsed(loc)) {
        loc = std::max(loc + 1u, 20u);
        while (isOutputLocUsed(loc)) {
          ++loc;
        }
      }
    } else {
      loc = regIndex;
    }
    OutputDecl decl;
    decl.id = id;
    decl.registerIndex = regIndex;
    decl.locationIndex = loc;
    decl.semantic = sem;
    decl.usage = usage;
    decl.usageIndex = usageIndex;
    decl.originKind = kind;
    decl.type = (sem == OutputSemantic::Depth || sem == OutputSemantic::Fog ||
                 sem == OutputSemantic::PointSize)
                    ? ValueType::f32Ty(1u)
                    : ValueType::f32Ty(4u);
    mod.outputs.push_back(decl);
    outputByReg[rk] = id;
    return id;
  }

  SamplerId ensureSampler(u32 index, core::TextureType texType) {
    auto it = samplerByReg.find(index);
    if (it != samplerByReg.end()) {
      return it->second;
    }
    SamplerId id{static_cast<u32>(mod.samplers.size())};
    mod.samplers.push_back(SamplerDecl{id, index, texType});
    samplerByReg[index] = id;
    return id;
  }

  D3DRegisterRef resolveTokenReg(u32 token) const {
    auto reg = decodeRegisterRef(token, mod.stage);
    if (mod.stage == D3DShaderStage::Pixel && mod.major == 1u &&
        reg.kind == D3DRegisterKind::TexCoordOut) {
      reg.index = std::min<u32>(reg.index, 7u);
    }
    return reg;
  }

  ValueId readLoopInt() {
    RegKey rk{D3DRegisterKind::Loop, 0u};
    auto it = currentRegs.find(rk);
    if (it != currentRegs.end()) {
      return it->second;
    }
    ValueId z = constInt(0);
    currentRegs[rk] = z;
    return z;
  }

  ValueId constBool4(bool v) {
    ValueId b1 = constBool(v);
    return emitValue(ValueType::boolTy(4u), ConstructVec{{b1, b1, b1, b1}, 4u});
  }

  ValueId readPredVec(u32 predIdx) {
    RegKey rk{D3DRegisterKind::Predicate, predIdx};
    auto it = currentRegs.find(rk);
    if (it != currentRegs.end()) {
      return it->second;
    }
    ValueId f = constBool4(false);
    currentRegs[rk] = f;
    return f;
  }

  ValueId readPredMaskForToken(u32 predToken) {
    const u32 predIdx = predToken ? decodeRegisterIndex(predToken) : 0u;
    ValueId pv = readPredVec(predIdx);
    if (predToken != 0u) {
      const auto swz = decodeSwizzle(predToken);
      if (swz != std::array<u8, 4>{0u, 1u, 2u, 3u}) {
        pv = emitValue(ValueType::boolTy(4u), Swizzle{pv, swz});
      }
      if (decodeSourceModifier(predToken) == 13u /* D3DSPSM_NOT */) {
        pv = emitValue(ValueType::boolTy(4u), UnaryOp{UnaryKind::Not, pv});
      }
    }
    return pv;
  }

  ValueId readPredBool(u32 predIdx, u32 predToken = 0u) {
    ValueId pv = predToken != 0u ? readPredMaskForToken(predToken) : readPredVec(predIdx);
    return emitValue(ValueType::boolTy(1u), ExtractLane{pv, 0u});
  }

  static ValueType regKeyValueType(const RegKey& rk) noexcept {
    if (rk.kind == D3DRegisterKind::Loop) {
      return ValueType::i32Ty(1u);
    }
    if (rk.kind == D3DRegisterKind::Predicate) {
      return ValueType::boolTy(4u);
    }
    return ValueType::f32Ty(4u);
  }

  ValueId typedDefaultForRegKey(const RegKey& rk) {
    if (rk.kind == D3DRegisterKind::Loop) {
      return constInt(0);
    }
    if (rk.kind == D3DRegisterKind::Predicate) {
      return constBool4(false);
    }
    if (mod.stage == D3DShaderStage::Pixel && mod.major == 1u &&
        rk.kind == D3DRegisterKind::TexCoordOut) {
      const InputId inId =
          ensureInput(rk.index, D3DRegisterKind::TexCoordOut, InputSemantic::Texcoord,
                      kD3DDeclUsageTexcoord, rk.index, false);
      return emitValue(ValueType::f32Ty(4u), LoadInput{inId});
    }
    if (mod.stage == D3DShaderStage::Vertex && rk.kind == D3DRegisterKind::AttrOut) {
      return constFloat4(0.0f, 0.0f, 0.0f, 1.0f);
    }
    return constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
  }

  void mergePredStatesIntoBlock(
      BlockId targetBlock,
      const std::vector<std::pair<BlockId, std::map<RegKey, ValueId>>>& edges) {
    if (edges.empty()) {
      currentRegs.clear();
      return;
    }
    if (edges.size() == 1u) {
      currentRegs = edges[0].second;
      return;
    }
    std::set<RegKey> allKeys;
    for (const auto& [_, regMap] : edges) {
      for (const auto& [k, _2] : regMap) {
        allKeys.insert(k);
      }
    }
    std::map<RegKey, ValueId> merged;
    const BlockId savedActive = activeBlock;
    const bool savedTerm = activeTerminated;
    for (const auto& k : allKeys) {
      std::vector<std::pair<BlockId, ValueId>> phiIn;
      phiIn.reserve(edges.size());
      ValueId firstVal{};
      bool allSame = true;
      for (const auto& [predBb, regMap] : edges) {
        auto it = regMap.find(k);
        ValueId val{};
        if (it != regMap.end()) {
          val = it->second;
        } else {
          setInsertBlock(predBb);
          val = typedDefaultForRegKey(k);
        }
        if (phiIn.empty()) {
          firstVal = val;
        } else if (val != firstVal) {
          allSame = false;
        }
        phiIn.push_back({predBb, val});
      }
      if (allSame && firstVal.valid()) {
        merged[k] = firstVal;
      } else {
        PrecisionHint phiHint = PrecisionHint::Partial;
        for (const auto& [_, inV] : phiIn) {
          const auto* inInst = mod.getInst(inV);
          if (!inInst || inInst->precision != PrecisionHint::Partial) {
            phiHint = PrecisionHint::Full;
            break;
          }
        }
        setInsertBlock(targetBlock);
        merged[k] = emitPhi(targetBlock, regKeyValueType(k), std::move(phiIn), phiHint);
      }
    }
    activeBlock = savedActive;
    activeTerminated = savedTerm;
    currentRegs = std::move(merged);
  }

  ValueId readRegister(const D3DRegisterRef& reg, std::optional<ValueId> relAddr) {
    if (relAddr.has_value()) {
      if (reg.kind == D3DRegisterKind::ConstFloat) {
        mod.hasRelativeConstReads = true;
        return emitValue(ValueType::f32Ty(4u), LoadConstFloat{reg.index, relAddr});
      }
      if (auto sIt = scratchMap.find({reg.kind, 0u}); sIt != scratchMap.end()) {
        ValueId baseIdx = constInt(static_cast<i32>(reg.index));
        ValueId effIdx =
            emitValue(ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, baseIdx, *relAddr});
        return emitValue(ValueType::f32Ty(4u), LoadScratch{sIt->second, effIdx});
      }
      if (reg.kind == D3DRegisterKind::Input ||
          (mod.stage == D3DShaderStage::Pixel && reg.kind == D3DRegisterKind::TexCoordOut)) {
        // SM 3.0 allows relative indexing of declared input registers (v#[aL]
        // / v#[a0.x]). Lower as a pure-SSA select chain over the declared
        // inputs so both MSL and AIR emitters handle it without stack spill
        // and varying liveness retains every reachable input slot.
        ValueId baseIdx = constInt(static_cast<i32>(reg.index));
        ValueId effIdx =
            emitValue(ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, baseIdx, *relAddr});
        ValueId acc = constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
        for (const auto& [key, inId] : inputByReg) {
          if (static_cast<D3DRegisterKind>(key >> 16) != reg.kind) {
            continue;
          }
          const u32 regIdx = key & 0xffffu;
          ValueId eq =
              emitValue(ValueType::boolTy(1u),
                        BinaryOp{BinaryKind::Eq, effIdx, constInt(static_cast<i32>(regIdx))});
          ValueId val = emitValue(ValueType::f32Ty(4u), LoadInput{inId});
          acc = emitValue(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Select, eq, val, acc});
        }
        return acc;
      }
      mod.hasUnsupportedLowering = true;
      mod.diagnostic =
          "unsupported relative register read (kind=" + std::to_string(static_cast<u32>(reg.kind)) +
          ")";
      return constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    if (reg.kind == D3DRegisterKind::ConstFloat) {
      if (!mod.hasRuntimeConstWrites) {
        if (auto defIt = mod.defFloats.find(reg.index); defIt != mod.defFloats.end()) {
          const auto& v = defIt->second;
          return constFloat4(v[0], v[1], v[2], v[3]);
        }
      }
      return emitValue(ValueType::f32Ty(4u), LoadConstFloat{reg.index, std::nullopt});
    }
    if (reg.kind == D3DRegisterKind::ConstInt) {
      if (auto defIt = mod.defInts.find(reg.index); defIt != mod.defInts.end()) {
        const auto& v = defIt->second;
        return constFloat4(static_cast<float>(v[0]), static_cast<float>(v[1]),
                           static_cast<float>(v[2]), static_cast<float>(v[3]));
      }
      ValueId iv = emitValue(ValueType::i32Ty(4u), LoadConstInt{reg.index});
      std::array<ValueId, 4> elems{};
      for (u8 c = 0; c < 4u; ++c) {
        ValueId lane = emitValue(ValueType::i32Ty(1u), ExtractLane{iv, c});
        elems[c] = emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::IntToFloat, lane});
      }
      return emitValue(ValueType::f32Ty(4u), ConstructVec{elems, 4u});
    }
    if (reg.kind == D3DRegisterKind::ConstBool) {
      if (auto defIt = mod.defBools.find(reg.index); defIt != mod.defBools.end()) {
        float bvLiteral = defIt->second ? 1.0f : 0.0f;
        return constFloat4(bvLiteral, bvLiteral, bvLiteral, bvLiteral);
      }
      ValueId bv = emitValue(ValueType::boolTy(1u), LoadConstBool{reg.index});
      ValueId f1 = emitValue(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, bv,
                                                             constFloat(1.0f), constFloat(0.0f)});
      return splat4(f1);
    }
    if (reg.kind == D3DRegisterKind::Predicate) {
      ValueId pv = readPredVec(reg.index);
      return emitValue(ValueType::f32Ty(4u),
                       TernaryOp{TernaryKind::Select, pv, constFloat4(1.0f, 1.0f, 1.0f, 1.0f),
                                 constFloat4(0.0f, 0.0f, 0.0f, 0.0f)});
    }
    if (reg.kind == D3DRegisterKind::Loop) {
      ValueId li = readLoopInt();
      ValueId lf = emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::IntToFloat, li});
      return splat4(lf);
    }
    if (mod.stage == D3DShaderStage::Pixel && reg.kind == D3DRegisterKind::TexCoordOut) {
      RegKey tk{D3DRegisterKind::TexCoordOut, reg.index};
      const auto& readRegs = coissueReadRegs ? *coissueReadRegs : currentRegs;
      if (auto it = readRegs.find(tk); it != readRegs.end()) {
        return it->second;
      }
      const InputSemantic sem = classifyInputSemantic(mod.stage, reg.kind, reg.index,
                                                      kD3DDeclUsageTexcoord, reg.index, false);
      InputId inId = ensureInput(reg.index, reg.kind, sem, kD3DDeclUsageTexcoord, reg.index, false);
      ValueId loaded = emitValue(ValueType::f32Ty(4u), LoadInput{inId});
      if (mod.major == 1u && !coissueReadRegs) {
        currentRegs[tk] = loaded;
      }
      return loaded;
    }
    if (reg.kind == D3DRegisterKind::Input || reg.kind == D3DRegisterKind::MiscType) {
      const u32 key = (static_cast<u32>(reg.kind) << 16) | (reg.index & 0xffffu);
      if (auto it = inputByReg.find(key); it != inputByReg.end()) {
        return emitValue(ValueType::f32Ty(4u), LoadInput{it->second});
      }
      if (mod.stage == D3DShaderStage::Pixel && mod.major >= 3u &&
          reg.kind == D3DRegisterKind::Input) {
        // Undeclared ps_3_0 input register read: mark usage = 0xffu so neither
        // liveness nor MSL/AIR emitters alias it onto a real D3DDECLUSAGE.
        InputId inId =
            ensureInput(reg.index, reg.kind, InputSemantic::Other, 0xffu, reg.index, false);
        return emitValue(ValueType::f32Ty(4u), LoadInput{inId});
      }
      const InputSemantic sem = classifyInputSemantic(mod.stage, reg.kind, reg.index,
                                                      kD3DDeclUsageTexcoord, reg.index, false);
      InputId inId = ensureInput(reg.index, reg.kind, sem, kD3DDeclUsageTexcoord, reg.index, false);
      return emitValue(ValueType::f32Ty(4u), LoadInput{inId});
    }

    if (auto sIt = scratchMap.find({reg.kind, 0u}); sIt != scratchMap.end()) {
      return emitValue(ValueType::f32Ty(4u),
                       LoadScratch{sIt->second, constInt(static_cast<i32>(reg.index))});
    }

    RegKey rk{reg.kind, reg.index};
    const auto& readRegs = coissueReadRegs ? *coissueReadRegs : currentRegs;
    auto it = readRegs.find(rk);
    if (it != readRegs.end()) {
      return it->second;
    }
    ValueId zero = constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
    if (!coissueReadRegs) {
      currentRegs[rk] = zero;
    }
    return zero;
  }

  ValueId readConstIntScalar(u32 index, u8 lane) {
    if (auto defIt = mod.defInts.find(index); defIt != mod.defInts.end()) {
      return constInt(defIt->second[lane & 3u]);
    }
    ValueId iv = emitValue(ValueType::i32Ty(4u), LoadConstInt{index});
    return emitValue(ValueType::i32Ty(1u), ExtractLane{iv, static_cast<u8>(lane & 3u)});
  }

  void writeRegister(const D3DRegisterRef& reg, std::optional<ValueId> relAddr, ValueId val,
                     u8 writeMask, PrecisionHint hint) {
    if (writeMask == 0u) {
      return;
    }
    if (reg.kind == D3DRegisterKind::Loop) {
      ValueId rounded = emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Round, val}, hint);
      ValueId lane = emitValue(ValueType::f32Ty(1u), ExtractLane{rounded, 0u}, hint);
      ValueId loopVal = emitValue(ValueType::i32Ty(1u), UnaryOp{UnaryKind::FloatToInt, lane}, hint);
      currentRegs[{D3DRegisterKind::Loop, 0u}] = loopVal;
      if (trace) {
        lastStepDstReg = std::pair<u32, u32>{static_cast<u32>(reg.kind), reg.index};
        lastStepWrittenVal = loopVal.id;
      }
      return;
    }
    if (reg.kind == D3DRegisterKind::Address) {
      const auto roundOp = shaders::generated::resolveAddressRoundMode(mod.major) ==
                                   shaders::generated::AddressRoundMode::Floor
                               ? UnaryKind::Floor
                               : UnaryKind::Round;
      ValueId rounded = emitValue(ValueType::f32Ty(4u), UnaryOp{roundOp, val}, hint);
      RegKey rk{reg.kind, reg.index};
      auto prevIt = currentRegs.find(rk);
      ValueId merged = rounded;
      if (writeMask != 0xfu) {
        ValueId base =
            (prevIt != currentRegs.end()) ? prevIt->second : constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
        merged = emitValue(ValueType::f32Ty(4u), WriteMaskMerge{base, rounded, writeMask}, hint);
      }
      currentRegs[rk] = merged;
      if (trace) {
        lastStepDstReg = std::pair<u32, u32>{static_cast<u32>(reg.kind), reg.index};
        lastStepWrittenVal = merged.id;
      }
      return;
    }
    if (relAddr.has_value()) {
      if (auto sIt = scratchMap.find({reg.kind, 0u}); sIt != scratchMap.end()) {
        ValueId baseIdx = constInt(static_cast<i32>(reg.index));
        ValueId effIdx =
            emitValue(ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, baseIdx, *relAddr});
        emitVoid(StoreScratch{sIt->second, effIdx, val, writeMask});
        if (trace) {
          lastStepDstReg = std::pair<u32, u32>{static_cast<u32>(reg.kind), reg.index};
          lastStepWrittenVal = std::nullopt;
        }
        return;
      }
      mod.hasUnsupportedLowering = true;
      mod.diagnostic = "unsupported relative destination write";
      return;
    }
    if (auto sIt = scratchMap.find({reg.kind, 0u}); sIt != scratchMap.end()) {
      emitVoid(StoreScratch{sIt->second, constInt(static_cast<i32>(reg.index)), val, writeMask});
      if (trace) {
        lastStepDstReg = std::pair<u32, u32>{static_cast<u32>(reg.kind), reg.index};
        lastStepWrittenVal = std::nullopt;
      }
      return;
    }

    D3DRegisterRef effectiveReg = reg;
    if (mod.stage == D3DShaderStage::Vertex) {
      if (reg.kind == D3DRegisterKind::RastOut) {
        if (reg.index == 0u) {
          ensureOutput(reg.kind, 0u, OutputSemantic::Position, kD3DDeclUsagePosition, 0u);
        } else if (reg.index == 1u) {
          ensureOutput(reg.kind, 1u, OutputSemantic::Fog, kD3DDeclUsageFog, 0u);
        } else if (reg.index == 2u) {
          ensureOutput(reg.kind, 2u, OutputSemantic::PointSize, kD3DDeclUsagePSize, 0u);
        }
      } else if (reg.kind == D3DRegisterKind::AttrOut) {
        ensureOutput(reg.kind, reg.index,
                     reg.index == 0u ? OutputSemantic::Color : OutputSemantic::SecondaryColor,
                     kD3DDeclUsageColor, reg.index);
      } else if (reg.kind == D3DRegisterKind::TexCoordOut) {
        if (outputByReg.find({reg.kind, reg.index}) == outputByReg.end()) {
          ensureOutput(reg.kind, reg.index, OutputSemantic::Texcoord, kD3DDeclUsageTexcoord,
                       reg.index);
        }
      } else if (reg.kind == D3DRegisterKind::DepthOut) {
        mod.hasUnsupportedLowering = true;
        mod.diagnostic = "vertex depth output register is invalid";
        return;
      }
    } else {
      if (mod.major == 1u && reg.kind == D3DRegisterKind::ColorOut && reg.index == 0u) {
        // SM 1.x pixel shaders alias oC0 writes into r0 and read r0 at epilogue.
        ensureOutput(D3DRegisterKind::ColorOut, 0u, OutputSemantic::Color, kD3DDeclUsageColor, 0u);
        effectiveReg.kind = D3DRegisterKind::Temp;
        effectiveReg.index = 0u;
      } else if (reg.kind == D3DRegisterKind::ColorOut) {
        ensureOutput(reg.kind, reg.index, OutputSemantic::Color, kD3DDeclUsageColor, reg.index);
      } else if (reg.kind == D3DRegisterKind::DepthOut) {
        ensureOutput(reg.kind, 0u, OutputSemantic::Depth, kD3DDeclUsageDepth, 0u);
      }
      // Note: ps_1_x TexCoordOut writes target mutable t# registers only, never OutputDecl.
    }

    RegKey rk{effectiveReg.kind, effectiveReg.index};
    if (writeMask == 0xfu) {
      currentRegs[rk] = val;
      if (trace) {
        lastStepDstReg =
            std::pair<u32, u32>{static_cast<u32>(effectiveReg.kind), effectiveReg.index};
        lastStepWrittenVal = val.id;
      }
      return;
    }
    auto prevIt = currentRegs.find(rk);
    ValueId base = (prevIt != currentRegs.end()) ? prevIt->second : typedDefaultForRegKey(rk);
    ValueId merged = emitValue(ValueType::f32Ty(4u), WriteMaskMerge{base, val, writeMask}, hint);
    currentRegs[rk] = merged;
    if (trace) {
      lastStepDstReg = std::pair<u32, u32>{static_cast<u32>(effectiveReg.kind), effectiveReg.index};
      lastStepWrittenVal = merged.id;
    }
  }

  std::optional<ValueId> evalRelAddr(const D3DDecodedInstruction& inst, size_t opIdx) {
    if (opIdx >= inst.relAddrTokens.size() || inst.relAddrTokens[opIdx] == 0u) {
      return std::nullopt;
    }
    const u32 relTok = inst.relAddrTokens[opIdx];
    const auto relReg = decodeRegisterRef(relTok, mod.stage);
    if (relReg.kind == D3DRegisterKind::Loop) {
      return readLoopInt();
    }
    const auto relSwz = decodeSwizzle(relTok);
    ValueId relVec = readRegister(relReg, std::nullopt);
    ValueId relLane =
        emitValue(ValueType::f32Ty(1u), ExtractLane{relVec, static_cast<u8>(relSwz[0] & 3u)});
    return emitValue(ValueType::i32Ty(1u), UnaryOp{UnaryKind::FloatToInt, relLane});
  }

  ValueId applySrcMod(ValueId val, u32 modCode, PrecisionHint hint) {
    switch (modCode) {
      case 0u:
        return val;
      case 1u:
        return emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, val}, hint);
      case 2u:
        return emitValue(ValueType::f32Ty(4u),
                         BinaryOp{BinaryKind::Sub, val, constFloat4(0.5f, 0.5f, 0.5f, 0.5f)}, hint);
      case 3u: {
        ValueId b =
            emitValue(ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Sub, val, constFloat4(0.5f, 0.5f, 0.5f, 0.5f)}, hint);
        return emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, b}, hint);
      }
      case 4u: {
        ValueId s =
            emitValue(ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Mul, val, constFloat4(2.0f, 2.0f, 2.0f, 2.0f)}, hint);
        return emitValue(ValueType::f32Ty(4u),
                         BinaryOp{BinaryKind::Sub, s, constFloat4(1.0f, 1.0f, 1.0f, 1.0f)}, hint);
      }
      case 5u: {
        ValueId s =
            emitValue(ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Mul, val, constFloat4(2.0f, 2.0f, 2.0f, 2.0f)}, hint);
        ValueId b =
            emitValue(ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Sub, s, constFloat4(1.0f, 1.0f, 1.0f, 1.0f)}, hint);
        return emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, b}, hint);
      }
      case 6u:
        return emitValue(ValueType::f32Ty(4u),
                         BinaryOp{BinaryKind::Sub, constFloat4(1.0f, 1.0f, 1.0f, 1.0f), val}, hint);
      case 7u:
        return emitValue(ValueType::f32Ty(4u),
                         BinaryOp{BinaryKind::Mul, val, constFloat4(2.0f, 2.0f, 2.0f, 2.0f)}, hint);
      case 8u: {
        ValueId s =
            emitValue(ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Mul, val, constFloat4(2.0f, 2.0f, 2.0f, 2.0f)}, hint);
        return emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, s}, hint);
      }
      case 9u: {
        ValueId z = emitValue(ValueType::f32Ty(1u), ExtractLane{val, 2u}, hint);
        ValueId rcpZ = emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, z}, hint);
        ValueId z4 = splat4(rcpZ);
        return emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, val, z4}, hint);
      }
      case 10u: {
        ValueId w = emitValue(ValueType::f32Ty(1u), ExtractLane{val, 3u}, hint);
        ValueId rcpW = emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, w}, hint);
        ValueId w4 = splat4(rcpW);
        return emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, val, w4}, hint);
      }
      case 11u:
        return emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, val}, hint);
      case 12u: {
        ValueId a = emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, val}, hint);
        return emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, a}, hint);
      }
      case 13u: {
        ValueId zero4 = constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
        ValueId one4 = constFloat4(1.0f, 1.0f, 1.0f, 1.0f);
        ValueId ne = emitValue(ValueType::boolTy(4u), BinaryOp{BinaryKind::Ne, val, zero4}, hint);
        return emitValue(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Select, ne, zero4, one4},
                         hint);
      }
      default:
        mod.hasUnsupportedLowering = true;
        mod.diagnostic = "unsupported D3D source modifier";
        return val;
    }
  }

  ValueId readSrcWithRegOverride(const D3DDecodedInstruction& inst, size_t opIdx,
                                 const D3DRegisterRef& reg, PrecisionHint hint,
                                 bool clampSm1Constants = true) {
    if (opIdx >= inst.operands.size()) {
      mod.hasUnsupportedLowering = true;
      mod.diagnostic = "missing source operand";
      return constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    const u32 tok = inst.operands[opIdx];
    const auto swz = decodeSwizzle(tok);
    const u32 srcMod = decodeSourceModifier(tok);
    auto relAddr = evalRelAddr(inst, opIdx);
    ValueId raw = readRegister(reg, relAddr);
    if (clampSm1Constants && mod.stage == D3DShaderStage::Pixel && mod.major == 1u &&
        reg.kind == D3DRegisterKind::ConstFloat) {
      raw = emitValue(ValueType::f32Ty(4u),
                      BinaryOp{BinaryKind::Min, raw, constFloat4(1.0f, 1.0f, 1.0f, 1.0f)}, hint);
      raw =
          emitValue(ValueType::f32Ty(4u),
                    BinaryOp{BinaryKind::Max, raw, constFloat4(-1.0f, -1.0f, -1.0f, -1.0f)}, hint);
    }
    ValueId swizzled = raw;
    if (swz[0] != 0u || swz[1] != 1u || swz[2] != 2u || swz[3] != 3u) {
      swizzled =
          emitValue(ValueType::f32Ty(4u), Swizzle{raw, {swz[0], swz[1], swz[2], swz[3]}, 4u}, hint);
    }
    return applySrcMod(swizzled, srcMod, hint);
  }

  ValueId readSrc(const D3DDecodedInstruction& inst, size_t opIdx, PrecisionHint hint,
                  bool clampSm1Constants = true) {
    if (opIdx >= inst.operands.size()) {
      mod.hasUnsupportedLowering = true;
      mod.diagnostic = "missing source operand";
      return constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    return readSrcWithRegOverride(inst, opIdx, resolveTokenReg(inst.operands[opIdx]), hint,
                                  clampSm1Constants);
  }

  ValueId readSrcScalar(const D3DDecodedInstruction& inst, size_t opIdx, PrecisionHint hint,
                        bool clampSm1Constants = true) {
    ValueId v = readSrc(inst, opIdx, hint, clampSm1Constants);
    return emitValue(ValueType::f32Ty(1u), ExtractLane{v, 0u}, hint);
  }
};

enum class RegionStop : u8 {
  End,
  ElseOrEndIf,
  EndLoopOrRep,
  CallEnd,
};

struct LowerCursor {
  size_t pc = 0;
};

struct RegionResult {
  bool endedWithReturn = false;
  std::vector<StructuredNode> nodes;
};

RegionResult lowerRange(SsaBuilder& b, const ShaderIR& decoded, LowerCursor& cur, RegionStop stop,
                        std::vector<LowerTraceNodeRec>* traceNodes = nullptr);

BinaryKind compareOpFromControls(u32 controls) noexcept {
  return static_cast<BinaryKind>(shaders::generated::d3dbcCompareControlToBinOpOrd(controls));
}

bool ssaOpcodeWritesFirstOperand(u32 op) noexcept {
  return shaders::generated::d3dbcSsaOpcodeWritesFirstOperand(op);
}

void lowerSingleInstruction(SsaBuilder& b, const ShaderIR& decoded,
                            const D3DDecodedInstruction& inst) {
  const u32 op = inst.opcode;
  const bool hasDst = ssaOpcodeWritesFirstOperand(op) && !inst.operands.empty();
  const u32 dstToken = hasDst ? inst.operands[0] : 0u;
  const u32 dstMod = hasDst ? decodeDestModifier(dstToken) : 0u;
  const PrecisionHint hint = ((dstMod & 0x2u) != 0u) ? PrecisionHint::Partial : PrecisionHint::Full;
  const bool saturateDst = (dstMod & 0x1u) != 0u;

  auto emitFinalWrite = [&](ValueId val) {
    if (!hasDst) {
      return;
    }
    const auto dst = b.resolveTokenReg(dstToken);
    const u8 mask = static_cast<u8>(shaders::generated::d3dbcResolveEffectiveWriteMask(
        decodeWriteMask(dstToken), static_cast<u32>(dst.kind), dst.index));
    ValueId shiftedVal = val;
    if (decoded.stage == D3DShaderStage::Pixel && decoded.major == 1u) {
      const u32 shiftCode = (dstToken >> 24) & 0xfu;
      const float scale = shaders::generated::kPs1ResultShiftScaleTable[shiftCode];
      if (scale != 1.0f) {
        shiftedVal = b.emitValue(
            ValueType::f32Ty(4u),
            BinaryOp{BinaryKind::Mul, shiftedVal, b.constFloat4(scale, scale, scale, scale)}, hint);
      }
    }
    ValueId finalVal = saturateDst ? b.emitValue(ValueType::f32Ty(4u),
                                                 UnaryOp{UnaryKind::Saturate, shiftedVal}, hint)
                                   : shiftedVal;
    auto rel = b.evalRelAddr(inst, 0u);
    if (inst.predicated && inst.predicateToken != 0u) {
      ValueId predMask = b.readPredMaskForToken(inst.predicateToken);
      ValueId prevVal = b.readRegister(dst, rel);
      finalVal = b.emitValue(ValueType::f32Ty(4u),
                             TernaryOp{TernaryKind::Select, predMask, finalVal, prevVal}, hint);
    }
    b.writeRegister(dst, rel, finalVal, mask, hint);
  };

  auto legacyStageIndex = [&]() -> u32 {
    if (inst.operands.empty()) {
      b.mod.hasUnsupportedLowering = true;
      b.mod.diagnostic = "legacy texture opcode missing stage operand";
      return 0u;
    }
    return std::min<u32>(decodeRegisterIndex(inst.operands[0]), core::kMaxTextureStages - 1u);
  };

  auto sampleTextureStage = [&](u32 sampIdx, ValueId coord, SampleKind kind,
                                std::optional<ValueId> biasOrLod, std::optional<ValueId> ddx,
                                std::optional<ValueId> ddy, bool allowPs1StageProjection = false,
                                std::optional<ValueId> ps1BumpDelta = std::nullopt) -> ValueId {
    const auto texType = sampIdx < decoded.samplerTextureTypes.size()
                             ? decoded.samplerTextureTypes[sampIdx]
                             : core::TextureType::TwoD;
    SamplerId sampId = b.ensureSampler(sampIdx, texType);
    SampleTex payload{};
    payload.sampler = sampId;
    payload.kind = kind;
    payload.coord = coord;
    payload.biasOrLod = biasOrLod;
    payload.ddx = ddx;
    payload.ddy = ddy;
    payload.ps1BumpDelta = ps1BumpDelta;
    payload.allowPs1StageProjection = allowPs1StageProjection;
    return b.emitValue(ValueType::f32Ty(4u), std::move(payload), hint);
  };

  auto computeBumpDelta = [&](u32 stage, ValueId bump) -> ValueId {
    ValueId mat = b.emitValue(
        ValueType::f32Ty(4u),
        LoadRuntimeUniform{RuntimeUniformSource::FfpPsConsts, RuntimeUniformField::FfpPsBumpEnvMat,
                           static_cast<u16>(stage)},
        hint);
    ValueId bx = b.emitValue(ValueType::f32Ty(1u), ExtractLane{bump, 0u}, hint);
    ValueId by = b.emitValue(ValueType::f32Ty(1u), ExtractLane{bump, 1u}, hint);
    ValueId m00 = b.emitValue(ValueType::f32Ty(1u), ExtractLane{mat, 0u}, hint);
    ValueId m01 = b.emitValue(ValueType::f32Ty(1u), ExtractLane{mat, 1u}, hint);
    ValueId m10 = b.emitValue(ValueType::f32Ty(1u), ExtractLane{mat, 2u}, hint);
    ValueId m11 = b.emitValue(ValueType::f32Ty(1u), ExtractLane{mat, 3u}, hint);
    ValueId du0 = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, m00, bx}, hint);
    ValueId du1 = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, m10, by}, hint);
    ValueId du = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, du0, du1}, hint);
    ValueId dv0 = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, m01, bx}, hint);
    ValueId dv1 = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, m11, by}, hint);
    ValueId dv = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, dv0, dv1}, hint);
    return b.emitValue(ValueType::f32Ty(4u),
                       ConstructVec{{du, dv, b.constFloat(0.0f), b.constFloat(0.0f)}, 4u}, hint);
  };

  auto computeBumpCoord = [&](u32 stage, ValueId base, ValueId bump) -> ValueId {
    ValueId delta = computeBumpDelta(stage, bump);
    ValueId du = b.emitValue(ValueType::f32Ty(1u), ExtractLane{delta, 0u}, hint);
    ValueId dv = b.emitValue(ValueType::f32Ty(1u), ExtractLane{delta, 1u}, hint);
    ValueId u0 = b.emitValue(ValueType::f32Ty(1u), ExtractLane{base, 0u}, hint);
    ValueId v0 = b.emitValue(ValueType::f32Ty(1u), ExtractLane{base, 1u}, hint);
    ValueId uOut = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, u0, du}, hint);
    ValueId vOut = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, v0, dv}, hint);
    return b.emitValue(ValueType::f32Ty(4u),
                       ConstructVec{{uOut, vOut, b.constFloat(0.0f), b.constFloat(1.0f)}, 4u},
                       hint);
  };

  auto normalizeVec3 = [&](ValueId vec) -> ValueId {
    ValueId dp = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, vec, vec}, hint);
    ValueId inv = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, dp}, hint);
    return b.emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, vec, b.splat4(inv)}, hint);
  };

  auto computeLegacyDot = [&](u32 stage) -> ValueId {
    ValueId lhs = b.readRegister(D3DRegisterRef{D3DRegisterKind::TexCoordOut, stage}, std::nullopt);
    ValueId rhs = b.readSrc(inst, 1u, hint);
    return b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, lhs, rhs}, hint);
  };

  auto readLegacyTexm = [&]() -> ValueId {
    if (!b.legacyTexmVal.valid()) {
      b.legacyTexmVal = b.constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    return b.legacyTexmVal;
  };
  auto updateLegacyTexm = [&](u8 mask, ValueId scalarOrVec,
                              bool scalarBroadcast = true) -> ValueId {
    ValueId base = readLegacyTexm();
    ValueId rhs = scalarBroadcast ? b.splat4(scalarOrVec) : scalarOrVec;
    b.legacyTexmVal = b.emitValue(ValueType::f32Ty(4u), WriteMaskMerge{base, rhs, mask}, hint);
    return b.legacyTexmVal;
  };

  auto writeDepthClamped = [&](ValueId depthScalar) {
    b.ensureOutput(D3DRegisterKind::DepthOut, 0u, OutputSemantic::Depth, kD3DDeclUsageDepth, 0u);
    ValueId sat =
        b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, depthScalar}, hint);
    ValueId splatted = b.splat4(sat);
    b.currentRegs[{D3DRegisterKind::DepthOut, 0u}] = splatted;
    if (b.trace) {
      b.lastStepDstReg = std::pair<u32, u32>{static_cast<u32>(D3DRegisterKind::DepthOut), 0u};
      b.lastStepWrittenVal = splatted.id;
    }
  };

  switch (op) {
    case kD3DSIO_NOP:
    case kD3DSIO_DCL:
    case kD3DSIO_DEF:
    case kD3DSIO_DEFI:
    case kD3DSIO_DEFB:
    case kD3DSIO_COMMENT:
    case kD3DSIO_PHASE:
    case kD3DSIO_END:
      return;

    case kD3DSIO_MOV:
    case kD3DSIO_MOVA:
      emitFinalWrite(b.readSrc(inst, 1u, hint));
      return;

    case kD3DSIO_ADD:
      emitFinalWrite(b.emitValue(
          ValueType::f32Ty(4u),
          BinaryOp{BinaryKind::Add, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)}, hint));
      return;

    case kD3DSIO_SUB:
      emitFinalWrite(b.emitValue(
          ValueType::f32Ty(4u),
          BinaryOp{BinaryKind::Sub, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)}, hint));
      return;

    case kD3DSIO_MUL: {
      ValueId a = b.readSrc(inst, 1u, hint);
      ValueId rhs = b.readSrc(inst, 2u, hint);
      emitFinalWrite(b.strictFloatEmulation ? b.emitStrictMul4(a, rhs, hint)
                                            : b.emitValue(ValueType::f32Ty(4u),
                                                          BinaryOp{BinaryKind::Mul, a, rhs}, hint));
      return;
    }

    case kD3DSIO_MAD: {
      ValueId a = b.readSrc(inst, 1u, hint);
      ValueId rhs = b.readSrc(inst, 2u, hint);
      ValueId c = b.readSrc(inst, 3u, hint);
      if (b.strictFloatEmulation) {
        ValueId prod = b.emitStrictMul4(a, rhs, hint);
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, prod, c}, hint));
      } else {
        emitFinalWrite(
            b.emitValue(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Mad, a, rhs, c}, hint));
      }
      return;
    }

    case kD3DSIO_MIN:
      emitFinalWrite(b.emitValue(
          ValueType::f32Ty(4u),
          BinaryOp{BinaryKind::Min, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)}, hint));
      return;

    case kD3DSIO_MAX:
      emitFinalWrite(b.emitValue(
          ValueType::f32Ty(4u),
          BinaryOp{BinaryKind::Max, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)}, hint));
      return;

    case kD3DSIO_SLT:
      emitFinalWrite(b.emitValue(
          ValueType::f32Ty(4u),
          BinaryOp{BinaryKind::Slt, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)}, hint));
      return;

    case kD3DSIO_SGE:
      emitFinalWrite(b.emitValue(
          ValueType::f32Ty(4u),
          BinaryOp{BinaryKind::Sge, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)}, hint));
      return;

    case kD3DSIO_RCP: {
      const u32 dstMask = !inst.operands.empty() ? ((inst.operands[0] >> 16u) & 0xfu) : 0xfu;
      const bool scalarSrc = inst.operands.size() > 1u &&
                             shaders::generated::d3dbcIsScalarBroadcastSwizzle(inst.operands[1]);
      if (scalarSrc || std::popcount(dstMask) == 1) {
        const u8 lane = scalarSrc ? u8{0u} : static_cast<u8>(std::countr_zero(dstMask));
        ValueId s0 =
            b.emitValue(ValueType::f32Ty(1u), ExtractLane{b.readSrc(inst, 1u, hint), lane}, hint);
        ValueId r = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rcp, s0}, hint);
        emitFinalWrite(b.splat4(r));
      } else {
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                   UnaryOp{UnaryKind::Rcp, b.readSrc(inst, 1u, hint)}, hint));
      }
      return;
    }

    case kD3DSIO_RSQ: {
      const u32 dstMask = !inst.operands.empty() ? ((inst.operands[0] >> 16u) & 0xfu) : 0xfu;
      const bool scalarSrc = inst.operands.size() > 1u &&
                             shaders::generated::d3dbcIsScalarBroadcastSwizzle(inst.operands[1]);
      if (scalarSrc || std::popcount(dstMask) == 1) {
        const u8 lane = scalarSrc ? u8{0u} : static_cast<u8>(std::countr_zero(dstMask));
        ValueId s0 =
            b.emitValue(ValueType::f32Ty(1u), ExtractLane{b.readSrc(inst, 1u, hint), lane}, hint);
        ValueId a = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, s0}, hint);
        ValueId r = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, a}, hint);
        emitFinalWrite(b.splat4(r));
      } else {
        ValueId a = b.emitValue(ValueType::f32Ty(4u),
                                UnaryOp{UnaryKind::Abs, b.readSrc(inst, 1u, hint)}, hint);
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Rsq, a}, hint));
      }
      return;
    }

    case kD3DSIO_EXPP:
      // D3D9 vs_1_1 EXPP produces the 4-component decomposition:
      //   x = 2^floor(s), y = s - floor(s), z = 2^s, w = 1.0
      // (used by SM 1.x shaders to compute frac(s) via expp dst.y, src.xxxx).
      // From SM 2.0 onward EXPP is partial-precision scalar exp2(s).
      if (shaders::generated::resolveExppLoweringMode(decoded.major) ==
          shaders::generated::ExppLoweringMode::Sm1FourComponent) {
        ValueId s =
            b.emitValue(ValueType::f32Ty(1u), ExtractLane{b.readSrc(inst, 1u, hint), 0u}, hint);
        ValueId fl = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Floor, s}, hint);
        ValueId x = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Exp2, fl}, hint);
        ValueId y = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Sub, s, fl}, hint);
        ValueId z = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Exp2, s}, hint);
        ValueId w = b.constFloat(1.0f);
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), ConstructVec{{x, y, z, w}, 4u}, hint));
        return;
      }
      [[fallthrough]];
    case kD3DSIO_EXP: {
      const u32 dstMask = !inst.operands.empty() ? ((inst.operands[0] >> 16u) & 0xfu) : 0xfu;
      const bool scalarSrc = inst.operands.size() > 1u &&
                             shaders::generated::d3dbcIsScalarBroadcastSwizzle(inst.operands[1]);
      if (scalarSrc || std::popcount(dstMask) == 1) {
        const u8 lane = scalarSrc ? u8{0u} : static_cast<u8>(std::countr_zero(dstMask));
        ValueId s0 =
            b.emitValue(ValueType::f32Ty(1u), ExtractLane{b.readSrc(inst, 1u, hint), lane}, hint);
        ValueId r = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Exp2, s0}, hint);
        emitFinalWrite(b.splat4(r));
      } else {
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                   UnaryOp{UnaryKind::Exp2, b.readSrc(inst, 1u, hint)}, hint));
      }
      return;
    }

    case kD3DSIO_LOGP:
      // D3D9 vs_1_1 LOGP produces the 4-component decomposition (Wine
      // d3d8/tests/visual.c:2606-2648, R23/A49):
      //   x = floor(log2(|s|)), y = |s| / 2^floor(log2(|s|)), z = log2(|s|), w = 1.0
      // (with x = z = -FLT_MAX, y = w = 1.0 when |s| == 0).
      // From SM 2.0 onward LOGP is scalar log2(|s|), identical to LOG.
      if (shaders::generated::resolveExppLoweringMode(decoded.major) ==
          shaders::generated::ExppLoweringMode::Sm1FourComponent) {
        ValueId s0 =
            b.emitValue(ValueType::f32Ty(1u), ExtractLane{b.readSrc(inst, 1u, hint), 0u}, hint);
        ValueId absS = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, s0}, hint);
        ValueId isSub = b.emitValue(
            ValueType::boolTy(1u),
            BinaryOp{BinaryKind::Lt, absS, b.constFloat(std::bit_cast<float>(0x00800000u))});
        ValueId scaledMul = b.emitValue(
            ValueType::f32Ty(1u),
            BinaryOp{BinaryKind::Mul, absS, b.constFloat(std::bit_cast<float>(0x4b800000u))}, hint);
        ValueId scaledS = b.emitValue(ValueType::f32Ty(1u),
                                      TernaryOp{TernaryKind::Select, isSub, scaledMul, absS}, hint);
        ValueId zScaled =
            b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Log2, scaledS}, hint);
        ValueId zSub = b.emitValue(
            ValueType::f32Ty(1u),
            BinaryOp{BinaryKind::Sub, zScaled, b.constFloat(std::bit_cast<float>(0x41c00000u))},
            hint);
        ValueId zRaw = b.emitValue(ValueType::f32Ty(1u),
                                   TernaryOp{TernaryKind::Select, isSub, zSub, zScaled}, hint);
        ValueId xScaled =
            b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Floor, zScaled}, hint);
        ValueId xSub = b.emitValue(
            ValueType::f32Ty(1u),
            BinaryOp{BinaryKind::Sub, xScaled, b.constFloat(std::bit_cast<float>(0x41c00000u))},
            hint);
        ValueId xRaw = b.emitValue(ValueType::f32Ty(1u),
                                   TernaryOp{TernaryKind::Select, isSub, xSub, xScaled}, hint);
        ValueId negX = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Neg, xScaled}, hint);
        ValueId invPow = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Exp2, negX}, hint);
        ValueId mantissaRaw =
            b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, scaledS, invPow}, hint);
        ValueId isZero =
            b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, absS, b.constFloat(0.0f)});
        ValueId negFltMax = b.constFloat(std::bit_cast<float>(0xff7fffffu));
        ValueId x = b.emitValue(ValueType::f32Ty(1u),
                                TernaryOp{TernaryKind::Select, isZero, negFltMax, xRaw}, hint);
        ValueId y = b.emitValue(
            ValueType::f32Ty(1u),
            TernaryOp{TernaryKind::Select, isZero, b.constFloat(1.0f), mantissaRaw}, hint);
        ValueId z = b.emitValue(ValueType::f32Ty(1u),
                                TernaryOp{TernaryKind::Select, isZero, negFltMax, zRaw}, hint);
        ValueId w = b.constFloat(1.0f);
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), ConstructVec{{x, y, z, w}, 4u}, hint));
        return;
      }
      [[fallthrough]];
    case kD3DSIO_LOG: {
      const u32 dstMask = !inst.operands.empty() ? ((inst.operands[0] >> 16u) & 0xfu) : 0xfu;
      const bool scalarSrc = inst.operands.size() > 1u &&
                             shaders::generated::d3dbcIsScalarBroadcastSwizzle(inst.operands[1]);
      if (scalarSrc || std::popcount(dstMask) == 1) {
        const u8 lane = scalarSrc ? u8{0u} : static_cast<u8>(std::countr_zero(dstMask));
        ValueId s0 =
            b.emitValue(ValueType::f32Ty(1u), ExtractLane{b.readSrc(inst, 1u, hint), lane}, hint);
        ValueId a = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, s0}, hint);
        ValueId r = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Log2, a}, hint);
        emitFinalWrite(b.splat4(r));
      } else {
        ValueId a = b.emitValue(ValueType::f32Ty(4u),
                                UnaryOp{UnaryKind::Abs, b.readSrc(inst, 1u, hint)}, hint);
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Log2, a}, hint));
      }
      return;
    }

    case kD3DSIO_FRC:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Frc, b.readSrc(inst, 1u, hint)}, hint));
      return;

    case kD3DSIO_ABS:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Abs, b.readSrc(inst, 1u, hint)}, hint));
      return;

    case kD3DSIO_SGN:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Sgn, b.readSrc(inst, 1u, hint)}, hint));
      return;

    case kD3DSIO_DSX:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Ddx, b.readSrc(inst, 1u, hint)}, hint));
      return;

    case kD3DSIO_DSY:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Ddy, b.readSrc(inst, 1u, hint)}, hint));
      return;

    case kD3DSIO_LRP: {
      ValueId t = b.readSrc(inst, 1u, hint);
      ValueId bVal = b.readSrc(inst, 2u, hint);
      ValueId cVal = b.readSrc(inst, 3u, hint);
      if (b.strictFloatEmulation) {
        ValueId diff =
            b.emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, bVal, cVal}, hint);
        ValueId prod = b.emitStrictMul4(t, diff, hint);
        emitFinalWrite(
            b.emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, prod, cVal}, hint));
      } else {
        emitFinalWrite(
            b.emitValue(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Lrp, t, bVal, cVal}, hint));
      }
      return;
    }

    case kD3DSIO_CMP:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 TernaryOp{TernaryKind::Cmp, b.readSrc(inst, 1u, hint),
                                           b.readSrc(inst, 2u, hint), b.readSrc(inst, 3u, hint)},
                                 hint));
      return;

    case kD3DSIO_CND:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 TernaryOp{TernaryKind::Cnd, b.readSrc(inst, 1u, hint),
                                           b.readSrc(inst, 2u, hint), b.readSrc(inst, 3u, hint)},
                                 hint));
      return;

    case kD3DSIO_DP3: {
      ValueId a = b.readSrc(inst, 1u, hint);
      ValueId rhs = b.readSrc(inst, 2u, hint);
      ValueId dp{};
      if (b.strictFloatEmulation) {
        ValueId prod = b.emitStrictMul4(a, rhs, hint);
        ValueId x = b.emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 0u}, hint);
        ValueId y = b.emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 1u}, hint);
        ValueId z = b.emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 2u}, hint);
        ValueId xy = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, x, y}, hint);
        dp = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, xy, z}, hint);
      } else {
        dp = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, a, rhs}, hint);
      }
      emitFinalWrite(b.splat4(dp));
      return;
    }

    case kD3DSIO_DP4: {
      ValueId a = b.readSrc(inst, 1u, hint);
      ValueId rhs = b.readSrc(inst, 2u, hint);
      ValueId dp{};
      if (b.strictFloatEmulation) {
        ValueId prod = b.emitStrictMul4(a, rhs, hint);
        ValueId x = b.emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 0u}, hint);
        ValueId y = b.emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 1u}, hint);
        ValueId z = b.emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 2u}, hint);
        ValueId w = b.emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 3u}, hint);
        ValueId xy = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, x, y}, hint);
        ValueId zw = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, z, w}, hint);
        dp = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, xy, zw}, hint);
      } else {
        dp = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp4, a, rhs}, hint);
      }
      emitFinalWrite(b.splat4(dp));
      return;
    }

    case kD3DSIO_DP2ADD: {
      ValueId a = b.readSrc(inst, 1u, hint);
      ValueId rhs = b.readSrc(inst, 2u, hint);
      ValueId c = b.readSrc(inst, 3u, hint);
      ValueId dp{};
      if (b.strictFloatEmulation) {
        ValueId prod = b.emitStrictMul4(a, rhs, hint);
        ValueId x = b.emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 0u}, hint);
        ValueId y = b.emitValue(ValueType::f32Ty(1u), ExtractLane{prod, 1u}, hint);
        ValueId cx = b.emitValue(ValueType::f32Ty(1u), ExtractLane{c, 0u}, hint);
        ValueId xy = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, x, y}, hint);
        dp = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Add, xy, cx}, hint);
      } else {
        dp = b.emitValue(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Dp2Add, a, rhs, c}, hint);
      }
      emitFinalWrite(b.splat4(dp));
      return;
    }

    case kD3DSIO_POW: {
      const u32 dstMask = !inst.operands.empty() ? ((inst.operands[0] >> 16u) & 0xfu) : 0xfu;
      const bool scalarSrc = inst.operands.size() > 2u &&
                             shaders::generated::d3dbcIsScalarBroadcastSwizzle(inst.operands[1]) &&
                             shaders::generated::d3dbcIsScalarBroadcastSwizzle(inst.operands[2]);
      if (scalarSrc || std::popcount(dstMask) == 1) {
        const u8 lane = scalarSrc ? u8{0u} : static_cast<u8>(std::countr_zero(dstMask));
        ValueId s0 =
            b.emitValue(ValueType::f32Ty(1u), ExtractLane{b.readSrc(inst, 1u, hint), lane}, hint);
        ValueId s1 =
            b.emitValue(ValueType::f32Ty(1u), ExtractLane{b.readSrc(inst, 2u, hint), lane}, hint);
        ValueId a = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, s0}, hint);
        ValueId r = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Pow, a, s1}, hint);
        if (b.strictFloatEmulation) {
          ValueId zero = b.constFloat(0.0f);
          ValueId one = b.constFloat(1.0f);
          ValueId isZeroExp =
              b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Eq, s1, zero}, hint);
          r = b.emitValue(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, isZeroExp, one, r},
                          hint);
        }
        emitFinalWrite(b.splat4(r));
      } else {
        ValueId exp = b.readSrc(inst, 2u, hint);
        ValueId a = b.emitValue(ValueType::f32Ty(4u),
                                UnaryOp{UnaryKind::Abs, b.readSrc(inst, 1u, hint)}, hint);
        ValueId r = b.emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Pow, a, exp}, hint);
        if (b.strictFloatEmulation) {
          ValueId zero = b.constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
          ValueId one = b.constFloat4(1.0f, 1.0f, 1.0f, 1.0f);
          ValueId isZeroExp =
              b.emitValue(ValueType::boolTy(4u), BinaryOp{BinaryKind::Eq, exp, zero}, hint);
          r = b.emitValue(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Select, isZeroExp, one, r},
                          hint);
        }
        emitFinalWrite(r);
      }
      return;
    }

    case kD3DSIO_CRS: {
      ValueId a = b.readSrc(inst, 1u, hint);
      ValueId rhs = b.readSrc(inst, 2u, hint);
      if (b.strictFloatEmulation) {
        ValueId ax = b.emitValue(ValueType::f32Ty(1u), ExtractLane{a, 0u}, hint);
        ValueId ay = b.emitValue(ValueType::f32Ty(1u), ExtractLane{a, 1u}, hint);
        ValueId az = b.emitValue(ValueType::f32Ty(1u), ExtractLane{a, 2u}, hint);
        ValueId bx = b.emitValue(ValueType::f32Ty(1u), ExtractLane{rhs, 0u}, hint);
        ValueId by = b.emitValue(ValueType::f32Ty(1u), ExtractLane{rhs, 1u}, hint);
        ValueId bz = b.emitValue(ValueType::f32Ty(1u), ExtractLane{rhs, 2u}, hint);
        ValueId rx = b.emitValue(ValueType::f32Ty(1u),
                                 BinaryOp{BinaryKind::Sub, b.emitStrictMul1(ay, bz, hint),
                                          b.emitStrictMul1(az, by, hint)},
                                 hint);
        ValueId ry = b.emitValue(ValueType::f32Ty(1u),
                                 BinaryOp{BinaryKind::Sub, b.emitStrictMul1(az, bx, hint),
                                          b.emitStrictMul1(ax, bz, hint)},
                                 hint);
        ValueId rz = b.emitValue(ValueType::f32Ty(1u),
                                 BinaryOp{BinaryKind::Sub, b.emitStrictMul1(ax, by, hint),
                                          b.emitStrictMul1(ay, bx, hint)},
                                 hint);
        ValueId rw = b.constFloat(0.0f);
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), ConstructVec{{rx, ry, rz, rw}, 4u}, hint));
      } else {
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Crs, a, rhs}, hint));
      }
      return;
    }

    case kD3DSIO_NRM: {
      ValueId s = b.readSrc(inst, 1u, hint);
      ValueId dp = b.emitDot3(s, s, hint);
      ValueId r = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, dp}, hint);
      ValueId r4 = b.splat4(r);
      ValueId scaled = b.strictFloatEmulation ? b.emitStrictMul4(s, r4, hint)
                                              : b.emitValue(ValueType::f32Ty(4u),
                                                            BinaryOp{BinaryKind::Mul, s, r4}, hint);
      emitFinalWrite(scaled);
      return;
    }

    case kD3DSIO_SINCOS: {
      ValueId angle = b.readSrcScalar(inst, 1u, hint);
      ValueId c = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Cos, angle}, hint);
      ValueId s = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Sin, angle}, hint);
      ValueId zero = b.constFloat(0.0f);
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), ConstructVec{{c, s, zero, zero}, 4u}, hint));
      return;
    }

    case kD3DSIO_DST: {
      ValueId s1 = b.readSrc(inst, 1u, hint);
      ValueId s2 = b.readSrc(inst, 2u, hint);
      ValueId one = b.constFloat(1.0f);
      ValueId y1 = b.emitValue(ValueType::f32Ty(1u), ExtractLane{s1, 1u}, hint);
      ValueId y2 = b.emitValue(ValueType::f32Ty(1u), ExtractLane{s2, 1u}, hint);
      ValueId y = b.strictFloatEmulation
                      ? b.emitStrictMul1(y1, y2, hint)
                      : b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, y1, y2}, hint);
      ValueId z = b.emitValue(ValueType::f32Ty(1u), ExtractLane{s1, 2u}, hint);
      ValueId w = b.emitValue(ValueType::f32Ty(1u), ExtractLane{s2, 3u}, hint);
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), ConstructVec{{one, y, z, w}, 4u}, hint));
      return;
    }

    case kD3DSIO_LIT: {
      ValueId s = b.readSrc(inst, 1u, hint);
      ValueId zero = b.constFloat(0.0f);
      ValueId one = b.constFloat(1.0f);
      ValueId sx = b.emitValue(ValueType::f32Ty(1u), ExtractLane{s, 0u}, hint);
      ValueId sy = b.emitValue(ValueType::f32Ty(1u), ExtractLane{s, 1u}, hint);
      ValueId sw = b.emitValue(ValueType::f32Ty(1u), ExtractLane{s, 3u}, hint);
      ValueId y = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Max, sx, zero}, hint);
      ValueId cy = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Max, sy, zero}, hint);
      ValueId cw = b.emitValue(ValueType::f32Ty(1u),
                               BinaryOp{BinaryKind::Min, sw, b.constFloat(128.0f)}, hint);
      cw = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Max, cw, b.constFloat(-128.0f)},
                       hint);
      ValueId p = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Pow, cy, cw}, hint);
      // D3D9 LIT spec (R-VERIF-26.4): specular z requires BOTH src.x > 0 AND src.y > 0,
      // preventing pow(0, <=0) NaN/Inf artifacts when N.L > 0 and N.H <= 0.
      ValueId condX = b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, sx, zero}, hint);
      ValueId condY = b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, sy, zero}, hint);
      ValueId cond =
          b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::And, condX, condY}, hint);
      ValueId z =
          b.emitValue(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, cond, p, zero}, hint);
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), ConstructVec{{one, y, z, one}, 4u}, hint));
      return;
    }

    case kD3DSIO_M4x4:
    case kD3DSIO_M4x3:
    case kD3DSIO_M3x4:
    case kD3DSIO_M3x3:
    case kD3DSIO_M3x2: {
      if (inst.operands.size() < 3u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "matrix multiply missing operand";
        return;
      }
      const auto baseReg = decodeRegisterRef(inst.operands[2], decoded.stage);
      const u32 rows = translator::detail_::matrixConstantRows(op);
      const bool useDp4 = (shaders::generated::d3dbcMatrixDotLanes(op) == 4u);
      ValueId src = b.readSrc(inst, 1u, hint);
      std::array<ValueId, 4> elems{};
      ValueId zero = b.constFloat(0.0f);
      for (u32 r = 0; r < 4u; ++r) {
        if (r < rows) {
          D3DRegisterRef rowReg = baseReg;
          rowReg.index += r;
          ValueId rowVal = b.readSrcWithRegOverride(inst, 2u, rowReg, hint);
          elems[r] = useDp4 ? b.emitDot4(src, rowVal, hint) : b.emitDot3(src, rowVal, hint);
        } else {
          elems[r] = zero;
        }
      }
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), ConstructVec{elems, 4u}, hint));
      return;
    }

    case kD3DSIO_SETP: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "SETP requires at least 2 operands";
        return;
      }
      const auto dst = b.resolveTokenReg(inst.operands[0]);
      if (dst.kind != D3DRegisterKind::Predicate) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "SETP requires predicate destination";
        return;
      }
      ValueId predVal{};
      if (inst.operands.size() >= 3u) {
        ValueId s0 = b.readSrc(inst, 1u, hint);
        ValueId s1 = b.readSrc(inst, 2u, hint);
        predVal = b.emitValue(ValueType::boolTy(4u),
                              BinaryOp{compareOpFromControls(inst.controls), s0, s1}, hint);
      } else {
        ValueId s0 = b.readSrc(inst, 1u, hint);
        predVal =
            b.emitValue(ValueType::boolTy(4u),
                        BinaryOp{BinaryKind::Ne, s0, b.constFloat4(0.0f, 0.0f, 0.0f, 0.0f)}, hint);
      }
      const u32 writeMask = decodeWriteMask(inst.operands[0]) & 0xfu;
      if (writeMask == 0xfu) {
        b.currentRegs[{D3DRegisterKind::Predicate, dst.index}] = predVal;
        if (b.trace) {
          b.lastStepDstReg =
              std::pair<u32, u32>{static_cast<u32>(D3DRegisterKind::Predicate), dst.index};
          b.lastStepWrittenVal = predVal.id;
        }
      } else if (writeMask != 0u) {
        ValueId prevPred = b.readPredVec(dst.index);
        std::array<ValueId, 4> lanes{};
        for (u8 c = 0u; c < 4u; ++c) {
          ValueId srcVec = ((writeMask & (1u << c)) != 0u) ? predVal : prevPred;
          lanes[c] = b.emitValue(ValueType::boolTy(1u), ExtractLane{srcVec, c}, hint);
        }
        ValueId mergedPred = b.emitValue(ValueType::boolTy(4u), ConstructVec{lanes, 4u}, hint);
        b.currentRegs[{D3DRegisterKind::Predicate, dst.index}] = mergedPred;
        if (b.trace) {
          b.lastStepDstReg =
              std::pair<u32, u32>{static_cast<u32>(D3DRegisterKind::Predicate), dst.index};
          b.lastStepWrittenVal = mergedPred.id;
        }
      }
      return;
    }

    case kD3DSIO_TEXKILL: {
      if (inst.operands.empty()) {
        return;
      }
      const auto dst = b.resolveTokenReg(inst.operands[0]);
      // D3D9 TEXKILL (R-VERIF-26.3): SM1.x tests only .xyz; SM2.0+ respects writemask.
      const u32 mask = shaders::generated::effectiveTexkillMask(decoded.major,
                                                                decodeWriteMask(inst.operands[0]));
      ValueId val = b.readRegister(dst, std::nullopt);
      ValueId zero = b.constFloat(0.0f);
      std::optional<ValueId> cond;
      for (u32 c = 0; c < 4u; ++c) {
        if ((mask & (1u << c)) == 0u) {
          continue;
        }
        ValueId lane = b.emitValue(ValueType::f32Ty(1u), ExtractLane{val, static_cast<u8>(c)});
        ValueId lt = b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Lt, lane, zero});
        cond = cond.has_value()
                   ? b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Or, *cond, lt})
                   : lt;
      }
      if (cond.has_value()) {
        b.emitVoid(Discard{cond});
      }
      return;
    }

    case kD3DSIO_TEXCOORD: {
      if (decoded.major != 1u || inst.operands.empty()) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXCOORD only supported for SM1.x pixel shaders";
        return;
      }
      if (decoded.minor >= 4u) {
        emitFinalWrite(b.readSrc(inst, 1u, hint));
      } else {
        const u32 stage = legacyStageIndex();
        ValueId tc =
            b.readRegister(D3DRegisterRef{D3DRegisterKind::TexCoordOut, stage}, std::nullopt);
        ValueId sat = b.emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, tc}, hint);
        ValueId x = b.emitValue(ValueType::f32Ty(1u), ExtractLane{sat, 0u}, hint);
        ValueId y = b.emitValue(ValueType::f32Ty(1u), ExtractLane{sat, 1u}, hint);
        ValueId z = b.emitValue(ValueType::f32Ty(1u), ExtractLane{sat, 2u}, hint);
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                   ConstructVec{{x, y, z, b.constFloat(1.0f)}, 4u}, hint));
      }
      return;
    }

    case kD3DSIO_TEXBEM:
    case kD3DSIO_TEXBEML: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXBEM/TEXBEML missing operands";
        return;
      }
      const u32 stage = legacyStageIndex();
      ValueId base =
          b.readRegister(D3DRegisterRef{D3DRegisterKind::TexCoordOut, stage}, std::nullopt);
      ValueId bump = b.readSrc(inst, 1u, hint);
      // Project base texcoord BEFORE adding bump displacement (Wine glsl_shader.c:6751).
      ValueId delta = computeBumpDelta(stage, bump);
      ValueId val = sampleTextureStage(stage, base, SampleKind::Plain, std::nullopt, std::nullopt,
                                       std::nullopt, /*allowPs1StageProjection=*/true, delta);
      if (op == kD3DSIO_TEXBEML) {
        ValueId lum = b.emitValue(
            ValueType::f32Ty(4u),
            LoadRuntimeUniform{RuntimeUniformSource::FfpPsConsts,
                               RuntimeUniformField::FfpPsBumpEnvLum, static_cast<u16>(stage)},
            hint);
        ValueId bz = b.emitValue(ValueType::f32Ty(1u), ExtractLane{bump, 2u}, hint);
        ValueId ls = b.emitValue(ValueType::f32Ty(1u), ExtractLane{lum, 0u}, hint);
        ValueId lo = b.emitValue(ValueType::f32Ty(1u), ExtractLane{lum, 1u}, hint);
        ValueId rawLum =
            b.emitValue(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Mad, bz, ls, lo}, hint);
        ValueId clampedLum =
            b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, rawLum}, hint);
        val = b.emitValue(ValueType::f32Ty(4u),
                          BinaryOp{BinaryKind::Mul, val, b.splat4(clampedLum)}, hint);
      }
      emitFinalWrite(val);
      return;
    }

    case kD3DSIO_BEM: {
      if (inst.operands.size() < 3u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "BEM missing operands";
        return;
      }
      const u32 stage = legacyStageIndex();
      emitFinalWrite(computeBumpCoord(stage, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)));
      return;
    }

    case kD3DSIO_TEXREG2AR: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXREG2AR missing operands";
        return;
      }
      const u32 stage = legacyStageIndex();
      ValueId src = b.readSrc(inst, 1u, hint);
      ValueId a = b.emitValue(ValueType::f32Ty(1u), ExtractLane{src, 3u}, hint);
      ValueId r = b.emitValue(ValueType::f32Ty(1u), ExtractLane{src, 0u}, hint);
      ValueId coord =
          b.emitValue(ValueType::f32Ty(4u),
                      ConstructVec{{a, r, b.constFloat(0.0f), b.constFloat(1.0f)}, 4u}, hint);
      emitFinalWrite(sampleTextureStage(stage, coord, SampleKind::Plain, std::nullopt, std::nullopt,
                                        std::nullopt));
      return;
    }

    case kD3DSIO_TEXREG2GB: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXREG2GB missing operands";
        return;
      }
      const u32 stage = legacyStageIndex();
      ValueId src = b.readSrc(inst, 1u, hint);
      ValueId g = b.emitValue(ValueType::f32Ty(1u), ExtractLane{src, 1u}, hint);
      ValueId bCh = b.emitValue(ValueType::f32Ty(1u), ExtractLane{src, 2u}, hint);
      ValueId coord =
          b.emitValue(ValueType::f32Ty(4u),
                      ConstructVec{{g, bCh, b.constFloat(0.0f), b.constFloat(1.0f)}, 4u}, hint);
      emitFinalWrite(sampleTextureStage(stage, coord, SampleKind::Plain, std::nullopt, std::nullopt,
                                        std::nullopt));
      return;
    }

    case kD3DSIO_TEXREG2RGB: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXREG2RGB missing operands";
        return;
      }
      const u32 stage = legacyStageIndex();
      emitFinalWrite(sampleTextureStage(stage, b.readSrc(inst, 1u, hint), SampleKind::Plain,
                                        std::nullopt, std::nullopt, std::nullopt));
      return;
    }

    case kD3DSIO_TEXDP3: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXDP3 missing operands";
        return;
      }
      const u32 stage = legacyStageIndex();
      emitFinalWrite(b.splat4(computeLegacyDot(stage)));
      return;
    }

    case kD3DSIO_TEXDP3TEX: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXDP3TEX missing operands";
        return;
      }
      const u32 stage = legacyStageIndex();
      ValueId d = computeLegacyDot(stage);
      ValueId coord = b.emitValue(
          ValueType::f32Ty(4u),
          ConstructVec{{d, b.constFloat(0.0f), b.constFloat(0.0f), b.constFloat(1.0f)}, 4u}, hint);
      emitFinalWrite(sampleTextureStage(stage, coord, SampleKind::Plain, std::nullopt, std::nullopt,
                                        std::nullopt));
      return;
    }

    case kD3DSIO_TEXM3x2PAD: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXM3x2PAD missing operands";
        return;
      }
      updateLegacyTexm(0x1u, computeLegacyDot(legacyStageIndex()));
      return;
    }

    case kD3DSIO_TEXM3x2TEX: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXM3x2TEX missing operands";
        return;
      }
      const u32 stage = legacyStageIndex();
      ValueId texm = updateLegacyTexm(0x2u, computeLegacyDot(stage));
      emitFinalWrite(sampleTextureStage(stage, texm, SampleKind::Plain, std::nullopt, std::nullopt,
                                        std::nullopt));
      return;
    }

    case kD3DSIO_TEXM3x2DEPTH: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXM3x2DEPTH missing operands";
        return;
      }
      ValueId texm = updateLegacyTexm(0x2u, computeLegacyDot(legacyStageIndex()));
      ValueId tx = b.emitValue(ValueType::f32Ty(1u), ExtractLane{texm, 0u}, hint);
      ValueId ty = b.emitValue(ValueType::f32Ty(1u), ExtractLane{texm, 1u}, hint);
      ValueId isZero = b.emitValue(ValueType::boolTy(1u),
                                   BinaryOp{BinaryKind::Eq, ty, b.constFloat(0.0f)}, hint);
      ValueId ratio = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, tx, ty}, hint);
      ValueId sat = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Saturate, ratio}, hint);
      ValueId d =
          b.emitValue(ValueType::f32Ty(1u),
                      TernaryOp{TernaryKind::Select, isZero, b.constFloat(1.0f), sat}, hint);
      writeDepthClamped(d);
      return;
    }

    case kD3DSIO_TEXM3x3PAD: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXM3x3PAD missing operands";
        return;
      }
      const u8 mask = ((b.legacyM3x3PadCount++ % 2u) == 0u) ? 0x1u : 0x2u;
      updateLegacyTexm(mask, computeLegacyDot(legacyStageIndex()));
      return;
    }

    case kD3DSIO_TEXM3x3: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXM3x3 missing operands";
        return;
      }
      ValueId texm = updateLegacyTexm(0x4u, computeLegacyDot(legacyStageIndex()));
      b.legacyM3x3PadCount = 0u;
      ValueId x = b.emitValue(ValueType::f32Ty(1u), ExtractLane{texm, 0u}, hint);
      ValueId y = b.emitValue(ValueType::f32Ty(1u), ExtractLane{texm, 1u}, hint);
      ValueId z = b.emitValue(ValueType::f32Ty(1u), ExtractLane{texm, 2u}, hint);
      emitFinalWrite(
          b.emitValue(ValueType::f32Ty(4u), ConstructVec{{x, y, z, b.constFloat(1.0f)}, 4u}, hint));
      return;
    }

    case kD3DSIO_TEXM3x3TEX: {
      if (inst.operands.size() < 2u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXM3x3TEX missing operands";
        return;
      }
      const u32 stage = legacyStageIndex();
      ValueId texm = updateLegacyTexm(0x4u, computeLegacyDot(stage));
      b.legacyM3x3PadCount = 0u;
      emitFinalWrite(sampleTextureStage(stage, texm, SampleKind::Plain, std::nullopt, std::nullopt,
                                        std::nullopt));
      return;
    }

    case kD3DSIO_TEXM3x3SPEC:
    case kD3DSIO_TEXM3x3VSPEC: {
      if (inst.operands.size() < (op == kD3DSIO_TEXM3x3SPEC ? 3u : 2u)) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXM3x3*SPEC missing operands";
        return;
      }
      const u32 stage = legacyStageIndex();
      ValueId texm = updateLegacyTexm(0x4u, computeLegacyDot(stage));
      b.legacyM3x3PadCount = 0u;
      ValueId eye{};
      if (op == kD3DSIO_TEXM3x3SPEC) {
        eye = b.readSrc(inst, 2u, hint, /*clampSm1Constants=*/false);
      } else {
        const u32 s0 = stage >= 2u ? stage - 2u : 0u;
        const u32 s1 = stage >= 1u ? stage - 1u : 0u;
        ValueId t0 = b.readRegister(D3DRegisterRef{D3DRegisterKind::TexCoordOut, s0}, std::nullopt);
        ValueId t1 = b.readRegister(D3DRegisterRef{D3DRegisterKind::TexCoordOut, s1}, std::nullopt);
        ValueId t2 =
            b.readRegister(D3DRegisterRef{D3DRegisterKind::TexCoordOut, stage}, std::nullopt);
        ValueId w0 = b.emitValue(ValueType::f32Ty(1u), ExtractLane{t0, 3u}, hint);
        ValueId w1 = b.emitValue(ValueType::f32Ty(1u), ExtractLane{t1, 3u}, hint);
        ValueId w2 = b.emitValue(ValueType::f32Ty(1u), ExtractLane{t2, 3u}, hint);
        eye = b.emitValue(ValueType::f32Ty(4u), ConstructVec{{w0, w1, w2, b.constFloat(0.0f)}, 4u},
                          hint);
      }
      ValueId nVec = normalizeVec3(texm);
      ValueId eVec = normalizeVec3(eye);
      // D3D9 TEXM3x3SPEC / TEXM3x3VSPEC: eye vector E points toward eye, so
      // reflection vector R = 2 * dot(N, E) * N - E.
      ValueId ndote =
          b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, eVec, nVec}, hint);
      ValueId twoDot = b.emitValue(ValueType::f32Ty(1u),
                                   BinaryOp{BinaryKind::Mul, b.constFloat(2.0f), ndote}, hint);
      ValueId scaledN = b.emitValue(ValueType::f32Ty(4u),
                                    BinaryOp{BinaryKind::Mul, b.splat4(twoDot), nVec}, hint);
      ValueId refl =
          b.emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, scaledN, eVec}, hint);
      ValueId rx = b.emitValue(ValueType::f32Ty(1u), ExtractLane{refl, 0u}, hint);
      ValueId ry = b.emitValue(ValueType::f32Ty(1u), ExtractLane{refl, 1u}, hint);
      ValueId rz = b.emitValue(ValueType::f32Ty(1u), ExtractLane{refl, 2u}, hint);
      ValueId coord = b.emitValue(ValueType::f32Ty(4u),
                                  ConstructVec{{rx, ry, rz, b.constFloat(1.0f)}, 4u}, hint);
      emitFinalWrite(sampleTextureStage(stage, coord, SampleKind::Plain, std::nullopt, std::nullopt,
                                        std::nullopt));
      return;
    }

    case kD3DSIO_TEXDEPTH: {
      if (inst.operands.empty()) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "TEXDEPTH missing operand";
        return;
      }
      ValueId src = b.readSrc(inst, 0u, hint);
      ValueId sx = b.emitValue(ValueType::f32Ty(1u), ExtractLane{src, 0u}, hint);
      ValueId sy = b.emitValue(ValueType::f32Ty(1u), ExtractLane{src, 1u}, hint);
      ValueId isZero = b.emitValue(ValueType::boolTy(1u),
                                   BinaryOp{BinaryKind::Eq, sy, b.constFloat(0.0f)}, hint);
      ValueId ratio = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, sx, sy}, hint);
      ValueId depthVal =
          b.emitValue(ValueType::f32Ty(1u),
                      TernaryOp{TernaryKind::Select, isZero, b.constFloat(1.0f), ratio}, hint);
      writeDepthClamped(depthVal);
      return;
    }

    case kD3DSIO_TEX:
    case kD3DSIO_TEXLDL:
    case kD3DSIO_TEXLDD: {
      const u32 texOpOrd = (op == kD3DSIO_TEX) ? 0u : ((op == kD3DSIO_TEXLDL) ? 1u : 2u);
      if (!shaders::generated::stageAllowsTexOp(decoded.stage == D3DShaderStage::Pixel, texOpOrd)) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "non-TEXLDL texture sample in vertex shader";
        return;
      }
      u32 sampIdx = 0u;
      ValueId coord{};
      if (op == kD3DSIO_TEX && decoded.major == 1u) {
        if (decoded.minor < 4u) {
          if (inst.operands.empty()) {
            b.mod.hasUnsupportedLowering = true;
            b.mod.diagnostic = "SM1.x TEX missing destination operand";
            return;
          }
          sampIdx = legacyStageIndex();
          coord =
              b.readRegister(D3DRegisterRef{D3DRegisterKind::TexCoordOut, sampIdx}, std::nullopt);
        } else {
          if (inst.operands.size() < 2u) {
            b.mod.hasUnsupportedLowering = true;
            b.mod.diagnostic = "ps_1_4 TEXLD missing source operand";
            return;
          }
          sampIdx = legacyStageIndex();
          coord = b.readSrc(inst, 1u, hint);
        }
      } else if (op == kD3DSIO_TEX && inst.operands.size() == 2u) {
        sampIdx = translator::detail_::textureSamplerIndex(inst, decoded.stage);
        coord = b.readSrc(inst, 1u, hint);
      } else {
        if (inst.operands.size() < 3u) {
          b.mod.hasUnsupportedLowering = true;
          b.mod.diagnostic = "texture sample missing operands";
          return;
        }
        sampIdx = translator::detail_::textureSamplerIndex(inst, decoded.stage);
        coord = b.readSrc(inst, 1u, hint);
      }
      if (op == kD3DSIO_TEX) {
        SampleKind kind = SampleKind::Plain;
        std::optional<ValueId> bias;
        const std::uint8_t ctrlOrd =
            shaders::generated::resolveTexControlsOrdinal(decoded.major, inst.controls);
        if (ctrlOrd == 0u) {
          kind = SampleKind::Plain;
        } else if (ctrlOrd == 1u) {
          kind = SampleKind::Project;
        } else if (ctrlOrd == 2u) {
          kind = SampleKind::Bias;
          bias = b.emitValue(ValueType::f32Ty(1u), ExtractLane{coord, 3u}, hint);
        } else {
          b.mod.hasUnsupportedLowering = true;
          b.mod.diagnostic = "unsupported TEX instruction controls";
          return;
        }
        emitFinalWrite(sampleTextureStage(
            sampIdx, coord, kind, bias, std::nullopt, std::nullopt,
            /*allowPs1StageProjection=*/(decoded.major == 1u && decoded.minor < 4u)));
      } else if (op == kD3DSIO_TEXLDL) {
        ValueId lod = b.emitValue(ValueType::f32Ty(1u), ExtractLane{coord, 3u}, hint);
        emitFinalWrite(
            sampleTextureStage(sampIdx, coord, SampleKind::Lod, lod, std::nullopt, std::nullopt));
      } else {
        ValueId ddx = b.readSrc(inst, 3u, hint);
        ValueId ddy = b.readSrc(inst, 4u, hint);
        emitFinalWrite(
            sampleTextureStage(sampIdx, coord, SampleKind::Grad, std::nullopt, ddx, ddy));
      }
      return;
    }

    case kD3DSIO_TEXM3x3DIFF:
      b.mod.hasUnsupportedLowering = true;
      b.mod.diagnostic = "reserved legacy texture opcode TEXM3x3DIFF is unsupported";
      return;

    default:
      b.mod.hasUnsupportedLowering = true;
      b.mod.diagnostic =
          "unsupported D3DBC opcode in SSA IR: " + translator::detail_::opcodeName(op);
      return;
  }
}

void emitReturnOutputs(SsaBuilder& b, const ShaderIR& decoded) {
  if (b.mod.stage == D3DShaderStage::Pixel && decoded.major == 1u) {
    b.ensureOutput(D3DRegisterKind::ColorOut, 0u, OutputSemantic::Color, kD3DDeclUsageColor, 0u);
  }
  for (const auto& out : b.mod.outputs) {
    D3DRegisterKind kind = out.originKind;
    if (kind == D3DRegisterKind::Unknown) {
      if (b.mod.stage == D3DShaderStage::Vertex) {
        switch (out.semantic) {
          case OutputSemantic::Position:
          case OutputSemantic::Fog:
          case OutputSemantic::PointSize:
            kind = D3DRegisterKind::RastOut;
            break;
          case OutputSemantic::Color:
          case OutputSemantic::SecondaryColor:
            kind = D3DRegisterKind::AttrOut;
            break;
          case OutputSemantic::Texcoord:
          case OutputSemantic::Extra:
            kind = D3DRegisterKind::TexCoordOut;
            break;
          default:
            break;
        }
      } else {
        kind = (out.semantic == OutputSemantic::Depth) ? D3DRegisterKind::DepthOut
                                                       : D3DRegisterKind::ColorOut;
      }
    }
    u32 readIdx = out.registerIndex;
    if (b.mod.stage == D3DShaderStage::Pixel && decoded.major == 1u &&
        out.semantic == OutputSemantic::Color && out.registerIndex == 0u) {
      kind = D3DRegisterKind::Temp;
      readIdx = 0u;
    }
    ValueId regVal{};
    if (auto sIt = b.scratchMap.find({kind, 0u}); sIt != b.scratchMap.end()) {
      regVal = b.emitValue(ValueType::f32Ty(4u),
                           LoadScratch{sIt->second, b.constInt(static_cast<i32>(readIdx))});
    } else if (auto it = b.currentRegs.find({kind, readIdx}); it != b.currentRegs.end()) {
      regVal = it->second;
    } else {
      regVal =
          b.constFloat4(0.0f, 0.0f, 0.0f, (out.semantic == OutputSemantic::Position) ? 1.0f : 0.0f);
    }

    // D3D9 SM-version-dependent output saturation policy proved in
    // ShaderAluParitySemantics.lean (`shouldSaturateShaderOutput`).
    if (shaders::generated::shouldSaturateShaderOutput(b.mod.stage == D3DShaderStage::Vertex,
                                                       decoded.major,
                                                       static_cast<std::uint8_t>(out.semantic))) {
      regVal = b.emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, regVal});
    }
    if (out.type.lanes == 1u) {
      regVal = b.emitValue(ValueType::f32Ty(1u), ExtractLane{regVal, 0u});
    }
    b.emitVoid(StoreOutput{out.id, regVal});
  }
  b.mod.blocks[b.activeBlock.id].terminator = Return{};
  b.activeTerminated = true;
}

std::set<RegKey> prescanLoopDirtyRegs(SsaBuilder& b, const ShaderIR& decoded, size_t bodyStart,
                                      size_t& outLoopEnd) {
  std::set<RegKey> dirty;
  u32 depth = 1u;
  size_t i = bodyStart;
  for (; i < decoded.instructions.size(); ++i) {
    const auto& inst = decoded.instructions[i];
    if (inst.opcode == kD3DSIO_LOOP || inst.opcode == kD3DSIO_REP) {
      ++depth;
    } else if (inst.opcode == kD3DSIO_ENDLOOP || inst.opcode == kD3DSIO_ENDREP) {
      --depth;
      if (depth == 0u) {
        break;
      }
    }
    if (inst.opcode == kD3DSIO_LOOP) {
      dirty.insert({D3DRegisterKind::Loop, 0u});
    }
    auto maybeMark = [&](const D3DRegisterRef& reg) {
      if (b.scratchMap.find({reg.kind, 0u}) != b.scratchMap.end()) {
        return;
      }
      if (reg.kind == D3DRegisterKind::ConstFloat || reg.kind == D3DRegisterKind::ConstInt ||
          reg.kind == D3DRegisterKind::ConstBool) {
        return;
      }
      dirty.insert({reg.kind, reg.index});
      if (b.mod.stage == D3DShaderStage::Pixel && decoded.major == 1u &&
          reg.kind == D3DRegisterKind::ColorOut && reg.index == 0u) {
        dirty.insert({D3DRegisterKind::Temp, 0u});
      }
    };
    if (ssaOpcodeWritesFirstOperand(inst.opcode) && !inst.operands.empty()) {
      maybeMark(b.resolveTokenReg(inst.operands[0]));
    }
    if (inst.opcode == kD3DSIO_TEXDEPTH || inst.opcode == kD3DSIO_TEXM3x2DEPTH) {
      dirty.insert({D3DRegisterKind::DepthOut, 0u});
    }
  }
  outLoopEnd = i;
  return dirty;
}

void skipDeadStructuredTail(const ShaderIR& decoded, LowerCursor& cur, RegionStop stop) {
  u32 ifDepth = 0u;
  u32 loopDepth = 0u;
  u32 callDepth = 0u;
  while (cur.pc < decoded.instructions.size()) {
    const u32 op = decoded.instructions[cur.pc].opcode;
    if (ifDepth == 0u && loopDepth == 0u && callDepth == 0u) {
      if (stop == RegionStop::ElseOrEndIf && (op == kD3DSIO_ELSE || op == kD3DSIO_ENDIF)) {
        return;
      }
      if (stop == RegionStop::EndLoopOrRep && (op == kD3DSIO_ENDLOOP || op == kD3DSIO_ENDREP)) {
        return;
      }
      if (stop == RegionStop::CallEnd && op == kDXMT9_INTERNAL_CALL_END) {
        return;
      }
      if (stop == RegionStop::End && op == kD3DSIO_END) {
        return;
      }
    }
    if (op == kD3DSIO_IF || op == kD3DSIO_IFC) {
      ++ifDepth;
    } else if (op == kD3DSIO_ENDIF && ifDepth > 0u) {
      --ifDepth;
    } else if (op == kD3DSIO_LOOP || op == kD3DSIO_REP) {
      ++loopDepth;
    } else if ((op == kD3DSIO_ENDLOOP || op == kD3DSIO_ENDREP) && loopDepth > 0u) {
      --loopDepth;
    } else if (op == kDXMT9_INTERNAL_CALL_BEGIN) {
      ++callDepth;
    } else if (op == kDXMT9_INTERNAL_CALL_END && callDepth > 0u) {
      --callDepth;
    }
    ++cur.pc;
  }
}

RegionResult lowerRange(SsaBuilder& b, const ShaderIR& decoded, LowerCursor& cur, RegionStop stop,
                        std::vector<LowerTraceNodeRec>* traceNodes) {
  RegionResult res;
  res.nodes.push_back(BlockNode{b.activeBlock});
  auto pushTraceBlock = [&](BlockId bid) {
    if (!traceNodes) return;
    LowerTraceNodeRec blk;
    blk.kind = LowerTraceNodeRec::Kind::Block;
    blk.blockId = bid.id;
    traceNodes->push_back(std::move(blk));
  };
  auto recordTraceStep = [&](std::vector<LowerTraceNodeRec>* target, BlockId bid, u32 stepPc,
                             u32 instBegin, u32 instEnd) {
    if (!target) return;
    if (target->empty() || target->back().kind != LowerTraceNodeRec::Kind::Block ||
        target->back().blockId != bid.id) {
      LowerTraceNodeRec blk;
      blk.kind = LowerTraceNodeRec::Kind::Block;
      blk.blockId = bid.id;
      target->push_back(std::move(blk));
    }
    LowerStepRec rec;
    rec.pc = stepPc;
    rec.instBegin = instBegin;
    rec.instEnd = instEnd;
    rec.dstReg = b.lastStepDstReg;
    rec.writtenVal = b.lastStepWrittenVal;
    if (b.legacyTexmVal.valid()) rec.legacyTexm = b.legacyTexmVal.id;
    rec.padCount = b.legacyM3x3PadCount;
    target->back().steps.push_back(rec);
  };
  pushTraceBlock(b.activeBlock);

  auto wrapWithPredGuard = [&](u32 stepPc, u32 predToken, const D3DDecodedInstruction& stepInst) {
    const u32 condInstBegin = static_cast<u32>(b.mod.instructions.size());
    ValueId p0 = b.readPredBool(0u, predToken);
    const BlockId condBlock = b.activeBlock;
    const auto preMap = b.currentRegs;
    const ValueId preTexm = b.legacyTexmVal;
    const u32 prePad = b.legacyM3x3PadCount;

    const BlockId thenBlock = b.createBlock("pred_then");
    const BlockId mergeBlock = b.createBlock("pred_merge");
    b.mod.blocks[condBlock.id].terminator = CondBranch{p0, thenBlock, mergeBlock};

    b.setInsertBlock(thenBlock);
    b.currentRegs = preMap;
    b.legacyTexmVal = preTexm;
    b.legacyM3x3PadCount = prePad;
    LowerTraceNodeRec ifRec;
    if (traceNodes) {
      ifRec.kind = LowerTraceNodeRec::Kind::If;
      ifRec.pc = stepPc;
      ifRec.condBlock = condBlock.id;
      ifRec.condVal = p0.id;
      ifRec.condInstBegin = condInstBegin;
      ifRec.optThenExit = thenBlock.id;
      ifRec.optElseIncoming = condBlock.id;
      ifRec.isPredGuard = true;
      LowerTraceNodeRec thenBlk;
      thenBlk.kind = LowerTraceNodeRec::Kind::Block;
      thenBlk.blockId = thenBlock.id;
      ifRec.body0.push_back(std::move(thenBlk));
    }
    const u32 instBegin = static_cast<u32>(b.mod.instructions.size());
    b.lastStepDstReg = std::nullopt;
    b.lastStepWrittenVal = std::nullopt;
    lowerSingleInstruction(b, decoded, stepInst);
    if (traceNodes) {
      recordTraceStep(&ifRec.body0, thenBlock, stepPc, instBegin,
                      static_cast<u32>(b.mod.instructions.size()));
    }

    IfNode ifn;
    ifn.condBlock = condBlock;
    ifn.cond = p0;
    ifn.thenBody.push_back(BlockNode{thenBlock});
    ifn.mergeBlock = mergeBlock;

    const bool thenTerm = b.activeTerminated;
    if (!thenTerm) {
      const BlockId thenExit = b.activeBlock;
      b.mod.blocks[thenExit.id].terminator = Branch{mergeBlock};
      b.mergePredStatesIntoBlock(mergeBlock, {{thenExit, b.currentRegs}, {condBlock, preMap}});
      if (traceNodes) {
        ifRec.regMap0 = SsaBuilder::snapshotRegMap(b.currentRegs);
      }
    } else {
      b.currentRegs = preMap;
    }
    if (traceNodes) {
      ifRec.optMergeBlock = mergeBlock.id;
      ifRec.thenTerm = thenTerm;
      ifRec.elseTerm = false;
      traceNodes->push_back(std::move(ifRec));
    }
    b.setInsertBlock(mergeBlock);
    res.nodes.push_back(std::move(ifn));
    res.nodes.push_back(BlockNode{mergeBlock});
    pushTraceBlock(mergeBlock);
  };

  std::optional<std::map<RegKey, ValueId>> ps1PrePairRegs;
  const bool isPs1 = (decoded.stage == D3DShaderStage::Pixel && decoded.major == 1u);
  while (cur.pc < decoded.instructions.size()) {
    if (b.activeTerminated) {
      const u32 deadBegin = static_cast<u32>(cur.pc);
      skipDeadStructuredTail(decoded, cur, stop);
      if (traceNodes && cur.pc > deadBegin) {
        LowerTraceNodeRec ds;
        ds.kind = LowerTraceNodeRec::Kind::DeadSkip;
        ds.pc = deadBegin;
        ds.pcEnd = static_cast<u32>(cur.pc);
        traceNodes->push_back(std::move(ds));
      }
      return res;
    }

    const auto& inst = decoded.instructions[cur.pc];
    if (inst.opcode == kD3DSIO_ELSE || inst.opcode == kD3DSIO_ENDIF) {
      if (stop != RegionStop::ElseOrEndIf) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "unmatched ELSE/ENDIF";
      }
      return res;
    }
    if (inst.opcode == kDXMT9_INTERNAL_CALL_BEGIN || inst.opcode == kDXMT9_INTERNAL_CALL_RET ||
        inst.opcode == kD3DSIO_RET || inst.opcode == kD3DSIO_LOOP || inst.opcode == kD3DSIO_REP ||
        inst.opcode == kD3DSIO_BREAK || inst.opcode == kD3DSIO_BREAKC ||
        inst.opcode == kD3DSIO_BREAKP || inst.opcode == kD3DSIO_IF || inst.opcode == kD3DSIO_IFC) {
      ps1PrePairRegs.reset();
    }
    if (inst.opcode == kD3DSIO_ENDLOOP || inst.opcode == kD3DSIO_ENDREP) {
      if (stop != RegionStop::EndLoopOrRep) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "unmatched ENDLOOP/ENDREP";
      }
      return res;
    }
    if (inst.opcode == kDXMT9_INTERNAL_CALL_END) {
      if (stop != RegionStop::CallEnd) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "unmatched internal CALL_END";
      }
      return res;
    }

    if (inst.opcode == kDXMT9_INTERNAL_CALL_BEGIN) {
      ++cur.pc;
      std::optional<ValueId> savedOuterAL;
      if (auto it = b.currentRegs.find({D3DRegisterKind::Loop, 0u}); it != b.currentRegs.end()) {
        savedOuterAL = it->second;
      }
      const u32 callId = b.nextCallId++;
      const BlockId entry = b.activeBlock;
      const BlockId callBody = b.createBlock("call_body");
      const BlockId callExit = b.createBlock("call_exit");
      b.mod.blocks[entry.id].terminator = Branch{callBody};

      b.callStack.push_back(SsaBuilder::CallScope{callId, callExit, {}});
      b.setInsertBlock(callBody);
      LowerTraceNodeRec callRec;
      if (traceNodes) {
        callRec.kind = LowerTraceNodeRec::Kind::Call;
        callRec.callId = callId;
        callRec.entry = entry.id;
        callRec.callBody = callBody.id;
      }
      RegionResult callRes =
          lowerRange(b, decoded, cur, RegionStop::CallEnd, traceNodes ? &callRec.body0 : nullptr);
      if (b.mod.hasUnsupportedLowering) {
        return res;
      }
      if (cur.pc < decoded.instructions.size() &&
          decoded.instructions[cur.pc].opcode == kDXMT9_INTERNAL_CALL_END) {
        ++cur.pc;
      } else {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "CALL_BEGIN missing matching CALL_END";
        return res;
      }
      auto scope = std::move(b.callStack.back());
      b.callStack.pop_back();

      if (!b.activeTerminated) {
        b.mod.blocks[b.activeBlock.id].terminator = Branch{callExit};
        scope.retEdges.push_back(
            {b.activeBlock, b.currentRegs, b.legacyTexmVal, b.legacyM3x3PadCount});
      }
      if (scope.retEdges.empty()) {
        b.activeTerminated = true;
        if (traceNodes) {
          callRec.optCallExit = std::nullopt;
          traceNodes->push_back(std::move(callRec));
        }
        CallNode cn{callId, std::move(callRes.nodes), callExit};
        res.nodes.push_back(std::move(cn));
        return res;
      }
      std::vector<std::pair<BlockId, std::map<RegKey, ValueId>>> edges;
      edges.reserve(scope.retEdges.size());
      for (const auto& re : scope.retEdges) {
        edges.push_back({re.predBlock, re.regs});
      }
      b.mergePredStatesIntoBlock(callExit, edges);
      if (traceNodes) {
        callRec.optCallExit = callExit.id;
        callRec.regMap0 = SsaBuilder::snapshotRegMap(b.currentRegs);
        traceNodes->push_back(std::move(callRec));
      }
      // Restore caller's `aL` so an early RET from an inner LOOP inside the
      // subroutine cannot clobber the enclosing caller LOOP's `aL`.
      if (savedOuterAL.has_value()) {
        b.currentRegs[{D3DRegisterKind::Loop, 0u}] = *savedOuterAL;
      } else {
        b.currentRegs.erase({D3DRegisterKind::Loop, 0u});
      }
      b.setInsertBlock(callExit);
      res.nodes.push_back(CallNode{callId, std::move(callRes.nodes), callExit});
      res.nodes.push_back(BlockNode{callExit});
      pushTraceBlock(callExit);
      continue;
    }

    if (inst.opcode == kDXMT9_INTERNAL_CALL_RET) {
      const u32 retPc = static_cast<u32>(cur.pc);
      ++cur.pc;
      if (b.callStack.empty()) {
        const u32 epBegin = static_cast<u32>(b.mod.instructions.size());
        emitReturnOutputs(b, decoded);
        if (traceNodes) {
          LowerTraceNodeRec rn;
          rn.kind = LowerTraceNodeRec::Kind::Ret;
          rn.pc = retPc;
          rn.blockId = b.activeBlock.id;
          rn.isEpilogue = true;
          rn.epilogueInstBegin = epBegin;
          traceNodes->push_back(std::move(rn));
        }
        res.nodes.push_back(ReturnNode{b.activeBlock});
        res.endedWithReturn = true;
      } else {
        auto& scope = b.callStack.back();
        b.mod.blocks[b.activeBlock.id].terminator = Branch{scope.exitBlock};
        scope.retEdges.push_back(
            {b.activeBlock, b.currentRegs, b.legacyTexmVal, b.legacyM3x3PadCount});
        b.activeTerminated = true;
        if (traceNodes) {
          LowerTraceNodeRec cr;
          cr.kind = LowerTraceNodeRec::Kind::CallRet;
          cr.pc = retPc;
          cr.blockId = b.activeBlock.id;
          cr.exitBlock = scope.exitBlock.id;
          traceNodes->push_back(std::move(cr));
        }
        res.nodes.push_back(CallRetNode{b.activeBlock, scope.exitBlock});
      }
      continue;
    }

    if (inst.opcode == kD3DSIO_RET) {
      const u32 retPc = static_cast<u32>(cur.pc);
      ++cur.pc;
      const u32 epBegin = static_cast<u32>(b.mod.instructions.size());
      emitReturnOutputs(b, decoded);
      if (traceNodes) {
        LowerTraceNodeRec rn;
        rn.kind = LowerTraceNodeRec::Kind::Ret;
        rn.pc = retPc;
        rn.blockId = b.activeBlock.id;
        rn.isEpilogue = true;
        rn.epilogueInstBegin = epBegin;
        traceNodes->push_back(std::move(rn));
      }
      res.nodes.push_back(ReturnNode{b.activeBlock});
      res.endedWithReturn = (stop == RegionStop::End);
      if (stop == RegionStop::End) {
        return res;
      }
      continue;
    }

    if (inst.opcode == kD3DSIO_LOOP || inst.opcode == kD3DSIO_REP) {
      const u32 loopPc = static_cast<u32>(cur.pc);
      const u32 condInstBegin = static_cast<u32>(b.mod.instructions.size());
      const bool isLoop = (inst.opcode == kD3DSIO_LOOP);
      const u32 countTokIdx = (isLoop && inst.operands.size() > 1u) ? 1u : 0u;
      if (inst.operands.size() <= countTokIdx) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "LOOP/REP missing count operand";
        return res;
      }
      const auto countReg = decodeRegisterRef(inst.operands[countTokIdx], decoded.stage);
      ValueId rawCount = b.readConstIntScalar(countReg.index, 0u);
      ValueId zeroI = b.constInt(0);
      ValueId maxI = b.constInt(
          shaders::generated::clampD3d9LoopCount(shaders::generated::kMaxD3d9LoopIterations));
      ValueId isNeg = b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Lt, rawCount, zeroI});
      ValueId nonNegCount =
          b.emitValue(ValueType::i32Ty(1u), TernaryOp{TernaryKind::Select, isNeg, zeroI, rawCount});
      ValueId isOver =
          b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, nonNegCount, maxI});
      ValueId countVal = b.emitValue(ValueType::i32Ty(1u),
                                     TernaryOp{TernaryKind::Select, isOver, maxI, nonNegCount});
      ValueId initAL{};
      ValueId stepAL{};
      if (isLoop) {
        initAL = b.readConstIntScalar(countReg.index, 1u);
        stepAL = b.readConstIntScalar(countReg.index, 2u);
      }

      const size_t bodyStart = cur.pc + 1u;
      size_t loopEnd = bodyStart;
      std::set<RegKey> dirtyRegs = prescanLoopDirtyRegs(b, decoded, bodyStart, loopEnd);
      if (loopEnd >= decoded.instructions.size()) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "LOOP/REP missing matching ENDLOOP/ENDREP";
        return res;
      }
      std::optional<ValueId> savedOuterAL;
      if (isLoop) {
        if (auto it = b.currentRegs.find({D3DRegisterKind::Loop, 0u}); it != b.currentRegs.end()) {
          savedOuterAL = it->second;
        }
        // Always include `{Loop, 0}` in dirtyRegs for `D3DSIO_LOOP` so non-nested
        // loops initialize `aL = i#.y` and step `aL += i#.z` at the latch.
        dirtyRegs.insert({D3DRegisterKind::Loop, 0u});
      }

      if (b.legacyTexmVal.valid()) {
        b.currentRegs[{D3DRegisterKind::Unknown, 0xff00u}] = b.legacyTexmVal;
      }
      for (const RegKey& rk : dirtyRegs) {
        if (b.currentRegs.find(rk) == b.currentRegs.end()) {
          b.currentRegs[rk] = b.typedDefaultForRegKey(rk);
        }
      }

      const BlockId preheader = b.activeBlock;
      const BlockId header = b.createBlock("loop_hdr");
      const BlockId bodyEntry = b.createBlock("loop_body");
      const BlockId exitBlock = b.createBlock("loop_exit");
      b.mod.blocks[preheader.id].terminator = Branch{header};

      b.setInsertBlock(header);
      ValueId iterPhi = b.emitPhi(header, ValueType::i32Ty(1u), {{preheader, zeroI}});
      std::vector<std::pair<RegKey, ValueId>> regPhis;
      ValueId aLPhi{};
      for (const RegKey& rk : dirtyRegs) {
        ValueType phiTy = b.regKeyValueType(rk);
        ValueId initVal = (isLoop && rk.kind == D3DRegisterKind::Loop) ? initAL : b.currentRegs[rk];
        ValueId phiId = b.emitPhi(header, phiTy, {{preheader, initVal}});
        b.currentRegs[rk] = phiId;
        if (isLoop && rk.kind == D3DRegisterKind::Loop) {
          aLPhi = phiId;
        } else {
          regPhis.push_back({rk, phiId});
        }
      }
      const auto headerRegs = b.currentRegs;
      ValueId continueCond =
          b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Lt, iterPhi, countVal});
      b.mod.blocks[header.id].terminator = CondBranch{continueCond, bodyEntry, exitBlock};

      ++cur.pc;
      b.loopStack.push_back(SsaBuilder::LoopScope{exitBlock, {}});
      b.setInsertBlock(bodyEntry);
      LowerTraceNodeRec loopRec;
      if (traceNodes) {
        loopRec.kind = LowerTraceNodeRec::Kind::Loop;
        loopRec.pc = loopPc;
        loopRec.preheader = preheader.id;
        loopRec.header = header.id;
        loopRec.exitBlock = exitBlock.id;
        loopRec.iterPhi = iterPhi.id;
        if (isLoop && aLPhi.valid()) loopRec.optALPhi = aLPhi.id;
        loopRec.countVal = countVal.id;
        loopRec.condInstBegin = condInstBegin;
        loopRec.isLoop = isLoop;
        for (const auto& [rk, phiId] : regPhis) {
          loopRec.regMap0.push_back({static_cast<u32>(rk.kind), rk.index, phiId.id});
        }
      }
      RegionResult bodyRes = lowerRange(b, decoded, cur, RegionStop::EndLoopOrRep,
                                        traceNodes ? &loopRec.body0 : nullptr);
      if (b.mod.hasUnsupportedLowering) {
        return res;
      }
      if (cur.pc < decoded.instructions.size() &&
          (decoded.instructions[cur.pc].opcode == kD3DSIO_ENDLOOP ||
           decoded.instructions[cur.pc].opcode == kD3DSIO_ENDREP)) {
        ++cur.pc;
      } else {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "LOOP/REP missing ENDLOOP/ENDREP";
        return res;
      }
      auto loopScope = std::move(b.loopStack.back());
      b.loopStack.pop_back();

      BlockId latch{};
      if (!b.activeTerminated) {
        latch = b.activeBlock;
        ValueId nextIter =
            b.emitValue(ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, iterPhi, b.constInt(1)});
        auto* hdrIterPhi = std::get_if<Phi>(&b.mod.instructions[iterPhi.id].payload);
        hdrIterPhi->incoming.push_back({latch, nextIter});
        if (isLoop && aLPhi.valid()) {
          ValueId nextAL =
              b.emitValue(ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, aLPhi, stepAL});
          auto* hdrALPhi = std::get_if<Phi>(&b.mod.instructions[aLPhi.id].payload);
          hdrALPhi->incoming.push_back({latch, nextAL});
        }
        for (const auto& [rk, phiId] : regPhis) {
          auto it = b.currentRegs.find(rk);
          ValueId endVal = (it != b.currentRegs.end()) ? it->second : b.typedDefaultForRegKey(rk);
          auto* rPhi = std::get_if<Phi>(&b.mod.instructions[phiId.id].payload);
          rPhi->incoming.push_back({latch, endVal});
        }
        b.mod.blocks[latch.id].terminator = Branch{header};
      }

      std::vector<std::pair<BlockId, std::map<RegKey, ValueId>>> exitEdges;
      exitEdges.push_back({header, headerRegs});
      for (const auto& be : loopScope.breakEdges) {
        exitEdges.push_back({be.predBlock, be.regs});
      }
      b.mergePredStatesIntoBlock(exitBlock, exitEdges);
      if (traceNodes) {
        if (latch.valid()) loopRec.optLatch = latch.id;
        loopRec.regMap1 = SsaBuilder::snapshotRegMap(b.currentRegs);
        traceNodes->push_back(std::move(loopRec));
      }
      // Restore enclosing loop's `aL` after a `LOOP` finishes so nested loops
      // never clobber the outer loop's `aL` counter.
      if (isLoop) {
        if (savedOuterAL.has_value()) {
          b.currentRegs[{D3DRegisterKind::Loop, 0u}] = *savedOuterAL;
        } else {
          b.currentRegs.erase({D3DRegisterKind::Loop, 0u});
        }
      }
      b.setInsertBlock(exitBlock);

      LoopNode ln;
      ln.header = header;
      ln.continueCond = continueCond;
      ln.body = std::move(bodyRes.nodes);
      ln.latch = latch;
      ln.exitBlock = exitBlock;
      res.nodes.push_back(std::move(ln));
      res.nodes.push_back(BlockNode{exitBlock});
      pushTraceBlock(exitBlock);
      continue;
    }

    if (inst.opcode == kD3DSIO_BREAK || inst.opcode == kD3DSIO_BREAKC ||
        inst.opcode == kD3DSIO_BREAKP) {
      const u32 breakPc = static_cast<u32>(cur.pc);
      const u32 condInstBegin = static_cast<u32>(b.mod.instructions.size());
      ++cur.pc;
      if (b.loopStack.empty()) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "BREAK/BREAKC/BREAKP outside LOOP/REP";
        return res;
      }
      auto& scope = b.loopStack.back();
      if (inst.opcode == kD3DSIO_BREAK && !inst.predicated) {
        b.mod.blocks[b.activeBlock.id].terminator = Branch{scope.exitBlock};
        scope.breakEdges.push_back(
            {b.activeBlock, b.currentRegs, b.legacyTexmVal, b.legacyM3x3PadCount});
        if (traceNodes) {
          LowerTraceNodeRec br;
          br.kind = LowerTraceNodeRec::Kind::Break;
          br.pc = breakPc;
          br.blockId = b.activeBlock.id;
          br.exitBlock = scope.exitBlock.id;
          br.condInstBegin = condInstBegin;
          traceNodes->push_back(std::move(br));
        }
        res.nodes.push_back(BreakNode{b.activeBlock, scope.exitBlock, std::nullopt});
        b.activeTerminated = true;
        continue;
      }
      ValueId cond{};
      if (inst.opcode == kD3DSIO_BREAK) {
        cond = b.readPredBool(0u, inst.predicateToken);
      } else if (inst.opcode == kD3DSIO_BREAKP) {
        if (inst.operands.empty()) {
          b.mod.hasUnsupportedLowering = true;
          b.mod.diagnostic = "BREAKP missing predicate operand";
          return res;
        }
        const auto predReg = decodeRegisterRef(inst.operands[0], decoded.stage);
        cond = (predReg.kind == D3DRegisterKind::Predicate)
                   ? b.readPredBool(predReg.index, inst.operands[0])
                   : b.emitValue(
                         ValueType::boolTy(1u),
                         BinaryOp{BinaryKind::Ne, b.readSrcScalar(inst, 0u, PrecisionHint::Full),
                                  b.constFloat(0.0f)});
      } else {
        if (inst.operands.size() < 2u) {
          b.mod.hasUnsupportedLowering = true;
          b.mod.diagnostic = "BREAKC missing operands";
          return res;
        }
        ValueId s0 = b.readSrcScalar(inst, 0u, PrecisionHint::Full);
        ValueId s1 = b.readSrcScalar(inst, 1u, PrecisionHint::Full);
        cond = b.emitValue(ValueType::boolTy(1u),
                           BinaryOp{compareOpFromControls(inst.controls), s0, s1});
      }
      if (inst.predicated && inst.opcode != kD3DSIO_BREAK) {
        cond =
            b.emitValue(ValueType::boolTy(1u),
                        BinaryOp{BinaryKind::And, b.readPredBool(0u, inst.predicateToken), cond});
      }
      const BlockId condBlock = b.activeBlock;
      const BlockId breakDoBlock = b.createBlock("break_do");
      const BlockId breakContBlock = b.createBlock("break_cont");
      b.mod.blocks[condBlock.id].terminator = CondBranch{cond, breakDoBlock, breakContBlock};
      b.mod.blocks[breakDoBlock.id].terminator = Branch{scope.exitBlock};
      scope.breakEdges.push_back(
          {breakDoBlock, b.currentRegs, b.legacyTexmVal, b.legacyM3x3PadCount});
      b.setInsertBlock(breakContBlock);
      if (traceNodes) {
        LowerTraceNodeRec br;
        br.kind = LowerTraceNodeRec::Kind::Break;
        br.pc = breakPc;
        br.blockId = breakDoBlock.id;
        br.exitBlock = scope.exitBlock.id;
        br.optCondVal = cond.id;
        br.optCondBlock = condBlock.id;
        br.condInstBegin = condInstBegin;
        traceNodes->push_back(std::move(br));
      }
      res.nodes.push_back(BreakNode{breakDoBlock, scope.exitBlock, cond, condBlock});
      res.nodes.push_back(BlockNode{breakContBlock});
      pushTraceBlock(breakContBlock);
      continue;
    }

    if (inst.opcode == kD3DSIO_IF || inst.opcode == kD3DSIO_IFC) {
      const u32 ifPc = static_cast<u32>(cur.pc);
      const u32 condInstBegin = static_cast<u32>(b.mod.instructions.size());
      ++cur.pc;
      ValueId cond{};
      if (inst.opcode == kD3DSIO_IF) {
        ValueId s = b.readSrcScalar(inst, 0u, PrecisionHint::Full);
        cond = b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Ne, s, b.constFloat(0.0f)});
      } else {
        ValueId s0 = b.readSrcScalar(inst, 0u, PrecisionHint::Full);
        ValueId s1 = b.readSrcScalar(inst, 1u, PrecisionHint::Full);
        cond = b.emitValue(ValueType::boolTy(1u),
                           BinaryOp{compareOpFromControls(inst.controls), s0, s1});
      }
      if (inst.predicated) {
        cond =
            b.emitValue(ValueType::boolTy(1u),
                        BinaryOp{BinaryKind::And, b.readPredBool(0u, inst.predicateToken), cond});
      }

      const BlockId condBlock = b.activeBlock;
      const auto preMap = b.currentRegs;
      const ValueId preTexm = b.legacyTexmVal;
      const u32 prePad = b.legacyM3x3PadCount;

      const BlockId thenEntry = b.createBlock("if_then");
      b.setInsertBlock(thenEntry);
      b.currentRegs = preMap;
      b.legacyTexmVal = preTexm;
      b.legacyM3x3PadCount = prePad;
      LowerTraceNodeRec ifRec;
      if (traceNodes) {
        ifRec.kind = LowerTraceNodeRec::Kind::If;
        ifRec.pc = ifPc;
        ifRec.condBlock = condBlock.id;
        ifRec.condVal = cond.id;
        ifRec.condInstBegin = condInstBegin;
        ifRec.optThenExit = thenEntry.id;
        ifRec.isPredGuard = false;
      }
      RegionResult thenRes =
          lowerRange(b, decoded, cur, RegionStop::ElseOrEndIf, traceNodes ? &ifRec.body0 : nullptr);
      if (b.mod.hasUnsupportedLowering) {
        return res;
      }
      const bool thenTerm = b.activeTerminated;
      const BlockId thenExit = b.activeBlock;
      const auto thenMap = b.currentRegs;

      bool hasElse = false;
      if (cur.pc < decoded.instructions.size() &&
          decoded.instructions[cur.pc].opcode == kD3DSIO_ELSE) {
        hasElse = true;
        ++cur.pc;
      }

      BlockId elseEntry{};
      BlockId elseIncoming = condBlock;
      RegionResult elseRes;
      bool elseTerm = false;
      std::map<RegKey, ValueId> elseMap = preMap;
      if (hasElse) {
        elseEntry = b.createBlock("if_else");
        b.setInsertBlock(elseEntry);
        b.currentRegs = preMap;
        b.legacyTexmVal = preTexm;
        b.legacyM3x3PadCount = prePad;
        elseRes = lowerRange(b, decoded, cur, RegionStop::ElseOrEndIf,
                             traceNodes ? &ifRec.body1 : nullptr);
        if (b.mod.hasUnsupportedLowering) {
          return res;
        }
        elseTerm = b.activeTerminated;
        elseIncoming = b.activeBlock;
        elseMap = b.currentRegs;
      }

      if (cur.pc < decoded.instructions.size() &&
          decoded.instructions[cur.pc].opcode == kD3DSIO_ENDIF) {
        ++cur.pc;
      } else {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "IF missing matching ENDIF";
        return res;
      }

      if (thenTerm && hasElse && elseTerm) {
        b.mod.blocks[condBlock.id].terminator = CondBranch{cond, thenEntry, elseEntry};
        if (traceNodes) {
          ifRec.optElseIncoming = elseEntry.id;
          ifRec.thenTerm = true;
          ifRec.elseTerm = true;
          traceNodes->push_back(std::move(ifRec));
        }
        IfNode ifNode;
        ifNode.condBlock = condBlock;
        ifNode.cond = cond;
        ifNode.thenBody = std::move(thenRes.nodes);
        ifNode.elseBody = std::move(elseRes.nodes);
        res.nodes.push_back(std::move(ifNode));
        b.activeTerminated = true;
        continue;
      }

      const BlockId mergeBlock = b.createBlock("if_merge");
      b.mod.blocks[condBlock.id].terminator =
          CondBranch{cond, thenEntry, hasElse ? elseEntry : mergeBlock};
      std::vector<std::pair<BlockId, std::map<RegKey, ValueId>>> mergeEdges;
      if (!thenTerm) {
        b.mod.blocks[thenExit.id].terminator = Branch{mergeBlock};
        mergeEdges.push_back({thenExit, thenMap});
      }
      if (!elseTerm) {
        if (hasElse) {
          b.mod.blocks[elseIncoming.id].terminator = Branch{mergeBlock};
        }
        mergeEdges.push_back({elseIncoming, elseMap});
      }
      b.mergePredStatesIntoBlock(mergeBlock, mergeEdges);
      if (traceNodes) {
        ifRec.optMergeBlock = mergeBlock.id;
        ifRec.optElseIncoming = hasElse ? elseEntry.id : condBlock.id;
        ifRec.thenTerm = thenTerm;
        ifRec.elseTerm = elseTerm;
        ifRec.regMap0 = SsaBuilder::snapshotRegMap(b.currentRegs);
        traceNodes->push_back(std::move(ifRec));
      }
      b.setInsertBlock(mergeBlock);

      IfNode ifNode;
      ifNode.condBlock = condBlock;
      ifNode.cond = cond;
      ifNode.thenBody = std::move(thenRes.nodes);
      ifNode.elseBody = std::move(elseRes.nodes);
      ifNode.mergeBlock = mergeBlock;
      res.nodes.push_back(std::move(ifNode));
      res.nodes.push_back(BlockNode{mergeBlock});
      pushTraceBlock(mergeBlock);
      continue;
    }

    const u32 stepPc = static_cast<u32>(cur.pc);
    ++cur.pc;
    if (inst.predicated &&
        (inst.predicateToken == 0u || !ssaOpcodeWritesFirstOperand(inst.opcode))) {
      wrapWithPredGuard(stepPc, inst.predicateToken, inst);
    } else {
      const u32 instBegin = static_cast<u32>(b.mod.instructions.size());
      b.lastStepDstReg = std::nullopt;
      b.lastStepWrittenVal = std::nullopt;
      if (isPs1 && inst.coissue) {
        b.coissueReadRegs = ps1PrePairRegs ? &*ps1PrePairRegs : nullptr;
        lowerSingleInstruction(b, decoded, inst);
        b.coissueReadRegs = nullptr;
        ps1PrePairRegs.reset();
      } else {
        if (isPs1 && cur.pc < decoded.instructions.size() && decoded.instructions[cur.pc].coissue) {
          ps1PrePairRegs = b.currentRegs;
        } else {
          ps1PrePairRegs.reset();
        }
        lowerSingleInstruction(b, decoded, inst);
      }
      if (traceNodes) {
        recordTraceStep(traceNodes, b.activeBlock, stepPc, instBegin,
                        static_cast<u32>(b.mod.instructions.size()));
      }
    }
    if (b.mod.hasUnsupportedLowering) {
      return res;
    }
  }
  return res;
}

IrModule lowerD3dbcToSsaIrImpl(const ShaderIR& decoded, bool strictFloatEmulation,
                               LowerTraceCollector* trace) {
  SsaBuilder b(decoded, strictFloatEmulation);
  b.trace = trace;
  if (decoded.instructions.empty()) {
    b.mod.hasUnsupportedLowering = true;
    b.mod.diagnostic = "empty decoded shader module";
    return std::move(b.mod);
  }

  // Pre-scan DEF constants, runtime constant writes, and relative-indexed temp/output scratch needs.
  std::set<D3DRegisterKind> indexedKinds;
  u32 maxTempScratch = 1u;
  u32 maxTexOutScratch = 1u;
  for (const auto& inst : decoded.instructions) {
    if (inst.opcode == kD3DSIO_DEF && inst.operands.size() >= 5u &&
        !tokenHasRelativeAddressing(inst.operands[0])) {
      const auto dst = decodeRegisterRef(inst.operands[0], decoded.stage);
      if (dst.kind == D3DRegisterKind::ConstFloat) {
        b.mod.defFloats[dst.index] = {
            std::bit_cast<float>(inst.operands[1]),
            std::bit_cast<float>(inst.operands[2]),
            std::bit_cast<float>(inst.operands[3]),
            std::bit_cast<float>(inst.operands[4]),
        };
      }
      continue;
    }
    if (inst.opcode == kD3DSIO_DEFI && inst.operands.size() >= 5u) {
      const auto dst = decodeRegisterRef(inst.operands[0], decoded.stage);
      b.mod.defInts[dst.index] = {
          static_cast<i32>(inst.operands[1]),
          static_cast<i32>(inst.operands[2]),
          static_cast<i32>(inst.operands[3]),
          static_cast<i32>(inst.operands[4]),
      };
      continue;
    }
    if (inst.opcode == kD3DSIO_DEFB && inst.operands.size() >= 2u) {
      const auto dst = decodeRegisterRef(inst.operands[0], decoded.stage);
      b.mod.defBools[dst.index] = inst.operands[1] != 0u;
      continue;
    }
    if (inst.opcode == kD3DSIO_DCL && inst.operands.size() >= 2u) {
      const auto reg = b.resolveTokenReg(inst.operands[1]);
      const u32 semTok = inst.operands[0];
      if (reg.kind == D3DRegisterKind::Sampler) {
        const auto texType = reg.index < decoded.samplerTextureTypes.size()
                                 ? decoded.samplerTextureTypes[reg.index]
                                 : core::TextureType::TwoD;
        b.ensureSampler(reg.index, texType);
      } else if (reg.kind == D3DRegisterKind::Input) {
        const u32 usage = (semTok & kD3DSP_DCL_USAGE_MASK) >> kD3DSP_DCL_USAGE_SHIFT;
        const u32 usageIdx = (semTok & kD3DSP_DCL_USAGEINDEX_MASK) >> kD3DSP_DCL_USAGEINDEX_SHIFT;
        const bool centroid = (decodeDestModifier(inst.operands[1]) & 0x4u) != 0u;
        const auto sem =
            classifyInputSemantic(decoded.stage, reg.kind, reg.index, usage, usageIdx,
                                  decoded.stage == D3DShaderStage::Vertex || decoded.major >= 3u);
        b.ensureInput(reg.index, reg.kind, sem, usage, usageIdx, centroid);
      } else if (decoded.stage == D3DShaderStage::Pixel &&
                 (reg.kind == D3DRegisterKind::TexCoordOut ||
                  reg.kind == D3DRegisterKind::MiscType)) {
        const u32 usage = (decoded.major >= 3u)
                              ? ((semTok & kD3DSP_DCL_USAGE_MASK) >> kD3DSP_DCL_USAGE_SHIFT)
                              : (reg.kind == D3DRegisterKind::TexCoordOut ? kD3DDeclUsageTexcoord
                                                                          : kD3DDeclUsagePosition);
        const u32 usageIdx =
            (decoded.major >= 3u)
                ? ((semTok & kD3DSP_DCL_USAGEINDEX_MASK) >> kD3DSP_DCL_USAGEINDEX_SHIFT)
                : reg.index;
        const bool centroid = (decodeDestModifier(inst.operands[1]) & 0x4u) != 0u;
        const auto sem = classifyInputSemantic(decoded.stage, reg.kind, reg.index, usage, usageIdx,
                                               decoded.major >= 3u);
        b.ensureInput(reg.index, reg.kind, sem, usage, usageIdx, centroid);
      } else if (decoded.stage == D3DShaderStage::Vertex &&
                 reg.kind == D3DRegisterKind::TexCoordOut) {
        const u32 usage = (semTok & kD3DSP_DCL_USAGE_MASK) >> kD3DSP_DCL_USAGE_SHIFT;
        const u32 usageIdx = (semTok & kD3DSP_DCL_USAGEINDEX_MASK) >> kD3DSP_DCL_USAGEINDEX_SHIFT;
        OutputSemantic outSem = OutputSemantic::Texcoord;
        if (decoded.major >= 3u) {
          switch (shaders::classifySm3Varying(static_cast<u8>(usage), static_cast<u8>(usageIdx))) {
            case shaders::Sm3VaryingKind::Position0:
              outSem = OutputSemantic::Position;
              break;
            case shaders::Sm3VaryingKind::PointSize0:
              outSem = OutputSemantic::PointSize;
              break;
            case shaders::Sm3VaryingKind::Color0:
              outSem = OutputSemantic::Color;
              break;
            case shaders::Sm3VaryingKind::Color1:
              outSem = OutputSemantic::SecondaryColor;
              break;
            case shaders::Sm3VaryingKind::Texcoord:
              outSem = OutputSemantic::Texcoord;
              break;
            case shaders::Sm3VaryingKind::Fog0:
              outSem = OutputSemantic::Fog;
              break;
            case shaders::Sm3VaryingKind::Extra:
              outSem = OutputSemantic::Extra;
              break;
          }
        }
        b.ensureOutput(reg.kind, reg.index, outSem, usage, usageIdx);
        maxTexOutScratch = std::max(maxTexOutScratch, reg.index + 1u);
      }
      continue;
    }

    if (opcodeWritesFirstOperand(inst.opcode) && !inst.operands.empty()) {
      const auto dst = decodeRegisterRef(inst.operands[0], decoded.stage);
      if (dst.kind == D3DRegisterKind::ConstFloat) {
        b.mod.hasRuntimeConstWrites = true;
      }
    }
    for (size_t i = 0; i < inst.operands.size(); ++i) {
      if ((inst.opcode == kD3DSIO_LABEL || inst.opcode == kD3DSIO_CALL ||
           inst.opcode == kD3DSIO_CALLNZ) &&
          i == 0u) {
        continue;
      }
      if ((inst.opcode == kD3DSIO_DEF || inst.opcode == kD3DSIO_DEFI ||
           inst.opcode == kD3DSIO_DEFB) &&
          i > 0u) {
        continue;
      }
      const auto reg = decodeRegisterRef(inst.operands[i], decoded.stage);
      if (reg.kind == D3DRegisterKind::Temp) {
        maxTempScratch = std::max(maxTempScratch, reg.index + 1u);
      } else if (reg.kind == D3DRegisterKind::TexCoordOut) {
        maxTexOutScratch = std::max(maxTexOutScratch, reg.index + 1u);
      }
      if (i < inst.relAddrTokens.size() && inst.relAddrTokens[i] != 0u &&
          (reg.kind == D3DRegisterKind::Temp ||
           (decoded.stage == D3DShaderStage::Vertex && reg.kind == D3DRegisterKind::TexCoordOut))) {
        indexedKinds.insert(reg.kind);
      }
    }
  }

  for (D3DRegisterKind kind : indexedKinds) {
    ScratchId sid{static_cast<u32>(b.mod.scratches.size())};
    u32 count = (kind == D3DRegisterKind::Temp) ? std::max(maxTempScratch, 32u)
                                                : std::max(maxTexOutScratch, 12u);
    b.mod.scratches.push_back(ScratchDecl{sid, count, kind});
    b.scratchMap[{kind, 0u}] = sid;
    if (decoded.stage == D3DShaderStage::Vertex && kind == D3DRegisterKind::TexCoordOut) {
      const u32 maxSlots = (decoded.major < 3u) ? 8u : std::min<u32>(count, 12u);
      for (u32 idx = 0u; idx < maxSlots; ++idx) {
        if (b.outputByReg.find({D3DRegisterKind::TexCoordOut, idx}) == b.outputByReg.end()) {
          b.ensureOutput(D3DRegisterKind::TexCoordOut, idx, OutputSemantic::Texcoord,
                         kD3DDeclUsageTexcoord, idx);
        }
      }
    }
  }

  const BlockId entry = b.createBlock("entry");
  b.setInsertBlock(entry);

  LowerCursor cur{};
  RegionResult top = lowerRange(b, decoded, cur, RegionStop::End, trace ? &trace->body : nullptr);
  b.mod.structuredBody = std::move(top.nodes);
  if (!b.mod.hasUnsupportedLowering && !top.endedWithReturn && !b.activeTerminated) {
    const u32 epBegin = static_cast<u32>(b.mod.instructions.size());
    emitReturnOutputs(b, decoded);
    if (trace) {
      LowerTraceNodeRec rn;
      rn.kind = LowerTraceNodeRec::Kind::Ret;
      rn.pc = static_cast<u32>(decoded.instructions.size());
      rn.blockId = b.activeBlock.id;
      rn.isEpilogue = true;
      rn.epilogueInstBegin = epBegin;
      trace->body.push_back(std::move(rn));
    }
  }
  return std::move(b.mod);
}

}  // namespace

IrModule lowerD3dbcToSsaIr(const ShaderIR& decoded, bool strictFloatEmulation) {
  return lowerD3dbcToSsaIrImpl(decoded, strictFloatEmulation, nullptr);
}

IrModule lowerD3dbcToSsaIrWithTrace(std::span<const u32> rawWords, const ShaderIR& decoded,
                                    LowerTranslationTrace& outTrace, bool strictFloatEmulation) {
  LowerTraceCollector collector;
  collector.strictFloat = strictFloatEmulation;
  collector.rawWords.assign(rawWords.begin(), rawWords.end());
  IrModule mod = lowerD3dbcToSsaIrImpl(decoded, strictFloatEmulation, &collector);
  outTrace.strictFloat = strictFloatEmulation;
  outTrace.lowerTraceV1Text = serializeLowerTraceV1(collector, decoded, mod);
  return mod;
}

}  // namespace dxmt9::ir
