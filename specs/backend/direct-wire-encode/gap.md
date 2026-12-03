---
type: "Spec Gap"
title: "Direct Wire-to-Metal Encode Gaps"
description: "Implementation and verification evidence gaps for the CPU-first direct wire-to-Metal encode lane (R-BACK-45.x)."
tags: [specs, backend, direct-wire-encode, gap]
---

# Direct Wire-to-Metal Encode — Gaps

Domain-owned tracker for [`requirements.md`](requirements.md) (`R-BACK-45.1`–`R-BACK-45.14`)
and [`spec.md`](spec.md). Root backend rollup: [`../gap.md`](../gap.md).

This lane is currently **specified only** (`ExperimentalCandidate`, default OFF,
no runtime selector added to `agents/rules/environment_variables*.rules.md` per
`R-BACK-42.7`).

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Formal TLA+ lifecycle & ordering model | not started | Specification and failure invariants documented in `spec.md`. | Author `DirectWireEncodeLifecycle.tla` plus `premature-slab-reuse`, `mutation-reorder`, `post-effect-skip-drain`, and `stale-snapshot` counterexample configs; wire into `scripts/check/verify_tla.sh` and `dxmt9-verify-tla`. | `R-BACK-45.5`–`45.7`, `R-BACK-45.12`, `R-VERIF-1.5` |
| Formal TLA+ dirty-state, clear, & hazard refinement | not started | Abstract state machine and pending-clear eligibility rules documented in `spec.md`. | Author `DirectWireStateRefinement.tla` plus `missing-reopen-dirty`, `lost-pending-clear`, and `missed-raw-hazard` counterexample configs; verify `A -> B -> A` state and aspect-clear refinement. | `R-BACK-45.8`–`45.11`, `R-VERIF-1.5` |
| Shared pure predicates & native unit/fake-backend suite | not started | None. | Implement `dxmt9_direct_wire_predicates.hpp` and `dxmt9-direct-wire-encode-spec` covering truth tables, all 20 V2 opcodes, zero `ChunkSlot`/Replay activity, warm-path zero heap allocation, and disabled-observer audit. | `R-BACK-45.2`–`45.4`, `R-BACK-45.8`–`45.13`, `R-VERIF-1.6` |
| Synchronous ingress & unified Encode FIFO | not started | Existing V2 wire validation and `HandleArena::inspect` buffer snapshot capture exist in the current pipeline. | Implement `DirectWireIngress`, recycled wire byte slabs, unified `DirectEncodeQueue` ordering `ValidatedWireChunk` and `ManagedMutationTask`, and single drain fence. | `R-BACK-45.3`, `R-BACK-45.5`–`45.7` |
| Single-pass `DirectMetalEncoder` & `DirectEncodeState` | not started | Existing Metal resource/PSO/DSS/blit/Presenter primitives exist in `src/dxmt9/`. | Implement `DirectEncodeState`, dirty-bitmask delta-through binding, constant dirty-range ring upload, built-in `PendingClearState` fusion, O(1) active-pass hazard check, sub-CB chaining, and post-effect prefix drain. | `R-BACK-45.4`, `R-BACK-45.8`–`45.13` |
| Provider registry & opt-in selector | not started | Policy class defined as `ExperimentalCandidate` (default OFF). | Register device-scoped selector in `specs/backend/render-provider/spec.md`, implement typed resolver with `SerialFinalSlotThread` fallback, add mode-matrix test, and mirror in `agents/rules/environment_variables_renderer.rules.md` only after runtime honors it (`R-BACK-42.7`). | `R-BACK-45.1`, `R-BACK-42.1`–`42.7` |
| Deterministic GPU readback oracle | not started | None. | Run full `shader_runner_dxmt9` corpus and captured-scene pixel parity comparisons against `SerialFinalSlotThread` across FFP, SM2/3, UP draws, `TriangleFan`, aspect clears, queries, MSAA, and surface ops. | `R-BACK-45.1`, `R-BACK-45.4`, `R-BACK-45.9`–`45.12`, `R-VERIF-1.7` |
| Wild correctness & end-to-end performance promotion gate | not started | None. | Run supervised wild correctness and matched observer-off ABBA throughput/CPU comparisons across 3DMark05 GT1/GT2/GT3, 3DMark06, SFIV, and S.T.A.L.K.E.R. CoP Day before considering default promotion. | `R-BACK-45.1`, `R-BACK-45.14`, `R-BACK-42.8`, `R-VERIF-1.8` |
