#pragma once

// Pure C++20 trace structures and serializers for certified translation validation
// of `optimizeSsaIr` (`OPT_TRACE_V1`), `lowerRuntimeAbi` (`ABI_TRACE_V1`), and
// `tryEmitRuntimeMsl` (`MSL_TRACE_V1`). Zero Metal or Objective-C++ dependencies.

#include "dxmt9_shader_ssa_ir.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dxmt9::ir {

struct OptTranslationTrace {
  std::string optTraceV1Text;
  bool fastMath = true;
};

struct AbiTranslationTrace {
  std::string abiTraceV1Text;
  bool fastMath = true;
};

struct MslTranslationTrace {
  std::string mslTraceV1Text;
  bool fastMath = true;
};

struct MslEmitWithTraceResult {
  std::string mslSource;
  MslTranslationTrace trace;
};

// Internal trace collector types (populated only when non-null).
struct AbiInputSnapshot {
  bool isVs = false;
  u32 major = 0u;
  bool isRawBufferPull = false;
  bool useDirectBanks = false;
  bool useCompactInt = false;
  bool useFunctionConstants = false;
  u32 forceWhiteSamplerMask = 0u;
  u32 boundTextureMask = 0u;
  u32 sampledDepthMask = 0u;
  u32 shadowCompareMask = 0u;
  u32 halfSampleSafeMask = 0u;
  u32 fetch4SamplerMask = 0u;
  u32 x8AlphaOneMask = 0u;
  u64 floatRtOneFillPacked = 0u;
  bool flipSample2D = false;
  bool samplerLodBias = false;
  u32 fusedTileInputCount = 0u;
  std::vector<std::pair<u32, u32>> fusedTilePairs;
  bool flipY = false;
  bool halfPixelFixup = false;
  u32 clipPlaneMask = 0u;
  bool clampPointSize = false;
  bool alphaTestActive = false;
  bool fogActive = false;
  u32 fogMode = 0u;
  u32 colorOutputCount = 0u;
  u32 halfColorOutputMask = 0u;
  bool writesDepth = false;
  bool multisampleMaskActive = false;
  bool hasPointCoordInput = false;
  u8 ditherTargetPacked = 0u;
};

struct AbiContractSnapshot {
  u32 usedSamplerMask = 0u;
  u32 sampledDepthUsedMask = 0u;
  u32 shadowCompareUsedMask = 0u;
  u32 fetch4SamplerMask = 0u;
  u32 halfSampleSafeMask = 0u;
  u32 usedVsBankMask = 0u;
  u32 usedPsBankMask = 0u;
  bool usesFsVolatile = false;
  bool usesDrawVolatile = false;
  bool usesSamplerLodBias = false;
  bool useFunctionConstants = false;
  bool writesDepth = false;
  bool multisampleMaskActive = false;
  u32 colorOutputCount = 0u;
  u32 halfColorOutputMask = 0u;
};

struct MslTraceBufRole {
  static constexpr u32 kVsConsts = 0u;
  static constexpr u32 kVsIntConsts = 1u;
  static constexpr u32 kVsBank = 2u;
  static constexpr u32 kRawStream = 3u;
  static constexpr u32 kFfpVs = 4u;
  static constexpr u32 kDrawVolatile = 5u;
  static constexpr u32 kPsConsts = 6u;
  static constexpr u32 kPsIntConsts = 7u;
  static constexpr u32 kPsBank = 8u;
  static constexpr u32 kFfpPs = 9u;
  static constexpr u32 kSamplerLodBias = 10u;
  static constexpr u32 kFsVolatile = 11u;
};

struct MslTraceParamLine {
  std::string line;
};

struct MslTraceOutField {
  u32 idx = 0u;
  ScalarType scalar = ScalarType::Void;
  u8 lanes = 0u;
};

struct MslTraceCollector {
  bool fastMath = true;
  bool isVs = false;
  u32 colorOutputCount = 0u;
  u32 halfColorOutputMask = 0u;
  bool writesDepth = false;
  bool multisampleMaskActive = false;
  bool hasPointCoord = false;
  bool hasVFace = false;
  bool useFunctionConstants = false;
  bool usesDirectBanks = false;
  bool usesCompactInt = false;
  std::vector<std::string> paramLines;
  std::vector<MslTraceOutField> outFields;
  std::vector<u32> predeclared;
  std::vector<std::string> bodyLines;
  u32 topStmtCount = 0u;
};

// Serializes an `IrModule` in the exact `CFG ... END_IR` format consumed by
// `Dxmt9AirValidator.parseIrModuleLines`.
void serializeIrModuleToTrace(std::ostringstream& os, const IrModule& mod, bool postAbi);

// Computes dominator lists (`domPre[b]`) for all blocks of `mod`.
std::vector<std::vector<u32>> computeIrDominators(const IrModule& mod);

struct SplitCondStep {
  u32 condBb = 0u;
  u32 thenBb = 0u;
  u32 cutPos = 0u;
};

// Serializes `OPT_TRACE_V1`.
std::string serializeOptTraceV1(bool fastMath, const IrModule& preIr, const IrModule& postIr,
                                const std::vector<u32>& postToPreBlock,
                                const std::vector<u32>& postToPreVal,
                                const std::vector<u8>& demandedPost,
                                const std::vector<std::vector<u32>>& domPre,
                                const IrModule* preSplitIr = nullptr,
                                const std::vector<u8>* demandedPreSplit = nullptr,
                                const std::vector<SplitCondStep>* splitSteps = nullptr);

// Serializes `ABI_TRACE_V1`.
std::string serializeAbiTraceV1(
    bool fastMath, const AbiInputSnapshot& cfg, const AbiContractSnapshot& abi,
    const IrModule& preIr, const IrModule& midIr, const IrModule& postIr,
    const std::vector<u32>& midToPreVal, const std::vector<u32>& midToPreBlock,
    const std::vector<u32>& optPostToMidBlock, const std::vector<u32>& optPostToMidVal,
    const std::vector<u8>& optDemandedPost, const std::vector<std::vector<u32>>& optDomMid);

// Serializes `MSL_TRACE_V1`.
std::string serializeMslTraceV1(const IrModule& ir, const MslTraceCollector& collector);

// Runs `optimizeSsaIr` with optional trace origin tracking (`originPreId`).
// Exposed internally for `dxmt9_shader_runtime_abi.cpp`.
IrOptStats optimizeSsaIrTracked(IrModule& mod, const IrOptOptions& opts,
                                std::vector<u32>* originPreId, std::vector<u32>* outBlockToPre);

// Public trace-producing companion to `optimizeSsaIr` (zero overhead on default path).
IrOptStats optimizeSsaIrWithTrace(IrModule& mod, OptTranslationTrace& outTrace,
                                  const IrOptOptions& opts = {}, bool fastMath = true);

}  // namespace dxmt9::ir
