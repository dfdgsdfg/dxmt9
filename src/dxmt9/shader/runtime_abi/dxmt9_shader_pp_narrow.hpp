#pragma once

// Pure C++20 runtime-ABI pass for certified `_pp` (`D3DSPDM_PARTIALPRECISION`)
// selective FP16 ALU cluster lowering (`PP_TRACE_V1`).
// Zero Metal, Objective-C++, or Wine dependencies.

#include "shader/ir/dxmt9_shader_ssa_ir.hpp"

#include <cstdint>
#include <string>

namespace dxmt9::ir {

struct PpTranslationTrace {
  std::string ppTraceV1Text;
  bool fastMath = true;
};

struct PpNarrowResult {
  u32 narrowedInsts = 0u;
  u32 insertedCasts = 0u;
  bool changed = false;
};

// Reads `DXMT9_PP_FP16` (default ON; `"0"`, `"false"`, `"off"`, `"no"` disable).
bool partialPrecisionFp16Enabled() noexcept;

// Performs certified `_pp` selective FP16 ALU cluster lowering on a verified,
// runtime-ABI-lowered `IrModule`. Matches `Dxmt9MslValidator.PpNarrowValidator`.
PpNarrowResult narrowPartialPrecisionFp16(IrModule& mod, bool enabled, bool fastMath,
                                          PpTranslationTrace* outTrace = nullptr);

}  // namespace dxmt9::ir
