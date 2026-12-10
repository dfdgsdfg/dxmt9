#include "dxmt9_direct_metal_backend_internal.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_direct_wire_error.hpp"
#include "dxmt9_direct_wire_query_adapter.hpp"
#include "dxmt9_blit_encoders.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9/copy_materialization_ledger.hpp"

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
} // namespace

bool MetalDirectBackendOps::copySurfaceWithFence(WMT::CommandBuffer cb,
    const resources::SurfaceRecord& src, const resources::SurfaceRecord& dst,
    const core::Rect& from, const core::Rect& to, bool resolve) {
  if (!validRect(from, src) || !validRect(to, dst) || src.desc.format != dst.desc.format ||
      from.right - from.left != to.right - to.left || from.bottom - from.top != to.bottom - to.top ||
      core::sampleCount(dst.desc.multiSampleType) > 1 ||
      (!resolve && core::sampleCount(src.desc.multiSampleType) > 1) ||
      (resolve && core::sampleCount(src.desc.multiSampleType) > 1 && !src.resolveTexture)) return false;
  auto& pool = queue_.pool();
  bool ok = false;
  id<MTLTexture> srcTex = metal_direct::mtlTexture(
      WMT::Texture{resolve && src.resolveTexture ? src.resolveTexture.handle : src.texture.handle});
  id<MTLTexture> dstTex = metal_direct::mtlTexture(WMT::Texture{dst.texture.handle});
  const std::uint64_t srcOwnerId =
      src.aliasTexture ? src.aliasTexture.value : static_cast<std::uint64_t>(src.texture.handle);
  const std::uint64_t dstOwnerId =
      dst.aliasTexture ? dst.aliasTexture.value : static_cast<std::uint64_t>(dst.texture.handle);
  const auto blitPlan = cbHazardTracker_.planBlit(srcOwnerId, dstOwnerId);
  if (queue_.usesMetal4()) {
    if (@available(macOS 26.0, *)) {
      @autoreleasepool {
        id<MTL4CommandBuffer> cb4 =
            (__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer;
        id<MTL4ComputeCommandEncoder> comp = cb4 ? [cb4 computeCommandEncoder] : nil;
        if (comp) {
          waitMetal4ComputeBarrierPlan((__bridge void*)comp, blitPlan);
          [comp copyFromTexture:srcTex
                    sourceSlice:src.slice
                    sourceLevel:src.level
                   sourceOrigin:MTLOriginMake(std::uint64_t(from.left), std::uint64_t(from.top), 0)
                     sourceSize:MTLSizeMake(std::uint64_t(from.right - from.left),
                                            std::uint64_t(from.bottom - from.top), 1)
                      toTexture:dstTex
               destinationSlice:dst.slice
               destinationLevel:dst.level
              destinationOrigin:MTLOriginMake(std::uint64_t(to.left), std::uint64_t(to.top), 0)];
          activeCbNeedsIntraFenceWait_ = true;
          [comp endEncoding];
          cbHazardTracker_.recordBlit(srcOwnerId, dstOwnerId);
          ok = true;
        }
      }
    }
    return ok;
  }
  @autoreleasepool {
    id<MTLBlitCommandEncoder> blit = [metal_direct::mtlCommandBuffer(cb) blitCommandEncoder];
    if (blit) {
      waitIntraCbFenceBlitPlan((__bridge void*)blit, blitPlan);
      useSurfaceHeap(blit, pool, texHandleCache_, src);
      useSurfaceHeap(blit, pool, texHandleCache_, dst);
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
      updateIntraCbFenceBlit((__bridge void*)blit);
      [blit endEncoding];
      cbHazardTracker_.recordBlit(srcOwnerId, dstOwnerId);
      ok = true;
    }
  }
  return ok;
}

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
  if (!h || !seq || !ensureActiveCommandBuffer()) return logDirectWireFailure(seq);
  const auto adapter = cachedQueryAdapter_.issue
      ? cachedQueryAdapter_
      : lookupDirectQueryIssueAdapter(queue_);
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
  if (failed_ || !renderPassOpen_ ||
      (!activeRenderEncoder_ && !activeMetal4RenderEncoder_))
    return InPassQueryResult::NeedsPassClose;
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
  const auto adapter = cachedQueryAdapter_.issue
      ? cachedQueryAdapter_
      : lookupDirectQueryIssueAdapter(queue_);
  if (!adapter.issue) {
    logDirectWireFailure(seq);
    return InPassQueryResult::Failed;
  }
  // EVENT and TIMESTAMP queries do not touch the render-pass visibility
  // result buffer, so they never need to split an open render pass.
  const bool needsVisibilityBuffer =
      !adapter.isOcclusionQuery || adapter.isOcclusionQuery(adapter.userdata, h.value);
  if (needsVisibilityBuffer &&
      (!activePassHasVisibilityBuffer_ ||
       activePassVisibilityBufferHandle_ != activeCbVisibility_.buffer.handle ||
       !activeCbVisibility_.ptr ||
       activeCbVisibilityNextSlot_ >= kVisibilitySlotsPerBuffer)) {
    return InPassQueryResult::NeedsPassClose;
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
      if (activeMetal4RenderEncoder_) {
        if (@available(macOS 26.0, *)) {
          [(__bridge id<MTL4RenderCommandEncoder>)activeMetal4RenderEncoder_
              setVisibilityResultMode:MTLVisibilityResultModeCounting
                               offset:slot * sizeof(std::uint64_t)];
        }
      } else {
        [metal_direct::mtlRenderEncoder(activeRenderEncoder_)
            setVisibilityResultMode:MTLVisibilityResultModeCounting
                             offset:slot * sizeof(std::uint64_t)];
      }
      for (std::size_t i = 0; i < scope->count; ++i)
        scope->results[i]->pending.fetch_add(1, std::memory_order_relaxed);
      occlusionContributions_.push_back(
          {std::move(scope), &activeCbVisibility_.ptr[slot]});
    } else {
      if (activeMetal4RenderEncoder_) {
        if (@available(macOS 26.0, *)) {
          [(__bridge id<MTL4RenderCommandEncoder>)activeMetal4RenderEncoder_
              setVisibilityResultMode:MTLVisibilityResultModeDisabled
                               offset:0];
        }
      } else {
        [metal_direct::mtlRenderEncoder(activeRenderEncoder_)
            setVisibilityResultMode:MTLVisibilityResultModeDisabled
                             offset:0];
      }
    }
  }
  return InPassQueryResult::Handled;
}

bool MetalDirectBackendOps::emitReadback(std::span<const std::byte> payload,
    std::span<const DirectWireHandleRef> handles) {
  D9CCommandChunkWireReadback wire{};
  if (failed_ || renderPassOpen_ || !decode(payload, wire)) return logDirectWireFailure(activeSeqId_);
  const auto srcH = handleAt(handles, wire.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
  const auto dstH = handleAt(handles, wire.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
  auto* src = findCachedSurface(srcH.value);
  auto* dst = findCachedSurface(dstH.value);
  if (!validSurface(src) || !validSurface(dst) || !ensureActiveCommandBuffer()) return logDirectWireFailure(activeSeqId_);
  auto& pool = queue_.pool();
  if (src->isMemoryless && !src->resolveTexture) {
    if (!pool.promoteMemorylessSurfaceToPrivate(queue_.device(), queue_.limits(), srcH, activeSeqId_)) {
      return logDirectWireFailure(activeSeqId_);
    }
    src = findCachedSurface(srcH.value);
  }
  if (dst->isMemoryless) {
    if (!pool.promoteMemorylessSurfaceToPrivate(queue_.device(), queue_.limits(), dstH, activeSeqId_)) {
      return logDirectWireFailure(activeSeqId_);
    }
    dst = findCachedSurface(dstH.value);
  }
  if (!validSurface(src) || !validSurface(dst)) return logDirectWireFailure(activeSeqId_);
  // The producer waits on the chunk tail; this copy must not commit a separate
  // CB or publish completion ahead of the direct queue's successful waterline.
  if (!copySurfaceWithFence(activeCommandBuffer_, *src, *dst, fullRect(*src), fullRect(*dst), true))
    return false;
  pool.updateSurfaceUndefinedAspectMask(dstH, 1u, 0u);
  activeCbHasEncodedWork_ = true;
  return true;
}

void MetalDirectBackendOps::notifyPresentDiscard(core::Handle autoDepthStencil,
    bool discardBackbuffer, bool discardDepthStencil) {
  auto& pool = queue_.pool();
  if (discardBackbuffer && stagedPresentPending_ && stagedPresentPayload_.sourceSurface) {
    pool.updateSurfaceUndefinedAspectMask(stagedPresentPayload_.sourceSurface, 0u, 1u);
  }
  if (discardDepthStencil && autoDepthStencil) {
    pool.updateSurfaceUndefinedAspectMask(autoDepthStencil, 0u, 2u | 4u);
  }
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
  const auto adapter = cachedPresentAdapter_.buildSwapDesc
      ? cachedPresentAdapter_
      : lookupDirectPresentDescAdapter(queue_);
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
  const bool useMetal4 = queue_.usesMetal4();
  auto ready = [&] { return ensureActiveCommandBuffer(); };
  if (type == D9C_COMMAND_RECORD_GENERATE_MIPMAPS) {
    D9CCommandChunkWireGenerateMipmaps w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    auto h = handleAt(handles, w.textureHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
    if (!h || !ready()) return logDirectWireFailure(activeSeqId_);
    if (useMetal4) {
      auto* record = pool.findTexture(h.value);
      if (!record || !record->texture) return logDirectWireFailure(activeSeqId_);
      if (record->physicalMipLevels > 1u) {
        bool ok = false;
        if (@available(macOS 26.0, *)) {
          @autoreleasepool {
            id<MTL4CommandBuffer> cb4 =
                (__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer;
            id<MTL4ComputeCommandEncoder> comp = cb4 ? [cb4 computeCommandEncoder] : nil;
            if (comp) {
              const auto mipPlan = cbHazardTracker_.planBlit(h.value, h.value);
              waitMetal4ComputeBarrierPlan((__bridge void*)comp, mipPlan);
              [comp generateMipmapsForTexture:
                  metal_direct::mtlTexture(WMT::Texture{record->texture.handle})];
              activeCbNeedsIntraFenceWait_ = true;
              [comp endEncoding];
              cbHazardTracker_.recordBlit(h.value, h.value);
              ok = true;
            }
          }
        }
        if (!ok) return logDirectWireFailure(activeSeqId_);
      }
      activeCbHasEncodedWork_ = true;
      return true;
    }
    const auto mipPlan = cbHazardTracker_.planBlit(h.value, h.value);
    bool updatedFence = false;
    if (!encoders::encodeGenerateMipmaps(
            activeCommandBuffer_, pool, {h}, ensureIntraCbFenceRaw(),
            mipPlan.waitNeeded, &updatedFence))
      return false;
    if (updatedFence) {
      activeCbNeedsIntraFenceWait_ = true;
      cbHazardTracker_.recordBlit(h.value, h.value);
    }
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
    id<MTLTexture> from = metal_direct::mtlTexture(WMT::Texture{src->texture.handle});
    id<MTLTexture> to = metal_direct::mtlTexture(WMT::Texture{dst->texture.handle});
    const auto levels = std::min({src->desc.levels, dst->desc.levels,
        src->physicalMipLevels, dst->physicalMipLevels});
    const auto slices = src->desc.type == core::TextureType::Cube ? 6u : 1u;
    const auto srcTexH = handleAt(handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
    const auto dstTexH = handleAt(handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
    const auto updPlan = cbHazardTracker_.planBlit(srcTexH.value, dstTexH.value);
    const bool needAutoGenMip =
        (dst->desc.usage & core::UsageAutoGenMipmap) != 0u && dst->physicalMipLevels > 1u;
    bool metal4GeneratedMips = false;
    if (useMetal4) {
      if (@available(macOS 26.0, *)) {
        @autoreleasepool {
          id<MTL4CommandBuffer> cb4 =
              (__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer;
          id<MTL4ComputeCommandEncoder> comp = cb4 ? [cb4 computeCommandEncoder] : nil;
          if (comp) {
            waitMetal4ComputeBarrierPlan((__bridge void*)comp, updPlan);
            for (std::uint32_t s = 0; s < slices; ++s)
              for (std::uint32_t l = 0; l < levels; ++l)
                [comp copyFromTexture:from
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
            if (needAutoGenMip) {
              // Reuse the same MTL4ComputeCommandEncoder with an intra-encoder
              // blit->blit barrier instead of closing and opening a second encoder.
              [comp barrierAfterEncoderStages:MTLStageBlit
                           beforeEncoderStages:MTLStageBlit
                             visibilityOptions:MTL4VisibilityOptionDevice];
              [comp generateMipmapsForTexture:to];
              metal4GeneratedMips = true;
            }
            activeCbNeedsIntraFenceWait_ = true;
            [comp endEncoding];
            cbHazardTracker_.recordBlit(srcTexH.value, dstTexH.value);
            blitOk = true;
          }
        }
      }
    } else {
      @autoreleasepool {
        id<MTLBlitCommandEncoder> blit =
            [metal_direct::mtlCommandBuffer(activeCommandBuffer_) blitCommandEncoder];
        if (blit) {
          waitIntraCbFenceBlitPlan((__bridge void*)blit, updPlan);
          if (!pool.heapManager().usesResidencySet()) {
            if (src->isHeapBacked && src->heap.handle)
              metal_direct::blitUseHeap(blit, metal_direct::mtlHeap(src->heap));
            if (dst->isHeapBacked && dst->heap.handle)
              metal_direct::blitUseHeap(blit, metal_direct::mtlHeap(dst->heap));
          }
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
          updateIntraCbFenceBlit((__bridge void*)blit);
          [blit endEncoding];
          cbHazardTracker_.recordBlit(srcTexH.value, dstTexH.value);
          blitOk = true;
        }
      }
    }
    if (!blitOk) return logDirectWireFailure(activeSeqId_);
    activeCbHasEncodedWork_ = true;
    if ((dst->desc.usage & core::UsageAutoGenMipmap) && !metal4GeneratedMips) {
      if (!useMetal4) {
        const auto mipPlan = cbHazardTracker_.planBlit(dstTexH.value, dstTexH.value);
        bool updatedFence = false;
        if (!encoders::encodeGenerateMipmaps(
                activeCommandBuffer_, pool, {dstTexH},
                ensureIntraCbFenceRaw(), mipPlan.waitNeeded, &updatedFence)) {
          return false;
        }
        if (updatedFence) {
          activeCbNeedsIntraFenceWait_ = true;
          cbHazardTracker_.recordBlit(dstTexH.value, dstTexH.value);
        }
      }
    }
    return true;
  }
  if (type == D9C_COMMAND_RECORD_UPDATE_SURFACE) {
    D9CCommandChunkWireUpdateSurface w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    const auto srcH = handleAt(handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    const auto dstH = handleAt(handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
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
    if (src->isMemoryless) {
      if (!pool.promoteMemorylessSurfaceToPrivate(queue_.device(), queue_.limits(), srcH, activeSeqId_))
        return logDirectWireFailure(activeSeqId_);
      src = surface(w.srcHandleIndex);
    }
    if (dst->isMemoryless) {
      if (!pool.promoteMemorylessSurfaceToPrivate(queue_.device(), queue_.limits(), dstH, activeSeqId_))
        return logDirectWireFailure(activeSeqId_);
      dst = surface(w.dstHandleIndex);
    }
    if (!copySurfaceWithFence(activeCommandBuffer_, *src, *dst, from,
        {std::int32_t(x), std::int32_t(y), std::int32_t(right), std::int32_t(bottom)}))
      return false;
    pool.updateSurfaceUndefinedAspectMask(dstH, 1u, 0u);
    activeCbHasEncodedWork_ = true;
    return true;
  }
  if (type == D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE) {
    D9CCommandChunkWireReszDepthResolve w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    const auto srcH = handleAt(handles, w.msaaDepthHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    const auto dstH = handleAt(handles, w.intzDestHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
    auto* src = surface(w.msaaDepthHandleIndex);
    auto* dst = texture(w.intzDestHandleIndex);
    if (!validSurface(src) || !dst || !dst->texture || !src->desc.depthStencil ||
        dst->desc.type != core::TextureType::TwoD ||
        !convert::formatHasDepthAspect(src->desc.format) || !convert::formatHasDepthAspect(dst->desc.format) ||
        core::sampleCount(src->desc.multiSampleType) <= 1 ||
        src->desc.width != dst->desc.width || src->desc.height != dst->desc.height || !ready()) return logDirectWireFailure(activeSeqId_);
    if (src->isMemoryless) {
      if (!pool.promoteMemorylessSurfaceToPrivate(queue_.device(), queue_.limits(), srcH, activeSeqId_))
        return logDirectWireFailure(activeSeqId_);
      src = surface(w.msaaDepthHandleIndex);
      if (!validSurface(src)) return logDirectWireFailure(activeSeqId_);
    }
    bool ok = false;
    if (useMetal4) {
      if (@available(macOS 26.0, *)) {
        @autoreleasepool {
          MTL4RenderPassDescriptor* desc4 = [[MTL4RenderPassDescriptor alloc] init];
          if (desc4) {
            desc4.depthAttachment.texture = metal_direct::mtlTexture(WMT::Texture{src->texture.handle});
            desc4.depthAttachment.loadAction = MTLLoadActionLoad;
            desc4.depthAttachment.storeAction = MTLStoreActionStoreAndMultisampleResolve;
            desc4.depthAttachment.resolveTexture = metal_direct::mtlTexture(WMT::Texture{dst->texture.handle});
            desc4.depthAttachment.depthResolveFilter = MTLMultisampleDepthResolveFilterSample0;
            id<MTL4CommandBuffer> cb4 =
                (__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer;
            id<MTL4RenderCommandEncoder> encoder =
                [cb4 renderCommandEncoderWithDescriptor:desc4];
            [desc4 release];
            if (encoder) {
              const std::array<std::uint64_t, 2> reszWrites{
                  resolveOwningTextureId(srcH), dstH.value};
              const auto reszPlan = cbHazardTracker_.planRenderPass(
                  reszWrites, {}, false, false);
              waitMetal4RenderBarrierPlan((__bridge void*)encoder, reszPlan);
              activeCbNeedsIntraFenceWait_ = true;
              [encoder endEncoding];
              cbHazardTracker_.recordRenderPass(reszWrites, {}, false, false);
              pool.updateSurfaceUndefinedAspectMask(srcH, 2u, 0u);
              activeCbHasEncodedWork_ = true;
              ok = true;
            }
          }
        }
      }
    } else {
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
            const std::array<std::uint64_t, 2> reszWrites{
                resolveOwningTextureId(srcH), dstH.value};
            const auto reszPlan = cbHazardTracker_.planRenderPass(
                reszWrites, {}, false, false);
            waitIntraCbFenceRenderPlan((__bridge void*)encoder, reszPlan);
            updateIntraCbFenceRender((__bridge void*)encoder);
            [encoder endEncoding];
            cbHazardTracker_.recordRenderPass(reszWrites, {}, false, false);
            pool.updateSurfaceUndefinedAspectMask(srcH, 2u, 0u);
            activeCbHasEncodedWork_ = true;
            ok = true;
          }
        }
      }
    }
    return ok ? true : logDirectWireFailure(activeSeqId_);
  }
  if (type == D9C_COMMAND_RECORD_COLOR_FILL) {
    D9CCommandChunkWireColorFill w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    const auto dstH = handleAt(handles, w.surfaceHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    auto* dst = surface(w.surfaceHandleIndex);
    if (!validSurface(dst) || dst->desc.depthStencil || !ready()) return logDirectWireFailure(activeSeqId_);
    const auto r = w.hasRect ? rect(w.rect) : fullRect(*dst);
    if (!validRect(r, *dst)) return logDirectWireFailure(activeSeqId_);
    const bool fullRectFill = !w.hasRect ||
        (r.left == 0 && r.top == 0 &&
         std::uint32_t(r.right) == dst->desc.width &&
         std::uint32_t(r.bottom) == dst->desc.height);
    if (dst->isMemoryless) {
      if (!pool.promoteMemorylessSurfaceToPrivate(queue_.device(), queue_.limits(), dstH, activeSeqId_))
        return logDirectWireFailure(activeSeqId_);
      dst = surface(w.surfaceHandleIndex);
      if (!validSurface(dst)) return logDirectWireFailure(activeSeqId_);
    }
    constexpr float k = 1.0f / 255.0f;
    core::ColorRGBA color{float((w.colorARGB >> 16) & 255) * k,
        float((w.colorARGB >> 8) & 255) * k, float(w.colorARGB & 255) * k, float(w.colorARGB >> 24) * k};
    auto& archive = queue_.shaderArchive();
    id<MTLTexture> dstTex = metal_direct::mtlTexture(WMT::Texture{dst->texture.handle});
    WMT::RenderPipelineState pipeline{};
    if (!fullRectFill) {
      pipeline = queue_.pipelineCache().getOrBuildFillPipeline(WMT::Reference<WMT::Device>(queue_.device()),
          static_cast<WMTPixelFormat>([dstTex pixelFormat]), &archive.reference(), &archive.path(),
          std::max(1u, core::sampleCount(dst->desc.multiSampleType))).get();
      if (!pipeline) return logDirectWireFailure(activeSeqId_);
    }
    bool ok = false;
    if (useMetal4) {
      if (@available(macOS 26.0, *)) {
        @autoreleasepool {
          std::uint64_t rgbaAddr = 0u;
          if (!fullRectFill) {
            WMT::Buffer rgbaBuf{};
            std::uint64_t rgbaOff = 0u;
            std::byte* rgbaPtr = nullptr;
            const float rgba[4] = {color.r, color.g, color.b, color.a};
            if (!reserveConstBump(sizeof(rgba), 16u, sizeof(rgba), rgbaBuf, rgbaOff, rgbaPtr) || !rgbaPtr) {
              return logDirectWireFailure(activeSeqId_);
            }
            std::memcpy(rgbaPtr, rgba, sizeof(rgba));
            rgbaAddr = static_cast<std::uint64_t>([metal_direct::mtlBuffer(rgbaBuf) gpuAddress]) + rgbaOff;
          }
          MTL4RenderPassDescriptor* desc4 = [[MTL4RenderPassDescriptor alloc] init];
          if (desc4) {
            MTLRenderPassColorAttachmentDescriptor* ca = desc4.colorAttachments[0];
            ca.texture = dstTex;
            ca.loadAction = fullRectFill ? MTLLoadActionClear : MTLLoadActionLoad;
            ca.storeAction = static_cast<MTLStoreAction>(
                encoders::clearColorStoreAction(bool(dst->resolveTexture)));
            if (dst->resolveTexture) {
              ca.resolveTexture = metal_direct::mtlTexture(WMT::Texture{dst->resolveTexture.handle});
            }
            ca.clearColor = MTLClearColorMake(color.r, color.g, color.b, color.a);
            id<MTL4CommandBuffer> cb4 =
                (__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer;
            id<MTL4RenderCommandEncoder> encoder =
                [cb4 renderCommandEncoderWithDescriptor:desc4];
            [desc4 release];
            if (encoder) {
              const std::uint64_t fillWriteId = resolveOwningTextureId(dstH);
              const auto fillPlan = cbHazardTracker_.planRenderPass(
                  std::span<const std::uint64_t>(&fillWriteId, 1u), {}, false, false);
              waitMetal4RenderBarrierPlan((__bridge void*)encoder, fillPlan);
              if (!fullRectFill) {
                id<MTL4ArgumentTable> fsTable =
                    (__bridge id<MTL4ArgumentTable>)activeMetal4_.fsTable;
                [encoder setArgumentTable:fsTable atStages:MTLRenderStageFragment];
                [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
                [fsTable setAddress:rgbaAddr atIndex:0];
                [encoder setViewport:MTLViewport{0, 0, double(dst->desc.width), double(dst->desc.height), 0, 1}];
                [encoder setScissorRect:MTLScissorRect{std::uint64_t(r.left), std::uint64_t(r.top),
                    std::uint64_t(r.right - r.left), std::uint64_t(r.bottom - r.top)}];
                [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
              }
              activeCbNeedsIntraFenceWait_ = true;
              [encoder endEncoding];
              cbHazardTracker_.recordRenderPass(
                  std::span<const std::uint64_t>(&fillWriteId, 1u), {}, false, false);
              pool.updateSurfaceUndefinedAspectMask(dstH, 1u, 0u);
              activeCbHasEncodedWork_ = true;
              ok = true;
            }
          }
        }
      }
    } else {
      @autoreleasepool {
        MTLRenderPassDescriptor* desc = [[MTLRenderPassDescriptor alloc] init];
        if (desc) {
          MTLRenderPassColorAttachmentDescriptor* ca = desc.colorAttachments[0];
          ca.texture = dstTex;
          ca.loadAction = fullRectFill ? MTLLoadActionClear : MTLLoadActionLoad;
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
            const std::uint64_t fillWriteId = resolveOwningTextureId(dstH);
            const auto fillPlan = cbHazardTracker_.planRenderPass(
                std::span<const std::uint64_t>(&fillWriteId, 1u), {}, false, false);
            waitIntraCbFenceRenderPlan((__bridge void*)encoder, fillPlan);
            if (!fullRectFill) {
              const float rgba[4] = {color.r, color.g, color.b, color.a};
              [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
              [encoder setFragmentBytes:rgba length:sizeof(rgba) atIndex:0];
              [encoder setViewport:MTLViewport{0, 0, double(dst->desc.width), double(dst->desc.height), 0, 1}];
              [encoder setScissorRect:MTLScissorRect{std::uint64_t(r.left), std::uint64_t(r.top),
                  std::uint64_t(r.right - r.left), std::uint64_t(r.bottom - r.top)}];
              [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            }
            updateIntraCbFenceRender((__bridge void*)encoder);
            [encoder endEncoding];
            cbHazardTracker_.recordRenderPass(
                std::span<const std::uint64_t>(&fillWriteId, 1u), {}, false, false);
            pool.updateSurfaceUndefinedAspectMask(dstH, 1u, 0u);
            activeCbHasEncodedWork_ = true;
            ok = true;
          }
        }
      }
    }
    return ok ? true : logDirectWireFailure(activeSeqId_);
  }
  if (type == D9C_COMMAND_RECORD_STRETCH_RECT) {
    D9CCommandChunkWireStretchRect w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    const auto srcH = handleAt(handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    const auto dstH = handleAt(handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    auto* src = surface(w.srcHandleIndex); auto* dst = surface(w.dstHandleIndex);
    if (!validSurface(src) || !validSurface(dst)) return logDirectWireFailure(activeSeqId_);
    const auto from = w.hasSrcRect ? rect(w.srcRect) : fullRect(*src);
    const auto to = w.hasDstRect ? rect(w.dstRect) : fullRect(*dst);
    if (!validRect(from, *src) || !validRect(to, *dst) || !ready()) return logDirectWireFailure(activeSeqId_);
    if (src->desc.format == dst->desc.format && from.right - from.left == to.right - to.left &&
        from.bottom - from.top == to.bottom - to.top && !src->resolveTexture && !dst->resolveTexture &&
        core::sampleCount(src->desc.multiSampleType) <= 1 && core::sampleCount(dst->desc.multiSampleType) <= 1) {
      if (src->isMemoryless) {
        if (!pool.promoteMemorylessSurfaceToPrivate(queue_.device(), queue_.limits(), srcH, activeSeqId_))
          return logDirectWireFailure(activeSeqId_);
        src = surface(w.srcHandleIndex);
      }
      if (dst->isMemoryless) {
        if (!pool.promoteMemorylessSurfaceToPrivate(queue_.device(), queue_.limits(), dstH, activeSeqId_))
          return logDirectWireFailure(activeSeqId_);
        dst = surface(w.dstHandleIndex);
      }
      if (!copySurfaceWithFence(activeCommandBuffer_, *src, *dst, from, to)) return false;
      pool.updateSurfaceUndefinedAspectMask(dstH, 1u, 0u);
      activeCbHasEncodedWork_ = true;
      return true;
    }
    if (src->desc.depthStencil || dst->desc.depthStencil) return logDirectWireFailure(activeSeqId_);
    if (src->isMemoryless && !src->resolveTexture) {
      if (!pool.promoteMemorylessSurfaceToPrivate(queue_.device(), queue_.limits(), srcH, activeSeqId_))
        return logDirectWireFailure(activeSeqId_);
      src = surface(w.srcHandleIndex);
    }
    if (dst->isMemoryless) {
      if (!pool.promoteMemorylessSurfaceToPrivate(queue_.device(), queue_.limits(), dstH, activeSeqId_))
        return logDirectWireFailure(activeSeqId_);
      dst = surface(w.dstHandleIndex);
    }
    if (!validSurface(src) || !validSurface(dst)) return logDirectWireFailure(activeSeqId_);
    const bool fullDst = (to.left == 0 && to.top == 0 &&
                          std::uint32_t(to.right) == dst->desc.width &&
                          std::uint32_t(to.bottom) == dst->desc.height);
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
          sDesc.supportArgumentBuffers = useMetal4 ? YES : NO;
          id<MTLSamplerState> samp =
              [metal_direct::mtlDevice(queue_.device()) newSamplerStateWithDescriptor:sDesc];
          [sDesc release];
          cachedSampler = metal_direct::adoptNewRetained<WMT::SamplerState>(samp);
        }
      }
      if (!cachedSampler) return logDirectWireFailure(activeSeqId_);
    }
    bool ok = false;
    id<MTLTexture> srcTex = metal_direct::mtlTexture(
        WMT::Texture{src->resolveTexture ? src->resolveTexture.handle : src->texture.handle});
    id<MTLSamplerState> sampObj = metal_direct::mtlSampler(
        WMT::SamplerState{cachedSampler.handle});
    const double scaleX = double(to.right - to.left) / (from.right - from.left);
    const double scaleY = double(to.bottom - to.top) / (from.bottom - from.top);
    if (useMetal4) {
      if (@available(macOS 26.0, *)) {
        @autoreleasepool {
          MTL4RenderPassDescriptor* desc4 = [[MTL4RenderPassDescriptor alloc] init];
          if (desc4) {
            MTLRenderPassColorAttachmentDescriptor* ca = desc4.colorAttachments[0];
            ca.texture = dstTex;
            ca.loadAction = fullDst ? MTLLoadActionDontCare : MTLLoadActionLoad;
            ca.storeAction = static_cast<MTLStoreAction>(
                encoders::clearColorStoreAction(bool(dst->resolveTexture)));
            if (dst->resolveTexture) {
              ca.resolveTexture = metal_direct::mtlTexture(WMT::Texture{dst->resolveTexture.handle});
            }
            id<MTL4CommandBuffer> cb4 =
                (__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer;
            id<MTL4RenderCommandEncoder> encoder =
                [cb4 renderCommandEncoderWithDescriptor:desc4];
            [desc4 release];
            if (encoder) {
              const std::uint64_t stretchWriteId = resolveOwningTextureId(dstH);
              const std::uint64_t stretchReadId = resolveOwningTextureId(srcH);
              const auto stretchPlan = cbHazardTracker_.planRenderPass(
                  std::span<const std::uint64_t>(&stretchWriteId, 1u),
                  std::span<const std::uint64_t>(&stretchReadId, 1u), false, false);
              waitMetal4RenderBarrierPlan((__bridge void*)encoder, stretchPlan);
              id<MTL4ArgumentTable> fsTable =
                  (__bridge id<MTL4ArgumentTable>)activeMetal4_.fsTable;
              [encoder setArgumentTable:fsTable atStages:MTLRenderStageFragment];
              [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
              [fsTable setTexture:[srcTex gpuResourceID] atIndex:0];
              [fsTable setSamplerState:[sampObj gpuResourceID] atIndex:0];
              [encoder setViewport:MTLViewport{to.left - from.left * scaleX, to.top - from.top * scaleY,
                  src->desc.width * scaleX, src->desc.height * scaleY, 0, 1}];
              [encoder setScissorRect:MTLScissorRect{std::uint64_t(to.left), std::uint64_t(to.top),
                  std::uint64_t(to.right - to.left), std::uint64_t(to.bottom - to.top)}];
              [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
              activeCbNeedsIntraFenceWait_ = true;
              [encoder endEncoding];
              cbHazardTracker_.recordRenderPass(
                  std::span<const std::uint64_t>(&stretchWriteId, 1u),
                  std::span<const std::uint64_t>(&stretchReadId, 1u), false, false);
              pool.updateSurfaceUndefinedAspectMask(dstH, 1u, 0u);
              activeCbHasEncodedWork_ = true;
              ok = true;
            }
          }
        }
      }
    } else {
      @autoreleasepool {
        MTLRenderPassDescriptor* desc = [[MTLRenderPassDescriptor alloc] init];
        if (desc) {
          MTLRenderPassColorAttachmentDescriptor* ca = desc.colorAttachments[0];
          ca.texture = dstTex;
          ca.loadAction = fullDst ? MTLLoadActionDontCare : MTLLoadActionLoad;
          ca.storeAction = static_cast<MTLStoreAction>(
              encoders::clearColorStoreAction(bool(dst->resolveTexture)));
          if (dst->resolveTexture) {
            ca.resolveTexture = metal_direct::mtlTexture(WMT::Texture{dst->resolveTexture.handle});
          }
          id<MTLRenderCommandEncoder> encoder =
              [metal_direct::mtlCommandBuffer(activeCommandBuffer_) renderCommandEncoderWithDescriptor:desc];
          [desc release];
          if (encoder) {
            const std::uint64_t stretchWriteId = resolveOwningTextureId(dstH);
            const std::uint64_t stretchReadId = resolveOwningTextureId(srcH);
            const auto stretchPlan = cbHazardTracker_.planRenderPass(
                std::span<const std::uint64_t>(&stretchWriteId, 1u),
                std::span<const std::uint64_t>(&stretchReadId, 1u), false, false);
            waitIntraCbFenceRenderPlan((__bridge void*)encoder, stretchPlan);
            [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
            [encoder setFragmentTexture:srcTex atIndex:0];
            [encoder setFragmentSamplerState:sampObj atIndex:0];
            // The shared fullscreen stretch shader has fixed [0,1] UVs. Map its
            // viewport to the source subrectangle, then clip to the destination; this
            // preserves the existing shader primitive without dropping wire rects.
            [encoder setViewport:MTLViewport{to.left - from.left * scaleX, to.top - from.top * scaleY,
                src->desc.width * scaleX, src->desc.height * scaleY, 0, 1}];
            [encoder setScissorRect:MTLScissorRect{std::uint64_t(to.left), std::uint64_t(to.top),
                std::uint64_t(to.right - to.left), std::uint64_t(to.bottom - to.top)}];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            updateIntraCbFenceRender((__bridge void*)encoder);
            [encoder endEncoding];
            cbHazardTracker_.recordRenderPass(
                std::span<const std::uint64_t>(&stretchWriteId, 1u),
                std::span<const std::uint64_t>(&stretchReadId, 1u), false, false);
            pool.updateSurfaceUndefinedAspectMask(dstH, 1u, 0u);
            activeCbHasEncodedWork_ = true;
            ok = true;
          }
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
  const auto target = pool.inspectTextureForInlineUpload(handle, level);
  if (!target.destinationPresent || !target.physicalBackingPresent ||
      !target.subresourceValid || bytes.empty()) {
    return target.destinationPresent && target.physicalBackingPresent &&
           target.subresourceValid && bytes.empty();
  }

  const std::uint32_t mipWidth = std::max(1u, width);
  const std::uint32_t mipHeight = std::max(1u, height);
  const std::uint32_t mipDepth = std::max(1u, depth);
  const std::uint32_t rowCount = core::formatRowCount(target.desc.format, mipHeight);
  const std::uint32_t srcImagePitch =
      slicePitch != 0 ? slicePitch : pitch * rowCount;

  thread_local std::vector<std::uint8_t> tlsScratch;
  const auto normalized = resources::Pool::normalizeTextureUploadBytes(
      target.desc.format, mipWidth, mipHeight, mipDepth, pitch, srcImagePitch,
      bytes, tlsScratch);

  // Fast Path A: unified-memory Shared texture that is completely idle and
  // untouched by any open CB can be written directly via replaceRegion.
  if (!target.needsStagingBlit && !activeCbHasEncodedWork_ &&
      !hasActiveCommandBuffer() && target.lastUsedSeqId != 0 &&
      target.lastUsedSeqId <= queue_.completedSeqIdAcquire()) {
    [metal_direct::mtlTexture(WMT::Texture{target.texture.handle})
        replaceRegion:MTLRegionMake3D(0, 0, 0, mipWidth, mipHeight, mipDepth)
          mipmapLevel:target.mipLevel
                slice:target.slice
            withBytes:normalized.data()
          bytesPerRow:pitch
        bytesPerImage:(target.desc.type == core::TextureType::Volume ? srcImagePitch : 0u)];
    if (auto* ledger = core::activeCopyMaterializationLedger(
            core::CopyMaterializationOwner::Unix)) {
      ledger->record(core::CopyMaterializationClass::GpuUploadCopy,
                     normalized.size());
    }
    return true;
  }

  // Fast Path B: copy through persistent GPU-visible Shared texUploadRing_
  // via [blit copyFromBuffer:toTexture:], eliminating per-upload staging
  // MTLTexture creation for all non-depth/stencil mips up to 16 MB.
  const bool isDepthStencil =
      convert::formatHasDepthAspect(target.desc.format) ||
      convert::formatHasStencilAspect(target.desc.format);
  constexpr std::size_t kMaxRingUploadBytes = 16u * 1024u * 1024u;
  if (!isDepthStencil) {
    const bool compressed = core::isCompressedFormat(target.desc.format);
    const std::size_t elementBytes = compressed
        ? static_cast<std::size_t>(core::formatBlockBytes(target.desc.format))
        : static_cast<std::size_t>(core::bytesPerPixel(target.desc.format));
    const std::size_t rowElements = compressed
        ? static_cast<std::size_t>(
              (mipWidth + core::formatBlockWidth(target.desc.format) - 1u) /
              core::formatBlockWidth(target.desc.format))
        : static_cast<std::size_t>(mipWidth);
    const std::size_t minRowBytes = rowElements * elementBytes;
    const std::size_t rowAlign = std::max<std::size_t>(16u, elementBytes);
    const std::size_t alignedRowBytes =
        (minRowBytes + rowAlign - 1u) & ~(rowAlign - 1u);
    const std::size_t imageBytes = alignedRowBytes * rowCount;
    const std::size_t totalBytes = imageBytes * mipDepth;

    if (elementBytes > 0u && rowCount > 0u && totalBytes > 0u &&
        totalBytes <= kMaxRingUploadBytes && minRowBytes <= pitch) {
      if (target.isManagedDiscrete) {
        perf::countManagedTextureUploadBlit(bytes.size());
      }
      if (renderPassOpen_) {
        closeRenderPass();
      }
      if (!ensureActiveCommandBuffer()) {
        return false;
      }
      WMT::Buffer ringBuf{};
      std::uint64_t ringOffset = 0;
      std::byte* ringPtr = nullptr;
      if (reserveRingBump(texUploadRing_, totalBytes, 256u, totalBytes,
                          ringBuf, ringOffset, ringPtr)) {
        auto* dstBytes = reinterpret_cast<std::uint8_t*>(ringPtr);
        const auto copyPayload = [&]() {
          if (alignedRowBytes == pitch &&
              (mipDepth == 1u || imageBytes == srcImagePitch) &&
              totalBytes <= normalized.size()) {
            std::memcpy(dstBytes, normalized.data(), totalBytes);
            return;
          }
          for (std::uint32_t z = 0; z < mipDepth; ++z) {
            const std::size_t srcSliceOff = static_cast<std::size_t>(z) * srcImagePitch;
            std::uint8_t* dstSlice = dstBytes + static_cast<std::size_t>(z) * imageBytes;
            for (std::uint32_t y = 0; y < rowCount; ++y) {
              const std::size_t srcRowOff =
                  srcSliceOff + static_cast<std::size_t>(y) * pitch;
              std::uint8_t* dstRow = dstSlice + static_cast<std::size_t>(y) * alignedRowBytes;
              if (srcRowOff < normalized.size()) {
                const std::size_t avail = normalized.size() - srcRowOff;
                const std::size_t copyLen = std::min(minRowBytes, avail);
                std::memcpy(dstRow, normalized.data() + srcRowOff, copyLen);
                if (alignedRowBytes > copyLen) {
                  std::memset(dstRow + copyLen, 0, alignedRowBytes - copyLen);
                }
              } else {
                std::memset(dstRow, 0, alignedRowBytes);
              }
            }
          }
        };
        if (auto* ledger = core::activeCopyMaterializationLedger(
                core::CopyMaterializationOwner::Unix)) {
          core::CopyMaterializationEvent uploadEvent(
              ledger, core::CopyMaterializationClass::GpuUploadCopy, totalBytes);
          copyPayload();
        } else {
          copyPayload();
        }

        const auto inlinePlan = cbHazardTracker_.planBlit(0u, handle.value);
        bool blitOk = false;
        id<MTLTexture> destMtl =
            metal_direct::mtlTexture(WMT::Texture{target.texture.handle});
        if (queue_.usesMetal4()) {
          if (@available(macOS 26.0, *)) {
            @autoreleasepool {
              id<MTL4CommandBuffer> cb4 =
                  (__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer;
              id<MTL4ComputeCommandEncoder> comp = cb4 ? [cb4 computeCommandEncoder] : nil;
              if (comp) {
                waitMetal4ComputeBarrierPlan((__bridge void*)comp, inlinePlan);
                [comp copyFromBuffer:metal_direct::mtlBuffer(ringBuf)
                        sourceOffset:static_cast<NSUInteger>(ringOffset)
                   sourceBytesPerRow:static_cast<NSUInteger>(alignedRowBytes)
                 sourceBytesPerImage:static_cast<NSUInteger>(imageBytes)
                          sourceSize:MTLSizeMake(mipWidth, mipHeight, mipDepth)
                           toTexture:destMtl
                    destinationSlice:target.slice
                    destinationLevel:target.mipLevel
                   destinationOrigin:MTLOriginMake(0, 0, 0)];
                activeCbNeedsIntraFenceWait_ = true;
                [comp endEncoding];
                cbHazardTracker_.recordBlit(0u, handle.value);
                blitOk = true;
              }
            }
          }
        } else {
          @autoreleasepool {
            id<MTLBlitCommandEncoder> blit =
                [metal_direct::mtlCommandBuffer(activeCommandBuffer_) blitCommandEncoder];
            if (blit) {
              waitIntraCbFenceBlitPlan((__bridge void*)blit, inlinePlan);
              if (!pool.heapManager().usesResidencySet() &&
                  target.isHeapBacked && target.heap.handle) {
                metal_direct::blitUseHeap(blit, metal_direct::mtlHeap(target.heap));
              }
              [blit copyFromBuffer:metal_direct::mtlBuffer(ringBuf)
                      sourceOffset:static_cast<NSUInteger>(ringOffset)
                 sourceBytesPerRow:static_cast<NSUInteger>(alignedRowBytes)
               sourceBytesPerImage:static_cast<NSUInteger>(imageBytes)
                        sourceSize:MTLSizeMake(mipWidth, mipHeight, mipDepth)
                         toTexture:destMtl
                  destinationSlice:target.slice
                  destinationLevel:target.mipLevel
                 destinationOrigin:MTLOriginMake(0, 0, 0)];
              updateIntraCbFenceBlit((__bridge void*)blit);
              [blit endEncoding];
              cbHazardTracker_.recordBlit(0u, handle.value);
              blitOk = true;
            }
          }
        }
        if (!blitOk) {
          return logDirectWireFailure(activeSeqId_);
        }
        if (activeSeqId_ != 0) {
          pool.markTextureUse(handle, activeSeqId_);
        }
        // Keep the destination texture (and its heap, if heap-backed) retained
        // until the unretained command buffer completes: an orphan inline blit
        // (activeSeqId_ == 0) or immediate app Release() can otherwise GC the
        // destination before the CB even commits (MTLDebugCommandBuffer
        // preCommit / kIOGPUCommandBufferCallbackErrorInvalidResource).
        resources::Pool::StagingCopy keepAlive{};
        keepAlive.destTexture = target.texture;
        keepAlive.destIsHeapBacked = target.isHeapBacked;
        keepAlive.destHeap = target.heap;
        pinInlineStagingResidency(queue_.residencySet(), keepAlive);
        cbInlineStagingCopies_.push_back(std::move(keepAlive));
        activeCbHasEncodedWork_ = true;
        return true;
      }
    }
  }

  // Fallback for depth/stencil formats or oversized (> 16 MB) mips.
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
  if (!ensureActiveCommandBuffer()) {
    return false;
  }
  auto sc = std::move(*staged.staging);
  pinInlineStagingResidency(queue_.residencySet(), sc);
  const auto fbPlan = cbHazardTracker_.planBlit(0u, handle.value);
  bool blitOk = false;
  id<MTLTexture> stagingMtl =
      metal_direct::mtlTexture(WMT::Texture{sc.stagingTexture.handle});
  id<MTLTexture> destMtl = metal_direct::mtlTexture(sc.destTexture);
  if (queue_.usesMetal4()) {
    if (@available(macOS 26.0, *)) {
      @autoreleasepool {
        id<MTL4CommandBuffer> cb4 =
            (__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer;
        id<MTL4ComputeCommandEncoder> comp = cb4 ? [cb4 computeCommandEncoder] : nil;
        if (comp) {
          waitMetal4ComputeBarrierPlan((__bridge void*)comp, fbPlan);
          [comp copyFromTexture:stagingMtl
                    sourceSlice:0
                    sourceLevel:0
                   sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:MTLSizeMake(sc.width, sc.height, sc.depth)
                      toTexture:destMtl
               destinationSlice:sc.slice
               destinationLevel:sc.mipLevel
              destinationOrigin:MTLOriginMake(0, 0, 0)];
          activeCbNeedsIntraFenceWait_ = true;
          [comp endEncoding];
          cbHazardTracker_.recordBlit(0u, handle.value);
          blitOk = true;
        }
      }
    }
  } else {
    @autoreleasepool {
      id<MTLBlitCommandEncoder> blit =
          [metal_direct::mtlCommandBuffer(activeCommandBuffer_) blitCommandEncoder];
      if (blit) {
        waitIntraCbFenceBlitPlan((__bridge void*)blit, fbPlan);
        if (!pool.heapManager().usesResidencySet() && sc.destIsHeapBacked && sc.destHeap.handle) {
          metal_direct::blitUseHeap(blit, metal_direct::mtlHeap(sc.destHeap));
        }
        [blit copyFromTexture:stagingMtl
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(sc.width, sc.height, sc.depth)
                    toTexture:destMtl
             destinationSlice:sc.slice
             destinationLevel:sc.mipLevel
            destinationOrigin:MTLOriginMake(0, 0, 0)];
        updateIntraCbFenceBlit((__bridge void*)blit);
        [blit endEncoding];
        cbHazardTracker_.recordBlit(0u, handle.value);
        blitOk = true;
      }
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
