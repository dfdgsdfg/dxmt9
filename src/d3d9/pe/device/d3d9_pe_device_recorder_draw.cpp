// @formal-binding: domain=pe lean=Dxmt9Semantics.PeRecorderSemantics tla=formal/tla/pe/PeDrawRingPayloadCommit.tla
// @formal-binding: domain=pe lean=Dxmt9Semantics.PeRecorderSemantics tla=formal/tla/pe/PeDrawFastPlaneAndUmaCache.tla
/* src/d3d9/pe/d3d9_pe_device_recorder_draw.cpp — fast draw record append & primitive paths. */

#include "pe/device/d3d9_pe_device_impl.hpp"
#include "pe/recorder/d3d9_pe_append_preparation.hpp"
#include "pe/recorder/d3d9_pe_command_prefix.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"

#include <cstdlib>
#include <new>

// F-REC-1.5: Pure RingPayload staging and serialization helpers (`eff ⊑
// RingPayload`, zero atomics/fences/locks) isolated in `.textnv`. The `.text`
// Commit orchestrator (`appendDrawRecordFast`) performs all atomic loads,
// admission settlement, rollback, and `__ATOMIC_RELEASE` cursor publication.
DXMT9_PE_EFFECT_RING_PAYLOAD_BEGIN
namespace {

void writeUmaFlatBankPayload(std::byte* dstPtr, const ConstShadow& shadow, std::uint16_t stage,
                             std::uint32_t flatRegs, std::uint64_t cursor,
                             D9CCommandChunkWireUmaConstBank& outBank) noexcept {
  const std::size_t flatBytes = static_cast<std::size_t>(flatRegs) * 16u;
  const std::size_t copyBytes = std::min(flatBytes, shadow.values.size());
  std::memcpy(dstPtr, shadow.values.data(), copyBytes);
  if (copyBytes < flatBytes) {
    std::memset(dstPtr + copyBytes, 0, flatBytes - copyBytes);
  }
  outBank = D9CCommandChunkWireUmaConstBank{
      .ringCursor = cursor,
      .stage = stage,
      .bank = dxmt9::d3d9::kUmaFlatBank,
      .regCount = static_cast<std::uint16_t>(flatRegs),
      .reserved = 0u,
  };
}

void writeUmaSubbankPayload(std::byte* dstPtr, const ConstShadow& shadow, std::uint16_t stage,
                            std::uint32_t bank, std::uint32_t bStart, std::uint32_t bRegs,
                            std::uint64_t cursor,
                            D9CCommandChunkWireUmaConstBank& outBank) noexcept {
  const std::size_t bankBytes = static_cast<std::size_t>(bRegs) * 16u;
  const std::size_t srcOff = static_cast<std::size_t>(bStart) * 16u;
  if (srcOff < shadow.values.size()) {
    const std::size_t copyBytes = std::min(bankBytes, shadow.values.size() - srcOff);
    std::memcpy(dstPtr, shadow.values.data() + srcOff, copyBytes);
    if (copyBytes < bankBytes) {
      std::memset(dstPtr + copyBytes, 0, bankBytes - copyBytes);
    }
  } else {
    std::memset(dstPtr, 0, bankBytes);
  }
  outBank = D9CCommandChunkWireUmaConstBank{
      .ringCursor = cursor,
      .stage = stage,
      .bank = static_cast<std::uint16_t>(bank),
      .regCount = static_cast<std::uint16_t>(bRegs),
      .reserved = 0u,
  };
}

void writeUmaUpSlicePayload(std::byte* dstPtr, const dxmt9::d3d9::pe::PeDrawPayloads& upPayloads,
                            std::size_t indexOffset, std::uint64_t cursor,
                            D9CCommandChunkWireUmaUp& outSlice) noexcept {
  outSlice = {.ringCursor = cursor,
              .vertexBytes = static_cast<std::uint32_t>(upPayloads.upVertex.size()),
              .indexBytes = static_cast<std::uint32_t>(upPayloads.upIndex.size())};
  std::memcpy(dstPtr, upPayloads.upVertex.data(), outSlice.vertexBytes);
  if (outSlice.indexBytes) {
    std::memcpy(dstPtr + indexOffset, upPayloads.upIndex.data(), outSlice.indexBytes);
  }
}

std::size_t computePendingConstBytesPayload(const PeConstDirtySummary& dirtySummary,
                                            std::uint32_t umaBankCount) noexcept {
  std::size_t pendingConstBytes = umaBankCount * sizeof(D9CCommandChunkWireUmaConstBank);
  static constexpr std::uint8_t kElemBytes[D9C_DRAW_PACKET_CONST_DELTA_COUNT] = {16u, 16u, 4u,
                                                                                 16u, 16u, 4u};
  std::uint8_t m = dirtySummary.activeMask;
  while (m != 0u) {
    const std::uint32_t k = static_cast<std::uint32_t>(std::countr_zero(m));
    m &= static_cast<std::uint8_t>(m - 1u);
    const auto& r = dirtySummary.ranges[k];
    pendingConstBytes += static_cast<std::size_t>(r.end - r.start) * kElemBytes[k];
  }
  return pendingConstBytes;
}

[[gnu::noinline]] bool emitZeroDeltaDrawPayload(
    PeProductionSemanticBatchOwner& semanticOwner, dxmt9::d3d9::pe::PeSemanticProducerKind producer,
    std::uint32_t recordType, const D9CCommandChunkWireDrawHeader& zeroDeltaHeader,
    std::uint64_t sourceOrd, std::uint64_t recordOrd) noexcept {
  return semanticOwner.tryAppendZeroDeltaDrawRecord(producer, recordType, zeroDeltaHeader,
                                                    sourceOrd, recordOrd);
}

[[gnu::noinline]] bool emitDirectSparseDrawPayload(
    PeProductionSemanticBatchOwner& semanticOwner, dxmt9::d3d9::pe::PeSemanticProducerKind producer,
    std::uint32_t recordType, const D9CCommandChunkWireDrawHeader& zeroDeltaHeader,
    PeHotStateShadow& peState, PeConstShadowBlock& peConsts,
    const dxmt9::d3d9::pe::PeBindingView& peBindingView, std::uint32_t curUnretainedStreams,
    bool submittedIndexBufferKnown, std::uint64_t submittedIndexBufferWireValue,
    bool chunkRetainedIndexBuffer, std::uint64_t sourceOrd, std::uint64_t recordOrd,
    PeProductionSemanticBatchOwner::PeDirectSparseDrawReceipt& receipt,
    const dxmt9::d3d9::pe::PeDrawPayloads& upPayloads, std::uint32_t inlineVsFloatLimit,
    std::uint32_t inlinePsFloatLimit, std::span<const D9CCommandChunkWireUmaConstBank> umaBanks,
    const PeConstDirtySummary* dirtySummary, const D9CCommandChunkWireUmaUp* sharedUp) noexcept {
  return semanticOwner.tryAppendDirectSparseDrawRecord(
      producer, recordType, zeroDeltaHeader, peState, peConsts, peBindingView, true,
      curUnretainedStreams, submittedIndexBufferKnown, submittedIndexBufferWireValue,
      chunkRetainedIndexBuffer, sourceOrd, recordOrd, receipt, upPayloads, inlineVsFloatLimit,
      inlinePsFloatLimit, umaBanks, dirtySummary, sharedUp);
}

[[gnu::noinline]] DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR bool stageUmaStageBanksPayload(
    const ConstShadow& shadow, std::uint16_t stage, std::uint32_t summaryIdx, std::uint32_t limit,
    const dxmt9::d3d9::pe::PeShaderConstMeta& meta, PeConstDirtySummary& dirtySummary,
    dxmt9::d3d9::UmaConstRingAllocator& constAlloc, std::byte* constRingData,
    std::array<D9CCommandChunkWireUmaConstBank, dxmt9::d3d9::kUmaMaxBanksPerDraw>& umaBanks,
    std::uint32_t& umaBankCount, bool count, PeProductionSemanticRecorderState::CommandStats& stats,
    std::uint32_t& indexedInlineMask, std::uint32_t& indexedFlatMask, bool& umaMiss) noexcept {
  const auto& rng = dirtySummary.ranges[summaryIdx];
  if (!rng.active) return false;
  using dxmt9::d3d9::pe::PeFloatTransport;
  const auto transport = meta.transport(rng.start, rng.end);
  if (transport == PeFloatTransport::Inline) {
    DXMT9_ASSERT(limit == (stage == 0u ? 256u : 224u) && rng.end <= limit);
    if (count) indexedInlineMask |= 1u << stage;
    return false;
  }
  if (transport == PeFloatTransport::Flat) {
    const std::uint32_t alignedSpan =
        dxmt9::d3d9::umaBankAlignedSpan(stage, dxmt9::d3d9::kUmaFlatBank);
    const auto allocRes = constAlloc.tryAllocateFastCachedNv(alignedSpan);
    if (!allocRes.ok || umaBankCount >= umaBanks.size()) {
      umaMiss = true;
      return false;
    }
    const std::uint32_t flatRegs = dxmt9::d3d9::umaBankRegCount(stage, dxmt9::d3d9::kUmaFlatBank);
    if (count) {
      indexedFlatMask |= 1u << stage;
      stats.constBytesWritten += static_cast<std::size_t>(flatRegs) * 16u;
      stats.constBytesReserved += alignedSpan;
    }
    writeUmaFlatBankPayload(constRingData + allocRes.physOffset, shadow, stage, flatRegs,
                            allocRes.cursor, umaBanks[umaBankCount++]);
    dirtySummary.clearBank(summaryIdx);
    return true;
  }
  const std::uint32_t firstBank = dxmt9::d3d9::umaBankForReg(stage, rng.start);
  const std::uint32_t lastBank = dxmt9::d3d9::umaBankForReg(stage, rng.end - 1u);
  for (std::uint32_t b = firstBank; b <= lastBank; ++b) {
    const std::uint32_t bStart = dxmt9::d3d9::umaBankStartReg(stage, b);
    const std::uint32_t bRegs = dxmt9::d3d9::umaBankRegCount(stage, b);
    const std::uint32_t bCheckEnd = std::min(bStart + bRegs, limit);
    if (!meta.readsDirtyBank(shadow.dirtyWords, bStart, bRegs)) {
      if (count && shadow.countDirtyInRange(bStart, bCheckEnd) != 0u) {
        stats.constBytesFiltered += bRegs * 16u;
      }
      continue;
    }
    const std::uint32_t alignedSpan = dxmt9::d3d9::umaBankAlignedSpan(stage, b);
    const auto allocRes = constAlloc.tryAllocateFastCachedNv(alignedSpan);
    if (!allocRes.ok || umaBankCount >= umaBanks.size()) {
      umaMiss = true;
      return false;
    }
    if (count) {
      stats.constBytesWritten += static_cast<std::size_t>(bRegs) * 16u;
      stats.constBytesReserved += alignedSpan;
    }
    writeUmaSubbankPayload(constRingData + allocRes.physOffset, shadow, stage, b, bStart, bRegs,
                           allocRes.cursor, umaBanks[umaBankCount++]);
  }
  dirtySummary.clearBank(summaryIdx);
  return true;
}

}  // namespace

// F-REC-1.9 Plane 1 (.textnv, eff <= RingPayload): zero-atomic steady-state
// in-chunk draw fast plane with cached UMA sub-allocation. Empty-chunk slot
// attachment, prefix/capacity flush, wide constant splitting, atomic
// gpuCompletedCursor/failStop refresh, and sharedUp __ATOMIC_RELEASE commit
// stay strictly in Plane 2 (appendDrawRecordFast).
DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DXMT9_PE_NV_NOINLINE_ATTR dxmt9::d3d9::pe::PeNvDrawFastOutcome
D3D9DeviceImpl::tryAppendDrawInChunkFastNv(
    dxmt9::d3d9::pe::PeSemanticProducerKind producer, std::uint32_t recordType,
    const D9CCommandChunkWireDrawHeader& zeroDeltaHeader,
    const dxmt9::d3d9::pe::PeDrawPayloads& upPayloads) noexcept {
  using Outcome = dxmt9::d3d9::pe::PeNvDrawFastOutcome;
  using Commit = dxmt9::d3d9::pe::PeNvDrawFastCommitIntent;
  using Fallback = dxmt9::d3d9::pe::PeNvDrawFastFallback;

  const auto& knobs = dxmt9::d3d9::pe::peHotKnobs;
  auto* const sr = semanticRecorderState_.get();
  auto* const semanticOwner = semanticBatchOwner();
  if (__builtin_expect(dev_ == nullptr || sr == nullptr || semanticOwner == nullptr ||
                           recorderState_.stateBlockTransaction.isPoisoned() ||
                           recorderState_.chunkTransaction.retryable() ||
                           dxmt9::d3d9::pe::dxmt9PeHotRecorderFaultsEnabledDirect() ||
                           !sr->sharedConstRingChecked,
                       0)) {
    return Outcome::needsFallback(Fallback::UnavailableOrFaults);
  }
  if (__builtin_expect(sr->occlusionHintBudget.readyForDraw() || !sr->peStagedUploadRanges.empty(),
                       0)) {
    return Outcome::needsFallback(Fallback::PendingQueryOrUpload);
  }
  const auto recordCountBefore = semanticOwner->size();
  if (__builtin_expect(recordCountBefore == 0u, 0)) {
    return Outcome::needsFallback(Fallback::EmptyChunkNeedsSlotAttach);
  }
  if (__builtin_expect(recordCountBefore == dxmt9::d3d9::pe::kCommandPrefixRecords &&
                           sr->firstWriterAfterPresent,
                       0)) {
    return Outcome::needsFallback(Fallback::PrefixCheckRequired);
  }

  const bool isIndexed = recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE;
  const bool isUp = recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                    recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP;
  const std::uint32_t vsFloatLimit = sr->boundVs.maxConstF;
  const std::uint32_t psFloatLimit = sr->boundPs.maxConstF;

  PeConstDirtySummary dirtySummary =
      recorderState_.peConsts.computeDirtySummary(vsFloatLimit, psFloatLimit);
  std::array<D9CCommandChunkWireUmaConstBank, dxmt9::d3d9::kUmaMaxBanksPerDraw> umaBanks{};
  std::uint32_t umaBankCount = 0u;
  const std::uint64_t savedUmaCursor = sr->sharedConstRingAlloc.writeCursor;
  bool vsUsedUma = false;
  bool psUsedUma = false;
  std::uint32_t indexedInlineMask = 0u;
  std::uint32_t indexedFlatMask = 0u;
  auto& constAlloc = sr->sharedConstRingAlloc;
  const bool canUseUma = sr->sharedConstRingActive && !sr->sharedConstRingFailStopped &&
                         sr->sharedConstRingHeader != nullptr && sr->sharedConstRingData != nullptr;

  if ((dirtySummary.ranges[0].active || dirtySummary.ranges[3].active) && canUseUma) {
    std::byte* const constRingData = sr->sharedConstRingData;
    bool umaMiss = false;
    if (dirtySummary.ranges[0].active) {
      vsUsedUma = stageUmaStageBanksPayload(
          recorderState_.peConsts.vsConstF, 0u, 0u, vsFloatLimit, sr->boundVs, dirtySummary,
          constAlloc, constRingData, umaBanks, umaBankCount, knobs.perfCounters, sr->commandStats,
          indexedInlineMask, indexedFlatMask, umaMiss);
    }
    if (!umaMiss && dirtySummary.ranges[3].active) {
      psUsedUma = stageUmaStageBanksPayload(
          recorderState_.peConsts.psConstF, 1u, 3u, psFloatLimit, sr->boundPs, dirtySummary,
          constAlloc, constRingData, umaBanks, umaBankCount, knobs.perfCounters, sr->commandStats,
          indexedInlineMask, indexedFlatMask, umaMiss);
    }
    if (__builtin_expect(umaMiss, 0)) {
      constAlloc.writeCursor = savedUmaCursor;
      return Outcome::needsFallback(Fallback::UmaCursorRefreshNeeded);
    }
  }

  const std::uint32_t inlineVsFloatLimit = vsUsedUma ? 0u : vsFloatLimit;
  const std::uint32_t inlinePsFloatLimit = psUsedUma ? 0u : psFloatLimit;
  const bool vsNeedsWideSplit =
      dirtySummary.ranges[0].active &&
      (dirtySummary.ranges[0].end - dirtySummary.ranges[0].start) >= 48u &&
      dirtySummary.ranges[0].end <= 256u;
  const bool psNeedsWideSplit =
      dirtySummary.ranges[3].active &&
      (dirtySummary.ranges[3].end - dirtySummary.ranges[3].start) >= 48u &&
      dirtySummary.ranges[3].end <= 256u;
  if (__builtin_expect(vsNeedsWideSplit || psNeedsWideSplit, 0)) {
    constAlloc.writeCursor = savedUmaCursor;
    return Outcome::needsFallback(Fallback::WideConstSplit);
  }

  const bool anyConstDirty = umaBankCount != 0u || dirtySummary.anyActive();
  const std::size_t pendingConstBytes =
      anyConstDirty ? computePendingConstBytesPayload(dirtySummary, umaBankCount) : 0u;
  D9CCommandChunkWireUmaUp upSlice{};
  if (isUp && canUseUma) {
    const auto layout =
        dxmt9::d3d9::umaUpLayout(upPayloads.upVertex.size(), upPayloads.upIndex.size());
    if (layout.span) {
      const auto allocation = constAlloc.tryAllocateFastCachedNv(layout.span);
      if (__builtin_expect(!allocation.ok, 0)) {
        constAlloc.writeCursor = savedUmaCursor;
        return Outcome::needsFallback(Fallback::UmaCursorRefreshNeeded);
      }
      writeUmaUpSlicePayload(sr->sharedConstRingData + allocation.physOffset, upPayloads,
                             layout.indexOffset, allocation.cursor, upSlice);
    }
  }
  const auto* sharedUp = upSlice.vertexBytes ? &upSlice : nullptr;
  const std::size_t upBytes =
      sharedUp ? sizeof(upSlice) : upPayloads.upVertex.size() + upPayloads.upIndex.size();
  const std::size_t estDrawPayload =
      sizeof(D9CCommandChunkWireDrawHeader) + 128u + pendingConstBytes + upBytes;

  const auto maxRecords = maxPendingCommandRecords();
  const auto maxBytes = maxPendingCommandBytes();
  const auto prior = semanticOwner->fastFrontier();
  const std::size_t priorHandles = prior.handleCount;
  const std::size_t priorPayload = prior.payloadBytes;
  if (__builtin_expect(
          recordCountBefore + 1u >= maxRecords || priorPayload + estDrawPayload >= maxBytes, 0)) {
    constAlloc.writeCursor = savedUmaCursor;
    return Outcome::needsFallback(Fallback::CapacityPreFlush);
  }
  if (__builtin_expect(!recorderState_.prepareChunkRecord(
                           recordType, estDrawPayload, false, recordCountBefore, priorHandles,
                           priorPayload, semanticOwner->retainedCount()),
                       0)) {
    constAlloc.writeCursor = savedUmaCursor;
    return Outcome::needsFallback(Fallback::SettlementPoison);
  }
  const auto sourceOrd = semanticOwner->nextSourceOrdinal();
  const auto recordOrd = semanticOwner->nextRecordOrdinal();

  const std::uint32_t unretainedStreams =
      isUp ? 0u : (sr->nonNullStreamMask & ~sr->chunkRetainedStreamMask);
  const bool bindingsChunkRetained =
      isUp ? false : (unretainedStreams == 0u && (!isIndexed || sr->chunkRetainedIndexBuffer));

  if (!isUp && bindingsChunkRetained && !recorderState_.peState.hasPendingHotState() &&
      !anyConstDirty) {
#ifndef NDEBUG
    if (isIndexed) {
      DXMT9_ASSERT(submittedIndexBufferKnown_);
      DXMT9_ASSERT(semanticOwner->referencesBuffer(recorderState_.peBindingView.indexBuffer));
    }
#endif
    const bool appended = emitZeroDeltaDrawPayload(*semanticOwner, producer, recordType,
                                                   zeroDeltaHeader, sourceOrd, recordOrd);
    if (__builtin_expect(!appended, 0)) {
      const bool settled = recorderState_.settleSemanticEmitter(
          false, semanticOwner->size(), priorHandles, priorPayload, semanticOwner->retainedCount());
      constAlloc.writeCursor = savedUmaCursor;
      return Outcome::needsFallback(settled ? Fallback::AdmissionFailedOrCapacity
                                            : Fallback::SettlementPoison);
    }
    const auto frontier = semanticOwner->fastFrontier();
    if (__builtin_expect(!recorderState_.settleSemanticEmitter(
                             true, frontier.recordCount, frontier.handleCount,
                             frontier.payloadBytes, semanticOwner->retainedCount()),
                         0)) {
      (void)recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                                 priorPayload, semanticOwner->retainedCount());
      constAlloc.writeCursor = savedUmaCursor;
      return Outcome::needsFallback(Fallback::SettlementPoison);
    }
    sr->cadenceBytes = frontier.payloadBytes;
    return Outcome::committedLocal();
  }

  PeProductionSemanticBatchOwner::PeDirectSparseDrawReceipt receipt{};
  const bool appended = emitDirectSparseDrawPayload(
      *semanticOwner, producer, recordType, zeroDeltaHeader, recorderState_.peState,
      recorderState_.peConsts, recorderState_.peBindingView, unretainedStreams,
      submittedIndexBufferKnown_, submittedIndexBufferWireValue_, sr->chunkRetainedIndexBuffer,
      sourceOrd, recordOrd, receipt, upPayloads, inlineVsFloatLimit, inlinePsFloatLimit,
      std::span<const D9CCommandChunkWireUmaConstBank>(umaBanks.data(), umaBankCount),
      &dirtySummary, sharedUp);
  if (__builtin_expect(!appended, 0)) {
    const bool settled = recorderState_.settleSemanticEmitter(
        false, semanticOwner->size(), priorHandles, priorPayload, semanticOwner->retainedCount());
    constAlloc.writeCursor = savedUmaCursor;
    return Outcome::needsFallback(settled ? Fallback::AdmissionFailedOrCapacity
                                          : Fallback::SettlementPoison);
  }
  const auto frontier = semanticOwner->fastFrontier();
  if (__builtin_expect(!recorderState_.settleSemanticEmitter(
                           true, frontier.recordCount, frontier.handleCount, frontier.payloadBytes,
                           semanticOwner->retainedCount()),
                       0)) {
    (void)recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                               priorPayload, semanticOwner->retainedCount());
    constAlloc.writeCursor = savedUmaCursor;
    return Outcome::needsFallback(Fallback::SettlementPoison);
  }
  sr->cadenceBytes = frontier.payloadBytes;
#ifndef NDEBUG
  if (sr->boundVs.indexedFloat) DXMT9_ASSERT(!recorderState_.peConsts.vsConstF.dirty());
  if (sr->boundPs.indexedFloat) DXMT9_ASSERT(!recorderState_.peConsts.psConstF.dirty());
#endif
  if (knobs.perfCounters && (indexedInlineMask || indexedFlatMask)) {
    auto& stats = sr->commandStats;
    stats.indexedFlatStages += std::popcount(indexedFlatMask);
    if (indexedFlatMask & 1u) stats.indexedFlatBytes += 256u * 16u;
    if (indexedFlatMask & 2u) stats.indexedFlatBytes += 224u * 16u;
    while (indexedInlineMask) {
      const auto stage = static_cast<std::uint32_t>(std::countr_zero(indexedInlineMask));
      indexedInlineMask &= indexedInlineMask - 1u;
      const auto& range = dirtySummary.ranges[stage * 3u];
      ++stats.indexedInlineStages;
      stats.indexedInlineBytes += (range.end - range.start) * 16u;
      stats.indexedInlineFullBytes += (stage == 0u ? 256u : 224u) * 16u;
    }
  }
  if (isUp && knobs.perfCounters) {
    auto& stats = sr->commandStats;
    if (sharedUp)
      ++stats.upShared;
    else
      ++stats.upInline;
  }
  sr->chunkRetainedStreamMask |= (receipt.emittedStreamMask & sr->nonNullStreamMask);
  if (receipt.hasIndexedReceipt) {
    submittedIndexBufferWireValue_ = receipt.indexedReceiptWire;
    submittedIndexBufferKnown_ = receipt.indexedReceiptBound;
    sr->chunkRetainedIndexBuffer = receipt.indexedReceiptBound;
  }
  if (sharedUp) {
    return Outcome::needsCommit(Commit{
        .publishedUmaCursor = constAlloc.writeCursor,
        .requiresUmaProducerPublish = true,
    });
  }
  return Outcome::committedLocal();
}

DXMT9_PE_EFFECT_RING_PAYLOAD_END

HRESULT D3D9DeviceImpl::appendDrawRecordFast(dxmt9::d3d9::pe::PeSemanticProducerKind producer,
                                             std::uint32_t recordType, std::size_t baseCadenceBytes,
                                             const D9CCommandChunkWireDrawHeader& zeroDeltaHeader,
                                             const dxmt9::d3d9::pe::PeDrawPayloads& upPayloads) {
  // F-REC-1.9: Try Plane 1 (.textnv) steady-state in-chunk fast path first.
  const auto nvOutcome =
      tryAppendDrawInChunkFastNv(producer, recordType, zeroDeltaHeader, upPayloads);
  if (__builtin_expect(nvOutcome.isCommittedLocal(), 1)) {
    return S_OK;
  }
  if (__builtin_expect(nvOutcome.isNeedsCommit(), 0)) {
    if (nvOutcome.commit.requiresUmaProducerPublish && semanticRecorderState_ &&
        semanticRecorderState_->sharedConstRingHeader) {
      __atomic_store_n(&semanticRecorderState_->sharedConstRingHeader->producerCursor,
                       nvOutcome.commit.publishedUmaCursor, __ATOMIC_RELEASE);
    }
    return S_OK;
  }
  if (__builtin_expect(
          nvOutcome.fallback == dxmt9::d3d9::pe::PeNvDrawFastFallback::SettlementPoison, 0)) {
    (void)recorderState_.chunkTransaction.poison();
    poisonStateBlockTransaction();
    clearSemanticRecordInput();
    return D3DERR_DEVICELOST;
  }

  // F-REC-1.4: caller holds the single top-level synchronization boundary.
  const HRESULT queryHr = prepareQuerySubmissionForDrawLocked();
  if (FAILED(queryHr)) return queryHr;
  const auto& knobs = dxmt9::d3d9::pe::peHotKnobs;
  const bool faultsEnabled = dxmt9::d3d9::pe::dxmt9PeHotRecorderFaultsEnabledDirect();
  const bool isIndexed = recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE;
  const bool isUp = recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                    recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP;
  auto* const semanticOwner = semanticBatchOwner();
  if (semanticRecorderState_ && !semanticRecorderState_->peStagedUploadRanges.empty()) {
    const HRESULT uploadHr =
        maybeEmitInStreamSharedUploadRangesLocked(/*allowFlushBeforeDiscard=*/true);
    if (FAILED(uploadHr)) return uploadHr;
  }

  if (!recorderState_.stateBlockTransaction.isPoisoned() && dev_ != nullptr && !faultsEnabled &&
      semanticRecorderState_ != nullptr && semanticOwner != nullptr &&
      !recorderState_.chunkTransaction.retryable()) {
    const std::uint32_t vsFloatLimit = semanticRecorderState_->boundVs.maxConstF;
    const std::uint32_t psFloatLimit = semanticRecorderState_->boundPs.maxConstF;
    if (__builtin_expect(!semanticRecorderState_->sharedConstRingChecked, 0)) {
      semanticRecorderState_->sharedConstRingChecked = true;
      const auto* sp = semanticRecorderState_->sharedQueueProgress;
      if (sp != nullptr &&
          (__atomic_load_n(&sp->sharedFlags, __ATOMIC_ACQUIRE) &
           D9C_SHARED_PROGRESS_FLAG_CONST_RING) != 0u &&
          dxmt9::d3d9::sharedRingRangeFitsClient(
              sp->sharedConstRingAddr,
              dxmt9::d3d9::sharedConstRingTotalBytes(sp->sharedConstRingCapacity))) {
        auto* hdr = reinterpret_cast<D9CSharedConstRingHeader*>(
            static_cast<std::uintptr_t>(sp->sharedConstRingAddr));
        semanticRecorderState_->sharedConstRingHeader = hdr;
        semanticRecorderState_->sharedConstRingData = reinterpret_cast<std::byte*>(hdr + 1);
        semanticRecorderState_->sharedConstRingAlloc.capacity =
            static_cast<std::uint32_t>(sp->sharedConstRingCapacity);
        semanticRecorderState_->sharedConstRingAlloc.writeCursor = 0u;
        semanticRecorderState_->sharedConstRingAlloc.cachedCompleted = 0u;
        semanticRecorderState_->sharedConstRingActive = true;
      }
    }

    // Single-scan dirty constant summary: computed ONCE per draw and threaded
    // through UMA staging, wide-run splitting, byte estimation, and direct draw
    // packet emission (replacing up to 5 redundant dirtyRangeBelow() scans).
    PeConstDirtySummary dirtySummary =
        recorderState_.peConsts.computeDirtySummary(vsFloatLimit, psFloatLimit);
    std::array<D9CCommandChunkWireUmaConstBank, dxmt9::d3d9::kUmaMaxBanksPerDraw> umaBanks{};
    std::uint32_t umaBankCount = 0u;
    std::uint64_t savedUmaCursor = semanticRecorderState_->sharedConstRingAlloc.writeCursor;
    bool vsUsedUma = false;
    bool psUsedUma = false;
    std::uint32_t indexedInlineMask = 0u;
    std::uint32_t indexedFlatMask = 0u;
    if (semanticRecorderState_->sharedConstRingActive &&
        semanticRecorderState_->sharedConstRingHeader != nullptr) {
      semanticRecorderState_->sharedConstRingFailStopped =
          __atomic_load_n(&semanticRecorderState_->sharedConstRingHeader->failStop,
                          __ATOMIC_ACQUIRE) != 0u;
    }
    if ((dirtySummary.ranges[0].active || dirtySummary.ranges[3].active) &&
        semanticRecorderState_->sharedConstRingActive &&
        semanticRecorderState_->sharedConstRingHeader != nullptr &&
        !semanticRecorderState_->sharedConstRingFailStopped) {
      auto* const constRingHdr = semanticRecorderState_->sharedConstRingHeader;
      std::byte* const constRingData = semanticRecorderState_->sharedConstRingData;
      auto& constAlloc = semanticRecorderState_->sharedConstRingAlloc;
      auto stageUmaStageBanks =
          [&](const ConstShadow& shadow, std::uint16_t stage, std::uint32_t summaryIdx,
              std::uint32_t limit,
              const dxmt9::d3d9::pe::PeShaderConstMeta& meta) noexcept -> bool {
        const auto& rng = dirtySummary.ranges[summaryIdx];
        if (!rng.active) return false;
        const bool count = knobs.perfCounters;
        auto& stats = semanticRecorderState_->commandStats;
        using dxmt9::d3d9::pe::PeFloatTransport;
        const auto transport = meta.transport(rng.start, rng.end);
        if (transport == PeFloatTransport::Inline) {
          // IndexedConstTransport.SettledRegistersAgree. The existing sparse
          // writer owns settlement, including the fresh scan on a retry.
          DXMT9_ASSERT(limit == (stage == 0u ? 256u : 224u) && rng.end <= limit);
          if (count) indexedInlineMask |= 1u << stage;
          return false;
        }
        if (transport == PeFloatTransport::Flat) {
          const std::uint32_t alignedSpan =
              dxmt9::d3d9::umaBankAlignedSpan(stage, dxmt9::d3d9::kUmaFlatBank);
          const auto allocRes = constAlloc.tryAllocateCached(alignedSpan, [&]() noexcept {
            return __atomic_load_n(&constRingHdr->gpuCompletedCursor, __ATOMIC_ACQUIRE);
          });
          if (!allocRes.ok || umaBankCount >= umaBanks.size()) {
            if (count) ++stats.indexedRingFallbacks;
            return false;
          }
          const std::uint32_t flatRegs =
              dxmt9::d3d9::umaBankRegCount(stage, dxmt9::d3d9::kUmaFlatBank);
          const std::size_t flatBytes = static_cast<std::size_t>(flatRegs) * 16u;
          if (count) {
            indexedFlatMask |= 1u << stage;
            stats.constBytesWritten += flatBytes;
            stats.constBytesReserved += alignedSpan;
          }
          writeUmaFlatBankPayload(constRingData + allocRes.physOffset, shadow, stage, flatRegs,
                                  allocRes.cursor, umaBanks[umaBankCount++]);
          dirtySummary.clearBank(summaryIdx);
          return true;
        }
        const std::uint64_t stageSavedCursor = constAlloc.writeCursor;
        const std::uint32_t stageSavedCount = umaBankCount;
        const std::uint32_t firstBank = dxmt9::d3d9::umaBankForReg(stage, rng.start);
        const std::uint32_t lastBank = dxmt9::d3d9::umaBankForReg(stage, rng.end - 1u);
        for (std::uint32_t b = firstBank; b <= lastBank; ++b) {
          const std::uint32_t bStart = dxmt9::d3d9::umaBankStartReg(stage, b);
          const std::uint32_t bRegs = dxmt9::d3d9::umaBankRegCount(stage, b);
          const std::uint32_t bCheckEnd = std::min(bStart + bRegs, limit);
          if (!meta.readsDirtyBank(shadow.dirtyWords, bStart, bRegs)) {
            if (count && shadow.countDirtyInRange(bStart, bCheckEnd) != 0u) {
              stats.constBytesFiltered += bRegs * 16u;
            }
            continue;
          }
          const std::uint32_t alignedSpan = dxmt9::d3d9::umaBankAlignedSpan(stage, b);
          const auto allocRes = constAlloc.tryAllocateCached(alignedSpan, [&]() noexcept {
            return __atomic_load_n(&constRingHdr->gpuCompletedCursor, __ATOMIC_ACQUIRE);
          });
          if (!allocRes.ok || umaBankCount >= umaBanks.size()) {
            if (count) ++stats.subbankRingFallbacks;
            constAlloc.writeCursor = stageSavedCursor;
            umaBankCount = stageSavedCount;
            return false;
          }
          const std::size_t bankBytes = static_cast<std::size_t>(bRegs) * 16u;
          if (count) {
            stats.constBytesWritten += bankBytes;
            stats.constBytesReserved += alignedSpan;
          }
          writeUmaSubbankPayload(constRingData + allocRes.physOffset, shadow, stage, b, bStart,
                                 bRegs, allocRes.cursor, umaBanks[umaBankCount++]);
        }
        // Suppress inline fallback even when every candidate was filtered.
        // Only accepted descriptors clear their corresponding shadow bits.
        dirtySummary.clearBank(summaryIdx);
        return true;
      };
      if (dirtySummary.ranges[0].active) {
        vsUsedUma = stageUmaStageBanks(recorderState_.peConsts.vsConstF, 0u, 0u, vsFloatLimit,
                                       semanticRecorderState_->boundVs);
      }
      if (dirtySummary.ranges[3].active) {
        psUsedUma = stageUmaStageBanks(recorderState_.peConsts.psConstF, 1u, 3u, psFloatLimit,
                                       semanticRecorderState_->boundPs);
      }
    }

    const std::uint32_t inlineVsFloatLimit = vsUsedUma ? 0u : vsFloatLimit;
    const std::uint32_t inlinePsFloatLimit = psUsedUma ? 0u : psFloatLimit;
    const bool vsNeedsWideSplit =
        dirtySummary.ranges[0].active &&
        (dirtySummary.ranges[0].end - dirtySummary.ranges[0].start) >= 48u &&
        dirtySummary.ranges[0].end <= 256u;
    const bool psNeedsWideSplit =
        dirtySummary.ranges[3].active &&
        (dirtySummary.ranges[3].end - dirtySummary.ranges[3].start) >= 48u &&
        dirtySummary.ranges[3].end <= 256u;
    // Phase 1B: Split wide disjoint VS/PS float constant bounding boxes using
    // the exact dirtyWords bitmap when a clean gap >= 16 registers separates
    // leading dirty runs from the tail run, avoiding 10-25x wire amplification.
    if (__builtin_expect(vsNeedsWideSplit || psNeedsWideSplit, 0)) {
      auto splitWideConstRuns = [&](ConstShadow& shadow, std::uint32_t summaryIdx,
                                    std::uint32_t limit,
                                    dxmt9::d3d9::pe::PeSemanticProducerKind constProducer,
                                    std::uint32_t constRecordType) noexcept -> HRESULT {
        // Extract contiguous dirty runs strictly below limit (merging gaps < 16 registers).
        struct Run {
          std::uint32_t start = 0u;
          std::uint32_t end = 0u;
        };
        std::array<Run, 8> runs{};
        std::uint32_t runCount = 0u;
        std::uint32_t curStart = 0xffffffffu;
        std::uint32_t curEnd = 0u;
        const std::uint32_t capped = std::min<std::uint32_t>(limit, 256u);
        const std::uint32_t lastWord = (capped - 1u) >> ConstShadow::kDirtyWordShift;
        for (std::uint32_t w = 0u; w <= lastWord; ++w) {
          ConstShadow::DirtyWord bits = shadow.dirtyWords[w];
          if (w == lastWord) {
            const std::uint32_t rem = ((capped - 1u) & ConstShadow::kDirtyWordMask) + 1u;
            if (rem < ConstShadow::kDirtyWordBits) {
              bits &= (ConstShadow::DirtyWord{1} << rem) - 1u;
            }
          }
          while (bits != 0u) {
            const std::uint32_t bit = static_cast<std::uint32_t>(std::countr_zero(bits));
            bits &= bits - 1u;
            const std::uint32_t reg = (w << ConstShadow::kDirtyWordShift) + bit;
            if (curStart == 0xffffffffu) {
              curStart = reg;
              curEnd = reg + 1u;
            } else if (reg < curEnd + 16u) {
              curEnd = reg + 1u;
            } else {
              if (runCount < runs.size()) {
                runs[runCount++] = {curStart, curEnd};
              } else {
                runs.back().end = curEnd;
              }
              curStart = reg;
              curEnd = reg + 1u;
            }
          }
        }
        if (curStart != 0xffffffffu) {
          if (runCount < runs.size()) {
            runs[runCount++] = {curStart, curEnd};
          } else {
            runs.back().end = curEnd;
          }
        }
        if (runCount < 2u) return S_OK;
        const auto maxRecs = maxPendingCommandRecords();
        const auto maxBytes = maxPendingCommandBytes();
        bool emittedAny = false;
        // Emit leading runs [0 .. runCount-2] as compact constant records, leaving
        // only the tight final run [runCount-1] for inline const delta.
        for (std::uint32_t ri = 0u; ri + 1u < runCount; ++ri) {
          const std::uint32_t rStart = runs[ri].start;
          const std::uint32_t rCount = runs[ri].end - runs[ri].start;
          const std::size_t rBytes = static_cast<std::size_t>(rCount) * 16u;
          const std::size_t recCountBefore = semanticOwner->size();
          const auto prior = semanticOwner->fastFrontier();
          const std::size_t priorPayload = recCountBefore != 0u ? prior.payloadBytes : 0u;
          if (recCountBefore + 2u >= maxRecs || priorPayload + rBytes + 64u >= maxBytes ||
              static_cast<std::size_t>(runs[ri].end) * 16u > shadow.values.size()) {
            break;
          }
          if (recCountBefore == 0u) {
            ensureDirectRingSlotAttachedLocked();
          }
          const std::size_t priorHandles = recCountBefore != 0u ? prior.handleCount : 0u;
          if (!recorderState_.prepareChunkRecord(constRecordType, rBytes + 16u, false,
                                                 recCountBefore, priorHandles, priorPayload,
                                                 semanticOwner->retainedCount())) {
            poisonStateBlockTransaction();
            return D3DERR_DEVICELOST;
          }
          dxmt9::d3d9::pe::PeSemanticConstantRecordInput cin{};
          cin.producer = constProducer;
          cin.recordType = constRecordType;
          cin.sourceOrdinal = semanticOwner->nextSourceOrdinal();
          cin.recordOrdinal = semanticOwner->nextRecordOrdinal();
          cin.setConst.startRegister = rStart;
          cin.setConst.registerCount = rCount;
          cin.constantBytes = std::span<const std::byte>(
              reinterpret_cast<const std::byte*>(shadow.values.data() +
                                                 static_cast<std::size_t>(rStart) * 16u),
              rBytes);
          const bool ok = semanticOwner->appendOwnedRecord(cin, [&]() noexcept {
            shadow.clearDirtyRange(rStart, runs[ri].end);
            return true;
          });
          if (!ok) {
            (void)recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                                       priorPayload,
                                                       semanticOwner->retainedCount());
            break;
          }
          const auto frontier = semanticOwner->fastFrontier();
          if (!recorderState_.settleSemanticEmitter(true, frontier.recordCount,
                                                    frontier.handleCount, frontier.payloadBytes,
                                                    semanticOwner->retainedCount())) {
            poisonStateBlockTransaction();
            return D3DERR_DEVICELOST;
          }
          semanticRecorderState_->cadenceBytes = frontier.payloadBytes;
          emittedAny = true;
        }
        if (emittedAny) {
          std::uint32_t ns = 0u;
          std::uint32_t ne = 0u;
          if (shadow.dirtyRangeBelow(limit, ns, ne)) {
            dirtySummary.ranges[summaryIdx] = {ns, ne, true};
          } else {
            dirtySummary.clearBank(summaryIdx);
          }
        }
        return S_OK;
      };
      if (vsNeedsWideSplit) {
        const HRESULT vsSplitHr =
            splitWideConstRuns(recorderState_.peConsts.vsConstF, 0u, inlineVsFloatLimit,
                               dxmt9::d3d9::pe::PeSemanticProducerKind::VsFloatConstant,
                               D9C_COMMAND_RECORD_SET_VS_CONST_F);
        if (FAILED(vsSplitHr)) {
          semanticRecorderState_->sharedConstRingAlloc.writeCursor = savedUmaCursor;
          return vsSplitHr;
        }
      }
      if (psNeedsWideSplit) {
        const HRESULT psSplitHr =
            splitWideConstRuns(recorderState_.peConsts.psConstF, 3u, inlinePsFloatLimit,
                               dxmt9::d3d9::pe::PeSemanticProducerKind::PsFloatConstant,
                               D9C_COMMAND_RECORD_SET_PS_CONST_F);
        if (FAILED(psSplitHr)) {
          semanticRecorderState_->sharedConstRingAlloc.writeCursor = savedUmaCursor;
          return psSplitHr;
        }
      }
    }

    const bool anyConstDirty = umaBankCount != 0u || dirtySummary.anyActive();
    const std::size_t pendingConstBytes =
        anyConstDirty ? computePendingConstBytesPayload(dirtySummary, umaBankCount) : 0u;
    D9CCommandChunkWireUmaUp upSlice{};
    if (isUp && semanticRecorderState_->sharedConstRingActive) {
      auto& sr = *semanticRecorderState_;
      const auto* hdr = sr.sharedConstRingHeader;
      const auto layout =
          dxmt9::d3d9::umaUpLayout(upPayloads.upVertex.size(), upPayloads.upIndex.size());
      if (hdr && sr.sharedConstRingData && layout.span &&
          __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) == 0u) {
        const auto allocation = sr.sharedConstRingAlloc.tryAllocateCached(layout.span, [&] {
          return __atomic_load_n(&hdr->gpuCompletedCursor, __ATOMIC_ACQUIRE);
        });
        if (allocation.ok) {
          writeUmaUpSlicePayload(sr.sharedConstRingData + allocation.physOffset, upPayloads,
                                 layout.indexOffset, allocation.cursor, upSlice);
        }
      }
    }
    const auto* sharedUp = upSlice.vertexBytes ? &upSlice : nullptr;
    const std::size_t upBytes =
        sharedUp ? sizeof(upSlice) : upPayloads.upVertex.size() + upPayloads.upIndex.size();
    const std::size_t estDrawPayload =
        sizeof(D9CCommandChunkWireDrawHeader) + 128u + pendingConstBytes + upBytes;

    // Phase 1B: Pre-flush directly on the fast path using actual wire payload
    // bytes instead of falling out to the slow SparseStatePlan cliff on seal.
    const auto maxRecords = maxPendingCommandRecords();
    const auto maxBytes = maxPendingCommandBytes();
    {
      const auto recordCountBefore = semanticOwner->size();
      const auto prior = semanticOwner->fastFrontier();
      const std::size_t priorPayload = recordCountBefore != 0u ? prior.payloadBytes : 0u;
      const bool capacity =
          recordCountBefore + 1u >= maxRecords || priorPayload + estDrawPayload >= maxBytes;
      bool prefix = false;
      if (__builtin_expect(recordCountBefore == dxmt9::d3d9::pe::kCommandPrefixRecords &&
                               !capacity && semanticRecorderState_->firstWriterAfterPresent,
                           0)) {
        auto& sr = *semanticRecorderState_;
        if (knobs.perfCounters) ++sr.commandStats.prefixChecks;
        const auto* hdr = sr.sharedCommandRingHeader.load(std::memory_order_acquire);
        if (sr.sharedCommandRingActive.load(std::memory_order_acquire) && hdr &&
            semanticOwner->hasDirectRingSlot() && !semanticOwner->hasReadback() &&
            !semanticOwner->hasPresent()) {
          prefix = dxmt9::d3d9::pe::shouldPublishCommandPrefix(
              sr.firstWriterAfterPresent, recordCountBefore, sr.occlusionHintBudget.groupPending(),
              __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_ACQUIRE) != 0u,
              __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u, sr.sharedCommandRingSeqToken,
              __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE), sr.wirePresentOrdinal,
              __atomic_load_n(&hdr->completedPresentOrdinal, __ATOMIC_ACQUIRE),
              sr.prefixCadence.consecutiveGpuIdlePresents);
          if (!prefix && knobs.perfCounters) {
            if (sr.occlusionHintBudget.groupPending())
              ++sr.commandStats.prefixGrouped;
            else if (sr.prefixCadence.isCpuBoundSuppressed())
              ++sr.commandStats.prefixCpuBound;
            else
              ++sr.commandStats.prefixBusy;
          }
        }
      }
      if (__builtin_expect(recordCountBefore > 0u && (capacity || prefix), 0)) {
        const HRESULT flushHr = flushPendingCommandChunk(PeRecorderFlushReason::CapacityPre);
        if (FAILED(flushHr)) {
          semanticRecorderState_->sharedConstRingAlloc.writeCursor = savedUmaCursor;
          return flushHr;
        }
        if (prefix && knobs.perfCounters) ++semanticRecorderState_->commandStats.prefixPublications;
      }
    }

    const auto commitDirectDraw = [&](std::size_t /*cadenceBytes*/, auto&& appendFn) -> HRESULT {
      const auto recordCountBefore = semanticOwner->size();
      const auto prior = semanticOwner->fastFrontier();
      const std::size_t priorHandles = recordCountBefore != 0u ? prior.handleCount : 0u;
      const std::size_t priorPayload = recordCountBefore != 0u ? prior.payloadBytes : 0u;
      if (__builtin_expect(
              recordCountBefore + 1u >= maxRecords || priorPayload + estDrawPayload >= maxBytes,
              0)) {
        return S_FALSE;
      }
      if (__builtin_expect(recordCountBefore == 0u, 0)) {
        ensureDirectRingSlotAttachedLocked();
      }
      if (__builtin_expect(!recorderState_.prepareChunkRecord(
                               recordType, estDrawPayload, false, recordCountBefore, priorHandles,
                               priorPayload, semanticOwner->retainedCount()),
                           0)) {
        poisonStateBlockTransaction();
        clearSemanticRecordInput();
        return D3DERR_DEVICELOST;
      }
      const auto sourceOrdinal = semanticOwner->nextSourceOrdinal();
      const auto recordOrdinal = semanticOwner->nextRecordOrdinal();
      if (__builtin_expect(appendFn(sourceOrdinal, recordOrdinal), 1)) {
        const auto frontier = semanticOwner->fastFrontier();
        if (__builtin_expect(!recorderState_.settleSemanticEmitter(
                                 true, frontier.recordCount, frontier.handleCount,
                                 frontier.payloadBytes, semanticOwner->retainedCount()),
                             0)) {
          (void)recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                                     priorPayload, semanticOwner->retainedCount());
          (void)recorderState_.chunkTransaction.poison();
          poisonStateBlockTransaction();
          return D3DERR_DEVICELOST;
        }
        semanticRecorderState_->cadenceBytes = frontier.payloadBytes;
        return S_OK;
      }
      if (!recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                                priorPayload, semanticOwner->retainedCount())) {
        (void)recorderState_.chunkTransaction.poison();
        poisonStateBlockTransaction();
        clearSemanticRecordInput();
        return D3DERR_DEVICELOST;
      }
      return S_FALSE;
    };

    const std::uint32_t unretainedStreams =
        isUp ? 0u
             : (semanticRecorderState_->nonNullStreamMask &
                ~semanticRecorderState_->chunkRetainedStreamMask);
    const bool bindingsChunkRetained =
        isUp ? false
             : (unretainedStreams == 0u &&
                (!isIndexed || semanticRecorderState_->chunkRetainedIndexBuffer));

    if (!isUp && bindingsChunkRetained && !recorderState_.peState.hasPendingHotState() &&
        !anyConstDirty) {
#ifndef NDEBUG
      if (isIndexed) {
        DXMT9_ASSERT(submittedIndexBufferKnown_);
        DXMT9_ASSERT(semanticOwner->referencesBuffer(recorderState_.peBindingView.indexBuffer));
      }
#endif
      const HRESULT fastHr = commitDirectDraw(
          baseCadenceBytes, [&](std::uint64_t sourceOrd, std::uint64_t recordOrd) noexcept {
            return emitZeroDeltaDrawPayload(*semanticOwner, producer, recordType, zeroDeltaHeader,
                                            sourceOrd, recordOrd);
          });
      if (fastHr != S_FALSE) return fastHr;
    } else {
      for (int attempt = 0; attempt < 2; ++attempt) {
        const std::uint32_t curUnretainedStreams =
            isUp ? 0u
                 : (semanticRecorderState_->nonNullStreamMask &
                    ~semanticRecorderState_->chunkRetainedStreamMask);
        PeProductionSemanticBatchOwner::PeDirectSparseDrawReceipt receipt{};
        const HRESULT fastHr = commitDirectDraw(
            baseCadenceBytes + pendingConstBytes,
            [&](std::uint64_t sourceOrd, std::uint64_t recordOrd) noexcept {
              return emitDirectSparseDrawPayload(
                  *semanticOwner, producer, recordType, zeroDeltaHeader, recorderState_.peState,
                  recorderState_.peConsts, recorderState_.peBindingView, curUnretainedStreams,
                  submittedIndexBufferKnown_, submittedIndexBufferWireValue_,
                  semanticRecorderState_->chunkRetainedIndexBuffer, sourceOrd, recordOrd, receipt,
                  upPayloads, inlineVsFloatLimit, inlinePsFloatLimit,
                  std::span<const D9CCommandChunkWireUmaConstBank>(umaBanks.data(), umaBankCount),
                  attempt == 0 ? &dirtySummary : nullptr, sharedUp);
            });
        if (fastHr == S_OK) {
#ifndef NDEBUG
          // IndexedConstTransport.IndexedReadsAgree. An indexed stage has no
          // invisible tail. Successful admission must cover every pending bit.
          if (semanticRecorderState_->boundVs.indexedFloat)
            DXMT9_ASSERT(!recorderState_.peConsts.vsConstF.dirty());
          if (semanticRecorderState_->boundPs.indexedFloat)
            DXMT9_ASSERT(!recorderState_.peConsts.psConstF.dirty());
#endif
          if (knobs.perfCounters && (indexedInlineMask || indexedFlatMask)) {
            auto& stats = semanticRecorderState_->commandStats;
            stats.indexedFlatStages += std::popcount(indexedFlatMask);
            if (indexedFlatMask & 1u) stats.indexedFlatBytes += 256u * 16u;
            if (indexedFlatMask & 2u) stats.indexedFlatBytes += 224u * 16u;
            while (indexedInlineMask) {
              const auto stage = static_cast<std::uint32_t>(std::countr_zero(indexedInlineMask));
              indexedInlineMask &= indexedInlineMask - 1u;
              const auto& range = dirtySummary.ranges[stage * 3u];
              ++stats.indexedInlineStages;
              stats.indexedInlineBytes += (range.end - range.start) * 16u;
              stats.indexedInlineFullBytes += (stage == 0u ? 256u : 224u) * 16u;
            }
          }
          if (sharedUp) {
            // The append owns the snapshot now. No failed reservation or
            // capacity retry may make an unadmitted range visible.
            __atomic_store_n(&semanticRecorderState_->sharedConstRingHeader->producerCursor,
                             semanticRecorderState_->sharedConstRingAlloc.writeCursor,
                             __ATOMIC_RELEASE);
          }
          if (isUp && knobs.perfCounters) {
            auto& stats = semanticRecorderState_->commandStats;
            if (sharedUp)
              ++stats.upShared;
            else
              ++stats.upInline;
          }
          semanticRecorderState_->chunkRetainedStreamMask |=
              (receipt.emittedStreamMask & semanticRecorderState_->nonNullStreamMask);
          if (receipt.hasIndexedReceipt) {
            submittedIndexBufferWireValue_ = receipt.indexedReceiptWire;
            submittedIndexBufferKnown_ = receipt.indexedReceiptBound;
            semanticRecorderState_->chunkRetainedIndexBuffer = receipt.indexedReceiptBound;
          }
          return S_OK;
        }
        if (fastHr != S_FALSE) {
          semanticRecorderState_->sharedConstRingAlloc.writeCursor = savedUmaCursor;
          return fastHr;
        }
        if (attempt == 0 && semanticOwner->size() > 0u &&
            semanticOwner->lastAdmissionFailure() ==
                PeProductionSemanticBatchOwner::AdmissionFailure::Capacity) {
          if (knobs.perfCounters) ++semanticRecorderState_->commandStats.sparseCapacityRetries;
          const HRESULT flushHr = flushPendingCommandChunk(PeRecorderFlushReason::CapacityPre);
          if (FAILED(flushHr)) {
            semanticRecorderState_->sharedConstRingAlloc.writeCursor = savedUmaCursor;
            return flushHr;
          }
          continue;
        }
        break;
      }
      semanticRecorderState_->sharedConstRingAlloc.writeCursor = savedUmaCursor;
    }
  }

  if (isUp) {
    return S_FALSE;
  }

  dxmt9::d3d9::pe::PeDrawParams params{};
  params.recordType = recordType;
  params.primitiveType = zeroDeltaHeader.primitiveType;
  params.startVertex = zeroDeltaHeader.startVertex;
  params.baseVertex = zeroDeltaHeader.baseVertex;
  params.minVertex = zeroDeltaHeader.minVertex;
  params.numVertices = zeroDeltaHeader.numVertices;
  params.startIndex = zeroDeltaHeader.startIndex;
  params.primitiveCount = zeroDeltaHeader.primitiveCount;
  params.stride = zeroDeltaHeader.stride;
  params.indexFormat = zeroDeltaHeader.indexFormat;

  recorderState_.peSparsePayloads = dxmt9::d3d9::pe::PeDrawPayloads{};

  std::size_t constantPayloadBytes = 0u;
  const bool built = withHeldRecorderCapability([&](const auto& access) noexcept {
    if (!buildSparseStatePlanForRecord(access, params, true)) {
      return false;
    }
    const auto* const source = semanticRecorderState_->stagedSparsePlan.source(access);
    if (!source) return false;
    constantPayloadBytes = dxmt9::d3d9::pe::peSemanticConstantPayloadBytes(true, [&]() noexcept {
      return dxmt9::d3d9::pe::sparseStatePlanConstantPayloadBytes(*source);
    });
    return true;
  });
  if (!built) return D3DERR_INVALIDCALL;
  armSemanticSparsePlan(producer, recordType);
  return appendRecord(recordType, baseCadenceBytes + constantPayloadBytes);
}

HRESULT D3D9DeviceImpl::appendDrawPrimitiveRecord(D3DPRIMITIVETYPE type, UINT startVertex,
                                                  UINT count) {
  if (!checkedPrimitiveVertexCountOpt(type, count)) {
    return D3DERR_INVALIDCALL;
  }
  D9CCommandChunkWireDrawHeader zeroDeltaHeader{};
  zeroDeltaHeader.primitiveType = static_cast<std::uint32_t>(type);
  zeroDeltaHeader.startVertex = startVertex;
  zeroDeltaHeader.primitiveCount = count;
  return appendDrawRecordFast(dxmt9::d3d9::pe::PeSemanticProducerKind::DrawPrimitive,
                              D9C_COMMAND_RECORD_DRAW_PRIMITIVE, kStableDrawPrimitiveCadenceBytes,
                              zeroDeltaHeader);
}

HRESULT D3D9DeviceImpl::appendDrawIndexedPrimitiveRecord(D3DPRIMITIVETYPE type, INT baseVertex,
                                                         UINT minVertex, UINT numVertices,
                                                         UINT startIndex, UINT count) {
  if (!checkedPrimitiveVertexCountOpt(type, count)) {
    return D3DERR_INVALIDCALL;
  }
  D9CCommandChunkWireDrawHeader zeroDeltaHeader{};
  zeroDeltaHeader.primitiveType = static_cast<std::uint32_t>(type);
  zeroDeltaHeader.baseVertex = baseVertex;
  zeroDeltaHeader.minVertex = minVertex;
  zeroDeltaHeader.numVertices = numVertices;
  zeroDeltaHeader.startIndex = startIndex;
  zeroDeltaHeader.primitiveCount = count;
  return appendDrawRecordFast(dxmt9::d3d9::pe::PeSemanticProducerKind::DrawIndexedPrimitive,
                              D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE,
                              kStableDrawIndexedPrimitiveCadenceBytes, zeroDeltaHeader);
}
