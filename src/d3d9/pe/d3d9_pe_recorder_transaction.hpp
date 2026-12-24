#pragma once

// @formal-binding: domain=pe lean=Dxmt9Semantics.PeRecorderSemantics tla=formal/tla/pe/PeRecorderCommit.tla

#include "d3d9_pe_state_shadow.hpp"
#include "wire/generated/d3d9_stateblock_tables.generated.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace dxmt9::d3d9::pe {

// Closed 5-state producer chunk commit FSM backed by Lean-extracted
// `dxmt9::d3d9::generated::stepPeChunkCommit`:
//   Idle | Collecting | Sealed | Retryable | Poisoned.
// Legacy dead `Capture*` and `Emitted`/`CapacityPost`/`Completed`/`RolledBack`
// phases are eliminated.
using RecorderChunkTransactionPhase = dxmt9::d3d9::generated::PeChunkCommitPhase;
using PeChunkCommitEvent = dxmt9::d3d9::generated::PeChunkCommitEvent;

class PeRecorderChunkTransaction final {
public:
  constexpr PeRecorderChunkTransaction() noexcept = default;

  constexpr bool beginChunk() noexcept {
    const auto step =
        dxmt9::d3d9::generated::stepPeChunkCommit(phase_, PeChunkCommitEvent::BeginChunk);
    if (!step.valid) return false;
    phase_ = step.next;
    ++transactionEpoch_;
    if (transactionEpoch_ == 0u) transactionEpoch_ = 1u;
    type_ = 0u;
    sizeHint_ = 0u;
    recordCount_ = 0u;
    recordCheckpoint_ = handleCheckpoint_ = payloadCheckpoint_ = 0u;
    retainerCheckpoint_ = 0u;
    pendingTicket_ = {};
    activePreviousPendingTicket_ = {};
    activeRecordCheckpoint_ = activeHandleCheckpoint_ = 0u;
    activePayloadCheckpoint_ = activeRetainerCheckpoint_ = 0u;
    activeRecord_ = false;
    capacityPreSeen_ = capacityPreSucceeded_ = false;
    capacityPostSeen_ = capacityPostSucceeded_ = false;
    retryAtSeal_ = false;
    bridgeAccepted_ = false;
    lastCompleted_ = false;
    sealedEvidenceValid_ = false;
    sealedRecordCount_ = sealedHandleCount_ = sealedPayloadBytes_ = 0u;
    sealedRetainerCount_ = 0u;
    return true;
  }

  constexpr bool beginRecord(std::uint32_t type, std::size_t sizeHint) noexcept {
    return beginChunk() && noteRecord(type, sizeHint, {}, 0u, 0u, 0u, 0u);
  }

  constexpr bool noteRecord(std::uint32_t type, std::size_t sizeHint,
                            PendingDeltaTicket pendingTicket, std::size_t recordCheckpoint,
                            std::size_t handleCheckpoint, std::size_t payloadCheckpoint,
                            std::size_t retainerCheckpoint) noexcept {
    if (phase_ != RecorderChunkTransactionPhase::Collecting) return false;
    if (activeRecord_) return false;
    if (type == 0u || sizeHint == 0u) return false;
    activePreviousPendingTicket_ = pendingTicket_;
    pendingTicket_ = pendingTicket;
    activeRecord_ = true;
    activeRecordCheckpoint_ = recordCheckpoint;
    activeHandleCheckpoint_ = handleCheckpoint;
    activePayloadCheckpoint_ = payloadCheckpoint;
    activeRetainerCheckpoint_ = retainerCheckpoint;
    if (recordCount_ == 0u) {
      type_ = type;
      sizeHint_ = sizeHint;
      recordCheckpoint_ = recordCheckpoint;
      handleCheckpoint_ = handleCheckpoint;
      payloadCheckpoint_ = payloadCheckpoint;
      retainerCheckpoint_ = retainerCheckpoint;
    }
    ++recordCount_;
    return true;
  }

  constexpr bool capacityPre(bool succeeded) noexcept {
    if (phase_ != RecorderChunkTransactionPhase::Collecting) return false;
    return recordCapacityPreResult(succeeded);
  }

  constexpr bool recordCapacityPreResult(bool succeeded) noexcept {
    return recordCapacityPreEvidence(succeeded) && succeeded;
  }

  constexpr bool recordCapacityPreEvidence(bool succeeded) noexcept {
    if (phase_ == RecorderChunkTransactionPhase::Idle ||
        phase_ == RecorderChunkTransactionPhase::Sealed) {
      return false;
    }
    capacityPreSeen_ = true;
    capacityPreSucceeded_ = succeeded;
    // Failed pre-flush moves Collecting -> Retryable without touching Poisoned.
    if (!succeeded && phase_ == RecorderChunkTransactionPhase::Collecting) {
      const auto step =
          dxmt9::d3d9::generated::stepPeChunkCommit(phase_, PeChunkCommitEvent::SealFailed);
      if (!step.valid) return false;
      phase_ = step.next;
    }
    return true;
  }

  constexpr bool seal(bool succeeded) noexcept { return recordSealResult(succeeded) && succeeded; }

  constexpr bool recordSealResult(bool succeeded) noexcept {
    if (phase_ == RecorderChunkTransactionPhase::Retryable && !retryAtSeal_) return false;
    const auto ev = succeeded ? PeChunkCommitEvent::SealAccepted : PeChunkCommitEvent::SealFailed;
    const auto step = dxmt9::d3d9::generated::stepPeChunkCommit(phase_, ev);
    if (!step.valid) return false;
    retryAtSeal_ = !succeeded;
    phase_ = step.next;
    return true;
  }

  constexpr bool recordSealedEvidence(std::size_t records, std::size_t handles,
                                      std::size_t payloadBytes,
                                      std::size_t retainedObjects) noexcept {
    if (phase_ != RecorderChunkTransactionPhase::Sealed) return false;
    sealedRecordCount_ = records;
    sealedHandleCount_ = handles;
    sealedPayloadBytes_ = payloadBytes;
    sealedRetainerCount_ = retainedObjects;
    sealedEvidenceValid_ = true;
    return true;
  }

  constexpr bool sealedEvidenceValid() const noexcept { return sealedEvidenceValid_; }
  constexpr bool sealedEvidenceMatches(std::size_t records, std::size_t handles,
                                       std::size_t payloadBytes,
                                       std::size_t retainedObjects) const noexcept {
    return sealedEvidenceValid_ && sealedRecordCount_ == records && sealedHandleCount_ == handles &&
           sealedPayloadBytes_ == payloadBytes && sealedRetainerCount_ == retainedObjects;
  }

  constexpr bool emit(bool recordAccepted) noexcept {
    return recordEmitResult(recordAccepted) && recordAccepted;
  }

  constexpr bool recordEmitResult(bool recordAccepted) noexcept {
    const auto ev = recordAccepted ? PeChunkCommitEvent::EmitAccepted
                                   : (recordCount_ <= 1u
                                          ? PeChunkCommitEvent::EmitRolledBackEmpty
                                          : PeChunkCommitEvent::EmitRolledBackNonEmpty);
    const auto step = dxmt9::d3d9::generated::stepPeChunkCommit(phase_, ev);
    if (!step.valid) return false;
    phase_ = step.next;
    if (!recordAccepted) {
      if (activeRecord_) {
        activeRecord_ = false;
        if (recordCount_ != 0u) --recordCount_;
        pendingTicket_ = activePreviousPendingTicket_;
        activeRecordCheckpoint_ = activeHandleCheckpoint_ = 0u;
        activePayloadCheckpoint_ = activeRetainerCheckpoint_ = 0u;
        if (recordCount_ == 0u) {
          type_ = 0u;
          sizeHint_ = 0u;
          recordCheckpoint_ = handleCheckpoint_ = 0u;
          payloadCheckpoint_ = retainerCheckpoint_ = 0u;
          pendingTicket_ = {};
          activePreviousPendingTicket_ = {};
        }
      }
      return true;
    }
    activeRecord_ = false;
    return true;
  }

  constexpr bool bridge(bool commandAccepted) noexcept {
    return recordBridgeResult(commandAccepted) && commandAccepted;
  }

  constexpr bool recordBridgePreEffectFailure() noexcept {
    const auto step =
        dxmt9::d3d9::generated::stepPeChunkCommit(phase_, PeChunkCommitEvent::BridgePreFailed);
    if (!step.valid) return false;
    retryAtSeal_ = true;
    phase_ = step.next;
    return true;
  }

  constexpr bool reopenBridgePreEffectRetry() noexcept {
    if (!retryAtSeal_) return false;
    const auto step =
        dxmt9::d3d9::generated::stepPeChunkCommit(phase_, PeChunkCommitEvent::ReopenRetry);
    if (!step.valid) return false;
    phase_ = step.next;
    return true;
  }

  constexpr bool recordBridgeResult(bool commandAccepted) noexcept {
    const auto ev = commandAccepted ? PeChunkCommitEvent::BridgeAccepted
                                    : PeChunkCommitEvent::BridgeEffectUnknown;
    const auto step = dxmt9::d3d9::generated::stepPeChunkCommit(phase_, ev);
    if (!step.valid) return false;
    phase_ = step.next;
    bridgeAccepted_ = commandAccepted;
    return true;
  }

  constexpr bool poison() noexcept {
    const auto step =
        dxmt9::d3d9::generated::stepPeChunkCommit(phase_, PeChunkCommitEvent::Poison);
    if (!step.valid) return false;
    phase_ = step.next;
    bridgeAccepted_ = false;
    return true;
  }

  constexpr bool capacityPost(bool succeeded) noexcept {
    if (phase_ == RecorderChunkTransactionPhase::Sealed) return false;
    if (phase_ == RecorderChunkTransactionPhase::Idle && !bridgeAccepted_) return false;
    return recordCapacityPostResult(succeeded) && succeeded;
  }

  constexpr bool recordCapacityPostResult(bool succeeded) noexcept {
    if (phase_ == RecorderChunkTransactionPhase::Sealed) return false;
    if (phase_ == RecorderChunkTransactionPhase::Idle && !bridgeAccepted_) return false;
    capacityPostSeen_ = true;
    capacityPostSucceeded_ = succeeded;
    if (phase_ == RecorderChunkTransactionPhase::Collecting && !succeeded) {
      const auto step =
          dxmt9::d3d9::generated::stepPeChunkCommit(phase_, PeChunkCommitEvent::SealFailed);
      if (!step.valid) return false;
      phase_ = step.next;
    }
    return true;
  }

  constexpr bool complete() noexcept {
    if (phase_ == RecorderChunkTransactionPhase::Collecting) {
      // Standalone emit-only path settles back to Idle via Discard.
      const auto step =
          dxmt9::d3d9::generated::stepPeChunkCommit(phase_, PeChunkCommitEvent::Discard);
      if (!step.valid) return false;
      phase_ = step.next;
      lastCompleted_ = true;
      return true;
    }
    if (phase_ == RecorderChunkTransactionPhase::Idle && bridgeAccepted_) {
      bridgeAccepted_ = false;
      lastCompleted_ = true;
      return true;
    }
    return false;
  }

  constexpr RecorderChunkTransactionPhase phase() const noexcept { return phase_; }
  constexpr std::uint32_t type() const noexcept { return type_; }
  constexpr std::size_t sizeHint() const noexcept { return sizeHint_; }
  constexpr std::size_t recordCount() const noexcept { return recordCount_; }
  constexpr std::uint64_t transactionEpoch() const noexcept { return transactionEpoch_; }
  constexpr std::size_t recordCheckpoint() const noexcept { return recordCheckpoint_; }
  constexpr std::size_t handleCheckpoint() const noexcept { return handleCheckpoint_; }
  constexpr std::size_t payloadCheckpoint() const noexcept { return payloadCheckpoint_; }
  constexpr std::size_t retainerCheckpoint() const noexcept { return retainerCheckpoint_; }
  constexpr std::size_t activeRecordCheckpoint() const noexcept { return activeRecordCheckpoint_; }
  constexpr std::size_t activeHandleCheckpoint() const noexcept { return activeHandleCheckpoint_; }
  constexpr std::size_t activePayloadCheckpoint() const noexcept {
    return activePayloadCheckpoint_;
  }
  constexpr std::size_t activeRetainerCheckpoint() const noexcept {
    return activeRetainerCheckpoint_;
  }
  constexpr bool activeRecord() const noexcept { return activeRecord_; }
  constexpr PendingDeltaTicket pendingTicket() const noexcept { return pendingTicket_; }
  constexpr bool capacityPreSeen() const noexcept { return capacityPreSeen_; }
  constexpr bool capacityPreSucceeded() const noexcept { return capacityPreSucceeded_; }
  constexpr bool capacityPostSeen() const noexcept { return capacityPostSeen_; }
  constexpr bool capacityPostSucceeded() const noexcept { return capacityPostSucceeded_; }
  constexpr bool retryable() const noexcept {
    return phase_ == RecorderChunkTransactionPhase::Retryable;
  }
  constexpr bool retryAtSeal() const noexcept { return retryAtSeal_; }
  constexpr bool poisoned() const noexcept {
    return phase_ == RecorderChunkTransactionPhase::Poisoned;
  }
  constexpr bool bridgeAccepted() const noexcept { return bridgeAccepted_; }
  constexpr bool completed() const noexcept {
    return phase_ == RecorderChunkTransactionPhase::Idle && lastCompleted_;
  }

  // Only a successful reset or explicit device discard may clear this owner.
  constexpr void discard() noexcept {
    const auto step =
        dxmt9::d3d9::generated::stepPeChunkCommit(phase_, PeChunkCommitEvent::Discard);
    phase_ = step.next;
    type_ = 0u;
    sizeHint_ = 0u;
    recordCount_ = 0u;
    recordCheckpoint_ = handleCheckpoint_ = payloadCheckpoint_ = 0u;
    retainerCheckpoint_ = 0u;
    pendingTicket_ = {};
    activePreviousPendingTicket_ = {};
    activeRecordCheckpoint_ = activeHandleCheckpoint_ = 0u;
    activePayloadCheckpoint_ = activeRetainerCheckpoint_ = 0u;
    capacityPreSeen_ = capacityPreSucceeded_ = false;
    capacityPostSeen_ = capacityPostSucceeded_ = false;
    retryAtSeal_ = false;
    bridgeAccepted_ = false;
    lastCompleted_ = false;
    activeRecord_ = false;
    sealedEvidenceValid_ = false;
    sealedRecordCount_ = sealedHandleCount_ = sealedPayloadBytes_ = 0u;
    sealedRetainerCount_ = 0u;
  }

private:
  RecorderChunkTransactionPhase phase_ = RecorderChunkTransactionPhase::Idle;
  bool capacityPreSeen_ = false, capacityPreSucceeded_ = false;
  bool capacityPostSeen_ = false, capacityPostSucceeded_ = false;
  bool activeRecord_ = false;
  bool retryAtSeal_ = false;
  bool bridgeAccepted_ = false;
  bool lastCompleted_ = false;
  std::uint32_t type_ = 0u;
  std::size_t sizeHint_ = 0u, recordCount_ = 0u;
  std::size_t recordCheckpoint_ = 0u, handleCheckpoint_ = 0u;
  std::size_t payloadCheckpoint_ = 0u, retainerCheckpoint_ = 0u;
  std::size_t activeRecordCheckpoint_ = 0u, activeHandleCheckpoint_ = 0u;
  std::size_t activePayloadCheckpoint_ = 0u, activeRetainerCheckpoint_ = 0u;
  PendingDeltaTicket pendingTicket_{};
  PendingDeltaTicket activePreviousPendingTicket_{};
  std::uint64_t transactionEpoch_ = 0u;
  bool sealedEvidenceValid_ = false;
  std::size_t sealedRecordCount_ = 0u, sealedHandleCount_ = 0u;
  std::size_t sealedPayloadBytes_ = 0u, sealedRetainerCount_ = 0u;
};

using PeChunkCommitFsm = PeRecorderChunkTransaction;

static_assert(std::is_trivially_destructible_v<PeRecorderChunkTransaction>);
static_assert(std::is_trivially_copyable_v<PeRecorderChunkTransaction>);

}  // namespace dxmt9::d3d9::pe
