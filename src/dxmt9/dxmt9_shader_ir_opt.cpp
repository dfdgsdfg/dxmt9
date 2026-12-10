#include "dxmt9_shader_ir_opt.hpp"

#include "dxmt9_shader_decoder.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace dxmt9::translator::detail_ {
namespace {

using namespace ::dxmt9::d3d9bc;

struct RegKey {
  D3DRegisterKind kind = D3DRegisterKind::Unknown;
  u32 index = 0;
  auto operator<=>(const RegKey&) const = default;
};

using KnownVec = std::array<std::optional<float>, 4>;

bool hasAnyRelAddr(const D3DDecodedInstruction& inst) {
  for (u32 token : inst.relAddrTokens) {
    if (token != 0u) {
      return true;
    }
  }
  return false;
}

bool operandHasRelAddr(const D3DDecodedInstruction& inst, size_t idx) {
  if (idx < inst.relAddrTokens.size() && inst.relAddrTokens[idx] != 0u) {
    return true;
  }
  if (idx < inst.operands.size() && tokenHasRelativeAddressing(inst.operands[idx])) {
    return true;
  }
  return false;
}

bool isMutableVectorDestKind(D3DRegisterKind kind) {
  switch (kind) {
    case D3DRegisterKind::Temp:
    case D3DRegisterKind::RastOut:
    case D3DRegisterKind::AttrOut:
    case D3DRegisterKind::TexCoordOut:
    case D3DRegisterKind::ColorOut:
    case D3DRegisterKind::DepthOut:
      return true;
    default:
      return false;
  }
}

bool isShaderOutputKind(D3DRegisterKind kind) {
  switch (kind) {
    case D3DRegisterKind::RastOut:
    case D3DRegisterKind::AttrOut:
    case D3DRegisterKind::TexCoordOut:
    case D3DRegisterKind::ColorOut:
    case D3DRegisterKind::DepthOut:
      return true;
    default:
      return false;
  }
}

u32 effectiveDstMask(const D3DRegisterRef& dst, u32 dstToken) {
  if (dst.kind == D3DRegisterKind::DepthOut ||
      (dst.kind == D3DRegisterKind::RastOut && dst.index > 0u)) {
    return 0x1u;
  }
  return decodeWriteMask(dstToken);
}

std::optional<float> applySrcModScalar(float v, u32 mod) {
  switch (mod) {
    case 0: return v;
    case 1: return -v;
    case 2: return v - 0.5f;
    case 3: return -(v - 0.5f);
    case 4: return v * 2.0f - 1.0f;
    case 5: return -(v * 2.0f - 1.0f);
    case 6: return 1.0f - v;
    case 7: return v * 2.0f;
    case 8: return -(v * 2.0f);
    case 11: return std::fabs(v);
    case 12: return -std::fabs(v);
    case 13: return (v != 0.0f) ? 0.0f : 1.0f;
    default: return std::nullopt;  // _dz(9), _dw(10), etc.
  }
}

bool isControlFlowOpcode(u32 opcode) {
  switch (opcode) {
    case kD3DSIO_IF:
    case kD3DSIO_IFC:
    case kD3DSIO_ELSE:
    case kD3DSIO_ENDIF:
    case kD3DSIO_LOOP:
    case kD3DSIO_ENDLOOP:
    case kD3DSIO_REP:
    case kD3DSIO_ENDREP:
    case kD3DSIO_BREAK:
    case kD3DSIO_BREAKC:
    case kD3DSIO_BREAKP:
    case kD3DSIO_LABEL:
    case kD3DSIO_CALL:
    case kD3DSIO_CALLNZ:
    case kD3DSIO_RET:
    case kDXMT9_INTERNAL_CALL_BEGIN:
    case kDXMT9_INTERNAL_CALL_END:
    case kDXMT9_INTERNAL_CALL_RET:
      return true;
    default:
      return false;
  }
}

bool isFoldableAluOpcode(u32 opcode) {
  switch (opcode) {
    case kD3DSIO_MOV:
    case kD3DSIO_ADD:
    case kD3DSIO_SUB:
    case kD3DSIO_MUL:
    case kD3DSIO_MAD:
    case kD3DSIO_MIN:
    case kD3DSIO_MAX:
    case kD3DSIO_SLT:
    case kD3DSIO_SGE:
    case kD3DSIO_EXP:
    case kD3DSIO_EXPP:
    case kD3DSIO_LOG:
    case kD3DSIO_LOGP:
    case kD3DSIO_RCP:
    case kD3DSIO_RSQ:
    case kD3DSIO_FRC:
    case kD3DSIO_LRP:
    case kD3DSIO_DP3:
    case kD3DSIO_DP4:
    case kD3DSIO_CND:
    case kD3DSIO_CMP:
    case kD3DSIO_DP2ADD:
    case kD3DSIO_ABS:
    case kD3DSIO_SGN:
      return true;
    default:
      return false;
  }
}

bool isPureSideEffectFreeAlu(u32 opcode) {
  if (isFoldableAluOpcode(opcode)) {
    return true;
  }
  switch (opcode) {
    case kD3DSIO_POW:
    case kD3DSIO_CRS:
    case kD3DSIO_NRM:
    case kD3DSIO_DST:
    case kD3DSIO_LIT:
    case kD3DSIO_M4x4:
    case kD3DSIO_M4x3:
    case kD3DSIO_M3x4:
    case kD3DSIO_M3x3:
    case kD3DSIO_M3x2:
      return true;
    default:
      return false;
  }
}

bool isComponentwiseAlu(u32 opcode) {
  switch (opcode) {
    case kD3DSIO_MOV:
    case kD3DSIO_ADD:
    case kD3DSIO_SUB:
    case kD3DSIO_MUL:
    case kD3DSIO_MAD:
    case kD3DSIO_MIN:
    case kD3DSIO_MAX:
    case kD3DSIO_SLT:
    case kD3DSIO_SGE:
    case kD3DSIO_EXP:
    case kD3DSIO_EXPP:
    case kD3DSIO_LOG:
    case kD3DSIO_LOGP:
    case kD3DSIO_RCP:
    case kD3DSIO_RSQ:
    case kD3DSIO_FRC:
    case kD3DSIO_LRP:
    case kD3DSIO_CND:
    case kD3DSIO_CMP:
    case kD3DSIO_ABS:
    case kD3DSIO_SGN:
    case kD3DSIO_POW:
      return true;
    default:
      return false;
  }
}

// Required source component mask for operand `opIdx` of `opcode` given that
// active written destination lanes are `activeMask`.
u8 neededSourceLanesBeforeSwizzle(u32 opcode, size_t opIdx, u32 activeMask) {
  if (activeMask == 0u) {
    return 0u;
  }
  switch (opcode) {
    case kD3DSIO_DP3:
    case kD3DSIO_NRM:
    case kD3DSIO_CRS:
      return 0x7u;
    case kD3DSIO_DP4:
      return 0xfu;
    case kD3DSIO_DP2ADD:
      return (opIdx <= 2u) ? 0x3u : 0x1u;
    case kD3DSIO_M4x4:
    case kD3DSIO_M4x3:
    case kD3DSIO_M3x4:
    case kD3DSIO_M3x3:
    case kD3DSIO_M3x2:
      return 0xfu;
    case kD3DSIO_LIT:
      return 0xbu;  // x, y, w
    case kD3DSIO_DST:
      return 0xfu;
    case kD3DSIO_SINCOS:
      return (opIdx == 1u) ? 0x1u : 0xfu;
    default:
      if (isComponentwiseAlu(opcode)) {
        return static_cast<u8>(activeMask & 0xfu);
      }
      return 0xfu;
  }
}

std::optional<std::array<float, 4>> tryReadKnownSource(
    const D3DDecodedInstruction& inst,
    size_t opIdx,
    u32 neededLanes,
    const D3DShaderStage stage,
    bool clampSm1Const,
    const std::map<RegKey, KnownVec>& mutableKnown,
    const std::map<u32, std::array<float, 4>>& defConstants) {
  if (opIdx >= inst.operands.size() || operandHasRelAddr(inst, opIdx)) {
    return std::nullopt;
  }
  const u32 token = inst.operands[opIdx];
  const u32 mod = decodeSourceModifier(token);
  if (mod == 9u || mod == 10u) {
    return std::nullopt;
  }
  const auto reg = decodeRegisterRef(token, stage);
  const auto swizzle = decodeSwizzle(token);

  std::array<float, 4> result{0.0f, 0.0f, 0.0f, 0.0f};
  for (u32 c = 0; c < 4u; ++c) {
    if ((neededLanes & (1u << c)) == 0u) {
      continue;
    }
    const u8 srcComp = swizzle[c] & 0x3u;
    std::optional<float> raw;
    if (reg.kind == D3DRegisterKind::ConstFloat) {
      auto defIt = defConstants.find(reg.index);
      if (defIt != defConstants.end()) {
        float val = defIt->second[srcComp];
        if (clampSm1Const) {
          val = std::clamp(val, -1.0f, 1.0f);
        }
        raw = val;
      } else {
        auto mutIt = mutableKnown.find({reg.kind, reg.index});
        if (mutIt != mutableKnown.end()) {
          raw = mutIt->second[srcComp];
          if (raw.has_value() && clampSm1Const) {
            raw = std::clamp(*raw, -1.0f, 1.0f);
          }
        }
      }
    } else {
      auto it = mutableKnown.find({reg.kind, reg.index});
      if (it != mutableKnown.end()) {
        raw = it->second[srcComp];
      }
    }
    if (!raw.has_value() || !std::isfinite(*raw)) {
      return std::nullopt;
    }
    const auto modded = applySrcModScalar(*raw, mod);
    if (!modded.has_value() || !std::isfinite(*modded)) {
      return std::nullopt;
    }
    result[c] = *modded;
  }
  return result;
}

std::optional<std::array<float, 4>> tryFoldAluInstruction(
    const D3DDecodedInstruction& inst,
    const D3DShaderStage stage,
    u32 major,
    u32 minor,
    u32 dstMask,
    const std::map<RegKey, KnownVec>& mutableKnown,
    const std::map<u32, std::array<float, 4>>& defConstants) {
  if (inst.predicated || dstMask == 0u || !isFoldableAluOpcode(inst.opcode)) {
    return std::nullopt;
  }
  if (inst.opcode == kD3DSIO_CND && inst.coissue &&
      stage == D3DShaderStage::Pixel && major == 1u && minor < 4u) {
    return std::nullopt;
  }
  const bool clampSm1Const = (stage == D3DShaderStage::Pixel && major == 1u);

  const u32 laneMask1 = neededSourceLanesBeforeSwizzle(inst.opcode, 1u, dstMask);
  const auto s1Opt = tryReadKnownSource(inst, 1u, laneMask1, stage, clampSm1Const,
                                        mutableKnown, defConstants);
  if (!s1Opt.has_value()) {
    return std::nullopt;
  }
  const auto& s1 = *s1Opt;

  std::array<float, 4> s2{};
  if (inst.operands.size() >= 3u) {
    const u32 laneMask2 = neededSourceLanesBeforeSwizzle(inst.opcode, 2u, dstMask);
    const auto s2Opt = tryReadKnownSource(inst, 2u, laneMask2, stage, clampSm1Const,
                                          mutableKnown, defConstants);
    if (!s2Opt.has_value()) {
      return std::nullopt;
    }
    s2 = *s2Opt;
  } else if (inst.opcode == kD3DSIO_ADD || inst.opcode == kD3DSIO_SUB ||
             inst.opcode == kD3DSIO_MUL || inst.opcode == kD3DSIO_MIN ||
             inst.opcode == kD3DSIO_MAX || inst.opcode == kD3DSIO_SLT ||
             inst.opcode == kD3DSIO_SGE || inst.opcode == kD3DSIO_DP3 ||
             inst.opcode == kD3DSIO_DP4) {
    return std::nullopt;
  }

  std::array<float, 4> s3{};
  if (inst.operands.size() >= 4u) {
    const u32 laneMask3 = neededSourceLanesBeforeSwizzle(inst.opcode, 3u, dstMask);
    const auto s3Opt = tryReadKnownSource(inst, 3u, laneMask3, stage, clampSm1Const,
                                          mutableKnown, defConstants);
    if (!s3Opt.has_value()) {
      return std::nullopt;
    }
    s3 = *s3Opt;
  } else if (inst.opcode == kD3DSIO_MAD || inst.opcode == kD3DSIO_LRP ||
             inst.opcode == kD3DSIO_CMP || inst.opcode == kD3DSIO_CND ||
             inst.opcode == kD3DSIO_DP2ADD) {
    return std::nullopt;
  }

  std::array<float, 4> out{0.0f, 0.0f, 0.0f, 0.0f};
  auto broadcastScalar = [&](float scalar) {
    for (u32 c = 0; c < 4u; ++c) {
      if ((dstMask & (1u << c)) != 0u) {
        out[c] = scalar;
      }
    }
  };

  switch (inst.opcode) {
    case kD3DSIO_DP3:
      broadcastScalar(s1[0] * s2[0] + s1[1] * s2[1] + s1[2] * s2[2]);
      break;
    case kD3DSIO_DP4:
      broadcastScalar(s1[0] * s2[0] + s1[1] * s2[1] + s1[2] * s2[2] + s1[3] * s2[3]);
      break;
    case kD3DSIO_DP2ADD:
      broadcastScalar(s1[0] * s2[0] + s1[1] * s2[1] + s3[0]);
      break;
    default:
      for (u32 c = 0; c < 4u; ++c) {
        if ((dstMask & (1u << c)) == 0u) {
          continue;
        }
        float v = 0.0f;
        switch (inst.opcode) {
          case kD3DSIO_MOV: v = s1[c]; break;
          case kD3DSIO_ADD: v = s1[c] + s2[c]; break;
          case kD3DSIO_SUB: v = s1[c] - s2[c]; break;
          case kD3DSIO_MUL: v = s1[c] * s2[c]; break;
          case kD3DSIO_MAD: v = s1[c] * s2[c] + s3[c]; break;
          case kD3DSIO_MIN: v = std::min(s1[c], s2[c]); break;
          case kD3DSIO_MAX: v = std::max(s1[c], s2[c]); break;
          case kD3DSIO_SLT: v = (s1[c] < s2[c]) ? 1.0f : 0.0f; break;
          case kD3DSIO_SGE: v = (s1[c] >= s2[c]) ? 1.0f : 0.0f; break;
          case kD3DSIO_EXP:
          case kD3DSIO_EXPP: v = std::exp2(s1[c]); break;
          case kD3DSIO_LOG:
          case kD3DSIO_LOGP:
            if (s1[c] == 0.0f) return std::nullopt;
            v = std::log2(std::fabs(s1[c]));
            break;
          case kD3DSIO_RCP:
            if (s1[c] == 0.0f) return std::nullopt;
            v = 1.0f / s1[c];
            break;
          case kD3DSIO_RSQ:
            if (s1[c] == 0.0f) return std::nullopt;
            v = 1.0f / std::sqrt(std::fabs(s1[c]));
            break;
          case kD3DSIO_FRC: v = s1[c] - std::floor(s1[c]); break;
          case kD3DSIO_LRP: v = s3[c] + (s2[c] - s3[c]) * s1[c]; break;
          case kD3DSIO_CND: v = (s1[c] > 0.5f) ? s2[c] : s3[c]; break;
          case kD3DSIO_CMP: v = (s1[c] >= 0.0f) ? s2[c] : s3[c]; break;
          case kD3DSIO_ABS: v = std::fabs(s1[c]); break;
          case kD3DSIO_SGN:
            v = (s1[c] > 0.0f) ? 1.0f : ((s1[c] < 0.0f) ? -1.0f : 0.0f);
            break;
          default:
            return std::nullopt;
        }
        if (!std::isfinite(v)) {
          return std::nullopt;
        }
        out[c] = v;
      }
      break;
  }

  const u32 destMod = decodeDestModifier(inst.operands[0]);
  for (u32 c = 0; c < 4u; ++c) {
    if ((dstMask & (1u << c)) == 0u) {
      continue;
    }
    if ((destMod & 0x1u) != 0u) {
      out[c] = std::clamp(out[c], 0.0f, 1.0f);
    }
    if (!std::isfinite(out[c])) {
      return std::nullopt;
    }
  }
  return out;
}

bool isIdentityMove(const D3DDecodedInstruction& inst, D3DShaderStage stage) {
  if (inst.predicated || inst.opcode != kD3DSIO_MOV || inst.operands.size() < 2u) {
    return false;
  }
  if (hasAnyRelAddr(inst) || tokenHasRelativeAddressing(inst.operands[0]) ||
      tokenHasRelativeAddressing(inst.operands[1])) {
    return false;
  }
  if (decodeSourceModifier(inst.operands[1]) != 0u ||
      (decodeDestModifier(inst.operands[0]) & 0x1u) != 0u) {
    return false;
  }
  const auto dst = decodeRegisterRef(inst.operands[0], stage);
  const auto src = decodeRegisterRef(inst.operands[1], stage);
  if (dst.kind != D3DRegisterKind::Temp || src.kind != dst.kind || src.index != dst.index) {
    return false;
  }
  const u32 dstMask = decodeWriteMask(inst.operands[0]);
  const auto swz = decodeSwizzle(inst.operands[1]);
  for (u32 c = 0; c < 4u; ++c) {
    if ((dstMask & (1u << c)) != 0u && swz[c] != c) {
      return false;
    }
  }
  return true;
}

// Conservative check that Pass 2 backward liveness can analyze `module` safely
// without unmodeled aliasing, indirect temp indexing, loops, or subroutines.
bool supportsBackwardLiveness(const SpirvModule& module) {
  if (module.stage == D3DShaderStage::Pixel && module.major < 2u) {
    return false;
  }
  for (const auto& inst : module.instructions) {
    switch (inst.opcode) {
      case kD3DSIO_LOOP:
      case kD3DSIO_ENDLOOP:
      case kD3DSIO_REP:
      case kD3DSIO_ENDREP:
      case kD3DSIO_BREAK:
      case kD3DSIO_BREAKC:
      case kD3DSIO_BREAKP:
      case kD3DSIO_LABEL:
      case kD3DSIO_CALL:
      case kD3DSIO_CALLNZ:
      case kD3DSIO_RET:
      case kDXMT9_INTERNAL_CALL_BEGIN:
      case kDXMT9_INTERNAL_CALL_END:
      case kDXMT9_INTERNAL_CALL_RET:
        return false;
      default:
        break;
    }
    if (hasAnyRelAddr(inst)) {
      for (size_t i = 0; i < inst.operands.size(); ++i) {
        if (!operandHasRelAddr(inst, i)) {
          continue;
        }
        const auto reg = decodeRegisterRef(inst.operands[i], module.stage);
        if (reg.kind != D3DRegisterKind::ConstFloat &&
            reg.kind != D3DRegisterKind::Input) {
          return false;
        }
      }
    }
  }
  return true;
}

using LivenessMap = std::map<RegKey, u8>;

LivenessMap unionLiveness(const LivenessMap& a, const LivenessMap& b) {
  LivenessMap out = a;
  for (const auto& [k, v] : b) {
    out[k] = static_cast<u8>(out[k] | v);
  }
  return out;
}

void markOperandReadsLive(const D3DDecodedInstruction& inst,
                          size_t opIdx,
                          u8 preSwizzleMask,
                          D3DShaderStage stage,
                          LivenessMap& live) {
  if (opIdx >= inst.operands.size() || preSwizzleMask == 0u) {
    return;
  }
  const u32 token = inst.operands[opIdx];
  const u32 mod = decodeSourceModifier(token);
  const auto reg = decodeRegisterRef(token, stage);
  const auto swz = decodeSwizzle(token);

  u8 regMask = 0u;
  for (u32 c = 0; c < 4u; ++c) {
    if ((preSwizzleMask & (1u << c)) != 0u) {
      regMask = static_cast<u8>(regMask | (1u << (swz[c] & 0x3u)));
    }
  }
  if (mod == 9u) {
    regMask = static_cast<u8>(regMask | (1u << 2));
  } else if (mod == 10u) {
    regMask = static_cast<u8>(regMask | (1u << 3));
  }
  if (reg.kind == D3DRegisterKind::Temp || isShaderOutputKind(reg.kind)) {
    live[{reg.kind, reg.index}] = static_cast<u8>(live[{reg.kind, reg.index}] | regMask);
  }
  if (operandHasRelAddr(inst, opIdx) && opIdx < inst.relAddrTokens.size() &&
      inst.relAddrTokens[opIdx] != 0u) {
    const auto relReg = decodeRegisterRef(inst.relAddrTokens[opIdx], stage);
    const auto relSwz = decodeSwizzle(inst.relAddrTokens[opIdx]);
    if (relReg.kind == D3DRegisterKind::Temp) {
      live[{relReg.kind, relReg.index}] =
          static_cast<u8>(live[{relReg.kind, relReg.index}] | (1u << (relSwz[0] & 0x3u)));
    }
  }
}

}  // namespace

ShaderIrOptStats optimizeShaderIr(SpirvModule& module,
                                  const ShaderIrOptOptions& options) {
  ShaderIrOptStats stats{};
  if (module.instructions.empty()) {
    return stats;
  }

  // Pre-scan `ConstFloat` for any runtime writes (non-DEF/DCL writes) so we
  // only treat unmodified `DEF` constants as globally immutable across control
  // flow.
  std::set<u32> runtimeWrittenConstFloats;
  bool anyRelConstFloatWrite = false;
  for (const auto& inst : module.instructions) {
    if (inst.opcode == kD3DSIO_DEF || inst.opcode == kD3DSIO_DEFI ||
        inst.opcode == kD3DSIO_DEFB || inst.opcode == kD3DSIO_DCL) {
      continue;
    }
    if (opcodeWritesFirstOperand(inst.opcode) && !inst.operands.empty()) {
      const auto dst = decodeRegisterRef(inst.operands[0], module.stage);
      if (dst.kind == D3DRegisterKind::ConstFloat) {
        if (operandHasRelAddr(inst, 0u)) {
          anyRelConstFloatWrite = true;
        } else {
          runtimeWrittenConstFloats.insert(dst.index);
        }
      }
    }
  }

  // Pass 1: Forward constant propagation + folding + identity MOV elimination.
  std::map<u32, std::array<float, 4>> defConstants;
  std::map<RegKey, KnownVec> mutableKnown;
  std::vector<bool> keepInstruction(module.instructions.size(), true);

  for (size_t idx = 0; idx < module.instructions.size(); ++idx) {
    auto& inst = module.instructions[idx];
    inst.foldedLiteral.reset();

    if (inst.opcode == kD3DSIO_DEF && inst.operands.size() >= 5u &&
        !operandHasRelAddr(inst, 0u)) {
      const auto dst = decodeRegisterRef(inst.operands[0], module.stage);
      if (dst.kind == D3DRegisterKind::ConstFloat) {
        const std::array<float, 4> val{
            std::bit_cast<float>(inst.operands[1]),
            std::bit_cast<float>(inst.operands[2]),
            std::bit_cast<float>(inst.operands[3]),
            std::bit_cast<float>(inst.operands[4]),
        };
        if (!anyRelConstFloatWrite && !runtimeWrittenConstFloats.contains(dst.index)) {
          defConstants[dst.index] = val;
        } else {
          mutableKnown[{dst.kind, dst.index}] = {val[0], val[1], val[2], val[3]};
        }
      }
      continue;
    }

    if (inst.opcode == kD3DSIO_DCL || inst.opcode == kD3DSIO_DEFI ||
        inst.opcode == kD3DSIO_DEFB || inst.opcode == kD3DSIO_END ||
        inst.opcode == kD3DSIO_PHASE || inst.opcode == kD3DSIO_COMMENT ||
        inst.opcode == kD3DSIO_NOP) {
      continue;
    }

    if (isControlFlowOpcode(inst.opcode)) {
      mutableKnown.clear();
      continue;
    }

    if (options.enableIdentityMoveElimination && isIdentityMove(inst, module.stage)) {
      keepInstruction[idx] = false;
      ++stats.identityMovesRemoved;
      continue;
    }

    const bool writesDst = opcodeWritesFirstOperand(inst.opcode) && !inst.operands.empty();
    const auto dst = writesDst ? decodeRegisterRef(inst.operands[0], module.stage) : D3DRegisterRef{};
    const u32 dstMask = writesDst ? effectiveDstMask(dst, inst.operands[0]) : 0u;

    if (options.enableConstantFolding && writesDst && !operandHasRelAddr(inst, 0u) &&
        isMutableVectorDestKind(dst.kind) &&
        !(inst.opcode == kD3DSIO_MOV && dst.kind != D3DRegisterKind::Temp &&
          dst.kind != D3DRegisterKind::ColorOut &&
          dst.kind != D3DRegisterKind::RastOut &&
          dst.kind != D3DRegisterKind::AttrOut &&
          dst.kind != D3DRegisterKind::TexCoordOut &&
          dst.kind != D3DRegisterKind::DepthOut)) {
      if (const auto folded = tryFoldAluInstruction(
              inst, module.stage, module.major, module.minor, dstMask,
              mutableKnown, defConstants)) {
        inst.foldedLiteral = *folded;
        ++stats.foldedInstructions;
        auto& dstVec = mutableKnown[{dst.kind, dst.index}];
        for (u32 c = 0; c < 4u; ++c) {
          if ((dstMask & (1u << c)) != 0u) {
            dstVec[c] = (*folded)[c];
          }
        }
        continue;
      }
    }

    // Non-folded write invalidates affected destination lanes (or all mutable
    // register state if relative destination addressing is used).
    if (writesDst) {
      if (operandHasRelAddr(inst, 0u)) {
        mutableKnown.clear();
      } else {
        auto it = mutableKnown.find({dst.kind, dst.index});
        if (it != mutableKnown.end()) {
          for (u32 c = 0; c < 4u; ++c) {
            if ((dstMask & (1u << c)) != 0u) {
              it->second[c].reset();
            }
          }
        }
      }
    }
  }

  // Compact identity MOV deletions before backward liveness.
  if (stats.identityMovesRemoved > 0u) {
    std::vector<D3DDecodedInstruction> compacted;
    compacted.reserve(module.instructions.size());
    for (size_t i = 0; i < module.instructions.size(); ++i) {
      if (keepInstruction[i]) {
        compacted.push_back(std::move(module.instructions[i]));
      }
    }
    module.instructions = std::move(compacted);
  }

  // Pass 2: Backward component-granular liveness DCE & write-mask narrowing.
  if ((options.enableDeadCodeElimination || options.enableWriteMaskNarrowing) &&
      supportsBackwardLiveness(module) && !module.instructions.empty()) {
    struct IfFrame {
      LivenessMap afterIfLive;
      LivenessMap topOfElseLive;
      bool hasElse = false;
    };
    std::vector<IfFrame> ifStack;
    LivenessMap live;

    const auto isVsOutputLiveInLayout = [&](const D3DRegisterRef& reg) noexcept -> u8 {
      if (module.stage != D3DShaderStage::Vertex || module.major >= 3u ||
          !options.hasVsOutLayout) {
        return 0xfu;
      }
      if (reg.kind == D3DRegisterKind::RastOut) {
        if (reg.index == 0u) return 0xfu;  // oPos always live
        if (reg.index == 1u) return options.vsOutFogFactor ? 0x1u : 0u;  // oFog
        if (reg.index == 2u) return options.vsOutPointSize ? 0x1u : 0u;  // oPts
        return 0xfu;
      }
      if (reg.kind == D3DRegisterKind::AttrOut) {
        if (reg.index == 0u) return options.vsOutColor ? 0xfu : 0u;
        if (reg.index == 1u) return options.vsOutSecondaryColor ? 0xfu : 0u;
        return 0xfu;
      }
      if (reg.kind == D3DRegisterKind::TexCoordOut) {
        return (reg.index < 8u && (options.vsOutTexcoordMask & (1u << reg.index)) != 0u)
            ? 0xfu
            : 0u;
      }
      return 0xfu;
    };

    // Seed all live shader output registers used anywhere in the module.
    for (const auto& inst : module.instructions) {
      if (opcodeWritesFirstOperand(inst.opcode) && !inst.operands.empty()) {
        const auto dst = decodeRegisterRef(inst.operands[0], module.stage);
        if (isShaderOutputKind(dst.kind)) {
          const u8 liveMask = isVsOutputLiveInLayout(dst);
          if (liveMask != 0u) {
            live[{dst.kind, dst.index}] = liveMask;
          }
        }
      }
    }

    std::vector<bool> alive(module.instructions.size(), true);
    bool wellStructuredIf = true;

    for (size_t idx = module.instructions.size(); idx-- > 0;) {
      auto& inst = module.instructions[idx];
      if (inst.opcode == kD3DSIO_ENDIF) {
        ifStack.push_back(IfFrame{live, {}, false});
        continue;
      }
      if (inst.opcode == kD3DSIO_ELSE) {
        if (ifStack.empty()) {
          wellStructuredIf = false;
          break;
        }
        ifStack.back().topOfElseLive = std::move(live);
        ifStack.back().hasElse = true;
        live = ifStack.back().afterIfLive;
        continue;
      }
      if (inst.opcode == kD3DSIO_IF || inst.opcode == kD3DSIO_IFC) {
        if (ifStack.empty()) {
          wellStructuredIf = false;
          break;
        }
        const auto frame = std::move(ifStack.back());
        ifStack.pop_back();
        live = unionLiveness(live, frame.hasElse ? frame.topOfElseLive : frame.afterIfLive);
        if (inst.opcode == kD3DSIO_IF) {
          markOperandReadsLive(inst, 0u, 0xfu, module.stage, live);
        } else {
          markOperandReadsLive(inst, 0u, 0x1u, module.stage, live);
          markOperandReadsLive(inst, 1u, 0x1u, module.stage, live);
        }
        continue;
      }

      if (inst.opcode == kD3DSIO_DCL || inst.opcode == kD3DSIO_DEF ||
          inst.opcode == kD3DSIO_DEFI || inst.opcode == kD3DSIO_DEFB ||
          inst.opcode == kD3DSIO_END || inst.opcode == kD3DSIO_PHASE ||
          inst.opcode == kD3DSIO_COMMENT || inst.opcode == kD3DSIO_NOP) {
        continue;
      }

      if (inst.opcode == kD3DSIO_TEXKILL) {
        if (!inst.operands.empty()) {
          const u8 tkMask = static_cast<u8>(decodeWriteMask(inst.operands[0]) & 0xfu);
          markOperandReadsLive(inst, 0u, tkMask != 0u ? tkMask : 0xfu, module.stage, live);
        }
        continue;
      }

      const bool writesDst = opcodeWritesFirstOperand(inst.opcode) && !inst.operands.empty();
      if (!writesDst) {
        for (size_t opIdx = 0; opIdx < inst.operands.size(); ++opIdx) {
          markOperandReadsLive(inst, opIdx, 0xfu, module.stage, live);
        }
        continue;
      }

      const auto dst = decodeRegisterRef(inst.operands[0], module.stage);
      const u32 dstMask = effectiveDstMask(dst, inst.operands[0]);
      const bool isTrimmedVsOutput =
          module.stage == D3DShaderStage::Vertex && module.major < 3u &&
          options.hasVsOutLayout && isShaderOutputKind(dst.kind) &&
          isVsOutputLiveInLayout(dst) == 0u;
      const bool canEliminateOrNarrow =
          !inst.predicated &&
          (dst.kind == D3DRegisterKind::Temp || isTrimmedVsOutput) &&
          !operandHasRelAddr(inst, 0u) && isPureSideEffectFreeAlu(inst.opcode);

      if (canEliminateOrNarrow) {
        const u8 dstLive = live[{dst.kind, dst.index}];
        const u32 activeMask = dstMask & static_cast<u32>(dstLive);

        if (options.enableDeadCodeElimination && activeMask == 0u) {
          alive[idx] = false;
          ++stats.deadInstructionsRemoved;
          continue;
        }

        if (options.enableWriteMaskNarrowing && activeMask != 0u && activeMask != dstMask) {
          inst.operands[0] = (inst.operands[0] & ~(0xfu << 16)) | ((activeMask & 0xfu) << 16);
          ++stats.writeMasksNarrowed;
        }

        const u32 effectiveMask =
            options.enableWriteMaskNarrowing ? activeMask : dstMask;
        live[{dst.kind, dst.index}] = static_cast<u8>(dstLive & ~effectiveMask & 0xfu);

        if (inst.foldedLiteral.has_value()) {
          // A folded instruction computes no runtime dependencies on its sources.
          continue;
        }
        for (size_t opIdx = 1u; opIdx < inst.operands.size(); ++opIdx) {
          if (inst.opcode == kD3DSIO_M4x4 || inst.opcode == kD3DSIO_M4x3 ||
              inst.opcode == kD3DSIO_M3x4 || inst.opcode == kD3DSIO_M3x3 ||
              inst.opcode == kD3DSIO_M3x2) {
            if (opIdx >= 2u) {
              continue;  // matrix constant base
            }
          }
          const u8 preSwizzle = neededSourceLanesBeforeSwizzle(inst.opcode, opIdx, effectiveMask);
          markOperandReadsLive(inst, opIdx, preSwizzle, module.stage, live);
        }
      } else {
        // Non-eliminable / side-effecting write (e.g. TEX*, DSX, DSY, SETP, output write).
        if (!inst.predicated) {
          live[{dst.kind, dst.index}] = static_cast<u8>(live[{dst.kind, dst.index}] & ~dstMask & 0xfu);
        }
        if (inst.predicated) {
          // Conservative: predicated instruction might read predicate & dst stays live.
        }
        if (!inst.foldedLiteral.has_value()) {
          for (size_t opIdx = 1u; opIdx < inst.operands.size(); ++opIdx) {
            markOperandReadsLive(inst, opIdx, 0xfu, module.stage, live);
          }
        }
      }
    }

    if (wellStructuredIf && ifStack.empty() && stats.deadInstructionsRemoved > 0u) {
      std::vector<D3DDecodedInstruction> compacted;
      compacted.reserve(module.instructions.size());
      for (size_t i = 0; i < module.instructions.size(); ++i) {
        if (alive[i]) {
          compacted.push_back(std::move(module.instructions[i]));
        }
      }
      module.instructions = std::move(compacted);
    }
  }

  return stats;
}

}  // namespace dxmt9::translator::detail_
