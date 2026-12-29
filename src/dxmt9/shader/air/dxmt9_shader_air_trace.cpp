// @formal-binding: domain=shader lean=Dxmt9AirValidator.Validator
#include "shader/air/dxmt9_shader_air_internal.hpp"

#include "util_overloaded.hpp"

#include <bit>
#include <optional>
#include <sstream>
#include <string>
#include <variant>

namespace dxmt9::air::detail {
namespace {

using ::dxmt9::util::Overloaded;

void appendOptNat(std::ostringstream& os, std::optional<u32> v) {
  if (v.has_value() && *v != kInvalidId) {
    os << *v;
  } else {
    os << '-';
  }
}

void appendOptId(std::ostringstream& os, u32 v) {
  if (v != kInvalidId) {
    os << v;
  } else {
    os << '-';
  }
}

void appendOptValueId(std::ostringstream& os, std::optional<ValueId> v) {
  if (v.has_value() && v->valid()) {
    os << v->id;
  } else {
    os << '-';
  }
}

u32 computeOutFieldCount(const AirEmitState& st) {
  return static_cast<u32>(st.outFieldIndex.size()) + (st.extraVsPosField != kInvalidId ? 1u : 0u) +
         (st.extraFsColorField != kInvalidId ? 1u : 0u);
}

void serializeIrModule(std::ostringstream& os, const IrModule& m, const AirEmitState& st) {
  const u32 outFieldCount = computeOutFieldCount(st);
  const u32 vertexDefaultStride =
      m.abiContract.has_value() ? m.abiContract->vertexDefaultStride : 0u;
  os << "CFG " << (st.isVs ? 1u : 0u) << ' ' << m.major << ' ' << m.minor << ' ' << st.maxConstIdx
     << ' ' << (m.hasRuntimeConstWrites ? 1u : 0u) << ' ' << (st.useDirectBanks ? 1u : 0u) << ' '
     << (st.useCompactInt ? 1u : 0u) << ' ' << (st.isRawBufferPull ? 1u : 0u) << ' '
     << vertexDefaultStride << ' ' << outFieldCount << ' ';
  appendOptId(os, st.extraVsPosField);
  os << ' ';
  appendOptId(os, st.extraFsColorField);
  os << '\n';

  os << "SCRATCH_COUNTS " << m.scratches.size();
  for (const auto& sc : m.scratches) {
    os << ' ' << sc.count;
  }
  os << '\n';

  if (m.abiContract.has_value()) {
    os << "STREAM_STRIDES 16";
    for (u32 stride : m.abiContract->vertexStreamStrides) {
      os << ' ' << stride;
    }
    os << '\n';
  } else {
    os << "STREAM_STRIDES 0\n";
  }

  for (const auto& [regIdx, vals] : m.defFloats) {
    os << "DEF_FLOAT " << regIdx << ' ' << std::bit_cast<u32>(vals[0]) << ' '
       << std::bit_cast<u32>(vals[1]) << ' ' << std::bit_cast<u32>(vals[2]) << ' '
       << std::bit_cast<u32>(vals[3]) << '\n';
  }

  for (size_t i = 0; i < m.inputs.size(); ++i) {
    const auto& in = m.inputs[i];
    const u32 kindTag = (!st.isVs && i < st.inputResolutions.size())
                            ? static_cast<u32>(st.inputResolutions[i].kind)
                            : 0u;
    const std::optional<u8> d3dType =
        st.isVs ? st.stageInD3dTypeForInput(in) : std::optional<u8>{std::nullopt};
    os << "INPUT " << in.id.id << ' ' << in.registerIndex << ' ' << static_cast<u32>(in.type.scalar)
       << ' ' << static_cast<u32>(in.type.lanes) << ' ' << kindTag << ' ';
    if (d3dType.has_value()) {
      os << static_cast<u32>(*d3dType);
    } else {
      os << '-';
    }
    os << '\n';
  }

  for (size_t i = 0; i < m.outputs.size(); ++i) {
    const auto& out = m.outputs[i];
    const u32 fieldIdx = (i < st.outFieldIndex.size()) ? st.outFieldIndex[i] : static_cast<u32>(i);
    os << "OUTPUT " << out.id.id << ' ' << static_cast<u32>(out.type.scalar) << ' '
       << static_cast<u32>(out.type.lanes) << ' ' << fieldIdx << ' '
       << outputSemanticTraceTag(out.semantic) << ' ' << outputSemanticTraceIndex(st.isVs, out)
       << '\n';
  }

  for (const auto& sd : m.samplers) {
    const auto fused = st.fusedTileSlotForSampler(sd.index);
    os << "SAMPLER " << sd.index << ' ' << static_cast<u32>(sd.textureType) << ' '
       << (st.isDepthSampler(sd) ? 1u : 0u) << ' ' << (st.isShadowCompareSampler(sd) ? 1u : 0u)
       << ' ' << (st.isHalfSampler(sd) ? 1u : 0u) << ' ';
    if (fused.has_value()) {
      os << static_cast<u32>(*fused);
    } else {
      os << '-';
    }
    os << '\n';
  }

  for (size_t idx = 0; idx < m.instructions.size(); ++idx) {
    const auto& inst = m.instructions[idx];
    const u32 resId = inst.result.valid() ? inst.result.id : static_cast<u32>(idx);
    os << "INST " << resId << ' ' << static_cast<u32>(inst.type.scalar) << ' '
       << static_cast<u32>(inst.type.lanes) << ' ' << (inst.dead ? 1u : 0u) << ' ';
    std::visit(
        Overloaded{
            [&](const ConstFloat& x) { os << "CONST_F " << std::bit_cast<u32>(x.value); },
            [&](const ConstFloat4& x) {
              os << "CONST_F4 " << std::bit_cast<u32>(x.value[0]) << ' '
                 << std::bit_cast<u32>(x.value[1]) << ' ' << std::bit_cast<u32>(x.value[2]) << ' '
                 << std::bit_cast<u32>(x.value[3]);
            },
            [&](const ConstInt& x) { os << "CONST_I " << std::bit_cast<u32>(x.value); },
            [&](const ConstUInt& x) { os << "CONST_U " << x.value; },
            [&](const ConstBool& x) { os << "CONST_B " << (x.value ? 1u : 0u); },
            [&](const LoadInput& x) { os << "LOAD_IN " << x.input.id; },
            [&](const LoadConstFloat& x) {
              os << "LOAD_CF " << x.index << ' ';
              appendOptValueId(os, x.relAddr);
            },
            [&](const LoadConstInt& x) { os << "LOAD_CI " << x.index; },
            [&](const LoadConstBool& x) { os << "LOAD_CB " << x.index; },
            [&](const LoadScratch& x) { os << "LOAD_SCR " << x.scratch.id << ' ' << x.index.id; },
            [&](const StoreScratch& x) {
              os << "STORE_SCR " << x.scratch.id << ' ' << x.index.id << ' ' << x.value.id << ' '
                 << static_cast<u32>(x.writeMask);
            },
            [&](const UnaryOp& x) { os << "UN " << static_cast<u32>(x.op) << ' ' << x.src.id; },
            [&](const BinaryOp& x) {
              os << "BIN " << static_cast<u32>(x.op) << ' ' << x.lhs.id << ' ' << x.rhs.id;
            },
            [&](const TernaryOp& x) {
              os << "TRI " << static_cast<u32>(x.op) << ' ' << x.a.id << ' ' << x.b.id << ' '
                 << x.c.id;
            },
            [&](const Swizzle& x) {
              os << "SWZ " << x.src.id << ' ' << static_cast<u32>(x.lanes[0]) << ' '
                 << static_cast<u32>(x.lanes[1]) << ' ' << static_cast<u32>(x.lanes[2]) << ' '
                 << static_cast<u32>(x.lanes[3]) << ' ' << static_cast<u32>(x.outLanes);
            },
            [&](const ExtractLane& x) {
              os << "EXT " << x.src.id << ' ' << static_cast<u32>(x.lane);
            },
            [&](const ConstructVec& x) {
              os << "VEC";
              for (u32 k = 0u; k < 4u; ++k) {
                os << ' ' << ((k < x.count && x.elems[k].valid()) ? x.elems[k].id : 0u);
              }
              os << ' ' << static_cast<u32>(x.count);
            },
            [&](const WriteMaskMerge& x) {
              os << "WMM " << x.base.id << ' ' << x.value.id << ' ' << static_cast<u32>(x.mask);
            },
            [&](const SampleTex& x) {
              os << "SMP " << x.sampler.id << ' ' << static_cast<u32>(x.kind) << ' ' << x.coord.id
                 << ' ';
              appendOptValueId(os, x.biasOrLod);
              os << ' ';
              appendOptValueId(os, x.ddx);
              os << ' ';
              appendOptValueId(os, x.ddy);
              os << ' ' << (x.projected ? 1u : 0u) << ' ' << (x.flip2D ? 1u : 0u);
              if (x.allowPs1StageProjection || x.ps1BumpDelta.has_value()) {
                os << ' ' << (x.allowPs1StageProjection ? 1u : 0u) << ' ';
                appendOptValueId(os, x.ps1BumpDelta);
              }
            },
            [&](const Discard& x) {
              os << "DISC ";
              appendOptValueId(os, x.condition);
            },
            [&](const StoreOutput& x) { os << "STORE_OUT " << x.output.id << ' ' << x.value.id; },
            [&](const LoadRuntimeUniform& x) {
              os << "LOAD_RU " << static_cast<u32>(x.source) << ' ' << static_cast<u32>(x.field)
                 << ' ' << static_cast<u32>(x.index);
            },
            [&](const LoadFunctionConstant& x) { os << "LOAD_FC " << static_cast<u32>(x.id); },
            [&](const LoadVertexStream& x) {
              os << "LOAD_VS " << static_cast<u32>(x.stream) << ' '
                 << static_cast<u32>(x.offsetBytes) << ' ' << static_cast<u32>(x.d3dType) << ' '
                 << x.staticStride << ' ' << x.input.id;
            },
            [&](const Phi& x) {
              os << "PHI " << x.incoming.size();
              for (const auto& [predBb, inVal] : x.incoming) {
                os << ' ' << predBb.id << ' ' << inVal.id;
              }
            },
        },
        inst.payload);
    os << '\n';
  }

  for (const auto& bb : m.blocks) {
    os << "BLOCK " << bb.id.id << ' ' << bb.instIndices.size();
    for (u32 ii : bb.instIndices) {
      os << ' ' << ii;
    }
    os << ' ';
    std::visit(Overloaded{
                   [&](const Return&) { os << "TERM_RET"; },
                   [&](const Branch& br) { os << "TERM_BR " << br.target.id; },
                   [&](const CondBranch& cbr) {
                     os << "TERM_CBR " << cbr.cond.id << ' ' << cbr.thenBlock.id << ' '
                        << cbr.elseBlock.id;
                   },
               },
               bb.terminator);
    os << '\n';
  }
  os << "END_IR\n";
}

void decodeCastType(const AirLlvmBuilder& b, u32 typeId, u32& outScalar, u32& outLanes) {
  outScalar = 0u;
  outLanes = 1u;
  if (typeId >= b.types.size()) return;
  const auto& td = b.types[typeId];
  u32 elemTy = typeId;
  if (td.code == kTypeVector && td.ops.size() >= 2u) {
    outLanes = static_cast<u32>(td.ops[0]);
    elemTy = static_cast<u32>(td.ops[1]);
  }
  if (elemTy == b.i1Ty) {
    outScalar = 1u;
  } else if (elemTy == b.i32Ty || elemTy == b.i16Ty || elemTy == b.i8Ty) {
    outScalar = 2u;
  } else if (elemTy == b.f16Ty) {
    outScalar = 4u;
  } else if (elemTy == b.f32Ty) {
    outScalar = 5u;
  } else if (elemTy < b.types.size() && b.types[elemTy].code == kTypePointer) {
    outScalar = 0u;
  }
}

void decodeLoadType(const AirLlvmBuilder& b, u32 typeId, u32& outIsScalar, u32& outScalarTag) {
  if (typeId == b.f32Ty) {
    outIsScalar = 1u;
    outScalarTag = 0u;
  } else if (typeId == b.i32Ty) {
    outIsScalar = 1u;
    outScalarTag = 1u;
  } else if (typeId == b.f16Ty) {
    outIsScalar = 1u;
    outScalarTag = 2u;
  } else if (typeId == b.i8Ty) {
    outIsScalar = 1u;
    outScalarTag = 3u;
  } else if (typeId == b.i16Ty) {
    outIsScalar = 1u;
    outScalarTag = 4u;
  } else {
    outIsScalar = 0u;
    outScalarTag = 0u;
  }
}

u32 undefLanesForType(const AirLlvmBuilder& b, u32 typeId) {
  if (typeId >= b.types.size()) return 1u;
  const auto& td = b.types[typeId];
  if (td.code == kTypeVector && !td.ops.empty()) {
    return static_cast<u32>(td.ops[0]);
  }
  if (td.code == kTypeStructAnon) {
    return 0u;
  }
  return 1u;
}

u32 findScratchIdForAlloca(const AirEmitState& st, u32 allocaValId) {
  for (size_t s = 0; s < st.scratchAllocaVals.size(); ++s) {
    if (st.scratchAllocaVals[s] == allocaValId) {
      return static_cast<u32>(s);
    }
  }
  return 0u;
}

void serializeAirModule(std::ostringstream& os, const AirEmitState& st) {
  const u32 outFieldCount = computeOutFieldCount(st);
  os << "AIR_CFG " << (st.isVs ? 1u : 0u) << ' ' << st.b.globals.size() << ' '
     << st.b.functions.size() << ' ' << outFieldCount << '\n';

  for (size_t g = 0; g < st.b.globals.size(); ++g) {
    os << "GLOBAL ";
    if (g == st.fcAlphaTestGvIdx) {
      os << '1';
    } else if (g == st.fcFogGvIdx) {
      os << '2';
    } else {
      os << '-';
    }
    os << '\n';
  }

  for (const auto& c : st.b.constants) {
    os << "CONST ";
    std::visit(
        Overloaded{
            [&](const LlvmConstNull&) { os << "NULL"; },
            [&](const LlvmConstUndef&) { os << "UNDEF " << undefLanesForType(st.b, c.typeId); },
            [&](const LlvmConstInt& ci) {
              const u32 word = static_cast<u32>(ci.val);
              const u32 isBool = (c.typeId == st.b.i1Ty) ? 1u : 0u;
              os << "INT " << word << ' ' << isBool;
            },
            [&](const LlvmConstFloat& cf) {
              os << ((c.typeId == st.b.f16Ty) ? "F16 " : "F32 ") << cf.bits;
            },
            [&](const LlvmConstAggregate& ca) {
              os << "AGG " << ca.elems.size();
              for (u32 elemIdx : ca.elems) {
                os << ' ' << elemIdx;
              }
            },
        },
        c.payload);
    os << '\n';
  }

  for (const auto& role : st.traceParamRoles) {
    switch (role.kind) {
      case TraceParamKind::Input:
        os << "PARAM IN " << role.index << ' ' << role.kindTag << ' ' << role.lanes << ' ';
        if (role.d3dType.has_value()) {
          os << static_cast<u32>(*role.d3dType);
        } else {
          os << '-';
        }
        os << '\n';
        break;
      case TraceParamKind::TileColor:
        os << "PARAM TILE " << role.index << '\n';
        break;
      case TraceParamKind::RawStream:
        os << "PARAM STREAM " << role.index << '\n';
        break;
      case TraceParamKind::VertexId:
        os << "PARAM VID\n";
        break;
      case TraceParamKind::InstanceId:
        os << "PARAM IID\n";
        break;
      case TraceParamKind::ConstBuf:
        os << "PARAM CBUF\n";
        break;
      case TraceParamKind::ConstBank:
        os << "PARAM CBANK " << role.index << '\n';
        break;
      case TraceParamKind::RuntimeUniform:
        os << "PARAM RU " << static_cast<u32>(role.ruSource) << '\n';
        break;
      case TraceParamKind::Texture:
        os << "PARAM TEX " << role.index << ' ' << (role.isDepth ? 1u : 0u) << ' '
           << (role.isShadow ? 1u : 0u) << ' ' << (role.isHalf ? 1u : 0u) << ' '
           << static_cast<u32>(role.texType) << '\n';
        break;
      case TraceParamKind::Sampler:
        os << "PARAM SMP " << role.index << '\n';
        break;
    }
  }

  for (const auto& bb : st.fnBlocks) {
    os << "AIR_BLOCK " << bb.size() << '\n';
    for (const auto& rec : bb) {
      if (rec.producesValue) {
        os << rec.resultValueId;
      } else {
        os << '-';
      }
      os << ' ';
      if (rec.isPhi) {
        os << "PHI " << rec.phiEdges.size();
        for (const auto& [valId, predBb] : rec.phiEdges) {
          os << ' ' << valId << ' ' << predBb;
        }
        os << '\n';
        continue;
      }
      switch (rec.code) {
        case kFuncInstBinop: {
          const u64 fmf = (rec.rawOps.size() >= 4u) ? rec.rawOps[3] : 0u;
          os << "BINOP " << rec.rawOps[2] << ' ' << rec.rawOps[0] << ' ' << rec.rawOps[1] << ' '
             << fmf;
          break;
        }
        case kFuncInstCast: {
          u32 dstScalar = 0u;
          u32 dstLanes = 1u;
          decodeCastType(st.b, static_cast<u32>(rec.rawOps[1]), dstScalar, dstLanes);
          os << "CAST " << rec.rawOps[0] << ' ' << rec.rawOps[2] << ' ' << dstScalar << ' '
             << dstLanes;
          break;
        }
        case kFuncInstExtractElt:
          os << "EXTELT " << rec.rawOps[0] << ' ' << rec.rawOps[1];
          break;
        case kFuncInstInsertElt:
          os << "INSELT " << rec.rawOps[0] << ' ' << rec.rawOps[1] << ' ' << rec.rawOps[2];
          break;
        case kFuncInstShuffleVec:
          os << "SHUF " << rec.rawOps[0] << ' ' << rec.rawOps[1] << ' ' << rec.rawOps[2];
          break;
        case kFuncInstRet:
          os << "RET " << rec.rawOps[0];
          break;
        case kFuncInstBr:
          if (rec.rawOps.size() == 1u) {
            os << "BR " << rec.rawOps[0];
          } else {
            os << "CBR " << rec.rawOps[2] << ' ' << rec.rawOps[0] << ' ' << rec.rawOps[1];
          }
          break;
        case kFuncInstAlloca: {
          const u32 sid = findScratchIdForAlloca(st, rec.resultValueId);
          const u32 cnt = (sid < st.mod.scratches.size()) ? st.mod.scratches[sid].count : 0u;
          os << "ALLOCA " << sid << ' ' << cnt;
          break;
        }
        case kFuncInstLoad: {
          u32 isScalar = 0u;
          u32 scalarTag = 0u;
          decodeLoadType(st.b, static_cast<u32>(rec.rawOps[1]), isScalar, scalarTag);
          os << "LOAD " << rec.rawOps[0] << ' ' << isScalar << ' ' << scalarTag;
          break;
        }
        case kFuncInstExtractVal:
          os << "EXTVAL " << rec.rawOps[0] << ' ' << rec.rawOps[1];
          break;
        case kFuncInstInsertVal:
          os << "INSVAL " << rec.rawOps[0] << ' ' << rec.rawOps[1] << ' ' << rec.rawOps[2];
          break;
        case kFuncInstCmp2:
          os << "CMP2 " << rec.rawOps[0] << ' ' << rec.rawOps[1] << ' ' << rec.rawOps[2];
          break;
        case kFuncInstVSelect:
          os << "VSEL " << rec.rawOps[0] << ' ' << rec.rawOps[1] << ' ' << rec.rawOps[2];
          break;
        case kFuncInstCall: {
          const u32 fnIdx = static_cast<u32>(rec.rawOps[3]) - static_cast<u32>(st.b.globals.size());
          const std::string& fnName = st.b.functions[fnIdx].name;
          const size_t argCount = (rec.rawOps.size() >= 4u) ? (rec.rawOps.size() - 4u) : 0u;
          os << "CALL " << fnName << ' ' << (rec.producesValue ? 1u : 0u) << ' ' << argCount;
          for (size_t k = 4u; k < rec.rawOps.size(); ++k) {
            os << ' ' << rec.rawOps[k];
          }
          break;
        }
        case kFuncInstGep:
          if (rec.rawOps.size() == 5u) {
            os << "GEP " << rec.rawOps[2] << ' ' << rec.rawOps[4] << " 0 1";
          } else {
            const u32 isByte = (rec.rawOps[1] == st.b.i8Ty) ? 1u : 0u;
            os << "GEP " << rec.rawOps[2] << ' ' << rec.rawOps[3] << ' ' << isByte << " 0";
          }
          break;
        case kFuncInstStore:
          os << "STORE " << rec.rawOps[0] << ' ' << rec.rawOps[1];
          break;
        default:
          os << "UNKNOWN " << rec.code;
          break;
      }
      os << '\n';
    }
    os << "END_AIR_BLOCK\n";
  }
  os << "END_AIR\n";
}

void serializeWitness(std::ostringstream& os, const AirEmitState& st) {
  os << "IR_TO_EMIT_BB " << st.bbToEmitIdx.size();
  for (u32 v : st.bbToEmitIdx) {
    os << ' ';
    appendOptNat(os, v == kInvalidId ? std::nullopt : std::optional<u32>(v));
  }
  os << '\n';

  os << "VAL_MAP " << st.irValToLlvmVal.size();
  for (u32 v : st.irValToLlvmVal) {
    os << ' ';
    appendOptNat(os, v == kInvalidId ? std::nullopt : std::optional<u32>(v));
  }
  os << '\n';

  const size_t nInsts = st.mod.instructions.size();
  os << "NARROW_MASK " << nInsts;
  for (size_t i = 0; i < nInsts; ++i) {
    const u32 mask =
        (i < st.effectiveLaneMask.size()) ? static_cast<u32>(st.effectiveLaneMask[i]) : 0xfu;
    os << ' ' << mask;
  }
  os << '\n';

  os << "SCRATCH_ALLOCA " << st.scratchAllocaVals.size();
  for (u32 v : st.scratchAllocaVals) {
    os << ' ';
    appendOptNat(os, v == kInvalidId ? std::nullopt : std::optional<u32>(v));
  }
  os << '\n';

  os << "RAW_STREAM_BASE 16";
  for (u32 v : st.rawStreamBaseVals) {
    os << ' ';
    appendOptNat(os, v == kInvalidId ? std::nullopt : std::optional<u32>(v));
  }
  os << '\n';

  os << "FETCH4_OFS " << st.fetch4OfsVal.size();
  for (u32 v : st.fetch4OfsVal) {
    os << ' ';
    appendOptNat(os, v == kInvalidId ? std::nullopt : std::optional<u32>(v));
  }
  os << '\n';
  os << "END_WITNESS\n";
}

}  // namespace

AirTranslationTrace serializeAirTranslationTrace(const IrModule& preIr, const AirEmitState& st) {
  std::ostringstream os;
  os << "TRACE_V1\n";
  os << "MODE " << (st.opts.fastMath ? "fastMath" : "strict") << '\n';
  os << "PRE_IR\n";
  serializeIrModule(os, preIr, st);
  os << "EXP_IR\n";
  serializeIrModule(os, st.mod, st);
  os << "AIR\n";
  serializeAirModule(os, st);
  os << "WITNESS\n";
  serializeWitness(os, st);
  return AirTranslationTrace{os.str()};
}

}  // namespace dxmt9::air::detail
