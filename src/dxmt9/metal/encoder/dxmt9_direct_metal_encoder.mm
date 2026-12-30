#import <Metal/Metal.h>

#include "metal/encoder/dxmt9_direct_metal_backend_internal.hpp"
#include "metal/abi/dxmt9_zero_work_elision_policy.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "present/wsi/dxmt9_presenter.hpp"
#include "metal/abi/dxmt9_direct_wire_error.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "tracing/dxmt9_trace.hpp"
#include "tracing/dxmt9_trace_bindings.hpp"

#include <algorithm>
#include <cmath>

namespace dxmt9::direct_wire {
namespace {

bool sampleGpuTraceAnchor(id<MTLDevice> device, trace::gpu::ClockAnchor& out) noexcept {
  out = {};
  if (!device) return false;
  if (@available(macOS 26.0, *)) {
    const std::uint64_t frequency = [device queryTimestampFrequency];
    if (frequency == 0u) return false;
    MTLTimestamp cpu = 0u;
    MTLTimestamp gpu = 0u;
    out.hostBeforeNs = tracing::now_ns();
    [device sampleTimestamps:&cpu gpuTimestamp:&gpu];
    out.hostAfterNs = tracing::now_ns();
    if (!out.hostBeforeNs || out.hostAfterNs < out.hostBeforeNs || !cpu || !gpu) return false;
    // The MTL4 heap returns raw GPU counter ticks. On this supported path the
    // paired MTLDevice sample is nanoseconds; convert it using the queried GPU
    // counter frequency and retain the original API value for provenance.
    const long double ticks = static_cast<long double>(gpu) * frequency / 1.0e9L;
    if (!(ticks > 0.0L) || ticks > static_cast<long double>(UINT64_MAX)) return false;
    out.cpuTimestamp = static_cast<std::uint64_t>(cpu);
    out.gpuTimestampRaw = static_cast<std::uint64_t>(gpu);
    out.gpuTimestamp = static_cast<std::uint64_t>(ticks);
    out.gpuTimestampFrequency = frequency;
    return out.gpuTimestamp != 0u;
  }
  return false;
}

tracing::TraceScope submitTraceScope(std::uint64_t cbId, const CommandQueue* queue) noexcept {
  if (!tracing::enabled() || cbId == 0u) return {};
  return tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Submit),
                             static_cast<std::uint16_t>(tracing::EventId::SubmitBegin),
                             static_cast<std::uint16_t>(tracing::EventId::Submit), 0u, cbId,
                             tracing::owner_id(queue));
}

void recordSubmitMember(std::uint64_t seq, std::uint64_t cbId, std::uint64_t encodeOwner,
                        std::uint64_t queueOwner) noexcept {
  if (!tracing::enabled() || seq == 0u || cbId == 0u) return;
  tracing::TraceEvent ev{};
  ev.timestamp_ns = tracing::now_ns();
  ev.work_id = seq;
  ev.arg0 = encodeOwner;
  ev.arg1 = cbId;
  ev.related_owner_id = queueOwner;
  ev.event_id = static_cast<std::uint16_t>(tracing::EventId::SubmitMember);
  ev.category = static_cast<std::uint8_t>(tracing::Category::Submit);
  ev.phase = static_cast<std::uint8_t>(tracing::Phase::Instant);
  (void)tracing::emit(ev);
}

}  // namespace

std::unique_ptr<DirectMetalBackendOps> createMetalDirectBackendOps(CommandQueue& queue) {
  return std::make_unique<MetalDirectBackendOps>(queue);
}

void MetalDirectBackendOps::stampActiveCbInlineResources(std::uint64_t seq) noexcept {
  if (seq == 0u) return;
  if (!activeCbInlineTextures_.empty()) {
    queue_.pool().markTextureUsesBatch(activeCbInlineTextures_, seq);
  }
  for (const auto& patch : activeCbInlineBufferPatches_) {
    if (!patch.buffer) continue;
    queue_.pool().markBufferSnapshotUse(
        patch.buffer,
        core::DrawBufferBindingSnapshot{.metalHandle = patch.metalHandle,
                                        .baseOffset = patch.baseOffset},
        seq);
  }
}

void MetalDirectBackendOps::beginChunk(std::uint64_t seq, bool counters,
                                       PassLoweringMode passLoweringMode) {
  passLoweringMode_ = passLoweringMode;
  psoMemoEnabled_ = queue_.psoMemoEnabled();
  const std::uint64_t adaptersEpoch = queue_.directAdaptersEpoch();
  if (adaptersEpoch != cachedAdaptersEpoch_) {
    queue_.copyDirectAdapters(cachedDrawAdapter_, cachedQueryAdapter_, cachedPresentAdapter_);
    cachedAdaptersEpoch_ = adaptersEpoch;
  }
  const std::uint64_t newEpoch = cachedDrawAdapter_.metadataEpoch
                                     ? cachedDrawAdapter_.metadataEpoch(cachedDrawAdapter_.userdata)
                                     : 0u;
  const bool retainMetadata = newEpoch != 0u && newEpoch == lastMetadataEpoch_ &&
                              cachedDrawAdapter_.userdata == lastMetadataUserdata_;
  lastMetadataUserdata_ = cachedDrawAdapter_.userdata;
  lastMetadataEpoch_ = newEpoch;
  chunkSnapshotsBound_ = false;
  hasAnySliceOverride_ = false;
  sliceOverrideBloomMask_ = 0u;
  inStreamBufferOverrides_.clear();
  if (!retainMetadata) {
    psoMemo_.clear();
    cachedFfpVsKeyValid_ = false;
    cachedFfpPsKeyValid_ = false;
    crossMemoCtxByPso_.clear();
    resolvedVsCache_.clear();
    resolvedPsCache_.clear();
    cachedVsHandle_ = cachedPsHandle_ = cachedDeclHandle_ = cachedIbHandle_ = {};
    cachedVsRef_ = nullptr;
    cachedPsRef_ = nullptr;
    cachedVsUsage_ = nullptr;
    cachedPsUsage_ = nullptr;
    shaderSamplerMaskCache_.fill({});
    cachedShaderUsageGen_ = shaderUsageCache_.generation();
    cachedDeclSnapshot_ = {};
    cachedDeclPreTransformed_ = false;
    cachedConsumedStreams_ = 1u;
    cachedLastDeclLayoutValid_ = false;
    cachedIbType_ = core::IndexType::UInt16;
    cachedTexLodHandles_ = {};
    cachedTexLods_ = {};
    texLodL0_ = {};
    cachedBoundSamplerLodValidMask_ = 0u;
    if (activeEncodeState_) {
      activeEncodeState_->stateDirty = activeEncodeState_->stateDirty | DirectDirtyMask::Samplers;
      activeEncodeState_->dirtySamplerMask = 0xfffffu;
    }
  }
  metal4ImpCache_.lastEnc = nullptr;
  metal4ImpCache_.lastTbl = nullptr;
  cachedIbBuffer_ = {};
  cachedIbOffset_ = 0;
  cachedIbSize_ = 0;
  cachedIbGpuAddr_ = 0;
  cachedIbContents_ = nullptr;
  cachedIbViewValid_ = false;
  cachedStageInValid_ = false;
  cachedStreamFrequencies_ = {};
  cachedInstances_ = 1u;
  cachedStreamFreqValid_ = false;
  cachedVsBoolMask_ = 0u;
  cachedPsBoolMask_ = 0u;
  cachedVsBoolValid_ = false;
  cachedPsBoolValid_ = false;
  activeSeqId_ = seq;
  countersEnabled_ = counters;
  psoCacheDiagnosticsEnabled_ = counters && perf::psoCacheDiagnosticsEnabled();
  if (activeEncodeState_) activeEncodeState_->countConstCopies = counters;
  committedSubCbs_ = 0;
  activeChunkHasPresent_ = false;
  stagedPresentPending_ = false;
  pendingZeroWorkElideSeq_ = 0u;
  pendingZeroWorkElideDepSeq_ = 0u;
  failed_ = false;
  if (!deferredTailSeq_) {
    if (!activeMetal4_.valid()) {
      activeCbHasEncodedWork_ = false;
    }
    if (chunkPrefixFailed_) {
      releasePrefixFailLatch(chunkPrefixFailed_);
      chunkPrefixFailed_ = nullptr;
    }
  }
  if (activeMetal4_.valid()) {
    // C34: adopting an open CB (notably an orphan upload CB) transfers every
    // inline-uploaded texture/buffer in that CB under this chunk's seqId before
    // orphanCbActive_ is cleared or Fast Path A / GC evaluates liveness.
    stampActiveCbInlineResources(seq);
  }
  if (activeMetal4_.valid() && queue_.hasPendingInitializerUploads()) {
    if (!drainPendingInitializerOpsInline()) {
      failed_ = true;
      return;
    }
  }
}

bool MetalDirectBackendOps::drainPendingInitializerOpsInline() {
  if (!queue_.hasPendingInitializerUploads()) {
    return true;
  }
  std::vector<resources::Pool::StagingCopy> ops;
  if (!queue_.takePendingInitializerOps(ops) || ops.empty()) {
    return true;
  }
  if (!activeMetal4_.valid()) {
    auto* m4 = queue_.metal4();
    if (!m4) {
      failed_ = true;
      return false;
    }
    activeMetal4_ = m4->beginCommandBuffer();
    if (!activeMetal4_.valid()) {
      failed_ = true;
      return false;
    }
  }
  if (renderPassOpen_) {
    closeRenderPassWithDiscard(0u, 0u, perf::EncoderSplitReason::Upload);
  }
  auto& pool = queue_.pool();
  bool encodeOk = true;
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      id<MTL4CommandBuffer> cb4 =
          metal_direct::objcCast<id<MTL4CommandBuffer>>(activeMetal4_.commandBuffer);
      if (!cb4) {
        failed_ = true;
        return false;
      }
      metal_direct::ScopedObjC<MTL4RenderPassDescriptor*> clearDesc;
      for (auto& op : ops) {
        if (!encodeOk) break;
        if (!op.destTexture) {
          continue;
        }
        pinInlineStagingResidency(queue_.residencySet(), op);
        const std::uint64_t destId =
            op.destHandle.value != 0u ? op.destHandle.value : op.destTexture.handle;
        id<MTLTexture> destMtlTex = metal_direct::mtlTexture(op.destTexture);
        if (!destMtlTex) {
          encodeOk = false;
          break;
        }
        if (op.isZeroInitClear) {
          closeComputeEncoder();
          if (!clearDesc) {
            clearDesc.reset([[MTL4RenderPassDescriptor alloc] init]);
            if (!clearDesc) {
              encodeOk = false;
              break;
            }
          }
          const std::uint32_t mipCount = std::max(1u, op.mipLevel);
          const std::uint32_t sliceCount = std::max(1u, op.slice);
          const bool singleSubresource = (mipCount * sliceCount == 1u);
          const auto clearPlan = cbHazardTracker_.planRenderPass(
              std::span<const std::uint64_t>(&destId, 1u), {}, false, false);
          for (std::uint32_t sl = 0u; sl < sliceCount && encodeOk; ++sl) {
            for (std::uint32_t mip = 0u; mip < mipCount && encodeOk; ++mip) {
              MTLRenderPassColorAttachmentDescriptor* ca = clearDesc.get().colorAttachments[0];
              ca.texture = destMtlTex;
              ca.slice = sl;
              ca.level = mip;
              ca.loadAction = MTLLoadActionClear;
              ca.clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
              ca.storeAction = MTLStoreActionStore;
              clearDesc.get().renderTargetWidth = std::max(1u, op.width >> mip);
              clearDesc.get().renderTargetHeight = std::max(1u, op.height >> mip);
              id<MTL4RenderCommandEncoder> renc =
                  [cb4 renderCommandEncoderWithDescriptor:clearDesc.get()];
              if (!renc) {
                encodeOk = false;
                break;
              }
              if (sl == 0u && mip == 0u) {
                waitMetal4RenderBarrierPlan(metal_direct::objcRawPtr(renc), clearPlan);
              }
              if (singleSubresource) {
                const auto upd = cbHazardTracker_.recordRenderPass(
                    std::span<const std::uint64_t>(&destId, 1u), {}, false, false,
                    /*emitFence=*/true);
                updateMetal4RenderFence(metal_direct::objcRawPtr(renc), upd);
              }
              [renc endEncoding];
            }
          }
          if (encodeOk && !singleSubresource) {
            // Multi-mip/cube subresource clears execute concurrently on GPU;
            // record without a single fence so the first dependent consumer
            // emits a stage-scoped barrierAfterQueueStages:MTLStageFragment.
            (void)cbHazardTracker_.recordRenderPass(std::span<const std::uint64_t>(&destId, 1u), {},
                                                    false, false, /*emitFence=*/false);
          }
          if (encodeOk) {
            noteNonWritableTextureWritten(destId);
          }
        } else if (op.isGenerateMipmaps) {
          const auto mipPlan = cbHazardTracker_.planBlit(destId, destId,
                                                         /*writeEverReadByGpu=*/true);
          void* rawComp = ensureActiveComputeEncoder(mipPlan, destId, destId);
          id<MTL4ComputeCommandEncoder> comp =
              metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(rawComp);
          if (!comp) {
            encodeOk = false;
            break;
          }
          [comp generateMipmapsForTexture:destMtlTex];
          cbHazardTracker_.recordActiveComputeBlit(destId, destId);
          noteNonWritableTextureWritten(destId);
        } else if (op.stagingBuffer) {
          id<MTLBuffer> stagingMtl =
              metal_direct::mtlBuffer(metal_base::MtlBufferRef{op.stagingBuffer.handle});
          if (!stagingMtl) {
            encodeOk = false;
            break;
          }
          const auto blitPlan = cbHazardTracker_.planBlit(0u, destId,
                                                          /*writeEverReadByGpu=*/true);
          void* rawComp = ensureActiveComputeEncoder(blitPlan, 0u, destId);
          id<MTL4ComputeCommandEncoder> comp =
              metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(rawComp);
          if (!comp) {
            encodeOk = false;
            break;
          }
          [comp copyFromBuffer:stagingMtl
                     sourceOffset:0
                sourceBytesPerRow:op.stagingBytesPerRow
              sourceBytesPerImage:op.stagingBytesPerImage
                       sourceSize:MTLSizeMake(op.width, op.height, std::max(1u, op.depth))
                        toTexture:destMtlTex
                 destinationSlice:op.slice
                 destinationLevel:op.mipLevel
                destinationOrigin:MTLOriginMake(0, 0, 0)];
          cbHazardTracker_.recordActiveComputeBlit(0u, destId);
          noteNonWritableTextureWritten(destId);
        } else if (op.stagingTexture) {
          id<MTLTexture> stagingMtl =
              metal_direct::mtlTexture(metal_base::MtlTextureRef{op.stagingTexture.handle});
          if (!stagingMtl) {
            encodeOk = false;
            break;
          }
          const auto blitPlan = cbHazardTracker_.planBlit(0u, destId,
                                                          /*writeEverReadByGpu=*/true);
          void* rawComp = ensureActiveComputeEncoder(blitPlan, 0u, destId);
          id<MTL4ComputeCommandEncoder> comp =
              metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(rawComp);
          if (!comp) {
            encodeOk = false;
            break;
          }
          [comp copyFromTexture:stagingMtl
                    sourceSlice:0
                    sourceLevel:0
                   sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:MTLSizeMake(op.width, op.height, std::max(1u, op.depth))
                      toTexture:destMtlTex
               destinationSlice:op.slice
               destinationLevel:op.mipLevel
              destinationOrigin:MTLOriginMake(0, 0, 0)];
          cbHazardTracker_.recordActiveComputeBlit(0u, destId);
          noteNonWritableTextureWritten(destId);
        }
        if (encodeOk && activeSeqId_ != 0u && op.destHandle.value != 0u) {
          pool.markTextureUse(op.destHandle, activeSeqId_);
        }
        cbInlineStagingCopies_.push_back(std::move(op));
        activeCbHasEncodedWork_ = true;
      }
    }
  } else {
    encodeOk = false;
  }
  // Initializer ops may open a compute encoder (generateMipmaps/staging blit).
  // Close it here so ensureActiveCommandBuffer() never returns with an open
  // compute encoder to callers that immediately open a render/present encoder.
  closeComputeEncoder();
  if (!encodeOk) {
    failed_ = true;
    return false;
  }
  return true;
}

bool MetalDirectBackendOps::flushDeferredTail(std::uint64_t seq) {
  if (!deferredTailSeq_) return true;
  deferTailCommit_ = false;
  return commitSubCommandBuffer(true, std::max(seq, deferredTailSeq_), false, 0);
}

bool MetalDirectBackendOps::ensureActiveCommandBuffer() {
  if (failed_) return logDirectWireFailure(activeSeqId_);
  if (activeMetal4_.valid()) {
    if (queue_.hasPendingInitializerUploads() && !drainPendingInitializerOpsInline()) {
      return logDirectWireFailure(activeSeqId_);
    }
    (void)ensureActiveCbTraceId();
    recordActiveCbMember(activeSeqId_);
    return true;
  }
  auto* m4 = queue_.metal4();
  if (!m4) {
    failed_ = true;
    return logDirectWireFailure(activeSeqId_);
  }
  activeMetal4_ = m4->beginCommandBuffer();
  if (!activeMetal4_.valid()) {
    failed_ = true;
    return logDirectWireFailure(activeSeqId_);
  }
  if (queue_.hasPendingInitializerUploads() && !drainPendingInitializerOpsInline()) {
    return logDirectWireFailure(activeSeqId_);
  }
  (void)ensureActiveCbTraceId();
  recordActiveCbMember(activeSeqId_);
  return true;
}

std::uint64_t MetalDirectBackendOps::ensureActiveCbTraceId() noexcept {
  if (!tracing::enabled()) return 0u;
  if (activeCbTraceId_ == 0u) {
    activeCbTraceId_ = tracing::next_gpu_observation_id();
  }
  return activeCbTraceId_;
}

void MetalDirectBackendOps::recordActiveCbMember(std::uint64_t seq) noexcept {
  if (!tracing::enabled() || seq == 0u || activeCbTraceId_ == 0u || activeCbLastMemberSeq_ == seq) {
    return;
  }
  recordSubmitMember(seq, activeCbTraceId_, tracing::owner_id(&queue_.directEncodeQueue()),
                     tracing::owner_id(&queue_));
  activeCbLastMemberSeq_ = seq;
}

void MetalDirectBackendOps::resolveOcclusionContributions(
    const std::vector<OcclusionContribution>& contributions, bool completedOk) noexcept {
  for (const auto& c : contributions) {
    if (!completedOk) c.scope->fail();
    for (std::size_t i = 0; i < c.scope->count; ++i) {
      if (completedOk) c.scope->results[i]->add(*c.samples);
      if (c.scope->results[i]->pending.fetch_sub(1, std::memory_order_acq_rel) == 1u) {
        c.scope->results[i]->publishToSharedSlot();
      }
    }
  }
}

void MetalDirectBackendOps::returnVisibilityBuffersToPool(
    const std::shared_ptr<VisibilityBufferPool>& pool,
    std::vector<VisibilityBufferSlice>&& buffers) noexcept {
  if (!pool || buffers.empty()) return;
  constexpr std::size_t kMaxPooledVisibilityBuffers = 16u;
  std::lock_guard lock(pool->mutex);
  for (auto& buf : buffers) {
    if (pool->freeList.size() < kMaxPooledVisibilityBuffers && buf.buffer && buf.ptr) {
      pool->freeList.push_back(std::move(buf));
    } else if (pool->residencySet && buf.buffer) {
      pool->residencySet->removeAllocation(buf.buffer.handle);
    }
  }
}

MetalDirectBackendOps::TimestampHeapPool::~TimestampHeapPool() {
  std::lock_guard lock(mutex);
  freeList.clear();
}

bool MetalDirectBackendOps::ensureCbTimestampHeap() {
  if (activeCbTimestampHeap_ && activeCbTimestampNextSlot_ < kTimestampSlotsPerHeap) {
    return true;
  }
  if (@available(macOS 26.0, *)) {
    metal_base::RetainedObjC<metal_base::Mtl4CounterHeapTag> heap;
    if (timestampHeapPool_) {
      std::lock_guard lock(timestampHeapPool_->mutex);
      if (!timestampHeapPool_->freeList.empty()) {
        heap = std::move(timestampHeapPool_->freeList.back());
        timestampHeapPool_->freeList.pop_back();
      }
    }
    if (!heap) {
      @autoreleasepool {
        auto desc = metal_direct::adoptObjC([[MTL4CounterHeapDescriptor alloc] init]);
        if (desc) {
          desc.get().type = MTL4CounterHeapTypeTimestamp;
          desc.get().count = kTimestampSlotsPerHeap;
          NSError* err = nil;
          heap = metal_direct::adoptRetainedObjC<metal_base::Mtl4CounterHeapTag>(
              [metal_direct::mtlDevice(queue_.device()) newCounterHeapWithDescriptor:desc.get()
                                                                               error:&err]);
        }
      }
    }
    if (!heap) return false;
    activeCbTimestampHeap_ = heap.get();
    activeCbTimestampNextSlot_ = 0u;
    cbTimestampHeaps_.push_back(std::move(heap));
    return true;
  }
  return false;
}

void MetalDirectBackendOps::recordTimestampQuery(query::TimestampResultRef result, bool inPass,
                                                 std::uint64_t fallbackSeq) noexcept {
  if (!result) return;
  if (@available(macOS 26.0, *)) {
    if (ensureCbTimestampHeap()) {
      const std::size_t slot = activeCbTimestampNextSlot_++;
      id<MTL4CounterHeap> heap =
          metal_direct::objcCast<id<MTL4CounterHeap>>(activeCbTimestampHeap_);
      if (inPass && activeMetal4RenderEncoder_) {
        [metal_direct::objcGet<id<MTL4RenderCommandEncoder>>(activeMetal4RenderEncoder_)
            writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed
                               afterStage:MTLStageFragment
                                 intoHeap:heap
                                  atIndex:slot];
        timestampContributions_.push_back(
            {std::move(result), activeCbTimestampHeap_, slot, fallbackSeq});
        return;
      }
      if (!inPass && activeMetal4_.commandBuffer) {
        [metal_direct::objcCast<id<MTL4CommandBuffer>>(activeMetal4_.commandBuffer)
            writeTimestampIntoHeap:heap
                           atIndex:slot];
        timestampContributions_.push_back(
            {std::move(result), activeCbTimestampHeap_, slot, fallbackSeq});
        return;
      }
    }
  }
  result->publish(fallbackSeq, true);
}

void MetalDirectBackendOps::beginStageBoundaryTimestamp(void* renderEncoder4,
                                                        std::uint32_t) noexcept {
  activePassStageHeap_ = nullptr;
  activePassStageStartSlot_ = 0u;
  activePassStageId_ = 0u;
  if (!tracing::enabled() || !renderEncoder4 || activeCbTraceId_ == 0u ||
      !tracing::gpu_stage_enabled()) {
    return;
  }
  if (stageBoundarySamples_.size() >= kMaxStageBoundarySamples) {
    tracing::record_loss(0u);
    return;
  }
  if (@available(macOS 26.0, *)) {
    if (ensureCbTimestampHeap() && activeCbTimestampNextSlot_ + 1u < kTimestampSlotsPerHeap) {
      const std::size_t startSlot = activeCbTimestampNextSlot_++;
      const std::uint64_t stageId = tracing::next_gpu_observation_id();
      if (stageId == 0u) return;
      id<MTL4CounterHeap> heap =
          metal_direct::objcCast<id<MTL4CounterHeap>>(activeCbTimestampHeap_);
      [metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(renderEncoder4)
          writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed
                             afterStage:MTLStageVertex
                               intoHeap:heap
                                atIndex:startSlot];
      activePassStageHeap_ = activeCbTimestampHeap_;
      activePassStageStartSlot_ = startSlot;
      activePassStageId_ = stageId;
    } else {
      tracing::record_loss(0u);
    }
  } else {
    tracing::record_loss(0u);
  }
}

void MetalDirectBackendOps::endStageBoundaryTimestamp(void* renderEncoder4,
                                                      std::uint32_t stageKind) noexcept {
  if (!activePassStageHeap_ || !renderEncoder4) {
    activePassStageHeap_ = nullptr;
    activePassStageId_ = 0u;
    return;
  }
  if (@available(macOS 26.0, *)) {
    if (activePassStageHeap_ == activeCbTimestampHeap_ &&
        activeCbTimestampNextSlot_ < kTimestampSlotsPerHeap) {
      const std::size_t endSlot = activeCbTimestampNextSlot_++;
      id<MTL4CounterHeap> heap = metal_direct::objcCast<id<MTL4CounterHeap>>(activePassStageHeap_);
      [metal_direct::objcCast<id<MTL4RenderCommandEncoder>>(renderEncoder4)
          writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed
                             afterStage:MTLStageFragment
                               intoHeap:heap
                                atIndex:endSlot];
      stageBoundarySamples_.push_back({activePassStageHeap_, activePassStageStartSlot_, endSlot,
                                       activePassStageId_, stageKind});
    } else {
      tracing::record_loss(0u);
    }
  } else {
    tracing::record_loss(0u);
  }
  activePassStageHeap_ = nullptr;
  activePassStageStartSlot_ = 0u;
  activePassStageId_ = 0u;
}

void MetalDirectBackendOps::beginComputeStageBoundaryTimestamp(void* computeEncoder4) noexcept {
  activeComputeStageHeap_ = nullptr;
  activeComputeStageStartSlot_ = 0u;
  activeComputeStageId_ = 0u;
  if (!tracing::enabled() || !computeEncoder4 || activeCbTraceId_ == 0u ||
      !tracing::gpu_stage_enabled()) {
    return;
  }
  if (stageBoundarySamples_.size() >= kMaxStageBoundarySamples) {
    tracing::record_loss(0u);
    return;
  }
  if (@available(macOS 26.0, *)) {
    if (ensureCbTimestampHeap() && activeCbTimestampNextSlot_ + 1u < kTimestampSlotsPerHeap) {
      const std::size_t startSlot = activeCbTimestampNextSlot_++;
      const std::uint64_t stageId = tracing::next_gpu_observation_id();
      if (stageId == 0u) return;
      id<MTL4CounterHeap> heap =
          metal_direct::objcCast<id<MTL4CounterHeap>>(activeCbTimestampHeap_);
      [metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(computeEncoder4)
          writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed
                               intoHeap:heap
                                atIndex:startSlot];
      activeComputeStageHeap_ = activeCbTimestampHeap_;
      activeComputeStageStartSlot_ = startSlot;
      activeComputeStageId_ = stageId;
    } else {
      tracing::record_loss(0u);
    }
  } else {
    tracing::record_loss(0u);
  }
}

void MetalDirectBackendOps::endComputeStageBoundaryTimestamp(void* computeEncoder4) noexcept {
  if (!activeComputeStageHeap_ || !computeEncoder4) {
    activeComputeStageHeap_ = nullptr;
    activeComputeStageId_ = 0u;
    return;
  }
  if (@available(macOS 26.0, *)) {
    if (activeComputeStageHeap_ == activeCbTimestampHeap_ &&
        activeCbTimestampNextSlot_ < kTimestampSlotsPerHeap) {
      const std::size_t endSlot = activeCbTimestampNextSlot_++;
      id<MTL4CounterHeap> heap =
          metal_direct::objcCast<id<MTL4CounterHeap>>(activeComputeStageHeap_);
      [metal_direct::objcCast<id<MTL4ComputeCommandEncoder>>(computeEncoder4)
          writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed
                               intoHeap:heap
                                atIndex:endSlot];
      stageBoundarySamples_.push_back(
          {activeComputeStageHeap_, activeComputeStageStartSlot_, endSlot, activeComputeStageId_,
           static_cast<std::uint32_t>(tracing::GpuStageKind::BlitCompute)});
    } else {
      tracing::record_loss(0u);
    }
  } else {
    tracing::record_loss(0u);
  }
  activeComputeStageHeap_ = nullptr;
  activeComputeStageStartSlot_ = 0u;
  activeComputeStageId_ = 0u;
}

void MetalDirectBackendOps::resolveTimestampContributions(
    const std::shared_ptr<TimestampHeapPool>& pool,
    std::vector<metal_base::RetainedObjC<metal_base::Mtl4CounterHeapTag>>&& heaps,
    const std::vector<TimestampContribution>& contributions,
    const std::vector<StageBoundarySample>& stageSamples, std::uint64_t queueOwner,
    std::uint64_t seq, std::uint64_t cbTraceId, std::uint64_t traceGeneration,
    const trace::gpu::Calibration& calibration, bool completedOk, double gpuStartSec,
    double gpuEndSec) noexcept {
  if (@available(macOS 26.0, *)) {
    @autoreleasepool {
      for (const auto& c : contributions) {
        if (!c.result) continue;
        if (!completedOk || !c.heap) {
          c.result->publish(0u, false);
          continue;
        }
        id<MTL4CounterHeap> heap = metal_direct::objcCast<id<MTL4CounterHeap>>(c.heap);
        NSData* resolved = [heap resolveCounterRange:NSMakeRange(c.slot, 1u)];
        std::uint64_t ts = c.fallbackSeq;
        if (resolved && resolved.length >= sizeof(MTL4TimestampHeapEntry)) {
          const auto* entry = static_cast<const MTL4TimestampHeapEntry*>(resolved.bytes);
          if (entry->timestamp != 0u) {
            ts = entry->timestamp;
          }
        }
        c.result->publish(ts, true);
      }
      if (traceGeneration != 0u) {
        for (const auto& st : stageSamples) {
          if (completedOk && st.heap && st.endSlot > st.startSlot) {
            id<MTL4CounterHeap> heap = metal_direct::objcCast<id<MTL4CounterHeap>>(st.heap);
            const std::size_t count = (st.endSlot - st.startSlot) + 1u;
            NSData* resolved = [heap resolveCounterRange:NSMakeRange(st.startSlot, count)];
            if (resolved && resolved.length >= count * sizeof(MTL4TimestampHeapEntry)) {
              const auto* entries = static_cast<const MTL4TimestampHeapEntry*>(resolved.bytes);
              const std::uint64_t t0 = entries[0].timestamp;
              const std::uint64_t t1 = entries[count - 1u].timestamp;
              // Independently check the converted counter domain against the
              // actual MTL4 feedback interval. A different device clock
              // convention must fail closed, not yield a plausible timeline.
              const long double start =
                  static_cast<long double>(calibration.scale) * t0 + calibration.offset;
              const long double end =
                  static_cast<long double>(calibration.scale) * t1 + calibration.offset;
              const long double error = calibration.uncertaintyNs;
              const bool withinCommandBuffer =
                  gpuStartSec > 0.0 && gpuEndSec > gpuStartSec && std::isfinite(start) &&
                  std::isfinite(end) &&
                  start + error >= static_cast<long double>(gpuStartSec) * 1.0e9L &&
                  end <= static_cast<long double>(gpuEndSec) * 1.0e9L + error;
              tracing::record_gpu_stage_boundary_sample(traceGeneration, queueOwner, seq, cbTraceId,
                                                        st.stageId, st.stageKind, t0, t1,
                                                        withinCommandBuffer, calibration);
              continue;
            }
          }
          tracing::record_gpu_stage_boundary_sample(traceGeneration, queueOwner, seq, cbTraceId,
                                                    st.stageId, st.stageKind, 0u, 0u, false,
                                                    calibration);
        }
      }
      constexpr std::size_t kMaxPooledTimestampHeaps = 8u;
      for (auto& heapHolder : heaps) {
        if (!heapHolder) continue;
        id<MTL4CounterHeap> heap = metal_direct::objcGet<id<MTL4CounterHeap>>(heapHolder);
        [heap invalidateCounterRange:NSMakeRange(0u, kTimestampSlotsPerHeap)];
        if (pool) {
          std::lock_guard lock(pool->mutex);
          if (pool->freeList.size() < kMaxPooledTimestampHeaps) {
            pool->freeList.push_back(std::move(heapHolder));
          }
        }
      }
    }
  } else {
    for (const auto& c : contributions) {
      if (c.result) c.result->publish(completedOk ? c.fallbackSeq : 0u, completedOk);
    }
    for (const auto& st : stageSamples) {
      tracing::record_gpu_stage_boundary_sample(traceGeneration, queueOwner, seq, cbTraceId,
                                                st.stageId, st.stageKind, 0u, 0u, false,
                                                calibration);
    }
  }
}

void MetalDirectBackendOps::pinInlineStagingResidency(
    ResidencySetTracker& residency, const resources::Pool::StagingCopy& sc) noexcept {
  if (sc.stagingTexture.handle) {
    residency.addTransientAllocation(sc.stagingTexture.handle);
  }
  if (sc.stagingBuffer.handle) {
    residency.addTransientAllocation(sc.stagingBuffer.handle);
  }
  if (sc.destIsHeapBacked && sc.destHeap.handle) {
    residency.addAllocation(sc.destHeap.handle);
  } else if (sc.destTexture.handle) {
    residency.addAllocation(sc.destTexture.handle);
  }
}

void MetalDirectBackendOps::unpinInlineStagingResidency(
    ResidencySetTracker& residency, std::vector<resources::Pool::StagingCopy>& copies) noexcept {
  for (const auto& sc : copies) {
    if (sc.stagingTexture.handle) {
      residency.removeTransientAllocation(sc.stagingTexture.handle);
    }
    if (sc.stagingBuffer.handle) {
      residency.removeTransientAllocation(sc.stagingBuffer.handle);
    }
    if (sc.destIsHeapBacked && sc.destHeap.handle) {
      residency.removeAllocation(sc.destHeap.handle);
    } else if (sc.destTexture.handle) {
      residency.removeAllocation(sc.destTexture.handle);
    }
  }
  copies.clear();
}

MetalDirectBackendOps::PrefixFailLatch* MetalDirectBackendOps::acquirePrefixFailLatch() noexcept {
  PrefixFailLatch* latch = nullptr;
  std::uint64_t mask = prefixFailLatchFreeMask_.load(std::memory_order_acquire);
  while (mask != 0u) {
    const unsigned idx = static_cast<unsigned>(__builtin_ctzll(mask));
    const std::uint64_t bit = 1ull << idx;
    if (prefixFailLatchFreeMask_.compare_exchange_weak(mask, mask & ~bit, std::memory_order_acq_rel,
                                                       std::memory_order_acquire)) {
      latch = &prefixFailLatchPool_[idx];
      latch->poolIndex = static_cast<std::int32_t>(idx);
      break;
    }
  }
  if (!latch) {
    latch = std::make_unique<PrefixFailLatch>().release();
    latch->poolIndex = -1;
  }
  latch->failed.store(false, std::memory_order_relaxed);
  latch->refs.store(1u, std::memory_order_release);
  return latch;
}

void MetalDirectBackendOps::retainPrefixFailLatch(PrefixFailLatch* latch) noexcept {
  if (latch) {
    latch->refs.fetch_add(1u, std::memory_order_relaxed);
  }
}

void MetalDirectBackendOps::releasePrefixFailLatch(PrefixFailLatch* latch) noexcept {
  if (!latch) return;
  if (latch->refs.fetch_sub(1u, std::memory_order_acq_rel) != 1u) {
    return;
  }
  const std::int32_t idx = latch->poolIndex;
  if (idx >= 0 && static_cast<std::size_t>(idx) < kPrefixFailLatchPoolSize) {
    prefixFailLatchFreeMask_.fetch_or(1ull << static_cast<unsigned>(idx),
                                      std::memory_order_release);
  } else {
    std::unique_ptr<PrefixFailLatch>{latch};
  }
}

MetalDirectBackendOps::CbCompletionPayload* MetalDirectBackendOps::acquireCbCompletionPayload(
    CbCompletionKind kind) noexcept {
  CbCompletionPayload* p = nullptr;
  std::uint64_t mask = cbCompletionFreeMask_.load(std::memory_order_acquire);
  while (mask != 0u) {
    const unsigned idx = static_cast<unsigned>(__builtin_ctzll(mask));
    const std::uint64_t bit = 1ull << idx;
    if (cbCompletionFreeMask_.compare_exchange_weak(mask, mask & ~bit, std::memory_order_acq_rel,
                                                    std::memory_order_acquire)) {
      p = &cbCompletionPool_[idx];
      p->poolIndex = static_cast<std::int32_t>(idx);
      break;
    }
  }
  if (!p) {
    p = std::make_unique<CbCompletionPayload>().release();
    p->poolIndex = -1;
  }
  p->owner = this;
  p->queue = &queue_;
  p->kind = kind;
  p->present = false;
  p->recordPerf = false;
  p->seq = 0u;
  p->ordinal = 0u;
  p->cbTraceId = 0u;
  p->gpuTraceGeneration = 0u;
  p->gpuTraceQueueOwner = 0u;
  p->hasGpuTraceAnchor = false;
  p->gpuTraceAnchor = {};
  p->prefixFailed = nullptr;
  p->visPool.reset();
  p->tsPool.reset();
  p->contributions.clear();
  p->visBuffers.clear();
  p->tsContributions.clear();
  p->stageSamples.clear();
  p->tsHeaps.clear();
  p->inlineCopies.clear();
  p->completionTokens.clear();
  return p;
}

void MetalDirectBackendOps::prepareGpuTrace(CbCompletionPayload* payload,
                                            std::uint64_t seq) noexcept {
  if (!payload || !tracing::enabled()) return;
  payload->cbTraceId = ensureActiveCbTraceId();
  if (payload->cbTraceId == 0u) return;
  payload->gpuTraceQueueOwner = tracing::owner_id(&queue_);
  if (!tracing::gpu_enabled()) return;
  payload->gpuTraceGeneration =
      tracing::begin_gpu_command_buffer(payload->gpuTraceQueueOwner, seq, payload->cbTraceId);
  if (payload->gpuTraceGeneration == 0u || payload->stageSamples.empty()) return;
  payload->hasGpuTraceAnchor =
      sampleGpuTraceAnchor(metal_direct::mtlDevice(queue_.device()), payload->gpuTraceAnchor);
}

void MetalDirectBackendOps::abandonGpuTrace(CbCompletionPayload* payload) noexcept {
  if (!payload || payload->gpuTraceGeneration == 0u) return;
  tracing::end_gpu_command_buffer(payload->gpuTraceGeneration, payload->gpuTraceQueueOwner,
                                  payload->seq, payload->cbTraceId, 0.0, 0.0, false);
  payload->gpuTraceGeneration = 0u;
}

void MetalDirectBackendOps::releaseCbCompletionPayload(CbCompletionPayload* p) noexcept {
  if (!p) return;
  const std::int32_t idx = p->poolIndex;
  if (p->prefixFailed) {
    releasePrefixFailLatch(p->prefixFailed);
    p->prefixFailed = nullptr;
  }
  p->visPool.reset();
  p->tsPool.reset();
  p->contributions.clear();
  p->visBuffers.clear();
  p->tsContributions.clear();
  p->stageSamples.clear();
  p->tsHeaps.clear();
  p->inlineCopies.clear();
  p->completionTokens.clear();
  p->umaConstRingHeader = nullptr;
  p->umaConstRingReleaseCursor = 0u;
  p->asyncPresentRing.reset();
  p->asyncPresentSlot = AsyncLatestFrameRingState::kInvalidSlot;
  p->asyncPresentSerial = 0u;
  p->asyncPresentGeneration = 0u;
  p->owner = nullptr;
  p->queue = nullptr;
  p->gpuTraceGeneration = 0u;
  p->gpuTraceQueueOwner = 0u;
  p->hasGpuTraceAnchor = false;
  p->gpuTraceAnchor = {};
  if (idx >= 0 && static_cast<std::size_t>(idx) < kCbCompletionPoolSize) {
    cbCompletionFreeMask_.fetch_or(1ull << static_cast<unsigned>(idx), std::memory_order_release);
  } else {
    std::unique_ptr<CbCompletionPayload>{p};
  }
}

void MetalDirectBackendOps::onCbCompleted(void* userData, bool ok, double gpuStart,
                                          double gpuEnd) noexcept {
  auto* p = static_cast<CbCompletionPayload*>(userData);
  if (!p) return;
  CommandQueue* queue = p->queue;
  const std::uint64_t queueOwner = p->gpuTraceQueueOwner;
  const CbCompletionKind kind = p->kind;
  const bool present = p->present;
  const bool recordPerf = p->recordPerf;
  const std::uint64_t seq = p->seq;
  const std::uint64_t ordinal = p->ordinal;
  const std::uint64_t cbTraceId = p->cbTraceId;
  const std::uint64_t gpuTraceGeneration = p->gpuTraceGeneration;
  if (gpuTraceGeneration == 0u && cbTraceId != 0u && tracing::enabled()) {
    tracing::observe(tracing::Category::Completion, tracing::EventId::CompletionDequeue, queueOwner,
                     cbTraceId);
  }
  trace::gpu::Calibration stageCalibration{};
  if (gpuTraceGeneration != 0u) {
    trace::gpu::ClockAnchor second{};
    trace::gpu::Calibration calibration{};
    const bool haveSecond = ok && p->hasGpuTraceAnchor && !p->stageSamples.empty() &&
                            sampleGpuTraceAnchor(metal_direct::mtlDevice(queue->device()), second);
    if (p->stageSamples.empty() || !ok || !p->hasGpuTraceAnchor || !haveSecond ||
        p->gpuTraceAnchor.gpuTimestampFrequency == 0u ||
        p->gpuTraceAnchor.gpuTimestampFrequency != second.gpuTimestampFrequency ||
        !trace::gpu::calibrateFromAnchors(cbTraceId, trace::gpu::kMetalGpuCounterClockId,
                                          trace::gpu::kMachAbsoluteTimeClockId, p->gpuTraceAnchor,
                                          second, calibration)) {
      stageCalibration = {};
    } else {
      const long double firstTicks = static_cast<long double>(p->gpuTraceAnchor.gpuTimestampRaw) *
                                     p->gpuTraceAnchor.gpuTimestampFrequency / 1.0e9L;
      const long double secondTicks =
          static_cast<long double>(second.gpuTimestampRaw) * second.gpuTimestampFrequency / 1.0e9L;
      if (firstTicks <= static_cast<long double>(UINT64_MAX) &&
          secondTicks <= static_cast<long double>(UINT64_MAX) && firstTicks < secondTicks) {
        calibration.validBegin = static_cast<std::uint64_t>(std::ceil(firstTicks));
        calibration.validEnd = static_cast<std::uint64_t>(std::floor(secondTicks));
        const std::uint64_t tickNs =
            (1'000'000'000u + p->gpuTraceAnchor.gpuTimestampFrequency - 1u) /
            p->gpuTraceAnchor.gpuTimestampFrequency;
        calibration.uncertaintyNs = calibration.uncertaintyNs > UINT64_MAX - tickNs
                                        ? UINT64_MAX
                                        : calibration.uncertaintyNs + tickNs;
        calibration.sourceClockFrequency = p->gpuTraceAnchor.gpuTimestampFrequency;
        if (calibration.validBegin < calibration.validEnd) {
          stageCalibration = calibration;
        }
      }
    }
  }
  if (!p->inlineCopies.empty()) {
    unpinInlineStagingResidency(queue->residencySet(), p->inlineCopies);
  }
  if (kind == CbCompletionKind::MidChunk && !ok && p->prefixFailed) {
    p->prefixFailed->failed.store(true, std::memory_order_release);
  }
  if (!p->contributions.empty()) {
    resolveOcclusionContributions(p->contributions, ok);
  }
  if (!p->tsContributions.empty() || !p->stageSamples.empty() || !p->tsHeaps.empty()) {
    resolveTimestampContributions(p->tsPool, std::move(p->tsHeaps), p->tsContributions,
                                  p->stageSamples, queueOwner, seq, cbTraceId, gpuTraceGeneration,
                                  stageCalibration, ok, gpuStart, gpuEnd);
  }
  if (!p->visBuffers.empty()) {
    returnVisibilityBuffersToPool(p->visPool, std::move(p->visBuffers));
  }
  if (p->umaConstRingHeader != nullptr && p->umaConstRingReleaseCursor > 0u) {
    auto* const hdr = p->umaConstRingHeader;
    const std::uint64_t releaseCursor = p->umaConstRingReleaseCursor;
    std::uint64_t cur = __atomic_load_n(&hdr->gpuCompletedCursor, __ATOMIC_RELAXED);
    while (releaseCursor > cur &&
           !__atomic_compare_exchange_n(&hdr->gpuCompletedCursor, &cur, releaseCursor, true,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
    }
  }
  const bool prefixLatchOk = (kind != CbCompletionKind::TailChunk) || !p->prefixFailed ||
                             !p->prefixFailed->failed.load(std::memory_order_acquire);
  auto asyncRing = std::move(p->asyncPresentRing);
  const std::size_t asyncSlot = p->asyncPresentSlot;
  const std::uint64_t asyncSerial = p->asyncPresentSerial;
  const std::uint64_t asyncGeneration = p->asyncPresentGeneration;
  MetalDirectBackendOps* owner = p->owner;
  owner->releaseCbCompletionPayload(p);
  const std::uint64_t cbGpuExecNs =
      (ok && gpuEnd > gpuStart) ? static_cast<std::uint64_t>((gpuEnd - gpuStart) * 1.0e9) : 0u;
  if (asyncRing) {
    asyncRing->completeSubmitted(asyncSlot, asyncSerial, asyncGeneration, ok && prefixLatchOk,
                                 cbGpuExecNs);
  }
  if (gpuTraceGeneration != 0u) {
    tracing::end_gpu_command_buffer(gpuTraceGeneration, queueOwner, seq, cbTraceId, gpuStart,
                                    gpuEnd, ok);
  }

  if (kind == CbCompletionKind::OrphanBlit) {
    queue->completeOrphanBlit(ok);
    return;
  }
  if (!ok) {
    perf::countGpuCommandBufferError();
    if (kind == CbCompletionKind::MidChunk) {
      util::logf(util::LogLevel::Error, "dxmt9-direct-wire", "Metal 4 GPU prefix failed seq=%llu",
                 static_cast<unsigned long long>(seq));
    } else {
      util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                 "Metal 4 GPU tail failed seq=%llu present=%u ordinal=%llu",
                 static_cast<unsigned long long>(seq), present,
                 static_cast<unsigned long long>(ordinal));
    }
  } else if (gpuStart > 0.0 && gpuEnd > gpuStart) {
    const auto gpuNs = static_cast<std::uint64_t>((gpuEnd - gpuStart) * 1.0e9);
    queue->recordDirectWireGpuExecutionNs(gpuNs);
    if (recordPerf) {
      perf::countGpuCommandBufferTime(gpuNs);
    }
  }
  if (kind == CbCompletionKind::TailChunk) {
    queue->completeDirectWireChunk(seq, present, ordinal, ok && prefixLatchOk);
  }
}

bool MetalDirectBackendOps::flushPendingCommitBatch() noexcept {
  if (pendingCommitBatchCount_ == 0u) {
    return true;
  }
  auto* m4 = queue_.metal4();
  if (!m4) {
    abortPendingCommitBatch();
    return false;
  }
  const std::size_t count = pendingCommitBatchCount_;
  std::array<metal4::Metal4Context::BatchCommitEntry, kMaxBatchedSubCbs> entries{};
  std::uint64_t traceCbId = 0u;
  for (std::size_t i = 0u; i < count; ++i) {
    auto& item = pendingCommitBatch_[i];
    if (i + 1u < count && item.payload) {
      // Single Metal 4 commit feedback covers the whole batch; count GPU time
      // once on the batch tail so perf counters do not double-count.
      item.payload->recordPerf = false;
    }
    if (item.payload && item.payload->cbTraceId != 0u) {
      traceCbId = item.payload->cbTraceId;
    }
    entries[i] = metal4::Metal4Context::BatchCommitEntry{
        &item.recording, metal4::Metal4Context::CommitCompletionCallback{
                             &MetalDirectBackendOps::onCbCompleted, item.payload}};
  }
  queue_.commitResidencySetIfDirty();
  auto submitScope = submitTraceScope(traceCbId, &queue_);
  lastCommittedMetal4Seq_ = m4->commitCommandBuffers(
      std::span<const metal4::Metal4Context::BatchCommitEntry>(entries.data(), count),
      kNullObjHandle, 0.0, kNullObjHandle, 0u, /*serializeWithPrevious=*/false);
  if (lastCommittedMetal4Seq_ == 0u) {
    for (std::size_t i = 0u; i < count; ++i) {
      abandonGpuTrace(pendingCommitBatch_[i].payload);
      releaseCbCompletionPayload(pendingCommitBatch_[i].payload);
    }
  }
  for (std::size_t i = 0u; i < count; ++i) {
    pendingCommitBatch_[i] = {};
  }
  pendingCommitBatchCount_ = 0u;
  onCommandBufferCommitted();
  return lastCommittedMetal4Seq_ != 0u;
}

void MetalDirectBackendOps::abortPendingCommitBatch() noexcept {
  if (pendingCommitBatchCount_ == 0u) {
    return;
  }
  auto* m4 = queue_.metal4();
  for (std::size_t i = 0u; i < pendingCommitBatchCount_; ++i) {
    auto& item = pendingCommitBatch_[i];
    if (m4 && item.recording.valid()) {
      m4->abortCommandBuffer(item.recording);
    }
    if (item.payload) {
      for (const auto& c : item.payload->contributions) {
        c.scope->fail();
        for (std::size_t j = 0u; j < c.scope->count; ++j) {
          c.scope->results[j]->pending.fetch_sub(1, std::memory_order_release);
        }
      }
      if (!item.payload->visBuffers.empty() && item.payload->visPool) {
        returnVisibilityBuffersToPool(item.payload->visPool, std::move(item.payload->visBuffers));
      }
      if (!item.payload->inlineCopies.empty()) {
        unpinInlineStagingResidency(queue_.residencySet(), item.payload->inlineCopies);
      }
      abandonGpuTrace(item.payload);
      releaseCbCompletionPayload(item.payload);
    }
    item = {};
  }
  pendingCommitBatchCount_ = 0u;
}

bool MetalDirectBackendOps::commitOrphanActiveCommandBuffer() {
  if (pendingCommitBatchCount_ > 0u) {
    (void)flushPendingCommitBatch();
  }
  if (!activeMetal4_.valid()) {
    return true;
  }
  auto* m4 = queue_.metal4();
  if (!m4) {
    return false;
  }
  if (renderPassOpen_) {
    closeRenderPass();
  }
  closeComputeEncoder();
  if (!activeCbHasEncodedWork_ && cbInlineStagingCopies_.empty() && cbCompletionTokens_.empty() &&
      occlusionContributions_.empty() && cbVisibilityBuffers_.empty() &&
      timestampContributions_.empty() && cbTimestampHeaps_.empty()) {
    m4->abortCommandBuffer(activeMetal4_);
    return true;
  }
  auto* payload = acquireCbCompletionPayload(CbCompletionKind::OrphanBlit);
  payload->inlineCopies.swap(cbInlineStagingCopies_);
  cbInlineStagingCopies_.clear();
  payload->completionTokens.swap(cbCompletionTokens_);
  cbCompletionTokens_.clear();
  payload->visBuffers.swap(cbVisibilityBuffers_);
  cbVisibilityBuffers_.clear();
  activeCbVisibility_ = {};
  activeCbVisibilityNextSlot_ = 0;
  if (!payload->visBuffers.empty()) payload->visPool = visibilityPool_;
  payload->tsContributions.swap(timestampContributions_);
  timestampContributions_.clear();
  payload->stageSamples.swap(stageBoundarySamples_);
  stageBoundarySamples_.clear();
  payload->tsHeaps.swap(cbTimestampHeaps_);
  cbTimestampHeaps_.clear();
  activeCbTimestampHeap_ = nullptr;
  activeCbTimestampNextSlot_ = 0u;
  if (!payload->tsContributions.empty() || !payload->stageSamples.empty() ||
      !payload->tsHeaps.empty()) {
    payload->tsPool = timestampHeapPool_;
  }
  prepareGpuTrace(payload, 0u);
  retireUmaConstRingAtCbCommit(payload);
  // C36: tag orphan CB ring spans/segments with the monotonic orphan blit ID so
  // they are reclaimed as soon as this orphan CB finishes, even without chunks.
  const std::uint64_t orphanId = queue_.noteOrphanBlitSubmitted();
  retireCbRingSpansForOrphan(orphanId);
  activeCbInlineTextures_.clear();
  activeCbInlineBufferPatches_.clear();
  queue_.commitResidencySetIfDirty();
  auto submitScope = submitTraceScope(payload->cbTraceId, &queue_);
  lastCommittedMetal4Seq_ =
      m4->commitCommandBuffer(activeMetal4_, kNullObjHandle, 0.0,
                              metal4::Metal4Context::CommitCompletionCallback{
                                  &MetalDirectBackendOps::onCbCompleted, payload},
                              kNullObjHandle, 0u, /*serializeWithPrevious=*/false);
  if (lastCommittedMetal4Seq_ == 0u) {
    if (payload->asyncPresentRing) {
      payload->asyncPresentRing->completeSubmitted(
          payload->asyncPresentSlot, payload->asyncPresentSerial, payload->asyncPresentGeneration,
          /*ok=*/false);
    }
    queue_.completeOrphanBlit(false);
    abandonGpuTrace(payload);
    releaseCbCompletionPayload(payload);
  }
  activeCbTraceId_ = 0u;
  activeCbLastMemberSeq_ = 0u;
  activeCbHasEncodedWork_ = false;
  onCommandBufferCommitted();
  return true;
}

bool MetalDirectBackendOps::commitSubCommandBuffer(bool tail, std::uint64_t seq, bool present,
                                                   std::uint64_t ordinal) {
  if (failed_) return logDirectWireFailure(seq);
  if (tail && deferTailCommit_ && !present && !stagedPresentPending_) {
    deferredTailSeq_ = seq;
    return true;
  }
  const bool hasDeferredResources =
      !occlusionContributions_.empty() || !cbVisibilityBuffers_.empty() ||
      !timestampContributions_.empty() || !stageBoundarySamples_.empty() ||
      !cbTimestampHeaps_.empty() || !cbInlineStagingCopies_.empty() ||
      !cbCompletionTokens_.empty() || !activeCbInlineTextures_.empty() ||
      !activeCbInlineBufferPatches_.empty() || chunkPrefixFailed_ != nullptr;
  if (canElideZeroWorkTailCb(tail, present, stagedPresentPending_, renderPassOpen_,
                             activeCbHasEncodedWork_, pendingCommitBatchCount_ > 0u,
                             hasDeferredResources, queue_.hasPendingInitializerUploads(),
                             queue_.hasInFlightOrphanBlits(), hasPendingRingSpans())) {
    if (queue_.canAcceptZeroWorkElision(seq, lastSubmittedRealTailSeq_)) {
      if (auto* m4Elide = queue_.metal4(); m4Elide && activeMetal4_.valid()) {
        m4Elide->abortCommandBuffer(activeMetal4_);
        activeMetal4_ = {};
      }
      pendingZeroWorkElideSeq_ = seq;
      pendingZeroWorkElideDepSeq_ = lastSubmittedRealTailSeq_;
      activeCbTraceId_ = 0u;
      activeCbLastMemberSeq_ = 0u;
      deferredTailSeq_ = 0u;
      return true;
    }
  }
  if (renderPassOpen_) return logDirectWireFailure(seq);
  closeComputeEncoder();
  auto* m4 = queue_.metal4();
  if (!m4) return logDirectWireFailure(seq);
  if (!tail) {
    if (activeMetal4_.valid()) {
      auto* payload = acquireCbCompletionPayload(CbCompletionKind::MidChunk);
      payload->contributions.swap(occlusionContributions_);
      occlusionContributions_.clear();
      payload->visBuffers.swap(cbVisibilityBuffers_);
      cbVisibilityBuffers_.clear();
      activeCbVisibility_ = {};
      activeCbVisibilityNextSlot_ = 0;
      if (!payload->visBuffers.empty()) payload->visPool = visibilityPool_;
      payload->tsContributions.swap(timestampContributions_);
      timestampContributions_.clear();
      payload->stageSamples.swap(stageBoundarySamples_);
      stageBoundarySamples_.clear();
      payload->tsHeaps.swap(cbTimestampHeaps_);
      cbTimestampHeaps_.clear();
      activeCbTimestampHeap_ = nullptr;
      activeCbTimestampNextSlot_ = 0u;
      if (!payload->tsContributions.empty() || !payload->stageSamples.empty() ||
          !payload->tsHeaps.empty()) {
        payload->tsPool = timestampHeapPool_;
      }
      payload->inlineCopies.swap(cbInlineStagingCopies_);
      cbInlineStagingCopies_.clear();
      payload->completionTokens.swap(cbCompletionTokens_);
      cbCompletionTokens_.clear();
      if (!chunkPrefixFailed_) {
        chunkPrefixFailed_ = acquirePrefixFailLatch();
      }
      retainPrefixFailLatch(chunkPrefixFailed_);
      payload->prefixFailed = chunkPrefixFailed_;
      payload->recordPerf = countersEnabled_;
      payload->seq = seq;
      prepareGpuTrace(payload, seq);
      stampActiveCbInlineResources(seq);
      activeCbInlineTextures_.clear();
      activeCbInlineBufferPatches_.clear();
      retireUmaConstRingAtCbCommit(payload);
      retireCbRingSpans(seq, false, false);
      m4->endCommandBuffer(activeMetal4_);
      if (pendingCommitBatchCount_ >= kMaxBatchedSubCbs) {
        if (!flushPendingCommitBatch()) {
          m4->abortCommandBuffer(activeMetal4_);
          abandonGpuTrace(payload);
          releaseCbCompletionPayload(payload);
          return logDirectWireFailure(seq);
        }
      }
      pendingCommitBatch_[pendingCommitBatchCount_++] = PendingBatchCb{activeMetal4_, payload};
      activeMetal4_ = {};
      activeCbTraceId_ = 0u;
      activeCbLastMemberSeq_ = 0u;
      ++committedSubCbs_;
      activeCbHasEncodedWork_ = false;
      if (tracing::gpu_enabled() || pendingCommitBatchCount_ >= kMaxBatchedSubCbs) {
        if (!flushPendingCommitBatch()) {
          return logDirectWireFailure(seq);
        }
      }
    }
    return true;
  }
  // Keep Present in its own Metal 4 CB whenever drawable sync is required so
  // `[q waitForDrawable:]` / `[q signalDrawable:]` never wraps multi-pass
  // scene/upload work on Apple Silicon Metal 4 (PresentCbSplit). When the
  // target is an async ring private slot or offscreen output (no drawable
  // sync), coalesce scene + present into one CB (Opt 2).
  Presenter::Metal4PresentOutput presentOut{};
  if (stagedPresentPending_) {
    publishDrawCounters();
    auto& desc = stagedPresentPayload_;
    std::shared_ptr<Presenter> presenter = queue_.lookupPresenter(desc.presentId);
    const bool canCoalesce =
        canCoalescePresentMetal4(queue_.pool(), presenter.get(), desc, desc.sourceSurface, m4);
    const bool splitSceneCb = pipeline::generated::shouldSplitPresentCommandBuffer(
        activeMetal4_.valid() && activeCbHasEncodedWork_, canCoalesce);
    if (splitSceneCb) {
      if (!commitSubCommandBuffer(false, seq, false, 0)) {
        return false;
      }
      if (pendingCommitBatchCount_ > 0u && !flushPendingCommitBatch()) {
        return logDirectWireFailure(seq);
      }
    }
    Presenter::PreparedMetal4Present prepared{};
    (void)preparePresentMetal4(m4, queue_.pool(), presenter.get(), desc, desc.sourceSurface, seq,
                               prepared);
    // Fail-closed guard: if preparation fell back to a sync CAMetalDrawable
    // after we skipped splitting, commit the scene CB before opening Present CB
    // so `[q waitForDrawable:]` still never wraps multi-pass scene work.
    if (!splitSceneCb && prepared.needsDrawableSync()) {
      if (activeMetal4_.valid() && activeCbHasEncodedWork_) {
        if (!commitSubCommandBuffer(false, seq, false, 0)) {
          prepared.cancelUnusedAsyncSlot();
          return false;
        }
      }
      if (pendingCommitBatchCount_ > 0u && !flushPendingCommitBatch()) {
        prepared.cancelUnusedAsyncSlot();
        return logDirectWireFailure(seq);
      }
    }
    if (!ensureActiveCommandBuffer()) {
      prepared.cancelUnusedAsyncSlot();
      return logDirectWireFailure(seq);
    }
    closeComputeEncoder();
    queue_.notePresentDequeued(seq);
    const auto uploadPresentGammaBytes = [](void* ud, const void* data,
                                            std::size_t bytes) noexcept -> std::uint64_t {
      auto* self = static_cast<MetalDirectBackendOps*>(ud);
      if (!self || !data || bytes == 0u) return 0u;
      metal_base::MtlBufferRef buf{};
      std::uint64_t off = 0u;
      std::byte* ptr = nullptr;
      if (!self->reserveConstBump(bytes, 16u, bytes, buf, off, ptr) || !ptr) {
        return 0u;
      }
      std::memcpy(ptr, data, bytes);
      return self->constRing_.gpuAddress + off;
    };
    const Presenter::UploadBytesCallback uploadBytes{uploadPresentGammaBytes, this};
    const std::uint64_t presentSrcOwningId =
        desc.sourceSurface ? resolveOwningTextureId(desc.sourceSurface) : 0u;
    const bool planForBlit = presentSrcOwningId != 0u &&
                             canAttemptPresentBlitMetal4(queue_.pool(), presenter.get(), desc,
                                                         desc.sourceSurface, prepared.useAsyncRing);
    Presenter::Metal4PresentSync presentSync{};
    presentSync.allowBlit = planForBlit;
    CbBarrierPlan blitPlan{};
    CbBarrierPlan renderPlan{};
    auto populateStageSync = [&](const CbBarrierPlan& plan,
                                 Presenter::Metal4PresentStageSync& dst) noexcept {
      dst.needsBarrier = plan.waitNeeded;
      dst.needsDeviceVisibility = plan.needsDeviceVisibility;
      for (std::uint8_t fi = 0u; fi < plan.fenceWaitCount && fi < dst.waitFences.size(); ++fi) {
        const std::uint8_t slot = plan.fenceWaits[fi].fenceSlot;
        if (slot < fencePool_.size() && fencePool_[slot]) {
          dst.waitFences[dst.fenceCount++] = fencePool_[slot].get();
        } else {
          dst.needsBarrier = true;
          dst.needsDeviceVisibility = true;
        }
      }
    };
    if (presentSrcOwningId != 0u) {
      // Peek BOTH Blit and RenderPass barrier plans without mutating tracker
      // watermarks up front; commit only the path that actually encoded so
      // PresentBlit4 -> Present4 fallback or nil-drawable skips never drop
      // barriers or corrupt cross-stage watermarks (A7-P1-M1).
      if (planForBlit) {
        blitPlan = cbHazardTracker_.planBlit(presentSrcOwningId, 0u, true,
                                             CbHazardTracker::kAllSubresourcesMask,
                                             CbHazardTracker::kAllSubresourcesMask,
                                             /*advanceWatermarks=*/false);
        populateStageSync(blitPlan, presentSync.blit);
      }
      renderPlan = cbHazardTracker_.planRenderPass(
          {}, std::span<const std::uint64_t>(&presentSrcOwningId, 1u), false, false, {},
          /*advanceWatermarks=*/false);
      populateStageSync(renderPlan, presentSync.render);
      if (cbHazardTracker_.fencePoolEnabled()) {
        const std::uint8_t nextSlot = static_cast<std::uint8_t>(
            (cbHazardTracker_.currentEpoch() + 1u) & (CbHazardTracker::kFencePoolSize - 1u));
        if (nextSlot < fencePool_.size() && fencePool_[nextSlot]) {
          presentSync.updateFence = fencePool_[nextSlot].get();
        }
      }
    } else {
      const bool anyFence = cbHazardTracker_.anyFenceUpdated();
      presentSync.blit.needsBarrier = anyFence;
      presentSync.blit.needsDeviceVisibility = anyFence;
      presentSync.render.needsBarrier = anyFence;
      presentSync.render.needsDeviceVisibility = anyFence;
    }
    const bool presentEncoded = encodePreparedPresentMetal4(
        activeMetal4_, m4, presenter.get(), desc, prepared, presentSync, uploadBytes, presentOut);
    if (presentSrcOwningId != 0u && !presentOut.skipped && (presentEncoded || presentOut.encoded)) {
      if (presentOut.usedMetalFx) {
        cbHazardTracker_.commitBarrierPlan(renderPlan);
        cbHazardTracker_.recordBlit(presentSrcOwningId, 0u, /*emitFence=*/presentOut.fenceUpdated);
        cbHazardTracker_.recordRenderPass(
            {}, std::span<const std::uint64_t>(&presentSrcOwningId, 1u), false, false,
            /*emitFence=*/false);
      } else if (presentOut.usedBlit) {
        cbHazardTracker_.commitBarrierPlan(blitPlan);
        cbHazardTracker_.recordBlit(presentSrcOwningId, 0u, /*emitFence=*/presentOut.fenceUpdated);
        if (presentOut.usedMirrorRender) {
          cbHazardTracker_.commitBarrierPlan(renderPlan);
          cbHazardTracker_.recordRenderPass(
              {}, std::span<const std::uint64_t>(&presentSrcOwningId, 1u), false, false,
              /*emitFence=*/false);
        }
      } else {
        cbHazardTracker_.commitBarrierPlan(renderPlan);
        cbHazardTracker_.recordRenderPass(
            {}, std::span<const std::uint64_t>(&presentSrcOwningId, 1u), false, false,
            /*emitFence=*/presentOut.fenceUpdated);
      }
      if (loweringTrace_) {
        emitTraceBarrierPlan(presentOut.usedBlit ? blitPlan : renderPlan);
      }
    }
    if (loweringTrace_) {
      const std::uint64_t presentSrcSm =
          desc.sourceSurface ? resolveSurfaceSubresourceMask(desc.sourceSurface) : 0u;
      loweringTrace_->recordPresent(stagedPresentOpId_, presentSrcOwningId, stagedPresentAutoDs_,
                                    stagedPresentDiscardBb_, stagedPresentDiscardDs_,
                                    tbdrFirstSubBit(presentSrcSm), presentSrcSm);
    }
    if (!activeMetal4_.auxFsTable) bindingShadow_.invalidateAuxFsSlot0(true);
    if (perf::enabled() && perf::frameSamplingEnabled()) {
      static thread_local const MetalDirectBackendOps* lastOps = nullptr;
      static thread_local bool hasPrev = false;
      static thread_local perf::CounterSnapshot prev{};
      if (lastOps != this) {
        lastOps = this;
        hasPrev = false;
      }
      const auto curr = perf::snapshot();
      if (hasPrev) perf::emitFrameDelta(ordinal, prev, curr);
      prev = curr;
      hasPrev = true;
    }
    stagedPresentPending_ = false;
  } else {
    if (!ensureActiveCommandBuffer()) return logDirectWireFailure(seq);
    closeComputeEncoder();
  }
  auto* payload = acquireCbCompletionPayload(CbCompletionKind::TailChunk);
  payload->contributions.swap(occlusionContributions_);
  occlusionContributions_.clear();
  payload->visBuffers.swap(cbVisibilityBuffers_);
  cbVisibilityBuffers_.clear();
  activeCbVisibility_ = {};
  activeCbVisibilityNextSlot_ = 0;
  if (!payload->visBuffers.empty()) payload->visPool = visibilityPool_;
  payload->tsContributions.swap(timestampContributions_);
  timestampContributions_.clear();
  payload->stageSamples.swap(stageBoundarySamples_);
  stageBoundarySamples_.clear();
  payload->tsHeaps.swap(cbTimestampHeaps_);
  cbTimestampHeaps_.clear();
  activeCbTimestampHeap_ = nullptr;
  activeCbTimestampNextSlot_ = 0u;
  if (!payload->tsContributions.empty() || !payload->stageSamples.empty() ||
      !payload->tsHeaps.empty()) {
    payload->tsPool = timestampHeapPool_;
  }
  payload->prefixFailed = chunkPrefixFailed_;
  chunkPrefixFailed_ = nullptr;
  payload->inlineCopies.swap(cbInlineStagingCopies_);
  cbInlineStagingCopies_.clear();
  payload->completionTokens.swap(cbCompletionTokens_);
  cbCompletionTokens_.clear();
  payload->recordPerf = countersEnabled_;
  payload->seq = seq;
  payload->present = present;
  payload->ordinal = ordinal;
  if (presentOut.usedAsyncLatestFrame && presentOut.asyncRing) {
    payload->asyncPresentRing = std::move(presentOut.asyncRing);
    payload->asyncPresentSlot = presentOut.asyncSlot;
    payload->asyncPresentSerial = presentOut.asyncSerial;
    payload->asyncPresentGeneration = presentOut.asyncGeneration;
  }
  prepareGpuTrace(payload, seq);
  stampActiveCbInlineResources(seq);
  activeCbInlineTextures_.clear();
  activeCbInlineBufferPatches_.clear();
  retireUmaConstRingAtCbCommit(payload);
  retireCbRingSpans(seq, true, false);
  if (presentOut.drawable.handle == kNullObjHandle && !tracing::gpu_enabled()) {
    m4->endCommandBuffer(activeMetal4_);
    if (pendingCommitBatchCount_ >= kMaxBatchedSubCbs) {
      if (!flushPendingCommitBatch()) {
        m4->abortCommandBuffer(activeMetal4_);
        if (payload->asyncPresentRing) {
          payload->asyncPresentRing->completeSubmitted(
              payload->asyncPresentSlot, payload->asyncPresentSerial,
              payload->asyncPresentGeneration, /*ok=*/false);
        }
        abandonGpuTrace(payload);
        releaseCbCompletionPayload(payload);
        return logDirectWireFailure(seq);
      }
    }
    pendingCommitBatch_[pendingCommitBatchCount_++] = PendingBatchCb{activeMetal4_, payload};
    activeMetal4_ = {};
    activeCbTraceId_ = 0u;
    activeCbLastMemberSeq_ = 0u;
    activeCbHasEncodedWork_ = false;
    deferredTailSeq_ = 0;
    ++committedSubCbs_;
    const bool batchOk = flushPendingCommitBatch();
    if (batchOk && seq > lastSubmittedRealTailSeq_) {
      lastSubmittedRealTailSeq_ = seq;
    }
    return batchOk;
  }
  if (pendingCommitBatchCount_ > 0u && !flushPendingCommitBatch()) {
    m4->abortCommandBuffer(activeMetal4_);
    if (payload->asyncPresentRing) {
      payload->asyncPresentRing->completeSubmitted(
          payload->asyncPresentSlot, payload->asyncPresentSerial, payload->asyncPresentGeneration,
          /*ok=*/false);
    }
    abandonGpuTrace(payload);
    releaseCbCompletionPayload(payload);
    return logDirectWireFailure(seq);
  }
  queue_.commitResidencySetIfDirty();
  auto submitScope = submitTraceScope(payload->cbTraceId, &queue_);
  lastCommittedMetal4Seq_ = m4->commitCommandBuffer(
      activeMetal4_, presentOut.drawable.handle, presentOut.minPresentDuration,
      metal4::Metal4Context::CommitCompletionCallback{&MetalDirectBackendOps::onCbCompleted,
                                                      payload},
      kNullObjHandle, 0u, /*serializeWithPrevious=*/false, presentOut.presentAtTime);
  if (lastCommittedMetal4Seq_ == 0u) {
    if (payload->asyncPresentRing) {
      payload->asyncPresentRing->completeSubmitted(
          payload->asyncPresentSlot, payload->asyncPresentSerial, payload->asyncPresentGeneration,
          /*ok=*/false);
    }
    queue_.completeDirectWireChunk(0, false, 0, false);
    abandonGpuTrace(payload);
    releaseCbCompletionPayload(payload);
  } else if (seq > lastSubmittedRealTailSeq_) {
    lastSubmittedRealTailSeq_ = seq;
  }
  activeCbTraceId_ = 0u;
  activeCbLastMemberSeq_ = 0u;
  activeCbHasEncodedWork_ = false;
  onCommandBufferCommitted();
  deferredTailSeq_ = 0;
  ++committedSubCbs_;
  return true;
}

bool MetalDirectBackendOps::drainCommittedPrefixFence() {
  if (renderPassOpen_) closeRenderPass();
  closeComputeEncoder();
  abortPendingCommitBatch();
  bindingShadow_.resetPass();
  deferredTailSeq_ = 0;
  deferTailCommit_ = false;
  lastSubmittedRealTailSeq_ = 0;
  pendingZeroWorkElideSeq_ = 0u;
  pendingZeroWorkElideDepSeq_ = 0u;
  for (const auto& c : occlusionContributions_) {
    c.scope->fail();
    for (std::size_t i = 0; i < c.scope->count; ++i)
      c.scope->results[i]->pending.fetch_sub(1, std::memory_order_release);
  }
  occlusionContributions_.clear();
  stageBoundarySamples_.clear();
  activePassStageHeap_ = nullptr;
  activePassStageStartSlot_ = 0u;
  activePassStageId_ = 0u;
  activeComputeStageHeap_ = nullptr;
  activeComputeStageStartSlot_ = 0u;
  activeComputeStageId_ = 0u;
  unpinInlineStagingResidency(queue_.residencySet(), cbInlineStagingCopies_);
  cbCompletionTokens_.clear();
  activeCbInlineTextures_.clear();
  activeCbInlineBufferPatches_.clear();
  cbVisibilityBuffers_.clear();
  activeCbVisibility_ = {};
  activeCbVisibilityNextSlot_ = 0;
  if (auto* m4 = queue_.metal4()) {
    m4->abortCommandBuffer(activeMetal4_);
    activeCbHasEncodedWork_ = false;
    resetQueueHazardState();
    if (chunkPrefixFailed_) {
      releasePrefixFailLatch(chunkPrefixFailed_);
      chunkPrefixFailed_ = nullptr;
    }
    retireCbRingSpans(0u, false, true);
    m4->waitUntilIdle();
    releaseUmaConstRingOnDrain();
    return true;
  }
  return false;
}

}  // namespace dxmt9::direct_wire
