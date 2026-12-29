// SPDX-License-Identifier: LGPL-2.1-or-later
#include "d3dbc_msl_lowering_abi.h"

#include "dxmt9_shader_test_helpers.hpp"
#include "dxmt9/core.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "resources/policy/dxmt9_segmented_slot_table.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

#include <array>
#include <cstdint>
#include <exception>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::d3d9bc;

constexpr uint32_t kErrInvalidOp = 1u;
constexpr uint32_t kErrDecodeFailed = 2u;
constexpr uint32_t kErrEmptyMsl = 3u;
constexpr uint32_t kErrNonDeterministic = 4u;
constexpr uint32_t kErrCostBudgetExceeded = 5u;
constexpr uint32_t kErrProbeKeyInvariant = 6u;
constexpr uint32_t kErrSlotPublicationInvariant = 7u;

constexpr size_t kMaxMslBytesBudget = 256u * 1024u;
constexpr u32 kDeclUsagePosition = 0u;
constexpr u32 kDeclUsageTexcoord = 5u;

u32 encodeRegisterType(u32 regType) {
  return ((regType & 0x7u) << 28) | (((regType >> 3) & 0x3u) << 11);
}

u32 makeVersionToken(bool vertex, u32 major, u32 minor) {
  return ((vertex ? 0xfffeu : 0xffffu) << 16) | ((major & 0xffu) << 8) | (minor & 0xffu);
}

u32 makeInstructionToken(u32 opcode, u32 operandCount, u32 controls = 0u) {
  return (opcode & 0xffffu) | ((controls & 0xffu) << 16) | ((operandCount & 0xfu) << 24);
}

u32 makeDstToken(u32 regType, u32 regIndex, u32 writeMask = 0xfu) {
  return (1u << 31) | encodeRegisterType(regType) | ((writeMask & 0xfu) << 16) |
         (regIndex & 0x7ffu);
}

u32 makeSrcToken(u32 regType, u32 regIndex, u32 swizzle = 0xe4u, u32 modifier = 0u) {
  return (1u << 31) | encodeRegisterType(regType) | ((modifier & 0xfu) << 24) |
         ((swizzle & 0xffu) << 16) | (regIndex & 0x7ffu);
}

u32 makeDclSemanticToken(u32 usage, u32 usageIndex = 0u) {
  return (1u << 31) | (usage & 0xfu) | ((usageIndex & 0xfu) << 16);
}

u32 makeDclSamplerToken(u32 textureType = 2u) {
  return (1u << 31) | ((textureType & 0xfu) << 27);
}

ShaderRef makeShaderRef(std::span<const u32> words) {
  ShaderBytecode code;
  const auto* first = reinterpret_cast<const u8*>(words.data());
  const auto* last = reinterpret_cast<const u8*>(words.data() + words.size());
  code.bytes.assign(first, last);
  code.hash = hashBytes(std::as_bytes(words));
  return ShaderRef::makeBytecode(0ull, std::move(code));
}

std::vector<u32> buildStructuredVertexShader(const Dxmt9ShaderLoweringCommand& cmd) {
  const u32 major = (cmd.major == 2u) ? 2u : 3u;
  const u32 reg = cmd.reg_index % 12u;
  std::vector<u32> words;
  words.push_back(makeVersionToken(true, major, 0u));

  words.push_back(makeInstructionToken(kD3DSIO_DCL, 2u));
  words.push_back(makeDclSemanticToken(kDeclUsagePosition, 0u));
  words.push_back(makeDstToken(kD3DSPR_INPUT, 0u));

  words.push_back(makeInstructionToken(kD3DSIO_DCL, 2u));
  words.push_back(makeDclSemanticToken(kDeclUsageTexcoord, 0u));
  words.push_back(makeDstToken(kD3DSPR_INPUT, 1u));

  if (major >= 3u) {
    words.push_back(makeInstructionToken(kD3DSIO_DCL, 2u));
    words.push_back(makeDclSemanticToken(kDeclUsagePosition, 0u));
    words.push_back(makeDstToken(kD3DSPR_TEXCRDOUT, 0u));

    words.push_back(makeInstructionToken(kD3DSIO_DCL, 2u));
    words.push_back(makeDclSemanticToken(kDeclUsageTexcoord, 0u));
    words.push_back(makeDstToken(kD3DSPR_TEXCRDOUT, 1u));
  }

  if ((cmd.flags & 1u) != 0u) {
    words.push_back(makeInstructionToken(kD3DSIO_DEF, 5u));
    words.push_back(makeDstToken(kD3DSPR_CONST, reg + 8u));
    words.push_back(0x3f800000u);
    words.push_back(0x3f000000u);
    words.push_back(0x3e800000u);
    words.push_back(0x3f800000u);
  }

  words.push_back(makeInstructionToken(kD3DSIO_MUL, 3u));
  words.push_back(makeDstToken(kD3DSPR_TEMP, 0u));
  words.push_back(makeSrcToken(kD3DSPR_INPUT, 0u));
  words.push_back(makeSrcToken(kD3DSPR_CONST, reg));

  switch (cmd.opcode_kind % 4u) {
    case 0u:
      words.push_back(makeInstructionToken(kD3DSIO_ADD, 3u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 1u));
      words.push_back(makeSrcToken(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrcToken(kD3DSPR_CONST, (reg + 1u) % 16u));
      break;
    case 1u:
      words.push_back(makeInstructionToken(kD3DSIO_MAD, 4u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 1u));
      words.push_back(makeSrcToken(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrcToken(kD3DSPR_CONST, (reg + 1u) % 16u));
      words.push_back(makeSrcToken(kD3DSPR_CONST, (reg + 2u) % 16u));
      break;
    case 2u:
      words.push_back(makeInstructionToken(kD3DSIO_DP4, 3u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 1u, 0x1u));
      words.push_back(makeSrcToken(kD3DSPR_INPUT, 0u));
      words.push_back(makeSrcToken(kD3DSPR_CONST, reg));
      words.push_back(makeInstructionToken(kD3DSIO_MOV, 2u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 1u, 0xeu));
      words.push_back(makeSrcToken(kD3DSPR_TEMP, 0u));
      break;
    default:
      words.push_back(makeInstructionToken(kD3DSIO_RSQ, 2u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 1u, 0x1u));
      words.push_back(makeSrcToken(kD3DSPR_TEMP, 0u, 0x00u));
      words.push_back(makeInstructionToken(kD3DSIO_MOV, 2u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 1u, 0xeu));
      words.push_back(makeSrcToken(kD3DSPR_TEMP, 0u));
      break;
  }

  const u32 posRegKind = (major >= 3u) ? kD3DSPR_TEXCRDOUT : kD3DSPR_RASTOUT;
  words.push_back(makeInstructionToken(kD3DSIO_MOV, 2u));
  words.push_back(makeDstToken(posRegKind, 0u));
  words.push_back(makeSrcToken(kD3DSPR_TEMP, 1u));

  const u32 tcIndex = (major >= 3u) ? 1u : 0u;
  words.push_back(makeInstructionToken(kD3DSIO_MOV, 2u));
  words.push_back(makeDstToken(kD3DSPR_TEXCRDOUT, tcIndex));
  words.push_back(makeSrcToken(kD3DSPR_INPUT, 1u));

  words.push_back(kD3DSIO_END);
  return words;
}

std::vector<u32> buildStructuredPixelShader(const Dxmt9ShaderLoweringCommand& cmd) {
  const u32 major = (cmd.major == 2u) ? 2u : 3u;
  const u32 reg = cmd.reg_index % 8u;
  const u32 sampler = (cmd.reg_index >> 3u) % 4u;
  std::vector<u32> words;
  words.push_back(makeVersionToken(false, major, 0u));

  words.push_back(makeInstructionToken(kD3DSIO_DCL, 2u));
  words.push_back(makeDclSemanticToken(kDeclUsageTexcoord, 0u));
  words.push_back(makeDstToken(kD3DSPR_INPUT, 0u));

  words.push_back(makeInstructionToken(kD3DSIO_DCL, 2u));
  words.push_back(makeDclSamplerToken(2u));
  words.push_back(makeDstToken(kD3DSPR_SAMPLER, sampler));

  const u32 texControls = (cmd.flags & 1u) != 0u
                              ? kD3DSI_TEXLD_PROJECT
                              : ((cmd.flags & 2u) != 0u ? kD3DSI_TEXLD_BIAS : 0u);
  words.push_back(makeInstructionToken(kD3DSIO_TEX, 3u, texControls));
  words.push_back(makeDstToken(kD3DSPR_TEMP, 0u));
  words.push_back(makeSrcToken(kD3DSPR_INPUT, 0u));
  words.push_back(makeSrcToken(kD3DSPR_SAMPLER, sampler));

  switch (cmd.opcode_kind % 4u) {
    case 0u:
      words.push_back(makeInstructionToken(kD3DSIO_MUL, 3u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 1u));
      words.push_back(makeSrcToken(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrcToken(kD3DSPR_CONST, reg));
      break;
    case 1u:
      words.push_back(makeInstructionToken(kD3DSIO_LRP, 4u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 1u));
      words.push_back(makeSrcToken(kD3DSPR_CONST, reg));
      words.push_back(makeSrcToken(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrcToken(kD3DSPR_CONST, (reg + 1u) % 8u));
      break;
    case 2u:
      words.push_back(makeInstructionToken(kD3DSIO_TEXKILL, 1u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 0u));
      words.push_back(makeInstructionToken(kD3DSIO_ADD, 3u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 1u));
      words.push_back(makeSrcToken(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrcToken(kD3DSPR_CONST, reg));
      break;
    default:
      words.push_back(makeInstructionToken(kD3DSIO_CMP, 4u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 1u));
      words.push_back(makeSrcToken(kD3DSPR_TEMP, 0u));
      words.push_back(makeSrcToken(kD3DSPR_CONST, reg));
      words.push_back(makeSrcToken(kD3DSPR_CONST, (reg + 2u) % 8u));
      break;
  }

  words.push_back(makeInstructionToken(kD3DSIO_MOV, 2u));
  words.push_back(makeDstToken(kD3DSPR_COLOROUT, 0u));
  words.push_back(makeSrcToken(kD3DSPR_TEMP, 1u));

  words.push_back(kD3DSIO_END);
  return words;
}

std::vector<u32> buildAdversarialBytecode(const Dxmt9ShaderLoweringCommand& cmd) {
  const bool vertex = (cmd.stage & 1u) == 0u;
  std::vector<u32> words;
  switch (cmd.opcode_kind % 6u) {
    case 0u:
      // Empty / truncated header
      if ((cmd.flags & 1u) != 0u) {
        words.push_back(makeVersionToken(vertex, 3u, 0u));
      }
      return words;
    case 1u:
      // Invalid magic / unsupported SM4-like version
      words.push_back((0xdead0000u) | (cmd.seed & 0xffffu));
      words.push_back(kD3DSIO_END);
      return words;
    case 2u:
      // Truncated operand stream before END
      words.push_back(makeVersionToken(vertex, 3u, 0u));
      words.push_back(makeInstructionToken(kD3DSIO_MAD, 4u));
      words.push_back(makeDstToken(kD3DSPR_TEMP, 0u));
      return words;
    case 3u:
      // Unsupported TEMPFLOAT16 / LABEL register kind
      words.push_back(makeVersionToken(vertex, 3u, 0u));
      words.push_back(makeInstructionToken(kD3DSIO_MOV, 2u));
      words.push_back(
          makeDstToken((cmd.flags & 1u) != 0u ? kD3DSPR_TEMPFLOAT16 : kD3DSPR_LABEL, 0u));
      words.push_back(makeSrcToken(kD3DSPR_CONST, 0u));
      words.push_back(kD3DSIO_END);
      return words;
    case 4u:
      // Oversized comment token extending past EOF
      words.push_back(makeVersionToken(vertex, 2u, 0u));
      words.push_back(kD3DSIO_COMMENT | (0x7fffu << 16));
      words.push_back(0x12345678u);
      return words;
    default: {
      // Mutated pseudo-random word stream with plausible version header
      words.push_back(makeVersionToken(vertex, 3u, 0u));
      uint64_t x = cmd.seed ? cmd.seed : 0x9e3779b97f4a7c15ull;
      const size_t n = 4u + (cmd.reg_index % 12u);
      for (size_t i = 0; i < n; ++i) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        words.push_back(static_cast<u32>(x));
      }
      if ((cmd.flags & 2u) != 0u) {
        words.push_back(kD3DSIO_END);
      }
      return words;
    }
  }
}

struct LoweringModelState {
  ShaderRef active_vs;
  ShaderRef active_ps;
  bool has_vs = false;
  bool has_ps = false;
  dxmt9::detail::SegmentedImmutableSlotTable<u64, 8u, uint8_t> slot_table;
  std::vector<u64> expected_slots;

  void reset() {
    has_vs = false;
    has_ps = false;
    active_vs = ShaderRef{};
    active_ps = ShaderRef{};
    expected_slots.clear();
  }
};

}  // namespace

Dxmt9ShaderLoweringResult dxmt9_ephyra_run_d3dbc_msl(const Dxmt9ShaderLoweringCommand* commands,
                                                     size_t count) {
  Dxmt9ShaderLoweringResult res{};
  LoweringModelState model;

  for (size_t i = 0; i < count; ++i) {
    const auto& cmd = commands[i];
    res.steps += 1u;

    switch (cmd.op) {
      case 0u: {
        model.reset();
        break;
      }
      case 1u: {
        const auto words = buildStructuredVertexShader(cmd);
        const auto shader = makeShaderRef(words);
        DrawDesc desc{};
        desc.vertexShader = shader;
        try {
          const auto mod = dxmt9::translator::test::decodeD3DBytecodeForTest(shader, true, desc);
          if (mod.stage != D3DShaderStage::Vertex || mod.instructions.empty()) {
            res.error = kErrDecodeFailed;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          auto ctx = dxmt9::drawshader::makeShaderSourceContext(desc);
          ctx.samplerLodBias = (cmd.flags & 4u) != 0u;
          const auto msl0 = dxmt9::translator::makeTranslatedVertexSource(shader, ctx);
          const auto msl1 = dxmt9::translator::makeTranslatedVertexSource(shader, ctx);
          if (!msl0 || !msl1) {
            res.error = kErrDecodeFailed;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          if (msl0->empty() || msl0->find("vertex ") == std::string::npos) {
            res.error = kErrEmptyMsl;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          if (*msl0 != *msl1) {
            res.error = kErrNonDeterministic;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          if (msl0->size() > kMaxMslBytesBudget) {
            res.error = kErrCostBudgetExceeded;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          if (msl0->size() > res.max_msl_bytes) {
            res.max_msl_bytes = msl0->size();
          }
        } catch (const std::exception&) {
          res.error = kErrDecodeFailed;
          res.failed_step = static_cast<uint32_t>(i);
          return res;
        }
        model.active_vs = shader;
        model.has_vs = true;
        res.vertex_translations += 1u;
        break;
      }
      case 2u: {
        const auto words = buildStructuredPixelShader(cmd);
        const auto shader = makeShaderRef(words);
        DrawDesc desc{};
        desc.pixelShader = shader;
        try {
          const auto mod = dxmt9::translator::test::decodeD3DBytecodeForTest(shader, false, desc);
          if (mod.stage != D3DShaderStage::Pixel || mod.instructions.empty()) {
            res.error = kErrDecodeFailed;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          auto ctx = dxmt9::drawshader::makeShaderSourceContext(desc);
          ctx.samplerLodBias = (cmd.flags & 4u) != 0u;
          const auto msl0 = dxmt9::translator::makeTranslatedFragmentSource(shader, ctx);
          const auto msl1 = dxmt9::translator::makeTranslatedFragmentSource(shader, ctx);
          (void)dxmt9::translator::collectTranslatedFragmentVaryingLiveness(shader, ctx);
          if (!msl0 || !msl1) {
            res.error = kErrDecodeFailed;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          if (msl0->empty() || msl0->find("fragment ") == std::string::npos) {
            res.error = kErrEmptyMsl;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          if (*msl0 != *msl1) {
            res.error = kErrNonDeterministic;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          if (msl0->size() > kMaxMslBytesBudget) {
            res.error = kErrCostBudgetExceeded;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          if (msl0->size() > res.max_msl_bytes) {
            res.max_msl_bytes = msl0->size();
          }
        } catch (const std::exception&) {
          res.error = kErrDecodeFailed;
          res.failed_step = static_cast<uint32_t>(i);
          return res;
        }
        model.active_ps = shader;
        model.has_ps = true;
        res.fragment_translations += 1u;
        break;
      }
      case 3u: {
        if (!model.has_vs) {
          model.active_vs = makeShaderRef(buildStructuredVertexShader(cmd));
          model.has_vs = true;
        }
        if (!model.has_ps) {
          model.active_ps = makeShaderRef(buildStructuredPixelShader(cmd));
          model.has_ps = true;
        }
        DrawDesc desc{};
        desc.vertexShader = model.active_vs;
        desc.pixelShader = model.active_ps;
        try {
          auto ctx = dxmt9::drawshader::makeShaderSourceContext(desc);
          ctx.samplerLodBias = (cmd.flags & 1u) != 0u;
          const auto liveness =
              dxmt9::translator::collectTranslatedFragmentVaryingLiveness(model.active_ps, ctx);
          const auto vs0 = dxmt9::translator::makeTranslatedVertexSource(model.active_vs, ctx);
          const auto ps0 = dxmt9::translator::makeTranslatedFragmentSource(model.active_ps, ctx);
          const auto vs1 = dxmt9::translator::makeTranslatedVertexSource(model.active_vs, ctx);
          const auto ps1 = dxmt9::translator::makeTranslatedFragmentSource(model.active_ps, ctx);
          (void)liveness;
          if (!vs0 || !ps0 || !vs1 || !ps1) {
            res.error = kErrDecodeFailed;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          if (vs0->empty() || ps0->empty()) {
            res.error = kErrEmptyMsl;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          if (*vs0 != *vs1 || *ps0 != *ps1) {
            res.error = kErrNonDeterministic;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          if (vs0->size() + ps0->size() > 2u * kMaxMslBytesBudget) {
            res.error = kErrCostBudgetExceeded;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
        } catch (const std::exception&) {
          res.error = kErrDecodeFailed;
          res.failed_step = static_cast<uint32_t>(i);
          return res;
        }
        res.paired_translations += 1u;
        break;
      }
      case 4u: {
        const auto words = buildAdversarialBytecode(cmd);
        const auto shader = makeShaderRef(words);
        const bool isVertex = (cmd.stage & 1u) == 0u;
        DrawDesc desc{};
        if (isVertex) {
          desc.vertexShader = shader;
        } else {
          desc.pixelShader = shader;
        }
        res.adversarial_inputs += 1u;
        try {
          (void)dxmt9::translator::test::decodeD3DBytecodeForTest(shader, isVertex, desc);
          const auto ctx = dxmt9::drawshader::makeShaderSourceContext(desc);
          const auto msl = isVertex ? dxmt9::translator::makeTranslatedVertexSource(shader, ctx)
                                    : dxmt9::translator::makeTranslatedFragmentSource(shader, ctx);
          if (!msl) {
            res.adversarial_rejected += 1u;
          } else if (msl->size() > kMaxMslBytesBudget) {
            res.error = kErrCostBudgetExceeded;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
        } catch (const std::exception&) {
          res.adversarial_rejected += 1u;
        }
        break;
      }
      case 5u: {
        // DrawPsoIdentity + PsoSlotPublication checks
        dxmt9::pipeline::ShaderVariantKey key{};
        key.hash = cmd.seed ^ 0xa5a5a5a55a5a5a5aull;
        key.vertexSourceHash = 0x1111222233334444ull ^ cmd.seed;
        key.fragmentSourceHash = 0x5555666677778888ull ^ cmd.seed;
        key.debugEnvKey = dxmt9::pipeline::makeShaderSourceDebugEnvKey(
            /*trimUnusedVaryings=*/(cmd.flags & 1u) != 0u,
            /*forceFullscreenVertex=*/(cmd.flags & 2u) != 0u,
            /*flipTranslatedVertexY=*/false,
            /*forceFragmentShaderColor=*/false,
            /*disableAlphaTest=*/(cmd.flags & 4u) != 0u,
            /*disableFog=*/(cmd.flags & 8u) != 0u,
            /*forceTextureWhite=*/false,
            /*forceSampledDepthWhite=*/false,
            /*fragmentMode=*/std::string_view{},
            /*forcePixelVFlip=*/false,
            /*debugFfpUv=*/false,
            /*debugFfpTexture=*/false,
            /*debugFfpAlpha=*/false);
        key.textured = (cmd.flags & 1u) != 0u;
        key.textureMask = cmd.reg_index & 0xffu;
        key.sampledDepthTextureMask = (cmd.flags >> 1u) & 0xfu;
        key.fogActive = (cmd.flags & 8u) != 0u;
        key.alphaTestActive = (cmd.flags & 1u) != 0u;

        const auto probe = dxmt9::pipeline::makeShaderVariantProbeKey(key);
        auto expectedProbe = probe;
        dxmt9::pipeline::finalizeShaderVariantKeyHash(expectedProbe);
        auto keyAltSrc = key;
        keyAltSrc.vertexSourceHash ^= 0xdeadbeef01020304ull;
        keyAltSrc.fragmentSourceHash ^= 0x05060708cafebabeull;
        const auto probeAlt = dxmt9::pipeline::makeShaderVariantProbeKey(keyAltSrc);
        if (probe.vertexSourceHash != 0u || probe.fragmentSourceHash != 0u ||
            probe.hash != expectedProbe.hash || probe.hash != probeAlt.hash ||
            probe.debugEnvKey != key.debugEnvKey || probe.textured != key.textured ||
            probe.textureMask != key.textureMask ||
            probe.sampledDepthTextureMask != key.sampledDepthTextureMask ||
            probe.fogActive != key.fogActive || probe.alphaTestActive != key.alphaTestActive) {
          res.error = kErrProbeKeyInvariant;
          res.failed_step = static_cast<uint32_t>(i);
          return res;
        }

        const u64 slotValue = probe.hash ^ (static_cast<u64>(probe.textureMask) << 8u);
        const size_t beforeSize = model.slot_table.size();
        const auto slot = model.slot_table.append(slotValue);
        if (beforeSize >= decltype(model.slot_table)::kCapacity) {
          if (slot.has_value() || model.slot_table.size() != beforeSize) {
            res.error = kErrSlotPublicationInvariant;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
        } else {
          if (!slot.has_value() || *slot != static_cast<uint8_t>(beforeSize) ||
              model.slot_table.size() != beforeSize + 1u) {
            res.error = kErrSlotPublicationInvariant;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
          model.expected_slots.push_back(slotValue);
          res.pso_slots_published += 1u;
        }
        // Check published immutability & out-of-range safety
        if (model.slot_table.lookup(decltype(model.slot_table)::kInvalidIndex) != nullptr) {
          res.error = kErrSlotPublicationInvariant;
          res.failed_step = static_cast<uint32_t>(i);
          return res;
        }
        if (!model.expected_slots.empty()) {
          const uint8_t probeIdx =
              static_cast<uint8_t>(cmd.reg_index % model.expected_slots.size());
          const u64* found = model.slot_table.lookup(probeIdx);
          if (!found || *found != model.expected_slots[probeIdx]) {
            res.error = kErrSlotPublicationInvariant;
            res.failed_step = static_cast<uint32_t>(i);
            return res;
          }
        }
        break;
      }
      default:
        res.error = kErrInvalidOp;
        res.failed_step = static_cast<uint32_t>(i);
        return res;
    }
  }

  return res;
}
