#pragma once

// Clean-room LGPL-2.1-or-later LLVM Bitcode v2 + `.metallib` emitter consuming
// `dxmt9::ir::IrModule`. Zero external LLVM, Metal, or Wine dependencies.

#include "shader/ir/dxmt9_shader_ssa_ir.hpp"

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

namespace dxmt9::air {

enum class AirAbiMode : std::uint8_t {
  Standalone = 0,     // vertexMain / fragmentMain, cConsts at VS=0 / FS=3
  RuntimeDirect = 1,  // dxmt9_vs / dxmt9_fs, cConsts at VS=0 / FS=0
};

struct AirEmitOptions {
  std::string entryName{};
  bool fastMath = true;
  AirAbiMode abiMode = AirAbiMode::Standalone;
};

struct AirEmitOutput {
  std::vector<std::uint8_t> metallibBytes;
  std::string entryName;
  std::uint64_t hash = 0;
  std::uint32_t narrowedInstructionCount = 0;
  std::uint32_t scalarConstLoadCount = 0;
  std::uint32_t fastRcpCount = 0;
};
using AirEmitResult = std::expected<AirEmitOutput, std::string>;

struct AirTranslationTrace {
  std::string traceV1Text;
};

struct AirEmitWithTraceOutput {
  AirEmitOutput emit;
  AirTranslationTrace trace;
};
using AirEmitWithTraceResult = std::expected<AirEmitWithTraceOutput, std::string>;

// Lowers a verified `dxmt9::ir::IrModule` into a standalone Apple Metal
// `.metallib` binary payload. Fails closed (`!result.has_value()`) if
// verification fails or any construct lies outside the supported AIR subset.
AirEmitResult emitSsaIrToMetallib(const ir::IrModule& mod, const AirEmitOptions& opts = {});

// Same lowering path, additionally capturing the pre-bitstream `TRACE_V1`
// certificate bundle for consumption by `dxmt9-shader-air-validator`.
AirEmitWithTraceResult emitSsaIrToMetallibWithTrace(const ir::IrModule& mod,
                                                    const AirEmitOptions& opts = {});

}  // namespace dxmt9::air
