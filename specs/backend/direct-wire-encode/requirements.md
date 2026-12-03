---
type: "Spec Requirements"
title: "Direct Wire-to-Metal Encode Requirements"
description: "CPU-first two-stage execution contracts for encoding validated V2 command-chunk wire streams directly into Metal on the encode thread without intermediate replay or ChunkSlot SoA materialization (R-BACK-45.x)."
tags: [specs, backend, direct-wire-encode, requirements]
---

# Direct Wire-to-Metal Encode Requirements

This topic defines a CPU-first backend execution lane that collapses the
three-stage `PE -> Replay Worker (D9CDevice + ChunkSlot SoA) -> Encode Thread`
pipeline into a two-stage `PE -> Validated Wire Stream -> Encode Thread`
pipeline.

Motivating evidence:

- Matched copy/materialization ledgers show the PE/unix bridge raw copy costs
  `~0.043 ms/Present` on 3DMark05 GT2 while intermediate replay carrier copying
  expands `1.25 MB/Present` of wire input into `15.85 MB/Present` of
  re-materialized state
  (`docs/perfomance/present-pacing/present-pacing-copy-materialization-ledger.237.md`).
- S.T.A.L.K.E.R.: Call of Pripyat late-corridor runs saturate both the Replay
  worker (`~29-31 ms/frame`) and the Encode thread (`~29-31 ms/frame`) at near
  parity, so reducing only one stage fails to move end-to-end frame time
  (`docs/perfomance/present-pacing/present-pacing-current-performance.668.md`).
- Captured-input draw attribution shows `encodeDraw`'s state/binding body
  consumes `~66-67%` of draw-loop CPU while recorded Metal draw issuance takes
  `~10%`
  (`docs/perfomance/present-pacing/present-pacing-current-draw-owner.682.md`).

Compatibility scope: Windows D3D9 rendering parity, existing V2 pointer-free
chunk wire ABI (`include/dxmt9/device_c.h`), DXMT-aligned queue ownership, and
data-oriented hot-path execution.

---

## 1. Provider Classification and Scope

- **R-BACK-45.1 (Provider policy class and activation)** The direct
  wire-to-Metal encode lane must be classified as `ExperimentalCandidate` under
  `R-BACK-42.1` and must default to OFF until every applicable `R-VERIF-1.5`–`1.8`
  correctness gate and `R-BACK-42.8` end-to-end workload promotion gate passes.
  Selection must be device-creation scoped and immutable for the lifetime of the
  device. The stable fallback is the existing `SerialFinalSlotThread` replay +
  `ChunkSlot` lane; an explicit opt-out must preserve that fallback identically.

- **R-BACK-45.2 (No wire ABI break and no per-call bridge regression)** The lane
  must consume the existing canonical version-2 pointer-free command-chunk wire
  format (`D9C_COMMAND_CHUNK_WIRE_VERSION == 2`) without introducing a new
  PE/unix wire version or regressing hot-path `Set*`, `Draw*`, or ordinary
  `Clear` calls to per-call `WINE_UNIX_CALL` crossings (`R-BACK-2.7`,
  `R-BACK-2.8`, `R-BACK-2.11`).

- **R-BACK-45.3 (No intermediate Replay worker or ChunkSlot SoA materialization)**
  On the direct wire-to-Metal lane, validated chunk bytes must pass directly
  from synchronous unix ingress into a bounded FIFO queue consumed by the
  dedicated Encode thread (`R-BACK-2.1`). The lane must not spawn or hop through
  a separate Replay worker, must not replay chunk records through per-call
  `D9CDevice` setter entry points, and must not materialize `ChunkSlot` SoA
  arrays, `CanonicalDrawState` copies, `DrawUniformPayload` hashes, or
  per-chunk FrameGraph DAG nodes on the normal draw path.

- **R-BACK-45.4 (No hybrid mid-chunk fallback)** Once a device selects the
  direct wire-to-Metal lane, every valid V2 wire record opcode (`1..4`,
  `14..30` in `include/dxmt9/device_c.h`) must be handled natively by the Encode
  thread's single-pass decoder without mirroring shadow state into a parallel
  legacy `D9CDevice` replay state machine or falling back mid-chunk to the
  `ChunkSlot` pipeline.

---

## 2. Synchronous Ingress, Ordering, and Resource Lifetime

- **R-BACK-45.5 (Pre-effect synchronous ingress validation and capture)** Before
  admitting a committed wire chunk into the Encode FIFO queue, synchronous unix
  ingress on the producer thread must:
  1. validate header sizes, record bounds, section bounds, payload offsets, and
     handle-table indices without dereferencing untrusted pointers
     (`R-BACK-2.9`, `R-BACK-2.10`),
  2. copy wire bytes into unix-owned bounded storage (`R-BACK-43.9`),
  3. resolve every `D9CCommandChunkWireHandleEntry` to generation-qualified
     backend handles with retention,
  4. capture commit-time `ChunkBufferBindingSnapshot` entries and backing
     residency leases for every versioned/renamed buffer referenced by the chunk
     under `HandleArena::inspect` (`R-BACK-43.4`, `R-BACK-43.9`), and
  5. assign a strictly monotonic chunk `seqId` (and present ordinal when the
     chunk carries `D9C_COMMAND_RECORD_PRESENT`).

  Any rejection during steps 1–4 must fail cleanly before queue admission with
  zero externally visible state mutation and full local release of retained
  handles and leases.

- **R-BACK-45.6 (Unified FIFO ordering with managed buffer mutations)** When
  `DXMT9_MANAGED_MUTATION_OFFLOAD` (`R-BACK-44.x`) is active on a direct
  wire-to-Metal device, deferred Managed-buffer mutation tasks and validated
  wire chunks must share one strictly ordered FIFO execution stream on the
  Encode thread. A wire chunk submitted after a Managed unlock must observe that
  unlock's staged bytes applied to its leased backing before any draw in the
  chunk reads that backing.

- **R-BACK-45.7 (Sequence-based resource lifetime and single drain fence)**
  Every retained handle and captured backing lease owned by an admitted wire
  chunk must remain resident until `completedSeqId >= chunkSeqId` advances on
  the tail Metal command buffer's completion callback (`R-BACK-2.13`). Synchronous
  bridge calls classified as `visibility-wait` or `ordering-fence` under
  `R-BACK-43.1` (such as non-versioned buffer `Map`, `Reset`, or synchronous
  `GetRenderTargetData`) must synchronize against the single Encode FIFO drain
  fence and/or sequence waterline; the lane must not introduce a second
  independent worker drain fence.

---

## 3. Single-Pass Delta-Through State Machine and Metal Encoding

- **R-BACK-45.8 (Single worker-owned state machine with dirty bitmasks)** The
  Encode thread must own one flat, fixed-capacity `DirectEncodeState`
  (`worker-owned` under `R-BACK-43.4`, guarded by debug thread-affinity
  assertions under `R-BACK-43.5`). State-delta sections carried on `DRAW_*` and
  `APPLY_STATE` records and constant uploads carried on `SET_*_CONST_*` or
  inline constant sections must update `DirectEncodeState` in place and set
  fine-grained dirty bits (and dirty register ranges `[minReg, maxReg)` for
  shader constants) with zero system-heap allocation on the warm path
  (`R-BACK-2.3`).

- **R-BACK-45.9 (Exact encoder-boundary re-emission invariant)** At every
  emitted draw, the Metal state bound on the active `MTLRenderCommandEncoder`
  (PSO, depth-stencil state, viewport, scissor, stencil reference, blend factor,
  cull/rasterizer state, vertex streams, index buffer, textures, samplers, and
  shader constant/FFP/volatile buffers) must match the serial D3D9 effective
  state after applying all prior records in wire order. Whenever a new
  `MTLRenderCommandEncoder` opens (render-target switch, hazard split,
  mid-chunk sub-CB split, or post-blit resume), the encoder-bound dirty mask
  must be reset to full re-emission while preserving `DirectEncodeState` values
  so no stale binding or omitted rebind can occur on any draw in the pass.

- **R-BACK-45.10 (Lazy render-pass open and built-in pending Clear fusion)**
  Eligible full-surface `D9C_COMMAND_RECORD_CLEAR` records must not immediately
  open a `MTLRenderCommandEncoder`; they must record aspect-qualified clear
  intent in a `worker-owned` `PendingClearState` and fold into
  `MTLLoadActionClear` when a compatible `DRAW_*` opens the render pass
  (`R-BACK-2.5`). Any non-compatible transition (attachment change, barrier,
  `PRESENT`, `READBACK`, surface op, partial-rect/scissored clear, or end of
  chunk with unconsumed pending clear on a preserved attachment) must flush the
  pending clear before executing the transition so cleared contents are never
  lost. Partial-rect or scissored clears must bypass load-action fusion and
  execute with exact D3D9 clip/rect semantics.

- **R-BACK-45.11 (O(1) active-pass hazard detection)** Without building a
  per-chunk FrameGraph DAG, the Encode thread must maintain the active render
  pass's written attachment set (at most 4 color render targets plus 1
  depth-stencil attachment, canonicalized to owning backend texture identity so
  surface aliases resolve identically). Before issuing a draw, if any active
  sampled texture aliases an attachment written by the open render pass (RAW
  hazard) or if bound RT/DS attachments changed (`R-BACK-2.6`), the Encode
  thread must terminate the current `MTLRenderCommandEncoder` and open a new
  one (`R-BACK-1.3`, `R-BACK-2.4`). Attachment store actions must default
  conservatively to `MTLStoreActionStore` unless an explicit, proven single-pass
  relaxation rule (`R-BACK-15.7`–`15.8`) applies.

- **R-BACK-45.12 (Sub-CB chaining, Present tail, and post-effect failure drain)**
  The Encode thread must preserve `R-BACK-2.29`–`R-BACK-2.34` (per-render-pass
  mid-chunk sub-CB splitting up to the configured cap), `R-BACK-2.12` (present
  metadata and `completedSeqId` / `presentCompletedSeqId` advancement attached
  exclusively to the chunk's final command buffer), and `R-ARCH-6.8`
  (independent `seqId`, present-token, and queue-pressure progress axes). If an
  unrecoverable encoder-open or submission failure occurs after one or more
  prefix sub-CBs for a chunk have already been committed, the Encode thread must
  drain the committed prefix on the same Metal queue via a fence before
  releasing chunk leases or reporting failure, must not report inline success
  for unsubmitted work, and must enter fail-stop without retrying after effects.

---

## 4. Hot-Path Observer Discipline and Verification Gates

- **R-BACK-45.13 (Zero per-draw observer tax when disabled)** Inside the direct
  wire-to-Metal encode loop, disabled counters, signposts, and diagnostic hooks
  must comply with the Observer Boundary contract: no per-draw `os_signpost`
  entry, no per-field `perf::enabled()` polling, and no diagnostic struct
  construction on the disabled path. Any runtime enable flag must be cached once
  per chunk entry (or compiled out).

- **R-BACK-45.14 (Evidence-first promotion ladder)** Default-on promotion of
  the direct wire-to-Metal lane requires all five layers under
  `R-VERIF-1.5`–`1.8` and `R-BACK-42.8`:
  1. Bounded TLA+ safety and liveness models with expected-failure
     counterexample configs covering (a) ingress-to-encode FIFO lifecycle,
     managed-mutation ordering, resource/backing lease retirement, and
     post-effect prefix drain, and (b) dirty-bitmask + pending-clear +
     encoder-reopen state refinement against serial D3D9 semantics.
  2. Shared pure C++ transition predicates bound to native truth-table and
     fake-backend tests covering `A -> B -> A` state generations, encoder
     re-emission, pending-clear flush boundaries, and surface-alias hazards.
  3. Deterministic Metal GPU readback oracles (including `shader_runner_dxmt9`
     and captured multi-pass scenes) proving bit/pixel equivalence against the
     serial reference lane across FFP, SM2/3, UP draws, `TriangleFan`,
     aspect-qualified clears, queries, and MSAA/surface ops.
  4. Supervised wild correctness passes (3DMark05 GT1/GT2/GT3, 3DMark06, SFIV,
     and S.T.A.L.K.E.R.: Call of Pripyat) with zero GPU errors and clean visual
     review.
  5. Matched observer-off A/B end-to-end performance evidence demonstrating
     material CPU reduction and non-regressing or improved end-to-end FPS across
     representative workloads, with no regression in bridge-op budget
     (`R-BENCH-2.3`–`2.5`).
