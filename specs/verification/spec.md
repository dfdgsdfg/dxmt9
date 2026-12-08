---
type: "Spec"
title: "Verification Specification"
description: "Active bounded formal inventory for DirectWireEncode and shared protocols."
tags: [specs, verification, spec]
---

# Verification Specification

## Architecture and ownership

DirectWireEncode is the sole documented execution architecture. Its lifecycle
and state models replace the retired replay, final-slot, frame-graph, tape,
session and parallel-pass models. Cutover is in progress; T17 Wine correctness
and T18 matched observer-off performance qualification are next, not implied by
removal of legacy proof artifacts.

PE owns recording and StateBlock semantics, unix ingress owns validation and
capture, the bounded FIFO owns ordering, Encode owns Metal/state, and GPU/Finish
owns sequence completion/reclaim. Presenter and tracing retain their independent
protocol models. Retained queue/encoder models express shared safety contracts,
not permission to restore an alternative execution provider.

## Exact active TLC inventory

The runner `scripts/check/verify_tla.sh` declares **37 safety models + 4 progress
configurations + 98 expected counterexamples = 139 configurations**. Every
on-disk `.cfg` must be declared exactly once; missing pairs, duplicates, extras
and count drift fail before TLC. Generated helper modules are imports, not
standalone safety models.

| Owner | Safety models (`tla/<name>.tla` and `.cfg`) |
|---|---|
| DirectWireEncode | [`DirectWireEncodeLifecycle`](tla/DirectWireEncodeLifecycle.tla), [`DirectWireStateRefinement`](tla/DirectWireStateRefinement.tla) |
| Queue and completion | [`CommandQueue`](tla/CommandQueue.tla), [`ConcurrentProgressSignals`](tla/ConcurrentProgressSignals.tla), [`QueueLifecycleRefinement`](tla/QueueLifecycleRefinement.tla), [`StateBlockOrderedReplay`](tla/StateBlockOrderedReplay.tla) |
| Resources and synchronization | [`ResourceLifetime`](tla/ResourceLifetime.tla), [`WireObjectRegistry`](tla/WireObjectRegistry.tla), [`BufferBackingVersioning`](tla/BufferBackingVersioning.tla), [`NoOverwriteByteRange`](tla/NoOverwriteByteRange.tla), [`LockScopeRefinement`](tla/LockScopeRefinement.tla), [`ProducerMarkReclaim`](tla/ProducerMarkReclaim.tla), [`AutogenMipGeneration`](tla/AutogenMipGeneration.tla) |
| Metal identity and encoders | [`DrawPsoIdentity`](tla/DrawPsoIdentity.tla), [`PsoSlotPublication`](tla/PsoSlotPublication.tla), [`EncoderLifecycle`](tla/EncoderLifecycle.tla) |
| PE recorder and StateBlock | [`PeRecorderCommit`](tla/PeRecorderCommit.tla), [`PeRecorderScalarProjection`](tla/PeRecorderScalarProjection.tla), [`PeRecorderSemanticProjection`](tla/PeRecorderSemanticProjection.tla), [`PeRecorderSettlement`](tla/PeRecorderSettlement.tla), [`PeRecorderTransition`](tla/PeRecorderTransition.tla), [`PeStateBlockTransaction`](tla/PeStateBlockTransaction.tla), [`PeStateBlockValues`](tla/PeStateBlockValues.tla), [`SegmentedTransportV1`](tla/SegmentedTransportV1.tla) |
| Presentation and WSI | [`DrawableToken`](tla/DrawableToken.tla), [`PresentFrameLatency`](tla/PresentFrameLatency.tla), [`PresentIdAba`](tla/PresentIdAba.tla), [`WsiPresenterReplacement`](tla/WsiPresenterReplacement.tla) |
| Queries | [`QuerySeqId`](tla/QuerySeqId.tla), [`QueryPublicationFence`](tla/QueryPublicationFence.tla), [`QueryCoveredPending`](tla/QueryCoveredPending.tla), [`QueryReplayReceipt`](tla/QueryReplayReceipt.tla), [`QueryInitializerFence`](tla/QueryInitializerFence.tla), [`QueryOcclusionResults`](tla/QueryOcclusionResults.tla) |
| Tracing | [`TracingBatchTransport`](tla/TracingBatchTransport.tla), [`TracingGpuRetirement`](tla/TracingGpuRetirement.tla), [`TracingSessionLifecycle`](tla/TracingSessionLifecycle.tla) |

### Progress configurations

- [DirectWireEncodeLifecycle.progress.cfg](tla/DirectWireEncodeLifecycle.progress.cfg)
- [QueryReplayReceipt.progress.cfg](tla/QueryReplayReceipt.progress.cfg)
- [TracingGpuRetirement.progress.cfg](tla/TracingGpuRetirement.progress.cfg)
- [TracingSessionLifecycle.progress.cfg](tla/TracingSessionLifecycle.progress.cfg)

### Expected counterexamples

Every configuration below must fail at its named runner predicate, rather than
merely return a nonzero process status. ResourceLifetime additionally requires
the historical staged-upload/destroy/free trace. A negative control turning
green is a verification failure.

- [DirectWireEncodeLifecycle.mutation-reorder.counterexample.cfg](tla/DirectWireEncodeLifecycle.mutation-reorder.counterexample.cfg)
- [DirectWireEncodeLifecycle.post-effect-skip-drain.counterexample.cfg](tla/DirectWireEncodeLifecycle.post-effect-skip-drain.counterexample.cfg)
- [DirectWireEncodeLifecycle.premature-slab-reuse.counterexample.cfg](tla/DirectWireEncodeLifecycle.premature-slab-reuse.counterexample.cfg)
- [DirectWireEncodeLifecycle.stale-snapshot.counterexample.cfg](tla/DirectWireEncodeLifecycle.stale-snapshot.counterexample.cfg)
- [DirectWireStateRefinement.lost-pending-clear.counterexample.cfg](tla/DirectWireStateRefinement.lost-pending-clear.counterexample.cfg)
- [DirectWireStateRefinement.missed-raw-hazard.counterexample.cfg](tla/DirectWireStateRefinement.missed-raw-hazard.counterexample.cfg)
- [DirectWireStateRefinement.missing-reopen-dirty.counterexample.cfg](tla/DirectWireStateRefinement.missing-reopen-dirty.counterexample.cfg)
- [LockScopeRefinement.missing-prepublish-flush.counterexample.cfg](tla/LockScopeRefinement.missing-prepublish-flush.counterexample.cfg)
- [LockScopeRefinement.stale-destination.counterexample.cfg](tla/LockScopeRefinement.stale-destination.counterexample.cfg)
- [LockScopeRefinement.unretained-input.counterexample.cfg](tla/LockScopeRefinement.unretained-input.counterexample.cfg)
- [LockScopeRefinement.wrong-backing-collapse.counterexample.cfg](tla/LockScopeRefinement.wrong-backing-collapse.counterexample.cfg)
- [NoOverwriteByteRange.counterexample.cfg](tla/NoOverwriteByteRange.counterexample.cfg)
- [PeRecorderCommit.early-reset.counterexample.cfg](tla/PeRecorderCommit.early-reset.counterexample.cfg)
- [PeRecorderCommit.parent-before-alias.counterexample.cfg](tla/PeRecorderCommit.parent-before-alias.counterexample.cfg)
- [PeRecorderCommit.stuck-success.counterexample.cfg](tla/PeRecorderCommit.stuck-success.counterexample.cfg)
- [PeRecorderScalarProjection.category.counterexample.cfg](tla/PeRecorderScalarProjection.category.counterexample.cfg)
- [PeRecorderScalarProjection.duplicate.counterexample.cfg](tla/PeRecorderScalarProjection.duplicate.counterexample.cfg)
- [PeRecorderScalarProjection.key.counterexample.cfg](tla/PeRecorderScalarProjection.key.counterexample.cfg)
- [PeRecorderScalarProjection.missing.counterexample.cfg](tla/PeRecorderScalarProjection.missing.counterexample.cfg)
- [PeRecorderScalarProjection.no-token.counterexample.cfg](tla/PeRecorderScalarProjection.no-token.counterexample.cfg)
- [PeRecorderScalarProjection.record-ordinal.counterexample.cfg](tla/PeRecorderScalarProjection.record-ordinal.counterexample.cfg)
- [PeRecorderScalarProjection.source-ordinal.counterexample.cfg](tla/PeRecorderScalarProjection.source-ordinal.counterexample.cfg)
- [PeRecorderScalarProjection.value.counterexample.cfg](tla/PeRecorderScalarProjection.value.counterexample.cfg)
- [PeRecorderSemanticProjection.aba.counterexample.cfg](tla/PeRecorderSemanticProjection.aba.counterexample.cfg)
- [PeRecorderSemanticProjection.bridge-retry.counterexample.cfg](tla/PeRecorderSemanticProjection.bridge-retry.counterexample.cfg)
- [PeRecorderSemanticProjection.capture-retract.counterexample.cfg](tla/PeRecorderSemanticProjection.capture-retract.counterexample.cfg)
- [PeRecorderSemanticProjection.missing-range.counterexample.cfg](tla/PeRecorderSemanticProjection.missing-range.counterexample.cfg)
- [PeRecorderSemanticProjection.missing-source.counterexample.cfg](tla/PeRecorderSemanticProjection.missing-source.counterexample.cfg)
- [PeRecorderSemanticProjection.wrong-identity.counterexample.cfg](tla/PeRecorderSemanticProjection.wrong-identity.counterexample.cfg)
- [PeRecorderSemanticProjection.wrong-producer.counterexample.cfg](tla/PeRecorderSemanticProjection.wrong-producer.counterexample.cfg)
- [PeRecorderSemanticProjection.wrong-record.counterexample.cfg](tla/PeRecorderSemanticProjection.wrong-record.counterexample.cfg)
- [PeRecorderSemanticProjection.wrong-source.counterexample.cfg](tla/PeRecorderSemanticProjection.wrong-source.counterexample.cfg)
- [PeRecorderSemanticProjection.wrong-value.counterexample.cfg](tla/PeRecorderSemanticProjection.wrong-value.counterexample.cfg)
- [PeRecorderSettlement.bridge-retry.counterexample.cfg](tla/PeRecorderSettlement.bridge-retry.counterexample.cfg)
- [PeRecorderSettlement.capacity-pre-consume.counterexample.cfg](tla/PeRecorderSettlement.capacity-pre-consume.counterexample.cfg)
- [PeRecorderSettlement.capture-retract.counterexample.cfg](tla/PeRecorderSettlement.capture-retract.counterexample.cfg)
- [PeRecorderSettlement.early-reset.counterexample.cfg](tla/PeRecorderSettlement.early-reset.counterexample.cfg)
- [PeRecorderTransition.accepted-witness.counterexample.cfg](tla/PeRecorderTransition.accepted-witness.counterexample.cfg)
- [PeRecorderTransition.consume-witness.counterexample.cfg](tla/PeRecorderTransition.consume-witness.counterexample.cfg)
- [PeRecorderTransition.counterexample.cfg](tla/PeRecorderTransition.counterexample.cfg)
- [PeRecorderTransition.prior-pending.counterexample.cfg](tla/PeRecorderTransition.prior-pending.counterexample.cfg)
- [PeRecorderTransition.stale.counterexample.cfg](tla/PeRecorderTransition.stale.counterexample.cfg)
- [PeStateBlockTransaction.lost-duplicate.counterexample.cfg](tla/PeStateBlockTransaction.lost-duplicate.counterexample.cfg)
- [PeStateBlockTransaction.no-poison.counterexample.cfg](tla/PeStateBlockTransaction.no-poison.counterexample.cfg)
- [PeStateBlockTransaction.no-release.counterexample.cfg](tla/PeStateBlockTransaction.no-release.counterexample.cfg)
- [PeStateBlockTransaction.poison-leak.counterexample.cfg](tla/PeStateBlockTransaction.poison-leak.counterexample.cfg)
- [PeStateBlockTransaction.stale-capability.counterexample.cfg](tla/PeStateBlockTransaction.stale-capability.counterexample.cfg)
- [PeStateBlockTransaction.stale-open.counterexample.cfg](tla/PeStateBlockTransaction.stale-open.counterexample.cfg)
- [PeStateBlockValues.failed-capture.counterexample.cfg](tla/PeStateBlockValues.failed-capture.counterexample.cfg)
- [PeStateBlockValues.mutable-tracked.counterexample.cfg](tla/PeStateBlockValues.mutable-tracked.counterexample.cfg)
- [PeStateBlockValues.stale-apply.counterexample.cfg](tla/PeStateBlockValues.stale-apply.counterexample.cfg)
- [ProducerMarkReclaim.capture.counterexample.cfg](tla/ProducerMarkReclaim.capture.counterexample.cfg)
- [ProducerMarkReclaim.counterexample.cfg](tla/ProducerMarkReclaim.counterexample.cfg)
- [ProducerMarkReclaim.restamp.counterexample.cfg](tla/ProducerMarkReclaim.restamp.counterexample.cfg)
- [PsoSlotPublication.counterexample.cfg](tla/PsoSlotPublication.counterexample.cfg)
- [QueryCoveredPending.early-request.counterexample.cfg](tla/QueryCoveredPending.early-request.counterexample.cfg)
- [QueryCoveredPending.early-wake.counterexample.cfg](tla/QueryCoveredPending.early-wake.counterexample.cfg)
- [QueryCoveredPending.identity.counterexample.cfg](tla/QueryCoveredPending.identity.counterexample.cfg)
- [QueryCoveredPending.terminal.counterexample.cfg](tla/QueryCoveredPending.terminal.counterexample.cfg)
- [QueryCoveredPending.upload.counterexample.cfg](tla/QueryCoveredPending.upload.counterexample.cfg)
- [QueryInitializerFence.capacity.counterexample.cfg](tla/QueryInitializerFence.capacity.counterexample.cfg)
- [QueryInitializerFence.ignore-upload.counterexample.cfg](tla/QueryInitializerFence.ignore-upload.counterexample.cfg)
- [QueryInitializerFence.signal-only.counterexample.cfg](tla/QueryInitializerFence.signal-only.counterexample.cfg)
- [QueryOcclusionResults.missing-failure.counterexample.cfg](tla/QueryOcclusionResults.missing-failure.counterexample.cfg)
- [QueryOcclusionResults.read-before-fence.counterexample.cfg](tla/QueryOcclusionResults.read-before-fence.counterexample.cfg)
- [QueryOcclusionResults.stale-redirect.counterexample.cfg](tla/QueryOcclusionResults.stale-redirect.counterexample.cfg)
- [QueryPublicationFence.drop-request.counterexample.cfg](tla/QueryPublicationFence.drop-request.counterexample.cfg)
- [QueryPublicationFence.early-completion.counterexample.cfg](tla/QueryPublicationFence.early-completion.counterexample.cfg)
- [QueryPublicationFence.ignore-failure.counterexample.cfg](tla/QueryPublicationFence.ignore-failure.counterexample.cfg)
- [QueryPublicationFence.old-issue.counterexample.cfg](tla/QueryPublicationFence.old-issue.counterexample.cfg)
- [QueryPublicationFence.retire-on-publish.counterexample.cfg](tla/QueryPublicationFence.retire-on-publish.counterexample.cfg)
- [QueryReplayReceipt.ignore-superseded.counterexample.cfg](tla/QueryReplayReceipt.ignore-superseded.counterexample.cfg)
- [QueryReplayReceipt.ignore-terminal-reset.counterexample.cfg](tla/QueryReplayReceipt.ignore-terminal-reset.counterexample.cfg)
- [QueryReplayReceipt.missing-completion.counterexample.cfg](tla/QueryReplayReceipt.missing-completion.counterexample.cfg)
- [QueryReplayReceipt.missing-gpu-completion.counterexample.cfg](tla/QueryReplayReceipt.missing-gpu-completion.counterexample.cfg)
- [QueryReplayReceipt.mutable-receipt.counterexample.cfg](tla/QueryReplayReceipt.mutable-receipt.counterexample.cfg)
- [ResourceLifetime.counterexample.cfg](tla/ResourceLifetime.counterexample.cfg)
- [SegmentedTransportV1.fallback-after-effect.counterexample.cfg](tla/SegmentedTransportV1.fallback-after-effect.counterexample.cfg)
- [SegmentedTransportV1.lost-checkpoint.counterexample.cfg](tla/SegmentedTransportV1.lost-checkpoint.counterexample.cfg)
- [SegmentedTransportV1.missing-wake.counterexample.cfg](tla/SegmentedTransportV1.missing-wake.counterexample.cfg)
- [SegmentedTransportV1.partial-adoption.counterexample.cfg](tla/SegmentedTransportV1.partial-adoption.counterexample.cfg)
- [SegmentedTransportV1.partial-ledger.counterexample.cfg](tla/SegmentedTransportV1.partial-ledger.counterexample.cfg)
- [SegmentedTransportV1.partial-reservation.counterexample.cfg](tla/SegmentedTransportV1.partial-reservation.counterexample.cfg)
- [StateBlockOrderedReplay.non-fifo.counterexample.cfg](tla/StateBlockOrderedReplay.non-fifo.counterexample.cfg)
- [TracingBatchTransport.early-publication.counterexample.cfg](tla/TracingBatchTransport.early-publication.counterexample.cfg)
- [TracingBatchTransport.early-recycle.counterexample.cfg](tla/TracingBatchTransport.early-recycle.counterexample.cfg)
- [TracingBatchTransport.live-reuse.counterexample.cfg](tla/TracingBatchTransport.live-reuse.counterexample.cfg)
- [TracingGpuRetirement.early-publication.counterexample.cfg](tla/TracingGpuRetirement.early-publication.counterexample.cfg)
- [TracingGpuRetirement.early-retire.counterexample.cfg](tla/TracingGpuRetirement.early-retire.counterexample.cfg)
- [TracingGpuRetirement.early-reuse.counterexample.cfg](tla/TracingGpuRetirement.early-reuse.counterexample.cfg)
- [TracingGpuRetirement.reader-retire.counterexample.cfg](tla/TracingGpuRetirement.reader-retire.counterexample.cfg)
- [TracingGpuRetirement.session-reuse.counterexample.cfg](tla/TracingGpuRetirement.session-reuse.counterexample.cfg)
- [TracingGpuRetirement.stale-ticket.counterexample.cfg](tla/TracingGpuRetirement.stale-ticket.counterexample.cfg)
- [TracingSessionLifecycle.append-after-seal.counterexample.cfg](tla/TracingSessionLifecycle.append-after-seal.counterexample.cfg)
- [TracingSessionLifecycle.late-admission.counterexample.cfg](tla/TracingSessionLifecycle.late-admission.counterexample.cfg)
- [TracingSessionLifecycle.premature-seal.counterexample.cfg](tla/TracingSessionLifecycle.premature-seal.counterexample.cfg)
- [TracingSessionLifecycle.reuse-before-quiescence.counterexample.cfg](tla/TracingSessionLifecycle.reuse-before-quiescence.counterexample.cfg)
- [TracingSessionLifecycle.stale-generation.counterexample.cfg](tla/TracingSessionLifecycle.stale-generation.counterexample.cfg)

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
- **Live audit and provenance receipt:** `scripts/tools/audit_shader_agx.py`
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
