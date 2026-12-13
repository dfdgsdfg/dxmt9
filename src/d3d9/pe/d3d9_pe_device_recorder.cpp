/* src/d3d9/d3d9_pe_device_recorder.cpp — cold recorder settlement/flush.
 *
 * Commit, cleanup, and constant-drain paths are intentionally out of the
 * device class header. The hot owner calls these semantic cold boundaries
 * normally; the generic append envelope remains header-defined for its
 * recorder/cold-COM instantiations. */

#include "d3d9_pe_device_impl.hpp"
#include "d3d9_pe_append_preparation.hpp"
#include "d3d9_pe_trace.hpp"

#include <cstdlib>
#include <new>
#include <thread>

namespace {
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
#elif defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
  __builtin_ia32_pause();
#endif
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

bool tryAllocSharedUploadRingAt(std::uint32_t writePos, std::uint32_t consumerPos,
                                std::uint32_t capacity, std::uint32_t allocSize, std::uint32_t gap,
                                std::uint32_t& outOffset, std::uint32_t& outNextWrite) noexcept {
  if (capacity == 0u || allocSize + gap >= capacity) {
    return false;
  }
  if (writePos >= consumerPos) {
    if ((consumerPos == 0u && writePos + allocSize + gap <= capacity) ||
        (consumerPos > 0u && writePos + allocSize < capacity)) {
      outOffset = writePos;
      outNextWrite = writePos + allocSize;
      return true;
    }
    if (consumerPos > 0u && writePos + allocSize == capacity) {
      outOffset = writePos;
      outNextWrite = 0u;
      return true;
    }
    if (allocSize + gap <= consumerPos) {
      outOffset = 0u;
      outNextWrite = allocSize;
      return true;
    }
    return false;
  }
  if (writePos + allocSize + gap <= consumerPos) {
    outOffset = writePos;
    outNextWrite = writePos + allocSize;
    return true;
  }
  return false;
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

template <typename Preparation>
HRESULT D3D9DeviceImpl::appendSemanticRecordPrepared(
    std::uint32_t type, std::size_t bytes, PeProductionSemanticBatchOwner* semanticOwner,
    Preparation& preparation, const dxmt9::d3d9::pe::RecorderLockCapability* heldAccess) {
  constexpr bool constantFamily =
      dxmt9::d3d9::pe::isPeSemanticConstantAppendPreparation<Preparation>;
  constexpr bool sparsePlanFamily =
      dxmt9::d3d9::pe::isPeSemanticSparseAppendPreparation<Preparation>;

  auto& stagedInput = semanticRecorderState_->stagedInput;
  const auto maxRecords = maxPendingCommandRecords();
  const auto maxBytes = maxPendingCommandBytes();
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
          DXMT_ASSERT(((semanticRecorderState_->nonNullStreamMask >> slot) & 1u) ==
                      (isNonNull ? 1u : 0u));
          if ((semanticRecorderState_->chunkRetainedStreamMask & (1u << slot)) != 0u) {
            DXMT_ASSERT(isNonNull && semanticOwner->referencesBuffer(buf));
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
      PeRecorderGuard planGuard(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
      return planGuard.withCapability(recorderState_.recorderOwnership,
                                      recorderState_.stateBlockTransaction.capabilityEpoch(),
                                      resolveRebase);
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
                                     recorderState_.peSparseScratch, destinationSparse);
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
      PeRecorderGuard planGuard(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
      return planGuard.withCapability(
          recorderState_.recorderOwnership, recorderState_.stateBlockTransaction.capabilityEpoch(),
          [&](const auto& access) noexcept {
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
  DXMT_ASSERT(discardAdmitted);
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
    semanticRecorderState_->chunkHasPresent = false;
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
      (void)commitTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    return static_cast<HRESULT>(injectedFaultHr);
  }
  if (!commitTransaction.recordCaptureReservation(0u, 0u, false)) {
    (void)commitTransaction.poison();
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  }
  const bool peTraceRequested = dxmt9PeTraceEnabled();
  const bool peTraceActive = peTraceRequested && dxmt9PeTraceChunkBegin(dev_);
  HRESULT bridgeHr = S_OK;
  if (sharedCommandSlotIndex != D9C_SHARED_QUERY_INVALID_SLOT && semanticRecorderState_ &&
      semanticRecorderState_->sharedCommandRingActive) {
    auto* sr = semanticRecorderState_.get();
    auto* hdr = sr->sharedCommandRingHeader;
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
    slotMeta.flags = slotFlags;
    slotMeta.producerIdentity = chunk.producerIdentity;
    if (hasPresent) {
      __atomic_store_n(&hdr->producerPresentOrdinal, sr->wirePresentOrdinal + 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&slotMeta.state, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&hdr->producerSeq, nextSeq, __ATOMIC_SEQ_CST);
    const bool workerSleeping = __atomic_load_n(&hdr->consumerSleeping, __ATOMIC_SEQ_CST) != 0u;
    const bool ringFailStop = __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u;
    const bool baseAdvanceEpoch =
        commitReason == PeRecorderFlushReason::StateBlock ||
        (commitReason == PeRecorderFlushReason::Present && ((sr->presentEpochCounter & 63u) == 0u));
    const bool willAdvanceEpoch = semanticOwner->willAdvanceRetainerEpoch(baseAdvanceEpoch);
    bool presentWithinLatency = false;
    if (commitReason == PeRecorderFlushReason::Present && sr->chunkHasPresent && !hasReadback &&
        !willAdvanceEpoch && !ringFailStop && !dxmt9PeRecorderFaultsEnabled()) {
      const std::uint64_t nextPresentOrdinal = sr->wirePresentOrdinal + 1u;
      const std::uint32_t latency =
          std::min<std::uint32_t>(std::max<std::uint32_t>(1u, maxFrameLatencyShadow_), 2u);
      const std::uint64_t targetOrd =
          nextPresentOrdinal > latency ? (nextPresentOrdinal - latency) : 0u;
      presentWithinLatency = (targetOrd == 0u) || (__atomic_load_n(&hdr->completedPresentOrdinal,
                                                                   __ATOMIC_ACQUIRE) >= targetOrd);
    }
    // Worker-sole ring consumption for ordinary Present pacing: only take the
    // synchronous PE-thread ingest path on true barriers (readback, retainer epoch
    // advance, explicit barrier flushes, ring fail-stop, or injected faults).
    // For Present chunks beyond frame latency, ring PACE_PRESENT (wireBytes=2) so
    // the unix bridge wakes the worker and paces via waitPresentOrdinalBoundary
    // without taking sharedCommandIngestMutex or letting PE race ahead to ring-full.
    const bool needSyncDoorbell = dxmt9PeRecorderFaultsEnabled() || willAdvanceEpoch ||
                                  ringFailStop || hasReadback ||
                                  (!hasPresent && !reasonCanSkipCommandRingDoorbell(commitReason));
    if (needSyncDoorbell) {
      bridgeHr = hr32(dxmt9c_device_commit_shared_command_slot(
          dev_, D9C_SHARED_COMMAND_RING_DOORBELL, 1u, &chunk.producerIdentity));
    } else if (hasPresent && !presentWithinLatency) {
      bridgeHr = hr32(dxmt9c_device_commit_shared_command_slot(
          dev_, D9C_SHARED_COMMAND_RING_DOORBELL, D9C_SHARED_COMMAND_RING_DOORBELL_PACE_PRESENT,
          &chunk.producerIdentity));
    } else if (workerSleeping) {
      bridgeHr = hr32(dxmt9c_device_commit_shared_command_slot(
          dev_, D9C_SHARED_COMMAND_RING_DOORBELL, 0u, &chunk.producerIdentity));
    } else {
      bridgeHr = S_OK;
    }
  } else {
    if (semanticRecorderState_) {
      semanticRecorderState_->lastCommitUsedSharedCommandRing = false;
    }
    bridgeHr = hr32(dxmt9c_device_commit_chunk(dev_, &chunk));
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
    DXMT_ASSERT(false && "invalid bridge settlement");
    if (!commitTransaction.poison()) {
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  }
  if (FAILED(hr)) {
    // The unchanged C ABI cannot prove whether an entered commit
    // failed before or after unix-side publication/replay. Keep
    // sealed ownership for Reset/teardown cleanup, but poison the
    // PE recorder so ordinary app traffic cannot retry it.
    DXMT_ASSERT(composedBridgePlan.poison() && bridgePlan.poisons());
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
      commitTransaction.phase() != dxmt9::d3d9::pe::RecorderChunkTransactionPhase::BridgeAccepted) {
    (void)commitTransaction.poison();
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  }
  auto settlementPhase = bridgePlan.next();
  const auto capturePlan = dxmt9::d3d9::pe::settleRecorderCommit({
      .phase = settlementPhase,
      .event = dxmt9::d3d9::pe::RecorderCommitEvent::CaptureSkipped,
  });
  if (!capturePlan.valid()) {
    DXMT_ASSERT(false && "invalid capture settlement");
    if (!commitTransaction.poison()) {
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    poisonStateBlockTransaction();
    return D3DERR_DEVICELOST;
  } else {
    const auto disposition = dxmt9::d3d9::pe::RecorderChunkCaptureDisposition::Skipped;
    if (!commitTransaction.captureReservationMatches(0u, 0u, false)) {
      (void)commitTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    const bool transactionCaptureSettled = commitTransaction.recordCaptureResult(disposition);
    if (!transactionCaptureSettled) {
      (void)commitTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    settlementPhase = capturePlan.next();
    const bool captureCannotRetract =
        !dxmt9::d3d9::pe::recorderCaptureMayRetract(bridgePlan.commandAccepted());
    DXMT_ASSERT(captureCannotRetract);
    if (!captureCannotRetract) {
      (void)commitTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
  }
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

void D3D9DeviceImpl::ensureSharedCommandRingInitializedLocked() noexcept {
  if (!semanticRecorderState_) return;
  auto* sr = semanticRecorderState_.get();
  if (sr->sharedCommandRingChecked) return;
  sr->sharedCommandRingChecked = true;
  const auto* sp = sr->sharedQueueProgress;
  if (sp != nullptr &&
      (__atomic_load_n(&sp->sharedFlags, __ATOMIC_ACQUIRE) &
       D9C_SHARED_PROGRESS_FLAG_COMMAND_RING) != 0u &&
      sp->sharedCommandRingAddr != 0u &&
      (sizeof(void*) == 8u || sp->sharedCommandRingAddr <= 0xffffffffull) &&
      sp->sharedCommandRingSlotCount != 0u && sp->sharedCommandRingSlotCapacity != 0u) {
    auto* hdr = reinterpret_cast<D9CSharedCommandRingHeader*>(
        static_cast<std::uintptr_t>(sp->sharedCommandRingAddr));
    sr->sharedCommandRingHeader = hdr;
    sr->sharedCommandRingData = reinterpret_cast<std::uint8_t*>(hdr + 1);
    sr->sharedCommandRingSlotCount = sp->sharedCommandRingSlotCount;
    sr->sharedCommandRingSlotCapacity = sp->sharedCommandRingSlotCapacity;
    sr->sharedCommandRingActive = true;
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
      sp->sharedUploadRingAddr != 0u &&
      (sizeof(void*) == 8u || sp->sharedUploadRingAddr <= 0xffffffffull) &&
      sp->sharedUploadRingCapacity >= 64u * 1024u) {
    auto* hdr = reinterpret_cast<D9CSharedUploadRingHeader*>(
        static_cast<std::uintptr_t>(sp->sharedUploadRingAddr));
    state.sharedUploadRingHeader = hdr;
    state.sharedUploadRingData = reinterpret_cast<std::byte*>(hdr + 1);
    state.sharedUploadRingCapacity = static_cast<std::uint32_t>(sp->sharedUploadRingCapacity);
    state.sharedUploadRingWritePos = 0u;
    state.sharedUploadRingActive = true;
    try {
      state.peStagedUploadRanges.reserve(256u);
    } catch (...) {
    }
  }
}

bool D3D9DeviceImpl::RequestSharedRingFlushForChild() noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!semanticRecorderState_) return false;
  ensureSharedCommandRingInitializedLocked();
  auto* sr = semanticRecorderState_.get();
  auto* hdr = sr->sharedCommandRingHeader;
  if (!sr->sharedCommandRingActive || !hdr || !sr->lastCommitUsedSharedCommandRing ||
      sr->sharedCommandRingSeqToken == 0u ||
      __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u) {
    return false;
  }
  const std::uint64_t targetSeq = sr->sharedCommandRingSeqToken;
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
    const D9CCommandChunkProducerIdentity dummyId{};
    (void)dxmt9c_device_commit_shared_command_slot(dev_, D9C_SHARED_COMMAND_RING_DOORBELL, 0u,
                                                   &dummyId);
  }
  return true;
}

void D3D9DeviceImpl::ensureDirectRingSlotAttachedLocked() noexcept {
  auto* const semanticOwner = semanticBatchOwner();
  if (!semanticOwner || !semanticRecorderState_ || semanticOwner->size() != 0u ||
      semanticOwner->hasDirectRingSlot()) {
    return;
  }
  if (!recorderState_.commandChunkNegotiated || dxmt9PeRecorderFaultsEnabled()) {
    return;
  }
  ensureSharedCommandRingInitializedLocked();
  auto* sr = semanticRecorderState_.get();
  if (!sr->sharedCommandRingActive || !sr->sharedCommandRingHeader ||
      sr->sharedCommandRingSlotCount == 0u ||
      __atomic_load_n(&sr->sharedCommandRingHeader->failStop, __ATOMIC_ACQUIRE) != 0u) {
    return;
  }
  const std::uint32_t idx =
      static_cast<std::uint32_t>(sr->sharedCommandRingSeqToken % sr->sharedCommandRingSlotCount);
  if (__atomic_load_n(&sr->sharedCommandRingHeader->slots[idx].state, __ATOMIC_ACQUIRE) != 0u) {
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
  if (!semanticOwner || !state.sharedUploadRingActive || !recorderState_.commandChunkNegotiated ||
      recorderState_.stateBlockTransaction.isPoisoned() ||
      recorderState_.chunkTransaction.poisoned() || recorderState_.chunkTransaction.retryable() ||
      dxmt9PeRecorderFaultsEnabled() || state.sourceOrdinalHint != 0u) {
    return S_FALSE;
  }
  ensureSharedCommandRingInitializedLocked();
  if (!state.sharedCommandRingActive || !state.sharedCommandRingHeader ||
      __atomic_load_n(&state.sharedCommandRingHeader->failStop, __ATOMIC_ACQUIRE) != 0u) {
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
    const std::uint32_t producerArg =
        (activeLocks == 0u) ? state.sharedUploadRingWritePos : 0xffffffffu;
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
  if (state.sharedUploadRingActive) {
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
    }
    if (stagedRanges.empty()) {
      if (activeLocks == 0u && state.sharedUploadRingNeedsConsumerAdvance) {
        const HRESULT hr = static_cast<HRESULT>(dxmt9c_device_upload_shared_ring_ranges(
            dev_, nullptr, 0u, state.sharedUploadRingWritePos));
        if (SUCCEEDED(hr)) {
          state.sharedUploadRingNeedsConsumerAdvance = false;
        }
        return hr;
      }
      return S_OK;
    }
    const std::uint32_t producerArg =
        (activeLocks == 0u) ? state.sharedUploadRingWritePos : 0xffffffffu;
    const HRESULT hr = static_cast<HRESULT>(dxmt9c_device_upload_shared_ring_ranges(
        dev_, stagedRanges.data(), static_cast<std::uint32_t>(stagedRanges.size()), producerArg));
    stagedRanges.clear();
    state.sharedUploadRingNeedsConsumerAdvance = (activeLocks > 0u);
    return hr;
  }
  if (stagedRanges.empty()) {
    if (activeLocks == 0u) {
      state.peStagedUploadSize = 0u;
    }
    return S_OK;
  }
  const HRESULT hr = static_cast<HRESULT>(dxmt9c_device_upload_buffer_ranges(
      dev_, stagedRanges.data(), static_cast<std::uint32_t>(stagedRanges.size()),
      state.peStagedUploadBuf.get(), static_cast<std::uint32_t>(state.peStagedUploadSize)));
  stagedRanges.clear();
  if (activeLocks == 0u) {
    state.peStagedUploadSize = 0u;
  }
  return hr;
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
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!recorderState_.commandChunkNegotiated) {
    return false;
  }
  auto& state = *semanticRecorderState_;
  auto& stagedRanges = state.peStagedUploadRanges;
  auto& activeLocks = state.peStagedActiveLocks;
  ensureSharedUploadRingInitializedLocked();
  if (state.sharedUploadRingActive) {
    constexpr std::uint32_t kGap = 64u;
    const std::uint32_t allocSize = (size + 15u) & ~15u;
    if (allocSize < size || allocSize + kGap >= state.sharedUploadRingCapacity / 2u) {
      return false;
    }
    auto* hdr = state.sharedUploadRingHeader;
    const auto* sp = state.sharedQueueProgress;
    auto isFailStopped = [&]() noexcept {
      return (hdr && __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u) ||
             (sp && __atomic_load_n(&sp->failStopOrLost, __ATOMIC_ACQUIRE) != 0u);
    };
    if (isFailStopped()) {
      return false;
    }
    std::uint32_t off = 0u;
    std::uint32_t nextW = 0u;
    std::uint32_t r = __atomic_load_n(&hdr->consumerOffset, __ATOMIC_ACQUIRE);
    if (!tryAllocSharedUploadRingAt(state.sharedUploadRingWritePos, r,
                                    state.sharedUploadRingCapacity, allocSize, kGap, off, nextW)) {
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
      bool gotSpace = false;
      for (std::uint32_t iter = 0u; iter < 4096u; ++iter) {
        if (isFailStopped()) {
          return false;
        }
        r = __atomic_load_n(&hdr->consumerOffset, __ATOMIC_ACQUIRE);
        if (tryAllocSharedUploadRingAt(state.sharedUploadRingWritePos, r,
                                       state.sharedUploadRingCapacity, allocSize, kGap, off,
                                       nextW)) {
          gotSpace = true;
          break;
        }
        peCpuRelax();
        if ((iter & 63u) == 63u) {
          std::this_thread::yield();
        }
      }
      if (!gotSpace) {
        return false;
      }
    }
    state.sharedUploadRingWritePos = nextW;
    ++activeLocks;
    outSrcOffset = off;
    *outPtr = state.sharedUploadRingData + off;
    return true;
  }
  auto& stagedBuf = state.peStagedUploadBuf;
  auto& stagedSize = state.peStagedUploadSize;
  auto& stagedCapacity = state.peStagedUploadCapacity;
  try {
    if (!stagedBuf) {
      stagedBuf.reset(new (std::nothrow) std::byte[kPeStagedUploadCapacity]);
      if (!stagedBuf) {
        return false;
      }
      stagedCapacity = kPeStagedUploadCapacity;
      stagedRanges.reserve(256u);
    }
    if (stagedSize + size > stagedCapacity) {
      if (activeLocks != 0u) {
        return false;
      }
      if (FAILED(flushPeStagedBufferUploadsLocked())) {
        return false;
      }
    }
    const std::size_t offset = stagedSize;
    stagedSize += size;
    ++activeLocks;
    outSrcOffset = static_cast<std::uint32_t>(offset);
    *outPtr = stagedBuf.get() + offset;
    return true;
  } catch (...) {
    return false;
  }
}

void D3D9DeviceImpl::CommitStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                                 std::uint32_t dstOffset, std::uint32_t srcOffset,
                                                 std::uint32_t size, bool isDiscard) noexcept {
  if (!semanticRecorderState_) {
    return;
  }
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  auto& state = *semanticRecorderState_;
  const std::size_t boundCapacity = state.sharedUploadRingActive
                                        ? static_cast<std::size_t>(state.sharedUploadRingCapacity)
                                        : state.peStagedUploadSize;
  auto& stagedRanges = state.peStagedUploadRanges;
  auto& activeLocks = state.peStagedActiveLocks;
  if (activeLocks > 0u) {
    --activeLocks;
  }
  if (!buffer.valid() || size == 0u || srcOffset > boundCapacity ||
      size > boundCapacity - srcOffset) {
    return;
  }
  const std::uint32_t uploadFlags =
      isDiscard ? D9C_BUFFER_RANGE_UPLOAD_FLAG_DISCARD : D9C_BUFFER_RANGE_UPLOAD_FLAG_NONE;
  try {
    if (!isDiscard && !stagedRanges.empty()) {
      auto& last = stagedRanges.back();
      if (last.objectId == buffer.identity.objectId &&
          last.generation == buffer.identity.generation &&
          last.dstOffset + last.size == dstOffset && last.srcOffset + last.size == srcOffset) {
        last.size += size;
        return;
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
    (void)flushPeStagedBufferUploadsLocked();
  }
}

bool D3D9DeviceImpl::QueryDirectRingCommandSeqsForChild(
    std::uint64_t& outProducerSeq, std::uint64_t& outCompletedProducerSeq) noexcept {
  outProducerSeq = 0u;
  outCompletedProducerSeq = 0u;
  if (!semanticRecorderState_ || !dev_) {
    return false;
  }
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!recorderState_.commandChunkNegotiated) {
    return false;
  }
  auto& state = *semanticRecorderState_;
  ensureSharedCommandRingInitializedLocked();
  ensureSharedUploadRingInitializedLocked();
  if (!state.sharedCommandRingActive || !state.sharedCommandRingHeader ||
      !state.sharedUploadRingActive) {
    return false;
  }
  auto* hdr = state.sharedCommandRingHeader;
  if (__atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u) {
    return false;
  }
  outProducerSeq = __atomic_load_n(&hdr->producerSeq, __ATOMIC_ACQUIRE);
  outCompletedProducerSeq = __atomic_load_n(&hdr->completedProducerSeq, __ATOMIC_ACQUIRE);
  return true;
}

void D3D9DeviceImpl::CommitDirectSlabSwitchForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                                    std::uint32_t slabIndex) noexcept {
  if (!semanticRecorderState_ || !buffer.valid() || slabIndex >= D9C_BUFFER_DIRECT_RING_MAX_SLABS) {
    return;
  }
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  auto& state = *semanticRecorderState_;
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
  }
}

bool D3D9DeviceImpl::TryAcquirePeTextureUmaUploadForChild(std::uint32_t byteSize, void** outPtr,
                                                          std::uint32_t& outRingOffset) noexcept {
  constexpr std::uint32_t kMaxUmaTexUploadBytes = 8u * 1024u * 1024u;
  if (!outPtr || byteSize == 0u || byteSize > kMaxUmaTexUploadBytes || !semanticRecorderState_) {
    return false;
  }
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  auto* const semanticOwner = semanticBatchOwner();
  if (!semanticOwner || !recorderState_.commandChunkNegotiated ||
      recorderState_.stateBlockTransaction.isPoisoned() ||
      recorderState_.chunkTransaction.poisoned() || recorderState_.chunkTransaction.retryable() ||
      dxmt9PeRecorderFaultsEnabled() || semanticRecorderState_->sourceOrdinalHint != 0u) {
    return false;
  }
  auto& state = *semanticRecorderState_;
  ensureSharedCommandRingInitializedLocked();
  if (!state.sharedCommandRingActive || !state.sharedCommandRingHeader ||
      __atomic_load_n(&state.sharedCommandRingHeader->failStop, __ATOMIC_ACQUIRE) != 0u) {
    return false;
  }
  ensureSharedUploadRingInitializedLocked();
  if (!state.sharedUploadRingActive || !state.sharedUploadRingHeader ||
      !state.sharedUploadRingData) {
    return false;
  }
  constexpr std::uint32_t kGap = 64u;
  const std::uint32_t allocSize = (byteSize + 15u) & ~15u;
  if (allocSize < byteSize || allocSize + kGap >= state.sharedUploadRingCapacity / 2u) {
    return false;
  }
  auto* hdr = state.sharedUploadRingHeader;
  const auto* sp = state.sharedQueueProgress;
  auto isFailStopped = [&]() noexcept {
    return (hdr && __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) != 0u) ||
           (sp && __atomic_load_n(&sp->failStopOrLost, __ATOMIC_ACQUIRE) != 0u);
  };
  if (isFailStopped()) {
    return false;
  }
  std::uint32_t off = 0u;
  std::uint32_t nextW = 0u;
  std::uint32_t r = __atomic_load_n(&hdr->consumerOffset, __ATOMIC_ACQUIRE);
  if (!tryAllocSharedUploadRingAt(state.sharedUploadRingWritePos, r, state.sharedUploadRingCapacity,
                                  allocSize, kGap, off, nextW)) {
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
    bool gotSpace = false;
    for (std::uint32_t iter = 0u; iter < 4096u; ++iter) {
      if (isFailStopped()) {
        return false;
      }
      r = __atomic_load_n(&hdr->consumerOffset, __ATOMIC_ACQUIRE);
      if (tryAllocSharedUploadRingAt(state.sharedUploadRingWritePos, r,
                                     state.sharedUploadRingCapacity, allocSize, kGap, off, nextW)) {
        gotSpace = true;
        break;
      }
      peCpuRelax();
      if ((iter & 63u) == 63u) {
        std::this_thread::yield();
      }
    }
    if (!gotSpace) {
      return false;
    }
  }
  state.sharedUploadRingWritePos = nextW;
  ++state.peStagedActiveLocks;
  outRingOffset = off;
  *outPtr = state.sharedUploadRingData + off;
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
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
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
    const std::uint32_t producerArg =
        (activeLocks == 0u) ? state.sharedUploadRingWritePos : 0xffffffffu;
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
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  auto& state = *semanticRecorderState_;
  if (state.peStagedActiveLocks > 0u) {
    --state.peStagedActiveLocks;
  }
  if (state.sharedUploadRingActive) {
    state.sharedUploadRingNeedsConsumerAdvance = true;
  }
}

std::uint64_t D3D9DeviceImpl::CurrentSharedCommandProducerSeqForChild() const noexcept {
  if (!semanticRecorderState_ || !semanticRecorderState_->sharedCommandRingActive) {
    return 0u;
  }
  return semanticRecorderState_->sharedCommandRingSeqToken + 1u;
}

std::uint64_t D3D9DeviceImpl::CompletedSharedCommandSeqForChild() const noexcept {
  if (!semanticRecorderState_ || !semanticRecorderState_->sharedCommandRingActive ||
      !semanticRecorderState_->sharedCommandRingHeader) {
    return 0u;
  }
  return __atomic_load_n(&semanticRecorderState_->sharedCommandRingHeader->completedProducerSeq,
                         __ATOMIC_ACQUIRE);
}

HRESULT D3D9DeviceImpl::FlushStagedBufferUploadsIfPendingForChild() noexcept {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  if (!semanticRecorderState_) {
    return S_OK;
  }
  const bool needAdvance = semanticRecorderState_->sharedUploadRingActive &&
                           semanticRecorderState_->sharedUploadRingNeedsConsumerAdvance &&
                           semanticRecorderState_->peStagedActiveLocks == 0u;
  return (semanticRecorderState_->peStagedUploadRanges.empty() && !needAdvance)
             ? S_OK
             : flushPeStagedBufferUploadsLocked();
}

HRESULT D3D9DeviceImpl::flushPendingCommandChunk(PeRecorderFlushReason reason,
                                                 PeRecorderFlushDisposition disposition) {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const auto flushAction =
      planPeRecorderFlush(disposition, recorderState_.stateBlockTransaction.isPoisoned());
  if (flushAction == PeRecorderFlushAction::Discard) {
    if (semanticRecorderState_) {
      semanticRecorderState_->peStagedUploadRanges.clear();
      if (semanticRecorderState_->peStagedActiveLocks == 0u) {
        semanticRecorderState_->peStagedUploadSize = 0u;
      }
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
  if (peRecorderRetryBytesReady(semanticRetryBytes,
                                recorderState_.chunkTransaction.retryable())) {
    if (!recorderState_.chunkTransaction.reopenBridgePreEffectRetry()) {
      (void)recorderState_.chunkTransaction.poison();
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
  }
  if (!recorderState_.commandChunkNegotiated) {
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
      const auto* hdr = sr->sharedCommandRingHeader;
      if (sr->sharedCommandRingActive && hdr != nullptr &&
          __atomic_load_n(&hdr->failStop, __ATOMIC_ACQUIRE) == 0u &&
          __atomic_load_n(&hdr->slots[idx].state, __ATOMIC_ACQUIRE) == 0u &&
          semanticOwner->emitDirectRingSlot(semanticExact)) {
        claimedCommandSlot = idx;
        emitted = true;
        usedSharedCommandSlot = true;
        sr->chunkUsedPayloadFirst = true;
      } else {
        (void)semanticOwner->detachDirectRingSlotToLocal();
      }
    }
    if (!usedSharedCommandSlot && sr->sharedCommandRingActive && sr->sharedCommandRingHeader &&
        __atomic_load_n(&sr->sharedCommandRingHeader->failStop, __ATOMIC_ACQUIRE) == 0u) {
      const auto layout = dxmt9::d3d9::pe::planExactCommandChunkLayout(
          static_cast<std::uint32_t>(semanticOwner->size()),
          static_cast<std::uint32_t>(semanticHandleCount),
          static_cast<std::uint32_t>(semanticPayloadBytes));
      if (layout.valid() && layout.totalBytes <= sr->sharedCommandRingSlotCapacity) {
        auto* hdr = sr->sharedCommandRingHeader;
        const std::uint32_t idx = static_cast<std::uint32_t>(sr->sharedCommandRingSeqToken %
                                                             sr->sharedCommandRingSlotCount);
        if (__atomic_load_n(&hdr->slots[idx].state, __ATOMIC_ACQUIRE) != 0u &&
            sr->sharedCommandRingSeqToken > __atomic_load_n(&hdr->consumerSeq, __ATOMIC_ACQUIRE)) {
          const D9CCommandChunkProducerIdentity dummyId{};
          (void)dxmt9c_device_commit_shared_command_slot(dev_, D9C_SHARED_COMMAND_RING_DOORBELL, 1u,
                                                         &dummyId);
        }
        if (__atomic_load_n(&hdr->slots[idx].state, __ATOMIC_ACQUIRE) == 0u) {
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
  chunk.records =
      usedSharedCommandSlot ? D9CWireHandle{} : toWireHandle(semanticExact.wire.data());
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
    DXMT_ASSERT(cleanupSettled);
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
    (void)semanticOwner->settle(advanceRetainerEpoch);
    if (semanticRecorderState_) {
      if (semanticRecorderState_->chunkHasPresent) {
        ++semanticRecorderState_->wirePresentOrdinal;
      }
      semanticRecorderState_->chunkRetainedStreamMask = 0u;
      semanticRecorderState_->chunkRetainedIndexBuffer = false;
      semanticRecorderState_->chunkHasInStreamUploadCommit = false;
      semanticRecorderState_->chunkHasPresent = false;
      semanticRecorderState_->chunkUsedPayloadFirst = false;
      semanticRecorderState_->cadenceBytes = 0u;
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

  // The stable header+payload estimate keeps the prior capacity-precheck
  // behavior, so chunk seal cadence is unchanged. Both guards above are
  // untouched, which is why flushConstShadow's DXMT9_SPLIT_SPARSE_CONST_
  // RECORDS diagnostic path and its telemetry need no changes: this is
  // the single emitter behind all six VS/PS constant kinds.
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
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  const HRESULT constHr = flushPendingConsts();
  if (FAILED(constHr)) return constHr;
  if (!hasPendingHotState()) {
    return S_OK;
  }
  dxmt9::d3d9::pe::PeDrawParams applyParams{};
  applyParams.recordType = D9C_COMMAND_RECORD_APPLY_STATE;
  recorderState_.peSparsePayloads = dxmt9::d3d9::pe::PeDrawPayloads{};
  const bool explicitSnapshot = dxmt9::d3d9::pe::dxmt9PeFullSnapshotEnabled();
  bool builtPlan = false;
  bool builtExplicit = false;
  if (explicitSnapshot) {
    builtExplicit = buildSparseStateForRecord(applyParams, false, false);
  } else {
    builtPlan = recorderLock.withCapability(
        recorderState_.recorderOwnership, recorderState_.stateBlockTransaction.capabilityEpoch(),
        [&](const auto& access) noexcept {
          return buildSparseStatePlanForRecord(access, applyParams, false);
        });
  }
  if (builtPlan || builtExplicit) {
    if (builtPlan) {
      armSemanticSparsePlan(dxmt9::d3d9::pe::PeSemanticProducerKind::ApplyState,
                            D9C_COMMAND_RECORD_APPLY_STATE);
    } else {
      armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind::ApplyState,
                        D9C_COMMAND_RECORD_APPLY_STATE, recorderState_.peSparseHeader,
                        recorderState_.peSparseState);
    }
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
  auto renderStates = recorderState_.peState.pendingRenderStatesTyped();
  while (!renderStates.empty()) {
    const std::size_t n =
        recorderState_.peState.prepareRenderStateBatch(recorderState_.peSparseScratch.renderStates);
    const HRESULT hr = appendSingleCategoryApplyState([&] {
      recorderState_.peSparseState.renderStates =
          std::span(recorderState_.peSparseScratch.renderStates).first(n);
    });
    if (FAILED(hr)) return hr;
  }
  auto textureStageStates = recorderState_.peState.pendingTssTyped();
  while (!textureStageStates.empty()) {
    const std::size_t n = recorderState_.peState.prepareTextureStageStateBatch(
        recorderState_.peSparseScratch.textureStageStates);
    const HRESULT hr = appendSingleCategoryApplyState([&] {
      recorderState_.peSparseState.textureStageStates =
          std::span(recorderState_.peSparseScratch.textureStageStates).first(n);
    });
    if (FAILED(hr)) return hr;
  }
  auto samplerStates = recorderState_.peState.pendingSamplerStatesTyped();
  while (!samplerStates.empty()) {
    const std::size_t n = recorderState_.peState.prepareSamplerStateBatch(
        recorderState_.peSparseScratch.samplerStates);
    const HRESULT hr = appendSingleCategoryApplyState([&] {
      recorderState_.peSparseState.samplerStates =
          std::span(recorderState_.peSparseScratch.samplerStates).first(n);
    });
    if (FAILED(hr)) return hr;
  }
  auto transforms = recorderState_.peState.pendingTransformsTyped();
  while (!transforms.empty()) {
    const std::size_t n =
        recorderState_.peState.prepareTransformBatch(recorderState_.peSparseScratch.transforms);
    const HRESULT hr = appendSingleCategoryApplyState([&] {
      recorderState_.peSparseState.transforms =
          std::span(recorderState_.peSparseScratch.transforms).first(n);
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
  const bool tailBuilt = buildSparseStateForRecord(tailParams, false);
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

HRESULT D3D9DeviceImpl::appendDrawRecordFast(dxmt9::d3d9::pe::PeSemanticProducerKind producer,
                                             std::uint32_t recordType, std::size_t baseCadenceBytes,
                                             const D9CCommandChunkWireDrawHeader& zeroDeltaHeader,
                                             const dxmt9::d3d9::pe::PeDrawPayloads& upPayloads) {
  assertRecorderThreadConfined();
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);

  const bool fullSnapshot = dxmt9::d3d9::pe::dxmt9PeFullSnapshotEnabled();
  const bool faultsEnabled = dxmt9PeRecorderFaultsEnabled();
  const bool isIndexed = recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE;
  const bool isUp = recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                    recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP;
  auto* const semanticOwner = semanticBatchOwner();
  if (semanticRecorderState_ && !semanticRecorderState_->peStagedUploadRanges.empty()) {
    const HRESULT uploadHr =
        maybeEmitInStreamSharedUploadRangesLocked(/*allowFlushBeforeDiscard=*/true);
    if (FAILED(uploadHr)) return uploadHr;
  }

  const bool inlineConstDelta = dxmt9PeInlineConstDeltaEnabled();

  if (!recorderState_.stateBlockTransaction.isPoisoned() && recorderState_.commandChunkNegotiated &&
      !fullSnapshot && !faultsEnabled && semanticRecorderState_ != nullptr &&
      semanticOwner != nullptr && !recorderState_.chunkTransaction.retryable()) {
    const std::uint32_t vsFloatLimit = semanticRecorderState_->boundVsMaxConstF;
    const std::uint32_t psFloatLimit = semanticRecorderState_->boundPsMaxConstF;
    if (__builtin_expect(!semanticRecorderState_->sharedConstRingChecked, 0)) {
      semanticRecorderState_->sharedConstRingChecked = true;
      const auto* sp = semanticRecorderState_->sharedQueueProgress;
      if (sp != nullptr &&
          (__atomic_load_n(&sp->sharedFlags, __ATOMIC_ACQUIRE) &
           D9C_SHARED_PROGRESS_FLAG_CONST_RING) != 0u &&
          sp->sharedConstRingAddr != 0u &&
          (sizeof(void*) == 8u || sp->sharedConstRingAddr <= 0xffffffffull) &&
          dxmt9::d3d9::umaConstRingCapacityValid(
              static_cast<std::uint32_t>(sp->sharedConstRingCapacity))) {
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

    std::array<D9CCommandChunkWireUmaConstBank, dxmt9::d3d9::kUmaMaxBanksPerDraw> umaBanks{};
    std::uint32_t umaBankCount = 0u;
    std::uint64_t savedUmaCursor = semanticRecorderState_->sharedConstRingAlloc.writeCursor;
    bool vsUsedUma = false;
    bool psUsedUma = false;
    if (inlineConstDelta && semanticRecorderState_->sharedConstRingActive &&
        semanticRecorderState_->sharedConstRingHeader != nullptr &&
        __atomic_load_n(&semanticRecorderState_->sharedConstRingHeader->failStop,
                        __ATOMIC_ACQUIRE) == 0u) {
      auto* const constRingHdr = semanticRecorderState_->sharedConstRingHeader;
      std::byte* const constRingData = semanticRecorderState_->sharedConstRingData;
      auto& constAlloc = semanticRecorderState_->sharedConstRingAlloc;
      auto stageUmaStageBanks = [&](const ConstShadow& shadow, std::uint16_t stage,
                                    std::uint32_t limit, bool indexedFloat) noexcept -> bool {
        if (indexedFloat || limit == 0u) return false;
        std::uint32_t dStart = 0u;
        std::uint32_t dEnd = 0u;
        if (!shadow.dirtyRangeBelow(limit, dStart, dEnd)) return false;
        const std::uint64_t stageSavedCursor = constAlloc.writeCursor;
        const std::uint32_t stageSavedCount = umaBankCount;
        const std::uint32_t firstBank = dxmt9::d3d9::umaBankForReg(stage, dStart);
        const std::uint32_t lastBank = dxmt9::d3d9::umaBankForReg(stage, dEnd - 1u);
        for (std::uint32_t b = firstBank; b <= lastBank; ++b) {
          const std::uint32_t bStart = dxmt9::d3d9::umaBankStartReg(stage, b);
          const std::uint32_t bRegs = dxmt9::d3d9::umaBankRegCount(stage, b);
          const std::uint32_t bCheckEnd = std::min(bStart + bRegs, limit);
          if (shadow.countDirtyInRange(bStart, bCheckEnd) == 0u) continue;
          const std::uint32_t alignedSpan = dxmt9::d3d9::umaBankAlignedSpan(stage, b);
          const auto allocRes = constAlloc.tryAllocateCached(alignedSpan, [&]() noexcept {
            return __atomic_load_n(&constRingHdr->gpuCompletedCursor, __ATOMIC_ACQUIRE);
          });
          if (!allocRes.ok || umaBankCount >= umaBanks.size()) {
            constAlloc.writeCursor = stageSavedCursor;
            umaBankCount = stageSavedCount;
            return false;
          }
          const std::size_t bankBytes = static_cast<std::size_t>(bRegs) * 16u;
          const std::size_t srcOff = static_cast<std::size_t>(bStart) * 16u;
          std::byte* const dstPtr = constRingData + allocRes.physOffset;
          if (srcOff < shadow.values.size()) {
            const std::size_t copyBytes = std::min(bankBytes, shadow.values.size() - srcOff);
            std::memcpy(dstPtr, shadow.values.data() + srcOff, copyBytes);
            if (copyBytes < bankBytes) {
              std::memset(dstPtr + copyBytes, 0, bankBytes - copyBytes);
            }
          } else {
            std::memset(dstPtr, 0, bankBytes);
          }
          umaBanks[umaBankCount++] = D9CCommandChunkWireUmaConstBank{
              .ringCursor = allocRes.cursor,
              .stage = stage,
              .bank = static_cast<std::uint16_t>(b),
              .regCount = static_cast<std::uint16_t>(bRegs),
              .reserved = 0u,
          };
        }
        return umaBankCount > stageSavedCount;
      };
      vsUsedUma = stageUmaStageBanks(recorderState_.peConsts.vsConstF, 0u, vsFloatLimit,
                                     semanticRecorderState_->boundVsIndexedFloat);
      psUsedUma = stageUmaStageBanks(recorderState_.peConsts.psConstF, 1u, psFloatLimit,
                                     semanticRecorderState_->boundPsIndexedFloat);
    }

    const std::uint32_t inlineVsFloatLimit = vsUsedUma ? 0u : vsFloatLimit;
    const std::uint32_t inlinePsFloatLimit = psUsedUma ? 0u : psFloatLimit;
    // Phase 1B: Split wide disjoint VS/PS float constant bounding boxes using
    // the exact dirtyWords[4] bitmap when a clean gap >= 16 registers separates
    // leading dirty runs from the tail run, avoiding 10-25x wire amplification.
    if (inlineConstDelta && (inlineVsFloatLimit != 0u || inlinePsFloatLimit != 0u)) {
      auto splitWideConstRuns = [&](ConstShadow& shadow, std::uint32_t limit,
                                    dxmt9::d3d9::pe::PeSemanticProducerKind constProducer,
                                    std::uint32_t constRecordType) noexcept -> HRESULT {
        std::uint32_t boundStart = 0u;
        std::uint32_t boundEnd = 0u;
        if (!shadow.dirtyRangeBelow(limit, boundStart, boundEnd) ||
            (boundEnd - boundStart) < 48u || boundEnd > 256u) {
          return S_OK;
        }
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
        const std::uint32_t lastWord = (capped - 1u) >> 6u;
        for (std::uint32_t w = 0u; w <= lastWord; ++w) {
          std::uint64_t bits = shadow.dirtyWords[w];
          if (w == lastWord) {
            const std::uint32_t rem = ((capped - 1u) & 63u) + 1u;
            if (rem < 64u) {
              bits &= (std::uint64_t{1} << rem) - 1u;
            }
          }
          while (bits != 0u) {
            const std::uint32_t bit = static_cast<std::uint32_t>(__builtin_ctzll(bits));
            bits &= bits - 1u;
            const std::uint32_t reg = w * 64u + bit;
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
        }
        return S_OK;
      };
      const HRESULT vsSplitHr =
          inlineVsFloatLimit != 0u
              ? splitWideConstRuns(recorderState_.peConsts.vsConstF, inlineVsFloatLimit,
                                   dxmt9::d3d9::pe::PeSemanticProducerKind::VsFloatConstant,
                                   D9C_COMMAND_RECORD_SET_VS_CONST_F)
              : S_OK;
      if (FAILED(vsSplitHr)) {
        semanticRecorderState_->sharedConstRingAlloc.writeCursor = savedUmaCursor;
        return vsSplitHr;
      }
      const HRESULT psSplitHr =
          inlinePsFloatLimit != 0u
              ? splitWideConstRuns(recorderState_.peConsts.psConstF, inlinePsFloatLimit,
                                   dxmt9::d3d9::pe::PeSemanticProducerKind::PsFloatConstant,
                                   D9C_COMMAND_RECORD_SET_PS_CONST_F)
              : S_OK;
      if (FAILED(psSplitHr)) {
        semanticRecorderState_->sharedConstRingAlloc.writeCursor = savedUmaCursor;
        return psSplitHr;
      }
    }

    const bool anyConstDirty =
        umaBankCount != 0u ||
        recorderState_.peConsts.anyDirtyForLimits(inlineVsFloatLimit, inlinePsFloatLimit);
    const std::size_t pendingConstBytes = [&]() noexcept -> std::size_t {
      if (!inlineConstDelta || !anyConstDirty) return 0u;
      std::size_t constBytes = umaBankCount * sizeof(D9CCommandChunkWireUmaConstBank);
      const auto addConst = [&](const ConstShadow& s, std::uint32_t limit,
                                std::size_t elem) noexcept {
        std::uint32_t start = 0u;
        std::uint32_t end = 0u;
        if (s.dirtyRangeBelow(limit, start, end)) {
          constBytes += static_cast<std::size_t>(end - start) * elem;
        }
      };
      addConst(recorderState_.peConsts.vsConstF, inlineVsFloatLimit, 16u);
      addConst(recorderState_.peConsts.vsConstI, 16u, 16u);
      addConst(recorderState_.peConsts.vsConstB, 16u, 4u);
      addConst(recorderState_.peConsts.psConstF, inlinePsFloatLimit, 16u);
      addConst(recorderState_.peConsts.psConstI, 16u, 16u);
      addConst(recorderState_.peConsts.psConstB, 16u, 4u);
      return constBytes;
    }();
    const std::size_t estDrawPayload = sizeof(D9CCommandChunkWireDrawHeader) + 128u +
                                       pendingConstBytes + upPayloads.upVertex.size() +
                                       upPayloads.upIndex.size();

    // Phase 1B: Pre-flush directly on the fast path using actual wire payload
    // bytes instead of falling out to the slow SparseStatePlan cliff on seal.
    const auto maxRecords = maxPendingCommandRecords();
    const auto maxBytes = maxPendingCommandBytes();
    {
      const auto recordCountBefore = semanticOwner->size();
      const auto prior = semanticOwner->fastFrontier();
      const std::size_t priorPayload = recordCountBefore != 0u ? prior.payloadBytes : 0u;
      if (__builtin_expect(recordCountBefore > 0u &&
                               (recordCountBefore + 1u >= maxRecords ||
                                priorPayload + estDrawPayload >= maxBytes),
                           0)) {
        const HRESULT flushHr = flushPendingCommandChunk(PeRecorderFlushReason::CapacityPre);
        if (FAILED(flushHr)) {
          semanticRecorderState_->sharedConstRingAlloc.writeCursor = savedUmaCursor;
          return flushHr;
        }
      }
    }

    const auto commitDirectDraw = [&](std::size_t /*cadenceBytes*/, auto&& appendFn) -> HRESULT {
      const auto recordCountBefore = semanticOwner->size();
      const auto prior = semanticOwner->fastFrontier();
      const std::size_t priorHandles = recordCountBefore != 0u ? prior.handleCount : 0u;
      const std::size_t priorPayload = recordCountBefore != 0u ? prior.payloadBytes : 0u;
      if (__builtin_expect(recordCountBefore + 1u >= maxRecords ||
                               priorPayload + estDrawPayload >= maxBytes,
                           0)) {
        return S_FALSE;
      }
      if (__builtin_expect(recordCountBefore == 0u, 0)) {
        ensureDirectRingSlotAttachedLocked();
      }
      if (__builtin_expect(!recorderState_.prepareChunkRecord(recordType, estDrawPayload, false,
                                                              recordCountBefore, priorHandles,
                                                              priorPayload,
                                                              semanticOwner->retainedCount()),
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
        DXMT_ASSERT(submittedIndexBufferKnown_);
        DXMT_ASSERT(semanticOwner->referencesBuffer(recorderState_.peBindingView.indexBuffer));
      }
#endif
      const HRESULT fastHr = commitDirectDraw(
          baseCadenceBytes, [&](std::uint64_t sourceOrd, std::uint64_t recordOrd) noexcept {
            return semanticOwner->tryAppendZeroDeltaDrawRecord(
                producer, recordType, zeroDeltaHeader, sourceOrd, recordOrd);
          });
      if (fastHr != S_FALSE) return fastHr;
    } else if (inlineConstDelta || !anyConstDirty) {
      for (int attempt = 0; attempt < 2; ++attempt) {
        const std::uint32_t curUnretainedStreams =
            isUp ? 0u
                 : (semanticRecorderState_->nonNullStreamMask &
                    ~semanticRecorderState_->chunkRetainedStreamMask);
        PeProductionSemanticBatchOwner::PeDirectSparseDrawReceipt receipt{};
        const HRESULT fastHr = commitDirectDraw(
            baseCadenceBytes + pendingConstBytes,
            [&](std::uint64_t sourceOrd, std::uint64_t recordOrd) noexcept {
              return semanticOwner->tryAppendDirectSparseDrawRecord(
                  producer, recordType, zeroDeltaHeader, recorderState_.peState,
                  recorderState_.peConsts, recorderState_.peBindingView, inlineConstDelta,
                  curUnretainedStreams, submittedIndexBufferKnown_, submittedIndexBufferWireValue_,
                  semanticRecorderState_->chunkRetainedIndexBuffer, sourceOrd, recordOrd, receipt,
                  upPayloads, inlineVsFloatLimit, inlinePsFloatLimit,
                  std::span<const D9CCommandChunkWireUmaConstBank>(umaBanks.data(), umaBankCount));
            });
        if (fastHr == S_OK) {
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

  if (!inlineConstDelta) {
    const HRESULT constHr = flushPendingConsts();
    if (FAILED(constHr)) return constHr;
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
  if (fullSnapshot) {
    if (!buildSparseStateForRecord(params, false, inlineConstDelta)) return D3DERR_INVALIDCALL;
    armSemanticRecord(producer, recordType, recorderState_.peSparseHeader,
                      recorderState_.peSparseState);
    return appendRecord(
        recordType,
        baseCadenceBytes +
            dxmt9::d3d9::pe::peSemanticConstantPayloadBytes(inlineConstDelta, [&]() noexcept {
              return dxmt9::d3d9::pe::sparseStateInputConstantPayloadBytes(
                  recorderState_.peSparseState);
            }));
  }

  std::size_t constantPayloadBytes = 0u;
  const bool built = recorderLock.withCapability(
      recorderState_.recorderOwnership, recorderState_.stateBlockTransaction.capabilityEpoch(),
      [&](const auto& access) noexcept {
        if (!buildSparseStatePlanForRecord(access, params, inlineConstDelta)) {
          return false;
        }
        if (inlineConstDelta) {
          const auto* const source = semanticRecorderState_->stagedSparsePlan.source(access);
          if (!source) return false;
          constantPayloadBytes =
              dxmt9::d3d9::pe::peSemanticConstantPayloadBytes(true, [&]() noexcept {
                return dxmt9::d3d9::pe::sparseStatePlanConstantPayloadBytes(*source);
              });
        }
        return true;
      });
  if (!built) return D3DERR_INVALIDCALL;
  armSemanticSparsePlan(producer, recordType);
  return appendRecord(recordType, baseCadenceBytes + constantPayloadBytes);
}

HRESULT D3D9DeviceImpl::appendDrawPrimitiveRecord(D3DPRIMITIVETYPE type, UINT startVertex,
                                                  UINT count) {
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
