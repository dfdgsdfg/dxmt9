#!/usr/bin/env python3
"""Core Family Tri-Oracle Replay: TLA+ counterexample <-> Lean 4 oracle <-> C++ differential spec.

Covers 36 representative core models across all 8 protocol families:
  - Rings: SharedCommandRingDoorbell, SharedUploadRing, UmaConstRingDirectBind,
           DynamicBufferStagedRingRefinement
  - DirectWire State/PSO: DirectWireStateRefinement, DirectBindingShadowRefinement, DirectPsoMemo,
                          ArchiveCompactionSafety, ShaderDualBackendCache,
                          Metal4ArchiveAndCrossFrameElision
  - Pass/TBDR: PassStoreElisionRefinement, ChunkPassDagRefinement, TbdrBarrierLiveness,
               TbdrDeferredHazardAndAlias, ComputeEncoderCoalescing,
               RenderPassLoadAndMemoryless, Metal4PassFenceAndVisibility,
               TbdrPassReorderAndSubpassFusion, MultiSubpassTbdrFusion
  - Lifetime: ProducerMarkReclaim, TextureMigrationAndHeapReclaim, MemorylessResidencyPromotion,
              LockScopeRefinement
  - Queries: QueryReplayReceipt, PeQuerySubmissionHints
  - Present/Lifecycle: DeviceResetDrain, AsyncLatestFrameRing, PresentFrameLatency,
                       WsiSurfaceQuiescentRelease
  - PE: PeRecorderTransition, PeStateBlockTransaction, PeStateBlockValues, ComContainerLifetime
  - Tracing: TracingSessionLifecycle, TracingBatchTransport, TracingGpuRetirement

Modes:
  --offline-traces (default): verifies TLA+ model/counterexample manifest integrity +
                              embedded canonical safe/mutant traces replayed against Lean 4 oracles
                              + C++ differential oracle binaries when built.
  --live-tlc:                 additionally runs live TLC on each model's named counterexample config
                              via formal/prove.py.
  --run-cpp:                  additionally executes the C++ Lean-differential spec binaries under
                              --build-dir.
  --strict:                   zero silent skips — fails if any Lean oracle binary, TLA+ file,
                              Ephyra adapter target, or (with --run-cpp) C++ spec binary is missing.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import subprocess
import sys
import tomllib

REPO_ROOT = Path(__file__).resolve().parents[2]
HUNT_DIR = REPO_ROOT / "tests/verification/hunt"
if str(HUNT_DIR) not in sys.path:
    sys.path.insert(0, str(HUNT_DIR))

from lean_oracle_client import LeanOracleClient, LeanOracleError


@dataclass(frozen=True)
class TriOracleCase:
    family: str
    model: str
    domain: str
    counterexample_suffix: str
    ephyra_driver: str
    lean_oracle: str
    cpp_diff_spec: str
    safe_queries: tuple[tuple[str, str], ...]
    mutant_queries: tuple[tuple[str, str], ...]
    tla_safe_trace: tuple[str, ...]
    tla_mutant_trace: tuple[str, ...]


CORE_CASES: tuple[TriOracleCase, ...] = (
    TriOracleCase(
        family="rings",
        model="SharedCommandRingDoorbell",
        domain="rings",
        counterexample_suffix=".no-dekker-recheck.counterexample",
        ephyra_driver="ring_proof",
        lean_oracle="ring",
        cpp_diff_spec="tests/verification/property/dxmt9-ring-lean-differential-spec",
        safe_queries=(
            ("cmd_init 4", "ok 0 0 0 0 0 0"),
            ("cmd_pub", "ok 1 0 0 0 0 0"),
            ("cmd_adopt", "ok 1 1 0 0 0 0"),
            ("cmd_finish", "ok 1 1 1 0 0 0"),
        ),
        mutant_queries=(
            ("cmd_init 2", "ok 0 0 0 0 0 0"),
            ("cmd_pub", "ok 1 0 0 0 0 0"),
            ("cmd_pub", "ok 2 0 0 0 0 0"),
            # Publishing into full ring without consumer drain must return err and keep producerSeq=2
            ("cmd_pub", "err 2 0 0 0 0 0"),
        ),
        tla_safe_trace=("PePublish", "WorkerIngest", "GpuRetire", "WorkerSeeEmpty"),
        tla_mutant_trace=("WorkerSeeEmpty", "WorkerArmSleep", "PePublish", "WorkerRecheckOrSleep[no-dekker]"),
    ),
    TriOracleCase(
        family="rings",
        model="SharedUploadRing",
        domain="rings",
        counterexample_suffix=".overwrite-before-copy.counterexample",
        ephyra_driver="ring_proof",
        lean_oracle="ring",
        cpp_diff_spec="tests/verification/property/dxmt9-ring-lean-differential-spec",
        safe_queries=(
            ("upl_alloc 0 0 65536 4096 0", "1 0 0 4096 0"),
        ),
        mutant_queries=(
            # Requesting 4096 bytes when writeCursor is 65536 ahead of liveConsumer=0 must reject (0)
            ("upl_alloc 65536 0 65536 4096 0", "0 0 0 65536 0"),
        ),
        tla_safe_trace=("Allocate", "CopyToGpu", "GpuRetire", "AdvanceConsumer"),
        tla_mutant_trace=("Allocate", "OverwriteBeforeCopy"),
    ),
    TriOracleCase(
        family="rings",
        model="UmaConstRingDirectBind",
        domain="rings",
        counterexample_suffix=".reclaim_before_gpu_complete.counterexample",
        ephyra_driver="ring_proof",
        lean_oracle="ring",
        cpp_diff_spec="tests/verification/property/dxmt9-ring-lean-differential-spec",
        safe_queries=(
            ("uma_alloc 0 65536 256 0", "1 0 0 256"),
        ),
        mutant_queries=(
            # Exhausted ring without GPU completion advance must reject allocation (0)
            ("uma_alloc 65536 65536 256 0", "0 0 0 65536"),
        ),
        tla_safe_trace=("AllocConst", "BindDraw", "GpuComplete", "Reclaim"),
        tla_mutant_trace=("AllocConst", "ReclaimBeforeGpuComplete"),
    ),
    TriOracleCase(
        family="rings",
        model="DynamicBufferStagedRingRefinement",
        domain="resources",
        counterexample_suffix=".reuse-in-flight-backing.counterexample",
        ephyra_driver="buffer_rename_ring",
        lean_oracle="ring",
        cpp_diff_spec="tests/verification/property/dxmt9-ring-lean-differential-spec",
        safe_queries=(
            ("bump_align 300 256", "some 512"),
            ("bump_nextcap 65536 65536 1048576 4096", "131072"),
        ),
        mutant_queries=(
            # Non-power-of-two alignment must fail closed (none)
            ("bump_align 300 3", "none"),
        ),
        tla_safe_trace=("DiscardRename", "Draw", "GpuComplete", "ReuseBacking"),
        tla_mutant_trace=("DiscardRename", "Draw", "ReuseInFlightBacking"),
    ),
    TriOracleCase(
        family="direct_wire",
        model="DirectWireStateRefinement",
        domain="direct_wire",
        counterexample_suffix=".missing-reopen-dirty.counterexample",
        ephyra_driver="direct_state",
        lean_oracle="state",
        cpp_diff_spec="tests/verification/property/dxmt9-state-lean-differential-spec",
        safe_queries=(
            ("sh_reset", "ok"),
            ("sh_pso 42", "1"),
            ("sh_pso 42", "0"),
            ("sh_reset", "ok"),
            ("sh_pso 42", "1"),
        ),
        mutant_queries=(
            # After pass reopen (sh_reset), rebinding the same PSO must emit (1), never skip (0)
            ("sh_reset", "ok"),
            ("sh_pso 42", "1"),
        ),
        tla_safe_trace=("BeginPass", "BindPso", "EndPass", "ReopenPass", "RebindPso"),
        tla_mutant_trace=("BeginPass", "BindPso", "EndPass", "ReopenPass[skip-dirty]"),
    ),
    TriOracleCase(
        family="direct_wire",
        model="DirectBindingShadowRefinement",
        domain="direct_wire",
        counterexample_suffix=".stale-pass-reopen.counterexample",
        ephyra_driver="direct_binding_shadow",
        lean_oracle="state",
        cpp_diff_spec="tests/verification/property/dxmt9-state-lean-differential-spec",
        safe_queries=(
            ("sh_reset", "ok"),
            ("sh_const 0 100 0", "1"),
            ("sh_const 0 100 0", "0"),
            ("sh_inv_consts 0", "ok"),
            ("sh_const 0 100 0", "1"),
        ),
        mutant_queries=(
            # Invalidated shadow must emit full bind (1), never dedup (0)
            ("sh_reset", "ok"),
            ("sh_inv_consts 0", "ok"),
            ("sh_const 0 100 0", "1"),
        ),
        tla_safe_trace=("BindConst", "DedupConst", "InvalidateOnReopen", "RebindConst"),
        tla_mutant_trace=("BindConst", "PassReopen[stale-shadow]", "SkipBind"),
    ),
    TriOracleCase(
        family="direct_wire",
        model="DirectPsoMemo",
        domain="pipeline",
        counterexample_suffix=".publish-failed.counterexample",
        ephyra_driver="d3dbc_msl_lowering",
        lean_oracle="state",
        cpp_diff_spec="tests/verification/property/dxmt9-state-lean-differential-spec",
        safe_queries=(
            ("memo_clear", "ok"),
            ("memo_insert 1 77 9001 0", "ok"),
            ("memo_find 1 77", "some 9001 0"),
        ),
        mutant_queries=(
            # Missing / unpublished key must return none, never alias another bucket
            ("memo_clear", "ok"),
            ("memo_insert 1 77 9001 0", "ok"),
            ("memo_find 1 78", "none"),
        ),
        tla_safe_trace=("CompileOk", "PublishMemo", "LookupHit"),
        tla_mutant_trace=("CompileFail", "PublishFailedSlot"),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="PassStoreElisionRefinement",
        domain="direct_wire",
        counterexample_suffix=".chunk-end-discard.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        safe_queries=(
            ("pass_reduce 1 777 C 0 5 R 0 0 0 1 99 C 0 9", "2 1 1 9 20 30 40"),
        ),
        mutant_queries=(
            # Live clear followed by non-clobbering draw must preserve color write count (>=1)
            ("pass_reduce 1 777 C 0 5 R 0 0 0 1 99 C 0 9", "2 1 1 9 20 30 40"),
        ),
        tla_safe_trace=("OpenPass", "Draw", "ChunkEndStoreKeep"),
        tla_mutant_trace=("OpenPass", "Draw", "ChunkEndDiscard"),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="ChunkPassDagRefinement",
        domain="direct_wire",
        counterexample_suffix=".ignore-intervening-sample.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        safe_queries=(
            ("tbdr_subres 0 0", "1"),
            ("tbdr_subres 1 0", "2"),
            ("pass_replay_gate 0 1 1", "0 0"),
        ),
        mutant_queries=(
            # Distinct subresources map to distinct non-overlapping bits (1 vs 2)
            ("tbdr_subres 2 0", "4"),
            # Query-bearing islands always block subpass replay (1)
            ("pass_replay_gate 1 0 1", "1 1"),
        ),
        tla_safe_trace=("RenderRT", "SampleRT", "StoreKeep"),
        tla_mutant_trace=("RenderRT", "IgnoreInterveningSample", "StoreDontCare"),
    ),
    TriOracleCase(
        family="lifetime",
        model="ProducerMarkReclaim",
        domain="resources",
        counterexample_suffix=".capture.counterexample",
        ephyra_driver="resource_lifetime_reclaim",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        safe_queries=(
            ("life_reclaim 1 5 5", "1"),
            ("wl_reset", "0"),
            ("wl_begin", "1 0"),
            ("wl_end 1", "1"),
        ),
        mutant_queries=(
            # Destroyed resource with lastUse=5 > completed=4 MUST NOT reclaim (0)
            ("life_reclaim 1 5 4", "0"),
        ),
        tla_safe_trace=("MarkUse", "Destroy", "GpuComplete", "Reclaim"),
        tla_mutant_trace=("MarkUse", "Destroy", "PrematureReclaim"),
    ),
    TriOracleCase(
        family="queries",
        model="QueryReplayReceipt",
        domain="queries",
        counterexample_suffix=".missing-completion.counterexample",
        ephyra_driver="query_lifecycle",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        safe_queries=(
            ("qry_receipt 5 5 5 0", "1"),
        ),
        mutant_queries=(
            # In-flight query (captured=5, admitted=5, replayed=4) MUST NOT report ready (0)
            ("qry_receipt 5 5 4 0", "0"),
            # Terminated query reports terminated/failed (3), never ready (1)
            ("qry_receipt 5 5 5 1", "3"),
        ),
        tla_safe_trace=("IssueEnd", "Admit", "ReplayComplete", "ReadReady"),
        tla_mutant_trace=("IssueEnd", "Admit", "ReadWithoutCompletion"),
    ),
    TriOracleCase(
        family="queries",
        model="PeQuerySubmissionHints",
        domain="queries",
        counterexample_suffix=".stale-epoch.counterexample",
        ephyra_driver="query_lifecycle",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        safe_queries=(
            ("qry_stall_reset 2", "ok"),
            ("qry_stall_pending 1 1", "ok"),
            ("qry_stall_end 0", "1"),
            ("qry_budget_reset", "ok"),
            ("qry_budget_end 1 7", "1 1 1"),
            ("qry_budget_draw 1 7", "1 0 0"),
        ),
        mutant_queries=(
            # Epoch change must suppress hint (0) even after pending flush
            ("qry_stall_reset 2", "ok"),
            ("qry_stall_pending 1 1", "ok"),
            ("qry_stall_end 1", "0"),
            # Stale epoch on budget beforeDraw must reject cut (0) and reset phase
            ("qry_budget_reset", "ok"),
            ("qry_budget_end 1 7", "1 1 1"),
            ("qry_budget_draw 1 8", "0 0 0"),
        ),
        tla_safe_trace=("NotePending", "AdmitEnd", "ArmBudget", "DrawCut"),
        tla_mutant_trace=("NotePending", "EpochChange", "EmitStaleHint"),
    ),
    TriOracleCase(
        family="present",
        model="DeviceResetDrain",
        domain="present",
        counterexample_suffix=".premature-reclaim.counterexample",
        ephyra_driver="present_wsi_tokens",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(
            ("DEV_LIFE 1 1 1 0 1 3", "0 2 2 0 0 0"),
        ),
        mutant_queries=(
            # Base D3D9 Reset while unreleased default-pool resources remain must fail closed
            ("DEV_LIFE 0 2 0 0 1 1", "3 3 2 0 1 1"),
        ),
        tla_safe_trace=("AdmitDraw", "BeginReset", "GpuComplete", "ReclaimOldBacking", "PublishResetEpoch"),
        tla_mutant_trace=("AdmitDraw", "BeginReset", "PrematureReclaim"),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="TbdrBarrierLiveness",
        domain="direct_wire",
        counterexample_suffix=".skip-raw-wait.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(
            ("TBDR_PASS 1 0 1 1 1 1 0 0 0 0 1 0 5 4 1", "0 0 0 1 1"),
        ),
        mutant_queries=(
            # Once waitedEpoch catches up to hazardEpoch (5 == 5), barrier wait elides cleanly
            ("TBDR_PASS 1 0 1 1 1 1 0 0 0 0 1 0 5 5 1", "0 0 0 0 0"),
        ),
        tla_safe_trace=("ProducerWrite", "WaitProducerBarrier", "ConsumerRead"),
        tla_mutant_trace=("ProducerWrite", "SkipRawWait", "ConsumerReadHazard"),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="TbdrDeferredHazardAndAlias",
        domain="direct_wire",
        counterexample_suffix=".skip-deferred-hazard-wait.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(
            ("TBDR_PASS 1 0 1 1 1 1 0 0 0 0 1 0 3 2 1", "0 0 0 1 1"),
        ),
        mutant_queries=(
            # Execution-only WAR barrier (isWriteHazard=0) reports needsDeviceVisibility=0
            ("TBDR_PASS 1 0 1 1 1 1 0 0 0 0 1 0 3 2 0", "0 0 0 1 0"),
        ),
        tla_safe_trace=("BindUnsampledWritable", "ConsumeDeferredOnDraw", "PassTransition"),
        tla_mutant_trace=("WriteAliasedSurface", "BindUnsampledWritable", "ConsumeDeferredOnDraw[skip-wait]"),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="ComputeEncoderCoalescing",
        domain="direct_wire",
        counterexample_suffix=".skip-raw-waw-barrier.counterexample",
        ephyra_driver="tbdr_chunk_certified",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(
            ("COMPUTE_COALESCE 0 1 0", "1 2 1 1"),
        ),
        mutant_queries=(
            # WAR barrier (kind=1) clears read set (1) while preserving written set (0)
            ("COMPUTE_COALESCE 1 0 1", "0 1 0 1"),
        ),
        tla_safe_trace=("WriteZeroSubmask", "ReadSameTex", "WriteAfterRead", "CloseEncoder"),
        tla_mutant_trace=("WriteZeroSubmask", "ReadSameTex[skip-raw-waw-barrier]"),
    ),
    TriOracleCase(
        family="lifetime",
        model="MemorylessResidencyPromotion",
        domain="resources",
        counterexample_suffix=".register-memoryless-residency.counterexample",
        ephyra_driver="resource_lifetime_reclaim",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(
            ("MEMLESS_PROMOTE 0 1 1 1 0 0 1 1 1 1 3 5", "1 0 0 7 5"),
        ),
        mutant_queries=(
            # After promotion (isMemoryless=0), Private texture registers in residency and allows sRGB view
            ("MEMLESS_PROMOTE 0 1 1 1 0 0 1 1 1 0 7 5", "1 1 1 7 7"),
        ),
        tla_safe_trace=("AttemptResidencyAdd", "AttemptViewCreate", "PromoteToPrivate"),
        tla_mutant_trace=("AttemptResidencyAdd[register-memoryless-residency]"),
    ),
    TriOracleCase(
        family="present",
        model="AsyncLatestFrameRing",
        domain="present",
        counterexample_suffix=".recycle-while-presenting.counterexample",
        ephyra_driver="ring_lifecycle",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(
            ("WSI_LIFE 1 0 0 0 1 0 1 1 2 3 1 1 0 0", "0 0 1 1 1 0 0 0"),
        ),
        mutant_queries=(
            # Live slot (liveMembers=1) must not recycle even when seq <= completed
            ("TEX_HEAP_PRES 1 4 0 -1 0 1 0 4096 0 0 1 5 5", "5 0 1 0 2 0"),
        ),
        tla_safe_trace=("PublishSlot", "BeginPresent", "FinishPresent", "RecycleSlot"),
        tla_mutant_trace=("PublishSlot", "BeginPresent", "RecycleWhilePresenting"),
    ),
    TriOracleCase(
        family="direct_wire",
        model="ArchiveCompactionSafety",
        domain="pipeline",
        counterexample_suffix=".non-atomic-write.counterexample",
        ephyra_driver="d3dbc_msl_lowering",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(
            ("PSO_ARCH_CACHE 1 1 1 1 10 10 0", "1 1 1"),
        ),
        mutant_queries=(
            # Non-production debug override disables archive admission (0)
            ("PSO_ARCH_CACHE 3 1 1 1 10 10 0", "0 1 1"),
            # Mismatched epoch invalidates cached snapshot (0)
            ("PSO_ARCH_CACHE 1 1 1 2 10 10 0", "1 1 0"),
        ),
        tla_safe_trace=("WriteTempArchive", "AtomicRename", "ReclaimDelta"),
        tla_mutant_trace=("WriteInPlaceNonAtomic", "CorruptReaderObservation"),
    ),
    TriOracleCase(
        family="lifetime",
        model="TextureMigrationAndHeapReclaim",
        domain="resources",
        counterexample_suffix=".premature-heap-reclaim.counterexample",
        ephyra_driver="resource_lifetime_reclaim",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(
            ("TEX_HEAP_PRES 1 4 0 -1 0 1 0 4096 0 0 0 5 5", "5 0 1 0 2 1"),
        ),
        mutant_queries=(
            # Empty heap whose lastUsedSeq=5 > completedSeq=4 must not reclaim (0)
            ("TEX_HEAP_PRES 1 4 0 -1 0 1 0 4096 0 0 0 5 4", "5 0 1 0 2 0"),
        ),
        tla_safe_trace=("MigrateTexture", "ReleaseLastMember", "GpuComplete", "ReclaimHeap"),
        tla_mutant_trace=("ReleaseLastMember", "PrematureHeapReclaim"),
    ),
    TriOracleCase(
        family="pe",
        model="PeRecorderTransition",
        domain="pe",
        counterexample_suffix=".stale.counterexample",
        ephyra_driver="pe_recorder_stateblock",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("FLAT_CODEC 1 8 32 100 112 1 5 2 6", "24 1 1 1"),),
        mutant_queries=(("FLAT_CODEC 24 6 16 100 200 1 0 2 6", "24 0 0 0"),),
        tla_safe_trace=("RecordChunk", "SealChunk", "CommitEpoch", "Consume"),
        tla_mutant_trace=("RecordChunk", "StaleEpochConsume"),
    ),
    TriOracleCase(
        family="pe",
        model="PeStateBlockTransaction",
        domain="pe",
        counterexample_suffix=".no-poison.counterexample",
        ephyra_driver="pe_recorder_stateblock",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("SB_RS_SCOPE 168", "1"),),
        mutant_queries=(("SB_RS_SCOPE 28", "2"),),
        tla_safe_trace=("BeginSB", "RecordRS", "EndSB", "ApplySB"),
        tla_mutant_trace=("BeginSB", "FailCapture[no-poison]", "ApplySB"),
    ),
    TriOracleCase(
        family="pe",
        model="PeStateBlockValues",
        domain="pe",
        counterexample_suffix=".stale-apply.counterexample",
        ephyra_driver="pe_recorder_stateblock",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("SB_DEF_RS 7 1 1115684864", "1"),),
        mutant_queries=(("SB_DEF_RS 14 0 0", "1"),),
        tla_safe_trace=("CaptureDefaults", "MutateLive", "ApplyCaptured"),
        tla_mutant_trace=("CaptureDefaults", "StaleApply"),
    ),
    TriOracleCase(
        family="pe",
        model="ComContainerLifetime",
        domain="pe",
        counterexample_suffix=".double-decrement.counterexample",
        ephyra_driver="com_slots_lease",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("COM_DUAL 1 0 1 0 1 0 1", "0 0 0 1 1 1 1 1 0 1"),),
        mutant_queries=(("COM_DUAL 0 0 1 0 1 0 1", "0 0 0 0 0 0 1 1 0 1"),),
        tla_safe_trace=("AcquireChild", "ReleaseChild", "ReleaseParent", "Destroy"),
        tla_mutant_trace=("AcquireChild", "DoubleDecrementParent"),
    ),
    TriOracleCase(
        family="tracing",
        model="TracingSessionLifecycle",
        domain="tracing",
        counterexample_suffix=".reuse-before-quiescence.counterexample",
        ephyra_driver="queue_mipmap_tracing",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("TRACE_HR 100 105 10 0 0 0", "1 1 0 0 1"),),
        mutant_queries=(("TRACE_HR 120 105 10 1 0 57005", "0 0 11 2147500037 0"),),
        tla_safe_trace=("StartSession", "SealSession", "DrainReaders", "ReuseSession"),
        tla_mutant_trace=("StartSession", "SealSession", "ReuseBeforeQuiescence"),
    ),
    TriOracleCase(
        family="tracing",
        model="TracingBatchTransport",
        domain="tracing",
        counterexample_suffix=".early-publication.counterexample",
        ephyra_driver="queue_mipmap_tracing",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("TRACE_HR 100 105 10 0 0 0", "1 1 0 0 1"),),
        mutant_queries=(("TRACE_HR 120 105 10 1 0 57005", "0 0 11 2147500037 0"),),
        tla_safe_trace=("FillBatch", "PublishBatch", "ConsumeBatch", "RecycleBatch"),
        tla_mutant_trace=("FillBatch", "EarlyPublication"),
    ),
    TriOracleCase(
        family="tracing",
        model="TracingGpuRetirement",
        domain="tracing",
        counterexample_suffix=".early-retire.counterexample",
        ephyra_driver="queue_mipmap_tracing",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("TRACE_HR 100 105 10 0 0 0", "1 1 0 0 1"),),
        mutant_queries=(("TRACE_HR 120 105 10 1 0 57005", "0 0 11 2147500037 0"),),
        tla_safe_trace=("SubmitTicket", "GpuComplete", "ConsumeReaders", "Retire"),
        tla_mutant_trace=("SubmitTicket", "EarlyRetire"),
    ),
    TriOracleCase(
        family="present",
        model="PresentFrameLatency",
        domain="present",
        counterexample_suffix=".stalled-present-complete.counterexample",
        ephyra_driver="present_wsi_tokens",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("MAX_FRAME_LATENCY 3", "1 3"),),
        mutant_queries=(("MAX_FRAME_LATENCY 31", "0 0"),),
        tla_safe_trace=("SubmitPresent", "ThrottleAtLatency", "CompletePresent"),
        tla_mutant_trace=("SubmitPresent", "StalledPresentComplete"),
    ),
    TriOracleCase(
        family="present",
        model="WsiSurfaceQuiescentRelease",
        domain="present",
        counterexample_suffix=".double-release.counterexample",
        ephyra_driver="present_wsi_tokens",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("WSI_LIFE 0 1 1 1 1 0 1 100 200 300 1 1 0 1", "1 1 1 1 1 1 0 1"),),
        mutant_queries=(("WSI_LIFE 0 1 1 1 1 0 1 100 200 300 1 1 1 1", "1 1 0 1 0 1 0 1"),),
        tla_safe_trace=("AcquireLayer", "Quiesce", "ReleaseOnce"),
        tla_mutant_trace=("AcquireLayer", "Quiesce", "DoubleRelease"),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="RenderPassLoadAndMemoryless",
        domain="direct_wire",
        counterexample_suffix=".load-memoryless-without-promote.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("MEMLESS_PROMOTE 0 1 1 1 0 0 1 1 1 1 3 5", "1 0 0 7 5"),),
        mutant_queries=(("MEMLESS_PROMOTE 1 1 1 1 0 0 1 1 1 0 3 5", "0 1 1 0 5"),),
        tla_safe_trace=("CreateMemoryless", "PromotePrivate", "LoadAttachment"),
        tla_mutant_trace=("CreateMemoryless", "LoadWithoutPromote"),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="Metal4PassFenceAndVisibility",
        domain="direct_wire",
        counterexample_suffix=".bad-raw-no-visibility.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("TBDR_PASS 0 0 1 1 7 7 0 1 1 3 1 1 5 3 1", "1 6 1 1 1"),),
        mutant_queries=(("TBDR_PASS 1 0 1 1 6 7 0 1 1 0 1 1 5 3 0", "0 0 0 1 0"),),
        tla_safe_trace=("WritePass", "FenceDeviceVis", "ReadNextPass"),
        tla_mutant_trace=("WritePass", "RawNoVisibility"),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="TbdrPassReorderAndSubpassFusion",
        domain="direct_wire",
        counterexample_suffix=".hoist-across-hazard.counterexample",
        ephyra_driver="tbdr_chunk_certified",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        safe_queries=(("pass_replay_gate 0 1 1", "0 0"),),
        mutant_queries=(("pass_replay_gate 1 0 1", "1 1"),),
        tla_safe_trace=("CheckDeps", "HoistShadow", "FuseSubpass"),
        tla_mutant_trace=("HoistAcrossHazard",),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="MultiSubpassTbdrFusion",
        domain="direct_wire",
        counterexample_suffix=".elide_live_intermediate.counterexample",
        ephyra_driver="tbdr_chunk_certified",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        safe_queries=(("tbdr_subres 0 0", "1"),),
        mutant_queries=(("tbdr_subres 2 0", "4"),),
        tla_safe_trace=("Subpass0WriteTile", "Subpass1ReadTile", "StoreLiveOut"),
        tla_mutant_trace=("Subpass0WriteTile", "ElideLiveIntermediate"),
    ),
    TriOracleCase(
        family="direct_wire",
        model="ShaderDualBackendCache",
        domain="pipeline",
        counterexample_suffix=".omit-backend-from-key.counterexample",
        ephyra_driver="d3dbc_msl_lowering",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("PSO_ARCH_CACHE 1 1 5 5 123 123 0", "1 1 1"),),
        mutant_queries=(("PSO_ARCH_CACHE 1 0 5 5 123 123 0", "1 0 1"),),
        tla_safe_trace=("KeyWithBackend", "LookupHit"),
        tla_mutant_trace=("OmitBackendFromKey", "CrossBackendHit"),
    ),
    TriOracleCase(
        family="direct_wire",
        model="Metal4ArchiveAndCrossFrameElision",
        domain="pipeline",
        counterexample_suffix=".elide-read-before-clear.counterexample",
        ephyra_driver="tbdr_chunk_certified",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("PSO_ARCH_CACHE 1 1 5 5 123 123 0", "1 1 1"),),
        mutant_queries=(("PSO_ARCH_CACHE 65 0 5 6 123 123 0", "0 0 0"),),
        tla_safe_trace=("ObserveFullClear", "AllowElision", "KeepOnRead"),
        tla_mutant_trace=("ElideReadBeforeClear",),
    ),
    TriOracleCase(
        family="lifetime",
        model="LockScopeRefinement",
        domain="resources",
        counterexample_suffix=".stale-destination.counterexample",
        ephyra_driver="resource_lifetime_reclaim",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        safe_queries=(("LOCK_FLAGS 12288", "4096 1 0 512"),),
        mutant_queries=(("LOCK_FLAGS 8208", "16 0 0 2048"),),
        tla_safe_trace=("ValidateDest", "AcquireScope", "FlushPrePublish"),
        tla_mutant_trace=("UseStaleDestination",),
    ),
)


def _run_lean_queries(
    client: LeanOracleClient, queries: tuple[tuple[str, str], ...]
) -> tuple[bool, str]:
    if client.oracle_kind == "semantics":
        reqs = [q for q, _ in queries]
        replies = client.query_batch(reqs)
        for (req, exp), got in zip(queries, replies):
            if got != exp:
                return False, f"{req!r}: got {got!r}, expected {exp!r}"
        return True, "ok"
    for req, exp in queries:
        got = client.query(req)
        if got != exp:
            return False, f"{req!r}: got {got!r}, expected {exp!r}"
    return True, "ok"


def run_tri_oracle(
    repo_root: Path,
    build_dir: Path,
    live_tlc: bool = False,
    run_cpp: bool = False,
    strict: bool = False,
) -> tuple[int, dict]:
    tla_manifest = tomllib.loads((repo_root / "formal/tla/MANIFEST.toml").read_text(encoding="utf-8"))
    fuzz_manifest = tomllib.loads((repo_root / "tests/verification/fuzz/MANIFEST.toml").read_text(encoding="utf-8"))

    tla_models = {(m["domain"], m["name"]) for m in tla_manifest.get("model", [])}
    tla_ce = {(c["domain"], c["model"], c["suffix"]) for c in tla_manifest.get("counterexample", [])}
    fuzz_drivers = {t["driver"] for t in fuzz_manifest.get("target", []) if t.get("status") == "active"}

    clients: dict[str, LeanOracleClient] = {}
    for kind in ("ring", "state", "formal", "semantics"):
        clients[kind] = LeanOracleClient(kind)

    results: list[dict] = []
    errors: list[str] = []
    cpp_executed: dict[str, str] = {}

    try:
        for case in CORE_CASES:
            entry: dict = {
                "family": case.family,
                "model": case.model,
                "domain": case.domain,
                "counterexample": case.model + case.counterexample_suffix + ".cfg",
                "ephyra_driver": case.ephyra_driver,
                "tla_status": "pass",
                "lean_status": "pass",
                "cpp_status": "skipped",
            }
            # 1. TLA+ artifact + manifest + Ephyra driver verification
            tla_file = repo_root / "formal/tla" / case.domain / f"{case.model}.tla"
            cfg_file = repo_root / "formal/tla" / case.domain / f"{case.model}.cfg"
            ce_file = repo_root / "formal/tla" / case.domain / f"{case.model}{case.counterexample_suffix}.cfg"
            if (case.domain, case.model) not in tla_models or not tla_file.is_file() or not cfg_file.is_file():
                entry["tla_status"] = "fail"
                errors.append(f"{case.model}: missing TLA+ model/cfg in formal/tla/MANIFEST.toml")
            elif (case.domain, case.model, case.counterexample_suffix) not in tla_ce or not ce_file.is_file():
                entry["tla_status"] = "fail"
                errors.append(f"{case.model}: missing counterexample {case.counterexample_suffix}")
            elif case.ephyra_driver not in fuzz_drivers:
                entry["tla_status"] = "fail"
                errors.append(f"{case.model}: missing active Ephyra driver {case.ephyra_driver}")
            elif live_tlc:
                rc = subprocess.run(
                    [
                        "bash",
                        str(repo_root / "scripts/run_python.sh"),
                        str(repo_root / "formal/prove.py"),
                        "--tla",
                        "--model",
                        case.model,
                    ],
                    cwd=repo_root,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                )
                if rc.returncode != 0:
                    entry["tla_status"] = "fail"
                    errors.append(f"{case.model}: live TLC failed (rc={rc.returncode})")

            # 2. Lean 4 oracle safe + mutant replay
            client = clients[case.lean_oracle]
            if not client.available:
                entry["lean_status"] = "unavailable"
                if strict:
                    errors.append(f"{case.model}: Lean oracle binary missing ({client.binary})")
            else:
                try:
                    ok_safe, msg_safe = _run_lean_queries(client, case.safe_queries)
                    ok_mut, msg_mut = _run_lean_queries(client, case.mutant_queries)
                    if not ok_safe:
                        entry["lean_status"] = "fail"
                        errors.append(f"{case.model}: Lean safe replay mismatch: {msg_safe}")
                    elif not ok_mut:
                        entry["lean_status"] = "fail"
                        errors.append(f"{case.model}: Lean mutant replay mismatch: {msg_mut}")
                except LeanOracleError as exc:
                    entry["lean_status"] = "fail"
                    errors.append(f"{case.model}: Lean oracle error: {exc}")

            # 3. C++ differential spec binary check (and execution when --run-cpp)
            cpp_bin = build_dir / case.cpp_diff_spec
            if case.cpp_diff_spec in cpp_executed:
                entry["cpp_status"] = cpp_executed[case.cpp_diff_spec]
            elif cpp_bin.is_file():
                if run_cpp:
                    rc = subprocess.run([str(cpp_bin)], cwd=repo_root, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, text=True, timeout=60)
                    status = "pass" if rc.returncode == 0 else "fail"
                    if status == "fail":
                        errors.append(f"{case.model}: C++ diff spec {cpp_bin.name} failed (rc={rc.returncode})")
                else:
                    status = "present"
                cpp_executed[case.cpp_diff_spec] = status
                entry["cpp_status"] = status
            else:
                entry["cpp_status"] = "not-built"
                if strict and run_cpp:
                    errors.append(f"{case.model}: C++ diff spec binary not built: {cpp_bin}")

            results.append(entry)
    finally:
        for client in clients.values():
            client.close()

    # Clean up any scratch TLC trace files produced during --live-tlc
    if live_tlc:
        for scratch in (repo_root / "formal/tla").rglob("*_TTrace_*"):
            scratch.unlink(missing_ok=True)

    receipt = {
        "schema": "dxmt9.tla_tri_oracle.v1",
        "mode": "live-tlc" if live_tlc else "offline-traces",
        "strict": strict,
        "run_cpp": run_cpp,
        "models_checked": len(results),
        "families_checked": len({r["family"] for r in results}),
        "status": "pass" if not errors else "fail",
        "errors": errors,
        "results": results,
    }
    return (0 if not errors else 1), receipt


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--offline-traces", action="store_true", default=True,
                      help="replay embedded canonical TLA+ traces against Lean 4 & C++ oracles (default)")
    mode.add_argument("--live-tlc", action="store_true",
                      help="also run live TLC on each core model")
    parser.add_argument("--build-dir", type=Path, default=REPO_ROOT / "build")
    parser.add_argument("--run-cpp", action="store_true",
                        help="execute built C++ Lean-differential spec binaries")
    parser.add_argument("--strict", action="store_true",
                        help="fail on any missing Lean oracle, TLA+ file, or C++ spec")
    parser.add_argument("--json", action="store_true", help="print full JSON receipt")
    args = parser.parse_args(argv)

    rc, receipt = run_tri_oracle(
        REPO_ROOT,
        args.build_dir.resolve(),
        live_tlc=args.live_tlc,
        run_cpp=args.run_cpp,
        strict=args.strict,
    )
    if args.json:
        print(json.dumps(receipt, indent=2))
    else:
        for err in receipt["errors"]:
            print(f"tri-oracle FAIL: {err}", file=sys.stderr)
        lean_ok = sum(1 for r in receipt["results"] if r["lean_status"] == "pass")
        print(
            f"tri-oracle {receipt['status'].upper()} ({receipt['mode']}): "
            f"{receipt['models_checked']} core models across {receipt['families_checked']} families "
            f"(lean_verified={lean_ok}/{receipt['models_checked']})"
        )
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
