#pragma once

// Fixed-Function Pipeline (FFP) Vertex & Pixel lowering directly into typed
// SSA IR (`dxmt9::ir::IrModule`) with full `IrAbiContract`, ready for
// `optimizeSsaIr()` and `emitSsaIrToMetallib()` (clean-room Direct AIR).
//
// Pure C++23 value transform: zero Metal, Objective-C++, or Wine dependencies.

#include "shader/abi/dxmt9_shader_source_context.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"

#include <optional>

namespace dxmt9::ir {

// Lowers a Fixed-Function Pixel Pipeline key + draw context into an ABI-lowered
// SSA IR module matching `ffp::makeFfpPixelSource` semantics. Returns nullopt
// when an MSL-only debug override is active and `allowDebugOverrides` is false.
std::optional<IrModule> lowerFfpPixelToSsaIr(const core::FfpPixelKey& key,
                                             const drawshader::ShaderSourceContext& context,
                                             bool allowDebugOverrides = false);

// Lowers a Fixed-Function Vertex Pipeline key + draw context into an ABI-lowered
// SSA IR module matching `ffp::makeFfpVertexSource` semantics. Returns nullopt
// when no valid vertex layout is present (fallback fullscreen triangle) or an
// MSL-only debug override is active (unless `allowDebugOverrides` is true for
// non-fullscreen overrides).
std::optional<IrModule> lowerFfpVertexToSsaIr(const core::FfpVertexKey& key,
                                              const drawshader::ShaderSourceContext& context,
                                              bool allowDebugOverrides = false);

}  // namespace dxmt9::ir
