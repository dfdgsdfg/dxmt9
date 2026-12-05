---
type: "Spec Gap"
title: "Direct Wire-to-Metal Encode Gaps"
description: "Implementation and verification evidence gaps for the CPU-first direct wire-to-Metal encode lane (R-BACK-45.x)."
tags: [specs, backend, direct-wire-encode, gap]
---

# Direct Wire-to-Metal Encode — Gaps

Domain-owned tracker for [`requirements.md`](requirements.md) (`R-BACK-45.1`–`R-BACK-45.14`)
and [`spec.md`](spec.md). Root backend rollup: [`../gap.md`](../gap.md).

This lane has **bounded Stage 1 formal verification and partial native predicate binding (T03)**, with no runtime implementation (`ExperimentalCandidate`, default OFF,
no runtime selector added to `agents/rules/environment_variables*.rules.md` per
`R-BACK-42.7`).

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Formal TLA+ lifecycle & ordering model | implemented (bounded Stage 1) | `DirectWireEncodeLifecycle.tla`: TLC safety and separate weak-fair progress each pass with **5,443 distinct / 10,559 generated** states; checks FIFO chunk/mutation execution, current-generation snapshot/lease capture, local pre-effect rejection, slab exclusivity/read lifetime, sequence/Present identity and monotonic waterlines, tail-only completion, lease retirement, same-queue failure drain and no retry/inline completion. Progress proves eventual admitted-chunk settlement, failure fail-stop, and Present completion or explicit failure. All four targeted negative controls fail as intended; registered in `scripts/check/verify_tla.sh` / `dxmt9-verify-tla`. | T03 native predicates bind admission, FIFO head selection, slab release, retirement/drain and waterline safety projections; runtime owner integration remains open. Bounds: two ingress attempts, two recycled slabs/backings, one Managed mutation, at most two sub-CBs. Structural validation and arena capture are abstract atomic transactions; no parser bytes, C++ memory ordering, allocation implementation, shader ABI, Metal driver, unbounded generation wrap or pixels are proved. Scheduler/GPU/fence fairness is assumed. | `R-BACK-45.5`–`45.7`, `R-BACK-45.12`, `R-VERIF-1.5` |
| Formal TLA+ dirty-state, clear, & hazard refinement | implemented (bounded Stage 1) | `DirectWireStateRefinement.tla`: TLC passes **1,680 distinct / 1,680 generated** states (56 initial states), checking `DrawBindingMatchesReference`, `ObservedAttachmentsMatchReference`, `NoActivePassRawRead`, `EffectiveStateMatchesReference`, `PendingClearRefinement`, `ClosedPassHasNoWrites`, and `TypeOK`. Covers A→B→A, reopen without mutation, pass switch/sub-CB/barrier/post-blit boundaries, canonical texture aliases, independent color/depth/stencil, overlapping clear coalescing, draw load-action consumption, RT-switch/barrier/partial-clear/chunk-end flush. All three targeted negative controls fail; registered in the full gate. | T03 native predicates bind dirty-mask, pending-clear eligibility/flush and canonical hazard safety projections; full decoder/fake-backend integration remains open. Bounds: one binding domain/one-bit dirty masks, two canonical textures, two regions per aspect and symbolic 0/1 contents in a finite distinguishing grammar; not arbitrary opcode sequences, full binding masks, shader ABI, precision, concrete pixel values, MSAA, store relaxation, C++ memory ordering or Metal behavior. No liveness claim is needed for this synchronous interpreter. | `R-BACK-45.8`–`45.11`, `R-VERIF-1.5` |
## Stage 1 TLC results

Direct runs use TLC 2.19 (08 August 2024, revision `5a47802`), one worker, with `CHECK_DEADLOCK FALSE` in every
configuration. Counts below are **distinct / generated**; expected failures
stop at their first targeted invariant violation and are not exhaustive graphs.

| Configuration suffix | Result | Distinct / generated | Exact violated invariant |
|---|---|---|---|
| `DirectWireEncodeLifecycle.cfg` | pass | 5,443 / 10,559 | none |
| `DirectWireEncodeLifecycle.progress.cfg` | pass | 5,443 / 10,559 | none |
| `premature-slab-reuse.counterexample.cfg` | expected failure (exit 12) | 33 / 37 | `SlabReadSafety` |
| `mutation-reorder.counterexample.cfg` | expected failure (exit 12) | 45 / 51 | `MutationBeforeDraw` |
| `post-effect-skip-drain.counterexample.cfg` | expected failure (exit 12) | 150 / 199 | `PostEffectDrainSafety` |
| `stale-snapshot.counterexample.cfg` | expected failure (exit 12) | 5 / 5 | `SnapshotLeaseSafety` |
| `DirectWireStateRefinement.cfg` | pass | 1,680 / 1,680 | none |
| `missing-reopen-dirty.counterexample.cfg` | expected failure (exit 12) | 505 / 505 | `DrawBindingMatchesReference` |
| `lost-pending-clear.counterexample.cfg` | expected failure (exit 12) | 841 / 841 | `ObservedAttachmentsMatchReference` |
| `missed-raw-hazard.counterexample.cfg` | expected failure (exit 12) | 561 / 785 | `NoActivePassRawRead` |

The full `bash scripts/check/verify_tla.sh` gate exits **0**: **74 safety +
9 progress + 188 expected-failure configurations = 271**. The lifecycle
configuration also checks `RejectNoQueueEffect`, `MonotonicWaterlines`, and
`NoRetryAfterFailure` as temporal action properties. The skip-drain trace
contains a committed prefix still in flight, rather than only a pre-effect
failure. Stage 1 does not authorize default-on promotion or substitute for
native binding and GPU evidence.

## Remaining implementation and promotion gates

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Shared pure predicates & native unit/fake-backend suite | partial (T03 predicates landed) | `src/dxmt9/dxmt9_direct_wire_predicates.hpp` and `dxmt9-direct-wire-predicates-spec` bind lifecycle/state safety projections to exhaustive/truth-table native tests, all seven negative-trace cases, A→B→A generations, aspect-qualified clears, canonical surface aliases, and classification of all 21 active V2 opcodes (`1..4`, `14..30`, including `GENERATE_MIPMAPS`). Header comments freeze Wave 2 ingress/slab and unified-FIFO ownership contracts; predicates are not yet runtime call sites. | T04/T05 and later runtime owners must consume these predicates; T13 still needs `dxmt9-direct-wire-encode-spec` fake-backend/full-opcode execution coverage, zero `ChunkSlot`/Replay activity, warm-path zero heap allocation, and disabled-observer audit. | `R-BACK-45.2`–`45.4`, `R-BACK-45.8`–`45.13`, `R-VERIF-1.6` |
| Synchronous ingress & unified Encode FIFO | not started | Existing V2 wire validation and `HandleArena::inspect` buffer snapshot capture exist in the current pipeline. | Implement `DirectWireIngress`, recycled wire byte slabs, unified `DirectEncodeQueue` ordering `ValidatedWireChunk` and `ManagedMutationTask`, and single drain fence. | `R-BACK-45.3`, `R-BACK-45.5`–`45.7` |
| Single-pass `DirectMetalEncoder` & `DirectEncodeState` | not started | Existing Metal resource/PSO/DSS/blit/Presenter primitives exist in `src/dxmt9/`. | Implement `DirectEncodeState`, dirty-bitmask delta-through binding, constant dirty-range ring upload, built-in `PendingClearState` fusion, O(1) active-pass hazard check, sub-CB chaining, and post-effect prefix drain. | `R-BACK-45.4`, `R-BACK-45.8`–`45.13` |
| Provider registry & opt-in selector | not started | Policy class defined as `ExperimentalCandidate` (default OFF). | Register device-scoped selector in `specs/backend/render-provider/spec.md`, implement typed resolver with `SerialFinalSlotThread` fallback, add mode-matrix test, and mirror in `agents/rules/environment_variables_renderer.rules.md` only after runtime honors it (`R-BACK-42.7`). | `R-BACK-45.1`, `R-BACK-42.1`–`42.7` |
| Deterministic GPU readback oracle | not started | None. | Run full `shader_runner_dxmt9` corpus and captured-scene pixel parity comparisons against `SerialFinalSlotThread` across FFP, SM2/3, UP draws, `TriangleFan`, aspect clears, queries, MSAA, and surface ops. | `R-BACK-45.1`, `R-BACK-45.4`, `R-BACK-45.9`–`45.12`, `R-VERIF-1.7` |
| Wild correctness & end-to-end performance promotion gate | not started | None. | Run supervised wild correctness and matched observer-off ABBA throughput/CPU comparisons across 3DMark05 GT1/GT2/GT3, 3DMark06, SFIV, and S.T.A.L.K.E.R. CoP Day before considering default promotion. | `R-BACK-45.1`, `R-BACK-45.14`, `R-BACK-42.8`, `R-VERIF-1.8` |
