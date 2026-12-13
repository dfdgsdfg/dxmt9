#include "dxmt9_shader_ssa_ir.hpp"

#include "dxmt9_shader_decoder.hpp"
#include "../../util/util_overloaded.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <iomanip>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dxmt9::ir {
namespace {

using namespace ::dxmt9::d3d9bc;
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
using ::dxmt9::util::Overloaded;

struct RegKey {
  D3DRegisterKind kind = D3DRegisterKind::Unknown;
  u32 index = 0;
  auto operator<=>(const RegKey&) const = default;
};

bool isValidValueType(ValueType t) noexcept {
  if (t.scalar == ScalarType::Void) {
    return t.lanes == 0u;
  }
  return t.lanes >= 1u && t.lanes <= 4u;
}

InputSemantic classifyInputSemantic(D3DShaderStage stage, D3DRegisterKind kind, u32 regIndex,
                                    u32 usage, u32 usageIndex, bool hasDcl) {
  if (kind == D3DRegisterKind::MiscType) {
    return (regIndex == 0u) ? InputSemantic::VPos : InputSemantic::VFace;
  }
  if (stage == D3DShaderStage::Pixel) {
    if (hasDcl) {
      switch (usage) {
        case kD3DDeclUsageColor:
          return InputSemantic::Color;
        case kD3DDeclUsageTexcoord:
          return InputSemantic::Texcoord;
        case kD3DDeclUsageFog:
          return InputSemantic::Fog;
        case kD3DDeclUsagePSize:
          return InputSemantic::PointSize;
        case kD3DDeclUsagePosition:
          return InputSemantic::VPos;
        default:
          return InputSemantic::Other;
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

  explicit SsaBuilder(const SpirvModule& decoded) {
    mod.stage = decoded.stage;
    mod.major = decoded.major;
    mod.minor = decoded.minor;
    mod.hash = decoded.hash;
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
        loc = (mod.major >= 3u) ? usageIndex : regIndex;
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

  ValueId readPredBool(u32 predIdx) {
    RegKey rk{D3DRegisterKind::Predicate, predIdx};
    auto it = currentRegs.find(rk);
    if (it != currentRegs.end()) {
      return it->second;
    }
    ValueId f = constBool(false);
    currentRegs[rk] = f;
    return f;
  }

  static ValueType regKeyValueType(const RegKey& rk) noexcept {
    if (rk.kind == D3DRegisterKind::Loop) {
      return ValueType::i32Ty(1u);
    }
    if (rk.kind == D3DRegisterKind::Predicate) {
      return ValueType::boolTy(1u);
    }
    return ValueType::f32Ty(4u);
  }

  ValueId typedDefaultForRegKey(const RegKey& rk) {
    if (rk.kind == D3DRegisterKind::Loop) {
      return constInt(0);
    }
    if (rk.kind == D3DRegisterKind::Predicate) {
      return constBool(false);
    }
    if (mod.stage == D3DShaderStage::Pixel && mod.major == 1u &&
        rk.kind == D3DRegisterKind::TexCoordOut) {
      const InputId inId =
          ensureInput(rk.index, D3DRegisterKind::TexCoordOut, InputSemantic::Texcoord,
                      kD3DDeclUsageTexcoord, rk.index, false);
      return emitValue(ValueType::f32Ty(4u), LoadInput{inId});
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
      mod.hasUnsupportedLowering = true;
      mod.diagnostic = "unsupported relative register read";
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
      ValueId pb = readPredBool(reg.index);
      ValueId f1 = emitValue(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, pb,
                                                             constFloat(1.0f), constFloat(0.0f)});
      return splat4(f1);
    }
    if (reg.kind == D3DRegisterKind::Loop) {
      ValueId li = readLoopInt();
      ValueId lf = emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::IntToFloat, li});
      return splat4(lf);
    }
    if (mod.stage == D3DShaderStage::Pixel && reg.kind == D3DRegisterKind::TexCoordOut) {
      RegKey tk{D3DRegisterKind::TexCoordOut, reg.index};
      if (auto it = currentRegs.find(tk); it != currentRegs.end()) {
        return it->second;
      }
      const InputSemantic sem = classifyInputSemantic(
          mod.stage, reg.kind, reg.index, kD3DDeclUsageTexcoord, reg.index, false);
      InputId inId = ensureInput(reg.index, reg.kind, sem, kD3DDeclUsageTexcoord, reg.index, false);
      ValueId loaded = emitValue(ValueType::f32Ty(4u), LoadInput{inId});
      if (mod.major == 1u) {
        currentRegs[tk] = loaded;
      }
      return loaded;
    }
    if (reg.kind == D3DRegisterKind::Input || reg.kind == D3DRegisterKind::MiscType) {
      const InputSemantic sem = classifyInputSemantic(
          mod.stage, reg.kind, reg.index, kD3DDeclUsageTexcoord, reg.index, false);
      InputId inId = ensureInput(reg.index, reg.kind, sem, kD3DDeclUsageTexcoord, reg.index, false);
      return emitValue(ValueType::f32Ty(4u), LoadInput{inId});
    }

    if (auto sIt = scratchMap.find({reg.kind, 0u}); sIt != scratchMap.end()) {
      return emitValue(ValueType::f32Ty(4u),
                       LoadScratch{sIt->second, constInt(static_cast<i32>(reg.index))});
    }

    RegKey rk{reg.kind, reg.index};
    auto it = currentRegs.find(rk);
    if (it != currentRegs.end()) {
      return it->second;
    }
    ValueId zero = constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
    currentRegs[rk] = zero;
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
      currentRegs[{D3DRegisterKind::Loop, 0u}] =
          emitValue(ValueType::i32Ty(1u), UnaryOp{UnaryKind::FloatToInt, lane}, hint);
      return;
    }
    if (reg.kind == D3DRegisterKind::Address) {
      ValueId rounded = emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Round, val}, hint);
      RegKey rk{reg.kind, reg.index};
      auto prevIt = currentRegs.find(rk);
      ValueId merged = rounded;
      if (writeMask != 0xfu) {
        ValueId base =
            (prevIt != currentRegs.end()) ? prevIt->second : constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
        merged = emitValue(ValueType::f32Ty(4u), WriteMaskMerge{base, rounded, writeMask}, hint);
      }
      currentRegs[rk] = merged;
      return;
    }
    if (relAddr.has_value()) {
      if (auto sIt = scratchMap.find({reg.kind, 0u}); sIt != scratchMap.end()) {
        ValueId baseIdx = constInt(static_cast<i32>(reg.index));
        ValueId effIdx =
            emitValue(ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, baseIdx, *relAddr});
        emitVoid(StoreScratch{sIt->second, effIdx, val, writeMask});
        return;
      }
      mod.hasUnsupportedLowering = true;
      mod.diagnostic = "unsupported relative destination write";
      return;
    }
    if (auto sIt = scratchMap.find({reg.kind, 0u}); sIt != scratchMap.end()) {
      emitVoid(StoreScratch{sIt->second, constInt(static_cast<i32>(reg.index)), val, writeMask});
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
      return;
    }
    auto prevIt = currentRegs.find(rk);
    ValueId base = (prevIt != currentRegs.end()) ? prevIt->second : typedDefaultForRegKey(rk);
    ValueId merged = emitValue(ValueType::f32Ty(4u), WriteMaskMerge{base, val, writeMask}, hint);
    currentRegs[rk] = merged;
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

  ValueId readSrc(const D3DDecodedInstruction& inst, size_t opIdx, PrecisionHint hint,
                  bool clampSm1Constants = true) {
    if (opIdx >= inst.operands.size()) {
      mod.hasUnsupportedLowering = true;
      mod.diagnostic = "missing source operand";
      return constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    const u32 tok = inst.operands[opIdx];
    const auto reg = resolveTokenReg(tok);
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

RegionResult lowerRange(SsaBuilder& b, const SpirvModule& decoded, LowerCursor& cur,
                        RegionStop stop);

BinaryKind compareOpFromControls(u32 controls) noexcept {
  switch (controls & 0xfu) {
    case 1:
      return BinaryKind::Gt;
    case 2:
      return BinaryKind::Eq;
    case 3:
      return BinaryKind::Ge;
    case 4:
      return BinaryKind::Lt;
    case 5:
      return BinaryKind::Ne;
    case 6:
      return BinaryKind::Le;
    default:
      return BinaryKind::Eq;
  }
}

bool ssaOpcodeWritesFirstOperand(u32 op) noexcept {
  if (opcodeWritesFirstOperand(op)) {
    return true;
  }
  switch (op) {
    case kD3DSIO_MOVA:
    case kD3DSIO_TEX:
    case kD3DSIO_TEXCOORD:
    case kD3DSIO_TEXBEM:
    case kD3DSIO_TEXBEML:
    case kD3DSIO_BEM:
    case kD3DSIO_TEXREG2AR:
    case kD3DSIO_TEXREG2GB:
    case kD3DSIO_TEXREG2RGB:
    case kD3DSIO_TEXM3x2TEX:
    case kD3DSIO_TEXM3x3:
    case kD3DSIO_TEXM3x3TEX:
    case kD3DSIO_TEXM3x3SPEC:
    case kD3DSIO_TEXM3x3VSPEC:
    case kD3DSIO_TEXDP3:
    case kD3DSIO_TEXDP3TEX:
    case kD3DSIO_SETP:
      return true;
    default:
      return false;
  }
}

void lowerSingleInstruction(SsaBuilder& b, const SpirvModule& decoded,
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
    u8 mask = static_cast<u8>(decodeWriteMask(dstToken) & 0xfu);
    if (dst.kind == D3DRegisterKind::DepthOut ||
        (dst.kind == D3DRegisterKind::RastOut && dst.index > 0u)) {
      mask = 0x1u;
    }
    ValueId shiftedVal = val;
    if (decoded.stage == D3DShaderStage::Pixel && decoded.major == 1u) {
      const u32 shiftCode = (dstToken >> 24) & 0xfu;
      float scale = 1.0f;
      switch (shiftCode) {
        case 1u:
          scale = 2.0f;
          break;
        case 2u:
          scale = 4.0f;
          break;
        case 3u:
          scale = 8.0f;
          break;
        case 13u:
          scale = 0.125f;
          break;
        case 14u:
          scale = 0.25f;
          break;
        case 15u:
          scale = 0.5f;
          break;
        default:
          break;
      }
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
                                std::optional<ValueId> ddy) -> ValueId {
    const auto texType = sampIdx < decoded.samplerTextureTypes.size()
                             ? decoded.samplerTextureTypes[sampIdx]
                             : core::TextureType::TwoD;
    SamplerId sampId = b.ensureSampler(sampIdx, texType);
    return b.emitValue(ValueType::f32Ty(4u), SampleTex{sampId, kind, coord, biasOrLod, ddx, ddy},
                       hint);
  };

  auto computeBumpCoord = [&](u32 stage, ValueId base, ValueId bump) -> ValueId {
    ValueId mat = b.emitValue(
        ValueType::f32Ty(4u),
        LoadRuntimeUniform{RuntimeUniformSource::FfpPsConsts, RuntimeUniformField::FfpPsBumpEnvMat,
                           static_cast<u16>(stage)},
        hint);
    ValueId half2 = b.constFloat4(0.5f, 0.5f, 0.0f, 0.0f);
    ValueId bumpCentered =
        b.emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, bump, half2}, hint);
    ValueId bx = b.emitValue(ValueType::f32Ty(1u), ExtractLane{bumpCentered, 0u}, hint);
    ValueId by = b.emitValue(ValueType::f32Ty(1u), ExtractLane{bumpCentered, 1u}, hint);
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
    b.currentRegs[{D3DRegisterKind::DepthOut, 0u}] = b.splat4(sat);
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

    case kD3DSIO_MUL:
      emitFinalWrite(b.emitValue(
          ValueType::f32Ty(4u),
          BinaryOp{BinaryKind::Mul, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)}, hint));
      return;

    case kD3DSIO_MAD:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 TernaryOp{TernaryKind::Mad, b.readSrc(inst, 1u, hint),
                                           b.readSrc(inst, 2u, hint), b.readSrc(inst, 3u, hint)},
                                 hint));
      return;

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
      const bool scalarSrc =
          inst.operands.size() > 1u &&
          (((inst.operands[1] >> 16u) & 0xffu) == (((inst.operands[1] >> 16u) & 3u) * 0x55u));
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
      const bool scalarSrc =
          inst.operands.size() > 1u &&
          (((inst.operands[1] >> 16u) & 0xffu) == (((inst.operands[1] >> 16u) & 3u) * 0x55u));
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

    case kD3DSIO_EXP:
    case kD3DSIO_EXPP: {
      const u32 dstMask = !inst.operands.empty() ? ((inst.operands[0] >> 16u) & 0xfu) : 0xfu;
      const bool scalarSrc =
          inst.operands.size() > 1u &&
          (((inst.operands[1] >> 16u) & 0xffu) == (((inst.operands[1] >> 16u) & 3u) * 0x55u));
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

    case kD3DSIO_LOG:
    case kD3DSIO_LOGP: {
      const u32 dstMask = !inst.operands.empty() ? ((inst.operands[0] >> 16u) & 0xfu) : 0xfu;
      const bool scalarSrc =
          inst.operands.size() > 1u &&
          (((inst.operands[1] >> 16u) & 0xffu) == (((inst.operands[1] >> 16u) & 3u) * 0x55u));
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

    case kD3DSIO_LRP:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 TernaryOp{TernaryKind::Lrp, b.readSrc(inst, 1u, hint),
                                           b.readSrc(inst, 2u, hint), b.readSrc(inst, 3u, hint)},
                                 hint));
      return;

    case kD3DSIO_CMP:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 TernaryOp{TernaryKind::Cmp, b.readSrc(inst, 1u, hint),
                                           b.readSrc(inst, 2u, hint), b.readSrc(inst, 3u, hint)},
                                 hint));
      return;

    case kD3DSIO_CND:
      if (inst.coissue && decoded.stage == D3DShaderStage::Pixel && decoded.major == 1u &&
          decoded.minor < 4u) {
        emitFinalWrite(b.readSrc(inst, 2u, hint));
      } else {
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                   TernaryOp{TernaryKind::Cnd, b.readSrc(inst, 1u, hint),
                                             b.readSrc(inst, 2u, hint), b.readSrc(inst, 3u, hint)},
                                   hint));
      }
      return;

    case kD3DSIO_DP3: {
      ValueId dp = b.emitValue(
          ValueType::f32Ty(1u),
          BinaryOp{BinaryKind::Dp3, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)}, hint);
      emitFinalWrite(b.splat4(dp));
      return;
    }

    case kD3DSIO_DP4: {
      ValueId dp = b.emitValue(
          ValueType::f32Ty(1u),
          BinaryOp{BinaryKind::Dp4, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)}, hint);
      emitFinalWrite(b.splat4(dp));
      return;
    }

    case kD3DSIO_DP2ADD: {
      ValueId dp = b.emitValue(ValueType::f32Ty(1u),
                               TernaryOp{TernaryKind::Dp2Add, b.readSrc(inst, 1u, hint),
                                         b.readSrc(inst, 2u, hint), b.readSrc(inst, 3u, hint)},
                               hint);
      emitFinalWrite(b.splat4(dp));
      return;
    }

    case kD3DSIO_POW: {
      const u32 dstMask = !inst.operands.empty() ? ((inst.operands[0] >> 16u) & 0xfu) : 0xfu;
      const bool scalarSrc =
          inst.operands.size() > 2u &&
          (((inst.operands[1] >> 16u) & 0xffu) == (((inst.operands[1] >> 16u) & 3u) * 0x55u)) &&
          (((inst.operands[2] >> 16u) & 0xffu) == (((inst.operands[2] >> 16u) & 3u) * 0x55u));
      if (scalarSrc || std::popcount(dstMask) == 1) {
        const u8 lane = scalarSrc ? u8{0u} : static_cast<u8>(std::countr_zero(dstMask));
        ValueId s0 =
            b.emitValue(ValueType::f32Ty(1u), ExtractLane{b.readSrc(inst, 1u, hint), lane}, hint);
        ValueId s1 =
            b.emitValue(ValueType::f32Ty(1u), ExtractLane{b.readSrc(inst, 2u, hint), lane}, hint);
        ValueId a = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Abs, s0}, hint);
        ValueId r = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Pow, a, s1}, hint);
        emitFinalWrite(b.splat4(r));
      } else {
        ValueId a = b.emitValue(ValueType::f32Ty(4u),
                                UnaryOp{UnaryKind::Abs, b.readSrc(inst, 1u, hint)}, hint);
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                   BinaryOp{BinaryKind::Pow, a, b.readSrc(inst, 2u, hint)}, hint));
      }
      return;
    }

    case kD3DSIO_CRS:
      emitFinalWrite(b.emitValue(
          ValueType::f32Ty(4u),
          BinaryOp{BinaryKind::Crs, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)}, hint));
      return;

    case kD3DSIO_NRM: {
      ValueId s = b.readSrc(inst, 1u, hint);
      ValueId dp = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, s, s}, hint);
      ValueId r = b.emitValue(ValueType::f32Ty(1u), UnaryOp{UnaryKind::Rsq, dp}, hint);
      ValueId r4 = b.splat4(r);
      ValueId scaled = b.emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, s, r4}, hint);
      ValueId zero = b.constFloat(0.0f);
      ValueId x = b.emitValue(ValueType::f32Ty(1u), ExtractLane{scaled, 0u}, hint);
      ValueId y = b.emitValue(ValueType::f32Ty(1u), ExtractLane{scaled, 1u}, hint);
      ValueId z = b.emitValue(ValueType::f32Ty(1u), ExtractLane{scaled, 2u}, hint);
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), ConstructVec{{x, y, z, zero}, 4u}, hint));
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
      ValueId y = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Mul, y1, y2}, hint);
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
      ValueId cond = b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, sx, zero}, hint);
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
      const u32 rows = (op == kD3DSIO_M4x4 || op == kD3DSIO_M3x4)   ? 4u
                       : (op == kD3DSIO_M4x3 || op == kD3DSIO_M3x3) ? 3u
                                                                    : 2u;
      const BinaryKind dpKind =
          (op == kD3DSIO_M4x4 || op == kD3DSIO_M4x3) ? BinaryKind::Dp4 : BinaryKind::Dp3;
      ValueId src = b.readSrc(inst, 1u, hint);
      auto rel = b.evalRelAddr(inst, 2u);
      std::array<ValueId, 4> elems{};
      ValueId zero = b.constFloat(0.0f);
      for (u32 r = 0; r < 4u; ++r) {
        if (r < rows) {
          D3DRegisterRef rowReg = baseReg;
          rowReg.index += r;
          ValueId rowVal = b.readRegister(rowReg, rel);
          elems[r] = b.emitValue(ValueType::f32Ty(1u), BinaryOp{dpKind, src, rowVal}, hint);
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
        ValueId s0 = b.readSrcScalar(inst, 1u, hint);
        ValueId s1 = b.readSrcScalar(inst, 2u, hint);
        predVal = b.emitValue(ValueType::boolTy(1u),
                              BinaryOp{compareOpFromControls(inst.controls), s0, s1}, hint);
      } else {
        ValueId s0 = b.readSrcScalar(inst, 1u, hint);
        predVal = b.emitValue(ValueType::boolTy(1u),
                              BinaryOp{BinaryKind::Ne, s0, b.constFloat(0.0f)}, hint);
      }
      b.currentRegs[{D3DRegisterKind::Predicate, dst.index}] = predVal;
      return;
    }

    case kD3DSIO_TEXKILL: {
      if (inst.operands.empty()) {
        return;
      }
      const auto dst = b.resolveTokenReg(inst.operands[0]);
      const u32 mask = decodeWriteMask(inst.operands[0]) & 0xfu;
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
      ValueId coord = computeBumpCoord(stage, base, bump);
      ValueId val = sampleTextureStage(stage, coord, SampleKind::Plain, std::nullopt, std::nullopt,
                                       std::nullopt);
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
      ValueId iVec = normalizeVec3(eye);
      // reflect(I, N) = I - 2 * dot(I.xyz, N.xyz) * N
      ValueId ndoti =
          b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Dp3, iVec, nVec}, hint);
      ValueId twoDot = b.emitValue(ValueType::f32Ty(1u),
                                   BinaryOp{BinaryKind::Mul, b.constFloat(2.0f), ndoti}, hint);
      ValueId scaledN = b.emitValue(ValueType::f32Ty(4u),
                                    BinaryOp{BinaryKind::Mul, b.splat4(twoDot), nVec}, hint);
      ValueId refl =
          b.emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, iVec, scaledN}, hint);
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
      ValueId denom = b.emitValue(ValueType::f32Ty(1u),
                                  BinaryOp{BinaryKind::Min, sy, b.constFloat(1.0f)}, hint);
      ValueId ratio = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Div, sx, denom}, hint);
      writeDepthClamped(ratio);
      return;
    }

    case kD3DSIO_TEX:
    case kD3DSIO_TEXLDL:
    case kD3DSIO_TEXLDD: {
      if (decoded.stage != D3DShaderStage::Pixel && op != kD3DSIO_TEXLDL) {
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
        if (decoded.major >= 2u) {
          if (inst.controls == kD3DSI_TEXLD_PROJECT) {
            kind = SampleKind::Project;
          } else if (inst.controls == kD3DSI_TEXLD_BIAS) {
            kind = SampleKind::Bias;
            bias = b.emitValue(ValueType::f32Ty(1u), ExtractLane{coord, 3u}, hint);
          } else if (inst.controls != 0u) {
            b.mod.hasUnsupportedLowering = true;
            b.mod.diagnostic = "unsupported TEX instruction controls";
            return;
          }
        }
        emitFinalWrite(sampleTextureStage(sampIdx, coord, kind, bias, std::nullopt, std::nullopt));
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

void emitReturnOutputs(SsaBuilder& b, const SpirvModule& decoded) {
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

    if (b.mod.stage == D3DShaderStage::Pixel && decoded.major == 1u &&
        out.semantic == OutputSemantic::Color) {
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

std::set<RegKey> prescanLoopDirtyRegs(SsaBuilder& b, const SpirvModule& decoded, size_t bodyStart,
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

void skipDeadStructuredTail(const SpirvModule& decoded, LowerCursor& cur, RegionStop stop) {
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

RegionResult lowerRange(SsaBuilder& b, const SpirvModule& decoded, LowerCursor& cur,
                        RegionStop stop) {
  RegionResult res;
  res.nodes.push_back(BlockNode{b.activeBlock});

  auto wrapWithPredGuard = [&](auto&& bodyEmitter) {
    ValueId p0 = b.readPredBool(0u);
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
    bodyEmitter();

    IfNode ifn;
    ifn.condBlock = condBlock;
    ifn.cond = p0;
    ifn.thenBody.push_back(BlockNode{thenBlock});
    ifn.mergeBlock = mergeBlock;

    if (!b.activeTerminated) {
      const BlockId thenExit = b.activeBlock;
      b.mod.blocks[thenExit.id].terminator = Branch{mergeBlock};
      b.mergePredStatesIntoBlock(mergeBlock, {{thenExit, b.currentRegs}, {condBlock, preMap}});
    } else {
      b.currentRegs = preMap;
    }
    b.setInsertBlock(mergeBlock);
    res.nodes.push_back(std::move(ifn));
    res.nodes.push_back(BlockNode{mergeBlock});
  };

  while (cur.pc < decoded.instructions.size()) {
    if (b.activeTerminated) {
      skipDeadStructuredTail(decoded, cur, stop);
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
      const u32 callId = b.nextCallId++;
      const BlockId entry = b.activeBlock;
      const BlockId callBody = b.createBlock("call_body");
      const BlockId callExit = b.createBlock("call_exit");
      b.mod.blocks[entry.id].terminator = Branch{callBody};

      b.callStack.push_back(SsaBuilder::CallScope{callId, callExit, {}});
      b.setInsertBlock(callBody);
      RegionResult callRes = lowerRange(b, decoded, cur, RegionStop::CallEnd);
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
      b.setInsertBlock(callExit);
      res.nodes.push_back(CallNode{callId, std::move(callRes.nodes), callExit});
      res.nodes.push_back(BlockNode{callExit});
      continue;
    }

    if (inst.opcode == kDXMT9_INTERNAL_CALL_RET) {
      ++cur.pc;
      if (b.callStack.empty()) {
        emitReturnOutputs(b, decoded);
        res.nodes.push_back(ReturnNode{b.activeBlock});
        res.endedWithReturn = true;
      } else {
        auto& scope = b.callStack.back();
        b.mod.blocks[b.activeBlock.id].terminator = Branch{scope.exitBlock};
        scope.retEdges.push_back(
            {b.activeBlock, b.currentRegs, b.legacyTexmVal, b.legacyM3x3PadCount});
        b.activeTerminated = true;
        res.nodes.push_back(CallRetNode{b.activeBlock, scope.exitBlock});
      }
      continue;
    }

    if (inst.opcode == kD3DSIO_RET) {
      ++cur.pc;
      emitReturnOutputs(b, decoded);
      res.nodes.push_back(ReturnNode{b.activeBlock});
      res.endedWithReturn = (stop == RegionStop::End);
      if (stop == RegionStop::End) {
        return res;
      }
      continue;
    }

    if (inst.opcode == kD3DSIO_LOOP || inst.opcode == kD3DSIO_REP) {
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
      ValueId isNeg = b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Lt, rawCount, zeroI});
      ValueId countVal =
          b.emitValue(ValueType::i32Ty(1u), TernaryOp{TernaryKind::Select, isNeg, zeroI, rawCount});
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
      RegionResult bodyRes = lowerRange(b, decoded, cur, RegionStop::EndLoopOrRep);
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
          ValueId curAL = b.readLoopInt();
          ValueId nextAL =
              b.emitValue(ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, curAL, stepAL});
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
      b.setInsertBlock(exitBlock);

      LoopNode ln;
      ln.header = header;
      ln.continueCond = continueCond;
      ln.body = std::move(bodyRes.nodes);
      ln.latch = latch;
      ln.exitBlock = exitBlock;
      res.nodes.push_back(std::move(ln));
      res.nodes.push_back(BlockNode{exitBlock});
      continue;
    }

    if (inst.opcode == kD3DSIO_BREAK || inst.opcode == kD3DSIO_BREAKC ||
        inst.opcode == kD3DSIO_BREAKP) {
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
        res.nodes.push_back(BreakNode{b.activeBlock, scope.exitBlock, std::nullopt});
        b.activeTerminated = true;
        continue;
      }
      ValueId cond{};
      if (inst.opcode == kD3DSIO_BREAK) {
        cond = b.readPredBool(0u);
      } else if (inst.opcode == kD3DSIO_BREAKP) {
        if (inst.operands.empty()) {
          b.mod.hasUnsupportedLowering = true;
          b.mod.diagnostic = "BREAKP missing predicate operand";
          return res;
        }
        const auto predReg = decodeRegisterRef(inst.operands[0], decoded.stage);
        cond = (predReg.kind == D3DRegisterKind::Predicate)
                   ? b.readPredBool(predReg.index)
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
            b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::And, b.readPredBool(0u), cond});
      }
      const BlockId condBlock = b.activeBlock;
      const BlockId breakDoBlock = b.createBlock("break_do");
      const BlockId breakContBlock = b.createBlock("break_cont");
      b.mod.blocks[condBlock.id].terminator = CondBranch{cond, breakDoBlock, breakContBlock};
      b.mod.blocks[breakDoBlock.id].terminator = Branch{scope.exitBlock};
      scope.breakEdges.push_back(
          {breakDoBlock, b.currentRegs, b.legacyTexmVal, b.legacyM3x3PadCount});
      b.setInsertBlock(breakContBlock);
      res.nodes.push_back(BreakNode{breakDoBlock, scope.exitBlock, cond});
      res.nodes.push_back(BlockNode{breakContBlock});
      continue;
    }

    if (inst.opcode == kD3DSIO_IF || inst.opcode == kD3DSIO_IFC) {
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
            b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::And, b.readPredBool(0u), cond});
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
      RegionResult thenRes = lowerRange(b, decoded, cur, RegionStop::ElseOrEndIf);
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
        elseRes = lowerRange(b, decoded, cur, RegionStop::ElseOrEndIf);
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
      b.setInsertBlock(mergeBlock);

      IfNode ifNode;
      ifNode.condBlock = condBlock;
      ifNode.cond = cond;
      ifNode.thenBody = std::move(thenRes.nodes);
      ifNode.elseBody = std::move(elseRes.nodes);
      ifNode.mergeBlock = mergeBlock;
      res.nodes.push_back(std::move(ifNode));
      res.nodes.push_back(BlockNode{mergeBlock});
      continue;
    }

    ++cur.pc;
    if (inst.predicated) {
      wrapWithPredGuard([&]() { lowerSingleInstruction(b, decoded, inst); });
    } else {
      lowerSingleInstruction(b, decoded, inst);
    }
    if (b.mod.hasUnsupportedLowering) {
      return res;
    }
  }
  return res;
}

// --- Dominators & Verifier Helpers ------------------------------------------

struct CfgAnalysis {
  std::vector<std::vector<u32>> preds;
  std::vector<bool> reachable;
  std::vector<u32> rpo;
  std::vector<u32> idom;

  bool dominates(u32 a, u32 b) const noexcept {
    if (a >= reachable.size() || b >= reachable.size() || !reachable[a] || !reachable[b]) {
      return false;
    }
    u32 cur = b;
    while (cur != a && cur != 0u && cur != kInvalidId) {
      cur = idom[cur];
    }
    return cur == a;
  }
};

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

void compactDeadInstructions(IrModule& mod) {
  std::vector<u32> oldToNew(mod.instructions.size(), kInvalidId);
  std::vector<IrInstruction> kept;
  kept.reserve(mod.instructions.size());
  for (u32 i = 0; i < mod.instructions.size(); ++i) {
    if (!mod.instructions[i].dead) {
      oldToNew[i] = static_cast<u32>(kept.size());
      kept.push_back(std::move(mod.instructions[i]));
    }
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

std::string makeCseKey(const IrInstruction& inst) {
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

}  // namespace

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
      ++clipDistOutCount;
      if (clipDistOutCount > 1u) {
        return reject("multiple ClipDistance outputs violate Apple Metal single clip_distance limit");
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

  auto checkValue = [&](ValueId v, u32 useBlock, u32 usePos, bool phiIncoming,
                        std::string& err) -> bool {
    if (!v.valid() || v.id >= numInsts) {
      err = "operand ValueId out of range";
      return false;
    }
    const u32 db = defBlock[v.id];
    if (db == kInvalidId || !cfg.reachable[db]) {
      err = "operand ValueId is undefined or unreachable";
      return false;
    }
    if (phiIncoming) {
      if (!cfg.dominates(db, useBlock)) {
        err = "Phi incoming value does not dominate predecessor block exit";
        return false;
      }
      return true;
    }
    if (db == useBlock) {
      if (defPos[v.id] >= usePos) {
        err = "same-block operand used before definition";
        return false;
      }
    } else if (!cfg.dominates(db, useBlock)) {
      err = "cross-block operand does not dominate use";
      return false;
    }
    return true;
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

      auto checkOperand = [&](ValueId v) -> bool { return checkValue(v, b, pos, false, err); };

      bool ok = std::visit(
          Overloaded{
              [&](const ConstFloat&) {
                if (inst.type != ValueType::f32Ty(1u)) {
                  err = "ConstFloat type mismatch";
                  return false;
                }
                return true;
              },
              [&](const ConstFloat4&) {
                if (inst.type != ValueType::f32Ty(4u)) {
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
                if (!ct.isFloat() || ct.lanes < 2u || inst.type != ValueType::f32Ty(4u)) {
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
                  if (!checkValue(inVal, predBb.id,
                                  static_cast<u32>(mod.blocks[predBb.id].instIndices.size()), true,
                                  err)) {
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
      std::string err;
      const u32 endPos = static_cast<u32>(bb.instIndices.size());
      if (!checkValue(cbr->cond, b, endPos, false, err)) {
        return reject(std::move(err), b);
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
        if (in.semantic == InputSemantic::VPos || in.semantic == InputSemantic::VFace) {
          continue;
        }
        if (!usedLocs.insert(in.locationIndex).second) {
          return reject("duplicate pixel input locationIndex");
        }
      }
    } else {
      for (const auto& outDecl : mod.outputs) {
        if (outDecl.semantic == OutputSemantic::Position) {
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
        if (auto r = self(self, ln->body); !r) return r;
      } else if (const auto* cn = std::get_if<CallNode>(&node)) {
        if (auto r = self(self, cn->body); !r) return r;
      } else if (const auto* bn = std::get_if<BreakNode>(&node)) {
        if (!bn->fromBlock.valid() || bn->fromBlock.id >= numBlocks || !bn->exitBlock.valid() ||
            bn->exitBlock.id >= numBlocks) {
          return reject("BreakNode block out of range");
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

IrModule lowerD3dbcToSsaIr(const SpirvModule& decoded) {
  SsaBuilder b(decoded);
  if (decoded.words.empty() || decoded.instructions.empty()) {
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
        const u32 usage =
            (decoded.major >= 3u)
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
          switch (usage) {
            case kD3DDeclUsagePosition:
            case kD3DDeclUsagePositionT:
              outSem = OutputSemantic::Position;
              break;
            case kD3DDeclUsageColor:
              outSem = (usageIdx == 0u) ? OutputSemantic::Color : OutputSemantic::SecondaryColor;
              break;
            case kD3DDeclUsageFog:
              outSem = OutputSemantic::Fog;
              break;
            case kD3DDeclUsagePSize:
              outSem = OutputSemantic::PointSize;
              break;
            default:
              outSem = OutputSemantic::Texcoord;
              break;
          }
        }
        b.ensureOutput(reg.kind, reg.index, outSem, usage, usageIdx);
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
    u32 count = (kind == D3DRegisterKind::Temp) ? std::max(maxTempScratch, 32u) : maxTexOutScratch;
    b.mod.scratches.push_back(ScratchDecl{sid, count, kind});
    b.scratchMap[{kind, 0u}] = sid;
  }

  const BlockId entry = b.createBlock("entry");
  b.setInsertBlock(entry);

  LowerCursor cur{};
  RegionResult top = lowerRange(b, decoded, cur, RegionStop::End);
  b.mod.structuredBody = std::move(top.nodes);
  if (!b.mod.hasUnsupportedLowering && !top.endedWithReturn && !b.activeTerminated) {
    emitReturnOutputs(b, decoded);
  }
  return std::move(b.mod);
}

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
    const bool is3d = (tt == core::TextureType::Cube || tt == core::TextureType::Volume);
    // D3D9 pixel-shader 2D samples can bind hardware shadow-compare depth textures
    // (D24X8/D24S8/D16/D32/D24FS8) at draw time where lane `.z` carries the
    // shadow-compare reference depth (e.g. `tex2Dproj` / `tex2Dlod` in HWDST/PCF).
    // Preserve lane `.z` unless ABI lowering has already proven the sampler is not
    // shadow-compare.
    const bool mayCompareZ =
        (mod.stage == D3DShaderStage::Pixel) && (tt == core::TextureType::TwoD) &&
        ((mod.abiContract.has_value() && samplerIndex < 16u &&
          ((mod.abiContract->shadowCompareUsedMask & (1u << samplerIndex)) != 0u)) ||
         (!mod.abiContract.has_value() && preserveShadowCompareZ));
    const u8 baseMask = (is3d || mayCompareZ) ? 0x7u : 0x3u;
    if (st.projected || st.kind == SampleKind::Project ||
        ((st.kind == SampleKind::Bias || st.kind == SampleKind::Lod) &&
         !st.biasOrLod.has_value())) {
      return static_cast<u8>(baseMask | 0x8u);
    }
    return baseMask;
  };
  auto sampleDerivMask = [&](const SampleTex& st) noexcept -> u8 {
    core::TextureType tt = core::TextureType::TwoD;
    if (st.sampler.valid() && st.sampler.id < mod.samplers.size()) {
      tt = mod.samplers[st.sampler.id].textureType;
    }
    return (tt == core::TextureType::Cube || tt == core::TextureType::Volume) ? 0x7u : 0x3u;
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

// --- SSA Optimizer ----------------------------------------------------------

IrOptStats optimizeSsaIrOnce(IrModule& mod, const IrOptOptions& opts) {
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
            }
          } else if (const auto* tern = std::get_if<TernaryOp>(&inst.payload)) {
            if (tern->op == TernaryKind::Select) {
              if (auto cb = asConstBool(mod, tern->a)) {
                ValueId chosen = *cb ? tern->b : tern->c;
                if (auto cv = asConstFloatVec(mod, chosen)) {
                  replaceWithFloat4(*cv);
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
                replacement.push_back(ValueId{});
                rebuilt.push_back(newId);
                return ValueId{newId};
              };
              if (isAllConstVal(expVal, 3.0f)) {
                const ValueId x2 = emitMulBefore(base, base);
                mod.instructions[instIdx].payload = BinaryOp{BinaryKind::Mul, x2, base};
                ++stats.simplifiedAlgebra;
                blockMutated = true;
              } else if (isAllConstVal(expVal, 4.0f)) {
                const ValueId x2 = emitMulBefore(base, base);
                mod.instructions[instIdx].payload = BinaryOp{BinaryKind::Mul, x2, x2};
                ++stats.simplifiedAlgebra;
                blockMutated = true;
              } else if (isAllConstVal(expVal, 8.0f)) {
                const ValueId x2 = emitMulBefore(base, base);
                const ValueId x4 = emitMulBefore(x2, x2);
                mod.instructions[instIdx].payload = BinaryOp{BinaryKind::Mul, x4, x4};
                ++stats.simplifiedAlgebra;
                blockMutated = true;
              } else if (isAllConstVal(expVal, 16.0f)) {
                const ValueId x2 = emitMulBefore(base, base);
                const ValueId x4 = emitMulBefore(x2, x2);
                const ValueId x8 = emitMulBefore(x4, x4);
                mod.instructions[instIdx].payload = BinaryOp{BinaryKind::Mul, x8, x8};
                ++stats.simplifiedAlgebra;
                blockMutated = true;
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
          if (const auto* swz = std::get_if<Swizzle>(&inst.payload)) {
            if (swz->outLanes == mod.instructions[swz->src.id].type.lanes && swz->lanes[0] == 0u &&
                swz->lanes[1] == 1u && swz->lanes[2] == 2u && swz->lanes[3] == 3u) {
              replacement[instIdx] = swz->src;
              ++stats.simplifiedAlgebra;
              continue;
            }
          } else if (const auto* wm = std::get_if<WriteMaskMerge>(&inst.payload)) {
            if (wm->mask == 0xfu) {
              replacement[instIdx] = wm->value;
              ++stats.simplifiedAlgebra;
              continue;
            }
            if (wm->mask == 0u) {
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
                if (isAllVal(bin->rhs, 1.0f)) {
                  replacement[instIdx] = bin->lhs;
                  ++stats.simplifiedAlgebra;
                  continue;
                }
                if (isAllVal(bin->rhs, 2.0f)) {
                  inst.payload = BinaryOp{BinaryKind::Mul, bin->lhs, bin->lhs};
                  ++stats.simplifiedAlgebra;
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
            self(self, ln->body);
          } else if (auto* cn = std::get_if<CallNode>(&node)) {
            self(self, cn->body);
          } else if (auto* bn = std::get_if<BreakNode>(&node)) {
            if (bn->fromBlock.valid() && bn->fromBlock.id < cfg.reachable.size() &&
                !cfg.reachable[bn->fromBlock.id]) {
              continue;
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

  compactDeadInstructions(mod);
  return stats;
}

IrOptStats optimizeSsaIr(IrModule& mod, const IrOptOptions& opts) {
  IrOptStats total{};
  for (int iter = 0; iter < 2; ++iter) {
    const IrOptStats s = optimizeSsaIrOnce(mod, opts);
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

// --- Monotone {Float, Half} Precision Inference (spec.md §4) ----------------

ShaderPrecisionPlan inferPrecision(const IrModule& mod, bool enablePartialPrecision) {
  ShaderPrecisionPlan plan{};
  plan.valuePrecision.assign(mod.instructions.size(), Precision::Float);
  plan.outputPrecision.assign(mod.outputs.size(), Precision::Float);
  if (!enablePartialPrecision || mod.instructions.empty()) {
    plan.converged = true;
    return plan;
  }

  // Only promote values when the shader explicitly contains D3DSPDM_PARTIALPRECISION
  // (`_pp`) instructions; non-`_pp` shaders keep exact FP32 constants and arithmetic.
  bool anyPartialHint = false;
  for (const auto& inst : mod.instructions) {
    if (!inst.dead && inst.type.isFloat() && inst.precision == PrecisionHint::Partial) {
      anyPartialHint = true;
      break;
    }
  }
  if (!anyPartialHint) {
    plan.converged = true;
    return plan;
  }

  // Initialize values that have Partial precision hint (`_pp`) as Half candidates;
  // constants start optimistic (Half) only when feeding `_pp` ops and converge
  // monotonically toward Float if any Float consumer reads them.
  auto fitsFp16NormalRange = [](float v) noexcept -> bool {
    if (v == 0.0f) return true;
    const float a = std::fabs(v);
    return std::isfinite(a) && a >= 6.103515625e-5f && a <= 65504.0f;
  };
  for (u32 i = 0; i < mod.instructions.size(); ++i) {
    const auto& inst = mod.instructions[i];
    if (!inst.type.isFloat()) {
      continue;
    }
    if (inst.precision == PrecisionHint::Partial) {
      plan.valuePrecision[i] = Precision::Half;
    } else if (const auto* cf = std::get_if<ConstFloat>(&inst.payload)) {
      if (fitsFp16NormalRange(cf->value)) {
        plan.valuePrecision[i] = Precision::Half;
      }
    } else if (const auto* cf4 = std::get_if<ConstFloat4>(&inst.payload)) {
      if (fitsFp16NormalRange(cf4->value[0]) && fitsFp16NormalRange(cf4->value[1]) &&
          fitsFp16NormalRange(cf4->value[2]) && fitsFp16NormalRange(cf4->value[3])) {
        plan.valuePrecision[i] = Precision::Half;
      }
    }
  }

  // Seed mandatory-Float sites:
  //   - Vertex Position / PointSize / Fog, Pixel Depth
  //   - Texture sample coordinates (`SampleTex::coord`)
  //   - Float-only transcendental/derivative ops (`Rcp`, `Rsq`, `Exp2`, `Log2`, `Sin`, `Cos`, `Pow`, `Ddx`, `Ddy`)
  //   - LoadInput / LoadConstFloat unless explicitly partial
  auto forceFloat = [&](ValueId v) -> bool {
    if (v.valid() && v.id < plan.valuePrecision.size() &&
        plan.valuePrecision[v.id] != Precision::Float) {
      plan.valuePrecision[v.id] = Precision::Float;
      return true;
    }
    return false;
  };

  bool changed = true;
  u32 iters = 0;
  std::vector<ValueId> ops;
  while (changed && iters < 1024u) {
    changed = false;
    ++iters;
    for (u32 i = 0; i < mod.instructions.size(); ++i) {
      const auto& inst = mod.instructions[i];
      if (inst.dead) {
        continue;
      }
      if (const auto* so = std::get_if<StoreOutput>(&inst.payload)) {
        const auto& decl = mod.outputs[so->output.id];
        if (decl.semantic == OutputSemantic::Position || decl.semantic == OutputSemantic::Depth ||
            decl.semantic == OutputSemantic::PointSize ||
            decl.semantic == OutputSemantic::ClipDistance) {
          changed |= forceFloat(so->value);
          plan.outputPrecision[so->output.id] = Precision::Float;
        } else {
          plan.outputPrecision[so->output.id] = plan.valuePrecision[so->value.id];
        }
        continue;
      }
      if (const auto* st = std::get_if<SampleTex>(&inst.payload)) {
        changed |= forceFloat(st->coord);
        continue;
      }
      if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
        if (u->op == UnaryKind::Rcp || u->op == UnaryKind::Rsq || u->op == UnaryKind::Exp2 ||
            u->op == UnaryKind::Exp || u->op == UnaryKind::Log2 || u->op == UnaryKind::Sin ||
            u->op == UnaryKind::Cos || u->op == UnaryKind::Ddx || u->op == UnaryKind::Ddy) {
          changed |= forceFloat(inst.result);
          changed |= forceFloat(u->src);
        }
      } else if (const auto* bin = std::get_if<BinaryOp>(&inst.payload)) {
        if (bin->op == BinaryKind::Pow || bin->op == BinaryKind::Div) {
          changed |= forceFloat(inst.result);
          changed |= forceFloat(bin->lhs);
          changed |= forceFloat(bin->rhs);
        }
      }

      if (inst.type.isFloat() && plan.valuePrecision[i] == Precision::Float) {
        // Any FP32 consumer reading a literal constant promotes that literal back
        // to FP32 so FP32 arithmetic never receives truncated FP16 constants.
        ops.clear();
        collectOperands(inst.payload, ops);
        for (ValueId op : ops) {
          if (op.valid() &&
              (std::holds_alternative<ConstFloat>(mod.instructions[op.id].payload) ||
               std::holds_alternative<ConstFloat4>(mod.instructions[op.id].payload))) {
            changed |= forceFloat(op);
          }
        }
      } else if (inst.type.isFloat() && plan.valuePrecision[i] == Precision::Half) {
        bool forceThisToFloat = std::holds_alternative<LoadConstFloat>(inst.payload) ||
                                std::holds_alternative<LoadRuntimeUniform>(inst.payload) ||
                                std::holds_alternative<LoadFunctionConstant>(inst.payload) ||
                                std::holds_alternative<LoadVertexStream>(inst.payload) ||
                                std::holds_alternative<LoadScratch>(inst.payload);
        if (const auto* li = std::get_if<LoadInput>(&inst.payload)) {
          const auto sem = (li->input.id < mod.inputs.size()) ? mod.inputs[li->input.id].semantic
                                                              : InputSemantic::Texcoord;
          // Allow fragment Color/SecondaryColor inputs (8-bit UNORM) to stay
          // Half on `_pp` shaders while keeping positions/texcoords FP32.
          const bool isFragColor =
              mod.stage == d3d9bc::D3DShaderStage::Pixel && sem == InputSemantic::Color;
          if (!isFragColor) forceThisToFloat = true;
        }
        if (forceThisToFloat) {
          changed |= forceFloat(inst.result);
          continue;
        }
        ops.clear();
        collectOperands(inst.payload, ops);
        for (ValueId op : ops) {
          if (op.valid() && mod.instructions[op.id].type.isFloat() &&
              plan.valuePrecision[op.id] == Precision::Float &&
              inst.precision != PrecisionHint::Partial) {
            changed |= forceFloat(inst.result);
            break;
          }
        }
      }
    }
  }
  plan.converged = !changed;
  plan.iterations = iters;

  // Record boundary cast sites wherever producer and consumer precisions differ.
  for (u32 i = 0; i < mod.instructions.size(); ++i) {
    const auto& inst = mod.instructions[i];
    if (inst.dead) {
      continue;
    }
    const Precision consumerPrec = inst.type.isFloat() ? plan.valuePrecision[i] : Precision::Float;
    ops.clear();
    collectOperands(inst.payload, ops);
    for (u32 opIdx = 0; opIdx < ops.size(); ++opIdx) {
      const ValueId v = ops[opIdx];
      if (v.valid() && mod.instructions[v.id].type.isFloat()) {
        if (plan.valuePrecision[v.id] != consumerPrec) {
          plan.boundaryCastSites.push_back(BoundaryCastSite{i, opIdx, consumerPrec});
        }
      }
    }
  }
  return plan;
}

// --- MSL Emitter from Typed SSA IR ------------------------------------------

std::string emitSsaIrToMsl(const IrModule& mod, const MslEmitOptions& opts) {
  const auto vr = verifyIr(mod);
  if (!vr) {
    return "// invalid SSA IR: " + vr.error().message + "\n";
  }

  const bool isVs = (mod.stage == D3DShaderStage::Vertex);
  const std::string entry =
      !opts.entryName.empty() ? opts.entryName : (isVs ? "vertexMain" : "fragmentMain");
  const u32 constSlot = (opts.entryName.empty() && !isVs) ? 3u : 0u;
  const ShaderPrecisionPlan precPlan =
      opts.emitHalfPrecision ? inferPrecision(mod, true) : ShaderPrecisionPlan{};
  auto effScalarForInst = [&](u32 instIdx) -> ScalarType {
    const auto base = mod.instructions[instIdx].type.scalar;
    if (opts.emitHalfPrecision && base == ScalarType::Float32 &&
        instIdx < precPlan.valuePrecision.size() &&
        precPlan.valuePrecision[instIdx] == Precision::Half) {
      return ScalarType::Float16;
    }
    return base;
  };
  auto effTypeName = [&](u32 instIdx) -> const char* {
    return scalarTypeMslName(effScalarForInst(instIdx), mod.instructions[instIdx].type.lanes);
  };
  auto castExpr = [&](ValueId v, ScalarType dstScalar) -> std::string {
    const std::string name = "v" + std::to_string(v.id);
    const ScalarType srcScalar = effScalarForInst(v.id);
    if (srcScalar == dstScalar || !mod.instructions[v.id].type.isFloat()) {
      return name;
    }
    return std::string(scalarTypeMslName(dstScalar, mod.instructions[v.id].type.lanes)) + "(" +
           name + ")";
  };

  bool usesConsts = false;
  bool usesFfpPsConsts = false;
  u32 maxConstIdx = 0u;
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* lcf = std::get_if<LoadConstFloat>(&inst.payload)) {
      usesConsts = true;
      maxConstIdx = std::max(maxConstIdx, lcf->index);
    } else if (const auto* lru = std::get_if<LoadRuntimeUniform>(&inst.payload)) {
      if (lru->source == RuntimeUniformSource::FfpPsConsts) {
        usesFfpPsConsts = true;
      }
    }
  }
  if (mod.hasRelativeConstReads) {
    maxConstIdx = std::max(maxConstIdx, 255u);
  }

  std::ostringstream out;
  out << "#include <metal_stdlib>\n";
  out << "using namespace metal;\n\n";
  if (usesFfpPsConsts) {
    out << "struct FfpPsConsts {\n"
        << "  float4 textureFactor;\n"
        << "  float4 stageConstants[8];\n"
        << "  float alphaRef;\n"
        << "  float fogStart;\n"
        << "  float fogEnd;\n"
        << "  float fogDensity;\n"
        << "  uint alphaTestEnable;\n"
        << "  uint alphaTestFunc;\n"
        << "  uint fogMode;\n"
        << "  uint fogSource;\n"
        << "  float4 bumpEnvMat[8];\n"
        << "  float2 bumpEnvLum[8];\n"
        << "  float4 fogColor;\n"
        << "};\n\n";
  }

  // Helper functions matching D3D9 semantics.
  out << "inline float4 dxmt9_sincos(float angle) {\n"
      << "  float c = 0.0f;\n"
      << "  float s = sincos(angle, c);\n"
      << "  return float4(c, s, 0.0f, 0.0f);\n"
      << "}\n\n";

  // Determine input/output structs.
  if (isVs) {
    out << "struct VSIn {\n";
    for (const auto& in : mod.inputs) {
      out << "  float4 in" << in.id.id << " [[attribute(" << in.locationIndex << ")]];\n";
    }
    out << "};\n\n";
    out << "struct VSOut {\n";
    bool hasPos = false;
    for (const auto& o : mod.outputs) {
      if (o.semantic == OutputSemantic::Position) {
        hasPos = true;
        out << "  float4 position [[position]];\n";
      } else {
        out << "  " << scalarTypeMslName(o.type.scalar, o.type.lanes) << " out" << o.id.id
            << " [[user(locn" << o.locationIndex << ")]];\n";
      }
    }
    if (!hasPos) {
      out << "  float4 position [[position]];\n";
    }
    out << "};\n\n";
  } else {
    out << "struct FSIn {\n";
    bool hasPos = false;
    bool hasVFace = false;
    for (const auto& in : mod.inputs) {
      if (in.semantic == InputSemantic::VPos) {
        hasPos = true;
        out << "  float4 position [[position]];\n";
      } else if (in.semantic == InputSemantic::VFace) {
        hasVFace = true;
      } else {
        out << "  float4 in" << in.id.id << " [[user(locn" << in.locationIndex << ")]]"
            << (in.centroid ? " [[centroid_perspective]]" : "") << ";\n";
      }
    }
    if (!hasPos) {
      out << "  float4 position [[position]];\n";
    }
    out << "};\n\n";
    out << "struct FSOut {\n";
    for (const auto& o : mod.outputs) {
      if (o.semantic == OutputSemantic::Depth) {
        out << "  float depth [[depth(any)]];\n";
      } else {
        out << "  float4 color" << o.registerIndex << " [[color(" << o.registerIndex << ")]];\n";
      }
    }
    if (mod.outputs.empty()) {
      out << "  float4 color0 [[color(0)]];\n";
    }
    out << "};\n\n";
    (void)hasVFace;
  }

  bool needsFrontFacingParam = false;
  if (!isVs) {
    for (const auto& in : mod.inputs) {
      if (in.semantic == InputSemantic::VFace) {
        needsFrontFacingParam = true;
        break;
      }
    }
  }

  out << (isVs ? "vertex VSOut " : "fragment FSOut ") << entry << "(\n";
  out << (isVs ? "    VSIn in [[stage_in]]" : "    FSIn in [[stage_in]]");
  if (needsFrontFacingParam) {
    out << ",\n    bool frontFacing [[front_facing]]";
  }
  if (usesConsts) {
    out << ",\n    constant float4* cConsts [[buffer(" << constSlot << ")]]";
  }
  if (usesFfpPsConsts) {
    const u32 ffpPsSlot = (usesConsts && constSlot == 3u) ? 6u : 3u;
    out << ",\n    constant FfpPsConsts& ffpPs [[buffer(" << ffpPsSlot << ")]]";
  }
  for (const auto& s : mod.samplers) {
    const char* texTy = "texture2d<float>";
    if (s.textureType == core::TextureType::Cube)
      texTy = "texturecube<float>";
    else if (s.textureType == core::TextureType::Volume)
      texTy = "texture3d<float>";
    out << ",\n    " << texTy << " tex" << s.index << " [[texture(" << s.index << ")]]"
        << ",\n    sampler smp" << s.index << " [[sampler(" << s.index << ")]]";
  }
  out << ") {\n";

  // Pre-declare Phi merge variables and scratches at function top.
  for (const auto& s : mod.scratches) {
    out << "  float4 scratch" << s.id.id << "[" << s.count << "] = {};\n";
  }
  for (const auto& inst : mod.instructions) {
    if (std::holds_alternative<Phi>(inst.payload)) {
      out << "  " << effTypeName(inst.result.id) << " v" << inst.result.id << " = {};\n";
    }
  }
  out << (isVs ? "  VSOut out{};\n" : "  FSOut out{};\n");
  if (isVs) {
    bool hasPos = false;
    for (const auto& o : mod.outputs) {
      if (o.semantic == OutputSemantic::Position) hasPos = true;
    }
    if (!hasPos) {
      out << "  out.position = float4(0.0f, 0.0f, 0.0f, 1.0f);\n";
    }
  }

  auto vname = [](ValueId v) { return "v" + std::to_string(v.id); };

  // Build map from (predecessor block, phi block) -> phi assignments to emit at edge exit.
  std::map<std::pair<u32, u32>, std::vector<std::pair<ValueId, ValueId>>> edgePhiCopies;
  for (u32 b = 0; b < mod.blocks.size(); ++b) {
    for (u32 instIdx : mod.blocks[b].instIndices) {
      if (const auto* phi = std::get_if<Phi>(&mod.instructions[instIdx].payload)) {
        for (const auto& [predBb, inVal] : phi->incoming) {
          edgePhiCopies[{predBb.id, b}].push_back({mod.instructions[instIdx].result, inVal});
        }
      }
    }
  }

  auto emitInst = [&](u32 instIdx, const std::string& indent) {
    const auto& inst = mod.instructions[instIdx];
    if (std::holds_alternative<Phi>(inst.payload)) {
      return;
    }
    const ScalarType dstScalar = effScalarForInst(instIdx);
    const std::string dstTypeStr = effTypeName(instIdx);
    const std::string decl =
        inst.type.isVoid() ? std::string{} : dstTypeStr + " " + vname(inst.result) + " = ";
    std::visit(
        Overloaded{
            [&](const ConstFloat& x) {
              if (dstScalar == ScalarType::Float16) {
                out << indent << decl << "half(" << formatFloatLiteral(x.value) << ");\n";
              } else {
                out << indent << decl << formatFloatLiteral(x.value) << ";\n";
              }
            },
            [&](const ConstFloat4& x) {
              out << indent << decl << dstTypeStr << "(" << formatFloatLiteral(x.value[0]) << ", "
                  << formatFloatLiteral(x.value[1]) << ", " << formatFloatLiteral(x.value[2])
                  << ", " << formatFloatLiteral(x.value[3]) << ");\n";
            },
            [&](const ConstInt& x) { out << indent << decl << x.value << ";\n"; },
            [&](const ConstUInt& x) { out << indent << decl << x.value << "u;\n"; },
            [&](const ConstBool& x) {
              out << indent << decl << (x.value ? "true" : "false") << ";\n";
            },
            [&](const LoadInput& x) {
              const auto& inDecl = mod.inputs[x.input.id];
              if (inDecl.semantic == InputSemantic::VPos) {
                out << indent << decl << dstTypeStr << "(in.position.xy - 0.5f, in.position.zw);\n";
              } else if (inDecl.semantic == InputSemantic::VFace) {
                out << indent << decl << dstTypeStr << "(frontFacing ? 1.0f : -1.0f);\n";
              } else {
                out << indent << decl << dstTypeStr << "(in.in" << x.input.id << ");\n";
              }
            },
            [&](const LoadConstFloat& x) {
              std::string expr =
                  x.relAddr.has_value()
                      ? ("cConsts[clamp(" + std::to_string(static_cast<i32>(x.index)) + " + " +
                         vname(*x.relAddr) + ", 0, " +
                         std::to_string(static_cast<i32>(maxConstIdx)) + ")]")
                      : ("cConsts[" + std::to_string(x.index) + "]");
              if (dstScalar == ScalarType::Float16) {
                expr = dstTypeStr + "(" + expr + ")";
              }
              out << indent << decl << expr << ";\n";
            },
            [&](const LoadConstInt&) { out << indent << decl << "int4(0);\n"; },
            [&](const LoadConstBool&) { out << indent << decl << "false;\n"; },
            [&](const LoadScratch& x) {
              const u32 cap = mod.scratches[x.scratch.id].count;
              out << indent << decl << "scratch" << x.scratch.id << "[clamp(" << vname(x.index)
                  << ", 0, " << static_cast<i32>(cap ? cap - 1u : 0u) << ")];\n";
            },
            [&](const StoreScratch& x) {
              const u32 cap = mod.scratches[x.scratch.id].count;
              std::string idxExpr =
                  "clamp(" + vname(x.index) + ", 0, " + std::to_string(cap ? cap - 1u : 0u) + ")";
              if (x.writeMask == 0xfu) {
                out << indent << "scratch" << x.scratch.id << "[" << idxExpr
                    << "] = " << vname(x.value) << ";\n";
              } else if (x.writeMask != 0u) {
                std::string m;
                for (u8 c = 0; c < 4u; ++c) {
                  if ((x.writeMask & (1u << c)) != 0u) m += laneChar(c);
                }
                out << indent << "scratch" << x.scratch.id << "[" << idxExpr << "]." << m << " = "
                    << vname(x.value) << "." << m << ";\n";
              }
            },
            [&](const UnaryOp& x) {
              const std::string s = castExpr(x.src, dstScalar);
              std::string expr;
              switch (x.op) {
                case UnaryKind::Neg:
                  expr = "-(" + s + ")";
                  break;
                case UnaryKind::Abs:
                  expr = "abs(" + s + ")";
                  break;
                case UnaryKind::Rcp:
                  expr = std::string(dstScalar == ScalarType::Float16 ? "1.0h" : "1.0f") + " / (" +
                         s + ")";
                  break;
                case UnaryKind::Rsq:
                  expr = "rsqrt(" + s + ")";
                  break;
                case UnaryKind::Exp2:
                  expr = "exp2(" + s + ")";
                  break;
                case UnaryKind::Exp:
                  expr = "exp(" + s + ")";
                  break;
                case UnaryKind::Log2:
                  expr = "log2(" + s + ")";
                  break;
                case UnaryKind::Frc:
                  expr = "fract(" + s + ")";
                  break;
                case UnaryKind::Sin:
                  expr = "sin(" + s + ")";
                  break;
                case UnaryKind::Cos:
                  expr = "cos(" + s + ")";
                  break;
                case UnaryKind::Floor:
                  expr = "floor(" + s + ")";
                  break;
                case UnaryKind::Round:
                  expr = "round(" + s + ")";
                  break;
                case UnaryKind::Saturate:
                  expr = "saturate(" + s + ")";
                  break;
                case UnaryKind::Sgn:
                  expr = "sign(" + s + ")";
                  break;
                case UnaryKind::Ddx:
                  expr = "dfdx(" + s + ")";
                  break;
                case UnaryKind::Ddy:
                  expr = "dfdy(" + s + ")";
                  break;
                case UnaryKind::CastF32ToF16:
                  expr = std::string(scalarTypeMslName(ScalarType::Float16, inst.type.lanes)) +
                         "(" + vname(x.src) + ")";
                  break;
                case UnaryKind::CastF16ToF32:
                  expr = std::string(scalarTypeMslName(ScalarType::Float32, inst.type.lanes)) +
                         "(" + vname(x.src) + ")";
                  break;
                case UnaryKind::FloatToInt:
                  expr = std::string(scalarTypeMslName(ScalarType::Int32, inst.type.lanes)) +
                         "(round(float4(" + vname(x.src) + ")))";
                  break;
                case UnaryKind::IntToFloat:
                  expr = std::string(scalarTypeMslName(ScalarType::Float32, inst.type.lanes)) +
                         "(" + vname(x.src) + ")";
                  break;
                case UnaryKind::Not:
                  expr = "!(" + vname(x.src) + ")";
                  break;
              }
              if (x.op == UnaryKind::FloatToInt) {
                expr = std::string(scalarTypeMslName(ScalarType::Int32, inst.type.lanes)) +
                       "(round(" + castExpr(x.src, ScalarType::Float32) + "))";
              }
              out << indent << decl << expr << ";\n";
            },
            [&](const BinaryOp& x) {
              const ScalarType opScalar =
                  mod.instructions[x.lhs.id].type.isFloat()
                      ? ((dstScalar == ScalarType::Float16 &&
                          mod.instructions[x.lhs.id].type.scalar == ScalarType::Float32 &&
                          effScalarForInst(x.lhs.id) == ScalarType::Float16 &&
                          effScalarForInst(x.rhs.id) == ScalarType::Float16)
                             ? ScalarType::Float16
                             : (dstScalar == ScalarType::Float16 ? ScalarType::Float16
                                                                 : ScalarType::Float32))
                      : mod.instructions[x.lhs.id].type.scalar;
              const std::string a = castExpr(x.lhs, opScalar), b = castExpr(x.rhs, opScalar);
              const std::string zero4 =
                  opScalar == ScalarType::Float16 ? "half4(0.0h)" : "float4(0.0f)";
              const std::string one4 =
                  opScalar == ScalarType::Float16 ? "half4(1.0h)" : "float4(1.0f)";
              std::string expr;
              switch (x.op) {
                case BinaryKind::Add:
                  expr = a + " + " + b;
                  break;
                case BinaryKind::Sub:
                  expr = a + " - " + b;
                  break;
                case BinaryKind::Mul:
                  expr = a + " * " + b;
                  break;
                case BinaryKind::Div:
                  expr = a + " / " + b;
                  break;
                case BinaryKind::Min:
                  expr = "min(" + a + ", " + b + ")";
                  break;
                case BinaryKind::Max:
                  expr = "max(" + a + ", " + b + ")";
                  break;
                case BinaryKind::Pow:
                  expr = "pow(" + a + ", " + b + ")";
                  break;
                case BinaryKind::Slt:
                  expr = "select(" + zero4 + ", " + one4 + ", " + a + " < " + b + ")";
                  break;
                case BinaryKind::Sge:
                  expr = "select(" + zero4 + ", " + one4 + ", " + a + " >= " + b + ")";
                  break;
                case BinaryKind::Eq:
                  expr = "(" + a + " == " + b + ")";
                  break;
                case BinaryKind::Ne:
                  expr = "(" + a + " != " + b + ")";
                  break;
                case BinaryKind::Gt:
                  expr = "(" + a + " > " + b + ")";
                  break;
                case BinaryKind::Ge:
                  expr = "(" + a + " >= " + b + ")";
                  break;
                case BinaryKind::Lt:
                  expr = "(" + a + " < " + b + ")";
                  break;
                case BinaryKind::Le:
                  expr = "(" + a + " <= " + b + ")";
                  break;
                case BinaryKind::Dp2:
                  expr = "dot((" + a + ").xy, (" + b + ").xy)";
                  break;
                case BinaryKind::Dp3:
                  expr = "dot((" + a + ").xyz, (" + b + ").xyz)";
                  break;
                case BinaryKind::Dp4:
                  expr = "dot(" + a + ", " + b + ")";
                  break;
                case BinaryKind::Crs:
                  expr = std::string(opScalar == ScalarType::Float16 ? "half4" : "float4") +
                         "(cross((" + a + ").xyz, (" + b + ").xyz), 0.0f)";
                  break;
                case BinaryKind::And:
                  expr = "(" + a + " && " + b + ")";
                  break;
                case BinaryKind::Or:
                  expr = "(" + a + " || " + b + ")";
                  break;
                case BinaryKind::BitAnd:
                  expr = "(" + a + " & " + b + ")";
                  break;
                case BinaryKind::Shr:
                  expr = "(" + a + " >> " + b + ")";
                  break;
              }
              if (inst.type.isFloat() && opScalar != dstScalar) {
                expr = dstTypeStr + "(" + expr + ")";
              }
              out << indent << decl << expr << ";\n";
            },
            [&](const TernaryOp& x) {
              const ScalarType opScalar = mod.instructions[x.b.id].type.isFloat()
                                              ? dstScalar
                                              : mod.instructions[x.b.id].type.scalar;
              const std::string a =
                  (x.op == TernaryKind::Select) ? vname(x.a) : castExpr(x.a, opScalar);
              const std::string b = castExpr(x.b, opScalar), c = castExpr(x.c, opScalar);
              const std::string zero4 =
                  opScalar == ScalarType::Float16 ? "half4(0.0h)" : "float4(0.0f)";
              const std::string half4 =
                  opScalar == ScalarType::Float16 ? "half4(0.5h)" : "float4(0.5f)";
              std::string expr;
              switch (x.op) {
                case TernaryKind::Mad:
                  expr = "fma(" + a + ", " + b + ", " + c + ")";
                  break;
                case TernaryKind::Lrp:
                  expr = "mix(" + c + ", " + b + ", " + a + ")";
                  break;
                case TernaryKind::Cmp:
                  expr = "select(" + c + ", " + b + ", " + a + " >= " + zero4 + ")";
                  break;
                case TernaryKind::Cnd:
                  expr = "select(" + c + ", " + b + ", " + a + " > " + half4 + ")";
                  break;
                case TernaryKind::Dp2Add:
                  expr = "dot((" + a + ").xy, (" + b + ").xy) + (" + c + ").x";
                  break;
                case TernaryKind::Select:
                  expr = "select(" + c + ", " + b + ", " + a + ")";
                  break;
              }
              out << indent << decl << expr << ";\n";
            },
            [&](const Swizzle& x) {
              std::string swz;
              for (u8 i = 0; i < x.outLanes; ++i)
                swz += laneChar(x.lanes[i]);
              out << indent << decl << "(" << castExpr(x.src, dstScalar) << ")." << swz << ";\n";
            },
            [&](const ExtractLane& x) {
              out << indent << decl << "(" << castExpr(x.src, dstScalar) << ")." << laneChar(x.lane)
                  << ";\n";
            },
            [&](const ConstructVec& x) {
              out << indent << decl << dstTypeStr << "(";
              for (u8 i = 0; i < x.count; ++i) {
                if (i > 0u) out << ", ";
                out << castExpr(x.elems[i], dstScalar);
              }
              out << ");\n";
            },
            [&](const WriteMaskMerge& x) {
              const std::string base = castExpr(x.base, dstScalar);
              const std::string val = castExpr(x.value, dstScalar);
              out << indent << decl << dstTypeStr << "(";
              for (u8 c = 0; c < 4u; ++c) {
                if (c > 0u) out << ", ";
                out << (((x.mask & (1u << c)) != 0u) ? val : base) << "." << laneChar(c);
              }
              out << ");\n";
            },
            [&](const SampleTex& x) {
              const auto& sDecl = mod.samplers[x.sampler.id];
              std::string coordExpr = castExpr(x.coord, ScalarType::Float32);
              if (x.kind == SampleKind::Project && sDecl.textureType != core::TextureType::Cube) {
                coordExpr = "((" + coordExpr + ") / (" + coordExpr + ").w)";
              }
              std::string coordArg = (sDecl.textureType == core::TextureType::TwoD ||
                                      sDecl.textureType == core::TextureType::Array2D)
                                         ? "(" + coordExpr + ").xy"
                                         : "(" + coordExpr + ").xyz";
              std::string sampleCall = "tex" + std::to_string(sDecl.index) + ".sample(smp" +
                                       std::to_string(sDecl.index) + ", " + coordArg;
              if (x.kind == SampleKind::Bias && x.biasOrLod) {
                sampleCall += ", bias(" + castExpr(*x.biasOrLod, ScalarType::Float32) + ")";
              } else if (x.kind == SampleKind::Lod && x.biasOrLod) {
                sampleCall += ", level(" + castExpr(*x.biasOrLod, ScalarType::Float32) + ")";
              } else if (x.kind == SampleKind::Grad && x.ddx && x.ddy) {
                if (sDecl.textureType == core::TextureType::TwoD ||
                    sDecl.textureType == core::TextureType::Array2D) {
                  sampleCall += ", gradient2d((" + castExpr(*x.ddx, ScalarType::Float32) +
                                ").xy, (" + castExpr(*x.ddy, ScalarType::Float32) + ").xy)";
                } else if (sDecl.textureType == core::TextureType::Volume) {
                  sampleCall += ", gradient3d((" + castExpr(*x.ddx, ScalarType::Float32) +
                                ").xyz, (" + castExpr(*x.ddy, ScalarType::Float32) + ").xyz)";
                } else {
                  sampleCall += ", gradientcube((" + castExpr(*x.ddx, ScalarType::Float32) +
                                ").xyz, (" + castExpr(*x.ddy, ScalarType::Float32) + ").xyz)";
                }
              }
              sampleCall += ")";
              if (dstScalar == ScalarType::Float16) {
                sampleCall = dstTypeStr + "(" + sampleCall + ")";
              }
              out << indent << decl << sampleCall << ";\n";
            },
            [&](const Discard& x) {
              if (x.condition) {
                out << indent << "if (" << vname(*x.condition) << ") { discard_fragment(); }\n";
              } else {
                out << indent << "discard_fragment();\n";
              }
            },
            [&](const StoreOutput& x) {
              const auto& o = mod.outputs[x.output.id];
              const std::string outVal = castExpr(x.value, o.type.scalar);
              if (isVs) {
                if (o.semantic == OutputSemantic::Position) {
                  out << indent << "out.position = " << outVal << ";\n";
                } else {
                  out << indent << "out.out" << o.id.id << " = " << outVal << ";\n";
                }
              } else {
                if (o.semantic == OutputSemantic::Depth) {
                  out << indent << "out.depth = " << outVal << ";\n";
                } else {
                  out << indent << "out.color" << o.registerIndex << " = " << outVal << ";\n";
                }
              }
            },
            [&](const LoadRuntimeUniform& x) {
              std::string expr = "float4(0.0f)";
              if (x.source == RuntimeUniformSource::FfpPsConsts) {
                if (x.field == RuntimeUniformField::FfpPsBumpEnvMat) {
                  expr = "ffpPs.bumpEnvMat[" + std::to_string(x.index) + "]";
                } else if (x.field == RuntimeUniformField::FfpPsBumpEnvLum) {
                  expr = "float4(ffpPs.bumpEnvLum[" + std::to_string(x.index) + "], 0.0f, 0.0f)";
                }
              }
              if (dstScalar == ScalarType::Float16) {
                expr = dstTypeStr + "(" + expr + ")";
              }
              out << indent << decl << expr << ";\n";
            },
            [&](const LoadFunctionConstant&) {
              out << indent << decl << (inst.type.scalar == ScalarType::UInt32 ? "0u" : "false")
                  << ";\n";
            },
            [&](const LoadVertexStream&) { out << indent << decl << "float4(0.0f);\n"; },
            [&](const Phi&) {},
        },
        inst.payload);
  };

  auto hasEdgePhiCopies = [&](u32 predBb, u32 targetBb) -> bool {
    auto it = edgePhiCopies.find({predBb, targetBb});
    return it != edgePhiCopies.end() && !it->second.empty();
  };

  auto emitEdgePhiCopies = [&](u32 predBb, u32 targetBb, const std::string& indent) {
    auto it = edgePhiCopies.find({predBb, targetBb});
    if (it == edgePhiCopies.end()) {
      return;
    }
    const auto& copies = it->second;
    if (copies.size() == 1u) {
      out << indent << vname(copies[0].first) << " = "
          << castExpr(copies[0].second, effScalarForInst(copies[0].first.id)) << ";\n";
    } else if (copies.size() > 1u) {
      for (size_t i = 0; i < copies.size(); ++i) {
        const ScalarType dstS = effScalarForInst(copies[i].first.id);
        out << indent << effTypeName(copies[i].first.id) << " dxmt9_phi_tmp_" << predBb << "_"
            << targetBb << "_" << i << " = " << castExpr(copies[i].second, dstS) << ";\n";
      }
      for (size_t i = 0; i < copies.size(); ++i) {
        out << indent << vname(copies[i].first) << " = dxmt9_phi_tmp_" << predBb << "_" << targetBb
            << "_" << i << ";\n";
      }
    }
  };

  auto emitBlockInsts = [&](u32 blockId, const std::string& indent) {
    for (u32 idx : mod.blocks[blockId].instIndices) {
      emitInst(idx, indent);
    }
  };

  auto emitBlockBody = [&](u32 blockId, const std::string& indent) {
    emitBlockInsts(blockId, indent);
    if (const auto* br = std::get_if<Branch>(&mod.blocks[blockId].terminator)) {
      emitEdgePhiCopies(blockId, br->target.id, indent);
    }
  };

  auto emitStructured = [&](auto& self, const std::vector<StructuredNode>& nodes,
                            const std::string& indent) -> void {
    for (const auto& node : nodes) {
      std::visit(Overloaded{
                     [&](const BlockNode& bn) { emitBlockBody(bn.block.id, indent); },
                     [&](const IfNode& ifn) {
                       out << indent << "if (" << vname(ifn.cond) << ") {\n";
                       self(self, ifn.thenBody, indent + "  ");
                       if (!ifn.elseBody.empty()) {
                         out << indent << "} else {\n";
                         self(self, ifn.elseBody, indent + "  ");
                       } else if (ifn.mergeBlock.valid() &&
                                  hasEdgePhiCopies(ifn.condBlock.id, ifn.mergeBlock.id)) {
                         out << indent << "} else {\n";
                         emitEdgePhiCopies(ifn.condBlock.id, ifn.mergeBlock.id, indent + "  ");
                       }
                       out << indent << "}\n";
                     },
                     [&](const LoopNode& ln) {
                       out << indent << "for (;;) {\n";
                       emitBlockInsts(ln.header.id, indent + "  ");
                       if (ln.continueCond.valid()) {
                         out << indent << "  if (!(" << vname(ln.continueCond) << ")) {\n";
                         emitEdgePhiCopies(ln.header.id, ln.exitBlock.id, indent + "    ");
                         out << indent << "    break;\n";
                         out << indent << "  }\n";
                       }
                       self(self, ln.body, indent + "  ");
                       out << indent << "}\n";
                     },
                     [&](const BreakNode& bn) {
                       if (bn.cond.has_value()) {
                         out << indent << "if (" << vname(*bn.cond) << ") {\n";
                         emitEdgePhiCopies(bn.fromBlock.id, bn.exitBlock.id, indent + "  ");
                         out << indent << "  break;\n";
                         out << indent << "}\n";
                       } else {
                         emitEdgePhiCopies(bn.fromBlock.id, bn.exitBlock.id, indent);
                         out << indent << "break;\n";
                       }
                     },
                     [&](const CallNode& cn) {
                       out << indent << "[&]() {\n";
                       self(self, cn.body, indent + "  ");
                       out << indent << "}();\n";
                     },
                     [&](const CallRetNode& crn) {
                       emitEdgePhiCopies(crn.fromBlock.id, crn.exitBlock.id, indent);
                       out << indent << "return;\n";
                     },
                     [&](const ReturnNode&) { out << indent << "return out;\n"; },
                 },
                 node);
    }
  };

  emitStructured(emitStructured, mod.structuredBody, "  ");
  out << "  return out;\n";
  out << "}\n";
  return out.str();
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
      out << makeCseKey(inst) << "\n";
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
