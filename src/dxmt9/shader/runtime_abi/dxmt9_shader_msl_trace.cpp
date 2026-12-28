// @formal-binding: domain=shader lean=Dxmt9MslValidator.MslValidator
#include "shader/runtime_abi/dxmt9_shader_msl_trace.hpp"

#include <sstream>

namespace dxmt9::ir {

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
    detail::appendOptU32(os, v);
  }
  os << '\n';
  os << "MID_TO_PRE_BLOCK " << midToPreBlock.size();
  for (u32 b : midToPreBlock) {
    os << ' ';
    detail::appendOptU32(os, b);
  }
  os << '\n';
  os << "END_ABI_WITNESS\n";
  os << "OPT_WITNESS\n";
  detail::appendOptWitnessBody(os, optPostToMidBlock, optPostToMidVal, optDemandedPost, optDomMid);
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
