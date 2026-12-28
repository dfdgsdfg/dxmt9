#include <algorithm>
#include <bit>
#include <array>
#include <cstdio>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <unordered_map>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "com.hpp"
#include "dxmt9_shader_test_helpers.hpp"
#include "dxmt9/core.hpp"
#include "dxmt9/winemetal.h"
#include "provider/wire/device_c_common.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "pipeline/archive/dxmt9_shader_archive.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/air/dxmt9_shader_air_validator_client.hpp"
#include "shader/ir/dxmt9_shader_d3dbc_trace.hpp"
#include "shader/ir/dxmt9_shader_d3dbc_validator_client.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_trace.hpp"
#include "shader/runtime_abi/dxmt9_shader_msl_validator_client.hpp"
#include "shader/runtime_abi/dxmt9_shader_runtime_abi.hpp"
#include "shader/msl/dxmt9_shader_runtime_msl.hpp"
#include "shader/msl/dxmt9_shader_sources.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"
#include "shader/service/dxmt9_shader_translator.hpp"

using namespace dxmt9::core;

namespace {

struct ShaderSection {
  enum class Kind { Vertex, Pixel };

  Kind kind = Kind::Pixel;
  std::vector<u8> bytecode;
};

struct SourceExpectation {
  ShaderSection::Kind kind = ShaderSection::Kind::Pixel;
  std::string needle;
};

struct ProbeExpectation {
  u32 target = 0;
  u32 x = 0;
  u32 y = 0;
  std::array<u8, 4> expected{};
  u32 tolerance = 0;
  // Wine fp_special_test family: probe-completed records "the draw
  // reached the framebuffer with some non-clear value at this pixel"
  // without enforcing a specific RGBA. Useful for IEEE-754 special
  // value (NaN/Inf) cases where the hardware-defined output varies.
  // When set, `expected` / `tolerance` are ignored in favour of an
  // any-value-but-clear-color check.
  bool acceptAnyNonClear = false;
  std::array<u8, 4> clearColor{};
};

struct TextureLevelSetup {
  u32 width = 0;
  u32 height = 0;
  std::vector<std::array<u8, 4>> texels;
  std::vector<u8> rawBytes;
};

struct TextureSetup {
  u32 id = 0;
  Format format = Format::A8R8G8B8;
  TextureType type = TextureType::TwoD;
  u32 depth = 1;
  u32 usage = UsageTexture;
  std::vector<TextureLevelSetup> levels;
  std::array<TextureLevelSetup, 6> cubeFaces;
  std::array<bool, 6> hasCubeFace{};
};

struct SamplerSetup {
  u32 stage = 0;
  std::unordered_map<u32, u32> states;
};

struct TextureStageSetup {
  u32 stage = 0;
  std::unordered_map<u32, u32> states;
};

struct TextureTransformSetup {
  u32 stage = 0;
  Matrix4x4 matrix{};
};

struct TransformSetup {
  u32 key = 0;
  Matrix4x4 matrix{};
};

struct TextureBind {
  u32 stage = 0;
  u32 textureId = 0;
};

struct TextureUpdate {
  u32 sourceTextureId = 0;
  u32 destinationTextureId = 0;
};

struct TextureMipGeneration {
  u32 textureId = 0;
};

struct TextureLodSetup {
  u32 textureId = 0;
  u32 lod = 0;
};

struct ShaderFloatConstSetup {
  ShaderSection::Kind kind = ShaderSection::Kind::Vertex;
  u32 index = 0;
  std::array<float, 4> value{};
};

struct RenderTargetSetup {
  u32 slot = 0;
  Format format = Format::A8R8G8B8;
};

struct ClipPlaneSetup {
  u32 index = 0;
  ClipPlane plane{};
};

struct RenderStateSetup {
  u32 state = 0;
  u32 value = 0;
};

struct SolidRectDraw {
  float left = 0.0f;
  float top = 0.0f;
  float right = 0.0f;
  float bottom = 0.0f;
};

struct SolidQuadXyzDepthDraw {
  float z = 0.0f;
};

struct TexturedQuadTex3Draw {
  float u = 1.0f;
  float v = 0.0f;
  float w = 0.0f;
};

struct CorpusTest {
  std::string path;
  std::vector<std::string> sequenceCommands;
  std::optional<ShaderSection> vertexShader;
  std::optional<ShaderSection> pixelShader;
  std::vector<SourceExpectation> sourceExpectations;
  std::vector<ProbeExpectation> probes;
  std::vector<TextureSetup> textureSetups;
  std::vector<SamplerSetup> samplerSetups;
  std::vector<TextureStageSetup> textureStageSetups;
  std::vector<TextureTransformSetup> textureTransformSetups;
  std::vector<TransformSetup> transformSetups;
  std::vector<TextureBind> textureBinds;
  std::vector<TextureUpdate> textureUpdates;
  std::vector<TextureMipGeneration> textureMipGenerations;
  std::vector<TextureLodSetup> textureLods;
  std::vector<ShaderFloatConstSetup> shaderFloatConsts;
  std::vector<RenderTargetSetup> renderTargetSetups;
  std::vector<ClipPlaneSetup> clipPlaneSetups;
  std::vector<RenderStateSetup> renderStateSetups;
  std::vector<SolidRectDraw> solidRectDraws;
  std::vector<SolidQuadXyzDepthDraw> solidQuadXyzDepthDraws;
  std::optional<ColorRGBA> clearColor;
  std::optional<Viewport> viewport;
  std::optional<Rect> scissor;
  bool drawQuad = false;
  bool drawDxmt9TexturedQuad = false;
  bool drawDxmt9TexturedQuadDiffuseAlpha = false;
  bool drawDxmt9TexturedQuadRhwGradient = false;
  bool drawDxmt9TexturedQuadOverscan = false;
  bool drawDxmt9TexturedQuadTex2 = false;
  bool drawDxmt9TexturedQuadXyz = false;
  std::optional<TexturedQuadTex3Draw> drawDxmt9TexturedQuadTex3;
  bool drawDxmt9SolidQuad = false;
  bool drawDxmt9VsColorTriangle = false;
  bool drawDxmt9VsIndexedColorTriangle = false;
  bool drawDxmt9VsIndexedUpColorTriangle = false;
  bool drawDxmt9VsMultistreamColorTriangle = false;
  bool drawDxmt9VsNormalColorTriangle = false;
  bool drawDxmt9VsNormalDeclTransition = false;
  bool drawDxmt9FfpThenVsColorTriangle = false;
  bool drawDxmt9VsColorTriangleThenFfp = false;
  bool drawDxmt9VFaceFacingQuads = false;
  bool drawDxmt9PositionIndexQuad = false;
  bool drawDxmt9VsMultistreamTexturedQuad = false;
  bool drawDxmt9VsSkinnedTriangle = false;
  bool drawDxmt9VsFloat16ColorQuads = false;
  bool drawDxmt9FfpVertexBlendTriangle = false;
  bool drawDxmt9FfpVertexBlend2WeightsTriangle = false;
  bool drawDxmt9FfpVertexBlend3WeightsTriangle = false;
  bool drawDxmt9FfpVertexBlendIndexedTriangle = false;
  bool drawDxmt9FfpVertexBlendFvfXyzb2Triangle = false;
  bool drawDxmt9FfpGeneratedNormalQuad = false;
  bool drawDxmt9FfpFlatNormalQuad = false;
  bool drawDxmt9FfpDeclDefaultsQuad = false;
  bool drawDxmt9FfpColorVertexQuad = false;
  bool drawDxmt9FfpLitDirectionalQuad = false;
  bool drawDxmt9FfpSpecularDirectionalQuad = false;
  bool drawDxmt9FfpPositionTSpecularQuad = false;
  bool drawDxmt9FfpXyzwColorQuad = false;
  bool drawDxmt9FfpAmbientEmissiveMaterialQuad = false;
  bool drawDxmt9FfpAmbientColorEmissiveMaterialQuad = false;
  bool drawDxmt9FfpGouraudTriangle = false;
  bool drawDxmt9FfpPointDefault = false;
  bool drawDxmt9ODepthOverlap = false;
  bool drawDxmt9ZWriteDisableOverlap = false;
  bool drawDxmt9NullRtDepthOcclusion = false;
  bool drawDxmt9ReszIntzSample = false;
  u32 clipPlaneMask = 0;
  std::optional<u32> colorWriteMask;
  std::optional<u32> zEnable;
  std::optional<u32> zWriteEnable;
  std::optional<u32> zFunc;
  std::optional<u32> cullMode;
  std::optional<float> clearDepth;
  bool alphaTestEnable = false;
  CompareFunc alphaTestFunc = CompareFunc::Always;
  float alphaRef = 0.0f;
  bool provenanceSeen = false;
  bool sourceSeen = false;
  bool oracleSeen = false;
};

[[noreturn]] void fail(std::string_view message) {
  throw std::runtime_error(std::string(message));
}

constexpr u32 kFvfXyzrhw = 0x0004u;
// D3DFVF_XYZW = D3DFVF_XYZ (0x0002) | bit 0x4000. Untransformed XYZ with an
// extra W attribute that the FFP transform must override to 1.0; see Wine
// visual.c `test_ffp_w` (line 28095).
constexpr u32 kFvfXyzw = 0x4002u;
constexpr u32 kFvfDiffuse = 0x0040u;
constexpr u32 kFvfTex1 = 0x0100u;
constexpr u32 kDeclTypeFloat4 = 3u;
constexpr u32 kDeclTypeD3DColor = 4u;
constexpr u32 kDeclUsagePosition = 0u;
constexpr u32 kDeclUsageColor = 10u;
constexpr u32 kTextureArgDiffuse = 0u;
constexpr u32 kTextureArgCurrent = 1u;
constexpr u32 kTextureArgTexture = 2u;
constexpr u32 kTextureArgTFactor = 3u;
constexpr u32 kTextureArgSpecular = 4u;
constexpr u32 kTextureArgTemp = 5u;
constexpr u32 kTextureArgConstant = 6u;
constexpr u32 kTextureAddressWrap = 1u;
constexpr u32 kTextureAddressMirror = 2u;
constexpr u32 kTextureAddressClamp = 3u;
constexpr u32 kTextureAddressBorder = 4u;
constexpr u32 kTextureFilterNone = 0u;
constexpr u32 kTextureFilterPoint = 1u;
constexpr u32 kTextureFilterLinear = 2u;
constexpr u32 kTextureFilterAnisotropic = 3u;

struct ScreenSpaceTexturedVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float rhw = 1.0f;
  float u = 0.0f;
  float v = 0.0f;
};

struct ScreenSpaceColorTexturedVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float rhw = 1.0f;
  u32 color = 0xffffffffu;
  float u = 0.0f;
  float v = 0.0f;
};

struct ScreenSpaceTexturedVertexTex2 {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float rhw = 1.0f;
  float u0 = 0.0f;
  float v0 = 0.0f;
  float u1 = 0.0f;
  float v1 = 0.0f;
};

struct ScreenSpaceTexturedVertexTex3 {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float rhw = 1.0f;
  float u = 0.0f;
  float v = 0.0f;
  float w = 0.0f;
};

struct ScreenSpaceTexturedVertexXyz {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float u = 0.0f;
  float v = 0.0f;
};

struct GeneratedNormalVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float nx = 0.0f;
  float ny = 0.0f;
  float nz = 1.0f;
};

struct LitColorVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float nx = 0.0f;
  float ny = 0.0f;
  float nz = 1.0f;
  u32 color = 0xffffffffu;
};

struct ScreenSpaceVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float rhw = 1.0f;
};

struct ScreenSpaceColorVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float rhw = 1.0f;
  u32 color = 0xffffffffu;
};

struct ScreenSpaceDualColorVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float rhw = 1.0f;
  u32 diffuse = 0xffffffffu;
  u32 specular = 0xff000000u;
};

struct ScreenSpacePSizeColorVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float rhw = 1.0f;
  float psize = 1.0f;
  u32 color = 0xffffffffu;
};

struct ProgrammedColorVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float w = 1.0f;
  u32 color = 0xffffffffu;
};

struct ProgrammedNormalVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float w = 1.0f;
  float nx = 0.0f;
  float ny = 0.0f;
  float nz = 1.0f;
};

struct ProgrammedNormalOffsetVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float w = 1.0f;
  float guard = 1.0f;
  float nx = 0.0f;
  float ny = 0.0f;
  float nz = 1.0f;
};

struct Float16ColorVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  u16 c0 = 0;
  u16 c1 = 0;
  u16 c2 = 0;
  u16 c3 = 0;
};

struct MultiStreamPositionVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float w = 1.0f;
};

struct PositionIndexVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float x1 = 0.0f;
  float y1 = 0.0f;
  float z1 = 0.0f;
};

struct MultiStreamTexcoordVertex {
  float pad0 = 0.0f;
  float pad1 = 0.0f;
  float pad2 = 0.0f;
  float u0 = 0.0f;
  float v0 = 0.0f;
  float u1 = 0.0f;
  float v1 = 0.0f;
};

struct MultiStreamColorVertex {
  u32 pad = 0xffffffffu;
  u32 color = 0xffffffffu;
};

struct SkinnedPositionVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
};

struct SkinnedPoseVertex {
  std::int16_t weight0 = 0;
  std::int16_t weight1 = 0;
  std::int16_t weight2 = 0;
  std::int16_t weight3 = 0;
  u8 index0 = 0;
  u8 index1 = 0;
  u8 index2 = 0;
  u8 index3 = 0;
};

struct FfpVertexBlendVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float weight = 0.0f;
  u32 color = 0xffffffffu;
};

struct FfpVertexBlend2WeightsVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float weight0 = 0.0f;
  float weight1 = 0.0f;
  u32 color = 0xffffffffu;
};

struct FfpVertexBlendIndexedVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float weight = 0.0f;
  u8 index0 = 0;
  u8 index1 = 0;
  u8 index2 = 0;
  u8 index3 = 0;
  u32 color = 0xffffffffu;
};

struct FfpVertexBlend3WeightsVertex {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float weight0 = 0.0f;
  float weight1 = 0.0f;
  float weight2 = 0.0f;
  u32 color = 0xffffffffu;
};

std::string trim(std::string_view text) {
  size_t begin = 0;
  while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
    ++begin;
  }
  size_t end = text.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
    --end;
  }
  return std::string(text.substr(begin, end - begin));
}

std::string normalizeToken(std::string_view text) {
  std::string result;
  for (unsigned char c : text) {
    if (std::isalnum(c) != 0) {
      result.push_back(static_cast<char>(std::tolower(c)));
    }
  }
  return result;
}

u8 clampToByte(float value) {
  value = std::clamp(value, 0.0f, 1.0f);
  return static_cast<u8>(std::lround(value * 255.0f)) & 0xffu;
}

std::array<u8, 4> toBGRA(const ColorRGBA& color) {
  return {clampToByte(color.b), clampToByte(color.g), clampToByte(color.r), clampToByte(color.a)};
}

std::optional<std::array<u8, 4>> parseRgbaColor(std::string_view text) {
  if (!text.starts_with("rgba(") || !text.ends_with(")")) {
    return std::nullopt;
  }
  float r = 0.0f;
  float g = 0.0f;
  float b = 0.0f;
  float a = 0.0f;
  if (std::sscanf(std::string(text).c_str(), "rgba(%f,%f,%f,%f)", &r, &g, &b, &a) != 4) {
    fail("invalid dxmt9 texture rgba color");
  }
  return toBGRA({r, g, b, a});
}

std::array<u8, 4> parseTextureColor(std::string_view text) {
  if (auto rgba = parseRgbaColor(text)) {
    return *rgba;
  }
  const auto token = normalizeToken(text);
  if (token == "black") {
    return toBGRA({0.0f, 0.0f, 0.0f, 1.0f});
  }
  if (token == "red") {
    return toBGRA({1.0f, 0.0f, 0.0f, 1.0f});
  }
  if (token == "green") {
    return toBGRA({0.0f, 1.0f, 0.0f, 1.0f});
  }
  if (token == "blue") {
    return toBGRA({0.0f, 0.0f, 1.0f, 1.0f});
  }
  if (token == "white") {
    return toBGRA({1.0f, 1.0f, 1.0f, 1.0f});
  }
  fail("unsupported dxmt9 texture color name");
}

Format parseDxmt9Format(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "a8r8g8b8") {
    return Format::A8R8G8B8;
  }
  if (token == "l8") {
    return Format::L8;
  }
  if (token == "a8l8") {
    return Format::A8L8;
  }
  if (token == "a16b16g16r16f") {
    return Format::A16B16G16R16F;
  }
  if (token == "r32f") {
    return Format::R32F;
  }
  if (token == "g16r16") {
    return Format::G16R16;
  }
  if (token == "v16u16") {
    return Format::V16U16;
  }
  if (token == "dxt1") {
    return Format::DXT1;
  }
  if (token == "dxt3") {
    return Format::DXT3;
  }
  if (token == "dxt5") {
    return Format::DXT5;
  }
  fail("unsupported dxmt9 format");
}

u8 hexNibble(char value) {
  if (value >= '0' && value <= '9') {
    return static_cast<u8>(value - '0');
  }
  if (value >= 'a' && value <= 'f') {
    return static_cast<u8>(10 + value - 'a');
  }
  if (value >= 'A' && value <= 'F') {
    return static_cast<u8>(10 + value - 'A');
  }
  fail("invalid dxmt9 raw texture hex digit");
}

std::vector<u8> parseHexBytes(std::string_view text) {
  if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
    text.remove_prefix(2);
  }
  if ((text.size() & 1u) != 0) {
    fail("dxmt9 raw texture hex byte string must have an even length");
  }
  std::vector<u8> bytes;
  bytes.reserve(text.size() / 2u);
  for (size_t i = 0; i < text.size(); i += 2u) {
    bytes.push_back(static_cast<u8>((hexNibble(text[i]) << 4u) | hexNibble(text[i + 1u])));
  }
  return bytes;
}

u32 parseAddressMode(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "wrap") {
    return kTextureAddressWrap;
  }
  if (token == "mirror") {
    return kTextureAddressMirror;
  }
  if (token == "clamp") {
    return kTextureAddressClamp;
  }
  if (token == "border") {
    return kTextureAddressBorder;
  }
  fail("unsupported dxmt9 sampler address mode");
}

u32 parseTextureFilter(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "none") {
    return kTextureFilterNone;
  }
  if (token == "point") {
    return kTextureFilterPoint;
  }
  if (token == "linear") {
    return kTextureFilterLinear;
  }
  if (token == "anisotropic") {
    return kTextureFilterAnisotropic;
  }
  fail("unsupported dxmt9 sampler filter");
}

u32 parseU32Value(std::string_view text);
u32 parseBoolState(std::string_view text);

u32 bitCastFloatState(std::string_view text) {
  size_t parsed = 0;
  const auto value = std::stof(std::string(text), &parsed);
  if (parsed != text.size() || !std::isfinite(value)) {
    fail("invalid float render-state value");
  }
  return std::bit_cast<u32>(value);
}

u32 parseFogMode(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "none" || token == "off" || token == "disabled") {
    return static_cast<u32>(FogMode::None);
  }
  if (token == "linear") {
    return static_cast<u32>(FogMode::Linear);
  }
  if (token == "exp") {
    return static_cast<u32>(FogMode::Exp);
  }
  if (token == "exp2") {
    return static_cast<u32>(FogMode::Exp2);
  }
  return parseU32Value(text);
}

u32 parseD3DColorValue(std::string_view text) {
  if (auto bgra = parseRgbaColor(text)) {
    return (static_cast<u32>((*bgra)[3]) << 24u) | (static_cast<u32>((*bgra)[2]) << 16u) |
           (static_cast<u32>((*bgra)[1]) << 8u) | static_cast<u32>((*bgra)[0]);
  }
  return parseU32Value(text);
}

u32 parseBlendFactor(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "zero") {
    return static_cast<u32>(BlendFactor::Zero);
  }
  if (token == "one") {
    return static_cast<u32>(BlendFactor::One);
  }
  if (token == "srccolor" || token == "sourcecolor") {
    return static_cast<u32>(BlendFactor::SrcColor);
  }
  if (token == "invsrccolor" || token == "invsourcecolor" || token == "oneminussrccolor" ||
      token == "oneminussourcecolor") {
    return static_cast<u32>(BlendFactor::InvSrcColor);
  }
  if (token == "srcalpha" || token == "sourcealpha") {
    return static_cast<u32>(BlendFactor::SrcAlpha);
  }
  if (token == "invsrcalpha" || token == "invsourcealpha" || token == "oneminussrcalpha" ||
      token == "oneminussourcealpha") {
    return static_cast<u32>(BlendFactor::InvSrcAlpha);
  }
  if (token == "destalpha" || token == "dstalpha" || token == "destinationalpha") {
    return static_cast<u32>(BlendFactor::DestAlpha);
  }
  if (token == "invdestalpha" || token == "invdstalpha" || token == "invdestinationalpha" ||
      token == "oneminusdestalpha" || token == "oneminusdstalpha" ||
      token == "oneminusdestinationalpha") {
    return static_cast<u32>(BlendFactor::InvDestAlpha);
  }
  if (token == "destcolor" || token == "dstcolor" || token == "destinationcolor") {
    return static_cast<u32>(BlendFactor::DestColor);
  }
  if (token == "invdestcolor" || token == "invdstcolor" || token == "invdestinationcolor" ||
      token == "oneminusdestcolor" || token == "oneminusdstcolor" ||
      token == "oneminusdestinationcolor") {
    return static_cast<u32>(BlendFactor::InvDestColor);
  }
  if (token == "srcalphasat" || token == "sourcealphasat" || token == "srcalphasaturate" ||
      token == "sourcealphasaturate") {
    return static_cast<u32>(BlendFactor::SrcAlphaSat);
  }
  if (token == "blendfactor") {
    return static_cast<u32>(BlendFactor::BlendFactor);
  }
  if (token == "invblendfactor" || token == "oneminusblendfactor") {
    return static_cast<u32>(BlendFactor::InvBlendFactor);
  }
  return parseU32Value(text);
}

u32 parseBlendOp(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "add") {
    return static_cast<u32>(BlendOp::Add);
  }
  if (token == "subtract" || token == "sub") {
    return static_cast<u32>(BlendOp::Subtract);
  }
  if (token == "revsubtract" || token == "reversesubtract" || token == "revsub") {
    return static_cast<u32>(BlendOp::RevSubtract);
  }
  if (token == "min") {
    return static_cast<u32>(BlendOp::Min);
  }
  if (token == "max") {
    return static_cast<u32>(BlendOp::Max);
  }
  return parseU32Value(text);
}

u32 parseFillMode(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "point") {
    return 1u;
  }
  if (token == "wireframe" || token == "line" || token == "lines") {
    return 2u;
  }
  if (token == "solid" || token == "fill") {
    return 3u;
  }
  return parseU32Value(text);
}

u32 parseU32Value(std::string_view text) {
  size_t parsed = 0;
  const auto value = std::stoul(std::string(text), &parsed, 0);
  if (parsed != text.size() || value > std::numeric_limits<u32>::max()) {
    fail("invalid u32 value");
  }
  return static_cast<u32>(value);
}

u32 parseTextureStageOp(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "disable" || token == "disabled") {
    return static_cast<u32>(TextureOp::Disable);
  }
  if (token == "selectarg1") {
    return static_cast<u32>(TextureOp::SelectArg1);
  }
  if (token == "selectarg2") {
    return static_cast<u32>(TextureOp::SelectArg2);
  }
  if (token == "modulate") {
    return static_cast<u32>(TextureOp::Modulate);
  }
  if (token == "modulate2x") {
    return static_cast<u32>(TextureOp::Modulate2x);
  }
  if (token == "modulate4x") {
    return static_cast<u32>(TextureOp::Modulate4x);
  }
  if (token == "add") {
    return static_cast<u32>(TextureOp::Add);
  }
  if (token == "addsigned") {
    return static_cast<u32>(TextureOp::AddSigned);
  }
  if (token == "addsigned2x") {
    return static_cast<u32>(TextureOp::AddSigned2x);
  }
  if (token == "subtract") {
    return static_cast<u32>(TextureOp::Subtract);
  }
  if (token == "addsmooth") {
    return static_cast<u32>(TextureOp::AddSmooth);
  }
  if (token == "blenddiffusealpha") {
    return 12u;
  }
  if (token == "blendtexturealpha") {
    return 13u;
  }
  if (token == "blendfactoralpha") {
    return 14u;
  }
  if (token == "dotproduct3") {
    return static_cast<u32>(TextureOp::DotProduct3);
  }
  if (token == "multiplyadd") {
    return 25u;
  }
  if (token == "lerp") {
    return static_cast<u32>(TextureOp::Lerp);
  }
  if (token == "bumpenvmap") {
    return static_cast<u32>(TextureOp::BumpEnvMap);
  }
  if (token == "bumpenvmapluminance") {
    return static_cast<u32>(TextureOp::BumpEnvMapLuminance);
  }
  return parseU32Value(text);
}

u32 parseTextureStageArg(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "diffuse") {
    return kTextureArgDiffuse;
  }
  if (token == "current") {
    return kTextureArgCurrent;
  }
  if (token == "texture") {
    return kTextureArgTexture;
  }
  if (token == "tfactor") {
    return kTextureArgTFactor;
  }
  if (token == "specular") {
    return kTextureArgSpecular;
  }
  if (token == "temp") {
    return kTextureArgTemp;
  }
  if (token == "constant") {
    return kTextureArgConstant;
  }
  return parseU32Value(text);
}

u32 parseTextureCoordIndex(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "passthru" || token == "passthrough") {
    return 0u;
  }
  if (token == "cameraspaceposition" || token == "cameraposition" || token == "position") {
    return 0x00020000u;
  }
  if (token == "cameraspacenormal" || token == "cameranormal" || token == "normal") {
    return 0x00010000u;
  }
  if (token == "cameraspacereflectionvector" || token == "camerareflection" ||
      token == "reflection") {
    return 0x00030000u;
  }
  if (token == "spheremap" || token == "sphere") {
    return 0x00040000u;
  }
  return parseU32Value(text);
}

u32 parseTextureTransformFlags(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "disable" || token == "disabled" || token == "none") {
    return 0u;
  }
  if (token == "count1") {
    return 1u;
  }
  if (token == "count2") {
    return 2u;
  }
  if (token == "count3") {
    return 3u;
  }
  if (token == "count4") {
    return 4u;
  }
  if (token == "projectedcount2" || token == "count2projected") {
    return 0x100u | 2u;
  }
  if (token == "projectedcount3" || token == "count3projected") {
    return 0x100u | 3u;
  }
  if (token == "projectedcount4" || token == "count4projected") {
    return 0x100u | 4u;
  }
  return parseU32Value(text);
}

std::optional<TextureSetup> parseDxmt9Texture(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  std::string format;
  TextureSetup texture;
  if (!(stream >> command)) {
    return std::nullopt;
  }
  if (command == "dxmt9-texture-autogen") {
    texture.usage |= UsageAutoGenMipmap;
  } else if (command != "dxmt9-texture") {
    return std::nullopt;
  }
  TextureLevelSetup level;
  if (!(stream >> texture.id >> level.width >> level.height >> format)) {
    fail("invalid dxmt9 texture command");
  }
  texture.format = parseDxmt9Format(format);
  if (level.width == 0 || level.height == 0) {
    fail("dxmt9 texture requires non-zero dimensions");
  }
  std::string color;
  while (stream >> color) {
    level.texels.push_back(parseTextureColor(color));
  }
  if (level.texels.size() != static_cast<size_t>(level.width) * level.height) {
    fail("dxmt9 texture texel count does not match dimensions");
  }
  texture.levels.push_back(std::move(level));
  return texture;
}

std::optional<TextureSetup> parseDxmt9TextureRaw(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  std::string format;
  std::string hex;
  TextureSetup texture;
  TextureLevelSetup level;
  if (!(stream >> command) || command != "dxmt9-texture-raw") {
    return std::nullopt;
  }
  if (!(stream >> texture.id >> level.width >> level.height >> format >> hex)) {
    fail("invalid dxmt9-texture-raw command");
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-texture-raw accepts exactly one hex byte string");
  }
  texture.format = parseDxmt9Format(format);
  if (level.width == 0 || level.height == 0) {
    fail("dxmt9-texture-raw requires non-zero dimensions");
  }
  level.rawBytes = parseHexBytes(hex);
  texture.levels.push_back(std::move(level));
  return texture;
}

std::optional<TextureSetup> parseDxmt9CubeTexture(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  std::string format;
  TextureSetup texture;
  u32 size = 0;
  if (!(stream >> command) || command != "dxmt9-cube-texture") {
    return std::nullopt;
  }
  if (!(stream >> texture.id >> size >> format)) {
    fail("invalid dxmt9-cube-texture command");
  }
  texture.format = parseDxmt9Format(format);
  texture.type = TextureType::Cube;
  if (size == 0) {
    fail("dxmt9-cube-texture requires a non-zero size");
  }
  for (u32 face = 0; face < texture.cubeFaces.size(); ++face) {
    std::string color;
    if (!(stream >> color)) {
      fail("dxmt9-cube-texture requires six face colors");
    }
    TextureLevelSetup level;
    level.width = size;
    level.height = size;
    level.texels.assign(static_cast<size_t>(size) * size, parseTextureColor(color));
    texture.cubeFaces[face] = std::move(level);
    texture.hasCubeFace[face] = true;
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-cube-texture accepts exactly six face colors");
  }
  return texture;
}

std::optional<TextureSetup> parseDxmt9VolumeTextureRaw(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  std::string format;
  std::string hex;
  TextureSetup texture;
  TextureLevelSetup level;
  if (!(stream >> command) || command != "dxmt9-volume-texture-raw") {
    return std::nullopt;
  }
  if (!(stream >> texture.id >> level.width >> level.height >> texture.depth >> format >> hex)) {
    fail("invalid dxmt9-volume-texture-raw command");
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-volume-texture-raw accepts exactly one hex byte string");
  }
  texture.format = parseDxmt9Format(format);
  texture.type = TextureType::Volume;
  if (level.width == 0 || level.height == 0 || texture.depth == 0) {
    fail("dxmt9-volume-texture-raw requires non-zero dimensions");
  }
  level.rawBytes = parseHexBytes(hex);
  texture.levels.push_back(std::move(level));
  return texture;
}

bool parseDxmt9TextureMip(CorpusTest& test, std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  u32 textureId = 0;
  u32 levelIndex = 0;
  std::string format;
  TextureLevelSetup level;
  if (!(stream >> command) || command != "dxmt9-texture-mip") {
    return false;
  }
  if (!(stream >> textureId >> levelIndex >> level.width >> level.height >> format)) {
    fail("invalid dxmt9-texture-mip command");
  }
  const auto parsedFormat = parseDxmt9Format(format);
  if (level.width == 0 || level.height == 0) {
    fail("dxmt9-texture-mip requires non-zero dimensions");
  }
  std::string color;
  while (stream >> color) {
    level.texels.push_back(parseTextureColor(color));
  }
  if (level.texels.size() != static_cast<size_t>(level.width) * level.height) {
    fail("dxmt9-texture-mip texel count does not match dimensions");
  }

  auto existing =
      std::find_if(test.textureSetups.begin(), test.textureSetups.end(),
                   [textureId](const TextureSetup& setup) { return setup.id == textureId; });
  if (existing == test.textureSetups.end()) {
    TextureSetup setup;
    setup.id = textureId;
    setup.format = parsedFormat;
    test.textureSetups.push_back(std::move(setup));
    existing = std::prev(test.textureSetups.end());
  } else if (existing->format != parsedFormat) {
    fail("dxmt9-texture-mip format mismatch");
  }

  if (existing->levels.size() <= levelIndex) {
    existing->levels.resize(static_cast<size_t>(levelIndex) + 1u);
  }
  if (existing->levels[levelIndex].width != 0 || existing->levels[levelIndex].height != 0) {
    fail("duplicate dxmt9-texture-mip level");
  }
  existing->levels[levelIndex] = std::move(level);
  return true;
}

std::optional<SamplerSetup> parseDxmt9Sampler(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  SamplerSetup sampler;
  if (!(stream >> command) || command != "dxmt9-sampler") {
    return std::nullopt;
  }
  if (!(stream >> sampler.stage)) {
    fail("invalid dxmt9-sampler command");
  }
  std::string assignment;
  while (stream >> assignment) {
    const auto equals = assignment.find('=');
    if (equals == std::string::npos) {
      fail("dxmt9-sampler state must use key=value syntax");
    }
    const auto key = normalizeToken(std::string_view(assignment).substr(0, equals));
    const auto value = std::string_view(assignment).substr(equals + 1);
    if (key == "addressu") {
      sampler.states[SAMP_ADDRESS_U] = parseAddressMode(value);
    } else if (key == "addressv") {
      sampler.states[SAMP_ADDRESS_V] = parseAddressMode(value);
    } else if (key == "addressw") {
      sampler.states[SAMP_ADDRESS_W] = parseAddressMode(value);
    } else if (key == "minfilter") {
      sampler.states[SAMP_MIN_FILTER] = parseTextureFilter(value);
    } else if (key == "magfilter") {
      sampler.states[SAMP_MAG_FILTER] = parseTextureFilter(value);
    } else if (key == "mipfilter") {
      sampler.states[SAMP_MIP_FILTER] = parseTextureFilter(value);
    } else if (key == "srgbtexture" || key == "srgb") {
      sampler.states[SAMP_SRGB_TEXTURE] = parseBoolState(value);
    } else if (key == "maxmiplevel" || key == "max_mip_level") {
      sampler.states[SAMP_MAX_MIP_LEVEL] = parseU32Value(value);
    } else if (key == "lodbias" || key == "mipmaplodbias") {
      // D3DSAMP_MIPMAPLODBIAS is a float passed as a DWORD bit-cast; thread it
      // through the same float->u32 helper the bumpenv float TSS states use so
      // dxmt9_draw_state.cpp::buildSamplerLodBias can bit_cast<f32> it back.
      const auto token = normalizeToken(value);
      if (token == "fetch4" || token == "get4") {
        sampler.states[SAMP_MIPMAP_LOD_BIAS] = 0x34544547u;  // 'GET4'
      } else if (token == "fetch1" || token == "get1") {
        sampler.states[SAMP_MIPMAP_LOD_BIAS] = 0x31544547u;  // 'GET1'
      } else {
        sampler.states[SAMP_MIPMAP_LOD_BIAS] = bitCastFloatState(value);
      }
    } else {
      fail("unsupported dxmt9-sampler state");
    }
  }
  return sampler;
}

std::optional<TextureStageSetup> parseDxmt9TextureStage(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  TextureStageSetup stage;
  if (!(stream >> command) || command != "dxmt9-texture-stage") {
    return std::nullopt;
  }
  if (!(stream >> stage.stage)) {
    fail("invalid dxmt9-texture-stage command");
  }
  std::string assignment;
  while (stream >> assignment) {
    const auto equals = assignment.find('=');
    if (equals == std::string::npos) {
      fail("dxmt9-texture-stage state must use key=value syntax");
    }
    const auto key = normalizeToken(std::string_view(assignment).substr(0, equals));
    const auto value = std::string_view(assignment).substr(equals + 1);
    if (key == "colorop") {
      stage.states[TSS_COLOR_OP] = parseTextureStageOp(value);
    } else if (key == "alphaop") {
      stage.states[TSS_ALPHA_OP] = parseTextureStageOp(value);
    } else if (key == "colorarg1") {
      stage.states[TSS_COLOR_ARG1] = parseTextureStageArg(value);
    } else if (key == "colorarg2") {
      stage.states[TSS_COLOR_ARG2] = parseTextureStageArg(value);
    } else if (key == "alphaarg1") {
      stage.states[TSS_ALPHA_ARG1] = parseTextureStageArg(value);
    } else if (key == "alphaarg2") {
      stage.states[TSS_ALPHA_ARG2] = parseTextureStageArg(value);
    } else if (key == "resultarg") {
      stage.states[TSS_RESULT_ARG] = parseTextureStageArg(value);
    } else if (key == "constant") {
      stage.states[TSS_CONSTANT] = parseU32Value(value);
    } else if (key == "texcoordindex") {
      stage.states[TSS_TEXCOORD_INDEX] = parseTextureCoordIndex(value);
    } else if (key == "bumpenvmat00") {
      stage.states[TSS_BUMPENVMAT00] = bitCastFloatState(value);
    } else if (key == "bumpenvmat01") {
      stage.states[TSS_BUMPENVMAT01] = bitCastFloatState(value);
    } else if (key == "bumpenvmat10") {
      stage.states[TSS_BUMPENVMAT10] = bitCastFloatState(value);
    } else if (key == "bumpenvmat11") {
      stage.states[TSS_BUMPENVMAT11] = bitCastFloatState(value);
    } else if (key == "bumpenvlscale") {
      stage.states[TSS_BUMPENVLSCALE] = bitCastFloatState(value);
    } else if (key == "bumpenvloffset") {
      stage.states[TSS_BUMPENVLOFFSET] = bitCastFloatState(value);
    } else if (key == "texturetransform" || key == "texturetransformflags") {
      stage.states[TSS_TEXTURE_TRANSFORM_FLAGS] = parseTextureTransformFlags(value);
    } else {
      fail("unsupported dxmt9-texture-stage state");
    }
  }
  if (stage.states.empty()) {
    fail("dxmt9-texture-stage requires at least one state");
  }
  return stage;
}

std::optional<TextureTransformSetup> parseDxmt9TextureTransform(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  TextureTransformSetup transform;
  if (!(stream >> command) || command != "dxmt9-texture-transform") {
    return std::nullopt;
  }
  if (!(stream >> transform.stage)) {
    fail("invalid dxmt9-texture-transform command");
  }
  for (auto& value : transform.matrix.m) {
    if (!(stream >> value)) {
      fail("dxmt9-texture-transform requires 16 float values");
    }
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-texture-transform has extra values");
  }
  return transform;
}

u32 parseTransformKey(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "world" || token == "world0") {
    return XFORM_WORLD_BASE;
  }
  if (token == "view") {
    return XFORM_VIEW;
  }
  if (token == "projection" || token == "proj") {
    return XFORM_PROJECTION;
  }
  if (token.starts_with("world")) {
    const auto index = parseU32Value(token.substr(std::string_view("world").size()));
    return XFORM_WORLD_BASE + index;
  }
  return parseU32Value(text);
}

std::optional<TransformSetup> parseDxmt9Transform(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  std::string key;
  TransformSetup transform;
  if (!(stream >> command) || command != "dxmt9-transform") {
    return std::nullopt;
  }
  if (!(stream >> key)) {
    fail("invalid dxmt9-transform command");
  }
  transform.key = parseTransformKey(key);
  for (auto& value : transform.matrix.m) {
    if (!(stream >> value)) {
      fail("dxmt9-transform requires a transform key and 16 float values");
    }
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-transform has extra values");
  }
  return transform;
}

std::optional<TextureBind> parseDxmt9BindTexture(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  TextureBind bind;
  if (!(stream >> command) || command != "dxmt9-bind-texture") {
    return std::nullopt;
  }
  if (!(stream >> bind.stage >> bind.textureId)) {
    fail("invalid dxmt9-bind-texture command");
  }
  return bind;
}

std::optional<TextureUpdate> parseDxmt9TextureUpdate(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  TextureUpdate update;
  if (!(stream >> command) || command != "dxmt9-update-texture") {
    return std::nullopt;
  }
  if (!(stream >> update.sourceTextureId >> update.destinationTextureId)) {
    fail("invalid dxmt9-update-texture command");
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-update-texture accepts exactly two texture ids");
  }
  return update;
}

std::optional<TextureMipGeneration> parseDxmt9GenerateMips(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  TextureMipGeneration generation;
  if (!(stream >> command) || command != "dxmt9-generate-mips") {
    return std::nullopt;
  }
  if (!(stream >> generation.textureId)) {
    fail("invalid dxmt9-generate-mips command");
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-generate-mips accepts exactly one texture id");
  }
  return generation;
}

std::optional<TextureLodSetup> parseDxmt9TextureLod(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  TextureLodSetup setup;
  if (!(stream >> command) || command != "dxmt9-texture-lod") {
    return std::nullopt;
  }
  if (!(stream >> setup.textureId >> setup.lod)) {
    fail("invalid dxmt9-texture-lod command");
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-texture-lod accepts exactly texture id and lod");
  }
  return setup;
}

std::optional<ShaderFloatConstSetup> parseDxmt9ShaderFloatConst(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  ShaderFloatConstSetup setup;
  if (!(stream >> command)) {
    return std::nullopt;
  }
  if (command == "dxmt9-vs-const-f") {
    setup.kind = ShaderSection::Kind::Vertex;
  } else if (command == "dxmt9-ps-const-f") {
    setup.kind = ShaderSection::Kind::Pixel;
  } else {
    return std::nullopt;
  }
  if (!(stream >> setup.index >> setup.value[0] >> setup.value[1] >> setup.value[2] >>
        setup.value[3])) {
    fail("invalid dxmt9 shader float constant command");
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9 shader float constant accepts exactly index and four floats");
  }
  return setup;
}

std::optional<RenderTargetSetup> parseDxmt9RenderTarget(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  std::string format;
  RenderTargetSetup target;
  if (!(stream >> command) || command != "dxmt9-render-target") {
    return std::nullopt;
  }
  if (!(stream >> target.slot >> format)) {
    fail("invalid dxmt9-render-target command");
  }
  target.format = parseDxmt9Format(format);
  return target;
}

std::optional<ClipPlaneSetup> parseDxmt9ClipPlane(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  ClipPlaneSetup clipPlane;
  if (!(stream >> command) || command != "dxmt9-clip-plane") {
    return std::nullopt;
  }
  if (!(stream >> clipPlane.index >> clipPlane.plane[0] >> clipPlane.plane[1] >>
        clipPlane.plane[2] >> clipPlane.plane[3])) {
    fail("invalid dxmt9-clip-plane command");
  }
  if (clipPlane.index >= kMaxClipPlanes) {
    fail("dxmt9-clip-plane index out of range");
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-clip-plane has extra values");
  }
  return clipPlane;
}

std::optional<SolidRectDraw> parseDxmt9SolidRect(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  SolidRectDraw rect;
  if (!(stream >> command) || command != "dxmt9-draw-solid-rect") {
    return std::nullopt;
  }
  if (!(stream >> rect.left >> rect.top >> rect.right >> rect.bottom)) {
    fail("invalid dxmt9-draw-solid-rect command");
  }
  if (!(rect.left < rect.right) || !(rect.top < rect.bottom)) {
    fail("dxmt9-draw-solid-rect requires increasing coordinates");
  }
  return rect;
}

std::optional<SolidQuadXyzDepthDraw> parseDxmt9SolidQuadXyzDepth(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  SolidQuadXyzDepthDraw draw;
  if (!(stream >> command) || command != "dxmt9-draw-solid-quad-xyz-depth") {
    return std::nullopt;
  }
  if (!(stream >> draw.z)) {
    fail("invalid dxmt9-draw-solid-quad-xyz-depth command");
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-draw-solid-quad-xyz-depth has extra values");
  }
  return draw;
}

std::optional<TexturedQuadTex3Draw> parseDxmt9TexturedQuadTex3(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  TexturedQuadTex3Draw draw;
  if (!(stream >> command) || command != "dxmt9-draw-textured-quad-tex3") {
    return std::nullopt;
  }
  if (!(stream >> draw.u >> draw.v >> draw.w)) {
    fail("invalid dxmt9-draw-textured-quad-tex3 command");
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-draw-textured-quad-tex3 has extra values");
  }
  return draw;
}

std::optional<Rect> parseDxmt9Scissor(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  Rect rect;
  if (!(stream >> command) || command != "dxmt9-scissor") {
    return std::nullopt;
  }
  if (!(stream >> rect.left >> rect.top >> rect.right >> rect.bottom)) {
    fail("invalid dxmt9-scissor command");
  }
  if (rect.left > rect.right || rect.top > rect.bottom) {
    fail("dxmt9-scissor requires ordered edges");
  }
  std::string extra;
  if (stream >> extra) {
    fail("dxmt9-scissor has extra values");
  }
  return rect;
}

u32 parseColorWriteMask(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "red" || token == "r") {
    return 0x1u;
  }
  if (token == "green" || token == "g") {
    return 0x2u;
  }
  if (token == "blue" || token == "b") {
    return 0x4u;
  }
  if (token == "alpha" || token == "a") {
    return 0x8u;
  }
  if (token == "rgb") {
    return 0x7u;
  }
  if (token == "rgba" || token == "all") {
    return 0xfu;
  }
  fail("unsupported dxmt9 color-write mask");
}

u32 parseBoolState(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "true" || token == "enable" || token == "enabled" || token == "on" || token == "1") {
    return 1u;
  }
  if (token == "false" || token == "disable" || token == "disabled" || token == "off" ||
      token == "0") {
    return 0u;
  }
  fail("unsupported dxmt9 boolean state");
}

CompareFunc parseCompareFunc(std::string_view text);

u32 parseCullMode(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "none" || token == "off" || token == "disabled") {
    return static_cast<u32>(CullMode::None);
  }
  if (token == "cw" || token == "clockwise") {
    return static_cast<u32>(CullMode::Cw);
  }
  if (token == "ccw" || token == "counterclockwise") {
    return static_cast<u32>(CullMode::Ccw);
  }
  fail("unsupported dxmt9 cull mode");
}

bool parseDxmt9RenderState(CorpusTest& test, std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  if (!(stream >> command) || command != "dxmt9-render-state") {
    return false;
  }
  std::string assignment;
  bool sawState = false;
  while (stream >> assignment) {
    const auto equals = assignment.find('=');
    if (equals == std::string::npos) {
      fail("dxmt9-render-state state must use key=value syntax");
    }
    const auto key = normalizeToken(std::string_view(assignment).substr(0, equals));
    const auto value = std::string_view(assignment).substr(equals + 1);
    if (key == "colorwrite") {
      test.colorWriteMask = parseColorWriteMask(value);
      sawState = true;
    } else if (key == "zenable") {
      test.zEnable = parseBoolState(value);
      sawState = true;
    } else if (key == "zwrite") {
      test.zWriteEnable = parseBoolState(value);
      sawState = true;
    } else if (key == "zfunc") {
      test.zFunc = static_cast<u32>(parseCompareFunc(value));
      sawState = true;
    } else if (key == "cull" || key == "cullmode") {
      test.cullMode = parseCullMode(value);
      sawState = true;
    } else if (key == "fill" || key == "fillmode") {
      test.renderStateSetups.push_back({RS_FILL_MODE, parseFillMode(value)});
      sawState = true;
    } else if (key == "clipplanes" || key == "clipplane" || key == "clipplaneenable" ||
               key == "clipplaneenabled") {
      test.renderStateSetups.push_back({RS_CLIP_PLANE_ENABLE, parseU32Value(value)});
      sawState = true;
    } else if (key == "srgbwrite" || key == "srgbwriteenable" || key == "srgbwriteenabled") {
      test.renderStateSetups.push_back({RS_SRGB_WRITE_ENABLE, parseBoolState(value)});
      sawState = true;
    } else if (key == "lighting") {
      test.renderStateSetups.push_back({RS_LIGHTING, parseBoolState(value)});
      sawState = true;
    } else if (key == "fogenable" || key == "fogenabled" || key == "fog") {
      test.renderStateSetups.push_back({RS_FOG_ENABLE, parseBoolState(value)});
      sawState = true;
    } else if (key == "fogtablemode" || key == "fogmode") {
      test.renderStateSetups.push_back({RS_FOG_TABLE_MODE, parseFogMode(value)});
      sawState = true;
    } else if (key == "fogstart") {
      test.renderStateSetups.push_back({RS_FOG_START, bitCastFloatState(value)});
      sawState = true;
    } else if (key == "fogend") {
      test.renderStateSetups.push_back({RS_FOG_END, bitCastFloatState(value)});
      sawState = true;
    } else if (key == "fogdensity") {
      test.renderStateSetups.push_back({RS_FOG_DENSITY, bitCastFloatState(value)});
      sawState = true;
    } else if (key == "fogcolor" || key == "fogcolour") {
      test.renderStateSetups.push_back({RS_FOG_COLOR, parseD3DColorValue(value)});
      sawState = true;
    } else if (key == "fogvertexmode" || key == "fogvertex" || key == "vertexfogmode" ||
               key == "vertexfog") {
      test.renderStateSetups.push_back({RS_FOG_FROM_VERTEX, parseFogMode(value)});
      sawState = true;
    } else if (key == "rangefog" || key == "rangefogenable" || key == "rangefogenabled") {
      test.renderStateSetups.push_back({RS_RANGE_FOG, parseBoolState(value)});
      sawState = true;
    } else if (key == "alphablend" || key == "alphablendenable" || key == "alphablendenabled") {
      test.renderStateSetups.push_back({RS_ALPHABLEND_ENABLE, parseBoolState(value)});
      sawState = true;
    } else if (key == "srcblend" || key == "sourceblend") {
      test.renderStateSetups.push_back({RS_SRC_BLEND, parseBlendFactor(value)});
      sawState = true;
    } else if (key == "destblend" || key == "dstblend" || key == "destinationblend") {
      test.renderStateSetups.push_back({RS_DEST_BLEND, parseBlendFactor(value)});
      sawState = true;
    } else if (key == "blendop" || key == "blendoperation") {
      test.renderStateSetups.push_back({RS_BLEND_OP, parseBlendOp(value)});
      sawState = true;
    } else if (key == "separatealphablend" || key == "separatealphablendenable" ||
               key == "separatealphablendenabled") {
      test.renderStateSetups.push_back({RS_SEPARATE_ALPHA_BLEND_ENABLE, parseBoolState(value)});
      sawState = true;
    } else if (key == "srcblendalpha" || key == "sourceblendalpha") {
      test.renderStateSetups.push_back({RS_SRC_BLEND_ALPHA, parseBlendFactor(value)});
      sawState = true;
    } else if (key == "destblendalpha" || key == "dstblendalpha" ||
               key == "destinationblendalpha") {
      test.renderStateSetups.push_back({RS_DEST_BLEND_ALPHA, parseBlendFactor(value)});
      sawState = true;
    } else if (key == "blendopalpha" || key == "blendoperationalpha") {
      test.renderStateSetups.push_back({RS_BLEND_OP_ALPHA, parseBlendOp(value)});
      sawState = true;
    } else if (key == "texturefactor" || key == "tfactor") {
      test.renderStateSetups.push_back({RS_TEXTURE_FACTOR, parseU32Value(value)});
      sawState = true;
    } else if (key == "scissor" || key == "scissortest" || key == "scissortestenable" ||
               key == "scissortestenabled") {
      test.renderStateSetups.push_back({RS_SCISSOR_TEST_ENABLE, parseBoolState(value)});
      sawState = true;
    } else if (key == "depthbias" || key == "depth_bias") {
      // D3DRS_DEPTHBIAS stores a DWORD-as-float constant z offset added in
      // clip space. Same DWORD-as-float bit cast as fogstart.
      test.renderStateSetups.push_back({RS_DEPTH_BIAS, bitCastFloatState(value)});
      sawState = true;
    } else {
      fail("unsupported dxmt9-render-state state");
    }
  }
  if (!sawState) {
    fail("dxmt9-render-state requires at least one state");
  }
  return true;
}

CompareFunc parseCompareFunc(std::string_view text) {
  const auto token = normalizeToken(text);
  if (token == "never") {
    return CompareFunc::Never;
  }
  if (token == "less") {
    return CompareFunc::Less;
  }
  if (token == "equal") {
    return CompareFunc::Equal;
  }
  if (token == "lessequal" || token == "le") {
    return CompareFunc::LessEqual;
  }
  if (token == "greater") {
    return CompareFunc::Greater;
  }
  if (token == "notequal") {
    return CompareFunc::NotEqual;
  }
  if (token == "greaterequal" || token == "ge") {
    return CompareFunc::GreaterEqual;
  }
  if (token == "always") {
    return CompareFunc::Always;
  }
  fail("unsupported comparison function");
}

std::vector<u8> parseHexWords(std::string_view text) {
  std::vector<u8> bytes;
  std::string line(text);
  const auto semicolon = line.find(';');
  if (semicolon != std::string::npos) {
    line.resize(semicolon);
  }
  std::istringstream stream(line);
  std::string token;
  while (stream >> token) {
    if (token.empty()) {
      continue;
    }
    if (token.starts_with("0x") || token.starts_with("0X")) {
      token = token.substr(2);
    }
    token.erase(std::remove_if(token.begin(), token.end(),
                               [](unsigned char c) { return c == ',' || c == ';'; }),
                token.end());
    if (token.empty()) {
      continue;
    }
    const auto word = static_cast<u32>(std::stoul(token, nullptr, 16));
    const auto raw = std::bit_cast<std::array<u8, 4>>(word);
    bytes.insert(bytes.end(), raw.begin(), raw.end());
  }
  return bytes;
}

std::optional<SourceExpectation> parseSourceExpectation(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string expect;
  std::string source;
  std::string contains;
  if (!(stream >> expect >> source >> contains)) {
    return std::nullopt;
  }
  if (expect != "expect-source" || contains != "contains") {
    return std::nullopt;
  }
  SourceExpectation expectation;
  expectation.kind =
      normalizeToken(source) == "vertex" ? ShaderSection::Kind::Vertex : ShaderSection::Kind::Pixel;
  const auto firstQuote = line.find('"');
  const auto lastQuote = line.rfind('"');
  if (firstQuote == std::string_view::npos || lastQuote == firstQuote) {
    fail("expect-source requires a quoted substring");
  }
  expectation.needle = std::string(line.substr(firstQuote + 1, lastQuote - firstQuote - 1));
  return expectation;
}

std::optional<ProbeExpectation> parseProbe(std::string_view line) {
  ProbeExpectation probe;
  float r = 0.0f;
  float g = 0.0f;
  float b = 0.0f;
  float a = 0.0f;
  unsigned tolerance = 0;
  if (std::sscanf(std::string(line).c_str(), "probe (%u, %u) rgba(%f , %f , %f , %f) %u", &probe.x,
                  &probe.y, &r, &g, &b, &a, &tolerance) != 7 &&
      std::sscanf(std::string(line).c_str(), "probe (%u, %u) rgba(%f,%f,%f,%f) %u", &probe.x,
                  &probe.y, &r, &g, &b, &a, &tolerance) != 7) {
    return std::nullopt;
  }
  probe.expected = toBGRA({r, g, b, a});
  probe.tolerance = tolerance;
  return probe;
}

std::optional<ProbeExpectation> parseProbeCompleted(std::string_view line) {
  // `probe-completed (x, y)` records that the pixel at (x, y) reached
  // the framebuffer with any value other than the clear color. Used
  // for fp_special-style IEEE-754 special-value probes where the
  // implementation-defined hardware output may not be predictable.
  ProbeExpectation probe;
  if (std::sscanf(std::string(line).c_str(), "probe-completed (%u, %u)", &probe.x, &probe.y) != 2) {
    return std::nullopt;
  }
  probe.acceptAnyNonClear = true;
  return probe;
}

std::optional<ProbeExpectation> parseRenderTargetProbe(std::string_view line) {
  ProbeExpectation probe;
  float r = 0.0f;
  float g = 0.0f;
  float b = 0.0f;
  float a = 0.0f;
  unsigned tolerance = 0;
  if (std::sscanf(std::string(line).c_str(), "probe-rt %u (%u, %u) rgba(%f , %f , %f , %f) %u",
                  &probe.target, &probe.x, &probe.y, &r, &g, &b, &a, &tolerance) != 8 &&
      std::sscanf(std::string(line).c_str(), "probe-rt %u (%u, %u) rgba(%f,%f,%f,%f) %u",
                  &probe.target, &probe.x, &probe.y, &r, &g, &b, &a, &tolerance) != 8) {
    return std::nullopt;
  }
  probe.expected = toBGRA({r, g, b, a});
  probe.tolerance = tolerance;
  return probe;
}

std::optional<ColorRGBA> parseClear(std::string_view line) {
  float r = 0.0f;
  float g = 0.0f;
  float b = 0.0f;
  float a = 0.0f;
  if (std::sscanf(std::string(line).c_str(), "clear rgba(%f , %f , %f , %f)", &r, &g, &b, &a) !=
          4 &&
      std::sscanf(std::string(line).c_str(), "clear rgba(%f,%f,%f,%f)", &r, &g, &b, &a) != 4) {
    return std::nullopt;
  }
  return ColorRGBA{r, g, b, a};
}

std::optional<float> parseClearDepth(std::string_view line) {
  float depth = 0.0f;
  if (std::sscanf(std::string(line).c_str(), "dxmt9-clear-depth %f", &depth) != 1) {
    return std::nullopt;
  }
  return std::clamp(depth, 0.0f, 1.0f);
}

std::optional<Viewport> parseDxmt9Viewport(std::string_view line) {
  std::istringstream stream{std::string(line)};
  std::string command;
  Viewport viewport;
  if (!(stream >> command) || command != "dxmt9-viewport") {
    return std::nullopt;
  }
  if (!(stream >> viewport.x >> viewport.y >> viewport.width >> viewport.height)) {
    fail("invalid dxmt9-viewport command");
  }
  if (viewport.width == 0 || viewport.height == 0) {
    fail("dxmt9-viewport requires non-zero dimensions");
  }
  if (stream >> viewport.minZ) {
    if (!(stream >> viewport.maxZ)) {
      fail("dxmt9-viewport requires both minZ and maxZ");
    }
    std::string extra;
    if (stream >> extra) {
      fail("dxmt9-viewport has extra values");
    }
  } else {
    viewport.minZ = 0.0f;
    viewport.maxZ = 1.0f;
  }
  return viewport;
}

void parseTestLine(CorpusTest& test, std::string_view rawLine) {
  auto line = trim(rawLine);
  if (line.empty() || line.starts_with(';')) {
    if (line == "; [provenance]") {
      test.provenanceSeen = true;
    } else if (line.starts_with("; source:")) {
      test.sourceSeen = true;
    } else if (line.starts_with("; oracle:")) {
      test.oracleSeen = true;
    }
    return;
  }

  if (line.starts_with("dxmt9-sequence ")) {
    test.sequenceCommands.emplace_back(line.substr(15));
    return;
  }

  if (line == "draw quad" || line == "draw triangle") {
    test.drawQuad = true;
    return;
  }

  if (line == "dxmt9-draw-textured-quad") {
    test.drawDxmt9TexturedQuad = true;
    return;
  }

  if (line == "dxmt9-draw-textured-quad-diffuse-alpha") {
    test.drawDxmt9TexturedQuadDiffuseAlpha = true;
    return;
  }

  if (line == "dxmt9-draw-textured-quad-rhw-gradient") {
    test.drawDxmt9TexturedQuadRhwGradient = true;
    return;
  }

  if (line == "dxmt9-draw-textured-quad-overscan") {
    test.drawDxmt9TexturedQuadOverscan = true;
    return;
  }

  if (line == "dxmt9-draw-textured-quad-tex2") {
    test.drawDxmt9TexturedQuadTex2 = true;
    return;
  }

  if (line == "dxmt9-draw-textured-quad-xyz") {
    test.drawDxmt9TexturedQuadXyz = true;
    return;
  }

  if (line == "dxmt9-draw-solid-quad") {
    test.drawDxmt9SolidQuad = true;
    return;
  }

  if (auto solidRect = parseDxmt9SolidRect(line)) {
    test.solidRectDraws.push_back(*solidRect);
    return;
  }

  if (auto solidQuadXyzDepth = parseDxmt9SolidQuadXyzDepth(line)) {
    test.solidQuadXyzDepthDraws.push_back(*solidQuadXyzDepth);
    return;
  }

  if (auto tex3 = parseDxmt9TexturedQuadTex3(line)) {
    test.drawDxmt9TexturedQuadTex3 = *tex3;
    return;
  }

  if (line == "dxmt9-draw-vs-color-triangle") {
    test.drawDxmt9VsColorTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-vs-indexed-color-triangle") {
    test.drawDxmt9VsIndexedColorTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-vs-indexed-up-color-triangle") {
    test.drawDxmt9VsIndexedUpColorTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-vs-multistream-color-triangle") {
    test.drawDxmt9VsMultistreamColorTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-vs-normal-color-triangle") {
    test.drawDxmt9VsNormalColorTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-vs-normal-decl-transition") {
    test.drawDxmt9VsNormalDeclTransition = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-then-vs-color-triangle") {
    test.drawDxmt9FfpThenVsColorTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-vs-color-triangle-then-ffp") {
    test.drawDxmt9VsColorTriangleThenFfp = true;
    return;
  }

  if (line == "dxmt9-draw-vface-facing-quads") {
    test.drawDxmt9VFaceFacingQuads = true;
    return;
  }

  if (line == "dxmt9-draw-position-index-quad") {
    test.drawDxmt9PositionIndexQuad = true;
    return;
  }

  if (line == "dxmt9-draw-vs-multistream-textured-quad") {
    test.drawDxmt9VsMultistreamTexturedQuad = true;
    return;
  }

  if (line == "dxmt9-draw-vs-skinned-triangle") {
    test.drawDxmt9VsSkinnedTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-vs-float16-color-quads") {
    test.drawDxmt9VsFloat16ColorQuads = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-vertex-blend-triangle") {
    test.drawDxmt9FfpVertexBlendTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-vertex-blend-2weights-triangle") {
    test.drawDxmt9FfpVertexBlend2WeightsTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-vertex-blend-3weights-triangle") {
    test.drawDxmt9FfpVertexBlend3WeightsTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-vertex-blend-indexed-triangle") {
    test.drawDxmt9FfpVertexBlendIndexedTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-vertex-blend-fvf-xyzb2-triangle") {
    test.drawDxmt9FfpVertexBlendFvfXyzb2Triangle = true;
    return;
  }
  if (line == "dxmt9-draw-ffp-tci-normal-quad") {
    test.drawDxmt9FfpGeneratedNormalQuad = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-flat-normal-quad") {
    test.drawDxmt9FfpFlatNormalQuad = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-decl-defaults-quad") {
    test.drawDxmt9FfpDeclDefaultsQuad = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-color-vertex-quad") {
    test.drawDxmt9FfpColorVertexQuad = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-lit-directional-quad") {
    test.drawDxmt9FfpLitDirectionalQuad = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-specular-directional-quad") {
    test.drawDxmt9FfpSpecularDirectionalQuad = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-positiont-specular-quad") {
    test.drawDxmt9FfpPositionTSpecularQuad = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-xyzw-color-quad") {
    test.drawDxmt9FfpXyzwColorQuad = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-ambient-emissive-material-quad") {
    test.drawDxmt9FfpAmbientEmissiveMaterialQuad = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-ambient-color-emissive-material-quad") {
    test.drawDxmt9FfpAmbientColorEmissiveMaterialQuad = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-gouraud-triangle") {
    test.drawDxmt9FfpGouraudTriangle = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-point-default") {
    test.drawDxmt9FfpPointDefault = true;
    return;
  }

  if (line == "dxmt9-draw-odepth-overlap") {
    test.drawDxmt9ODepthOverlap = true;
    return;
  }

  if (line == "dxmt9-draw-ffp-zwrite-disable-overlap") {
    test.drawDxmt9ZWriteDisableOverlap = true;
    return;
  }

  if (line == "dxmt9-draw-null-rt-depth-occlusion") {
    test.drawDxmt9NullRtDepthOcclusion = true;
    return;
  }

  if (line == "dxmt9-draw-resz-intz-sample") {
    test.drawDxmt9ReszIntzSample = true;
    return;
  }

  if (auto clear = parseClear(line)) {
    test.clearColor = *clear;
    return;
  }

  if (auto depth = parseClearDepth(line)) {
    test.clearDepth = *depth;
    return;
  }

  if (auto viewport = parseDxmt9Viewport(line)) {
    test.viewport = *viewport;
    return;
  }

  if (auto scissor = parseDxmt9Scissor(line)) {
    test.scissor = *scissor;
    return;
  }

  if (auto probe = parseProbe(line)) {
    test.probes.push_back(*probe);
    return;
  }

  if (auto probe = parseProbeCompleted(line)) {
    test.probes.push_back(*probe);
    return;
  }

  if (auto probe = parseRenderTargetProbe(line)) {
    test.probes.push_back(*probe);
    return;
  }

  if (auto texture = parseDxmt9Texture(line)) {
    test.textureSetups.push_back(std::move(*texture));
    return;
  }

  if (auto texture = parseDxmt9TextureRaw(line)) {
    test.textureSetups.push_back(std::move(*texture));
    return;
  }

  if (auto texture = parseDxmt9CubeTexture(line)) {
    test.textureSetups.push_back(std::move(*texture));
    return;
  }

  if (auto texture = parseDxmt9VolumeTextureRaw(line)) {
    test.textureSetups.push_back(std::move(*texture));
    return;
  }

  if (parseDxmt9TextureMip(test, line)) {
    return;
  }

  if (auto sampler = parseDxmt9Sampler(line)) {
    test.samplerSetups.push_back(std::move(*sampler));
    return;
  }

  if (auto stage = parseDxmt9TextureStage(line)) {
    test.textureStageSetups.push_back(std::move(*stage));
    return;
  }

  if (auto transform = parseDxmt9TextureTransform(line)) {
    test.textureTransformSetups.push_back(*transform);
    return;
  }

  if (auto transform = parseDxmt9Transform(line)) {
    test.transformSetups.push_back(*transform);
    return;
  }

  if (auto bind = parseDxmt9BindTexture(line)) {
    test.textureBinds.push_back(*bind);
    return;
  }

  if (auto update = parseDxmt9TextureUpdate(line)) {
    test.textureUpdates.push_back(*update);
    return;
  }

  if (auto generation = parseDxmt9GenerateMips(line)) {
    test.textureMipGenerations.push_back(*generation);
    return;
  }

  if (auto lod = parseDxmt9TextureLod(line)) {
    test.textureLods.push_back(*lod);
    return;
  }

  if (auto shaderConst = parseDxmt9ShaderFloatConst(line)) {
    test.shaderFloatConsts.push_back(*shaderConst);
    return;
  }

  if (auto target = parseDxmt9RenderTarget(line)) {
    test.renderTargetSetups.push_back(*target);
    return;
  }

  if (auto clipPlane = parseDxmt9ClipPlane(line)) {
    test.clipPlaneSetups.push_back(*clipPlane);
    return;
  }

  if (parseDxmt9RenderState(test, line)) {
    return;
  }

  if (auto sourceExpectation = parseSourceExpectation(line)) {
    test.sourceExpectations.push_back(*sourceExpectation);
    return;
  }

  if (line.starts_with("clip-plane-mask")) {
    std::istringstream stream{std::string(line)};
    std::string label;
    if (!(stream >> label >> test.clipPlaneMask)) {
      fail("invalid clip-plane-mask command");
    }
    return;
  }

  if (line.starts_with("alpha-test")) {
    std::istringstream stream{std::string(line)};
    std::string label;
    std::string mode;
    if (!(stream >> label >> mode)) {
      fail("invalid alpha-test command");
    }
    if (normalizeToken(mode) == "disable" || normalizeToken(mode) == "disabled") {
      test.alphaTestEnable = false;
      return;
    }
    std::string funcName;
    float ref = 0.0f;
    if (!(stream >> funcName >> ref)) {
      fail("invalid alpha-test enable command");
    }
    test.alphaTestEnable = true;
    test.alphaTestFunc = parseCompareFunc(funcName);
    test.alphaRef = ref;
    return;
  }

  fail(std::string("unrecognized test command: ") + std::string(line));
}

CorpusTest parseCorpusFile(const std::string& path) {
  std::ifstream file(path);
  if (!file) {
    fail("failed to open shader test file");
  }

  CorpusTest test;
  test.path = path;

  enum class Section {
    None,
    Require,
    VertexHex,
    PixelHex,
    Test,
  };

  Section section = Section::None;
  std::string line;
  while (std::getline(file, line)) {
    const auto trimmed = trim(line);
    if (trimmed.empty()) {
      continue;
    }
    if (trimmed.starts_with(';')) {
      parseTestLine(test, trimmed);
      continue;
    }
    if (trimmed.starts_with('[') && trimmed.ends_with(']')) {
      const auto header = normalizeToken(trimmed.substr(1, trimmed.size() - 2));
      if (header == "require") {
        section = Section::Require;
      } else if (header == "vertexshaderd3dbchex") {
        section = Section::VertexHex;
        test.vertexShader = ShaderSection{ShaderSection::Kind::Vertex, {}};
      } else if (header == "pixelshaderd3dbchex") {
        section = Section::PixelHex;
        test.pixelShader = ShaderSection{ShaderSection::Kind::Pixel, {}};
      } else if (header == "test") {
        section = Section::Test;
      } else {
        section = Section::None;
      }
      continue;
    }

    switch (section) {
      case Section::None:
        break;
      case Section::Require: {
        const auto requirement = normalizeToken(trimmed);
        if (requirement.find("shadermodel") != std::string::npos) {
          // Accepted but not enforced beyond the current backend's own shader model support.
        }
        break;
      }
      case Section::VertexHex: {
        auto chunk = parseHexWords(trimmed);
        auto& bytecode = test.vertexShader->bytecode;
        bytecode.insert(bytecode.end(), chunk.begin(), chunk.end());
      } break;
      case Section::PixelHex: {
        auto chunk = parseHexWords(trimmed);
        auto& bytecode = test.pixelShader->bytecode;
        bytecode.insert(bytecode.end(), chunk.begin(), chunk.end());
      } break;
      case Section::Test:
        parseTestLine(test, trimmed);
        break;
    }
  }

  if (!test.provenanceSeen || !test.sourceSeen || !test.oracleSeen) {
    fail("missing provenance block");
  }

  return test;
}

std::string shaderSourceToString(dxmt9_u64 shaderHandle) {
  const char* source = dxmt9_winemetal_shader_source(shaderHandle);
  if (!source) {
    fail("shader source missing");
  }
  const dxmt9_u64 size = dxmt9_winemetal_shader_source_size(shaderHandle);
  if (size == 0) {
    fail("shader source size missing");
  }
  return std::string(source, static_cast<size_t>(size));
}

std::string compileShaderSource(const ShaderSection& section, const CorpusTest& test) {
  WinemetalShaderCompileRequest request{};
  request.kind = section.kind == ShaderSection::Kind::Vertex ? WinemetalShaderKind_D3DBytecodeVertex
                                                             : WinemetalShaderKind_D3DBytecodePixel;
  request.bytecode = section.bytecode.empty() ? nullptr : section.bytecode.data();
  request.bytecodeSize = static_cast<dxmt9_u64>(section.bytecode.size());
  request.bytecodeHash = hashBytes(std::as_bytes(std::span(section.bytecode)));
  request.clipPlaneMask = test.clipPlaneMask;
  request.alphaTestEnable = test.alphaTestEnable ? 1u : 0u;
  request.alphaTestFunc = static_cast<u32>(test.alphaTestFunc);
  request.alphaRef = test.alphaRef;
  const auto handle = dxmt9_winemetal_compile_shader(&request);
  if (handle == 0) {
    fail("shader compilation failed");
  }
  const auto source = shaderSourceToString(handle);
  dxmt9_winemetal_destroy_shader(handle);
  return source;
}

std::string compileDefaultFfpSource(ShaderSection::Kind kind, const CorpusTest& test) {
  DeviceState state;
  state.reset();
  for (const auto& renderState : test.renderStateSetups) {
    state.renderStates[renderState.state] = renderState.value;
  }
  for (const auto& stage : test.textureStageSetups) {
    if (stage.stage >= state.textureStageStates.size()) {
      fail("dxmt9 texture stage source setup out of range");
    }
    for (const auto& [key, value] : stage.states) {
      state.textureStageStates[stage.stage][key] = value;
    }
  }
  if (test.alphaTestEnable) {
    state.renderStates[RS_ALPHA_TEST_ENABLE] = 1;
    state.renderStates[RS_ALPHA_FUNC] = static_cast<u32>(test.alphaTestFunc);
    state.renderStates[RS_ALPHA_REF] =
        static_cast<u32>(std::lround(std::clamp(test.alphaRef, 0.0f, 1.0f) * 255.0f));
  }

  WinemetalShaderCompileRequest request{};
  request.clipPlaneMask = test.clipPlaneMask;
  request.alphaTestEnable = test.alphaTestEnable ? 1u : 0u;
  request.alphaTestFunc = static_cast<u32>(test.alphaTestFunc);
  request.alphaRef = test.alphaRef;
  request.textured = std::any_of(test.textureBinds.begin(), test.textureBinds.end(),
                                 [](const TextureBind& bind) { return bind.stage == 0; })
                         ? 1u
                         : 0u;

  if (kind == ShaderSection::Kind::Vertex) {
    const auto key = makeFfpVertexKey(state);
    request.kind = WinemetalShaderKind_FfpVertex;
    request.variantKey = &key;
    const auto handle = dxmt9_winemetal_compile_shader(&request);
    if (handle == 0) {
      fail("ffp vertex shader compilation failed");
    }
    const auto source = shaderSourceToString(handle);
    dxmt9_winemetal_destroy_shader(handle);
    return source;
  }

  const auto key = makeFfpPixelKey(state);
  request.kind = WinemetalShaderKind_FfpPixel;
  request.variantKey = &key;
  const auto handle = dxmt9_winemetal_compile_shader(&request);
  if (handle == 0) {
    fail("ffp pixel shader compilation failed");
  }
  const auto source = shaderSourceToString(handle);
  dxmt9_winemetal_destroy_shader(handle);
  return source;
}

template <typename T, size_t N>
std::shared_ptr<Buffer> createVertexBufferWithData(Device& device, const std::array<T, N>& data) {
  auto buffer = device.createBuffer({
      static_cast<u32>(sizeof(T) * N),
      Pool::Default,
      UsageVertexBuffer,
  });
  if (!buffer) {
    fail("dxmt9 vertex buffer creation failed");
  }
  auto region = buffer->lock(0, sizeof(T) * N, 0);
  if (!region.data || region.pitch < sizeof(T) * N) {
    fail("dxmt9 vertex buffer lock failed");
  }
  std::memcpy(region.data, data.data(), sizeof(T) * N);
  buffer->unlock();
  return buffer;
}

template <typename T, size_t N>
std::shared_ptr<Buffer> createIndexBufferWithData(Device& device, const std::array<T, N>& data) {
  auto buffer = device.createBuffer({
      static_cast<u32>(sizeof(T) * N),
      Pool::Default,
      UsageIndexBuffer,
  });
  if (!buffer) {
    fail("dxmt9 index buffer creation failed");
  }
  auto region = buffer->lock(0, sizeof(T) * N, 0);
  if (!region.data || region.pitch < sizeof(T) * N) {
    fail("dxmt9 index buffer lock failed");
  }
  std::memcpy(region.data, data.data(), sizeof(T) * N);
  buffer->unlock();
  return buffer;
}

void expectContains(const std::string& haystack, const std::string& needle,
                    const std::string& path) {
  if (haystack.find(needle) == std::string::npos) {
    std::ostringstream out;
    out << path << ": missing expected substring: " << needle;
    fail(out.str());
  }
}

#include "direct_wire_shader_runner.cpp"

void runCorpusFile(const std::string& path) {
  auto test = parseCorpusFile(path);

  std::string vertexSource;
  std::string pixelSource;
  const bool needsVertexSource = std::any_of(
      test.sourceExpectations.begin(), test.sourceExpectations.end(),
      [](const auto& expectation) { return expectation.kind == ShaderSection::Kind::Vertex; });
  const bool needsPixelSource = std::any_of(
      test.sourceExpectations.begin(), test.sourceExpectations.end(),
      [](const auto& expectation) { return expectation.kind == ShaderSection::Kind::Pixel; });
  if (test.vertexShader) {
    vertexSource = compileShaderSource(*test.vertexShader, test);
  } else if (needsVertexSource) {
    vertexSource = compileDefaultFfpSource(ShaderSection::Kind::Vertex, test);
  }
  if (test.pixelShader) {
    pixelSource = compileShaderSource(*test.pixelShader, test);
  } else if (needsPixelSource) {
    pixelSource = compileDefaultFfpSource(ShaderSection::Kind::Pixel, test);
  }

  for (const auto& expectation : test.sourceExpectations) {
    const auto& source =
        expectation.kind == ShaderSection::Kind::Vertex ? vertexSource : pixelSource;
    expectContains(source, expectation.needle, path);
  }

  const bool needsRuntime =
      test.clearColor.has_value() || !test.probes.empty() || test.drawQuad ||
      test.drawDxmt9TexturedQuad || test.drawDxmt9TexturedQuadDiffuseAlpha ||
      test.drawDxmt9TexturedQuadRhwGradient || test.drawDxmt9TexturedQuadTex2 ||
      test.drawDxmt9TexturedQuadTex3.has_value() || test.drawDxmt9TexturedQuadOverscan ||
      test.drawDxmt9TexturedQuadXyz || test.drawDxmt9SolidQuad || test.drawDxmt9VsColorTriangle ||
      test.drawDxmt9VsIndexedColorTriangle || test.drawDxmt9VsIndexedUpColorTriangle ||
      test.drawDxmt9VsMultistreamColorTriangle || test.drawDxmt9FfpThenVsColorTriangle ||
      test.drawDxmt9VsColorTriangleThenFfp || test.drawDxmt9VsNormalColorTriangle ||
      test.drawDxmt9VsNormalDeclTransition || test.drawDxmt9VFaceFacingQuads ||
      test.drawDxmt9PositionIndexQuad || test.drawDxmt9VsMultistreamTexturedQuad ||
      test.drawDxmt9VsSkinnedTriangle || test.drawDxmt9VsFloat16ColorQuads ||
      test.drawDxmt9FfpVertexBlendTriangle || test.drawDxmt9FfpGeneratedNormalQuad ||
      test.drawDxmt9FfpFlatNormalQuad || test.drawDxmt9FfpDeclDefaultsQuad ||
      test.drawDxmt9FfpColorVertexQuad || test.drawDxmt9FfpLitDirectionalQuad ||
      test.drawDxmt9FfpSpecularDirectionalQuad || test.drawDxmt9FfpPositionTSpecularQuad ||
      test.drawDxmt9FfpXyzwColorQuad || test.drawDxmt9FfpAmbientEmissiveMaterialQuad ||
      test.drawDxmt9FfpAmbientColorEmissiveMaterialQuad || test.drawDxmt9FfpGouraudTriangle ||
      test.drawDxmt9FfpPointDefault || test.drawDxmt9ODepthOverlap ||
      test.drawDxmt9ZWriteDisableOverlap || test.drawDxmt9NullRtDepthOcclusion ||
      test.drawDxmt9ReszIntzSample || !test.solidRectDraws.empty() ||
      !test.solidQuadXyzDepthDraws.empty() || !test.textureSetups.empty() ||
      !test.samplerSetups.empty() || !test.textureStageSetups.empty() ||
      !test.textureTransformSetups.empty() || !test.textureBinds.empty() ||
      !test.renderTargetSetups.empty() || !test.textureUpdates.empty() ||
      !test.textureMipGenerations.empty() || !test.textureLods.empty() ||
      !test.clipPlaneSetups.empty() || !test.renderStateSetups.empty() ||
      test.viewport.has_value() || test.scissor.has_value() || test.colorWriteMask.has_value() ||
      test.zEnable.has_value() || test.zWriteEnable.has_value() || test.zFunc.has_value() ||
      test.cullMode.has_value() || test.clearDepth.has_value() || test.alphaTestEnable;
  if (!needsRuntime) {
    return;
  }
  runDirectWire(test);
}

std::vector<std::string> manifestFiles(const std::string& manifestPath) {
  std::ifstream file(manifestPath);
  if (!file) {
    fail("failed to open manifest");
  }
  std::vector<std::string> files;
  std::string line;
  while (std::getline(file, line)) {
    auto trimmed = trim(line);
    if (!trimmed.starts_with("file")) {
      continue;
    }
    const auto firstQuote = trimmed.find('"');
    const auto lastQuote = trimmed.rfind('"');
    if (firstQuote == std::string::npos || lastQuote <= firstQuote) {
      continue;
    }
    files.emplace_back(trimmed.substr(firstQuote + 1, lastQuote - firstQuote - 1));
  }
  return files;
}

int runManifest(const std::string& manifestPath) {
  const auto baseDir = std::filesystem::path(manifestPath).parent_path();
  for (const auto& file : manifestFiles(manifestPath)) {
    const auto path = (baseDir / file).string();
    std::cout << "=== " << file << " ===\n";
    runCorpusFile(path);
  }
  return 0;
}

struct ScopedEnvVar {
  std::string name;
  bool hadValue = false;
  std::string oldValue;

  explicit ScopedEnvVar(const char* envName) : name(envName) {
    if (const char* cur = std::getenv(envName)) {
      hadValue = true;
      oldValue = cur;
    }
  }
  ~ScopedEnvVar() {
    if (hadValue) {
      ::setenv(name.c_str(), oldValue.c_str(), 1);
    } else {
      ::unsetenv(name.c_str());
    }
  }
  ScopedEnvVar(const ScopedEnvVar&) = delete;
  ScopedEnvVar& operator=(const ScopedEnvVar&) = delete;
};

int runDiffAirManifest(const std::string& manifestPath, const std::string& certifyAirValidator = {},
                       const std::string& certifyMslValidator = {},
                       const std::string& certifyD3dbcValidator = {}) {
  const auto baseDir = std::filesystem::path(manifestPath).parent_path();
  const auto files = manifestFiles(manifestPath);

  const bool certifyD3dbcEnabled = !certifyD3dbcValidator.empty();
  dxmt9::d3dbc::D3dbcValidatorClient d3dbcCertClient;
  if (certifyD3dbcEnabled) {
    std::string err;
    if (!d3dbcCertClient.start(certifyD3dbcValidator, &err)) {
      std::cerr << "failed to launch D3DBC validator '" << certifyD3dbcValidator << "': " << err
                << "\n";
      return 1;
    }
  }

  const bool certifyEnabled = !certifyAirValidator.empty();
  dxmt9::air::AirValidatorClient certClient;
  if (certifyEnabled) {
    std::string err;
    if (!certClient.start(certifyAirValidator, &err)) {
      std::cerr << "failed to launch AIR validator '" << certifyAirValidator << "': " << err
                << "\n";
      return 1;
    }
  }

  const bool certifyMslEnabled = !certifyMslValidator.empty();
  dxmt9::msl::MslValidatorClient mslCertClient;
  if (certifyMslEnabled) {
    std::string err;
    if (!mslCertClient.start(certifyMslValidator, &err)) {
      std::cerr << "failed to launch MSL validator '" << certifyMslValidator << "': " << err
                << "\n";
      return 1;
    }
  }

  u64 totalFiles = 0;
  u64 parseSkipped = 0;
  u64 decodeEmpty = 0;
  u64 programmableShaders = 0;
  u64 ssaVerified = 0;
  u64 airEmitted = 0;
  u64 airMetalLoaded = 0;
  u64 airMismatch = 0;
  u64 airCertifiedValid = 0;
  u64 airCertifiedRejected = 0;
  u64 mslCertifiedValid = 0;
  u64 mslCertifiedRejected = 0;
  u64 d3dbcCertifiedValid = 0;
  u64 d3dbcCertifiedRejected = 0;
  std::unordered_map<std::string, u64> fallbackCounts;
  std::vector<std::string> directWirePaths;

  auto auditSection = [&](const std::string& file, const ShaderSection& section) {
    dxmt9::core::ShaderBytecode code;
    code.bytes = section.bytecode;
    const u64 hash = hashBytes(std::as_bytes(std::span(section.bytecode)));
    code.hash = hash;
    const dxmt9::core::ShaderRef ref = dxmt9::core::ShaderRef::makeBytecode(hash, std::move(code));

    const bool isVertex = (section.kind == ShaderSection::Kind::Vertex);
    const auto decoded = dxmt9::translator::test::decodeD3DBytecodeForTest(
        ref, isVertex, dxmt9::core::fixture::DrawDesc{});
    if (decoded.instructions.empty()) {
      ++decodeEmpty;
      return;
    }
    ++programmableShaders;

    dxmt9::ir::IrModule ir;
    dxmt9::ir::LowerTranslationTrace lowerTrace;
    if (certifyD3dbcEnabled) {
      const size_t nWords = section.bytecode.size() / sizeof(u32);
      std::vector<u32> rawWords(nWords);
      if (nWords > 0u) {
        std::memcpy(rawWords.data(), section.bytecode.data(), nWords * sizeof(u32));
      }
      ir = dxmt9::ir::lowerD3dbcToSsaIrWithTrace(rawWords, decoded, lowerTrace);
    } else {
      ir = dxmt9::ir::lowerD3dbcToSsaIr(decoded);
    }
    dxmt9::ir::OptTranslationTrace optTrace;
    if (certifyMslEnabled) {
      dxmt9::ir::optimizeSsaIrWithTrace(ir, optTrace, {}, /*fastMath=*/true);
    } else {
      dxmt9::ir::optimizeSsaIr(ir);
    }
    const auto vr = dxmt9::ir::verifyIr(ir);
    if (!vr) {
      const auto sFail =
          dxmt9::air::emitSsaIrToMetallib(ir, {.abiMode = dxmt9::air::AirAbiMode::Standalone});
      const auto rFail =
          dxmt9::air::emitSsaIrToMetallib(ir, {.abiMode = dxmt9::air::AirAbiMode::RuntimeDirect});
      if (sFail || rFail) {
        std::cerr << "AIR fail-closed violation on invalid SSA IR in " << file << "\n";
        ++airMismatch;
      }
      const std::string key = std::string("ssa_verify:") +
                              (vr.error().message.empty() ? "unknown" : vr.error().message);
      ++fallbackCounts[key];
      return;
    }
    ++ssaVerified;

    if (certifyD3dbcEnabled) {
      const auto verdict = d3dbcCertClient.validateLowerTrace(lowerTrace.lowerTraceV1Text);
      if (verdict.valid) {
        ++d3dbcCertifiedValid;
      } else {
        std::cerr << "D3DBC certified validator REJECT for " << file << " ("
                  << (isVertex ? "VS" : "PS") << "): " << verdict.reason << "\n";
        ++d3dbcCertifiedRejected;
        ++airMismatch;
      }
    }

    dxmt9::ir::IrModule abiIr = ir;
    dxmt9::drawshader::ShaderSourceContext abiCtx;
    if (isVertex) {
      abiCtx.vertexShader = ref;
    } else {
      abiCtx.pixelShader = ref;
    }
    dxmt9::ir::AbiTranslationTrace abiTrace;
    if (certifyMslEnabled) {
      dxmt9::ir::lowerRuntimeAbiWithTrace(abiIr, &decoded, abiCtx, abiTrace, /*fastMath=*/true);
    } else {
      dxmt9::ir::lowerRuntimeAbi(abiIr, &decoded, abiCtx, /*fastMath=*/true);
    }
    const auto abiVr = dxmt9::ir::verifyIr(abiIr);
    if (!abiVr) {
      std::cerr << "post-ABI SSA IR verify failed in " << file << " (" << (isVertex ? "VS" : "PS")
                << "): " << abiVr.error().message << "\n";
      ++airMismatch;
      return;
    }

    if (certifyMslEnabled) {
      const auto checkMslStage = [&](std::string_view stage,
                                     const dxmt9::msl::MslValidatorVerdict& verdict) {
        if (verdict.valid) {
          ++mslCertifiedValid;
        } else {
          std::cerr << "MSL certified validator REJECT for " << file << " ("
                    << (isVertex ? "VS" : "PS") << ", " << stage << "): " << verdict.reason << "\n";
          ++mslCertifiedRejected;
          ++airMismatch;
        }
      };
      checkMslStage("opt", mslCertClient.validateOptTrace(optTrace.optTraceV1Text));
      checkMslStage("abi", mslCertClient.validateAbiTrace(abiTrace.abiTraceV1Text));
      auto mslRes = dxmt9::ir::tryEmitRuntimeMslWithTrace(abiIr, /*fastMath=*/true);
      if (!mslRes) {
        std::cerr << "MSL emit with trace failed for " << file << " (" << (isVertex ? "VS" : "PS")
                  << "): " << mslRes.error() << "\n";
        ++mslCertifiedRejected;
        ++airMismatch;
      } else {
        checkMslStage("msl", mslCertClient.validateMslTrace(mslRes->trace.mslTraceV1Text));
      }
    }

    bool hasPreAbiSampleFields = false;
    for (const auto& inst : ir.instructions) {
      if (inst.dead) continue;
      if (const auto* st = std::get_if<dxmt9::ir::SampleTex>(&inst.payload)) {
        if (st->allowPs1StageProjection || st->ps1BumpDelta.has_value()) {
          hasPreAbiSampleFields = true;
          break;
        }
      }
    }

    dxmt9::air::AirEmitResult standalone =
        std::unexpected(std::string("requires_runtime_abi_ps1_sample"));
    dxmt9::air::AirEmitResult runtimeDirect;
    std::string standaloneTrace;
    std::string runtimeTrace;
    if (certifyEnabled) {
      if (!hasPreAbiSampleFields) {
        auto sWt = dxmt9::air::emitSsaIrToMetallibWithTrace(
            ir, {.abiMode = dxmt9::air::AirAbiMode::Standalone});
        if (sWt) {
          standalone = std::move(sWt->emit);
          standaloneTrace = std::move(sWt->trace.traceV1Text);
        } else {
          standalone = std::unexpected(sWt.error());
        }
      }
      auto rWt = dxmt9::air::emitSsaIrToMetallibWithTrace(
          abiIr, {.abiMode = dxmt9::air::AirAbiMode::RuntimeDirect});
      if (rWt) {
        runtimeDirect = std::move(rWt->emit);
        runtimeTrace = std::move(rWt->trace.traceV1Text);
      } else {
        runtimeDirect = std::unexpected(rWt.error());
      }
    } else {
      if (!hasPreAbiSampleFields) {
        standalone =
            dxmt9::air::emitSsaIrToMetallib(ir, {.abiMode = dxmt9::air::AirAbiMode::Standalone});
      }
      runtimeDirect = dxmt9::air::emitSsaIrToMetallib(
          abiIr, {.abiMode = dxmt9::air::AirAbiMode::RuntimeDirect});
    }

    if ((!hasPreAbiSampleFields && !standalone) || !runtimeDirect) {
      const std::string reason =
          (!hasPreAbiSampleFields && !standalone) ? standalone.error() : runtimeDirect.error();
      ++fallbackCounts[reason.empty() ? "air_fallback_unspecified" : reason];
      return;
    }

    if ((!hasPreAbiSampleFields && standalone->metallibBytes.empty()) ||
        runtimeDirect->metallibBytes.empty()) {
      std::cerr << "AIR empty metallib bytes on valid emit in " << file << "\n";
      ++airMismatch;
    }

    if (certifyEnabled) {
      const auto checkTrace = [&](std::string_view abi, std::string_view trace) {
        const auto verdict = certClient.validateTrace(trace);
        if (verdict.valid) {
          ++airCertifiedValid;
        } else {
          std::cerr << "AIR certified validator REJECT for " << file << " ("
                    << (isVertex ? "VS" : "PS") << ", " << abi << "): " << verdict.reason << "\n";
          ++airCertifiedRejected;
          ++airMismatch;
        }
      };
      if (!hasPreAbiSampleFields) {
        checkTrace("standalone", standaloneTrace);
      }
      checkTrace("runtime_direct", runtimeTrace);
    }

    ++airEmitted;
    const bool okStandalone =
        hasPreAbiSampleFields ||
        dxmt9::shaders::validateMetallibLoadOnSystemDevice(standalone->metallibBytes);
    const bool okRuntime =
        dxmt9::shaders::validateMetallibLoadOnSystemDevice(runtimeDirect->metallibBytes);
    if (okStandalone && okRuntime) {
      ++airMetalLoaded;
    } else {
      std::cerr << "MTLDevice newLibraryWithData rejected AIR metallib for " << file << " ("
                << (isVertex ? "VS" : "PS") << ", standalone=" << okStandalone
                << ", runtime=" << okRuntime << ")\n";
      ++airMismatch;
    }
  };

  for (const auto& file : files) {
    ++totalFiles;
    const auto path = (baseDir / file).string();
    std::optional<CorpusTest> parsed;
    try {
      parsed = parseCorpusFile(path);
    } catch (const std::exception&) {
      ++parseSkipped;
      continue;
    }
    if (parsed->vertexShader) {
      auditSection(file, *parsed->vertexShader);
    }
    if (parsed->pixelShader) {
      auditSection(file, *parsed->pixelShader);
    }
    if (std::string_view(file).starts_with("direct_wire/")) {
      directWirePaths.push_back(file);
    }
  }

  // Run supported direct_wire/ runtime corpus tests under DXMT9_SHADER_AIR_BACKEND=1.
  u64 directWireRun = 0;
  dxmt9::air::RuntimeAirCertifyStats rtCertStats{};
  dxmt9::msl::RuntimeMslCertifyStats rtMslCertStats{};
  dxmt9::d3dbc::RuntimeD3dbcCertifyStats rtD3dbcCertStats{};
  {
    ScopedEnvVar savedBackend("DXMT9_SHADER_AIR_BACKEND");
    ScopedEnvVar savedD3dbcCertMode("DXMT9_CERTIFY_D3DBC");
    ScopedEnvVar savedD3dbcCertPath("DXMT9_CERTIFY_D3DBC_VALIDATOR");
    ScopedEnvVar savedCertMode("DXMT9_CERTIFY_AIR");
    ScopedEnvVar savedCertPath("DXMT9_CERTIFY_AIR_VALIDATOR");
    ScopedEnvVar savedMslCertMode("DXMT9_CERTIFY_MSL");
    ScopedEnvVar savedMslCertPath("DXMT9_CERTIFY_MSL_VALIDATOR");
    ::setenv("DXMT9_SHADER_AIR_BACKEND", "1", 1);
    if (certifyD3dbcEnabled) {
      ::setenv("DXMT9_CERTIFY_D3DBC", "strict", 1);
      ::setenv("DXMT9_CERTIFY_D3DBC_VALIDATOR", certifyD3dbcValidator.c_str(), 1);
      dxmt9::d3dbc::resetRuntimeD3dbcCertifyStatsForTest();
    }
    if (certifyEnabled) {
      ::setenv("DXMT9_CERTIFY_AIR", "strict", 1);
      ::setenv("DXMT9_CERTIFY_AIR_VALIDATOR", certifyAirValidator.c_str(), 1);
      dxmt9::air::resetRuntimeAirCertifyStatsForTest();
    }
    if (certifyMslEnabled) {
      ::setenv("DXMT9_CERTIFY_MSL", "strict", 1);
      ::setenv("DXMT9_CERTIFY_MSL_VALIDATOR", certifyMslValidator.c_str(), 1);
      dxmt9::msl::resetRuntimeMslCertifyStatsForTest();
    }
    for (const auto& file : directWirePaths) {
      const auto path = (baseDir / file).string();
      runCorpusFile(path);
      ++directWireRun;
    }
    if (certifyD3dbcEnabled) {
      rtD3dbcCertStats = dxmt9::d3dbc::runtimeD3dbcCertifyStats();
    }
    if (certifyEnabled) {
      rtCertStats = dxmt9::air::runtimeAirCertifyStats();
    }
    if (certifyMslEnabled) {
      rtMslCertStats = dxmt9::msl::runtimeMslCertifyStats();
    }
  }

  if (certifyD3dbcEnabled) {
    if (rtD3dbcCertStats.validated == 0u || rtD3dbcCertStats.rejected != 0u ||
        rtD3dbcCertStats.validatorErrors != 0u) {
      std::cerr << "D3DBC runtime certification gate failed:"
                << " validated=" << rtD3dbcCertStats.validated
                << " rejected=" << rtD3dbcCertStats.rejected
                << " validator_errors=" << rtD3dbcCertStats.validatorErrors << "\n";
      d3dbcCertifiedRejected += rtD3dbcCertStats.rejected + rtD3dbcCertStats.validatorErrors;
      ++airMismatch;
    }
  }

  if (certifyEnabled) {
    if (rtCertStats.validated == 0u || rtCertStats.rejected != 0u ||
        rtCertStats.validatorErrors != 0u) {
      std::cerr << "AIR runtime certification gate failed:"
                << " validated=" << rtCertStats.validated << " rejected=" << rtCertStats.rejected
                << " validator_errors=" << rtCertStats.validatorErrors << "\n";
      airCertifiedRejected += rtCertStats.rejected + rtCertStats.validatorErrors;
      ++airMismatch;
    }
  }
  if (certifyMslEnabled) {
    if (rtMslCertStats.optValidated == 0u || rtMslCertStats.abiValidated == 0u ||
        rtMslCertStats.rejected != 0u || rtMslCertStats.validatorErrors != 0u) {
      std::cerr << "MSL runtime certification gate failed:"
                << " opt=" << rtMslCertStats.optValidated << " abi=" << rtMslCertStats.abiValidated
                << " msl=" << rtMslCertStats.mslValidated << " rejected=" << rtMslCertStats.rejected
                << " validator_errors=" << rtMslCertStats.validatorErrors << "\n";
      mslCertifiedRejected += rtMslCertStats.rejected + rtMslCertStats.validatorErrors;
      ++airMismatch;
    }
  }

  std::cout << "air-diff summary:"
            << " total_files=" << totalFiles << " parse_skipped=" << parseSkipped
            << " decode_empty=" << decodeEmpty << " programmable_shaders=" << programmableShaders
            << " ssa_verified=" << ssaVerified << " air_emitted=" << airEmitted
            << " air_metal_loaded=" << airMetalLoaded << " air_mismatch=" << airMismatch
            << " direct_wire_air_run=" << directWireRun;
  if (certifyD3dbcEnabled) {
    std::cout << " d3dbc_certified_valid=" << d3dbcCertifiedValid
              << " d3dbc_certified_rejected=" << d3dbcCertifiedRejected
              << " runtime_d3dbc_certified=" << rtD3dbcCertStats.validated;
  }
  if (certifyEnabled) {
    std::cout << " air_certified_valid=" << airCertifiedValid
              << " air_certified_rejected=" << airCertifiedRejected
              << " runtime_air_certified=" << rtCertStats.validated;
  }
  if (certifyMslEnabled) {
    std::cout << " msl_certified_valid=" << mslCertifiedValid
              << " msl_certified_rejected=" << mslCertifiedRejected
              << " runtime_msl_opt=" << rtMslCertStats.optValidated
              << " runtime_msl_abi=" << rtMslCertStats.abiValidated
              << " runtime_msl_msl=" << rtMslCertStats.mslValidated;
  }
  std::cout << "\n";

  std::vector<std::pair<u64, std::string>> sortedFallbacks;
  sortedFallbacks.reserve(fallbackCounts.size());
  for (const auto& [reason, count] : fallbackCounts) {
    sortedFallbacks.emplace_back(count, reason);
  }
  std::sort(sortedFallbacks.begin(), sortedFallbacks.end(), [](const auto& a, const auto& b) {
    if (a.first != b.first) return a.first > b.first;
    return a.second < b.second;
  });
  for (const auto& [count, reason] : sortedFallbacks) {
    std::cout << "  air_fallback[" << count << "]: " << reason << "\n";
  }

  if (programmableShaders == 0 || airMetalLoaded == 0 || directWireRun == 0 || airMismatch != 0 ||
      airCertifiedRejected != 0 || mslCertifiedRejected != 0 || d3dbcCertifiedRejected != 0) {
    return 1;
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc < 2) {
      std::cerr << "usage: shader_runner_dxmt9 [--manifest manifest.toml | --diff-air-manifest "
                   "manifest.toml [--certify-d3dbc validator-bin] [--certify-air validator-bin] "
                   "[--certify-msl validator-bin] | file.shader_test ...]\n";
      return 1;
    }

    if (std::string_view(argv[1]) == "--manifest") {
      if (argc != 3) {
        std::cerr << "usage: shader_runner_dxmt9 --manifest manifest.toml\n";
        return 1;
      }
      return runManifest(argv[2]);
    }

    if (std::string_view(argv[1]) == "--diff-air-manifest") {
      if (argc < 3) {
        std::cerr << "usage: shader_runner_dxmt9 --diff-air-manifest manifest.toml "
                     "[--certify-d3dbc validator-bin] [--certify-air validator-bin] "
                     "[--certify-msl validator-bin]\n";
        return 1;
      }
      std::string certifyAir;
      std::string certifyMsl;
      std::string certifyD3dbc;
      for (int i = 3; i < argc; i += 2) {
        const std::string_view flag(argv[i]);
        if (i + 1 >= argc) {
          std::cerr << "missing value for " << flag << "\n";
          return 1;
        }
        if (flag == "--certify-d3dbc") {
          certifyD3dbc = argv[i + 1];
        } else if (flag == "--certify-air") {
          certifyAir = argv[i + 1];
        } else if (flag == "--certify-msl") {
          certifyMsl = argv[i + 1];
        } else {
          std::cerr << "unknown flag for --diff-air-manifest: " << flag << "\n";
          return 1;
        }
      }
      return runDiffAirManifest(argv[2], certifyAir, certifyMsl, certifyD3dbc);
    }

    for (int i = 1; i < argc; ++i) {
      std::cout << "=== " << argv[i] << " ===\n";
      runCorpusFile(argv[i]);
    }
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "shader_runner_dxmt9: " << ex.what() << '\n';
    return 1;
  }
}
