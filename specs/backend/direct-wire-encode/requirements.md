---
type: "Spec Requirements"
title: "Direct Wire-to-Metal Encode Requirements"
description: "DirectWireEncode over Shared-Ring Flat Opcode Stream requirements covering stream-ordered lifecycle, low-4GB memory layout, forward-only OP_WRAP framing, conditional doorbell wake, and copy-once TOCTOU defense (R-BACK-45.x)."
tags: [specs, backend, direct-wire-encode, shared-ring, requirements]
---

# Direct Wire-to-Metal Encode Requirements

DirectWireEncode over a **Shared-Ring Flat Opcode Stream** on Metal 4 is the
sole backend execution architecture: PE delta compression writes flat POD
opcodes directly into a shared-memory ring buffer with conditional doorbell
wakes, and the unix Encode thread performs copy-once TOCTOU validation and
single-pass Metal 4 encoding.

Design rationale and cross-system prior art (VMware SVGA3D, Mesa Venus, Android
gfxstream ASG, Chromium GPU Command Buffer) are documented in
[`docs/research/shared-ring-flat-opcode-stream.md`](../../../docs/research/shared-ring-flat-opcode-stream.md).

Compatibility scope: Windows D3D9 rendering parity (including 32-bit WoW64
address limits), pointer-free POD wire ABI (`include/dxmt9/device_c.h`),
DXMT-aligned queue ownership, and data-oriented hot-path execution.

---

## 1. Provider Classification and Scope

- **R-BACK-45.1 (Single execution architecture)** Every device must execute via
  Metal 4 DirectWireEncode over the persistent shared ring; no alternative
  backend execution provider may be selected as fallback.

- **R-BACK-45.2 (Zero per-call bridge regression and pointer-free ABI)** The
  shared-ring lane keeps every ring packet and bulk-transfer descriptor
  little-endian, versioned, bounds-checked, pointer-free POD (`R-BACK-2.7`,
  `R-BACK-2.8`, `R-BACK-2.11`). Hot-path `Set*`, `Draw*`, and ordinary `Clear`
  calls must never regress to per-call `wine_unix_call` crossings.

- **R-BACK-45.3 (Direct single-pass shared-ring execution)**
  On the DirectWireEncode lane, flat POD command records written by PE flow
  directly through the persistent shared-memory rings (`SharedCommandRing`,
  `SharedUploadRing`, `SharedConstRing` and `SharedQueryTable`) into the Encode thread
  (`R-BACK-2.1`) without intermediate replay workers, staging SoA copies, or
  whole-chunk slab copies.

- **R-BACK-45.4 (Complete single-pass native opcode coverage)** Once a device
  selects DirectWireEncode, every valid D3D9 record opcode (`include/dxmt9/device_c.h`)
  together with shared-ring lifecycle and control opcodes (`OP_WRAP`,
  `OP_BUFFER_REBIND`, `OP_RELEASE_OBJECT`, and `SharedUploadRing` slice
  descriptors) must execute natively inside the Encode thread's single-pass
  decoder without falling back mid-stream.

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
  1. **Hot command ring reclamation (`SharedCommandRing`):** Command slot / byte
     space (`consumerSeq` / `head`) reclaims immediately after the Encode
     thread copies and decodes a packet into Metal 4 commands
     (`DirectMetalEncoder`), without waiting for GPU completion.
  2. **GPU waterline reclamation:** GPU-read `SharedUploadRing` slices,
     `SharedConstRing` banks and UP snapshots, dynamic
     rename slabs, deferred `OP_RELEASE_OBJECT` resources, `MTL4CommandAllocator`
     slots, and deferred `MTLResidencySet` removals remain live until
     `completedSeqId >= lastUsedSeqId` advances on the tail Metal 4 command
     buffer's completion callback (`R-BACK-2.13`, `R-BACK-48.8`).
  3. **Single drain fence:** Synchronous ordering fences (`Reset`, non-versioned
     `Map`, `GetRenderTargetData`) synchronize against the single Encode ring/FIFO
     drain fence and sequence waterline; no second independent worker drain
     fence may be introduced.

---

## 3. Single-Pass Delta-Through State Machine and Metal Encoding

- **R-BACK-45.8 (Single worker-owned state machine with dirty bitmasks)** The
  Encode thread must own one flat, fixed-capacity `DirectEncodeState`
  (`src/dxmt9/metal/dxmt9_direct_encode_state.hpp`, guarded by debug
  thread-affinity assertions). State-delta payloads, `OP_BUFFER_REBIND` backing
  updates, and constant uploads must update `DirectEncodeState` in place and
  set fine-grained dirty bits (and dirty register ranges `[minReg, maxReg)` for
  shader constants) with zero system-heap allocation on the warm path
  (`R-BACK-2.3`).

- **R-BACK-45.9 (Exact encoder-boundary re-emission invariant)** At every
  emitted draw, the Metal 4 state bound on the active `MTL4RenderCommandEncoder`
  and `MTL4ArgumentTable` (PSO, depth-stencil state, viewport, scissor, stencil
  reference, blend factor, cull/rasterizer state, vertex streams, index buffer,
  textures, samplers, and shader constant/FFP/volatile buffers) must match the
  serial D3D9 effective state after applying all prior records in wire order.
  Whenever a new `MTL4RenderCommandEncoder` opens (render-target switch, hazard
  split, mid-batch sub-CB split, or post-blit resume), the encoder-bound dirty
  mask must be reset to full re-emission while preserving `DirectEncodeState`
  values so no stale binding or omitted rebind can occur on any draw in the
  pass.

- **R-BACK-45.10 (Lazy render-pass open and built-in pending Clear fusion)**
  Eligible full-surface `D9C_COMMAND_RECORD_CLEAR` records must not immediately
  open a `MTL4RenderCommandEncoder`; they must record aspect-qualified clear
  intent in a worker-owned `PendingClearState` and fold into `MTLLoadActionClear`
  when a compatible `DRAW_*` opens the render pass (`R-BACK-2.5`). Any
  non-compatible transition (attachment change, barrier, `PRESENT`, `READBACK`,
  surface op, partial-rect/scissored clear, or batch-end flush boundary with
  unconsumed pending clear on a preserved attachment) must flush the pending
  clear before executing the transition so cleared contents are never lost.
  Partial-rect or scissored clears must bypass load-action fusion and execute
  with exact D3D9 clip/rect semantics.

- **R-BACK-45.11 (O(1) active-pass hazard detection)** The Encode thread must
  maintain the active render pass's written attachment set (at most 4 color
  render targets plus 1 depth-stencil attachment, canonicalized to owning
  backend texture identity so surface aliases resolve identically). Before
  issuing a draw, if any active sampled texture aliases an attachment written
  by the open render pass (RAW hazard) or if bound RT/DS attachments changed
  (`R-BACK-2.6`), the Encode thread must terminate the current
  `MTL4RenderCommandEncoder` and open a new one (`R-BACK-1.3`, `R-BACK-2.4`).
  Attachment store actions must default conservatively to `MTLStoreActionStore`
  (`R-BACK-46.3`) unless an explicit, proven `TBDR` relaxation rule applies
  (`R-BACK-46.5`–`46.8`).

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

- **R-BACK-45.15 (Shared memory layout and WoW64 low-4GB budget)**
  PE↔unix hot-path communication must partition shared memory into bounded,
  WoW64-safe low-4GB regions (`Low4GBBackingBudget` in
  `include/dxmt9/core_low4gb_backing.hpp`, aligned to `max(4 KiB, vm_page_size)`
  under `R-ARCH-8.6`) with 128-byte Apple Silicon cache-line isolation between
  producer, consumer, and GPU-completion atomics:
  1. **Control Progress Region (`D9CSharedQueueProgress`):** Exposes
     `completedSeqId`, `encodedOrdinal`, `lastAdmittedOrdinal`, `deviceEpoch`,
     `failStopOrLost`, and shared-region descriptors (`sharedFlags` advertising
     `QUERY_TABLE`, `UPLOAD_RING`, `COMMAND_RING` and `CONST_RING`).
  2. **`SharedCommandRing` (`D9CSharedCommandRingHeader` + `D9CSharedCommandSlotMeta`):**
     Lock-free SPSC command ring (`D9C_SHARED_COMMAND_RING_SLOTS`, 128B
     cache-line split across immutable header, producer `producerSeq` /
     `producerPresentOrdinal`, consumer `consumerSleeping` / `consumerSeq`, and
     GPU completion `completedPresentOrdinal` / `completedProducerSeq`).
     Carries flat POD command payloads and handle tables; slots reclaim
     immediately on copy-once decode (`consumerSeq`).
  3. **`SharedUploadRing` (`D9CSharedUploadRingHeader`):** Dynamic/managed
     updates and texture subresources. A staged CPU copy may retire after
     consumption in FIFO order. Direct GPU reads must defer reclamation
     through the completion tracker. Oversized transfers retain bounded
     fallback.
  4. **`SharedQueryTable` (`D9CSharedQuerySlot`):** Fixed-slot shared table
     (`activeToken`, `readyGen`, `endSeqId`, `resultValue`, `epoch`, `failed`)
     enabling lock-free PE `Query->GetData()` polling against `completedSeqId`
     and `readyGen` without `wine_unix_call` crossings.
  5. **`SharedConstRing` (`D9CSharedConstRingHeader`):** GPU-visible float
     banks and admitted UP snapshots share one monotonic allocator. Each
     allocation must start on a 256-byte boundary and fit contiguously.
     Reclaim only through the completed GPU cursor, respecting live banks.
     Command-slot consumption alone must never release these bytes.

- **R-BACK-45.16 (SPSC entry serialization, monotonic cursors, and ARM64-safe memory ordering)**
  PE state-shadow and dirty-delta filtering
  (`src/d3d9/pe/d3d9_pe_state_shadow.hpp`,
  `src/d3d9/pe/d3d9_pe_const_shadow.hpp`) remain the upstream producer front
  end. Across all shared regions:
  1. **Strict SPSC discipline:** The shared rings are lock-free SPSC channels
     between one PE producer and one unix Encode consumer. When an application
     enables `D3DCREATE_MULTITHREADED`, PE must serialize concurrent caller
     threads at the COM entry boundary before writing to any shared ring.
  2. **Monotonic cursors & framing:** All cursors (`producerSeq`, `consumerSeq`,
     `completedSeqId`, `readyGen`, and byte-stream `head`/`tail`) must be
     monotonic 64-bit counters (or bounded offset cursors with explicit
     wrap/spill bounds on `SharedUploadRing`) with 8-byte aligned POD packets
     and forward-only wrap; split-packet wraparound and arbitrary jumps are
     forbidden.
  3. **Weak-memory-order safety (ARM64EC portable):** Every producer payload
     write must happen-before cursor publication via `memory_order_release`,
     every consumer read must synchronize via `memory_order_acquire`, and
     doorbell sleep/wake transitions must use `seq_cst` store-load barriers.
     Code must never rely on x86_64 TSO implicit ordering.

- **R-BACK-45.17 (Conditional doorbell and lost-wakeup-free wake protocol)**
  1. While unread commands exist (`consumerSeq < producerSeq`), the unix Encode
     consumer drains without blocking. When empty, it spins/relaxes for a
     bounded tunable window, publishes `consumerSleeping = 1` with `seq_cst`
     ordering, re-reads `producerSeq`, and blocks on a condvar/ulock only if
     the ring is still empty.
  2. After publishing a slot (`producerSeq.store(..., release)` +
     `atomic_thread_fence(seq_cst)`), PE loads `consumerSleeping` and invokes
     the `wine_unix_call` doorbell only when `consumerSleeping != 0` or at hard
     synchronization boundaries (`Present` frame-latency cap, ring-full
     back-pressure, synchronous readback, `Reset`, or device teardown).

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

- **R-BACK-45.19 (Ordered indexed reuse)** Only consecutive ordinary indexed
  triangle lists in a single ordered chunk with the mid-chunk policy off may
  reuse a valid native stage-in and index binding. The current draw must have
  no sections, handles or negative base. Require a clean consumed state and
  an open, hazard-free pass with no clear, query scope or pending overrides.
  Check the current index range and use the current start and base. A decline
  takes the full path. An encoding failure terminates the chunk. For an
  indexed triangle fan, read from the captured logical CPU range. The
  physical Metal subrange offset must be applied exactly once.

- **R-BACK-45.20 (Shared UP snapshots)** V2 section 27 must contain a single
  16-byte `D9CCommandChunkWireUmaUp` with a logical cursor and exact vertex
  and index byte counts, exclusively on UP draws without inline geometry.
  Validate the draw dimensions and overflow, align the index region to 16
  bytes and the allocation to 256 bytes, and check the published, unretired
  interval against the actual arena before binding. Reject invalid ranges.
  Exclude passes with shared UP from reordering. A successful use must
  participate in GPU retirement even if the draw reads no float banks.

---

## 5. Hot-Path Observer Discipline and Verification Gates

- **R-BACK-45.13 (Zero per-draw observer tax when disabled)** Inside the direct
  wire-to-Metal encode loop, disabled counters, signposts, and diagnostic hooks
  must comply with the Observer Boundary contract: no per-draw `os_signpost`
  entry, no per-field `perf::enabled()` polling, and no diagnostic struct
  construction on the disabled path. Any runtime enable flag must be cached once
  per batch/ring-drain entry (or compiled out). When enabled, accumulate draw
  totals locally and publish them at the encode boundary, including failure,
  and before taking a Present snapshot.

- **R-BACK-45.14 (Evidence-first promotion ladder)** Qualification of
  DirectWireEncode over the Shared-Ring Flat Opcode Stream requires all five
  layers under `R-VERIF-1.5`–`1.8`:
  1. Bounded TLA+ safety and liveness models with expected-failure
     counterexample configs covering `SharedCommandRing.tla`,
     `SharedCommandRingDoorbell.tla`, `SharedUploadRing.tla`,
     `SharedQueryTable.tla`, `DirectRingPayloadAndUploadCommit.tla`,
     `ChunkSharedHandlesAndRingCacheLine.tla`, `DirectWireEncodeLifecycle.tla`,
     `DirectWireStateRefinement.tla` and `CommandStreamRefinement.tla` (`R-VERIF-2.26`).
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

---

## Formal Verification Contracts (Domain-Owned)

Relocated from `specs/verification/` (`§4`, `§7`, `formal-proofs/ §11`) per
`R-VERIF-41.1` (legacy `R-VERIF-*` IDs preserved unchanged; all new formal
obligations carry the independent `F-BACK-*` prefix).

### Indexed Draw Bounds, `BaseVertexIndex`, `StageIn` vs `RawBufferPull` & Stream Frequency (`F-BACK-2`, `DrawIndexedBoundsSemantics`)

Traceability: `R-BACK-45.19`–`45.20`,
`formal/lean/Dxmt9Semantics/DrawIndexedBoundsSemantics.lean`,
`src/dxmt9/metal_base/generated/dxmt9_state_tables.generated.hpp`,
`src/dxmt9/metal/dxmt9_direct_wire_predicates.hpp`,
`src/dxmt9/metal/dxmt9_direct_metal_draw.mm`.

- **F-BACK-2.1 (Overflow-free index buffer byte bounds)**:
  `indexedTrianglesFit` MUST reject `primitives = 0`, remain overflow-free in
  64-bit arithmetic for all 32-bit `(primitives, first)`, and imply exact byte
  containment `first * elemBytes + (3 * primitives) * elemBytes <= ibBytes`
  (`indexed_triangles_fit_implies_byte_bounds_and_no_u64_overflow`,
  `indexed_triangles_fit_zero_primitives_false`).
- **F-BACK-2.2 (Repeat-indexed current `baseVertex >= 0` guard)**:
  Both `canRepeatIndexed` and `tryRepeatIndexed` MUST reject negative
  `draw.baseVertex` on the current draw
  (`repeat_indexed_requires_non_negative_current_base_vertex`,
  `buggy_repeat_indexed_ignoring_current_neg_base_vertex_refuted`).
- **F-BACK-2.3 (`D3DSTREAMSOURCE_INDEXEDDATA` instance count isolation)**:
  `resolveDrawInstanceCount` MUST always return `>= 1`, force `1` for all
  non-indexed draws (`DrawPrimitive`/`DrawPrimitiveUP`), and use stream 0's
  `INDEXEDDATA` count for indexed draws
  (`draw_instance_count_positive_and_non_indexed_is_one`,
  `buggy_non_indexed_draw_using_indexed_instance_count_refuted`).
- **F-BACK-2.4 (`StageIn` eligibility & `StageIn`↔`RawBufferPull` address equivalence)**:
  `stageInAllowedForDraw` MUST reject negative `baseVertex` on indexed draws and
  `INSTANCEDATA` on stream 0, and for all non-negative `baseVertex`, `StageIn`
  with pre-shifted stream offset MUST read the exact same vertex byte address as
  `RawBufferPull` (`stage_in_rejects_negative_base_vertex_and_stream0_instanced`,
  `stage_in_and_raw_pull_vertex_address_equivalence`).

### Encoder Lifecycle (`R-VERIF-4.1`–`4.4`)

- **R-VERIF-4.1–4.4**: At most one `MTLCommandEncoder` active at any point;
  kind switches (`Render -> Blit`, etc.) always pass through `None`
  (`endEncoding`); active Render encoders hold valid non-null render targets;
  exact read/write resource hazards block draw merging until encoder close/reopen
  (`EncoderLifecycle.tla`, `DirectWireEncodeLifecycle.tla`).

### Wire Layout, Deterministic Observation & DXMT Acceptance (`R-VERIF-7.1`–`7.5`)

- **R-VERIF-7.1–7.5**: Wire layout acceptance pinning `sizeof`/`alignof`/opcodes
  and variable tails; Metal/Wine-free malformed record validation; deterministic
  order/handle/barrier observation with single cached disabled gate; explicit
  hot-path owner mapping; bridge-operation budget evidence. (`R-VERIF-7.6`–`7.10`
  retired.)

### Draw-Time State Shadow, Binding Shadow, Direct PSO Memo & Constant Dirty Invalidation (`R-VERIF-11.1`–`11.3`, `Dxmt9State`)

- **R-VERIF-11.1 (Binding-shadow skip refinement)**: Elided buffer/offset/
  texture/sampler/pipeline binds MUST equal exact serial D3D9 bindings
  (`skip_preserves_serial_binding`), and pass reopen/encoder switch/UP override
  MUST invalidate affected slots (`reopen_and_up_invalidation_complete`).
- **R-VERIF-11.2 (Direct PSO memo soundness)**: A `DirectPsoMemo` hit MUST match
  the exact serial pipeline key (`pso_memo_hit_equals_serial_key`), and failed
  publication, AIR->MSL fallback, or axis invalidation MUST never leave a stale
  ready entry observable.
- **F-BACK-47.1 (Unified 4-mode `DirectPsoMemo` & dirty-tracked FFP key cache, extends `R-VERIF-11.2`)**:
  `DirectDrawVariantProjection` MUST cover all four `(vs, ps)` combinations
  (`Prog+Prog`, `Ffp+Prog`, `Prog+Ffp`, `Ffp+Ffp`) under `DirectPsoInputs`
  with conditional copy, structural equality (`TagOnly = FALSE`), and tag hash
  mixing over `FfpVertexKey`, `FfpPixelKey`, and `ffpDeclLayoutHash`.
  Dirty-tracked `FfpVertexKey` caching MUST invalidate on `resetGeneration`,
  `ffpVsKeyVersion` (covering all 17 vertex-key render states via bit `29` of
  `renderStateDirtyBits`), `tssBlockVersion`, and `ffpLightKeyVersion`.
  Dirty-tracked `FfpPixelKey` caching MUST derive texture types directly from
  `boundTexShapes_[0..7]` and invalidate on `resetGeneration`,
  `ffpPsKeyVersion` (covering all 7 pixel-key render states via bit `30` of
  `renderStateDirtyBits`), `tssBlockVersion`, `boundTexShapesFfpGen_`,
  `isPointPrim`, and `hasProgVs` (`Dxmt9State.PsoMemo`, `FfpPsoMemoCache.tla`).
- **R-VERIF-11.3 (Constant dirty-mask & chunk-cut settlement)**: Dirty masks
  MUST cover every differing VS/PS float/int/bool register
  (`dirty_mask_covers_all_diffs`), and chunk cuts / bank transitions MUST
  preserve uncommitted writes.

### Flat Opcode Codec Round-Trip & Multi-CB Split Refinement (`F-BACK-5.1`–`5.2`, implemented — F10 / F11c)

Traceability: `R-BACK-2.11`, `R-BACK-2.19`–`2.25`, `R-BACK-2.29`–`2.34`,
`R-BACK-2.54`–`2.56`,
`formal/lean/Dxmt9Semantics/FlatOpcodeCodecSemantics.lean` (8 core-only theorems),
`formal/lean/Dxmt9Semantics/CrossPathRefinementSemantics.lean` (8 core-only theorems),
`formal/tla/direct_wire/MidChunkMultiCbSplit.tla` (18 distinct states + 2 negative controls),
`src/d3d9/wire/generated/d3d9_fvf_topology_tables.generated.hpp`,
`src/dxmt9/metal_base/generated/dxmt9_state_tables.generated.hpp`,
`src/d3d9/wire/device_c_chunk_schema.hpp`,
`src/d3d9/provider/device_c_direct_wire_ingress.cpp`,
`src/dxmt9/metal/dxmt9_direct_metal_encoder_core.cpp`.

- **F-BACK-5.1 (Shared-Ring Flat Opcode Encoder↔Decoder Round-Trip & WoW64 Framing)**:
  A Lean 4 codec proof MUST formalize the PE flat-opcode packet encoder and
  Unix DirectWire decoder across all opcodes (`OP_WRAP`, fixed-size records,
  inline constant/UP/surface payloads) and prove:
  1. `decode(encode(packet)) == Ok(packet)` for every valid command record
     (lossless bijective round-trip across 32-bit WoW64 PE and 64-bit Unix
     ABI framing, zero pointer-width dependence, exact 8-byte alignment).
  2. `OP_WRAP` padding and ring-tail wraparound preserve record boundaries
     without byte truncation or cross-packet aliasing.
  3. Any truncated, misaligned, or overflowing frame fails closed pre-effect.
- **F-BACK-5.2 (Mid-Chunk Multi-CB Split & Sub-CB Commit Refinement)**:
  A Lean 4 + TLA+ refinement proof MUST verify that splitting a single chunk's
  work across `1..K` sub-command-buffers (`MidChunkCommitPolicy::PerRenderPass`,
  `R-BACK-2.29`–`2.34`) preserves exact serial draw order, shared `seqId`
  completion visibility, attachment load/store actions, and post-effect
  prefix-drain fail-stop recovery on mid-split errors, with named negative
  controls for early completion on sub-CB `< K` and leaked prefix leases.
  *Exclusions:* Metal driver command-buffer scheduling latency and concrete
  DMA byte throughput remain in GPU/benchmark tests.
