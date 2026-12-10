#include "dxmt9/core.hpp"
#include "core_spec_fixtures.hpp"
#include "../../../src/d3d9/d3d9_uniform_hash_observer.hpp"
#include "../../../src/dxmt9/dxmt9_draw_state.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;

namespace {

void check(bool condition, std::string_view message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

template <typename T>
void checkEq(const T& actual, const T& expected, std::string_view message) {
  if (!(actual == expected)) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

void checkNear(float actual, float expected, std::string_view message) {
  if (std::fabs(actual - expected) > 0.0001f) {
    std::cerr << "FAIL: " << message << " actual=" << actual << " expected=" << expected << '\n';
    std::exit(1);
  }
}

void testUniformHashObserverModes() {
  using namespace dxmt9::d3d9;
  for (const auto value : {"", "full", "invalid", "0", "COUNTS"}) {
    checkEq(parseUniformHashObserverMode(value), UniformHashObserverMode::Full,
            "unset/unknown diagnostic mode preserves existing observation");
  }
  checkEq(parseUniformHashObserverMode("counts"), UniformHashObserverMode::Counts,
          "counts mode parsed exactly");
  checkEq(parseUniformHashObserverMode("parent"), UniformHashObserverMode::Parent,
          "parent mode parsed exactly");
  for (const auto mode : {UniformHashObserverMode::Full, UniformHashObserverMode::Counts,
                          UniformHashObserverMode::Parent}) {
    checkEq(uniformHashObserverTimes(mode), mode == UniformHashObserverMode::Full,
            "only full mode enters child timer scopes");
    checkEq(uniformHashObserverCounts(mode), mode != UniformHashObserverMode::Parent,
            "parent mode omits only child count publication");
  }
}

void checkMatrixNear(const Matrix4x4& actual, const Matrix4x4& expected, std::string_view message) {
  for (size_t i = 0; i < actual.m.size(); ++i) {
    if (std::fabs(actual.m[i] - expected.m[i]) > 0.0001f) {
      std::cerr << "FAIL: " << message << " index=" << i << " actual=" << actual.m[i]
                << " expected=" << expected.m[i] << '\n';
      std::exit(1);
    }
  }
}

Matrix4x4 taggedMatrix(float base) {
  Matrix4x4 matrix{};
  for (size_t i = 0; i < matrix.m.size(); ++i) {
    matrix.m[i] = base + static_cast<float>(i);
  }
  return matrix;
}

Matrix4x4 identityMatrixForTest() {
  Matrix4x4 matrix{};
  matrix.m = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
              0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  return matrix;
}

std::shared_ptr<Buffer> makeBuffer(u64 handle, u64 size, u32 usage) {
  BufferDesc desc{};
  desc.size = size;
  desc.usage = usage;
  return std::make_shared<Buffer>(std::shared_ptr<Device>{}, BufferHandle{handle}, desc);
}

std::shared_ptr<Texture> makeTexture(u64 handle, Format format, u32 levels = 1,
                                     u32 usage = UsageTexture) {
  TextureDesc desc{};
  desc.width = 64;
  desc.height = 32;
  desc.levels = levels;
  desc.format = format;
  desc.usage = usage;
  return std::make_shared<Texture>(std::shared_ptr<Device>{}, TextureHandle{handle}, desc);
}

std::shared_ptr<Surface> makeSurface(u64 handle, Format format, MultiSampleType samples,
                                     bool renderTarget, bool depthStencil) {
  SurfaceDesc desc{};
  desc.width = 128;
  desc.height = 64;
  desc.format = format;
  desc.usage = renderTarget ? UsageRenderTarget : UsageDepthStencil;
  desc.renderTarget = renderTarget;
  desc.depthStencil = depthStencil;
  desc.multiSampleType = samples;
  return std::make_shared<Surface>(std::shared_ptr<Device>{}, SurfaceHandle{handle}, desc);
}

ShaderRef makeBytecodeShader(u64 hash, std::vector<u8> bytes) {
  ShaderRef shader{};
  shader.kind = ShaderRef::Kind::Bytecode;
  shader.hash = hash;
  shader.bytecode.hash = hash ^ 0x9e3779b97f4a7c15ull;
  shader.bytecode.bytes = std::move(bytes);
  return shader;
}

std::vector<u8> wordsToBytes(std::initializer_list<u32> words) {
  std::vector<u8> bytes(words.size() * sizeof(u32));
  std::size_t offset = 0;
  for (const auto word : words) {
    std::memcpy(bytes.data() + offset, &word, sizeof(word));
    offset += sizeof(word);
  }
  return bytes;
}

u32 makeInstructionToken(u32 opcode, u32 operandCount) {
  return opcode | (operandCount << 24);
}

u32 makeRegisterToken(u32 type, u32 index, bool relative = false) {
  return index | ((type & 0x7u) << 28) | (((type >> 3) & 0x3u) << 11) |
         (relative ? (1u << 13) : 0u);
}

CanonicalDrawState makeCanonicalDrawStateForTest(const DrawDesc& desc) {
  auto hot = makeFlatDrawStateRecord(desc);
  auto shaderLayout = makeDrawShaderLayoutContext(desc);
  auto debug = makeDrawDebugSnapshot(desc, hot);
  return CanonicalDrawState{std::move(hot), std::move(shaderLayout), std::move(debug)};
}

DrawParam makeDrawParamForTest(const DrawDesc& desc) {
  DrawParam param{};
  param.primitiveType = desc.primitiveType;
  param.primitiveCount = desc.primitiveCount;
  param.startVertex = desc.startVertex;
  param.baseVertexIndex = desc.baseVertexIndex;
  param.startIndex = desc.startIndex;
  param.indexType = desc.indexType;
  param.indexed = desc.indexBuffer || !desc.userIndexData.empty();
  return param;
}

template <std::size_t MaxEntries>
void checkFlatStateValue(const FlatStateSet<MaxEntries>& states, u32 key, u32 expected,
                         std::string_view message) {
  checkEq(flatStateOr(states, key, 0xffffffffu), expected, message);
}

template <typename StateTable>
bool stateTableDirty(const StateTable& table, u32 key) {
  return (table.dirty[StateTable::word(key)] & StateTable::bit(key)) != 0;
}

void testStateValueTableDirtyHashContract() {
  RenderStateTable a;
  RenderStateTable b;

  a.set(RS_Z_ENABLE, 1u);
  b.set(RS_Z_ENABLE, 1u);
  const u64 firstHash = a.rollingHash;
  checkEq(a, b, "state value table equality ignores dirty metadata");
  check((a.dirty[RenderStateTable::word(RS_Z_ENABLE)] & RenderStateTable::bit(RS_Z_ENABLE)) != 0,
        "state value table marks dirty bit on insert");

  a.clearDirty();
  checkEq(a, b, "state value table remains equal after clearing dirty metadata");
  a.set(RS_Z_ENABLE, 1u);
  checkEq(a.rollingHash, firstHash, "state value table hash is stable for redundant set");
  check(a.dirty[RenderStateTable::word(RS_Z_ENABLE)] == 0u,
        "state value table redundant set does not mark dirty");

  a.set(RS_Z_ENABLE, 0u);
  check(a.rollingHash != firstHash, "state value table hash changes on value update");
  check((a.dirty[RenderStateTable::word(RS_Z_ENABLE)] & RenderStateTable::bit(RS_Z_ENABLE)) != 0,
        "state value table marks dirty bit on value update");

  a.erase(RS_Z_ENABLE);
  check(!a.contains(RS_Z_ENABLE), "state value table erase clears occupancy");
  checkEq(a.size(), std::size_t{0}, "state value table erase updates count");
}

void testStateDrawTransform() {
  DeviceState state;
  state.reset();

  state.viewport = {10, 20, 640, 480, 0.25f, 0.75f};
  state.scissorRect = {11, 22, 333, 444};
  state.renderStates[RS_SCISSOR_TEST_ENABLE] = 1;
  state.renderStates[RS_CLIP_PLANE_ENABLE] = 0x3u;
  state.renderStates[RS_ALPHA_TEST_ENABLE] = 1;
  state.renderStates[RS_ALPHA_FUNC] = static_cast<u32>(CompareFunc::GreaterEqual);

  state.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::SelectArg1);
  state.textureStageStates[0][TSS_TEXCOORD_INDEX] = 5;
  state.textureStageStates[0][TSS_TEXTURE_TRANSFORM_FLAGS] = 7;
  state.samplerStates[0][SAMP_ADDRESS_U] = 3;
  state.samplerStates[0][SAMP_MAX_ANISOTROPY] = 8;

  state.transforms[XFORM_TEXTURE_BASE] = taggedMatrix(100.0f);
  state.clipPlanes[0] = {1.0f, 2.0f, 3.0f, 4.0f};
  state.clipPlanes[1] = {5.0f, 6.0f, 7.0f, 8.0f};
  state.clipPlanes[2] = {9.0f, 10.0f, 11.0f, 12.0f};

  const DrawCallArgs args{PrimitiveType::TriangleFan, 2, 17, -3, 29, IndexType::UInt32};
  const DrawDesc desc = makeDrawDescFromState(state, args);

  checkEq(desc.primitiveType, PrimitiveType::TriangleList,
          "triangle fan normalizes to triangle list");
  checkEq(desc.primitiveCount, 2u, "primitive count copied");
  checkEq(desc.startVertex, 17u, "start vertex copied");
  checkEq(desc.baseVertexIndex, -3, "base vertex copied");
  checkEq(desc.startIndex, 29u, "start index copied");
  checkEq(desc.indexType, IndexType::UInt32, "index type copied");

  checkEq(desc.viewport.viewport, state.viewport, "viewport copied");
  checkEq(desc.viewport.scissor, state.scissorRect, "scissor copied");
  check(desc.viewport.scissorEnabled, "scissor enable derived from render state");

  checkEq(desc.rs.values.at(RS_ALPHA_TEST_ENABLE), 1u, "render state copied");
  checkEq(desc.textures[0].stageStates.at(TSS_COLOR_OP), static_cast<u32>(TextureOp::SelectArg1),
          "texture-stage state copied");
  checkEq(desc.textures[0].stageStates.at(TSS_TEXCOORD_INDEX), 5u, "texture-stage texcoord copied");
  checkEq(desc.samplers[0].states.at(SAMP_ADDRESS_U), 3u, "sampler state copied");
  checkEq(desc.samplers[0].states.at(SAMP_MAX_ANISOTROPY), 8u, "sampler anisotropy copied");

  checkEq(desc.vertexShader.kind, ShaderRef::Kind::FixedFunctionVertex,
          "fixed-function vertex shader selected");
  check(desc.vertexShader.vertexKey.has_value(), "fixed-function vertex key generated");
  checkEq(desc.vertexShader.hash, makeFfpVertexKey(state).hash,
          "fixed-function vertex hash matches state");
  checkEq(desc.pixelShader.kind, ShaderRef::Kind::FixedFunctionPixel,
          "fixed-function pixel shader selected");
  check(desc.pixelShader.pixelKey.has_value(), "fixed-function pixel key generated");
  checkEq(desc.pixelShader.hash, makeFfpPixelKey(state).hash,
          "fixed-function pixel hash matches state");

  checkEq(desc.clipPlaneMask, 0x3u, "clip plane mask copied");
  for (size_t i = 0; i < 4; ++i) {
    checkNear(desc.clipPlanes[0][i], state.clipPlanes[0][i], "enabled clip plane 0 propagated");
    checkNear(desc.clipPlanes[1][i], state.clipPlanes[1][i], "enabled clip plane 1 propagated");
    checkNear(desc.clipPlanes[2][i], 0.0f, "disabled clip plane cleared");
  }
  checkEq(desc.textureTransforms[0], state.transforms.at(XFORM_TEXTURE_BASE),
          "texture transform propagated");
}

void testFlatDrawStateTracksNonIdentityTextureTransformMask() {
  DrawDesc desc{};
  desc.textureTransforms.fill(identityMatrixForTest());
  desc.textureTransforms[1] = taggedMatrix(1000.0f);

  auto unbound = makeFlatDrawStateRecord(desc);
  checkEq(unbound.nonIdentityTextureTransformStageMask, 1u << 1u,
          "flat draw state records non-identity texture-transform stages");
  checkEq(unbound.key.nonIdentityTextureTransformStageMask,
          unbound.nonIdentityTextureTransformStageMask,
          "flat draw key mirrors non-identity texture-transform stage mask");
  checkEq(unbound.nonIdentityTextureTransformStageMask & unbound.textureMask, 0u,
          "unbound transformed texture stage does not imply projected compat");

  desc.textures[1].handle = Handle{0x1000u};
  const auto bound = makeFlatDrawStateRecord(desc);
  checkEq(bound.nonIdentityTextureTransformStageMask & bound.textureMask, 1u << 1u,
          "bound transformed texture stage is available to projected compat");
}

void testTransformMultiplicationOrderAndBlendSlots() {
  DeviceState state;
  state.reset();

  Matrix4x4 world{};
  world.m = {
      2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 3.0f, 0.0f, 0.0f,
      0.0f, 0.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f,
  };
  Matrix4x4 blendWorld1{};
  blendWorld1.m = {
      11.0f, 0.0f, 0.0f,  0.0f, 0.0f, 13.0f, 0.0f, 0.0f,
      0.0f,  0.0f, 17.0f, 0.0f, 0.0f, 0.0f,  0.0f, 1.0f,
  };
  Matrix4x4 view{};
  view.m = {
      1.0f, 5.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 0.0f,
      0.0f, 0.0f, 1.0f, 7.0f, 0.0f, 0.0f, 0.0f, 1.0f,
  };
  Matrix4x4 projection{};
  projection.m = {
      10.0f, 0.0f, 0.0f,  0.0f, 0.0f, 20.0f, 0.0f, 0.0f,
      0.0f,  0.0f, 30.0f, 0.0f, 0.0f, 0.0f,  0.0f, 40.0f,
  };

  state.transforms[XFORM_WORLD_BASE] = world;
  state.transforms[XFORM_WORLD_BASE + 1u] = blendWorld1;
  state.transforms[XFORM_VIEW] = view;
  state.transforms[XFORM_PROJECTION] = projection;

  const DrawDesc desc = makeDrawDescFromState(state, {});
  Matrix4x4 expectedWorldViewProj{};
  expectedWorldViewProj.m = {
      20.0f, 200.0f, 0.0f,   0.0f,    0.0f, 60.0f, 540.0f, 0.0f,
      0.0f,  0.0f,   120.0f, 1120.0f, 0.0f, 0.0f,  0.0f,   40.0f,
  };
  Matrix4x4 expectedViewProj{};
  expectedViewProj.m = {
      10.0f, 100.0f, 0.0f,  0.0f,   0.0f, 20.0f, 180.0f, 0.0f,
      0.0f,  0.0f,   30.0f, 280.0f, 0.0f, 0.0f,  0.0f,   40.0f,
  };
  Matrix4x4 expectedBlendWorld1ViewProj{};
  expectedBlendWorld1ViewProj.m = {
      110.0f, 1100.0f, 0.0f,   0.0f,    0.0f, 260.0f, 2340.0f, 0.0f,
      0.0f,   0.0f,    510.0f, 4760.0f, 0.0f, 0.0f,   0.0f,    40.0f,
  };
  Matrix4x4 expectedWorldView{};
  expectedWorldView.m = {
      2.0f, 10.0f, 0.0f, 0.0f,  0.0f, 3.0f, 18.0f, 0.0f,
      0.0f, 0.0f,  4.0f, 28.0f, 0.0f, 0.0f, 0.0f,  1.0f,
  };
  Matrix4x4 expectedBlendWorld1View{};
  expectedBlendWorld1View.m = {
      11.0f, 55.0f, 0.0f,  0.0f,   0.0f, 13.0f, 78.0f, 0.0f,
      0.0f,  0.0f,  17.0f, 119.0f, 0.0f, 0.0f,  0.0f,  1.0f,
  };

  checkMatrixNear(desc.worldViewProj, expectedWorldViewProj,
                  "world-view-projection multiply order");
  checkMatrixNear(desc.ffpView, view, "FFP light transform preserves the View matrix");
  checkMatrixNear(desc.ffpBlendWorldViewProj[0], expectedWorldViewProj,
                  "blend slot 0 uses WORLD0 * VIEW * PROJECTION");
  checkMatrixNear(desc.ffpBlendWorldViewProj[1], expectedBlendWorld1ViewProj,
                  "blend slot 1 uses WORLD1 * VIEW * PROJECTION");
  checkMatrixNear(desc.ffpBlendWorldViewProj[2], expectedViewProj,
                  "unset blend slot uses identity WORLD2");
  checkMatrixNear(desc.ffpBlendWorldView[0], expectedWorldView,
                  "blend slot 0 carries WORLD0 * VIEW for lighting and fog");
  checkMatrixNear(desc.ffpBlendWorldView[1], expectedBlendWorld1View,
                  "blend slot 1 carries WORLD1 * VIEW for lighting and fog");
  checkMatrixNear(desc.ffpBlendWorldView[2], view,
                  "unset blend slot carries identity WORLD2 * VIEW");
  checkNear(desc.ffpBlendNormalMatrix[0].m[0], 0.5f,
            "blend slot 0 inverse-transpose normal X scale");
  checkNear(desc.ffpBlendNormalMatrix[0].m[5], 1.0f / 3.0f,
            "blend slot 0 inverse-transpose normal Y scale");
  checkNear(desc.ffpBlendNormalMatrix[0].m[10], 0.25f,
            "blend slot 0 inverse-transpose normal Z scale");
  checkNear(desc.ffpBlendNormalMatrix[1].m[0], 1.0f / 11.0f,
            "blend slot 1 inverse-transpose normal X scale");
  checkNear(desc.ffpBlendNormalMatrix[1].m[5], 1.0f / 13.0f,
            "blend slot 1 inverse-transpose normal Y scale");
  checkNear(desc.ffpBlendNormalMatrix[1].m[10], 1.0f / 17.0f,
            "blend slot 1 inverse-transpose normal Z scale");
}

void testExtendedWorldMatrixTransformRoundTrip() {
  // P0-2: D3DTS_WORLDMATRIX(i) was previously capped at i < 4 in
  // `transformStateFromD3D`, silently dropping anything beyond. Verify
  // the public-ABI codes (256 + i) for i = 5 and i = 254 now map into
  // distinct canonical slots, round-trip through the canonical state
  // table, and survive the makeDrawDescFromState transform readback.
  using dxmt9::d3d9::devicec::transformStateFromD3D;
  constexpr u32 kD3dtsWorldBase = 256u;
  constexpr u32 kHighIndex = 254u;
  constexpr u32 kMidIndex = 5u;

  const u32 slotMid = transformStateFromD3D(kD3dtsWorldBase + kMidIndex);
  const u32 slotHigh = transformStateFromD3D(kD3dtsWorldBase + kHighIndex);
  checkEq(slotMid, XFORM_WORLD_BASE + kMidIndex,
          "D3DTS_WORLDMATRIX(5) maps to XFORM_WORLD_BASE + 5");
  checkEq(slotHigh, XFORM_WORLD_BASE + kHighIndex,
          "D3DTS_WORLDMATRIX(254) maps to XFORM_WORLD_BASE + 254");
  check(slotHigh < kMaxTransformSlots,
        "extended world-matrix slot stays inside canonical slot table");
  check(slotMid != XFORM_VIEW && slotHigh != XFORM_VIEW,
        "extended world-matrix slots do not collide with XFORM_VIEW");
  check(slotMid != XFORM_PROJECTION && slotHigh != XFORM_PROJECTION,
        "extended world-matrix slots do not collide with XFORM_PROJECTION");
  check(slotMid < XFORM_TEXTURE_BASE && slotHigh < XFORM_TEXTURE_BASE,
        "extended world-matrix slots do not collide with XFORM_TEXTURE_BASE");

  const Matrix4x4 midMatrix = taggedMatrix(500.0f);
  const Matrix4x4 highMatrix = taggedMatrix(2540.0f);

  DeviceState state;
  state.reset();
  state.transforms.set(slotMid, midMatrix);
  state.transforms.set(slotHigh, highMatrix);

  check(state.transforms.contains(slotMid), "transform table accepts mid extended world slot");
  check(state.transforms.contains(slotHigh), "transform table accepts high extended world slot");
  checkEq(state.transforms.at(slotMid), midMatrix,
          "transform table round-trips D3DTS_WORLDMATRIX(5) matrix");
  checkEq(state.transforms.at(slotHigh), highMatrix,
          "transform table round-trips D3DTS_WORLDMATRIX(254) matrix");

  // FFP consumer cap: per Wine's MAX_VERTEX_BLEND_MATRICES = 4 the FFP
  // shader-source generator only consumes the first four world slots,
  // so high indices must not pollute makeBlendWorldViewProjFromState.
  // The downstream draw-desc array is sized at 4 by intent.
  Matrix4x4 identity{};
  identity.m = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  state.transforms.set(XFORM_VIEW, identity);
  state.transforms.set(XFORM_PROJECTION, identity);
  const DrawDesc desc = makeDrawDescFromState(state, {});
  checkEq(desc.ffpBlendWorldViewProj.size(), std::size_t{4},
          "ffpBlendWorldViewProj retains 4-matrix FFP cap (Wine parity)");
}

void testClipPlaneLimitsAtCoreBoundary() {
  auto backend = std::make_shared<dxmt9::core::spec::RecordingBackend>();
  Factory factory(BackendLimits{}, backend);
  PresentParameters params{};
  params.backBufferWidth = 32;
  params.backBufferHeight = 32;
  params.backBufferFormat = Format::A8R8G8B8;
  params.windowed = true;
  params.deviceWindow = Handle{0x5150};

  auto device = factory.createDevice(0, params);
  check(device != nullptr, "clip-plane limit device creation");

  for (u32 i = 0; i < kMaxClipPlanes; ++i) {
    const ClipPlane plane{
        1.0f + static_cast<float>(i),
        2.0f + static_cast<float>(i),
        3.0f + static_cast<float>(i),
        4.0f + static_cast<float>(i),
    };
    checkEq(device->setClipPlane(i, plane), D3D_OK, "clip-plane slot within max succeeds");
  }

  const ClipPlane rejectedPlane{9.0f, 8.0f, 7.0f, 6.0f};
  checkEq(device->setClipPlane(kMaxClipPlanes, rejectedPlane), D3DERR_INVALIDCALL,
          "clip-plane slot past max is rejected");

  checkEq(device->setRenderState(RS_CLIP_PLANE_ENABLE, 0xffffffffu), D3D_OK,
          "clip-plane enable mask with high bits is accepted at state boundary");
  checkEq(device->drawPrimitive(PrimitiveType::TriangleList, 1), D3D_OK,
          "clip-plane limit draw records");
  checkEq(backend->draws.size(), std::size_t{1}, "clip-plane limit records one draw");

  const auto& draw = backend->draws.back();
  checkEq(draw.uniforms.clipPlaneMask, 0xffffffffu,
          "clip-plane mask value is preserved for downstream consumers");
  for (u32 i = 0; i < kMaxClipPlanes; ++i) {
    for (size_t component = 0; component < 4; ++component) {
      const float expected = static_cast<float>(component + 1u + i);
      checkNear(draw.uniforms.clipPlanes[i][component], expected,
                "clip-plane value propagates for each supported slot");
    }
  }
}

// R-CORE-3.9: D3DRS_WRAP0..15 must be accepted, shadowed, and round-trip
// through GetRenderState like any other render state. Enabled cylindrical
// wrap has no Metal equivalent and is a documented no-op (no backend
// consumer is wired); this test only proves the Set/Get round-trip and the
// default-0 (disabled) behaviour across BOTH D3D9 value ranges
// (WRAP0..7 = 128..135, WRAP8..15 = 198..205).
void testWrapRenderStateRoundTrip() {
  auto backend = std::make_shared<dxmt9::core::spec::RecordingBackend>();
  Factory factory(BackendLimits{}, backend);
  PresentParameters params{};
  params.backBufferWidth = 32;
  params.backBufferHeight = 32;
  params.backBufferFormat = Format::A8R8G8B8;
  params.windowed = true;
  params.deviceWindow = Handle{0x5151};

  auto device = factory.createDevice(0, params);
  check(device != nullptr, "wrap render-state device creation");

  // Full WRAP0..7 coverage plus representative slots from the high
  // WRAP8..15 range.
  const std::array<std::pair<u32, u32>, 10> cases{{
      {RS_WRAP0, 128u},
      {RS_WRAP1, 129u},
      {RS_WRAP2, 130u},
      {RS_WRAP3, 131u},
      {RS_WRAP4, 132u},
      {RS_WRAP5, 133u},
      {RS_WRAP6, 134u},
      {RS_WRAP7, 135u},
      {RS_WRAP8, 198u},
      {RS_WRAP15, 205u},
  }};

  // Default is 0 (disabled) before any SetRenderState.
  for (const auto& [slot, value] : cases) {
    checkEq(slot, value, "WRAP constant matches verified D3D9 value");
    checkEq(device->getRenderState(slot), 0u, "WRAP render state defaults to 0 (disabled)");
  }

  // SetRenderState round-trips a non-default ENABLED value (no-op consumer
  // wise, but must still be shadowed and readable).
  for (const auto& [slot, value] : cases) {
    checkEq(device->setRenderState(slot, 1u), D3D_OK,
            "SetRenderState(WRAP) is accepted at the state boundary");
    checkEq(device->getRenderState(slot), 1u,
            "GetRenderState(WRAP) round-trips the shadowed ENABLED value");
  }

  // Distinct per-slot values round-trip independently (no slot aliasing
  // between the 128..135 and 198..205 ranges).
  for (u32 i = 0; i < cases.size(); ++i) {
    const u32 slot = cases[i].first;
    const u32 value = 0xC0DE0000u + i;
    checkEq(device->setRenderState(slot, value), D3D_OK,
            "SetRenderState(WRAP) accepts an arbitrary shadowed value");
  }
  for (u32 i = 0; i < cases.size(); ++i) {
    checkEq(device->getRenderState(cases[i].first), 0xC0DE0000u + i,
            "GetRenderState(WRAP) returns the exact per-slot shadowed value");
  }
}

void testAcceptedRenderStateRoundTripPolicies() {
  auto backend = std::make_shared<dxmt9::core::spec::RecordingBackend>();
  Factory factory(BackendLimits{}, backend);
  PresentParameters params{};
  params.backBufferWidth = 32;
  params.backBufferHeight = 32;
  params.backBufferFormat = Format::A8R8G8B8;
  params.windowed = true;
  params.deviceWindow = Handle{0x5152};

  auto device = factory.createDevice(0, params);
  check(device != nullptr, "accepted render-state device creation");

  constexpr u32 kRsShadeMode = 9u;
  constexpr u32 kRsLastPixel = 16u;
  constexpr u32 kRsDitherEnable = 26u;
  constexpr u32 kRsClipping = 136u;
  constexpr u32 kRsColorVertex = 141u;
  constexpr u32 kRsLocalViewer = 142u;
  const std::array<std::pair<u32, u32>, 6> defaults{{
      {kRsShadeMode, 2u},
      {kRsLastPixel, 1u},
      {kRsDitherEnable, 0u},
      {kRsClipping, 1u},
      {kRsColorVertex, 1u},
      {kRsLocalViewer, 1u},
  }};
  for (const auto& [slot, expected] : defaults) {
    checkEq(device->getRenderState(slot), expected,
            "accepted render state exposes the D3D9 default value");
  }

  const std::array<std::pair<u32, u32>, 6> updates{{
      {kRsShadeMode, 1u},
      {kRsLastPixel, 0u},
      {kRsDitherEnable, 1u},
      {kRsClipping, 0u},
      {kRsColorVertex, 0u},
      {kRsLocalViewer, 0u},
  }};
  for (const auto& [slot, value] : updates) {
    checkEq(device->setRenderState(slot, value), D3D_OK,
            "accepted render state SetRenderState succeeds");
    checkEq(device->getRenderState(slot), value,
            "accepted render state round-trips through GetRenderState");
  }
}

// Wine D3D9 behavioral oracles:
//   dlls/d3d9/tests/stateblock.c:render_state_default_data_init
//   dlls/d3d9/tests/device.c:test_texture_stage_states
// This is the complete non-dead D3D9 initial render-state matrix plus every
// public texture-stage and sampler default. Point size is driver-dependent;
// dxmt9 exposes the same 1.0f value its FFP/programmable fallback consumes.
void testInitialD3D9StateMatrix() {
  auto backend = std::make_shared<dxmt9::core::spec::RecordingBackend>();
  BackendLimits limits{};
  limits.maxColorAttachments = kMaxRenderTargets;
  Factory factory(limits, backend);
  PresentParameters params{};
  params.backBufferWidth = 32;
  params.backBufferHeight = 32;
  params.backBufferFormat = Format::A8R8G8B8;
  params.windowed = true;
  params.deviceWindow = Handle{0x5153};
  params.enableAutoDepthStencil = false;

  auto device = factory.createDevice(0, params);
  check(device != nullptr, "initial-state matrix device creation");

  constexpr u32 f0 = std::bit_cast<u32>(0.0f);
  constexpr u32 f1 = std::bit_cast<u32>(1.0f);
  const auto renderDefaults = std::to_array<std::pair<u32, u32>>({
      {RS_Z_ENABLE, 0u},
      {RS_FILL_MODE, 3u},  // D3DFILL_SOLID.
      {9u, 2u},            // SHADEMODE = GOURAUD.
      {RS_Z_WRITE_ENABLE, 1u},
      {RS_ALPHA_TEST_ENABLE, 0u},
      {16u, 1u},  // LASTPIXEL.
      {RS_SRC_BLEND, static_cast<u32>(BlendFactor::One)},
      {RS_DEST_BLEND, static_cast<u32>(BlendFactor::Zero)},
      {RS_CULL_MODE, static_cast<u32>(CullMode::Ccw)},
      {RS_Z_FUNC, static_cast<u32>(CompareFunc::LessEqual)},
      {RS_ALPHA_REF, 0u},
      {RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Always)},
      {26u, 0u},  // DITHERENABLE.
      {RS_ALPHABLEND_ENABLE, 0u},
      {RS_FOG_ENABLE, 0u},
      {RS_SPECULAR_ENABLE, 0u},
      {RS_FOG_COLOR, 0u},
      {RS_FOG_TABLE_MODE, static_cast<u32>(FogMode::None)},
      {RS_FOG_START, f0},
      {RS_FOG_END, f1},
      {RS_FOG_DENSITY, f1},
      {RS_RANGE_FOG, 0u},
      {RS_STENCIL_ENABLE, 0u},
      {RS_STENCIL_FAIL, static_cast<u32>(StencilOp::Keep)},
      {RS_STENCIL_ZFAIL, static_cast<u32>(StencilOp::Keep)},
      {RS_STENCIL_PASS, static_cast<u32>(StencilOp::Keep)},
      {RS_STENCIL_FUNC, static_cast<u32>(CompareFunc::Always)},
      {RS_STENCIL_REF, 0u},
      {RS_STENCIL_MASK, 0xffffffffu},
      {RS_STENCIL_WRITEMASK, 0xffffffffu},
      {RS_TEXTURE_FACTOR, 0xffffffffu},
      {RS_WRAP0, 0u},
      {RS_WRAP1, 0u},
      {RS_WRAP2, 0u},
      {RS_WRAP3, 0u},
      {RS_WRAP4, 0u},
      {RS_WRAP5, 0u},
      {RS_WRAP6, 0u},
      {RS_WRAP7, 0u},
      {RS_CLIPPING, 1u},
      {RS_LIGHTING, 1u},
      {RS_AMBIENT, 0u},
      {RS_FOG_FROM_VERTEX, static_cast<u32>(FogMode::None)},
      {141u, 1u},  // COLORVERTEX.
      {RS_LOCAL_VIEWER, 1u},
      {RS_NORMALIZE_NORMALS, 0u},
      {RS_DIFFUSE_MATERIAL_SOURCE, 1u},   // D3DMCS_COLOR1.
      {RS_SPECULAR_MATERIAL_SOURCE, 2u},  // D3DMCS_COLOR2.
      {RS_AMBIENT_MATERIAL_SOURCE, 0u},   // D3DMCS_MATERIAL.
      {RS_EMISSIVE_MATERIAL_SOURCE, 0u},
      {RS_VERTEX_BLEND, 0u},
      {RS_CLIP_PLANE_ENABLE, 0u},
      {RS_POINTSIZE, f1},
      {RS_POINTSIZE_MIN, f1},
      {RS_POINT_SPRITE_ENABLE, 0u},
      {RS_POINT_SCALE_ENABLE, 0u},
      {RS_POINTSCALE_A, f1},
      {RS_POINTSCALE_B, f0},
      {RS_POINTSCALE_C, f0},
      {161u, 1u},           // MULTISAMPLEANTIALIAS.
      {162u, 0xffffffffu},  // MULTISAMPLEMASK.
      {163u, 0u},           // PATCHEDGESTYLE = DISCRETE.
      {RS_POINTSIZE_MAX, std::bit_cast<u32>(device->caps().maxPointSize)},
      {RS_INDEXED_VERTEX_BLEND_ENABLE, 0u},
      {RS_COLOR_WRITE_ENABLE, 0x0fu},
      {170u, f0},  // TWEENFACTOR.
      {RS_BLEND_OP, static_cast<u32>(BlendOp::Add)},
      {172u, 3u},  // POSITIONDEGREE = CUBIC.
      {173u, 1u},  // NORMALDEGREE = LINEAR.
      {RS_SCISSOR_TEST_ENABLE, 0u},
      {RS_SLOPE_SCALE_DEPTH_BIAS, f0},
      {176u, 0u},  // ANTIALIASEDLINEENABLE.
      {178u, f1},  // MINTESSELLATIONLEVEL.
      {179u, f1},  // MAXTESSELLATIONLEVEL.
      {180u, f0},  // ADAPTIVETESS_X.
      {RS_ADAPTIVETESS_Y, f0},
      {182u, f1},  // ADAPTIVETESS_Z.
      {183u, f0},  // ADAPTIVETESS_W.
      {184u, 0u},  // ENABLEADAPTIVETESSELLATION.
      {RS_TWO_SIDED_STENCIL_MODE, 0u},
      {RS_STENCIL_CCW_FAIL, static_cast<u32>(StencilOp::Keep)},
      {RS_STENCIL_CCW_ZFAIL, static_cast<u32>(StencilOp::Keep)},
      {RS_STENCIL_CCW_PASS, static_cast<u32>(StencilOp::Keep)},
      {RS_STENCIL_CCW_FUNC, static_cast<u32>(CompareFunc::Always)},
      {RS_COLOR_WRITE_ENABLE1, 0x0fu},
      {RS_COLOR_WRITE_ENABLE2, 0x0fu},
      {RS_COLOR_WRITE_ENABLE3, 0x0fu},
      {RS_BLEND_FACTOR, 0xffffffffu},
      {RS_SRGB_WRITE_ENABLE, 0u},
      {RS_DEPTH_BIAS, f0},
      {RS_WRAP8, 0u},
      {RS_WRAP9, 0u},
      {RS_WRAP10, 0u},
      {RS_WRAP11, 0u},
      {RS_WRAP12, 0u},
      {RS_WRAP13, 0u},
      {RS_WRAP14, 0u},
      {RS_WRAP15, 0u},
      {RS_SEPARATE_ALPHA_BLEND_ENABLE, 0u},
      {RS_SRC_BLEND_ALPHA, static_cast<u32>(BlendFactor::One)},
      {RS_DEST_BLEND_ALPHA, static_cast<u32>(BlendFactor::Zero)},
      {RS_BLEND_OP_ALPHA, static_cast<u32>(BlendOp::Add)},
  });
  for (const auto& [state, expected] : renderDefaults) {
    checkEq(device->getRenderState(state), expected,
            std::string("initial render-state matrix value, state=") + std::to_string(state));
  }

  for (u32 stage = 0; stage < kMaxTextureStages; ++stage) {
    const auto tssDefaults = std::to_array<std::pair<u32, u32>>({
        {TSS_COLOR_OP, static_cast<u32>(stage == 0 ? TextureOp::Modulate : TextureOp::Disable)},
        {TSS_COLOR_ARG1, 2u},
        {TSS_COLOR_ARG2, 1u},
        {TSS_ALPHA_OP, static_cast<u32>(stage == 0 ? TextureOp::SelectArg1 : TextureOp::Disable)},
        {TSS_ALPHA_ARG1, 2u},
        {TSS_ALPHA_ARG2, 1u},
        {TSS_BUMPENVMAT00, 0u},
        {TSS_BUMPENVMAT01, 0u},
        {TSS_BUMPENVMAT10, 0u},
        {TSS_BUMPENVMAT11, 0u},
        {TSS_TEXCOORD_INDEX, stage},
        {TSS_BUMPENVLSCALE, 0u},
        {TSS_BUMPENVLOFFSET, 0u},
        {TSS_TEXTURE_TRANSFORM_FLAGS, 0u},
        {TSS_COLOR_ARG0, 1u},
        {TSS_ALPHA_ARG0, 1u},
        {TSS_RESULT_ARG, 1u},
        {TSS_CONSTANT, 0u},
    });
    for (const auto& [state, expected] : tssDefaults) {
      checkEq(device->getTextureStageState(stage, state), expected,
              std::string("initial texture-stage-state matrix value, stage=") +
                  std::to_string(stage) + ", state=" + std::to_string(state));
    }
  }

  const auto samplerDefaults = std::to_array<std::pair<u32, u32>>({
      {SAMP_ADDRESS_U, 1u},
      {SAMP_ADDRESS_V, 1u},
      {SAMP_ADDRESS_W, 1u},
      {SAMP_BORDER_COLOR, 0u},
      {SAMP_MAG_FILTER, 1u},
      {SAMP_MIN_FILTER, 1u},
      {SAMP_MIP_FILTER, 0u},
      {SAMP_MIPMAP_LOD_BIAS, f0},
      {SAMP_MAX_MIP_LEVEL, 0u},
      {SAMP_MAX_ANISOTROPY, 1u},
      {SAMP_SRGB_TEXTURE, 0u},
      {SAMP_ELEMENT_INDEX, 0u},
      {SAMP_DMAP_OFFSET, 0u},
  });
  for (u32 sampler = 0; sampler < kMaxSamplers; ++sampler) {
    for (const auto& [state, expected] : samplerDefaults) {
      checkEq(device->getSamplerState(sampler, state), expected,
              std::string("initial sampler-state matrix value, sampler=") +
                  std::to_string(sampler) + ", state=" + std::to_string(state));
    }
  }

  params.deviceWindow = Handle{0x5154};
  params.enableAutoDepthStencil = true;
  params.autoDepthStencilFormat = Format::D24S8;
  auto depthDevice = factory.createDevice(0, params);
  check(depthDevice != nullptr, "auto-depth initial-state device creation");
  checkEq(depthDevice->getRenderState(RS_Z_ENABLE), 1u,
          "ZENABLE defaults TRUE when auto depth-stencil is created");
}

void testClipPlaneTransformPayloadAndMaskBounds() {
  DeviceState state;
  state.reset();

  Matrix4x4 world{};
  world.m = {
      2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 3.0f, 0.0f, 0.0f,
      0.0f, 0.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f,
  };
  Matrix4x4 view{};
  view.m = {
      5.0f, 0.0f, 0.0f,  0.0f, 0.0f, 7.0f, 0.0f, 0.0f,
      0.0f, 0.0f, 11.0f, 0.0f, 1.0f, 2.0f, 3.0f, 1.0f,
  };
  Matrix4x4 projection{};
  projection.m = {
      13.0f, 0.0f, 0.0f,  0.0f, 0.0f, 17.0f, 0.0f, 0.0f,
      0.0f,  0.0f, 19.0f, 0.0f, 0.0f, 0.0f,  0.0f, 1.0f,
  };
  state.transforms[XFORM_WORLD_BASE] = world;
  state.transforms[XFORM_VIEW] = view;
  state.transforms[XFORM_PROJECTION] = projection;

  state.clipPlanes[0] = {65.0f, 238.0f, 627.0f, 248.0f};
  state.clipPlanes[1] = {999.0f, 999.0f, 999.0f, 999.0f};
  state.clipPlanes[2] = {-130.0f, 119.0f, 0.0f, 17.0f};
  state.clipPlanes[5] = {0.0f, 0.0f, -209.0f, -49.0f};
  constexpr u32 kClipMask = (1u << 0u) | (1u << 2u) | (1u << 5u) | (1u << 9u);
  state.renderStates[RS_CLIP_PLANE_ENABLE] = kClipMask;

  const DrawDesc desc = makeDrawDescFromState(state, {});
  const auto uniforms = makeDrawUniformPayload(desc);
  const auto canonical = makeCanonicalDrawStateFromState(state, {});

  checkEq(desc.clipPlaneMask, kClipMask,
          "draw desc preserves clip-plane mask including unsupported high bits");
  checkEq(uniforms.clipPlaneMask, desc.clipPlaneMask,
          "draw uniform payload preserves clip-plane mask");
  checkEq(canonical.shaderLayout.clipPlaneMask, desc.clipPlaneMask,
          "shader layout preserves clip-plane mask");
  checkEq(canonical.hot.clipPlaneMask, desc.clipPlaneMask,
          "canonical hot state preserves clip-plane mask");

  const std::array<ClipPlane, kMaxClipPlanes> expected{{
      {1.0f, 2.0f, 3.0f, -4.0f},
      {0.0f, 0.0f, 0.0f, 0.0f},
      {-2.0f, 1.0f, 0.0f, 9.0f},
      {0.0f, 0.0f, 0.0f, 0.0f},
      {0.0f, 0.0f, 0.0f, 0.0f},
      {0.0f, 0.0f, -1.0f, 8.0f},
  }};

  for (size_t plane = 0; plane < expected.size(); ++plane) {
    for (size_t component = 0; component < 4; ++component) {
      checkNear(desc.clipPlanes[plane][component], expected[plane][component],
                "fixed-function draw transforms world-space clip planes "
                "using view-projection only");
      checkNear(uniforms.clipPlanes[plane][component], expected[plane][component],
                "fixed-function uniforms store transformed enabled clip planes only");
    }
  }

  const auto changed = [&] {
    DeviceState next = state;
    next.clipPlanes[2][1] += 357.0f;
    return makeCanonicalDrawStateFromState(next, {});
  }();
  check(changed.hot.key.clipPlanesHash != canonical.hot.key.clipPlanesHash,
        "transformed clip-plane payload participates in canonical key hash");

  DeviceState programmable = state;
  programmable.vertexShader =
      makeBytecodeShader(0x3010203040506070ull, wordsToBytes({
                                                    0xfffe0200u,
                                                    makeInstructionToken(1u, 2u),
                                                    makeRegisterToken(4u, 0u),
                                                    makeRegisterToken(2u, 0u),
                                                    0xffffu,
                                                }));
  const DrawDesc programmableDesc = makeDrawDescFromState(programmable, {});
  const auto programmableUniforms = makeDrawUniformPayload(programmableDesc);
  for (size_t plane = 0; plane < kMaxClipPlanes; ++plane) {
    const ClipPlane expectedPlane =
        (kClipMask & (1u << plane)) != 0 ? programmable.clipPlanes[plane] : ClipPlane{};
    for (size_t component = 0; component < 4; ++component) {
      checkNear(programmableDesc.clipPlanes[plane][component], expectedPlane[component],
                "programmable draw preserves clip-space plane coefficients");
      checkNear(programmableUniforms.clipPlanes[plane][component], expectedPlane[component],
                "programmable uniforms preserve clip-space plane coefficients");
    }
  }
}

void testClippingFalseSuppressesUserClipPlanes() {
  DeviceState state;
  state.reset();
  state.renderStates[RS_CLIPPING] = 0u;
  state.renderStates[RS_CLIP_PLANE_ENABLE] = 0x3fu;
  state.clipPlanes[0] = {1.0f, 2.0f, 3.0f, 4.0f};

  const auto desc = makeDrawDescFromState(state, {});
  const auto uniforms = makeDrawUniformPayload(desc);
  const auto canonical = makeCanonicalDrawStateFromState(state, {});

  checkEq(desc.clipPlaneMask, 0u, "CLIPPING=false suppresses draw user clip planes");
  checkEq(uniforms.clipPlaneMask, 0u, "CLIPPING=false suppresses uniform user clip planes");
  checkEq(canonical.shaderLayout.clipPlaneMask, 0u,
          "CLIPPING=false removes clip-distance shader output");
  checkEq(canonical.hot.clipPlaneMask, 0u, "CLIPPING=false removes the hot clip-plane mask");
  checkEq(flatStateOr(canonical.hot.renderStates, RS_CLIPPING, 1u), 0u,
          "CLIPPING=false remains available to Metal raster state");
  for (const auto& plane : uniforms.clipPlanes) {
    checkEq(plane, ClipPlane{}, "CLIPPING=false clears every user clip-plane coefficient");
  }
}

void testConstantsAndShaderRefs() {
  DeviceState state;
  state.reset();

  state.vsConst.float4[7] = {1.25f, -2.5f, 3.75f, 4.5f};
  state.vsConst.float4[kMaxVertexConstants - 1] = {-10.0f, 11.0f, -12.0f, 13.0f};
  state.vsConst.int4[4] = {101, -202, 303, -404};
  state.vsConst.bools[3] = true;
  state.vsConst.bools[kMaxBoolConstants - 1] = true;

  state.psConst.float4[2] = {5.5f, 6.5f, 7.5f, 8.5f};
  state.psConst.float4[kMaxPixelConstants - 1] = {-1.0f, -2.0f, -3.0f, -4.0f};
  state.psConst.int4[5] = {-11, 22, -33, 44};
  state.psConst.bools[1] = true;
  state.psConst.bools[kMaxBoolConstants - 2] = true;

  state.vertexShader = makeBytecodeShader(0x1002003004005006ull, {0x01, 0x02, 0x03, 0x04});
  state.pixelShader = makeBytecodeShader(0x6005004003002001ull, {0xfe, 0xed, 0xfa, 0xce, 0x09});

  const DrawDesc desc = makeDrawDescFromState(state, {});

  checkEq(desc.vsConst, state.vsConst, "vertex shader constants copied");
  checkEq(desc.psConst, state.psConst, "pixel shader constants copied");
  checkEq(desc.vertexShader, state.vertexShader, "bytecode vertex shader ref copied");
  checkEq(desc.pixelShader, state.pixelShader, "bytecode pixel shader ref copied");
  checkEq(desc.vertexShader.kind, ShaderRef::Kind::Bytecode, "bytecode vertex shader preserved");
  checkEq(desc.pixelShader.kind, ShaderRef::Kind::Bytecode, "bytecode pixel shader preserved");

  const auto canonical = makeCanonicalDrawStateFromState(state, {});
  const auto uniforms = makeDrawUniformPayload(desc);
  checkEq(uniforms.vsConst, state.vsConst,
          "draw uniform payload preserves vertex shader constants");
  checkEq(uniforms.psConst, state.psConst, "draw uniform payload preserves pixel shader constants");
  checkEq(canonical.hot.vertexConstantsHash, canonical.hot.key.vertexConstantsHash,
          "hot vertex constant hash matches canonical key");
  checkEq(canonical.hot.pixelConstantsHash, canonical.hot.key.pixelConstantsHash,
          "hot pixel constant hash matches canonical key");
  checkEq(uniforms.vertexConstantsHash, canonical.hot.vertexConstantsHash,
          "draw uniform payload stores vertex constant component hash");
  checkEq(uniforms.pixelConstantsHash, canonical.hot.pixelConstantsHash,
          "draw uniform payload stores pixel constant component hash");
  check(uniforms.hash != 0, "draw uniform payload hash records shader constant payload");

  DeviceState changed = state;
  changed.vsConst.float4[7][0] = -99.0f;
  const DrawDesc changedDesc = makeDrawDescFromState(changed, {});
  const auto changedCanonical = makeCanonicalDrawStateFromState(changed, {});
  const auto changedUniforms = makeDrawUniformPayload(changedDesc);
  check(changedCanonical.hot.vertexConstantsHash != canonical.hot.vertexConstantsHash,
        "vertex constant value change affects canonical hot hash");
  check(changedUniforms.vertexConstantsHash != uniforms.vertexConstantsHash,
        "vertex constant value change affects payload component hash");
  checkNear(changedUniforms.vsConst.float4[7][0], -99.0f,
            "changed vertex constant value reaches uniform payload");
}

void testShaderConstantUsageAwareHashesIgnoreUnusedConstants() {
  DeviceState state;
  state.reset();

  state.vertexShader = makeBytecodeShader(0x7001002003004005ull, wordsToBytes({
                                                                     0xfffe0200u,
                                                                     makeInstructionToken(1u, 2u),
                                                                     makeRegisterToken(4u, 0u),
                                                                     makeRegisterToken(2u, 0u),
                                                                     0xffffu,
                                                                 }));
  state.pixelShader = makeBytecodeShader(0x5004003002001007ull, wordsToBytes({
                                                                    0xffff0200u,
                                                                    makeInstructionToken(1u, 2u),
                                                                    makeRegisterToken(8u, 0u),
                                                                    makeRegisterToken(2u, 0u),
                                                                    0xffffu,
                                                                }));

  state.vsConst.float4[0] = {1.0f, 2.0f, 3.0f, 4.0f};
  state.vsConst.float4[7] = {7.0f, 8.0f, 9.0f, 10.0f};
  state.psConst.float4[0] = {11.0f, 12.0f, 13.0f, 14.0f};
  state.psConst.float4[9] = {15.0f, 16.0f, 17.0f, 18.0f};

  const auto canonical = makeCanonicalDrawStateFromState(state, {});

  DeviceState unusedChanged = state;
  unusedChanged.vsConst.float4[7][2] = 99.0f;
  unusedChanged.psConst.float4[9][1] = -44.0f;
  const auto unusedCanonical = makeCanonicalDrawStateFromState(unusedChanged, {});
  checkEq(unusedCanonical.hot.vertexConstantsHash, canonical.hot.vertexConstantsHash,
          "unused VS constants do not affect usage-aware hot hash");
  checkEq(unusedCanonical.hot.pixelConstantsHash, canonical.hot.pixelConstantsHash,
          "unused PS constants do not affect usage-aware hot hash");

  DeviceState usedChanged = state;
  usedChanged.vsConst.float4[0][2] = 123.0f;
  usedChanged.psConst.float4[0][1] = -77.0f;
  const auto usedCanonical = makeCanonicalDrawStateFromState(usedChanged, {});
  check(usedCanonical.hot.vertexConstantsHash != canonical.hot.vertexConstantsHash,
        "used VS constants affect usage-aware hot hash");
  check(usedCanonical.hot.pixelConstantsHash != canonical.hot.pixelConstantsHash,
        "used PS constants affect usage-aware hot hash");
}

void testIndexedFloatConstantHashKeepsFullFloatButTrimsIntBoolTail() {
  DeviceState state;
  state.reset();

  state.vertexShader =
      makeBytecodeShader(0x7005004003002001ull, wordsToBytes({
                                                    0xfffe0300u,
                                                    makeInstructionToken(1u, 2u),
                                                    makeRegisterToken(0u, 0u),
                                                    makeRegisterToken(2u, 4u, true),
                                                    makeRegisterToken(3u, 0u),
                                                    makeInstructionToken(1u, 2u),
                                                    makeRegisterToken(0u, 1u),
                                                    makeRegisterToken(7u, 0u),
                                                    makeInstructionToken(1u, 2u),
                                                    makeRegisterToken(0u, 2u),
                                                    makeRegisterToken(14u, 0u),
                                                    0xffffu,
                                                }));

  state.vsConst.float4[0] = {1.0f, 2.0f, 3.0f, 4.0f};
  state.vsConst.float4[kMaxVertexConstants - 1] = {5.0f, 6.0f, 7.0f, 8.0f};
  state.vsConst.int4[0] = {1, 2, 3, 4};
  state.vsConst.int4[4] = {5, 6, 7, 8};
  state.vsConst.bools[0] = true;
  state.vsConst.bools[4] = true;

  const auto canonical = makeCanonicalDrawStateFromState(state, {});

  DeviceState tailChanged = state;
  tailChanged.vsConst.int4[4][0] = 99;
  tailChanged.vsConst.bools[4] = false;
  const auto tailChangedCanonical = makeCanonicalDrawStateFromState(tailChanged, {});
  checkEq(tailChangedCanonical.hot.vertexConstantsHash, canonical.hot.vertexConstantsHash,
          "indexed-float VS hash ignores unused int/bool tail");

  DeviceState floatChanged = state;
  floatChanged.vsConst.float4[kMaxVertexConstants - 1][0] = 99.0f;
  const auto floatChangedCanonical = makeCanonicalDrawStateFromState(floatChanged, {});
  check(floatChangedCanonical.hot.vertexConstantsHash != canonical.hot.vertexConstantsHash,
        "indexed-float VS hash keeps the full float constant array");

  DeviceState usedIntBoolChanged = state;
  usedIntBoolChanged.vsConst.int4[0][0] = 77;
  usedIntBoolChanged.vsConst.bools[0] = false;
  const auto usedIntBoolChangedCanonical = makeCanonicalDrawStateFromState(usedIntBoolChanged, {});
  check(usedIntBoolChangedCanonical.hot.vertexConstantsHash != canonical.hot.vertexConstantsHash,
        "indexed-float VS hash keeps used int/bool prefixes");
}

void testShaderLayoutCarriesConstantUsageMetadata() {
  DrawDesc desc{};
  desc.vertexShader = makeBytecodeShader(0x5151u, wordsToBytes({
                                                      0xfffe0300u,
                                                      makeInstructionToken(81u, 5u),
                                                      makeRegisterToken(2u, 0u),
                                                      0u,
                                                      0u,
                                                      0u,
                                                      0u,
                                                      makeInstructionToken(20u, 3u),
                                                      makeRegisterToken(4u, 0u),
                                                      makeRegisterToken(1u, 0u),
                                                      makeRegisterToken(2u, 4u),
                                                      makeInstructionToken(1u, 2u),
                                                      makeRegisterToken(0u, 0u),
                                                      makeRegisterToken(2u, 2u, true),
                                                      makeRegisterToken(3u, 0u),
                                                      0x0000ffffu,
                                                  }));
  desc.pixelShader = makeBytecodeShader(0x6262u, wordsToBytes({
                                                     0xffff0300u,
                                                     makeInstructionToken(48u, 5u),
                                                     makeRegisterToken(7u, 2u),
                                                     1u,
                                                     2u,
                                                     3u,
                                                     4u,
                                                     makeInstructionToken(47u, 2u),
                                                     makeRegisterToken(14u, 4u),
                                                     1u,
                                                     0x0000ffffu,
                                                 }));

  const auto layout = makeDrawShaderLayoutContext(desc);
  check(!layout.vertexConstantUsage.unknown,
        "VS bytecode scan publishes known constant usage metadata");
  checkEq(layout.vertexConstantUsage.floatCount, std::uint16_t{8},
          "VS matrix operand expands float usage through the matrix row span");
  check(layout.vertexConstantUsage.indexedFloat,
        "VS relative constant source marks indexed float usage");
  check(!layout.pixelConstantUsage.unknown,
        "PS bytecode scan publishes known constant usage metadata");
  checkEq(layout.pixelConstantUsage.intCount, std::uint16_t{3},
          "PS DEFI destination contributes integer constant metadata");
  checkEq(layout.pixelConstantUsage.boolCount, std::uint16_t{5},
          "PS DEFB destination contributes boolean constant metadata");

  DrawDesc fixedFunction{};
  const auto fixedLayout = makeDrawShaderLayoutContext(fixedFunction);
  check(!fixedLayout.vertexConstantUsage.unknown,
        "fixed-function VS has known-zero programmable constant usage");
  checkEq(fixedLayout.vertexConstantUsage.floatCount, std::uint16_t{0},
          "fixed-function VS reads no programmable float constants");
  check(!fixedLayout.vertexConstantUsage.indexedFloat,
        "fixed-function VS has no indexed programmable float access");
  check(!fixedLayout.pixelConstantUsage.unknown,
        "fixed-function PS has known-zero programmable constant usage");
  checkEq(fixedLayout.pixelConstantUsage.floatCount, std::uint16_t{0},
          "fixed-function PS reads no programmable float constants");
  check(!fixedLayout.pixelConstantUsage.indexedFloat,
        "fixed-function PS has no indexed programmable float access");
}

void testResourceBindingsAndAttachments() {
  DeviceState state;
  state.reset();

  const auto stream0 = makeBuffer(0x1010, 4096, UsageVertexBuffer);
  const auto stream3 = makeBuffer(0x3030, 8192, UsageVertexBuffer);
  const auto staleStream = makeBuffer(0x9999, 512, UsageVertexBuffer);
  const auto indexBuffer = makeBuffer(0x4040, 2048, UsageIndexBuffer);
  const auto texture0 = makeTexture(0x5050, Format::A8R8G8B8);
  const auto texture7 = makeTexture(0x5757, Format::DXT1);
  const auto vertexTexture0 = makeTexture(0x5810, Format::R32F);
  const auto texture15 = makeTexture(0x5f5f, Format::A16B16G16R16F);

  state.streamBuffers[0] = stream0;
  state.streamOffsets[0] = 12;
  state.streamStrides[0] = 32;
  state.streamBuffers[3] = stream3;
  state.streamOffsets[3] = 128;
  state.streamStrides[3] = 48;
  state.streamOffsets[5] = 256;
  state.streamStrides[5] = 64;
  state.indexBuffer = indexBuffer;

  state.vertexDecl.streams[0].buffer = staleStream;
  state.vertexDecl.streams[0].offset = 777;
  state.vertexDecl.streams[0].stride = 888;

  state.textures[0] = texture0;
  state.textures[kMaxTextureStages - 1] = texture7;
  state.textures[kVertexTextureSampler0] = vertexTexture0;
  state.textures[kMaxTextures - 1] = texture15;
  state.textureStageStates[0][TSS_COLOR_OP] = static_cast<u32>(TextureOp::SelectArg2);
  state.textureStageStates[kMaxTextureStages - 1][TSS_TEXTURE_TYPE] = 3;
  state.samplerStates[kVertexTextureSampler0][SAMP_MIN_FILTER] = 2;
  state.samplerStates[kVertexTextureSampler0][SAMP_ADDRESS_U] = 3;

  const auto rt0 = makeSurface(0x6000, Format::A8R8G8B8, MultiSampleType::None, true, false);
  const auto rt3 = makeSurface(0x6003, Format::A16B16G16R16F, MultiSampleType::Four, true, false);
  const auto depth = makeSurface(0x6d00, Format::D24S8, MultiSampleType::Two, false, true);
  const auto rtTexture = makeTexture(0x7000, Format::A8R8G8B8, 4, UsageTexture | UsageRenderTarget);
  const auto rtMip =
      std::make_shared<Surface>(std::shared_ptr<Device>{}, SurfaceHandle{0x6001}, rtTexture, 2);

  state.renderTargets[0] = {rt0->handle(), rt0->level(), rt0->multiSampleCount()};
  state.renderTargets[1] = {rtMip->handle(), rtMip->level(), rtMip->multiSampleCount()};
  state.renderTargets[3] = {rt3->handle(), rt3->level(), rt3->multiSampleCount()};
  state.depthStencil = {depth->handle(), depth->level(), depth->multiSampleCount()};

  const DrawCallArgs args{PrimitiveType::TriangleList, 4, 6, -2, 9, IndexType::UInt32};
  const DrawDesc desc = makeDrawDescFromState(state, args);

  checkEq(desc.indexBuffer, indexBuffer->handle(), "index buffer handle copied");
  checkEq(desc.indexType, IndexType::UInt32, "index type copied with index buffer");

  checkEq(desc.vertexDecl.streams[0].buffer, stream0, "stream 0 buffer copied from device streams");
  checkEq(desc.vertexDecl.streams[0].offset, 12u, "stream 0 offset copied");
  checkEq(desc.vertexDecl.streams[0].stride, 32u, "stream 0 stride copied");
  checkEq(desc.vertexDecl.streams[3].buffer, stream3, "stream 3 buffer copied");
  checkEq(desc.vertexDecl.streams[3].offset, 128u, "stream 3 offset copied");
  checkEq(desc.vertexDecl.streams[3].stride, 48u, "stream 3 stride copied");
  check(!desc.vertexDecl.streams[5].buffer, "null stream buffer preserved");
  checkEq(desc.vertexDecl.streams[5].offset, 256u, "null stream offset copied");
  checkEq(desc.vertexDecl.streams[5].stride, 64u, "null stream stride copied");

  checkEq(desc.textures[0].handle, texture0->handle(), "texture 0 handle copied");
  checkEq(desc.textures[kMaxTextureStages - 1].handle, texture7->handle(),
          "last fixed-function texture handle copied");
  checkEq(desc.textures[kVertexTextureSampler0].handle, vertexTexture0->handle(),
          "first vertex texture handle copied");
  checkEq(desc.textures[kMaxTextures - 1].handle, texture15->handle(),
          "extra sampler texture handle copied");
  checkEq(desc.textures[0].stageStates.at(TSS_COLOR_OP), static_cast<u32>(TextureOp::SelectArg2),
          "texture stage 0 states copied");
  checkEq(desc.textures[kMaxTextureStages - 1].stageStates.at(TSS_TEXTURE_TYPE), 3u,
          "last texture stage states copied");
  check(desc.textures[kVertexTextureSampler0].stageStates.empty(),
        "vertex texture sampler has no fixed-function texture-stage state");
  check(desc.textures[kMaxTextures - 1].stageStates.empty(), "non-stage texture states cleared");
  checkEq(desc.samplers[kVertexTextureSampler0].states.at(SAMP_MIN_FILTER), 2u,
          "first vertex sampler min filter copied");
  checkEq(desc.samplers[kVertexTextureSampler0].states.at(SAMP_ADDRESS_U), 3u,
          "first vertex sampler address mode copied");

  checkEq(desc.rts.color[0], state.renderTargets[0], "render target 0 attachment copied");
  checkEq(desc.rts.color[1], state.renderTargets[1],
          "texture-level render target attachment copied");
  checkEq(desc.rts.color[2], RenderTargetAttachment{},
          "unbound render target attachment remains empty");
  checkEq(desc.rts.color[3], state.renderTargets[3],
          "multisampled render target attachment copied");
  checkEq(desc.rts.depthStencil, state.depthStencil, "depth-stencil attachment copied");

  const auto canonical = makeCanonicalDrawStateFromState(state, args);
  checkEq(canonical.hot.textures[kVertexTextureSampler0], vertexTexture0->handle(),
          "canonical hot state preserves first vertex texture handle");
  check((canonical.hot.textureMask & (1u << kVertexTextureSampler0)) != 0,
        "canonical hot state marks first vertex texture slot");
  check((canonical.hot.key.textureMask & (1u << kVertexTextureSampler0)) != 0,
        "canonical key marks first vertex texture slot");
  checkEq(flatStateOr(canonical.hot.samplerStates[kVertexTextureSampler0], SAMP_ADDRESS_U, 0u), 3u,
          "canonical hot state stores first vertex sampler state");
  check((canonical.hot.key.samplerStateMask & (1u << kVertexTextureSampler0)) != 0,
        "canonical key marks first vertex sampler state");
  checkEq(canonical.hot.samplerStates[kVertexTextureSampler0].hash,
          canonical.hot.key.samplerStateHashes[kVertexTextureSampler0],
          "first vertex sampler hash is part of the canonical key");
  checkEq(canonical.hot.indexBuffer, indexBuffer->handle(),
          "canonical hot state preserves index buffer handle");
  checkEq(canonical.hot.colorAttachments[0], state.renderTargets[0],
          "canonical hot state preserves RT0 attachment");
  checkEq(canonical.hot.colorAttachments[1], state.renderTargets[1],
          "canonical hot state preserves mip-level RT attachment");
  checkEq(canonical.hot.colorAttachments[3], state.renderTargets[3],
          "canonical hot state preserves multisample RT attachment");
  checkEq(canonical.hot.depthStencil, state.depthStencil,
          "canonical hot state preserves depth-stencil attachment");
  checkEq(canonical.hot.renderTargetMask, (1u << 0) | (1u << 1) | (1u << 3),
          "canonical hot state records sparse render-target mask");
  checkEq(canonical.hot.key.colorAttachments[1].level, 2u,
          "canonical key keeps render-target mip level");
  checkEq(canonical.hot.key.colorAttachments[3].sampleCount, 4u,
          "canonical key keeps render-target sample count");
  checkEq(canonical.hot.key.depthStencil.sampleCount, 2u,
          "canonical key keeps depth-stencil sample count");
}

void testVertexDeclFvfAndStreamBindings() {
  DeviceState state;
  state.reset();

  const auto stream2 = makeBuffer(0x2222, 1024, UsageVertexBuffer);
  const auto stream4 = makeBuffer(0x4444, 1024, UsageVertexBuffer);

  state.fvf = 0x11223344u;
  state.vertexDecl.fvf = state.fvf;
  state.vertexDecl.elements = {
      VertexElement{0, 0, 2, 0, 0, 0},
      VertexElement{2, 12, 3, 0, 5, 1},
      VertexElement{4, 24, 4, 1, 3, 0},
  };
  state.streamBuffers[2] = stream2;
  state.streamOffsets[2] = 20;
  state.streamStrides[2] = 28;
  state.streamBuffers[4] = stream4;
  state.streamOffsets[4] = 40;
  state.streamStrides[4] = 56;

  const DrawDesc desc = makeDrawDescFromState(state, {});

  checkEq(desc.vertexDecl.fvf, 0x11223344u, "FVF copied through vertex declaration snapshot");
  checkEq(desc.vertexDecl.elements, state.vertexDecl.elements,
          "vertex declaration elements copied");
  checkEq(desc.vertexDecl.streams[2].buffer, stream2, "decl stream 2 binding copied");
  checkEq(desc.vertexDecl.streams[2].offset, 20u, "decl stream 2 offset copied");
  checkEq(desc.vertexDecl.streams[2].stride, 28u, "decl stream 2 stride copied");
  checkEq(desc.vertexDecl.streams[4].buffer, stream4, "decl stream 4 binding copied");
  checkEq(desc.vertexDecl.streams[4].offset, 40u, "decl stream 4 offset copied");
  checkEq(desc.vertexDecl.streams[4].stride, 56u, "decl stream 4 stride copied");

  const auto canonical = makeCanonicalDrawStateFromState(state, {});
  checkEq(canonical.shaderLayout.vertexDecl.elements, state.vertexDecl.elements,
          "canonical shader layout preserves sparse vertex declaration elements");
  checkEq(canonical.hot.key.vertexElementCount, 3u,
          "canonical key records vertex declaration element count");
  checkEq(canonical.hot.key.fvf, 0x11223344u, "canonical key records FVF value");
  check(canonical.hot.key.vertexDeclHash != 0, "canonical key records vertex declaration hash");
  checkEq(canonical.hot.streamMask, (1u << 2) | (1u << 4),
          "canonical hot state records sparse stream mask");
  checkEq(canonical.hot.streamBuffers[2], stream2->handle(),
          "canonical hot state preserves stream 2 handle");
  checkEq(canonical.hot.streamOffsets[4], 40u, "canonical hot state preserves stream 4 offset");
  checkEq(canonical.hot.streamStrides[4], 56u, "canonical hot state preserves stream 4 stride");
}

void testTextureStageArgumentCanonicalValues() {
  DeviceState state;
  state.reset();

  constexpr u32 kD3DTA_CURRENT = 1u;
  constexpr u32 kD3DTA_TEXTURE = 2u;
  constexpr u32 kD3DTA_TEMP = 5u;
  constexpr u32 kD3DTA_CONSTANT = 6u;
  constexpr u32 kD3DTA_COMPLEMENT = 0x10u;
  constexpr u32 kD3DTA_ALPHAREPLICATE = 0x20u;
  constexpr u32 kD3DTSS_TCI_CAMERASPACENORMAL = 0x00010000u;

  const u32 colorArg1 = kD3DTA_TEXTURE | kD3DTA_COMPLEMENT;
  const u32 colorArg2 = kD3DTA_CURRENT | kD3DTA_ALPHAREPLICATE;
  const u32 alphaArg1 = kD3DTA_CONSTANT | kD3DTA_ALPHAREPLICATE;
  const u32 alphaArg2 = kD3DTA_TEMP | kD3DTA_COMPLEMENT | kD3DTA_ALPHAREPLICATE;
  const u32 texcoordIndex = kD3DTSS_TCI_CAMERASPACENORMAL | 2u;

  state.textureStageStates[1][TSS_COLOR_OP] = static_cast<u32>(TextureOp::Modulate4x);
  state.textureStageStates[1][TSS_COLOR_ARG1] = colorArg1;
  state.textureStageStates[1][TSS_COLOR_ARG2] = colorArg2;
  state.textureStageStates[1][TSS_ALPHA_OP] = static_cast<u32>(TextureOp::SelectArg2);
  state.textureStageStates[1][TSS_ALPHA_ARG1] = alphaArg1;
  state.textureStageStates[1][TSS_ALPHA_ARG2] = alphaArg2;
  state.textureStageStates[1][TSS_RESULT_ARG] = kD3DTA_TEMP;
  state.textureStageStates[1][TSS_TEXCOORD_INDEX] = texcoordIndex;
  state.textureStageStates[1][TSS_CONSTANT] = 0x80402010u;
  state.textureStageStates[1][TSS_TEXTURE_TYPE] = static_cast<u32>(TextureType::Cube);

  const DrawDesc desc = makeDrawDescFromState(state, {});
  const auto canonical = makeCanonicalDrawStateFromState(state, {});
  const auto& stage = canonical.shaderLayout.pixelShader.pixelKey->stages[1];

  checkEq(desc.textures[1].stageStates.at(TSS_COLOR_ARG1), colorArg1,
          "draw desc preserves D3DTA color arg1 modifier bits");
  checkEq(flatStateOr(canonical.hot.textureStageStates[1], TSS_COLOR_ARG1, 0u), colorArg1,
          "canonical hot state preserves D3DTA color arg1");
  checkEq(flatStateOr(canonical.hot.textureStageStates[1], TSS_COLOR_ARG2, 0u), colorArg2,
          "canonical hot state preserves D3DTA color arg2");
  checkEq(flatStateOr(canonical.hot.textureStageStates[1], TSS_ALPHA_ARG2, 0u), alphaArg2,
          "canonical hot state preserves D3DTA alpha arg2");
  checkEq(flatStateOr(canonical.hot.textureStageStates[1], TSS_RESULT_ARG, 0u), kD3DTA_TEMP,
          "canonical hot state preserves TSS result arg");
  checkEq(flatStateOr(canonical.hot.textureStageStates[1], TSS_TEXCOORD_INDEX, 0u), texcoordIndex,
          "canonical hot state preserves TCI texcoord bits");
  checkEq(flatStateOr(canonical.hot.textureStageStates[1], TSS_CONSTANT, 0u), 0x80402010u,
          "canonical hot state preserves D3DTSS_CONSTANT");
  checkEq(flatStateOr(canonical.hot.textureStageStates[1], TSS_TEXTURE_TYPE, 0u),
          static_cast<u32>(TextureType::Cube),
          "canonical hot state keeps internal texture type separate from D3DTSS_CONSTANT");
  checkEq(stage.colorOp, static_cast<u32>(TextureOp::Modulate4x),
          "FFP pixel key preserves stage color op");
  checkEq(stage.colorArg1, colorArg1, "FFP pixel key preserves D3DTA color arg1");
  checkEq(stage.colorArg2, colorArg2, "FFP pixel key preserves D3DTA color arg2");
  checkEq(stage.alphaArg1, alphaArg1, "FFP pixel key preserves D3DTA alpha arg1");
  checkEq(stage.alphaArg2, alphaArg2, "FFP pixel key preserves D3DTA alpha arg2");
  checkEq(stage.resultArg, kD3DTA_TEMP, "FFP pixel key preserves result arg");
  checkEq(stage.texType, static_cast<u32>(TextureType::Cube),
          "FFP pixel key preserves texture type");
  checkEq(stage.texCoordIndex, texcoordIndex, "FFP pixel key preserves full texcoord index value");
}

void testRenderStateFlatPayloadPreservesBackendKeysWhenOverflowing() {
  DeviceState state;
  state.reset();

  for (u32 key = 0; key < kMaxStateSlots && state.renderStates.size() <= kMaxFlatRenderStates + 16u;
       ++key) {
    if (!state.renderStates.contains(key)) {
      state.renderStates[key] = 0x90000000u | key;
    }
  }

  state.renderStates[RS_SEPARATE_ALPHA_BLEND_ENABLE] = 1u;
  state.renderStates[RS_SRC_BLEND_ALPHA] = static_cast<u32>(BlendFactor::BlendFactor);
  state.renderStates[RS_DEST_BLEND_ALPHA] = static_cast<u32>(BlendFactor::InvBlendFactor);
  state.renderStates[RS_BLEND_OP_ALPHA] = static_cast<u32>(BlendOp::Max);
  state.renderStates[RS_COLOR_WRITE_ENABLE3] = 0x9u;
  state.renderStates[RS_STENCIL_CCW_ZFAIL] = static_cast<u32>(StencilOp::Invert);
  state.renderStates[RS_DEPTH_BIAS] = std::bit_cast<u32>(0.125f);
  state.renderStates[RS_SLOPE_SCALE_DEPTH_BIAS] = std::bit_cast<u32>(2.0f);
  state.renderStates[RS_ADAPTIVETESS_Y] = kFourCcAtoc;
  state.renderStates[RS_POINT_SPRITE_ENABLE] = 1u;

  check(state.renderStates.size() > kMaxFlatRenderStates,
        "render-state test setup must overflow the compact flat payload");

  const DrawDesc desc = makeDrawDescFromState(state, {});
  const auto expectedKey = makeFlatDrawStateKey(desc);
  const auto fixtureCanonical = makeCanonicalDrawStateForTest(desc);
  const auto directCanonical = makeCanonicalDrawStateFromState(state, {});

  check(fixtureCanonical.hot.renderStates.overflow,
        "fixture canonical render-state payload marks compact overflow");
  check(directCanonical.hot.renderStates.overflow,
        "direct canonical render-state payload marks compact overflow");
  checkEq(directCanonical.hot.renderStates.count, kMaxFlatRenderStates,
          "direct canonical render-state payload is capped");
  checkEq(fixtureCanonical.hot.renderStates.hash, expectedKey.renderStateHash,
          "fixture compact payload keeps the full render-state hash");
  checkEq(directCanonical.hot.renderStates.hash, expectedKey.renderStateHash,
          "direct compact payload keeps the full render-state hash");

  checkFlatStateValue(directCanonical.hot.renderStates, RS_SEPARATE_ALPHA_BLEND_ENABLE, 1u,
                      "compact payload preserves separate alpha blend enable");
  checkFlatStateValue(directCanonical.hot.renderStates, RS_SRC_BLEND_ALPHA,
                      static_cast<u32>(BlendFactor::BlendFactor),
                      "compact payload preserves source alpha blend factor");
  checkFlatStateValue(directCanonical.hot.renderStates, RS_DEST_BLEND_ALPHA,
                      static_cast<u32>(BlendFactor::InvBlendFactor),
                      "compact payload preserves destination alpha blend factor");
  checkFlatStateValue(directCanonical.hot.renderStates, RS_BLEND_OP_ALPHA,
                      static_cast<u32>(BlendOp::Max), "compact payload preserves alpha blend op");
  checkFlatStateValue(directCanonical.hot.renderStates, RS_COLOR_WRITE_ENABLE3, 0x9u,
                      "compact payload preserves high color-write mask");
  checkFlatStateValue(directCanonical.hot.renderStates, RS_STENCIL_CCW_ZFAIL,
                      static_cast<u32>(StencilOp::Invert),
                      "compact payload preserves back-face stencil zfail");
  checkFlatStateValue(directCanonical.hot.renderStates, RS_DEPTH_BIAS, std::bit_cast<u32>(0.125f),
                      "compact payload preserves depth bias");
  checkFlatStateValue(directCanonical.hot.renderStates, RS_SLOPE_SCALE_DEPTH_BIAS,
                      std::bit_cast<u32>(2.0f), "compact payload preserves slope-scale depth bias");
  checkFlatStateValue(directCanonical.hot.renderStates, RS_ADAPTIVETESS_Y, kFourCcAtoc,
                      "compact payload preserves ATOC render-state hack");
  checkFlatStateValue(directCanonical.hot.renderStates, RS_POINT_SPRITE_ENABLE, 1u,
                      "compact payload preserves point sprite enable");
}

void testFittingFlatStateConstructionEquivalence() {
  // R-BACK-2.15.3: all subsets of sparse keys, including word boundaries and
  // high priority keys. Reproduce the old duplicate-search/sort algorithm as
  // an independent reference; priority order cannot affect a fitting set.
  constexpr std::array<u32, 10> keys{
      0u, RS_Z_ENABLE, 63u, 64u, 127u, 128u, RS_SEPARATE_ALPHA_BLEND_ENABLE, 223u, 254u, 255u};
  auto checkTable = [&](const RenderStateTable& table) {
    FlatRenderStateSet expected{};
    expected.hash =
        ((1469598103934665603ull ^ table.size()) * 1099511628211ull ^ table.rollingHash) *
        1099511628211ull;
    auto append = [&](u32 key) {
      for (u32 i = 0; i < expected.count; ++i)
        if (expected.entries[i].state == key) return;
      if (expected.count < kMaxFlatRenderStates && table.contains(key))
        expected.entries[expected.count++] = {key, table.at(key)};
    };
    for (auto i = keys.rbegin(); i != keys.rend(); ++i)
      append(*i);
    for (const auto& entry : table)
      append(entry.first);
    std::sort(expected.entries.begin(), expected.entries.begin() + expected.count,
              [](const auto& a, const auto& b) { return a.state < b.state; });
    DrawDesc desc{};
    desc.rs.values = table;
    const auto actual = makeFlatDrawStateRecord(desc).renderStates;
    checkEq(actual, expected,
            "fitting flat construction preserves exact sorted entries/hash/zero tail");
  };
  for (u32 mask = 0; mask < (1u << keys.size()); ++mask) {
    RenderStateTable table;
    for (std::size_t i = keys.size(); i-- > 0;)
      if (mask & (1u << i)) table.set(keys[i], 0x12340000u + keys[i]);
    checkTable(table);
    // Redundant writes and erase/reinsert must not introduce duplicate keys.
    for (const auto key : keys) {
      if (!table.contains(key)) continue;
      const auto value = table.at(key);
      table.erase(key);
      table.set(key, value);
      table.set(key, value);
    }
    checkTable(table);
  }
  RenderStateTable boundary;
  for (u32 count = 0; count <= kMaxFlatRenderStates; ++count) {
    checkTable(boundary);
    boundary.set(255u - count, count);
  }
  // Cross the fast-path boundary, then return to the exact-fit side.
  DrawDesc desc{};
  desc.rs.values = boundary;
  check(makeFlatDrawStateRecord(desc).renderStates.overflow,
        "129 states still take priority-preserving overflow selection");
  boundary.erase(255u - kMaxFlatRenderStates);
  checkTable(boundary);

  constexpr std::array<u32, 8> categoryKeys{0u, 1u, 2u, 3u, 4u, 7u, 14u, 15u};
  for (u32 mask = 0; mask < (1u << categoryKeys.size()); ++mask) {
    DrawDesc desc{};
    for (std::size_t i = categoryKeys.size(); i-- > 0;) {
      if (!(mask & (1u << i))) continue;
      desc.samplers[0].states.set(categoryKeys[i], mask + categoryKeys[i]);
      desc.textures[0].stageStates.set(categoryKeys[i], mask + categoryKeys[i]);
    }
    const auto record = makeFlatDrawStateRecord(desc);
    const auto checkCategory = [&](const auto& table, const auto& flat) {
      checkEq(flat.count, static_cast<u32>(table.size()), "flat category count");
      check(!flat.overflow, "fitting category does not overflow");
      u32 index = 0;
      for (const auto& entry : table)
        checkEq(flat.entries[index++], FlatStateEntry{entry.first, entry.second},
                "ordered category needs no second sort");
      for (; index < flat.entries.size(); ++index)
        checkEq(flat.entries[index], FlatStateEntry{}, "flat category zero tail");
    };
    checkCategory(desc.samplers[0].states, record.samplerStates[0]);
    checkCategory(desc.textures[0].stageStates, record.textureStageStates[0]);
  }
}

void testSnapshotMatrixLocalReuseExact() {
  const auto bits = [](const Matrix4x4& matrix) {
    return std::bit_cast<std::array<u32, 16>>(matrix);
  };
  const auto multiply = [](const Matrix4x4& a, const Matrix4x4& b) {
    Matrix4x4 value{};
    for (u32 row = 0; row < 4; ++row)
      for (u32 column = 0; column < 4; ++column)
        for (u32 k = 0; k < 4; ++k)
          value.m[row * 4 + column] += a.m[row * 4 + k] * b.m[k * 4 + column];
    return value;
  };
  std::array<Matrix4x4, 6> matrices{};
  matrices[0] = identityMatrixForTest();
  matrices[1] = {};  // singular inverse retains identity normal fallback
  matrices[2] = identityMatrixForTest();
  matrices[2].m[0] = 2.0f;
  matrices[2].m[5] = -4.0f;
  matrices[2].m[10] = 0.5f;
  matrices[3] = taggedMatrix(0.125f);
  matrices[4] = identityMatrixForTest();
  matrices[4].m[1] = 0.375f;
  matrices[4].m[12] = -3.25f;
  matrices[5] = identityMatrixForTest();
  matrices[5].m[3] = 0.75f;
  matrices[5].m[11] = -0.125f;
  for (const auto& world : matrices)
    for (const auto& view : matrices)
      for (const auto& projection : matrices) {
        DeviceState state;
        state.reset();
        state.transforms[XFORM_WORLD_BASE] = world;
        state.transforms[XFORM_VIEW] = view;
        state.transforms[XFORM_PROJECTION] = projection;
        const auto desc = makeDrawDescFromState(state, {});
        const auto wv = multiply(world, view);
        const auto wvp = multiply(wv, projection);
        checkEq(bits(desc.ffpWorldView), bits(wv), "WORLD0 VIEW remains bit-exact");
        checkEq(bits(desc.worldViewProj), bits(wvp), "WVP association remains bit-exact");
        checkEq(bits(desc.ffpWorldView), bits(desc.ffpBlendWorldView[0]),
                "scalar WORLD0 view equals blend slot zero");
        checkEq(bits(desc.worldViewProj), bits(desc.ffpBlendWorldViewProj[0]),
                "scalar WVP equals blend slot zero");
        checkEq(bits(desc.ffpNormalMatrix), bits(desc.ffpBlendNormalMatrix[0]),
                "scalar normal equals blend slot zero");
        if (&world == &matrices[1] || &view == &matrices[1])
          checkEq(bits(desc.ffpNormalMatrix), bits(identityMatrixForTest()),
                  "singular normal retains identity fallback");
        checkEq(bits(desc.ffpBlendWorldView[1]), bits(multiply(matrices[0], view)),
                "unset blend world retains identity behavior");
      }
}

void testSamplerAndTextureStageDirtyHashPayloadBoundaries() {
  DeviceState state;
  state.reset();

  auto& stage2 = state.textureStageStates[2];
  stage2.clearDirty();
  const u64 initialStageHash = stage2.rollingHash;
  stage2.set(TSS_COLOR_OP, stage2.at(TSS_COLOR_OP));
  checkEq(stage2.rollingHash, initialStageHash, "redundant texture-stage set keeps rolling hash");
  check(!stateTableDirty(stage2, TSS_COLOR_OP), "redundant texture-stage set does not mark dirty");
  stage2.set(TSS_COLOR_OP, static_cast<u32>(TextureOp::AddSigned2x));
  stage2.set(TSS_ALPHA_ARG2, 0x21u);
  stage2.set(TSS_TEXCOORD_INDEX, 0x00010002u);
  check(stateTableDirty(stage2, TSS_COLOR_OP), "changed texture-stage op marks dirty");
  check(stateTableDirty(stage2, TSS_ALPHA_ARG2), "changed texture-stage arg marks dirty");

  auto& sampler3 = state.samplerStates[3];
  sampler3.clearDirty();
  const u64 initialSamplerHash = sampler3.rollingHash;
  sampler3.set(SAMP_ADDRESS_U, sampler3.at(SAMP_ADDRESS_U));
  checkEq(sampler3.rollingHash, initialSamplerHash, "redundant sampler set keeps rolling hash");
  check(!stateTableDirty(sampler3, SAMP_ADDRESS_U), "redundant sampler set does not mark dirty");
  sampler3.set(SAMP_ADDRESS_U, 3u);
  sampler3.set(SAMP_MAX_ANISOTROPY, 16u);
  sampler3.set(SAMP_SRGB_TEXTURE, 1u);
  check(stateTableDirty(sampler3, SAMP_ADDRESS_U), "changed sampler address mode marks dirty");
  check(stateTableDirty(sampler3, SAMP_MAX_ANISOTROPY), "changed sampler anisotropy marks dirty");

  const DrawDesc desc = makeDrawDescFromState(state, {});
  const auto canonical = makeCanonicalDrawStateFromState(state, {});
  const auto expectedKey = makeFlatDrawStateKey(desc);

  checkEq(canonical.hot.textureStageStates[2].hash, expectedKey.textureStageStateHashes[2],
          "hot TSS payload hash matches flat key slot");
  checkEq(canonical.hot.samplerStates[3].hash, expectedKey.samplerStateHashes[3],
          "hot sampler payload hash matches flat key slot");
  checkFlatStateValue(canonical.hot.textureStageStates[2], TSS_COLOR_OP,
                      static_cast<u32>(TextureOp::AddSigned2x),
                      "hot TSS payload preserves color op");
  checkFlatStateValue(canonical.hot.textureStageStates[2], TSS_TEXCOORD_INDEX, 0x00010002u,
                      "hot TSS payload preserves generated texcoord selector");
  checkFlatStateValue(canonical.hot.samplerStates[3], SAMP_MAX_ANISOTROPY, 16u,
                      "hot sampler payload preserves anisotropy");
  checkFlatStateValue(canonical.hot.samplerStates[3], SAMP_SRGB_TEXTURE, 1u,
                      "hot sampler payload preserves sRGB sampling bit");
  check((canonical.hot.key.samplerStateMask & (1u << 3u)) != 0,
        "sampler dirty payload contributes to sampler-state mask");
  checkEq(canonical.debug.samplerStateMask, canonical.hot.key.samplerStateMask,
          "debug snapshot carries sampler-state mask");

  DrawRunDesc run{};
  run.state = canonical;
  DrawParam param{};
  param.primitiveCount = 1u;
  check(drawRunAppend(run, param), "sampler/TSS draw-run param appends");
  check(drawRunValidate(run), "sampler/TSS draw-run validates");
  checkEq(run.state.hot.textureStageStates[2].hash, canonical.hot.textureStageStates[2].hash,
          "draw-run keeps TSS hash");
  checkEq(run.state.hot.samplerStates[3].hash, canonical.hot.samplerStates[3].hash,
          "draw-run keeps sampler hash");

  DeviceState changedStage = state;
  changedStage.textureStageStates[2].set(TSS_ALPHA_ARG2, 0x20u);
  const auto changedStageKey = makeCanonicalDrawStateFromState(changedStage, {}).hot.key;
  check(changedStageKey.textureStageStateHashes[2] != canonical.hot.key.textureStageStateHashes[2],
        "texture-stage payload change alters only its keyed slot");

  DeviceState changedSampler = state;
  changedSampler.samplerStates[3].set(SAMP_MAX_ANISOTROPY, 8u);
  const auto changedSamplerKey = makeCanonicalDrawStateFromState(changedSampler, {}).hot.key;
  check(changedSamplerKey.samplerStateHashes[3] != canonical.hot.key.samplerStateHashes[3],
        "sampler payload change alters only its keyed slot");
}

void testVertexDeclSnapshotSurvivesLaterStateMutation() {
  DeviceState state;
  state.reset();

  const auto stream0 = makeBuffer(0x1200, 4096, UsageVertexBuffer);
  const auto stream1 = makeBuffer(0x1210, 4096, UsageVertexBuffer);

  state.fvf = 0x44556677u;
  state.vertexDecl.fvf = state.fvf;
  state.vertexDecl.elements = {
      VertexElement{0, 0, 2, 0, 0, 0},
      VertexElement{0, 12, 4, 0, 10, 0},
      VertexElement{1, 0, 3, 0, 5, 0},
  };
  state.streamBuffers[0] = stream0;
  state.streamOffsets[0] = 32u;
  state.streamStrides[0] = 24u;
  state.streamBuffers[1] = stream1;
  state.streamOffsets[1] = 96u;
  state.streamStrides[1] = 16u;

  const DrawDesc desc = makeDrawDescFromState(state, {});
  const auto canonical = makeCanonicalDrawStateForTest(desc);

  state.fvf = 0u;
  state.vertexDecl.fvf = 0u;
  state.vertexDecl.elements.clear();
  state.streamBuffers[0].reset();
  state.streamOffsets[0] = 0u;
  state.streamStrides[0] = 0u;
  state.streamBuffers[1].reset();
  state.streamOffsets[1] = 0u;
  state.streamStrides[1] = 0u;

  checkEq(desc.vertexDecl.fvf, 0x44556677u, "draw desc keeps vertex decl FVF snapshot");
  checkEq(desc.vertexDecl.elements.size(), std::size_t{3},
          "draw desc keeps vertex declaration element snapshot");
  checkEq(desc.vertexDecl.streams[0].buffer, stream0, "draw desc keeps stream 0 buffer snapshot");
  checkEq(desc.vertexDecl.streams[0].offset, 32u, "draw desc keeps stream 0 offset snapshot");
  checkEq(desc.vertexDecl.streams[0].stride, 24u, "draw desc keeps stream 0 stride snapshot");
  checkEq(desc.vertexDecl.streams[1].buffer, stream1, "draw desc keeps stream 1 buffer snapshot");
  checkEq(desc.vertexDecl.streams[1].offset, 96u, "draw desc keeps stream 1 offset snapshot");
  checkEq(desc.vertexDecl.streams[1].stride, 16u, "draw desc keeps stream 1 stride snapshot");
  checkEq(canonical.shaderLayout.vertexDecl, desc.vertexDecl,
          "canonical shader layout owns the same immutable vertex decl snapshot");
  checkEq(canonical.hot.streamBuffers[0], stream0->handle(),
          "canonical hot state keeps stream 0 handle snapshot");
  checkEq(canonical.hot.streamOffsets[0], 32u,
          "canonical hot state keeps stream 0 offset snapshot");
  checkEq(canonical.hot.streamStrides[0], 24u,
          "canonical hot state keeps stream 0 stride snapshot");
}

void testIndexedDrawRunPolicyDataContract() {
  DeviceState state;
  state.reset();

  const auto stream0 = makeBuffer(0x9100, 4096, UsageVertexBuffer);
  const auto indexBuffer = makeBuffer(0x9200, 2048, UsageIndexBuffer);
  state.streamBuffers[0] = stream0;
  state.streamOffsets[0] = 44u;
  state.streamStrides[0] = 28u;
  state.indexBuffer = indexBuffer;
  state.vertexDecl.elements = {
      VertexElement{0, 0, 2, 0, 0, 0},
      VertexElement{0, 12, 4, 0, 10, 0},
      VertexElement{0, 16, 3, 0, 5, 0},
  };

  const DrawCallArgs args{PrimitiveType::TriangleList, 7u, 123u, -5, 11u, IndexType::UInt16};
  const DrawDesc desc = makeDrawDescFromState(state, args);
  DrawParam param = makeDrawParamForTest(desc);
  DrawRunDesc run{};
  run.state = makeCanonicalDrawStateForTest(desc);

  check(drawRunAppend(run, param), "indexed draw-run param appends");
  check(drawRunValidate(run), "indexed draw-run validates");

  const auto view = drawRunView(run);
  checkEq(view.draws.size(), std::size_t{1}, "indexed draw-run exposes one param");
  check(view.draws[0].indexed, "indexed draw-run keeps the direct-indexed policy bit");
  checkEq(view.draws[0].primitiveCount, 7u, "indexed draw-run keeps primitive count");
  checkEq(view.draws[0].startVertex, 123u,
          "indexed draw-run keeps D3D start vertex for debug/direct callers");
  checkEq(view.draws[0].baseVertexIndex, -5,
          "indexed draw-run keeps base vertex for direct and expanded policies");
  checkEq(view.draws[0].startIndex, 11u,
          "indexed draw-run keeps start index for direct and expanded policies");
  checkEq(view.draws[0].indexType, IndexType::UInt16, "indexed draw-run keeps index type");
  check(view.draws[0].userVertexRange.empty(), "bound indexed draw-run has no UP vertex payload");
  check(view.draws[0].userIndexRange.empty(), "bound indexed draw-run has no UP index payload");
  checkEq(run.state.hot.indexBuffer, indexBuffer->handle(),
          "direct indexed policy keeps the bound index buffer in hot state");
  checkEq(run.state.hot.streamBuffers[0], stream0->handle(),
          "expanded indexed policy keeps source stream buffer in hot state");
  checkEq(run.state.hot.streamOffsets[0], 44u, "expanded indexed policy keeps stream byte offset");
  checkEq(run.state.hot.streamStrides[0], 28u, "expanded indexed policy keeps stream stride");
  checkEq(run.state.shaderLayout.vertexDecl.elements, desc.vertexDecl.elements,
          "expanded indexed policy keeps vertex declaration layout");

  DrawDesc upDesc = desc;
  upDesc.indexBuffer = {};
  upDesc.vertexDecl.streams[0].buffer.reset();
  upDesc.vertexDecl.streams[0].offset = 0u;
  upDesc.vertexDecl.streams[0].stride = 28u;
  upDesc.userVertexData = {0x10, 0x11, 0x12, 0x13, 0x14};
  upDesc.userIndexData = {0x02, 0x00, 0x01, 0x00};
  DrawParam upParam = makeDrawParamForTest(upDesc);
  DrawRunDesc upRun{};
  upRun.state = makeCanonicalDrawStateForTest(upDesc);
  const DrawParamPayloadView upPayload{
      .userVertexData =
          std::span<const u8>(upDesc.userVertexData.data(), upDesc.userVertexData.size()),
      .userIndexData =
          std::span<const u8>(upDesc.userIndexData.data(), upDesc.userIndexData.size()),
  };
  check(drawRunAppend(upRun, upParam, upPayload), "indexed UP draw-run param appends");
  check(drawRunValidate(upRun), "indexed UP draw-run validates");

  const auto upView = drawRunView(upRun);
  check(upView.draws[0].indexed, "indexed UP draw-run keeps indexed policy bit");
  checkEq(upView.draws[0].baseVertexIndex, -5, "indexed UP draw-run keeps base vertex");
  checkEq(upView.draws[0].startIndex, 11u, "indexed UP draw-run keeps start index");
  checkEq(upRun.state.hot.indexBuffer, Handle{},
          "indexed UP draw-run does not depend on bound index buffer");
  checkEq(upRun.state.hot.streamBuffers[0], Handle{},
          "indexed UP draw-run does not depend on bound stream buffer");
  checkEq(upRun.state.hot.streamOffsets[0], 0u,
          "indexed UP draw-run uses record-local vertex data from zero");
  checkEq(upRun.state.hot.streamStrides[0], 28u, "indexed UP draw-run keeps caller stride");
  checkEq(upView.draws[0].userVertexRange.size, static_cast<u32>(upDesc.userVertexData.size()),
          "indexed UP draw-run stores vertex payload range");
  checkEq(upView.draws[0].userIndexRange.size, static_cast<u32>(upDesc.userIndexData.size()),
          "indexed UP draw-run stores index payload range");
  checkEq(drawRunPayloadSize(upRun), upDesc.userVertexData.size() + upDesc.userIndexData.size(),
          "indexed UP draw-run packs both payloads");
}

// R-FORMAT-11 — RESZ MSAA depth-resolve trigger. The sentinel write
// SetRenderState(D3DRS_POINTSIZE=154, 0x7FA05000) is a *command*, not a
// point size. This pins the pure classification transform that the PE
// recorder consults so the sentinel is recognised and any other
// D3DRS_POINTSIZE value keeps its ordinary point-size meaning.
void testReszDepthResolveSentinelClassification() {
  // (a) The exact sentinel on RS_POINTSIZE is recognised as the resolve
  // trigger.
  check(isReszDepthResolveSentinel(RS_POINTSIZE, kReszDepthResolveSentinel),
        "RESZ sentinel on RS_POINTSIZE must be recognised as resolve trigger");
  checkEq(kReszDepthResolveSentinel, 0x7FA05000u, "RESZ sentinel value must be exactly 0x7FA05000");
  checkEq(RS_POINTSIZE, 154u, "D3DRS_POINTSIZE must be code 154");

  // (b) An ordinary point size on RS_POINTSIZE is NOT the resolve trigger
  // and keeps its point-size meaning. Probe a float-bit-pattern point size
  // (1.0f) and a couple of near-miss integer values.
  const u32 pointSizeOneBits = std::bit_cast<u32>(1.0f);
  check(!isReszDepthResolveSentinel(RS_POINTSIZE, pointSizeOneBits),
        "ordinary point size (1.0f bits) must not be the RESZ sentinel");
  check(!isReszDepthResolveSentinel(RS_POINTSIZE, 0u),
        "zero point size must not be the RESZ sentinel");
  check(!isReszDepthResolveSentinel(RS_POINTSIZE, 0x7FA05000u - 1u),
        "near-miss value below the sentinel must not trigger");
  check(!isReszDepthResolveSentinel(RS_POINTSIZE, 0x7FA05000u + 1u),
        "near-miss value above the sentinel must not trigger");

  // (c) The sentinel VALUE written to a DIFFERENT render state is NOT the
  // resolve trigger — only RS_POINTSIZE carries the RESZ contract.
  check(!isReszDepthResolveSentinel(RS_POINTSIZE_MIN, kReszDepthResolveSentinel),
        "sentinel value on RS_POINTSIZE_MIN must not trigger a resolve");
  check(!isReszDepthResolveSentinel(RS_POINTSIZE_MAX, kReszDepthResolveSentinel),
        "sentinel value on RS_POINTSIZE_MAX must not trigger a resolve");
  check(!isReszDepthResolveSentinel(RS_FILL_MODE, kReszDepthResolveSentinel),
        "sentinel value on a non-pointsize state must not trigger a resolve");
}

}  // namespace

int main() {
  testUniformHashObserverModes();
  testStateValueTableDirtyHashContract();
  testStateDrawTransform();
  testFlatDrawStateTracksNonIdentityTextureTransformMask();
  testTransformMultiplicationOrderAndBlendSlots();
  testExtendedWorldMatrixTransformRoundTrip();
  testClipPlaneLimitsAtCoreBoundary();
  testWrapRenderStateRoundTrip();
  testAcceptedRenderStateRoundTripPolicies();
  testInitialD3D9StateMatrix();
  testClipPlaneTransformPayloadAndMaskBounds();
  testClippingFalseSuppressesUserClipPlanes();
  testConstantsAndShaderRefs();
  testShaderConstantUsageAwareHashesIgnoreUnusedConstants();
  testIndexedFloatConstantHashKeepsFullFloatButTrimsIntBoolTail();
  testShaderLayoutCarriesConstantUsageMetadata();
  testResourceBindingsAndAttachments();
  testVertexDeclFvfAndStreamBindings();
  testTextureStageArgumentCanonicalValues();
  testRenderStateFlatPayloadPreservesBackendKeysWhenOverflowing();
  testFittingFlatStateConstructionEquivalence();
  testSnapshotMatrixLocalReuseExact();
  testSamplerAndTextureStageDirtyHashPayloadBoundaries();
  testVertexDeclSnapshotSurvivesLaterStateMutation();
  testIndexedDrawRunPolicyDataContract();
  testReszDepthResolveSentinelClassification();
  return 0;
}
