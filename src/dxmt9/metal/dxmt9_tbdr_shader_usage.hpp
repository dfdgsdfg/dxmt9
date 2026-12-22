#pragma once

// @formal-binding: domain=pass_lowering lean=Dxmt9CrossValidator.ShaderUsageFacts

// Pure static shader-usage analysis consumed by Metal 4 TBDR pass planning,
// subpass fusion, fullscreen-overwrite witnesses, and fragmentless-depth gates.
// Keeps exact soundness parity with `Dxmt9CrossValidator.ShaderUsageFacts`:
//   - PS `psWrittenColorMask` ignores predicated writes and stops scanning at
//     `LABEL` or top-level (`cfDepth == 0`) `RET`/`BREAK`/`BREAKC`/`BREAKP`.
//   - VS `vsIsDirectNdcPassThrough` / `vsPassthroughTexcoord` reject shaders
//     with `LABEL`/`RET`/`BREAK`/`BREAKC`/`BREAKP` or any predicated op.

#include "dxmt9_tbdr_ps_coord_proof.hpp"
#include "shader/dxmt9_d3d9_bytecode.hpp"
#include "shader/dxmt9_shader_decoder.hpp"
#include "shader/dxmt9_shader_translator.hpp"
#include "shader/dxmt9_shader_varying_linkage.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace dxmt9::direct_wire {

struct TbdrShaderUsageFacts {
  std::uint32_t samplerMask = 0u;
  bool readsFfpPs = false;
  bool psWritesDepth = false;
  bool psUsesDiscard = false;
  std::uint8_t psWrittenColorMask = 0u;
  shaders::ProgrammableVertexDclSemantics vertexInputs{};
  std::array<PsSamplerTileCoordProof, 16> psTileCoordProofs{};
  bool vsIsDirectNdcPassThrough = false;
  std::array<std::int8_t, 8> vsPassthroughTexcoord{-1, -1, -1, -1, -1, -1, -1, -1};
};

inline TbdrShaderUsageFacts analyzeShaderUsageForTbdr(const d3d9bc::ShaderIR& module, bool vertex) {
  using namespace translator::detail_;
  using namespace d3d9bc;

  TbdrShaderUsageFacts out{};
  std::uint32_t samplerMask = 0u;
  if (!vertex) {
    const auto samplers = collectPixelSamplerUsage(module, {});
    const std::size_t limit = std::min<std::size_t>(samplers.size(), core::kMaxFragmentSamplers);
    for (std::size_t s = 0u; s < limit; ++s) {
      if (!samplers[s]) continue;
      samplerMask |= (1u << s);
    }
    std::array<std::uint8_t, 4> writtenColorChans{};
    std::uint32_t cfDepth = 0u;
    bool stopped = false;
    for (const auto& instruction : module.instructions) {
      const bool isBlockEnter =
          (instruction.opcode == kD3DSIO_IF || instruction.opcode == kD3DSIO_IFC ||
           instruction.opcode == kD3DSIO_LOOP || instruction.opcode == kD3DSIO_REP ||
           instruction.opcode == kD3DSIO_CALL || instruction.opcode == kD3DSIO_CALLNZ ||
           instruction.opcode == kDXMT9_INTERNAL_CALL_BEGIN);
      const bool isBlockExit =
          (instruction.opcode == kD3DSIO_ENDIF || instruction.opcode == kD3DSIO_ENDLOOP ||
           instruction.opcode == kD3DSIO_ENDREP ||
           instruction.opcode == kDXMT9_INTERNAL_CALL_END);
      const bool isEarlyExit =
          (instruction.opcode == kD3DSIO_RET || instruction.opcode == kD3DSIO_BREAK ||
           instruction.opcode == kD3DSIO_BREAKC || instruction.opcode == kD3DSIO_BREAKP ||
           instruction.opcode == kDXMT9_INTERNAL_CALL_RET);
      const std::uint32_t nextCfDepth =
          isBlockEnter ? (cfDepth + 1u)
                       : (isBlockExit ? (cfDepth > 0u ? cfDepth - 1u : 0u) : cfDepth);
      const bool nextStopped =
          stopped || instruction.opcode == kD3DSIO_LABEL || (cfDepth == 0u && isEarlyExit);

      if (instruction.opcode == kD3DSIO_TEXBEM || instruction.opcode == kD3DSIO_TEXBEML ||
          instruction.opcode == kD3DSIO_BEM) {
        out.readsFfpPs = true;
      }
      if (instruction.opcode == kD3DSIO_TEXKILL) {
        out.psUsesDiscard = true;
      }
      if (instruction.opcode == kD3DSIO_TEXDEPTH || instruction.opcode == kD3DSIO_TEXM3x2DEPTH) {
        out.psWritesDepth = true;
      }
      if (opcodeWritesFirstOperand(instruction.opcode) && !instruction.operands.empty()) {
        const auto dst = decodeRegisterRef(instruction.operands[0], module.stage);
        if (dst.kind == D3DRegisterKind::DepthOut) {
          out.psWritesDepth = true;
        } else if (!stopped && cfDepth == 0u && !instruction.predicated) {
          if (module.major <= 1u) {
            if (dst.kind == D3DRegisterKind::Temp && dst.index == 0u) {
              writtenColorChans[0] |=
                  static_cast<std::uint8_t>(decodeWriteMask(instruction.operands[0]) & 0xfu);
            }
          } else if (dst.kind == D3DRegisterKind::ColorOut && dst.index < 4u) {
            writtenColorChans[dst.index] |=
                static_cast<std::uint8_t>(decodeWriteMask(instruction.operands[0]) & 0xfu);
          }
        }
      }
      cfDepth = nextCfDepth;
      stopped = nextStopped;
    }
    if (module.major <= 1u) {
      out.psWrittenColorMask = (writtenColorChans[0] == 0xfu) ? 1u : 0u;
    } else {
      for (std::uint8_t c = 0u; c < 4u; ++c) {
        if (writtenColorChans[c] == 0xfu) {
          out.psWrittenColorMask |= static_cast<std::uint8_t>(1u << c);
        }
      }
    }
    out.psTileCoordProofs = analyzePixelShaderTileCoords(module);
  } else {
    std::array<std::int8_t, 16> vsOutSemantic{};
    vsOutSemantic.fill(-1);  // -2 = POSITION, 0..7 = TEXCOORD[k]
    bool vsHasControlFlow = false;
    bool vsPosDirectOk = false;
    bool vsPosTouched = false;
    std::array<std::int8_t, 8> vsPassTc{};
    vsPassTc.fill(-1);  // -1 = unseen, 0..7 = direct input TC, -2 = disqualified
    for (const auto& instruction : module.instructions) {
      if (instruction.opcode == kD3DSIO_DCL && instruction.operands.size() >= 2u) {
        const u32 semanticToken = instruction.operands[0];
        const auto dst = decodeRegisterRef(instruction.operands[1], module.stage);
        const u32 usage = (semanticToken & kD3DSP_DCL_USAGE_MASK) >> kD3DSP_DCL_USAGE_SHIFT;
        const u32 usageIdx =
            (semanticToken & kD3DSP_DCL_USAGEINDEX_MASK) >> kD3DSP_DCL_USAGEINDEX_SHIFT;
        if (dst.kind == D3DRegisterKind::Input && dst.index < 16u) {
          out.vertexInputs.dclMask |= static_cast<std::uint16_t>(1u << dst.index);
          out.vertexInputs.usage[dst.index] = static_cast<std::uint8_t>(usage);
          out.vertexInputs.usageIndex[dst.index] = static_cast<std::uint8_t>(usageIdx);
          out.vertexInputs.valid = true;
        } else if (module.major >= 3u && dst.kind == D3DRegisterKind::TexCoordOut &&
                   dst.index < 16u) {
          if (usage == kD3DDeclUsagePosition && usageIdx == 0u) {
            vsOutSemantic[dst.index] = -2;
          } else if (usage == kD3DDeclUsageTexcoord && usageIdx < 8u) {
            vsOutSemantic[dst.index] = static_cast<std::int8_t>(usageIdx);
          }
        }
        continue;
      }
      if (instruction.predicated || instruction.opcode == kD3DSIO_IF ||
          instruction.opcode == kD3DSIO_IFC || instruction.opcode == kD3DSIO_LOOP ||
          instruction.opcode == kD3DSIO_REP || instruction.opcode == kD3DSIO_CALL ||
          instruction.opcode == kD3DSIO_CALLNZ || instruction.opcode == kD3DSIO_LABEL ||
          instruction.opcode == kD3DSIO_RET || instruction.opcode == kD3DSIO_BREAK ||
          instruction.opcode == kD3DSIO_BREAKC || instruction.opcode == kD3DSIO_BREAKP ||
          instruction.opcode == kDXMT9_INTERNAL_CALL_BEGIN ||
          instruction.opcode == kDXMT9_INTERNAL_CALL_END ||
          instruction.opcode == kDXMT9_INTERNAL_CALL_RET) {
        vsHasControlFlow = true;
      }
      if (instruction.opcode != kD3DSIO_COMMENT && instruction.opcode != kD3DSIO_PHASE &&
          instruction.opcode != kD3DSIO_DEF && instruction.opcode != kD3DSIO_DEFI &&
          instruction.opcode != kD3DSIO_DEFB) {
        const size_t firstSrc = opcodeWritesFirstOperand(instruction.opcode) ? 1u : 0u;
        for (size_t i = firstSrc; i < instruction.operands.size(); ++i) {
          const auto reg = decodeRegisterRef(instruction.operands[i], module.stage);
          if (reg.kind != D3DRegisterKind::Input) continue;
          if (i < instruction.relAddrTokens.size() && instruction.relAddrTokens[i] != 0u) {
            out.vertexInputs.indexedInputRead = true;
          }
          if (reg.index < 16u) {
            out.vertexInputs.readMask |= static_cast<std::uint16_t>(1u << reg.index);
          }
        }
        if (opcodeWritesFirstOperand(instruction.opcode) && !instruction.operands.empty()) {
          const u32 dstTok = instruction.operands[0];
          const auto dst = decodeRegisterRef(dstTok, module.stage);
          const bool isPosOut = (dst.kind == D3DRegisterKind::RastOut && dst.index == 0u) ||
                                (module.major >= 3u && dst.kind == D3DRegisterKind::TexCoordOut &&
                                 dst.index < 16u && vsOutSemantic[dst.index] == -2);
          std::int8_t outTc = -1;
          if (module.major < 3u && dst.kind == D3DRegisterKind::TexCoordOut && dst.index < 8u) {
            outTc = static_cast<std::int8_t>(dst.index);
          } else if (module.major >= 3u && dst.kind == D3DRegisterKind::TexCoordOut &&
                     dst.index < 16u && vsOutSemantic[dst.index] >= 0) {
            outTc = vsOutSemantic[dst.index];
          }
          if (isPosOut) {
            bool ok = false;
            if (!vsPosTouched && instruction.opcode == kD3DSIO_MOV &&
                instruction.operands.size() >= 2u && decodeDestModifier(dstTok) == 0u &&
                (decodeWriteMask(dstTok) & 0xfu) == 0xfu) {
              const u32 srcTok = instruction.operands[1];
              const auto src = decodeRegisterRef(srcTok, module.stage);
              const auto swiz = decodeSwizzle(srcTok);
              if (src.kind == D3DRegisterKind::Input && src.index < 16u &&
                  (out.vertexInputs.dclMask & (1u << src.index)) != 0u &&
                  out.vertexInputs.usage[src.index] == kD3DDeclUsagePosition &&
                  out.vertexInputs.usageIndex[src.index] == 0u &&
                  decodeSourceModifier(srcTok) == 0u && swiz[0] == 0u && swiz[1] == 1u &&
                  swiz[2] == 2u && swiz[3] == 3u) {
                ok = true;
              }
            }
            vsPosTouched = true;
            vsPosDirectOk = ok;
          } else if (outTc >= 0 && outTc < 8) {
            bool ok = false;
            std::int8_t srcTc = -1;
            if (vsPassTc[outTc] == -1 && instruction.opcode == kD3DSIO_MOV &&
                instruction.operands.size() >= 2u && decodeDestModifier(dstTok) == 0u &&
                (decodeWriteMask(dstTok) & 0x3u) == 0x3u) {
              const u32 srcTok = instruction.operands[1];
              const auto src = decodeRegisterRef(srcTok, module.stage);
              const auto swiz = decodeSwizzle(srcTok);
              if (src.kind == D3DRegisterKind::Input && src.index < 16u &&
                  (out.vertexInputs.dclMask & (1u << src.index)) != 0u &&
                  out.vertexInputs.usage[src.index] == kD3DDeclUsageTexcoord &&
                  out.vertexInputs.usageIndex[src.index] < 8u &&
                  decodeSourceModifier(srcTok) == 0u && swiz[0] == 0u && swiz[1] == 1u) {
                srcTc = static_cast<std::int8_t>(out.vertexInputs.usageIndex[src.index]);
                ok = true;
              }
            }
            vsPassTc[outTc] = ok ? srcTc : static_cast<std::int8_t>(-2);
          }
        }
      }
      if (!isTextureSampleOpcode(instruction.opcode)) continue;
      const u32 s = textureSamplerIndex(instruction, module.stage);
      if (s < core::kMaxVertexTextureSamplers) {
        samplerMask |= (1u << (core::kVertexTextureSampler0 + s));
      }
    }
    if (!vsHasControlFlow && !out.vertexInputs.indexedInputRead && samplerMask == 0u &&
        vsPosDirectOk) {
      out.vsIsDirectNdcPassThrough = true;
      for (std::size_t t = 0u; t < 8u; ++t) {
        out.vsPassthroughTexcoord[t] =
            (vsPassTc[t] >= 0) ? vsPassTc[t] : static_cast<std::int8_t>(-1);
      }
    }
  }
  out.samplerMask = samplerMask;
  return out;
}

}  // namespace dxmt9::direct_wire
