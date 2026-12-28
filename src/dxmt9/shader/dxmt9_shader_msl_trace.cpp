// @formal-binding: domain=shader lean=Dxmt9MslValidator.MslValidator
#include "dxmt9_shader_msl_trace.hpp"

#include "dxmt9_shader_ssa_internal.hpp"
#include "dxmt9_vs_const_banks.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <bit>
#include <sstream>
#include <utility>
#include <variant>
#include <vector>

namespace dxmt9::ir {
namespace {

using ::dxmt9::util::Overloaded;

void appendOptU32(std::ostringstream& os, u32 v) {
  if (v != kInvalidId) {
    os << v;
  } else {
    os << '-';
  }
}

void appendOptVal(std::ostringstream& os, std::optional<ValueId> v) {
  if (v.has_value() && v->valid()) {
    os << v->id;
  } else {
    os << '-';
  }
}

// Mirrors `Dxmt9AirValidator` pixel input kindTag numbering (`0..8`) for trace parity.
u32 computeInputKindTag(const IrModule& mod, const InputDecl& in, bool postAbi) {
  if (mod.stage == d3d9bc::D3DShaderStage::Vertex) {
    return 0u;
  }
  if (in.semantic == InputSemantic::VPos) return 1u;
  if (in.semantic == InputSemantic::VFace) return 2u;
  if (in.semantic == InputSemantic::PointCoord) return 3u;
  if (!postAbi || !mod.abiContract.has_value()) {
    return 0u;
  }
  const auto& abi = *mod.abiContract;
  if (mod.major >= 3u) {
    if (in.usage > shaders::kMaxD3dDeclUsage) return 6u;
    const auto resolved = shaders::resolveSm3VaryingSlot(abi.vsOutLayout, static_cast<u8>(in.usage),
                                                         static_cast<u8>(in.usageIndex));
    switch (resolved.kind) {
      case shaders::ResolvedVaryingKind::SystemPosition:
        return 1u;
      case shaders::ResolvedVaryingKind::SystemPointSize:
        return abi.vsOutLayout.pointSize ? 5u : 7u;
      case shaders::ResolvedVaryingKind::LocnScalarF32:
        return 5u;
      case shaders::ResolvedVaryingKind::LocnFloat4:
        return 4u;
      case shaders::ResolvedVaryingKind::FallbackOne:
        return 7u;
      case shaders::ResolvedVaryingKind::FallbackZero:
        return 6u;
      case shaders::ResolvedVaryingKind::FallbackTexDefault:
        return 8u;
    }
  }
  switch (in.semantic) {
    case InputSemantic::Fog:
      return abi.vsOutLayout.fogFactor ? 5u : 7u;
    case InputSemantic::PointSize:
      return abi.vsOutLayout.pointSize ? 5u : 7u;
    case InputSemantic::Texcoord:
      return (in.registerIndex < shaders::kMaxVsOutTexcoords &&
              (abi.vsOutLayout.texcoordMask & (1u << in.registerIndex)) != 0u)
                 ? 4u
                 : 8u;
    case InputSemantic::Color:
      if (in.registerIndex == 0u) return abi.vsOutLayout.color ? 4u : 7u;
      if (in.registerIndex == 1u) return abi.vsOutLayout.secondaryColor ? 4u : 6u;
      if (in.registerIndex == 3u) return abi.vsOutLayout.fogFactor ? 5u : 6u;
      return 6u;
    case InputSemantic::Other:
      return (in.registerIndex < shaders::kMaxVsOutTexcoords &&
              (abi.vsOutLayout.texcoordMask & (1u << in.registerIndex)) != 0u)
                 ? 4u
                 : 8u;
    default:
      return 6u;
  }
}

void appendOptWitnessBody(std::ostringstream& os, const std::vector<u32>& postToPreBlock,
                          const std::vector<u32>& postToPreVal, const std::vector<u8>& demandedPost,
                          const std::vector<std::vector<u32>>& domPre) {
  os << "POST_TO_PRE_BLOCK " << postToPreBlock.size();
  for (u32 b : postToPreBlock) {
    os << ' ' << b;
  }
  os << '\n';

  os << "POST_TO_PRE_VAL " << postToPreVal.size();
  for (u32 v : postToPreVal) {
    os << ' ';
    appendOptU32(os, v);
  }
  os << '\n';

  os << "DEMANDED_POST " << demandedPost.size();
  for (u8 m : demandedPost) {
    os << ' ' << static_cast<u32>(m);
  }
  os << '\n';

  os << "DOM_PRE " << domPre.size() << '\n';
  for (size_t b = 0u; b < domPre.size(); ++b) {
    os << "DOM " << b << ' ' << domPre[b].size();
    for (u32 d : domPre[b]) {
      os << ' ' << d;
    }
    os << '\n';
  }
}

}  // namespace

void serializeIrModuleToTrace(std::ostringstream& os, const IrModule& mod, bool postAbi) {
  const bool isVs = mod.stage == d3d9bc::D3DShaderStage::Vertex;
  const u32 maxConstIdx = isVs ? (core::kMaxVertexConstants - 1u) : (core::kMaxPixelConstants - 1u);
  const bool hasAbi = postAbi && mod.abiContract.has_value();
  const bool useDirectBanks =
      hasAbi && (isVs ? mod.abiContract->usesVsBankedFloat : mod.abiContract->usesPsBankedFloat);
  const bool useCompactInt = hasAbi && mod.abiContract->usesCompactIntConsts;
  const bool isRawBufferPull =
      hasAbi && isVs && mod.abiContract->vertexFetchMode == VertexFetchMode::RawBufferPull;
  const u32 vertexDefaultStride = hasAbi ? mod.abiContract->vertexDefaultStride : 0u;
  const u32 outFieldCount = static_cast<u32>(mod.outputs.size());

  os << "CFG " << (isVs ? 1u : 0u) << ' ' << mod.major << ' ' << mod.minor << ' ' << maxConstIdx
     << ' ' << (mod.hasRuntimeConstWrites ? 1u : 0u) << ' ' << (useDirectBanks ? 1u : 0u) << ' '
     << (useCompactInt ? 1u : 0u) << ' ' << (isRawBufferPull ? 1u : 0u) << ' '
     << vertexDefaultStride << ' ' << outFieldCount << " - -\n";

  os << "SCRATCH_COUNTS " << mod.scratches.size();
  for (const auto& sc : mod.scratches) {
    os << ' ' << sc.count;
  }
  os << '\n';

  if (hasAbi) {
    os << "STREAM_STRIDES 16";
    for (u32 s : mod.abiContract->vertexStreamStrides) {
      os << ' ' << s;
    }
    os << '\n';
  } else {
    os << "STREAM_STRIDES 0\n";
  }

  for (const auto& [regIdx, vals] : mod.defFloats) {
    os << "DEF_FLOAT " << regIdx << ' ' << std::bit_cast<u32>(vals[0]) << ' '
       << std::bit_cast<u32>(vals[1]) << ' ' << std::bit_cast<u32>(vals[2]) << ' '
       << std::bit_cast<u32>(vals[3]) << '\n';
  }

  for (const auto& in : mod.inputs) {
    const u32 kindTag = computeInputKindTag(mod, in, postAbi);
    os << "INPUT " << in.id.id << ' ' << in.registerIndex << ' ' << static_cast<u32>(in.type.scalar)
       << ' ' << static_cast<u32>(in.type.lanes) << ' ' << kindTag << ' ';
    if (isVs && hasAbi && mod.abiContract->vertexFetchMode == VertexFetchMode::StageIn &&
        in.registerIndex < mod.abiContract->vertexInputs.size() &&
        mod.abiContract->vertexInputs[in.registerIndex].valid) {
      os << static_cast<u32>(mod.abiContract->vertexInputs[in.registerIndex].d3dType);
    } else {
      os << '-';
    }
    os << '\n';
  }

  for (size_t i = 0u; i < mod.outputs.size(); ++i) {
    const auto& out = mod.outputs[i];
    ScalarType s = out.type.scalar;
    if (!isVs && hasAbi && out.semantic == OutputSemantic::Color && out.registerIndex < 4u &&
        ((mod.abiContract->halfColorOutputMask & (1u << out.registerIndex)) != 0u)) {
      s = ScalarType::Float16;
    }
    os << "OUTPUT " << out.id.id << ' ' << static_cast<u32>(s) << ' '
       << static_cast<u32>(out.type.lanes) << ' ' << i << ' '
       << outputSemanticTraceTag(out.semantic) << ' ' << outputSemanticTraceIndex(isVs, out)
       << '\n';
  }

  for (const auto& sd : mod.samplers) {
    const bool isDepth = !isVs && hasAbi && sd.index < 16u &&
                         ((mod.abiContract->sampledDepthUsedMask & (1u << sd.index)) != 0u);
    const bool isShadow = !isVs && hasAbi && sd.index < 16u &&
                          ((mod.abiContract->shadowCompareUsedMask & (1u << sd.index)) != 0u) &&
                          sd.textureType == core::TextureType::TwoD;
    const bool isHalf = !isVs && hasAbi && !isDepth && sd.index < 16u &&
                        ((mod.abiContract->fetch4SamplerMask & (1u << sd.index)) == 0u) &&
                        ((mod.abiContract->halfSampleSafeMask & (1u << sd.index)) != 0u);
    const i32 fused = hasAbi ? mod.abiContract->findFusedTileInputIndex(sd.index) : -1;
    os << "SAMPLER " << sd.index << ' ' << static_cast<u32>(sd.textureType) << ' '
       << (isDepth ? 1u : 0u) << ' ' << (isShadow ? 1u : 0u) << ' ' << (isHalf ? 1u : 0u) << ' ';
    if (fused >= 0 && static_cast<size_t>(fused) < mod.abiContract->fusedTileLogicalSlots.size()) {
      os << static_cast<u32>(mod.abiContract->fusedTileLogicalSlots[static_cast<size_t>(fused)]);
    } else {
      os << '-';
    }
    os << '\n';
  }

  for (size_t idx = 0u; idx < mod.instructions.size(); ++idx) {
    const auto& inst = mod.instructions[idx];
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
              appendOptVal(os, x.relAddr);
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
              appendOptVal(os, x.biasOrLod);
              os << ' ';
              appendOptVal(os, x.ddx);
              os << ' ';
              appendOptVal(os, x.ddy);
              os << ' ' << (x.projected ? 1u : 0u) << ' ' << (x.flip2D ? 1u : 0u);
              if (x.allowPs1StageProjection || x.ps1BumpDelta.has_value()) {
                os << ' ' << (x.allowPs1StageProjection ? 1u : 0u) << ' ';
                appendOptVal(os, x.ps1BumpDelta);
              }
            },
            [&](const Discard& x) {
              os << "DISC ";
              appendOptVal(os, x.condition);
            },
            [&](const StoreOutput& x) { os << "STORE_OUT " << x.output.id << ' ' << x.value.id; },
            [&](const LoadRuntimeUniform& x) {
              os << "LOAD_RU " << static_cast<u32>(x.source) << ' ' << static_cast<u32>(x.field)
                 << ' ' << x.index;
            },
            [&](const LoadFunctionConstant& x) { os << "LOAD_FC " << static_cast<u32>(x.id); },
            [&](const LoadVertexStream& x) {
              os << "LOAD_VS " << static_cast<u32>(x.stream) << ' ' << x.offsetBytes << ' '
                 << static_cast<u32>(x.d3dType) << ' ' << x.staticStride << ' ' << x.input.id;
            },
            [&](const Phi& x) {
              os << "PHI " << x.incoming.size();
              for (const auto& [pred, val] : x.incoming) {
                os << ' ' << pred.id << ' ' << val.id;
              }
            },
        },
        inst.payload);
    os << '\n';
  }

  for (const auto& bb : mod.blocks) {
    os << "BLOCK " << bb.id.id << ' ' << bb.instIndices.size();
    for (u32 idx : bb.instIndices) {
      os << ' ' << idx;
    }
    std::visit(Overloaded{
                   [&](const Return&) { os << " TERM_RET"; },
                   [&](const Branch& br) { os << " TERM_BR " << br.target.id; },
                   [&](const CondBranch& cbr) {
                     os << " TERM_CBR " << cbr.cond.id << ' ' << cbr.thenBlock.id << ' '
                        << cbr.elseBlock.id;
                   },
               },
               bb.terminator);
    os << '\n';
  }
  os << "END_IR\n";
}

std::vector<std::vector<u32>> computeIrDominators(const IrModule& mod) {
  const detail::CfgAnalysis cfg = detail::analyzeCfg(mod);
  const size_t n = mod.blocks.size();
  std::vector<std::vector<u32>> doms(n);
  for (size_t b = 0u; b < n; ++b) {
    if (b == 0u) {
      doms[b] = {0u};
      continue;
    }
    if (!cfg.reachable[b]) {
      continue;
    }
    for (u32 d = 0u; d < n; ++d) {
      if (cfg.dominates(d, static_cast<u32>(b))) {
        doms[b].push_back(d);
      }
    }
    if (doms[b].empty()) {
      doms[b].push_back(static_cast<u32>(b));
    }
  }
  return doms;
}

std::string serializeOptTraceV1(bool fastMath, const IrModule& preIr, const IrModule& postIr,
                                const std::vector<u32>& postToPreBlock,
                                const std::vector<u32>& postToPreVal,
                                const std::vector<u8>& demandedPost,
                                const std::vector<std::vector<u32>>& domPre,
                                const IrModule* preSplitIr,
                                const std::vector<u8>* demandedPreSplit,
                                const std::vector<SplitCondStep>* splitSteps) {
  std::ostringstream os;
  const bool postAbi = preIr.abiContract.has_value();
  os << "OPT_TRACE_V1\n";
  os << "MODE " << (fastMath ? "fastMath" : "strict") << '\n';
  os << "PRE_IR\n";
  serializeIrModuleToTrace(os, preIr, postAbi);
  os << "POST_IR\n";
  serializeIrModuleToTrace(os, postIr, postAbi);
  os << "OPT_WITNESS\n";
  appendOptWitnessBody(os, postToPreBlock, postToPreVal, demandedPost, domPre);
  if (preSplitIr != nullptr && splitSteps != nullptr && !splitSteps->empty()) {
    os << "PRE_SPLIT_IR\n";
    serializeIrModuleToTrace(os, *preSplitIr, postAbi);
    if (demandedPreSplit != nullptr) {
      os << "DEMANDED_PRE_SPLIT " << demandedPreSplit->size();
      for (u8 m : *demandedPreSplit) {
        os << ' ' << static_cast<u32>(m);
      }
      os << '\n';
    }
    os << "SPLIT_STEPS " << splitSteps->size() << '\n';
    for (const auto& step : *splitSteps) {
      os << "SPLIT_STEP " << step.condBb << ' ' << step.thenBb << ' ' << step.cutPos << '\n';
    }
  }
  os << "END_OPT_WITNESS\n";
  return os.str();
}

std::string serializeAbiTraceV1(
    bool fastMath, const AbiInputSnapshot& cfg, const AbiContractSnapshot& abi,
    const IrModule& preIr, const IrModule& midIr, const IrModule& postIr,
    const std::vector<u32>& midToPreVal, const std::vector<u32>& midToPreBlock,
    const std::vector<u32>& optPostToMidBlock, const std::vector<u32>& optPostToMidVal,
    const std::vector<u8>& optDemandedPost, const std::vector<std::vector<u32>>& optDomMid) {
  std::ostringstream os;
  os << "ABI_TRACE_V1\n";
  os << "MODE " << (fastMath ? "fastMath" : "strict") << '\n';
  os << "ABI_INPUT " << (cfg.isVs ? 1u : 0u) << ' ' << cfg.major << ' '
     << (cfg.isRawBufferPull ? 1u : 0u) << ' ' << (cfg.useDirectBanks ? 1u : 0u) << ' '
     << (cfg.useCompactInt ? 1u : 0u) << ' ' << (cfg.useFunctionConstants ? 1u : 0u) << ' '
     << cfg.forceWhiteSamplerMask << ' ' << cfg.boundTextureMask << ' ' << cfg.sampledDepthMask
     << ' ' << cfg.shadowCompareMask << ' ' << cfg.halfSampleSafeMask << ' '
     << cfg.fetch4SamplerMask << ' ' << cfg.x8AlphaOneMask << ' ' << cfg.floatRtOneFillPacked << ' '
     << (cfg.flipSample2D ? 1u : 0u) << ' ' << (cfg.samplerLodBias ? 1u : 0u) << ' '
     << cfg.fusedTileInputCount << ' ' << (cfg.flipY ? 1u : 0u) << ' '
     << (cfg.halfPixelFixup ? 1u : 0u) << ' ' << cfg.clipPlaneMask << ' '
     << (cfg.clampPointSize ? 1u : 0u) << ' ' << (cfg.alphaTestActive ? 1u : 0u) << ' '
     << (cfg.fogActive ? 1u : 0u) << ' ' << cfg.fogMode << ' ' << cfg.colorOutputCount << ' '
     << cfg.halfColorOutputMask << ' ' << (cfg.writesDepth ? 1u : 0u) << ' '
     << (cfg.multisampleMaskActive ? 1u : 0u) << ' ' << (cfg.hasPointCoordInput ? 1u : 0u) << ' '
     << static_cast<u32>(cfg.ditherTargetPacked) << '\n';
  os << "ABI_INPUT_TILES " << cfg.fusedTilePairs.size();
  for (const auto& [smp, slot] : cfg.fusedTilePairs) {
    os << ' ' << smp << ' ' << slot;
  }
  os << '\n';
  os << "ABI_CONTRACT " << abi.usedSamplerMask << ' ' << abi.sampledDepthUsedMask << ' '
     << abi.shadowCompareUsedMask << ' ' << abi.fetch4SamplerMask << ' ' << abi.halfSampleSafeMask
     << ' ' << abi.usedVsBankMask << ' ' << abi.usedPsBankMask << ' '
     << (abi.usesFsVolatile ? 1u : 0u) << ' ' << (abi.usesDrawVolatile ? 1u : 0u) << ' '
     << (abi.usesSamplerLodBias ? 1u : 0u) << ' ' << (abi.useFunctionConstants ? 1u : 0u) << ' '
     << (abi.writesDepth ? 1u : 0u) << ' ' << (abi.multisampleMaskActive ? 1u : 0u) << ' '
     << abi.colorOutputCount << ' ' << abi.halfColorOutputMask << '\n';
  os << "PRE_ABI_IR\n";
  serializeIrModuleToTrace(os, preIr, false);
  os << "MID_ABI_IR\n";
  serializeIrModuleToTrace(os, midIr, true);
  os << "POST_ABI_IR\n";
  serializeIrModuleToTrace(os, postIr, true);
  os << "ABI_WITNESS\n";
  os << "MID_TO_PRE_VAL " << midToPreVal.size();
  for (u32 v : midToPreVal) {
    os << ' ';
    appendOptU32(os, v);
  }
  os << '\n';
  os << "MID_TO_PRE_BLOCK " << midToPreBlock.size();
  for (u32 b : midToPreBlock) {
    os << ' ';
    appendOptU32(os, b);
  }
  os << '\n';
  os << "END_ABI_WITNESS\n";
  os << "OPT_WITNESS\n";
  appendOptWitnessBody(os, optPostToMidBlock, optPostToMidVal, optDemandedPost, optDomMid);
  os << "END_OPT_WITNESS\n";
  return os.str();
}

std::string serializeMslTraceV1(const IrModule& ir, const MslTraceCollector& collector) {
  std::ostringstream os;
  os << "MSL_TRACE_V1\n";
  os << "MODE " << (collector.fastMath ? "fastMath" : "strict") << '\n';
  os << "IR\n";
  serializeIrModuleToTrace(os, ir, true);
  os << "MSL_ABI " << (collector.isVs ? 1u : 0u) << ' ' << collector.colorOutputCount << ' '
     << collector.halfColorOutputMask << ' ' << (collector.writesDepth ? 1u : 0u) << ' '
     << (collector.multisampleMaskActive ? 1u : 0u) << ' ' << (collector.hasPointCoord ? 1u : 0u)
     << ' ' << (collector.hasVFace ? 1u : 0u) << ' ' << (collector.useFunctionConstants ? 1u : 0u)
     << ' ' << (collector.usesDirectBanks ? 1u : 0u) << ' ' << (collector.usesCompactInt ? 1u : 0u)
     << '\n';
  for (const auto& ln : collector.paramLines) {
    os << ln << '\n';
  }
  for (const auto& f : collector.outFields) {
    os << "OUT_FIELD " << f.idx << ' ' << static_cast<u32>(f.scalar) << ' '
       << static_cast<u32>(f.lanes) << '\n';
  }
  os << "PREDECL " << collector.predeclared.size();
  for (u32 id : collector.predeclared) {
    os << ' ' << id;
  }
  os << '\n';
  os << "END_MSL_ABI\n";
  os << "MSL_BODY " << collector.topStmtCount << '\n';
  for (const auto& ln : collector.bodyLines) {
    os << ln << '\n';
  }
  os << "END_MSL_BODY\n";
  return os.str();
}

}  // namespace dxmt9::ir
