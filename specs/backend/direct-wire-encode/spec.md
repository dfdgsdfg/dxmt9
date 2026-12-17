---
type: "Spec"
title: "Direct Wire-to-Metal Encode Specification"
description: "Architecture, ownership, shared-ring flat opcode stream, conditional doorbell, copy-once TOCTOU validation, stream-ordered lifecycle, and verification mapping for R-BACK-45.x."
tags: [specs, backend, direct-wire-encode, shared-ring, spec]
---

# Direct Wire-to-Metal Encode Specification

This specification defines the **DirectWireEncode over Shared-Ring Flat Opcode
Stream** backend architecture on Metal 4 required by [`requirements.md`](requirements.md)
(`R-BACK-45.1`–`R-BACK-45.18`). Prior art from VMware SVGA3D, Mesa Venus,
Android gfxstream ASG, and Chromium GPU Command Buffer is analyzed in
[`docs/research/shared-ring-flat-opcode-stream.md`](../../../docs/research/shared-ring-flat-opcode-stream.md).

---

## 1. Architectural Shift and Ownership

### 1.1 Sole pipeline

```mermaid
flowchart LR
  PE["PE state shadow + SPSC ring writer"] -->|"0-copy write + release seq"| RING["D9CSharedQueueProgress + SharedCommandRing + SharedUploadRing + SharedConstRing + SharedQueryTable"]
  PE -.->|"conditional wine_unix_call doorbell (consumerSleeping or sync fence)"| ENC["Encode thread: copy-once validate + DirectEncodeState + DirectMetalEncoder"]
  RING -->|"single-pass decode (reclaims consumerSeq)"| ENC
  ENC -->|"Metal 4 CBs + GPU waterline (reclaims UMA upload ring & deferred releases)"| GPU["Metal 4 / Finish"]
```

### 1.2 Ownership Table

| Component / State | Owner | Ownership class | Responsibility |
|---|---|---|---|
| PE `DeviceState` & SPSC ring writer | PE `d3d9.dll` | `producer-owned` | D3D9 COM validation, `D3DCREATE_MULTITHREADED` entry serialization, state shadowing (`src/d3d9/pe/d3d9_pe_state_shadow.hpp`), dirty filtering, command slot writes, `SharedUploadRing` UMA writes, `producerSeq` publication, and conditional wake. |
| `winemetal_dxmt9.dll` bridge | PE bridge | stateless | Control-plane `wine_unix_call` dispatch: device/ring init (`D9CCommandChunkNegotiation`), conditional doorbell wake, oversized fallback, hard sync drains, and WSI bootstrap. |
| `D9CSharedQueueProgress` & `SharedCommandRing` | Device shared region (`include/dxmt9/device_c.h`) | `queue-shared` (128B cache-line split) | Low-4GB mapped progress header + `D9CSharedCommandRingHeader` (`producerSeq` / `consumerSleeping` / `consumerSeq` / `completedProducerSeq` on separate 128B lines) + 16 command slots (`D9CSharedCommandSlotMeta`). |
| `SharedUploadRing` | Device shared region (`D9CSharedUploadRingHeader`) | `queue-shared` | Dynamic/managed and texture updates with separate CPU-copy and GPU-read lifetimes. |
| `SharedConstRing` | Device shared region (`D9CSharedConstRingHeader`) | `queue-shared` | Float banks and admitted UP snapshot bytes live through GPU completion. |
| `SharedQueryTable` | Device shared region (`D9CSharedQuerySlot`) | `queue-shared` (lock-free slots) | Fixed-slot shared table allowing lock-free PE `Query->GetData()` polling via `readyGen` and `completedSeqId`. |
| `DirectEncodeState` | Encode thread (`src/dxmt9/metal/dxmt9_direct_encode_state.hpp`) | `worker-owned` | Persistent D3D9 effective draw state, flat constant banks (`vsConstF/I/B`, `psConstF/I/B`), dirty bitmasks, constant dirty ranges, stream-ordered buffer backings, `PendingClearState`, and active render-pass attachments. |
| `DirectMetalEncoder` | Encode thread (`src/dxmt9/metal/dxmt9_direct_metal_encoder.hpp`) | `worker-owned` | Copy-once TOCTOU decode (`kRecordRules`), lazy render-pass open/close, O(1) active-pass hazard checks, `Conservative`/`TBDR` pass lowering (`R-BACK-46.*`), PSO/DSS lookup, sub-CB splitting, and Presenter tail handoff. |
| `Presenter` | SwapChain / Queue | existing contract | `CAMetalLayer` drawable acquisition and present encoding on tail CB only (`R-BACK-2.12`). |
| Completion / Finish path | `DirectEncodeQueue` (`src/dxmt9/metal/dxmt9_direct_encode_queue.hpp`) + `Metal4Context` | `owner-published` atomic | Advances `completedSeqId` / `presentCompletedSeqId` in `D9CSharedQueueProgress`, retires `SharedUploadRing` slices, deferred handles, allocators, and residency removals once `lastUsedSeqId <= completedSeqId`. |

---

## 2. Shared Memory Layout & Lifecycle

### 2.1 Memory Regions & Dual Reclamation (`R-BACK-45.7`, `R-BACK-45.15`, `R-BACK-48.8`)

| Region | ABI Struct (`include/dxmt9/device_c.h`) | Producer / Consumer Access & Cache-Line Split | Reclamation Authority |
|---|---|---|---|
| **Progress Control Region** | `D9CSharedQueueProgress` | Unix-published `completedSeqId`, `encodedOrdinal`, `lastAdmittedOrdinal`, `deviceEpoch`, `failStopOrLost`, plus addresses/capacities of the shared regions (`sharedFlags`). | Device teardown. |
| **`SharedCommandRing`** | `D9CSharedCommandRingHeader` + `D9CSharedCommandSlotMeta[16]` | 128B cache-line isolated: Line 0 immutable header; Line 1 PE `producerSeq` / `producerPresentOrdinal`; Line 2 Unix `consumerSleeping` / `consumerSeq`; Line 3 GPU `completedPresentOrdinal` / `completedProducerSeq`. Strict SPSC with acquire/release ordering (`R-BACK-45.16`). | **Decode-time (`consumerSeq` advance)** immediately after `DirectMetalEncoder` finishes copy-once validation. |
| **`SharedUploadRing`** | `D9CSharedUploadRingHeader` | Bounded shared mapping for Lock and upload operations. | Advance the ordered consumer cursor after the copy, or defer for GPU reads. |
| **`SharedConstRing`** | `D9CSharedConstRingHeader` | Float banks and admitted UP geometry share the existing 8 MiB data region. | GPU completion advances `gpuCompletedCursor` subject to pinning or materialization of still-live banks. |
| **`SharedQueryTable`** | `D9CSharedQuerySlot[]` | Per-slot `activeToken`, `readyGen`, `endSeqId`, `resultValue`, `epoch`, `failed`. PE reads `readyGen` (`acquire`) and `completedSeqId` lock-free with zero `wine_unix_call` when ready. | Slot freed when query destroyed after GPU completion. |
| **Oversized Spill / Fallback** | Dynamic fallback / synchronous call | Used only when a single payload exceeds `SharedUploadRing` contiguous capacity. | Immediate completion / GPU waterline. |

### 2.2 Flat Opcode Framing & Forward-Only `OP_WRAP` (`R-BACK-45.16`)

```cpp
// 8-byte aligned little-endian POD packet prefix in the Hot Opcode Ring.
struct RingPacketHeader {
  uint16_t opcode;    // D9C_COMMAND_RECORD_* or ring control opcode
  uint16_t flags;     // packet flags (reserved 0)
  uint32_t byteSize;  // total 8-byte-aligned packet size including header
};
```

- `head` and `tail` are 64-bit monotonic byte counters; ring byte offset is
  `pos & (ringSize - 1)`.
- Before writing a packet of `packetBytes`, PE checks `tail - head <= ringSize - packetBytes`
  (waiting for `head` advance on full ring) and checks contiguous trailing space
  `trailing = ringSize - (tail & (ringSize - 1))`.
- If `trailing < packetBytes`, PE writes a single `OP_WRAP` packet (`byteSize = trailing`)
  to advance `tail` cleanly to the ring boundary and writes the real packet
  contiguously starting at offset `0`. Arbitrary or backward jump opcodes are
  forbidden.

### 2.3 Conditional Doorbell & Stream-Ordered Lifecycle (`R-BACK-45.5`, `R-BACK-45.17`)

```mermaid
sequenceDiagram
  participant PE as "PE / Game Thread"
  participant Ctrl as "Control Page + Hot Ring"
  participant Enc as "Unix Encode Thread"
  participant Reg as "WireObjectRegistry + GPU"

  PE->>Ctrl: "Write flat packet + OP_BUFFER_REBIND / OP_RELEASE_OBJECT"
  PE->>Ctrl: "tail.store(newTail, release) + fence(seq_cst)"
  alt "consumerState == ACTIVE"
    Note over PE,Enc: "Zero wine_unix_call doorbell emitted"
  else "consumerState == SLEEPING or hard sync fence"
    PE->>Enc: "wine_unix_call(RING_WAKE)"
  end

  Enc->>Ctrl: "Copy packet once to local scratch -> validate -> encode Metal"
  Enc->>Ctrl: "head.store(nextHead, release) (frees ring bytes immediately)"
  alt "Ring empty (head == tail)"
    Enc->>Enc: "Adaptive spin/relax (50-200 us)"
    Enc->>Ctrl: "consumerState.store(SLEEPING, seq_cst); re-check tail"
    Enc->>Enc: "Sleep on condvar/ulock iff head == tail"
  end

  Reg-->>Ctrl: "Tail CB completes -> advance completedSeqId in D9CSharedQueueProgress"
  Reg->>Reg: "Retire bulk-pool slots & deferred OP_RELEASE_OBJECT objects"
  PE->>Ctrl: "Query->GetData() polls completedSeqId lock-free (no unix call if done)"
```

Stream-ordered rules replace per-chunk synchronous game-thread hooks:

- **Deferred `Release()` (`OP_RELEASE_OBJECT`):** PE drops its COM ref and
  enqueues `OP_RELEASE_OBJECT` (or records `publishedTail`); unix keeps the
  object alive in `WireObjectRegistry` until `head >= publishedTail` and
  `completedSeqId >= object.lastUsedSeqId`.
- **Dynamic `Lock(DISCARD)` (`OP_BUFFER_REBIND`):** PE emits an inline
  `OP_BUFFER_REBIND(objectId, generation, backingId, offset, size)` packet at
  the exact stream position of the discard lock; `DirectEncodeState` updates its
  worker-owned buffer binding table in wire order.
- **Targeted `Texture`/`Surface` `Lock`:** PE tracks `lastReferencedTail` per
  mutable resource and drains the unix consumer only up to that tail when
  CPU access requires prior GPU writes.
- **Lock-free `Query->GetData()`:** PE records `(querySeqId, ringTail)` at
  `OP_QUERY_ISSUE` and resolves `S_OK` directly by reading
  `D9CSharedQueueProgress::completedSeqId`, issuing a `wine_unix_call` wake only
  when `D3DGETDATA_FLUSH` is set and the Encode thread has not yet consumed
  `ringTail`.

### 2.4 Copy-Once TOCTOU Validation (`R-BACK-45.18`)

The unix Encode thread never validates in place on shared ring pages:

1. Compute `avail = tail.load(acquire) - head` and `contiguous = min(avail, ringSize - offset)`.
2. Read `RingPacketHeader` into a private stack local once (`memcpy`), check
   `header.byteSize >= sizeof(RingPacketHeader)`, 8-byte alignment, and
   `header.byteSize <= contiguous`.
3. For `OP_WRAP`, verify `header.byteSize == ringSize - offset` and advance
   `head` to the wrapped boundary.
4. For all other opcodes, copy the remaining `header.byteSize - sizeof(RingPacketHeader)`
   bytes **once** into worker-private scratch, validate against `kRecordRules`
   (`src/d3d9/wire/device_c_chunk_schema.hpp`) and `{kind, objectId, generation}` in
   `WireObjectRegistry` / `DenseDeviceSlotTable`, and encode solely from that private copy.

---

## 3. Complete Opcode Routing Table (`R-BACK-45.4`)

Every opcode executes natively inside `DirectMetalEncoder` on the Encode thread:

| Opcode (`include/dxmt9/device_c.h` + Ring Control) | Encode-Thread Action | Render Pass Interaction |
|---|---|---|
| `OP_WRAP` (ring control) | Verify `byteSize == ringSize - offset`; advance `head` to ring wrap boundary. | None. |
| `OP_BUFFER_REBIND` (ring control) | Update worker-owned stream/index backing mapping for `{objectId, generation}` in `DirectEncodeState`; mark `Streams`/`IndexBuffer` dirty if bound. | Does **not** open or close a render pass. |
| `OP_RELEASE_OBJECT` (ring control) | Schedule deferred `WireObjectRegistry` / wrapper release keyed on current `seqId` waterline (or immediate release if `lastUsedSeqId <= completedSeqId`). | None. |
| `D9C_COMMAND_RECORD_APPLY_STATE` (28) | Apply sparse canonical state sections directly to `DirectEncodeState`; set matching dirty bits. | Does **not** open or close a render pass. |
| `D9C_COMMAND_RECORD_SET_{VS,PS}_CONST_{F,I,B}` (14–19) | `memcpy` payload into `DirectEncodeState` register file; mark stage bank dirty and expand `[minReg, maxReg)`. | Does **not** open or close a render pass. |
| `D9C_COMMAND_RECORD_DRAW_PRIMITIVE` (1), `DRAW_INDEXED_PRIMITIVE` (2) | Apply inline sparse state & optional const deltas; run hazard/attachment check; lazily open pass (folding `PendingClearState` if eligible); flush dirty Metal bindings; issue draw (`TriangleFan` decomposes inline into transient index ring). | Opens/continues active render pass; may close and reopen on RT/DS change or RAW hazard. |
| `D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP` (3), `DRAW_INDEXED_PRIMITIVE_UP` (4) | Apply sparse state. Bind a checked shared snapshot from `SharedConstRing` or copy inline geometry into a transient slice. Invalidate affected native bindings after the draw. | Same render-pass rules as ordinary draws. |
| `D9C_COMMAND_RECORD_CLEAR` (20) | If eligible (full-surface, unclipped/full-viewport, matching active RT/DS aspects), coalesce into `PendingClearState`. Otherwise flush conflicting pending clear and emit immediate clear-pass / clear-quad. | Defers pass open when eligible; closes active pass if clearing an already-drawn attachment. |
| `D9C_COMMAND_RECORD_PRESENT` (21) | Flush pending clear on present source if any; close active render pass; invoke `Presenter` present-tail encoding on final CB of the chain. | Terminates active render pass; final CB only (`R-BACK-2.12`). |
| `D9C_COMMAND_RECORD_STRETCH_RECT` (22), `COLOR_FILL` (23), `UPDATE_TEXTURE` (24), `UPDATE_SURFACE` (25), `RESZ_DEPTH_RESOLVE` (29), `GENERATE_MIPMAPS` (30) | Flush pending clear affecting src/dst; close active render pass; encode Metal blit / render-stretch / resolve / mipmap op directly. | Barrier: closes active render pass before op. |
| `D9C_COMMAND_RECORD_QUERY_ISSUE` (26) | Stamp query record with current `seqId` (for `EVENT`/timestamp) or open/close hardware occlusion visibility range in submission order (`R-CORE-8.2`). | Preserves exact query-cut attachment stores when occlusion is active. |
| `D9C_COMMAND_RECORD_READBACK` (27) | Flush pending clear affecting src; close active render pass; encode blit from src texture to CPU-visible readback staging; commit CB and advance `completedSeqId` for synchronous wait. | Barrier: closes active render pass and forces CB commit. |

Cold synchronous setters (e.g. bootstrap/test calls) and `Reset` must serialize
through the ring or drain the ring/queue before mutating `DirectEncodeState`
while the Encode thread is quiescent.

---

## 4. Delta-Through Dirty-Bitmask State Machine (`R-BACK-45.8`–`45.9`)

### 4.1 Dirty Mask Domains

`DirectEncodeState` separates persistent D3D9 values from two explicit dirty
bitmasks:

- **`stateDirty`**: Bits set when a wire delta or `OP_BUFFER_REBIND` mutates
  `DirectEncodeState`.
- **`encoderDirty`**: Bits set to `ALL_ENCODER_BITS` whenever a new
  `MTL4RenderCommandEncoder` opens (because Metal resets per-encoder bindings).

At draw time, `effectiveDirty = stateDirty | encoderDirty`. After emitting the
Metal call for a domain, its bit is cleared from both masks.

| Dirty Bit | Triggers | Metal Work Issued Only When Set |
|---|---|---|
| `Pipeline` | VS/PS handle, FVF/VertexDecl, blend/alpha-test/color-write/clip/FFP key RS, active RT formats/sample count | Lookup/bind `MTLRenderPipelineState` (skip if handle equals `boundPso`). |
| `DepthStencil` | Z-enable, Z-write, Z-func, stencil RS | Lookup/bind `MTLDepthStencilState` (skip if handle equals `boundDss`). |
| `CullRasterizer` | Cull mode, fill mode, depth bias, slope bias, scissor enable | `setCullMode` / `setTriangleFillMode` / `setDepthBias` (only changed sub-fields). |
| `Viewport` | Viewport delta or RT size change | `setViewport`. |
| `Scissor` | Scissor rect or scissor-enable delta | `setScissorRect` (clamped to active RT bounds). |
| `StencilRef` | `D3DRS_STENCILREF` | `setStencilReferenceValue`. |
| `BlendFactor` | `D3DRS_BLENDFACTOR` | `setBlendColorRed:green:blue:alpha:`. |
| `RenderTargets` | RT[0..3] or DS surface binding | Triggers pass close + lazy reopen on next draw. |
| `Streams` (16-bit mask) | `SetStreamSource` / freq / UP draw / `OP_BUFFER_REBIND` | Bind only dirty stream slots consumed by the active vertex layout using stream-ordered buffer backings. |
| `IndexBuffer` | `SetIndices` / UP draw / `OP_BUFFER_REBIND` | Resolve active index buffer backing (no Metal call until `drawIndexedPrimitives`). |
| `Textures` (bitmask) | `SetTexture` per stage | Bind only dirty stages sampled by the active PS/VS/FFP shader. |
| `Samplers` (bitmask) | `SetSamplerState` per stage | Lookup/bind `MTLSamplerState` only for dirty active stages. |
| `VsConstF/I/B`, `PsConstF/I/B` | `SET_*_CONST_*` or inline sparse consts | Upload only when the active programmable shader consumes that bank; upload `[0, maxActiveReg)` or dirty slice into transient ring and issue `setVertexBufferOffset` / `setFragmentBufferOffset` (or `set*Bytes` when `<= 4096 B`). |
| `FfpVs`, `FfpPs`, `DrawVolatile` | Transform/light/material/TSS/fog/alpha-ref/half-pixel deltas | Build directly into transient slice (or `set*Bytes` for `<= 64 B` volatile) **only when FFP or volatile state is active and dirty**. |

### 4.2 Section Encoding Guarantees

Every present section is applied through the single delta applier, setting the
matching dirty bits cleanly.

---

### 4.3 Consecutive indexed draws (`R-BACK-45.19`)

`DirectMetalEncoder` considers only the immediately following record in the
same chunk, with no order hints and mid-chunk commits off. An ordinary
indexed triangle list may establish the previous draw. The next must have
no state sections or handles, a nonnegative base and an open pass with
neither a pending clear nor an unresolved read-after-write hazard.
`MetalDirectBackendOps` checks native stage-in, instance frequency, the
consumed stream mask, cached index backing, visibility, table invalidations
and in-stream overrides. Unused streams and unused fixed-function pixel
state may stay dirty. A decline executes the full draw. A checked index
range failure stops encoding. Each success issues one Metal draw with the
current base and start index, preserving query and primitive order.

An indexed triangle fan takes the full path. Its CPU gather reads from the
logical start of the selected slab plus the checked index byte offset. The
Metal binding uses the physical allocation plus the slab offset. Applying
that offset a second time to the CPU pointer would select a different slab.

### 4.4 Shared UP snapshots (`R-BACK-45.20`)

The [producer](../../d3d9/recorder/spec.md) can send V2 section 27 with
one 16-byte `D9CCommandChunkWireUmaUp` instead of inline geometry. Its
64-bit cursor addresses the arena data after the header. The two 32-bit
counts describe vertices and indices. Indexed input includes
`(minVertex + numVertices) * stride` vertex bytes and the exact topology
count of 16- or 32-bit indices. The index offset rounds the vertex count
in bytes up to 16. The complete allocation rounds up to 256 and cannot
straddle the physical end.

Validation rejects mixed or misplaced sections and inconsistent sizes.
`resolveSharedUp` checks the aligned allocation against the published and
GPU-completed cursors before exposing synchronous spans and buffer offsets.
The encoder binds the arena buffer including its header offset. A triangle
fan still expands indices. The pass planner excludes shared UP passes from
reordering. Successful draws contribute their end cursor to the command
buffer even without any constant reads. Existing bank pinning, promotion
and completion advance the common cursor. This lifetime is independent of
both command-slot reuse and the upload ring's outstanding Lock operations.

### 4.5 Indexed constant visibility

The [recorder](../../d3d9/recorder/spec.md#64-command-stream-paths) can send
an indexed float update inline. The serial reference applies every write in
record order. Each stage retains a complete logical file of 256 VS or 224 PS
float4 registers. Equality covers every bit, including signed zero and NaN
payloads. A live flat UMA slot supplies every register outside its half-open
`umaFlatOverlay` interval. The stage shadow supplies every register inside.
An empty interval permits direct binding. A new flat slot clears the interval.

A write of up to 16 registers can extend the interval. Fill any intervening
gap from the immutable slot before widening. A write that covers the whole
interval and agrees byte for byte with the slot restores direct eligibility.
Draw dirty masks are transient. Consuming them leaves the interval intact.
Larger writes, a switch to subbanks, format expansion, promotion, drain or
ring replacement gather untouched values into the shadow before dropping
the alias. Reset drops all three representations. A planning copy gathers
into independent storage and retains no aliases.

An indexed float-only draw with a live override gathers the prefix, shadow
interval and suffix directly into a fresh local GPU slice. The visible file
remains 4,096 VS bytes or 3,584 PS bytes. No earlier slice is modified.
Unchanged local uploads retain the version, wrap and command-buffer reuse
checks. Indexed files skip content hashing. Other float-only files retain
content lookup. The live slot remains pinned under the existing watermark
and static-promotion rules, including while the GPU uses a local slice.
An earlier direct bind retains GPU completion protection.

Per-chunk counters separate direct flat binds, bytes hashed, content hits,
fresh local uploads, flat bytes copied into the shadow (including gaps)
and bank copies. The same logical data can contribute to multiple counters.
The [verification binding](../../verification/spec.md) covers replacement,
disjoint edits, relative addressing, snapshot and promotion.

### 4.6 Programmable draw pipeline reuse

Under [`R-BACK-3.20` through `3.22`](../requirements.md), a pipeline-dirty
draw with programmable VS and PS can consult `DirectPsoMemo` before building
the full draw key. Fixed-function stages, fused subpasses and PSO diagnostic
projection go through the canonical path. A clean pipeline needs no probe.

The encode thread keeps 16 sets of two entries with alternating replacement.
The tag selects the set. A hit requires field equality on shader and
declaration handles, reset generation, FVF, effective pulling strides or
the canonical stage-in descriptor identity, color formats, sample count,
depth/stencil presence, point topology and constant-bank modes. Include
every render-state input of the programmable key and its refinements.
The pixel shader's sampler mask selects the relevant texture presence,
shape, raw LOD bias and point magnification bits. Shader bytecode, usage
and declaration contents are immutable within an adapter metadata epoch.
Invalidate the entries with that epoch.

Admit only a ready pipeline owned by `localPsoCache_`. The memo borrows
its handle and keeps the sampler LOD-bias activation flag. Failed builds
publish nothing. A hit still consults the current encoder's binding shadow,
binds after a restart or pipeline change, invalidates any displaced full-key
shortcut and restores activation and topology state. Other dirty domains
continue independently. `pso_memo_hits` counts full-key constructions
avoided among `pso_memo_probes` eligible dirty draws. A hit also contributes
to `pipeline_hit_draw`. The probe count excludes clean and ineligible draws.

The [bounded models and production checks](../../verification/spec.md#indexed-constants-and-programmable-pipelines)
exercise these transitions. Performance qualification requires separate
measurement of compile and replay work.

### 4.7 Per-Present counter attribution

The optional `PresentWork` accumulator belongs to the single FIFO worker.
It spans queue items after the previous Present through the successful
Present chunk carrying `ValidatedWireChunk::presentOrdinal`. A deferred
close before that chunk belongs to this interval. The worker records
successful slow constant/UP ring reservations, wraps, growth including
the initial allocation, Metal allocator waits, actual render-pass closes
with reason `Final`, deferred-tail flushes and dequeue timeouts. Each
publication of local draw counters contributes flat upload and shadow
bytes exactly once. No clock is read on a normal draw or bump allocation.

The [queue](../../../src/dxmt9/metal/dxmt9_direct_encode_queue.cpp)
selects the sampled implementation at construction. The two dequeue
calls have the same predicates, ordering, spin policy and deadlines in
both modes. Each successful dequeue contributes one ready FIFO pop or
one direct handoff. Non-wire uploads and patches count as items too.
For a sealed interval, `dq_calls` equals `dq_ready + dq_direct +
dq_flush_requests + timeout_flushes`.

| Part of `dequeue_ns` | Elapsed interval |
| --- | --- |
| `dq_ready_ns` | Successful FIFO pop, including any admission notification |
| `dq_ingest_ns` | Worker calls into the provider, including direct handoffs |
| `dq_spin_ns` | Shared-ring polling, including processor relax and yield |
| `dq_lock_ns` | Initial queue mutex acquisition before the parking checks |
| `dq_idle_ns` | Ordinary empty-queue condition wait |
| `dq_deferred_ns` | Empty wait while the worker can extend an open command buffer |
| `dq_retry_ns` | Timed retry with an outstanding publication |
| `dq_other_ns` | Analyzer remainder, including checks, dispatch and timing overhead |

`lookahead_ingest_ns` measures provider calls before chunk encoding,
outside both dequeue and encoding. Empty polls that never enter the
callback contribute no ingest count. A callback can admit multiple items.

The [wait accumulator](../../../src/dxmt9/perf/dxmt9_present_work.hpp)
subdivides `dq_idle_ns + dq_deferred_ns`. The worker clears the previous
stamp under the queue mutex before entering each wait. A notifier stamps
the same clock under that mutex immediately before `notify_one`. A
successful predicate return splits at the last in-range stamp into
`dq_to_notify_ns` and `dq_after_notify_ns`. The latter includes notification,
scheduling, mutex reacquisition and predicate evaluation. An expired
predicate contributes the entire call to `dq_cv_timeout_ns`, including
any earlier wakes. A later poll may still find work. The analyzer reports
unstamped returns separately as `dq_unattributed_cv_waits` and
`dq_unattributed_cv_ns`. Retry waits stay outside this split.

The worker emits `dxmt9-perf-work` after encoding the tail. The existing
`dxmt9-perf-frame` wall sample runs between earlier snapshots taken before
tail submission. A frame wall interval can therefore include the prior
tail. GPU completion deltas can refer to older work. The
[producer](../../d3d9/recorder/spec.md#producer-work-by-present) runs
concurrently and records elapsed calls. The
[analyzer](../../../scripts/perf/analyze_present_work.py) requires a single
ordinal sequence, positive intervals, one Present per interval and zero
GPU errors. It rejects incomplete or duplicate joins. Durations can
overlap, including nested allocator work within encoding. The
`dxmt9-direct-wire-queue-spec` exercises synthetic timestamps, direct
handoffs, lookahead and timeout accounting. The
`dxmt9-shared-command-ring-prop-spec` checks FIFO order and aggregate
bounds with sampling enabled and disabled.

## 5. Lazy Render Pass, Pending Clear Fusion, and O(1) Hazard Rules

### 5.1 State Machine (`R-BACK-45.10`–`45.11`)

```mermaid
stateDiagram-v2
  [*] --> Idle
  Idle --> PendingClear: "Eligible full Clear (records color/depth/stencil load values)"
  PendingClear --> PendingClear: "Compatible Clear on same attachments (merges aspect masks)"
  PendingClear --> PassOpen: "Draw on same attachments (opens pass with MTLLoadActionClear)"
  PendingClear --> Idle: "Barrier / RT switch / batch end (flushes minimal clear-only pass)"
  Idle --> PassOpen: "Draw (opens pass with MTLLoadActionLoad / DontCare if proven)"
  PassOpen --> PassOpen: "Draw with same RT/DS and no RAW hazard"
  PassOpen --> Idle: "RT/DS change, RAW texture alias hazard, Barrier, or Sub-CB split (ends encoder)"
  PassOpen --> PendingClear: "Eligible full Clear after closing active pass"
```

### 5.2 Pending Clear Eligibility Predicate (Shared Pure Function)

A `D9C_COMMAND_RECORD_CLEAR` record is eligible for `PendingClearState` fusion
iff **all** of the following hold (implemented as a pure C++ function shared
with TLA+ model-to-code tests under `R-VERIF-1.6`):

1. `rectCount == 0` (no explicit partial clear rectangles).
2. Scissor test is disabled, or the active scissor rect covers the entire bound
   render-target/depth-stencil extent.
3. Viewport covers the full attachment extent (or clear semantics match
   full-attachment clear per D3D9 rules).
4. Requested clear flags (`TARGET`, `ZBUFFER`, `STENCIL`) apply only to
   currently bound, backing-present attachments (respecting texture-backed
   NullRt aliases and rejecting storage-free null targets).
5. If a render pass is currently open on the same attachments, the active pass
   is closed first (`endEncoding`) before recording the new pending clear.
6. Partial-aspect depth/stencil clears on combined `D24S8` surfaces set
   `MTLLoadActionClear` only on the cleared aspect and `MTLLoadActionLoad` on
   the untouched aspect.

### 5.3 O(1) Active-Pass Hazard Check

When a render pass opens, `DirectMetalEncoder` records a fixed array of at most
5 canonical owning texture handles (`activeWriteTextures[5]`: up to 4 color
RTs + 1 depth-stencil, resolved to owning `MTLTexture` identity so mip/slice
aliases match).

Before emitting a draw:

1. If `RenderTargets` is dirty and the resolved `(RT[0..3], DS)` tuple differs
   from the open pass's tuple → close active pass.
2. For each active texture stage bound by the current shader: if
   `owningTexture(stage) ∈ activeWriteTextures` → close active pass (RAW hazard,
   `R-BACK-1.3`).
3. If the pass closed and `MidChunkCommitPolicy::PerRenderPass` is active with
   `subCbCount < cap` (`R-BACK-2.33`–`2.34`), commit the current sub-CB and
   start the next sub-CB under the same `seqId`.

---

## 6. Failure, Drain, and Reset Semantics (`R-BACK-45.12`, `R-BACK-45.18`)

| Failure / Boundary | Timing | Required Behavior |
|---|---|---|
| Malformed `RingPacketHeader`, overflow, invalid `OP_WRAP`, out-of-bounds payload, or stale/unknown handle | Encode thread (post-copy validation before Metal encoding) | Do not execute effects; transition to `DirectEncodeQueue::enterFailStop()`, publish `D9CSharedQueueProgress::failStopOrLost = 1`, drain any earlier committed prefix CBs before releasing leases, and wake all blocked producers/waiters. |
| Queue shutdown or fail-stop observed during ring-full or bulk-pool wait | Producer thread | Abort write cleanly without advancing `tail`; return `D3DERR_DEVICELOST`. |
| Unrecoverable Metal encoder-open failure or submission failure **before** any sub-CB for the current batch commits | Encode thread (pre-commit) | Do not report inline completion; drain prior in-flight work before releasing leases; enter fail-stop (`failStopOrLost = 1`) and wake all waiters. |
| Unrecoverable failure **after** 1..K prefix sub-CBs have already been committed | Encode thread (post-effect) | Commit an empty same-queue fence CB (or wait on the last committed sub-CB) to drain the committed prefix before releasing handles/bulk slots/leases; do **not** submit the failed tail; enter fail-stop (`failStopOrLost = 1`) and wake all waiters. |
| Device `Reset` / shutdown | Producer thread | Flush pending PE deltas, wake Encode consumer, wait for `head == tail` and GPU `completedSeqId` quiescence, then reset `DirectEncodeState`, `PendingClearState`, and ring cursors while Encode is idle. |

---

## 7. Hot-Path Observer Contract (`R-BACK-45.13`)

- All performance counters and signposts inside `DirectMetalEncoder` must read
  one batch/ring-drain-entry cached boolean (`const bool countersEnabled`,
  `const bool signpostsEnabled`).
- When disabled, `DirectMetalEncoder` draw and packet decode loops must execute
  zero `os_signpost` calls, zero `steady_clock::now()` reads, zero atomic
  increments, and zero diagnostic struct constructions.
- Enabled `perf::DrawCounters` aggregate draw totals locally. Publish nonzero
  deltas before a Present snapshot and on return from chunk encoding,
  including failures. Candidates and decline reasons describe attempted
  reuse. Only `draw_repeated_indexed` counts successful reuse.
- Per-draw diagnostic hooks (geometry dumps, debug groups, detailed phase
  timers) must live behind cold out-of-line helpers gated by the entry flag.

---

## 8. Verification Mapping (`R-VERIF-1.5`–`1.8`, `R-BACK-45.14`)

| Evidence Layer | Artifact / evidence role | Requirements Covered | Explicit Scope / Exclusions |
|---|---|---|---|
| **Ordered command paths** | `CommandStreamRefinement`, `dxmt9-command-stream-prop-spec`, `dxmt9-direct-wire-encode-spec`, `dxmt9-command-stream-metal-oracle-spec` and the public PE fixture | `R-BACK-45.19`–`45.20` | Finite transitions, exact pixels, fallback and invalid inputs. Workload adoption and speed remain separate questions. |
| **1a. Formal TLA+ (Three-Ring Shared Transport)** | `specs/verification/tla/SharedCommandRing.tla`, `SharedCommandRingDoorbell.tla`, `SharedUploadRing.tla`, `SharedQueryTable.tla`, `DirectRingPayloadAndUploadCommit.tla`, and `ChunkSharedHandlesAndRingCacheLine.tla` + negative controls | `R-BACK-45.5`–`45.7`, `R-BACK-45.15`–`45.18`, `R-VERIF-2.26` | Proves monotonic SPSC cursor safety, conditional doorbell lost-wakeup freedom, back-pressure liveness, cache-line isolation, zero-copy UMA upload retirement, lock-free query slots, and fail-stop drain. **Does not prove** C++ memory-order lowering on ARM64/x86_64 or Metal behavior. |
| **1b. Formal TLA+ (Baseline Lifecycle & State Refinement)** | `specs/verification/tla/DirectWireEncodeLifecycle.tla` and `DirectWireStateRefinement.tla` + counterexample configs | `R-BACK-45.5`–`45.12`, `R-VERIF-1.5` | Existing bounded lifecycle, dirty-bitmask, pending-clear, and O(1) hazard proofs. |
| **2. Model-to-Code Binding & Native Tests** | Shared pure predicates (`src/dxmt9/metal/dxmt9_direct_wire_predicates.hpp`) + `dxmt9-direct-wire-encode-spec` + wraparound, TOCTOU concurrent-mutation, and fuzz tests | `R-BACK-45.2`–`45.4`, `R-BACK-45.8`–`45.13`, `R-BACK-45.16`–`45.18`, `R-VERIF-1.6` | Verifies copy-once validation, `OP_WRAP`, zero warm-path heap alloc, and disabled-observer cleanliness. |
| **3. Deterministic GPU Oracle** | `shader_runner_dxmt9` corpus (FFP, SM2/3, UP, `TriangleFan`, partial/aspect Clear, MSAA, queries, surface ops) + captured-scene pixel/readback parity vs serial D3D9 oracle | `R-BACK-45.1`, `R-BACK-45.4`, `R-BACK-45.9`–`45.12`, `R-VERIF-1.7` | Proves concrete shader ABI, constant offsets, Metal bindings, and exact pixel parity on Apple Silicon Metal. |
| **4. Wild Correctness & Boundary Benchmarks** | Supervised no-gputrace runs + matched ABBA observer-off comparisons + boundary-isolated B1/B2/B3 probes (`docs/research/boundary-benchmarks.md`) on 3DMark05, 3DMark06, SFIV, and S.T.A.L.K.E.R. CoP | `R-BACK-45.1`, `R-BACK-45.14`, `R-BENCH-2.3`–`2.5`, `R-VERIF-1.8` | Final promotion gate: zero GPU errors, clean visuals, reduced bridge/copy CPU overhead, and non-regressing or improved FPS. |
