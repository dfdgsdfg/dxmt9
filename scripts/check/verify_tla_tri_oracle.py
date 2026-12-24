#!/usr/bin/env python3
"""Core Family Tri-Oracle Replay: TLA+ manifest <-> Lean 4 oracle <-> C++ differential spec.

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
              NoOverwriteByteRange
  - Queries: QueryReplayReceipt, PeQuerySubmissionHints
  - Present/Lifecycle: DeviceResetDrain, AsyncLatestFrameRing, PresentFrameLatency,
                       WsiSurfaceQuiescentRelease
  - PE: PeRecorderTransition, PeStateBlockTransaction, PeStateBlockValues, ComContainerLifetime
  - Tracing: TracingSessionLifecycle, TracingBatchTransport, TracingGpuRetirement

Modes:
  --offline-traces (default): verifies TLA+ model/counterexample manifest integrity +
                              anti-tautology checks + safe/mutant query pairs replayed against
                              Lean 4 oracles + C++ differential oracle binaries when built
                              (exits 77 if any Lean oracle binary is missing without --strict).
  --live-tlc:                 additionally runs live TLC on each model via formal/prove.py.
  --run-cpp:                  additionally executes the C++ Lean-differential spec binaries under
                              --build-dir.
  --strict:                   zero skips — fails (exit 1) if any Lean oracle binary, TLA+ file,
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
    invariant_checked: str
    safe_queries: tuple[tuple[str, str], ...]
    mutant_queries: tuple[tuple[str, str], ...]
    query_binding_kind: str


CORE_CASES: tuple[TriOracleCase, ...] = (
    TriOracleCase(
        family="rings",
        model="SharedCommandRingDoorbell",
        domain="rings",
        counterexample_suffix=".no-dekker-recheck.counterexample",
        ephyra_driver="ring_proof",
        lean_oracle="ring",
        cpp_diff_spec="tests/verification/property/dxmt9-ring-lean-differential-spec",
        invariant_checked="slot reuse before GPU retirement (2-slot ring publishes 3rd chunk at comp=0) + full publish/flush/adopt/ack/finish cycle vs full-ring and fail-stop rejection",
        query_binding_kind="transition_replay",
        safe_queries=(
            ("cmd_init 2", "ok 0 0 0 0 0 0"),
            ("cmd_pub", "ok 1 0 0 0 0 0"),
            ("cmd_pub", "ok 2 0 0 0 0 0"),
            ("cmd_adopt", "ok 2 1 0 0 0 0"),
            ("cmd_adopt", "ok 2 2 0 0 0 0"),
            ("cmd_pub", "ok 3 2 0 0 0 0"),
            ("cmd_adopt", "ok 3 3 0 0 0 0"),
            ("cmd_finish", "ok 3 3 1 0 0 0"),
            ("cmd_finish", "ok 3 3 2 0 0 0"),
            ("cmd_finish", "ok 3 3 3 0 0 0"),
        ),
        mutant_queries=(
            ("cmd_init 2", "ok 0 0 0 0 0 0"),
            ("cmd_pub", "ok 1 0 0 0 0 0"),
            ("cmd_pub", "ok 2 0 0 0 0 0"),
            ("cmd_pub", "err 2 0 0 0 0 0"),
            ("cmd_fail", "ok 2 0 0 0 0 1"),
            ("cmd_adopt", "err 2 0 0 0 0 1"),
        ),
    ),
    TriOracleCase(
        family="rings",
        model="SharedUploadRing",
        domain="rings",
        counterexample_suffix=".overwrite-before-copy.counterexample",
        ephyra_driver="ring_proof",
        lean_oracle="ring",
        cpp_diff_spec="tests/verification/property/dxmt9-ring-lean-differential-spec",
        invariant_checked="deferred copy completion advances consumer cursor vs pending copy blocking overwrite",
        query_binding_kind="transition_replay",
        safe_queries=(
            ("upl_alloc 0 0 65536 4096 0", "1 0 0 4096 0"),
            ("trk_def 4096 1 0 0 4096", "4096 1 4096 4096"),
        ),
        mutant_queries=(
            ("trk_note 0 0 0 0 4096", "4096 0 0 0"),
            ("upl_alloc 65536 0 65536 4096 0", "0 0 0 65536 0"),
        ),
    ),
    TriOracleCase(
        family="rings",
        model="UmaConstRingDirectBind",
        domain="rings",
        counterexample_suffix=".reclaim_before_gpu_complete.counterexample",
        ephyra_driver="ring_proof",
        lean_oracle="ring",
        cpp_diff_spec="tests/verification/property/dxmt9-ring-lean-differential-spec",
        invariant_checked="allocation allowed with free space vs rejected when exhausted before GPU completion",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("uma_alloc 0 65536 256 0", "1 0 0 256"),
        ),
        mutant_queries=(
            ("uma_alloc 65536 65536 256 0", "0 0 0 65536"),
        ),
    ),
    TriOracleCase(
        family="rings",
        model="DynamicBufferStagedRingRefinement",
        domain="resources",
        counterexample_suffix=".reuse-in-flight-backing.counterexample",
        ephyra_driver="buffer_rename_ring",
        lean_oracle="ring",
        cpp_diff_spec="tests/verification/property/dxmt9-ring-lean-differential-spec",
        invariant_checked="ren_select reuses completed slot 1 vs refuses reuse when all slots remain in-flight",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("ren_select 0 10 2 15 0 8 0", "1 1"),
        ),
        mutant_queries=(
            ("ren_select 0 5 2 10 0 12 0", "2 2"),
        ),
    ),
    TriOracleCase(
        family="direct_wire",
        model="DirectWireStateRefinement",
        domain="direct_wire",
        counterexample_suffix=".missing-reopen-dirty.counterexample",
        ephyra_driver="direct_state",
        lean_oracle="state",
        cpp_diff_spec="tests/verification/property/dxmt9-state-lean-differential-spec",
        invariant_checked="same-pass PSO dedup returns 0 vs pass reopen forces re-emit returning 1",
        query_binding_kind="transition_replay",
        safe_queries=(
            ("sh_reset", "ok"),
            ("sh_pso 42", "1"),
            ("sh_pso 42", "0"),
        ),
        mutant_queries=(
            ("sh_reset", "ok"),
            ("sh_pso 42", "1"),
            ("sh_reset", "ok"),
            ("sh_pso 42", "1"),
        ),
    ),
    TriOracleCase(
        family="direct_wire",
        model="DirectBindingShadowRefinement",
        domain="direct_wire",
        counterexample_suffix=".stale-pass-reopen.counterexample",
        ephyra_driver="direct_binding_shadow",
        lean_oracle="state",
        cpp_diff_spec="tests/verification/property/dxmt9-state-lean-differential-spec",
        invariant_checked="const shadow dedup returns 0 vs invalidated shadow must re-emit returning 1",
        query_binding_kind="transition_replay",
        safe_queries=(
            ("sh_reset", "ok"),
            ("sh_const 0 100 0", "1"),
            ("sh_const 0 100 0", "0"),
        ),
        mutant_queries=(
            ("sh_reset", "ok"),
            ("sh_const 0 100 0", "1"),
            ("sh_inv_consts 0", "ok"),
            ("sh_const 0 100 0", "1"),
        ),
    ),
    TriOracleCase(
        family="direct_wire",
        model="DirectPsoMemo",
        domain="pipeline",
        counterexample_suffix=".publish-failed.counterexample",
        ephyra_driver="d3dbc_msl_lowering",
        lean_oracle="state",
        cpp_diff_spec="tests/verification/property/dxmt9-state-lean-differential-spec",
        invariant_checked="published PSO key hits memo vs unpublished key returns none",
        query_binding_kind="transition_replay",
        safe_queries=(
            ("memo_clear", "ok"),
            ("memo_insert 1 77 9001 0", "ok"),
            ("memo_find 1 77", "some 9001 0"),
        ),
        mutant_queries=(
            ("memo_clear", "ok"),
            ("memo_insert 1 77 9001 0", "ok"),
            ("memo_find 1 78", "none"),
        ),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="PassStoreElisionRefinement",
        domain="direct_wire",
        counterexample_suffix=".chunk-end-discard.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        invariant_checked="non-clobbering draw preserves color write count=1 vs back-to-back clear reduces to count=0",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("pass_reduce 1 777 C 0 5 R 0 0 0 1 99 C 0 9", "2 1 1 9 20 30 40"),
        ),
        mutant_queries=(
            ("pass_reduce 1 777 C 0 5 C 0 9", "1 0 1 9 20 30 40"),
        ),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="ChunkPassDagRefinement",
        domain="direct_wire",
        counterexample_suffix=".ignore-intervening-sample.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        invariant_checked="intervening barrier prevents collapsing clear+draw into 2 ops (keeps 4 ops)",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("pass_reduce 1 777 C 0 5 B 0 0 R 0 0 0 1 99 C 0 9", "4 1 1 9 20 30 40"),
        ),
        mutant_queries=(
            ("pass_reduce 1 777 C 0 5 R 0 0 0 1 99 C 0 9", "2 1 1 9 20 30 40"),
        ),
    ),
    TriOracleCase(
        family="lifetime",
        model="ProducerMarkReclaim",
        domain="resources",
        counterexample_suffix=".capture.counterexample",
        ephyra_driver="resource_lifetime_reclaim",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        invariant_checked="reclaim allowed once completedSeq>=lastUseSeq vs blocked while in-flight",
        query_binding_kind="transition_replay",
        safe_queries=(
            ("life_reclaim 1 5 5", "1"),
            ("wl_reset", "0"),
            ("wl_begin", "1 0"),
            ("wl_end 1", "1"),
        ),
        mutant_queries=(
            ("life_reclaim 1 5 4", "0"),
        ),
    ),
    TriOracleCase(
        family="queries",
        model="QueryReplayReceipt",
        domain="queries",
        counterexample_suffix=".missing-completion.counterexample",
        ephyra_driver="query_lifecycle",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        invariant_checked="completed receipt returns ready (1) vs in-flight (0) and terminated (3)",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("qry_receipt 5 5 5 0", "1"),
        ),
        mutant_queries=(
            ("qry_receipt 5 5 4 0", "0"),
            ("qry_receipt 5 5 5 1", "3"),
        ),
    ),
    TriOracleCase(
        family="queries",
        model="PeQuerySubmissionHints",
        domain="queries",
        counterexample_suffix=".stale-epoch.counterexample",
        ephyra_driver="query_lifecycle",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        invariant_checked="matching epoch emits hint and arms cut vs stale epoch suppresses both",
        query_binding_kind="transition_replay",
        safe_queries=(
            ("qry_stall_reset 2", "ok"),
            ("qry_stall_pending 1 1", "ok"),
            ("qry_stall_end 0", "1"),
            ("qry_budget_reset", "ok"),
            ("qry_budget_end 1 7", "1 1 1"),
            ("qry_budget_draw 1 7", "1 0 0"),
        ),
        mutant_queries=(
            ("qry_stall_reset 2", "ok"),
            ("qry_stall_pending 1 1", "ok"),
            ("qry_stall_end 1", "0"),
            ("qry_budget_reset", "ok"),
            ("qry_budget_end 1 7", "1 1 1"),
            ("qry_budget_draw 1 8", "0 0 0"),
        ),
    ),
    TriOracleCase(
        family="present",
        model="DeviceResetDrain",
        domain="present",
        counterexample_suffix=".premature-reclaim.counterexample",
        ephyra_driver="present_wsi_tokens",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="D3D9Ex reset succeeds vs base D3D9 reset blocked while default-pool resources remain",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("DEV_LIFE 1 1 1 0 1 3", "0 2 2 0 0 0"),
        ),
        mutant_queries=(
            ("DEV_LIFE 0 2 0 0 1 1", "3 3 2 0 1 1"),
        ),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="TbdrBarrierLiveness",
        domain="direct_wire",
        counterexample_suffix=".skip-raw-wait.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="satisfied waitedEpoch=5 elides wait vs stale waitedEpoch=4 requires wait and device visibility",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("TBDR_PASS 1 0 1 1 1 1 0 0 0 0 1 0 5 5 1", "0 0 0 0 0"),
        ),
        mutant_queries=(
            ("TBDR_PASS 1 0 1 1 1 1 0 0 0 0 1 0 5 4 1", "0 0 0 1 1"),
        ),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="TbdrDeferredHazardAndAlias",
        domain="direct_wire",
        counterexample_suffix=".skip-deferred-hazard-wait.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="satisfied deferred epoch=3 elides wait vs stale epoch=2 forces wait and visibility",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("TBDR_PASS 1 0 1 1 1 1 0 0 0 0 1 0 3 3 1", "0 0 0 0 0"),
        ),
        mutant_queries=(
            ("TBDR_PASS 1 0 1 1 1 1 0 0 0 0 1 0 3 2 1", "0 0 0 1 1"),
        ),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="ComputeEncoderCoalescing",
        domain="direct_wire",
        counterexample_suffix=".skip-raw-waw-barrier.counterexample",
        ephyra_driver="tbdr_chunk_certified",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="RAW/WAW barrier clears written+read sets vs WAR barrier preserves written set",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("COMPUTE_COALESCE 0 1 0", "1 2 1 1"),
        ),
        mutant_queries=(
            ("COMPUTE_COALESCE 1 0 1", "0 1 0 1"),
        ),
    ),
    TriOracleCase(
        family="lifetime",
        model="MemorylessResidencyPromotion",
        domain="resources",
        counterexample_suffix=".register-memoryless-residency.counterexample",
        ephyra_driver="resource_lifetime_reclaim",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="promoted Private allows residency/sRGB view vs memoryless blocks both",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("MEMLESS_PROMOTE 0 1 1 1 0 0 1 1 1 0 7 5", "1 1 1 7 7"),
        ),
        mutant_queries=(
            ("MEMLESS_PROMOTE 0 1 1 1 0 0 1 1 1 1 3 5", "1 0 0 7 5"),
        ),
    ),
    TriOracleCase(
        family="present",
        model="AsyncLatestFrameRing",
        domain="present",
        counterexample_suffix=".recycle-while-presenting.counterexample",
        ephyra_driver="ring_lifecycle",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="quiescent WSI frame slot allows release/recycle vs active presenting slot blocks release",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("WSI_LIFE 1 0 0 0 1 0 1 1 2 3 1 1 0 0", "0 0 1 1 1 0 0 0"),
        ),
        mutant_queries=(
            ("WSI_LIFE 1 0 0 0 1 0 1 1 2 3 1 0 0 0", "0 0 1 1 0 0 0 0"),
        ),
    ),
    TriOracleCase(
        family="direct_wire",
        model="ArchiveCompactionSafety",
        domain="pipeline",
        counterexample_suffix=".non-atomic-write.counterexample",
        ephyra_driver="d3dbc_msl_lowering",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="production clean epoch admits archive vs debug override and mismatched epoch reject",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("PSO_ARCH_CACHE 1 1 1 1 10 10 0", "1 1 1"),
        ),
        mutant_queries=(
            ("PSO_ARCH_CACHE 3 1 1 1 10 10 0", "0 1 1"),
            ("PSO_ARCH_CACHE 1 1 1 2 10 10 0", "1 1 0"),
        ),
    ),
    TriOracleCase(
        family="lifetime",
        model="TextureMigrationAndHeapReclaim",
        domain="resources",
        counterexample_suffix=".premature-heap-reclaim.counterexample",
        ephyra_driver="resource_lifetime_reclaim",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="empty heap with completedSeq>=lastUsedSeq reclaims vs in-flight heap rejects reclaim",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("TEX_HEAP_PRES 1 4 0 -1 0 1 0 4096 0 0 0 5 5", "5 0 1 0 2 1"),
        ),
        mutant_queries=(
            ("TEX_HEAP_PRES 1 4 0 -1 0 1 0 4096 0 0 0 5 4", "5 0 1 0 2 0"),
        ),
    ),
    TriOracleCase(
        family="pe",
        model="PeRecorderTransition",
        domain="pe",
        counterexample_suffix=".stale.counterexample",
        ephyra_driver="pe_recorder_stateblock",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="matching epoch and valid opcode/size passes codec vs stale epoch/bad opcode rejects",
        query_binding_kind="policy_predicate",
        safe_queries=(("FLAT_CODEC 1 8 32 100 112 1 5 2 6", "24 1 1 1"),),
        mutant_queries=(("FLAT_CODEC 24 6 16 100 200 1 0 2 6", "24 0 0 0"),),
    ),
    TriOracleCase(
        family="pe",
        model="PeStateBlockTransaction",
        domain="pe",
        counterexample_suffix=".no-poison.counterexample",
        ephyra_driver="pe_recorder_stateblock",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="tracked RS/category scopes accepted vs invalid/untracked RS and category return None (0)",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("SB_RS_SCOPE 168", "1"),
            ("SB_CAT_SCOPE 6", "2"),
        ),
        mutant_queries=(
            ("SB_RS_SCOPE 999", "0"),
            ("SB_CAT_SCOPE 99", "0"),
        ),
    ),
    TriOracleCase(
        family="pe",
        model="PeStateBlockValues",
        domain="pe",
        counterexample_suffix=".stale-apply.counterexample",
        ephyra_driver="pe_recorder_stateblock",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="captured tracked RS (COLORWRITEENABLE=168) restores saved value vs untracked RS (LIGHTING=137) preserving mutated value + default-state parity",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("SB_CAPTURE_APPLY 2 168 15 3", "15 1"),
            ("SB_DEF_RS 7 1 1115684864", "1"),
            ("SB_DEF_TSS 0 1", "4"),
        ),
        mutant_queries=(
            ("SB_CAPTURE_APPLY 2 137 1 0", "0 0"),
            ("SB_DEF_RS 7 0 1115684864", "0"),
            ("SB_DEF_TSS 1 1", "1"),
        ),
    ),
    TriOracleCase(
        family="pe",
        model="ComContainerLifetime",
        domain="pe",
        counterexample_suffix=".double-decrement.counterexample",
        ephyra_driver="com_slots_lease",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="matching acquire/release transfers parent ref cleanly vs zero-ref release blocks double-decrement",
        query_binding_kind="policy_predicate",
        safe_queries=(("COM_DUAL 1 0 1 0 1 0 1", "0 0 0 1 1 1 1 1 0 1"),),
        mutant_queries=(("COM_DUAL 0 0 1 0 1 0 1", "0 0 0 0 0 0 1 1 0 1"),),
    ),
    TriOracleCase(
        family="tracing",
        model="TracingSessionLifecycle",
        domain="tracing",
        counterexample_suffix=".reuse-before-quiescence.counterexample",
        ephyra_driver="queue_mipmap_tracing",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="quiescent artifact allows eviction/reuse (1) vs liveOwner=1 blocks reuse (0)",
        query_binding_kind="policy_predicate",
        safe_queries=(("TRACE_HR 100 105 10 0 0 0", "1 1 0 0 1"),),
        mutant_queries=(("TRACE_HR 100 105 10 0 1 0", "1 0 0 0 1"),),
    ),
    TriOracleCase(
        family="tracing",
        model="TracingBatchTransport",
        domain="tracing",
        counterexample_suffix=".early-publication.counterexample",
        ephyra_driver="queue_mipmap_tracing",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="causal publication bracket accepted (1) vs tsA > tsB + unc rejected (0)",
        query_binding_kind="policy_predicate",
        safe_queries=(("TRACE_HR 100 105 10 0 0 0", "1 1 0 0 1"),),
        mutant_queries=(("TRACE_HR 120 105 10 0 0 0", "0 1 0 0 1"),),
    ),
    TriOracleCase(
        family="tracing",
        model="TracingGpuRetirement",
        domain="tracing",
        counterexample_suffix=".early-retire.counterexample",
        ephyra_driver="queue_mipmap_tracing",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="zero refCount allows retirement (1) vs non-zero refCount=2 blocks early retirement (0)",
        query_binding_kind="policy_predicate",
        safe_queries=(("TRACE_HR 100 105 10 0 0 0", "1 1 0 0 1"),),
        mutant_queries=(("TRACE_HR 100 105 10 2 0 0", "1 0 0 0 1"),),
    ),
    TriOracleCase(
        family="present",
        model="PresentFrameLatency",
        domain="present",
        counterexample_suffix=".stalled-present-complete.counterexample",
        ephyra_driver="present_wsi_tokens",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="valid frame latency 3 accepted vs out-of-range latency 31 rejected",
        query_binding_kind="policy_predicate",
        safe_queries=(("MAX_FRAME_LATENCY 3", "1 3"),),
        mutant_queries=(("MAX_FRAME_LATENCY 31", "0 0"),),
    ),
    TriOracleCase(
        family="present",
        model="WsiSurfaceQuiescentRelease",
        domain="present",
        counterexample_suffix=".double-release.counterexample",
        ephyra_driver="present_wsi_tokens",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="first quiescent release succeeds vs already-released surface rejects double release",
        query_binding_kind="policy_predicate",
        safe_queries=(("WSI_LIFE 0 1 1 1 1 0 1 100 200 300 1 1 0 1", "1 1 1 1 1 1 0 1"),),
        mutant_queries=(("WSI_LIFE 0 1 1 1 1 0 1 100 200 300 1 1 1 1", "1 1 0 1 0 1 0 1"),),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="RenderPassLoadAndMemoryless",
        domain="direct_wire",
        counterexample_suffix=".load-memoryless-without-promote.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="non-load memoryless needs no promote (0) vs load on memoryless requires promote (1)",
        query_binding_kind="policy_predicate",
        safe_queries=(("MEMLESS_PROMOTE 0 0 1 1 0 0 1 1 1 1 3 5", "0 0 0 0 5"),),
        mutant_queries=(("MEMLESS_PROMOTE 0 1 1 1 0 0 1 1 1 1 3 5", "1 0 0 7 5"),),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="Metal4PassFenceAndVisibility",
        domain="direct_wire",
        counterexample_suffix=".bad-raw-no-visibility.counterexample",
        ephyra_driver="pass_store_elision",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="WAR execution-only omits device visibility (0) vs RAW write hazard requires device visibility (1)",
        query_binding_kind="policy_predicate",
        safe_queries=(("TBDR_PASS 1 0 1 1 1 1 0 0 0 0 1 0 5 3 0", "0 0 0 1 0"),),
        mutant_queries=(("TBDR_PASS 1 0 1 1 1 1 0 0 0 0 1 0 5 3 1", "0 0 0 1 1"),),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="TbdrPassReorderAndSubpassFusion",
        domain="direct_wire",
        counterexample_suffix=".hoist-across-hazard.counterexample",
        ephyra_driver="tbdr_chunk_certified",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        invariant_checked="hazard-free island allows hoist (0 1) vs hazard or query blocks hoist/replay (0 0 / 1 1)",
        query_binding_kind="policy_predicate",
        safe_queries=(("pass_replay_gate 0 0 1", "0 1"),),
        mutant_queries=(
            ("pass_replay_gate 0 1 1", "0 0"),
            ("pass_replay_gate 1 0 1", "1 1"),
        ),
    ),
    TriOracleCase(
        family="pass_tbdr",
        model="MultiSubpassTbdrFusion",
        domain="direct_wire",
        counterexample_suffix=".elide_live_intermediate.counterexample",
        ephyra_driver="tbdr_chunk_certified",
        lean_oracle="formal",
        cpp_diff_spec="tests/verification/property/dxmt9-formal-lean-differential-spec",
        invariant_checked="opaque un-tested draw allows intermediate overwrite (1 1) vs alpha-blended/tested draw blocks elision (0 0)",
        query_binding_kind="policy_predicate",
        safe_queries=(
            ("pass_blend_opaque 0 2 1 1 0 2 1 1", "1"),
            ("pass_alpha_always 0 1", "1"),
        ),
        mutant_queries=(
            ("pass_blend_opaque 1 5 6 1 0 2 1 1", "0"),
            ("pass_alpha_always 1 5", "0"),
        ),
    ),
    TriOracleCase(
        family="direct_wire",
        model="ShaderDualBackendCache",
        domain="pipeline",
        counterexample_suffix=".omit-backend-from-key.counterexample",
        ephyra_driver="d3dbc_msl_lowering",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="Direct AIR and MSL cache keys map to distinct backend namespaces (1 vs 0)",
        query_binding_kind="policy_predicate",
        safe_queries=(("PSO_ARCH_CACHE 1 1 5 5 123 123 0", "1 1 1"),),
        mutant_queries=(("PSO_ARCH_CACHE 1 0 5 5 123 123 0", "1 0 1"),),
    ),
    TriOracleCase(
        family="direct_wire",
        model="Metal4ArchiveAndCrossFrameElision",
        domain="pipeline",
        counterexample_suffix=".elide-read-before-clear.counterexample",
        ephyra_driver="tbdr_chunk_certified",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="D3D9-discard-only cross-frame elision policy: closed full-screen clear allows coalesce/discard (1 6) vs open pass partial rect keeps store (0 0)",
        query_binding_kind="policy_predicate",
        safe_queries=(("TBDR_PASS 0 0 1 1 7 7 0 1 1 3 1 1 5 3 1", "1 6 1 1 1"),),
        mutant_queries=(("TBDR_PASS 1 0 1 1 7 7 1 1 1 3 1 1 5 3 1", "0 0 1 1 1"),),
    ),
    TriOracleCase(
        family="lifetime",
        model="NoOverwriteByteRange",
        domain="resources",
        counterexample_suffix=".counterexample",
        ephyra_driver="resource_lifetime_reclaim",
        lean_oracle="semantics",
        cpp_diff_spec="tests/verification/property/dxmt9-semantics-lean-differential-spec",
        invariant_checked="DISCARD|NOOVERWRITE clears DISCARD safely vs READONLY|NOSYSLOCKWAIT preserves read-only scope",
        query_binding_kind="policy_predicate",
        safe_queries=(("LOCK_FLAGS 12288", "4096 1 0 512"),),
        mutant_queries=(("LOCK_FLAGS 8208", "16 0 0 2048"),),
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


def _validate_case_non_tautological(cases: tuple[TriOracleCase, ...]) -> list[str]:
    errs: list[str] = []
    seen_signatures: dict[tuple[str, tuple[tuple[str, str], ...], tuple[tuple[str, str], ...]], str] = {}
    for case in cases:
        if case.query_binding_kind not in ("transition_replay", "policy_predicate"):
            errs.append(f"{case.model}: invalid query_binding_kind {case.query_binding_kind!r}")
            continue
        if case.query_binding_kind == "transition_replay" and len(case.safe_queries) < 2:
            errs.append(
                f"{case.model}: query_binding_kind='transition_replay' requires >= 2 safe_queries"
            )
            continue
        if not case.safe_queries or not case.mutant_queries:
            errs.append(f"{case.model}: empty safe_queries or mutant_queries")
            continue
        if case.safe_queries == case.mutant_queries:
            errs.append(f"{case.model}: tautological case (safe_queries == mutant_queries)")
            continue
        safe_verdicts = [exp for _, exp in case.safe_queries]
        mut_verdicts = [exp for _, exp in case.mutant_queries]
        if safe_verdicts == mut_verdicts:
            errs.append(
                f"{case.model}: tautological verdicts (safe and mutant expect identical replies {safe_verdicts})"
            )
            continue
        sig = (case.lean_oracle, case.safe_queries, case.mutant_queries)
        if sig in seen_signatures:
            errs.append(
                f"{case.model}: duplicate query signature already used by {seen_signatures[sig]}"
            )
            continue
        seen_signatures[sig] = case.model
    return errs


import re


def _strip_tla_comments(text: str) -> str:
    text = re.sub(r"\(\*.*?\*\)", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    return "\n".join(line.split(r"\*", 1)[0] for line in text.splitlines())


def _parse_tla_module(
    path: Path, expected_name: str, tla_root: Path
) -> tuple[dict[str, str], list[str]]:
    raw = path.read_text(encoding="utf-8", errors="replace")
    stripped = _strip_tla_comments(raw)
    errs: list[str] = []
    if not re.search(rf"^-{{4,}}\s*MODULE\s+{re.escape(expected_name)}\s*-{{4,}}\s*$", stripped, re.M):
        errs.append(f"{path.name}: missing '---- MODULE {expected_name} ----' header")
    if not re.search(r"^={4,}\s*$", stripped, re.M):
        errs.append(f"{path.name}: missing '====' footer")
    defs: dict[str, str] = {}
    lines = stripped.splitlines()
    cur_name: str | None = None
    cur_body: list[str] = []
    def_re = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*(?:\([^)]*\))?\s*==(.*)$")
    for ln in lines:
        m = def_re.match(ln)
        if m:
            if cur_name is not None:
                defs[cur_name] = "\n".join(cur_body)
            cur_name = m.group(1)
            cur_body = [m.group(2)]
        elif cur_name is not None:
            if ln.startswith(("====", "EXTENDS ", "CONSTANTS ", "CONSTANT ", "VARIABLES ", "VARIABLE ", "ASSUME ")):
                defs[cur_name] = "\n".join(cur_body)
                cur_name = None
                cur_body = []
            else:
                cur_body.append(ln)
    if cur_name is not None:
        defs[cur_name] = "\n".join(cur_body)

    # Pull operator definitions from sibling / generated EXTENDS modules if present.
    for ext_match in re.finditer(r"^EXTENDS\s+(.+)$", stripped, re.M):
        for mod_name in (tok.strip() for tok in ext_match.group(1).split(",")):
            if not mod_name or mod_name in {"Naturals", "Integers", "Sequences", "FiniteSets", "TLC", "Bags", "Reals"}:
                continue
            for cand in (path.parent / f"{mod_name}.tla", tla_root / "generated" / f"{mod_name}.tla"):
                if cand.is_file():
                    sub_defs, _ = _parse_tla_module(cand, mod_name, tla_root)
                    for k, v in sub_defs.items():
                        defs.setdefault(k, v)
                    break
    return defs, errs


def _tla_reachable_ops(defs: dict[str, str], roots: set[str]) -> set[str]:
    visited: set[str] = set()
    stack = [r for r in roots if r in defs]
    while stack:
        cur = stack.pop()
        if cur in visited:
            continue
        visited.add(cur)
        body = defs.get(cur, "")
        for ref in re.findall(r"\b([A-Za-z_][A-Za-z0-9_]*)\b", body):
            if ref in defs and ref not in visited:
                stack.append(ref)
    return visited


def _tla_operator_covers(defs: dict[str, str], roots: set[str], target: str) -> bool:
    return target in _tla_reachable_ops(defs, roots)


def _extract_expected_targets(expected: str) -> list[str]:
    targets: list[str] = []
    for m in re.finditer(r"\b(?:Invariant|Property)\s+([A-Za-z_][A-Za-z0-9_]*)\b", expected):
        targets.append(m.group(1))
    for m in re.finditer(r"\bInvariant\s+\(([A-Za-z_][A-Za-z0-9_|]+)\)\s+is\s+violated", expected):
        targets.extend(m.group(1).split("|"))
    for m in re.finditer(
        r"\bTemporal\s+propert(?:y\s+([A-Za-z_][A-Za-z0-9_]*)\s+was|"
        r"\(ies\s+were\|y\s+([A-Za-z_][A-Za-z0-9_]*)\s+was\))\s+violated",
        expected,
    ):
        targets.append(m.group(1) or m.group(2))
    # Preserve order while deduplicating.
    return list(dict.fromkeys(t for t in targets if t))


def _strip_tla_strings(body: str) -> str:
    return re.sub(r'"(?:\\.|[^"\\])*"', '""', body)


def _validate_tla_body_syntax(name: str, body: str) -> str | None:
    s = _strip_tla_strings(body).strip()
    if not s:
        return f"operator {name!r} has an empty body"
    if "%%" in s:
        return f"operator {name!r} contains invalid token sequence '%%'"
    stack: list[str] = []
    i = 0
    n = len(s)
    while i < n:
        if s[i : i + 2] == "<<":
            stack.append(">>")
            i += 2
            continue
        if s[i : i + 2] == ">>":
            if not stack or stack[-1] != ">>":
                return f"operator {name!r} has unbalanced '>>'"
            stack.pop()
            i += 2
            continue
        ch = s[i]
        if ch == "(":
            stack.append(")")
        elif ch == "[":
            stack.append("]")
        elif ch == "{":
            stack.append("}")
        elif ch in (")", "]", "}"):
            if not stack or stack[-1] != ch:
                return f"operator {name!r} has unbalanced {ch!r}"
            stack.pop()
        i += 1
    if stack:
        return f"operator {name!r} has unclosed delimiter expecting {stack[-1]!r}"
    return None


def _strip_outer_parens(expr: str) -> str:
    s = expr.strip()
    while s.startswith("(") and s.endswith(")"):
        depth = 0
        wraps = True
        for i, ch in enumerate(s):
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0 and i != len(s) - 1:
                    wraps = False
                    break
        if wraps and depth == 0:
            s = s[1:-1].strip()
        else:
            break
    return s


def _is_trivial_true_body(body: str) -> bool:
    s = _strip_outer_parens(_strip_tla_strings(body))
    if not s:
        return True
    if s == "TRUE":
        return True
    conjuncts = [c.strip() for c in re.split(r"/\\", s) if c.strip()]
    return bool(conjuncts) and all(_strip_outer_parens(c) == "TRUE" for c in conjuncts)


def _is_trivial_next_body(body: str) -> bool:
    s = _strip_outer_parens(_strip_tla_strings(body))
    if s in ("", "TRUE", "FALSE"):
        return True
    return re.fullmatch(r"UNCHANGED\s+(?:[A-Za-z_][A-Za-z0-9_]*|<<[^>]+>>)", s) is not None


def _find_next_operator(cfg: ParsedCfg, defs: dict[str, str]) -> str | None:
    if cfg.next:
        return cfg.next
    if cfg.spec and cfg.spec in defs:
        m = re.search(r"\[\]\s*\[\s*([A-Za-z_][A-Za-z0-9_]*)\s*\]_", defs[cfg.spec])
        if m:
            return m.group(1)
    return None


@dataclass(frozen=True)
class ParsedCfg:
    spec: str | None
    init: str | None
    next: str | None
    constants: dict[str, str]
    invariants: set[str]
    properties: set[str]


def _parse_tla_cfg(path: Path) -> tuple[ParsedCfg | None, list[str]]:
    raw = path.read_text(encoding="utf-8", errors="replace")
    lines = _strip_tla_comments(raw).splitlines()
    spec: str | None = None
    init: str | None = None
    nxt: str | None = None
    constants: dict[str, str] = {}
    invariants: set[str] = set()
    properties: set[str] = set()
    errs: list[str] = []
    section: str | None = None
    id_re = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
    assign_re = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.+)$")

    for lineno, raw_ln in enumerate(lines, start=1):
        ln = raw_ln.strip()
        if not ln:
            continue
        parts = ln.split(None, 1)
        kw = parts[0]
        rest = parts[1].strip() if len(parts) > 1 else ""
        if kw == "SPECIFICATION":
            if not id_re.match(rest):
                errs.append(f"{path.name}:{lineno}: malformed SPECIFICATION {rest!r}")
            spec = rest
            section = None
        elif kw == "INIT":
            if not id_re.match(rest):
                errs.append(f"{path.name}:{lineno}: malformed INIT {rest!r}")
            init = rest
            section = None
        elif kw == "NEXT":
            if not id_re.match(rest):
                errs.append(f"{path.name}:{lineno}: malformed NEXT {rest!r}")
            nxt = rest
            section = None
        elif kw == "CHECK_DEADLOCK":
            if rest not in ("TRUE", "FALSE"):
                errs.append(f"{path.name}:{lineno}: malformed CHECK_DEADLOCK {rest!r}")
            section = None
        elif kw in ("CONSTANT", "CONSTANTS"):
            section = "CONSTANTS"
            if rest:
                m = assign_re.match(rest)
                if not m:
                    errs.append(f"{path.name}:{lineno}: malformed CONSTANT {rest!r}")
                else:
                    constants[m.group(1)] = " ".join(m.group(2).split())
        elif kw in ("INVARIANT", "INVARIANTS"):
            section = "INVARIANTS"
            for tok in rest.split():
                if not id_re.match(tok):
                    errs.append(f"{path.name}:{lineno}: malformed INVARIANT {tok!r}")
                else:
                    invariants.add(tok)
        elif kw in ("PROPERTY", "PROPERTIES"):
            section = "PROPERTIES"
            for tok in rest.split():
                if not id_re.match(tok):
                    errs.append(f"{path.name}:{lineno}: malformed PROPERTY {tok!r}")
                else:
                    properties.add(tok)
        elif kw in ("SYMMETRY", "VIEW", "CONSTRAINT", "ACTION_CONSTRAINT"):
            section = None
        elif section == "CONSTANTS":
            m = assign_re.match(ln)
            if not m:
                errs.append(f"{path.name}:{lineno}: malformed CONSTANT line {ln!r}")
            else:
                constants[m.group(1)] = " ".join(m.group(2).split())
        elif section == "INVARIANTS":
            for tok in ln.split():
                if not id_re.match(tok):
                    errs.append(f"{path.name}:{lineno}: malformed INVARIANT line {tok!r}")
                else:
                    invariants.add(tok)
        elif section == "PROPERTIES":
            for tok in ln.split():
                if not id_re.match(tok):
                    errs.append(f"{path.name}:{lineno}: malformed PROPERTY line {tok!r}")
                else:
                    properties.add(tok)
        else:
            errs.append(f"{path.name}:{lineno}: unrecognized cfg directive {ln!r}")
    if errs:
        return None, errs
    if not (spec or (init and nxt)):
        return None, [f"{path.name}: cfg missing SPECIFICATION or INIT/NEXT"]
    return ParsedCfg(spec, init, nxt, constants, invariants, properties), []


def _validate_tla_and_cfgs(
    model: str, tla_root: Path, tla_file: Path, cfg_file: Path, ce_file: Path, expected: str
) -> list[str]:
    defs, errs = _parse_tla_module(tla_file, model, tla_root)
    safe_cfg, safe_errs = _parse_tla_cfg(cfg_file)
    ce_cfg, ce_errs = _parse_tla_cfg(ce_file)
    errs.extend(safe_errs)
    errs.extend(ce_errs)
    if safe_cfg is None or ce_cfg is None or errs:
        return errs
    for label, cfg in (("safe", safe_cfg), ("counterexample", ce_cfg)):
        for ref in filter(None, (cfg.spec, cfg.init, cfg.next)):
            if ref not in defs:
                errs.append(f"{model}: {label} cfg references undefined operator {ref!r}")
        for ref in sorted(cfg.invariants | cfg.properties):
            if ref not in defs:
                errs.append(f"{model}: {label} cfg references undefined check {ref!r}")
    if errs:
        return errs
    if not (ce_cfg.invariants | ce_cfg.properties):
        errs.append(f"{model}: counterexample cfg {ce_file.name} checks no INVARIANT or PROPERTY")
    if (
        ce_cfg.constants == safe_cfg.constants
        and ce_cfg.spec == safe_cfg.spec
        and ce_cfg.init == safe_cfg.init
        and ce_cfg.next == safe_cfg.next
    ):
        errs.append(
            f"{model}: counterexample cfg {ce_file.name} is identical to safe cfg {cfg_file.name}"
        )
    targets = _extract_expected_targets(expected)
    if not targets:
        errs.append(
            f"{model}: expected string {expected!r} does not name an Invariant or Property"
        )
    else:
        for target in targets:
            if not _tla_operator_covers(defs, ce_cfg.invariants | ce_cfg.properties, target):
                errs.append(
                    f"{model}: counterexample cfg {ce_file.name} does not check expected {target!r}"
                )
            elif target in defs and _is_trivial_true_body(defs[target]):
                errs.append(
                    f"{model}: target invariant/property {target!r} has trivial TRUE body"
                )
    safe_roots = {r for r in (safe_cfg.spec, safe_cfg.init, safe_cfg.next) if r} | safe_cfg.invariants | safe_cfg.properties
    ce_roots = {r for r in (ce_cfg.spec, ce_cfg.init, ce_cfg.next) if r} | ce_cfg.invariants | ce_cfg.properties
    reachable_all = _tla_reachable_ops(defs, safe_roots | ce_roots)
    for op_name in sorted(reachable_all):
        if syn_err := _validate_tla_body_syntax(op_name, defs[op_name]):
            errs.append(f"{model}: {syn_err}")
    for label, cfg in (("safe", safe_cfg), ("counterexample", ce_cfg)):
        next_op = _find_next_operator(cfg, defs)
        if next_op and next_op in defs and _is_trivial_next_body(defs[next_op]):
            errs.append(
                f"{model}: {label} transition operator {next_op!r} is trivial (no state change)"
            )
    diff_consts = {
        k
        for k in (set(safe_cfg.constants) | set(ce_cfg.constants))
        if safe_cfg.constants.get(k) != ce_cfg.constants.get(k)
    }
    if diff_consts:
        ce_reachable = _tla_reachable_ops(defs, ce_roots)
        ce_corpus = "\n".join(_strip_tla_strings(defs[op]) for op in ce_reachable if op in defs)
        for const_name in sorted(diff_consts):
            if not re.search(rf"\b{re.escape(const_name)}\b", ce_corpus):
                errs.append(
                    f"{model}: counterexample cfg differs on constant {const_name!r}, "
                    f"which is unused in reachable operators"
                )
    return errs


def run_tri_oracle(
    repo_root: Path,
    build_dir: Path,
    live_tlc: bool = False,
    run_cpp: bool = False,
    strict: bool = False,
    oracle_bin_dir: Path | None = None,
    model_filter: str | None = None,
) -> tuple[int, dict]:
    tla_manifest = tomllib.loads((repo_root / "formal/tla/MANIFEST.toml").read_text(encoding="utf-8"))
    fuzz_manifest = tomllib.loads((repo_root / "tests/verification/fuzz/MANIFEST.toml").read_text(encoding="utf-8"))

    tla_models = {(m["domain"], m["name"]) for m in tla_manifest.get("model", [])}
    tla_ce_expected = {
        (c["domain"], c["model"], c["suffix"]): c.get("expected", "")
        for c in tla_manifest.get("counterexample", [])
    }
    fuzz_drivers = {t["driver"] for t in fuzz_manifest.get("target", []) if t.get("status") == "active"}

    selected_cases = tuple(c for c in CORE_CASES if not model_filter or c.model == model_filter)
    clients: dict[str, LeanOracleClient] = {}
    for kind in ("ring", "state", "formal", "semantics"):
        clients[kind] = LeanOracleClient(kind, bin_dir=oracle_bin_dir)

    results: list[dict] = []
    errors: list[str] = _validate_case_non_tautological(CORE_CASES)
    if model_filter and not selected_cases:
        errors.append(f"model filter matched 0 core cases: {model_filter!r}")
    lean_unavailable = False
    cpp_executed: dict[str, str] = {}
    cpp_models_covered: dict[str, list[str]] = {}

    try:
        for case in selected_cases:
            entry: dict = {
                "family": case.family,
                "model": case.model,
                "domain": case.domain,
                "counterexample": case.model + case.counterexample_suffix + ".cfg",
                "ephyra_driver": case.ephyra_driver,
                "lean_query_kind": case.query_binding_kind,
                "lean_query_description": case.invariant_checked,
                "tla_manifest_status": "pass",
                "tla_counterexample_verified": False,
                "tla_counterexample_replay_status": "not-run-offline",
                "tla_status": "manifest-only",
                "lean_status": "pass",
                "cpp_suite_ref": case.cpp_diff_spec,
                "cpp_status": "skipped",
            }
            # 1. TLA+ artifact + manifest + counterexample cfg non-equivalence + Ephyra driver
            tla_file = repo_root / "formal/tla" / case.domain / f"{case.model}.tla"
            cfg_file = repo_root / "formal/tla" / case.domain / f"{case.model}.cfg"
            ce_file = repo_root / "formal/tla" / case.domain / f"{case.model}{case.counterexample_suffix}.cfg"
            if (case.domain, case.model) not in tla_models or not tla_file.is_file() or not cfg_file.is_file():
                entry["tla_manifest_status"] = "fail"
                entry["tla_status"] = "fail"
                errors.append(f"{case.model}: missing TLA+ model/cfg in formal/tla/MANIFEST.toml")
            elif (case.domain, case.model, case.counterexample_suffix) not in tla_ce_expected or not ce_file.is_file():
                entry["tla_manifest_status"] = "fail"
                entry["tla_status"] = "fail"
                errors.append(f"{case.model}: missing counterexample {case.counterexample_suffix}")
            elif cfg_errs := _validate_tla_and_cfgs(
                case.model,
                repo_root / "formal/tla",
                tla_file,
                cfg_file,
                ce_file,
                tla_ce_expected[(case.domain, case.model, case.counterexample_suffix)],
            ):
                entry["tla_manifest_status"] = "fail"
                entry["tla_counterexample_replay_status"] = "fail"
                entry["tla_status"] = "fail"
                errors.extend(cfg_errs)
            elif case.ephyra_driver not in fuzz_drivers:
                entry["tla_manifest_status"] = "fail"
                entry["tla_status"] = "fail"
                errors.append(f"{case.model}: missing active Ephyra driver {case.ephyra_driver}")
            elif live_tlc:
                rc = subprocess.run(
                    [
                        "bash",
                        str(repo_root / "scripts/run_python.sh"),
                        str(repo_root / "formal/prove.py"),
                        "--tla",
                        "--strict",
                        "--model",
                        case.model,
                    ],
                    cwd=repo_root,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                )
                if rc.returncode != 0:
                    entry["tla_counterexample_replay_status"] = "fail"
                    entry["tla_status"] = "fail"
                    errors.append(f"{case.model}: live TLC failed (rc={rc.returncode})")
                else:
                    entry["tla_counterexample_verified"] = True
                    entry["tla_counterexample_replay_status"] = "pass"
                    entry["tla_status"] = "pass"

            # 2. Lean 4 oracle safe + mutant replay (never false-green when missing)
            client = clients[case.lean_oracle]
            if not client.available:
                entry["lean_status"] = "unavailable"
                lean_unavailable = True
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

            # 3. Shared C++ differential spec tool check (distinct from per-model replay)
            cpp_bin = build_dir / case.cpp_diff_spec
            cpp_models_covered.setdefault(case.cpp_diff_spec, []).append(case.model)
            if case.cpp_diff_spec in cpp_executed:
                shared_status = cpp_executed[case.cpp_diff_spec]
                entry["cpp_status"] = (
                    "not-built" if shared_status == "not-built" else f"shared-suite-{shared_status}"
                )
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
                entry["cpp_status"] = f"shared-suite-{status}"
            else:
                cpp_executed[case.cpp_diff_spec] = "not-built"
                entry["cpp_status"] = "not-built"
                if strict and run_cpp:
                    errors.append(f"{case.model}: C++ diff spec binary not built: {cpp_bin}")

            results.append(entry)
    finally:
        for client in clients.values():
            client.close()

    if errors:
        exit_code = 1
        overall = "fail"
    elif lean_unavailable:
        exit_code = 77
        overall = "skip"
    else:
        exit_code = 0
        overall = "pass"

    tool_checks = {
        suite: {
            "status": status,
            "models_covered": cpp_models_covered.get(suite, []),
        }
        for suite, status in sorted(cpp_executed.items())
    }
    receipt = {
        "schema": "dxmt9.tla_tri_oracle.v3",
        "mode": "live-tlc" if live_tlc else "offline-traces",
        "structural_audit_status": overall,
        "tlc_counterexample_verification": "verified" if (live_tlc and exit_code == 0) else "not-run-offline",
        "live_tlc_verified": bool(live_tlc and exit_code == 0),
        "strict": strict,
        "run_cpp": run_cpp,
        "model_filter": model_filter,
        "models_checked": len(results),
        "families_checked": len({r["family"] for r in results}),
        "status": overall,
        "tool_checks": tool_checks,
        "errors": errors,
        "results": results,
    }
    return exit_code, receipt


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--offline-traces", action="store_true", default=True,
                      help="replay safe/mutant queries against Lean 4 & C++ oracles (default)")
    mode.add_argument("--live-tlc", action="store_true",
                      help="also run live TLC on each core model")
    parser.add_argument("--model", help="restrict tri-oracle replay to a single model")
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
        model_filter=args.model,
    )
    if args.json:
        print(json.dumps(receipt, indent=2))
    else:
        for err in receipt["errors"]:
            print(f"tri-oracle FAIL: {err}", file=sys.stderr)
        lean_ok = sum(1 for r in receipt["results"] if r["lean_status"] == "pass")
        lean_replays = sum(
            1
            for r in receipt["results"]
            if r["lean_status"] == "pass" and r["lean_query_kind"] == "transition_replay"
        )
        lean_policies = sum(
            1
            for r in receipt["results"]
            if r["lean_status"] == "pass" and r["lean_query_kind"] == "policy_predicate"
        )
        tlc_ok = sum(
            1 for r in receipt["results"] if r["tla_counterexample_verified"]
        )
        if receipt["mode"] == "live-tlc":
            headline = f"tri-oracle {receipt['status'].upper()} (live-tlc)"
        elif receipt["status"] == "pass":
            headline = (
                "tri-oracle STRUCTURAL-AUDIT-PASS (offline-traces; "
                "TLC counterexamples NOT verified offline)"
            )
        else:
            headline = f"tri-oracle {receipt['status'].upper()} (offline-traces)"
        print(
            f"{headline}: "
            f"{receipt['models_checked']} core models across {receipt['families_checked']} families "
            f"(lean_verified={lean_ok}/{receipt['models_checked']} "
            f"[transition_replays={lean_replays}, policy_predicates={lean_policies}], "
            f"live_tlc_verified={tlc_ok}/{receipt['models_checked']}, "
            f"shared_cpp_suites={len(receipt['tool_checks'])})"
        )
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
