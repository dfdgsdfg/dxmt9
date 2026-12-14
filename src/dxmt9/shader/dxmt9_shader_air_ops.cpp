#include "dxmt9_shader_air_internal.hpp"

#include "dxmt9_ffp_shaders.hpp"
#include "dxmt9_vs_const_banks.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace dxmt9::air::detail {

using ::dxmt9::d3d9bc::D3DShaderStage;
using ::dxmt9::util::Overloaded;

bool AirEmitState::isDepthSampler(const SamplerDecl& sd) const noexcept {
  return !isVs && sd.textureType == core::TextureType::TwoD && sd.index < 16u &&
         ((sampledDepthMask & (1u << sd.index)) != 0u);
}

bool AirEmitState::isShadowCompareSampler(const SamplerDecl& sd) const noexcept {
  return !isVs && sd.textureType == core::TextureType::TwoD && sd.index < 16u &&
         ((shadowCompareMask & (1u << sd.index)) != 0u);
}

bool AirEmitState::isHalfSampler(const SamplerDecl& sd) const noexcept {
  return !isVs && sd.index < 16u && !isDepthSampler(sd) &&
         ((fetch4UsedMask & (1u << sd.index)) == 0u) && ((halfSampleMask & (1u << sd.index)) != 0u);
}

const char* AirEmitState::airTexSuffix(core::TextureType tt, bool isDepth) const noexcept {
  if (isDepth) return "depth_2d";
  switch (tt) {
    case core::TextureType::Cube:
      return "texture_cube";
    case core::TextureType::Volume:
      return "texture_3d";
    case core::TextureType::TwoD:
    case core::TextureType::Array2D:
    default:
      return "texture_2d";
  }
}

u32 AirEmitState::llvmTypeForIr(ValueType t) {
  switch (t.scalar) {
    case ScalarType::Void:
      return b.voidTy;
    case ScalarType::Bool:
      return b.getVectorTy(b.i1Ty, t.lanes);
    case ScalarType::Int32:
    case ScalarType::UInt32:
      return b.getVectorTy(b.i32Ty, t.lanes);
    case ScalarType::Float16:
      return b.getVectorTy(b.f16Ty, t.lanes);
    case ScalarType::Float32:
      return b.getVectorTy(b.f32Ty, t.lanes);
  }
  return b.f32Ty;
}

std::optional<u8> AirEmitState::fusedTileSlotForSampler(u32 samplerStage) const noexcept {
  if (!isVs && mod.abiContract.has_value()) {
    const i32 idx = mod.abiContract->findFusedTileInputIndex(samplerStage);
    if (idx >= 0) {
      return mod.abiContract->fusedTileLogicalSlots[static_cast<size_t>(idx)];
    }
  }
  return std::nullopt;
}

std::optional<u8> AirEmitState::stageInD3dTypeForInput(const InputDecl& in) const noexcept {
  if (isVs && mod.abiContract && mod.abiContract->vertexFetchMode == VertexFetchMode::StageIn &&
      in.registerIndex < mod.abiContract->vertexInputs.size() &&
      mod.abiContract->vertexInputs[in.registerIndex].valid) {
    return mod.abiContract->vertexInputs[in.registerIndex].d3dType;
  }
  return std::nullopt;
}

std::string AirEmitState::floatSuffixForInst(u32 id) const {
  const auto& inst = mod.instructions[id];
  const char* sc = (inst.type.scalar == ScalarType::Float16) ? "f16" : "f32";
  return (inst.type.lanes > 1u) ? (".v" + std::to_string(inst.type.lanes) + sc)
                                : (std::string(".") + sc);
}

u32 AirEmitState::laneConstI32(u32 idx) {
  return b.getOrAddConstInt(b.i32Ty, static_cast<i64>(idx));
}

u32 AirEmitState::emitInstr(u32 bbIdx, u32 code, bool producesVal, std::vector<u64> rawOps,
                            std::vector<bool> relFlags) {
  LlvmInstrRecord rec;
  rec.code = code;
  rec.producesValue = producesVal;
  rec.rawOps = std::move(rawOps);
  rec.isRelValOp = std::move(relFlags);
  u32 valId = kInvalidId;
  if (producesVal) {
    valId = nextInstValId++;
    rec.resultValueId = valId;
  }
  fnBlocks[bbIdx].push_back(std::move(rec));
  return valId;
}

u32 AirEmitState::emitCall(u32 bbIdx, u32 fnIdx, bool producesVal,
                           std::initializer_list<u32> argAbsVals) {
  std::vector<u64> ops;
  std::vector<bool> rel;
  ops.push_back(0u);
  rel.push_back(false);
  ops.push_back(1u << 15);
  rel.push_back(false);
  ops.push_back(b.functions[fnIdx].fnTypeId);
  rel.push_back(false);
  ops.push_back(b.functionValueId(fnIdx));
  rel.push_back(true);
  for (u32 a : argAbsVals) {
    ops.push_back(a);
    rel.push_back(true);
  }
  return emitInstr(bbIdx, kFuncInstCall, producesVal, std::move(ops), std::move(rel));
}

u32 AirEmitState::emitBinop(u32 bbIdx, u32 binopCode, u32 lhsAbs, u32 rhsAbs, bool fpFastMath) {
  if (fpFastMath && opts.fastMath) {
    return emitInstr(bbIdx, kFuncInstBinop, true, {lhsAbs, rhsAbs, binopCode, 0x1fu},
                     {true, true, false, false});
  }
  return emitInstr(bbIdx, kFuncInstBinop, true, {lhsAbs, rhsAbs, binopCode}, {true, true, false});
}

u32 AirEmitState::emitFneg(u32 bbIdx, u32 srcAbs, u8 lanes) {
  const u32 zeroAbs = b.constValueId(lanes == 1u ? cNegZeroF32 : cNegZeroF32x4);
  return emitBinop(bbIdx, kBinopSub, zeroAbs, srcAbs, true);
}

u32 AirEmitState::emitSelect(u32 bbIdx, u32 condAbs, u32 trueAbs, u32 falseAbs) {
  return emitInstr(bbIdx, kFuncInstVSelect, true, {trueAbs, falseAbs, condAbs}, {true, true, true});
}

u32 AirEmitState::emitFcmp(u32 bbIdx, u32 pred, u32 lhsAbs, u32 rhsAbs) {
  return emitInstr(bbIdx, kFuncInstCmp2, true, {lhsAbs, rhsAbs, pred}, {true, true, false});
}

u32 AirEmitState::emitIcmp(u32 bbIdx, u32 pred, u32 lhsAbs, u32 rhsAbs) {
  return emitInstr(bbIdx, kFuncInstCmp2, true, {lhsAbs, rhsAbs, pred}, {true, true, false});
}

u32 AirEmitState::emitSplatFloat(u32 bbIdx, u32 scalarAbs, u8 lanes) {
  if (lanes == 1u) return scalarAbs;
  u32 vec = b.constValueId(cUndefF32x4);
  for (u8 c = 0; c < lanes; ++c) {
    vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                    {vec, scalarAbs, b.constValueId(laneConstI32(c))}, {true, true, true});
  }
  return vec;
}

u32 AirEmitState::getValAsF32(u32 bbIdx, u32 id) {
  const u32 v = irValToLlvmVal[id];
  if (mod.instructions[id].type.scalar != ScalarType::Float16) return v;
  const u32 dstTy = b.getVectorTy(b.f32Ty, mod.instructions[id].type.lanes);
  return emitInstr(bbIdx, kFuncInstCast, true, {v, dstTy, kCastFpExt}, {true, false, false});
}

u32 AirEmitState::getValAsF16(u32 bbIdx, u32 id) {
  const u32 v = irValToLlvmVal[id];
  if (!mod.instructions[id].type.isFloat() ||
      mod.instructions[id].type.scalar == ScalarType::Float16) {
    return v;
  }
  const u32 dstTy = b.getVectorTy(b.f16Ty, mod.instructions[id].type.lanes);
  return emitInstr(bbIdx, kFuncInstCast, true, {v, dstTy, kCastFpTrunc}, {true, false, false});
}

u32 AirEmitState::clampIntRange(u32 bbIdx, u32 valAbs, u32 minAbs, u32 maxAbs) {
  const u32 ltMin =
      emitInstr(bbIdx, kFuncInstCmp2, true, {valAbs, minAbs, kIcmpSlt}, {true, true, false});
  const u32 lowClamped = emitSelect(bbIdx, ltMin, minAbs, valAbs);
  const u32 gtMax =
      emitInstr(bbIdx, kFuncInstCmp2, true, {lowClamped, maxAbs, kIcmpSgt}, {true, true, false});
  return emitSelect(bbIdx, gtMax, maxAbs, lowClamped);
}

void AirEmitState::emitBody() {
  std::vector<u32> scratchAllocaVals(mod.scratches.size(), kInvalidId);
  if (!mod.scratches.empty()) {
    for (size_t s = 0; s < mod.scratches.size(); ++s) {
      const u32 allocaVal = emitInstr(0u, kFuncInstAlloca, true,
                                      {scratchArrayTys[s], b.i32Ty, b.constValueId(cOneI32), 69u},
                                      {false, false, false, false});
      scratchAllocaVals[s] = allocaVal;
      for (u32 j = 0; j < mod.scratches[s].count; ++j) {
        const u32 gep = emitInstr(0u, kFuncInstGep, true,
                                  {1u, scratchArrayTys[s], allocaVal, b.constValueId(cZeroI32),
                                   b.constValueId(laneConstI32(j))},
                                  {false, false, true, true, true});
        (void)emitInstr(0u, kFuncInstStore, false, {gep, b.constValueId(cZeroF32x4), 5u, 0u},
                        {true, true, false, false});
      }
    }
  }

  std::array<u32, 16> rawStreamBaseVals{};
  rawStreamBaseVals.fill(kInvalidId);
  if (isRawBufferPull && !fnBlocks.empty()) {
    const auto& abi = *mod.abiContract;
    const u32 dvPtr = paramBaseValId + drawVolatilePtrParamIndex;
    const u32 dv0Gep =
        emitInstr(0u, kFuncInstGep, true, {1u, f32x4Ty, dvPtr, b.constValueId(cZeroI32)},
                  {false, false, true, true});
    const u32 dv0 =
        emitInstr(0u, kFuncInstLoad, true, {dv0Gep, f32x4Ty, 5u, 0u}, {true, false, false, false});
    auto extractDvI32 = [&](u32 vec, u32 lane) -> u32 {
      const u32 f = emitInstr(0u, kFuncInstExtractElt, true,
                              {vec, b.constValueId(laneConstI32(lane))}, {true, true});
      return emitInstr(0u, kFuncInstCast, true, {f, b.i32Ty, kCastBitcast}, {true, false, false});
    };
    const u32 vBaseIdx = extractDvI32(dv0, 0u);
    const u32 vStreamOff = extractDvI32(dv0, 1u);
    const u32 vStreamStride = extractDvI32(dv0, 2u);
    const u32 hasDynStride = emitIcmp(0u, kIcmpNe, vStreamStride, b.constValueId(cZeroI32));
    const u32 stride0 =
        emitSelect(0u, hasDynStride, vStreamStride, b.constValueId(cDefaultStrideI32));
    const u32 vidVal = paramBaseValId + vertexIdParamIndex;
    const u32 vIdxSum = emitBinop(0u, kBinopAdd, vidVal, vBaseIdx);
    const u32 vIdxNeg = emitIcmp(0u, kIcmpSlt, vIdxSum, b.constValueId(cZeroI32));
    const u32 vertexIndex = emitSelect(0u, vIdxNeg, b.constValueId(cZeroI32), vIdxSum);
    const u32 vMulStride0 = emitBinop(0u, kBinopMul, vertexIndex, stride0);
    rawStreamBaseVals[0] = emitBinop(0u, kBinopAdd, vStreamOff, vMulStride0);

    std::array<u32, 4> divVecs{};
    divVecs.fill(kInvalidId);
    for (u32 s = 1u; s < 16u; ++s) {
      if ((abi.vertexStreamMask & (1u << s)) == 0u) continue;
      const u32 vecSlot = s >> 2u;
      if (divVecs[vecSlot] == kInvalidId) {
        const u32 gep = emitInstr(0u, kFuncInstGep, true,
                                  {1u, f32x4Ty, dvPtr, b.constValueId(laneConstI32(1u + vecSlot))},
                                  {false, false, true, true});
        divVecs[vecSlot] =
            emitInstr(0u, kFuncInstLoad, true, {gep, f32x4Ty, 5u, 0u}, {true, false, false, false});
      }
      const u32 divS = extractDvI32(divVecs[vecSlot], s & 3u);
      const u32 hasDiv = emitIcmp(0u, kIcmpNe, divS, b.constValueId(cZeroI32));
      const u32 safeDiv = emitSelect(0u, hasDiv, divS, b.constValueId(cOneI32));
      const u32 iidVal = paramBaseValId + instanceIdParamIndex;
      const u32 instElem = emitBinop(0u, kBinopUDiv, iidVal, safeDiv);
      const u32 elemS = emitSelect(0u, hasDiv, instElem, vertexIndex);
      rawStreamBaseVals[s] = emitBinop(0u, kBinopMul, elemS, b.constValueId(cStreamStrideI32[s]));
    }
  }

  std::vector<u32> fetch4OfsVal(mod.samplers.size(), kInvalidId);
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* st = std::get_if<SampleTex>(&inst.payload)) {
      if (st->kind == SampleKind::Fetch4 && st->sampler.id < mod.samplers.size() &&
          texParamIndices[st->sampler.id] != kInvalidId &&
          fetch4OfsVal[st->sampler.id] == kInvalidId) {
        const auto& sd = mod.samplers[st->sampler.id];
        if (sd.textureType == core::TextureType::TwoD) {
          const bool isDepth = isDepthSampler(sd);
          const u32 texArg = paramBaseValId + texParamIndices[st->sampler.id];
          const std::string suffix = isDepth ? "depth_2d" : "texture_2d";
          const u32 wInt = emitCall(0u, intrinsicFnIndices["air.get_width_" + suffix], true,
                                    {texArg, b.constValueId(cZeroI32)});
          const u32 hInt = emitCall(0u, intrinsicFnIndices["air.get_height_" + suffix], true,
                                    {texArg, b.constValueId(cZeroI32)});
          const u32 wFlt = emitInstr(0u, kFuncInstCast, true, {wInt, b.f32Ty, kCastUiToFp},
                                     {true, false, false});
          const u32 hFlt = emitInstr(0u, kFuncInstCast, true, {hInt, b.f32Ty, kCastUiToFp},
                                     {true, false, false});
          u32 szVec = b.constValueId(cUndefF32x2);
          szVec = emitInstr(0u, kFuncInstInsertElt, true, {szVec, wFlt, b.constValueId(cZeroI32)},
                            {true, true, true});
          szVec = emitInstr(0u, kFuncInstInsertElt, true, {szVec, hFlt, b.constValueId(cOneI32)},
                            {true, true, true});
          fetch4OfsVal[st->sampler.id] =
              emitBinop(0u, kBinopFDiv, b.constValueId(cFetch4OfsF32x2), szVec, true);
        }
      }
    }
  }

  for (u32 bbIdx = 0; bbIdx < static_cast<u32>(rpoOrder.size()); ++bbIdx) {
    const auto& bb = mod.blocks[rpoOrder[bbIdx]];
    u32 outAggVal = b.constValueId(cUndefOutStruct);

    for (u32 instIdx : bb.instIndices) {
      const auto& inst = mod.instructions[instIdx];
      if (inst.dead) continue;
      const u32 irTy = llvmTypeForIr(inst.type);
      const std::string suffix = floatSuffixForInst(instIdx);

      std::visit(
          Overloaded{
              [&](const ConstFloat&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstFloat4&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstInt&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstUInt&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const ConstBool&) {
                irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
              },
              [&](const LoadInput& x) {
                if (isRawBufferPull) {
                  if (mod.inputs[x.input.id].registerIndex == 0u &&
                      vertexIdParamIndex != kInvalidId) {
                    const u32 vidVal = paramBaseValId + vertexIdParamIndex;
                    const u32 q = emitBinop(bbIdx, kBinopUDiv, vidVal, b.constValueId(cThreeI32));
                    const u32 q3 = emitBinop(bbIdx, kBinopMul, q, b.constValueId(cThreeI32));
                    const u32 rem = emitBinop(bbIdx, kBinopSub, vidVal, q3);
                    const u32 is0 = emitIcmp(bbIdx, kIcmpEq, rem, b.constValueId(cZeroI32));
                    const u32 is1 = emitIcmp(bbIdx, kIcmpEq, rem, b.constValueId(cOneI32));
                    const u32 v12 = emitSelect(bbIdx, is1, b.constValueId(cFsTri1F32x4),
                                               b.constValueId(cFsTri2F32x4));
                    irValToLlvmVal[instIdx] =
                        emitSelect(bbIdx, is0, b.constValueId(cFsTri0F32x4), v12);
                  } else {
                    irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                  }
                  return;
                }
                if (!isVs) {
                  const auto& res = inputResolutions[x.input.id];
                  if (res.kind == PsInputBindingKind::ConstZero) {
                    irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                    return;
                  }
                  if (res.kind == PsInputBindingKind::ConstOne) {
                    irValToLlvmVal[instIdx] = b.constValueId(cOneF32x4);
                    return;
                  }
                  if (res.kind == PsInputBindingKind::ConstTexDefault) {
                    irValToLlvmVal[instIdx] = b.constValueId(cPosInitF32x4);
                    return;
                  }
                  if (inputParamIndices[x.input.id] == kInvalidId) {
                    irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                    return;
                  }
                  const u32 pVal = paramBaseValId + inputParamIndices[x.input.id];
                  if (res.kind == PsInputBindingKind::VPos) {
                    // VPos in D3D9 is integer center: float4(pos.xy - 0.5, pos.zw).
                    const u32 halfC = b.constValueId(cVPosOffsetF32x4);
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopSub, pVal, halfC);
                  } else if (res.kind == PsInputBindingKind::VFace) {
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, pVal, b.constValueId(cOneF32x4),
                                                         b.constValueId(cNegOneF32x4));
                  } else if (res.kind == PsInputBindingKind::LocnScalarF32 &&
                             mod.inputs[x.input.id].type.lanes == 4u) {
                    irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, pVal, 4u);
                  } else {
                    irValToLlvmVal[instIdx] = pVal;
                  }
                  return;
                }
                if (inputParamIndices[x.input.id] == kInvalidId) {
                  irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                  return;
                }
                const u32 pVal = paramBaseValId + inputParamIndices[x.input.id];
                const auto d3dType = stageInD3dTypeForInput(mod.inputs[x.input.id]);
                if (d3dType && *d3dType == 5u) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x4Ty, kCastUiToFp},
                                {true, false, false});
                } else if (d3dType && *d3dType == 7u) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x4Ty, kCastSiToFp},
                                {true, false, false});
                } else if (d3dType && *d3dType == 13u) {
                  // UDEC3: unpack 10/10/10 unsigned integer components with w = 1.0.
                  const u32 xInt = emitBinop(bbIdx, kBinopAnd, pVal, b.constValueId(cMask10I32));
                  const u32 ySh = emitBinop(bbIdx, kBinopLshr, pVal, b.constValueId(cTenI32));
                  const u32 yInt = emitBinop(bbIdx, kBinopAnd, ySh, b.constValueId(cMask10I32));
                  const u32 zSh = emitBinop(bbIdx, kBinopLshr, pVal, b.constValueId(cTwentyI32));
                  const u32 zInt = emitBinop(bbIdx, kBinopAnd, zSh, b.constValueId(cMask10I32));
                  const u32 xf = emitInstr(bbIdx, kFuncInstCast, true, {xInt, b.f32Ty, kCastUiToFp},
                                           {true, false, false});
                  const u32 yf = emitInstr(bbIdx, kFuncInstCast, true, {yInt, b.f32Ty, kCastUiToFp},
                                           {true, false, false});
                  const u32 zf = emitInstr(bbIdx, kFuncInstCast, true, {zInt, b.f32Ty, kCastUiToFp},
                                           {true, false, false});
                  u32 vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                      {b.constValueId(cPosInitF32x4), xf, b.constValueId(cZeroI32)},
                                      {true, true, true});
                  vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                  {vec, yf, b.constValueId(cOneI32)}, {true, true, true});
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstInsertElt, true, {vec, zf, b.constValueId(cTwoI32)},
                                {true, true, true});
                } else if (d3dType && *d3dType == 16u) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x4Ty, kCastFpExt},
                                {true, false, false});
                } else if (d3dType && (*d3dType == 6u || *d3dType == 15u)) {
                  const u32 castOp = (*d3dType == 6u) ? kCastSiToFp : kCastFpExt;
                  const u32 f2 = emitInstr(bbIdx, kFuncInstCast, true, {pVal, f32x2Ty, castOp},
                                           {true, false, false});
                  const u32 e0 = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                           {f2, b.constValueId(cZeroI32)}, {true, true});
                  const u32 e1 = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                           {f2, b.constValueId(cOneI32)}, {true, true});
                  u32 vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                      {b.constValueId(cPosInitF32x4), e0, b.constValueId(cZeroI32)},
                                      {true, true, true});
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstInsertElt, true, {vec, e1, b.constValueId(cOneI32)},
                                {true, true, true});
                } else if (d3dType && *d3dType == 14u) {
                  // DEC3N: override .w = 1.0f.
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstInsertElt, true,
                                {pVal, b.constValueId(cOneF32), b.constValueId(cThreeI32)},
                                {true, true, true});
                } else {
                  irValToLlvmVal[instIdx] = pVal;
                }
              },
              [&](const LoadVertexStream& lvs) {
                const u32 streamPtr = paramBaseValId + rawStreamParamIndices[lvs.stream];
                const u32 elemBase = emitBinop(bbIdx, kBinopAdd, rawStreamBaseVals[lvs.stream],
                                               b.constValueId(loadConstIdxConstIdx[instIdx]));
                auto loadTypedAt = [&](u32 byteDeltaConstIdx, u32 elemTy, u32 elemPtrTy) -> u32 {
                  const u32 off = (byteDeltaConstIdx == cZeroI32)
                                      ? elemBase
                                      : emitBinop(bbIdx, kBinopAdd, elemBase,
                                                  b.constValueId(byteDeltaConstIdx));
                  const u32 bytePtr =
                      emitInstr(bbIdx, kFuncInstGep, true, {1u, b.i8Ty, streamPtr, off},
                                {false, false, true, true});
                  const u32 typedPtr =
                      (elemPtrTy == i8DevPtrTy)
                          ? bytePtr
                          : emitInstr(bbIdx, kFuncInstCast, true,
                                      {bytePtr, elemPtrTy, kCastBitcast}, {true, false, false});
                  return emitInstr(bbIdx, kFuncInstLoad, true,
                                   {typedPtr, elemTy, 1u /* align 1 */, 0u},
                                   {true, false, false, false});
                };
                auto loadF32At = [&](u32 deltaConst) -> u32 {
                  return loadTypedAt(deltaConst, b.f32Ty, f32DevPtrTy);
                };
                auto loadU8FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.i8Ty, i8DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastUiToFp},
                                   {true, false, false});
                };
                auto loadI16FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.i16Ty, i16DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastSiToFp},
                                   {true, false, false});
                };
                auto loadU16FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.i16Ty, i16DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastUiToFp},
                                   {true, false, false});
                };
                auto loadF16FloatAt = [&](u32 deltaConst) -> u32 {
                  const u32 raw = loadTypedAt(deltaConst, b.f16Ty, f16DevPtrTy);
                  return emitInstr(bbIdx, kFuncInstCast, true, {raw, b.f32Ty, kCastFpExt},
                                   {true, false, false});
                };
                auto clampSnorm = [&](u32 val) -> u32 {
                  const u32 hi = emitCall(bbIdx, intrinsicFnIndices["air.fast_fmin.f32"], true,
                                          {val, b.constValueId(cOneF32)});
                  return emitCall(bbIdx, intrinsicFnIndices["air.fast_fmax.f32"], true,
                                  {hi, b.constValueId(cNegOneF32)});
                };
                auto pack4 = [&](u32 x, u32 y, u32 z, u32 w) -> u32 {
                  u32 v = b.constValueId(cUndefF32x4);
                  v = emitInstr(bbIdx, kFuncInstInsertElt, true, {v, x, b.constValueId(cZeroI32)},
                                {true, true, true});
                  v = emitInstr(bbIdx, kFuncInstInsertElt, true, {v, y, b.constValueId(cOneI32)},
                                {true, true, true});
                  v = emitInstr(bbIdx, kFuncInstInsertElt, true, {v, z, b.constValueId(cTwoI32)},
                                {true, true, true});
                  return emitInstr(bbIdx, kFuncInstInsertElt, true,
                                   {v, w, b.constValueId(cThreeI32)}, {true, true, true});
                };
                const u32 z0 = b.constValueId(cZeroF32);
                const u32 o1 = b.constValueId(cOneF32);
                switch (lvs.d3dType) {
                  case 0u:  // FLOAT1
                    irValToLlvmVal[instIdx] = pack4(loadF32At(cZeroI32), z0, z0, o1);
                    break;
                  case 1u:  // FLOAT2
                    irValToLlvmVal[instIdx] =
                        pack4(loadF32At(cZeroI32), loadF32At(cFourI32), z0, o1);
                    break;
                  case 2u:  // FLOAT3
                    irValToLlvmVal[instIdx] =
                        pack4(loadF32At(cZeroI32), loadF32At(cFourI32), loadF32At(cEightI32), o1);
                    break;
                  case 3u:  // FLOAT4
                    irValToLlvmVal[instIdx] = pack4(loadF32At(cZeroI32), loadF32At(cFourI32),
                                                    loadF32At(cEightI32), loadF32At(cTwelveI32));
                    break;
                  case 4u: {  // D3DCOLOR (BGRA unorm)
                    const u32 r = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cTwoI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 g = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cOneI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 bl = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cZeroI32),
                                             b.constValueId(cInv255F32), true);
                    const u32 a = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cThreeI32),
                                            b.constValueId(cInv255F32), true);
                    irValToLlvmVal[instIdx] = pack4(r, g, bl, a);
                    break;
                  }
                  case 5u:  // UBYTE4
                    irValToLlvmVal[instIdx] =
                        pack4(loadU8FloatAt(cZeroI32), loadU8FloatAt(cOneI32),
                              loadU8FloatAt(cTwoI32), loadU8FloatAt(cThreeI32));
                    break;
                  case 6u:  // SHORT2
                    irValToLlvmVal[instIdx] =
                        pack4(loadI16FloatAt(cZeroI32), loadI16FloatAt(cTwoI32), z0, o1);
                    break;
                  case 7u:  // SHORT4
                    irValToLlvmVal[instIdx] =
                        pack4(loadI16FloatAt(cZeroI32), loadI16FloatAt(cTwoI32),
                              loadI16FloatAt(cFourI32), loadI16FloatAt(cSixI32));
                    break;
                  case 8u: {  // UBYTE4N
                    const u32 x = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cZeroI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 y = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cOneI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 z = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cTwoI32),
                                            b.constValueId(cInv255F32), true);
                    const u32 w = emitBinop(bbIdx, kBinopMul, loadU8FloatAt(cThreeI32),
                                            b.constValueId(cInv255F32), true);
                    irValToLlvmVal[instIdx] = pack4(x, y, z, w);
                    break;
                  }
                  case 9u: {  // SHORT2N
                    const u32 x = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cZeroI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 y = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cTwoI32),
                                                       b.constValueId(cInv32767F32), true));
                    irValToLlvmVal[instIdx] = pack4(x, y, z0, o1);
                    break;
                  }
                  case 10u: {  // SHORT4N
                    const u32 x = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cZeroI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 y = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cTwoI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 z = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cFourI32),
                                                       b.constValueId(cInv32767F32), true));
                    const u32 w = clampSnorm(emitBinop(bbIdx, kBinopMul, loadI16FloatAt(cSixI32),
                                                       b.constValueId(cInv32767F32), true));
                    irValToLlvmVal[instIdx] = pack4(x, y, z, w);
                    break;
                  }
                  case 11u: {  // USHORT2N
                    const u32 x = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cZeroI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 y = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cTwoI32),
                                            b.constValueId(cInv65535F32), true);
                    irValToLlvmVal[instIdx] = pack4(x, y, z0, o1);
                    break;
                  }
                  case 12u: {  // USHORT4N
                    const u32 x = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cZeroI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 y = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cTwoI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 z = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cFourI32),
                                            b.constValueId(cInv65535F32), true);
                    const u32 w = emitBinop(bbIdx, kBinopMul, loadU16FloatAt(cSixI32),
                                            b.constValueId(cInv65535F32), true);
                    irValToLlvmVal[instIdx] = pack4(x, y, z, w);
                    break;
                  }
                  case 13u: {  // UDEC3
                    const u32 raw = loadTypedAt(cZeroI32, b.i32Ty, i32DevPtrTy);
                    const u32 xi = emitBinop(bbIdx, kBinopAnd, raw, b.constValueId(cMask10I32));
                    const u32 ySh = emitBinop(bbIdx, kBinopLshr, raw, b.constValueId(cTenI32));
                    const u32 yi = emitBinop(bbIdx, kBinopAnd, ySh, b.constValueId(cMask10I32));
                    const u32 zSh = emitBinop(bbIdx, kBinopLshr, raw, b.constValueId(cTwentyI32));
                    const u32 zi = emitBinop(bbIdx, kBinopAnd, zSh, b.constValueId(cMask10I32));
                    const u32 x = emitInstr(bbIdx, kFuncInstCast, true, {xi, b.f32Ty, kCastUiToFp},
                                            {true, false, false});
                    const u32 y = emitInstr(bbIdx, kFuncInstCast, true, {yi, b.f32Ty, kCastUiToFp},
                                            {true, false, false});
                    const u32 z = emitInstr(bbIdx, kFuncInstCast, true, {zi, b.f32Ty, kCastUiToFp},
                                            {true, false, false});
                    irValToLlvmVal[instIdx] = pack4(x, y, z, o1);
                    break;
                  }
                  case 14u: {  // DEC3N (signed 10/10/10 normalized)
                    const u32 raw = loadTypedAt(cZeroI32, b.i32Ty, i32DevPtrTy);
                    auto decodeSnorm10 = [&](u32 shlConst) -> u32 {
                      const u32 shifted =
                          emitBinop(bbIdx, kBinopShl, raw, b.constValueId(shlConst));
                      const u32 sext =
                          emitBinop(bbIdx, kBinopAshr, shifted, b.constValueId(cTwentyTwoI32));
                      const u32 flt = emitInstr(bbIdx, kFuncInstCast, true,
                                                {sext, b.f32Ty, kCastSiToFp}, {true, false, false});
                      return clampSnorm(
                          emitBinop(bbIdx, kBinopMul, flt, b.constValueId(cInv511F32), true));
                    };
                    irValToLlvmVal[instIdx] =
                        pack4(decodeSnorm10(cTwentyTwoI32), decodeSnorm10(cTwelveI32),
                              decodeSnorm10(cTwoI32), o1);
                    break;
                  }
                  case 15u:  // FLOAT16_2
                    irValToLlvmVal[instIdx] =
                        pack4(loadF16FloatAt(cZeroI32), loadF16FloatAt(cTwoI32), z0, o1);
                    break;
                  case 16u:  // FLOAT16_4
                    irValToLlvmVal[instIdx] =
                        pack4(loadF16FloatAt(cZeroI32), loadF16FloatAt(cTwoI32),
                              loadF16FloatAt(cFourI32), loadF16FloatAt(cSixI32));
                    break;
                  default:
                    irValToLlvmVal[instIdx] = b.constValueId(cZeroF32x4);
                    break;
                }
              },
              [&](const LoadConstFloat& x) {
                if (!x.relAddr.has_value() && !mod.hasRuntimeConstWrites &&
                    irConstToConstIdx[instIdx] != kInvalidId) {
                  irValToLlvmVal[instIdx] = b.constValueId(irConstToConstIdx[instIdx]);
                  return;
                }
                if (useDirectBanks) {
                  if (!x.relAddr.has_value()) {
                    const u32 c = std::min(x.index, maxConstIdx);
                    const u32 bi = isVs ? uniform::vsDirectBankForReg(c) : (c >> 5u);
                    const u32 ptrParam = paramBaseValId + bankParamIndices[bi];
                    const u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                    const u32 gepVal =
                        emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                                  {false, false, true, true});
                    irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstLoad, true,
                                                        {gepVal, f32x4Ty, 5u /* align 16 */, 0u},
                                                        {true, false, false, false});
                  } else {
                    u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                    idxAbs = emitBinop(bbIdx, kBinopAdd, idxAbs, irValToLlvmVal[x.relAddr->id]);
                    idxAbs = clampIntRange(bbIdx, idxAbs, b.constValueId(cZeroI32),
                                           b.constValueId(cMaxConstIdxI32));
                    const u32 coarseBank =
                        emitBinop(bbIdx, kBinopLshr, idxAbs, b.constValueId(cFiveI32));
                    const u32 coarseLocal =
                        emitBinop(bbIdx, kBinopAnd, idxAbs, b.constValueId(cThirtyOneI32));
                    u32 bankIdx = coarseBank;
                    u32 useLocal = coarseLocal;
                    if (isVs) {
                      const u32 isSub =
                          emitIcmp(bbIdx, kIcmpUlt, idxAbs, b.constValueId(cThirtyTwoI32));
                      const u32 subBank =
                          emitBinop(bbIdx, kBinopLshr, idxAbs, b.constValueId(cThreeI32));
                      const u32 highBank =
                          emitBinop(bbIdx, kBinopAdd, coarseBank, b.constValueId(cThreeI32));
                      bankIdx = emitSelect(bbIdx, isSub, subBank, highBank);
                      const u32 subLocal =
                          emitBinop(bbIdx, kBinopAnd, idxAbs, b.constValueId(cSevenI32));
                      useLocal = emitSelect(bbIdx, isSub, subLocal, coarseLocal);
                    }
                    u32 selectedPtr = paramBaseValId + bankParamIndices[0];
                    for (u32 bi = 1u; bi < bankCount; ++bi) {
                      const u32 eq =
                          emitIcmp(bbIdx, kIcmpEq, bankIdx, b.constValueId(cBankIdxI32[bi]));
                      selectedPtr =
                          emitSelect(bbIdx, eq, paramBaseValId + bankParamIndices[bi], selectedPtr);
                    }
                    const u32 gepVal =
                        emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, selectedPtr, useLocal},
                                  {false, false, true, true});
                    u32 acc = emitInstr(bbIdx, kFuncInstLoad, true,
                                        {gepVal, f32x4Ty, 5u /* align 16 */, 0u},
                                        {true, false, false, false});
                    for (const auto& [kConst, vConst] : defFloatDynConsts) {
                      const u32 eq = emitIcmp(bbIdx, kIcmpEq, idxAbs, b.constValueId(kConst));
                      acc = emitSelect(bbIdx, eq, b.constValueId(vConst), acc);
                    }
                    irValToLlvmVal[instIdx] = acc;
                  }
                  return;
                }
                const u32 ptrParam = paramBaseValId + constPtrParamIndex;
                u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                if (x.relAddr.has_value()) {
                  idxAbs = emitBinop(bbIdx, kBinopAdd, idxAbs, irValToLlvmVal[x.relAddr->id]);
                  idxAbs = clampIntRange(bbIdx, idxAbs, b.constValueId(cZeroI32),
                                         b.constValueId(cMaxConstIdxI32));
                }
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                              {false, false, true, true});
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u /* align 16 */, 0u},
                              {true, false, false, false});
              },
              [&](const LoadFunctionConstant& lfc) {
                const u32 gvIdx =
                    (lfc.id == FunctionConstantId::AlphaTestEnable) ? fcAlphaTestGvIdx : fcFogGvIdx;
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstLoad, true,
                              {b.globalValueId(gvIdx), b.i32Ty, 3u /* align 4 */, 0u},
                              {true, false, false, false});
              },
              [&](const LoadRuntimeUniform& lru) {
                u32 ptrParamIdx = ffpPsPtrParamIndex;
                switch (lru.source) {
                  case RuntimeUniformSource::ProgVsFixupConsts:
                    ptrParamIdx = progVsFixupPtrParamIndex;
                    break;
                  case RuntimeUniformSource::FfpVsConsts:
                    ptrParamIdx = ffpVsPtrParamIndex;
                    break;
                  case RuntimeUniformSource::FfpPsConsts:
                    ptrParamIdx = ffpPsPtrParamIndex;
                    break;
                  case RuntimeUniformSource::SamplerLodBias:
                    ptrParamIdx = lodBiasPtrParamIndex;
                    break;
                  case RuntimeUniformSource::DrawVolatile:
                    ptrParamIdx = drawVolatilePtrParamIndex;
                    break;
                  case RuntimeUniformSource::FsVolatile:
                    ptrParamIdx = fsVolatilePtrParamIndex;
                    break;
                  default:
                    break;
                }
                const u32 ptrParam = paramBaseValId + ptrParamIdx;
                const u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                              {false, false, true, true});
                const u32 loaded = emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                                             {true, false, false, false});
                auto extractF32 = [&](u32 lane) -> u32 {
                  return emitInstr(bbIdx, kFuncInstExtractElt, true,
                                   {loaded, b.constValueId(laneConstI32(lane))}, {true, true});
                };
                auto extractU32 = [&](u32 lane) -> u32 {
                  const u32 f = extractF32(lane);
                  return emitInstr(bbIdx, kFuncInstCast, true, {f, b.i32Ty, kCastBitcast},
                                   {true, false, false});
                };
                switch (lru.field) {
                  case RuntimeUniformField::RawFloat4:
                  case RuntimeUniformField::FfpPsTextureFactor:
                  case RuntimeUniformField::FfpPsStageConstant:
                  case RuntimeUniformField::FfpPsBumpEnvMat:
                  case RuntimeUniformField::ProgVsClipPlanes:
                  case RuntimeUniformField::FfpPsFogColor:
                    irValToLlvmVal[instIdx] = loaded;
                    break;
                  case RuntimeUniformField::FfpVsScalarU32:
                    irValToLlvmVal[instIdx] = extractU32(lru.index & 3u);
                    break;
                  case RuntimeUniformField::FfpPsBumpEnvLum: {
                    const u32 baseLane = (lru.index & 1u) * 2u;
                    const u32 e0 = extractF32(baseLane);
                    const u32 e1 = extractF32(baseLane + 1u);
                    u32 vec = b.constValueId(cZeroF32x4);
                    vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                    {vec, e0, b.constValueId(cZeroI32)}, {true, true, true});
                    vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                    {vec, e1, b.constValueId(cOneI32)}, {true, true, true});
                    irValToLlvmVal[instIdx] = vec;
                    break;
                  }
                  case RuntimeUniformField::ProgVsHalfPixelFixup: {
                    u32 vec2 = b.constValueId(cUndefF32x2);
                    vec2 = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                     {vec2, extractF32(0u), b.constValueId(cZeroI32)},
                                     {true, true, true});
                    vec2 = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                     {vec2, extractF32(1u), b.constValueId(cOneI32)},
                                     {true, true, true});
                    irValToLlvmVal[instIdx] = vec2;
                    break;
                  }
                  case RuntimeUniformField::ProgVsClipPlaneMask:
                  case RuntimeUniformField::FfpPsFogMode:
                    irValToLlvmVal[instIdx] = extractU32(2u);
                    break;
                  case RuntimeUniformField::ProgVsPointSize:
                  case RuntimeUniformField::FfpPsFogDensity:
                  case RuntimeUniformField::FfpPsFogEnd:
                    irValToLlvmVal[instIdx] =
                        extractF32(lru.field == RuntimeUniformField::FfpPsFogEnd ? 2u : 3u);
                    break;
                  case RuntimeUniformField::ProgVsPointSizeMin:
                    irValToLlvmVal[instIdx] = extractF32(0u);
                    break;
                  case RuntimeUniformField::FfpPsFogStart:
                  case RuntimeUniformField::FsVolatileAlphaRef:
                    irValToLlvmVal[instIdx] = extractF32(1u);
                    break;
                  case RuntimeUniformField::ProgVsPointSizeMax:
                    irValToLlvmVal[instIdx] = extractF32(1u);
                    break;
                  case RuntimeUniformField::FfpPsFogSource:
                  case RuntimeUniformField::DrawVolatileVsBoolMask:
                  case RuntimeUniformField::FsVolatilePsBoolMask:
                    irValToLlvmVal[instIdx] = extractU32(3u);
                    break;
                  case RuntimeUniformField::DrawVolatileVertexBaseIndex:
                  case RuntimeUniformField::FsVolatileAlphaTest:
                    irValToLlvmVal[instIdx] = extractU32(0u);
                    break;
                  case RuntimeUniformField::DrawVolatileVertexStreamOffset:
                    irValToLlvmVal[instIdx] = extractU32(1u);
                    break;
                  case RuntimeUniformField::DrawVolatileVertexStreamStride:
                  case RuntimeUniformField::FsVolatileSampleMask:
                    irValToLlvmVal[instIdx] = extractU32(2u);
                    break;
                  case RuntimeUniformField::DrawVolatileStreamInstanceDivisor:
                  case RuntimeUniformField::SamplerLodBiasValue:
                    irValToLlvmVal[instIdx] =
                        (lru.field == RuntimeUniformField::SamplerLodBiasValue)
                            ? extractF32(lru.index & 3u)
                            : extractU32(lru.index & 3u);
                    break;
                }
              },
              [&](const LoadConstInt&) {
                const u32 ptrParam = paramBaseValId + constPtrParamIndex;
                const u32 idxAbs = b.constValueId(loadConstIdxConstIdx[instIdx]);
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true, {1u, f32x4Ty, ptrParam, idxAbs},
                              {false, false, true, true});
                const u32 loaded = emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                                             {true, false, false, false});
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstCast, true, {loaded, i32x4Ty, kCastBitcast},
                              {true, false, false});
              },
              [&](const LoadConstBool&) {
                const u32 ptrParam =
                    paramBaseValId + (isVs ? drawVolatilePtrParamIndex : fsVolatilePtrParamIndex);
                const u32 gepVal = emitInstr(bbIdx, kFuncInstGep, true,
                                             {1u, f32x4Ty, ptrParam, b.constValueId(cZeroI32)},
                                             {false, false, true, true});
                const u32 loaded = emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                                             {true, false, false, false});
                const u32 f = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                        {loaded, b.constValueId(cThreeI32)}, {true, true});
                const u32 maskU = emitInstr(bbIdx, kFuncInstCast, true, {f, b.i32Ty, kCastBitcast},
                                            {true, false, false});
                const u32 shifted = emitBinop(bbIdx, kBinopLshr, maskU,
                                              b.constValueId(loadConstIdxConstIdx[instIdx]));
                const u32 bit = emitBinop(bbIdx, kBinopAnd, shifted, b.constValueId(cOneI32));
                irValToLlvmVal[instIdx] = emitIcmp(bbIdx, kIcmpNe, bit, b.constValueId(cZeroI32));
              },
              [&](const LoadScratch& x) {
                const u32 clampedIdx =
                    clampIntRange(bbIdx, irValToLlvmVal[x.index.id], b.constValueId(cZeroI32),
                                  b.constValueId(scratchMaxIdxConstIdx[x.scratch.id]));
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true,
                              {1u, scratchArrayTys[x.scratch.id], scratchAllocaVals[x.scratch.id],
                               b.constValueId(cZeroI32), clampedIdx},
                              {false, false, true, true, true});
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                              {true, false, false, false});
              },
              [&](const StoreScratch& x) {
                if (x.writeMask == 0u) return;
                const u32 clampedIdx =
                    clampIntRange(bbIdx, irValToLlvmVal[x.index.id], b.constValueId(cZeroI32),
                                  b.constValueId(scratchMaxIdxConstIdx[x.scratch.id]));
                const u32 gepVal =
                    emitInstr(bbIdx, kFuncInstGep, true,
                              {1u, scratchArrayTys[x.scratch.id], scratchAllocaVals[x.scratch.id],
                               b.constValueId(cZeroI32), clampedIdx},
                              {false, false, true, true, true});
                u32 storeVal = getValAsF32(bbIdx, x.value.id);
                if (x.writeMask != 0xfu) {
                  const u32 cur = emitInstr(bbIdx, kFuncInstLoad, true, {gepVal, f32x4Ty, 5u, 0u},
                                            {true, false, false, false});
                  storeVal =
                      emitInstr(bbIdx, kFuncInstShuffleVec, true,
                                {cur, storeVal, b.constValueId(writeMaskShuffleConstIdx[instIdx])},
                                {true, true, true});
                }
                (void)emitInstr(bbIdx, kFuncInstStore, false, {gepVal, storeVal, 5u, 0u},
                                {true, true, false, false});
              },
              [&](const UnaryOp& u) {
                const u32 s =
                    (u.op == UnaryKind::CastF16ToF32)
                        ? getValAsF16(bbIdx, u.src.id)
                        : (mod.instructions[u.src.id].type.isFloat() ? getValAsF32(bbIdx, u.src.id)
                                                                     : irValToLlvmVal[u.src.id]);
                switch (u.op) {
                  case UnaryKind::Neg:
                    irValToLlvmVal[instIdx] = emitFneg(bbIdx, s, inst.type.lanes);
                    break;
                  case UnaryKind::Abs:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fabs" + suffix], true, {s});
                    break;
                  case UnaryKind::Rcp: {
                    // D3D9 SM2/3 RCP(±0.0) = +FLT_MAX and overflow clamps to ±FLT_MAX
                    // (strict IEEE fdiv without ninf/nnan) so downstream `frc(±inf) -> NaN`
                    // never breaks dynamic loop bounds (e.g. X-Ray accum_volumetric_sun sky).
                    const bool isScalar = inst.type.lanes == 1u;
                    const u32 one = b.constValueId(isScalar ? cOneF32 : cOneF32x4);
                    const u32 zero = b.constValueId(isScalar ? cZeroF32 : cZeroF32x4);
                    const u32 fltMax = b.constValueId(isScalar ? cFltMaxF32 : cFltMaxF32x4);
                    const u32 negFltMax =
                        b.constValueId(isScalar ? cNegFltMaxF32 : cNegFltMaxF32x4);
                    const u32 rawDiv = emitBinop(bbIdx, kBinopFDiv, one, s, /*fpFastMath=*/false);
                    const u32 tooHigh = emitFcmp(bbIdx, kFcmpOgt, rawDiv, fltMax);
                    const u32 clampedHi = emitSelect(bbIdx, tooHigh, fltMax, rawDiv);
                    const u32 tooLow = emitFcmp(bbIdx, kFcmpOlt, clampedHi, negFltMax);
                    const u32 clamped = emitSelect(bbIdx, tooLow, negFltMax, clampedHi);
                    const u32 isZero = emitFcmp(bbIdx, kFcmpOeq, s, zero);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, isZero, fltMax, clamped);
                    break;
                  }
                  case UnaryKind::Rsq:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_rsqrt" + suffix], true, {s});
                    break;
                  case UnaryKind::Sqrt:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_sqrt" + suffix], true, {s});
                    break;
                  case UnaryKind::Exp2:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_exp2" + suffix], true, {s});
                    break;
                  case UnaryKind::Exp: {
                    const u32 l2e = b.constValueId(inst.type.lanes == 1u ? cLog2EF32 : cLog2EF32x4);
                    const u32 scaled = emitBinop(bbIdx, kBinopMul, s, l2e, true);
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, intrinsicFnIndices["air.fast_exp2" + suffix], true, {scaled});
                    break;
                  }
                  case UnaryKind::Log2:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_log2" + suffix], true, {s});
                    break;
                  case UnaryKind::Frc:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_fract" + suffix], true, {s});
                    break;
                  case UnaryKind::Sin:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_sin" + suffix], true, {s});
                    break;
                  case UnaryKind::Cos:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_cos" + suffix], true, {s});
                    break;
                  case UnaryKind::Floor:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_floor" + suffix], true, {s});
                    break;
                  case UnaryKind::Round:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_rint" + suffix], true, {s});
                    break;
                  case UnaryKind::Saturate:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.saturate" + suffix], true, {s});
                    break;
                  case UnaryKind::Ddx:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.dfdx" + suffix], true, {s});
                    break;
                  case UnaryKind::Ddy:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.dfdy" + suffix], true, {s});
                    break;
                  case UnaryKind::Sgn: {
                    const u32 zero = b.constValueId(inst.type.lanes == 1u ? cZeroF32 : cZeroF32x4);
                    const u32 one = b.constValueId(inst.type.lanes == 1u ? cOneF32 : cOneF32x4);
                    const u32 negOne = emitFneg(bbIdx, one, inst.type.lanes);
                    const u32 gt0 = emitFcmp(bbIdx, kFcmpOgt, s, zero);
                    const u32 lt0 = emitFcmp(bbIdx, kFcmpOlt, s, zero);
                    const u32 negPart = emitSelect(bbIdx, lt0, negOne, zero);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, gt0, one, negPart);
                    break;
                  }
                  case UnaryKind::CastF32ToF16:
                    irValToLlvmVal[instIdx] = emitInstr(
                        bbIdx, kFuncInstCast, true, {s, irTy, kCastFpTrunc}, {true, false, false});
                    break;
                  case UnaryKind::CastF16ToF32:
                    irValToLlvmVal[instIdx] = emitInstr(
                        bbIdx, kFuncInstCast, true, {s, irTy, kCastFpExt}, {true, false, false});
                    break;
                  case UnaryKind::FloatToInt: {
                    const u32 srcLanes = mod.instructions[u.src.id].type.lanes;
                    const std::string srcSuffix = srcLanes == 1u ? ".f32" : ".v4f32";
                    const u32 rounded =
                        emitCall(bbIdx, intrinsicFnIndices["air.fast_rint" + srcSuffix], true, {s});
                    irValToLlvmVal[instIdx] =
                        emitInstr(bbIdx, kFuncInstCast, true, {rounded, irTy, kCastFpToSi},
                                  {true, false, false});
                    break;
                  }
                  case UnaryKind::IntToFloat: {
                    const u32 castOp =
                        (mod.instructions[u.src.id].type.scalar == ScalarType::UInt32)
                            ? kCastUiToFp
                            : kCastSiToFp;
                    irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstCast, true,
                                                        {s, irTy, castOp}, {true, false, false});
                    break;
                  }
                  case UnaryKind::Not: {
                    const u32 tr = b.constValueId(cTrueI1);
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopXor, s, tr);
                    break;
                  }
                }
              },
              [&](const BinaryOp& bin) {
                const u32 a = mod.instructions[bin.lhs.id].type.isFloat()
                                  ? getValAsF32(bbIdx, bin.lhs.id)
                                  : irValToLlvmVal[bin.lhs.id];
                const u32 rhs = mod.instructions[bin.rhs.id].type.isFloat()
                                    ? getValAsF32(bbIdx, bin.rhs.id)
                                    : irValToLlvmVal[bin.rhs.id];
                switch (bin.op) {
                  case BinaryKind::Add:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopAdd, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Sub:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopSub, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Mul:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopMul, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Div:
                    irValToLlvmVal[instIdx] =
                        emitBinop(bbIdx, kBinopFDiv, a, rhs, inst.type.isFloat());
                    break;
                  case BinaryKind::Min:
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, intrinsicFnIndices["air.fast_fmin" + suffix], true, {a, rhs});
                    break;
                  case BinaryKind::Max:
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, intrinsicFnIndices["air.fast_fmax" + suffix], true, {a, rhs});
                    break;
                  case BinaryKind::Pow: {
                    bool rhsIsHalf = false;
                    if (const auto* rhsInst = mod.getInst(bin.rhs)) {
                      if (const auto* cf = std::get_if<ConstFloat>(&rhsInst->payload)) {
                        rhsIsHalf = (cf->value == 0.5f);
                      } else if (const auto* cf4 = std::get_if<ConstFloat4>(&rhsInst->payload)) {
                        rhsIsHalf = (cf4->value[0] == 0.5f && cf4->value[1] == 0.5f &&
                                     cf4->value[2] == 0.5f && cf4->value[3] == 0.5f);
                      }
                    }
                    if (rhsIsHalf) {
                      const u32 absA =
                          emitCall(bbIdx, intrinsicFnIndices["air.fabs" + suffix], true, {a});
                      irValToLlvmVal[instIdx] = emitCall(
                          bbIdx, intrinsicFnIndices["air.fast_sqrt" + suffix], true, {absA});
                    } else {
                      const u32 lg =
                          emitCall(bbIdx, intrinsicFnIndices["air.fast_log2" + suffix], true, {a});
                      const u32 prod = emitBinop(bbIdx, kBinopMul, rhs, lg, true);
                      irValToLlvmVal[instIdx] = emitCall(
                          bbIdx, intrinsicFnIndices["air.fast_exp2" + suffix], true, {prod});
                    }
                    break;
                  }
                  case BinaryKind::Slt: {
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOlt, a, rhs);
                    const u32 one = b.constValueId(cOneF32x4);
                    const u32 zero = b.constValueId(cZeroF32x4);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, one, zero);
                    break;
                  }
                  case BinaryKind::Sge: {
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOge, a, rhs);
                    const u32 one = b.constValueId(cOneF32x4);
                    const u32 zero = b.constValueId(cZeroF32x4);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, one, zero);
                    break;
                  }
                  case BinaryKind::Eq:
                  case BinaryKind::Ne:
                  case BinaryKind::Gt:
                  case BinaryKind::Ge:
                  case BinaryKind::Lt:
                  case BinaryKind::Le: {
                    const bool isFloat = mod.instructions[bin.lhs.id].type.isFloat();
                    if (isFloat) {
                      u32 fp = kFcmpOeq;
                      switch (bin.op) {
                        case BinaryKind::Eq:
                          fp = kFcmpOeq;
                          break;
                        case BinaryKind::Ne:
                          fp = kFcmpOne;
                          break;
                        case BinaryKind::Gt:
                          fp = kFcmpOgt;
                          break;
                        case BinaryKind::Ge:
                          fp = kFcmpOge;
                          break;
                        case BinaryKind::Lt:
                          fp = kFcmpOlt;
                          break;
                        case BinaryKind::Le:
                          fp = kFcmpOle;
                          break;
                        default:
                          break;
                      }
                      irValToLlvmVal[instIdx] = emitFcmp(bbIdx, fp, a, rhs);
                    } else {
                      const bool isUnsigned =
                          (mod.instructions[bin.lhs.id].type.scalar == ScalarType::UInt32);
                      u32 ip = kIcmpEq;
                      switch (bin.op) {
                        case BinaryKind::Eq:
                          ip = kIcmpEq;
                          break;
                        case BinaryKind::Ne:
                          ip = kIcmpNe;
                          break;
                        case BinaryKind::Gt:
                          ip = isUnsigned ? kIcmpUgt : kIcmpSgt;
                          break;
                        case BinaryKind::Ge:
                          ip = isUnsigned ? kIcmpUge : kIcmpSge;
                          break;
                        case BinaryKind::Lt:
                          ip = isUnsigned ? kIcmpUlt : kIcmpSlt;
                          break;
                        case BinaryKind::Le:
                          ip = isUnsigned ? kIcmpUle : kIcmpSle;
                          break;
                        default:
                          break;
                      }
                      irValToLlvmVal[instIdx] = emitIcmp(bbIdx, ip, a, rhs);
                    }
                    break;
                  }
                  case BinaryKind::And:
                  case BinaryKind::BitAnd:
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopAnd, a, rhs);
                    break;
                  case BinaryKind::Or:
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopOr, a, rhs);
                    break;
                  case BinaryKind::Shr:
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopLshr, a, rhs);
                    break;
                  case BinaryKind::Dp2:
                  case BinaryKind::Dp3:
                  case BinaryKind::Dp4: {
                    const u32 wantLanes =
                        (bin.op == BinaryKind::Dp2) ? 2u : (bin.op == BinaryKind::Dp3 ? 3u : 4u);
                    const u32 argLanes = mod.instructions[bin.lhs.id].type.lanes;
                    u32 lhsVec = a;
                    u32 rhsVec = rhs;
                    if (argLanes != wantLanes && wantLanes < 4u) {
                      const u32 maskVal = b.constValueId(crsShuffleCache[wantLanes]);
                      lhsVec = emitInstr(bbIdx, kFuncInstShuffleVec, true, {a, a, maskVal},
                                         {true, true, true});
                      rhsVec = emitInstr(bbIdx, kFuncInstShuffleVec, true, {rhs, rhs, maskVal},
                                         {true, true, true});
                    }
                    const std::string dSuf = ".v" + std::to_string(wantLanes) + "f32";
                    irValToLlvmVal[instIdx] = emitCall(bbIdx, intrinsicFnIndices["air.dot" + dSuf],
                                                       true, {lhsVec, rhsVec});
                    break;
                  }
                  case BinaryKind::Crs: {
                    // cross(a.xyz, b.xyz) = a.yzx * b.zxy - a.zxy * b.yzx, padded with 0.0f.
                    const u32 mYzx = b.constValueId(crsShuffleCache[0]);
                    const u32 mZxy = b.constValueId(crsShuffleCache[1]);
                    const u32 aYzx = emitInstr(bbIdx, kFuncInstShuffleVec, true, {a, a, mYzx},
                                               {true, true, true});
                    const u32 aZxy = emitInstr(bbIdx, kFuncInstShuffleVec, true, {a, a, mZxy},
                                               {true, true, true});
                    const u32 bYzx = emitInstr(bbIdx, kFuncInstShuffleVec, true, {rhs, rhs, mYzx},
                                               {true, true, true});
                    const u32 bZxy = emitInstr(bbIdx, kFuncInstShuffleVec, true, {rhs, rhs, mZxy},
                                               {true, true, true});
                    const u32 p1 = emitBinop(bbIdx, kBinopMul, aYzx, bZxy, true);
                    const u32 p2 = emitBinop(bbIdx, kBinopMul, aZxy, bYzx, true);
                    const u32 sub3 = emitBinop(bbIdx, kBinopSub, p1, p2, true);
                    u32 res = b.constValueId(cUndefF32x4);
                    for (u32 c = 0; c < 3u; ++c) {
                      const u32 el =
                          emitInstr(bbIdx, kFuncInstExtractElt, true,
                                    {sub3, b.constValueId(laneConstI32(c))}, {true, true});
                      res =
                          emitInstr(bbIdx, kFuncInstInsertElt, true,
                                    {res, el, b.constValueId(laneConstI32(c))}, {true, true, true});
                    }
                    res =
                        emitInstr(bbIdx, kFuncInstInsertElt, true,
                                  {res, b.constValueId(cZeroF32), b.constValueId(laneConstI32(3u))},
                                  {true, true, true});
                    irValToLlvmVal[instIdx] = res;
                    break;
                  }
                }
              },
              [&](const TernaryOp& t) {
                auto fetchOp = [&](u32 id) -> u32 {
                  return mod.instructions[id].type.isFloat() ? getValAsF32(bbIdx, id)
                                                             : irValToLlvmVal[id];
                };
                const u32 av = fetchOp(t.a.id);
                const u32 bv = fetchOp(t.b.id);
                const u32 cv = fetchOp(t.c.id);
                switch (t.op) {
                  case TernaryKind::Mad:
                    irValToLlvmVal[instIdx] =
                        emitCall(bbIdx, intrinsicFnIndices["air.fma" + suffix], true, {av, bv, cv});
                    break;
                  case TernaryKind::Lrp: {
                    const u32 diff = emitBinop(bbIdx, kBinopSub, bv, cv, true);
                    irValToLlvmVal[instIdx] = emitCall(
                        bbIdx, intrinsicFnIndices["air.fma" + suffix], true, {diff, av, cv});
                    break;
                  }
                  case TernaryKind::Cmp: {
                    const u32 zero = b.constValueId(cZeroF32x4);
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOge, av, zero);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, bv, cv);
                    break;
                  }
                  case TernaryKind::Cnd: {
                    const u32 half = b.constValueId(cHalfF32x4);
                    const u32 cmp = emitFcmp(bbIdx, kFcmpOgt, av, half);
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, cmp, bv, cv);
                    break;
                  }
                  case TernaryKind::Dp2Add: {
                    const u32 m2 = b.constValueId(crsShuffleCache[2]);
                    const u32 a2 = emitInstr(bbIdx, kFuncInstShuffleVec, true, {av, av, m2},
                                             {true, true, true});
                    const u32 b2 = emitInstr(bbIdx, kFuncInstShuffleVec, true, {bv, bv, m2},
                                             {true, true, true});
                    const u32 dp =
                        emitCall(bbIdx, intrinsicFnIndices["air.dot.v2f32"], true, {a2, b2});
                    const u32 c0 = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                             {cv, b.constValueId(cZeroI32)}, {true, true});
                    irValToLlvmVal[instIdx] = emitBinop(bbIdx, kBinopAdd, dp, c0, true);
                    break;
                  }
                  case TernaryKind::Select:
                    irValToLlvmVal[instIdx] = emitSelect(bbIdx, av, bv, cv);
                    break;
                }
              },
              [&](const Swizzle& swz) {
                const u32 s = mod.instructions[swz.src.id].type.isFloat()
                                  ? getValAsF32(bbIdx, swz.src.id)
                                  : irValToLlvmVal[swz.src.id];
                const u32 srcLanes = mod.instructions[swz.src.id].type.lanes;
                if (srcLanes == 1u) {
                  irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, s, swz.outLanes);
                } else if (swz.outLanes == 1u) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstExtractElt, true,
                                {s, b.constValueId(laneConstI32(swz.lanes[0]))}, {true, true});
                } else {
                  const u32 undefSrc = b.constValueId(instUndefConstIdx[instIdx]);
                  const u32 maskVal = b.constValueId(swizzleMaskConstIdx[instIdx]);
                  irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstShuffleVec, true,
                                                      {s, undefSrc, maskVal}, {true, true, true});
                }
              },
              [&](const ExtractLane& ex) {
                const u32 s = mod.instructions[ex.src.id].type.isFloat()
                                  ? getValAsF32(bbIdx, ex.src.id)
                                  : irValToLlvmVal[ex.src.id];
                irValToLlvmVal[instIdx] =
                    emitInstr(bbIdx, kFuncInstExtractElt, true,
                              {s, b.constValueId(laneConstI32(ex.lane))}, {true, true});
              },
              [&](const ConstructVec& cv) {
                u32 vec = b.constValueId(instUndefConstIdx[instIdx]);
                for (u8 c = 0; c < cv.count; ++c) {
                  const u32 el = mod.instructions[cv.elems[c].id].type.isFloat()
                                     ? getValAsF32(bbIdx, cv.elems[c].id)
                                     : irValToLlvmVal[cv.elems[c].id];
                  vec = emitInstr(bbIdx, kFuncInstInsertElt, true,
                                  {vec, el, b.constValueId(laneConstI32(c))}, {true, true, true});
                }
                irValToLlvmVal[instIdx] = vec;
              },
              [&](const WriteMaskMerge& wm) {
                const u32 bv = mod.instructions[wm.base.id].type.isFloat()
                                   ? getValAsF32(bbIdx, wm.base.id)
                                   : irValToLlvmVal[wm.base.id];
                const u32 vv = mod.instructions[wm.value.id].type.isFloat()
                                   ? getValAsF32(bbIdx, wm.value.id)
                                   : irValToLlvmVal[wm.value.id];
                const u32 maskVal = b.constValueId(writeMaskShuffleConstIdx[instIdx]);
                irValToLlvmVal[instIdx] = emitInstr(bbIdx, kFuncInstShuffleVec, true,
                                                    {bv, vv, maskVal}, {true, true, true});
              },
              [&](const SampleTex& st) {
                const auto& sd = mod.samplers[st.sampler.id];
                if (const auto tileSlot = fusedTileSlotForSampler(sd.index); tileSlot.has_value()) {
                  const u32 tileVal = paramBaseValId + tileColorParamIndices[*tileSlot];
                  if (inst.type.scalar == ScalarType::Float16) {
                    irValToLlvmVal[instIdx] =
                        emitInstr(bbIdx, kFuncInstCast, true, {tileVal, f16x4Ty, kCastFpTrunc},
                                  {true, false, false});
                  } else {
                    irValToLlvmVal[instIdx] = tileVal;
                  }
                  return;
                }
                const auto tt = sd.textureType;
                const bool isDepth = isDepthSampler(sd);
                const bool isHalf = isHalfSampler(sd);
                const u32 texArg = paramBaseValId + texParamIndices[st.sampler.id];
                const u32 smpArg = paramBaseValId + smpParamIndices[st.sampler.id];
                u32 coord = getValAsF32(bbIdx, st.coord.id);
                if ((st.projected || st.kind == SampleKind::Project) &&
                    tt != core::TextureType::Cube) {
                  const u32 w = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                          {coord, b.constValueId(cThreeI32)}, {true, true});
                  const u32 wVec =
                      emitSplatFloat(bbIdx, w, mod.instructions[st.coord.id].type.lanes);
                  coord = emitBinop(bbIdx, kBinopFDiv, coord, wVec, true);
                }
                const u32 needLanes =
                    (tt == core::TextureType::TwoD || tt == core::TextureType::Array2D) ? 2u : 3u;
                const u32 coordLanes = mod.instructions[st.coord.id].type.lanes;
                const u32 sliceMask = b.constValueId(crsShuffleCache[needLanes]);
                auto sliceVec = [&](u32 v, u32 vLanes) -> u32 {
                  if (vLanes == needLanes) return v;
                  return emitInstr(bbIdx, kFuncInstShuffleVec, true, {v, v, sliceMask},
                                   {true, true, true});
                };
                u32 coordVec = sliceVec(coord, coordLanes);
                if (st.flip2D &&
                    (tt == core::TextureType::TwoD || tt == core::TextureType::Array2D)) {
                  const u32 oldY = emitInstr(bbIdx, kFuncInstExtractElt, true,
                                             {coordVec, b.constValueId(cOneI32)}, {true, true});
                  const u32 flippedY =
                      emitBinop(bbIdx, kBinopSub, b.constValueId(cOneF32), oldY, true);
                  coordVec =
                      emitInstr(bbIdx, kFuncInstInsertElt, true,
                                {coordVec, flippedY, b.constValueId(cOneI32)}, {true, true, true});
                }
                if (st.kind == SampleKind::Fetch4 && tt == core::TextureType::TwoD) {
                  const u32 ofs = fetch4OfsVal[st.sampler.id];
                  const u32 gatherCoord = emitBinop(bbIdx, kBinopAdd, coordVec, ofs, true);
                  u32 callAgg = kInvalidId;
                  if (isDepth) {
                    const u32 fnIdx = intrinsicFnIndices["air.gather_depth_2d.v4f32"];
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, b.constValueId(cOneI32), gatherCoord,
                                        b.constValueId(cTrueI1), b.constValueId(cZeroI32x2),
                                        b.constValueId(cZeroI32)});
                  } else {
                    const u32 fnIdx = intrinsicFnIndices["air.gather_texture_2d.v4f32"];
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, gatherCoord, b.constValueId(cTrueI1),
                                        b.constValueId(cZeroI32x2), b.constValueId(cZeroI32),
                                        b.constValueId(cZeroI32)});
                  }
                  const u32 gathered =
                      emitInstr(bbIdx, kFuncInstExtractVal, true, {callAgg, 0u}, {true, false});
                  irValToLlvmVal[instIdx] = emitInstr(
                      bbIdx, kFuncInstShuffleVec, true,
                      {gathered, gathered, b.constValueId(cFetch4ZxywI32x4)}, {true, true, true});
                  return;
                }
                if (isShadowCompareSampler(sd)) {
                  const u32 rawRef = (coordLanes >= 3u)
                                         ? emitInstr(bbIdx, kFuncInstExtractElt, true,
                                                     {coord, b.constValueId(cTwoI32)}, {true, true})
                                         : b.constValueId(cZeroF32);
                  const u32 ref =
                      emitCall(bbIdx, intrinsicFnIndices["air.saturate.f32"], true, {rawRef});
                  u32 args1 = b.constValueId(cZeroF32);
                  if (st.kind == SampleKind::Lod && st.biasOrLod.has_value()) {
                    const u32 rawArg = getValAsF32(bbIdx, st.biasOrLod->id);
                    args1 = (mod.instructions[st.biasOrLod->id].type.lanes > 1u)
                                ? emitInstr(bbIdx, kFuncInstExtractElt, true,
                                            {rawArg, b.constValueId(cZeroI32)}, {true, true})
                                : rawArg;
                  }
                  const u32 isLod =
                      b.constValueId((st.kind == SampleKind::Lod) ? cTrueI1 : cFalseI1);
                  const u32 fnIdx = intrinsicFnIndices["air.sample_compare_depth_2d.f32"];
                  const u32 callAgg =
                      emitCall(bbIdx, fnIdx, true,
                               {texArg, smpArg, b.constValueId(cOneI32), coordVec, ref,
                                b.constValueId(cTrueI1), b.constValueId(cZeroI32x2), isLod, args1,
                                b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  const u32 rawTexel =
                      emitInstr(bbIdx, kFuncInstExtractVal, true, {callAgg, 0u}, {true, false});
                  irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, rawTexel, 4u);
                  return;
                }
                const std::string fnBase = std::string("air.sample_") + airTexSuffix(tt, isDepth);
                const std::string retSuffix = isDepth ? ".f32" : (isHalf ? ".v4f16" : ".v4f32");
                u32 callAgg = kInvalidId;
                if (st.kind == SampleKind::Grad) {
                  const u32 ddx = sliceVec(getValAsF32(bbIdx, st.ddx->id),
                                           mod.instructions[st.ddx->id].type.lanes);
                  const u32 ddy = sliceVec(getValAsF32(bbIdx, st.ddy->id),
                                           mod.instructions[st.ddy->id].type.lanes);
                  const u32 fnIdx = intrinsicFnIndices[fnBase + "_grad" + retSuffix];
                  if (tt == core::TextureType::Cube) {
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, coordVec, ddx, ddy,
                                        b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  } else if (isDepth) {
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, b.constValueId(cOneI32), coordVec, ddx, ddy,
                                        b.constValueId(cZeroF32), b.constValueId(cTrueI1),
                                        b.constValueId(cZeroI32x2), b.constValueId(cZeroI32)});
                  } else {
                    const u32 zeroOff =
                        b.constValueId(tt == core::TextureType::Volume ? cZeroI32x3 : cZeroI32x2);
                    callAgg =
                        emitCall(bbIdx, fnIdx, true,
                                 {texArg, smpArg, coordVec, ddx, ddy, b.constValueId(cZeroF32),
                                  b.constValueId(cTrueI1), zeroOff, b.constValueId(cZeroI32)});
                  }
                } else {
                  u32 args1 = b.constValueId(cZeroF32);
                  if (st.biasOrLod.has_value()) {
                    const u32 rawArg = getValAsF32(bbIdx, st.biasOrLod->id);
                    args1 = (mod.instructions[st.biasOrLod->id].type.lanes > 1u)
                                ? emitInstr(bbIdx, kFuncInstExtractElt, true,
                                            {rawArg, b.constValueId(cZeroI32)}, {true, true})
                                : rawArg;
                  }
                  const u32 isLod =
                      b.constValueId((st.kind == SampleKind::Lod) ? cTrueI1 : cFalseI1);
                  const u32 fnIdx = intrinsicFnIndices[fnBase + retSuffix];
                  if (tt == core::TextureType::Cube) {
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, coordVec, isLod, args1,
                                        b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  } else if (isDepth) {
                    callAgg = emitCall(bbIdx, fnIdx, true,
                                       {texArg, smpArg, b.constValueId(cOneI32), coordVec,
                                        b.constValueId(cTrueI1), b.constValueId(cZeroI32x2), isLod,
                                        args1, b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  } else {
                    const u32 zeroOff =
                        b.constValueId(tt == core::TextureType::Volume ? cZeroI32x3 : cZeroI32x2);
                    callAgg =
                        emitCall(bbIdx, fnIdx, true,
                                 {texArg, smpArg, coordVec, b.constValueId(cTrueI1), zeroOff, isLod,
                                  args1, b.constValueId(cZeroF32), b.constValueId(cZeroI32)});
                  }
                }
                const u32 rawTexel =
                    emitInstr(bbIdx, kFuncInstExtractVal, true, {callAgg, 0u}, {true, false});
                if (isDepth) {
                  irValToLlvmVal[instIdx] = emitSplatFloat(bbIdx, rawTexel, 4u);
                } else if (isHalf) {
                  irValToLlvmVal[instIdx] =
                      emitInstr(bbIdx, kFuncInstCast, true, {rawTexel, f32x4Ty, kCastFpExt},
                                {true, false, false});
                } else {
                  irValToLlvmVal[instIdx] = rawTexel;
                }
              },
              [&](const Discard& d) {
                if (!d.condition.has_value()) {
                  (void)emitCall(bbIdx, intrinsicFnIndices["air.discard_fragment"], false, {});
                }
              },
              [&](const StoreOutput& so) {
                const auto outScalar = mod.outputs[so.output.id].type.scalar;
                const u32 valAbs =
                    (outScalar == ScalarType::Float16)
                        ? getValAsF16(bbIdx, so.value.id)
                        : (outScalar == ScalarType::Float32 ? getValAsF32(bbIdx, so.value.id)
                                                            : irValToLlvmVal[so.value.id]);
                const u32 fieldIdx = outFieldIndex[so.output.id];
                outAggVal = emitInstr(bbIdx, kFuncInstInsertVal, true,
                                      {outAggVal, valAbs, fieldIdx}, {true, true, false});
              },
              [&](const Phi&) {
                LlvmInstrRecord rec;
                rec.isPhi = true;
                rec.producesValue = true;
                rec.resultValueId = nextInstValId++;
                rec.phiTypeId = irTy;
                irValToLlvmVal[instIdx] = rec.resultValueId;
                deferredPhis.push_back({bbIdx, fnBlocks[bbIdx].size(), instIdx});
                fnBlocks[bbIdx].push_back(std::move(rec));
              },
              [&](const auto&) {},
          },
          inst.payload);
    }

    // Emit block terminator.
    std::visit(
        Overloaded{
            [&](const Return&) {
              if (extraVsPosField != kInvalidId) {
                outAggVal = emitInstr(bbIdx, kFuncInstInsertVal, true,
                                      {outAggVal, b.constValueId(cPosInitF32x4), extraVsPosField},
                                      {true, true, false});
              }
              if (extraFsColorField != kInvalidId) {
                outAggVal = emitInstr(bbIdx, kFuncInstInsertVal, true,
                                      {outAggVal, b.constValueId(cZeroF32x4), extraFsColorField},
                                      {true, true, false});
              }
              (void)emitInstr(bbIdx, kFuncInstRet, false, {outAggVal}, {true});
            },
            [&](const Branch& br) {
              (void)emitInstr(bbIdx, kFuncInstBr, false, {bbToEmitIdx[br.target.id]}, {false});
            },
            [&](const CondBranch& cbr) {
              (void)emitInstr(bbIdx, kFuncInstBr, false,
                              {bbToEmitIdx[cbr.thenBlock.id], bbToEmitIdx[cbr.elseBlock.id],
                               irValToLlvmVal[cbr.cond.id]},
                              {false, false, true});
            },
        },
        bb.terminator);
  }
}

}  // namespace dxmt9::air::detail
