#pragma once

// Pure C++20 IR-layer trace structures and serializers for certified translation
// validation of `optimizeSsaIr` (`OPT_TRACE_V1`) and shared IR trace emission
// (`CFG ... END_IR`). Zero Runtime-ABI, MSL, Metal, or Objective-C++ dependencies.

#include "shader/ir/dxmt9_shader_ssa_ir.hpp"

#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

namespace dxmt9::ir {

struct OptTranslationTrace {
  std::string optTraceV1Text;
  bool fastMath = true;
};

struct SplitCondStep {
  u32 condBb = 0u;
  u32 thenBb = 0u;
  u32 cutPos = 0u;
};

namespace detail {
void appendOptU32(std::ostringstream& os, u32 v);
void appendOptWitnessBody(std::ostringstream& os, const std::vector<u32>& postToPreBlock,
                          const std::vector<u32>& postToPreVal, const std::vector<u8>& demandedPost,
                          const std::vector<std::vector<u32>>& domPre);
}  // namespace detail

// Serializes an `IrModule` in the exact `CFG ... END_IR` format consumed by
// `Dxmt9AirValidator.parseIrModuleLines`.
void serializeIrModuleToTrace(std::ostringstream& os, const IrModule& mod, bool postAbi);

// Computes dominator lists (`domPre[b]`) for all blocks of `mod`.
std::vector<std::vector<u32>> computeIrDominators(const IrModule& mod);

// Serializes `OPT_TRACE_V1`.
std::string serializeOptTraceV1(bool fastMath, const IrModule& preIr, const IrModule& postIr,
                                const std::vector<u32>& postToPreBlock,
                                const std::vector<u32>& postToPreVal,
                                const std::vector<u8>& demandedPost,
                                const std::vector<std::vector<u32>>& domPre,
                                const IrModule* preSplitIr = nullptr,
                                const std::vector<u8>* demandedPreSplit = nullptr,
                                const std::vector<SplitCondStep>* splitSteps = nullptr);

// Runs `optimizeSsaIr` with optional trace origin tracking (`originPreId`).
// Exposed internally for `dxmt9_shader_runtime_abi.cpp`.
IrOptStats optimizeSsaIrTracked(IrModule& mod, const IrOptOptions& opts,
                                std::vector<u32>* originPreId, std::vector<u32>* outBlockToPre);

// Public trace-producing companion to `optimizeSsaIr` (zero overhead on default path).
IrOptStats optimizeSsaIrWithTrace(IrModule& mod, OptTranslationTrace& outTrace,
                                  const IrOptOptions& opts = {}, bool fastMath = true);

}  // namespace dxmt9::ir
