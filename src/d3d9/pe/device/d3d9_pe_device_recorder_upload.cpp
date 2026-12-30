/* src/d3d9/pe/d3d9_pe_device_recorder_upload.cpp — shared ring & staged UMA upload paths. */
// @formal-binding: domain=pe tla=formal/tla/pe/PeDynamicMirrorAndCoalesce.tla

#include "pe/device/d3d9_pe_device_impl.hpp"
#include "pe/lifetime/d3d9_pe_recorder_fault.hpp"
#include "pe/recorder/d3d9_pe_append_preparation.hpp"
#include "pe/device/d3d9_pe_trace.hpp"
#include "wire/generated/d3d9_lock_flags_tables.generated.hpp"

#include <cstdlib>
#include <limits>
#include <new>
#include <thread>

namespace {
bool liveQueryRing(const PeProductionSemanticRecorderState& state) noexcept {
  auto* hdr = state.sharedCommandRingHeader.load(std::memory_order_acquire);
  return state.sharedCommandRingActive.load(std::memory_order_acquire) && hdr &&
         state.sharedQueueProgress && __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) == 0u &&
         !dxmt9::d3d9::loadDeviceHealthWord(state.sharedQueueProgress).failStopOrLost();
}

class PeTraceWaitScope {
public:
  PeTraceWaitScope(D9CDevice* device, std::uint32_t kind) noexcept
      : device_(device), token_(dxmt9PeTraceEnabled() ? dxmt9PeTraceWaitBegin(device, kind) : 0u) {}
  PeTraceWaitScope(const PeTraceWaitScope&) = delete;
  PeTraceWaitScope& operator=(const PeTraceWaitScope&) = delete;
  ~PeTraceWaitScope() {
    if (token_ != 0u) dxmt9PeTraceWaitEnd(device_, token_);
  }

private:
  D9CDevice* device_;
  std::uint64_t token_;
};

inline void peCpuRelax() noexcept {
#if defined(__aarch64__) || defined(_M_ARM64) || defined(__arm64ec__) || defined(_M_ARM64EC)
  asm volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(_M_X64) || defined(_M_IX86) || defined(__i386__)
  __builtin_ia32_pause();
#endif
}
}  // namespace

void D3D9DeviceImpl::ensureSharedCommandRingInitializedLocked() noexcept {
  if (!semanticRecorderState_) return;
  auto* sr = semanticRecorderState_.get();
  if (sr->sharedCommandRingChecked) return;
  sr->sharedCommandRingChecked = true;
  const auto* sp = sr->sharedQueueProgress;
  if (sp != nullptr &&
      (__atomic_load_n(&sp->sharedFlags, __ATOMIC_ACQUIRE) &
       D9C_SHARED_PROGRESS_FLAG_COMMAND_RING) != 0u &&
      dxmt9::d3d9::sharedRingRangeFitsClient(
          sp->sharedCommandRingAddr,
          dxmt9::d3d9::sharedCommandRingTotalBytes(sp->sharedCommandRingSlotCount,
                                                   sp->sharedCommandRingSlotCapacity))) {
    auto* hdr = reinterpret_cast<D9CSharedCommandRingHeader*>(
        static_cast<std::uintptr_t>(sp->sharedCommandRingAddr));
    sr->sharedCommandRingHeader.store(hdr, std::memory_order_release);
    sr->sharedCommandRingData = reinterpret_cast<std::uint8_t*>(hdr + 1);
    sr->sharedCommandRingSlotCount = sp->sharedCommandRingSlotCount;
    sr->sharedCommandRingSlotCapacity = sp->sharedCommandRingSlotCapacity;
    if (!dxmt9PeRecorderFaultsEnabled()) {
      sr->owner.setExternalDeferredRelease(true);
    }
    sr->sharedCommandRingActive.store(true, std::memory_order_release);
  }
}

void D3D9DeviceImpl::ReleaseUnixHandleDeferredForChild(std::uint32_t kind, void* ptr) noexcept {
  if (!ptr) return;
  if (semanticRecorderState_) {
    semanticRecorderState_->releaseUnixHandleDeferred(kind, ptr);
    return;
  }
  peReleaseUnixHandleNow(kind, ptr);
}

void D3D9DeviceImpl::drainAllDeferredUnixReleasesLocked() noexcept {
  if (semanticRecorderState_) {
    semanticRecorderState_->drainAllDeferredUnixReleases(dev_);
  }
}

void D3D9DeviceImpl::ensureSharedUploadRingInitializedLocked() noexcept {
  if (!semanticRecorderState_) return;
  auto& state = *semanticRecorderState_;
  if (state.sharedUploadRingChecked) return;
  state.sharedUploadRingChecked = true;
  const auto* sp = state.sharedQueueProgress;
  if (sp != nullptr &&
      (__atomic_load_n(&sp->sharedFlags, __ATOMIC_ACQUIRE) &
       D9C_SHARED_PROGRESS_FLAG_UPLOAD_RING) != 0u &&
      dxmt9::d3d9::sharedRingRangeFitsClient(
          sp->sharedUploadRingAddr,
          dxmt9::d3d9::sharedUploadRingTotalBytes(sp->sharedUploadRingCapacity))) {
    auto* hdr = reinterpret_cast<D9CSharedUploadRingHeader*>(
        static_cast<std::uintptr_t>(sp->sharedUploadRingAddr));
    state.sharedUploadRingHeader = hdr;
    state.sharedUploadRingData = reinterpret_cast<std::byte*>(hdr + 1);
    state.sharedUploadRingAlloc.capacity = static_cast<std::uint32_t>(sp->sharedUploadRingCapacity);
    state.sharedUploadRingAlloc.writeCursor = 0u;
    state.sharedUploadRingAlloc.cachedConsumer = 0u;
    state.sharedUploadRingActive = true;
    try {
      state.peStagedUploadRanges.reserve(256u);
    } catch (...) {
    }
  }
}

// S_OK means this END registered a grouped cut in its owning writer. It does
// not cover the END; GetData(FLUSH) remains responsible until a draw submits it.
HRESULT D3D9DeviceImpl::TryHintOcclusionForChild(const dxmt9::d3d9::pe::QueryRef& query,
                                                 std::uint32_t issueEpoch) noexcept {
  assertRecorderThreadConfined();
  // The Issue guard still covers the same writer and the last boundary.
  if (!semanticRecorderState_) return S_FALSE;
  ensureSharedCommandRingInitializedLocked();
  auto& state = *semanticRecorderState_;
  if (!liveQueryRing(state) ||
      dxmt9::d3d9::loadDeviceHealthWord(state.sharedQueueProgress).epoch != issueEpoch) {
    return S_FALSE;
  }
  return state.occlusionHintBudget.onQualifiedEnd(state.owner.referencesQuery(query), issueEpoch)
             ? S_OK
             : S_FALSE;
}

HRESULT D3D9DeviceImpl::submitDeferredOcclusionLocked() noexcept {
  auto& state = *semanticRecorderState_;
  const bool live = liveQueryRing(state) && state.owner.hasQueryIssue();
  const auto epoch = live ? dxmt9::d3d9::loadDeviceHealthWord(state.sharedQueueProgress).epoch : 0u;
  if (!state.occlusionHintBudget.beforeDraw(live, epoch)) return S_OK;
  // As for CapacityPre, leave pending state and constants with the new draw.
  // Later GetData can safely repeat the monotone request if necessary.
  const HRESULT hr = flushPendingCommandChunk(PeRecorderFlushReason::Child);
  if (FAILED(hr)) return hr;
  (void)RequestSharedRingFlushForQueryForChild();
  return S_OK;
}

static bool requestSharedRingFlushThroughSeq(D9CDevice* dev, PeProductionSemanticRecorderState* sr,
                                             std::uint64_t targetSeq) noexcept {
  auto* hdr = sr->sharedCommandRingHeader.load(std::memory_order_acquire);
  if (!sr->sharedCommandRingActive.load(std::memory_order_acquire) || !hdr ||
      !sr->lastCommitUsedSharedCommandRing || targetSeq == 0u ||
      __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u) {
    return false;
  }
  std::uint64_t prev = __atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_RELAXED);
  bool advanced = false;
  while (targetSeq > prev) {
    if (__atomic_compare_exchange_n(&hdr->requestedFlushProducerSeq, &prev, targetSeq, false,
                                    __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
      advanced = true;
      break;
    }
  }
  if (advanced && __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_SEQ_CST) != 0u) {
    (void)dxmt9c_device_ring_doorbell(dev, D9C_SHARED_COMMAND_RING_DOORBELL_WAKE);
  }
  // PeQuerySubmissionHints.CoverageSound. Only a published prefix covered
  // by the monotone request can suppress a subsequent GetData(FLUSH).
  DXMT9_ASSERT(__atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE) >= targetSeq);
  DXMT9_ASSERT(__atomic_load_n(&hdr->requestedFlushProducerSeq, __ATOMIC_RELAXED) >= targetSeq);
  return true;
}

bool D3D9DeviceImpl::RequestSharedRingFlushForChild() noexcept {
  if (!semanticRecorderState_) return false;
  ensureSharedCommandRingInitializedLocked();
  auto* sr = semanticRecorderState_.get();
  return requestSharedRingFlushThroughSeq(dev_, sr, sr->sharedCommandRingSeqToken);
}

bool D3D9DeviceImpl::RequestSharedRingFlushForQueryForChild() noexcept {
  if (!semanticRecorderState_) return false;
  ensureSharedCommandRingInitializedLocked();
  auto* sr = semanticRecorderState_.get();
  const std::uint64_t targetSeq = dxmt9::d3d9::pe::queryFlushTargetSeq(
      sr->lastQueryPublishedSeq, sr->sharedCommandRingSeqToken);
  return requestSharedRingFlushThroughSeq(dev_, sr, targetSeq);
}

[[nodiscard]] HRESULT D3D9DeviceImpl::TryPrePublishPendingChunkForQueryForChild() noexcept {
  assertRecorderThreadConfined();
  auto* const sr = semanticRecorderState_.get();
  auto* const owner = semanticBatchOwner();
  if (!sr || !owner || recorderState_.stateBlockTransaction.isRecording() ||
      recorderState_.stateBlockTransaction.isPoisoned() ||
      recorderState_.chunkTransaction.retryable() || dxmt9PeRecorderFaultsEnabled()) {
    return S_OK;
  }
  const auto pendingCount = owner->size();
  if (pendingCount < dxmt9::d3d9::generated::kQueryPrePublishMinRecords) {
    return S_OK;
  }
  auto* hdr = sr->sharedCommandRingHeader.load(std::memory_order_acquire);
  const bool ringActive = sr->sharedCommandRingActive.load(std::memory_order_acquire) && hdr;
  const bool ringFailStop = hdr && __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u;
  if (!dxmt9::d3d9::pe::shouldPrePublishPendingChunkForQuery(
          /*isFlushPoll=*/true, /*queryRefInPending=*/false, owner->hasQueryIssue(),
          owner->hasPresentOrReadback(), sr->occlusionHintBudget.groupPending(), ringActive,
          owner->hasDirectRingSlot(), ringFailStop, static_cast<std::uint32_t>(pendingCount))) {
    return S_OK;
  }
  // Publish without raising requestedFlushProducerSeq so the encode worker
  // overlaps encoding this unrelated chunk behind in-flight GPU work without
  // forcing an extra CB commit.
  return flushPendingCommandChunk(PeRecorderFlushReason::Child);
}

void D3D9DeviceImpl::ensureDirectRingSlotAttachedLocked() noexcept {
  auto* const semanticOwner = semanticBatchOwner();
  if (!semanticOwner || !semanticRecorderState_ || semanticOwner->size() != 0u ||
      semanticOwner->hasDirectRingSlot()) {
    return;
  }
  if (!dev_ || dxmt9PeRecorderFaultsEnabled()) {
    return;
  }
  ensureSharedCommandRingInitializedLocked();
  auto* sr = semanticRecorderState_.get();
  auto* cmdHdr = sr->sharedCommandRingHeader.load(std::memory_order_acquire);
  if (!sr->sharedCommandRingActive.load(std::memory_order_acquire) || !cmdHdr ||
      sr->sharedCommandRingSlotCount == 0u ||
      __atomic_load_n(&cmdHdr->failStop, __ATOMIC_ACQUIRE) != 0u) {
    return;
  }
  sr->noteOpenChunkActivity();
  const std::uint32_t idx =
      static_cast<std::uint32_t>(sr->sharedCommandRingSeqToken % sr->sharedCommandRingSlotCount);
  if (__atomic_load_n(&cmdHdr->slots[idx].state, __ATOMIC_ACQUIRE) != 0u) {
    return;
  }
  std::byte* const slotPtr = reinterpret_cast<std::byte*>(sr->sharedCommandRingData +
                                                          static_cast<std::size_t>(idx) *
                                                              sr->sharedCommandRingSlotCapacity);
  (void)semanticOwner->attachDirectRingSlot(slotPtr, sr->sharedCommandRingSlotCapacity, idx);
}

HRESULT D3D9DeviceImpl::maybeEmitInStreamSharedUploadRangesLocked(
    bool allowFlushBeforeDiscard) noexcept {
  if (!semanticRecorderState_) return S_OK;
  auto& state = *semanticRecorderState_;
  auto& stagedRanges = state.peStagedUploadRanges;
  if (stagedRanges.empty()) return S_OK;
  auto* const semanticOwner = semanticBatchOwner();
  if (!semanticOwner || !state.sharedUploadRingActive || !dev_ ||
      recorderState_.stateBlockTransaction.isPoisoned() ||
      recorderState_.chunkTransaction.poisoned() || recorderState_.chunkTransaction.retryable() ||
      dxmt9PeRecorderFaultsEnabled() || state.sourceOrdinalHint != 0u) {
    return S_FALSE;
  }
  ensureSharedCommandRingInitializedLocked();
  auto* cmdHdr = state.sharedCommandRingHeader.load(std::memory_order_acquire);
  if (!state.sharedCommandRingActive.load(std::memory_order_acquire) || !cmdHdr ||
      __atomic_load_n(&cmdHdr->failStop, __ATOMIC_ACQUIRE) != 0u) {
    return S_FALSE;
  }
  const std::size_t payloadBytes = sizeof(D9CCommandRecordCommitSharedUploadRanges) +
                                   stagedRanges.size() * sizeof(D9CBufferRangeUpload);
  const auto tryAppendOnce = [&]() noexcept -> HRESULT {
    const auto maxRecords = maxPendingCommandRecords();
    const auto maxBytes = maxPendingCommandBytes();
    const auto recordCountBefore = semanticOwner->size();
    const auto payloadBytesBefore = state.cadenceBytes;
    if (recordCountBefore + 1u >= maxRecords || payloadBytesBefore + payloadBytes >= maxBytes) {
      return S_FALSE;
    }
    if (recordCountBefore == 0u) {
      ensureDirectRingSlotAttachedLocked();
    }
    const auto prior = semanticOwner->fastFrontier();
    const std::size_t priorHandles = recordCountBefore != 0u ? prior.handleCount : 0u;
    const std::size_t priorPayload = recordCountBefore != 0u ? prior.payloadBytes : 0u;
    if (!recorderState_.prepareChunkRecord(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES,
                                           payloadBytes, false, recordCountBefore, priorHandles,
                                           priorPayload, semanticOwner->retainedCount())) {
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    const std::uint32_t activeLocks = state.peStagedActiveLocks;
    const std::uint64_t producerArg = (activeLocks == 0u) ? state.sharedUploadRingAlloc.writeCursor
                                                          : dxmt9::d3d9::kSharedUploadNoAdvance;
    const auto sourceOrdinal = semanticOwner->nextSourceOrdinal();
    const auto recordOrdinal = semanticOwner->nextRecordOrdinal();
    if (semanticOwner->tryAppendCommitSharedUploadRanges(
            std::span<const D9CBufferRangeUpload>(stagedRanges), producerArg, sourceOrdinal,
            recordOrdinal)) {
      const auto frontier = semanticOwner->fastFrontier();
      if (!recorderState_.settleSemanticEmitter(true, frontier.recordCount, frontier.handleCount,
                                                frontier.payloadBytes,
                                                semanticOwner->retainedCount())) {
        (void)recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                                   priorPayload, semanticOwner->retainedCount());
        (void)recorderState_.chunkTransaction.poison();
        poisonStateBlockTransaction();
        return D3DERR_DEVICELOST;
      }
      state.cadenceBytes = payloadBytesBefore + payloadBytes;
      for (const auto& r : stagedRanges) {
        if (r.objectId == 0u || state.openChunkStagedUploadOverflow) {
          continue;
        }
        const D9CWireObjectIdentity id{
            .kind = 0u,
            .generation = r.generation,
            .objectId = r.objectId,
        };
        bool found = false;
        for (const auto& existing : state.openChunkStagedUploadBuffers) {
          if (existing.objectId == id.objectId && existing.generation == id.generation) {
            found = true;
            break;
          }
        }
        if (!found) {
          try {
            state.openChunkStagedUploadBuffers.push_back(id);
          } catch (...) {
            state.openChunkStagedUploadOverflow = true;
          }
        }
      }
      stagedRanges.clear();
      state.sharedUploadRingNeedsConsumerAdvance = (activeLocks > 0u);
      state.chunkHasInStreamUploadCommit = true;
      return S_OK;
    }
    if (!recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                              priorPayload, semanticOwner->retainedCount())) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    return S_FALSE;
  };
  const HRESULT firstHr = tryAppendOnce();
  if (firstHr != S_FALSE) return firstHr;
  if (allowFlushBeforeDiscard && !state.inSyncUploadFlush && semanticOwner->size() > 0u) {
    state.inSyncUploadFlush = true;
    const HRESULT flushHr = flushPendingCommandChunk(PeRecorderFlushReason::CapacityPre);
    state.inSyncUploadFlush = false;
    if (FAILED(flushHr)) return flushHr;
    return tryAppendOnce();
  }
  return S_FALSE;
}

HRESULT D3D9DeviceImpl::flushPeStagedBufferUploadsLocked() noexcept {
  if (!semanticRecorderState_) {
    return S_OK;
  }
  auto& state = *semanticRecorderState_;
  auto& stagedRanges = state.peStagedUploadRanges;
  const auto activeLocks = state.peStagedActiveLocks;
  if (!state.sharedUploadRingActive) {
    stagedRanges.clear();
    return S_OK;
  }
  bool hasDiscardPending = false;
  for (const auto& r : stagedRanges) {
    if ((r.flags & (D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD |
                    D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH)) != 0u) {
      hasDiscardPending = true;
      break;
    }
  }
  if ((state.chunkHasInStreamUploadCommit || hasDiscardPending) && !state.inSyncUploadFlush &&
      semanticBatchOwner() && semanticBatchOwner()->size() > 0u) {
    state.inSyncUploadFlush = true;
    const HRESULT fifoHr = flushPendingCommandChunk(PeRecorderFlushReason::Barrier);
    state.inSyncUploadFlush = false;
    if (FAILED(fifoHr)) return fifoHr;
  } else if (state.chunkHasInStreamUploadCommit &&
             (!semanticBatchOwner() || semanticBatchOwner()->size() == 0u)) {
    state.chunkHasInStreamUploadCommit = false;
    state.openChunkStagedUploadBuffers.clear();
    state.openChunkStagedUploadOverflow = false;
  }
  if (stagedRanges.empty()) {
    if (activeLocks == 0u && state.sharedUploadRingNeedsConsumerAdvance) {
      const HRESULT hr = hr32(dxmt9c_device_upload_shared_ring_ranges(
          dev_, nullptr, 0u, state.sharedUploadRingAlloc.writeCursor));
      if (SUCCEEDED(hr)) {
        state.sharedUploadRingNeedsConsumerAdvance = false;
      }
      return hr;
    }
    return S_OK;
  }
  const std::uint64_t producerArg = (activeLocks == 0u) ? state.sharedUploadRingAlloc.writeCursor
                                                        : dxmt9::d3d9::kSharedUploadNoAdvance;
  const HRESULT hr = hr32(dxmt9c_device_upload_shared_ring_ranges(
      dev_, stagedRanges.data(), static_cast<std::uint32_t>(stagedRanges.size()), producerArg));
  stagedRanges.clear();
  state.sharedUploadRingNeedsConsumerAdvance = (activeLocks > 0u);
  return hr;
}

bool D3D9DeviceImpl::CanUseStagedDynamicUploadForChild(std::uint32_t size) noexcept {
  if (size == 0u || size > kPeStagedMaxSingleRange || !semanticRecorderState_) {
    return false;
  }
  if (!dev_) {
    return false;
  }
  auto& state = *semanticRecorderState_;
  ensureSharedUploadRingInitializedLocked();
  if (!state.sharedUploadRingActive) {
    return false;
  }
  const std::uint32_t allocSize =
      dxmt9::d3d9::generated::peStagedUploadAllocBytes(size, state.sharedUploadRingAlloc.capacity);
  if (allocSize == 0u) {
    return false;
  }
  auto* hdr = state.sharedUploadRingHeader;
  const auto* sp = state.sharedQueueProgress;
  return (!hdr || __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) == 0u) &&
         (!sp || !dxmt9::d3d9::loadDeviceHealthWord(sp).failStopOrLost());
}

bool D3D9DeviceImpl::TryUploadStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                                    std::uint32_t dstOffset, std::uint32_t size,
                                                    const void* srcData, bool isDiscard) noexcept {
  if (!srcData || size == 0u || size > kPeStagedMaxSingleRange || !buffer.valid() ||
      !semanticRecorderState_) {
    return false;
  }
  if (!dev_) {
    return false;
  }
  auto& state = *semanticRecorderState_;
  auto& stagedRanges = state.peStagedUploadRanges;
  auto& activeLocks = state.peStagedActiveLocks;
  ensureSharedUploadRingInitializedLocked();
  if (!state.sharedUploadRingActive) {
    return false;
  }
  const std::uint32_t allocSize =
      dxmt9::d3d9::generated::peStagedUploadAllocBytes(size, state.sharedUploadRingAlloc.capacity);
  if (allocSize == 0u) {
    return false;
  }
  auto* hdr = state.sharedUploadRingHeader;
  const auto* sp = state.sharedQueueProgress;
  auto isFailStopped = [&]() noexcept {
    return (hdr && __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u) ||
           (sp && dxmt9::d3d9::loadDeviceHealthWord(sp).failStopOrLost());
  };
  if (isFailStopped()) {
    return false;
  }
  // Coalesce back-to-back full-buffer DISCARD writes in-place before any draw
  // commits the staged upload record.
  if (isDiscard && dstOffset == 0u && !stagedRanges.empty()) {
    auto& last = stagedRanges.back();
    if ((last.flags & D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD) != 0u &&
        last.objectId == buffer.identity.objectId &&
        last.generation == buffer.identity.generation && last.dstOffset == 0u &&
        last.size == size &&
        dxmt9::d3d9::generated::peUploadSliceInBounds(last.srcOffset, size,
                                                      state.sharedUploadRingAlloc.capacity)) {
      std::memcpy(state.sharedUploadRingData + last.srcOffset, srcData, size);
      return true;
    }
  }
  auto loadConsumer = [&]() noexcept {
    return __atomic_load_n(&hdr->consumerCursor, __ATOMIC_ACQUIRE);
  };
  auto allocRes = state.sharedUploadRingAlloc.tryAllocateCached(allocSize, loadConsumer);
  if (!allocRes.ok) {
    if (activeLocks != 0u) {
      return false;
    }
    PeTraceWaitScope traceWait(dev_, D9C_TRACE_EVENT_UPLOAD_WAIT_BEGIN);
    if (!stagedRanges.empty() || state.sharedUploadRingNeedsConsumerAdvance ||
        state.chunkHasInStreamUploadCommit) {
      if (FAILED(flushPeStagedBufferUploadsLocked())) {
        return false;
      }
    }
    (void)RequestSharedRingFlushForChild();
    for (std::uint32_t iter = 0u; iter < 4096u; ++iter) {
      if (isFailStopped()) {
        return false;
      }
      allocRes = state.sharedUploadRingAlloc.tryAllocateCached(allocSize, loadConsumer);
      if (allocRes.ok) {
        break;
      }
      peCpuRelax();
      if ((iter & 63u) == 63u) {
        std::this_thread::yield();
      }
    }
    if (!allocRes.ok) {
      return false;
    }
  }
  std::memcpy(state.sharedUploadRingData + allocRes.physOffset, srcData, size);
  const std::uint32_t uploadFlags =
      isDiscard ? D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD : D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE;
  try {
    if (!isDiscard && !stagedRanges.empty()) {
      auto& last = stagedRanges.back();
      if (last.size != 0u && last.objectId == buffer.identity.objectId &&
          last.generation == buffer.identity.generation &&
          last.dstOffset + last.size == dstOffset &&
          last.srcOffset + last.size == allocRes.physOffset) {
        last.size += size;
        return true;
      }
    }
    stagedRanges.push_back(D9CBufferRangeUpload{
        .objectId = buffer.identity.objectId,
        .generation = buffer.identity.generation,
        .dstOffset = dstOffset,
        .srcOffset = allocRes.physOffset,
        .size = size,
        .flags = uploadFlags,
        .reserved = 0u,
    });
  } catch (...) {
    state.sharedUploadRingNeedsConsumerAdvance = true;
    return false;
  }
  return true;
}

bool D3D9DeviceImpl::TryAcquireStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                                     std::uint32_t dstOffset, std::uint32_t size,
                                                     bool isDiscard, void** outPtr,
                                                     std::uint32_t& outSrcOffset) noexcept {
  (void)dstOffset;
  (void)isDiscard;
  if (!outPtr || size == 0u || size > kPeStagedMaxSingleRange || !buffer.valid() ||
      !semanticRecorderState_) {
    return false;
  }
  if (!dev_) {
    return false;
  }
  auto& state = *semanticRecorderState_;
  auto& stagedRanges = state.peStagedUploadRanges;
  auto& activeLocks = state.peStagedActiveLocks;
  ensureSharedUploadRingInitializedLocked();
  if (!state.sharedUploadRingActive) {
    return false;
  }
  const std::uint32_t allocSize =
      dxmt9::d3d9::generated::peStagedUploadAllocBytes(size, state.sharedUploadRingAlloc.capacity);
  if (allocSize == 0u) {
    return false;
  }
  auto* hdr = state.sharedUploadRingHeader;
  const auto* sp = state.sharedQueueProgress;
  auto isFailStopped = [&]() noexcept {
    return (hdr && __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u) ||
           (sp && dxmt9::d3d9::loadDeviceHealthWord(sp).failStopOrLost());
  };
  if (isFailStopped()) {
    return false;
  }
  auto loadConsumer = [&]() noexcept {
    return __atomic_load_n(&hdr->consumerCursor, __ATOMIC_ACQUIRE);
  };
  auto allocRes = state.sharedUploadRingAlloc.tryAllocateCached(allocSize, loadConsumer);
  if (!allocRes.ok) {
    if (activeLocks != 0u) {
      return false;
    }
    PeTraceWaitScope traceWait(dev_, D9C_TRACE_EVENT_UPLOAD_WAIT_BEGIN);
    if (!stagedRanges.empty() || state.sharedUploadRingNeedsConsumerAdvance ||
        state.chunkHasInStreamUploadCommit) {
      if (FAILED(flushPeStagedBufferUploadsLocked())) {
        return false;
      }
    }
    (void)RequestSharedRingFlushForChild();
    for (std::uint32_t iter = 0u; iter < 4096u; ++iter) {
      if (isFailStopped()) {
        return false;
      }
      allocRes = state.sharedUploadRingAlloc.tryAllocateCached(allocSize, loadConsumer);
      if (allocRes.ok) {
        break;
      }
      peCpuRelax();
      if ((iter & 63u) == 63u) {
        std::this_thread::yield();
      }
    }
    if (!allocRes.ok) {
      return false;
    }
  }
  ++activeLocks;
  outSrcOffset = allocRes.physOffset;
  *outPtr = state.sharedUploadRingData + allocRes.physOffset;
  return true;
}

HRESULT D3D9DeviceImpl::CommitStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                                    std::uint32_t dstOffset,
                                                    std::uint32_t srcOffset, std::uint32_t size,
                                                    bool isDiscard) noexcept {
  if (!semanticRecorderState_) {
    return D3DERR_DEVICELOST;
  }
  auto& state = *semanticRecorderState_;
  if (!state.sharedUploadRingActive) {
    return D3DERR_DEVICELOST;
  }
  auto& stagedRanges = state.peStagedUploadRanges;
  auto& activeLocks = state.peStagedActiveLocks;
  if (activeLocks == 0u || !buffer.valid() || size == 0u ||
      !dxmt9::d3d9::generated::peUploadSliceInBounds(srcOffset, size,
                                                     state.sharedUploadRingAlloc.capacity)) {
    return D3DERR_DEVICELOST;
  }
  const std::uint32_t uploadFlags =
      isDiscard ? D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD : D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE;
  try {
    if (!isDiscard && !stagedRanges.empty()) {
      auto& last = stagedRanges.back();
      // A zero-sized entry is a direct-slab switch, never a byte range.
      if (last.size != 0u && last.objectId == buffer.identity.objectId &&
          last.generation == buffer.identity.generation &&
          last.dstOffset + last.size == dstOffset && last.srcOffset + last.size == srcOffset) {
        last.size += size;
        --activeLocks;
        return S_OK;
      }
    }
    stagedRanges.push_back(D9CBufferRangeUpload{
        .objectId = buffer.identity.objectId,
        .generation = buffer.identity.generation,
        .dstOffset = dstOffset,
        .srcOffset = srcOffset,
        .size = size,
        .flags = uploadFlags,
        .reserved = 0u,
    });
  } catch (...) {
    // Keep both the active lock and its ring reservation for an Unlock retry.
    return E_OUTOFMEMORY;
  }
  --activeLocks;
  return S_OK;
}

bool D3D9DeviceImpl::QueryDirectRingCommandSeqsForChild(
    const dxmt9::d3d9::pe::BufferRef& buffer,
    dxmt9::d3d9::pe::DirectRingClockSnapshot& outClock) noexcept {
  outClock = {};
  if (!semanticRecorderState_ || !dev_) {
    return false;
  }
  auto& state = *semanticRecorderState_;
  ensureSharedCommandRingInitializedLocked();
  ensureSharedUploadRingInitializedLocked();
  auto* hdr = state.sharedCommandRingHeader.load(std::memory_order_acquire);
  if (!state.sharedCommandRingActive.load(std::memory_order_acquire) || !hdr ||
      !state.sharedUploadRingActive) {
    return false;
  }
  if (__atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u) {
    return false;
  }
  bool hasPendingStagedRef = false;
  if (buffer.valid()) {
    for (const auto& r : state.peStagedUploadRanges) {
      if (r.objectId == buffer.identity.objectId && r.generation == buffer.identity.generation) {
        hasPendingStagedRef = true;
        break;
      }
    }
  }
  bool stillPendingStagedRef = false;
  if (hasPendingStagedRef) {
    // Materialize any pending staged switch/upload into the exact open chunk
    // (after any CapacityPre flush) before reading producerSeq so the returned
    // clock matches the chunk seq that carries this buffer reference.
    const HRESULT emitHr = maybeEmitInStreamSharedUploadRangesLocked(
        /*allowFlushBeforeDiscard=*/true);
    if (FAILED(emitHr)) {
      return false;
    }
    hdr = state.sharedCommandRingHeader.load(std::memory_order_acquire);
    if (!state.sharedCommandRingActive.load(std::memory_order_acquire) || !hdr ||
        __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u ||
        recorderState_.chunkTransaction.poisoned() ||
        recorderState_.stateBlockTransaction.isPoisoned()) {
      return false;
    }
    if (emitHr == S_FALSE && buffer.valid()) {
      for (const auto& r : state.peStagedUploadRanges) {
        if (r.objectId == buffer.identity.objectId && r.generation == buffer.identity.generation) {
          stillPendingStagedRef = true;
          break;
        }
      }
      if (stillPendingStagedRef) {
        const auto* const pendingOwner = semanticBatchOwner();
        if (pendingOwner && pendingOwner->size() + 1u >= maxPendingCommandRecords()) {
          return false;
        }
      }
    }
  }
  outClock.producerSeq = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
  outClock.completedProducerSeq = __atomic_load_n(&hdr->completedProducerSeq, __ATOMIC_ACQUIRE);
  bool hasOpenChunkStagedRef = state.openChunkStagedUploadOverflow || stillPendingStagedRef;
  if (!hasOpenChunkStagedRef && buffer.valid()) {
    for (const auto& id : state.openChunkStagedUploadBuffers) {
      if (id.objectId == buffer.identity.objectId && id.generation == buffer.identity.generation) {
        hasOpenChunkStagedRef = true;
        break;
      }
    }
  }
  const auto* const owner = semanticBatchOwner();
  outClock.openChunkReferencesBuffer =
      !owner || !buffer.valid() || owner->referencesBuffer(buffer) || hasOpenChunkStagedRef;
  outClock.lastCommitUsedSharedRing = state.lastCommitUsedSharedCommandRing;
  return true;
}

HRESULT D3D9DeviceImpl::CommitDirectSlabSwitchForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                                       std::uint32_t slabIndex,
                                                       std::uint64_t* outSwitchChunkSeq) noexcept {
  if (!semanticRecorderState_ || !buffer.valid() || slabIndex >= D9C_BUFFER_DIRECT_RING_MAX_SLABS) {
    return D3DERR_DEVICELOST;
  }
  auto& state = *semanticRecorderState_;
  auto recordSwitchChunkSeq = [&]() noexcept {
    if (outSwitchChunkSeq != nullptr) {
      auto* cmdHdr = state.sharedCommandRingHeader.load(std::memory_order_acquire);
      *outSwitchChunkSeq = cmdHdr ? (__atomic_load_n(&cmdHdr->producerSeq, __ATOMIC_ACQUIRE) + 1u)
                                  : std::numeric_limits<std::uint64_t>::max();
    }
  };
  if (!state.peStagedUploadRanges.empty()) {
    auto& last = state.peStagedUploadRanges.back();
    if ((last.flags & D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH) != 0u && last.size == 0u &&
        last.objectId == buffer.identity.objectId &&
        last.generation == buffer.identity.generation) {
      last.srcOffset = slabIndex;
      recordSwitchChunkSeq();
      return S_OK;
    }
  }
  try {
    state.peStagedUploadRanges.push_back(D9CBufferRangeUpload{
        .objectId = buffer.identity.objectId,
        .generation = buffer.identity.generation,
        .dstOffset = 0u,
        .srcOffset = slabIndex,
        .size = 0u,
        .flags = D9C_BUFFER_RANGE_UPLOAD_FLAG_DIRECT_SLAB_SWITCH,
        .reserved = 0u,
    });
  } catch (...) {
    return E_OUTOFMEMORY;
  }
  recordSwitchChunkSeq();
  return S_OK;
}

bool D3D9DeviceImpl::TryAcquirePeTextureUmaUploadForChild(std::uint32_t byteSize, void** outPtr,
                                                          std::uint32_t& outRingOffset) noexcept {
  constexpr std::uint32_t kMaxUmaTexUploadBytes = 8u * 1024u * 1024u;
  if (!outPtr || byteSize == 0u || byteSize > kMaxUmaTexUploadBytes || !semanticRecorderState_) {
    return false;
  }
  auto* const semanticOwner = semanticBatchOwner();
  if (!semanticOwner || !dev_ || recorderState_.stateBlockTransaction.isPoisoned() ||
      recorderState_.chunkTransaction.poisoned() || recorderState_.chunkTransaction.retryable() ||
      dxmt9PeRecorderFaultsEnabled() || semanticRecorderState_->sourceOrdinalHint != 0u) {
    return false;
  }
  auto& state = *semanticRecorderState_;
  ensureSharedCommandRingInitializedLocked();
  auto* cmdHdr = state.sharedCommandRingHeader.load(std::memory_order_acquire);
  if (!state.sharedCommandRingActive.load(std::memory_order_acquire) || !cmdHdr ||
      __atomic_load_n(&cmdHdr->failStop, __ATOMIC_ACQUIRE) != 0u) {
    return false;
  }
  ensureSharedUploadRingInitializedLocked();
  if (!state.sharedUploadRingActive || !state.sharedUploadRingHeader ||
      !state.sharedUploadRingData) {
    return false;
  }
  const std::uint32_t allocSize = dxmt9::d3d9::generated::peStagedUploadAllocBytes(
      byteSize, state.sharedUploadRingAlloc.capacity);
  if (allocSize == 0u) {
    return false;
  }
  auto* hdr = state.sharedUploadRingHeader;
  const auto* sp = state.sharedQueueProgress;
  auto isFailStopped = [&]() noexcept {
    return (hdr && __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u) ||
           (sp && dxmt9::d3d9::loadDeviceHealthWord(sp).failStopOrLost());
  };
  if (isFailStopped()) {
    return false;
  }
  auto loadConsumer = [&]() noexcept {
    return __atomic_load_n(&hdr->consumerCursor, __ATOMIC_ACQUIRE);
  };
  auto allocRes = state.sharedUploadRingAlloc.tryAllocateCached(allocSize, loadConsumer);
  if (!allocRes.ok) {
    if (state.peStagedActiveLocks != 0u) {
      return false;
    }
    PeTraceWaitScope traceWait(dev_, D9C_TRACE_EVENT_UPLOAD_WAIT_BEGIN);
    if (!state.peStagedUploadRanges.empty() || state.sharedUploadRingNeedsConsumerAdvance ||
        state.chunkHasInStreamUploadCommit) {
      if (FAILED(flushPeStagedBufferUploadsLocked())) {
        return false;
      }
    }
    (void)RequestSharedRingFlushForChild();
    for (std::uint32_t iter = 0u; iter < 4096u; ++iter) {
      if (isFailStopped()) {
        return false;
      }
      allocRes = state.sharedUploadRingAlloc.tryAllocateCached(allocSize, loadConsumer);
      if (allocRes.ok) {
        break;
      }
      peCpuRelax();
      if ((iter & 63u) == 63u) {
        std::this_thread::yield();
      }
    }
    if (!allocRes.ok) {
      return false;
    }
  }
  ++state.peStagedActiveLocks;
  outRingOffset = allocRes.physOffset;
  *outPtr = state.sharedUploadRingData + allocRes.physOffset;
  return true;
}

HRESULT D3D9DeviceImpl::CommitPeTextureUmaUploadForChild(const dxmt9::d3d9::pe::TextureRef& texture,
                                                         std::uint32_t subresource,
                                                         std::uint32_t width, std::uint32_t height,
                                                         std::uint32_t rowPitch,
                                                         std::uint32_t ringOffset,
                                                         std::uint32_t byteSize) noexcept {
  if (!semanticRecorderState_) {
    return D3DERR_INVALIDCALL;
  }
  auto& state = *semanticRecorderState_;
  if (state.peStagedActiveLocks > 0u) {
    --state.peStagedActiveLocks;
  }
  auto* const semanticOwner = semanticBatchOwner();
  if (!semanticOwner || !state.sharedUploadRingActive || !texture.valid()) {
    state.sharedUploadRingNeedsConsumerAdvance = true;
    return D3DERR_DEVICELOST;
  }
  if (!state.peStagedUploadRanges.empty()) {
    const HRESULT bufHr =
        maybeEmitInStreamSharedUploadRangesLocked(/*allowFlushBeforeDiscard=*/true);
    if (FAILED(bufHr)) {
      return bufHr;
    }
    if (bufHr == S_FALSE) {
      const HRESULT syncHr = flushPeStagedBufferUploadsLocked();
      if (FAILED(syncHr)) return syncHr;
    }
  }
  constexpr std::size_t kPayloadBytes = sizeof(D9CCommandRecordUploadTextureSubresource);
  const auto tryAppendOnce = [&]() noexcept -> HRESULT {
    const auto maxRecords = maxPendingCommandRecords();
    const auto maxBytes = maxPendingCommandBytes();
    const auto recordCountBefore = semanticOwner->size();
    const auto payloadBytesBefore = state.cadenceBytes;
    if (recordCountBefore + 1u >= maxRecords || payloadBytesBefore + kPayloadBytes >= maxBytes) {
      return S_FALSE;
    }
    if (recordCountBefore == 0u) {
      ensureDirectRingSlotAttachedLocked();
    }
    const auto prior = semanticOwner->fastFrontier();
    const std::size_t priorHandles = recordCountBefore != 0u ? prior.handleCount : 0u;
    const std::size_t priorPayload = recordCountBefore != 0u ? prior.payloadBytes : 0u;
    if (!recorderState_.prepareChunkRecord(D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE,
                                           kPayloadBytes, false, recordCountBefore, priorHandles,
                                           priorPayload, semanticOwner->retainedCount())) {
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    const std::uint32_t activeLocks = state.peStagedActiveLocks;
    const std::uint64_t producerArg = (activeLocks == 0u) ? state.sharedUploadRingAlloc.writeCursor
                                                          : dxmt9::d3d9::kSharedUploadNoAdvance;
    const auto sourceOrdinal = semanticOwner->nextSourceOrdinal();
    const auto recordOrdinal = semanticOwner->nextRecordOrdinal();
    if (semanticOwner->tryAppendUploadTextureSubresource(texture, subresource, ringOffset, byteSize,
                                                         rowPitch, width, height, producerArg,
                                                         sourceOrdinal, recordOrdinal)) {
      const auto frontier = semanticOwner->fastFrontier();
      if (!recorderState_.settleSemanticEmitter(true, frontier.recordCount, frontier.handleCount,
                                                frontier.payloadBytes,
                                                semanticOwner->retainedCount())) {
        (void)recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                                   priorPayload, semanticOwner->retainedCount());
        (void)recorderState_.chunkTransaction.poison();
        poisonStateBlockTransaction();
        return D3DERR_DEVICELOST;
      }
      state.cadenceBytes = payloadBytesBefore + kPayloadBytes;
      state.sharedUploadRingNeedsConsumerAdvance = (activeLocks > 0u);
      state.chunkHasInStreamUploadCommit = true;
      return S_OK;
    }
    if (!recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                              priorPayload, semanticOwner->retainedCount())) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    return S_FALSE;
  };
  const HRESULT firstHr = tryAppendOnce();
  if (firstHr != S_FALSE) return firstHr;
  if (!state.inSyncUploadFlush && semanticOwner->size() > 0u) {
    state.inSyncUploadFlush = true;
    const HRESULT flushHr = flushPendingCommandChunk(PeRecorderFlushReason::CapacityPre);
    state.inSyncUploadFlush = false;
    if (FAILED(flushHr)) return flushHr;
    const HRESULT secondHr = tryAppendOnce();
    if (secondHr != S_FALSE) return secondHr;
  }
  state.sharedUploadRingNeedsConsumerAdvance = true;
  return D3DERR_DEVICELOST;
}

void D3D9DeviceImpl::AbortPeTextureUmaUploadForChild() noexcept {
  if (!semanticRecorderState_) return;
  auto& state = *semanticRecorderState_;
  if (state.peStagedActiveLocks > 0u) {
    --state.peStagedActiveLocks;
  }
  if (state.sharedUploadRingActive) {
    state.sharedUploadRingNeedsConsumerAdvance = true;
  }
}

std::uint64_t D3D9DeviceImpl::CurrentSharedCommandProducerSeqForChild() const noexcept {
  if (!semanticRecorderState_ ||
      !semanticRecorderState_->sharedCommandRingActive.load(std::memory_order_acquire)) {
    return 0u;
  }
  return semanticRecorderState_->sharedCommandRingSeqToken + 1u;
}

std::uint64_t D3D9DeviceImpl::CompletedSharedCommandSeqForChild() const noexcept {
  if (!semanticRecorderState_ ||
      !semanticRecorderState_->sharedCommandRingActive.load(std::memory_order_acquire)) {
    return 0u;
  }
  auto* hdr = semanticRecorderState_->sharedCommandRingHeader.load(std::memory_order_acquire);
  if (!hdr) {
    return 0u;
  }
  return __atomic_load_n(&hdr->completedProducerSeq, __ATOMIC_ACQUIRE);
}

HRESULT D3D9DeviceImpl::FlushStagedBufferUploadsIfPendingForChild() noexcept {
  if (!semanticRecorderState_) {
    return S_OK;
  }
  const bool needAdvance = semanticRecorderState_->sharedUploadRingActive &&
                           semanticRecorderState_->sharedUploadRingNeedsConsumerAdvance &&
                           semanticRecorderState_->peStagedActiveLocks == 0u;
  const bool needFlush = dxmt9::d3d9::generated::peStagedUploadFlushRequired(
      static_cast<std::uint32_t>(semanticRecorderState_->peStagedUploadRanges.size()), needAdvance,
      semanticRecorderState_->chunkHasInStreamUploadCommit);
  return needFlush ? flushPeStagedBufferUploadsLocked() : S_OK;
}
