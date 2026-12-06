---
type: "Spec Gap"
title: "Direct Wire-to-Metal Encode Gaps"
description: "Implementation and verification evidence gaps for the CPU-first direct wire-to-Metal encode lane (R-BACK-45.x)."
tags: [specs, backend, direct-wire-encode, gap]
---

# Direct Wire-to-Metal Encode — Gaps

Domain-owned tracker for [`requirements.md`](requirements.md) (`R-BACK-45.1`–`R-BACK-45.14`)
and [`spec.md`](spec.md). Root backend rollup: [`../gap.md`](../gap.md).

T03–T12 implementation is complete: shared predicates, bounded storage/FIFO,
synchronous ingress, flat state, single-pass decoder, Metal draw/surface/query/
Present operations, tail completion, and device-scoped opt-in routing/adapters.
T13 native fake-backend coverage is also present. The lane remains
`ExperimentalCandidate`, default OFF; `DXMT9_EXECUTION_LANE=direct-wire` is an
explicit immutable per-device request with fail-closed serial fallback.
The historical Stage 1 table below records bounded formal evidence, not GPU
parity or default-on promotion.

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

## Implementation closure and remaining promotion gates

T12 adds `dxmt9-direct-wire-routing-spec`: default serial and opt-in live Metal
devices, no Replay worker, canonical V2 ingress, Clear + UP Draw + Event Query,
completion/readback, single drain, and clean reset/teardown. This small smoke
is not the comprehensive deterministic GPU parity oracle (T15/T16). T17 wild
correctness and T18 matched observer-off ABBA promotion remain open.

Verification: the seven focused T12 routing/ingress/encode/lifecycle/predicate/
retirement/reset tests pass, and the full `dxmt9-verify-tla` gate passes. The
routing smoke also verifies a Managed buffer unlock's staged bytes, repeated
submission after worker-owned reset, and capture-conflict serial fallback.

The following earlier task rows are historical implementation planning; their
implementation gaps are superseded by T03–T12 closure above. Their explicit
scope limitations and GPU/promotion debts still apply.

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Shared pure predicates & native unit/fake-backend suite | partial (T03 predicates landed) | `src/dxmt9/dxmt9_direct_wire_predicates.hpp` and `dxmt9-direct-wire-predicates-spec` bind lifecycle/state safety projections to exhaustive/truth-table native tests, all seven negative-trace cases, A→B→A generations, aspect-qualified clears, canonical surface aliases, and classification of all 21 active V2 opcodes (`1..4`, `14..30`, including `GENERATE_MIPMAPS`). Header comments freeze Wave 2 ingress/slab and unified-FIFO ownership contracts; predicates are not yet runtime call sites. | T04 storage and T07a state consume the relevant predicates; ingress/queue/encoder runtime owners must still integrate them. T13 still needs `dxmt9-direct-wire-encode-spec` fake-backend/full-opcode execution coverage, zero `ChunkSlot`/Replay activity, warm-path zero heap allocation, and disabled-observer audit. | `R-BACK-45.2`–`45.4`, `R-BACK-45.8`–`45.13`, `R-VERIF-1.6` |
| Bounded wire storage & completion ownership | partial (T04 storage/unit tests landed) | `src/dxmt9/dxmt9_direct_wire_storage.hpp` / `dxmt9_direct_wire_storage.cpp`: bounded recycled slab pool, exclusive reader/decode release gates, move-only retained handles and captured buffer backing leases, and `ValidatedWireChunk::splitForCompletion` separating slab recycling from `DirectWireCompletionRecord::retire`. `dxmt9-direct-wire-storage-spec` covers exhaustion, premature reuse rejection, rollback/moves, waterline retirement, failure-drain gating, and warm slab/ownership-array capacity reuse. | Integrate ingress arena capture, FIFO admission, tail completion callbacks, and actual same-queue failure fences. Unit tests establish storage/ownership predicates only, not live queue ordering, runtime warm-path allocation freedom, Metal completion, or GPU lifetime safety. | `R-BACK-45.5`–`45.7`, `R-BACK-45.12` |
| Synchronous ingress & unified Encode FIFO | not started (storage prerequisite landed) | Existing V2 wire validation and `HandleArena::inspect` buffer snapshot capture exist in the current pipeline; T04 provides storage/ownership primitives, not direct ingress or scheduling. | Implement `DirectWireIngress` validation/copy/capture and transactional admission, unified `DirectEncodeQueue` ordering `ValidatedWireChunk` and `ManagedMutationTask`, and single drain fence. | `R-BACK-45.3`, `R-BACK-45.5`–`45.7` |
| Flat `DirectEncodeState` & pending clear transitions | partial (T07a state/unit tests landed) | `src/dxmt9/dxmt9_direct_encode_state.hpp` / `dxmt9_direct_encode_state.cpp`: worker-owned fixed-capacity state, in-place sparse V2 applier for all 25 section types, six constant banks with dirty ranges, reopen dirty-mask reset, aspect-qualified `PendingClearState` coalescing/flush decisions, and canonical active-pass hazard predicate. `dxmt9-direct-wire-state-spec` covers defaults, A→B→A, full-snapshot delta compatibility, all section/constant banks, malformed input rejection before mutation, reopen preservation, clear boundaries, aliases, and zero warm allocations in tested transitions. | Integrate the single-pass decoder and real Metal bindings/uploads. These are bounded value-transition tests, not full-opcode execution, live worker-affinity integration, actual load/store actions, resource/PSO bindings, sub-CB effects, GPU pixels, or promotion evidence. | `R-BACK-45.8`–`45.11`, `R-VERIF-1.6` |
| Single-pass `DirectMetalEncoder` & backend sink | partial (T07b declaration only) | `src/dxmt9/dxmt9_direct_metal_encoder.hpp` freezes pure C++20 chunk options/result, `DirectMetalBackendOps` virtual sink, worker-owned `DirectMetalEncoder`, and queue-bound factory contract for real Metal and Fake-Metal consumers. Existing Metal resource/PSO/DSS/blit/Presenter primitives exist in `src/dxmt9/`; no direct encoder implementation is claimed. | Implement full V2 decode, dirty-bitmask delta-through binding, constant dirty-range ring upload, real pending-clear fusion/flush, active-pass hazard splitting, all non-draw ops, sub-CB chaining, tail-only completion, and post-effect prefix drain. T13/T14 fake-backend/differential coverage, disabled-observer audit, GPU and wild gates remain open. | `R-BACK-45.4`, `R-BACK-45.8`–`45.13` |
| Provider registry & opt-in selector | not started | Policy class defined as `ExperimentalCandidate` (default OFF). | Register device-scoped selector in `specs/backend/render-provider/spec.md`, implement typed resolver with `SerialFinalSlotThread` fallback, add mode-matrix test, and mirror in `agents/rules/environment_variables_renderer.rules.md` only after runtime honors it (`R-BACK-42.7`). | `R-BACK-45.1`, `R-BACK-42.1`–`42.7` |
| Deterministic GPU readback oracle | not started | None. | Run full `shader_runner_dxmt9` corpus and captured-scene pixel parity comparisons against `SerialFinalSlotThread` across FFP, SM2/3, UP draws, `TriangleFan`, aspect clears, queries, MSAA, and surface ops. | `R-BACK-45.1`, `R-BACK-45.4`, `R-BACK-45.9`–`45.12`, `R-VERIF-1.7` |
| Wild correctness & end-to-end performance promotion gate | not started | None. | Run supervised wild correctness and matched observer-off ABBA throughput/CPU comparisons across 3DMark05 GT1/GT2/GT3, 3DMark06, SFIV, and S.T.A.L.K.E.R. CoP Day before considering default promotion. | `R-BACK-45.1`, `R-BACK-45.14`, `R-BACK-42.8`, `R-VERIF-1.8` |
