#include "pe/recorder/d3d9_pe_commit_transition.hpp"
#include "pe/recorder/d3d9_pe_recorder_transaction.hpp"
#include "pe/recorder/d3d9_pe_recorder_state.hpp"
#include "pe/state/d3d9_pe_state_shadow.hpp"
#include "pe/recorder/d3d9_pe_recorder.hpp"
#include "pe/recorder/d3d9_pe_semantic_owner.hpp"
#include "wire/d3d9_shared_ring_abi.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <span>
#include <type_traits>
#include <vector>

namespace pe = dxmt9::d3d9::pe;

namespace {

static_assert(!std::is_aggregate_v<pe::RecorderCommitPlan>);
static_assert(!std::is_aggregate_v<pe::RecorderSettlementPlan>);

int failures = 0;

void check(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

struct CommitWitness {
  pe::RecorderCommitPhase phase = pe::RecorderCommitPhase::Unsealed;
  std::vector<std::uint8_t> bytes{1u, 2u, 3u, 4u};
  std::uint32_t records = 2u;
  std::uint32_t handles = 3u;
  std::uint32_t pendingRefs = 2u;
  std::uint32_t aliasDestroys = 0u;
  std::uint32_t parentDestroys = 0u;
  std::uint32_t drainBegins = 0u;
  std::uint32_t drainCompletes = 0u;
  std::uint32_t builderResets = 0u;
  std::uint32_t warmAdvances = 0u;
  bool commandAccepted = false;

  bool apply(pe::RecorderCommitFacts facts) {
    const auto plan = pe::settleRecorderCommit(facts);
    if (!plan.valid()) return false;
    phase = plan.next();
    commandAccepted = commandAccepted || plan.commandAccepted();
    if (plan.action() == pe::RecorderCommitAction::BeginDrain) {
      ++drainBegins;
    } else if (plan.action() == pe::RecorderCommitAction::FinishDrain) {
      ++drainCompletes;
    }
    if (plan.resetBuilder()) {
      ++builderResets;
      bytes.clear();
      records = handles = pendingRefs = 0u;
    }
    if (plan.advanceWarmEpoch()) ++warmAdvances;
    return true;
  }
};

void testRetryAndAcceptedSettlement() {
  CommitWitness witness{};
  const auto retryBytes = witness.bytes;
  check(witness.apply({.phase = pe::RecorderCommitPhase::Unsealed,
                       .event = pe::RecorderCommitEvent::SealFailed}) &&
            witness.phase == pe::RecorderCommitPhase::Unsealed && witness.bytes == retryBytes,
        "seal failure preserves retry bytes");
  check(witness.apply({.phase = pe::RecorderCommitPhase::Unsealed,
                       .event = pe::RecorderCommitEvent::SealAccepted}) &&
            witness.phase == pe::RecorderCommitPhase::Sealed,
        "successful seal enters sealed phase");
  const auto sealedBytes = witness.bytes;
  check(witness.apply({.phase = pe::RecorderCommitPhase::Sealed,
                       .event = pe::RecorderCommitEvent::BridgePreEffectFailed}) &&
            witness.phase == pe::RecorderCommitPhase::Sealed && witness.bytes == sealedBytes,
        "pre-effect bridge failure preserves sealed retry bytes");
  const auto effectUnknown =
      pe::settleRecorderCommit({.phase = pe::RecorderCommitPhase::Sealed,
                                .event = pe::RecorderCommitEvent::BridgeEffectUnknown});
  check(effectUnknown.valid() && effectUnknown.poisons() &&
            effectUnknown.next() == pe::RecorderCommitPhase::Poisoned &&
            !effectUnknown.preserveRetryBytes(),
        "entered bridge failure is effect-unknown fail-stop");
  check(witness.apply({.phase = pe::RecorderCommitPhase::Sealed,
                       .event = pe::RecorderCommitEvent::BridgeAccepted}) &&
            witness.commandAccepted && witness.phase == pe::RecorderCommitPhase::Accepted,
        "bridge acceptance publishes command only");
}

void testDrainOrderingAndReset() {
  CommitWitness witness{};
  witness.apply(
      {.phase = pe::RecorderCommitPhase::Unsealed, .event = pe::RecorderCommitEvent::SealAccepted});
  witness.apply(
      {.phase = pe::RecorderCommitPhase::Sealed, .event = pe::RecorderCommitEvent::BridgeAccepted});
  check(witness.apply({.phase = pe::RecorderCommitPhase::Accepted,
                       .event = pe::RecorderCommitEvent::DrainPending}) &&
            witness.phase == pe::RecorderCommitPhase::Draining,
        "accepted bridge begins pending-reference drain");
  check(!pe::settleRecorderCommit({.phase = pe::RecorderCommitPhase::Draining,
                                   .event = pe::RecorderCommitEvent::DrainComplete,
                                   .aliasesRemain = true,
                                   .parentPending = false})
                .valid() &&
            !pe::settleRecorderCommit({.phase = pe::RecorderCommitPhase::Draining,
                                       .event = pe::RecorderCommitEvent::DrainComplete,
                                       .aliasesRemain = false,
                                       .parentPending = true})
                 .valid(),
        "drain completion requires all pending references drained");
  check(witness.apply({.phase = pe::RecorderCommitPhase::Draining,
                       .event = pe::RecorderCommitEvent::DrainComplete,
                       .aliasesRemain = false,
                       .parentPending = false}) &&
            witness.drainCompletes == 1u && witness.phase == pe::RecorderCommitPhase::Drained,
        "drain completes once all pending refs clear");
  check(witness.drainBegins == 1u, "drain begins exactly once");
  check(witness.apply({.phase = pe::RecorderCommitPhase::Drained,
                       .event = pe::RecorderCommitEvent::BuilderReset}) &&
            witness.bytes.empty() && witness.builderResets == 1u,
        "builder reset follows reference drain");
  check(witness.apply({.phase = pe::RecorderCommitPhase::Reset,
                       .event = pe::RecorderCommitEvent::WarmEpochAdvance}) &&
            witness.warmAdvances == 1u && witness.phase == pe::RecorderCommitPhase::WarmAdvanced,
        "warm epoch advances after reset");
  check(witness.apply({.phase = pe::RecorderCommitPhase::WarmAdvanced,
                       .event = pe::RecorderCommitEvent::DrainComplete}) &&
            witness.phase == pe::RecorderCommitPhase::Unsealed,
        "completed settlement returns to unsealed");
}

void testDiscardAndFailureMatrix() {
  check(peRecorderResetDisposition(false) == PeRecorderFlushDisposition::Submit &&
            peRecorderResetDisposition(true) == PeRecorderFlushDisposition::DiscardForRecovery,
        "healthy Reset submits queued work while poisoned recovery discards");
  check(planPeRecorderFlush(PeRecorderFlushDisposition::Submit, false) ==
                PeRecorderFlushAction::Submit &&
            planPeRecorderFlush(PeRecorderFlushDisposition::Submit, true) ==
                PeRecorderFlushAction::RejectPoisoned &&
            planPeRecorderFlush(PeRecorderFlushDisposition::DiscardForRecovery, true) ==
                PeRecorderFlushAction::Discard,
        "production flush seam rejects poisoned resubmission and admits recovery discard");
  constexpr std::array<pe::RecorderCommitPhase, 8> phases = {
      pe::RecorderCommitPhase::Unsealed,     pe::RecorderCommitPhase::Sealed,
      pe::RecorderCommitPhase::Accepted,     pe::RecorderCommitPhase::Draining,
      pe::RecorderCommitPhase::Drained,      pe::RecorderCommitPhase::Reset,
      pe::RecorderCommitPhase::WarmAdvanced, pe::RecorderCommitPhase::Poisoned};
  for (const auto phase : phases) {
    CommitWitness witness{};
    witness.phase = phase;
    const auto plan = pe::settleRecorderCommit(
        {.phase = phase, .event = pe::RecorderCommitEvent::ExplicitDiscard});
    check(plan.valid() && plan.action() == pe::RecorderCommitAction::DiscardAll &&
              plan.resetBuilder() && !plan.advanceWarmEpoch(),
          "explicit discard releases pins without warm epoch advance");
    witness.apply({.phase = phase, .event = pe::RecorderCommitEvent::ExplicitDiscard});
    check(witness.bytes.empty() && witness.records == 0u && witness.handles == 0u &&
              witness.pendingRefs == 0u && witness.aliasDestroys == 0u &&
              witness.parentDestroys == 0u,
          "discard clears bytes/counts/pins without ObjectDestroy");
    check(!pe::settleRecorderCommit({.phase = pe::RecorderCommitPhase::Discarded,
                                     .event = pe::RecorderCommitEvent::ExplicitDiscard})
               .valid(),
          "repeated discard is rejected");
  }
}

void testComposedSettlementPredicates() {
  constexpr std::array points{
      pe::RecorderSettlementPoint::CapacityPre, pe::RecorderSettlementPoint::Emitter,
      pe::RecorderSettlementPoint::CapacityPost, pe::RecorderSettlementPoint::Bridge};
  constexpr std::array results{pe::RecorderSettlementResult::Succeeded,
                               pe::RecorderSettlementResult::FailedPreEffect,
                               pe::RecorderSettlementResult::FailedEffectUnknown};
  std::size_t valid = 0u;
  for (const auto point : points) {
    for (const auto result : results) {
      const auto plan = pe::planRecorderSettlement({point, result});
      std::size_t matches = 0u;
      for (const auto& row : pe::kRecorderSettlementTable) {
        if (row.point == point && row.result == result) ++matches;
      }
      check(matches <= 1u && plan.valid() == (matches == 1u),
            "composed settlement table is exhaustive and unambiguous");
      valid += plan.valid() ? 1u : 0u;
      if (plan.valid()) {
        check(plan.poison() == (result == pe::RecorderSettlementResult::FailedEffectUnknown),
              "effect-unknown rows alone fail-stop");
      }
    }
  }
  check(valid == pe::kRecorderSettlementTable.size() && valid == 11u,
        "all composed production settlement rows are reachable");

  const auto pre = pe::planRecorderSettlement(
      {pe::RecorderSettlementPoint::CapacityPre, pe::RecorderSettlementResult::FailedPreEffect});
  const auto emitter = pe::planRecorderSettlement(
      {pe::RecorderSettlementPoint::Emitter, pe::RecorderSettlementResult::FailedPreEffect});
  const auto post = pe::planRecorderSettlement(
      {pe::RecorderSettlementPoint::CapacityPost, pe::RecorderSettlementResult::FailedPreEffect});
  const auto unknown = pe::planRecorderSettlement(
      {pe::RecorderSettlementPoint::Bridge, pe::RecorderSettlementResult::FailedEffectUnknown});
  const auto preUnknown =
      pe::planRecorderSettlement({pe::RecorderSettlementPoint::CapacityPre,
                                  pe::RecorderSettlementResult::FailedEffectUnknown});
  check(pre.retryable() && !pre.acceptedRecord() && emitter.rollbackEmitter() &&
            !emitter.acceptedRecord() && post.retryable() && post.acceptedRecord() &&
            unknown.poison() && !unknown.retryable() && preUnknown.poison() &&
            !preUnknown.retryable() &&
            pe::recorderFlushSettlementResult(true, false) ==
                pe::RecorderSettlementResult::Succeeded &&
            pe::recorderFlushSettlementResult(false, false) ==
                pe::RecorderSettlementResult::FailedPreEffect &&
            pe::recorderFlushSettlementResult(false, true) ==
                pe::RecorderSettlementResult::FailedEffectUnknown,
        "capacity/emitter/bridge dispositions remain distinct");

  check(pe::recorderResetAfterDrainAllowed(false, false, false) &&
            !pe::recorderResetAfterDrainAllowed(true, false, false) &&
            pe::recorderWarmAdvanceAllowed(true, true) &&
            !pe::recorderWarmAdvanceAllowed(false, true),
        "drain/reset/warm predicates enforce composed order");
}

void testCapacityPreFlushComposition() {
  CommitWitness prior{};
  const auto retry = pe::planRecorderSettlement(
      {pe::RecorderSettlementPoint::CapacityPre, pe::recorderFlushSettlementResult(false, false)});
  check(retry.valid() && retry.retryable() && !retry.acceptedRecord(),
        "capacity-pre local failure leaves proposed append unattempted");
  check(prior.apply({.phase = pe::RecorderCommitPhase::Unsealed,
                     .event = pe::RecorderCommitEvent::SealAccepted}) &&
            prior.apply({.phase = pe::RecorderCommitPhase::Sealed,
                         .event = pe::RecorderCommitEvent::BridgeAccepted}) &&
            prior.commandAccepted,
        "capacity-pre flush crosses seal and bridge acceptance");
  check(prior.apply({.phase = pe::RecorderCommitPhase::Accepted,
                     .event = pe::RecorderCommitEvent::DrainPending}) &&
            prior.apply({.phase = pe::RecorderCommitPhase::Draining,
                         .event = pe::RecorderCommitEvent::DrainComplete,
                         .aliasesRemain = false,
                         .parentPending = false}) &&
            prior.apply({.phase = pe::RecorderCommitPhase::Drained,
                         .event = pe::RecorderCommitEvent::BuilderReset}) &&
            prior.apply({.phase = pe::RecorderCommitPhase::Reset,
                         .event = pe::RecorderCommitEvent::WarmEpochAdvance}) &&
            prior.apply({.phase = pe::RecorderCommitPhase::WarmAdvanced,
                         .event = pe::RecorderCommitEvent::DrainComplete}),
        "capacity-pre flush drains pending refs, resets, then warms");
  const auto success = pe::planRecorderSettlement(
      {pe::RecorderSettlementPoint::CapacityPre, pe::recorderFlushSettlementResult(true, false)});
  const auto emit = pe::planRecorderSettlement(
      {pe::RecorderSettlementPoint::Emitter, pe::RecorderSettlementResult::Succeeded});
  check(prior.phase == pe::RecorderCommitPhase::Unsealed && success.valid() &&
            !success.acceptedRecord() && emit.valid() && emit.acceptedRecord(),
        "only the post-flush emitter accepts the proposed append");
}

void testPeChunkCommitFsmFiveState() {
  using Phase = dxmt9::d3d9::generated::PeChunkCommitPhase;
  using Event = dxmt9::d3d9::generated::PeChunkCommitEvent;
  using dxmt9::d3d9::generated::stepPeChunkCommit;

  // Idle -> Collecting -> Sealed -> Idle
  auto s = stepPeChunkCommit(Phase::Idle, Event::BeginChunk);
  check(s.valid && s.next == Phase::Collecting, "Idle + BeginChunk -> Collecting");
  s = stepPeChunkCommit(Phase::Collecting, Event::SealAccepted);
  check(s.valid && s.next == Phase::Sealed, "Collecting + SealAccepted -> Sealed");
  s = stepPeChunkCommit(Phase::Sealed, Event::BridgeAccepted);
  check(s.valid && s.next == Phase::Idle, "Sealed + BridgeAccepted -> Idle");

  // Sealed + BridgePreFailed -> Retryable + ReopenRetry -> Collecting
  s = stepPeChunkCommit(Phase::Sealed, Event::BridgePreFailed);
  check(s.valid && s.next == Phase::Retryable, "Sealed + BridgePreFailed -> Retryable");
  s = stepPeChunkCommit(Phase::Retryable, Event::ReopenRetry);
  check(s.valid && s.next == Phase::Collecting, "Retryable + ReopenRetry -> Collecting");

  // Sealed + BridgeEffectUnknown -> Poisoned
  s = stepPeChunkCommit(Phase::Sealed, Event::BridgeEffectUnknown);
  check(s.valid && s.next == Phase::Poisoned, "Sealed + BridgeEffectUnknown -> Poisoned");

  // Poisoned is absorbing for every event except Discard.
  constexpr std::array allEvents = {
      Event::BeginChunk,
      Event::EmitAccepted,
      Event::EmitRolledBackEmpty,
      Event::EmitRolledBackNonEmpty,
      Event::SealAccepted,
      Event::SealFailed,
      Event::BridgePreFailed,
      Event::ReopenRetry,
      Event::BridgeAccepted,
      Event::BridgeEffectUnknown,
      Event::Poison,
      Event::Discard,
  };
  for (const auto ev : allEvents) {
    const auto res = stepPeChunkCommit(Phase::Poisoned, ev);
    if (ev == Event::Discard) {
      check(res.valid && res.next == Phase::Idle, "Poisoned + Discard -> Idle");
    } else if (ev == Event::Poison) {
      check(res.valid && res.next == Phase::Poisoned, "Poisoned + Poison is idempotent");
    } else {
      check(!res.valid && res.next == Phase::Poisoned,
            "Poisoned rejects non-Discard/Poison event and remains Poisoned");
    }
  }
  constexpr std::array allPhases = {
      Phase::Idle, Phase::Collecting, Phase::Sealed, Phase::Retryable, Phase::Poisoned,
  };
  for (const auto ph : allPhases) {
    const auto res = stepPeChunkCommit(ph, Event::Discard);
    check(res.valid && res.next == Phase::Idle, "Discard resets every phase to Idle");
  }
}

void testDeviceHealthWordAndDerivePhase() {
  using dxmt9::d3d9::DeviceHealthSnapshot;
  using dxmt9::d3d9::kDeviceHealthFlagCoreLost;
  using dxmt9::d3d9::kDeviceHealthFlagFailStop;
  using dxmt9::d3d9::kDeviceHealthFlagStopped;
  using dxmt9::d3d9::loadDeviceHealthWord;
  using dxmt9::d3d9::packDeviceHealthWord;
  using dxmt9::d3d9::storeDeviceHealthWord;
  using dxmt9::d3d9::unpackDeviceHealthWord;
  using dxmt9::d3d9::generated::deriveDevicePhase;
  using dxmt9::d3d9::generated::DevicePhase;

  const DeviceHealthSnapshot orig{
      .epoch = 42u,
      .phase = static_cast<std::uint16_t>(DevicePhase::NotReset),
      .flags = static_cast<std::uint16_t>(kDeviceHealthFlagFailStop | kDeviceHealthFlagCoreLost),
  };
  const auto packed = packDeviceHealthWord(orig);
  const auto unpacked = unpackDeviceHealthWord(packed);
  check(unpacked.epoch == 42u && unpacked.phase == orig.phase && unpacked.flags == orig.flags &&
            unpacked.failStop() && unpacked.coreLost() && !unpacked.stopped() &&
            unpacked.failStopOrLost(),
        "DeviceHealthWord pack/unpack round-trips epoch, phase, and flags");

  D9CSharedQueueProgress sp{};
  storeDeviceHealthWord(&sp, 7u, static_cast<std::uint16_t>(DevicePhase::Lost),
                        kDeviceHealthFlagStopped);
  const auto loaded = loadDeviceHealthWord(&sp);
  check(loaded.epoch == 7u && loaded.stopped() && loaded.failStopOrLost() && sp.deviceEpoch == 7u &&
            sp.failStopOrLost == 1u,
        "storeDeviceHealthWord mirrors legacy deviceEpoch/failStopOrLost fields");
  storeDeviceHealthWord(&sp, 8u, static_cast<std::uint16_t>(DevicePhase::Active), 0u);
  const auto healthy = loadDeviceHealthWord(&sp);
  check(healthy.epoch == 8u && !healthy.failStopOrLost() && sp.deviceEpoch == 8u &&
            sp.failStopOrLost == 0u,
        "storeDeviceHealthWord clears mirrored legacy failStopOrLost when healthy");
  check(
      loadDeviceHealthWord(nullptr).epoch == 0u && !loadDeviceHealthWord(nullptr).failStopOrLost(),
      "loadDeviceHealthWord handles null cleanly");

  // Full 2^5 truth table for deriveDevicePhase.
  for (unsigned mask = 0u; mask < 32u; ++mask) {
    const bool isEx = (mask & 1u) != 0u;
    const bool notReset = (mask & 2u) != 0u;
    const bool poisoned = (mask & 4u) != 0u;
    const bool queueTerminal = (mask & 8u) != 0u;
    const bool coreLost = (mask & 16u) != 0u;
    const DevicePhase got = deriveDevicePhase(isEx, notReset, poisoned, queueTerminal, coreLost);
    DevicePhase expected = DevicePhase::Active;
    if (coreLost) {
      expected = DevicePhase::Lost;
    } else if (queueTerminal || poisoned) {
      expected = isEx ? DevicePhase::Lost : DevicePhase::NotReset;
    } else if (notReset && !isEx) {
      expected = DevicePhase::NotReset;
    }
    check(got == expected, "deriveDevicePhase matches D3D9/D3D9Ex lattice across all 32 inputs");
  }
}

void testRecorderChunkTransactionAndPendingTicket() {
  using Phase = pe::RecorderChunkTransactionPhase;
  pe::PeRecorderChunkTransaction append;
  check(!append.recordCapacityPreEvidence(true) && !append.recordCapacityPostResult(true),
        "capacity evidence rejects an idle owner");
  check(!append.seal(true) && append.phase() == Phase::Idle,
        "an untracked builder cannot synthesize a production owner at seal");
  check(append.beginRecord(17u, 64u), "transaction accepts a bounded record intent");
  check(!append.capacityPre(false) && append.retryable() && append.phase() == Phase::Retryable,
        "capacity-pre failure is retryable before emitter effects");

  pe::PeRecorderChunkTransaction emitter;
  check(emitter.beginRecord(17u, 64u) && emitter.capacityPre(true) && !emitter.emit(false) &&
            emitter.phase() == Phase::Collecting && emitter.recordCount() == 0u,
        "emitter failure rolls back only the active record intent");

  pe::PeRecorderChunkTransaction post;
  check(post.beginRecord(17u, 64u) && post.emit(true) && !post.capacityPost(false) &&
            post.retryable(),
        "capacity-post failure keeps the accepted record retryable");

  pe::PeRecorderChunkTransaction bridge;
  check(bridge.beginChunk() && bridge.seal(true) && !bridge.bridge(false) && bridge.poisoned(),
        "entered bridge failure is effect-unknown and poisons");

  pe::PeRecorderChunkTransaction acceptedTx;
  check(acceptedTx.beginChunk() && acceptedTx.seal(true) && acceptedTx.bridge(true) &&
            acceptedTx.complete() && acceptedTx.completed(),
        "bridge acceptance completes cleanly back to Idle");

  pe::PeRecorderChunkTransaction multi;
  check(
      multi.beginChunk() && multi.noteRecord(17u, 64u, {.generation = 11u}, 1u, 2u, 3u, 4u) &&
          multi.emit(true) && multi.transactionEpoch() != 0u &&
          [&multi] {
            const auto epoch = multi.transactionEpoch();
            return multi.noteRecord(18u, 72u, {.generation = 12u}, 5u, 6u, 7u, 8u) &&
                   multi.transactionEpoch() == epoch && !multi.emit(false);
          }() &&
          multi.phase() == Phase::Collecting && multi.recordCount() == 1u &&
          multi.pendingTicket().generation == 11u && multi.recordCheckpoint() == 1u &&
          multi.activeRecordCheckpoint() == 0u && multi.activeHandleCheckpoint() == 0u &&
          multi.activePayloadCheckpoint() == 0u && multi.activeRetainerCheckpoint() == 0u,
      "failed second record restores the prior transaction frontier");

  pe::PeRecorderChunkTransaction poisoned;
  check(poisoned.beginChunk() && poisoned.seal(true) && !poisoned.bridge(false) &&
            poisoned.poisoned() && !poisoned.recordCapacityPreResult(false) &&
            poisoned.poisoned() && poisoned.recordCapacityPostResult(false) && poisoned.poisoned(),
        "capacity-pre failure cannot reopen an effect-unknown owner");

  // This is deliberately a bounded transaction seam using the real production
  // PeSemanticBatchOwner rather than a D3D9DeviceImpl/COM fixture.
  pe::PeRecorderState productionState;
  pe::PeSemanticBatchOwner<16u, 16u, 4096u, 16u, 64u> owner;
  const auto pendingKey = renderStateSlotKey(7u);
  productionState.peState.transition().setRenderState(pendingKey, 1u);
  const auto pendingTicket = productionState.peState.pendingTicket();
  const D9CCommandChunkWireClear clear{.flags = 1u,
                                       .colorARGB = 0xff102030u,
                                       .z = 0.5f,
                                       .stencil = 3u,
                                       .rectCount = 0u,
                                       .rectOffset = 0u};
  pe::PeSemanticRecordInput clearInput{};
  clearInput.producer = pe::PeSemanticProducerKind::Clear;
  clearInput.recordType = D9C_COMMAND_RECORD_CLEAR;
  clearInput.sourceOrdinal = 1u;
  clearInput.recordOrdinal = 1u;
  clearInput.clear = clear;
  pe::PeSemanticEmissionFrontier frontier{};
  check(
      productionState.prepareChunkRecord(D9C_COMMAND_RECORD_CLEAR, sizeof(clear), false, 0u, 0u, 0u,
                                         0u) &&
          productionState.chunkTransaction.pendingTicket().generation == pendingTicket.generation &&
          owner.tryAppendOwnedRecord(clearInput, []() noexcept { return true; }) &&
          owner.emissionFrontier(frontier) &&
          productionState.settleSemanticEmitter(true, owner.size(), frontier.handleCount,
                                                frontier.payloadBytes, owner.retainedCount()),
      "production-type append records through the persistent owner");
  pe::PeSemanticExactFixedEmission emitted{};
  check(owner.emitExactFixed(emitted) && emitted.valid() &&
            productionState.chunkTransaction.recordSealResult(true) &&
            productionState.recordChunkSealedEvidence(
                owner.size(), frontier.handleCount, frontier.payloadBytes, owner.retainedCount()) &&
            productionState.sealedEvidenceMatchesChunk(
                owner.size(), frontier.handleCount, frontier.payloadBytes, owner.retainedCount()) &&
            productionState.chunkTransaction.recordBridgeResult(true) &&
            productionState.chunkTransaction.recordCapacityPostResult(true) &&
            productionState.chunkTransaction.complete() &&
            productionState.chunkTransaction.completed(),
        "production-type seal freezes storage before bridge settlement");
  owner.reset();
  productionState.chunkTransaction.discard();
  check(owner.size() == 0u && productionState.chunkTransaction.phase() == Phase::Idle,
        "production-type reset releases sealed storage and owner");

  PeHotStateShadow shadow{};
  const auto key = renderStateSlotKey(7u);
  shadow.transition().setRenderState(key, 1u);
  const auto stale = shadow.pendingTicket();
  shadow.transition().setRenderState(key, 2u);
  shadow.transition().setRenderState(key, 1u);
  const auto accepted = pe::settleRecorderAppend({
      .phase = pe::AppendSettlement::Prepared,
      .appendSucceeded = true,
  });
  const std::array<D9CCommandChunkWireRenderState, 1u> row{{{7u, 1u}}};
  auto staleConsumer = shadow.consume(stale);
  check(!staleConsumer.valid() && shadow.pendingRenderStatesTyped().contains(key),
        "A-to-B-to-A invalidates the old pending ticket");
  auto currentConsumer = shadow.consume(shadow.pendingTicket());
  check(currentConsumer.valid() && currentConsumer.acceptRenderStateBatch(row, accepted) &&
            shadow.pendingRenderStatesTyped().empty(),
        "the current ticket conditionally settles the pending row");

  // W0.1: Reset/ResetEx discards unsubmitted records when either the PE state-block
  // transaction is poisoned or the async command ring has entered fail-stop.
  const bool resetPoisoned = false;
  const bool resetRingFailStop = true;
  check(::peRecorderResetDisposition(resetPoisoned || resetRingFailStop) ==
            ::PeRecorderFlushDisposition::DiscardForRecovery,
        "W0.1 ring fail-stop forces Discard disposition on Reset");
  check(::peRecorderResetDisposition(false) == ::PeRecorderFlushDisposition::Submit,
        "W0.1 healthy recorder keeps Flush disposition on Reset");
}

}  // namespace

int main() {
  testRetryAndAcceptedSettlement();
  testDrainOrderingAndReset();
  testDiscardAndFailureMatrix();
  testComposedSettlementPredicates();
  testCapacityPreFlushComposition();
  testPeChunkCommitFsmFiveState();
  testDeviceHealthWordAndDerivePhase();
  testRecorderChunkTransactionAndPendingTicket();
  if (failures != 0) return 1;
  std::puts("pe commit transition/production-type seam spec: PASS");
  return 0;
}
