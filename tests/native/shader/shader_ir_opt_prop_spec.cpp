#include "dxmt9/core.hpp"
#include "../../../src/dxmt9/dxmt9_d3d9_bytecode.hpp"
#include "../../../src/dxmt9/dxmt9_draw_shader.hpp"
#include "../../../src/dxmt9/dxmt9_ffp_shaders.hpp"
#include "../../../src/dxmt9/dxmt9_shader_decoder.hpp"
#include "../../../src/dxmt9/dxmt9_shader_ir_opt.hpp"
#include "../../../src/dxmt9/dxmt9_shader_translator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::d3d9bc;
using dxmt9::translator::detail_::decodeDestModifier;
using dxmt9::translator::detail_::decodeRegisterRef;
using dxmt9::translator::detail_::decodeSourceModifier;
using dxmt9::translator::detail_::decodeSwizzle;
using dxmt9::translator::detail_::decodeWriteMask;
using dxmt9::translator::detail_::optimizeShaderIr;
using dxmt9::translator::detail_::ShaderIrOptStats;

namespace {

[[noreturn]] void fail(std::string message) {
  throw std::runtime_error(std::move(message));
}

void check(bool condition, std::string_view message) {
  if (!condition) {
    fail(std::string(message));
  }
}

void checkContains(std::string_view haystack, std::string_view needle, std::string_view msg) {
  if (haystack.find(needle) == std::string_view::npos) {
    fail(std::string(msg) + " (missing '" + std::string(needle) + "')");
  }
}

void checkNotContains(std::string_view haystack, std::string_view needle, std::string_view msg) {
  if (haystack.find(needle) != std::string_view::npos) {
    fail(std::string(msg) + " (unexpected '" + std::string(needle) + "')");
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

u32 makeDcl(u32 usage, u32 usageIndex, u32 /*regType*/, u32 /*regIndex*/, bool texSampler = false) {
  if (texSampler) {
    return (1u << 31) | (2u << 27);  // D3DSTT_2D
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
  ShaderRef ref{};
  ref.kind = ShaderRef::Kind::Bytecode;
  ref.hash = hash;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  const auto* last = reinterpret_cast<const u8*>(words.data() + words.size());
  ref.bytecode.bytes.assign(first, last);
  ref.bytecode.hash = hash;
  return ref;
}

// --- Software VM matching dxmt9 Metal IR semantics ------------------------

struct VmKey {
  D3DRegisterKind kind = D3DRegisterKind::Unknown;
  u32 index = 0;
  auto operator<=>(const VmKey&) const = default;
};

struct VmState {
  std::map<VmKey, std::array<float, 4>> regs;
};

float applyVmSrcMod(float v, u32 mod) {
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
    default: return v;
  }
}

std::array<float, 4> evalVmSrc(const D3DDecodedInstruction& inst,
                               size_t opIdx,
                               const D3DShaderStage stage,
                               const VmState& state) {
  const u32 token = inst.operands[opIdx];
  const auto reg = decodeRegisterRef(token, stage);
  const auto swz = decodeSwizzle(token);
  const u32 mod = decodeSourceModifier(token);
  std::array<float, 4> base{0.0f, 0.0f, 0.0f, 0.0f};
  if (auto it = state.regs.find({reg.kind, reg.index}); it != state.regs.end()) {
    base = it->second;
  }
  std::array<float, 4> out{};
  for (u32 c = 0; c < 4u; ++c) {
    out[c] = applyVmSrcMod(base[swz[c] & 3u], mod);
  }
  return out;
}

VmState runVm(const SpirvModule& module, const VmState& initial) {
  VmState st = initial;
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
        const auto dst = decodeRegisterRef(inst.operands[0], module.stage);
        st.regs[{dst.kind, dst.index}] = {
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
        const auto s0 = evalVmSrc(inst, 0u, module.stage, st);
        const auto s1 = evalVmSrc(inst, 1u, module.stage, st);
        bool cond = false;
        switch (inst.controls & 0xfu) {
          case 1: cond = s0[0] > s1[0]; break;
          case 2: cond = s0[0] == s1[0]; break;
          case 3: cond = s0[0] >= s1[0]; break;
          case 4: cond = s0[0] < s1[0]; break;
          case 5: cond = s0[0] != s1[0]; break;
          case 6: cond = s0[0] <= s1[0]; break;
          default: break;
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
        const auto dst = decodeRegisterRef(inst.operands[0], module.stage);
        const u32 mask = decodeWriteMask(inst.operands[0]);
        const u32 destMod = decodeDestModifier(inst.operands[0]);
        std::array<float, 4> val{};
        if (inst.foldedLiteral.has_value()) {
          val = *inst.foldedLiteral;
        } else {
          auto s1 = inst.operands.size() > 1 ? evalVmSrc(inst, 1u, module.stage, st)
                                             : std::array<float, 4>{};
          auto s2 = inst.operands.size() > 2 ? evalVmSrc(inst, 2u, module.stage, st)
                                             : std::array<float, 4>{};
          auto s3 = inst.operands.size() > 3 ? evalVmSrc(inst, 3u, module.stage, st)
                                             : std::array<float, 4>{};
          for (u32 c = 0; c < 4u; ++c) {
            switch (inst.opcode) {
              case kD3DSIO_MOV: val[c] = s1[c]; break;
              case kD3DSIO_ADD: val[c] = s1[c] + s2[c]; break;
              case kD3DSIO_SUB: val[c] = s1[c] - s2[c]; break;
              case kD3DSIO_MUL: val[c] = s1[c] * s2[c]; break;
              case kD3DSIO_MAD: val[c] = s1[c] * s2[c] + s3[c]; break;
              case kD3DSIO_MIN: val[c] = std::min(s1[c], s2[c]); break;
              case kD3DSIO_MAX: val[c] = std::max(s1[c], s2[c]); break;
              case kD3DSIO_SLT: val[c] = (s1[c] < s2[c]) ? 1.0f : 0.0f; break;
              case kD3DSIO_SGE: val[c] = (s1[c] >= s2[c]) ? 1.0f : 0.0f; break;
              case kD3DSIO_RCP: val[c] = 1.0f / s1[c]; break;
              case kD3DSIO_RSQ: val[c] = 1.0f / std::sqrt(std::fabs(s1[c])); break;
              case kD3DSIO_FRC: val[c] = s1[c] - std::floor(s1[c]); break;
              case kD3DSIO_EXP:
              case kD3DSIO_EXPP: val[c] = std::exp2(s1[c]); break;
              case kD3DSIO_LOG:
              case kD3DSIO_LOGP: val[c] = std::log2(std::fabs(s1[c])); break;
              case kD3DSIO_LRP: val[c] = s3[c] + (s2[c] - s3[c]) * s1[c]; break;
              case kD3DSIO_CND: val[c] = (s1[c] > 0.5f) ? s2[c] : s3[c]; break;
              case kD3DSIO_CMP: val[c] = (s1[c] >= 0.0f) ? s2[c] : s3[c]; break;
              case kD3DSIO_DP3:
                val[c] = s1[0] * s2[0] + s1[1] * s2[1] + s1[2] * s2[2];
                break;
              case kD3DSIO_DP4:
                val[c] = s1[0] * s2[0] + s1[1] * s2[1] + s1[2] * s2[2] + s1[3] * s2[3];
                break;
              case kD3DSIO_DP2ADD:
                val[c] = s1[0] * s2[0] + s1[1] * s2[1] + s3[0];
                break;
              case kD3DSIO_ABS: val[c] = std::fabs(s1[c]); break;
              case kD3DSIO_SGN:
                val[c] = (s1[c] > 0.0f) ? 1.0f : ((s1[c] < 0.0f) ? -1.0f : 0.0f);
                break;
              default:
                fail("unhandled VM opcode " + std::to_string(inst.opcode));
            }
          }
          if ((destMod & 0x1u) != 0u) {
            for (u32 c = 0; c < 4u; ++c) {
              val[c] = std::clamp(val[c], 0.0f, 1.0f);
            }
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

void runDifferentialVmPropertyTests() {
  std::mt19937 rng(0x5A3D1234u);
  ShaderIrOptStats totalStats{};

  auto randFloat = [&](float lo, float hi) {
    std::uniform_real_distribution<float> dist(lo, hi);
    return dist(rng);
  };
  auto randNonZero = [&]() {
    float v = randFloat(0.25f, 3.0f);
    return (rng() & 1u) ? v : -v;
  };
  auto randSwz = [&]() {
    return makeSwizzle(rng() & 3u, rng() & 3u, rng() & 3u, rng() & 3u);
  };
  auto randSafeSrcMod = [&]() -> u32 {
    static constexpr u32 kMods[] = {0u, 1u, 2u, 3u, 6u, 7u, 11u};
    return kMods[rng() % std::size(kMods)];
  };

  for (u32 iter = 0; iter < 240u; ++iter) {
    const bool isVs = (iter % 2u) == 0u;
    std::vector<u32> words;
    words.push_back(makeVersionToken(isVs, 3u, 0u));

    if (isVs) {
      words.push_back(makeInst(kD3DSIO_DCL, 2u));
      words.push_back(makeDcl(0u, 0u, kD3DSPR_INPUT, 0u));
      words.push_back(makeDst(kD3DSPR_INPUT, 0u));
      words.push_back(makeInst(kD3DSIO_DCL, 2u));
      words.push_back(makeDcl(5u, 0u, kD3DSPR_INPUT, 1u));
      words.push_back(makeDst(kD3DSPR_INPUT, 1u));
    } else {
      words.push_back(makeInst(kD3DSIO_DCL, 2u));
      words.push_back(makeDcl(5u, 0u, kD3DSPR_INPUT, 0u));
      words.push_back(makeDst(kD3DSPR_INPUT, 0u));
    }

    // c0..c1 are positive safe nonzero DEFs (good for RCP/RSQ/LOG); c2..c3 general DEFs.
    emitDef(words, 0u, std::fabs(randNonZero()), std::fabs(randNonZero()),
            std::fabs(randNonZero()), std::fabs(randNonZero()));
    emitDef(words, 1u, randNonZero(), randNonZero(), randNonZero(), randNonZero());
    emitDef(words, 2u, randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f),
            randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f));
    emitDef(words, 3u, 0.25f, 0.5f, 0.75f, 1.0f);

    // Initialize r0..r3 deterministically from constants and dynamic inputs.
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

    // Intentional dead chain in r3 + identity MOV on r2.
    words.push_back(makeInst(kD3DSIO_ADD, 3u));
    words.push_back(makeDst(kD3DSPR_TEMP, 3u));
    words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
    words.push_back(makeSrc(kD3DSPR_CONST, 2u));
    words.push_back(makeInst(kD3DSIO_MOV, 2u));
    words.push_back(makeDst(kD3DSPR_TEMP, 2u, 0x7u));
    words.push_back(makeSrc(kD3DSPR_TEMP, 2u));  // identity mov

    // Random sequence of foldable + dynamic ALU ops.
    static constexpr u32 kOps[] = {
        kD3DSIO_MOV, kD3DSIO_ADD, kD3DSIO_SUB, kD3DSIO_MUL, kD3DSIO_MAD,
        kD3DSIO_MIN, kD3DSIO_MAX, kD3DSIO_DP3, kD3DSIO_DP4, kD3DSIO_DP2ADD,
        kD3DSIO_FRC, kD3DSIO_ABS, kD3DSIO_SGN, kD3DSIO_LRP, kD3DSIO_SLT,
        kD3DSIO_SGE, kD3DSIO_CMP, kD3DSIO_CND, kD3DSIO_RCP, kD3DSIO_RSQ,
    };
    const u32 bodyCount = 8u + (rng() % 8u);
    for (u32 step = 0; step < bodyCount; ++step) {
      const u32 op = kOps[rng() % std::size(kOps)];
      const u32 dstReg = rng() % 4u;
      const u32 dstMask = 1u + (rng() % 15u);
      const u32 destMod = (rng() & 3u) == 0u ? 1u : 0u;
      auto pickSrc = [&](bool safePositive) {
        if (safePositive) {
          return makeSrc(kD3DSPR_CONST, 0u, randSwz(), 0u);
        }
        const u32 r = rng() % 6u;
        if (r < 2u) {
          return makeSrc(kD3DSPR_CONST, r, randSwz(), randSafeSrcMod());
        }
        if (r == 2u) {
          return makeSrc(kD3DSPR_CONST, 4u + (rng() % 2u), randSwz(), randSafeSrcMod());
        }
        if (r == 3u) {
          return makeSrc(kD3DSPR_INPUT, 0u, randSwz(), randSafeSrcMod());
        }
        return makeSrc(kD3DSPR_TEMP, rng() % 3u, randSwz(), randSafeSrcMod());
      };

      const bool unary = (op == kD3DSIO_MOV || op == kD3DSIO_FRC || op == kD3DSIO_ABS ||
                          op == kD3DSIO_SGN || op == kD3DSIO_RCP || op == kD3DSIO_RSQ);
      const bool ternary = (op == kD3DSIO_MAD || op == kD3DSIO_DP2ADD || op == kD3DSIO_LRP ||
                            op == kD3DSIO_CMP || op == kD3DSIO_CND);
      const u32 opCount = unary ? 2u : (ternary ? 4u : 3u);
      words.push_back(makeInst(op, opCount));
      words.push_back(makeDst(kD3DSPR_TEMP, dstReg, dstMask, destMod));
      words.push_back(pickSrc(op == kD3DSIO_RCP || op == kD3DSIO_RSQ));
      if (!unary) {
        words.push_back(pickSrc(false));
      }
      if (ternary) {
        words.push_back(pickSrc(false));
      }
    }

    // Exercise structured IF/ELSE/ENDIF on every 4th shader, plus write-mask narrowing target.
    if ((iter % 4u) == 0u) {
      words.push_back(makeInst(kD3DSIO_ADD, 3u));
      words.push_back(makeDst(kD3DSPR_TEMP, 3u, 0xfu));
      words.push_back(makeSrc(kD3DSPR_CONST, 4u));
      words.push_back(makeSrc(kD3DSPR_INPUT, 0u));

      words.push_back(makeInst(kD3DSIO_IFC, 2u, 1u));  // GT
      words.push_back(makeSrc(kD3DSPR_INPUT, 0u, makeSwizzle(0, 0, 0, 0)));
      words.push_back(makeSrc(kD3DSPR_CONST, 3u, makeSwizzle(1, 1, 1, 1)));
      words.push_back(makeInst(kD3DSIO_ADD, 3u));
      words.push_back(makeDst(kD3DSPR_TEMP, 0u, 0x3u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 3u, makeSwizzle(0, 1, 0, 1)));
      words.push_back(makeSrc(kD3DSPR_CONST, 2u));
      words.push_back(makeInst(kD3DSIO_ELSE, 0u));
      words.push_back(makeInst(kD3DSIO_SUB, 3u));
      words.push_back(makeDst(kD3DSPR_TEMP, 0u, 0x3u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 3u, makeSwizzle(0, 1, 0, 1)));
      words.push_back(makeSrc(kD3DSPR_CONST, 2u));
      words.push_back(makeInst(kD3DSIO_ENDIF, 0u));
    }

    // Consume r0, r1.xy, r2.xyz into outputs; leave r3 dead unless IF branch read .xy!
    if (isVs) {
      words.push_back(makeInst(kD3DSIO_ADD, 3u));
      words.push_back(makeDst(kD3DSPR_RASTOUT, 0u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 2u, makeSwizzle(0, 1, 2, 2)));
      words.push_back(makeInst(kD3DSIO_MOV, 2u));
      words.push_back(makeDst(kD3DSPR_TEXCRDOUT, 0u, 0x3u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 1u, makeSwizzle(0, 1, 0, 1)));
    } else {
      words.push_back(makeInst(kD3DSIO_ADD, 3u));
      words.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrc(kD3DSPR_TEMP, 1u, makeSwizzle(0, 1, 0, 1)));
    }
    words.push_back(kD3DSIO_END);

    const auto ref = makeShaderRef(0x9000u + iter, words);
    DrawDesc desc{};
    desc.vertexShader = isVs ? ref : ShaderRef{};
    desc.pixelShader = !isVs ? ref : ShaderRef{};
    const auto origModule = dxmt9::translator::test::decodeD3DBytecodeForTest(ref, isVs, desc);
    auto optModule = origModule;
    const auto stats = optimizeShaderIr(optModule);
    totalStats.foldedInstructions += stats.foldedInstructions;
    totalStats.identityMovesRemoved += stats.identityMovesRemoved;
    totalStats.deadInstructionsRemoved += stats.deadInstructionsRemoved;
    totalStats.writeMasksNarrowed += stats.writeMasksNarrowed;

    // Evaluate both original & optimized IR on 2 random dynamic input assignments.
    for (u32 trial = 0; trial < 2u; ++trial) {
      VmState init{};
      init.regs[{D3DRegisterKind::Input, 0u}] = {
          randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f),
          randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f)};
      init.regs[{D3DRegisterKind::Input, 1u}] = {
          randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f),
          randFloat(-2.0f, 2.0f), randFloat(-2.0f, 2.0f)};
      init.regs[{D3DRegisterKind::ConstFloat, 4u}] = {
          randFloat(-1.5f, 1.5f), randFloat(-1.5f, 1.5f),
          randFloat(-1.5f, 1.5f), randFloat(-1.5f, 1.5f)};
      init.regs[{D3DRegisterKind::ConstFloat, 5u}] = {
          randFloat(-1.5f, 1.5f), randFloat(-1.5f, 1.5f),
          randFloat(-1.5f, 1.5f), randFloat(-1.5f, 1.5f)};

      const auto origOut = runVm(origModule, init);
      const auto optOut = runVm(optModule, init);
      const VmKey checkKey = isVs ? VmKey{D3DRegisterKind::RastOut, 0u}
                                  : VmKey{D3DRegisterKind::ColorOut, 0u};
      const auto origVec = origOut.regs.at(checkKey);
      const auto optVec = optOut.regs.at(checkKey);
      for (u32 c = 0; c < 4u; ++c) {
        if (std::isfinite(origVec[c]) || std::isfinite(optVec[c])) {
          const float diff = std::fabs(origVec[c] - optVec[c]);
          check(diff <= 1e-4f, "differential VM mismatch on iter=" + std::to_string(iter) +
                                   " c=" + std::to_string(c) + " diff=" + std::to_string(diff));
        }
      }
      if (isVs) {
        const auto o0Orig = origOut.regs.at({D3DRegisterKind::TexCoordOut, 0u});
        const auto o0Opt = optOut.regs.at({D3DRegisterKind::TexCoordOut, 0u});
        for (u32 c = 0; c < 2u; ++c) {
          check(std::fabs(o0Orig[c] - o0Opt[c]) <= 1e-4f,
                "differential VM TexCoordOut mismatch on iter=" + std::to_string(iter));
        }
      }
    }
  }

  check(totalStats.foldedInstructions > 0u, "expected foldedInstructions > 0");
  check(totalStats.identityMovesRemoved > 0u, "expected identityMovesRemoved > 0");
  check(totalStats.deadInstructionsRemoved > 0u, "expected deadInstructionsRemoved > 0");
  check(totalStats.writeMasksNarrowed > 0u, "expected writeMasksNarrowed > 0");
}

void runPsScalarizationTests() {
  std::vector<u32> words;
  words.push_back(makeVersionToken(false, 2u, 0u));
  words.push_back(makeInst(kD3DSIO_DCL, 2u));
  words.push_back(makeDcl(5u, 0u, kD3DSPR_INPUT, 0u));
  words.push_back(makeDst(kD3DSPR_INPUT, 0u));
  words.push_back(makeInst(kD3DSIO_ADD, 3u));
  words.push_back(makeDst(kD3DSPR_TEMP, 0u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u, makeSwizzle(3, 2, 1, 0)));
  words.push_back(makeSrc(kD3DSPR_CONST, 0u));
  words.push_back(makeInst(kD3DSIO_MUL, 3u));
  words.push_back(makeDst(kD3DSPR_TEMP, 1u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  words.push_back(makeSrc(kD3DSPR_CONST, 1u));
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 1u));
  words.push_back(kD3DSIO_END);

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.pixelShader = makeShaderRef(0xCAFE0001ull, words);
  const auto msl = dxmt9::translator::makeTranslatedFragmentSource(ctx.pixelShader, ctx);
  checkContains(msl, "float4 r0 = float4(0.0f);", "expected scalarized PS r0");
  checkContains(msl, "float4 r1 = float4(0.0f);", "expected scalarized PS r1");
  checkContains(msl, "float4 outColor0 = float4(1.0f);", "expected scalarized PS outColor0");
  checkNotContains(msl, "float4 r[", "non-indexed PS must not declare r[] array");
  checkNotContains(msl, "float4 outColor[", "non-indexed PS must not declare outColor[] array");
  checkContains(msl, ").wzyx", "single-eval parenthesized swizzle expected");
}

void runFunctionConstantDedupTests() {
  // 1. Translated textured PS with argbufHybridMode + vsOutLayout containing fogFactor.
  std::vector<u32> words;
  words.push_back(makeVersionToken(false, 2u, 0u));
  words.push_back(makeInst(kD3DSIO_DCL, 2u));
  words.push_back(makeDcl(5u, 0u, kD3DSPR_INPUT, 0u));
  words.push_back(makeDst(kD3DSPR_INPUT, 0u));
  words.push_back(makeInst(kD3DSIO_DCL, 2u));
  words.push_back(makeDcl(0u, 0u, kD3DSPR_SAMPLER, 0u, true));
  words.push_back(makeDst(kD3DSPR_SAMPLER, 0u));
  words.push_back(makeInst(kD3DSIO_TEX, 3u));
  words.push_back(makeDst(kD3DSPR_TEMP, 0u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  words.push_back(makeSrc(kD3DSPR_SAMPLER, 0u));
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  words.push_back(kD3DSIO_END);

  dxmt9::drawshader::ShaderSourceContext base{};
  base.pixelShader = makeShaderRef(0xBEEF0001ull, words);
  base.textures[0] = true;
  base.textureTypes[0] = TextureType::TwoD;
  base.argbufHybridMode = true;
  base.useFunctionConstants = true;
  base.vsOutLayout = dxmt9::shaders::fullVSOutLayout();

  std::string translatedRef;
  for (u32 bits = 0; bits < 8u; ++bits) {
    auto ctx = base;
    ctx.x8AlphaOneTextureMask = (bits & 1u) ? 1u : 0u;
    ctx.alphaTestActive = (bits & 2u) != 0u;
    ctx.fogActive = (bits & 4u) != 0u;
    const auto msl = dxmt9::translator::makeTranslatedFragmentSource(ctx.pixelShader, ctx);
    if (bits == 0u) {
      translatedRef = msl;
      checkContains(msl, "dxmt9_fc_x8_mask [[function_constant(0)]]", "translated FC0");
      checkContains(msl, "dxmt9_fc_alpha_test [[function_constant(1)]]", "translated FC1");
      checkContains(msl, "dxmt9_fc_fog [[function_constant(2)]]", "translated FC2");
    } else {
      check(msl == translatedRef,
            "translated PS with useFunctionConstants must have byte-identical L1 MSL");
    }
  }

  // 2. FFP PS with texture0 + Linear fog + useFunctionConstants = true.
  FfpPixelKey ffpKey{};
  ffpKey.stages[0].colorOp = static_cast<u32>(TextureOp::Modulate);
  ffpKey.stages[0].alphaOp = static_cast<u32>(TextureOp::SelectArg1);
  ffpKey.fogMode = FogMode::Linear;
  ffpKey.hash = 0xBEEF0002ull;

  dxmt9::drawshader::ShaderSourceContext ffpBase{};
  ffpBase.textures[0] = true;
  ffpBase.textureTypes[0] = TextureType::TwoD;
  ffpBase.useFunctionConstants = true;
  ffpBase.vsOutLayout = dxmt9::shaders::fullVSOutLayout();

  std::string ffpRef;
  for (u32 bits = 0; bits < 8u; ++bits) {
    auto ctx = ffpBase;
    ctx.x8AlphaOneTextureMask = (bits & 1u) ? 1u : 0u;
    ctx.alphaTestActive = (bits & 2u) != 0u;
    ctx.fogActive = (bits & 4u) != 0u;
    const auto msl = dxmt9::ffp::makeFfpPixelSource(ffpKey, ctx);
    if (bits == 0u) {
      ffpRef = msl;
      checkContains(msl, "dxmt9_fc_x8_mask [[function_constant(0)]]", "FFP FC0");
      checkContains(msl, "dxmt9_fc_alpha_test [[function_constant(1)]]", "FFP FC1");
      checkContains(msl, "dxmt9_fc_fog [[function_constant(2)]]", "FFP FC2");
    } else {
      check(msl == ffpRef,
            "FFP PS with useFunctionConstants must have byte-identical L1 MSL");
    }
  }
}

void runEndToEndTranslationOptTests() {
  std::vector<u32> words;
  words.push_back(makeVersionToken(false, 2u, 0u));
  words.push_back(makeInst(kD3DSIO_DCL, 2u));
  words.push_back(makeDcl(5u, 0u, kD3DSPR_INPUT, 0u));
  words.push_back(makeDst(kD3DSPR_INPUT, 0u));
  emitDef(words, 0u, 0.25f, 0.5f, 0.75f, 1.0f);
  emitDef(words, 1u, 0.5f, 0.25f, 0.25f, 0.5f);
  // Folded: r0 = c0 + c1 = (0.75, 0.75, 1.0, 1.5), sat -> (0.75, 0.75, 1.0, 1.0)
  words.push_back(makeInst(kD3DSIO_ADD, 3u));
  words.push_back(makeDst(kD3DSPR_TEMP, 0u, 0xfu, 1u));
  words.push_back(makeSrc(kD3DSPR_CONST, 0u));
  words.push_back(makeSrc(kD3DSPR_CONST, 1u));
  // Identity MOV: mov r0, r0
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_TEMP, 0u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  // Dead temp r2: mul r2, v0, c0 (never read)
  words.push_back(makeInst(kD3DSIO_MUL, 3u));
  words.push_back(makeDst(kD3DSPR_TEMP, 2u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  words.push_back(makeSrc(kD3DSPR_CONST, 0u));
  // Over-wide write r1.xyzw = add v0, c1; only r1.xy is read.
  words.push_back(makeInst(kD3DSIO_ADD, 3u));
  words.push_back(makeDst(kD3DSPR_TEMP, 1u, 0xfu));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  words.push_back(makeSrc(kD3DSPR_CONST, 1u));
  // Final oC0 = mul r0, r1.xyxx
  words.push_back(makeInst(kD3DSIO_MUL, 3u));
  words.push_back(makeDst(kD3DSPR_COLOROUT, 0u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 0u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 1u, makeSwizzle(0, 1, 0, 0)));
  words.push_back(kD3DSIO_END);

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.pixelShader = makeShaderRef(0xFEED0001ull, words);
  ctx.enableIrOpt = false;
  const auto unoptMsl = dxmt9::translator::makeTranslatedFragmentSource(ctx.pixelShader, ctx);
  ctx.enableIrOpt = true;
  const auto optMsl = dxmt9::translator::makeTranslatedFragmentSource(ctx.pixelShader, ctx);

  check(optMsl.size() < unoptMsl.size(), "enableIrOpt should shorten emitted MSL");
  checkNotContains(optMsl, "r2 =", "dead temp r2 should be eliminated");
  checkNotContains(optMsl, "r0 = r0;", "identity MOV should be eliminated");
  checkContains(optMsl, "r1.xy =", "over-wide r1 write mask should narrow to .xy");
  checkContains(optMsl, "float4(0.75f, 0.75f, 1.0f, 1.0f)", "saturated fold literal expected");

  // Wave 2: half4 FSOut for 8-bpc/fp16 color targets.
  ctx.halfColorOutputMask = 1u;
  const auto halfMsl = dxmt9::translator::makeTranslatedFragmentSource(ctx.pixelShader, ctx);
  checkContains(halfMsl, "half4 color0 [[color(0)]];", "halfColorOutputMask bit 0 should emit half4 color0");
}

void runWave2MovaAndVsOutDceTests() {
  // vs_2_0 shader with MOVA + dead temp r3 + dead specular output oD1.
  std::vector<u32> words;
  words.push_back(makeVersionToken(true, 2u, 0u));
  words.push_back(makeInst(kD3DSIO_DCL, 2u));
  words.push_back(makeDcl(0u, 0u, kD3DSPR_INPUT, 0u));
  words.push_back(makeDst(kD3DSPR_INPUT, 0u));
  // r1 = mov v0 (feeds mova a0.x -> MUST stay live!)
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_TEMP, 1u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  // mova a0.x, r1.x
  words.push_back(makeInst(kD3DSIO_MOVA, 2u));
  words.push_back(makeDst(kD3DSPR_ADDR, 0u, 0x1u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 1u, makeSwizzle(0, 0, 0, 0)));
  // Dead temp r3 = add v0, c0 (MUST be eliminated even though shader uses MOVA!)
  words.push_back(makeInst(kD3DSIO_ADD, 3u));
  words.push_back(makeDst(kD3DSPR_TEMP, 3u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  words.push_back(makeSrc(kD3DSPR_CONST, 0u));
  // Upstream ALU for dead secondaryColor oD1: r2 = mul v0, c1; mov oD1, r2
  words.push_back(makeInst(kD3DSIO_MUL, 3u));
  words.push_back(makeDst(kD3DSPR_TEMP, 2u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  words.push_back(makeSrc(kD3DSPR_CONST, 1u));
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_ATTROUT, 1u));
  words.push_back(makeSrc(kD3DSPR_TEMP, 2u));
  // Live position output: mov oPos, v0
  words.push_back(makeInst(kD3DSIO_MOV, 2u));
  words.push_back(makeDst(kD3DSPR_RASTOUT, 0u));
  words.push_back(makeSrc(kD3DSPR_INPUT, 0u));
  words.push_back(kD3DSIO_END);

  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexShader = makeShaderRef(0xFEED0002ull, words);
  ctx.enableIrOpt = true;
  ctx.vsOutLayout = dxmt9::shaders::minimalVSOutLayout();
  ctx.vsOutLayout.color = false;
  ctx.vsOutLayout.secondaryColor = false;
  ctx.vsOutLayout.fogFactor = false;
  ctx.vsOutLayout.pointSize = false;
  const auto msl = dxmt9::translator::makeTranslatedVertexSource(ctx.vertexShader, ctx);
  checkNotContains(msl, "r3 =", "Pass 2 DCE must run on MOVA shaders and remove dead r3");
  checkNotContains(msl, "r2 =", "VS->PS inter-stage DCE must remove ALU feeding trimmed oD1");
  checkContains(msl, "r1 =", "MOVA source r1 must remain live");
  checkNotContains(msl, "[[point_size]]", "trimmed VSOut without pointSize must omit [[point_size]]");
}

}  // namespace

int main() {
  try {
    runDifferentialVmPropertyTests();
    runPsScalarizationTests();
    runFunctionConstantDedupTests();
    runEndToEndTranslationOptTests();
    runWave2MovaAndVsOutDceTests();
    std::cout << "shader_ir_opt_prop_spec: ALL PASSED\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "shader_ir_opt_prop_spec FAILED: " << ex.what() << "\n";
    return 1;
  }
}
