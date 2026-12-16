#!/usr/bin/env bash

set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
tla_dir="$repo_root/specs/verification/tla"
tlc_workers="${DXMT9_TLC_WORKERS:-auto}"

# Keep the standalone safety inventory explicit.  TLA helper modules are
# intentionally absent from this list: they are imported by an owning model
# and must not acquire a standalone configuration by filename convention.
normal_models=(
  TracingGpuRetirement
  TracingSessionLifecycle
  TracingBatchTransport
  AutogenMipGeneration
  BufferBackingVersioning
  ChunkPassDagRefinement
  CommandQueue
  CommandStreamRefinement
  ConcurrentProgressSignals
  DirectBindingShadowRefinement
  DirectWireEncodeLifecycle
  DirectWireStateRefinement
  DrawPsoIdentity
  DynamicBufferStagedRingRefinement
  EncoderLifecycle
  LockScopeRefinement
  Low4GBTextureBacking
  NoOverwriteByteRange
  PassStoreElisionRefinement
  PeRecorderCommit
  PeRecorderSettlement
  PeRecorderTransition
  PeStateBlockTransaction
  PeStateBlockValues
  PresentFrameLatency
  PresentIdAba
  ProducerMarkReclaim
  PsoSlotPublication
  QuerySeqId
  QueryPublicationFence
  QueryCoveredPending
  QueryReplayReceipt
  QueryInitializerFence
  QueryOcclusionResults
  QueueLifecycleRefinement
  SharedCommandRing
  SharedCommandRingDoorbell
  SharedQueryTable
  SharedUploadRing
  ResourceLifetime
  StateBlockOrderedReplay
  WireObjectRegistry
  WsiPresenterReplacement
  VsConstantBankSplit
  SurfaceUploadRing
  CrossChunkRenderGraph
  QueuedPassContinuation
  PhysicalPassHints
  AsyncPsoPrefetch
  InlineTextureStaging
  PresentCbSplit
  LockFreeHandleCache
  FunctionConstantSpecialization
  DirectRingPayloadAndUploadCommit
  DirectWireWarmPinCache
  RenderPassLoadAndMemoryless
  HeapUntrackedAndMirrorDedup
  Metal4CommandAllocatorAndSync
  TbdrBarrierLiveness
  ZeroCopyUmaRingAndRename
  DenseResourceIdAndSpscQueue
  ShaderDualBackendCache
  UnifiedShaderIrPipeline
  Metal4PassFenceAndVisibility
  Metal4VisibilityAccumulation
  ConstRingCrossCbRetentionAndPresentPacing
  MultiReaderFenceAndPresentSync
  UmaTextureUploadAndDynamicStream
  Metal4ArchiveAndCrossFrameElision
  UmaSliceOverrideAndRingFlush
  LayeredArchiveMultiGenAndSubBankConsts
  TbdrPassReorderAndSubpassFusion
  DirectDynamicSlabRingAndConstBuckets
  AirDynamicBankSwitch
  LiveSubpassTileRewriteAndHoistExecution
  ConstBankSliceCacheRetention
  ChunkSharedHandlesAndRingCacheLine
  MultiSubpassTbdrFusion
  DualMaskConstUploadAndHazardRetirement
  SharedRingPresentPacingAndLazyArena
  DepthAspectOmissionAndFixedPointIr
  EncodeInitResidencyAndCompletionPool
  ZeroCopyManagedUmaAndLockSplit
  SpscQueuePagedArenaAndCommitOptsPool
  DirectAirDefaultPromotionAndTileInput
  PeConstCutAndEventStallKick
  PeQuerySubmissionHints
  PeOcclusionHistory
  UmaConstRingDirectBind
  PackedSuballocTrimAndUploadCursor
  ReplayWaterlineAndNoSharedPtr
  PeHotPathDietAndInlineBind
  PeDeferredUnixRelease
  SharedUploadRingConsumerTracker
  ArchiveCompactionSafety
  TrackCMemoryAndPassClosure
  PassElisionRulesRefinement
  IndexedConstTransport
  DirectPsoMemo
)

expected_normal_count=99
expected_progress_count=5
expected_counterexample_count=298
expected_cfg_count=402
progress_configs=(
  TracingGpuRetirement.progress
  TracingSessionLifecycle.progress
  DirectWireEncodeLifecycle.progress
  QueryReplayReceipt.progress
  PeQuerySubmissionHints.progress
)

# Generated TLA vocabulary modules are checked against their production enum
# sources.  A stale module is a vocabulary drift, not a harmless documentation
# diff; predicate semantics remain explicitly owned by each model/native case.
"$repo_root/scripts/run_python.sh" "$repo_root/scripts/codegen/gen_pe_transition_table.py" --check
"$repo_root/scripts/run_python.sh" "$repo_root/scripts/codegen/gen_pe_commit_transition_table.py" --check
"$repo_root/scripts/run_python.sh" "$repo_root/scripts/codegen/gen_pe_stateblock_transition_table.py" --check
"$repo_root/scripts/run_python.sh" "$repo_root/scripts/codegen/gen_pe_semantic_producer_table.py" --check
"$repo_root/scripts/run_python.sh" "$repo_root/scripts/codegen/gen_pe_composed_tables.py" --check
"$repo_root/scripts/run_python.sh" "$repo_root/scripts/codegen/gen_pe_composed_tables.py" --verify-generation

jar_dir=""
inventory_dir=""
cleanup() {
  if [[ -n "${metadir:-}" && -d "${metadir:-}" ]]; then
    rm -rf "$metadir"
  fi
  if [[ -n "${inventory_dir:-}" && -d "$inventory_dir" ]]; then
    rm -rf "$inventory_dir"
  fi
  if [[ -n "${jar_dir:-}" && -d "$jar_dir" ]]; then
    rm -rf "$jar_dir"
  fi
}
trap cleanup EXIT

# Some models carry a deliberately broken companion configuration. Keep those
# counterexamples executable: a change that makes a buggy configuration green
# means the model no longer distinguishes the regression it exists to guard,
# while a production configuration failure is still handled by the safety loop
# below.
#
# Rows are "<model>|<cfg suffix>|<expected TLC message>". The model name
# selects `<model>.tla`; the suffix selects `<model><suffix>.cfg`, so one model
# may carry several independent broken premises.
counterexample_models=(
  "DirectBindingShadowRefinement|.stale-pass-reopen.counterexample|Invariant DrawBindingsMatchReference is violated"
  "DirectBindingShadowRefinement|.stale-up-stream0.counterexample|Invariant DrawBindingsMatchReference is violated"
  "DirectWireEncodeLifecycle|.premature-slab-reuse.counterexample|Invariant SlabReadSafety is violated"
  "DirectWireEncodeLifecycle|.mutation-reorder.counterexample|Invariant MutationBeforeDraw is violated"
  "DirectWireEncodeLifecycle|.post-effect-skip-drain.counterexample|Invariant PostEffectDrainSafety is violated"
  "DirectWireEncodeLifecycle|.stale-snapshot.counterexample|Invariant SnapshotLeaseSafety is violated"
  "DirectWireStateRefinement|.missing-reopen-dirty.counterexample|Invariant DrawBindingMatchesReference is violated"
  "DirectWireStateRefinement|.lost-pending-clear.counterexample|Invariant ObservedAttachmentsMatchReference is violated"
  "DirectWireStateRefinement|.missed-raw-hazard.counterexample|Invariant NoActivePassRawRead is violated"
  "DynamicBufferStagedRingRefinement|.missing-hazard-flush.counterexample|Invariant DrawsObserveCommittedBytes is violated"
  "DynamicBufferStagedRingRefinement|.reuse-in-flight-backing.counterexample|Invariant NoOverwriteInFlightBacking is violated"
  "PassStoreElisionRefinement|.chunk-end-discard.counterexample|Invariant ObservedDepthStencilMatchesReference is violated"
  "PassStoreElisionRefinement|.partial-clear-discard.counterexample|Invariant ObservedDepthStencilMatchesReference is violated"
  "PassStoreElisionRefinement|.ignore-physical-split.counterexample|Invariant ObservedDepthStencilMatchesReference is violated"
  "TracingGpuRetirement|.early-publication.counterexample|Invariant NoCompletionBeforePublication is violated"
  "TracingGpuRetirement|.stale-ticket.counterexample|Invariant NoStaleCompletion is violated"
  "TracingGpuRetirement|.early-reuse.counterexample|Invariant NoReuseBeforeConsumption is violated"
  "TracingGpuRetirement|.session-reuse.counterexample|Invariant SessionReuseRequiresQuiescence is violated"
  "TracingGpuRetirement|.early-retire.counterexample|Invariant NoRetireBeforeGpuCompletion is violated"
  "TracingGpuRetirement|.reader-retire.counterexample|Invariant NoRetireWithCpuReaders is violated"
  "TracingBatchTransport|.early-publication.counterexample|Invariant NoUninitializedRead is violated"
  "TracingBatchTransport|.early-recycle.counterexample|Invariant NoRecycleBeforePersistence is violated"
  "TracingBatchTransport|.live-reuse.counterexample|Invariant NoLiveGenerationReuse is violated"
  "TracingSessionLifecycle|.late-admission.counterexample|Invariant AdmittedOnlyDuringCollection is violated"
  "TracingSessionLifecycle|.premature-seal.counterexample|Invariant SealWaitsForQuiescence is violated"
  "TracingSessionLifecycle|.append-after-seal.counterexample|Invariant NoAppendToSealedStorage is violated"
  "TracingSessionLifecycle|.reuse-before-quiescence.counterexample|Invariant NoReuseWithLiveWriter is violated"
  "TracingSessionLifecycle|.stale-generation.counterexample|Invariant NoStaleGenerationAdmission is violated"
  "QueryInitializerFence|.ignore-upload.counterexample|Invariant CompletionSafety is violated"
  "QueryInitializerFence|.signal-only.counterexample|Invariant CompletionSafety is violated"
  "QueryInitializerFence|.capacity.counterexample|Invariant CapacitySafety is violated"
  "QueryPublicationFence|.early-completion.counterexample|Invariant NoInventedCompletion is violated"
  "QueryCoveredPending|.early-request.counterexample|Invariant CoverageSound is violated"
  "QueryCoveredPending|.early-wake.counterexample|Invariant CoverageSound is violated"
  "QueryCoveredPending|.upload.counterexample|Invariant UploadSound is violated"
  "QueryCoveredPending|.terminal.counterexample|Invariant PendingSound is violated"
  "QueryCoveredPending|.identity.counterexample|Invariant PendingSound is violated"
  "QueryPublicationFence|.drop-request.counterexample|Invariant StickyRequest is violated"
  "QueryPublicationFence|.old-issue.counterexample|Invariant CompletionSafety is violated"
  "QueryPublicationFence|.ignore-failure.counterexample|Invariant CompletionSafety is violated"
  "QueryPublicationFence|.retire-on-publish.counterexample|Invariant SubmissionPressureSafety is violated"
  "QueryOcclusionResults|.read-before-fence.counterexample|Invariant NoReadBeforeGpu is violated"
  "QueryOcclusionResults|.stale-redirect.counterexample|Invariant ScopeIdentity is violated"
  "QueryOcclusionResults|.missing-failure.counterexample|Invariant FailedNeverSuccess is violated"
  "Metal4VisibilityAccumulation|.reset-each-pass.counterexample|Invariant NoInventedOrLostSamples is violated"
  "Metal4VisibilityAccumulation|.reset-after-completed-owner.counterexample|Invariant NoInventedOrLostSamples is violated"
  "Metal4VisibilityAccumulation|.drop-inherited-fusion.counterexample|Invariant NoInventedOrLostSamples is violated"
  "QueryReplayReceipt|.missing-completion.counterexample|Invariant NoCpuEarlySnapshot is violated"
  "QueryReplayReceipt|.missing-gpu-completion.counterexample|Invariant NoGpuEarlySuccess is violated"
  "QueryReplayReceipt|.ignore-superseded.counterexample|Invariant SnapshotAdmissionIdentity is violated"
  "QueryReplayReceipt|.mutable-receipt.counterexample|Invariant PostSnapshotIssueStable is violated"
  "QueryReplayReceipt|.ignore-terminal-reset.counterexample|Invariant TerminalAndResetInvalidate is violated"
  "NoOverwriteByteRange|.counterexample|Invariant NoOverwriteReadPreserved is violated"
  "LockScopeRefinement|.wrong-backing-collapse.counterexample|Invariant CapturedBackingExact is violated"
  "LockScopeRefinement|.missing-prepublish-flush.counterexample|Invariant PublicationRequiresFinalFlush is violated"
  "LockScopeRefinement|.unretained-input.counterexample|Invariant PreparationRequiresRetainedInput is violated"
  "LockScopeRefinement|.stale-destination.counterexample|Invariant EffectRequiresPostAcquireValidation is violated"
  "Low4GBTextureBacking|.premature-free.counterexample|Invariant NoUseAfterFree is violated"
  "Low4GBTextureBacking|.budget-overflow.counterexample|Invariant BudgetBounded is violated"
  "Low4GBTextureBacking|.discard-copy-loss.counterexample|Invariant BytesMatchReference is violated"
  "ProducerMarkReclaim|.counterexample|Invariant NoUseAfterFree is violated"
  "ProducerMarkReclaim|.restamp.counterexample|Invariant NoUseAfterFree is violated"
  "ProducerMarkReclaim|.capture.counterexample|Invariant NoCaptureAfterFree is violated"
  "PeRecorderTransition|.counterexample|Invariant NoLostPending is violated"
  "PeRecorderTransition|.consume-witness.counterexample|Invariant OnlyAcceptedConsumes is violated"
  "PeRecorderTransition|.accepted-witness.counterexample|Invariant AcceptedExactlyRepresented is violated"
  "PeRecorderTransition|.prior-pending.counterexample|Invariant PendingMatchesLive is violated"
  "PeRecorderTransition|.stale.counterexample|Invariant DurableTokenMatchesPayload is violated"
  "PeRecorderCommit|.parent-before-alias.counterexample|Invariant AliasBeforeParent is violated"
  "PeRecorderCommit|.early-reset.counterexample|Invariant NoEarlyDrainReset is violated"
  "PeRecorderCommit|.stuck-success.counterexample|Temporal propert(ies were|y ReusableWarmCompletion was) violated"
  "PeRecorderSettlement|.bridge-retry.counterexample|Invariant BridgeEffectUnknownFailStop is violated"
  "PeRecorderSettlement|.capacity-pre-consume.counterexample|Invariant CapacityPreDoesNotConsume is violated"
  "PeRecorderSettlement|.capture-retract.counterexample|Invariant CaptureAfterAccept is violated"
  "PeRecorderSettlement|.early-reset.counterexample|Invariant NoEarlyDrainReset is violated"
  "PeStateBlockTransaction|.no-poison.counterexample|Invariant NoStaleOpenAfterPostEffectFailure is violated"
  "PeStateBlockTransaction|.no-release.counterexample|Invariant FailedRefsReleased is violated"
  "PeStateBlockTransaction|.stale-open.counterexample|Invariant NoStaleOpenAfterPostEffectFailure is violated"
  "PeStateBlockTransaction|.lost-duplicate.counterexample|Invariant PreparedRefMultiplicity is violated"
  "PeStateBlockTransaction|.poison-leak.counterexample|Invariant PoisonOwnsNoCandidateOrRefs is violated"
  "PeStateBlockTransaction|.stale-capability.counterexample|Invariant NoStaleCapabilityWrite is violated"
  "PeStateBlockValues|.mutable-tracked.counterexample|Invariant FrozenTrackedSet is violated"
  "PeStateBlockValues|.failed-capture.counterexample|Invariant FailedCapturePreservesSnapshot is violated"
  "PeStateBlockValues|.stale-apply.counterexample|Invariant LatestCapturedApplied is violated"
  "ResourceLifetime|.counterexample|Invariant NoUseAfterFree is violated"
  "PsoSlotPublication|.counterexample|Invariant LookupFailClosed is violated"
  "StateBlockOrderedReplay|.non-fifo.counterexample|Invariant CompletedIsAcceptedPrefix is violated"
  "SharedQueryTable|.missing-pending-zero.counterexample|Invariant ReadExactSamples is violated"
  "SharedQueryTable|.stale-gen-read.counterexample|Invariant NoStaleIssueRead is violated"
  "SharedUploadRing|.overwrite-before-copy.counterexample|Invariant RingBytesPreserved is violated"
  "SharedUploadRing|.draw-before-copy.counterexample|Invariant DrawSeesUploadedBytes is violated"
  "ChunkPassDagRefinement|.ignore-intervening-sample.counterexample|Invariant ObservedMemoryMatchesReference is violated"
  "ChunkPassDagRefinement|.chunk-end-color-discard.counterexample|Invariant ObservedMemoryMatchesReference is violated"
  "SharedCommandRing|.early-release-before-decode.counterexample|Invariant NoOverwriteBeforeDecode is violated"
  "SharedCommandRing|.overwrite-submitted-slot.counterexample|Invariant NoOverwriteBeforeDecode is violated"
  "SharedCommandRingDoorbell|.no-dekker-recheck.counterexample|Invariant NoLostWakeup is violated"
  "SharedCommandRingDoorbell|.no-flush-dekker-recheck.counterexample|Invariant NoLostFlushWakeup is violated"
  "SharedCommandRingDoorbell|.barrier-without-ingest.counterexample|Invariant NoBarrierBypass is violated"
  "VsConstantBankSplit|.skip-epoch-invalidation.counterexample|Invariant NoCrossCbBankReuse is violated"
  "VsConstantBankSplit|.clear-ever-written-on-cb.counterexample|Invariant GpuReadsExactHostValues is violated"
  "SurfaceUploadRing|.skip-lock-wait.counterexample|Invariant NoConcurrentSubresourceAccess is violated"
  "SurfaceUploadRing|.skip-raii-cleanup.counterexample|Invariant ShutdownUnblocksWaiters is violated"
  "QueuedPassContinuation|.early-close.counterexample|Invariant NoDiscardedRead is violated"
  "QueuedPassContinuation|.late-close.counterexample|Invariant NoDiscardedRead is violated"
  "QueuedPassContinuation|.middle-close.counterexample|Invariant NoDiscardedRead is violated"
  "QueuedPassContinuation|.double-count.counterexample|Invariant CountOnce is violated"
  "QueuedPassContinuation|.discard-reload.counterexample|Invariant NoDiscardedRead is violated"
  "QueuedPassContinuation|.missed-clear.counterexample|Invariant FreshClearElided is violated"
  "QueuedPassContinuation|.stale-peek.counterexample|Invariant NoStalePeek is violated"
  "PhysicalPassHints|.stale-hint.counterexample|Invariant NoLostSample is violated"
  "PhysicalPassHints|.eager-query.counterexample|Invariant NoLostReload is violated"
  "PhysicalPassHints|.shifted-limit.counterexample|Invariant NoLostReload is violated"
  "PhysicalPassHints|.missed-kill.counterexample|Invariant DeadStoreElided is violated"
  "PhysicalPassHints|.reopen-absent.counterexample|Invariant NoLostReload is violated"
  "PhysicalPassHints|.ignore-omission.counterexample|Invariant ReattachOmittedStencil is violated"
  "CrossChunkRenderGraph|.discard-before-cross-chunk-sample.counterexample|Invariant ObservedMemoryMatchesReference is violated"
  "CrossChunkRenderGraph|.discard-present-source.counterexample|Invariant ObservedMemoryMatchesReference is violated"
  "CrossChunkRenderGraph|.partial-surface-op-discard.counterexample|Invariant ObservedMemoryMatchesReference is violated"
  "CrossChunkRenderGraph|.discard-non-discardable-ds-at-present.counterexample|Invariant ObservedMemoryMatchesReference is violated"
  "AsyncPsoPrefetch|.duplicate-compile.counterexample|Invariant SingleFlight is violated"
  "AsyncPsoPrefetch|.prefetch-overflow.counterexample|Invariant PrefetchCapBounded is violated"
  "AsyncPsoPrefetch|.fifo-starves-urgent.counterexample|Invariant UrgentNoHeadOfLineBlock is violated"
  "AsyncPsoPrefetch|.admit-after-shutdown.counterexample|Invariant NoAdmitAfterShutdown is violated"
  "InlineTextureStaging|.direct-replace-while-gpu-reading.counterexample|Invariant NoWriteWhileGpuReading is violated"
  "InlineTextureStaging|.skip-relock-wait.counterexample|Invariant NoConcurrentHostAndStagingRead is violated"
  "PresentCbSplit|.complete-before-offscreen.counterexample|Invariant CompleteOnlyAfterAllPrefixAndPresent is violated"
  "PresentCbSplit|.drop-prefix-error.counterexample|Invariant NoDroppedPrefixError is violated"
  "LockFreeHandleCache|.stale-after-reclaim.counterexample|Invariant NoStaleRecordRead is violated"
  "LockFreeHandleCache|.stale-after-rename.counterexample|Invariant ObservedBackingMatchesActive is violated"
  "FunctionConstantSpecialization|.wrong-l2-key.counterexample|Invariant SpecializedPsoMatchesVariant is violated"
  "FunctionConstantSpecialization|.unspecialized-discard.counterexample|Invariant EarlyZPreservedWhenAlphaTestOff is violated"
  "DirectRingPayloadAndUploadCommit|.write-in-flight-slot.counterexample|Invariant NoOverwriteActiveDirectSlot is violated"
  "DirectRingPayloadAndUploadCommit|.advance-upload-before-copy.counterexample|Invariant NoOverwriteUnreadUploadSlice is violated"
  "DirectWireWarmPinCache|.evict-before-waterline.counterexample|Invariant NoUseAfterRelease is violated"
  "DirectWireWarmPinCache|.skip-reset-drain.counterexample|Invariant NoPinLeakAfterResetDrain is violated"
  "RenderPassLoadAndMemoryless|.load-memoryless-without-promote.counterexample|Invariant NoInvalidMemorylessLoadOrStore is violated"
  "RenderPassLoadAndMemoryless|.dontcare-after-store.counterexample|Invariant ObservedMatchesReference is violated"
  "RenderPassLoadAndMemoryless|.partial-overwrite-dontcare.counterexample|Invariant ObservedMatchesReference is violated"
  "HeapUntrackedAndMirrorDedup|.unpinned-prev-slot-copy-forward.counterexample|Invariant NoCopyForwardFromRecycledPrevSlot is violated"
  "HeapUntrackedAndMirrorDedup|.missing-cross-cb-event.counterexample|Invariant UntrackedHazardSynchronized is violated"
  "Metal4CommandAllocatorAndSync|.reset-in-flight-allocator.counterexample|Invariant NoAllocatorResetWhileInFlight is violated"
  "Metal4CommandAllocatorAndSync|.signal-drawable-after-present.counterexample|Invariant DrawableSyncOrdering is violated"
  "Metal4CommandAllocatorAndSync|.premature-residency-removal.counterexample|Invariant NoResidencyEvictWhileInFlight is violated"
  "Metal4CommandAllocatorAndSync|.out-of-order-completion-reclaim.counterexample|Invariant NoAllocatorResetWhileInFlight is violated"
  "TbdrBarrierLiveness|.skip-raw-wait.counterexample|Invariant NoRawHazardViolation is violated"
  "TbdrBarrierLiveness|.skip-war-wait.counterexample|Invariant NoWarHazardViolation is violated"
  "TbdrBarrierLiveness|.conflate-producer-stages.counterexample|Invariant NoRawHazardViolation is violated"
  "TbdrBarrierLiveness|.reset-on-commit.counterexample|Invariant No(Raw|War|Waw)HazardViolation is violated"
  "TbdrBarrierLiveness|.skip-watermark-wait.counterexample|Invariant NoWawHazardViolation is violated"
  "ZeroCopyUmaRingAndRename|.advance-before-gpu.counterexample|Invariant NoOverwriteGpuVisibleRingSlice is violated"
  "ZeroCopyUmaRingAndRename|.capture-after-upload.counterexample|Invariant InStreamRenameMatchesSerialOrder is violated"
  "DenseResourceIdAndSpscQueue|.stale-generation-aba.counterexample|Invariant NoAbaStaleLookup is violated"
  "DenseResourceIdAndSpscQueue|.retire-before-waterline.counterexample|Invariant NoRetireBeforeGpuWaterline is violated"
  "ShaderDualBackendCache|.omit-backend-from-key.counterexample|Invariant BackendKeyIsolation is violated"
  "ShaderDualBackendCache|.cache-failed-air-without-fallback.counterexample|Invariant FailClosedFallbackSafety is violated"
  "ShaderDualBackendCache|.cross-backend-archive-alias.counterexample|Invariant ArchiveNoCrossBackendPollution is violated"
  "UnifiedShaderIrPipeline|.bypass-abi.counterexample|Invariant (SingleIrIdentity|NoBypassAbiContract) is violated"
  "UnifiedShaderIrPipeline|.dual-clip-distance.counterexample|Invariant SingleClipDistanceInvariant is violated"
  "UnifiedShaderIrPipeline|.air-bypass-fallback.counterexample|Invariant FailClosedAirFallback is violated"
  "Metal4PassFenceAndVisibility|.bad-global-dedup.counterexample|Invariant NoOrderViolation is violated"
  "Metal4PassFenceAndVisibility|.bad-raw-no-visibility.counterexample|Invariant NoCacheCoherenceFault is violated"
  "Metal4PassFenceAndVisibility|.bad-unsignaled-present-fence.counterexample|Invariant NoUnsignaledFenceWait is violated"
  "ConstRingCrossCbRetentionAndPresentPacing|.bad-no-extend-span.counterexample|Invariant NoConstSliceOverwriteWhileInFlight is violated"
  "ConstRingCrossCbRetentionAndPresentPacing|.bad-no-wrap-epoch.counterexample|Invariant NoStaleCrossEpochReuse is violated"
  "ConstRingCrossCbRetentionAndPresentPacing|.bad-sync-bypass.counterexample|Invariant PresentLatencyBoundedAndSyncPreserved is violated"
  "MultiReaderFenceAndPresentSync|.drop-reader-fence.counterexample|Invariant NoWarHazardFault is violated"
  "MultiReaderFenceAndPresentSync|.skip-present-fence.counterexample|Invariant NoPresentRaceFault is violated"
  "MultiReaderFenceAndPresentSync|.bypass-readback-sync.counterexample|Invariant NoReadbackSyncBypassFault is violated"
  "UmaTextureUploadAndDynamicStream|.early-consumer-advance.counterexample|Invariant NoUmaDataRaceFault is violated"
  "UmaTextureUploadAndDynamicStream|.overwrite-active-slice.counterexample|Invariant NoActiveSliceOverwriteFault is violated"
  "UmaTextureUploadAndDynamicStream|.skip-present-waterline.counterexample|Invariant NoPresentOrderingFault is violated"
  "Metal4ArchiveAndCrossFrameElision|.elide-read-before-clear.counterexample|Invariant NoCorruptedElisionFault is violated"
  "Metal4ArchiveAndCrossFrameElision|.overwrite-base-archive.counterexample|Invariant NoBaseArchiveLossFault is violated"
  "Metal4ArchiveAndCrossFrameElision|.recycle-heap-before-resolve.counterexample|Invariant NoTimestampUseAfterRecycleFault is violated"
  "UmaSliceOverrideAndRingFlush|.stale-nooverwrite-after-discard.counterexample|Invariant NoStaleSliceOverrideFault is violated"
  "UmaSliceOverrideAndRingFlush|.skip-ring-full-flush.counterexample|Invariant NoRingWrapOverwriteFault is violated"
  "UmaSliceOverrideAndRingFlush|.reclaim-before-waterline.counterexample|Invariant NoPrematureUmaReclaimFault is violated"
  "LayeredArchiveMultiGenAndSubBankConsts|.skip-prewarm-wait.counterexample|Invariant NoNullPrewarmRaceFault is violated"
  "LayeredArchiveMultiGenAndSubBankConsts|.overwrite-single-delta.counterexample|Invariant NoDeltaSessionClobberFault is violated"
  "LayeredArchiveMultiGenAndSubBankConsts|.reuse-subbank-across-wrap.counterexample|Invariant NoStaleSubBankAddressFault is violated"
  "TbdrPassReorderAndSubpassFusion|.hoist-across-hazard.counterexample|Invariant NoHoistHazardFault is violated"
  "TbdrPassReorderAndSubpassFusion|.fuse-live-or-non1to1-rt.counterexample|Invariant NoUnsafeSubpassFusionFault is violated"
  "TbdrPassReorderAndSubpassFusion|.readonly-on-writing-stencil.counterexample|Invariant NoStencilWriteMisclassificationFault is violated"
  "DirectDynamicSlabRingAndConstBuckets|.stale_slab_reuse.counterexample|Invariant NoPrematureSlabReuse is violated"
  "DirectDynamicSlabRingAndConstBuckets|.fallback_clobber_pe_slab.counterexample|Invariant NoPeSlabClobber is violated"
  "DirectDynamicSlabRingAndConstBuckets|.const_bucket_overlap.counterexample|Invariant NoConstBucketOverlap is violated"
  "AirDynamicBankSwitch|.oob_bank_load.counterexample|Invariant NoOutOfBoundsOrMultiBankLoad is violated"
  "LiveSubpassTileRewriteAndHoistExecution|.hoist_state_drift.counterexample|Invariant NoHoistHazardOrStateDrift is violated"
  "LiveSubpassTileRewriteAndHoistExecution|.unsafe_tile_rewrite.counterexample|Invariant NoUnsafeTileInputRewrite is violated"
  "LiveSubpassTileRewriteAndHoistExecution|.upload_liveness_drop.counterexample|Invariant NoUploadedTextureLivenessLoss is violated"
  "LiveSubpassTileRewriteAndHoistExecution|.msaa_stretch_non_resolve_drop.counterexample|Invariant NoMsaaStretchLivenessLoss is violated"
  "LiveSubpassTileRewriteAndHoistExecution|.hoist_then_fuse_inverted_tail.counterexample|Invariant NoHoistThenFuseLivenessFault is violated"
  "LiveSubpassTileRewriteAndHoistExecution|.island_index_or_open_pass.counterexample|Invariant NoIslandBoundaryOrIndexFault is violated"
  "LiveSubpassTileRewriteAndHoistExecution|.ps_affine_or_store_keep_fault.counterexample|Invariant NoPsAffineOrStoreKeepFault is violated"
  "LiveSubpassTileRewriteAndHoistExecution|.upload_crossing_island.counterexample|Invariant NoUploadCrossingIslandFault is violated"
  "ConstBankSliceCacheRetention|.skip_reused_slice_note.counterexample|Invariant NoStaleOrOverwrittenConstSlice is violated"
  "ConstBankSliceCacheRetention|.reuse_across_wrap_epoch.counterexample|Invariant NoStaleOrOverwrittenConstSlice is violated"
  "ConstBankSliceCacheRetention|.missing_memcmp_collision.counterexample|Invariant NoStaleOrOverwrittenConstSlice is violated"
  "ChunkSharedHandlesAndRingCacheLine|.unassigned_pin_reuse.counterexample|Invariant NoInvalidSharedHandleOrRingRace is violated"
  "ChunkSharedHandlesAndRingCacheLine|.missing_rollback_clear.counterexample|Invariant NoInvalidSharedHandleOrRingRace is violated"
  "ChunkSharedHandlesAndRingCacheLine|.consumer_ahead_of_producer.counterexample|Invariant NoInvalidSharedHandleOrRingRace is violated"
  "MultiSubpassTbdrFusion|.elide_live_intermediate.counterexample|Invariant NoUnsafeMultiSubpassFusion is violated"
  "MultiSubpassTbdrFusion|.physical_attachment_overflow.counterexample|Invariant NoUnsafeMultiSubpassFusion is violated"
  "MultiSubpassTbdrFusion|.non_1to1_tile_read.counterexample|Invariant NoUnsafeMultiSubpassFusion is violated"
  "MultiSubpassTbdrFusion|.war_external_sample_alias.counterexample|Invariant NoUnsafeMultiSubpassFusion is violated"
  "DualMaskConstUploadAndHazardRetirement|.shared_stale_mask.counterexample|Invariant NoStaleConstOrDroppedHazard is violated"
  "DualMaskConstUploadAndHazardRetirement|.premature_hazard_retire.counterexample|Invariant NoStaleConstOrDroppedHazard is violated"
  "DualMaskConstUploadAndHazardRetirement|.skip_present_fence.counterexample|Invariant NoStaleConstOrDroppedHazard is violated"
  "SharedRingPresentPacingAndLazyArena|.pace_zero_wirebytes.counterexample|Invariant NoPacingUmaOrSnapshotFault is violated"
  "SharedRingPresentPacingAndLazyArena|.stale_uma_seq_skip.counterexample|Invariant NoPacingUmaOrSnapshotFault is violated"
  "SharedRingPresentPacingAndLazyArena|.skip_versioned_snapshot.counterexample|Invariant NoPacingUmaOrSnapshotFault is violated"
  "DepthAspectOmissionAndFixedPointIr|.miss_depth_reopen.counterexample|Invariant NoDepthOmissionOrIrTrimFault is violated"
  "DepthAspectOmissionAndFixedPointIr|.multiuse_fma_overwrite.counterexample|Invariant NoDepthOmissionOrIrTrimFault is violated"
  "DepthAspectOmissionAndFixedPointIr|.trim_live_texcoord_lane.counterexample|Invariant NoDepthOmissionOrIrTrimFault is violated"
  "EncodeInitResidencyAndCompletionPool|.gpu_zero_init_without_barrier.counterexample|Invariant NoZeroInitOrderingHazard is violated"
  "EncodeInitResidencyAndCompletionPool|.residency_lock_order_inversion.counterexample|Invariant NoResidencySplitLockDeadlock is violated"
  "EncodeInitResidencyAndCompletionPool|.pooled_cb_reuse_before_release.counterexample|Invariant NoPrematureCompletionSlotReuse is violated"
  "ZeroCopyManagedUmaAndLockSplit|.managed_write_while_inflight.counterexample|Invariant NoInFlightManagedOverwrite is violated"
  "ZeroCopyManagedUmaAndLockSplit|.heap_reclaim_lock_inversion.counterexample|Invariant NoLockOrderInversion is violated"
  "ZeroCopyManagedUmaAndLockSplit|.nooverwrite_missing_rotate_epoch.counterexample|Invariant ObservedBackingMatchesActive is violated"
  "SpscQueuePagedArenaAndCommitOptsPool|.spsc_lost_wakeup.counterexample|Invariant NoLostConsumerWakeup is violated"
  "SpscQueuePagedArenaAndCommitOptsPool|.paged_arena_publish_before_init.counterexample|Invariant NoUninitializedRead is violated"
  "SpscQueuePagedArenaAndCommitOptsPool|.commit_opts_reuse_while_inflight.counterexample|Invariant NoInFlightCommitOptsOverwrite is violated"
  "DirectAirDefaultPromotionAndTileInput|.omit_air_backend_key.counterexample|Invariant NoCrossBackendArchiveAlias is violated"
  "DirectAirDefaultPromotionAndTileInput|.wrong_tile_logical_slot.counterexample|Invariant NoTileInputSlotMismatch is violated"
  "DirectAirDefaultPromotionAndTileInput|.skip_msl_fallback.counterexample|Invariant NoDroppedUnsupportedFallback is violated"
  "CommandStreamRefinement|.early-install.counterexample|Invariant MappingSound is violated"
  "CommandStreamRefinement|.stale-mapping.counterexample|Invariant MappingSound is violated"
  "CommandStreamRefinement|.lose-late-stamp.counterexample|Invariant MappingSound is violated"
  "CommandStreamRefinement|.every-writer.counterexample|Invariant PrefixSound is violated"
  "CommandStreamRefinement|.split-group.counterexample|Invariant PrefixSound is violated"
  "CommandStreamRefinement|.stale-binding.counterexample|Invariant DrawSound is violated"
  "CommandStreamRefinement|.stale-base.counterexample|Invariant DrawSound is violated"
  "CommandStreamRefinement|.drop-dirty.counterexample|Invariant ConstantsSound is violated"
  "CommandStreamRefinement|.overwrite-slab.counterexample|Invariant BackingSound is violated"
  "CommandStreamRefinement|.early-retire.counterexample|Invariant BackingSound is violated"
  "CommandStreamRefinement|.keep-up.counterexample|Invariant UpBindingsSound is violated"
  "CommandStreamRefinement|.record-up.counterexample|Invariant UpBindingsSound is violated"
  "PeOcclusionHistory|.threshold-five.counterexample|Invariant CandidateChoiceExact is violated"
  "PeOcclusionHistory|.count-after-budget.counterexample|Invariant CandidateHistoryExact is violated"
  "PeOcclusionHistory|.open-interval.counterexample|Invariant CandidateChoiceExact is violated"
  "PeOcclusionHistory|.stale-epoch.counterexample|Invariant CandidateHistoryExact is violated"
  "PeOcclusionHistory|.stale-generation.counterexample|Invariant QueryHistoryExact is violated"
  "PeOcclusionHistory|.ignore-overlap.counterexample|Invariant CandidateHistoryExact is violated"
  "PeQuerySubmissionHints|.forget-latch.counterexample|Invariant HintMatchesHistory is violated"
  "PeQuerySubmissionHints|.count-repeat.counterexample|Invariant HistoryExact is violated"
  "PeQuerySubmissionHints|.non-flush.counterexample|Invariant HistoryExact is violated"
  "PeQuerySubmissionHints|.stale-epoch.counterexample|Invariant HintMatchesHistory is violated"
  "PeQuerySubmissionHints|.stale-occlusion.counterexample|Invariant HintMatchesHistory is violated"
  "PeQuerySubmissionHints|.per-object-budget.counterexample|Invariant OneDeviceAttempt is violated"
  "PeQuerySubmissionHints|.suppress-flush.counterexample|Invariant CoverageSound is violated"
  "PeQuerySubmissionHints|.lost-progress.counterexample|Temporal propert(ies were|y FlushProgress was) violated"
  "PeQuerySubmissionHints|.early-result.counterexample|Invariant NoEarlyResult is violated"
  "PeQuerySubmissionHints|.forget-qualification.counterexample|Invariant HintMatchesHistory is violated"
  "PeQuerySubmissionHints|.never-expire.counterexample|Invariant HintMatchesHistory is violated"
  "PeQuerySubmissionHints|.split-inside.counterexample|Invariant CutAfterEnd is violated"
  "PeQuerySubmissionHints|.skip-draw.counterexample|Invariant CutAfterEnd is violated"
  "PeQuerySubmissionHints|.delayed-arm.counterexample|Invariant CutAfterEnd is violated"
  "PeQuerySubmissionHints|.keep-group.counterexample|Invariant GroupLocal is violated"
  "PeConstCutAndEventStallKick|.cut_drops_high_dirty.counterexample|Invariant (DirtyCoversDiff|NoStaleReadOnDraw) is violated"
  "PeConstCutAndEventStallKick|.matrix_opcode_undercut.counterexample|Invariant NoStaleReadOnDraw is violated"
  "UmaConstRingDirectBind|.reclaim_before_gpu_complete.counterexample|Invariant NoInFlightRingCorruption is violated"
  "UmaConstRingDirectBind|.partial_inline_without_sync.counterexample|Invariant NoPartialSyncLoss is violated"
  "UmaConstRingDirectBind|.release_past_live_bank.counterexample|Invariant NoInFlightRingCorruption is violated"
  "UmaConstRingDirectBind|.skip_flat_mat_on_bank.counterexample|Invariant NoPartialSyncLoss is violated"
  "PackedSuballocTrimAndUploadCursor|.stamp-ignores-suboffset.counterexample|Invariant PackedSlotsSafe is violated"
  "PackedSuballocTrimAndUploadCursor|.trim-active-or-direct-ring.counterexample|Invariant TrimPreservesLiveAndDirectRing is violated"
  "PackedSuballocTrimAndUploadCursor|.nondeferred-overtakes-deferred.counterexample|Invariant DeferredUploadBytesIntact is violated"
  "PackedSuballocTrimAndUploadCursor|.partial-patch-skip-wait.counterexample|Invariant ManagedPatchCoherent is violated"
  "ReplayWaterlineAndNoSharedPtr|.out-of-order-overtake.counterexample|Invariant NoReplayOverwrite is violated"
  "ReplayWaterlineAndNoSharedPtr|.release-before-mark.counterexample|Invariant NoReplayOverwrite is violated"
  "ReplayWaterlineAndNoSharedPtr|.reclaim-during-replay.counterexample|Invariant NoReclaimDuringReplay is violated"
  "PeHotPathDietAndInlineBind|.stale-category-mask.counterexample|Invariant CategoryMaskSound is violated"
  "PeHotPathDietAndInlineBind|.uma-drops-high-dirty.counterexample|Invariant HighDirtyPreserved is violated"
  "PeHotPathDietAndInlineBind|.skip-vtable-or-ref-zero.counterexample|Invariant InlineBindAndRefcountSafe is violated"
  "PeDeferredUnixRelease|.release-before-consumer-seq.counterexample|Invariant NoUnixUseAfterFree is violated"
  "PeDeferredUnixRelease|.reset-before-deferred-drain.counterexample|Invariant NoResetWithLiveDefaultResource is violated"
  "SharedUploadRingConsumerTracker|.read-noted-before-pending.counterexample|Invariant NeverOvertakeInFlightDeferred is violated"
  "ArchiveCompactionSafety|.non-atomic-write.counterexample|Invariant NoCorruptReaderObservation is violated"
  "ArchiveCompactionSafety|.short-session-truncation.counterexample|Invariant NoShortSessionBaseTruncation is violated"
  "ArchiveCompactionSafety|.milestone-drops-prior-flush.counterexample|Invariant CompactedBaseRetainsAllSessionPipelines is violated"
  "TrackCMemoryAndPassClosure|.multi-mip-single-fence.counterexample|Invariant NoMultiMipConsumerRace is violated"
  "TrackCMemoryAndPassClosure|.record-only-heap-flag.counterexample|Invariant NoHeapMemberLeak is violated"
  "TrackCMemoryAndPassClosure|.stale-retire-gate.counterexample|Invariant NoMissedHeapRetire is violated"
  "TrackCMemoryAndPassClosure|.teardown-without-failstop-wait.counterexample|Invariant NoRingTeardownUaf is violated"
  "PassElisionRulesRefinement|.skip-color-reopen.counterexample|Invariant NoLostColorWrite is violated"
  "PassElisionRulesRefinement|.elide-written-stencil.counterexample|Invariant ObservedMemoryMatchesReference is violated"
  "PassElisionRulesRefinement|.skip-occlusion-draw.counterexample|Invariant OcclusionCountMatchesReference is violated"
  "PassElisionRulesRefinement|.drop-live-clear.counterexample|Invariant ObservedMemoryMatchesReference is violated"
  "IndexedConstTransport|.lose-alias.counterexample|Invariant IndexedReadsAgree is violated"
  "IndexedConstTransport|.premature-clear.counterexample|Invariant SettledRegistersAgree is violated"
  "IndexedConstTransport|.drop-high.counterexample|Invariant IndexedReadsAgree is violated"
  "IndexedConstTransport|.bind-stale.counterexample|Invariant IndexedReadsAgree is violated"
  "IndexedConstTransport|.keep-patch.counterexample|Invariant IndexedReadsAgree is violated"
  "IndexedConstTransport|.skip-gap.counterexample|Invariant IndexedReadsAgree is violated"
  "DirectPsoMemo|.tag-only.counterexample|Invariant DrawUsesSerialPso is violated"
  "DirectPsoMemo|.skip-rebind.counterexample|Invariant DrawUsesSerialPso is violated"
  "DirectPsoMemo|.publish-failed.counterexample|Invariant OnlyReadyEntries is violated"
)

# Validate the complete on-disk inventory before starting TLC.  This is kept
# separate from the execution loops so a missing model cannot disappear via a
# wildcard, and imported/generated helper modules remain excluded.
if (( ${#normal_models[@]} != expected_normal_count )); then
  echo "normal safety inventory declaration drifted: expected $expected_normal_count, found ${#normal_models[@]}" >&2
  exit 1
fi
normal_duplicates="$(printf '%s\n' "${normal_models[@]}" | sort | uniq -d)"
if [[ -n "$normal_duplicates" ]]; then
  echo "duplicate normal safety model declarations: $normal_duplicates" >&2
  exit 1
fi

if (( ${#counterexample_models[@]} != expected_counterexample_count )); then
  echo "counterexample inventory declaration drifted: expected $expected_counterexample_count, found ${#counterexample_models[@]}" >&2
  exit 1
fi
counterexample_cfg_names=()
for row in "${counterexample_models[@]}"; do
  model="${row%%|*}"
  rest="${row#*|}"
  cfg_suffix="${rest%%|*}"
  counterexample_cfg_names+=("$model$cfg_suffix.cfg")
done
counterexample_duplicates="$(printf '%s\n' "${counterexample_cfg_names[@]}" | sort | uniq -d)"
if [[ -n "$counterexample_duplicates" ]]; then
  echo "duplicate counterexample declarations: $counterexample_duplicates" >&2
  exit 1
fi

inventory_dir="$(mktemp -d)"
expected_cfgs="$inventory_dir/expected.cfgs"
actual_cfgs="$inventory_dir/actual.cfgs"
declared_counterexamples="$inventory_dir/declared.counterexamples"
actual_counterexamples="$inventory_dir/actual.counterexamples"
{
  for model in "${normal_models[@]}"; do
    printf '%s\n' "$model.cfg"
  done
  for progress_config in "${progress_configs[@]}"; do
    printf '%s\n' "$progress_config.cfg"
  done
  printf '%s\n' "${counterexample_cfg_names[@]}"
} | sort >"$expected_cfgs"
inventory_duplicates="$(sort "$expected_cfgs" | uniq -d)"
if [[ -n "$inventory_duplicates" ]]; then
  echo "duplicate TLA configuration inventory entries: $inventory_duplicates" >&2
  exit 1
fi

find "$tla_dir" -maxdepth 1 -type f -name '*.cfg' -exec basename {} \; | sort >"$actual_cfgs"
find "$tla_dir" -maxdepth 1 -type f -name '*.counterexample.cfg' -exec basename {} \; | sort >"$actual_counterexamples"
printf '%s\n' "${counterexample_cfg_names[@]}" | sort >"$declared_counterexamples"

# Each progress pair is mandatory even when both files disappear together;
# otherwise the safety inventory can pass while the temporal proof silently
# vanishes.
for progress_config in "${progress_configs[@]}"; do
  progress_model="${progress_config%.progress}"
  progress_spec="$tla_dir/$progress_model.tla"
  progress_cfg="$tla_dir/$progress_config.cfg"
  if [[ ! -f "$progress_spec" || ! -f "$progress_cfg" ]]; then
    echo "lifecycle progress configuration pair is missing: $progress_model.tla + $progress_config.cfg" >&2
    exit 1
  fi
done
actual_progress_count="$(find "$tla_dir" -maxdepth 1 -type f -name '*.progress.cfg' | wc -l | tr -d '[:space:]')"
if (( actual_progress_count != expected_progress_count )); then
  echo "lifecycle progress configuration count drifted: expected $expected_progress_count, found $actual_progress_count" >&2
  exit 1
fi

for model in "${normal_models[@]}"; do
  if [[ ! -f "$tla_dir/$model.tla" || ! -f "$tla_dir/$model.cfg" ]]; then
    echo "normal safety configuration pair is missing: $model.tla + $model.cfg" >&2
    exit 1
  fi
done

missing_counterexamples="$(comm -23 "$declared_counterexamples" "$actual_counterexamples")"
extra_counterexamples="$(comm -13 "$declared_counterexamples" "$actual_counterexamples")"
if [[ -n "$missing_counterexamples" ]]; then
  echo "listed counterexample configurations are missing:" >&2
  printf '%s\n' "$missing_counterexamples" >&2
  exit 1
fi
if [[ -n "$extra_counterexamples" ]]; then
  echo "unlisted counterexample configurations are present:" >&2
  printf '%s\n' "$extra_counterexamples" >&2
  exit 1
fi

missing_cfgs="$(comm -23 "$expected_cfgs" "$actual_cfgs")"
extra_cfgs="$(comm -13 "$expected_cfgs" "$actual_cfgs")"
if [[ -n "$missing_cfgs" ]]; then
  echo "documented TLA configurations are missing:" >&2
  printf '%s\n' "$missing_cfgs" >&2
  exit 1
fi
if [[ -n "$extra_cfgs" ]]; then
  echo "unlisted TLA configurations are present:" >&2
  printf '%s\n' "$extra_cfgs" >&2
  exit 1
fi

actual_safety_count="$(find "$tla_dir" -maxdepth 1 -type f -name '*.cfg' \
  ! -name '*.counterexample.cfg' ! -name '*.progress.cfg' | wc -l | tr -d '[:space:]')"
actual_counterexample_count="$(find "$tla_dir" -maxdepth 1 -type f -name '*.counterexample.cfg' | wc -l | tr -d '[:space:]')"
actual_cfg_count="$(find "$tla_dir" -maxdepth 1 -type f -name '*.cfg' | wc -l | tr -d '[:space:]')"
if (( actual_safety_count != expected_normal_count ||
      actual_counterexample_count != expected_counterexample_count ||
      actual_cfg_count != expected_cfg_count )); then
  echo "TLA configuration count drifted: expected ${expected_normal_count} safety + ${expected_progress_count} progress + ${expected_counterexample_count} counterexamples = ${expected_cfg_count}, found ${actual_safety_count} + ${actual_progress_count} + ${actual_counterexample_count} = ${actual_cfg_count}" >&2
  exit 1
fi

if command -v tlc >/dev/null 2>&1; then
  tlc_cmd=(tlc)
else
  if [[ -n "${TLA2TOOLS_JAR:-}" && -f "${TLA2TOOLS_JAR}" ]]; then
    jar_path="$TLA2TOOLS_JAR"
  else
    jar_dir="$(mktemp -d)"
    jar_path="$jar_dir/tla2tools.jar"
    curl -fsSL -o "$jar_path" \
      https://github.com/tlaplus/tlaplus/releases/latest/download/tla2tools.jar
  fi
  tlc_cmd=(java -cp "$jar_path" tlc2.TLC)
fi

for model in "${normal_models[@]}"; do
  spec="$tla_dir/$model.tla"
  cfg="$tla_dir/$model.cfg"
  metadir="$(mktemp -d)"
  echo "=== $model.tla ==="
  "${tlc_cmd[@]}" -workers "$tlc_workers" -metadir "$metadir" -config "$cfg" "$spec"
  rm -rf "$metadir"
  unset metadir
done

for progress_config in "${progress_configs[@]}"; do
  progress_model="${progress_config%.progress}"
  progress_spec="$tla_dir/$progress_model.tla"
  progress_cfg="$tla_dir/$progress_config.cfg"
  metadir="$(mktemp -d)"
  echo "=== $progress_config.cfg ==="
  "${tlc_cmd[@]}" -workers "$tlc_workers" -metadir "$metadir" \
    -config "$progress_cfg" "$progress_spec"
  rm -rf "$metadir"
  unset metadir
done

for row in "${counterexample_models[@]}"; do
  model="${row%%|*}"
  rest="${row#*|}"
  cfg_suffix="${rest%%|*}"
  expected="${rest#*|}"
  counterexample_cfg="$tla_dir/$model$cfg_suffix.cfg"
  counterexample_spec="$tla_dir/$model.tla"
  if [[ ! -f "$counterexample_cfg" || ! -f "$counterexample_spec" ]]; then
    echo "listed counterexample configuration is missing: $model$cfg_suffix.cfg" >&2
    exit 1
  fi

  metadir="$(mktemp -d)"
  counterexample_log="$metadir/tlc.log"
  set +e
  "${tlc_cmd[@]}" -workers "$tlc_workers" -metadir "$metadir" \
    -config "$counterexample_cfg" "$counterexample_spec" >"$counterexample_log" 2>&1
  status=$?
  set -e
  if [[ "$status" -eq 0 ]] || ! grep -Eq "$expected" "$counterexample_log"; then
    cat "$counterexample_log"
    echo "expected $model$cfg_suffix counterexample was not observed" >&2
    exit 1
  fi
  if [[ "$model" == "ResourceLifetime" ]] &&
     { ! grep -Eq "<StageInitializerUpload[ (]" "$counterexample_log" ||
       ! grep -Eq "<DestroyResource[ (]" "$counterexample_log" ||
       ! grep -Eq "<FreeResource[ (]" "$counterexample_log"; }; then
    cat "$counterexample_log"
    echo "expected ResourceLifetime historical trace was not observed" >&2
    exit 1
  fi
  echo "=== $model$cfg_suffix.cfg (expected failure) ==="
  echo "expected invariant counterexample observed: $expected"
  rm -rf "$metadir"
  unset metadir
done

echo "TLA verification passed: ${expected_normal_count} safety + ${expected_progress_count} progress + ${expected_counterexample_count} expected counterexamples = ${expected_cfg_count} configurations"
