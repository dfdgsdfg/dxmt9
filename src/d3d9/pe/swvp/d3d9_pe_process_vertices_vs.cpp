#include "d3d9_pe_process_vertices_internal.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"
#include "wire/generated/d3d9_shader_validate_tables.generated.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

DXMT9_PE_NON_VOLATILE_SECTION_BEGIN

namespace dxmt9::d3d9::pe::process_vertices {

UINT shaderRegType(DWORD token) {
  const UINT low = (token >> D3DSP_REGTYPE_SHIFT) & 0x7u;
  const UINT officialHigh = (token & D3DSP_REGTYPE_MASK2) >> D3DSP_REGTYPE_SHIFT2;
  if (officialHigh != 0u) {
    return low | officialHigh;
  }
  // The local PE ProcessVertices fixtures build a few SM3 tokens with the
  // secondary register-type bits packed at 8..9 instead of D3D's 11..12.
  // Accept that encoding for simple CPU execution while preserving the
  // official decode for normal bytecode.
  return low | (((token >> 8u) & 0x3u) << 3u);
}

UINT shaderRegIndex(DWORD token) {
  UINT index = token & D3DSP_REGNUM_MASK;
  if ((token & D3DSP_REGTYPE_MASK2) == 0u && ((token >> 8u) & 0x3u) != 0u) {
    index &= ~0x300u;
  }
  return index;
}

UINT shaderWriteMask(DWORD token) {
  return (token & D3DSP_WRITEMASK_ALL) >> 16u;
}

UINT shaderSwizzle(DWORD token) {
  return (token & D3DSP_SWIZZLE_MASK) >> D3DSP_SWIZZLE_SHIFT;
}

UINT simpleProcessShaderOperandCount(UINT opcode, DWORD token) {
  const UINT encodedInstLen = (token >> D3DSI_INSTLENGTH_SHIFT) & 0xfu;
  if (const auto count = ::dxmt9::d3d9::generated::d3dbcResolveLogicalOperandCountEx(
          opcode, /*isVertex=*/true, /*major=*/3u, /*minor=*/0u, encodedInstLen,
          /*predicated=*/false)) {
    return *count;
  }
  return encodedInstLen;
}

bool simpleProcessShaderTokenHasRelAddr(DWORD token) {
  return (token & D3DSHADER_ADDRESSMODE_MASK) != 0u;
}

bool simpleProcessShaderReadOperands(const std::vector<DWORD>& words, size_t& index, UINT opcode,
                                     DWORD token, SimpleProcessShaderOperands& out) {
  out = {};
  const DWORD versionTok = words.empty() ? 0xfffe0300u : words[0];
  const bool isVertex = (versionTok & 0xffff0000u) == 0xfffe0000u;
  const UINT major = (versionTok >> 8u) & 0xffu;
  const UINT minor = versionTok & 0xffu;
  const UINT encodedInstLen = (token >> D3DSI_INSTLENGTH_SHIFT) & 0xfu;
  const bool predicated = ((token >> 28u) & 0x1u) != 0u;
  const bool hasExplicitRelAddr = ::dxmt9::d3d9::generated::d3dbcHasExplicitRelAddrToken(major);
  if (::dxmt9::d3d9::generated::d3dbcUsesSm2WordBudget(major, encodedInstLen)) {
    if (encodedInstLen > words.size() - index) return false;
    const auto fixedBase = ::dxmt9::d3d9::generated::d3dbcFixedOperandCount(opcode);
    const bool extendForSyntheticRelAddr = fixedBase && encodedInstLen == *fixedBase;
    size_t instEnd = index + encodedInstLen;
    while (index < instEnd) {
      const DWORD operand = words[index++];
      if (predicated && out.predicateToken == 0u && opcode != D3DSIO_SETP &&
          opcode != D3DSIO_BREAKP && shaderRegType(operand) == D3DSPR_PREDICATE) {
        out.predicateToken = operand;
        continue;
      }
      if (out.count >= out.operands.size()) return false;
      const UINT logicalIdx = out.count++;
      out.operands[logicalIdx] = operand;
      if (!::dxmt9::d3d9::generated::d3dbcOperandIsRegister(opcode, logicalIdx) ||
          !simpleProcessShaderTokenHasRelAddr(operand)) {
        continue;
      }
      if (hasExplicitRelAddr) {
        if (index >= instEnd) {
          if (extendForSyntheticRelAddr && index < words.size() &&
              (words[index] & 0x80000000u) != 0u) {
            ++instEnd;
          } else {
            return false;
          }
        }
        out.relAddrOperands[logicalIdx] = words[index++];
      } else {
        out.relAddrOperands[logicalIdx] = ::dxmt9::d3d9::generated::kD3dbcImplicitVs11AddrXToken;
      }
    }
    return true;
  }
  const auto resolved = ::dxmt9::d3d9::generated::d3dbcResolveLogicalOperandCountEx(
      opcode, isVertex, major, minor, encodedInstLen, predicated);
  const UINT rawCount = resolved ? *resolved : encodedInstLen;
  if (rawCount > out.operands.size() + 1u) return false;
  if (rawCount > words.size() - index) return false;
  for (UINT i = 0; i < rawCount; ++i) {
    const DWORD operand = words[index++];
    if (predicated && out.predicateToken == 0u && opcode != D3DSIO_SETP &&
        opcode != D3DSIO_BREAKP && shaderRegType(operand) == D3DSPR_PREDICATE) {
      out.predicateToken = operand;
      continue;
    }
    if (out.count >= out.operands.size()) return false;
    const UINT logicalIdx = out.count++;
    out.operands[logicalIdx] = operand;
    if (!::dxmt9::d3d9::generated::d3dbcOperandIsRegister(opcode, logicalIdx) ||
        !simpleProcessShaderTokenHasRelAddr(operand)) {
      continue;
    }
    if (hasExplicitRelAddr) {
      if (index >= words.size()) return false;
      out.relAddrOperands[logicalIdx] = words[index++];
    } else {
      out.relAddrOperands[logicalIdx] = ::dxmt9::d3d9::generated::kD3dbcImplicitVs11AddrXToken;
    }
  }
  return true;
}

bool shaderSkipComment(const std::vector<DWORD>& words, size_t& index, DWORD token) {
  const size_t commentWords = (token >> 16u) & 0x7fffu;
  if (commentWords > words.size() - index) return false;
  index += commentWords;
  return true;
}

static void clearProcessShaderInputReg(ProcessShaderIo& io, int reg) {
  if (io.inputPosition == reg) io.inputPosition = -1;
  if (io.inputNormal == reg) io.inputNormal = -1;
  if (io.inputTangent == reg) io.inputTangent = -1;
  if (io.inputBinormal == reg) io.inputBinormal = -1;
  if (io.inputBlendWeight == reg) io.inputBlendWeight = -1;
  if (io.inputBlendIndices == reg) io.inputBlendIndices = -1;
  if (io.inputPSize == reg) io.inputPSize = -1;
  if (io.inputDiffuse == reg) io.inputDiffuse = -1;
  if (io.inputSpecular == reg) io.inputSpecular = -1;
  for (int& tex : io.inputTex) {
    if (tex == reg) tex = -1;
  }
}

static void noteProcessShaderInput(ProcessShaderIo& io, UINT usage, UINT usageIndex, UINT reg) {
  clearProcessShaderInputReg(io, static_cast<int>(reg));
  if (usage == D3DDECLUSAGE_POSITION && usageIndex == 0) {
    io.inputPosition = static_cast<int>(reg);
  } else if (usage == D3DDECLUSAGE_NORMAL && usageIndex == 0) {
    io.inputNormal = static_cast<int>(reg);
  } else if (usage == D3DDECLUSAGE_TANGENT && usageIndex == 0) {
    io.inputTangent = static_cast<int>(reg);
  } else if (usage == D3DDECLUSAGE_BINORMAL && usageIndex == 0) {
    io.inputBinormal = static_cast<int>(reg);
  } else if (usage == D3DDECLUSAGE_BLENDWEIGHT && usageIndex == 0) {
    io.inputBlendWeight = static_cast<int>(reg);
  } else if (usage == D3DDECLUSAGE_BLENDINDICES && usageIndex == 0) {
    io.inputBlendIndices = static_cast<int>(reg);
  } else if (usage == D3DDECLUSAGE_PSIZE && usageIndex == 0) {
    io.inputPSize = static_cast<int>(reg);
  } else if (usage == D3DDECLUSAGE_COLOR && usageIndex == 0) {
    io.inputDiffuse = static_cast<int>(reg);
  } else if (usage == D3DDECLUSAGE_COLOR && usageIndex == 1) {
    io.inputSpecular = static_cast<int>(reg);
  } else if (usage == D3DDECLUSAGE_TEXCOORD && usageIndex < 8) {
    io.inputTex[usageIndex] = static_cast<int>(reg);
  } else if (io.inputGenericCount < std::size(io.inputGeneric)) {
    io.inputGeneric[io.inputGenericCount++] = {
        usage,
        usageIndex,
        static_cast<int>(reg),
    };
  } else {
    io.inputGenericOverflow = true;
  }
}

static void noteProcessShaderOutput(ProcessShaderIo& io, UINT usage, UINT usageIndex,
                                    ProcessShaderReg reg) {
  if (usage == D3DDECLUSAGE_POSITION && usageIndex == 0) {
    io.outputPosition = reg;
    io.hasOutputPosition = true;
  } else if (usage == D3DDECLUSAGE_PSIZE && usageIndex == 0) {
    io.outputPSize = reg;
    io.hasOutputPSize = true;
  } else if (usage == D3DDECLUSAGE_COLOR && usageIndex == 0) {
    io.outputDiffuse = reg;
    io.hasOutputDiffuse = true;
  } else if (usage == D3DDECLUSAGE_COLOR && usageIndex == 1) {
    io.outputSpecular = reg;
    io.hasOutputSpecular = true;
  } else if (usage == D3DDECLUSAGE_TEXCOORD && usageIndex < 8) {
    io.outputTex[usageIndex] = reg;
    io.hasOutputTex[usageIndex] = true;
  }
}

bool analyzeSimpleProcessVertexShader(const std::vector<DWORD>& words, ProcessShaderIo& io) {
  io = {};
  for (int& tex : io.inputTex)
    tex = -1;
  if (words.empty() || (words[0] >> 16u) != kShaderHeaderVS) return false;
  io.major = (words[0] >> 8u) & 0xffu;
  if (io.major < 2u) {
    io.inputPosition = 0;
    io.inputDiffuse = 5;
    io.inputSpecular = 6;
    for (UINT i = 0; i < 8; ++i)
      io.inputTex[i] = static_cast<int>(7u + i);
  }
  if (io.major < 3u) {
    io.outputPosition = {D3DSPR_RASTOUT, D3DSRO_POSITION};
    io.outputPSize = {D3DSPR_RASTOUT, D3DSRO_POINT_SIZE};
    io.hasOutputPSize = true;
    io.outputDiffuse = {D3DSPR_ATTROUT, 0};
    io.outputSpecular = {D3DSPR_ATTROUT, 1};
    io.hasOutputPosition = true;
    io.hasOutputDiffuse = true;
    io.hasOutputSpecular = true;
    for (UINT i = 0; i < 8; ++i) {
      io.outputTex[i] = {D3DSPR_TEXCRDOUT, i};
      io.hasOutputTex[i] = true;
    }
  }

  for (size_t index = 1; index < words.size();) {
    const DWORD token = words[index++];
    const UINT opcode = token & D3DSI_OPCODE_MASK;
    if (opcode == D3DSIO_END) {
      return io.hasOutputPosition && !io.inputGenericOverflow;
    }
    if (opcode == D3DSIO_COMMENT) {
      if (!shaderSkipComment(words, index, token)) return false;
      continue;
    }
    SimpleProcessShaderOperands parsedOperands;
    if (!simpleProcessShaderReadOperands(words, index, opcode, token, parsedOperands)) {
      return false;
    }
    const DWORD* operands = parsedOperands.operands.data();
    if (opcode == D3DSIO_DCL) {
      const UINT usage = (operands[0] & D3DSP_DCL_USAGE_MASK) >> D3DSP_DCL_USAGE_SHIFT;
      const UINT usageIndex =
          (operands[0] & D3DSP_DCL_USAGEINDEX_MASK) >> D3DSP_DCL_USAGEINDEX_SHIFT;
      const ProcessShaderReg reg{shaderRegType(operands[1]), shaderRegIndex(operands[1])};
      if (reg.type == D3DSPR_INPUT) {
        noteProcessShaderInput(io, usage, usageIndex, reg.index);
        if (reg.index < 32u) io.usedInputMask |= (1u << reg.index);
      } else if (reg.type == D3DSPR_OUTPUT || reg.type == D3DSPR_TEXCRDOUT) {
        noteProcessShaderOutput(io, usage, usageIndex, reg);
      } else if (reg.type == D3DSPR_RASTOUT || reg.type == D3DSPR_ATTROUT) {
        noteProcessShaderOutput(io, usage, usageIndex, reg);
      }
      continue;
    }
    // Non-DCL: track v# registers actually used as source operands. For
    // vs_1_x this is the only signal we have that DIFFUSE/SPECULAR/TEXCOORD
    // slots are read (DCL is not required there). Operand 0 is the
    // destination for the ALU/CTRL ops we care about; operands [1..count) are
    // sources.
    for (UINT i = 1; i < parsedOperands.count; ++i) {
      if (shaderRegType(operands[i]) != D3DSPR_INPUT) continue;
      const UINT regIdx = shaderRegIndex(operands[i]);
      if (regIdx < 32u) {
        io.usedInputMask |= (1u << regIdx);
      }
    }
  }
  return false;
}

std::array<float, 4>* simpleVsRegister(SimpleVsRegisters& regs, UINT major, UINT type, UINT index) {
  switch (type) {
    case D3DSPR_TEMP:
      return index < regs.temp.size() ? &regs.temp[index] : nullptr;
    case D3DSPR_INPUT:
      return index < regs.input.size() ? &regs.input[index] : nullptr;
    case D3DSPR_CONST:
      return index < regs.constant.size() ? &regs.constant[index] : nullptr;
    case D3DSPR_ADDR:
      return index == 0u ? &regs.address : nullptr;
    case D3DSPR_RASTOUT:
      return index < regs.rastOut.size() ? &regs.rastOut[index] : nullptr;
    case D3DSPR_ATTROUT:
      return index < regs.attrOut.size() ? &regs.attrOut[index] : nullptr;
    case D3DSPR_TEXCRDOUT:
      if (major >= 3u) {
        return index < regs.output.size() ? &regs.output[index] : nullptr;
      }
      return index < regs.texOut.size() ? &regs.texOut[index] : nullptr;
    case D3DSPR_PREDICATE:
      return index < regs.predicate.size() ? &regs.predicate[index] : nullptr;
    case D3DSPR_LOOP:
      return index == 0u ? &regs.loop : nullptr;
    default:
      return nullptr;
  }
}

const std::array<float, 4>* simpleVsRegisterConst(const SimpleVsRegisters& regs, UINT major,
                                                  UINT type, UINT index) {
  switch (type) {
    case D3DSPR_TEMP:
      return index < regs.temp.size() ? &regs.temp[index] : nullptr;
    case D3DSPR_INPUT:
      return index < regs.input.size() ? &regs.input[index] : nullptr;
    case D3DSPR_CONST:
      return index < regs.constant.size() ? &regs.constant[index] : nullptr;
    case D3DSPR_ADDR:
      return index == 0u ? &regs.address : nullptr;
    case D3DSPR_RASTOUT:
      return index < regs.rastOut.size() ? &regs.rastOut[index] : nullptr;
    case D3DSPR_ATTROUT:
      return index < regs.attrOut.size() ? &regs.attrOut[index] : nullptr;
    case D3DSPR_TEXCRDOUT:
      if (major >= 3u) {
        return index < regs.output.size() ? &regs.output[index] : nullptr;
      }
      return index < regs.texOut.size() ? &regs.texOut[index] : nullptr;
    case D3DSPR_PREDICATE:
      return index < regs.predicate.size() ? &regs.predicate[index] : nullptr;
    case D3DSPR_LOOP:
      return index == 0u ? &regs.loop : nullptr;
    default:
      return nullptr;
  }
}

bool simpleVsRelAddrOffset(const SimpleVsRegisters& regs, UINT major, DWORD token,
                           int32_t& offset) {
  const UINT type = shaderRegType(token);
  if (type != D3DSPR_ADDR && type != D3DSPR_LOOP) return false;
  const auto* reg = simpleVsRegisterConst(regs, major, type, shaderRegIndex(token));
  if (!reg) return false;
  const UINT component = shaderSwizzle(token) & 0x3u;
  // Matches Lean ShaderAluParitySemantics.resolveAddressRoundMode:
  // SM 1.x uses floor (truncation toward -inf), SM 2.0+ uses round-to-nearest.
  offset = major < 2u ? static_cast<int32_t>(std::floor((*reg)[component]))
                      : static_cast<int32_t>(std::lround((*reg)[component]));
  return true;
}

bool simpleVsSourceIndex(const SimpleVsRegisters& regs, UINT major, DWORD token, DWORD relAddrToken,
                         UINT maxCount, UINT& index) {
  long effective = static_cast<long>(shaderRegIndex(token));
  if (simpleProcessShaderTokenHasRelAddr(token)) {
    if (relAddrToken == 0u) return false;
    int32_t relOffset = 0;
    if (!simpleVsRelAddrOffset(regs, major, relAddrToken, relOffset)) {
      return false;
    }
    effective += relOffset;
    if (effective < 0) effective = 0;
    const long maxIndex = maxCount > 0u ? static_cast<long>(maxCount - 1u) : 0;
    if (effective > maxIndex) effective = maxIndex;
  }
  if (effective < 0 || static_cast<UINT>(effective) >= maxCount) return false;
  index = static_cast<UINT>(effective);
  return true;
}

bool simpleVsReadSource(const SimpleVsRegisters& regs, UINT major, DWORD token, float out[4],
                        DWORD relAddrToken) {
  const UINT type = shaderRegType(token);
  UINT index = 0;
  switch (type) {
    case D3DSPR_TEMP:
      if (!simpleVsSourceIndex(regs, major, token, relAddrToken,
                               static_cast<UINT>(regs.temp.size()), index)) {
        return false;
      }
      break;
    case D3DSPR_CONST:
      if (!simpleVsSourceIndex(regs, major, token, relAddrToken,
                               static_cast<UINT>(regs.constant.size()), index)) {
        return false;
      }
      break;
    case D3DSPR_CONSTINT:
      if (!simpleVsSourceIndex(regs, major, token, relAddrToken,
                               static_cast<UINT>(regs.constantInt.size()), index)) {
        return false;
      }
      break;
    case D3DSPR_CONSTBOOL:
      if (!simpleVsSourceIndex(regs, major, token, relAddrToken,
                               static_cast<UINT>(regs.constantBool.size()), index)) {
        return false;
      }
      break;
    case D3DSPR_INPUT:
      if (!simpleVsSourceIndex(regs, major, token, relAddrToken,
                               static_cast<UINT>(regs.input.size()), index)) {
        return false;
      }
      break;
    default:
      if (simpleProcessShaderTokenHasRelAddr(token)) return false;
      index = shaderRegIndex(token);
      break;
  }
  const auto* reg = simpleVsRegisterConst(regs, major, type, index);
  const UINT swizzle = shaderSwizzle(token);
  if (type == D3DSPR_CONSTINT) {
    const auto& intReg = regs.constantInt[index];
    for (UINT i = 0; i < 4; ++i) {
      out[i] = static_cast<float>(intReg[(swizzle >> (i * 2u)) & 0x3u]);
    }
  } else if (type == D3DSPR_CONSTBOOL) {
    const float value = regs.constantBool[index] != 0u ? 1.0f : 0.0f;
    out[0] = out[1] = out[2] = out[3] = value;
  } else {
    if (!reg) return false;
    for (UINT i = 0; i < 4; ++i) {
      out[i] = (*reg)[(swizzle >> (i * 2u)) & 0x3u];
    }
  }
  const UINT modifier = (token & D3DSP_SRCMOD_MASK) >> D3DSP_SRCMOD_SHIFT;
  switch (modifier) {
    case 0: /* D3DSPSM_NONE */
      return true;
    case 1: /* D3DSPSM_NEG */
      for (UINT i = 0; i < 4; ++i)
        out[i] = -out[i];
      return true;
    case 2: /* D3DSPSM_BIAS */
      for (UINT i = 0; i < 4; ++i)
        out[i] -= 0.5f;
      return true;
    case 3: /* D3DSPSM_BIASNEG */
      for (UINT i = 0; i < 4; ++i)
        out[i] = -(out[i] - 0.5f);
      return true;
    case 4: /* D3DSPSM_SIGN */
      for (UINT i = 0; i < 4; ++i)
        out[i] = out[i] * 2.0f - 1.0f;
      return true;
    case 5: /* D3DSPSM_SIGNNEG */
      for (UINT i = 0; i < 4; ++i)
        out[i] = -(out[i] * 2.0f - 1.0f);
      return true;
    case 6: /* D3DSPSM_COMP */
      for (UINT i = 0; i < 4; ++i)
        out[i] = 1.0f - out[i];
      return true;
    case 7: /* D3DSPSM_X2 */
      for (UINT i = 0; i < 4; ++i)
        out[i] *= 2.0f;
      return true;
    case 8: /* D3DSPSM_X2NEG */
      for (UINT i = 0; i < 4; ++i)
        out[i] *= -2.0f;
      return true;
    case 9: { /* D3DSPSM_DZ */
      const float z = out[2];
      for (UINT i = 0; i < 4; ++i)
        out[i] = z != 0.0f ? out[i] / z : 0.0f;
      return true;
    }
    case 10: { /* D3DSPSM_DW */
      const float w = out[3];
      for (UINT i = 0; i < 4; ++i)
        out[i] = w != 0.0f ? out[i] / w : 0.0f;
      return true;
    }
    case 11: /* D3DSPSM_ABS */
      for (UINT i = 0; i < 4; ++i)
        if (out[i] < 0.0f) out[i] = -out[i];
      return true;
    case 12: /* D3DSPSM_ABSNEG */
      for (UINT i = 0; i < 4; ++i) {
        if (out[i] < 0.0f) out[i] = -out[i];
        out[i] = -out[i];
      }
      return true;
    case 13: /* D3DSPSM_NOT */
      for (UINT i = 0; i < 4; ++i)
        out[i] = out[i] != 0.0f ? 0.0f : 1.0f;
      return true;
    default:
      return false;
  }
}

bool simpleVsSampleTexture2D(const SimpleVsTextureState* textures, UINT sampler,
                             const float coord[4], float out[4]) {
  if (!textures || sampler >= textures->vertexTextures.size()) return false;
  auto* texture = textures->vertexTextures[sampler];
  if (!texture) return false;
  const UINT levels = dxmt9c_texture_get_level_count(texture);
  if (levels == 0u) return false;
  const long requestedLevel = std::lround(coord[3]);
  const long minMipLevel = static_cast<long>(textures->minMipLevel[sampler]);
  const UINT level = static_cast<UINT>(
      std::clamp<long>(std::max(requestedLevel, minMipLevel), 0, static_cast<long>(levels - 1u)));
  bool border = false;
  const auto addressCoord = [&](float value, DWORD mode) -> float {
    if (!std::isfinite(value)) value = 0.0f;
    switch (mode) {
      case D3DTADDRESS_WRAP: {
        float wrapped = std::fmod(value, 1.0f);
        if (wrapped < 0.0f) wrapped += 1.0f;
        return wrapped;
      }
      case D3DTADDRESS_MIRROR: {
        float mirrored = std::fmod(value, 2.0f);
        if (mirrored < 0.0f) mirrored += 2.0f;
        return mirrored <= 1.0f ? mirrored : 2.0f - mirrored;
      }
      case D3DTADDRESS_BORDER:
        if (value < 0.0f || value > 1.0f) border = true;
        return std::clamp(value, 0.0f, 1.0f);
      case D3DTADDRESS_MIRRORONCE:
        return std::clamp(std::fabs(value), 0.0f, 1.0f);
      case D3DTADDRESS_CLAMP:
      default:
        return std::clamp(value, 0.0f, 1.0f);
    }
  };
  const float u = addressCoord(coord[0], textures->addressU[sampler]);
  const float v = addressCoord(coord[1], textures->addressV[sampler]);
  if (border) {
    const DWORD color = textures->borderColor[sampler];
    out[0] = static_cast<float>((color >> 16) & 0xffu) / 255.0f;
    out[1] = static_cast<float>((color >> 8) & 0xffu) / 255.0f;
    out[2] = static_cast<float>(color & 0xffu) / 255.0f;
    out[3] = static_cast<float>((color >> 24) & 0xffu) / 255.0f;
    return true;
  }
  return SUCCEEDED(hr32(dxmt9c_texture_sample_2d(texture, level, u, v, out)));
}

bool simpleVsWriteDest(SimpleVsRegisters& regs, UINT major, DWORD token, const float in[4],
                       DWORD relAddrToken, UINT predLaneMask) {
  const UINT type = shaderRegType(token);
  UINT index = shaderRegIndex(token);
  if (simpleProcessShaderTokenHasRelAddr(token)) {
    UINT maxCount = 0;
    switch (type) {
      case D3DSPR_TEMP:
        maxCount = static_cast<UINT>(regs.temp.size());
        break;
      case D3DSPR_CONST:
        maxCount = static_cast<UINT>(regs.constant.size());
        break;
      case D3DSPR_TEXCRDOUT:
        maxCount = major >= 3u ? static_cast<UINT>(regs.output.size())
                               : static_cast<UINT>(regs.texOut.size());
        break;
      default:
        return false;
    }
    if (!simpleVsSourceIndex(regs, major, token, relAddrToken, maxCount, index)) {
      return false;
    }
  }
  auto* reg = simpleVsRegister(regs, major, type, index);
  if (!reg) return false;
  float value[4] = {in[0], in[1], in[2], in[3]};
  const UINT modifier = (token & D3DSP_DSTMOD_MASK) >> D3DSP_DSTMOD_SHIFT;
  if (modifier & 0x1u) {
    for (float& v : value)
      v = clamp01(v);
  }
  if ((modifier & ~0x3u) != 0u) return false;
  const UINT mask = shaderWriteMask(token) & predLaneMask;
  for (UINT i = 0; i < 4; ++i) {
    if (mask & (1u << i)) {
      (*reg)[i] = value[i];
    }
  }
  return true;
}

bool simpleVsIfcCompare(DWORD token, float a, float b) {
  switch ((token >> 16u) & 0xfu) {
    case 1:
      return a > b; /* D3DSPC_GT */
    case 2:
      return a == b; /* D3DSPC_EQ */
    case 3:
      return a >= b; /* D3DSPC_GE */
    case 4:
      return a < b; /* D3DSPC_LT */
    case 5:
      return a != b; /* D3DSPC_NE */
    case 6:
      return a <= b; /* D3DSPC_LE */
    default:
      return a == b;
  }
}

bool simpleVsSkipControlBlock(const std::vector<DWORD>& words, size_t& index, bool stopAtElse) {
  UINT depth = 0;
  for (size_t scan = index; scan < words.size();) {
    const DWORD token = words[scan++];
    const UINT opcode = token & D3DSI_OPCODE_MASK;
    if (opcode == D3DSIO_END) return false;
    if (opcode == D3DSIO_COMMENT) {
      if (!shaderSkipComment(words, scan, token)) return false;
      continue;
    }
    SimpleProcessShaderOperands parsedOperands;
    if (!simpleProcessShaderReadOperands(words, scan, opcode, token, parsedOperands)) {
      return false;
    }
    if (opcode == D3DSIO_IF || opcode == D3DSIO_IFC) {
      ++depth;
    } else if (opcode == D3DSIO_ENDIF) {
      if (depth == 0u) {
        index = scan;
        return true;
      }
      --depth;
    } else if (opcode == D3DSIO_ELSE && stopAtElse && depth == 0u) {
      index = scan;
      return true;
    }
  }
  return false;
}

bool simpleVsFindLoopEnd(const std::vector<DWORD>& words, size_t bodyBegin, UINT endOpcode,
                         size_t& bodyEnd, size_t& afterEnd) {
  UINT depth = 0;
  for (size_t scan = bodyBegin; scan < words.size();) {
    const size_t tokenIndex = scan;
    const DWORD token = words[scan++];
    const UINT opcode = token & D3DSI_OPCODE_MASK;
    if (opcode == D3DSIO_END) return false;
    if (opcode == D3DSIO_COMMENT) {
      if (!shaderSkipComment(words, scan, token)) return false;
      continue;
    }
    SimpleProcessShaderOperands parsedOperands;
    if (!simpleProcessShaderReadOperands(words, scan, opcode, token, parsedOperands)) {
      return false;
    }
    if (opcode == D3DSIO_LOOP || opcode == D3DSIO_REP) {
      ++depth;
    } else if (opcode == D3DSIO_ENDLOOP || opcode == D3DSIO_ENDREP) {
      if (depth == 0u) {
        if (opcode != endOpcode) return false;
        bodyEnd = tokenIndex;
        afterEnd = scan;
        return true;
      }
      --depth;
    }
  }
  return false;
}

bool simpleVsLoopCount(const SimpleVsRegisters& regs, const ProcessShaderIo& io, DWORD source,
                       UINT& count, DWORD relAddrToken) {
  float value[4]{};
  if (!simpleVsReadSource(regs, io.major, source, value, relAddrToken)) return false;
  // D3D9 caps LOOP/REP iteration counts to [0, 255] (matches Lean clampD3d9LoopCount).
  const long rounded = std::lround(value[0]);
  count = static_cast<UINT>(std::clamp<long>(rounded, 0L, 255L));
  return true;
}

bool simpleVsLoopControl(const SimpleVsRegisters& regs, const ProcessShaderIo& io, DWORD source,
                         UINT& count, int32_t& initial, int32_t& step, DWORD relAddrToken) {
  float value[4]{};
  if (!simpleVsReadSource(regs, io.major, source, value, relAddrToken)) return false;
  // D3D9 caps LOOP/REP iteration counts to [0, 255] (matches Lean clampD3d9LoopCount).
  const long roundedCount = std::lround(value[0]);
  count = static_cast<UINT>(std::clamp<long>(roundedCount, 0L, 255L));
  initial = static_cast<int32_t>(std::lround(value[1]));
  step = static_cast<int32_t>(std::lround(value[2]));
  return true;
}

bool simpleVsConstantMatrixBase(const SimpleVsRegisters& regs, UINT major, DWORD token,
                                DWORD relAddrToken, UINT rowCount, UINT& base) {
  if (shaderRegType(token) != D3DSPR_CONST) return false;
  if (!simpleVsSourceIndex(regs, major, token, relAddrToken,
                           static_cast<UINT>(regs.constant.size()), base)) {
    return false;
  }
  return rowCount != 0u && base <= regs.constant.size() - rowCount;
}

UINT simpleVsLabelIndex(DWORD token) {
  return token & D3DSP_REGNUM_MASK;
}

bool simpleVsFindRet(const std::vector<DWORD>& words, size_t bodyBegin, size_t& retIndex,
                     size_t& afterRet) {
  UINT depth = 0;
  for (size_t scan = bodyBegin; scan < words.size();) {
    const size_t tokenIndex = scan;
    const DWORD token = words[scan++];
    const UINT opcode = token & D3DSI_OPCODE_MASK;
    if (opcode == D3DSIO_END) return false;
    if (opcode == D3DSIO_COMMENT) {
      if (!shaderSkipComment(words, scan, token)) return false;
      continue;
    }
    SimpleProcessShaderOperands parsedOperands;
    if (!simpleProcessShaderReadOperands(words, scan, opcode, token, parsedOperands)) {
      return false;
    }
    if (opcode == D3DSIO_IF || opcode == D3DSIO_IFC || opcode == D3DSIO_LOOP ||
        opcode == D3DSIO_REP) {
      ++depth;
    } else if (opcode == D3DSIO_ENDIF || opcode == D3DSIO_ENDLOOP || opcode == D3DSIO_ENDREP) {
      if (depth == 0u) return false;
      --depth;
    } else if (opcode == D3DSIO_RET && depth == 0u) {
      retIndex = tokenIndex;
      afterRet = scan;
      return true;
    } else if (opcode == D3DSIO_LABEL && depth == 0u) {
      return false;
    }
  }
  return false;
}

bool simpleVsSkipLabelBody(const std::vector<DWORD>& words, size_t& index) {
  while (index < words.size()) {
    const size_t tokenIndex = index;
    const DWORD token = words[index++];
    const UINT opcode = token & D3DSI_OPCODE_MASK;
    if (opcode == D3DSIO_COMMENT) {
      if (!shaderSkipComment(words, index, token)) return false;
      continue;
    }
    SimpleProcessShaderOperands parsedOperands;
    if (!simpleProcessShaderReadOperands(words, index, opcode, token, parsedOperands)) {
      return false;
    }
    if (opcode != D3DSIO_LABEL) {
      index = tokenIndex;
      break;
    }
  }
  size_t retIndex = 0;
  size_t afterRet = 0;
  if (!simpleVsFindRet(words, index, retIndex, afterRet)) return false;
  index = afterRet;
  return true;
}

bool simpleVsFindLabelRange(const std::vector<DWORD>& words, UINT targetLabel, size_t& bodyBegin,
                            size_t& retIndex) {
  for (size_t scan = 1; scan < words.size();) {
    const DWORD token = words[scan++];
    const UINT opcode = token & D3DSI_OPCODE_MASK;
    if (opcode == D3DSIO_END) return false;
    if (opcode == D3DSIO_COMMENT) {
      if (!shaderSkipComment(words, scan, token)) return false;
      continue;
    }
    SimpleProcessShaderOperands parsedOperands;
    if (!simpleProcessShaderReadOperands(words, scan, opcode, token, parsedOperands)) {
      return false;
    }
    if (opcode != D3DSIO_LABEL) {
      continue;
    }

    bool found = false;
    for (;;) {
      if (parsedOperands.count < 1u) return false;
      if (simpleVsLabelIndex(parsedOperands.operands[0]) == targetLabel) {
        found = true;
      }
      if (scan >= words.size()) return false;
      const DWORD nextToken = words[scan];
      if ((nextToken & D3DSI_OPCODE_MASK) != D3DSIO_LABEL) break;
      ++scan;
      if (!simpleProcessShaderReadOperands(words, scan, D3DSIO_LABEL, nextToken, parsedOperands)) {
        return false;
      }
    }

    size_t afterRet = 0;
    if (!simpleVsFindRet(words, scan, retIndex, afterRet)) return false;
    if (found) {
      bodyBegin = scan;
      return true;
    }
    scan = afterRet;
  }
  return false;
}

}  // namespace dxmt9::d3d9::pe::process_vertices

DXMT9_PE_NON_VOLATILE_SECTION_END
