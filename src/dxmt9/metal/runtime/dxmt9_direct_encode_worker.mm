// @formal-binding: domain=direct_wire lean=Dxmt9State.BindingShadow tla=formal/tla/direct_wire/DirectWireFailStopRecovery.tla
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "config/runtime_config.hpp"
#include "dxmt9/assert.hpp"
#include "log/log.hpp"
#include "metal/abi/dxmt9_deferred_cb_policy.hpp"
#include "metal/abi/dxmt9_direct_wire_query_adapter.hpp"
#include "metal/abi/dxmt9_progress_ledger.hpp"
#include "metal/abi/dxmt9_query_policy.hpp"
#include "metal/encoder/dxmt9_direct_metal_backend_internal.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal/tbdr/dxmt9_cross_validator_client.hpp"
#include "metal/tbdr/dxmt9_tbdr_lowering_trace.hpp"
#include "metal/tbdr/dxmt9_tbdr_validator_client.hpp"
#include "metal_base/dxmt9_metal_direct.hpp"
#include "metal_base/dxmt9_metal_labels.hpp"
#include "perf/dxmt9_flight_recorder.hpp"
#include "perf/dxmt9_perf_counters.hpp"
#include "resources/policy/dxmt9_buffer_use_batch.hpp"
#include "tracing/dxmt9_trace_bindings.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <pthread.h>
#include <span>

namespace dxmt9 {

namespace {

bool encodeInlineTextureTrampoline(void* encoderCtx, core::TextureHandle handle,
                                   std::uint32_t level, std::uint32_t width, std::uint32_t height,
                                   std::uint32_t depth, std::uint32_t pitch,
                                   std::uint32_t slicePitch, const std::uint8_t* bytes,
                                   std::size_t byteCount) noexcept {
  auto* ops = static_cast<direct_wire::MetalDirectBackendOps*>(encoderCtx);
  return ops != nullptr &&
         ops->encodeInlineTextureUpload(handle, level, width, height, depth, pitch, slicePitch,
                                        std::span<const std::uint8_t>(bytes, byteCount));
}

}  // namespace

void CommandQueue::runDirectWireEncodeLoop() {
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  auto encoderStorage = std::make_unique<direct_wire::DirectMetalEncoder>();
  auto& encoder = *encoderStorage;
  encoder.state().bindToCurrentThread();
  perf::PresentWork sample{};
  auto* const work = perf::enabled() && perf::frameSamplingEnabled() ? &sample : nullptr;
  perf::PresentWorkScope workScope(work);
  auto opsStorage = std::make_unique<direct_wire::MetalDirectBackendOps>(*this);
  auto& ops = *opsStorage;
  ops.bindEncodeState(&encoder.state());
  const auto certifyMode = direct_wire::runtimeTbdrCertifyMode();
  const auto crossCertifyMode = direct_wire::runtimeCrossCertifyMode();
  const bool anyCertify = certifyMode != direct_wire::RuntimeTbdrCertifyMode::Off ||
                          crossCertifyMode != direct_wire::RuntimeCrossCertifyMode::Off;
  direct_wire::TbdrLoweringSession certifySession{};
  direct_wire::RuntimeCrossCertifyCapture crossCertifyCapture{};
  const auto certifyAndResetSession = [&]() {
    if (!anyCertify || certifySession.empty()) {
      return;
    }
    ops.setLoweringTrace(nullptr);
    ops.setCrossCertifyCapture(nullptr);
    certifySession.finalizeLiveOut();
    const std::string traceText = direct_wire::serializeLoweringTraceV1(certifySession.trace);
    if (certifyMode != direct_wire::RuntimeTbdrCertifyMode::Off) {
      const auto verdict = direct_wire::certifyRuntimeTbdrLoweringTrace(traceText);
      if (!verdict.valid) {
        util::logf(util::LogLevel::Error, "dxmt9-tbdr-certify", "TBDR lowering REJECT: %s",
                   verdict.reason.c_str());
        if (certifyMode == direct_wire::RuntimeTbdrCertifyMode::Strict) {
          std::abort();
        }
      }
    }
    if (crossCertifyMode != direct_wire::RuntimeCrossCertifyMode::Off &&
        !crossCertifyCapture.empty()) {
      (void)direct_wire::certifyRuntimeCrossSession(crossCertifyCapture, traceText,
                                                    crossCertifyMode);
    }
    certifySession.reset();
    crossCertifyCapture.reset();
  };
  direct_wire::DirectQueueItem item;
  std::vector<core::Handle> markBufs, markTexs, markSurfs;
  resources::BufferUseStampBatch markSnaps;
  std::uint64_t firstDeferredSeq = 0, lastDeferredSeq = 0, lastCommittedPresentOrdinal = 0;
  std::uint32_t chunksInOpenCb = 0, passesInOpenCb = 0, inPassQueriesInOpenCb = 0;
  constexpr std::uint32_t kMaxChunksPerCb = direct_wire::kDeferredCbMaxChunks;
  constexpr std::uint32_t kMaxPassesPerCb = direct_wire::kDeferredCbMaxPasses;
  constexpr std::uint32_t kMaxGpuInFlightPresents = 2u;
  constexpr std::uint32_t kMaxInPassQueriesPerCb = direct_wire::kDeferredCbMaxInPassQueries;
  const auto retireFailed = [&](std::uint64_t first) {
    directEncodeQueue_.markFailedPrefixDrainedFrom(first);
    const auto progress = directEncodeQueue_.progress();
    directEncodeQueue_.advanceWaterlineAndRetire(progress.completedSeqId,
                                                 progress.presentCompletedSeqId);
  };
  const auto flushDeferred = [&]() -> bool {
    if (!lastDeferredSeq) {
      passesInOpenCb = 0;
      if (!ops.hasActiveCommandBuffer()) {
        if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
          {
            std::lock_guard lock(completionMutex_);
          }
          presentCompletedCv_.notify_all();
        }
        return true;
      }
      if (encoder.state().passOpen && !ops.hasOpenRenderPass()) {
        encoder.noteExternalRenderPassClosed();
      } else if (encoder.state().passOpen) {
        (void)encoder.finishDeferredPass(ops,
                                         direct_wire::DirectDeferredCloseRequest{
                                             .reason = direct_wire::DeferredCloseReason::OrphanCb});
        if (const auto deferredStencilElided = ops.takeDeferredUnwrittenStencilElided()) {
          passLoweringUnwrittenStencilElided_.fetch_add(deferredStencilElided,
                                                        std::memory_order_relaxed);
        }
      }
      const bool committed = ops.commitOrphanActiveCommandBuffer();
      orphanCbActive_.store(false, std::memory_order_release);
      {
        std::lock_guard lock(completionMutex_);
      }
      presentCompletedCv_.notify_all();
      return committed;
    }
    if (work) ++work->deferredFlushes;
    const auto first = firstDeferredSeq;
    const auto committedSeq = lastDeferredSeq;
    bool deferredOpenedPass = false;
    const bool resetPending = directEncodeResetPending_.load(std::memory_order_acquire);
    const auto loweringMode = passLoweringMode();
    std::array<direct_wire::ChunkLookaheadView, 12> deferredLookahead{};
    std::span<const direct_wire::ChunkLookaheadView> deferredLookaheadSpan{};
    if (direct_wire::shouldPollDeferredCloseLookahead(direct_wire::DeferredCloseReason::NormalFlush,
                                                      loweringMode, encoder.state(),
                                                      resetPending)) {
      (void)directEncodeQueue_.pollSharedCommandIngest();
      const std::size_t laCount =
          directEncodeQueue_.peekQueuedWireChunkLookahead(deferredLookahead);
      deferredLookaheadSpan =
          std::span<const direct_wire::ChunkLookaheadView>(deferredLookahead.data(), laCount);
    }
    direct_wire::DirectDeferredCloseStats deferredCloseStats{};
    const bool passOk =
        encoder.finishDeferredPass(ops,
                                   direct_wire::DirectDeferredCloseRequest{
                                       .reason = direct_wire::DeferredCloseReason::NormalFlush,
                                       .passLoweringMode = loweringMode,
                                       .resetPending = resetPending,
                                       .freshLookaheadChunks = deferredLookaheadSpan},
                                   &deferredOpenedPass, &deferredCloseStats);
    if (deferredCloseStats.discardedColorStores != 0u) {
      passLoweringDiscardedColor_.fetch_add(deferredCloseStats.discardedColorStores,
                                            std::memory_order_relaxed);
    }
    if (deferredCloseStats.discardedDepthStores != 0u) {
      passLoweringDiscardedDepth_.fetch_add(deferredCloseStats.discardedDepthStores,
                                            std::memory_order_relaxed);
    }
    if (deferredCloseStats.discardedStencilStores != 0u) {
      passLoweringDiscardedStencil_.fetch_add(deferredCloseStats.discardedStencilStores,
                                              std::memory_order_relaxed);
    }
    if (const auto deferredStencilElided = ops.takeDeferredUnwrittenStencilElided()) {
      passLoweringUnwrittenStencilElided_.fetch_add(deferredStencilElided,
                                                    std::memory_order_relaxed);
    }
    if (deferredOpenedPass) {
      passLoweringOpenedPasses_.fetch_add(1u, std::memory_order_relaxed);
    }
    if (passOk) {
      // W0.5: certify the closed TBDR lowering session BEFORE submitting the CB
      // to Metal so Strict rejection aborts prior to GPU commit (Log mode still
      // proceeds normally to commit and advance waterlines).
      certifyAndResetSession();
    } else if (anyCertify && !certifySession.empty()) {
      ops.setLoweringTrace(nullptr);
      ops.setCrossCertifyCapture(nullptr);
      certifySession.reset();
      crossCertifyCapture.reset();
    }
    const bool ok = passOk && ops.flushDeferredTail(lastDeferredSeq);
    firstDeferredSeq = lastDeferredSeq = 0;
    chunksInOpenCb = passesInOpenCb = inPassQueriesInOpenCb = 0;
    if (!passOk || !ok) {
      if (ops.drainCommittedPrefixFence()) retireFailed(first);
      completeDirectWireChunk(0, false, 0, false);
      return false;
    }
    directEncodeQueue_.markSeqCommitted(committedSeq);
    std::uint64_t elidedSeq = 0u;
    std::uint64_t elidedDep = 0u;
    if (ops.takePendingZeroWorkElision(elidedSeq, elidedDep)) {
      if (!completeOrPiggybackZeroWorkSeq(elidedSeq, elidedDep)) {
        completeDirectWireChunk(0, false, 0, false);
        return false;
      }
    }
    return true;
  };
  auto flushDeferredTrampoline = [](void* ctx) -> bool {
    return (*static_cast<const decltype(flushDeferred)*>(ctx))();
  };
  struct EncodeThreadScope {
    CommandQueue* self;
    EncodeThreadScope(CommandQueue* q, bool (*fn)(void*), void* ctx) noexcept : self(q) {
      self->encodeThreadFlushFn_ = fn;
      self->encodeThreadFlushCtx_ = ctx;
      self->directEncodeThreadToken_.store(reinterpret_cast<std::uintptr_t>(::pthread_self()),
                                           std::memory_order_release);
    }
    ~EncodeThreadScope() noexcept {
      self->directEncodeThreadToken_.store(0u, std::memory_order_release);
      self->encodeThreadFlushFn_ = nullptr;
      self->encodeThreadFlushCtx_ = nullptr;
    }
  } encodeThreadScope(this, flushDeferredTrampoline,
                      const_cast<void*>(static_cast<const void*>(&flushDeferred)));
  while (true) {
    const auto dequeueStart = perf::PresentWork::start(work);
    if (lastDeferredSeq != 0 || ops.hasActiveCommandBuffer()) {
      const std::uint32_t waitTimeoutMs =
          direct_wire::deferredCbWaitTimeoutMs(lastDeferredSeq != 0u, ops.hasOpenRenderPass());
      const auto dq = directEncodeQueue_.dequeueNextWireChunkForDeferred(
          item, std::chrono::milliseconds(waitTimeoutMs), lastDeferredSeq);
      if (work) {
        work->dequeueNs += perf::PresentWork::elapsedNs(dequeueStart);
        if (dq == direct_wire::DequeueStatus::Timeout) ++work->timeoutFlushes;
      }
      if (dq == direct_wire::DequeueStatus::FlushRequested ||
          dq == direct_wire::DequeueStatus::Timeout) {
        if (!flushDeferred()) return;
        continue;
      }
      if (dq == direct_wire::DequeueStatus::Stopped) {
        (void)flushDeferred();
        break;
      }
    } else {
      if (!directEncodeQueue_.dequeueNext(item, true)) break;
      if (work) work->dequeueNs += perf::PresentWork::elapsedNs(dequeueStart);
    }
    if (directEncodeResetPending_.exchange(false, std::memory_order_acq_rel)) {
      if (!flushDeferred()) return;
      certifyAndResetSession();
      direct_wire::DirectEncodeDefaults defaults;
      {
        std::lock_guard lock(mutex_);
        defaults = directEncodeDefaults_;
      }
      if (defaults.preserveNonTargetState) {
        encoder.state().applyResetExDefaults(defaults);
      } else {
        encoder.resetState();
        encoder.state().applyDefaults(defaults);
      }
    }
    bool succeeded = false;
    std::uint64_t encodedSeq = 0;
    if (auto* upload = std::get_if<direct_wire::DirectBufferUploadTask>(&item.payload)) {
      bool valid = true;
      for (const auto& c : upload->copies) {
        if (c.srcOffset > upload->ringCapacity || c.size > upload->ringCapacity - c.srcOffset ||
            (c.size != 0u && (!c.dst || !upload->ringData))) {
          valid = false;
          break;
        }
        if (c.size != 0u) {
          std::memcpy(c.dst, upload->ringData + c.srcOffset, c.size);
        }
      }
      if (valid) {
        upload->replayToken.release();
        if (upload->ringHeader && upload->advanceConsumerCursor != d3d9::kSharedUploadNoAdvance) {
          if (upload->consumerTracker) {
            upload->consumerTracker->completeNonDeferredUpload(upload->advanceConsumerCursor,
                                                               upload->ringHeader);
          } else {
            std::uint64_t prev =
                __atomic_load_n(&upload->ringHeader->consumerCursor, __ATOMIC_RELAXED);
            while (upload->advanceConsumerCursor > prev &&
                   !__atomic_compare_exchange_n(&upload->ringHeader->consumerCursor, &prev,
                                                upload->advanceConsumerCursor, /*weak=*/true,
                                                __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            }
          }
        }
        succeeded = true;
      } else {
        if (upload->ringHeader) {
          __atomic_store_n(&upload->ringHeader->failStop, 1u, __ATOMIC_RELEASE);
        }
        succeeded = false;
      }
    } else if (auto* texUpload = std::get_if<direct_wire::DirectTextureUploadTask>(&item.payload)) {
      if (texUpload->inlineApplyFn) {
        if (anyCertify && !certifySession.empty()) {
          if (encoder.state().passOpen &&
              !encoder.finishDeferredPass(
                  ops, direct_wire::DirectDeferredCloseRequest{
                           .reason = direct_wire::DeferredCloseReason::CertifyBoundary})) {
            ops.setLoweringTrace(nullptr);
            ops.setCrossCertifyCapture(nullptr);
            certifySession.reset();
            crossCertifyCapture.reset();
            completeDirectWireChunk(0, false, 0, false);
            return;
          }
          certifyAndResetSession();
          ops.setLoweringTrace(nullptr);
          ops.setCrossCertifyCapture(nullptr);
        }
        succeeded =
            texUpload->inlineApplyFn(texUpload->applyCtx, &encodeInlineTextureTrampoline, &ops);
        if (encoder.state().passOpen && !ops.hasOpenRenderPass()) {
          encoder.noteExternalRenderPassClosed();
        }
        if (succeeded && ops.hasActiveCommandBuffer()) {
          // Bound coalesced inline uploads per CB so level-loading storms (1000+
          // textures) flush incrementally instead of exceeding the GPU watchdog.
          ++passesInOpenCb;
          if (lastDeferredSeq == 0) {
            orphanCbActive_.store(true, std::memory_order_release);
          }
          if (passesInOpenCb >= kMaxPassesPerCb) {
            if (!flushDeferred()) return;
          }
        }
      } else {
        if (!flushDeferred()) return;
        succeeded = texUpload->applyFn && texUpload->applyFn(texUpload->applyCtx);
      }
      if (!succeeded && texUpload->recoverOnFailStopFn != nullptr) {
        std::lock_guard lock(failedTexUploadsMutex_);
        failedTexUploads_.push_back(std::move(*texUpload));
      }
    } else if (auto* bufPatch = std::get_if<direct_wire::DirectBufferPatchTask>(&item.payload)) {
      if (anyCertify && !certifySession.empty()) {
        if (encoder.state().passOpen &&
            !encoder.finishDeferredPass(
                ops, direct_wire::DirectDeferredCloseRequest{
                         .reason = direct_wire::DeferredCloseReason::CertifyBoundary})) {
          ops.setLoweringTrace(nullptr);
          ops.setCrossCertifyCapture(nullptr);
          certifySession.reset();
          crossCertifyCapture.reset();
          completeDirectWireChunk(0, false, 0, false);
          return;
        }
        certifyAndResetSession();
        ops.setLoweringTrace(nullptr);
        ops.setCrossCertifyCapture(nullptr);
      }
      succeeded = bufPatch->payload != nullptr &&
                  ops.encodeInlineBufferPatch(bufPatch->buffer, bufPatch->dstMetalHandle,
                                              bufPatch->dstSubOffset, bufPatch->dstOffset,
                                              bufPatch->payload->slices, bufPatch->payload->bytes,
                                              bufPatch->completionToken);
      if (encoder.state().passOpen && !ops.hasOpenRenderPass()) {
        encoder.noteExternalRenderPassClosed();
      }
      if (succeeded && ops.hasActiveCommandBuffer()) {
        ++passesInOpenCb;
        if (lastDeferredSeq == 0) {
          orphanCbActive_.store(true, std::memory_order_release);
        }
        if (passesInOpenCb >= kMaxPassesPerCb) {
          if (!flushDeferred()) return;
        }
      } else if (!succeeded && bufPatch->buffer && bufPatch->payload &&
                 !bufPatch->payload->slices.empty() && !bufPatch->payload->bytes.empty()) {
        // Keep completionToken alive until post-waitUntilIdle Reset recovery
        // applies the patch slices to CPU backing (never race live GPU blits).
        std::lock_guard lock(failedBufferPatchesMutex_);
        failedBufferPatches_.push_back(std::move(*bufPatch));
      }
    } else {
      ops.syncSharedConstRingBinding();
      auto& chunk = std::get<direct_wire::ValidatedWireChunk>(item.payload);
      tracing::TraceScope encodeTrace;
      if (tracing::enabled()) {
        encodeTrace =
            tracing::TraceScope(static_cast<std::uint8_t>(tracing::Category::Encode),
                                static_cast<std::uint16_t>(tracing::EventId::EncodeBegin),
                                static_cast<std::uint16_t>(tracing::EventId::EncodeEnd), 0u,
                                chunk.chunkSeqId, tracing::owner_id(&directEncodeQueue_));
      }
      // Stamp before encoding can commit a tail CB and race its completion.
      // Captured backings, not the producer's possibly rotated active backing,
      // own versioned uses (ProducerMarkReclaim / SeqIdSafety).
      markBufs.clear();
      markTexs.clear();
      markSurfs.clear();
      markSnaps.clear();
      auto hasSnapshot = [&](core::Handle h) noexcept -> bool {
        if (chunk.bufferSnapshots.empty()) return false;
        const auto it =
            std::lower_bound(chunk.bufferSnapshots.begin(), chunk.bufferSnapshots.end(), h.value,
                             [](const direct_wire::DirectWireBufferSnapshot& s, std::uint64_t val) {
                               return s.buffer.value < val;
                             });
        return it != chunk.bufferSnapshots.end() && it->buffer == h;
      };
      for (const auto& ref : chunk.handles) {
        switch (ref.kind) {
          case D9C_CHUNK_HANDLE_KIND_BUFFER:
            if (!hasSnapshot(ref.handle)) {
              markBufs.push_back(ref.handle);
            }
            break;
          case D9C_CHUNK_HANDLE_KIND_TEXTURE:
            markTexs.push_back(ref.handle);
            break;
          case D9C_CHUNK_HANDLE_KIND_SURFACE:
            markSurfs.push_back(ref.handle);
            break;
          default:
            break;
        }
      }
      // Inherited bindings (notably implicit swapchain defaults and sticky
      // streams/index/textures) need not appear in this chunk's handle table.
      // Stamp before any tail commits so unretained CBs cannot observe a GC'd
      // backing while open or in flight.
      for (const auto& stream : encoder.state().streams) {
        if (stream.handle) markBufs.push_back(stream.handle);
      }
      if (const auto ib = encoder.state().indexBuffer) {
        markBufs.push_back(ib);
      }
      for (const auto rt : encoder.state().renderTargets) {
        if (rt) markSurfs.push_back(rt);
      }
      if (const auto ds = encoder.state().depthStencil) {
        markSurfs.push_back(ds);
      }
      {
        std::uint32_t boundTexMask = encoder.state().nonNullTextureMask;
        while (boundTexMask != 0u) {
          const auto slot = static_cast<std::size_t>(__builtin_ctz(boundTexMask));
          boundTexMask &= boundTexMask - 1u;
          if (slot < encoder.state().textures.size() && encoder.state().textures[slot]) {
            markTexs.push_back(encoder.state().textures[slot]);
          }
        }
      }
      auto dedupHandles = [](std::vector<core::Handle>& v) {
        if (v.size() <= 1u) return;
        std::sort(v.begin(), v.end(),
                  [](core::Handle a, core::Handle b) { return a.value < b.value; });
        v.erase(std::unique(v.begin(), v.end()), v.end());
      };
      dedupHandles(markBufs);
      dedupHandles(markTexs);
      dedupHandles(markSurfs);
      if (!markBufs.empty()) pool_.markBufferUsesBatch(markBufs, chunk.chunkSeqId);
      if (!markTexs.empty()) pool_.markTextureUsesBatch(markTexs, chunk.chunkSeqId);
      if (!markSurfs.empty()) pool_.markSurfaceUsesBatch(markSurfs, chunk.chunkSeqId);
      for (const auto& snapshot : chunk.bufferSnapshots) {
        if (!snapshot.buffer) continue;
        if (!markSnaps.append(snapshot.buffer, snapshot.backingIdentity, snapshot.offset)) {
          if (!markSnaps.empty()) {
            pool_.markBufferSnapshotUsesBatch(markSnaps, chunk.chunkSeqId);
            markSnaps.clear();
          }
          if (snapshot.backingIdentity == 0 ||
              !markSnaps.append(snapshot.buffer, snapshot.backingIdentity, snapshot.offset)) {
            pool_.markBufferSnapshotUse(
                snapshot.buffer,
                core::DrawBufferBindingSnapshot{.metalHandle = snapshot.backingIdentity,
                                                .contentsAddress = snapshot.contentsAddress,
                                                .gpuAddress = snapshot.gpuAddress,
                                                .baseOffset = snapshot.offset,
                                                .byteSize = snapshot.size,
                                                .contentRevision = snapshot.contentRevision},
                chunk.chunkSeqId);
          }
        }
      }
      for (const auto& up : chunk.inStreamUploads) {
        for (const auto& ov : up.overrides) {
          if (ov.zeroCopyRing || !ov.buffer || !ov.backingIdentity) continue;
          if (!markSnaps.append(ov.buffer, ov.backingIdentity, ov.offset)) {
            if (!markSnaps.empty()) {
              pool_.markBufferSnapshotUsesBatch(markSnaps, chunk.chunkSeqId);
              markSnaps.clear();
            }
            if (!markSnaps.append(ov.buffer, ov.backingIdentity, ov.offset)) {
              pool_.markBufferSnapshotUse(
                  ov.buffer,
                  core::DrawBufferBindingSnapshot{.metalHandle = ov.backingIdentity,
                                                  .contentsAddress = ov.contentsAddress,
                                                  .gpuAddress = ov.gpuAddress,
                                                  .baseOffset = ov.offset,
                                                  .byteSize = ov.size,
                                                  .contentRevision = 0u},
                  chunk.chunkSeqId);
            }
          }
        }
      }
      if (!markSnaps.empty()) {
        pool_.markBufferSnapshotUsesBatch(markSnaps, chunk.chunkSeqId);
        markSnaps.clear();
      }
      direct_wire::DirectEncodeChunkOptions options;
      const bool fullPerfCounters = perf::enabled();
      options.countersEnabled = fullPerfCounters || perf::hudOrTriggerMetricsEnabled();
      options.fusionDiagnosticsEnabled = fullPerfCounters;
      options.midChunkPolicy = direct_wire::MidChunkCommitPolicy::Off;
      options.passLoweringMode = passLoweringMode();
      if (!chunk.hasReadback) {
        (void)directEncodeQueue_.pollSharedCommandIngest();
        directEncodeQueue_.syncSharedFlushRequestNow();
      }
      const bool canDefer =
          !chunk.hasPresent && !chunk.hasReadback && chunksInOpenCb + 1 < kMaxChunksPerCb &&
          passesInOpenCb < kMaxPassesPerCb && inPassQueriesInOpenCb < kMaxInPassQueriesPerCb &&
          !directEncodeResetPending_.load(std::memory_order_acquire) &&
          !directEncodeQueue_.isFlushRequestedForSeq(chunk.chunkSeqId);
      options.deferEndOfChunkClose = canDefer;
      // Enforce PresentFrameLatency.tla GpuInFlightPresentBound (<= 2) before
      // every non-readback present chunk, including frames preceded by a
      // deferred prefix chunk. Older presents (<= presentOrdinal - 2) were
      // already committed (hasPresent forces canDefer=false), so waiting here
      // cannot deadlock and keeps AsyncLatestFrameRingState slot occupancy
      // <= 3/5 (1 Presenting + 1 ReadyLatest + 1 Submitted) with zero skips.
      if (chunk.hasPresent && !chunk.hasReadback &&
          !directEncodeResetPending_.load(std::memory_order_acquire)) {
        waitWorkerGpuInFlightPresentLimit(chunk.presentOrdinal, kMaxGpuInFlightPresents);
      }
      std::array<direct_wire::ChunkLookaheadView, 12> lookahead{};
      const std::size_t lookaheadCount = directEncodeQueue_.peekQueuedWireChunkLookahead(lookahead);
      options.lookaheadChunks =
          std::span<const direct_wire::ChunkLookaheadView>(lookahead.data(), lookaheadCount);
      ops.setDeferTailCommit(canDefer);
      ops.beginChunk(chunk.chunkSeqId, options.countersEnabled, options.passLoweringMode);
      if (encoder.state().passOpen && !ops.hasOpenRenderPass())
        encoder.noteExternalRenderPassClosed();
      if (anyCertify) {
        if (!chunk.sectionsValidated && chunk.deferredValidateFn) {
          if (chunk.deferredValidateFn(
                  std::span<const std::byte>(chunk.slab.data(), chunk.slab.size()),
                  chunk.recordCount, chunk.handleCount, chunk.producerIdentity)) {
            chunk.sectionsValidated = true;
          }
        }
        certifySession.snapshotInitialSurfaces(chunk, encoder.state(), ops);
        const std::uint64_t opIdBase = certifySession.allocOpIdBase(chunk.recordCount);
        (void)direct_wire::extractD3d9ChunkOpsFromWire(chunk, encoder.state(), ops, opIdBase,
                                                       certifySession);
        options.traceLowering = true;
        options.traceOpIdBase = opIdBase;
        ops.setLoweringTrace(&certifySession.trace);
        ops.setCrossCertifyCapture(crossCertifyMode != direct_wire::RuntimeCrossCertifyMode::Off
                                       ? &crossCertifyCapture
                                       : nullptr);
      }
      const auto encodeStart = perf::PresentWork::start(work);
      const auto result = encoder.encodeWireChunk(chunk, ops, options);
      if (anyCertify) {
        if (result.succeeded && !encoder.state().passOpen &&
            !encoder.state().pendingClear.aspects && options.lookaheadChunks.empty()) {
          certifyAndResetSession();
        } else if (!result.succeeded) {
          ops.setLoweringTrace(nullptr);
          ops.setCrossCertifyCapture(nullptr);
          certifySession.reset();
          crossCertifyCapture.reset();
        }
      }
      ops.publishDrawCounters();
      if (work) {
        ++work->chunks;
        work->encodeNs += perf::PresentWork::elapsedNs(encodeStart);
        if (chunk.hasPresent && result.succeeded) work->emitAndReset(chunk.presentOrdinal);
      }
      passLoweringOpenedPasses_.fetch_add(result.openedPasses, std::memory_order_relaxed);
      passLoweringDiscardedColor_.fetch_add(result.discardedColorStores, std::memory_order_relaxed);
      passLoweringDiscardedDepth_.fetch_add(result.discardedDepthStores, std::memory_order_relaxed);
      passLoweringDiscardedStencil_.fetch_add(result.discardedStencilStores,
                                              std::memory_order_relaxed);
      passLoweringHoistedShadows_.fetch_add(result.hoistedShadowPasses, std::memory_order_relaxed);
      passLoweringCoalescedSplits_.fetch_add(result.coalescedSplitPasses,
                                             std::memory_order_relaxed);
      passLoweringReorderedPasses_.fetch_add(result.reorderedPasses, std::memory_order_relaxed);
      passLoweringFusedSubpasses_.fetch_add(result.fusedSubpasses, std::memory_order_relaxed);
      passLoweringElidedSubpassStores_.fetch_add(result.elidedSubpassStores,
                                                 std::memory_order_relaxed);
      passLoweringSubpassBlockedUmaConst_.fetch_add(result.subpassBlockedUmaConstIslands,
                                                    std::memory_order_relaxed);
      passLoweringFullscreenOverwriteLoads_.fetch_add(result.fullscreenOverwriteDontCareLoads,
                                                      std::memory_order_relaxed);
      passLoweringStrippedColorAttachments_.fetch_add(result.strippedColorAttachments,
                                                      std::memory_order_relaxed);
      passLoweringUnwrittenStencilElided_.fetch_add(
          result.unwrittenStencilElided + ops.takeDeferredUnwrittenStencilElided(),
          std::memory_order_relaxed);
      passLoweringDeadDrawsSkipped_.fetch_add(result.deadDrawsSkipped, std::memory_order_relaxed);
      passLoweringDeadClearPassesCulled_.fetch_add(result.deadClearPassesCulled,
                                                   std::memory_order_relaxed);
      if (options.countersEnabled) {
        if (result.deadDrawsSkipped != 0u) perf::countDeadDrawSkipped(result.deadDrawsSkipped);
        if (result.deadClearPassesCulled != 0u)
          perf::countDeadClearPassCulled(result.deadClearPassesCulled);
      }
      if (options.passLoweringMode == direct_wire::PassLoweringMode::Conservative) {
        passLoweringConservativeChunks_.fetch_add(1u, std::memory_order_relaxed);
      } else {
        passLoweringTbdrChunks_.fetch_add(1u, std::memory_order_relaxed);
      }
      const auto seq = chunk.chunkSeqId;
      const auto chunkPresentOrdinal = chunk.hasPresent ? chunk.presentOrdinal : 0u;
      encodedSeq = seq;
      direct_wire::DirectWireCompletionRecord completion;
      succeeded = result.succeeded;
      const bool drained = succeeded || result.prefixDrained || ops.drainCommittedPrefixFence();
      if (!chunk.splitForCompletion(completion)) std::terminate();
      if (!succeeded) {
        // C29: restore consumed UpdateTexture dirty snapshots on chunk encode failure
        // so a subsequent Reset + UpdateTexture does not silently drop source changes.
        for (const auto& snap : chunk.updateTextureDirtySnapshots) {
          detail::mergeDirtySnapshotIntoPool(pool_, snap);
        }
        chunk.updateTextureDirtySnapshots.clear();
        util::logf(util::LogLevel::Error, "dxmt9-direct-wire",
                   "worker encode failed seq=%llu prefixDrained=%u committed=%u draws=%u passes=%u",
                   static_cast<unsigned long long>(seq), drained, result.committedSubCbs,
                   result.encodedDraws, result.openedPasses);
        completion.terminalFailure = true;
        completion.prefixDrained = drained;
      }
      if (!directEncodeQueue_.recordPendingCompletion(std::move(completion))) std::terminate();
      if (!succeeded) {
        if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
          {
            std::lock_guard lock(completionMutex_);
          }
          presentCompletedCv_.notify_all();
        }
        if (drained) retireFailed(firstDeferredSeq ? firstDeferredSeq : seq);
        firstDeferredSeq = lastDeferredSeq = 0;
        chunksInOpenCb = passesInOpenCb = inPassQueriesInOpenCb = 0;
      } else if (canDefer) {
        if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
          {
            std::lock_guard lock(completionMutex_);
          }
          presentCompletedCv_.notify_all();
        }
        if (!firstDeferredSeq) firstDeferredSeq = seq;
        lastDeferredSeq = seq;
        ++chunksInOpenCb;
        passesInOpenCb += result.openedPasses;
        inPassQueriesInOpenCb += result.inPassQueryIssues;
        if (direct_wire::classifyDeferredCbPostChunkAction(
                encoder.state().passOpen, passesInOpenCb, inPassQueriesInOpenCb,
                directEncodeQueue_.hasNextWireChunkReady(),
                hasInFlightGpuPresents(lastCommittedPresentOrdinal)) !=
            direct_wire::DeferredCbPostChunkAction::KeepOpen) {
          if (!flushDeferred()) return;
        }
      } else {
        if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
          {
            std::lock_guard lock(completionMutex_);
          }
          presentCompletedCv_.notify_all();
        }
        firstDeferredSeq = lastDeferredSeq = 0;
        chunksInOpenCb = passesInOpenCb = inPassQueriesInOpenCb = 0;
        if (succeeded) {
          if (chunkPresentOrdinal != 0u && chunkPresentOrdinal > lastCommittedPresentOrdinal) {
            lastCommittedPresentOrdinal = chunkPresentOrdinal;
          }
          directEncodeQueue_.markSeqCommitted(seq);
        }
      }
    }
    if (!succeeded || !directEncodeQueue_.markItemEncoded(item.fifoOrdinal)) {
      if (!flushDeferred()) return;
      completeDirectWireChunk(0, false, 0, false);
      return;
    }
    if (encodedSeq) directEncodedSeqId_.store(encodedSeq, std::memory_order_release);
    std::uint64_t elidedSeq = 0u;
    std::uint64_t elidedDep = 0u;
    if (ops.takePendingZeroWorkElision(elidedSeq, elidedDep)) {
      if (!completeOrPiggybackZeroWorkSeq(elidedSeq, elidedDep)) {
        completeDirectWireChunk(0, false, 0, false);
        return;
      }
    }
  }
  (void)flushDeferred();
  if (orphanCbActive_.exchange(false, std::memory_order_acq_rel)) {
    {
      std::lock_guard lock(completionMutex_);
    }
    presentCompletedCv_.notify_all();
  }
  if (directEncodeQueue_.progress().failStop) {
    completeDirectWireChunk(0, false, 0, false);
  } else if (directEncodeQueue_.isStoppedOrFailStoppedFast()) {
    abortPresentOrdinalWaits();
  }
}

}  // namespace dxmt9
