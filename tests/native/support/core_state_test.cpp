#include "core/core_format_utils.hpp"
#include "core/core_query_observer.hpp"
#include "core/core_resources_internal.hpp"
#include "dxmt9/assert.hpp"
#include "dxmt9/core.hpp"
#include "metal/dxmt9_device.hpp"
#include "util_overloaded.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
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
  return std::visit(util::Overloaded{
                        [](const ShaderRef::Empty&) -> u64 { return 0; },
                        [&](const ShaderRef::BytecodePayload& p) -> u64 {
                          return ref.hash != 0
                                     ? ref.hash
                                     : hashBytes(std::as_bytes(std::span<const u8>(
                                           p.bytecode.bytes.data(), p.bytecode.bytes.size())));
                        },
                        [](const ShaderRef::FfpVertexPayload& p) -> u64 {
                          return p.key.hash ? p.key.hash : hashFfpVertexKeyForState(p.key);
                        },
                        [](const ShaderRef::FfpPixelPayload& p) -> u64 {
                          return p.key.hash ? p.key.hash : hashFfpPixelKeyForState(p.key);
                        },
                    },
                    ref.payload);
}

constexpr u32 kRsPositionDegree = 172;
constexpr u32 kRsNormalDegree = 173;
constexpr u32 kRsMinTessellationLevel = 178;
constexpr u32 kRsMaxTessellationLevel = 179;
constexpr u32 kRsAdaptiveTessZ = 182;

}  // namespace

DeviceState& Device::ensureTestState() const {
  if (!state_) {
    state_ = std::make_unique<DeviceState>();
    state_->reset();
    state_->renderStates.set(RS_Z_ENABLE, presentParameters_.enableAutoDepthStencil ? 1u : 0u);
    const u32 width = std::max(1u, presentParameters_.backBufferWidth);
    const u32 height = std::max(1u, presentParameters_.backBufferHeight);
    state_->viewport = {0, 0, width, height, 0.0f, 1.0f};
    state_->scissorRect = {0, 0, static_cast<i32>(width), static_cast<i32>(height)};
    if (!swapChains_.empty() && swapChains_.front()) {
      const auto& primary = swapChains_.front();
      state_->renderTargets[0] =
          primary->backBuffer() ? RenderTargetAttachment{primary->backBuffer()->handle(), 0,
                                                         primary->backBuffer()->multiSampleCount()}
                                : RenderTargetAttachment{};
      state_->depthStencil =
          primary->depthStencilSurface()
              ? RenderTargetAttachment{primary->depthStencilSurface()->handle(), 0,
                                       primary->depthStencilSurface()->multiSampleCount()}
              : RenderTargetAttachment{};
    }
  }
  return *state_;
}

const DeviceState& Device::state() const {
  return ensureTestState();
}

Viewport Device::viewport() const {
  return ensureTestState().viewport;
}

Rect Device::scissorRect() const {
  return ensureTestState().scissorRect;
}

HResult Device::present() {
  return presentEx();
}

HResult Device::checkResourceResidency(std::span<void* const> resources) const {
  (void)resources;
  return S_OK;
}

DisplayModeEx Device::getDisplayModeEx(size_t swapChainIndex) const {
  DisplayModeEx mode;
  const auto chain = swapChain(swapChainIndex);
  const auto& params = chain ? chain->params() : presentParameters_;
  mode.width = std::max(1u, params.backBufferWidth);
  mode.height = std::max(1u, params.backBufferHeight);
  mode.refreshRate = 60;
  mode.format = params.backBufferFormat;
  mode.scanLineOrdering = DisplayScanLineOrdering::Progressive;
  return mode;
}

HResult Device::getGPUThreadPriority(i32* priority) const {
  if (priority) {
    *priority = 0;
  }
  return D3D_OK;
}

HResult Device::setGPUThreadPriority(i32 priority) {
  (void)priority;
  return D3D_OK;
}

HResult Device::setConvolutionMonoKernel() {
  return E_NOTIMPL;
}

HResult Device::composeRects() {
  return E_NOTIMPL;
}

HResult Device::fillSurface(const std::shared_ptr<Surface>& surface, const Rect* rect,
                            ColorRGBA color) {
  if (!surface || !surface->valid()) {
    return D3DERR_INVALIDCALL;
  }
  if (upperDevice_) {
    ColorFillDesc backendDesc;
    backendDesc.destination = surface->handle();
    if (rect) {
      backendDesc.rect = *rect;
      backendDesc.hasRect = true;
    }
    backendDesc.color = color;
    upperDevice_->submitColorFill(backendDesc);
  }
  surface->fillColor(rect, color);
  return D3D_OK;
}

HResult Device::stretchRect(const std::shared_ptr<Surface>& src, const Rect* srcRect,
                            const std::shared_ptr<Surface>& dst, const Rect* dstRect, bool linear) {
  if (!src || !dst || !src->valid() || !dst->valid()) {
    return D3DERR_INVALIDCALL;
  }
  if (src->desc().format != dst->desc().format) {
    return D3DERR_NOTAVAILABLE;
  }
  Rect srcArea = srcRect ? *srcRect
                         : Rect{0, 0, static_cast<i32>(src->desc().width),
                                static_cast<i32>(src->desc().height)};
  Rect dstArea = dstRect ? *dstRect
                         : Rect{0, 0, static_cast<i32>(dst->desc().width),
                                static_cast<i32>(dst->desc().height)};
  const i32 srcWidth = std::max(0, srcArea.right - srcArea.left);
  const i32 srcHeight = std::max(0, srcArea.bottom - srcArea.top);
  const i32 dstWidth = std::max(0, dstArea.right - dstArea.left);
  const i32 dstHeight = std::max(0, dstArea.bottom - dstArea.top);
  if (srcWidth == 0 || srcHeight == 0 || dstWidth == 0 || dstHeight == 0) {
    return D3DERR_INVALIDCALL;
  }
  if (upperDevice_) {
    StretchRectDesc backendDesc;
    backendDesc.source = src->handle();
    backendDesc.destination = dst->handle();
    backendDesc.sourceRect = srcArea;
    backendDesc.destinationRect = dstArea;
    backendDesc.linear = linear;
    upperDevice_->submitStretchRect(backendDesc);
    if (detail::backendOwnsAttachmentContents(upperDevice_) &&
        (detail::backendOwnsSurfaceContents(src->desc()) ||
         detail::backendOwnsSurfaceContents(dst->desc()))) {
      return D3D_OK;
    }
  }
  auto extractRegion = [&](const std::shared_ptr<Surface>& surface,
                           const Rect& area) -> std::vector<u8> {
    const u32 bpp = bytesPerPixel(surface->desc().format);
    const u32 width = static_cast<u32>(std::max(0, area.right - area.left));
    const u32 height = static_cast<u32>(std::max(0, area.bottom - area.top));
    auto region = surface->lockRect(&area, 0);
    if (!region.data || bpp == 0) {
      if (region.data) {
        surface->unlockRect();
      }
      return {};
    }
    std::vector<u8> out(static_cast<size_t>(width) * height * bpp);
    const auto* srcBytes = static_cast<const u8*>(region.data);
    for (u32 y = 0; y < height; ++y) {
      std::memcpy(out.data() + static_cast<size_t>(y) * width * bpp,
                  srcBytes + static_cast<size_t>(y) * region.pitch,
                  static_cast<size_t>(width) * bpp);
    }
    surface->unlockRect();
    return out;
  };
  auto blitRegion = [&](const std::shared_ptr<Surface>& surface, const Rect& area,
                        std::span<const u8> bytes, u32 srcWidthPixels,
                        u32 srcHeightPixels) -> HResult {
    const u32 bpp = bytesPerPixel(surface->desc().format);
    if (bpp == 0) {
      return D3DERR_INVALIDCALL;
    }
    auto region = surface->lockRect(&area, 0);
    if (!region.data) {
      return D3DERR_INVALIDCALL;
    }
    const u32 dstW = static_cast<u32>(std::max(0, area.right - area.left));
    const u32 dstH = static_cast<u32>(std::max(0, area.bottom - area.top));
    std::vector<u8> temp;
    if (srcWidthPixels == dstW && srcHeightPixels == dstH) {
      temp.assign(bytes.begin(), bytes.end());
    } else {
      temp.resize(static_cast<size_t>(dstW) * dstH * bpp);
      std::vector<u8> srcCopy(bytes.begin(), bytes.end());
      if (!stretchPixels(temp, dstW * bpp, dstW, dstH, surface->desc().format, srcCopy,
                         srcWidthPixels * bpp, srcWidthPixels, srcHeightPixels,
                         surface->desc().format)) {
        surface->unlockRect();
        return D3DERR_INVALIDCALL;
      }
    }
    const auto* srcBytes = temp.data();
    for (u32 y = 0; y < dstH; ++y) {
      std::memcpy(static_cast<u8*>(region.data) + static_cast<size_t>(y) * region.pitch,
                  srcBytes + static_cast<size_t>(y) * dstW * bpp, static_cast<size_t>(dstW) * bpp);
    }
    surface->unlockRect();
    return D3D_OK;
  };
  const auto srcBytes = extractRegion(src, srcArea);
  if (srcBytes.empty()) {
    return D3DERR_INVALIDCALL;
  }
  return blitRegion(dst, dstArea, std::span<const u8>(srcBytes.data(), srcBytes.size()),
                    static_cast<u32>(srcWidth), static_cast<u32>(srcHeight));
}

HResult Device::reszDepthResolve(const std::shared_ptr<Surface>& msaaDepth,
                                 const std::shared_ptr<Texture>& intzDest) {
  if (!msaaDepth || !intzDest || !msaaDepth->valid()) {
    return D3D_OK;
  }
  auto intzSurface = intzDest->surfaceLevel(0);
  if (!intzSurface || !intzSurface->valid()) {
    return D3D_OK;
  }
  if (upperDevice_) {
    DepthResolveDesc backendDesc;
    backendDesc.msaaDepth = msaaDepth->handle();
    backendDesc.intzDest = intzSurface->handle();
    upperDevice_->submitDepthResolve(backendDesc);
  }
  return D3D_OK;
}

HResult Device::issueQuery(const std::shared_ptr<Query>& query, bool begin) {
  if (!query) {
    return D3DERR_INVALIDCALL;
  }
  if (query->issueOrdinal_ == std::numeric_limits<u64>::max()) {
    query->failedIssue_ = true;
    return D3DERR_DEVICELOST;
  }
  const bool gpuOcclusion =
      upperDevice_ && query->type() == QueryType::Occlusion && upperDevice_->usesMetalOcclusion();
  const bool async = upperDevice_ && (upperDevice_->usesAsyncQueryFences() || gpuOcclusion);
  if (async && deviceLost_) return D3DERR_DEVICELOST;
  if (gpuOcclusion) {
    try {
      auto next = std::make_shared<query::OcclusionScope>();
      if (activeGpuOcclusionScope_) {
        for (std::size_t i = 0; i < activeGpuOcclusionScope_->count; ++i) {
          const auto& result = activeGpuOcclusionScope_->results[i];
          if (result != query->occlusionResult_ &&
              !result->abandoned.load(std::memory_order_acquire))
            next->results[next->count++] = result;
        }
      }
      auto result = query->occlusionResult_;
      if (begin || !result || result->epoch != queryDeviceEpoch_) {
        result = std::make_shared<query::OcclusionResult>(
            query->identity_, query->issueOrdinal_ + 1, queryDeviceEpoch_);
      }
      if (begin) {
        if (next->count == query::OcclusionScope::capacity) {
          query->failedIssue_ = true;
          return E_OUTOFMEMORY;
        }
        next->results[next->count++] = result;
      }
      query::OcclusionScopeRef scope = next->count ? next : nullptr;
      if (!upperDevice_->setOcclusionScope(scope)) {
        query->failedIssue_ = true;
        return D3DERR_DEVICELOST;
      }
      activeGpuOcclusionScope_ = std::move(scope);
      query->occlusionResult_ = std::move(result);
    } catch (...) {
      query->failedIssue_ = true;
      return E_OUTOFMEMORY;
    }
  }
  ++submittedSequenceId_;
  DXMT9_ASSERT(submittedSequenceId_ >= completedSequenceId_);
  if (begin) {
    query->begin(submittedSequenceId_);
    if (query->type() == QueryType::Occlusion && !gpuOcclusion) {
      activeOcclusionQuery_ = query;
      activeOcclusionCount_ = 0;
    }
  } else {
    query->end(submittedSequenceId_);
    if (query->type() == QueryType::Occlusion && !gpuOcclusion) {
      query->resolve(activeOcclusionCount_);
      activeOcclusionQuery_.reset();
    } else if (query->type() == QueryType::Timestamp) {
      query->resolve(submittedSequenceId_);
    }
  }
  query->issueDeviceEpoch_ = queryDeviceEpoch_;
  if (async && !begin && query->type() != QueryType::TimestampFreq &&
      query->type() != QueryType::TimestampDisjoint) {
    query->backendFence_ = upperDevice_->publishQueryEnd();
    query->failedIssue_ = !query->backendFence_.valid();
  }
  const auto result = query->failedIssue_ ? D3DERR_DEVICELOST : D3D_OK;
  if (querydiag::enabled()) {
    querydiag::issue(*query, begin, async, result,
                     upperDevice_ ? upperDevice_->queryProgress() : query::Progress{});
  }
  return result;
}

HResult Device::setRenderState(u32 key, u32 value) {
  ensureTestState().renderStates.set(key, value);
  if (key == RS_SCISSOR_TEST_ENABLE) {
    ensureTestState().scissorEnabled = value != 0;
  }
  return D3D_OK;
}

u32 Device::getRenderState(u32 key) const {
  if (auto it = ensureTestState().renderStates.find(key);
      it != ensureTestState().renderStates.end()) {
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
  ensureTestState().textureStageStates[stage].set(key, value);
  return D3D_OK;
}

u32 Device::getTextureStageState(u32 stage, u32 key) const {
  if (stage >= kMaxTextureStages) {
    return 0;
  }
  const auto& map = ensureTestState().textureStageStates[stage];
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
  ensureTestState().samplerStates[sampler].set(key, value);
  return D3D_OK;
}

u32 Device::getSamplerState(u32 sampler, u32 key) const {
  if (sampler >= kMaxSamplers) {
    return 0;
  }
  const auto& map = ensureTestState().samplerStates[sampler];
  if (auto it = map.find(key); it != map.end()) {
    return it->second;
  }
  return 0;
}

HResult Device::setTransform(u32 key, const Matrix4x4& matrix) {
  ensureTestState().transforms.set(key, matrix);
  return D3D_OK;
}

HResult Device::setLight(u32 index, const Light& light) {
  if (index >= kMaxLights) {
    return D3DERR_INVALIDCALL;
  }
  ensureTestState().lights[index] = light;
  return D3D_OK;
}

HResult Device::lightEnable(u32 index, bool enable) {
  if (index >= kMaxLights) {
    return D3DERR_INVALIDCALL;
  }
  ensureTestState().lightEnabled[index] = enable;
  ensureTestState().lights[index].enabled = enable;
  return D3D_OK;
}

HResult Device::setMaterial(const Material& material) {
  ensureTestState().material = material;
  return D3D_OK;
}

HResult Device::setTexture(u32 stage, std::shared_ptr<Texture> texture) {
  if (stage >= kMaxTextures) {
    return D3DERR_INVALIDCALL;
  }
  if (stage < kMaxTextureStages) {
    const u32 type = texture ? static_cast<u32>(texture->desc().type) : 0u;
    ensureTestState().textureStageStates[stage].set(TSS_TEXTURE_TYPE, type);
  }
  ensureTestState().textures[stage] = std::move(texture);
  return D3D_OK;
}

HResult Device::setStreamSource(u32 stream, std::shared_ptr<Buffer> buffer, u32 offset,
                                u32 stride) {
  if (stream >= kMaxStreams) {
    return D3DERR_INVALIDCALL;
  }
  if (ensureTestState().streamBuffers[stream] == buffer &&
      ensureTestState().streamOffsets[stream] == offset &&
      ensureTestState().streamStrides[stream] == stride) {
    return D3D_OK;
  }
  ensureTestState().streamBuffers[stream] = std::move(buffer);
  ensureTestState().streamOffsets[stream] = offset;
  ensureTestState().streamStrides[stream] = stride;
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
  if (ensureTestState().streamFrequencies[stream] == frequency) {
    return D3D_OK;
  }
  ensureTestState().streamFrequencies[stream] = frequency;
  return D3D_OK;
}

HResult Device::setIndices(std::shared_ptr<Buffer> buffer, IndexType indexType) {
  if (ensureTestState().indexBuffer == buffer && ensureTestState().indexType == indexType) {
    return D3D_OK;
  }
  ensureTestState().indexBuffer = std::move(buffer);
  ensureTestState().indexType = indexType;
  return D3D_OK;
}

HResult Device::setFVF(u32 fvf) {
  ensureTestState().fvf = fvf;
  ensureTestState().vertexDecl.fvf = fvf;
  ensureTestState().vertexDecl.elements.clear();
  return D3D_OK;
}

HResult Device::setVertexDeclaration(std::vector<VertexElement> elements) {
  ensureTestState().vertexDecl.elements = std::move(elements);
  ensureTestState().vertexDecl.fvf = ensureTestState().fvf;
  return D3D_OK;
}

HResult Device::setVertexShader(const ShaderRef& shader) {
  ensureTestState().vertexShader = shader;
  if (ensureTestState().vertexShader.hash == 0) {
    ensureTestState().vertexShader.hash = hashShaderRefForState(ensureTestState().vertexShader);
  }
  return D3D_OK;
}

HResult Device::setPixelShader(const ShaderRef& shader) {
  ensureTestState().pixelShader = shader;
  if (ensureTestState().pixelShader.hash == 0) {
    ensureTestState().pixelShader.hash = hashShaderRefForState(ensureTestState().pixelShader);
  }
  return D3D_OK;
}

HResult Device::setClipPlane(u32 index, const ClipPlane& plane) {
  if (index >= kMaxClipPlanes) {
    return D3DERR_INVALIDCALL;
  }
  ensureTestState().clipPlanes[index] = plane;
  return D3D_OK;
}

HResult Device::setViewport(const Viewport& viewport) {
  if (viewport.width == 0 || viewport.height == 0 || !std::isfinite(viewport.minZ) ||
      !std::isfinite(viewport.maxZ) || viewport.minZ < 0.0f || viewport.maxZ > 1.0f ||
      viewport.minZ > viewport.maxZ) {
    return D3DERR_INVALIDCALL;
  }
  ensureTestState().viewport = viewport;
  return D3D_OK;
}

HResult Device::setScissorRect(const Rect& rect) {
  ensureTestState().scissorRect = rect;
  return D3D_OK;
}

HResult Device::setRenderTarget(u32 index, std::shared_ptr<Surface> surface) {
  if (index >= kMaxRenderTargets) {
    return D3DERR_INVALIDCALL;
  }
  ensureTestState().renderTargets[index] =
      surface
          ? RenderTargetAttachment{surface->handle(), surface->level(), surface->multiSampleCount()}
          : RenderTargetAttachment{};
  if (index == 0 && surface) {
    const auto& desc = surface->desc();
    const u32 width = std::max(1u, desc.width);
    const u32 height = std::max(1u, desc.height);
    ensureTestState().viewport = {0, 0, width, height, 0.0f, 1.0f};
    ensureTestState().scissorRect = {0, 0, static_cast<i32>(width), static_cast<i32>(height)};
  }
  return D3D_OK;
}

HResult Device::setDepthStencilSurface(std::shared_ptr<Surface> surface) {
  ensureTestState().depthStencil =
      surface
          ? RenderTargetAttachment{surface->handle(), surface->level(), surface->multiSampleCount()}
          : RenderTargetAttachment{};
  return D3D_OK;
}

HResult Device::beginScene() {
  if (ensureTestState().inScene) {
    return D3DERR_INVALIDCALL;
  }
  ensureTestState().inScene = true;
  return D3D_OK;
}

HResult Device::endScene() {
  if (!ensureTestState().inScene) {
    return D3DERR_INVALIDCALL;
  }
  ensureTestState().inScene = false;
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
      snapshot.colorAttachments = ensureTestState().renderTargets;
    }
  }
  if ((snapshot.clearDepth || snapshot.clearStencil) && !snapshot.depthStencil.handle) {
    snapshot.depthStencil = ensureTestState().depthStencil;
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
  DXMT9_ASSERT(submittedSequenceId_ >= completedSequenceId_);
  return D3D_OK;
}

}  // namespace dxmt9::core
