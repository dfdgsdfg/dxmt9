#pragma once

// Internal interface between dxmt9_shader_decoder.cpp (D3D9 bytecode parsing)
// and the unified shader IR pipeline (dxmt9_shader_translator.cpp / dxmt9_shader_ssa_ir.cpp).
// The public translator API stays in dxmt9_shader_translator.hpp; this header
// is intentionally scoped to the translator implementation files.
//
// All symbols here live in `dxmt9::translator::detail_`, mirroring the namespace
// the original monolithic dxmt9_shader_translator.cpp used. Function-name
// stability matters because the public test seam in
// dxmt9_shader_translator.hpp forwards into these helpers.

#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/abi/dxmt9_shader_source_context.hpp"
#include "shader/abi/dxmt9_ffp_vertex_layout.hpp"
#include "dxmt9/core.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>

namespace dxmt9::translator::detail_ {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using i32 = std::int32_t;

using ::dxmt9::d3d9bc::D3DDecodedInstruction;
using ::dxmt9::d3d9bc::D3DRegisterKind;
using ::dxmt9::d3d9bc::D3DRegisterRef;
using ::dxmt9::d3d9bc::D3DShaderStage;
using ::dxmt9::d3d9bc::ShaderIR;
using ShaderRef = ::dxmt9::core::ShaderRef;
using ShaderSourceContext = ::dxmt9::drawshader::ShaderSourceContext;
using VertexShaderInputLayout = ::dxmt9::ffp::VertexShaderInputLayout;

enum class DecoderRejectReason : u32 {
  Truncated,
  UnsupportedVersion,
  OobRegister,
  MissingEnd,
  InvalidOpcode,
  TempFloat16Unsupported,
  LabelUnsupported,
  DeclUsageUnsupported,
  DeclMethodUnsupported,
};

// --- Token-level decode primitives -----------------------------------------

std::array<u8, 4> decodeSwizzle(u32 token);
u32 decodeRegisterType(u32 token);
u32 decodeRegisterIndex(u32 token);
u32 decodeSourceModifier(u32 token);
u32 decodeDestModifier(u32 token);
u32 decodeWriteMask(u32 token);
bool tokenHasRelativeAddressing(u32 token);
std::expected<D3DRegisterKind, DecoderRejectReason> tryDecodeRegisterKind(
    u32 type, D3DShaderStage stage) noexcept;
std::expected<D3DRegisterRef, DecoderRejectReason> tryDecodeRegisterRef(
    u32 token, D3DShaderStage stage) noexcept;
D3DRegisterKind decodeRegisterKind(u32 type, D3DShaderStage stage) noexcept;
D3DRegisterRef decodeRegisterRef(u32 token, D3DShaderStage stage) noexcept;
u32 decodeLabelIndex(u32 token);

// --- Opcode classification --------------------------------------------------

std::string opcodeName(u32 opcode);
// The decoder hot path uses the no-throw probe because an absent fixed count
// is ordinary for SM2/3 instructions whose token carries the dynamic length.
std::optional<u32> fixedOperandCountIfKnown(u32 opcode) noexcept;
bool opcodeWritesFirstOperand(u32 opcode);
bool isConstantRegisterKind(D3DRegisterKind kind);
bool isTextureSampleOpcode(u32 opcode);
u32 matrixConstantRows(u32 opcode);
u32 textureSamplerIndex(const D3DDecodedInstruction& instruction, D3DShaderStage stage);

// --- Decoded analysis structures shared with the IR layer -------------------

struct ConstantUsage {
  bool mutableConstants = false;
  bool hasFloat = false;
  bool hasInt = false;
  bool hasBool = false;
  // Max written-to Temp register index (r0..r31) observed in the module.
  // The fragment emitter sizes `r[]` to `maxTempIndex + 1` so Apple's
  // MSL → AIR pass doesn't allocate the full 32-slot stack array (512 B)
  // per fragment when most SFIV shaders use r0..r1 only. The vertex
  // emitter retains the analysis but keeps its conservative 32-slot array.
  // Set to -1 when the shader writes no Temp register.
  std::int32_t maxTempIndex = -1;
  // Max written-to Output Color register index (oC0..oC3). Most apps
  // write oC0 only; some MRT shaders write oC0..oC3. Emitter sizes
  // `outColor[]` to `maxColorIndex + 1`. Set to -1 when the shader
  // writes no oC register.
  std::int32_t maxColorIndex = -1;
  // Set when any source operand reads a constant register through
  // relative addressing (`c[a0+N]`, `c[aL+N]`). The emitter forces
  // pointer aliasing to the full `vsConsts.vsFloatConst[]` buffer when
  // the shader does not write constants at runtime. Indexed reads
  // combined with DEF/DEFI/DEFB writes keep that alias and overlay the
  // hoisted DEF literals with a select at the relative read site; only a
  // runtime constant write (or an over-cap DEF count) still materializes
  // the full constant category into a mutable local array.
  bool hasIndexedFloat = false;
  bool hasIndexedInt = false;
  bool hasIndexedBool = false;
  // H226 — per-category write attribution. DEF/DEFI/DEFB are compile-time
  // literal declarations; any other opcode writing a constant register is a
  // runtime mutation. The emitter materializes the mutable local register
  // file only for categories with runtime writes or relative addressing;
  // DEF-only categories hoist the literals into immutable locals and read
  // the bound constant buffer in place, avoiding the per-invocation copy
  // loop and the stack spill it forces for large register files.
  bool floatDefWrite = false;
  bool intDefWrite = false;
  bool boolDefWrite = false;
  bool floatRuntimeWrite = false;
  bool intRuntimeWrite = false;
  bool boolRuntimeWrite = false;
  u32 floatCount = 0;
  u32 intCount = 0;
  u32 boolCount = 0;
};

// DCL-usage codes that the translator special-cases. Mirrored from
// dxmt9::ffp (canonical home in dxmt9_ffp_shaders.hpp) to keep the
// translator detail namespace self-contained.
constexpr u32 kD3DDeclUsagePosition = 0u;
constexpr u32 kD3DDeclUsageBlendWeight = 1u;
constexpr u32 kD3DDeclUsageBlendIndices = 2u;
constexpr u32 kD3DDeclUsageNormal = 3u;
constexpr u32 kD3DDeclUsagePSize = 4u;
constexpr u32 kD3DDeclUsageTexcoord = 5u;
constexpr u32 kD3DDeclUsageTangent = 6u;
constexpr u32 kD3DDeclUsageBinormal = 7u;
constexpr u32 kD3DDeclUsageTessFactor = 8u;
constexpr u32 kD3DDeclUsagePositionT = 9u;
constexpr u32 kD3DDeclUsageColor = 10u;
constexpr u32 kD3DDeclUsageFog = 11u;
constexpr u32 kD3DDeclUsageDepth = 12u;
constexpr u32 kD3DDeclUsageSample = 13u;

// --- Module-level analysis passes ------------------------------------------

std::optional<VertexShaderInputLayout> decodeVertexShaderInputLayout(
    const ShaderIR& module, const ShaderSourceContext& context);
std::array<bool, ::dxmt9::core::kMaxSamplers> collectPixelSamplerUsage(
    const ShaderIR& module, const ShaderSourceContext& context);
void noteConstantUsage(ConstantUsage& usage, D3DRegisterKind kind, u32 index);
ConstantUsage collectConstantUsage(const ShaderIR& module);

// --- Top-level decoder entry point -----------------------------------------

// Parses a D3D9 vertex or pixel shader bytecode blob into the ShaderIR
// intermediate consumed by the Metal IR layer. `vertex==true` selects the
// vertex stage; `context` supplies clip-plane mask, sample count, and the
// vertex declaration used to compute the bytecode hash and stride.
ShaderIR translateD3DBytecodeToShaderIR(const ShaderRef& shader, bool vertex,
                                        const ShaderSourceContext& context);

}  // namespace dxmt9::translator::detail_
