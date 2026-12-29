// @formal-binding: domain=shader lean=Dxmt9MslValidator.MslValidator
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"

#include "shader/msl/dxmt9_ffp_shaders.hpp"
#include "shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/abi/dxmt9_vertex_descriptor.hpp"
#include "shader/abi/dxmt9_vs_const_banks.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace dxmt9::ir {

namespace {

using ::dxmt9::util::Overloaded;

constexpr const char* kLaneChars = "xyzw";
char laneChar(u8 lane) noexcept {
  return kLaneChars[lane & 3u];
}

std::string formatFloatLiteral(float value) {
  return formatMslFloatLiteralBits(std::bit_cast<u32>(value));
}

std::string scalarTypeMslName(ScalarType s, u8 lanes) {
  std::string base = "float";
  switch (s) {
    case ScalarType::Void:
      return "void";
    case ScalarType::Bool:
      base = "bool";
      break;
    case ScalarType::Int32:
      base = "int";
      break;
    case ScalarType::UInt32:
      base = "uint";
      break;
    case ScalarType::Float16:
      base = "half";
      break;
    case ScalarType::Float32:
      base = "float";
      break;
  }
  if (lanes <= 1u) return base;
  return base + std::to_string(lanes);
}

std::string textureTypeName(core::TextureType tt, bool depth, bool useHalf = false) {
  if (depth && tt == core::TextureType::TwoD) return "depth2d<float>";
  const char* elem = useHalf ? "half" : "float";
  switch (tt) {
    case core::TextureType::Cube:
      return std::string("texturecube<") + elem + ">";
    case core::TextureType::Volume:
      return std::string("texture3d<") + elem + ">";
    case core::TextureType::TwoD:
    case core::TextureType::Array2D:
    default:
      return std::string("texture2d<") + elem + ">";
  }
}

core::TextureType textureTypeForStage(const IrModule& mod, u32 stage) noexcept {
  for (const auto& s : mod.samplers) {
    if (s.index == stage) return s.textureType;
  }
  return core::TextureType::TwoD;
}

std::string emitRawVertexLoadExpr(const LoadVertexStream& lvs) {
  const std::string stream = "stream" + std::to_string(lvs.stream);
  const std::string base = (lvs.stream == 0u) ? "base" : ("base" + std::to_string(lvs.stream));
  const std::string off = base + " + " + std::to_string(lvs.offsetBytes) + "u";
  switch (lvs.d3dType) {
    case 0u:
      return "float4(dxmt9_load_f32(" + stream + ", " + off + "), 0.0f, 0.0f, 1.0f)";
    case 1u:
      return "float4(dxmt9_load_f32x2(" + stream + ", " + off + "), 0.0f, 1.0f)";
    case 2u:
      return "float4(dxmt9_load_f32x3(" + stream + ", " + off + "), 1.0f)";
    case 3u:
      return "dxmt9_load_f32x4(" + stream + ", " + off + ")";
    case 4u:
      return "dxmt9_load_d3dcolor(" + stream + ", " + off + ")";
    case 5u:
      return "dxmt9_load_u8x4(" + stream + ", " + off + ")";
    case 6u:
      return "float4(dxmt9_load_i16x2(" + stream + ", " + off + "), 0.0f, 1.0f)";
    case 7u:
      return "dxmt9_load_i16x4(" + stream + ", " + off + ")";
    case 8u:
      return "dxmt9_load_u8x4_unorm(" + stream + ", " + off + ")";
    case 9u:
      return "float4(dxmt9_load_i16x2_snorm(" + stream + ", " + off + "), 0.0f, 1.0f)";
    case 10u:
      return "dxmt9_load_i16x4_snorm(" + stream + ", " + off + ")";
    case 11u:
      return "float4(dxmt9_load_u16x2_unorm(" + stream + ", " + off + "), 0.0f, 1.0f)";
    case 12u:
      return "dxmt9_load_u16x4_unorm(" + stream + ", " + off + ")";
    case 13u:
      return "dxmt9_load_udec3(" + stream + ", " + off + ")";
    case 14u:
      return "dxmt9_load_dec3n(" + stream + ", " + off + ")";
    case 15u:
      return "float4(dxmt9_load_f16x2(" + stream + ", " + off + "), 0.0f, 1.0f)";
    case 16u:
      return "dxmt9_load_f16x4(" + stream + ", " + off + ")";
    default:
      return "float4(0.0f)";
  }
}

std::string emitPixelInputExpr(const IrModule& mod, const IrAbiContract& abi,
                               const InputDecl& inDecl) {
  if (inDecl.semantic == InputSemantic::VPos) {
    return "float4(in.position.xy - float2(0.5f), in.position.zw)";
  }
  if (inDecl.semantic == InputSemantic::VFace) {
    return "float4(frontFacing ? 1.0f : -1.0f)";
  }
  if (inDecl.semantic == InputSemantic::PointCoord) {
    return "dxmt9_pointCoord";
  }
  if (mod.major >= 3u) {
    if (inDecl.usage > shaders::kMaxD3dDeclUsage) {
      return inDecl.type.lanes == 1u ? "0.0f" : "float4(0.0f)";
    }
    const auto resolved = shaders::resolveSm3VaryingSlot(
        abi.vsOutLayout, static_cast<u8>(inDecl.usage), static_cast<u8>(inDecl.usageIndex));
    const bool scalar = inDecl.type.lanes == 1u;
    switch (resolved.kind) {
      case shaders::ResolvedVaryingKind::SystemPosition:
        return "float4(in.position.xy - float2(0.5f), in.position.zw)";
      case shaders::ResolvedVaryingKind::SystemPointSize:
        return abi.vsOutLayout.pointSize ? (scalar ? "in.pointSize" : "float4(in.pointSize)")
                                         : (scalar ? "1.0f" : "float4(1.0f)");
      case shaders::ResolvedVaryingKind::LocnScalarF32:
        return scalar ? "in.fogFactor" : "float4(in.fogFactor)";
      case shaders::ResolvedVaryingKind::LocnFloat4: {
        if (resolved.extraSlot >= 0) {
          return "float4(in.extraVarying" + std::to_string(resolved.extraSlot) + ")";
        }
        if (resolved.locn == shaders::kColor0LocationIndex) return "float4(in.color)";
        if (resolved.locn == shaders::kColor1LocationIndex) return "float4(in.secondaryColor)";
        const u32 tcIdx = inDecl.usageIndex;
        const u8 w =
            tcIdx < shaders::kMaxVsOutTexcoords ? abi.vsOutLayout.texcoordWidth[tcIdx] : 4u;
        return shaders::vsoutWidenTexcoordExpr("in.texcoord" + std::to_string(tcIdx), w);
      }
      case shaders::ResolvedVaryingKind::FallbackOne:
        return scalar ? "1.0f" : "float4(1.0f)";
      case shaders::ResolvedVaryingKind::FallbackZero:
        return scalar ? "0.0f" : "float4(0.0f)";
      case shaders::ResolvedVaryingKind::FallbackTexDefault:
        return "float4(0.0f, 0.0f, 0.0f, 1.0f)";
    }
  }
  switch (inDecl.semantic) {
    case InputSemantic::Fog: {
      const bool scalar = inDecl.type.lanes == 1u;
      return abi.vsOutLayout.fogFactor ? (scalar ? "in.fogFactor" : "float4(in.fogFactor)")
                                       : (scalar ? "1.0f" : "float4(1.0f)");
    }
    case InputSemantic::PointSize: {
      const bool scalar = inDecl.type.lanes == 1u;
      return abi.vsOutLayout.pointSize ? (scalar ? "in.pointSize" : "float4(in.pointSize)")
                                       : (scalar ? "1.0f" : "float4(1.0f)");
    }
    case InputSemantic::Texcoord: {
      const u32 tcIdx = inDecl.registerIndex;
      if (tcIdx < shaders::kMaxVsOutTexcoords &&
          (abi.vsOutLayout.texcoordMask & (1u << tcIdx)) != 0u) {
        const u8 w = abi.vsOutLayout.texcoordWidth[tcIdx];
        return shaders::vsoutWidenTexcoordExpr("in.texcoord" + std::to_string(tcIdx), w);
      }
      return "float4(0.0f, 0.0f, 0.0f, 1.0f)";
    }
    case InputSemantic::Color: {
      if (inDecl.registerIndex == 0u) {
        return abi.vsOutLayout.color ? "float4(in.color)" : "float4(1.0f)";
      }
      if (inDecl.registerIndex == 1u) {
        return abi.vsOutLayout.secondaryColor ? "float4(in.secondaryColor)" : "float4(0.0f)";
      }
      if (inDecl.registerIndex == 3u) {
        return abi.vsOutLayout.fogFactor ? "float4(in.fogFactor)" : "float4(0.0f)";
      }
      return "float4(0.0f)";
    }
    case InputSemantic::Other: {
      if (inDecl.registerIndex < shaders::kMaxVsOutTexcoords &&
          (abi.vsOutLayout.texcoordMask & (1u << inDecl.registerIndex)) != 0u) {
        const u8 w = abi.vsOutLayout.texcoordWidth[inDecl.registerIndex];
        return shaders::vsoutWidenTexcoordExpr("in.texcoord" + std::to_string(inDecl.registerIndex),
                                               w);
      }
      return "float4(0.0f, 0.0f, 0.0f, 1.0f)";
    }
    default:
      return "float4(0.0f)";
  }
}

std::string emitRuntimeUniformExpr(const IrAbiContract& abi, const LoadRuntimeUniform& u) {
  const std::string vsConstsPrefix = "ffpVs.";
  const std::string psConstsPrefix = "ffpPs.";
  switch (u.field) {
    case RuntimeUniformField::ProgVsHalfPixelFixup:
      return vsConstsPrefix + "halfPixelFixup";
    case RuntimeUniformField::ProgVsClipPlaneMask:
      return vsConstsPrefix + "clipPlaneMask";
    case RuntimeUniformField::ProgVsClipPlanes:
      return vsConstsPrefix + "clipPlanes[" + std::to_string(u.index) + "]";
    case RuntimeUniformField::ProgVsPointSize:
      return vsConstsPrefix + "pointSize";
    case RuntimeUniformField::ProgVsPointSizeMin:
      return vsConstsPrefix + "pointSizeMin";
    case RuntimeUniformField::ProgVsPointSizeMax:
      return vsConstsPrefix + "pointSizeMax";
    case RuntimeUniformField::FfpPsTextureFactor:
      return psConstsPrefix + "textureFactor";
    case RuntimeUniformField::FfpPsStageConstant:
      return psConstsPrefix + "stageConstants[" + std::to_string(u.index) + "]";
    case RuntimeUniformField::FfpPsBumpEnvMat:
      return psConstsPrefix + "bumpEnvMat[" + std::to_string(u.index) + "]";
    case RuntimeUniformField::FfpPsBumpEnvLum:
      return "float4(" + psConstsPrefix + "bumpEnvLum[" + std::to_string(u.index) +
             "], 0.0f, 0.0f)";
    case RuntimeUniformField::FfpPsFogColor:
      return psConstsPrefix + "fogColor";
    case RuntimeUniformField::FfpPsFogMode:
      return psConstsPrefix + "fogMode";
    case RuntimeUniformField::FfpPsFogSource:
      return psConstsPrefix + "fogSource";
    case RuntimeUniformField::FfpPsFogStart:
      return psConstsPrefix + "fogStart";
    case RuntimeUniformField::FfpPsFogEnd:
      return psConstsPrefix + "fogEnd";
    case RuntimeUniformField::FfpPsFogDensity:
      return psConstsPrefix + "fogDensity";
    case RuntimeUniformField::DrawVolatileVsBoolMask:
      return "drawVolatile.vsBoolMask";
    case RuntimeUniformField::DrawVolatileVertexBaseIndex:
      return "drawVolatile.vertexBaseIndex";
    case RuntimeUniformField::DrawVolatileVertexStreamOffset:
      return "drawVolatile.vertexStreamOffset";
    case RuntimeUniformField::DrawVolatileVertexStreamStride:
      return "drawVolatile.vertexStreamStride";
    case RuntimeUniformField::DrawVolatileStreamInstanceDivisor:
      return "drawVolatile.streamInstanceDivisors[" + std::to_string(u.index) + "]";
    case RuntimeUniformField::FsVolatileAlphaTest:
      return "fsVolatile.alphaTest";
    case RuntimeUniformField::FsVolatileAlphaRef:
      return "fsVolatile.alphaRef";
    case RuntimeUniformField::FsVolatileSampleMask:
      return "fsVolatile.sampleMask";
    case RuntimeUniformField::FsVolatilePsBoolMask:
      return "fsVolatile.psBoolMask";
    case RuntimeUniformField::SamplerLodBiasValue:
      return abi.samplerLodBias ? ("samplerLodBias.bias[" + std::to_string(u.index) + "]") : "0.0f";
    case RuntimeUniformField::FfpVsScalarU32:
      return "as_type<uint>(ffpVs[" + std::to_string(u.index >> 2u) + "u][" +
             std::to_string(u.index & 3u) + "u])";
    case RuntimeUniformField::RawFloat4:
      if (u.source == RuntimeUniformSource::FfpVsConsts && abi.usesFfpVsConsts) {
        return "ffpVs[" + std::to_string(u.index) + "u]";
      }
      return "float4(0.0f)";
    default:
      return "float4(0.0f)";
  }
}

void emitFragmentDebugReturnBody(std::ostringstream& out, const IrAbiContract& abi,
                                 const std::string& expr) {
  out << "  FSOut result;\n";
  for (u32 i = 0u; i < abi.colorOutputCount; ++i) {
    const bool isHalf = i < 4u && ((abi.halfColorOutputMask & (1u << i)) != 0u);
    out << "  result.color" << i << " = " << (isHalf ? ("half4(" + expr + ")") : expr) << ";\n";
  }
  if (abi.writesDepth) {
    out << "  result.depth = in.position.z;\n";
  }
  if (abi.multisampleMaskActive) {
    out << "  result.sampleMask = fsVolatile.sampleMask;\n";
  }
  out << "  return result;\n";
}

}  // namespace

std::string formatMslFloatLiteralBits(std::uint32_t bits) {
  const u32 magnitude = bits & 0x7fffffffu;
  const u32 exponent = magnitude & 0x7f800000u;
  const u32 mantissa = magnitude & 0x007fffffu;
  if (exponent == 0x7f800000u && mantissa != 0u) {
    return std::string("NAN");
  }
  if (exponent == 0x7f800000u) {
    return (bits & 0x80000000u) != 0u ? std::string("-INFINITY") : std::string("INFINITY");
  }
  const float value = (magnitude == 0u) ? 0.0f : std::bit_cast<float>(bits);
  std::array<char, 64> buffer{};
  const auto converted =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, std::chars_format::general,
                    std::numeric_limits<float>::max_digits10);
  if (converted.ec != std::errc{}) {
    return std::string("0.0f");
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

std::expected<std::string, std::string> tryEmitRuntimeMslImpl(const IrModule& mod, bool fastMath,
                                                              MslTraceCollector* trace) {
  if (mod.hasUnsupportedLowering) {
    return std::unexpected(mod.diagnostic.empty() ? std::string("unsupported IR lowering")
                                                  : mod.diagnostic);
  }
  if (!mod.abiContract.has_value()) {
    return std::unexpected(
        std::string("emitRuntimeMsl requires post-ABI IrModule (call lowerRuntimeAbi)"));
  }
  const IrAbiContract& abi = *mod.abiContract;
  const VerifyResult vr = verifyIr(mod);
  if (!vr) {
    return std::unexpected("unverified IrModule in emitRuntimeMsl: " + vr.error().message);
  }

  const bool isVs = (mod.stage == d3d9bc::D3DShaderStage::Vertex);
  const bool textured = abi.usedSamplerMask != 0u;
  if (trace != nullptr) {
    trace->fastMath = fastMath;
    trace->isVs = isVs;
    trace->colorOutputCount = isVs ? 0u : abi.colorOutputCount;
    trace->halfColorOutputMask = isVs ? 0u : abi.halfColorOutputMask;
    trace->writesDepth = !isVs && abi.writesDepth;
    trace->multisampleMaskActive = !isVs && abi.multisampleMaskActive;
    trace->hasVFace = !isVs && abi.usesVFaceInput;
    trace->useFunctionConstants = !isVs && abi.useFunctionConstants;
    trace->usesDirectBanks = isVs ? abi.usesVsBankedFloat : abi.usesPsBankedFloat;
    trace->usesCompactInt = abi.usesCompactIntConsts;
    for (size_t i = 0u; i < mod.outputs.size(); ++i) {
      const auto& o = mod.outputs[i];
      ScalarType s = o.type.scalar;
      if (!isVs && o.semantic == OutputSemantic::Color && o.registerIndex < 4u &&
          ((abi.halfColorOutputMask & (1u << o.registerIndex)) != 0u)) {
        s = ScalarType::Float16;
      }
      trace->outFields.push_back(MslTraceOutField{static_cast<u32>(i), s, o.type.lanes});
    }
  }

  std::ostringstream out;
  const bool multiClip =
      isVs && (std::popcount(abi.clipPlaneMask & ((1u << core::kMaxClipPlanes) - 1u)) >= 2);
  shaders::ShaderPreludeOptions preludeOpts;
  preludeOpts.withClipDistances = isVs && (abi.clipPlaneMask != 0u);
  preludeOpts.withClipDistanceArray = multiClip;
  preludeOpts.vsOutLayout = abi.vsOutLayout;
  preludeOpts.centroidColor = abi.centroidColor;
  preludeOpts.centroidSecondaryColor = abi.centroidSecondaryColor;
  preludeOpts.flatColor = abi.flatColor;
  preludeOpts.flatSecondaryColor = abi.flatSecondaryColor;
  preludeOpts.centroidTexcoordMask = abi.centroidTexcoordMask;
  preludeOpts.centroidExtraVaryingMask = abi.centroidExtraVaryingMask;
  preludeOpts.centroidFogFactor = abi.centroidFogFactor;

  out << shaders::makeShaderPrelude(preludeOpts);

  if (isVs) {
    if (abi.vertexFetchMode == VertexFetchMode::StageIn) {
      out << "struct VSIn {\n";
      for (size_t i = 0u; i < abi.vertexInputs.size(); ++i) {
        const auto& vb = abi.vertexInputs[i];
        if (!vb.valid || !vb.read) continue;
        const auto info = shaders::vertexFormatInfo(vb.d3dType);
        out << "  " << info.mslType << " a" << i << " [[attribute(" << i << ")]];\n";
      }
      out << "};\n";
    }

    const bool emitMesh = (abi.meshEmulationMode != 0u);
    struct VsParam {
      std::string decl;
      std::string arg;
      std::string attr;
    };
    std::vector<VsParam> vsParams;
    auto pushVsSamplerParams = [&] {
      for (u32 s = 0u; s < core::kMaxVertexTextureSamplers; ++s) {
        if ((abi.usedSamplerMask & (1u << s)) == 0u) continue;
        const core::TextureType tt = textureTypeForStage(mod, s);
        vsParams.push_back({textureTypeName(tt, false) + " tex" + std::to_string(s),
                            "tex" + std::to_string(s), "[[texture(" + std::to_string(s) + ")]]"});
        vsParams.push_back({"sampler samp" + std::to_string(s), "samp" + std::to_string(s),
                            "[[sampler(" + std::to_string(s) + ")]]"});
        if (trace != nullptr) {
          trace->paramLines.push_back("PARAM TEX " + std::to_string(s) + " 0 0 0 " +
                                      std::to_string(static_cast<u32>(tt)));
          trace->paramLines.push_back("PARAM SMP " + std::to_string(s));
        }
      }
    };

    const bool directVsBanked = abi.usesVsBankedFloat;
    if (directVsBanked && mod.hasRelativeConstReads) {
      out << "inline float4 dxmt9_read_vs_bank_direct(uint idx,\n";
      out << "    constant float4* b0, constant float4* b1, constant float4* b2, constant float4* "
             "b3,\n";
      out << "    constant float4* b4, constant float4* b5, constant float4* b6, constant float4* "
             "b7,\n";
      out << "    constant float4* b8, constant float4* b9, constant float4* b10) {\n";
      out << "  if (idx < 32u) {\n";
      out << "    const uint o = idx & 7u;\n";
      out << "    switch (idx >> 3u) {\n";
      out << "      case 0u: return b0[o];\n";
      out << "      case 1u: return b1[o];\n";
      out << "      case 2u: return b2[o];\n";
      out << "      default: return b3[o];\n";
      out << "    }\n";
      out << "  }\n";
      out << "  const uint o = idx & 31u;\n";
      out << "  switch (idx >> 5u) {\n";
      out << "    case 1u: return b4[o];\n";
      out << "    case 2u: return b5[o];\n";
      out << "    case 3u: return b6[o];\n";
      out << "    case 4u: return b7[o];\n";
      out << "    case 5u: return b8[o];\n";
      out << "    case 6u: return b9[o];\n";
      out << "    default: return b10[o];\n";
      out << "  }\n";
      out << "}\n";
    }
    if (abi.vertexFetchMode == VertexFetchMode::StageIn) {
      vsParams.push_back({"VSIn stageIn", "stageIn", "[[stage_in]]"});
    }
    if (abi.usesVsConsts) {
      if (directVsBanked && abi.usesCompactIntConsts) {
        const u32 slot = shaders::generated::canonicalBufferSlot(
                             true, shaders::generated::MslBufferRole::VsIntConsts, 0u)
                             .value_or(0u);
        vsParams.push_back({"constant int4* vsIntConsts", "vsIntConsts",
                            "[[buffer(" + std::to_string(slot) + ")]]"});
        if (trace != nullptr) {
          trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kVsIntConsts) +
                                      " 0 " + std::to_string(slot));
        }
      } else {
        const u32 slot = shaders::generated::canonicalBufferSlot(
                             true, shaders::generated::MslBufferRole::VsConsts, 0u)
                             .value_or(0u);
        vsParams.push_back({"constant VsConsts& vsConsts", "vsConsts",
                            "[[buffer(" + std::to_string(slot) + ")]]"});
        if (trace != nullptr) {
          trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kVsConsts) +
                                      " 0 " + std::to_string(slot));
        }
      }
    }
    if (directVsBanked) {
      for (u32 b = 0u; b < uniform::kVsDirectBankCount; ++b) {
        if ((abi.usedVsBankMask & (1u << b)) == 0u) continue;
        const u32 slot = shaders::generated::canonicalBufferSlot(
                             true, shaders::generated::MslBufferRole::VsBank, b)
                             .value_or(0u);
        const std::string name = "vsBank" + std::to_string(b);
        vsParams.push_back(
            {"constant float4* " + name, name, "[[buffer(" + std::to_string(slot) + ")]]"});
        if (trace != nullptr) {
          trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kVsBank) +
                                      " " + std::to_string(b) + " " + std::to_string(slot));
        }
      }
    }
    if (abi.vertexFetchMode == VertexFetchMode::RawBufferPull) {
      const u32 stream0Slot = shaders::generated::canonicalBufferSlot(
                                  true, shaders::generated::MslBufferRole::RawStream, 0u)
                                  .value_or(1u);
      vsParams.push_back({"device const uchar* stream0", "stream0",
                          "[[buffer(" + std::to_string(stream0Slot) + ")]]"});
      if (trace != nullptr) {
        trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kRawStream) +
                                    " 0 " + std::to_string(stream0Slot));
      }
      for (u32 s = 1u; s < 16u; ++s) {
        if ((abi.vertexStreamMask & (1u << s)) == 0u) continue;
        const u32 slot = shaders::generated::canonicalBufferSlot(
                             true, shaders::generated::MslBufferRole::RawStream, s)
                             .value_or(0u);
        const std::string name = "stream" + std::to_string(s);
        vsParams.push_back(
            {"device const uchar* " + name, name, "[[buffer(" + std::to_string(slot) + ")]]"});
        if (trace != nullptr) {
          trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kRawStream) +
                                      " " + std::to_string(s) + " " + std::to_string(slot));
        }
      }
    }
    const u32 ffpVsSlot =
        shaders::generated::canonicalBufferSlot(true, shaders::generated::MslBufferRole::FfpVs, 0u)
            .value_or(3u);
    if (abi.usesFfpVsConsts) {
      vsParams.push_back(
          {"constant float4* ffpVs", "ffpVs", "[[buffer(" + std::to_string(ffpVsSlot) + ")]]"});
    } else {
      vsParams.push_back({"constant ProgVsFixupConsts& ffpVs", "ffpVs",
                          "[[buffer(" + std::to_string(ffpVsSlot) + ")]]"});
    }
    if (trace != nullptr) {
      trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kFfpVs) + " 0 " +
                                  std::to_string(ffpVsSlot));
    }
    pushVsSamplerParams();
    if (abi.usesDrawVolatile) {
      const u32 drawVolSlot = shaders::generated::canonicalBufferSlot(
                                  true, shaders::generated::MslBufferRole::DrawVolatile, 0u)
                                  .value_or(5u);
      vsParams.push_back({"constant DrawVolatile& drawVolatile", "drawVolatile",
                          "[[buffer(" + std::to_string(drawVolSlot) + ")]]"});
      if (trace != nullptr) {
        trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kDrawVolatile) +
                                    " 0 " + std::to_string(drawVolSlot));
      }
    }
    if (emitMesh) {
      out << "static inline VSOut dxmt9_vs_eval(uint iid,\n";
      for (const auto& vp : vsParams) {
        out << "                     " << vp.decl << ",\n";
      }
      out << "                     uint vid) {\n";
    } else {
      out << "vertex VSOut dxmt9_vs(uint iid [[instance_id]],\n";
      for (const auto& vp : vsParams) {
        out << "                     " << vp.decl << " " << vp.attr << ",\n";
      }
      out << "                     uint vid [[vertex_id]]) {\n";
    }
    if (abi.usesVsConsts) {
      if (directVsBanked && abi.usesCompactIntConsts) {
        out << "  (void)vsIntConsts;\n";
      } else {
        out << "  (void)vsConsts;\n";
      }
    }
    out << "  (void)ffpVs;\n";
    out << "  (void)vid;\n";
    out << "  (void)iid;\n";
    if (abi.usesDrawVolatile) {
      out << "  (void)drawVolatile;\n";
    }
    out << "  VSOut out;\n";
    out << "  float2 dxmt9_positions[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), "
           "float2(-1.0f, 3.0f) };\n";
    out << "  (void)dxmt9_positions;\n";

    if (abi.forceFullscreenVertex) {
      out << "  out.position = float4(dxmt9_positions[vid % 3], 0.0f, 1.0f);\n";
      if (abi.vsOutLayout.color) out << "  out.color = float4(1.0f);\n";
      if (abi.vsOutLayout.secondaryColor) out << "  out.secondaryColor = float4(0.0f);\n";
      for (u32 i = 0u; i < shaders::kMaxVsOutTexcoords; ++i) {
        if ((abi.vsOutLayout.texcoordMask & (1u << i)) != 0u) {
          const u8 w = abi.vsOutLayout.texcoordWidth[i];
          out << "  out.texcoord" << i << " = float4(0.0f, 0.0f, 0.0f, 1.0f)"
              << shaders::vsoutTexcoordSwizzle(w) << ";\n";
        }
      }
      for (u32 i = 0u; i < abi.vsOutLayout.extraVaryingCount && i < shaders::kMaxVsOutExtraVaryings;
           ++i) {
        out << "  out.extraVarying" << i << " = float4(0.0f);\n";
      }
      if (abi.vsOutLayout.fogFactor) out << "  out.fogFactor = 1.0f;\n";
      if (abi.vsOutLayout.pointSize) {
        out << "  out.pointSize = clamp(ffpVs.pointSize, ffpVs.pointSizeMin, "
               "ffpVs.pointSizeMax);\n";
      }
      if (preludeOpts.withClipDistanceArray) {
        out << "  for (uint i = 0u; i < 6u; ++i) out.clipDistance[i] = 1.0f;\n";
      } else if (preludeOpts.withClipDistances) {
        out << "  out.clipDistance0 = 1.0f;\n";
      }
      out << "  return out;\n";
      out << "}\n";
      out << "// decoded d3d hash " << mod.hash << "\n";
      if (trace != nullptr) {
        return std::unexpected(std::string("MSL trace unsupported in debug override mode"));
      }
      return out.str();
    }

    if (abi.vertexFetchMode == VertexFetchMode::RawBufferPull) {
      out << "  const uint stride = drawVolatile.vertexStreamStride != 0u ? "
             "drawVolatile.vertexStreamStride : "
          << abi.vertexDefaultStride << "u;\n";
      out << "  const int vertexIndex = max(0, int(vid) + drawVolatile.vertexBaseIndex);\n";
      out << "  const uint base = drawVolatile.vertexStreamOffset + uint(vertexIndex) * stride;\n";
      out << "  (void)base;\n";
      for (u32 s = 1u; s < 16u; ++s) {
        if ((abi.vertexStreamMask & (1u << s)) == 0u) continue;
        out << "  const uint stride" << s << " = " << abi.vertexStreamStrides[s] << "u;\n";
        out << "  const uint element" << s << " = drawVolatile.streamInstanceDivisors[" << s
            << "] != 0u ? iid / drawVolatile.streamInstanceDivisors[" << s
            << "] : uint(vertexIndex);\n";
        out << "  const uint base" << s << " = element" << s << " * stride" << s << ";\n";
      }
    }
  } else {
    out << "struct FSOut {\n";
    for (u32 i = 0u; i < abi.colorOutputCount; ++i) {
      const bool isHalf = i < 4u && ((abi.halfColorOutputMask & (1u << i)) != 0u);
      out << "  " << (isHalf ? "half4" : "float4") << " color" << i << " [[color(" << i << ")]];\n";
    }
    if (abi.writesDepth) {
      out << "  float depth [[depth(any)]];\n";
    }
    if (abi.multisampleMaskActive) {
      out << "  uint sampleMask [[sample_mask]];\n";
    }
    out << "};\n";

    if (abi.usesSamplerLodBias) {
      out << "struct SamplerLodBias {\n";
      out << "  float bias[" << core::kMaxFragmentSamplers << "];\n";
      out << "};\n";
    }
    if (abi.useFunctionConstants) {
      out << "constant uint dxmt9_fc_alpha_test [[function_constant(1)]];\n";
      out << "constant uint dxmt9_fc_fog [[function_constant(2)]];\n";
      if (trace != nullptr) {
        trace->paramLines.push_back("PARAM FC 1");
        trace->paramLines.push_back("PARAM FC 2");
      }
    }

    const bool directPsBanked = abi.usesPsBankedFloat;
    if (directPsBanked && mod.hasRelativeConstReads) {
      out << "inline float4 dxmt9_read_ps_bank_direct(uint idx,\n";
      out << "    constant float4* b0, constant float4* b1, constant float4* b2, constant float4* "
             "b3,\n";
      out << "    constant float4* b4, constant float4* b5, constant float4* b6) {\n";
      out << "  const uint o = idx & 31u;\n";
      out << "  switch (idx >> 5u) {\n";
      out << "    case 0u: return b0[o];\n";
      out << "    case 1u: return b1[o];\n";
      out << "    case 2u: return b2[o];\n";
      out << "    case 3u: return b3[o];\n";
      out << "    case 4u: return b4[o];\n";
      out << "    case 5u: return b5[o];\n";
      out << "    default: return b6[o];\n";
      out << "  }\n";
      out << "}\n";
    }
    std::vector<std::string> fsParams;
    fsParams.push_back("VSOut in [[stage_in]]");
    if (abi.usesVFaceInput) {
      fsParams.push_back("bool frontFacing [[front_facing]]");
    }
    bool hasPointCoordInput = abi.usesPointCoordInput;
    if (!hasPointCoordInput) {
      for (const auto& in : mod.inputs) {
        if (in.semantic == InputSemantic::PointCoord) {
          hasPointCoordInput = true;
          break;
        }
      }
    }
    if (hasPointCoordInput) {
      fsParams.push_back("float2 dxmt9_pointCoord [[point_coord]]");
      if (trace != nullptr) trace->hasPointCoord = true;
    }
    auto tileInputVarName = [](u8 idx) -> std::string {
      return idx == 0u ? std::string("dxmt9_tile_color_in")
                       : ("dxmt9_tile_color_in_" + std::to_string(static_cast<u32>(idx)));
    };
    for (u8 ti = 0u; ti < abi.fusedTileInputCount && ti < abi.fusedTileInputSamplers.size(); ++ti) {
      if (abi.fusedTileInputSamplers[ti] < core::kMaxFragmentSamplers &&
          abi.fusedTileLogicalSlots[ti] < 8u) {
        const u8 slot = abi.fusedTileLogicalSlots[ti];
        const bool tileIsHalf = slot < abi.colorOutputCount && slot < 4u &&
                                ((abi.halfColorOutputMask & (1u << slot)) != 0u);
        fsParams.push_back(std::string(tileIsHalf ? "half4 " : "float4 ") + tileInputVarName(ti) +
                           " [[color(" + std::to_string(static_cast<u32>(slot)) + ")]]");
        if (trace != nullptr) {
          trace->paramLines.push_back(
              "PARAM TILE " + std::to_string(static_cast<u32>(abi.fusedTileInputSamplers[ti])) +
              " " + std::to_string(static_cast<u32>(slot)));
        }
      }
    }
    if (abi.usesPsConsts) {
      if (directPsBanked && abi.usesCompactIntConsts) {
        const u32 slot = shaders::generated::canonicalBufferSlot(
                             false, shaders::generated::MslBufferRole::PsIntConsts, 0u)
                             .value_or(0u);
        fsParams.push_back("constant int4* psIntConsts [[buffer(" + std::to_string(slot) + ")]]");
        if (trace != nullptr) {
          trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kPsIntConsts) +
                                      " 0 " + std::to_string(slot));
        }
      } else {
        const u32 slot = shaders::generated::canonicalBufferSlot(
                             false, shaders::generated::MslBufferRole::PsConsts, 0u)
                             .value_or(0u);
        fsParams.push_back("constant PsConsts& psConsts [[buffer(" + std::to_string(slot) + ")]]");
        if (trace != nullptr) {
          trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kPsConsts) +
                                      " 0 " + std::to_string(slot));
        }
      }
    }
    if (directPsBanked) {
      for (u32 b = 0u; b < uniform::kPsConstBankCount; ++b) {
        if ((abi.usedPsBankMask & (1u << b)) == 0u) continue;
        const u32 slot = shaders::generated::canonicalBufferSlot(
                             false, shaders::generated::MslBufferRole::PsBank, b)
                             .value_or(0u);
        fsParams.push_back("constant float4* psBank" + std::to_string(b) + " [[buffer(" +
                           std::to_string(slot) + ")]]");
        if (trace != nullptr) {
          trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kPsBank) +
                                      " " + std::to_string(b) + " " + std::to_string(slot));
        }
      }
    }
    if (abi.usesFfpPsConsts) {
      const u32 slot = shaders::generated::canonicalBufferSlot(
                           false, shaders::generated::MslBufferRole::FfpPs, 0u)
                           .value_or(3u);
      fsParams.push_back("constant FfpPsConsts& ffpPs [[buffer(" + std::to_string(slot) + ")]]");
      if (trace != nullptr) {
        trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kFfpPs) + " 0 " +
                                    std::to_string(slot));
      }
    }
    if (textured) {
      for (u32 s = 0u; s < core::kMaxSamplers; ++s) {
        if ((abi.usedSamplerMask & (1u << s)) == 0u) continue;
        const bool depth = (abi.sampledDepthUsedMask & (1u << s)) != 0u;
        const bool isShadow = !depth ? false : ((abi.shadowCompareUsedMask & (1u << s)) != 0u);
        const bool useHalfTex = !depth && ((abi.fetch4SamplerMask & (1u << s)) == 0u) &&
                                ((abi.halfSampleSafeMask & (1u << s)) != 0u);
        const core::TextureType tt = textureTypeForStage(mod, s);
        fsParams.push_back(textureTypeName(tt, depth, useHalfTex) + " tex" + std::to_string(s) +
                           " [[texture(" + std::to_string(s) + ")]], sampler samp" +
                           std::to_string(s) + " [[sampler(" + std::to_string(s) + ")]]");
        if (trace != nullptr) {
          trace->paramLines.push_back("PARAM TEX " + std::to_string(s) + " " + (depth ? "1" : "0") +
                                      " " + (isShadow ? "1" : "0") + " " +
                                      (useHalfTex ? "1" : "0") + " " +
                                      std::to_string(static_cast<u32>(tt)));
          trace->paramLines.push_back("PARAM SMP " + std::to_string(s));
        }
      }
    }
    if (abi.usesSamplerLodBias) {
      const u32 slot = shaders::generated::canonicalBufferSlot(
                           false, shaders::generated::MslBufferRole::SamplerLodBias, 0u)
                           .value_or(4u);
      fsParams.push_back("constant SamplerLodBias& samplerLodBias [[buffer(" +
                         std::to_string(slot) + ")]]");
      if (trace != nullptr) {
        trace->paramLines.push_back("PARAM BUF " +
                                    std::to_string(MslTraceBufRole::kSamplerLodBias) + " 0 " +
                                    std::to_string(slot));
      }
    }
    if (abi.usesFsVolatile) {
      const u32 slot = shaders::generated::canonicalBufferSlot(
                           false, shaders::generated::MslBufferRole::FsVolatile, 0u)
                           .value_or(5u);
      fsParams.push_back("constant FsVolatile& fsVolatile [[buffer(" + std::to_string(slot) +
                         ")]]");
      if (trace != nullptr) {
        trace->paramLines.push_back("PARAM BUF " + std::to_string(MslTraceBufRole::kFsVolatile) +
                                    " 0 " + std::to_string(slot));
      }
    }
    out << "fragment FSOut dxmt9_fs(";
    for (size_t i = 0u; i < fsParams.size(); ++i) {
      if (i > 0u) out << ",\n                     ";
      out << fsParams[i];
    }
    out << ") {\n";
    if (abi.usesPsConsts) {
      if (directPsBanked && abi.usesCompactIntConsts) {
        out << "  (void)psIntConsts;\n";
      } else {
        out << "  (void)psConsts;\n";
      }
    }
    if (abi.usesFsVolatile) {
      out << "  (void)fsVolatile;\n";
    }
    if (abi.usesFfpPsConsts) {
      out << "  (void)ffpPs;\n";
    }
    if (hasPointCoordInput) {
      bool readsPointCoord = false;
      for (const auto& inst : mod.instructions) {
        if (inst.dead) continue;
        if (const auto* li = std::get_if<LoadInput>(&inst.payload)) {
          if (li->input.valid() && li->input.id < mod.inputs.size() &&
              mod.inputs[li->input.id].semantic == InputSemantic::PointCoord) {
            readsPointCoord = true;
            break;
          }
        }
      }
      if (!readsPointCoord) {
        out << "  (void)dxmt9_pointCoord;\n";
      }
    }

    if (abi.forceFragmentColor) {
      emitFragmentDebugReturnBody(out, abi, "float4(1.0f, 0.0f, 1.0f, 1.0f)");
      out << "}\n";
      out << "// decoded d3d hash " << mod.hash << "\n";
      if (trace != nullptr) {
        return std::unexpected(std::string("MSL trace unsupported in debug override mode"));
      }
      return out.str();
    }
    if (abi.fragmentDebugMode != 0u) {
      std::string dbgExpr = "float4(0.0f, 1.0f, 0.0f, 1.0f)";
      switch (abi.fragmentDebugMode) {
        case 1u:
          dbgExpr = "float4(fract(dxmt9_select_texcoord(in, 0u).xy), 0.0f, 1.0f)";
          break;
        case 2u:
          dbgExpr = "float4(saturate(dxmt9_select_texcoord(in, 0u).xy), 0.0f, 1.0f)";
          break;
        case 3u:
          if (textured) dbgExpr = "float4(tex0.sample(samp0, float2(0.5f, 0.5f)))";
          break;
        case 4u:
          if (textured) dbgExpr = "float4(tex0.sample(samp0, dxmt9_select_texcoord(in, 0u).xy))";
          break;
        case 5u:
          if (textured) {
            dbgExpr =
                "float4(tex0.sample(samp0, clamp(dxmt9_select_texcoord(in, 0u).xy, float2(0.0f), "
                "float2(1.0f))))";
          }
          break;
        case 6u:
          if (textured) {
            dbgExpr =
                "float4(tex0.sample(samp0, float2(dxmt9_select_texcoord(in, 0u).x, 1.0f - "
                "dxmt9_select_texcoord(in, 0u).y)))";
          }
          break;
        default:
          break;
      }
      emitFragmentDebugReturnBody(out, abi, dbgExpr);
      out << "}\n";
      out << "// decoded d3d hash " << mod.hash << "\n";
      if (trace != nullptr) {
        return std::unexpected(std::string("MSL trace unsupported in debug override mode"));
      }
      return out.str();
    }
    out << "  FSOut result;\n";
  }

  // Hoist DEF literals if needed for relative constant lookups.
  const bool hoistDefFloats = !mod.hasRuntimeConstWrites && !mod.defFloats.empty() &&
                              mod.defFloats.size() <= 64u && mod.hasRelativeConstReads;
  if (hoistDefFloats) {
    for (const auto& [k, v] : mod.defFloats) {
      out << "  const float4 dxmt9_cdef" << k << " = float4(" << formatFloatLiteral(v[0]) << ", "
          << formatFloatLiteral(v[1]) << ", " << formatFloatLiteral(v[2]) << ", "
          << formatFloatLiteral(v[3]) << ");\n";
    }
  }

  // Hoist Fetch4 texel-center offset (0.498046875 / texSize) once per stage at entry (LICM).
  u32 fetch4StageMask = 0u;
  for (const auto& inst : mod.instructions) {
    if (inst.dead) continue;
    if (const auto* st = std::get_if<SampleTex>(&inst.payload)) {
      if (st->kind == SampleKind::Fetch4 && st->sampler.valid() &&
          st->sampler.id < mod.samplers.size()) {
        const u32 stage = mod.samplers[st->sampler.id].index;
        if (stage < 32u) fetch4StageMask |= (1u << stage);
      }
    }
  }
  for (u32 stage = 0u; stage < 32u; ++stage) {
    if ((fetch4StageMask & (1u << stage)) != 0u) {
      out << "  const float2 dxmt9_fetch4_ofs_" << stage << " = float2(0.498046875f) / float2(tex"
          << stage << ".get_width(), tex" << stage << ".get_height());\n";
    }
  }

  for (const auto& sc : mod.scratches) {
    const u32 count = std::max(1u, sc.count);
    out << "  float4 scratch" << sc.id.id << "[" << count << "];\n";
    out << "  for (uint i = 0u; i < " << count << "u; ++i) { scratch" << sc.id.id
        << "[i] = float4(0.0f); }\n";
  }

  auto effScalar = [&](u32 instIdx) -> ScalarType { return mod.instructions[instIdx].type.scalar; };
  auto effTypeName = [&](u32 instIdx) {
    return scalarTypeMslName(effScalar(instIdx), mod.instructions[instIdx].type.lanes);
  };
  auto vname = [&](ValueId v) { return "v" + std::to_string(v.id); };
  auto castExpr = [&](ValueId v, ScalarType targetScalar) -> std::string {
    const ScalarType srcScalar = effScalar(v.id);
    if (srcScalar == targetScalar) return vname(v);
    return scalarTypeMslName(targetScalar, mod.instructions[v.id].type.lanes) + "(" + vname(v) +
           ")";
  };

  // Mark blocks emitted inside nested `{ ... }` scopes (IfNode/LoopNode/CallNode)
  // so their SSA definitions are pre-declared at function scope and remain in
  // scope for single-predecessor merges (1-exit CallNode / 1-exit IfNode).
  std::vector<u8> blockNested(mod.blocks.size(), 0u);
  auto markNestedBlocks = [&](auto& self, const std::vector<StructuredNode>& nodes,
                              u32 depth) -> void {
    for (const auto& node : nodes) {
      std::visit(Overloaded{
                     [&](const BlockNode& bn) {
                       if (depth > 0u && bn.block.id < blockNested.size()) {
                         blockNested[bn.block.id] = 1u;
                       }
                     },
                     [&](const IfNode& ifn) {
                       self(self, ifn.thenBody, depth + 1u);
                       self(self, ifn.elseBody, depth + 1u);
                     },
                     [&](const LoopNode& ln) {
                       if (ln.header.id < blockNested.size()) {
                         blockNested[ln.header.id] = 1u;
                       }
                       self(self, ln.body, depth + 1u);
                     },
                     [&](const CallNode& cn) { self(self, cn.body, depth + 1u); },
                     [&](const BreakNode&) {},
                     [&](const CallRetNode&) {},
                     [&](const ReturnNode&) {},
                 },
                 node);
    }
  };
  markNestedBlocks(markNestedBlocks, mod.structuredBody, 0u);

  std::vector<u8> predeclaredInst(mod.instructions.size(), 0u);
  using EdgeKey = std::pair<u32, u32>;
  std::map<EdgeKey, std::vector<std::pair<ValueId, ValueId>>> edgePhiCopies;
  for (u32 b = 0u; b < mod.blocks.size(); ++b) {
    for (u32 idx : mod.blocks[b].instIndices) {
      const auto& inst = mod.instructions[idx];
      if (inst.dead) continue;
      if (const auto* phi = std::get_if<Phi>(&inst.payload)) {
        out << "  " << effTypeName(idx) << " " << vname(inst.result) << ";\n";
        predeclaredInst[idx] = 1u;
        if (trace != nullptr) trace->predeclared.push_back(inst.result.id);
        for (const auto& [predBb, inVal] : phi->incoming) {
          edgePhiCopies[{predBb.id, b}].push_back({inst.result, inVal});
        }
      } else if (blockNested[b] != 0u && !inst.type.isVoid()) {
        out << "  " << effTypeName(idx) << " " << vname(inst.result) << " = {};\n";
        predeclaredInst[idx] = 1u;
        if (trace != nullptr) trace->predeclared.push_back(inst.result.id);
      }
    }
  }

  const u32 maxConstIdx = isVs ? (core::kMaxVertexConstants - 1u) : (core::kMaxPixelConstants - 1u);

  auto emitConstFloatExpr = [&](const LoadConstFloat& x, const std::string& indent, u32 instIdx,
                                std::optional<u32>* outBank = nullptr,
                                std::optional<u32>* outOff = nullptr) {
    if (!x.relAddr.has_value()) {
      if (!mod.hasRuntimeConstWrites) {
        if (auto it = mod.defFloats.find(x.index); it != mod.defFloats.end()) {
          const auto& v = it->second;
          return "float4(" + formatFloatLiteral(v[0]) + ", " + formatFloatLiteral(v[1]) + ", " +
                 formatFloatLiteral(v[2]) + ", " + formatFloatLiteral(v[3]) + ")";
        }
      }
      if (isVs && abi.usesVsBankedFloat) {
        const u32 c = std::min(x.index, maxConstIdx);
        const u32 bk = uniform::vsDirectBankForReg(c);
        const u32 off = uniform::vsDirectBankLocalOffset(c);
        if (outBank != nullptr) *outBank = bk;
        if (outOff != nullptr) *outOff = off;
        return std::string("vsBank") + std::to_string(bk) + "[" + std::to_string(off) + "]";
      }
      if (!isVs && abi.usesPsBankedFloat) {
        const u32 c = std::min(x.index, maxConstIdx);
        const u32 bk = c >> 5u;
        const u32 off = c & 31u;
        if (outBank != nullptr) *outBank = bk;
        if (outOff != nullptr) *outOff = off;
        return std::string("psBank") + std::to_string(bk) + "[" + std::to_string(off) + "]";
      }
      const u32 c = std::min(x.index, maxConstIdx);
      return std::string(isVs ? "vsConsts.vsFloatConst[" : "psConsts.psFloatConst[") +
             std::to_string(c) + "]";
    }
    const std::string riVar = "dxmt9_ri_" + std::to_string(instIdx);
    out << indent << "const uint " << riVar << " = uint(clamp(" << static_cast<i32>(x.index)
        << " + " << vname(*x.relAddr) << ", 0, " << static_cast<i32>(maxConstIdx) << "));\n";
    std::string expr =
        (isVs && abi.usesVsBankedFloat)
            ? ("dxmt9_read_vs_bank_direct(" + riVar +
               ", vsBank0, vsBank1, vsBank2, vsBank3, vsBank4, vsBank5, vsBank6, "
               "vsBank7, vsBank8, vsBank9, vsBank10)")
            : ((!isVs && abi.usesPsBankedFloat)
                   ? ("dxmt9_read_ps_bank_direct(" + riVar +
                      ", psBank0, psBank1, psBank2, psBank3, psBank4, psBank5, psBank6)")
                   : (std::string(isVs ? "vsConsts.vsFloatConst[" : "psConsts.psFloatConst[") +
                      riVar + "]"));
    if (hoistDefFloats) {
      if (mod.defFloats.size() >= 2u) {
        const u32 minDef = mod.defFloats.begin()->first;
        const u32 maxDef = mod.defFloats.rbegin()->first;
        const std::string baseVar = "dxmt9_rb_" + std::to_string(instIdx);
        out << indent << "const float4 " << baseVar << " = " << expr << ";\n";
        std::ostringstream sel;
        sel << "((" << riVar << " >= " << minDef << "u && " << riVar << " <= " << maxDef
            << "u) ? (";
        for (const auto& [k, _] : mod.defFloats) {
          sel << "(" << riVar << " == " << k << "u ? dxmt9_cdef" << k << " : ";
        }
        sel << baseVar;
        for (size_t k = 0u; k < mod.defFloats.size(); ++k) {
          sel << ")";
        }
        sel << ") : " << baseVar << ")";
        expr = sel.str();
      } else {
        std::ostringstream sel;
        for (const auto& [k, _] : mod.defFloats) {
          sel << "(" << riVar << " == " << k << "u ? dxmt9_cdef" << k << " : ";
        }
        sel << expr;
        for (size_t k = 0u; k < mod.defFloats.size(); ++k) {
          sel << ")";
        }
        expr = sel.str();
      }
    }
    return expr;
  };

  std::vector<std::string>* activeActions = nullptr;
  auto optValTok = [](std::optional<ValueId> v) -> std::string {
    return (v.has_value() && v->valid()) ? std::to_string(v->id) : std::string("-");
  };
  auto optU32Tok = [](std::optional<u32> v) -> std::string {
    return v.has_value() ? std::to_string(*v) : std::string("-");
  };
  auto formatPhiPairs = [](const std::vector<std::pair<ValueId, ValueId>>& copies) -> std::string {
    std::string s = std::to_string(copies.size());
    for (const auto& [dst, src] : copies) {
      s += " " + std::to_string(dst.id) + " " + std::to_string(src.id);
    }
    return s;
  };
  auto pushAssignAction = [&](u32 instIdx, const std::string& exprToks) {
    if (activeActions == nullptr) return;
    const auto& inst = mod.instructions[instIdx];
    activeActions->push_back("ASSIGN " + std::to_string(inst.result.id) + " " +
                             std::to_string(static_cast<u32>(inst.type.scalar)) + " " +
                             std::to_string(static_cast<u32>(inst.type.lanes)) + " " +
                             (predeclaredInst[instIdx] != 0u ? "1 " : "0 ") + exprToks);
  };

  auto emitInst = [&](u32 instIdx, const std::string& indent) {
    const auto& inst = mod.instructions[instIdx];
    if (inst.dead) return;
    const ScalarType dstScalar = effScalar(instIdx);
    const std::string dstTypeStr = effTypeName(instIdx);
    const std::string decl =
        inst.type.isVoid()
            ? std::string()
            : (predeclaredInst[instIdx] != 0u ? (vname(inst.result) + " = ")
                                              : (dstTypeStr + " " + vname(inst.result) + " = "));

    std::visit(
        Overloaded{
            [&](const ConstFloat& x) {
              const std::string lit = formatFloatLiteral(x.value);
              out << indent << decl
                  << (dstScalar == ScalarType::Float16 ? ("half(" + lit + ")") : lit) << ";\n";
              pushAssignAction(instIdx, "CONST_F " + std::to_string(std::bit_cast<u32>(x.value)));
            },
            [&](const ConstFloat4& x) {
              out << indent << decl << dstTypeStr << "(" << formatFloatLiteral(x.value[0]) << ", "
                  << formatFloatLiteral(x.value[1]) << ", " << formatFloatLiteral(x.value[2])
                  << ", " << formatFloatLiteral(x.value[3]) << ");\n";
              pushAssignAction(instIdx, "CONST_F4 " +
                                            std::to_string(std::bit_cast<u32>(x.value[0])) + " " +
                                            std::to_string(std::bit_cast<u32>(x.value[1])) + " " +
                                            std::to_string(std::bit_cast<u32>(x.value[2])) + " " +
                                            std::to_string(std::bit_cast<u32>(x.value[3])));
            },
            [&](const ConstInt& x) {
              out << indent << decl << x.value << ";\n";
              pushAssignAction(instIdx, "CONST_I " + std::to_string(std::bit_cast<u32>(x.value)));
            },
            [&](const ConstUInt& x) {
              out << indent << decl << x.value << "u;\n";
              pushAssignAction(instIdx, "CONST_U " + std::to_string(x.value));
            },
            [&](const ConstBool& x) {
              out << indent << decl << (x.value ? "true" : "false") << ";\n";
              pushAssignAction(instIdx, x.value ? "CONST_B 1" : "CONST_B 0");
            },
            [&](const LoadInput& x) {
              const auto& inDecl = mod.inputs[x.input.id];
              if (isVs) {
                std::string expr = (inDecl.registerIndex == 0u)
                                       ? "float4(dxmt9_positions[vid % 3], 0.0f, 1.0f)"
                                       : "float4(0.0f)";
                if (abi.vertexFetchMode == VertexFetchMode::StageIn &&
                    inDecl.registerIndex < abi.vertexInputs.size() &&
                    abi.vertexInputs[inDecl.registerIndex].valid) {
                  expr = shaders::emitStageInToFloat4Expr(
                      abi.vertexInputs[inDecl.registerIndex].d3dType,
                      "stageIn.a" + std::to_string(inDecl.registerIndex));
                }
                out << indent << decl << expr << ";\n";
              } else {
                std::string expr = emitPixelInputExpr(mod, abi, inDecl);
                if (dstScalar == ScalarType::Float16) {
                  expr = dstTypeStr + "(" + expr + ")";
                }
                out << indent << decl << expr << ";\n";
              }
              pushAssignAction(instIdx, "LOAD_IN " + std::to_string(x.input.id));
            },
            [&](const LoadVertexStream& x) {
              out << indent << decl << emitRawVertexLoadExpr(x) << ";\n";
              pushAssignAction(instIdx, "LOAD_VS " + std::to_string(x.stream) + " " +
                                            std::to_string(x.offsetBytes) + " " +
                                            std::to_string(static_cast<u32>(x.d3dType)) + " " +
                                            std::to_string(x.staticStride) + " " +
                                            std::to_string(x.input.id));
            },
            [&](const LoadConstFloat& x) {
              std::optional<u32> cfBank;
              std::optional<u32> cfOff;
              std::string expr = emitConstFloatExpr(x, indent, instIdx, &cfBank, &cfOff);
              if (dstScalar == ScalarType::Float16) {
                expr = dstTypeStr + "(" + expr + ")";
              }
              out << indent << decl << expr << ";\n";
              pushAssignAction(instIdx, "LOAD_CF " + std::to_string(x.index) + " " +
                                            optValTok(x.relAddr) + " " + optU32Tok(cfBank) + " " +
                                            optU32Tok(cfOff));
            },
            [&](const LoadConstInt& x) {
              if (auto it = mod.defInts.find(x.index); it != mod.defInts.end()) {
                const auto& v = it->second;
                out << indent << decl << "int4(" << v[0] << ", " << v[1] << ", " << v[2] << ", "
                    << v[3] << ");\n";
              } else {
                const u32 c = std::min(x.index, core::kMaxIntegerConstants - 1u);
                const char* arr = abi.usesCompactIntConsts
                                      ? (isVs ? "vsIntConsts[" : "psIntConsts[")
                                      : (isVs ? "vsConsts.vsIntConst[" : "psConsts.psIntConst[");
                out << indent << decl << arr << c << "];\n";
              }
              pushAssignAction(instIdx, "LOAD_CI " + std::to_string(x.index));
            },
            [&](const LoadConstBool& x) {
              if (auto it = mod.defBools.find(x.index); it != mod.defBools.end()) {
                out << indent << decl << (it->second ? "true" : "false") << ";\n";
              } else {
                const u32 bit = x.index & 31u;
                out << indent << decl << "((("
                    << (isVs ? "drawVolatile.vsBoolMask" : "fsVolatile.psBoolMask") << " >> " << bit
                    << "u) & 1u) != 0u);\n";
              }
              pushAssignAction(instIdx, "LOAD_CB " + std::to_string(x.index));
            },
            [&](const LoadRuntimeUniform& x) {
              std::string expr = emitRuntimeUniformExpr(abi, x);
              if (dstScalar == ScalarType::Float16) {
                expr = dstTypeStr + "(" + expr + ")";
              }
              out << indent << decl << expr << ";\n";
              pushAssignAction(instIdx, "LOAD_RU " + std::to_string(static_cast<u32>(x.source)) +
                                            " " + std::to_string(static_cast<u32>(x.field)) + " " +
                                            std::to_string(x.index));
            },
            [&](const LoadFunctionConstant& x) {
              const char* name = "dxmt9_fc_x8_mask";
              if (x.id == FunctionConstantId::AlphaTestEnable)
                name = "dxmt9_fc_alpha_test";
              else if (x.id == FunctionConstantId::FogEnable)
                name = "dxmt9_fc_fog";
              out << indent << decl << name << ";\n";
              pushAssignAction(instIdx, "LOAD_FC " + std::to_string(static_cast<u32>(x.id)));
            },
            [&](const LoadScratch& x) {
              const u32 cap = mod.scratches[x.scratch.id].count;
              out << indent << decl << "scratch" << x.scratch.id << "[clamp(" << vname(x.index)
                  << ", 0, " << static_cast<i32>(cap ? cap - 1u : 0u) << ")];\n";
              pushAssignAction(instIdx, "LOAD_SCR " + std::to_string(x.scratch.id) + " " +
                                            std::to_string(x.index.id));
            },
            [&](const StoreScratch& x) {
              const u32 cap = mod.scratches[x.scratch.id].count;
              const std::string idxExpr =
                  "clamp(" + vname(x.index) + ", 0, " + std::to_string(cap ? cap - 1u : 0u) + ")";
              if (x.writeMask == 0xfu) {
                out << indent << "scratch" << x.scratch.id << "[" << idxExpr
                    << "] = " << vname(x.value) << ";\n";
              } else if (x.writeMask != 0u) {
                std::string m;
                for (u8 c = 0u; c < 4u; ++c) {
                  if ((x.writeMask & (1u << c)) != 0u) m += laneChar(c);
                }
                out << indent << "scratch" << x.scratch.id << "[" << idxExpr << "]." << m << " = ("
                    << vname(x.value) << ")." << m << ";\n";
              }
              if (activeActions != nullptr) {
                activeActions->push_back("STORE_SCR " + std::to_string(x.scratch.id) + " " +
                                         std::to_string(x.index.id) + " " +
                                         std::to_string(x.value.id) + " " +
                                         std::to_string(static_cast<u32>(x.writeMask)));
              }
            },
            [&](const UnaryOp& x) {
              const std::string s = castExpr(x.src, dstScalar);
              std::string expr;
              std::string traceExpr = "UN IR " + std::to_string(static_cast<u32>(x.op)) + " " +
                                      std::to_string(x.src.id);
              switch (x.op) {
                case UnaryKind::Neg:
                  expr = "-(" + s + ")";
                  break;
                case UnaryKind::Abs:
                  expr = "abs(" + s + ")";
                  break;
                case UnaryKind::Rcp: {
                  const u8 fullMask = static_cast<u8>((1u << inst.type.lanes) - 1u);
                  if (fastMath && isProvenLowerBoundAtLeast(mod, x.src, fullMask, 1.0e-6f)) {
                    expr = (dstScalar == ScalarType::Float16) ? ("(1.0h / (" + s + "))")
                                                              : ("(1.0f / (" + s + "))");
                    traceExpr = "UN RCP_FAST " + std::to_string(x.src.id);
                  } else {
                    const char* oneLit = (dstScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
                    const char* zeroLit = (dstScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
                    const char* maxLit =
                        (dstScalar == ScalarType::Float16) ? "65504.0h" : "3.402823466e+38f";
                    const char* negMaxLit =
                        (dstScalar == ScalarType::Float16) ? "-65504.0h" : "-3.402823466e+38f";
                    const std::string ty = scalarTypeMslName(dstScalar, inst.type.lanes);
                    const std::string maxVal =
                        (inst.type.lanes > 1u) ? (ty + "(" + maxLit + ")") : std::string(maxLit);
                    expr = std::string("select(clamp(") + oneLit + " / (" + s + "), " + negMaxLit +
                           ", " + maxLit + "), " + maxVal + ", (" + s + ") == " + zeroLit + ")";
                    traceExpr = "UN RCP_SAFE " + std::to_string(x.src.id);
                  }
                  break;
                }
                case UnaryKind::Rsq: {
                  const u8 fullMask = static_cast<u8>((1u << inst.type.lanes) - 1u);
                  if (fastMath && isProvenLowerBoundAtLeast(mod, x.src, fullMask, 1.0e-6f)) {
                    expr = "rsqrt(" + s + ")";
                  } else if (fastMath && isProvenLowerBoundAtLeast(mod, x.src, fullMask, 0.0f)) {
                    const char* maxLit =
                        (dstScalar == ScalarType::Float16) ? "65504.0h" : "3.402823466e+38f";
                    const std::string ty = scalarTypeMslName(dstScalar, inst.type.lanes);
                    const std::string maxVal =
                        (inst.type.lanes > 1u) ? (ty + "(" + maxLit + ")") : std::string(maxLit);
                    expr = "fmin(rsqrt(" + s + "), " + maxVal + ")";
                  } else {
                    const char* oneLit = (dstScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
                    const char* zeroLit = (dstScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
                    const char* maxLit =
                        (dstScalar == ScalarType::Float16) ? "65504.0h" : "3.402823466e+38f";
                    const std::string ty = scalarTypeMslName(dstScalar, inst.type.lanes);
                    const std::string oneVal =
                        (inst.type.lanes > 1u) ? (ty + "(" + oneLit + ")") : std::string(oneLit);
                    const std::string maxVal =
                        (inst.type.lanes > 1u) ? (ty + "(" + maxLit + ")") : std::string(maxLit);
                    expr = "select(" + maxVal + ", clamp(rsqrt(select(" + oneVal + ", (" + s +
                           "), (" + s + ") > " + zeroLit + ")), " + zeroLit + ", " + maxLit +
                           "), (" + s + ") > " + zeroLit + ")";
                  }
                  break;
                }
                case UnaryKind::Sqrt:
                  expr = "sqrt(" + s + ")";
                  break;
                case UnaryKind::Exp2:
                  expr = "exp2(" + s + ")";
                  break;
                case UnaryKind::Exp:
                  expr = "exp(" + s + ")";
                  break;
                case UnaryKind::Log2: {
                  const u8 fullMask = static_cast<u8>((1u << inst.type.lanes) - 1u);
                  if (fastMath && isProvenLowerBoundAtLeast(mod, x.src, fullMask, 1.0e-6f)) {
                    expr = "log2(" + s + ")";
                  } else {
                    const char* oneLit = (dstScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
                    const char* zeroLit = (dstScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
                    const char* maxLit =
                        (dstScalar == ScalarType::Float16) ? "65504.0h" : "3.402823466e+38f";
                    const char* negMaxLit =
                        (dstScalar == ScalarType::Float16) ? "-65504.0h" : "-3.402823466e+38f";
                    const std::string ty = scalarTypeMslName(dstScalar, inst.type.lanes);
                    const std::string oneVal =
                        (inst.type.lanes > 1u) ? (ty + "(" + oneLit + ")") : std::string(oneLit);
                    const std::string negMaxVal = (inst.type.lanes > 1u)
                                                      ? (ty + "(" + negMaxLit + ")")
                                                      : std::string(negMaxLit);
                    expr = "select(" + negMaxVal + ", clamp(log2(select(" + oneVal + ", (" + s +
                           "), (" + s + ") > " + zeroLit + ")), " + negMaxLit + ", " + maxLit +
                           "), (" + s + ") > " + zeroLit + ")";
                  }
                  break;
                }
                case UnaryKind::Frc:
                  expr = "fract(" + s + ")";
                  break;
                case UnaryKind::Sin:
                  expr = "sin(" + s + ")";
                  break;
                case UnaryKind::Cos:
                  expr = "cos(" + s + ")";
                  break;
                case UnaryKind::Floor:
                  expr = "floor(" + s + ")";
                  break;
                case UnaryKind::Round:
                  expr = "round(" + s + ")";
                  break;
                case UnaryKind::Saturate:
                  expr = "saturate(" + s + ")";
                  break;
                case UnaryKind::Sgn: {
                  const char* zeroLit = (dstScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
                  const char* oneLit = (dstScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
                  const char* negOneLit = (dstScalar == ScalarType::Float16) ? "-1.0h" : "-1.0f";
                  const std::string ty = scalarTypeMslName(dstScalar, inst.type.lanes);
                  const std::string zeroVal =
                      (inst.type.lanes > 1u) ? (ty + "(" + zeroLit + ")") : std::string(zeroLit);
                  const std::string oneVal =
                      (inst.type.lanes > 1u) ? (ty + "(" + oneLit + ")") : std::string(oneLit);
                  const std::string negOneVal = (inst.type.lanes > 1u)
                                                    ? (ty + "(" + negOneLit + ")")
                                                    : std::string(negOneLit);
                  expr = "select(select(" + zeroVal + ", " + negOneVal + ", (" + s + ") < " +
                         zeroLit + "), " + oneVal + ", (" + s + ") > " + zeroLit + ")";
                  break;
                }
                case UnaryKind::Ddx:
                  expr = "dfdx(" + s + ")";
                  break;
                case UnaryKind::Ddy:
                  expr = "dfdy(" + s + ")";
                  break;
                case UnaryKind::CastF32ToF16:
                  expr = dstTypeStr + "(" + vname(x.src) + ")";
                  break;
                case UnaryKind::CastF16ToF32:
                  expr = dstTypeStr + "(" + vname(x.src) + ")";
                  break;
                case UnaryKind::FloatToInt: {
                  bool alreadyRounded = false;
                  if (const auto* srcInst = mod.getInst(x.src)) {
                    const IrInstruction* checkInst = srcInst;
                    if (const auto* ext = std::get_if<ExtractLane>(&checkInst->payload)) {
                      checkInst = mod.getInst(ext->src);
                    } else if (const auto* swz = std::get_if<Swizzle>(&checkInst->payload)) {
                      checkInst = mod.getInst(swz->src);
                    }
                    if (checkInst) {
                      if (const auto* uo = std::get_if<UnaryOp>(&checkInst->payload);
                          uo && (uo->op == UnaryKind::Round || uo->op == UnaryKind::Floor)) {
                        alreadyRounded = true;
                      }
                    }
                  }
                  expr =
                      alreadyRounded
                          ? (dstTypeStr + "(" + castExpr(x.src, ScalarType::Float32) + ")")
                          : (dstTypeStr + "(round(" + castExpr(x.src, ScalarType::Float32) + "))");
                  traceExpr =
                      (alreadyRounded ? "UN F2I_RAW " : "UN F2I_RND ") + std::to_string(x.src.id);
                  break;
                }
                case UnaryKind::IntToFloat:
                  expr = dstTypeStr + "(" + vname(x.src) + ")";
                  break;
                case UnaryKind::Not:
                  expr = "!(" + vname(x.src) + ")";
                  break;
              }
              out << indent << decl << expr << ";\n";
              pushAssignAction(instIdx, traceExpr);
            },
            [&](const BinaryOp& x) {
              const bool isCmp = x.op == BinaryKind::Eq || x.op == BinaryKind::Ne ||
                                 x.op == BinaryKind::Gt || x.op == BinaryKind::Ge ||
                                 x.op == BinaryKind::Lt || x.op == BinaryKind::Le;
              const ScalarType opScalar =
                  mod.instructions[x.lhs.id].type.isFloat()
                      ? ((isCmp && mod.instructions[x.lhs.id].type.scalar == ScalarType::Float16 &&
                          mod.instructions[x.rhs.id].type.scalar == ScalarType::Float16)
                             ? ScalarType::Float16
                             : ((dstScalar == ScalarType::Float16 &&
                                 mod.instructions[x.lhs.id].type.scalar == ScalarType::Float32 &&
                                 effScalar(x.lhs.id) == ScalarType::Float16 &&
                                 effScalar(x.rhs.id) == ScalarType::Float16)
                                    ? ScalarType::Float16
                                    : (dstScalar == ScalarType::Float16 ? ScalarType::Float16
                                                                        : ScalarType::Float32)))
                      : mod.instructions[x.lhs.id].type.scalar;
              const std::string a = castExpr(x.lhs, opScalar), b = castExpr(x.rhs, opScalar);
              const std::string opTy = scalarTypeMslName(opScalar, inst.type.lanes);
              const char* zeroLit = (opScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
              const char* oneLit = (opScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
              const std::string zeroVal =
                  (inst.type.lanes > 1u) ? (opTy + "(" + zeroLit + ")") : std::string(zeroLit);
              const std::string oneVal =
                  (inst.type.lanes > 1u) ? (opTy + "(" + oneLit + ")") : std::string(oneLit);
              std::string expr;
              std::string traceExpr = "BIN IR " + std::to_string(static_cast<u32>(x.op)) + " " +
                                      std::to_string(x.lhs.id) + " " + std::to_string(x.rhs.id);
              switch (x.op) {
                case BinaryKind::Add:
                  expr = a + " + " + b;
                  break;
                case BinaryKind::Sub:
                  expr = a + " - " + b;
                  break;
                case BinaryKind::Mul:
                  expr = a + " * " + b;
                  break;
                case BinaryKind::Div:
                  expr = a + " / " + b;
                  break;
                case BinaryKind::Min:
                  expr = "min(" + a + ", " + b + ")";
                  break;
                case BinaryKind::Max:
                  expr = "max(" + a + ", " + b + ")";
                  break;
                case BinaryKind::Pow: {
                  bool rhsIsHalf = false;
                  bool rhsIsNegHalf = false;
                  bool rhsIsNegThreeHalves = false;
                  bool rhsIsNonZeroConst = false;
                  if (const auto* rhsInst = mod.getInst(x.rhs)) {
                    if (const auto* cf = std::get_if<ConstFloat>(&rhsInst->payload)) {
                      rhsIsHalf = (cf->value == 0.5f);
                      rhsIsNegHalf = (cf->value == -0.5f);
                      rhsIsNegThreeHalves = (cf->value == -1.5f);
                      rhsIsNonZeroConst = (cf->value != 0.0f && !std::isnan(cf->value));
                    } else if (const auto* cf4 = std::get_if<ConstFloat4>(&rhsInst->payload)) {
                      rhsIsHalf = true;
                      rhsIsNegHalf = true;
                      rhsIsNegThreeHalves = true;
                      rhsIsNonZeroConst = true;
                      for (float v : cf4->value) {
                        if (v != 0.5f) rhsIsHalf = false;
                        if (v != -0.5f) rhsIsNegHalf = false;
                        if (v != -1.5f) rhsIsNegThreeHalves = false;
                        if (v == 0.0f || std::isnan(v)) {
                          rhsIsNonZeroConst = false;
                        }
                      }
                    }
                  }
                  if (rhsIsHalf) {
                    expr = "sqrt(abs(" + a + "))";
                    traceExpr =
                        "BIN POW_HALF " + std::to_string(x.lhs.id) + " " + std::to_string(x.rhs.id);
                  } else if (rhsIsNegHalf) {
                    expr = "rsqrt(abs(" + a + "))";
                    traceExpr = "BIN POW_NEG_HALF " + std::to_string(x.lhs.id) + " " +
                                std::to_string(x.rhs.id);
                  } else if (rhsIsNegThreeHalves) {
                    const std::string rName = "_r" + std::to_string(instIdx);
                    out << indent << "const " << opTy << " " << rName << " = rsqrt(abs(" << a
                        << "));\n";
                    expr = "(" + rName + " * " + rName + ") * " + rName;
                    traceExpr = "BIN POW_NEG_THREE_HALVES " + std::to_string(x.lhs.id) + " " +
                                std::to_string(x.rhs.id);
                  } else if (shaders::generated::powExponentNeedsZeroGuard(rhsIsHalf,
                                                                           rhsIsNonZeroConst)) {
                    const char* zeroLit = (opScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
                    const char* oneLit = (opScalar == ScalarType::Float16) ? "1.0h" : "1.0f";
                    const std::string ty = scalarTypeMslName(opScalar, inst.type.lanes);
                    const std::string oneVal =
                        (inst.type.lanes > 1u) ? (ty + "(" + oneLit + ")") : std::string(oneLit);
                    expr = "select(pow(" + a + ", " + b + "), " + oneVal + ", (" + b +
                           ") == " + zeroLit + ")";
                    traceExpr =
                        "BIN POW_SAFE " + std::to_string(x.lhs.id) + " " + std::to_string(x.rhs.id);
                  } else {
                    expr = "pow(" + a + ", " + b + ")";
                    traceExpr =
                        "BIN POW_NOZ " + std::to_string(x.lhs.id) + " " + std::to_string(x.rhs.id);
                  }
                  break;
                }
                case BinaryKind::Slt:
                  expr = "select(" + zeroVal + ", " + oneVal + ", " + a + " < " + b + ")";
                  break;
                case BinaryKind::Sge:
                  expr = "select(" + zeroVal + ", " + oneVal + ", " + a + " >= " + b + ")";
                  break;
                case BinaryKind::Eq:
                  expr = "(" + a + " == " + b + ")";
                  break;
                case BinaryKind::Ne:
                  expr = "(" + a + " != " + b + ")";
                  break;
                case BinaryKind::Gt:
                  expr = "(" + a + " > " + b + ")";
                  break;
                case BinaryKind::Ge:
                  expr = "(" + a + " >= " + b + ")";
                  break;
                case BinaryKind::Lt:
                  expr = "(" + a + " < " + b + ")";
                  break;
                case BinaryKind::Le:
                  expr = "(" + a + " <= " + b + ")";
                  break;
                case BinaryKind::Dp2:
                  expr = "dot((" + a + ").xy, (" + b + ").xy)";
                  break;
                case BinaryKind::Dp3:
                  expr = "dot((" + a + ").xyz, (" + b + ").xyz)";
                  break;
                case BinaryKind::Dp4:
                  expr = "dot(" + a + ", " + b + ")";
                  break;
                case BinaryKind::Crs:
                  expr = std::string(opScalar == ScalarType::Float16 ? "half4" : "float4") +
                         "(cross((" + a + ").xyz, (" + b + ").xyz), " +
                         (opScalar == ScalarType::Float16 ? "half(0.0h))" : "0.0f)");
                  break;
                case BinaryKind::And:
                  expr = "(" + a + " && " + b + ")";
                  break;
                case BinaryKind::Or:
                  expr = "(" + a + " || " + b + ")";
                  break;
                case BinaryKind::BitAnd:
                  expr = "(" + a + " & " + b + ")";
                  break;
                case BinaryKind::Shr:
                  expr = "(" + a + " >> " + b + ")";
                  break;
              }
              if (inst.type.isFloat() && opScalar != dstScalar) {
                expr = dstTypeStr + "(" + expr + ")";
              }
              out << indent << decl << expr << ";\n";
              pushAssignAction(instIdx, traceExpr);
            },
            [&](const TernaryOp& x) {
              const ScalarType opScalar = mod.instructions[x.b.id].type.isFloat()
                                              ? dstScalar
                                              : mod.instructions[x.b.id].type.scalar;
              const std::string a =
                  (x.op == TernaryKind::Select) ? vname(x.a) : castExpr(x.a, opScalar);
              const std::string b = castExpr(x.b, opScalar), c = castExpr(x.c, opScalar);
              const std::string opTy = scalarTypeMslName(opScalar, inst.type.lanes);
              const char* zeroLit = (opScalar == ScalarType::Float16) ? "0.0h" : "0.0f";
              const char* halfLit = (opScalar == ScalarType::Float16) ? "0.5h" : "0.5f";
              const std::string zeroVal =
                  (inst.type.lanes > 1u) ? (opTy + "(" + zeroLit + ")") : std::string(zeroLit);
              const std::string halfVal =
                  (inst.type.lanes > 1u) ? (opTy + "(" + halfLit + ")") : std::string(halfLit);
              std::string expr;
              switch (x.op) {
                case TernaryKind::Mad:
                  expr = "fma(" + a + ", " + b + ", " + c + ")";
                  break;
                case TernaryKind::Lrp:
                  if (opScalar == ScalarType::Float16) {
                    expr = "fma((" + b + ") - (" + c + "), " + a + ", " + c + ")";
                  } else {
                    expr = "mix(" + c + ", " + b + ", " + a + ")";
                  }
                  break;
                case TernaryKind::Cmp:
                  expr = "select(" + c + ", " + b + ", " + a + " >= " + zeroVal + ")";
                  break;
                case TernaryKind::Cnd:
                  expr = "select(" + c + ", " + b + ", " + a + " > " + halfVal + ")";
                  break;
                case TernaryKind::Dp2Add:
                  expr = "dot((" + a + ").xy, (" + b + ").xy) + " +
                         ((mod.instructions[x.c.id].type.lanes == 1u) ? c : ("(" + c + ").x"));
                  break;
                case TernaryKind::Select:
                  if (mod.instructions[x.a.id].type.lanes == 1u &&
                      (inst.type.lanes > 1u || inst.type.scalar == ScalarType::Bool)) {
                    expr = "((" + a + ") ? (" + b + ") : (" + c + "))";
                  } else {
                    expr = "select(" + c + ", " + b + ", " + a + ")";
                  }
                  break;
              }
              out << indent << decl << expr << ";\n";
              pushAssignAction(instIdx, "TRI " + std::to_string(static_cast<u32>(x.op)) + " " +
                                            std::to_string(x.a.id) + " " + std::to_string(x.b.id) +
                                            " " + std::to_string(x.c.id));
            },
            [&](const Swizzle& x) {
              if (mod.instructions[x.src.id].type.lanes == 1u) {
                const std::string s = castExpr(x.src, dstScalar);
                out << indent << decl << (x.outLanes == 1u ? s : (dstTypeStr + "(" + s + ")"))
                    << ";\n";
              } else {
                std::string swz;
                for (u8 i = 0u; i < x.outLanes; ++i)
                  swz += laneChar(x.lanes[i]);
                out << indent << decl << "(" << castExpr(x.src, dstScalar) << ")." << swz << ";\n";
              }
              pushAssignAction(instIdx, "SWZ " + std::to_string(x.src.id) + " " +
                                            std::to_string(static_cast<u32>(x.lanes[0])) + " " +
                                            std::to_string(static_cast<u32>(x.lanes[1])) + " " +
                                            std::to_string(static_cast<u32>(x.lanes[2])) + " " +
                                            std::to_string(static_cast<u32>(x.lanes[3])) + " " +
                                            std::to_string(static_cast<u32>(x.outLanes)));
            },
            [&](const ExtractLane& x) {
              if (mod.instructions[x.src.id].type.lanes == 1u) {
                out << indent << decl << castExpr(x.src, dstScalar) << ";\n";
              } else {
                out << indent << decl << "(" << castExpr(x.src, dstScalar) << ")."
                    << laneChar(x.lane) << ";\n";
              }
              pushAssignAction(instIdx, "EXT " + std::to_string(x.src.id) + " " +
                                            std::to_string(static_cast<u32>(x.lane)));
            },
            [&](const ConstructVec& x) {
              out << indent << decl << dstTypeStr << "(";
              for (u8 i = 0u; i < x.count; ++i) {
                if (i > 0u) out << ", ";
                out << castExpr(x.elems[i], dstScalar);
              }
              out << ");\n";
              std::string vecToks = "VEC";
              for (u8 k = 0u; k < 4u; ++k) {
                vecToks +=
                    " " + std::to_string((k < x.count && x.elems[k].valid()) ? x.elems[k].id : 0u);
              }
              vecToks += " " + std::to_string(static_cast<u32>(x.count));
              pushAssignAction(instIdx, vecToks);
            },
            [&](const WriteMaskMerge& x) {
              const std::string base = castExpr(x.base, dstScalar);
              const std::string val = castExpr(x.value, dstScalar);
              out << indent << decl << dstTypeStr << "(";
              for (u8 c = 0u; c < 4u; ++c) {
                if (c > 0u) out << ", ";
                out << (((x.mask & (1u << c)) != 0u) ? val : base) << "." << laneChar(c);
              }
              out << ");\n";
              pushAssignAction(instIdx, "WMM " + std::to_string(x.base.id) + " " +
                                            std::to_string(x.value.id) + " " +
                                            std::to_string(static_cast<u32>(x.mask)));
            },
            [&](const SampleTex& x) {
              pushAssignAction(instIdx, "SMP " + std::to_string(x.sampler.id) + " " +
                                            std::to_string(static_cast<u32>(x.kind)) + " " +
                                            std::to_string(x.coord.id) + " " +
                                            optValTok(x.biasOrLod) + " " + optValTok(x.ddx) + " " +
                                            optValTok(x.ddy) + " " + (x.projected ? "1 " : "0 ") +
                                            (x.flip2D ? "1" : "0"));
              const auto& sDecl = mod.samplers[x.sampler.id];
              const u32 stage = sDecl.index;
              const i32 fusedIdx = abi.findFusedTileInputIndex(stage);
              if (fusedIdx >= 0) {
                const u8 slot = abi.fusedTileLogicalSlots[fusedIdx];
                const bool tileIsHalf = slot < abi.colorOutputCount && slot < 4u &&
                                        ((abi.halfColorOutputMask & (1u << slot)) != 0u);
                std::string tileExpr =
                    (fusedIdx == 0)
                        ? std::string("dxmt9_tile_color_in")
                        : ("dxmt9_tile_color_in_" + std::to_string(static_cast<u32>(fusedIdx)));
                if (tileIsHalf != (dstScalar == ScalarType::Float16)) {
                  tileExpr = dstTypeStr + "(" + tileExpr + ")";
                }
                out << indent << decl << tileExpr << ";\n";
                return;
              }
              const std::string tex = "tex" + std::to_string(stage);
              const std::string samp = "samp" + std::to_string(stage);
              std::string coordExpr = castExpr(x.coord, ScalarType::Float32);
              const bool doProj = shaders::generated::shouldProjectTextureCoord(
                  x.kind == SampleKind::Project, x.projected,
                  sDecl.textureType == core::TextureType::Cube);
              if (doProj) {
                coordExpr = "dxmt9_project_coord(" + coordExpr + ")";
              }
              const bool is2D = shaders::generated::sampleCoordLaneCount(
                                    static_cast<u32>(sDecl.textureType)) == 2u;
              std::string coordArg;
              if (!is2D) {
                coordArg = "(" + coordExpr + ").xyz";
              } else if (x.flip2D) {
                coordArg = "float2((" + coordExpr + ").x, 1.0f - (" + coordExpr + ").y)";
              } else {
                coordArg = "(" + coordExpr + ").xy";
              }
              std::string sampleCall;
              const bool isShadowCompare = !isVs && stage < 16u &&
                                           ((abi.shadowCompareUsedMask & (1u << stage)) != 0u) &&
                                           is2D;
              if (x.kind == SampleKind::Fetch4) {
                const bool isDepthFetch4 =
                    stage < 16u && ((abi.sampledDepthUsedMask & (1u << stage)) != 0u);
                sampleCall = tex + ".gather(" + samp + ", " + coordArg + " + dxmt9_fetch4_ofs_" +
                             std::to_string(stage) + ", int2(0)" +
                             (isDepthFetch4 ? "" : ", component::x") + ").zxyw";
              } else if (isShadowCompare) {
                const std::string refArg = "saturate((" + coordExpr + ").z)";
                sampleCall = tex + ".sample_compare(" + samp + ", " + coordArg + ", " + refArg;
                // Metal depth2d::sample_compare has no gradient2d overload; Grad uses default LOD.
                if (x.kind == SampleKind::Lod && x.biasOrLod) {
                  sampleCall += ", level(" + castExpr(*x.biasOrLod, ScalarType::Float32) + ")";
                } else if (x.kind == SampleKind::Bias && x.biasOrLod) {
                  sampleCall += ", bias(" + castExpr(*x.biasOrLod, ScalarType::Float32) + ")";
                }
                sampleCall += ")";
                sampleCall = "float4(" + sampleCall + ")";
              } else {
                sampleCall = tex + ".sample(" + samp + ", " + coordArg;
                if (x.kind == SampleKind::Bias && x.biasOrLod) {
                  sampleCall += ", bias(" + castExpr(*x.biasOrLod, ScalarType::Float32) + ")";
                } else if (x.kind == SampleKind::Lod && x.biasOrLod) {
                  sampleCall += ", level(" + castExpr(*x.biasOrLod, ScalarType::Float32) + ")";
                } else if (x.kind == SampleKind::Grad && x.ddx && x.ddy) {
                  if (is2D) {
                    sampleCall += ", gradient2d((" + castExpr(*x.ddx, ScalarType::Float32) +
                                  ").xy, (" + castExpr(*x.ddy, ScalarType::Float32) + ").xy)";
                  } else if (sDecl.textureType == core::TextureType::Volume) {
                    sampleCall += ", gradient3d((" + castExpr(*x.ddx, ScalarType::Float32) +
                                  ").xyz, (" + castExpr(*x.ddy, ScalarType::Float32) + ").xyz)";
                  } else {
                    sampleCall += ", gradientcube((" + castExpr(*x.ddx, ScalarType::Float32) +
                                  ").xyz, (" + castExpr(*x.ddy, ScalarType::Float32) + ").xyz)";
                  }
                }
                sampleCall += ")";
                const bool isDepthSample =
                    !isVs && stage < 16u && ((abi.sampledDepthUsedMask & (1u << stage)) != 0u);
                const bool isHalfTex = !isVs && stage < 16u && !isDepthSample &&
                                       ((abi.fetch4SamplerMask & (1u << stage)) == 0u) &&
                                       ((abi.halfSampleSafeMask & (1u << stage)) != 0u);
                if (isDepthSample) {
                  sampleCall = "float4(" + sampleCall + ")";
                } else if (isHalfTex && dstScalar != ScalarType::Float16) {
                  sampleCall = dstTypeStr + "(" + sampleCall + ")";
                }
              }
              const bool alreadyHalf = !isVs && stage < 16u && x.kind != SampleKind::Fetch4 &&
                                       ((abi.sampledDepthUsedMask & (1u << stage)) == 0u) &&
                                       ((abi.fetch4SamplerMask & (1u << stage)) == 0u) &&
                                       ((abi.halfSampleSafeMask & (1u << stage)) != 0u);
              if (dstScalar == ScalarType::Float16 && !alreadyHalf) {
                sampleCall = dstTypeStr + "(" + sampleCall + ")";
              }
              out << indent << decl << sampleCall << ";\n";
            },
            [&](const Discard& x) {
              if (x.condition) {
                out << indent << "if (" << vname(*x.condition) << ") { discard_fragment(); }\n";
              } else {
                out << indent << "discard_fragment();\n";
              }
              if (activeActions != nullptr) {
                activeActions->push_back("DISC " + optValTok(x.condition));
              }
            },
            [&](const StoreOutput& x) {
              if (activeActions != nullptr) {
                activeActions->push_back("STORE_OUT " + std::to_string(x.output.id) + " " +
                                         std::to_string(x.value.id));
              }
              const auto& o = mod.outputs[x.output.id];
              if (isVs) {
                const std::string val = castExpr(x.value, ScalarType::Float32);
                switch (o.semantic) {
                  case OutputSemantic::Position:
                    out << indent << "out.position = " << val << ";\n";
                    break;
                  case OutputSemantic::Color:
                    out << indent << "out.color = " << val << ";\n";
                    break;
                  case OutputSemantic::SecondaryColor:
                    out << indent << "out.secondaryColor = " << val << ";\n";
                    break;
                  case OutputSemantic::Texcoord: {
                    const u8 w = o.usageIndex < shaders::kMaxVsOutTexcoords
                                     ? abi.vsOutLayout.texcoordWidth[o.usageIndex]
                                     : 4u;
                    const char* sw = shaders::vsoutTexcoordSwizzle(w);
                    if (sw[0] != '\0') {
                      out << indent << "out.texcoord" << o.usageIndex << " = (" << val << ")" << sw
                          << ";\n";
                    } else {
                      out << indent << "out.texcoord" << o.usageIndex << " = " << val << ";\n";
                    }
                    break;
                  }
                  case OutputSemantic::Fog:
                    out << indent << "out.fogFactor = " << val << ";\n";
                    break;
                  case OutputSemantic::PointSize:
                    out << indent << "out.pointSize = " << val << ";\n";
                    break;
                  case OutputSemantic::ClipDistance:
                    if (preludeOpts.withClipDistanceArray) {
                      out << indent << "out.clipDistance[" << o.registerIndex << "] = " << val
                          << ";\n";
                    } else {
                      out << indent << "out.clipDistance0 = " << val << ";\n";
                    }
                    break;
                  case OutputSemantic::Extra:
                    out << indent << "out.extraVarying" << o.registerIndex << " = " << val << ";\n";
                    break;
                  default:
                    break;
                }
              } else {
                switch (o.semantic) {
                  case OutputSemantic::Color: {
                    const bool isHalf = o.registerIndex < 4u &&
                                        ((abi.halfColorOutputMask & (1u << o.registerIndex)) != 0u);
                    const ScalarType targetScalar =
                        isHalf ? ScalarType::Float16 : ScalarType::Float32;
                    const std::string val = castExpr(x.value, targetScalar);
                    if (o.registerIndex == 0u && abi.sanitizeNonFinite) {
                      const char* ty = isHalf ? "half4" : "float4";
                      out << indent << "result.color0 = all(isfinite(" << val << ")) ? " << val
                          << " : " << ty << "(1.0f, 0.0f, 1.0f, 1.0f);\n";
                    } else {
                      out << indent << "result.color" << o.registerIndex << " = " << val << ";\n";
                    }
                    break;
                  }
                  case OutputSemantic::Depth:
                    out << indent << "result.depth = " << castExpr(x.value, ScalarType::Float32)
                        << ";\n";
                    break;
                  case OutputSemantic::SampleMask:
                    out << indent << "result.sampleMask = " << vname(x.value) << ";\n";
                    break;
                  default:
                    break;
                }
              }
            },
            [&](const Phi&) {},
        },
        inst.payload);
  };

  auto emitEdgePhiCopies = [&](u32 predBb, u32 targetBb, const std::string& indent) {
    auto it = edgePhiCopies.find({predBb, targetBb});
    if (it == edgePhiCopies.end()) return;
    const auto& copies = it->second;
    if (copies.size() == 1u) {
      out << indent << vname(copies[0].first) << " = "
          << castExpr(copies[0].second, effScalar(copies[0].first.id)) << ";\n";
    } else if (copies.size() > 1u) {
      for (size_t i = 0u; i < copies.size(); ++i) {
        const ScalarType dstS = effScalar(copies[i].first.id);
        out << indent << effTypeName(copies[i].first.id) << " dxmt9_phi_tmp_" << predBb << "_"
            << targetBb << "_" << i << " = " << castExpr(copies[i].second, dstS) << ";\n";
      }
      for (size_t i = 0u; i < copies.size(); ++i) {
        out << indent << vname(copies[i].first) << " = dxmt9_phi_tmp_" << predBb << "_" << targetBb
            << "_" << i << ";\n";
      }
    }
  };

  auto emitBlockInsts = [&](u32 blockId, const std::string& indent) {
    // Pair Sin(x) + Cos(x) on the same operand & scalar type within a block into MSL sincos().
    std::map<u32, size_t> posInBlock;
    const auto& blockInsts = mod.blocks[blockId].instIndices;
    for (size_t pos = 0u; pos < blockInsts.size(); ++pos) {
      posInBlock[blockInsts[pos]] = pos;
    }
    std::map<std::pair<u32, u8>, std::pair<u32, u32>> sinCosPairs;
    for (u32 idx : blockInsts) {
      const auto& inst = mod.instructions[idx];
      if (inst.dead) continue;
      if (const auto* u = std::get_if<UnaryOp>(&inst.payload)) {
        if (u->op == UnaryKind::Sin || u->op == UnaryKind::Cos) {
          const auto key = std::make_pair(u->src.id, static_cast<u8>(effScalar(idx)));
          auto& entry = sinCosPairs.try_emplace(key, kInvalidId, kInvalidId).first->second;
          if (u->op == UnaryKind::Sin && entry.first == kInvalidId) {
            entry.first = idx;
          } else if (u->op == UnaryKind::Cos && entry.second == kInvalidId) {
            entry.second = idx;
          }
        }
      }
    }
    std::map<u32, std::pair<u32, u32>> fusedFirstAt;
    std::map<u32, bool> fusedSkip;
    for (const auto& [key, pair] : sinCosPairs) {
      if (pair.first != kInvalidId && pair.second != kInvalidId &&
          mod.instructions[pair.first].type == mod.instructions[pair.second].type) {
        const u32 earlier =
            (posInBlock[pair.first] <= posInBlock[pair.second]) ? pair.first : pair.second;
        const u32 later = (earlier == pair.first) ? pair.second : pair.first;
        fusedFirstAt[earlier] = pair;
        fusedSkip[later] = true;
      }
    }
    for (u32 idx : blockInsts) {
      if (fusedSkip.contains(idx)) continue;
      if (auto it = fusedFirstAt.find(idx); it != fusedFirstAt.end()) {
        const u32 sinIdx = it->second.first;
        const u32 cosIdx = it->second.second;
        const auto& sinInst = mod.instructions[sinIdx];
        const auto& u = std::get<UnaryOp>(sinInst.payload);
        const ScalarType dstScalar = effScalar(sinIdx);
        const std::string dstTypeStr = effTypeName(sinIdx);
        if (predeclaredInst[cosIdx] == 0u) {
          out << indent << dstTypeStr << " " << vname(mod.instructions[cosIdx].result) << ";\n";
        }
        out << indent << (predeclaredInst[sinIdx] != 0u ? std::string() : (dstTypeStr + " "))
            << vname(sinInst.result) << " = sincos(" << castExpr(u.src, dstScalar) << ", "
            << vname(mod.instructions[cosIdx].result) << ");\n";
        if (activeActions != nullptr) {
          activeActions->push_back("SINCOS " + std::to_string(sinInst.result.id) + " " +
                                   std::to_string(mod.instructions[cosIdx].result.id) + " " +
                                   std::to_string(static_cast<u32>(dstScalar)) + " " +
                                   std::to_string(static_cast<u32>(sinInst.type.lanes)) + " " +
                                   (predeclaredInst[sinIdx] != 0u ? "1 " : "0 ") +
                                   (predeclaredInst[cosIdx] != 0u ? "1 " : "0 ") +
                                   std::to_string(u.src.id));
        }
        continue;
      }
      emitInst(idx, indent);
    }
  };

  auto emitBlockBody = [&](u32 blockId, const std::string& indent) {
    emitBlockInsts(blockId, indent);
    if (const auto* br = std::get_if<Branch>(&mod.blocks[blockId].terminator)) {
      emitEdgePhiCopies(blockId, br->target.id, indent);
      if (activeActions != nullptr) {
        if (auto it = edgePhiCopies.find({blockId, br->target.id});
            it != edgePhiCopies.end() && !it->second.empty()) {
          activeActions->push_back("PHI_COPIES " + formatPhiPairs(it->second));
        }
      }
    }
  };

  struct ActiveCallFrame {
    std::string retFlag;
    u32 loopDepth = 0u;
  };
  std::vector<ActiveCallFrame> callFrames;
  u32 nextCallRetId = 0u;

  auto emitStructured = [&](auto& self, const std::vector<StructuredNode>& nodes,
                            const std::string& indent) -> void {
    for (const auto& node : nodes) {
      std::visit(
          Overloaded{
              [&](const BlockNode& bn) {
                if (trace != nullptr) {
                  std::vector<std::string> blockActs;
                  auto* saved = activeActions;
                  activeActions = &blockActs;
                  emitBlockBody(bn.block.id, indent);
                  activeActions = saved;
                  trace->bodyLines.push_back("BLOCK " + std::to_string(bn.block.id) + " " +
                                             std::to_string(blockActs.size()));
                  for (auto& ln : blockActs) {
                    trace->bodyLines.push_back(std::move(ln));
                  }
                  trace->bodyLines.push_back("END_BLOCK");
                } else {
                  emitBlockBody(bn.block.id, indent);
                }
              },
              [&](const IfNode& ifn) {
                out << indent << "if (" << vname(ifn.cond) << ") {\n";
                const auto* elsePhiVec = (ifn.elseBody.empty() && ifn.mergeBlock.valid())
                    ? [&]() -> const std::vector<std::pair<ValueId, ValueId>>* {
                  auto it = edgePhiCopies.find({ifn.condBlock.id, ifn.mergeBlock.id});
                  return (it != edgePhiCopies.end() && !it->second.empty()) ? &it->second : nullptr;
                }()
                    : nullptr;
                const size_t elsePhiCount = elsePhiVec ? elsePhiVec->size() : 0u;
                if (trace != nullptr) {
                  trace->bodyLines.push_back("IF " + std::to_string(ifn.cond.id) + " " +
                                             std::to_string(ifn.thenBody.size()) + " " +
                                             std::to_string(ifn.elseBody.size()) + " " +
                                             std::to_string(elsePhiCount));
                }
                self(self, ifn.thenBody, indent + "  ");
                if (!ifn.elseBody.empty()) {
                  out << indent << "} else {\n";
                  self(self, ifn.elseBody, indent + "  ");
                } else if (elsePhiVec != nullptr) {
                  out << indent << "} else {\n";
                  emitEdgePhiCopies(ifn.condBlock.id, ifn.mergeBlock.id, indent + "  ");
                  if (trace != nullptr) {
                    trace->bodyLines.push_back("ELSE_PHIS " + formatPhiPairs(*elsePhiVec));
                  }
                }
                out << indent << "}\n";
                if (trace != nullptr) trace->bodyLines.push_back("END_IF");
              },
              [&](const LoopNode& ln) {
                if (!callFrames.empty()) {
                  ++callFrames.back().loopDepth;
                }
                out << indent << "for (;;) {\n";
                std::vector<std::string> hdrActs;
                if (trace != nullptr) {
                  auto* saved = activeActions;
                  activeActions = &hdrActs;
                  emitBlockInsts(ln.header.id, indent + "  ");
                  activeActions = saved;
                } else {
                  emitBlockInsts(ln.header.id, indent + "  ");
                }
                const std::vector<std::pair<ValueId, ValueId>>* exitPhiVec = nullptr;
                if (ln.continueCond.valid()) {
                  auto it = edgePhiCopies.find({ln.header.id, ln.exitBlock.id});
                  if (it != edgePhiCopies.end() && !it->second.empty()) {
                    exitPhiVec = &it->second;
                  }
                }
                const size_t exitPhiCount = exitPhiVec ? exitPhiVec->size() : 0u;
                if (trace != nullptr) {
                  trace->bodyLines.push_back(
                      "LOOP " + std::to_string(ln.header.id) + " " +
                      std::to_string(ln.exitBlock.id) + " " + std::to_string(hdrActs.size()) + " " +
                      (ln.continueCond.valid() ? std::to_string(ln.continueCond.id)
                                               : std::string("-")) +
                      " " + std::to_string(exitPhiCount) + " " + std::to_string(ln.body.size()));
                  for (auto& a : hdrActs) {
                    trace->bodyLines.push_back(std::move(a));
                  }
                  if (exitPhiVec != nullptr) {
                    trace->bodyLines.push_back("EXIT_PHIS " + formatPhiPairs(*exitPhiVec));
                  }
                }
                if (ln.continueCond.valid()) {
                  out << indent << "  if (!(" << vname(ln.continueCond) << ")) {\n";
                  emitEdgePhiCopies(ln.header.id, ln.exitBlock.id, indent + "    ");
                  out << indent << "    break;\n";
                  out << indent << "  }\n";
                }
                self(self, ln.body, indent + "  ");
                out << indent << "}\n";
                if (trace != nullptr) trace->bodyLines.push_back("END_LOOP");
                if (!callFrames.empty()) {
                  --callFrames.back().loopDepth;
                  out << indent << "if (" << callFrames.back().retFlag << ") { break; }\n";
                }
              },
              [&](const BreakNode& bn) {
                if (bn.cond.has_value()) {
                  out << indent << "if (" << vname(*bn.cond) << ") {\n";
                  emitEdgePhiCopies(bn.fromBlock.id, bn.exitBlock.id, indent + "  ");
                  out << indent << "  break;\n";
                  out << indent << "}\n";
                  if (trace != nullptr) {
                    auto it = edgePhiCopies.find({bn.fromBlock.id, bn.exitBlock.id});
                    trace->bodyLines.push_back("BREAK " + std::to_string(bn.cond->id) + " " +
                                               ((it != edgePhiCopies.end() && !it->second.empty())
                                                    ? formatPhiPairs(it->second)
                                                    : std::string("0")));
                  }
                } else {
                  // Preceding BlockNode{fromBlock} has Branch{exitBlock} and
                  // already emitted the edge phi copies in this scope.
                  out << indent << "break;\n";
                  if (trace != nullptr) trace->bodyLines.push_back("BREAK - 0");
                }
              },
              [&](const CallNode& cn) {
                const std::string retFlag = "dxmt9_call_ret_" + std::to_string(nextCallRetId++);
                out << indent << "bool " << retFlag << " = false;\n";
                out << indent << "do {\n";
                if (trace != nullptr) {
                  trace->bodyLines.push_back("CALL " + std::to_string(cn.callId) + " " +
                                             std::to_string(cn.exitBlock.id) + " 1 " +
                                             std::to_string(cn.body.size()));
                }
                callFrames.push_back(ActiveCallFrame{retFlag, 0u});
                self(self, cn.body, indent + "  ");
                callFrames.pop_back();
                out << indent << "} while (false);\n";
                if (trace != nullptr) trace->bodyLines.push_back("END_CALL");
              },
              [&](const CallRetNode&) {
                // Preceding BlockNode{fromBlock} has Branch{exitBlock} and
                // already emitted the edge phi copies in this scope.
                const bool inLoop = !callFrames.empty() && callFrames.back().loopDepth > 0u;
                if (!callFrames.empty()) {
                  if (inLoop) {
                    out << indent << callFrames.back().retFlag << " = true;\n";
                  }
                  out << indent << "break;\n";
                } else {
                  out << indent << "return " << (isVs ? "out" : "result") << ";\n";
                }
                if (trace != nullptr) {
                  trace->bodyLines.push_back(inLoop ? "CALL_RET 1" : "CALL_RET 0");
                }
              },
              [&](const ReturnNode&) {
                out << indent << "return " << (isVs ? "out" : "result") << ";\n";
                if (trace != nullptr) trace->bodyLines.push_back("RETURN");
              },
          },
          node);
    }
  };

  if (trace != nullptr) {
    trace->topStmtCount = static_cast<u32>(mod.structuredBody.size());
  }
  emitStructured(emitStructured, mod.structuredBody, "  ");
  out << "  return " << (isVs ? "out" : "result") << ";\n";
  out << "}\n";
  if (isVs && abi.meshEmulationMode != 0u) {
    // Emit Metal 4 mesh shader entry point wrapping `dxmt9_vs_eval`.
    out << "struct Dxmt9MeshDrawParams {\n";
    out << "  uint primitiveType;\n";
    out << "  uint primitiveCount;\n";
    out << "  uint startVertex;\n";
    out << "  int baseVertex;\n";
    out << "  uint indexFormat;\n";
    out << "  uint cullMode;\n";
    out << "  uint gridWidth;\n";
    out << "  uint _pad0;\n";
    out << "  uint wrapMaskLo;\n";
    out << "  uint wrapMaskHi;\n";
    out << "  uint _pad1;\n";
    out << "  uint _pad2;\n";
    out << "};\n";
    out << "static inline uint dxmt9_mesh_fetch_vid(constant Dxmt9MeshDrawParams& mp,\n";
    out << "                                        device const uchar* meshIndexBuf,\n";
    out << "                                        uint primId, uint vLocal) {\n";
    out << "  uint local = 0u;\n";
    out << "  if (mp.primitiveType == 4u) {\n";
    out << "    local = primId * 3u + vLocal;\n";
    out << "  } else if (mp.primitiveType == 5u) {\n";
    out << "    uint odd = primId & 1u;\n";
    out << "    local = primId + (vLocal == 0u ? 0u : (odd != 0u ? (3u - vLocal) : vLocal));\n";
    out << "  } else if (mp.primitiveType == 6u) {\n";
    out << "    local = (vLocal == 2u) ? 0u : (primId + 1u + vLocal);\n";
    out << "  } else if (mp.primitiveType == 2u) {\n";
    out << "    local = primId * 2u + vLocal;\n";
    out << "  } else if (mp.primitiveType == 3u) {\n";
    out << "    local = primId + vLocal;\n";
    out << "  }\n";
    out << "  if (mp.indexFormat == 1u) {\n";
    out << "    ushort idx = reinterpret_cast<device const ushort*>(meshIndexBuf)[mp.startVertex + "
           "local];\n";
    out << "    return uint(max(0, int(idx) + mp.baseVertex));\n";
    out << "  } else if (mp.indexFormat == 2u) {\n";
    out << "    uint idx = reinterpret_cast<device const uint*>(meshIndexBuf)[mp.startVertex + "
           "local];\n";
    out << "    return uint(max(0, int(idx) + mp.baseVertex));\n";
    out << "  }\n";
    out << "  return mp.startVertex + local;\n";
    out << "}\n";
    out << "static inline float dxmt9_wrap_coord(float anchor, float val) {\n";
    out << "  return val - floor((val - anchor) + 0.5f);\n";
    out << "}\n";
    // Emit minimal VS param list again for `dxmt9_mesh` using matching buffer/texture/sampler slots.
    const bool meshDirectVsBanked = abi.usesVsBankedFloat;
    auto emitMeshSignature = [&](const char* meshOutDecl, u32 maxThreads) {
      out << "[[mesh, max_total_threads_per_threadgroup(" << maxThreads << ")]]\n";
      out << "void dxmt9_mesh(" << meshOutDecl << ",\n";
      out << "                uint3 tgid [[threadgroup_position_in_grid]],\n";
      out << "                uint tid [[thread_index_in_threadgroup]],\n";
      if (abi.usesVsConsts) {
        if (meshDirectVsBanked && abi.usesCompactIntConsts) {
          const u32 slot = shaders::generated::canonicalBufferSlot(
                               true, shaders::generated::MslBufferRole::VsIntConsts, 0u)
                               .value_or(0u);
          out << "                constant int4* vsIntConsts [[buffer(" << slot << ")]],\n";
        } else {
          const u32 slot = shaders::generated::canonicalBufferSlot(
                               true, shaders::generated::MslBufferRole::VsConsts, 0u)
                               .value_or(0u);
          out << "                constant VsConsts& vsConsts [[buffer(" << slot << ")]],\n";
        }
      }
      if (meshDirectVsBanked) {
        for (u32 b = 0u; b < uniform::kVsDirectBankCount; ++b) {
          if ((abi.usedVsBankMask & (1u << b)) == 0u) continue;
          const u32 slot = shaders::generated::canonicalBufferSlot(
                               true, shaders::generated::MslBufferRole::VsBank, b)
                               .value_or(0u);
          out << "                constant float4* vsBank" << b << " [[buffer(" << slot << ")]],\n";
        }
      }
      if (abi.vertexFetchMode == VertexFetchMode::RawBufferPull) {
        const u32 stream0Slot = shaders::generated::canonicalBufferSlot(
                                    true, shaders::generated::MslBufferRole::RawStream, 0u)
                                    .value_or(1u);
        out << "                device const uchar* stream0 [[buffer(" << stream0Slot << ")]],\n";
        for (u32 s = 1u; s < 16u; ++s) {
          if ((abi.vertexStreamMask & (1u << s)) == 0u) continue;
          const u32 slot = shaders::generated::canonicalBufferSlot(
                               true, shaders::generated::MslBufferRole::RawStream, s)
                               .value_or(0u);
          out << "                device const uchar* stream" << s << " [[buffer(" << slot
              << ")]],\n";
        }
      }
      const u32 ffpVsSlot = shaders::generated::canonicalBufferSlot(
                                true, shaders::generated::MslBufferRole::FfpVs, 0u)
                                .value_or(3u);
      if (abi.usesFfpVsConsts) {
        out << "                constant float4* ffpVs [[buffer(" << ffpVsSlot << ")]],\n";
      } else {
        out << "                constant ProgVsFixupConsts& ffpVs [[buffer(" << ffpVsSlot
            << ")]],\n";
      }
      for (u32 s = 0u; s < core::kMaxVertexTextureSamplers; ++s) {
        if ((abi.usedSamplerMask & (1u << s)) == 0u) continue;
        const core::TextureType tt = textureTypeForStage(mod, s);
        out << "                " << textureTypeName(tt, false) << " tex" << s << " [[texture(" << s
            << ")]],\n";
        out << "                sampler samp" << s << " [[sampler(" << s << ")]],\n";
      }
      if (abi.usesDrawVolatile) {
        const u32 drawVolSlot = shaders::generated::canonicalBufferSlot(
                                    true, shaders::generated::MslBufferRole::DrawVolatile, 0u)
                                    .value_or(5u);
        out << "                constant DrawVolatile& drawVolatile [[buffer(" << drawVolSlot
            << ")]],\n";
      }
      out << "                constant Dxmt9MeshDrawParams& mp [[buffer(2)]],\n";
      out << "                device const uchar* meshIndexBuf [[buffer(4)]]) {\n";
    };
    auto emitEvalCall = [&] {
      out << "dxmt9_vs_eval(tgid.z, ";
      if (abi.usesVsConsts) {
        out << ((meshDirectVsBanked && abi.usesCompactIntConsts) ? "vsIntConsts, " : "vsConsts, ");
      }
      if (meshDirectVsBanked) {
        for (u32 b = 0u; b < uniform::kVsDirectBankCount; ++b) {
          if ((abi.usedVsBankMask & (1u << b)) == 0u) continue;
          out << "vsBank" << b << ", ";
        }
      }
      if (abi.vertexFetchMode == VertexFetchMode::RawBufferPull) {
        out << "stream0, ";
        for (u32 s = 1u; s < 16u; ++s) {
          if ((abi.vertexStreamMask & (1u << s)) == 0u) continue;
          out << "stream" << s << ", ";
        }
      }
      out << "ffpVs, ";
      for (u32 s = 0u; s < core::kMaxVertexTextureSamplers; ++s) {
        if ((abi.usedSamplerMask & (1u << s)) == 0u) continue;
        out << "tex" << s << ", samp" << s << ", ";
      }
      if (abi.usesDrawVolatile) {
        out << "drawVolatile, ";
      }
      out << "vid)";
    };

    if (abi.meshEmulationMode == 1u) {
      emitMeshSignature("metal::mesh<VSOut, void, 24, 24, metal::topology::point> meshOut", 24u);
      out << "  threadgroup float4 tgPos[24];\n";
      out << "  threadgroup uint tgKeep[8];\n";
      out << "  threadgroup uint tgOutBase[8];\n";
      out << "  threadgroup uint tgTotal;\n";
      out << "  const uint groupIdx = tgid.y * mp.gridWidth + tgid.x;\n";
      out << "  const uint localPrim = tid / 3u;\n";
      out << "  const uint vLocal = tid % 3u;\n";
      out << "  const uint primId = groupIdx * 8u + localPrim;\n";
      out << "  VSOut v{};\n";
      out << "  if (primId < mp.primitiveCount) {\n";
      out << "    const uint vid = dxmt9_mesh_fetch_vid(mp, meshIndexBuf, primId, vLocal);\n";
      out << "    v = ";
      emitEvalCall();
      out << ";\n";
      out << "    tgPos[tid] = v.position;\n";
      out << "  } else {\n";
      out << "    tgPos[tid] = float4(0.0f);\n";
      out << "  }\n";
      out << "  threadgroup_barrier(mem_flags::mem_threadgroup);\n";
      out << "  if (vLocal == 0u) {\n";
      out << "    uint keep = 0u;\n";
      out << "    if (primId < mp.primitiveCount) {\n";
      out << "      const float4 p0 = tgPos[localPrim * 3u + 0u];\n";
      out << "      const float4 p1 = tgPos[localPrim * 3u + 1u];\n";
      out << "      const float4 p2 = tgPos[localPrim * 3u + 2u];\n";
      out << "      const float det = dot(p0.xyw, cross(p1.xyw, p2.xyw));\n";
      out << "      const bool culled = (mp.cullMode == 2u) ? (det <= 0.0f) :\n";
      out << "                          (mp.cullMode == 3u) ? (det >= 0.0f) : false;\n";
      out << "      keep = culled ? 0u : 1u;\n";
      out << "    }\n";
      out << "    tgKeep[localPrim] = keep;\n";
      out << "  }\n";
      out << "  threadgroup_barrier(mem_flags::mem_threadgroup);\n";
      out << "  if (tid == 0u) {\n";
      out << "    uint acc = 0u;\n";
      out << "    for (uint p = 0u; p < 8u; ++p) {\n";
      out << "      tgOutBase[p] = acc;\n";
      out << "      acc += tgKeep[p] * 3u;\n";
      out << "    }\n";
      out << "    tgTotal = acc;\n";
      out << "  }\n";
      out << "  threadgroup_barrier(mem_flags::mem_threadgroup);\n";
      out << "  if (primId < mp.primitiveCount && tgKeep[localPrim] != 0u) {\n";
      out << "    const uint dst = tgOutBase[localPrim] + vLocal;\n";
      out << "    meshOut.set_vertex(dst, v);\n";
      out << "    meshOut.set_index(dst, dst);\n";
      out << "  }\n";
      out << "  if (tid == 0u) {\n";
      out << "    meshOut.set_primitive_count(tgTotal);\n";
      out << "  }\n";
      out << "}\n";
    } else {
      const bool isTri = (abi.meshEmulationMode == 2u);
      const u32 vertsPerPrim = isTri ? 3u : 2u;
      const u32 maxVerts = isTri ? 24u : 16u;
      emitMeshSignature(isTri ? "metal::mesh<VSOut, void, 24, 8, metal::topology::triangle> meshOut"
                              : "metal::mesh<VSOut, void, 16, 8, metal::topology::line> meshOut",
                        maxVerts);
      for (u32 i = 0u; i < shaders::kMaxVsOutTexcoords; ++i) {
        if ((abi.vsOutLayout.texcoordMask & (1u << i)) != 0u) {
          out << "  threadgroup float4 tgTc" << i << "[8];\n";
        }
      }
      for (u32 i = 0u; i < abi.vsOutLayout.extraVaryingCount && i < shaders::kMaxVsOutExtraVaryings;
           ++i) {
        if (abi.vsOutLayout.extraVaryings[i].usage == 5u &&
            abi.vsOutLayout.extraVaryings[i].usageIndex < 16u) {
          out << "  threadgroup float4 tgEv" << i << "[8];\n";
        }
      }
      out << "  const uint groupIdx = tgid.y * mp.gridWidth + tgid.x;\n";
      out << "  const uint localPrim = tid / " << vertsPerPrim << "u;\n";
      out << "  const uint vLocal = tid % " << vertsPerPrim << "u;\n";
      out << "  const uint primId = groupIdx * 8u + localPrim;\n";
      out << "  VSOut v{};\n";
      out << "  if (primId < mp.primitiveCount) {\n";
      out << "    const uint vid = dxmt9_mesh_fetch_vid(mp, meshIndexBuf, primId, vLocal);\n";
      out << "    v = ";
      emitEvalCall();
      out << ";\n";
      out << "  }\n";
      out << "  if (primId < mp.primitiveCount && vLocal == 0u) {\n";
      for (u32 i = 0u; i < shaders::kMaxVsOutTexcoords; ++i) {
        if ((abi.vsOutLayout.texcoordMask & (1u << i)) == 0u) continue;
        const u8 w = abi.vsOutLayout.texcoordWidth[i];
        out << "    tgTc" << i << "[localPrim] = ";
        if (w == 1u) {
          out << "float4(v.texcoord" << i << ", 0.0f, 0.0f, 0.0f);\n";
        } else if (w == 2u) {
          out << "float4(v.texcoord" << i << ", 0.0f, 0.0f);\n";
        } else if (w == 3u) {
          out << "float4(v.texcoord" << i << ", 0.0f);\n";
        } else {
          out << "v.texcoord" << i << ";\n";
        }
      }
      for (u32 i = 0u; i < abi.vsOutLayout.extraVaryingCount && i < shaders::kMaxVsOutExtraVaryings;
           ++i) {
        if (abi.vsOutLayout.extraVaryings[i].usage == 5u &&
            abi.vsOutLayout.extraVaryings[i].usageIndex < 16u) {
          out << "    tgEv" << i << "[localPrim] = v.extraVarying" << i << ";\n";
        }
      }
      out << "  }\n";
      out << "  threadgroup_barrier(mem_flags::mem_threadgroup);\n";
      out << "  if (primId < mp.primitiveCount && vLocal != 0u) {\n";
      auto emitUnwrap = [&](const std::string& field, const std::string& tgName, u32 tcIdx, u8 w) {
        const char* srcWord = tcIdx < 8u ? "mp.wrapMaskLo" : "mp.wrapMaskHi";
        const u32 shift = (tcIdx & 7u) * 4u;
        out << "    {\n";
        out << "      const uint wm = (" << srcWord << " >> " << shift << "u) & 0xfu;\n";
        out << "      const float4 a = " << tgName << "[localPrim];\n";
        if (w == 1u) {
          out << "      if ((wm & 1u) != 0u) v." << field << " = dxmt9_wrap_coord(a.x, v." << field
              << ");\n";
        } else {
          static constexpr const char* kComp[4]{"x", "y", "z", "w"};
          for (u32 c = 0u; c < std::min<u32>(w, 4u); ++c) {
            out << "      if ((wm & " << (1u << c) << "u) != 0u) v." << field << "." << kComp[c]
                << " = dxmt9_wrap_coord(a." << kComp[c] << ", v." << field << "." << kComp[c]
                << ");\n";
          }
        }
        out << "    }\n";
      };
      for (u32 i = 0u; i < shaders::kMaxVsOutTexcoords; ++i) {
        if ((abi.vsOutLayout.texcoordMask & (1u << i)) == 0u) continue;
        emitUnwrap("texcoord" + std::to_string(i), "tgTc" + std::to_string(i), i,
                   abi.vsOutLayout.texcoordWidth[i]);
      }
      for (u32 i = 0u; i < abi.vsOutLayout.extraVaryingCount && i < shaders::kMaxVsOutExtraVaryings;
           ++i) {
        if (abi.vsOutLayout.extraVaryings[i].usage == 5u &&
            abi.vsOutLayout.extraVaryings[i].usageIndex < 16u) {
          emitUnwrap("extraVarying" + std::to_string(i), "tgEv" + std::to_string(i),
                     abi.vsOutLayout.extraVaryings[i].usageIndex, 4u);
        }
      }
      out << "  }\n";
      out << "  if (primId < mp.primitiveCount) {\n";
      out << "    meshOut.set_vertex(tid, v);\n";
      out << "    meshOut.set_index(tid, tid);\n";
      out << "  }\n";
      out << "  if (tid == 0u) {\n";
      out << "    const uint baseP = groupIdx * 8u;\n";
      out << "    const uint cnt = (baseP < mp.primitiveCount) ? min(8u, mp.primitiveCount - "
             "baseP) "
             ": 0u;\n";
      out << "    meshOut.set_primitive_count(cnt);\n";
      out << "  }\n";
      out << "}\n";
    }
  }
  out << "// decoded d3d hash " << mod.hash << "\n";
  return out.str();
}

std::expected<std::string, std::string> tryEmitRuntimeMsl(const IrModule& mod) {
  return tryEmitRuntimeMslImpl(mod, /*fastMath=*/true, nullptr);
}

std::expected<MslEmitWithTraceResult, std::string> tryEmitRuntimeMslWithTrace(const IrModule& mod,
                                                                              bool fastMath) {
  MslTraceCollector collector;
  auto src = tryEmitRuntimeMslImpl(mod, fastMath, &collector);
  if (!src) {
    return std::unexpected(src.error());
  }
  MslEmitWithTraceResult res;
  res.mslSource = std::move(*src);
  res.trace.mslTraceV1Text = serializeMslTraceV1(mod, collector);
  res.trace.fastMath = fastMath;
  return res;
}

}  // namespace dxmt9::ir
