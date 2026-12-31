// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.LoweringValidator tla=formal/tla/direct_wire/TbdrDeferredHazardAndAlias.tla
#include "metal/encoder/dxmt9_direct_metal_backend_internal.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "metal/abi/dxmt9_direct_wire_error.hpp"
#include "generated/d3d9_resource_copy_tables.generated.hpp"

#include "metal/hal/dxmt9_blit_encoders.hpp"
#include "metal/abi/dxmt9_direct_wire_query_adapter.hpp"
#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "log/log.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <mutex>

namespace dxmt9::direct_wire {

MetalDirectBackendOps::~MetalDirectBackendOps() {
  abortPendingCommitBatch();
  if (auto* m4 = queue_.metal4()) {
    m4->waitUntilIdle();
  }
  if (chunkPrefixFailed_) {
    releasePrefixFailLatch(chunkPrefixFailed_);
    chunkPrefixFailed_ = nullptr;
  }
  closeComputeEncoder();
  reusablePassDesc4_.reset();
  reusableAuxPassDesc4_.reset();
  auto& residency = queue_.residencySet();
  unpinInlineStagingResidency(residency, cbInlineStagingCopies_);
  cbCompletionTokens_.clear();
  auto untrackBuf = [&](obj_handle_t h) {
    if (h) residency.removeAllocation(h);
  };
  auto untrackRing = [&](const SharedBumpRingState& ring) {
    untrackBuf(ring.buffer.handle);
    for (const auto& seg : ring.currentCbRetired)
      untrackBuf(seg.buffer.handle);
    for (const auto& retired : ring.retired)
      untrackBuf(retired.buffer.handle);
    for (const auto& seg : ring.freePool)
      untrackBuf(seg.buffer.handle);
  };
  untrackRing(constRing_);
  untrackRing(texUploadRing_);
  untrackBuf(staticFanIndexBuffer_.handle);
  untrackBuf(directVsBankDummyBuffer_.handle);
  untrackBuf(activeCbVisibility_.buffer.handle);
  for (const auto& v : cbVisibilityBuffers_)
    untrackBuf(v.buffer.handle);
  if (visibilityPool_) {
    std::lock_guard lock(visibilityPool_->mutex);
    for (const auto& v : visibilityPool_->freeList)
      untrackBuf(v.buffer.handle);
  }
  if (!cbTimestampHeaps_.empty() || !timestampContributions_.empty() ||
      !stageBoundarySamples_.empty()) {
    resolveTimestampContributions(timestampHeapPool_, std::move(cbTimestampHeaps_),
                                  timestampContributions_, stageBoundarySamples_, 0u, 0u, 0u, 0u,
                                  {}, false);
    cbTimestampHeaps_.clear();
    timestampContributions_.clear();
    stageBoundarySamples_.clear();
    activeCbTimestampHeap_ = nullptr;
    activeCbTimestampNextSlot_ = 0u;
  }
  activeMetal4RenderEncoder_.reset();
  for (auto& f : fencePool_) {
    f.reset();
  }
}

void MetalDirectBackendOps::clearAuxPassDesc4Attachments() noexcept {
  if (!reusableAuxPassDesc4_) {
    return;
  }
  if (@available(macOS 26.0, *)) {
    MTL4RenderPassDescriptor* desc4 =
        metal_direct::objcGet<MTL4RenderPassDescriptor*>(reusableAuxPassDesc4_);
    for (std::size_t i = 0u; i < 4u; ++i) {
      MTLRenderPassColorAttachmentDescriptor* ca = desc4.colorAttachments[i];
      ca.texture = nil;
      ca.resolveTexture = nil;
      ca.loadAction = MTLLoadActionDontCare;
      ca.storeAction = MTLStoreActionDontCare;
    }
    desc4.depthAttachment.texture = nil;
    desc4.depthAttachment.resolveTexture = nil;
    desc4.depthAttachment.loadAction = MTLLoadActionDontCare;
    desc4.depthAttachment.storeAction = MTLStoreActionDontCare;
    desc4.stencilAttachment.texture = nil;
    desc4.stencilAttachment.resolveTexture = nil;
    desc4.stencilAttachment.loadAction = MTLLoadActionDontCare;
    desc4.stencilAttachment.storeAction = MTLStoreActionDontCare;
  }
}

void* MetalDirectBackendOps::acquireFreshAuxPassDesc4() noexcept {
  if (@available(macOS 26.0, *)) {
    MTL4RenderPassDescriptor* desc4 =
        reusableAuxPassDesc4_
            ? metal_direct::objcGet<MTL4RenderPassDescriptor*>(reusableAuxPassDesc4_)
            : [[MTL4RenderPassDescriptor alloc] init];
    if (!desc4) {
      return nullptr;
    }
    if (!reusableAuxPassDesc4_) {
      reusableAuxPassDesc4_ =
          metal_direct::adoptRetainedObjC<metal_base::Mtl4RenderPassDescTag>(desc4);
    }
    clearAuxPassDesc4Attachments();
    return reusableAuxPassDesc4_.get();
  }
  return nullptr;
}

void* MetalDirectBackendOps::ensureFenceAt(std::uint8_t slot) noexcept {
  if (slot >= fencePool_.size()) {
    return nullptr;
  }
  if (!fencePool_[slot]) {
    @autoreleasepool {
      id<MTLDevice> dev = metal_direct::mtlDevice(queue_.device());
      if (dev) {
        fencePool_[slot] = metal_direct::adoptRetainedObjC<metal_base::MtlFenceTag>([dev newFence]);
      }
    }
  }
  return fencePool_[slot].get();
}

void MetalDirectBackendOps::emitTraceBarrierPlan(const CbBarrierPlan& plan) noexcept {
  if (!loweringTrace_ || !plan.hasAnySync()) return;
  if (plan.waitNeeded) {
    loweringTrace_->recordBarrier(plan.producerStages, plan.consumerStages,
                                  plan.needsDeviceVisibility);
  }
  for (std::uint8_t i = 0u; i < plan.fenceWaitCount; ++i) {
    const auto& fw = plan.fenceWaits[i];
    loweringTrace_->recordFenceWait(fw.fenceSlot, fw.consumerStages);
  }
}

namespace {
std::uint8_t mtlLoadToTraceOrd(std::uint32_t la) noexcept {
  if (la == MTLLoadActionDontCare) return 0u;
  if (la == MTLLoadActionClear) return 2u;
  return 1u;
}
std::uint8_t mtlStoreToTraceOrd(std::uint32_t sa) noexcept {
  if (sa == MTLStoreActionDontCare) return 0u;
  if (sa == MTLStoreActionUnknown) return 2u;
  if (sa == MTLStoreActionMultisampleResolve) return 3u;
  return 1u;
}
}  // namespace

bool MetalDirectBackendOps::promoteMemorylessSurfaceChecked(core::Handle surface) {
  if (!queue_.pool().promoteMemorylessSurfaceToPrivate(queue_.device(), queue_.limits(), surface,
                                                       activeSeqId_)) {
    return logDirectWireFailure(activeSeqId_);
  }
  if (loweringTrace_) {
    loweringTrace_->recordPromoteMemoryless(resolveOwningTextureId(surface));
  }
  return true;
}

struct MetalDirectBackendOps::PassVisibility {
  query::OcclusionScopeRef scope;
  metal_base::MtlBufferRef buffer;
  bool accumulate = false;

  void apply(MTL4RenderPassDescriptor* desc) const API_AVAILABLE(macos(26.0)) {
    desc.visibilityResultBuffer = metal_direct::mtlBuffer(buffer);
    desc.visibilityResultType =
        accumulate ? MTLVisibilityResultTypeAccumulate : MTLVisibilityResultTypeReset;
  }
};

namespace {

class PassVisibilityGuard {
public:
  explicit PassVisibilityGuard(query::OcclusionScopeRef* scopePtr, bool failOnExit = true) noexcept
      : scopePtr_(scopePtr), failOnExit_(failOnExit) {}
  PassVisibilityGuard(const PassVisibilityGuard&) = delete;
  PassVisibilityGuard& operator=(const PassVisibilityGuard&) = delete;
  ~PassVisibilityGuard() noexcept {
    if (failOnExit_ && scopePtr_ && *scopePtr_) {
      (*scopePtr_)->fail();
    }
  }
  void release() noexcept { scopePtr_ = nullptr; }

private:
  query::OcclusionScopeRef* scopePtr_ = nullptr;
  bool failOnExit_ = true;
};

constexpr MTLLoadAction mtlLoadFromOrd(std::uint32_t ord) noexcept {
  return ord == 2u ? MTLLoadActionClear : (ord == 0u ? MTLLoadActionDontCare : MTLLoadActionLoad);
}

constexpr MTLStoreAction mtlStoreFromOrd(std::uint32_t ord) noexcept {
  switch (ord) {
    case 0u:
      return MTLStoreActionDontCare;
    case 2u:
      return MTLStoreActionUnknown;
    case 3u:
      return MTLStoreActionMultisampleResolve;
    case 4u:
      return MTLStoreActionStoreAndMultisampleResolve;
    default:
      return MTLStoreActionStore;
  }
}

}  // namespace

struct MetalDirectBackendOps::OpenedPassCommitData {
  std::array<metal_base::PixelFormat, 4> activeColorFormats{};
  std::array<metal_base::PixelFormat, kMaxPhysicalColorAttachments> physicalColorFormats{};
  bool copyPhysicalColorFormats = false;
  metal_base::PixelFormat depthFormat = metal_base::PixelFormat::Invalid;
  metal_base::PixelFormat stencilFormat = metal_base::PixelFormat::Invalid;
  std::uint32_t width = 0u;
  std::uint32_t height = 0u;
  std::uint32_t samples = 1u;
  std::array<core::Handle, 4> rts{};
  core::Handle ds{};
  PassDagHints hints{};
  ActivePassWriteTextures writes{};
  ActivePassWriteTextures hazardWrites{};
  std::array<std::uint64_t, 5> hazardWriteSubMasks{};
  std::uint64_t hazardDsReadId = 0u;
  bool fusedSubpassActive = false;
  std::array<std::uint64_t, kMaxPhysicalColorAttachments + 1u> fusedHazardWrites{};
  std::array<std::uint64_t, kMaxPhysicalColorAttachments + 1u> fusedHazardWriteSubMasks{};
  std::uint8_t fusedHazardWriteCount = 0u;
  std::uint8_t colorStorePendingMask = 0u;
  std::uint8_t colorDiscardMask = 0u;
  std::uint8_t colorResolveMask = 0u;
  bool depthStorePending = false;
  bool stencilStorePending = false;
  bool depthEagerDiscard = false;
  bool stencilEagerDiscard = false;
  bool stencilUndefinedAtOpen = false;
  bool passWroteStencil = false;
  bool unwrittenStencilElided = false;
  std::uint8_t colorAttachmentMask = 0u;
  bool colorIsSrgb = false;
  bool colorHasMixedSrgb = false;
  std::uint32_t stageTimestampBucket = 1u;
};

bool MetalDirectBackendOps::commitOpenMetal4Pass(
    Metal4PassOpenSpec& openSpec, PassVisibility& visibility, const OpenedPassCommitData& commit,
    const std::array<std::uint8_t, kMaxPhysicalColorAttachments>* initialColorMap) {
  auto& pool = queue_.pool();
  openSpec.visibility = &visibility;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      MTL4RenderPassDescriptor* desc4 =
          reusablePassDesc4_ ? metal_direct::objcGet<MTL4RenderPassDescriptor*>(reusablePassDesc4_)
                             : [[MTL4RenderPassDescriptor alloc] init];
      if (desc4 && !reusablePassDesc4_) {
        reusablePassDesc4_ =
            metal_direct::adoptRetainedObjC<metal_base::Mtl4RenderPassDescTag>(desc4);
      }
      if (desc4) {
        id<MTL4RenderCommandEncoder> rawEnc4 = metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(
            beginMetal4RenderPassFromSpec(metal_direct::objcRawPtr(desc4), openSpec));
        if (!rawEnc4) {
          return logDirectWireFailure(activeSeqId_);
        }
        [rawEnc4
            setArgumentTable:metal_direct::objcCast<id<MTL4ArgumentTable>>(activeMetal4_.vsTable)
                    atStages:MTLRenderStageVertex];
        [rawEnc4
            setArgumentTable:metal_direct::objcCast<id<MTL4ArgumentTable>>(activeMetal4_.fsTable)
                    atStages:MTLRenderStageFragment];
        const std::uint64_t texEpoch = pool.textureArenaEpoch();
        if (texEpoch != lastTableTexEpoch_) {
          bindingShadow_.invalidateAllTextures();
          boundTexShapes_ = {};
          ++boundTexShapesFfpGen_;
          boundTexSuppressedSwizzle_ = {};
          boundWritableTexMask_ = 0u;
          suppressedAliasTexMask_ = 0u;
          deferredTexBindMask_ = 0u;
          tableTexInvalidated_ = true;
          lastTableTexEpoch_ = texEpoch;
        }
        const std::uint64_t bufEpoch = pool.bufferArenaEpoch();
        if (bufEpoch != lastTableBufEpoch_) {
          bindingShadow_.invalidateAllStreams();
          cachedIbViewValid_ = false;
          tableBufInvalidated_ = true;
          lastTableBufEpoch_ = bufEpoch;
        }
        if (initialColorMap != nullptr &&
            !metal4::applyColorAttachmentMap(metal_direct::objcRawPtr(rawEnc4), *initialColorMap,
                                             kMaxPhysicalColorAttachments)) {
          [rawEnc4 endEncoding];
          return logDirectWireFailure(activeSeqId_);
        }
        activeMetal4RenderEncoder_ =
            metal_direct::retainObjC<metal_base::Mtl4RenderEncoderTag>(rawEnc4);
      }
    }
  }
  if (!activeMetal4RenderEncoder_) {
    return logDirectWireFailure(activeSeqId_);
  }
  activatePassVisibility(std::move(visibility));
  if (commit.copyPhysicalColorFormats) {
    activePhysicalColorFormats_ = commit.physicalColorFormats;
  }
  activeColorFormats_ = commit.activeColorFormats;
  activeDepthFormat_ = commit.depthFormat;
  activeStencilFormat_ = commit.stencilFormat;
  activeWidth_ = commit.width;
  activeHeight_ = commit.height;
  activeSampleCount_ = commit.samples;
  activeRts_ = commit.rts;
  activeDs_ = commit.ds;
  activePassHints_ = commit.hints;
  activeWriteTextures_ = commit.writes;
  activeHazardWrites_ = commit.hazardWrites;
  activeHazardWriteSubMasks_ = commit.hazardWriteSubMasks;
  activeHazardDsReadId_ = commit.hazardDsReadId;
  activeFusedSubpassActive_ = commit.fusedSubpassActive;
  if (commit.fusedSubpassActive) {
    activeFusedHazardWrites_ = commit.fusedHazardWrites;
    activeFusedHazardWriteSubMasks_ = commit.fusedHazardWriteSubMasks;
    activeFusedHazardWriteCount_ = commit.fusedHazardWriteCount;
    activeSubpassFusedTileSamplers_.fill(0xffu);
    activeSubpassFusedTileLogicalSlots_.fill(0xffu);
    activeSubpassFusedTileFormats_ = {};
    activeSubpassFusedSamplerMask_ = 0u;
  }
  passTexRevalidateMask_ = generated::tbdrRevalidateMaskOnPassTransition(
      passTexRevalidateMask_, suppressedAliasTexMask_, boundWritableTexMask_);
  passDeferredTexHazardMask_ = 0u;
  resetPerPassEncoderBindings();
  renderPassOpen_ = true;
  activeCbHasEncodedWork_ = true;
  activeColorStorePendingMask_ = commit.colorStorePendingMask;
  activeColorDiscardMask_ = commit.colorDiscardMask;
  activeColorResolveMask_ = commit.colorResolveMask;
  activeDepthStorePending_ = commit.depthStorePending;
  activeStencilStorePending_ = commit.stencilStorePending;
  activeDepthEagerDiscard_ = commit.depthEagerDiscard;
  activeStencilEagerDiscard_ = commit.stencilEagerDiscard;
  activeStencilUndefinedAtOpen_ = commit.stencilUndefinedAtOpen;
  activePassWroteStencil_ = commit.passWroteStencil;
  activeUnwrittenStencilElided_ = commit.unwrittenStencilElided;
  activeColorAttachmentMask_ = commit.colorAttachmentMask;
  activeColorIsSrgb_ = commit.colorIsSrgb;
  activeColorHasMixedSrgb_ = commit.colorHasMixedSrgb;
  if (countersEnabled_) perf::countRenderPassBegin();
  beginStageBoundaryTimestamp(activeMetal4RenderEncoder_.get(), commit.stageTimestampBucket);
  return true;
}

void* MetalDirectBackendOps::beginMetal4RenderPassFromSpec(void* rawDesc4,
                                                           const Metal4PassOpenSpec& spec) {
  if (@available(macOS 26.0, *)) {
    MTL4RenderPassDescriptor* desc4 = metal_direct::objcCast<MTL4RenderPassDescriptor*>(rawDesc4);
    if (!desc4) return nullptr;
    if (spec.supportColorAttachmentMapping) {
      if (!metal4::setRenderPassSupportColorAttachmentMapping(rawDesc4, true)) {
        return nullptr;
      }
    } else if (spec.clearUnboundColorSlots) {
      (void)metal4::setRenderPassSupportColorAttachmentMapping(rawDesc4, false);
    }
    if (spec.clearUnboundColorSlots) {
      for (std::uint8_t slot = 0u; slot < kMaxPhysicalColorAttachments; ++slot) {
        MTLRenderPassColorAttachmentDescriptor* ca = desc4.colorAttachments[slot];
        ca.texture = nil;
        ca.resolveTexture = nil;
        ca.loadAction = MTLLoadActionDontCare;
        ca.storeAction = MTLStoreActionDontCare;
      }
    }
    for (std::uint8_t p = 0u; p < spec.colorCount; ++p) {
      const auto& c = spec.colors[p];
      if (!c.tex) continue;
      MTLRenderPassColorAttachmentDescriptor* ca = desc4.colorAttachments[c.descIndex];
      ca.texture = metal_direct::objcCast<id<MTLTexture>>(c.tex);
      ca.resolveTexture = c.resolveTex ? metal_direct::objcCast<id<MTLTexture>>(c.resolveTex) : nil;
      ca.loadAction = static_cast<MTLLoadAction>(c.loadAction);
      ca.storeAction = static_cast<MTLStoreAction>(c.storeAction);
      if (c.clearing) {
        ca.clearColor = MTLClearColorMake(c.clearR, c.clearG, c.clearB, c.clearA);
      }
    }
    if (spec.hasDs && spec.ds.hasDepth && spec.ds.tex) {
      MTLRenderPassDepthAttachmentDescriptor* da = desc4.depthAttachment;
      da.texture = metal_direct::objcCast<id<MTLTexture>>(spec.ds.tex);
      da.loadAction = static_cast<MTLLoadAction>(spec.ds.dLoadAction);
      da.storeAction = static_cast<MTLStoreAction>(spec.ds.dStoreAction);
      if (spec.ds.dLoadAction == MTLLoadActionClear) da.clearDepth = spec.ds.clearDepth;
    } else if (spec.clearUnboundColorSlots) {
      MTLRenderPassDepthAttachmentDescriptor* da = desc4.depthAttachment;
      da.texture = nil;
      da.loadAction = MTLLoadActionDontCare;
      da.storeAction = MTLStoreActionDontCare;
    }
    if (spec.hasDs && spec.ds.hasStencil && spec.ds.tex) {
      MTLRenderPassStencilAttachmentDescriptor* sa = desc4.stencilAttachment;
      sa.texture = metal_direct::objcCast<id<MTLTexture>>(spec.ds.tex);
      sa.loadAction = static_cast<MTLLoadAction>(spec.ds.sLoadAction);
      sa.storeAction = static_cast<MTLStoreAction>(spec.ds.sStoreAction);
      if (spec.ds.sLoadAction == MTLLoadActionClear) sa.clearStencil = spec.ds.clearStencil;
    } else if (spec.clearUnboundColorSlots) {
      MTLRenderPassStencilAttachmentDescriptor* sa = desc4.stencilAttachment;
      sa.texture = nil;
      sa.loadAction = MTLLoadActionDontCare;
      sa.storeAction = MTLStoreActionDontCare;
    }
    if (spec.renderTargetWidth != 0u && spec.renderTargetHeight != 0u) {
      desc4.renderTargetWidth = spec.renderTargetWidth;
      desc4.renderTargetHeight = spec.renderTargetHeight;
    }
    if (spec.visibility) {
      spec.visibility->apply(desc4);
    }
    id<MTL4CommandBuffer> cb4 =
        metal_direct::objcCast<id<MTL4CommandBuffer>>(activeMetal4_.commandBuffer);
    id<MTL4RenderCommandEncoder> rawEnc4 =
        cb4 ? [cb4 renderCommandEncoderWithDescriptor:desc4] : nil;
    if (!rawEnc4) return nullptr;
    waitMetal4RenderBarrierPlan(metal_direct::objcRawPtr(rawEnc4), spec.barrierPlan);
    activeTracePhysColorCount_ = spec.colorCount;
    activeTraceDsHasDepth_ = spec.hasDs && spec.ds.hasDepth;
    activeTraceDsHasStencil_ = spec.hasDs && spec.ds.hasStencil;
    activeTraceDepthEagerStore_ = mtlStoreToTraceOrd(spec.ds.dStoreAction);
    activeTraceStencilEagerStore_ = mtlStoreToTraceOrd(spec.ds.sStoreAction);
    for (std::uint8_t p = 0u; p < spec.colorCount; ++p) {
      const auto& c = spec.colors[p];
      activeTracePhysColorLogicalSlot_[p] = c.logicalSlot;
      activeTracePhysColorDescIdx_[p] = c.descIndex;
      activeTracePhysColorEagerStores_[p] = mtlStoreToTraceOrd(c.storeAction);
    }
    if (loweringTrace_) {
      std::vector<TbdrM4ColorAttach> trColors;
      trColors.reserve(spec.colorCount);
      activeTraceSubpassTileReadCount_ = 0u;
      for (std::uint8_t p = 0u; p < spec.colorCount; ++p) {
        const auto& c = spec.colors[p];
        trColors.push_back(TbdrM4ColorAttach{
            .texId = c.owningId,
            .loadAct = mtlLoadToTraceOrd(c.loadAction),
            .storeAct = activeTracePhysColorEagerStores_[p],
            .clearOpId = c.clearing ? c.clearOpId : 0u,
            .clearTag = c.clearing ? c.clearTag : 0u,
            .isMemoryless = c.isMemoryless,
            .subMask = c.subMask,
            .resolveTexId = c.resolveTex ? c.owningId : 0u,
            .pixelFormat = c.pixelFormat,
            .isSrgb = c.isSrgb,
        });
      }
      TbdrM4DsAttach trDs{};
      const bool trHasDs = spec.hasDs && (spec.ds.hasDepth || spec.ds.hasStencil);
      if (trHasDs) {
        trDs = TbdrM4DsAttach{
            .texId = spec.ds.owningId,
            .hasDepth = spec.ds.hasDepth,
            .dLoad = mtlLoadToTraceOrd(spec.ds.dLoadAction),
            .dStore = activeTraceDepthEagerStore_,
            .dClearOp = spec.ds.dClearOpId,
            .dClearTag = spec.ds.dClearTag,
            .hasStencil = spec.ds.hasStencil,
            .sLoad = mtlLoadToTraceOrd(spec.ds.sLoadAction),
            .sStore = activeTraceStencilEagerStore_,
            .sClearOp = spec.ds.sClearOpId,
            .sClearTag = spec.ds.sClearTag,
            .isMemoryless = spec.ds.isMemoryless,
            .subMask = spec.ds.subMask,
        };
      }
      activeTraceLogToPhys_ = spec.initialLogToPhys;
      activeTraceTileReadPhys_.clear();
      loweringTrace_->recordOpenPass(std::move(trColors), trHasDs, trDs, spec.initialLogToPhys);
    }
    return metal_direct::objcRawPtr(rawEnc4);
  }
  return nullptr;
}

void MetalDirectBackendOps::finalizeMetal4RenderPassClose(
    void* rawEnc4, const Metal4PassCloseSpec& spec) noexcept {
  if (!rawEnc4) return;
  if (@available(macOS 26.0, *)) {
    id<MTL4RenderCommandEncoder> enc4 =
        metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(rawEnc4);
    for (std::uint8_t p = 0u; p < spec.colorCount && p < kMaxPhysicalColorAttachments; ++p) {
      if (spec.applyColorStore[p]) {
        [enc4 setColorStoreAction:static_cast<MTLStoreAction>(spec.colorStoreActions[p])
                          atIndex:spec.colorDescIndices[p]];
      }
    }
    if (spec.applyDepthStore) {
      [enc4 setDepthStoreAction:static_cast<MTLStoreAction>(spec.depthStoreAction)];
    }
    if (spec.applyStencilStore) {
      [enc4 setStencilStoreAction:static_cast<MTLStoreAction>(spec.stencilStoreAction)];
    }
    if (loweringTrace_) {
      std::vector<std::uint8_t> finalColors(spec.colorCount, 0u);
      for (std::uint8_t p = 0u; p < spec.colorCount; ++p) {
        finalColors[p] = mtlStoreToTraceOrd(spec.colorStoreActions[p]);
      }
      const std::uint8_t finalDepth =
          spec.hasDepth ? mtlStoreToTraceOrd(spec.depthStoreAction) : 0u;
      const std::uint8_t finalStencil =
          spec.hasStencil ? mtlStoreToTraceOrd(spec.stencilStoreAction) : 0u;
      loweringTrace_->recordClosePass(std::move(finalColors), finalDepth, finalStencil);
    }
    activeTracePhysColorCount_ = 0u;
    activeTraceSubpassTileReadCount_ = 0u;
    activeTraceLogToPhys_.fill(255u);
    activeTraceTileReadPhys_.clear();
    activeTraceDsHasDepth_ = false;
    activeTraceDsHasStencil_ = false;
    updateMetal4RenderFence(rawEnc4, spec.fenceUpdate);
    if (spec.hasStageTimestamp) {
      endStageBoundaryTimestamp(rawEnc4, spec.stageTimestampBucket);
    }
    [enc4 endEncoding];
  }
}

bool MetalDirectBackendOps::applyMetal4SubpassMapAndRecord(
    void* rawEnc4, std::uint8_t subpassIndex, const MultiSubpassFusionPlan& plan,
    const std::array<std::uint8_t, kMaxTileReadsPerSubpass>& tileInputSamplers) {
  if (!metal4::applyColorAttachmentMap(rawEnc4, plan.logicalToPhysical[subpassIndex],
                                       kMaxPhysicalColorAttachments)) {
    return false;
  }
  activeSubpassFusedTileSamplers_.fill(0xffu);
  activeSubpassFusedTileLogicalSlots_.fill(0xffu);
  activeSubpassFusedTileFormats_ = {};
  activeSubpassFusedSamplerMask_ = 0u;
  activeBoundPsoTileSamplers_.fill(0xffu);
  activeBoundPsoTileLogicalSlots_.fill(0xffu);
  const std::uint8_t trCount =
      std::min<std::uint8_t>(plan.tileReadCount[subpassIndex], kMaxTileReadsPerSubpass);
  for (std::uint8_t r = 0u; r < trCount; ++r) {
    const std::uint8_t samp = tileInputSamplers[r];
    const std::uint8_t logSlot = plan.tileReadLogicalSlot[subpassIndex][r];
    const std::uint8_t phys = (logSlot < kMaxPhysicalColorAttachments)
                                  ? plan.logicalToPhysical[subpassIndex][logSlot]
                                  : kInvalidPhysicalAttachment;
    if (samp >= core::kMaxFragmentSamplers || logSlot >= kMaxPhysicalColorAttachments ||
        phys >= plan.physicalColorCount) {
      return false;
    }
    activeSubpassFusedTileSamplers_[r] = samp;
    activeSubpassFusedTileLogicalSlots_[r] = logSlot;
    activeSubpassFusedTileFormats_[r] =
        static_cast<std::uint32_t>(activePhysicalColorFormats_[phys]);
    activeSubpassFusedSamplerMask_ |= (1u << samp);
  }
  if (loweringTrace_) {
    std::array<std::uint8_t, 8> trLp{255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u};
    for (std::size_t l = 0u; l < 8u; ++l) {
      const std::uint8_t phys = plan.logicalToPhysical[subpassIndex][l];
      trLp[l] = (phys < plan.physicalColorCount) ? phys : 255u;
    }
    std::vector<std::uint8_t> trTilePhys;
    activeTraceSubpassTileReadCount_ = 0u;
    for (std::uint8_t r = 0u; r < trCount; ++r) {
      const std::uint8_t logSlot = plan.tileReadLogicalSlot[subpassIndex][r];
      const std::uint8_t phys = plan.logicalToPhysical[subpassIndex][logSlot];
      if (std::find(trTilePhys.begin(), trTilePhys.end(), phys) == trTilePhys.end()) {
        trTilePhys.push_back(phys);
      }
      if (activeTraceSubpassTileReadCount_ < kMaxTileReadsPerSubpass) {
        activeTraceSubpassTileReadIds_[activeTraceSubpassTileReadCount_++] =
            plan.physicalOwningIds[phys];
      }
    }
    activeTraceLogToPhys_ = trLp;
    activeTraceTileReadPhys_ = trTilePhys;
    loweringTrace_->recordSetSubpassMap(trLp, std::move(trTilePhys));
  }
  return true;
}

void MetalDirectBackendOps::waitMetal4RenderBarrierPlan(void* enc4,
                                                        const CbBarrierPlan& plan) noexcept {
  if (!enc4 || !plan.hasAnySync()) {
    return;
  }
  emitTraceBarrierPlan(plan);
  if (@available(macOS 26.0, *)) {
    id<MTL4RenderCommandEncoder> enc = metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(enc4);
    if (plan.waitNeeded) {
      MTLStages prod = 0;
      if ((plan.producerStages & cb_stage::Blit) != 0u) prod |= MTLStageBlit;
      if ((plan.producerStages & cb_stage::Vertex) != 0u) prod |= MTLStageVertex;
      if ((plan.producerStages & cb_stage::Fragment) != 0u) prod |= MTLStageFragment;
      if (prod == 0) prod = MTLStageAll;
      MTLStages cons = 0;
      if ((plan.consumerStages & cb_stage::Vertex) != 0u) cons |= MTLStageVertex;
      if ((plan.consumerStages & cb_stage::Fragment) != 0u) cons |= MTLStageFragment;
      if (cons == 0) cons = MTLStageFragment;
      const MTL4VisibilityOptions vis =
          plan.needsDeviceVisibility ? MTL4VisibilityOptionDevice : MTL4VisibilityOptionNone;
      [enc barrierAfterQueueStages:prod beforeStages:cons visibilityOptions:vis];
    }
    for (std::uint8_t i = 0u; i < plan.fenceWaitCount; ++i) {
      const auto& fw = plan.fenceWaits[i];
      void* rawFence =
          (fw.fenceSlot < fencePool_.size()) ? fencePool_[fw.fenceSlot].get() : nullptr;
      if (!rawFence) continue;
      MTLStages cons = 0;
      if ((fw.consumerStages & cb_stage::Vertex) != 0u) cons |= MTLStageVertex;
      if ((fw.consumerStages & cb_stage::Fragment) != 0u) cons |= MTLStageFragment;
      if (cons == 0) cons = MTLStageFragment;
      [enc waitForFence:metal_direct::objcCast<id<MTLFence>>(rawFence) beforeEncoderStages:cons];
    }
  }
}

void MetalDirectBackendOps::waitMetal4ComputeBarrierPlan(void* comp4,
                                                         const CbBarrierPlan& plan) noexcept {
  if (!comp4 || !plan.hasAnySync()) {
    return;
  }
  emitTraceBarrierPlan(plan);
  if (@available(macOS 26.0, *)) {
    id<MTL4ComputeCommandEncoder> comp =
        metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(comp4);
    if (plan.waitNeeded) {
      MTLStages prod = 0;
      if ((plan.producerStages & cb_stage::Blit) != 0u) prod |= MTLStageBlit;
      if ((plan.producerStages & cb_stage::Vertex) != 0u) prod |= MTLStageVertex;
      if ((plan.producerStages & cb_stage::Fragment) != 0u) prod |= MTLStageFragment;
      if (prod == 0) prod = MTLStageAll;
      const MTL4VisibilityOptions vis =
          plan.needsDeviceVisibility ? MTL4VisibilityOptionDevice : MTL4VisibilityOptionNone;
      [comp barrierAfterQueueStages:prod beforeStages:MTLStageBlit visibilityOptions:vis];
    }
    for (std::uint8_t i = 0u; i < plan.fenceWaitCount; ++i) {
      const auto& fw = plan.fenceWaits[i];
      void* rawFence =
          (fw.fenceSlot < fencePool_.size()) ? fencePool_[fw.fenceSlot].get() : nullptr;
      if (!rawFence) continue;
      [comp waitForFence:metal_direct::objcCast<id<MTLFence>>(rawFence)
          beforeEncoderStages:MTLStageBlit];
    }
  }
}

void MetalDirectBackendOps::updateMetal4RenderFence(void* enc4, const CbFenceUpdate& upd) noexcept {
  if (!enc4 || !upd.updateNeeded) {
    return;
  }
  if (loweringTrace_) {
    loweringTrace_->recordFenceUpdate(upd.fenceSlot, upd.producerStages);
  }
  if (@available(macOS 26.0, *)) {
    void* rawFence = ensureFenceAt(upd.fenceSlot);
    if (!rawFence) return;
    MTLStages after = 0;
    if ((upd.producerStages & cb_stage::Vertex) != 0u) after |= MTLStageVertex;
    if ((upd.producerStages & cb_stage::Fragment) != 0u) after |= MTLStageFragment;
    if (after == 0) after = MTLStageFragment;
    [metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(enc4)
               updateFence:metal_direct::objcCast<id<MTLFence>>(rawFence)
        afterEncoderStages:after];
  }
}

void MetalDirectBackendOps::updateMetal4ComputeFence(void* comp4,
                                                     const CbFenceUpdate& upd) noexcept {
  if (!comp4 || !upd.updateNeeded) {
    return;
  }
  if (loweringTrace_) {
    loweringTrace_->recordFenceUpdate(upd.fenceSlot, upd.producerStages);
  }
  if (@available(macOS 26.0, *)) {
    void* rawFence = ensureFenceAt(upd.fenceSlot);
    if (!rawFence) return;
    [metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(comp4)
               updateFence:metal_direct::objcCast<id<MTLFence>>(rawFence)
        afterEncoderStages:MTLStageBlit];
  }
}
namespace {
core::ColorRGBA clearColor(std::uint32_t argb) {
  constexpr float scale = 1.0f / 255.0f;
  return {float((argb >> 16) & 255) * scale, float((argb >> 8) & 255) * scale,
          float(argb & 255) * scale, float(argb >> 24) * scale};
}

// D3D9 IDirect3DDevice9::Clear writes raw D3DCOLOR bytes without gamma encoding.
// When a Clear is coalesced into a Metal sRGB render pass (D3DRS_SRGBWRITEENABLE),
// convert RGB via the inverse IEC 61966-2-1 transfer so Metal's hardware linear->sRGB
// clear writes the exact raw D3DCOLOR byte values (alpha remains linear).
double srgbChannelToLinear(float c) noexcept {
  const double v = static_cast<double>(std::clamp(c, 0.0f, 1.0f));
  return v <= 0.04045 ? (v / 12.92) : std::pow((v + 0.055) / 1.055, 2.4);
}

bool viewportCovers(const D9CViewport& vp, const resources::SurfaceRecord& s) {
  return util::generated::viewportCoversAttachment(vp.x, vp.y, vp.width, vp.height, s.desc.width,
                                                   s.desc.height,
                                                   util::runtimeConfig().lenientClear);
}

bool scissorCovers(const D9CRect& sc, const resources::SurfaceRecord& s) {
  return s.desc.width > 0u && s.desc.height > 0u && sc.left <= 0 && sc.top <= 0 &&
         static_cast<std::int64_t>(sc.right) >= static_cast<std::int64_t>(s.desc.width) &&
         static_cast<std::int64_t>(sc.bottom) >= static_cast<std::int64_t>(s.desc.height);
}
}  // namespace

std::uint64_t MetalDirectBackendOps::resolveOwningTextureId(core::Handle h) const {
  if (!h) return 0;
  bool isNullRtNoTex = false;
  std::uint64_t surfDepthAliasGroupId = 0u;
  std::uint64_t aliasTextureId = 0u;
  std::uint64_t aliasTexDepthGroupId = 0u;
  if (const auto* s = findCachedSurface(h.value)) {
    isNullRtNoTex = (s->desc.format == core::Format::NullRt && !s->texture);
    surfDepthAliasGroupId = s->depthAliasGroupId;
    if (s->aliasTexture) {
      aliasTextureId = s->aliasTexture.value;
      if (const auto* t = findCachedTexture(s->aliasTexture.value)) {
        aliasTexDepthGroupId = t->depthAliasGroupId;
      }
    }
  }
  std::uint64_t selfTexDepthGroupId = 0u;
  if (const auto* t = findCachedTexture(h.value)) {
    selfTexDepthGroupId = t->depthAliasGroupId;
  }
  // Texture handles already name their owning record; standalone surfaces
  // have no TextureRecord and use their generation-qualified surface identity.
  return generated::resolveSurfaceOwningTexId(h.value, isNullRtNoTex, surfDepthAliasGroupId,
                                              aliasTextureId, aliasTexDepthGroupId,
                                              selfTexDepthGroupId);
}

std::uint64_t MetalDirectBackendOps::resolveSampledTextureOwningId(
    core::Handle tex) const noexcept {
  if (!tex) return 0u;
  const auto* t = findCachedTexture(tex.value);
  return generated::resolveSampledTexOwningId(tex.value, t ? t->depthAliasGroupId : 0u);
}

std::uint8_t MetalDirectBackendOps::resolveSampledTextureAspect(core::Handle tex) const noexcept {
  if (!tex) return 0u;
  if (const auto* t = findCachedTexture(tex.value)) {
    if (convert::formatHasDepthAspect(t->desc.format)) return 1u;
  } else if (const auto* s = findCachedSurface(tex.value)) {
    if (s->desc.depthStencil && convert::formatHasDepthAspect(s->desc.format)) return 1u;
  }
  return 0u;
}

std::uint8_t MetalDirectBackendOps::resolveSurfaceSupportedAspectMask(
    core::Handle surface) const noexcept {
  if (!surface) return 0u;
  const auto* s = findCachedSurface(surface.value);
  if (!s || !s->texture) return 0u;
  if (!s->desc.depthStencil) return 1u;
  return static_cast<std::uint8_t>((convert::formatHasDepthAspect(s->desc.format) ? 2u : 0u) |
                                   (convert::formatHasStencilAspect(s->desc.format) ? 4u : 0u));
}

bool MetalDirectBackendOps::resolveDepthStencilCompatibleWithRenderTargets(
    const std::array<core::Handle, core::kMaxRenderTargets>& renderTargets,
    core::Handle depthStencil) const noexcept {
  if (!depthStencil) return true;
  bool any = false;
  std::uint32_t width = 0u, height = 0u, samples = 1u;
  for (std::size_t i = 0u; i < renderTargets.size(); ++i) {
    if (!renderTargets[i]) continue;
    const auto* s = findCachedSurface(renderTargets[i].value);
    if (!s || !s->texture || s->desc.depthStencil) continue;
    any = true;
    width = s->desc.width;
    height = s->desc.height;
    samples = std::max(1u, core::sampleCount(s->desc.multiSampleType));
    break;
  }
  if (!any) return true;
  const auto* dsRec = findCachedSurface(depthStencil.value);
  if (!dsRec || !dsRec->texture || !dsRec->desc.depthStencil) return false;
  const auto depthSamples = std::max(1u, core::sampleCount(dsRec->desc.multiSampleType));
  return !(depthSamples != samples || dsRec->desc.width < width || dsRec->desc.height < height);
}

bool MetalDirectBackendOps::resolveSurfaceTraceState(core::Handle surface, std::uint64_t& owningId,
                                                     std::uint8_t& undefMask, bool& isMemoryless,
                                                     bool& isDepthStencil) const noexcept {
  owningId = 0u;
  undefMask = 0u;
  isMemoryless = false;
  isDepthStencil = false;
  if (!surface) return false;
  const auto* s = findCachedSurface(surface.value);
  if (!s || !s->texture) return false;
  owningId = resolveOwningTextureId(surface);
  undefMask = s->undefinedAspectMask;
  isMemoryless = s->isMemoryless;
  isDepthStencil = s->desc.depthStencil;
  return owningId != 0u;
}

bool MetalDirectBackendOps::resolveSurfaceRectIsFull(core::Handle surface, bool hasRect,
                                                     const D9CRect& r) const noexcept {
  if (!hasRect) return true;
  if (!surface) return false;
  const auto* s = findCachedSurface(surface.value);
  if (!s) return false;
  return r.left == 0 && r.top == 0 && static_cast<std::int64_t>(r.right) == s->desc.width &&
         static_cast<std::int64_t>(r.bottom) == s->desc.height;
}

bool MetalDirectBackendOps::resolveUpdateTextureHasDirtyRegions(
    core::Handle srcTex, core::Handle dstTex,
    const DirectUpdateTextureDirtySnapshot* dirtySnapshot) const noexcept {
  if (!srcTex || !dstTex) return false;
  const auto* src = findCachedTexture(srcTex.value);
  const auto* dst = findCachedTexture(dstTex.value);
  if (!src || !dst || !src->texture || !dst->texture || src->desc.format != dst->desc.format ||
      src->desc.type != dst->desc.type || !src->desc.levels || !dst->desc.levels ||
      src->desc.levels > 32 || dst->desc.levels > 32) {
    return false;
  }
  if (!dirtySnapshot && !src->dirtyTracker) return true;
  const std::uint32_t srcAvailLevels = std::min(src->desc.levels, src->physicalMipLevels);
  const std::uint32_t dstAvailLevels = std::min(dst->desc.levels, dst->physicalMipLevels);
  const auto mipPlan = dxmt9::d3d9::generated::resolveUpdateTextureMipPlan(
      src->desc.width, src->desc.height, src->desc.depth, srcAvailLevels, dst->desc.width,
      dst->desc.height, dst->desc.depth, dstAvailLevels);
  if (!mipPlan) return false;
  const auto slices = src->desc.type == core::TextureType::Cube ? 6u : 1u;
  const std::uint32_t bw = std::max(1u, core::formatBlockWidth(src->desc.format));
  const std::uint32_t bh = std::max(1u, core::formatBlockHeight(src->desc.format));
  auto hasDirtyInBoxes = [&](bool allDirty, std::uint32_t trkSlices, std::uint32_t trkLevels,
                             const auto& subresources) noexcept -> bool {
    if (allDirty) return true;
    for (std::uint32_t s = 0; s < slices; ++s) {
      const auto* lvl0 = (s < trkSlices && trkLevels > 0u)
                             ? &subresources[static_cast<std::size_t>(s) * trkLevels]
                             : nullptr;
      for (std::uint32_t l = 0; l < mipPlan->copyLevels; ++l) {
        const std::uint32_t srcLevel = mipPlan->srcBase + l;
        const std::uint32_t mipW = dxmt9::d3d9::generated::mipDimClamped(src->desc.width, srcLevel);
        const std::uint32_t mipH =
            dxmt9::d3d9::generated::mipDimClamped(src->desc.height, srcLevel);
        const std::uint32_t mipD = dxmt9::d3d9::generated::mipDimClamped(src->desc.depth, srcLevel);
        auto boxNonEmpty = [&](std::uint32_t dl, std::uint32_t dt, std::uint32_t df,
                               std::uint32_t dr, std::uint32_t db,
                               std::uint32_t dk) noexcept -> bool {
          const std::uint32_t al = std::min((dl / bw) * bw, mipW);
          const std::uint32_t at = std::min((dt / bh) * bh, mipH);
          const std::uint32_t af = std::min(df, mipD);
          const std::uint32_t ar = std::min(((dr + bw - 1u) / bw) * bw, mipW);
          const std::uint32_t ab = std::min(((db + bh - 1u) / bh) * bh, mipH);
          const std::uint32_t ak = std::min(dk, mipD);
          return ar > al && ab > at && ak > af;
        };
        if (s < trkSlices && srcLevel < trkLevels) {
          for (const auto& d :
               subresources[static_cast<std::size_t>(s) * trkLevels + srcLevel].boxes) {
            if (d.dirty && boxNonEmpty(d.left, d.top, d.front, d.right, d.bottom, d.back)) {
              return true;
            }
          }
        }
        if (srcLevel > 0u && lvl0) {
          const std::uint32_t sh = std::min(srcLevel, 31u);
          const std::uint32_t roundMask = (1u << sh) - 1u;
          for (const auto& d : lvl0->boxes) {
            if (!d.dirty) continue;
            if (boxNonEmpty(d.left >> sh, d.top >> sh, d.front >> sh, (d.right + roundMask) >> sh,
                            (d.bottom + roundMask) >> sh, (d.back + roundMask) >> sh)) {
              return true;
            }
          }
        }
      }
    }
    return false;
  };
  if (dirtySnapshot != nullptr) {
    return hasDirtyInBoxes(dirtySnapshot->allDirty, dirtySnapshot->slices, dirtySnapshot->levels,
                           dirtySnapshot->subresources);
  }
  std::lock_guard dirtyLock(src->dirtyTracker->mutex);
  return hasDirtyInBoxes(src->dirtyTracker->allDirty, src->dirtyTracker->slices,
                         src->dirtyTracker->levels, src->dirtyTracker->subresources);
}

bool MetalDirectBackendOps::resolveQueryIsOcclusion(core::Handle query) const noexcept {
  if (!query) return false;
  const auto adapter =
      cachedQueryAdapter_.isOcclusionQuery ? cachedQueryAdapter_ : queue_.directQueryAdapter();
  return adapter.isOcclusionQuery && adapter.isOcclusionQuery(adapter.userdata, query.value);
}

void MetalDirectBackendOps::noteNonWritableTextureWritten(std::uint64_t owningTexId) noexcept {
  if (owningTexId == 0u) return;
  if (!activeEncodeState_) {
    passTexRevalidateMask_ |= 0xfffffu;
    return;
  }
  std::uint32_t m = activeEncodeState_->nonNullTextureMask & 0xfffffu;
  while (m != 0u) {
    const unsigned i = static_cast<unsigned>(std::countr_zero(m));
    m &= m - 1u;
    if (resolveSampledTextureOwningId(activeEncodeState_->textures[i]) == owningTexId) {
      passTexRevalidateMask_ |= (1u << i);
    }
  }
}

std::uint64_t MetalDirectBackendOps::resolveSubresourceMask(core::Handle h) const {
  if (!h) return CbHazardTracker::kAllSubresourcesMask;
  if (const auto* s = findCachedSurface(h.value)) {
    if (s->aliasTexture) {
      return CbHazardTracker::subresourceMask(s->parentLevel, s->parentSlice);
    }
  }
  return CbHazardTracker::kAllSubresourcesMask;
}

std::uint64_t MetalDirectBackendOps::resolveSurfaceSubresourceMask(
    core::Handle surface) const noexcept {
  if (!surface) return 0u;
  const auto* s = findCachedSurface(surface.value);
  if (!s || !s->aliasTexture) return 0u;
  const auto* t = findCachedTexture(s->aliasTexture.value);
  if (!t || (t->desc.levels <= 1u && t->desc.type == core::TextureType::TwoD)) return 0u;
  const std::uint64_t m = CbHazardTracker::subresourceMask(s->parentLevel, s->parentSlice);
  return (m == CbHazardTracker::kAllSubresourcesMask) ? 0u : m;
}

std::uint64_t MetalDirectBackendOps::resolveTextureSubresourceMask(
    core::Handle texture, std::uint32_t subresource) const noexcept {
  if (!texture) return 0u;
  const auto* t = findCachedTexture(texture.value);
  if (!t || (t->desc.levels <= 1u && t->desc.type == core::TextureType::TwoD)) return 0u;
  const auto info = queue_.pool().inspectTextureForInlineUpload(texture, subresource);
  if (!info.subresourceValid) return 0u;
  const std::uint64_t m = CbHazardTracker::subresourceMask(info.mipLevel, info.slice);
  return (m == CbHazardTracker::kAllSubresourcesMask) ? 0u : m;
}

bool MetalDirectBackendOps::resolveSurfaceIsMsaa(core::Handle surface) const {
  if (!surface) return false;
  const auto* s = findCachedSurface(surface.value);
  return s && s->resolveTexture && core::sampleCount(s->desc.multiSampleType) > 1u;
}

bool MetalDirectBackendOps::resolveSurfaceIsDiscardable(core::Handle surface) const {
  if (!surface) return false;
  const auto* s = findCachedSurface(surface.value);
  return s && s->desc.depthStencil && s->desc.discardable;
}

std::uint8_t MetalDirectBackendOps::resolveSurfaceCrossFrameDiscardMask(
    core::Handle surface) const {
  if (!surface || passLoweringMode_ != PassLoweringMode::Tbdr) return 0u;
  const auto* s = findCachedSurface(surface.value);
  if (!s) return 0u;
  // Authorize cross-chunk/present store elision only from explicit D3D9
  // discardability, never from speculative multi-frame clear-first history
  // (R1: a non-discardable depth/color surface cleared in frames 1..N-1 may
  // legitimately be read before clear in frame N+1).
  return generated::d3d9CrossFrameDiscardMask(passLoweringMode_ == PassLoweringMode::Tbdr,
                                              s->desc.depthStencil, s->desc.discardable);
}

bool MetalDirectBackendOps::resolveSampledTextureIsWritable(core::Handle tex) const {
  if (!tex) return false;
  const auto* t = findCachedTexture(tex.value);
  return t && (t->desc.usage & (core::UsageRenderTarget | core::UsageDepthStencil)) != 0u;
}

PendingClearEligibilityInput MetalDirectBackendOps::resolveAttachmentClearFacts(
    const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t flags,
    const D9CViewport& viewport, const D9CRect& scissor, bool scissorEnabled) const {
  PendingClearEligibilityInput f{};
  f.requestedAspects = (flags & ~7u) ? 0 : static_cast<std::uint8_t>(flags);
  // D3D9 Clear honors D3DRS_SCISSORTESTENABLE (Wine visual.c:1323-1375, R-VERIF-38.2).
  f.scissorEnabled = scissorEnabled;
  f.viewportCoversAttachment = true;
  f.scissorCoversAttachment = true;
  f.preservesUnclearedAspects = true;
  const resources::SurfaceRecord* firstColor = nullptr;
  bool compatible = true;
  const bool wantColor = (f.requestedAspects & 1u) != 0u;
  const bool wantDs = (f.requestedAspects & 6u) != 0u;
  bool hasColor = false, allColor = true;
  bool seenColorSrgb = false, firstColorSrgbCap = false, mixedColorSrgbCap = false;
  for (auto h : rts) {
    if (!h) continue;
    const auto* s = findCachedSurface(h.value);
    if (!s || !s->texture || s->desc.depthStencil) {
      allColor = false;
      continue;
    }
    hasColor = true;
    const bool srgbCap = static_cast<bool>(s->srgbTexture) &&
                         (!s->resolveTexture || static_cast<bool>(s->srgbResolveTexture));
    if (!seenColorSrgb) {
      seenColorSrgb = true;
      firstColorSrgbCap = srgbCap;
    } else if (firstColorSrgbCap != srgbCap) {
      mixedColorSrgbCap = true;
    }
    if (wantColor) {
      f.viewportCoversAttachment &= viewportCovers(viewport, *s);
      if (scissorEnabled) f.scissorCoversAttachment &= scissorCovers(scissor, *s);
    }
    if (firstColor) {
      compatible &= firstColor->desc.width == s->desc.width &&
                    firstColor->desc.height == s->desc.height &&
                    core::sampleCount(firstColor->desc.multiSampleType) ==
                        core::sampleCount(s->desc.multiSampleType);
    } else {
      firstColor = s;
    }
  }
  f.hasMixedSrgbCapability = mixedColorSrgbCap;
  if (hasColor && allColor) f.backingPresentAspects |= 1u;
  if (const auto* s = findCachedSurface(ds.value); s && s->texture && s->desc.depthStencil) {
    if (wantDs) {
      f.viewportCoversAttachment &= viewportCovers(viewport, *s);
      if (scissorEnabled) f.scissorCoversAttachment &= scissorCovers(scissor, *s);
    }
    if (firstColor) {
      // D3D9 allows a DS larger than color RTs; exact match is only required
      // when clearing DS alongside a smaller color RT.
      const bool sampleMatch = core::sampleCount(firstColor->desc.multiSampleType) ==
                               core::sampleCount(s->desc.multiSampleType);
      if (wantDs) {
        compatible &= sampleMatch && firstColor->desc.width == s->desc.width &&
                      firstColor->desc.height == s->desc.height;
      } else {
        compatible &= sampleMatch && s->desc.width >= firstColor->desc.width &&
                      s->desc.height >= firstColor->desc.height;
      }
    }
    if (convert::formatHasDepthAspect(s->desc.format)) f.backingPresentAspects |= 2u;
    if (convert::formatHasStencilAspect(s->desc.format)) f.backingPresentAspects |= 4u;
  }
  f.preservesUnclearedAspects = compatible;
  return f;
}

bool MetalDirectBackendOps::preparePassVisibility(bool mayStartQuery, PassVisibility& visibility) {
  auto scope = queue_.activeOcclusionScope();
  const bool active = scope && scope->count;
  if (!needsPassVisibility(active, mayStartQuery)) return true;
  if (active) visibility.scope = std::move(scope);
  if (!ensureCbVisibilityBuffer()) return false;
  // A full buffer may have rotated. Inspect the new cursor after acquisition.
  visibility.buffer = activeCbVisibility_.buffer;
  visibility.accumulate = mustAccumulateVisibility(activeCbVisibilityNextSlot_);
  return true;
}

void MetalDirectBackendOps::activatePassVisibility(PassVisibility&& visibility) noexcept {
  if (visibility.scope) deviceUsesOcclusionQueries_ = true;
  activePassHasVisibilityBuffer_ = static_cast<bool>(visibility.buffer);
  activePassVisibilityBufferHandle_ = visibility.buffer.handle;
  activePassVisibilityCounting_ = false;
  activePassMeshArgTableBound_ = false;
  // Only a user draw arms a contribution. Clear-only passes use no slots.
  deferredOcclusionScope_ = std::move(visibility.scope);
}

bool MetalDirectBackendOps::openRenderPass(const std::array<core::Handle, 4>& rts, core::Handle ds,
                                           const PendingClearState* clear,
                                           ActivePassWriteTextures& writesOut,
                                           std::uint8_t eagerDiscardAspects, bool deferDsStore) {
  PassDagHints fallback{};
  fallback.dsDiscardMask = eagerDiscardAspects;
  fallback.deferDsStore = deferDsStore;
  fallback.passUsesDepth = true;
  fallback.passUsesStencil = true;
  OpenedPassAttachments ignored{};
  return openRenderPassWithHints(rts, ds, clear, writesOut, fallback, ignored);
}

bool MetalDirectBackendOps::openRenderPassWithHints(const std::array<core::Handle, 4>& rts,
                                                    core::Handle ds, const PendingClearState* clear,
                                                    ActivePassWriteTextures& writesOut,
                                                    const PassDagHints& hints,
                                                    OpenedPassAttachments& attached) {
  writesOut = {};
  attached = {};
  if (failed_ || renderPassOpen_) return logDirectWireFailure(activeSeqId_);
  closeComputeEncoder();
  std::array<metal_base::PixelFormat, 4> formats{};
  metal_base::PixelFormat depthFormat = metal_base::PixelFormat::Invalid,
                          stencilFormat = metal_base::PixelFormat::Invalid;
  std::uint32_t width = 0, height = 0, samples = 1;
  bool any = false;
  ActivePassWriteTextures writes{};
  auto include = [&](const resources::SurfaceRecord& s, core::Handle h) {
    const auto n = std::max(1u, core::sampleCount(s.desc.multiSampleType));
    if (any && (n != samples || width != s.desc.width || height != s.desc.height))
      return logDirectWireFailure(activeSeqId_);
    any = true;
    width = s.desc.width;
    height = s.desc.height;
    samples = n;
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
    bool isSrgb = false;
  };
  std::array<PendingColorAttach, 4> colorAttach{};
  std::array<const resources::SurfaceRecord*, 4> rtRecords{};
  std::uint8_t presentColorMask = 0u;
  std::uint8_t clearedColorMask = 0u;
  std::uint8_t colorResolveMask = 0u;
  std::uint8_t colorDiscardMask = 0u;
  const bool tbdr = (passLoweringMode_ == PassLoweringMode::Tbdr);
  const auto color = clearColor(clear ? clear->colorARGB : 0);
  auto& pool = queue_.pool();
  for (std::size_t i = 0; i < rts.size(); ++i) {
    const auto* s = findCachedSurface(rts[i].value);
    if (!s || !s->texture) {
      if (rts[i] && (!s || s->desc.format != core::Format::NullRt))
        return logDirectWireFailure(activeSeqId_);
      continue;
    }
    if (s->desc.depthStencil || !include(*s, rts[i])) return logDirectWireFailure(activeSeqId_);
    rtRecords[i] = s;
    presentColorMask |= static_cast<std::uint8_t>(1u << i);
    if (clear && (clear->aspects & 1u) && clear->renderTargets[i] == rts[i]) {
      clearedColorMask |= static_cast<std::uint8_t>(1u << i);
    }
  }
  const bool hasBoundColor = (presentColorMask != 0u);
  const bool willHaveColorAttach =
      !tbdr ? hasBoundColor
            : ((presentColorMask &
                (hints.valid ? (hints.colorWrittenMask | clearedColorMask) : 0xfu)) != 0u);
  bool depthStorePending = false, stencilStorePending = false;
  bool depthEagerDiscard = false, stencilEagerDiscard = false;
  bool stencilUndefinedAtOpen = false;
  id<MTLTexture> dsMtlTex = nil;
  bool dsHasDepth = false, dsHasStencil = false;
  bool dsClearDepth = false, dsClearStencil = false;
  MTLLoadAction depthLoad = MTLLoadActionLoad;
  MTLLoadAction stencilLoad = MTLLoadActionLoad;
  MTLStoreAction depthStore = MTLStoreActionStore;
  MTLStoreAction stencilStore = MTLStoreActionStore;
  const auto sanitizeClearDepth = [](float z) noexcept -> double {
    return std::isfinite(z) ? std::clamp<double>(static_cast<double>(z), 0.0, 1.0) : 1.0;
  };
  double dsClearDepthVal = clear ? sanitizeClearDepth(clear->z) : 1.0;
  std::uint32_t dsClearStencilVal = clear ? clear->stencil : 0u;
  if (ds) {
    const auto* s = findCachedSurface(ds.value);
    if (!s || !s->texture || !s->desc.depthStencil) return logDirectWireFailure(activeSeqId_);
    // D3D9 permits a depth/stencil larger than the color targets (GT1 keeps
    // its full-size depth buffer bound while drawing downsampled bloom).
    // Colors still agree exactly; depth must cover the render area and match
    // its sample count. Explicit Metal render dimensions preserve that area.
    const auto depthSamples = std::max(1u, core::sampleCount(s->desc.multiSampleType));
    // A44: mismatched color/depth MSAA or undersized depth must omit the
    // incompatible depth attachment instead of fail-stopping the device.
    const bool dsMismatchesColor =
        any && (depthSamples != samples || s->desc.width < width || s->desc.height < height);
    if (!dsMismatchesColor) {
      if (!any && !include(*s, ds)) return logDirectWireFailure(activeSeqId_);
      id<MTLTexture> probedDsTex = metal_direct::mtlTexture(s->texture);
      const metal_base::PixelFormat dsFmt =
          static_cast<metal_base::PixelFormat>([probedDsTex pixelFormat]);
      const bool match = clear && clear->depthStencil == ds;
      const bool deferStore = tbdr && hints.deferDsStore;
      const bool hasDepthAspect = convert::formatHasDepthAspect(s->desc.format);
      const bool hasStencilAspect = convert::formatHasStencilAspect(s->desc.format);
      const bool candidateClearDepth = match && (clear->aspects & 2u);
      const bool candidateClearStencil = match && (clear->aspects & 4u);
      const bool canOmitDsAspect = tbdr && hints.valid;
      const bool omitDepth =
          hasDepthAspect && canOmitDsAspect && !hints.passUsesDepth && !candidateClearDepth &&
          (willHaveColorAttach ||
           (hasStencilAspect && (hints.passUsesStencil || candidateClearStencil)));
      if (hasDepthAspect && !omitDepth) {
        dsHasDepth = true;
        depthFormat = dsFmt;
        dsClearDepth = candidateClearDepth;
        depthEagerDiscard = tbdr && ((hints.dsDiscardMask & 2u) != 0u);
        depthStorePending = deferStore && !depthEagerDiscard;
        const bool allowDepthDontCare =
            ((s->undefinedAspectMask & 2u) != 0u) || hints.depthLoadDontCare;
        depthLoad = mtlLoadFromOrd(
            generated::tbdrResolveDsLoadActionOrd(dsClearDepth, tbdr, allowDepthDontCare));
        depthStore = mtlStoreFromOrd(
            generated::tbdrResolveDsStoreActionOrd(depthStorePending, depthEagerDiscard));
      }
      if (hasStencilAspect) {
        const bool omitStencil = canOmitDsAspect && !hints.passUsesStencil &&
                                 !candidateClearStencil && (willHaveColorAttach || dsHasDepth);
        if (!omitStencil) {
          dsHasStencil = true;
          stencilFormat = dsFmt;
          dsClearStencil = candidateClearStencil;
          const bool stencilUndefinedBefore = (s->undefinedAspectMask & 4u) != 0u;
          stencilUndefinedAtOpen = stencilUndefinedBefore;
          const bool unwrittenElide =
              canElideUnwrittenStencil(tbdr, stencilUndefinedBefore, dsClearStencil, hints.valid,
                                       hints.passWritesStencil, hints.openAtChunkEnd);
          if (unwrittenElide) {
            stencilEagerDiscard = true;
            stencilStorePending = false;
            stencilLoad = MTLLoadActionDontCare;
            stencilStore = MTLStoreActionDontCare;
            attached.unwrittenStencilElided = true;
            if (countersEnabled_) perf::countRenderPassUnwrittenStencilElided();
          } else {
            stencilEagerDiscard = tbdr && ((hints.dsDiscardMask & 4u) != 0u);
            stencilStorePending = deferStore && !stencilEagerDiscard;
            stencilLoad = mtlLoadFromOrd(generated::tbdrResolveDsLoadActionOrd(
                dsClearStencil, tbdr, stencilUndefinedBefore));
            stencilStore = mtlStoreFromOrd(
                generated::tbdrResolveDsStoreActionOrd(stencilStorePending, stencilEagerDiscard));
          }
        }
      }
      if (hasBoundColor && (dsHasDepth || dsHasStencil) &&
          writes.count < writes.owningTextures.size()) {
        writes.owningTextures[writes.count++] = resolveOwningTextureId(ds);
      }
      const bool dsNeedsPrivate = (dsHasDepth && generated::tbdrAttachmentNeedsPrivateBacking(
                                                     mtlLoadToTraceOrd(depthLoad),
                                                     mtlStoreToTraceOrd(depthStore), false)) ||
                                  (dsHasStencil && generated::tbdrAttachmentNeedsPrivateBacking(
                                                       mtlLoadToTraceOrd(stencilLoad),
                                                       mtlStoreToTraceOrd(stencilStore), false));
      if (s->isMemoryless && dsNeedsPrivate) {
        if (!promoteMemorylessSurfaceChecked(ds)) {
          return false;
        }
        s = findCachedSurface(ds.value);
        if (!s || !s->texture) return logDirectWireFailure(activeSeqId_);
      }
      dsMtlTex = metal_direct::mtlTexture(s->texture);
      attached.stencil = dsHasStencil;
      attached.depth = dsHasDepth;
      attached.supportedDsMask = (hasDepthAspect ? 2u : 0u) | (hasStencilAspect ? 4u : 0u);
    }
  }
  // Rule H / G: strip unwritten, uncleared color attachments when at least one
  // other attachment (color or depth/stencil) remains.
  const std::uint8_t colorStripMask =
      computePassColorStripMask(tbdr, hints.valid, presentColorMask, hints.colorWrittenMask,
                                clearedColorMask, dsHasDepth || dsHasStencil);
  attached.omittedColorMask = colorStripMask;
  for (std::size_t i = 0; i < rts.size(); ++i) {
    const auto* s = rtRecords[i];
    if (!s) continue;
    const std::uint8_t bit = static_cast<std::uint8_t>(1u << i);
    if ((colorStripMask & bit) != 0u) {
      if (countersEnabled_) perf::countRenderPassColorAttachmentStripped();
      continue;
    }
    const bool clearing = (clearedColorMask & bit) != 0u;
    const bool hasResolve = static_cast<bool>(s->resolveTexture);
    const bool discardColor = tbdr && ((hints.colorDiscardMask & bit) != 0u);
    const bool deferColor = tbdr && !discardColor && (!hasResolve || !s->isMemoryless) &&
                            ((hints.deferColorStoreMask & bit) != 0u);
    const bool fullscreenOverwrite = tbdr && ((hints.colorLoadDontCareMask & bit) != 0u);
    const std::uint32_t colorLoadOrd = generated::tbdrResolveColorLoadActionOrd(
        clearing, tbdr, (s->undefinedAspectMask & 1u) != 0u, fullscreenOverwrite,
        (s->undefinedAspectMask & 8u) != 0u);
    const MTLLoadAction colorLoad = mtlLoadFromOrd(colorLoadOrd);
    if (countersEnabled_ && colorLoad == MTLLoadActionDontCare) {
      perf::countRenderPassLoadActionColorDontCare(fullscreenOverwrite);
    }
    const std::uint32_t colorStoreOrd =
        generated::tbdrResolveColorStoreActionOrd(deferColor, hasResolve, discardColor);
    const MTLStoreAction colorStore = mtlStoreFromOrd(colorStoreOrd);
    const bool needPrivateForSrgb =
        hints.srgbWriteEnable && !s->srgbTexture &&
        convert::toFormatMetalPolicy(s->desc, queue_.limits()).supportsSrgbView;
    const bool needPrivate = generated::tbdrAttachmentNeedsPrivateBacking(
        colorLoadOrd, colorStoreOrd, needPrivateForSrgb);
    if (s->isMemoryless && needPrivate) {
      if (!promoteMemorylessSurfaceChecked(rts[i])) {
        return false;
      }
      s = findCachedSurface(rts[i].value);
      if (!s || !s->texture) return logDirectWireFailure(activeSeqId_);
    }
    const bool useSrgbView = hints.srgbWriteEnable && static_cast<bool>(s->srgbTexture) &&
                             (!hasResolve || static_cast<bool>(s->srgbResolveTexture));
    id<MTLTexture> mtlTex = metal_direct::mtlTexture(useSrgbView ? s->srgbTexture : s->texture);
    formats[i] = static_cast<metal_base::PixelFormat>([mtlTex pixelFormat]);
    colorAttach[i].tex = mtlTex;
    colorAttach[i].resolveTex =
        hasResolve ? metal_direct::mtlTexture(metal_base::MtlTextureRef{
                         useSrgbView ? s->srgbResolveTexture.handle : s->resolveTexture.handle})
                   : nil;
    colorAttach[i].loadAction = colorLoad;
    colorAttach[i].storeAction = colorStore;
    colorAttach[i].clearing = clearing;
    colorAttach[i].deferStore = deferColor;
    colorAttach[i].isSrgb = useSrgbView;
    if (hasResolve) colorResolveMask |= bit;
    if (discardColor) colorDiscardMask |= bit;
  }
  if (hints.valid) {
    for (std::uint8_t k = 0u; k < hints.sampledTexCount && k < hints.sampledTexIds.size(); ++k) {
      const std::uint64_t tid = hints.sampledTexIds[k];
      for (std::size_t rtIdx = 0u; rtIdx < core::kMaxRenderTargets; ++rtIdx) {
        const bool rtPhysBound = (colorAttach[rtIdx].tex != nil);
        if (rts[rtIdx] && pipeline::generated::isTextureFeedbackLoop(
                              resolveOwningTextureId(rts[rtIdx]), tid, rtPhysBound, true)) {
          if (colorAttach[rtIdx].storeAction == MTLStoreActionDontCare) {
            colorAttach[rtIdx].storeAction = MTLStoreActionStore;
            colorDiscardMask &= static_cast<std::uint8_t>(~(1u << rtIdx));
          }
        }
      }
      if (ds && pipeline::generated::isTextureFeedbackLoop(resolveOwningTextureId(ds), tid,
                                                           (dsMtlTex != nil), true)) {
        if (depthStore == MTLStoreActionDontCare) {
          depthStore = MTLStoreActionStore;
          depthEagerDiscard = false;
        }
      }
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
  closeComputeEncoder();
  const bool passMayUseQuery = !hints.valid || hints.hasQuery || hints.openAtChunkEnd;
  PassVisibility visibility{};
  PassVisibilityGuard visibilityGuard(&visibility.scope, /*failOnExit=*/true);
  if (!preparePassVisibility(
          inPassOcclusionEnabled() && deviceUsesOcclusionQueries_ && passMayUseQuery, visibility)) {
    return logDirectWireFailure(activeSeqId_);
  }
  std::uint8_t colorStorePendingMask = 0u;
  Metal4PassOpenSpec openSpec{};
  openSpec.supportColorAttachmentMapping = false;
  openSpec.clearUnboundColorSlots = true;
  openSpec.renderTargetWidth = width;
  openSpec.renderTargetHeight = height;
  const MTLClearColor mtlClearColor = MTLClearColorMake(color.r, color.g, color.b, color.a);
  const MTLClearColor mtlClearColorSrgb =
      MTLClearColorMake(srgbChannelToLinear(color.r), srgbChannelToLinear(color.g),
                        srgbChannelToLinear(color.b), color.a);
  for (std::size_t i = 0; i < colorAttach.size(); ++i) {
    if (!colorAttach[i].tex) continue;
    const std::uint8_t physIdx = openSpec.colorCount++;
    const auto* surfRec = findCachedSurface(rts[i].value);
    const MTLClearColor cc = colorAttach[i].isSrgb ? mtlClearColorSrgb : mtlClearColor;
    openSpec.initialLogToPhys[i] = physIdx;
    openSpec.colors[physIdx] = Metal4ColorAttachSpec{
        .tex = metal_direct::objcRawPtr(colorAttach[i].tex),
        .resolveTex = metal_direct::objcRawPtr(colorAttach[i].resolveTex),
        .owningId = resolveOwningTextureId(rts[i]),
        .subMask = resolveSurfaceSubresourceMask(rts[i]),
        .loadAction = static_cast<std::uint32_t>(colorAttach[i].loadAction),
        .storeAction = static_cast<std::uint32_t>(colorAttach[i].storeAction),
        .logicalSlot = static_cast<std::uint8_t>(i),
        .descIndex = static_cast<std::uint8_t>(i),
        .clearing = colorAttach[i].clearing,
        .isMemoryless = surfRec ? surfRec->isMemoryless : false,
        .pixelFormat = static_cast<std::uint32_t>(formats[i]),
        .isSrgb = colorAttach[i].isSrgb,
        .clearR = cc.red,
        .clearG = cc.green,
        .clearB = cc.blue,
        .clearA = cc.alpha,
        .clearOpId = colorAttach[i].clearing && clear ? clear->colorClearOpId : 0u,
        .clearTag = colorAttach[i].clearing && clear ? clear->colorARGB : 0u,
    };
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
  if (dsHasDepth && !depthStorePending) {
    pool.updateSurfaceUndefinedAspectMask(ds, depthEagerDiscard ? 0u : 2u,
                                          depthEagerDiscard ? 2u : 0u);
  }
  if (dsHasStencil && !stencilStorePending) {
    pool.updateSurfaceUndefinedAspectMask(ds, stencilEagerDiscard ? 0u : 4u,
                                          stencilEagerDiscard ? 4u : 0u);
  }
  if (ds && (dsHasDepth || dsHasStencil)) {
    const auto* dsRec = findCachedSurface(ds.value);
    openSpec.hasDs = true;
    openSpec.ds = Metal4DsAttachSpec{
        .tex = metal_direct::objcRawPtr(dsMtlTex),
        .owningId = resolveOwningTextureId(ds),
        .subMask = resolveSurfaceSubresourceMask(ds),
        .hasDepth = dsHasDepth,
        .dLoadAction = static_cast<std::uint32_t>(depthLoad),
        .dStoreAction = static_cast<std::uint32_t>(depthStore),
        .clearDepth = dsClearDepthVal,
        .dClearOpId = dsClearDepth && clear ? clear->depthClearOpId : 0u,
        .dClearTag = dsClearDepth && clear ? std::bit_cast<std::uint32_t>(clear->z) : 0u,
        .hasStencil = dsHasStencil,
        .sLoadAction = static_cast<std::uint32_t>(stencilLoad),
        .sStoreAction = static_cast<std::uint32_t>(stencilStore),
        .clearStencil = dsClearStencilVal,
        .sClearOpId = dsClearStencil && clear ? clear->stencilClearOpId : 0u,
        .sClearTag = dsClearStencil && clear ? (clear->stencil & 0xffu) : 0u,
        .isMemoryless = dsRec ? dsRec->isMemoryless : false,
    };
  }
  ActivePassWriteTextures hazardWrites{};
  std::array<std::uint64_t, 5> hazardWriteSubMasks{};
  hazardWriteSubMasks.fill(CbHazardTracker::kAllSubresourcesMask);
  for (std::size_t s = 0u; s < 4u; ++s) {
    if (colorAttach[s].tex && hazardWrites.count < hazardWrites.owningTextures.size()) {
      const std::uint64_t ownId = resolveOwningTextureId(rts[s]);
      if (ownId != 0u) {
        const std::uint8_t idx = hazardWrites.count++;
        hazardWrites.owningTextures[idx] = ownId;
        hazardWriteSubMasks[idx] = resolveSubresourceMask(rts[s]);
      }
    }
  }
  const bool dsWrittenInPass = generated::tbdrDsWrittenInPass(
      static_cast<bool>(ds), dsHasDepth, dsHasStencil, tbdr, dsClearDepth, dsClearStencil,
      hints.valid, hints.passWritesDepth, hints.passWritesStencil, mtlStoreToTraceOrd(depthStore),
      mtlStoreToTraceOrd(stencilStore));
  std::uint64_t hazardDsReadId = 0u;
  if (ds) {
    const std::uint64_t dsOwnId = resolveOwningTextureId(ds);
    if (dsWrittenInPass && hazardWrites.count < hazardWrites.owningTextures.size()) {
      const std::uint8_t idx = hazardWrites.count++;
      hazardWrites.owningTextures[idx] = dsOwnId;
      hazardWriteSubMasks[idx] = resolveSubresourceMask(ds);
    } else if (!dsWrittenInPass && (dsHasDepth || dsHasStencil)) {
      hazardDsReadId = dsOwnId;
    }
  }
  std::array<std::uint64_t, 21> passReads{};
  std::size_t passReadCount = 0u;
  for (std::uint8_t k = 0u; k < hints.sampledTexCount && k < 20u; ++k) {
    passReads[passReadCount++] = hints.sampledTexIds[k];
  }
  if (hazardDsReadId != 0u) {
    passReads[passReadCount++] = hazardDsReadId;
  }
  openSpec.barrierPlan = cbHazardTracker_.planRenderPass(
      std::span<const std::uint64_t>(hazardWrites.owningTextures.data(), hazardWrites.count),
      std::span<const std::uint64_t>(passReads.data(), passReadCount),
      !hints.valid || hints.readsAllTextures, hints.hasVertexSampledTex,
      std::span<const std::uint64_t>(hazardWriteSubMasks.data(), hazardWrites.count));
  OpenedPassCommitData commit{};
  commit.activeColorFormats = formats;
  commit.depthFormat = depthFormat;
  commit.stencilFormat = stencilFormat;
  commit.width = width;
  commit.height = height;
  commit.samples = samples;
  commit.rts = rts;
  commit.ds = ds;
  commit.hints = hints;
  commit.writes = writes;
  commit.hazardWrites = hazardWrites;
  commit.hazardWriteSubMasks = hazardWriteSubMasks;
  commit.hazardDsReadId = hazardDsReadId;
  commit.colorStorePendingMask = colorStorePendingMask;
  commit.colorDiscardMask = colorDiscardMask;
  commit.colorResolveMask = colorResolveMask;
  commit.depthStorePending = depthStorePending;
  commit.stencilStorePending = stencilStorePending;
  commit.depthEagerDiscard = depthEagerDiscard;
  commit.stencilEagerDiscard = stencilEagerDiscard;
  commit.stencilUndefinedAtOpen = stencilUndefinedAtOpen;
  commit.passWroteStencil = dsClearStencil;
  commit.unwrittenStencilElided = attached.unwrittenStencilElided;
  std::uint8_t colorAttachmentMask = 0u;
  bool anyColorAttached = false;
  bool colorIsSrgb = false;
  bool colorHasMixedSrgb = false;
  for (std::size_t i = 0u; i < colorAttach.size(); ++i) {
    if (!colorAttach[i].tex) continue;
    colorAttachmentMask |= static_cast<std::uint8_t>(1u << i);
    if (!anyColorAttached) {
      anyColorAttached = true;
      colorIsSrgb = colorAttach[i].isSrgb;
    } else if (colorIsSrgb != colorAttach[i].isSrgb) {
      colorHasMixedSrgb = true;
    }
  }
  commit.colorAttachmentMask = colorAttachmentMask;
  commit.colorIsSrgb = colorIsSrgb;
  commit.colorHasMixedSrgb = colorHasMixedSrgb;
  attached.dsHazardReadOnly = (hazardDsReadId != 0u);
  attached.colorHasMixedSrgb = colorHasMixedSrgb;
  commit.stageTimestampBucket = 1u;
  if (!commitOpenMetal4Pass(openSpec, visibility, commit, /*initialColorMap=*/nullptr)) {
    return false;
  }
  visibilityGuard.release();
  writesOut = writes;
  attached.eagerColorMask = colorDiscardMask;
  attached.pendingColorMask = colorStorePendingMask;
  return true;
}

bool MetalDirectBackendOps::ensureCbVisibilityBuffer() {
  if (activeCbVisibility_.buffer && activeCbVisibilityNextSlot_ < kVisibilitySlotsPerBuffer) {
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
    auto visBuf = metal_direct::adoptObjC([metal_direct::mtlDevice(queue_.device())
        newBufferWithLength:kVisibilitySlotsPerBuffer * sizeof(std::uint64_t)
                    options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked]);
    if (!visBuf) {
      return false;
    }
    [visBuf.get() setLabel:@"direct_wire_visibility_pool"];
    next.ptr = static_cast<std::uint64_t*>([visBuf.get() contents]);
    if (!next.ptr) {
      return false;
    }
    next.buffer = metal_direct::adoptNewRetained<metal_base::MtlBufferHandle>(visBuf.release());
    queue_.residencySet().addAllocation(next.buffer.handle);
  }
  cbVisibilityBuffers_.push_back(next);
  activeCbVisibility_ = std::move(next);
  activeCbVisibilityNextSlot_ = 0;
  return true;
}

void MetalDirectBackendOps::resetPerPassEncoderBindings() noexcept {
  bindingShadow_.resetPassPreserveMetal4Tables();
  metal4ImpCache_.lastEnc = nullptr;
  hasBoundDepthState_ = false;
  lastBoundNoStencilIdx_ = 0xffu;
  lastBoundSamplerLodBias_ = false;
  lastBoundFragmentlessDepthOnly_ = false;
  hasBoundVsVolatile_ = false;
  hasBoundFsVolatile_ = false;
  deferredLodBiasDirty_ = false;
  deferredFsVolatileDirty_ = false;
  lastStencilRef_ = 0;
  activeBoundPsoTileSamplers_.fill(0xffu);
  activeBoundPsoTileLogicalSlots_.fill(0xffu);
}

void MetalDirectBackendOps::closeRenderPass() {
  closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::Final);
}

void MetalDirectBackendOps::closeRenderPassWithDiscard(std::uint8_t discardAspects,
                                                       std::uint8_t colorDiscardMask,
                                                       perf::EncoderSplitReason reason) {
  if (passLoweringMode_ != PassLoweringMode::Tbdr) {
    discardAspects = 0u;
    colorDiscardMask = 0u;
  }
  auto& pool = queue_.pool();
  if (renderPassOpen_) {
    if (activeMetal4RenderEncoder_) {
      if (@available(macOS 26.0, *)) {
        id<MTL4RenderCommandEncoder> enc4 =
            metal_direct::objcGet<id<MTL4RenderCommandEncoder>>(activeMetal4RenderEncoder_);
        Metal4PassCloseSpec closeSpec{};
        closeSpec.colorCount = activeTracePhysColorCount_;
        // Map physical slots to resolved MTLStoreActions without drift.
        for (std::uint8_t p = 0u; p < closeSpec.colorCount && p < kMaxPhysicalColorAttachments;
             ++p) {
          const std::uint8_t ls = activeTracePhysColorLogicalSlot_[p];
          const std::uint8_t bit = static_cast<std::uint8_t>(1u << ls);
          closeSpec.colorDescIndices[p] = activeTracePhysColorDescIdx_[p];
          if (!activeFusedSubpassActive_ && (activeColorStorePendingMask_ & bit) != 0u) {
            const bool discardC = (colorDiscardMask & bit) != 0u;
            const bool hasResolve = (activeColorResolveMask_ & bit) != 0u;
            const MTLStoreAction colorAction =
                hasResolve ? (discardC ? MTLStoreActionMultisampleResolve
                                       : MTLStoreActionStoreAndMultisampleResolve)
                           : (discardC ? MTLStoreActionDontCare : MTLStoreActionStore);
            closeSpec.colorStoreActions[p] = static_cast<std::uint32_t>(colorAction);
            closeSpec.applyColorStore[p] = true;
            pool.updateSurfaceUndefinedAspectMask(activeRts_[ls], discardC ? 0u : 1u,
                                                  discardC ? 1u : 0u);
            if (countersEnabled_) {
              perf::countRenderPassStoreActionColor(static_cast<std::uint32_t>(colorAction));
            }
          } else {
            const std::uint8_t eagerOrd = activeTracePhysColorEagerStores_[p];
            closeSpec.colorStoreActions[p] =
                eagerOrd == 0u
                    ? MTLStoreActionDontCare
                    : (eagerOrd == 3u ? MTLStoreActionMultisampleResolve : MTLStoreActionStore);
          }
        }
        // Preserve pending store application even when loweringTrace_ is off.
        if (closeSpec.colorCount == 0u) {
          for (std::size_t i = 0u; i < 4u; ++i) {
            const std::uint8_t bit = static_cast<std::uint8_t>(1u << i);
            if ((activeColorStorePendingMask_ & bit) != 0u) {
              const bool discardC = (colorDiscardMask & bit) != 0u;
              const bool hasResolve = (activeColorResolveMask_ & bit) != 0u;
              const MTLStoreAction colorAction =
                  hasResolve ? (discardC ? MTLStoreActionMultisampleResolve
                                         : MTLStoreActionStoreAndMultisampleResolve)
                             : (discardC ? MTLStoreActionDontCare : MTLStoreActionStore);
              closeSpec.colorStoreActions[i] = static_cast<std::uint32_t>(colorAction);
              closeSpec.applyColorStore[i] = true;
              if (i >= closeSpec.colorCount)
                closeSpec.colorCount = static_cast<std::uint8_t>(i + 1u);
              pool.updateSurfaceUndefinedAspectMask(activeRts_[i], discardC ? 0u : 1u,
                                                    discardC ? 1u : 0u);
              if (countersEnabled_) {
                perf::countRenderPassStoreActionColor(static_cast<std::uint32_t>(colorAction));
              }
            }
          }
        }
        closeSpec.hasDepth = activeTraceDsHasDepth_;
        if (activeDepthStorePending_) {
          const bool discardD = (discardAspects & 2u) != 0u;
          const MTLStoreAction depthAction =
              discardD ? MTLStoreActionDontCare : MTLStoreActionStore;
          closeSpec.depthStoreAction = static_cast<std::uint32_t>(depthAction);
          closeSpec.applyDepthStore = true;
          closeSpec.hasDepth = true;
          pool.updateSurfaceUndefinedAspectMask(activeDs_, discardD ? 0u : 2u, discardD ? 2u : 0u);
          if (countersEnabled_)
            perf::countRenderPassStoreActionDepth(static_cast<std::uint32_t>(depthAction));
        } else {
          closeSpec.depthStoreAction =
              activeTraceDepthEagerStore_ == 0u ? MTLStoreActionDontCare : MTLStoreActionStore;
          if (activeDepthFormat_ != metal_base::PixelFormat::Invalid && countersEnabled_) {
            perf::countRenderPassStoreActionDepth(static_cast<std::uint32_t>(
                activeDepthEagerDiscard_ ? metal_base::StoreAction::DontCare
                                         : metal_base::StoreAction::Store));
          }
        }
        closeSpec.hasStencil = activeTraceDsHasStencil_;
        if (activeStencilStorePending_) {
          const bool unwrittenElide = canElideDeferredUnwrittenStencil(
              passLoweringMode_ == PassLoweringMode::Tbdr, activeStencilUndefinedAtOpen_,
              activePassWroteStencil_);
          const bool discardS = ((discardAspects & 4u) != 0u) || unwrittenElide;
          if (unwrittenElide && (discardAspects & 4u) == 0u) {
            ++deferredUnwrittenStencilElided_;
            if (countersEnabled_) {
              perf::countRenderPassUnwrittenStencilElided();
            }
          }
          const MTLStoreAction stencilAction =
              discardS ? MTLStoreActionDontCare : MTLStoreActionStore;
          closeSpec.stencilStoreAction = static_cast<std::uint32_t>(stencilAction);
          closeSpec.applyStencilStore = true;
          closeSpec.hasStencil = true;
          pool.updateSurfaceUndefinedAspectMask(activeDs_, discardS ? 0u : 4u, discardS ? 4u : 0u);
          if (countersEnabled_)
            perf::countRenderPassStoreActionStencil(static_cast<std::uint32_t>(stencilAction));
        } else {
          closeSpec.stencilStoreAction =
              activeTraceStencilEagerStore_ == 0u ? MTLStoreActionDontCare : MTLStoreActionStore;
          if (activeStencilFormat_ != metal_base::PixelFormat::Invalid && countersEnabled_) {
            perf::countRenderPassStoreActionStencil(static_cast<std::uint32_t>(
                activeStencilEagerDiscard_ ? metal_base::StoreAction::DontCare
                                           : metal_base::StoreAction::Store));
          }
        }
        std::array<std::uint64_t, 21> closeReads{};
        std::size_t closeReadCount = 0u;
        for (std::uint8_t k = 0u; k < activePassHints_.sampledTexCount && k < 20u; ++k) {
          closeReads[closeReadCount++] = activePassHints_.sampledTexIds[k];
        }
        if (activeHazardDsReadId_ != 0u) {
          closeReads[closeReadCount++] = activeHazardDsReadId_;
        }
        const std::span<const std::uint64_t> closeWrites =
            (activeFusedHazardWriteCount_ > 0u)
                ? std::span<const std::uint64_t>(activeFusedHazardWrites_.data(),
                                                 activeFusedHazardWriteCount_)
                : std::span<const std::uint64_t>(activeHazardWrites_.owningTextures.data(),
                                                 activeHazardWrites_.count);
        const std::span<const std::uint64_t> closeWriteSubMasks =
            (activeFusedHazardWriteCount_ > 0u)
                ? std::span<const std::uint64_t>(activeFusedHazardWriteSubMasks_.data(),
                                                 activeFusedHazardWriteCount_)
                : std::span<const std::uint64_t>(activeHazardWriteSubMasks_.data(),
                                                 activeHazardWrites_.count);
        closeSpec.fenceUpdate = cbHazardTracker_.recordRenderPass(
            closeWrites, std::span<const std::uint64_t>(closeReads.data(), closeReadCount),
            !activePassHints_.valid || activePassHints_.readsAllTextures,
            activePassHints_.hasVertexSampledTex, true, closeWriteSubMasks);
        closeSpec.hasStageTimestamp = true;
        closeSpec.stageTimestampBucket =
            activeFusedSubpassActive_ ? /*FusedSubpass=*/4u : /*RenderPass=*/1u;
        finalizeMetal4RenderPassClose(metal_direct::objcRawPtr(enc4), closeSpec);
      }
      activeMetal4RenderEncoder_.reset();
    }
    if (countersEnabled_) perf::countRenderPassEnd(reason);
    if (presentWork_ && reason == perf::EncoderSplitReason::Final) ++presentWork_->finalCloses;
  }
  resetPerPassEncoderBindings();
  activePassHints_ = {};
  activeWriteTextures_ = {};
  activeHazardWrites_ = {};
  activeHazardWriteSubMasks_.fill(CbHazardTracker::kAllSubresourcesMask);
  activeFusedHazardWrites_ = {};
  activeFusedHazardWriteSubMasks_.fill(CbHazardTracker::kAllSubresourcesMask);
  activeFusedHazardWriteCount_ = 0u;
  activeHazardDsReadId_ = 0u;
  passDeferredTexHazardMask_ = 0u;
  activeColorFormats_ = {};
  activePhysicalColorFormats_ = {};
  activeFusedSubpassActive_ = false;
  activeSubpassFusedTileSamplers_.fill(0xffu);
  activeSubpassFusedTileLogicalSlots_.fill(0xffu);
  activeSubpassFusedTileFormats_ = {};
  activeSubpassFusedSamplerMask_ = 0u;
  activeDepthFormat_ = activeStencilFormat_ = metal_base::PixelFormat::Invalid;
  activeWidth_ = activeHeight_ = 0;
  activeSampleCount_ = 1;
  activeRts_ = {};
  activeDs_ = {};
  activePassHasVisibilityBuffer_ = false;
  activePassVisibilityCounting_ = false;
  activePassMeshArgTableBound_ = false;
  activePassVisibilityBufferHandle_ = kNullObjHandle;
  deferredOcclusionScope_.reset();
  activeColorStorePendingMask_ = 0u;
  activeColorDiscardMask_ = 0u;
  activeColorResolveMask_ = 0u;
  activeDepthStorePending_ = false;
  activeStencilStorePending_ = false;
  activeDepthEagerDiscard_ = false;
  activeStencilEagerDiscard_ = false;
  activeStencilUndefinedAtOpen_ = false;
  activePassWroteStencil_ = false;
  activeUnwrittenStencilElided_ = false;
  activeColorAttachmentMask_ = 0u;
  activeColorIsSrgb_ = false;
  activeColorHasMixedSrgb_ = false;
  renderPassOpen_ = false;
}

metal_base::MtlDepthStencilRef MetalDirectBackendOps::ensureClearDepthStencilState(
    bool writeDepth, bool writeStencil) {
  const std::size_t dssIdx = (writeDepth ? 1u : 0u) | (writeStencil ? 2u : 0u);
  auto& cachedDss = clearDepthStencilStates_[dssIdx];
  if (!cachedDss) {
    @autoreleasepool {
      auto dsDesc = metal_direct::adoptObjC([[MTLDepthStencilDescriptor alloc] init]);
      if (dsDesc) {
        dsDesc.get().depthCompareFunction = MTLCompareFunctionAlways;
        dsDesc.get().depthWriteEnabled = writeDepth;
        if (writeStencil) {
          auto stencilDesc = metal_direct::adoptObjC([[MTLStencilDescriptor alloc] init]);
          if (stencilDesc) {
            stencilDesc.get().stencilCompareFunction = MTLCompareFunctionAlways;
            stencilDesc.get().depthStencilPassOperation = MTLStencilOperationReplace;
            stencilDesc.get().writeMask = 0xffu;
            stencilDesc.get().readMask = 0xffu;
            dsDesc.get().frontFaceStencil = stencilDesc.get();
            dsDesc.get().backFaceStencil = stencilDesc.get();
          }
        } else {
          dsDesc.get().frontFaceStencil = nil;
          dsDesc.get().backFaceStencil = nil;
        }
        id<MTLDepthStencilState> dss = [metal_direct::mtlDevice(queue_.device())
            newDepthStencilStateWithDescriptor:dsDesc.get()];
        cachedDss = metal_direct::adoptNewRetained<metal_base::MtlDepthStencilHandle>(dss);
      }
    }
  }
  return cachedDss ? metal_base::MtlDepthStencilRef{cachedDss.handle}
                   : metal_base::MtlDepthStencilRef{};
}

metal_base::MtlRenderPipelineRef MetalDirectBackendOps::resolveInPassClearPipeline(
    const std::array<std::uint32_t, 4>& colorFormats, std::uint32_t sampleCount,
    std::uint8_t colorWriteMask, bool writeDepth, bool writeStencil) {
  for (const auto& e : inPassClearPsoCache_) {
    if (e.pso && e.colorFormats == colorFormats && e.sampleCount == sampleCount &&
        e.colorWriteMask == colorWriteMask && e.writeDepth == writeDepth &&
        e.writeStencil == writeStencil) {
      return metal_base::MtlRenderPipelineRef{e.pso.handle};
    }
  }
  auto device = metal_base::MtlDeviceHandle(queue_.device());
  auto& cache = queue_.pipelineCache();
  auto& archive = queue_.shaderArchive();
  auto pso = cache
                 .getOrBuildInPassClearPipeline(device, colorFormats, sampleCount, colorWriteMask,
                                                writeDepth, writeStencil, &archive.reference())
                 .get();
  if (!pso) return {};
  auto& slot = inPassClearPsoCache_[inPassClearPsoNextSlot_ & (inPassClearPsoCache_.size() - 1u)];
  ++inPassClearPsoNextSlot_;
  slot.colorFormats = colorFormats;
  slot.sampleCount = sampleCount;
  slot.colorWriteMask = colorWriteMask;
  slot.writeDepth = writeDepth;
  slot.writeStencil = writeStencil;
  slot.pso = std::move(pso);
  return metal_base::MtlRenderPipelineRef{slot.pso.handle};
}

bool MetalDirectBackendOps::resolveClearRectsCoverAttachment(
    const std::array<core::Handle, 4>& rts, core::Handle ds, std::uint32_t clearFlags,
    const D9CViewport& viewport, const D9CRect& scissor, bool scissorEnabled,
    std::span<const D9CRect> clearRects) const {
  if (clearRects.empty() || (clearFlags & 7u) == 0u) return false;
  const bool wantColor = (clearFlags & 1u) != 0u;
  const bool wantDs = (clearFlags & (2u | 4u)) != 0u;
  auto surfaceCovered = [&](const resources::SurfaceRecord& s) noexcept -> bool {
    if (s.desc.width == 0u || s.desc.height == 0u) return false;
    for (const auto& r : clearRects) {
      const auto clip = convert::generated::computeClearClipRect(
          viewport.x, viewport.y, std::int64_t(viewport.x) + viewport.width,
          std::int64_t(viewport.y) + viewport.height, true, r.left, r.top, r.right, r.bottom,
          scissorEnabled, scissor.left, scissor.top, scissor.right, scissor.bottom, s.desc.width,
          s.desc.height);
      if (clip && clip->x == 0u && clip->y == 0u && clip->width == s.desc.width &&
          clip->height == s.desc.height) {
        return true;
      }
    }
    return false;
  };
  bool inspectedAny = false;
  if (wantColor) {
    for (auto h : rts) {
      if (!h) continue;
      const auto* s = findCachedSurface(h.value);
      if (!s || !s->texture || s->desc.depthStencil) return false;
      inspectedAny = true;
      if (!surfaceCovered(*s)) return false;
    }
  }
  if (wantDs) {
    if (!ds) return false;
    const auto* s = findCachedSurface(ds.value);
    if (!s || !s->texture || !s->desc.depthStencil) return false;
    inspectedAny = true;
    if (!surfaceCovered(*s)) return false;
  }
  return inspectedAny;
}

InPassClearResult MetalDirectBackendOps::tryEmitInPassClear(DirectEncodeState& state,
                                                            const D9CCommandChunkWireClear& clear,
                                                            std::span<const D9CRect> clearRects,
                                                            bool scissorEnabled) {
  if (failed_) return InPassClearResult::Failed;
  const std::uint8_t reqAspects = static_cast<std::uint8_t>(clear.flags & 7u);
  const bool validAspects = (reqAspects != 0u) && ((clear.flags & ~7u) == 0u);
  const bool wantColor = (reqAspects & 1u) != 0u;
  const bool wantDepth = (reqAspects & 2u) != 0u;
  const bool wantStencil = (reqAspects & 4u) != 0u;
  bool colorOk = true;
  if (wantColor) {
    std::uint8_t wantColorMask = 0u;
    for (std::size_t i = 0u; i < state.renderTargets.size(); ++i) {
      const auto h = state.renderTargets[i];
      if (!h) continue;
      const auto* s = findCachedSurface(h.value);
      if (!s || !s->texture) {
        if (!s || s->desc.format != core::Format::NullRt) {
          colorOk = false;
          break;
        }
        continue;
      }
      if (s->desc.depthStencil || h != activeRts_[i]) {
        colorOk = false;
        break;
      }
      wantColorMask |= static_cast<std::uint8_t>(1u << i);
    }
    if (wantColorMask == 0u || wantColorMask != activeColorAttachmentMask_) {
      colorOk = false;
    }
  }
  const resources::SurfaceRecord* dsRec = (wantDepth || wantStencil) && state.depthStencil
                                              ? findCachedSurface(state.depthStencil.value)
                                              : nullptr;
  const bool dsExtentMatch =
      dsRec && dsRec->desc.width == activeWidth_ && dsRec->desc.height == activeHeight_ &&
      std::max(1u, core::sampleCount(dsRec->desc.multiSampleType)) == activeSampleCount_;
  const bool depthOk =
      !wantDepth ||
      (dsRec && dsRec->texture && dsRec->desc.depthStencil && state.depthStencil == activeDs_ &&
       activeDepthFormat_ != metal_base::PixelFormat::Invalid && dsExtentMatch &&
       convert::formatHasDepthAspect(dsRec->desc.format));
  const bool stencilOk =
      !wantStencil ||
      (dsRec && dsRec->texture && dsRec->desc.depthStencil && state.depthStencil == activeDs_ &&
       activeStencilFormat_ != metal_base::PixelFormat::Invalid && !activeUnwrittenStencilElided_ &&
       dsExtentMatch && convert::formatHasStencilAspect(dsRec->desc.format));
  const bool noReadOnlyDsConflict = !(wantDepth || wantStencil) || (activeHazardDsReadId_ == 0u);
  const bool noMixedSrgbConflict = !wantColor || !activeColorHasMixedSrgb_;
  const bool passOpenOk = renderPassOpen_ && static_cast<bool>(activeMetal4RenderEncoder_);
  if (!generated::canEmitInPassClearGuard(generated::InPassClearGuardInput{
          .tbdr = passLoweringMode_ == PassLoweringMode::Tbdr,
          .passOpen = passOpenOk,
          .fusedSubpassActive = activeFusedSubpassActive_,
          .hasActiveOcclusion = hasActiveOcclusionQuery() || activePassVisibilityCounting_,
          .validAspectMask = validAspects,
          .colorOk = colorOk,
          .depthOk = depthOk,
          .stencilOk = stencilOk,
          .noReadOnlyDsConflict = noReadOnlyDsConflict,
          .noMixedSrgbConflict = noMixedSrgbConflict,
      })) {
    return InPassClearResult::Declined;
  }
  const std::uint8_t actualClearedAspects = static_cast<std::uint8_t>(
      (wantColor ? 1u : 0u) | (wantDepth ? 2u : 0u) | (wantStencil ? 4u : 0u));
  const std::array<core::Handle, 4> clearRts =
      wantColor ? state.renderTargets : std::array<core::Handle, 4>{};
  const core::Handle clearDs = (wantDepth || wantStencil) ? state.depthStencil : core::Handle{};
  const auto facts = resolveAttachmentClearFacts(clearRts, clearDs, clear.flags, state.viewport,
                                                 state.scissorRect, scissorEnabled);
  const bool anyRectFull =
      !clearRects.empty() &&
      resolveClearRectsCoverAttachment(clearRts, clearDs, clear.flags, state.viewport,
                                       state.scissorRect, scissorEnabled, clearRects);
  const bool fullCov = generated::clearCoversFullAttachment(
      clear.rectCount, anyRectFull, facts.viewportCoversAttachment, facts.scissorEnabled,
      facts.scissorCoversAttachment);
  std::array<MTLScissorRect, 16> stackClips{};
  std::vector<MTLScissorRect> heapClips;
  std::size_t clipCount = 0u;
  auto pushClip = [&](const D9CRect* r) {
    const auto clip = convert::generated::computeClearClipRect(
        state.viewport.x, state.viewport.y, std::int64_t(state.viewport.x) + state.viewport.width,
        std::int64_t(state.viewport.y) + state.viewport.height, r != nullptr, r ? r->left : 0,
        r ? r->top : 0, r ? r->right : 0, r ? r->bottom : 0, scissorEnabled, state.scissorRect.left,
        state.scissorRect.top, state.scissorRect.right, state.scissorRect.bottom, activeWidth_,
        activeHeight_);
    if (!clip) return;
    const MTLScissorRect sr{clip->x, clip->y, clip->width, clip->height};
    if (clearRects.size() <= stackClips.size()) {
      stackClips[clipCount++] = sr;
    } else {
      heapClips.push_back(sr);
      ++clipCount;
    }
  };
  if (clearRects.empty()) {
    pushClip(nullptr);
  } else {
    if (clearRects.size() > stackClips.size()) heapClips.reserve(clearRects.size());
    for (const auto& r : clearRects) {
      pushClip(&r);
    }
  }
  if (clipCount == 0u) {
    if (loweringTrace_) {
      loweringTrace_->recordPartialClear(activeTraceOpId_, actualClearedAspects,
                                         wantColor ? clear.colorARGB : 0u,
                                         wantDepth ? std::bit_cast<std::uint32_t>(clear.z) : 0u,
                                         wantStencil ? (clear.stencil & 0xffu) : 0u, fullCov);
    }
    return InPassClearResult::Handled;
  }
  std::array<std::uint32_t, 4> colorFormats{};
  for (std::size_t i = 0u; i < 4u; ++i) {
    if ((activeColorAttachmentMask_ & (1u << i)) != 0u) {
      colorFormats[i] = static_cast<std::uint32_t>(activeColorFormats_[i]);
    }
  }
  const std::uint8_t cm = wantColor ? activeColorAttachmentMask_ : 0u;
  auto clearPso =
      resolveInPassClearPipeline(colorFormats, activeSampleCount_, cm, wantDepth, wantStencil);
  auto clearDss = ensureClearDepthStencilState(wantDepth, wantStencil);
  if (!clearPso || !clearDss) {
    (void)logDirectWireFailure(activeSeqId_);
    return InPassClearResult::Failed;
  }
  struct InPassClearParams {
    float color[4];
    float depth;
    float pad[3];
  };
  static_assert(sizeof(InPassClearParams) == 32u);
  const bool needParams = (cm != 0u || wantDepth);
  std::uint64_t paramsAddr = 0u;
  if (needParams) {
    metal_base::MtlBufferRef paramsBuf{};
    std::uint64_t paramsOff = 0u;
    std::byte* paramsPtr = nullptr;
    if (!reserveConstBump(sizeof(InPassClearParams), 16u, sizeof(InPassClearParams), paramsBuf,
                          paramsOff, paramsPtr) ||
        !paramsPtr) {
      (void)logDirectWireFailure(activeSeqId_);
      return InPassClearResult::Failed;
    }
    const auto color = clearColor(clear.colorARGB);
    InPassClearParams params{};
    if (wantColor && activeColorIsSrgb_) {
      params.color[0] = static_cast<float>(srgbChannelToLinear(color.r));
      params.color[1] = static_cast<float>(srgbChannelToLinear(color.g));
      params.color[2] = static_cast<float>(srgbChannelToLinear(color.b));
      params.color[3] = color.a;
    } else {
      params.color[0] = color.r;
      params.color[1] = color.g;
      params.color[2] = color.b;
      params.color[3] = color.a;
    }
    params.depth = std::isfinite(clear.z) ? std::clamp(clear.z, 0.0f, 1.0f) : 1.0f;
    std::memcpy(paramsPtr, &params, sizeof(params));
    paramsAddr = constRing_.gpuAddress + paramsOff;
  }
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4RenderCommandEncoder> enc4 =
          metal_direct::objcGet<id<MTL4RenderCommandEncoder>>(activeMetal4RenderEncoder_);
      const bool useAuxFsTable = needParams && (activeMetal4_.auxFsTable != nullptr);
      if (needParams) {
        id<MTL4ArgumentTable> fsTbl = metal_direct::objcCast<id<MTL4ArgumentTable>>(
            useAuxFsTable ? activeMetal4_.auxFsTable : activeMetal4_.fsTable);
        [fsTbl setAddress:paramsAddr atIndex:0];
        if (useAuxFsTable) {
          [enc4 setArgumentTable:fsTbl atStages:MTLRenderStageFragment];
        }
      }
      [enc4 setRenderPipelineState:metal_direct::mtlRenderPipeline(clearPso)];
      [enc4 setDepthStencilState:metal_direct::mtlDepthStencil(clearDss)];
      if (wantStencil) {
        [enc4 setStencilReferenceValue:static_cast<std::uint8_t>(clear.stencil & 0xffu)];
      }
      [enc4 setCullMode:MTLCullModeNone];
      [enc4 setTriangleFillMode:MTLTriangleFillModeFill];
      [enc4 setDepthBias:0.0f slopeScale:0.0f clamp:0.0f];
      [enc4 setDepthClipMode:MTLDepthClipModeClip];
      [enc4
          setViewport:MTLViewport{0.0, 0.0, double(activeWidth_), double(activeHeight_), 0.0, 1.0}];
      const MTLScissorRect* clips =
          clearRects.size() <= stackClips.size() ? stackClips.data() : heapClips.data();
      for (std::size_t k = 0u; k < clipCount; ++k) {
        [enc4 setScissorRect:clips[k]];
        [enc4 drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      }
      if (useAuxFsTable) {
        [enc4 setArgumentTable:metal_direct::objcCast<id<MTL4ArgumentTable>>(activeMetal4_.fsTable)
                      atStages:MTLRenderStageFragment];
      } else if (needParams) {
        bindingShadow_.invalidateAuxFsSlot0(false);
        hasBoundFfpPs_ = false;
        state.encoderDirty =
            state.encoderDirty | DirectDirtyMask::PsConstF | DirectDirtyMask::FfpPs;
      }
    }
    if (loweringTrace_) {
      loweringTrace_->recordPartialClear(activeTraceOpId_, actualClearedAspects,
                                         wantColor ? clear.colorARGB : 0u,
                                         wantDepth ? std::bit_cast<std::uint32_t>(clear.z) : 0u,
                                         wantStencil ? (clear.stencil & 0xffu) : 0u, fullCov);
    }
    bindingShadow_.lastBoundPsoHandle = 0;
    bindingShadow_.hasBoundRasterizer = false;
    bindingShadow_.hasBoundViewport = false;
    bindingShadow_.hasBoundScissor = false;
    bindingShadow_.hasBoundStencilRef = false;
    hasBoundDepthState_ = false;
    lastBoundNoStencilIdx_ = 0xffu;
    state.encoderDirty = state.encoderDirty | DirectDirtyMask::Pipeline |
                         DirectDirtyMask::DepthStencil | DirectDirtyMask::StencilRef |
                         DirectDirtyMask::CullRasterizer | DirectDirtyMask::Viewport |
                         DirectDirtyMask::Scissor;
    if (wantStencil) {
      activePassWroteStencil_ = true;
    }
    activeCbHasEncodedWork_ = true;
    return InPassClearResult::Handled;
  }
  return InPassClearResult::Declined;
}

bool MetalDirectBackendOps::emitImmediateClear(const D9CCommandChunkWireClear& clear,
                                               std::span<const D9CRect> clearRects,
                                               const std::array<core::Handle, 4>& rts,
                                               core::Handle ds, const D9CViewport& viewport,
                                               const D9CRect& scissor, bool scissorEnabled) {
  if (failed_ || clearRects.size() != clear.rectCount) return logDirectWireFailure(activeSeqId_);
  closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::ClearBarrier);
  closeComputeEncoder();
  // D3D9 Clear honors D3DRS_SCISSORTESTENABLE alongside viewport and pRects
  // (Wine visual.c:1323-1375, R-VERIF-38.2).
  const std::array<core::Handle, 4> clearRts =
      (clear.flags & 1u) == 0u ? std::array<core::Handle, 4>{} : rts;
  const core::Handle clearDs = (clear.flags & (2u | 4u)) == 0u ? core::Handle{} : ds;
  auto facts = resolveAttachmentClearFacts(clearRts, clearDs, clear.flags, viewport, scissor,
                                           scissorEnabled);
  const bool anyRectFull = !clearRects.empty() && resolveClearRectsCoverAttachment(
                                                      clearRts, clearDs, clear.flags, viewport,
                                                      scissor, scissorEnabled, clearRects);
  facts.rectCount = clear.rectCount;
  facts.anyRectCoversFull = anyRectFull;
  if ((clearRects.empty() || anyRectFull) && canCoalescePendingClear(facts)) {
    PendingClearState pending{};
    pending.aspects = static_cast<std::uint8_t>(clear.flags & 7u);
    pending.colorARGB = clear.colorARGB;
    pending.z = clear.z;
    pending.stencil = clear.stencil;
    pending.colorClearOpId = (clear.flags & 1u) != 0u ? activeTraceOpId_ : 0u;
    pending.depthClearOpId = (clear.flags & 2u) != 0u ? activeTraceOpId_ : 0u;
    pending.stencilClearOpId = (clear.flags & 4u) != 0u ? activeTraceOpId_ : 0u;
    pending.renderTargets = clearRts;
    pending.depthStencil = clearDs;
    ActivePassWriteTextures writes{};
    PassDagHints clearHints{};
    clearHints.valid = true;
    clearHints.colorWrittenMask = (pending.aspects & 1u) != 0u ? 0xfu : 0u;
    clearHints.passUsesDepth = (pending.aspects & 2u) != 0u;
    clearHints.passUsesStencil = (pending.aspects & 4u) != 0u;
    clearHints.passWritesDepth = clearHints.passUsesDepth;
    clearHints.passWritesStencil = clearHints.passUsesStencil;
    clearHints.readsAllTextures = false;
    clearHints.sampledTexCount = 0u;
    OpenedPassAttachments ignored{};
    if (!openRenderPassWithHints(clearRts, clearDs, &pending, writes, clearHints, ignored))
      return logDirectWireFailure(activeSeqId_);
    closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::ClearBarrier);
    return true;
  }
  // Legacy clipped-clear strategy: one exact-format/sample-count pass per
  // attachment, Load/Store and a fullscreen triangle clipped per rectangle.
  // Unlike the void legacy helper, every pipeline/encoder failure propagates.
  if (!ensureActiveCommandBuffer()) return logDirectWireFailure(activeSeqId_);
  closeComputeEncoder();
  const auto color = clearColor(clear.colorARGB);
  auto device = metal_base::MtlDeviceHandle(queue_.device());
  auto& cache = queue_.pipelineCache();
  auto& archive = queue_.shaderArchive();
  auto drawRects = [&](auto encoder, const resources::SurfaceRecord& s) {
    auto drawRect = [&](const D9CRect* r) {
      // D3D9 Clear honors D3DRS_SCISSORTESTENABLE alongside viewport and pRects (R-VERIF-38.2).
      const auto clip = convert::generated::computeClearClipRect(
          viewport.x, viewport.y, std::int64_t(viewport.x) + viewport.width,
          std::int64_t(viewport.y) + viewport.height, r != nullptr, r ? r->left : 0, r ? r->top : 0,
          r ? r->right : 0, r ? r->bottom : 0, scissorEnabled, scissor.left, scissor.top,
          scissor.right, scissor.bottom, s.desc.width, s.desc.height);
      if (!clip) return;
      [encoder setScissorRect:MTLScissorRect{clip->x, clip->y, clip->width, clip->height}];
      [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    };
    [encoder setViewport:MTLViewport{0, 0, double(s.desc.width), double(s.desc.height), 0, 1}];
    if (clearRects.empty())
      drawRect(nullptr);
    else
      for (const auto& r : clearRects)
        drawRect(&r);
  };
  auto& pool = queue_.pool();
  if ((clear.flags & 1u) != 0u && (clear.flags & (2u | 4u)) != 0u && ds) {
    const auto* dsRec = findCachedSurface(ds.value);
    if (dsRec && dsRec->texture && dsRec->desc.depthStencil) {
      const bool hasDepth = convert::formatHasDepthAspect(dsRec->desc.format);
      const bool hasStencil = convert::formatHasStencilAspect(dsRec->desc.format);
      const bool writeDepth = hasDepth && (clear.flags & 2u);
      const bool writeStencil = hasStencil && (clear.flags & 4u);
      if (writeDepth || writeStencil) {
        const std::uint32_t dsW = dsRec->desc.width;
        const std::uint32_t dsH = dsRec->desc.height;
        const std::uint32_t dsS = std::max(1u, core::sampleCount(dsRec->desc.multiSampleType));
        bool canCombine = true;
        std::uint8_t cm = 0u;
        for (std::size_t i = 0u; i < rts.size(); ++i) {
          if (!rts[i]) continue;
          const auto* rtRec = findCachedSurface(rts[i].value);
          if (!rtRec || !rtRec->texture || rtRec->desc.depthStencil) {
            canCombine = false;
            break;
          }
          if (rtRec->desc.width != dsW || rtRec->desc.height != dsH ||
              std::max(1u, core::sampleCount(rtRec->desc.multiSampleType)) != dsS) {
            canCombine = false;
            break;
          }
          cm |= static_cast<std::uint8_t>(1u << i);
        }
        if (canCombine && cm != 0u) {
          for (std::size_t i = 0u; i < rts.size(); ++i) {
            if ((cm & (1u << i)) == 0u) continue;
            const auto* rtRec = findCachedSurface(rts[i].value);
            if (rtRec && rtRec->isMemoryless && !promoteMemorylessSurfaceChecked(rts[i])) {
              return false;
            }
          }
          if (dsRec->isMemoryless && !promoteMemorylessSurfaceChecked(ds)) {
            return false;
          }
          dsRec = findCachedSurface(ds.value);
          if (!dsRec || !dsRec->texture) return logDirectWireFailure(activeSeqId_);
          std::array<std::uint32_t, 4> colorFormats{};
          std::array<const resources::SurfaceRecord*, 4> rtRecs{};
          for (std::size_t i = 0u; i < rts.size(); ++i) {
            if ((cm & (1u << i)) == 0u) continue;
            rtRecs[i] = findCachedSurface(rts[i].value);
            if (!rtRecs[i] || !rtRecs[i]->texture) return logDirectWireFailure(activeSeqId_);
            colorFormats[i] = static_cast<std::uint32_t>(
                [metal_direct::mtlTexture(rtRecs[i]->texture) pixelFormat]);
          }
          auto clearPso =
              resolveInPassClearPipeline(colorFormats, dsS, cm, writeDepth, writeStencil);
          auto clearDss = ensureClearDepthStencilState(writeDepth, writeStencil);
          if (!clearPso || !clearDss) return logDirectWireFailure(activeSeqId_);
          struct CombinedClearParams {
            float color[4];
            float depth;
            float pad[3];
          };
          static_assert(sizeof(CombinedClearParams) == 32u);
          metal_base::MtlBufferRef paramsBuf{};
          std::uint64_t paramsOff = 0u;
          std::byte* paramsPtr = nullptr;
          if (!reserveConstBump(sizeof(CombinedClearParams), 16u, sizeof(CombinedClearParams),
                                paramsBuf, paramsOff, paramsPtr) ||
              !paramsPtr) {
            return logDirectWireFailure(activeSeqId_);
          }
          CombinedClearParams params{};
          params.color[0] = color.r;
          params.color[1] = color.g;
          params.color[2] = color.b;
          params.color[3] = color.a;
          params.depth = std::isfinite(clear.z) ? std::clamp(clear.z, 0.0f, 1.0f) : 1.0f;
          std::memcpy(paramsPtr, &params, sizeof(params));
          const std::uint64_t paramsAddr = constRing_.gpuAddress + paramsOff;
          bool combinedOk = false;
          if (@available(macOS 26.0, *)) {
            @autoreleasepool {
              MTL4RenderPassDescriptor* desc4 =
                  metal_direct::objcCast<MTL4RenderPassDescriptor*>(acquireFreshAuxPassDesc4());
              if (desc4) {
                std::array<std::uint64_t, 5> writeIds{};
                std::array<std::uint64_t, 5> writeSubMasks{};
                std::size_t writeCount = 0u;
                Metal4PassOpenSpec openSpec{};
                openSpec.clearUnboundColorSlots = false;
                openSpec.renderTargetWidth = dsW;
                openSpec.renderTargetHeight = dsH;
                for (std::size_t i = 0u; i < 4u; ++i) {
                  if ((cm & (1u << i)) == 0u) continue;
                  const auto* rtRec = rtRecs[i];
                  const std::uint64_t ownId = resolveOwningTextureId(rts[i]);
                  const std::uint64_t subMask = resolveSubresourceMask(rts[i]);
                  const MTLStoreAction storeAct = static_cast<MTLStoreAction>(
                      encoders::clearColorStoreAction(bool(rtRec->resolveTexture)));
                  const std::uint8_t p = openSpec.colorCount++;
                  openSpec.initialLogToPhys[i] = p;
                  openSpec.colors[p] = Metal4ColorAttachSpec{
                      .tex = metal_direct::objcRawPtr(metal_direct::mtlTexture(rtRec->texture)),
                      .resolveTex =
                          rtRec->resolveTexture
                              ? metal_direct::objcRawPtr(metal_direct::mtlTexture(
                                    metal_base::MtlTextureRef{rtRec->resolveTexture.handle}))
                              : nullptr,
                      .owningId = ownId,
                      .subMask = resolveSurfaceSubresourceMask(rts[i]),
                      .loadAction = MTLLoadActionLoad,
                      .storeAction = static_cast<std::uint32_t>(storeAct),
                      .logicalSlot = static_cast<std::uint8_t>(i),
                      .descIndex = static_cast<std::uint8_t>(i),
                      .isMemoryless = false,
                      .pixelFormat = colorFormats[i],
                  };
                  writeIds[writeCount] = ownId;
                  writeSubMasks[writeCount] = subMask;
                  ++writeCount;
                }
                const bool stencilUnwrittenSkip = hasStencil && !writeStencil &&
                                                  passLoweringMode_ == PassLoweringMode::Tbdr &&
                                                  ((dsRec->undefinedAspectMask & 4u) != 0u);
                if (stencilUnwrittenSkip && countersEnabled_) {
                  perf::countRenderPassUnwrittenStencilElided();
                }
                const std::uint64_t dsWriteId = resolveOwningTextureId(ds);
                const std::uint64_t dsWriteSubMask = resolveSubresourceMask(ds);
                openSpec.hasDs = true;
                openSpec.ds = Metal4DsAttachSpec{
                    .tex = metal_direct::objcRawPtr(metal_direct::mtlTexture(dsRec->texture)),
                    .owningId = dsWriteId,
                    .subMask = resolveSurfaceSubresourceMask(ds),
                    .hasDepth = hasDepth,
                    .dLoadAction = MTLLoadActionLoad,
                    .dStoreAction = MTLStoreActionStore,
                    .hasStencil = hasStencil,
                    .sLoadAction = static_cast<std::uint32_t>(
                        stencilUnwrittenSkip ? MTLLoadActionDontCare : MTLLoadActionLoad),
                    .sStoreAction = static_cast<std::uint32_t>(
                        stencilUnwrittenSkip ? MTLStoreActionDontCare : MTLStoreActionStore),
                    .isMemoryless = false,
                };
                writeIds[writeCount] = dsWriteId;
                writeSubMasks[writeCount] = dsWriteSubMask;
                ++writeCount;
                openSpec.barrierPlan = cbHazardTracker_.planRenderPass(
                    std::span<const std::uint64_t>(writeIds.data(), writeCount), {}, false, false,
                    std::span<const std::uint64_t>(writeSubMasks.data(), writeCount));
                id<MTL4RenderCommandEncoder> encoder =
                    metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(
                        beginMetal4RenderPassFromSpec(metal_direct::objcRawPtr(desc4), openSpec));
                if (encoder) {
                  const std::uint8_t combinedAspects = static_cast<std::uint8_t>(
                      1u | (writeDepth ? 2u : 0u) | (writeStencil ? 4u : 0u));
                  if (loweringTrace_) {
                    loweringTrace_->recordPartialClear(
                        activeTraceOpId_, combinedAspects, clear.colorARGB,
                        writeDepth ? std::bit_cast<std::uint32_t>(clear.z) : 0u,
                        writeStencil ? (clear.stencil & 0xffu) : 0u, false);
                  }
                  id<MTL4ArgumentTable> fsTable = metal_direct::objcCast<id<MTL4ArgumentTable>>(
                      activeMetal4_.auxFsTable ? activeMetal4_.auxFsTable : activeMetal4_.fsTable);
                  [encoder setArgumentTable:fsTable atStages:MTLRenderStageFragment];
                  [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(clearPso)];
                  [encoder setDepthStencilState:metal_direct::mtlDepthStencil(clearDss)];
                  if (writeStencil) {
                    [encoder
                        setStencilReferenceValue:static_cast<std::uint8_t>(clear.stencil & 0xffu)];
                  }
                  [fsTable setAddress:paramsAddr atIndex:0];
                  if (!activeMetal4_.auxFsTable) bindingShadow_.invalidateAuxFsSlot0(false);
                  drawRects(encoder, *dsRec);
                  Metal4PassCloseSpec closeSpec{};
                  closeSpec.colorCount = openSpec.colorCount;
                  for (std::uint8_t p = 0u; p < openSpec.colorCount; ++p) {
                    closeSpec.colorDescIndices[p] = openSpec.colors[p].descIndex;
                    closeSpec.colorStoreActions[p] = openSpec.colors[p].storeAction;
                  }
                  closeSpec.hasDepth = hasDepth;
                  closeSpec.depthStoreAction = MTLStoreActionStore;
                  closeSpec.hasStencil = hasStencil;
                  closeSpec.stencilStoreAction =
                      stencilUnwrittenSkip ? MTLStoreActionDontCare : MTLStoreActionStore;
                  closeSpec.fenceUpdate = cbHazardTracker_.recordRenderPass(
                      std::span<const std::uint64_t>(writeIds.data(), writeCount), {}, false, false,
                      true, std::span<const std::uint64_t>(writeSubMasks.data(), writeCount));
                  finalizeMetal4RenderPassClose(metal_direct::objcRawPtr(encoder), closeSpec);
                  for (std::size_t i = 0u; i < 4u; ++i) {
                    if ((cm & (1u << i)) != 0u) {
                      pool.updateSurfaceUndefinedAspectMask(rts[i], 1u, 0u);
                    }
                  }
                  pool.updateSurfaceUndefinedAspectMask(
                      ds,
                      static_cast<std::uint8_t>((writeDepth ? 2u : 0u) | (writeStencil ? 4u : 0u)),
                      0u);
                  activeCbHasEncodedWork_ = true;
                  combinedOk = true;
                }
              }
            }
          }
          if (!combinedOk) return logDirectWireFailure(activeSeqId_);
          return true;
        }
      }
    }
  }
  if (clear.flags & 1u) {
    for (auto h : rts) {
      const auto* s = findCachedSurface(h.value);
      if (!s || !s->texture) continue;
      if (s->isMemoryless) {
        if (!promoteMemorylessSurfaceChecked(h)) {
          return false;
        }
        s = findCachedSurface(h.value);
        if (!s || !s->texture) continue;
      }
      const auto samples = std::max(1u, core::sampleCount(s->desc.multiSampleType));
      id<MTLTexture> mtlTex = metal_direct::mtlTexture(s->texture);
      auto pipeline =
          cache
              .getOrBuildFillPipeline(device, static_cast<std::uint32_t>([mtlTex pixelFormat]),
                                      &archive.reference(), samples)
              .get();
      if (!pipeline) return logDirectWireFailure(activeSeqId_);
      bool ok = false;
      if (@available(macOS 26.0, *)) {
        @autoreleasepool {
          metal_base::MtlBufferRef rgbaBuf{};
          std::uint64_t rgbaOff = 0u;
          std::byte* rgbaPtr = nullptr;
          const float rgba[4] = {color.r, color.g, color.b, color.a};
          if (!reserveConstBump(sizeof(rgba), 16u, sizeof(rgba), rgbaBuf, rgbaOff, rgbaPtr) ||
              !rgbaPtr) {
            return logDirectWireFailure(activeSeqId_);
          }
          std::memcpy(rgbaPtr, rgba, sizeof(rgba));
          const std::uint64_t rgbaAddr = constRing_.gpuAddress + rgbaOff;
          MTL4RenderPassDescriptor* desc4 =
              metal_direct::objcCast<MTL4RenderPassDescriptor*>(acquireFreshAuxPassDesc4());
          if (desc4) {
            const std::uint64_t clearWriteId = resolveOwningTextureId(h);
            const std::uint64_t clearWriteSubMask = resolveSubresourceMask(h);
            const MTLStoreAction clearStoreAction = static_cast<MTLStoreAction>(
                encoders::clearColorStoreAction(bool(s->resolveTexture)));
            Metal4PassOpenSpec openSpec{};
            openSpec.colorCount = 1u;
            openSpec.clearUnboundColorSlots = false;
            openSpec.initialLogToPhys[0] = 0u;
            openSpec.colors[0] = Metal4ColorAttachSpec{
                .tex = metal_direct::objcRawPtr(mtlTex),
                .resolveTex = s->resolveTexture
                                  ? metal_direct::objcRawPtr(metal_direct::mtlTexture(
                                        metal_base::MtlTextureRef{s->resolveTexture.handle}))
                                  : nullptr,
                .owningId = clearWriteId,
                .subMask = resolveSurfaceSubresourceMask(h),
                .loadAction = MTLLoadActionLoad,
                .storeAction = static_cast<std::uint32_t>(clearStoreAction),
                .logicalSlot = 0u,
                .isMemoryless = false,
            };
            openSpec.barrierPlan = cbHazardTracker_.planRenderPass(
                std::span<const std::uint64_t>(&clearWriteId, 1u), {}, false, false,
                std::span<const std::uint64_t>(&clearWriteSubMask, 1u));
            id<MTL4RenderCommandEncoder> encoder =
                metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(
                    beginMetal4RenderPassFromSpec(metal_direct::objcRawPtr(desc4), openSpec));
            if (encoder) {
              if (loweringTrace_) {
                loweringTrace_->recordPartialClear(activeTraceOpId_, 1u, clear.colorARGB, 0u, 0u);
              }
              id<MTL4ArgumentTable> fsTable = metal_direct::objcCast<id<MTL4ArgumentTable>>(
                  activeMetal4_.auxFsTable ? activeMetal4_.auxFsTable : activeMetal4_.fsTable);
              [encoder setArgumentTable:fsTable atStages:MTLRenderStageFragment];
              [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
              [fsTable setAddress:rgbaAddr atIndex:0];
              if (!activeMetal4_.auxFsTable) bindingShadow_.invalidateAuxFsSlot0(false);
              drawRects(encoder, *s);
              Metal4PassCloseSpec closeSpec{};
              closeSpec.colorCount = 1u;
              closeSpec.colorStoreActions[0] = static_cast<std::uint32_t>(clearStoreAction);
              closeSpec.fenceUpdate = cbHazardTracker_.recordRenderPass(
                  std::span<const std::uint64_t>(&clearWriteId, 1u), {}, false, false, true,
                  std::span<const std::uint64_t>(&clearWriteSubMask, 1u));
              finalizeMetal4RenderPassClose(metal_direct::objcRawPtr(encoder), closeSpec);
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
    if (!promoteMemorylessSurfaceChecked(ds)) {
      return false;
    }
    s = findCachedSurface(ds.value);
    if (!s || !s->texture) return logDirectWireFailure(activeSeqId_);
  }
  id<MTLTexture> dsTex = metal_direct::mtlTexture(s->texture);
  const metal_base::PixelFormat dsFmt = static_cast<metal_base::PixelFormat>([dsTex pixelFormat]);
  auto pipeline = cache
                      .getOrBuildDepthStencilClearPipeline(
                          device, hasDepth ? std::to_underlying(dsFmt) : 0u,
                          hasStencil ? std::to_underlying(dsFmt) : 0u,
                          std::max(1u, core::sampleCount(s->desc.multiSampleType)), writeDepth,
                          writeStencil, &archive.reference())
                      .get();
  if (!pipeline) return logDirectWireFailure(activeSeqId_);
  auto clearDss = ensureClearDepthStencilState(writeDepth, writeStencil);
  if (!clearDss) return logDirectWireFailure(activeSeqId_);
  bool dsOk = false;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      std::uint64_t depthAddr = 0u;
      if (writeDepth) {
        metal_base::MtlBufferRef depthBuf{};
        std::uint64_t depthOff = 0u;
        std::byte* depthPtr = nullptr;
        if (!reserveConstBump(16u, 16u, 16u, depthBuf, depthOff, depthPtr) || !depthPtr) {
          return logDirectWireFailure(activeSeqId_);
        }
        const float depthVal = std::isfinite(clear.z) ? std::clamp(clear.z, 0.0f, 1.0f) : 1.0f;
        std::memcpy(depthPtr, &depthVal, sizeof(depthVal));
        depthAddr = constRing_.gpuAddress + depthOff;
      }
      MTL4RenderPassDescriptor* desc4 =
          metal_direct::objcCast<MTL4RenderPassDescriptor*>(acquireFreshAuxPassDesc4());
      if (desc4) {
        const std::uint64_t dsWriteId = resolveOwningTextureId(ds);
        const std::uint64_t dsWriteSubMask = resolveSubresourceMask(ds);
        const bool stencilUnwrittenSkip = hasStencil && !writeStencil &&
                                          passLoweringMode_ == PassLoweringMode::Tbdr &&
                                          ((s->undefinedAspectMask & 4u) != 0u);
        if (stencilUnwrittenSkip && countersEnabled_) {
          perf::countRenderPassUnwrittenStencilElided();
        }
        Metal4PassOpenSpec openSpec{};
        openSpec.clearUnboundColorSlots = false;
        openSpec.hasDs = true;
        openSpec.ds = Metal4DsAttachSpec{
            .tex = metal_direct::objcRawPtr(dsTex),
            .owningId = dsWriteId,
            .subMask = resolveSurfaceSubresourceMask(ds),
            .hasDepth = hasDepth,
            .dLoadAction = MTLLoadActionLoad,
            .dStoreAction = MTLStoreActionStore,
            .hasStencil = hasStencil,
            .sLoadAction = static_cast<std::uint32_t>(stencilUnwrittenSkip ? MTLLoadActionDontCare
                                                                           : MTLLoadActionLoad),
            .sStoreAction = static_cast<std::uint32_t>(stencilUnwrittenSkip ? MTLStoreActionDontCare
                                                                            : MTLStoreActionStore),
            .isMemoryless = false,
        };
        openSpec.barrierPlan = cbHazardTracker_.planRenderPass(
            std::span<const std::uint64_t>(&dsWriteId, 1u), {}, false, false,
            std::span<const std::uint64_t>(&dsWriteSubMask, 1u));
        id<MTL4RenderCommandEncoder> encoder = metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(
            beginMetal4RenderPassFromSpec(metal_direct::objcRawPtr(desc4), openSpec));
        if (encoder) {
          if (loweringTrace_) {
            loweringTrace_->recordPartialClear(
                activeTraceOpId_,
                static_cast<std::uint8_t>((writeDepth ? 2u : 0u) | (writeStencil ? 4u : 0u)), 0u,
                std::bit_cast<std::uint32_t>(clear.z), clear.stencil & 0xffu);
          }
          id<MTL4ArgumentTable> fsTable = metal_direct::objcCast<id<MTL4ArgumentTable>>(
              activeMetal4_.auxFsTable ? activeMetal4_.auxFsTable : activeMetal4_.fsTable);
          [encoder setArgumentTable:fsTable atStages:MTLRenderStageFragment];
          [encoder setRenderPipelineState:metal_direct::mtlRenderPipeline(pipeline)];
          [encoder setDepthStencilState:metal_direct::mtlDepthStencil(clearDss)];
          [encoder setStencilReferenceValue:static_cast<std::uint8_t>(clear.stencil & 0xffu)];
          if (writeDepth) {
            [fsTable setAddress:depthAddr atIndex:0];
            if (!activeMetal4_.auxFsTable) bindingShadow_.invalidateAuxFsSlot0(false);
          }
          drawRects(encoder, *s);
          Metal4PassCloseSpec closeSpec{};
          closeSpec.hasDepth = hasDepth;
          closeSpec.depthStoreAction = MTLStoreActionStore;
          closeSpec.hasStencil = hasStencil;
          closeSpec.stencilStoreAction =
              stencilUnwrittenSkip ? MTLStoreActionDontCare : MTLStoreActionStore;
          closeSpec.fenceUpdate = cbHazardTracker_.recordRenderPass(
              std::span<const std::uint64_t>(&dsWriteId, 1u), {}, false, false, true,
              std::span<const std::uint64_t>(&dsWriteSubMask, 1u));
          finalizeMetal4RenderPassClose(metal_direct::objcRawPtr(encoder), closeSpec);
          pool.updateSurfaceUndefinedAspectMask(
              ds, static_cast<std::uint8_t>((writeDepth ? 2u : 0u) | (writeStencil ? 4u : 0u)), 0u);
          activeCbHasEncodedWork_ = true;
          dsOk = true;
        }
      }
    }
  }
  if (!dsOk) return logDirectWireFailure(activeSeqId_);
  return true;
}

void MetalDirectBackendOps::noteSubpassFusionDiag(SubpassFusionDiagReason reason,
                                                  std::uint64_t delta) noexcept {
  if (countersEnabled_) perf::countSubpassFusionDiag(reason, delta);
}

bool MetalDirectBackendOps::resolveSubpassSurfaceMeta(core::Handle surface,
                                                      SubpassSurfaceMeta& out) const {
  out = {};
  if (!surface || passLoweringMode_ != PassLoweringMode::Tbdr) return false;
  const auto* s = findCachedSurface(surface.value);
  if (!s || !s->texture || s->desc.depthStencil || s->resolveTexture) return false;
  const auto sc = std::max(1u, core::sampleCount(s->desc.multiSampleType));
  if (sc != 1u) return false;
  if (resolveSurfaceSubresourceMask(surface) != 0u) return false;
  out.handle = surface.value;
  out.owningTex = resolveOwningTextureId(surface);
  out.width = s->desc.width;
  out.height = s->desc.height;
  out.sampleCount = static_cast<std::uint8_t>(sc);
  return out.owningTex != 0u && out.width > 0u && out.height > 0u;
}

bool MetalDirectBackendOps::openFusedSubpassRenderPass(
    const MultiSubpassFusionPlan& plan,
    const std::array<std::optional<PendingClearState>, kMaxFusedSubpasses>& stageClears,
    core::Handle sharedDs, const PassDagHints& mergedHints, ActivePassWriteTextures& writesOut,
    bool& outStencilAttached, bool* outDepthAttached) {
  writesOut = {};
  outStencilAttached = false;
  if (outDepthAttached) *outDepthAttached = false;
  if (failed_ || renderPassOpen_ || passLoweringMode_ != PassLoweringMode::Tbdr || !plan.eligible ||
      plan.physicalColorCount == 0u || plan.physicalColorCount > kMaxPhysicalColorAttachments ||
      plan.stageCount < 2u || plan.stageCount > kMaxFusedSubpasses) {
    return false;
  }
  closeComputeEncoder();

  struct PendingPhysColor {
    core::Handle rtHandle{};
    std::uint64_t owningId = 0u;
    id<MTLTexture> tex = nil;
    metal_base::PixelFormat format = metal_base::PixelFormat::Invalid;
    MTLLoadAction loadAction = MTLLoadActionLoad;
    MTLStoreAction storeAction = MTLStoreActionStore;
    bool clearing = false;
    std::uint32_t clearColorARGB = 0u;
    std::uint64_t clearOpId = 0u;
    bool isMemoryless = false;
  };
  std::array<PendingPhysColor, kMaxPhysicalColorAttachments> physAttach{};
  std::uint32_t width = 0u, height = 0u;
  auto& pool = queue_.pool();

  for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
    const core::Handle rtH{plan.physicalRtHandles[p]};
    const auto* s = findCachedSurface(rtH.value);
    if (!s || !s->texture || s->desc.depthStencil || s->resolveTexture) {
      return false;
    }
    const auto sc = std::max(1u, core::sampleCount(s->desc.multiSampleType));
    if (sc != 1u) return false;
    if (p == 0u) {
      width = s->desc.width;
      height = s->desc.height;
    } else if (s->desc.width != width || s->desc.height != height) {
      return false;
    }

    // Find the first subpass that writes physical slot `p` to check for an eligible clear.
    bool clearing = false;
    std::uint32_t clearARGB = 0u;
    std::uint64_t clearOpId = 0u;
    for (std::uint8_t sp = 0u; sp < plan.stageCount; ++sp) {
      bool writtenHere = false;
      for (std::uint8_t l = 0u; l < 4u; ++l) {
        if (plan.logicalToPhysical[sp][l] == p) {
          writtenHere = true;
          if (stageClears[sp].has_value() && (stageClears[sp]->aspects & 1u) != 0u &&
              stageClears[sp]->renderTargets[l] == rtH) {
            clearing = true;
            clearARGB = stageClears[sp]->colorARGB;
            clearOpId = stageClears[sp]->colorClearOpId;
          }
          break;
        }
      }
      if (writtenHere) break;
    }

    const bool elided =
        ((plan.elidedStorePhysicalMask & static_cast<std::uint8_t>(1u << p)) != 0u) ||
        !plan.physicalLiveAfterChain[p];
    const bool fullscreenOverwrite =
        ((mergedHints.colorLoadDontCareMask & static_cast<std::uint8_t>(1u << p)) != 0u);
    const std::uint32_t loadOrd = generated::tbdrResolveColorLoadActionOrd(
        clearing, true, (s->undefinedAspectMask & 1u) != 0u, fullscreenOverwrite, false);
    const MTLLoadAction loadAction = mtlLoadFromOrd(loadOrd);
    if (countersEnabled_ && loadAction == MTLLoadActionDontCare) {
      perf::countRenderPassLoadActionColorDontCare(fullscreenOverwrite);
    }
    const std::uint32_t storeOrd = generated::tbdrResolveColorStoreActionOrd(false, false, elided);
    const MTLStoreAction storeAction = mtlStoreFromOrd(storeOrd);
    const bool needPrivate = generated::tbdrAttachmentNeedsPrivateBacking(loadOrd, storeOrd, false);
    if (s->isMemoryless && needPrivate) {
      if (!promoteMemorylessSurfaceChecked(rtH)) {
        return false;
      }
      s = findCachedSurface(rtH.value);
      if (!s || !s->texture) return logDirectWireFailure(activeSeqId_);
    }

    id<MTLTexture> mtlTex = metal_direct::mtlTexture(s->texture);
    physAttach[p].rtHandle = rtH;
    physAttach[p].owningId = resolveOwningTextureId(rtH);
    physAttach[p].tex = mtlTex;
    physAttach[p].format = static_cast<metal_base::PixelFormat>([mtlTex pixelFormat]);
    physAttach[p].loadAction = loadAction;
    physAttach[p].storeAction = storeAction;
    physAttach[p].clearing = clearing;
    physAttach[p].clearColorARGB = clearARGB;
    physAttach[p].clearOpId = clearOpId;
    physAttach[p].isMemoryless = s->isMemoryless;
  }

  // Optional shared depth-stencil attachment (identical across fused subpasses or only used by one).
  id<MTLTexture> dsMtlTex = nil;
  metal_base::PixelFormat depthFormat = metal_base::PixelFormat::Invalid,
                          stencilFormat = metal_base::PixelFormat::Invalid;
  bool dsHasDepth = false, dsHasStencil = false;
  bool dsClearDepth = false, dsClearStencil = false;
  bool depthEagerDiscard = false, stencilEagerDiscard = false;
  bool stencilUndefinedAtOpen = false;
  MTLLoadAction depthLoad = MTLLoadActionLoad, stencilLoad = MTLLoadActionLoad;
  MTLStoreAction depthStore = MTLStoreActionStore, stencilStore = MTLStoreActionStore;
  double dsClearDepthVal = 1.0;
  std::uint32_t dsClearStencilVal = 0u;

  if (sharedDs) {
    const auto* s = findCachedSurface(sharedDs.value);
    if (!s || !s->texture || !s->desc.depthStencil) return false;
    const auto dsSamples = std::max(1u, core::sampleCount(s->desc.multiSampleType));
    if (dsSamples != 1u || s->desc.width < width || s->desc.height < height) return false;
    const PendingClearState* dsClear = nullptr;
    for (std::uint8_t sp = 0u; sp < plan.stageCount; ++sp) {
      if (stageClears[sp].has_value() && stageClears[sp]->depthStencil == sharedDs &&
          (stageClears[sp]->aspects & 6u) != 0u) {
        dsClear = &*stageClears[sp];
        break;
      }
    }
    if (dsClear) {
      dsClearDepthVal = std::isfinite(dsClear->z)
                            ? std::clamp<double>(static_cast<double>(dsClear->z), 0.0, 1.0)
                            : 1.0;
      dsClearStencilVal = dsClear->stencil;
    }
    const bool hasDepthAspect = convert::formatHasDepthAspect(s->desc.format);
    const bool hasStencilAspect = convert::formatHasStencilAspect(s->desc.format);
    dsClearDepth = hasDepthAspect && dsClear && ((dsClear->aspects & 2u) != 0u);
    dsClearStencil = hasStencilAspect && dsClear && ((dsClear->aspects & 4u) != 0u);
    const bool needDepthAttach =
        hasDepthAspect && (dsClearDepth || !mergedHints.valid || mergedHints.passUsesDepth);
    const bool needStencilAttach =
        hasStencilAspect && (dsClearStencil || !mergedHints.valid || mergedHints.passUsesStencil);
    dsHasDepth = needDepthAttach;
    dsHasStencil = needStencilAttach;
    if (!dsHasDepth && !dsHasStencil) {
      sharedDs = core::Handle{};
    } else {
      if (dsHasDepth) {
        depthEagerDiscard = (mergedHints.dsDiscardMask & 2u) != 0u;
        const bool allowDepthDontCare =
            ((s->undefinedAspectMask & 2u) != 0u) || mergedHints.depthLoadDontCare;
        depthLoad = mtlLoadFromOrd(
            generated::tbdrResolveDsLoadActionOrd(dsClearDepth, true, allowDepthDontCare));
        depthStore =
            mtlStoreFromOrd(generated::tbdrResolveDsStoreActionOrd(false, depthEagerDiscard));
      }
      if (dsHasStencil) {
        const bool stencilUndefinedBefore = (s->undefinedAspectMask & 4u) != 0u;
        stencilUndefinedAtOpen = stencilUndefinedBefore;
        const bool unwrittenElide =
            canElideUnwrittenStencil(true, stencilUndefinedBefore, dsClearStencil,
                                     mergedHints.valid, mergedHints.passWritesStencil, false);
        stencilEagerDiscard = unwrittenElide || ((mergedHints.dsDiscardMask & 4u) != 0u);
        stencilLoad = mtlLoadFromOrd(
            generated::tbdrResolveDsLoadActionOrd(dsClearStencil, true, stencilUndefinedBefore));
        stencilStore =
            mtlStoreFromOrd(generated::tbdrResolveDsStoreActionOrd(false, stencilEagerDiscard));
        if (unwrittenElide && countersEnabled_) {
          perf::countRenderPassUnwrittenStencilElided();
        }
      }
      const bool dsNeedsPrivate = (dsHasDepth && generated::tbdrAttachmentNeedsPrivateBacking(
                                                     mtlLoadToTraceOrd(depthLoad),
                                                     mtlStoreToTraceOrd(depthStore), false)) ||
                                  (dsHasStencil && generated::tbdrAttachmentNeedsPrivateBacking(
                                                       mtlLoadToTraceOrd(stencilLoad),
                                                       mtlStoreToTraceOrd(stencilStore), false));
      if (s->isMemoryless && dsNeedsPrivate) {
        if (!promoteMemorylessSurfaceChecked(sharedDs)) {
          return false;
        }
        s = findCachedSurface(sharedDs.value);
        if (!s || !s->texture) return logDirectWireFailure(activeSeqId_);
      }
      dsMtlTex = metal_direct::mtlTexture(s->texture);
      const metal_base::PixelFormat dsFmt =
          static_cast<metal_base::PixelFormat>([dsMtlTex pixelFormat]);
      if (dsHasDepth) depthFormat = dsFmt;
      if (dsHasStencil) stencilFormat = dsFmt;
    }
  }

  if (!ensureActiveCommandBuffer()) return logDirectWireFailure(activeSeqId_);
  closeComputeEncoder();

  PassVisibility visibility{};
  // A rejected fused open retries the original draws on the serial path.
  // That path owns terminal failure of any scope inherited from the queue.
  if (!preparePassVisibility(/*mayStartQuery=*/false, visibility)) return false;

  std::array<std::uint64_t, kMaxPhysicalColorAttachments + 1u> fusedHazardWrites{};
  std::array<std::uint64_t, kMaxPhysicalColorAttachments + 1u> fusedHazardWriteSubMasks{};
  fusedHazardWriteSubMasks.fill(CbHazardTracker::kAllSubresourcesMask);
  std::uint8_t fusedHazardWriteCount = 0u;
  for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
    if (physAttach[p].owningId != 0u && fusedHazardWriteCount < fusedHazardWrites.size()) {
      const std::uint8_t idx = fusedHazardWriteCount++;
      fusedHazardWrites[idx] = physAttach[p].owningId;
      fusedHazardWriteSubMasks[idx] = resolveSubresourceMask(physAttach[p].rtHandle);
    }
  }
  const bool dsWrittenInPass = generated::tbdrDsWrittenInPass(
      static_cast<bool>(sharedDs), dsHasDepth, dsHasStencil, true, dsClearDepth, dsClearStencil,
      mergedHints.valid, mergedHints.passWritesDepth, mergedHints.passWritesStencil,
      mtlStoreToTraceOrd(depthStore), mtlStoreToTraceOrd(stencilStore));
  std::uint64_t hazardDsReadId = 0u;
  if (sharedDs) {
    const std::uint64_t dsOwnId = resolveOwningTextureId(sharedDs);
    if (dsWrittenInPass && fusedHazardWriteCount < fusedHazardWrites.size()) {
      const std::uint8_t idx = fusedHazardWriteCount++;
      fusedHazardWrites[idx] = dsOwnId;
      fusedHazardWriteSubMasks[idx] = resolveSubresourceMask(sharedDs);
    } else if (!dsWrittenInPass && (dsHasDepth || dsHasStencil)) {
      hazardDsReadId = dsOwnId;
    }
  }

  // External reads exclude internal physical attachments produced inside this fused pass.
  std::array<std::uint64_t, 21> passReads{};
  std::size_t passReadCount = 0u;
  for (std::uint8_t k = 0u; k < mergedHints.sampledTexCount && k < 20u; ++k) {
    const std::uint64_t tid = mergedHints.sampledTexIds[k];
    bool isInternalFused = false;
    for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
      if (physAttach[p].owningId == tid) {
        isInternalFused = true;
        break;
      }
    }
    if (!isInternalFused) {
      passReads[passReadCount++] = tid;
    }
  }
  if (hazardDsReadId != 0u) {
    passReads[passReadCount++] = hazardDsReadId;
  }

  Metal4PassOpenSpec openSpec{};
  openSpec.supportColorAttachmentMapping = true;
  openSpec.clearUnboundColorSlots = true;
  openSpec.renderTargetWidth = width;
  openSpec.renderTargetHeight = height;
  openSpec.colorCount = plan.physicalColorCount;
  for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
    if (!physAttach[p].tex) continue;
    const auto cc = clearColor(physAttach[p].clearColorARGB);
    openSpec.colors[p] = Metal4ColorAttachSpec{
        .tex = metal_direct::objcRawPtr(physAttach[p].tex),
        .resolveTex = nullptr,
        .owningId = physAttach[p].owningId,
        .subMask = resolveSurfaceSubresourceMask(physAttach[p].rtHandle),
        .loadAction = static_cast<std::uint32_t>(physAttach[p].loadAction),
        .storeAction = static_cast<std::uint32_t>(physAttach[p].storeAction),
        .logicalSlot = 0u,
        .descIndex = p,
        .clearing = physAttach[p].clearing,
        .isMemoryless = physAttach[p].isMemoryless,
        .pixelFormat = static_cast<std::uint32_t>(physAttach[p].format),
        .isSrgb = false,
        .clearR = cc.r,
        .clearG = cc.g,
        .clearB = cc.b,
        .clearA = cc.a,
        .clearOpId = physAttach[p].clearing ? physAttach[p].clearOpId : 0u,
        .clearTag = physAttach[p].clearing ? physAttach[p].clearColorARGB : 0u,
    };
    const bool discardC = (physAttach[p].storeAction == MTLStoreActionDontCare);
    pool.updateSurfaceUndefinedAspectMask(physAttach[p].rtHandle, discardC ? 0u : 1u,
                                          discardC ? 1u : 0u);
    if (countersEnabled_) {
      perf::countRenderPassStoreActionColor(static_cast<std::uint32_t>(physAttach[p].storeAction));
    }
  }
  for (std::size_t l = 0u; l < 8u; ++l) {
    const std::uint8_t phys = plan.logicalToPhysical[0][l];
    openSpec.initialLogToPhys[l] = (phys < plan.physicalColorCount) ? phys : 255u;
  }
  if (dsHasDepth) {
    pool.updateSurfaceUndefinedAspectMask(sharedDs, depthEagerDiscard ? 0u : 2u,
                                          depthEagerDiscard ? 2u : 0u);
  }
  if (dsHasStencil) {
    pool.updateSurfaceUndefinedAspectMask(sharedDs, stencilEagerDiscard ? 0u : 4u,
                                          stencilEagerDiscard ? 4u : 0u);
  }
  if (sharedDs && (dsHasDepth || dsHasStencil)) {
    const PendingClearState* dsClear = nullptr;
    for (std::uint8_t sp = 0u; sp < plan.stageCount; ++sp) {
      if (stageClears[sp].has_value() && stageClears[sp]->depthStencil == sharedDs &&
          (stageClears[sp]->aspects & 6u) != 0u) {
        dsClear = &*stageClears[sp];
        break;
      }
    }
    const auto* dsRec = findCachedSurface(sharedDs.value);
    openSpec.hasDs = true;
    openSpec.ds = Metal4DsAttachSpec{
        .tex = metal_direct::objcRawPtr(dsMtlTex),
        .owningId = resolveOwningTextureId(sharedDs),
        .subMask = resolveSurfaceSubresourceMask(sharedDs),
        .hasDepth = dsHasDepth,
        .dLoadAction = static_cast<std::uint32_t>(depthLoad),
        .dStoreAction = static_cast<std::uint32_t>(depthStore),
        .clearDepth = dsClearDepthVal,
        .dClearOpId = dsClearDepth && dsClear ? dsClear->depthClearOpId : 0u,
        .dClearTag = dsClearDepth && dsClear ? std::bit_cast<std::uint32_t>(dsClear->z) : 0u,
        .hasStencil = dsHasStencil,
        .sLoadAction = static_cast<std::uint32_t>(stencilLoad),
        .sStoreAction = static_cast<std::uint32_t>(stencilStore),
        .clearStencil = dsClearStencilVal,
        .sClearOpId = dsClearStencil && dsClear ? dsClear->stencilClearOpId : 0u,
        .sClearTag = dsClearStencil && dsClear ? (dsClear->stencil & 0xffu) : 0u,
        .isMemoryless = dsRec ? dsRec->isMemoryless : false,
    };
  }
  openSpec.barrierPlan = cbHazardTracker_.planRenderPass(
      std::span<const std::uint64_t>(fusedHazardWrites.data(), fusedHazardWriteCount),
      std::span<const std::uint64_t>(passReads.data(), passReadCount),
      !mergedHints.valid || mergedHints.readsAllTextures, mergedHints.hasVertexSampledTex,
      std::span<const std::uint64_t>(fusedHazardWriteSubMasks.data(), fusedHazardWriteCount));

  OpenedPassCommitData commit{};
  commit.copyPhysicalColorFormats = true;
  for (std::uint8_t p = 0u; p < plan.physicalColorCount; ++p) {
    commit.physicalColorFormats[p] = physAttach[p].format;
  }
  ActivePassWriteTextures sub0Writes{};
  for (std::uint8_t l = 0u; l < 4u; ++l) {
    const std::uint8_t phys = plan.logicalToPhysical[0][l];
    if (phys < plan.physicalColorCount) {
      commit.activeColorFormats[l] = commit.physicalColorFormats[phys];
      commit.rts[l] = physAttach[phys].rtHandle;
      if (sub0Writes.count < sub0Writes.owningTextures.size()) {
        sub0Writes.owningTextures[sub0Writes.count++] = physAttach[phys].owningId;
      }
    }
  }
  if (sharedDs && sub0Writes.count < sub0Writes.owningTextures.size()) {
    sub0Writes.owningTextures[sub0Writes.count++] = resolveOwningTextureId(sharedDs);
  }
  commit.depthFormat = depthFormat;
  commit.stencilFormat = stencilFormat;
  commit.width = width;
  commit.height = height;
  commit.samples = 1u;
  commit.ds = sharedDs;
  commit.hints = mergedHints;
  commit.hints.sampledTexCount = static_cast<std::uint8_t>(
      std::min<std::size_t>(passReadCount, commit.hints.sampledTexIds.size()));
  for (std::uint8_t k = 0u; k < commit.hints.sampledTexCount; ++k) {
    commit.hints.sampledTexIds[k] = passReads[k];
  }
  commit.writes = sub0Writes;
  commit.hazardWrites = sub0Writes;
  commit.hazardWriteSubMasks.fill(CbHazardTracker::kAllSubresourcesMask);
  commit.hazardDsReadId = hazardDsReadId;
  commit.fusedSubpassActive = true;
  commit.fusedHazardWrites = fusedHazardWrites;
  commit.fusedHazardWriteSubMasks = fusedHazardWriteSubMasks;
  commit.fusedHazardWriteCount = fusedHazardWriteCount;
  commit.depthEagerDiscard = depthEagerDiscard;
  commit.stencilEagerDiscard = stencilEagerDiscard;
  commit.stencilUndefinedAtOpen = stencilUndefinedAtOpen;
  commit.passWroteStencil = dsClearStencil;
  commit.stageTimestampBucket = 4u;

  PassVisibilityGuard visibilityGuard(&visibility.scope, /*failOnExit=*/true);
  if (!commitOpenMetal4Pass(openSpec, visibility, commit, &plan.logicalToPhysical[0])) {
    return false;
  }
  visibilityGuard.release();
  writesOut = sub0Writes;
  outStencilAttached = dsHasStencil;
  if (outDepthAttached) *outDepthAttached = dsHasDepth;
  return true;
}

bool MetalDirectBackendOps::advanceFusedSubpass(
    std::uint8_t subpassIndex, const MultiSubpassFusionPlan& plan,
    const std::array<core::Handle, 4>& logicalRts,
    const std::array<std::uint8_t, kMaxTileReadsPerSubpass>& tileInputSamplers) {
  if (!renderPassOpen_ || !activeFusedSubpassActive_ || !activeMetal4RenderEncoder_ ||
      subpassIndex >= plan.stageCount) {
    return false;
  }
  endStageBoundaryTimestamp(activeMetal4RenderEncoder_.get(), /*FusedSubpass=*/4u);
  if (!applyMetal4SubpassMapAndRecord(activeMetal4RenderEncoder_.get(), subpassIndex, plan,
                                      tileInputSamplers)) {
    return logDirectWireFailure(activeSeqId_);
  }
  beginStageBoundaryTimestamp(activeMetal4RenderEncoder_.get(), /*FusedSubpass=*/4u);
  activeRts_ = logicalRts;
  activeColorFormats_ = {};
  ActivePassWriteTextures stageWrites{};
  for (std::uint8_t l = 0u; l < 4u; ++l) {
    const std::uint8_t phys = plan.logicalToPhysical[subpassIndex][l];
    if (phys < plan.physicalColorCount) {
      activeColorFormats_[l] = activePhysicalColorFormats_[phys];
      if (stageWrites.count < stageWrites.owningTextures.size()) {
        stageWrites.owningTextures[stageWrites.count++] = plan.physicalOwningIds[phys];
      }
    }
  }
  if (activeDs_ && stageWrites.count < stageWrites.owningTextures.size()) {
    stageWrites.owningTextures[stageWrites.count++] = resolveOwningTextureId(activeDs_);
  }
  activeWriteTextures_ = stageWrites;
  passTexRevalidateMask_ = generated::tbdrRevalidateMaskOnPassTransition(
      passTexRevalidateMask_, suppressedAliasTexMask_, boundWritableTexMask_);
  // Force PSO re-selection for the new subpass logical attachment layout / tile inputs.
  bindingShadow_.lastBoundPsoHandle = kNullObjHandle;
  return true;
}

}  // namespace dxmt9::direct_wire
