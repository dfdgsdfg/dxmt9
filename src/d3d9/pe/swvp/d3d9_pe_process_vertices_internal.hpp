#pragma once

// Internal declarations shared across d3d9_pe_process_vertices*.cpp.
// Must retain pure value/borrowed-state discipline: no COM lifetime ownership
// (AddRef/Release) and no D3D9DeviceImpl references.

#include "pe/resources/d3d9_pe_child_validation.hpp"
#include "pe/abi/d3d9_pe_hresult.hpp"
#include "pe/swvp/d3d9_pe_process_vertices.hpp"
#include "pe/state/d3d9_pe_default_state.hpp"
#include "log/log.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace dxmt9::d3d9::pe::process_vertices {

inline constexpr std::uint32_t kShaderHeaderVS = 0xFFFEu;

struct SimpleProcessShaderOperands {
  UINT count = 0;
  std::array<DWORD, 8> operands{};
  std::array<DWORD, 8> relAddrOperands{};
  DWORD predicateToken = 0u;
};

struct ProcessFixedFunctionLightingColors {
  DWORD diffuse;
  DWORD specular;
};

struct SimpleVsRegisters {
  std::array<std::array<float, 4>, 32> temp{};
  std::array<std::array<float, 4>, 16> input{};
  std::array<std::array<float, 4>, 256> constant{};
  std::array<std::array<int32_t, 4>, 16> constantInt{};
  std::array<uint32_t, 16> constantBool{};
  std::array<std::array<float, 4>, 16> predicate{};
  std::array<float, 4> address{};
  std::array<float, 4> loop{};
  std::array<std::array<float, 4>, 16> output{};
  std::array<std::array<float, 4>, 3> rastOut{};
  std::array<std::array<float, 4>, 2> attrOut{};
  std::array<std::array<float, 4>, 8> texOut{};
};

struct SimpleVsTextureState {
  std::array<D9CTexture*, kPeVertexTextureSamplerSlots> vertexTextures{};
  std::array<DWORD, kPeVertexTextureSamplerSlots> addressU{};
  std::array<DWORD, kPeVertexTextureSamplerSlots> addressV{};
  std::array<DWORD, kPeVertexTextureSamplerSlots> borderColor{};
  std::array<DWORD, kPeVertexTextureSamplerSlots> minMipLevel{};
};

enum class SimpleVsExecResult {
  Ok,
  Fail,
  Break,
  Ret,
};

// Layout & encoding helpers (d3d9_pe_process_vertices_layout.cpp).
UINT fvfTexcoordBytes(DWORD fvf, UINT index);
UINT processTexDeclBytes(UINT type, bool destination);
UINT processFloatVectorDeclBytes(UINT type, bool allowTwoComponent);
UINT processGenericDeclBytes(UINT type);
float clamp01(float value);
uint8_t floatColorByte(float value);
void unpackD3DColor(DWORD color, float out[4]);
DWORD packD3DColor(const float in[4]);
D9CColorRGBA d3dColorToRgba(DWORD color);
float snorm16ToFloat(int16_t value);
float unorm16ToFloat(uint16_t value);
float snorm10ToFloat(uint32_t value);
float halfToFloat(uint16_t value);
bool encodeProcessDeclVector(const float in[4], UINT type, uint8_t* destination);
bool decodeProcessDeclVector(const uint8_t* source, UINT type, UINT bytes,
                             std::array<float, 4>& out);

// SW vertex shader helpers (d3d9_pe_process_vertices_vs.cpp).
UINT shaderRegType(DWORD token);
UINT shaderRegIndex(DWORD token);
UINT shaderWriteMask(DWORD token);
UINT shaderSwizzle(DWORD token);
UINT simpleProcessShaderOperandCount(UINT opcode, DWORD token);
bool simpleProcessShaderTokenHasRelAddr(DWORD token);
bool simpleProcessShaderReadOperands(const std::vector<DWORD>& words, size_t& index, UINT opcode,
                                     DWORD token, SimpleProcessShaderOperands& out);
bool shaderSkipComment(const std::vector<DWORD>& words, size_t& index, DWORD token);
std::array<float, 4>* simpleVsRegister(SimpleVsRegisters& regs, UINT major, UINT type, UINT index);
const std::array<float, 4>* simpleVsRegisterConst(const SimpleVsRegisters& regs, UINT major,
                                                  UINT type, UINT index);
bool simpleVsRelAddrOffset(const SimpleVsRegisters& regs, UINT major, DWORD token, int32_t& offset);
bool simpleVsSourceIndex(const SimpleVsRegisters& regs, UINT major, DWORD token, DWORD relAddrToken,
                         UINT maxCount, UINT& index);
bool simpleVsReadSource(const SimpleVsRegisters& regs, UINT major, DWORD token, float out[4],
                        DWORD relAddrToken = 0u);
bool simpleVsSampleTexture2D(const SimpleVsTextureState* textures, UINT sampler,
                             const float coord[4], float out[4]);
bool simpleVsWriteDest(SimpleVsRegisters& regs, UINT major, DWORD token, const float in[4],
                       DWORD relAddrToken = 0u, UINT predLaneMask = 0xfu);
bool simpleVsIfcCompare(DWORD token, float a, float b);
bool simpleVsSkipControlBlock(const std::vector<DWORD>& words, size_t& index, bool stopAtElse);
bool simpleVsFindLoopEnd(const std::vector<DWORD>& words, size_t bodyBegin, UINT endOpcode,
                         size_t& bodyEnd, size_t& afterEnd);
bool simpleVsLoopCount(const SimpleVsRegisters& regs, const ProcessShaderIo& io, DWORD source,
                       UINT& count, DWORD relAddrToken = 0u);
bool simpleVsLoopControl(const SimpleVsRegisters& regs, const ProcessShaderIo& io, DWORD source,
                         UINT& count, int32_t& initial, int32_t& step, DWORD relAddrToken = 0u);
bool simpleVsConstantMatrixBase(const SimpleVsRegisters& regs, UINT major, DWORD token,
                                DWORD relAddrToken, UINT rowCount, UINT& base);
UINT simpleVsLabelIndex(DWORD token);
bool simpleVsFindRet(const std::vector<DWORD>& words, size_t bodyBegin, size_t& retIndex,
                     size_t& afterRet);
bool simpleVsSkipLabelBody(const std::vector<DWORD>& words, size_t& index);
bool simpleVsFindLabelRange(const std::vector<DWORD>& words, UINT targetLabel, size_t& bodyBegin,
                            size_t& retIndex);

// Fixed-function math & lighting helpers (d3d9_pe_process_vertices_ffp.cpp).
float dot3(const float a[3], const float b[3]);
bool normalize3(float v[3]);
ProcessFixedFunctionLightingColors processFixedFunctionLightingColors(
    const float worldPosition[3], const float worldNormalIn[3], const D9CMatrix& viewMatrix,
    const D9CMaterial& material, DWORD ambient, const D9CLight lights[8], DWORD lightEnableMask,
    bool specularEnabled, bool normalizeNormals, bool localViewer);
D9CMatrix transformOrIdentity(const PeHotStateShadow& state, D3DTRANSFORMSTATETYPE transformState);
D9CMatrix multiplyTransformMatrix(const D9CMatrix& left, const D9CMatrix& right);
D9CMatrix worldViewProjectionTransform(const PeHotStateShadow& state);

}  // namespace dxmt9::d3d9::pe::process_vertices
