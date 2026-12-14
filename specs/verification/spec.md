---
type: "Spec"
title: "Verification Specification"
description: "Active bounded formal inventory for DirectWireEncode and shared protocols."
tags: [specs, verification, spec]
---

# Verification Specification

## Architecture and ownership

DirectWireEncode on Metal 4 is the sole execution architecture.

PE owns recording and StateBlock semantics, unix ingress owns validation and
capture, the bounded FIFO owns ordering, Encode owns Metal 4/state, and
GPU/Finish owns sequence completion/reclaim. Presenter and tracing retain their
independent protocol models.

## Exact active TLC inventory

The runner `scripts/check/verify_tla.sh` declares **90 safety models + 4 progress
configurations + 235 expected counterexamples = 329 configurations**. Every
on-disk `.cfg` must be declared exactly once; missing pairs, duplicates, extras
and count drift fail before TLC. Generated helper modules are imports, not
standalone safety models.

| Owner | Safety models (`tla/<name>.tla` and `.cfg`) |
|---|---|
| DirectWireEncode & pass DAG | [`DirectWireEncodeLifecycle`](tla/DirectWireEncodeLifecycle.tla), [`DirectWireStateRefinement`](tla/DirectWireStateRefinement.tla), [`DirectBindingShadowRefinement`](tla/DirectBindingShadowRefinement.tla), [`ChunkPassDagRefinement`](tla/ChunkPassDagRefinement.tla), [`CrossChunkRenderGraph`](tla/CrossChunkRenderGraph.tla), [`PassStoreElisionRefinement`](tla/PassStoreElisionRefinement.tla), [`RenderPassLoadAndMemoryless`](tla/RenderPassLoadAndMemoryless.tla), [`TbdrBarrierLiveness`](tla/TbdrBarrierLiveness.tla), [`TbdrPassReorderAndSubpassFusion`](tla/TbdrPassReorderAndSubpassFusion.tla), [`LiveSubpassTileRewriteAndHoistExecution`](tla/LiveSubpassTileRewriteAndHoistExecution.tla), [`MultiSubpassTbdrFusion`](tla/MultiSubpassTbdrFusion.tla), [`Metal4PassFenceAndVisibility`](tla/Metal4PassFenceAndVisibility.tla), [`MultiReaderFenceAndPresentSync`](tla/MultiReaderFenceAndPresentSync.tla), [`DualMaskConstUploadAndHazardRetirement`](tla/DualMaskConstUploadAndHazardRetirement.tla), [`DepthAspectOmissionAndFixedPointIr`](tla/DepthAspectOmissionAndFixedPointIr.tla) |
| Queue, SPSC & shared rings | [`CommandQueue`](tla/CommandQueue.tla), [`ConcurrentProgressSignals`](tla/ConcurrentProgressSignals.tla), [`QueueLifecycleRefinement`](tla/QueueLifecycleRefinement.tla), [`StateBlockOrderedReplay`](tla/StateBlockOrderedReplay.tla), [`SharedCommandRing`](tla/SharedCommandRing.tla), [`SharedCommandRingDoorbell`](tla/SharedCommandRingDoorbell.tla), [`SharedUploadRing`](tla/SharedUploadRing.tla), [`SharedUploadRingConsumerTracker`](tla/SharedUploadRingConsumerTracker.tla), [`UmaConstRingDirectBind`](tla/UmaConstRingDirectBind.tla), [`PackedSuballocTrimAndUploadCursor`](tla/PackedSuballocTrimAndUploadCursor.tla), [`DirectRingPayloadAndUploadCommit`](tla/DirectRingPayloadAndUploadCommit.tla), [`ChunkSharedHandlesAndRingCacheLine`](tla/ChunkSharedHandlesAndRingCacheLine.tla), [`ZeroCopyUmaRingAndRename`](tla/ZeroCopyUmaRingAndRename.tla), [`UmaTextureUploadAndDynamicStream`](tla/UmaTextureUploadAndDynamicStream.tla), [`UmaSliceOverrideAndRingFlush`](tla/UmaSliceOverrideAndRingFlush.tla), [`DirectDynamicSlabRingAndConstBuckets`](tla/DirectDynamicSlabRingAndConstBuckets.tla), [`DenseResourceIdAndSpscQueue`](tla/DenseResourceIdAndSpscQueue.tla), [`SpscQueuePagedArenaAndCommitOptsPool`](tla/SpscQueuePagedArenaAndCommitOptsPool.tla), [`ConstRingCrossCbRetentionAndPresentPacing`](tla/ConstRingCrossCbRetentionAndPresentPacing.tla), [`ConstBankSliceCacheRetention`](tla/ConstBankSliceCacheRetention.tla), [`SharedRingPresentPacingAndLazyArena`](tla/SharedRingPresentPacingAndLazyArena.tla) |
| Resources & synchronization | [`ResourceLifetime`](tla/ResourceLifetime.tla), [`ReplayWaterlineAndNoSharedPtr`](tla/ReplayWaterlineAndNoSharedPtr.tla), [`WireObjectRegistry`](tla/WireObjectRegistry.tla), [`DirectWireWarmPinCache`](tla/DirectWireWarmPinCache.tla), [`LockFreeHandleCache`](tla/LockFreeHandleCache.tla), [`BufferBackingVersioning`](tla/BufferBackingVersioning.tla), [`ZeroCopyManagedUmaAndLockSplit`](tla/ZeroCopyManagedUmaAndLockSplit.tla), [`DynamicBufferStagedRingRefinement`](tla/DynamicBufferStagedRingRefinement.tla), [`NoOverwriteByteRange`](tla/NoOverwriteByteRange.tla), [`LockScopeRefinement`](tla/LockScopeRefinement.tla), [`ProducerMarkReclaim`](tla/ProducerMarkReclaim.tla), [`SurfaceUploadRing`](tla/SurfaceUploadRing.tla), [`InlineTextureStaging`](tla/InlineTextureStaging.tla), [`HeapUntrackedAndMirrorDedup`](tla/HeapUntrackedAndMirrorDedup.tla), [`AutogenMipGeneration`](tla/AutogenMipGeneration.tla), [`TrackCMemoryAndPassClosure`](tla/TrackCMemoryAndPassClosure.tla) |
| Metal 4, PSO & encoders | [`DrawPsoIdentity`](tla/DrawPsoIdentity.tla), [`PsoSlotPublication`](tla/PsoSlotPublication.tla), [`AsyncPsoPrefetch`](tla/AsyncPsoPrefetch.tla), [`FunctionConstantSpecialization`](tla/FunctionConstantSpecialization.tla), [`VsConstantBankSplit`](tla/VsConstantBankSplit.tla), [`EncoderLifecycle`](tla/EncoderLifecycle.tla), [`Metal4CommandAllocatorAndSync`](tla/Metal4CommandAllocatorAndSync.tla), [`EncodeInitResidencyAndCompletionPool`](tla/EncodeInitResidencyAndCompletionPool.tla), [`Metal4ArchiveAndCrossFrameElision`](tla/Metal4ArchiveAndCrossFrameElision.tla), [`LayeredArchiveMultiGenAndSubBankConsts`](tla/LayeredArchiveMultiGenAndSubBankConsts.tla), [`ArchiveCompactionSafety`](tla/ArchiveCompactionSafety.tla), [`ShaderDualBackendCache`](tla/ShaderDualBackendCache.tla), [`DirectAirDefaultPromotionAndTileInput`](tla/DirectAirDefaultPromotionAndTileInput.tla), [`UnifiedShaderIrPipeline`](tla/UnifiedShaderIrPipeline.tla), [`AirDynamicBankSwitch`](tla/AirDynamicBankSwitch.tla) |
| PE recorder & StateBlock | [`PeRecorderCommit`](tla/PeRecorderCommit.tla), [`PeRecorderSettlement`](tla/PeRecorderSettlement.tla), [`PeRecorderTransition`](tla/PeRecorderTransition.tla), [`PeDeferredUnixRelease`](tla/PeDeferredUnixRelease.tla), [`PeConstCutAndEventStallKick`](tla/PeConstCutAndEventStallKick.tla), [`PeHotPathDietAndInlineBind`](tla/PeHotPathDietAndInlineBind.tla), [`PeStateBlockTransaction`](tla/PeStateBlockTransaction.tla), [`PeStateBlockValues`](tla/PeStateBlockValues.tla) |
| Presentation & WSI | [`PresentFrameLatency`](tla/PresentFrameLatency.tla), [`PresentIdAba`](tla/PresentIdAba.tla), [`PresentCbSplit`](tla/PresentCbSplit.tla), [`WsiPresenterReplacement`](tla/WsiPresenterReplacement.tla) |
| Queries | [`QuerySeqId`](tla/QuerySeqId.tla), [`QueryPublicationFence`](tla/QueryPublicationFence.tla), [`QueryCoveredPending`](tla/QueryCoveredPending.tla), [`QueryReplayReceipt`](tla/QueryReplayReceipt.tla), [`QueryInitializerFence`](tla/QueryInitializerFence.tla), [`QueryOcclusionResults`](tla/QueryOcclusionResults.tla), [`SharedQueryTable`](tla/SharedQueryTable.tla) |
| Tracing | [`TracingBatchTransport`](tla/TracingBatchTransport.tla), [`TracingGpuRetirement`](tla/TracingGpuRetirement.tla), [`TracingSessionLifecycle`](tla/TracingSessionLifecycle.tla) |

### Progress configurations

- [DirectWireEncodeLifecycle.progress.cfg](tla/DirectWireEncodeLifecycle.progress.cfg)
- [QueryReplayReceipt.progress.cfg](tla/QueryReplayReceipt.progress.cfg)
- [TracingGpuRetirement.progress.cfg](tla/TracingGpuRetirement.progress.cfg)
- [TracingSessionLifecycle.progress.cfg](tla/TracingSessionLifecycle.progress.cfg)

### Expected counterexamples

Every counterexample configuration declared in `scripts/check/verify_tla.sh`
(235 total) must fail at its named runner predicate, rather than merely return
a nonzero process status. `ResourceLifetime` additionally requires the
historical staged-upload/destroy/free trace. A negative control turning green
is a verification failure. `scripts/check/verify_tla.sh` is the single
authoritative manifest checked against disk on every run.

## Execution and evidence limits

Run `bash scripts/check/verify_tla.sh` (or `dxmt9-verify-tla`). Set
`TLA2TOOLS_JAR` to an available TLC jar and optionally `DXMT9_TLC_WORKERS`;
the runner otherwise uses installed `tlc` or downloads the tools jar.
The runner checks generated PE vocabulary freshness before model checking.
Each model's constants and corresponding `.cfg` define its finite domain;
reviewers must compare those bounds with live capacities rather than treating
bounded success as an unbounded proof.

Safety/progress configurations must pass; negative configurations must produce
the exact expected invariant or temporal violation. Lifecycle failure must
preserve prefix-drain-before-release, no retry after effects, exact backing
capture and completion waterlines. State refinement compares serial D3D9
semantics with dirty-mask re-emission, pending-clear flush and alias hazards.

Generated PE tables bind production vocabulary, not automatically every C++
transition. Shared native predicates and fake-backend tests supply code-level
binding. No TLC result proves arbitrary C++ memory ordering, PE byte layout,
allocator behavior, Metal driver/API semantics, concrete shader bytes, pixels
or performance. Deterministic GPU/Wine evidence and T17/T18 remain separately
required by [requirements.md](requirements.md) and the
[DirectWireEncode evidence tracker](../backend/direct-wire-encode/gap.md).

## Offline AGX shader verification

Traceability: `R-VERIF-9.1`–`9.6`, `R-CORE-SHADER-8.12`.

- **Pinned disassembler isolation:** `subprojects/applegpu/` vendors the
  unmodified BSD-3-Clause `dougallj/applegpu` disassembler and archive extractor
  (`28dd80468d4a6c94fa4dac34ed488196f5fedc5f`), verified by
  `scripts/check/check_applegpu_pin.py` (`dxmt9-applegpu-pin`). It is built
  only on native darwin dev/test runs and never linked into PE or unix runtime
  binaries.
- **Manifest and parity audit:** `tests/native/shader/agx/MANIFEST.toml`
  inventories upstream provenance, policy exclusions, committed control
  fixtures under `tests/native/shader/agx/fixtures/`, and live `dxmt9` cases.
  `scripts/check/check_shader_agx_manifest.py` (`dxmt9-shader-agx-manifest-check`
  plus negative tests in `dxmt9-test-check-shader-agx-manifest`) enforces
  SHA-256 disk parity and emitter case-ID parity without Metal/GPU dependencies.
- **Live audit and provenance receipt:** `scripts/check/audit_shader_agx.py`
  (`dxmt9-shader-agx-audit`) chains `dxmt9-agx-case-emitter` (production
  `makeDrawShaderSource` + `resolveVSOutLayoutForShaderPair`),
  `dxmt9-agx-archive-compile` (`MTLBinaryArchive` compilation),
  `dxmt9-applegpu-archive-extractor`, and `disassemble.py`, emitting a
  `dxmt9.agx_audit_receipt.v1` JSON receipt (`agx_audit_receipt.json` under
  the test build dir).
- **Explicit exclusions:** Offline G13 disassembly verifies Metal-compiled
  instruction and register shape (`stack_store`/`stack_load`, `uniform_store`,
  `sample_mask`, `zs_emit`, `sin_pt_1`/`sin_pt_2`, `.sat`, `fmadd16`). It does
  not prove D3D9 pixel parity, runtime memory bandwidth, or non-G13 hardware
  variants, and does not replace `shader_runner_dxmt9` or Xcode encoder
  counters.
