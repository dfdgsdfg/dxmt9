#pragma once

// Pure C++20 runtime Metal Shading Language backend over post-ABI `IrModule`.
// Zero Objective-C++ or Metal framework dependencies.

#include "shader/runtime_abi/dxmt9_shader_msl_trace.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"

#include <cstdint>
#include <expected>
#include <string>

namespace dxmt9::ir {

// Bit-classified, locale-independent float literal formatting for MSL.
std::string formatMslFloatLiteralBits(std::uint32_t bits);

// Emits standalone runtime MSL source (`dxmt9_vs` / `dxmt9_fs`) from a verified
// post-ABI `IrModule` (`mod.abiContract` required).
std::expected<std::string, std::string> tryEmitRuntimeMsl(const IrModule& mod);

// Zero-overhead companion emitting `MSL_TRACE_V1` for `dxmt9-shader-msl-validator`.
std::expected<MslEmitWithTraceResult, std::string> tryEmitRuntimeMslWithTrace(const IrModule& mod,
                                                                              bool fastMath = true);

}  // namespace dxmt9::ir
