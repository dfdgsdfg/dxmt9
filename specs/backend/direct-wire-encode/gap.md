---
type: "Spec Gap"
title: "Direct Wire-to-Metal Encode Gaps"
description: "Implementation and verification evidence gaps for the CPU-first direct wire-to-Metal encode lane (R-BACK-45.x)."
tags: [specs, backend, direct-wire-encode, gap]
---

# Direct Wire-to-Metal Encode — Gaps

Domain-owned tracker for [`requirements.md`](requirements.md) (`R-BACK-45.1`–`R-BACK-45.14`)
and [`spec.md`](spec.md). Root backend rollup: [`../gap.md`](../gap.md).

DirectWireEncode is the sole documented architecture. Single-architecture
cutover is in progress; legacy serial/FrameGraph/RenderTape/ReplayOffload
providers are retired rather than rollback choices. T03–T12 implementation
and T13 native fake-backend coverage are present. Existing tests of historical
opt-in routing do not establish completed runtime deletion or qualify Wine
performance. T17 Wine wild correctness and T18 observer-off matched performance
are next; deterministic GPU evidence remains separately required.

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

The pruned full `bash scripts/check/verify_tla.sh` suite contains **37 safety +
4 progress + 98 expected-failure configurations = 139**. The Stage 1 results
above retain their original finite bounds; deleting legacy models adds no
new GPU or performance evidence.

## Remaining qualification gates

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Runtime cutover | partial | Single-architecture specification and direct ingress/state/encode/completion implementation | Finish runtime owner deletion; no serial fallback or provider selector is part of the target architecture | `R-BACK-45.1`–`45.4` |
| Native binding | partial | Shared predicates, storage/state tests and fake-backend coverage | Preserve full opcode, failure, warm-allocation and observer-disabled coverage through cutover | `R-BACK-45.2`–`45.13`, `R-VERIF-1.6` |
| Deterministic GPU oracle | partial | Existing shader/readback and focused live routing smoke are narrower than complete parity | Complete FFP, SM2/3, UP, TriangleFan, aspect clears, query, MSAA and surface-op qualification against independent D3D9 semantics | `R-VERIF-1.7` |
| T17 Wine wild correctness | not started | No full-workload closure claimed here | Supervised 3DMark05 GT1/GT2/GT3, 3DMark06, SFIV and S.T.A.L.K.E.R. CoP correctness with clean visuals and zero GPU errors | `R-BACK-45.14`, `R-VERIF-1.8` |
| T18 performance | not started | No end-to-end performance verdict implied by cutover | Matched observer-off ABBA CPU/FPS and bridge-budget comparisons on the named workloads; record binary/config identity | `R-BACK-45.14`, `R-BENCH-2.3`–`2.5` |
