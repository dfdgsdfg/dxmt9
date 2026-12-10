#include "dxmt9_shader_translator.hpp"

#include "dxmt9_d3d9_bytecode.hpp"
#include "dxmt9_debug_trace.hpp"
#include "dxmt9_draw_shader.hpp"
#include "dxmt9_ffp_shaders.hpp"
#include "dxmt9_shader_decoder.hpp"
#include "dxmt9_shader_ir_opt.hpp"
#include "dxmt9_shader_sources.hpp"
#include "dxmt9_vertex_descriptor.hpp"
#include "dxmt9/assert.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// D3D9 SpirvModule → Metal Shading Language source emission. Consumes the
// decoded bytecode produced by dxmt9_shader_decoder.cpp and emits a complete
// MSL translation unit. Owns the public translator entry points
// (makeTranslatedVertexSource/makeTranslatedFragmentSource) and the
// translator::test seam.

namespace dxmt9::translator::detail_ {

using namespace ::dxmt9::core;
using namespace ::dxmt9::d3d9bc;
using namespace ::dxmt9::ffp;
using f32 = float;

using ::dxmt9::shaders::makeShaderPrelude;
using ::dxmt9::shaders::makeShaderPreludeArgbufHybrid;
using ::dxmt9::shaders::makeShaderPreludeArgbufResourceArray;
using ::dxmt9::shaders::ShaderPreludeOptions;
using ::dxmt9::shaders::kArgbufHybridBindSlot;
using ::dxmt9::shaders::kArgbufResourceArrayStageCount;

namespace {

std::string pixelPositionExpression(const std::string& pixelInputs) {
  return "float4(" + pixelInputs +
         ".position.xy - float2(0.5f), " + pixelInputs + ".position.zw)";
}

std::string texcoordInputExpression(const std::string& pixelInputs, u32 index,
                                    bool castStageInTexcoord) {
  std::string expr = pixelInputs + ".texcoord" +
                     std::to_string(std::min<u32>(index, kMaxTextureStages - 1u));
  return castStageInTexcoord ? "float4(" + expr + ")" : expr;
}

std::string vsoutFloat4Write(const ShaderSourceContext& context,
                             const std::string& expr) {
  return context.enableHalfVSOut ? "half4(" + expr + ")" : expr;
}

std::string vsoutFloatWrite(const ShaderSourceContext& context,
                            const std::string& expr) {
  return context.enableHalfVSOut ? "half(" + expr + ")" : expr;
}

std::string stageInFloatRead(const ShaderSourceContext& context,
                             const std::string& expr) {
  return context.enableHalfVSOut ? "float(" + expr + ")" : expr;
}

std::string formatFloatLiteral(f32 value) {
  // IEEE-754 special values (Wine fp_special_test). The default
  // `ostringstream` output emits "nan", "-inf", "inf" without a
  // C-literal suffix; appending ".0f" produces invalid MSL like
  // `nan.0f`. Emit them as the canonical math.h macros instead so
  // Metal's compiler accepts the constant unchanged.
  const u32 bits = std::bit_cast<u32>(value);
  const u32 magnitude = bits & 0x7fffffffu;
  const u32 exponent = magnitude & 0x7f800000u;
  const u32 mantissa = magnitude & 0x007fffffu;
  if (exponent == 0x7f800000u && mantissa != 0u) {
    return std::string("NAN");
  }
  if (exponent == 0x7f800000u) {
    return (bits & 0x80000000u) != 0u
        ? std::string("-INFINITY")
        : std::string("INFINITY");
  }
  if (magnitude == 0u) {
    value = 0.0f;
  }

  // Do not route shader literals through locale-backed iostream/printf
  // conversion. Wine applications may enter D3D with a non-default floating
  // point control word; when Direct/Tape moves first-use PSO generation onto
  // the encode worker, libc's printf conversion can repeatedly fault on that
  // inherited environment. `to_chars` is locale-independent and keeps this
  // translator boundary deterministic across producer/replay placement.
  std::array<char, 64> buffer{};
  const auto converted = std::to_chars(
      buffer.data(), buffer.data() + buffer.size(), value,
      std::chars_format::general, std::numeric_limits<f32>::max_digits10);
  if (converted.ec != std::errc{}) {
    throw std::runtime_error("failed to format finite shader float literal");
  }
  std::string text(buffer.data(), converted.ptr);
  if (text.find_first_of(".eE") == std::string::npos) {
    text += ".0";
  }
  if (text == "-0" || text == "-0.0") {
    text = "0.0";
  }
  text += "f";
  return text;
}

std::string formatFloatVec4(const std::array<f32, 4>& values) {
  std::ostringstream out;
  out << "float4(";
  for (size_t i = 0; i < values.size(); ++i) {
    if (i != 0) {
      out << ", ";
    }
    out << formatFloatLiteral(values[i]);
  }
  out << ")";
  return out.str();
}

std::string formatIntVec4(const std::array<i32, 4>& values) {
  std::ostringstream out;
  out << "int4(";
  for (size_t i = 0; i < values.size(); ++i) {
    if (i != 0) {
      out << ", ";
    }
    out << values[i];
  }
  out << ")";
  return out.str();
}

std::string vertexStreamName(u32 stream) {
  return "stream" + std::to_string(stream);
}

std::string vertexStreamBaseName(u32 stream) {
  return stream == 0 ? "base" : "base" + std::to_string(stream);
}

std::string vertexInputName(u32 index) {
  return "vin" + std::to_string(index);
}

void emitExtraVertexStreamParameters(std::ostringstream& out,
                                     const std::optional<VertexShaderInputLayout>& inputLayout) {
  if (!inputLayout) {
    return;
  }
  for (u32 stream = 1; stream < inputLayout->streamStrides.size(); ++stream) {
    if ((inputLayout->streamMask & (1u << stream)) == 0u) {
      continue;
    }
    out << "                     device const uchar* " << vertexStreamName(stream)
        << " [[buffer(" << vertexShaderStreamBufferSlot(stream) << ")]],\n";
  }
}

std::string componentName(u32 component) {
  switch (component & 3u) {
    case 0:
      return "x";
    case 1:
      return "y";
    case 2:
      return "z";
    default:
      return "w";
  }
}

std::string registerName(const D3DRegisterRef& reg, D3DShaderStage stage, bool dest = false) {
  std::ostringstream out;
  switch (reg.kind) {
    case D3DRegisterKind::Temp:
      out << "r" << reg.index;
      break;
    case D3DRegisterKind::Input:
      out << "v" << reg.index;
      break;
    case D3DRegisterKind::ConstFloat:
      out << "c" << reg.index;
      break;
    case D3DRegisterKind::Address:
      out << "a" << reg.index;
      break;
    case D3DRegisterKind::RastOut:
      if (stage == D3DShaderStage::Vertex) {
        if (reg.index == 0) {
          out << "oPos";
        } else if (reg.index == 1) {
          out << "oFog";
        } else if (reg.index == 2) {
          out << "oPts";
        } else {
          out << "oR" << reg.index;
        }
      } else {
        out << "rout" << reg.index;
      }
      break;
    case D3DRegisterKind::AttrOut:
      out << "oD" << reg.index;
      break;
    case D3DRegisterKind::TexCoordOut:
      if (stage == D3DShaderStage::Vertex) {
        out << "oT" << reg.index;
      } else {
        out << "vTex" << reg.index;
      }
      break;
    case D3DRegisterKind::ConstInt:
      out << "i" << reg.index;
      break;
    case D3DRegisterKind::ColorOut:
      out << "oC" << reg.index;
      break;
    case D3DRegisterKind::DepthOut:
      out << "oDepth";
      break;
    case D3DRegisterKind::Sampler:
      out << "s" << reg.index;
      break;
    case D3DRegisterKind::ConstBool:
      out << "b" << reg.index;
      break;
    case D3DRegisterKind::Loop:
      out << "aL";
      break;
    case D3DRegisterKind::MiscType:
      if (stage == D3DShaderStage::Pixel && reg.index == 0) {
        out << "vPos";
      } else if (stage == D3DShaderStage::Pixel && reg.index == 1) {
        out << "vFace";
      } else {
        out << "misc" << reg.index;
      }
      break;
    case D3DRegisterKind::Predicate:
      out << "p" << reg.index;
      break;
    case D3DRegisterKind::Unknown:
      out << (dest ? "dst" : "src") << reg.index;
      break;
  }
  return out.str();
}

std::string applySourceModifier(std::string expr, u32 modifier) {
  const std::string value = "(" + expr + ")";
  switch (modifier) {
    case 0:
      return expr;
    case 1:
      return "-(" + expr + ")";
    case 2:
      return "(" + expr + " - float4(0.5f))";
    case 3:
      return "-((" + expr + ") - float4(0.5f))";
    case 4:
      return "(" + expr + " * float4(2.0f) - float4(1.0f))";
    case 5:
      return "-(" + expr + " * float4(2.0f) - float4(1.0f))";
    case 6:
      return "(float4(1.0f) - " + expr + ")";
    case 7:
      return "(" + expr + " * float4(2.0f))";
    case 8:
      return "-(" + expr + " * float4(2.0f))";
    case 9:
      return "dxmt9_div_z(" + expr + ")";
    case 10:
      return "dxmt9_div_w(" + expr + ")";
    case 11:
      return "abs(" + expr + ")";
    case 12:
      return "-abs(" + expr + ")";
    case 13:
      return "select(float4(1.0f), float4(0.0f), " + value + " != float4(0.0f))";
    default:
      throw std::runtime_error("unsupported D3D source modifier " + std::to_string(modifier));
  }
}

bool hasReplicatedSwizzle(u32 token) {
  const auto swizzle = decodeSwizzle(token);
  return swizzle[0] == swizzle[1] && swizzle[1] == swizzle[2] && swizzle[2] == swizzle[3];
}

std::string applyScalarSourceModifier(std::string expr, u32 modifier) {
  const std::string value = "(" + expr + ")";
  switch (modifier) {
    case 0:
      return expr;
    case 1:
      return "-(" + expr + ")";
    case 2:
      return "(" + expr + " - 0.5f)";
    case 3:
      return "-((" + expr + ") - 0.5f)";
    case 4:
      return "(" + expr + " * 2.0f - 1.0f)";
    case 5:
      return "-(" + expr + " * 2.0f - 1.0f)";
    case 6:
      return "(1.0f - " + expr + ")";
    case 7:
      return "(" + expr + " * 2.0f)";
    case 8:
      return "-(" + expr + " * 2.0f)";
    case 11:
      return "abs(" + expr + ")";
    case 12:
      return "-abs(" + expr + ")";
    case 13:
      return "select(1.0f, 0.0f, " + value + " != 0.0f)";
    default:
      throw std::runtime_error("unsupported D3D scalar source modifier " + std::to_string(modifier));
  }
}

std::string writeMaskSwizzle(u32 mask) {
  std::string swz;
  for (u32 component = 0; component < 4u; ++component) {
    if ((mask & (1u << component)) != 0u) {
      swz += componentName(component);
    }
  }
  return swz;
}

std::string applyDestModifier(std::string expr, u32 modifier) {
  // D3DSPDM_PARTIALPRECISION is permission to use reduced precision, not a
  // requirement to quantize every destination write. Keep the decoded bit in
  // the IR for a future proved precision plan, but use full precision unless
  // that plan explicitly selects a half-typed value. Eager float->half->float
  // conversion here amplified quantization in reflection-heavy shaders.
  if ((modifier & 0x1u) != 0u) {
    expr = "saturate(" + expr + ")";
  }
  return expr;
}

std::string applySwizzle(const std::string& expr, const std::array<u8, 4>& swizzle) {
  if (swizzle[0] == 0 && swizzle[1] == 1 && swizzle[2] == 2 && swizzle[3] == 3) {
    return expr;
  }
  std::string swz;
  swz.reserve(4);
  for (u32 i = 0; i < 4u; ++i) {
    swz += componentName(swizzle[i]);
  }
  return "(" + expr + ")." + swz;
}

// D3D9 SINCOS consumes the scalar angle and writes (cos, sin, 0, 0) via
// Metal's sincos() so AGX shares range reduction cleanly without duplicating
// source expressions.
std::string makeSincosValue(const std::string& scalarSource) {
  return "dxmt9_sincos(" + scalarSource + ")";
}

std::string texkillMaskCondition(const std::string& value, u32 mask) {
  std::ostringstream condition;
  bool first = true;
  for (u32 component = 0; component < 4; ++component) {
    if ((mask & (1u << component)) == 0u) {
      continue;
    }
    if (!first) {
      condition << " || ";
    }
    condition << "(" << value << ")." << componentName(component) << " < 0.0f";
    first = false;
  }
  return first ? std::string("false") : condition.str();
}

void emitMovaAddressAssign(std::ostream& out, const std::string& value, u32 mask) {
  if ((mask & 0xfu) == 0xfu) {
    out << "  a0 = int4(round(" << value << "));\n";
    return;
  }
  if ((mask & 0xfu) == 0u) {
    return;
  }

  out << "  {\n";
  out << "    int4 dxmt9_mova = int4(round(" << value << "));\n";
  for (u32 component = 0; component < 4; ++component) {
    if ((mask & (1u << component)) != 0u) {
      const std::string name = componentName(component);
      out << "    a0." << name << " = dxmt9_mova." << name << ";\n";
    }
  }
  out << "  }\n";
}

std::string combineBooleanTerms(const std::vector<std::string>& terms) {
  std::ostringstream out;
  bool first = true;
  for (const auto& term : terms) {
    if (term.empty()) {
      continue;
    }
    if (!first) {
      out << " && ";
    }
    out << "(" << term << ")";
    first = false;
  }
  return out.str();
}

std::string readVertexOutputMapping(const VertexOutputMapping& mapping,
                                    const std::string& outPosition,
                                    const std::string& outColor,
                                    const std::string& outSecondaryColor,
                                    const std::string& outTexcoord,
                                    const std::string& outFogFactor,
                                    const std::string& outPointSize,
                                    u32 maxTexcoordIndex = kMaxTextureStages - 1u,
                                    bool texcoordArray = true) {
  switch (mapping.target) {
    case VertexOutputMapping::Target::Position:
      return outPosition;
    case VertexOutputMapping::Target::Texcoord: {
      const u32 idx = std::min<u32>(mapping.index, maxTexcoordIndex);
      return texcoordArray ? (outTexcoord + "[" + std::to_string(idx) + "]")
                           : (outTexcoord + std::to_string(idx));
    }
    case VertexOutputMapping::Target::Color:
      return outColor;
    case VertexOutputMapping::Target::SecondaryColor:
      return outSecondaryColor;
    case VertexOutputMapping::Target::Fog:
      return "float4(" + outFogFactor + ")";
    case VertexOutputMapping::Target::PointSize:
      return "float4(" + outPointSize + ")";
  }
  return "float4(0.0f)";
}

std::string relAddrExpression(u32 relAddrToken) {
  if (relAddrToken == 0u) {
    return {};
  }
  const auto relReg = decodeRegisterRef(relAddrToken, D3DShaderStage::Vertex);
  // The loop counter aL is genuinely scalar.
  if (relReg.kind == D3DRegisterKind::Loop) {
    return "aL";
  }
  // D3D9 a0 is a 4-component address register. The rel-addr source token
  // names which component replicates as the index via its first swizzle
  // selector (bits [17:16]); matrix-palette skinning loads independent
  // bone indices into a0.x/a0.y and reads c[a0.y] / c[a0.x]. Collapsing
  // to a0.x reads the wrong bone matrix and explodes the vertex.
  return "a0." + componentName((relAddrToken >> 16) & 0x3u);
}

u32 constantRegisterMaxIndex(D3DRegisterKind kind, bool vertexStage) {
  switch (kind) {
    case D3DRegisterKind::ConstFloat:
      return vertexStage ? ::dxmt9::core::kMaxVertexConstants - 1u
                         : ::dxmt9::core::kMaxPixelConstants - 1u;
    case D3DRegisterKind::ConstInt:
      return ::dxmt9::core::kMaxIntegerConstants - 1u;
    case D3DRegisterKind::ConstBool:
      return ::dxmt9::core::kMaxBoolConstants - 1u;
    default:
      return 0u;
  }
}

std::string constantRegisterArrayName(D3DRegisterKind kind) {
  switch (kind) {
    case D3DRegisterKind::ConstFloat:
      return "cFloat";
    case D3DRegisterKind::ConstInt:
      return "cInt";
    case D3DRegisterKind::ConstBool:
      return "cBool";
    default:
      break;
  }
  throw std::runtime_error("not a constant register");
}

std::string constantDestinationTarget(const D3DRegisterRef& dst, bool vertexStage) {
  const std::string arrayName = constantRegisterArrayName(dst.kind);
  if (dst.relAddrToken == 0u) {
    return arrayName + "[" + std::to_string(dst.index) + "]";
  }
  return arrayName + "[clamp(" + relAddrExpression(dst.relAddrToken) + " + "
         + std::to_string(dst.index) + ", 0, "
         + std::to_string(constantRegisterMaxIndex(dst.kind, vertexStage)) + ")]";
}

std::string tempDestinationTarget(const D3DRegisterRef& dst, u32 maxIndex, bool tempArray = true) {
  if (!tempArray && dst.relAddrToken == 0u) {
    return "r" + std::to_string(dst.index);
  }
  if (dst.relAddrToken == 0u) {
    return "r[" + std::to_string(dst.index) + "]";
  }
  return "r[clamp(" + relAddrExpression(dst.relAddrToken) + " + " + std::to_string(dst.index) +
         ", 0, " + std::to_string(maxIndex) + ")]";
}

std::string texcoordDestinationTarget(const D3DRegisterRef& dst,
                                      u32 maxIndex = kMaxTextureStages - 1u,
                                      bool texcoordArray = true) {
  if (!texcoordArray && dst.relAddrToken == 0u) {
    return "outTexcoord" + std::to_string(std::min<u32>(dst.index, maxIndex));
  }
  if (dst.relAddrToken == 0u) {
    return "outTexcoord[" + std::to_string(std::min<u32>(dst.index, maxIndex)) + "]";
  }
  return "outTexcoord[clamp(" + relAddrExpression(dst.relAddrToken) + " + " +
         std::to_string(dst.index) + ", 0, " + std::to_string(maxIndex) + ")]";
}

void promoteIndexedConstantDestinations(ConstantUsage& usage, const SpirvModule& module, bool vertexStage) {
  for (const auto& instruction : module.instructions) {
    if (instruction.operands.empty() || !opcodeWritesFirstOperand(instruction.opcode) ||
        instruction.relAddrTokens.empty() || instruction.relAddrTokens[0] == 0u) {
      continue;
    }
    const auto dst = decodeRegisterRef(instruction.operands[0], module.stage);
    switch (dst.kind) {
      case D3DRegisterKind::ConstFloat:
        usage.mutableConstants = true;
        usage.floatRuntimeWrite = true;
        usage.hasFloat = true;
        usage.floatCount = constantRegisterMaxIndex(dst.kind, vertexStage) + 1u;
        break;
      case D3DRegisterKind::ConstInt:
        usage.mutableConstants = true;
        usage.intRuntimeWrite = true;
        usage.hasInt = true;
        usage.intCount = constantRegisterMaxIndex(dst.kind, vertexStage) + 1u;
        break;
      case D3DRegisterKind::ConstBool:
        usage.mutableConstants = true;
        usage.boolRuntimeWrite = true;
        usage.hasBool = true;
        usage.boolCount = constantRegisterMaxIndex(dst.kind, vertexStage) + 1u;
        break;
      default:
        break;
    }
  }
}

// H226 — constant register-file access strategy. The historical emission
// copied the whole bound constant category into a mutable local array
// (`float4 cFloat[N]; for (...) { cFloat[i] = psConsts.psFloatConst[i]; }`)
// so DEF/DEFI/DEFB literals could overwrite individual entries. Apple's
// MSL → AIR pipeline cannot register-allocate the large dynamically-copied
// array and spills it to stack (device memory); the per-invocation copy
// loop plus 2-4KB of stack write/read traffic owned SFIV's ~30ms fullscreen
// scene passes and tracks GT1's hidden VS-buffer-write bucket. When a
// category has no relative addressing and no runtime (non-DEF) constant
// writes — every shader in the SFIV dump corpus — each use site reads the
// bound buffer in place and DEF literals hoist into immutable locals, so
// defs still win over runtime constants exactly like the array overwrite
// did. Categories with relative reads or runtime writes keep the previous
// alias/array emission unchanged.
std::string floatDefLocalName(u32 index) { return "dxmt9_cdef" + std::to_string(index); }
std::string intDefLocalName(u32 index) { return "dxmt9_cdefi" + std::to_string(index); }
std::string boolDefLocalName(u32 index) { return "dxmt9_cdefb" + std::to_string(index); }

// H226 follow-up (3DMark05 GT1 frame60) — a single DEF used to disqualify
// the zero-copy alias above, because the DEF literal had to overwrite an
// array entry. Eight of GT1's seventeen vertex variants combined relative
// addressing with one DEF and therefore copied `float4 cFloat[256]`
// (4,096 B) per invocation; that copy accounted for 96.4% of the measured
// VS device-memory writes on the frame60 `60/1` encoder. When a category
// has no runtime writes, the overlay is instead expressed as a select at
// the relative read site, so the register file is never materialized.
// The cap bounds both the select-chain depth on the dynamic-read path and
// the emitted source size; over-cap categories keep the copy array.
constexpr std::size_t kMaxDefSelectRegisters = 8;

struct ConstantAccess {
  bool directFloat = false;
  bool directInt = false;
  bool directBool = false;
  // Relative reads combined with DEF-only writes: the bound buffer is
  // aliased read-only and DEF literals are hoisted, with a select at each
  // relative read site so a dynamic index landing on a DEF'd register
  // still observes the DEF value (D3D9: the DEF shadows the app-set
  // constant). Never set for categories with runtime constant writes.
  bool selectFloatDefs = false;
  bool selectIntDefs = false;
  bool selectBoolDefs = false;
  bool useMaterializedBool = false;
  bool vsBankedFloat = false;
  bool materializedFloat = false;
  std::string floatBuffer;  // e.g. "psConsts.psFloatConst"
  std::string intBuffer;
  std::string boolMaskExpr;  // e.g. "drawVolatile.vsBoolMask" or "fsVolatile.psBoolMask"
  // DEF'd register index → formatted literal (last DEF wins, matching the
  // array-overwrite order of the legacy emission).
  std::map<u32, std::string> floatDefs;
  std::map<u32, std::string> intDefs;
  std::map<u32, std::string> boolDefs;

  // True when the category's DEF literals live in immutable locals rather
  // than in a mutable array entry — the DEF instruction then emits no
  // array overwrite and every use site resolves to the hoisted local.
  bool hoistedFloatDefs() const { return directFloat || selectFloatDefs; }
  bool hoistedIntDefs() const { return directInt || selectIntDefs; }
  bool hoistedBoolDefs() const { return directBool || selectBoolDefs; }

  std::string boolMaskBit(u32 index) const {
    return "((" + boolMaskExpr + " >> " + std::to_string(index) + "u) & 1u)";
  }
  std::string boolMaskBitDynamic(const std::string& indexExpr) const {
    return "((" + boolMaskExpr + " >> uint(" + indexExpr + ")) & 1u)";
  }

  // Static-index read expressions. Non-direct categories keep the local
  // cFloat/cInt/cBool register file emitted by emitConstantBindings.
  std::string floatName(u32 index) const {
    if (hoistedFloatDefs() && floatDefs.count(index) != 0) {
      return floatDefLocalName(index);
    }
    if (vsBankedFloat && !materializedFloat) {
      return "abuf.vsBank" + std::to_string(index >> 5u) + "[" +
             std::to_string(index & 31u) + "]";
    }
    if (directFloat) {
      return floatBuffer + "[" + std::to_string(index) + "]";
    }
    return "cFloat[" + std::to_string(index) + "]";
  }
  std::string intName(u32 index) const {
    if (hoistedIntDefs() && intDefs.count(index) != 0) {
      return intDefLocalName(index);
    }
    if (directInt) {
      return intBuffer + "[" + std::to_string(index) + "]";
    }
    return "cInt[" + std::to_string(index) + "]";
  }
  std::string boolName(u32 index) const {
    if (hoistedBoolDefs() && boolDefs.count(index) != 0) {
      return boolDefLocalName(index);
    }
    if (!useMaterializedBool) {
      return boolMaskBit(index);
    }
    return "cBool[" + std::to_string(index) + "]";
  }

  // Array-base names for relative-addressed reads. Direct categories have
  // no relative reads by construction; the buffer expression keeps a
  // defensive fallback valid MSL shape.
  std::string floatPrefix() const { return directFloat ? floatBuffer : "cFloat"; }
  std::string intPrefix() const { return directInt ? intBuffer : "cInt"; }

  // Relative-index read expressions. `indexExpr` is the clamped dynamic
  // index; it is bound to a lambda-local once (the LIT lowering already
  // relies on MSL's C++ lambda support) because relAddrExpression is not
  // trivial and would otherwise be repeated per DEF comparison.
  std::string floatRelative(const std::string& indexExpr) const {
    if (vsBankedFloat && !materializedFloat) {
      const std::string bankExpr = "dxmt9_read_vs_bank(abuf, " + indexExpr + ")";
      if (!selectFloatDefs) {
        return bankExpr;
      }
      return defSelectWithFallback(indexExpr, floatDefs, floatDefLocalName, bankExpr);
    }
    if (!selectFloatDefs) {
      return floatPrefix() + "[" + indexExpr + "]";
    }
    return defSelect("float4", "dxmt9_cfi", indexExpr, floatDefs, floatDefLocalName,
                     floatPrefix());
  }
  std::string intRelative(const std::string& indexExpr) const {
    if (!selectIntDefs) {
      return intPrefix() + "[" + indexExpr + "]";
    }
    return defSelect("int4", "dxmt9_cii", indexExpr, intDefs, intDefLocalName, intPrefix());
  }
  std::string boolRelative(const std::string& indexExpr) const {
    const std::string fallback =
        useMaterializedBool ? ("cBool[" + indexExpr + "]") : boolMaskBitDynamic(indexExpr);
    if (!selectBoolDefs) {
      return fallback;
    }
    return defSelectWithFallback(indexExpr, boolDefs, boolDefLocalName, fallback);
  }

private:
  static std::string defSelectWithFallback(const std::string& indexExpr,
                                           const std::map<u32, std::string>& defs,
                                           std::string (*defLocalName)(u32),
                                           const std::string& fallbackExpr) {
    // Emitted as a plain nested-ternary expression rather than an
    // immediately-invoked lambda: a lambda capturing the `constant`-space
    // alias by reference is a form this translator has never shipped on the
    // per-vertex path, and the register-expression formatter has no way to
    // emit a preceding statement to bind the index. `indexExpr` is therefore
    // repeated per comparison; it is a `clamp()` over `a0`/`aL`, which is
    // cheap and trivially common-subexpression-eliminated.
    std::ostringstream out;
    for (const auto& def : defs) {
      out << "((" << indexExpr << ") == " << def.first << " ? "
          << defLocalName(def.first) << " : ";
    }
    out << fallbackExpr;
    for (std::size_t i = 0; i < defs.size(); ++i) {
      out << ")";
    }
    return out.str();
  }
  static std::string defSelect(const char* returnType, const char* indexLocal,
                               const std::string& indexExpr,
                               const std::map<u32, std::string>& defs,
                               std::string (*defLocalName)(u32),
                               const std::string& arrayPrefix) {
    (void)indexLocal;
    (void)returnType;
    return defSelectWithFallback(indexExpr, defs, defLocalName,
                                 arrayPrefix + "[" + indexExpr + "]");
  }
};

ConstantAccess makeConstantAccess(const SpirvModule& module, bool vertexStage,
                                  const ConstantUsage& usage,
                                  bool vsBankedFloat = false) {
  ConstantAccess access;
  access.vsBankedFloat = vertexStage && vsBankedFloat;
  const char* container = vertexStage ? "vsConsts" : "psConsts";
  access.floatBuffer = std::string(container) + (vertexStage ? ".vsFloatConst" : ".psFloatConst");
  access.intBuffer = std::string(container) + (vertexStage ? ".vsIntConst" : ".psIntConst");
  access.boolMaskExpr = vertexStage ? "drawVolatile.vsBoolMask" : "fsVolatile.psBoolMask";
  access.directFloat = !usage.hasIndexedFloat && !usage.floatRuntimeWrite;
  access.directInt = !usage.hasIndexedInt && !usage.intRuntimeWrite;
  access.directBool = !usage.hasIndexedBool && !usage.boolRuntimeWrite;
  for (const auto& instruction : module.instructions) {
    if (instruction.operands.empty()) {
      continue;
    }
    switch (instruction.opcode) {
      case kD3DSIO_DEF: {
        if (instruction.operands.size() < 5) {
          break;
        }
        const auto dst = decodeRegisterRef(instruction.operands[0], module.stage);
        if (dst.kind == D3DRegisterKind::ConstFloat) {
          access.floatDefs[dst.index] =
              formatFloatVec4({std::bit_cast<f32>(instruction.operands[1]),
                               std::bit_cast<f32>(instruction.operands[2]),
                               std::bit_cast<f32>(instruction.operands[3]),
                               std::bit_cast<f32>(instruction.operands[4])});
        }
        break;
      }
      case kD3DSIO_DEFI: {
        if (instruction.operands.size() < 5) {
          break;
        }
        const auto dst = decodeRegisterRef(instruction.operands[0], module.stage);
        if (dst.kind == D3DRegisterKind::ConstInt) {
          access.intDefs[dst.index] =
              formatIntVec4({static_cast<i32>(instruction.operands[1]),
                             static_cast<i32>(instruction.operands[2]),
                             static_cast<i32>(instruction.operands[3]),
                             static_cast<i32>(instruction.operands[4])});
        }
        break;
      }
      case kD3DSIO_DEFB: {
        if (instruction.operands.size() < 2) {
          break;
        }
        const auto dst = decodeRegisterRef(instruction.operands[0], module.stage);
        if (dst.kind == D3DRegisterKind::ConstBool) {
          access.boolDefs[dst.index] = instruction.operands[1] != 0u ? "1u" : "0u";
        }
        break;
      }
      default:
        break;
    }
  }
  // Relative reads with DEF-only writes: keep the read-only alias and
  // overlay the DEFs with a select, as long as the chain stays bounded.
  // A runtime write still needs the mutable array.
  access.selectFloatDefs = !access.directFloat && !usage.floatRuntimeWrite &&
                           !access.floatDefs.empty() &&
                           access.floatDefs.size() <= kMaxDefSelectRegisters;
  access.selectIntDefs = !access.directInt && !usage.intRuntimeWrite &&
                         !access.intDefs.empty() &&
                         access.intDefs.size() <= kMaxDefSelectRegisters;
  access.selectBoolDefs = !access.directBool && !usage.boolRuntimeWrite &&
                          !access.boolDefs.empty() &&
                          access.boolDefs.size() <= kMaxDefSelectRegisters;
  access.useMaterializedBool =
      !access.directBool && !access.selectBoolDefs &&
      (usage.boolDefWrite || usage.boolRuntimeWrite);
  access.materializedFloat =
      !access.directFloat &&
      !(access.selectFloatDefs || (!usage.floatDefWrite && !usage.floatRuntimeWrite));
  return access;
}

D3DRegisterRef decodeOperandRegister(const D3DDecodedInstruction& instruction, size_t index,
                                     D3DShaderStage stage) {
  auto reg = decodeRegisterRef(instruction.operands[index], stage);
  if (index < instruction.relAddrTokens.size()) {
    reg.relAddrToken = instruction.relAddrTokens[index];
  }
  return reg;
}

void requireSupportedDestinationAddressing(const D3DRegisterRef& dst) {
  if (dst.relAddrToken == 0u || dst.kind == D3DRegisterKind::ConstFloat ||
      dst.kind == D3DRegisterKind::ConstInt || dst.kind == D3DRegisterKind::ConstBool ||
      dst.kind == D3DRegisterKind::Temp || dst.kind == D3DRegisterKind::TexCoordOut) {
    return;
  }
  throw std::runtime_error("destination relative addressing is only supported for temp, texcoord output, and constant registers");
}

struct PixelScratchUsage {
  u32 tempMask = 0;
  u32 colorMask = 0;
  bool tempIndexed = false;
};

PixelScratchUsage collectPixelScratchUsage(const SpirvModule& module) {
  PixelScratchUsage usage{};
  if (module.stage != D3DShaderStage::Pixel) {
    return usage;
  }
  if (module.major == 1u) {
    usage.tempMask |= 1u;
  } else {
    usage.colorMask |= 1u;
  }
  for (const auto& instruction : module.instructions) {
    if (instruction.opcode == kD3DSIO_DCL ||
        instruction.opcode == kD3DSIO_COMMENT ||
        instruction.opcode == kD3DSIO_PHASE) {
      continue;
    }
    for (size_t i = 0; i < instruction.operands.size(); ++i) {
      if ((instruction.opcode == kD3DSIO_DEF ||
           instruction.opcode == kD3DSIO_DEFI ||
           instruction.opcode == kD3DSIO_DEFB) &&
          i > 0) {
        continue;
      }
      if ((instruction.opcode == kD3DSIO_LABEL ||
           instruction.opcode == kD3DSIO_CALL ||
           instruction.opcode == kD3DSIO_CALLNZ) &&
          i == 0) {
        continue;
      }
      const auto reg = decodeOperandRegister(instruction, i, module.stage);
      if (reg.kind == D3DRegisterKind::Temp) {
        if (reg.relAddrToken != 0u || reg.index >= 32u) {
          usage.tempIndexed = true;
        } else {
          usage.tempMask |= (1u << reg.index);
        }
      } else if (reg.kind == D3DRegisterKind::ColorOut && reg.index < kMaxRenderTargets) {
        usage.colorMask |= (1u << reg.index);
      }
    }
  }
  return usage;
}

struct VertexInputReadUsage {
  std::array<bool, 16> reads{};
  bool indexedRead = false;
};

struct VertexOutputScratchUsage {
  u32 maxTexcoordIndex = 0;
  bool indexedTexcoordAccess = false;
};

void markVertexOutputTexcoordScratch(VertexOutputScratchUsage& usage, u32 index) {
  usage.maxTexcoordIndex = std::max(usage.maxTexcoordIndex,
                                    std::min<u32>(index, kMaxTextureStages - 1u));
}

void markVertexOutputScratchMapping(VertexOutputScratchUsage& usage,
                                    const VertexOutputMapping& mapping) {
  if (mapping.target == VertexOutputMapping::Target::Texcoord) {
    markVertexOutputTexcoordScratch(usage, mapping.index);
  }
}

VertexOutputScratchUsage collectVertexOutputScratchUsage(
    const SpirvModule& module,
    const VertexOutputSemantics& outputSemantics,
    const shaders::VSOutLayout& layout) {
  VertexOutputScratchUsage usage{};
  for (u32 index = 0; index < kMaxTextureStages; ++index) {
    if (shaders::vsoutEmitTexcoord(layout, index)) {
      markVertexOutputTexcoordScratch(usage, index);
    }
  }
  for (u32 output = 0; output < outputSemantics.size(); ++output) {
    D3DRegisterRef reg{};
    reg.kind = D3DRegisterKind::TexCoordOut;
    reg.index = output;
    if (auto mapped = vertexOutputMapping(reg, &outputSemantics)) {
      markVertexOutputScratchMapping(usage, *mapped);
    }
  }

  if (module.stage != D3DShaderStage::Vertex) {
    return usage;
  }
  for (const auto& instruction : module.instructions) {
    if (instruction.opcode == kD3DSIO_DCL || instruction.opcode == kD3DSIO_DEF ||
        instruction.opcode == kD3DSIO_DEFI || instruction.opcode == kD3DSIO_DEFB ||
        instruction.opcode == kD3DSIO_COMMENT || instruction.opcode == kD3DSIO_PHASE) {
      continue;
    }
    for (size_t i = 0; i < instruction.operands.size(); ++i) {
      const auto reg = decodeOperandRegister(instruction, i, module.stage);
      if (reg.kind != D3DRegisterKind::TexCoordOut) {
        continue;
      }
      if (reg.relAddrToken != 0u) {
        usage.indexedTexcoordAccess = true;
        usage.maxTexcoordIndex = kMaxTextureStages - 1u;
        continue;
      }
      if (auto mapped = vertexOutputMapping(reg, &outputSemantics)) {
        markVertexOutputScratchMapping(usage, *mapped);
      } else {
        markVertexOutputTexcoordScratch(usage, reg.index);
      }
    }
  }
  return usage;
}

struct VertexScratchUsage {
  u32 tempMask = 0;
  u32 texcoordMask = 0;
  bool tempIndexed = false;
  bool texcoordIndexed = false;
};

VertexScratchUsage collectVertexScratchUsage(
    const SpirvModule& module,
    const VertexOutputSemantics& outputSemantics) {
  VertexScratchUsage usage{};
  if (module.stage != D3DShaderStage::Vertex) {
    return usage;
  }
  for (const auto& instruction : module.instructions) {
    if (instruction.opcode == kD3DSIO_DCL ||
        instruction.opcode == kD3DSIO_COMMENT ||
        instruction.opcode == kD3DSIO_PHASE) {
      continue;
    }
    for (size_t i = 0; i < instruction.operands.size(); ++i) {
      if ((instruction.opcode == kD3DSIO_DEF ||
           instruction.opcode == kD3DSIO_DEFI ||
           instruction.opcode == kD3DSIO_DEFB) &&
          i > 0) {
        continue;
      }
      if ((instruction.opcode == kD3DSIO_LABEL ||
           instruction.opcode == kD3DSIO_CALL ||
           instruction.opcode == kD3DSIO_CALLNZ) &&
          i == 0) {
        continue;
      }
      const auto reg = decodeOperandRegister(instruction, i, module.stage);
      if (reg.kind == D3DRegisterKind::Temp) {
        if (reg.relAddrToken != 0u || reg.index >= 32u) {
          usage.tempIndexed = true;
        } else {
          usage.tempMask |= (1u << reg.index);
        }
      } else if (reg.kind == D3DRegisterKind::TexCoordOut) {
        if (reg.relAddrToken != 0u) {
          usage.texcoordIndexed = true;
        } else if (auto mapped = vertexOutputMapping(reg, &outputSemantics)) {
          if (mapped->target == VertexOutputMapping::Target::Texcoord) {
            usage.texcoordMask |=
                (1u << std::min<u32>(mapped->index, kMaxTextureStages - 1u));
          }
        } else {
          usage.texcoordMask |=
              (1u << std::min<u32>(reg.index, kMaxTextureStages - 1u));
        }
      }
    }
  }
  return usage;
}

VertexInputReadUsage collectVertexInputReadUsage(const SpirvModule& module) {
  VertexInputReadUsage usage{};
  if (module.stage != D3DShaderStage::Vertex) {
    return usage;
  }

  for (const auto& instruction : module.instructions) {
    switch (instruction.opcode) {
      case kD3DSIO_COMMENT:
      case kD3DSIO_PHASE:
      case kD3DSIO_DCL:
      case kD3DSIO_DEF:
      case kD3DSIO_DEFI:
      case kD3DSIO_DEFB:
        continue;
      default:
        break;
    }

    const size_t firstSource = opcodeWritesFirstOperand(instruction.opcode) ? 1u : 0u;
    for (size_t i = firstSource; i < instruction.operands.size(); ++i) {
      const auto reg = decodeOperandRegister(instruction, i, module.stage);
      if (reg.kind != D3DRegisterKind::Input) {
        continue;
      }
      if (reg.relAddrToken != 0u) {
        usage.indexedRead = true;
      }
      if (reg.index < usage.reads.size()) {
        usage.reads[reg.index] = true;
      }
    }
  }

  return usage;
}

std::string readOperandExpression(const D3DDecodedInstruction& instruction, const D3DRegisterRef& reg,
                                  const std::string& vertexInputs, const std::string& pixelInputs,
                                  bool vertexStage, bool vertexInputArray,
                                  const std::string& outPosition, const std::string& outColor,
                                  const std::string& outSecondaryColor, const std::string& outTexcoord,
                                  const std::string& outFogFactor, const std::string& outPointSize,
                                  const std::string& tempPrefix, const ConstantAccess& constants,
                                  const std::string& predicatePrefix,
                                  const VertexOutputSemantics* vertexOutputSemantics = nullptr,
                                  u32 maxTempIndex = 31u,
                                  u32 maxTexcoordIndex = kMaxTextureStages - 1u,
                                  bool tempArray = true,
                                  bool texcoordArray = true) {
  (void)instruction;
  switch (reg.kind) {
    case D3DRegisterKind::Temp:
      if (!tempArray && reg.relAddrToken == 0u) {
        return tempPrefix + std::to_string(reg.index);
      }
      if (reg.relAddrToken != 0u) {
        return tempPrefix + "[clamp(" + relAddrExpression(reg.relAddrToken) + " + " +
               std::to_string(reg.index) + ", 0, " + std::to_string(maxTempIndex) + ")]";
      }
      return tempPrefix + "[" + std::to_string(reg.index) + "]";
    case D3DRegisterKind::ConstFloat:
      if (reg.relAddrToken != 0u) {
        const std::string maxIdx = vertexStage ? std::to_string(::dxmt9::core::kMaxVertexConstants - 1u)
                                               : std::to_string(::dxmt9::core::kMaxPixelConstants - 1u);
        return constants.floatRelative("clamp(" + relAddrExpression(reg.relAddrToken) + " + "
                                       + std::to_string(reg.index) + ", 0, " + maxIdx + ")");
      }
      return constants.floatName(reg.index);
    case D3DRegisterKind::ConstInt:
      if (reg.relAddrToken != 0u) {
        return "float4(" +
               constants.intRelative("clamp(" + relAddrExpression(reg.relAddrToken) + " + "
                                     + std::to_string(reg.index) + ", 0, "
                                     + std::to_string(::dxmt9::core::kMaxIntegerConstants - 1u) + ")") +
               ")";
      }
      return "float4(" + constants.intName(reg.index) + ")";
    case D3DRegisterKind::ConstBool:
      if (reg.relAddrToken != 0u) {
        return "(" +
               constants.boolRelative("clamp(" + relAddrExpression(reg.relAddrToken) + " + "
                                      + std::to_string(reg.index) + ", 0, "
                                      + std::to_string(::dxmt9::core::kMaxBoolConstants - 1u) + ")") +
               " != 0u ? float4(1.0f) : float4(0.0f))";
      }
      return "(" + constants.boolName(reg.index) + " != 0u ? float4(1.0f) : float4(0.0f))";
    case D3DRegisterKind::Input:
      if (vertexStage) {
        if (vertexInputArray) {
          if (reg.relAddrToken != 0u) {
            return vertexInputs + "[clamp(" + relAddrExpression(reg.relAddrToken) + " + " +
                   std::to_string(reg.index) + ", 0, 15)]";
          }
          return vertexInputs + "[" + std::to_string(reg.index) + "]";
        }
        return vertexInputName(reg.index);
      }
      if (reg.index == 0) {
        return "float4(" + pixelInputs + ".color)";
      }
      if (reg.index == 1) {
        return "float4(" + pixelInputs + ".texcoord0, 0.0f, 1.0f)";
      }
      if (reg.index == 2) {
        return "float4(" + pixelInputs + ".secondaryColor)";
      }
      if (reg.index == 3) {
        return "float4(" + pixelInputs + ".fogFactor)";
      }
      return "float4(0.0f)";
    case D3DRegisterKind::RastOut:
      if (!vertexStage) {
        return "float4(0.0f)";
      }
      if (reg.index == 0) {
        return outPosition;
      }
      if (reg.index == 1) {
        return "float4(" + outFogFactor + ")";
      }
      if (reg.index == 2) {
        return "float4(" + outPointSize + ")";
      }
      return "float4(0.0f)";
    case D3DRegisterKind::AttrOut:
      if (vertexStage) {
        return reg.index == 0 ? outColor : outSecondaryColor;
      }
      return "float4(0.0f)";
    case D3DRegisterKind::TexCoordOut:
      if (vertexStage) {
        if (auto mapped = vertexOutputMapping(reg, vertexOutputSemantics)) {
          return readVertexOutputMapping(*mapped, outPosition, outColor, outSecondaryColor,
                                         outTexcoord, outFogFactor, outPointSize,
                                         maxTexcoordIndex, texcoordArray);
        }
      }
      if (!texcoordArray && reg.relAddrToken == 0u) {
        return outTexcoord + std::to_string(std::min<u32>(reg.index, maxTexcoordIndex));
      }
      return outTexcoord + "[" + std::to_string(std::min<u32>(reg.index, maxTexcoordIndex)) + "]";
    case D3DRegisterKind::ColorOut:
      if (!vertexStage) {
        return outColor + std::to_string(std::min<u32>(reg.index, kMaxRenderTargets - 1u));
      }
      return outColor;
    case D3DRegisterKind::DepthOut:
      return "float4(0.0f)";
    case D3DRegisterKind::Address:
    case D3DRegisterKind::Loop:
      if (reg.kind == D3DRegisterKind::Address) {
        return "float4(a0)";
      }
      return "float4(aL)";
    case D3DRegisterKind::MiscType:
      if (!vertexStage && reg.index == 0) {
        return pixelPositionExpression(pixelInputs);
      }
      if (!vertexStage && reg.index == 1) {
        return "float4(frontFacing ? 1.0f : -1.0f)";
      }
      return "float4(0.0f)";
    case D3DRegisterKind::Sampler:
    case D3DRegisterKind::Unknown:
      return "float4(0.0f)";
    case D3DRegisterKind::Predicate:
      return "(" + predicatePrefix + "[" + std::to_string(reg.index) + "] ? float4(1.0f) : float4(0.0f))";
  }
  return "float4(0.0f)";
}

std::string decodeOperandToken(const u32 token, D3DShaderStage stage, bool destination) {
  D3DRegisterRef reg = decodeRegisterRef(token, stage);
  std::string name = registerName(reg, stage, destination);
  if (destination && tokenHasRelativeAddressing(token)) {
    name += "[]";
  }
  return name;
}

void emitConstantBindings(std::ostringstream& out, bool vertexStage, const ConstantUsage& usage,
                          const ConstantAccess& access) {
  // Constant pointers route to the per-stage category buffer (VsConsts at slot 0
  // for vertex, PsConsts at slot 0 for fragment). See specs/backend/draw-uniforms.
  //
  // H226 — per category:
  //   direct (no relative reads, no runtime writes; DEF-only or read-only):
  //     no local register file at all. Use sites read the bound buffer in
  //     place; DEF/DEFI/DEFB literals hoist here as immutable locals so
  //     defs win over runtime constants at every use site, matching the
  //     legacy array-overwrite semantics for well-formed bytecode (D3D9
  //     places all defs ahead of code).
  //   relative reads without any write: constant pointer alias (legacy).
  //   relative reads with DEF-only writes, DEF count within
  //     kMaxDefSelectRegisters: constant pointer alias plus hoisted DEF
  //     literals; relative read sites select the literal when the dynamic
  //     index hits a DEF'd register (H226 follow-up — see ConstantAccess).
  //   runtime writes (or over-cap DEF counts alongside relative reads):
  //     materialized mutable array + copy loop (legacy); body writes
  //     mutate the copy.
  const char* container = vertexStage ? "vsConsts" : "psConsts";
  const char* floatMember = vertexStage ? "vsFloatConst" : "psFloatConst";
  const char* intMember = vertexStage ? "vsIntConst" : "psIntConst";

  const u32 floatCount = usage.hasIndexedFloat
                             ? constantRegisterMaxIndex(D3DRegisterKind::ConstFloat, vertexStage) + 1u
                             : usage.floatCount;
  const u32 intCount = usage.hasIndexedInt
                           ? constantRegisterMaxIndex(D3DRegisterKind::ConstInt, vertexStage) + 1u
                           : usage.intCount;
  const u32 boolCount = usage.hasIndexedBool
                            ? constantRegisterMaxIndex(D3DRegisterKind::ConstBool, vertexStage) + 1u
                            : usage.boolCount;

  if (access.directFloat) {
    for (const auto& [index, literal] : access.floatDefs) {
      out << "  const float4 " << floatDefLocalName(index) << " = " << literal << ";\n";
    }
  } else if (!access.materializedFloat) {
    if (!access.vsBankedFloat) {
      out << "  constant float4* cFloat = " << container << "." << floatMember << ";\n";
    }
    for (const auto& [index, literal] : access.floatDefs) {
      out << "  const float4 " << floatDefLocalName(index) << " = " << literal << ";\n";
    }
  } else {
    out << "  float4 cFloat[" << std::max(1u, floatCount) << "];\n";
    if (access.vsBankedFloat) {
      out << "  for (uint i = 0; i < " << floatCount
          << "; ++i) { cFloat[i] = dxmt9_read_vs_bank(abuf, i); }\n";
    } else {
      out << "  for (uint i = 0; i < " << floatCount << "; ++i) { cFloat[i] = "
          << container << "." << floatMember << "[i]; }\n";
    }
  }
  if (access.directInt) {
    for (const auto& [index, literal] : access.intDefs) {
      out << "  const int4 " << intDefLocalName(index) << " = " << literal << ";\n";
    }
  } else if (access.selectIntDefs || (!usage.intDefWrite && !usage.intRuntimeWrite)) {
    out << "  constant int4* cInt = " << container << "." << intMember << ";\n";
    for (const auto& [index, literal] : access.intDefs) {
      out << "  const int4 " << intDefLocalName(index) << " = " << literal << ";\n";
    }
  } else {
    out << "  int4 cInt[" << std::max(1u, intCount) << "];\n";
    out << "  for (uint i = 0; i < " << intCount << "; ++i) { cInt[i] = "
        << container << "." << intMember << "[i]; }\n";
  }
  if (!access.useMaterializedBool) {
    for (const auto& [index, literal] : access.boolDefs) {
      out << "  const uint " << boolDefLocalName(index) << " = " << literal << ";\n";
    }
  } else {
    out << "  uint cBool[" << std::max(1u, boolCount) << "];\n";
    out << "  for (uint i = 0; i < " << boolCount << "; ++i) { cBool[i] = ("
        << access.boolMaskExpr << " >> i) & 1u; }\n";
  }
}

void emitPredicateBindings(std::ostringstream& out, bool usesPredicateRegisters) {
  if (!usesPredicateRegisters) {
    return;
  }
  out << "  bool p[" << kMaxBoolConstants << "];\n";
  out << "  for (uint i = 0; i < " << kMaxBoolConstants << "; ++i) { p[i] = false; }\n";
}

std::string readPixelInputSemanticExpression(const PixelInputSemantic& semantic,
                                             const std::string& pixelInputs,
                                             u32 fallbackTexcoordIndex,
                                             bool castStageInTexcoord) {
  switch (semantic.usage) {
    case kD3DDeclUsagePosition:
    case kD3DDeclUsagePositionT:
      return pixelPositionExpression(pixelInputs);
    case kD3DDeclUsagePSize:
      return "float4(" + pixelInputs + ".pointSize)";
    case kD3DDeclUsageTexcoord:
      return texcoordInputExpression(pixelInputs, semantic.usageIndex,
                                     castStageInTexcoord);
    case kD3DDeclUsageColor:
      if (semantic.usageIndex == 0) {
        return "float4(" + pixelInputs + ".color)";
      }
      if (semantic.usageIndex == 1) {
        return "float4(" + pixelInputs + ".secondaryColor)";
      }
      break;
    case kD3DDeclUsageFog:
      return "float4(" + pixelInputs + ".fogFactor)";
    default:
      break;
  }
  return texcoordInputExpression(pixelInputs, fallbackTexcoordIndex,
                                 castStageInTexcoord);
}

std::string readPixelInputFallbackExpression(u32 index, const std::string& pixelInputs) {
  if (index == 0) {
    return "float4(" + pixelInputs + ".color)";
  }
  if (index == 1) {
    return "float4(" + pixelInputs + ".secondaryColor)";
  }
  if (index == 3) {
    return "float4(" + pixelInputs + ".fogFactor)";
  }
  return "float4(0.0f)";
}

void markCentroidInput(ShaderPreludeOptions& options,
                       const PixelInputSemantic& semantic,
                       u32 fallbackTexcoordIndex) {
  if (!semantic.centroid) {
    return;
  }
  switch (semantic.usage) {
    case kD3DDeclUsageTexcoord:
      if (semantic.usageIndex < kMaxTextureStages) {
        options.centroidTexcoordMask |= 1u << semantic.usageIndex;
      }
      return;
    case kD3DDeclUsageColor:
      if (semantic.usageIndex == 0u) {
        options.centroidColor = true;
        return;
      }
      if (semantic.usageIndex == 1u) {
        options.centroidSecondaryColor = true;
        return;
      }
      break;
    case kD3DDeclUsageFog:
      options.centroidFogFactor = true;
      return;
    case kD3DDeclUsagePosition:
    case kD3DDeclUsagePositionT:
    case kD3DDeclUsagePSize:
      return;
    default:
      break;
  }
  if (fallbackTexcoordIndex < kMaxTextureStages) {
    options.centroidTexcoordMask |= 1u << fallbackTexcoordIndex;
  }
}

ShaderPreludeOptions makePreludeOptions(const SpirvModule& module,
                                        const ShaderSourceContext& context,
                                        bool vertex) {
  ShaderPreludeOptions options;
  options.withClipDistances = context.clipPlaneMask != 0;
  options.vsOutLayout = context.vsOutLayout;
  options.halfVSOut = context.enableHalfVSOut;
  if (vertex) {
    return options;
  }
  const auto semantics = collectPixelInputSemantics(module);
  for (u32 index = 0; index < semantics.size(); ++index) {
    if (semantics[index].valid) {
      markCentroidInput(options, semantics[index], index);
    }
  }
  return options;
}

void markTexcoord(shaders::VSOutLayout& layout, u32 index) {
  if (index < kMaxTextureStages) {
    layout.texcoordMask |= 1u << index;
  }
}

void markPixelSemanticRead(shaders::VSOutLayout& layout,
                           const PixelInputSemantic& semantic,
                           u32 fallbackTexcoordIndex) {
  switch (semantic.usage) {
    case kD3DDeclUsagePSize:
      layout.pointSize = true;
      return;
    case kD3DDeclUsageTexcoord:
      markTexcoord(layout, semantic.usageIndex);
      return;
    case kD3DDeclUsageColor:
      if (semantic.usageIndex == 0u) {
        layout.color = true;
      } else if (semantic.usageIndex == 1u) {
        layout.secondaryColor = true;
      }
      return;
    case kD3DDeclUsageFog:
      layout.fogFactor = true;
      return;
    case kD3DDeclUsagePosition:
    case kD3DDeclUsagePositionT:
      return;
    default:
      markTexcoord(layout, fallbackTexcoordIndex);
      return;
  }
}

void markPixelInputTokenRead(shaders::VSOutLayout& layout,
                             u32 token,
                             const PixelInputSemantics& semantics) {
  const u32 type = decodeRegisterType(token);
  const u32 index = decodeRegisterIndex(token);
  switch (type) {
    case kD3DSPR_INPUT:
      if (index < semantics.size() && semantics[index].valid) {
        markPixelSemanticRead(layout, semantics[index], index);
        return;
      }
      // SM1.x and undeclared-input fallbacks used by readOperandExpression /
      // readPixelInputExpression. Mark conservatively when the historical
      // fallback maps are ambiguous.
      if (index == 0u) {
        layout.color = true;
      } else if (index == 1u) {
        markTexcoord(layout, 0u);
        layout.secondaryColor = true;
      } else if (index == 2u) {
        layout.secondaryColor = true;
      } else if (index == 3u) {
        layout.fogFactor = true;
      } else {
        markTexcoord(layout, index);
      }
      return;
    case kD3DSPR_ADDR:
      markTexcoord(layout, index);
      return;
    case kD3DSPR_RASTOUT:
      if (index == 1u) {
        layout.fogFactor = true;
      } else if (index == 2u) {
        layout.pointSize = true;
      }
      return;
    default:
      return;
  }
}

size_t sourceOperandBegin(const D3DDecodedInstruction& instruction) {
  size_t sourceBegin = opcodeWritesFirstOperand(instruction.opcode) ? 1u : 0u;
  switch (instruction.opcode) {
    case kD3DSIO_IF:
    case kD3DSIO_IFC:
    case kD3DSIO_BREAKP:
    case kD3DSIO_TEXDEPTH:
      sourceBegin = 0u;
      break;
    case kD3DSIO_LOOP:
      sourceBegin = instruction.operands.size() > 1u ? 1u : 0u;
      break;
    case kD3DSIO_REP:
      sourceBegin = 0u;
      break;
    case kD3DSIO_DEF:
    case kD3DSIO_DEFI:
    case kD3DSIO_DEFB:
    case kD3DSIO_DCL:
    case kD3DSIO_LABEL:
    case kD3DSIO_CALL:
      sourceBegin = instruction.operands.size();
      break;
    default:
      break;
  }
  return sourceBegin;
}

shaders::VSOutLayout collectFragmentVaryingLiveness(const SpirvModule& module,
                                                       bool includeFogTail = true) {
  auto layout = shaders::minimalVSOutLayout();
  if (module.stage != D3DShaderStage::Pixel) {
    return layout;
  }

  const auto semantics = collectPixelInputSemantics(module);
  for (const auto& instruction : module.instructions) {
    const size_t begin = sourceOperandBegin(instruction);
    for (size_t i = begin; i < instruction.operands.size(); ++i) {
      markPixelInputTokenRead(layout, instruction.operands[i], semantics);
    }
    if (module.major == 1u && isTextureSampleOpcode(instruction.opcode) &&
        !instruction.operands.empty()) {
      markPixelInputTokenRead(layout, instruction.operands[0], semantics);
    }
  }

  // Only keep fogFactor for the fragment tail when fog can actually be emitted.
  if (includeFogTail) {
    layout.fogFactor = true;
  }

  if (const char* mode = std::getenv("DXMT_DEBUG_FRAGMENT_MODE");
      mode && mode[0] != '\0') {
    if (std::strcmp(mode, "uv") == 0 ||
        std::strcmp(mode, "uv_saturate") == 0 ||
        std::strcmp(mode, "tex0_uv") == 0 ||
        std::strcmp(mode, "tex0_uv_clamp") == 0 ||
        std::strcmp(mode, "tex0_uv_flip") == 0) {
      markTexcoord(layout, 0u);
    }
  }
  return layout;
}

std::string readPixelInputExpression(u32 token,
                                     const std::string& pixelInputs,
                                     const PixelInputSemantics& semantics,
                                     bool castStageInTexcoord) {
  const u32 type = decodeRegisterType(token);
  const u32 index = decodeRegisterIndex(token);
  switch (type) {
    case kD3DSPR_INPUT:
      if (index < semantics.size() && semantics[index].valid) {
        return readPixelInputSemanticExpression(semantics[index], pixelInputs, index,
                                                castStageInTexcoord);
      }
      break;
    case kD3DSPR_ADDR:
      return texcoordInputExpression(pixelInputs, index, castStageInTexcoord);
    case kD3DSPR_RASTOUT:
      if (index == 0) {
        return pixelPositionExpression(pixelInputs);
      }
      if (index == 1) {
        return "float4(" + pixelInputs + ".fogFactor)";
      }
      if (index == 2) {
        return "float4(" + pixelInputs + ".pointSize)";
      }
      break;
    case kD3DSPR_MISCTYPE:
      if (index == 0) {
        return pixelPositionExpression(pixelInputs);
      }
      break;
    default:
      break;
  }

  return readPixelInputFallbackExpression(index, pixelInputs);
}

TextureType samplerTextureType(const SpirvModule& module,
                               const ShaderSourceContext& context,
                               u32 sampler) {
  if (sampler >= kMaxSamplers) {
    return TextureType::TwoD;
  }
  if (module.major >= 2u) {
    return module.samplerTextureTypes[sampler];
  }
  return sampler < context.textureTypes.size() ? context.textureTypes[sampler] : TextureType::TwoD;
}

// R-BACK-12.22..12.26 (resource-array sub-mode) — fragment-stage
// eligibility. The slot-30 argbuf texture array is homogeneously
// `texture2d<float>` (the host MTLArgumentEncoder descriptor table is a
// single shape per queue), so a fragment that samples a cube or volume
// texture cannot alias `tex<stage>` off `abuf.textures[stage]` without a
// type mismatch. Such shaders fall back to the constants-only hybrid
// prelude + the direct [[texture(N)]] lane — characterized limitation;
// the main session's cube/volume readback exercises this fallback, not
// the argbuf array path. Returns true iff every USED fragment sampler is
// a 2D (or 2D-array) texture.
bool pixelResourceArrayEligible(const SpirvModule& module,
                                const ShaderSourceContext& context,
                                const std::array<bool, kMaxSamplers>& samplerUsage) {
  for (u32 stage = 0; stage < kMaxSamplers; ++stage) {
    if (!samplerUsage[stage]) {
      continue;
    }
    if ((context.sampledDepthTextureMask & (1u << stage)) != 0u) {
      // The argument-buffer texture array is a color texture2d ABI. Depth
      // resources must stay on the direct depth2d binding lane.
      return false;
    }
    if ((context.fetch4SamplerMask & (1u << stage)) != 0u) {
      // FETCH4 depth formats retain their validated direct texture/gather
      // compatibility path. The homogeneous color resource array cannot
      // express that exception safely, so FETCH4 remains direct as a whole.
      return false;
    }
    if (stage >= shaders::kArgbufResourceArrayStageCount) {
      // Only s0..s7 ride the argbuf array; a higher stage keeps the shader
      // on the direct lane.
      return false;
    }
    const auto type = samplerTextureType(module, context, stage);
    if (type != TextureType::TwoD && type != TextureType::Array2D) {
      return false;
    }
  }
  return true;
}

std::string textureTypeName(TextureType type, bool depth = false) {
  if (depth && type == TextureType::TwoD) {
    return "depth2d<float>";
  }
  switch (type) {
    case TextureType::Cube:
      return "texturecube<float>";
    case TextureType::Volume:
      return "texture3d<float>";
    case TextureType::TwoD:
    case TextureType::Array2D:
    default:
      return "texture2d<float>";
  }
}

std::string sampleCoordExpression(TextureType type, const std::string& coord, bool flip2D) {
  switch (type) {
    case TextureType::Cube:
    case TextureType::Volume:
      return "(" + coord + ").xyz";
    case TextureType::TwoD:
    case TextureType::Array2D:
    default:
      if (flip2D) {
        return "float2((" + coord + ").x, 1.0f - (" + coord + ").y)";
      }
      return "(" + coord + ").xy";
  }
}

std::string textureGradientExpression(TextureType type,
                                      const std::string& ddx,
                                      const std::string& ddy) {
  switch (type) {
    case TextureType::Cube:
      return "gradientcube((" + ddx + ").xyz, (" + ddy + ").xyz)";
    case TextureType::Volume:
      return "gradient3d((" + ddx + ").xyz, (" + ddy + ").xyz)";
    case TextureType::TwoD:
    case TextureType::Array2D:
    default:
      return "gradient2d((" + ddx + ").xy, (" + ddy + ").xy)";
  }
}

std::string fetch4SampleExpression(u32 sampler,
                                   const std::string& coord,
                                   bool flip2D) {
  const std::string texture = "tex" + std::to_string(sampler);
  // D3D9 ATI FETCH4 returns the four neighboring red samples in D3D's
  // B,G,R,A ordering. The small inward-biased half-texel offset is the DXVK
  // compatibility rule that avoids the visible grid on shadow textures.
  const std::string sampleCoord = sampleCoordExpression(TextureType::TwoD, coord, flip2D);
  return texture + ".gather(samp" + std::to_string(sampler) + ", " + sampleCoord +
         " + float2(0.498046875f) / float2(" + texture + ".get_width(), " +
         texture + ".get_height()), int2(0), component::x).zxyw";
}

void emitFragmentTextureArguments(std::ostringstream& out,
                                  const std::array<bool, kMaxSamplers>& samplerUsage,
                                  const SpirvModule& module,
                                  const ShaderSourceContext& context) {
  bool first = true;
  for (u32 stage = 0; stage < kMaxSamplers; ++stage) {
    if (!samplerUsage[stage]) {
      continue;
    }
    if (!first) {
      out << ", ";
    }
    first = false;
    const auto type = samplerTextureType(module, context, stage);
    const bool depth = type == TextureType::TwoD &&
                       (context.sampledDepthTextureMask & (1u << stage)) != 0u;
    out << textureTypeName(type, depth) << " tex" << stage
        << " [[texture(" << stage << ")]], "
        << "sampler samp" << stage << " [[sampler(" << stage << ")]]";
  }
}

std::array<bool, kMaxVertexTextureSamplers> collectVertexSamplerUsage(const SpirvModule& module) {
  std::array<bool, kMaxVertexTextureSamplers> usage{};
  if (module.stage != D3DShaderStage::Vertex) {
    return usage;
  }
  for (const auto& instruction : module.instructions) {
    if (!isTextureSampleOpcode(instruction.opcode)) {
      continue;
    }
    const u32 sampler = textureSamplerIndex(instruction, module.stage);
    if (sampler < usage.size()) {
      usage[sampler] = true;
    }
  }
  return usage;
}

void emitVertexTextureArguments(std::ostringstream& out,
                                const std::array<bool, kMaxVertexTextureSamplers>& samplerUsage,
                                const SpirvModule& module,
                                const ShaderSourceContext& context) {
  for (u32 stage = 0; stage < kMaxVertexTextureSamplers; ++stage) {
    if (!samplerUsage[stage]) {
      continue;
    }
    out << "                     " << textureTypeName(samplerTextureType(module, context, stage))
        << " tex" << stage << " [[texture(" << stage << ")]], "
        << "sampler samp" << stage << " [[sampler(" << stage << ")]],\n";
  }
}

bool pixelUsesVFaceInput(const SpirvModule& module) {
  if (module.stage != D3DShaderStage::Pixel) {
    return false;
  }
  for (const auto& instruction : module.instructions) {
    for (size_t i = 0; i < instruction.operands.size(); ++i) {
      if (instruction.opcode == kD3DSIO_DCL && i == 0) {
        continue;
      }
      if ((instruction.opcode == kD3DSIO_DEF ||
           instruction.opcode == kD3DSIO_DEFI ||
           instruction.opcode == kD3DSIO_DEFB) &&
          i > 0) {
        continue;
      }
      if ((instruction.opcode == kD3DSIO_LABEL ||
           instruction.opcode == kD3DSIO_CALL ||
           instruction.opcode == kD3DSIO_CALLNZ) &&
          i == 0) {
        continue;
      }
      const auto reg = decodeRegisterRef(instruction.operands[i], module.stage);
      if (reg.kind == D3DRegisterKind::MiscType && reg.index == 1) {
        return true;
      }
    }
  }
  return false;
}

std::string translateSpirvToMsl(const SpirvModule& module,
                                const ShaderSourceContext& context,
                                bool vertex) {
  std::ostringstream out;
  const bool argbufHybrid = context.argbufHybridMode;
  // R-BACK-12.22..12.26 (resource-array sub-mode) — decide the fragment
  // resource-array eligibility BEFORE emitting the prelude (the extended
  // ArgbufLayout with texture/sampler arrays must replace the 4-pointer
  // form). Only the fragment stage rides the argbuf texture array; the
  // vertex stage keeps its direct vertex-texture lane. Cube/volume / s8+
  // shaders fall back to the constants-only hybrid prelude (see
  // pixelResourceArrayEligible).
  const bool fragmentArgbufResourceArray = [&] {
    if (vertex || !argbufHybrid || !context.argbufResourceArray) {
      return false;
    }
    const auto usage = collectPixelSamplerUsage(module, context);
    const bool anyUsed =
        std::any_of(usage.begin(), usage.end(), [](bool u) { return u; });
    return anyUsed && pixelResourceArrayEligible(module, context, usage);
  }();
  const auto preludeOptions = makePreludeOptions(module, context, vertex);
  if (fragmentArgbufResourceArray) {
    out << makeShaderPreludeArgbufResourceArray(preludeOptions);
  } else if (argbufHybrid) {
    out << makeShaderPreludeArgbufHybrid(preludeOptions);
  } else {
    out << makeShaderPrelude(preludeOptions);
  }
  if (vertex) {
    const auto inputLayout = decodeVertexShaderInputLayout(module, context);
    const auto inputReadUsage = collectVertexInputReadUsage(module);
    const bool useVertexInputArray = inputReadUsage.indexedRead;
    bool needsVertexFetch = false;
    bool allStageInSupported = true;
    if (inputLayout) {
      for (size_t i = 0; i < inputLayout->inputs.size(); ++i) {
        if ((useVertexInputArray || inputReadUsage.reads[i]) && inputLayout->inputs[i].valid) {
          needsVertexFetch = true;
          if (!shaders::vertexFormatInfo(static_cast<std::uint8_t>(inputLayout->inputs[i].type)).supported) {
            allStageInSupported = false;
          }
        }
      }
    }
    const bool useStageIn =
        context.useStageInVertexFetch && needsVertexFetch && allStageInSupported &&
        !::dxmt9::debug::forceFullscreenVertexShader();
    if (useStageIn) {
      out << "struct VSIn {\n";
      for (size_t i = 0; i < inputLayout->inputs.size(); ++i) {
        const auto& binding = inputLayout->inputs[i];
        if (!binding.valid || (!useVertexInputArray && !inputReadUsage.reads[i])) {
          continue;
        }
        const auto info = shaders::vertexFormatInfo(static_cast<std::uint8_t>(binding.type));
        out << "  " << info.mslType << " a" << i << " [[attribute(" << i << ")]];\n";
      }
      out << "};\n";
    }
    const auto outputSemantics = collectVertexOutputSemantics(module);
    [[maybe_unused]] const auto outputScratchUsage =
        collectVertexOutputScratchUsage(module, outputSemantics, context.vsOutLayout);
    const auto scratchUsage = collectVertexScratchUsage(module, outputSemantics);
    const bool useTempArray = scratchUsage.tempIndexed;
    const bool useTexcoordArray = scratchUsage.texcoordIndexed;
    const u32 texcoordScratchCount = kMaxTextureStages;
    const u32 texcoordScratchMaxIndex = texcoordScratchCount - 1u;
    const auto vertexSamplerUsage = collectVertexSamplerUsage(module);
    const bool traceShaderInputs = [] {
      const char* env = std::getenv("DXMT_TRACE_SHADER_INPUTS");
      return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
    }();
    if (traceShaderInputs) {
      std::ostringstream trace;
      trace << "[dxmt9-shader] vertex inputs";
      for (const auto& instruction : module.instructions) {
        if (instruction.opcode != kD3DSIO_DCL || instruction.operands.size() < 2) {
          continue;
        }
        const u32 semanticToken = instruction.operands[0];
        const auto dst = decodeRegisterRef(instruction.operands[1], module.stage);
        trace << " dcl(v" << dst.index
              << ":usage=" << ((semanticToken & kD3DSP_DCL_USAGE_MASK) >> kD3DSP_DCL_USAGE_SHIFT)
              << ",idx=" << ((semanticToken & kD3DSP_DCL_USAGEINDEX_MASK) >> kD3DSP_DCL_USAGEINDEX_SHIFT)
              << ",tok=0x" << std::hex << semanticToken << ",reg=0x" << instruction.operands[1] << std::dec << ")";
      }
      if (inputLayout) {
        trace << " mapped";
        for (size_t i = 0; i < inputLayout->inputs.size(); ++i) {
          const auto& binding = inputLayout->inputs[i];
          if (!binding.valid) {
            continue;
          }
          trace << " v" << i << "->s" << binding.stream
                << "/off" << binding.offset << "/type" << binding.type
                << "/usage" << binding.usage << ":" << binding.usageIndex;
        }
      } else {
        trace << " mapped=none";
      }
      trace << " outputs";
      bool hasOutput = false;
      for (size_t i = 0; i < outputSemantics.size(); ++i) {
        const auto& semantic = outputSemantics[i];
        if (!semantic.valid) {
          continue;
        }
        hasOutput = true;
        trace << " o" << i << "->usage" << semantic.usage << ":" << semantic.usageIndex;
      }
      if (!hasOutput) {
        trace << "=none";
      }
      std::fprintf(stderr, "%s\n", trace.str().c_str());
      std::fflush(stderr);
    }
    if (argbufHybrid) {
      // R-BACK-12.22..12.26 MSL routing — single argbuf at slot 30
      // replaces slots 0/3. Vertex stream and DrawVolatile stay direct
      // (spec.md §11.4). Re-alias `vsConsts`/`ffpVs` references off
      // the argbuf so downstream emission continues to read by name.
      out << "vertex VSOut dxmt9_vs(uint vid [[vertex_id]],\n";
      out << "                     uint iid [[instance_id]],\n";
      if (useStageIn) {
        out << "                     VSIn stageIn [[stage_in]],\n";
      }
      out << "                     constant ArgbufLayout& abuf [[buffer("
          << kArgbufHybridBindSlot << ")]],\n";
      if (!useStageIn) {
        out << "                     device const uchar* stream0 [[buffer(1)]],\n";
        emitExtraVertexStreamParameters(out, inputLayout);
      }
      emitVertexTextureArguments(out, vertexSamplerUsage, module, context);
      out << "                     constant DrawVolatile& drawVolatile [[buffer(5)]]) {\n";
      out << "  constant VsConsts& vsConsts = *abuf.vsConsts;\n";
      out << "  constant ProgVsFixupConsts& ffpVs = *reinterpret_cast<constant ProgVsFixupConsts*>(abuf.ffpVs);\n";
    } else {
      out << "vertex VSOut dxmt9_vs(uint vid [[vertex_id]],\n";
      out << "                     uint iid [[instance_id]],\n";
      if (useStageIn) {
        out << "                     VSIn stageIn [[stage_in]],\n";
      }
      out << "                     constant VsConsts& vsConsts [[buffer(0)]],\n";
      if (!useStageIn) {
        out << "                     device const uchar* stream0 [[buffer(1)]],\n";
        emitExtraVertexStreamParameters(out, inputLayout);
      }
      out << "                     constant ProgVsFixupConsts& ffpVs [[buffer(3)]],\n";
      emitVertexTextureArguments(out, vertexSamplerUsage, module, context);
      out << "                     constant DrawVolatile& drawVolatile [[buffer(5)]]) {\n";
    }
    out << "  VSOut out;\n";
    out << "  float2 dxmt9_positions[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };\n";
    out << "  float4 outPosition = float4(dxmt9_positions[vid % 3], 0.0, 1.0);\n";
    out << "  float4 outColor = float4(1.0f);\n";
    out << "  float4 outSecondaryColor = float4(0.0f);\n";
    if (useTexcoordArray) {
      out << "  float4 outTexcoord[" << texcoordScratchCount << "];\n";
      out << "  for (uint i = 0; i < " << texcoordScratchCount
          << "u; ++i) { outTexcoord[i] = float4(0.0f, 0.0f, 0.0f, 1.0f); }\n";
    } else {
      for (u32 i = 0; i < texcoordScratchCount; ++i) {
        if ((scratchUsage.texcoordMask & (1u << i)) != 0u) {
          out << "  float4 outTexcoord" << i << " = float4(0.0f, 0.0f, 0.0f, 1.0f);\n";
        }
      }
    }
    out << "  float4 ignoredTexcoord = float4(0.0f);\n";
    out << "  float outFogFactor = 1.0f;\n";
    // D3D9 applies D3DRS_POINTSIZE when the programmable VS does not
    // write oPts. A shader write replaces this seed, and both paths share
    // the mandatory POINTSIZE_MIN/MAX post-transform clamp below.
    out << "  float outPointSize = ffpVs.pointSize;\n";
    if (::dxmt9::debug::forceFullscreenVertexShader()) {
      out << "  out.position = outPosition;\n";
      if (shaders::vsoutEmitColor(context.vsOutLayout)) {
        out << "  out.color = " << vsoutFloat4Write(context, "outColor") << ";\n";
      }
      if (shaders::vsoutEmitSecondaryColor(context.vsOutLayout)) {
        out << "  out.secondaryColor = "
            << vsoutFloat4Write(context, "outSecondaryColor") << ";\n";
      }
      for (size_t i = 0; i < kMaxTextureStages; ++i) {
        if (!shaders::vsoutEmitTexcoord(context.vsOutLayout, i)) continue;
        const std::string srcExpr =
            useTexcoordArray ? ("outTexcoord[" + std::to_string(i) + "]")
                             : "float4(0.0f, 0.0f, 0.0f, 1.0f)";
        out << "  out.texcoord" << i << " = "
            << vsoutFloat4Write(context, srcExpr)
            << ";\n";
      }
      if (shaders::vsoutEmitFogFactor(context.vsOutLayout)) {
        out << "  out.fogFactor = " << vsoutFloatWrite(context, "outFogFactor")
            << ";\n";
      }
      if (shaders::vsoutEmitPointSize(context.vsOutLayout)) {
        out << "  out.pointSize = clamp(outPointSize, ffpVs.pointSizeMin, ffpVs.pointSizeMax);\n";
      }
      if (context.clipPlaneMask != 0) {
        // Translated D3D-bytecode VS path that did not write any clip
        // distance: seed the Apple-only `[[clip_distance]]` slot with +1
        // so disabled planes don't accidentally discard fragments.
        out << "  out.clipDistance0 = 1.0f;\n";
      }
      out << "  return out;\n";
      out << "}\n";
      out << "// decoded d3d hash " << module.hash << "\n";
      return out.str();
    }
    auto emitVertexInputLoad = [&](const VertexInputBinding& binding, const std::string& target) {
      const std::string streamName = vertexStreamName(binding.stream);
      const std::string baseName = vertexStreamBaseName(binding.stream);
      switch (binding.type) {
        case kD3DDeclTypeFloat1:
          out << "  " << target << " = float4(dxmt9_load_f32(" << streamName << ", " << baseName << " + " << binding.offset
              << "u), 0.0f, 0.0f, 1.0f);\n";
          break;
        case kD3DDeclTypeFloat2:
          out << "  " << target << " = float4(dxmt9_load_f32x2(" << streamName << ", " << baseName << " + " << binding.offset
              << "u), 0.0f, 1.0f);\n";
          break;
        case kD3DDeclTypeFloat3:
          out << "  " << target << " = float4(dxmt9_load_f32x3(" << streamName << ", " << baseName << " + " << binding.offset
              << "u), 1.0f);\n";
          break;
        case kD3DDeclTypeFloat4:
          out << "  " << target << " = dxmt9_load_f32x4(" << streamName << ", " << baseName << " + " << binding.offset << "u);\n";
          break;
        case kD3DDeclTypeD3DColor:
          out << "  " << target << " = dxmt9_load_d3dcolor(" << streamName << ", " << baseName << " + " << binding.offset << "u);\n";
          break;
        case kD3DDeclTypeUByte4:
          out << "  " << target << " = dxmt9_load_u8x4(" << streamName << ", " << baseName << " + " << binding.offset << "u);\n";
          break;
        case kD3DDeclTypeShort2:
          out << "  " << target << " = float4(dxmt9_load_i16x2(" << streamName << ", " << baseName << " + " << binding.offset
              << "u), 0.0f, 1.0f);\n";
          break;
        case kD3DDeclTypeShort4:
          out << "  " << target << " = dxmt9_load_i16x4(" << streamName << ", " << baseName << " + " << binding.offset << "u);\n";
          break;
        case kD3DDeclTypeUByte4N:
          out << "  " << target << " = dxmt9_load_u8x4_unorm(" << streamName << ", " << baseName << " + " << binding.offset << "u);\n";
          break;
        case kD3DDeclTypeShort2N:
          out << "  " << target << " = float4(dxmt9_load_i16x2_snorm(" << streamName << ", " << baseName << " + " << binding.offset
              << "u), 0.0f, 1.0f);\n";
          break;
        case kD3DDeclTypeShort4N:
          out << "  " << target << " = dxmt9_load_i16x4_snorm(" << streamName << ", " << baseName << " + " << binding.offset << "u);\n";
          break;
        case kD3DDeclTypeUShort2N:
          out << "  " << target << " = float4(dxmt9_load_u16x2_unorm(" << streamName << ", " << baseName << " + " << binding.offset
              << "u), 0.0f, 1.0f);\n";
          break;
        case kD3DDeclTypeUShort4N:
          out << "  " << target << " = dxmt9_load_u16x4_unorm(" << streamName << ", " << baseName << " + " << binding.offset << "u);\n";
          break;
        case kD3DDeclTypeUDec3:
          out << "  " << target << " = dxmt9_load_udec3(" << streamName << ", " << baseName << " + " << binding.offset << "u);\n";
          break;
        case kD3DDeclTypeDec3N:
          out << "  " << target << " = dxmt9_load_dec3n(" << streamName << ", " << baseName << " + " << binding.offset << "u);\n";
          break;
        case kD3DDeclTypeFloat16_2:
          out << "  " << target << " = float4(dxmt9_load_f16x2(" << streamName << ", " << baseName << " + " << binding.offset
              << "u), 0.0f, 1.0f);\n";
          break;
        case kD3DDeclTypeFloat16_4:
          out << "  " << target << " = dxmt9_load_f16x4(" << streamName << ", " << baseName << " + " << binding.offset << "u);\n";
          break;
        default:
          break;
      }
    };

    if (useVertexInputArray) {
      out << "  float4 vin[16];\n";
      out << "  for (uint i = 0; i < 16u; ++i) { vin[i] = float4(0.0f); }\n";
      out << "  vin[0] = float4(dxmt9_positions[vid % 3], 0.0f, 1.0f);\n";
    } else {
      for (size_t i = 0; i < inputReadUsage.reads.size(); ++i) {
        if (!inputReadUsage.reads[i]) {
          continue;
        }
        const auto binding = inputLayout ? inputLayout->inputs[i] : VertexInputBinding{};
        if (binding.valid) {
          out << "  float4 " << vertexInputName(static_cast<u32>(i)) << ";\n";
        } else if (i == 0) {
          out << "  float4 " << vertexInputName(static_cast<u32>(i))
              << " = float4(dxmt9_positions[vid % 3], 0.0f, 1.0f);\n";
        } else {
          out << "  float4 " << vertexInputName(static_cast<u32>(i)) << " = float4(0.0f);\n";
        }
      }
    }
    if (inputLayout && needsVertexFetch) {
      if (useStageIn) {
        out << "  (void)iid;\n";
        out << "  (void)drawVolatile;\n";
        for (size_t i = 0; i < inputLayout->inputs.size(); ++i) {
          const auto& binding = inputLayout->inputs[i];
          if (!binding.valid || (!useVertexInputArray && !inputReadUsage.reads[i])) {
            continue;
          }
          const std::string target =
              useVertexInputArray ? ("vin[" + std::to_string(i) + "]")
                                  : vertexInputName(static_cast<u32>(i));
          out << "  " << target << " = "
              << shaders::emitStageInToFloat4Expr(
                     static_cast<std::uint8_t>(binding.type),
                     "stageIn.a" + std::to_string(i))
              << ";\n";
        }
      } else {
        out << "  const uint stride = drawVolatile.vertexStreamStride != 0u ? drawVolatile.vertexStreamStride : "
            << inputLayout->stride << "u;\n";
        out << "  const int vertexIndex = max(0, int(vid) + drawVolatile.vertexBaseIndex);\n";
        out << "  const uint base = drawVolatile.vertexStreamOffset + uint(vertexIndex) * stride;\n";
        for (u32 stream = 1; stream < inputLayout->streamStrides.size(); ++stream) {
          if ((inputLayout->streamMask & (1u << stream)) == 0u) {
            continue;
          }
          out << "  const uint stride" << stream << " = " << inputLayout->streamStrides[stream] << "u;\n";
          out << "  const uint element" << stream
              << " = drawVolatile.streamInstanceDivisors[" << stream
              << "] != 0u ? iid / drawVolatile.streamInstanceDivisors["
              << stream << "] : uint(vertexIndex);\n";
          out << "  const uint base" << stream << " = element" << stream
              << " * stride" << stream << ";\n";
        }
        for (size_t i = 0; i < inputLayout->inputs.size(); ++i) {
          const auto& binding = inputLayout->inputs[i];
          if (!binding.valid || (!useVertexInputArray && !inputReadUsage.reads[i])) {
            continue;
          }
          const std::string target =
              useVertexInputArray ? ("vin[" + std::to_string(i) + "]")
                                  : vertexInputName(static_cast<u32>(i));
          emitVertexInputLoad(binding, target);
        }
      }
    }
	    out << "  int4 a0 = int4(0);\n";
	    out << "  int aL = 0;\n";
      auto constantUsage = collectConstantUsage(module);
      promoteIndexedConstantDestinations(constantUsage, module, true);
      const auto constantAccess = makeConstantAccess(module, true, constantUsage, argbufHybrid);
      // Scalarize non-indexed VS temps (`float4 r0 = float4(0.0f);`) so AGX can
      // promote every register into SSA without 512-byte stack frames; fall
      // back to `float4 r[32]` only when dynamic relative indexing exists.
      const u32 tempCount = 32u;
      if (useTempArray) {
        out << "  float4 r[" << tempCount << "];\n";
        out << "  for (uint i = 0; i < " << tempCount
            << "u; ++i) { r[i] = float4(0.0f); }\n";
      } else {
        for (u32 i = 0; i < tempCount; ++i) {
          if ((scratchUsage.tempMask & (1u << i)) != 0u) {
            out << "  float4 r" << i << " = float4(0.0f);\n";
          }
        }
      }
	    emitConstantBindings(out, true, constantUsage, constantAccess);
    emitPredicateBindings(out, shaderUsesPredicateRegisters(module));
    std::vector<FlowBlock> controlStack;
    std::vector<bool> callConditionalStack;
    std::vector<std::string> callReturnStack;
    for (size_t instructionIndex = 0; instructionIndex < module.instructions.size(); ++instructionIndex) {
      const auto& instruction = module.instructions[instructionIndex];
      if (instruction.opcode == kD3DSIO_COMMENT || instruction.opcode == kD3DSIO_PHASE) {
        continue;
      }
      out << "  // " << opcodeName(instruction.opcode);
      for (size_t i = 0; i < instruction.operands.size(); ++i) {
        const bool destination = i == 0;
        out << (i == 0 ? " " : ", ");
        if (instruction.opcode == kD3DSIO_DEF && i > 0) {
          out << formatFloatLiteral(std::bit_cast<f32>(instruction.operands[i]));
        } else if (instruction.opcode == kD3DSIO_DEFI && i > 0) {
          out << static_cast<i32>(instruction.operands[i]);
        } else if (instruction.opcode == kD3DSIO_DEFB && i > 0) {
          out << (instruction.operands[i] != 0u ? "true" : "false");
        } else if ((instruction.opcode == kD3DSIO_LABEL || instruction.opcode == kD3DSIO_CALL
                    || instruction.opcode == kD3DSIO_CALLNZ) && i == 0) {
          out << "label" << decodeLabelIndex(instruction.operands[i]);
        } else {
          out << decodeOperandToken(instruction.operands[i], module.stage, destination);
        }
      }
      out << "\n";

      auto readSrc = [&](size_t index) {
        if (index >= instruction.operands.size()) {
          std::ostringstream message;
          message << "missing D3D source operand"
                  << " opcode=" << opcodeName(instruction.opcode)
                  << " requestedIndex=" << index
                  << " operandCount=" << instruction.operands.size();
          throw std::runtime_error(message.str());
        }
        const auto token = instruction.operands[index];
        auto reg = decodeOperandRegister(instruction, index, module.stage);
        std::string expr = readOperandExpression(instruction, reg, "vin", "in", true,
                                                 useVertexInputArray,
                                                 "outPosition", "outColor", "outSecondaryColor", "outTexcoord",
                                                 "outFogFactor", "outPointSize", "r", constantAccess,
                                                 "p", &outputSemantics, tempCount - 1u,
                                                 texcoordScratchMaxIndex, useTempArray, useTexcoordArray);
        expr = applySwizzle(expr, decodeSwizzle(token));
        expr = applySourceModifier(std::move(expr), decodeSourceModifier(token));
        return expr;
      };

      auto readSrcScalar = [&](size_t index) {
        if (index >= instruction.operands.size()) {
          std::ostringstream message;
          message << "missing D3D source operand"
                  << " opcode=" << opcodeName(instruction.opcode)
                  << " requestedIndex=" << index
                  << " operandCount=" << instruction.operands.size();
          throw std::runtime_error(message.str());
        }
        const auto token = instruction.operands[index];
        const u32 mod = decodeSourceModifier(token);
        if (hasReplicatedSwizzle(token) && mod != 9u && mod != 10u) {
          auto reg = decodeOperandRegister(instruction, index, module.stage);
          std::string expr = readOperandExpression(instruction, reg, "vin", "in", true,
                                                   useVertexInputArray,
                                                   "outPosition", "outColor", "outSecondaryColor", "outTexcoord",
                                                   "outFogFactor", "outPointSize", "r", constantAccess,
                                                   "p", &outputSemantics, tempCount - 1u,
                                                   texcoordScratchMaxIndex, useTempArray, useTexcoordArray);
          expr = "(" + expr + ")." + componentName(decodeSwizzle(token)[0]);
          return applyScalarSourceModifier(std::move(expr), mod);
        }
        return "(" + readSrc(index) + ").x";
      };

	    auto emitMaskedAssign = [&](const std::string& target, const std::string& value, u32 mask, bool scalar = false) {
        if (!scalar && mask == 0u) {
          return;
        }
        const std::string finalValue = instruction.foldedLiteral.has_value()
            ? value
            : applyDestModifier(value, decodeDestModifier(instruction.operands.empty() ? 0u : instruction.operands[0]));
	      if (scalar) {
	        out << "  " << target << " = " << finalValue << ".x;\n";
	        return;
	      }
        if (mask == 0xfu) {
          out << "  " << target << " = " << finalValue << ";\n";
        } else {
          const auto swz = writeMaskSwizzle(mask);
          out << "  " << target << "." << swz << " = (" << finalValue << ")." << swz << ";\n";
	      }
	    };
	    auto pixelColorTarget = [](u32 index) {
	      if (index >= kMaxRenderTargets) {
	        return std::string("ignoredColor");
	      }
	      return std::string("outColor[") + std::to_string(index) + "]";
	    };
	    auto texcoordTarget = [&](u32 index) {
	      if (index >= texcoordScratchCount) {
	        return std::string("ignoredTexcoord");
	      }
	      return useTexcoordArray ? (std::string("outTexcoord[") + std::to_string(index) + "]")
	                              : (std::string("outTexcoord") + std::to_string(index));
	    };
      auto sampleCoord = [&](u32 sampler, const std::string& coord) {
        return sampleCoordExpression(samplerTextureType(module, context, sampler), coord, false);
      };
      auto emitVertexOutputAssign = [&](const D3DRegisterRef& dst, const std::string& value, u32 mask) {
        const auto mapped = vertexOutputMapping(dst, &outputSemantics);
        if (!mapped) {
          return false;
        }
        switch (mapped->target) {
          case VertexOutputMapping::Target::Position:
            emitMaskedAssign("outPosition", value, mask);
            break;
            case VertexOutputMapping::Target::Texcoord:
              emitMaskedAssign(texcoordTarget(mapped->index), value, mask);
            break;
          case VertexOutputMapping::Target::Color:
            emitMaskedAssign("outColor", value, mask);
            break;
          case VertexOutputMapping::Target::SecondaryColor:
            emitMaskedAssign("outSecondaryColor", value, mask);
            break;
          case VertexOutputMapping::Target::Fog:
            emitMaskedAssign("outFogFactor", value, mask, true);
            break;
          case VertexOutputMapping::Target::PointSize:
            emitMaskedAssign("outPointSize", value, mask, true);
            break;
        }
        return true;
      };

      auto currentGuard = [&](const D3DDecodedInstruction& guardedInstruction) {
        std::vector<std::string> terms;
        if (!callReturnStack.empty()) {
          terms.push_back("!" + callReturnStack.back());
        }
        if (guardedInstruction.predicated) {
          terms.push_back("p[0]");
        }
        return combineBooleanTerms(terms);
      };
      auto guardedCondition = [&](const D3DDecodedInstruction& guardedInstruction,
                                  const std::string& condition) {
        const auto guard = currentGuard(guardedInstruction);
        if (guard.empty()) {
          return condition;
        }
        std::vector<std::string> terms;
        terms.push_back(guard);
        terms.push_back(condition);
        return combineBooleanTerms(terms);
      };
      auto emitInstructionGuardOpen = [&] {
        const auto guard = currentGuard(instruction);
        if (guard.empty()) {
          return false;
        }
        out << "  if (" << guard << ") {\n";
        return true;
      };

      if (instruction.opcode == kDXMT9_INTERNAL_CALL_BEGIN) {
        const auto flag = "dxmt9_call_ret_" + std::to_string(instruction.controls);
        out << "  bool " << flag << " = false;\n";
        callReturnStack.push_back(flag);
        continue;
      }
      if (instruction.opcode == kDXMT9_INTERNAL_CALL_END) {
        if (callReturnStack.empty()) {
          throw std::runtime_error("internal CALL_END without CALL_BEGIN");
        }
        callReturnStack.pop_back();
        continue;
      }
      if (instruction.opcode == kDXMT9_INTERNAL_CALL_RET) {
        if (callReturnStack.empty()) {
          out << "  return out;\n";
        } else {
          out << "  " << callReturnStack.back() << " = true;\n";
        }
        continue;
      }
      if (instruction.opcode == kD3DSIO_LABEL) {
        if (instruction.operands.empty()) {
          throw std::runtime_error("LABEL requires a label operand");
        }
        out << "  // label " << decodeLabelIndex(instruction.operands[0]) << "\n";
        continue;
      }
      if (instruction.opcode == kD3DSIO_CALL) {
        if (instruction.operands.empty()) {
          throw std::runtime_error("CALL requires a label operand");
        }
        out << "  // call label " << decodeLabelIndex(instruction.operands[0]) << "\n";
        out << "  do {\n";
        callConditionalStack.push_back(false);
        continue;
      }
      if (instruction.opcode == kD3DSIO_CALLNZ) {
        if (instruction.operands.size() < 2) {
          throw std::runtime_error("CALLNZ requires a label operand and condition source");
        }
        out << "  // callnz label " << decodeLabelIndex(instruction.operands[0]) << "\n";
        out << "  if ((" << readSrc(1) << ").x != 0.0f) {\n";
        out << "  do {\n";
        callConditionalStack.push_back(true);
        continue;
      }
      if (instruction.opcode == kD3DSIO_RET) {
        if (!callConditionalStack.empty()) {
          const bool conditionalCall = callConditionalStack.back();
          callConditionalStack.pop_back();
          out << "  break;\n";
          out << "  } while (false);\n";
          if (conditionalCall) {
            out << "  }\n";
          }
        } else {
          out << "  return out;\n";
        }
        continue;
      }
      if (instruction.opcode == kD3DSIO_IF) {
        if (instruction.operands.empty()) {
          throw std::runtime_error("IF requires a condition operand");
        }
        const auto guard = currentGuard(instruction);
        out << "  if (" << guardedCondition(instruction, "(" + readSrc(0) + ").x != 0.0f") << ") {\n";
        controlStack.push_back(FlowBlock{instruction.opcode, false, guard});
        continue;
      }
      if (instruction.opcode == kD3DSIO_IFC) {
        if (instruction.operands.size() < 2) {
          throw std::runtime_error("IFC requires two source operands");
        }
        // D3DSPC_* comparison code lives in the low 4 bits of
        // `instruction.controls` (extracted from token bits 16..23 by
        // the decoder). Reuse the IF FlowBlock type so the matching
        // ELSE/ENDIF in the bytecode continues to pop correctly.
        const char* op = "==";
        switch (instruction.controls & 0xfu) {
          case 1: op = ">";  break;  // D3DSPC_GT
          case 2: op = "=="; break;  // D3DSPC_EQ
          case 3: op = ">="; break;  // D3DSPC_GE
          case 4: op = "<";  break;  // D3DSPC_LT
          case 5: op = "!="; break;  // D3DSPC_NE
          case 6: op = "<="; break;  // D3DSPC_LE
          default: op = "=="; break; // reserved (0) — treat as EQ
        }
        const auto guard = currentGuard(instruction);
        out << "  if (" << guardedCondition(instruction, "(" + readSrc(0) + ").x " + op + " (" + readSrc(1) + ").x") << ") {\n";
        controlStack.push_back(FlowBlock{kD3DSIO_IF, false, guard});
        continue;
      }
      if (instruction.opcode == kD3DSIO_ELSE) {
        if (controlStack.empty() || controlStack.back().opcode != kD3DSIO_IF || controlStack.back().sawElse) {
          throw std::runtime_error("ELSE without matching IF");
        }
        controlStack.back().sawElse = true;
        if (controlStack.back().guard.empty()) {
          out << "  } else {\n";
        } else {
          out << "  } else if (" << controlStack.back().guard << ") {\n";
        }
        continue;
      }
      if (instruction.opcode == kD3DSIO_ENDIF) {
        if (controlStack.empty() || controlStack.back().opcode != kD3DSIO_IF) {
          throw std::runtime_error("ENDIF without matching IF");
        }
        controlStack.pop_back();
        out << "  }\n";
        continue;
      }
      if (instruction.opcode == kD3DSIO_LOOP || instruction.opcode == kD3DSIO_REP) {
        if (instruction.operands.empty()) {
          throw std::runtime_error("loop requires a count operand");
        }
        const auto loopIndex = instructionIndex;
        const auto countSource = instruction.opcode == kD3DSIO_LOOP && instruction.operands.size() > 1
                                     ? readSrc(1)
                                     : readSrc(0);
        const auto countExpr = "max(0, int(round(" + countSource + ".x)))";
        const auto guard = currentGuard(instruction);
        const auto loopGuard = guard.empty() ? std::string{} : guard + " && ";
        if (instruction.opcode == kD3DSIO_LOOP) {
          out << "  for (int dxmt9_loop_" << loopIndex << " = 0, dxmt9_loopCount_" << loopIndex << " = "
              << countExpr << "; " << loopGuard << "dxmt9_loop_" << loopIndex << " < dxmt9_loopCount_" << loopIndex
              << "; ++dxmt9_loop_" << loopIndex << ") {\n";
        } else {
          out << "  for (int dxmt9_rep_" << loopIndex << " = 0, dxmt9_repCount_" << loopIndex << " = " << countExpr
              << "; " << loopGuard << "dxmt9_rep_" << loopIndex << " < dxmt9_repCount_" << loopIndex << "; ++dxmt9_rep_"
              << loopIndex << ") {\n";
        }
        controlStack.push_back(FlowBlock{instruction.opcode, false, guard});
        continue;
      }
      if (instruction.opcode == kD3DSIO_ENDLOOP || instruction.opcode == kD3DSIO_ENDREP) {
        if (controlStack.empty() ||
            (instruction.opcode == kD3DSIO_ENDLOOP && controlStack.back().opcode != kD3DSIO_LOOP) ||
            (instruction.opcode == kD3DSIO_ENDREP && controlStack.back().opcode != kD3DSIO_REP)) {
          throw std::runtime_error("loop end without matching opener");
        }
        controlStack.pop_back();
        out << "  }\n";
        continue;
      }
      if (instruction.opcode == kD3DSIO_BREAK) {
        const auto guard = currentGuard(instruction);
        if (guard.empty()) {
          out << "  break;\n";
        } else {
          out << "  if (" << guard << ") { break; }\n";
        }
        continue;
      }
      if (instruction.opcode == kD3DSIO_BREAKP) {
        if (instruction.operands.empty()) {
          throw std::runtime_error("BREAKP requires a predicate operand");
        }
        out << "  if (" << guardedCondition(instruction, "(" + readSrc(0) + ").x != 0.0f") << ") { break; }\n";
        continue;
      }
      if (instruction.opcode == kD3DSIO_BREAKC) {
        if (instruction.operands.size() < 2) {
          throw std::runtime_error("BREAKC requires two source operands");
        }
        const char* op = "==";
        switch (instruction.controls & 0xfu) {
          case 1: op = ">";  break;  // D3DSPC_GT
          case 2: op = "=="; break;  // D3DSPC_EQ
          case 3: op = ">="; break;  // D3DSPC_GE
          case 4: op = "<";  break;  // D3DSPC_LT
          case 5: op = "!="; break;  // D3DSPC_NE
          case 6: op = "<="; break;  // D3DSPC_LE
          default: op = "=="; break;
        }
        out << "  if (" << guardedCondition(instruction, "(" + readSrc(0) + ").x " + op + " (" + readSrc(1) + ").x") << ") { break; }\n";
        continue;
      }

      const bool predicatedBody = emitInstructionGuardOpen();
      switch (instruction.opcode) {
        case kD3DSIO_NOP:
          break;
        case kD3DSIO_MOV: {
        if (instruction.operands.size() < 2) {
          throw std::runtime_error("MOV requires 2 operands");
        }
        const auto dst = decodeOperandRegister(instruction, 0, module.stage);
        requireSupportedDestinationAddressing(dst);
          const auto dstMask = decodeWriteMask(instruction.operands[0]);
          const auto value = instruction.foldedLiteral.has_value()
              ? formatFloatVec4(*instruction.foldedLiteral)
              : readSrc(1);
          switch (dst.kind) {
            case D3DRegisterKind::Temp:
              emitMaskedAssign(tempDestinationTarget(dst, tempCount - 1u, useTempArray), value, dstMask);
              break;
            case D3DRegisterKind::RastOut:
              if (dst.index == 0) {
                emitMaskedAssign("outPosition", value, dstMask);
              } else if (dst.index == 1) {
                emitMaskedAssign("outFogFactor", value, dstMask, true);
              } else if (dst.index == 2) {
                emitMaskedAssign("outPointSize", value, dstMask, true);
              } else {
                throw std::runtime_error("unsupported raster output register");
              }
              break;
            case D3DRegisterKind::AttrOut:
              if (dst.index == 0) {
                emitMaskedAssign("outColor", value, dstMask);
              } else if (dst.index == 1) {
                emitMaskedAssign("outSecondaryColor", value, dstMask);
              } else {
                throw std::runtime_error("unsupported attribute output register");
              }
              break;
            case D3DRegisterKind::TexCoordOut:
              if (dst.relAddrToken != 0u) {
                emitMaskedAssign(texcoordDestinationTarget(dst, texcoordScratchMaxIndex, useTexcoordArray), value, dstMask);
              } else if (!emitVertexOutputAssign(dst, value, dstMask)) {
                emitMaskedAssign(texcoordDestinationTarget(dst, texcoordScratchMaxIndex, useTexcoordArray), value, dstMask);
              }
              break;
            case D3DRegisterKind::ColorOut:
              emitMaskedAssign(pixelColorTarget(dst.index), value, dstMask);
              break;
            case D3DRegisterKind::DepthOut:
              throw std::runtime_error("vertex depth output register is invalid");
            case D3DRegisterKind::ConstFloat:
              out << "  " << constantDestinationTarget(dst, true) << " = " << value << ";\n";
              break;
            case D3DRegisterKind::ConstInt:
              out << "  " << constantDestinationTarget(dst, true) << " = int4(" << value << ");\n";
              break;
            case D3DRegisterKind::ConstBool:
              out << "  " << constantDestinationTarget(dst, true) << " = "
                  << value << ".x != 0.0f ? 1u : 0u;\n";
              break;
          default:
            throw std::runtime_error("unsupported MOV destination");
        }
        break;
      }
      case kD3DSIO_MOVA: {
        if (instruction.operands.size() < 2) {
          throw std::runtime_error("MOVA requires 2 operands");
        }
        const auto dst = decodeOperandRegister(instruction, 0, module.stage);
        requireSupportedDestinationAddressing(dst);
        const auto dstMask = decodeWriteMask(instruction.operands[0]);
        const auto value = readSrc(1);
        switch (dst.kind) {
          case D3DRegisterKind::Address:
            // a0 is a 4-component address register; MOVA rounds each
            // component so later relative addressing can index by any of
            // a0.x/.y/.z/.w (matrix-palette skinning uses a0.x and a0.y).
            emitMovaAddressAssign(out, value, dstMask);
            break;
          case D3DRegisterKind::Loop:
            out << "  aL = int(round(" << value << ".x));\n";
            break;
          default:
            throw std::runtime_error("MOVA requires an address register destination");
        }
        break;
      }
      case kD3DSIO_SETP: {
        if (instruction.operands.size() < 2) {
          throw std::runtime_error("SETP requires 2 operands");
        }
        const auto dst = decodeOperandRegister(instruction, 0, module.stage);
        requireSupportedDestinationAddressing(dst);
        if (dst.kind != D3DRegisterKind::Predicate) {
          throw std::runtime_error("SETP requires a predicate register destination");
        }
        out << "  p[" << dst.index << "] = (" << readSrc(1) << ").x != 0.0f;\n";
        break;
      }
      case kD3DSIO_TEXKILL:
        throw std::runtime_error("TEXKILL is only valid in pixel shaders");
        case kD3DSIO_ADD:
        case kD3DSIO_SUB:
        case kD3DSIO_MUL:
        case kD3DSIO_MAD:
      case kD3DSIO_MIN:
      case kD3DSIO_MAX:
      case kD3DSIO_SLT:
      case kD3DSIO_SGE:
      case kD3DSIO_EXP:
      case kD3DSIO_LOG:
      case kD3DSIO_LIT:
      case kD3DSIO_DST:
      case kD3DSIO_EXPP:
      case kD3DSIO_LOGP:
      case kD3DSIO_SINCOS:
      case kD3DSIO_M4x4:
      case kD3DSIO_M4x3:
      case kD3DSIO_M3x4:
      case kD3DSIO_M3x3:
      case kD3DSIO_M3x2:
      case kD3DSIO_RCP:
      case kD3DSIO_RSQ:
      case kD3DSIO_FRC:
        case kD3DSIO_LRP:
        case kD3DSIO_DP3:
        case kD3DSIO_DP4:
        case kD3DSIO_CND:
        case kD3DSIO_CMP:
        case kD3DSIO_DP2ADD:
        case kD3DSIO_POW:
        case kD3DSIO_CRS:
        case kD3DSIO_SGN:
        case kD3DSIO_ABS:
        case kD3DSIO_NRM:
        case kD3DSIO_TEX:
        case kD3DSIO_DSX:
        case kD3DSIO_DSY:
        case kD3DSIO_TEXLDD:
        case kD3DSIO_TEXLDL: {
          if (instruction.operands.size() < 2) {
            throw std::runtime_error("missing D3D destination or source operand");
          }
          const auto dst = decodeOperandRegister(instruction, 0, module.stage);
          requireSupportedDestinationAddressing(dst);
          const auto dstMask = decodeWriteMask(instruction.operands[0]);
          std::string value;
          if (instruction.foldedLiteral.has_value()) {
            value = formatFloatVec4(*instruction.foldedLiteral);
          } else switch (instruction.opcode) {
            case kD3DSIO_ADD:
              value = "(" + readSrc(1) + " + " + readSrc(2) + ")";
              break;
            case kD3DSIO_SUB:
              value = "(" + readSrc(1) + " - " + readSrc(2) + ")";
              break;
            case kD3DSIO_MUL:
              value = "(" + readSrc(1) + " * " + readSrc(2) + ")";
              break;
            case kD3DSIO_MAD:
              value = "(" + readSrc(1) + " * " + readSrc(2) + " + " + readSrc(3) + ")";
              break;
            case kD3DSIO_MIN:
              value = "min(" + readSrc(1) + ", " + readSrc(2) + ")";
              break;
            case kD3DSIO_MAX:
              value = "max(" + readSrc(1) + ", " + readSrc(2) + ")";
              break;
            case kD3DSIO_SLT:
              value = "select(float4(0.0f), float4(1.0f), (" + readSrc(1) + ") < (" + readSrc(2) + "))";
              break;
            case kD3DSIO_SGE:
              value = "select(float4(0.0f), float4(1.0f), (" + readSrc(1) + ") >= (" + readSrc(2) + "))";
              break;
            case kD3DSIO_EXP:
            case kD3DSIO_EXPP:
              value = hasReplicatedSwizzle(instruction.operands[1])
                  ? "float4(exp2(" + readSrcScalar(1) + "))"
                  : "float4(exp2(" + readSrc(1) + "))";
              break;
            case kD3DSIO_LOG:
            case kD3DSIO_LOGP:
              value = hasReplicatedSwizzle(instruction.operands[1])
                  ? "float4(log2(abs(" + readSrcScalar(1) + ")))"
                  : "float4(log2(abs(" + readSrc(1) + ")))";
              break;
            case kD3DSIO_LIT: {
              // D3D9 LIT: dst = (1, max(src.x, 0),
              //                  src.x > 0 ? pow(max(src.y, 0), clamp(src.w, -128, 128)) : 0,
              //                  1). Used by fixed-function-style lighting helpers.
              const auto src = readSrc(1);
              value = std::string("([&](){ float4 lit_src = ") + src + ";"
                      " float lit_x = lit_src.x;"
                      " float lit_y = lit_src.y;"
                      " float lit_w = clamp(lit_src.w, -128.0f, 128.0f);"
                      " float lit_z = (lit_x > 0.0f) ? pow(max(lit_y, 0.0f), lit_w) : 0.0f;"
                      " return float4(1.0f, max(lit_x, 0.0f), lit_z, 1.0f); }())";
              break;
            }
            case kD3DSIO_DST: {
              value = "dxmt9_dst(" + readSrc(1) + ", " + readSrc(2) + ")";
              break;
            }
            case kD3DSIO_SINCOS:
              value = makeSincosValue(readSrcScalar(1));
              break;
            case kD3DSIO_M4x4: {
              const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
              if (base.kind != D3DRegisterKind::ConstFloat) {
                throw std::runtime_error("M4x4 requires a float constant matrix base");
              }
              value = "dxmt9_m4x4(" + readSrc(1) + ", " + constantAccess.floatName(base.index + 0) + ", " +
                      constantAccess.floatName(base.index + 1) + ", " +
                      constantAccess.floatName(base.index + 2) + ", " +
                      constantAccess.floatName(base.index + 3) + ")";
              break;
            }
            case kD3DSIO_M4x3: {
              const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
              if (base.kind != D3DRegisterKind::ConstFloat) {
                throw std::runtime_error("M4x3 requires a float constant matrix base");
              }
              value = "dxmt9_m4x3(" + readSrc(1) + ", " + constantAccess.floatName(base.index + 0) + ", " +
                      constantAccess.floatName(base.index + 1) + ", " +
                      constantAccess.floatName(base.index + 2) + ")";
              break;
            }
            case kD3DSIO_M3x4: {
              const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
              if (base.kind != D3DRegisterKind::ConstFloat) {
                throw std::runtime_error("M3x4 requires a float constant matrix base");
              }
              value = "dxmt9_m3x4(" + readSrc(1) + ", " + constantAccess.floatName(base.index + 0) + ", " +
                      constantAccess.floatName(base.index + 1) + ", " +
                      constantAccess.floatName(base.index + 2) + ", " +
                      constantAccess.floatName(base.index + 3) + ")";
              break;
            }
            case kD3DSIO_M3x3: {
              const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
              if (base.kind != D3DRegisterKind::ConstFloat) {
                throw std::runtime_error("M3x3 requires a float constant matrix base");
              }
              value = "dxmt9_m3x3(" + readSrc(1) + ", " + constantAccess.floatName(base.index + 0) + ", " +
                      constantAccess.floatName(base.index + 1) + ", " +
                      constantAccess.floatName(base.index + 2) + ")";
              break;
            }
            case kD3DSIO_M3x2: {
              const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
              if (base.kind != D3DRegisterKind::ConstFloat) {
                throw std::runtime_error("M3x2 requires a float constant matrix base");
              }
              value = "dxmt9_m3x2(" + readSrc(1) + ", " + constantAccess.floatName(base.index + 0) + ", " +
                      constantAccess.floatName(base.index + 1) + ")";
              break;
            }
            case kD3DSIO_RCP:
              // D3D9 RCP preserves the operand sign and maps zero to
              // infinity. An epsilon clamp changes both contracts and makes
              // values discontinuous as they cross zero. Replicated-swizzle
              // operands lower to 1 scalar rcp + broadcast.
              value = hasReplicatedSwizzle(instruction.operands[1])
                  ? "float4(1.0f / (" + readSrcScalar(1) + "))"
                  : "float4(1.0f) / " + readSrc(1);
              break;
            case kD3DSIO_RSQ:
              // D3D9 RSQ takes the absolute value before the reciprocal
              // square root; zero likewise maps to infinity.
              value = hasReplicatedSwizzle(instruction.operands[1])
                  ? "float4(rsqrt(abs(" + readSrcScalar(1) + ")))"
                  : "rsqrt(abs(" + readSrc(1) + "))";
              break;
            case kD3DSIO_FRC:
              value = "fract(" + readSrc(1) + ")";
              break;
            case kD3DSIO_LRP:
              value = "mix(" + readSrc(3) + ", " + readSrc(2) + ", " + readSrc(1) + ")";
              break;
            case kD3DSIO_DP3:
              value = "float4(dot((" + readSrc(1) + ").xyz, (" + readSrc(2) + ").xyz))";
              break;
            case kD3DSIO_DP4:
              value = "float4(dot(" + readSrc(1) + ", " + readSrc(2) + "))";
              break;
            case kD3DSIO_CND:
              if (instruction.coissue && module.stage == D3DShaderStage::Pixel &&
                  module.major == 1u && module.minor < 4u) {
                value = readSrc(2);
              } else {
                value = "select(" + readSrc(3) + ", " + readSrc(2) + ", " + readSrc(1) + " > float4(0.5f))";
              }
              break;
            case kD3DSIO_CMP:
              value = "select(" + readSrc(3) + ", " + readSrc(2) + ", " + readSrc(1) + " >= float4(0.0f))";
              break;
            case kD3DSIO_DP2ADD:
              value = "float4(dot((" + readSrc(1) + ").xy, (" + readSrc(2) + ").xy) + (" + readSrc(3) + ").x)";
              break;
            case kD3DSIO_POW:
              // D3D9 POW is abs(src0)^src1. Passing a signed base directly
              // to MSL pow produces NaNs for negative, non-integral powers;
              // 3DMark06 HDR1's water VS uses precisely that shape.
              value = (hasReplicatedSwizzle(instruction.operands[1]) &&
                       hasReplicatedSwizzle(instruction.operands[2]))
                  ? "float4(pow(abs(" + readSrcScalar(1) + "), " + readSrcScalar(2) + "))"
                  : "pow(abs(" + readSrc(1) + "), " + readSrc(2) + ")";
              break;
            case kD3DSIO_CRS:
              value = "float4(cross((" + readSrc(1) + ").xyz, (" + readSrc(2) + ").xyz), 0.0f)";
              break;
            case kD3DSIO_SGN:
              value = "sign(" + readSrc(1) + ")";
              break;
            case kD3DSIO_ABS:
              value = "abs(" + readSrc(1) + ")";
              break;
            case kD3DSIO_NRM:
              value = "float4(normalize((" + readSrc(1) + ").xyz), 0.0f)";
              break;
            case kD3DSIO_DSX:
              value = "dfdx(" + readSrc(1) + ")";
              break;
            case kD3DSIO_DSY:
              value = "dfdy(" + readSrc(1) + ")";
              break;
            case kD3DSIO_TEXLDD:
              throw std::runtime_error("TEXLDD is invalid in vertex shaders");
            case kD3DSIO_TEXLDL:
              {
                const auto sampler = textureSamplerIndex(instruction, module.stage);
                if (sampler >= kMaxVertexTextureSamplers) {
                  throw std::runtime_error("vertex texture sampler index out of range");
                }
                const auto coord = readSrc(1);
                value = "tex" + std::to_string(sampler) + ".sample(samp" +
                        std::to_string(sampler) + ", " + sampleCoord(sampler, coord) +
                        ", level(" + coord + ".w))";
              }
              break;
            case kD3DSIO_TEX:
              throw std::runtime_error("TEX requires pixel-shader implicit gradients");
            default:
              throw std::runtime_error("unsupported arithmetic opcode");
          }
          switch (dst.kind) {
            case D3DRegisterKind::Temp:
              emitMaskedAssign(tempDestinationTarget(dst, tempCount - 1u, useTempArray), value, dstMask);
              break;
            case D3DRegisterKind::RastOut:
              if (dst.index == 0) {
                emitMaskedAssign("outPosition", value, dstMask);
              } else if (dst.index == 1) {
                emitMaskedAssign("outFogFactor", value, dstMask, true);
              } else if (dst.index == 2) {
                emitMaskedAssign("outPointSize", value, dstMask, true);
              } else {
                throw std::runtime_error("unsupported raster output register");
              }
              break;
            case D3DRegisterKind::AttrOut:
              if (dst.index == 0) {
                emitMaskedAssign("outColor", value, dstMask);
              } else if (dst.index == 1) {
                emitMaskedAssign("outSecondaryColor", value, dstMask);
              } else {
                throw std::runtime_error("unsupported attribute output register");
              }
              break;
            case D3DRegisterKind::TexCoordOut:
              if (dst.relAddrToken != 0u) {
                emitMaskedAssign(texcoordDestinationTarget(dst, texcoordScratchMaxIndex, useTexcoordArray), value, dstMask);
              } else if (!emitVertexOutputAssign(dst, value, dstMask)) {
                emitMaskedAssign(texcoordDestinationTarget(dst, texcoordScratchMaxIndex, useTexcoordArray), value, dstMask);
              }
              break;
            case D3DRegisterKind::ColorOut:
              emitMaskedAssign(pixelColorTarget(dst.index), value, dstMask);
              break;
            case D3DRegisterKind::DepthOut:
              throw std::runtime_error("vertex depth output register is invalid");
            default:
              throw std::runtime_error("unsupported arithmetic destination");
          }
          break;
        }
        case kD3DSIO_DEF: {
          if (instruction.operands.size() < 5) {
            throw std::runtime_error("DEF requires 5 operands");
          }
          const auto dst = decodeOperandRegister(instruction, 0, module.stage);
          requireSupportedDestinationAddressing(dst);
          const auto values = std::array<f32, 4>{std::bit_cast<f32>(instruction.operands[1]),
                                                 std::bit_cast<f32>(instruction.operands[2]),
                                                 std::bit_cast<f32>(instruction.operands[3]),
                                                 std::bit_cast<f32>(instruction.operands[4])};
          if (dst.kind != D3DRegisterKind::ConstFloat) {
            std::ostringstream message;
            message << "DEF requires a float constant destination"
                    << " token=0x" << std::hex << instruction.operands[0]
                    << " regType=" << std::dec << decodeRegisterType(instruction.operands[0])
                    << " regIndex=" << dst.index
                    << " kind=" << static_cast<u32>(dst.kind);
            throw std::runtime_error(message.str());
          }
          // H226 — whenever the DEF literal is hoisted into an immutable
          // local by emitConstantBindings (direct or def-select mode),
          // use sites reference it and there is no array to overwrite.
          if (!constantAccess.hoistedFloatDefs()) {
            out << "  " << constantDestinationTarget(dst, true) << " = " << formatFloatVec4(values) << ";\n";
          }
          break;
        }
        case kD3DSIO_DEFI: {
          if (instruction.operands.size() < 5) {
            throw std::runtime_error("DEFI requires 5 operands");
          }
          const auto dst = decodeOperandRegister(instruction, 0, module.stage);
          requireSupportedDestinationAddressing(dst);
          const auto values = std::array<i32, 4>{static_cast<i32>(instruction.operands[1]),
                                                 static_cast<i32>(instruction.operands[2]),
                                                 static_cast<i32>(instruction.operands[3]),
                                                 static_cast<i32>(instruction.operands[4])};
          if (dst.kind != D3DRegisterKind::ConstInt) {
            throw std::runtime_error("DEFI requires an integer constant destination");
          }
          if (!constantAccess.hoistedIntDefs()) {
            out << "  " << constantDestinationTarget(dst, true) << " = " << formatIntVec4(values) << ";\n";
          }
          break;
        }
        case kD3DSIO_DEFB: {
          if (instruction.operands.size() < 2) {
            throw std::runtime_error("DEFB requires 2 operands");
          }
          const auto dst = decodeOperandRegister(instruction, 0, module.stage);
          requireSupportedDestinationAddressing(dst);
          if (dst.kind != D3DRegisterKind::ConstBool) {
            throw std::runtime_error("DEFB requires a boolean constant destination");
          }
          if (!constantAccess.hoistedBoolDefs()) {
            out << "  " << constantDestinationTarget(dst, true) << " = "
                << (instruction.operands[1] != 0u ? "1u" : "0u") << ";\n";
          }
          break;
        }
        case kD3DSIO_DCL:
          // No-op for now: DCL informs semantics, but the current translator maps outputs by register class.
          break;
        case kD3DSIO_TEXCOORD:
        case kD3DSIO_TEXBEM:
        case kD3DSIO_TEXBEML:
        case kD3DSIO_TEXREG2AR:
        case kD3DSIO_TEXREG2GB:
        case kD3DSIO_TEXM3x2PAD:
        case kD3DSIO_TEXM3x2TEX:
        case kD3DSIO_TEXM3x3PAD:
        case kD3DSIO_TEXM3x3TEX:
        case kD3DSIO_TEXM3x3DIFF:
        case kD3DSIO_TEXM3x3SPEC:
        case kD3DSIO_TEXM3x3VSPEC:
        case kD3DSIO_BEM:
        case kD3DSIO_TEXDEPTH:
        case kD3DSIO_TEXREG2RGB:
        case kD3DSIO_TEXDP3TEX:
        case kD3DSIO_TEXM3x2DEPTH:
        case kD3DSIO_TEXDP3:
        case kD3DSIO_TEXM3x3:
          throw std::runtime_error("unsupported legacy texture opcode: " + opcodeName(instruction.opcode));
        default:
          throw std::runtime_error("unsupported D3D opcode: " + opcodeName(instruction.opcode));
      }
      if (predicatedBody) {
        out << "  }\n";
      }
    }
    if (!controlStack.empty()) {
      throw std::runtime_error("unbalanced D3D control flow");
    }
    if (!callConditionalStack.empty()) {
      throw std::runtime_error("unbalanced D3D CALL/RET");
    }
    if (!callReturnStack.empty()) {
      throw std::runtime_error("unbalanced internal D3D CALL frame");
    }

    out << "  out.position = outPosition;\n";
    if (::dxmt9::debug::flipTranslatedVertexY()) {
      out << "  out.position.y = -out.position.y;\n";
    }
    if (shaders::vsoutEmitColor(context.vsOutLayout)) {
      out << "  out.color = " << vsoutFloat4Write(context, "outColor") << ";\n";
    }
    if (shaders::vsoutEmitSecondaryColor(context.vsOutLayout)) {
      out << "  out.secondaryColor = "
          << vsoutFloat4Write(context, "outSecondaryColor") << ";\n";
    }
    {
      for (size_t i = 0; i < kMaxTextureStages; ++i) {
        if (!shaders::vsoutEmitTexcoord(context.vsOutLayout, i)) continue;
        const std::string srcExpr =
            useTexcoordArray ? ("outTexcoord[" + std::to_string(i) + "]")
                             : ((scratchUsage.texcoordMask & (1u << i)) != 0u
                                    ? ("outTexcoord" + std::to_string(i))
                                    : "float4(0.0f, 0.0f, 0.0f, 1.0f)");
        out << "  out.texcoord" << i << " = "
            << vsoutFloat4Write(context, srcExpr)
            << ";\n";
      }
    }
    if (shaders::vsoutEmitFogFactor(context.vsOutLayout)) {
      out << "  out.fogFactor = " << vsoutFloatWrite(context, "outFogFactor")
          << ";\n";
    }
    if (shaders::vsoutEmitPointSize(context.vsOutLayout)) {
      out << "  out.pointSize = clamp(outPointSize, ffpVs.pointSizeMin, ffpVs.pointSizeMax);\n";
    }
    out << "  out.position.xy += ffpVs.halfPixelFixup * out.position.w;\n";
    if (context.clipPlaneMask != 0) {
      // Single `[[clip_distance]]` min-fold — see comment in
      // `dxmt9_ffp_shaders.cpp`. Apple Metal only honours one
      // [[clip_distance]] output; we collapse D3D9's six clip planes
      // into one slot via min(d_i) over the runtime-enabled mask.
      out << "  float dxmt9_minClip = 1.0f;\n";
      out << "  for (uint i = 0u; i < 6u; ++i) {\n";
      out << "    if ((ffpVs.clipPlaneMask & (1u << i)) != 0u) {\n";
      out << "      const float d = dot(ffpVs.clipPlanes[i], out.position);\n";
      out << "      dxmt9_minClip = min(dxmt9_minClip, d);\n";
      out << "    }\n";
      out << "  }\n";
      out << "  out.clipDistance0 = dxmt9_minClip;\n";
    }
    out << "  return out;\n";
    out << "}\n";
    out << "// decoded d3d hash " << module.hash << "\n";
    return out.str();
  }

  const auto samplerUsage = collectPixelSamplerUsage(module, context);
  const auto pixelInputSemantics = collectPixelInputSemantics(module);
  const bool textured = std::any_of(samplerUsage.begin(), samplerUsage.end(), [](bool used) { return used; });
  // D3DSAMP_MIPMAPLODBIAS (gap_d3d9 B.3) PSO-variant gate: only emit the slot-4
  // SamplerLodBias param + thread bias() through sample() when the variant key
  // flagged a non-zero sampler LOD bias. When clear, the translated MSL is
  // byte-identical to the pre-MIPMAPLODBIAS plain-sample form, and the encoder
  // skips the slot-4 bind on the same predicate. Only meaningful when the
  // fragment actually samples a texture.
  const bool emitLodBias = context.samplerLodBias && textured;
  const bool usesVFaceInput = pixelUsesVFaceInput(module);
  const bool traceShaderInputs = [] {
    const char* env = std::getenv("DXMT_TRACE_SHADER_INPUTS");
    return env && env[0] != '\0' && std::strcmp(env, "0") != 0;
  }();
  if (traceShaderInputs) {
    std::ostringstream trace;
    trace << "[dxmt9-shader] pixel inputs";
    for (const auto& instruction : module.instructions) {
      if (instruction.opcode != kD3DSIO_DCL || instruction.operands.empty()) {
        continue;
      }
      trace << " dcl(" << decodeOperandToken(instruction.operands[0], module.stage, true)
            << ",type=" << decodeRegisterType(instruction.operands[0])
            << ",tok=0x" << std::hex << instruction.operands[0] << std::dec << ")";
    }
    std::fprintf(stderr, "%s\n", trace.str().c_str());
    std::fflush(stderr);
  }
  const u32 colorOutputCount = pixelColorOutputCount(module);
  const bool writesDepth = pixelWritesDepth(module);
  // D3DRS_MULTISAMPLEMASK is per draw, so every fragment variant returns a
  // sample-mask semantic alongside its color/depth outputs.
  const bool usesFragmentOutStruct = true;
  // H228 — the alpha-test tail is a SINGLE shader variant: always emitted
  // (unless the DXMT_DISABLE_ALPHA_TEST debug strip removes it) and evaluated
  // from the per-draw FsVolatile immediate at fragment buffer 5 instead of
  // FfpPsConsts, so per-draw alpha-test toggles never split the PSO and draw
  // runs / submission batches can span them. Fog stays the H224 compile-time
  // variant (context.fogActive, keyed as ShaderVariantKey::fogActive): when
  // the resolved draw state cannot enable fog, neither the tail code nor its
  // per-fragment FfpPsConsts loads are emitted. The ffpPs param/alias itself
  // is dropped only when nothing else reads it: the legacy ps1.x bump-env ops
  // (TEXBEM/TEXBEML/BEM) read ffpPs.bumpEnvMat/bumpEnvLum.
  const bool fcEnabled = context.useFunctionConstants;
  const bool fcFogEligible =
      fcEnabled && !context.stripFogForDebug &&
      shaders::vsoutEmitFogFactor(context.vsOutLayout) && argbufHybrid;
  const bool emitAlphaTestTail =
      (fcEnabled || context.alphaTestActive) && !context.stripAlphaTestForDebug;
  const bool emitSampleMask = context.sampleCount > 1u && context.multisampleMaskActive;
  const bool emitFogTail = (fcFogEligible || context.fogActive) && !context.stripFogForDebug;
  const bool usesFfpBumpEnv = std::any_of(
      module.instructions.begin(), module.instructions.end(),
      [](const auto& instruction) {
        return instruction.opcode == kD3DSIO_TEXBEM ||
               instruction.opcode == kD3DSIO_TEXBEML ||
               instruction.opcode == kD3DSIO_BEM;
      });
  const bool usesFfpPsConsts = emitFogTail || usesFfpBumpEnv;
  const auto isHalfOut = [&](u32 idx) noexcept -> bool {
    return idx < 4u && ((context.halfColorOutputMask & (1u << idx)) != 0u);
  };
  const auto castColorOut = [&](u32 idx, std::string_view expr) -> std::string {
    if (isHalfOut(idx)) {
      return std::string("half4(") + std::string(expr) + ")";
    }
    return std::string(expr);
  };
  if (usesFragmentOutStruct) {
    out << "struct FSOut {\n";
    for (u32 i = 0; i < colorOutputCount; ++i) {
      out << "  " << (isHalfOut(i) ? "half4" : "float4")
          << " color" << i << " [[color(" << i << ")]];\n";
    }
    if (writesDepth) {
      out << "  float depth [[depth(any)]];\n";
    }
    if (emitSampleMask) {
      out << "  uint sampleMask [[sample_mask]];\n";
    }
    out << "};\n";
    if (emitSampleMask) {
      out << "inline FSOut dxmt9_make_fs_out(float4 color, uint sampleMask) {\n";
      out << "  FSOut result;\n";
      for (u32 i = 0; i < colorOutputCount; ++i) {
        out << "  result.color" << i << " = " << castColorOut(i, "color") << ";\n";
      }
      if (writesDepth) {
        out << "  result.depth = 0.0f;\n";
      }
      out << "  result.sampleMask = sampleMask;\n";
      out << "  return result;\n";
      out << "}\n";
    } else {
      out << "inline FSOut dxmt9_make_fs_out(float4 color) {\n";
      out << "  FSOut result;\n";
      for (u32 i = 0; i < colorOutputCount; ++i) {
        out << "  result.color" << i << " = " << castColorOut(i, "color") << ";\n";
      }
      if (writesDepth) {
        out << "  result.depth = 0.0f;\n";
      }
      out << "  return result;\n";
      out << "}\n";
    }
  }

  // D3DSAMP_MIPMAPLODBIAS (gap_d3d9 B.3): per-sampler mip LOD bias is applied
  // at sample time via `texture.sample(..., bias(b))`; Metal samplers carry no
  // LOD-bias field. The bias rides a dedicated fragment uniform bound at slot 4
  // (host struct dxmt9::state::SamplerLodBias). Declared inline here — byte
  // identical float[8] — so the shared prelude stays untouched. PSO-variant
  // gated: only emitted when some active sampler carries a non-zero LOD bias.
  if (emitLodBias) {
    out << "struct SamplerLodBias {\n";
    out << "  float bias[" << kMaxTextureStages << "];\n";
    out << "};\n";
  }
  if (fcEnabled) {
    out << "constant uint dxmt9_fc_x8_mask [[function_constant(0)]];\n";
    out << "constant bool dxmt9_fc_alpha_test [[function_constant(1)]];\n";
    out << "constant bool dxmt9_fc_fog [[function_constant(2)]];\n";
  }
  if (context.x8AlphaOneTextureMask != 0u || (fcEnabled && textured)) {
    out << "inline float4 dxmt9_x8_alpha_one(float4 color) {\n";
    out << "  color.a = 1.0f;\n";
    out << "  return color;\n";
    out << "}\n";
    if (fcEnabled) {
      out << "inline float4 dxmt9_maybe_x8(float4 color, bool x8) {\n";
      out << "  return x8 ? float4(color.rgb, 1.0f) : color;\n";
      out << "}\n";
    }
  }
  const char* fragmentReturnType = usesFragmentOutStruct ? "FSOut" : "float4";
  auto emitFrontFacingParameter = [&] {
    if (usesVFaceInput) {
      out << "                     bool frontFacing [[front_facing]],\n";
    }
  };
  // H228 — the FsVolatile immediate param travels with the alpha-test tail
  // (struct declared in the shared prelude; slot 5 mirrors the vertex
  // DrawVolatile lane and stays direct in every argbuf mode).
  auto emitFsVolatileParameter = [&] {
    out << ",\n                     constant FsVolatile& fsVolatile [[buffer(5)]]";
  };
  if (textured) {
    if (fragmentArgbufResourceArray) {
      // R-BACK-12.22..12.26 (resource-array sub-mode) — texture/sampler
      // resources ride the slot-30 argbuf arrays; the entry point declares
      // NO [[texture(N)]] / [[sampler(N)]] params. The alias block below
      // re-binds `tex<stage>` / `samp<stage>` (all 2D — guaranteed by
      // pixelResourceArrayEligible) off the argbuf so every translated
      // sample site (tex<stage>.sample(samp<stage>, ...)) is byte-identical
      // to the direct lane.
      out << "fragment " << fragmentReturnType
          << " dxmt9_fs(VSOut in [[stage_in]],\n";
      emitFrontFacingParameter();
      out << "                     constant ArgbufLayout& abuf [[buffer("
          << kArgbufHybridBindSlot << ")]]";
      if (emitLodBias) {
        out << ",\n                     constant SamplerLodBias& samplerLodBias [[buffer(4)]]";
      }
      emitFsVolatileParameter();
      out << ") {\n";
      out << "  constant PsConsts& psConsts = *abuf.psConsts;\n";
      if (usesFfpPsConsts) {
        out << "  constant FfpPsConsts& ffpPs = *abuf.ffpPs;\n";
      }
      for (u32 stage = 0; stage < kMaxSamplers; ++stage) {
        if (!samplerUsage[stage]) {
          continue;
        }
        out << "  texture2d<float> tex" << stage << " = abuf.textures["
            << stage << "];\n";
        out << "  sampler samp" << stage << " = abuf.samplers[" << stage
            << "];\n";
      }
    } else if (argbufHybrid) {
      // R-BACK-12.22..12.26 MSL routing — single argbuf at slot 30
      // replaces uniform slots 0/3. Texture/sampler parameters remain
      // direct so texture-bound Stage 2 draws share the proven Stage 1
      // resource binding lane while uniforms use the argbuf.
      out << "fragment " << fragmentReturnType
          << " dxmt9_fs(VSOut in [[stage_in]],\n";
      emitFrontFacingParameter();
      out << "                     constant ArgbufLayout& abuf [[buffer("
          << kArgbufHybridBindSlot << ")]], ";
      emitFragmentTextureArguments(out, samplerUsage, module, context);
      if (emitLodBias) {
        out << ",\n                     constant SamplerLodBias& samplerLodBias [[buffer(4)]]";
      }
      emitFsVolatileParameter();
      out << ") {\n";
      out << "  constant PsConsts& psConsts = *abuf.psConsts;\n";
      if (usesFfpPsConsts) {
        out << "  constant FfpPsConsts& ffpPs = *abuf.ffpPs;\n";
      }
    } else {
      out << "fragment " << fragmentReturnType
          << " dxmt9_fs(VSOut in [[stage_in]],\n";
      emitFrontFacingParameter();
      if (usesFfpPsConsts) {
        out << "                     constant PsConsts& psConsts [[buffer(0)]],\n";
        out << "                     constant FfpPsConsts& ffpPs [[buffer(3)]], ";
      } else {
        out << "                     constant PsConsts& psConsts [[buffer(0)]], ";
      }
      emitFragmentTextureArguments(out, samplerUsage, module, context);
      if (emitLodBias) {
        out << ",\n                     constant SamplerLodBias& samplerLodBias [[buffer(4)]]";
      }
      emitFsVolatileParameter();
      out << ") {\n";
    }
  } else {
    if (argbufHybrid) {
      out << "fragment " << fragmentReturnType
          << " dxmt9_fs(VSOut in [[stage_in]],\n";
      emitFrontFacingParameter();
      out << "                     constant ArgbufLayout& abuf [[buffer("
          << kArgbufHybridBindSlot << ")]]";
      emitFsVolatileParameter();
      out << ") {\n";
      out << "  constant PsConsts& psConsts = *abuf.psConsts;\n";
      if (usesFfpPsConsts) {
        out << "  constant FfpPsConsts& ffpPs = *abuf.ffpPs;\n";
      }
    } else {
      out << "fragment " << fragmentReturnType
          << " dxmt9_fs(VSOut in [[stage_in]],\n";
      emitFrontFacingParameter();
      if (usesFfpPsConsts) {
        out << "                     constant PsConsts& psConsts [[buffer(0)]],\n";
        out << "                     constant FfpPsConsts& ffpPs [[buffer(3)]]";
      } else {
        out << "                     constant PsConsts& psConsts [[buffer(0)]]";
      }
      emitFsVolatileParameter();
      out << ") {\n";
    }
  }
  if (!emitAlphaTestTail && !emitSampleMask) {
    out << "  (void)fsVolatile;\n";
  }
  auto emitFragmentDebugReturn = [&](std::string_view valueExpr) {
    if (usesFragmentOutStruct) {
      out << "  FSOut result;\n";
      for (u32 i = 0; i < colorOutputCount; ++i) {
        out << "  result.color" << i << " = " << castColorOut(i, valueExpr) << ";\n";
      }
      if (writesDepth) {
        out << "  result.depth = in.position.z;\n";
      }
      if (emitSampleMask) {
        out << "  result.sampleMask = fsVolatile.sampleMask;\n";
      }
      out << "  return result;\n";
    } else {
      out << "  return " << valueExpr << ";\n";
    }
  };
  if (::dxmt9::debug::forceFragmentShaderColor()) {
    emitFragmentDebugReturn("float4(1.0f, 0.0f, 1.0f, 1.0f)");
    out << "}\n";
    out << "// decoded d3d hash " << module.hash << "\n";
    return out.str();
  }
  const char* fragmentDebugMode = std::getenv("DXMT_DEBUG_FRAGMENT_MODE");
  const bool sanitizeNonFiniteForDebug =
      fragmentDebugMode && std::strcmp(fragmentDebugMode, "sanitize_nonfinite") == 0;
  if (const char* mode = fragmentDebugMode;
      mode && mode[0] != '\0' && !sanitizeNonFiniteForDebug) {
    if (std::strcmp(mode, "uv") == 0) {
      emitFragmentDebugReturn("float4(fract(dxmt9_select_texcoord(in, 0u).xy), 0.0f, 1.0f)");
    } else if (std::strcmp(mode, "uv_saturate") == 0) {
      emitFragmentDebugReturn("float4(saturate(dxmt9_select_texcoord(in, 0u).xy), 0.0f, 1.0f)");
    } else if (textured && std::strcmp(mode, "tex0_center") == 0) {
      emitFragmentDebugReturn("tex0.sample(samp0, float2(0.5f, 0.5f))");
    } else if (textured && std::strcmp(mode, "tex0_uv") == 0) {
      emitFragmentDebugReturn("tex0.sample(samp0, dxmt9_select_texcoord(in, 0u).xy)");
    } else if (textured && std::strcmp(mode, "tex0_uv_clamp") == 0) {
      emitFragmentDebugReturn("tex0.sample(samp0, clamp(dxmt9_select_texcoord(in, 0u).xy, float2(0.0f), float2(1.0f)))");
    } else if (textured && std::strcmp(mode, "tex0_uv_flip") == 0) {
      emitFragmentDebugReturn("tex0.sample(samp0, float2(dxmt9_select_texcoord(in, 0u).x, 1.0f - dxmt9_select_texcoord(in, 0u).y))");
    } else {
      emitFragmentDebugReturn("float4(0.0f, 1.0f, 0.0f, 1.0f)");
    }
    out << "}\n";
    out << "// decoded d3d hash " << module.hash << "\n";
    return out.str();
  }
  // R-SHADER-AIR-SIZE (FS only): size r[] and outColor[] to the
  // shader's actual max-written-Temp / max-written-oC index instead of
  // the spec maxima (32 / 4). DXMT_DEBUG_FORCE_FRAGMENT_COLOR isolation
  // showed Apple's MSL → AIR is NOT eliding the per-fragment zero-init
  // loops as expected — keeping `r[32]` charges ~96 ms of GPU work per
  // SFIV main-scene CB on top of a ~1.3 ms force-color floor. The
  // `collectConstantUsage` scan handles indexed dst/src writes by
  // forcing maxTempIndex to 31, so the trim is safe for those. VS
  // path stays at the spec maximum until the scan is audited for
  // subroutine/control-flow corner cases — a prior reversion of the
  // shared FS+VS trim caused a pink-gradient regression that the FS
  // half alone is not implicated in.
  auto constantUsage = collectConstantUsage(module);
  promoteIndexedConstantDestinations(constantUsage, module, false);
  const auto constantAccess = makeConstantAccess(module, false, constantUsage);
  const auto pixelScratchUsage = collectPixelScratchUsage(module);
  const bool useTempArray = pixelScratchUsage.tempIndexed;
  const u32 tempCount = useTempArray
      ? 32u
      : static_cast<u32>(std::max<std::int32_t>(1, constantUsage.maxTempIndex + 1));
  u32 colorEmitMask = pixelScratchUsage.colorMask | 1u;
  for (u32 i = 0; i < colorOutputCount && i < kMaxRenderTargets; ++i) {
    colorEmitMask |= (1u << i);
  }
  out << "  float4 color = float4(1.0f);\n";
  for (u32 i = 0; i < kMaxRenderTargets; ++i) {
    if ((colorEmitMask & (1u << i)) != 0u) {
      out << "  float4 outColor" << i << " = float4(1.0f);\n";
    }
  }
  out << "  float4 ignoredColor = float4(0.0f);\n";
  out << "  float4 outSecondaryColor = float4(0.0f);\n";
  // R-SHADER-FS-DEAD-OT: SM2+ pixel shaders never write to oT* registers
  // and the SM1.x `mov tN, …` pattern is the only producer. Scanning
  // the module lets us skip the dead 8 × float4 zero-init loop per
  // fragment for the common case. The compiler appears to DCE it
  // anyway (~1% measured), but the IR-level skip is the source of
  // truth.
  const bool usesTexcoordOut = pixelUsesTexcoordOut(module);
  if (usesTexcoordOut) {
    out << "  float4 outTexcoord[" << kMaxTextureStages << "];\n";
    if (module.major == 1u) {
      out << "  for (uint i = 0; i < " << kMaxTextureStages
          << "u; ++i) { outTexcoord[i] = dxmt9_select_texcoord(in, i); }\n";
    } else {
      out << "  for (uint i = 0; i < " << kMaxTextureStages
          << "u; ++i) { outTexcoord[i] = float4(0.0f, 0.0f, 0.0f, 1.0f); }\n";
    }
  }
  out << "  float4 ignoredTexcoord = float4(0.0f);\n";
  out << "  float4 dxmt9_texm = float4(0.0f);\n";
  out << "  float4 outPosition = float4(0.0f);\n";
  out << "  float outDepth = in.position.z;\n";
  out << "  float outFogFactor = 1.0f;\n";
  out << "  float outPointSize = 1.0f;\n";
	  out << "  int a0 = 0;\n";
	  out << "  int aL = 0;\n";
	  if (useTempArray) {
	    out << "  float4 r[" << tempCount << "];\n";
	    out << "  for (uint i = 0; i < " << tempCount
	        << "u; ++i) { r[i] = float4(0.0f); }\n";
	  } else {
	    for (u32 i = 0; i < 32u; ++i) {
	      if ((pixelScratchUsage.tempMask & (1u << i)) != 0u) {
	        out << "  float4 r" << i << " = float4(0.0f);\n";
	      }
	    }
	  }
    emitConstantBindings(out, false, constantUsage, constantAccess);
    emitPredicateBindings(out, shaderUsesPredicateRegisters(module));
    std::vector<FlowBlock> controlStack;
    std::vector<bool> callConditionalStack;
    std::vector<std::string> callReturnStack;
    u32 legacyM3x3PadCount = 0;
    for (size_t instructionIndex = 0; instructionIndex < module.instructions.size(); ++instructionIndex) {
      const auto& instruction = module.instructions[instructionIndex];
    if (instruction.opcode == kD3DSIO_COMMENT || instruction.opcode == kD3DSIO_PHASE) {
      continue;
    }
    out << "  // " << opcodeName(instruction.opcode);
    for (size_t i = 0; i < instruction.operands.size(); ++i) {
      const bool destination = i == 0;
      out << (i == 0 ? " " : ", ");
      if (instruction.opcode == kD3DSIO_DEF && i > 0) {
        out << formatFloatLiteral(std::bit_cast<f32>(instruction.operands[i]));
      } else if (instruction.opcode == kD3DSIO_DEFI && i > 0) {
        out << static_cast<i32>(instruction.operands[i]);
      } else if (instruction.opcode == kD3DSIO_DEFB && i > 0) {
        out << (instruction.operands[i] != 0u ? "true" : "false");
      } else if ((instruction.opcode == kD3DSIO_LABEL || instruction.opcode == kD3DSIO_CALL
                  || instruction.opcode == kD3DSIO_CALLNZ) && i == 0) {
        out << "label" << decodeLabelIndex(instruction.operands[i]);
      } else {
        out << decodeOperandToken(instruction.operands[i], module.stage, destination);
      }
    }
    out << "\n";

    auto readSrc = [&](size_t index, bool clampSm1Constants = true) {
      if (index >= instruction.operands.size()) {
        std::ostringstream message;
        message << "missing D3D source operand"
                << " opcode=" << opcodeName(instruction.opcode)
                << " requestedIndex=" << index
                << " operandCount=" << instruction.operands.size();
        throw std::runtime_error(message.str());
      }
      const auto token = instruction.operands[index];
      auto reg = decodeOperandRegister(instruction, index, module.stage);
      std::string expr;
      if (module.major == 1u && module.minor < 4u && decodeRegisterType(token) == kD3DSPR_ADDR) {
        expr = "outTexcoord[" + std::to_string(std::min<u32>(decodeRegisterIndex(token), kMaxTextureStages - 1u)) + "]";
      } else if (reg.kind == D3DRegisterKind::Input) {
        expr = readPixelInputExpression(token, "in", pixelInputSemantics,
                                        context.enableHalfVSOut);
      } else {
        expr = readOperandExpression(instruction, reg, "float4(0.0f)", "in", false, false, "outPosition",
                                     "outColor", "outSecondaryColor", "outTexcoord", "outFogFactor",
                                     "outPointSize", "r", constantAccess, "p",
                                     nullptr, tempCount - 1u, kMaxTextureStages - 1u, useTempArray, true);
      }
      if (clampSm1Constants && module.major == 1u && reg.kind == D3DRegisterKind::ConstFloat) {
        expr = "clamp(" + expr + ", float4(-1.0f), float4(1.0f))";
      }
      expr = applySwizzle(expr, decodeSwizzle(token));
      expr = applySourceModifier(std::move(expr), decodeSourceModifier(token));
      return expr;
    };
    auto readSrcScalar = [&](size_t index, bool clampSm1Constants = true) {
      if (index >= instruction.operands.size()) {
        std::ostringstream message;
        message << "missing D3D source operand"
                << " opcode=" << opcodeName(instruction.opcode)
                << " requestedIndex=" << index
                << " operandCount=" << instruction.operands.size();
        throw std::runtime_error(message.str());
      }
      const auto token = instruction.operands[index];
      const u32 mod = decodeSourceModifier(token);
      if (hasReplicatedSwizzle(token) && mod != 9u && mod != 10u) {
        auto reg = decodeOperandRegister(instruction, index, module.stage);
        std::string expr;
        if (module.major == 1u && module.minor < 4u && decodeRegisterType(token) == kD3DSPR_ADDR) {
          expr = "outTexcoord[" + std::to_string(std::min<u32>(decodeRegisterIndex(token), kMaxTextureStages - 1u)) + "]";
        } else if (reg.kind == D3DRegisterKind::Input) {
          expr = readPixelInputExpression(token, "in", pixelInputSemantics,
                                          context.enableHalfVSOut);
        } else {
          expr = readOperandExpression(instruction, reg, "float4(0.0f)", "in", false, false, "outPosition",
                                       "outColor", "outSecondaryColor", "outTexcoord", "outFogFactor",
                                       "outPointSize", "r", constantAccess, "p",
                                       nullptr, tempCount - 1u, kMaxTextureStages - 1u, useTempArray, true);
        }
        if (clampSm1Constants && module.major == 1u && reg.kind == D3DRegisterKind::ConstFloat) {
          expr = "clamp(" + expr + ", float4(-1.0f), float4(1.0f))";
        }
        expr = "(" + expr + ")." + componentName(decodeSwizzle(token)[0]);
        return applyScalarSourceModifier(std::move(expr), mod);
      }
      return "(" + readSrc(index, clampSm1Constants) + ").x";
    };
    auto sourceIsVPos = [&](size_t index) {
      if (index >= instruction.operands.size()) {
        return false;
      }
      const auto reg = decodeOperandRegister(instruction, index, module.stage);
      return reg.kind == D3DRegisterKind::MiscType && reg.index == 0;
    };

    auto emitMaskedAssign = [&](const std::string& target, const std::string& value, u32 mask, bool scalar = false) {
      if (!scalar && mask == 0u) {
        return;
      }
      const std::string finalValue = instruction.foldedLiteral.has_value()
          ? value
          : applyDestModifier(value, decodeDestModifier(instruction.operands.empty() ? 0u : instruction.operands[0]));
      if (scalar) {
        out << "  " << target << " = " << finalValue << ".x;\n";
        return;
      }
      if (mask == 0xfu) {
        out << "  " << target << " = " << finalValue << ";\n";
      } else {
        const auto swz = writeMaskSwizzle(mask);
        out << "  " << target << "." << swz << " = (" << finalValue << ")." << swz << ";\n";
      }
    };
    auto pixelColorTarget = [](u32 index) {
      if (index >= kMaxRenderTargets) {
        return std::string("ignoredColor");
      }
      return std::string("outColor") + std::to_string(index);
    };
    auto pixelColorWriteTarget = [&](u32 index) {
      return module.major == 1u
          ? std::string(useTempArray ? "r[0]" : "r0")
          : pixelColorTarget(index);
    };
    auto texcoordTarget = [](u32 index) {
      if (index >= kMaxTextureStages) {
        return std::string("ignoredTexcoord");
      }
      return std::string("outTexcoord[") + std::to_string(index) + "]";
    };
    const bool forcePixelVFlip = ::dxmt9::debug::forcePixelVFlip();
    auto sampleCoord = [&](u32 sampler, const std::string& coord) {
      return sampleCoordExpression(samplerTextureType(module, context, sampler), coord, forcePixelVFlip);
    };
    auto widenDepthSample = [&](u32 sampler, std::string sample) {
      if (sampler < kMaxSamplers &&
          (context.sampledDepthTextureMask & (1u << sampler)) != 0u) {
        return std::string("float4(float3(") + sample + "), 1.0f)";
      }
      return sample;
    };
    auto wrapTextureSample = [&](u32 sampler, std::string sample) {
      if (context.useFunctionConstants) {
        return "dxmt9_maybe_x8(" + sample + ", (dxmt9_fc_x8_mask & (1u << " +
               std::to_string(sampler) + "u)) != 0u)";
      }
      if ((context.x8AlphaOneTextureMask & (1u << sampler)) != 0u) {
        return "dxmt9_x8_alpha_one(" + sample + ")";
      }
      return sample;
    };
    auto forceSampledDepthWhite = [&](u32 sampler) {
      return context.forceSampledDepthWhiteForDebug &&
          sampler < kMaxSamplers &&
          (context.sampledDepthTextureMask & (1u << sampler)) != 0u;
    };
    auto forceTextureWhite = [&](u32 sampler) {
      if (!context.forceTextureWhiteForDebug) {
        return false;
      }
      const u32 mask = context.forceTextureWhiteSamplerMaskForDebug;
      return mask == 0u ||
          (sampler < kMaxSamplers && (mask & (1u << sampler)) != 0u);
    };
    auto sampleTexture = [&](u32 sampler, const std::string& coord, u32 controls = 0u) {
      const auto textureType = samplerTextureType(module, context, sampler);
      const u32 textureControls = controls & 0x3u;
      if (controls != textureControls || textureControls == 0x3u) {
        throw std::runtime_error("unsupported TEX instruction controls");
      }
      const bool projected = textureControls == kD3DSI_TEXLD_PROJECT &&
          textureType != TextureType::Cube;
      const std::string effectiveCoord = projected
          ? "dxmt9_project_coord(" + coord + ")"
          : coord;
      if (forceTextureWhite(sampler) ||
          forceSampledDepthWhite(sampler)) {
        return std::string("float4(1.0f)");
      }
      if (context.unboundTextureFallback &&
          (sampler >= context.textures.size() || !context.textures[sampler])) {
        return std::string("float4(0.0f, 0.0f, 0.0f, 1.0f)");
      }
      if (sampler < kMaxSamplers &&
          (context.fetch4SamplerMask & (1u << sampler)) != 0u) {
        return wrapTextureSample(
            sampler, fetch4SampleExpression(sampler, effectiveCoord, forcePixelVFlip));
      }
      // D3DSAMP_MIPMAPLODBIAS (gap_d3d9 B.3): thread the per-sampler mip LOD
      // bias into the implicit-gradient sample. The bias rides the slot-4
      // SamplerLodBias uniform (8 stages). PSO-variant gated on the same flag
      // as the slot-4 param declaration above: when clear the sample is the
      // pre-feature plain-sample form with no bias() argument. Explicit-LOD /
      // gradient opcodes (TEXLDL/TEXLDD) supply their own level and are handled
      // at their own sites without bias().
      std::string biasExpression;
      if (textureControls == kD3DSI_TEXLD_BIAS) {
        biasExpression = "(" + coord + ").w";
      }
      if (emitLodBias && sampler < kMaxTextureStages) {
        const std::string samplerBias =
            "samplerLodBias.bias[" + std::to_string(sampler) + "]";
        biasExpression = biasExpression.empty()
            ? samplerBias
            : "(" + biasExpression + " + " + samplerBias + ")";
      }
      const std::string biasArg = biasExpression.empty()
          ? std::string{}
          : ", bias(" + biasExpression + ")";
      return wrapTextureSample(
          sampler,
          widenDepthSample(
              sampler,
              "tex" + std::to_string(sampler) + ".sample(samp" +
                  std::to_string(sampler) + ", " + sampleCoord(sampler, effectiveCoord) +
                  biasArg + ")"));
    };
    auto legacyStage = [&] {
      if (instruction.operands.empty()) {
        throw std::runtime_error("legacy texture opcode requires a destination/stage operand");
      }
      return std::min<u32>(decodeRegisterIndex(instruction.operands[0]), kMaxTextureStages - 1u);
    };
    auto legacyTexcoordInput = [&](u32 stage) {
      return texcoordInputExpression("in", stage, context.enableHalfVSOut);
    };
    auto legacySample = [&](u32 stage, const std::string& coord) {
      return sampleTexture(stage, coord);
    };
    auto legacyDstTarget = [&](u32 token) {
      const auto index = decodeRegisterIndex(token);
      switch (decodeRegisterType(token)) {
        case kD3DSPR_TEMP:
          return tempDestinationTarget(
              D3DRegisterRef{D3DRegisterKind::Temp, std::min<u32>(index, tempCount - 1u), 0u},
              tempCount - 1u, useTempArray);
        case kD3DSPR_ADDR:
          return index < kMaxTextureStages ? "outTexcoord[" + std::to_string(index) + "]"
                                           : std::string("ignoredTexcoord");
        case kD3DSPR_COLOROUT:
          return pixelColorWriteTarget(index);
        default: {
          const auto reg = decodeRegisterRef(token, module.stage);
          if (reg.kind == D3DRegisterKind::Temp) {
            return tempDestinationTarget(
                D3DRegisterRef{D3DRegisterKind::Temp, std::min<u32>(reg.index, tempCount - 1u), 0u},
                tempCount - 1u, useTempArray);
          }
          if (reg.kind == D3DRegisterKind::ColorOut) {
            return pixelColorWriteTarget(reg.index);
          }
          if (reg.kind == D3DRegisterKind::TexCoordOut) {
            return texcoordTarget(reg.index);
          }
          throw std::runtime_error("unsupported legacy texture destination");
        }
      }
    };
    auto legacyAssign = [&](const std::string& value) {
      emitMaskedAssign(legacyDstTarget(instruction.operands[0]), value, decodeWriteMask(instruction.operands[0]));
    };
    auto legacyDot = [&](size_t srcIndex) {
      const auto stage = legacyStage();
      return "dot((" + texcoordTarget(stage) + ").xyz, (" + readSrc(srcIndex) + ").xyz)";
    };
    auto legacyBumpCoord = [&](u32 stage, const std::string& base, const std::string& bump) {
      const auto s = std::to_string(stage);
      return "float4((" + base + ").xy + float2(ffpPs.bumpEnvMat[" + s + "].x * ((" + bump +
             ").x - 0.5f) + ffpPs.bumpEnvMat[" + s + "].z * ((" + bump +
             ").y - 0.5f), ffpPs.bumpEnvMat[" + s + "].y * ((" + bump +
             ").x - 0.5f) + ffpPs.bumpEnvMat[" + s + "].w * ((" + bump +
             ").y - 0.5f)), 0.0f, 1.0f)";
    };

    auto currentGuard = [&](const D3DDecodedInstruction& guardedInstruction) {
      std::vector<std::string> terms;
      if (!callReturnStack.empty()) {
        terms.push_back("!" + callReturnStack.back());
      }
      if (guardedInstruction.predicated) {
        terms.push_back("p[0]");
      }
      return combineBooleanTerms(terms);
    };
    auto guardedCondition = [&](const D3DDecodedInstruction& guardedInstruction,
                                const std::string& condition) {
      const auto guard = currentGuard(guardedInstruction);
      if (guard.empty()) {
        return condition;
      }
      std::vector<std::string> terms;
      terms.push_back(guard);
      terms.push_back(condition);
      return combineBooleanTerms(terms);
    };
    auto emitInstructionGuardOpen = [&] {
      const auto guard = currentGuard(instruction);
      if (guard.empty()) {
        return false;
      }
      out << "  if (" << guard << ") {\n";
      return true;
    };

    if (instruction.opcode == kDXMT9_INTERNAL_CALL_BEGIN) {
      const auto flag = "dxmt9_call_ret_" + std::to_string(instruction.controls);
      out << "  bool " << flag << " = false;\n";
      callReturnStack.push_back(flag);
      continue;
    }
    if (instruction.opcode == kDXMT9_INTERNAL_CALL_END) {
      if (callReturnStack.empty()) {
        throw std::runtime_error("internal CALL_END without CALL_BEGIN");
      }
      callReturnStack.pop_back();
      continue;
    }
    if (instruction.opcode == kDXMT9_INTERNAL_CALL_RET) {
      if (callReturnStack.empty()) {
        out << "  return dxmt9_make_fs_out(color, fsVolatile.sampleMask);\n";
      } else {
        out << "  " << callReturnStack.back() << " = true;\n";
      }
      continue;
    }
    if (instruction.opcode == kD3DSIO_LABEL) {
      if (instruction.operands.empty()) {
        throw std::runtime_error("LABEL requires a label operand");
      }
      out << "  // label " << decodeLabelIndex(instruction.operands[0]) << "\n";
      continue;
    }
    if (instruction.opcode == kD3DSIO_CALL) {
      if (instruction.operands.empty()) {
        throw std::runtime_error("CALL requires a label operand");
      }
      out << "  // call label " << decodeLabelIndex(instruction.operands[0]) << "\n";
      out << "  do {\n";
      callConditionalStack.push_back(false);
      continue;
    }
    if (instruction.opcode == kD3DSIO_CALLNZ) {
      if (instruction.operands.size() < 2) {
        throw std::runtime_error("CALLNZ requires a label operand and condition source");
      }
      out << "  // callnz label " << decodeLabelIndex(instruction.operands[0]) << "\n";
      out << "  if ((" << readSrc(1) << ").x != 0.0f) {\n";
      out << "  do {\n";
      callConditionalStack.push_back(true);
      continue;
    }
    if (instruction.opcode == kD3DSIO_RET) {
      if (!callConditionalStack.empty()) {
        const bool conditionalCall = callConditionalStack.back();
        callConditionalStack.pop_back();
        out << "  break;\n";
        out << "  } while (false);\n";
        if (conditionalCall) {
          out << "  }\n";
        }
      } else {
        out << "  return dxmt9_make_fs_out(color, fsVolatile.sampleMask);\n";
      }
      continue;
    }
    if (instruction.opcode == kD3DSIO_IF) {
      if (instruction.operands.empty()) {
        throw std::runtime_error("IF requires a condition operand");
      }
      const auto guard = currentGuard(instruction);
      out << "  if (" << guardedCondition(instruction, "(" + readSrc(0) + ").x != 0.0f") << ") {\n";
      controlStack.push_back(FlowBlock{instruction.opcode, false, guard});
      continue;
    }
    if (instruction.opcode == kD3DSIO_IFC) {
      if (instruction.operands.size() < 2) {
        throw std::runtime_error("IFC requires two source operands");
      }
      const char* op = "==";
      switch (instruction.controls & 0xfu) {
        case 1: op = ">";  break;  // D3DSPC_GT
        case 2: op = "=="; break;  // D3DSPC_EQ
        case 3: op = ">="; break;  // D3DSPC_GE
        case 4: op = "<";  break;  // D3DSPC_LT
        case 5: op = "!="; break;  // D3DSPC_NE
        case 6: op = "<="; break;  // D3DSPC_LE
        default: op = "=="; break;
      }
      const auto guard = currentGuard(instruction);
      out << "  if (" << guardedCondition(instruction, "(" + readSrc(0) + ").x " + op + " (" + readSrc(1) + ").x") << ") {\n";
      controlStack.push_back(FlowBlock{kD3DSIO_IF, false, guard});
      continue;
    }
    if (instruction.opcode == kD3DSIO_ELSE) {
      if (controlStack.empty() || controlStack.back().opcode != kD3DSIO_IF || controlStack.back().sawElse) {
        throw std::runtime_error("ELSE without matching IF");
      }
      controlStack.back().sawElse = true;
      if (controlStack.back().guard.empty()) {
        out << "  } else {\n";
      } else {
        out << "  } else if (" << controlStack.back().guard << ") {\n";
      }
      continue;
    }
    if (instruction.opcode == kD3DSIO_ENDIF) {
      if (controlStack.empty() || controlStack.back().opcode != kD3DSIO_IF) {
        throw std::runtime_error("ENDIF without matching IF");
      }
      controlStack.pop_back();
      out << "  }\n";
      continue;
    }
    if (instruction.opcode == kD3DSIO_LOOP || instruction.opcode == kD3DSIO_REP) {
      if (instruction.operands.empty()) {
        throw std::runtime_error("loop requires a count operand");
      }
      const auto loopIndex = instructionIndex;
      const auto countSource = instruction.opcode == kD3DSIO_LOOP && instruction.operands.size() > 1
                                   ? readSrc(1)
                                   : readSrc(0);
      const auto countExpr = "max(0, int(round(" + countSource + ".x)))";
      const auto guard = currentGuard(instruction);
      const auto loopGuard = guard.empty() ? std::string{} : guard + " && ";
      if (instruction.opcode == kD3DSIO_LOOP) {
        out << "  for (int dxmt9_loop_" << loopIndex << " = 0, dxmt9_loopCount_" << loopIndex << " = " << countExpr
            << "; " << loopGuard << "dxmt9_loop_" << loopIndex << " < dxmt9_loopCount_" << loopIndex << "; ++dxmt9_loop_"
            << loopIndex << ") {\n";
      } else {
        out << "  for (int dxmt9_rep_" << loopIndex << " = 0, dxmt9_repCount_" << loopIndex << " = " << countExpr
            << "; " << loopGuard << "dxmt9_rep_" << loopIndex << " < dxmt9_repCount_" << loopIndex << "; ++dxmt9_rep_"
            << loopIndex << ") {\n";
      }
      controlStack.push_back(FlowBlock{instruction.opcode, false, guard});
      continue;
    }
    if (instruction.opcode == kD3DSIO_ENDLOOP || instruction.opcode == kD3DSIO_ENDREP) {
      if (controlStack.empty() ||
          (instruction.opcode == kD3DSIO_ENDLOOP && controlStack.back().opcode != kD3DSIO_LOOP) ||
          (instruction.opcode == kD3DSIO_ENDREP && controlStack.back().opcode != kD3DSIO_REP)) {
        throw std::runtime_error("loop end without matching opener");
      }
      controlStack.pop_back();
      out << "  }\n";
      continue;
    }
    if (instruction.opcode == kD3DSIO_BREAK) {
      const auto guard = currentGuard(instruction);
      if (guard.empty()) {
        out << "  break;\n";
      } else {
        out << "  if (" << guard << ") { break; }\n";
      }
      continue;
    }
    if (instruction.opcode == kD3DSIO_BREAKP) {
      if (instruction.operands.empty()) {
        throw std::runtime_error("BREAKP requires a predicate operand");
      }
      out << "  if (" << guardedCondition(instruction, "(" + readSrc(0) + ").x != 0.0f") << ") { break; }\n";
      continue;
    }
    if (instruction.opcode == kD3DSIO_BREAKC) {
      if (instruction.operands.size() < 2) {
        throw std::runtime_error("BREAKC requires two source operands");
      }
      const char* op = "==";
      switch (instruction.controls & 0xfu) {
        case 1: op = ">";  break;  // D3DSPC_GT
        case 2: op = "=="; break;  // D3DSPC_EQ
        case 3: op = ">="; break;  // D3DSPC_GE
        case 4: op = "<";  break;  // D3DSPC_LT
        case 5: op = "!="; break;  // D3DSPC_NE
        case 6: op = "<="; break;  // D3DSPC_LE
        default: op = "=="; break;
      }
      out << "  if (" << guardedCondition(instruction, "(" + readSrc(0) + ").x " + op + " (" + readSrc(1) + ").x") << ") { break; }\n";
      continue;
    }

    const bool predicatedBody = emitInstructionGuardOpen();
    switch (instruction.opcode) {
      case kD3DSIO_NOP:
        break;
      case kD3DSIO_DEF: {
        const auto dst = decodeOperandRegister(instruction, 0, module.stage);
        requireSupportedDestinationAddressing(dst);
        const auto values = std::array<f32, 4>{std::bit_cast<f32>(instruction.operands[1]),
                                               std::bit_cast<f32>(instruction.operands[2]),
                                               std::bit_cast<f32>(instruction.operands[3]),
                                               std::bit_cast<f32>(instruction.operands[4])};
        if (dst.kind != D3DRegisterKind::ConstFloat) {
          std::ostringstream message;
          message << "DEF requires a float constant destination"
                  << " token=0x" << std::hex << instruction.operands[0]
                  << " regType=" << std::dec << decodeRegisterType(instruction.operands[0])
                  << " regIndex=" << dst.index
                  << " kind=" << static_cast<u32>(dst.kind);
          throw std::runtime_error(message.str());
        }
        // H226 — whenever the DEF literal is hoisted into an immutable
        // local by emitConstantBindings (direct or def-select mode), use
        // sites reference it and there is no array entry to overwrite.
        if (!constantAccess.hoistedFloatDefs()) {
          out << "  " << constantDestinationTarget(dst, false) << " = " << formatFloatVec4(values) << ";\n";
        }
        break;
      }
      case kD3DSIO_DEFI: {
        const auto dst = decodeOperandRegister(instruction, 0, module.stage);
        requireSupportedDestinationAddressing(dst);
        const auto values = std::array<i32, 4>{static_cast<i32>(instruction.operands[1]),
                                               static_cast<i32>(instruction.operands[2]),
                                               static_cast<i32>(instruction.operands[3]),
                                               static_cast<i32>(instruction.operands[4])};
        if (dst.kind != D3DRegisterKind::ConstInt) {
          throw std::runtime_error("DEFI requires an integer constant destination");
        }
        if (!constantAccess.hoistedIntDefs()) {
          out << "  " << constantDestinationTarget(dst, false) << " = " << formatIntVec4(values) << ";\n";
        }
        break;
      }
      case kD3DSIO_DEFB: {
        const auto dst = decodeOperandRegister(instruction, 0, module.stage);
        requireSupportedDestinationAddressing(dst);
        if (dst.kind != D3DRegisterKind::ConstBool) {
          throw std::runtime_error("DEFB requires a boolean constant destination");
        }
        if (!constantAccess.hoistedBoolDefs()) {
          out << "  " << constantDestinationTarget(dst, false) << " = "
              << (instruction.operands[1] != 0u ? "1u" : "0u") << ";\n";
        }
        break;
      }
      case kD3DSIO_MOV: {
        const auto dst = decodeOperandRegister(instruction, 0, module.stage);
        requireSupportedDestinationAddressing(dst);
        const auto dstMask = decodeWriteMask(instruction.operands[0]);
        const auto value = instruction.foldedLiteral.has_value()
            ? formatFloatVec4(*instruction.foldedLiteral)
            : readSrc(1);
        switch (dst.kind) {
          case D3DRegisterKind::Temp:
            emitMaskedAssign(tempDestinationTarget(dst, tempCount - 1u, useTempArray), value, dstMask);
            break;
          case D3DRegisterKind::ColorOut:
            emitMaskedAssign(pixelColorWriteTarget(dst.index), value, dstMask);
            break;
          case D3DRegisterKind::TexCoordOut:
            emitMaskedAssign(texcoordDestinationTarget(dst), value, dstMask);
            break;
          case D3DRegisterKind::DepthOut:
            emitMaskedAssign("outDepth", value, dstMask, true);
            break;
          case D3DRegisterKind::ConstFloat:
            out << "  " << constantDestinationTarget(dst, false) << " = " << value << ";\n";
            break;
          case D3DRegisterKind::ConstInt:
            out << "  " << constantDestinationTarget(dst, false) << " = int4(" << value << ");\n";
            break;
          case D3DRegisterKind::ConstBool:
            out << "  " << constantDestinationTarget(dst, false) << " = "
                << value << ".x != 0.0f ? 1u : 0u;\n";
            break;
          default:
            throw std::runtime_error("unsupported MOV destination");
        }
        break;
      }
      case kD3DSIO_MOVA: {
        if (instruction.operands.size() < 2) {
          throw std::runtime_error("MOVA requires 2 operands");
        }
        const auto dst = decodeOperandRegister(instruction, 0, module.stage);
        requireSupportedDestinationAddressing(dst);
        const auto dstMask = decodeWriteMask(instruction.operands[0]);
        const auto value = readSrc(1);
        switch (dst.kind) {
          case D3DRegisterKind::Address:
            // a0 is a 4-component address register; MOVA rounds each
            // component so later relative addressing can index by any of
            // a0.x/.y/.z/.w (matrix-palette skinning uses a0.x and a0.y).
            emitMovaAddressAssign(out, value, dstMask);
            break;
          case D3DRegisterKind::Loop:
            out << "  aL = int(round(" << value << ".x));\n";
            break;
          default:
            throw std::runtime_error("MOVA requires an address register destination");
        }
        break;
      }
      case kD3DSIO_SETP: {
        if (instruction.operands.size() < 2) {
          throw std::runtime_error("SETP requires 2 operands");
        }
        const auto dst = decodeOperandRegister(instruction, 0, module.stage);
        requireSupportedDestinationAddressing(dst);
        if (dst.kind != D3DRegisterKind::Predicate) {
          throw std::runtime_error("SETP requires a predicate register destination");
        }
        out << "  p[" << dst.index << "] = (" << readSrc(1) << ").x != 0.0f;\n";
        break;
      }
      case kD3DSIO_TEXKILL: {
        if (instruction.operands.empty()) {
          throw std::runtime_error("TEXKILL requires a source operand");
        }
        auto reg = decodeRegisterRef(instruction.operands[0], module.stage);
        if (!instruction.relAddrTokens.empty()) {
          reg.relAddrToken = instruction.relAddrTokens[0];
        }
        std::string value;
        if (reg.kind == D3DRegisterKind::Input) {
          value = readPixelInputExpression(instruction.operands[0], "in",
                                           pixelInputSemantics,
                                           context.enableHalfVSOut);
        } else {
          value = readOperandExpression(instruction, reg, "float4(0.0f)", "in", false, false, "outPosition",
                                        "outColor", "outSecondaryColor", "outTexcoord", "outFogFactor",
                                        "outPointSize", "r", constantAccess, "p",
                                        nullptr, tempCount - 1u, kMaxTextureStages - 1u, useTempArray, true);
        }
        out << "  if (" << texkillMaskCondition(value, decodeWriteMask(instruction.operands[0])) << ") {\n";
        out << "    discard_fragment();\n";
        out << "  }\n";
        break;
      }
      case kD3DSIO_ADD:
      case kD3DSIO_SUB:
      case kD3DSIO_MUL:
      case kD3DSIO_MAD:
      case kD3DSIO_MIN:
      case kD3DSIO_MAX:
      case kD3DSIO_SLT:
      case kD3DSIO_SGE:
      case kD3DSIO_EXP:
      case kD3DSIO_LOG:
      case kD3DSIO_LIT:
      case kD3DSIO_DST:
      case kD3DSIO_EXPP:
      case kD3DSIO_LOGP:
      case kD3DSIO_SINCOS:
      case kD3DSIO_M4x4:
      case kD3DSIO_M4x3:
      case kD3DSIO_M3x4:
      case kD3DSIO_M3x3:
      case kD3DSIO_M3x2:
      case kD3DSIO_RCP:
      case kD3DSIO_RSQ:
      case kD3DSIO_FRC:
      case kD3DSIO_LRP:
      case kD3DSIO_DP3:
      case kD3DSIO_DP4:
      case kD3DSIO_CND:
      case kD3DSIO_CMP:
      case kD3DSIO_DP2ADD:
      case kD3DSIO_POW:
      case kD3DSIO_CRS:
      case kD3DSIO_SGN:
      case kD3DSIO_ABS:
      case kD3DSIO_NRM:
      case kD3DSIO_TEX:
      case kD3DSIO_DSX:
      case kD3DSIO_DSY:
      case kD3DSIO_TEXLDD:
      case kD3DSIO_TEXLDL: {
        const auto dst = decodeOperandRegister(instruction, 0, module.stage);
        requireSupportedDestinationAddressing(dst);
        const auto dstMask = decodeWriteMask(instruction.operands[0]);
        std::string value;
        if (instruction.foldedLiteral.has_value()) {
          value = formatFloatVec4(*instruction.foldedLiteral);
        } else switch (instruction.opcode) {
          case kD3DSIO_ADD:
            value = "(" + readSrc(1) + " + " + readSrc(2) + ")";
            break;
          case kD3DSIO_SUB:
            value = "(" + readSrc(1) + " - " + readSrc(2) + ")";
            break;
          case kD3DSIO_MUL:
            value = "(" + readSrc(1) + " * " + readSrc(2) + ")";
            break;
          case kD3DSIO_MAD:
            value = "(" + readSrc(1) + " * " + readSrc(2) + " + " + readSrc(3) + ")";
            break;
          case kD3DSIO_MIN:
            value = "min(" + readSrc(1) + ", " + readSrc(2) + ")";
            break;
          case kD3DSIO_MAX:
            value = "max(" + readSrc(1) + ", " + readSrc(2) + ")";
            break;
          case kD3DSIO_SLT:
            value = "select(float4(0.0f), float4(1.0f), (" + readSrc(1) + ") < (" + readSrc(2) + "))";
            break;
          case kD3DSIO_SGE:
            value = "select(float4(0.0f), float4(1.0f), (" + readSrc(1) + ") >= (" + readSrc(2) + "))";
            break;
          case kD3DSIO_EXP:
          case kD3DSIO_EXPP:
            value = hasReplicatedSwizzle(instruction.operands[1])
                ? "float4(exp2(" + readSrcScalar(1) + "))"
                : "float4(exp2(" + readSrc(1) + "))";
            break;
          case kD3DSIO_LOG:
          case kD3DSIO_LOGP:
            value = hasReplicatedSwizzle(instruction.operands[1])
                ? "float4(log2(abs(" + readSrcScalar(1) + ")))"
                : "float4(log2(abs(" + readSrc(1) + ")))";
            break;
          case kD3DSIO_LIT: {
            // D3D9 LIT: see the corresponding emit in the SM2+ branch
            // above. Same expansion duplicated here so the SM1 lowering
            // path (which uses this separate switch) gets the lighting
            // helper too — Wine fp_special_test's vs_lit sub-case
            // depends on this opcode reaching MSL on vs_2_0.
            const auto src = readSrc(1);
            value = std::string("([&](){ float4 lit_src = ") + src + ";"
                    " float lit_x = lit_src.x;"
                    " float lit_y = lit_src.y;"
                    " float lit_w = clamp(lit_src.w, -128.0f, 128.0f);"
                    " float lit_z = (lit_x > 0.0f) ? pow(max(lit_y, 0.0f), lit_w) : 0.0f;"
                    " return float4(1.0f, max(lit_x, 0.0f), lit_z, 1.0f); }())";
            break;
          }
          case kD3DSIO_DST: {
            value = "dxmt9_dst(" + readSrc(1) + ", " + readSrc(2) + ")";
            break;
          }
          case kD3DSIO_SINCOS:
            value = makeSincosValue(readSrcScalar(1));
            break;
          case kD3DSIO_M4x4: {
            const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
            if (base.kind != D3DRegisterKind::ConstFloat) {
              throw std::runtime_error("M4x4 requires a float constant matrix base");
            }
            value = "dxmt9_m4x4(" + readSrc(1) + ", " + constantAccess.floatName(base.index + 0) + ", " +
                    constantAccess.floatName(base.index + 1) + ", " +
                    constantAccess.floatName(base.index + 2) + ", " +
                    constantAccess.floatName(base.index + 3) + ")";
            break;
          }
          case kD3DSIO_M4x3: {
            const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
            if (base.kind != D3DRegisterKind::ConstFloat) {
              throw std::runtime_error("M4x3 requires a float constant matrix base");
            }
            value = "dxmt9_m4x3(" + readSrc(1) + ", " + constantAccess.floatName(base.index + 0) + ", " +
                    constantAccess.floatName(base.index + 1) + ", " +
                    constantAccess.floatName(base.index + 2) + ")";
            break;
          }
          case kD3DSIO_M3x4: {
            const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
            if (base.kind != D3DRegisterKind::ConstFloat) {
              throw std::runtime_error("M3x4 requires a float constant matrix base");
            }
            value = "dxmt9_m3x4(" + readSrc(1) + ", " + constantAccess.floatName(base.index + 0) + ", " +
                    constantAccess.floatName(base.index + 1) + ", " +
                    constantAccess.floatName(base.index + 2) + ", " +
                    constantAccess.floatName(base.index + 3) + ")";
            break;
          }
          case kD3DSIO_M3x3: {
            const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
            if (base.kind != D3DRegisterKind::ConstFloat) {
              throw std::runtime_error("M3x3 requires a float constant matrix base");
            }
            value = "dxmt9_m3x3(" + readSrc(1) + ", " + constantAccess.floatName(base.index + 0) + ", " +
                    constantAccess.floatName(base.index + 1) + ", " +
                    constantAccess.floatName(base.index + 2) + ")";
            break;
          }
          case kD3DSIO_M3x2: {
            const auto base = decodeRegisterRef(instruction.operands[2], module.stage);
            if (base.kind != D3DRegisterKind::ConstFloat) {
              throw std::runtime_error("M3x2 requires a float constant matrix base");
            }
            value = "dxmt9_m3x2(" + readSrc(1) + ", " + constantAccess.floatName(base.index + 0) + ", " +
                    constantAccess.floatName(base.index + 1) + ")";
            break;
          }
          case kD3DSIO_RCP:
            // Keep the SM1/pixel path identical to the vertex path above:
            // preserve sign and the zero-to-infinity edge.
            value = hasReplicatedSwizzle(instruction.operands[1])
                ? "float4(1.0f / (" + readSrcScalar(1) + "))"
                : "float4(1.0f) / " + readSrc(1);
            break;
          case kD3DSIO_RSQ:
            value = hasReplicatedSwizzle(instruction.operands[1])
                ? "float4(rsqrt(abs(" + readSrcScalar(1) + ")))"
                : "rsqrt(abs(" + readSrc(1) + "))";
            break;
          case kD3DSIO_FRC:
            value = "fract(" + readSrc(1) + ")";
            break;
          case kD3DSIO_LRP:
            value = "mix(" + readSrc(3) + ", " + readSrc(2) + ", " + readSrc(1) + ")";
            break;
          case kD3DSIO_DP3:
            value = "float4(dot((" + readSrc(1) + ").xyz, (" + readSrc(2) + ").xyz))";
            break;
          case kD3DSIO_DP4:
            value = "float4(dot(" + readSrc(1) + ", " + readSrc(2) + "))";
            break;
          case kD3DSIO_CND:
            if (instruction.coissue && module.stage == D3DShaderStage::Pixel &&
                module.major == 1u && module.minor < 4u) {
              value = readSrc(2);
            } else {
              value = "select(" + readSrc(3) + ", " + readSrc(2) + ", " + readSrc(1) + " > float4(0.5f))";
            }
            break;
          case kD3DSIO_CMP:
            value = "select(" + readSrc(3) + ", " + readSrc(2) + ", " + readSrc(1) + " >= float4(0.0f))";
            break;
          case kD3DSIO_DP2ADD:
            value = "float4(dot((" + readSrc(1) + ").xy, (" + readSrc(2) + ").xy) + (" + readSrc(3) + ").x)";
            break;
          case kD3DSIO_POW:
            value = (hasReplicatedSwizzle(instruction.operands[1]) &&
                     hasReplicatedSwizzle(instruction.operands[2]))
                ? "float4(pow(abs(" + readSrcScalar(1) + "), " + readSrcScalar(2) + "))"
                : "pow(abs(" + readSrc(1) + "), " + readSrc(2) + ")";
            break;
          case kD3DSIO_CRS:
            value = "float4(cross((" + readSrc(1) + ").xyz, (" + readSrc(2) + ").xyz), 0.0f)";
            break;
          case kD3DSIO_SGN:
            value = "sign(" + readSrc(1) + ")";
            break;
          case kD3DSIO_ABS:
            value = "abs(" + readSrc(1) + ")";
            break;
          case kD3DSIO_NRM:
            value = "float4(normalize((" + readSrc(1) + ").xyz), 0.0f)";
            break;
          case kD3DSIO_TEX:
            {
              const auto sampler =
                  module.major == 1u ? legacyStage() : textureSamplerIndex(instruction, module.stage);
              const auto coord =
                  module.major == 1u && module.minor < 4u ? texcoordTarget(sampler) : readSrc(1);
              value = sampleTexture(sampler, coord,
                                    module.major >= 2u ? instruction.controls : 0u);
            }
            break;
          case kD3DSIO_DSX:
            value = sourceIsVPos(1) ? "float4(1.0f, 0.0f, 0.0f, 0.0f)" : "dfdx(" + readSrc(1) + ")";
            break;
          case kD3DSIO_DSY:
            value = sourceIsVPos(1) ? "float4(0.0f, 1.0f, 0.0f, 0.0f)" : "dfdy(" + readSrc(1) + ")";
            break;
          case kD3DSIO_TEXLDD:
            {
              const auto sampler = textureSamplerIndex(instruction, module.stage);
              const auto coord = readSrc(1);
              const auto ddx = readSrc(3);
              const auto ddy = readSrc(4);
              if (forceTextureWhite(sampler) ||
                  forceSampledDepthWhite(sampler)) {
                value = "float4(1.0f)";
              } else if (context.unboundTextureFallback &&
                  (sampler >= context.textures.size() || !context.textures[sampler])) {
                value = "float4(0.0f, 0.0f, 0.0f, 1.0f)";
              } else if (sampler < kMaxSamplers &&
                         (context.fetch4SamplerMask & (1u << sampler)) != 0u) {
                value = wrapTextureSample(
                    sampler, fetch4SampleExpression(sampler, coord, forcePixelVFlip));
              } else {
                value = wrapTextureSample(
                    sampler,
                    widenDepthSample(
                        sampler,
                        "tex" + std::to_string(sampler) + ".sample(samp" +
                            std::to_string(sampler) + ", " + sampleCoord(sampler, coord) +
                            ", " + textureGradientExpression(
                                      samplerTextureType(module, context, sampler), ddx,
                                      ddy) + ")"));
              }
            }
            break;
	          case kD3DSIO_TEXLDL:
	            {
	              const auto sampler = textureSamplerIndex(instruction, module.stage);
	              const auto coord = readSrc(1);
	              if (forceTextureWhite(sampler) ||
	                  forceSampledDepthWhite(sampler)) {
	                value = "float4(1.0f)";
	              } else if (context.unboundTextureFallback &&
	                  (sampler >= context.textures.size() || !context.textures[sampler])) {
	                value = "float4(0.0f, 0.0f, 0.0f, 1.0f)";
	              } else if (sampler < kMaxSamplers &&
	                         (context.fetch4SamplerMask & (1u << sampler)) != 0u) {
	                value = wrapTextureSample(
	                    sampler, fetch4SampleExpression(sampler, coord, forcePixelVFlip));
	              } else {
	                value = wrapTextureSample(
                      sampler,
                      widenDepthSample(
                          sampler,
                          "tex" + std::to_string(sampler) + ".sample(samp" +
                              std::to_string(sampler) + ", " + sampleCoord(sampler, coord) +
                              ", level(" + coord + ".w))"));
	              }
	            }
	            break;
          default:
            throw std::runtime_error("unsupported arithmetic opcode");
        }
        switch (dst.kind) {
          case D3DRegisterKind::Temp:
            emitMaskedAssign(tempDestinationTarget(dst, tempCount - 1u, useTempArray), value, dstMask);
            break;
          case D3DRegisterKind::Input:
            if (module.major == 1u && decodeRegisterType(instruction.operands[0]) == kD3DSPR_ADDR) {
              emitMaskedAssign(texcoordTarget(dst.index), value, dstMask);
              break;
            }
            throw std::runtime_error("unsupported arithmetic input destination");
          case D3DRegisterKind::ColorOut:
            emitMaskedAssign(pixelColorWriteTarget(dst.index), value, dstMask);
            break;
          case D3DRegisterKind::TexCoordOut:
            emitMaskedAssign(texcoordDestinationTarget(dst), value, dstMask);
            break;
          case D3DRegisterKind::DepthOut:
            emitMaskedAssign("outDepth", value, dstMask, true);
            break;
          case D3DRegisterKind::ConstFloat:
            out << "  " << constantDestinationTarget(dst, false) << " = " << value << ";\n";
            break;
          case D3DRegisterKind::ConstInt:
            out << "  " << constantDestinationTarget(dst, false) << " = int4(" << value << ");\n";
            break;
          case D3DRegisterKind::ConstBool:
            out << "  " << constantDestinationTarget(dst, false) << " = "
                << value << ".x != 0.0f ? 1u : 0u;\n";
            break;
          default:
            throw std::runtime_error("unsupported arithmetic destination");
        }
        break;
      }
      case kD3DSIO_DCL:
        break;
      case kD3DSIO_TEXCOORD: {
        if (module.major != 1u) {
          throw std::runtime_error("TEXCOORD is only implemented for SM1.x pixel shaders");
        }
        if (module.minor >= 4u) {
          legacyAssign(readSrc(1));
        } else {
          const auto stage = legacyStage();
          legacyAssign("float4(saturate((" + legacyTexcoordInput(stage) + ").xyz), 1.0f)");
        }
        break;
      }
      case kD3DSIO_TEXBEM:
      case kD3DSIO_TEXBEML: {
        const auto stage = legacyStage();
        const auto coord = legacyBumpCoord(stage, texcoordTarget(stage), readSrc(1));
        std::string value = legacySample(stage, coord);
        if (instruction.opcode == kD3DSIO_TEXBEML) {
          value = "(" + value + " * saturate((" + readSrc(1) + ").z * ffpPs.bumpEnvLum[" +
                  std::to_string(stage) + "].x + ffpPs.bumpEnvLum[" + std::to_string(stage) + "].y))";
        }
        legacyAssign(value);
        break;
      }
      case kD3DSIO_TEXREG2AR: {
        const auto stage = legacyStage();
        const auto src = readSrc(1);
        legacyAssign(legacySample(stage, "float4((" + src + ").w, (" + src + ").x, 0.0f, 1.0f)"));
        break;
      }
      case kD3DSIO_TEXREG2GB: {
        const auto stage = legacyStage();
        const auto src = readSrc(1);
        legacyAssign(legacySample(stage, "float4((" + src + ").y, (" + src + ").z, 0.0f, 1.0f)"));
        break;
      }
      case kD3DSIO_TEXM3x2PAD:
        out << "  dxmt9_texm.x = " << legacyDot(1) << ";\n";
        break;
      case kD3DSIO_TEXM3x2TEX: {
        const auto stage = legacyStage();
        out << "  dxmt9_texm.y = " << legacyDot(1) << ";\n";
        legacyAssign(legacySample(stage, "dxmt9_texm"));
        break;
      }
      case kD3DSIO_TEXM3x3PAD: {
        const char component = (legacyM3x3PadCount++ % 2u) == 0u ? 'x' : 'y';
        out << "  dxmt9_texm." << component << " = " << legacyDot(1) << ";\n";
        break;
      }
      case kD3DSIO_TEXM3x3TEX: {
        const auto stage = legacyStage();
        out << "  dxmt9_texm.z = " << legacyDot(1) << ";\n";
        legacyM3x3PadCount = 0;
        legacyAssign(legacySample(stage, "dxmt9_texm"));
        break;
      }
      case kD3DSIO_TEXM3x3DIFF:
        throw std::runtime_error("reserved legacy texture opcode: " + opcodeName(instruction.opcode));
      case kD3DSIO_TEXM3x3SPEC: {
        const auto stage = legacyStage();
        out << "  dxmt9_texm.z = " << legacyDot(1) << ";\n";
        legacyM3x3PadCount = 0;
        const auto eye = readSrc(2, /*clampSm1Constants=*/false);
        legacyAssign(legacySample(stage, "float4(reflect(normalize((" + eye + ").xyz), "
                                  "normalize(dxmt9_texm.xyz)), 1.0f)"));
        break;
      }
      case kD3DSIO_TEXM3x3VSPEC: {
        const auto stage = legacyStage();
        const auto s0 = stage >= 2u ? stage - 2u : 0u;
        const auto s1 = stage >= 1u ? stage - 1u : 0u;
        out << "  dxmt9_texm.z = " << legacyDot(1) << ";\n";
        legacyM3x3PadCount = 0;
        const auto eye = "float3(" + texcoordTarget(s0) + ".w, " + texcoordTarget(s1) + ".w, " +
                         texcoordTarget(stage) + ".w)";
        legacyAssign(legacySample(stage, "float4(reflect(normalize(" + eye + "), "
                                  "normalize(dxmt9_texm.xyz)), 1.0f)"));
        break;
      }
      case kD3DSIO_BEM: {
        const auto stage = legacyStage();
        legacyAssign(legacyBumpCoord(stage, readSrc(1), readSrc(2)));
        break;
      }
      case kD3DSIO_TEXDEPTH:
        out << "  outDepth = clamp((" << readSrc(0) << ").x / min((" << readSrc(0)
            << ").y, 1.0f), 0.0f, 1.0f);\n";
        break;
      case kD3DSIO_TEXREG2RGB: {
        const auto stage = legacyStage();
        legacyAssign(legacySample(stage, readSrc(1)));
        break;
      }
      case kD3DSIO_TEXDP3TEX: {
        const auto stage = legacyStage();
        legacyAssign(legacySample(stage, "float4(" + legacyDot(1) + ", 0.0f, 0.0f, 1.0f)"));
        break;
      }
      case kD3DSIO_TEXM3x2DEPTH:
        out << "  dxmt9_texm.y = " << legacyDot(1) << ";\n";
        out << "  outDepth = dxmt9_texm.y == 0.0f ? 1.0f : clamp(dxmt9_texm.x / dxmt9_texm.y, 0.0f, 1.0f);\n";
        break;
      case kD3DSIO_TEXDP3:
        legacyAssign("float4(" + legacyDot(1) + ")");
        break;
      case kD3DSIO_TEXM3x3:
        out << "  dxmt9_texm.z = " << legacyDot(1) << ";\n";
        legacyM3x3PadCount = 0;
        legacyAssign("float4(dxmt9_texm.xyz, 1.0f)");
        break;
      default:
        throw std::runtime_error("unsupported D3D opcode: " + opcodeName(instruction.opcode));
    }
    if (predicatedBody) {
      out << "  }\n";
    }
    }
    if (!controlStack.empty()) {
      throw std::runtime_error("unbalanced D3D control flow");
    }
  if (!callConditionalStack.empty()) {
    throw std::runtime_error("unbalanced D3D CALL/RET");
  }
  if (!callReturnStack.empty()) {
    throw std::runtime_error("unbalanced internal D3D CALL frame");
  }
  if (module.major == 1u) {
    out << "  color = " << (useTempArray ? "r[0]" : "r0") << ";\n";
  } else {
    out << "  color = outColor0;\n";
  }
  if (emitAlphaTestTail) {
    if (fcEnabled) {
      out << "  if (dxmt9_fc_alpha_test) {\n";
    }
    // H228 — single-variant alpha test: runtime-gated on the per-draw
    // FsVolatile immediate (0 = off, else D3DCMPFUNC). Comparison semantics
    // are byte-identical to the historical ffpPs.alphaTestFunc switch.
    out << "  if (fsVolatile.alphaTest != 0u) {\n";
    out << "    bool pass = true;\n";
    out << "    switch (fsVolatile.alphaTest) {\n";
    out << "      case 2u: pass = color.a < fsVolatile.alphaRef; break;\n";
    out << "      case 3u: pass = color.a == fsVolatile.alphaRef; break;\n";
    out << "      case 4u: pass = color.a <= fsVolatile.alphaRef; break;\n";
    out << "      case 5u: pass = color.a > fsVolatile.alphaRef; break;\n";
    out << "      case 6u: pass = color.a != fsVolatile.alphaRef; break;\n";
    out << "      case 7u: pass = color.a >= fsVolatile.alphaRef; break;\n";
    out << "      case 8u: pass = true; break;\n";
    out << "      default: pass = true; break;\n";
    out << "    }\n";
    out << "    if (!pass) {\n";
    out << "      discard_fragment();\n";
    out << "    }\n";
    out << "  }\n";
    if (fcEnabled) {
      out << "  }\n";
    }
  }
  if (emitFogTail) {
    if (fcFogEligible) {
      out << "  if (dxmt9_fc_fog) {\n";
    }
		  out << "  if (ffpPs.fogMode != 0u) {\n";
		  out << "    color = dxmt9_apply_fog(color, ffpPs, in.position.z, "
          << stageInFloatRead(context, "in.fogFactor") << ");\n";
		  out << "  }\n";
    if (fcFogEligible) {
      out << "  }\n";
    }
  }
	  if (sanitizeNonFiniteForDebug) {
	    out << "  if (!all(isfinite(color))) color = float4(1.0f, 0.0f, 1.0f, 1.0f);\n";
	  }
		  out << "  outColor0 = color;\n";
		  if (usesFragmentOutStruct) {
		    out << "  FSOut result;\n";
		    for (u32 i = 0; i < colorOutputCount; ++i) {
		      out << "  result.color" << i << " = "
		          << castColorOut(i, std::string("outColor") + std::to_string(i)) << ";\n";
		    }
		    if (writesDepth) {
		      out << "  result.depth = outDepth;\n";
		    }
		    if (emitSampleMask) {
		      out << "  result.sampleMask = fsVolatile.sampleMask;\n";
		    }
		    out << "  return result;\n";
		  } else {
	    out << "  return color;\n";
	  }
	  out << "}\n";
  out << "// decoded d3d hash " << module.hash << "\n";
  return out.str();
}

bool irOptDisabledByEnv() {
  const char* env = std::getenv("DXMT_DISABLE_SHADER_IR_OPT");
  return env != nullptr && env[0] != '\0' && std::strcmp(env, "0") != 0;
}

}  // namespace

std::string makeTranslatedVertexSource(const ShaderRef& shader,
                                       const ShaderSourceContext& context) {
  auto module = translateD3DBytecodeToSpirv(shader, true, context);
  if (context.enableIrOpt && !irOptDisabledByEnv()) {
    ShaderIrOptOptions opt{};
    opt.hasVsOutLayout = true;
    opt.vsOutTexcoordMask = context.vsOutLayout.texcoordMask;
    opt.vsOutColor = context.vsOutLayout.color;
    opt.vsOutSecondaryColor = context.vsOutLayout.secondaryColor;
    opt.vsOutFogFactor = context.vsOutLayout.fogFactor;
    opt.vsOutPointSize = context.vsOutLayout.pointSize;
    optimizeShaderIr(module, opt);
  }
  return translateSpirvToMsl(module, context, true);
}

std::string makeTranslatedFragmentSource(const ShaderRef& shader,
                                         const ShaderSourceContext& context) {
  auto module = translateD3DBytecodeToSpirv(shader, false, context);
  if (context.enableIrOpt && !irOptDisabledByEnv()) {
    optimizeShaderIr(module);
  }
  return translateSpirvToMsl(module, context, false);
}

}  // namespace dxmt9::translator::detail_

namespace dxmt9::translator {

std::string makeTranslatedVertexSource(const ::dxmt9::core::ShaderRef& shader,
                                        const ::dxmt9::drawshader::ShaderSourceContext& context) {
  return detail_::makeTranslatedVertexSource(shader, context);
}

std::string makeTranslatedFragmentSource(const ::dxmt9::core::ShaderRef& shader,
                                          const ::dxmt9::drawshader::ShaderSourceContext& context) {
  return detail_::makeTranslatedFragmentSource(shader, context);
}

::dxmt9::shaders::VSOutLayout collectTranslatedFragmentVaryingLiveness(
    const ::dxmt9::core::ShaderRef& shader,
    const ::dxmt9::drawshader::ShaderSourceContext& context) {
  auto module = detail_::translateD3DBytecodeToSpirv(shader, /*vertex=*/false, context);
  return detail_::collectFragmentVaryingLiveness(
      module, context.fogActive && !context.stripFogForDebug);
}

::dxmt9::shaders::VSOutLayout collectTranslatedFragmentVaryingLiveness(
    const ::dxmt9::d3d9bc::SpirvModule& module,
    bool includeFogTail) {
  return detail_::collectFragmentVaryingLiveness(module, includeFogTail);
}

namespace test {

::dxmt9::d3d9bc::SpirvModule decodeD3DBytecodeForTest(const ::dxmt9::core::ShaderRef& shader,
                                                       bool vertex,
                                                       const ::dxmt9::core::fixture::DrawDesc& desc) {
  return detail_::translateD3DBytecodeToSpirv(
      shader, vertex, ::dxmt9::drawshader::makeShaderSourceContext(desc));
}

::dxmt9::d3d9bc::D3DRegisterRef decodeRegisterRefForTest(std::uint32_t token,
                                                          ::dxmt9::d3d9bc::D3DShaderStage stage) {
  return detail_::decodeRegisterRef(token, stage);
}

std::array<std::uint8_t, 4> decodeSwizzleForTest(std::uint32_t token) {
  return detail_::decodeSwizzle(token);
}

std::uint32_t decodeSourceModifierForTest(std::uint32_t token) {
  return detail_::decodeSourceModifier(token);
}

std::uint32_t decodeDestModifierForTest(std::uint32_t token) {
  return detail_::decodeDestModifier(token);
}

std::uint32_t decodeWriteMaskForTest(std::uint32_t token) {
  return detail_::decodeWriteMask(token);
}

bool tokenHasRelativeAddressingForTest(std::uint32_t token) {
  return detail_::tokenHasRelativeAddressing(token);
}

std::string formatFloatLiteralBitsForTest(std::uint32_t bits) {
  return detail_::formatFloatLiteral(std::bit_cast<float>(bits));
}

}  // namespace test

}  // namespace dxmt9::translator
