---
type: "Spec Requirements"
title: "Direct Wire-to-Metal Encode Requirements"
description: "DirectWireEncode over Shared-Ring Flat Opcode Stream requirements covering stream-ordered lifecycle, low-4GB memory layout, forward-only OP_WRAP framing, conditional doorbell wake, and copy-once TOCTOU defense (R-BACK-45.x)."
tags: [specs, backend, direct-wire-encode, shared-ring, requirements]
---

# Direct Wire-to-Metal Encode Requirements

DirectWireEncode over a **Shared-Ring Flat Opcode Stream** is the sole target
backend execution architecture: PE delta compression writes flat POD opcodes
directly into a shared-memory ring buffer with conditional doorbell wakes, and
the unix Encode thread performs copy-once TOCTOU validation and single-pass
Metal encoding. `D9CCommandChunkSegmentedTransportV1` (`include/dxmt9/device_c.h`)
remains only as a temporary negotiated migration baseline under
`D9CCommandChunkNegotiation` until differential and matched performance gates
pass. Former Replay-worker, `ChunkSlot` SoA, `DrawRunSubmission`, FrameGraph,
and RenderTape providers are retired.

Design rationale and cross-system prior art (VMware SVGA3D, Mesa Venus, Android
gfxstream ASG, Chromium GPU Command Buffer) are documented in
[`docs/research/shared-ring-flat-opcode-stream.md`](../../../docs/research/shared-ring-flat-opcode-stream.md).

Compatibility scope: Windows D3D9 rendering parity (including 32-bit WoW64
address limits), pointer-free POD wire ABI (`include/dxmt9/device_c.h`),
DXMT-aligned queue ownership, and data-oriented hot-path execution.

---

## 1. Provider Classification and Scope

- **R-BACK-45.1 (Single execution architecture)** Every device must execute via
  DirectWireEncode; no serial, Replay-worker, `ChunkSlot` SoA, FrameGraph, or
  RenderTape provider may be selected as fallback. Transitional negotiation via
  `D9CCommandChunkNegotiation` may select only between the shared-ring
  transport and the legacy `SegmentedTransportV1` baseline during cutover, and
  must not waive `R-VERIF-1.5`–`1.8` or qualification gates.

- **R-BACK-45.2 (Zero per-call bridge regression and pointer-free ABI)** The
  shared-ring lane replaces per-chunk `SegmentedTransportV1` copies and per-chunk
  `wine_unix_call` crossings behind `D9CCommandChunkNegotiation` transport
  selection. Every ring packet and bulk-transfer descriptor must remain
  little-endian, versioned, bounds-checked, pointer-free POD (`R-BACK-2.7`,
  `R-BACK-2.8`, `R-BACK-2.11`). Hot-path `Set*`, `Draw*`, and ordinary `Clear`
  calls must never regress to per-call `wine_unix_call` crossings.

- **R-BACK-45.3 (No intermediate Replay worker, ChunkSlot SoA, or slab copy)**
  On the shared-ring DirectWireEncode lane, flat opcode packets written by PE
  flow directly through the bounded shared-memory ring into the dedicated
  Encode thread (`R-BACK-2.1`). The lane must not hop through a Replay worker,
  materialize `ChunkSlot` SoA arrays or `CanonicalDrawState` copies, or perform
  an intermediate `DirectWireSlabPool` whole-chunk memcpy.

- **R-BACK-45.4 (Complete single-pass native opcode coverage)** Once a device
  selects DirectWireEncode, every valid D3D9 record opcode (`include/dxmt9/device_c.h`)
  together with shared-ring lifecycle and control opcodes (`OP_WRAP`,
  `OP_BUFFER_REBIND`, `OP_RELEASE_OBJECT`, and bulk-pool descriptors) must
  execute natively inside the Encode thread's single-pass decoder without
  mirroring a parallel legacy `D9CDevice` replay state machine or falling back
  mid-stream.

---

## 2. Stream-Ordered Lifecycle and Dual Reclamation

- **R-BACK-45.5 (Stream-ordered lifecycle without hot-path sync hooks)** The
  shared-ring hot draw path must eliminate synchronous game-thread handle
  retention locks, per-chunk `ChunkBufferBindingSnapshot` capture,
  `everAdmittedToDirectWire` updates, and `QueryIssueBatch` ingress hooks:
  1. **Deferred `Release()`:** Releasing a resource or shader object on PE must
     not synchronously erase its `WireObjectRegistry` entry or free its backing
     while earlier ring commands may still reference it. PE records the current
     `publishedTail` (or emits `OP_RELEASE_OBJECT`), and unix retires the object
     only after the Encode consumer advances `head >= publishedTail` and GPU
     `completedSeqId` passes the object's `lastUsedSeqId`.
  2. **Inline `Lock(DISCARD)` rebinding:** When a dynamic buffer `Lock(DISCARD)`
     rotates to a new backing, PE emits an inline `OP_BUFFER_REBIND` packet
     (`objectId`, `generation`, `backingId`, `offset`, `size`) into the ring.
     In strict FIFO ring order, draws before `OP_BUFFER_REBIND` read the prior
     backing and draws after it read the new backing without game-thread
     snapshot capture.
  3. **Targeted `Texture`/`Surface` `Lock` drain:** `Texture`/`Surface` `Lock`
     must drain the unix consumer only through the last ring `tail` that
     referenced that resource (skipping drains when unreferenced since the last
     completed sync).
  4. **Lock-free `Query->GetData()`:** PE stamps each `QUERY_ISSUE` packet with
     a monotonic `querySeqId` and `ringTail`; `GetData()` polls
     `D9CSharedQueueProgress::completedSeqId` in shared memory without a
     `wine_unix_call` unless `D3DGETDATA_FLUSH` is requested and the Encode
     consumer has not yet passed `ringTail` or requires a wake.

- **R-BACK-45.6 (Unified FIFO stream ordering)** Draws, state deltas,
  `OP_BUFFER_REBIND`, `OP_RELEASE_OBJECT`, deferred Managed-buffer mutations,
  clears, surface operations, queries, and presents must follow one strictly
  ordered stream on the Encode thread so subsequent draws observe every prior
  mutation and backing rotation.

- **R-BACK-45.7 (Dual reclamation and single drain fence)** Reclamation must
  separate control-stream storage from GPU-referenced lifetimes:
  1. **Hot Opcode Ring reclamation:** Ring byte space (`head`) reclaims
     immediately after the Encode thread copies and decodes a packet into
     Metal commands (`DirectMetalEncoder`), without waiting for GPU completion.
  2. **GPU waterline reclamation:** Bulk Transfer Pool slots, deferred
     `OP_RELEASE_OBJECT` resources, and versioned buffer backings remain
     resident until `completedSeqId >= lastUsedSeqId` advances on the tail
     Metal command buffer's completion callback (`R-BACK-2.13`).
  3. **Single drain fence:** Synchronous ordering fences (`Reset`, non-versioned
     `Map`, `GetRenderTargetData`) synchronize against the single Encode ring/FIFO
     drain fence and sequence waterline; no second independent worker drain
     fence may be introduced.

---

## 3. Single-Pass Delta-Through State Machine and Metal Encoding

- **R-BACK-45.8 (Single worker-owned state machine with dirty bitmasks)** The
  Encode thread must own one flat, fixed-capacity `DirectEncodeState`
  (`src/dxmt9/dxmt9_direct_encode_state.hpp`, guarded by debug thread-affinity
  assertions). State-delta payloads, `OP_BUFFER_REBIND` backing updates, and
  constant uploads must update `DirectEncodeState` in place and set fine-grained
  dirty bits (and dirty register ranges `[minReg, maxReg)` for shader constants)
  with zero system-heap allocation on the warm path (`R-BACK-2.3`).

- **R-BACK-45.9 (Exact encoder-boundary re-emission invariant)** At every
  emitted draw, the Metal state bound on the active `MTLRenderCommandEncoder`
  (PSO, depth-stencil state, viewport, scissor, stencil reference, blend factor,
  cull/rasterizer state, vertex streams, index buffer, textures, samplers, and
  shader constant/FFP/volatile buffers) must match the serial D3D9 effective
  state after applying all prior records in wire order. Whenever a new
  `MTLRenderCommandEncoder` opens (render-target switch, hazard split,
  mid-batch sub-CB split, or post-blit resume), the encoder-bound dirty mask
  must be reset to full re-emission while preserving `DirectEncodeState` values
  so no stale binding or omitted rebind can occur on any draw in the pass.

- **R-BACK-45.10 (Lazy render-pass open and built-in pending Clear fusion)**
  Eligible full-surface `D9C_COMMAND_RECORD_CLEAR` records must not immediately
  open a `MTLRenderCommandEncoder`; they must record aspect-qualified clear
  intent in a `worker-owned` `PendingClearState` and fold into
  `MTLLoadActionClear` when a compatible `DRAW_*` opens the render pass
  (`R-BACK-2.5`). Any non-compatible transition (attachment change, barrier,
  `PRESENT`, `READBACK`, surface op, partial-rect/scissored clear, or batch-end
  flush boundary with unconsumed pending clear on a preserved attachment) must
  flush the pending clear before executing the transition so cleared contents
  are never lost. Partial-rect or scissored clears must bypass load-action
  fusion and execute with exact D3D9 clip/rect semantics.

- **R-BACK-45.11 (O(1) active-pass hazard detection)** Without building a
  per-batch FrameGraph DAG, the Encode thread must maintain the active render
  pass's written attachment set (at most 4 color render targets plus 1
  depth-stencil attachment, canonicalized to owning backend texture identity so
  surface aliases resolve identically). Before issuing a draw, if any active
  sampled texture aliases an attachment written by the open render pass (RAW
  hazard) or if bound RT/DS attachments changed (`R-BACK-2.6`), the Encode
  thread must terminate the current `MTLRenderCommandEncoder` and open a new
  one (`R-BACK-1.3`, `R-BACK-2.4`). Attachment store actions must default
  conservatively to `MTLStoreActionStore` unless an explicit, proven single-pass
  relaxation rule applies.

- **R-BACK-45.12 (Sub-CB chaining, Present tail, and fail-stop prefix drain)**
  The Encode thread must preserve `R-BACK-2.29`–`R-BACK-2.34` (per-render-pass
  mid-batch sub-CB splitting up to the configured cap), `R-BACK-2.12` (present
  metadata and `completedSeqId` / `presentCompletedSeqId` advancement attached
  exclusively to the final command buffer of the chain), and `R-ARCH-6.8`
  (independent `head`, `completedSeqId`, and `presentCompletedSeqId` progress
  axes). If an unrecoverable encoder-open, submission, or packet-validation
  failure occurs after one or more prefix sub-CBs have already been committed,
  the Encode thread must drain the committed prefix on the same Metal queue via
  a fence before releasing leases, must not report inline success for
  unsubmitted work, and must call `DirectEncodeQueue::enterFailStop()` while
  publishing `D9CSharedQueueProgress::failStopOrLost = 1`.

---

## 4. Shared-Ring Transport, Memory Layout, Doorbell, and TOCTOU Contracts

- **R-BACK-45.15 (Shared-ring memory layout and WoW64 low-4GB budget)** The
  shared-ring transport must partition PE↔unix shared memory into bounded,
  WoW64-safe regions (all PE-mapped regions below 4 GiB under
  `Low4GBBackingBudget` in `include/dxmt9/core_low4gb_backing.hpp`):
  1. **Control Page (4 KiB):** Cache-line isolated shared state — producer cache
     line for PE-written `tail` and producer epoch; separate consumer cache line
     for unix-written `head`, `consumerState`, and `D9CSharedQueueProgress`.
  2. **Hot Opcode Ring (2–4 MiB, power-of-two):** Allocated once at device
     creation in low-4GB memory; carries state deltas, draw packets, small
     inline constants, and stream-ordered lifecycle opcodes.
  3. **Bulk Transfer Pool (8–16 MiB bounded):** Allocated in low-4GB memory for
     `Draw*UP` geometry, large constant blocks, and dynamic staging payloads
     referenced out-of-band by `(poolSlot, generation, offset, size)` and
     reclaimed by GPU `completedSeqId` waterline.
  4. **Oversized Synchronous Fallback:** Payloads exceeding the single-slot bulk
     pool maximum must fall back to synchronous `wine_unix_call` transfer so
     32-bit WoW64 virtual address space is never exhausted.

- **R-BACK-45.16 (Flat opcode framing, monotonic cursors, and forward-only `OP_WRAP`)**
  PE state-shadow and dirty-delta filtering (`src/d3d9/d3d9_pe_state_shadow.hpp`,
  `src/d3d9/d3d9_pe_const_shadow.hpp`) remain the upstream producer front end.
  When writing to the Hot Opcode Ring:
  1. Every packet must begin with an 8-byte aligned POD `RingPacketHeader`
     (`uint16_t opcode`, `uint16_t flags`, `uint32_t byteSize`) followed
     immediately by inline POD payload.
  2. `head` and `tail` must be 64-bit monotonic byte counters masked by
     `(ringSize - 1)` only when computing ring byte offsets, eliminating ABA and
     simplifying occupancy (`tail - head`).
  3. If remaining trailing space `ringSize - offset < packetBytes`, PE must emit
     a forward-only `OP_WRAP` sentinel and write the complete packet
     contiguously at offset `0`. Split-packet wraparound and backward or
     arbitrary jump opcodes are forbidden.

- **R-BACK-45.17 (Conditional doorbell and lost-wakeup-free wake protocol)**
  1. While `head < tail`, the unix Encode consumer must drain packets without
     blocking. When `head == tail`, it may spin/relax for a bounded tunable
     window (default 50–200 µs), then publish `consumerState = SLEEPING` with
     `seq_cst` ordering, re-read `tail`, and sleep on a condvar/ulock only if
     `head == tail` still holds.
  2. After writing a packet, PE must publish `tail` (`memory_order_release`
     followed by `atomic_thread_fence(seq_cst)`), load `consumerState`, and
     invoke the `wine_unix_call` doorbell only when `consumerState == SLEEPING`
     or at hard synchronization boundaries (`Present` frame-latency cap,
     ring-full back-pressure, `Lock` readback, `Reset`, or device teardown).

- **R-BACK-45.18 (Copy-once TOCTOU validation and fail-stop)** Because shared
  ring memory remains writable in the PE address domain while the unix consumer
  reads it:
  1. The unix consumer must copy each `RingPacketHeader` and its variable
     payload **once** from the shared ring into consumer-private stack or
     scratch storage before validating alignment, integer-overflow safety,
     `tail - head` and `ringSize - offset` bounds, and `kRecordRules` schema
     constraints, and before encoding Metal commands.
  2. Validation and Metal encoding must never re-read shared ring bytes after the
     single copy.
  3. Any malformed header, arithmetic overflow, invalid `OP_WRAP`, or
     out-of-bounds payload must reject execution, transition to
     `DirectEncodeQueue::enterFailStop()`, publish
     `D9CSharedQueueProgress::failStopOrLost = 1`, and wake all blocked waiters
     without executing invalid Metal commands.

---

## 5. Hot-Path Observer Discipline and Verification Gates

- **R-BACK-45.13 (Zero per-draw observer tax when disabled)** Inside the direct
  wire-to-Metal encode loop, disabled counters, signposts, and diagnostic hooks
  must comply with the Observer Boundary contract: no per-draw `os_signpost`
  entry, no per-field `perf::enabled()` polling, and no diagnostic struct
  construction on the disabled path. Any runtime enable flag must be cached once
  per batch/ring-drain entry (or compiled out).

- **R-BACK-45.14 (Evidence-first promotion ladder)** Qualification of
  DirectWireEncode over the Shared-Ring Flat Opcode Stream requires all five
  layers under `R-VERIF-1.5`–`1.8`:
  1. Bounded TLA+ safety and liveness models with expected-failure
     counterexample configs covering `SharedRingTransport.tla` (`R-VERIF-2.26`:
     monotonic `head`/`tail`, `OP_WRAP`, conditional doorbell lost-wakeup
     freedom, back-pressure, stream-ordered `OP_BUFFER_REBIND` / deferred
     `Release`, dual reclamation, and fail-stop drain) alongside
     `DirectWireEncodeLifecycle.tla` and `DirectWireStateRefinement.tla`.
  2. Shared pure C++ transition predicates bound to native truth-table,
     fake-backend, wraparound, and concurrent TOCTOU-mutation / fuzz tests
     covering `A -> B -> A` state generations, encoder re-emission, pending-clear
     flush boundaries, surface-alias hazards, and malformed ring headers.
  3. Deterministic Metal GPU readback oracles (including `shader_runner_dxmt9`
     and captured multi-pass scenes) proving bit/pixel equivalence against the
     independent serial D3D9 semantic oracle across FFP, SM2/3, UP draws,
     `TriangleFan`, aspect-qualified clears, queries, and MSAA/surface ops.
  4. Supervised wild correctness passes (3DMark05 GT1/GT2/GT3, 3DMark06, SFIV,
     and S.T.A.L.K.E.R.: Call of Pripyat) with zero GPU errors and clean visual
     review.
  5. Matched observer-off A/B end-to-end and boundary-isolated B1/B2/B3
     performance evidence (`docs/research/boundary-benchmarks.md`) proving
     material CPU reduction and non-regressing or improved FPS without bridge-op
     regression (`R-BENCH-2.3`–`2.5`).
