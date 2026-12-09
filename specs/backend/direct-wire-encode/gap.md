---
type: "Spec Gap"
title: "Direct Wire-to-Metal Encode Gaps"
description: "Implementation and verification evidence gaps for DirectWireEncode over Shared-Ring Flat Opcode Stream (R-BACK-45.x)."
tags: [specs, backend, direct-wire-encode, shared-ring, gap]
---

# Direct Wire-to-Metal Encode — Gaps

Domain-owned tracker for [`requirements.md`](requirements.md) (`R-BACK-45.1`–`R-BACK-45.18`)
and [`spec.md`](spec.md). Root backend rollup: [`../gap.md`](../gap.md).

DirectWireEncode over the Shared-Ring Flat Opcode Stream is the sole target
execution architecture; `D9CCommandChunkSegmentedTransportV1` remains only as a
temporary negotiated migration baseline under `D9CCommandChunkNegotiation`.
Former serial/FrameGraph/RenderTape/ReplayOffload providers are retired.

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Formal TLA+ lifecycle & ordering model (baseline) | implemented (bounded Stage 1) | `DirectWireEncodeLifecycle.tla`: TLC safety and separate weak-fair progress each pass with **5,443 distinct / 10,559 generated** states; all four targeted negative controls fail as intended; registered in `scripts/check/verify_tla.sh` / `dxmt9-verify-tla`. | Covers `SegmentedTransportV1` slab ingress baseline; does not cover shared-ring `head`/`tail`, `OP_WRAP`, or conditional doorbell wakeups. | `R-BACK-45.5`–`45.7`, `R-BACK-45.12`, `R-VERIF-1.5` |
| Formal TLA+ dirty-state, clear, & hazard refinement | implemented (bounded Stage 1) | `DirectWireStateRefinement.tla`: TLC passes **1,680 distinct / 1,680 generated** states (56 initial states); all three targeted negative controls fail; registered in `verify_tla.sh`. | Preserve model/code binding as decoder consumes shared-ring flat opcode packets and `OP_BUFFER_REBIND`. | `R-BACK-45.8`–`45.11`, `R-VERIF-1.5` |
| Formal TLA+ shared-ring transport & wake protocol (`SharedRingTransport.tla`) | not started | None yet. | Model monotonic `head`/`tail`, forward-only `OP_WRAP`, `ACTIVE`/`SLEEPING` doorbell elision (lost-wakeup freedom), stream-ordered `OP_BUFFER_REBIND` / deferred `Release`, dual reclamation, and `failStopOrLost` drain + negative controls (`R-VERIF-2.26`). | `R-BACK-45.5`–`45.7`, `R-BACK-45.15`–`45.18`, `R-VERIF-2.26` |

## Stage 1 TLC results (SegmentedTransportV1 baseline)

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

## Remaining implementation and qualification gates

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| `SharedRingV1` negotiation, Control Page, Hot Ring & WoW64 Bulk Pool | not started | `D9CCommandChunkNegotiation`, `D9CSharedQueueProgress`, and `Low4GBBackingBudget` exist as baseline primitives (`include/dxmt9/device_c.h`, `include/dxmt9/core_low4gb_backing.hpp`). | Add `SharedRingV1` transport capability negotiation, cache-line isolated 4 KiB Control Page, low-4GB 2–4 MiB power-of-two Hot Opcode Ring, bounded 8–16 MiB Bulk Transfer Pool, oversized fallback, and conditional doorbell wake (`ACTIVE`/`SLEEPING` + adaptive relax). | `R-BACK-45.1`–`45.4`, `R-BACK-45.15`–`45.17` |
| Stream-ordered lifecycle (`OP_BUFFER_REBIND`, `OP_RELEASE_OBJECT`, lock-free `GetData`) | not started | Baseline synchronous ingress capture (`device_c_direct_wire_ingress.cpp`) exists for `SegmentedTransportV1`. | Replace hot-path `resolveAndRetain` / `ChunkBufferBindingSnapshot` capture with deferred `OP_RELEASE_OBJECT`, inline `OP_BUFFER_REBIND` on `Lock(DISCARD)`, `lastReferencedTail` drains on `Texture`/`Surface` `Lock`, and lock-free `D9CSharedQueueProgress::completedSeqId` polling in `GetData()`. | `R-BACK-45.5`–`45.7` |
| Copy-once TOCTOU decoder & wrap/fuzz native suite | partial (baseline predicates exist) | `DirectWireSlabPool` + `kRecordRules` + fake-backend tests cover `SegmentedTransportV1`. | Implement single-pass copy-once ring reader (`OP_WRAP` forward-only wrap, integer-overflow checks, `failStopOrLost` terminal drain) and add concurrent TOCTOU-mutation, wraparound, and fuzz tests in `tests/native/`. | `R-BACK-45.16`, `R-BACK-45.18`, `R-VERIF-1.6` |
| Deterministic GPU oracle | partial | Existing shader/readback and focused live routing smoke cover baseline draws. | Complete FFP, SM2/3, UP, TriangleFan, aspect clears, query, MSAA, and surface-op parity against independent D3D9 semantics on the shared-ring lane. | `R-VERIF-1.7` |
| Wild correctness & boundary-isolated B1–B3 performance gate | not started | Baseline `SegmentedTransportV1` wiring exists. | Supervised 3DMark05 GT1/GT2/GT3, 3DMark06, SFIV, and S.T.A.L.K.E.R. CoP correctness plus matched observer-off ABBA FPS and boundary-isolated B1/B2/B3 (`docs/research/boundary-benchmarks.md`) proof before making `SharedRingV1` default. | `R-BACK-45.14`, `R-BENCH-2.3`–`2.5`, `R-VERIF-1.8` |
