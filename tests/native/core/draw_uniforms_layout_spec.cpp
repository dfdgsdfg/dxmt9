// R-BACK-12.16/12.18 layout asserts for the per-frequency draw-uniform
// host structs. Pins each struct's sizeof + every field offsetof to a
// constant so any drift between the C++ struct and the MSL prelude is
// caught at compile time. Also string-checks that makeShaderPrelude()
// emits a matching MSL declaration for each struct.

#include "dxmt9/core.hpp"
#include "../../../src/dxmt9/dxmt9_draw_state.hpp"
#include "../../../src/dxmt9/dxmt9_shader_sources.hpp"

#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using dxmt9::state::DrawVolatile;
using dxmt9::state::FsVolatile;
using dxmt9::state::FfpPsConsts;
using dxmt9::state::FfpVsConsts;
using dxmt9::state::PsConsts;
using dxmt9::state::VsConsts;

static_assert(dxmt9::state::kConstantBufferOffsetAlignment == 16u,
              "Metal constant buffer offsets stay 16-byte aligned");

// --- R-BACK-12.18: static struct sizes --------------------------------------

static_assert(sizeof(VsConsts) == 4416, "VsConsts size pinned for MSL prelude parity");
static_assert(sizeof(PsConsts) == 3904, "PsConsts size pinned for MSL prelude parity");
static_assert(sizeof(FfpVsConsts) == 2632, "FfpVsConsts size pinned for MSL prelude parity");
static_assert(sizeof(FfpPsConsts) == 384, "FfpPsConsts size pinned for MSL prelude parity");
static_assert(sizeof(DrawVolatile) == 80, "DrawVolatile size pinned for MSL prelude parity");
static_assert(sizeof(FsVolatile) == 16, "FsVolatile size pinned for MSL prelude parity");

// --- R-BACK-12.16: per-field byte offsets -----------------------------------

// VsConsts: float4[256] | int4[16] | uint[16].
static_assert(offsetof(VsConsts, vsFloatConst) == 0);
static_assert(offsetof(VsConsts, vsIntConst) == 256 * 16);
static_assert(offsetof(VsConsts, vsBoolConst) == 256 * 16 + 16 * 16);

// PsConsts: float4[224] | int4[16] | uint[16].
static_assert(offsetof(PsConsts, psFloatConst) == 0);
static_assert(offsetof(PsConsts, psIntConst) == 224 * 16);
static_assert(offsetof(PsConsts, psBoolConst) == 224 * 16 + 16 * 16);

// FfpVsConsts: 16 B float4[4] x3 | material/light float4s |
// 16 B float4[4][4] |
// 16 B float4[8][4] | float4[6] (ClipPlane) | float2 x3 |
// fog scalars | uint clipPlaneMask. ClipPlane = std::array<f32, 4> with
// 4 B alignment, so float2/scalar fields can pack tightly behind it.
static_assert(offsetof(FfpVsConsts, ffpWorldViewProj) == 0);
static_assert(offsetof(FfpVsConsts, ffpWorldView) == 64);
static_assert(offsetof(FfpVsConsts, ffpNormalMatrix) == 128);
static_assert(offsetof(FfpVsConsts, materialEmissive) == 192);
static_assert(offsetof(FfpVsConsts, materialAmbient) == 208);
static_assert(offsetof(FfpVsConsts, materialDiffuse) == 224);
static_assert(offsetof(FfpVsConsts, materialSpecular) == 240);
static_assert(offsetof(FfpVsConsts, globalAmbient) == 256);
static_assert(offsetof(FfpVsConsts, materialPower) == 272);
static_assert(offsetof(FfpVsConsts, lightDiffuse) == 288);
static_assert(offsetof(FfpVsConsts, lightSpecular) == 416);
static_assert(offsetof(FfpVsConsts, lightAmbient) == 544);
static_assert(offsetof(FfpVsConsts, lightDirection) == 672);
static_assert(offsetof(FfpVsConsts, lightPosition) == 800);
static_assert(offsetof(FfpVsConsts, lightAttenuation) == 928);
static_assert(offsetof(FfpVsConsts, lightSpotCone) == 1056);
static_assert(offsetof(FfpVsConsts, ffpBlendWorldViewProj) == 1184);
static_assert(offsetof(FfpVsConsts, ffpBlendWorldView) == 1440);
static_assert(offsetof(FfpVsConsts, ffpBlendNormalMatrix) == 1696);
static_assert(offsetof(FfpVsConsts, ffpTextureTransforms) == 1952);
static_assert(offsetof(FfpVsConsts, clipPlanes) == 2464);
static_assert(offsetof(FfpVsConsts, halfPixelFixup) == 2560);
static_assert(offsetof(FfpVsConsts, viewportOrigin) == 2568);
static_assert(offsetof(FfpVsConsts, viewportSize) == 2576);
static_assert(offsetof(FfpVsConsts, fogStart) == 2584);
static_assert(offsetof(FfpVsConsts, fogEnd) == 2588);
static_assert(offsetof(FfpVsConsts, fogDensity) == 2592);
static_assert(offsetof(FfpVsConsts, fogMode) == 2596);
static_assert(offsetof(FfpVsConsts, rangeFog) == 2600);
static_assert(offsetof(FfpVsConsts, clipPlaneMask) == 2604);
static_assert(offsetof(FfpVsConsts, pointSize) == 2608);
static_assert(offsetof(FfpVsConsts, pointSizeMin) == 2612);
static_assert(offsetof(FfpVsConsts, pointSizeMax) == 2616);
static_assert(offsetof(FfpVsConsts, pointScaleA) == 2620);
static_assert(offsetof(FfpVsConsts, pointScaleB) == 2624);
static_assert(offsetof(FfpVsConsts, pointScaleC) == 2628);

// FfpPsConsts: textureFactor | per-stage constants | 4x f32 | 4x u32 |
// bump-env arrays.
static_assert(offsetof(FfpPsConsts, textureFactor) == 0);
static_assert(offsetof(FfpPsConsts, stageConstants) == 16);
static_assert(offsetof(FfpPsConsts, alphaRef) == 144);
static_assert(offsetof(FfpPsConsts, fogStart) == 148);
static_assert(offsetof(FfpPsConsts, fogEnd) == 152);
static_assert(offsetof(FfpPsConsts, fogDensity) == 156);
static_assert(offsetof(FfpPsConsts, alphaTestEnable) == 160);
static_assert(offsetof(FfpPsConsts, alphaTestFunc) == 164);
static_assert(offsetof(FfpPsConsts, fogMode) == 168);
static_assert(offsetof(FfpPsConsts, fogSource) == 172);
static_assert(offsetof(FfpPsConsts, bumpEnvMat) == 176);
static_assert(offsetof(FfpPsConsts, bumpEnvLum) == 304);
static_assert(offsetof(FfpPsConsts, fogColor) == 368);

// DrawVolatile: 16 B scalar header plus 16 u32 stream instance divisors.
static_assert(offsetof(DrawVolatile, vertexBaseIndex) == 0);
static_assert(offsetof(DrawVolatile, vertexStreamOffset) == 4);
static_assert(offsetof(DrawVolatile, vertexStreamStride) == 8);
static_assert(offsetof(DrawVolatile, vsBoolMask) == 12);
static_assert(offsetof(DrawVolatile, streamInstanceDivisors) == 16);
static_assert(offsetof(FsVolatile, alphaTest) == 0);
static_assert(offsetof(FsVolatile, alphaRef) == 4);
static_assert(offsetof(FsVolatile, sampleMask) == 8);
static_assert(offsetof(FsVolatile, psBoolMask) == 12);

// --- R-BACK-12.16: MSL prelude string parity --------------------------------

void requireSubstring(const std::string& haystack, std::string_view needle,
                      std::string_view context) {
  if (haystack.find(needle) == std::string::npos) {
    std::cerr << "FAIL: " << context << ": MSL prelude is missing substring \""
              << needle << "\"\n";
    std::exit(1);
  }
}

void checkMslPreludeContainsStructDecls() {
  const std::string prelude = dxmt9::shaders::makeShaderPrelude(/*withClipDistances=*/true);

  // Per-struct opening braces.
  requireSubstring(prelude, "struct VsConsts {", "VsConsts opener");
  requireSubstring(prelude, "struct PsConsts {", "PsConsts opener");
  requireSubstring(prelude, "struct FfpVsConsts {", "FfpVsConsts opener");
  requireSubstring(prelude, "struct FfpPsConsts {", "FfpPsConsts opener");
  requireSubstring(prelude, "struct DrawVolatile {", "DrawVolatile opener");

  // VsConsts fields. kMaxVertexConstants=256, kMaxIntegerConstants=16,
  // kMaxBoolConstants=16.
  requireSubstring(prelude, "float4 vsFloatConst[256]", "VsConsts.vsFloatConst");
  requireSubstring(prelude, "int4 vsIntConst[16]", "VsConsts.vsIntConst");
  requireSubstring(prelude, "uint vsBoolConst[16]", "VsConsts.vsBoolConst");

  // PsConsts fields. kMaxPixelConstants=224.
  requireSubstring(prelude, "float4 psFloatConst[224]", "PsConsts.psFloatConst");
  requireSubstring(prelude, "int4 psIntConst[16]", "PsConsts.psIntConst");
  requireSubstring(prelude, "uint psBoolConst[16]", "PsConsts.psBoolConst");

  // FfpVsConsts fields. kMaxTextureStages=8, kMaxClipPlanes=6.
  requireSubstring(prelude, "float4 ffpWorldViewProj[4]", "FfpVsConsts.ffpWorldViewProj");
  requireSubstring(prelude, "float4 ffpWorldView[4]", "FfpVsConsts.ffpWorldView");
  requireSubstring(prelude, "float4 ffpNormalMatrix[4]", "FfpVsConsts.ffpNormalMatrix");
  requireSubstring(prelude, "float4 materialEmissive", "FfpVsConsts.materialEmissive");
  requireSubstring(prelude, "float4 materialAmbient", "FfpVsConsts.materialAmbient");
  requireSubstring(prelude, "float4 materialDiffuse", "FfpVsConsts.materialDiffuse");
  requireSubstring(prelude, "float4 materialSpecular", "FfpVsConsts.materialSpecular");
  requireSubstring(prelude, "float4 globalAmbient", "FfpVsConsts.globalAmbient");
  requireSubstring(prelude, "float4 materialPower", "FfpVsConsts.materialPower");
  requireSubstring(prelude, "float4 lightDiffuse[8]", "FfpVsConsts.lightDiffuse");
  requireSubstring(prelude, "float4 lightSpecular[8]", "FfpVsConsts.lightSpecular");
  requireSubstring(prelude, "float4 lightAmbient[8]", "FfpVsConsts.lightAmbient");
  requireSubstring(prelude, "float4 lightDirection[8]", "FfpVsConsts.lightDirection");
  requireSubstring(prelude, "float4 lightPosition[8]", "FfpVsConsts.lightPosition");
  requireSubstring(prelude, "float4 lightAttenuation[8]", "FfpVsConsts.lightAttenuation");
  requireSubstring(prelude, "float4 lightSpotCone[8]", "FfpVsConsts.lightSpotCone");
  requireSubstring(prelude, "float4 ffpBlendWorldViewProj[4][4]",
                   "FfpVsConsts.ffpBlendWorldViewProj");
  requireSubstring(prelude, "float4 ffpBlendWorldView[4][4]",
                   "FfpVsConsts.ffpBlendWorldView");
  requireSubstring(prelude, "float4 ffpBlendNormalMatrix[4][4]",
                   "FfpVsConsts.ffpBlendNormalMatrix");
  requireSubstring(prelude, "float4 ffpTextureTransforms[8][4]",
                   "FfpVsConsts.ffpTextureTransforms");
  requireSubstring(prelude, "float4 clipPlanes[6]", "FfpVsConsts.clipPlanes");
  requireSubstring(prelude, "float2 halfPixelFixup", "FfpVsConsts.halfPixelFixup");
  requireSubstring(prelude, "float2 viewportOrigin", "FfpVsConsts.viewportOrigin");
  requireSubstring(prelude, "float2 viewportSize", "FfpVsConsts.viewportSize");
  requireSubstring(prelude, "float fogStart", "FfpVsConsts.fogStart");
  requireSubstring(prelude, "float fogEnd", "FfpVsConsts.fogEnd");
  requireSubstring(prelude, "float fogDensity", "FfpVsConsts.fogDensity");
  requireSubstring(prelude, "uint fogMode", "FfpVsConsts.fogMode");
  requireSubstring(prelude, "uint rangeFog", "FfpVsConsts.rangeFog");
  requireSubstring(prelude, "uint clipPlaneMask", "FfpVsConsts.clipPlaneMask");
  requireSubstring(prelude, "float pointSize", "FfpVsConsts.pointSize");
  requireSubstring(prelude, "float pointSizeMin", "FfpVsConsts.pointSizeMin");
  requireSubstring(prelude, "float pointSizeMax", "FfpVsConsts.pointSizeMax");
  requireSubstring(prelude, "float pointScaleA", "FfpVsConsts.pointScaleA");
  requireSubstring(prelude, "float pointScaleB", "FfpVsConsts.pointScaleB");
  requireSubstring(prelude, "float pointScaleC", "FfpVsConsts.pointScaleC");

  // FfpPsConsts fields.
  requireSubstring(prelude, "float4 textureFactor", "FfpPsConsts.textureFactor");
  requireSubstring(prelude, "float4 stageConstants[8]", "FfpPsConsts.stageConstants");
  requireSubstring(prelude, "float alphaRef", "FfpPsConsts.alphaRef");
  requireSubstring(prelude, "float fogStart", "FfpPsConsts.fogStart");
  requireSubstring(prelude, "float fogEnd", "FfpPsConsts.fogEnd");
  requireSubstring(prelude, "float fogDensity", "FfpPsConsts.fogDensity");
  requireSubstring(prelude, "uint alphaTestEnable", "FfpPsConsts.alphaTestEnable");
  requireSubstring(prelude, "uint alphaTestFunc", "FfpPsConsts.alphaTestFunc");
  requireSubstring(prelude, "uint fogMode", "FfpPsConsts.fogMode");
  requireSubstring(prelude, "uint fogSource", "FfpPsConsts.fogSource");
  requireSubstring(prelude, "float4 bumpEnvMat[8]", "FfpPsConsts.bumpEnvMat");
  requireSubstring(prelude, "float2 bumpEnvLum[8]", "FfpPsConsts.bumpEnvLum");
  requireSubstring(prelude, "float4 fogColor", "FfpPsConsts.fogColor");

  // DrawVolatile fields.
  requireSubstring(prelude, "int vertexBaseIndex", "DrawVolatile.vertexBaseIndex");
  requireSubstring(prelude, "uint vertexStreamOffset", "DrawVolatile.vertexStreamOffset");
  requireSubstring(prelude, "uint vertexStreamStride", "DrawVolatile.vertexStreamStride");
  requireSubstring(prelude, "uint vsBoolMask", "DrawVolatile.vsBoolMask");
  requireSubstring(prelude, "uint streamInstanceDivisors[16]",
                   "DrawVolatile.streamInstanceDivisors");
  requireSubstring(prelude, "uint sampleMask", "FsVolatile.sampleMask");
  requireSubstring(prelude, "uint psBoolMask", "FsVolatile.psBoolMask");
}

}  // namespace

int main() {
  checkMslPreludeContainsStructDecls();
  return 0;
}
