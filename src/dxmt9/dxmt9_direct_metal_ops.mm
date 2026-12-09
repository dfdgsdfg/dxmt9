#include "dxmt9_direct_metal_backend_internal.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_direct_wire_error.hpp"
#include "dxmt9_direct_wire_query_adapter.hpp"
#include "dxmt9_blit_encoders.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace dxmt9::direct_wire {
namespace {
std::mutex adapterMutex;
std::unordered_map<const CommandQueue*, DirectQueryIssueAdapter> queryAdapters;
std::unordered_map<const CommandQueue*, DirectPresentDescAdapter> presentAdapters;
std::unordered_map<const CommandQueue*, query::OcclusionScopeRef> activeScopes;

template<typename T>
bool decode(std::span<const std::byte> bytes, T& value) {
  if (bytes.size() < sizeof(T)) return false;
  std::memcpy(&value, bytes.data(), sizeof(T));
  return true;
}
core::Handle handleAt(std::span<const DirectWireHandleRef> handles,
    std::uint32_t index, std::uint32_t kind) {
  return index < handles.size() && handles[index].kind == kind
      ? handles[index].handle : core::Handle{};
}
core::Rect rect(const D9CRect& r) { return {r.left, r.top, r.right, r.bottom}; }
core::Rect fullRect(const resources::SurfaceRecord& s) {
  return {0, 0, static_cast<std::int32_t>(s.desc.width), static_cast<std::int32_t>(s.desc.height)};
}
bool validRect(const core::Rect& r, const resources::SurfaceRecord& s) {
  return r.left >= 0 && r.top >= 0 && r.right > r.left && r.bottom > r.top &&
      std::uint64_t(r.right) <= s.desc.width && std::uint64_t(r.bottom) <= s.desc.height;
}
bool validSurface(const resources::SurfaceRecord* s) {
  return s && s->texture && s->desc.width && s->desc.height &&
      s->desc.width <= std::uint32_t(std::numeric_limits<std::int32_t>::max()) &&
      s->desc.height <= std::uint32_t(std::numeric_limits<std::int32_t>::max());
}
void useSurfaceHeap(id<MTLBlitCommandEncoder> blit, resources::Pool& pool,
    resources::TextureHandleCache& texCache, const resources::SurfaceRecord& s) {
  if (pool.heapManager().usesResidencySet()) return;
  if (auto* t = pool.findTexture(s.aliasTexture.value, texCache); t && t->isHeapBacked && t->heap.handle)
    metal_direct::blitUseHeap(blit, metal_direct::mtlHeap(t->heap));
}
bool copySurface(WMT::CommandBuffer cb, resources::Pool& pool,
    resources::TextureHandleCache& texCache,
    const resources::SurfaceRecord& src, const resources::SurfaceRecord& dst,
    const core::Rect& from, const core::Rect& to, bool resolve = false) {
  if (!validRect(from, src) || !validRect(to, dst) || src.desc.format != dst.desc.format ||
      from.right - from.left != to.right - to.left || from.bottom - from.top != to.bottom - to.top ||
      core::sampleCount(dst.desc.multiSampleType) > 1 ||
      (!resolve && core::sampleCount(src.desc.multiSampleType) > 1) ||
      (resolve && core::sampleCount(src.desc.multiSampleType) > 1 && !src.resolveTexture)) return false;
  bool ok = false;
  @autoreleasepool {
    id<MTLBlitCommandEncoder> blit = [metal_direct::mtlCommandBuffer(cb) blitCommandEncoder];
    if (blit) {
      useSurfaceHeap(blit, pool, texCache, src);
      useSurfaceHeap(blit, pool, texCache, dst);
      id<MTLTexture> srcTex = metal_direct::mtlTexture(
          WMT::Texture{resolve && src.resolveTexture ? src.resolveTexture.handle : src.texture.handle});
      id<MTLTexture> dstTex = metal_direct::mtlTexture(WMT::Texture{dst.texture.handle});
      [blit copyFromTexture:srcTex
                sourceSlice:src.slice
                sourceLevel:src.level
               sourceOrigin:MTLOriginMake(std::uint64_t(from.left), std::uint64_t(from.top), 0)
                 sourceSize:MTLSizeMake(std::uint64_t(from.right - from.left),
                                        std::uint64_t(from.bottom - from.top), 1)
                  toTexture:dstTex
           destinationSlice:dst.slice
           destinationLevel:dst.level
          destinationOrigin:MTLOriginMake(std::uint64_t(to.left), std::uint64_t(to.top), 0)];
      [blit endEncoding];
      ok = true;
    }
  }
  return ok;
}
} // namespace

void registerDirectQueryIssueAdapter(const CommandQueue& q, DirectQueryIssueAdapter a) {
  std::lock_guard lock(adapterMutex);
  queryAdapters[&q] = a;
}
void unregisterDirectQueryIssueAdapter(const CommandQueue& q) noexcept {
  std::lock_guard lock(adapterMutex);
  queryAdapters.erase(&q);
}
DirectQueryIssueAdapter lookupDirectQueryIssueAdapter(const CommandQueue& q) noexcept {
  std::lock_guard lock(adapterMutex);
  const auto i = queryAdapters.find(&q);
  return i == queryAdapters.end() ? DirectQueryIssueAdapter{} : i->second;
}
void registerDirectPresentDescAdapter(const CommandQueue& q, DirectPresentDescAdapter a) {
  std::lock_guard lock(adapterMutex);
  presentAdapters[&q] = a;
}
void unregisterDirectPresentDescAdapter(const CommandQueue& q) noexcept {
  std::lock_guard lock(adapterMutex);
  presentAdapters.erase(&q);
}
DirectPresentDescAdapter lookupDirectPresentDescAdapter(const CommandQueue& q) noexcept {
  std::lock_guard lock(adapterMutex);
  const auto i = presentAdapters.find(&q);
  return i == presentAdapters.end() ? DirectPresentDescAdapter{} : i->second;
}
void setDirectWireActiveOcclusionScope(const CommandQueue& q, query::OcclusionScopeRef scope) {
  std::lock_guard lock(adapterMutex);
  activeScopes[&q] = std::move(scope);
}
query::OcclusionScopeRef getDirectWireActiveOcclusionScope(const CommandQueue& q) {
  std::lock_guard lock(adapterMutex);
  const auto i = activeScopes.find(&q);
  return i == activeScopes.end() ? query::OcclusionScopeRef{} : i->second;
}
void clearDirectWireActiveOcclusionScope(const CommandQueue& q) noexcept {
  std::lock_guard lock(adapterMutex);
  activeScopes.erase(&q);
}

bool MetalDirectBackendOps::emitQueryIssue(std::span<const std::byte> payload,
    std::span<const DirectWireHandleRef> handles, std::uint64_t seq) {
  D9CCommandChunkWireQueryIssue issue{};
  if (failed_ || renderPassOpen_ || !decode(payload, issue)) return logDirectWireFailure(activeSeqId_);
  auto h = handleAt(handles, issue.queryHandleIndex, D9C_CHUNK_HANDLE_KIND_QUERY);
  if (!h || !seq || !ensureActiveCommandBuffer() || !activeCommandBuffer_) return logDirectWireFailure(seq);
  const auto adapter = lookupDirectQueryIssueAdapter(queue_);
  if (!adapter.issue) return logDirectWireFailure(seq);
  auto outcome = adapter.issue(adapter.userdata, h.value, issue.flags, seq);
  if (!outcome.ok) return logDirectWireFailure(seq);
  if (outcome.occlusionScopeChanged) {
    deviceUsesOcclusionQueries_ = true;
    setDirectWireActiveOcclusionScope(queue_, std::move(outcome.activeOcclusionScope));
  }
  activeCbHasEncodedWork_ = true;
  return true;
}

InPassQueryResult MetalDirectBackendOps::tryEmitInPassQueryIssue(
    std::span<const std::byte> payload,
    std::span<const DirectWireHandleRef> handles, std::uint64_t seq) {
  if (!inPassOcclusionEnabled())
    return InPassQueryResult::NeedsPassClose;
  if (failed_ || !renderPassOpen_ || !activeRenderEncoder_)
    return InPassQueryResult::NeedsPassClose;
  if (!activePassHasVisibilityBuffer_ ||
      activePassVisibilityBufferHandle_ != activeCbVisibility_.buffer.handle ||
      !activeCbVisibility_.ptr ||
      activeCbVisibilityNextSlot_ >= kVisibilitySlotsPerBuffer) {
    return InPassQueryResult::NeedsPassClose;
  }
  D9CCommandChunkWireQueryIssue issue{};
  if (!decode(payload, issue)) {
    logDirectWireFailure(activeSeqId_);
    return InPassQueryResult::Failed;
  }
  auto h = handleAt(handles, issue.queryHandleIndex, D9C_CHUNK_HANDLE_KIND_QUERY);
  if (!h || !seq) {
    logDirectWireFailure(seq);
    return InPassQueryResult::Failed;
  }
  const auto adapter = lookupDirectQueryIssueAdapter(queue_);
  if (!adapter.issue) {
    logDirectWireFailure(seq);
    return InPassQueryResult::Failed;
  }
  auto outcome = adapter.issue(adapter.userdata, h.value, issue.flags, seq);
  if (!outcome.ok) {
    logDirectWireFailure(seq);
    return InPassQueryResult::Failed;
  }
  if (outcome.occlusionScopeChanged) {
    deviceUsesOcclusionQueries_ = true;
    auto scope = outcome.activeOcclusionScope;
    setDirectWireActiveOcclusionScope(queue_, scope);
    if (scope && scope->count) {
      const std::size_t slot = activeCbVisibilityNextSlot_++;
      activeCbVisibility_.ptr[slot] = 0;
      [metal_direct::mtlRenderEncoder(activeRenderEncoder_)
          setVisibilityResultMode:MTLVisibilityResultModeCounting
                           offset:slot * sizeof(std::uint64_t)];
      for (std::size_t i = 0; i < scope->count; ++i)
        scope->results[i]->pending.fetch_add(1, std::memory_order_relaxed);
      occlusionContributions_.push_back(
          {std::move(scope), &activeCbVisibility_.ptr[slot]});
    } else {
      [metal_direct::mtlRenderEncoder(activeRenderEncoder_)
          setVisibilityResultMode:MTLVisibilityResultModeDisabled
                           offset:0];
    }
  }
  return InPassQueryResult::Handled;
}

bool MetalDirectBackendOps::emitReadback(std::span<const std::byte> payload,
    std::span<const DirectWireHandleRef> handles) {
  D9CCommandChunkWireReadback wire{};
  if (failed_ || renderPassOpen_ || !decode(payload, wire)) return logDirectWireFailure(activeSeqId_);
  auto* src = findCachedSurface(handleAt(handles, wire.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE).value);
  auto* dst = findCachedSurface(handleAt(handles, wire.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE).value);
  if (!validSurface(src) || !validSurface(dst) || !ensureActiveCommandBuffer() || !activeCommandBuffer_) return logDirectWireFailure(activeSeqId_);
  // The producer waits on the chunk tail; this copy must not commit a separate
  // CB or publish completion ahead of the direct queue's successful waterline.
  if (!copySurface(activeCommandBuffer_, queue_.pool(), texHandleCache_, *src, *dst, fullRect(*src), fullRect(*dst), true))
    return false;
  activeCbHasEncodedWork_ = true;
  return true;
}

bool MetalDirectBackendOps::emitPresentTail(std::span<const std::byte> payload,
    std::span<const DirectWireHandleRef> handles, std::uint64_t seq, std::uint64_t ordinal) {
  D9CCommandChunkWirePresent wire{};
  if (failed_ || renderPassOpen_ || stagedPresentPending_ || !seq || !ordinal || !decode(payload, wire)) return logDirectWireFailure(seq);
  core::Handle source{};
  const bool legacyNoSource = handles.empty() && wire.sourceHandleIndex == 0;
  if (!legacyNoSource && wire.sourceHandleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) {
    source = handleAt(handles, wire.sourceHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    if (!source || !validSurface(findCachedSurface(source.value))) return logDirectWireFailure(seq);
  }
  const auto adapter = lookupDirectPresentDescAdapter(queue_);
  core::SwapDesc desc{};
  if (!adapter.buildSwapDesc || !adapter.buildSwapDesc(adapter.userdata, wire, source, seq, ordinal, desc) ||
      !desc.presentId || !desc.sourceSurface || !desc.width || !desc.height ||
      !desc.backBufferCount || !desc.maxFrameLatency ||
      !validSurface(findCachedSurface(desc.sourceSurface.value)) ||
      (source && desc.sourceSurface != source)) {
    util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
        "present descriptor invalid seq=%llu ordinal=%llu hwnd=%llu id=%llu source=%llu size=%ux%u buffers=%u latency=%u",
        static_cast<unsigned long long>(seq), static_cast<unsigned long long>(ordinal),
        static_cast<unsigned long long>(wire.hwnd), static_cast<unsigned long long>(desc.presentId.value),
        static_cast<unsigned long long>(desc.sourceSurface.value), desc.width, desc.height,
        desc.backBufferCount, desc.maxFrameLatency);
    return logDirectWireFailure(seq);
  }
  stagedPresentPayload_ = std::move(desc);
  stagedPresentPending_ = true;
  activeChunkHasPresent_ = true;
  activeSeqId_ = seq;
  return true;
}

bool MetalDirectBackendOps::emitSurfaceOp(std::uint32_t type,
    std::span<const std::byte> payload, std::span<const DirectWireHandleRef> handles) {
  if (failed_ || renderPassOpen_) return logDirectWireFailure(activeSeqId_);
  auto& pool = queue_.pool();
  auto surface = [&](std::uint32_t i) {
    return findCachedSurface(handleAt(handles, i, D9C_CHUNK_HANDLE_KIND_SURFACE).value);
  };
  auto texture = [&](std::uint32_t i) {
    return findCachedTexture(handleAt(handles, i, D9C_CHUNK_HANDLE_KIND_TEXTURE).value);
  };
  auto ready = [&] { return ensureActiveCommandBuffer() && bool(activeCommandBuffer_); };
  if (type == D9C_COMMAND_RECORD_GENERATE_MIPMAPS) {
    D9CCommandChunkWireGenerateMipmaps w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    auto h = handleAt(handles, w.textureHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
    if (!h || !ready() || !encoders::encodeGenerateMipmaps(activeCommandBuffer_, pool, {h}))
      return false;
    activeCbHasEncodedWork_ = true;
    return true;
  }
  if (type == D9C_COMMAND_RECORD_UPDATE_TEXTURE) {
    D9CCommandChunkWireUpdateTexture w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    auto* src = texture(w.srcHandleIndex);
    auto* dst = texture(w.dstHandleIndex);
    if (!src || !dst || !src->texture || !dst->texture || src->desc.format != dst->desc.format ||
        src->desc.type != dst->desc.type || src->desc.width != dst->desc.width ||
        src->desc.height != dst->desc.height || src->desc.depth != dst->desc.depth ||
        !src->desc.levels || !dst->desc.levels || src->desc.levels > 32 || dst->desc.levels > 32 ||
        !ready()) return logDirectWireFailure(activeSeqId_);
    bool blitOk = false;
    @autoreleasepool {
      id<MTLBlitCommandEncoder> blit =
          [metal_direct::mtlCommandBuffer(activeCommandBuffer_) blitCommandEncoder];
      if (blit) {
        if (!pool.heapManager().usesResidencySet()) {
          if (src->isHeapBacked && src->heap.handle)
            metal_direct::blitUseHeap(blit, metal_direct::mtlHeap(src->heap));
          if (dst->isHeapBacked && dst->heap.handle)
            metal_direct::blitUseHeap(blit, metal_direct::mtlHeap(dst->heap));
        }
        id<MTLTexture> from = metal_direct::mtlTexture(WMT::Texture{src->texture.handle});
        id<MTLTexture> to = metal_direct::mtlTexture(WMT::Texture{dst->texture.handle});
        const auto levels = std::min({src->desc.levels, dst->desc.levels,
            src->physicalMipLevels, dst->physicalMipLevels});
        const auto slices = src->desc.type == core::TextureType::Cube ? 6u : 1u;
        for (std::uint32_t s = 0; s < slices; ++s)
          for (std::uint32_t l = 0; l < levels; ++l)
            [blit copyFromTexture:from
                      sourceSlice:s
                      sourceLevel:l
                     sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(std::max(1u, src->desc.width >> l),
                                              std::max(1u, src->desc.height >> l),
                                              std::max(1u, src->desc.depth >> l))
                        toTexture:to
                 destinationSlice:s
                 destinationLevel:l
                destinationOrigin:MTLOriginMake(0, 0, 0)];
        [blit endEncoding];
        blitOk = true;
      }
    }
    if (!blitOk) return logDirectWireFailure(activeSeqId_);
    activeCbHasEncodedWork_ = true;
    if (dst->desc.usage & core::UsageAutoGenMipmap)
      return encoders::encodeGenerateMipmaps(activeCommandBuffer_, pool,
          {handleAt(handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE)});
    return true;
  }
  if (type == D9C_COMMAND_RECORD_UPDATE_SURFACE) {
    D9CCommandChunkWireUpdateSurface w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    auto* src = surface(w.srcHandleIndex); auto* dst = surface(w.dstHandleIndex);
    if (!validSurface(src) || !validSurface(dst)) return logDirectWireFailure(activeSeqId_);
    auto from = w.hasSrcRect ? rect(w.srcRect) : core::Rect{0, 0,
        std::int32_t(std::min(src->desc.width, dst->desc.width)),
        std::int32_t(std::min(src->desc.height, dst->desc.height))};
    if (!validRect(from, *src)) return logDirectWireFailure(activeSeqId_);
    const std::int64_t x = w.hasDstPoint ? w.dstPoint.left : 0;
    const std::int64_t y = w.hasDstPoint ? w.dstPoint.top : 0;
    const auto right = x + from.right - from.left, bottom = y + from.bottom - from.top;
    if (x < 0 || y < 0 || right > dst->desc.width || bottom > dst->desc.height || !ready()) return logDirectWireFailure(activeSeqId_);
    if (!copySurface(activeCommandBuffer_, pool, texHandleCache_, *src, *dst, from,
        {std::int32_t(x), std::int32_t(y), std::int32_t(right), std::int32_t(bottom)}))
      return false;
    activeCbHasEncodedWork_ = true;
    return true;
  }
  if (type == D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE) {
    D9CCommandChunkWireReszDepthResolve w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    auto* src = surface(w.msaaDepthHandleIndex);
    auto* dst = texture(w.intzDestHandleIndex);
    if (!validSurface(src) || !dst || !dst->texture || !src->desc.depthStencil ||
        dst->desc.type != core::TextureType::TwoD ||
        !convert::formatHasDepthAspect(src->desc.format) || !convert::formatHasDepthAspect(dst->desc.format) ||
        core::sampleCount(src->desc.multiSampleType) <= 1 ||
        src->desc.width != dst->desc.width || src->desc.height != dst->desc.height || !ready()) return logDirectWireFailure(activeSeqId_);
    bool ok = false;
    @autoreleasepool {
      MTLRenderPassDescriptor* desc = [[MTLRenderPassDescriptor alloc] init];
      if (desc) {
        desc.depthAttachment.texture = metal_direct::mtlTexture(WMT::Texture{src->texture.handle});
        desc.depthAttachment.loadAction = MTLLoadActionLoad;
        desc.depthAttachment.storeAction = MTLStoreActionStoreAndMultisampleResolve;
        desc.depthAttachment.resolveTexture = metal_direct::mtlTexture(WMT::Texture{dst->texture.handle});
        desc.depthAttachment.depthResolveFilter = MTLMultisampleDepthResolveFilterSample0;
        id<MTLRenderCommandEncoder> encoder =
            [metal_direct::mtlCommandBuffer(activeCommandBuffer_) renderCommandEncoderWithDescriptor:desc];
        [desc release];
        if (encoder) {
          [encoder endEncoding];
          activeCbHasEncodedWork_ = true;
          ok = true;
        }
      }
    }
    return ok ? true : logDirectWireFailure(activeSeqId_);
  }
  if (type == D9C_COMMAND_RECORD_COLOR_FILL) {
    D9CCommandChunkWireColorFill w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    auto* dst = surface(w.surfaceHandleIndex);
    if (!validSurface(dst) || dst->desc.depthStencil || !ready()) return logDirectWireFailure(activeSeqId_);
    const auto r = w.hasRect ? rect(w.rect) : fullRect(*dst);
    if (!validRect(r, *dst)) return logDirectWireFailure(activeSeqId_);
    constexpr float k = 1.0f / 255.0f;
    core::ColorRGBA color{float((w.colorARGB >> 16) & 255) * k,
        float((w.colorARGB >> 8) & 255) * k, float(w.colorARGB & 255) * k, float(w.colorARGB >> 24) * k};
    auto& archive = queue_.shaderArchive();
    id<MTLTexture> dstTex = metal_direct::mtlTexture(WMT::Texture{dst->texture.handle});
    WMT::RenderPipelineState pipeline{};
    if (w.hasRect) {
      pipeline = queue_.pipelineCache().getOrBuildFillPipeline(WMT::Reference<WMT::Device>(queue_.device()),
          static_cast<WMTPixelFormat>([dstTex pixelFormat]), &archive.reference(), &archive.path(),
          std::max(1u, core::sampleCount(dst->desc.multiSampleType))).get();
      if (!pipeline) return logDirectWireFailure(activeSeqId_);
    }
    bool ok = false;
    @autoreleasepool {
      MTLRenderPassDescriptor* desc = [[MTLRenderPassDescriptor alloc] init];
      if (desc) {
        MTLRenderPassColorAttachmentDescriptor* ca = desc.colorAttachments[0];
        ca.texture = dstTex;
        ca.loadAction = w.hasRect ? MTLLoadActionLoad : MTLLoadActionClear;
        ca.storeAction = static_cast<MTLStoreAction>(
            encoders::clearColorStoreAction(bool(dst->resolveTexture)));
        if (dst->resolveTexture) {
          ca.resolveTexture = metal_direct::mtlTexture(WMT::Texture{dst->resolveTexture.handle});
        }
        ca.clearColor = MTLClearColorMake(color.r, color.g, color.b, color.a);
        id<MTLRenderCommandEncoder> encoder =
            [metal_direct::mtlCommandBuffer(activeCommandBuffer_) renderCommandEncoderWithDescriptor:desc];
        [desc release];
        if (encoder) {
          if (w.hasRect) {
            const float rgba[4] = {color.r, color.g, color.b, color.a};
            [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
            [encoder setFragmentBytes:rgba length:sizeof(rgba) atIndex:0];
            [encoder setViewport:MTLViewport{0, 0, double(dst->desc.width), double(dst->desc.height), 0, 1}];
            [encoder setScissorRect:MTLScissorRect{std::uint64_t(r.left), std::uint64_t(r.top),
                std::uint64_t(r.right - r.left), std::uint64_t(r.bottom - r.top)}];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
          }
          [encoder endEncoding];
          activeCbHasEncodedWork_ = true;
          ok = true;
        }
      }
    }
    return ok ? true : logDirectWireFailure(activeSeqId_);
  }
  if (type == D9C_COMMAND_RECORD_STRETCH_RECT) {
    D9CCommandChunkWireStretchRect w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    auto* src = surface(w.srcHandleIndex); auto* dst = surface(w.dstHandleIndex);
    if (!validSurface(src) || !validSurface(dst)) return logDirectWireFailure(activeSeqId_);
    const auto from = w.hasSrcRect ? rect(w.srcRect) : fullRect(*src);
    const auto to = w.hasDstRect ? rect(w.dstRect) : fullRect(*dst);
    if (!validRect(from, *src) || !validRect(to, *dst) || !ready()) return logDirectWireFailure(activeSeqId_);
    if (src->desc.format == dst->desc.format && from.right - from.left == to.right - to.left &&
        from.bottom - from.top == to.bottom - to.top && !src->resolveTexture && !dst->resolveTexture &&
        core::sampleCount(src->desc.multiSampleType) <= 1 && core::sampleCount(dst->desc.multiSampleType) <= 1) {
      if (!copySurface(activeCommandBuffer_, pool, texHandleCache_, *src, *dst, from, to)) return false;
      activeCbHasEncodedWork_ = true;
      return true;
    }
    if (src->desc.depthStencil || dst->desc.depthStencil) return logDirectWireFailure(activeSeqId_);
    core::StretchRectDesc stretch{};
    stretch.source = handleAt(handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    stretch.destination = handleAt(handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    stretch.sourceRect = from; stretch.destinationRect = to; stretch.linear = w.filter == 2;
    stretch.sourceSampleCount = std::max(1u, core::sampleCount(src->desc.multiSampleType));
    stretch.destinationSampleCount = std::max(1u, core::sampleCount(dst->desc.multiSampleType));
    if (stretch.sourceSampleCount > 1 && !src->resolveTexture) return logDirectWireFailure(activeSeqId_);
    auto device = WMT::Reference<WMT::Device>(queue_.device());
    auto& archive = queue_.shaderArchive();
    id<MTLTexture> dstTex = metal_direct::mtlTexture(WMT::Texture{dst->texture.handle});
    auto pipeline = queue_.pipelineCache().getOrBuildStretchPipeline(device, stretch,
        static_cast<WMTPixelFormat>([dstTex pixelFormat]), &archive.reference(), &archive.path()).get();
    if (!pipeline) return logDirectWireFailure(activeSeqId_);
    const std::size_t samplerIdx = stretch.linear ? 1u : 0u;
    auto& cachedSampler = stretchSamplers_[samplerIdx];
    if (!cachedSampler) {
      @autoreleasepool {
        MTLSamplerDescriptor* sDesc = [[MTLSamplerDescriptor alloc] init];
        if (sDesc) {
          const MTLSamplerMinMagFilter f =
              stretch.linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
          sDesc.minFilter = f;
          sDesc.magFilter = f;
          sDesc.mipFilter = MTLSamplerMipFilterNotMipmapped;
          sDesc.maxAnisotropy = 1;
          sDesc.sAddressMode = MTLSamplerAddressModeClampToEdge;
          sDesc.tAddressMode = MTLSamplerAddressModeClampToEdge;
          sDesc.rAddressMode = MTLSamplerAddressModeClampToEdge;
          sDesc.normalizedCoordinates = YES;
          id<MTLSamplerState> samp =
              [metal_direct::mtlDevice(queue_.device()) newSamplerStateWithDescriptor:sDesc];
          [sDesc release];
          cachedSampler = metal_direct::adoptNewRetained<WMT::SamplerState>(samp);
        }
      }
      if (!cachedSampler) return logDirectWireFailure(activeSeqId_);
    }
    bool ok = false;
    @autoreleasepool {
      MTLRenderPassDescriptor* desc = [[MTLRenderPassDescriptor alloc] init];
      if (desc) {
        MTLRenderPassColorAttachmentDescriptor* ca = desc.colorAttachments[0];
        ca.texture = dstTex;
        ca.loadAction = MTLLoadActionLoad;
        ca.storeAction = static_cast<MTLStoreAction>(
            encoders::clearColorStoreAction(bool(dst->resolveTexture)));
        if (dst->resolveTexture) {
          ca.resolveTexture = metal_direct::mtlTexture(WMT::Texture{dst->resolveTexture.handle});
        }
        id<MTLRenderCommandEncoder> encoder =
            [metal_direct::mtlCommandBuffer(activeCommandBuffer_) renderCommandEncoderWithDescriptor:desc];
        [desc release];
        if (encoder) {
          [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
          [encoder setFragmentTexture:metal_direct::mtlTexture(
              WMT::Texture{src->resolveTexture ? src->resolveTexture.handle : src->texture.handle})
                              atIndex:0];
          [encoder setFragmentSamplerState:metal_direct::mtlSampler(
              WMT::SamplerState{cachedSampler.handle})
                                   atIndex:0];
          // The shared fullscreen stretch shader has fixed [0,1] UVs. Map its
          // viewport to the source subrectangle, then clip to the destination; this
          // preserves the existing shader primitive without dropping wire rects.
          const double scaleX = double(to.right - to.left) / (from.right - from.left);
          const double scaleY = double(to.bottom - to.top) / (from.bottom - from.top);
          [encoder setViewport:MTLViewport{to.left - from.left * scaleX, to.top - from.top * scaleY,
              src->desc.width * scaleX, src->desc.height * scaleY, 0, 1}];
          [encoder setScissorRect:MTLScissorRect{std::uint64_t(to.left), std::uint64_t(to.top),
              std::uint64_t(to.right - to.left), std::uint64_t(to.bottom - to.top)}];
          [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
          [encoder endEncoding];
          activeCbHasEncodedWork_ = true;
          ok = true;
        }
      }
    }
    return ok ? true : logDirectWireFailure(activeSeqId_);
  }
  return logDirectWireFailure(activeSeqId_);
}

bool MetalDirectBackendOps::encodeInlineTextureUpload(
    core::TextureHandle handle,
    std::uint32_t level,
    std::uint32_t width,
    std::uint32_t height,
    std::uint32_t depth,
    std::uint32_t pitch,
    std::uint32_t slicePitch,
    std::span<const std::uint8_t> bytes) {
  if (failed_ || !handle) {
    return false;
  }
  auto& pool = queue_.pool();
  auto staged = pool.stageTextureUploadWithOutcome(
      queue_.device(), handle, level, width, height, depth, pitch, slicePitch,
      bytes.data(), bytes.size(), /*forceStagingBlit=*/true);
  if (!staged.staging.has_value()) {
    return staged.destinationPresent && staged.physicalBackingPresent &&
           staged.subresourceValid && bytes.empty();
  }
  if (renderPassOpen_) {
    closeRenderPass();
  }
  if (!ensureActiveCommandBuffer() || !activeCommandBuffer_) {
    return false;
  }
  auto sc = std::move(*staged.staging);
  bool blitOk = false;
  @autoreleasepool {
    id<MTLBlitCommandEncoder> blit =
        [metal_direct::mtlCommandBuffer(activeCommandBuffer_) blitCommandEncoder];
    if (blit) {
      if (!pool.heapManager().usesResidencySet() && sc.destIsHeapBacked && sc.destHeap.handle) {
        metal_direct::blitUseHeap(blit, metal_direct::mtlHeap(sc.destHeap));
      }
      id<MTLTexture> stagingMtl =
          metal_direct::mtlTexture(WMT::Texture{sc.stagingTexture.handle});
      id<MTLTexture> destMtl = metal_direct::mtlTexture(sc.destTexture);
      [blit copyFromTexture:stagingMtl
                sourceSlice:0
                sourceLevel:0
               sourceOrigin:MTLOriginMake(0, 0, 0)
                 sourceSize:MTLSizeMake(sc.width, sc.height, sc.depth)
                  toTexture:destMtl
           destinationSlice:sc.slice
           destinationLevel:sc.mipLevel
          destinationOrigin:MTLOriginMake(0, 0, 0)];
      [blit endEncoding];
      blitOk = true;
    }
  }
  if (!blitOk) {
    return logDirectWireFailure(activeSeqId_);
  }
  if (activeSeqId_ != 0) {
    pool.markTextureUse(handle, activeSeqId_);
  }
  cbInlineStagingCopies_.push_back(std::move(sc));
  activeCbHasEncodedWork_ = true;
  return true;
}

} // namespace dxmt9::direct_wire
