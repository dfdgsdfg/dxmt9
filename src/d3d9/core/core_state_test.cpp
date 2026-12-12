#include "core_format_utils.hpp"
#include "core_resources_internal.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9/core.hpp"
#include "metal/dxmt9_device.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <span>
#include <vector>

namespace dxmt9::core {

// Test-only core::Device state-mirror + legacy clear methods evicted from
// winemetal_dxmt9.so into dxmt9_frontend_core_test_lib. In production, PE owns
// all D3D9 render/sampler/TSS/transform/light/stream/shader state and encodes
// draws & clears directly onto the DirectWire shared ring.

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

u32 Device::getRenderState(u32 key) const {
  if (auto it = state_.renderStates.find(key); it != state_.renderStates.end()) {
    return it->second;
  }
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
  return D3D_OK;
}

HResult Device::endScene() {
  if (!state_.inScene) {
    return D3DERR_INVALIDCALL;
  }
  state_.inScene = false;
  return D3D_OK;
}

ClearDesc Device::snapshotClearDesc(const ClearDesc& desc) const {
  ClearDesc snapshot = desc;
  if (snapshot.clearColor) {
    bool hasExplicitColor = false;
    for (const auto& attachment : snapshot.colorAttachments) {
      if (attachment.handle) {
        hasExplicitColor = true;
        break;
      }
    }
    if (!hasExplicitColor) {
      snapshot.colorAttachments = state_.renderTargets;
    }
  }
  if ((snapshot.clearDepth || snapshot.clearStencil) && !snapshot.depthStencil.handle) {
    snapshot.depthStencil = state_.depthStencil;
  }
  return snapshot;
}

HResult Device::clear(const ClearDesc& desc) {
  if (deviceLost_ || !upperDevice_) {
    deviceLost_ = true;
    return D3DERR_DEVICELOST;
  }
  auto snapshot = snapshotClearDesc(desc);
  if (snapshot.clearColor) {
    for (const auto& attachment : snapshot.colorAttachments) {
      if (!attachment.handle) {
        continue;
      }
      for (auto& surface : surfaces_) {
        if (auto sp = surface.lock(); sp && sp->handle() == attachment.handle && sp->valid()) {
          if (detail::backendOwnsAttachmentContents(upperDevice_) &&
              detail::backendOwnsSurfaceContents(sp->desc())) {
            continue;
          }
          if (snapshot.rects.empty()) {
            sp->fillColor(nullptr, snapshot.color);
          } else {
            for (const auto& rect : snapshot.rects) {
              sp->fillColor(&rect, snapshot.color);
            }
          }
        }
      }
      for (auto& texture : textures_) {
        if (auto tp = texture.lock(); tp && tp->handle() == attachment.handle && tp->valid()) {
          if (detail::backendOwnsAttachmentContents(upperDevice_) &&
              detail::backendOwnsTextureContents(tp->desc())) {
            continue;
          }
          if (snapshot.rects.empty()) {
            tp->fillColor(nullptr, snapshot.color);
          } else {
            for (const auto& rect : snapshot.rects) {
              tp->fillColor(&rect, snapshot.color);
            }
          }
        }
      }
    }
  }

  if (snapshot.clearDepth || snapshot.clearStencil) {
    const auto applyDepthClear = [&](const std::shared_ptr<Surface>& surface) {
      if (!surface || !surface->valid()) {
        return;
      }
      const auto& surfaceDesc = surface->desc();
      if (detail::backendOwnsAttachmentContents(upperDevice_) &&
          detail::backendOwnsSurfaceContents(surfaceDesc)) {
        return;
      }
      if (!surfaceDesc.depthStencil) {
        return;
      }
      if (snapshot.rects.empty()) {
        auto region = surface->lockRect(nullptr, 0);
        if (region.data) {
          std::vector<u8> scratch(static_cast<size_t>(region.pitch) * surfaceDesc.height, 0);
          fillDepthStencil(scratch, region.pitch, surfaceDesc.width, surfaceDesc.height,
                           surfaceDesc.format, nullptr, snapshot.clearDepth, snapshot.depth,
                           snapshot.clearStencil, snapshot.stencil);
          std::memcpy(region.data, scratch.data(), scratch.size());
        }
        surface->unlockRect();
      } else {
        for (const auto& rect : snapshot.rects) {
          auto region = surface->lockRect(&rect, 0);
          if (!region.data) {
            continue;
          }
          auto* bytes = static_cast<u8*>(region.data);
          const u32 rectWidth = static_cast<u32>(std::max(0, rect.right - rect.left));
          const u32 rectHeight = static_cast<u32>(std::max(0, rect.bottom - rect.top));
          std::vector<u8> scratch(static_cast<size_t>(region.pitch) * rectHeight, 0);
          fillDepthStencil(scratch, region.pitch, rectWidth, rectHeight, surfaceDesc.format,
                           nullptr, snapshot.clearDepth, snapshot.depth, snapshot.clearStencil,
                           snapshot.stencil);
          for (u32 y = 0; y < rectHeight; ++y) {
            std::memcpy(bytes + static_cast<size_t>(y) * region.pitch,
                        scratch.data() + static_cast<size_t>(y) * region.pitch,
                        static_cast<size_t>(rectWidth) * bytesPerPixel(surfaceDesc.format));
          }
          surface->unlockRect();
        }
      }
    };

    if (snapshot.depthStencil.handle) {
      for (auto& surface : surfaces_) {
        if (auto sp = surface.lock(); sp && sp->handle() == snapshot.depthStencil.handle) {
          applyDepthClear(sp);
        }
      }
    }
  }
  return submitClearInternal(snapshot);
}

HResult Device::submitClearInternal(const ClearDesc& desc) {
  if (deviceLost_ || !upperDevice_) {
    deviceLost_ = true;
    return D3DERR_DEVICELOST;
  }
  if (detail::renderTraceEnabled()) {
    detail::emitRenderTrace(
        "clear seq=%llu color=%d depth=%d stencil=%d color0=0x%llx "
        "depthStencil=0x%llx rects=%zu rgba=(%.3f,%.3f,%.3f,%.3f) "
        "depthValue=%.3f stencilValue=%u",
        static_cast<unsigned long long>(submittedSequenceId_ + 1), desc.clearColor ? 1 : 0,
        desc.clearDepth ? 1 : 0, desc.clearStencil ? 1 : 0,
        static_cast<unsigned long long>(desc.colorAttachments[0].handle.value),
        static_cast<unsigned long long>(desc.depthStencil.handle.value), desc.rects.size(),
        desc.color.r, desc.color.g, desc.color.b, desc.color.a, desc.depth, desc.stencil);
  }
  upperDevice_->submitClear(desc);
  ++submittedSequenceId_;
  DXMT_ASSERT(submittedSequenceId_ >= completedSequenceId_);
  return D3D_OK;
}

}  // namespace dxmt9::core
