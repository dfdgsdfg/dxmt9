#include "dxmt9_ffp_shaders.hpp"
#include "dxmt9_draw_shader.hpp"
#include "dxmt9_ffp_ir_lower.hpp"
#include "dxmt9_shader_runtime_msl.hpp"
#include "generated/dxmt9_shader_semantics_tables.generated.hpp"
#include "dxmt9_shader_sources.hpp"
#include "dxmt9_vertex_descriptor.hpp"
#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <sstream>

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
  hash ^= static_cast<u64>(layout.hasPosition1);
  hash *= 1099511628211ull;
  hash ^= static_cast<u64>(layout.hasNormal1);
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
  hash ^= layout.position1Stream;
  hash *= 1099511628211ull;
  hash ^= layout.normal1Stream;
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
  hash ^= layout.position1Offset;
  hash *= 1099511628211ull;
  hash ^= layout.normal1Offset;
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
  hash ^= layout.position1Type;
  hash *= 1099511628211ull;
  hash ^= layout.normal1Type;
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

bool useStrictFloatEmulation() noexcept {
  return util::generated::usesStrictFloatEmulation(
      static_cast<util::generated::FloatEmulationMode>(util::runtimeConfig().floatEmulation));
}

std::string makeFfpFallbackFullscreenVertexSource(const FfpVertexKey& key,
                                                  const drawshader::ShaderSourceContext& context) {
  const bool anyClipPlane =
      shaders::generated::ffpClipPlanesEnabled(key.clipPlaneMask, context.clipPlaneMask);
  const u32 activeClipMask =
      (key.clipPlaneMask | context.clipPlaneMask) & ((1u << core::kMaxClipPlanes) - 1u);
  const u32 activeClipCount = anyClipPlane ? static_cast<u32>(std::popcount(activeClipMask)) : 0u;
  shaders::ShaderPreludeOptions preludeOptions{};
  preludeOptions.withClipDistances = (activeClipCount != 0u);
  preludeOptions.withClipDistanceArray = (activeClipCount >= 2u);
  preludeOptions.vsOutLayout = context.vsOutLayout;
  std::ostringstream out;
  out << shaders::makeShaderPrelude(preludeOptions);
  out << "vertex VSOut dxmt9_vs(uint vid [[vertex_id]], "
         "constant VsConsts& vsConsts [[buffer(0)]], "
         "constant FfpVsConsts& ffpVs [[buffer(3)]], "
         "constant DrawVolatile& drawVolatile [[buffer(5)]]) {\n";
  out << "  (void)vsConsts; (void)ffpVs; (void)drawVolatile;\n";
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
      out << "  out.texcoord" << i << " = (" << shaders::vsoutWidenTexcoordExpr("out.texcoord0", w0)
          << ")" << shaders::vsoutTexcoordSwizzle(wi) << ";\n";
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
  out << "// decoded d3d hash " << key.hash << "\n";
  return out.str();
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
        case 17u:
          layout.hasPosition1 = true;
          layout.position1Stream = st;
          layout.position1Offset = element.offset;
          layout.position1Type = static_cast<u8>(element.type);
          layout.streamMask |= (1u << st);
          break;
        case 18u:
          layout.hasNormal1 = true;
          layout.normal1Stream = st;
          layout.normal1Offset = element.offset;
          layout.normal1Type = static_cast<u8>(element.type);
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
    const u32 weightCount =
        lastBetaIsIndices ? (posInfo->betaCount - 1u) : std::min<u32>(posInfo->betaCount, 4u);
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
  auto lowered = ir::lowerFfpVertexToSsaIr(key, context, /*allowDebugOverrides=*/true);
  if (lowered && ir::verifyIr(*lowered)) {
    ir::optimizeSsaIr(*lowered, ir::IrOptOptions{.fastMath = !useStrictFloatEmulation()});
    if (auto msl = ir::tryEmitRuntimeMsl(*lowered)) {
      return std::move(*msl);
    }
  }
  return makeFfpFallbackFullscreenVertexSource(key, context);
}

std::string makeFfpPixelSource(const FfpPixelKey& key,
                               const drawshader::ShaderSourceContext& context) {
  auto lowered = ir::lowerFfpPixelToSsaIr(key, context, /*allowDebugOverrides=*/true);
  if (lowered && ir::verifyIr(*lowered)) {
    ir::optimizeSsaIr(*lowered, ir::IrOptOptions{.fastMath = !useStrictFloatEmulation()});
    if (auto msl = ir::tryEmitRuntimeMsl(*lowered)) {
      return std::move(*msl);
    }
  }
  shaders::ShaderPreludeOptions preludeOptions{};
  preludeOptions.withClipDistances = false;
  preludeOptions.vsOutLayout = context.vsOutLayout;
  std::ostringstream out;
  out << shaders::makeShaderPrelude(preludeOptions);
  out << "struct FSOut { float4 color0 [[color(0)]]; };\n";
  out << "fragment FSOut dxmt9_fs(VSOut in [[stage_in]]) {\n";
  out << "  (void)in;\n";
  out << "  FSOut result;\n";
  out << "  result.color0 = float4(1.0f, 0.0f, 1.0f, 1.0f);\n";
  out << "  return result;\n";
  out << "}\n";
  out << "// decoded d3d hash " << key.hash << "\n";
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
