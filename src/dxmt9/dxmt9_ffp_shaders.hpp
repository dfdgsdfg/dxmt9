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

// Decoded vertex layout (per-element offsets into the single-stream buffer)
// used by the FFP generator to emit attribute loads. Keyed by a vertex
// declaration snapshot or FVF code.
struct FixedFunctionVertexLayout {
  bool valid = false;
  bool preTransformed = false;
  u32 positionComponents = 0;
  bool hasDiffuse = false;
  bool hasSpecular = false;
  bool hasNormal = false;
  bool hasPointSize = false;
  bool hasBlendWeight = false;
  bool hasBlendIndices = false;
  std::array<bool, core::kMaxTextureStages> hasTexcoord{};
  std::array<u32, core::kMaxTextureStages> texcoordComponents{};
  u32 stride = 0;
  u32 positionOffset = 0;
  u32 diffuseOffset = 0;
  u32 specularOffset = 0;
  u32 normalOffset = 0;
  u32 pointSizeOffset = 0;
  u32 blendWeightOffset = 0;
  u32 blendWeightComponents = 0;
  u32 blendIndicesOffset = 0;
  std::array<u32, core::kMaxTextureStages> texcoordOffset{};
  u64 hash = 0;
};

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

// Build hardware MTLVertexDescriptor spec for FFP stream-0 layouts. Returns false
// when alignment, stride, or stream backing prevents [[stage_in]] execution.
inline bool buildFfpVertexDescriptorSpec(const FixedFunctionVertexLayout& layout, u32 stream0Stride,
                                         bool stream0NonNull, bool stream0OffsetAligned4,
                                         shaders::VertexDescriptorSpec& out) noexcept {
  out = shaders::VertexDescriptorSpec{};
  if (!layout.valid || !stream0NonNull || !stream0OffsetAligned4 || stream0Stride == 0u ||
      (stream0Stride % 4u) != 0u) {
    return false;
  }
  const u8 posType =
      static_cast<u8>(layout.positionComponents == 4u ? kD3DDeclTypeFloat4 : kD3DDeclTypeFloat3);
  if (!out.addAttributeAndLayout(0u, 1u, posType, layout.positionOffset, stream0Stride,
                                 shaders::kVertexStepPerVertex, 1u)) {
    return false;
  }
  if (layout.hasNormal &&
      !out.addAttributeAndLayout(1u, 1u, static_cast<u8>(kD3DDeclTypeFloat3), layout.normalOffset,
                                 stream0Stride, shaders::kVertexStepPerVertex, 1u)) {
    return false;
  }
  if (layout.hasDiffuse && !out.addAttributeAndLayout(2u, 1u, static_cast<u8>(kD3DDeclTypeD3DColor),
                                                      layout.diffuseOffset, stream0Stride,
                                                      shaders::kVertexStepPerVertex, 1u)) {
    return false;
  }
  if (layout.hasSpecular &&
      !out.addAttributeAndLayout(3u, 1u, static_cast<u8>(kD3DDeclTypeD3DColor),
                                 layout.specularOffset, stream0Stride,
                                 shaders::kVertexStepPerVertex, 1u)) {
    return false;
  }
  if (layout.hasPointSize && !out.addAttributeAndLayout(4u, 1u, static_cast<u8>(kD3DDeclTypeFloat1),
                                                        layout.pointSizeOffset, stream0Stride,
                                                        shaders::kVertexStepPerVertex, 1u)) {
    return false;
  }
  if (layout.hasBlendWeight) {
    if (layout.blendWeightComponents == 0u || layout.blendWeightComponents > 4u) {
      return false;
    }
    const u8 bwType = static_cast<u8>(kD3DDeclTypeFloat1 + (layout.blendWeightComponents - 1u));
    if (!out.addAttributeAndLayout(5u, 1u, bwType, layout.blendWeightOffset, stream0Stride,
                                   shaders::kVertexStepPerVertex, 1u)) {
      return false;
    }
  }
  if (layout.hasBlendIndices &&
      !out.addAttributeAndLayout(6u, 1u, static_cast<u8>(kD3DDeclTypeUByte4),
                                 layout.blendIndicesOffset, stream0Stride,
                                 shaders::kVertexStepPerVertex, 1u)) {
    return false;
  }
  for (u32 st = 0u; st < core::kMaxTextureStages; ++st) {
    if (!layout.hasTexcoord[st]) {
      continue;
    }
    const u32 comps = layout.texcoordComponents[st];
    if (comps == 0u || comps > 4u) {
      return false;
    }
    const u8 tcType = static_cast<u8>(kD3DDeclTypeFloat1 + (comps - 1u));
    if (!out.addAttributeAndLayout(static_cast<u8>(7u + st), 1u, tcType, layout.texcoordOffset[st],
                                   stream0Stride, shaders::kVertexStepPerVertex, 1u)) {
      return false;
    }
  }
  return out.attributeCount > 0u;
}

// Generate Metal Shading Language source for the FFP vertex / pixel
// shaders keyed by (key, ShaderSourceContext). Outputs a complete standalone MSL
// translation unit that can be passed to WMT::Device::newLibraryFromSource.
std::string makeFfpVertexSource(const core::FfpVertexKey& key,
                                const drawshader::ShaderSourceContext& context);
std::string makeFfpPixelSource(const core::FfpPixelKey& key,
                               const drawshader::ShaderSourceContext& context);

// R-BACK-13.* — Apple-Silicon-only tile-stage FFP source generator.
// Mirrors makeFfpPixelSource but emits a tile-stage `[[kernel]]` that
// reads attachment color via `imageblock<>` (programmable blending) and
// writes back, executing fog blend / alpha-test / A2C without a fragment
// dispatch. R-BACK-13.7: FFP arithmetic is typed `float`, not `half`,
// to keep bit-identity with the portable path. The imageblock element
// type is selected by `colorAttachmentPixelFormat` — `half4` is permitted
// only for 8-bpc unorm formats whose attachment quantization already
// discards precision below `half`; wider formats use `float4`.
std::string makeFfpTilePixelSource(const core::FfpPixelKey& key,
                                   const drawshader::ShaderSourceContext& context,
                                   std::uint32_t colorAttachmentPixelFormat);

// Selector classification + counter wiring helpers (R-BACK-13.1..13.6).
// Pure value transforms; tested via tile_ffp_selector_spec without standing
// up a Metal device. Eligibility is observable as a discriminated value so
// the encoder can map it directly to the right counter.
enum class TileFfpEligibility : std::uint8_t {
  Eligible,
  IneligiblePrecision,
  IneligibleUnsupportedState,
};

// Classify an FFPKeyPS for tile-stage execution. Returns the reason class
// (R-BACK-13.3 conformance boundary). The selector lives in pure code so
// the encoder can reuse it on encoder-open and on mid-pass eligibility
// re-checks (R-BACK-13.6) without duplicating the rules.
TileFfpEligibility classifyTileFfpEligibility(const core::FfpPixelKey& key,
                                              float alphaTestRefNormalized,
                                              bool alphaToCoverageEnabled);

// True iff `format` is an 8-bit-per-channel attachment whose quantization
// already discards precision below `half`. R-BACK-13.7 permits `half4`
// imageblock declarations only on these formats.
bool tileFfpAttachmentAcceptsHalf(std::uint32_t pixelFormat);

}  // namespace dxmt9::ffp
