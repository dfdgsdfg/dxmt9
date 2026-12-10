#include "dxmt9_direct_metal_backend_internal.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_direct_wire_error.hpp"

#include "dxmt9_blit_encoders.hpp"
#include "dxmt9_direct_wire_query_adapter.hpp"
#include "dxmt9_metal_labels.hpp"
#include "util/log/log.hpp"

#include <algorithm>

namespace dxmt9::direct_wire {

MetalDirectBackendOps::~MetalDirectBackendOps() {
  auto& residency = queue_.residencySet();
  auto untrackBuf = [&](obj_handle_t h) {
    if (h) residency.removeAllocation(h);
  };
  auto untrackRing = [&](const SharedBumpRingState& ring) {
    untrackBuf(ring.buffer.handle);
    for (const auto& buf : ring.currentCbRetired) untrackBuf(buf.handle);
    for (const auto& retired : ring.retired) untrackBuf(retired.buffer.handle);
  };
  untrackRing(constRing_);
  untrackRing(texUploadRing_);
  untrackBuf(staticFanIndexBuffer_.handle);
  untrackBuf(argbufDummyBuffer_.handle);
  untrackBuf(argbufDummyTexture_.handle);
  untrackBuf(activeCbVisibility_.buffer.handle);
  for (const auto& v : cbVisibilityBuffers_) untrackBuf(v.buffer.handle);
  if (visibilityPool_) {
    std::lock_guard lock(visibilityPool_->mutex);
    for (const auto& v : visibilityPool_->freeList) untrackBuf(v.buffer.handle);
  }
  if (intraCbFence_) {
    [(__bridge id<MTLFence>)intraCbFence_ release];
    intraCbFence_ = nullptr;
  }
  if (activeMetal4RenderEncoder_) {
    if (@available(macOS 26.0, *)) {
      [(__bridge id<MTL4RenderCommandEncoder>)activeMetal4RenderEncoder_ release];
    }
    activeMetal4RenderEncoder_ = nullptr;
  }
}

void* MetalDirectBackendOps::ensureIntraCbFenceRaw() noexcept {
  if (!intraCbFence_) {
    id<MTLDevice> dev = metal_direct::mtlDevice(queue_.device());
    if (dev) {
      intraCbFence_ = (__bridge void*)[dev newFence];
    }
  }
  return intraCbFence_;
}

void MetalDirectBackendOps::waitIntraCbFenceRender(void* enc) noexcept {
  if (!enc || !activeCbNeedsIntraFenceWait_ || !intraCbFence_) {
    return;
  }
  [(__bridge id<MTLRenderCommandEncoder>)enc
      waitForFence:(__bridge id<MTLFence>)intraCbFence_
      beforeStages:MTLRenderStageVertex | MTLRenderStageFragment];
}

void MetalDirectBackendOps::waitIntraCbFenceRenderPlan(
    void* enc, const CbBarrierPlan& plan) noexcept {
  if (!enc || !plan.waitNeeded || !intraCbFence_) {
    return;
  }
  MTLRenderStages stages = 0;
  if ((plan.consumerStages & cb_stage::Vertex) != 0u) stages |= MTLRenderStageVertex;
  if ((plan.consumerStages & cb_stage::Fragment) != 0u) stages |= MTLRenderStageFragment;
  if (stages == 0) stages = MTLRenderStageFragment;
  [(__bridge id<MTLRenderCommandEncoder>)enc
      waitForFence:(__bridge id<MTLFence>)intraCbFence_
      beforeStages:stages];
}

void MetalDirectBackendOps::waitMetal4RenderBarrierPlan(
    void* enc4, const CbBarrierPlan& plan) noexcept {
  if (!enc4 || !plan.waitNeeded) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    MTLStages prod = 0;
    if ((plan.producerStages & cb_stage::Blit) != 0u) prod |= MTLStageBlit;
    if ((plan.producerStages & cb_stage::Vertex) != 0u) prod |= MTLStageVertex;
    if ((plan.producerStages & cb_stage::Fragment) != 0u) prod |= MTLStageFragment;
    if (prod == 0) prod = MTLStageAll;
    MTLStages cons = 0;
    if ((plan.consumerStages & cb_stage::Vertex) != 0u) cons |= MTLStageVertex;
    if ((plan.consumerStages & cb_stage::Fragment) != 0u) cons |= MTLStageFragment;
    if (cons == 0) cons = MTLStageFragment;
    [(__bridge id<MTL4RenderCommandEncoder>)enc4
        barrierAfterQueueStages:prod
                   beforeStages:cons
              visibilityOptions:MTL4VisibilityOptionDevice];
  }
}

void MetalDirectBackendOps::waitMetal4ComputeBarrierPlan(
    void* comp4, const CbBarrierPlan& plan) noexcept {
  if (!comp4 || !plan.waitNeeded) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    MTLStages prod = 0;
    if ((plan.producerStages & cb_stage::Blit) != 0u) prod |= MTLStageBlit;
    if ((plan.producerStages & cb_stage::Vertex) != 0u) prod |= MTLStageVertex;
    if ((plan.producerStages & cb_stage::Fragment) != 0u) prod |= MTLStageFragment;
    if (prod == 0) prod = MTLStageAll;
    [(__bridge id<MTL4ComputeCommandEncoder>)comp4
        barrierAfterQueueStages:prod
                   beforeStages:MTLStageBlit
              visibilityOptions:MTL4VisibilityOptionDevice];
  }
}

void MetalDirectBackendOps::updateIntraCbFenceRender(void* enc) noexcept {
  if (!enc) {
    return;
  }
  if (void* fence = ensureIntraCbFenceRaw()) {
    [(__bridge id<MTLRenderCommandEncoder>)enc
        updateFence:(__bridge id<MTLFence>)fence
        afterStages:MTLRenderStageFragment];
    activeCbNeedsIntraFenceWait_ = true;
  }
}

void MetalDirectBackendOps::waitIntraCbFenceBlit(void* blit) noexcept {
  if (!blit || !activeCbNeedsIntraFenceWait_ || !intraCbFence_) {
    return;
  }
  [(__bridge id<MTLBlitCommandEncoder>)blit
      waitForFence:(__bridge id<MTLFence>)intraCbFence_];
}

void MetalDirectBackendOps::waitIntraCbFenceBlitPlan(
    void* blit, const CbBarrierPlan& plan) noexcept {
  if (!blit || !plan.waitNeeded || !intraCbFence_) {
    return;
  }
  [(__bridge id<MTLBlitCommandEncoder>)blit
      waitForFence:(__bridge id<MTLFence>)intraCbFence_];
}

void MetalDirectBackendOps::updateIntraCbFenceBlit(void* blit) noexcept {
  if (!blit) {
    return;
  }
  if (void* fence = ensureIntraCbFenceRaw()) {
    [(__bridge id<MTLBlitCommandEncoder>)blit
        updateFence:(__bridge id<MTLFence>)fence];
    activeCbNeedsIntraFenceWait_ = true;
  }
}
namespace {
core::ColorRGBA clearColor(std::uint32_t argb) {
  constexpr float scale = 1.0f / 255.0f;
  return {float((argb >> 16) & 255) * scale, float((argb >> 8) & 255) * scale,
          float(argb & 255) * scale, float(argb >> 24) * scale};
}

bool viewportCovers(const D9CViewport& vp, const resources::SurfaceRecord& s) {
  return vp.x == 0 && vp.y == 0 && vp.width >= s.desc.width && vp.height >= s.desc.height;
}
} // namespace

std::uint64_t MetalDirectBackendOps::resolveOwningTextureId(core::Handle h) const {
  if (!h) return 0;
  if (const auto* s = findCachedSurface(h.value); s && s->aliasTexture)
    return s->aliasTexture.value;
  // Texture handles already name their owning record; standalone surfaces
  // have no TextureRecord and use their generation-qualified surface identity.
  return h.value;
}

bool MetalDirectBackendOps::resolveSurfaceIsMsaa(core::Handle surface) const {
  if (!surface) return false;
  const auto* s = findCachedSurface(surface.value);
  return s && s->resolveTexture && core::sampleCount(s->desc.multiSampleType) > 1u;
}

PendingClearEligibilityInput MetalDirectBackendOps::resolveAttachmentClearFacts(
    const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t flags,
    const D9CViewport& viewport, const D9CRect& scissor, bool scissorEnabled) const {
  (void)scissor;
  (void)scissorEnabled;
  PendingClearEligibilityInput f{};
  f.requestedAspects = (flags & ~7u) ? 0 : static_cast<std::uint8_t>(flags);
  // D3D9 Clear ignores D3DRS_SCISSORTESTENABLE; only viewport and pRects clip it.
  f.scissorEnabled = false;
  f.viewportCoversAttachment = true;
  f.scissorCoversAttachment = true;
  f.preservesUnclearedAspects = true;
  const resources::SurfaceRecord* first = nullptr;
  bool compatible = true;
  auto inspect = [&](const resources::SurfaceRecord& s) {
    f.viewportCoversAttachment &= viewportCovers(viewport, s);
    if (first) {
      compatible &= first->desc.width == s.desc.width && first->desc.height == s.desc.height &&
          core::sampleCount(first->desc.multiSampleType) == core::sampleCount(s.desc.multiSampleType);
    } else first = &s;
  };
  bool hasColor = false, allColor = true;
  for (auto h : rts) {
    if (!h) continue;
    const auto* s = findCachedSurface(h.value);
    if (!s || !s->texture || s->desc.depthStencil) { allColor = false; continue; }
    hasColor = true;
    inspect(*s);
  }
  if (hasColor && allColor) f.backingPresentAspects |= 1u;
  if (const auto* s = findCachedSurface(ds.value);
      s && s->texture && s->desc.depthStencil) {
    inspect(*s);
    if (convert::formatHasDepthAspect(s->desc.format)) f.backingPresentAspects |= 2u;
    if (convert::formatHasStencilAspect(s->desc.format)) f.backingPresentAspects |= 4u;
  }
  f.preservesUnclearedAspects = compatible;
  return f;
}

bool MetalDirectBackendOps::openRenderPass(const std::array<core::Handle, 4>& rts,
    core::Handle ds, const PendingClearState* clear, ActivePassWriteTextures& writesOut,
    std::uint8_t eagerDiscardAspects, bool deferDsStore) {
  PassDagHints fallback{};
  fallback.dsDiscardMask = eagerDiscardAspects;
  fallback.deferDsStore = deferDsStore;
  fallback.passUsesDepth = true;
  fallback.passUsesStencil = true;
  bool ignoredStencilAttached = false;
  return openRenderPassImpl(
      rts, ds, clear, writesOut, fallback, ignoredStencilAttached);
}

bool MetalDirectBackendOps::openRenderPassWithHints(const std::array<core::Handle, 4>& rts,
    core::Handle ds, const PendingClearState* clear, ActivePassWriteTextures& writesOut,
    const PassDagHints& hints, bool& outStencilAttached) {
  return openRenderPassImpl(rts, ds, clear, writesOut, hints, outStencilAttached);
}

bool MetalDirectBackendOps::openRenderPassImpl(const std::array<core::Handle, 4>& rts,
    core::Handle ds, const PendingClearState* clear, ActivePassWriteTextures& writesOut,
    const PassDagHints& hints, bool& outStencilAttached) {
  writesOut = {};
  outStencilAttached = false;
  if (failed_ || renderPassOpen_) return logDirectWireFailure(activeSeqId_);
  std::array<WMTPixelFormat, 4> formats{};
  WMTPixelFormat depthFormat = WMTPixelFormatInvalid, stencilFormat = WMTPixelFormatInvalid;
  std::uint32_t width = 0, height = 0, samples = 1;
  bool any = false;
  ActivePassWriteTextures writes{};
  auto include = [&](const resources::SurfaceRecord& s, core::Handle h) {
    const auto n = std::max(1u, core::sampleCount(s.desc.multiSampleType));
    if (any && (n != samples || width != s.desc.width || height != s.desc.height))
      return logDirectWireFailure(activeSeqId_);
    any = true;
    width = s.desc.width; height = s.desc.height; samples = n;
    writes.owningTextures[writes.count++] = resolveOwningTextureId(h);
    return true;
  };
  struct PendingColorAttach {
    id<MTLTexture> tex = nil;
    id<MTLTexture> resolveTex = nil;
    MTLLoadAction loadAction = MTLLoadActionLoad;
    MTLStoreAction storeAction = MTLStoreActionStore;
    bool clearing = false;
    bool deferStore = false;
  };
  std::array<PendingColorAttach, 4> colorAttach{};
  std::uint8_t colorResolveMask = 0u;
  std::uint8_t colorDiscardMask = 0u;
  const auto color = clearColor(clear ? clear->colorARGB : 0);
  auto& pool = queue_.pool();
  for (std::size_t i = 0; i < rts.size(); ++i) {
    const auto* s = findCachedSurface(rts[i].value);
    if (!s || !s->texture) {
      if (rts[i] && (!s || s->desc.format != core::Format::NullRt)) return logDirectWireFailure(activeSeqId_);
      continue;
    }
    if (s->desc.depthStencil || !include(*s, rts[i])) return logDirectWireFailure(activeSeqId_);
    const bool clearing = clear && (clear->aspects & 1u) && clear->renderTargets[i] == rts[i];
    const bool hasResolve = static_cast<bool>(s->resolveTexture);
    const bool discardColor = ((hints.colorDiscardMask & (1u << i)) != 0u);
    const bool deferColor = !hasResolve && !discardColor &&
        ((hints.deferColorStoreMask & (1u << i)) != 0u);
    const MTLLoadAction colorLoad = clearing
        ? MTLLoadActionClear
        : ((s->undefinedAspectMask & 1u) != 0u ? MTLLoadActionDontCare : MTLLoadActionLoad);
    MTLStoreAction colorStore;
    if (deferColor) {
      colorStore = MTLStoreActionUnknown;
    } else if (hasResolve) {
      colorStore = discardColor ? MTLStoreActionMultisampleResolve
                                : MTLStoreActionStoreAndMultisampleResolve;
    } else {
      colorStore = discardColor ? MTLStoreActionDontCare : MTLStoreActionStore;
    }
    const bool needPrivate =
        colorLoad == MTLLoadActionLoad || colorStore == MTLStoreActionStore ||
        colorStore == MTLStoreActionStoreAndMultisampleResolve ||
        colorStore == MTLStoreActionUnknown;
    if (s->isMemoryless && needPrivate) {
      if (!pool.promoteMemorylessSurfaceToPrivate(
              queue_.device(), queue_.limits(), rts[i], activeSeqId_)) {
        return logDirectWireFailure(activeSeqId_);
      }
      s = findCachedSurface(rts[i].value);
      if (!s || !s->texture) return logDirectWireFailure(activeSeqId_);
    }
    id<MTLTexture> mtlTex = metal_direct::mtlTexture(s->texture);
    formats[i] = static_cast<WMTPixelFormat>([mtlTex pixelFormat]);
    colorAttach[i].tex = mtlTex;
    colorAttach[i].resolveTex =
        s->resolveTexture ? metal_direct::mtlTexture(WMT::Texture{s->resolveTexture.handle}) : nil;
    colorAttach[i].loadAction = colorLoad;
    colorAttach[i].storeAction = colorStore;
    colorAttach[i].clearing = clearing;
    colorAttach[i].deferStore = deferColor;
    if (hasResolve) colorResolveMask |= static_cast<std::uint8_t>(1u << i);
    if (discardColor) colorDiscardMask |= static_cast<std::uint8_t>(1u << i);
  }
  bool depthStorePending = false, stencilStorePending = false;
  bool depthEagerDiscard = false, stencilEagerDiscard = false;
  id<MTLTexture> dsMtlTex = nil;
  bool dsHasDepth = false, dsHasStencil = false;
  bool dsClearDepth = false, dsClearStencil = false;
  MTLLoadAction depthLoad = MTLLoadActionLoad;
  MTLLoadAction stencilLoad = MTLLoadActionLoad;
  MTLStoreAction depthStore = MTLStoreActionStore;
  MTLStoreAction stencilStore = MTLStoreActionStore;
  double dsClearDepthVal = clear ? clear->z : 1.0;
  std::uint32_t dsClearStencilVal = clear ? clear->stencil : 0u;
  if (ds) {
    const auto* s = findCachedSurface(ds.value);
    if (!s || !s->texture || !s->desc.depthStencil) return logDirectWireFailure(activeSeqId_);
    // D3D9 permits a depth/stencil larger than the color targets (GT1 keeps
    // its full-size depth buffer bound while drawing downsampled bloom).
    // Colors still agree exactly; depth must cover the render area and match
    // its sample count. Explicit Metal render dimensions preserve that area.
    const auto depthSamples = std::max(1u, core::sampleCount(s->desc.multiSampleType));
    if (any) {
      if (depthSamples != samples || s->desc.width < width || s->desc.height < height)
        return logDirectWireFailure(activeSeqId_);
      writes.owningTextures[writes.count++] = resolveOwningTextureId(ds);
    } else if (!include(*s, ds)) return logDirectWireFailure(activeSeqId_);
    id<MTLTexture> probedDsTex = metal_direct::mtlTexture(s->texture);
    const WMTPixelFormat dsFmt = static_cast<WMTPixelFormat>([probedDsTex pixelFormat]);
    const bool match = clear && clear->depthStencil == ds;
    const bool deferStore = hints.deferDsStore;
    if (convert::formatHasDepthAspect(s->desc.format)) {
      dsHasDepth = true;
      depthFormat = dsFmt;
      dsClearDepth = match && (clear->aspects & 2u);
      depthEagerDiscard = !deferStore && ((hints.dsDiscardMask & 2u) != 0u);
      depthStorePending = deferStore;
      depthLoad = dsClearDepth
          ? MTLLoadActionClear
          : ((s->undefinedAspectMask & 2u) != 0u ? MTLLoadActionDontCare : MTLLoadActionLoad);
      depthStore = depthStorePending
          ? MTLStoreActionUnknown
          : (depthEagerDiscard ? MTLStoreActionDontCare : MTLStoreActionStore);
    }
    if (convert::formatHasStencilAspect(s->desc.format)) {
      const bool candidateClearStencil = match && (clear->aspects & 4u);
      const bool omitStencil =
          hints.valid && !hints.passUsesStencil && !candidateClearStencil && dsHasDepth;
      if (!omitStencil) {
        dsHasStencil = true;
        stencilFormat = dsFmt;
        dsClearStencil = candidateClearStencil;
        stencilEagerDiscard = !deferStore && ((hints.dsDiscardMask & 4u) != 0u);
        stencilStorePending = deferStore;
        stencilLoad = dsClearStencil
            ? MTLLoadActionClear
            : ((s->undefinedAspectMask & 4u) != 0u ? MTLLoadActionDontCare : MTLLoadActionLoad);
        stencilStore = stencilStorePending
            ? MTLStoreActionUnknown
            : (stencilEagerDiscard ? MTLStoreActionDontCare : MTLStoreActionStore);
      }
    }
    const bool dsNeedsPrivate =
        (dsHasDepth && (depthLoad == MTLLoadActionLoad || depthStore != MTLStoreActionDontCare)) ||
        (dsHasStencil && (stencilLoad == MTLLoadActionLoad || stencilStore != MTLStoreActionDontCare));
    if (s->isMemoryless && dsNeedsPrivate) {
      if (!pool.promoteMemorylessSurfaceToPrivate(
              queue_.device(), queue_.limits(), ds, activeSeqId_)) {
        return logDirectWireFailure(activeSeqId_);
      }
      s = findCachedSurface(ds.value);
      if (!s || !s->texture) return logDirectWireFailure(activeSeqId_);
    }
    dsMtlTex = metal_direct::mtlTexture(s->texture);
    outStencilAttached = dsHasStencil;
  }
  if (!any) {
    util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
        "openRenderPass has no attachments seq=%llu rts=[%llu,%llu,%llu,%llu] ds=%llu",
        static_cast<unsigned long long>(activeSeqId_),
        static_cast<unsigned long long>(rts[0].value),
        static_cast<unsigned long long>(rts[1].value),
        static_cast<unsigned long long>(rts[2].value),
        static_cast<unsigned long long>(rts[3].value),
        static_cast<unsigned long long>(ds.value));
    return logDirectWireFailure(activeSeqId_);
  }
  if (!ensureActiveCommandBuffer()) return logDirectWireFailure(activeSeqId_);
  auto scope = getDirectWireActiveOcclusionScope(queue_);
  const bool attachVisibility =
      (scope && scope->count) ||
      (inPassOcclusionEnabled() && deviceUsesOcclusionQueries_);
  std::size_t visSlot = 0;
  bool reserveVisSlot = false;
  id<MTLBuffer> visMtlBuf = nil;
  if (attachVisibility) {
    if (scope && scope->count) {
      deviceUsesOcclusionQueries_ = true;
      reserveVisSlot = true;
    }
    if (!ensureCbVisibilityBuffer()) {
      if (scope) scope->fail();
      return logDirectWireFailure(activeSeqId_);
    }
    if (reserveVisSlot) {
      visSlot = activeCbVisibilityNextSlot_++;
      activeCbVisibility_.ptr[visSlot] = 0;
    }
    visMtlBuf = metal_direct::mtlBuffer(activeCbVisibility_.buffer);
    if (reserveVisSlot) {
      occlusionContributions_.reserve(occlusionContributions_.size() + 1);
    }
  }
  id<MTLRenderCommandEncoder> mtlEnc = nil;
  std::uint8_t colorStorePendingMask = 0u;
  if (queue_.usesMetal4()) {
    if (@available(macOS 26.0, *)) {
      @autoreleasepool {
        MTL4RenderPassDescriptor* desc4 = [[MTL4RenderPassDescriptor alloc] init];
        if (desc4) {
          const MTLClearColor mtlClearColor =
              MTLClearColorMake(color.r, color.g, color.b, color.a);
          for (std::size_t i = 0; i < colorAttach.size(); ++i) {
            if (!colorAttach[i].tex) continue;
            MTLRenderPassColorAttachmentDescriptor* ca = desc4.colorAttachments[i];
            ca.texture = colorAttach[i].tex;
            ca.loadAction = colorAttach[i].loadAction;
            ca.storeAction = colorAttach[i].storeAction;
            ca.resolveTexture = colorAttach[i].resolveTex;
            if (colorAttach[i].clearing) {
              ca.clearColor = mtlClearColor;
            }
            if (colorAttach[i].deferStore) {
              colorStorePendingMask |= static_cast<std::uint8_t>(1u << i);
            } else {
              if (colorAttach[i].storeAction == MTLStoreActionDontCare ||
                  colorAttach[i].storeAction == MTLStoreActionMultisampleResolve) {
                pool.updateSurfaceUndefinedAspectMask(rts[i], 0u, 1u);
              } else {
                pool.updateSurfaceUndefinedAspectMask(rts[i], 1u, 0u);
              }
              if (countersEnabled_) {
                perf::countRenderPassStoreActionColor(
                    static_cast<std::uint32_t>(colorAttach[i].storeAction));
              }
            }
          }
          if (dsHasDepth) {
            MTLRenderPassDepthAttachmentDescriptor* da = desc4.depthAttachment;
            da.texture = dsMtlTex;
            da.loadAction = depthLoad;
            da.storeAction = depthStore;
            da.clearDepth = dsClearDepthVal;
            if (!depthStorePending) {
              pool.updateSurfaceUndefinedAspectMask(
                  ds, depthEagerDiscard ? 0u : 2u, depthEagerDiscard ? 2u : 0u);
            }
          }
          if (dsHasStencil) {
            MTLRenderPassStencilAttachmentDescriptor* sa = desc4.stencilAttachment;
            sa.texture = dsMtlTex;
            sa.loadAction = stencilLoad;
            sa.storeAction = stencilStore;
            sa.clearStencil = dsClearStencilVal;
            if (!stencilStorePending) {
              pool.updateSurfaceUndefinedAspectMask(
                  ds, stencilEagerDiscard ? 0u : 4u, stencilEagerDiscard ? 4u : 0u);
            }
          }
          desc4.renderTargetWidth = width;
          desc4.renderTargetHeight = height;
          if (visMtlBuf) {
            desc4.visibilityResultBuffer = visMtlBuf;
            desc4.visibilityResultType = MTLVisibilityResultTypeReset;
          }
          id<MTL4CommandBuffer> cb4 =
              (__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer;
          id<MTL4RenderCommandEncoder> rawEnc4 =
              cb4 ? [cb4 renderCommandEncoderWithDescriptor:desc4] : nil;
          [desc4 release];
          if (!rawEnc4) {
            if (scope) scope->fail();
            return logDirectWireFailure(activeSeqId_);
          }
          const auto barrierPlan = cbHazardTracker_.planRenderPass(
              std::span<const std::uint64_t>(writes.owningTextures.data(), writes.count),
              std::span<const std::uint64_t>(hints.sampledTexIds.data(), hints.sampledTexCount),
              !hints.valid || hints.readsAllTextures,
              hints.hasVertexSampledTex);
          waitMetal4RenderBarrierPlan((__bridge void*)rawEnc4, barrierPlan);
          [rawEnc4 setArgumentTable:(__bridge id<MTL4ArgumentTable>)activeMetal4_.vsTable
                           atStages:MTLRenderStageVertex];
          [rawEnc4 setArgumentTable:(__bridge id<MTL4ArgumentTable>)activeMetal4_.fsTable
                           atStages:MTLRenderStageFragment];
          if (reserveVisSlot) {
            [rawEnc4 setVisibilityResultMode:MTLVisibilityResultModeCounting
                                      offset:visSlot * sizeof(std::uint64_t)];
            for (std::size_t i = 0; i < scope->count; ++i)
              scope->results[i]->pending.fetch_add(1, std::memory_order_relaxed);
            occlusionContributions_.push_back(
                {std::move(scope), &activeCbVisibility_.ptr[visSlot]});
          }
          activeMetal4RenderEncoder_ = (void*)[rawEnc4 retain];
          activeRenderEncoder_ = {};
          activeRenderEncoderOwner_ = {};
        }
      }
    }
    if (!activeMetal4RenderEncoder_) {
      if (scope) scope->fail();
      return logDirectWireFailure(activeSeqId_);
    }
    activePassHasVisibilityBuffer_ = attachVisibility;
    activePassVisibilityBufferHandle_ =
        attachVisibility ? activeCbVisibility_.buffer.handle : NULL_OBJECT_HANDLE;
    activeColorFormats_ = formats;
    activeDepthFormat_ = depthFormat; activeStencilFormat_ = stencilFormat;
    activeWidth_ = width; activeHeight_ = height; activeSampleCount_ = samples;
    activeRts_ = rts; activeDs_ = ds;
    activePassHints_ = hints;
    writesOut = activeWriteTextures_ = writes;
    boundTexShapes_ = {};
    resetPerPassEncoderBindings();
    renderPassOpen_ = true;
    activeCbHasEncodedWork_ = true;
    activeColorStorePendingMask_ = colorStorePendingMask;
    activeColorDiscardMask_ = colorDiscardMask;
    activeColorResolveMask_ = colorResolveMask;
    activeDepthStorePending_ = depthStorePending;
    activeStencilStorePending_ = stencilStorePending;
    activeDepthEagerDiscard_ = depthEagerDiscard;
    activeStencilEagerDiscard_ = stencilEagerDiscard;
    if (countersEnabled_) perf::countRenderPassBegin();
    return true;
  }
  @autoreleasepool {
    MTLRenderPassDescriptor* desc = [[MTLRenderPassDescriptor alloc] init];
    if (desc) {
      const MTLClearColor mtlClearColor = MTLClearColorMake(color.r, color.g, color.b, color.a);
      for (std::size_t i = 0; i < colorAttach.size(); ++i) {
        if (!colorAttach[i].tex) continue;
        MTLRenderPassColorAttachmentDescriptor* ca = desc.colorAttachments[i];
        ca.texture = colorAttach[i].tex;
        ca.loadAction = colorAttach[i].loadAction;
        ca.storeAction = colorAttach[i].storeAction;
        ca.resolveTexture = colorAttach[i].resolveTex;
        if (colorAttach[i].clearing) {
          ca.clearColor = mtlClearColor;
        }
        if (colorAttach[i].deferStore) {
          colorStorePendingMask |= static_cast<std::uint8_t>(1u << i);
        } else {
          if (colorAttach[i].storeAction == MTLStoreActionDontCare ||
              colorAttach[i].storeAction == MTLStoreActionMultisampleResolve) {
            pool.updateSurfaceUndefinedAspectMask(rts[i], 0u, 1u);
          } else {
            pool.updateSurfaceUndefinedAspectMask(rts[i], 1u, 0u);
          }
          if (countersEnabled_) {
            perf::countRenderPassStoreActionColor(
                static_cast<std::uint32_t>(colorAttach[i].storeAction));
          }
        }
      }
      if (dsHasDepth) {
        MTLRenderPassDepthAttachmentDescriptor* da = desc.depthAttachment;
        da.texture = dsMtlTex;
        da.loadAction = depthLoad;
        da.storeAction = depthStore;
        da.clearDepth = dsClearDepthVal;
        if (!depthStorePending) {
          pool.updateSurfaceUndefinedAspectMask(
              ds, depthEagerDiscard ? 0u : 2u, depthEagerDiscard ? 2u : 0u);
        }
      }
      if (dsHasStencil) {
        MTLRenderPassStencilAttachmentDescriptor* sa = desc.stencilAttachment;
        sa.texture = dsMtlTex;
        sa.loadAction = stencilLoad;
        sa.storeAction = stencilStore;
        sa.clearStencil = dsClearStencilVal;
        if (!stencilStorePending) {
          pool.updateSurfaceUndefinedAspectMask(
              ds, stencilEagerDiscard ? 0u : 4u, stencilEagerDiscard ? 4u : 0u);
        }
      }
      desc.renderTargetWidth = width;
      desc.renderTargetHeight = height;
      if (visMtlBuf) {
        desc.visibilityResultBuffer = visMtlBuf;
      }
      id<MTLRenderCommandEncoder> rawEnc =
          [metal_direct::mtlCommandBuffer(activeCommandBuffer_) renderCommandEncoderWithDescriptor:desc];
      if (rawEnc) {
        mtlEnc = [rawEnc retain];
      }
      [desc release];
    }
  }
  if (!mtlEnc) {
    if (scope) scope->fail();
    return logDirectWireFailure(activeSeqId_); // Nil is terminal.
  }
  const auto barrierPlan = cbHazardTracker_.planRenderPass(
      std::span<const std::uint64_t>(writes.owningTextures.data(), writes.count),
      std::span<const std::uint64_t>(hints.sampledTexIds.data(), hints.sampledTexCount),
      !hints.valid || hints.readsAllTextures,
      hints.hasVertexSampledTex);
  waitIntraCbFenceRenderPlan((__bridge void*)mtlEnc, barrierPlan);
  activePassHasVisibilityBuffer_ = attachVisibility;
  activePassVisibilityBufferHandle_ =
      attachVisibility ? activeCbVisibility_.buffer.handle : NULL_OBJECT_HANDLE;
  if (reserveVisSlot) {
    [mtlEnc setVisibilityResultMode:MTLVisibilityResultModeCounting
                             offset:visSlot * sizeof(std::uint64_t)];
    for (std::size_t i = 0; i < scope->count; ++i)
      scope->results[i]->pending.fetch_add(1, std::memory_order_relaxed);
    occlusionContributions_.push_back(
        {std::move(scope), &activeCbVisibility_.ptr[visSlot]});
  }
  activeRenderEncoderOwner_ = metal_direct::adoptNewRetained<WMT::RenderCommandEncoder>(mtlEnc);
  activeRenderEncoder_ = WMT::RenderCommandEncoder{activeRenderEncoderOwner_.handle};
  activeColorFormats_ = formats;
  activeDepthFormat_ = depthFormat; activeStencilFormat_ = stencilFormat;
  activeWidth_ = width; activeHeight_ = height; activeSampleCount_ = samples;
  activeRts_ = rts; activeDs_ = ds;
  activePassHints_ = hints;
  writesOut = activeWriteTextures_ = writes;
  boundTexShapes_ = {};
  resetPerPassEncoderBindings();
  renderPassOpen_ = true;
  activeCbHasEncodedWork_ = true;
  activeColorStorePendingMask_ = colorStorePendingMask;
  activeColorDiscardMask_ = colorDiscardMask;
  activeColorResolveMask_ = colorResolveMask;
  activeDepthStorePending_ = depthStorePending;
  activeStencilStorePending_ = stencilStorePending;
  activeDepthEagerDiscard_ = depthEagerDiscard;
  activeStencilEagerDiscard_ = stencilEagerDiscard;
  if (countersEnabled_) perf::countRenderPassBegin();
  return true;
}

bool MetalDirectBackendOps::ensureCbVisibilityBuffer() {
  if (activeCbVisibility_.buffer &&
      activeCbVisibilityNextSlot_ < kVisibilitySlotsPerBuffer) {
    return true;
  }
  VisibilityBufferSlice next{};
  if (visibilityPool_) {
    std::lock_guard lock(visibilityPool_->mutex);
    if (!visibilityPool_->freeList.empty()) {
      next = std::move(visibilityPool_->freeList.back());
      visibilityPool_->freeList.pop_back();
    }
  }
  if (!next.buffer) {
    id<MTLBuffer> visBuf = [metal_direct::mtlDevice(queue_.device())
        newBufferWithLength:kVisibilitySlotsPerBuffer * sizeof(std::uint64_t)
                    options:MTLResourceStorageModeShared |
                            MTLResourceHazardTrackingModeUntracked];
    if (!visBuf) {
      return false;
    }
    [visBuf setLabel:@"direct_wire_visibility_pool"];
    next.ptr = static_cast<std::uint64_t*>([visBuf contents]);
    if (!next.ptr) {
      [visBuf release];
      return false;
    }
    next.buffer = metal_direct::adoptNewRetained<WMT::Buffer>(visBuf);
    queue_.residencySet().addAllocation(next.buffer.handle);
  }
  cbVisibilityBuffers_.push_back(next);
  activeCbVisibility_ = std::move(next);
  activeCbVisibilityNextSlot_ = 0;
  return true;
}

void MetalDirectBackendOps::resetPerPassEncoderBindings() noexcept {
  bindingShadow_.resetPass();
  hasLastPsoKey_ = false;
  lastPsoKey_ = {};
  lastPsoArgbufResourceArray_ = false;
  hasBoundDepthState_ = false;
  hasBoundLodBias_ = false;
  lastBoundSamplerLodBias_ = false;
  hasBoundFfpVs_ = false;
  lastFfpVsWasCompact_ = false;
  hasBoundFfpPs_ = false;
  hasBoundVolatile_ = false;
  hasBoundArgbuf_ = false;
  lastArgbufSlotCount_ = 0;
  lastDrawUsedResourceArray_ = false;
  boundArgbufVsBuffer_ = NULL_OBJECT_HANDLE;
  boundArgbufFsBuffer_ = NULL_OBJECT_HANDLE;
  currentArgbufFragTex_ = {};
  currentArgbufFragTexGpuId_ = {};
  currentArgbufFragSamp_ = {};
  currentArgbufFragSampGpuId_ = {};
  usedArgbufBuffers_.clear();
  usedArgbufTextures_.clear();
  lastStencilRef_ = 0;
}

void MetalDirectBackendOps::closeRenderPass() {
  closeRenderPassWithDiscard(0u, 0u);
}

void MetalDirectBackendOps::closeRenderPassWithDiscard(
    std::uint8_t discardAspects, std::uint8_t colorDiscardMask) {
  auto& pool = queue_.pool();
  if (renderPassOpen_) {
    if (activeMetal4RenderEncoder_) {
      if (@available(macOS 26.0, *)) {
        id<MTL4RenderCommandEncoder> enc4 =
            (__bridge id<MTL4RenderCommandEncoder>)activeMetal4RenderEncoder_;
        for (std::size_t i = 0u; i < 4u; ++i) {
          const std::uint8_t bit = static_cast<std::uint8_t>(1u << i);
          if ((activeColorStorePendingMask_ & bit) != 0u) {
            const bool discardC = (colorDiscardMask & bit) != 0u;
            const MTLStoreAction colorAction =
                discardC ? MTLStoreActionDontCare : MTLStoreActionStore;
            [enc4 setColorStoreAction:colorAction atIndex:i];
            pool.updateSurfaceUndefinedAspectMask(
                activeRts_[i], discardC ? 0u : 1u, discardC ? 1u : 0u);
            if (countersEnabled_) {
              perf::countRenderPassStoreActionColor(static_cast<std::uint32_t>(colorAction));
            }
          }
        }
        if (activeDepthStorePending_) {
          const bool discardD = (discardAspects & 2u) != 0u;
          const MTLStoreAction depthAction =
              discardD ? MTLStoreActionDontCare : MTLStoreActionStore;
          [enc4 setDepthStoreAction:depthAction];
          pool.updateSurfaceUndefinedAspectMask(
              activeDs_, discardD ? 0u : 2u, discardD ? 2u : 0u);
          if (countersEnabled_)
            perf::countRenderPassStoreActionDepth(static_cast<std::uint32_t>(depthAction));
        } else if (activeDepthFormat_ != WMTPixelFormatInvalid && countersEnabled_) {
          perf::countRenderPassStoreActionDepth(static_cast<std::uint32_t>(
              activeDepthEagerDiscard_ ? WMTStoreActionDontCare : WMTStoreActionStore));
        }
        if (activeStencilStorePending_) {
          const bool discardS = (discardAspects & 4u) != 0u;
          const MTLStoreAction stencilAction =
              discardS ? MTLStoreActionDontCare : MTLStoreActionStore;
          [enc4 setStencilStoreAction:stencilAction];
          pool.updateSurfaceUndefinedAspectMask(
              activeDs_, discardS ? 0u : 4u, discardS ? 4u : 0u);
          if (countersEnabled_)
            perf::countRenderPassStoreActionStencil(static_cast<std::uint32_t>(stencilAction));
        } else if (activeStencilFormat_ != WMTPixelFormatInvalid && countersEnabled_) {
          perf::countRenderPassStoreActionStencil(static_cast<std::uint32_t>(
              activeStencilEagerDiscard_ ? WMTStoreActionDontCare : WMTStoreActionStore));
        }
        activeCbNeedsIntraFenceWait_ = true;
        [enc4 endEncoding];
        [enc4 release];
        cbHazardTracker_.recordRenderPass(
            std::span<const std::uint64_t>(
                activeWriteTextures_.owningTextures.data(), activeWriteTextures_.count),
            std::span<const std::uint64_t>(
                activePassHints_.sampledTexIds.data(), activePassHints_.sampledTexCount),
            !activePassHints_.valid || activePassHints_.readsAllTextures,
            activePassHints_.hasVertexSampledTex);
      }
      activeMetal4RenderEncoder_ = nullptr;
    } else if (activeRenderEncoder_) {
      id<MTLRenderCommandEncoder> mtlEnc = metal_direct::mtlRenderEncoder(activeRenderEncoder_);
      for (std::size_t i = 0u; i < 4u; ++i) {
        const std::uint8_t bit = static_cast<std::uint8_t>(1u << i);
        if ((activeColorStorePendingMask_ & bit) != 0u) {
          const bool discardC = (colorDiscardMask & bit) != 0u;
          const MTLStoreAction colorAction =
              discardC ? MTLStoreActionDontCare : MTLStoreActionStore;
          [mtlEnc setColorStoreAction:colorAction atIndex:i];
          pool.updateSurfaceUndefinedAspectMask(
              activeRts_[i], discardC ? 0u : 1u, discardC ? 1u : 0u);
          if (countersEnabled_) {
            perf::countRenderPassStoreActionColor(static_cast<std::uint32_t>(colorAction));
          }
        }
      }
      if (activeDepthStorePending_) {
        const bool discardD = (discardAspects & 2u) != 0u;
        const MTLStoreAction depthAction =
            discardD ? MTLStoreActionDontCare : MTLStoreActionStore;
        [mtlEnc setDepthStoreAction:depthAction];
        pool.updateSurfaceUndefinedAspectMask(
            activeDs_, discardD ? 0u : 2u, discardD ? 2u : 0u);
        if (countersEnabled_)
          perf::countRenderPassStoreActionDepth(static_cast<std::uint32_t>(depthAction));
      } else if (activeDepthFormat_ != WMTPixelFormatInvalid && countersEnabled_) {
        perf::countRenderPassStoreActionDepth(static_cast<std::uint32_t>(
            activeDepthEagerDiscard_ ? WMTStoreActionDontCare : WMTStoreActionStore));
      }
      if (activeStencilStorePending_) {
        const bool discardS = (discardAspects & 4u) != 0u;
        const MTLStoreAction stencilAction =
            discardS ? MTLStoreActionDontCare : MTLStoreActionStore;
        [mtlEnc setStencilStoreAction:stencilAction];
        pool.updateSurfaceUndefinedAspectMask(
            activeDs_, discardS ? 0u : 4u, discardS ? 4u : 0u);
        if (countersEnabled_)
          perf::countRenderPassStoreActionStencil(static_cast<std::uint32_t>(stencilAction));
      } else if (activeStencilFormat_ != WMTPixelFormatInvalid && countersEnabled_) {
        perf::countRenderPassStoreActionStencil(static_cast<std::uint32_t>(
            activeStencilEagerDiscard_ ? WMTStoreActionDontCare : WMTStoreActionStore));
      }
      updateIntraCbFenceRender((__bridge void*)mtlEnc);
      [mtlEnc endEncoding];
      cbHazardTracker_.recordRenderPass(
          std::span<const std::uint64_t>(
              activeWriteTextures_.owningTextures.data(), activeWriteTextures_.count),
          std::span<const std::uint64_t>(
              activePassHints_.sampledTexIds.data(), activePassHints_.sampledTexCount),
          !activePassHints_.valid || activePassHints_.readsAllTextures,
          activePassHints_.hasVertexSampledTex);
    }
    if (countersEnabled_) perf::countRenderPassEnd(perf::EncoderSplitReason::Final);
  }
  activeRenderEncoder_ = {};
  activeRenderEncoderOwner_ = {};
  resetPerPassEncoderBindings();
  activePassHints_ = {};
  activeWriteTextures_ = {};
  activeColorFormats_ = {};
  activeDepthFormat_ = activeStencilFormat_ = WMTPixelFormatInvalid;
  activeWidth_ = activeHeight_ = 0; activeSampleCount_ = 1;
  activeRts_ = {}; activeDs_ = {};
  activePassHasVisibilityBuffer_ = false;
  activePassVisibilityBufferHandle_ = NULL_OBJECT_HANDLE;
  activeColorStorePendingMask_ = 0u;
  activeColorDiscardMask_ = 0u;
  activeColorResolveMask_ = 0u;
  activeDepthStorePending_ = false;
  activeStencilStorePending_ = false;
  activeDepthEagerDiscard_ = false;
  activeStencilEagerDiscard_ = false;
  renderPassOpen_ = false;
}

bool MetalDirectBackendOps::emitImmediateClear(const D9CCommandChunkWireClear& clear,
    std::span<const D9CRect> clearRects, const std::array<core::Handle, 4>& rts,
    core::Handle ds, const D9CViewport& viewport, const D9CRect& scissor,
    bool scissorEnabled) {
  if (failed_ || clearRects.size() != clear.rectCount) return logDirectWireFailure(activeSeqId_);
  closeRenderPass();
  const auto facts = resolveAttachmentClearFacts(rts, ds, clear.flags, viewport, scissor, scissorEnabled);
  if (clearRects.empty() && canCoalescePendingClear(facts)) {
    PendingClearState pending{};
    pending.aspects = static_cast<std::uint8_t>(clear.flags & 7u);
    pending.colorARGB = clear.colorARGB; pending.z = clear.z; pending.stencil = clear.stencil;
    pending.renderTargets = rts; pending.depthStencil = ds;
    ActivePassWriteTextures writes{};
    const core::Handle clearDs =
        (pending.aspects & (2u | 4u)) == 0u
            ? core::Handle{}
            : ds;
    if (!openRenderPass(rts, clearDs, &pending, writes)) return logDirectWireFailure(activeSeqId_);
    closeRenderPass();
    return true;
  }
  // Legacy clipped-clear strategy: one exact-format/sample-count pass per
  // attachment, Load/Store and a fullscreen triangle clipped per rectangle.
  // Unlike the void legacy helper, every pipeline/encoder failure propagates.
  if (!ensureActiveCommandBuffer()) return logDirectWireFailure(activeSeqId_);
  const auto color = clearColor(clear.colorARGB);
  auto device = WMT::Reference<WMT::Device>(queue_.device());
  auto& cache = queue_.pipelineCache();
  auto& archive = queue_.shaderArchive();
  auto drawRects = [&](auto encoder, const resources::SurfaceRecord& s) {
    auto drawRect = [&](const D9CRect* r) {
      std::int64_t left = viewport.x, top = viewport.y;
      std::int64_t right = left + viewport.width, bottom = top + viewport.height;
      if (r) { left = std::max(left, std::int64_t(r->left)); top = std::max(top, std::int64_t(r->top));
        right = std::min(right, std::int64_t(r->right)); bottom = std::min(bottom, std::int64_t(r->bottom)); }
      // D3D9 Clear ignores the draw scissor; only viewport and pRects clip it.
      // The conservative fusion predicate may still route scissored state here.
      left = std::max<std::int64_t>(0, left); top = std::max<std::int64_t>(0, top);
      right = std::min<std::int64_t>(s.desc.width, right); bottom = std::min<std::int64_t>(s.desc.height, bottom);
      if (right <= left || bottom <= top) return;
      [encoder setScissorRect:MTLScissorRect{std::uint64_t(left), std::uint64_t(top),
          std::uint64_t(right - left), std::uint64_t(bottom - top)}];
      [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    };
    [encoder setViewport:MTLViewport{0, 0, double(s.desc.width), double(s.desc.height), 0, 1}];
    if (clearRects.empty()) drawRect(nullptr);
    else for (const auto& r : clearRects) drawRect(&r);
  };
  const bool useMetal4 = queue_.usesMetal4();
  id<MTLCommandBuffer> mtlCb = useMetal4 ? nil : metal_direct::mtlCommandBuffer(activeCommandBuffer_);
  auto& pool = queue_.pool();
  if (clear.flags & 1u) {
    for (auto h : rts) {
      const auto* s = findCachedSurface(h.value);
      if (!s || !s->texture) continue;
      if (s->isMemoryless) {
        if (!pool.promoteMemorylessSurfaceToPrivate(device, queue_.limits(), h, activeSeqId_)) {
          return logDirectWireFailure(activeSeqId_);
        }
        s = findCachedSurface(h.value);
        if (!s || !s->texture) continue;
      }
      const auto samples = std::max(1u, core::sampleCount(s->desc.multiSampleType));
      id<MTLTexture> mtlTex = metal_direct::mtlTexture(s->texture);
      auto pipeline = cache.getOrBuildFillPipeline(device,
          static_cast<WMTPixelFormat>([mtlTex pixelFormat]),
          &archive.reference(), &archive.path(), samples).get();
      if (!pipeline) return logDirectWireFailure(activeSeqId_);
      bool ok = false;
      if (useMetal4) {
        if (@available(macOS 26.0, *)) {
          @autoreleasepool {
            WMT::Buffer rgbaBuf{};
            std::uint64_t rgbaOff = 0u;
            std::byte* rgbaPtr = nullptr;
            const float rgba[4] = {color.r, color.g, color.b, color.a};
            if (!reserveConstBump(sizeof(rgba), 16u, sizeof(rgba), rgbaBuf, rgbaOff, rgbaPtr) || !rgbaPtr) {
              return logDirectWireFailure(activeSeqId_);
            }
            std::memcpy(rgbaPtr, rgba, sizeof(rgba));
            const std::uint64_t rgbaAddr =
                static_cast<std::uint64_t>([metal_direct::mtlBuffer(rgbaBuf) gpuAddress]) + rgbaOff;
            MTL4RenderPassDescriptor* desc4 = [[MTL4RenderPassDescriptor alloc] init];
            if (desc4) {
              MTLRenderPassColorAttachmentDescriptor* ca = desc4.colorAttachments[0];
              ca.texture = mtlTex;
              ca.loadAction = MTLLoadActionLoad;
              ca.storeAction = static_cast<MTLStoreAction>(
                  encoders::clearColorStoreAction(bool(s->resolveTexture)));
              if (s->resolveTexture) {
                ca.resolveTexture = metal_direct::mtlTexture(WMT::Texture{s->resolveTexture.handle});
              }
              id<MTL4CommandBuffer> cb4 =
                  (__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer;
              id<MTL4RenderCommandEncoder> encoder =
                  [cb4 renderCommandEncoderWithDescriptor:desc4];
              [desc4 release];
              if (encoder) {
                const std::uint64_t clearWriteId = resolveOwningTextureId(h);
                const auto clearPlan = cbHazardTracker_.planRenderPass(
                    std::span<const std::uint64_t>(&clearWriteId, 1u), {}, false, false);
                waitMetal4RenderBarrierPlan((__bridge void*)encoder, clearPlan);
                id<MTL4ArgumentTable> fsTable =
                    (__bridge id<MTL4ArgumentTable>)activeMetal4_.fsTable;
                [encoder setArgumentTable:fsTable atStages:MTLRenderStageFragment];
                [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
                [fsTable setAddress:rgbaAddr atIndex:0];
                drawRects(encoder, *s);
                activeCbNeedsIntraFenceWait_ = true;
                [encoder endEncoding];
                cbHazardTracker_.recordRenderPass(
                    std::span<const std::uint64_t>(&clearWriteId, 1u), {}, false, false);
                pool.updateSurfaceUndefinedAspectMask(h, 1u, 0u);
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
            ca.texture = mtlTex;
            ca.loadAction = MTLLoadActionLoad;
            ca.storeAction = static_cast<MTLStoreAction>(
                encoders::clearColorStoreAction(bool(s->resolveTexture)));
            if (s->resolveTexture) {
              ca.resolveTexture = metal_direct::mtlTexture(WMT::Texture{s->resolveTexture.handle});
            }
            id<MTLRenderCommandEncoder> encoder = [mtlCb renderCommandEncoderWithDescriptor:desc];
            [desc release];
            if (encoder) {
              const std::uint64_t clearWriteId = resolveOwningTextureId(h);
              const auto clearPlan = cbHazardTracker_.planRenderPass(
                  std::span<const std::uint64_t>(&clearWriteId, 1u), {}, false, false);
              waitIntraCbFenceRenderPlan((__bridge void*)encoder, clearPlan);
              const float rgba[4] = {color.r, color.g, color.b, color.a};
              [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
              [encoder setFragmentBytes:rgba length:sizeof(rgba) atIndex:0];
              drawRects(encoder, *s);
              updateIntraCbFenceRender((__bridge void*)encoder);
              [encoder endEncoding];
              cbHazardTracker_.recordRenderPass(
                  std::span<const std::uint64_t>(&clearWriteId, 1u), {}, false, false);
              pool.updateSurfaceUndefinedAspectMask(h, 1u, 0u);
              activeCbHasEncodedWork_ = true;
              ok = true;
            }
          }
        }
      }
      if (!ok) return logDirectWireFailure(activeSeqId_);
    }
  }
  const auto* s = findCachedSurface(ds.value);
  if (!s || !s->texture || !s->desc.depthStencil) return true;
  const bool hasDepth = convert::formatHasDepthAspect(s->desc.format);
  const bool hasStencil = convert::formatHasStencilAspect(s->desc.format);
  const bool writeDepth = hasDepth && (clear.flags & 2u);
  const bool writeStencil = hasStencil && (clear.flags & 4u);
  if (!writeDepth && !writeStencil) return true;
  if (s->isMemoryless) {
    if (!pool.promoteMemorylessSurfaceToPrivate(device, queue_.limits(), ds, activeSeqId_)) {
      return logDirectWireFailure(activeSeqId_);
    }
    s = findCachedSurface(ds.value);
    if (!s || !s->texture) return logDirectWireFailure(activeSeqId_);
  }
  id<MTLTexture> dsTex = metal_direct::mtlTexture(s->texture);
  const WMTPixelFormat dsFmt = static_cast<WMTPixelFormat>([dsTex pixelFormat]);
  auto pipeline = cache.getOrBuildDepthStencilClearPipeline(device,
      hasDepth ? dsFmt : 0u,
      hasStencil ? dsFmt : 0u,
      std::max(1u, core::sampleCount(s->desc.multiSampleType)), writeDepth, writeStencil,
      &archive.reference(), &archive.path()).get();
  if (!pipeline) return logDirectWireFailure(activeSeqId_);
  const std::size_t dssIdx = (writeDepth ? 1u : 0u) | (writeStencil ? 2u : 0u);
  auto& cachedDss = clearDepthStencilStates_[dssIdx];
  if (!cachedDss) {
    @autoreleasepool {
      MTLDepthStencilDescriptor* dsDesc = [[MTLDepthStencilDescriptor alloc] init];
      if (dsDesc) {
        dsDesc.depthCompareFunction = MTLCompareFunctionAlways;
        dsDesc.depthWriteEnabled = writeDepth;
        MTLStencilDescriptor* stencilDesc = [[MTLStencilDescriptor alloc] init];
        if (stencilDesc) {
          stencilDesc.stencilCompareFunction = MTLCompareFunctionAlways;
          stencilDesc.depthStencilPassOperation = MTLStencilOperationReplace;
          stencilDesc.writeMask = writeStencil ? 0xffu : 0u;
          stencilDesc.readMask = writeStencil ? 0xffu : 0u;
          dsDesc.frontFaceStencil = writeStencil ? stencilDesc : nil;
          dsDesc.backFaceStencil = writeStencil ? stencilDesc : nil;
          [stencilDesc release];
        }
        id<MTLDepthStencilState> dss =
            [metal_direct::mtlDevice(queue_.device()) newDepthStencilStateWithDescriptor:dsDesc];
        [dsDesc release];
        cachedDss = metal_direct::adoptNewRetained<WMT::DepthStencilState>(dss);
      }
    }
    if (!cachedDss) return logDirectWireFailure(activeSeqId_);
  }
  bool dsOk = false;
  if (useMetal4) {
    if (@available(macOS 26.0, *)) {
      @autoreleasepool {
        std::uint64_t depthAddr = 0u;
        if (writeDepth) {
          WMT::Buffer depthBuf{};
          std::uint64_t depthOff = 0u;
          std::byte* depthPtr = nullptr;
          if (!reserveConstBump(16u, 16u, 16u, depthBuf, depthOff, depthPtr) || !depthPtr) {
            return logDirectWireFailure(activeSeqId_);
          }
          const float depthVal = clear.z;
          std::memcpy(depthPtr, &depthVal, sizeof(depthVal));
          depthAddr =
              static_cast<std::uint64_t>([metal_direct::mtlBuffer(depthBuf) gpuAddress]) + depthOff;
        }
        MTL4RenderPassDescriptor* desc4 = [[MTL4RenderPassDescriptor alloc] init];
        if (desc4) {
          if (hasDepth) {
            desc4.depthAttachment.texture = dsTex;
            desc4.depthAttachment.loadAction = MTLLoadActionLoad;
            desc4.depthAttachment.storeAction = MTLStoreActionStore;
          }
          if (hasStencil) {
            desc4.stencilAttachment.texture = dsTex;
            desc4.stencilAttachment.loadAction = MTLLoadActionLoad;
            desc4.stencilAttachment.storeAction = MTLStoreActionStore;
          }
          id<MTL4CommandBuffer> cb4 =
              (__bridge id<MTL4CommandBuffer>)activeMetal4_.commandBuffer;
          id<MTL4RenderCommandEncoder> encoder =
              [cb4 renderCommandEncoderWithDescriptor:desc4];
          [desc4 release];
          if (encoder) {
            const std::uint64_t dsWriteId = resolveOwningTextureId(ds);
            const auto dsPlan = cbHazardTracker_.planRenderPass(
                std::span<const std::uint64_t>(&dsWriteId, 1u), {}, false, false);
            waitMetal4RenderBarrierPlan((__bridge void*)encoder, dsPlan);
            id<MTL4ArgumentTable> fsTable =
                (__bridge id<MTL4ArgumentTable>)activeMetal4_.fsTable;
            [encoder setArgumentTable:fsTable atStages:MTLRenderStageFragment];
            [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
            [encoder setDepthStencilState:metal_direct::mtlDepthStencil(WMT::DepthStencilState{cachedDss.handle})];
            [encoder setStencilReferenceValue:static_cast<std::uint8_t>(clear.stencil & 0xffu)];
            if (writeDepth) {
              [fsTable setAddress:depthAddr atIndex:0];
            }
            drawRects(encoder, *s);
            activeCbNeedsIntraFenceWait_ = true;
            [encoder endEncoding];
            cbHazardTracker_.recordRenderPass(
                std::span<const std::uint64_t>(&dsWriteId, 1u), {}, false, false);
            pool.updateSurfaceUndefinedAspectMask(
                ds, static_cast<std::uint8_t>((hasDepth ? 2u : 0u) | (hasStencil ? 4u : 0u)), 0u);
            activeCbHasEncodedWork_ = true;
            dsOk = true;
          }
        }
      }
    }
  } else {
    @autoreleasepool {
      MTLRenderPassDescriptor* desc = [[MTLRenderPassDescriptor alloc] init];
      if (desc) {
        if (hasDepth) {
          desc.depthAttachment.texture = dsTex;
          desc.depthAttachment.loadAction = MTLLoadActionLoad;
          desc.depthAttachment.storeAction = MTLStoreActionStore;
        }
        if (hasStencil) {
          desc.stencilAttachment.texture = dsTex;
          desc.stencilAttachment.loadAction = MTLLoadActionLoad;
          desc.stencilAttachment.storeAction = MTLStoreActionStore;
        }
        id<MTLRenderCommandEncoder> encoder = [mtlCb renderCommandEncoderWithDescriptor:desc];
        [desc release];
        if (encoder) {
          const std::uint64_t dsWriteId = resolveOwningTextureId(ds);
          const auto dsPlan = cbHazardTracker_.planRenderPass(
              std::span<const std::uint64_t>(&dsWriteId, 1u), {}, false, false);
          waitIntraCbFenceRenderPlan((__bridge void*)encoder, dsPlan);
          [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
          [encoder setDepthStencilState:metal_direct::mtlDepthStencil(WMT::DepthStencilState{cachedDss.handle})];
          [encoder setStencilReferenceValue:static_cast<std::uint8_t>(clear.stencil & 0xffu)];
          if (writeDepth) {
            const float depthVal = clear.z;
            [encoder setFragmentBytes:&depthVal length:sizeof(depthVal) atIndex:0];
          }
          drawRects(encoder, *s);
          updateIntraCbFenceRender((__bridge void*)encoder);
          [encoder endEncoding];
          cbHazardTracker_.recordRenderPass(
              std::span<const std::uint64_t>(&dsWriteId, 1u), {}, false, false);
          pool.updateSurfaceUndefinedAspectMask(
              ds, static_cast<std::uint8_t>((hasDepth ? 2u : 0u) | (hasStencil ? 4u : 0u)), 0u);
          activeCbHasEncodedWork_ = true;
          dsOk = true;
        }
      }
    }
  }
  if (!dsOk) return logDirectWireFailure(activeSeqId_);
  return true;
}

} // namespace dxmt9::direct_wire
