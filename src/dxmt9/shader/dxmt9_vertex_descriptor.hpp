#pragma once

#include "dxmt9/core.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>

namespace dxmt9::shaders {

enum class VertexAttrMetalFormat : std::uint8_t {
  Invalid = 0,
  Float,
  Float2,
  Float3,
  Float4,
  UChar4NormalizedBGRA,
  UChar4,
  Short2,
  Short4,
  UChar4Normalized,
  Short2Normalized,
  Short4Normalized,
  UShort2Normalized,
  UShort4Normalized,
  UInt,
  Int1010102Normalized,
  Half2,
  Half4,
};

struct VertexFormatMapping {
  VertexAttrMetalFormat metalFormat = VertexAttrMetalFormat::Invalid;
  std::uint8_t alignBytes = 4u;
  std::uint8_t byteSize = 0u;
  bool supported = false;
  const char* mslType = "float4";
  const char* mslConvertPrefix = "";
  const char* mslConvertSuffix = "";
};

constexpr VertexFormatMapping vertexFormatInfo(std::uint8_t d3dType) noexcept {
  switch (d3dType) {
    case 0u:  // FLOAT1
      return {VertexAttrMetalFormat::Float, 4u, 4u, true, "float", "float4(",
              ", 0.0f, 0.0f, 1.0f)"};
    case 1u:  // FLOAT2
      return {VertexAttrMetalFormat::Float2, 4u, 8u, true, "float2", "float4(", ", 0.0f, 1.0f)"};
    case 2u:  // FLOAT3
      return {VertexAttrMetalFormat::Float3, 4u, 12u, true, "float3", "float4(", ", 1.0f)"};
    case 3u:  // FLOAT4
      return {VertexAttrMetalFormat::Float4, 4u, 16u, true, "float4", "", ""};
    case 4u:  // D3DCOLOR
      return {VertexAttrMetalFormat::UChar4NormalizedBGRA, 1u, 4u, true, "float4", "", ""};
    case 5u:  // UBYTE4
      return {VertexAttrMetalFormat::UChar4, 1u, 4u, true, "uint4", "float4(", ")"};
    case 6u:  // SHORT2
      return {
          VertexAttrMetalFormat::Short2, 2u, 4u, true, "int2", "float4(float2(", "), 0.0f, 1.0f)"};
    case 7u:  // SHORT4
      return {VertexAttrMetalFormat::Short4, 2u, 8u, true, "int4", "float4(", ")"};
    case 8u:  // UBYTE4N
      return {VertexAttrMetalFormat::UChar4Normalized, 1u, 4u, true, "float4", "", ""};
    case 9u:  // SHORT2N
      return {VertexAttrMetalFormat::Short2Normalized,
              2u,
              4u,
              true,
              "float2",
              "float4(",
              ", 0.0f, 1.0f)"};
    case 10u:  // SHORT4N
      return {VertexAttrMetalFormat::Short4Normalized, 2u, 8u, true, "float4", "", ""};
    case 11u:  // USHORT2N
      return {VertexAttrMetalFormat::UShort2Normalized,
              2u,
              4u,
              true,
              "float2",
              "float4(",
              ", 0.0f, 1.0f)"};
    case 12u:  // USHORT4N
      return {VertexAttrMetalFormat::UShort4Normalized, 2u, 8u, true, "float4", "", ""};
    case 13u:  // UDEC3 — unpack 10/10/10 unsigned integer components with w = 1.0
      return {VertexAttrMetalFormat::UInt, 4u, 4u, true, "uint", "", ""};
    case 14u:  // DEC3N — Metal Int1010102Normalized populates .w from bits 30..31; override w = 1.0
      return {VertexAttrMetalFormat::Int1010102Normalized,
              4u,
              4u,
              true,
              "float4",
              "float4((",
              ").xyz, 1.0f)"};
    case 15u:  // FLOAT16_2
      return {
          VertexAttrMetalFormat::Half2, 2u, 4u, true, "half2", "float4(float2(", "), 0.0f, 1.0f)"};
    case 16u:  // FLOAT16_4
      return {VertexAttrMetalFormat::Half4, 2u, 8u, true, "half4", "float4(", ")"};
    default:
      return {};
  }
}

inline std::string emitStageInToFloat4Expr(std::uint8_t d3dType, const std::string& fieldExpr) {
  if (d3dType == 13u) {
    // UDEC3: 10-bit X, 10-bit Y, 10-bit Z unsigned integers, w = 1.0
    return "float4(float(" + fieldExpr + " & 0x3ffu), float((" + fieldExpr +
           " >> 10u) & 0x3ffu), float((" + fieldExpr + " >> 20u) & 0x3ffu), 1.0f)";
  }
  const auto info = vertexFormatInfo(d3dType);
  return std::string(info.mslConvertPrefix) + fieldExpr + info.mslConvertSuffix;
}

inline constexpr std::uint8_t kVertexStepPerVertex = 1u;
inline constexpr std::uint8_t kVertexStepPerInstance = 2u;

struct VertexAttributeDesc {
  std::uint8_t attrIndex = 0u;
  std::uint8_t bufferIndex = 0u;
  VertexAttrMetalFormat format = VertexAttrMetalFormat::Invalid;
  std::uint8_t d3dType = 0u;
  std::uint16_t offset = 0u;

  friend bool operator==(const VertexAttributeDesc&, const VertexAttributeDesc&) = default;
};

struct VertexBufferLayoutDesc {
  std::uint8_t bufferIndex = 0u;
  std::uint8_t stepFunction = kVertexStepPerVertex;
  std::uint32_t stride = 0u;
  std::uint32_t stepRate = 1u;

  friend bool operator==(const VertexBufferLayoutDesc&, const VertexBufferLayoutDesc&) = default;
};

struct VertexDescriptorSpec {
  std::uint8_t attributeCount = 0u;
  std::uint8_t layoutCount = 0u;
  std::array<VertexAttributeDesc, 16> attributes{};
  std::array<VertexBufferLayoutDesc, 16> layouts{};

  friend bool operator==(const VertexDescriptorSpec& lhs,
                         const VertexDescriptorSpec& rhs) noexcept {
    if (lhs.attributeCount != rhs.attributeCount || lhs.layoutCount != rhs.layoutCount) {
      return false;
    }
    for (std::uint8_t i = 0u; i < lhs.attributeCount; ++i) {
      if (lhs.attributes[i] != rhs.attributes[i]) return false;
    }
    for (std::uint8_t i = 0u; i < lhs.layoutCount; ++i) {
      if (lhs.layouts[i] != rhs.layouts[i]) return false;
    }
    return true;
  }

  std::uint64_t hash() const noexcept {
    constexpr std::uint64_t kFnvOffset = 1469598103934665603ull;
    constexpr std::uint64_t kFnvPrime = 1099511628211ull;
    auto mix = [](std::uint64_t h, std::uint64_t v) noexcept {
      h ^= v;
      return h * kFnvPrime;
    };
    std::uint64_t h = mix(kFnvOffset, attributeCount);
    h = mix(h, layoutCount);
    for (std::uint8_t i = 0; i < attributeCount; ++i) {
      const auto& a = attributes[i];
      h = mix(h, a.attrIndex);
      h = mix(h, a.bufferIndex);
      h = mix(h, static_cast<std::uint64_t>(a.format));
      h = mix(h, a.d3dType);
      h = mix(h, a.offset);
    }
    for (std::uint8_t i = 0; i < layoutCount; ++i) {
      const auto& l = layouts[i];
      h = mix(h, l.bufferIndex);
      h = mix(h, l.stepFunction);
      h = mix(h, l.stride);
      h = mix(h, l.stepRate);
    }
    return h;
  }

  bool addAttributeAndLayout(std::uint8_t attrIndex, std::uint8_t bufferIndex, std::uint8_t d3dType,
                             std::uint32_t offset, std::uint32_t streamStride,
                             std::uint8_t stepFunction, std::uint32_t stepRate) noexcept {
    const auto info = vertexFormatInfo(d3dType);
    if (!info.supported || attrIndex >= 16u || offset > 0xffffu || streamStride == 0u ||
        (streamStride % 4u) != 0u || (offset % info.alignBytes) != 0u ||
        offset + info.byteSize > streamStride || attributeCount >= attributes.size()) {
      return false;
    }
    attributes[attributeCount++] = VertexAttributeDesc{
        .attrIndex = attrIndex,
        .bufferIndex = bufferIndex,
        .format = info.metalFormat,
        .d3dType = d3dType,
        .offset = static_cast<std::uint16_t>(offset),
    };
    for (std::uint8_t i = 0; i < layoutCount; ++i) {
      if (layouts[i].bufferIndex == bufferIndex) {
        return layouts[i].stride == streamStride && layouts[i].stepFunction == stepFunction &&
               layouts[i].stepRate == stepRate;
      }
    }
    if (layoutCount >= layouts.size()) {
      return false;
    }
    layouts[layoutCount++] = VertexBufferLayoutDesc{
        .bufferIndex = bufferIndex,
        .stepFunction = stepFunction,
        .stride = streamStride,
        .stepRate = stepRate,
    };
    return true;
  }

  // Convert all validated buffer layouts to dynamic stride (`stride = 0` ->
  // `MTLBufferLayoutStrideDynamic`), decoupling PSO keys from per-draw strides
  // on Metal 4 (`MTL4ArgumentTable setAddress:attributeStride:atIndex:`).
  void enableDynamicStrides() noexcept {
    for (std::uint8_t i = 0; i < layoutCount; ++i) {
      layouts[i].stride = 0u;
    }
  }
};

struct VertexStreamRuntimeFacts {
  std::array<std::uint32_t, 16> strides{};
  std::array<std::uint32_t, 16> frequencies{};
  std::uint32_t validOffsetMask = 0xffffu;
  std::uint32_t nonNullMask = 0xffffu;
};

struct ProgrammableVertexDclSemantics {
  bool valid = false;
  bool indexedInputRead = false;
  std::uint16_t dclMask = 0u;
  std::uint16_t readMask = 0u;
  std::array<std::uint8_t, 16> usage{};
  std::array<std::uint8_t, 16> usageIndex{};

  bool operator==(const ProgrammableVertexDclSemantics& rhs) const noexcept {
    if (dclMask != rhs.dclMask || readMask != rhs.readMask || valid != rhs.valid ||
        indexedInputRead != rhs.indexedInputRead) {
      return false;
    }
    return std::memcmp(usage.data(), rhs.usage.data(), sizeof(usage)) == 0 &&
           std::memcmp(usageIndex.data(), rhs.usageIndex.data(), sizeof(usageIndex)) == 0;
  }
};

inline bool buildProgrammableVertexDescriptorSpecInto(const core::VertexDeclSnapshot& decl,
                                                      const ProgrammableVertexDclSemantics& vsSem,
                                                      const VertexStreamRuntimeFacts& facts,
                                                      bool indexed, std::int32_t baseVertex,
                                                      VertexDescriptorSpec& out) noexcept {
  if (!vsSem.valid || (indexed && baseVertex < 0) || (facts.frequencies[0] & 0x80000000u) != 0u) {
    return false;
  }
  out.attributeCount = 0u;
  out.layoutCount = 0u;
  const auto slotForStream = [](std::uint32_t stream) noexcept -> std::uint8_t {
    return static_cast<std::uint8_t>(stream == 0u ? 1u : 5u + stream);
  };
  std::uint32_t activeMask = vsSem.indexedInputRead
                                 ? static_cast<std::uint32_t>(vsSem.dclMask)
                                 : static_cast<std::uint32_t>(vsSem.dclMask & vsSem.readMask);
  while (activeMask != 0u) {
    const std::uint32_t regIdx = static_cast<std::uint32_t>(std::countr_zero(activeMask));
    activeMask &= activeMask - 1u;
    const core::VertexElement* matched = nullptr;
    for (const auto& el : decl.elements) {
      if (el.stream >= core::kMaxStreams) continue;
      if (el.usage == vsSem.usage[regIdx] && el.usageIndex == vsSem.usageIndex[regIdx]) {
        matched = &el;
        break;
      }
    }
    if (!matched) {
      continue;
    }
    const std::uint32_t stream = matched->stream;
    if ((facts.nonNullMask & (1u << stream)) == 0u ||
        (facts.validOffsetMask & (1u << stream)) == 0u) {
      return false;
    }
    std::uint32_t stride = facts.strides[stream];
    if (stride == 0u) {
      stride = decl.streams[stream].stride;
    }
    if (stride == 0u) {
      for (const auto& el : decl.elements) {
        if (el.stream == stream) {
          const auto sz = vertexFormatInfo(static_cast<std::uint8_t>(el.type)).byteSize;
          const std::uint32_t end = el.offset + sz;
          if (end > stride) stride = end;
        }
      }
    }
    std::uint8_t stepFunc = kVertexStepPerVertex;
    std::uint32_t stepRate = 1u;
    const std::uint32_t freq = facts.frequencies[stream];
    if (stream != 0u && (freq & 0x80000000u) != 0u) {
      const std::uint32_t div = freq & 0x3fffffffu;
      if (div == 0u) return false;
      stepFunc = kVertexStepPerInstance;
      stepRate = div;
    }
    if (!out.addAttributeAndLayout(static_cast<std::uint8_t>(regIdx), slotForStream(stream),
                                   static_cast<std::uint8_t>(matched->type), matched->offset,
                                   stride, stepFunc, stepRate)) {
      return false;
    }
  }
  return out.attributeCount != 0u;
}

inline std::optional<VertexDescriptorSpec> buildProgrammableVertexDescriptorSpec(
    const core::VertexDeclSnapshot& decl, const ProgrammableVertexDclSemantics& vsSem,
    const VertexStreamRuntimeFacts& facts, bool indexed, std::int32_t baseVertex) noexcept {
  VertexDescriptorSpec out{};
  if (!buildProgrammableVertexDescriptorSpecInto(decl, vsSem, facts, indexed, baseVertex, out)) {
    return std::nullopt;
  }
  return out;
}

}  // namespace dxmt9::shaders
