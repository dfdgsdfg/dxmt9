#include "core_spec_fixtures.hpp"
#include "core_state_fixture.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "shader/abi/dxmt9_draw_state.hpp"
#include "shader/msl/dxmt9_ffp_shaders.hpp"

#include <cstddef>
#include <memory>

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::core::spec;

namespace {

std::string ffpVsSlotExpr(std::size_t byteOffset) {
  return "ffpVs[" + std::to_string(byteOffset / 16u) + "u]";
}

void testDepthStencilKeyDisablesDepthCompare() {
  DrawDesc desc{};
  desc.rs.values[RS_Z_ENABLE] = 0u;
  desc.rs.values[RS_Z_WRITE_ENABLE] = 1u;
  desc.rs.values[RS_Z_FUNC] = static_cast<u32>(CompareFunc::LessEqual);

  auto hot = makeFlatDrawStateRecord(desc);
  auto key = dxmt9::pipeline::makeDepthStencilKey(FlatDrawStateView{.hot = &hot});
  check(!key.depthEnable, "ZENABLE=0 disables depth");
  check(!key.depthWrite, "ZENABLE=0 disables depth writes");
  checkEq(key.depthFunc, static_cast<u32>(CompareFunc::Always),
          "ZENABLE=0 maps depth compare to always");

  desc.rs.values[RS_Z_ENABLE] = 1u;
  hot = makeFlatDrawStateRecord(desc);
  key = dxmt9::pipeline::makeDepthStencilKey(FlatDrawStateView{.hot = &hot});
  check(key.depthEnable, "ZENABLE=1 enables depth");
  check(key.depthWrite, "ZENABLE=1 keeps depth writes");
  checkEq(key.depthFunc, static_cast<u32>(CompareFunc::LessEqual), "ZENABLE=1 preserves ZFUNC");

  // R-VERIF-33.1: TWOSIDEDSTENCILMODE applies CCW_STENCIL* ONLY when CULLMODE == NONE (1).
  desc.rs.values[RS_STENCIL_ENABLE] = 1u;
  desc.rs.values[RS_TWO_SIDED_STENCIL_MODE] = 1u;
  desc.rs.values[RS_STENCIL_PASS] = static_cast<u32>(StencilOp::Replace);
  desc.rs.values[RS_STENCIL_CCW_PASS] = static_cast<u32>(StencilOp::Zero);
  desc.rs.values[RS_CULL_MODE] = static_cast<u32>(CullMode::Cw);
  hot = makeFlatDrawStateRecord(desc);
  key = dxmt9::pipeline::makeDepthStencilKey(FlatDrawStateView{.hot = &hot});
  checkEq(key.back.passOperation, static_cast<u32>(StencilOp::Replace),
          "TWOSIDEDSTENCILMODE with CULLMODE=CW ignores CCW_STENCIL_PASS");

  desc.rs.values[RS_CULL_MODE] = static_cast<u32>(CullMode::None);
  hot = makeFlatDrawStateRecord(desc);
  key = dxmt9::pipeline::makeDepthStencilKey(FlatDrawStateView{.hot = &hot});
  checkEq(key.back.passOperation, static_cast<u32>(StencilOp::Zero),
          "TWOSIDEDSTENCILMODE with CULLMODE=NONE uses CCW_STENCIL_PASS");
}

void testFfpKeys() {
  DeviceState state;
  state.reset();

  state.renderStates[RS_LIGHTING] = 1;
  state.renderStates[RS_SPECULAR_ENABLE] = 1;
  state.renderStates[RS_ALPHA_TEST_ENABLE] = 1;
  state.renderStates[RS_ALPHA_FUNC] = static_cast<u32>(CompareFunc::GreaterEqual);
  state.renderStates[RS_FOG_TABLE_MODE] = static_cast<u32>(FogMode::Exp2);
  state.renderStates[RS_EMISSIVE_MATERIAL_SOURCE] = 3;
  state.renderStates[RS_AMBIENT_MATERIAL_SOURCE] = 2;
  state.renderStates[RS_DIFFUSE_MATERIAL_SOURCE] = 1;
  state.renderStates[RS_SPECULAR_MATERIAL_SOURCE] = 0;
  state.renderStates[RS_VERTEX_BLEND] = 2;

  state.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::SelectArg1);
  state.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::Modulate);
  state.textureStageStates[0][TSS_TEXCOORD_INDEX] = 4;
  state.textureStageStates[0][TSS_TEXTURE_TRANSFORM_FLAGS] = 7;

  state.lightEnabled[0] = true;
  state.lights[0].type = LightType::Point;

  const auto vertexKey = makeFfpVertexKey(state);
  check(vertexKey.lightingEnabled, "vertex key lighting");
  check(vertexKey.specularEnabled, "vertex key specular");
  check(vertexKey.localViewer, "vertex key LOCALVIEWER defaults true");
  check(vertexKey.lightEnabled[0], "vertex key light enable");
  checkEq(vertexKey.lightType[0], static_cast<u32>(LightType::Point), "vertex key light type");
  checkEq(vertexKey.texCoordGen[0], 4u, "vertex key texcoord");
  checkEq(vertexKey.texTransformFlags[0], 7u, "vertex key transform flags");
  check(!vertexKey.indexedVertexBlend, "vertex blend does not imply indexed vertex blending");
  check(vertexKey.hash != 0, "vertex key hash");

  auto indexedBlendState = state;
  indexedBlendState.renderStates[RS_INDEXED_VERTEX_BLEND_ENABLE] = 1;
  const auto indexedBlendKey = makeFfpVertexKey(indexedBlendState);
  check(indexedBlendKey.indexedVertexBlend, "indexed vertex blend follows render state 167");
  check(indexedBlendKey != vertexKey, "indexed vertex blend participates in FFP vertex key");

  auto infiniteViewerState = state;
  infiniteViewerState.renderStates[RS_LOCAL_VIEWER] = 0u;
  const auto infiniteViewerKey = makeFfpVertexKey(infiniteViewerState);
  check(!infiniteViewerKey.localViewer, "vertex key preserves LOCALVIEWER=false");
  check(infiniteViewerKey != vertexKey, "LOCALVIEWER participates in FFP vertex key");

  const auto pixelKey = makeFfpPixelKey(state);
  check(pixelKey.alphaTestEnable, "pixel key alpha test");
  checkEq(pixelKey.alphaTestFunc, static_cast<u32>(CompareFunc::GreaterEqual),
          "pixel key alpha func");
  checkEq(pixelKey.stages[0].colorOp, static_cast<u32>(TextureOp::SelectArg1),
          "pixel key color op");
  checkEq(pixelKey.stages[0].alphaOp, static_cast<u32>(TextureOp::Modulate), "pixel key alpha op");
  checkEq(pixelKey.stages[0].texCoordIndex, 4u, "pixel key texcoord");
  check(pixelKey.hash != 0, "pixel key hash");
}

void testVisualDerivedFfpCoverage() {
  // behavioral oracle: Wine visual.c:lighting_test
  DeviceState lightingState;
  lightingState.reset();
  lightingState.renderStates[RS_LIGHTING] = 1;
  lightingState.renderStates[RS_SPECULAR_ENABLE] = 1;
  lightingState.renderStates[RS_DIFFUSE_MATERIAL_SOURCE] = 0;
  lightingState.renderStates[RS_SPECULAR_MATERIAL_SOURCE] = 0;
  lightingState.lightEnabled[0] = true;
  lightingState.lights[0].type = LightType::Directional;
  lightingState.lights[0].diffuse = {1.0f, 0.5f, 0.25f, 1.0f};
  const auto lightingVertexKey = makeFfpVertexKey(lightingState);
  check(lightingVertexKey.lightingEnabled, "lighting visual key");
  check(lightingVertexKey.specularEnabled, "lighting specular visual key");
  checkEq(lightingVertexKey.lightType[0], static_cast<u32>(LightType::Directional),
          "lighting visual light type");
  WinemetalShaderCompileRequest lightingRequest{};
  lightingRequest.kind = WinemetalShaderKind_FfpVertex;
  lightingRequest.variantKey = &lightingVertexKey;
  const auto lightingHandle = dxmt9_winemetal_compile_shader(&lightingRequest);
  check(lightingHandle != 0, "lighting ffp shader");
  const auto lightingSource = shaderSourceToString(lightingHandle);
  checkContains(lightingSource, "vertex VSOut dxmt9_vs", "lighting visual thunk vertex entry");
  checkContains(lightingSource, "halfPixelFixup", "lighting visual thunk fallback");
  dxmt9_winemetal_destroy_shader(lightingHandle);

  DrawDesc lightingDesc{};
  lightingDesc.vertexDecl.fvf = dxmt9::ffp::kFvfXyz | dxmt9::ffp::kFvfNormal;
  const auto litSource = dxmt9::ffp::makeFfpVertexSource(
      lightingVertexKey, dxmt9::drawshader::makeShaderSourceContext(lightingDesc));
  checkContains(litSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, materialDiffuse)),
                "lighting material diffuse source follows render state");
  checkContains(litSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightDiffuse)),
                "lighting source applies directional diffuse");
  checkContains(litSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightSpecular)),
                "lighting source applies directional specular");
  checkContains(litSource, "saturate(", "lighting source saturates lighting terms");
  checkContains(litSource, "out.color =", "lighting visual source writes diffuse color");
  checkContains(litSource,
                "out.secondaryColor =", "lighting source exports saturated specular term");

  // behavioral oracle: Wine visual.c:fog_test
  DeviceState fogState;
  fogState.reset();
  fogState.renderStates[RS_FOG_TABLE_MODE] = static_cast<u32>(FogMode::Exp2);
  fogState.renderStates[RS_ALPHA_TEST_ENABLE] = 1;
  fogState.renderStates[RS_ALPHA_FUNC] = static_cast<u32>(CompareFunc::GreaterEqual);
  fogState.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::Modulate);
  const auto fogPixelKey = makeFfpPixelKey(fogState);
  checkEq(fogPixelKey.fogMode, FogMode::Exp2, "fog visual key");
  WinemetalShaderCompileRequest fogRequest{};
  fogRequest.kind = WinemetalShaderKind_FfpPixel;
  fogRequest.variantKey = &fogPixelKey;
  fogRequest.alphaTestEnable = fogPixelKey.alphaTestEnable ? 1u : 0u;
  fogRequest.alphaTestFunc = fogPixelKey.alphaTestFunc;
  fogRequest.alphaRef = 0.5f;
  const auto fogHandle = dxmt9_winemetal_compile_shader(&fogRequest);
  check(fogHandle != 0, "fog ffp shader");
  const auto fogSource = shaderSourceToString(fogHandle);
  const auto fogBodyPos = fogSource.find("fragment FSOut dxmt9_fs");
  check(fogBodyPos != std::string::npos, "fog visual fragment entry");
  const auto fogBody = fogSource.substr(fogBodyPos);
  checkContains(fogBody, "in.fogFactor", "fog visual source");
  checkContains(fogBody, "ffpPs.fogColor", "fog visual blend uses FFP fog color");
  checkContains(fogBody, "ffpPs.fogDensity", "fog visual blend reads FFP fog density");
  checkContains(fogBody, "fma(", "fog visual blend helper");
  checkContains(fogBody, "exp(", "fog visual exp2 helper");
  checkContains(fogBody, "discard_fragment()", "fog visual alpha test discard");
  dxmt9_winemetal_destroy_shader(fogHandle);

  // behavioral oracle: Wine visual.c:texture_transform_test
  DeviceState transformState;
  transformState.reset();
  transformState.textureStageStates[0][TSS_TEXCOORD_INDEX] = 4;
  transformState.textureStageStates[0][TSS_TEXTURE_TRANSFORM_FLAGS] = 7;
  const auto transformVertexKey = makeFfpVertexKey(transformState);
  checkEq(transformVertexKey.texCoordGen[0], 4u, "texture transform texcoord");
  checkEq(transformVertexKey.texTransformFlags[0], 7u, "texture transform flags");

  // behavioral oracle: Wine visual.c:test_texcoordindex
  DrawDesc generatedTexcoordDesc{};
  generatedTexcoordDesc.vertexDecl.fvf = dxmt9::ffp::kFvfXyz | dxmt9::ffp::kFvfNormal;
  const auto generatedLayout =
      dxmt9::ffp::decodeFixedFunctionVertexLayout(generatedTexcoordDesc.vertexDecl);
  check(generatedLayout.has_value(), "generated texcoord FVF layout decodes");
  check(generatedLayout->hasNormal, "generated texcoord FVF captures normal");
  checkEq(generatedLayout->normalOffset, 12u, "generated texcoord normal offset");
  FfpVertexKey generatedTexcoordKey{};
  generatedTexcoordKey.texCoordGen[0] = 0x00010000u;
  auto generatedContext = dxmt9::drawshader::makeShaderSourceContext(generatedTexcoordDesc);
  const auto normalSource = dxmt9::ffp::makeFfpVertexSource(generatedTexcoordKey, generatedContext);
  checkContains(normalSource, "dxmt9_load_f32x3(stream0, base + 12u)",
                "generated normal source loads FVF normal");
  generatedTexcoordKey.texCoordGen[0] = 0x00030000u;
  const auto reflectionSource =
      dxmt9::ffp::makeFfpVertexSource(generatedTexcoordKey, generatedContext);
  check(reflectionSource != normalSource,
        "generated reflection source differs from camera-space normal source");
  checkContains(reflectionSource, "sqrt(", "generated reflection source normalizes incident ray");
  generatedTexcoordKey.texCoordGen[0] = 0x00040000u;
  const auto sphereSource = dxmt9::ffp::makeFfpVertexSource(generatedTexcoordKey, generatedContext);
  check(sphereSource != reflectionSource && sphereSource != normalSource,
        "generated sphere-map source differs from reflection and normal sources");
  checkContains(sphereSource, "0.5f", "generated sphere-map source biases UV by +0.5");

  // behavioral oracle: Wine visual.c:fixed_function_decl_test
  DrawDesc declDefaultDesc{};
  declDefaultDesc.vertexDecl.elements = {
      VertexElement{0, 0, dxmt9::ffp::kD3DDeclTypeFloat4, 0, dxmt9::ffp::kD3DDeclUsagePositionT, 0},
  };
  declDefaultDesc.vertexDecl.streams[0].stride = 16;
  const auto declDefaultLayout =
      dxmt9::ffp::decodeFixedFunctionVertexLayout(declDefaultDesc.vertexDecl);
  check(declDefaultLayout.has_value(), "fixed-function POSITIONT declaration decodes");
  check(!declDefaultLayout->hasDiffuse,
        "fixed-function declaration without COLOR0 records missing diffuse");
  const auto declDefaultSource = dxmt9::ffp::makeFfpVertexSource(
      FfpVertexKey{}, dxmt9::drawshader::makeShaderSourceContext(declDefaultDesc));
  checkContains(declDefaultSource, "1.0f, 1.0f, 1.0f, 1.0f",
                "missing diffuse defaults to white FFP color");
  // P1-4: missing PSIZE -> uses RS_POINTSIZE uniform (default 1.0 in
  // FfpVsConsts), clamped by [POINTSIZE_MIN, POINTSIZE_MAX]. Pre-transformed
  // verts have no view-space distance, so POINTSCALE attenuation is a no-op
  // here even when enabled.
  checkContains(declDefaultSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, pointSize)),
                "missing PSIZE on pre-transformed verts reads from FfpVsConsts");
  checkContains(declDefaultSource, "min(", "pre-transformed pointSize is upper-clamped");
  checkContains(declDefaultSource, "max(", "pre-transformed pointSize is lower-clamped");
  checkContains(declDefaultSource, "0.5f",
                "POSITIONT maps integral D3D9 pixel centers to Metal half centers");
  checkContains(declDefaultSource,
                ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, viewportOrigin)),
                "POSITIONT reads viewportOrigin from FfpVsConsts");
  checkContains(declDefaultSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, viewportSize)),
                "POSITIONT reads viewportSize from FfpVsConsts");

  // behavioral oracle: Wine visual.c:texop_test
  DeviceState texopState;
  texopState.reset();
  texopState.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::Add);
  texopState.textureStageStates[0][TSS_COLOR_ARG1] = 6u;  // D3DTA_CONSTANT
  texopState.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::Modulate);
  texopState.textureStageStates[0][TSS_CONSTANT] = 0x80402010u;
  texopState.textureStageStates[0][TSS_TEXCOORD_INDEX] = 4;
  texopState.textureStageStates[0][TSS_TEXTURE_TRANSFORM_FLAGS] = 7;
  const auto texopPixelKey = makeFfpPixelKey(texopState);
  checkEq(texopPixelKey.stages[0].colorOp, static_cast<u32>(TextureOp::Add),
          "texop visual color op");
  checkEq(texopPixelKey.stages[0].colorArg1, 6u, "texop visual D3DTA_CONSTANT arg");
  checkEq(texopPixelKey.stages[0].alphaOp, static_cast<u32>(TextureOp::Modulate),
          "texop visual alpha op");
  checkEq(texopPixelKey.stages[0].texCoordIndex, 4u, "texop visual texcoord");
  WinemetalShaderCompileRequest texopRequest{};
  texopRequest.kind = WinemetalShaderKind_FfpPixel;
  texopRequest.variantKey = &texopPixelKey;
  texopRequest.textured = true;
  const auto texopHandle = dxmt9_winemetal_compile_shader(&texopRequest);
  check(texopHandle != 0, "texop ffp shader");
  const auto texopSource = shaderSourceToString(texopHandle);
  checkContains(texopSource, "saturate(", "texop add source saturates result");
  checkContains(texopSource, "ffpPs.stageConstants[0]",
                "FFP pixel source reads stage 0 constant from FfpPsConsts");
  dxmt9_winemetal_destroy_shader(texopHandle);

  // behavioral oracle: Wine visual.c:fixed_function_varying_test
  DeviceState varyingState;
  varyingState.reset();
  varyingState.renderStates[RS_LIGHTING] = 1;
  varyingState.renderStates[RS_SPECULAR_ENABLE] = 1;
  varyingState.lightEnabled[0] = true;
  varyingState.lights[0].type = LightType::Point;
  varyingState.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::SelectArg1);
  varyingState.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::Modulate);
  const auto varyingVertexKey = makeFfpVertexKey(varyingState);
  const auto varyingPixelKey = makeFfpPixelKey(varyingState);
  check(varyingVertexKey.hash != 0, "varying vertex hash");
  check(varyingPixelKey.hash != 0, "varying pixel hash");
  check(varyingVertexKey != lightingVertexKey, "varying vertex key differs");
  check(varyingPixelKey.hash != fogPixelKey.hash, "varying pixel key differs");
}

// D3D9 §B.5 Point/Spot lighting lowering. Asserts that the generated
// MSL FFP vertex source contains the per-light-type evaluation branches
// when the corresponding light slots are bound. Companion to the FFP
// vertex-key determinism spec which guards key sensitivity.
void testPointAndSpotLightingMslContract() {
  DrawDesc desc{};
  desc.vertexDecl.elements = {
      VertexElement{0, 0, dxmt9::ffp::kD3DDeclTypeFloat3, 0, dxmt9::ffp::kD3DDeclUsagePosition, 0},
      VertexElement{0, 12, dxmt9::ffp::kD3DDeclTypeFloat3, 0, dxmt9::ffp::kD3DDeclUsageNormal, 0},
  };
  desc.vertexDecl.streams[0].stride = 24;

  // Directional only — baseline, no Point/Spot branches expected.
  FfpVertexKey directionalKey{};
  directionalKey.lightingEnabled = true;
  directionalKey.lightEnabled[0] = true;
  directionalKey.lightType[0] = static_cast<u32>(LightType::Directional);
  const auto directionalSource = dxmt9::ffp::makeFfpVertexSource(
      directionalKey, dxmt9::drawshader::makeShaderSourceContext(desc));
  checkContains(directionalSource,
                ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightDirection)),
                "directional-only source uses lightDirection");
  checkNotContains(directionalSource,
                   ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightPosition)),
                   "directional-only source must not load Point lightPosition");
  checkNotContains(directionalSource,
                   ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightSpotCone)),
                   "directional-only source must not load spot cone parameters");

  // Point — must reference lightPosition and the attenuation polynomial,
  // must not gate on spotCone.
  FfpVertexKey pointKey{};
  pointKey.lightingEnabled = true;
  pointKey.lightEnabled[0] = true;
  pointKey.lightType[0] = static_cast<u32>(LightType::Point);
  const auto pointSource =
      dxmt9::ffp::makeFfpVertexSource(pointKey, dxmt9::drawshader::makeShaderSourceContext(desc));
  checkContains(pointSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightPosition)),
                "point source reads lightPosition (xyz + range)");
  checkContains(pointSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightAttenuation)),
                "point source reads attenuation coefficients");
  checkNotContains(pointSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightSpotCone)),
                   "point source must not reference spot cone parameters");

  // Spot — must reference both Point and Spot ladders.
  FfpVertexKey spotKey{};
  spotKey.lightingEnabled = true;
  spotKey.lightEnabled[0] = true;
  spotKey.lightType[0] = static_cast<u32>(LightType::Spot);
  const auto spotSource =
      dxmt9::ffp::makeFfpVertexSource(spotKey, dxmt9::drawshader::makeShaderSourceContext(desc));
  checkContains(spotSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightPosition)),
                "spot source reads lightPosition");
  checkContains(spotSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightAttenuation)),
                "spot source reads attenuation and falloff");
  checkContains(spotSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightSpotCone)),
                "spot source reads cos(theta/2) and cos(phi/2) cone cosines");
  checkContains(spotSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightDirection)),
                "spot source reuses lightDirection as spot axis");

  // Mixed — slot 0 Point, slot 1 Spot, slot 2 Directional. Each branch
  // must appear independently.
  FfpVertexKey mixedKey{};
  mixedKey.lightingEnabled = true;
  mixedKey.lightEnabled[0] = true;
  mixedKey.lightType[0] = static_cast<u32>(LightType::Point);
  mixedKey.lightEnabled[1] = true;
  mixedKey.lightType[1] = static_cast<u32>(LightType::Spot);
  mixedKey.lightEnabled[2] = true;
  mixedKey.lightType[2] = static_cast<u32>(LightType::Directional);
  const auto mixedSource =
      dxmt9::ffp::makeFfpVertexSource(mixedKey, dxmt9::drawshader::makeShaderSourceContext(desc));
  checkContains(mixedSource,
                ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightAttenuation) + 0u * 16u),
                "mixed source emits Point attenuation for slot 0");
  checkContains(mixedSource,
                ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightSpotCone) + 1u * 16u),
                "mixed source emits Spot cone for slot 1");
  checkContains(mixedSource,
                ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightDirection) + 2u * 16u),
                "mixed source emits Directional ladder for slot 2");
}

void testFfpVertexCoordinateAndLightingContracts() {
  DrawDesc xyzDesc{};
  xyzDesc.vertexDecl.fvf = dxmt9::ffp::kFvfXyz | dxmt9::ffp::kFvfNormal;
  const auto xyzContext = dxmt9::drawshader::makeShaderSourceContext(xyzDesc);

  FfpVertexKey baselineKey{};
  const auto xyzSource = dxmt9::ffp::makeFfpVertexSource(baselineKey, xyzContext);
  checkNotContains(xyzSource, "identityWvp",
                   "ordinary XYZ never guesses identity-WVP screen space");
  checkNotContains(xyzSource, "pixelSpacePosition",
                   "ordinary XYZ never guesses large coordinates are pixels");
  checkNotContains(xyzSource, "float2 ndc = float2(((inPosition.x",
                   "ordinary XYZ always takes the WorldViewProjection path");
  checkContains(xyzSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, ffpWorldViewProj)),
                "ordinary XYZ is transformed by WorldViewProjection");

  DrawDesc positionTDesc{};
  positionTDesc.vertexDecl.fvf = dxmt9::ffp::kFvfXyzrhw;
  const auto positionTSource = dxmt9::ffp::makeFfpVertexSource(
      baselineKey, dxmt9::drawshader::makeShaderSourceContext(positionTDesc));
  checkContains(positionTSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, viewportOrigin)),
                "POSITIONT remains the explicit screen-space path");
  checkContains(positionTSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, viewportSize)),
                "POSITIONT normalizes by viewportSize");

  FfpVertexKey lightingKey{};
  lightingKey.lightingEnabled = true;
  lightingKey.specularEnabled = true;
  lightingKey.lightEnabled[0] = true;
  lightingKey.lightType[0] = static_cast<u32>(LightType::Directional);
  const auto rawNormalSource = dxmt9::ffp::makeFfpVertexSource(lightingKey, xyzContext);
  checkContains(rawNormalSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightSpecular)),
                "specular lighting reads lightSpecular");

  auto normalizedKey = lightingKey;
  normalizedKey.normalizeNormals = true;
  const auto normalizedSource = dxmt9::ffp::makeFfpVertexSource(normalizedKey, xyzContext);
  check(normalizedSource != rawNormalSource, "NORMALIZENORMALS=true changes emitted FFP VS source");

  auto infiniteViewerKey = lightingKey;
  infiniteViewerKey.localViewer = false;
  const auto infiniteViewerSource = dxmt9::ffp::makeFfpVertexSource(infiniteViewerKey, xyzContext);
  check(infiniteViewerSource != rawNormalSource,
        "LOCALVIEWER=false differs from LOCALVIEWER=true in emitted FFP VS source");
  checkContains(infiniteViewerSource, "-1.0f", "LOCALVIEWER=false uses the infinite-viewer vector");

  auto reflectionKey = lightingKey;
  reflectionKey.specularEnabled = false;
  reflectionKey.texCoordGen[0] = 0x00030000u;
  const auto localReflectionSource = dxmt9::ffp::makeFfpVertexSource(reflectionKey, xyzContext);
  checkContains(localReflectionSource, "sqrt(",
                "CAMERASPACEREFLECTIONVECTOR normalizes camera-to-vertex incident direction");
  reflectionKey.localViewer = false;
  const auto orthogonalReflectionSource =
      dxmt9::ffp::makeFfpVertexSource(reflectionKey, xyzContext);
  check(orthogonalReflectionSource == localReflectionSource,
        "CAMERASPACEREFLECTIONVECTOR uses camera-space position even with LOCALVIEWER=false");

  DrawDesc blendDesc{};
  blendDesc.vertexDecl.fvf = dxmt9::ffp::kFvfXyzB2 | dxmt9::ffp::kFvfNormal;
  FfpVertexKey blendKey{};
  blendKey.vertexBlend = 2u;
  blendKey.lightingEnabled = true;
  blendKey.lightEnabled[0] = true;
  blendKey.lightType[0] = static_cast<u32>(LightType::Directional);
  const auto blendSource = dxmt9::ffp::makeFfpVertexSource(
      blendKey, dxmt9::drawshader::makeShaderSourceContext(blendDesc));
  checkContains(blendSource,
                ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, ffpBlendWorldViewProj)),
                "vertex blend transforms positions per matrix");
  checkContains(blendSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, ffpBlendWorldView)),
                "vertex blend transforms camera-space positions per matrix");
  checkContains(blendSource,
                ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, ffpBlendNormalMatrix)),
                "vertex blend transforms normals per matrix");
}

void testInactiveLightingKeyFieldsDoNotChangeVertexSource() {
  DrawDesc desc{};
  desc.vertexDecl.fvf = dxmt9::ffp::kFvfXyz | dxmt9::ffp::kFvfNormal;
  const auto context = dxmt9::drawshader::makeShaderSourceContext(desc);

  FfpVertexKey disabledKey{};
  disabledKey.lightingEnabled = false;
  const auto baseline = dxmt9::ffp::makeFfpVertexSource(disabledKey, context);

  // Exercise every light-enable mask and each supported light type while the
  // lighting gate is off.  The source emitter must not key its emitted MSL on
  // any of these inactive fields.
  constexpr std::array<u32, 3> supportedTypes{
      static_cast<u32>(LightType::Directional),
      static_cast<u32>(LightType::Point),
      static_cast<u32>(LightType::Spot),
  };
  for (const auto type : supportedTypes) {
    for (u32 mask = 0u; mask < (1u << kMaxLights); ++mask) {
      auto key = disabledKey;
      key.lightType.fill(type);
      for (u32 slot = 0u; slot < kMaxLights; ++slot)
        key.lightEnabled[slot] = (mask & (1u << slot)) != 0u;
      check(dxmt9::ffp::makeFfpVertexSource(key, context) == baseline,
            "inactive supported light type/mask does not change FFP VS source");
    }
  }

  // Cover every combination of two-bit material selectors (0..2 plus the
  // fallback value 3), without multiplying by the light-mask/type matrix.
  for (u32 packed = 0u; packed < 256u; ++packed) {
    auto key = disabledKey;
    for (u32 field = 0u; field < key.colorMaterialMode.size(); ++field)
      key.colorMaterialMode[field] = (packed >> (field * 2u)) & 3u;
    check(dxmt9::ffp::makeFfpVertexSource(key, context) == baseline,
          "inactive color-material selectors do not change FFP VS source");
  }

  // Positive controls: once lighting is active, supported light type, enable
  // mask placement, and material-source selection must remain source-visible.
  FfpVertexKey directional{};
  directional.lightingEnabled = true;
  directional.specularEnabled = true;
  directional.lightEnabled[0] = true;
  directional.lightType[0] = static_cast<u32>(LightType::Directional);
  const auto directionalSource = dxmt9::ffp::makeFfpVertexSource(directional, context);

  auto point = directional;
  point.lightType[0] = static_cast<u32>(LightType::Point);
  check(dxmt9::ffp::makeFfpVertexSource(point, context) != directionalSource,
        "active light type changes FFP VS source");

  auto movedLight = directional;
  movedLight.lightEnabled[0] = false;
  movedLight.lightEnabled[1] = true;
  movedLight.lightType[1] = static_cast<u32>(LightType::Directional);
  check(dxmt9::ffp::makeFfpVertexSource(movedLight, context) != directionalSource,
        "active light enable mask placement changes FFP VS source");

  // Without D3DFVF_DIFFUSE / D3DFVF_SPECULAR in the vertex declaration, D3DMCS_COLOR1
  // and D3DMCS_COLOR2 MUST fall back to D3DMCS_MATERIAL (R-VERIF-32.1), so setting
  // colorMaterialMode to COLOR1/COLOR2 on a non-color vertex layout keeps material fields.
  auto missingVertexColorMaterial = directional;
  missingVertexColorMaterial.colorMaterialMode = {0u, 1u, 1u, 2u};
  check(
      dxmt9::ffp::makeFfpVertexSource(missingVertexColorMaterial, context) == directionalSource,
      "COLOR1/COLOR2 material sources fall back to D3DMCS_MATERIAL when vertex colors are absent");
  checkContains(directionalSource,
                ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, materialAmbient)),
                "missing COLOR0 falls back to materialAmbient");
  checkContains(directionalSource,
                ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, materialDiffuse)),
                "missing COLOR0 falls back to materialDiffuse");
  checkContains(directionalSource,
                ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, materialSpecular)),
                "missing COLOR1 falls back to materialSpecular");

  // Once the vertex declaration actually provides D3DFVF_DIFFUSE, COLOR1 MUST route
  // to vertex diffuse and change the emitted FFP VS source.
  DrawDesc coloredDesc{};
  coloredDesc.vertexDecl.fvf =
      dxmt9::ffp::kFvfXyz | dxmt9::ffp::kFvfNormal | dxmt9::ffp::kFvfDiffuse;
  const auto coloredContext = dxmt9::drawshader::makeShaderSourceContext(coloredDesc);
  const auto coloredMaterialSource = dxmt9::ffp::makeFfpVertexSource(directional, coloredContext);
  auto vertexDiffuseMaterial = directional;
  vertexDiffuseMaterial.colorMaterialMode[2] = 1u;
  const auto coloredVertexSource =
      dxmt9::ffp::makeFfpVertexSource(vertexDiffuseMaterial, coloredContext);
  check(coloredVertexSource != coloredMaterialSource,
        "active color-material selector changes FFP VS source when vertex diffuse is present");
  checkNotContains(coloredVertexSource,
                   ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, materialDiffuse)),
                   "present COLOR0 routes D3DMCS_COLOR1 to vertex diffuse instead of material");
}

void testFixedFunctionDeclarationMissingInputsEmitD3DDefaults() {
  // behavioral oracle: Wine visual.c:fixed_function_decl_test
  DrawDesc desc{};
  desc.vertexDecl.elements = {
      VertexElement{0, 0, dxmt9::ffp::kD3DDeclTypeFloat3, 0, dxmt9::ffp::kD3DDeclUsagePosition, 0},
  };
  desc.vertexDecl.streams[0].stride = 12;

  const auto layout = dxmt9::ffp::decodeFixedFunctionVertexLayout(desc.vertexDecl);
  check(layout.has_value(), "position-only FFP declaration decodes");
  check(!layout->preTransformed, "position-only declaration is untransformed");
  check(!layout->hasNormal, "missing NORMAL is recorded");
  check(!layout->hasDiffuse, "missing COLOR0 is recorded");
  check(!layout->hasSpecular, "missing COLOR1 is recorded");
  check(!layout->hasPointSize, "missing PSIZE is recorded");
  check(!layout->hasTexcoord[0], "missing TEXCOORD0 is recorded");

  FfpVertexKey key{};
  key.texCoordGen[0] = 0u;
  const auto source =
      dxmt9::ffp::makeFfpVertexSource(key, dxmt9::drawshader::makeShaderSourceContext(desc));
  checkContains(source, "0.0f, 0.0f, 0.0f, 0.0f",
                "missing NORMAL produces zero D3D9 lighting dot products");
  checkContains(source, "1.0f, 1.0f, 1.0f, 1.0f", "missing COLOR0 defaults to white diffuse");
  checkContains(source, "0.0f, 0.0f, 1.0f, 1.0f",
                "missing TEXCOORD0 defaults to D3D xyz/w payload");
  // P1-4: missing PSIZE -> RS_POINTSIZE uniform (default 1.0). For
  // untransformed verts, POINTSCALE attenuation gates on key.pointScaleEnable,
  // which is false in this baseline key.
  checkContains(source, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, pointSize)),
                "missing PSIZE on untransformed verts reads from FfpVsConsts");
  checkNotContains(source, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, pointScaleB)),
                   "pointScaleEnable=false omits point-scale attenuation loads");
}

void testVisualPortCoverage() {
  // behavioral oracle: Wine visual.c:test_sanity
  auto backend = std::make_shared<RecordingBackend>();
  BackendLimits limits{};
  limits.maxTextureSize = 4096;
  limits.maxColorAttachments = 4;
  limits.maxAnisotropy = 16;
  limits.supportsBgr10A2 = true;
  limits.supportsDepth32FloatStencil8 = true;

  Factory factory(limits, backend);
  PresentParameters params{};
  params.backBufferWidth = 32;
  params.backBufferHeight = 32;
  params.backBufferFormat = Format::A8R8G8B8;
  params.windowed = true;
  params.presentationInterval = PresentInterval::Immediate;
  params.deviceWindow = Handle{11};
  auto device = factory.createDevice(0, params);
  check(device != nullptr, "visual sanity device");
  auto backBuffer = device->swapChain()->backBuffer();
  auto probeSurface =
      device->createSurface({32, 32, Format::A8R8G8B8, Pool::Scratch, 0, false, false});
  check(backBuffer != nullptr && probeSurface != nullptr, "visual sanity surfaces");
  ClearDesc clear{};
  clear.clearColor = true;
  clear.color = {0.0f, 0.0f, 0.0f, 1.0f};
  clear.colorAttachments[0] = {backBuffer->handle(), backBuffer->level(),
                               backBuffer->multiSampleCount()};
  checkEq(device->clear(clear), D3D_OK, "visual sanity clear");
  checkEq(device->getRenderTargetData(backBuffer, probeSurface), D3D_OK, "visual sanity readback");
  auto region = probeSurface->lockRect(nullptr, 0);
  check(region.data != nullptr, "visual sanity lock");
  const auto sanityPixel = bgra(0x00, 0x00, 0x00, 0xff);
  checkBytes(std::span<const u8>(static_cast<const u8*>(region.data), 4),
             std::span<const u8>(sanityPixel.data(), sanityPixel.size()), "visual sanity pixel");
  probeSurface->unlockRect();

  // behavioral oracle: Wine visual.c:alpha_test
  DeviceState alphaState;
  alphaState.reset();
  alphaState.renderStates[RS_ALPHA_TEST_ENABLE] = 1;
  const std::array<CompareFunc, 8> alphaFuncs{CompareFunc::Never,        CompareFunc::Less,
                                              CompareFunc::Equal,        CompareFunc::LessEqual,
                                              CompareFunc::Greater,      CompareFunc::NotEqual,
                                              CompareFunc::GreaterEqual, CompareFunc::Always};
  u64 alphaHash = 0;
  for (size_t i = 0; i < alphaFuncs.size(); ++i) {
    alphaState.renderStates[RS_ALPHA_FUNC] = static_cast<u32>(alphaFuncs[i]);
    alphaState.renderStates[RS_ALPHA_REF] = 128;
    const auto pixelKey = makeFfpPixelKey(alphaState);
    check(pixelKey.alphaTestEnable, "alpha test pixel key enabled");
    checkEq(pixelKey.alphaTestFunc, static_cast<u32>(alphaFuncs[i]), "alpha test function key");
    check(pixelKey.hash != 0, "alpha test hash");
    if (i == 0) {
      alphaHash = pixelKey.hash;
    } else {
      check(pixelKey.hash != alphaHash, "alpha test hash varies");
    }
  }
  const auto alphaPixelKey = makeFfpPixelKey(alphaState);
  WinemetalShaderCompileRequest alphaRequest{};
  alphaRequest.kind = WinemetalShaderKind_FfpPixel;
  alphaRequest.variantKey = &alphaPixelKey;
  alphaRequest.textured = true;
  alphaRequest.alphaTestEnable = 1u;
  alphaRequest.alphaTestFunc = alphaPixelKey.alphaTestFunc;
  alphaRequest.alphaRef = 0.5f;
  const auto alphaHandle = dxmt9_winemetal_compile_shader(&alphaRequest);
  check(alphaHandle != 0, "alpha test visual shader");
  const auto alphaSource = shaderSourceToString(alphaHandle);
  checkContains(alphaSource, "discard_fragment()", "alpha test visual source");
  dxmt9_winemetal_destroy_shader(alphaHandle);

  // behavioral oracle: Wine visual.c:texbem_test
  DeviceState texbemState;
  texbemState.reset();
  texbemState.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::BumpEnvMap);
  texbemState.textureStageStates[0][TSS_ALPHA_OP] =
      static_cast<u32>(TextureOp::BumpEnvMapLuminance);
  texbemState.textureStageStates[0][TSS_TEXCOORD_INDEX] = 1;
  const auto texbemKey = makeFfpPixelKey(texbemState);
  checkEq(texbemKey.stages[0].colorOp, static_cast<u32>(TextureOp::BumpEnvMap), "texbem color op");
  checkEq(texbemKey.stages[0].alphaOp, static_cast<u32>(TextureOp::BumpEnvMapLuminance),
          "texbem alpha op");
  checkEq(texbemKey.stages[0].texCoordIndex, 1u, "texbem texcoord");
  check(texbemKey.hash != 0, "texbem hash");

  // behavioral oracle: Wine visual.c:ps_1_4_test
  DeviceState ps14State;
  ps14State.reset();
  ps14State.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::AddSigned);
  ps14State.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::Modulate);
  ps14State.textureStageStates[1][TSS_COLOR_OP] = static_cast<u32>(TextureOp::DotProduct3);
  const auto ps14Key = makeFfpPixelKey(ps14State);
  check(ps14Key.hash != 0, "ps_1_4 hash");
  check(ps14Key != texbemKey, "ps_1_4 key differs from texbem");

  // behavioral oracle: Wine visual.c:vshader_version_varying_test
  DeviceState baselineVertexState;
  baselineVertexState.reset();
  const auto baselineVertexKey = makeFfpVertexKey(baselineVertexState);
  DeviceState varyingState;
  varyingState.reset();
  varyingState.renderStates[RS_LIGHTING] = 1;
  varyingState.renderStates[RS_SPECULAR_ENABLE] = 1;
  varyingState.renderStates[RS_VERTEX_BLEND] = 2;
  varyingState.lightEnabled[0] = true;
  varyingState.lights[0].type = LightType::Point;
  const auto varyingVertexKey = makeFfpVertexKey(varyingState);
  check(varyingVertexKey.hash != 0, "vshader varying hash");
  check(varyingVertexKey.vertexBlend == 2u, "vshader varying vertex blend");
  check(!varyingVertexKey.indexedVertexBlend,
        "vshader varying indexed blend remains disabled without render state 167");
  check(varyingVertexKey != baselineVertexKey, "vshader varying key differs");
}

void testRVerif32FfpLightingAndClipRegressions() {
  // 1) POSITIONT (pre-transformed) vertices MUST bypass FFP lighting even when
  // RS_LIGHTING=1 and lights are enabled (R-VERIF-32.2).
  DrawDesc preDesc{};
  preDesc.vertexDecl.elements = {
      VertexElement{0, 0, dxmt9::ffp::kD3DDeclTypeFloat4, 0, dxmt9::ffp::kD3DDeclUsagePositionT, 0},
      VertexElement{0, 16, dxmt9::ffp::kD3DDeclTypeD3DColor, 0, dxmt9::ffp::kD3DDeclUsageColor, 0},
  };
  preDesc.vertexDecl.streams[0].stride = 20;
  FfpVertexKey litKey{};
  litKey.lightingEnabled = true;
  litKey.specularEnabled = true;
  litKey.lightEnabled[0] = true;
  litKey.lightType[0] = static_cast<u32>(LightType::Directional);
  const auto preLitSource =
      dxmt9::ffp::makeFfpVertexSource(litKey, dxmt9::drawshader::makeShaderSourceContext(preDesc));
  checkNotContains(preLitSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, lightDiffuse)),
                   "POSITIONT pre-transformed FFP VS must bypass lighting");
  checkNotContains(preLitSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, globalAmbient)),
                   "POSITIONT pre-transformed FFP VS must bypass ambient lighting");

  // 2) Dual clip-plane mask agreement: context.clipPlaneMask != 0 with
  // key.clipPlaneMask == 0 MUST declare VSOut::clipDistance0 (R-VERIF-32.3).
  DrawDesc clipDesc{};
  clipDesc.vertexDecl.elements = {
      VertexElement{0, 0, dxmt9::ffp::kD3DDeclTypeFloat3, 0, dxmt9::ffp::kD3DDeclUsagePosition, 0},
  };
  clipDesc.vertexDecl.streams[0].stride = 12;
  auto clipCtx = dxmt9::drawshader::makeShaderSourceContext(clipDesc);
  clipCtx.clipPlaneMask = 1u;
  FfpVertexKey zeroClipKey{};
  zeroClipKey.clipPlaneMask = 0u;
  const auto ctxClipSource = dxmt9::ffp::makeFfpVertexSource(zeroClipKey, clipCtx);
  checkContains(ctxClipSource, "clipDistance0 [[clip_distance]]",
                "context.clipPlaneMask != 0 declares VSOut::clipDistance0");
  checkContains(ctxClipSource,
                "out.clipDistance0 =", "context.clipPlaneMask != 0 writes VSOut::clipDistance0");
  auto twoClipCtx = clipCtx;
  twoClipCtx.clipPlaneMask = 0x3u;
  const auto twoClipSource = dxmt9::ffp::makeFfpVertexSource(zeroClipKey, twoClipCtx);
  checkContains(twoClipSource, "clipDistance [[clip_distance]] [6]",
                "multi-plane clipPlaneMask declares VSOut::clipDistance[6]");
  checkContains(twoClipSource, "out.clipDistance[0] =",
                "multi-plane clipPlaneMask writes per-plane clipDistance[0]");

  // 3) Specular half-vector normalization guards against zero-length NaN (R-VERIF-32.7).
  DrawDesc litDesc{};
  litDesc.vertexDecl.elements = {
      VertexElement{0, 0, dxmt9::ffp::kD3DDeclTypeFloat3, 0, dxmt9::ffp::kD3DDeclUsagePosition, 0},
      VertexElement{0, 12, dxmt9::ffp::kD3DDeclTypeFloat3, 0, dxmt9::ffp::kD3DDeclUsageNormal, 0},
  };
  litDesc.vertexDecl.streams[0].stride = 24;
  const auto specSource =
      dxmt9::ffp::makeFfpVertexSource(litKey, dxmt9::drawshader::makeShaderSourceContext(litDesc));
  checkContains(specSource, "9.99999994e-09f",
                "directional specular guards zero-length half-vector against NaN");

  // 4) R-VERIF-37.1: D3DVBF_0WEIGHTS (256) + INDEXEDVERTEXBLENDENABLE emits rigid
  // 1-bone indexed skinning even without BLENDWEIGHT attribute.
  DrawDesc rigidDesc{};
  rigidDesc.vertexDecl.elements = {
      VertexElement{0, 0, dxmt9::ffp::kD3DDeclTypeFloat3, 0, dxmt9::ffp::kD3DDeclUsagePosition, 0},
      VertexElement{0, 12, dxmt9::ffp::kD3DDeclTypeUByte4, 0, dxmt9::ffp::kD3DDeclUsageBlendIndices,
                    0},
  };
  rigidDesc.vertexDecl.streams[0].stride = 16;
  FfpVertexKey rigidKey{};
  rigidKey.vertexBlend = 256u;  // D3DVBF_0WEIGHTS
  rigidKey.indexedVertexBlend = true;
  const auto rigidSource = dxmt9::ffp::makeFfpVertexSource(
      rigidKey, dxmt9::drawshader::makeShaderSourceContext(rigidDesc));
  checkContains(rigidSource,
                ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, ffpBlendWorldViewProj)),
                "D3DVBF_0WEIGHTS + INDEXEDVERTEXBLENDENABLE emits rigid 1-bone skinning");

  // 5) R-VERIF-37.3: POSITIONT + pointScaleEnable MUST NOT emit point-scale attenuation in MSL.
  FfpVertexKey ptScaleKey{};
  ptScaleKey.pointScaleEnable = true;
  const auto prePtSource = dxmt9::ffp::makeFfpVertexSource(
      ptScaleKey, dxmt9::drawshader::makeShaderSourceContext(preDesc));
  checkNotContains(prePtSource, ffpVsSlotExpr(offsetof(dxmt9::state::FfpVsConsts, pointScaleB)),
                   "POSITIONT pre-transformed FFP VS must bypass point-scale attenuation");
}

void testMultiStreamFixedFunctionDeclaration() {
  DrawDesc desc{};
  desc.vertexDecl.elements = {
      VertexElement{0, 0, dxmt9::ffp::kD3DDeclTypeFloat3, 0, dxmt9::ffp::kD3DDeclUsagePosition, 0},
      VertexElement{1, 0, dxmt9::ffp::kD3DDeclTypeFloat3, 0, dxmt9::ffp::kD3DDeclUsageNormal, 0},
      VertexElement{2, 0, dxmt9::ffp::kD3DDeclTypeFloat2, 0, dxmt9::ffp::kD3DDeclUsageTexcoord, 0},
  };
  desc.vertexDecl.streams[0].stride = 12u;
  desc.vertexDecl.streams[1].stride = 12u;
  desc.vertexDecl.streams[2].stride = 8u;

  const auto layout = dxmt9::ffp::decodeFixedFunctionVertexLayout(desc.vertexDecl);
  check(layout.has_value() && layout->valid, "multi-stream FFP declaration decodes");
  checkEq(layout->positionStream, 0u, "position stays on stream 0");
  check(layout->hasNormal && layout->normalStream == 1u, "normal decodes from stream 1");
  check(layout->hasTexcoord[0] && layout->texcoordStream[0] == 2u &&
            layout->texcoordComponents[0] == 2u,
        "texcoord0 decodes from stream 2");
  checkEq(layout->streamMask, 0x7u, "streamMask records streams 0, 1, and 2");
  checkEq(layout->streamStrides[0], 12u, "stream 0 stride recorded");
  checkEq(layout->streamStrides[1], 12u, "stream 1 stride recorded");
  checkEq(layout->streamStrides[2], 8u, "stream 2 stride recorded");

  dxmt9::shaders::VertexStreamRuntimeFacts facts{};
  facts.nonNullMask = 0x7u;
  facts.validOffsetMask = 0x7u;
  facts.strides[0] = 12u;
  facts.strides[1] = 12u;
  facts.strides[2] = 8u;
  const auto spec = dxmt9::ffp::buildFfpVertexDescriptorSpec(*layout, facts);
  check(spec.has_value(), "multi-stream FFP builds hardware stage_in descriptor");
  checkEq(static_cast<u32>(spec->attributeCount), 3u, "3 attributes emitted for pos/norm/tex0");
  checkEq(static_cast<u32>(spec->layoutCount), 3u, "3 buffer layouts emitted for streams 0/1/2");
  bool sawPosSlot1 = false;
  bool sawNormSlot6 = false;
  bool sawTexSlot7 = false;
  for (u8 i = 0u; i < spec->attributeCount; ++i) {
    const auto& attr = spec->attributes[i];
    if (attr.attrIndex == 0u && attr.bufferIndex == 1u) sawPosSlot1 = true;
    if (attr.attrIndex == 1u && attr.bufferIndex == 6u) sawNormSlot6 = true;
    if (attr.attrIndex == 7u && attr.bufferIndex == 7u) sawTexSlot7 = true;
  }
  check(sawPosSlot1 && sawNormSlot6 && sawTexSlot7,
        "multi-stream FFP attributes bind slots 1, 6, and 7");

  auto missingStream2 = facts;
  missingStream2.nonNullMask = 0x3u;
  check(!dxmt9::ffp::buildFfpVertexDescriptorSpec(*layout, missingStream2).has_value(),
        "missing non-zero stream declines stage_in descriptor");

  FfpVertexKey key{};
  key.texCoordGen[0] = 0u;
  key.texCoordGen[1] = 0x00010000u;
  auto stageInCtx = dxmt9::drawshader::makeShaderSourceContext(desc);
  stageInCtx.useStageInVertexFetch = true;
  const auto stageInSrc = dxmt9::ffp::makeFfpVertexSource(key, stageInCtx);
  checkContains(stageInSrc, "float3 a0 [[attribute(0)]];", "stage_in emits position attribute 0");
  checkContains(stageInSrc, "float3 a1 [[attribute(1)]];", "stage_in emits normal attribute 1");
  checkContains(stageInSrc, "float2 a7 [[attribute(7)]];", "stage_in emits texcoord0 attribute 7");
  checkContains(stageInSrc, "stageIn.a7", "stage_in reads attribute 7 into texcoord0");

  auto pullCtx = dxmt9::drawshader::makeShaderSourceContext(desc);
  pullCtx.useStageInVertexFetch = false;
  const auto pullSrc = dxmt9::ffp::makeFfpVertexSource(key, pullCtx);
  checkContains(pullSrc, "device const uchar* stream0 [[buffer(1)]]", "pull emits stream0 slot 1");
  checkContains(pullSrc, "device const uchar* stream1 [[buffer(6)]]", "pull emits stream1 slot 6");
  checkContains(pullSrc, "device const uchar* stream2 [[buffer(7)]]", "pull emits stream2 slot 7");
  checkContains(pullSrc, "dxmt9_load_f32x3(stream1, base1 + 0u)", "pull loads normal from stream1");
  checkContains(pullSrc, "dxmt9_load_f32x2(stream2, base2 + 0u)",
                "pull loads texcoord0 from stream2");

  // Non-FVF D3DDECLTYPEs in multi-stream FFP (Wine fixed_function_decl_test):
  // UBYTE4N COLOR0 (type 8), DEC3N NORMAL (type 14), FLOAT16_2 TEXCOORD0 (type 15).
  DrawDesc extDesc{};
  extDesc.vertexDecl.elements = {
      VertexElement{0, 0, dxmt9::ffp::kD3DDeclTypeFloat3, 0, dxmt9::ffp::kD3DDeclUsagePosition, 0},
      VertexElement{1, 0, 8u, 0, dxmt9::ffp::kD3DDeclUsageColor, 0},
      VertexElement{1, 4, 14u, 0, dxmt9::ffp::kD3DDeclUsageNormal, 0},
      VertexElement{2, 0, 15u, 0, dxmt9::ffp::kD3DDeclUsageTexcoord, 0},
  };
  extDesc.vertexDecl.streams[0].stride = 12u;
  extDesc.vertexDecl.streams[1].stride = 8u;
  extDesc.vertexDecl.streams[2].stride = 4u;
  const auto extLayout = dxmt9::ffp::decodeFixedFunctionVertexLayout(extDesc.vertexDecl);
  check(extLayout.has_value() && extLayout->valid, "non-FVF multi-stream FFP decodes");
  check(extLayout->hasDiffuse && extLayout->diffuseType == 8u && extLayout->diffuseStream == 1u,
        "UBYTE4N COLOR0 decoded on stream 1");
  check(extLayout->hasNormal && extLayout->normalType == 14u && extLayout->normalStream == 1u,
        "DEC3N NORMAL decoded on stream 1");
  check(extLayout->hasTexcoord[0] && extLayout->texcoordType[0] == 15u &&
            extLayout->texcoordStream[0] == 2u,
        "FLOAT16_2 TEXCOORD0 decoded on stream 2");

  auto extPullCtx = dxmt9::drawshader::makeShaderSourceContext(extDesc);
  extPullCtx.useStageInVertexFetch = false;
  const auto extPullSrc = dxmt9::ffp::makeFfpVertexSource(key, extPullCtx);
  checkContains(extPullSrc, "dxmt9_load_u8x4_unorm(stream1, base1 + 0u)",
                "pull decodes UBYTE4N COLOR0");
  checkContains(extPullSrc, "dxmt9_load_dec3n(stream1, base1 + 4u)", "pull decodes DEC3N NORMAL");
  checkContains(extPullSrc, "dxmt9_load_f16x2(stream2, base2 + 0u)",
                "pull decodes FLOAT16_2 TEXCOORD0");

  // StageIn layout hash ignores runtime strides (dynamic strides), while full hash distinguishes.
  auto extDescStride2 = extDesc;
  extDescStride2.vertexDecl.streams[1].stride = 16u;
  const auto extLayout2 = dxmt9::ffp::decodeFixedFunctionVertexLayout(extDescStride2.vertexDecl);
  check(extLayout2.has_value(), "stride-changed multi-stream FFP decodes");
  check(extLayout->hash != extLayout2->hash,
        "RawBufferPull FFP hash tracks non-zero stream stride");
  checkEq(dxmt9::ffp::hashFixedFunctionLayoutForStageIn(*extLayout),
          dxmt9::ffp::hashFixedFunctionLayoutForStageIn(*extLayout2),
          "StageIn FFP hash deduplicates across dynamic runtime strides");
}

}  // namespace

int main() {
  try {
    testDepthStencilKeyDisablesDepthCompare();
    testFfpKeys();
    testVisualDerivedFfpCoverage();
    testPointAndSpotLightingMslContract();
    testFfpVertexCoordinateAndLightingContracts();
    testInactiveLightingKeyFieldsDoNotChangeVertexSource();
    testFixedFunctionDeclarationMissingInputsEmitD3DDefaults();
    testVisualPortCoverage();
    testRVerif32FfpLightingAndClipRegressions();
    testMultiStreamFixedFunctionDeclaration();
  } catch (const TestFailure& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  } catch (const std::exception& error) {
    std::cerr << "unexpected exception: " << error.what() << '\n';
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
