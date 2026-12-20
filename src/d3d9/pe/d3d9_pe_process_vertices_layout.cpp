#include "d3d9_pe_process_vertices_internal.hpp"
#include "wire/generated/d3d9_fvf_topology_tables.generated.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace dxmt9::d3d9::pe::process_vertices {

UINT vertexElementTypeSize(UINT type) noexcept {
  switch (type) {
    case D3DDECLTYPE_FLOAT1:
      return 4;
    case D3DDECLTYPE_FLOAT2:
      return 8;
    case D3DDECLTYPE_FLOAT3:
      return 12;
    case D3DDECLTYPE_FLOAT4:
      return 16;
    case D3DDECLTYPE_D3DCOLOR:
      return 4;
    case D3DDECLTYPE_UBYTE4:
      return 4;
    case D3DDECLTYPE_SHORT2:
      return 4;
    case D3DDECLTYPE_SHORT4:
      return 8;
    case D3DDECLTYPE_UBYTE4N:
      return 4;
    case D3DDECLTYPE_SHORT2N:
      return 4;
    case D3DDECLTYPE_SHORT4N:
      return 8;
    case D3DDECLTYPE_USHORT2N:
      return 4;
    case D3DDECLTYPE_USHORT4N:
      return 8;
    case D3DDECLTYPE_UDEC3:
      return 4;
    case D3DDECLTYPE_DEC3N:
      return 4;
    case D3DDECLTYPE_FLOAT16_2:
      return 4;
    case D3DDECLTYPE_FLOAT16_4:
      return 8;
    default:
      return 0;
  }
}

UINT fvfTexcoordBytes(DWORD fvf, UINT index) {
  return dxmt9::d3d9::generated::lookupFvfTexcoordFormat(fvf, index).byteSize;
}

bool processFvfXyzbPosition(DWORD positionMask) {
  const auto info = dxmt9::d3d9::generated::lookupFvfPosition(positionMask);
  return info.has_value() && info->betaCount > 0u;
}

UINT processTexDeclBytes(UINT type, bool /*destination*/) {
  switch (type) {
    case D3DDECLTYPE_FLOAT1:
      return 4u;
    case D3DDECLTYPE_FLOAT2:
      return 8u;
    case D3DDECLTYPE_FLOAT3:
      return 12u;
    case D3DDECLTYPE_FLOAT4:
      return 16u;
    case D3DDECLTYPE_D3DCOLOR:
      return 4u;
    case D3DDECLTYPE_UBYTE4:
    case D3DDECLTYPE_SHORT2:
    case D3DDECLTYPE_UBYTE4N:
    case D3DDECLTYPE_UDEC3:
    case D3DDECLTYPE_DEC3N:
    case D3DDECLTYPE_SHORT2N:
    case D3DDECLTYPE_USHORT2N:
    case D3DDECLTYPE_FLOAT16_2:
      return 4u;
    case D3DDECLTYPE_SHORT4:
    case D3DDECLTYPE_SHORT4N:
    case D3DDECLTYPE_USHORT4N:
    case D3DDECLTYPE_FLOAT16_4:
      return 8u;
    default:
      return 0u;
  }
}

UINT processFloatVectorDeclBytes(UINT type, bool allowTwoComponent) {
  switch (type) {
    case D3DDECLTYPE_FLOAT1:
      return allowTwoComponent ? 4u : 0u;
    case D3DDECLTYPE_FLOAT2:
      return allowTwoComponent ? 8u : 0u;
    case D3DDECLTYPE_FLOAT3:
      return 12u;
    case D3DDECLTYPE_FLOAT4:
      return 16u;
    case D3DDECLTYPE_SHORT2:
      return allowTwoComponent ? 4u : 0u;
    case D3DDECLTYPE_UBYTE4:
      return 4u;
    case D3DDECLTYPE_SHORT4:
      return 8u;
    case D3DDECLTYPE_DEC3N:
    case D3DDECLTYPE_UDEC3:
    case D3DDECLTYPE_UBYTE4N:
      return 4u;
    case D3DDECLTYPE_SHORT2N:
    case D3DDECLTYPE_USHORT2N:
    case D3DDECLTYPE_FLOAT16_2:
      return allowTwoComponent ? 4u : 0u;
    case D3DDECLTYPE_SHORT4N:
    case D3DDECLTYPE_USHORT4N:
    case D3DDECLTYPE_FLOAT16_4:
      return 8u;
    default:
      return 0u;
  }
}

UINT processGenericDeclBytes(UINT type) {
  if (type == D3DDECLTYPE_D3DCOLOR) return 4u;
  return processFloatVectorDeclBytes(type, true);
}

bool describeProcessDeclaration(IDirect3DVertexDeclaration9* declaration, FvfProcessLayout& layout,
                                bool destination, D9CVertexDecl* validatedRaw) {
  layout = {};
  if (!declaration) return false;
  D9CVertexElement elements[MAXD3DDECLLENGTH + 1]{};
  uint32_t count = MAXD3DDECLLENGTH + 1;
  if (!validatedRaw || FAILED(hr32(dxmt9c_vdecl_get_declaration(validatedRaw, elements, &count)))) {
    return false;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const D9CVertexElement& e = elements[i];
    if (e.stream == 0xff && e.type == D3DDECLTYPE_UNUSED) {
      break;
    }
    if ((destination && e.stream != 0) ||
        (!destination && e.stream >= D9C_DRAW_PACKET_MAX_STREAMS) ||
        e.method != D3DDECLMETHOD_DEFAULT) {
      return false;
    }
    const UINT elementBytes = vertexElementTypeSize(e.type);
    if (elementBytes == 0u) return false;
    layout.stride = std::max<UINT>(layout.stride, e.offset + elementBytes);
    layout.streamStride[e.stream] =
        std::max<UINT>(layout.streamStride[e.stream], e.offset + elementBytes);
    const bool expectedPosition =
        e.usageIndex == 0 && ((destination && e.usage == D3DDECLUSAGE_POSITIONT) ||
                              (!destination && e.usage == D3DDECLUSAGE_POSITION));
    if (expectedPosition) {
      if (layout.positionBytes != 0u) return false;
      if (destination) {
        if (e.type != D3DDECLTYPE_FLOAT4) return false;
        layout.positionType = D3DDECLTYPE_FLOAT4;
        layout.positionBytes = 16u;
      } else {
        const UINT bytes = processFloatVectorDeclBytes(e.type, true);
        if (bytes == 0u) return false;
        layout.positionType = e.type;
        layout.positionBytes = bytes;
      }
      layout.positionStream = e.stream;
      layout.positionOffset = e.offset;
    } else if (e.usage == D3DDECLUSAGE_COLOR && e.usageIndex == 0) {
      if (layout.diffuse) return false;
      const UINT colorBytes = destination ? (e.type == D3DDECLTYPE_D3DCOLOR ? 4u : 0u)
                                          : processGenericDeclBytes(e.type);
      if (colorBytes == 0u) return false;
      layout.diffuse = true;
      layout.diffuseStream = e.stream;
      layout.diffuseOffset = e.offset;
      layout.diffuseType = e.type;
      layout.diffuseBytes = colorBytes;
    } else if (!destination && e.usage == D3DDECLUSAGE_NORMAL && e.usageIndex == 0) {
      const UINT bytes = processFloatVectorDeclBytes(e.type, false);
      if (bytes == 0u || layout.normal) return false;
      layout.normal = true;
      layout.normalStream = e.stream;
      layout.normalOffset = e.offset;
      layout.normalType = e.type;
      layout.normalBytes = bytes;
    } else if (!destination && e.usage == D3DDECLUSAGE_TANGENT && e.usageIndex == 0) {
      const UINT bytes = processFloatVectorDeclBytes(e.type, false);
      if (bytes == 0u || layout.tangent) return false;
      layout.tangent = true;
      layout.tangentStream = e.stream;
      layout.tangentOffset = e.offset;
      layout.tangentType = e.type;
      layout.tangentBytes = bytes;
    } else if (!destination && e.usage == D3DDECLUSAGE_BINORMAL && e.usageIndex == 0) {
      const UINT bytes = processFloatVectorDeclBytes(e.type, false);
      if (bytes == 0u || layout.binormal) return false;
      layout.binormal = true;
      layout.binormalStream = e.stream;
      layout.binormalOffset = e.offset;
      layout.binormalType = e.type;
      layout.binormalBytes = bytes;
    } else if (!destination && e.usage == D3DDECLUSAGE_BLENDWEIGHT && e.usageIndex == 0) {
      const UINT blendBytes = processFloatVectorDeclBytes(e.type, true);
      if (blendBytes == 0u) return false;
      if (layout.blendWeight) return false;
      layout.blendWeight = true;
      layout.blendWeightStream = e.stream;
      layout.blendWeightOffset = e.offset;
      layout.blendWeightType = e.type;
      layout.blendWeightBytes = blendBytes;
    } else if (!destination && e.usage == D3DDECLUSAGE_BLENDINDICES && e.usageIndex == 0) {
      if ((e.type != D3DDECLTYPE_UBYTE4 && e.type != D3DDECLTYPE_D3DCOLOR) || layout.blendIndices)
        return false;
      layout.blendIndices = true;
      layout.blendIndicesStream = e.stream;
      layout.blendIndicesOffset = e.offset;
      layout.blendIndicesType = e.type;
      layout.blendIndicesBytes = 4u;
    } else if (!destination && e.usage == D3DDECLUSAGE_PSIZE && e.usageIndex == 0) {
      if (e.type != D3DDECLTYPE_FLOAT1 || layout.psize) return false;
      layout.psize = true;
      layout.psizeStream = e.stream;
      layout.psizeOffset = e.offset;
    } else if (destination && e.usage == D3DDECLUSAGE_PSIZE && e.usageIndex == 0) {
      if (e.type != D3DDECLTYPE_FLOAT1 || layout.psize) return false;
      layout.psize = true;
      layout.psizeStream = e.stream;
      layout.psizeOffset = e.offset;
    } else if (e.usage == D3DDECLUSAGE_COLOR && e.usageIndex == 1) {
      if (layout.specular) return false;
      const UINT colorBytes = destination ? (e.type == D3DDECLTYPE_D3DCOLOR ? 4u : 0u)
                                          : processGenericDeclBytes(e.type);
      if (colorBytes == 0u) return false;
      layout.specular = true;
      layout.specularStream = e.stream;
      layout.specularOffset = e.offset;
      layout.specularType = e.type;
      layout.specularBytes = colorBytes;
    } else if (e.usage == D3DDECLUSAGE_TEXCOORD && e.usageIndex < 8) {
      const UINT texBytes = processTexDeclBytes(e.type, destination);
      if (texBytes == 0u) return false;
      layout.texCount = std::max<UINT>(layout.texCount, e.usageIndex + 1u);
      layout.texStream[e.usageIndex] = e.stream;
      layout.texOffset[e.usageIndex] = e.offset;
      layout.texBytes[e.usageIndex] = texBytes;
      layout.texType[e.usageIndex] = e.type;
    } else {
      if (destination) return false;
      const UINT genericBytes = processGenericDeclBytes(e.type);
      if (genericBytes == 0u || layout.genericInputCount >= std::size(layout.genericInput)) {
        return false;
      }
      for (UINT generic = 0; generic < layout.genericInputCount; ++generic) {
        if (layout.genericInput[generic].usage == e.usage &&
            layout.genericInput[generic].usageIndex == e.usageIndex) {
          return false;
        }
      }
      layout.genericInput[layout.genericInputCount++] = {
          e.usage, e.usageIndex, e.stream, e.offset, e.type, genericBytes,
      };
    }
  }
  return (destination ? layout.positionBytes == 16u : layout.positionBytes != 0u) &&
         layout.stride != 0u;
}

float clamp01(float value) {
  if (value < 0.0f) return 0.0f;
  if (value > 1.0f) return 1.0f;
  return value;
}

uint8_t floatColorByte(float value) {
  return static_cast<uint8_t>(clamp01(value) * 255.0f + 0.5f);
}

void unpackD3DColor(DWORD color, float out[4]) {
  out[0] = static_cast<float>((color >> 16u) & 0xffu) / 255.0f;
  out[1] = static_cast<float>((color >> 8u) & 0xffu) / 255.0f;
  out[2] = static_cast<float>(color & 0xffu) / 255.0f;
  out[3] = static_cast<float>((color >> 24u) & 0xffu) / 255.0f;
}

DWORD packD3DColor(const float in[4]) {
  return (static_cast<DWORD>(floatColorByte(in[3])) << 24u) |
         (static_cast<DWORD>(floatColorByte(in[0])) << 16u) |
         (static_cast<DWORD>(floatColorByte(in[1])) << 8u) |
         static_cast<DWORD>(floatColorByte(in[2]));
}

D9CColorRGBA d3dColorToRgba(DWORD color) {
  float rgba[4]{};
  unpackD3DColor(color, rgba);
  return {rgba[0], rgba[1], rgba[2], rgba[3]};
}

float snorm16ToFloat(int16_t value) {
  if (value <= -32768) return -1.0f;
  return static_cast<float>(value) / 32767.0f;
}

float unorm16ToFloat(uint16_t value) {
  return static_cast<float>(value) / 65535.0f;
}

float snorm10ToFloat(uint32_t value) {
  int32_t signedValue = static_cast<int32_t>(value & 0x3ffu);
  if (signedValue & 0x200) signedValue |= ~0x3ff;
  if (signedValue <= -512) return -1.0f;
  return static_cast<float>(signedValue) / 511.0f;
}

float halfToFloat(uint16_t value) {
  const uint32_t sign = value & 0x8000u;
  const uint32_t exponent = (value >> 10u) & 0x1fu;
  const uint32_t mantissa = value & 0x3ffu;
  float result = 0.0f;

  if (exponent == 0u) {
    result = std::ldexp(static_cast<float>(mantissa), -24);
  } else if (exponent == 0x1fu) {
    result = mantissa == 0u ? std::numeric_limits<float>::infinity()
                            : std::numeric_limits<float>::quiet_NaN();
  } else {
    result = std::ldexp(static_cast<float>(1024u + mantissa), static_cast<int>(exponent) - 25);
  }
  return sign ? -result : result;
}

static uint16_t floatToHalf(float value) {
  uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  const uint32_t sign = (bits >> 16u) & 0x8000u;
  int32_t exponent = static_cast<int32_t>((bits >> 23u) & 0xffu) - 127 + 15;
  uint32_t mantissa = bits & 0x7fffffu;

  if (((bits >> 23u) & 0xffu) == 0xffu) {
    if (mantissa == 0u) return static_cast<uint16_t>(sign | 0x7c00u);
    return static_cast<uint16_t>(sign | 0x7e00u);
  }
  if (exponent >= 31) return static_cast<uint16_t>(sign | 0x7c00u);
  if (exponent <= 0) {
    if (exponent < -10) return static_cast<uint16_t>(sign);
    mantissa |= 0x800000u;
    const uint32_t shift = static_cast<uint32_t>(14 - exponent);
    uint32_t halfMantissa = mantissa >> shift;
    if ((mantissa >> (shift - 1u)) & 1u) ++halfMantissa;
    return static_cast<uint16_t>(sign | halfMantissa);
  }

  uint32_t halfMantissa = mantissa >> 13u;
  if (mantissa & 0x1000u) {
    ++halfMantissa;
    if (halfMantissa == 0x400u) {
      halfMantissa = 0u;
      ++exponent;
      if (exponent >= 31) return static_cast<uint16_t>(sign | 0x7c00u);
    }
  }
  return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent) << 10u) | halfMantissa);
}

static int16_t floatToSnorm16(float value) {
  if (value <= -1.0f) return static_cast<int16_t>(-32768);
  if (value >= 1.0f) return static_cast<int16_t>(32767);
  return static_cast<int16_t>(std::lround(value * 32767.0f));
}

static uint16_t floatToUnorm16(float value) {
  return static_cast<uint16_t>(std::lround(clamp01(value) * 65535.0f));
}

static int32_t floatToSnorm10Bits(float value) {
  if (value <= -1.0f) return 0x200;
  if (value >= 1.0f) return 0x1ff;
  return static_cast<int32_t>(std::lround(value * 511.0f)) & 0x3ff;
}

bool encodeProcessDeclVector(const float in[4], UINT type, uint8_t* destination) {
  switch (type) {
    case D3DDECLTYPE_FLOAT1:
    case D3DDECLTYPE_FLOAT2:
    case D3DDECLTYPE_FLOAT3:
    case D3DDECLTYPE_FLOAT4: {
      const UINT bytes = processTexDeclBytes(type, true);
      std::memcpy(destination, in, bytes);
      return true;
    }
    case D3DDECLTYPE_D3DCOLOR: {
      const DWORD color = packD3DColor(in);
      std::memcpy(destination, &color, sizeof(color));
      return true;
    }
    case D3DDECLTYPE_SHORT2: {
      int16_t out[2] = {
          static_cast<int16_t>(std::clamp<long>(std::lround(in[0]), -32768, 32767)),
          static_cast<int16_t>(std::clamp<long>(std::lround(in[1]), -32768, 32767)),
      };
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case D3DDECLTYPE_SHORT4: {
      int16_t out[4]{};
      for (UINT c = 0; c < 4u; ++c) {
        out[c] = static_cast<int16_t>(std::clamp<long>(std::lround(in[c]), -32768, 32767));
      }
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case D3DDECLTYPE_UBYTE4: {
      uint8_t out[4]{};
      for (UINT c = 0; c < 4u; ++c) {
        out[c] = static_cast<uint8_t>(std::clamp<long>(std::lround(in[c]), 0, 255));
      }
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case D3DDECLTYPE_SHORT2N: {
      int16_t out[2] = {floatToSnorm16(in[0]), floatToSnorm16(in[1])};
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case D3DDECLTYPE_SHORT4N: {
      int16_t out[4]{};
      for (UINT c = 0; c < 4u; ++c)
        out[c] = floatToSnorm16(in[c]);
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case D3DDECLTYPE_USHORT2N: {
      uint16_t out[2] = {floatToUnorm16(in[0]), floatToUnorm16(in[1])};
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case D3DDECLTYPE_USHORT4N: {
      uint16_t out[4]{};
      for (UINT c = 0; c < 4u; ++c)
        out[c] = floatToUnorm16(in[c]);
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case D3DDECLTYPE_UBYTE4N: {
      uint8_t out[4]{};
      for (UINT c = 0; c < 4u; ++c)
        out[c] = floatColorByte(in[c]);
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case D3DDECLTYPE_UDEC3: {
      const DWORD packed =
          (static_cast<DWORD>(std::clamp<long>(std::lround(in[0]), 0, 1023)) & 0x3ffu) |
          ((static_cast<DWORD>(std::clamp<long>(std::lround(in[1]), 0, 1023)) & 0x3ffu) << 10u) |
          ((static_cast<DWORD>(std::clamp<long>(std::lround(in[2]), 0, 1023)) & 0x3ffu) << 20u);
      std::memcpy(destination, &packed, sizeof(packed));
      return true;
    }
    case D3DDECLTYPE_DEC3N: {
      const DWORD packed = (static_cast<DWORD>(floatToSnorm10Bits(in[0])) & 0x3ffu) |
                           ((static_cast<DWORD>(floatToSnorm10Bits(in[1])) & 0x3ffu) << 10u) |
                           ((static_cast<DWORD>(floatToSnorm10Bits(in[2])) & 0x3ffu) << 20u);
      std::memcpy(destination, &packed, sizeof(packed));
      return true;
    }
    case D3DDECLTYPE_FLOAT16_2: {
      uint16_t out[2] = {floatToHalf(in[0]), floatToHalf(in[1])};
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    case D3DDECLTYPE_FLOAT16_4: {
      uint16_t out[4]{};
      for (UINT c = 0; c < 4u; ++c)
        out[c] = floatToHalf(in[c]);
      std::memcpy(destination, out, sizeof(out));
      return true;
    }
    default:
      return false;
  }
}

bool decodeProcessDeclVector(const uint8_t* source, UINT type, UINT bytes,
                             std::array<float, 4>& out) {
  out = {0.0f, 0.0f, 0.0f, 1.0f};
  switch (type) {
    case D3DDECLTYPE_FLOAT1:
    case D3DDECLTYPE_FLOAT2:
    case D3DDECLTYPE_FLOAT3:
    case D3DDECLTYPE_FLOAT4: {
      if (bytes == 0u || bytes > sizeof(float) * 4u || (bytes % sizeof(float)) != 0u) {
        return false;
      }
      const UINT components = bytes / sizeof(float);
      std::memcpy(out.data(), source, std::min<UINT>(components, 4u) * sizeof(float));
      return true;
    }
    case D3DDECLTYPE_SHORT4: {
      int16_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (UINT c = 0; c < 4u; ++c)
        out[c] = static_cast<float>(in[c]);
      return true;
    }
    case D3DDECLTYPE_SHORT2: {
      int16_t in[2]{};
      std::memcpy(in, source, sizeof(in));
      out[0] = static_cast<float>(in[0]);
      out[1] = static_cast<float>(in[1]);
      return true;
    }
    case D3DDECLTYPE_UBYTE4: {
      uint8_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (UINT c = 0; c < 4u; ++c)
        out[c] = static_cast<float>(in[c]);
      return true;
    }
    case D3DDECLTYPE_SHORT2N: {
      int16_t in[2]{};
      std::memcpy(in, source, sizeof(in));
      out[0] = snorm16ToFloat(in[0]);
      out[1] = snorm16ToFloat(in[1]);
      return true;
    }
    case D3DDECLTYPE_SHORT4N: {
      int16_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (UINT c = 0; c < 4u; ++c)
        out[c] = snorm16ToFloat(in[c]);
      return true;
    }
    case D3DDECLTYPE_USHORT2N: {
      uint16_t in[2]{};
      std::memcpy(in, source, sizeof(in));
      out[0] = unorm16ToFloat(in[0]);
      out[1] = unorm16ToFloat(in[1]);
      return true;
    }
    case D3DDECLTYPE_USHORT4N: {
      uint16_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (UINT c = 0; c < 4u; ++c)
        out[c] = unorm16ToFloat(in[c]);
      return true;
    }
    case D3DDECLTYPE_UBYTE4N: {
      uint8_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (UINT c = 0; c < 4u; ++c) {
        out[c] = static_cast<float>(in[c]) / 255.0f;
      }
      return true;
    }
    case D3DDECLTYPE_DEC3N: {
      uint32_t packed = 0;
      std::memcpy(&packed, source, sizeof(packed));
      out[0] = snorm10ToFloat(packed);
      out[1] = snorm10ToFloat(packed >> 10u);
      out[2] = snorm10ToFloat(packed >> 20u);
      return true;
    }
    case D3DDECLTYPE_UDEC3: {
      uint32_t packed = 0;
      std::memcpy(&packed, source, sizeof(packed));
      out[0] = static_cast<float>(packed & 0x3ffu);
      out[1] = static_cast<float>((packed >> 10u) & 0x3ffu);
      out[2] = static_cast<float>((packed >> 20u) & 0x3ffu);
      return true;
    }
    case D3DDECLTYPE_FLOAT16_2: {
      uint16_t in[2]{};
      std::memcpy(in, source, sizeof(in));
      out[0] = halfToFloat(in[0]);
      out[1] = halfToFloat(in[1]);
      return true;
    }
    case D3DDECLTYPE_FLOAT16_4: {
      uint16_t in[4]{};
      std::memcpy(in, source, sizeof(in));
      for (UINT c = 0; c < 4u; ++c)
        out[c] = halfToFloat(in[c]);
      return true;
    }
    default:
      return false;
  }
}

}  // namespace dxmt9::d3d9::pe::process_vertices
