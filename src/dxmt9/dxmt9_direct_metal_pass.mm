#include "dxmt9_direct_metal_backend_internal.hpp"
#include "dxmt9_perf_counters.hpp"
#include "dxmt9_direct_wire_error.hpp"

#include "dxmt9_blit_encoders.hpp"
#include "dxmt9_direct_wire_query_adapter.hpp"
#include "dxmt9_metal_labels.hpp"
#include "util/log/log.hpp"

#include <algorithm>

namespace dxmt9::direct_wire {
namespace {
core::ColorRGBA clearColor(std::uint32_t argb) {
  constexpr float scale = 1.0f / 255.0f;
  return {float((argb >> 16) & 255) * scale, float((argb >> 8) & 255) * scale,
          float(argb & 255) * scale, float(argb >> 24) * scale};
}

bool viewportCovers(const D9CViewport& vp, const resources::SurfaceRecord& s) {
  return vp.x == 0 && vp.y == 0 && vp.width >= s.desc.width && vp.height >= s.desc.height;
}
bool scissorCovers(const D9CRect& r, const resources::SurfaceRecord& s) {
  return r.left <= 0 && r.top <= 0 && std::int64_t(r.right) >= s.desc.width &&
      std::int64_t(r.bottom) >= s.desc.height;
}
} // namespace

std::uint64_t MetalDirectBackendOps::resolveOwningTextureId(core::Handle h) const {
  if (!h) return 0;
  if (const auto* s = queue_.pool().findSurface(h.value); s && s->aliasTexture)
    return s->aliasTexture.value;
  // Texture handles already name their owning record; standalone surfaces
  // have no TextureRecord and use their generation-qualified surface identity.
  return h.value;
}

PendingClearEligibilityInput MetalDirectBackendOps::resolveAttachmentClearFacts(
    const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t flags,
    const D9CViewport& viewport, const D9CRect& scissor, bool scissorEnabled) const {
  PendingClearEligibilityInput f{};
  f.requestedAspects = (flags & ~7u) ? 0 : static_cast<std::uint8_t>(flags);
  f.scissorEnabled = scissorEnabled;
  f.viewportCoversAttachment = true;
  f.scissorCoversAttachment = true;
  f.preservesUnclearedAspects = true;
  const resources::SurfaceRecord* first = nullptr;
  bool compatible = true;
  auto inspect = [&](const resources::SurfaceRecord& s) {
    f.viewportCoversAttachment &= viewportCovers(viewport, s);
    f.scissorCoversAttachment &= scissorCovers(scissor, s);
    if (first) {
      compatible &= first->desc.width == s.desc.width && first->desc.height == s.desc.height &&
          core::sampleCount(first->desc.multiSampleType) == core::sampleCount(s.desc.multiSampleType);
    } else first = &s;
  };
  bool hasColor = false, allColor = true;
  for (auto h : rts) {
    if (!h) continue;
    const auto* s = queue_.pool().findSurface(h.value);
    if (!s || !s->texture || s->desc.depthStencil) { allColor = false; continue; }
    hasColor = true;
    inspect(*s);
  }
  if (hasColor && allColor) f.backingPresentAspects |= 1u;
  if (const auto* s = queue_.pool().findSurface(ds.value);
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
    std::uint8_t eagerDiscardAspects) {
  writesOut = {};
  if (failed_ || renderPassOpen_) return logDirectWireFailure(activeSeqId_);
  WMTRenderPassInfo info{};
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
  const auto color = clearColor(clear ? clear->colorARGB : 0);
  for (std::size_t i = 0; i < rts.size(); ++i) {
    const auto* s = queue_.pool().findSurface(rts[i].value);
    if (!s || !s->texture) {
      if (rts[i] && (!s || s->desc.format != core::Format::NullRt)) return logDirectWireFailure(activeSeqId_);
      continue;
    }
    if (s->desc.depthStencil || !include(*s, rts[i])) return logDirectWireFailure(activeSeqId_);
    auto& a = info.colors[i];
    a.texture = s->texture.handle;
    formats[i] = WMT::Texture{s->texture.handle}.pixelFormat();
    const bool clearing = clear && (clear->aspects & 1u) && clear->renderTargets[i] == rts[i];
    a.load_action = clearing ? WMTLoadActionClear : WMTLoadActionLoad;
    a.store_action = encoders::clearColorStoreAction(bool(s->resolveTexture));
    a.resolve_texture = s->resolveTexture.handle;
    a.clear_color = {color.r, color.g, color.b, color.a};
  }
  bool depthStorePending = false, stencilStorePending = false;
  bool depthEagerDiscard = false, stencilEagerDiscard = false;
  if (ds) {
    const auto* s = queue_.pool().findSurface(ds.value);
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
    const bool match = clear && clear->depthStencil == ds;
    const bool deferStore = deferredDsStoreActionEnabled();
    if (convert::formatHasDepthAspect(s->desc.format)) {
      depthFormat = WMT::Texture{s->texture.handle}.pixelFormat();
      info.depth.texture = s->texture.handle;
      info.depth.load_action = match && (clear->aspects & 2u) ? WMTLoadActionClear : WMTLoadActionLoad;
      depthEagerDiscard = !deferStore && ((eagerDiscardAspects & 2u) != 0u);
      info.depth.store_action = deferStore
          ? WMTStoreActionUnknown
          : (depthEagerDiscard ? WMTStoreActionDontCare : WMTStoreActionStore);
      depthStorePending = deferStore;
      info.depth.clear_depth = clear ? clear->z : 1.0;
    }
    if (convert::formatHasStencilAspect(s->desc.format)) {
      stencilFormat = WMT::Texture{s->texture.handle}.pixelFormat();
      info.stencil.texture = s->texture.handle;
      info.stencil.load_action = match && (clear->aspects & 4u) ? WMTLoadActionClear : WMTLoadActionLoad;
      stencilEagerDiscard = !deferStore && ((eagerDiscardAspects & 4u) != 0u);
      info.stencil.store_action = deferStore
          ? WMTStoreActionUnknown
          : (stencilEagerDiscard ? WMTStoreActionDontCare : WMTStoreActionStore);
      stencilStorePending = deferStore;
      info.stencil.clear_stencil = clear ? clear->stencil : 0;
    }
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
  info.render_target_width = width;
  info.render_target_height = height;
  auto scope = getDirectWireActiveOcclusionScope(queue_);
  const bool attachVisibility =
      (scope && scope->count) ||
      (inPassOcclusionEnabled() && deviceUsesOcclusionQueries_);
  std::size_t visSlot = 0;
  bool reserveVisSlot = false;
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
    info.visibility_buffer = activeCbVisibility_.buffer.handle;
    if (reserveVisSlot) {
      occlusionContributions_.reserve(occlusionContributions_.size() + 1);
    }
  }
  auto encoder = activeCommandBuffer_.renderCommandEncoder(info);
  if (!encoder) {
    if (scope) scope->fail();
    return logDirectWireFailure(activeSeqId_); // Nil is terminal.
  }
  activePassHasVisibilityBuffer_ = attachVisibility;
  activePassVisibilityBufferHandle_ =
      attachVisibility ? activeCbVisibility_.buffer.handle : NULL_OBJECT_HANDLE;
  if (reserveVisSlot) {
    encoder.setVisibilityResultMode(
        WMTVisibilityResultModeCounting, visSlot * sizeof(std::uint64_t));
    for (std::size_t i = 0; i < scope->count; ++i)
      scope->results[i]->pending.fetch_add(1, std::memory_order_relaxed);
    occlusionContributions_.push_back(
        {std::move(scope), &activeCbVisibility_.ptr[visSlot]});
  }
  activeRenderEncoderOwner_ = WMT::Reference<WMT::RenderCommandEncoder>(encoder);
  activeRenderEncoder_ = encoder;
  activeColorFormats_ = formats;
  activeDepthFormat_ = depthFormat; activeStencilFormat_ = stencilFormat;
  activeWidth_ = width; activeHeight_ = height; activeSampleCount_ = samples;
  activeRts_ = rts; activeDs_ = ds;
  writesOut = activeWriteTextures_ = writes;
  boundTexShapes_ = {};
  resetPerPassEncoderBindings();
  renderPassOpen_ = true;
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
    WMTBufferInfo bufferInfo{};
    bufferInfo.length = kVisibilitySlotsPerBuffer * sizeof(std::uint64_t);
    bufferInfo.options = WMTResourceStorageModeShared;
    next.buffer = queue_.device().newBuffer(bufferInfo);
    next.ptr = static_cast<std::uint64_t*>(bufferInfo.memory.ptr);
    if (!next.buffer || !next.ptr) {
      return false;
    }
    next.buffer.setLabel(labels::makeLabelStringFmt("direct_wire_visibility_pool"));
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
  hasBoundFfpPs_ = false;
  hasBoundVolatile_ = false;
  hasBoundArgbuf_ = false;
  lastArgbufSlotCount_ = 0;
  lastDrawUsedResourceArray_ = false;
  boundArgbufVsBuffer_ = NULL_OBJECT_HANDLE;
  boundArgbufFsBuffer_ = NULL_OBJECT_HANDLE;
  currentArgbufFragTex_ = {};
  currentArgbufFragSamp_ = {};
  usedArgbufBuffers_.clear();
  usedArgbufTextures_.clear();
  lastStencilRef_ = 0;
}

void MetalDirectBackendOps::closeRenderPass() {
  closeRenderPassWithDiscard(0u);
}

void MetalDirectBackendOps::closeRenderPassWithDiscard(std::uint8_t discardAspects) {
  if (renderPassOpen_) {
    if (activeRenderEncoder_) {
      if (activeDepthStorePending_) {
        const WMTStoreAction depthAction =
            (discardAspects & 2u) ? WMTStoreActionDontCare : WMTStoreActionStore;
        activeRenderEncoder_.setDepthStoreAction(depthAction);
        if (countersEnabled_)
          perf::countRenderPassStoreActionDepth(static_cast<std::uint32_t>(depthAction));
      } else if (activeDepthFormat_ != WMTPixelFormatInvalid && countersEnabled_) {
        perf::countRenderPassStoreActionDepth(static_cast<std::uint32_t>(
            activeDepthEagerDiscard_ ? WMTStoreActionDontCare : WMTStoreActionStore));
      }
      if (activeStencilStorePending_) {
        const WMTStoreAction stencilAction =
            (discardAspects & 4u) ? WMTStoreActionDontCare : WMTStoreActionStore;
        activeRenderEncoder_.setStencilStoreAction(stencilAction);
        if (countersEnabled_)
          perf::countRenderPassStoreActionStencil(static_cast<std::uint32_t>(stencilAction));
      } else if (activeStencilFormat_ != WMTPixelFormatInvalid && countersEnabled_) {
        perf::countRenderPassStoreActionStencil(static_cast<std::uint32_t>(
            activeStencilEagerDiscard_ ? WMTStoreActionDontCare : WMTStoreActionStore));
      }
      activeRenderEncoder_.endEncoding();
    }
    if (countersEnabled_) perf::countRenderPassEnd(perf::EncoderSplitReason::Final);
  }
  activeRenderEncoder_ = {};
  activeRenderEncoderOwner_ = {};
  resetPerPassEncoderBindings();
  activeWriteTextures_ = {};
  activeColorFormats_ = {};
  activeDepthFormat_ = activeStencilFormat_ = WMTPixelFormatInvalid;
  activeWidth_ = activeHeight_ = 0; activeSampleCount_ = 1;
  activeRts_ = {}; activeDs_ = {};
  activePassHasVisibilityBuffer_ = false;
  activePassVisibilityBufferHandle_ = NULL_OBJECT_HANDLE;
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
    if (!openRenderPass(rts, ds, &pending, writes)) return logDirectWireFailure(activeSeqId_);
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
  auto drawRects = [&](WMT::RenderCommandEncoder encoder, const resources::SurfaceRecord& s) {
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
      encoder.setScissorRect({std::uint64_t(left), std::uint64_t(top),
                             std::uint64_t(right - left), std::uint64_t(bottom - top)});
      encoder.drawPrimitives(WMTPrimitiveTypeTriangle, 0, 3);
    };
    encoder.setViewport({0, 0, double(s.desc.width), double(s.desc.height), 0, 1});
    if (clearRects.empty()) drawRect(nullptr);
    else for (const auto& r : clearRects) drawRect(&r);
  };
  if (clear.flags & 1u) {
    for (auto h : rts) {
      const auto* s = queue_.pool().findSurface(h.value);
      if (!s || !s->texture) continue;
      const auto samples = std::max(1u, core::sampleCount(s->desc.multiSampleType));
      auto pipeline = cache.getOrBuildFillPipeline(device, color, WMT::Texture{s->texture.handle}.pixelFormat(),
          &archive.reference(), &archive.path(), samples).get();
      if (!pipeline) return logDirectWireFailure(activeSeqId_);
      WMTRenderPassInfo info{};
      info.colors[0].texture = s->texture.handle;
      info.colors[0].load_action = WMTLoadActionLoad;
      info.colors[0].store_action = encoders::clearColorStoreAction(bool(s->resolveTexture));
      info.colors[0].resolve_texture = s->resolveTexture.handle;
      auto encoder = activeCommandBuffer_.renderCommandEncoder(info);
      if (!encoder) return logDirectWireFailure(activeSeqId_);
      encoder.setRenderPipelineState(pipeline);
      drawRects(encoder, *s);
      encoder.endEncoding();
    }
  }
  const auto* s = queue_.pool().findSurface(ds.value);
  if (!s || !s->texture || !s->desc.depthStencil) return true;
  const bool hasDepth = convert::formatHasDepthAspect(s->desc.format);
  const bool hasStencil = convert::formatHasStencilAspect(s->desc.format);
  const bool writeDepth = hasDepth && (clear.flags & 2u);
  const bool writeStencil = hasStencil && (clear.flags & 4u);
  if (!writeDepth && !writeStencil) return true;
  auto pipeline = cache.getOrBuildDepthStencilClearPipeline(device, clear.z,
      hasDepth ? WMT::Texture{s->texture.handle}.pixelFormat() : 0u,
      hasStencil ? WMT::Texture{s->texture.handle}.pixelFormat() : 0u,
      std::max(1u, core::sampleCount(s->desc.multiSampleType)), writeDepth, writeStencil,
      &archive.reference(), &archive.path()).get();
  if (!pipeline) return logDirectWireFailure(activeSeqId_);
  const std::size_t dssIdx = (writeDepth ? 1u : 0u) | (writeStencil ? 2u : 0u);
  auto& cachedDss = clearDepthStencilStates_[dssIdx];
  if (!cachedDss) {
    WMTDepthStencilInfo state{};
    state.depth_compare_function = WMTCompareFunctionAlways;
    state.depth_write_enabled = writeDepth;
    state.front_stencil.enabled = writeStencil;
    state.front_stencil.stencil_compare_function = WMTCompareFunctionAlways;
    state.front_stencil.depth_stencil_pass_op = WMTStencilOperationReplace;
    state.front_stencil.write_mask = state.front_stencil.read_mask = 0xffu;
    state.back_stencil = state.front_stencil;
    cachedDss = device.newDepthStencilState(state);
    if (!cachedDss) return logDirectWireFailure(activeSeqId_);
  }
  WMTRenderPassInfo info{};
  if (hasDepth) {
    info.depth.texture = s->texture.handle; info.depth.load_action = WMTLoadActionLoad;
    info.depth.store_action = WMTStoreActionStore;
  }
  if (hasStencil) {
    info.stencil.texture = s->texture.handle; info.stencil.load_action = WMTLoadActionLoad;
    info.stencil.store_action = WMTStoreActionStore;
  }
  auto encoder = activeCommandBuffer_.renderCommandEncoder(info);
  if (!encoder) return logDirectWireFailure(activeSeqId_);
  encoder.setRenderPipelineState(pipeline);
  encoder.setDepthStencilState(WMT::DepthStencilState{cachedDss.handle},
      static_cast<std::uint8_t>(clear.stencil & 0xffu));
  drawRects(encoder, *s);
  encoder.endEncoding();
  return true;
}

} // namespace dxmt9::direct_wire
