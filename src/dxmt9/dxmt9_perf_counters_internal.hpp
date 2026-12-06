#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dxmt9::perf::detail {

// 256-sample sliding ring of nanosecond samples used to compute P50/P95/P99
// in the shutdown report. Lock-free: writers race only on `head_` (atomic
// fetch_add, relaxed) and on the slot store (relaxed). Two threads racing for
// the same slot may overwrite each other's sample, but at the per-draw rate
// the steady-state percentile estimate is unaffected. Reading is one-shot at
// process exit, so a coarse snapshot via relaxed loads is acceptable.
//
// Capacity 256 keeps the per-counter footprint small (~2 KiB of atomics) and
// pushes P99 rank from 63/64 to 253/256, where a single late outlier no longer
// shifts the published percentile by a full bucket. Sort cost at shutdown is
// O(N log N) on N=256 — irrelevant against the rest of the report.
class PercentileRing {
 public:
  static constexpr std::size_t kCapacity = 256;

  void record(std::uint64_t nanoseconds) {
    const auto slot =
        head_.fetch_add(1, std::memory_order_relaxed) % kCapacity;
    samples_[slot].store(nanoseconds, std::memory_order_relaxed);
    auto current = count_.load(std::memory_order_relaxed);
    while (current < kCapacity &&
           !count_.compare_exchange_weak(current, current + 1,
                                         std::memory_order_relaxed)) {
    }
  }

  std::vector<std::uint64_t> snapshot() const {
    const auto size = std::min<std::size_t>(
        count_.load(std::memory_order_relaxed), kCapacity);
    std::vector<std::uint64_t> out;
    out.reserve(size);
    for (std::size_t i = 0; i < size; ++i) {
      out.push_back(samples_[i].load(std::memory_order_relaxed));
    }
    std::sort(out.begin(), out.end());
    return out;
  }

  // p in [0.0, 1.0]. Returns 0 when the ring is empty. Uses nearest-rank
  // (ceil) over the sorted snapshot, stable for the kCapacity range used here
  // and matching what runbook scripts expect.
  struct Observation { std::uint64_t value, samples; };
  Observation observePercentile(double p) const {
    const auto sorted = snapshot();
    if (sorted.empty()) {
      return {0, 0};
    }
    if (p <= 0.0) {
      return {sorted.front(), sorted.size()};
    }
    if (p >= 1.0) {
      return {sorted.back(), sorted.size()};
    }
    auto rank = static_cast<std::size_t>(p * static_cast<double>(sorted.size()));
    if (rank >= sorted.size()) {
      rank = sorted.size() - 1;
    }
    return {sorted[rank], sorted.size()};
  }

  std::uint64_t percentile(double p) const { return observePercentile(p).value; }

 private:
  std::array<std::atomic<std::uint64_t>, kCapacity> samples_{};
  std::atomic<std::uint32_t> head_{0};
  std::atomic<std::uint32_t> count_{0};
};

struct Counters {
  // R-BACK-2.10 / 2.27 admit + ring heap fallback gauges.
  std::atomic<std::uint64_t> chunkAdmit{0};
  std::atomic<std::uint64_t> chunkReject{0};
  // Canonical command-chunk counters. The emitted suffixless keys are the
  // promoted telemetry schema.
  std::atomic<std::uint64_t> commandChunkChunks{0};
  std::atomic<std::uint64_t> commandChunkRecords{0};
  std::atomic<std::uint64_t> commandChunkBytes{0};
  std::atomic<std::uint64_t> commandChunkRejects{0};
  std::atomic<std::uint64_t> commandChunkRegistryResolutions{0};
  std::array<std::atomic<std::uint64_t>,
             static_cast<std::size_t>(DirectChunkSlotReplayDisposition::Count)>
      directChunkSlotReplayRaws{};
  std::array<std::atomic<std::uint64_t>,
             static_cast<std::size_t>(DirectChunkSlotReplayDisposition::Count)>
      directChunkSlotReplayRecords{};
  std::array<std::atomic<std::uint64_t>,
             static_cast<std::size_t>(DirectChunkSlotReplayDisposition::Count)>
      directChunkSlotReplayWireBytes{};
  std::array<std::atomic<std::uint64_t>,
             static_cast<std::size_t>(DirectChunkSlotReplayOutcome::Count)>
      directChunkSlotReplayOutcomes{};
  std::atomic<std::uint64_t> directChunkSlotReplayCheapRejected{0};
  std::atomic<std::uint64_t> directChunkSlotReplayPostMaterializationFallback{
      0};
  // Populated-slot continuation admission is intentionally narrower than the
  // ordinary direct lane. These counters distinguish a proof failure from a
  // structural exclusion and make the carrier-free claim auditable.
  std::atomic<std::uint64_t> directChunkSlotContinuationAttempted{0};
  std::atomic<std::uint64_t> directChunkSlotContinuationAdmitted{0};
  std::atomic<std::uint64_t> directChunkSlotContinuationCapacityRejected{0};
  std::atomic<std::uint64_t> directChunkSlotContinuationStructuralRejected{0};
  std::atomic<std::uint64_t> directChunkSlotContinuationIdentityRejected{0};
  std::atomic<std::uint64_t> directChunkSlotContinuationCommitted{0};
  std::atomic<std::uint64_t> directChunkSlotContinuationPopulatedFallback{0};
  // Lease-span routing (R-BACK-2.102). Count-only; every row is written only
  // while perf counters are enabled.
  std::atomic<std::uint64_t> directChunkSlotContinuationCapacityRotated{0};
  std::atomic<std::uint64_t> directChunkSlotSlotProvisioned{0};
  std::atomic<std::uint64_t> directChunkSlotSlotProvisionFailed{0};
  std::atomic<std::uint64_t> directChunkSlotSlotProvisionSkippedNonEmpty{0};
  // R-BACK-2.105 retained-capacity reuse. `reused` is an empty-slot arm that
  // allocated nothing and settled no aggregate lease; `reuse_rejected` is the
  // predicate-vs-restore drift guard and must stay zero.
  std::atomic<std::uint64_t> directChunkSlotSlotProvisionReused{0};
  std::atomic<std::uint64_t> directChunkSlotSlotProvisionReuseRejected{0};
  std::atomic<std::uint64_t> directChunkSlotSlotProvisionSourceExceedsBudget{0};
  std::atomic<std::uint64_t> directSlotCapacityLeaseDenials{0};
  std::atomic<std::uint64_t> directSlotExactFallbackReused{0};
  std::atomic<std::uint64_t> directSlotExactFallbackReplaced{0};
  std::atomic<std::uint64_t> directSlotExactFallbackRejected{0};
  std::atomic<std::uint64_t> directSlotCapacityLeaseRollbacks{0};
  std::atomic<std::uint64_t> directSlotCapacityLeaseGenerationAdvances{0};
  std::atomic<std::uint64_t> directSlotCapacityLeaseRetainedBytes{0};
  std::atomic<std::uint64_t> directSlotCapacityLeaseRetainedPeakBytes{0};
  std::atomic<std::uint64_t> directSlotCapacityLeaseStagedBytes{0};
  std::atomic<std::uint64_t> directSlotCapacityLeaseStagedPeakBytes{0};
  std::atomic<std::uint64_t> replaySpanLeases{0};
  std::atomic<std::uint64_t> replaySpanLeaseDraws{0};
  std::atomic<std::uint64_t> replaySpanLeaseCommands{0};
  std::atomic<std::uint64_t> replaySpanIslands{0};
  std::atomic<std::uint64_t> replaySpanCoordinators{0};
  std::atomic<std::uint64_t> replaySpanOrderedControlCuts{0};
  std::atomic<std::uint64_t> replaySpanCompatibilityCuts{0};
  std::atomic<std::uint64_t> replaySpanOrdinaryFallbackDraws{0};
  std::atomic<std::uint64_t> replaySpanSoaGrowthAfterReserve{0};
  std::atomic<std::uint64_t> replaySpanStateProjections{0};
  std::atomic<std::uint64_t> replaySpanSameRawAdmitted{0};
  std::atomic<std::uint64_t> replaySpanSameRawRejected{0};
  std::atomic<std::uint64_t> replaySpanPlanRejected{0};
  std::atomic<std::uint64_t> replaySpanSeparatorFailStops{0};
  // Heavy opt-in planReplayEmission / RecordCapacityDelta attribution. These
  // are published once per raw source from a producer-local aggregate.
  std::atomic<std::uint64_t> replayEmissionPlanCalls{0};
  std::atomic<std::uint64_t> replayEmissionPlanWorkCalls{0};
  std::atomic<std::uint64_t> replayEmissionPlanChildTimingCalls{0};
  std::atomic<std::uint64_t> replayEmissionPlanRecords{0};
  std::atomic<std::uint64_t> replayEmissionPlanTotalNs{0};
  std::atomic<std::uint64_t> replayEmissionPlanComputeCalls{0};
  std::atomic<std::uint64_t> replayEmissionPlanComputeNs{0};
  std::atomic<std::uint64_t> replayEmissionPlanApplyCalls{0};
  std::atomic<std::uint64_t> replayEmissionPlanApplyNs{0};
  std::atomic<std::uint64_t> replayEmissionPlanApplyFailures{0};
  std::atomic<std::uint64_t> replayEmissionPlanCapacityDimensionCheckVisits{0};
  std::atomic<std::uint64_t> replayEmissionPlanCapacityDimensionAddVisits{0};
  std::atomic<std::uint64_t> replayEmissionPlanCapacityDimensionNonzeroVisits{0};
  std::atomic<std::uint64_t> compatDrawBatchesPublished{0};
  std::atomic<std::uint64_t> compatDrawBatchDraws{0};
  std::atomic<std::uint64_t> compatDrawBatchMultiDrawBatches{0};
  std::atomic<std::uint64_t> compatDrawBatchMaxDraws{0};
  std::atomic<std::uint64_t> compatDrawBatchStarts{0};
  std::atomic<std::uint64_t> compatDrawBatchExtends{0};
  std::atomic<std::uint64_t> compatDrawBatchUnbatchedDraws{0};
  std::atomic<std::uint64_t> compatDrawBatchCutIdentity{0};
  std::atomic<std::uint64_t> compatDrawBatchCutCapacity{0};
  std::atomic<std::uint64_t> compatDrawBatchCutUnbatchable{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackCount{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackBytes{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackCountArgbuf{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackCountLambda{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackCountStaging{0};
  std::atomic<std::uint64_t> ringArenaHeapFallbackCountCopyTemp{0};
  std::atomic<std::uint64_t> submitDraw{0};
  std::atomic<std::uint64_t> submitClear{0};
  std::atomic<std::uint64_t> submitStretch{0};
  std::atomic<std::uint64_t> stretchBlitCopy{0};
  std::atomic<std::uint64_t> stretchRenderPass{0};
  std::atomic<std::uint64_t> stretchFullscreen{0};
  std::atomic<std::uint64_t> submitPresent{0};
  std::atomic<std::uint64_t> submitFlush{0};
  std::atomic<std::uint64_t> submitPresentCpuNs{0};
  std::atomic<std::uint64_t> submitPresentCpuMaxNs{0};
  std::atomic<std::uint64_t> submitPresentAcquireCpuNs{0};
  std::atomic<std::uint64_t> submitPresentAcquireCpuMaxNs{0};
  std::atomic<std::uint64_t> submitPresentCommitCpuNs{0};
  std::atomic<std::uint64_t> submitPresentCommitCpuMaxNs{0};
  std::atomic<std::uint64_t> submitPresentBoundaryCpuNs{0};
  std::atomic<std::uint64_t> submitPresentBoundaryCpuMaxNs{0};
  std::atomic<std::uint64_t> prepareSlotForPublishCpuNs{0};
  std::atomic<std::uint64_t> prepareSlotForPublishCpuMaxNs{0};
  std::atomic<std::uint64_t> prepareSlotResourceMarkCpuNs{0};
  std::atomic<std::uint64_t> prepareSlotResourceMarkCpuMaxNs{0};
  std::atomic<std::uint64_t> chunkPublishReasonUnknown{0};
  std::atomic<std::uint64_t> chunkPublishReasonDrawLimit{0};
  std::atomic<std::uint64_t> chunkPublishReasonPayloadLimit{0};
  std::atomic<std::uint64_t> chunkPublishReasonPresent{0};
  std::atomic<std::uint64_t> chunkPublishReasonPresentAcquire{0};
  std::atomic<std::uint64_t> chunkPublishReasonFlush{0};
  std::atomic<std::uint64_t> chunkPublishReasonStretchSplit{0};
  std::atomic<std::uint64_t> chunkPublishReasonMapWait{0};
  std::atomic<std::uint64_t> chunkPublishReasonPresentSplitBefore{0};
  std::atomic<std::uint64_t> chunkPublishReasonSemanticBoundary{0};
  std::atomic<std::uint64_t> chunkPublishReasonDirectCapacityRotation{0};
  std::atomic<std::uint64_t> chunkPublishReasonEarlyPrefix{0};
  std::atomic<std::uint64_t> chunkPublishReasonQueryEnd{0};
  std::atomic<std::uint64_t> chunkPublishReasonQueryPoll{0};
  std::atomic<std::uint64_t> chunkPublishCommandsUnknown{0};
  std::atomic<std::uint64_t> chunkPublishCommandsDrawLimit{0};
  std::atomic<std::uint64_t> chunkPublishCommandsPayloadLimit{0};
  std::atomic<std::uint64_t> chunkPublishCommandsPresent{0};
  std::atomic<std::uint64_t> chunkPublishCommandsPresentAcquire{0};
  std::atomic<std::uint64_t> chunkPublishCommandsFlush{0};
  std::atomic<std::uint64_t> chunkPublishCommandsStretchSplit{0};
  std::atomic<std::uint64_t> chunkPublishCommandsMapWait{0};
  std::atomic<std::uint64_t> chunkPublishCommandsPresentSplitBefore{0};
  std::atomic<std::uint64_t> chunkPublishCommandsSemanticBoundary{0};
  std::atomic<std::uint64_t> chunkPublishCommandsDirectCapacityRotation{0};
  std::atomic<std::uint64_t> chunkPublishCommandsEarlyPrefix{0};
  std::atomic<std::uint64_t> chunkPublishCommandsQueryEnd{0};
  std::atomic<std::uint64_t> chunkPublishCommandsQueryPoll{0};
  // Tape-gated CPU-ready session join lane (DXMT9_CPU_READY_TAPE):
  std::atomic<std::uint64_t> parallelPassWorkerBatches{0};
  std::atomic<std::uint64_t> parallelPassWorkerTasks{0};
  std::atomic<std::uint64_t> parallelPassWorkerActive{0};
  std::atomic<std::uint64_t> parallelPassWorkerActivePeak{0};
  std::atomic<std::uint64_t> parallelPassWorkerCpuNs{0};
  std::atomic<std::uint64_t> parallelPassWorkerWallNs{0};
  // Heavy opt-in per-child phase split (`DXMT9_PERF_PARALLEL_CHILD_SPLIT`),
  // sized to calibrate the Q16.16 per-child setup term in
  // `buildParallelPassCandidateCost`. Setup covers Metal encoder obtain plus
  // binding/state prologue up to the first draw issue; body covers the draw
  // loop; end covers the child's `endEncoding()`. Sample counters are kept
  // per phase so ms/child is directly computable even if a phase is skipped
  // by an early return.
  std::atomic<std::uint64_t> parallelChildSetupCpuNs{0};
  std::atomic<std::uint64_t> parallelChildSetupSamples{0};
  std::atomic<std::uint64_t> parallelChildBodyCpuNs{0};
  std::atomic<std::uint64_t> parallelChildBodySamples{0};
  std::atomic<std::uint64_t> parallelChildEndCpuNs{0};
  std::atomic<std::uint64_t> parallelChildEndSamples{0};
  // Typed breakdown of adapter-considered candidates whose certificate was
  // valid but the proof-core selector still rejected them
  // (`decision.certificateValid() && !decision.selected()`), keyed by
  // `ParallelPassCandidateSelectionFailure`. `None` never appears here: it
  // means the candidate was selected. Their sum equals
  // `parallelPassAdapterCertificateValid - parallelPassAdapterSelected`.
  std::atomic<std::uint64_t> cpuReadySessionPendingStarted{0};
  std::atomic<std::uint64_t> cpuReadyEarlyPrefixCandidates{0};
  std::atomic<std::uint64_t> cpuReadyEarlyPrefixPublished{0};
  std::atomic<std::uint64_t> cpuReadyEarlyPrefixFallbackAlreadyPublished{0};
  std::atomic<std::uint64_t> cpuReadyEarlyPrefixFallbackNoTailCredit{0};
  std::atomic<std::uint64_t> cpuReadyEarlyPrefixFallbackOrderedControl{0};
  std::atomic<std::uint64_t> cpuReadyEarlyPrefixFallbackIneligible{0};
  std::atomic<std::uint64_t> cpuReadyEarlyPrefixFallbackCapacity{0};
  std::atomic<std::uint64_t> cpuReadyEarlyPrefixTailReserved{0};
  std::atomic<std::uint64_t> cpuReadyEarlyPrefixSessionParked{0};
  std::atomic<std::uint64_t> cpuReadyEarlyPrefixSessionJoined{0};
  std::atomic<std::uint64_t> cpuReadyEarlyPrefixSessionJoinFailedPreEffect{0};
  std::atomic<std::uint64_t> cpuReadySessionHeadAppended{0};
  std::atomic<std::uint64_t> cpuReadySessionArenaHeadAppended{0};
  std::atomic<std::uint64_t> cpuReadySessionTailSubmitted{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadAttempts{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadFreshAttempts{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadActiveRenderAttempts{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadHeld{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadFreshHeld{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadActiveRenderHeld{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadLive{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadPeak{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadSuccessorReady{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadFreshSuccessorReady{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadActiveRenderSuccessorReady{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadFallbackRelease{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadFallbackProducerWait{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadFallbackInitializer{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadFallbackStop{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadFallbackWriterGone{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadFallbackPressure{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadRestoreFailure{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadWaitNs{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadRejectBorrowShape{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadRejectPayloadInvalid{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadRejectTerminalSuffixOwned{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadRejectPresent{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadRejectSourceCompatibility{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadRejectAdmission{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadRejectCapacitySnapshot{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadRejectWritingSuccessorMissing{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadRejectWritingSuccessorInvalid{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadRejectReservationRace{0};
  std::atomic<std::uint64_t> cpuReadyNextSourceIntentArmed{0};
  std::atomic<std::uint64_t> cpuReadyNextSourceIntentCanceled{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadIntentSelected{0};
  std::atomic<std::uint64_t> cpuReadyRetainedHeadIntentSuccessorReady{0};
  std::atomic<std::uint64_t> cpuReadyTerminalSuffixFreshPrefixes{0};
  std::atomic<std::uint64_t> cpuReadyTerminalSuffixActiveRenderPrefixes{0};
  std::atomic<std::uint64_t> cpuReadyTerminalSuffixFreshJoined{0};
  std::atomic<std::uint64_t> cpuReadyTerminalSuffixActiveRenderJoined{0};
  std::atomic<std::uint64_t> cpuReadyTerminalSuffixFreshNaturalDrains{0};
  std::atomic<std::uint64_t> cpuReadyTerminalSuffixActiveRenderNaturalDrains{0};
  std::atomic<std::uint64_t> completionSpanShadowBuilt{0};
  std::atomic<std::uint64_t> completionSpanShadowValidated{0};
  std::atomic<std::uint64_t> completionSpanShadowMismatch{0};
  std::atomic<std::uint64_t> completionSpanShadowSourceCount{0};
  std::atomic<std::uint64_t> postEncodeRetireAttempts{0};
  std::atomic<std::uint64_t> postEncodeRetireSuccess{0};
  std::atomic<std::uint64_t> postEncodeRetireSuccessArena{0};
  std::atomic<std::uint64_t> postEncodeRetireSuccessLegacy{0};
  std::atomic<std::uint64_t> postEncodeRetireIneligibleNone{0};
  std::atomic<std::uint64_t> postEncodeRetireIneligiblePendingClear{0};
  std::atomic<std::uint64_t> postEncodeRetireIneligiblePresent{0};
  std::atomic<std::uint64_t> postEncodeRetireIneligibleReadback{0};
  std::atomic<std::uint64_t> postEncodeRetireIneligibleUpdateSurface{0};
  std::atomic<std::uint64_t> postEncodeRetireIneligibleOrderedControl{0};
  std::atomic<std::uint64_t> postEncodeRetireIneligiblePayloadBorrow{0};
  std::atomic<std::uint64_t> postEncodeRetireIneligibleNotOldest{0};
  std::atomic<std::uint64_t> postEncodeRetireIneligibleReceiptCapacity{0};
  std::atomic<std::uint64_t> postEncodeRetireIneligibleInvalid{0};
  std::atomic<std::uint64_t> postEncodeReceiptFailureInvalid{0};
  std::atomic<std::uint64_t> postEncodeReceiptFailureDuplicate{0};
  std::atomic<std::uint64_t> postEncodeReceiptFailureCapacity{0};
  std::atomic<std::uint64_t> postEncodeReceiptFailureStale{0};
  std::atomic<std::uint64_t> postEncodeReceiptFailureWrongState{0};
  std::atomic<std::uint64_t> postEncodeReceiptFailureOther{0};
  std::atomic<std::uint64_t> postEncodeReceiptDepth{0};
  std::atomic<std::uint64_t> postEncodeReceiptPeak{0};
  std::atomic<std::uint64_t> postEncodeResidencySourcesReleased{0};
  std::atomic<std::uint64_t> postEncodeResidencyPagesReleased{0};
  std::atomic<std::uint64_t> postEncodeResidencyBytesReleased{0};
  std::atomic<std::uint64_t> postEncodeWorkCapCloses{0};
  std::atomic<std::uint64_t> gpuOutstandingCompletionSources{0};
  std::atomic<std::uint64_t> gpuOutstandingCompletionSourcesPeak{0};
  std::atomic<std::uint64_t> cpuReadySessionReleasedProducerWait{0};
  std::atomic<std::uint64_t> cpuReadySessionReleasedNonAppendable{0};
  std::atomic<std::uint64_t> cpuReadySessionReleasedInitializerWait{0};
  std::atomic<std::uint64_t> cpuReadySessionReleasedDrain{0};
  std::atomic<std::uint64_t> cpuReadySessionReleasedFailPath{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseCurrent{0};
  std::atomic<std::uint64_t> cpuReadySessionLeasePeak{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseAcquisitions{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseDenials{0};
  std::atomic<std::uint64_t> cpuReadyFirstLeaseWaitEnter{0};
  std::atomic<std::uint64_t> cpuReadyFirstLeaseWaitCurrent{0};
  std::atomic<std::uint64_t> cpuReadyFirstLeaseWaitNoAdmissionPressure{0};
  std::atomic<std::uint64_t> cpuReadyFirstLeaseWaitCreditExhausted{0};
  std::atomic<std::uint64_t> cpuReadyFirstLeaseCreditRearmed{0};
  std::atomic<std::uint64_t> cpuReadyFirstLeaseObservedGeneration{0};
  std::atomic<std::uint64_t> cpuReadyFirstLeaseCurrentGeneration{0};
  std::atomic<std::uint64_t> cpuReadyFirstLeaseHeadSeq{0};
  std::atomic<std::uint64_t> cpuReadyFirstLeaseHeadSourceOrdinal{0};
  std::atomic<std::uint64_t> cpuReadyArenaAdmissionWaitEnter{0};
  std::atomic<std::uint64_t> cpuReadyArenaAdmissionWaitCurrent{0};
  std::atomic<std::uint64_t> cpuReadyArenaAdmissionExitRetry{0};
  std::atomic<std::uint64_t> cpuReadyArenaAdmissionExitStop{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseReservedSources{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseReservedPages{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseReservedBytes{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseReservedDraws{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseUsedSources{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseUsedPages{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseUsedBytes{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseUsedDraws{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseSlackSources{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseSlackPages{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseSlackBytes{0};
  std::atomic<std::uint64_t> cpuReadySessionLeaseSlackDraws{0};
  std::atomic<std::uint64_t> cpuReadySessionSuccessorHeadroomMinPages{0};
  std::atomic<std::uint64_t> cpuReadySessionCapSources{0};
  std::atomic<std::uint64_t> cpuReadySessionCapPages{0};
  std::atomic<std::uint64_t> cpuReadySessionCapBytes{0};
  std::atomic<std::uint64_t> cpuReadySessionCapDraws{0};
  std::atomic<std::uint64_t> cpuReadySessionCapCommandBuffers{0};
  std::atomic<std::uint64_t> cpuReadySessionCapRequirementSourcesOnly{0};
  std::atomic<std::uint64_t> cpuReadySessionCapRequirementPagesOnly{0};
  std::atomic<std::uint64_t> cpuReadySessionCapRequirementSourcesAndPages{0};
  std::atomic<std::uint64_t> cpuReadySessionCapPredecessorSourcesPeak{0};
  std::atomic<std::uint64_t> cpuReadySessionCapPredecessorPagesPeak{0};
  std::atomic<std::uint64_t> cpuReadySessionCapCandidatePayloadPagesPeak{0};
  std::atomic<std::uint64_t> cpuReadySessionCapCandidateWrapPaddingPagesPeak{0};
  std::atomic<std::uint64_t> cpuReadySessionCapCandidateRequiredPagesPeak{0};
  std::atomic<std::uint64_t> cpuReadySessionCapRequiredTotalSourcesPeak{0};
  std::atomic<std::uint64_t> cpuReadySessionCapRequiredTotalPagesPeak{0};
  std::atomic<std::uint64_t> cpuReadySessionIsolated{0};
  std::atomic<std::uint64_t> cpuReadySessionIsolatedPresent{0};
  std::atomic<std::uint64_t> cpuReadySessionIsolatedCapacityBytes{0};
  std::atomic<std::uint64_t> cpuReadySessionIsolatedOther{0};
  std::atomic<std::uint64_t> cpuReadySessionLegacyRollback{0};
  std::atomic<std::uint64_t> cpuReadySessionInvalidDisposition{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceWindowsAttempted{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceWindowsPlanned{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceWindowSources{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceWindowCommands{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceWindowRuns{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceFallbackEligibility{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceFallbackNaturalPlan{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceFallbackInvalidPlan{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceFallbackRepeatedSource{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceFallbackResolvedSource{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceFallbackCompletionSource{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceFallbackAdmission{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceFallbackFragmentRange{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceFallbackCarrier{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourceNaturalFallbackWindowsStarted{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourceNaturalFallbackWindowsCompleted{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceNaturalFallbackSources{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePermutationFallbackWindowsStarted{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePermutationFallbackWindowsCompleted{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePermutationFallbackSources{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourceEligibilityActiveIncomplete{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceEligibilityPresent{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourceEligibilityNonConsecutiveIdentity{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceEligibilityOtherBoundary{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerInvalidInput{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerSeedRejected{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerNoActiveTargetMatch{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerNoMerge{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerNaturalAfterMerge{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerPermutationRejected{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerMovedHeadUnproved{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerPlanned{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerMergeSeed{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerMergeNonSeedOnly{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalMatchDistance1{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalMatchDistanceGt1{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalMatchDistanceMissing{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalMergeOperations{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalMergeDistanceTotal{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalMergeDistanceMax{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalCommandBefore{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalCommandAfter{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalEmptyIntervening{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalShapeAdjacent{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalShapeDependencyKept{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalShapeCommandless{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalShapeMultiMerge{0};
  std::atomic<std::uint64_t>
      cpuReadyMultiSourcePlannerSeedNaturalShapeMissing{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerSeedSecondNonDraw{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourcePlannerSeedBlockedCycle{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceFatalEncodeNull{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceFatalCarrierFold{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceCompletionSources{0};
  std::atomic<std::uint64_t> cpuReadyMultiSourceCompletionFifoFailures{0};
  std::atomic<std::uint64_t> chunkPublishSlotResidencySamples{0};
  std::atomic<std::uint64_t> chunkPublishSlotResidencyNs{0};
  std::atomic<std::uint64_t> chunkPublishSlotResidencyMaxNs{0};
  std::atomic<std::uint64_t> chunkPublishSlotResidencyPresentSamples{0};
  std::atomic<std::uint64_t> chunkPublishSlotResidencyPresentNs{0};
  std::atomic<std::uint64_t> chunkPublishSlotResidencyPresentMaxNs{0};
  std::atomic<std::uint64_t> chunkPublishSlotResidencyNonPresentSamples{0};
  std::atomic<std::uint64_t> chunkPublishSlotResidencyNonPresentNs{0};
  std::atomic<std::uint64_t> chunkPublishSlotResidencyNonPresentMaxNs{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunitySlots{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityTailSlots{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityNonTailSlots{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityCommands{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityDrawRuns{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityDrawItems{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityNonDrawCommands{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityPayloadBytes{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityResidencyNs{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityResidencyMaxNs{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityTailEmpty{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityTailDrawRun{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityTailClear{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityTailSurfaceCopy{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityTailStretchRect{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityTailReadback{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityTailColorFill{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityTailDepthResolve{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityTailPresent{0};
  std::atomic<std::uint64_t> chunkPublishPresentPrePresentOpportunityDrawOnly{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchInvocations{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchCommands{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchCandidates{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchTileCandidates{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchArgbufStage2Candidates{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchArgbufResourceArrayCandidates{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchStateCopyCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchStateCopyCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDepthLookupCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDepthLookupCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchTileSelectCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchTileSelectCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchTileBaseLookupCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchTileBaseLookupCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchTileDrawLookupCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchTileDrawLookupCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchArgbufSelectCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchArgbufSelectCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawKeyResolveCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResolveFormatCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResolveVariantKeyCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResolveShaderContextCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResolveX8AlphaCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResolveVsoutLayoutCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResolveFragmentlessCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawLookupCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawLookupCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticKeyCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticProbeCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticStoreCpuNs{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMemoHits{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMemoMisses{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMemoOverflow{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyHits{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeySameSemantic{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffArgbufSelector{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffVertexDecl{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffShader{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffRenderState{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffTextureHandles{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffTextureLod{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffTextureStage{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffSampler{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffAttachment{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffClipPlane{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffConstantUsage{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffSingleField{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffMultiField{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffTextureHandlesOnly{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffTextureHandlesWithOthers{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffHashOnly{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawSemanticMissProbeKeyDiffUnknown{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoCandidates{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoHits{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoMisses{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoOverflow{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoStores{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoValidatedHits{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoValidatedMisses{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoMismatchTextureMask{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoMismatchTextureTypes{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoMismatchX8Alpha{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoMismatchAttachment{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoMismatchSamplerLodBias{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoMismatchVsOut{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawResourceShapeMemoMismatchOther{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawProbeKeyMemoHits{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawProbeKeyMemoMisses{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawProbeKeyMemoOverflow{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawHandleAdjacentCandidates{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawHandleAdjacentHits{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawHandleSlotRepeatHits{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawHandleSlotUnique{0};
  std::atomic<std::uint64_t> encodeSlotPsoPrefetchDrawHandleSlotOverflow{0};
  std::atomic<std::uint64_t> submitDrawRunBindingSnapshotCpuNs{0};
  std::atomic<std::uint64_t> submitDrawRunBindingSnapshotCpuMaxNs{0};
  std::atomic<std::uint64_t> submitDrawRunBatchCalls{0};
  std::atomic<std::uint64_t> submitDrawRunBatchInputRuns{0};
  std::atomic<std::uint64_t> submitDrawRunBatchEmittedRuns{0};
  std::atomic<std::uint64_t> submitDrawRunBatchSegments{0};
  std::atomic<std::uint64_t> submitDrawRunBatchResourceMarkUniqueEntries{0};
  std::atomic<std::uint64_t> submitDrawRunPayloadBytesCpuNs{0};
  std::atomic<std::uint64_t> submitDrawRunPayloadBytesCpuMaxNs{0};
  std::atomic<std::uint64_t> submitDrawRunSlotPrepareCpuNs{0};
  std::atomic<std::uint64_t> submitDrawRunSlotPrepareCpuMaxNs{0};
  std::atomic<std::uint64_t> submitDrawRunResourceMarkCpuNs{0};
  std::atomic<std::uint64_t> submitDrawRunResourceMarkCpuMaxNs{0};
  std::atomic<std::uint64_t> submitDrawRunAppendCpuNs{0};
  std::atomic<std::uint64_t> submitDrawRunAppendCpuMaxNs{0};
  std::atomic<std::uint64_t> submitDrawRunChunkCommitCpuNs{0};
  std::atomic<std::uint64_t> submitDrawRunChunkCommitCpuMaxNs{0};
  std::atomic<std::uint64_t> commandBuffers{0};
  // R-BACK-2.29..2.32 — sub-command-buffer chain instrumentation.
  // subCommandBufferCommits aggregates every mid-chunk commit that a
  // chunk performs (one per split point that closes a non-final
  // MTLCommandBuffer in the chain). chunkSubCBCountMax is the
  // worst-case per-chunk chain length observed (mid + final commits
  // combined), folded in at encodeChunk exit via updateMax.
  std::atomic<std::uint64_t> subCommandBufferCommits{0};
  std::atomic<std::uint64_t> chunkSubCBCountMax{0};
  std::atomic<std::uint64_t> subCommandBufferSplitSuppressedByCap{0};
  // M5 — gpu_command_buffer_errors. Incremented once per Metal
  // CommandBuffer that surfaces WMTCommandBufferStatusError; intended as
  // a regression sentinel (R-BACK GPU faults) — paired with an
  // expected_counters entry on perf probes so a fault trips L3.
  std::atomic<std::uint64_t> gpuCommandBufferErrors{0};
  std::atomic<std::uint64_t> metalBuffers{0};
  std::atomic<std::uint64_t> metalBufferBytes{0};
  std::atomic<std::uint64_t> pipelineBuilds{0};
  std::atomic<std::uint64_t> pipelineHitDraw{0};
  std::atomic<std::uint64_t> pipelineHitFill{0};
  std::atomic<std::uint64_t> pipelineHitStretch{0};
  std::atomic<std::uint64_t> pipelineMissDraw{0};
  std::atomic<std::uint64_t> pipelineMissFill{0};
  std::atomic<std::uint64_t> pipelineMissStretch{0};
  std::atomic<std::uint64_t> pipelineBuildDraw{0};
  std::atomic<std::uint64_t> pipelineBuildFill{0};
  std::atomic<std::uint64_t> pipelineBuildStretch{0};
  std::atomic<std::uint64_t> pipelineBuildPresent{0};
  std::atomic<std::uint64_t> psoSlotsDraw{0};
  std::atomic<std::uint64_t> psoSlotsDrawMax{0};
  std::atomic<std::uint64_t> psoSlotExhausted{0};
  std::atomic<std::uint64_t> psoVariantArgbufStage2{0};
  std::atomic<std::uint64_t> psoVariantTileFfp{0};
  std::atomic<std::uint64_t> sourceLibraryEntries{0};
  std::atomic<std::uint64_t> sourceLibraryEntriesMax{0};
  // Opt-in PSO-cache diagnostics. These counters are deliberately separate
  // from the long-standing pipeline counters: the producer records lookup
  // disposition, source generation, and publication work only when both
  // `DXMT_PERF_COUNTERS` and `DXMT9_PERF_PSO_CACHE_DIAGNOSTICS` are set.
  std::atomic<std::uint64_t> psoCacheProbeLookups{0};
  std::atomic<std::uint64_t> psoCacheProbeHits{0};
  std::atomic<std::uint64_t> psoCacheProbeMisses{0};
  std::atomic<std::uint64_t> psoCacheProbeStale{0};
  std::atomic<std::uint64_t> psoCacheFinalLookups{0};
  std::atomic<std::uint64_t> psoCacheFinalHits{0};
  std::atomic<std::uint64_t> psoCacheFinalMisses{0};
  std::atomic<std::uint64_t> psoCacheFinalInsertions{0};
  std::atomic<std::uint64_t> psoCacheFinalHitsAfterSource{0};
  std::atomic<std::uint64_t> psoCacheSourceGenerationAttempts{0};
  std::atomic<std::uint64_t> psoCacheSourceGenerationSuccess{0};
  std::atomic<std::uint64_t> psoCacheSourceGenerationFailure{0};
  std::atomic<std::uint64_t> psoCacheSourceGenerationBytes{0};
  std::atomic<std::uint64_t> psoCacheSourceLibraryLookups{0};
  std::atomic<std::uint64_t> psoCacheSourceLibraryHits{0};
  std::atomic<std::uint64_t> psoCacheSourceLibraryMisses{0};
  std::atomic<std::uint64_t> psoCacheSourceLibraryInsertions{0};
  std::atomic<std::uint64_t> psoCacheSlotPublications{0};
  std::atomic<std::uint64_t> psoCacheSegmentAllocations{0};
  std::atomic<std::uint64_t> psoCacheSegmentAllocatedBytes{0};
  std::atomic<std::uint64_t> psoCacheSlotPublishCpuNs{0};
  std::atomic<std::uint64_t> psoCacheSlotPublishCpuMaxNs{0};
  std::atomic<std::uint64_t> psoCacheDiagnosticTrackerOverflow{0};
  std::atomic<std::uint64_t> psoCacheDistinctSourceTuples{0};
  std::atomic<std::uint64_t> psoCacheMaxFinalFanoutPerSourceTuple{0};
  std::atomic<std::uint64_t> psoCacheDistinctBackendIdentities{0};
  std::atomic<std::uint64_t> psoBackendDistinctVertexShaderIdentities{0};
  std::atomic<std::uint64_t> psoBackendDistinctPixelShaderIdentities{0};
  std::atomic<std::uint64_t> psoBackendDistinctClipPlaneMasks{0};
  std::atomic<std::uint64_t> psoBackendDistinctVertexLayouts{0};
  std::atomic<std::uint64_t> psoBackendDistinctVertexElementLayouts{0};
  std::atomic<std::uint64_t> psoBackendDistinctStream0Offsets{0};
  std::atomic<std::uint64_t> psoBackendDistinctExtraStreamOffsetShapes{0};
  std::atomic<std::uint64_t> psoBackendDistinctStream0Strides{0};
  std::atomic<std::uint64_t> psoBackendDistinctExtraStreamStrideShapes{0};
  std::atomic<std::uint64_t> psoBackendDistinctFvfs{0};
  std::atomic<std::uint64_t> psoBackendDistinctDepthFormats{0};
  std::atomic<std::uint64_t> psoBackendDistinctStencilFormats{0};
  std::atomic<std::uint64_t> psoCacheDistinctVertexSources{0};
  std::atomic<std::uint64_t> psoCacheDistinctFragmentSources{0};
  std::atomic<std::uint64_t> psoCacheDistinctTileSources{0};
  std::atomic<std::uint64_t> psoCacheDistinctVsoutShapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctTextureMasks{0};
  std::atomic<std::uint64_t> psoCacheDistinctTextureTypes{0};
  std::atomic<std::uint64_t> psoCacheDistinctSampledDepthShapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctFetch4Shapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctX8Shapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctSampleCounts{0};
  std::atomic<std::uint64_t> psoCacheDistinctColorFormatShapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctBlendShapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctDepthStencilShapes{0};
  std::atomic<std::uint64_t> psoCacheDistinctModeBits{0};
  std::atomic<std::uint64_t> pipelineBuildFailDraw{0};
  std::atomic<std::uint64_t> pipelineBuildFailLibrary{0};
  std::atomic<std::uint64_t> pipelineBuildFailFunction{0};
  std::atomic<std::uint64_t> pipelineBuildFailPso{0};
  std::atomic<std::uint64_t> drawSkippedNoPipeline{0};
  std::atomic<std::uint64_t> shaderVariantKeyHashCpuNs{0};
  std::atomic<std::uint64_t> shaderVariantKeyHashCpuMaxNs{0};
  std::atomic<std::uint64_t> renderPassBegin{0};
  std::atomic<std::uint64_t> renderPassEnd{0};
  std::atomic<std::uint64_t> renderSplitFinal{0};
  std::atomic<std::uint64_t> renderSplitRenderTargetChange{0};
  std::atomic<std::uint64_t> renderSplitHazard{0};
  std::atomic<std::uint64_t> renderSplitClearBarrier{0};
  std::atomic<std::uint64_t> renderSplitSurfaceCopy{0};
  std::atomic<std::uint64_t> renderSplitStretchRect{0};
  std::atomic<std::uint64_t> renderSplitReadback{0};
  std::atomic<std::uint64_t> renderSplitColorFill{0};
  std::atomic<std::uint64_t> renderSplitPresent{0};
  std::atomic<std::uint64_t> renderSplitPresentAcquire{0};
  std::atomic<std::uint64_t> renderSplitTileMidPassIneligible{0};
  std::atomic<std::uint64_t> renderSplitOrderedControl{0};
  std::atomic<std::uint64_t> hazardProbeComparisons{0};
  std::atomic<std::uint64_t> preparedSerialReads{0};
  std::atomic<std::uint64_t> preparedSerialBuildNs{0};
  std::atomic<std::uint64_t> preparedSerialReadFallbacks{0};
  std::atomic<std::uint64_t> hazardBloomOverlaps{0};
  std::atomic<std::uint64_t> hazardExactOverlaps{0};
  std::atomic<std::uint64_t> hazardBloomFalsePositive{0};
  // Historical importer/replay detail columns remain in the JSON schema
  // at zero for result-parser compatibility. Fields in this block that still
  // have a count* entry are shared by the canonical replay path.
  std::atomic<std::uint64_t> d3d9DrawStateCacheHits{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMisses{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheHitWithIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissWithIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheHitNoIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissNoIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectHits{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectMisses{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectHitWithIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectMissWithIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectHitNoIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheDirectMissNoIndex{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchHits{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMisses{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheUniformRefreshes{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonUnknown{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonBindingOnly{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleRenderState{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleTexture{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleShader{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleRtDepth{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleViewportScissor{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleFfpClip{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonSingleBroad{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonMixed2{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonMixed3{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonMixed4Plus{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasRenderState{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTexture{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasShader{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasRtDepth{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasViewportScissor{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasFfpClip{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasBroad{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureShader{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasShaderFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureShaderFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureShaderTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureFvfVdeclTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasShaderFvfVdeclTssSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheBatchMissReasonHasTextureShaderFvfVdeclTssSampler{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeSamples{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance1{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance2{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance3To4{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticReuseProbeHitDistance5To8{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverSamples{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverSame{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverChanged{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverShaderLayout{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverUniformGeneration{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverUniformPayload{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissSemanticObserverResourceIdentity{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverSamples{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverSame{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverChanged{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverShaderLayout{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverKey{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverUniformGeneration{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverUniformPayload{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheStateBlockEffectObserverResourceIdentity{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterUnknown{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterMutableState{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterDrawPacket{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterRenderState{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterTexture{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterStream{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterIndexBuffer{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterFvfVdecl{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterShader{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterRenderTargetDepth{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterViewportScissor{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterTextureStageSampler{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterFfpState{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterClipPlane{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterStateBlock{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterReset{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterSwapChain{0};
  std::atomic<std::uint64_t> d3d9DrawStateCacheMissAfterTextureLod{0};
  std::atomic<std::uint64_t> drawCalls{0};
  std::atomic<std::uint64_t> drawIndexedCalls{0};
  std::atomic<std::uint64_t> drawExpandedIndexedCalls{0};
  std::atomic<std::uint64_t> drawPrimitiveCount{0};
  std::atomic<std::uint64_t> drawTriangleEstimate{0};
  std::atomic<std::uint64_t> drawVertexCount{0};
  std::atomic<std::uint64_t> drawUpVertexBytes{0};
  std::atomic<std::uint64_t> drawUpIndexBytes{0};
  std::atomic<std::uint64_t> bindTexture{0};
  std::atomic<std::uint64_t> bindSampler{0};
  std::atomic<std::uint64_t> bindTextureSkipped{0};
  std::atomic<std::uint64_t> bindSamplerSkipped{0};
  std::atomic<std::uint64_t> bindVertexBuffer{0};
  std::atomic<std::uint64_t> bindVertexBufferSkipped{0};
  std::atomic<std::uint64_t> bindIndexBuffer{0};
  std::atomic<std::uint64_t> bindIndexBufferSkipped{0};
  std::atomic<std::uint64_t> bindUniformBuffer{0};
  std::atomic<std::uint64_t> bindPipeline{0};
  std::atomic<std::uint64_t> bindPipelineSkipped{0};
  std::atomic<std::uint64_t> bindDepthState{0};
  std::atomic<std::uint64_t> bindDepthStateSkipped{0};
  std::atomic<std::uint64_t> bindViewport{0};
  std::atomic<std::uint64_t> bindViewportSkipped{0};
  std::atomic<std::uint64_t> bindScissor{0};
  std::atomic<std::uint64_t> bindScissorSkipped{0};
  std::atomic<std::uint64_t> bindRasterizer{0};
  std::atomic<std::uint64_t> bindRasterizerSkipped{0};
  std::atomic<std::uint64_t> drawShaderBucketSamples{0};
  std::atomic<std::uint64_t> drawShaderBucketChanges{0};
  std::atomic<std::uint64_t> lastVertexShaderHash{0};
  std::atomic<std::uint64_t> lastPixelShaderHash{0};
  std::atomic<std::uint64_t> lastShaderVariantHash{0};
  std::atomic<std::uint64_t> drawGeometrySamples{0};
  std::atomic<std::uint64_t> drawGeometryFfp{0};
  std::atomic<std::uint64_t> drawGeometryVs{0};
  std::atomic<std::uint64_t> drawGeometryIndexed{0};
  std::atomic<std::uint64_t> drawGeometryIndex16{0};
  std::atomic<std::uint64_t> drawGeometryIndex32{0};
  std::atomic<std::uint64_t> drawGeometryDirect{0};
  std::atomic<std::uint64_t> drawGeometryUp{0};
  std::atomic<std::uint64_t> drawGeometryExpanded{0};
  std::atomic<std::uint64_t> drawGeometryNonZeroBaseVertex{0};
  std::atomic<std::uint64_t> drawGeometryNonZeroStartIndex{0};
  std::atomic<std::uint64_t> drawGeometryNonZeroStream0Offset{0};
  std::atomic<std::uint64_t> drawGeometryLastStream0Stride{0};
  std::atomic<std::uint64_t> drawGeometryLastVertexDeclHash{0};
  std::atomic<std::uint64_t> completionCompatFp16WaitNs{0};
  std::atomic<std::uint64_t> completionCompatMrtWaitNs{0};
  std::atomic<std::uint64_t> completionCompatSrgbWaitNs{0};
  std::atomic<std::uint64_t> completionCompatProjectedWaitNs{0};
  std::atomic<std::uint64_t> completionCompatMsaaWaitNs{0};
  std::atomic<std::uint64_t> completionCompatQueryWaitNs{0};
  std::atomic<std::uint64_t> completionShaderBucketSamples{0};
  std::atomic<std::uint64_t> completionShaderBucketChanges{0};
  std::atomic<std::uint64_t> completionLastVertexShaderHash{0};
  std::atomic<std::uint64_t> completionLastPixelShaderHash{0};
  std::atomic<std::uint64_t> completionLastShaderVariantHash{0};
  std::atomic<std::uint64_t> submitDrawCpuNs{0};
  std::atomic<std::uint64_t> submitDrawCpuMaxNs{0};
  // M4 — per-command-buffer GPU time, sampled via MTLCommandBuffer.GPUStartTime
  // / GPUEndTime when the buffer reaches Completed. Skipped on samples where
  // the driver returns 0 / non-monotonic values.
  std::atomic<std::uint64_t> gpuCommandBufferTimeNs{0};
  std::atomic<std::uint64_t> gpuCommandBufferTimeMaxNs{0};
  std::atomic<std::uint64_t> gpuCommandBufferTimeSamples{0};
  // Stage-boundary MTLCounterSampleBuffer path. These counters close the
  // in-process feedback loop that previously required xctrace's
  // metal-gpu-intervals table for per-render-encoder timings.
  std::atomic<std::uint64_t> renderEncoderGpuTimeNs{0};
  std::atomic<std::uint64_t> renderEncoderGpuTimeMaxNs{0};
  std::atomic<std::uint64_t> renderEncoderGpuTimeSamples{0};
  std::atomic<std::uint64_t> renderEncoderGpuDrawTimeNs{0};
  std::atomic<std::uint64_t> renderEncoderGpuDrawSamples{0};
  std::atomic<std::uint64_t> renderEncoderGpuClearTimeNs{0};
  std::atomic<std::uint64_t> renderEncoderGpuClearSamples{0};
  std::atomic<std::uint64_t> renderEncoderGpuSurfaceCopyTimeNs{0};
  std::atomic<std::uint64_t> renderEncoderGpuSurfaceCopySamples{0};
  std::atomic<std::uint64_t> renderEncoderGpuStretchTimeNs{0};
  std::atomic<std::uint64_t> renderEncoderGpuStretchSamples{0};
  std::atomic<std::uint64_t> renderEncoderGpuColorFillTimeNs{0};
  std::atomic<std::uint64_t> renderEncoderGpuColorFillSamples{0};
  std::atomic<std::uint64_t> renderEncoderGpuDepthResolveTimeNs{0};
  std::atomic<std::uint64_t> renderEncoderGpuDepthResolveSamples{0};
  std::atomic<std::uint64_t> renderEncoderGpuPresentTimeNs{0};
  std::atomic<std::uint64_t> renderEncoderGpuPresentSamples{0};
  std::atomic<std::uint64_t> renderEncoderGpuLastPassType{0};
  std::atomic<std::uint64_t> renderEncoderGpuLastRt{0};
  std::atomic<std::uint64_t> renderEncoderGpuLastDepth{0};
  std::atomic<std::uint64_t> renderEncoderGpuLastPso{0};
  std::atomic<std::uint64_t> encodeChunkCalls{0};
  std::atomic<std::uint64_t> encodeChunkCpuNs{0};
  std::atomic<std::uint64_t> encodeChunkCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeDrawCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeDrawPipelineLookupCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawPipelineLookupCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeDrawUniformBuildCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawUniformBuildCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeDrawFvfDecodeCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawFvfDecodeCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketPlanCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketPlanFragmentCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketPlanVertexCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketPlanExtraStreamCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketPlanRasterCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketCacheCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketCacheKeyCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketCacheHashCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketCacheProbeCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketCacheStoreCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketCacheHits{0};
  std::atomic<std::uint64_t> encodeDrawCommandBindingPlanBuilds{0};
  std::atomic<std::uint64_t> encodeDrawCommandBindingPlanReuses{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketCacheMisses{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketCacheCollisions{0};
  std::atomic<std::uint64_t> encodeDrawBindingPacketTextureRecordCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufSetupCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufOpenCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufOpenCallCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufReopenPostCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufReopenTableProbeCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufReopenTableShadowStoreCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufReopenByteAccountCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufReopenCbufCacheProbeCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufReopenCbufDirtyScanCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufReopenCbufForceDirtyCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufOpenReserveCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufOpenSetArgumentBufferCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufTableBindCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufTableBindCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufTableBindSkipped{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateDirtyCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateSkippedClean{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateWriteCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufBuildCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUploadCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufSetBufferCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufBuildVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufBuildPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufBuildFfpVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufBuildFfpPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUploadVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUploadPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUploadFfpVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUploadFfpPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufSetBufferVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufSetBufferPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufSetBufferFfpVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufSetBufferFfpPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUploadPlanCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUploadPlanVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUploadPlanPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufBindingWriteCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufBindingWriteVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufBindingWritePsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufBindingWriteFfpVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufBindingWriteFfpPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufObserverCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufObserverVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufObserverPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufObserverFfpVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufObserverFfpPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCacheMergeCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufFullRepointCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointFfpVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointFfpPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointBytes{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointVsCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointPsCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointFfpVsCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointFfpPsCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointVsBytes{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointPsBytes{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointFfpVsBytes{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufCachedRepointFfpPsBytes{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufContentProbeCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufContentProbeVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufContentProbePsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufContentProbeFfpPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufContentProbeCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufContentProbeVsHits{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufContentProbeVsMisses{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufContentProbePsHits{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufContentProbePsMisses{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufContentProbeFfpPsHits{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufContentProbeFfpPsMisses{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufReopenFullRepointCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufReopenNoDirtyHashMismatch{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufReopenPartialCandidates{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufReopenDirtyVs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufReopenDirtyPs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufReopenDirtyFfpVs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufReopenDirtyFfpPs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdatePsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateFfpVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateFfpPsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateVsCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdatePsCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateFfpVsCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateFfpPsCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateVsBytes{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdatePsBytes{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateFfpVsBytes{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufUpdateFfpPsBytes{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufDirtyVsIdentityProbeCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufDirtyVsIdentityHits{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufDirtyVsIdentityMisses{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufDirtyVsIdentityNoCache{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufDirtyVsIdentityHitBytes{0};
  std::atomic<std::uint64_t> encodeDrawArgbufCbufDirtyVsIdentityMissBytes{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaProbeCalls{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaFirst{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaSame{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChanged{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsPs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedNonConstOnly{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloat{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsInt{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsBool{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloat{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsInt{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsBool{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegsMax{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegsLe1{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegsLe4{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegsLe16{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegsLe64{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegsGt64{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegsLe1Sum{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegsLe4Sum{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegsLe16Sum{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegsLe64Sum{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatRegsGt64Sum{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatPrefixRegs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatPrefixRegsMax{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatSpanRegs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatSpanRegsMax{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatFullPrefix{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedVsFloatFullPrefixRegs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegs{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegsMax{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegsLe1{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegsLe4{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegsLe16{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegsLe64{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegsGt64{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegsLe1Sum{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegsLe4Sum{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegsLe16Sum{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegsLe64Sum{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaChangedPsFloatRegsGt64Sum{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaReopenFirst{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaReopenPayloadChanged{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaReopenPayloadSame{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaReopenResourceArray{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaReopenCbufOnly{0};
  std::atomic<std::uint64_t> encodeDrawArgbufPayloadDeltaReopenCbufOnlyFirst{0};
  std::atomic<std::uint64_t>
      encodeDrawArgbufPayloadDeltaReopenCbufOnlyPayloadChanged{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindRasterPhaseCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindRasterPhaseCalls{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindFfpStreamCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindFfpStreamCalls{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindShaderStreamCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindShaderStreamCalls{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindTexturePhaseCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindTexturePhaseCalls{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindIndexPhaseCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindIndexPhaseCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentResolveCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentResolveCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentResolveTextureCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentResolveTextureCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentResourceArrayCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentResourceArrayCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentDirectCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentDirectCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentDirectTextureCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentDirectTextureCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentDirectTextureSetCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentDirectTextureSetCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentDirectSamplerCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentDirectSamplerCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentDirectSamplerSetCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerFragmentDirectSamplerSetCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerSamplerLookupCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerSamplerLookupCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerSamplerLookupSkippedPrehandle{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerLodBiasCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerLodBiasCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerVertexResolveCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerVertexResolveCalls{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerVertexDirectCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerVertexDirectCalls{0};
  std::atomic<std::uint64_t> encodeDrawRasterStateCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawVertexStreamBindCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawTextureSamplerBindCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexSetupCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexSourceResolveCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheLookupCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheOriginalMeasureCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateBuildCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateReadCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateAdjacencyCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateSelectCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateWriteCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateSelectCalls{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateSelectSlots{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateSelectScored{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateSelectSkipped{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateSelectCandidatesMax{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheCandidateMeasureCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheGateCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIndexCacheApplyCpuNs{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergePairAttempts{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeCompatiblePairs{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeMultipleRejectPairs{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeSelectedPairs{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeRejectSourceShape{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeRejectNextShape{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeRejectIndexType{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeRejectBaseVertex{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeRejectStartVertex{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeRejectUniform{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeRejectBindingOverride{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeRejectBindingSnapshot{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeRejectNonContiguous{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeRejectOverflow{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeOnlySourceShape{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeOnlyNextShape{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeOnlyIndexType{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeOnlyBaseVertex{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeOnlyStartVertex{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeOnlyUniform{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeOnlyBindingOverride{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeOnlyBindingSnapshot{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeOnlyNonContiguous{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeOnlyOverflow{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeExactRelaxBindingPayload{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeExactRelaxUniform{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeExactRelaxBindingPayloadUniform{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeExactRelaxNonContiguous{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeExactRelaxBindingPayloadNonContiguous{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeExactRelaxUniformNonContiguous{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeExactRelaxBindingPayloadUniformNonContiguous{0};
  std::atomic<std::uint64_t> compatibleIndexedDrawMergeExactRelaxOther{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateDraws{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateSkipped{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateBytes{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateOriginalMiss16{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateOriginalMiss32{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateOriginalMiss64{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateMiss16{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateMiss32{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateMiss64{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateGatePass{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateGateFail{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateGateFailPrimitiveBucket1_63{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateGateFailPrimitiveBucket64_255{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateGateFailPrimitiveBucket256_1023{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateGateFailPrimitiveBucket1024_4095{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateGateFailPrimitiveBucket4096Plus{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidatePreeligible{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidatePreeligibilityReject{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateBudgetAbort{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateBudgetTriangleAbort{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateBudgetFrontierAbort{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateBudgetSelectionWorkAbort{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateBudgetScoreWorkAbort{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateOpaqueDepthDraws{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidateScreenBlendDraws{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidatePrimitiveBucket1_63{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidatePrimitiveBucket64_255{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidatePrimitiveBucket256_1023{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidatePrimitiveBucket1024_4095{0};
  std::atomic<std::uint64_t> indexedCacheOptCandidatePrimitiveBucket4096Plus{0};
  std::atomic<std::uint64_t> reorderedIndexCacheLookups{0};
  std::atomic<std::uint64_t> reorderedIndexCacheHits{0};
  std::atomic<std::uint64_t> reorderedIndexCacheRejectedHits{0};
  std::atomic<std::uint64_t> reorderedIndexCacheMisses{0};
  std::atomic<std::uint64_t> reorderedIndexCacheCreated{0};
  std::atomic<std::uint64_t> reorderedIndexCacheCreatedBytes{0};
  std::atomic<std::uint64_t> encodeDrawIssueCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindViewportCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindFfpCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindTextureCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawStreamBindIndexCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawFvfDecodeDeclCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawFvfDecodeBytesCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawFvfDecodeExpandedCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawUniformBuildMainCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawUniformBuildFfpCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawUniformBuildVsCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawPhaseSetupCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawPhaseArgbufUniformCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawPhaseStreamPrepCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawPhaseFfpVertexCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawPhaseVertexBindCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawPhaseBaseStateCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawPhaseTileFfpFallthroughCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawPhaseRemainderCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIssueCpuMaxNs{0};
  std::atomic<std::uint64_t> encodeDrawIssueIndexedCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIssueNonIndexedCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIssueExpandedIndexedCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIssueSplitIndexedCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIssueMetalCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawIssueVisibilityCpuNs{0};
  std::atomic<std::uint64_t> encodeDrawPsoPrefetchHandleAvailable{0};
  std::atomic<std::uint64_t> encodeDrawPsoPrefetchHandleUsed{0};
  std::atomic<std::uint64_t> encodeDrawPsoPrefetchHandleMissing{0};
  std::atomic<std::uint64_t> encodeDrawPsoPrefetchBypassProbe{0};
  std::atomic<std::uint64_t> encodeDrawPsoPrefetchBypassBindingOverride{0};
  std::atomic<std::uint64_t> encodeDrawPsoPrefetchBindingOverride{0};
  std::atomic<std::uint64_t> encodeDrawPsoPrefetchBindingOverrideCompatible{0};
  std::atomic<std::uint64_t> encodeDrawPsoPrefetchBindingOverrideIncompatible{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheHitCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheMissCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheDirectHitCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheDirectMissCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchHitCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBindingLayoutCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheUniformRefreshCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheUniformBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheUniformHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheMissShaderLayoutCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheMissUniformBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheMissHotBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheDirectMissShaderLayoutCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheDirectMissUniformBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheDirectMissHotBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissShaderLayoutCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissShaderLayoutCompatibleHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissShaderLayoutCompatibleMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissShaderLayoutReuseHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissShaderLayoutReuseMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildZeroInitCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyZeroInitCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyStreamCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyShaderCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyConstantCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyTextureCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeySamplerCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyRenderStateCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyAttachmentCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildKeyUniformCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildBindingCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildRenderStateCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildTextureStageStateCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildSamplerStateCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildTailCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatRenderReuseHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatRenderReuseMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatTssReuseHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatTssReuseMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatSamplerReuseHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissHotBuildFlatSamplerReuseMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformNonConstHashReuseHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformNonConstHashReuseMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPayloadReuseFull{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPayloadReuseNonConst{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPayloadFullBuild{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashReuse{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashBuild{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashReuse{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashBuild{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashMemoProbe{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashMemoHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashMemoMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformVsConstHashMemoStores{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashMemoProbe{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashMemoHits{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashMemoMisses{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformPsConstHashMemoStores{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildCalls{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildFfpMatrixCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildFfpMaterialLightCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildTextureTransformCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildClipPlaneCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashWorldViewProjCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashFfpWorldViewCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashFfpNormalMatrixCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashMaterialCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashLightsCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashFfpBlendWvpCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashTextureTransformsCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildNonConstHashClipPlanesCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPayloadCombineHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFull{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFull{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullNoUsage{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullNoUsage{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullUnknown{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullUnknown{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullUnknownBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullUnknownBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullUnknownNonBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullUnknownNonBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullIndexedFloat{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullIndexedFloatMinSafeBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullIndexedFloatPotentialSavedBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullIndexedFloat{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullIndexedInt{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullIndexedInt{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashFullIndexedBool{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashFullIndexedBool{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildVsConstHashBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotUniformBuildPsConstHashBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildCalls{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstCopyCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildFfpMatrixCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildFfpMaterialLightCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildTextureTransformCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildClipPlaneCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashWorldViewProjCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashFfpWorldViewCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashFfpNormalMatrixCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashMaterialCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashLightsCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashFfpBlendWvpCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashTextureTransformsCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildNonConstHashClipPlanesCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPayloadCombineHashCpuNs{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFull{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFull{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullNoUsage{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullNoUsage{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullUnknown{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullUnknown{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullUnknownBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullUnknownBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullUnknownNonBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullUnknownNonBytecode{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedFloat{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedFloatMinSafeBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedFloatPotentialSavedBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullIndexedFloat{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedInt{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullIndexedInt{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashFullIndexedBool{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashFullIndexedBool{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildVsConstHashBytes{0};
  std::atomic<std::uint64_t> d3d9SnapshotCacheBatchMissUniformBuildPsConstHashBytes{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupCandidateHits{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupLastHits{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupBucketHits{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupBucketMisses{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupLinearHits{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupBucketProbes{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupBucketCollisions{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupHashCollisions{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupSemanticHashMisses{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupSemanticHashMissBytes{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupCpuMaxNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupBucketCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadLookupBucketCpuMaxNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppends{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendBytes{0};
  std::atomic<std::uint64_t> drawUniformFixedPayloadAppends{0};
  std::atomic<std::uint64_t> drawUniformFixedPayloadAppendBytes{0};
  std::atomic<std::uint64_t> drawUniformVertexConstantsAppends{0};
  std::atomic<std::uint64_t> drawUniformVertexConstantsAppendBytes{0};
  std::atomic<std::uint64_t> drawUniformPixelConstantsAppends{0};
  std::atomic<std::uint64_t> drawUniformPixelConstantsAppendBytes{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendFixedFindCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendFixedFindCpuMaxNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendVertexFindCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendVertexFindCpuMaxNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendPixelFindCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendPixelFindCpuMaxNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendFixedAppendCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendFixedAppendCpuMaxNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendVertexAppendCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendVertexAppendCpuMaxNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendPixelAppendCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendPixelAppendCpuMaxNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterialized{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedBytes{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializeFallbacks{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializeCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializeCpuMaxNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedOther{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedOtherBytes{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializeOtherCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedDrawEncoderCommand{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedDrawEncoderCommandBytes{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializeDrawEncoderCommandCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedDrawEncoderParam{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedDrawEncoderParamBytes{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializeDrawEncoderParamCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedFramegraphCommand{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedFramegraphCommandBytes{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializeFramegraphCommandCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedFramegraphParam{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedFramegraphParamBytes{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializeFramegraphParamCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedQueueObservation{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializedQueueObservationBytes{0};
  std::atomic<std::uint64_t> drawUniformPayloadMaterializeQueueObservationCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendReserveCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendReserveCpuMaxNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendCopyCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendCopyCpuMaxNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendLinkCpuNs{0};
  std::atomic<std::uint64_t> drawUniformPayloadAppendLinkCpuMaxNs{0};
  std::atomic<std::uint64_t> transientUploadCalls{0};
  std::atomic<std::uint64_t> transientUploadBytes{0};
  std::atomic<std::uint64_t> transientUploadCpuNs{0};
  std::atomic<std::uint64_t> transientUploadCpuMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockCalls{0};
  std::atomic<std::uint64_t> d3d9BufferLockNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockBytes{0};
  std::atomic<std::uint64_t> d3d9BufferLockDiscard{0};
  std::atomic<std::uint64_t> d3d9BufferLockNoOverwrite{0};
  std::atomic<std::uint64_t> d3d9BufferLockReadOnly{0};
  std::atomic<std::uint64_t> d3d9BufferLockPlain{0};
  std::atomic<std::uint64_t> d3d9BufferLockFullResource{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadow{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadowBytes{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadowAllocNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadowAllocMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadowCopyNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockShadowCopyMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferLockDefaultPool{0};
  std::atomic<std::uint64_t> d3d9BufferLockManagedPool{0};
  std::atomic<std::uint64_t> d3d9BufferLockSystemMemPool{0};
  std::atomic<std::uint64_t> d3d9BufferLockScratchPool{0};
  std::atomic<std::uint64_t> d3d9BufferLockDynamic{0};
  std::atomic<std::uint64_t> d3d9BufferLockWriteOnly{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockCpuNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockCpuMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockWritebackNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockWritebackMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockWritebackBytes{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockCoreNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockCoreMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockUploadCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockReadonlyCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockShadowCalls{0};
  // R-BACK-44.2 — the Managed mutation-offload subset of the family above.
  // `Deferred*` counts the unlocks whose byte materialization was handed to the
  // replay offload worker (so they contribute nothing to
  // `d3d9_buffer_upload_full_*`); `DeferredRejected*` counts admitted-class
  // unlocks whose reserve/stage step failed pre-effect and therefore returned a
  // retryable failure with every layer's lock state intact.
  std::atomic<std::uint64_t> d3d9BufferUnlockDeferredCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockDeferredStagedBytes{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockDeferredStageNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockDeferredRotateNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnlockDeferredRejectedCalls{0};
  // Buffer::unlock backend-call split (present-pacing-bridge-crossing-decomposition.237
  // R-237.4).
  std::atomic<std::uint64_t> d3d9BufferUploadFullCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullNs{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullBytes{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullDefaultCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullDefaultBytes{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullManagedCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUploadFullManagedBytes{0};
  std::atomic<std::uint64_t> d3d9BufferUploadRangeCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUploadRangeNs{0};
  std::atomic<std::uint64_t> d3d9BufferUploadRangeMaxNs{0};
  std::atomic<std::uint64_t> d3d9BufferUploadRangeBytes{0};
  // R-237.5: DISCARD-range subset of the range family above, gated behind
  // DXMT9_DISCARD_RANGE_UPLOAD; calls/bytes only (no ms — the parent
  // d3d9_buffer_upload_range_ms/_max_ms already time every range upload).
  std::atomic<std::uint64_t> d3d9BufferUploadRangeDiscardCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUploadRangeDiscardBytes{0};
  std::atomic<std::uint64_t> d3d9BufferUnmapCalls{0};
  std::atomic<std::uint64_t> d3d9BufferUnmapNs{0};
  std::atomic<std::uint64_t> d3d9BufferUnmapMaxNs{0};
  // dxmt9c_surface_lock_rect / dxmt9c_texture_lock_rect attribution
  // (state-churn-encode-append-decomposition.24/.26). *_core_ns times the
  // obj->lockRect(...) call into core; *_shadow_ns times the wow64 pointer-
  // shadow alloc+copy block (32-bit GT2 lane is where this is live).
  std::atomic<std::uint64_t> surfaceLockRectCalls{0};
  std::atomic<std::uint64_t> surfaceLockRectCoreNs{0};
  std::atomic<std::uint64_t> surfaceLockRectShadowNs{0};
  std::atomic<std::uint64_t> surfaceLockShadowAllocCalls{0};
  std::atomic<std::uint64_t> surfaceLockShadowAllocNs{0};
  std::atomic<std::uint64_t> surfaceLockShadowAllocBytes{0};
  std::atomic<std::uint64_t> surfaceLockShadowCopyNs{0};
  std::atomic<std::uint64_t> surfaceLockShadowCopyBytes{0};
  std::atomic<std::uint64_t> surfaceLockRectDiscardCalls{0};
  std::atomic<std::uint64_t> surfaceLockRectBytes{0};
  std::atomic<std::uint64_t> textureLockRectCalls{0};
  std::atomic<std::uint64_t> textureLockRectCoreNs{0};
  std::atomic<std::uint64_t> textureLockRectShadowNs{0};
  std::atomic<std::uint64_t> textureLockRectDiscardCalls{0};
  std::atomic<std::uint64_t> textureLockRectBytes{0};
  // Shared core Texture::lockRect D3DLOCK_DISCARD zero-fill (see
  // countTextureLockDiscardFillCpuTime for the entry-point coverage note).
  std::atomic<std::uint64_t> textureLockDiscardFillNs{0};
  std::atomic<std::uint64_t> textureLockDiscardFillBytes{0};
  std::atomic<std::uint64_t> uniformVsConstsCalls{0};
  std::atomic<std::uint64_t> uniformVsConstsBytes{0};
  std::atomic<std::uint64_t> uniformPsConstsCalls{0};
  std::atomic<std::uint64_t> uniformPsConstsBytes{0};
  std::atomic<std::uint64_t> uniformFfpVsCalls{0};
  std::atomic<std::uint64_t> uniformFfpVsBytes{0};
  std::atomic<std::uint64_t> uniformFfpPsCalls{0};
  std::atomic<std::uint64_t> uniformFfpPsBytes{0};
  std::atomic<std::uint64_t> uniformVolatilePushes{0};
  // R-BACK-5.7: managed-texture upload blit counter. Apple Silicon
  // (hasUnifiedMemory) must keep this at 0; non-zero indicates the
  // staging-copy fallback was hit when it should not have been.
  std::atomic<std::uint64_t> managedTextureUploadBlitCount{0};
  std::atomic<std::uint64_t> managedTextureUploadBlitBytes{0};
  std::atomic<std::uint64_t> texturePixelFormatViewSuppressedRtCount{0};
  std::atomic<std::uint64_t> texturePixelFormatViewSuppressedRtBytes{0};
  // R-BACK-14.* — MTLHeap small-resource pooling counters. Aggregate across
  // all heap families (priv-tex / shared-tex-um / shared-buf); per-family
  // breakdown can be added later if profiling shows mis-allocation between
  // families. `direct_fallback` advances on usage-flag mismatch fall-throughs;
  // `fragmentation_failure` advances on heap.makeTexture nil while not full;
  // `compaction` advances on heap retirement; `alloc_failure` on
  // newHeapWithDescriptor failure → fall-through to direct allocation.
  std::atomic<std::uint64_t> heapAllocCount{0};
  std::atomic<std::uint64_t> heapBytesAllocated{0};
  std::atomic<std::uint64_t> heapInstanceCount{0};
  std::atomic<std::uint64_t> heapDirectFallbackCount{0};
  std::atomic<std::uint64_t> heapFragmentationFailureCount{0};
  std::atomic<std::uint64_t> heapCompactionCount{0};
  std::atomic<std::uint64_t> heapAllocFailureCount{0};
  std::atomic<std::uint64_t> useHeapCalls{0};
  std::atomic<std::uint64_t> useResourceCalls{0};
  // Wow64 shadow-lock low-4GB block pool (see device_c_low4gb_pool.hpp).
  std::atomic<std::uint64_t> surfaceLockShadowPoolHits{0};
  std::atomic<std::uint64_t> surfaceLockShadowPoolMisses{0};
  std::atomic<std::uint64_t> surfaceLockShadowPoolEvictions{0};
  // R-BACK-13.* — Tile-Shader FFP fast-path counters (Apple Silicon only).
  std::atomic<std::uint64_t> tileFfpPassCount{0};
  std::atomic<std::uint64_t> portableFfpPassCount{0};
  std::atomic<std::uint64_t> tileFfpFallbackPrecision{0};
  std::atomic<std::uint64_t> tileFfpFallbackUnsupportedState{0};
  std::atomic<std::uint64_t> tileFfpFallbackGpuFamily{0};
  std::atomic<std::uint64_t> tileFfpFallbackMidPassIneligible{0};
  std::atomic<std::uint64_t> tileFfpMidPassResplitCount{0};
  // R-BACK-12.22~12.26 — Stage 2 Argbuf hybrid counters.
  std::atomic<std::uint64_t> argbufHybridEncoderCount{0};
  std::atomic<std::uint64_t> stage1EncoderCount{0};
  std::atomic<std::uint64_t> argbufHybridFallbackCount{0};
  std::atomic<std::uint64_t> argbufHybridBytesPerEncoder{0};
  std::atomic<std::uint64_t> stage1BytesPerEncoder{0};
  // R-BACK-3.7 / 3.8 / 4.8: binary-archive prewarming counters.
  std::atomic<std::uint64_t> prewarmEntriesLoaded{0};
  std::atomic<std::uint64_t> prewarmLoadCpuNs{0};
  std::atomic<std::uint64_t> prewarmFailureCorrupt{0};
  std::atomic<std::uint64_t> prewarmFailureSchema{0};
  std::atomic<std::uint64_t> prewarmFailureLockBusy{0};
  std::atomic<std::uint64_t> prewarmFailureMissing{0};
  std::atomic<std::uint64_t> coldCompileCountAfterWarm{0};
  std::atomic<std::uint64_t> archiveBytes{0};
  // R-BACK-3.9 / 3.10 / 3.11 — async prewarm hardening counters.
  std::atomic<std::uint64_t> prewarmDemotedBySize{0};
  std::atomic<std::uint64_t> prewarmAsyncCompletionCpuNs{0};
  std::atomic<std::uint64_t> prewarmMilestoneSaveCount{0};
  std::atomic<std::uint64_t> prewarmSaveSkippedDebugEnvCount{0};
  // D3DBC shader-decoder safe-rejection buckets (declarations in
  // dxmt9_perf_counters.hpp). Each counter MUST be a healthy 0 on a
  // passing probe — non-zero indicates a translator input regressed
  // or a workload genuinely fed malformed bytecode. The contract is
  // that a non-zero count here pairs with an empty SpirvModule +
  // fallback MSL stub, never a process abort.
  std::atomic<std::uint64_t> shaderDecoderRejectTruncated{0};
  std::atomic<std::uint64_t> shaderDecoderRejectUnsupportedVersion{0};
  std::atomic<std::uint64_t> shaderDecoderRejectOobRegister{0};
  std::atomic<std::uint64_t> shaderDecoderRejectMissingEnd{0};
  std::atomic<std::uint64_t> shaderDecoderRejectInvalidOpcode{0};
  // SM3 unsupported register kinds — see specs/d3d9.plan.md §3 P1-2.
  // `kD3DSPR_TEMPFLOAT16` (16) and `kD3DSPR_LABEL` (18) have no MSL
  // lowering; the decoder safe-rejects instead of misbinding.
  std::atomic<std::uint64_t> shaderDecoderRejectTempFloat16Unsupported{0};
  std::atomic<std::uint64_t> shaderDecoderRejectLabelUnsupported{0};
  // D3DDECLUSAGE / D3DDECLMETHOD safe-reject buckets — see
  // specs/d3d9/gap_d3d9.md §A.4 / §A.5. A category-level counter per side
  // keeps kCounterTable compact while still surfacing a real binary
  // that hits one of the unsupported codes.
  std::atomic<std::uint64_t> shaderDecoderRejectDeclUsageUnsupported{0};
  std::atomic<std::uint64_t> shaderDecoderRejectDeclMethodUnsupported{0};
  std::atomic<std::uint64_t> renderPassLoadActionLoad{0};
  std::atomic<std::uint64_t> renderPassLoadActionClear{0};
  std::atomic<std::uint64_t> renderPassLoadActionDontCare{0};
  std::atomic<std::uint64_t> renderPassLoadActionDepthLoad{0};
  std::atomic<std::uint64_t> renderPassLoadActionDepthClear{0};
  std::atomic<std::uint64_t> renderPassLoadActionDepthDontCare{0};
  std::atomic<std::uint64_t> renderPassLoadActionStencilLoad{0};
  std::atomic<std::uint64_t> renderPassLoadActionStencilClear{0};
  std::atomic<std::uint64_t> renderPassLoadActionStencilDontCare{0};
  std::atomic<std::uint64_t> renderPassStoreActionStore{0};
  std::atomic<std::uint64_t> renderPassStoreActionDontCare{0};
  std::atomic<std::uint64_t> renderPassStoreActionResolve{0};
  std::atomic<std::uint64_t> renderPassStoreActionDepthStore{0};
  std::atomic<std::uint64_t> renderPassStoreActionDepthDontCare{0};
  std::atomic<std::uint64_t> renderPassStoreActionStencilStore{0};
  std::atomic<std::uint64_t> renderPassStoreActionStencilDontCare{0};
  std::atomic<std::uint64_t> renderPassTilePreservationBytes{0};
  std::atomic<std::uint64_t> renderPassSameKeyAdjacent{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentry{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance1{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance2{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance3To4{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance5To8{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance9To16{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance17Plus{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance1SameColor{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance1SameColorBytes{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance1SameDepth{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance1SameDepthBytes{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance1RtDepthChange{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance1RtDepthChangeBytes{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance1SampleChange{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDistance1SampleChangeBytes{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryPreservationBytes{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryColorPreservationBytes{0};
  std::atomic<std::uint64_t> renderPassSameKeyReentryDepthPreservationBytes{0};
  std::atomic<std::uint64_t> renderPassNaturalFallbackBegin{0};
  std::atomic<std::uint64_t>
      renderPassNaturalFallbackSameWindowReentryDistance1{0};
  std::atomic<std::uint64_t>
      renderPassNaturalFallbackSameWindowReentryDistance2{0};
  std::atomic<std::uint64_t>
      renderPassNaturalFallbackSameWindowReentryDistance3To4{0};
  std::atomic<std::uint64_t>
      renderPassNaturalFallbackCrossWindowReentryDistance1{0};
  std::atomic<std::uint64_t>
      renderPassNaturalFallbackCrossWindowReentryDistance2{0};
  std::atomic<std::uint64_t>
      renderPassNaturalFallbackCrossWindowReentryDistance3To4{0};
  std::atomic<std::uint64_t> activeSeedMergeTicketIssued{0};
  std::atomic<std::uint64_t> activeSeedMergeTicketMatched{0};
  std::atomic<std::uint64_t> activeSeedMergeTicketContinued{0};
  std::atomic<std::uint64_t> activeSeedMergeTicketMismatch{0};
  std::atomic<std::uint64_t> activeSeedMergeTicketUnconsumed{0};
  std::atomic<std::uint64_t> activeSeedMergeWitnessOverflow{0};
  std::atomic<std::uint64_t> activeSeedMergeWitnessMismatch{0};
  std::atomic<std::uint64_t> activeSeedInstanceUnavailable{0};
  std::atomic<std::uint64_t> activeSeedInstanceStale{0};
  std::atomic<std::uint64_t> renderPassActiveSeedBridgeReentryDistance1{0};
  std::atomic<std::uint64_t> renderPassActiveSeedBridgeReentryDistance2{0};
  std::atomic<std::uint64_t> renderPassActiveSeedBridgeReentryDistance3To4{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseFinal{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseRtChange{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseHazard{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseClear{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseSurfaceCopy{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseStretchRect{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseReadback{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseColorFill{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossClosePresent{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossClosePresentAcquire{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseTile{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseOrdered{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseMatched{0};
  std::atomic<std::uint64_t> renderPassNaturalShortCrossCloseMissing{0};
  std::atomic<std::uint64_t> renderPassShortReentryD1Ordinary{0};
  std::atomic<std::uint64_t> renderPassShortReentryD1NaturalSame{0};
  std::atomic<std::uint64_t> renderPassShortReentryD1NaturalCross{0};
  std::atomic<std::uint64_t> renderPassShortReentryD1Planned{0};
  std::atomic<std::uint64_t> renderPassShortReentryD1EligibilityPresent{0};
  std::atomic<std::uint64_t> renderPassShortReentryD1EligibilityOther{0};
  std::atomic<std::uint64_t> renderPassShortReentryD1PermutationRejected{0};
  std::atomic<std::uint64_t> renderPassShortReentryD1MixedInvalid{0};
  std::atomic<std::uint64_t> renderPassShortReentryD2Ordinary{0};
  std::atomic<std::uint64_t> renderPassShortReentryD2NaturalSame{0};
  std::atomic<std::uint64_t> renderPassShortReentryD2NaturalCross{0};
  std::atomic<std::uint64_t> renderPassShortReentryD2Planned{0};
  std::atomic<std::uint64_t> renderPassShortReentryD2EligibilityPresent{0};
  std::atomic<std::uint64_t> renderPassShortReentryD2EligibilityOther{0};
  std::atomic<std::uint64_t> renderPassShortReentryD2PermutationRejected{0};
  std::atomic<std::uint64_t> renderPassShortReentryD2MixedInvalid{0};
  std::atomic<std::uint64_t> renderPassShortReentryD1SourceAllSame{0};
  std::atomic<std::uint64_t>
      renderPassShortReentryD1SourcePriorInterveningSameCurrentNewer{0};
  std::atomic<std::uint64_t>
      renderPassShortReentryD1SourcePriorOlderInterveningCurrentSame{0};
  std::atomic<std::uint64_t> renderPassShortReentryD1SourceMixedInvalid{0};
  std::atomic<std::uint64_t> renderPassShortReentryD2SourceAllSame{0};
  std::atomic<std::uint64_t>
      renderPassShortReentryD2SourcePriorInterveningSameCurrentNewer{0};
  std::atomic<std::uint64_t>
      renderPassShortReentryD2SourcePriorOlderInterveningCurrentSame{0};
  std::atomic<std::uint64_t> renderPassShortReentryD2SourceMixedInvalid{0};
  std::atomic<std::uint64_t> renderPassShortReentryCloseFinal{0};
  std::atomic<std::uint64_t> renderPassShortReentryCloseRtChange{0};
  std::atomic<std::uint64_t> renderPassShortReentryCloseHazard{0};
  std::atomic<std::uint64_t> renderPassShortReentryCloseClear{0};
  std::atomic<std::uint64_t> renderPassShortReentryCloseSurfaceCopy{0};
  std::atomic<std::uint64_t> renderPassShortReentryCloseStretchRect{0};
  std::atomic<std::uint64_t> renderPassShortReentryCloseReadback{0};
  std::atomic<std::uint64_t> renderPassShortReentryCloseColorFill{0};
  std::atomic<std::uint64_t> renderPassShortReentryClosePresent{0};
  std::atomic<std::uint64_t> renderPassShortReentryClosePresentAcquire{0};
  std::atomic<std::uint64_t> renderPassShortReentryCloseTile{0};
  std::atomic<std::uint64_t> renderPassShortReentryCloseOrdered{0};
  std::atomic<std::uint64_t> renderPassShortReentryCloseMissing{0};
  std::atomic<std::uint64_t> renderPassShortReentryClearOpenTargetCount{0};
  std::atomic<std::uint64_t>
      renderPassShortReentryClearOpenTargetPriorStoreBytes{0};
  std::atomic<std::uint64_t>
      renderPassShortReentryClearOpenTargetCurrentLoadBytes{0};
  std::atomic<std::uint64_t>
      renderPassShortReentryClearOpenNaturalCrossCount{0};
  std::atomic<std::uint64_t>
      renderPassShortReentryClearOpenNaturalCrossPriorStoreBytes{0};
  std::atomic<std::uint64_t>
      renderPassShortReentryClearOpenNaturalCrossCurrentLoadBytes{0};
  std::atomic<std::uint64_t> renderPassCloseLedgerRecorded{0};
  std::atomic<std::uint64_t> renderPassCloseLedgerMissing{0};
  std::atomic<std::uint64_t> renderPassCloseLedgerTerminalAdjacent{0};
  std::atomic<std::uint64_t> renderPassCloseLedgerTerminalNonAdjacent{0};
  std::atomic<std::uint64_t>
      renderPassCloseLedgerTerminalNotReopenedBeforePresent{0};
  std::atomic<std::uint64_t> renderPassFinalCloseLedgerRecorded{0};
  std::atomic<std::uint64_t> renderPassFinalCloseLedgerMissing{0};
  std::atomic<std::uint64_t> renderPassFinalCloseLedgerTerminalAdjacent{0};
  std::atomic<std::uint64_t> renderPassFinalCloseLedgerTerminalNonAdjacent{0};
  std::atomic<std::uint64_t>
      renderPassFinalCloseLedgerTerminalNotReopenedBeforePresent{0};
  std::atomic<std::uint64_t> renderPassTransitionRtChangeSameDepth{0};
  std::atomic<std::uint64_t> renderPassTransitionSameRtDepthChange{0};
  std::atomic<std::uint64_t> renderPassTransitionRtDepthChange{0};
  std::atomic<std::uint64_t> renderPassColorProofAllowNextClear{0};
  std::atomic<std::uint64_t> renderPassColorProofAllowDeadNoPresent{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockNullColor{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockNoLookahead{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockDrawTarget{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockTextureSample{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockSurfaceCopy{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockStretchRect{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockReadback{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockColorFill{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockMsaaResolve{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockPresent{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockDeadNoPresentDisabled{0};
  std::atomic<std::uint64_t> renderPassColorProofBlockClearMismatch{0};
  std::atomic<std::uint64_t> renderPassDepthProofAllowNextClear{0};
  std::atomic<std::uint64_t> renderPassDepthProofAllowDeadNoPresent{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockNullDepth{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockNoLookahead{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockMsaaResolve{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockDrawDepth{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockShadowSample{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockSurfaceCopy{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockStretchRect{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockReadback{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockColorFill{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockDepthResolve{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockPresent{0};
  std::atomic<std::uint64_t> renderPassDepthProofBlockClearMismatch{0};
  std::atomic<std::uint64_t> renderPassNoLookaheadEmpty{0};
  std::atomic<std::uint64_t> renderPassNoLookaheadInvalid{0};
  std::atomic<std::uint64_t> renderPassNoLookaheadSuffixExhausted{0};
  std::atomic<std::uint64_t> renderPassNoLookaheadStorageTruncated{0};
  std::atomic<std::uint64_t> renderPassLateStoreUnknownColor{0};
  std::atomic<std::uint64_t> renderPassLateStoreUnknownDepth{0};
  std::atomic<std::uint64_t> renderPassLateStoreUnknownStencil{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveClearColor{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveClearDepth{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveClearStencil{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveStoreClearMismatch{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveStoreDraw{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveStoreSample{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveStoreReadback{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveStoreCopy{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveStoreResolve{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveStorePresent{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveStoreIncompatibleClose{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveStoreDrain{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveStoreFinalize{0};
  std::atomic<std::uint64_t> renderPassLateStoreResolveStoreError{0};
  std::atomic<std::uint64_t> commandBufferCreateCpuNs{0};
  std::atomic<std::uint64_t> commandBufferCreateCpuMaxNs{0};
  std::atomic<std::uint64_t> commandBufferCommitCpuNs{0};
  std::atomic<std::uint64_t> commandBufferCommitCpuMaxNs{0};
  // Command-chunk boundary B2 — commit_chunk bridge-call latency
  // (countBridgeCommitLatencyNs). This is broader than the bridge ABI
  // crossing: it includes unix-side import/replay/queue-submit work, but
  // excludes asynchronous encode and GPU work after commit_chunk returns.
  std::atomic<std::uint64_t> bridgeCommitLatencyNs{0};
  std::atomic<std::uint64_t> bridgeCommitLatencyMaxNs{0};
  // Retired importer phase columns are kept at zero for stable perf output.
  // The raw-enqueue phase columns are retired; the canonical offload counters
  // beginning at offloadReplayCpuNs remain live.
  std::atomic<std::uint64_t> offloadReplayCpuNs{0};
  std::atomic<std::uint64_t> offloadReplayCpuMaxNs{0};
  std::atomic<std::uint64_t> offloadReplayQueueDepthSamples{0};
  std::atomic<std::uint64_t> offloadReplayQueueDepthTotal{0};
  std::atomic<std::uint64_t> offloadReplayQueueDepthMax{0};
  std::atomic<std::uint64_t> offloadReplayQueueDepthGt1{0};
  std::atomic<std::uint64_t> offloadReplayQueueDepthGt2{0};
  std::atomic<std::uint64_t> offloadReplayQueueDepthGt4{0};
  // Drain-fence prologue (drainDeferredReplay).
  std::atomic<std::uint64_t> offloadDrainFenceWaits{0};
  std::atomic<std::uint64_t> offloadDrainFenceWaitNs{0};
  std::atomic<std::uint64_t> offloadDrainWaitCurrent{0};
  std::atomic<std::uint64_t> offloadPushWaitCurrent{0};
  std::atomic<std::uint64_t> offloadReplayInflightRaw{0};
  std::atomic<std::uint64_t> offloadReplayStage{0};
  // Offload backpressure attribution: app-thread commit wall (entry to
  // offload-branch return, incl. push/ordinal waits), producer push waits
  // against the bounded raw queue, and worker pop-idle time.
  std::atomic<std::uint64_t> offloadCommitAppNs{0};
  // Heavy opt-in phase split of the synchronous half of commit_chunk
  // (DXMT9_PERF_COMMIT_CHUNK_PHASE_SPLIT). offloadCommitAppNs is one clock pair
  // around the whole call; these five decompose it. presentWait is separated
  // deliberately because it is a blocking wait the parent timer includes, so
  // leaving it lumped makes the CPU terms look larger than they are.
  std::atomic<std::uint64_t> commitChunkPhaseCalls{0};
  std::atomic<std::uint64_t> commitChunkPhasePrepareNs{0};
  std::atomic<std::uint64_t> commitChunkPhaseImportNs{0};
  std::atomic<std::uint64_t> commitChunkPhaseMarkNs{0};
  std::atomic<std::uint64_t> commitChunkPhaseMarkLockNs{0};
  // Sub-phase split of the mark phase (see dxmt9_perf_counters.hpp for the
  // owner mapping): PE-side handle-dedup loop, the upperDevice mark/capture
  // call, and the buffer-snapshot sort, plus per-call handle/buffer counts.
  std::atomic<std::uint64_t> commitChunkPhaseMarkDedupNs{0};
  std::atomic<std::uint64_t> commitChunkPhaseMarkCoreNs{0};
  std::atomic<std::uint64_t> commitChunkPhaseMarkSortNs{0};
  std::atomic<std::uint64_t> commitChunkPhaseMarkHandles{0};
  std::atomic<std::uint64_t> commitChunkPhaseMarkBuffers{0};
  std::atomic<std::uint64_t> resourceMarkOverlapIngressEntries{0};
  std::atomic<std::uint64_t> resourceMarkOverlapPublishEntries{0};
  std::atomic<std::uint64_t> resourceMarkOverlapUnique{0};
  std::atomic<std::uint64_t> resourceMarkOverlapIngressDuplicates{0};
  std::atomic<std::uint64_t> resourceMarkOverlapPublishDuplicates{0};
  std::atomic<std::uint64_t> resourceMarkOverlapCovered{0};
  std::atomic<std::uint64_t> resourceMarkOverlapStale{0};
  std::atomic<std::uint64_t> resourceMarkOverlapNoIngress{0};
  std::atomic<std::uint64_t> resourceMarkOverlapCollisionProbes{0};
  std::atomic<std::uint64_t> resourceMarkOverlapOverflow{0};
  std::atomic<std::uint64_t> commitChunkPhaseEnqueueNs{0};
  std::atomic<std::uint64_t> commitChunkPhasePresentWaitNs{0};
  // R-BACK-43.6 frozen-ticket re-stamp protocol
  // (`restampIfTicketAdvancedLocked`, src/dxmt9/dxmt9_command_queue.cpp). The
  // window it closes is model-checked but was unmeasured in the wild: `checks`
  // counts every frozen-ticket re-read, `fires` the subset where the ticket
  // had actually moved and the stamp loop was replayed. `fires/checks` is how
  // often a concurrent publish really lands inside a lock-free mark window.
  std::atomic<std::uint64_t> markTicketRestampChecks{0};
  std::atomic<std::uint64_t> markTicketRestampFires{0};
  std::atomic<std::uint64_t> offloadPushBackpressureWaits{0};
  std::atomic<std::uint64_t> offloadPushBackpressureWaitNs{0};
  std::atomic<std::uint64_t> offloadWorkerIdleWaitNs{0};
  // R-BACK-44.3 — worker-side application of Managed buffer mutation tasks.
  // `CopyForwardBytes` is what the untouched region cost (pool shadow -> leased
  // backing) and `PatchBytes` what the app actually wrote, so the ratio sizes
  // how much of the old full-buffer upload the staged-dirty-span split removed.
  std::atomic<std::uint64_t> offloadBufferMutationApplied{0};
  std::atomic<std::uint64_t> offloadBufferMutationApplyNs{0};
  std::atomic<std::uint64_t> offloadBufferMutationApplyMaxNs{0};
  std::atomic<std::uint64_t> offloadBufferMutationCopyForwardBytes{0};
  std::atomic<std::uint64_t> offloadBufferMutationPatchBytes{0};
  std::atomic<std::uint64_t> offloadBufferMutationDiscarded{0};
  std::atomic<std::uint64_t> completionEnqueueSamples{0};
  std::atomic<std::uint64_t> completionEnqueuePendingDepthMax{0};
  std::atomic<std::uint64_t> completionEnqueueWhileWaiting{0};
  std::atomic<std::uint64_t> completionEnqueueWhileWaitingPresent{0};
  std::atomic<std::uint64_t> completionWaits{0};
  std::atomic<std::uint64_t> completionWaitNs{0};
  std::atomic<std::uint64_t> completionWaitMaxNs{0};
  std::atomic<std::uint64_t> completionWaitWithEnqueue{0};
  std::atomic<std::uint64_t> completionWaitWithEnqueueNs{0};
  std::atomic<std::uint64_t> completionWaitWithoutEnqueue{0};
  std::atomic<std::uint64_t> completionWaitWithoutEnqueueNs{0};
  std::atomic<std::uint64_t> completionPresentWaitWithEnqueue{0};
  std::atomic<std::uint64_t> completionPresentWaitWithEnqueueNs{0};
  std::atomic<std::uint64_t> completionPresentWaitWithoutEnqueue{0};
  std::atomic<std::uint64_t> completionPresentWaitWithoutEnqueueNs{0};
  std::atomic<std::uint64_t> completionWaitEnqueuesDuringWait{0};
  std::atomic<std::uint64_t> completionWaitEnqueuesDuringWaitMax{0};
  std::atomic<std::uint64_t> completionSignalDelay{0};
  std::atomic<std::uint64_t> completionSignalDelayNs{0};
  std::atomic<std::uint64_t> completionWaitCommitChunkEntries{0};
  std::atomic<std::uint64_t> completionWaitCommitChunkReplayStarts{0};
  std::atomic<std::uint64_t> completionWaitCommitChunkReplayEnds{0};
  std::atomic<std::uint64_t> completionWaitCommitChunkReplayCpuNs{0};
  std::atomic<std::uint64_t> completionWaitCommitChunkReplayCpuMaxNs{0};
  std::atomic<std::uint64_t> completionWaitCommitPublishes{0};
  std::atomic<std::uint64_t> completionWaitEncodeDequeues{0};
  std::atomic<std::uint64_t> completionWaitCommandBufferCommits{0};
  std::atomic<std::uint64_t> completionWaitStagePublishToEncodeDequeue{0};
  std::atomic<std::uint64_t> completionWaitStagePublishToEncodeDequeueNs{0};
  std::atomic<std::uint64_t> completionWaitStagePublishToEncodeDequeueMaxNs{0};
  std::atomic<std::uint64_t> completionWaitStageEncodeDequeueToCommandBufferCommit{0};
  std::atomic<std::uint64_t> completionWaitStageEncodeDequeueToCommandBufferCommitNs{0};
  std::atomic<std::uint64_t> completionWaitStageEncodeDequeueToCommandBufferCommitMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitChunkEntry{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitChunkEntryNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitChunkEntryMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitChunkReplayStart{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitChunkReplayStartNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitChunkReplayStartMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitChunkReplayEnd{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitChunkReplayEndNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitChunkReplayEndMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitPublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitPublishNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommitPublishMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkEntriesBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkEntriesBeforePublishMax{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkReplayStartsBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkReplayStartsBeforePublishMax{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkReplayEndsBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkReplayEndsBeforePublishMax{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkCompletedReplayCpuBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkCompletedReplayCpuBeforePublishNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkCompletedReplayCpuBeforePublishMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkActiveReplayCpuBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkActiveReplayCpuBeforePublishNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkActiveReplayCpuBeforePublishMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkInterReplayGapBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkInterReplayGapBeforePublishNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkInterReplayGapBeforePublishMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitPublishWaitBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitPublishWaitBeforePublishNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitPublishWaitBeforePublishMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitPublishOnBeforePublishCpu{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitPublishOnBeforePublishCpuNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitPublishOnBeforePublishCpuMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkShapeSamplesBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkRecordsBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkRecordsBeforePublishMax{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkChunksWithDrawBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkChunksWithPresentBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkChunksStateConstOnlyBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkChunksNoDrawNoPresentBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkDrawRecordsBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkConstRecordsBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkApplyStateRecordsBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkClearRecordsBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkPresentRecordsBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkSurfaceRecordsBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkQueryRecordsBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueCommitChunkOtherRecordsBeforePublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotSamples{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotCommands{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotCommandsMax{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotDrawRunCommands{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotDrawItems{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotDrawItemsMax{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotNonDrawCommands{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPayloadBytes{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPayloadBytesMax{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPresentCommands{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPrePresentCommands{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPrePresentCommandsMax{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPrePresentDrawRunCommands{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPrePresentDrawItems{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPrePresentDrawItemsMax{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPrePresentNonDrawCommands{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPrePresentPayloadBytes{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPrePresentPayloadBytesMax{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPostPresentCommands{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPresentTailSlots{0};
  std::atomic<std::uint64_t> completionNoEnqueueFirstPublishSlotPresentNonTailSlots{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToEncodeDequeue{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToEncodeDequeueNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToEncodeDequeueMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommandBufferCommit{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommandBufferCommitNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToCommandBufferCommitMaxNs{0};
  std::atomic<std::uint64_t> encodeDequeueReadyDepthSamples{0};
  std::atomic<std::uint64_t> encodeDequeueReadyDepthTotal{0};
  std::atomic<std::uint64_t> encodeDequeueReadyDepthMax{0};
  std::atomic<std::uint64_t> encodeDequeueReadyDepthGt1{0};
  std::atomic<std::uint64_t> encodeDequeueReadyDepthGt2{0};
  std::atomic<std::uint64_t> encodeDequeueReadyDepthGt4{0};
  std::atomic<std::uint64_t> completionNoEnqueueStageCommitEntryToPublish{0};
  std::atomic<std::uint64_t> completionNoEnqueueStageCommitEntryToPublishNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueStageCommitEntryToPublishMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueStagePublishToEncodeDequeue{0};
  std::atomic<std::uint64_t> completionNoEnqueueStagePublishToEncodeDequeueNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueStagePublishToEncodeDequeueMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueStageEncodeDequeueToCommandBufferCommit{0};
  std::atomic<std::uint64_t> completionNoEnqueueStageEncodeDequeueToCommandBufferCommitNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueStageEncodeDequeueToCommandBufferCommitMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToNextEnqueue{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToNextEnqueueNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToNextEnqueueMaxNs{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToNextPresentEnqueue{0};
  std::atomic<std::uint64_t> completionNoEnqueueWaitToNextPresentEnqueueNs{0};
  std::atomic<std::uint64_t> completionDequeueSamples{0};
  std::atomic<std::uint64_t> completionDequeueAgeNs{0};
  std::atomic<std::uint64_t> completionDequeueAgeMaxNs{0};
  std::atomic<std::uint64_t> completionPendingDepthMax{0};
  std::atomic<std::uint64_t> completionDequeueStatusNotEnqueued{0};
  std::atomic<std::uint64_t> completionDequeueStatusEnqueued{0};
  std::atomic<std::uint64_t> completionDequeueStatusCommitted{0};
  std::atomic<std::uint64_t> completionDequeueStatusScheduled{0};
  std::atomic<std::uint64_t> completionDequeueStatusCompleted{0};
  std::atomic<std::uint64_t> completionDequeueStatusError{0};
  std::atomic<std::uint64_t> completionDequeueStatusUnknown{0};
  std::atomic<std::uint64_t> completionWaitStatusNotEnqueued{0};
  std::atomic<std::uint64_t> completionWaitStatusNotEnqueuedNs{0};
  std::atomic<std::uint64_t> completionWaitStatusEnqueued{0};
  std::atomic<std::uint64_t> completionWaitStatusEnqueuedNs{0};
  std::atomic<std::uint64_t> completionWaitStatusCommitted{0};
  std::atomic<std::uint64_t> completionWaitStatusCommittedNs{0};
  std::atomic<std::uint64_t> completionWaitStatusScheduled{0};
  std::atomic<std::uint64_t> completionWaitStatusScheduledNs{0};
  std::atomic<std::uint64_t> completionWaitStatusUnknown{0};
  std::atomic<std::uint64_t> completionWaitStatusUnknownNs{0};
  std::atomic<std::uint64_t> completionPresentWaits{0};
  std::atomic<std::uint64_t> completionPresentWaitNs{0};
  std::atomic<std::uint64_t> completionPresentWaitMaxNs{0};
  std::atomic<std::uint64_t> completionDrawWaits{0};
  std::atomic<std::uint64_t> completionDrawWaitNs{0};
  std::atomic<std::uint64_t> completionDrawWaitMaxNs{0};
  std::atomic<std::uint64_t> completionBlitWaits{0};
  std::atomic<std::uint64_t> completionBlitWaitNs{0};
  std::atomic<std::uint64_t> completionBlitWaitMaxNs{0};
  std::atomic<std::uint64_t> completionPresentOnlyWaits{0};
  std::atomic<std::uint64_t> completionPresentOnlyWaitNs{0};
  std::atomic<std::uint64_t> completionPresentOnlyWaitMaxNs{0};
  std::atomic<std::uint64_t> completionDrawPresentWaits{0};
  std::atomic<std::uint64_t> completionDrawPresentWaitNs{0};
  std::atomic<std::uint64_t> completionDrawPresentWaitMaxNs{0};
  std::atomic<std::uint64_t> completionDrawStretchWaits{0};
  std::atomic<std::uint64_t> completionDrawStretchWaitNs{0};
  std::atomic<std::uint64_t> completionDrawStretchWaitMaxNs{0};
  std::atomic<std::uint64_t> completionStretchWaits{0};
  std::atomic<std::uint64_t> completionStretchWaitNs{0};
  std::atomic<std::uint64_t> completionStretchWaitMaxNs{0};
  std::atomic<std::uint64_t> completionBlitOnlyWaits{0};
  std::atomic<std::uint64_t> completionBlitOnlyWaitNs{0};
  std::atomic<std::uint64_t> completionBlitOnlyWaitMaxNs{0};
  std::atomic<std::uint64_t> completionOtherWaits{0};
  std::atomic<std::uint64_t> completionOtherWaitNs{0};
  std::atomic<std::uint64_t> completionOtherWaitMaxNs{0};
  std::atomic<std::uint64_t> syncWaits{0};
  std::atomic<std::uint64_t> syncWaitNs{0};
  std::atomic<std::uint64_t> syncWaitMaxNs{0};
  std::atomic<std::uint64_t> queueWriterWaits{0};
  std::atomic<std::uint64_t> queueWriterWaitNs{0};
  std::atomic<std::uint64_t> queueWriterWaitMaxNs{0};
  std::atomic<std::uint64_t> queueCommitWaits{0};
  std::atomic<std::uint64_t> queueCommitWaitNs{0};
  std::atomic<std::uint64_t> queueCommitWaitMaxNs{0};
  std::atomic<std::uint64_t> queueSequenceWaits{0};
  std::atomic<std::uint64_t> queueSequenceWaitNs{0};
  std::atomic<std::uint64_t> queueSequenceWaitMaxNs{0};
  std::atomic<std::uint64_t> cpuReadyTapeResidentSources{0};
  std::atomic<std::uint64_t> cpuReadyTapeResidentSourcesPeak{0};
  std::atomic<std::uint64_t> cpuReadyTapeResidentPages{0};
  std::atomic<std::uint64_t> cpuReadyTapeResidentPagesPeak{0};
  std::atomic<std::uint64_t> cpuReadyTapeReadyEntries{0};
  std::atomic<std::uint64_t> cpuReadyTapeReadyEntriesPeak{0};
  std::atomic<std::uint64_t> cpuReadyTapeAdmissionCloses{0};
  std::atomic<std::uint64_t> cpuReadyTapeAdmissionReopens{0};
  std::atomic<std::uint64_t> cpuReadyTapeWrapPaddingPages{0};
  std::atomic<std::uint64_t> cpuReadyTapeAdmissionWaits{0};
  std::atomic<std::uint64_t> cpuReadyTapeAdmissionWaitNs{0};
  std::atomic<std::uint64_t> cpuReadyTapeAdmissionWaitMaxNs{0};
  std::atomic<std::uint64_t> cpuReadyTapeLegacyOversizeBypass{0};
  std::atomic<std::uint64_t> cpuReadyTapeReclaimWakeups{0};
  std::atomic<std::uint64_t> cpuReadySupplyLegacyReplayEntryToPublish{0};
  std::atomic<std::uint64_t> cpuReadySupplyLegacyReplayEntryToPublishNs{0};
  std::atomic<std::uint64_t> cpuReadySupplyLegacyReplayEntryToPublishMaxNs{0};
  PercentileRing cpuReadySupplyLegacyReplayEntryToPublishRing;
  std::atomic<std::uint64_t> cpuReadySupplyLegacyPublishToDequeue{0};
  std::atomic<std::uint64_t> cpuReadySupplyLegacyPublishToDequeueNs{0};
  std::atomic<std::uint64_t> cpuReadySupplyLegacyPublishToDequeueMaxNs{0};
  PercentileRing cpuReadySupplyLegacyPublishToDequeueRing;
  std::atomic<std::uint64_t> cpuReadySupplyArenaReplayEntryToPublish{0};
  std::atomic<std::uint64_t> cpuReadySupplyArenaReplayEntryToPublishNs{0};
  std::atomic<std::uint64_t> cpuReadySupplyArenaReplayEntryToPublishMaxNs{0};
  PercentileRing cpuReadySupplyArenaReplayEntryToPublishRing;
  std::atomic<std::uint64_t> cpuReadySupplyArenaPublishToDequeue{0};
  std::atomic<std::uint64_t> cpuReadySupplyArenaPublishToDequeueNs{0};
  std::atomic<std::uint64_t> cpuReadySupplyArenaPublishToDequeueMaxNs{0};
  PercentileRing cpuReadySupplyArenaPublishToDequeueRing;
  std::atomic<std::uint64_t> cpuReadySupplyAttributionMisses{0};
  std::atomic<std::uint64_t> cpuReadySupplyLegacyReplayEntryMisses{0};
  std::atomic<std::uint64_t> cpuReadySupplyLegacyPublishToDequeueMisses{0};
  std::atomic<std::uint64_t> cpuReadySupplyArenaReplayEntryMisses{0};
  std::atomic<std::uint64_t> cpuReadySupplyArenaPublishToDequeueMisses{0};
  std::atomic<std::uint64_t> cpuReadySupplyLedgerOverflows{0};
  std::atomic<std::uint64_t> mapBufferCalls{0};
  std::atomic<std::uint64_t> mapBufferWaitSeq{0};
  std::atomic<std::uint64_t> mapBufferNoWaitSeq{0};
  std::atomic<std::uint64_t> mapBufferTotalNs{0};
  std::atomic<std::uint64_t> mapBufferTotalMaxNs{0};
  std::atomic<std::uint64_t> mapBufferMutexWaitNs{0};
  std::atomic<std::uint64_t> mapBufferMutexWaitMaxNs{0};
  std::atomic<std::uint64_t> mapBufferWaitNs{0};
  std::atomic<std::uint64_t> mapBufferWaitMaxNs{0};
  std::atomic<std::uint64_t> mapBufferDiscard{0};
  std::atomic<std::uint64_t> mapBufferNoOverwrite{0};
  std::atomic<std::uint64_t> mapBufferReadOnly{0};
  std::atomic<std::uint64_t> mapBufferPlain{0};
  std::atomic<std::uint64_t> managedBufferUploads{0};
  std::atomic<std::uint64_t> managedBufferUploadBytes{0};
  std::atomic<std::uint64_t> managedBufferBackingInPlace{0};
  std::atomic<std::uint64_t> managedBufferBackingReuse{0};
  std::atomic<std::uint64_t> managedBufferBackingFresh{0};
  std::atomic<std::uint64_t> presentBoundaryApplied{0};
  std::atomic<std::uint64_t> presentBoundarySkipped{0};
  std::atomic<std::uint64_t> presentBoundaryDeferred{0};
  std::atomic<std::uint64_t> presentBoundaryDeferredWaits{0};
  std::atomic<std::uint64_t> presentBoundaryWaits{0};
  std::atomic<std::uint64_t> presentBoundaryWaitNs{0};
  std::atomic<std::uint64_t> presentBoundaryWaitMaxNs{0};
  std::atomic<std::uint64_t> presentOrdinalBoundaryWaits{0};
  std::atomic<std::uint64_t> presentOrdinalBoundaryWaitNs{0};
  std::atomic<std::uint64_t> completedPresentOrdinal{0};
  std::atomic<std::uint64_t> presentEncoded{0};
  std::atomic<std::uint64_t> processMemorySamples{0};
  std::atomic<std::uint64_t> processMemoryQueryFailures{0};
  std::atomic<std::uint64_t> processMemoryRssBytes{0};
  std::atomic<std::uint64_t> processMemoryRssPeakBytes{0};
  std::atomic<std::uint64_t> processMemoryVmBytes{0};
  std::atomic<std::uint64_t> processMemoryVmPeakBytes{0};
  std::atomic<std::uint64_t> processMemoryPhysicalFootprintBytes{0};
  std::atomic<std::uint64_t> processMemoryPhysicalFootprintPeakBytes{0};
  std::atomic<std::uint64_t> processMemoryLow4MappedBytes{0};
  std::atomic<std::uint64_t> processMemoryLow4MappedPeakBytes{0};
  std::atomic<std::uint64_t> processMemoryLow4LargestGapBytes{0};
  std::atomic<std::uint64_t> processMemoryLow4LargestGapMinBytes{0};
  std::atomic<std::uint64_t> presentSkipped{0};
  std::atomic<std::uint64_t> presentFullscreen{0};
  std::atomic<std::uint64_t> presentSourceSelections{0};
  std::atomic<std::uint64_t> presentSourceExplicit{0};
  std::atomic<std::uint64_t> presentSourceCurrentBackBuffer{0};
  std::atomic<std::uint64_t> presentSourceChecks{0};
  std::atomic<std::uint64_t> presentSourceValid{0};
  std::atomic<std::uint64_t> presentSourceMissingSurface{0};
  std::atomic<std::uint64_t> presentSourceMissingTexture{0};
  std::atomic<std::uint64_t> presentSourceResolve{0};
  std::atomic<std::uint64_t> presentSourceInvalidSize{0};
  std::atomic<std::uint64_t> presentSourceWidth{0};
  std::atomic<std::uint64_t> presentSourceHeight{0};
  std::atomic<std::uint64_t> presentSourceFormat{0};
  std::atomic<std::uint64_t> presentSourceSampleCount{0};
  std::atomic<std::uint64_t> presentSourceHandle{0};
  std::atomic<std::uint64_t> presentSourceTextureHandle{0};
  std::atomic<std::uint64_t> presentPass{0};
  std::atomic<std::uint64_t> presentPassSrcWidth{0};
  std::atomic<std::uint64_t> presentPassSrcHeight{0};
  std::atomic<std::uint64_t> presentPassDstWidth{0};
  std::atomic<std::uint64_t> presentPassDstHeight{0};
  std::atomic<std::uint64_t> presentPassDstMaxWidth{0};
  std::atomic<std::uint64_t> presentPassDstMaxHeight{0};
  std::atomic<std::uint64_t> presentScheduleRequestedSync{0};
  std::atomic<std::uint64_t> presentScheduleRequestedImmediate{0};
  std::atomic<std::uint64_t> presentScheduleAfterMinimumDuration{0};
  std::atomic<std::uint64_t> presentScheduleImmediate{0};
  std::atomic<std::uint64_t> presentMinimumDurationNs{0};
  std::atomic<std::uint64_t> presentMinimumDurationMaxNs{0};
  std::atomic<std::uint64_t> presentAcquireWaits{0};
  std::atomic<std::uint64_t> presentAcquireWaitNs{0};
  std::atomic<std::uint64_t> presentAcquireWaitMaxNs{0};
  std::atomic<std::uint64_t> presentAcquireSlowWaits{0};
  std::atomic<std::uint64_t> presentAsyncAcquireRequests{0};
  std::atomic<std::uint64_t> presentAsyncAcquireIssued{0};
  std::atomic<std::uint64_t> presentAsyncAcquireFallbacks{0};
  std::atomic<std::uint64_t> presentAsyncAcquireWaits{0};
  std::atomic<std::uint64_t> presentAsyncAcquireWaitNs{0};
  std::atomic<std::uint64_t> presentAsyncAcquireWaitMaxNs{0};
  std::atomic<std::uint64_t> presentAsyncAcquireSlowWaits{0};
  std::atomic<std::uint64_t> presentTokenWaits{0};
  std::atomic<std::uint64_t> presentTokenWaitNs{0};
  std::atomic<std::uint64_t> presentTokenWaitMaxNs{0};
  std::atomic<std::uint64_t> presentTokenSlowWaits{0};
  std::atomic<std::uint64_t> presentPreAcquireRequests{0};
  std::atomic<std::uint64_t> presentPreAcquireHits{0};
  std::atomic<std::uint64_t> presentPreAcquireMisses{0};
  std::atomic<std::uint64_t> presentPreAcquireWaitNs{0};
  std::atomic<std::uint64_t> presentPreAcquireWaitMaxNs{0};
  std::atomic<std::uint64_t> presentSetPropsWaits{0};
  std::atomic<std::uint64_t> presentSetPropsWaitNs{0};
  // R-BACK-39.2 (Task B11, L1 subset) — frame-graph observe-path gauges.
  // Wired from the FrameGraphBackend observe path (framegraph_backend.cpp):
  // built/coalesced/dead/memoryless reflect the FrameGraph + OptimizerStats
  // that runOptimizer produces per observed chunk; dagDumpsWritten counts
  // observe invocations that ran the build+optimize export side-channel.
  // L2/L3 / on-device counters (framegraph_icb_*,
  // framegraph_virtual_attachment_misclassification_stale_persistent) are
  // DEFERRED — they have no L1 callsite and would trip the callsite audit.
  std::atomic<std::uint64_t> framegraphPassesBuilt{0};
  std::atomic<std::uint64_t> framegraphPassesCoalesced{0};
  std::atomic<std::uint64_t> framegraphPassesDead{0};
  std::atomic<std::uint64_t> framegraphResourcesMemoryless{0};
  std::atomic<std::uint64_t> framegraphDagDumpsWritten{0};
  std::atomic<std::uint64_t> framegraphDceDropped{0};
  std::atomic<std::uint64_t> framegraphDcePreservedUnprovable{0};
  std::atomic<std::uint64_t> framegraphDceCrossChunkProofResources{0};
  std::atomic<std::uint64_t> framegraphDceReplayCommandsOmitted{0};
  std::atomic<std::uint64_t> framegraphDceLookaheadPrefixes{0};
  std::atomic<std::uint64_t> framegraphDceLookaheadPrefixCommands{0};
  std::atomic<std::uint64_t> framegraphDceLookaheadSelected{0};
  std::atomic<std::uint64_t> framegraphDceLookaheadFailOpen{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnMerged{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnBlockedCycle{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnSecondNonDraw{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnNonRenderIntervener{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnMissingInvariant{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnDependencyKept{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnMoveBefore{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnMoveAfter{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnNonDrawIntervener{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnSemanticIntervener{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnCommandlessIntervener{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnCommandless{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnLegacyCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnArenaCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnUnknownCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnIdentityKnownCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnIdentityMissingCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackSources{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackMerged{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackInvalidPlanSources{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackInvalidPlanCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackInvalidPlanMerged{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackLiveSetMismatchSources{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackLiveSetMismatchCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackLiveSetMismatchMerged{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackDuplicateCommandSources{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackDuplicateCommandCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackDuplicateCommandMerged{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackMovedHeadUnprovedSources{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackMovedHeadUnprovedCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFrontierRollbackMovedHeadUnprovedMerged{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFinalInvalidSources{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFinalInvalidCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFinalInvalidMerged{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFinalNaturalOrderSources{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFinalNaturalOrderCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFinalNaturalOrderMerged{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFinalReorderedActivatedSources{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFinalReorderedActivatedCandidates{0};
  std::atomic<std::uint64_t> framegraphSourceLocalReturnFinalReorderedActivatedMerged{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSnapshotAbsent{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSnapshotIncomplete{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedApplyApplied{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedApplyInvalid{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedApplyIncomplete{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedApplyOverflow{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedAppliedButUnmerged{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedPassCoalesceBlockedCycle{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedPassCoalesceSecondNonDraw{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedMovedHeadProved{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedFallbackMovedHeadUnproved{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedFallbackInvalidPlan{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedFallbackLiveSetMismatch{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedFallbackDuplicateCommand{0};
  std::atomic<std::uint64_t> framegraphActiveRenderSeedReplayActivated{0};
  // Sliding rings (R-BENCH-1.2): 64-sample percentile windows paired with the
  // *_max_ms counters above. Used to emit P50/P95/P99 in the shutdown report
  // so regression detection isn't outlier-driven by a single GC pause.
  PercentileRing submitDrawCpuRing;
  PercentileRing gpuCommandBufferTimeRing;
  PercentileRing renderEncoderGpuTimeRing;
  PercentileRing encodeChunkCpuRing;
  PercentileRing encodeDrawCpuRing;
  PercentileRing encodeDrawPipelineLookupCpuRing;
  PercentileRing shaderVariantKeyHashCpuRing;
  PercentileRing encodeDrawUniformBuildCpuRing;
  PercentileRing encodeDrawFvfDecodeCpuRing;
  PercentileRing encodeDrawStreamBindCpuRing;
  PercentileRing encodeDrawIssueCpuRing;
  PercentileRing transientUploadCpuRing;
  PercentileRing d3d9BufferLockRing;
  PercentileRing d3d9BufferLockShadowAllocRing;
  PercentileRing d3d9BufferLockShadowCopyRing;
  PercentileRing d3d9BufferUnlockCpuRing;
  PercentileRing commandBufferCreateCpuRing;
  PercentileRing commandBufferCommitCpuRing;
  PercentileRing submitPresentCpuRing;
  PercentileRing submitPresentAcquireCpuRing;
  PercentileRing submitPresentCommitCpuRing;
  PercentileRing submitPresentBoundaryCpuRing;
  PercentileRing prepareSlotForPublishCpuRing;
  PercentileRing prepareSlotResourceMarkCpuRing;
  PercentileRing chunkPublishSlotResidencyRing;
  PercentileRing chunkPublishSlotResidencyPresentRing;
  PercentileRing chunkPublishSlotResidencyNonPresentRing;
  PercentileRing chunkPublishPresentPrePresentOpportunityResidencyRing;
  PercentileRing encodeSlotPsoPrefetchCpuRing;
  PercentileRing encodeSlotPsoPrefetchStateCopyCpuRing;
  PercentileRing encodeSlotPsoPrefetchDepthLookupCpuRing;
  PercentileRing encodeSlotPsoPrefetchTileSelectCpuRing;
  PercentileRing encodeSlotPsoPrefetchTileBaseLookupCpuRing;
  PercentileRing encodeSlotPsoPrefetchTileDrawLookupCpuRing;
  PercentileRing encodeSlotPsoPrefetchArgbufSelectCpuRing;
  PercentileRing encodeSlotPsoPrefetchDrawLookupCpuRing;
  // Historical boundary B2 — paired with bridgeCommitLatency*Ns above.
  PercentileRing bridgeCommitLatencyRing;
  PercentileRing offloadReplayCpuRing;
  PercentileRing completionWaitCommitChunkReplayCpuRing;
  PercentileRing completionWaitStagePublishToEncodeDequeueRing;
  PercentileRing completionWaitStageEncodeDequeueToCommandBufferCommitRing;
  PercentileRing completionDequeueAgeRing;
  PercentileRing completionNoEnqueueWaitToCommitChunkEntryRing;
  PercentileRing completionNoEnqueueWaitToCommitChunkReplayStartRing;
  PercentileRing completionNoEnqueueWaitToCommitChunkReplayEndRing;
  PercentileRing completionNoEnqueueWaitToCommitPublishRing;
  PercentileRing completionNoEnqueueCommitChunkEntriesBeforePublishRing;
  PercentileRing completionNoEnqueueCommitChunkReplayStartsBeforePublishRing;
  PercentileRing completionNoEnqueueCommitChunkReplayEndsBeforePublishRing;
  PercentileRing completionNoEnqueueCommitChunkCompletedReplayCpuBeforePublishRing;
  PercentileRing completionNoEnqueueCommitChunkActiveReplayCpuBeforePublishRing;
  PercentileRing completionNoEnqueueCommitChunkInterReplayGapBeforePublishRing;
  PercentileRing completionNoEnqueueCommitPublishWaitBeforePublishRing;
  PercentileRing completionNoEnqueueCommitPublishOnBeforePublishCpuRing;
  PercentileRing completionNoEnqueueCommitChunkRecordsBeforePublishRing;
  PercentileRing completionNoEnqueueFirstPublishSlotCommandsRing;
  PercentileRing completionNoEnqueueFirstPublishSlotDrawItemsRing;
  PercentileRing completionNoEnqueueFirstPublishSlotPayloadBytesRing;
  PercentileRing completionNoEnqueueFirstPublishSlotPrePresentCommandsRing;
  PercentileRing completionNoEnqueueFirstPublishSlotPrePresentDrawItemsRing;
  PercentileRing completionNoEnqueueFirstPublishSlotPrePresentPayloadBytesRing;
  PercentileRing completionNoEnqueueWaitToEncodeDequeueRing;
  PercentileRing completionNoEnqueueWaitToCommandBufferCommitRing;
  PercentileRing completionNoEnqueueStageCommitEntryToPublishRing;
  PercentileRing completionNoEnqueueStagePublishToEncodeDequeueRing;
  PercentileRing completionNoEnqueueStageEncodeDequeueToCommandBufferCommitRing;
  PercentileRing completionNoEnqueueWaitToNextEnqueueRing;
  PercentileRing completionWaitRing;
  PercentileRing completionPresentWaitRing;
  PercentileRing completionDrawWaitRing;
  PercentileRing completionBlitWaitRing;
  PercentileRing completionPresentOnlyWaitRing;
  PercentileRing completionDrawPresentWaitRing;
  PercentileRing completionDrawStretchWaitRing;
  PercentileRing completionStretchWaitRing;
  PercentileRing completionBlitOnlyWaitRing;
  PercentileRing completionOtherWaitRing;
  PercentileRing syncWaitRing;
  PercentileRing queueWriterWaitRing;
  PercentileRing queueCommitWaitRing;
  PercentileRing queueSequenceWaitRing;
  PercentileRing cpuReadyTapeAdmissionWaitRing;
  PercentileRing mapBufferTotalRing;
  PercentileRing mapBufferMutexWaitRing;
  PercentileRing mapBufferWaitRing;
  PercentileRing presentBoundaryWaitRing;
  PercentileRing presentAcquireWaitRing;
  PercentileRing presentAsyncAcquireWaitRing;
  PercentileRing presentTokenWaitRing;
  PercentileRing presentPreAcquireWaitRing;
  PercentileRing presentSetPropsWaitRing;
};

__attribute__((visibility("hidden"))) Counters& counters();
__attribute__((visibility("hidden")))
std::uint64_t load(const std::atomic<std::uint64_t>& value);
__attribute__((visibility("hidden"))) void report();

}  // namespace dxmt9::perf::detail
