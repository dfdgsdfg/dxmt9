#pragma once

// D3D9 shader bytecode token + opcode tables and decoded instruction IR used
// by dxmt9's SSA lowering, Direct AIR emitter, and MSL fallback translator.

#include "dxmt9/core.hpp"
#include "dxmt9/generated/dxmt9_api_constants.generated.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace dxmt9::d3d9bc {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

enum class D3DShaderStage : u32 { Vertex, Pixel };

enum class D3DRegisterKind : u32 {
  Temp,
  Input,
  ConstFloat,
  Address,
  RastOut,
  AttrOut,
  TexCoordOut,
  ConstInt,
  ColorOut,
  DepthOut,
  Sampler,
  ConstBool,
  Loop,
  MiscType,
  Predicate,
  Unknown,
};

struct D3DRegisterRef {
  D3DRegisterKind kind = D3DRegisterKind::Unknown;
  u32 index = 0;
  // D3D9 source operands that use relative addressing (`c[a0+N]`,
  // `c[aL+N]`) carry an extra token after the operand DWORD that
  // encodes the address-register source. 0 == no relative addressing.
  // The token is the raw bytecode word; consumers decode kind/index/
  // swizzle from it on demand.
  u32 relAddrToken = 0;
};

struct D3DDecodedInstruction {
  u32 opcode = 0;
  u32 controls = 0;
  bool predicated = false;
  bool coissue = false;
  std::vector<u32> operands;
  // Parallel to `operands`. Non-zero entries hold the rel-addr DWORD
  // that immediately followed the corresponding operand token in the
  // bytecode stream. Empty (or all-zero) when no operand has rel-addr.
  std::vector<u32> relAddrTokens;
  // Raw predicate source token (`p0.<swz>` with optional `D3DSPSM_NOT`) when
  // `predicated == true` and an explicit predicate operand was encoded in the
  // D3DBC stream. Zero when absent (e.g. synthetic fixtures).
  u32 predicateToken = 0;
};

struct ShaderIR {
  u64 hash = 0;
  bool usesTexture = false;
  D3DShaderStage stage = D3DShaderStage::Vertex;
  u32 major = 0;
  u32 minor = 0;
  std::array<::dxmt9::core::TextureType, ::dxmt9::core::kMaxSamplers> samplerTextureTypes{};
  std::vector<D3DDecodedInstruction> instructions;
};

// SM2/SM3 shader opcodes (D3DSIO_*). Only the opcode space reachable from
// D3D9 vertex/pixel shaders is listed.
inline constexpr u32 kD3DSIO_NOP = 0;
inline constexpr u32 kD3DSIO_MOV = 1;
inline constexpr u32 kD3DSIO_ADD = 2;
inline constexpr u32 kD3DSIO_SUB = 3;
inline constexpr u32 kD3DSIO_MAD = 4;
inline constexpr u32 kD3DSIO_MUL = 5;
inline constexpr u32 kD3DSIO_RCP = 6;
inline constexpr u32 kD3DSIO_RSQ = 7;
inline constexpr u32 kD3DSIO_DP3 = 8;
inline constexpr u32 kD3DSIO_DP4 = 9;
inline constexpr u32 kD3DSIO_MIN = 10;
inline constexpr u32 kD3DSIO_MAX = 11;
inline constexpr u32 kD3DSIO_SLT = 12;
inline constexpr u32 kD3DSIO_SGE = 13;
inline constexpr u32 kD3DSIO_EXP = 14;
inline constexpr u32 kD3DSIO_LOG = 15;
inline constexpr u32 kD3DSIO_LIT = 16;
inline constexpr u32 kD3DSIO_DST = 17;
inline constexpr u32 kD3DSIO_LRP = 18;
inline constexpr u32 kD3DSIO_FRC = 19;
inline constexpr u32 kD3DSIO_M4x4 = 20;
inline constexpr u32 kD3DSIO_M4x3 = 21;
inline constexpr u32 kD3DSIO_M3x4 = 22;
inline constexpr u32 kD3DSIO_M3x3 = 23;
inline constexpr u32 kD3DSIO_M3x2 = 24;
inline constexpr u32 kD3DSIO_CALL = 25;
inline constexpr u32 kD3DSIO_CALLNZ = 26;
inline constexpr u32 kD3DSIO_LOOP = 27;
inline constexpr u32 kD3DSIO_RET = 28;
inline constexpr u32 kD3DSIO_ENDLOOP = 29;
inline constexpr u32 kD3DSIO_LABEL = 30;
inline constexpr u32 kD3DSIO_DCL = 31;
inline constexpr u32 kD3DSIO_POW = 32;
inline constexpr u32 kD3DSIO_CRS = 33;
inline constexpr u32 kD3DSIO_SGN = 34;
inline constexpr u32 kD3DSIO_ABS = 35;
inline constexpr u32 kD3DSIO_NRM = 36;
inline constexpr u32 kD3DSIO_SINCOS = 37;
inline constexpr u32 kD3DSIO_REP = 38;
inline constexpr u32 kD3DSIO_ENDREP = 39;
inline constexpr u32 kD3DSIO_IF = 40;
inline constexpr u32 kD3DSIO_IFC = 41;
inline constexpr u32 kD3DSIO_ELSE = 42;
inline constexpr u32 kD3DSIO_ENDIF = 43;
inline constexpr u32 kD3DSIO_BREAK = 44;
inline constexpr u32 kD3DSIO_BREAKC = 45;
inline constexpr u32 kD3DSIO_MOVA = 46;
inline constexpr u32 kD3DSIO_DEFB = 47;
inline constexpr u32 kD3DSIO_DEFI = 48;
inline constexpr u32 kD3DSIO_TEXCOORD = 64;
inline constexpr u32 kD3DSIO_TEXKILL = 65;
inline constexpr u32 kD3DSIO_TEX = 66;
inline constexpr u32 kD3DSIO_TEXBEM = 67;
inline constexpr u32 kD3DSIO_TEXBEML = 68;
inline constexpr u32 kD3DSIO_TEXREG2AR = 69;
inline constexpr u32 kD3DSIO_TEXREG2GB = 70;
inline constexpr u32 kD3DSIO_TEXM3x2PAD = 71;
inline constexpr u32 kD3DSIO_TEXM3x2TEX = 72;
inline constexpr u32 kD3DSIO_TEXM3x3PAD = 73;
inline constexpr u32 kD3DSIO_TEXM3x3TEX = 74;
inline constexpr u32 kD3DSIO_TEXM3x3DIFF = 75;
inline constexpr u32 kD3DSIO_TEXM3x3SPEC = 76;
inline constexpr u32 kD3DSIO_TEXM3x3VSPEC = 77;
inline constexpr u32 kD3DSIO_EXPP = 78;
inline constexpr u32 kD3DSIO_LOGP = 79;
inline constexpr u32 kD3DSIO_CND = 80;
inline constexpr u32 kD3DSIO_DEF = 81;
inline constexpr u32 kD3DSIO_TEXREG2RGB = 82;
inline constexpr u32 kD3DSIO_TEXDP3TEX = 83;
inline constexpr u32 kD3DSIO_TEXM3x2DEPTH = 84;
inline constexpr u32 kD3DSIO_TEXDP3 = 85;
inline constexpr u32 kD3DSIO_TEXM3x3 = 86;
inline constexpr u32 kD3DSIO_TEXDEPTH = 87;
inline constexpr u32 kD3DSIO_CMP = 88;
inline constexpr u32 kD3DSIO_BEM = 89;
inline constexpr u32 kD3DSIO_DP2ADD = 90;
inline constexpr u32 kD3DSIO_DSX = 91;
inline constexpr u32 kD3DSIO_DSY = 92;
inline constexpr u32 kD3DSIO_TEXLDD = 93;
inline constexpr u32 kD3DSIO_SETP = 94;
inline constexpr u32 kD3DSIO_TEXLDL = 95;
inline constexpr u32 kD3DSIO_BREAKP = 96;

// D3DSIO_TEX instruction controls after token bits 16..23 have been
// normalized into D3DDecodedInstruction::controls.
inline constexpr u32 kD3DSI_TEXLD_PROJECT = 1u;
inline constexpr u32 kD3DSI_TEXLD_BIAS = 2u;

inline constexpr u32 kD3DSIO_PHASE = 0xfffdu;
inline constexpr u32 kD3DSIO_COMMENT = 0xfffeu;
inline constexpr u32 kD3DSIO_END = 0xffffu;

// Internal lowering markers inserted after bytecode decode. These are not
// D3D opcodes and never appear in the original token stream.
inline constexpr u32 kDXMT9_INTERNAL_CALL_BEGIN = 0xfff00001u;
inline constexpr u32 kDXMT9_INTERNAL_CALL_END = 0xfff00002u;
inline constexpr u32 kDXMT9_INTERNAL_CALL_RET = 0xfff00003u;

// Register type codes (D3DSPR_*).
inline constexpr u32 kD3DSPR_TEMP = 0;
inline constexpr u32 kD3DSPR_INPUT = 1;
inline constexpr u32 kD3DSPR_CONST = 2;
inline constexpr u32 kD3DSPR_ADDR = 3;
// D3D9 aliases register file 3 as D3DSPR_ADDR (a0) in vertex shaders and
// D3DSPR_TEXTURE (t0..t7) in pixel shaders (SM 1.x / SM 2.x).
inline constexpr u32 kD3DSPR_TEXTURE = kD3DSPR_ADDR;
inline constexpr u32 kD3DSPR_RASTOUT = 4;
inline constexpr u32 kD3DSPR_ATTROUT = 5;
inline constexpr u32 kD3DSPR_TEXCRDOUT = 6;
inline constexpr u32 kD3DSPR_CONSTINT = 7;
inline constexpr u32 kD3DSPR_COLOROUT = 8;
inline constexpr u32 kD3DSPR_DEPTHOUT = 9;
inline constexpr u32 kD3DSPR_SAMPLER = 10;
// SM3 multi-constant-buffer register kinds. The D3D9 spec defines four
// distinct float-constant register files (`c[0]..c[N]` per index) so
// shaders compiled for SM3 may legitimately address `CONST2..4`. dxmt9
// (and Wine — `dlls/wined3d/wined3d_private.h` defines `WINED3DSPR_CONST2`
// through `_CONST4` in the same numeric slots without dedicated switch
// arms) treats them as aliases of the primary constant-float namespace.
// See specs/d3d9.plan.md §3 P1-2.
inline constexpr u32 kD3DSPR_CONST2 = 11;
inline constexpr u32 kD3DSPR_CONST3 = 12;
inline constexpr u32 kD3DSPR_CONST4 = 13;
inline constexpr u32 kD3DSPR_CONSTBOOL = 14;
inline constexpr u32 kD3DSPR_LOOP = 15;
// Half-precision temporary register (declared in `d3d9types.h` but
// unused in any released SM2/SM3 compiler). dxmt9 has no fp16 lowering
// path so the decoder safe-rejects this kind via
// `DecoderRejectReason::TempFloat16Unsupported` rather than misbinding
// it as a fp32 temp.
inline constexpr u32 kD3DSPR_TEMPFLOAT16 = 16;
inline constexpr u32 kD3DSPR_MISCTYPE = 17;
// SM3 subroutine label register. The decoder already inlines
// `kD3DSIO_LABEL` / `_CALL` / `_CALLNZ` opcodes (label opcode operands
// carry a label index, not a register), but a register source/dest
// that encodes `D3DSPR_LABEL` (kind=18) in its type bits has no valid
// MSL lowering. Safe-rejected via
// `DecoderRejectReason::LabelUnsupported`.
inline constexpr u32 kD3DSPR_LABEL = 18;
inline constexpr u32 kD3DSPR_PREDICATE = 19;

// Dcl token usage/usage-index shifts.
inline constexpr u32 kD3DSP_DCL_USAGE_SHIFT = 0u;
inline constexpr u32 kD3DSP_DCL_USAGE_MASK = 0x0000000fu;
inline constexpr u32 kD3DSP_DCL_USAGEINDEX_SHIFT = 16u;
inline constexpr u32 kD3DSP_DCL_USAGEINDEX_MASK = 0x000f0000u;

// Compile-time pins locking D3DBC opcodes, register types, and D3DRegisterKind
// ordinals against the SSOT generated from formal/specs/d3d9_api_constants.toml.
static_assert(static_cast<u32>(D3DRegisterKind::Temp) == ::dxmt9::api_constants::kRegKindTemp);
static_assert(static_cast<u32>(D3DRegisterKind::Input) == ::dxmt9::api_constants::kRegKindInput);
static_assert(static_cast<u32>(D3DRegisterKind::ConstFloat) ==
              ::dxmt9::api_constants::kRegKindConstFloat);
static_assert(static_cast<u32>(D3DRegisterKind::Address) ==
              ::dxmt9::api_constants::kRegKindAddress);
static_assert(static_cast<u32>(D3DRegisterKind::RastOut) ==
              ::dxmt9::api_constants::kRegKindRastOut);
static_assert(static_cast<u32>(D3DRegisterKind::AttrOut) ==
              ::dxmt9::api_constants::kRegKindAttrOut);
static_assert(static_cast<u32>(D3DRegisterKind::TexCoordOut) ==
              ::dxmt9::api_constants::kRegKindTexCoordOut);
static_assert(static_cast<u32>(D3DRegisterKind::ConstInt) ==
              ::dxmt9::api_constants::kRegKindConstInt);
static_assert(static_cast<u32>(D3DRegisterKind::ColorOut) ==
              ::dxmt9::api_constants::kRegKindColorOut);
static_assert(static_cast<u32>(D3DRegisterKind::DepthOut) ==
              ::dxmt9::api_constants::kRegKindDepthOut);
static_assert(static_cast<u32>(D3DRegisterKind::Sampler) ==
              ::dxmt9::api_constants::kRegKindSampler);
static_assert(static_cast<u32>(D3DRegisterKind::ConstBool) ==
              ::dxmt9::api_constants::kRegKindConstBool);
static_assert(static_cast<u32>(D3DRegisterKind::Loop) == ::dxmt9::api_constants::kRegKindLoop);
static_assert(static_cast<u32>(D3DRegisterKind::MiscType) ==
              ::dxmt9::api_constants::kRegKindMiscType);
static_assert(static_cast<u32>(D3DRegisterKind::Predicate) ==
              ::dxmt9::api_constants::kRegKindPredicate);
static_assert(static_cast<u32>(D3DRegisterKind::Unknown) ==
              ::dxmt9::api_constants::kRegKindUnknown);
static_assert(kD3DSIO_MOV == ::dxmt9::api_constants::kD3DSIO_MOV);
static_assert(kD3DSIO_ADD == ::dxmt9::api_constants::kD3DSIO_ADD);
static_assert(kD3DSIO_SUB == ::dxmt9::api_constants::kD3DSIO_SUB);
static_assert(kD3DSIO_MAD == ::dxmt9::api_constants::kD3DSIO_MAD);
static_assert(kD3DSIO_MUL == ::dxmt9::api_constants::kD3DSIO_MUL);
static_assert(kD3DSIO_CALL == ::dxmt9::api_constants::kD3DSIO_CALL);
static_assert(kD3DSIO_CALLNZ == ::dxmt9::api_constants::kD3DSIO_CALLNZ);
static_assert(kD3DSIO_LOOP == ::dxmt9::api_constants::kD3DSIO_LOOP);
static_assert(kD3DSIO_RET == ::dxmt9::api_constants::kD3DSIO_RET);
static_assert(kD3DSIO_ENDLOOP == ::dxmt9::api_constants::kD3DSIO_ENDLOOP);
static_assert(kD3DSIO_LABEL == ::dxmt9::api_constants::kD3DSIO_LABEL);
static_assert(kD3DSIO_DCL == ::dxmt9::api_constants::kD3DSIO_DCL);
static_assert(kD3DSIO_REP == ::dxmt9::api_constants::kD3DSIO_REP);
static_assert(kD3DSIO_ENDREP == ::dxmt9::api_constants::kD3DSIO_ENDREP);
static_assert(kD3DSIO_IF == ::dxmt9::api_constants::kD3DSIO_IF);
static_assert(kD3DSIO_IFC == ::dxmt9::api_constants::kD3DSIO_IFC);
static_assert(kD3DSIO_ELSE == ::dxmt9::api_constants::kD3DSIO_ELSE);
static_assert(kD3DSIO_ENDIF == ::dxmt9::api_constants::kD3DSIO_ENDIF);
static_assert(kD3DSIO_BREAK == ::dxmt9::api_constants::kD3DSIO_BREAK);
static_assert(kD3DSIO_BREAKC == ::dxmt9::api_constants::kD3DSIO_BREAKC);
static_assert(kD3DSIO_DEFB == ::dxmt9::api_constants::kD3DSIO_DEFB);
static_assert(kD3DSIO_DEFI == ::dxmt9::api_constants::kD3DSIO_DEFI);
static_assert(kD3DSIO_TEXKILL == ::dxmt9::api_constants::kD3DSIO_TEXKILL);
static_assert(kD3DSIO_TEX == ::dxmt9::api_constants::kD3DSIO_TEX);
static_assert(kD3DSIO_DEF == ::dxmt9::api_constants::kD3DSIO_DEF);
static_assert(kD3DSIO_TEXLDD == ::dxmt9::api_constants::kD3DSIO_TEXLDD);
static_assert(kD3DSIO_SETP == ::dxmt9::api_constants::kD3DSIO_SETP);
static_assert(kD3DSIO_TEXLDL == ::dxmt9::api_constants::kD3DSIO_TEXLDL);
static_assert(kD3DSIO_BREAKP == ::dxmt9::api_constants::kD3DSIO_BREAKP);
static_assert(kD3DSIO_PHASE == ::dxmt9::api_constants::kD3DSIO_PHASE);
static_assert(kD3DSIO_COMMENT == ::dxmt9::api_constants::kD3DSIO_COMMENT);
static_assert(kD3DSIO_END == ::dxmt9::api_constants::kD3DSIO_END);
static_assert(kDXMT9_INTERNAL_CALL_BEGIN == ::dxmt9::api_constants::kDXMT9_INTERNAL_CALL_BEGIN);
static_assert(kDXMT9_INTERNAL_CALL_END == ::dxmt9::api_constants::kDXMT9_INTERNAL_CALL_END);
static_assert(kDXMT9_INTERNAL_CALL_RET == ::dxmt9::api_constants::kDXMT9_INTERNAL_CALL_RET);
static_assert(kD3DSI_TEXLD_PROJECT == ::dxmt9::api_constants::kD3DSI_TEXLD_PROJECT);
static_assert(kD3DSI_TEXLD_BIAS == ::dxmt9::api_constants::kD3DSI_TEXLD_BIAS);
static_assert(kD3DSPR_TEMP == ::dxmt9::api_constants::kD3DSPR_TEMP);
static_assert(kD3DSPR_INPUT == ::dxmt9::api_constants::kD3DSPR_INPUT);
static_assert(kD3DSPR_CONST == ::dxmt9::api_constants::kD3DSPR_CONST);
static_assert(kD3DSPR_ADDR == ::dxmt9::api_constants::kD3DSPR_ADDR);
static_assert(kD3DSPR_TEXTURE == ::dxmt9::api_constants::kD3DSPR_TEXTURE);
static_assert(kD3DSPR_RASTOUT == ::dxmt9::api_constants::kD3DSPR_RASTOUT);
static_assert(kD3DSPR_ATTROUT == ::dxmt9::api_constants::kD3DSPR_ATTROUT);
static_assert(kD3DSPR_TEXCRDOUT == ::dxmt9::api_constants::kD3DSPR_TEXCRDOUT);
static_assert(kD3DSPR_CONSTINT == ::dxmt9::api_constants::kD3DSPR_CONSTINT);
static_assert(kD3DSPR_COLOROUT == ::dxmt9::api_constants::kD3DSPR_COLOROUT);
static_assert(kD3DSPR_DEPTHOUT == ::dxmt9::api_constants::kD3DSPR_DEPTHOUT);
static_assert(kD3DSPR_SAMPLER == ::dxmt9::api_constants::kD3DSPR_SAMPLER);
static_assert(kD3DSPR_CONST2 == ::dxmt9::api_constants::kD3DSPR_CONST2);
static_assert(kD3DSPR_CONST3 == ::dxmt9::api_constants::kD3DSPR_CONST3);
static_assert(kD3DSPR_CONST4 == ::dxmt9::api_constants::kD3DSPR_CONST4);
static_assert(kD3DSPR_CONSTBOOL == ::dxmt9::api_constants::kD3DSPR_CONSTBOOL);
static_assert(kD3DSPR_LOOP == ::dxmt9::api_constants::kD3DSPR_LOOP);
static_assert(kD3DSPR_TEMPFLOAT16 == ::dxmt9::api_constants::kD3DSPR_TEMPFLOAT16);
static_assert(kD3DSPR_MISCTYPE == ::dxmt9::api_constants::kD3DSPR_MISCTYPE);
static_assert(kD3DSPR_LABEL == ::dxmt9::api_constants::kD3DSPR_LABEL);
static_assert(kD3DSPR_PREDICATE == ::dxmt9::api_constants::kD3DSPR_PREDICATE);

// Single source of truth for which operand index begins source registers in
// D3DBC instructions (R24): control-flow ops (including BREAKC) read operand 0
// as a source, while DEF/DEFI/DEFB/DCL/LABEL/CALL carry non-register literals.
[[nodiscard]] inline constexpr std::size_t d3dbcSourceOperandBegin(
    u32 opcode, std::size_t operandCount) noexcept {
  switch (opcode) {
    case kD3DSIO_IF:
    case kD3DSIO_IFC:
    case kD3DSIO_BREAKC:
    case kD3DSIO_BREAKP:
    case kD3DSIO_TEXDEPTH:
    case kD3DSIO_REP:
      return 0u;
    case kD3DSIO_LOOP:
      return operandCount > 1u ? 1u : 0u;
    case kD3DSIO_DEF:
    case kD3DSIO_DEFI:
    case kD3DSIO_DEFB:
    case kD3DSIO_DCL:
    case kD3DSIO_LABEL:
    case kD3DSIO_CALL:
      return operandCount;
    default:
      return 1u;
  }
}

}  // namespace dxmt9::d3d9bc
