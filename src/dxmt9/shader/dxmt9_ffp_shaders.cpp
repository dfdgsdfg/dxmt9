#include "dxmt9_ffp_shaders.hpp"
#include "perf/dxmt9_debug_trace.hpp"
#include "dxmt9_draw_shader.hpp"
#include "generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "dxmt9_shader_sources.hpp"
#include "dxmt9_vertex_descriptor.hpp"
#include "config/config.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <vector>

namespace dxmt9::ffp {

using namespace dxmt9::core;
// The FVF / D3D-decl constants are already in this namespace (defined in the
// header). The `using namespace dxmt9::core;` above brings in TextureOp,
// FogMode, Handle, and the kMax* constants.

u32 declTypeSize(u32 type) {
  return type < 256u ? shaders::vertexFormatInfo(static_cast<std::uint8_t>(type)).byteSize : 0u;
}

namespace {

u32 fvfTexcoordSize(u32 fvf, u32 index) {
  return shaders::generated::lookupFvfTexcoordFormat(fvf, index).components;
}

u64 hashFixedFunctionLayoutImpl(const FixedFunctionVertexLayout& layout,
                                bool includeStrides) noexcept {
  u64 hash = 1469598103934665603ull;
  hash ^= static_cast<u64>(layout.valid);
  hash *= 1099511628211ull;
  hash ^= static_cast<u64>(layout.preTransformed);
  hash *= 1099511628211ull;
  hash ^= layout.positionComponents;
  hash *= 1099511628211ull;
  hash ^= static_cast<u64>(layout.hasDiffuse);
  hash *= 1099511628211ull;
  hash ^= static_cast<u64>(layout.hasSpecular);
  hash *= 1099511628211ull;
  hash ^= static_cast<u64>(layout.hasNormal);
  hash *= 1099511628211ull;
  hash ^= static_cast<u64>(layout.hasPointSize);
  hash *= 1099511628211ull;
  hash ^= static_cast<u64>(layout.hasBlendWeight);
  hash *= 1099511628211ull;
  hash ^= static_cast<u64>(layout.hasBlendIndices);
  hash *= 1099511628211ull;
  hash ^= static_cast<u64>(layout.blendIndicesIsD3dColor);
  hash *= 1099511628211ull;
  if (includeStrides) {
    hash ^= layout.stride;
    hash *= 1099511628211ull;
    for (u32 s = 0; s < core::kMaxStreams; ++s) {
      hash ^= layout.streamStrides[s];
      hash *= 1099511628211ull;
    }
  }
  hash ^= layout.streamMask;
  hash *= 1099511628211ull;
  hash ^= layout.positionStream;
  hash *= 1099511628211ull;
  hash ^= layout.diffuseStream;
  hash *= 1099511628211ull;
  hash ^= layout.specularStream;
  hash *= 1099511628211ull;
  hash ^= layout.normalStream;
  hash *= 1099511628211ull;
  hash ^= layout.pointSizeStream;
  hash *= 1099511628211ull;
  hash ^= layout.blendWeightStream;
  hash *= 1099511628211ull;
  hash ^= layout.blendIndicesStream;
  hash *= 1099511628211ull;
  hash ^= layout.positionOffset;
  hash *= 1099511628211ull;
  hash ^= layout.diffuseOffset;
  hash *= 1099511628211ull;
  hash ^= layout.specularOffset;
  hash *= 1099511628211ull;
  hash ^= layout.normalOffset;
  hash *= 1099511628211ull;
  hash ^= layout.pointSizeOffset;
  hash *= 1099511628211ull;
  hash ^= layout.blendWeightOffset;
  hash *= 1099511628211ull;
  hash ^= layout.blendWeightComponents;
  hash *= 1099511628211ull;
  hash ^= layout.blendIndicesOffset;
  hash *= 1099511628211ull;
  hash ^= layout.positionType;
  hash *= 1099511628211ull;
  hash ^= layout.diffuseType;
  hash *= 1099511628211ull;
  hash ^= layout.specularType;
  hash *= 1099511628211ull;
  hash ^= layout.normalType;
  hash *= 1099511628211ull;
  hash ^= layout.pointSizeType;
  hash *= 1099511628211ull;
  hash ^= layout.blendWeightType;
  hash *= 1099511628211ull;
  hash ^= layout.blendIndicesType;
  hash *= 1099511628211ull;
  for (size_t i = 0; i < layout.hasTexcoord.size(); ++i) {
    hash ^= static_cast<u64>(layout.hasTexcoord[i]);
    hash *= 1099511628211ull;
    hash ^= layout.texcoordComponents[i];
    hash *= 1099511628211ull;
    hash ^= layout.texcoordStream[i];
    hash *= 1099511628211ull;
    hash ^= layout.texcoordOffset[i];
    hash *= 1099511628211ull;
    hash ^= layout.texcoordType[i];
    hash *= 1099511628211ull;
  }
  return hash;
}

u64 hashFixedFunctionLayout(const FixedFunctionVertexLayout& layout) {
  return hashFixedFunctionLayoutImpl(layout, true);
}

std::string streamBufferVar(u32 stream) {
  return "stream" + std::to_string(stream);
}

std::string streamBaseVar(u32 stream) {
  return stream == 0u ? std::string("base") : ("base" + std::to_string(stream));
}

// Emit a float4 raw-buffer-pull expression for any D3DDECLTYPE 0..16 using the
// shared prelude loaders in dxmt9_shader_sources.cpp.
std::string rawPullFloat4Expr(u8 d3dType, u32 stream, u32 offset) {
  const std::string addr =
      streamBufferVar(stream) + ", " + streamBaseVar(stream) + " + " + std::to_string(offset) + "u";
  switch (d3dType) {
    case 0u:  // FLOAT1
      return "float4(dxmt9_load_f32(" + addr + "), 0.0f, 0.0f, 1.0f)";
    case 1u:  // FLOAT2
      return "float4(dxmt9_load_f32x2(" + addr + "), 0.0f, 1.0f)";
    case 2u:  // FLOAT3
      return "float4(dxmt9_load_f32x3(" + addr + "), 1.0f)";
    case 3u:  // FLOAT4
      return "dxmt9_load_f32x4(" + addr + ")";
    case 4u:  // D3DCOLOR
      return "dxmt9_load_d3dcolor(" + addr + ")";
    case 5u:  // UBYTE4
      return "dxmt9_load_u8x4(" + addr + ")";
    case 6u:  // SHORT2
      return "float4(dxmt9_load_i16x2(" + addr + "), 0.0f, 1.0f)";
    case 7u:  // SHORT4
      return "dxmt9_load_i16x4(" + addr + ")";
    case 8u:  // UBYTE4N
      return "dxmt9_load_u8x4_unorm(" + addr + ")";
    case 9u:  // SHORT2N
      return "float4(dxmt9_load_i16x2_snorm(" + addr + "), 0.0f, 1.0f)";
    case 10u:  // SHORT4N
      return "dxmt9_load_i16x4_snorm(" + addr + ")";
    case 11u:  // USHORT2N
      return "float4(dxmt9_load_u16x2_unorm(" + addr + "), 0.0f, 1.0f)";
    case 12u:  // USHORT4N
      return "dxmt9_load_u16x4_unorm(" + addr + ")";
    case 13u:  // UDEC3
      return "dxmt9_load_udec3(" + addr + ")";
    case 14u:  // DEC3N
      return "dxmt9_load_dec3n(" + addr + ")";
    case 15u:  // FLOAT16_2
      return "float4(dxmt9_load_f16x2(" + addr + "), 0.0f, 1.0f)";
    case 16u:  // FLOAT16_4
      return "dxmt9_load_f16x4(" + addr + ")";
    default:
      return "float4(0.0f, 0.0f, 0.0f, 1.0f)";
  }
}

std::string texcoordLoadExpression(u32 stream, u32 offset, u32 components, u8 d3dType) {
  const std::string raw = rawPullFloat4Expr(d3dType, stream, offset);
  switch (components) {
    case 1:
      return "float4((" + raw + ").x, 0.0f, 1.0f, 1.0f)";
    case 2:
      return "float4((" + raw + ").xy, 1.0f, 1.0f)";
    case 3:
      return "float4((" + raw + ").xyz, 1.0f)";
    case 4:
    default:
      return raw;
  }
}

std::string materialSourceExpr(u32 mode, bool hasDiffuse, bool hasSpecular,
                               const char* materialField) {
  switch (shaders::generated::resolveMaterialSourceForLayout(true, hasDiffuse, hasSpecular, mode)) {
    case shaders::generated::MaterialSource::VertexDiffuse:
      return "dxmt9_vertexDiffuse";
    case shaders::generated::MaterialSource::VertexSpecular:
      return "dxmt9_vertexSpecular";
    case shaders::generated::MaterialSource::Material:
      return std::string("ffpVs.") + materialField;
  }
  return std::string("ffpVs.") + materialField;
}

void emitLightingBlock(std::ostringstream& shader, const FfpVertexKey& key,
                       const shaders::VSOutLayout& vsOutLayout, bool preTransformed,
                       bool hasDiffuse, bool hasSpecular, const std::string& vertexDiffuseExpr,
                       const std::string& vertexSpecularExpr) {
  const bool emitColor = shaders::vsoutEmitColor(vsOutLayout);
  const bool emitSecondaryColor = shaders::vsoutEmitSecondaryColor(vsOutLayout);
  if (!shaders::generated::ffpLightingActive(preTransformed, key.lightingEnabled) ||
      (!emitColor && !emitSecondaryColor)) {
    return;
  }

  shader << "  float4 dxmt9_vertexDiffuse = " << vertexDiffuseExpr << ";\n";
  shader << "  float4 dxmt9_vertexSpecular = " << vertexSpecularExpr << ";\n";
  shader << "  float4 dxmt9_materialEmissive = "
         << materialSourceExpr(key.colorMaterialMode[0], hasDiffuse, hasSpecular,
                               "materialEmissive")
         << ";\n";
  shader << "  float4 dxmt9_materialAmbient = "
         << materialSourceExpr(key.colorMaterialMode[1], hasDiffuse, hasSpecular, "materialAmbient")
         << ";\n";
  shader << "  float4 dxmt9_materialDiffuse = "
         << materialSourceExpr(key.colorMaterialMode[2], hasDiffuse, hasSpecular, "materialDiffuse")
         << ";\n";
  shader << "  float4 dxmt9_materialSpecular = "
         << materialSourceExpr(key.colorMaterialMode[3], hasDiffuse, hasSpecular,
                               "materialSpecular")
         << ";\n";
  shader << "  float3 dxmt9_litNormal = dxmt9_lightingNormal;\n";
  shader << "  float3 dxmt9_diffuseAccum = dxmt9_materialEmissive.rgb + "
            "dxmt9_materialAmbient.rgb * ffpVs.globalAmbient.rgb;\n";
  shader << "  float3 dxmt9_specularAccum = float3(0.0f);\n";
  if (key.specularEnabled) {
    if (key.localViewer) {
      shader << "  float3 dxmt9_eyeVec = -dxmt9_cameraPosition.xyz;\n";
      shader << "  float dxmt9_eyeLen = length(dxmt9_eyeVec);\n";
      shader << "  dxmt9_eyeVec = dxmt9_eyeLen > 1.0e-8f"
                " ? dxmt9_eyeVec / dxmt9_eyeLen"
                " : float3(0.0f, 0.0f, -1.0f);\n";
    } else {
      shader << "  float3 dxmt9_eyeVec = float3(0.0f, 0.0f, -1.0f);\n";
    }
  }
  for (u32 i = 0; i < kMaxLights; ++i) {
    if (!key.lightEnabled[i]) {
      continue;
    }
    const u32 type = key.lightType[i];
    const bool isDirectional = type == static_cast<u32>(LightType::Directional);
    const bool isPoint = type == static_cast<u32>(LightType::Point);
    const bool isSpot = type == static_cast<u32>(LightType::Spot);
    if (!isDirectional && !isPoint && !isSpot) {
      continue;
    }

    // D3D9 ambient contribution from per-light ambient is applied
    // before attenuation gating in the SDK reference; we keep that
    // ordering identical for Directional but for Point/Spot we
    // multiply by the attenuation * spot factor so a light that is
    // out-of-range or outside its cone contributes nothing.
    if (isDirectional) {
      shader << "  dxmt9_diffuseAccum += dxmt9_materialAmbient.rgb * ffpVs.lightAmbient[" << i
             << "].rgb;\n";
      shader << "  float3 dxmt9_lightVec" << i << " = -ffpVs.lightDirection[" << i << "].xyz;\n";
      shader << "  if (length(dxmt9_lightVec" << i << ") <= 1.0e-8f) "
             << "dxmt9_lightVec" << i << " = float3(0.0f, 0.0f, 1.0f);\n";
      shader << "  dxmt9_lightVec" << i << " = normalize(dxmt9_lightVec" << i << ");\n";
      shader << "  float dxmt9_ndotl" << i << " = max(dot(dxmt9_litNormal, dxmt9_lightVec" << i
             << "), 0.0f);\n";
      shader << "  dxmt9_diffuseAccum += dxmt9_materialDiffuse.rgb * ffpVs.lightDiffuse[" << i
             << "].rgb * dxmt9_ndotl" << i << ";\n";
      if (key.specularEnabled) {
        shader << "  float3 dxmt9_halfRaw" << i << " = dxmt9_lightVec" << i << " + dxmt9_eyeVec;\n";
        shader << "  float dxmt9_halfLen" << i << " = length(dxmt9_halfRaw" << i << ");\n";
        shader << "  float3 dxmt9_halfVec" << i << " = dxmt9_halfLen" << i
               << " > 1.0e-8f ? dxmt9_halfRaw" << i << " / dxmt9_halfLen" << i
               << " : float3(0.0f, 0.0f, 1.0f);\n";
        shader << "  float dxmt9_specFactor" << i << " = dxmt9_ndotl" << i
               << " > 0.0f ? (ffpVs.materialPower.x <= 0.0f ? 1.0f : pow(max(dot(dxmt9_litNormal, "
                  "dxmt9_halfVec"
               << i << "), 0.0f), ffpVs.materialPower.x)) : 0.0f;\n";
        shader << "  dxmt9_specularAccum += dxmt9_materialSpecular.rgb * ffpVs.lightSpecular[" << i
               << "].rgb * dxmt9_specFactor" << i << ";\n";
      }
    } else {
      // Point / Spot — D3D9 §B.5 evaluation.
      // L = lightPos - vertexPos (camera space). Distance gate at Range.
      shader << "  float3 dxmt9_lightDelta" << i << " = ffpVs.lightPosition[" << i
             << "].xyz - dxmt9_cameraPosition.xyz;\n";
      shader << "  float dxmt9_lightDist" << i << " = length(dxmt9_lightDelta" << i << ");\n";
      shader << "  float dxmt9_lightRange" << i << " = ffpVs.lightPosition[" << i << "].w;\n";
      shader << "  float3 dxmt9_lightVec" << i << " = dxmt9_lightDist" << i
             << " > 1.0e-8f ? dxmt9_lightDelta" << i << " / dxmt9_lightDist" << i
             << " : float3(0.0f, 0.0f, 1.0f);\n";
      // R18: D3D9 does not clamp attenuation to 1.0 when denominator < 1.0.
      // Beyond Range the light is fully attenuated to 0.
      shader << "  float dxmt9_attenDenom" << i << " = ffpVs.lightAttenuation[" << i << "].x"
             << " + ffpVs.lightAttenuation[" << i << "].y * dxmt9_lightDist" << i
             << " + ffpVs.lightAttenuation[" << i << "].z * dxmt9_lightDist" << i
             << " * dxmt9_lightDist" << i << ";\n";
      shader << "  float dxmt9_attenuation" << i << " = dxmt9_lightDist" << i
             << " > dxmt9_lightRange" << i << " ? 0.0f : (1.0f / max(dxmt9_attenDenom" << i
             << ", 1.0e-8f));\n";
      if (isSpot) {
        // rho = dot(-SpotDir, L). Spot factor:
        //   inside inner cone (rho >= cosTheta/2) -> 1
        //   outside outer cone (rho <= cosPhi/2)  -> 0
        //   between                               -> ((rho - cosPhi)/(cosTheta - cosPhi))^falloff
        shader << "  float3 dxmt9_spotDir" << i << " = -ffpVs.lightDirection[" << i << "].xyz;\n";
        shader << "  if (length(dxmt9_spotDir" << i << ") <= 1.0e-8f) "
               << "dxmt9_spotDir" << i << " = float3(0.0f, 0.0f, 1.0f);\n";
        shader << "  dxmt9_spotDir" << i << " = normalize(dxmt9_spotDir" << i << ");\n";
        shader << "  float dxmt9_spotRho" << i << " = dot(dxmt9_spotDir" << i << ", dxmt9_lightVec"
               << i << ");\n";
        shader << "  float dxmt9_spotCosInner" << i << " = ffpVs.lightSpotCone[" << i << "].x;\n";
        shader << "  float dxmt9_spotCosOuter" << i << " = ffpVs.lightSpotCone[" << i << "].y;\n";
        shader << "  float dxmt9_spotFalloff" << i << " = ffpVs.lightAttenuation[" << i << "].w;\n";
        shader << "  float dxmt9_spotDenom" << i << " = max(dxmt9_spotCosInner" << i
               << " - dxmt9_spotCosOuter" << i << ", 1.0e-6f);\n";
        shader << "  float dxmt9_spotFactor" << i << " = dxmt9_spotRho" << i
               << " <= dxmt9_spotCosOuter" << i << " ? 0.0f : (dxmt9_spotRho" << i
               << " >= dxmt9_spotCosInner" << i << " ? 1.0f : pow(saturate((dxmt9_spotRho" << i
               << " - dxmt9_spotCosOuter" << i << ") / dxmt9_spotDenom" << i
               << "), max(dxmt9_spotFalloff" << i << ", 0.0f)));\n";
        shader << "  dxmt9_attenuation" << i << " *= dxmt9_spotFactor" << i << ";\n";
      }
      // Per-light ambient is gated by the same attenuation/spot factor
      // for Point/Spot — outside the cone or beyond range contributes
      // nothing.
      shader << "  dxmt9_diffuseAccum += dxmt9_materialAmbient.rgb"
             << " * ffpVs.lightAmbient[" << i << "].rgb"
             << " * dxmt9_attenuation" << i << ";\n";
      shader << "  float dxmt9_ndotl" << i << " = max(dot(dxmt9_litNormal, dxmt9_lightVec" << i
             << "), 0.0f);\n";
      shader << "  dxmt9_diffuseAccum += dxmt9_materialDiffuse.rgb"
             << " * ffpVs.lightDiffuse[" << i << "].rgb * dxmt9_ndotl" << i
             << " * dxmt9_attenuation" << i << ";\n";
      if (key.specularEnabled) {
        shader << "  float3 dxmt9_halfRaw" << i << " = dxmt9_lightVec" << i << " + dxmt9_eyeVec;\n";
        shader << "  float dxmt9_halfLen" << i << " = length(dxmt9_halfRaw" << i << ");\n";
        shader << "  float3 dxmt9_halfVec" << i << " = dxmt9_halfLen" << i
               << " > 1.0e-8f ? dxmt9_halfRaw" << i << " / dxmt9_halfLen" << i
               << " : float3(0.0f, 0.0f, 1.0f);\n";
        shader << "  float dxmt9_specFactor" << i << " = dxmt9_ndotl" << i
               << " > 0.0f ? (ffpVs.materialPower.x <= 0.0f ? 1.0f : pow(max(dot(dxmt9_litNormal, "
                  "dxmt9_halfVec"
               << i << "), 0.0f), ffpVs.materialPower.x)) : 0.0f;\n";
        shader << "  dxmt9_specularAccum += dxmt9_materialSpecular.rgb"
               << " * ffpVs.lightSpecular[" << i << "].rgb * dxmt9_specFactor" << i
               << " * dxmt9_attenuation" << i << ";\n";
      }
    }
  }
  if (emitColor) {
    shader << "  out.color = saturate(float4(dxmt9_diffuseAccum, dxmt9_materialDiffuse.a));\n";
  }
  if (key.specularEnabled && emitSecondaryColor) {
    shader << "  out.secondaryColor = saturate(float4(dxmt9_specularAccum, 0.0f));\n";
  }
}

void emitFfpTextureOpHelper(std::ostringstream& out) {
  out << "inline float4 dxmt9_apply_ffp_texture_op(uint op, float4 arg1, float4 arg2,\n";
  out << "                                          float4 arg0, float4 current,\n";
  out << "                                          float4 diffuse, float4 texture,\n";
  out << "                                          float4 tfactor) {\n";
  out << "  switch (op) {\n";
  out << "    case 12u: return mix(arg2, arg1, diffuse.a);\n";
  out << "    case 13u: return mix(arg2, arg1, texture.a);\n";
  out << "    case 14u: return mix(arg2, arg1, tfactor.a);\n";
  out << "    case 15u: return saturate(arg1 + arg2 * (1.0f - texture.a));\n";
  out << "    case 16u: return mix(arg2, arg1, current.a);\n";
  out << "    case 17u: return arg1;\n";
  out << "    case 18u: return saturate(arg1 + arg2 * arg1.a);\n";
  out << "    case 19u: return saturate(arg1 * arg2 + float4(arg1.a));\n";
  out << "    case 20u: return saturate(arg1 + arg2 * (1.0f - arg1.a));\n";
  out << "    case 21u: return saturate((float4(1.0f) - arg1) * arg2 + float4(arg1.a));\n";
  // D3DTOP_BUMPENVMAP (22) and D3DTOP_BUMPENVMAPLUMINANCE (23): in D3D9 FFP,
  // a bump-env stage samples the bump map for stage + 1 and leaves `current`
  // unchanged (FfpSemantics.lean, R-VERIF-27.4).
  out << "    case 22u: return current;\n";
  out << "    case 23u: return current;\n";
  // D3DTOP_MULTIPLYADD (25): saturate(arg1 * arg2 + arg0) — the third
  // explicit argument (D3DTSS_COLORARG0 / ALPHAARG0) is the accumulate
  // term, not the prior-stage `current`. Matches wined3d ffp_hlsl.c
  // WINED3D_TOP_MULTIPLY_ADD.
  out << "    case 25u: return saturate(arg1 * arg2 + arg0);\n";
  // D3DTOP_LERP (26): lerp(arg2, arg1, arg0) component-wise — arg0 is the
  // blend factor (arg0=0 -> arg2, arg0=1 -> arg1). Matches wined3d
  // ffp_hlsl.c WINED3D_TOP_LERP (`lerp(arg2, arg1, arg0)`); MSL `mix`
  // shares HLSL `lerp` operand order.
  out << "    case 26u: return mix(arg2, arg1, arg0);\n";
  out << "    default: return dxmt9_apply_texture_op(op, arg1, arg2, current);\n";
  out << "  }\n";
  out << "}\n";
}

}  // namespace

u64 hashFixedFunctionLayoutForStageIn(const FixedFunctionVertexLayout& layout) noexcept {
  return hashFixedFunctionLayoutImpl(layout, false);
}

std::optional<FixedFunctionVertexLayout> decodeFixedFunctionVertexLayout(
    const VertexDeclSnapshot& decl) {
  FixedFunctionVertexLayout layout;
  if (!decl.elements.empty()) {
    std::array<u32, core::kMaxStreams> computedStrides{};
    for (const auto& element : decl.elements) {
      if (element.stream >= core::kMaxStreams) {
        continue;
      }
      const u32 size = declTypeSize(element.type);
      if (size == 0) {
        continue;
      }
      const u32 st = element.stream;
      computedStrides[st] = std::max(computedStrides[st], static_cast<u32>(element.offset + size));
      // @formal-binding: domain=shader lean=Dxmt9Semantics.VertexSemantics
      const u32 attrClass = shaders::generated::classifyFfpDeclAttribute(
          st, element.usage, element.usageIndex, element.type);
      switch (attrClass) {
        case 1u:
          layout.valid = true;
          layout.preTransformed = true;
          layout.positionComponents = shaders::generated::ffpDeclTypeComponents(element.type);
          layout.positionStream = st;
          layout.positionOffset = element.offset;
          layout.positionType = static_cast<u8>(element.type);
          layout.streamMask |= (1u << st);
          break;
        case 2u:
          layout.valid = true;
          layout.preTransformed = false;
          layout.positionComponents = shaders::generated::ffpDeclTypeComponents(element.type);
          layout.positionStream = st;
          layout.positionOffset = element.offset;
          layout.positionType = static_cast<u8>(element.type);
          layout.streamMask |= (1u << st);
          break;
        case 3u:
          layout.hasNormal = true;
          layout.normalStream = st;
          layout.normalOffset = element.offset;
          layout.normalType = static_cast<u8>(element.type);
          layout.streamMask |= (1u << st);
          break;
        case 4u:
          layout.hasDiffuse = true;
          layout.diffuseStream = st;
          layout.diffuseOffset = element.offset;
          layout.diffuseType = static_cast<u8>(element.type);
          layout.streamMask |= (1u << st);
          break;
        case 5u:
          layout.hasSpecular = true;
          layout.specularStream = st;
          layout.specularOffset = element.offset;
          layout.specularType = static_cast<u8>(element.type);
          layout.streamMask |= (1u << st);
          break;
        case 6u:
          layout.hasPointSize = true;
          layout.pointSizeStream = st;
          layout.pointSizeOffset = element.offset;
          layout.pointSizeType = static_cast<u8>(element.type);
          layout.streamMask |= (1u << st);
          break;
        case 7u:
          layout.hasBlendWeight = true;
          layout.blendWeightStream = st;
          layout.blendWeightOffset = element.offset;
          layout.blendWeightComponents = shaders::generated::ffpDeclTypeComponents(element.type);
          layout.blendWeightType = static_cast<u8>(element.type);
          layout.streamMask |= (1u << st);
          break;
        case 8u:
          layout.hasBlendIndices = true;
          layout.blendIndicesIsD3dColor = (element.type == kD3DDeclTypeD3DColor);
          layout.blendIndicesStream = st;
          layout.blendIndicesOffset = element.offset;
          layout.blendIndicesType = static_cast<u8>(element.type);
          layout.streamMask |= (1u << st);
          break;
        default:
          if (attrClass >= 9u && attrClass < 9u + kMaxTextureStages) {
            const u32 tcIdx = attrClass - 9u;
            layout.hasTexcoord[tcIdx] = true;
            layout.texcoordComponents[tcIdx] =
                shaders::generated::ffpDeclTypeComponents(element.type);
            layout.texcoordStream[tcIdx] = st;
            layout.texcoordOffset[tcIdx] = element.offset;
            layout.texcoordType[tcIdx] = static_cast<u8>(element.type);
            layout.streamMask |= (1u << st);
          }
          break;
      }
    }
    for (u32 st = 0; st < core::kMaxStreams; ++st) {
      layout.streamStrides[st] =
          decl.streams[st].stride ? decl.streams[st].stride : computedStrides[st];
    }
    layout.stride = layout.streamStrides[0];
    if (layout.valid) {
      layout.hash = hashFixedFunctionLayout(layout);
      return layout;
    }
    return std::nullopt;
  }

  const u32 fvf = decl.fvf;
  const auto posInfo = shaders::generated::lookupFvfPosition(fvf);
  if (!posInfo) {
    return std::nullopt;
  }

  layout.valid = true;
  layout.preTransformed = posInfo->pretransformed;
  // D3DFVF_XYZW (Wine `test_ffp_w`, visual.c:28095) declares a 4-component
  // input but is NOT pre-transformed; the W is forced to 1.0 in the
  // transformed FFP VS body. Keep this branch separate from `preTransformed`
  // so the lighting / camera-space texgen still runs.
  layout.positionComponents = posInfo->hasW ? 4u : 3u;
  layout.positionType = static_cast<u8>(posInfo->hasW ? kD3DDeclTypeFloat4 : kD3DDeclTypeFloat3);
  u32 offset = 0;
  layout.positionOffset = offset;
  offset += posInfo->byteSize;
  if (posInfo->betaCount > 0u) {
    // D3DFVF_LASTBETA_UBYTE4 (0x1000) | D3DFVF_LASTBETA_D3DCOLOR (0x8000):
    // final beta DWORD carries packed UBYTE4/D3DCOLOR matrix indices rather than
    // a float weight.
    const bool lastBetaIsIndices = (fvf & 0x9000u) != 0u;
    const u32 weightCount = lastBetaIsIndices
                                ? (posInfo->betaCount > 0u ? posInfo->betaCount - 1u : 0u)
                                : std::min<u32>(posInfo->betaCount, 4u);
    if (weightCount > 0u) {
      layout.hasBlendWeight = true;
      layout.blendWeightOffset = offset;
      layout.blendWeightComponents = std::min<u32>(weightCount, 4u);
      layout.blendWeightType =
          static_cast<u8>(kD3DDeclTypeFloat1 + (layout.blendWeightComponents - 1u));
    }
    if (lastBetaIsIndices) {
      layout.hasBlendIndices = true;
      layout.blendIndicesIsD3dColor = ((fvf & 0x8000u) != 0u) && ((fvf & 0x1000u) == 0u);
      layout.blendIndicesType = static_cast<u8>(layout.blendIndicesIsD3dColor ? kD3DDeclTypeD3DColor
                                                                              : kD3DDeclTypeUByte4);
      layout.blendIndicesOffset = offset + weightCount * 4u;
    }
    offset += static_cast<u32>(posInfo->betaCount) * 4u;
  }

  if ((fvf & kFvfNormal) != 0) {
    layout.hasNormal = true;
    layout.normalOffset = offset;
    offset += 12u;
  }

  if ((fvf & kFvfPSize) != 0) {
    layout.hasPointSize = true;
    layout.pointSizeOffset = offset;
    offset += 4u;
  }

  if ((fvf & kFvfDiffuse) != 0) {
    layout.hasDiffuse = true;
    layout.diffuseOffset = offset;
    offset += 4;
  }
  if ((fvf & kFvfSpecular) != 0) {
    layout.hasSpecular = true;
    layout.specularOffset = offset;
    offset += 4;
  }

  const u32 texCount = (fvf & kFvfTexCountMask) >> kFvfTexCountShift;
  if (texCount > 0) {
    for (u32 i = 0; i < std::min<u32>(texCount, kMaxTextureStages); ++i) {
      const u32 components = fvfTexcoordSize(fvf, i);
      if (components >= 1u) {
        layout.hasTexcoord[i] = true;
        layout.texcoordComponents[i] = components;
        layout.texcoordOffset[i] = offset;
        layout.texcoordType[i] = static_cast<u8>(kD3DDeclTypeFloat1 + (components - 1u));
      }
      offset += components * 4u;
    }
  } else {
    for (u32 i = 0; i < texCount; ++i) {
      offset += fvfTexcoordSize(fvf, i) * 4u;
    }
  }
  for (u32 i = std::min<u32>(texCount, kMaxTextureStages); i < texCount; ++i) {
    offset += fvfTexcoordSize(fvf, i) * 4u;
  }

  layout.stride = decl.streams[0].stride ? decl.streams[0].stride : offset;
  layout.streamMask = 1u;
  layout.streamStrides[0] = layout.stride;
  layout.hash = hashFixedFunctionLayout(layout);
  return layout;
}

void expandFvfToVertexElements(std::uint32_t fvf, core::VertexElementArray& out) {
  out.clear();
  const auto posInfo = shaders::generated::lookupFvfPosition(fvf);
  if (!posInfo) {
    return;
  }
  const auto pushElem = [&](u32 offset, u32 type, u32 usage, u32 usageIndex) {
    out.push_back(core::VertexElement{
        .stream = 0u,
        .offset = static_cast<std::uint16_t>(offset),
        .type = static_cast<u8>(type),
        .method = 0u,
        .usage = static_cast<u8>(usage),
        .usageIndex = static_cast<u8>(usageIndex),
    });
  };
  u32 offset = 0u;
  pushElem(offset, posInfo->hasW ? kD3DDeclTypeFloat4 : kD3DDeclTypeFloat3,
           posInfo->pretransformed ? kD3DDeclUsagePositionT : kD3DDeclUsagePosition, 0u);
  offset += posInfo->byteSize;
  if (posInfo->betaCount > 0u) {
    const bool lastBetaIsIndices = (fvf & 0x9000u) != 0u;
    const u32 weightCount = lastBetaIsIndices ? (posInfo->betaCount - 1u)
                                              : std::min<u32>(posInfo->betaCount, 4u);
    if (weightCount > 0u) {
      const u32 clamped = std::min<u32>(weightCount, 4u);
      pushElem(offset, kD3DDeclTypeFloat1 + (clamped - 1u), kD3DDeclUsageBlendWeight, 0u);
    }
    if (lastBetaIsIndices) {
      const bool isColor = ((fvf & 0x8000u) != 0u) && ((fvf & 0x1000u) == 0u);
      pushElem(offset + weightCount * 4u, isColor ? kD3DDeclTypeD3DColor : kD3DDeclTypeUByte4,
               kD3DDeclUsageBlendIndices, 0u);
    }
    offset += static_cast<u32>(posInfo->betaCount) * 4u;
  }
  if ((fvf & kFvfNormal) != 0u) {
    pushElem(offset, kD3DDeclTypeFloat3, kD3DDeclUsageNormal, 0u);
    offset += 12u;
  }
  if ((fvf & kFvfPSize) != 0u) {
    pushElem(offset, kD3DDeclTypeFloat1, kD3DDeclUsagePSize, 0u);
    offset += 4u;
  }
  if ((fvf & kFvfDiffuse) != 0u) {
    pushElem(offset, kD3DDeclTypeD3DColor, kD3DDeclUsageColor, 0u);
    offset += 4u;
  }
  if ((fvf & kFvfSpecular) != 0u) {
    pushElem(offset, kD3DDeclTypeD3DColor, kD3DDeclUsageColor, 1u);
    offset += 4u;
  }
  const u32 texCount = (fvf & kFvfTexCountMask) >> kFvfTexCountShift;
  for (u32 i = 0u; i < std::min<u32>(texCount, kMaxTextureStages); ++i) {
    const u32 components = fvfTexcoordSize(fvf, i);
    if (components >= 1u) {
      pushElem(offset, kD3DDeclTypeFloat1 + (components - 1u), kD3DDeclUsageTexcoord, i);
    }
    offset += components * 4u;
  }
}

std::string makeFfpVertexSource(const FfpVertexKey& key,
                                const drawshader::ShaderSourceContext& context) {
  std::ostringstream out;
  const auto layout = decodeFixedFunctionVertexLayout(context.vertexDecl);
  std::optional<shaders::VertexDescriptorSpec> ffpStageInSpec;
  if (context.useStageInVertexFetch && layout) {
    ffpStageInSpec = buildFfpVertexDescriptorSpec(
        *layout, makeSyntheticFfpStreamFacts(*layout, layout->stride, true, true));
  }
  const bool useStageIn = ffpStageInSpec.has_value();
  const u32 pullStreamMask = (layout && layout->streamMask != 0u) ? layout->streamMask : 1u;
  constexpr u32 kTciIndexMask = 0x0000ffffu;
  constexpr u32 kTciGenMask = 0xffff0000u;
  constexpr u32 kTciCameraSpaceNormal = 0x00010000u;
  constexpr u32 kTciCameraSpacePosition = 0x00020000u;
  constexpr u32 kTciCameraSpaceReflection = 0x00030000u;
  constexpr u32 kTciSphereMap = 0x00040000u;
  const auto emitStageTexcoords = [&](std::ostringstream& shader) {
    for (size_t stage = 0; stage < kMaxTextureStages; ++stage) {
      if (!shaders::vsoutEmitTexcoord(context.vsOutLayout, stage)) continue;
      const u32 texCoordIndex = key.texCoordGen[stage] & kTciIndexMask;
      const u32 texCoordGen = key.texCoordGen[stage] & kTciGenMask;
      shader << "  float4 dxmt9_texcoord" << stage << " = float4(0.0f, 0.0f, 1.0f, 1.0f);\n";
      if (layout && texCoordIndex < layout->hasTexcoord.size() &&
          layout->hasTexcoord[texCoordIndex]) {
        if (useStageIn) {
          const u32 comps = layout->texcoordComponents[texCoordIndex];
          const u8 tcType = layout->texcoordType[texCoordIndex];
          const std::string field = "stageIn.aTex" + std::to_string(texCoordIndex);
          const std::string expr = shaders::emitStageInToFloat4Expr(tcType, field);
          shader << "  dxmt9_texcoord" << stage << " = ";
          switch (comps) {
            case 1u:
              shader << "float4((" << expr << ").x, 0.0f, 1.0f, 1.0f)";
              break;
            case 2u:
              shader << "float4((" << expr << ").xy, 1.0f, 1.0f)";
              break;
            case 3u:
              shader << "float4((" << expr << ").xyz, 1.0f)";
              break;
            case 4u:
            default:
              shader << expr;
              break;
          }
          shader << ";\n";
        } else {
          shader << "  dxmt9_texcoord" << stage << " = "
                 << texcoordLoadExpression(layout->texcoordStream[texCoordIndex],
                                           layout->texcoordOffset[texCoordIndex],
                                           layout->texcoordComponents[texCoordIndex],
                                           layout->texcoordType[texCoordIndex])
                 << ";\n";
        }
      }
      if (texCoordGen == kTciCameraSpacePosition && !(layout && layout->preTransformed)) {
        shader << "  dxmt9_texcoord" << stage << " = float4(dxmt9_cameraPosition.xyz, 1.0f);\n";
      } else if (texCoordGen == kTciCameraSpaceNormal && !(layout && layout->preTransformed)) {
        shader << "  dxmt9_texcoord" << stage << " = float4(dxmt9_lightingNormal, 1.0f);\n";
      } else if (texCoordGen == kTciCameraSpaceReflection && !(layout && layout->preTransformed)) {
        // D3D9 SDK & DXVK: incident ray I = normalize(cameraPos.xyz) from eye (0,0,0)
        // to camera-space vertex (fallback +Z when at origin); R = reflect(I, N).
        shader << "  float3 dxmt9_inc" << stage << " = normalize(dxmt9_cameraPosition.xyz);\n";
        shader << "  if (all(fabs(dxmt9_cameraPosition.xyz) < float3(1.0e-8f))) "
               << "dxmt9_inc" << stage << " = float3(0.0f, 0.0f, 1.0f);\n";
        shader << "  dxmt9_texcoord" << stage << " = float4(reflect(dxmt9_inc" << stage
               << ", dxmt9_lightingNormal), 1.0f);\n";
      } else if (texCoordGen == kTciSphereMap && !(layout && layout->preTransformed)) {
        shader << "  float3 dxmt9_inc" << stage << " = normalize(dxmt9_cameraPosition.xyz);\n";
        shader << "  if (all(fabs(dxmt9_cameraPosition.xyz) < float3(1.0e-8f))) "
               << "dxmt9_inc" << stage << " = float3(0.0f, 0.0f, 1.0f);\n";
        shader << "  float3 dxmt9_reflect" << stage << " = reflect(dxmt9_inc" << stage
               << ", dxmt9_lightingNormal);\n";
        // R17: SphereMap matching Wine visual.c:29067 / glsl_shader.c:9338-9342.
        shader << "  float dxmt9_sphereM" << stage << " = 2.0f * sqrt(dot(dxmt9_reflect" << stage
               << ".xy, dxmt9_reflect" << stage << ".xy) + (dxmt9_reflect" << stage
               << ".z - 1.0f) * "
               << "(dxmt9_reflect" << stage << ".z - 1.0f));\n";
        shader << "  float2 dxmt9_sphereUv" << stage << " = dxmt9_sphereM" << stage
               << " > 1.0e-8f ? float2(dxmt9_reflect" << stage << ".x / dxmt9_sphereM" << stage
               << " + 0.5f, dxmt9_reflect" << stage << ".y / dxmt9_sphereM" << stage
               << " + 0.5f) : float2(0.5f, 0.5f);\n";
        shader << "  dxmt9_texcoord" << stage << " = float4(dxmt9_sphereUv" << stage
               << ", 0.0f, 1.0f);\n";
      }
      const std::uint8_t tcW = shaders::vsoutTexcoordWidth(context.vsOutLayout, stage);
      const u32 tfFlags = key.texTransformFlags[stage];
      const u32 tfCount = tfFlags & 0xffu;
      if (!(layout && layout->preTransformed) && tfCount >= 2u && tfCount <= 4u) {
        std::string xfInput = "dxmt9_texcoord" + std::to_string(stage);
        if (texCoordGen == 0u && layout && texCoordIndex < kMaxTextureStages &&
            layout->hasTexcoord[texCoordIndex]) {
          const u32 comps = layout->texcoordComponents[texCoordIndex];
          if (comps == 1u) {
            xfInput = "float4(" + xfInput + ".x, 1.0f, 0.0f, 0.0f)";
          } else if (comps == 2u) {
            xfInput = "float4(" + xfInput + ".xy, 1.0f, 0.0f)";
          }
        }
        shader << "  out.texcoord" << stage << " = "
               << "dxmt9_apply_texture_transform(" << xfInput << ", ffpVs, " << stage << "u, "
               << tfFlags << "u)" << shaders::vsoutTexcoordSwizzle(tcW) << ";\n";
      } else {
        shader << "  out.texcoord" << stage << " = dxmt9_texcoord" << stage
               << shaders::vsoutTexcoordSwizzle(tcW) << ";\n";
      }
    }
  };
  const bool anyClipPlane =
      shaders::generated::ffpClipPlanesEnabled(key.clipPlaneMask, context.clipPlaneMask);
  const u32 activeClipMask =
      (key.clipPlaneMask | context.clipPlaneMask) & ((1u << core::kMaxClipPlanes) - 1u);
  const u32 activeClipCount = anyClipPlane ? static_cast<u32>(std::popcount(activeClipMask)) : 0u;
  shaders::ShaderPreludeOptions preludeOptions{};
  preludeOptions.withClipDistances = (activeClipCount != 0u);
  preludeOptions.withClipDistanceArray = (activeClipCount >= 2u);
  preludeOptions.vsOutLayout = context.vsOutLayout;
  out << shaders::makeShaderPrelude(preludeOptions);
  if (useStageIn && layout) {
    out << "struct VSIn {\n";
    out << "  " << shaders::vertexFormatInfo(layout->positionType).mslType
        << " aPos [[attribute(0)]];\n";
    if (layout->hasNormal) {
      out << "  " << shaders::vertexFormatInfo(layout->normalType).mslType
          << " aNormal [[attribute(1)]];\n";
    }
    if (layout->hasDiffuse) {
      out << "  " << shaders::vertexFormatInfo(layout->diffuseType).mslType
          << " aDiffuse [[attribute(2)]];\n";
    }
    if (layout->hasSpecular) {
      out << "  " << shaders::vertexFormatInfo(layout->specularType).mslType
          << " aSpecular [[attribute(3)]];\n";
    }
    if (layout->hasPointSize) {
      out << "  " << shaders::vertexFormatInfo(layout->pointSizeType).mslType
          << " aPointSize [[attribute(4)]];\n";
    }
    if (layout->hasBlendWeight) {
      out << "  " << shaders::vertexFormatInfo(layout->blendWeightType).mslType
          << " aBlendWeight [[attribute(5)]];\n";
    }
    if (layout->hasBlendIndices) {
      const u8 biDescType = (layout->blendIndicesType == static_cast<u8>(kD3DDeclTypeD3DColor))
                                ? static_cast<u8>(kD3DDeclTypeUByte4)
                                : layout->blendIndicesType;
      out << "  " << shaders::vertexFormatInfo(biDescType).mslType
          << " aBlendIndices [[attribute(6)]];\n";
    }
    for (u32 st = 0u; st < kMaxTextureStages; ++st) {
      if (!layout->hasTexcoord[st]) continue;
      out << "  " << shaders::vertexFormatInfo(layout->texcoordType[st]).mslType << " aTex" << st
          << " [[attribute(" << (7u + st) << ")]];\n";
    }
    out << "};\n";
  }
  const auto emitVertexSig = [&](bool withStream, bool withStageIn) {
    out << "vertex VSOut dxmt9_vs(";
    if (withStageIn) {
      out << "VSIn stageIn [[stage_in]], ";
    } else {
      out << "uint vid [[vertex_id]], ";
      if (withStream && (pullStreamMask & ~1u) != 0u) {
        out << "uint iid [[instance_id]], ";
      }
    }
    out << "constant VsConsts& vsConsts [[buffer(0)]], ";
    if (withStream) {
      for (u32 st = 0u; st < core::kMaxStreams; ++st) {
        if ((pullStreamMask & (1u << st)) == 0u) continue;
        out << "device const uchar* " << streamBufferVar(st) << " [[buffer("
            << vertexShaderStreamBufferSlot(st) << ")]], ";
      }
    }
    out << "constant FfpVsConsts& ffpVs [[buffer(3)]], "
           "constant DrawVolatile& drawVolatile [[buffer(5)]]) {\n";
  };
  const auto emitPullStreamBases = [&](std::ostringstream& shader) {
    shader << "  const uint stride = drawVolatile.vertexStreamStride != 0u ? "
              "drawVolatile.vertexStreamStride : "
           << layout->stride << "u;\n";
    shader << "  const int vertexIndex = max(0, int(vid) + drawVolatile.vertexBaseIndex);\n";
    if ((pullStreamMask & 1u) != 0u) {
      shader
          << "  const uint base = drawVolatile.vertexStreamOffset + uint(vertexIndex) * stride;\n";
      shader << "  (void)base;\n";
    } else {
      shader << "  (void)stride;\n";
    }
    for (u32 st = 1u; st < core::kMaxStreams; ++st) {
      if ((pullStreamMask & (1u << st)) == 0u) continue;
      shader << "  const uint stride" << st << " = " << layout->streamStrides[st] << "u;\n";
      shader << "  const uint element" << st << " = drawVolatile.streamInstanceDivisors[" << st
             << "] != 0u ? iid / drawVolatile.streamInstanceDivisors[" << st
             << "] : uint(vertexIndex);\n";
      shader << "  const uint base" << st << " = element" << st << " * stride" << st << ";\n";
    }
  };
  if (layout && layout->preTransformed) {
    emitVertexSig(/*withStream=*/!useStageIn, /*withStageIn=*/useStageIn);
    out << "  (void)vsConsts;\n";
    out << "  VSOut out;\n";
    if (useStageIn) {
      out << "  (void)drawVolatile;\n";
      out << "  float4 inPosition = "
          << shaders::emitStageInToFloat4Expr(layout->positionType, "stageIn.aPos") << ";\n";
    } else {
      emitPullStreamBases(out);
      out << "  float4 inPosition = "
          << rawPullFloat4Expr(layout->positionType, layout->positionStream, layout->positionOffset)
          << ";\n";
    }
    out << "  float clipW = fabs(inPosition.w) > 1.0e-8f ? (1.0f / inPosition.w) : 1.0f;\n";
    out << "  float2 viewportSize = max(ffpVs.viewportSize, float2(1.0f));\n";
    // D3D9 POSITIONT pixel centers are integral; Metal centers are at +0.5.
    // Applying +0.5 in top-down screen space yields the same (+1/W, -1/H) NDC
    // shift as halfPixelFixup (proven in Dxmt9Semantics.Coord).
    out << "  float2 screenPosition = inPosition.xy + float2(0.5f);\n";
    out << "  float2 ndc = float2(((screenPosition.x - ffpVs.viewportOrigin.x) / viewportSize.x) * "
           "2.0f - 1.0f,\n";
    out << "                     1.0f - ((screenPosition.y - ffpVs.viewportOrigin.y) / "
           "viewportSize.y) * 2.0f);\n";
    out << "  out.position = float4(ndc * clipW, inPosition.z * clipW, clipW);\n";
    if (shaders::vsoutEmitColor(context.vsOutLayout) && layout->hasDiffuse) {
      out << "  out.color = "
          << (useStageIn ? shaders::emitStageInToFloat4Expr(layout->diffuseType, "stageIn.aDiffuse")
                         : rawPullFloat4Expr(layout->diffuseType, layout->diffuseStream,
                                             layout->diffuseOffset))
          << ";\n";
    } else if (shaders::vsoutEmitColor(context.vsOutLayout)) {
      out << "  out.color = float4(1.0);\n";
    }
    const bool emitPreSpecular =
        layout->hasSpecular && (shaders::vsoutEmitSecondaryColor(context.vsOutLayout) ||
                                shaders::vsoutEmitFogFactor(context.vsOutLayout));
    if (emitPreSpecular) {
      out << "  float4 dxmt9_inSpecular = "
          << (useStageIn
                  ? shaders::emitStageInToFloat4Expr(layout->specularType, "stageIn.aSpecular")
                  : rawPullFloat4Expr(layout->specularType, layout->specularStream,
                                      layout->specularOffset))
          << ";\n";
    }
    if (shaders::vsoutEmitSecondaryColor(context.vsOutLayout) && layout->hasSpecular) {
      out << "  out.secondaryColor = dxmt9_inSpecular;\n";
    } else if (shaders::vsoutEmitSecondaryColor(context.vsOutLayout)) {
      out << "  out.secondaryColor = float4(0.0);\n";
    }
    out << "  float3 dxmt9_lightingNormal = float3(0.0f);\n";
    out << "  float4 dxmt9_cameraPosition = float4(0.0f, 0.0f, 0.0f, 1.0f);\n";
    emitStageTexcoords(out);
    if (shaders::vsoutEmitFogFactor(context.vsOutLayout)) {
      out << "  out.fogFactor = " << (layout->hasSpecular ? "dxmt9_inSpecular.a" : "1.0f") << ";\n";
    }
    if (shaders::vsoutEmitPointSize(context.vsOutLayout)) {
      if (layout->hasPointSize) {
        if (useStageIn) {
          out << "  float dxmt9_pointSize = ("
              << shaders::emitStageInToFloat4Expr(layout->pointSizeType, "stageIn.aPointSize")
              << ").x;\n";
        } else {
          out << "  float dxmt9_pointSize = ("
              << rawPullFloat4Expr(layout->pointSizeType, layout->pointSizeStream,
                                   layout->pointSizeOffset)
              << ").x;\n";
        }
      } else {
        out << "  float dxmt9_pointSize = ffpVs.pointSize;\n";
      }
      // Pre-transformed verts have no view-space; distance attenuation is
      // a no-op in this branch even when POINTSCALEENABLE is set. The
      // clamp by [POINTSIZE_MIN, POINTSIZE_MAX] still applies.
      out << "  out.pointSize = clamp(dxmt9_pointSize, ffpVs.pointSizeMin, ffpVs.pointSizeMax);\n";
    }
  } else if (layout) {
    emitVertexSig(/*withStream=*/!useStageIn, /*withStageIn=*/useStageIn);
    out << "  (void)vsConsts;\n";
    out << "  VSOut out;\n";
    if (useStageIn) {
      out << "  (void)drawVolatile;\n";
      out << "  float4 inPosition = "
          << shaders::emitStageInToFloat4Expr(layout->positionType, "stageIn.aPos") << ";\n";
      // Wine `test_ffp_w` (visual.c:28095) proves untransformed POSITION inputs
      // feed the FFP transform with W forced to 1.0.
      out << "  inPosition.w = 1.0f;\n";
      if (layout->hasNormal) {
        out << "  float3 inNormal = ("
            << shaders::emitStageInToFloat4Expr(layout->normalType, "stageIn.aNormal")
            << ").xyz;\n";
      } else {
        out << "  float3 inNormal = float3(0.0f);\n";
      }
    } else {
      emitPullStreamBases(out);
      out << "  float4 inPosition = "
          << rawPullFloat4Expr(layout->positionType, layout->positionStream, layout->positionOffset)
          << ";\n";
      out << "  inPosition.w = 1.0f;\n";
      if (layout->hasNormal) {
        out << "  float3 inNormal = ("
            << rawPullFloat4Expr(layout->normalType, layout->normalStream, layout->normalOffset)
            << ").xyz;\n";
      } else {
        // D3DRS_LIGHTING specifies dot(N, L) == 0 when NORMAL is absent.
        out << "  float3 inNormal = float3(0.0f);\n";
      }
    }
    out << "  float4 dxmt9_cameraPosition;\n";
    out << "  dxmt9_cameraPosition.x = dot(float4(ffpVs.ffpWorldView[0].x, "
           "ffpVs.ffpWorldView[1].x,\n";
    out << "                                      ffpVs.ffpWorldView[2].x, "
           "ffpVs.ffpWorldView[3].x), inPosition);\n";
    out << "  dxmt9_cameraPosition.y = dot(float4(ffpVs.ffpWorldView[0].y, "
           "ffpVs.ffpWorldView[1].y,\n";
    out << "                                      ffpVs.ffpWorldView[2].y, "
           "ffpVs.ffpWorldView[3].y), inPosition);\n";
    out << "  dxmt9_cameraPosition.z = dot(float4(ffpVs.ffpWorldView[0].z, "
           "ffpVs.ffpWorldView[1].z,\n";
    out << "                                      ffpVs.ffpWorldView[2].z, "
           "ffpVs.ffpWorldView[3].z), inPosition);\n";
    out << "  dxmt9_cameraPosition.w = dot(float4(ffpVs.ffpWorldView[0].w, "
           "ffpVs.ffpWorldView[1].w,\n";
    out << "                                      ffpVs.ffpWorldView[2].w, "
           "ffpVs.ffpWorldView[3].w), inPosition);\n";
    out << "  float3 dxmt9_cameraNormal = float3(\n";
    out << "      dot(float3(ffpVs.ffpNormalMatrix[0].x, ffpVs.ffpNormalMatrix[1].x, "
           "ffpVs.ffpNormalMatrix[2].x), inNormal),\n";
    out << "      dot(float3(ffpVs.ffpNormalMatrix[0].y, ffpVs.ffpNormalMatrix[1].y, "
           "ffpVs.ffpNormalMatrix[2].y), inNormal),\n";
    out << "      dot(float3(ffpVs.ffpNormalMatrix[0].z, ffpVs.ffpNormalMatrix[1].z, "
           "ffpVs.ffpNormalMatrix[2].z), inNormal));\n";
    const auto blendPlan = shaders::generated::resolveVertexBlendPlan(
        key.vertexBlend, key.indexedVertexBlend, layout->hasBlendWeight, layout->hasBlendIndices);
    bool emitVertexBlend = false;
    bool rigidIndexed0 = false;
    bool indexedBlend = false;
    u32 activeWeightCount = 0u;
    std::visit(
        [&](const auto& plan) {
          using T = std::decay_t<decltype(plan)>;
          if constexpr (std::is_same_v<T, shaders::generated::VertexBlendIndexedRigid>) {
            emitVertexBlend = true;
            rigidIndexed0 = true;
            indexedBlend = true;
          } else if constexpr (std::is_same_v<T, shaders::generated::VertexBlendWeighted>) {
            emitVertexBlend = true;
            activeWeightCount = plan.weightCount;
            indexedBlend = plan.indexed;
          }
        },
        blendPlan);
    out << "  float4 clip;\n";
    out << "  float4 blendedClip = float4(0.0f);\n";
    if (emitVertexBlend) {
      out << "  float4 blendedCameraPosition = float4(0.0f);\n";
      out << "  float3 blendedCameraNormal = float3(0.0f);\n";
      out << "  float4 blendWeights = float4(0.0f);\n";
      out << "  uint4 blendMatrixIndices = uint4(0u, 1u, 2u, 3u);\n";
      if (useStageIn) {
        if (!rigidIndexed0) {
          out << "  blendWeights = "
              << shaders::emitStageInToFloat4Expr(layout->blendWeightType, "stageIn.aBlendWeight")
              << ";\n";
        }
        if (indexedBlend) {
          if (layout->blendIndicesIsD3dColor) {
            out << "  blendMatrixIndices = uint4(stageIn.aBlendIndices.zyxw);\n";
          } else if (layout->blendIndicesType == static_cast<u8>(kD3DDeclTypeUByte4)) {
            out << "  blendMatrixIndices = uint4(stageIn.aBlendIndices);\n";
          } else {
            out << "  blendMatrixIndices = uint4("
                << shaders::emitStageInToFloat4Expr(layout->blendIndicesType,
                                                    "stageIn.aBlendIndices")
                << ");\n";
          }
        }
      } else {
        if (!rigidIndexed0) {
          out << "  blendWeights = "
              << rawPullFloat4Expr(layout->blendWeightType, layout->blendWeightStream,
                                   layout->blendWeightOffset)
              << ";\n";
        }
        if (indexedBlend) {
          if (layout->blendIndicesIsD3dColor ||
              layout->blendIndicesType == static_cast<u8>(kD3DDeclTypeUByte4)) {
            out << "  float4 rawBlendIndices = dxmt9_load_u8x4("
                << streamBufferVar(layout->blendIndicesStream) << ", "
                << streamBaseVar(layout->blendIndicesStream) << " + " << layout->blendIndicesOffset
                << "u);\n";
          } else {
            out << "  float4 rawBlendIndices = "
                << rawPullFloat4Expr(layout->blendIndicesType, layout->blendIndicesStream,
                                     layout->blendIndicesOffset)
                << ";\n";
          }
          if (layout->blendIndicesIsD3dColor) {
            out << "  blendMatrixIndices = uint4(uint(rawBlendIndices.z), "
                   "uint(rawBlendIndices.y),\n";
            out << "                             uint(rawBlendIndices.x), "
                   "uint(rawBlendIndices.w));\n";
          } else {
            out << "  blendMatrixIndices = uint4(uint(rawBlendIndices.x), "
                   "uint(rawBlendIndices.y),\n";
            out << "                             uint(rawBlendIndices.z), "
                   "uint(rawBlendIndices.w));\n";
          }
        }
      }
      // R20: D3D9 vertex blend weights are not clamped to [0, 1].
      out << "  float4 matrixWeight = float4(0.0f);\n";
      for (u32 i = 0; i < activeWeightCount; ++i) {
        out << "  matrixWeight[" << i << "] = blendWeights[" << i << "];\n";
      }
      out << "  matrixWeight[" << activeWeightCount
          << "] = 1.0f - (matrixWeight.x + matrixWeight.y + matrixWeight.z);\n";
      for (u32 matrix = 0; matrix <= activeWeightCount; ++matrix) {
        if (indexedBlend) {
          out << "  uint blendMatrix" << matrix << " = min(blendMatrixIndices[" << matrix
              << "], 3u);\n";
        } else {
          out << "  constexpr uint blendMatrix" << matrix << " = " << matrix << "u;\n";
        }
        out << "  float4 blendClip" << matrix << ";\n";
        out << "  blendClip" << matrix << ".x = dot(float4(ffpVs.ffpBlendWorldViewProj[blendMatrix"
            << matrix << "][0].x, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][1].x, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][2].x, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][3].x), inPosition);\n";
        out << "  blendClip" << matrix << ".y = dot(float4(ffpVs.ffpBlendWorldViewProj[blendMatrix"
            << matrix << "][0].y, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][1].y, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][2].y, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][3].y), inPosition);\n";
        out << "  blendClip" << matrix << ".z = dot(float4(ffpVs.ffpBlendWorldViewProj[blendMatrix"
            << matrix << "][0].z, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][1].z, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][2].z, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][3].z), inPosition);\n";
        out << "  blendClip" << matrix << ".w = dot(float4(ffpVs.ffpBlendWorldViewProj[blendMatrix"
            << matrix << "][0].w, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][1].w, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][2].w, ffpVs.ffpBlendWorldViewProj[blendMatrix" << matrix
            << "][3].w), inPosition);\n";
        out << "  float4 blendCameraPosition" << matrix << ";\n";
        out << "  blendCameraPosition" << matrix
            << ".x = dot(float4(ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][0].x, ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][1].x, ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][2].x, ffpVs.ffpBlendWorldView[blendMatrix" << matrix << "][3].x), inPosition);\n";
        out << "  blendCameraPosition" << matrix
            << ".y = dot(float4(ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][0].y, ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][1].y, ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][2].y, ffpVs.ffpBlendWorldView[blendMatrix" << matrix << "][3].y), inPosition);\n";
        out << "  blendCameraPosition" << matrix
            << ".z = dot(float4(ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][0].z, ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][1].z, ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][2].z, ffpVs.ffpBlendWorldView[blendMatrix" << matrix << "][3].z), inPosition);\n";
        out << "  blendCameraPosition" << matrix
            << ".w = dot(float4(ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][0].w, ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][1].w, ffpVs.ffpBlendWorldView[blendMatrix" << matrix
            << "][2].w, ffpVs.ffpBlendWorldView[blendMatrix" << matrix << "][3].w), inPosition);\n";
        out << "  float3 blendCameraNormal" << matrix << " = float3(\n";
        out << "      dot(float3(ffpVs.ffpBlendNormalMatrix[blendMatrix" << matrix
            << "][0].x, ffpVs.ffpBlendNormalMatrix[blendMatrix" << matrix
            << "][1].x, ffpVs.ffpBlendNormalMatrix[blendMatrix" << matrix
            << "][2].x), inNormal),\n";
        out << "      dot(float3(ffpVs.ffpBlendNormalMatrix[blendMatrix" << matrix
            << "][0].y, ffpVs.ffpBlendNormalMatrix[blendMatrix" << matrix
            << "][1].y, ffpVs.ffpBlendNormalMatrix[blendMatrix" << matrix
            << "][2].y), inNormal),\n";
        out << "      dot(float3(ffpVs.ffpBlendNormalMatrix[blendMatrix" << matrix
            << "][0].z, ffpVs.ffpBlendNormalMatrix[blendMatrix" << matrix
            << "][1].z, ffpVs.ffpBlendNormalMatrix[blendMatrix" << matrix
            << "][2].z), inNormal));\n";
        out << "  blendedClip += blendClip" << matrix << " * matrixWeight[" << matrix << "];\n";
        out << "  blendedCameraPosition += blendCameraPosition" << matrix << " * matrixWeight["
            << matrix << "];\n";
        out << "  blendedCameraNormal += blendCameraNormal" << matrix << " * matrixWeight["
            << matrix << "];\n";
      }
    }
    out << "  bool useVertexBlend = " << (emitVertexBlend ? "true" : "false") << ";\n";
    out << "  if (useVertexBlend) {\n";
    out << "    clip = blendedClip;\n";
    if (emitVertexBlend) {
      out << "    dxmt9_cameraPosition = blendedCameraPosition;\n";
      out << "    dxmt9_cameraNormal = blendedCameraNormal;\n";
    }
    out << "  } else {\n";
    out << "    clip.x = dot(float4(ffpVs.ffpWorldViewProj[0].x, ffpVs.ffpWorldViewProj[1].x,\n";
    out << "                           ffpVs.ffpWorldViewProj[2].x, ffpVs.ffpWorldViewProj[3].x), "
           "inPosition);\n";
    out << "    clip.y = dot(float4(ffpVs.ffpWorldViewProj[0].y, ffpVs.ffpWorldViewProj[1].y,\n";
    out << "                           ffpVs.ffpWorldViewProj[2].y, ffpVs.ffpWorldViewProj[3].y), "
           "inPosition);\n";
    out << "    clip.z = dot(float4(ffpVs.ffpWorldViewProj[0].z, ffpVs.ffpWorldViewProj[1].z,\n";
    out << "                           ffpVs.ffpWorldViewProj[2].z, ffpVs.ffpWorldViewProj[3].z), "
           "inPosition);\n";
    out << "    clip.w = dot(float4(ffpVs.ffpWorldViewProj[0].w, ffpVs.ffpWorldViewProj[1].w,\n";
    out << "                           ffpVs.ffpWorldViewProj[2].w, ffpVs.ffpWorldViewProj[3].w), "
           "inPosition);\n";
    out << "  }\n";
    out << "  float dxmt9_cameraNormalLength = length(dxmt9_cameraNormal);\n";
    out << "  float3 dxmt9_cameraUnitNormal = dxmt9_cameraNormalLength > 1.0e-8f"
           " ? dxmt9_cameraNormal / dxmt9_cameraNormalLength"
           " : float3(0.0f);\n";
    out << "  out.position = clip;\n";
    out << "  out.position.xy += ffpVs.halfPixelFixup * out.position.w;\n";
    if (shaders::vsoutEmitColor(context.vsOutLayout) && layout->hasDiffuse) {
      out << "  out.color = "
          << (useStageIn ? shaders::emitStageInToFloat4Expr(layout->diffuseType, "stageIn.aDiffuse")
                         : rawPullFloat4Expr(layout->diffuseType, layout->diffuseStream,
                                             layout->diffuseOffset))
          << ";\n";
    } else if (shaders::vsoutEmitColor(context.vsOutLayout)) {
      out << "  out.color = float4(1.0);\n";
    }
    const bool emitInSpecular =
        layout->hasSpecular && (shaders::vsoutEmitSecondaryColor(context.vsOutLayout) ||
                                shaders::vsoutEmitFogFactor(context.vsOutLayout));
    if (emitInSpecular) {
      out << "  float4 dxmt9_inSpecular = "
          << (useStageIn
                  ? shaders::emitStageInToFloat4Expr(layout->specularType, "stageIn.aSpecular")
                  : rawPullFloat4Expr(layout->specularType, layout->specularStream,
                                      layout->specularOffset))
          << ";\n";
    }
    if (shaders::vsoutEmitSecondaryColor(context.vsOutLayout) && layout->hasSpecular) {
      out << "  out.secondaryColor = dxmt9_inSpecular;\n";
    } else if (shaders::vsoutEmitSecondaryColor(context.vsOutLayout)) {
      out << "  out.secondaryColor = float4(0.0);\n";
    }
    out << "  float3 dxmt9_lightingNormal = "
        << (key.normalizeNormals ? "dxmt9_cameraUnitNormal" : "dxmt9_cameraNormal") << ";\n";
    emitStageTexcoords(out);
    if (shaders::vsoutEmitFogFactor(context.vsOutLayout)) {
      out << "  float dxmt9_fogDepth = ffpVs.rangeFog != 0u ? length(dxmt9_cameraPosition.xyz) : "
             "fabs(dxmt9_cameraPosition.z);\n";
      out << "  float dxmt9_appFog = " << (layout->hasSpecular ? "dxmt9_inSpecular.a" : "1.0f")
          << ";\n";
      out << "  out.fogFactor = (ffpVs.fogMode >= 1u && ffpVs.fogMode <= 3u)\n";
      out << "      ? dxmt9_compute_fog_factor(ffpVs.fogMode, dxmt9_fogDepth,\n";
      out << "                                 ffpVs.fogStart, ffpVs.fogEnd,\n";
      out << "                                 ffpVs.fogDensity)\n";
      out << "      : dxmt9_appFog;\n";
    }
    if (shaders::vsoutEmitPointSize(context.vsOutLayout)) {
      if (layout->hasPointSize) {
        if (useStageIn) {
          out << "  float dxmt9_pointSize = ("
              << shaders::emitStageInToFloat4Expr(layout->pointSizeType, "stageIn.aPointSize")
              << ").x;\n";
        } else {
          out << "  float dxmt9_pointSize = ("
              << rawPullFloat4Expr(layout->pointSizeType, layout->pointSizeStream,
                                   layout->pointSizeOffset)
              << ").x;\n";
        }
      } else {
        out << "  float dxmt9_pointSize = ffpVs.pointSize;\n";
      }
      if (shaders::generated::pointScaleActive(layout->preTransformed, key.pointScaleEnable)) {
        // size = pointSize * rsqrt(A + B*d + C*d^2), d = length(view-space pos)
        out << "  float dxmt9_pointDist = length(dxmt9_cameraPosition.xyz);\n";
        out << "  float dxmt9_pointAtten = ffpVs.pointScaleA + ffpVs.pointScaleB * dxmt9_pointDist "
               "+ ffpVs.pointScaleC * dxmt9_pointDist * dxmt9_pointDist;\n";
        out << "  dxmt9_pointSize = dxmt9_pointSize * ffpVs.viewportSize.y * rsqrt(max(dxmt9_pointAtten, 1.0e-6f));\n";
      }
      out << "  out.pointSize = clamp(dxmt9_pointSize, ffpVs.pointSizeMin, ffpVs.pointSizeMax);\n";
    }
  } else {
    emitVertexSig(/*withStream=*/false, /*withStageIn=*/false);
    out << "  (void)vsConsts; (void)drawVolatile;\n";
    out << "  VSOut out;\n";
    out << "  float2 p[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };\n";
    out << "  out.position = float4(p[vid % 3], 0.0, 1.0);\n";
    out << "  out.position.xy += ffpVs.halfPixelFixup * out.position.w;\n";
    if (shaders::vsoutEmitColor(context.vsOutLayout)) {
      out << "  out.color = float4(1.0);\n";
    }
    if (shaders::vsoutEmitSecondaryColor(context.vsOutLayout)) {
      out << "  out.secondaryColor = float4(0.0);\n";
    }
    out << "  float3 dxmt9_lightingNormal = float3(0.0f);\n";
    // Fallback (no vertex layout) path: emit a zero camera position so
    // Point/Spot lighting (D3D9 §B.5) compiles even when no real
    // geometry stream is bound.
    out << "  float4 dxmt9_cameraPosition = float4(0.0f, 0.0f, 0.0f, 1.0f);\n";
    if (shaders::vsoutEmitTexcoord(context.vsOutLayout, 0u)) {
      const std::uint8_t w0 = shaders::vsoutTexcoordWidth(context.vsOutLayout, 0u);
      out << "  out.texcoord0 = float4(float2(vid & 1u, (vid >> 1u) & 1u), 0.0f, 1.0f)"
          << shaders::vsoutTexcoordSwizzle(w0) << ";\n";
    }
    for (size_t i = 1; i < kMaxTextureStages; ++i) {
      if (!shaders::vsoutEmitTexcoord(context.vsOutLayout, i)) continue;
      const std::uint8_t wi = shaders::vsoutTexcoordWidth(context.vsOutLayout, i);
      if (shaders::vsoutEmitTexcoord(context.vsOutLayout, 0u)) {
        const std::uint8_t w0 = shaders::vsoutTexcoordWidth(context.vsOutLayout, 0u);
        out << "  out.texcoord" << i << " = ("
            << shaders::vsoutWidenTexcoordExpr("out.texcoord0", w0) << ")"
            << shaders::vsoutTexcoordSwizzle(wi) << ";\n";
      } else {
        out << "  out.texcoord" << i << " = float4(0.0f, 0.0f, 0.0f, 1.0f)"
            << shaders::vsoutTexcoordSwizzle(wi) << ";\n";
      }
    }
    if (shaders::vsoutEmitFogFactor(context.vsOutLayout)) {
      out << "  out.fogFactor = 1.0;\n";
    }
    if (shaders::vsoutEmitPointSize(context.vsOutLayout)) {
      out << "  out.pointSize = clamp(ffpVs.pointSize, ffpVs.pointSizeMin, ffpVs.pointSizeMax);\n";
    }
  }
  const std::string lightingDiffuseExpr =
      shaders::vsoutEmitColor(context.vsOutLayout)
          ? std::string("out.color")
          : ((layout && !layout->preTransformed && layout->hasDiffuse)
                 ? (useStageIn
                        ? shaders::emitStageInToFloat4Expr(layout->diffuseType, "stageIn.aDiffuse")
                        : rawPullFloat4Expr(layout->diffuseType, layout->diffuseStream,
                                            layout->diffuseOffset))
                 : std::string("float4(1.0)"));
  const std::string lightingSpecularExpr =
      shaders::vsoutEmitSecondaryColor(context.vsOutLayout)
          ? std::string("out.secondaryColor")
          : ((layout && !layout->preTransformed && layout->hasSpecular)
                 ? (useStageIn ? shaders::emitStageInToFloat4Expr(layout->specularType,
                                                                  "stageIn.aSpecular")
                               : rawPullFloat4Expr(layout->specularType, layout->specularStream,
                                                   layout->specularOffset))
                 : std::string("float4(0.0)"));
  emitLightingBlock(out, key, context.vsOutLayout, layout && layout->preTransformed,
                    layout && layout->hasDiffuse, layout && layout->hasSpecular,
                    lightingDiffuseExpr, lightingSpecularExpr);
  if (activeClipCount == 1u) {
    const u32 p = static_cast<u32>(std::countr_zero(activeClipMask));
    out << "  out.clipDistance0 = ((ffpVs.clipPlaneMask & (1u << " << p
        << "u)) != 0u) ? dot(ffpVs.clipPlanes[" << p << "u], out.position) : 1.0f;\n";
  } else if (activeClipCount >= 2u) {
    out << "  for (uint i = 0u; i < 6u; ++i) {\n";
    out << "    out.clipDistance[i] = ((ffpVs.clipPlaneMask & (1u << i)) != 0u) "
           "? dot(ffpVs.clipPlanes[i], out.position) : 1.0f;\n";
    out << "  }\n";
  }
  out << "  return out;\n";
  out << "}\n";
  out << "// ffp vertex hash " << key.hash << "\n";
  return out.str();
}

std::string makeFfpPixelSource(const FfpPixelKey& key,
                               const drawshader::ShaderSourceContext& context) {
  std::ostringstream out;
  std::vector<size_t> sampledStages;
  sampledStages.reserve(kMaxTextureStages);
  bool hasEnabledStages = false;
  for (size_t stage = 0; stage < kMaxTextureStages; ++stage) {
    if (key.stages[stage].colorOp == static_cast<u32>(TextureOp::Disable)) {
      break;
    }
    hasEnabledStages = true;
    if (context.textures[stage]) {
      sampledStages.push_back(stage);
    }
  }
  const bool hasTextureParams = !sampledStages.empty();
  // D3DSAMP_MIPMAPLODBIAS (gap_d3d9 B.3) PSO-variant gate: only when the variant
  // key flagged a non-zero sampler LOD bias do we declare the slot-4
  // SamplerLodBias uniform and thread bias() through the stage samples. When
  // clear (the common case) the emitted MSL is byte-identical to the
  // pre-MIPMAPLODBIAS plain-sample form, and the encoder skips the slot-4 bind
  // on the same predicate. Only meaningful on a textured fragment.
  const bool emitLodBias = context.samplerLodBias && hasTextureParams;
  // Per-stage bias() argument appended to a sample() call, or empty when the
  // gate is clear. Keeping this in one place keeps every sample site in sync
  // with the slot-4 param emit decision.
  const auto biasArg = [&](size_t stage) -> std::string {
    if (!emitLodBias) {
      return std::string();
    }
    return ", bias(samplerLodBias.bias[" + std::to_string(stage) + "])";
  };
  const bool fcEnabled = context.useFunctionConstants;
  const bool fcFogEligible =
      fcEnabled && (key.fogMode != FogMode::None || context.fogActive) &&
      shaders::vsoutEmitFogFactor(context.vsOutLayout);
  const bool emitFog = !context.stripFogForDebug;
  const bool emitAlphaTest =
      (fcEnabled || context.alphaTestActive) && !context.stripAlphaTestForDebug;
  const bool emitSampleMask = context.sampleCount > 1u && context.multisampleMaskActive;
  shaders::ShaderPreludeOptions preludeOptions{};
  preludeOptions.withClipDistances = false;
  preludeOptions.flatColor = key.flatShading || context.flatShading;
  preludeOptions.flatSecondaryColor = key.flatShading || context.flatShading;
  preludeOptions.vsOutLayout = context.vsOutLayout;
  out << shaders::makeShaderPrelude(preludeOptions);
  emitFfpTextureOpHelper(out);
  const bool halfColor0 = (context.halfColorOutputMask & 1u) != 0u;
  out << "struct FfpFsOut {\n";
  out << "  " << (halfColor0 ? "half4" : "float4") << " color [[color(0)]];\n";
  if (emitSampleMask) {
    out << "  uint sampleMask [[sample_mask]];\n";
  }
  out << "};\n";
  if (emitSampleMask) {
    out << "inline FfpFsOut dxmt9_make_ffp_fs_out(float4 color, uint sampleMask) {\n";
    out << "  FfpFsOut result;\n";
    out << "  result.color = " << (halfColor0 ? "half4(color)" : "color") << ";\n";
    out << "  result.sampleMask = sampleMask;\n";
    out << "  return result;\n";
    out << "}\n";
  } else {
    out << "inline FfpFsOut dxmt9_make_ffp_fs_out(float4 color) {\n";
    out << "  FfpFsOut result;\n";
    out << "  result.color = " << (halfColor0 ? "half4(color)" : "color") << ";\n";
    out << "  return result;\n";
    out << "}\n";
  }
  const auto emitFfpReturnOut = [&](const std::string& colorExpr) {
    if (emitSampleMask) {
      out << "  return dxmt9_make_ffp_fs_out(" << colorExpr << ", fsVolatile.sampleMask);\n";
    } else {
      out << "  return dxmt9_make_ffp_fs_out(" << colorExpr << ");\n";
    }
  };
  // D3DSAMP_MIPMAPLODBIAS (gap_d3d9 B.3): per-sampler mip LOD bias is applied
  // at sample time via `texture.sample(..., bias(b))`; Metal samplers carry no
  // LOD-bias field. The bias rides a dedicated fragment uniform bound at slot 4
  // (host struct dxmt9::state::SamplerLodBias). Declared inline here — byte
  // identical float[8] — so the shared prelude stays untouched. PSO-variant
  // gated: only emitted when some active sampler carries a non-zero LOD bias.
  if (emitLodBias) {
    out << "struct SamplerLodBias {\n";
    out << "  float bias[" << kMaxFragmentSamplers << "];\n";
    out << "};\n";
  }
  if (fcEnabled) {
    out << "constant uint dxmt9_fc_alpha_test [[function_constant(1)]];\n";
    out << "constant uint dxmt9_fc_fog [[function_constant(2)]];\n";
  }
  if (context.x8AlphaOneTextureMask != 0u) {
    out << "inline float4 dxmt9_x8_alpha_one(float4 color) {\n";
    out << "  color.a = 1.0f;\n";
    out << "  return color;\n";
    out << "}\n";
  }
  if (context.floatRtOneFillPacked != 0u) {
    out << "inline float4 dxmt9_r_one_fill(float4 color) {\n";
    out << "  return float4(color.r, 1.0f, 1.0f, 1.0f);\n";
    out << "}\n";
    out << "inline float4 dxmt9_rg_one_fill(float4 color) {\n";
    out << "  return float4(color.r, color.g, 1.0f, 1.0f);\n";
    out << "}\n";
  }
  // POINTSPRITEENABLE: per D3D9, the FFP point primitive emits an
  // auto-generated [0,1]² texcoord at every fragment. Metal exposes the
  // same value via the [[point_coord]] attribute. We bind it as a
  // separate FS input only when the variant key calls for it -- adding
  // an unused [[point_coord]] would cost a function-constant slot
  // without value.
  const auto emitPointCoordParam = [&]() {
    if (key.pointSpriteEnable) {
      out << ", float2 dxmt9_pointCoord [[point_coord]]";
    }
  };
  // H228 — the FsVolatile immediate param travels with the alpha-test tail
  // (struct declared in the shared prelude; fragment buffer 5 mirrors the
  // vertex DrawVolatile lane and stays direct in every argbuf mode).
  const auto emitFsVolatileParam = [&]() {
    out << ", constant FsVolatile& fsVolatile [[buffer(5)]]";
  };
  const auto fusedTileSlotForStage = [&](size_t stage) -> std::optional<u8> {
    for (size_t ti = 0u; ti < context.fusedTileInputSamplers.size(); ++ti) {
      if (context.fusedTileInputSamplers[ti] == stage && context.fusedTileLogicalSlots[ti] < 8u) {
        return context.fusedTileLogicalSlots[ti];
      }
    }
    return std::nullopt;
  };
  const auto emitFusedTileParams = [&]() {
    std::array<bool, 8> emittedSlot{};
    for (size_t ti = 0u; ti < context.fusedTileInputSamplers.size(); ++ti) {
      const u8 samp = context.fusedTileInputSamplers[ti];
      const u8 slot = context.fusedTileLogicalSlots[ti];
      if (samp < core::kMaxFragmentSamplers && slot < 8u && !emittedSlot[slot]) {
        emittedSlot[slot] = true;
        const bool tileIsHalf = (slot == 0u && halfColor0);
        out << ", " << (tileIsHalf ? "half4 " : "float4 ") << "dxmt9_tile_color_in_"
            << static_cast<u32>(slot) << " [[color(" << static_cast<u32>(slot) << ")]]";
      }
    }
  };
  if (hasTextureParams) {
    out << "fragment FfpFsOut dxmt9_fs(VSOut in [[stage_in]], "
           "constant PsConsts& psConsts [[buffer(0)]], "
           "constant FfpPsConsts& ffpPs [[buffer(3)]]";
    emitPointCoordParam();
    emitFusedTileParams();
    for (size_t i = 0; i < sampledStages.size(); ++i) {
      const size_t stage = sampledStages[i];
      if (fusedTileSlotForStage(stage).has_value()) {
        continue;
      }
      out << ", ";
      const bool depthTexture = (context.sampledDepthTextureMask & (1u << stage)) != 0u;
      const auto samplerKind = shaders::generated::resolveFfpSamplerKind(key.stages[stage].texType);
      const char* mslTexType =
          depthTexture                                                 ? "depth2d<float> tex"
          : samplerKind == shaders::generated::FfpSamplerKind::TexCube ? "texturecube<float> tex"
          : samplerKind == shaders::generated::FfpSamplerKind::Tex3D   ? "texture3d<float> tex"
                                                                       : "texture2d<float> tex";
      out << mslTexType << stage << " [[texture(" << stage << ")]], sampler samp" << stage
          << " [[sampler(" << stage << ")]]";
    }
    if (emitLodBias) {
      out << ", constant SamplerLodBias& samplerLodBias [[buffer(4)]]";
    }
    emitFsVolatileParam();
    out << ") {\n";
    out << "  (void)psConsts;\n";
  } else {
    out << "fragment FfpFsOut dxmt9_fs(VSOut in [[stage_in]], "
           "constant PsConsts& psConsts [[buffer(0)]], "
           "constant FfpPsConsts& ffpPs [[buffer(3)]]";
    emitPointCoordParam();
    emitFusedTileParams();
    emitFsVolatileParam();
    out << ") {\n";
    out << "  (void)psConsts;\n";
    if (key.pointSpriteEnable) {
      // Untextured sprite-enabled FS never reads point_coord; keep the
      // attribute on the entry-point signature for variant-key parity
      // with the textured form and suppress the unused-param warning.
      out << "  (void)dxmt9_pointCoord;\n";
    }
  }
  if (!emitAlphaTest && !emitSampleMask) {
    out << "  (void)fsVolatile;\n";
  }
  if (::dxmt9::debug::forceFragmentShaderColor()) {
    emitFfpReturnOut("float4(1.0f, 0.0f, 1.0f, 1.0f)");
    out << "}\n";
    out << "// ffp pixel hash " << key.hash << "\n";
    return out.str();
  }
  out << "  float4 color = in.color;\n";
  out << "  float4 current = color;\n";
  out << "  float4 diffuse = in.color;\n";
  out << "  float4 specular = in.secondaryColor;\n";
  out << "  float4 tfactor = ffpPs.textureFactor;\n";
  out << "  float4 temp = float4(0.0);\n";
  const auto sampleExpr = [&](size_t stage, std::string coord) {
    if (const auto tileSlot = fusedTileSlotForStage(stage); tileSlot.has_value()) {
      std::string sample = "dxmt9_tile_color_in_" + std::to_string(static_cast<u32>(*tileSlot));
      if (*tileSlot == 0u && halfColor0) {
        sample = "float4(" + sample + ")";
      }
      if ((context.x8AlphaOneTextureMask & (1u << stage)) != 0u) {
        sample = "dxmt9_x8_alpha_one(" + sample + ")";
      }
      if (stage < kMaxTextureStages && (context.fetch4SamplerMask & (1u << stage)) == 0u) {
        const u32 floatFill =
            static_cast<u32>((context.floatRtOneFillPacked >> (stage * 2u)) & 0x3ull);
        if (floatFill == 1u) {
          sample = "dxmt9_r_one_fill(" + sample + ")";
        } else if (floatFill == 2u) {
          sample = "dxmt9_rg_one_fill(" + sample + ")";
        }
      }
      return sample;
    }
    if (context.forceTextureWhiteForDebug ||
        (context.forceSampledDepthWhiteForDebug && stage < kMaxTextureStages &&
         (context.sampledDepthTextureMask & (1u << stage)) != 0u)) {
      return std::string("float4(1.0f)");
    }
    std::string sample;
    if (stage < kMaxTextureStages && (context.fetch4SamplerMask & (1u << stage)) != 0u) {
      const auto texture = "tex" + std::to_string(stage);
      sample = texture + ".gather(samp" + std::to_string(stage) + ", " + coord +
               " + float2(0.498046875f) / float2(" + texture + ".get_width(), " + texture +
               ".get_height()), int2(0), component::x).zxyw";
    } else {
      sample = "tex" + std::to_string(stage) + ".sample(samp" + std::to_string(stage) + ", " +
               coord + biasArg(stage) + ")";
      if ((context.sampledDepthTextureMask & (1u << stage)) != 0u) {
        // Metal depth textures return a scalar; D3D9 texture operations expose
        // a float4 register value, so widen before the fixed-function combine.
        sample = "float4(float3(" + sample + "), 1.0f)";
      }
    }
    if ((context.x8AlphaOneTextureMask & (1u << stage)) != 0u) {
      sample = "dxmt9_x8_alpha_one(" + sample + ")";
    }
    if (stage < kMaxTextureStages && (context.fetch4SamplerMask & (1u << stage)) == 0u) {
      const u32 floatFill = static_cast<u32>((context.floatRtOneFillPacked >> (stage * 2u)) & 0x3ull);
      if (floatFill == 1u) {
        sample = "dxmt9_r_one_fill(" + sample + ")";
      } else if (floatFill == 2u) {
        sample = "dxmt9_rg_one_fill(" + sample + ")";
      }
    }
    return sample;
  };
  if (hasEnabledStages) {
    for (size_t stage = 0; stage < kMaxTextureStages; ++stage) {
      const auto& stageKey = key.stages[stage];
      if (stageKey.colorOp == static_cast<u32>(TextureOp::Disable)) {
        break;
      }
      const bool hasTexture = context.textures[stage];
      // FFP texcoord routing: the FFP vertex shader has already resolved
      // TSS_TEXCOORDINDEX *and* applied the per-stage texture-transform
      // matrix into `out.texcoord<stage>`. The fragment shader therefore
      // samples stage N at `in.texcoord<stage>` -- routing by
      // `stageKey.texCoordIndex` here would silently bypass the matrix
      // whenever TCI != stage (e.g. Wine `test_texcoordindex` /
      // conf-d3d9-intent-probe `texcoord-index-matrix`: TCI=1 + TEXTURE0
      // transform on stage 0). The vertex shader also enforces "matrix
      // off => identity passthrough", so the FS read collapses to the
      // selected input slot when TTFF=DISABLE (the 14 non-matrix probe
      // cases that were already passing).
      const u32 coordIndex = static_cast<u32>(stage);
      const auto samplerKind = shaders::generated::resolveFfpSamplerKind(stageKey.texType);
      const bool is3dCoord = samplerKind != shaders::generated::FfpSamplerKind::Tex2D;
      const u32 prevColorOp = stage > 0u ? key.stages[stage - 1u].colorOp : 0u;
      const auto bumpMode =
          shaders::generated::resolveFfpStageBumpMode(static_cast<u32>(stage), prevColorOp);
      const u32 projLane =
          drawshader::resolveProjectedDivisorLane(key.programmableVertexShader,
                                                  stageKey.texTransformFlags, stageKey.texType);
      if (hasTexture) {
        const std::string s = std::to_string(stage);
        if (key.pointSpriteEnable && bumpMode == shaders::generated::FfpStageBumpMode::None &&
            !is3dCoord) {
          out << "  float4 texColor" << stage << " = "
              << sampleExpr(stage, "float2(dxmt9_pointCoord)") << ";\n";
        } else {
          out << "  float4 stageCoord" << stage << " = dxmt9_select_texcoord(in, " << coordIndex
              << "u);\n";
          if (projLane != 0u) {
            const char* laneName = projLane == 1u ? "y" : (projLane == 2u ? "z" : "w");
            out << "  float stageProjQ" << stage << " = stageCoord" << stage << "." << laneName
                << ";\n";
            out << "  if (fabs(stageProjQ" << stage << ") > 1.0e-8f) {\n";
            out << "    stageCoord" << stage << ".xyz /= stageProjQ" << stage << ";\n";
            out << "  } else {\n";
            out << "    stageCoord" << stage << ".xyz = float3(0.0f);\n";
            out << "  }\n";
          }
          if (bumpMode != shaders::generated::FfpStageBumpMode::None) {
            // D3D9 FFP EMBM (FfpSemantics.lean, R-VERIF-27.4): stage S-1 holds
            // D3DTOP_BUMPENVMAP / BUMPENVMAPLUMINANCE, signed bump map V8U8 /
            // Q8W8V8U8 (RG8Snorm / RGBA8Snorm, already in [-1, 1]), and
            // BUMPENVMAT / BUMPENVLSCALE / BUMPENVLOFFSET. Stage S perturbs its
            // own sample coord by [M00*du + M10*dv, M01*du + M11*dv].
            const std::string bumpStage = std::to_string(stage - 1u);
            out << "  float2 bumpDelta" << stage << " = float2(ffpPs.bumpEnvMat[" << bumpStage
                << "].x * texColor" << bumpStage << ".r + ffpPs.bumpEnvMat[" << bumpStage
                << "].z * texColor" << bumpStage << ".g, ffpPs.bumpEnvMat[" << bumpStage
                << "].y * texColor" << bumpStage << ".r + ffpPs.bumpEnvMat[" << bumpStage
                << "].w * texColor" << bumpStage << ".g);\n";
            out << "  stageCoord" << stage << ".xy += bumpDelta" << stage << ";\n";
          }
          const std::string coordExpr = "stageCoord" + s + (is3dCoord ? ".xyz" : ".xy");
          out << "  float4 texColor" << stage << " = " << sampleExpr(stage, coordExpr) << ";\n";
          if (bumpMode == shaders::generated::FfpStageBumpMode::BumpEnvMapLuminance) {
            const std::string bumpStage = std::to_string(stage - 1u);
            out << "  float bumpLum" << stage << " = saturate(texColor" << bumpStage
                << ".b * ffpPs.bumpEnvLum[" << bumpStage << "].x + ffpPs.bumpEnvLum[" << bumpStage
                << "].y);\n";
            out << "  texColor" << stage << ".rgb *= bumpLum" << stage << ";\n";
          }
        }
      } else {
        out << "  float4 texColor" << stage << " = float4(1.0f);\n";
      }
      if (stageKey.colorOp == 22u || stageKey.colorOp == 23u) {
        // Bump-env stage only supplies texColor<stage> for stage + 1;
        // `current` and `temp` remain unchanged (D3D9 spec / FfpSemantics.lean).
        continue;
      }
      if (stage > 0u && key.stages[stage - 1u].colorOp == 17u) {
        out << "  texColor" << stage << ".rgb *= current.rgb;\n";
      }
      if (stage > 0u && key.stages[stage - 1u].alphaOp == 17u) {
        out << "  texColor" << stage << ".a *= current.a;\n";
      }
      out << "  float4 colorArg1_" << stage << " = dxmt9_select_texture_arg(" << stageKey.colorArg1
          << "u, current, diffuse, specular, texColor" << stage << ", tfactor, temp, "
          << "ffpPs.stageConstants[" << stage << "]);\n";
      out << "  float4 colorArg2_" << stage << " = dxmt9_select_texture_arg(" << stageKey.colorArg2
          << "u, current, diffuse, specular, texColor" << stage << ", tfactor, temp, "
          << "ffpPs.stageConstants[" << stage << "]);\n";
      // Third (triadic) argument — read by D3DTOP_MULTIPLYADD / D3DTOP_LERP.
      out << "  float4 colorArg0_" << stage << " = dxmt9_select_texture_arg(" << stageKey.colorArg0
          << "u, current, diffuse, specular, texColor" << stage << ", tfactor, temp, "
          << "ffpPs.stageConstants[" << stage << "]);\n";
      out << "  float4 stageResult" << stage << " = dxmt9_apply_ffp_texture_op(" << stageKey.colorOp
          << "u, colorArg1_" << stage << ", colorArg2_" << stage << ", colorArg0_" << stage
          << ", current, diffuse, texColor" << stage << ", tfactor);\n";
      if (stageKey.colorOp != 24u) {
        out << "  float4 alphaArg1_" << stage << " = dxmt9_select_texture_arg("
            << stageKey.alphaArg1 << "u, current, diffuse, specular, texColor" << stage
            << ", tfactor, temp, "
            << "ffpPs.stageConstants[" << stage << "]);\n";
        out << "  float4 alphaArg2_" << stage << " = dxmt9_select_texture_arg("
            << stageKey.alphaArg2 << "u, current, diffuse, specular, texColor" << stage
            << ", tfactor, temp, "
            << "ffpPs.stageConstants[" << stage << "]);\n";
        out << "  float4 alphaArg0_" << stage << " = dxmt9_select_texture_arg("
            << stageKey.alphaArg0 << "u, current, diffuse, specular, texColor" << stage
            << ", tfactor, temp, "
            << "ffpPs.stageConstants[" << stage << "]);\n";
        out << "  stageResult" << stage << ".a = dxmt9_apply_ffp_texture_op(" << stageKey.alphaOp
            << "u, alphaArg1_" << stage << ", alphaArg2_" << stage << ", alphaArg0_" << stage
            << ", current, diffuse, texColor" << stage << ", tfactor).a;\n";
      }
      if (stageKey.resultArg == 5u) {
        out << "  temp = stageResult" << stage << ";\n";
      } else {
        out << "  current = stageResult" << stage << ";\n";
      }
    }
    out << "  color = current;\n";
  }
  if (key.specularEnabled) {
    out << "  color.rgb = saturate(color.rgb + specular.rgb);\n";
  }
  // H228 — single-variant alpha test (gates hoisted above the entry-point
  // signature so the FsVolatile param and the tail stay in lockstep):
  // runtime-gated on the per-draw immediate, byte-identical comparison
  // semantics to the historical ffpPs.alphaTestFunc switch.
  if (emitAlphaTest) {
    if (fcEnabled) {
      out << "  if (dxmt9_fc_alpha_test != 0u) {\n";
      out << "    const uint alphaFunc = (dxmt9_fc_alpha_test == 8u) ? fsVolatile.alphaTest : "
             "dxmt9_fc_alpha_test;\n";
      out << "    if (alphaFunc != 0u) {\n";
      out << "      bool pass = true;\n";
      out << "      switch (alphaFunc) {\n";
      out << "        case 1u: pass = false; break;\n";
      out << "        case 2u: pass = color.a < fsVolatile.alphaRef; break;\n";
      out << "        case 3u: pass = color.a == fsVolatile.alphaRef; break;\n";
      out << "        case 4u: pass = color.a <= fsVolatile.alphaRef; break;\n";
      out << "        case 5u: pass = color.a > fsVolatile.alphaRef; break;\n";
      out << "        case 6u: pass = color.a != fsVolatile.alphaRef; break;\n";
      out << "        case 7u: pass = color.a >= fsVolatile.alphaRef; break;\n";
      out << "        case 8u: pass = true; break;\n";
      out << "        default: pass = true; break;\n";
      out << "      }\n";
      out << "      if (!pass) { discard_fragment(); }\n";
      out << "    }\n";
      out << "  }\n";
    } else {
      out << "  if (fsVolatile.alphaTest != 0u) {\n";
      out << "    bool pass = true;\n";
      out << "    switch (fsVolatile.alphaTest) {\n";
      out << "      case 1u: pass = false; break;\n";
      out << "      case 2u: pass = color.a < fsVolatile.alphaRef; break;\n";
      out << "      case 3u: pass = color.a == fsVolatile.alphaRef; break;\n";
      out << "      case 4u: pass = color.a <= fsVolatile.alphaRef; break;\n";
      out << "      case 5u: pass = color.a > fsVolatile.alphaRef; break;\n";
      out << "      case 6u: pass = color.a != fsVolatile.alphaRef; break;\n";
      out << "      case 7u: pass = color.a >= fsVolatile.alphaRef; break;\n";
      out << "      case 8u: pass = true; break;\n";
      out << "      default: pass = true; break;\n";
      out << "    }\n";
      out << "    if (!pass) { discard_fragment(); }\n";
      out << "  }\n";
    }
  }
  // H224 — the FfpPixelKey bakes a non-None fogMode whenever a fog
  // table/vertex mode render state is set even while D3DRS_FOGENABLE is off
  // (buildFfpPsConsts then uploads ffpPs.fogMode = 0 and dxmt9_apply_fog
  // no-ops at runtime). context.fogActive carries the resolved could-apply
  // predicate, so a fog-disabled draw now omits the call and its per-fragment
  // ffpPs.fog* loads entirely instead of runtime-gating them.
  if (emitFog && (fcFogEligible || context.fogActive)) {
    if (fcEnabled) {
      out << "  if (dxmt9_fc_fog != 0u) {\n";
      out << "    if (dxmt9_fc_fog == 4u) {\n";
      out << "      color = float4(mix(ffpPs.fogColor.rgb, color.rgb, saturate(in.fogFactor)), "
             "color.a);\n";
      out << "    } else if (dxmt9_fc_fog == 1u) {\n";
      out << "      float fogDepth = (ffpPs.fogSource == 2u) ? (1.0f / max(fabs(in.position.w), "
             "1.0e-8f)) : in.position.z;\n";
      out << "      float f = saturate(exp(-ffpPs.fogDensity * fogDepth));\n";
      out << "      color = float4(mix(ffpPs.fogColor.rgb, color.rgb, f), color.a);\n";
      out << "    } else if (dxmt9_fc_fog == 2u) {\n";
      out << "      float fogDepth = (ffpPs.fogSource == 2u) ? (1.0f / max(fabs(in.position.w), "
             "1.0e-8f)) : in.position.z;\n";
      out << "      float d = ffpPs.fogDensity * fogDepth;\n";
      out << "      float f = saturate(exp(-(d * d)));\n";
      out << "      color = float4(mix(ffpPs.fogColor.rgb, color.rgb, f), color.a);\n";
      out << "    } else if (dxmt9_fc_fog == 3u) {\n";
      out << "      float fogDepth = (ffpPs.fogSource == 2u) ? (1.0f / max(fabs(in.position.w), "
             "1.0e-8f)) : in.position.z;\n";
      out << "      float span = ffpPs.fogEnd - ffpPs.fogStart;\n";
      out << "      float f = fabs(span) < 1.0e-6f ? (fogDepth < ffpPs.fogEnd ? 1.0f : 0.0f)\n";
      out << "                                     : saturate((ffpPs.fogEnd - fogDepth) / span);\n";
      out << "      color = float4(mix(ffpPs.fogColor.rgb, color.rgb, f), color.a);\n";
      out << "    } else {\n";
      out << "      float fogDepth = (ffpPs.fogSource == 2u) ? (1.0f / max(fabs(in.position.w), "
             "1.0e-8f)) : in.position.z;\n";
      out << "      color = dxmt9_apply_fog(color, ffpPs, fogDepth, in.fogFactor);\n";
      out << "    }\n";
      out << "  }\n";
    } else {
      out << "  float fogDepth = (ffpPs.fogSource == 2u) ? (1.0f / max(fabs(in.position.w), "
             "1.0e-8f)) : in.position.z;\n";
      out << "  color = dxmt9_apply_fog(color, ffpPs, fogDepth, in.fogFactor);\n";
    }
  }
  emitFfpReturnOut("color");
  out << "}\n";
  out << "// ffp pixel hash " << key.hash << "\n";
  return out.str();
}

u32 computeVertexDeclStreamStride(const VertexDeclSnapshot& decl, u32 stream) {
  if (stream >= decl.streams.size()) {
    return 0;
  }
  if (decl.streams[stream].stride != 0) {
    return decl.streams[stream].stride;
  }
  u32 computedStride = 0;
  for (const auto& element : decl.elements) {
    if (element.stream != stream) {
      continue;
    }
    computedStride =
        std::max(computedStride, static_cast<u32>(element.offset + declTypeSize(element.type)));
  }
  return computedStride;
}

u32 computeVertexDeclStride(const VertexDeclSnapshot& decl) {
  return computeVertexDeclStreamStride(decl, 0);
}

u32 vertexShaderStreamBufferSlot(u32 stream) {
  return shaders::generated::ffpStreamBufferSlot(stream);
}

u64 hashVertexDeclaration(const VertexDeclSnapshot& decl) {
  u64 hash = 1469598103934665603ull;
  hash ^= decl.fvf;
  hash *= 1099511628211ull;
  for (const auto& stream : decl.streams) {
    hash ^= stream.stride;
    hash *= 1099511628211ull;
  }
  for (const auto& element : decl.elements) {
    hash ^= element.stream;
    hash *= 1099511628211ull;
    hash ^= element.offset;
    hash *= 1099511628211ull;
    hash ^= element.type;
    hash *= 1099511628211ull;
    hash ^= element.method;
    hash *= 1099511628211ull;
    hash ^= element.usage;
    hash *= 1099511628211ull;
    hash ^= element.usageIndex;
    hash *= 1099511628211ull;
  }
  return hash;
}

u64 hashVertexShaderInputLayout(const VertexShaderInputLayout& layout) {
  u64 hash = 1469598103934665603ull;
  hash ^= layout.stride;
  hash *= 1099511628211ull;
  hash ^= layout.streamMask;
  hash *= 1099511628211ull;
  for (const auto stride : layout.streamStrides) {
    hash ^= stride;
    hash *= 1099511628211ull;
  }
  for (const auto& input : layout.inputs) {
    hash ^= static_cast<u64>(input.valid);
    hash *= 1099511628211ull;
    hash ^= input.stream;
    hash *= 1099511628211ull;
    hash ^= input.offset;
    hash *= 1099511628211ull;
    hash ^= input.type;
    hash *= 1099511628211ull;
    hash ^= input.usage;
    hash *= 1099511628211ull;
    hash ^= input.usageIndex;
    hash *= 1099511628211ull;
  }
  return hash;
}

}  // namespace dxmt9::ffp
