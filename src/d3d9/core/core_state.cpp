#include "dxmt9/core.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <span>

namespace dxmt9::core {

// Split from core.cpp; keep this unit private to the D3D9 frontend.
namespace {

constexpr u64 kFnvOffset = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;

u64 hashCombineForState(u64 seed, u64 value) {
  seed ^= value;
  seed *= kFnvPrime;
  return seed;
}

u64 hashFfpVertexKeyForState(const FfpVertexKey& key) {
  u64 hash = kFnvOffset;
  hash = hashCombineForState(hash, static_cast<u64>(key.lightingEnabled));
  hash = hashCombineForState(hash, static_cast<u64>(key.specularEnabled));
  hash = hashCombineForState(hash, static_cast<u64>(key.normalizeNormals));
  hash = hashCombineForState(hash, static_cast<u64>(key.localViewer));
  hash = hashCombineForState(hash, static_cast<u64>(key.colorVertexEnabled));
  for (bool enabled : key.lightEnabled) {
    hash = hashCombineForState(hash, static_cast<u64>(enabled));
  }
  for (u32 type : key.lightType) {
    hash = hashCombineForState(hash, type);
  }
  for (u32 mode : key.colorMaterialMode) {
    hash = hashCombineForState(hash, mode);
  }
  hash = hashCombineForState(hash, static_cast<u64>(key.fogMode));
  hash = hashCombineForState(hash, static_cast<u64>(key.fogFromVertex));
  hash = hashCombineForState(hash, static_cast<u64>(key.rangeFog));
  for (u32 value : key.texCoordGen) {
    hash = hashCombineForState(hash, value);
  }
  for (u32 value : key.texTransformFlags) {
    hash = hashCombineForState(hash, value);
  }
  hash = hashCombineForState(hash, key.vertexBlend);
  hash = hashCombineForState(hash, static_cast<u64>(key.indexedVertexBlend));
  hash = hashCombineForState(hash, key.clipPlaneMask);
  return hash;
}

u64 hashFfpPixelKeyForState(const FfpPixelKey& key) {
  u64 hash = kFnvOffset;
  for (const auto& stage : key.stages) {
    hash = hashCombineForState(hash, stage.colorOp);
    hash = hashCombineForState(hash, stage.colorArg1);
    hash = hashCombineForState(hash, stage.colorArg2);
    hash = hashCombineForState(hash, stage.colorArg0);
    hash = hashCombineForState(hash, stage.alphaOp);
    hash = hashCombineForState(hash, stage.alphaArg1);
    hash = hashCombineForState(hash, stage.alphaArg2);
    hash = hashCombineForState(hash, stage.alphaArg0);
    hash = hashCombineForState(hash, stage.resultArg);
    hash = hashCombineForState(hash, stage.texType);
    hash = hashCombineForState(hash, stage.texCoordIndex);
  }
  hash = hashCombineForState(hash, static_cast<u64>(key.fogMode));
  hash = hashCombineForState(hash, static_cast<u64>(key.alphaTestEnable));
  hash = hashCombineForState(hash, key.alphaTestFunc);
  return hash;
}

u64 hashShaderRefForState(const ShaderRef& ref) {
  switch (ref.kind) {
    case ShaderRef::Kind::Bytecode:
      return ref.hash != 0 ? ref.hash
                           : hashBytes(std::as_bytes(std::span<const u8>(
                                 ref.bytecode.bytes.data(), ref.bytecode.bytes.size())));
    case ShaderRef::Kind::FixedFunctionVertex:
      return ref.vertexKey ? (ref.vertexKey->hash ? ref.vertexKey->hash
                                                  : hashFfpVertexKeyForState(*ref.vertexKey))
                           : 0;
    case ShaderRef::Kind::FixedFunctionPixel:
      return ref.pixelKey ? (ref.pixelKey->hash ? ref.pixelKey->hash
                                                : hashFfpPixelKeyForState(*ref.pixelKey))
                          : 0;
    case ShaderRef::Kind::None:
      return 0;
  }
  return 0;
}

}  // namespace

void DeviceState::reset() {
  viewport = {};
  scissorRect = {};
  scissorEnabled = false;
  renderStates.clear();
  for (auto& stage : textureStageStates) {
    stage.clear();
  }
  for (auto& sampler : samplerStates) {
    sampler.clear();
  }
  transforms.clear();
  lights = {};
  lightEnabled.fill(false);
  material = {};
  streamBuffers.fill(nullptr);
  streamOffsets.fill(0);
  streamStrides.fill(0);
  streamFrequencies.fill(1);
  indexBuffer.reset();
  indexType = IndexType::UInt16;
  vertexDecl = {};
  fvf = 0;
  vertexShader = {};
  pixelShader = {};
  vsConst = {};
  psConst = {};
  clipPlanes = {};
  textures.fill(nullptr);
  renderTargets = {};
  depthStencil = {};
  inScene = false;

  renderStates.set(RS_LIGHTING, 1);
  // Wine d3d9: RS_SHADEMODE default is D3DSHADE_GOURAUD (2);
  // RS_LASTPIXEL = TRUE; RS_CLIPPING = TRUE; RS_COLORVERTEX = TRUE;
  // RS_LOCALVIEWER = TRUE; RS_MULTISAMPLEMASK = 0xffffffff;
  // RS_MULTISAMPLEANTIALIAS = TRUE.
  // visual_shademode_render_state_policy /
  // visual_sample_mask_render_state_policy.
  renderStates.set(9u /*RS_SHADEMODE*/, 2u);
  renderStates.set(16u /*RS_LASTPIXEL*/, 1u);
  renderStates.set(136u /*RS_CLIPPING*/, 1u);
  renderStates.set(141u /*RS_COLORVERTEX*/, 1u);
  renderStates.set(142u /*RS_LOCALVIEWER*/, 1u);
  renderStates.set(161u /*RS_MULTISAMPLEANTIALIAS*/, 1u);
  renderStates.set(162u /*RS_MULTISAMPLEMASK*/, 0xffffffffu);
  renderStates.set(RS_SPECULAR_ENABLE, 0);
  renderStates.set(RS_NORMALIZE_NORMALS, 0);
  renderStates.set(RS_FOG_TABLE_MODE, static_cast<u32>(FogMode::None));
  renderStates.set(RS_FOG_FROM_VERTEX, static_cast<u32>(FogMode::None));
  renderStates.set(RS_RANGE_FOG, 0);
  renderStates.set(RS_ALPHA_TEST_ENABLE, 0);
  renderStates.set(RS_ALPHA_FUNC, static_cast<u32>(CompareFunc::Always));
  renderStates.set(RS_ALPHA_REF, 0);
  renderStates.set(RS_FOG_ENABLE, 0);
  renderStates.set(RS_FOG_COLOR, 0);
  renderStates.set(RS_FOG_START, std::bit_cast<u32>(0.0f));
  renderStates.set(RS_FOG_END, std::bit_cast<u32>(1.0f));
  renderStates.set(RS_FOG_DENSITY, std::bit_cast<u32>(1.0f));
  renderStates.set(RS_AMBIENT, 0);
  renderStates.set(RS_DIFFUSE_MATERIAL_SOURCE, 1);
  renderStates.set(RS_SPECULAR_MATERIAL_SOURCE, 2);
  renderStates.set(RS_AMBIENT_MATERIAL_SOURCE, 0);
  renderStates.set(RS_EMISSIVE_MATERIAL_SOURCE, 0);
  renderStates.set(RS_VERTEX_BLEND, 0);
  renderStates.set(RS_CLIP_PLANE_ENABLE, 0);
  renderStates.set(RS_POINT_SPRITE_ENABLE, 0);
  renderStates.set(RS_POINT_SCALE_ENABLE, 0);
  renderStates.set(RS_CULL_MODE, static_cast<u32>(CullMode::Ccw));
  renderStates.set(RS_Z_WRITE_ENABLE, 1);
  renderStates.set(RS_Z_FUNC, static_cast<u32>(CompareFunc::LessEqual));
  renderStates.set(RS_SRC_BLEND, static_cast<u32>(BlendFactor::One));
  renderStates.set(RS_DEST_BLEND, static_cast<u32>(BlendFactor::Zero));
  renderStates.set(RS_BLEND_OP, static_cast<u32>(BlendOp::Add));
  renderStates.set(RS_COLOR_WRITE_ENABLE, 0xf);
  // Per-RT color-write masks default to all channels so MRT slots 1..3 match
  // RT0's default and single-RT apps (which only touch slot 168) are unaffected.
  renderStates.set(RS_COLOR_WRITE_ENABLE1, 0xf);
  renderStates.set(RS_COLOR_WRITE_ENABLE2, 0xf);
  renderStates.set(RS_COLOR_WRITE_ENABLE3, 0xf);
  renderStates.set(RS_Z_ENABLE, 1);
  renderStates.set(RS_ALPHABLEND_ENABLE, 0);
  renderStates.set(RS_BLEND_FACTOR, 0xffffffffu);
  renderStates.set(RS_SEPARATE_ALPHA_BLEND_ENABLE, 0);
  renderStates.set(RS_SRC_BLEND_ALPHA, static_cast<u32>(BlendFactor::One));
  renderStates.set(RS_DEST_BLEND_ALPHA, static_cast<u32>(BlendFactor::Zero));
  renderStates.set(RS_BLEND_OP_ALPHA, static_cast<u32>(BlendOp::Add));
  renderStates.set(RS_STENCIL_ENABLE, 0);
  renderStates.set(RS_STENCIL_FUNC, static_cast<u32>(CompareFunc::Always));
  renderStates.set(RS_STENCIL_FAIL, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_ZFAIL, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_PASS, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_REF, 0);
  renderStates.set(RS_STENCIL_MASK, 0xffffffffu);
  renderStates.set(RS_STENCIL_WRITEMASK, 0xffffffffu);
  renderStates.set(RS_STENCIL_CCW_FUNC, static_cast<u32>(CompareFunc::Always));
  renderStates.set(RS_STENCIL_CCW_FAIL, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_CCW_ZFAIL, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_CCW_PASS, static_cast<u32>(StencilOp::Keep));
  renderStates.set(RS_STENCIL_CCW_REF, 0);
  renderStates.set(RS_STENCIL_CCW_MASK, 0xffffffffu);
  renderStates.set(RS_STENCIL_CCW_WRITEMASK, 0xffffffffu);

  for (size_t stageIndex = 0; stageIndex < textureStageStates.size(); ++stageIndex) {
    auto& stage = textureStageStates[stageIndex];
    stage.set(TSS_COLOR_OP,
              static_cast<u32>(stageIndex == 0 ? TextureOp::Modulate : TextureOp::Disable));
    stage.set(TSS_COLOR_ARG1, 2);  // D3DTA_TEXTURE
    stage.set(TSS_COLOR_ARG2, 1);  // D3DTA_CURRENT
    stage.set(TSS_ALPHA_OP,
              static_cast<u32>(stageIndex == 0 ? TextureOp::SelectArg1 : TextureOp::Disable));
    stage.set(TSS_ALPHA_ARG1, 2);  // D3DTA_TEXTURE
    stage.set(TSS_ALPHA_ARG2, 1);  // D3DTA_CURRENT
    stage.set(TSS_RESULT_ARG, 1);  // D3DTA_CURRENT
    stage.set(TSS_TEXCOORD_INDEX, static_cast<u32>(stageIndex));
    stage.set(TSS_TEXTURE_TRANSFORM_FLAGS, 0);
    stage.set(TSS_CONSTANT, 0);
    stage.set(TSS_TEXTURE_TYPE, 0);
  }

  for (auto& sampler : samplerStates) {
    sampler.set(SAMP_MIN_FILTER, 1);
    sampler.set(SAMP_MAG_FILTER, 1);
    sampler.set(SAMP_MIP_FILTER, 0);
    sampler.set(SAMP_ADDRESS_U, 1);
    sampler.set(SAMP_ADDRESS_V, 1);
    sampler.set(SAMP_ADDRESS_W, 1);
    sampler.set(SAMP_MAX_ANISOTROPY, 1);
    sampler.set(SAMP_MIPMAP_LOD_BIAS, 0);
    sampler.set(SAMP_BORDER_COLOR, 0);
  }

  material.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
}

namespace {

constexpr u32 kRsPositionDegree = 172;
constexpr u32 kRsNormalDegree = 173;
constexpr u32 kRsMinTessellationLevel = 178;
constexpr u32 kRsMaxTessellationLevel = 179;
constexpr u32 kRsAdaptiveTessZ = 182;

}  // namespace

HResult Device::setRenderState(u32 key, u32 value) {
  state_.renderStates.set(key, value);
  if (key == RS_SCISSOR_TEST_ENABLE) {
    state_.scissorEnabled = value != 0;
  }
  return D3D_OK;
}

HResult Device::setRenderStateFloat(u32 key, f32 value) {
  state_.renderStates.set(key, std::bit_cast<u32>(value));
  return D3D_OK;
}

u32 Device::getRenderState(u32 key) const {
  if (auto it = state_.renderStates.find(key); it != state_.renderStates.end()) {
    return it->second;
  }

  // D3D9 initial-state values that are intentionally not materialized in
  // DeviceState::renderStates. Keeping these as getter fallbacks avoids
  // expanding every hot draw snapshot with values whose backend consumers
  // already use the same defaults.
  switch (key) {
    case RS_FILL_MODE:
      return 3u;  // D3DFILL_SOLID.
    case RS_TEXTURE_FACTOR:
      return 0xffffffffu;
    case RS_POINTSIZE:
    case RS_POINTSIZE_MIN:
    case RS_POINTSCALE_A:
      return std::bit_cast<u32>(1.0f);
    case RS_POINTSIZE_MAX:
      return std::bit_cast<u32>(caps_.maxPointSize);
    case kRsPositionDegree:
      return 3u;  // D3DDEGREE_CUBIC.
    case kRsNormalDegree:
      return 1u;  // D3DDEGREE_LINEAR.
    case kRsMinTessellationLevel:
    case kRsMaxTessellationLevel:
    case kRsAdaptiveTessZ:
      return std::bit_cast<u32>(1.0f);
    default:
      return 0;
  }
}

f32 Device::getRenderStateFloat(u32 key, f32 defaultValue) const {
  if (auto it = state_.renderStates.find(key); it != state_.renderStates.end()) {
    return std::bit_cast<f32>(it->second);
  }
  return defaultValue;
}

HResult Device::setTextureStageState(u32 stage, u32 key, u32 value) {
  stage = std::min<u32>(stage, kMaxTextureStages - 1);
  key = std::min<u32>(key, kMaxTextureStageStates - 1);
  state_.textureStageStates[stage].set(key, value);
  return D3D_OK;
}

u32 Device::getTextureStageState(u32 stage, u32 key) const {
  if (stage >= kMaxTextureStages) {
    return 0;
  }
  const auto& map = state_.textureStageStates[stage];
  if (auto it = map.find(key); it != map.end()) {
    return it->second;
  }

  switch (key) {
    case TSS_COLOR_OP:
      return static_cast<u32>(stage == 0 ? TextureOp::Modulate : TextureOp::Disable);
    case TSS_COLOR_ARG1:
    case TSS_ALPHA_ARG1:
      return 2u;  // D3DTA_TEXTURE.
    case TSS_COLOR_ARG2:
    case TSS_ALPHA_ARG2:
    case TSS_COLOR_ARG0:
    case TSS_ALPHA_ARG0:
    case TSS_RESULT_ARG:
      return 1u;  // D3DTA_CURRENT.
    case TSS_ALPHA_OP:
      return static_cast<u32>(stage == 0 ? TextureOp::SelectArg1 : TextureOp::Disable);
    case TSS_TEXCOORD_INDEX:
      return stage;
    default:
      return 0;
  }
}

HResult Device::setSamplerState(u32 sampler, u32 key, u32 value) {
  if (sampler >= kMaxSamplers) {
    return D3DERR_INVALIDCALL;
  }
  state_.samplerStates[sampler].set(key, value);
  return D3D_OK;
}

u32 Device::getSamplerState(u32 sampler, u32 key) const {
  if (sampler >= kMaxSamplers) {
    return 0;
  }
  const auto& map = state_.samplerStates[sampler];
  if (auto it = map.find(key); it != map.end()) {
    return it->second;
  }
  return 0;
}

void Device::notifyTextureLodChanged(const Texture& texture) {
  const auto handle = texture.handle();
  for (const auto& bound : state_.textures) {
    if (bound && bound->handle() == handle) {
      return;
    }
  }
}

HResult Device::setTransform(u32 key, const Matrix4x4& matrix) {
  state_.transforms.set(key, matrix);
  return D3D_OK;
}

HResult Device::setLight(u32 index, const Light& light) {
  if (index >= kMaxLights) {
    return D3DERR_INVALIDCALL;
  }
  state_.lights[index] = light;
  return D3D_OK;
}

HResult Device::lightEnable(u32 index, bool enable) {
  if (index >= kMaxLights) {
    return D3DERR_INVALIDCALL;
  }
  state_.lightEnabled[index] = enable;
  state_.lights[index].enabled = enable;
  return D3D_OK;
}

HResult Device::setMaterial(const Material& material) {
  state_.material = material;
  return D3D_OK;
}

HResult Device::setTexture(u32 stage, std::shared_ptr<Texture> texture) {
  if (stage >= kMaxTextures) {
    return D3DERR_INVALIDCALL;
  }
  if (stage < kMaxTextureStages) {
    const u32 type = texture ? static_cast<u32>(texture->desc().type) : 0u;
    state_.textureStageStates[stage].set(TSS_TEXTURE_TYPE, type);
  }
  state_.textures[stage] = std::move(texture);
  return D3D_OK;
}

HResult Device::setStreamSource(u32 stream, std::shared_ptr<Buffer> buffer, u32 offset,
                                u32 stride) {
  if (stream >= kMaxStreams) {
    return D3DERR_INVALIDCALL;
  }
  if (state_.streamBuffers[stream] == buffer && state_.streamOffsets[stream] == offset &&
      state_.streamStrides[stream] == stride) {
    return D3D_OK;
  }
  state_.streamBuffers[stream] = std::move(buffer);
  state_.streamOffsets[stream] = offset;
  state_.streamStrides[stream] = stride;
  return D3D_OK;
}

HResult Device::setStreamSourceFreq(u32 stream, u32 frequency) {
  if (stream >= kMaxStreams) {
    return D3DERR_INVALIDCALL;
  }
  const bool indexedData = (frequency & kStreamSourceIndexedData) != 0;
  const bool instanceData = (frequency & kStreamSourceInstanceData) != 0;
  if ((indexedData && instanceData) || (stream == 0 && instanceData) ||
      (!indexedData && !instanceData && frequency == 0)) {
    return D3DERR_INVALIDCALL;
  }
  if (state_.streamFrequencies[stream] == frequency) {
    return D3D_OK;
  }
  state_.streamFrequencies[stream] = frequency;
  return D3D_OK;
}

HResult Device::setIndices(std::shared_ptr<Buffer> buffer, IndexType indexType) {
  if (state_.indexBuffer == buffer && state_.indexType == indexType) {
    return D3D_OK;
  }
  state_.indexBuffer = std::move(buffer);
  state_.indexType = indexType;
  return D3D_OK;
}

HResult Device::setFVF(u32 fvf) {
  state_.fvf = fvf;
  state_.vertexDecl.fvf = fvf;
  state_.vertexDecl.elements.clear();
  return D3D_OK;
}

HResult Device::setVertexDeclaration(std::vector<VertexElement> elements) {
  state_.vertexDecl.elements = std::move(elements);
  state_.vertexDecl.fvf = state_.fvf;
  return D3D_OK;
}

HResult Device::setVertexShader(const ShaderRef& shader) {
  state_.vertexShader = shader;
  if (state_.vertexShader.hash == 0) {
    state_.vertexShader.hash = hashShaderRefForState(state_.vertexShader);
  }
  return D3D_OK;
}

HResult Device::setPixelShader(const ShaderRef& shader) {
  state_.pixelShader = shader;
  if (state_.pixelShader.hash == 0) {
    state_.pixelShader.hash = hashShaderRefForState(state_.pixelShader);
  }
  return D3D_OK;
}

HResult Device::setClipPlane(u32 index, const ClipPlane& plane) {
  if (index >= kMaxClipPlanes) {
    return D3DERR_INVALIDCALL;
  }
  state_.clipPlanes[index] = plane;
  return D3D_OK;
}

HResult Device::setViewport(const Viewport& viewport) {
  if (viewport.width == 0 || viewport.height == 0 || !std::isfinite(viewport.minZ) ||
      !std::isfinite(viewport.maxZ) || viewport.minZ < 0.0f || viewport.maxZ > 1.0f ||
      viewport.minZ > viewport.maxZ) {
    return D3DERR_INVALIDCALL;
  }
  state_.viewport = viewport;
  return D3D_OK;
}

HResult Device::setScissorRect(const Rect& rect) {
  state_.scissorRect = rect;
  return D3D_OK;
}

HResult Device::setRenderTarget(u32 index, std::shared_ptr<Surface> surface) {
  if (index >= kMaxRenderTargets) {
    return D3DERR_INVALIDCALL;
  }
  state_.renderTargets[index] =
      surface
          ? RenderTargetAttachment{surface->handle(), surface->level(), surface->multiSampleCount()}
          : RenderTargetAttachment{};
  if (index == 0 && surface) {
    const auto& desc = surface->desc();
    const u32 width = std::max(1u, desc.width);
    const u32 height = std::max(1u, desc.height);
    state_.viewport = {0, 0, width, height, 0.0f, 1.0f};
    state_.scissorRect = {0, 0, static_cast<i32>(width), static_cast<i32>(height)};
  }
  return D3D_OK;
}

HResult Device::setDepthStencilSurface(std::shared_ptr<Surface> surface) {
  state_.depthStencil = surface ? RenderTargetAttachment{surface->handle(), surface->level(),
                                                         surface->multiSampleCount()}
                                : RenderTargetAttachment{};
  return D3D_OK;
}

HResult Device::beginScene() {
  if (state_.inScene) {
    return D3DERR_INVALIDCALL;
  }
  state_.inScene = true;
  inScene_ = true;
  return D3D_OK;
}

HResult Device::endScene() {
  if (!state_.inScene) {
    return D3DERR_INVALIDCALL;
  }
  state_.inScene = false;
  inScene_ = false;
  return D3D_OK;
}

void Device::resetState() {
  state_.reset();
}

}  // namespace dxmt9::core
