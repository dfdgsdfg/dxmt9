#pragma once

#include "dxmt9/core.hpp"

#include <array>
#include <memory>

namespace dxmt9::core {

struct DeviceState;

// Canonical FFP variant-key builders. Determinism contract: for any
// `DeviceState` value `s`, repeated invocations `makeFfpVertexKey(s)` /
// `makeFfpPixelKey(s)` produce keys whose member bytes and `hash` are
// equal, and whose `operator==` returns true. Conversely, any single
// D3D9 render-state / texture-stage-state bit that the key reads MUST
// flip the resulting key to compare unequal — otherwise PSO cache lookups
// would silently merge unrelated shader variants. See the comments on
// `FfpVertexKey` / `FfpPixelKey` in `core_constants.hpp`. Implementation
// lives in `tests/native/support/core_ffp_keys.cpp`; regression-guarded by
// `tests/native/core/core_ffp_state_key_spec.cpp` and
// `tests/native/pipeline/ffp_key_determinism_spec.cpp`.
FfpVertexKey makeFfpVertexKey(const DeviceState& state);
FfpPixelKey makeFfpPixelKey(const DeviceState& state);

namespace fixture {

FlatDrawStateKey makeFlatDrawStateKey(const DrawDesc& desc);
FlatDrawStateRecord makeFlatDrawStateRecord(const DrawDesc& desc);
DrawShaderLayoutContext makeDrawShaderLayoutContext(const DrawDesc& desc);

}  // namespace fixture

struct DeviceState {
  Viewport viewport{};
  Rect scissorRect{};
  bool scissorEnabled = false;
  RenderStateTable renderStates;
  std::array<TextureStageStateTable, kMaxTextureStages> textureStageStates{};
  std::array<SamplerStateTable, kMaxSamplers> samplerStates{};
  TransformTable transforms;
  std::array<Light, kMaxLights> lights{};
  std::array<bool, kMaxLights> lightEnabled{};
  Material material{};
  std::array<std::shared_ptr<Buffer>, kMaxStreams> streamBuffers{};
  std::array<u32, kMaxStreams> streamOffsets{};
  std::array<u32, kMaxStreams> streamStrides{};
  std::array<u32, kMaxStreams> streamFrequencies = [] {
    std::array<u32, kMaxStreams> frequencies{};
    frequencies.fill(1);
    return frequencies;
  }();
  std::shared_ptr<Buffer> indexBuffer;
  IndexType indexType = IndexType::UInt16;
  VertexDeclSnapshot vertexDecl{};
  u32 fvf = 0;
  ShaderRef vertexShader{};
  ShaderRef pixelShader{};
  VertexShaderConstants vsConst{};
  PixelShaderConstants psConst{};
  std::array<std::shared_ptr<Texture>, kMaxTextures> textures{};
  std::array<RenderTargetAttachment, kMaxRenderTargets> renderTargets{};
  RenderTargetAttachment depthStencil{};
  std::array<ClipPlane, kMaxClipPlanes> clipPlanes{};
  bool inScene = false;

  void reset();
};

}  // namespace dxmt9::core
