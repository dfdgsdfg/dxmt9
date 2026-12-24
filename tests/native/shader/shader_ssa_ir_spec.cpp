#include "dxmt9_shader_test_helpers.hpp"
#include "dxmt9/core.hpp"
#include "shader/dxmt9_d3d9_bytecode.hpp"
#include "shader/dxmt9_draw_shader.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "shader/dxmt9_shader_runtime_abi.hpp"
#include "shader/dxmt9_shader_runtime_msl.hpp"
#include "shader/dxmt9_shader_ssa_ir.hpp"
#include "shader/dxmt9_shader_translator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::d3d9bc;
using namespace dxmt9::ir;

namespace {

[[noreturn]] void fail(std::string message) {
  throw std::runtime_error(std::move(message));
}

void check(bool condition, std::string_view message) {
  if (!condition) {
    fail(std::string(message));
  }
}

u32 encodeRegisterType(u32 regType) {
  return ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11);
}

u32 makeVersionToken(bool vertex, u32 major, u32 minor) {
  return ((vertex ? 0xfffeu : 0xffffu) << 16) | ((major & 0xffu) << 8) | (minor & 0xffu);
}

u32 makeInst(u32 opcode, u32 operandCount, u32 controls = 0u) {
  return (opcode & 0xffffu) | ((operandCount & 0xfu) << 24) | ((controls & 0xffu) << 16);
}

u32 makeDst(u32 regType, u32 index, u32 writeMask = 0xfu, u32 modifier = 0u) {
  return (1u << 31) | encodeRegisterType(regType) | ((modifier & 0xfu) << 20) |
         ((writeMask & 0xfu) << 16) | (index & 0x7ffu);
}

u32 makeSrc(u32 regType, u32 index, u32 swizzle = 0xe4u, u32 modifier = 0u) {
  return (1u << 31) | encodeRegisterType(regType) | ((modifier & 0xfu) << 24) |
         ((swizzle & 0xffu) << 16) | (index & 0x7ffu);
}

u32 makeSwizzle(u8 x, u8 y, u8 z, u8 w) {
  return static_cast<u32>(x & 3u) | (static_cast<u32>(y & 3u) << 2) |
         (static_cast<u32>(z & 3u) << 4) | (static_cast<u32>(w & 3u) << 6);
}

u32 makeDcl(u32 usage, u32 usageIndex, bool texSampler = false) {
  if (texSampler) {
    return (1u << 31) | (2u << 27);
  }
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16);
}

void emitDef(std::vector<u32>& words, u32 regIdx, float x, float y, float z, float w) {
  words.push_back(makeInst(kD3DSIO_DEF, 5u));
  words.push_back(makeDst(kD3DSPR_CONST, regIdx));
  words.push_back(std::bit_cast<u32>(x));
  words.push_back(std::bit_cast<u32>(y));
  words.push_back(std::bit_cast<u32>(z));
  words.push_back(std::bit_cast<u32>(w));
}

ShaderRef makeShaderRef(std::uint64_t hash, const std::vector<u32>& words) {
  ShaderBytecode code;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  const auto* last = reinterpret_cast<const u8*>(words.data() + words.size());
  code.bytes.assign(first, last);
  code.hash = hash;
  return ShaderRef::makeBytecode(hash, std::move(code));
}

// --- Legacy D3DBC Software VM (oracle) --------------------------------------

struct VmKey {
  D3DRegisterKind kind = D3DRegisterKind::Unknown;
  u32 index = 0;
  auto operator<=>(const VmKey&) const = default;
};

struct LegacyVmState {
  std::map<VmKey, std::array<float, 4>> regs;
  std::map<u32, std::array<float, 4>> constFloats;
  std::map<u32, std::array<float, 4>> inputs;
};

float applyLegacySrcMod(float v, u32 mod) {
  switch (mod) {
    case 0:
      return v;
    case 1:
      return -v;
    case 2:
      return v - 0.5f;
    case 3:
      return -(v - 0.5f);
    case 4:
      return v * 2.0f - 1.0f;
    case 5:
      return -(v * 2.0f - 1.0f);
    case 6:
      return 1.0f - v;
    case 7:
      return v * 2.0f;
    case 8:
      return -(v * 2.0f);
    case 11:
      return std::fabs(v);
    case 12:
      return -std::fabs(v);
    case 13:
      return (v != 0.0f) ? 0.0f : 1.0f;
    default:
      return v;
  }
}

std::array<float, 4> evalLegacySrc(const D3DDecodedInstruction& inst, size_t opIdx,
                                   const D3DShaderStage stage, const LegacyVmState& st) {
  const u32 tok = inst.operands[opIdx];
  const auto reg = dxmt9::translator::detail_::decodeRegisterRef(tok, stage);
  const auto swz = dxmt9::translator::detail_::decodeSwizzle(tok);
  const u32 mod = dxmt9::translator::detail_::decodeSourceModifier(tok);
  std::array<float, 4> base{0.0f, 0.0f, 0.0f, 0.0f};
  if (reg.kind == D3DRegisterKind::ConstFloat) {
    if (auto it = st.constFloats.find(reg.index); it != st.constFloats.end()) base = it->second;
  } else if (reg.kind == D3DRegisterKind::Input ||
             (stage == D3DShaderStage::Pixel && reg.kind == D3DRegisterKind::TexCoordOut)) {
    if (auto it = st.inputs.find(reg.index); it != st.inputs.end()) base = it->second;
  } else {
    if (auto it = st.regs.find({reg.kind, reg.index}); it != st.regs.end()) base = it->second;
  }
  std::array<float, 4> out{};
  for (u32 c = 0; c < 4u; ++c) {
    out[c] = applyLegacySrcMod(base[swz[c] & 3u], mod);
  }
  return out;
}

LegacyVmState runLegacyVm(const ShaderIR& module, LegacyVmState st) {
  const auto& ins = module.instructions;
  std::vector<size_t> ifMatch(ins.size(), ins.size());
  std::vector<size_t> elseMatch(ins.size(), ins.size());
  {
    std::vector<size_t> stack;
    for (size_t i = 0; i < ins.size(); ++i) {
      if (ins[i].opcode == kD3DSIO_IF || ins[i].opcode == kD3DSIO_IFC) {
        stack.push_back(i);
      } else if (ins[i].opcode == kD3DSIO_ELSE && !stack.empty()) {
        elseMatch[stack.back()] = i;
      } else if (ins[i].opcode == kD3DSIO_ENDIF && !stack.empty()) {
        ifMatch[stack.back()] = i;
        if (elseMatch[stack.back()] < ins.size()) {
          ifMatch[elseMatch[stack.back()]] = i;
        }
        stack.pop_back();
      }
    }
  }

  for (size_t pc = 0; pc < ins.size(); ++pc) {
    const auto& inst = ins[pc];
    switch (inst.opcode) {
      case kD3DSIO_DCL:
      case kD3DSIO_END:
      case kD3DSIO_NOP:
      case kD3DSIO_COMMENT:
      case kD3DSIO_PHASE:
      case kD3DSIO_ENDIF:
        break;
      case kD3DSIO_DEF: {
        const auto dst =
            dxmt9::translator::detail_::decodeRegisterRef(inst.operands[0], module.stage);
        st.constFloats[dst.index] = {
            std::bit_cast<float>(inst.operands[1]),
            std::bit_cast<float>(inst.operands[2]),
            std::bit_cast<float>(inst.operands[3]),
            std::bit_cast<float>(inst.operands[4]),
        };
        break;
      }
      case kD3DSIO_ELSE:
        pc = ifMatch[pc];
        break;
      case kD3DSIO_IFC: {
        const auto s0 = evalLegacySrc(inst, 0u, module.stage, st);
        const auto s1 = evalLegacySrc(inst, 1u, module.stage, st);
        bool cond = false;
        switch (inst.controls & 0xfu) {
          case 1:
            cond = s0[0] > s1[0];
            break;
          case 2:
            cond = s0[0] == s1[0];
            break;
          case 3:
            cond = s0[0] >= s1[0];
            break;
          case 4:
            cond = s0[0] < s1[0];
            break;
          case 5:
            cond = s0[0] != s1[0];
            break;
          case 6:
            cond = s0[0] <= s1[0];
            break;
          default:
            break;
        }
        if (!cond) {
          pc = (elseMatch[pc] < ins.size()) ? elseMatch[pc] : ifMatch[pc];
        }
        break;
      }
      default: {
        if (!dxmt9::translator::detail_::opcodeWritesFirstOperand(inst.opcode) ||
            inst.operands.empty()) {
          break;
        }
        const auto dst =
            dxmt9::translator::detail_::decodeRegisterRef(inst.operands[0], module.stage);
        const u32 mask = dxmt9::translator::detail_::decodeWriteMask(inst.operands[0]);
        const u32 destMod = dxmt9::translator::detail_::decodeDestModifier(inst.operands[0]);
        auto s1 = inst.operands.size() > 1 ? evalLegacySrc(inst, 1u, module.stage, st)
                                           : std::array<float, 4>{};
        auto s2 = inst.operands.size() > 2 ? evalLegacySrc(inst, 2u, module.stage, st)
                                           : std::array<float, 4>{};
        auto s3 = inst.operands.size() > 3 ? evalLegacySrc(inst, 3u, module.stage, st)
                                           : std::array<float, 4>{};
        std::array<float, 4> val{};
        if (inst.opcode == kD3DSIO_SINCOS) {
          val = {std::cos(s1[0]), std::sin(s1[0]), 0.0f, 0.0f};
        } else {
          for (u32 c = 0; c < 4u; ++c) {
            switch (inst.opcode) {
              case kD3DSIO_MOV:
                val[c] = s1[c];
                break;
              case kD3DSIO_ADD:
                val[c] = s1[c] + s2[c];
                break;
              case kD3DSIO_SUB:
                val[c] = s1[c] - s2[c];
                break;
              case kD3DSIO_MUL:
                val[c] = s1[c] * s2[c];
                break;
              case kD3DSIO_MAD:
                val[c] = s1[c] * s2[c] + s3[c];
                break;
              case kD3DSIO_MIN:
                val[c] = std::min(s1[c], s2[c]);
                break;
              case kD3DSIO_MAX:
                val[c] = std::max(s1[c], s2[c]);
                break;
              case kD3DSIO_SLT:
                val[c] = (s1[c] < s2[c]) ? 1.0f : 0.0f;
                break;
              case kD3DSIO_SGE:
                val[c] = (s1[c] >= s2[c]) ? 1.0f : 0.0f;
                break;
              case kD3DSIO_RCP:
                val[c] = 1.0f / s1[c];
                break;
              case kD3DSIO_RSQ:
                val[c] = 1.0f / std::sqrt(std::fabs(s1[c]));
                break;
              case kD3DSIO_FRC:
                val[c] = s1[c] - std::floor(s1[c]);
                break;
              case kD3DSIO_EXP:
              case kD3DSIO_EXPP:
                val[c] = std::exp2(s1[c]);
                break;
              case kD3DSIO_LOG:
              case kD3DSIO_LOGP:
                val[c] = std::log2(std::fabs(s1[c]));
                break;
              case kD3DSIO_LRP:
                val[c] = s3[c] + (s2[c] - s3[c]) * s1[c];
                break;
              case kD3DSIO_CND:
                val[c] = (s1[c] > 0.5f) ? s2[c] : s3[c];
                break;
              case kD3DSIO_CMP:
                val[c] = (s1[c] >= 0.0f) ? s2[c] : s3[c];
                break;
              case kD3DSIO_DP3:
                val[c] = s1[0] * s2[0] + s1[1] * s2[1] + s1[2] * s2[2];
                break;
              case kD3DSIO_DP4:
                val[c] = s1[0] * s2[0] + s1[1] * s2[1] + s1[2] * s2[2] + s1[3] * s2[3];
                break;
              case kD3DSIO_DP2ADD:
                val[c] = s1[0] * s2[0] + s1[1] * s2[1] + s3[0];
                break;
              case kD3DSIO_ABS:
                val[c] = std::fabs(s1[c]);
                break;
              case kD3DSIO_SGN:
                val[c] = (s1[c] > 0.0f) ? 1.0f : ((s1[c] < 0.0f) ? -1.0f : 0.0f);
                break;
              case kD3DSIO_POW:
                val[c] = std::pow(std::fabs(s1[c]), s2[c]);
                break;
              default:
                fail("unhandled legacy VM opcode " + std::to_string(inst.opcode));
            }
          }
        }
        if ((destMod & 0x1u) != 0u) {
          for (u32 c = 0; c < 4u; ++c) {
            val[c] = std::clamp(val[c], 0.0f, 1.0f);
          }
        }
        auto& dstReg = st.regs[{dst.kind, dst.index}];
        for (u32 c = 0; c < 4u; ++c) {
          if ((mask & (1u << c)) != 0u) {
            dstReg[c] = val[c];
          }
        }
        break;
      }
    }
  }
  return st;
}

// --- Independent SSA IR Software VM -----------------------------------------

struct SsaVal {
  std::array<float, 4> f{};
  std::array<i32, 4> i{};
  std::array<bool, 4> bv{};
};

struct SsaVmResult {
  std::map<u32, std::array<float, 4>> outputs;  // keyed by OutputId::id
  bool discarded = false;
};

SsaVmResult runSsaIrVm(const IrModule& mod, const std::map<u32, std::array<float, 4>>& inputs,
                       const std::map<u32, std::array<float, 4>>& constFloats) {
  SsaVmResult res;
  std::vector<SsaVal> vals(mod.instructions.size());

  u32 curBlock = 0u;
  u32 prevBlock = kInvalidId;
  for (u32 steps = 0; steps < 4096u; ++steps) {
    const auto& bb = mod.blocks[curBlock];
    for (u32 idx : bb.instIndices) {
      const auto& inst = mod.instructions[idx];
      SsaVal out{};
      std::visit(
          [&](const auto& p) {
            using T = std::decay_t<decltype(p)>;
            if constexpr (std::is_same_v<T, ConstFloat>) {
              out.f[0] = p.value;
            } else if constexpr (std::is_same_v<T, ConstFloat4>) {
              out.f = p.value;
            } else if constexpr (std::is_same_v<T, ConstInt>) {
              out.i[0] = p.value;
            } else if constexpr (std::is_same_v<T, ConstBool>) {
              out.bv.fill(p.value);
            } else if constexpr (std::is_same_v<T, LoadInput>) {
              const auto& inDecl = mod.inputs[p.input.id];
              if (auto it = inputs.find(inDecl.registerIndex); it != inputs.end()) {
                out.f = it->second;
              }
            } else if constexpr (std::is_same_v<T, LoadConstFloat>) {
              if (auto it = constFloats.find(p.index); it != constFloats.end()) {
                out.f = it->second;
              }
            } else if constexpr (std::is_same_v<T, UnaryOp>) {
              const auto& s = vals[p.src.id];
              for (u8 c = 0; c < inst.type.lanes; ++c) {
                float x = s.f[c];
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
                  case UnaryKind::Sqrt:
                    out.f[c] = std::sqrt(x);
                    break;
                  case UnaryKind::Rsq:
                    out.f[c] = 1.0f / std::sqrt(x);
                    break;
                  case UnaryKind::Exp2:
                    out.f[c] = std::exp2(x);
                    break;
                  case UnaryKind::Log2:
                    out.f[c] = std::log2(x);
                    break;
                  case UnaryKind::Frc:
                    out.f[c] = x - std::floor(x);
                    break;
                  case UnaryKind::Sin:
                    out.f[c] = std::sin(x);
                    break;
                  case UnaryKind::Cos:
                    out.f[c] = std::cos(x);
                    break;
                  case UnaryKind::Floor:
                    out.f[c] = std::floor(x);
                    break;
                  case UnaryKind::Round:
                    out.f[c] = std::round(x);
                    break;
                  case UnaryKind::Saturate:
                    out.f[c] = std::clamp(x, 0.0f, 1.0f);
                    break;
                  case UnaryKind::Sgn:
                    out.f[c] = (x > 0.0f) ? 1.0f : ((x < 0.0f) ? -1.0f : 0.0f);
                    break;
                  default:
                    fail("unhandled UnaryKind in SSA VM");
                }
              }
            } else if constexpr (std::is_same_v<T, BinaryOp>) {
              const auto& a = vals[p.lhs.id];
              const auto& b = vals[p.rhs.id];
              const u8 aLanes = mod.instructions[p.lhs.id].type.lanes;
              const u8 bLanes = mod.instructions[p.rhs.id].type.lanes;
              auto laneF = [](const SsaVal& v, u8 lanes, u8 c) {
                return (lanes == 1u) ? v.f[0] : v.f[c];
              };
              auto laneB = [](const SsaVal& v, u8 lanes, u8 c) {
                return (lanes == 1u) ? v.bv[0] : v.bv[c];
              };
              switch (p.op) {
                case BinaryKind::Add:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = laneF(a, aLanes, c) + laneF(b, bLanes, c);
                  break;
                case BinaryKind::Sub:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = laneF(a, aLanes, c) - laneF(b, bLanes, c);
                  break;
                case BinaryKind::Mul:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = laneF(a, aLanes, c) * laneF(b, bLanes, c);
                  break;
                case BinaryKind::Div:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = laneF(a, aLanes, c) / laneF(b, bLanes, c);
                  break;
                case BinaryKind::Min:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = std::min(laneF(a, aLanes, c), laneF(b, bLanes, c));
                  break;
                case BinaryKind::Max:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = std::max(laneF(a, aLanes, c), laneF(b, bLanes, c));
                  break;
                case BinaryKind::Pow:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = std::pow(laneF(a, aLanes, c), laneF(b, bLanes, c));
                  break;
                case BinaryKind::Slt:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = (laneF(a, aLanes, c) < laneF(b, bLanes, c)) ? 1.0f : 0.0f;
                  break;
                case BinaryKind::Sge:
                  for (u8 c = 0; c < 4u; ++c)
                    out.f[c] = (laneF(a, aLanes, c) >= laneF(b, bLanes, c)) ? 1.0f : 0.0f;
                  break;
                case BinaryKind::Eq:
                  for (u8 c = 0; c < 4u; ++c)
                    out.bv[c] = (laneF(a, aLanes, c) == laneF(b, bLanes, c));
                  break;
                case BinaryKind::Ne:
                  for (u8 c = 0; c < 4u; ++c)
                    out.bv[c] = (laneF(a, aLanes, c) != laneF(b, bLanes, c));
                  break;
                case BinaryKind::Gt:
                  for (u8 c = 0; c < 4u; ++c)
                    out.bv[c] = (laneF(a, aLanes, c) > laneF(b, bLanes, c));
                  break;
                case BinaryKind::Ge:
                  for (u8 c = 0; c < 4u; ++c)
                    out.bv[c] = (laneF(a, aLanes, c) >= laneF(b, bLanes, c));
                  break;
                case BinaryKind::Lt:
                  for (u8 c = 0; c < 4u; ++c)
                    out.bv[c] = (laneF(a, aLanes, c) < laneF(b, bLanes, c));
                  break;
                case BinaryKind::Le:
                  for (u8 c = 0; c < 4u; ++c)
                    out.bv[c] = (laneF(a, aLanes, c) <= laneF(b, bLanes, c));
                  break;
                case BinaryKind::Dp2:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1];
                  break;
                case BinaryKind::Dp3:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + a.f[2] * b.f[2];
                  break;
                case BinaryKind::Dp4:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + a.f[2] * b.f[2] + a.f[3] * b.f[3];
                  break;
                case BinaryKind::And:
                  for (u8 c = 0; c < 4u; ++c)
                    out.bv[c] = laneB(a, aLanes, c) && laneB(b, bLanes, c);
                  break;
                case BinaryKind::Or:
                  for (u8 c = 0; c < 4u; ++c)
                    out.bv[c] = laneB(a, aLanes, c) || laneB(b, bLanes, c);
                  break;
                default:
                  fail("unhandled BinaryKind in SSA VM");
              }
            } else if constexpr (std::is_same_v<T, TernaryOp>) {
              const auto& a = vals[p.a.id];
              const auto& b = vals[p.b.id];
              const auto& c = vals[p.c.id];
              const u8 aLanes = mod.instructions[p.a.id].type.lanes;
              const u8 bLanes = mod.instructions[p.b.id].type.lanes;
              const u8 cLanes = mod.instructions[p.c.id].type.lanes;
              auto laneF = [](const SsaVal& v, u8 lanes, u8 i) {
                return (lanes == 1u) ? v.f[0] : v.f[i];
              };
              switch (p.op) {
                case TernaryKind::Mad:
                  for (u8 i = 0; i < 4u; ++i)
                    out.f[i] = laneF(a, aLanes, i) * laneF(b, bLanes, i) + laneF(c, cLanes, i);
                  break;
                case TernaryKind::Lrp:
                  for (u8 i = 0; i < 4u; ++i)
                    out.f[i] = laneF(c, cLanes, i) +
                               (laneF(b, bLanes, i) - laneF(c, cLanes, i)) * laneF(a, aLanes, i);
                  break;
                case TernaryKind::Cmp:
                  for (u8 i = 0; i < 4u; ++i)
                    out.f[i] =
                        (laneF(a, aLanes, i) >= 0.0f) ? laneF(b, bLanes, i) : laneF(c, cLanes, i);
                  break;
                case TernaryKind::Cnd:
                  for (u8 i = 0; i < 4u; ++i)
                    out.f[i] =
                        (laneF(a, aLanes, i) > 0.5f) ? laneF(b, bLanes, i) : laneF(c, cLanes, i);
                  break;
                case TernaryKind::Dp2Add:
                  out.f[0] = a.f[0] * b.f[0] + a.f[1] * b.f[1] + c.f[0];
                  break;
                case TernaryKind::Select:
                  for (u8 i = 0; i < 4u; ++i) {
                    const bool cond = (aLanes == 1u) ? a.bv[0] : a.bv[i];
                    out.f[i] = cond ? laneF(b, bLanes, i) : laneF(c, cLanes, i);
                    out.bv[i] = cond ? ((bLanes == 1u) ? b.bv[0] : b.bv[i])
                                     : ((cLanes == 1u) ? c.bv[0] : c.bv[i]);
                  }
                  break;
              }
            } else if constexpr (std::is_same_v<T, Swizzle>) {
              const auto& s = vals[p.src.id];
              for (u8 i = 0; i < p.outLanes; ++i)
                out.f[i] = s.f[p.lanes[i] & 3u];
            } else if constexpr (std::is_same_v<T, ExtractLane>) {
              out.f[0] = vals[p.src.id].f[p.lane & 3u];
            } else if constexpr (std::is_same_v<T, ConstructVec>) {
              for (u8 i = 0; i < p.count; ++i)
                out.f[i] = vals[p.elems[i].id].f[0];
            } else if constexpr (std::is_same_v<T, WriteMaskMerge>) {
              const auto& base = vals[p.base.id];
              const auto& v = vals[p.value.id];
              out.f = base.f;
              for (u8 c = 0; c < 4u; ++c) {
                if ((p.mask & (1u << c)) != 0u) out.f[c] = v.f[c];
              }
            } else if constexpr (std::is_same_v<T, Discard>) {
              if (!p.condition || vals[p.condition->id].bv[0]) {
                res.discarded = true;
              }
            } else if constexpr (std::is_same_v<T, StoreOutput>) {
              res.outputs[p.output.id] = vals[p.value.id].f;
            } else if constexpr (std::is_same_v<T, Phi>) {
              for (const auto& [pred, valId] : p.incoming) {
                if (pred.id == prevBlock) {
                  out = vals[valId.id];
                  break;
                }
              }
            }
          },
          inst.payload);
      if (inst.result.valid()) {
        vals[inst.result.id] = out;
      }
    }

    if (std::holds_alternative<Return>(bb.terminator)) {
      return res;
    }
    prevBlock = curBlock;
    if (const auto* br = std::get_if<Branch>(&bb.terminator)) {
      curBlock = br->target.id;
    } else if (const auto* cbr = std::get_if<CondBranch>(&bb.terminator)) {
      curBlock = vals[cbr->cond.id].bv[0] ? cbr->thenBlock.id : cbr->elseBlock.id;
    }
  }
  fail("SSA VM exceeded step limit");
}

void runVerifierNegativeTests() {
  // Base valid module: 1 block returning Pos = input0.
  auto makeValidBase = []() {
    IrModule m;
    m.stage = D3DShaderStage::Vertex;
    m.inputs.push_back(
        InputDecl{InputId{0}, 0, 0, InputSemantic::Position, 0, 0, false, ValueType::f32Ty(4u)});
    m.outputs.push_back(
        OutputDecl{OutputId{0}, 0, 0, OutputSemantic::Position, 0, 0, ValueType::f32Ty(4u)});
    m.blocks.push_back(BasicBlock{BlockId{0}, "entry", {0u, 1u}, Return{}});
    m.instructions.push_back(IrInstruction{ValueId{0}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, LoadInput{InputId{0}}});
    m.instructions.push_back(IrInstruction{ValueId{}, ValueType::voidTy(), PrecisionHint::Full,
                                           false, StoreOutput{OutputId{0}, ValueId{0}}});
    return m;
  };

  {
    IrModule m = makeValidBase();
    const auto vr = verifyIr(m);
    check(vr.has_value(), "valid base IR must verify: " + (vr ? "" : vr.error().message));
  }
  {
    // Bad type: Bool passed to StoreOutput expecting f32x4.
    IrModule m = makeValidBase();
    m.instructions[0] = IrInstruction{ValueId{0}, ValueType::boolTy(1u), PrecisionHint::Full, false,
                                      ConstBool{true}};
    check(!verifyIr(m).has_value(), "type mismatch in StoreOutput must fail verifyIr");
  }
  {
    // Out-of-bounds swizzle lane.
    IrModule m = makeValidBase();
    m.instructions[0] =
        IrInstruction{ValueId{0}, ValueType::f32Ty(2u), PrecisionHint::Full, false, ConstFloat{}};
    m.instructions[0].type = ValueType::f32Ty(1u);
    m.instructions[0].payload = ConstFloat{1.0f};
    m.instructions.push_back(IrInstruction{ValueId{2}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, Swizzle{ValueId{0}, {0, 2, 0, 0}, 4u}});
    m.blocks[0].instIndices = {0u, 2u, 1u};
    m.instructions[1].payload = StoreOutput{OutputId{0}, ValueId{2}};
    check(!verifyIr(m).has_value(), "out-of-bounds Swizzle lane must fail verifyIr");
  }
  {
    // Same-block use before def.
    IrModule m = makeValidBase();
    m.blocks[0].instIndices = {1u, 0u};
    check(!verifyIr(m).has_value(), "same-block use-before-def must fail verifyIr");
  }
  {
    // Non-dominating cross-block use.
    IrModule m;
    m.stage = D3DShaderStage::Pixel;
    m.outputs.push_back(
        OutputDecl{OutputId{0}, 0, 0, OutputSemantic::Color, 0, 0, ValueType::f32Ty(4u)});
    m.instructions.push_back(IrInstruction{ValueId{0}, ValueType::boolTy(1u), PrecisionHint::Full,
                                           false, ConstBool{true}});
    m.instructions.push_back(IrInstruction{ValueId{1}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, ConstFloat4{{1, 0, 0, 1}}});
    m.instructions.push_back(IrInstruction{ValueId{2}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, ConstFloat4{{0, 1, 0, 1}}});
    m.instructions.push_back(IrInstruction{ValueId{}, ValueType::voidTy(), PrecisionHint::Full,
                                           false, StoreOutput{OutputId{0}, ValueId{1}}});
    m.blocks.push_back(
        BasicBlock{BlockId{0}, "entry", {0u}, CondBranch{ValueId{0}, BlockId{1}, BlockId{2}}});
    m.blocks.push_back(BasicBlock{BlockId{1}, "then", {1u}, Branch{BlockId{3}}});
    m.blocks.push_back(BasicBlock{BlockId{2}, "else", {2u}, Branch{BlockId{3}}});
    m.blocks.push_back(BasicBlock{BlockId{3}, "merge", {3u}, Return{}});
    check(!verifyIr(m).has_value(), "cross-block non-dominating use must fail verifyIr");
  }
  {
    // Mandatory-Float output with Float16 type must fail.
    IrModule m = makeValidBase();
    m.outputs[0].type = ValueType::f16Ty(4u);
    check(!verifyIr(m).has_value(), "Float16 Position output must fail verifyIr");
  }
  {
    // Phi predecessor count mismatch must fail.
    IrModule m;
    m.stage = D3DShaderStage::Pixel;
    m.outputs.push_back(
        OutputDecl{OutputId{0}, 0, 0, OutputSemantic::Color, 0, 0, ValueType::f32Ty(4u)});
    m.instructions.push_back(IrInstruction{ValueId{0}, ValueType::boolTy(1u), PrecisionHint::Full,
                                           false, ConstBool{true}});
    m.instructions.push_back(IrInstruction{ValueId{1}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, ConstFloat4{{1, 0, 0, 1}}});
    m.instructions.push_back(IrInstruction{ValueId{2}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, Phi{{{BlockId{1}, ValueId{1}}}}});
    m.instructions.push_back(IrInstruction{ValueId{}, ValueType::voidTy(), PrecisionHint::Full,
                                           false, StoreOutput{OutputId{0}, ValueId{2}}});
    m.blocks.push_back(
        BasicBlock{BlockId{0}, "entry", {0u}, CondBranch{ValueId{0}, BlockId{1}, BlockId{2}}});
    m.blocks.push_back(BasicBlock{BlockId{1}, "then", {1u}, Branch{BlockId{3}}});
    m.blocks.push_back(BasicBlock{BlockId{2}, "else", {}, Branch{BlockId{3}}});
    m.blocks.push_back(BasicBlock{BlockId{3}, "merge", {2u, 3u}, Return{}});
    check(!verifyIr(m).has_value(), "Phi with missing predecessor must fail verifyIr");
  }
}

void runDifferentialVmPropertyTests() {
  std::mt19937 rng(0x7E57A112u);
  auto randFloat = [&](float lo, float hi) {
    std::uniform_real_distribution<float> dist(lo, hi);
    return dist(rng);
  };
  auto randNonZero = [&]() {
    float v = randFloat(0.25f, 3.0f);
    return (rng() & 1u) ? v : -v;
  };
  auto randSwz = [&]() { return makeSwizzle(rng() & 3u, rng() & 3u, rng() & 3u, rng() & 3u); };
  auto randSafeSrcMod = [&]() -> u32 {
    static constexpr u32 kMods[] = {0u, 1u, 2u, 3u, 6u, 7u, 11u};
    return kMods[rng() % std::size(kMods)];
  };

  IrOptStats totalStats{};
  for (u32 iter = 0; iter < 240u; ++iter) {
    const bool isVs = (iter % 2u) == 0u;
    std::vector<u32> words;
    words.push_back(makeVersionToken(isVs, 3u, 0u));
    if (isVs) {
      words.push_back(makeInst(kD3DSIO_DCL, 2u));
      words.push_back(makeDcl(0u, 0u));
      words.push_back(makeDst(kD3DSPR_INPUT, 0u));
    } else {
      words.push_back(makeInst(kD3DSIO_DCL, 2u));
      words.push_back(makeDcl(5u, 0u));
      words.push_back(makeDst(kD3DSPR_INPUT, 0u));
    }

    emitDef(words, 0u, std::fabs(randNonZero()), std::fabs(randNonZero()), std::fabs(randNonZero()),
            std::fabs(randNonZero()));
    emitDef(words, 1u, randNonZero(), randNonZero(), randNonZero(), randNonZero());
    emitDef(words, 2u, randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f),
            randFloat(-2.0f, 2.0f));

    words.push_back(makeInst(kD3DSIO_MOV, 2u));
    words.push_back(makeDst(kD3DSPR_TEMP, 0u));
    words.push_back(makeSrc(kD3DSPR_CONST, 0u));
    words.push_back(makeInst(kD3DSIO_MOV, 2u));
    words.push_back(makeDst(kD3DSPR_TEMP, 1u));
    words.push_back(makeSrc(kD3DSPR_CONST, 1u));
    words.push_back(makeInst(kD3DSIO_MOV, 2u));
    words.push_back(makeDst(kD3DSPR_TEMP, 2u));
    words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
    words.push_back(makeInst(kD3DSIO_MOV, 2u));
    words.push_back(makeDst(kD3DSPR_TEMP, 3u));
    words.push_back(makeSrc(kD3DSPR_CONST, 2u));

    static constexpr u32 kOps[] = {
        kD3DSIO_MOV, kD3DSIO_ADD, kD3DSIO_SUB,    kD3DSIO_MUL,    kD3DSIO_MAD, kD3DSIO_MIN,
        kD3DSIO_MAX, kD3DSIO_DP3, kD3DSIO_DP4,    kD3DSIO_DP2ADD, kD3DSIO_FRC, kD3DSIO_ABS,
        kD3DSIO_SGN, kD3DSIO_LRP, kD3DSIO_SLT,    kD3DSIO_SGE,    kD3DSIO_CMP, kD3DSIO_CND,
        kD3DSIO_RCP, kD3DSIO_RSQ, kD3DSIO_SINCOS,
    };
    const u32 bodyCount = 8u + (rng() % 8u);
    for (u32 step = 0; step < bodyCount; ++step) {
      const u32 op = kOps[rng() % std::size(kOps)];
      const u32 dstReg = rng() % 4u;
      const u32 dstMask = 1u + (rng() % 15u);
      const u32 destMod = (rng() & 3u) == 0u ? 1u : 0u;
      auto pickSrc = [&](bool safePositive) {
        if (safePositive) return makeSrc(kD3DSPR_CONST, 0u, randSwz(), 0u);
        const u32 r = rng() % 6u;
        if (r < 2u) return makeSrc(kD3DSPR_CONST, r, randSwz(), randSafeSrcMod());
        if (r == 2u) return makeSrc(kD3DSPR_CONST, 4u + (rng() % 2u), randSwz(), randSafeSrcMod());
        if (r == 3u) return makeSrc(kD3DSPR_INPUT, 0u, randSwz(), randSafeSrcMod());
        return makeSrc(kD3DSPR_TEMP, rng() % 3u, randSwz(), randSafeSrcMod());
      };
      const bool unary =
          (op == kD3DSIO_MOV || op == kD3DSIO_FRC || op == kD3DSIO_ABS || op == kD3DSIO_SGN ||
           op == kD3DSIO_RCP || op == kD3DSIO_RSQ || op == kD3DSIO_SINCOS);
      const bool ternary = (op == kD3DSIO_MAD || op == kD3DSIO_DP2ADD || op == kD3DSIO_LRP ||
                            op == kD3DSIO_CMP || op == kD3DSIO_CND);
      const u32 opCount = unary ? 2u : (ternary ? 4u : 3u);
      words.push_back(makeInst(op, opCount));
      words.push_back(makeDst(kD3DSPR_TEMP, dstReg, dstMask, destMod));
      words.push_back(pickSrc(op == kD3DSIO_RCP || op == kD3DSIO_RSQ));
      if (!unary) words.push_back(pickSrc(false));
      if (ternary) words.push_back(pickSrc(false));
    }

    // Exercise nested/structured IF/ELSE/ENDIF on every 3rd shader.
    if ((iter % 3u) == 0u) {
      const u32 cmpMode = 1u + (rng() % 6u);
      words.push_back(makeInst(kD3DSIO_IFC, 2u, cmpMode));
      words.push_back(makeSrc(kD3DSPR_INPUT, 0u, randSwz()));
      words.push_back(makeSrc(kD3DSPR_CONST, 4u, randSwz()));
      words.push_back(makeInst(kD3DSIO_ADD, 3u));
      words.push_back(makeDst(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrc(kD3DSPR_CONST, 1u));
      if ((iter % 6u) == 0u) {
        words.push_back(makeInst(kD3DSIO_ELSE, 0u));
        words.push_back(makeInst(kD3DSIO_MUL, 3u));
        words.push_back(makeDst(kD3DSPR_TEMP, 0u));
        words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
        words.push_back(makeSrc(kD3DSPR_CONST, 2u));
      }
      words.push_back(makeInst(kD3DSIO_ENDIF, 0u));
    }

    // Duplicate pure expression for CSE testing.
    words.push_back(makeInst(kD3DSIO_ADD, 3u));
    words.push_back(makeDst(kD3DSPR_TEMP, 1u));
    words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
    words.push_back(makeSrc(kD3DSPR_CONST, 4u));
    words.push_back(makeInst(kD3DSIO_ADD, 3u));
    words.push_back(makeDst(kD3DSPR_TEMP, 2u));
    words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
    words.push_back(makeSrc(kD3DSPR_CONST, 4u));
    words.push_back(makeInst(kD3DSIO_ADD, 3u));
    words.push_back(makeDst(kD3DSPR_TEMP, 0u));
    words.push_back(makeSrc(kD3DSPR_TEMP, 1u));
    words.push_back(makeSrc(kD3DSPR_TEMP, 2u));

    words.push_back(makeInst(kD3DSIO_MOV, 2u));
    words.push_back(makeDst(isVs ? kD3DSPR_RASTOUT : kD3DSPR_COLOROUT, 0u));
    words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
    words.push_back(makeInst(kD3DSIO_END, 0u));

    const auto shaderRef = makeShaderRef(0x910000ull + iter, words);
    const auto decoded =
        dxmt9::translator::test::decodeD3DBytecodeForTest(shaderRef, isVs, DrawDesc{});
    check(!decoded.instructions.empty(), "random shader failed decode");

    IrModule irPre = lowerD3dbcToSsaIr(decoded);
    const auto vrPre = verifyIr(irPre);
    check(vrPre.has_value(),
          "pre-opt SSA IR failed verifyIr: " + (vrPre ? "" : vrPre.error().message));

    IrModule irOpt = irPre;
    const auto stats = optimizeSsaIr(irOpt);
    totalStats.foldedConstants += stats.foldedConstants;
    totalStats.simplifiedAlgebra += stats.simplifiedAlgebra;
    totalStats.cseEliminated += stats.cseEliminated;
    totalStats.deadBranchesFolded += stats.deadBranchesFolded;
    totalStats.dceEliminated += stats.dceEliminated;

    const auto vrOpt = verifyIr(irOpt);
    check(vrOpt.has_value(),
          "post-opt SSA IR failed verifyIr: " + (vrOpt ? "" : vrOpt.error().message));

    // Determinism check for MSL emission.
    const std::string mslA = emitSsaIrToMsl(irOpt);
    const std::string mslB = emitSsaIrToMsl(irOpt);
    check(mslA == mslB && !mslA.empty(), "SSA->MSL emit must be deterministic and non-empty");
    check(mslA.find("// invalid SSA IR") == std::string::npos, "MSL emit failed verification");

    for (u32 trial = 0; trial < 3u; ++trial) {
      LegacyVmState init{};
      init.inputs[0u] = {randFloat(-1.5f, 1.5f), randFloat(-1.5f, 1.5f), randFloat(-1.5f, 1.5f),
                         randFloat(-1.5f, 1.5f)};
      init.constFloats[4u] = {randFloat(-1.0f, 1.0f), randFloat(-1.0f, 1.0f),
                              randFloat(-1.0f, 1.0f), randFloat(-1.0f, 1.0f)};
      init.constFloats[5u] = {randFloat(-1.0f, 1.0f), randFloat(-1.0f, 1.0f),
                              randFloat(-1.0f, 1.0f), randFloat(-1.0f, 1.0f)};

      const auto legacyOut = runLegacyVm(decoded, init);
      const auto ssaPreOut = runSsaIrVm(irPre, init.inputs, init.constFloats);
      const auto ssaOptOut = runSsaIrVm(irOpt, init.inputs, init.constFloats);

      const auto outKind = isVs ? D3DRegisterKind::RastOut : D3DRegisterKind::ColorOut;
      const auto legIt = legacyOut.regs.find({outKind, 0u});
      check(legIt != legacyOut.regs.end(), "legacy output missing");
      check(ssaPreOut.outputs.count(0u) == 1u && ssaOptOut.outputs.count(0u) == 1u,
            "SSA VM output missing");

      const auto& l = legIt->second;
      const auto& p = ssaPreOut.outputs.at(0u);
      const auto& o = ssaOptOut.outputs.at(0u);
      for (u32 c = 0; c < 4u; ++c) {
        if (std::isfinite(l[c])) {
          check(std::isfinite(p[c]) && std::isfinite(o[c]), "SSA VM produced non-finite value");
          check(std::fabs(l[c] - p[c]) <= 1e-4f, "pre-opt SSA IR diverged from legacy D3DBC VM");
          check(std::fabs(p[c] - o[c]) <= 1e-4f, "post-opt SSA IR diverged from pre-opt SSA IR");
        }
      }
    }
  }
  check(totalStats.foldedConstants > 0u, "expected constant folding in SSA optimizer");
  check(totalStats.cseEliminated > 0u, "expected CSE eliminations in SSA optimizer");
  check(totalStats.dceEliminated > 0u, "expected DCE eliminations in SSA optimizer");
}

void testPs30FogAndTexcoordLocationNoCollision() {
  // Reproduces SFIV ps_3_0 pattern where v4=TEXCOORD3 (locn5) and v5=FOG previously
  // both received locationIndex 5, producing invalid duplicated [[user(locn5)]] in MSL.
  std::vector<u32> words = {
      makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_DCL, 2u),  makeDcl(10u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),      makeInst(kD3DSIO_DCL, 2u),  makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 1u),      makeInst(kD3DSIO_DCL, 2u),  makeDcl(5u, 1u),
      makeDst(kD3DSPR_INPUT, 2u),      makeInst(kD3DSIO_DCL, 2u),  makeDcl(5u, 2u),
      makeDst(kD3DSPR_INPUT, 3u),      makeInst(kD3DSIO_DCL, 2u),  makeDcl(5u, 3u),
      makeDst(kD3DSPR_INPUT, 4u),      makeInst(kD3DSIO_DCL, 2u),  makeDcl(11u, 0u),
      makeDst(kD3DSPR_INPUT, 5u),      makeInst(kD3DSIO_ADD, 3u),  makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),      makeSrc(kD3DSPR_INPUT, 4u), makeInst(kD3DSIO_ADD, 3u),
      makeDst(kD3DSPR_COLOROUT, 0u),   makeSrc(kD3DSPR_TEMP, 0u),  makeSrc(kD3DSPR_INPUT, 5u),
      makeInst(kD3DSIO_END, 0u),
  };
  const ShaderIR decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0x9100u, words), false, DrawDesc{});
  IrModule ir = lowerD3dbcToSsaIr(decoded);
  optimizeSsaIr(ir);
  const VerifyResult vr = verifyIr(ir);
  check(vr.has_value(),
        "SFIV fog+texcoord ps_3_0 IR must verify: " + (vr ? "" : vr.error().message));

  std::set<u32> locs;
  bool sawFogAt10 = false;
  for (const auto& in : ir.inputs) {
    check(locs.insert(in.locationIndex).second, "duplicate locationIndex in PS inputs");
    if (in.semantic == InputSemantic::Fog && in.locationIndex == 10u) {
      sawFogAt10 = true;
    }
  }
  check(sawFogAt10, "expected ps_3_0 Fog input to map to canonical locn10");
  const std::string msl = emitSsaIrToMsl(ir);
  const auto p5 = msl.find("[[user(locn5)]]");
  check(p5 != std::string::npos && msl.find("[[user(locn5)]]", p5 + 1u) == std::string::npos,
        "[[user(locn5)]] must appear exactly once in emitted MSL");
  check(msl.find("[[user(locn10)]]") != std::string::npos, "expected [[user(locn10)]] in MSL");
}

void testCseAndDeadBranchKeepIfNodeCondValid() {
  // Reproduces SFIV ps_3_0 pattern where two identical IFC conditions trigger CSE on
  // CondBranch::cond while DCE + compactInstructions previously left IfNode::cond as kInvalidId.
  std::vector<u32> words = {
      makeVersionToken(false, 3u, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      makeDcl(5u, 0u),
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_IFC, 2u, 2u),
      makeSrc(kD3DSPR_INPUT, 0u, 0x00u),
      makeSrc(kD3DSPR_CONST, 0u, 0x00u),
      makeInst(kD3DSIO_ADD, 3u),
      makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_CONST, 1u),
      makeInst(kD3DSIO_ENDIF, 0u),
      makeInst(kD3DSIO_IFC, 2u, 2u),
      makeSrc(kD3DSPR_INPUT, 0u, 0x00u),
      makeSrc(kD3DSPR_CONST, 0u, 0x00u),
      makeInst(kD3DSIO_MUL, 3u),
      makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_CONST, 2u),
      makeInst(kD3DSIO_ENDIF, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_COLOROUT, 0u),
      makeSrc(kD3DSPR_TEMP, 0u),
      makeInst(kD3DSIO_END, 0u),
  };
  const ShaderIR decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0x9200u, words), false, DrawDesc{});
  IrModule ir = lowerD3dbcToSsaIr(decoded);
  optimizeSsaIr(ir);
  const VerifyResult vr = verifyIr(ir);
  check(vr.has_value(), "duplicate-IFC CSE IR must verify: " + (vr ? "" : vr.error().message));
  const std::string msl = emitSsaIrToMsl(ir);
  check(msl.find("v4294967295") == std::string::npos,
        "emitted MSL must never reference kInvalidId (v4294967295)");

  // Mutate IfNode::cond to invalid and assert verifyIr rejects it.
  if (!ir.structuredBody.empty()) {
    for (auto& node : ir.structuredBody) {
      if (auto* ifn = std::get_if<IfNode>(&node)) {
        ifn->cond = ValueId{};
        check(!verifyIr(ir).has_value(), "verifyIr must reject stale/invalid IfNode::cond");
        break;
      }
    }
  }
}

void testFmaFusionMulAdd() {
  // Single-use `mul r0, c0, c1; add oC0, r0, c2` must fuse to TernaryKind::Mad (fma).
  const std::vector<u32> words = {
      0xffff0200u,
      makeInst(kD3DSIO_MUL, 3u),
      makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_CONST, 0u),
      makeSrc(kD3DSPR_CONST, 1u),
      makeInst(kD3DSIO_ADD, 3u),
      makeDst(kD3DSPR_COLOROUT, 0u),
      makeSrc(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_CONST, 2u),
      makeInst(kD3DSIO_END, 0u),
  };
  const ShaderIR decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0x9201u, words), false, DrawDesc{});
  IrModule ir = lowerD3dbcToSsaIr(decoded);
  optimizeSsaIr(ir);
  const VerifyResult vr = verifyIr(ir);
  check(vr.has_value(), "FMA-fused IR must verify: " + (vr ? "" : vr.error().message));
  bool foundMad = false;
  bool foundMul = false;
  for (const auto& inst : ir.instructions) {
    if (inst.dead) continue;
    if (const auto* t = std::get_if<TernaryOp>(&inst.payload)) {
      if (t->op == TernaryKind::Mad) foundMad = true;
    } else if (const auto* b = std::get_if<BinaryOp>(&inst.payload)) {
      if (b->op == BinaryKind::Mul) foundMul = true;
    }
  }
  check(foundMad && !foundMul, "single-use Mul+Add must fuse into TernaryKind::Mad and DCE Mul");
}

void testShadowCompareCoordZPreservedThroughOptimizeIr() {
  // Regression test: X-Ray HWDST/PCF shaders compute light-space shadow coords
  // `PS = mul(m_shadow, _P)` (4x dp4 into r0.x, r0.y, r0.z, r0.w) and feed `r0`
  // to 2D `texldp` (accum_sun_near) or `texldl` (accum_volumetric_sun).
  // `optimizeSsaIr` (demanded-lane DCE) runs before draw-time ABI lowering and
  // MUST keep the `dp4 r0.z` computation live so `.z` (shadow-compare ref) is
  // never stripped.
  auto checkPreservesDp4Z = [](u32 sampleOp, u32 sampleControls, std::uint64_t hash,
                               std::string_view label) {
    const std::vector<u32> words = {
        0xffff0300u,  // ps_3_0
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, /*texSampler=*/true),
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u, /*texSampler=*/false),  // TEXCOORD0
        makeDst(kD3DSPR_INPUT, 0u),
        // dp4 r0.x, v0, c0
        makeInst(kD3DSIO_DP4, 3u),
        makeDst(kD3DSPR_TEMP, 0u, 0x1u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_CONST, 0u),
        // dp4 r0.y, v0, c1
        makeInst(kD3DSIO_DP4, 3u),
        makeDst(kD3DSPR_TEMP, 0u, 0x2u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_CONST, 1u),
        // dp4 r0.z, v0, c2  <-- shadow-compare reference depth!
        makeInst(kD3DSIO_DP4, 3u),
        makeDst(kD3DSPR_TEMP, 0u, 0x4u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_CONST, 2u),
        // dp4 r0.w, v0, c3
        makeInst(kD3DSIO_DP4, 3u),
        makeDst(kD3DSPR_TEMP, 0u, 0x8u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_CONST, 3u),
        // texldp / texldl oC0, r0, s0
        makeInst(sampleOp, 3u, sampleControls),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    const ShaderIR decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(hash, words), false, DrawDesc{});
    IrModule ir = lowerD3dbcToSsaIr(decoded);
    optimizeSsaIr(ir);
    const VerifyResult vr = verifyIr(ir);
    check(vr.has_value(), std::string(label) + ": optimized IR must verify");
    bool foundConst2Load = false;
    u32 liveDp4Count = 0u;
    for (const auto& inst : ir.instructions) {
      if (inst.dead) continue;
      if (const auto* lc = std::get_if<LoadConstFloat>(&inst.payload)) {
        if (lc->index == 2u) foundConst2Load = true;
      } else if (const auto* bin = std::get_if<BinaryOp>(&inst.payload)) {
        if (bin->op == BinaryKind::Dp4) ++liveDp4Count;
      }
    }
    check(foundConst2Load, std::string(label) + ": c2 (shadow depth row) must remain live");
    check(liveDp4Count >= 3u,
          std::string(label) + ": dp4 for .z must not be stripped by demanded-lane DCE");
  };

  checkPreservesDp4Z(kD3DSIO_TEX, kD3DSI_TEXLD_PROJECT, 0x9202u, "ps_3_0 texldp shadow ref");
  checkPreservesDp4Z(kD3DSIO_TEXLDL, 0u, 0x9203u, "ps_3_0 texldl shadow ref");

  // Regression test: Pass 2C (splat / uniform-lane reduction) on pre-ABI pixel shaders
  // must preserve SampleTex coordinate `.z` (shadow-compare ref) even when `.x == .y`.
  {
    IrModule m;
    m.stage = D3DShaderStage::Pixel;
    m.major = 3u;
    m.minor = 0u;
    m.hash = 0x9204u;
    m.inputs.push_back(
        InputDecl{InputId{0u}, 0u, 0u, InputSemantic::Texcoord, 0u, 0u, false, ValueType::f32Ty(4u)});
    m.inputs.push_back(
        InputDecl{InputId{1u}, 1u, 1u, InputSemantic::Texcoord, 1u, 0u, false, ValueType::f32Ty(4u)});
    m.outputs.push_back(
        OutputDecl{OutputId{0u}, 0u, 0u, OutputSemantic::Color, 0u, 0u, ValueType::f32Ty(4u)});
    m.samplers.push_back(SamplerDecl{SamplerId{0u}, 0u, TextureType::TwoD});
    // 0: v0 (uv), 1: v1 (shadow ref in .z), 2: v0.xxxx, 3: v1.zzzz,
    // 4: wmm(v2, v3, mask=0x4) => (.x = v0.x, .y = v0.x, .z = v1.z, .w = v0.x)
    // 5: add(v4, v4) => Pass 2C sees .x == .y, must NOT splat away .z!
    // 6: sampleTex(s0, v5), 7: storeOutput(o0, v6)
    m.instructions.push_back(IrInstruction{ValueId{0u}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, LoadInput{InputId{0u}}});
    m.instructions.push_back(IrInstruction{ValueId{1u}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, LoadInput{InputId{1u}}});
    m.instructions.push_back(
        IrInstruction{ValueId{2u}, ValueType::f32Ty(4u), PrecisionHint::Full, false,
                      Swizzle{ValueId{0u}, {0u, 0u, 0u, 0u}, 4u}});
    m.instructions.push_back(
        IrInstruction{ValueId{3u}, ValueType::f32Ty(4u), PrecisionHint::Full, false,
                      Swizzle{ValueId{1u}, {2u, 2u, 2u, 2u}, 4u}});
    m.instructions.push_back(
        IrInstruction{ValueId{4u}, ValueType::f32Ty(4u), PrecisionHint::Full, false,
                      WriteMaskMerge{ValueId{2u}, ValueId{3u}, 0x4u}});
    m.instructions.push_back(
        IrInstruction{ValueId{5u}, ValueType::f32Ty(4u), PrecisionHint::Full, false,
                      BinaryOp{BinaryKind::Add, ValueId{4u}, ValueId{4u}}});
    m.instructions.push_back(IrInstruction{ValueId{6u}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false,
                                           SampleTex{SamplerId{0u}, SampleKind::Plain,
                                                     ValueId{5u}, std::nullopt, std::nullopt,
                                                     std::nullopt, false, false}});
    m.instructions.push_back(IrInstruction{ValueId{}, ValueType::voidTy(), PrecisionHint::Full,
                                           false, StoreOutput{OutputId{0u}, ValueId{6u}}});
    m.blocks.push_back(
        BasicBlock{BlockId{0u}, "entry", {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u}, Return{}});
    check(verifyIr(m).has_value(), "pre-ABI pass 2C shadow-z IR must verify before opt");
    optimizeSsaIr(m);
    check(verifyIr(m).has_value(), "pre-ABI pass 2C shadow-z IR must verify after opt");

    auto tracesToInput = [&](auto&& self, ValueId vid, u32 lane, u32 depth = 0u) -> std::pair<u32, u32> {
      if (depth > 16u || !vid.valid() || vid.id >= m.instructions.size()) return {99u, 99u};
      const auto& inst = m.instructions[vid.id];
      if (const auto* li = std::get_if<LoadInput>(&inst.payload)) return {li->input.id, lane};
      if (const auto* sw = std::get_if<Swizzle>(&inst.payload)) {
        const u32 srcLane = sw->lanes[lane];
        return self(self, sw->src, srcLane, depth + 1u);
      }
      if (const auto* ex = std::get_if<ExtractLane>(&inst.payload)) {
        return self(self, ex->src, ex->lane, depth + 1u);
      }
      if (const auto* cv = std::get_if<ConstructVec>(&inst.payload)) {
        return self(self, cv->elems[lane], 0u, depth + 1u);
      }
      if (const auto* wm = std::get_if<WriteMaskMerge>(&inst.payload)) {
        return self(self, ((wm->mask & (1u << lane)) != 0u) ? wm->value : wm->base, lane,
                    depth + 1u);
      }
      if (const auto* bin = std::get_if<BinaryOp>(&inst.payload)) {
        return self(self, bin->lhs, (m.instructions[bin->lhs.id].type.lanes == 1u) ? 0u : lane,
                    depth + 1u);
      }
      return {99u, 99u};
    };

    bool sawSample = false;
    for (const auto& inst : m.instructions) {
      if (inst.dead) continue;
      if (const auto* smp = std::get_if<SampleTex>(&inst.payload)) {
        sawSample = true;
        const auto xSrc = tracesToInput(tracesToInput, smp->coord, 0u);
        const auto ySrc = tracesToInput(tracesToInput, smp->coord, 1u);
        const auto zSrc = tracesToInput(tracesToInput, smp->coord, 2u);
        check(xSrc.first == 0u && xSrc.second == 0u,
              "pre-ABI pass 2C shadow-z: coord.x must trace to v0.x");
        check(ySrc.first == 0u && ySrc.second == 0u,
              "pre-ABI pass 2C shadow-z: coord.y must trace to v0.x");
        check(zSrc.first == 1u && zSrc.second == 2u,
              "pre-ABI pass 2C shadow-z: coord.z must trace to v1.z (not splatted from .x/.y)");
      }
    }
    check(sawSample, "pre-ABI pass 2C shadow-z: SampleTex must remain live");
  }
}

void testOptSemanticsSoundnessGuards() {
  // 1) R-VERIF-28.2: Sqrt/Rsq lower bound must NOT claim >= 0.0f for potentially negative inputs.
  {
    IrModule m;
    m.stage = D3DShaderStage::Pixel;
    m.inputs.push_back(
        InputDecl{InputId{0}, 0, 0, InputSemantic::Texcoord, 0, 0, false, ValueType::f32Ty(4u)});
    m.outputs.push_back(
        OutputDecl{OutputId{0}, 0, 0, OutputSemantic::Color, 0, 0, ValueType::f32Ty(4u)});
    m.blocks.push_back(BasicBlock{BlockId{0}, "entry", {0u, 1u, 2u, 3u, 4u}, Return{}});
    m.instructions.push_back(IrInstruction{ValueId{0}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, LoadInput{InputId{0}}});
    m.instructions.push_back(IrInstruction{ValueId{1}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, UnaryOp{UnaryKind::Sqrt, ValueId{0}}});
    m.instructions.push_back(IrInstruction{ValueId{2}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, UnaryOp{UnaryKind::Abs, ValueId{0}}});
    m.instructions.push_back(IrInstruction{ValueId{3}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, UnaryOp{UnaryKind::Sqrt, ValueId{2}}});
    m.instructions.push_back(IrInstruction{ValueId{}, ValueType::voidTy(), PrecisionHint::Full,
                                           false, StoreOutput{OutputId{0}, ValueId{1}}});
    check(!isProvenLowerBoundAtLeast(m, ValueId{1}, 0xfu, 0.0f),
          "sqrt(unknown) must NOT be certified >= 0.0f");
    check(isProvenLowerBoundAtLeast(m, ValueId{3}, 0xfu, 0.0f),
          "sqrt(abs(x)) MUST be certified >= 0.0f");
  }

  // 2) R-VERIF-28.3: Pow(x, 2) must NOT strength-reduce when x may be negative,
  //    but Pow(abs(x), 2) MUST strength-reduce to Mul(abs(x), abs(x)).
  {
    auto buildPowMod = [](bool wrapAbs) {
      IrModule m;
      m.stage = D3DShaderStage::Pixel;
      m.inputs.push_back(
          InputDecl{InputId{0}, 0, 0, InputSemantic::Texcoord, 0, 0, false, ValueType::f32Ty(4u)});
      m.outputs.push_back(
          OutputDecl{OutputId{0}, 0, 0, OutputSemantic::Color, 0, 0, ValueType::f32Ty(4u)});
      std::vector<u32> ids;
      m.instructions.push_back(IrInstruction{ValueId{0}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                             false, LoadInput{InputId{0}}});
      ids.push_back(0u);
      ValueId base{0u};
      if (wrapAbs) {
        const u32 absId = static_cast<u32>(m.instructions.size());
        m.instructions.push_back(IrInstruction{ValueId{absId}, ValueType::f32Ty(4u),
                                               PrecisionHint::Full, false,
                                               UnaryOp{UnaryKind::Abs, ValueId{0}}});
        ids.push_back(absId);
        base = ValueId{absId};
      }
      const u32 twoId = static_cast<u32>(m.instructions.size());
      m.instructions.push_back(IrInstruction{ValueId{twoId}, ValueType::f32Ty(4u),
                                             PrecisionHint::Full, false,
                                             ConstFloat4{{2.0f, 2.0f, 2.0f, 2.0f}}});
      ids.push_back(twoId);
      const u32 powId = static_cast<u32>(m.instructions.size());
      m.instructions.push_back(IrInstruction{ValueId{powId}, ValueType::f32Ty(4u),
                                             PrecisionHint::Full, false,
                                             BinaryOp{BinaryKind::Pow, base, ValueId{twoId}}});
      ids.push_back(powId);
      const u32 storeId = static_cast<u32>(m.instructions.size());
      m.instructions.push_back(IrInstruction{ValueId{}, ValueType::voidTy(), PrecisionHint::Full,
                                             false, StoreOutput{OutputId{0}, ValueId{powId}}});
      ids.push_back(storeId);
      m.blocks.push_back(BasicBlock{BlockId{0}, "entry", std::move(ids), Return{}});
      return m;
    };

    IrModule unguarded = buildPowMod(false);
    optimizeSsaIr(unguarded);
    check(verifyIr(unguarded).has_value(), "unguarded pow module verifies");
    bool hasPow = false;
    for (const auto& inst : unguarded.instructions) {
      if (inst.dead) continue;
      if (const auto* bin = std::get_if<BinaryOp>(&inst.payload);
          bin && bin->op == BinaryKind::Pow) {
        hasPow = true;
      }
    }
    check(hasPow, "Pow(unknown, 2) must NOT be strength-reduced to Mul");

    IrModule guarded = buildPowMod(true);
    optimizeSsaIr(guarded);
    check(verifyIr(guarded).has_value(), "guarded pow module verifies");
    bool guardedHasPow = false;
    bool guardedHasMul = false;
    for (const auto& inst : guarded.instructions) {
      if (inst.dead) continue;
      if (const auto* bin = std::get_if<BinaryOp>(&inst.payload)) {
        if (bin->op == BinaryKind::Pow) guardedHasPow = true;
        if (bin->op == BinaryKind::Mul) guardedHasMul = true;
      }
    }
    check(!guardedHasPow && guardedHasMul, "Pow(abs(x), 2) MUST strength-reduce to Mul");
  }

  // 3) R-VERIF-28.1: WriteMaskMerge shadowing drops inner shadowed write cleanly.
  {
    IrModule m;
    m.stage = D3DShaderStage::Pixel;
    m.inputs.push_back(
        InputDecl{InputId{0}, 0, 0, InputSemantic::Texcoord, 0, 0, false, ValueType::f32Ty(4u)});
    m.inputs.push_back(
        InputDecl{InputId{1}, 1, 1, InputSemantic::Texcoord, 1, 0, false, ValueType::f32Ty(4u)});
    m.inputs.push_back(
        InputDecl{InputId{2}, 2, 2, InputSemantic::Texcoord, 2, 0, false, ValueType::f32Ty(4u)});
    m.outputs.push_back(
        OutputDecl{OutputId{0}, 0, 0, OutputSemantic::Color, 0, 0, ValueType::f32Ty(4u)});
    m.blocks.push_back(BasicBlock{BlockId{0}, "entry", {0u, 1u, 2u, 3u, 4u, 5u}, Return{}});
    m.instructions.push_back(IrInstruction{ValueId{0}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, LoadInput{InputId{0}}});
    m.instructions.push_back(IrInstruction{ValueId{1}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, LoadInput{InputId{1}}});
    m.instructions.push_back(IrInstruction{ValueId{2}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, LoadInput{InputId{2}}});
    // inner: WMM(in0, in1, 0x3) — completely shadowed by outer mask 0x7!
    m.instructions.push_back(IrInstruction{ValueId{3}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, WriteMaskMerge{ValueId{0}, ValueId{1}, 0x3u}});
    m.instructions.push_back(IrInstruction{ValueId{4}, ValueType::f32Ty(4u), PrecisionHint::Full,
                                           false, WriteMaskMerge{ValueId{3}, ValueId{2}, 0x7u}});
    m.instructions.push_back(IrInstruction{ValueId{}, ValueType::voidTy(), PrecisionHint::Full,
                                           false, StoreOutput{OutputId{0}, ValueId{4}}});
    optimizeSsaIr(m);
    check(verifyIr(m).has_value(), "shadowed WriteMaskMerge module verifies");
    u32 liveWmm = 0u;
    for (const auto& inst : m.instructions) {
      if (!inst.dead && std::holds_alternative<WriteMaskMerge>(inst.payload)) {
        ++liveWmm;
      }
    }
    check(liveWmm == 1u, "shadowed inner WriteMaskMerge must be eliminated");
    const auto vm = runSsaIrVm(m,
                               {{0u, {1.0f, 2.0f, 3.0f, 4.0f}},
                                {1u, {10.0f, 20.0f, 30.0f, 40.0f}},
                                {2u, {100.0f, 200.0f, 300.0f, 400.0f}}},
                               {});
    const auto& out = vm.outputs.at(0u);
    check(out[0] == 100.0f && out[1] == 200.0f && out[2] == 300.0f && out[3] == 4.0f,
          "shadowed WriteMaskMerge preserves exact output lanes");
  }
}

void testShaderAluAndAddressRoundParity() {
  // 1) vs_1_1 `mov a0.x, c7.x` MUST lower with UnaryKind::Floor (Wine visual.c:test_mova),
  //    whereas vs_2_0 `mova a0.x, c7.x` MUST lower with UnaryKind::Round.
  auto makeAddrShader = [](u32 major, u32 op) {
    std::vector<u32> words = {
        makeVersionToken(true, major, major == 1u ? 1u : 0u),
        makeInst(op, 2u),
        makeDst(kD3DSPR_ADDR, 0u, 0x1u),
        makeSrc(kD3DSPR_CONST, 7u, 0x00u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_RASTOUT, 0u),
        makeSrc(kD3DSPR_CONST, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    return words;
  };
  {
    const auto decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9410u, makeAddrShader(1u, kD3DSIO_MOV)), true, DrawDesc{});
    const IrModule ir = lowerD3dbcToSsaIr(decoded);
    check(verifyIr(ir).has_value(), "vs_1_1 mov a0 IR must verify");
    bool sawFloor = false;
    bool sawRound = false;
    for (const auto& inst : ir.instructions) {
      if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
        if (u->op == UnaryKind::Floor) sawFloor = true;
        if (u->op == UnaryKind::Round) sawRound = true;
      }
    }
    check(sawFloor && !sawRound, "vs_1_1 mov a0 must emit UnaryKind::Floor, not Round");
  }
  {
    const auto decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9411u, makeAddrShader(2u, kD3DSIO_MOVA)), true, DrawDesc{});
    const IrModule ir = lowerD3dbcToSsaIr(decoded);
    check(verifyIr(ir).has_value(), "vs_2_0 mova a0 IR must verify");
    bool sawFloor = false;
    bool sawRound = false;
    for (const auto& inst : ir.instructions) {
      if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
        if (u->op == UnaryKind::Floor) sawFloor = true;
        if (u->op == UnaryKind::Round) sawRound = true;
      }
    }
    check(sawRound && !sawFloor, "vs_2_0 mova a0 must emit UnaryKind::Round, not Floor");
  }

  // 2) SSA MSL emitter must emit D3D9 FLT_MAX-clamped RCP, NaN-safe SGN, and POW(x, 0)=1 guard.
  {
    const std::vector<u32> words = {
        makeVersionToken(false, 3u, 0u), makeInst(kD3DSIO_RCP, 2u),  makeDst(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_CONST, 0u),      makeInst(kD3DSIO_SGN, 2u),  makeDst(kD3DSPR_TEMP, 1u),
        makeSrc(kD3DSPR_CONST, 1u),      makeInst(kD3DSIO_POW, 3u),  makeDst(kD3DSPR_TEMP, 2u),
        makeSrc(kD3DSPR_TEMP, 0u),       makeSrc(kD3DSPR_CONST, 2u), makeInst(kD3DSIO_ADD, 3u),
        makeDst(kD3DSPR_COLOROUT, 0u),   makeSrc(kD3DSPR_TEMP, 1u),  makeSrc(kD3DSPR_TEMP, 2u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9412u, words), false, DrawDesc{});
    const IrModule ir = lowerD3dbcToSsaIr(decoded);
    check(verifyIr(ir).has_value(), "F-SHADER-1 ALU parity shader IR must verify");
    const std::string msl = emitSsaIrToMsl(ir);
    check(msl.find("3.402823466e+38f") != std::string::npos,
          "SSA MSL RCP must clamp to +-FLT_MAX and guard zero");
    check(msl.find("sign(") == std::string::npos,
          "SSA MSL SGN must use NaN-safe ordered select, not raw sign()");
    check(msl.find("select(pow(") != std::string::npos,
          "SSA MSL POW must guard exp == 0.0f -> 1.0f");
  }
}

void testPs30RelativeInputReadLowersToSelectChain() {
  // FFXIV ARR regression: ps_3_0 loop indexing v0[aL] must lower to a valid
  // pure-SSA select chain over declared inputs (and verify/emit cleanly).
  constexpr u32 kRelBit = 1u << 13;
  const u32 dclTex0 = 5u;  // D3DDECLUSAGE_TEXCOORD = 5, index 0
  const u32 dclTex1 = 5u | (1u << 16);
  const std::vector<u32> words = {
      makeVersionToken(false, 3u, 0u),
      makeInst(kD3DSIO_DEFI, 5u),
      makeDst(kD3DSPR_CONSTINT, 0u),
      2u,
      0u,
      1u,
      0u,
      makeInst(kD3DSIO_DCL, 2u),
      dclTex0,
      makeDst(kD3DSPR_INPUT, 0u),
      makeInst(kD3DSIO_DCL, 2u),
      dclTex1,
      makeDst(kD3DSPR_INPUT, 1u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_CONST, 0u),
      makeInst(kD3DSIO_LOOP, 2u),
      makeSrc(kD3DSPR_LOOP, 0u),
      makeSrc(kD3DSPR_CONSTINT, 0u),
      // add r0, r0, v0[aL]
      makeInst(kD3DSIO_ADD, 4u),
      makeDst(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_TEMP, 0u),
      makeSrc(kD3DSPR_INPUT, 0u) | kRelBit,
      makeSrc(kD3DSPR_LOOP, 0u),
      makeInst(kD3DSIO_ENDLOOP, 0u),
      makeInst(kD3DSIO_MOV, 2u),
      makeDst(kD3DSPR_COLOROUT, 0u),
      makeSrc(kD3DSPR_TEMP, 0u),
      makeInst(kD3DSIO_END, 0u),
  };
  const auto decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0x9413u, words), false, DrawDesc{});
  const IrModule ir = lowerD3dbcToSsaIr(decoded);
  check(!ir.hasUnsupportedLowering,
        "ps_3_0 relative input read v0[aL] must not fail lowering: " + ir.diagnostic);
  check(verifyIr(ir).has_value(), "ps_3_0 relative input read IR must verify");
  const std::string msl = emitSsaIrToMsl(ir);
  check(msl.find("select(") != std::string::npos,
        "ps_3_0 relative input read must emit pure-SSA select chain");
}

void testVs11DclZeroInstLenAndImplicitRelAddr() {
  // 3DMark03 GT1 regression: vs_1_1 DCL tokens have D3DSI_INSTLENGTH=0
  // (0x0000001f) and vs_1_1 relative addressing (c[a0.x + N]) has NO extra
  // relative-address DWORD in the token stream.
  constexpr u32 kRelBit = 1u << 13;
  const std::vector<u32> words = {
      makeVersionToken(true, 1u, 1u),
      // dcl_position v0 (instLen=0)
      kD3DSIO_DCL,
      0x80000000u,
      makeDst(kD3DSPR_INPUT, 0u),
      // mov a0.x, v0 (instLen=0)
      kD3DSIO_MOV,
      makeDst(kD3DSPR_ADDR, 0u, 0x1u),
      makeSrc(kD3DSPR_INPUT, 0u),
      // mov oPos, c4[a0.x] (instLen=0, NO extra rel-addr DWORD!)
      kD3DSIO_MOV,
      makeDst(kD3DSPR_RASTOUT, 0u),
      makeSrc(kD3DSPR_CONST, 4u) | kRelBit,
      kD3DSIO_END,
  };
  const auto decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0x9414u, words), true, DrawDesc{});
  check(decoded.instructions.size() == 3u,
        "vs_1_1 DCL (instLen=0) + implicit a0.x rel-addr must decode all 3 instructions");
  check(decoded.instructions[2].relAddrTokens.size() == 2u &&
            decoded.instructions[2].relAddrTokens[1] != 0u,
        "vs_1_1 implicit rel-addr must synthesize canonical a0.x token");
  const IrModule ir = lowerD3dbcToSsaIr(decoded);
  check(!ir.hasUnsupportedLowering,
        "vs_1_1 DCL + implicit rel-addr must lower cleanly: " + ir.diagnostic);
  check(verifyIr(ir).has_value(), "vs_1_1 DCL + implicit rel-addr IR must verify");
}

void testVs11ExppFourComponentDecomposition() {
  // 3DMark03 GT4 Mother Nature regression: vs_1_1 EXPP must emit
  // (2^floor(s), s - floor(s), 2^s, 1.0) so shaders reading .y for frac(s)
  // compute the fractional part rather than exp2(s).
  const auto makeSplatSwizzle = [](u32 ch) -> u32 {
    return (ch | (ch << 2u) | (ch << 4u) | (ch << 6u)) << 16u;
  };
  const std::vector<u32> words = {
      makeVersionToken(true, 1u, 1u),
      kD3DSIO_DCL,
      0x80000000u,
      makeDst(kD3DSPR_INPUT, 0u),
      // expp oPos, v0.xxxx  (instLen=0)
      kD3DSIO_EXPP,
      makeDst(kD3DSPR_RASTOUT, 0u, 0xfu),
      makeSrc(kD3DSPR_INPUT, 0u) | makeSplatSwizzle(0u),
      kD3DSIO_END,
  };
  const auto decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
      makeShaderRef(0x9415u, words), true, DrawDesc{});
  const IrModule ir = lowerD3dbcToSsaIr(decoded);
  check(!ir.hasUnsupportedLowering, "vs_1_1 EXPP must lower cleanly: " + ir.diagnostic);
  check(verifyIr(ir).has_value(), "vs_1_1 EXPP IR must verify");

  auto evalFor = [&](float s) {
    std::map<u32, std::array<float, 4>> inputs;
    std::map<u32, std::array<float, 4>> consts;
    inputs[0u] = {s, 0.0f, 0.0f, 0.0f};
    const auto preOut = runSsaIrVm(ir, inputs, consts);
    IrModule irOpt = ir;
    optimizeSsaIr(irOpt);
    check(verifyIr(irOpt).has_value(), "post-opt vs_1_1 EXPP IR must verify");
    const auto optOut = runSsaIrVm(irOpt, inputs, consts);
    check(preOut.outputs.count(0u) == 1u && optOut.outputs.count(0u) == 1u,
          "vs_1_1 EXPP VM output missing");
    const auto& p = preOut.outputs.at(0u);
    const auto& o = optOut.outputs.at(0u);
    for (u32 c = 0; c < 4u; ++c) {
      check(std::fabs(p[c] - o[c]) < 1e-5f, "vs_1_1 EXPP post-opt output diverged from pre-opt");
    }
    return o;
  };

  // Positive s = 2.25 -> (4.0, 0.25, 2^2.25, 1.0)
  {
    const auto out = evalFor(2.25f);
    check(std::fabs(out[0] - 4.0f) < 1e-5f, "EXPP.x must be 2^floor(2.25) = 4");
    check(std::fabs(out[1] - 0.25f) < 1e-5f, "EXPP.y must be 2.25 - floor(2.25) = 0.25");
    check(std::fabs(out[2] - std::exp2(2.25f)) < 1e-5f, "EXPP.z must be 2^2.25");
    check(std::fabs(out[3] - 1.0f) < 1e-5f, "EXPP.w must be 1.0");
  }
  // Negative s = -1.75 -> floor=-2 -> (0.25, 0.25, 2^-1.75, 1.0)
  {
    const auto out = evalFor(-1.75f);
    check(std::fabs(out[0] - 0.25f) < 1e-5f, "EXPP.x must be 2^floor(-1.75) = 0.25");
    check(std::fabs(out[1] - 0.25f) < 1e-5f, "EXPP.y must be -1.75 - (-2) = 0.25");
    check(std::fabs(out[2] - std::exp2(-1.75f)) < 1e-5f, "EXPP.z must be 2^-1.75");
    check(std::fabs(out[3] - 1.0f) < 1e-5f, "EXPP.w must be 1.0");
  }
}

void testSm1PixelLivenessPreservesCubeZAndTexm3x3Row3() {
  // 3DMark03 GT4 Mother Nature regression: SM 1.x pixel shaders have no DCL
  // sampler dimensionality tokens, so pre-ABI varying liveness must preserve
  // .xyz (width >= 3) on sampled texcoords (for normalization/reflection
  // cubemaps) AND keep row 3 (t3) live for TEXM3x3TEX.
  {
    // ps_1_1: tex t0; tex t1; dp3 r0.rgb, t0_bx2, t1_bx2;
    const std::vector<u32> words = {
        makeVersionToken(false, 1u, 1u),
        kD3DSIO_TEX,
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        kD3DSIO_TEX,
        makeDst(kD3DSPR_TEXCRDOUT, 1u),
        kD3DSIO_DP3,
        makeDst(kD3DSPR_TEMP, 0u, 0x7u),
        makeSrc(kD3DSPR_TEXCRDOUT, 0u, 0xe4u, 4u),
        makeSrc(kD3DSPR_TEXCRDOUT, 1u, 0xe4u, 4u),
        kD3DSIO_END,
    };
    const auto decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9416u, words), false, DrawDesc{});
    const auto layout = dxmt9::translator::collectTranslatedFragmentVaryingLiveness(
        decoded, /*includeFogTail=*/false);
    check((layout.texcoordMask & 0x3u) == 0x3u, "ps_1_1 TEX t0/t1 must both be live");
    check(layout.texcoordWidth[0] >= 3u && layout.texcoordWidth[1] >= 3u,
          "ps_1_1 TEX must preserve .xyz width >= 3 for draw-time Cube/Volume bindings");
  }
  {
    // ps_1_1: tex t0; texm3x3pad t1, t0_bx2; texm3x3pad t2, t0_bx2;
    //         texm3x3tex t3, t0_bx2; mov r0, t3
    const std::vector<u32> words = {
        makeVersionToken(false, 1u, 1u),
        kD3DSIO_TEX,
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        kD3DSIO_TEXM3x3PAD,
        makeDst(kD3DSPR_TEXCRDOUT, 1u),
        makeSrc(kD3DSPR_TEXCRDOUT, 0u, 0xe4u, 4u),
        kD3DSIO_TEXM3x3PAD,
        makeDst(kD3DSPR_TEXCRDOUT, 2u),
        makeSrc(kD3DSPR_TEXCRDOUT, 0u, 0xe4u, 4u),
        kD3DSIO_TEXM3x3TEX,
        makeDst(kD3DSPR_TEXCRDOUT, 3u),
        makeSrc(kD3DSPR_TEXCRDOUT, 0u, 0xe4u, 4u),
        kD3DSIO_MOV,
        makeDst(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_TEXCRDOUT, 3u),
        kD3DSIO_END,
    };
    const auto decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9417u, words), false, DrawDesc{});
    const auto layout = dxmt9::translator::collectTranslatedFragmentVaryingLiveness(
        decoded, /*includeFogTail=*/false);
    check((layout.texcoordMask & 0xfu) == 0xfu,
          "ps_1_1 TEXM3x3TEX must keep t0..t3 (including row 3 t3!) live");
    check(layout.texcoordWidth[1] >= 3u && layout.texcoordWidth[2] >= 3u &&
              layout.texcoordWidth[3] >= 3u,
          "ps_1_1 TEXM3x3TEX rows t1/t2/t3 must keep width >= 3");
  }
}

void testVsSm12ColorOutputsSaturatedWhileSm3Unclamped() {
  // 3DMark03 GT4 Mother Nature regression: vs_1_1 projective shadow receiver
  // writes negative dot(-L, N) to oD0 and relies on D3D9 clamping oD0/oD1 to
  // [0, 1] before pixel shader interpolation.
  {
    const std::vector<u32> words = {
        makeVersionToken(true, 1u, 1u), kD3DSIO_DCL, 0x80000000u,
        makeDst(kD3DSPR_INPUT, 0u),     kD3DSIO_MOV, makeDst(kD3DSPR_RASTOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),     kD3DSIO_MOV, makeDst(kD3DSPR_ATTROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),     kD3DSIO_MOV, makeDst(kD3DSPR_ATTROUT, 1u),
        makeSrc(kD3DSPR_INPUT, 0u),     kD3DSIO_END,
    };
    const auto decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9418u, words), true, DrawDesc{});
    const IrModule ir = lowerD3dbcToSsaIr(decoded);
    check(verifyIr(ir).has_value(), "vs_1_1 oD0/oD1 clamp IR must verify");
    std::map<u32, std::array<float, 4>> inputs;
    std::map<u32, std::array<float, 4>> consts;
    inputs[0u] = {-0.95f, 0.4f, 2.5f, -3.0f};
    const auto out = runSsaIrVm(ir, inputs, consts);
    for (u32 oi = 0u; oi < ir.outputs.size(); ++oi) {
      if (ir.outputs[oi].semantic == OutputSemantic::Color ||
          ir.outputs[oi].semantic == OutputSemantic::SecondaryColor) {
        const auto& c = out.outputs.at(oi);
        check(std::fabs(c[0] - 0.0f) < 1e-5f && std::fabs(c[1] - 0.4f) < 1e-5f &&
                  std::fabs(c[2] - 1.0f) < 1e-5f && std::fabs(c[3] - 0.0f) < 1e-5f,
              "vs_1_1 oD0/oD1 must clamp to [0, 1]");
      }
    }
  }
  // SM 3.0 generic o# Color output must remain unclamped.
  {
    const std::vector<u32> words = {
        makeVersionToken(true, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(10u, 0u),  // D3DDECLUSAGE_COLOR = 10
        makeDst(kD3DSPR_TEXCRDOUT, 1u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEXCRDOUT, 1u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9419u, words), true, DrawDesc{});
    const IrModule ir = lowerD3dbcToSsaIr(decoded);
    check(verifyIr(ir).has_value(), "vs_3_0 generic color output IR must verify");
    std::map<u32, std::array<float, 4>> inputs;
    std::map<u32, std::array<float, 4>> consts;
    inputs[0u] = {-0.95f, 0.4f, 2.5f, -3.0f};
    const auto out = runSsaIrVm(ir, inputs, consts);
    for (u32 oi = 0u; oi < ir.outputs.size(); ++oi) {
      if (ir.outputs[oi].semantic == OutputSemantic::Color) {
        const auto& c = out.outputs.at(oi);
        check(std::fabs(c[0] - (-0.95f)) < 1e-5f && std::fabs(c[2] - 2.5f) < 1e-5f,
              "vs_3_0 generic color output must remain unclamped");
      }
    }
  }
}

void testWave4aShaderRegressions() {
  // 1) Strict float optimizer mode (fastMath=false) must preserve:
  //    - Mul + Add (no FMA fusion)
  //    - -0.0f + +0.0f (IEEE signed zero)
  //    - Saturate(Frc(x)) (NaN sanitization)
  //    - Rcp(Rsq(x)) (+Inf clamp divergence)
  //    - Negative Rsq/Log2 (must not fold via fabs)
  {
    IrModule m;
    m.stage = D3DShaderStage::Pixel;
    m.major = 3u;
    m.minor = 0u;
    m.inputs.push_back(InputDecl{InputId{0u}, 0u, 0u, InputSemantic::Texcoord, 5u, 0u});
    m.outputs.push_back(OutputDecl{OutputId{0u}, 0u, 0u, OutputSemantic::Color, 0u, 0u});
    std::vector<u32> ids;
    auto push = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(m.instructions.size());
      IrInstruction inst{};
      inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
      inst.type = ty;
      inst.payload = std::move(p);
      m.instructions.push_back(std::move(inst));
      ids.push_back(id);
      return ValueId{id};
    };
    const ValueId x = push(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId pZero = push(ValueType::f32Ty(4u), ConstFloat4{{0.0f, 0.0f, 0.0f, 0.0f}});
    const ValueId negFour = push(ValueType::f32Ty(4u), ConstFloat4{{-4.0f, -4.0f, -4.0f, -4.0f}});
    const ValueId mul = push(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Mul, x, x});
    const ValueId add = push(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, mul, x});
    const ValueId addP0 = push(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, x, pZero});
    const ValueId frc = push(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Frc, x});
    const ValueId satFrc = push(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Saturate, frc});
    const ValueId rsq = push(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Rsq, mul});
    const ValueId rcpRsq = push(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Rcp, rsq});
    const ValueId negRsq = push(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Rsq, negFour});
    const ValueId negLog = push(ValueType::f32Ty(4u), UnaryOp{UnaryKind::Log2, negFour});
    const ValueId s0 = push(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, add, addP0});
    const ValueId s1 = push(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, satFrc, rcpRsq});
    const ValueId s2 = push(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, negRsq, negLog});
    const ValueId s3 = push(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, s0, s1});
    const ValueId out = push(ValueType::f32Ty(4u), BinaryOp{BinaryKind::Add, s3, s2});
    push(ValueType::voidTy(), StoreOutput{OutputId{0u}, out});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});

    optimizeSsaIr(m, IrOptOptions{.fastMath = false});
    check(verifyIr(m).has_value(), "strict-float optimized IR must verify");
    bool sawMad = false, sawSat = false, sawRcp = false, sawRsq = false, sawLog2 = false,
         sawAddZero = false;
    for (const auto& inst : m.instructions) {
      if (inst.dead) continue;
      if (const auto* t = std::get_if<TernaryOp>(&inst.payload)) {
        if (t->op == TernaryKind::Mad) sawMad = true;
      } else if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
        if (u->op == UnaryKind::Saturate) sawSat = true;
        if (u->op == UnaryKind::Rcp) sawRcp = true;
        if (u->op == UnaryKind::Rsq) sawRsq = true;
        if (u->op == UnaryKind::Log2) sawLog2 = true;
      } else if (const auto* b = std::get_if<BinaryOp>(&inst.payload)) {
        if (b->op == BinaryKind::Add) {
          if (const auto* c = std::get_if<ConstFloat4>(&m.instructions[b->rhs.id].payload)) {
            if (std::bit_cast<u32>(c->value[0]) == 0u) sawAddZero = true;
          }
        }
      }
    }
    check(!sawMad, "strict mode must not fuse Mul+Add into Mad");
    check(sawAddZero, "strict mode must preserve x + +0.0f");
    check(sawSat, "strict mode must preserve Saturate(Frc(x))");
    check(sawRcp, "strict mode must preserve Rcp(Rsq(x))");
    check(sawRsq && sawLog2, "strict mode must not fold negative Rsq/Log2 via fabs");
  }

  // 2) 2- and 3-lane float constant ops must not emit invalid ConstFloat4 payloads.
  {
    IrModule m;
    m.stage = D3DShaderStage::Pixel;
    m.major = 3u;
    m.minor = 0u;
    m.inputs.push_back(InputDecl{InputId{0u}, 0u, 0u, InputSemantic::Texcoord, 5u, 0u});
    m.outputs.push_back(OutputDecl{OutputId{0u}, 0u, 0u, OutputSemantic::Color, 0u, 0u});
    std::vector<u32> ids;
    auto push = [&](ValueType ty, InstPayload p) -> ValueId {
      const u32 id = static_cast<u32>(m.instructions.size());
      IrInstruction inst{};
      inst.result = ty.isVoid() ? ValueId{} : ValueId{id};
      inst.type = ty;
      inst.payload = std::move(p);
      m.instructions.push_back(std::move(inst));
      ids.push_back(id);
      return ValueId{id};
    };
    const ValueId x4 = push(ValueType::f32Ty(4u), LoadInput{InputId{0u}});
    const ValueId x2 = push(ValueType::f32Ty(2u), Swizzle{x4, {0u, 1u, 0u, 0u}, 2u});
    const ValueId x3 = push(ValueType::f32Ty(3u), Swizzle{x4, {0u, 1u, 2u, 0u}, 3u});
    const ValueId c1 = push(ValueType::f32Ty(1u), ConstFloat{2.0f});
    const ValueId c2 = push(ValueType::f32Ty(2u), ConstructVec{{c1, c1}, 2u});
    const ValueId c3 = push(ValueType::f32Ty(3u), ConstructVec{{c1, c1, c1}, 3u});
    const ValueId d2 = push(ValueType::f32Ty(2u), BinaryOp{BinaryKind::Div, x2, c2});
    const ValueId d3 = push(ValueType::f32Ty(3u), BinaryOp{BinaryKind::Div, x3, c3});
    const ValueId f2 = push(ValueType::f32Ty(2u), UnaryOp{UnaryKind::Neg, c2});
    const ValueId s2 = push(ValueType::f32Ty(2u), BinaryOp{BinaryKind::Sub, d2, f2});
    const ValueId e0 = push(ValueType::f32Ty(1u), ExtractLane{s2, 0u});
    const ValueId e1 = push(ValueType::f32Ty(1u), ExtractLane{s2, 1u});
    const ValueId e2 = push(ValueType::f32Ty(1u), ExtractLane{d3, 2u});
    const ValueId out = push(ValueType::f32Ty(4u), ConstructVec{{e0, e1, e2, c1}, 4u});
    push(ValueType::voidTy(), StoreOutput{OutputId{0u}, out});
    m.blocks.push_back(BasicBlock{BlockId{0u}, "entry", ids, Return{}});
    m.structuredBody.push_back(BlockNode{BlockId{0u}});
    optimizeSsaIr(m);
    const auto vr = verifyIr(m);
    check(vr.has_value(),
          "2-/3-lane float optimizeSsaIr must pass verifyIr: " + (vr ? "" : vr.error().message));
  }

  // 3) ps_1_1 BEM must not subtract 0.5 bias from signed bump coords.
  {
    const std::vector<u32> words = {
        makeVersionToken(false, 1u, 4u),
        makeInst(kD3DSIO_BEM, 0u),
        makeDst(kD3DSPR_TEMP, 0u, 0x3u),
        makeSrc(kD3DSPR_TEXTURE, 0u),
        makeSrc(kD3DSPR_TEMP, 1u),
        makeInst(kD3DSIO_MOV, 0u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_TEMP, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9420u, words), false, DrawDesc{});
    const IrModule ir = lowerD3dbcToSsaIr(dec);
    check(!ir.hasUnsupportedLowering && verifyIr(ir).has_value(), "ps_1_4 BEM must verify");
    bool sawHalfConst = false;
    for (const auto& inst : ir.instructions) {
      if (const auto* cf = std::get_if<ConstFloat4>(&inst.payload)) {
        if (cf->value[0] == 0.5f && cf->value[1] == 0.5f) sawHalfConst = true;
      }
    }
    check(!sawHalfConst, "BEM must not subtract spurious 0.5 bump bias");
  }

  // 4) Co-issued ps_1_1 CND must preserve comparison/src2 and read pre-pair snapshot.
  {
    const std::vector<u32> words = {
        makeVersionToken(false, 1u, 1u),
        makeInst(kD3DSIO_MOV, 0u),
        makeDst(kD3DSPR_TEMP, 0u, 0x7u),
        makeSrc(kD3DSPR_CONST, 0u),
        makeInst(kD3DSIO_CND, 0u) | 0x40000000u,
        makeDst(kD3DSPR_TEMP, 0u, 0x8u),
        makeSrc(kD3DSPR_TEMP, 0u, makeSwizzle(3, 3, 3, 3)),
        makeSrc(kD3DSPR_CONST, 1u),
        makeSrc(kD3DSPR_CONST, 2u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9421u, words), false, DrawDesc{});
    const IrModule ir = lowerD3dbcToSsaIr(dec);
    check(!ir.hasUnsupportedLowering && verifyIr(ir).has_value(),
          "co-issued ps_1_1 CND must verify");
    bool sawCnd = false;
    for (const auto& inst : ir.instructions) {
      if (const auto* t = std::get_if<TernaryOp>(&inst.payload)) {
        if (t->op == TernaryKind::Cnd) sawCnd = true;
      }
    }
    check(sawCnd, "co-issued ps_1_1 CND must emit TernaryKind::Cnd");
  }

  // 5) M4x4 must apply src1 negate modifier (D3DSPSM_NEG = 1).
  {
    const std::vector<u32> words = {
        makeVersionToken(true, 2u, 0u),
        makeInst(kD3DSIO_M4x4, 3u),
        makeDst(kD3DSPR_RASTOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_CONST, 0u, 0xe4u, 1u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9422u, words), true, DrawDesc{});
    const IrModule ir = lowerD3dbcToSsaIr(dec);
    check(!ir.hasUnsupportedLowering && verifyIr(ir).has_value(), "M4x4 -c0 must verify");
    std::map<u32, std::array<float, 4>> inputs;
    std::map<u32, std::array<float, 4>> consts;
    inputs[0u] = {1.0f, 0.0f, 0.0f, 0.0f};
    consts[0u] = {3.0f, 0.0f, 0.0f, 0.0f};
    const auto out = runSsaIrVm(ir, inputs, consts);
    check(std::fabs(out.outputs.at(0u)[0] - (-3.0f)) < 1e-5f,
          "M4x4 must apply src1 negate modifier");
  }

  // 6) vs_2_0 relative oT[a0.x] without DCL must still register TexCoordOut outputs.
  {
    constexpr u32 kRelBit = 1u << 13;
    const std::vector<u32> words = {
        makeVersionToken(true, 2u, 0u),
        makeInst(kD3DSIO_MOVA, 2u),
        makeDst(kD3DSPR_ADDR, 0u, 0x1u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 3u),
        makeDst(kD3DSPR_TEXCRDOUT, 0u) | kRelBit,
        makeSrc(kD3DSPR_ADDR, 0u, 0x00u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_RASTOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9423u, words), true, DrawDesc{});
    const IrModule ir = lowerD3dbcToSsaIr(dec);
    check(!ir.hasUnsupportedLowering && verifyIr(ir).has_value(),
          "vs_2_0 relative oT[a0.x] must verify");
    u32 storeCount = 0u;
    for (const auto& inst : ir.instructions) {
      if (std::holds_alternative<StoreOutput>(inst.payload)) ++storeCount;
    }
    check(storeCount >= 8u, "vs_2_0 relative oT[a0.x] must emit StoreOutputs for texcoords");
  }

  // 7) vs_1_1 LOGP (4-component, R23/A49) emits -FLT_MAX for 0 and normalizes
  // subnormal 2^-128; vs_1_1 LOG is scalar log2(|s|).
  {
    const std::vector<u32> logpWords = {
        makeVersionToken(true, 1u, 1u),
        kD3DSIO_LOGP,
        makeDst(kD3DSPR_RASTOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u, makeSwizzle(0, 0, 0, 0)),
        kD3DSIO_END,
    };
    const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9424u, logpWords), true, DrawDesc{});
    const IrModule ir = lowerD3dbcToSsaIr(dec);
    check(!ir.hasUnsupportedLowering && verifyIr(ir).has_value(), "vs_1_1 LOGP must verify");
    bool sawNegFltMax = false;
    bool sawMinNormal = false;
    for (const auto& inst : ir.instructions) {
      if (const auto* cf = std::get_if<ConstFloat>(&inst.payload)) {
        const u32 bits = std::bit_cast<u32>(cf->value);
        if (bits == 0xff7fffffu) sawNegFltMax = true;
        if (bits == 0x00800000u) sawMinNormal = true;
      }
    }
    check(sawNegFltMax, "vs_1_1 LOGP must select -FLT_MAX when |s| == 0");
    check(sawMinNormal, "vs_1_1 LOGP must normalize subnormals below 2^-126");

    const std::vector<u32> logWords = {
        makeVersionToken(true, 1u, 1u),
        kD3DSIO_LOG,
        makeDst(kD3DSPR_RASTOUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u, makeSwizzle(0, 0, 0, 0)),
        kD3DSIO_END,
    };
    const auto logDec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x9429u, logWords), true, DrawDesc{});
    const IrModule logIr = lowerD3dbcToSsaIr(logDec);
    check(!logIr.hasUnsupportedLowering && verifyIr(logIr).has_value(), "vs_1_1 LOG must verify");
    bool logSawNegFltMax = false;
    bool logSawMinNormal = false;
    bool logSawLog2 = false;
    for (const auto& inst : logIr.instructions) {
      if (const auto* cf = std::get_if<ConstFloat>(&inst.payload)) {
        const u32 bits = std::bit_cast<u32>(cf->value);
        if (bits == 0xff7fffffu) logSawNegFltMax = true;
        if (bits == 0x00800000u) logSawMinNormal = true;
      } else if (const auto* un = std::get_if<UnaryOp>(&inst.payload)) {
        if (un->op == UnaryKind::Log2) logSawLog2 = true;
      }
    }
    check(logSawLog2 && !logSawNegFltMax && !logSawMinNormal,
          "vs_1_1 LOG must lower to scalar Log2(|s|) without 4-component decomposition");
  }

  // 7b) R24: BREAKC operand 0 must be tracked as a source constant read.
  {
    const std::vector<u32> breakcWords = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_REP, 1u),
        makeSrc(kD3DSPR_CONST, 0u),
        makeInst(kD3DSIO_BREAKC, 2u, 1u /* D3DSPC_GT */),
        makeSrc(kD3DSPR_CONST, 5u),
        makeSrc(kD3DSPR_CONST, 1u),
        makeInst(kD3DSIO_ENDREP, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_CONST, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    check(d3dbcSourceOperandBegin(kD3DSIO_BREAKC, 2u) == 0u,
          "R24: d3dbcSourceOperandBegin(BREAKC) must start at operand 0");
    const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x942au, breakcWords), false, DrawDesc{});
    const auto usage = dxmt9::translator::detail_::collectConstantUsage(dec);
    check(usage.floatCount >= 6u,
          "R24: collectConstantUsage must include BREAKC first constant c5");
  }

  // 7c) R35 / R36: unified projected divisor lane helper & makeShaderSourceContext.
  {
    check(dxmt9::drawshader::resolveProjectedDivisorLane(true, 0x102u, 0u) == 3u,
          "R35: programmable VS + COUNT2+PROJECTED must divide by w");
    check(dxmt9::drawshader::resolveProjectedDivisorLane(true, 0x103u, 0u) == 3u,
          "R35: programmable VS + COUNT3+PROJECTED must divide by w");
    check(dxmt9::drawshader::resolveProjectedDivisorLane(true, 0x102u, 1u) == 0u,
          "R35: cube texture must never project");
    check(dxmt9::drawshader::resolveProjectedDivisorLane(false, 0x100u, 0u) == 3u,
          "R36: FFP VS + COUNT0+PROJECTED must divide by w");
    check(dxmt9::drawshader::resolveProjectedDivisorLane(false, 0x102u, 0u) == 1u,
          "R35: FFP VS + COUNT2+PROJECTED must divide by y");

    DrawShaderLayoutContext layout{};
    layout.vertexShader = makeShaderRef(0x942bu, {makeVersionToken(true, 2u, 0u), kD3DSIO_END});
    layout.pixelShader = makeShaderRef(0x942cu, {makeVersionToken(false, 1u, 1u),
                                                 makeInst(kD3DSIO_TEX, 1u),
                                                 makeDst(kD3DSPR_TEXTURE, 0u),
                                                 makeInst(kD3DSIO_END, 0u)});
    FlatDrawStateRecord hot{};
    hot.textures[0] = Handle{1u};
    hot.textureMask = 1u;
    if (TSS_TEXTURE_TRANSFORM_FLAGS < TSS_TEXTURE_TYPE) {
      hot.textureStageStates[0].entries[hot.textureStageStates[0].count++] = {
          TSS_TEXTURE_TRANSFORM_FLAGS, 0x102u};
      hot.textureStageStates[0].entries[hot.textureStageStates[0].count++] = {TSS_TEXTURE_TYPE, 0u};
    } else {
      hot.textureStageStates[0].entries[hot.textureStageStates[0].count++] = {TSS_TEXTURE_TYPE, 0u};
      hot.textureStageStates[0].entries[hot.textureStageStates[0].count++] = {
          TSS_TEXTURE_TRANSFORM_FLAGS, 0x102u};
    }
    const auto ctx = dxmt9::drawshader::makeShaderSourceContext(layout, hot);
    check((ctx.ps1ProjectedDivisorPacked & 0x3u) == 3u,
          "R35: makeShaderSourceContext must pick lane 3 (.w) for programmable VS");
  }

  // 7d) R30: texldl/texldd must apply SamplerLodBias in lowerRuntimeAbi.
  {
    const std::vector<u32> psLodGrad = {
        makeVersionToken(false, 3u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, 2u),
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEXLDL, 3u),
        makeDst(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEXLDD, 5u),
        makeDst(kD3DSPR_TEMP, 1u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_ADD, 3u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_TEMP, 0u),
        makeSrc(kD3DSPR_TEMP, 1u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x942du, psLodGrad), false, DrawDesc{});
    IrModule ir = lowerD3dbcToSsaIr(dec);
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.textures[0] = true;
    ctx.samplerLodBias = true;
    lowerRuntimeAbi(ir, &dec, ctx);
    check(verifyIr(ir).has_value(), "R30: lowered IR must verify");
    bool sawLodBiasAdd = false;
    bool sawGradExp2Scale = false;
    for (const auto& inst : ir.instructions) {
      if (inst.dead) continue;
      if (const auto* st = std::get_if<SampleTex>(&inst.payload)) {
        if (st->kind == SampleKind::Lod && st->biasOrLod.has_value()) {
          if (const auto* bin = std::get_if<BinaryOp>(&ir.instructions[st->biasOrLod->id].payload)) {
            sawLodBiasAdd = (bin->op == BinaryKind::Add);
          }
        } else if (st->kind == SampleKind::Grad && st->ddx.has_value()) {
          if (const auto* bin = std::get_if<BinaryOp>(&ir.instructions[st->ddx->id].payload)) {
            sawGradExp2Scale = (bin->op == BinaryKind::Mul);
          }
        }
      }
    }
    check(sawLodBiasAdd && sawGradExp2Scale,
          "R30: texldl must add bias and texldd must scale derivatives by exp2(bias)");
  }

  // 7e) R22: MSL fused tile input must match half4 output attachment type.
  {
    const std::vector<u32> psMrt = {
        makeVersionToken(false, 2u, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(5u, 0u),
        makeDst(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_DCL, 2u),
        makeDcl(0u, 0u, 2u),
        makeDst(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_TEX, 3u),
        makeDst(kD3DSPR_COLOROUT, 0u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeSrc(kD3DSPR_SAMPLER, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_COLOROUT, 1u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    const auto dec = dxmt9::translator::test::decodeD3DBytecodeForTest(
        makeShaderRef(0x942eu, psMrt), false, DrawDesc{});
    IrModule ir = lowerD3dbcToSsaIr(dec);
    dxmt9::drawshader::ShaderSourceContext ctx{};
    ctx.textures[0] = true;
    ctx.halfColorOutputMask = 0x3u;
    ctx.fusedTileInputSamplers[0] = 0u;
    ctx.fusedTileLogicalSlots[0] = 1u;
    lowerRuntimeAbi(ir, &dec, ctx);
    const auto msl = tryEmitRuntimeMsl(ir);
    check(msl.has_value() && msl->find("half4 dxmt9_tile_color_in [[color(1)]]") != std::string::npos,
          "R22: MSL fused tile input on half4 color(1) must be declared half4");
  }

  // 8) Decoder rejects stage mismatch, OOB register index, and mismatched IF/ENDLOOP.
  {
    const std::vector<u32> psWords = {makeVersionToken(false, 2u, 0u), makeInst(kD3DSIO_END, 0u)};
    check(dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x9425u, psWords), true,
                                                            DrawDesc{})
              .instructions.empty(),
          "decoder must reject PS bytecode passed as VS");
    const std::vector<u32> oobWords = {
        makeVersionToken(true, 2u, 0u),
        makeInst(kD3DSIO_MOV, 2u),
        makeDst(kD3DSPR_TEMP, 64u),
        makeSrc(kD3DSPR_INPUT, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    check(dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x9426u, oobWords), true,
                                                            DrawDesc{})
              .instructions.empty(),
          "decoder must reject OOB temp register index");
    const std::vector<u32> badDelimWords = {
        makeVersionToken(false, 2u, 0u),
        makeInst(kD3DSIO_LABEL, 1u),
        0u,
        makeInst(kD3DSIO_IF, 1u),
        makeSrc(kD3DSPR_CONSTBOOL, 0u),
        makeInst(kD3DSIO_ENDLOOP, 0u),
        makeInst(kD3DSIO_RET, 0u),
        makeInst(kD3DSIO_END, 0u),
    };
    check(dxmt9::translator::test::decodeD3DBytecodeForTest(makeShaderRef(0x9427u, badDelimWords),
                                                            false, DrawDesc{})
              .instructions.empty(),
          "decoder must reject mismatched IF/ENDLOOP");
  }
}

}  // namespace

int main() {
  try {
    runVerifierNegativeTests();
    runDifferentialVmPropertyTests();
    testPs30FogAndTexcoordLocationNoCollision();
    testCseAndDeadBranchKeepIfNodeCondValid();
    testFmaFusionMulAdd();
    testShadowCompareCoordZPreservedThroughOptimizeIr();
    testOptSemanticsSoundnessGuards();
    testShaderAluAndAddressRoundParity();
    testPs30RelativeInputReadLowersToSelectChain();
    testVs11DclZeroInstLenAndImplicitRelAddr();
    testVs11ExppFourComponentDecomposition();
    testSm1PixelLivenessPreservesCubeZAndTexm3x3Row3();
    testVsSm12ColorOutputsSaturatedWhileSm3Unclamped();
    testWave4aShaderRegressions();
    std::cout << "dxmt9-shader-ssa-ir-spec: PASS\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "dxmt9-shader-ssa-ir-spec FAIL: " << e.what() << "\n";
    return 1;
  }
}
