#include "core_spec_fixtures.hpp"
#include "core_state_fixture.hpp"

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;
using namespace dxmt9::core::spec;

namespace {

void testShaderThunk() {
  const auto vertexWords = makeVertexBytecode();
  const auto pixelWords = makePixelBytecode();

  WinemetalShaderCompileRequest vertexRequest{};
  vertexRequest.kind = WinemetalShaderKind_D3DBytecodeVertex;
  vertexRequest.bytecode = vertexWords.data();
  vertexRequest.bytecodeSize = static_cast<dxmt9_u64>(vertexWords.size() * sizeof(u32));
  vertexRequest.bytecodeHash = hashBytes(std::as_bytes(std::span(vertexWords)));
  vertexRequest.clipPlaneMask = 1u;
  vertexRequest.sampleCount = 4u;
  const auto vertexHandle = dxmt9_winemetal_compile_shader(&vertexRequest);
  check(vertexHandle != 0, "vertex shader thunk");
  const auto vertexSource = shaderSourceToString(vertexHandle);
  checkEq(dxmt9_winemetal_shader_source_size(vertexHandle),
          static_cast<dxmt9_u64>(vertexSource.size()), "vertex shader source size");
  checkContains(vertexSource, "vertex VSOut dxmt9_vs", "vertex shader source");
  checkContains(vertexSource, "3.0f", "vertex shader constant define z lane");
  checkContains(vertexSource, "4.0f", "vertex shader constant define w lane");
  checkNotContains(vertexSource, "float4 r[32];",
                   "non-indexed vertex shader scalarizes temps instead of declaring float4 r[32]");
  checkContains(vertexSource, "clip_distance", "vertex shader clip distance");
  checkContains(vertexSource, "out.position =", "vertex shader mov translation");
  dxmt9_winemetal_destroy_shader(vertexHandle);

  const auto vertexTexcoordWords = makeVertexTexcoordBytecode();
  WinemetalShaderCompileRequest vertexTexcoordRequest{};
  vertexTexcoordRequest.kind = WinemetalShaderKind_D3DBytecodeVertex;
  vertexTexcoordRequest.bytecode = vertexTexcoordWords.data();
  vertexTexcoordRequest.bytecodeSize =
      static_cast<dxmt9_u64>(vertexTexcoordWords.size() * sizeof(u32));
  vertexTexcoordRequest.bytecodeHash = hashBytes(std::as_bytes(std::span(vertexTexcoordWords)));
  const auto vertexTexcoordHandle = dxmt9_winemetal_compile_shader(&vertexTexcoordRequest);
  check(vertexTexcoordHandle != 0, "vertex texcoord shader thunk");
  const auto vertexTexcoordSource = shaderSourceToString(vertexTexcoordHandle);
  checkContains(vertexTexcoordSource, "float4(1.0f, 2.0f, 3.0f, 4.0f)", "vertex texcoord constant");
  checkContains(vertexTexcoordSource, "out.texcoord1 =", "vertex texcoord oT1 output");
  dxmt9_winemetal_destroy_shader(vertexTexcoordHandle);

  WinemetalShaderCompileRequest pixelRequest{};
  pixelRequest.kind = WinemetalShaderKind_D3DBytecodePixel;
  pixelRequest.bytecode = pixelWords.data();
  pixelRequest.bytecodeSize = static_cast<dxmt9_u64>(pixelWords.size() * sizeof(u32));
  pixelRequest.bytecodeHash = hashBytes(std::as_bytes(std::span(pixelWords)));
  pixelRequest.alphaTestEnable = 1u;
  pixelRequest.alphaTestFunc = static_cast<u32>(CompareFunc::GreaterEqual);
  pixelRequest.alphaRef = 0.5f;
  const auto pixelHandle = dxmt9_winemetal_compile_shader(&pixelRequest);
  check(pixelHandle != 0, "pixel shader thunk");
  const auto pixelSource = shaderSourceToString(pixelHandle);
  checkContains(pixelSource, "fragment FSOut dxmt9_fs", "pixel shader source");
  checkContains(pixelSource, "float4(0.5f, 1.0f, 1.5f, 2.0f)",
                "pixel shader folded arithmetic translation");
  checkNotContains(pixelSource, "float4 r[", "non-indexed pixel shader omits float4 r[] array");
  checkContains(pixelSource, "result.color0 =", "pixel shader color output");
  checkContains(pixelSource, "discard_fragment()", "pixel shader alpha test");
  dxmt9_winemetal_destroy_shader(pixelHandle);

  const auto pixelMrtWords = makePixelMrtBytecode();
  WinemetalShaderCompileRequest pixelMrtRequest{};
  pixelMrtRequest.kind = WinemetalShaderKind_D3DBytecodePixel;
  pixelMrtRequest.bytecode = pixelMrtWords.data();
  pixelMrtRequest.bytecodeSize = static_cast<dxmt9_u64>(pixelMrtWords.size() * sizeof(u32));
  pixelMrtRequest.bytecodeHash = hashBytes(std::as_bytes(std::span(pixelMrtWords)));
  const auto pixelMrtHandle = dxmt9_winemetal_compile_shader(&pixelMrtRequest);
  check(pixelMrtHandle != 0, "pixel mrt shader thunk");
  const auto pixelMrtSource = shaderSourceToString(pixelMrtHandle);
  checkContains(pixelMrtSource, "struct FSOut", "pixel mrt output struct");
  checkContains(pixelMrtSource, "float4 color1 [[color(1)]]", "pixel mrt color1 output");
  checkContains(pixelMrtSource, "result.color1 =", "pixel mrt color1 write");
  dxmt9_winemetal_destroy_shader(pixelMrtHandle);

  DeviceState state;
  state.reset();
  state.renderStates[RS_LIGHTING] = 1;
  state.renderStates[RS_SPECULAR_ENABLE] = 1;
  state.renderStates[RS_ALPHA_TEST_ENABLE] = 1;
  state.renderStates[RS_ALPHA_FUNC] = static_cast<u32>(CompareFunc::GreaterEqual);
  state.renderStates[RS_ALPHA_REF] = 128;
  state.renderStates[RS_FOG_TABLE_MODE] = static_cast<u32>(FogMode::Exp2);
  state.renderStates[RS_CLIP_PLANE_ENABLE] = 1;
  state.lightEnabled[0] = true;
  state.lights[0].type = LightType::Point;
  state.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::SelectArg1);
  state.textureStageStates[0][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::Modulate);
  state.textureStageStates[0][TSS_TEXCOORD_INDEX] = 4;
  state.textureStageStates[0][TSS_TEXTURE_TRANSFORM_FLAGS] = 7;

  const auto vertexKey = makeFfpVertexKey(state);
  WinemetalShaderCompileRequest ffpVertexRequest{};
  ffpVertexRequest.kind = WinemetalShaderKind_FfpVertex;
  ffpVertexRequest.variantKey = &vertexKey;
  ffpVertexRequest.textured = true;
  ffpVertexRequest.clipPlaneMask = vertexKey.clipPlaneMask;
  const auto ffpVertexHandle = dxmt9_winemetal_compile_shader(&ffpVertexRequest);
  check(ffpVertexHandle != 0, "ffp vertex shader thunk");
  const auto ffpVertexSource = shaderSourceToString(ffpVertexHandle);
  checkContains(ffpVertexSource, "vertex VSOut dxmt9_vs", "ffp vertex entry");
  checkContains(ffpVertexSource, "// decoded d3d hash " + std::to_string(vertexKey.hash),
                "ffp vertex source");
  checkContains(ffpVertexSource, "halfPixelFixup", "ffp vertex half-pixel");
  dxmt9_winemetal_destroy_shader(ffpVertexHandle);

  const auto pixelKey = makeFfpPixelKey(state);
  WinemetalShaderCompileRequest ffpPixelRequest{};
  ffpPixelRequest.kind = WinemetalShaderKind_FfpPixel;
  ffpPixelRequest.variantKey = &pixelKey;
  ffpPixelRequest.textured = true;
  ffpPixelRequest.alphaTestEnable = pixelKey.alphaTestEnable ? 1u : 0u;
  ffpPixelRequest.alphaTestFunc = pixelKey.alphaTestFunc;
  ffpPixelRequest.alphaRef = 0.5f;
  const auto ffpPixelHandle = dxmt9_winemetal_compile_shader(&ffpPixelRequest);
  check(ffpPixelHandle != 0, "ffp pixel shader thunk");
  const auto ffpPixelSource = shaderSourceToString(ffpPixelHandle);
  checkContains(ffpPixelSource, "fragment FSOut dxmt9_fs", "ffp pixel entry");
  checkContains(ffpPixelSource, "// decoded d3d hash " + std::to_string(pixelKey.hash),
                "ffp pixel source");
  checkContains(ffpPixelSource, "discard_fragment()", "ffp pixel alpha test");
  dxmt9_winemetal_destroy_shader(ffpPixelHandle);

  const auto controlWords = makeControlFlowBytecode();
  WinemetalShaderCompileRequest controlRequest{};
  controlRequest.kind = WinemetalShaderKind_D3DBytecodeVertex;
  controlRequest.bytecode = controlWords.data();
  controlRequest.bytecodeSize = static_cast<dxmt9_u64>(controlWords.size() * sizeof(u32));
  controlRequest.bytecodeHash = hashBytes(std::as_bytes(std::span(controlWords)));
  controlRequest.clipPlaneMask = 1u;
  const auto controlHandle = dxmt9_winemetal_compile_shader(&controlRequest);
  check(controlHandle != 0, "control flow shader thunk");
  const auto controlSource = shaderSourceToString(controlHandle);
  checkContains(controlSource, "vertex VSOut dxmt9_vs", "control flow vertex shader source");
  checkContains(controlSource, "3.0f", "control flow folded branch value z lane");
  checkContains(controlSource, "4.0f", "control flow folded branch value w lane");
  checkContains(controlSource, "clip_distance", "control flow clip distance");
  checkContains(controlSource, "out.position =", "control flow position output");
  checkNotContains(controlSource, "float4 r[", "control flow DCEs dead temps");
  dxmt9_winemetal_destroy_shader(controlHandle);
}

void testPixelShaderDepthOutputTranslation() {
  const std::array<u32, 41> bytecode = {
      0xffff0300u, 0x0017fffeu, 0x42415443u, 0x0000001cu, 0x00000023u, 0xffff0300u, 0x00000000u,
      0x00000000u, 0x00000120u, 0x0000001cu, 0x335f7370u, 0x4d00305fu, 0x6f726369u, 0x74666f73u,
      0x29522820u, 0x44334420u, 0x53203958u, 0x65646168u, 0x6f432072u, 0x6c69706du, 0x39207265u,
      0x2e35312eu, 0x2e393737u, 0x30303030u, 0xababab00u, 0x05000051u, 0xa00f0000u, 0x3f800000u,
      0x00000000u, 0x00000000u, 0x00000000u, 0x02000001u, 0x802f0800u, 0xa0000000u, 0x02000001u,
      0x802f0801u, 0xa0000000u, 0x02000001u, 0x902f0800u, 0xa0000000u, 0x0000ffffu,
  };

  ShaderBytecode code;
  code.bytes.assign(reinterpret_cast<const u8*>(bytecode.data()),
                    reinterpret_cast<const u8*>(bytecode.data() + bytecode.size()));
  code.hash = hashBytes(std::as_bytes(std::span<const u32>(bytecode.data(), bytecode.size())));
  const ShaderRef shader = ShaderRef::makeBytecode(0ull, std::move(code));

  DrawDesc desc{};
  desc.pixelShader = shader;
  const auto source = dxmt9::translator::makeTranslatedFragmentSource(
                          shader, dxmt9::drawshader::makeShaderSourceContext(desc))
                          .value();
  check(source.find("float depth [[depth(any)]]") != std::string::npos,
        "pixel shader oDepth emits Metal depth output");
  check(source.find("result.depth =") != std::string::npos,
        "pixel shader oDepth returns depth field");
}

void testPixelShaderSamplerRegisterTranslation() {
  const std::array<u32, 15> bytecode = {
      0xffff0200u, 0x0200001fu, 0x80000000u, 0xb0030000u, 0x0200001fu,
      0x90000000u, 0xa00f0802u, 0x03000042u, 0x800f0000u, 0xb0e40000u,
      0xa0e40802u, 0x02000001u, 0x800f0800u, 0x80e40000u, 0x0000ffffu,
  };

  ShaderBytecode code;
  code.bytes.assign(reinterpret_cast<const u8*>(bytecode.data()),
                    reinterpret_cast<const u8*>(bytecode.data() + bytecode.size()));
  code.hash = hashBytes(std::as_bytes(std::span<const u32>(bytecode.data(), bytecode.size())));
  const ShaderRef shader = ShaderRef::makeBytecode(0ull, std::move(code));

  DrawDesc desc{};
  desc.pixelShader = shader;
  const auto source = dxmt9::translator::makeTranslatedFragmentSource(
                          shader, dxmt9::drawshader::makeShaderSourceContext(desc))
                          .value();
  checkContains(source, "texture2d<float> tex2 [[texture(2)]]",
                "pixel shader declares sampler texture slot");
  checkContains(source, "sampler samp2 [[sampler(2)]]", "pixel shader declares sampler state slot");
  checkContains(source, "tex2.sample(samp2", "pixel shader samples declared sampler register");
  auto x8Context = dxmt9::drawshader::makeShaderSourceContext(desc);
  x8Context.x8AlphaOneTextureMask = 1u << 2u;
  const auto x8Source = dxmt9::translator::makeTranslatedFragmentSource(shader, x8Context).value();
  checkContains(x8Source, "tex2.sample(samp2", "X8 alpha-fill still samples declared sampler");
  checkContains(x8Source, "1.0f", "X8 alpha-fill forces alpha lane to 1.0f");
  check(x8Source != source, "X8 alpha-fill differs from raw sampler emission");
  if (getenvFlag("DXMT9_DEBUG_FORCE_PIXEL_V_FLIP")) {
    checkContains(source, "1.0f -", "pixel shader forced V flip source contract");
  } else {
    checkNotContains(source, "1.0f -", "pixel shader keeps D3D texture V coordinates by default");
  }
}

void testPixelShaderInputSemanticTranslation() {
  const std::array<u32, 15> bytecode = {
      0xffff0300u, 0x0200001fu, 0x80000005u, 0x90230000u, 0x0200001fu,
      0x90000000u, 0xa00f0802u, 0x03000042u, 0x800f0000u, 0x90e40000u,
      0xa0e40802u, 0x02000001u, 0x800f0800u, 0x80e40000u, 0x0000ffffu,
  };

  ShaderBytecode code;
  code.bytes.assign(reinterpret_cast<const u8*>(bytecode.data()),
                    reinterpret_cast<const u8*>(bytecode.data() + bytecode.size()));
  code.hash = hashBytes(std::as_bytes(std::span<const u32>(bytecode.data(), bytecode.size())));
  const ShaderRef shader = ShaderRef::makeBytecode(0ull, std::move(code));

  DrawDesc desc{};
  desc.pixelShader = shader;
  const auto source = dxmt9::translator::makeTranslatedFragmentSource(
                          shader, dxmt9::drawshader::makeShaderSourceContext(desc))
                          .value();
  checkContains(source, "in.texcoord0", "ps_3_0 dcl_texcoord input maps to texcoord");
  checkContains(source, "tex2.sample(samp2", "ps_3_0 input semantic sample keeps sampler register");
  if (getenvFlag("DXMT9_DEBUG_FORCE_PIXEL_V_FLIP")) {
    checkContains(source, "1.0f -", "ps_3_0 forced V flip source contract");
  } else {
    checkNotContains(source, "1.0f -", "ps_3_0 keeps D3D texture V coordinates by default");
  }
}

void testVertexShaderOutputSemanticTranslation() {
  std::vector<u32> words;
  words.push_back(makeVersionToken(true, 3, 0));
  words.push_back(makeInstructionToken(kD3DSIO_DCL, 2));
  words.push_back(makeDclSemanticToken(kD3DDeclUsagePosition, 0));
  words.push_back(makeDstToken(kD3DSPR_TEXCRDOUT, 0));
  words.push_back(makeInstructionToken(kD3DSIO_DCL, 2));
  words.push_back(makeDclSemanticToken(kD3DDeclUsageTexcoord, 0));
  words.push_back(makeDstToken(kD3DSPR_TEXCRDOUT, 1));
  words.push_back(makeInstructionToken(kD3DSIO_DCL, 2));
  words.push_back(makeDclSemanticToken(kD3DDeclUsageColor, 1));
  words.push_back(makeDstToken(kD3DSPR_TEXCRDOUT, 2));
  words.push_back(makeInstructionToken(kD3DSIO_MOV, 2));
  words.push_back(makeDstToken(kD3DSPR_TEXCRDOUT, 0));
  words.push_back(makeSrcToken(kD3DSPR_CONST, 0));
  words.push_back(makeInstructionToken(kD3DSIO_MOV, 2));
  words.push_back(makeDstToken(kD3DSPR_TEXCRDOUT, 1));
  words.push_back(makeSrcToken(kD3DSPR_CONST, 1));
  words.push_back(makeInstructionToken(kD3DSIO_MOV, 2));
  words.push_back(makeDstToken(kD3DSPR_TEXCRDOUT, 2));
  words.push_back(makeSrcToken(kD3DSPR_CONST, 1));
  words.push_back(kD3DSIO_END);

  ShaderBytecode code;
  code.bytes.assign(reinterpret_cast<const u8*>(words.data()),
                    reinterpret_cast<const u8*>(words.data() + words.size()));
  code.hash = hashBytes(std::as_bytes(std::span<const u32>(words.data(), words.size())));
  const ShaderRef shader = ShaderRef::makeBytecode(0ull, std::move(code));

  DrawDesc desc{};
  desc.vertexShader = shader;
  const auto source = dxmt9::translator::makeTranslatedVertexSource(
                          shader, dxmt9::drawshader::makeShaderSourceContext(desc))
                          .value();
  checkContains(source, "vsConsts.vsFloatConst[0]", "vs_3_0 dcl_position o0 reads c0");
  checkContains(source, "vsConsts.vsFloatConst[1]", "vs_3_0 dcl_texcoord0/color1 reads c1");
  checkContains(source, "out.position =", "vs_3_0 dcl_position o0 writes Metal position");
  checkContains(source, "out.texcoord0 =", "vs_3_0 dcl_texcoord0 o1 maps by semantic index");
  checkContains(source, "out.secondaryColor =", "vs_3_0 dcl_color1 o2 maps to secondary color");
  checkContains(source, "ffpVs.pointSize",
                "programmable VS without oPts starts from D3DRS_POINTSIZE");
  checkContains(source, "clamp(", "programmable VS point size is clamped by render-state bounds");
  checkContains(source, "ffpVs.pointSizeMin", "pointSize clamp uses pointSizeMin");
  checkContains(source, "ffpVs.pointSizeMax", "pointSize clamp uses pointSizeMax");
  checkContains(source, "out.pointSize =", "programmable VS writes clamped pointSize output");
  const auto tc0Pos = source.find("out.texcoord0 =");
  const auto tc1Pos = source.find("out.texcoord1 =");
  const auto scPos = source.find("out.secondaryColor =");
  check(tc0Pos != std::string::npos && tc1Pos != std::string::npos && scPos != std::string::npos,
        "vs_3_0 output slots emitted");
  const auto lineAt = [&](size_t pos) {
    const size_t end = source.find('\n', pos);
    return source.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
  };
  check(lineAt(tc0Pos).substr(strlen("out.texcoord0 =")) ==
            lineAt(scPos).substr(strlen("out.secondaryColor =")),
        "vs_3_0 o1 (texcoord0) and o2 (color1) both receive c1");
  check(lineAt(tc1Pos).substr(strlen("out.texcoord1 =")) !=
            lineAt(tc0Pos).substr(strlen("out.texcoord0 =")),
        "vs_3_0 output mapping ignores raw o-register index for texcoord semantic");
  if (getenvFlag("DXMT9_DEBUG_FLIP_VERTEX_Y")) {
    checkContains(source, "-(v", "vertex shader forced Y flip source contract");
  } else {
    checkNotContains(source, "-(v", "vertex shader keeps D3D clip Y by default");
  }
}

}  // namespace

int main() {
  try {
    if (getenvFlag("DXMT9_CORE_SPEC_SOURCE_CONTRACT_ONLY")) {
      testPixelShaderSamplerRegisterTranslation();
      testPixelShaderInputSemanticTranslation();
      testVertexShaderOutputSemanticTranslation();
      return EXIT_SUCCESS;
    }

    testShaderThunk();
    testPixelShaderDepthOutputTranslation();
    testPixelShaderSamplerRegisterTranslation();
    testPixelShaderInputSemanticTranslation();
    testVertexShaderOutputSemanticTranslation();
  } catch (const TestFailure& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  } catch (const std::exception& error) {
    std::cerr << "unexpected exception: " << error.what() << '\n';
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
