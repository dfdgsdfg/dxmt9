#include "d3d9_pe_process_vertices_internal.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"
#include "wire/d3d9_vertex_decl_codec.hpp"
#include "wire/generated/d3d9_fvf_topology_tables.generated.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

DXMT9_PE_NON_VOLATILE_SECTION_BEGIN

namespace dxmt9::d3d9::pe::process_vertices {

UINT vertexElementTypeSize(UINT type) noexcept {
  return dxmt9::d3d9::vertexDeclTypeByteSize(type);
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
  return dxmt9::d3d9::vertexClamp01(value);
}

uint8_t floatColorByte(float value) {
  return dxmt9::d3d9::vertexFloatColorByte(value);
}

void unpackD3DColor(DWORD color, float out[4]) {
  dxmt9::d3d9::vertexUnpackD3DColor(color, out);
}

DWORD packD3DColor(const float in[4]) {
  return dxmt9::d3d9::vertexPackD3DColor(in);
}

D9CColorRGBA d3dColorToRgba(DWORD color) {
  float rgba[4]{};
  unpackD3DColor(color, rgba);
  return {rgba[0], rgba[1], rgba[2], rgba[3]};
}

float snorm16ToFloat(int16_t value) {
  return dxmt9::d3d9::vertexSnorm16ToFloat(value);
}

float unorm16ToFloat(uint16_t value) {
  return dxmt9::d3d9::vertexUnorm16ToFloat(value);
}

float snorm10ToFloat(uint32_t value) {
  return dxmt9::d3d9::vertexSnorm10ToFloat(value);
}

float halfToFloat(uint16_t value) {
  return dxmt9::d3d9::vertexHalfToFloat(value);
}

bool encodeProcessDeclVector(const float in[4], UINT type, uint8_t* destination) {
  return dxmt9::d3d9::encodeVertexDeclVector(in, type, destination);
}

bool decodeProcessDeclVector(const uint8_t* source, UINT type, UINT bytes,
                             std::array<float, 4>& out) {
  return dxmt9::d3d9::decodeVertexDeclVector(source, type, bytes, out);
}

}  // namespace dxmt9::d3d9::pe::process_vertices

DXMT9_PE_NON_VOLATILE_SECTION_END
