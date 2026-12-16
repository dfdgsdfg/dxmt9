---
type: "Spec"
title: "Verification Specification"
description: "Bounded models, temporal controls, generated implementation checks and cost-guided discovery."
tags: [specs, verification, spec]
---

# Verification Specification

## Architecture and ownership

DirectWireEncode on Metal 4 is the sole execution architecture.

PE owns recording and StateBlock semantics, unix ingress owns validation and
capture, the bounded FIFO owns ordering, Encode owns Metal 4/state, and
GPU/Finish owns sequence completion/reclaim. Presenter and tracing retain their
independent protocol models.

## Temporal evidence

For [R-VERIF-6.8 and 6.9](requirements.md#6-verification-evidence), map each
trigger and terminal effect to the same operation, generation and owner.
Model a handoff only where production can yield or another owner can act.
Keep the submitted prefix, completed work and observed result distinct.
Check the trigger is reachable and that the intended control can strand it.

| Claim about a query | Evidence and limit |
|---|---|
| Safety at every transition | [Safety config](tla/PeQuerySubmissionHints.cfg) checks `CoverageSound` and `NoEarlyResult`. A rejected hint cannot cover a pending FLUSH, and success requires readiness |
| Progress of one pending FLUSH | [Progress config](tla/PeQuerySubmissionHints.progress.cfg) checks `FlushProgress` under weak fairness of Submit, Complete and Read. Reset or a superseding issue cancels that obligation |
| Sensitivity to a lost request | With `SuppressFlush`, the [safety control](tla/PeQuerySubmissionHints.suppress-flush.counterexample.cfg) violates `CoverageSound`. The [temporal control](tla/PeQuerySubmissionHints.lost-progress.counterexample.cfg) violates `FlushProgress` when a polled request remains in Open forever with `covered = TRUE` |
| Production binding | [Scheduled queries](../../tests/native/pe/query_schedule.hpp) use the PE history, group budget, FLUSH predicate and occlusion readiness. The [event monitor](../../scripts/run_suites/query_monitor.py) compares each transition with an ordered reference. Real polling and public results require the [PE fixtures](../d3d9/queries/spec.md) |

The [temporal campaign](../../tests/ephyra/README.md#search-temporal-schedules)
binds `CoverageSound`, `NoEarlyResult`, `FlushProgress` and `CutAfterEnd` to
positive configurations and named negative controls. With TLC enabled, each
supported counterexample is projected onto the tracked issue and checked
against the native mutant. Projection compares phase, coverage, polling and
GPU readiness. It does not reproduce every model policy or prove fairness in
the runtime. Unsupported traces fail the import.

For a counterexample, check that its schedule is feasible in the current
implementation. Reproduce a code defect with controlled actions. For an
abstraction error, document the production evidence and recheck both
configurations. Retain the model and config identities, TLC version,
bounds, source revision including local changes, outcome and trace location.
Revisit this mapping whenever code, ownership or synchronization changes.

## Generated implementation checks

The [test matrix](../tests/spec.md#evidence-selection) applies to both native
properties and opt-in campaigns. The [registry](../../tests/ephyra/MANIFEST.toml)
maps targets to C ABI entries, requirements, model names and exclusions.
The [local Rust drivers](../../tests/ephyra/README.md) use deterministic
generation. LLVM reports inform manual improvements. The upstream pin alone
does not establish coverage-guided evolution.

| Boundary | Existing observation | Separate claim |
|---|---|---|
| `v2_wire_validator` | Generated valid and malformed bytes, rejection and output spans | Input length cannot reveal internal scan complexity |
| `direct_state_differential` | `tests/ephyra/direct_state_abi.cpp` compares `Session::apply` effects against required dirty domains. `tests/native/metal/direct_wire_state_spec.cpp` pins color-write and alpha reference in `transitions` | Check isolated mutations after a clean draw. A batch can mask a missing dirty bit |
| `direct-encoder` | `benchmarks/direct_wire_reference.hpp` supplies `FakeMetalBackendOps` and `SerialReferenceOracle` for the same stream | Symbolic attachment contents need a Metal oracle for pixel claims |
| `query-lifecycle` | `tests/ephyra/query_lifecycle_abi.cpp` exercises `OcclusionResult` and waterlines | PE hint and submission decisions belong to `PeQueryStallTracker` and `PeOcclusionHintBudget` |

## Cost-guided search

[R-VERIF-8.10–8.13](requirements.md#8-optional-property-testing-fuzzing-and-cost-search)
define an optional search protocol. The [DirectWire search](../../tests/ephyra/README.md#search-directwire-costs)
retains one parent for RAW splits per draw and one for extra commits per
draw on identical bytes. It validates semantics before selection and after
each reduction. The standalone encoder driver's combined maximum remains
a diagnostic on its fixed stream.

The [PE paired check](../../tests/native/pe/pe_query_cost_prop_spec.cpp)
enumerates 1,152 histories with 1–8 qualified ENDs, 0–8 intervening records,
optional BEGIN, accepted or declined ring requests and a terminal FLUSH, close, reset
or stop. It compares grouped and disabled hints against a closed-form
distance sum. A successful cut publishes its prefix before the ring request.
A declined request can therefore leave published work. Neither grouped
outcome sets the individual coverage bit. A pending issue can request FLUSH
once and reuse that coverage on a second poll. Cancellation and outstanding
work are counted separately.

1. Choose a production decision, an independent correctness oracle and a
   counter at that boundary. Declare the input size range, scenario minima,
   per-objective retention limit, stopping budget and reduction predicate.
   Separate typical workload shapes from adversarial cases.
2. Start from a small valid trace. Mutate action order, spans, aliases,
   chunk cuts or completion placement within the legal grammar. Replay both
   policies from equivalent state on identical inputs. Check effects before
   scoring. Isolate any semantic failure or hard budget violation immediately.
3. For cost `C` and input work `W > 0`, rank by `C/W` or paired excess
   `(C_candidate - C_reference)/W` within the class. Keep raw counts and
   separate maxima per metric. Handle zero-work cases with explicit absolute
   bounds. Mutate the retained cases alongside fresh cases and record selection
   order so the search can be replayed.
4. Remove chunks, actions and redundant values while preserving identity,
   dependencies, scenario and the declared excess. Recheck the oracle and
   score from fresh state. Record both traces locally and graduate only the
   reproducible reduced input under [the seed rules](../../tests/ephyra/README.md#graduate-discoveries).

| Search example | Distinguishing inputs | Candidate observations |
|---|---|---|
| Query submission | Isolated qualifying OCCLUSION END versus bursts, intervening BEGIN, draw, writer close, FLUSH, reset | Attempts per qualifying END and intervening records to first covering publication. Count unresolved and cancelled obligations separately |
| Render passes and stores | Clean reads versus real alias hazards, partial clears and later aspect reads | Extra opens and stores per draw versus a legal reference, with RAW safety and attachment values preserved |
| Constants, bindings and chunk cuts | Sparse changes, repeated draws, A → B → A, 511/512/513 records and pending groups | Bytes uploaded per changed live byte, redundant binds and cuts per draw |
| Rings and shader lowering | Wrap under outstanding reads, repeated DISCARD, equivalent shader expressions | Fallbacks per upload or emitted instructions per source operation, with lifetime or shader semantics checked independently |

These are search examples. The [gap inventory](gap.md) identifies missing
automation and observations. An attempted hint is distinct from publication,
and record distance has no time unit. Use [clean paired measurements](../benchmarks/spec.md#comparison-eligibility)
to test a latency hypothesis.

## Exact active TLC inventory

The runner `scripts/check/verify_tla.sh` declares **92 safety models + 5 progress
configurations + 262 expected counterexamples = 359 configurations**. Every
on-disk `.cfg` must be declared exactly once; missing pairs, duplicates, extras
and count drift fail before TLC. Generated helper modules are imports, not
standalone safety models.

| Owner | Safety models (`tla/<name>.tla` and `.cfg`) |
|---|---|
| DirectWireEncode & pass DAG | [`CommandStreamRefinement`](tla/CommandStreamRefinement.tla), [`DirectWireEncodeLifecycle`](tla/DirectWireEncodeLifecycle.tla), [`DirectWireStateRefinement`](tla/DirectWireStateRefinement.tla), [`DirectBindingShadowRefinement`](tla/DirectBindingShadowRefinement.tla), [`ChunkPassDagRefinement`](tla/ChunkPassDagRefinement.tla), [`CrossChunkRenderGraph`](tla/CrossChunkRenderGraph.tla), [`PassStoreElisionRefinement`](tla/PassStoreElisionRefinement.tla), [`RenderPassLoadAndMemoryless`](tla/RenderPassLoadAndMemoryless.tla), [`TbdrBarrierLiveness`](tla/TbdrBarrierLiveness.tla), [`TbdrPassReorderAndSubpassFusion`](tla/TbdrPassReorderAndSubpassFusion.tla), [`LiveSubpassTileRewriteAndHoistExecution`](tla/LiveSubpassTileRewriteAndHoistExecution.tla), [`MultiSubpassTbdrFusion`](tla/MultiSubpassTbdrFusion.tla), [`Metal4PassFenceAndVisibility`](tla/Metal4PassFenceAndVisibility.tla), [`MultiReaderFenceAndPresentSync`](tla/MultiReaderFenceAndPresentSync.tla), [`DualMaskConstUploadAndHazardRetirement`](tla/DualMaskConstUploadAndHazardRetirement.tla), [`DepthAspectOmissionAndFixedPointIr`](tla/DepthAspectOmissionAndFixedPointIr.tla) |
| Queue, SPSC & shared rings | [`CommandQueue`](tla/CommandQueue.tla), [`ConcurrentProgressSignals`](tla/ConcurrentProgressSignals.tla), [`QueueLifecycleRefinement`](tla/QueueLifecycleRefinement.tla), [`StateBlockOrderedReplay`](tla/StateBlockOrderedReplay.tla), [`SharedCommandRing`](tla/SharedCommandRing.tla), [`SharedCommandRingDoorbell`](tla/SharedCommandRingDoorbell.tla), [`SharedUploadRing`](tla/SharedUploadRing.tla), [`SharedUploadRingConsumerTracker`](tla/SharedUploadRingConsumerTracker.tla), [`UmaConstRingDirectBind`](tla/UmaConstRingDirectBind.tla), [`PackedSuballocTrimAndUploadCursor`](tla/PackedSuballocTrimAndUploadCursor.tla), [`DirectRingPayloadAndUploadCommit`](tla/DirectRingPayloadAndUploadCommit.tla), [`ChunkSharedHandlesAndRingCacheLine`](tla/ChunkSharedHandlesAndRingCacheLine.tla), [`ZeroCopyUmaRingAndRename`](tla/ZeroCopyUmaRingAndRename.tla), [`UmaTextureUploadAndDynamicStream`](tla/UmaTextureUploadAndDynamicStream.tla), [`UmaSliceOverrideAndRingFlush`](tla/UmaSliceOverrideAndRingFlush.tla), [`DirectDynamicSlabRingAndConstBuckets`](tla/DirectDynamicSlabRingAndConstBuckets.tla), [`DenseResourceIdAndSpscQueue`](tla/DenseResourceIdAndSpscQueue.tla), [`SpscQueuePagedArenaAndCommitOptsPool`](tla/SpscQueuePagedArenaAndCommitOptsPool.tla), [`ConstRingCrossCbRetentionAndPresentPacing`](tla/ConstRingCrossCbRetentionAndPresentPacing.tla), [`ConstBankSliceCacheRetention`](tla/ConstBankSliceCacheRetention.tla), [`SharedRingPresentPacingAndLazyArena`](tla/SharedRingPresentPacingAndLazyArena.tla) |
| Resources & synchronization | [`ResourceLifetime`](tla/ResourceLifetime.tla), [`ReplayWaterlineAndNoSharedPtr`](tla/ReplayWaterlineAndNoSharedPtr.tla), [`WireObjectRegistry`](tla/WireObjectRegistry.tla), [`DirectWireWarmPinCache`](tla/DirectWireWarmPinCache.tla), [`LockFreeHandleCache`](tla/LockFreeHandleCache.tla), [`BufferBackingVersioning`](tla/BufferBackingVersioning.tla), [`ZeroCopyManagedUmaAndLockSplit`](tla/ZeroCopyManagedUmaAndLockSplit.tla), [`DynamicBufferStagedRingRefinement`](tla/DynamicBufferStagedRingRefinement.tla), [`NoOverwriteByteRange`](tla/NoOverwriteByteRange.tla), [`LockScopeRefinement`](tla/LockScopeRefinement.tla), [`ProducerMarkReclaim`](tla/ProducerMarkReclaim.tla), [`SurfaceUploadRing`](tla/SurfaceUploadRing.tla), [`InlineTextureStaging`](tla/InlineTextureStaging.tla), [`HeapUntrackedAndMirrorDedup`](tla/HeapUntrackedAndMirrorDedup.tla), [`AutogenMipGeneration`](tla/AutogenMipGeneration.tla), [`TrackCMemoryAndPassClosure`](tla/TrackCMemoryAndPassClosure.tla) |
| Metal 4, PSO & encoders | [`DrawPsoIdentity`](tla/DrawPsoIdentity.tla), [`PsoSlotPublication`](tla/PsoSlotPublication.tla), [`AsyncPsoPrefetch`](tla/AsyncPsoPrefetch.tla), [`FunctionConstantSpecialization`](tla/FunctionConstantSpecialization.tla), [`VsConstantBankSplit`](tla/VsConstantBankSplit.tla), [`EncoderLifecycle`](tla/EncoderLifecycle.tla), [`Metal4CommandAllocatorAndSync`](tla/Metal4CommandAllocatorAndSync.tla), [`EncodeInitResidencyAndCompletionPool`](tla/EncodeInitResidencyAndCompletionPool.tla), [`Metal4ArchiveAndCrossFrameElision`](tla/Metal4ArchiveAndCrossFrameElision.tla), [`LayeredArchiveMultiGenAndSubBankConsts`](tla/LayeredArchiveMultiGenAndSubBankConsts.tla), [`ArchiveCompactionSafety`](tla/ArchiveCompactionSafety.tla), [`ShaderDualBackendCache`](tla/ShaderDualBackendCache.tla), [`DirectAirDefaultPromotionAndTileInput`](tla/DirectAirDefaultPromotionAndTileInput.tla), [`UnifiedShaderIrPipeline`](tla/UnifiedShaderIrPipeline.tla), [`AirDynamicBankSwitch`](tla/AirDynamicBankSwitch.tla) |
| PE recorder & StateBlock | [`PeRecorderCommit`](tla/PeRecorderCommit.tla), [`PeRecorderSettlement`](tla/PeRecorderSettlement.tla), [`PeRecorderTransition`](tla/PeRecorderTransition.tla), [`PeDeferredUnixRelease`](tla/PeDeferredUnixRelease.tla), [`PeConstCutAndEventStallKick`](tla/PeConstCutAndEventStallKick.tla), [`PeHotPathDietAndInlineBind`](tla/PeHotPathDietAndInlineBind.tla), [`PeStateBlockTransaction`](tla/PeStateBlockTransaction.tla), [`PeStateBlockValues`](tla/PeStateBlockValues.tla) |
| Presentation & WSI | [`PresentFrameLatency`](tla/PresentFrameLatency.tla), [`PresentIdAba`](tla/PresentIdAba.tla), [`PresentCbSplit`](tla/PresentCbSplit.tla), [`WsiPresenterReplacement`](tla/WsiPresenterReplacement.tla) |
| Queries | [`PeQuerySubmissionHints`](tla/PeQuerySubmissionHints.tla), [`QuerySeqId`](tla/QuerySeqId.tla), [`QueryPublicationFence`](tla/QueryPublicationFence.tla), [`QueryCoveredPending`](tla/QueryCoveredPending.tla), [`QueryReplayReceipt`](tla/QueryReplayReceipt.tla), [`QueryInitializerFence`](tla/QueryInitializerFence.tla), [`QueryOcclusionResults`](tla/QueryOcclusionResults.tla), [`SharedQueryTable`](tla/SharedQueryTable.tla) |
| Tracing | [`TracingBatchTransport`](tla/TracingBatchTransport.tla), [`TracingGpuRetirement`](tla/TracingGpuRetirement.tla), [`TracingSessionLifecycle`](tla/TracingSessionLifecycle.tla) |

### Progress configurations

- [DirectWireEncodeLifecycle.progress.cfg](tla/DirectWireEncodeLifecycle.progress.cfg)
- [PeQuerySubmissionHints.progress.cfg](tla/PeQuerySubmissionHints.progress.cfg)
- [QueryReplayReceipt.progress.cfg](tla/QueryReplayReceipt.progress.cfg)
- [TracingGpuRetirement.progress.cfg](tla/TracingGpuRetirement.progress.cfg)
- [TracingSessionLifecycle.progress.cfg](tla/TracingSessionLifecycle.progress.cfg)

### PE query submission evidence

`PeQuerySubmissionHints` models one tracked object and a second qualified
occlusion object on a device. It reduces the EVENT threshold from 16 of 32
to 2 of 3 and the adaptive quiet interval from 64 to two issues. It keeps
the two-END occlusion history and one-attempt budget, and compares stall ages
with an ordered reference. A deferred group belongs to one writer. The most
recent occlusion boundary decides whether a draw may spend the attempt.
The model tracks the reference boundary separately from the recorder pause
bit. END admission and hint registration form one action. A delayed
registration that overwrites a later BEGIN violates `CutAfterEnd`. The same
invariant catches a draw that bypasses an eligible group.
A deferred submission never sets the query's local coverage bit. Repeating
a request for an already submitted prefix cannot move it back to pending.
Reset invalidates history. A superseding issue or reset cancels the old
FLUSH obligation. Weakly fair submission, completion and observation give progress
for a surviving request. The shared ring, query table and GPU contribution
protocols have separate models. This bound excludes driver timings, concrete
resource contents and C++ memory ordering.

`PeQueryStallTracker::onEnd`, `notePending`, `PeOcclusionHintBudget` and
`needsQueryFlush` implement the corresponding decisions. The conditional
child guard serializes whole issue and poll operations on multithreaded
devices. Alternative policies in the model serve as comparison cases.
The native `dxmt9-pe-query-stall-prop-spec` exercises adaptive EVENT and
grouped OCCLUSION. It compares the
production 64-bit history with a deque, checks the lower 32-bit threshold
and enumerates competing devices, writer closure, UP fallback and intervening
BEGIN/END sequences. The [public query fixtures](../d3d9/queries/spec.md)
check progress and visible results, including software-transformed draws,
cross-thread BEGIN and two readers polling one EVENT.
Negative controls cover repeated polls, non-FLUSH training, loss of the
latch or adaptive qualification, missing quiet expiry, stale epoch or
occlusion history, per-object budget, missing or premature group cuts, delayed
registration, retained groups, early result success and false coverage.
A separate temporal control checks that a rejected hint mistaken for coverage
can strand FLUSH indefinitely.

### Ordered command stream evidence

`CommandStreamRefinement` checks seven independent projections against serial
observations. Prefix partitions at most five records, reduces the threshold
from 512 to one and permits one idle cut outside a pending group. Repeat
compares a two-valued binding and the current base vertex. Constants checks
two registers with arbitrary live sets, accepted draws and rejected attempts.
Slab and UP track two slots and at most three pending reads, including
fallback and abandoned reservations. UpBindings models the stream-0 tuple
and index binding separately from the selection captured by a StateBlock.
Mapping models a private two-alias candidate, partial failure, a stale revision
and an outstanding capture whose GPU stamp can arrive after installation.
`MappingSound` requires full preparation before installation, a balanced
reservation on abort and a reachable original while either owner needs it.

The production decisions are in `shouldPublishCommandPrefix`,
`canRepeatIndexed`, `MetalDirectBackendOps::tryRepeatIndexed`,
`PeShaderConstMeta::readsDirtyBank`, `chooseRetiredSlab`, `UmaUpLayout::live`,
`D3D9DeviceImpl::resetUpBindingsLocked`, `PendingDirectRing` and
`Pool::enableDirectDynamicBufferRing`. The native
`dxmt9-command-stream-prop-spec` and `dxmt9-direct-wire-encode-spec` exercise
the predicates, byte arithmetic, capacity boundaries and failure paths.
The `dxmt9-command-stream-metal-oracle-spec` and the
[public PE fixture](../../tests/conformance/d3d9/evidence/command-stream-20261216.md)
compare exact pixels and exercise actual binding and completion paths.

The twelve controls permit repeated prefix cuts, a cut inside a group, stale
bindings, stale base vertices, forgotten dirty registers, reuse of an occupied
slab, early UP retirement, a retained UP binding, an implicit reset captured
in a StateBlock, early mapping installation, installation after a revision
change or loss of a late GPU stamp. These projections exclude scheduling time,
Metal execution, concrete pointer arithmetic, weak memory ordering and
arbitrary compositions of the seven lanes. The shared-ring and query models retain their own bounds.

### Expected counterexamples

Every counterexample configuration declared in `scripts/check/verify_tla.sh`
(262 total) must fail at its named runner predicate, rather than merely return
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
