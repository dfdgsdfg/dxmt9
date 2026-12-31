// @formal-binding: domain=pass_lowering lean=Dxmt9Semantics.TbdrPassKernelSemantics
// @formal-binding: domain=pass_lowering lean=Dxmt9Semantics.RectBlitClearSemantics tla=formal/tla/direct_wire/ComputeEncoderCoalescing.tla
#include "metal/encoder/dxmt9_direct_metal_backend_internal.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal/abi/dxmt9_direct_wire_error.hpp"
#include "metal/abi/dxmt9_direct_wire_query_adapter.hpp"
#include "metal/hal/dxmt9_blit_encoders.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "generated/d3d9_resource_copy_tables.generated.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

namespace dxmt9::direct_wire {
namespace {
template <typename T>
bool decode(std::span<const std::byte> bytes, T& value) {
  if (bytes.size() < sizeof(T)) return false;
  std::memcpy(&value, bytes.data(), sizeof(T));
  return true;
}
core::Handle handleAt(std::span<const DirectWireHandleRef> handles, std::uint32_t index,
                      std::uint32_t kind) {
  return index < handles.size() && handles[index].kind == kind ? handles[index].handle
                                                               : core::Handle{};
}
core::Rect rect(const D9CRect& r) {
  return {r.left, r.top, r.right, r.bottom};
}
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
}  // namespace

void* MetalDirectBackendOps::ensureActiveComputeEncoder(const CbBarrierPlan& plan,
                                                        std::uint64_t readTexId,
                                                        std::uint64_t destTexId,
                                                        std::uint64_t readSubMask,
                                                        std::uint64_t destSubMask) noexcept {
  if (@available(macOS 26.0, *)) {
    const std::uint64_t effReadMask = generated::computeEffectiveSubresourceMask(readSubMask);
    const std::uint64_t effDestMask = generated::computeEffectiveSubresourceMask(destSubMask);
    auto overlaps = [](const std::vector<ComputeSubresourceAccess>& list, std::uint64_t id,
                       std::uint64_t mask) noexcept -> bool {
      if (id == 0u) return false;
      for (const auto& entry : list) {
        if (generated::computeSubresourceOverlaps(entry.id, id, entry.subMask, mask)) return true;
      }
      return false;
    };
    id<MTL4ComputeCommandEncoder> comp =
        activeMetal4ComputeEncoder_
            ? metal_direct::objcGet<id<MTL4ComputeCommandEncoder>>(activeMetal4ComputeEncoder_)
            : nil;
    if (!comp) {
      id<MTL4CommandBuffer> cb4 =
          metal_direct::objcCast<id<MTL4CommandBuffer>>(activeMetal4_.commandBuffer);
      comp = cb4 ? [cb4 computeCommandEncoder] : nil;
      if (!comp) {
        return nullptr;
      }
      activeMetal4ComputeEncoder_ =
          metal_direct::retainObjC<metal_base::Mtl4ComputeEncoderTag>(comp);
      activeComputeWrittenTextures_.clear();
      activeComputeReadTextures_.clear();
      waitMetal4ComputeBarrierPlan(activeMetal4ComputeEncoder_.get(), plan);
      beginComputeStageBoundaryTimestamp(activeMetal4ComputeEncoder_.get());
    } else {
      // Wait for any prior-encoder queue barrier (including prior external or
      // fence-evicted Blit->Blit hazards) or prior encoder fences. `planBlit`
      // only reflects previously closed encoders / external blits, never work
      // recorded inside this currently-open coalesced compute encoder.
      if (plan.waitNeeded || plan.fenceWaitCount > 0u) {
        waitMetal4ComputeBarrierPlan(activeMetal4ComputeEncoder_.get(), plan);
      }
      // Intra-encoder RAW/WAW/WAR barrier inside this coalesced compute encoder.
      // Disjoint `(mip, slice)` uploads to the same texture share one encoder
      // without intra-encoder barriers; overlapping subresources synchronize.
      const bool rawOrWaw = overlaps(activeComputeWrittenTextures_, readTexId, effReadMask) ||
                            overlaps(activeComputeWrittenTextures_, destTexId, effDestMask);
      const bool war = !rawOrWaw && overlaps(activeComputeReadTextures_, destTexId, effDestMask);
      const std::uint8_t barrierKind = generated::computeIntraBarrierKind(rawOrWaw, war);
      if (barrierKind == 2u) {
        if (loweringTrace_) {
          loweringTrace_->recordBarrier(cb_stage::Blit, cb_stage::Blit, true);
        }
        [comp barrierAfterEncoderStages:MTLStageBlit
                    beforeEncoderStages:MTLStageBlit
                      visibilityOptions:MTL4VisibilityOptionDevice];
      } else if (barrierKind == 1u) {
        if (loweringTrace_) {
          loweringTrace_->recordBarrier(cb_stage::Blit, cb_stage::Blit, false);
        }
        [comp barrierAfterEncoderStages:MTLStageBlit
                    beforeEncoderStages:MTLStageBlit
                      visibilityOptions:MTL4VisibilityOptionNone];
      }
      if (generated::computeClearWrittenAfterBarrier(barrierKind)) {
        activeComputeWrittenTextures_.clear();
      }
      if (generated::computeClearReadAfterBarrier(barrierKind)) {
        activeComputeReadTextures_.clear();
      }
    }
    if (readTexId != 0u) {
      activeComputeReadTextures_.push_back({readTexId, effReadMask});
    }
    if (destTexId != 0u) {
      activeComputeWrittenTextures_.push_back({destTexId, effDestMask});
    }
    return activeMetal4ComputeEncoder_.get();
  }
  return nullptr;
}

void MetalDirectBackendOps::closeComputeEncoder() noexcept {
  if (!activeMetal4ComputeEncoder_) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4ComputeCommandEncoder> comp =
          metal_direct::objcGet<id<MTL4ComputeCommandEncoder>>(activeMetal4ComputeEncoder_);
      const auto upd = cbHazardTracker_.finishComputeEncoder();
      updateMetal4ComputeFence(activeMetal4ComputeEncoder_.get(), upd);
      endComputeStageBoundaryTimestamp(activeMetal4ComputeEncoder_.get());
      [comp endEncoding];
    }
  }
  activeMetal4ComputeEncoder_.reset();
  activeComputeWrittenTextures_.clear();
  activeComputeReadTextures_.clear();
}

bool rectsOverlap(const core::Rect& a, const core::Rect& b) noexcept {
  return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
}

bool MetalDirectBackendOps::copySurfaceWithFence(core::Handle srcH, core::Handle dstH,
                                                 const resources::SurfaceRecord& src,
                                                 const resources::SurfaceRecord& dst,
                                                 const core::Rect& from, const core::Rect& to,
                                                 bool resolve) {
  const std::uint32_t srcSamples = core::sampleCount(src.desc.multiSampleType);
  const std::uint32_t dstSamples = core::sampleCount(dst.desc.multiSampleType);
  const bool matchingMsaaDepth =
      !resolve && src.desc.depthStencil && dst.desc.depthStencil && srcSamples == dstSamples;
  if (!validRect(from, src) || !validRect(to, dst) ||
      from.right - from.left != to.right - to.left ||
      from.bottom - from.top != to.bottom - to.top || (!matchingMsaaDepth && dstSamples > 1) ||
      (!resolve && !matchingMsaaDepth && srcSamples > 1) ||
      (resolve && srcSamples > 1 && !src.resolveTexture))
    return false;
  bool ok = false;
  id<MTLTexture> srcTex = metal_direct::mtlTexture(metal_base::MtlTextureRef{
      resolve && src.resolveTexture ? src.resolveTexture.handle : src.texture.handle});
  id<MTLTexture> dstTex = metal_direct::mtlTexture(metal_base::MtlTextureRef{dst.texture.handle});
  const bool formatCompatible =
      src.desc.format == dst.desc.format || (src.desc.depthStencil && dst.desc.depthStencil &&
                                             [srcTex pixelFormat] == [dstTex pixelFormat]);
  if (!formatCompatible) return false;
  const bool sameSubresource =
      (srcTex == dstTex && src.slice == dst.slice && src.level == dst.level);
  if (sameSubresource && from.left == to.left && from.top == to.top && from.right == to.right &&
      from.bottom == to.bottom) {
    return true;
  }
  const bool needsOverlapStaging = sameSubresource && rectsOverlap(from, to);
  const std::uint64_t srcOwnerId = resolveOwningTextureId(srcH);
  const std::uint64_t dstOwnerId = resolveOwningTextureId(dstH);
  const std::uint64_t srcSubMask =
      src.aliasTexture ? CbHazardTracker::subresourceMask(src.parentLevel, src.parentSlice)
                       : CbHazardTracker::subresourceMask(src.level, src.slice);
  const std::uint64_t dstSubMask =
      dst.aliasTexture ? CbHazardTracker::subresourceMask(dst.parentLevel, dst.parentSlice)
                       : CbHazardTracker::subresourceMask(dst.level, dst.slice);
  const auto blitPlan =
      cbHazardTracker_.planBlit(srcOwnerId, dstOwnerId, true, srcSubMask, dstSubMask);
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      const MTLSize copySize = MTLSizeMake(std::uint64_t(from.right - from.left),
                                           std::uint64_t(from.bottom - from.top), 1);
      metal_base::MtlTextureHandle stagingHandleObj{};
      id<MTLTexture> stagingTex = nil;
      if (needsOverlapStaging) {
        id<MTLDevice> dev = metal_direct::mtlDevice(queue_.device());
        MTLTextureDescriptor* stDesc =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:[srcTex pixelFormat]
                                                               width:copySize.width
                                                              height:copySize.height
                                                           mipmapped:NO];
        if (stDesc) {
          stDesc.storageMode = MTLStorageModePrivate;
          stDesc.usage = MTLTextureUsageShaderRead;
          if ([srcTex sampleCount] > 1u) {
            stDesc.textureType = MTLTextureType2DMultisample;
            stDesc.sampleCount = [srcTex sampleCount];
          }
          stagingHandleObj = metal_direct::adoptNewRetained<metal_base::MtlTextureHandle>(
              [dev newTextureWithDescriptor:stDesc]);
        }
        if (!stagingHandleObj) return false;
        stagingTex = metal_direct::mtlTexture(metal_base::MtlTextureRef{stagingHandleObj.handle});
        resources::Pool::StagingCopy keepAlive{};
        keepAlive.destTexture = std::move(stagingHandleObj);
        pinInlineStagingResidency(queue_.residencySet(), keepAlive);
        cbInlineStagingCopies_.push_back(std::move(keepAlive));
      }
      void* rawComp =
          ensureActiveComputeEncoder(blitPlan, srcOwnerId, dstOwnerId, srcSubMask, dstSubMask);
      id<MTL4ComputeCommandEncoder> comp =
          metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(rawComp);
      if (comp) {
        if (stagingTex) {
          [comp copyFromTexture:srcTex
                    sourceSlice:src.slice
                    sourceLevel:src.level
                   sourceOrigin:MTLOriginMake(std::uint64_t(from.left), std::uint64_t(from.top), 0)
                     sourceSize:copySize
                      toTexture:stagingTex
               destinationSlice:0
               destinationLevel:0
              destinationOrigin:MTLOriginMake(0, 0, 0)];
          [comp barrierAfterEncoderStages:MTLStageBlit
                      beforeEncoderStages:MTLStageBlit
                        visibilityOptions:MTL4VisibilityOptionDevice];
          [comp copyFromTexture:stagingTex
                    sourceSlice:0
                    sourceLevel:0
                   sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:copySize
                      toTexture:dstTex
               destinationSlice:dst.slice
               destinationLevel:dst.level
              destinationOrigin:MTLOriginMake(std::uint64_t(to.left), std::uint64_t(to.top), 0)];
        } else {
          [comp copyFromTexture:srcTex
                    sourceSlice:src.slice
                    sourceLevel:src.level
                   sourceOrigin:MTLOriginMake(std::uint64_t(from.left), std::uint64_t(from.top), 0)
                     sourceSize:copySize
                      toTexture:dstTex
               destinationSlice:dst.slice
               destinationLevel:dst.level
              destinationOrigin:MTLOriginMake(std::uint64_t(to.left), std::uint64_t(to.top), 0)];
        }
        cbHazardTracker_.recordActiveComputeBlit(srcOwnerId, dstOwnerId, srcSubMask, dstSubMask);
        ok = true;
      }
    }
  }
  return ok;
}

bool MetalDirectBackendOps::emitQueryIssue(std::span<const std::byte> payload,
                                           std::span<const DirectWireHandleRef> handles,
                                           std::uint64_t seq) {
  D9CCommandChunkWireQueryIssue issue{};
  if (failed_ || renderPassOpen_ || !decode(payload, issue))
    return logDirectWireFailure(activeSeqId_);
  auto h = handleAt(handles, issue.queryHandleIndex, D9C_CHUNK_HANDLE_KIND_QUERY);
  if (!h || !seq) return logDirectWireFailure(seq);
  const auto adapter =
      cachedQueryAdapter_.issue ? cachedQueryAdapter_ : queue_.directQueryAdapter();
  if (!adapter.issue) return logDirectWireFailure(seq);
  auto outcome = adapter.issue(adapter.userdata, h.value, issue.flags, seq);
  if (!outcome.ok) return logDirectWireFailure(seq);
  if (outcome.occlusionScopeChanged || outcome.timestampResult) {
    if (!ensureActiveCommandBuffer()) return logDirectWireFailure(seq);
    if (outcome.occlusionScopeChanged) {
      deviceUsesOcclusionQueries_ = true;
      queue_.setActiveOcclusionScope(std::move(outcome.activeOcclusionScope));
    }
    if (outcome.timestampResult) {
      recordTimestampQuery(std::move(outcome.timestampResult), /*inPass=*/false, seq);
    }
    activeCbHasEncodedWork_ = true;
  }
  if (loweringTrace_) {
    loweringTrace_->recordQuery(activeTraceOpId_);
  }
  return true;
}

InPassQueryResult MetalDirectBackendOps::tryEmitInPassQueryIssue(
    std::span<const std::byte> payload, std::span<const DirectWireHandleRef> handles,
    std::uint64_t seq) {
  if (!inPassOcclusionEnabled()) return InPassQueryResult::NeedsPassClose;
  if (failed_ || !renderPassOpen_ || !activeMetal4RenderEncoder_)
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
  const auto adapter =
      cachedQueryAdapter_.issue ? cachedQueryAdapter_ : queue_.directQueryAdapter();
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
       !activeCbVisibility_.ptr || activeCbVisibilityNextSlot_ >= kVisibilitySlotsPerBuffer)) {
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
    queue_.setActiveOcclusionScope(scope);
    if (activePassVisibilityCounting_) {
      if (@available(macOS 26.0, *)) {
        [metal_direct::objcGet<id<MTL4RenderCommandEncoder>>(activeMetal4RenderEncoder_)
            setVisibilityResultMode:MTLVisibilityResultModeDisabled
                             offset:0];
      }
      activePassVisibilityCounting_ = false;
    }
    deferredOcclusionScope_ = (scope && scope->count) ? std::move(scope) : nullptr;
  }
  if (outcome.timestampResult) {
    recordTimestampQuery(std::move(outcome.timestampResult), /*inPass=*/true, seq);
  }
  if (loweringTrace_) {
    loweringTrace_->recordQuery(activeTraceOpId_);
  }
  return InPassQueryResult::Handled;
}

bool MetalDirectBackendOps::armDeferredOcclusionScopeForDraw() noexcept {
  if (!deferredOcclusionScope_ || !deferredOcclusionScope_->count) {
    return true;
  }
  if (!activePassHasVisibilityBuffer_ || !activeMetal4RenderEncoder_ ||
      activePassVisibilityBufferHandle_ != activeCbVisibility_.buffer.handle ||
      !activeCbVisibility_.ptr || activeCbVisibilityNextSlot_ >= kVisibilitySlotsPerBuffer) {
    deferredOcclusionScope_->fail();
    deferredOcclusionScope_.reset();
    return false;
  }
  const std::size_t slot = activeCbVisibilityNextSlot_++;
  activeCbVisibility_.ptr[slot] = 0;
  if (@available(macOS 26.0, *)) {
    [metal_direct::objcGet<id<MTL4RenderCommandEncoder>>(activeMetal4RenderEncoder_)
        setVisibilityResultMode:MTLVisibilityResultModeCounting
                         offset:slot * sizeof(std::uint64_t)];
  }
  for (std::size_t i = 0; i < deferredOcclusionScope_->count; ++i) {
    deferredOcclusionScope_->results[i]->pending.fetch_add(1, std::memory_order_relaxed);
  }
  occlusionContributions_.push_back(
      {std::move(deferredOcclusionScope_), &activeCbVisibility_.ptr[slot]});
  deferredOcclusionScope_.reset();
  activePassVisibilityCounting_ = true;
  return true;
}

bool MetalDirectBackendOps::emitReadback(std::span<const std::byte> payload,
                                         std::span<const DirectWireHandleRef> handles) {
  D9CCommandChunkWireReadback wire{};
  if (failed_ || renderPassOpen_ || !decode(payload, wire))
    return logDirectWireFailure(activeSeqId_);
  const auto srcH = handleAt(handles, wire.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
  const auto dstH = handleAt(handles, wire.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
  auto* src = findCachedSurface(srcH.value);
  auto* dst = findCachedSurface(dstH.value);
  if (!validSurface(src) || !validSurface(dst) || !ensureActiveCommandBuffer())
    return logDirectWireFailure(activeSeqId_);
  auto& pool = queue_.pool();
  if (src->isMemoryless && !src->resolveTexture) {
    if (!promoteMemorylessSurfaceChecked(srcH)) {
      return false;
    }
    src = findCachedSurface(srcH.value);
  }
  if (dst->isMemoryless) {
    if (!promoteMemorylessSurfaceChecked(dstH)) {
      return false;
    }
    dst = findCachedSurface(dstH.value);
  }
  if (!validSurface(src) || !validSurface(dst)) return logDirectWireFailure(activeSeqId_);
  // The producer waits on the chunk tail; this copy must not commit a separate
  // CB or publish completion ahead of the direct queue's successful waterline.
  if (!copySurfaceWithFence(srcH, dstH, *src, *dst, fullRect(*src), fullRect(*dst), true))
    return false;
  if (loweringTrace_) {
    const std::uint64_t srcSm = resolveSurfaceSubresourceMask(srcH);
    loweringTrace_->recordReadback(activeTraceOpId_, resolveOwningTextureId(srcH),
                                   tbdrFirstSubBit(srcSm), srcSm);
  }
  pool.updateSurfaceUndefinedAspectMask(dstH, 1u, 0u);
  activeCbHasEncodedWork_ = true;
  return true;
}

void MetalDirectBackendOps::notifyPresentDiscard(core::Handle autoDepthStencil,
                                                 bool discardBackbuffer, bool discardDepthStencil) {
  auto& pool = queue_.pool();
  if (discardBackbuffer && stagedPresentPending_ && stagedPresentPayload_.sourceSurface) {
    pool.updateSurfaceUndefinedAspectMask(stagedPresentPayload_.sourceSurface, 0u, 1u | 8u);
  }
  if (passLoweringMode_ == PassLoweringMode::Tbdr && discardDepthStencil && autoDepthStencil) {
    pool.updateSurfaceUndefinedAspectMask(autoDepthStencil, 0u, 2u | 4u);
  }
  stagedPresentAutoDs_ = autoDepthStencil ? resolveOwningTextureId(autoDepthStencil) : 0u;
  stagedPresentDiscardBb_ = discardBackbuffer;
  stagedPresentDiscardDs_ = discardDepthStencil;
}

bool MetalDirectBackendOps::emitPresentTail(std::span<const std::byte> payload,
                                            std::span<const DirectWireHandleRef> handles,
                                            std::uint64_t seq, std::uint64_t ordinal) {
  D9CCommandChunkWirePresent wire{};
  if (failed_ || renderPassOpen_ || stagedPresentPending_ || !seq || !ordinal ||
      !decode(payload, wire))
    return logDirectWireFailure(seq);
  core::Handle source{};
  const bool legacyNoSource = handles.empty() && wire.sourceHandleIndex == 0;
  if (!legacyNoSource && wire.sourceHandleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) {
    source = handleAt(handles, wire.sourceHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    if (!source || !validSurface(findCachedSurface(source.value))) return logDirectWireFailure(seq);
  }
  const auto adapter =
      cachedPresentAdapter_.buildSwapDesc ? cachedPresentAdapter_ : queue_.directPresentAdapter();
  core::SwapDesc desc{};
  if (!adapter.buildSwapDesc ||
      !adapter.buildSwapDesc(adapter.userdata, wire, source, seq, ordinal, desc) ||
      !desc.presentId || !desc.sourceSurface || !desc.width || !desc.height ||
      !desc.backBufferCount || !desc.maxFrameLatency ||
      !validSurface(findCachedSurface(desc.sourceSurface.value)) ||
      (source && desc.sourceSurface != source)) {
    util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
               "present descriptor invalid seq=%llu ordinal=%llu hwnd=%llu id=%llu source=%llu "
               "size=%ux%u buffers=%u latency=%u",
               static_cast<unsigned long long>(seq), static_cast<unsigned long long>(ordinal),
               static_cast<unsigned long long>(wire.hwnd),
               static_cast<unsigned long long>(desc.presentId.value),
               static_cast<unsigned long long>(desc.sourceSurface.value), desc.width, desc.height,
               desc.backBufferCount, desc.maxFrameLatency);
    return logDirectWireFailure(seq);
  }
  stagedPresentPayload_ = std::move(desc);
  stagedPresentPending_ = true;
  stagedPresentOpId_ = activeTraceOpId_;
  stagedPresentAutoDs_ = 0u;
  stagedPresentDiscardBb_ = false;
  stagedPresentDiscardDs_ = false;
  activeChunkHasPresent_ = true;
  activeSeqId_ = seq;
  return true;
}

bool MetalDirectBackendOps::emitSurfaceOp(std::uint32_t type, std::span<const std::byte> payload,
                                          std::span<const DirectWireHandleRef> handles,
                                          const DirectUpdateTextureDirtySnapshot* dirtySnapshot) {
  if (failed_ || renderPassOpen_) return logDirectWireFailure(activeSeqId_);
  auto& pool = queue_.pool();
  auto surface = [&](std::uint32_t i) {
    return findCachedSurface(handleAt(handles, i, D9C_CHUNK_HANDLE_KIND_SURFACE).value);
  };
  auto texture = [&](std::uint32_t i) {
    return findCachedTexture(handleAt(handles, i, D9C_CHUNK_HANDLE_KIND_TEXTURE).value);
  };
  auto ready = [&] { return ensureActiveCommandBuffer(); };
  if (type == D9C_COMMAND_RECORD_GENERATE_MIPMAPS) {
    D9CCommandChunkWireGenerateMipmaps w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    auto h = handleAt(handles, w.textureHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
    if (!h || !ready()) return logDirectWireFailure(activeSeqId_);
    auto* record = pool.findTexture(h.value);
    if (!record || !record->texture) return logDirectWireFailure(activeSeqId_);
    if (record->physicalMipLevels > 1u) {
      bool ok = false;
      if (@available(macOS 26.0, *)) {
        @autoreleasepool {
          const auto mipPlan = cbHazardTracker_.planBlit(h.value, h.value);
          void* rawComp = ensureActiveComputeEncoder(mipPlan, h.value, h.value);
          id<MTL4ComputeCommandEncoder> comp =
              metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(rawComp);
          if (comp) {
            [comp generateMipmapsForTexture:metal_direct::mtlTexture(
                                                metal_base::MtlTextureRef{record->texture.handle})];
            cbHazardTracker_.recordActiveComputeBlit(h.value, h.value);
            noteNonWritableTextureWritten(resolveSampledTextureOwningId(h));
            if (loweringTrace_) {
              const std::uint64_t tid = resolveSampledTextureOwningId(h);
              loweringTrace_->recordComputeBlit(activeTraceOpId_, tid, 0u, tid, 0u, false, 0u, 1u);
            }
            ok = true;
          }
        }
      }
      if (!ok) return logDirectWireFailure(activeSeqId_);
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
        src->desc.type != dst->desc.type || !src->desc.levels || !dst->desc.levels ||
        src->desc.levels > 32 || dst->desc.levels > 32 || !ready())
      return logDirectWireFailure(activeSeqId_);
    const std::uint32_t srcAvailLevels = std::min(src->desc.levels, src->physicalMipLevels);
    const std::uint32_t dstAvailLevels = std::min(dst->desc.levels, dst->physicalMipLevels);
    const auto mipPlan = dxmt9::d3d9::generated::resolveUpdateTextureMipPlan(
        src->desc.width, src->desc.height, src->desc.depth, srcAvailLevels, dst->desc.width,
        dst->desc.height, dst->desc.depth, dstAvailLevels);
    if (!mipPlan) return logDirectWireFailure(activeSeqId_);
    bool blitOk = false;
    id<MTLTexture> from = metal_direct::mtlTexture(metal_base::MtlTextureRef{src->texture.handle});
    id<MTLTexture> to = metal_direct::mtlTexture(metal_base::MtlTextureRef{dst->texture.handle});
    const auto slices = src->desc.type == core::TextureType::Cube ? 6u : 1u;
    const auto srcTexH = handleAt(handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
    const auto dstTexH = handleAt(handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
    const std::uint32_t bw = std::max(1u, core::formatBlockWidth(src->desc.format));
    const std::uint32_t bh = std::max(1u, core::formatBlockHeight(src->desc.format));
    struct PendingCopyRegion {
      std::uint32_t slice = 0u;
      std::uint32_t srcLevel = 0u;
      std::uint32_t dstLevel = 0u;
      std::uint32_t x = 0u;
      std::uint32_t y = 0u;
      std::uint32_t z = 0u;
      std::uint32_t w = 0u;
      std::uint32_t h = 0u;
      std::uint32_t d = 0u;
    };
    std::vector<PendingCopyRegion> regions;
    regions.reserve(slices * mipPlan->copyLevels);
    auto pushRegion = [&](std::uint32_t slice, std::uint32_t srcLevel, std::uint32_t dstLevel,
                          std::uint32_t l, std::uint32_t t, std::uint32_t f, std::uint32_t r,
                          std::uint32_t bt, std::uint32_t bk) {
      const std::uint32_t mipW = dxmt9::d3d9::generated::mipDimClamped(src->desc.width, srcLevel);
      const std::uint32_t mipH = dxmt9::d3d9::generated::mipDimClamped(src->desc.height, srcLevel);
      const std::uint32_t mipD = dxmt9::d3d9::generated::mipDimClamped(src->desc.depth, srcLevel);
      l = std::min((l / bw) * bw, mipW);
      t = std::min((t / bh) * bh, mipH);
      f = std::min(f, mipD);
      r = std::min(((r + bw - 1u) / bw) * bw, mipW);
      bt = std::min(((bt + bh - 1u) / bh) * bh, mipH);
      bk = std::min(bk, mipD);
      if (r > l && bt > t && bk > f) {
        const PendingCopyRegion cand{slice, srcLevel, dstLevel, l, t, f, r - l, bt - t, bk - f};
        bool dup = false;
        for (const auto& e : regions) {
          if (e.slice == cand.slice && e.srcLevel == cand.srcLevel && e.dstLevel == cand.dstLevel &&
              e.x == cand.x && e.y == cand.y && e.z == cand.z && e.w == cand.w && e.h == cand.h &&
              e.d == cand.d) {
            dup = true;
            break;
          }
        }
        if (!dup) regions.push_back(cand);
      }
    };
    auto collectFromBoxes = [&](bool allDirty, std::uint32_t trkSlices, std::uint32_t trkLevels,
                                const auto& subresources) {
      for (std::uint32_t s = 0; s < slices; ++s) {
        const auto* lvl0 = (s < trkSlices && trkLevels > 0u)
                               ? &subresources[static_cast<std::size_t>(s) * trkLevels]
                               : nullptr;
        for (std::uint32_t l = 0; l < mipPlan->copyLevels; ++l) {
          const std::uint32_t srcLevel = mipPlan->srcBase + l;
          const std::uint32_t dstLevel = mipPlan->dstBase + l;
          const std::uint32_t mipW =
              dxmt9::d3d9::generated::mipDimClamped(src->desc.width, srcLevel);
          const std::uint32_t mipH =
              dxmt9::d3d9::generated::mipDimClamped(src->desc.height, srcLevel);
          const std::uint32_t mipD =
              dxmt9::d3d9::generated::mipDimClamped(src->desc.depth, srcLevel);
          if (allDirty) {
            pushRegion(s, srcLevel, dstLevel, 0u, 0u, 0u, mipW, mipH, mipD);
            continue;
          }
          if (s < trkSlices && srcLevel < trkLevels) {
            for (const auto& d :
                 subresources[static_cast<std::size_t>(s) * trkLevels + srcLevel].boxes) {
              if (d.dirty) {
                pushRegion(s, srcLevel, dstLevel, d.left, d.top, d.front, d.right, d.bottom,
                           d.back);
              }
            }
          }
          if (srcLevel > 0u && lvl0) {
            const std::uint32_t sh = std::min(srcLevel, 31u);
            const std::uint32_t roundMask = (1u << sh) - 1u;
            for (const auto& d : lvl0->boxes) {
              if (!d.dirty) continue;
              const std::uint32_t scaleR = (d.right + roundMask) >> sh;
              const std::uint32_t scaleB = (d.bottom + roundMask) >> sh;
              const std::uint32_t scaleK = (d.back + roundMask) >> sh;
              pushRegion(s, srcLevel, dstLevel, d.left >> sh, d.top >> sh, d.front >> sh, scaleR,
                         scaleB, scaleK);
            }
          }
        }
      }
    };
    const bool usedLiveTracker = (dirtySnapshot == nullptr && src->dirtyTracker != nullptr);
    if (dirtySnapshot != nullptr) {
      collectFromBoxes(dirtySnapshot->allDirty, dirtySnapshot->slices, dirtySnapshot->levels,
                       dirtySnapshot->subresources);
      if (regions.empty()) {
        return true;
      }
    } else if (src->dirtyTracker) {
      std::lock_guard dirtyLock(src->dirtyTracker->mutex);
      collectFromBoxes(src->dirtyTracker->allDirty, src->dirtyTracker->slices,
                       src->dirtyTracker->levels, src->dirtyTracker->subresources);
      if (regions.empty()) {
        return true;
      }
    } else {
      for (std::uint32_t s = 0; s < slices; ++s) {
        for (std::uint32_t l = 0; l < mipPlan->copyLevels; ++l) {
          const std::uint32_t srcLevel = mipPlan->srcBase + l;
          const std::uint32_t dstLevel = mipPlan->dstBase + l;
          pushRegion(s, srcLevel, dstLevel, 0u, 0u, 0u,
                     dxmt9::d3d9::generated::mipDimClamped(src->desc.width, srcLevel),
                     dxmt9::d3d9::generated::mipDimClamped(src->desc.height, srcLevel),
                     dxmt9::d3d9::generated::mipDimClamped(src->desc.depth, srcLevel));
        }
      }
    }
    const auto updPlan = cbHazardTracker_.planBlit(srcTexH.value, dstTexH.value);
    const bool needAutoGenMip =
        (dst->desc.usage & core::UsageAutoGenMipmap) != 0u && dst->physicalMipLevels > 1u;
    if (@available(macOS 26.0, *)) {
      @autoreleasepool {
        void* rawComp = ensureActiveComputeEncoder(updPlan, srcTexH.value, dstTexH.value);
        id<MTL4ComputeCommandEncoder> comp =
            metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(rawComp);
        if (comp) {
          for (const auto& reg : regions) {
            [comp copyFromTexture:from
                      sourceSlice:reg.slice
                      sourceLevel:reg.srcLevel
                     sourceOrigin:MTLOriginMake(reg.x, reg.y, reg.z)
                       sourceSize:MTLSizeMake(reg.w, reg.h, reg.d)
                        toTexture:to
                 destinationSlice:reg.slice
                 destinationLevel:reg.dstLevel
                destinationOrigin:MTLOriginMake(reg.x, reg.y, reg.z)];
          }
          if (needAutoGenMip) {
            [comp barrierAfterEncoderStages:MTLStageBlit
                        beforeEncoderStages:MTLStageBlit
                          visibilityOptions:MTL4VisibilityOptionDevice];
            [comp generateMipmapsForTexture:to];
          }
          cbHazardTracker_.recordActiveComputeBlit(srcTexH.value, dstTexH.value);
          noteNonWritableTextureWritten(resolveSampledTextureOwningId(dstTexH));
          if (loweringTrace_) {
            loweringTrace_->recordComputeBlit(
                activeTraceOpId_, resolveSampledTextureOwningId(srcTexH), 0u,
                resolveSampledTextureOwningId(dstTexH), 0u, false, 0u, 1u);
          }
          blitOk = true;
        }
      }
    }
    if (!blitOk) return logDirectWireFailure(activeSeqId_);
    if (usedLiveTracker && src->dirtyTracker) {
      std::lock_guard dirtyLock(src->dirtyTracker->mutex);
      src->dirtyTracker->allDirty = false;
      for (auto& d : src->dirtyTracker->subresources)
        d.clear();
    }
    activeCbHasEncodedWork_ = true;
    return true;
  }
  if (type == D9C_COMMAND_RECORD_UPDATE_SURFACE) {
    D9CCommandChunkWireUpdateSurface w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    const auto srcH = handleAt(handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    const auto dstH = handleAt(handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    auto* src = surface(w.srcHandleIndex);
    auto* dst = surface(w.dstHandleIndex);
    if (!validSurface(src) || !validSurface(dst)) return logDirectWireFailure(activeSeqId_);
    auto from = w.hasSrcRect
                    ? rect(w.srcRect)
                    : core::Rect{0, 0, std::int32_t(std::min(src->desc.width, dst->desc.width)),
                                 std::int32_t(std::min(src->desc.height, dst->desc.height))};
    if (!validRect(from, *src)) return logDirectWireFailure(activeSeqId_);
    const std::int64_t x = w.hasDstPoint ? w.dstPoint.left : 0;
    const std::int64_t y = w.hasDstPoint ? w.dstPoint.top : 0;
    const auto right = x + from.right - from.left, bottom = y + from.bottom - from.top;
    if (x < 0 || y < 0 || right > dst->desc.width || bottom > dst->desc.height || !ready())
      return logDirectWireFailure(activeSeqId_);
    if (src->isMemoryless) {
      if (!promoteMemorylessSurfaceChecked(srcH)) return false;
      src = surface(w.srcHandleIndex);
    }
    if (dst->isMemoryless) {
      if (!promoteMemorylessSurfaceChecked(dstH)) return false;
      dst = surface(w.dstHandleIndex);
    }
    if (!copySurfaceWithFence(
            srcH, dstH, *src, *dst, from,
            {std::int32_t(x), std::int32_t(y), std::int32_t(right), std::int32_t(bottom)}))
      return false;
    noteNonWritableTextureWritten(resolveOwningTextureId(dstH));
    if (loweringTrace_) {
      const bool fullDst =
          (x == 0 && y == 0 && right == dst->desc.width && bottom == dst->desc.height);
      const bool fullSrc =
          (from.left == 0 && from.top == 0 && std::uint32_t(from.right) == src->desc.width &&
           std::uint32_t(from.bottom) == src->desc.height);
      loweringTrace_->recordComputeBlit(activeTraceOpId_, resolveOwningTextureId(srcH), 0u,
                                        resolveOwningTextureId(dstH), 0u, fullDst && fullSrc, 0u,
                                        1u, resolveSurfaceSubresourceMask(srcH),
                                        resolveSurfaceSubresourceMask(dstH));
    }
    pool.updateSurfaceUndefinedAspectMask(dstH, 1u, 0u);
    activeCbHasEncodedWork_ = true;
    return true;
  }
  if (type == D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE) {
    closeComputeEncoder();
    D9CCommandChunkWireReszDepthResolve w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    const auto srcH = handleAt(handles, w.msaaDepthHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    const auto dstH = handleAt(handles, w.intzDestHandleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE);
    auto* src = surface(w.msaaDepthHandleIndex);
    auto* dst = texture(w.intzDestHandleIndex);
    if (!validSurface(src) || !dst || !dst->texture || !src->desc.depthStencil ||
        dst->desc.type != core::TextureType::TwoD ||
        !convert::formatHasDepthAspect(src->desc.format) ||
        !convert::formatHasDepthAspect(dst->desc.format) ||
        core::sampleCount(src->desc.multiSampleType) <= 1 || src->desc.width != dst->desc.width ||
        src->desc.height != dst->desc.height || !ready())
      return logDirectWireFailure(activeSeqId_);
    if (src->isMemoryless) {
      if (!promoteMemorylessSurfaceChecked(srcH)) return false;
      src = surface(w.msaaDepthHandleIndex);
      if (!validSurface(src)) return logDirectWireFailure(activeSeqId_);
    }
    id<MTLTexture> srcMtl =
        metal_direct::mtlTexture(metal_base::MtlTextureRef{src->texture.handle});
    id<MTLTexture> dstMtl =
        metal_direct::mtlTexture(metal_base::MtlTextureRef{dst->texture.handle});
    const MTLPixelFormat srcPf = [srcMtl pixelFormat];
    const MTLPixelFormat dstPf = [dstMtl pixelFormat];
    const bool depthResolveFmtCompatible =
        (srcPf == dstPf) ||
        (srcPf == MTLPixelFormatDepth32Float_Stencil8 && dstPf == MTLPixelFormatDepth32Float);
    if (!depthResolveFmtCompatible) {
      return logDirectWireFailure(activeSeqId_);
    }
    const std::uint64_t dstOwnerId = resolveSampledTextureOwningId(dstH);
    bool ok = false;
    if (@available(macOS 26.0, *)) {
      @autoreleasepool {
        MTL4RenderPassDescriptor* desc4 =
            metal_direct::objcCast<MTL4RenderPassDescriptor*>(acquireFreshAuxPassDesc4());
        if (desc4) {
          desc4.depthAttachment.texture =
              metal_direct::mtlTexture(metal_base::MtlTextureRef{src->texture.handle});
          desc4.depthAttachment.loadAction = MTLLoadActionLoad;
          desc4.depthAttachment.storeAction = MTLStoreActionStoreAndMultisampleResolve;
          desc4.depthAttachment.resolveTexture =
              metal_direct::mtlTexture(metal_base::MtlTextureRef{dst->texture.handle});
          desc4.depthAttachment.depthResolveFilter = MTLMultisampleDepthResolveFilterSample0;
          id<MTL4CommandBuffer> cb4 =
              metal_direct::objcCast<id<MTL4CommandBuffer>>(activeMetal4_.commandBuffer);
          id<MTL4RenderCommandEncoder> encoder = [cb4 renderCommandEncoderWithDescriptor:desc4];
          if (encoder) {
            const std::array<std::uint64_t, 2> reszWrites{resolveOwningTextureId(srcH), dstOwnerId};
            const auto reszPlan = cbHazardTracker_.planRenderPass(reszWrites, {}, false, false);
            waitMetal4RenderBarrierPlan(metal_direct::objcRawPtr(encoder), reszPlan);
            if (loweringTrace_) {
              loweringTrace_->recordComputeBlit(activeTraceOpId_, resolveOwningTextureId(srcH), 1u,
                                                dstOwnerId, 1u, true, 0u, 4u,
                                                resolveSurfaceSubresourceMask(srcH), 0u);
            }
            beginStageBoundaryTimestamp(metal_direct::objcRawPtr(encoder), /*AuxRenderPass=*/3u);
            const auto reszUpd = cbHazardTracker_.recordRenderPass(reszWrites, {}, false, false);
            updateMetal4RenderFence(metal_direct::objcRawPtr(encoder), reszUpd);
            endStageBoundaryTimestamp(metal_direct::objcRawPtr(encoder), /*AuxRenderPass=*/3u);
            [encoder endEncoding];
            noteNonWritableTextureWritten(dstOwnerId);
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
    closeComputeEncoder();
    D9CCommandChunkWireColorFill w{};
    if (!decode(payload, w)) return logDirectWireFailure(activeSeqId_);
    const auto dstH = handleAt(handles, w.surfaceHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    auto* dst = surface(w.surfaceHandleIndex);
    if (!validSurface(dst) || dst->desc.depthStencil || !ready())
      return logDirectWireFailure(activeSeqId_);
    const auto r = w.hasRect ? rect(w.rect) : fullRect(*dst);
    if (!validRect(r, *dst)) return logDirectWireFailure(activeSeqId_);
    const bool fullRectFill = convert::generated::isSurfaceRectFullExtent(
        w.hasRect != 0u, r.left, r.top, r.right, r.bottom, dst->desc.width, dst->desc.height);
    if (dst->isMemoryless) {
      if (!promoteMemorylessSurfaceChecked(dstH)) return false;
      dst = surface(w.surfaceHandleIndex);
      if (!validSurface(dst)) return logDirectWireFailure(activeSeqId_);
    }
    constexpr float k = 1.0f / 255.0f;
    core::ColorRGBA color{float((w.colorARGB >> 16) & 255) * k, float((w.colorARGB >> 8) & 255) * k,
                          float(w.colorARGB & 255) * k, float(w.colorARGB >> 24) * k};
    auto& archive = queue_.shaderArchive();
    id<MTLTexture> dstTex =
        metal_direct::mtlTexture(metal_base::MtlTextureRef{dst->texture.handle});
    metal_base::MtlRenderPipelineRef pipeline{};
    if (!fullRectFill) {
      pipeline = queue_.pipelineCache()
                     .getOrBuildFillPipeline(
                         metal_base::MtlDeviceHandle(queue_.device()),
                         static_cast<std::uint32_t>([dstTex pixelFormat]), &archive.reference(),
                         std::max(1u, core::sampleCount(dst->desc.multiSampleType)))
                     .get();
      if (!pipeline) return logDirectWireFailure(activeSeqId_);
    }
    bool ok = false;
    if (@available(macOS 26.0, *)) {
      @autoreleasepool {
        std::uint64_t rgbaAddr = 0u;
        if (!fullRectFill) {
          metal_base::MtlBufferRef rgbaBuf{};
          std::uint64_t rgbaOff = 0u;
          std::byte* rgbaPtr = nullptr;
          const float rgba[4] = {color.r, color.g, color.b, color.a};
          if (!reserveConstBump(sizeof(rgba), 16u, sizeof(rgba), rgbaBuf, rgbaOff, rgbaPtr) ||
              !rgbaPtr) {
            return logDirectWireFailure(activeSeqId_);
          }
          std::memcpy(rgbaPtr, rgba, sizeof(rgba));
          rgbaAddr = constRing_.gpuAddress + rgbaOff;
        }
        MTL4RenderPassDescriptor* desc4 =
            metal_direct::objcCast<MTL4RenderPassDescriptor*>(acquireFreshAuxPassDesc4());
        if (desc4) {
          MTLRenderPassColorAttachmentDescriptor* ca = desc4.colorAttachments[0];
          ca.texture = dstTex;
          ca.loadAction = convert::generated::colorFillUsesLoadClear(fullRectFill)
                              ? MTLLoadActionClear
                              : MTLLoadActionLoad;
          ca.storeAction = static_cast<MTLStoreAction>(
              convert::generated::colorFillStoreAction(bool(dst->resolveTexture)));
          if (dst->resolveTexture) {
            ca.resolveTexture =
                metal_direct::mtlTexture(metal_base::MtlTextureRef{dst->resolveTexture.handle});
          }
          ca.clearColor = MTLClearColorMake(color.r, color.g, color.b, color.a);
          id<MTL4CommandBuffer> cb4 =
              metal_direct::objcCast<id<MTL4CommandBuffer>>(activeMetal4_.commandBuffer);
          id<MTL4RenderCommandEncoder> encoder = [cb4 renderCommandEncoderWithDescriptor:desc4];
          if (encoder) {
            const std::uint64_t fillWriteId = resolveOwningTextureId(dstH);
            const std::uint64_t fillWriteSubMask = resolveSubresourceMask(dstH);
            const auto fillPlan = cbHazardTracker_.planRenderPass(
                std::span<const std::uint64_t>(&fillWriteId, 1u), {}, false, false,
                std::span<const std::uint64_t>(&fillWriteSubMask, 1u));
            waitMetal4RenderBarrierPlan(metal_direct::objcRawPtr(encoder), fillPlan);
            if (loweringTrace_) {
              const std::uint64_t fillSm = resolveSurfaceSubresourceMask(dstH);
              loweringTrace_->recordComputeBlit(activeTraceOpId_, fullRectFill ? 0u : fillWriteId,
                                                0u, fillWriteId, 0u, fullRectFill, w.colorARGB, 4u,
                                                fullRectFill ? 0u : fillSm, fillSm);
            }
            beginStageBoundaryTimestamp(metal_direct::objcRawPtr(encoder), /*AuxRenderPass=*/3u);
            if (!fullRectFill) {
              id<MTL4ArgumentTable> fsTable = metal_direct::objcCast<id<MTL4ArgumentTable>>(
                  activeMetal4_.auxFsTable ? activeMetal4_.auxFsTable : activeMetal4_.fsTable);
              [encoder setArgumentTable:fsTable atStages:MTLRenderStageFragment];
              [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
              [fsTable setAddress:rgbaAddr atIndex:0];
              if (!activeMetal4_.auxFsTable) bindingShadow_.invalidateAuxFsSlot0(false);
              [encoder setViewport:MTLViewport{0, 0, double(dst->desc.width),
                                               double(dst->desc.height), 0, 1}];
              [encoder setScissorRect:MTLScissorRect{std::uint64_t(r.left), std::uint64_t(r.top),
                                                     std::uint64_t(r.right - r.left),
                                                     std::uint64_t(r.bottom - r.top)}];
              [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            }
            const auto fillUpd = cbHazardTracker_.recordRenderPass(
                std::span<const std::uint64_t>(&fillWriteId, 1u), {}, false, false, true,
                std::span<const std::uint64_t>(&fillWriteSubMask, 1u));
            updateMetal4RenderFence(metal_direct::objcRawPtr(encoder), fillUpd);
            endStageBoundaryTimestamp(metal_direct::objcRawPtr(encoder), /*AuxRenderPass=*/3u);
            [encoder endEncoding];
            noteNonWritableTextureWritten(fillWriteId);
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
    auto* src = surface(w.srcHandleIndex);
    auto* dst = surface(w.dstHandleIndex);
    if (!validSurface(src) || !validSurface(dst)) return logDirectWireFailure(activeSeqId_);
    const auto from = w.hasSrcRect ? rect(w.srcRect) : fullRect(*src);
    const auto to = w.hasDstRect ? rect(w.dstRect) : fullRect(*dst);
    if (!validRect(from, *src) || !validRect(to, *dst) || !ready())
      return logDirectWireFailure(activeSeqId_);
    const bool bothDepthStencil = src->desc.depthStencil && dst->desc.depthStencil;
    const bool formatBlitCompatible =
        (src->desc.format == dst->desc.format && !core::isPlanarYuvFormat(src->desc.format)) ||
        (bothDepthStencil && [metal_direct::mtlTexture(src->texture) pixelFormat] ==
                                 [metal_direct::mtlTexture(dst->texture) pixelFormat]);
    const auto stretchPath = convert::generated::classifyStretchRectPath(
        src->desc.depthStencil, dst->desc.depthStencil, formatBlitCompatible,
        static_cast<std::uint32_t>(from.right - from.left),
        static_cast<std::uint32_t>(from.bottom - from.top),
        static_cast<std::uint32_t>(to.right - to.left),
        static_cast<std::uint32_t>(to.bottom - to.top), static_cast<bool>(src->resolveTexture),
        static_cast<bool>(dst->resolveTexture), core::sampleCount(src->desc.multiSampleType),
        core::sampleCount(dst->desc.multiSampleType));
    if (stretchPath == convert::generated::StretchRectPath::BlitFastPath) {
      if (src->isMemoryless) {
        if (!promoteMemorylessSurfaceChecked(srcH)) return false;
        src = surface(w.srcHandleIndex);
      }
      if (dst->isMemoryless) {
        if (!promoteMemorylessSurfaceChecked(dstH)) return false;
        dst = surface(w.dstHandleIndex);
      }
      if (!copySurfaceWithFence(srcH, dstH, *src, *dst, from, to)) return false;
      noteNonWritableTextureWritten(resolveOwningTextureId(dstH));
      if (loweringTrace_) {
        const bool isDs = src->desc.depthStencil && dst->desc.depthStencil;
        const bool fullDst = convert::generated::isSurfaceRectFullExtent(
            true, to.left, to.top, to.right, to.bottom, dst->desc.width, dst->desc.height);
        loweringTrace_->recordComputeBlit(
            activeTraceOpId_, resolveOwningTextureId(srcH), isDs ? 1u : 0u,
            resolveOwningTextureId(dstH), isDs ? 1u : 0u, fullDst, 0u, 1u,
            resolveSurfaceSubresourceMask(srcH), resolveSurfaceSubresourceMask(dstH));
      }
      perf::countStretchBlitCopy();
      const std::uint8_t dstClearMask = convert::generated::surfaceClearUndefinedAspectMask(
          dst->desc.depthStencil, convert::formatHasDepthAspect(dst->desc.format),
          convert::formatHasStencilAspect(dst->desc.format));
      pool.updateSurfaceUndefinedAspectMask(dstH, dstClearMask, 0u);
      activeCbHasEncodedWork_ = true;
      return true;
    }
    if (stretchPath == convert::generated::StretchRectPath::Invalid)
      return logDirectWireFailure(activeSeqId_);
    if (core::isCompressedFormat(dst->desc.format) || core::isCompressedFormat(src->desc.format)) {
      // A41: BC* formats are not color-renderable on Metal; never fall into
      // the render-pipeline StretchRect path and trigger a Metal assertion.
      return true;
    }
    closeComputeEncoder();
    if (src->isMemoryless && !src->resolveTexture) {
      if (!promoteMemorylessSurfaceChecked(srcH)) return false;
      src = surface(w.srcHandleIndex);
    }
    if (dst->isMemoryless) {
      if (!promoteMemorylessSurfaceChecked(dstH)) return false;
      dst = surface(w.dstHandleIndex);
    }
    if (!validSurface(src) || !validSurface(dst)) return logDirectWireFailure(activeSeqId_);
    const bool fullDst =
        (to.left == 0 && to.top == 0 && std::uint32_t(to.right) == dst->desc.width &&
         std::uint32_t(to.bottom) == dst->desc.height);
    perf::countStretchRenderPass();
    if (fullDst && from.left == 0 && from.top == 0 &&
        std::uint32_t(from.right) == src->desc.width &&
        std::uint32_t(from.bottom) == src->desc.height) {
      perf::countStretchFullscreen();
    }
    core::StretchRectDesc stretch{};
    stretch.source = handleAt(handles, w.srcHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    stretch.destination = handleAt(handles, w.dstHandleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE);
    stretch.sourceRect = from;
    stretch.destinationRect = to;
    stretch.linear =
        convert::toSamplerMinMagFilter(w.filter) == metal_base::SamplerMinMagFilter::Linear;
    stretch.sourceSampleCount = std::max(1u, core::sampleCount(src->desc.multiSampleType));
    stretch.destinationSampleCount = std::max(1u, core::sampleCount(dst->desc.multiSampleType));
    stretch.sourceFormat = src->desc.format;
    if (stretch.sourceSampleCount > 1 && !src->resolveTexture)
      return logDirectWireFailure(activeSeqId_);
    auto device = metal_base::MtlDeviceHandle(queue_.device());
    auto& archive = queue_.shaderArchive();
    id<MTLTexture> dstTex =
        metal_direct::mtlTexture(metal_base::MtlTextureRef{dst->texture.handle});
    auto pipeline = queue_.pipelineCache()
                        .getOrBuildStretchPipeline(device, stretch,
                                                   static_cast<std::uint32_t>([dstTex pixelFormat]),
                                                   &archive.reference())
                        .get();
    if (!pipeline) return logDirectWireFailure(activeSeqId_);
    const std::size_t samplerIdx = stretch.linear ? 1u : 0u;
    auto& cachedSampler = stretchSamplers_[samplerIdx];
    if (!cachedSampler) {
      @autoreleasepool {
        auto sDesc = metal_direct::adoptObjC([[MTLSamplerDescriptor alloc] init]);
        if (sDesc) {
          const MTLSamplerMinMagFilter f =
              stretch.linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
          sDesc.get().minFilter = f;
          sDesc.get().magFilter = f;
          sDesc.get().mipFilter = MTLSamplerMipFilterNotMipmapped;
          sDesc.get().maxAnisotropy = 1;
          sDesc.get().sAddressMode = MTLSamplerAddressModeClampToEdge;
          sDesc.get().tAddressMode = MTLSamplerAddressModeClampToEdge;
          sDesc.get().rAddressMode = MTLSamplerAddressModeClampToEdge;
          sDesc.get().normalizedCoordinates = YES;
          sDesc.get().supportArgumentBuffers = YES;
          id<MTLSamplerState> samp =
              [metal_direct::mtlDevice(queue_.device()) newSamplerStateWithDescriptor:sDesc.get()];
          cachedSampler = metal_direct::adoptNewRetained<metal_base::MtlSamplerHandle>(samp);
        }
      }
      if (!cachedSampler) return logDirectWireFailure(activeSeqId_);
    }
    bool ok = false;
    id<MTLTexture> srcTex = metal_direct::mtlTexture(metal_base::MtlTextureRef{
        src->resolveTexture ? src->resolveTexture.handle : src->texture.handle});
    id<MTLSamplerState> sampObj =
        metal_direct::mtlSampler(metal_base::MtlSamplerRef{cachedSampler.handle});
    const double scaleX = double(to.right - to.left) / (from.right - from.left);
    const double scaleY = double(to.bottom - to.top) / (from.bottom - from.top);
    if (@available(macOS 26.0, *)) {
      @autoreleasepool {
        bool usedSelfStaging = false;
        std::uint64_t stretchStagingOwnerId = 0u;
        id<MTLTexture> stretchStagingTex = nil;
        if (srcTex == dstTex) {
          id<MTLDevice> dev = metal_direct::mtlDevice(queue_.device());
          MTLTextureDescriptor* stDesc =
              [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:[srcTex pixelFormat]
                                                                 width:src->desc.width
                                                                height:src->desc.height
                                                             mipmapped:NO];
          metal_base::MtlTextureHandle stagingHandleObj{};
          if (stDesc) {
            stDesc.storageMode = MTLStorageModePrivate;
            stDesc.usage = MTLTextureUsageShaderRead;
            stagingHandleObj = metal_direct::adoptNewRetained<metal_base::MtlTextureHandle>(
                [dev newTextureWithDescriptor:stDesc]);
          }
          if (!stagingHandleObj) return logDirectWireFailure(activeSeqId_);
          stretchStagingOwnerId = stagingHandleObj.handle;
          stretchStagingTex =
              metal_direct::mtlTexture(metal_base::MtlTextureRef{stagingHandleObj.handle});
          resources::Pool::StagingCopy keepAlive{};
          keepAlive.destTexture = std::move(stagingHandleObj);
          pinInlineStagingResidency(queue_.residencySet(), keepAlive);
          cbInlineStagingCopies_.push_back(std::move(keepAlive));
          const std::uint64_t selfOwnerId = resolveOwningTextureId(srcH);
          const std::uint64_t selfSubMask = resolveSubresourceMask(srcH);
          const auto stagePlan =
              cbHazardTracker_.planBlit(selfOwnerId, stretchStagingOwnerId, false, selfSubMask,
                                        CbHazardTracker::kAllSubresourcesMask);
          void* rawComp =
              ensureActiveComputeEncoder(stagePlan, selfOwnerId, stretchStagingOwnerId, selfSubMask,
                                         CbHazardTracker::kAllSubresourcesMask);
          id<MTL4ComputeCommandEncoder> comp =
              metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(rawComp);
          if (!comp) {
            return logDirectWireFailure(activeSeqId_);
          }
          [comp copyFromTexture:srcTex
                    sourceSlice:src->slice
                    sourceLevel:src->level
                   sourceOrigin:MTLOriginMake(std::uint64_t(from.left), std::uint64_t(from.top), 0)
                     sourceSize:MTLSizeMake(std::uint64_t(from.right - from.left),
                                            std::uint64_t(from.bottom - from.top), 1)
                      toTexture:stretchStagingTex
               destinationSlice:0
               destinationLevel:0
              destinationOrigin:MTLOriginMake(std::uint64_t(from.left), std::uint64_t(from.top),
                                              0)];
          cbHazardTracker_.recordActiveComputeBlit(selfOwnerId, stretchStagingOwnerId, selfSubMask,
                                                   CbHazardTracker::kAllSubresourcesMask);
          closeComputeEncoder();
          srcTex = stretchStagingTex;
          usedSelfStaging = true;
        }
        MTL4RenderPassDescriptor* desc4 =
            metal_direct::objcCast<MTL4RenderPassDescriptor*>(acquireFreshAuxPassDesc4());
        if (desc4) {
          MTLRenderPassColorAttachmentDescriptor* ca = desc4.colorAttachments[0];
          ca.texture = dstTex;
          ca.loadAction = fullDst ? MTLLoadActionDontCare : MTLLoadActionLoad;
          ca.storeAction = static_cast<MTLStoreAction>(
              encoders::clearColorStoreAction(bool(dst->resolveTexture)));
          if (dst->resolveTexture) {
            ca.resolveTexture =
                metal_direct::mtlTexture(metal_base::MtlTextureRef{dst->resolveTexture.handle});
          }
          id<MTL4CommandBuffer> cb4 =
              metal_direct::objcCast<id<MTL4CommandBuffer>>(activeMetal4_.commandBuffer);
          id<MTL4RenderCommandEncoder> encoder = [cb4 renderCommandEncoderWithDescriptor:desc4];
          if (encoder) {
            const std::uint64_t stretchWriteId = resolveOwningTextureId(dstH);
            const std::uint64_t stretchWriteSubMask = resolveSubresourceMask(dstH);
            const std::uint64_t stretchReadId = resolveOwningTextureId(srcH);
            const std::uint64_t stretchHazardReadId =
                usedSelfStaging ? stretchStagingOwnerId : stretchReadId;
            const auto stretchPlan = cbHazardTracker_.planRenderPass(
                std::span<const std::uint64_t>(&stretchWriteId, 1u),
                std::span<const std::uint64_t>(&stretchHazardReadId, 1u), false, false,
                std::span<const std::uint64_t>(&stretchWriteSubMask, 1u));
            waitMetal4RenderBarrierPlan(metal_direct::objcRawPtr(encoder), stretchPlan);
            if (loweringTrace_) {
              const bool isDs = src->desc.depthStencil && dst->desc.depthStencil;
              loweringTrace_->recordComputeBlit(activeTraceOpId_, stretchReadId, isDs ? 1u : 0u,
                                                stretchWriteId, isDs ? 1u : 0u, fullDst, 0u, 4u,
                                                resolveSurfaceSubresourceMask(srcH),
                                                resolveSurfaceSubresourceMask(dstH));
            }
            beginStageBoundaryTimestamp(metal_direct::objcRawPtr(encoder), /*AuxRenderPass=*/3u);
            id<MTL4ArgumentTable> fsTable = metal_direct::objcCast<id<MTL4ArgumentTable>>(
                activeMetal4_.auxFsTable ? activeMetal4_.auxFsTable : activeMetal4_.fsTable);
            [encoder setArgumentTable:fsTable atStages:MTLRenderStageFragment];
            [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
            [fsTable setTexture:[srcTex gpuResourceID] atIndex:0];
            if (src->planeTexture1) {
              id<MTLTexture> p1 =
                  metal_direct::mtlTexture(metal_base::MtlTextureRef{src->planeTexture1.handle});
              [fsTable setTexture:[p1 gpuResourceID] atIndex:1];
            }
            if (src->planeTexture2) {
              id<MTLTexture> p2 =
                  metal_direct::mtlTexture(metal_base::MtlTextureRef{src->planeTexture2.handle});
              [fsTable setTexture:[p2 gpuResourceID] atIndex:2];
            }
            [fsTable setSamplerState:[sampObj gpuResourceID] atIndex:0];
            if (!activeMetal4_.auxFsTable) bindingShadow_.invalidateAuxFsSlot0(true);
            [encoder
                setViewport:MTLViewport{to.left - from.left * scaleX, to.top - from.top * scaleY,
                                        src->desc.width * scaleX, src->desc.height * scaleY, 0, 1}];
            [encoder setScissorRect:MTLScissorRect{std::uint64_t(to.left), std::uint64_t(to.top),
                                                   std::uint64_t(to.right - to.left),
                                                   std::uint64_t(to.bottom - to.top)}];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            const auto stretchUpd = cbHazardTracker_.recordRenderPass(
                std::span<const std::uint64_t>(&stretchWriteId, 1u),
                std::span<const std::uint64_t>(&stretchHazardReadId, 1u), false, false, true,
                std::span<const std::uint64_t>(&stretchWriteSubMask, 1u));
            updateMetal4RenderFence(metal_direct::objcRawPtr(encoder), stretchUpd);
            endStageBoundaryTimestamp(metal_direct::objcRawPtr(encoder), /*AuxRenderPass=*/3u);
            [encoder endEncoding];
            noteNonWritableTextureWritten(stretchWriteId);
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

bool MetalDirectBackendOps::encodeInlineTextureUpload(core::TextureHandle handle,
                                                      std::uint32_t level, std::uint32_t width,
                                                      std::uint32_t height, std::uint32_t depth,
                                                      std::uint32_t pitch, std::uint32_t slicePitch,
                                                      std::span<const std::uint8_t> bytes) {
  if (failed_ || !handle) {
    return false;
  }
  auto& pool = queue_.pool();
  const auto target = pool.inspectTextureForInlineUpload(handle, level);
  if (!target.destinationPresent || !target.physicalBackingPresent || !target.subresourceValid ||
      bytes.empty()) {
    return target.destinationPresent && target.physicalBackingPresent && target.subresourceValid &&
           bytes.empty();
  }

  const std::uint32_t mipWidth = std::max(1u, width);
  const std::uint32_t mipHeight = std::max(1u, height);
  const std::uint32_t mipDepth = std::max(1u, depth);
  const std::uint32_t rowCount = core::formatRowCount(target.desc.format, mipHeight);
  const std::uint32_t srcImagePitch = slicePitch != 0 ? slicePitch : pitch * rowCount;

  thread_local std::vector<std::uint8_t> tlsScratch;
  const auto normalized = resources::Pool::normalizeTextureUploadBytes(
      target.desc.format, mipWidth, mipHeight, mipDepth, pitch, srcImagePitch, bytes, tlsScratch);

  const bool isDepthStencil = convert::formatHasDepthAspect(target.desc.format) ||
                              convert::formatHasStencilAspect(target.desc.format);
  constexpr std::size_t kMaxRingUploadBytes = 16u * 1024u * 1024u;
  // Offload large (> 32 KiB) or compressed (> 8 KiB) uploads to the persistent
  // GPU-visible texUploadRing_ so Apple Silicon's hardware blit engine handles
  // tiled/DXT swizzling instead of burning CPU time in [MTLTexture replaceRegion:].
  const bool preferGpuRingDma =
      !isDepthStencil && normalized.bytes.size() <= kMaxRingUploadBytes &&
      (normalized.bytes.size() > 32u * 1024u ||
       (core::isCompressedFormat(target.desc.format) && normalized.bytes.size() > 8u * 1024u));

  // Fast Path A: small unified-memory Shared texture that is completely idle
  // (either never referenced on the GPU yet or retired past completedSeqId),
  // untouched by any open CB, and with no in-flight orphan blits (C26: orphan
  // uploads stamp the previous chunk's seqId, so lastUsedSeqId alone can lag).
  if (!preferGpuRingDma && !target.needsStagingBlit && !activeCbHasEncodedWork_ &&
      !hasActiveCommandBuffer() && !queue_.hasInFlightOrphanBlits() &&
      target.lastUsedSeqId <= queue_.completedSeqIdAcquire()) {
    [metal_direct::mtlTexture(metal_base::MtlTextureRef{target.texture.handle})
        replaceRegion:MTLRegionMake3D(0, 0, 0, mipWidth, mipHeight, mipDepth)
          mipmapLevel:target.mipLevel
                slice:target.slice
            withBytes:normalized.bytes.data()
          bytesPerRow:normalized.rowPitch
        bytesPerImage:(target.desc.type == core::TextureType::Volume ? normalized.slicePitch : 0u)];
    return true;
  }

  // Fast Path B: copy through persistent GPU-visible Shared texUploadRing_
  // via [blit copyFromBuffer:toTexture:], eliminating per-upload staging
  // MTLTexture creation for all non-depth/stencil mips up to 16 MB.
  if (!isDepthStencil) {
    const bool compressed = core::isCompressedFormat(target.desc.format);
    const std::size_t elementBytes =
        normalized.elementBytes != 0u
            ? static_cast<std::size_t>(normalized.elementBytes)
            : (compressed ? static_cast<std::size_t>(core::formatBlockBytes(target.desc.format))
                          : static_cast<std::size_t>(core::bytesPerPixel(target.desc.format)));
    const std::size_t rowElements =
        compressed ? static_cast<std::size_t>(
                         (mipWidth + core::formatBlockWidth(target.desc.format) - 1u) /
                         core::formatBlockWidth(target.desc.format))
                   : static_cast<std::size_t>(mipWidth);
    const std::size_t minRowBytes = rowElements * elementBytes;
    const std::size_t rowAlign = std::max<std::size_t>(16u, elementBytes);
    const std::size_t alignedRowBytes = (minRowBytes + rowAlign - 1u) & ~(rowAlign - 1u);
    const std::size_t imageBytes = alignedRowBytes * rowCount;
    const std::size_t totalBytes = imageBytes * mipDepth;

    if (elementBytes > 0u && rowCount > 0u && totalBytes > 0u &&
        totalBytes <= kMaxRingUploadBytes && minRowBytes <= normalized.rowPitch) {
      if (renderPassOpen_) {
        closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::Upload);
      }
      if (!ensureActiveCommandBuffer()) {
        return false;
      }
      metal_base::MtlBufferRef ringBuf{};
      std::uint64_t ringOffset = 0;
      std::byte* ringPtr = nullptr;
      if (reserveRingBump(texUploadRing_, totalBytes, 256u, totalBytes, ringBuf, ringOffset,
                          ringPtr)) {
        auto* dstBytes = reinterpret_cast<std::uint8_t*>(ringPtr);
        const auto copyPayload = [&]() {
          if (alignedRowBytes == normalized.rowPitch &&
              (mipDepth == 1u || imageBytes == normalized.slicePitch) &&
              totalBytes <= normalized.bytes.size()) {
            std::memcpy(dstBytes, normalized.bytes.data(), totalBytes);
            return;
          }
          for (std::uint32_t z = 0; z < mipDepth; ++z) {
            const std::size_t srcSliceOff = static_cast<std::size_t>(z) * normalized.slicePitch;
            std::uint8_t* dstSlice = dstBytes + static_cast<std::size_t>(z) * imageBytes;
            for (std::uint32_t y = 0; y < rowCount; ++y) {
              const std::size_t srcRowOff =
                  srcSliceOff + static_cast<std::size_t>(y) * normalized.rowPitch;
              std::uint8_t* dstRow = dstSlice + static_cast<std::size_t>(y) * alignedRowBytes;
              if (srcRowOff < normalized.bytes.size()) {
                const std::size_t avail = normalized.bytes.size() - srcRowOff;
                const std::size_t copyLen = std::min(minRowBytes, avail);
                std::memcpy(dstRow, normalized.bytes.data() + srcRowOff, copyLen);
                if (alignedRowBytes > copyLen) {
                  std::memset(dstRow + copyLen, 0, alignedRowBytes - copyLen);
                }
              } else {
                std::memset(dstRow, 0, alignedRowBytes);
              }
            }
          }
        };
        copyPayload();

        const std::uint64_t uploadSubMask =
            CbHazardTracker::subresourceMask(target.mipLevel, target.slice);
        const auto inlinePlan = cbHazardTracker_.planBlit(
            0u, handle.value, /*writeEverReadByGpu=*/target.lastUsedSeqId != 0u,
            CbHazardTracker::kAllSubresourcesMask, uploadSubMask);
        bool blitOk = false;
        id<MTLTexture> destMtl =
            metal_direct::mtlTexture(metal_base::MtlTextureRef{target.texture.handle});
        if (@available(macOS 26.0, *)) {
          @autoreleasepool {
            void* rawComp = ensureActiveComputeEncoder(
                inlinePlan, 0u, handle.value, CbHazardTracker::kAllSubresourcesMask, uploadSubMask);
            id<MTL4ComputeCommandEncoder> comp =
                metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(rawComp);
            if (comp) {
              [comp copyFromBuffer:metal_direct::mtlBuffer(ringBuf)
                         sourceOffset:static_cast<NSUInteger>(ringOffset)
                    sourceBytesPerRow:static_cast<NSUInteger>(alignedRowBytes)
                  sourceBytesPerImage:static_cast<NSUInteger>(imageBytes)
                           sourceSize:MTLSizeMake(mipWidth, mipHeight, mipDepth)
                            toTexture:destMtl
                     destinationSlice:target.slice
                     destinationLevel:target.mipLevel
                    destinationOrigin:MTLOriginMake(0, 0, 0)];
              cbHazardTracker_.recordActiveComputeBlit(
                  0u, handle.value, CbHazardTracker::kAllSubresourcesMask, uploadSubMask);
              noteNonWritableTextureWritten(resolveSampledTextureOwningId(handle));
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
        // C34: remember inline-uploaded textures encoded into the active CB so
        // adopting an orphan CB (or committing a deferred tail CB) stamps them
        // with the adopting/tail chunk's seqId.
        activeCbInlineTextures_.push_back(handle);
        // Keep the destination texture (and its heap, if heap-backed) retained
        // and resident until this unretained CB completes: DirectTextureUploadTask
        // runs outside beginChunk() while activeSeqId_ still holds the prior
        // chunk's seq (or 0), so immediate app Release() could otherwise GC or
        // unpin the destination before this CB finishes on the GPU.
        // Note: ResidencySetTracker::addAllocation only marks dirty on 0->1, so
        // pinning an already-resident destination triggers zero [set commit].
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
  auto staged = pool.stageTextureUploadWithOutcome(queue_.device(), handle, level, width, height,
                                                   depth, pitch, slicePitch, bytes.data(),
                                                   bytes.size(), /*forceStagingBlit=*/true);
  if (!staged.staging.has_value()) {
    return staged.destinationPresent && staged.physicalBackingPresent && staged.subresourceValid &&
           bytes.empty();
  }
  if (renderPassOpen_) {
    closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::Upload);
  }
  if (!ensureActiveCommandBuffer()) {
    return false;
  }
  auto sc = std::move(*staged.staging);
  pinInlineStagingResidency(queue_.residencySet(), sc);
  const auto fbPlan = cbHazardTracker_.planBlit(0u, handle.value,
                                                /*writeEverReadByGpu=*/target.lastUsedSeqId != 0u);
  bool blitOk = false;
  id<MTLBuffer> stagingBufMtl =
      sc.stagingBuffer ? metal_direct::mtlBuffer(metal_base::MtlBufferRef{sc.stagingBuffer.handle})
                       : nil;
  id<MTLTexture> stagingMtl =
      sc.stagingTexture
          ? metal_direct::mtlTexture(metal_base::MtlTextureRef{sc.stagingTexture.handle})
          : nil;
  id<MTLTexture> destMtl = metal_direct::mtlTexture(sc.destTexture);
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      void* rawComp = ensureActiveComputeEncoder(fbPlan, 0u, handle.value);
      id<MTL4ComputeCommandEncoder> comp =
          metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(rawComp);
      if (comp && destMtl && (stagingBufMtl || stagingMtl)) {
        if (stagingBufMtl) {
          [comp copyFromBuffer:stagingBufMtl
                     sourceOffset:0
                sourceBytesPerRow:sc.stagingBytesPerRow
              sourceBytesPerImage:sc.stagingBytesPerImage
                       sourceSize:MTLSizeMake(sc.width, sc.height, std::max(1u, sc.depth))
                        toTexture:destMtl
                 destinationSlice:sc.slice
                 destinationLevel:sc.mipLevel
                destinationOrigin:MTLOriginMake(0, 0, 0)];
        } else {
          [comp copyFromTexture:stagingMtl
                    sourceSlice:0
                    sourceLevel:0
                   sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:MTLSizeMake(sc.width, sc.height, sc.depth)
                      toTexture:destMtl
               destinationSlice:sc.slice
               destinationLevel:sc.mipLevel
              destinationOrigin:MTLOriginMake(0, 0, 0)];
        }
        cbHazardTracker_.recordActiveComputeBlit(0u, handle.value);
        noteNonWritableTextureWritten(resolveSampledTextureOwningId(handle));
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
  activeCbInlineTextures_.push_back(handle);
  cbInlineStagingCopies_.push_back(std::move(sc));
  activeCbHasEncodedWork_ = true;
  return true;
}

bool MetalDirectBackendOps::encodeUmaTextureUploads(const DirectInStreamUpload& upload) {
  if (failed_) return false;
  if (upload.textureUploads.empty()) return true;
  auto& pool = queue_.pool();
  for (std::size_t upIdx = 0u; upIdx < upload.textureUploads.size(); ++upIdx) {
    const auto& op = upload.textureUploads[upIdx];
    if (!op.texture || op.byteSize == 0u || op.width == 0u || op.height == 0u ||
        op.rowPitch == 0u || !upload.ringData || op.ringOffset > upload.ringCapacity ||
        op.byteSize > upload.ringCapacity - op.ringOffset) {
      return logDirectWireFailure(activeSeqId_);
    }
    const auto target = pool.inspectTextureForInlineUpload(op.texture, op.subresource);
    if (!target.destinationPresent || !target.physicalBackingPresent || !target.subresourceValid) {
      continue;
    }
    const bool compressed = core::isCompressedFormat(target.desc.format);
    const std::size_t elementBytes =
        compressed ? static_cast<std::size_t>(core::formatBlockBytes(target.desc.format))
                   : static_cast<std::size_t>(core::bytesPerPixel(target.desc.format));
    const std::uint32_t rowCount = core::formatRowCount(target.desc.format, op.height);
    const std::size_t expectedBytes = static_cast<std::size_t>(op.rowPitch) * rowCount;
    const std::uint64_t bufOffset =
        static_cast<std::uint64_t>(op.ringDataBaseOffset) + op.ringOffset;
    const bool canDirectUmaBlit = op.ringMetalBufferHandle != 0u && elementBytes > 0u &&
                                  rowCount > 0u && expectedBytes <= op.byteSize &&
                                  (op.rowPitch % elementBytes) == 0u &&
                                  (bufOffset % std::max<std::size_t>(16u, elementBytes)) == 0u &&
                                  !convert::formatHasDepthAspect(target.desc.format) &&
                                  !convert::formatHasStencilAspect(target.desc.format);
    if (canDirectUmaBlit) {
      if (renderPassOpen_) {
        closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::Upload);
      }
      if (!ensureActiveCommandBuffer()) {
        return logDirectWireFailure(activeSeqId_);
      }
      const auto blitPlan = cbHazardTracker_.planBlit(
          0u, op.texture.value, /*writeEverReadByGpu=*/target.lastUsedSeqId != 0u);
      bool blitOk = false;
      id<MTLBuffer> srcMtlBuf = metal_direct::mtlBuffer(
          metal_base::MtlBufferRef{static_cast<obj_handle_t>(op.ringMetalBufferHandle)});
      id<MTLTexture> destMtl =
          metal_direct::mtlTexture(metal_base::MtlTextureRef{target.texture.handle});
      if (@available(macOS 26.0, *)) {
        @autoreleasepool {
          void* rawComp = ensureActiveComputeEncoder(blitPlan, 0u, op.texture.value);
          id<MTL4ComputeCommandEncoder> comp =
              metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(rawComp);
          if (comp && srcMtlBuf && destMtl) {
            [comp copyFromBuffer:srcMtlBuf
                       sourceOffset:static_cast<NSUInteger>(bufOffset)
                  sourceBytesPerRow:static_cast<NSUInteger>(op.rowPitch)
                sourceBytesPerImage:static_cast<NSUInteger>(expectedBytes)
                         sourceSize:MTLSizeMake(op.width, op.height, 1u)
                          toTexture:destMtl
                   destinationSlice:target.slice
                   destinationLevel:target.mipLevel
                  destinationOrigin:MTLOriginMake(0, 0, 0)];
            cbHazardTracker_.recordActiveComputeBlit(0u, op.texture.value);
            noteNonWritableTextureWritten(resolveSampledTextureOwningId(op.texture));
            if (loweringTrace_) {
              loweringTrace_->recordComputeBlit(
                  activeTraceOpId_, 0u, 0u, resolveSampledTextureOwningId(op.texture), 0u, true,
                  static_cast<std::uint32_t>(upIdx + 1u), 1u, 0u,
                  resolveTextureSubresourceMask(op.texture, op.subresource));
            }
            blitOk = true;
          }
        }
      }
      if (!blitOk) {
        return logDirectWireFailure(activeSeqId_);
      }
      if (activeSeqId_ != 0) {
        pool.markTextureUse(op.texture, activeSeqId_);
      }
      resources::Pool::StagingCopy keepAlive{};
      keepAlive.destTexture = target.texture;
      keepAlive.destIsHeapBacked = target.isHeapBacked;
      keepAlive.destHeap = target.heap;
      pinInlineStagingResidency(queue_.residencySet(), keepAlive);
      cbInlineStagingCopies_.push_back(std::move(keepAlive));
      activeCbHasEncodedWork_ = true;
      if (countersEnabled_) {
        perf::countUmaRingTexUpload(op.byteSize, /*zeroCopy=*/true);
      }
      continue;
    }
    if (!encodeInlineTextureUpload(
            op.texture, op.subresource, op.width, op.height, 1u, op.rowPitch, op.byteSize,
            std::span<const std::uint8_t>(upload.ringData + op.ringOffset, op.byteSize))) {
      return logDirectWireFailure(activeSeqId_);
    }
    if (loweringTrace_) {
      loweringTrace_->recordComputeBlit(activeTraceOpId_, 0u, 0u,
                                        resolveSampledTextureOwningId(op.texture), 0u, true,
                                        static_cast<std::uint32_t>(upIdx + 1u), 1u, 0u,
                                        resolveTextureSubresourceMask(op.texture, op.subresource));
    }
    if (countersEnabled_) {
      perf::countUmaRingTexUpload(op.byteSize, /*zeroCopy=*/false);
    }
  }
  return true;
}

bool MetalDirectBackendOps::encodeInlineBufferPatch(
    core::Handle buffer, std::uint64_t dstMetalHandle, std::uint64_t dstSubOffset,
    std::uint64_t dstOffset, std::span<const resources::ManagedPatchSlice> slices,
    std::span<const std::uint8_t> bytes, std::shared_ptr<void>& completionToken) {
  if (failed_) {
    return false;
  }
  if (!buffer || dstMetalHandle == 0u || bytes.empty()) {
    completionToken.reset();
    return true;
  }
  if (renderPassOpen_) {
    closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::Upload);
  }
  if (!ensureActiveCommandBuffer()) {
    return false;
  }
  metal_base::MtlBufferRef srcBuf{};
  std::uint64_t srcOffset = 0u;
  std::byte* ringPtr = nullptr;
  struct OwnedStagingBuf {
    metal_base::MtlBufferHandle buf;
    ResidencySetTracker* residency = nullptr;
    ~OwnedStagingBuf() {
      if (buf && residency) {
        residency->removeAllocation(buf.handle);
      }
    }
  };
  std::shared_ptr<void> ownedStagingToken;
  if (reserveRingBump(texUploadRing_, bytes.size(), 16u, bytes.size(), srcBuf, srcOffset,
                      ringPtr)) {
    std::memcpy(ringPtr, bytes.data(), bytes.size());
  } else {
    void* stagingPtr = nullptr;
    auto stagingRef = metal_direct::newBufferDirect(
        queue_.device(), bytes.size(),
        MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked, &stagingPtr);
    if (!stagingRef || !stagingPtr) {
      return logDirectWireFailure(activeSeqId_);
    }
    std::memcpy(stagingPtr, bytes.data(), bytes.size());
    queue_.residencySet().addAllocation(stagingRef.handle);
    srcBuf = metal_base::MtlBufferRef{stagingRef.handle};
    srcOffset = 0u;
    auto holder = std::make_shared<OwnedStagingBuf>();
    holder->buf = std::move(stagingRef);
    holder->residency = &queue_.residencySet();
    ownedStagingToken = std::move(holder);
  }

  const auto patchPlan = cbHazardTracker_.planBufferPatchBlit(buffer.value);
  bool blitOk = false;
  id<MTLBuffer> srcMtl = metal_direct::mtlBuffer(srcBuf);
  id<MTLBuffer> dstMtl = metal_direct::mtlBuffer(metal_base::MtlBufferRef{dstMetalHandle});
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      void* rawComp = ensureActiveComputeEncoder(patchPlan, 0u, buffer.value);
      id<MTL4ComputeCommandEncoder> comp =
          metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(rawComp);
      if (comp && srcMtl && dstMtl) {
        if (slices.empty()) {
          [comp copyFromBuffer:srcMtl
                   sourceOffset:static_cast<NSUInteger>(srcOffset)
                       toBuffer:dstMtl
              destinationOffset:static_cast<NSUInteger>(dstOffset)
                           size:static_cast<NSUInteger>(bytes.size())];
        } else {
          for (const auto& sl : slices) {
            if (sl.size == 0u || sl.srcOffset > bytes.size() ||
                sl.size > bytes.size() - sl.srcOffset) {
              continue;
            }
            [comp copyFromBuffer:srcMtl
                     sourceOffset:static_cast<NSUInteger>(srcOffset + sl.srcOffset)
                         toBuffer:dstMtl
                destinationOffset:static_cast<NSUInteger>(dstSubOffset + sl.dstOffset)
                             size:static_cast<NSUInteger>(sl.size)];
          }
        }
        cbHazardTracker_.recordActiveComputeBufferPatch(buffer.value);
        blitOk = true;
      }
    }
  }
  if (!blitOk) {
    return logDirectWireFailure(activeSeqId_);
  }
  if (activeSeqId_ != 0u) {
    queue_.pool().markBufferSnapshotUse(
        buffer,
        core::DrawBufferBindingSnapshot{.metalHandle = dstMetalHandle, .baseOffset = dstSubOffset},
        activeSeqId_);
  }
  activeCbInlineBufferPatches_.push_back({buffer, dstMetalHandle, dstSubOffset});
  if (ownedStagingToken) {
    cbCompletionTokens_.push_back(std::move(ownedStagingToken));
  }
  if (completionToken) {
    cbCompletionTokens_.push_back(std::move(completionToken));
  }
  activeCbHasEncodedWork_ = true;
  return true;
}

void MetalDirectBackendOps::onCertifiedPassSchedule(
    std::span<const ChunkPassDag::DagEvent> events, const CertifiedPassSchedule& schedule) {
  const auto mode = runtimeTbdrCertifyMode();
  if (mode == RuntimeTbdrCertifyMode::Off) {
    return;
  }
  const std::string traceText = serializeCertifiedScheduleTraceV1(events, schedule);
  const auto verdict = certifyRuntimeTbdrReorderTrace(traceText);
  if (!verdict.valid) {
    util::logf(util::LogLevel::Error, "dxmt9-tbdr-certify", "TBDR reorder REJECT: %s",
               verdict.reason.c_str());
    if (mode == RuntimeTbdrCertifyMode::Strict) {
      std::abort();
    }
  }
}

}  // namespace dxmt9::direct_wire
