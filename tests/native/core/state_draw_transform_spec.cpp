#include "dxmt9/core.hpp"
#include "core_spec_fixtures.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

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

template <std::size_t MaxEntries>
void checkFlatStateValue(const FlatStateSet<MaxEntries>& states, u32 key, u32 expected,
                         std::string_view message) {
  checkEq(flatStateOr(states, key, 0xffffffffu), expected, message);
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

void testExtendedWorldMatrixTransformRoundTrip() {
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
  checkEq(device->getRenderState(RS_CLIP_PLANE_ENABLE), 0xffffffffu,
          "clip-plane mask value is preserved for downstream consumers");
  for (u32 i = 0; i < kMaxClipPlanes; ++i) {
    for (size_t component = 0; component < 4; ++component) {
      const float expected = static_cast<float>(component + 1u + i);
      checkNear(device->state().clipPlanes[i][component], expected,
                "clip-plane value propagates for each supported slot");
    }
  }
}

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

  for (const auto& [slot, value] : cases) {
    checkEq(slot, value, "WRAP constant matches verified D3D9 value");
    checkEq(device->getRenderState(slot), 0u, "WRAP render state defaults to 0 (disabled)");
  }

  for (const auto& [slot, value] : cases) {
    checkEq(device->setRenderState(slot, 1u), D3D_OK,
            "SetRenderState(WRAP) is accepted at the state boundary");
    checkEq(device->getRenderState(slot), 1u,
            "GetRenderState(WRAP) round-trips the shadowed ENABLED value");
  }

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
      {RS_FILL_MODE, 3u},
      {9u, 2u},
      {RS_Z_WRITE_ENABLE, 1u},
      {RS_ALPHA_TEST_ENABLE, 0u},
      {16u, 1u},
      {RS_SRC_BLEND, static_cast<u32>(BlendFactor::One)},
      {RS_DEST_BLEND, static_cast<u32>(BlendFactor::Zero)},
      {RS_CULL_MODE, static_cast<u32>(CullMode::Ccw)},
      {RS_Z_FUNC, static_cast<u32>(CompareFunc::LessEqual)},
      {RS_ALPHA_REF, 0u},
      {RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Always)},
      {26u, 0u},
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
      {141u, 1u},
      {RS_LOCAL_VIEWER, 1u},
      {RS_NORMALIZE_NORMALS, 0u},
      {RS_DIFFUSE_MATERIAL_SOURCE, 1u},
      {RS_SPECULAR_MATERIAL_SOURCE, 2u},
      {RS_AMBIENT_MATERIAL_SOURCE, 0u},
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
      {161u, 1u},
      {162u, 0xffffffffu},
      {163u, 0u},
      {RS_POINTSIZE_MAX, std::bit_cast<u32>(device->caps().maxPointSize)},
      {RS_INDEXED_VERTEX_BLEND_ENABLE, 0u},
      {RS_COLOR_WRITE_ENABLE, 0x0fu},
      {170u, f0},
      {RS_BLEND_OP, static_cast<u32>(BlendOp::Add)},
      {172u, 3u},
      {173u, 1u},
      {RS_SCISSOR_TEST_ENABLE, 0u},
      {RS_SLOPE_SCALE_DEPTH_BIAS, f0},
      {176u, 0u},
      {178u, f1},
      {179u, f1},
      {180u, f0},
      {RS_ADAPTIVETESS_Y, f0},
      {182u, f1},
      {183u, f0},
      {184u, 0u},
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

void testRenderStateFlatPayloadPreservesBackendKeysWhenOverflowing() {
  DrawDesc desc{};

  for (u32 key = 0; key < kMaxStateSlots && desc.rs.values.size() <= kMaxFlatRenderStates + 16u;
       ++key) {
    if (!desc.rs.values.contains(key)) {
      desc.rs.values[key] = 0x90000000u | key;
    }
  }

  desc.rs.values[RS_SEPARATE_ALPHA_BLEND_ENABLE] = 1u;
  desc.rs.values[RS_SRC_BLEND_ALPHA] = static_cast<u32>(BlendFactor::BlendFactor);
  desc.rs.values[RS_DEST_BLEND_ALPHA] = static_cast<u32>(BlendFactor::InvBlendFactor);
  desc.rs.values[RS_BLEND_OP_ALPHA] = static_cast<u32>(BlendOp::Max);
  desc.rs.values[RS_COLOR_WRITE_ENABLE3] = 0x9u;
  desc.rs.values[RS_STENCIL_CCW_ZFAIL] = static_cast<u32>(StencilOp::Invert);
  desc.rs.values[RS_DEPTH_BIAS] = std::bit_cast<u32>(0.125f);
  desc.rs.values[RS_SLOPE_SCALE_DEPTH_BIAS] = std::bit_cast<u32>(2.0f);
  desc.rs.values[RS_ADAPTIVETESS_Y] = kFourCcAtoc;
  desc.rs.values[RS_POINT_SPRITE_ENABLE] = 1u;

  check(desc.rs.values.size() > kMaxFlatRenderStates,
        "render-state test setup must overflow the compact flat payload");

  const auto expectedKey = makeFlatDrawStateKey(desc);
  const auto hot = makeFlatDrawStateRecord(desc);

  check(hot.renderStates.overflow, "compact render-state payload marks overflow");
  checkEq(hot.renderStates.count, kMaxFlatRenderStates, "compact render-state payload is capped");
  checkEq(hot.renderStates.hash, expectedKey.renderStateHash,
          "compact payload keeps the full render-state hash");

  checkFlatStateValue(hot.renderStates, RS_SEPARATE_ALPHA_BLEND_ENABLE, 1u,
                      "compact payload preserves separate alpha blend enable");
  checkFlatStateValue(hot.renderStates, RS_SRC_BLEND_ALPHA,
                      static_cast<u32>(BlendFactor::BlendFactor),
                      "compact payload preserves source alpha blend factor");
  checkFlatStateValue(hot.renderStates, RS_DEST_BLEND_ALPHA,
                      static_cast<u32>(BlendFactor::InvBlendFactor),
                      "compact payload preserves destination alpha blend factor");
  checkFlatStateValue(hot.renderStates, RS_BLEND_OP_ALPHA, static_cast<u32>(BlendOp::Max),
                      "compact payload preserves alpha blend op");
  checkFlatStateValue(hot.renderStates, RS_COLOR_WRITE_ENABLE3, 0x9u,
                      "compact payload preserves high color-write mask");
  checkFlatStateValue(hot.renderStates, RS_STENCIL_CCW_ZFAIL, static_cast<u32>(StencilOp::Invert),
                      "compact payload preserves back-face stencil zfail");
  checkFlatStateValue(hot.renderStates, RS_DEPTH_BIAS, std::bit_cast<u32>(0.125f),
                      "compact payload preserves depth bias");
  checkFlatStateValue(hot.renderStates, RS_SLOPE_SCALE_DEPTH_BIAS, std::bit_cast<u32>(2.0f),
                      "compact payload preserves slope-scale depth bias");
  checkFlatStateValue(hot.renderStates, RS_ADAPTIVETESS_Y, kFourCcAtoc,
                      "compact payload preserves ATOC render-state hack");
  checkFlatStateValue(hot.renderStates, RS_POINT_SPRITE_ENABLE, 1u,
                      "compact payload preserves point sprite enable");
}

void testFittingFlatStateConstructionEquivalence() {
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
  DrawDesc desc{};
  desc.rs.values = boundary;
  check(makeFlatDrawStateRecord(desc).renderStates.overflow,
        "129 states still take priority-preserving overflow selection");
  boundary.erase(255u - kMaxFlatRenderStates);
  checkTable(boundary);

  constexpr std::array<u32, 8> categoryKeys{0u, 1u, 2u, 3u, 4u, 7u, 14u, 15u};
  for (u32 mask = 0; mask < (1u << categoryKeys.size()); ++mask) {
    DrawDesc catDesc{};
    for (std::size_t i = categoryKeys.size(); i-- > 0;) {
      if (!(mask & (1u << i))) continue;
      catDesc.samplers[0].states.set(categoryKeys[i], mask + categoryKeys[i]);
      catDesc.textures[0].stageStates.set(categoryKeys[i], mask + categoryKeys[i]);
    }
    const auto record = makeFlatDrawStateRecord(catDesc);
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
    checkCategory(catDesc.samplers[0].states, record.samplerStates[0]);
    checkCategory(catDesc.textures[0].stageStates, record.textureStageStates[0]);
  }
}

void testReszDepthResolveSentinelClassification() {
  check(isReszDepthResolveSentinel(RS_POINTSIZE, kReszDepthResolveSentinel),
        "RESZ sentinel on RS_POINTSIZE must be recognised as resolve trigger");
  checkEq(kReszDepthResolveSentinel, 0x7FA05000u, "RESZ sentinel value must be exactly 0x7FA05000");
  checkEq(RS_POINTSIZE, 154u, "D3DRS_POINTSIZE must be code 154");

  const u32 pointSizeOneBits = std::bit_cast<u32>(1.0f);
  check(!isReszDepthResolveSentinel(RS_POINTSIZE, pointSizeOneBits),
        "ordinary point size (1.0f bits) must not be the RESZ sentinel");
  check(!isReszDepthResolveSentinel(RS_POINTSIZE, 0u),
        "zero point size must not be the RESZ sentinel");
  check(!isReszDepthResolveSentinel(RS_POINTSIZE, 0x7FA05000u - 1u),
        "near-miss value below the sentinel must not trigger");
  check(!isReszDepthResolveSentinel(RS_POINTSIZE, 0x7FA05000u + 1u),
        "near-miss value above the sentinel must not trigger");

  check(!isReszDepthResolveSentinel(RS_POINTSIZE_MIN, kReszDepthResolveSentinel),
        "sentinel value on RS_POINTSIZE_MIN must not trigger a resolve");
  check(!isReszDepthResolveSentinel(RS_POINTSIZE_MAX, kReszDepthResolveSentinel),
        "sentinel value on RS_POINTSIZE_MAX must not trigger a resolve");
  check(!isReszDepthResolveSentinel(RS_FILL_MODE, kReszDepthResolveSentinel),
        "sentinel value on a non-pointsize state must not trigger a resolve");
}

}  // namespace

int main() {
  testStateValueTableDirtyHashContract();
  testFlatDrawStateTracksNonIdentityTextureTransformMask();
  testExtendedWorldMatrixTransformRoundTrip();
  testClipPlaneLimitsAtCoreBoundary();
  testWrapRenderStateRoundTrip();
  testAcceptedRenderStateRoundTripPolicies();
  testInitialD3D9StateMatrix();
  testRenderStateFlatPayloadPreservesBackendKeysWhenOverflowing();
  testFittingFlatStateConstructionEquivalence();
  testReszDepthResolveSentinelClassification();
  return 0;
}
