/* src/d3d9/pe/device/d3d9_pe_device_recorder.cpp — cold recorder settlement/flush.
 *
 * Commit, cleanup, and constant-drain paths are intentionally out of the
 * device class header. The hot owner calls these semantic cold boundaries
 * normally; the generic append envelope remains header-defined for its
 * recorder/cold-COM instantiations. */
// @formal-binding: domain=pe lean=Dxmt9Semantics.PeChunkCommitSemantics tla=formal/tla/pe/PeRecorderCommit.tla
// @formal-binding: domain=pe lean=Dxmt9Semantics.PeEffectPlaneSemantics tla=formal/tla/pe/PeNonVolatilePlaneBoundary.tla

#include "pe/device/d3d9_pe_device_impl.hpp"
#include "pe/lifetime/d3d9_pe_recorder_fault.hpp"
#include "pe/recorder/d3d9_pe_append_preparation.hpp"
#include "pe/recorder/d3d9_pe_query_stall.hpp"
#include "pe/recorder/d3d9_pe_recorder_settlement.hpp"
#include "pe/recorder/d3d9_pe_recorder_transaction.hpp"
#include "pe/abi/d3d9_pe_nv_plane.hpp"
#include "pe/device/d3d9_pe_trace.hpp"
#include "wire/d3d9_present_pacing_policy.hpp"
#include "wire/d3d9_shared_command_ring_policy.hpp"
#include "util_diagnostic_report.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string_view>
#include <thread>

namespace {
std::uint64_t pePerfQpcNow() noexcept {
#if defined(_WIN32)
  LARGE_INTEGER value{};
  return QueryPerformanceCounter(&value) && value.QuadPart > 0
             ? static_cast<std::uint64_t>(value.QuadPart)
             : 0u;
#else
  return 0u;
#endif
}

std::uint64_t pePerfElapsedNs(std::uint64_t begin, std::uint64_t end) noexcept {
  const std::uint64_t frequency = dxmt9::d3d9::pe::peHotKnobs.perfQpcFrequency;
  if (begin == 0u || end < begin || frequency == 0u) return 0u;
  constexpr std::uint64_t kNsPerSec = 1000000000ull;
  const std::uint64_t delta = end - begin;
  const std::uint64_t wholeSec = delta / frequency;
  if (wholeSec > UINT64_MAX / kNsPerSec) return UINT64_MAX;
  const std::uint64_t rem = delta % frequency;
  std::uint64_t fracNs = 0u;
  if (rem <= UINT64_MAX / kNsPerSec) {
    fracNs = (rem * kNsPerSec) / frequency;
  } else {
    // Only reachable when frequency > ~1.84e10 Hz; scale both operands down
    // equally until rem * kNsPerSec fits in uint64_t (pure integer, zero x87).
    std::uint64_t scaledRem = rem;
    std::uint64_t scaledFreq = frequency;
    while (scaledRem > UINT64_MAX / kNsPerSec) {
      scaledRem >>= 1u;
      scaledFreq >>= 1u;
    }
    fracNs = scaledFreq != 0u ? (scaledRem * kNsPerSec) / scaledFreq : 0u;
  }
  const std::uint64_t wholeNs = wholeSec * kNsPerSec;
  return fracNs > (UINT64_MAX - wholeNs) ? UINT64_MAX : (wholeNs + fracNs);
}

bool reasonCanSkipCommandRingDoorbell(PeRecorderFlushReason reason) noexcept {
  switch (reason) {
    case PeRecorderFlushReason::CapacityPre:
    case PeRecorderFlushReason::CapacityPost:
    case PeRecorderFlushReason::Barrier:
    case PeRecorderFlushReason::Child:
    case PeRecorderFlushReason::StateMutation:
      return true;
    default:
      return false;
  }
}
}  // namespace

PeProductionSemanticBatchOwner* D3D9DeviceImpl::semanticBatchOwner() noexcept {
  return semanticRecorderState_ ? &semanticRecorderState_->owner : nullptr;
}

const PeProductionSemanticBatchOwner* D3D9DeviceImpl::semanticBatchOwner() const noexcept {
  return semanticRecorderState_ ? &semanticRecorderState_->owner : nullptr;
}

void D3D9DeviceImpl::armSemanticRecord(
    dxmt9::d3d9::pe::PeSemanticProducerKind producer, std::uint32_t recordType,
    const dxmt9::d3d9::pe::PeSemanticRecordInput& input) noexcept {
  if (!semanticRecorderState_) return;
  semanticRecorderState_->inputValid = false;
  if (semanticRecorderState_->stagedSparsePlan.prepared())
    semanticRecorderState_->stagedSparsePlan.invalidate();
  auto& staged = semanticRecorderState_->stagedInput;
  staged = input;
  staged.producer = producer;
  staged.recordType = recordType;
  staged.sourceOrdinal = 0u;
  staged.recordOrdinal = 0u;
  semanticRecorderState_->stagedFamily = PeSemanticStagingFamily::Cold;
  semanticRecorderState_->sourceOrdinalHint = 0u;
  semanticRecorderState_->inputValid = true;
}

void D3D9DeviceImpl::armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind producer,
                                       std::uint32_t recordType,
                                       const D9CCommandChunkWireDrawHeader& draw,
                                       const dxmt9::d3d9::pe::SparseStateInput& sparse) noexcept {
  if (!semanticRecorderState_) return;
  if (semanticRecorderState_->stagedSparsePlan.prepared())
    semanticRecorderState_->stagedSparsePlan.invalidate();
  stagePeSemanticDrawInput(semanticRecorderState_->stagedInput,
                           semanticRecorderState_->stagedFamily, semanticRecorderState_->inputValid,
                           producer, recordType, draw, sparse);
  semanticRecorderState_->sourceOrdinalHint = 0u;
}

void D3D9DeviceImpl::armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind producer,
                                       std::uint32_t recordType,
                                       const D9CCommandChunkWireSetConst& setConst,
                                       std::span<const std::byte> constantBytes) noexcept {
  if (!semanticRecorderState_) return;
  if (semanticRecorderState_->stagedSparsePlan.prepared())
    semanticRecorderState_->stagedSparsePlan.invalidate();
  stagePeSemanticConstantInput(
      semanticRecorderState_->stagedConstantInput, semanticRecorderState_->stagedFamily,
      semanticRecorderState_->inputValid, producer, recordType, setConst, constantBytes);
  semanticRecorderState_->sourceOrdinalHint = 0u;
}

void D3D9DeviceImpl::armSemanticSparsePlan(dxmt9::d3d9::pe::PeSemanticProducerKind producer,
                                           std::uint32_t recordType) noexcept {
  if (!semanticRecorderState_) return;
  semanticRecorderState_->inputValid = false;
  auto& plan = semanticRecorderState_->stagedSparsePlan;
  if (!plan.prepared() || plan.recordType() != recordType) {
    plan.invalidate();
    return;
  }
  semanticRecorderState_->stagedSparsePlanProducer = producer;
  semanticRecorderState_->stagedFamily = PeSemanticStagingFamily::SparsePlan;
  semanticRecorderState_->sourceOrdinalHint = 0u;
  semanticRecorderState_->inputValid = true;
}

void D3D9DeviceImpl::clearSemanticRecordInput() noexcept {
  if (!semanticRecorderState_) return;
  // Keep the family frontier for reuse: the next same-family arm rewrites
  // every active field, while inputValid gates the unpublished staging.
  semanticRecorderState_->inputValid = false;
  semanticRecorderState_->sourceOrdinalHint = 0u;
  if (semanticRecorderState_->stagedSparsePlan.prepared())
    semanticRecorderState_->stagedSparsePlan.invalidate();
}

bool D3D9DeviceImpl::settleSemanticRecord(const dxmt9::d3d9::pe::PeSemanticRecordInputView& input,
                                          std::uint64_t /*recordOrdinal*/) noexcept {
  if (!input.valid()) return false;
  const auto& staged = *input.staged;
  const auto& sparse = *input.destination.sparse;
  const auto standaloneConstantReady = [&](const ConstShadow& shadow,
                                           std::size_t elementBytes) noexcept {
    const auto expected = static_cast<std::size_t>(staged.setConst.registerCount) * elementBytes;
    return expected == staged.constantBytes.size() && shadow.dirty() &&
           shadow.dirtyStart == staged.setConst.startRegister &&
           shadow.dirtyEnd - shadow.dirtyStart == staged.setConst.registerCount;
  };
  switch (staged.producer) {
    case dxmt9::d3d9::pe::PeSemanticProducerKind::VsFloatConstant:
      if (!standaloneConstantReady(recorderState_.peConsts.vsConstF, sizeof(float) * 4u))
        return false;
      break;
    case dxmt9::d3d9::pe::PeSemanticProducerKind::VsIntConstant:
      if (!standaloneConstantReady(recorderState_.peConsts.vsConstI, sizeof(std::int32_t) * 4u))
        return false;
      break;
    case dxmt9::d3d9::pe::PeSemanticProducerKind::VsBoolConstant:
      if (!standaloneConstantReady(recorderState_.peConsts.vsConstB, sizeof(std::int32_t)))
        return false;
      break;
    case dxmt9::d3d9::pe::PeSemanticProducerKind::PsFloatConstant:
      if (!standaloneConstantReady(recorderState_.peConsts.psConstF, sizeof(float) * 4u))
        return false;
      break;
    case dxmt9::d3d9::pe::PeSemanticProducerKind::PsIntConstant:
      if (!standaloneConstantReady(recorderState_.peConsts.psConstI, sizeof(std::int32_t) * 4u))
        return false;
      break;
    case dxmt9::d3d9::pe::PeSemanticProducerKind::PsBoolConstant:
      if (!standaloneConstantReady(recorderState_.peConsts.psConstB, sizeof(std::int32_t)))
        return false;
      break;
    default:
      break;
  }
  const auto appendPlan = dxmt9::d3d9::pe::settleRecorderAppend({
      .phase = dxmt9::d3d9::pe::AppendSettlement::Prepared,
      .appendSucceeded = true,
  });
  if (!appendPlan.valid() || !dxmt9::d3d9::pe::acceptPreparedSparseState(
                                 recorderState_.peState, recorderState_.peConsts, sparse,
                                 appendPlan, recorderState_.chunkTransaction.pendingTicket())) {
    return false;
  }
  // Standalone Set*Constant records are not represented by sparse ranges;
  // acceptPreparedSparseState therefore must not consume an arbitrary dirty
  // range on their behalf.  Consume only the exact range admitted by this
  // record, preserving unrelated dirty constants for their own producer.
  switch (staged.producer) {
    case dxmt9::d3d9::pe::PeSemanticProducerKind::VsFloatConstant:
      recorderState_.peConsts.vsConstF.clear();
      break;
    case dxmt9::d3d9::pe::PeSemanticProducerKind::VsIntConstant:
      recorderState_.peConsts.vsConstI.clear();
      break;
    case dxmt9::d3d9::pe::PeSemanticProducerKind::VsBoolConstant:
      recorderState_.peConsts.vsConstB.clear();
      break;
    case dxmt9::d3d9::pe::PeSemanticProducerKind::PsFloatConstant:
      recorderState_.peConsts.psConstF.clear();
      break;
    case dxmt9::d3d9::pe::PeSemanticProducerKind::PsIntConstant:
      recorderState_.peConsts.psConstI.clear();
      break;
    case dxmt9::d3d9::pe::PeSemanticProducerKind::PsBoolConstant:
      recorderState_.peConsts.psConstB.clear();
      break;
    default:
      break;
  }
  return true;
}

bool D3D9DeviceImpl::settleSemanticSparsePlan(const dxmt9::d3d9::pe::RecorderLockCapability& access,
                                              const dxmt9::d3d9::pe::SparseStatePlan& plan,
                                              std::uint64_t /*recordOrdinal*/) noexcept {
  const auto appendPlan = dxmt9::d3d9::pe::settleRecorderAppend({
      .phase = dxmt9::d3d9::pe::AppendSettlement::Prepared,
      .appendSucceeded = true,
  });
  const auto transactionTicket = recorderState_.chunkTransaction.pendingTicket();
  const auto pendingTicket = plan.pendingTicket();
  if (!pendingTicket.valid() || !transactionTicket.valid() ||
      transactionTicket.generation != pendingTicket.generation) {
    return false;
  }
  return dxmt9::d3d9::pe::acceptSparseStatePlan(
      access, recorderState_.peState, recorderState_.peConsts, plan, appendPlan, transactionTicket);
}

HRESULT D3D9DeviceImpl::appendSemanticRecord(std::uint32_t type, std::size_t bytes) {
  auto* const semanticOwner = semanticBatchOwner();
  if (!semanticOwner || !semanticRecorderState_) return D3DERR_NOTAVAILABLE;
  if (!semanticRecorderState_->peStagedUploadRanges.empty() &&
      semanticRecorderState_->sourceOrdinalHint == 0u) {
    const HRESULT uploadHr =
        maybeEmitInStreamSharedUploadRangesLocked(/*allowFlushBeforeDiscard=*/true);
    if (FAILED(uploadHr)) return uploadHr;
  }

  return dxmt9::d3d9::pe::withPeSemanticAppendPreparation(
      semanticRecorderState_->stagedFamily, semanticRecorderState_->stagedInput,
      semanticRecorderState_->stagedConstantInput, semanticRecorderState_->stagedSparsePlan,
      semanticRecorderState_->stagedSparsePlanProducer, [&](auto& preparation) {
        return appendSemanticRecordPrepared(type, bytes, semanticOwner, preparation);
      });
}

// F-REC-1.7 Plane 1 (.textnv, eff <= RingPayload): hot in-chunk constant
// semantic admission without chunk flush, ring slot attachment, logging, or
// poison. On NeedsFallback, both semanticOwner and recorderState_ remain
// completely restored to their pre-call frontier so Plane 2 can run
// CapacityPre / retry / fail-stop cleanly.
template <typename Preparation>
DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DXMT9_PE_NV_NOINLINE_ATTR
    dxmt9::d3d9::pe::PeNvSemanticAppendOutcome
    D3D9DeviceImpl::tryAppendSemanticConstantInChunkFastNv(
        std::uint32_t type, std::size_t bytes, std::size_t maxRecords, std::size_t maxBytes,
        PeProductionSemanticBatchOwner* semanticOwner, Preparation& preparation) noexcept {
  using Outcome = dxmt9::d3d9::pe::PeNvSemanticAppendOutcome;
  using Commit = dxmt9::d3d9::pe::PeNvSemanticAppendCommitIntent;
  using Fallback = dxmt9::d3d9::pe::PeNvSemanticAppendFallback;

  const auto recordCountBefore = semanticOwner->size();
  const auto payloadBytesBefore = semanticRecorderState_->cadenceBytes;
  if (recordCountBefore == 0u || recordCountBefore >= maxRecords ||
      payloadBytesBefore + bytes > maxBytes || !semanticRecorderState_->inputValid) {
    return Outcome::needsFallback(Fallback::PreFlushRequired);
  }
  const auto source = semanticRecorderState_->sourceOrdinalHint != 0u
                          ? semanticRecorderState_->sourceOrdinalHint
                          : semanticOwner->nextSourceOrdinal();
  const auto record = semanticOwner->nextRecordOrdinal();
  if (source == 0u || record == 0u) {
    return Outcome::needsFallback(Fallback::RebaseFailed);
  }
  std::size_t priorHandles = 0u;
  std::size_t priorPayload = 0u;
  if (!dxmt9::d3d9::pe::resolvePeSemanticCadenceFrontier(*semanticOwner, priorHandles,
                                                         priorPayload)) {
    priorHandles = priorPayload = 0u;
  }
  if (!recorderState_.prepareChunkRecord(type, bytes, false, recordCountBefore, priorHandles,
                                         priorPayload, semanticOwner->retainedCount())) {
    return Outcome::needsFallback(Fallback::SettlementFailed);
  }
  preparation.setDestination(type, source, record);
  dxmt9::d3d9::pe::PeSemanticConstantSettlement settlement(
      recorderState_.peConsts, recorderState_.peState,
      recorderState_.chunkTransaction.pendingTicket());
  const auto ownerOutcome =
      semanticOwner->tryAppendConstantRecordFastNv(*preparation.input, settlement);
  if (!ownerOutcome.isCommittedLocal()) {
    (void)recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                               priorPayload, semanticOwner->retainedCount());
    return ownerOutcome;
  }
  dxmt9::d3d9::pe::PeSemanticEmissionFrontier frontier{};
  if (!semanticOwner->emissionFrontier(frontier) ||
      !recorderState_.settleSemanticEmitter(true, semanticOwner->size(), frontier.handleCount,
                                            frontier.payloadBytes,
                                            semanticOwner->retainedCount())) {
    (void)recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                               priorPayload, semanticOwner->retainedCount());
    return Outcome::needsFallback(Fallback::SettlementFailed);
  }
  clearSemanticRecordInput();
  const std::uint32_t appendedRecordCount = static_cast<std::uint32_t>(recordCountBefore + 1u);
  const std::size_t appendedPayloadBytes = payloadBytesBefore + bytes;
  semanticRecorderState_->cadenceBytes = appendedPayloadBytes;
  if (appendedRecordCount >= maxRecords || appendedPayloadBytes >= maxBytes) {
    return Outcome::needsCommit(Commit{
        .appendedRecords = appendedRecordCount,
        .appendedBytes = static_cast<std::uint32_t>(appendedPayloadBytes),
        .requiresFlushAfter = true,
        .requiresCapacityRetry = false,
    });
  }
  return Outcome::committedLocal();
}

template <typename Preparation>
HRESULT D3D9DeviceImpl::appendSemanticRecordPrepared(
    std::uint32_t type, std::size_t bytes, PeProductionSemanticBatchOwner* semanticOwner,
    Preparation& preparation, const dxmt9::d3d9::pe::RecorderLockCapability* heldAccess) {
  constexpr bool constantFamily =
      dxmt9::d3d9::pe::isPeSemanticConstantAppendPreparation<Preparation>;
  constexpr bool sparsePlanFamily =
      dxmt9::d3d9::pe::isPeSemanticSparseAppendPreparation<Preparation>;

  const auto maxRecords = maxPendingCommandRecords();
  const auto maxBytes = maxPendingCommandBytes();
  if constexpr (constantFamily) {
    const auto nvOutcome = tryAppendSemanticConstantInChunkFastNv(type, bytes, maxRecords, maxBytes,
                                                                  semanticOwner, preparation);
    if (__builtin_expect(nvOutcome.isCommittedLocal(), 1)) {
      return S_OK;
    }
    if (nvOutcome.isNeedsCommit() && nvOutcome.commit.requiresFlushAfter) {
      return flushPendingCommandChunk(PeRecorderFlushReason::CapacityPost);
    }
  }

  auto& stagedInput = semanticRecorderState_->stagedInput;
  const auto recordCountBefore = semanticOwner->size();
  const auto payloadBytesBefore = semanticRecorderState_->cadenceBytes;
  // This is the only destination-context rebuild. The normal path borrows
  // the staged descriptor directly; only draw stream/index spans are copied
  // into the recorder-owned overlay. CapacityPre calls this again after the
  // destination changes, without copying the full staged input.
  const auto rebase = [&]() __attribute__((always_inline)) noexcept {
    const auto source = semanticRecorderState_->sourceOrdinalHint != 0u
                            ? semanticRecorderState_->sourceOrdinalHint
                            : semanticOwner->nextSourceOrdinal();
    const auto record = semanticOwner->nextRecordOrdinal();
    if constexpr (constantFamily) {
      preparation.setDestination(type, source, record);
      return true;
    } else if constexpr (sparsePlanFamily) {
      preparation.setDestination(type, source, record);
      auto& plan = *preparation.plan;
      const auto resolveRebase = [&](const auto& access) noexcept {
        const auto transactionTicket = recorderState_.chunkTransaction.pendingTicket();
        const bool destinationDependent = type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE ||
                                          type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE;
        if (!destinationDependent) {
          const auto* const sourceFacts = plan.source(access);
          if (!sourceFacts || !transactionTicket.valid() ||
              transactionTicket.generation != sourceFacts->pendingTicket.generation ||
              !recorderState_.peState.pendingTicketMatches(sourceFacts->pendingTicket))
            return false;
          return plan.destination().chunkContextFinalized;
        }
        // Compact plans resolve only destination-dependent facts here.
        // The generic currentChunkContext() keeps its full retention walk
        // for the compatibility/full-snapshot path.
        const auto resolve =
            [](const auto& access, auto& plan, const auto* semanticOwner,
               const auto transactionTicket, const auto currentTicket, bool indexKnown,
               std::uint64_t indexWire, std::uint32_t candidateStreamMask)
                __attribute__((always_inline)) noexcept {
                  dxmt9::d3d9::pe::PeChunkContext chunk{};
                  chunk.indexBufferKnown = indexKnown;
                  chunk.submittedIndexBufferWire = indexWire;
                  const auto retained = [semanticOwner](
                                            std::uint32_t,
                                            const dxmt9::d3d9::pe::BufferRef& buffer) noexcept {
                    return semanticOwner->referencesBuffer(buffer);
                  };
                  return dxmt9::d3d9::pe::finalizeSparseStatePlanChunkContext(
                      access, chunk, plan, retained, transactionTicket, currentTicket,
                      candidateStreamMask);
                };
        const std::uint32_t candidateStreamMask = semanticRecorderState_->nonNullStreamMask &
                                                  ~semanticRecorderState_->chunkRetainedStreamMask;
#ifndef NDEBUG
        for (std::uint32_t slot = 0u; slot < D9C_DRAW_PACKET_MAX_STREAMS; ++slot) {
          const auto& buf = recorderState_.peBindingView.streams[slot].buffer;
          const bool isNonNull = buf.object != nullptr;
          DXMT9_ASSERT(((semanticRecorderState_->nonNullStreamMask >> slot) & 1u) ==
                       (isNonNull ? 1u : 0u));
          if ((semanticRecorderState_->chunkRetainedStreamMask & (1u << slot)) != 0u) {
            DXMT9_ASSERT(isNonNull && semanticOwner->referencesBuffer(buf));
          }
        }
#endif
        return resolve(access, plan, semanticOwner, transactionTicket,
                       recorderState_.peState.pendingTicket(), submittedIndexBufferKnown_,
                       submittedIndexBufferWireValue_, candidateStreamMask);
      };
      if (heldAccess != nullptr) {
        return resolveRebase(*heldAccess);
      }
      return withHeldRecorderCapability(resolveRebase);
    } else {
      preparation.setDestination(type, source, record);
      if (stagedInput.producer != dxmt9::d3d9::pe::PeSemanticProducerKind::DrawPrimitive &&
          stagedInput.producer != dxmt9::d3d9::pe::PeSemanticProducerKind::DrawIndexedPrimitive) {
        return true;
      }
      auto& destinationSparse = semanticRecorderState_->destinationSparse;
      destinationSparse = stagedInput.sparse;
      preparation.inputView.destination.sparse = &destinationSparse;
      dxmt9::d3d9::pe::PeDrawParams params{};
      params.recordType = type;
      params.primitiveType = stagedInput.draw.primitiveType;
      params.baseVertex = stagedInput.draw.baseVertex;
      params.minVertex = stagedInput.draw.minVertex;
      params.numVertices = stagedInput.draw.numVertices;
      params.startVertex = stagedInput.draw.startVertex;
      params.startIndex = stagedInput.draw.startIndex;
      params.primitiveCount = stagedInput.draw.primitiveCount;
      return addChunkContextSections(currentChunkContext(), recorderState_.peState,
                                     recorderState_.peBindingView, params,
                                     recorderState_.sparseScratch(), destinationSparse);
    }
  };
  const auto rebaseInputView = [&]() noexcept { return rebase(); };
  const auto sourceOrdinal = [&]() noexcept {
    if constexpr (constantFamily)
      return preparation.input->sourceOrdinal;
    else if constexpr (sparsePlanFamily)
      return preparation.sourceOrdinal;
    else
      return preparation.inputView.destination.sourceOrdinal;
  };
  const auto recordOrdinal = [&]() noexcept {
    if constexpr (constantFamily)
      return preparation.input->recordOrdinal;
    else if constexpr (sparsePlanFamily)
      return preparation.recordOrdinal;
    else
      return preparation.inputView.destination.recordOrdinal;
  };
  const bool willFlushBeforeAppend =
      recordCountBefore != 0u &&
      (recordCountBefore >= maxRecords || payloadBytesBefore + bytes > maxBytes);
  std::uint32_t appendedRecordCount = willFlushBeforeAppend ? 1u : recordCountBefore + 1u;
  std::size_t appendedPayloadBytes = willFlushBeforeAppend ? bytes : payloadBytesBefore + bytes;
  bool willFlushAfterAppend = appendedRecordCount >= maxRecords || appendedPayloadBytes >= maxBytes;

  if (willFlushBeforeAppend) {
    heldAccess = nullptr;
    const HRESULT preHr = flushPendingCommandChunk(PeRecorderFlushReason::CapacityPre);
    if (FAILED(preHr)) {
      clearSemanticRecordInput();
      return preHr;
    }
  }
  if (semanticOwner->size() == 0u) {
    ensureDirectRingSlotAttachedLocked();
  }
  std::size_t priorHandles = 0u;
  std::size_t priorPayload = 0u;
  if (!dxmt9::d3d9::pe::resolvePeSemanticCadenceFrontier(*semanticOwner, priorHandles,
                                                         priorPayload)) {
    priorHandles = priorPayload = 0u;
  }
  if (!recorderState_.prepareChunkRecord(type, bytes, willFlushBeforeAppend, semanticOwner->size(),
                                         priorHandles, priorPayload,
                                         semanticOwner->retainedCount())) {
    poisonStateBlockTransaction();
    clearSemanticRecordInput();
    return D3DERR_DEVICELOST;
  }
  if (!semanticRecorderState_->inputValid) {
    (void)recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                               priorPayload, semanticOwner->retainedCount());
    poisonStateBlockTransaction();
    clearSemanticRecordInput();
    return D3DERR_INVALIDCALL;
  }
  if (!rebaseInputView()) {
    if (dxmt9PeRecorderChunkLogEnabled()) {
      dxmt9DeviceInfoLog(
          "pe_semantic_failure_stage type=%u stage=chunk_context "
          "records=%zu",
          type, semanticOwner->size());
    }
    (void)recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                               priorPayload, semanticOwner->retainedCount());
    poisonStateBlockTransaction();
    clearSemanticRecordInput();
    return D3DERR_INVALIDCALL;
  }
  if (sourceOrdinal() == 0u || recordOrdinal() == 0u) {
    (void)recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                               priorPayload, semanticOwner->retainedCount());
    clearSemanticRecordInput();
    return D3DERR_INVALIDCALL;
  }
  bool semanticSettlement = true;
  bool hasIndexedReceipt = false;
  std::uint64_t indexedReceiptWire = 0u;
  bool indexedReceiptBound = false;
  auto commitSemanticRecord = [&](const dxmt9::d3d9::pe::RecorderLockCapability* access) noexcept {
    bool indexedReceiptCandidate = false;
    if constexpr (sparsePlanFamily) {
      indexedReceiptCandidate =
          access != nullptr &&
          preparation.producer == dxmt9::d3d9::pe::PeSemanticProducerKind::DrawIndexedPrimitive &&
          preparation.plan->destination().indexBuffer;
    }
    bool indexedReceiptReady = !indexedReceiptCandidate;
    if (indexedReceiptCandidate) {
      // Receipt extraction is a source-borrow operation. It must finish
      // before settlement consumes the pending source and invalidates
      // the plan's dependency witness.
      if constexpr (sparsePlanFamily) {
        indexedReceiptReady = preparation.plan->withBindingSource(
            *access, [&](const dxmt9::d3d9::pe::PeBindingView& bindings) noexcept {
              indexedReceiptWire = d9cWireHandleValue(toWireHandle(bindings.indexBuffer.object));
              indexedReceiptBound = bindings.indexBuffer.object != nullptr;
            });
      }
    }
    if constexpr (sparsePlanFamily) {
      semanticSettlement = indexedReceiptReady && access != nullptr &&
                           settleSemanticSparsePlan(*access, *preparation.plan, recordOrdinal());
    } else if constexpr (dxmt9::d3d9::pe::isPeSemanticGenericAppendPreparation<Preparation>) {
      semanticSettlement = settleSemanticRecord(preparation.inputView, recordOrdinal());
    } else {
      semanticSettlement = false;
    }
    hasIndexedReceipt = indexedReceiptCandidate && indexedReceiptReady && semanticSettlement;
    return semanticSettlement;
  };
  const auto admitSemanticRecord = [&]() noexcept {
    if constexpr (constantFamily) {
      dxmt9::d3d9::pe::PeSemanticConstantSettlement settlement(
          recorderState_.peConsts, recorderState_.peState,
          recorderState_.chunkTransaction.pendingTicket());
      const bool accepted = semanticOwner->tryAppendConstantRecord(*preparation.input, settlement);
      semanticSettlement = semanticOwner->lastAdmissionFailure() !=
                           PeProductionSemanticBatchOwner::AdmissionFailure::Settlement;
      return accepted;
    } else if constexpr (sparsePlanFamily) {
      if (heldAccess != nullptr) {
        return semanticOwner->tryAppendSparseStatePlan(
            *heldAccess, *preparation.plan, preparation.producer, type,
            D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, sourceOrdinal(), recordOrdinal(),
            [&]() noexcept { return commitSemanticRecord(heldAccess); });
      }
      return withHeldRecorderCapability([&](const auto& access) noexcept {
        return semanticOwner->tryAppendSparseStatePlan(
            access, *preparation.plan, preparation.producer, type,
            D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, sourceOrdinal(), recordOrdinal(),
            [&]() noexcept { return commitSemanticRecord(&access); });
      });
    } else {
      return semanticOwner->tryAppendOwnedRecord(
          preparation.inputView, [&]() noexcept { return commitSemanticRecord(nullptr); });
    }
  };
  bool admitted = admitSemanticRecord();
  if (!admitted &&
      semanticOwner->lastAdmissionFailure() ==
          PeProductionSemanticBatchOwner::AdmissionFailure::Capacity &&
      !willFlushBeforeAppend && semanticOwner->size() != 0u) {
    // The owner has not mutated on Capacity. Roll back only the recorder's
    // active intent, flush the existing destination, rebuild its
    // destination-dependent sparse projection, and retry once.
    if (!recorderState_.settleSemanticEmitter(false, semanticOwner->size(), priorHandles,
                                              priorPayload, semanticOwner->retainedCount())) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      clearSemanticRecordInput();
      return D3DERR_DEVICELOST;
    }
    if (!recorderState_.recordCapacityPreEvidence(true)) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      clearSemanticRecordInput();
      return D3DERR_DEVICELOST;
    }
    heldAccess = nullptr;
    const HRESULT preHr = flushPendingCommandChunk(PeRecorderFlushReason::CapacityPre);
    if (FAILED(preHr)) {
      clearSemanticRecordInput();
      return preHr;
    }
    if (!dxmt9::d3d9::pe::resolvePeSemanticCadenceFrontier(*semanticOwner, priorHandles,
                                                           priorPayload)) {
      priorHandles = priorPayload = 0u;
    }
    willFlushAfterAppend = semanticOwner->size() + 1u >= maxRecords || bytes >= maxBytes;
    appendedRecordCount = 1u;
    appendedPayloadBytes = bytes;
    if (!recorderState_.prepareChunkRecord(type, bytes, true, semanticOwner->size(), priorHandles,
                                           priorPayload, semanticOwner->retainedCount()) ||
        !semanticRecorderState_->inputValid) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      clearSemanticRecordInput();
      return D3DERR_DEVICELOST;
    }
    if (!rebaseInputView() || sourceOrdinal() == 0u || recordOrdinal() == 0u) {
      clearSemanticRecordInput();
      poisonStateBlockTransaction();
      return D3DERR_INVALIDCALL;
    }
    semanticSettlement = true;
    admitted = admitSemanticRecord();
  }
  if (!admitted && dxmt9PeRecorderChunkLogEnabled()) {
    dxmt9DeviceInfoLog(
        "pe_semantic_failure_stage type=%u stage=owner_admission "
        "records=%zu retained=%zu settlement=%u admission=%u",
        type, semanticOwner->size(), semanticOwner->retainedCount(), semanticSettlement ? 1u : 0u,
        static_cast<unsigned>(semanticOwner->lastAdmissionFailure()));
  }
  if constexpr (dxmt9::d3d9::pe::isPeSemanticGenericAppendPreparation<Preparation>) {
    if (admitted &&
        stagedInput.producer == dxmt9::d3d9::pe::PeSemanticProducerKind::DrawIndexedPrimitive &&
        preparation.inputView.destination.sparse->indexBuffers.size() == 1u) {
      const auto& index = preparation.inputView.destination.sparse->indexBuffers.front();
      hasIndexedReceipt = true;
      indexedReceiptWire = d9cWireHandleValue(toWireHandle(index.object.object));
      indexedReceiptBound = index.object.object != nullptr;
    }
  }
  clearSemanticRecordInput();
  std::size_t handles = 0u;
  std::size_t payload = 0u;
  dxmt9::d3d9::pe::PeSemanticEmissionFrontier frontier{};
  if (!semanticOwner->emissionFrontier(frontier)) {
    // A failed callback admission has already rolled back the owner and its
    // typed pins. A successful admission with an invalid projection or
    // an unsuccessful transaction rollback requires fail-stop.
    const bool rolledBack = recorderState_.settleSemanticEmitter(
        false, semanticOwner->size(), priorHandles, priorPayload, semanticOwner->retainedCount());
    const HRESULT rejectedHr = dxmt9PeRecorderAdmissionFailureHresult(D3DERR_INVALIDCALL);
    if (admitted || !rolledBack) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    // An empty rolled-back owner has no emission frontier. A nonempty
    // invalid frontier must not be masked by the consumed fault receipt.
    return semanticOwner->size() == 0u ? rejectedHr : D3DERR_INVALIDCALL;
  }
  handles = frontier.handleCount;
  payload = frontier.payloadBytes;
  if (!admitted || !recorderState_.settleSemanticEmitter(admitted, semanticOwner->size(), handles,
                                                         payload, semanticOwner->retainedCount())) {
    const bool rolledBack = recorderState_.settleSemanticEmitter(
        false, semanticOwner->size(), priorHandles, priorPayload, semanticOwner->retainedCount());
    const HRESULT rejectedHr = dxmt9PeRecorderAdmissionFailureHresult(D3DERR_INVALIDCALL);
    if (admitted || !rolledBack) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    return rejectedHr;
  }
  // The semantic owner has already applied destination-chunk selection to
  // the sparse overlay. Advance the indexed-draw witness only after the
  // owner transaction is durable.
  if (admitted && hasIndexedReceipt) {
    submittedIndexBufferWireValue_ = indexedReceiptWire;
    submittedIndexBufferKnown_ = indexedReceiptBound;
    if (semanticRecorderState_) {
      semanticRecorderState_->chunkRetainedIndexBuffer = indexedReceiptBound;
    }
  }
  if (admitted &&
      (type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE ||
       type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE) &&
      semanticRecorderState_) {
    semanticRecorderState_->chunkRetainedStreamMask |= semanticRecorderState_->nonNullStreamMask;
  }
  semanticRecorderState_->cadenceBytes = appendedPayloadBytes;
  return willFlushAfterAppend ? flushPendingCommandChunk(PeRecorderFlushReason::CapacityPost)
                              : S_OK;
}

HRESULT D3D9DeviceImpl::retryPendingSemanticChunk() {
  auto* const owner = semanticBatchOwner();
  dxmt9::d3d9::pe::PeSemanticEmissionFrontier frontier{};
  const bool retryBytes =
      owner != nullptr && owner->size() != 0u && owner->emissionFrontier(frontier);
  if (!peRecorderRetryBytesReady(retryBytes, true)) {
    (void)recorderState_.chunkTransaction.poison();
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  }
  return flushPendingCommandChunk(PeRecorderFlushReason::CapacityPre);
}

HRESULT D3D9DeviceImpl::appendSemanticRecordBoundary(std::uint32_t type, std::size_t bytes,
                                                     std::uint64_t sourceOrdinal) {
  auto* const owner = semanticBatchOwner();
  if (!owner) return D3DERR_NOTAVAILABLE;
  std::size_t handles = 0u;
  std::size_t payload = 0u;
  if (!dxmt9::d3d9::pe::resolvePeSemanticCadenceFrontier(*owner, handles, payload)) {
    return D3DERR_DEVICELOST;
  }
  std::int32_t injectedFaultHr = 0;
  // This is the semantic lane's pre-effect capacity seam. No owner state
  // has changed, so the caller may retry the same source ordinal verbatim.
  const bool willFlushBeforeAppend = dxmt9::d3d9::pe::peSemanticFaultWouldFlush(
      dxmt9PeRecorderFaultsEnabled(), owner->size(), payload, bytes, [&]() noexcept {
        return dxmt9::d3d9::pe::PeSemanticAppendLimits{.maxRecords = maxPendingCommandRecords(),
                                                       .maxBytes = maxPendingCommandBytes()};
      });
  if (willFlushBeforeAppend &&
      dxmt9PeConsumeRecorderFault(PeRecorderFaultPoint::CapacityPreReserve, injectedFaultHr)) {
    return static_cast<HRESULT>(injectedFaultHr);
  }
  if (sourceOrdinal != 0u) {
    semanticRecorderState_->sourceOrdinalHint = sourceOrdinal;
  }
  return appendSemanticRecord(type, bytes);
}

bool D3D9DeviceImpl::clearPendingCommandChunk(dxmt9::d3d9::pe::RecorderCommitEvent discardEvent) {
  auto* semanticOwner = semanticBatchOwner();
  const auto discardPlan = dxmt9::d3d9::pe::settleRecorderCommit({
      .phase = semanticOwner && recorderState_.chunkTransaction.phase() ==
                                    dxmt9::d3d9::pe::RecorderChunkTransactionPhase::Sealed
                   ? dxmt9::d3d9::pe::RecorderCommitPhase::Sealed
                   : dxmt9::d3d9::pe::RecorderCommitPhase::Unsealed,
      .event = discardEvent,
  });
  const bool discardAdmitted =
      discardPlan.valid() && discardPlan.resetBuilder() &&
      discardPlan.action() == dxmt9::d3d9::pe::RecorderCommitAction::DiscardAll;
  DXMT9_ASSERT(discardAdmitted);
  if (!discardAdmitted) {
    return false;
  }
  // Discard path (device teardown, Reset, ResetEx): release the warm
  // retainer pins too, so nothing is still holding a unix object when
  // dxmt9c_device_reset* / dxmt9c_device_release runs.
  if (!semanticOwner) return false;
  semanticOwner->reset();
  if (semanticRecorderState_) {
    semanticRecorderState_->chunkRetainedStreamMask = 0u;
    semanticRecorderState_->chunkRetainedIndexBuffer = false;
    semanticRecorderState_->chunkHasInStreamUploadCommit = false;
    semanticRecorderState_->openChunkStagedUploadBuffers.clear();
    semanticRecorderState_->openChunkStagedUploadOverflow = false;
    semanticRecorderState_->firstWriterAfterPresent = false;
    semanticRecorderState_->prefixCadence.clearPendingSample();
    semanticRecorderState_->occlusionHintBudget.onWriterClosed(false);
    semanticRecorderState_->chunkUsedPayloadFirst = false;
  }
  if (semanticRecorderState_) {
    semanticRecorderState_->cadenceBytes = 0u;
    clearSemanticRecordInput();
  }
  recorderState_.chunkTransaction.discard();
  return true;
}

HRESULT D3D9DeviceImpl::commitPendingCommandChunk(
    PeRecorderFlushReason commitReason, const D9CCommandChunk& chunk,
    const PeCommandChunkCommitInfo& info, dxmt9::d3d9::pe::RecorderCommitPhase* settledPhase,
    std::uint32_t sharedCommandSlotIndex) {
  auto& commitTransaction = recorderState_.chunkTransaction;
  // This is the same persistent owner started by appendRecord; commit does
  // not create a second local observer. The builder, retainer, and capture
  // objects remain storage owners.
  if (commitTransaction.phase() != dxmt9::d3d9::pe::RecorderChunkTransactionPhase::Sealed) {
    (void)commitTransaction.poison();
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  }
  std::size_t semanticHandleCount = 0u;
  std::size_t semanticPayloadBytes = 0u;
  auto* const semanticOwner = semanticBatchOwner();
  const bool semanticEvidence = semanticOwner && [&]() noexcept {
    dxmt9::d3d9::pe::PeSemanticEmissionFrontier frontier{};
    if (!semanticOwner->emissionFrontier(frontier)) return false;
    semanticHandleCount = frontier.handleCount;
    semanticPayloadBytes = frontier.payloadBytes;
    return true;
  }();
  if (!semanticEvidence || !recorderState_.sealedEvidenceMatchesChunk(
                               semanticOwner->size(), semanticHandleCount, semanticPayloadBytes,
                               semanticOwner->retainedCount())) {
    (void)commitTransaction.poison();
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  }
  std::int32_t injectedFaultHr = 0;
  // This seam is before any capture reservation and before entering the
  // unchanged C ABI call. Keep the sealed projection intact for retry.
  if (dxmt9PeRecorderFaultsEnabled() &&
      dxmt9PeConsumeRecorderFault(PeRecorderFaultPoint::BridgePre, injectedFaultHr)) {
    if (!commitTransaction.recordBridgePreEffectFailure()) {
      return failRecorder(D3DERR_DEVICELOST, /*enterNotReset=*/true);
    }
    return static_cast<HRESULT>(injectedFaultHr);
  }
  const bool peTraceRequested = dxmt9PeTraceEnabled();
  const bool peTraceActive = peTraceRequested && dxmt9PeTraceChunkBegin(dev_);
  HRESULT bridgeHr = S_OK;
  const bool producerFrameSampling = dxmt9::d3d9::pe::peHotKnobs.perfFrameSampling;
  std::uint64_t producerBridgeBegin = 0u;
  enum class ProducerDoorbell : std::uint8_t { None, Sync, Pace };
  ProducerDoorbell producerDoorbell = ProducerDoorbell::None;
  if (sharedCommandSlotIndex != D9C_SHARED_QUERY_INVALID_SLOT && semanticRecorderState_ &&
      semanticRecorderState_->sharedCommandRingActive.load(std::memory_order_acquire)) {
    auto* sr = semanticRecorderState_.get();
    auto* hdr = sr->sharedCommandRingHeader.load(std::memory_order_acquire);
    sr->lastCommitUsedSharedCommandRing = true;
    auto& slotMeta = hdr->slots[sharedCommandSlotIndex];
    const std::uint64_t nextSeq = ++sr->sharedCommandRingSeqToken;
    const bool hasReadback = semanticOwner->hasReadback();
    const bool hasPresent = semanticOwner->hasPresent();
    const bool syncRequired = hasReadback || hasPresent;
    slotMeta.byteSize = chunk.recordBytes;
    slotMeta.recordCount = chunk.recordCount;
    slotMeta.handleCount = chunk.handleCount;
    slotMeta.seqToken = nextSeq;
    std::uint64_t slotFlags = D9C_SHARED_COMMAND_SLOT_FLAG_FAST_SUMMARY |
                              (syncRequired ? D9C_SHARED_COMMAND_SLOT_FLAG_SYNC_REQUIRED : 0ull);
    if (sr->chunkUsedPayloadFirst) {
      slotFlags |=
          D9C_SHARED_COMMAND_SLOT_FLAG_PAYLOAD_FIRST | D9C_SHARED_COMMAND_SLOT_FLAG_SHARED_HANDLES;
    }
    if (sr->chunkHasInStreamUploadCommit) {
      slotFlags |= D9C_SHARED_COMMAND_SLOT_FLAG_HAS_UPLOAD_COMMIT;
    }
    if (semanticOwner->hasQueryIssue()) {
      slotFlags |= D9C_SHARED_COMMAND_SLOT_FLAG_HAS_QUERY_ISSUE;
    }
    sr->lastQueryPublishedSeq = dxmt9::d3d9::pe::updateLastQueryPublishedSeq(
        sr->lastQueryPublishedSeq, semanticOwner->hasQueryIssue(), /*usedSharedRing=*/true,
        nextSeq);
    slotMeta.flags = slotFlags;
    slotMeta.producerIdentity = chunk.producerIdentity;
    const bool baseAdvanceEpoch =
        commitReason == PeRecorderFlushReason::StateBlock ||
        (commitReason == PeRecorderFlushReason::Present && ((sr->presentEpochCounter & 63u) == 0u));
    const bool willAdvanceEpoch = semanticOwner->willAdvanceRetainerEpoch(baseAdvanceEpoch);
    const bool hasNonPresentSyncBarrier =
        hasReadback || willAdvanceEpoch ||
        (!hasPresent && !reasonCanSkipCommandRingDoorbell(commitReason));
    if (hasNonPresentSyncBarrier) {
      sr->prefixCadence.noteSyncBarrier();
    }
    if (hasPresent) {
      sr->prefixCadence.snapshotBeforePresentPublish(
          __atomic_load_n(&hdr->completedPresentOrdinal, __ATOMIC_ACQUIRE));
      __atomic_store_n(&hdr->producerPresentOrdinal, sr->wirePresentOrdinal + 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&slotMeta.state, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&hdr->producerSeq, nextSeq, __ATOMIC_SEQ_CST);
    const bool workerSleeping = __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_SEQ_CST) != 0u;
    const bool ringFailStop = __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u;
    bool presentWithinLatency = false;
    if (commitReason == PeRecorderFlushReason::Present && hasPresent && !hasReadback &&
        !willAdvanceEpoch && !ringFailStop && !dxmt9PeRecorderFaultsEnabled()) {
      const std::uint64_t nextPresentOrdinal = sr->wirePresentOrdinal + 1u;
      const std::uint64_t targetOrd = dxmt9::present::presentOrdinalBoundaryTarget(
          nextPresentOrdinal, maxFrameLatencyShadow_, dxmt9::present::kPeFastPathMaxLatencyClamp);
      presentWithinLatency = (targetOrd == 0u) || (__atomic_load_n(&hdr->completedPresentOrdinal,
                                                                   __ATOMIC_ACQUIRE) >= targetOrd);
    }
    // Worker-sole ring consumption for ordinary Present pacing: only take the
    // barrier wait path on true barriers (readback, legacy non-deferred epoch
    // advance, explicit barrier flushes, ring fail-stop, or injected faults).
    // For Present chunks beyond frame latency, ring PACE_PRESENT (wireBytes=2) so
    // the unix bridge wakes the worker and paces via waitPresentOrdinalBoundary
    // without stalling PE to ring-full.
    const bool needSyncDoorbell = dxmt9PeRecorderFaultsEnabled() || willAdvanceEpoch ||
                                  ringFailStop || hasReadback ||
                                  (!hasPresent && !reasonCanSkipCommandRingDoorbell(commitReason));
    if (needSyncDoorbell) {
      if (producerFrameSampling) {
        producerBridgeBegin = pePerfQpcNow();
        producerDoorbell = ProducerDoorbell::Sync;
      }
      bridgeHr = hr32(dxmt9c_device_ring_doorbell(dev_, D9C_SHARED_COMMAND_RING_DOORBELL_SYNC));
    } else if (hasPresent && !presentWithinLatency) {
      if (producerFrameSampling) {
        producerBridgeBegin = pePerfQpcNow();
        producerDoorbell = ProducerDoorbell::Pace;
      }
      bridgeHr =
          hr32(dxmt9c_device_ring_doorbell(dev_, D9C_SHARED_COMMAND_RING_DOORBELL_PACE_PRESENT));
    } else if (workerSleeping) {
      bridgeHr = hr32(dxmt9c_device_ring_doorbell(dev_, D9C_SHARED_COMMAND_RING_DOORBELL_WAKE));
    } else {
      bridgeHr = S_OK;
    }
  } else {
    if (semanticRecorderState_) {
      auto* sr = semanticRecorderState_.get();
      sr->lastCommitUsedSharedCommandRing = false;
      sr->lastQueryPublishedSeq = dxmt9::d3d9::pe::updateLastQueryPublishedSeq(
          sr->lastQueryPublishedSeq, semanticOwner != nullptr && semanticOwner->hasQueryIssue(),
          /*usedSharedRing=*/false, 0u);
    }
    bridgeHr = hr32(dxmt9c_device_commit_chunk(dev_, &chunk));
  }
  if (producerDoorbell != ProducerDoorbell::None && producerFrameSampling &&
      semanticRecorderState_) {
    const std::uint64_t elapsed = pePerfElapsedNs(producerBridgeBegin, pePerfQpcNow());
    auto& stats = semanticRecorderState_->producerSample;
    if (producerDoorbell == ProducerDoorbell::Sync) {
      stats.syncNs += elapsed;
      ++stats.syncCalls;
    } else {
      stats.paceNs += elapsed;
      ++stats.paceCalls;
    }
  }
  if (peTraceActive) dxmt9PeTraceChunkEnd(dev_);
  HRESULT hr = bridgeHr;
  // Once the C ABI call returned, the unchanged ABI cannot tell us
  // whether the provider published before reporting failure. Turn
  // this injected entered fault into the same fail-stop path as a
  // naturally ambiguous bridge failure.
  if (SUCCEEDED(hr) && dxmt9PeRecorderFaultsEnabled() &&
      dxmt9PeConsumeRecorderFault(PeRecorderFaultPoint::BridgeEntered, injectedFaultHr)) {
    hr = static_cast<HRESULT>(injectedFaultHr);
  }
  const auto composedBridgePlan = dxmt9::d3d9::pe::planRecorderSettlement({
      .point = dxmt9::d3d9::pe::RecorderSettlementPoint::Bridge,
      .result = SUCCEEDED(hr) ? dxmt9::d3d9::pe::RecorderSettlementResult::Succeeded
                              : dxmt9::d3d9::pe::RecorderSettlementResult::FailedEffectUnknown,
  });
  const auto bridgePlan = dxmt9::d3d9::pe::settleRecorderCommit({
      .phase = dxmt9::d3d9::pe::RecorderCommitPhase::Sealed,
      .event = SUCCEEDED(hr) ? dxmt9::d3d9::pe::RecorderCommitEvent::BridgeAccepted
                             : dxmt9::d3d9::pe::RecorderCommitEvent::BridgeEffectUnknown,
  });
  if (!composedBridgePlan.valid() || !bridgePlan.valid()) {
    DXMT9_ASSERT(false && "invalid bridge settlement");
    if (!commitTransaction.poison()) {
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  }
  if (FAILED(hr)) {
    if (semanticRecorderState_ && semanticOwner && semanticOwner->hasPresent()) {
      semanticRecorderState_->prefixCadence.clearPendingSample();
      semanticRecorderState_->prefixCadence.frameHadSyncBarrier = false;
    }
    // The unchanged C ABI cannot prove whether an entered commit
    // failed before or after unix-side publication/replay. Keep
    // sealed ownership for Reset/teardown cleanup, but poison the
    // PE recorder so ordinary app traffic cannot retry it.
    DXMT9_ASSERT(composedBridgePlan.poison() && bridgePlan.poisons());
    poisonStateBlockTransaction();
    const bool bridgeSettled = commitTransaction.recordBridgeResult(false);
    if (!bridgeSettled || !commitTransaction.poisoned()) {
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    return hr;
  }
  const bool transactionBridgeSettled = commitTransaction.recordBridgeResult(true);
  if (!transactionBridgeSettled ||
      commitTransaction.phase() != dxmt9::d3d9::pe::RecorderChunkTransactionPhase::Idle ||
      !commitTransaction.bridgeAccepted()) {
    return failRecorder(D3DERR_DEVICELOST, /*enterNotReset=*/true);
  }
  auto settlementPhase = bridgePlan.next();
  if (settledPhase) {
    *settledPhase = settlementPhase;
  }
  if (SUCCEEDED(hr)) {
    ++recorderState_.commandChunkCommits;
    recorderState_.commandChunkRecords += info.recordCount;
    recorderState_.commandChunkBytes += info.wireBytes;
  }
  return hr;
}

HRESULT D3D9DeviceImpl::flushPendingCommandChunk(PeRecorderFlushReason reason,
                                                 PeRecorderFlushDisposition disposition) {
  const bool producerFrameSampling = dxmt9::d3d9::pe::peHotKnobs.perfFrameSampling;
  const auto flushAction =
      planPeRecorderFlush(disposition, recorderState_.stateBlockTransaction.isPoisoned());
  if (flushAction == PeRecorderFlushAction::Discard) {
    if (semanticRecorderState_) {
      semanticRecorderState_->peStagedUploadRanges.clear();
      if (semanticRecorderState_->sharedUploadRingActive) {
        semanticRecorderState_->sharedUploadRingNeedsConsumerAdvance = true;
        (void)flushPeStagedBufferUploadsLocked();
      }
    }
    if (!clearPendingCommandChunk(reason == PeRecorderFlushReason::Reset
                                      ? dxmt9::d3d9::pe::RecorderCommitEvent::DeviceReset
                                      : dxmt9::d3d9::pe::RecorderCommitEvent::ExplicitDiscard)) {
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    return S_OK;
  }
  if (flushAction == PeRecorderFlushAction::RejectPoisoned) {
    // An entered bridge failure has unknown effect.  The sealed bytes stay
    // owned until Reset/teardown explicitly discards them; ordinary flush
    // traffic must never submit that same command a second time.
    return D3DERR_DEVICELOST;
  }
  if (semanticRecorderState_ && !semanticRecorderState_->inSyncUploadFlush &&
      (!semanticRecorderState_->peStagedUploadRanges.empty() ||
       (semanticRecorderState_->sharedUploadRingActive &&
        semanticRecorderState_->sharedUploadRingNeedsConsumerAdvance &&
        semanticRecorderState_->peStagedActiveLocks == 0u))) {
    HRESULT stagedHr = S_OK;
    if (!semanticRecorderState_->peStagedUploadRanges.empty()) {
      const bool allowInStream = reason != PeRecorderFlushReason::Reset &&
                                 semanticBatchOwner() != nullptr &&
                                 semanticBatchOwner()->size() > 0u;
      stagedHr = allowInStream ? maybeEmitInStreamSharedUploadRangesLocked(
                                     /*allowFlushBeforeDiscard=*/false)
                               : S_FALSE;
      if (stagedHr == S_FALSE) {
        stagedHr = flushPeStagedBufferUploadsLocked();
      }
    } else {
      stagedHr = flushPeStagedBufferUploadsLocked();
    }
    if (FAILED(stagedHr)) {
      return stagedHr;
    }
  }
  // A generic bridge_pre fault preserves the already-sealed transaction.
  // The bounded owner emission is the retry-byte witness. Re-enter the
  // ordinary seal bookkeeping before retrying the same bytes; no new source
  // ordinal, retain, or record is created.
  auto* const semanticOwner = semanticBatchOwner();
  dxmt9::d3d9::pe::PeSemanticEmissionFrontier semanticRetryFrontier{};
  if (!semanticOwner) return D3DERR_NOTAVAILABLE;
  const bool semanticRetryBytes =
      semanticOwner->size() != 0u && semanticOwner->emissionFrontier(semanticRetryFrontier);
  if (peRecorderRetryBytesReady(semanticRetryBytes, recorderState_.chunkTransaction.retryable())) {
    if (!recorderState_.chunkTransaction.reopenBridgePreEffectRetry()) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
  }
  if (!dev_) {
    return D3DERR_NOTAVAILABLE;
  }
  const bool settlingCapacityPost = reason == PeRecorderFlushReason::CapacityPost;
  const auto recordCapacityPost = [&](bool succeeded) noexcept {
    if (!settlingCapacityPost) return true;
    const bool recorded = recorderState_.chunkTransaction.recordCapacityPostResult(succeeded);
    if (!recorded) {
      // This is a producer/transaction invariant failure, not an
      // assertion-only diagnostic: do not let a flush proceed with
      // capacity evidence detached from its persistent owner.
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
    }
    return recorded;
  };
  std::size_t semanticHandleCount = 0u;
  std::size_t semanticPayloadBytes = 0u;
  dxmt9::d3d9::pe::PeSemanticEmissionFrontier semanticFrontier{};
  const bool semanticMetricsValid = semanticOwner->emissionFrontier(semanticFrontier);
  semanticHandleCount = semanticFrontier.handleCount;
  semanticPayloadBytes = semanticFrontier.payloadBytes;
  if (semanticOwner->size() == 0u) return S_OK;
  // A non-empty owner must always have a valid bounded emission plan. There
  // is no legacy seal fallback after promotion.
  if (!semanticMetricsValid) {
    (void)recorderState_.chunkTransaction.poison();
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  }
  const auto payloadBytes = semanticPayloadBytes;
  dxmt9::d3d9::pe::PeSemanticExactFixedEmission semanticExact{};
  std::uint32_t claimedCommandSlot = D9C_SHARED_QUERY_INVALID_SLOT;
  bool emitted = false;
  bool usedSharedCommandSlot = false;
  if (semanticRecorderState_) {
    auto* sr = semanticRecorderState_.get();
    sr->chunkUsedPayloadFirst = false;
    ensureSharedCommandRingInitializedLocked();
    if (semanticOwner->hasDirectRingSlot()) {
      const std::uint32_t idx = semanticOwner->directRingSlotIndex();
      const auto* hdr = sr->sharedCommandRingHeader.load(std::memory_order_acquire);
      if (sr->sharedCommandRingActive.load(std::memory_order_acquire) && hdr != nullptr &&
          dxmt9::d3d9::canPublishSharedCommandSlot(
              __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE), sr->sharedCommandRingSlotCount,
              __atomic_load_n(&hdr->slots[idx].state, __ATOMIC_ACQUIRE)) &&
          semanticOwner->emitDirectRingSlot(semanticExact)) {
        claimedCommandSlot = idx;
        emitted = true;
        usedSharedCommandSlot = true;
        sr->chunkUsedPayloadFirst = true;
      } else {
        (void)semanticOwner->detachDirectRingSlotToLocal();
      }
    }
    auto* cmdRingHdr = sr->sharedCommandRingHeader.load(std::memory_order_acquire);
    if (!usedSharedCommandSlot && sr->sharedCommandRingActive.load(std::memory_order_acquire) &&
        cmdRingHdr && __atomic_load_n(&cmdRingHdr->failStop, __ATOMIC_ACQUIRE) == 0u) {
      const auto layout = dxmt9::d3d9::pe::planExactCommandChunkLayout(
          static_cast<std::uint32_t>(semanticOwner->size()),
          static_cast<std::uint32_t>(semanticHandleCount),
          static_cast<std::uint32_t>(semanticPayloadBytes));
      if (layout.valid() && layout.totalBytes <= sr->sharedCommandRingSlotCapacity) {
        auto* hdr = cmdRingHdr;
        const std::uint32_t idx = static_cast<std::uint32_t>(sr->sharedCommandRingSeqToken %
                                                             sr->sharedCommandRingSlotCount);
        // Wait for the encode worker to release this slot (state 2 -> 0) rather
        // than silently spilling into a ~20 MiB local WoW64 buffer + slab copy.
        if (__atomic_load_n(&hdr->slots[idx].state, __ATOMIC_ACQUIRE) != 0u) {
          const std::uint64_t slotWaitBegin = producerFrameSampling ? pePerfQpcNow() : 0u;
          if (sr->sharedCommandRingSeqToken >
                  __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE) ||
              __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_ACQUIRE) != 0u) {
            (void)dxmt9c_device_ring_doorbell(dev_, D9C_SHARED_COMMAND_RING_DOORBELL_WAKE);
          }
          for (std::uint32_t spin = 0u;
               __atomic_load_n(&hdr->slots[idx].state, __ATOMIC_ACQUIRE) != 0u &&
               __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) == 0u;
               ++spin) {
            if (spin < 64u) {
#if defined(__aarch64__) || defined(_M_ARM64) || defined(__arm64ec__) || defined(_M_ARM64EC)
              asm volatile("yield" ::: "memory");
#elif defined(__i386__) || defined(__x86_64__)
              __builtin_ia32_pause();
#endif
            } else if (spin < 2048u) {
              SwitchToThread();
            } else {
              Sleep(1u);
            }
          }
          if (producerFrameSampling) {
            const std::uint64_t slotWaitEnd = pePerfQpcNow();
            sr->producerSample.slotWaitNs += pePerfElapsedNs(slotWaitBegin, slotWaitEnd);
            ++sr->producerSample.slotWaits;
          }
        }
        if (dxmt9::d3d9::canPublishSharedCommandSlot(
                __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE), sr->sharedCommandRingSlotCount,
                __atomic_load_n(&hdr->slots[idx].state, __ATOMIC_ACQUIRE))) {
          std::byte* slotPtr = reinterpret_cast<std::byte*>(sr->sharedCommandRingData +
                                                            static_cast<std::size_t>(idx) *
                                                                sr->sharedCommandRingSlotCapacity);
          if (semanticOwner->emitExactFixed(std::span<std::byte>(slotPtr, layout.totalBytes),
                                            semanticExact) &&
              semanticExact.wireBytes == layout.totalBytes) {
            claimedCommandSlot = idx;
            emitted = true;
            usedSharedCommandSlot = true;
          }
        }
      }
    }
  }
  if (!usedSharedCommandSlot) {
    emitted = semanticOwner->emitExactFixed(semanticExact);
  }
  if (!emitted) {
    const auto sealPlan = dxmt9::d3d9::pe::settleRecorderCommit({
        .phase = dxmt9::d3d9::pe::RecorderCommitPhase::Unsealed,
        .event = dxmt9::d3d9::pe::RecorderCommitEvent::SealFailed,
    });
    (void)sealPlan;
    (void)recorderState_.chunkTransaction.recordSealResult(false);
    if (!recordCapacityPost(false)) return D3DERR_DEVICELOST;
    return D3DERR_INVALIDCALL;
  }
  if (semanticExact.wireBytes > 0xffffffffull) {
    const auto sealPlan = dxmt9::d3d9::pe::settleRecorderCommit({
        .phase = dxmt9::d3d9::pe::RecorderCommitPhase::Unsealed,
        .event = dxmt9::d3d9::pe::RecorderCommitEvent::SealFailed,
    });
    if (!sealPlan.valid() || !sealPlan.preserveRetryBytes()) {
      if (!recorderState_.chunkTransaction.poison()) {
        poisonStateBlockTransaction();
        return D3DERR_DEVICELOST;
      }
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    if (!recorderState_.chunkTransaction.recordSealResult(false)) {
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    if (!recordCapacityPost(false)) return D3DERR_DEVICELOST;
    return D3DERR_INVALIDCALL;
  }
  const auto sealPlan = dxmt9::d3d9::pe::settleRecorderCommit({
      .phase = dxmt9::d3d9::pe::RecorderCommitPhase::Unsealed,
      .event = dxmt9::d3d9::pe::RecorderCommitEvent::SealAccepted,
  });
  if (!sealPlan.valid() || sealPlan.next() != dxmt9::d3d9::pe::RecorderCommitPhase::Sealed) {
    const bool postRecorded = recordCapacityPost(false);
    const bool transactionPoisoned = recorderState_.chunkTransaction.poison();
    if (!postRecorded || !transactionPoisoned) {
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  }
  if (!recorderState_.chunkTransaction.recordSealResult(true)) {
    const bool postRecorded = recordCapacityPost(false);
    const bool transactionPoisoned = recorderState_.chunkTransaction.poison();
    if (!postRecorded || !transactionPoisoned) {
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  }
  const bool evidenceRecorded = recorderState_.recordChunkSealedEvidence(
      semanticOwner->size(), semanticHandleCount, semanticPayloadBytes,
      semanticOwner->retainedCount());
  if (!evidenceRecorded) {
    (void)recorderState_.chunkTransaction.poison();
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  }
  D9CCommandChunk chunk{};
  chunk.version = D9C_COMMAND_CHUNK_VERSION;
  chunk.recordCount = semanticExact.header.recordCount;
  chunk.recordBytes = semanticExact.wireBytes;
  chunk.records = usedSharedCommandSlot ? D9CWireHandle{} : toWireHandle(semanticExact.wire.data());
  chunk.handleCount = semanticExact.header.handleCount;
  chunk.producerIdentity = semanticExact.producerIdentity;
  const PeCommandChunkCommitInfo info{
      .recordCount = chunk.recordCount,
      .payloadBytes = static_cast<std::uint32_t>(
          std::min<std::size_t>(payloadBytes, std::numeric_limits<std::uint32_t>::max())),
      .handleCount = chunk.handleCount,
      .wireBytes = chunk.recordBytes,
  };
  dxmt9::d3d9::pe::RecorderCommitPhase settlementPhase =
      dxmt9::d3d9::pe::RecorderCommitPhase::Sealed;
  const HRESULT hr =
      commitPendingCommandChunk(reason, chunk, info, &settlementPhase, claimedCommandSlot);
  if (FAILED(hr) && !recordCapacityPost(false)) {
    return D3DERR_DEVICELOST;
  }
  if (SUCCEEDED(hr)) {
    const auto beginDrain = dxmt9::d3d9::pe::settleRecorderCommit({
        .phase = settlementPhase,
        .event = dxmt9::d3d9::pe::RecorderCommitEvent::DrainPending,
    });
    const bool beginDrainAdmitted =
        beginDrain.valid() &&
        beginDrain.action() == dxmt9::d3d9::pe::RecorderCommitAction::BeginDrain;

    if (!beginDrainAdmitted) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    const auto drainPhase =
        beginDrainAdmitted ? beginDrain.next() : dxmt9::d3d9::pe::RecorderCommitPhase::Draining;

    const auto finishDrain = dxmt9::d3d9::pe::settleRecorderCommit({
        .phase = drainPhase,
        .event = dxmt9::d3d9::pe::RecorderCommitEvent::DrainComplete,
    });
    const auto resetPlan = dxmt9::d3d9::pe::settleRecorderCommit({
        .phase = finishDrain.valid() ? finishDrain.next()
                                     : dxmt9::d3d9::pe::RecorderCommitPhase::Drained,
        .event = dxmt9::d3d9::pe::RecorderCommitEvent::BuilderReset,
    });
    const auto warmPlan = dxmt9::d3d9::pe::settleRecorderCommit({
        .phase = resetPlan.valid() ? resetPlan.next() : dxmt9::d3d9::pe::RecorderCommitPhase::Reset,
        .event = dxmt9::d3d9::pe::RecorderCommitEvent::WarmEpochAdvance,
    });
    const bool finishDrainAdmitted =
        finishDrain.valid() &&
        finishDrain.action() == dxmt9::d3d9::pe::RecorderCommitAction::FinishDrain;
    const bool resetAdmitted =
        resetPlan.valid() && resetPlan.resetBuilder() &&
        resetPlan.action() == dxmt9::d3d9::pe::RecorderCommitAction::ResetBuilder &&
        dxmt9::d3d9::pe::recorderResetAfterDrainAllowed(false, false, false);
    const bool warmAdmitted =
        warmPlan.valid() && warmPlan.advanceWarmEpoch() &&
        warmPlan.action() == dxmt9::d3d9::pe::RecorderCommitAction::AdvanceWarmEpoch &&
        dxmt9::d3d9::pe::recorderWarmAdvanceAllowed(resetAdmitted, finishDrainAdmitted);
    const bool cleanupSettled = finishDrainAdmitted && resetAdmitted && warmAdmitted;
    DXMT9_ASSERT(cleanupSettled);
    if (!cleanupSettled) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }

    if (!recordCapacityPost(true)) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    const bool transactionCompleted = recorderState_.chunkTransaction.complete();
    if (!transactionCompleted) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    const bool advanceRetainerEpoch =
        reason == PeRecorderFlushReason::StateBlock ||
        (reason == PeRecorderFlushReason::Present &&
         (!semanticRecorderState_ || (semanticRecorderState_->presentEpochCounter++ & 63u) == 0u));
    // A capacity-post cut can publish Present inside appendRecord, before
    // the public Present call regains control. Use the sealed writer itself.
    const bool publishedPresent = semanticOwner->hasPresent();
    (void)semanticOwner->settle(advanceRetainerEpoch);
    if (semanticRecorderState_) {
      semanticRecorderState_->firstWriterAfterPresent = publishedPresent;
      if (publishedPresent) {
        semanticRecorderState_->prefixCadence.onPresentPublished(
            semanticRecorderState_->wirePresentOrdinal);
        endStBindingPinEpoch();
        const std::uint64_t frameOrdinal = ++semanticRecorderState_->wirePresentOrdinal;
        if (dxmt9::d3d9::pe::peHotKnobs.perfFrameSampling) {
          const auto& total = semanticRecorderState_->commandStats;
          auto& sample = semanticRecorderState_->producerSample;
          const auto indexed = total.indexedRingFallbacks - sample.previousIndexedFallbacks;
          const auto subbank = total.subbankRingFallbacks - sample.previousSubbankFallbacks;
          std::array<char, 512> producerFields{};
          const int written = std::snprintf(
              producerFields.data(), producerFields.size(),
              "frame=%llu sync_ns=%llu pace_ns=%llu slot_wait_ns=%llu "
              "const_fallbacks=%llu const_bytes=%llu sync_calls=%llu pace_calls=%llu "
              "slot_waits=%llu indexed_fallbacks=%llu",
              static_cast<unsigned long long>(frameOrdinal),
              static_cast<unsigned long long>(sample.syncNs),
              static_cast<unsigned long long>(sample.paceNs),
              static_cast<unsigned long long>(sample.slotWaitNs),
              static_cast<unsigned long long>(indexed + subbank),
              static_cast<unsigned long long>(total.constBytesWritten - sample.previousConstBytes),
              static_cast<unsigned long long>(sample.syncCalls),
              static_cast<unsigned long long>(sample.paceCalls),
              static_cast<unsigned long long>(sample.slotWaits),
              static_cast<unsigned long long>(indexed));
          if (written > 0) {
            const std::size_t len =
                std::min(static_cast<std::size_t>(written), producerFields.size() - 1);
            const std::string_view fields(producerFields.data(), len);
            dxmt9DeviceInfoLog("producer_frame %.*s", static_cast<int>(fields.size()),
                               fields.data());
            if (dxmt9PeTraceEnabled())
              dxmt9::diagnostics::report("dxmt9-pe-producer-frame", fields);
          }
          sample = {.previousConstBytes = total.constBytesWritten,
                    .previousIndexedFallbacks = total.indexedRingFallbacks,
                    .previousSubbankFallbacks = total.subbankRingFallbacks};
        }
        if ((frameOrdinal & 255u) == 0u) logCommandStats();
      }
      semanticRecorderState_->occlusionHintBudget.onWriterClosed(publishedPresent);
      semanticRecorderState_->chunkRetainedStreamMask = 0u;
      semanticRecorderState_->chunkRetainedIndexBuffer = false;
      semanticRecorderState_->chunkHasInStreamUploadCommit = false;
      semanticRecorderState_->openChunkStagedUploadBuffers.clear();
      semanticRecorderState_->openChunkStagedUploadOverflow = false;
      semanticRecorderState_->chunkUsedPayloadFirst = false;
      semanticRecorderState_->cadenceBytes = 0u;
      semanticRecorderState_->syncPublishedProducerSeq();
      semanticRecorderState_->drainReadyDeferredUnixReleases();
    }
    recorderState_.chunkTransaction.discard();
  }
  return hr;
}

HRESULT D3D9DeviceImpl::flushPeRecorder(PeRecorderFlushReason reason,
                                        PeRecorderFlushDisposition disposition) {
  const auto flushAction =
      planPeRecorderFlush(disposition, recorderState_.stateBlockTransaction.isPoisoned());
  if (flushAction != PeRecorderFlushAction::Submit) {
    return flushPendingCommandChunk(reason, disposition);
  }
  const HRESULT barrierHr = chunkBarrierFlush();
  if (FAILED(barrierHr)) return barrierHr;
  return flushPendingCommandChunk(reason, disposition);
}

HRESULT D3D9DeviceImpl::appendSetConstRecord(uint32_t recordType, UINT start, UINT count,
                                             const void* data, std::size_t elemSize) {
  const std::uint64_t payload64 = static_cast<std::uint64_t>(count) * elemSize;
  if (payload64 > 0xffffffffull - kStableSetConstCadenceBytes) {
    return D3DERR_INVALIDCALL;
  }
  const std::uint32_t payloadBytes = static_cast<std::uint32_t>(payload64);
  if (payloadBytes != 0 && !data) {
    return D3DERR_INVALIDCALL;
  }
  const auto* policy = dxmt9::d3d9::pe::peSemanticProducerPolicy(recordType);
  if (!policy) return D3DERR_INVALIDCALL;
  armSemanticRecord(
      policy->kind, recordType,
      D9CCommandChunkWireSetConst{.startRegister = start, .registerCount = count},
      std::span<const std::byte>(reinterpret_cast<const std::byte*>(data), payloadBytes));

  // Single emitter behind all six VS/PS constant kinds; keeps chunk seal
  // cadence aligned with the header+payload estimate.
  return appendRecord(recordType, kStableSetConstCadenceBytes + payloadBytes);
}

HRESULT D3D9DeviceImpl::flushConstShadow(ConstShadow& shadow, uint32_t recordType,
                                         std::size_t elemSize) {
  if (!shadow.dirty()) return S_OK;
  if (shadow.dirtyEnd <= shadow.dirtyStart) return S_OK;
  const uint32_t start = shadow.dirtyStart;
  const uint32_t count = shadow.dirtyEnd - start;
  const auto* data = shadow.values.data() + static_cast<std::size_t>(start) * elemSize;
  return appendSetConstRecord(recordType, start, count, data, elemSize);
}

HRESULT D3D9DeviceImpl::flushPendingConsts() {
  return dispatchPeConstFlushes(
      recorderState_.peConsts, false,
      [this](ConstShadow& shadow, std::size_t family) -> HRESULT {
        switch (family) {
          case 0u:
            return flushConstShadow(shadow, D9C_COMMAND_RECORD_SET_VS_CONST_F, sizeof(float) * 4u);
          case 1u:
            return flushConstShadow(shadow, D9C_COMMAND_RECORD_SET_VS_CONST_I,
                                    sizeof(std::int32_t) * 4u);
          case 2u:
            return flushConstShadow(shadow, D9C_COMMAND_RECORD_SET_VS_CONST_B,
                                    sizeof(std::uint32_t));
          case 3u:
            return flushConstShadow(shadow, D9C_COMMAND_RECORD_SET_PS_CONST_F, sizeof(float) * 4u);
          case 4u:
            return flushConstShadow(shadow, D9C_COMMAND_RECORD_SET_PS_CONST_I,
                                    sizeof(std::int32_t) * 4u);
          case 5u:
            return flushConstShadow(shadow, D9C_COMMAND_RECORD_SET_PS_CONST_B,
                                    sizeof(std::uint32_t));
        }
        return D3DERR_INVALIDCALL;
      },
      [](HRESULT hr) noexcept { return FAILED(hr); });
}

HRESULT D3D9DeviceImpl::chunkBarrierFlush() {
  const HRESULT constHr = flushPendingConsts();
  if (FAILED(constHr)) return constHr;
  if (!hasPendingHotState()) {
    return S_OK;
  }
  dxmt9::d3d9::pe::PeDrawParams applyParams{};
  applyParams.recordType = D9C_COMMAND_RECORD_APPLY_STATE;
  recorderState_.peSparsePayloads = dxmt9::d3d9::pe::PeDrawPayloads{};
  const bool builtPlan = withHeldRecorderCapability([&](const auto& access) noexcept {
    return buildSparseStatePlanForRecord(access, applyParams, false);
  });
  if (builtPlan) {
    armSemanticSparsePlan(dxmt9::d3d9::pe::PeSemanticProducerKind::ApplyState,
                          D9C_COMMAND_RECORD_APPLY_STATE);
    const HRESULT appendHr =
        appendRecord(D9C_COMMAND_RECORD_APPLY_STATE, kStableApplyStateCadenceBytes);
    if (FAILED(appendHr)) return appendHr;
    return S_OK;
  }
  return drainOversizedPendingStateAsApplyStateRecords();
}

template <typename Fill>
HRESULT D3D9DeviceImpl::appendSingleCategoryApplyState(Fill fill) {
  recorderState_.peSparseState = dxmt9::d3d9::pe::SparseStateInput{};
  fill();
  armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind::ApplyState,
                    D9C_COMMAND_RECORD_APPLY_STATE, recorderState_.peSparseHeader,
                    recorderState_.peSparseState);
  return appendRecord(D9C_COMMAND_RECORD_APPLY_STATE, kStableApplyStateCadenceBytes);
}

HRESULT D3D9DeviceImpl::drainOversizedPendingStateAsApplyStateRecords() {
  // Drain the four cappable collections (renderStates, tss,
  // samplerStates, transforms) in batches of cap-size. Each batch becomes
  // one APPLY_STATE record carrying ONLY that collection's batch; the
  // server applies unset categories idempotently, so an otherwise-empty
  // sparse record is safe.
  //
  // Section order is ascending by construction: every typed prepare walk
  // visits its bitmap from the lowest set bit and its rows in order.
  // appendPlainSection does not enforce ordering for these four categories,
  // but emitting them out of order would still change the wire shape.
  auto& sparseScratch = recorderState_.sparseScratch();
  auto renderStates = recorderState_.peState.pendingRenderStatesTyped();
  while (!renderStates.empty()) {
    const std::size_t n =
        recorderState_.peState.prepareRenderStateBatch(sparseScratch.renderStates);
    const HRESULT hr = appendSingleCategoryApplyState([&] {
      recorderState_.peSparseState.renderStates = std::span(sparseScratch.renderStates).first(n);
    });
    if (FAILED(hr)) return hr;
  }
  auto textureStageStates = recorderState_.peState.pendingTssTyped();
  while (!textureStageStates.empty()) {
    const std::size_t n =
        recorderState_.peState.prepareTextureStageStateBatch(sparseScratch.textureStageStates);
    const HRESULT hr = appendSingleCategoryApplyState([&] {
      recorderState_.peSparseState.textureStageStates =
          std::span(sparseScratch.textureStageStates).first(n);
    });
    if (FAILED(hr)) return hr;
  }
  auto samplerStates = recorderState_.peState.pendingSamplerStatesTyped();
  while (!samplerStates.empty()) {
    const std::size_t n =
        recorderState_.peState.prepareSamplerStateBatch(sparseScratch.samplerStates);
    const HRESULT hr = appendSingleCategoryApplyState([&] {
      recorderState_.peSparseState.samplerStates = std::span(sparseScratch.samplerStates).first(n);
    });
    if (FAILED(hr)) return hr;
  }
  auto transforms = recorderState_.peState.pendingTransformsTyped();
  while (!transforms.empty()) {
    const std::size_t n = recorderState_.peState.prepareTransformBatch(sparseScratch.transforms);
    const HRESULT hr = appendSingleCategoryApplyState([&] {
      recorderState_.peSparseState.transforms = std::span(sparseScratch.transforms).first(n);
    });
    if (FAILED(hr)) return hr;
  }
  // Remaining scalar pending bits (texture / stream / vs / ps / vdecl / RT
  // / DS / viewport / scissor / fvf / material / clip / lights /
  // lightEnable) all fit in one record. After draining the four cappable
  // collections above, the sparse build succeeds.
  if (!hasPendingHotState()) {
    return S_OK;
  }
  dxmt9::d3d9::pe::PeDrawParams tailParams{};
  tailParams.recordType = D9C_COMMAND_RECORD_APPLY_STATE;
  recorderState_.peSparsePayloads = dxmt9::d3d9::pe::PeDrawPayloads{};
  const bool tailBuilt = buildSparseStateForRecord(tailParams);
  if (!tailBuilt) {
    // Truly should never happen -- the four cappable collections are now
    // empty. Defensive: log + return failure rather than silently leaving
    // pending state dirty (which would let the upcoming barrier observe
    // stale server state).
    dxmt9DeviceDebugLog(
        "ERR: drainOversizedPendingStateAsApplyStateRecords could "
        "not build tail APPLY_STATE - pending state lost. Caller "
        "should treat as recorder failure.");
    return D3DERR_INVALIDCALL;
  }
  armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind::ApplyState,
                    D9C_COMMAND_RECORD_APPLY_STATE, recorderState_.peSparseHeader,
                    recorderState_.peSparseState);
  const HRESULT hr = appendRecord(D9C_COMMAND_RECORD_APPLY_STATE, kStableApplyStateCadenceBytes);
  if (FAILED(hr)) return hr;
  return S_OK;
}
