#include "dxmt9_shader_ssa_ir.hpp"

#include "dxmt9_shader_decoder.hpp"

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
using translator::detail_::decodeRegisterRef;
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

template <class... Ts>
struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <class... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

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

InputSemantic classifyInputSemantic(D3DShaderStage stage,
                                      D3DRegisterKind kind,
                                      u32 regIndex,
                                      u32 usage,
                                      u32 usageIndex,
                                      bool hasDcl) {
  if (kind == D3DRegisterKind::MiscType) {
    return (regIndex == 0u) ? InputSemantic::VPos : InputSemantic::VFace;
  }
  if (stage == D3DShaderStage::Pixel) {
    if (hasDcl) {
      switch (usage) {
        case kD3DDeclUsageColor: return InputSemantic::Color;
        case kD3DDeclUsageTexcoord: return InputSemantic::Texcoord;
        case kD3DDeclUsageFog: return InputSemantic::Fog;
        case kD3DDeclUsagePSize: return InputSemantic::PointSize;
        case kD3DDeclUsagePosition: return InputSemantic::VPos;
        default: return InputSemantic::Other;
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
      case kD3DDeclUsageNormal: return InputSemantic::Normal;
      case kD3DDeclUsageColor: return InputSemantic::Color;
      case kD3DDeclUsageTexcoord: return InputSemantic::Texcoord;
      case kD3DDeclUsageFog: return InputSemantic::Fog;
      case kD3DDeclUsagePSize: return InputSemantic::PointSize;
      default: return InputSemantic::Other;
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
  }, bb.terminator);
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
        case 1: return "bool";
        case 2: return "bool2";
        case 3: return "bool3";
        case 4: return "bool4";
        default: return "bool";
      }
    case ScalarType::Int32:
      switch (lanes) {
        case 1: return "int";
        case 2: return "int2";
        case 3: return "int3";
        case 4: return "int4";
        default: return "int";
      }
    case ScalarType::UInt32:
      switch (lanes) {
        case 1: return "uint";
        case 2: return "uint2";
        case 3: return "uint3";
        case 4: return "uint4";
        default: return "uint";
      }
    case ScalarType::Float16:
      switch (lanes) {
        case 1: return "half";
        case 2: return "half2";
        case 3: return "half3";
        case 4: return "half4";
        default: return "half";
      }
    case ScalarType::Float32:
      switch (lanes) {
        case 1: return "float";
        case 2: return "float2";
        case 3: return "float3";
        case 4: return "float4";
        default: return "float";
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

class SsaBuilder {
 public:
  IrModule mod;
  std::vector<BlockId> blockStack;
  std::map<RegKey, ValueId> currentRegs;
  std::map<RegKey, ScratchId> scratchMap;
  std::map<u32, InputId> inputByReg;
  std::map<RegKey, OutputId> outputByReg;
  std::map<u32, SamplerId> samplerByReg;
  BlockId activeBlock{};
  bool activeTerminated = false;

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

  ValueId emitValue(ValueType ty,
                    InstPayload payload,
                    PrecisionHint hint = PrecisionHint::Full) {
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

  ValueId constFloat(float v) {
    return emitValue(ValueType::f32Ty(1u), ConstFloat{v});
  }

  ValueId constFloat4(float x, float y, float z, float w) {
    return emitValue(ValueType::f32Ty(4u), ConstFloat4{{x, y, z, w}});
  }

  ValueId constInt(i32 v) {
    return emitValue(ValueType::i32Ty(1u), ConstInt{v});
  }

  ValueId constBool(bool v) {
    return emitValue(ValueType::boolTy(1u), ConstBool{v});
  }

  ValueId splat4(ValueId scalar) {
    const auto* inst = mod.getInst(scalar);
    if (inst && inst->type.lanes == 4u) {
      return scalar;
    }
    return emitValue(ValueType::f32Ty(4u), ConstructVec{{scalar, scalar, scalar, scalar}, 4u});
  }

  InputId ensureInput(u32 regIndex,
                      D3DRegisterKind kind,
                      InputSemantic sem,
                      u32 usage,
                      u32 usageIndex,
                      bool centroid) {
    const u32 key = (static_cast<u32>(kind) << 16) | (regIndex & 0xffffu);
    auto it = inputByReg.find(key);
    if (it != inputByReg.end()) {
      return it->second;
    }
    InputId id{static_cast<u32>(mod.inputs.size())};
    u32 loc = regIndex;
    auto isInputLocUsed = [&](u32 candidate) {
      for (const auto& existing : mod.inputs) {
        if (mod.stage == D3DShaderStage::Pixel &&
            (existing.semantic == InputSemantic::VPos || existing.semantic == InputSemantic::VFace)) {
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
    if (mod.stage == D3DShaderStage::Pixel &&
        sem != InputSemantic::VPos && sem != InputSemantic::VFace) {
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

  OutputId ensureOutput(D3DRegisterKind kind,
                        u32 regIndex,
                        OutputSemantic sem,
                        u32 usage,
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
        case OutputSemantic::Position: loc = 0u; break;
        case OutputSemantic::Color: loc = 0u; break;
        case OutputSemantic::SecondaryColor: loc = 1u; break;
        case OutputSemantic::Texcoord:
          loc = (usageIndex < 8u) ? (2u + usageIndex) : (12u + (usageIndex - 8u));
          break;
        case OutputSemantic::Fog: loc = 10u; break;
        case OutputSemantic::PointSize: loc = 11u; break;
        default: loc = 20u + usageIndex; break;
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

  ValueId readRegister(const D3DRegisterRef& reg,
                       std::optional<ValueId> relAddr) {
    if (relAddr.has_value()) {
      if (reg.kind == D3DRegisterKind::ConstFloat) {
        mod.hasRelativeConstReads = true;
        return emitValue(ValueType::f32Ty(4u), LoadConstFloat{reg.index, relAddr});
      }
      if (auto sIt = scratchMap.find({reg.kind, 0u}); sIt != scratchMap.end()) {
        ValueId baseIdx = constInt(static_cast<i32>(reg.index));
        ValueId effIdx = emitValue(ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, baseIdx, *relAddr});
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
      (void)iv;
      return constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    if (reg.kind == D3DRegisterKind::ConstBool) {
      if (auto defIt = mod.defBools.find(reg.index); defIt != mod.defBools.end()) {
        float b = defIt->second ? 1.0f : 0.0f;
        return constFloat4(b, b, b, b);
      }
      ValueId bv = emitValue(ValueType::boolTy(1u), LoadConstBool{reg.index});
      ValueId f1 = emitValue(ValueType::f32Ty(1u),
                             TernaryOp{TernaryKind::Select, bv, constFloat(1.0f), constFloat(0.0f)});
      return splat4(f1);
    }
    if (reg.kind == D3DRegisterKind::Input || reg.kind == D3DRegisterKind::MiscType ||
        (mod.stage == D3DShaderStage::Pixel && reg.kind == D3DRegisterKind::TexCoordOut)) {
      const InputSemantic sem = classifyInputSemantic(mod.stage, reg.kind, reg.index, 0u, reg.index, false);
      InputId inId = ensureInput(reg.index, reg.kind, sem, 0u, reg.index, false);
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

  void writeRegister(const D3DRegisterRef& reg,
                     std::optional<ValueId> relAddr,
                     ValueId val,
                     u8 writeMask,
                     PrecisionHint hint) {
    if (writeMask == 0u) {
      return;
    }
    if (reg.kind == D3DRegisterKind::Address) {
      ValueId rounded = emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Round, val}, hint);
      RegKey rk{reg.kind, reg.index};
      auto prevIt = currentRegs.find(rk);
      ValueId merged = rounded;
      if (writeMask != 0xfu) {
        ValueId base = (prevIt != currentRegs.end()) ? prevIt->second : constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
        merged = emitValue(ValueType::f32Ty(4u), WriteMaskMerge{base, rounded, writeMask}, hint);
      }
      currentRegs[rk] = merged;
      return;
    }
    if (relAddr.has_value()) {
      if (auto sIt = scratchMap.find({reg.kind, 0u}); sIt != scratchMap.end()) {
        ValueId baseIdx = constInt(static_cast<i32>(reg.index));
        ValueId effIdx = emitValue(ValueType::i32Ty(1u), BinaryOp{BinaryKind::Add, baseIdx, *relAddr});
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
          ensureOutput(reg.kind, reg.index, OutputSemantic::Texcoord, kD3DDeclUsageTexcoord, reg.index);
        }
      }
    } else {
      if (reg.kind == D3DRegisterKind::ColorOut) {
        ensureOutput(reg.kind, reg.index, OutputSemantic::Color, kD3DDeclUsageColor, reg.index);
      } else if (reg.kind == D3DRegisterKind::DepthOut) {
        ensureOutput(reg.kind, 0u, OutputSemantic::Depth, kD3DDeclUsageDepth, 0u);
      }
    }

    RegKey rk{reg.kind, reg.index};
    if (writeMask == 0xfu) {
      currentRegs[rk] = val;
      return;
    }
    auto prevIt = currentRegs.find(rk);
    ValueId base = (prevIt != currentRegs.end()) ? prevIt->second : constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
    ValueId merged = emitValue(ValueType::f32Ty(4u), WriteMaskMerge{base, val, writeMask}, hint);
    currentRegs[rk] = merged;
  }

  std::optional<ValueId> evalRelAddr(const D3DDecodedInstruction& inst, size_t opIdx) {
    if (opIdx >= inst.relAddrTokens.size() || inst.relAddrTokens[opIdx] == 0u) {
      return std::nullopt;
    }
    const u32 relTok = inst.relAddrTokens[opIdx];
    const auto relReg = decodeRegisterRef(relTok, mod.stage);
    const auto relSwz = decodeSwizzle(relTok);
    ValueId relVec = readRegister(relReg, std::nullopt);
    ValueId relLane = emitValue(ValueType::f32Ty(1u), ExtractLane{relVec, static_cast<u8>(relSwz[0] & 3u)});
    return emitValue(ValueType::i32Ty(1u), UnaryOp{UnaryKind::FloatToInt, relLane});
  }

  ValueId applySrcMod(ValueId val, u32 modCode, PrecisionHint hint) {
    switch (modCode) {
      case 0u: return val;
      case 1u: return emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, val}, hint);
      case 2u: return emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, val, constFloat4(0.5f, 0.5f, 0.5f, 0.5f)}, hint);
      case 3u: {
        ValueId b = emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, val, constFloat4(0.5f, 0.5f, 0.5f, 0.5f)}, hint);
        return emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, b}, hint);
      }
      case 4u: {
        ValueId s = emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, val, constFloat4(2.0f, 2.0f, 2.0f, 2.0f)}, hint);
        return emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, s, constFloat4(1.0f, 1.0f, 1.0f, 1.0f)}, hint);
      }
      case 5u: {
        ValueId s = emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, val, constFloat4(2.0f, 2.0f, 2.0f, 2.0f)}, hint);
        ValueId b = emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, s, constFloat4(1.0f, 1.0f, 1.0f, 1.0f)}, hint);
        return emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Neg, b}, hint);
      }
      case 6u:
        return emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Sub, constFloat4(1.0f, 1.0f, 1.0f, 1.0f), val}, hint);
      case 7u:
        return emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, val, constFloat4(2.0f, 2.0f, 2.0f, 2.0f)}, hint);
      case 8u: {
        ValueId s = emitValue(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, val, constFloat4(2.0f, 2.0f, 2.0f, 2.0f)}, hint);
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
        return emitValue(ValueType::f32Ty(4u), TernaryOp{TernaryKind::Select, ne, zero4, one4}, hint);
      }
      default:
        mod.hasUnsupportedLowering = true;
        mod.diagnostic = "unsupported D3D source modifier";
        return val;
    }
  }

  ValueId readSrc(const D3DDecodedInstruction& inst, size_t opIdx, PrecisionHint hint) {
    if (opIdx >= inst.operands.size()) {
      mod.hasUnsupportedLowering = true;
      mod.diagnostic = "missing source operand";
      return constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    const u32 tok = inst.operands[opIdx];
    const auto reg = decodeRegisterRef(tok, mod.stage);
    const auto swz = decodeSwizzle(tok);
    const u32 srcMod = decodeSourceModifier(tok);
    auto relAddr = evalRelAddr(inst, opIdx);
    ValueId raw = readRegister(reg, relAddr);
    ValueId swizzled = raw;
    if (swz[0] != 0u || swz[1] != 1u || swz[2] != 2u || swz[3] != 3u) {
      swizzled = emitValue(ValueType::f32Ty(4u),
                           Swizzle{raw, {swz[0], swz[1], swz[2], swz[3]}, 4u},
                           hint);
    }
    return applySrcMod(swizzled, srcMod, hint);
  }

  ValueId readSrcScalar(const D3DDecodedInstruction& inst, size_t opIdx, PrecisionHint hint) {
    ValueId v = readSrc(inst, opIdx, hint);
    return emitValue(ValueType::f32Ty(1u), ExtractLane{v, 0u}, hint);
  }
};

struct LowerCursor {
  size_t pc = 0;
};

struct RegionResult {
  bool endedWithReturn = false;
  std::vector<StructuredNode> nodes;
};

RegionResult lowerRange(SsaBuilder& b,
                        const SpirvModule& decoded,
                        LowerCursor& cur,
                        bool insideIf);

void lowerSingleInstruction(SsaBuilder& b,
                            const SpirvModule& decoded,
                            const D3DDecodedInstruction& inst) {
  if (inst.predicated) {
    b.mod.hasUnsupportedLowering = true;
    b.mod.diagnostic = "predicated instruction lowering unsupported in SSA IR";
    return;
  }

  const u32 op = inst.opcode;
  const bool hasDst = opcodeWritesFirstOperand(op) && !inst.operands.empty();
  const u32 dstToken = hasDst ? inst.operands[0] : 0u;
  const u32 dstMod = hasDst ? decodeDestModifier(dstToken) : 0u;
  const PrecisionHint hint = ((dstMod & 0x2u) != 0u) ? PrecisionHint::Partial : PrecisionHint::Full;
  const bool saturateDst = (dstMod & 0x1u) != 0u;

  auto emitFinalWrite = [&](ValueId val) {
    if (!hasDst) {
      return;
    }
    const auto dst = decodeRegisterRef(dstToken, decoded.stage);
    u8 mask = static_cast<u8>(decodeWriteMask(dstToken) & 0xfu);
    if (dst.kind == D3DRegisterKind::DepthOut ||
        (dst.kind == D3DRegisterKind::RastOut && dst.index > 0u)) {
      mask = 0x1u;
    }
    ValueId finalVal = saturateDst
                           ? b.emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, val}, hint)
                           : val;
    auto rel = b.evalRelAddr(inst, 0u);
    b.writeRegister(dst, rel, finalVal, mask, hint);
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
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Add, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)},
                                 hint));
      return;

    case kD3DSIO_SUB:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Sub, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)},
                                 hint));
      return;

    case kD3DSIO_MUL:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Mul, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)},
                                 hint));
      return;

    case kD3DSIO_MAD:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 TernaryOp{TernaryKind::Mad, b.readSrc(inst, 1u, hint),
                                           b.readSrc(inst, 2u, hint), b.readSrc(inst, 3u, hint)},
                                 hint));
      return;

    case kD3DSIO_MIN:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Min, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)},
                                 hint));
      return;

    case kD3DSIO_MAX:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Max, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)},
                                 hint));
      return;

    case kD3DSIO_SLT:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Slt, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)},
                                 hint));
      return;

    case kD3DSIO_SGE:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Sge, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)},
                                 hint));
      return;

    case kD3DSIO_RCP:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Rcp, b.readSrc(inst, 1u, hint)},
                                 hint));
      return;

    case kD3DSIO_RSQ: {
      ValueId a = b.emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, b.readSrc(inst, 1u, hint)}, hint);
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Rsq, a}, hint));
      return;
    }

    case kD3DSIO_EXP:
    case kD3DSIO_EXPP:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Exp2, b.readSrc(inst, 1u, hint)},
                                 hint));
      return;

    case kD3DSIO_LOG:
    case kD3DSIO_LOGP: {
      ValueId a = b.emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, b.readSrc(inst, 1u, hint)}, hint);
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Log2, a}, hint));
      return;
    }

    case kD3DSIO_FRC:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Frc, b.readSrc(inst, 1u, hint)},
                                 hint));
      return;

    case kD3DSIO_ABS:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Abs, b.readSrc(inst, 1u, hint)},
                                 hint));
      return;

    case kD3DSIO_SGN:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Sgn, b.readSrc(inst, 1u, hint)},
                                 hint));
      return;

    case kD3DSIO_DSX:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Ddx, b.readSrc(inst, 1u, hint)},
                                 hint));
      return;

    case kD3DSIO_DSY:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 UnaryOp{UnaryKind::Ddy, b.readSrc(inst, 1u, hint)},
                                 hint));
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
      if (inst.coissue && decoded.stage == D3DShaderStage::Pixel &&
          decoded.major == 1u && decoded.minor < 4u) {
        emitFinalWrite(b.readSrc(inst, 2u, hint));
      } else {
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                   TernaryOp{TernaryKind::Cnd, b.readSrc(inst, 1u, hint),
                                             b.readSrc(inst, 2u, hint), b.readSrc(inst, 3u, hint)},
                                   hint));
      }
      return;

    case kD3DSIO_DP3: {
      ValueId dp = b.emitValue(ValueType::f32Ty(1u),
                               BinaryOp{BinaryKind::Dp3, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)},
                               hint);
      emitFinalWrite(b.splat4(dp));
      return;
    }

    case kD3DSIO_DP4: {
      ValueId dp = b.emitValue(ValueType::f32Ty(1u),
                               BinaryOp{BinaryKind::Dp4, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)},
                               hint);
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
      ValueId a = b.emitValue(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Abs, b.readSrc(inst, 1u, hint)}, hint);
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Pow, a, b.readSrc(inst, 2u, hint)},
                                 hint));
      return;
    }

    case kD3DSIO_CRS:
      emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                 BinaryOp{BinaryKind::Crs, b.readSrc(inst, 1u, hint), b.readSrc(inst, 2u, hint)},
                                 hint));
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
      ValueId cw = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Min, sw, b.constFloat(128.0f)}, hint);
      cw = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Max, cw, b.constFloat(-128.0f)}, hint);
      ValueId p = b.emitValue(ValueType::f32Ty(1u), BinaryOp{BinaryKind::Pow, cy, cw}, hint);
      ValueId cond = b.emitValue(ValueType::boolTy(1u), BinaryOp{BinaryKind::Gt, sx, zero}, hint);
      ValueId z = b.emitValue(ValueType::f32Ty(1u), TernaryOp{TernaryKind::Select, cond, p, zero}, hint);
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
      const u32 rows = (op == kD3DSIO_M4x4 || op == kD3DSIO_M3x4) ? 4u
                     : (op == kD3DSIO_M4x3 || op == kD3DSIO_M3x3) ? 3u : 2u;
      const BinaryKind dpKind = (op == kD3DSIO_M4x4 || op == kD3DSIO_M4x3)
                                    ? BinaryKind::Dp4
                                    : BinaryKind::Dp3;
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

    case kD3DSIO_TEXKILL: {
      if (inst.operands.empty()) {
        return;
      }
      const auto dst = decodeRegisterRef(inst.operands[0], decoded.stage);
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

    case kD3DSIO_TEX:
    case kD3DSIO_TEXLDL:
    case kD3DSIO_TEXLDD: {
      if (decoded.stage != D3DShaderStage::Pixel && op != kD3DSIO_TEXLDL) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "non-TEXLDL texture sample in vertex shader";
        return;
      }
      if (inst.operands.size() < 3u) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "texture sample missing operands";
        return;
      }
      const u32 sampIdx = translator::detail_::textureSamplerIndex(inst, decoded.stage);
      const auto texType = sampIdx < decoded.samplerTextureTypes.size()
                               ? decoded.samplerTextureTypes[sampIdx]
                               : core::TextureType::TwoD;
      SamplerId sampId = b.ensureSampler(sampIdx, texType);
      ValueId coord = b.readSrc(inst, 1u, hint);
      if (op == kD3DSIO_TEX) {
        SampleKind kind = SampleKind::Plain;
        std::optional<ValueId> bias;
        if (inst.controls == kD3DSI_TEXLD_PROJECT) {
          kind = SampleKind::Project;
        } else if (inst.controls == kD3DSI_TEXLD_BIAS) {
          kind = SampleKind::Bias;
          bias = b.emitValue(ValueType::f32Ty(1u), ExtractLane{coord, 3u}, hint);
        }
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                   SampleTex{sampId, kind, coord, bias, std::nullopt, std::nullopt},
                                   hint));
      } else if (op == kD3DSIO_TEXLDL) {
        ValueId lod = b.emitValue(ValueType::f32Ty(1u), ExtractLane{coord, 3u}, hint);
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                   SampleTex{sampId, SampleKind::Lod, coord, lod, std::nullopt, std::nullopt},
                                   hint));
      } else {
        ValueId ddx = b.readSrc(inst, 3u, hint);
        ValueId ddy = b.readSrc(inst, 4u, hint);
        emitFinalWrite(b.emitValue(ValueType::f32Ty(4u),
                                   SampleTex{sampId, SampleKind::Grad, coord, std::nullopt, ddx, ddy},
                                   hint));
      }
      return;
    }

    default:
      b.mod.hasUnsupportedLowering = true;
      b.mod.diagnostic = "unsupported D3DBC opcode in SSA IR: " +
                         translator::detail_::opcodeName(op);
      return;
  }
}

void emitReturnOutputs(SsaBuilder& b, const SpirvModule& decoded) {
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
    ValueId regVal{};
    if (auto sIt = b.scratchMap.find({kind, 0u}); sIt != b.scratchMap.end()) {
      regVal = b.emitValue(ValueType::f32Ty(4u),
                           LoadScratch{sIt->second, b.constInt(static_cast<i32>(out.registerIndex))});
    } else if (auto it = b.currentRegs.find({kind, out.registerIndex});
               it != b.currentRegs.end()) {
      regVal = it->second;
    } else {
      regVal = b.constFloat4(0.0f, 0.0f, 0.0f, (out.semantic == OutputSemantic::Position) ? 1.0f : 0.0f);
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

RegionResult lowerRange(SsaBuilder& b,
                        const SpirvModule& decoded,
                        LowerCursor& cur,
                        bool insideIf) {
  RegionResult res;
  res.nodes.push_back(BlockNode{b.activeBlock});

  while (cur.pc < decoded.instructions.size()) {
    const auto& inst = decoded.instructions[cur.pc];
    if (inst.opcode == kD3DSIO_ELSE || inst.opcode == kD3DSIO_ENDIF) {
      if (!insideIf) {
        b.mod.hasUnsupportedLowering = true;
        b.mod.diagnostic = "unmatched ELSE/ENDIF";
      }
      return res;
    }

    if (inst.opcode == kD3DSIO_RET) {
      ++cur.pc;
      if (!insideIf) {
        emitReturnOutputs(b, decoded);
        res.endedWithReturn = true;
        return res;
      }
      b.mod.hasUnsupportedLowering = true;
      b.mod.diagnostic = "RET inside conditional branch unsupported in SSA IR";
      return res;
    }

    if (inst.opcode == kD3DSIO_LOOP || inst.opcode == kD3DSIO_ENDLOOP ||
        inst.opcode == kD3DSIO_REP || inst.opcode == kD3DSIO_ENDREP ||
        inst.opcode == kD3DSIO_BREAK || inst.opcode == kD3DSIO_BREAKC ||
        inst.opcode == kD3DSIO_BREAKP ||
        inst.opcode == kDXMT9_INTERNAL_CALL_BEGIN ||
        inst.opcode == kDXMT9_INTERNAL_CALL_END ||
        inst.opcode == kDXMT9_INTERNAL_CALL_RET) {
      b.mod.hasUnsupportedLowering = true;
      b.mod.diagnostic = "loop/subroutine control flow unsupported in SSA IR";
      ++cur.pc;
      return res;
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
        BinaryKind cmpOp = BinaryKind::Eq;
        switch (inst.controls & 0xfu) {
          case 1: cmpOp = BinaryKind::Gt; break;
          case 2: cmpOp = BinaryKind::Eq; break;
          case 3: cmpOp = BinaryKind::Ge; break;
          case 4: cmpOp = BinaryKind::Lt; break;
          case 5: cmpOp = BinaryKind::Ne; break;
          case 6: cmpOp = BinaryKind::Le; break;
          default: cmpOp = BinaryKind::Eq; break;
        }
        cond = b.emitValue(ValueType::boolTy(1u), BinaryOp{cmpOp, s0, s1});
      }

      const BlockId condBlock = b.activeBlock;
      const auto preMap = b.currentRegs;

      const BlockId thenEntry = b.createBlock("if_then");
      b.setInsertBlock(thenEntry);
      b.currentRegs = preMap;
      RegionResult thenRes = lowerRange(b, decoded, cur, true);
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
      std::map<RegKey, ValueId> elseMap = preMap;
      if (hasElse) {
        elseEntry = b.createBlock("if_else");
        b.setInsertBlock(elseEntry);
        b.currentRegs = preMap;
        elseRes = lowerRange(b, decoded, cur, true);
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

      const BlockId mergeBlock = b.createBlock("if_merge");
      b.mod.blocks[condBlock.id].terminator =
          CondBranch{cond, thenEntry, hasElse ? elseEntry : mergeBlock};
      b.mod.blocks[thenExit.id].terminator = Branch{mergeBlock};
      if (hasElse) {
        b.mod.blocks[elseIncoming.id].terminator = Branch{mergeBlock};
      }

      b.setInsertBlock(mergeBlock);
      std::set<RegKey> allKeys;
      for (const auto& [k, _] : thenMap) allKeys.insert(k);
      for (const auto& [k, _] : elseMap) allKeys.insert(k);

      std::map<RegKey, ValueId> mergedMap;
      for (const auto& k : allKeys) {
        auto tIt = thenMap.find(k);
        auto eIt = elseMap.find(k);
        ValueId tVal = (tIt != thenMap.end()) ? tIt->second : b.constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
        ValueId eVal = (eIt != elseMap.end()) ? eIt->second : b.constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
        if (tVal == eVal) {
          mergedMap[k] = tVal;
        } else {
          // Ensure incoming values exist in the respective predecessor if newly created zero.
          if (tIt == thenMap.end()) {
            b.setInsertBlock(thenExit);
            tVal = b.constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
          }
          if (eIt == elseMap.end()) {
            b.setInsertBlock(elseIncoming);
            eVal = b.constFloat4(0.0f, 0.0f, 0.0f, 0.0f);
          }
          b.setInsertBlock(mergeBlock);
          mergedMap[k] = b.emitPhi(mergeBlock, ValueType::f32Ty(4u),
                                   {{thenExit, tVal}, {elseIncoming, eVal}});
        }
      }
      b.currentRegs = std::move(mergedMap);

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
    lowerSingleInstruction(b, decoded, inst);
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
        [&](ConstBool&) {},
        [&](LoadInput&) {},
        [&](LoadConstFloat& p) { if (p.relAddr) remapVal(*p.relAddr); },
        [&](LoadConstInt&) {},
        [&](LoadConstBool&) {},
        [&](LoadScratch& p) { remapVal(p.index); },
        [&](StoreScratch& p) { remapVal(p.index); remapVal(p.value); },
        [&](UnaryOp& p) { remapVal(p.src); },
        [&](BinaryOp& p) { remapVal(p.lhs); remapVal(p.rhs); },
        [&](TernaryOp& p) { remapVal(p.a); remapVal(p.b); remapVal(p.c); },
        [&](Swizzle& p) { remapVal(p.src); },
        [&](ExtractLane& p) { remapVal(p.src); },
        [&](ConstructVec& p) {
          for (u8 c = 0; c < p.count && c < 4u; ++c) remapVal(p.elems[c]);
        },
        [&](WriteMaskMerge& p) { remapVal(p.base); remapVal(p.value); },
        [&](SampleTex& p) {
          remapVal(p.coord);
          if (p.biasOrLod) remapVal(*p.biasOrLod);
          if (p.ddx) remapVal(*p.ddx);
          if (p.ddy) remapVal(*p.ddy);
        },
        [&](Discard& p) { if (p.condition) remapVal(*p.condition); },
        [&](StoreOutput& p) { remapVal(p.value); },
        [&](Phi& p) {
          for (auto& [_, val] : p.incoming) remapVal(val);
        },
    }, kept[i].payload);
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
      for (auto& ch : ifn->thenBody) self(self, ch);
      for (auto& ch : ifn->elseBody) self(self, ch);
    } else if (auto* ln = std::get_if<LoopNode>(&node)) {
      for (auto& ch : ln->body) self(self, ch);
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
      [&](const ConstBool&) {},
      [&](const LoadInput&) {},
      [&](const LoadConstFloat& x) { if (x.relAddr) out.push_back(*x.relAddr); },
      [&](const LoadConstInt&) {},
      [&](const LoadConstBool&) {},
      [&](const LoadScratch& x) { out.push_back(x.index); },
      [&](const StoreScratch& x) { out.push_back(x.index); out.push_back(x.value); },
      [&](const UnaryOp& x) { out.push_back(x.src); },
      [&](const BinaryOp& x) { out.push_back(x.lhs); out.push_back(x.rhs); },
      [&](const TernaryOp& x) { out.push_back(x.a); out.push_back(x.b); out.push_back(x.c); },
      [&](const Swizzle& x) { out.push_back(x.src); },
      [&](const ExtractLane& x) { out.push_back(x.src); },
      [&](const ConstructVec& x) {
        for (u8 i = 0; i < x.count && i < 4u; ++i) out.push_back(x.elems[i]);
      },
      [&](const WriteMaskMerge& x) { out.push_back(x.base); out.push_back(x.value); },
      [&](const SampleTex& x) {
        out.push_back(x.coord);
        if (x.biasOrLod) out.push_back(*x.biasOrLod);
        if (x.ddx) out.push_back(*x.ddx);
        if (x.ddy) out.push_back(*x.ddy);
      },
      [&](const Discard& x) { if (x.condition) out.push_back(*x.condition); },
      [&](const StoreOutput& x) { out.push_back(x.value); },
      [&](const Phi& x) {
        for (const auto& [_, v] : x.incoming) out.push_back(v);
      },
  }, p);
}

bool isPureInstruction(const InstPayload& p) {
  return !std::holds_alternative<StoreScratch>(p) &&
         !std::holds_alternative<LoadScratch>(p) &&
         !std::holds_alternative<SampleTex>(p) &&
         !std::holds_alternative<Discard>(p) &&
         !std::holds_alternative<StoreOutput>(p) &&
         !std::holds_alternative<Phi>(p);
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
  std::visit(Overloaded{
      [&](const ConstFloat& x) { os << "cf:" << std::bit_cast<u32>(x.value); },
      [&](const ConstFloat4& x) {
        os << "cf4:" << std::bit_cast<u32>(x.value[0]) << "," << std::bit_cast<u32>(x.value[1])
           << "," << std::bit_cast<u32>(x.value[2]) << "," << std::bit_cast<u32>(x.value[3]);
      },
      [&](const ConstInt& x) { os << "ci:" << x.value; },
      [&](const ConstBool& x) { os << "cb:" << (x.value ? 1 : 0); },
      [&](const LoadInput& x) { os << "in:" << x.input.id; },
      [&](const LoadConstFloat& x) {
        os << "lcf:" << x.index << ":" << (x.relAddr ? x.relAddr->id : kInvalidId);
      },
      [&](const LoadConstInt& x) { os << "lci:" << x.index; },
      [&](const LoadConstBool& x) { os << "lcb:" << x.index; },
      [&](const UnaryOp& x) { os << "u:" << static_cast<u32>(x.op) << ":" << x.src.id; },
      [&](const BinaryOp& x) {
        os << "b:" << static_cast<u32>(x.op) << ":" << x.lhs.id << ":" << x.rhs.id;
      },
      [&](const TernaryOp& x) {
        os << "t:" << static_cast<u32>(x.op) << ":" << x.a.id << ":" << x.b.id << ":" << x.c.id;
      },
      [&](const Swizzle& x) {
        os << "swz:" << x.src.id << ":" << static_cast<u32>(x.outLanes) << ":"
           << static_cast<u32>(x.lanes[0]) << "," << static_cast<u32>(x.lanes[1]) << ","
           << static_cast<u32>(x.lanes[2]) << "," << static_cast<u32>(x.lanes[3]);
      },
      [&](const ExtractLane& x) { os << "ex:" << x.src.id << ":" << static_cast<u32>(x.lane); },
      [&](const ConstructVec& x) {
        os << "cv:" << static_cast<u32>(x.count);
        for (u8 i = 0; i < x.count && i < 4u; ++i) os << ":" << x.elems[i].id;
      },
      [&](const WriteMaskMerge& x) {
        os << "wm:" << x.base.id << ":" << x.value.id << ":" << static_cast<u32>(x.mask);
      },
      [&](const auto&) { os << "impure"; },
  }, inst.payload);
  return os.str();
}

}  // namespace

VerifyResult verifyIr(const IrModule& mod) {
  if (mod.hasUnsupportedLowering) {
    return {false, mod.diagnostic.empty() ? "unsupported lowering" : mod.diagnostic, kInvalidId, kInvalidId};
  }
  if (mod.blocks.empty()) {
    return {false, "module has no basic blocks", kInvalidId, kInvalidId};
  }
  const u32 numBlocks = static_cast<u32>(mod.blocks.size());
  const u32 numInsts = static_cast<u32>(mod.instructions.size());

  for (u32 b = 0; b < numBlocks; ++b) {
    if (mod.blocks[b].id.id != b) {
      return {false, "block id mismatch", b, kInvalidId};
    }
    const auto failTerm = std::visit(Overloaded{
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
    }, mod.blocks[b].terminator);
    if (failTerm.has_value()) {
      return {false, *failTerm, b, kInvalidId};
    }
  }

  for (const auto& out : mod.outputs) {
    if ((out.semantic == OutputSemantic::Position || out.semantic == OutputSemantic::Depth) &&
        out.type.scalar != ScalarType::Float32) {
      return {false, "mandatory-Float output does not have Float32 scalar type", kInvalidId, kInvalidId};
    }
  }

  std::vector<u32> defBlock(numInsts, kInvalidId);
  std::vector<u32> defPos(numInsts, kInvalidId);
  for (u32 b = 0; b < numBlocks; ++b) {
    bool seenNonPhi = false;
    for (u32 pos = 0; pos < mod.blocks[b].instIndices.size(); ++pos) {
      const u32 idx = mod.blocks[b].instIndices[pos];
      if (idx >= numInsts) {
        return {false, "instruction index out of range", b, idx};
      }
      if (defBlock[idx] != kInvalidId) {
        return {false, "instruction defined in multiple blocks (violates SSA single-def)", b, idx};
      }
      const auto& inst = mod.instructions[idx];
      if (inst.dead) {
        return {false, "dead instruction still referenced in block", b, idx};
      }
      if (!isValidValueType(inst.type)) {
        return {false, "invalid instruction ValueType", b, idx};
      }
      if (inst.type.isVoid() && inst.result.valid()) {
        return {false, "void instruction must not have a ValueId result", b, idx};
      }
      if (!inst.type.isVoid() && inst.result.id != idx) {
        return {false, "non-void instruction result id must match instruction index", b, idx};
      }
      if (std::holds_alternative<Phi>(inst.payload)) {
        if (seenNonPhi) {
          return {false, "Phi instruction must appear at top of block", b, idx};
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

      auto checkOperand = [&](ValueId v) -> bool {
        return checkValue(v, b, pos, false, err);
      };

      bool ok = std::visit(Overloaded{
          [&](const ConstFloat&) {
            if (inst.type != ValueType::f32Ty(1u)) { err = "ConstFloat type mismatch"; return false; }
            return true;
          },
          [&](const ConstFloat4&) {
            if (inst.type != ValueType::f32Ty(4u)) { err = "ConstFloat4 type mismatch"; return false; }
            return true;
          },
          [&](const ConstInt&) {
            if (inst.type != ValueType::i32Ty(1u)) { err = "ConstInt type mismatch"; return false; }
            return true;
          },
          [&](const ConstBool&) {
            if (inst.type != ValueType::boolTy(1u)) { err = "ConstBool type mismatch"; return false; }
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
            if (inst.type != ValueType::f32Ty(4u)) { err = "LoadConstFloat must return f32x4"; return false; }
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
            if (inst.type != ValueType::i32Ty(4u)) { err = "LoadConstInt must return i32x4"; return false; }
            return true;
          },
          [&](const LoadConstBool&) {
            if (inst.type != ValueType::boolTy(1u)) { err = "LoadConstBool must return bool"; return false; }
            return true;
          },
          [&](const LoadScratch& p) {
            if (!p.scratch.valid() || p.scratch.id >= mod.scratches.size()) {
              err = "LoadScratch id out of range"; return false;
            }
            if (!checkOperand(p.index)) return false;
            if (mod.instructions[p.index.id].type != ValueType::i32Ty(1u) ||
                inst.type != ValueType::f32Ty(4u)) {
              err = "LoadScratch type mismatch"; return false;
            }
            return true;
          },
          [&](const StoreScratch& p) {
            if (!p.scratch.valid() || p.scratch.id >= mod.scratches.size() || p.writeMask > 0xfu) {
              err = "StoreScratch invalid id or mask"; return false;
            }
            if (!checkOperand(p.index) || !checkOperand(p.value)) return false;
            if (!inst.type.isVoid() ||
                mod.instructions[p.index.id].type != ValueType::i32Ty(1u) ||
                mod.instructions[p.value.id].type != ValueType::f32Ty(4u)) {
              err = "StoreScratch type mismatch"; return false;
            }
            return true;
          },
          [&](const UnaryOp& p) {
            if (!checkOperand(p.src)) return false;
            const ValueType st = mod.instructions[p.src.id].type;
            switch (p.op) {
              case UnaryKind::CastF32ToF16:
                if (st.scalar != ScalarType::Float32 || inst.type != ValueType::f16Ty(st.lanes)) {
                  err = "CastF32ToF16 type mismatch"; return false;
                }
                return true;
              case UnaryKind::CastF16ToF32:
                if (st.scalar != ScalarType::Float16 || inst.type != ValueType::f32Ty(st.lanes)) {
                  err = "CastF16ToF32 type mismatch"; return false;
                }
                return true;
              case UnaryKind::FloatToInt:
                if (!st.isFloat() || inst.type != ValueType::i32Ty(st.lanes)) {
                  err = "FloatToInt type mismatch"; return false;
                }
                return true;
              case UnaryKind::Not:
                if (st.scalar != ScalarType::Bool || inst.type != st) {
                  err = "Not type mismatch"; return false;
                }
                return true;
              default:
                if (!st.isFloat() || inst.type != st) {
                  err = "UnaryOp float type mismatch"; return false;
                }
                return true;
            }
          },
          [&](const BinaryOp& p) {
            if (!checkOperand(p.lhs) || !checkOperand(p.rhs)) return false;
            const ValueType lt = mod.instructions[p.lhs.id].type;
            const ValueType rt = mod.instructions[p.rhs.id].type;
            if (lt != rt) {
              err = "BinaryOp operand types must match"; return false;
            }
            switch (p.op) {
              case BinaryKind::Eq:
              case BinaryKind::Ne:
              case BinaryKind::Gt:
              case BinaryKind::Ge:
              case BinaryKind::Lt:
              case BinaryKind::Le:
                if (inst.type != ValueType::boolTy(lt.lanes)) {
                  err = "comparison BinaryOp must yield matching bool lanes"; return false;
                }
                return true;
              case BinaryKind::And:
              case BinaryKind::Or:
                if (lt.scalar != ScalarType::Bool || inst.type != lt) {
                  err = "logical BinaryOp requires matching bool types"; return false;
                }
                return true;
              case BinaryKind::Dp2:
                if (!lt.isFloat() || lt.lanes < 2u || inst.type != ValueType{lt.scalar, 1u}) {
                  err = "Dp2 requires >=2 float lanes and scalar result"; return false;
                }
                return true;
              case BinaryKind::Dp3:
                if (!lt.isFloat() || lt.lanes < 3u || inst.type != ValueType{lt.scalar, 1u}) {
                  err = "Dp3 requires >=3 float lanes and scalar result"; return false;
                }
                return true;
              case BinaryKind::Dp4:
                if (!lt.isFloat() || lt.lanes != 4u || inst.type != ValueType{lt.scalar, 1u}) {
                  err = "Dp4 requires 4 float lanes and scalar result"; return false;
                }
                return true;
              case BinaryKind::Crs:
                if (!lt.isFloat() || lt.lanes < 3u || inst.type != ValueType{lt.scalar, 4u}) {
                  err = "Crs requires >=3 float lanes and 4-lane result"; return false;
                }
                return true;
              case BinaryKind::Add:
              case BinaryKind::Sub:
                if ((!lt.isFloat() && lt.scalar != ScalarType::Int32) || inst.type != lt) {
                  err = "Add/Sub BinaryOp requires matching float or Int32 types"; return false;
                }
                return true;
              default:
                if (!lt.isFloat() || inst.type != lt) {
                  err = "arithmetic BinaryOp requires matching float types"; return false;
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
                err = "Select operand/result type mismatch"; return false;
              }
              return true;
            }
            if (p.op == TernaryKind::Dp2Add) {
              if (!at.isFloat() || at != bt || at.lanes < 2u || !ct.isFloat() ||
                  inst.type != ValueType{at.scalar, 1u}) {
                err = "Dp2Add type mismatch"; return false;
              }
              return true;
            }
            if (!at.isFloat() || at != bt || bt != ct || inst.type != at) {
              err = "TernaryOp type mismatch"; return false;
            }
            return true;
          },
          [&](const Swizzle& p) {
            if (!checkOperand(p.src)) return false;
            const ValueType st = mod.instructions[p.src.id].type;
            if (p.outLanes < 1u || p.outLanes > 4u ||
                inst.type != ValueType{st.scalar, p.outLanes}) {
              err = "Swizzle output type mismatch"; return false;
            }
            for (u8 i = 0; i < p.outLanes; ++i) {
              if (p.lanes[i] >= st.lanes) {
                err = "Swizzle lane index out of range"; return false;
              }
            }
            return true;
          },
          [&](const ExtractLane& p) {
            if (!checkOperand(p.src)) return false;
            const ValueType st = mod.instructions[p.src.id].type;
            if (p.lane >= st.lanes || inst.type != ValueType{st.scalar, 1u}) {
              err = "ExtractLane out of range or type mismatch"; return false;
            }
            return true;
          },
          [&](const ConstructVec& p) {
            if (p.count < 1u || p.count > 4u || inst.type.lanes != p.count) {
              err = "ConstructVec lane count mismatch"; return false;
            }
            for (u8 i = 0; i < p.count; ++i) {
              if (!checkOperand(p.elems[i])) return false;
              if (mod.instructions[p.elems[i].id].type != ValueType{inst.type.scalar, 1u}) {
                err = "ConstructVec element scalar type mismatch"; return false;
              }
            }
            return true;
          },
          [&](const WriteMaskMerge& p) {
            if (!checkOperand(p.base) || !checkOperand(p.value)) return false;
            const ValueType bt = mod.instructions[p.base.id].type;
            const ValueType vt = mod.instructions[p.value.id].type;
            if (!bt.isFloat() || bt != vt || inst.type != bt || p.mask > 0xfu) {
              err = "WriteMaskMerge type or mask mismatch"; return false;
            }
            return true;
          },
          [&](const SampleTex& p) {
            if (!p.sampler.valid() || p.sampler.id >= mod.samplers.size()) {
              err = "SampleTex sampler id out of range"; return false;
            }
            if (!checkOperand(p.coord)) return false;
            const ValueType ct = mod.instructions[p.coord.id].type;
            if (!ct.isFloat() || ct.lanes < 2u || inst.type != ValueType::f32Ty(4u)) {
              err = "SampleTex coordinate or result type mismatch"; return false;
            }
            if (p.biasOrLod) {
              if (!checkOperand(*p.biasOrLod)) return false;
              if (!mod.instructions[p.biasOrLod->id].type.isFloat()) {
                err = "SampleTex bias/lod must be float"; return false;
              }
            }
            if (p.ddx && !checkOperand(*p.ddx)) return false;
            if (p.ddy && !checkOperand(*p.ddy)) return false;
            return true;
          },
          [&](const Discard& p) {
            if (!inst.type.isVoid()) { err = "Discard must be void"; return false; }
            if (p.condition) {
              if (!checkOperand(*p.condition)) return false;
              if (mod.instructions[p.condition->id].type != ValueType::boolTy(1u)) {
                err = "Discard condition must be bool scalar"; return false;
              }
            }
            return true;
          },
          [&](const StoreOutput& p) {
            if (!inst.type.isVoid() || !p.output.valid() || p.output.id >= mod.outputs.size()) {
              err = "StoreOutput void or id mismatch"; return false;
            }
            if (!checkOperand(p.value)) return false;
            if (mod.instructions[p.value.id].type != mod.outputs[p.output.id].type) {
              err = "StoreOutput value type mismatch"; return false;
            }
            return true;
          },
          [&](const Phi& p) {
            if (inst.type.isVoid()) { err = "Phi cannot be void"; return false; }
            if (p.incoming.size() != cfg.preds[b].size()) {
              err = "Phi incoming edge count does not match CFG predecessors"; return false;
            }
            std::set<u32> seenPreds;
            for (const auto& [predBb, inVal] : p.incoming) {
              if (!predBb.valid() || predBb.id >= numBlocks) {
                err = "Phi predecessor block id out of range"; return false;
              }
              if (std::find(cfg.preds[b].begin(), cfg.preds[b].end(), predBb.id) == cfg.preds[b].end()) {
                err = "Phi incoming block is not a CFG predecessor"; return false;
              }
              if (!seenPreds.insert(predBb.id).second) {
                err = "Phi contains duplicate predecessor"; return false;
              }
              if (!checkValue(inVal, predBb.id, static_cast<u32>(mod.blocks[predBb.id].instIndices.size()), true, err)) {
                return false;
              }
              if (mod.instructions[inVal.id].type != inst.type) {
                err = "Phi incoming ValueType mismatch"; return false;
              }
            }
            return true;
          },
      }, inst.payload);

      if (!ok) {
        return {false, err, b, idx};
      }
    }

    if (const auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
      std::string err;
      const u32 endPos = static_cast<u32>(bb.instIndices.size());
      if (!checkValue(cbr->cond, b, endPos, false, err)) {
        return {false, err, b, kInvalidId};
      }
      if (mod.instructions[cbr->cond.id].type != ValueType::boolTy(1u)) {
        return {false, "CondBranch condition must be scalar Bool", b, kInvalidId};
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
          return {false, "duplicate pixel input locationIndex", kInvalidId, kInvalidId};
        }
      }
    } else {
      for (const auto& outDecl : mod.outputs) {
        if (outDecl.semantic == OutputSemantic::Position) {
          continue;
        }
        if (!usedLocs.insert(outDecl.locationIndex).second) {
          return {false, "duplicate vertex output locationIndex", kInvalidId, kInvalidId};
        }
      }
    }
  }

  auto checkStructured = [&](auto& self, const std::vector<StructuredNode>& nodes) -> VerifyResult {
    for (const auto& node : nodes) {
      if (const auto* ifn = std::get_if<IfNode>(&node)) {
        if (!ifn->condBlock.valid() || ifn->condBlock.id >= numBlocks) {
          return {false, "IfNode condBlock out of range", kInvalidId, kInvalidId};
        }
        const auto* cbr = std::get_if<CondBranch>(&mod.blocks[ifn->condBlock.id].terminator);
        if (!cbr) {
          return {false, "IfNode condBlock terminator must be CondBranch", ifn->condBlock.id, kInvalidId};
        }
        if (!ifn->cond.valid() || ifn->cond.id >= numInsts || ifn->cond != cbr->cond) {
          return {false, "IfNode condition out of sync with CondBranch", ifn->condBlock.id, kInvalidId};
        }
        if (auto r = self(self, ifn->thenBody); !r.ok) return r;
        if (auto r = self(self, ifn->elseBody); !r.ok) return r;
      } else if (const auto* ln = std::get_if<LoopNode>(&node)) {
        if (auto r = self(self, ln->body); !r.ok) return r;
      }
    }
    return {true, {}, kInvalidId, kInvalidId};
  };
  if (auto r = checkStructured(checkStructured, mod.structuredBody); !r.ok) {
    return r;
  }
  return {true, {}, kInvalidId, kInvalidId};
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
    if (inst.opcode == kD3DSIO_DEF && inst.operands.size() >= 5u && !tokenHasRelativeAddressing(inst.operands[0])) {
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
      const auto reg = decodeRegisterRef(inst.operands[1], decoded.stage);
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
        const auto sem = classifyInputSemantic(
            decoded.stage, reg.kind, reg.index, usage, usageIdx,
            decoded.stage == D3DShaderStage::Vertex || decoded.major >= 3u);
        b.ensureInput(reg.index, reg.kind, sem, usage, usageIdx, centroid);
      } else if (decoded.stage == D3DShaderStage::Pixel &&
                 (reg.kind == D3DRegisterKind::TexCoordOut || reg.kind == D3DRegisterKind::MiscType)) {
        const u32 usage = (semTok & kD3DSP_DCL_USAGE_MASK) >> kD3DSP_DCL_USAGE_SHIFT;
        const u32 usageIdx = (semTok & kD3DSP_DCL_USAGEINDEX_MASK) >> kD3DSP_DCL_USAGEINDEX_SHIFT;
        const bool centroid = (decodeDestModifier(inst.operands[1]) & 0x4u) != 0u;
        const auto sem = classifyInputSemantic(decoded.stage, reg.kind, reg.index, usage, usageIdx,
                                               decoded.major >= 3u);
        b.ensureInput(reg.index, reg.kind, sem, usage, usageIdx, centroid);
      } else if (decoded.stage == D3DShaderStage::Vertex && reg.kind == D3DRegisterKind::TexCoordOut) {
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
           inst.opcode == kD3DSIO_CALLNZ) && i == 0u) {
        continue;
      }
      if ((inst.opcode == kD3DSIO_DEF || inst.opcode == kD3DSIO_DEFI ||
           inst.opcode == kD3DSIO_DEFB) && i > 0u) {
        continue;
      }
      const auto reg = decodeRegisterRef(inst.operands[i], decoded.stage);
      if (reg.kind == D3DRegisterKind::Temp) {
        maxTempScratch = std::max(maxTempScratch, reg.index + 1u);
      } else if (reg.kind == D3DRegisterKind::TexCoordOut) {
        maxTexOutScratch = std::max(maxTexOutScratch, reg.index + 1u);
      }
      if (i < inst.relAddrTokens.size() && inst.relAddrTokens[i] != 0u &&
          reg.kind != D3DRegisterKind::ConstFloat) {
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
  RegionResult top = lowerRange(b, decoded, cur, false);
  b.mod.structuredBody = std::move(top.nodes);
  if (!b.mod.hasUnsupportedLowering && !top.endedWithReturn && !b.activeTerminated) {
    emitReturnOutputs(b, decoded);
  }
  return std::move(b.mod);
}

// --- SSA Optimizer ----------------------------------------------------------

IrOptStats optimizeSsaIr(IrModule& mod, const IrOptOptions& opts) {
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
                  case UnaryKind::Neg: out[c] = -x; break;
                  case UnaryKind::Abs: out[c] = std::fabs(x); break;
                  case UnaryKind::Rcp:
                    if (x == 0.0f) ok = false; else out[c] = 1.0f / x;
                    break;
                  case UnaryKind::Rsq:
                    if (x == 0.0f) ok = false; else out[c] = 1.0f / std::sqrt(std::fabs(x));
                    break;
                  case UnaryKind::Exp2: out[c] = std::exp2(x); break;
                  case UnaryKind::Log2:
                    if (x == 0.0f) ok = false; else out[c] = std::log2(std::fabs(x));
                    break;
                  case UnaryKind::Frc: out[c] = x - std::floor(x); break;
                  case UnaryKind::Floor: out[c] = std::floor(x); break;
                  case UnaryKind::Round: out[c] = std::round(x); break;
                  case UnaryKind::Sin: out[c] = std::sin(x); break;
                  case UnaryKind::Cos: out[c] = std::cos(x); break;
                  case UnaryKind::Saturate: out[c] = std::clamp(x, 0.0f, 1.0f); break;
                  case UnaryKind::Sgn: out[c] = (x > 0.0f) ? 1.0f : ((x < 0.0f) ? -1.0f : 0.0f); break;
                  default: ok = false; break;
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
                  for (u8 c = 0; c < 4u; ++c) out[c] = (*lv)[c] + (*rv)[c];
                  break;
                case BinaryKind::Sub:
                  for (u8 c = 0; c < 4u; ++c) out[c] = (*lv)[c] - (*rv)[c];
                  break;
                case BinaryKind::Mul:
                  for (u8 c = 0; c < 4u; ++c) out[c] = (*lv)[c] * (*rv)[c];
                  break;
                case BinaryKind::Div:
                  for (u8 c = 0; c < 4u; ++c) {
                    if ((*rv)[c] == 0.0f) ok = false; else out[c] = (*lv)[c] / (*rv)[c];
                  }
                  break;
                case BinaryKind::Min:
                  for (u8 c = 0; c < 4u; ++c) out[c] = std::min((*lv)[c], (*rv)[c]);
                  break;
                case BinaryKind::Max:
                  for (u8 c = 0; c < 4u; ++c) out[c] = std::max((*lv)[c], (*rv)[c]);
                  break;
                case BinaryKind::Slt:
                  for (u8 c = 0; c < 4u; ++c) out[c] = ((*lv)[c] < (*rv)[c]) ? 1.0f : 0.0f;
                  break;
                case BinaryKind::Sge:
                  for (u8 c = 0; c < 4u; ++c) out[c] = ((*lv)[c] >= (*rv)[c]) ? 1.0f : 0.0f;
                  break;
                case BinaryKind::Dp2:
                  out[0] = (*lv)[0] * (*rv)[0] + (*lv)[1] * (*rv)[1];
                  break;
                case BinaryKind::Dp3:
                  out[0] = (*lv)[0] * (*rv)[0] + (*lv)[1] * (*rv)[1] + (*lv)[2] * (*rv)[2];
                  break;
                case BinaryKind::Dp4:
                  out[0] = (*lv)[0] * (*rv)[0] + (*lv)[1] * (*rv)[1] +
                           (*lv)[2] * (*rv)[2] + (*lv)[3] * (*rv)[3];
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
                      case BinaryKind::Eq: boolRes = a == d; break;
                      case BinaryKind::Ne: boolRes = a != d; break;
                      case BinaryKind::Gt: boolRes = a > d; break;
                      case BinaryKind::Ge: boolRes = a >= d; break;
                      case BinaryKind::Lt: boolRes = a < d; break;
                      case BinaryKind::Le: boolRes = a <= d; break;
                      default: break;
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
                    for (u8 c = 0; c < 4u; ++c) out[c] = (*av)[c] * (*bv)[c] + (*cv)[c];
                    break;
                  case TernaryKind::Lrp:
                    for (u8 c = 0; c < 4u; ++c) out[c] = (*cv)[c] + ((*bv)[c] - (*cv)[c]) * (*av)[c];
                    break;
                  case TernaryKind::Cmp:
                    for (u8 c = 0; c < 4u; ++c) out[c] = ((*av)[c] >= 0.0f) ? (*bv)[c] : (*cv)[c];
                    break;
                  case TernaryKind::Cnd:
                    for (u8 c = 0; c < 4u; ++c) out[c] = ((*av)[c] > 0.5f) ? (*bv)[c] : (*cv)[c];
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
          [](ConstBool&) {},
          [](LoadInput&) {},
          [&](LoadConstFloat& x) { if (x.relAddr) *x.relAddr = resolve(*x.relAddr); },
          [](LoadConstInt&) {},
          [](LoadConstBool&) {},
          [&](LoadScratch& x) { x.index = resolve(x.index); },
          [&](StoreScratch& x) { x.index = resolve(x.index); x.value = resolve(x.value); },
          [&](UnaryOp& x) { x.src = resolve(x.src); },
          [&](BinaryOp& x) { x.lhs = resolve(x.lhs); x.rhs = resolve(x.rhs); },
          [&](TernaryOp& x) { x.a = resolve(x.a); x.b = resolve(x.b); x.c = resolve(x.c); },
          [&](Swizzle& x) { x.src = resolve(x.src); },
          [&](ExtractLane& x) { x.src = resolve(x.src); },
          [&](ConstructVec& x) {
            for (u8 i = 0; i < x.count && i < 4u; ++i) x.elems[i] = resolve(x.elems[i]);
          },
          [&](WriteMaskMerge& x) { x.base = resolve(x.base); x.value = resolve(x.value); },
          [&](SampleTex& x) {
            x.coord = resolve(x.coord);
            if (x.biasOrLod) *x.biasOrLod = resolve(*x.biasOrLod);
            if (x.ddx) *x.ddx = resolve(*x.ddx);
            if (x.ddy) *x.ddy = resolve(*x.ddy);
          },
          [&](Discard& x) { if (x.condition) *x.condition = resolve(*x.condition); },
          [&](StoreOutput& x) { x.value = resolve(x.value); },
          [&](Phi& x) {
            for (auto& [_, v] : x.incoming) v = resolve(v);
          },
      }, inst.payload);
    };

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
          if (const auto* swz = std::get_if<Swizzle>(&inst.payload)) {
            if (swz->outLanes == mod.instructions[swz->src.id].type.lanes &&
                swz->lanes[0] == 0u && swz->lanes[1] == 1u &&
                swz->lanes[2] == 2u && swz->lanes[3] == 3u) {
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
          } else if (const auto* ex = std::get_if<ExtractLane>(&inst.payload)) {
            if (const auto* cv = std::get_if<ConstructVec>(&mod.instructions[ex->src.id].payload)) {
              if (ex->lane < cv->count) {
                replacement[instIdx] = cv->elems[ex->lane];
                ++stats.simplifiedAlgebra;
                continue;
              }
            }
          } else if (const auto* tern = std::get_if<TernaryOp>(&inst.payload)) {
            if (tern->op == TernaryKind::Select) {
              if (auto cb = asConstBool(mod, tern->a)) {
                replacement[instIdx] = *cb ? tern->b : tern->c;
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
          if (const auto* cbr = std::get_if<CondBranch>(&mod.blocks[ifn->condBlock.id].terminator)) {
            ifn->cond = cbr->cond;
          }
        }
        self(self, ifn->thenBody);
        self(self, ifn->elseBody);
      } else if (auto* ln = std::get_if<LoopNode>(&node)) {
        self(self, ln->body);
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
          foldedIfDecision[b] = *cb;
          const BlockId liveTarget = *cb ? cbr->thenBlock : cbr->elseBlock;
          const BlockId deadTarget = *cb ? cbr->elseBlock : cbr->thenBlock;
          mod.blocks[b].terminator = Branch{liveTarget};
          ++stats.deadBranchesFolded;
          foldedAny = true;
          (void)deadTarget;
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
              if (auto dit = foldedIfDecision.find(ifn->condBlock.id); dit != foldedIfDecision.end()) {
                auto& chosen = dit->second ? ifn->thenBody : ifn->elseBody;
                for (auto& ch : chosen) {
                  outNodes.push_back(std::move(ch));
                }
                continue;
              }
            }
          } else if (auto* ln = std::get_if<LoopNode>(&node)) {
            self(self, ln->body);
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
            [](ConstBool&) {},
            [](LoadInput&) {},
            [&](LoadConstFloat& x) { if (x.relAddr) resolvePhi(*x.relAddr); },
            [](LoadConstInt&) {},
            [](LoadConstBool&) {},
            [&](LoadScratch& x) { resolvePhi(x.index); },
            [&](StoreScratch& x) { resolvePhi(x.index); resolvePhi(x.value); },
            [&](UnaryOp& x) { resolvePhi(x.src); },
            [&](BinaryOp& x) { resolvePhi(x.lhs); resolvePhi(x.rhs); },
            [&](TernaryOp& x) { resolvePhi(x.a); resolvePhi(x.b); resolvePhi(x.c); },
            [&](Swizzle& x) { resolvePhi(x.src); },
            [&](ExtractLane& x) { resolvePhi(x.src); },
            [&](ConstructVec& x) { for (u8 i = 0; i < x.count && i < 4u; ++i) resolvePhi(x.elems[i]); },
            [&](WriteMaskMerge& x) { resolvePhi(x.base); resolvePhi(x.value); },
            [&](SampleTex& x) {
              resolvePhi(x.coord);
              if (x.biasOrLod) resolvePhi(*x.biasOrLod);
              if (x.ddx) resolvePhi(*x.ddx);
              if (x.ddy) resolvePhi(*x.ddy);
            },
            [&](Discard& x) { if (x.condition) resolvePhi(*x.condition); },
            [&](StoreOutput& x) { resolvePhi(x.value); },
            [&](Phi& x) { for (auto& [_, val] : x.incoming) resolvePhi(val); },
        }, inst.payload);
      }
      for (auto& bb : mod.blocks) {
        if (auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
          resolvePhi(cbr->cond);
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
        if (inst.type.isVoid() ||
            std::holds_alternative<LoadScratch>(inst.payload) ||
            std::holds_alternative<SampleTex>(inst.payload)) {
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

// --- Monotone {Float, Half} Precision Inference (spec.md §4) ----------------

ShaderPrecisionPlan inferPrecision(const IrModule& mod, bool enablePartialPrecision) {
  ShaderPrecisionPlan plan{};
  plan.valuePrecision.assign(mod.instructions.size(), Precision::Float);
  plan.outputPrecision.assign(mod.outputs.size(), Precision::Float);
  if (!enablePartialPrecision || mod.instructions.empty()) {
    plan.converged = true;
    return plan;
  }

  // Initialize values that have Partial precision hint (`_pp`) as Half candidates;
  // constants and structural swizzles/extracts/constructs start optimistic (Half)
  // and converge monotonically toward Float.
  for (u32 i = 0; i < mod.instructions.size(); ++i) {
    const auto& inst = mod.instructions[i];
    if (!inst.type.isFloat()) {
      continue;
    }
    if (inst.precision == PrecisionHint::Partial ||
        std::holds_alternative<ConstFloat>(inst.payload) ||
        std::holds_alternative<ConstFloat4>(inst.payload)) {
      plan.valuePrecision[i] = Precision::Half;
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
        if (decl.semantic == OutputSemantic::Position ||
            decl.semantic == OutputSemantic::Depth ||
            decl.semantic == OutputSemantic::PointSize) {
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
        if (u->op == UnaryKind::Rcp || u->op == UnaryKind::Rsq ||
            u->op == UnaryKind::Exp2 || u->op == UnaryKind::Log2 ||
            u->op == UnaryKind::Sin || u->op == UnaryKind::Cos ||
            u->op == UnaryKind::Ddx || u->op == UnaryKind::Ddy) {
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

      if (inst.type.isFloat() && plan.valuePrecision[i] == Precision::Half) {
        if (std::holds_alternative<LoadInput>(inst.payload) ||
            std::holds_alternative<LoadConstFloat>(inst.payload) ||
            std::holds_alternative<LoadScratch>(inst.payload)) {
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
    const Precision consumerPrec = inst.type.isFloat()
                                       ? plan.valuePrecision[i]
                                       : Precision::Float;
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
  if (!vr.ok) {
    return "// invalid SSA IR: " + vr.error + "\n";
  }

  const bool isVs = (mod.stage == D3DShaderStage::Vertex);
  const std::string entry = !opts.entryName.empty()
                                ? opts.entryName
                                : (isVs ? "vertexMain" : "fragmentMain");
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
    return std::string(scalarTypeMslName(dstScalar, mod.instructions[v.id].type.lanes)) + "(" + name + ")";
  };

  bool usesConsts = false;
  u32 maxConstIdx = 0u;
  for (const auto& inst : mod.instructions) {
    if (const auto* lcf = std::get_if<LoadConstFloat>(&inst.payload)) {
      usesConsts = true;
      maxConstIdx = std::max(maxConstIdx, lcf->index);
    }
  }
  if (mod.hasRelativeConstReads) {
    maxConstIdx = std::max(maxConstIdx, 255u);
  }

  std::ostringstream out;
  out << "#include <metal_stdlib>\n";
  out << "using namespace metal;\n\n";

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
        out << "  " << scalarTypeMslName(o.type.scalar, o.type.lanes)
            << " out" << o.id.id << " [[user(locn" << o.locationIndex << ")]];\n";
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
  for (const auto& s : mod.samplers) {
    const char* texTy = "texture2d<float>";
    if (s.textureType == core::TextureType::Cube) texTy = "texturecube<float>";
    else if (s.textureType == core::TextureType::Volume) texTy = "texture3d<float>";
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
      out << "  " << effTypeName(inst.result.id)
          << " v" << inst.result.id << " = {};\n";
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
  std::map<u32, std::vector<std::pair<ValueId, ValueId>>> edgePhiCopies;
  for (u32 b = 0; b < mod.blocks.size(); ++b) {
    for (u32 instIdx : mod.blocks[b].instIndices) {
      if (const auto* phi = std::get_if<Phi>(&mod.instructions[instIdx].payload)) {
        for (const auto& [predBb, inVal] : phi->incoming) {
          edgePhiCopies[predBb.id].push_back({mod.instructions[instIdx].result, inVal});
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
    const std::string decl = inst.type.isVoid()
                                 ? std::string{}
                                 : dstTypeStr + " " + vname(inst.result) + " = ";
    std::visit(Overloaded{
        [&](const ConstFloat& x) {
          if (dstScalar == ScalarType::Float16) {
            out << indent << decl << "half(" << formatFloatLiteral(x.value) << ");\n";
          } else {
            out << indent << decl << formatFloatLiteral(x.value) << ";\n";
          }
        },
        [&](const ConstFloat4& x) {
          out << indent << decl << dstTypeStr << "(" << formatFloatLiteral(x.value[0]) << ", "
              << formatFloatLiteral(x.value[1]) << ", " << formatFloatLiteral(x.value[2]) << ", "
              << formatFloatLiteral(x.value[3]) << ");\n";
        },
        [&](const ConstInt& x) {
          out << indent << decl << x.value << ";\n";
        },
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
          std::string expr = x.relAddr.has_value()
                                 ? ("cConsts[clamp(" + std::to_string(static_cast<i32>(x.index)) +
                                    " + " + vname(*x.relAddr) + ", 0, " +
                                    std::to_string(static_cast<i32>(maxConstIdx)) + ")]")
                                 : ("cConsts[" + std::to_string(x.index) + "]");
          if (dstScalar == ScalarType::Float16) {
            expr = dstTypeStr + "(" + expr + ")";
          }
          out << indent << decl << expr << ";\n";
        },
        [&](const LoadConstInt&) {
          out << indent << decl << "int4(0);\n";
        },
        [&](const LoadConstBool&) {
          out << indent << decl << "false;\n";
        },
        [&](const LoadScratch& x) {
          const u32 cap = mod.scratches[x.scratch.id].count;
          out << indent << decl << "scratch" << x.scratch.id << "[clamp(" << vname(x.index)
              << ", 0, " << static_cast<i32>(cap ? cap - 1u : 0u) << ")];\n";
        },
        [&](const StoreScratch& x) {
          const u32 cap = mod.scratches[x.scratch.id].count;
          std::string idxExpr = "clamp(" + vname(x.index) + ", 0, " +
                                std::to_string(cap ? cap - 1u : 0u) + ")";
          if (x.writeMask == 0xfu) {
            out << indent << "scratch" << x.scratch.id << "[" << idxExpr << "] = " << vname(x.value) << ";\n";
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
            case UnaryKind::Neg: expr = "-(" + s + ")"; break;
            case UnaryKind::Abs: expr = "abs(" + s + ")"; break;
            case UnaryKind::Rcp: expr = std::string(dstScalar == ScalarType::Float16 ? "1.0h" : "1.0f") + " / (" + s + ")"; break;
            case UnaryKind::Rsq: expr = "rsqrt(" + s + ")"; break;
            case UnaryKind::Exp2: expr = "exp2(" + s + ")"; break;
            case UnaryKind::Log2: expr = "log2(" + s + ")"; break;
            case UnaryKind::Frc: expr = "fract(" + s + ")"; break;
            case UnaryKind::Sin: expr = "sin(" + s + ")"; break;
            case UnaryKind::Cos: expr = "cos(" + s + ")"; break;
            case UnaryKind::Floor: expr = "floor(" + s + ")"; break;
            case UnaryKind::Round: expr = "round(" + s + ")"; break;
            case UnaryKind::Saturate: expr = "saturate(" + s + ")"; break;
            case UnaryKind::Sgn: expr = "sign(" + s + ")"; break;
            case UnaryKind::Ddx: expr = "dfdx(" + s + ")"; break;
            case UnaryKind::Ddy: expr = "dfdy(" + s + ")"; break;
            case UnaryKind::CastF32ToF16: expr = std::string(scalarTypeMslName(ScalarType::Float16, inst.type.lanes)) + "(" + vname(x.src) + ")"; break;
            case UnaryKind::CastF16ToF32: expr = std::string(scalarTypeMslName(ScalarType::Float32, inst.type.lanes)) + "(" + vname(x.src) + ")"; break;
            case UnaryKind::FloatToInt: expr = std::string(scalarTypeMslName(ScalarType::Int32, inst.type.lanes)) + "(round(float4(" + vname(x.src) + ")))"; break;
            case UnaryKind::Not: expr = "!(" + vname(x.src) + ")"; break;
          }
          if (x.op == UnaryKind::FloatToInt) {
            expr = std::string(scalarTypeMslName(ScalarType::Int32, inst.type.lanes)) +
                   "(round(" + castExpr(x.src, ScalarType::Float32) + "))";
          }
          out << indent << decl << expr << ";\n";
        },
        [&](const BinaryOp& x) {
          const ScalarType opScalar = mod.instructions[x.lhs.id].type.isFloat()
                                          ? ((dstScalar == ScalarType::Float16 &&
                                              mod.instructions[x.lhs.id].type.scalar == ScalarType::Float32 &&
                                              effScalarForInst(x.lhs.id) == ScalarType::Float16 &&
                                              effScalarForInst(x.rhs.id) == ScalarType::Float16)
                                                 ? ScalarType::Float16
                                                 : (dstScalar == ScalarType::Float16 ? ScalarType::Float16 : ScalarType::Float32))
                                          : mod.instructions[x.lhs.id].type.scalar;
          const std::string a = castExpr(x.lhs, opScalar), b = castExpr(x.rhs, opScalar);
          const std::string zero4 = opScalar == ScalarType::Float16 ? "half4(0.0h)" : "float4(0.0f)";
          const std::string one4 = opScalar == ScalarType::Float16 ? "half4(1.0h)" : "float4(1.0f)";
          std::string expr;
          switch (x.op) {
            case BinaryKind::Add: expr = a + " + " + b; break;
            case BinaryKind::Sub: expr = a + " - " + b; break;
            case BinaryKind::Mul: expr = a + " * " + b; break;
            case BinaryKind::Div: expr = a + " / " + b; break;
            case BinaryKind::Min: expr = "min(" + a + ", " + b + ")"; break;
            case BinaryKind::Max: expr = "max(" + a + ", " + b + ")"; break;
            case BinaryKind::Pow: expr = "pow(" + a + ", " + b + ")"; break;
            case BinaryKind::Slt: expr = "select(" + zero4 + ", " + one4 + ", " + a + " < " + b + ")"; break;
            case BinaryKind::Sge: expr = "select(" + zero4 + ", " + one4 + ", " + a + " >= " + b + ")"; break;
            case BinaryKind::Eq: expr = "(" + a + " == " + b + ")"; break;
            case BinaryKind::Ne: expr = "(" + a + " != " + b + ")"; break;
            case BinaryKind::Gt: expr = "(" + a + " > " + b + ")"; break;
            case BinaryKind::Ge: expr = "(" + a + " >= " + b + ")"; break;
            case BinaryKind::Lt: expr = "(" + a + " < " + b + ")"; break;
            case BinaryKind::Le: expr = "(" + a + " <= " + b + ")"; break;
            case BinaryKind::Dp2: expr = "dot((" + a + ").xy, (" + b + ").xy)"; break;
            case BinaryKind::Dp3: expr = "dot((" + a + ").xyz, (" + b + ").xyz)"; break;
            case BinaryKind::Dp4: expr = "dot(" + a + ", " + b + ")"; break;
            case BinaryKind::Crs: expr = std::string(opScalar == ScalarType::Float16 ? "half4" : "float4") + "(cross((" + a + ").xyz, (" + b + ").xyz), 0.0f)"; break;
            case BinaryKind::And: expr = "(" + a + " && " + b + ")"; break;
            case BinaryKind::Or: expr = "(" + a + " || " + b + ")"; break;
          }
          if (inst.type.isFloat() && opScalar != dstScalar) {
            expr = dstTypeStr + "(" + expr + ")";
          }
          out << indent << decl << expr << ";\n";
        },
        [&](const TernaryOp& x) {
          const ScalarType opScalar = mod.instructions[x.b.id].type.isFloat() ? dstScalar : mod.instructions[x.b.id].type.scalar;
          const std::string a = (x.op == TernaryKind::Select) ? vname(x.a) : castExpr(x.a, opScalar);
          const std::string b = castExpr(x.b, opScalar), c = castExpr(x.c, opScalar);
          const std::string zero4 = opScalar == ScalarType::Float16 ? "half4(0.0h)" : "float4(0.0f)";
          const std::string half4 = opScalar == ScalarType::Float16 ? "half4(0.5h)" : "float4(0.5f)";
          std::string expr;
          switch (x.op) {
            case TernaryKind::Mad: expr = "fma(" + a + ", " + b + ", " + c + ")"; break;
            case TernaryKind::Lrp: expr = "mix(" + c + ", " + b + ", " + a + ")"; break;
            case TernaryKind::Cmp: expr = "select(" + c + ", " + b + ", " + a + " >= " + zero4 + ")"; break;
            case TernaryKind::Cnd: expr = "select(" + c + ", " + b + ", " + a + " > " + half4 + ")"; break;
            case TernaryKind::Dp2Add: expr = "dot((" + a + ").xy, (" + b + ").xy) + (" + c + ").x"; break;
            case TernaryKind::Select: expr = "select(" + c + ", " + b + ", " + a + ")"; break;
          }
          out << indent << decl << expr << ";\n";
        },
        [&](const Swizzle& x) {
          std::string swz;
          for (u8 i = 0; i < x.outLanes; ++i) swz += laneChar(x.lanes[i]);
          out << indent << decl << "(" << castExpr(x.src, dstScalar) << ")." << swz << ";\n";
        },
        [&](const ExtractLane& x) {
          out << indent << decl << "(" << castExpr(x.src, dstScalar) << ")." << laneChar(x.lane) << ";\n";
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
              sampleCall += ", gradient2d((" + castExpr(*x.ddx, ScalarType::Float32) + ").xy, (" +
                            castExpr(*x.ddy, ScalarType::Float32) + ").xy)";
            } else if (sDecl.textureType == core::TextureType::Volume) {
              sampleCall += ", gradient3d((" + castExpr(*x.ddx, ScalarType::Float32) + ").xyz, (" +
                            castExpr(*x.ddy, ScalarType::Float32) + ").xyz)";
            } else {
              sampleCall += ", gradientcube((" + castExpr(*x.ddx, ScalarType::Float32) + ").xyz, (" +
                            castExpr(*x.ddy, ScalarType::Float32) + ").xyz)";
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
        [&](const Phi&) {},
    }, inst.payload);
  };

  auto emitBlockBody = [&](u32 blockId, const std::string& indent) {
    for (u32 idx : mod.blocks[blockId].instIndices) {
      emitInst(idx, indent);
    }
    if (auto it = edgePhiCopies.find(blockId); it != edgePhiCopies.end()) {
      const auto& copies = it->second;
      if (copies.size() == 1u) {
        out << indent << vname(copies[0].first) << " = "
            << castExpr(copies[0].second, effScalarForInst(copies[0].first.id)) << ";\n";
      } else if (copies.size() > 1u) {
        for (size_t i = 0; i < copies.size(); ++i) {
          const ScalarType dstS = effScalarForInst(copies[i].first.id);
          out << indent << effTypeName(copies[i].first.id)
              << " dxmt9_phi_tmp_" << blockId << "_" << i << " = "
              << castExpr(copies[i].second, dstS) << ";\n";
        }
        for (size_t i = 0; i < copies.size(); ++i) {
          out << indent << vname(copies[i].first) << " = dxmt9_phi_tmp_" << blockId << "_" << i << ";\n";
        }
      }
    }
  };

  auto emitStructured = [&](auto& self, const std::vector<StructuredNode>& nodes,
                            const std::string& indent) -> void {
    for (const auto& node : nodes) {
      std::visit(Overloaded{
          [&](const BlockNode& bn) {
            emitBlockBody(bn.block.id, indent);
          },
          [&](const IfNode& ifn) {
            out << indent << "if (" << vname(ifn.cond) << ") {\n";
            self(self, ifn.thenBody, indent + "  ");
            if (!ifn.elseBody.empty()) {
              out << indent << "} else {\n";
              self(self, ifn.elseBody, indent + "  ");
            }
            out << indent << "}\n";
          },
          [&](const LoopNode& ln) {
            out << indent << "for (;;) {\n";
            self(self, ln.body, indent + "  ");
            out << indent << "}\n";
          },
      }, node);
    }
  };

  emitStructured(emitStructured, mod.structuredBody, "  ");
  out << "  return out;\n";
  out << "}\n";
  return out.str();
}

std::string dumpIrText(const IrModule& mod) {
  std::ostringstream out;
  out << "ir_module " << (mod.stage == D3DShaderStage::Vertex ? "vs" : "ps")
      << "_" << mod.major << "_" << mod.minor << " hash=0x" << std::hex << mod.hash << std::dec << "\n";
  for (const auto& bb : mod.blocks) {
    out << "bb" << bb.id.id << " (" << bb.label << "):\n";
    for (u32 idx : bb.instIndices) {
      const auto& inst = mod.instructions[idx];
      out << "  ";
      if (!inst.type.isVoid()) {
        out << "%" << inst.result.id << ": " << scalarTypeMslName(inst.type.scalar, inst.type.lanes) << " = ";
      }
      out << makeCseKey(inst) << "\n";
    }
    std::visit(Overloaded{
        [&](const Return&) { out << "  ret\n"; },
        [&](const Branch& br) { out << "  br bb" << br.target.id << "\n"; },
        [&](const CondBranch& cbr) {
          out << "  condbr %" << cbr.cond.id << ", bb" << cbr.thenBlock.id
              << ", bb" << cbr.elseBlock.id << "\n";
        },
    }, bb.terminator);
  }
  return out.str();
}

}  // namespace dxmt9::ir
