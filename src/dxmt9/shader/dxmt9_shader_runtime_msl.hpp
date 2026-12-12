#pragma once

// Pure C++20 runtime Metal Shading Language backend over post-ABI `IrModule`.
// Zero Objective-C++ or Metal framework dependencies.

#include "dxmt9_shader_ssa_ir.hpp"

#include <cstdint>
#include <expected>
#include <string>

namespace dxmt9::ir {

struct RuntimeMslOptions {
  bool emitHalfPrecision = false;
};

// Bit-classified, locale-independent float literal formatting for MSL.
std::string formatMslFloatLiteralBits(std::uint32_t bits);

// Emits standalone runtime MSL source (`dxmt9_vs` / `dxmt9_fs`) from a verified
// post-ABI `IrModule` (`mod.abiContract` required).
std::expected<std::string, std::string> tryEmitRuntimeMsl(const IrModule& mod,
                                                          const RuntimeMslOptions& opts = {});

// Compatibility wrapper that throws std::runtime_error on invalid IR inputs.
std::string emitRuntimeMsl(const IrModule& mod, const RuntimeMslOptions& opts = {});

}  // namespace dxmt9::ir
