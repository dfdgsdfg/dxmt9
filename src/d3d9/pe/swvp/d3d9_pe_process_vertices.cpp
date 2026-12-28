#include "d3d9_pe_process_vertices_internal.hpp"
#include "wire/generated/d3d9_fvf_topology_tables.generated.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <limits>
#include <new>

namespace dxmt9::d3d9::pe::process_vertices {

static void processVerticesDebugLog(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Debug, "dxmt9-device", fmt, args);
  va_end(args);
}

bool describeProcessFvf(DWORD fvf, FvfProcessLayout& layout) {
  layout = {};
  const auto posInfo = dxmt9::d3d9::generated::lookupFvfPosition(fvf);
  if (!posInfo) return false;
  layout.positionOffset = 0u;
  layout.positionType = posInfo->declType;
  layout.positionBytes = posInfo->byteSize;
  UINT offset = layout.positionBytes;
  if (posInfo->betaCount > 0u) {
    const UINT betaCount = posInfo->betaCount;
    const bool lastBetaUbyte4 = (fvf & D3DFVF_LASTBETA_UBYTE4) != 0;
    const bool lastBetaD3dcolor = (fvf & D3DFVF_LASTBETA_D3DCOLOR) != 0;
    if (lastBetaUbyte4 && lastBetaD3dcolor) return false;
    if (lastBetaUbyte4 || lastBetaD3dcolor) {
      const UINT weightCount = betaCount - 1u;
      if (weightCount > 4u) return false;
      if (weightCount != 0u) {
        layout.blendWeight = true;
        layout.blendWeightOffset = offset;
        layout.blendWeightType = weightCount == 1u   ? D3DDECLTYPE_FLOAT1
                                 : weightCount == 2u ? D3DDECLTYPE_FLOAT2
                                 : weightCount == 3u ? D3DDECLTYPE_FLOAT3
                                                     : D3DDECLTYPE_FLOAT4;
        layout.blendWeightBytes = weightCount * sizeof(float);
        offset += layout.blendWeightBytes;
      }
      layout.blendIndices = true;
      layout.blendIndicesOffset = offset;
      layout.blendIndicesType = lastBetaD3dcolor ? D3DDECLTYPE_D3DCOLOR : D3DDECLTYPE_UBYTE4;
      layout.blendIndicesBytes = 4u;
      offset += 4u;
    } else {
      if (betaCount > 4u) return false;
      layout.blendWeight = true;
      layout.blendWeightOffset = offset;
      layout.blendWeightType = betaCount == 1u   ? D3DDECLTYPE_FLOAT1
                               : betaCount == 2u ? D3DDECLTYPE_FLOAT2
                               : betaCount == 3u ? D3DDECLTYPE_FLOAT3
                                                 : D3DDECLTYPE_FLOAT4;
      layout.blendWeightBytes = betaCount * sizeof(float);
      offset += layout.blendWeightBytes;
    }
  }
  if (fvf & D3DFVF_NORMAL) {
    layout.normal = true;
    layout.normalOffset = offset;
    layout.normalType = D3DDECLTYPE_FLOAT3;
    layout.normalBytes = 12u;
    offset += 12u;
  }
  if (fvf & D3DFVF_PSIZE) {
    layout.psize = true;
    layout.psizeOffset = offset;
    offset += 4u;
  }
  if (fvf & D3DFVF_DIFFUSE) {
    layout.diffuse = true;
    layout.diffuseOffset = offset;
    offset += 4u;
  }
  if (fvf & D3DFVF_SPECULAR) {
    layout.specular = true;
    layout.specularOffset = offset;
    offset += 4u;
  }
  layout.texCount = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
  if (layout.texCount > 8u) return false;
  for (UINT i = 0; i < layout.texCount; ++i) {
    const auto tcFmt = dxmt9::d3d9::generated::lookupFvfTexcoordFormat(fvf, i);
    layout.texOffset[i] = offset;
    layout.texBytes[i] = tcFmt.byteSize;
    layout.texType[i] = tcFmt.declType;
    offset += tcFmt.byteSize;
  }
  layout.stride = offset;
  layout.streamStride[0] = offset;
  return layout.stride != 0u;
}

static SimpleVsExecResult executeSimpleProcessVertexShaderRange(
    const std::vector<DWORD>& words, const ProcessShaderIo& io, SimpleVsRegisters& regs,
    const SimpleVsTextureState* textures, size_t begin, size_t end, UINT recursionDepth) {
  if (recursionDepth > 32u) return SimpleVsExecResult::Fail;
  for (size_t index = begin; index < end;) {
    const DWORD token = words[index++];
    const UINT opcode = token & D3DSI_OPCODE_MASK;
    if (opcode == D3DSIO_END) return SimpleVsExecResult::Ok;
    if (opcode == D3DSIO_COMMENT) {
      if (!shaderSkipComment(words, index, token)) {
        return SimpleVsExecResult::Fail;
      }
      continue;
    }
    SimpleProcessShaderOperands parsedOperands;
    if (!simpleProcessShaderReadOperands(words, index, opcode, token, parsedOperands)) {
      return SimpleVsExecResult::Fail;
    }
    const UINT operandCount = parsedOperands.count;
    const DWORD* operands = parsedOperands.operands.data();
    const DWORD* relAddrOperands = parsedOperands.relAddrOperands.data();
    if (opcode == D3DSIO_NOP || opcode == D3DSIO_DCL || opcode == D3DSIO_PHASE) {
      continue;
    }
    const bool predicatedInstruction = ((token >> 28u) & 0x1u) != 0u;
    UINT predLaneMask = 0xfu;
    if (predicatedInstruction) {
      predLaneMask = 0u;
      if (parsedOperands.predicateToken != 0u) {
        float predVals[4]{};
        if (!simpleVsReadSource(regs, io.major, parsedOperands.predicateToken, predVals, 0u)) {
          return SimpleVsExecResult::Fail;
        }
        for (UINT c = 0u; c < 4u; ++c) {
          if (predVals[c] != 0.0f) predLaneMask |= (1u << c);
        }
      } else {
        for (UINT c = 0u; c < 4u; ++c) {
          if (regs.predicate[0][c] != 0.0f) predLaneMask |= (1u << c);
        }
      }
    }
    const bool predicateAllows = !predicatedInstruction || ((predLaneMask & 1u) != 0u);
    const bool flowInstruction =
        opcode == D3DSIO_IF || opcode == D3DSIO_IFC || opcode == D3DSIO_ELSE ||
        opcode == D3DSIO_ENDIF || opcode == D3DSIO_REP || opcode == D3DSIO_ENDREP ||
        opcode == D3DSIO_LOOP || opcode == D3DSIO_ENDLOOP || opcode == D3DSIO_CALL ||
        opcode == D3DSIO_CALLNZ || opcode == D3DSIO_LABEL || opcode == D3DSIO_RET ||
        opcode == D3DSIO_BREAK || opcode == D3DSIO_BREAKC || opcode == D3DSIO_BREAKP;
    if (predicatedInstruction && !flowInstruction) {
      if (predLaneMask == 0u) {
        continue;
      }
    }
    if (opcode == D3DSIO_RET) {
      return SimpleVsExecResult::Ret;
    }
    if (opcode == D3DSIO_LABEL) {
      if (!simpleVsSkipLabelBody(words, index)) {
        return SimpleVsExecResult::Fail;
      }
      continue;
    }
    if (opcode == D3DSIO_CALL || opcode == D3DSIO_CALLNZ) {
      if (operandCount < 1u) return SimpleVsExecResult::Fail;
      bool takeCall = predicateAllows;
      if (opcode == D3DSIO_CALLNZ) {
        if (operandCount < 2u) return SimpleVsExecResult::Fail;
        float condition[4]{};
        if (!simpleVsReadSource(regs, io.major, operands[1], condition, relAddrOperands[1])) {
          return SimpleVsExecResult::Fail;
        }
        takeCall = takeCall && condition[0] != 0.0f;
      }
      if (!takeCall) continue;
      size_t bodyBegin = 0;
      size_t retIndex = 0;
      if (!simpleVsFindLabelRange(words, simpleVsLabelIndex(operands[0]), bodyBegin, retIndex)) {
        return SimpleVsExecResult::Fail;
      }
      const SimpleVsExecResult callResult = executeSimpleProcessVertexShaderRange(
          words, io, regs, textures, bodyBegin, retIndex + 1u, recursionDepth + 1u);
      if (callResult == SimpleVsExecResult::Fail || callResult == SimpleVsExecResult::Break) {
        return SimpleVsExecResult::Fail;
      }
      continue;
    }
    if (opcode == D3DSIO_BREAK) {
      if (!predicateAllows) continue;
      return SimpleVsExecResult::Break;
    }
    if (opcode == D3DSIO_BREAKP) {
      if (!predicateAllows) continue;
      float predicate[4]{};
      if (!simpleVsReadSource(regs, io.major, operands[0], predicate, relAddrOperands[0])) {
        return SimpleVsExecResult::Fail;
      }
      if (predicate[0] != 0.0f) {
        return SimpleVsExecResult::Break;
      }
      continue;
    }
    if (opcode == D3DSIO_BREAKC) {
      if (!predicateAllows) continue;
      float condition[4]{};
      float rhs[4]{};
      if (!simpleVsReadSource(regs, io.major, operands[0], condition, relAddrOperands[0]) ||
          !simpleVsReadSource(regs, io.major, operands[1], rhs, relAddrOperands[1])) {
        return SimpleVsExecResult::Fail;
      }
      if (simpleVsIfcCompare(token, condition[0], rhs[0])) {
        return SimpleVsExecResult::Break;
      }
      continue;
    }
    if (opcode == D3DSIO_MOVA) {
      const UINT dstType = shaderRegType(operands[0]);
      if (dstType != D3DSPR_ADDR && dstType != D3DSPR_LOOP) {
        return SimpleVsExecResult::Fail;
      }
      auto* dst = simpleVsRegister(regs, io.major, dstType, shaderRegIndex(operands[0]));
      if (!dst) return SimpleVsExecResult::Fail;
      float value[4]{};
      if (!simpleVsReadSource(regs, io.major, operands[1], value, relAddrOperands[1])) {
        return SimpleVsExecResult::Fail;
      }
      const UINT mask = shaderWriteMask(operands[0]) & predLaneMask;
      for (UINT component = 0; component < 4u; ++component) {
        if (mask & (1u << component)) {
          (*dst)[component] = static_cast<float>(std::lround(value[component]));
        }
      }
      continue;
    }
    if (opcode == D3DSIO_SETP) {
      if (shaderRegType(operands[0]) != D3DSPR_PREDICATE) {
        return SimpleVsExecResult::Fail;
      }
      auto* predicate =
          simpleVsRegister(regs, io.major, D3DSPR_PREDICATE, shaderRegIndex(operands[0]));
      if (!predicate) return SimpleVsExecResult::Fail;
      float lhs[4]{};
      if (!simpleVsReadSource(regs, io.major, operands[1], lhs, relAddrOperands[1])) {
        return SimpleVsExecResult::Fail;
      }
      if (operandCount >= 3u) {
        float rhs[4]{};
        if (!simpleVsReadSource(regs, io.major, operands[2], rhs, relAddrOperands[2])) {
          return SimpleVsExecResult::Fail;
        }
        const UINT mask = shaderWriteMask(operands[0]);
        for (UINT c = 0u; c < 4u; ++c) {
          if (mask & (1u << c)) {
            (*predicate)[c] = simpleVsIfcCompare(token, lhs[c], rhs[c]) ? 1.0f : 0.0f;
          }
        }
      } else {
        const UINT mask = shaderWriteMask(operands[0]);
        const float v = lhs[0] != 0.0f ? 1.0f : 0.0f;
        for (UINT c = 0u; c < 4u; ++c) {
          if (mask & (1u << c)) {
            (*predicate)[c] = v;
          }
        }
      }
      continue;
    }
    if (opcode == D3DSIO_REP || opcode == D3DSIO_LOOP) {
      if (operandCount == 0u) return SimpleVsExecResult::Fail;
      size_t bodyEnd = 0;
      size_t afterEnd = 0;
      const UINT endOpcode = opcode == D3DSIO_REP ? D3DSIO_ENDREP : D3DSIO_ENDLOOP;
      if (!simpleVsFindLoopEnd(words, index, endOpcode, bodyEnd, afterEnd)) {
        return SimpleVsExecResult::Fail;
      }
      if (!predicateAllows) {
        index = afterEnd;
        continue;
      }
      const DWORD countSource =
          opcode == D3DSIO_LOOP && operandCount > 1u ? operands[1] : operands[0];
      UINT count = 0;
      int32_t loopValue = 0;
      int32_t loopStep = 0;
      const std::array<float, 4> savedLoop = regs.loop;
      if (opcode == D3DSIO_LOOP) {
        if (operandCount < 2u || shaderRegType(operands[0]) != D3DSPR_LOOP) {
          return SimpleVsExecResult::Fail;
        }
        const DWORD countRelAddr =
            opcode == D3DSIO_LOOP && operandCount > 1u ? relAddrOperands[1] : relAddrOperands[0];
        if (!simpleVsLoopControl(regs, io, countSource, count, loopValue, loopStep, countRelAddr)) {
          return SimpleVsExecResult::Fail;
        }
      } else if (!simpleVsLoopCount(regs, io, countSource, count, relAddrOperands[0])) {
        return SimpleVsExecResult::Fail;
      }
      for (UINT iteration = 0; iteration < count; ++iteration) {
        if (opcode == D3DSIO_LOOP) {
          const float loopFloat = static_cast<float>(loopValue);
          regs.loop = {loopFloat, loopFloat, loopFloat, loopFloat};
        }
        const SimpleVsExecResult loopResult = executeSimpleProcessVertexShaderRange(
            words, io, regs, textures, index, bodyEnd, recursionDepth + 1u);
        if (loopResult == SimpleVsExecResult::Fail) {
          if (opcode == D3DSIO_LOOP) regs.loop = savedLoop;
          return SimpleVsExecResult::Fail;
        }
        if (loopResult == SimpleVsExecResult::Break) {
          break;
        }
        if (loopResult == SimpleVsExecResult::Ret) {
          if (opcode == D3DSIO_LOOP) regs.loop = savedLoop;
          return SimpleVsExecResult::Ret;
        }
        loopValue += loopStep;
      }
      if (opcode == D3DSIO_LOOP) regs.loop = savedLoop;
      index = afterEnd;
      continue;
    }
    if (opcode == D3DSIO_ENDREP || opcode == D3DSIO_ENDLOOP) {
      return SimpleVsExecResult::Fail;
    }
    if (opcode == D3DSIO_IF || opcode == D3DSIO_IFC) {
      float condition[4]{};
      float rhs[4]{};
      if (!predicateAllows) {
        if (!simpleVsSkipControlBlock(words, index, false)) {
          return SimpleVsExecResult::Fail;
        }
        continue;
      }
      if (!simpleVsReadSource(regs, io.major, operands[0], condition, relAddrOperands[0])) {
        return SimpleVsExecResult::Fail;
      }
      bool takeBranch = condition[0] != 0.0f;
      if (opcode == D3DSIO_IFC) {
        if (!simpleVsReadSource(regs, io.major, operands[1], rhs, relAddrOperands[1])) {
          return SimpleVsExecResult::Fail;
        }
        takeBranch = simpleVsIfcCompare(token, condition[0], rhs[0]);
      }
      if (!takeBranch && !simpleVsSkipControlBlock(words, index, true)) {
        return SimpleVsExecResult::Fail;
      }
      continue;
    }
    if (opcode == D3DSIO_ELSE) {
      if (!simpleVsSkipControlBlock(words, index, false)) {
        return SimpleVsExecResult::Fail;
      }
      continue;
    }
    if (opcode == D3DSIO_ENDIF) {
      continue;
    }
    if (opcode == D3DSIO_DEF) {
      if (shaderRegType(operands[0]) != D3DSPR_CONST) return SimpleVsExecResult::Fail;
      auto* dst = simpleVsRegister(regs, io.major, D3DSPR_CONST, shaderRegIndex(operands[0]));
      if (!dst) return SimpleVsExecResult::Fail;
      std::memcpy(dst->data(), operands + 1, sizeof(float) * 4u);
      continue;
    }
    if (opcode == D3DSIO_DEFI) {
      if (shaderRegType(operands[0]) != D3DSPR_CONSTINT) {
        return SimpleVsExecResult::Fail;
      }
      const UINT indexConst = shaderRegIndex(operands[0]);
      if (indexConst >= regs.constantInt.size()) {
        return SimpleVsExecResult::Fail;
      }
      for (UINT i = 0; i < 4; ++i) {
        regs.constantInt[indexConst][i] = static_cast<int32_t>(operands[i + 1u]);
      }
      continue;
    }
    if (opcode == D3DSIO_DEFB) {
      if (operandCount < 2u) return SimpleVsExecResult::Fail;
      if (shaderRegType(operands[0]) != D3DSPR_CONSTBOOL) {
        return SimpleVsExecResult::Fail;
      }
      UINT indexConst = shaderRegIndex(operands[0]);
      if (simpleProcessShaderTokenHasRelAddr(operands[0])) {
        if (!simpleVsSourceIndex(regs, io.major, operands[0], relAddrOperands[0],
                                 static_cast<UINT>(regs.constantBool.size()), indexConst)) {
          return SimpleVsExecResult::Fail;
        }
      } else if (indexConst >= regs.constantBool.size()) {
        return SimpleVsExecResult::Fail;
      }
      regs.constantBool[indexConst] = operands[1] != 0u ? 1u : 0u;
      continue;
    }
    if (opcode == D3DSIO_TEXLDL) {
      if (operandCount < 3u || shaderRegType(operands[2]) != D3DSPR_SAMPLER) {
        return SimpleVsExecResult::Fail;
      }
      float coord[4]{};
      if (!simpleVsReadSource(regs, io.major, operands[1], coord, relAddrOperands[1]) ||
          !simpleVsSampleTexture2D(textures, shaderRegIndex(operands[2]), coord, coord) ||
          !simpleVsWriteDest(regs, io.major, operands[0], coord, relAddrOperands[0],
                             predLaneMask)) {
        return SimpleVsExecResult::Fail;
      }
      continue;
    }

    float a[4]{};
    float b[4]{};
    float c[4]{};
    float out[4]{};
    if (operandCount >= 2 &&
        !simpleVsReadSource(regs, io.major, operands[1], a, relAddrOperands[1])) {
      return SimpleVsExecResult::Fail;
    }
    if (operandCount >= 3 &&
        !simpleVsReadSource(regs, io.major, operands[2], b, relAddrOperands[2])) {
      return SimpleVsExecResult::Fail;
    }
    if (operandCount >= 4 &&
        !simpleVsReadSource(regs, io.major, operands[3], c, relAddrOperands[3])) {
      return SimpleVsExecResult::Fail;
    }
    switch (opcode) {
      case D3DSIO_MOV:
        std::memcpy(out, a, sizeof(out));
        break;
      case D3DSIO_RCP: {
        const float value = a[0] != 0.0f ? (1.0f / a[0]) : std::numeric_limits<float>::max();
        out[0] = out[1] = out[2] = out[3] = value;
        break;
      }
      case D3DSIO_RSQ: {
        const float av = std::fabs(a[0]);
        const float value = av > 0.0f ? (1.0f / std::sqrt(av)) : std::numeric_limits<float>::max();
        out[0] = out[1] = out[2] = out[3] = value;
        break;
      }
      case D3DSIO_FRC:
        for (UINT i = 0; i < 4; ++i)
          out[i] = a[i] - std::floor(a[i]);
        break;
      case D3DSIO_ABS:
        for (UINT i = 0; i < 4; ++i)
          out[i] = std::fabs(a[i]);
        break;
      case D3DSIO_SGN:
        for (UINT i = 0; i < 4; ++i) {
          out[i] = a[i] > 0.0f ? 1.0f : (a[i] < 0.0f ? -1.0f : 0.0f);
        }
        break;
      case D3DSIO_SINCOS:
        // D3D9 SINCOS spec: dst.x = cos(src0.x), dst.y = sin(src0.x).
        out[0] = std::cos(a[0]);
        out[1] = std::sin(a[0]);
        out[2] = 0.0f;
        out[3] = 0.0f;
        break;
      case D3DSIO_EXP: {
        const float v = std::exp2(a[0]);
        out[0] = out[1] = out[2] = out[3] = v;
        break;
      }
      case D3DSIO_EXPP:
        if (io.major < 2u) {
          // Matches Lean ShaderAluParitySemantics.ExppLoweringMode::Sm1FourComponent.
          const float s = a[0];
          const float fl = std::floor(s);
          out[0] = std::exp2(fl);
          out[1] = s - fl;
          out[2] = std::exp2(s);
          out[3] = 1.0f;
        } else {
          const float v = std::exp2(a[0]);
          out[0] = out[1] = out[2] = out[3] = v;
        }
        break;
      case D3DSIO_LOGP:
        if (io.major < 2u) {
          const float s = std::fabs(a[0]);
          if (s == 0.0f) {
            out[0] = -std::numeric_limits<float>::max();
            out[1] = 1.0f;
            out[2] = -std::numeric_limits<float>::max();
            out[3] = 1.0f;
          } else {
            const float lg = std::log2(s);
            const float fl = std::floor(lg);
            out[0] = fl;
            out[1] = s * std::exp2(-fl);
            out[2] = lg;
            out[3] = 1.0f;
          }
          break;
        }
        [[fallthrough]];
      case D3DSIO_LOG: {
        const float s = std::fabs(a[0]);
        const float v = s > 0.0f ? std::log2(s) : -std::numeric_limits<float>::max();
        out[0] = out[1] = out[2] = out[3] = v;
        break;
      }
      case D3DSIO_LIT: {
        const float x = a[0];
        const float y = a[1];
        const float w = std::max(-128.0f, std::min(128.0f, a[3]));
        out[0] = 1.0f;
        out[1] = std::max(x, 0.0f);
        // Matches Lean semD3d9LitSpecularActive: (x > 0 && y > 0) guards 0^0 -> 0.
        out[2] = (x > 0.0f && y > 0.0f) ? std::pow(y, w) : 0.0f;
        out[3] = 1.0f;
        break;
      }
      case D3DSIO_ADD:
        for (UINT i = 0; i < 4; ++i)
          out[i] = a[i] + b[i];
        break;
      case D3DSIO_SUB:
        for (UINT i = 0; i < 4; ++i)
          out[i] = a[i] - b[i];
        break;
      case D3DSIO_MUL:
        for (UINT i = 0; i < 4; ++i)
          out[i] = a[i] * b[i];
        break;
      case D3DSIO_MAD:
        for (UINT i = 0; i < 4; ++i)
          out[i] = a[i] * b[i] + c[i];
        break;
      case D3DSIO_LRP:
        for (UINT i = 0; i < 4; ++i)
          out[i] = a[i] * b[i] + (1.0f - a[i]) * c[i];
        break;
      case D3DSIO_SLT:
        for (UINT i = 0; i < 4; ++i)
          out[i] = a[i] < b[i] ? 1.0f : 0.0f;
        break;
      case D3DSIO_SGE:
        for (UINT i = 0; i < 4; ++i)
          out[i] = a[i] >= b[i] ? 1.0f : 0.0f;
        break;
      case D3DSIO_MIN:
        for (UINT i = 0; i < 4; ++i)
          out[i] = std::min(a[i], b[i]);
        break;
      case D3DSIO_MAX:
        for (UINT i = 0; i < 4; ++i)
          out[i] = std::max(a[i], b[i]);
        break;
      case D3DSIO_CND:
        for (UINT i = 0; i < 4; ++i)
          out[i] = a[i] > 0.5f ? b[i] : c[i];
        break;
      case D3DSIO_CMP:
        for (UINT i = 0; i < 4; ++i)
          out[i] = a[i] >= 0.0f ? b[i] : c[i];
        break;
      case D3DSIO_DP3: {
        const float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        out[0] = out[1] = out[2] = out[3] = dot;
        break;
      }
      case D3DSIO_DP4: {
        const float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
        out[0] = out[1] = out[2] = out[3] = dot;
        break;
      }
      case D3DSIO_DP2ADD: {
        const float value = a[0] * b[0] + a[1] * b[1] + c[0];
        out[0] = out[1] = out[2] = out[3] = value;
        break;
      }
      case D3DSIO_POW: {
        // D3D9 POW is scalar abs(src0)^src1, matching the Metal
        // emitter used by the draw path.
        const float value = std::pow(std::abs(a[0]), b[0]);
        out[0] = out[1] = out[2] = out[3] = value;
        break;
      }
      case D3DSIO_CRS:
        out[0] = a[1] * b[2] - a[2] * b[1];
        out[1] = a[2] * b[0] - a[0] * b[2];
        out[2] = a[0] * b[1] - a[1] * b[0];
        out[3] = 1.0f;
        break;
      case D3DSIO_DST:
        out[0] = 1.0f;
        out[1] = a[1] * b[1];
        out[2] = a[2];
        out[3] = b[3];
        break;
      case D3DSIO_NRM: {
        const float lenSq = a[0] * a[0] + a[1] * a[1] + a[2] * a[2];
        const float invLen = lenSq > 0.0f ? 1.0f / std::sqrt(lenSq) : 0.0f;
        out[0] = a[0] * invLen;
        out[1] = a[1] * invLen;
        out[2] = a[2] * invLen;
        out[3] = a[3] * invLen;
        break;
      }
      case D3DSIO_M4x4: {
        UINT base = 0;
        if (!simpleVsConstantMatrixBase(regs, io.major, operands[2], relAddrOperands[2], 4u,
                                        base)) {
          return SimpleVsExecResult::Fail;
        }
        for (UINT row = 0; row < 4; ++row) {
          const auto& c = regs.constant[base + row];
          out[row] = a[0] * c[0] + a[1] * c[1] + a[2] * c[2] + a[3] * c[3];
        }
        break;
      }
      case D3DSIO_M4x3: {
        UINT base = 0;
        if (!simpleVsConstantMatrixBase(regs, io.major, operands[2], relAddrOperands[2], 3u,
                                        base)) {
          return SimpleVsExecResult::Fail;
        }
        for (UINT row = 0; row < 3; ++row) {
          const auto& k = regs.constant[base + row];
          out[row] = a[0] * k[0] + a[1] * k[1] + a[2] * k[2] + a[3] * k[3];
        }
        out[3] = 1.0f;
        break;
      }
      case D3DSIO_M3x4: {
        UINT base = 0;
        if (!simpleVsConstantMatrixBase(regs, io.major, operands[2], relAddrOperands[2], 4u,
                                        base)) {
          return SimpleVsExecResult::Fail;
        }
        for (UINT row = 0; row < 4; ++row) {
          const auto& k = regs.constant[base + row];
          out[row] = a[0] * k[0] + a[1] * k[1] + a[2] * k[2];
        }
        break;
      }
      case D3DSIO_M3x3: {
        UINT base = 0;
        if (!simpleVsConstantMatrixBase(regs, io.major, operands[2], relAddrOperands[2], 3u,
                                        base)) {
          return SimpleVsExecResult::Fail;
        }
        for (UINT row = 0; row < 3; ++row) {
          const auto& k = regs.constant[base + row];
          out[row] = a[0] * k[0] + a[1] * k[1] + a[2] * k[2];
        }
        out[3] = 1.0f;
        break;
      }
      case D3DSIO_M3x2: {
        UINT base = 0;
        if (!simpleVsConstantMatrixBase(regs, io.major, operands[2], relAddrOperands[2], 2u,
                                        base)) {
          return SimpleVsExecResult::Fail;
        }
        for (UINT row = 0; row < 2; ++row) {
          const auto& k = regs.constant[base + row];
          out[row] = a[0] * k[0] + a[1] * k[1] + a[2] * k[2];
        }
        out[2] = 0.0f;
        out[3] = 0.0f;
        break;
      }
      default:
        return SimpleVsExecResult::Fail;
    }
    if (!simpleVsWriteDest(regs, io.major, operands[0], out, relAddrOperands[0], predLaneMask)) {
      return SimpleVsExecResult::Fail;
    }
  }
  return SimpleVsExecResult::Ok;
}

static bool executeSimpleProcessVertexShader(const std::vector<DWORD>& words,
                                             const ProcessShaderIo& io, SimpleVsRegisters& regs,
                                             const SimpleVsTextureState* textures) {
  const SimpleVsExecResult result =
      executeSimpleProcessVertexShaderRange(words, io, regs, textures, 1, words.size(), 0);
  return result == SimpleVsExecResult::Ok || result == SimpleVsExecResult::Ret;
}

HRESULT processVertices(const Context& context, UINT srcStart, UINT dstIndex, UINT vertexCount,
                        IDirect3DVertexBuffer9* dstBuffer, IDirect3DVertexDeclaration9* declaration,
                        DWORD flags) noexcept {
  processVerticesDebugLog(
      "device_process_vertices device=%p srcStart=%u dstIndex=%u vertexCount=%u dst=%p decl=%p "
      "flags=0x%x",
      context.deviceIdentity, srcStart, dstIndex, vertexCount, dstBuffer, declaration,
      (unsigned)flags);
  auto invalid = [&](const char* reason) {
    processVerticesDebugLog("device_process_vertices invalid: %s", reason);
    return D3DERR_INVALIDCALL;
  };
  if (!dstBuffer) return invalid("null destination buffer");
  if (!context.device || !context.deviceIdentity) return invalid("null device");
  D3D9PeValidatedVertexBuffer destination{};
  D3D9PeValidatedDeclaration outputDeclaration{};
  D3D9PeValidatedDeclaration inputDeclaration{};
  D3D9PeValidatedVertexShader vertexShader{};
  if (FAILED(D3D9PeValidateVertexBuffer(dstBuffer, context.deviceIdentity, &destination)) ||
      FAILED(D3D9PeValidateVertexDecl(declaration, context.deviceIdentity, &outputDeclaration)) ||
      FAILED(D3D9PeValidateVertexDecl(context.vertexDeclaration, context.deviceIdentity,
                                      &inputDeclaration)) ||
      FAILED(D3D9PeValidateVertexShader(context.vertexShader, context.deviceIdentity,
                                        &vertexShader))) {
    return invalid("foreign or invalid destination state");
  }
  std::array<D9CBuffer*, D9C_DRAW_PACKET_MAX_STREAMS> validatedStreamRaw{};
  for (std::size_t i = 0; i < context.streamSources.size(); ++i) {
    auto* stream = context.streamSources[i];
    D3D9PeValidatedVertexBuffer validatedStream{};
    if (FAILED(D3D9PeValidateVertexBuffer(stream, context.deviceIdentity, &validatedStream))) {
      return invalid("foreign or invalid source stream");
    }
    validatedStreamRaw[i] = validatedStream.raw();
  }
  std::array<D9CTexture*, D9C_DRAW_PACKET_MAX_TEXTURES> validatedTextureRaw{};
  for (std::size_t i = 0; i < context.textures.size(); ++i) {
    auto* texture = context.textures[i];
    D3D9PeValidatedTexture validatedTexture{};
    if (FAILED(D3D9PeValidateTexture(texture, context.deviceIdentity, &validatedTexture))) {
      return invalid("foreign or invalid texture");
    }
    validatedTextureRaw[i] = validatedTexture.raw();
  }
  if (vertexCount == 0) return S_OK;
  if (flags & ~D3DPV_DONOTCOPYDATA) return invalid("flags unsupported");
  const bool programmable = context.vertexShader != nullptr;
  std::vector<DWORD> shaderWords;
  ProcessShaderIo shaderIo{};
  if (programmable) {
    UINT shaderBytes = 0;
    HRESULT shaderHr = context.vertexShader->GetFunction(nullptr, &shaderBytes);
    if (FAILED(shaderHr) || shaderBytes == 0 || (shaderBytes % sizeof(DWORD)) != 0) {
      return invalid("shader bytecode query failed");
    }
    try {
      shaderWords.resize(shaderBytes / sizeof(DWORD));
    } catch (const std::bad_alloc&) {
      return E_OUTOFMEMORY;
    } catch (...) {
      return D3DERR_INVALIDCALL;
    }
    shaderHr = context.vertexShader->GetFunction(shaderWords.data(), &shaderBytes);
    if (FAILED(shaderHr) || !analyzeSimpleProcessVertexShader(shaderWords, shaderIo)) {
      return invalid("shader analysis failed");
    }
  }
  D9CBuffer* dstRaw = destination.raw();
  if (!dstRaw) return invalid("raw destination buffer missing");
  D9CBufferDesc dstDesc{};
  if (FAILED(hr32(dxmt9c_buffer_get_desc(dstRaw, &dstDesc)))) {
    return invalid("destination desc failed");
  }
  FvfProcessLayout srcLayout{};
  FvfProcessLayout dstLayout{};
  bool sourceLayoutFromDeclaration = false;
  if (context.fvf != 0) {
    const DWORD positionMask = context.fvf & D3DFVF_POSITION_MASK;
    if ((positionMask != D3DFVF_XYZ &&
         (programmable ? (positionMask != D3DFVF_XYZW && !processFvfXyzbPosition(positionMask))
                       : !processFvfXyzbPosition(positionMask))) ||
        !describeProcessFvf(context.fvf, srcLayout)) {
      return invalid("source FVF unsupported");
    }
  } else if (context.vertexDeclaration) {
    sourceLayoutFromDeclaration = true;
    if (!describeProcessDeclaration(context.vertexDeclaration, srcLayout, false,
                                    inputDeclaration.raw())) {
      return invalid("source declaration unsupported");
    }
  } else {
    return invalid("no source layout");
  }
  if (declaration) {
    if (!describeProcessDeclaration(declaration, dstLayout, true, outputDeclaration.raw())) {
      return invalid("destination declaration unsupported");
    }
  } else {
    if ((dstDesc.fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW ||
        (dstDesc.fvf & D3DFVF_NORMAL) != 0 || !describeProcessFvf(dstDesc.fvf, dstLayout)) {
      return invalid("destination FVF unsupported");
    }
  }
  if (dstLayout.positionBytes != 16u) {
    return invalid("destination lacks POSITIONT");
  }
  auto renderStateValue = [&](D3DRENDERSTATETYPE state) -> DWORD {
    uint32_t shadowValue = 0;
    if (context.state.renderStateShadowTyped().get(
            renderStateSlotKey(static_cast<std::uint32_t>(state)), shadowValue)) {
      return shadowValue;
    }
    return dxmt9::d3d9::defaultRenderStateValue(static_cast<std::uint32_t>(state),
                                                context.enableAutoDepthStencil);
  };
  // A32: D3DRS_LIGHTING evaluates emissive/ambient even without a vertex normal.
  const bool processLighting = !programmable && renderStateValue(D3DRS_LIGHTING) != 0;
  const bool processSpecularLighting =
      processLighting && renderStateValue(D3DRS_SPECULARENABLE) != 0;
  const bool processColorVertex = processLighting && renderStateValue(D3DRS_COLORVERTEX) != 0;
  UINT fixedBlendWeightCount = 0;
  bool fixedIndexedVertexBlend = false;
  const DWORD vertexBlendState =
      programmable ? D3DVBF_DISABLE : renderStateValue(D3DRS_VERTEXBLEND);
  if (!programmable && vertexBlendState != D3DVBF_DISABLE) {
    fixedIndexedVertexBlend = renderStateValue(D3DRS_INDEXEDVERTEXBLENDENABLE) != FALSE;
    switch (vertexBlendState) {
      case D3DVBF_1WEIGHTS:
        fixedBlendWeightCount = 1;
        break;
      case D3DVBF_2WEIGHTS:
        fixedBlendWeightCount = 2;
        break;
      case D3DVBF_3WEIGHTS:
        fixedBlendWeightCount = 3;
        break;
      default:
        return invalid("vertex blending mode unsupported");
    }
  }
  auto processStreamInstanced = [&](UINT stream) {
    return (context.streamFrequencies[stream] & D3DSTREAMSOURCE_INSTANCEDATA) != 0u;
  };
  UINT srcReadBytes[D9C_DRAW_PACKET_MAX_STREAMS]{};
  auto requirePositionRead = [&]() {
    srcReadBytes[srcLayout.positionStream] = std::max(
        srcReadBytes[srcLayout.positionStream], srcLayout.positionOffset + srcLayout.positionBytes);
  };
  auto requireNormalRead = [&]() -> bool {
    if (!srcLayout.normal) return false;
    srcReadBytes[srcLayout.normalStream] = std::max(srcReadBytes[srcLayout.normalStream],
                                                    srcLayout.normalOffset + srcLayout.normalBytes);
    return true;
  };
  auto requireTangentRead = [&]() -> bool {
    if (!srcLayout.tangent) return false;
    srcReadBytes[srcLayout.tangentStream] = std::max(
        srcReadBytes[srcLayout.tangentStream], srcLayout.tangentOffset + srcLayout.tangentBytes);
    return true;
  };
  auto requireBinormalRead = [&]() -> bool {
    if (!srcLayout.binormal) return false;
    srcReadBytes[srcLayout.binormalStream] = std::max(
        srcReadBytes[srcLayout.binormalStream], srcLayout.binormalOffset + srcLayout.binormalBytes);
    return true;
  };
  auto requireBlendWeightRead = [&]() -> bool {
    if (!srcLayout.blendWeight) return false;
    srcReadBytes[srcLayout.blendWeightStream] =
        std::max(srcReadBytes[srcLayout.blendWeightStream],
                 srcLayout.blendWeightOffset + srcLayout.blendWeightBytes);
    return true;
  };
  auto requireBlendIndicesRead = [&]() -> bool {
    if (!srcLayout.blendIndices) return false;
    srcReadBytes[srcLayout.blendIndicesStream] =
        std::max(srcReadBytes[srcLayout.blendIndicesStream],
                 srcLayout.blendIndicesOffset + srcLayout.blendIndicesBytes);
    return true;
  };
  auto requirePSizeRead = [&]() -> bool {
    if (!srcLayout.psize) return false;
    srcReadBytes[srcLayout.psizeStream] =
        std::max(srcReadBytes[srcLayout.psizeStream], srcLayout.psizeOffset + 4u);
    return true;
  };
  auto requireDiffuseRead = [&]() -> bool {
    if (!srcLayout.diffuse) return false;
    srcReadBytes[srcLayout.diffuseStream] = std::max(
        srcReadBytes[srcLayout.diffuseStream], srcLayout.diffuseOffset + srcLayout.diffuseBytes);
    return true;
  };
  auto requireSpecularRead = [&]() -> bool {
    if (!srcLayout.specular) return false;
    srcReadBytes[srcLayout.specularStream] = std::max(
        srcReadBytes[srcLayout.specularStream], srcLayout.specularOffset + srcLayout.specularBytes);
    return true;
  };
  auto requireMaterialColorRead = [&](DWORD source) -> bool {
    if (!processColorVertex) return true;
    // Per D3D9 FFP semantics (FfpLightingSemantics.lean, R-VERIF-32.1): when
    // COLOR0/COLOR1 is absent from the source vertex layout, D3DMCS_COLOR1 /
    // D3DMCS_COLOR2 fall back to D3DMCS_MATERIAL rather than failing.
    if (source == D3DMCS_COLOR1) return srcLayout.diffuse ? requireDiffuseRead() : true;
    if (source == D3DMCS_COLOR2) return srcLayout.specular ? requireSpecularRead() : true;
    return true;
  };
  auto inferTrailingTexcoord0Read = [&]() -> bool {
    if (!sourceLayoutFromDeclaration || srcLayout.texBytes[0] != 0u ||
        srcLayout.streamStride[0] == 0u) {
      return false;
    }
    const UINT offset = srcLayout.streamStride[0];
    const UINT bytes = 2u * sizeof(float);
    if (context.streamStrides[0] < offset + bytes) return false;
    // Windows accepts ProcessVertices content that leaves TEXCOORD0
    // out of a narrow explicit declaration while still carrying the
    // legacy FVF float2 tail in stream 0. Keep this compatibility
    // path limited to TEXCOORD0 and only when the bound stride proves
    // the tail exists.
    srcLayout.texCount = std::max<UINT>(srcLayout.texCount, 1u);
    srcLayout.texStream[0] = 0u;
    srcLayout.texOffset[0] = offset;
    srcLayout.texBytes[0] = bytes;
    srcLayout.texType[0] = D3DDECLTYPE_FLOAT2;
    srcReadBytes[0] = std::max(srcReadBytes[0], offset + bytes);
    return true;
  };
  auto requireTexRead = [&](UINT i, bool requireMatchingBytes) -> bool {
    const bool hasTex = i < srcLayout.texCount && srcLayout.texBytes[i] != 0u;
    if (!hasTex && i == 0u && !requireMatchingBytes && inferTrailingTexcoord0Read()) {
      return true;
    }
    if (!hasTex || (requireMatchingBytes && (dstLayout.texBytes[i] != srcLayout.texBytes[i] ||
                                             dstLayout.texType[i] != srcLayout.texType[i]))) {
      return false;
    }
    srcReadBytes[srcLayout.texStream[i]] = std::max(srcReadBytes[srcLayout.texStream[i]],
                                                    srcLayout.texOffset[i] + srcLayout.texBytes[i]);
    return true;
  };
  auto findGenericInput = [&](UINT usage,
                              UINT usageIndex) -> const FvfProcessLayout::GenericInput* {
    for (UINT i = 0; i < srcLayout.genericInputCount; ++i) {
      const auto& generic = srcLayout.genericInput[i];
      if (generic.usage == usage && generic.usageIndex == usageIndex) {
        return &generic;
      }
    }
    return nullptr;
  };
  auto requireGenericRead = [&](UINT usage, UINT usageIndex) -> bool {
    const auto* generic = findGenericInput(usage, usageIndex);
    if (!generic) return false;
    srcReadBytes[generic->stream] =
        std::max(srcReadBytes[generic->stream], generic->offset + generic->bytes);
    return true;
  };
  if (programmable) {
    if (!shaderIo.hasOutputPosition) return invalid("shader lacks position output");
    if (dstLayout.psize && !shaderIo.hasOutputPSize) return invalid("shader lacks psize output");
    if (dstLayout.diffuse && !shaderIo.hasOutputDiffuse)
      return invalid("shader lacks diffuse output");
    if (dstLayout.specular && !shaderIo.hasOutputSpecular)
      return invalid("shader lacks specular output");
    for (UINT i = 0; i < dstLayout.texCount; ++i) {
      if (dstLayout.texBytes[i] == 0u) continue;
      if (!shaderIo.hasOutputTex[i]) return invalid("shader lacks texcoord output");
    }
    // vs_1_x maps every v# to a fixed FFP semantic by default. We must
    // only require streams for v# that the shader actually reads as a
    // source operand (or DCL'd, for vs_2.0+/3.0). usedInputMask was
    // populated by the operand scan in analyzeSimpleProcessVertexShader.
    auto inputUsed = [&](int regIdx) {
      if (regIdx < 0 || regIdx >= 32) return false;
      if (shaderIo.major < 3u) {
        return (shaderIo.usedInputMask & (1u << regIdx)) != 0u;
      }
      return true;  // sm3 requires DCL — presence implies use
    };
    if (inputUsed(shaderIo.inputPosition)) requirePositionRead();
    if (inputUsed(shaderIo.inputNormal) && !requireNormalRead())
      return invalid("shader normal input missing");
    if (inputUsed(shaderIo.inputTangent) && !requireTangentRead())
      return invalid("shader tangent input missing");
    if (inputUsed(shaderIo.inputBinormal) && !requireBinormalRead())
      return invalid("shader binormal input missing");
    if (inputUsed(shaderIo.inputBlendWeight) && !requireBlendWeightRead())
      return invalid("shader blendweight input missing");
    if (inputUsed(shaderIo.inputBlendIndices) && !requireBlendIndicesRead())
      return invalid("shader blendindices input missing");
    if (inputUsed(shaderIo.inputPSize) && !requirePSizeRead())
      return invalid("shader psize input missing");
    if (inputUsed(shaderIo.inputDiffuse) && !requireDiffuseRead())
      return invalid("shader diffuse input missing");
    if (inputUsed(shaderIo.inputSpecular) && !requireSpecularRead())
      return invalid("shader specular input missing");
    for (UINT i = 0; i < 8; ++i) {
      if (inputUsed(shaderIo.inputTex[i]) && !requireTexRead(i, false)) {
        return invalid("shader texcoord input missing");
      }
    }
    for (UINT i = 0; i < shaderIo.inputGenericCount; ++i) {
      const auto& generic = shaderIo.inputGeneric[i];
      if (!requireGenericRead(generic.usage, generic.usageIndex)) {
        return invalid("shader generic input missing");
      }
    }
  } else {
    requirePositionRead();
    if (fixedBlendWeightCount != 0u && !requireBlendWeightRead()) {
      return invalid("vertex blending weight input missing");
    }
    if (fixedIndexedVertexBlend && !requireBlendIndicesRead()) {
      return invalid("indexed vertex blending indices missing");
    }
    if (dstLayout.diffuse) {
      if (processLighting) {
        if (srcLayout.normal) (void)requireNormalRead();
      } else if (srcLayout.diffuse) {
        (void)requireDiffuseRead();
      }
    }
    if (dstLayout.specular && processSpecularLighting) {
      if (srcLayout.normal) (void)requireNormalRead();
    } else if (dstLayout.specular && srcLayout.specular) {
      (void)requireSpecularRead();
    }
    if (dstLayout.psize && srcLayout.psize) {
      (void)requirePSizeRead();
    }
    if (processLighting) {
      if (!requireMaterialColorRead(renderStateValue(D3DRS_DIFFUSEMATERIALSOURCE))) {
        return invalid("diffuse material source color missing");
      }
      if (!requireMaterialColorRead(renderStateValue(D3DRS_AMBIENTMATERIALSOURCE))) {
        return invalid("ambient material source color missing");
      }
      if (!requireMaterialColorRead(renderStateValue(D3DRS_EMISSIVEMATERIALSOURCE))) {
        return invalid("emissive material source color missing");
      }
      if (processSpecularLighting &&
          !requireMaterialColorRead(renderStateValue(D3DRS_SPECULARMATERIALSOURCE))) {
        return invalid("specular material source color missing");
      }
    }
    for (UINT i = 0; i < dstLayout.texCount; ++i) {
      if (dstLayout.texBytes[i] == 0u || srcLayout.texBytes[i] == 0u) continue;
      if (!requireTexRead(i, true)) return invalid("texcoord passthrough mismatch");
    }
  }
  D9CBuffer* srcRaw[D9C_DRAW_PACKET_MAX_STREAMS]{};
  D9CBufferDesc srcDesc[D9C_DRAW_PACKET_MAX_STREAMS]{};
  uint64_t srcByteStart[D9C_DRAW_PACKET_MAX_STREAMS]{};
  uint64_t srcByteEnd[D9C_DRAW_PACKET_MAX_STREAMS]{};
  D9CBuffer* uniqueSrcRaw[D9C_DRAW_PACKET_MAX_STREAMS]{};
  IDirect3DVertexBuffer9* uniqueSrcCom[D9C_DRAW_PACKET_MAX_STREAMS]{};
  uint64_t uniqueSrcMinStart[D9C_DRAW_PACKET_MAX_STREAMS]{};
  uint64_t uniqueSrcMaxEnd[D9C_DRAW_PACKET_MAX_STREAMS]{};
  std::vector<uint8_t> uniqueSrcCopy[D9C_DRAW_PACKET_MAX_STREAMS]{};
  UINT uniqueSrcCount = 0;
  for (UINT stream = 0; stream < D9C_DRAW_PACKET_MAX_STREAMS; ++stream) {
    if (srcReadBytes[stream] == 0u) continue;
    if (!context.streamSources[stream] ||
        context.streamStrides[stream] < srcLayout.streamStride[stream]) {
      return invalid("source stream missing or stride too small");
    }
    srcRaw[stream] = validatedStreamRaw[stream];
    if (!srcRaw[stream] || FAILED(hr32(dxmt9c_buffer_get_desc(srcRaw[stream], &srcDesc[stream])))) {
      return invalid("source stream desc failed");
    }
    const bool instancedStream = processStreamInstanced(stream);
    const uint64_t firstElement = instancedStream ? 0u : srcStart;
    const uint64_t lastElement = firstElement + (instancedStream ? 0u : vertexCount - 1u);
    srcByteStart[stream] = static_cast<uint64_t>(context.streamOffsets[stream]) +
                           firstElement * context.streamStrides[stream];
    srcByteEnd[stream] = srcByteStart[stream] +
                         (lastElement - firstElement) * context.streamStrides[stream] +
                         srcReadBytes[stream];
    if (srcByteEnd[stream] > srcDesc[stream].size || srcByteEnd[stream] > UINT32_MAX) {
      return invalid("source range out of bounds");
    }
    UINT unique = 0;
    for (; unique < uniqueSrcCount; ++unique) {
      if (uniqueSrcRaw[unique] == srcRaw[stream]) break;
    }
    if (unique == uniqueSrcCount) {
      uniqueSrcRaw[uniqueSrcCount] = srcRaw[stream];
      uniqueSrcCom[uniqueSrcCount] = context.streamSources[stream];
      uniqueSrcMinStart[uniqueSrcCount] = srcByteStart[stream];
      uniqueSrcMaxEnd[uniqueSrcCount] = srcByteEnd[stream];
      ++uniqueSrcCount;
    } else {
      uniqueSrcMinStart[unique] = std::min(uniqueSrcMinStart[unique], srcByteStart[stream]);
      uniqueSrcMaxEnd[unique] = std::max(uniqueSrcMaxEnd[unique], srcByteEnd[stream]);
    }
  }
  const uint64_t dstByteStart = static_cast<uint64_t>(dstIndex) * dstLayout.stride;
  const uint64_t dstByteEnd = dstByteStart + static_cast<uint64_t>(vertexCount) * dstLayout.stride;
  if (dstByteEnd > dstDesc.size || dstByteEnd > UINT32_MAX) {
    return invalid("destination range out of bounds");
  }

  // A29: snapshot source ranges without calling dxmt9c_buffer_lock/unlock so
  // src==dst and app-locked source/destination buffers are never clobbered.
  const uint32_t dstLockOffset = static_cast<uint32_t>(dstByteStart);
  const uint32_t dstLockSize = static_cast<uint32_t>(dstByteEnd - dstByteStart);
  HRESULT hr = D3D_OK;
  for (UINT unique = 0; unique < uniqueSrcCount; ++unique) {
    const uint64_t span = uniqueSrcMaxEnd[unique] - uniqueSrcMinStart[unique];
    try {
      uniqueSrcCopy[unique].resize(static_cast<size_t>(span));
    } catch (...) {
      return E_OUTOFMEMORY;
    }
    hr = D3D9PeReadVertexBufferRange(uniqueSrcCom[unique],
                                     static_cast<UINT>(uniqueSrcMinStart[unique]),
                                     static_cast<UINT>(span), uniqueSrcCopy[unique].data());
    if (FAILED(hr)) {
      return hr;
    }
  }
  std::vector<uint8_t> dstStaging;
  try {
    dstStaging.resize(dstLockSize, 0u);
  } catch (...) {
    return E_OUTOFMEMORY;
  }
  // A46: preserve existing destination bytes (e.g. unused vertex gaps) before
  // encoding only the elements declared in the output declaration.
  hr = D3D9PeReadVertexBufferRange(dstBuffer, dstLockOffset, dstLockSize, dstStaging.data());
  if (FAILED(hr)) {
    return hr;
  }
  void* dstBytes = dstStaging.data();
  const uint8_t* srcBase[D9C_DRAW_PACKET_MAX_STREAMS]{};
  uint64_t srcBaseOrigin[D9C_DRAW_PACKET_MAX_STREAMS]{};
  for (UINT stream = 0; stream < D9C_DRAW_PACKET_MAX_STREAMS; ++stream) {
    if (srcReadBytes[stream] == 0u) continue;
    for (UINT unique = 0; unique < uniqueSrcCount; ++unique) {
      if (uniqueSrcRaw[unique] == srcRaw[stream]) {
        srcBase[stream] = uniqueSrcCopy[unique].data();
        srcBaseOrigin[stream] = uniqueSrcMinStart[unique];
        break;
      }
    }
  }

  const auto& vp = context.state.viewportShadow();
  const float scaleX = static_cast<float>(vp.width) * 0.5f;
  const float scaleY = static_cast<float>(vp.height) * 0.5f;
  const float offsetX = static_cast<float>(vp.x) + scaleX;
  const float offsetY = static_cast<float>(vp.y) + scaleY;
  const float zScale = vp.maxZ - vp.minZ;
  const D9CMatrix worldMatrix = transformOrIdentity(context.state, D3DTS_WORLD);
  const D9CMatrix viewMatrix = transformOrIdentity(context.state, D3DTS_VIEW);
  const D9CMatrix wvp = worldViewProjectionTransform(context.state);
  const D9CMatrix viewProjection =
      multiplyTransformMatrix(viewMatrix, transformOrIdentity(context.state, D3DTS_PROJECTION));
  const bool processNormalizeNormals = renderStateValue(D3DRS_NORMALIZENORMALS) != 0u;
  const bool processLocalViewer = renderStateValue(D3DRS_LOCALVIEWER) != 0u;
  const DWORD processAmbient = processLighting ? renderStateValue(D3DRS_AMBIENT) : 0u;
  auto sourceOffset = [&](UINT stream, UINT vertex) {
    const uint64_t element = processStreamInstanced(stream) ? 0u : vertex;
    return (srcByteStart[stream] - srcBaseOrigin[stream]) + element * context.streamStrides[stream];
  };
  std::array<std::array<float, 4>, 256> shaderConstF{};
  if (programmable && !context.constants.vsConstF.values.empty()) {
    const size_t bytes = std::min(context.constants.vsConstF.values.size(),
                                  shaderConstF.size() * sizeof(shaderConstF[0]));
    std::memcpy(shaderConstF.data(), context.constants.vsConstF.values.data(), bytes);
  }
  std::array<std::array<int32_t, 4>, 16> shaderConstI{};
  if (programmable && !context.constants.vsConstI.values.empty()) {
    const size_t bytes = std::min(context.constants.vsConstI.values.size(),
                                  shaderConstI.size() * sizeof(shaderConstI[0]));
    std::memcpy(shaderConstI.data(), context.constants.vsConstI.values.data(), bytes);
  }
  std::array<uint32_t, 16> shaderConstB{};
  if (programmable && !context.constants.vsConstB.values.empty()) {
    const size_t bytes = std::min(context.constants.vsConstB.values.size(),
                                  shaderConstB.size() * sizeof(shaderConstB[0]));
    std::memcpy(shaderConstB.data(), context.constants.vsConstB.values.data(), bytes);
  }
  SimpleVsTextureState shaderTextures{};
  if (programmable) {
    for (UINT sampler = 0; sampler < shaderTextures.vertexTextures.size(); ++sampler) {
      const UINT samplerSlot = kPeFragmentSamplerSlots + sampler;
      const SamplerIndex samplerIndex = SamplerIndex::fromRaw(samplerSlot);
      const auto samplerStateValue = [&](D3DSAMPLERSTATETYPE type, DWORD fallback) -> DWORD {
        SamplerStateType stateType{};
        uint32_t value = 0;
        if (!samplerStateTypeKey(static_cast<std::uint32_t>(type), stateType)) {
          return fallback;
        }
        if (context.state.samplerStateShadowTyped().get(samplerIndex, stateType, value)) {
          return value;
        }
        return dxmt9::d3d9::defaultSamplerStateValue(samplerSlot, static_cast<std::uint32_t>(type));
      };
      shaderTextures.vertexTextures[sampler] = validatedTextureRaw[samplerSlot];
      shaderTextures.addressU[sampler] = samplerStateValue(D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
      shaderTextures.addressV[sampler] = samplerStateValue(D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
      shaderTextures.borderColor[sampler] = samplerStateValue(D3DSAMP_BORDERCOLOR, 0u);
      shaderTextures.minMipLevel[sampler] = std::max<DWORD>(
          context.textures[samplerSlot] ? context.textures[samplerSlot]->GetLOD() : 0u,
          samplerStateValue(D3DSAMP_MAXMIPLEVEL, 0u));
    }
  }
  auto* dstBase = static_cast<uint8_t*>(dstBytes);
  for (UINT i = 0; i < vertexCount; ++i) {
    auto* dstVertex = dstBase + static_cast<size_t>(i) * dstLayout.stride;
    float clip[4]{};
    float psizeOut = 0.0f;
    float diffuseOut[4]{};
    float specularOut[4]{};
    float texOut[8][4]{};
    float fixedPosition[3]{};
    auto transformPoint = [](const float position[4], const D9CMatrix& matrix, float out[4]) {
      for (UINT col = 0; col < 4; ++col) {
        out[col] = position[0] * matrix.m[col] + position[1] * matrix.m[4 + col] +
                   position[2] * matrix.m[8 + col] + position[3] * matrix.m[12 + col];
      }
    };
    if (programmable) {
      SimpleVsRegisters regs{};
      regs.constant = shaderConstF;
      regs.constantInt = shaderConstI;
      regs.constantBool = shaderConstB;
      auto loadPositionInput = [&](int reg) {
        if (reg < 0 || static_cast<size_t>(reg) >= regs.input.size()) return false;
        const auto* positionSource = srcBase[srcLayout.positionStream] +
                                     sourceOffset(srcLayout.positionStream, i) +
                                     srcLayout.positionOffset;
        return decodeProcessDeclVector(positionSource, srcLayout.positionType,
                                       srcLayout.positionBytes, regs.input[reg]);
      };
      auto loadDeclVectorInput = [&](int reg, UINT stream, UINT offset, UINT type, UINT bytes) {
        if (reg < 0 || static_cast<size_t>(reg) >= regs.input.size()) return false;
        const auto* source = srcBase[stream] + sourceOffset(stream, i) + offset;
        regs.input[reg] = {0.0f, 0.0f, 0.0f, 1.0f};
        switch (type) {
          case D3DDECLTYPE_FLOAT1:
          case D3DDECLTYPE_FLOAT2:
          case D3DDECLTYPE_FLOAT3:
          case D3DDECLTYPE_FLOAT4: {
            if (bytes == 0u || bytes > sizeof(float) * 4u || (bytes % sizeof(float)) != 0u)
              return false;
            const UINT components = bytes / sizeof(float);
            std::memcpy(regs.input[reg].data(), source,
                        std::min<UINT>(components, 4u) * sizeof(float));
            return true;
          }
          case D3DDECLTYPE_SHORT4: {
            int16_t in[4]{};
            std::memcpy(in, source, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = static_cast<float>(in[c]);
            }
            return true;
          }
          case D3DDECLTYPE_SHORT2: {
            int16_t in[2]{};
            std::memcpy(in, source, sizeof(in));
            regs.input[reg][0] = static_cast<float>(in[0]);
            regs.input[reg][1] = static_cast<float>(in[1]);
            return true;
          }
          case D3DDECLTYPE_UBYTE4: {
            uint8_t in[4]{};
            std::memcpy(in, source, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = static_cast<float>(in[c]);
            }
            return true;
          }
          case D3DDECLTYPE_SHORT2N: {
            int16_t in[2]{};
            std::memcpy(in, source, sizeof(in));
            regs.input[reg][0] = snorm16ToFloat(in[0]);
            regs.input[reg][1] = snorm16ToFloat(in[1]);
            return true;
          }
          case D3DDECLTYPE_SHORT4N: {
            int16_t in[4]{};
            std::memcpy(in, source, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = snorm16ToFloat(in[c]);
            }
            return true;
          }
          case D3DDECLTYPE_USHORT2N: {
            uint16_t in[2]{};
            std::memcpy(in, source, sizeof(in));
            regs.input[reg][0] = unorm16ToFloat(in[0]);
            regs.input[reg][1] = unorm16ToFloat(in[1]);
            return true;
          }
          case D3DDECLTYPE_USHORT4N: {
            uint16_t in[4]{};
            std::memcpy(in, source, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = unorm16ToFloat(in[c]);
            }
            return true;
          }
          case D3DDECLTYPE_UBYTE4N: {
            uint8_t in[4]{};
            std::memcpy(in, source, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = static_cast<float>(in[c]) / 255.0f;
            }
            return true;
          }
          case D3DDECLTYPE_DEC3N: {
            uint32_t packed = 0;
            std::memcpy(&packed, source, sizeof(packed));
            regs.input[reg][0] = snorm10ToFloat(packed);
            regs.input[reg][1] = snorm10ToFloat(packed >> 10u);
            regs.input[reg][2] = snorm10ToFloat(packed >> 20u);
            return true;
          }
          case D3DDECLTYPE_UDEC3: {
            uint32_t packed = 0;
            std::memcpy(&packed, source, sizeof(packed));
            regs.input[reg][0] = static_cast<float>(packed & 0x3ffu);
            regs.input[reg][1] = static_cast<float>((packed >> 10u) & 0x3ffu);
            regs.input[reg][2] = static_cast<float>((packed >> 20u) & 0x3ffu);
            return true;
          }
          case D3DDECLTYPE_FLOAT16_2: {
            uint16_t in[2]{};
            std::memcpy(in, source, sizeof(in));
            regs.input[reg][0] = halfToFloat(in[0]);
            regs.input[reg][1] = halfToFloat(in[1]);
            return true;
          }
          case D3DDECLTYPE_FLOAT16_4: {
            uint16_t in[4]{};
            std::memcpy(in, source, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = halfToFloat(in[c]);
            }
            return true;
          }
          case D3DDECLTYPE_D3DCOLOR: {
            DWORD color = 0;
            std::memcpy(&color, source, sizeof(color));
            unpackD3DColor(color, regs.input[reg].data());
            return true;
          }
          default:
            return false;
        }
      };
      auto loadFloatVectorInput = [&](int reg, UINT stream, UINT offset, UINT bytes) {
        if (reg < 0 || static_cast<size_t>(reg) >= regs.input.size()) return false;
        if (bytes == 0u || bytes > sizeof(float) * 4u || (bytes % sizeof(float)) != 0u)
          return false;
        float in[4]{0.0f, 0.0f, 0.0f, 1.0f};
        const auto* source = srcBase[stream] + sourceOffset(stream, i) + offset;
        std::memcpy(in, source, bytes);
        regs.input[reg] = {in[0], in[1], in[2], in[3]};
        return true;
      };
      auto loadUbyte4Input = [&](int reg, UINT stream, UINT offset) {
        if (reg < 0 || static_cast<size_t>(reg) >= regs.input.size()) return false;
        uint8_t in[4]{};
        const auto* source = srcBase[stream] + sourceOffset(stream, i) + offset;
        std::memcpy(in, source, sizeof(in));
        regs.input[reg] = {
            static_cast<float>(in[0]),
            static_cast<float>(in[1]),
            static_cast<float>(in[2]),
            static_cast<float>(in[3]),
        };
        return true;
      };
      auto loadBlendIndicesInput = [&](int reg, UINT stream, UINT offset, UINT type) {
        if (type == D3DDECLTYPE_UBYTE4) {
          return loadUbyte4Input(reg, stream, offset);
        }
        if (type != D3DDECLTYPE_D3DCOLOR || reg < 0 ||
            static_cast<size_t>(reg) >= regs.input.size()) {
          return false;
        }
        DWORD color = 0;
        const auto* source = srcBase[stream] + sourceOffset(stream, i) + offset;
        std::memcpy(&color, source, sizeof(color));
        unpackD3DColor(color, regs.input[reg].data());
        return true;
      };
      auto loadTexInput = [&](int reg, UINT tex) {
        if (reg < 0 || static_cast<size_t>(reg) >= regs.input.size()) return false;
        const auto* texSource = srcBase[srcLayout.texStream[tex]] +
                                sourceOffset(srcLayout.texStream[tex], i) +
                                srcLayout.texOffset[tex];
        regs.input[reg] = {0.0f, 0.0f, 0.0f, 1.0f};
        switch (srcLayout.texType[tex]) {
          case D3DDECLTYPE_FLOAT1:
          case D3DDECLTYPE_FLOAT2:
          case D3DDECLTYPE_FLOAT3:
          case D3DDECLTYPE_FLOAT4: {
            const UINT components = srcLayout.texBytes[tex] / sizeof(float);
            std::memcpy(regs.input[reg].data(), texSource,
                        std::min<UINT>(components, 4u) * sizeof(float));
            return true;
          }
          case D3DDECLTYPE_D3DCOLOR: {
            DWORD color = 0;
            std::memcpy(&color, texSource, sizeof(color));
            unpackD3DColor(color, regs.input[reg].data());
            return true;
          }
          case D3DDECLTYPE_SHORT2: {
            int16_t in[2]{};
            std::memcpy(in, texSource, sizeof(in));
            regs.input[reg][0] = static_cast<float>(in[0]);
            regs.input[reg][1] = static_cast<float>(in[1]);
            return true;
          }
          case D3DDECLTYPE_SHORT4: {
            int16_t in[4]{};
            std::memcpy(in, texSource, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = static_cast<float>(in[c]);
            }
            return true;
          }
          case D3DDECLTYPE_UBYTE4: {
            uint8_t in[4]{};
            std::memcpy(in, texSource, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = static_cast<float>(in[c]);
            }
            return true;
          }
          case D3DDECLTYPE_SHORT2N: {
            int16_t in[2]{};
            std::memcpy(in, texSource, sizeof(in));
            regs.input[reg][0] = snorm16ToFloat(in[0]);
            regs.input[reg][1] = snorm16ToFloat(in[1]);
            return true;
          }
          case D3DDECLTYPE_SHORT4N: {
            int16_t in[4]{};
            std::memcpy(in, texSource, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = snorm16ToFloat(in[c]);
            }
            return true;
          }
          case D3DDECLTYPE_USHORT2N: {
            uint16_t in[2]{};
            std::memcpy(in, texSource, sizeof(in));
            regs.input[reg][0] = unorm16ToFloat(in[0]);
            regs.input[reg][1] = unorm16ToFloat(in[1]);
            return true;
          }
          case D3DDECLTYPE_USHORT4N: {
            uint16_t in[4]{};
            std::memcpy(in, texSource, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = unorm16ToFloat(in[c]);
            }
            return true;
          }
          case D3DDECLTYPE_UBYTE4N: {
            uint8_t in[4]{};
            std::memcpy(in, texSource, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = static_cast<float>(in[c]) / 255.0f;
            }
            return true;
          }
          case D3DDECLTYPE_UDEC3: {
            uint32_t packed = 0;
            std::memcpy(&packed, texSource, sizeof(packed));
            regs.input[reg][0] = static_cast<float>(packed & 0x3ffu);
            regs.input[reg][1] = static_cast<float>((packed >> 10u) & 0x3ffu);
            regs.input[reg][2] = static_cast<float>((packed >> 20u) & 0x3ffu);
            return true;
          }
          case D3DDECLTYPE_DEC3N: {
            uint32_t packed = 0;
            std::memcpy(&packed, texSource, sizeof(packed));
            regs.input[reg][0] = snorm10ToFloat(packed);
            regs.input[reg][1] = snorm10ToFloat(packed >> 10u);
            regs.input[reg][2] = snorm10ToFloat(packed >> 20u);
            return true;
          }
          case D3DDECLTYPE_FLOAT16_2: {
            uint16_t in[2]{};
            std::memcpy(in, texSource, sizeof(in));
            regs.input[reg][0] = halfToFloat(in[0]);
            regs.input[reg][1] = halfToFloat(in[1]);
            return true;
          }
          case D3DDECLTYPE_FLOAT16_4: {
            uint16_t in[4]{};
            std::memcpy(in, texSource, sizeof(in));
            for (UINT c = 0; c < 4u; ++c) {
              regs.input[reg][c] = halfToFloat(in[c]);
            }
            return true;
          }
          default:
            return false;
        }
      };
      // Mirror the validator's usedInputMask gating so we only load
      // v# the shader actually reads. vs_1_x maps every v# to a fixed
      // FFP semantic by default, but issuing a load for a v# that the
      // shader never references would dereference srcBase[stream]
      // for a stream the caller deliberately left unbound.
      auto inputLoadGate = [&](int regIdx) {
        if (regIdx < 0 || regIdx >= 32) return false;
        return (shaderIo.usedInputMask & (1u << regIdx)) != 0u;
      };
      if (inputLoadGate(shaderIo.inputPosition) && !loadPositionInput(shaderIo.inputPosition)) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      if (inputLoadGate(shaderIo.inputNormal) &&
          !loadDeclVectorInput(shaderIo.inputNormal, srcLayout.normalStream, srcLayout.normalOffset,
                               srcLayout.normalType, srcLayout.normalBytes)) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      if (inputLoadGate(shaderIo.inputTangent) &&
          !loadDeclVectorInput(shaderIo.inputTangent, srcLayout.tangentStream,
                               srcLayout.tangentOffset, srcLayout.tangentType,
                               srcLayout.tangentBytes)) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      if (inputLoadGate(shaderIo.inputBinormal) &&
          !loadDeclVectorInput(shaderIo.inputBinormal, srcLayout.binormalStream,
                               srcLayout.binormalOffset, srcLayout.binormalType,
                               srcLayout.binormalBytes)) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      if (inputLoadGate(shaderIo.inputBlendWeight) &&
          !loadDeclVectorInput(shaderIo.inputBlendWeight, srcLayout.blendWeightStream,
                               srcLayout.blendWeightOffset, srcLayout.blendWeightType,
                               srcLayout.blendWeightBytes)) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      if (inputLoadGate(shaderIo.inputBlendIndices) &&
          !loadBlendIndicesInput(shaderIo.inputBlendIndices, srcLayout.blendIndicesStream,
                                 srcLayout.blendIndicesOffset, srcLayout.blendIndicesType)) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      if (inputLoadGate(shaderIo.inputPSize) &&
          !loadFloatVectorInput(shaderIo.inputPSize, srcLayout.psizeStream, srcLayout.psizeOffset,
                                4u)) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      if (inputLoadGate(shaderIo.inputDiffuse) &&
          !loadDeclVectorInput(shaderIo.inputDiffuse, srcLayout.diffuseStream,
                               srcLayout.diffuseOffset, srcLayout.diffuseType,
                               srcLayout.diffuseBytes)) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      if (inputLoadGate(shaderIo.inputSpecular) &&
          !loadDeclVectorInput(shaderIo.inputSpecular, srcLayout.specularStream,
                               srcLayout.specularOffset, srcLayout.specularType,
                               srcLayout.specularBytes)) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      for (UINT tex = 0; tex < 8; ++tex) {
        if (inputLoadGate(shaderIo.inputTex[tex]) && !loadTexInput(shaderIo.inputTex[tex], tex)) {
          hr = D3DERR_INVALIDCALL;
          break;
        }
      }
      if (FAILED(hr)) break;
      for (UINT genericIndex = 0; genericIndex < shaderIo.inputGenericCount; ++genericIndex) {
        const auto& shaderGeneric = shaderIo.inputGeneric[genericIndex];
        const auto* generic = findGenericInput(shaderGeneric.usage, shaderGeneric.usageIndex);
        if (!generic || !loadDeclVectorInput(shaderGeneric.reg, generic->stream, generic->offset,
                                             generic->type, generic->bytes)) {
          hr = D3DERR_INVALIDCALL;
          break;
        }
      }
      if (FAILED(hr)) break;
      if (!executeSimpleProcessVertexShader(shaderWords, shaderIo, regs, &shaderTextures)) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      const auto* positionReg = simpleVsRegister(regs, shaderIo.major, shaderIo.outputPosition.type,
                                                 shaderIo.outputPosition.index);
      if (!positionReg) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      std::memcpy(clip, positionReg->data(), sizeof(clip));
      if (dstLayout.psize) {
        const auto* psizeReg = simpleVsRegister(regs, shaderIo.major, shaderIo.outputPSize.type,
                                                shaderIo.outputPSize.index);
        if (!psizeReg) {
          hr = D3DERR_INVALIDCALL;
          break;
        }
        psizeOut = (*psizeReg)[0];
      }
      if (dstLayout.diffuse) {
        const auto* colorReg = simpleVsRegister(regs, shaderIo.major, shaderIo.outputDiffuse.type,
                                                shaderIo.outputDiffuse.index);
        if (!colorReg) {
          hr = D3DERR_INVALIDCALL;
          break;
        }
        std::memcpy(diffuseOut, colorReg->data(), sizeof(diffuseOut));
      }
      if (dstLayout.specular) {
        const auto* colorReg = simpleVsRegister(regs, shaderIo.major, shaderIo.outputSpecular.type,
                                                shaderIo.outputSpecular.index);
        if (!colorReg) {
          hr = D3DERR_INVALIDCALL;
          break;
        }
        std::memcpy(specularOut, colorReg->data(), sizeof(specularOut));
      }
      for (UINT tex = 0; tex < dstLayout.texCount; ++tex) {
        if (dstLayout.texBytes[tex] == 0u) continue;
        const auto* texReg = simpleVsRegister(regs, shaderIo.major, shaderIo.outputTex[tex].type,
                                              shaderIo.outputTex[tex].index);
        if (!texReg) {
          hr = D3DERR_INVALIDCALL;
          break;
        }
        std::memcpy(texOut[tex], texReg->data(), sizeof(texOut[tex]));
      }
      if (FAILED(hr)) break;
    } else {
      std::array<float, 4> in{};
      const auto* positionSource = srcBase[srcLayout.positionStream] +
                                   sourceOffset(srcLayout.positionStream, i) +
                                   srcLayout.positionOffset;
      if (!decodeProcessDeclVector(positionSource, srcLayout.positionType, srcLayout.positionBytes,
                                   in)) {
        hr = D3DERR_INVALIDCALL;
        break;
      }
      fixedPosition[0] = in[0];
      fixedPosition[1] = in[1];
      fixedPosition[2] = in[2];
      if (dstLayout.psize && srcLayout.psize) {
        const auto* psizeSource = srcBase[srcLayout.psizeStream] +
                                  sourceOffset(srcLayout.psizeStream, i) + srcLayout.psizeOffset;
        std::memcpy(&psizeOut, psizeSource, sizeof(psizeOut));
      }
      const float position[4] = {in[0], in[1], in[2], 1.0f};
      if (fixedBlendWeightCount != 0u) {
        std::array<float, 4> blendWeights{0.0f, 0.0f, 0.0f, 0.0f};
        std::array<UINT, 4> blendIndices{0u, 1u, 2u, 3u};
        const auto* blendSource = srcBase[srcLayout.blendWeightStream] +
                                  sourceOffset(srcLayout.blendWeightStream, i) +
                                  srcLayout.blendWeightOffset;
        if (!decodeProcessDeclVector(blendSource, srcLayout.blendWeightType,
                                     srcLayout.blendWeightBytes, blendWeights)) {
          hr = D3DERR_INVALIDCALL;
          break;
        }
        if (fixedIndexedVertexBlend) {
          const auto* indicesSource = srcBase[srcLayout.blendIndicesStream] +
                                      sourceOffset(srcLayout.blendIndicesStream, i) +
                                      srcLayout.blendIndicesOffset;
          if (srcLayout.blendIndicesType == D3DDECLTYPE_UBYTE4) {
            uint8_t indices[4]{};
            std::memcpy(indices, indicesSource, sizeof(indices));
            for (UINT c = 0; c < 4u; ++c) {
              blendIndices[c] = indices[c];
            }
          } else if (srcLayout.blendIndicesType == D3DDECLTYPE_D3DCOLOR) {
            float color[4]{};
            DWORD packed = 0;
            std::memcpy(&packed, indicesSource, sizeof(packed));
            unpackD3DColor(packed, color);
            for (UINT c = 0; c < 4u; ++c) {
              blendIndices[c] =
                  static_cast<UINT>(std::lround(std::clamp(color[c], 0.0f, 1.0f) * 255.0f));
            }
          } else {
            hr = D3DERR_INVALIDCALL;
            break;
          }
        }
        float worldPosition[4]{};
        float explicitWeightSum = 0.0f;
        for (UINT weightIndex = 0; weightIndex < fixedBlendWeightCount; ++weightIndex) {
          const float weight = blendWeights[weightIndex];
          explicitWeightSum += weight;
          float transformed[4]{};
          transformPoint(
              position,
              transformOrIdentity(context.state, D3DTS_WORLDMATRIX(blendIndices[weightIndex])),
              transformed);
          for (UINT c = 0; c < 4; ++c) {
            worldPosition[c] += transformed[c] * weight;
          }
        }
        const float implicitWeight = 1.0f - explicitWeightSum;
        float transformed[4]{};
        transformPoint(position,
                       transformOrIdentity(context.state,
                                           D3DTS_WORLDMATRIX(blendIndices[fixedBlendWeightCount])),
                       transformed);
        for (UINT c = 0; c < 4; ++c) {
          worldPosition[c] += transformed[c] * implicitWeight;
        }
        fixedPosition[0] = worldPosition[0];
        fixedPosition[1] = worldPosition[1];
        fixedPosition[2] = worldPosition[2];
        transformPoint(worldPosition, viewProjection, clip);
      } else {
        float worldPosition[4]{};
        transformPoint(position, worldMatrix, worldPosition);
        fixedPosition[0] = worldPosition[0];
        fixedPosition[1] = worldPosition[1];
        fixedPosition[2] = worldPosition[2];
        transformPoint(position, wvp, clip);
      }
    }
    const float invW = clip[3] != 0.0f ? 1.0f / clip[3] : 1.0f;
    const float ndcX = clip[0] * invW;
    const float ndcY = clip[1] * invW;
    const float ndcZ = clip[2] * invW;
    float viewportZ = vp.minZ + ndcZ * zScale;
    if (renderStateValue(D3DRS_CLIPPING) == 0u) {
      const float minDepth = std::min(vp.minZ, vp.maxZ);
      const float maxDepth = std::max(vp.minZ, vp.maxZ);
      viewportZ = std::clamp(viewportZ, minDepth, maxDepth);
    }
    float out[4] = {
        ndcX * scaleX + offsetX,
        -ndcY * scaleY + offsetY,
        viewportZ,
        invW,
    };
    std::memcpy(dstVertex + dstLayout.positionOffset, out, sizeof(out));
    if (dstLayout.psize && (programmable || srcLayout.psize)) {
      std::memcpy(dstVertex + dstLayout.psizeOffset, &psizeOut, sizeof(psizeOut));
    }
    ProcessFixedFunctionLightingColors lightingColors{};
    bool lightingColorsReady = false;
    auto fixedFunctionLightingColors = [&]() -> const ProcessFixedFunctionLightingColors& {
      if (!lightingColorsReady) {
        float normal[3]{0.0f, 0.0f, 0.0f};
        if (srcLayout.normal) {
          std::array<float, 4> normalIn{};
          const auto* normalSource = srcBase[srcLayout.normalStream] +
                                     sourceOffset(srcLayout.normalStream, i) +
                                     srcLayout.normalOffset;
          if (!decodeProcessDeclVector(normalSource, srcLayout.normalType, srcLayout.normalBytes,
                                       normalIn)) {
            lightingColors = {};
            lightingColorsReady = true;
            return lightingColors;
          }
          normal[0] = normalIn[0] * worldMatrix.m[0] + normalIn[1] * worldMatrix.m[4] +
                      normalIn[2] * worldMatrix.m[8];
          normal[1] = normalIn[0] * worldMatrix.m[1] + normalIn[1] * worldMatrix.m[5] +
                      normalIn[2] * worldMatrix.m[9];
          normal[2] = normalIn[0] * worldMatrix.m[2] + normalIn[1] * worldMatrix.m[6] +
                      normalIn[2] * worldMatrix.m[10];
        }
        D9CMaterial material = context.state.materialShadow();
        auto readMaterialColor = [&](DWORD source, D9CColorRGBA& target) {
          if (!processColorVertex || source == D3DMCS_MATERIAL) {
            return true;
          }
          UINT stream = 0;
          UINT offset = 0;
          UINT colorType = D3DDECLTYPE_D3DCOLOR;
          UINT colorBytes = 4u;
          if (source == D3DMCS_COLOR1 && srcLayout.diffuse) {
            stream = srcLayout.diffuseStream;
            offset = srcLayout.diffuseOffset;
            colorType = srcLayout.diffuseType;
            colorBytes = srcLayout.diffuseBytes;
          } else if (source == D3DMCS_COLOR2 && srcLayout.specular) {
            stream = srcLayout.specularStream;
            offset = srcLayout.specularOffset;
            colorType = srcLayout.specularType;
            colorBytes = srcLayout.specularBytes;
          } else {
            // Missing vertex color attribute falls back to D3DMCS_MATERIAL
            // (`target` already holds the material component).
            return true;
          }
          const auto* colorSource = srcBase[stream] + sourceOffset(stream, i) + offset;
          if (colorType == D3DDECLTYPE_D3DCOLOR) {
            DWORD color = 0;
            std::memcpy(&color, colorSource, sizeof(color));
            target = d3dColorToRgba(color);
          } else {
            std::array<float, 4> decoded{};
            if (!decodeProcessDeclVector(colorSource, colorType, colorBytes, decoded)) return false;
            target = D9CColorRGBA{decoded[0], decoded[1], decoded[2], decoded[3]};
          }
          return true;
        };
        if (!readMaterialColor(renderStateValue(D3DRS_DIFFUSEMATERIALSOURCE), material.diffuse) ||
            !readMaterialColor(renderStateValue(D3DRS_AMBIENTMATERIALSOURCE), material.ambient) ||
            !readMaterialColor(renderStateValue(D3DRS_EMISSIVEMATERIALSOURCE), material.emissive) ||
            (processSpecularLighting &&
             !readMaterialColor(renderStateValue(D3DRS_SPECULARMATERIALSOURCE),
                                material.specular))) {
          lightingColors = {};
          lightingColorsReady = true;
          return lightingColors;
        }
        lightingColors = processFixedFunctionLightingColors(
            fixedPosition, normal, viewMatrix, material, processAmbient,
            context.state.lightShadow(), context.state.lightEnableShadow(), processSpecularLighting,
            processNormalizeNormals, processLocalViewer);
        lightingColorsReady = true;
      }
      return lightingColors;
    };
    if (dstLayout.diffuse) {
      if (programmable) {
        const DWORD color = packD3DColor(diffuseOut);
        std::memcpy(dstVertex + dstLayout.diffuseOffset, &color, sizeof(color));
      } else if (processLighting) {
        const DWORD color = fixedFunctionLightingColors().diffuse;
        std::memcpy(dstVertex + dstLayout.diffuseOffset, &color, sizeof(color));
      } else if (!srcLayout.diffuse) {
        constexpr DWORD kDefaultDiffuse = 0xffffffffu;
        std::memcpy(dstVertex + dstLayout.diffuseOffset, &kDefaultDiffuse, sizeof(kDefaultDiffuse));
      } else {
        const auto* diffuseSource = srcBase[srcLayout.diffuseStream] +
                                    sourceOffset(srcLayout.diffuseStream, i) +
                                    srcLayout.diffuseOffset;
        if (srcLayout.diffuseType == D3DDECLTYPE_D3DCOLOR) {
          std::memcpy(dstVertex + dstLayout.diffuseOffset, diffuseSource, 4u);
        } else {
          std::array<float, 4> decoded{};
          if (!decodeProcessDeclVector(diffuseSource, srcLayout.diffuseType, srcLayout.diffuseBytes,
                                       decoded)) {
            hr = D3DERR_INVALIDCALL;
            break;
          }
          const DWORD color = packD3DColor(decoded.data());
          std::memcpy(dstVertex + dstLayout.diffuseOffset, &color, sizeof(color));
        }
      }
    }
    if (dstLayout.specular) {
      DWORD specularColor = 0u;
      if (programmable) {
        specularColor = packD3DColor(specularOut);
      } else if (processSpecularLighting) {
        specularColor = fixedFunctionLightingColors().specular;
      } else if (!srcLayout.specular) {
        specularColor = 0x00000000u;
      } else {
        const auto* specularSource = srcBase[srcLayout.specularStream] +
                                     sourceOffset(srcLayout.specularStream, i) +
                                     srcLayout.specularOffset;
        if (srcLayout.specularType == D3DDECLTYPE_D3DCOLOR) {
          std::memcpy(&specularColor, specularSource, 4u);
        } else {
          std::array<float, 4> decoded{};
          if (!decodeProcessDeclVector(specularSource, srcLayout.specularType,
                                       srcLayout.specularBytes, decoded)) {
            hr = D3DERR_INVALIDCALL;
            break;
          }
          specularColor = packD3DColor(decoded.data());
        }
      }
      if (!programmable && renderStateValue(D3DRS_FOGENABLE) != 0u) {
        const DWORD fogMode = renderStateValue(D3DRS_FOGVERTEXMODE);
        if (fogMode >= D3DFOG_EXP && fogMode <= D3DFOG_LINEAR) {
          const float fogPos[4] = {fixedPosition[0], fixedPosition[1], fixedPosition[2], 1.0f};
          float cameraPos[4]{};
          transformPoint(fogPos, viewMatrix, cameraPos);
          const bool rangeFog = renderStateValue(D3DRS_RANGEFOGENABLE) != 0u;
          const float fogDepth =
              rangeFog ? std::sqrt(cameraPos[0] * cameraPos[0] + cameraPos[1] * cameraPos[1] +
                                   cameraPos[2] * cameraPos[2])
                       : std::fabs(cameraPos[2]);
          const DWORD startBits = renderStateValue(D3DRS_FOGSTART);
          const DWORD endBits = renderStateValue(D3DRS_FOGEND);
          const DWORD densityBits = renderStateValue(D3DRS_FOGDENSITY);
          float fogStart = 0.0f;
          float fogEnd = 0.0f;
          float fogDensity = 0.0f;
          std::memcpy(&fogStart, &startBits, sizeof(fogStart));
          std::memcpy(&fogEnd, &endBits, sizeof(fogEnd));
          std::memcpy(&fogDensity, &densityBits, sizeof(fogDensity));
          float fogFactor = 1.0f;
          if (fogMode == D3DFOG_EXP) {
            fogFactor = std::exp(-fogDensity * fogDepth);
          } else if (fogMode == D3DFOG_EXP2) {
            const float d = fogDensity * fogDepth;
            fogFactor = std::exp(-(d * d));
          } else {
            fogFactor = (fogEnd == fogStart) ? (fogDepth < fogEnd ? 1.0f : 0.0f)
                                             : ((fogEnd - fogDepth) / (fogEnd - fogStart));
          }
          fogFactor = clamp01(fogFactor);
          specularColor = (specularColor & 0x00ffffffu) |
                          (static_cast<DWORD>(floatColorByte(fogFactor)) << 24u);
        }
      }
      std::memcpy(dstVertex + dstLayout.specularOffset, &specularColor, sizeof(specularColor));
    }
    for (UINT tex = 0; tex < dstLayout.texCount; ++tex) {
      if (dstLayout.texBytes[tex] == 0u) continue;
      if (programmable) {
        if (!encodeProcessDeclVector(texOut[tex], dstLayout.texType[tex],
                                     dstVertex + dstLayout.texOffset[tex])) {
          hr = D3DERR_INVALIDCALL;
          break;
        }
      } else if (srcLayout.texBytes[tex] != 0u) {
        const auto* texSource = srcBase[srcLayout.texStream[tex]] +
                                sourceOffset(srcLayout.texStream[tex], i) +
                                srcLayout.texOffset[tex];
        std::memcpy(dstVertex + dstLayout.texOffset[tex], texSource, dstLayout.texBytes[tex]);
      }
    }
  }
  if (FAILED(hr)) return hr;
  return D3D9PeWriteVertexBufferRange(dstBuffer, dstLockOffset, dstLockSize, dstStaging.data());
}

}  // namespace dxmt9::d3d9::pe::process_vertices
