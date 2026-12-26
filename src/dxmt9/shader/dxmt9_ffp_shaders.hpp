#pragma once

// D3D9 fixed-function pipeline (FFP) shader generation + vertex layout
// decoding. Lifted out of backend_metal.mm to give the FFP pipeline a named
// home. The generators produce Metal Shading Language source for the
// auto-generated vertex and pixel shaders that D3D9 requires when the app
// has not set explicit shaders.

#include "dxmt9/core.hpp"
#include "dxmt9_vertex_descriptor.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dxmt9::drawshader {
struct ShaderSourceContext;
}

namespace dxmt9::ffp {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// D3D9 FVF bits + vertex-declaration usage/type codes. Previously duplicated
// as constexpr inside backend_metal.mm's anonymous namespace; centralized
// here so the FFP layout decoder + encoders share the definitions.
// D3D9 position mask spans bit 14 so D3DFVF_XYZW (0x4002) is distinguishable
// from plain D3DFVF_XYZ (0x0002). D3DFVF_LASTBETA_UBYTE4 / _D3DCOLOR
// modifiers live outside this mask in 0x1000 / 0x8000 and are decoded
// separately by the blend-indices reader.
inline constexpr u32 kFvfPositionMask = 0x400eu;
inline constexpr u32 kFvfXyz = 0x0002u;
inline constexpr u32 kFvfXyzrhw = 0x0004u;
inline constexpr u32 kFvfXyzB1 = 0x0006u;
inline constexpr u32 kFvfXyzB2 = 0x0008u;
inline constexpr u32 kFvfXyzB3 = 0x000au;
inline constexpr u32 kFvfXyzB4 = 0x000cu;
inline constexpr u32 kFvfXyzB5 = 0x000eu;
inline constexpr u32 kFvfXyzw = 0x4002u;
inline constexpr u32 kFvfNormal = 0x0010u;
inline constexpr u32 kFvfPSize = 0x0020u;
inline constexpr u32 kFvfDiffuse = 0x0040u;
inline constexpr u32 kFvfSpecular = 0x0080u;
inline constexpr u32 kFvfTexCountMask = 0x0f00u;
inline constexpr u32 kFvfTexCountShift = 8u;

inline constexpr u32 kD3DDeclTypeFloat1 = 0u;
inline constexpr u32 kD3DDeclTypeFloat2 = 1u;
inline constexpr u32 kD3DDeclTypeFloat3 = 2u;
inline constexpr u32 kD3DDeclTypeFloat4 = 3u;
inline constexpr u32 kD3DDeclTypeD3DColor = 4u;
inline constexpr u32 kD3DDeclTypeUByte4 = 5u;
inline constexpr u32 kD3DDeclTypeShort2 = 6u;
inline constexpr u32 kD3DDeclTypeShort4 = 7u;
inline constexpr u32 kD3DDeclTypeUByte4N = 8u;
inline constexpr u32 kD3DDeclTypeShort2N = 9u;
inline constexpr u32 kD3DDeclTypeShort4N = 10u;
inline constexpr u32 kD3DDeclTypeUShort2N = 11u;
inline constexpr u32 kD3DDeclTypeUShort4N = 12u;
inline constexpr u32 kD3DDeclTypeUDec3 = 13u;
inline constexpr u32 kD3DDeclTypeDec3N = 14u;
inline constexpr u32 kD3DDeclTypeFloat16_2 = 15u;
inline constexpr u32 kD3DDeclTypeFloat16_4 = 16u;
inline constexpr u32 kD3DDeclUsagePosition = 0u;
inline constexpr u32 kD3DDeclUsageBlendWeight = 1u;
inline constexpr u32 kD3DDeclUsageBlendIndices = 2u;
inline constexpr u32 kD3DDeclUsageNormal = 3u;
inline constexpr u32 kD3DDeclUsagePSize = 4u;
inline constexpr u32 kD3DDeclUsageTexcoord = 5u;
inline constexpr u32 kD3DDeclUsageTangent = 6u;
inline constexpr u32 kD3DDeclUsageBinormal = 7u;
inline constexpr u32 kD3DDeclUsageTessFactor = 8u;
inline constexpr u32 kD3DDeclUsagePositionT = 9u;
inline constexpr u32 kD3DDeclUsageColor = 10u;
inline constexpr u32 kD3DDeclUsageFog = 11u;
inline constexpr u32 kD3DDeclUsageDepth = 12u;
inline constexpr u32 kD3DDeclUsageSample = 13u;

// Decoded vertex layout (per-element stream + byte offsets) used by the FFP
// generator and Metal stage_in descriptor builder to emit attribute loads.
// Keyed by a vertex declaration snapshot or FVF code.
struct FixedFunctionVertexLayout {
  bool valid = false;
  bool preTransformed = false;
  u32 positionComponents = 0;
  bool hasDiffuse = false;
  bool hasSpecular = false;
  bool hasNormal = false;
  bool hasPosition1 = false;
  bool hasNormal1 = false;
  bool hasPointSize = false;
  bool hasBlendWeight = false;
  bool hasBlendIndices = false;
  bool blendIndicesIsD3dColor = false;
  std::array<bool, core::kMaxTextureStages> hasTexcoord{};
  std::array<u32, core::kMaxTextureStages> texcoordComponents{};
  u32 stride = 0;
  std::array<u32, core::kMaxStreams> streamStrides{};
  u32 streamMask = 0;
  u32 positionStream = 0;
  u32 diffuseStream = 0;
  u32 specularStream = 0;
  u32 normalStream = 0;
  u32 position1Stream = 0;
  u32 normal1Stream = 0;
  u32 pointSizeStream = 0;
  u32 blendWeightStream = 0;
  u32 blendIndicesStream = 0;
  std::array<u32, core::kMaxTextureStages> texcoordStream{};
  u32 positionOffset = 0;
  u32 diffuseOffset = 0;
  u32 specularOffset = 0;
  u32 normalOffset = 0;
  u32 position1Offset = 0;
  u32 normal1Offset = 0;
  u32 pointSizeOffset = 0;
  u32 blendWeightOffset = 0;
  u32 blendWeightComponents = 0;
  u32 blendIndicesOffset = 0;
  std::array<u32, core::kMaxTextureStages> texcoordOffset{};
  u8 positionType = static_cast<u8>(kD3DDeclTypeFloat3);
  u8 diffuseType = static_cast<u8>(kD3DDeclTypeD3DColor);
  u8 specularType = static_cast<u8>(kD3DDeclTypeD3DColor);
  u8 normalType = static_cast<u8>(kD3DDeclTypeFloat3);
  u8 position1Type = static_cast<u8>(kD3DDeclTypeFloat3);
  u8 normal1Type = static_cast<u8>(kD3DDeclTypeFloat3);
  u8 pointSizeType = static_cast<u8>(kD3DDeclTypeFloat1);
  u8 blendWeightType = static_cast<u8>(kD3DDeclTypeFloat1);
  u8 blendIndicesType = static_cast<u8>(kD3DDeclTypeUByte4);
  std::array<u8, core::kMaxTextureStages> texcoordType{};
  u64 hash = 0;
};

// StageIn PSO deduplication hash for FFP layouts: matches `layout.hash` on all
// structural fields (presence, streams, offsets, types) while omitting runtime
// stream strides (which Metal 4 supplies dynamically via setVertexBufferWithStride).
u64 hashFixedFunctionLayoutForStageIn(const FixedFunctionVertexLayout& layout) noexcept;

// Size in bytes of a D3D9 vertex-declaration element type. Returns 0 for
// unknown types (caller typically treats that as "skip").
u32 declTypeSize(u32 type);

// Combined stride computation for a single declaration stream: returns the
// declared stream stride if set, otherwise the maximum (offset + size) over all
// elements on that stream.
u32 computeVertexDeclStreamStride(const core::VertexDeclSnapshot& decl, u32 stream);

// Backward-compatible stream-0 stride helper.
u32 computeVertexDeclStride(const core::VertexDeclSnapshot& decl);

// Metal buffer slot used for a D3D vertex stream in generated programmable VS
// MSL. stream0 keeps the historical slot 1 contract; extra streams live above
// DrawVolatile slot 5 and below the argbuf slot 30.
u32 vertexShaderStreamBufferSlot(u32 stream);

// Per-input-register binding for the translated programmable vertex path.
struct VertexInputBinding {
  bool valid = false;
  u32 stream = 0;
  u32 offset = 0;
  u32 type = 0;
  u32 usage = 0;
  u32 usageIndex = 0;
};

// Decoded DCL declaration layout for a D3D9 programmable vertex shader.
// Populated by the shader translator; members indexed by D3DSPR_INPUT reg.
struct VertexShaderInputLayout {
  u32 stride = 0;
  std::array<u32, core::kMaxStreams> streamStrides{};
  u32 streamMask = 0;
  std::array<VertexInputBinding, 16> inputs{};
  u64 hash = 0;
};

u64 hashVertexShaderInputLayout(const VertexShaderInputLayout& layout);

// Hash the source/PSO shape of a D3D9 vertex declaration. Runtime stream
// buffer offsets are deliberately excluded; strides remain because
// multi-stream strides are emitted into programmable vertex-fetch MSL.
u64 hashVertexDeclaration(const core::VertexDeclSnapshot& decl);

// Decode a vertex declaration into a FixedFunctionVertexLayout.
// Returns nullopt if the declaration doesn't describe a position attribute
// recognizable as FFP (e.g., it's a programmable-pipeline decl).
std::optional<FixedFunctionVertexLayout> decodeFixedFunctionVertexLayout(
    const core::VertexDeclSnapshot& decl);

inline std::optional<u8> ffpNormal1AttrIndex(const FixedFunctionVertexLayout& layout) noexcept {
  if (!layout.hasBlendIndices) return static_cast<u8>(6u);
  if (!layout.hasBlendWeight) return static_cast<u8>(5u);
  if (!layout.hasPointSize) return static_cast<u8>(4u);
  for (int st = static_cast<int>(core::kMaxTextureStages) - 1; st >= 0; --st) {
    if (!layout.hasTexcoord[static_cast<std::size_t>(st)]) {
      return static_cast<u8>(7u + static_cast<u32>(st));
    }
  }
  return std::nullopt;
}

// Build hardware MTLVertexDescriptor spec for single- or multi-stream FFP
// layouts. Returns false when alignment, stride, frequency, or stream backing
// prevents [[stage_in]] execution.
inline bool buildFfpVertexDescriptorSpecInto(const FixedFunctionVertexLayout& layout,
                                             const shaders::VertexStreamRuntimeFacts& streamFacts,
                                             shaders::VertexDescriptorSpec& out) noexcept {
  if (!layout.valid) {
    return false;
  }
  out.attributeCount = 0u;
  out.layoutCount = 0u;
  // @formal-binding: domain=shader lean=Dxmt9Semantics.VertexSemantics
  const auto addAttr = [&](u8 attrIdx, u32 stream, u8 d3dType, u32 offset) noexcept -> bool {
    if (stream >= core::kMaxStreams) return false;
    u32 stStride = streamFacts.strides[stream];
    if (stStride == 0u) stStride = layout.streamStrides[stream];
    if (stStride == 0u && stream == 0u) stStride = layout.stride;
    const u32 freq = streamFacts.frequencies[stream];
    if (!shaders::generated::ffpStageInStreamEligible(
            stream, streamFacts.nonNullMask, streamFacts.validOffsetMask, stStride, freq)) {
      return false;
    }
    u8 stepFunc = shaders::kVertexStepPerVertex;
    u32 stepRate = 1u;
    if (!shaders::streamIsPerVertexStep(stream, freq)) {
      stepFunc = shaders::kVertexStepPerInstance;
      stepRate = freq & 0x3fffffffu;
    }
    const u8 bufSlot = static_cast<u8>(shaders::generated::ffpStreamBufferSlot(stream));
    return out.addAttributeAndLayout(attrIdx, bufSlot, d3dType, offset, stStride, stepFunc,
                                     stepRate);
  };
  const u8 posType = layout.positionType <= 16u
                         ? layout.positionType
                         : static_cast<u8>(layout.positionComponents == 4u ? kD3DDeclTypeFloat4
                                                                           : kD3DDeclTypeFloat3);
  if (!addAttr(0u, layout.positionStream, posType, layout.positionOffset)) {
    return false;
  }
  if (layout.hasNormal &&
      !addAttr(1u, layout.normalStream, layout.normalType, layout.normalOffset)) {
    return false;
  }
  if (layout.hasDiffuse &&
      !addAttr(2u, layout.diffuseStream, layout.diffuseType, layout.diffuseOffset)) {
    return false;
  }
  if (layout.hasSpecular &&
      !addAttr(3u, layout.specularStream, layout.specularType, layout.specularOffset)) {
    return false;
  }
  if (layout.hasPointSize &&
      !addAttr(4u, layout.pointSizeStream, layout.pointSizeType, layout.pointSizeOffset)) {
    return false;
  }
  if (layout.hasBlendWeight) {
    if (layout.blendWeightComponents == 0u || layout.blendWeightComponents > 4u) {
      return false;
    }
    const u8 bwType =
        layout.blendWeightType <= 16u
            ? layout.blendWeightType
            : static_cast<u8>(kD3DDeclTypeFloat1 + (layout.blendWeightComponents - 1u));
    if (!addAttr(5u, layout.blendWeightStream, bwType, layout.blendWeightOffset)) {
      return false;
    }
  }
  if (layout.hasBlendIndices) {
    // Preserve raw 8-bit integer indices for UBYTE4 and D3DCOLOR (swizzled in shader).
    const u8 biType = (layout.blendIndicesType == static_cast<u8>(kD3DDeclTypeD3DColor))
                          ? static_cast<u8>(kD3DDeclTypeUByte4)
                          : layout.blendIndicesType;
    if (!addAttr(6u, layout.blendIndicesStream, biType, layout.blendIndicesOffset)) {
      return false;
    }
  }
  for (u32 st = 0u; st < core::kMaxTextureStages; ++st) {
    if (!layout.hasTexcoord[st]) {
      continue;
    }
    const u32 comps = layout.texcoordComponents[st];
    if (comps == 0u || comps > 4u) {
      return false;
    }
    const u8 tcType = layout.texcoordType[st] <= 16u
                          ? layout.texcoordType[st]
                          : static_cast<u8>(kD3DDeclTypeFloat1 + (comps - 1u));
    if (!addAttr(static_cast<u8>(7u + st), layout.texcoordStream[st], tcType,
                 layout.texcoordOffset[st])) {
      return false;
    }
  }
  if (layout.hasPosition1 &&
      !addAttr(15u, layout.position1Stream, layout.position1Type, layout.position1Offset)) {
    return false;
  }
  if (layout.hasNormal1) {
    if (const auto n1Idx = ffpNormal1AttrIndex(layout)) {
      if (!addAttr(*n1Idx, layout.normal1Stream, layout.normal1Type, layout.normal1Offset)) {
        return false;
      }
    }
  }
  return out.attributeCount != 0u;
}

inline std::optional<shaders::VertexDescriptorSpec> buildFfpVertexDescriptorSpec(
    const FixedFunctionVertexLayout& layout,
    const shaders::VertexStreamRuntimeFacts& streamFacts) noexcept {
  shaders::VertexDescriptorSpec out{};
  if (!buildFfpVertexDescriptorSpecInto(layout, streamFacts, out)) {
    return std::nullopt;
  }
  return out;
}

inline shaders::VertexStreamRuntimeFacts makeSyntheticFfpStreamFacts(
    const FixedFunctionVertexLayout& layout, u32 stream0Stride, bool stream0NonNull,
    bool stream0OffsetAligned4) noexcept {
  shaders::VertexStreamRuntimeFacts facts{};
  const u32 mask = layout.streamMask ? layout.streamMask : 1u;
  facts.strides = layout.streamStrides;
  if (stream0Stride != 0u) facts.strides[0] = stream0Stride;
  if (stream0NonNull) facts.nonNullMask = mask;
  if (stream0OffsetAligned4) facts.validOffsetMask = mask;
  return facts;
}

inline bool buildFfpVertexDescriptorSpecInto(const FixedFunctionVertexLayout& layout,
                                             u32 stream0Stride, bool stream0NonNull,
                                             bool stream0OffsetAligned4,
                                             shaders::VertexDescriptorSpec& out) noexcept {
  if (!stream0NonNull || !stream0OffsetAligned4 || stream0Stride == 0u ||
      (stream0Stride % 4u) != 0u) {
    return false;
  }
  return buildFfpVertexDescriptorSpecInto(
      layout,
      makeSyntheticFfpStreamFacts(layout, stream0Stride, stream0NonNull, stream0OffsetAligned4),
      out);
}

inline std::optional<shaders::VertexDescriptorSpec> buildFfpVertexDescriptorSpec(
    const FixedFunctionVertexLayout& layout, u32 stream0Stride, bool stream0NonNull,
    bool stream0OffsetAligned4) noexcept {
  shaders::VertexDescriptorSpec out{};
  if (!buildFfpVertexDescriptorSpecInto(layout, stream0Stride, stream0NonNull,
                                        stream0OffsetAligned4, out)) {
    return std::nullopt;
  }
  return out;
}

// Expands a D3D9 FVF bitmask into canonical stream-0 VertexElement entries.
void expandFvfToVertexElements(std::uint32_t fvf, core::VertexElementArray& out);

// Generate Metal Shading Language source for the FFP vertex / pixel
// shaders keyed by (key, ShaderSourceContext). Outputs a complete standalone MSL
// translation unit that can be passed to metal_base::MtlDeviceRef::newLibraryFromSource.
std::string makeFfpVertexSource(const core::FfpVertexKey& key,
                                const drawshader::ShaderSourceContext& context);
std::string makeFfpPixelSource(const core::FfpPixelKey& key,
                               const drawshader::ShaderSourceContext& context);

}  // namespace dxmt9::ffp
