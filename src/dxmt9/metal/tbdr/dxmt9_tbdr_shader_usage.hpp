#pragma once

// @formal-binding: domain=pass_lowering lean=Dxmt9CrossValidator.ShaderUsageFacts

// Pure static shader-usage analysis consumed by Metal 4 TBDR pass planning,
// subpass fusion, fullscreen-overwrite witnesses, and fragmentless-depth gates.
// Keeps exact soundness parity with `Dxmt9CrossValidator.ShaderUsageFacts`:
//   - PS `psWrittenColorMask` ignores predicated writes and stops scanning at
//     `LABEL` or top-level (`cfDepth == 0`) `RET`/`BREAK`/`BREAKC`/`BREAKP`.
//   - VS `vsIsDirectNdcPassThrough` / `vsPassthroughTexcoord` reject shaders
//     with `LABEL`/`RET`/`BREAK`/`BREAKC`/`BREAKP` or any predicated op.

#include "metal/tbdr/dxmt9_tbdr_ps_coord_proof.hpp"
#include "metal/tbdr/dxmt9_tbdr_subpass_fusion.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"
#include "shader/abi/dxmt9_shader_varying_linkage.hpp"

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
  VsPosTransform vsPosTransform{};
  std::array<std::int8_t, 8> vsPassthroughTexcoord{-1, -1, -1, -1, -1, -1, -1, -1};
  std::uint8_t vsPassthroughTexcoordZWMask = 0u;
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
           instruction.opcode == kD3DSIO_ENDREP || instruction.opcode == kDXMT9_INTERNAL_CALL_END);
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
    struct TempColAcc {
      bool valid = false;
      std::uint8_t axisMask = 0u;
      std::array<std::uint16_t, 4> regs{};
    };
    struct RowAcc {
      std::uint8_t mask = 0u;
      bool usesW1 = false;
      std::array<std::uint16_t, 4> regs{};
    };
    static constexpr std::uint32_t kF32OneBits = 0x3f800000u;
    static constexpr std::uint32_t kF32ZeroBits = 0x00000000u;
    std::array<std::int8_t, 16> vsOutSemantic{};
    vsOutSemantic.fill(-1);  // -2 = POSITION, 0..7 = TEXCOORD[k]
    std::array<bool, 256> hasDef{};
    std::array<std::array<std::uint32_t, 4>, 256> defBits{};
    bool vsHasControlFlow = false;
    bool vsHasTextureSample = false;
    bool vsPosTouched = false;
    VsPosTransform vsPosXform{};
    RowAcc posRow{};
    std::array<TempColAcc, 32> tempCol{};
    std::array<RowAcc, 32> tempRow{};
    std::array<bool, 32> tempIsPosW1{};
    std::array<std::int8_t, 8> vsPassTc{};
    vsPassTc.fill(-1);  // -1 = unseen, 0..7 = direct input TC, -2 = disqualified
    std::array<std::int8_t, 8> vsPassTcReg{};
    vsPassTcReg.fill(-1);
    std::array<std::int8_t, 8> vsPassTcZwReg{};
    vsPassTcZwReg.fill(-1);

    auto relAddrZero = [](const D3DDecodedInstruction& inst, size_t opIdx) noexcept -> bool {
      return opIdx >= inst.relAddrTokens.size() || inst.relAddrTokens[opIdx] == 0u;
    };
    auto isCleanPosInput = [&](const D3DDecodedInstruction& inst, size_t opIdx) noexcept -> bool {
      if (opIdx >= inst.operands.size() || !relAddrZero(inst, opIdx)) return false;
      const u32 tok = inst.operands[opIdx];
      const auto src = decodeRegisterRef(tok, module.stage);
      return src.kind == D3DRegisterKind::Input && src.index < 16u &&
             (out.vertexInputs.dclMask & (1u << src.index)) != 0u &&
             out.vertexInputs.usage[src.index] == kD3DDeclUsagePosition &&
             out.vertexInputs.usageIndex[src.index] == 0u && decodeSourceModifier(tok) == 0u;
    };
    auto posInputAxisSplat = [&](const D3DDecodedInstruction& inst, size_t opIdx) noexcept -> int {
      if (!isCleanPosInput(inst, opIdx)) return -1;
      const auto swiz = decodeSwizzle(inst.operands[opIdx]);
      if (swiz[0] < 4u && swiz[1] == swiz[0] && swiz[2] == swiz[0] && swiz[3] == swiz[0]) {
        return static_cast<int>(swiz[0]);
      }
      return -1;
    };
    auto isPosInputVec4 = [&](const D3DDecodedInstruction& inst, size_t opIdx) noexcept -> bool {
      if (!isCleanPosInput(inst, opIdx)) return false;
      const auto swiz = decodeSwizzle(inst.operands[opIdx]);
      return swiz[0] == 0u && swiz[1] == 1u && swiz[2] == 2u && swiz[3] == 3u;
    };
    auto isPosInputXyz = [&](const D3DDecodedInstruction& inst, size_t opIdx) noexcept -> bool {
      if (!isCleanPosInput(inst, opIdx)) return false;
      const auto swiz = decodeSwizzle(inst.operands[opIdx]);
      return swiz[0] == 0u && swiz[1] == 1u && swiz[2] == 2u;
    };
    auto defConstLaneBits = [&](const D3DDecodedInstruction& inst, size_t opIdx,
                                std::array<std::uint32_t, 4>& outBits) noexcept -> bool {
      if (opIdx >= inst.operands.size() || !relAddrZero(inst, opIdx)) return false;
      const u32 tok = inst.operands[opIdx];
      const auto src = decodeRegisterRef(tok, module.stage);
      if (src.kind != D3DRegisterKind::ConstFloat || src.index >= 256u || !hasDef[src.index] ||
          decodeSourceModifier(tok) != 0u) {
        return false;
      }
      const auto swiz = decodeSwizzle(tok);
      for (std::size_t c = 0u; c < 4u; ++c) {
        outBits[c] = defBits[src.index][swiz[c] & 3u];
      }
      return true;
    };
    auto isPosW1Mad = [&](const D3DDecodedInstruction& inst) noexcept -> bool {
      if (inst.opcode != kD3DSIO_MAD || inst.operands.size() < 4u) return false;
      std::array<std::uint32_t, 4> addBits{};
      if (!defConstLaneBits(inst, 3u, addBits) || addBits[0] != kF32ZeroBits ||
          addBits[1] != kF32ZeroBits || addBits[2] != kF32ZeroBits || addBits[3] != kF32OneBits) {
        return false;
      }
      auto isScale1110 = [](const std::array<std::uint32_t, 4>& b) noexcept {
        return b[0] == kF32OneBits && b[1] == kF32OneBits && b[2] == kF32OneBits &&
               b[3] == kF32ZeroBits;
      };
      std::array<std::uint32_t, 4> mulBits{};
      if (isPosInputXyz(inst, 1u) && defConstLaneBits(inst, 2u, mulBits) && isScale1110(mulBits)) {
        return true;
      }
      if (defConstLaneBits(inst, 1u, mulBits) && isScale1110(mulBits) && isPosInputXyz(inst, 2u)) {
        return true;
      }
      return false;
    };
    auto hostConstVec4 = [&](const D3DDecodedInstruction& inst, size_t opIdx) noexcept -> int {
      if (opIdx >= inst.operands.size() || !relAddrZero(inst, opIdx)) return -1;
      const u32 tok = inst.operands[opIdx];
      const auto src = decodeRegisterRef(tok, module.stage);
      const auto swiz = decodeSwizzle(tok);
      if (src.kind == D3DRegisterKind::ConstFloat && src.index < 256u && !hasDef[src.index] &&
          decodeSourceModifier(tok) == 0u && swiz[0] == 0u && swiz[1] == 1u && swiz[2] == 2u &&
          swiz[3] == 3u) {
        return static_cast<int>(src.index);
      }
      return -1;
    };
    auto tempVec4 = [&](const D3DDecodedInstruction& inst, size_t opIdx) noexcept -> int {
      if (opIdx >= inst.operands.size() || !relAddrZero(inst, opIdx)) return -1;
      const u32 tok = inst.operands[opIdx];
      const auto src = decodeRegisterRef(tok, module.stage);
      const auto swiz = decodeSwizzle(tok);
      if (src.kind == D3DRegisterKind::Temp && src.index < 32u && decodeSourceModifier(tok) == 0u &&
          swiz[0] == 0u && swiz[1] == 1u && swiz[2] == 2u && swiz[3] == 3u) {
        return static_cast<int>(src.index);
      }
      return -1;
    };
    auto colTermPair = [&](const D3DDecodedInstruction& inst, size_t aIdx, size_t bIdx,
                           int& outAxis, int& outReg) noexcept -> bool {
      const int aAxis = posInputAxisSplat(inst, aIdx);
      const int bReg = hostConstVec4(inst, bIdx);
      if (aAxis >= 0 && bReg >= 0) {
        outAxis = aAxis;
        outReg = bReg;
        return true;
      }
      const int aReg = hostConstVec4(inst, aIdx);
      const int bAxis = posInputAxisSplat(inst, bIdx);
      if (aReg >= 0 && bAxis >= 0) {
        outAxis = bAxis;
        outReg = aReg;
        return true;
      }
      return false;
    };
    auto isPosW1Source = [&](const D3DDecodedInstruction& inst, size_t opIdx,
                             bool& outUsesW1) noexcept -> bool {
      if (isPosInputVec4(inst, opIdx)) {
        outUsesW1 = false;
        return true;
      }
      const int srcT = tempVec4(inst, opIdx);
      if (srcT >= 0 && tempIsPosW1[static_cast<std::size_t>(srcT)]) {
        outUsesW1 = true;
        return true;
      }
      return false;
    };
    auto rowTermPair = [&](const D3DDecodedInstruction& inst, size_t aIdx, size_t bIdx,
                           bool& outUsesW1) noexcept -> int {
      bool w1 = false;
      if (isPosW1Source(inst, aIdx, w1)) {
        const int reg = hostConstVec4(inst, bIdx);
        if (reg >= 0) {
          outUsesW1 = w1;
          return reg;
        }
      }
      if (isPosW1Source(inst, bIdx, w1)) {
        const int reg = hostConstVec4(inst, aIdx);
        if (reg >= 0) {
          outUsesW1 = w1;
          return reg;
        }
      }
      return -1;
    };
    auto singleLaneOfMask = [](u32 wmask) noexcept -> int {
      switch (wmask & 0xfu) {
        case 1u:
          return 0;
        case 2u:
          return 1;
        case 4u:
          return 2;
        case 8u:
          return 3;
        default:
          return -1;
      }
    };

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
      if (instruction.opcode == kD3DSIO_DEF) {
        if (!instruction.operands.empty()) {
          const auto dst = decodeRegisterRef(instruction.operands[0], module.stage);
          if (dst.kind == D3DRegisterKind::ConstFloat && dst.index < 256u &&
              instruction.operands.size() >= 5u) {
            hasDef[dst.index] = true;
            for (std::size_t c = 0u; c < 4u; ++c) {
              defBits[dst.index][c] = instruction.operands[1u + c];
            }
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
          instruction.opcode != kD3DSIO_DEFI && instruction.opcode != kD3DSIO_DEFB) {
        const size_t firstSrc = opcodeWritesFirstOperand(instruction.opcode) ? 1u : 0u;
        for (size_t i = firstSrc; i < instruction.operands.size(); ++i) {
          const auto reg = decodeRegisterRef(instruction.operands[i], module.stage);
          if (reg.kind != D3DRegisterKind::Input) continue;
          if (!relAddrZero(instruction, i)) {
            out.vertexInputs.indexedInputRead = true;
          }
          if (reg.index < 16u) {
            out.vertexInputs.readMask |= static_cast<std::uint16_t>(1u << reg.index);
          }
        }
        if (opcodeWritesFirstOperand(instruction.opcode) && !instruction.operands.empty()) {
          const u32 dstTok = instruction.operands[0];
          const auto dst = decodeRegisterRef(dstTok, module.stage);
          const u32 dMod = decodeDestModifier(dstTok);
          const u32 wmask = decodeWriteMask(dstTok) & 0xfu;
          const bool cleanDst =
              (dMod == 0u) && relAddrZero(instruction, 0u) && !instruction.predicated;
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
          if (dst.kind == D3DRegisterKind::Temp && dst.index < 32u) {
            TempColAcc nextCol{};
            if (cleanDst && wmask == 0xfu) {
              if (instruction.opcode == kD3DSIO_MUL && instruction.operands.size() >= 3u) {
                int axis = -1, reg = -1;
                if (colTermPair(instruction, 1u, 2u, axis, reg)) {
                  nextCol.valid = true;
                  nextCol.axisMask = static_cast<std::uint8_t>(1u << axis);
                  nextCol.regs[static_cast<std::size_t>(axis)] = static_cast<std::uint16_t>(reg);
                }
              } else if (instruction.opcode == kD3DSIO_MAD && instruction.operands.size() >= 4u) {
                int axis = -1, reg = -1;
                const int srcT = tempVec4(instruction, 3u);
                if (colTermPair(instruction, 1u, 2u, axis, reg) && srcT >= 0) {
                  const auto& prev = tempCol[static_cast<std::size_t>(srcT)];
                  if (prev.valid && (prev.axisMask & (1u << axis)) == 0u) {
                    nextCol = prev;
                    nextCol.axisMask |= static_cast<std::uint8_t>(1u << axis);
                    nextCol.regs[static_cast<std::size_t>(axis)] = static_cast<std::uint16_t>(reg);
                  }
                }
              } else if (instruction.opcode == kD3DSIO_MOV && instruction.operands.size() >= 2u) {
                const int srcT = tempVec4(instruction, 1u);
                if (srcT >= 0) {
                  nextCol = tempCol[static_cast<std::size_t>(srcT)];
                }
              }
            }
            bool nextPosW1 = false;
            if (cleanDst && wmask == 0xfu) {
              if (isPosW1Mad(instruction)) {
                nextPosW1 = true;
              } else if (instruction.opcode == kD3DSIO_MOV && instruction.operands.size() >= 2u) {
                const int srcT = tempVec4(instruction, 1u);
                if (srcT >= 0) {
                  nextPosW1 = tempIsPosW1[static_cast<std::size_t>(srcT)];
                }
              }
            }
            RowAcc nextRow{};
            if (cleanDst) {
              if (instruction.opcode == kD3DSIO_DP4 && instruction.operands.size() >= 3u) {
                const int lane = singleLaneOfMask(wmask);
                bool w1 = false;
                const int reg = rowTermPair(instruction, 1u, 2u, w1);
                if (lane >= 0 && reg >= 0) {
                  const auto& prev = tempRow[dst.index];
                  if ((prev.mask & (1u << lane)) == 0u && (prev.mask == 0u || prev.usesW1 == w1)) {
                    nextRow = prev;
                    nextRow.mask |= static_cast<std::uint8_t>(1u << lane);
                    nextRow.usesW1 = w1;
                    nextRow.regs[static_cast<std::size_t>(lane)] = static_cast<std::uint16_t>(reg);
                  }
                }
              } else if (instruction.opcode == kD3DSIO_M4x4 && instruction.operands.size() >= 3u &&
                         wmask == 0xfu) {
                bool w1 = false;
                const int baseReg = hostConstVec4(instruction, 2u);
                if (baseReg >= 0 && isPosW1Source(instruction, 1u, w1) && baseReg + 3 < 256 &&
                    !hasDef[static_cast<std::size_t>(baseReg + 1)] &&
                    !hasDef[static_cast<std::size_t>(baseReg + 2)] &&
                    !hasDef[static_cast<std::size_t>(baseReg + 3)]) {
                  nextRow.mask = 0xfu;
                  nextRow.usesW1 = w1;
                  nextRow.regs = {static_cast<std::uint16_t>(baseReg),
                                  static_cast<std::uint16_t>(baseReg + 1),
                                  static_cast<std::uint16_t>(baseReg + 2),
                                  static_cast<std::uint16_t>(baseReg + 3)};
                }
              } else if (instruction.opcode == kD3DSIO_MOV && instruction.operands.size() >= 2u &&
                         wmask == 0xfu) {
                const int srcT = tempVec4(instruction, 1u);
                if (srcT >= 0) {
                  nextRow = tempRow[static_cast<std::size_t>(srcT)];
                }
              }
            }
            tempCol[dst.index] = nextCol;
            tempRow[dst.index] = nextRow;
            tempIsPosW1[dst.index] = nextPosW1;
          } else if (isPosOut) {
            if (!cleanDst) {
              vsPosTouched = true;
              vsPosXform = {};
              posRow = {};
            } else if (instruction.opcode == kD3DSIO_DP4 && instruction.operands.size() >= 3u &&
                       !vsPosXform.isValid()) {
              const int lane = singleLaneOfMask(wmask);
              bool w1 = false;
              const int reg = rowTermPair(instruction, 1u, 2u, w1);
              if (lane >= 0 && reg >= 0 && (posRow.mask & (1u << lane)) == 0u &&
                  (posRow.mask == 0u || posRow.usesW1 == w1)) {
                posRow.mask |= static_cast<std::uint8_t>(1u << lane);
                posRow.usesW1 = w1;
                posRow.regs[static_cast<std::size_t>(lane)] = static_cast<std::uint16_t>(reg);
                if (posRow.mask == 0xfu) {
                  vsPosXform = {.kind = posRow.usesW1 ? VsPosTransformKind::RowMajorMat4W1
                                                      : VsPosTransformKind::RowMajorMat4,
                                .constRegs = posRow.regs};
                }
              } else {
                vsPosXform = {};
                posRow = {};
              }
              vsPosTouched = true;
            } else if (!vsPosTouched && wmask == 0xfu) {
              VsPosTransform xf{};
              if (instruction.opcode == kD3DSIO_MOV && instruction.operands.size() >= 2u) {
                if (isPosInputVec4(instruction, 1u)) {
                  xf = {.kind = VsPosTransformKind::DirectNdc};
                } else {
                  const int srcT = tempVec4(instruction, 1u);
                  if (srcT >= 0) {
                    const auto& c = tempCol[static_cast<std::size_t>(srcT)];
                    const auto& r = tempRow[static_cast<std::size_t>(srcT)];
                    if (tempIsPosW1[static_cast<std::size_t>(srcT)]) {
                      xf = {.kind = VsPosTransformKind::DirectNdcW1};
                    } else if (c.valid && c.axisMask == 0xfu) {
                      xf = {.kind = VsPosTransformKind::ColMajorMat4, .constRegs = c.regs};
                    } else if (r.mask == 0xfu) {
                      xf = {.kind = r.usesW1 ? VsPosTransformKind::RowMajorMat4W1
                                             : VsPosTransformKind::RowMajorMat4,
                            .constRegs = r.regs};
                    }
                  }
                }
              } else if (instruction.opcode == kD3DSIO_MAD && instruction.operands.size() >= 4u) {
                if (isPosW1Mad(instruction)) {
                  xf = {.kind = VsPosTransformKind::DirectNdcW1};
                } else {
                  int axis = -1, reg = -1;
                  const int srcT = tempVec4(instruction, 3u);
                  if (colTermPair(instruction, 1u, 2u, axis, reg) && srcT >= 0) {
                    const auto& prev = tempCol[static_cast<std::size_t>(srcT)];
                    if (prev.valid && (prev.axisMask & (1u << axis)) == 0u &&
                        (prev.axisMask | (1u << axis)) == 0xfu) {
                      auto regs = prev.regs;
                      regs[static_cast<std::size_t>(axis)] = static_cast<std::uint16_t>(reg);
                      xf = {.kind = VsPosTransformKind::ColMajorMat4, .constRegs = regs};
                    }
                  }
                }
              } else if (instruction.opcode == kD3DSIO_M4x4 && instruction.operands.size() >= 3u) {
                bool w1 = false;
                const int baseReg = hostConstVec4(instruction, 2u);
                if (baseReg >= 0 && isPosW1Source(instruction, 1u, w1) && baseReg + 3 < 256 &&
                    !hasDef[static_cast<std::size_t>(baseReg + 1)] &&
                    !hasDef[static_cast<std::size_t>(baseReg + 2)] &&
                    !hasDef[static_cast<std::size_t>(baseReg + 3)]) {
                  xf = {.kind = w1 ? VsPosTransformKind::RowMajorMat4W1
                                   : VsPosTransformKind::RowMajorMat4,
                        .constRegs = {static_cast<std::uint16_t>(baseReg),
                                      static_cast<std::uint16_t>(baseReg + 1),
                                      static_cast<std::uint16_t>(baseReg + 2),
                                      static_cast<std::uint16_t>(baseReg + 3)}};
                }
              }
              vsPosTouched = true;
              vsPosXform = xf;
              posRow = {};
            } else {
              vsPosTouched = true;
              vsPosXform = {};
              posRow = {};
            }
          } else if (outTc >= 0 && outTc < 8) {
            if ((wmask & 0x3u) != 0u) {
              bool ok = false;
              std::int8_t srcTc = -1;
              std::int8_t srcReg = -1;
              if (vsPassTc[outTc] == -1 && instruction.opcode == kD3DSIO_MOV &&
                  instruction.operands.size() >= 2u && dMod == 0u && (wmask & 0x3u) == 0x3u) {
                const u32 srcTok = instruction.operands[1];
                const auto src = decodeRegisterRef(srcTok, module.stage);
                const auto swiz = decodeSwizzle(srcTok);
                if (src.kind == D3DRegisterKind::Input && src.index < 16u &&
                    (out.vertexInputs.dclMask & (1u << src.index)) != 0u &&
                    out.vertexInputs.usage[src.index] == kD3DDeclUsageTexcoord &&
                    out.vertexInputs.usageIndex[src.index] < 8u &&
                    decodeSourceModifier(srcTok) == 0u && swiz[0] == 0u && swiz[1] == 1u) {
                  srcTc = static_cast<std::int8_t>(out.vertexInputs.usageIndex[src.index]);
                  srcReg = static_cast<std::int8_t>(src.index);
                  ok = true;
                }
              }
              vsPassTc[outTc] = ok ? srcTc : static_cast<std::int8_t>(-2);
              vsPassTcReg[outTc] = ok ? srcReg : static_cast<std::int8_t>(-2);
            }
            if ((wmask & 0xcu) != 0u) {
              bool okZw = false;
              std::int8_t srcRegZw = -1;
              if (vsPassTcZwReg[outTc] == -1 && instruction.opcode == kD3DSIO_MOV &&
                  instruction.operands.size() >= 2u && dMod == 0u && (wmask & 0xcu) == 0xcu) {
                const u32 srcTok = instruction.operands[1];
                const auto src = decodeRegisterRef(srcTok, module.stage);
                const auto swiz = decodeSwizzle(srcTok);
                if (src.kind == D3DRegisterKind::Input && src.index < 16u &&
                    (out.vertexInputs.dclMask & (1u << src.index)) != 0u &&
                    out.vertexInputs.usage[src.index] == kD3DDeclUsageTexcoord &&
                    out.vertexInputs.usageIndex[src.index] < 8u &&
                    decodeSourceModifier(srcTok) == 0u && swiz[2] == 2u && swiz[3] == 3u) {
                  srcRegZw = static_cast<std::int8_t>(src.index);
                  okZw = true;
                }
              }
              vsPassTcZwReg[outTc] = okZw ? srcRegZw : static_cast<std::int8_t>(-2);
            }
          }
        }
      }
      if (!isTextureSampleOpcode(instruction.opcode)) continue;
      vsHasTextureSample = true;
      const u32 s = textureSamplerIndex(instruction, module.stage);
      if (s < core::kMaxVertexTextureSamplers) {
        samplerMask |= (1u << (core::kVertexTextureSampler0 + s));
      }
    }
    if (!vsHasControlFlow && !out.vertexInputs.indexedInputRead && !vsHasTextureSample &&
        samplerMask == 0u && vsPosXform.isValid()) {
      out.vsPosTransform = vsPosXform;
      out.vsIsDirectNdcPassThrough = (vsPosXform.kind == VsPosTransformKind::DirectNdc);
      for (std::size_t t = 0u; t < 8u; ++t) {
        out.vsPassthroughTexcoord[t] =
            (vsPassTc[t] >= 0) ? vsPassTc[t] : static_cast<std::int8_t>(-1);
        if (vsPassTc[t] >= 0 && vsPassTcZwReg[t] >= 0 && vsPassTcZwReg[t] == vsPassTcReg[t]) {
          out.vsPassthroughTexcoordZWMask |= static_cast<std::uint8_t>(1u << t);
        }
      }
    }
  }
  out.samplerMask = samplerMask;
  return out;
}

}  // namespace dxmt9::direct_wire
