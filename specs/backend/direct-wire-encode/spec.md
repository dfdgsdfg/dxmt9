---
type: "Spec"
title: "Direct Wire-to-Metal Encode Specification"
description: "Architecture, ownership, shared-ring flat opcode stream, conditional doorbell, copy-once TOCTOU validation, stream-ordered lifecycle, and verification mapping for R-BACK-45.x."
tags: [specs, backend, direct-wire-encode, shared-ring, spec]
---

# Direct Wire-to-Metal Encode Specification

This specification defines the **DirectWireEncode over Shared-Ring Flat Opcode
Stream** backend architecture required by [`requirements.md`](requirements.md)
(`R-BACK-45.1`–`R-BACK-45.18`). Prior art from VMware SVGA3D, Mesa Venus,
Android gfxstream ASG, and Chromium GPU Command Buffer is analyzed in
[`docs/research/shared-ring-flat-opcode-stream.md`](../../../docs/research/shared-ring-flat-opcode-stream.md).

`D9CCommandChunkSegmentedTransportV1` (`include/dxmt9/device_c.h`) remains only
as a temporary negotiated migration baseline under `D9CCommandChunkNegotiation`
until shared-ring parity and performance gates pass. Former Replay-worker,
`ChunkSlot` SoA, `DrawRunSubmission`, FrameGraph, and RenderTape providers are
retired.

---

## 1. Architectural Shift and Ownership

### 1.1 Sole pipeline

```mermaid
flowchart LR
  PE["PE state shadow + dirty-delta ring writer"] -->|"zero-copy write + atomic tail"| RING["Shared Control Page + Hot Opcode Ring + WoW64 Bulk Pool"]
  PE -.->|"conditional wine_unix_call doorbell (SLEEPING or sync fence)"| ENC["Encode thread: copy-once validate + DirectEncodeState + DirectMetalEncoder"]
  RING -->|"single-pass decode (reclaims head)"| ENC
  ENC -->|"Metal CBs + GPU waterline (reclaims bulk pool & OP_RELEASE_OBJECT)"| GPU["Metal / Finish"]
```

### 1.2 Ownership Table

| Component / State | Owner | Ownership class | Responsibility |
|---|---|---|---|
| PE `DeviceState` & dirty-delta ring writer | PE `d3d9.dll` | `producer-owned` | D3D9 COM validation, state shadowing (`src/d3d9/d3d9_pe_state_shadow.hpp`), dirty filtering, flat `RingPacketHeader` + POD emission, bulk-pool slot acquire, `tail` publication, and conditional wake. |
| `winemetal_dxmt9.dll` bridge | PE bridge | stateless | Control-plane `wine_unix_call` dispatch: device/ring init (`D9CCommandChunkNegotiation`), conditional doorbell wake, oversized fallback, hard sync drains, and WSI bootstrap. |
| Shared Control Page & Hot Opcode Ring | Device shared region | `queue-shared` (cache-line split) | Low-4GB mapped 4 KiB Control Page (Line 0: `tail`, producer epoch; Line 1: `head`, `consumerState`, `D9CSharedQueueProgress`) + 2–4 MiB power-of-two ring buffer (`tail`–`head` bounded). |
| WoW64 Bulk Transfer Pool | `Low4GBBackingBudget` / `DirectEncodeQueue` | `queue-shared` (waterline-reclaimed) | Bounded 8–16 MiB low-4GB pool for `Draw*UP`, large constants, and staging uploads; slots stay resident until `completedSeqId >= lastUsedSeqId`. |
| `DirectEncodeState` | Encode thread (`src/dxmt9/dxmt9_direct_encode_state.hpp`) | `worker-owned` | Persistent D3D9 effective draw state, flat constant banks (`vsConstF/I/B`, `psConstF/I/B`), dirty bitmasks, constant dirty ranges, stream-ordered buffer backings, `PendingClearState`, and active render-pass attachments. |
| `DirectMetalEncoder` | Encode thread (`src/dxmt9/dxmt9_direct_metal_encoder.hpp`) | `worker-owned` | Copy-once TOCTOU decode (`kRecordRules`), `OP_WRAP` handling, lazy render-pass open/close, O(1) active-pass hazard checks, PSO/DSS lookup, sub-CB splitting, and Presenter tail handoff. |
| `Presenter` | SwapChain / Queue | existing contract | `CAMetalLayer` drawable acquisition and present encoding on tail CB only (`R-BACK-2.12`). |
| Completion / Finish path | `DirectEncodeQueue` (`src/dxmt9/dxmt9_direct_encode_queue.hpp`) | `owner-published` atomic | Advances `completedSeqId` / `presentCompletedSeqId` in `D9CSharedQueueProgress`, retires `OP_RELEASE_OBJECT` handles (`WireObjectRegistry`) and bulk-pool slots once `lastUsedSeqId <= completedSeqId`. |

---

## 2. Shared-Ring Memory Layout, Framing, and Lifecycle

### 2.1 Memory Regions & Dual Reclamation (`R-BACK-45.7`, `R-BACK-45.15`)

| Region | Size & Mapping | Producer / Consumer Access | Reclamation Authority |
|---|---|---|---|
| **Control Page** | 4 KiB, fixed low-4GB mapping | Line 0 (PE write): monotonic 64-bit `tail`, producer epoch. Line 1 (Unix write): monotonic 64-bit `head`, `consumerState` (`ACTIVE`/`SLEEPING`), `D9CSharedQueueProgress` (`completedSeqId`, `failStopOrLost`). | Device teardown. |
| **Hot Opcode Ring** | 2–4 MiB (power-of-two), fixed low-4GB mapping | PE writes contiguous 8-byte aligned packets (`RingPacketHeader` + POD payload); Unix reads once into local scratch. | **Decode-time (`head` advance)** immediately after `DirectMetalEncoder` finishes copying/decoding the packet. |
| **Bulk Transfer Pool** | 8–16 MiB bounded, `Low4GBBackingBudget` (`include/dxmt9/core_low4gb_backing.hpp`) | PE writes `Draw*UP`, large constant ranges, or staging bytes into an acquired slot; ring packet passes `(poolSlot, generation, offset, size)`. | **GPU waterline (`completedSeqId >= lastUsedSeqId`)** via `DirectWireCompletionRecord`. |
| **Oversized Fallback** | Dynamic synchronous call | Used only when a single payload exceeds bulk-pool slot capacity. | Immediate call completion / GPU waterline. |

### 2.2 Flat Opcode Framing & Forward-Only `OP_WRAP` (`R-BACK-45.16`)

```cpp
// 8-byte aligned little-endian POD packet prefix in the Hot Opcode Ring.
struct RingPacketHeader {
  uint16_t opcode;    // D9C_COMMAND_RECORD_* or ring control opcode
  uint16_t flags;     // packet flags (e.g. FULL_SNAPSHOT, inline sections)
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
   (`src/d3d9/device_c_chunk_schema.hpp`) and `{kind, objectId, generation}` in
   `WireObjectRegistry`, and encode solely from that private copy.

---

## 3. Complete Opcode Routing Table (`R-BACK-45.4`)

Every opcode executes natively inside `DirectMetalEncoder` on the Encode thread:

| Opcode (`include/dxmt9/device_c.h` + Ring Control) | Encode-Thread Action | Render Pass Interaction |
|---|---|---|
| `OP_WRAP` (ring control) | Verify `byteSize == ringSize - offset`; advance `head` to ring wrap boundary. | None. |
| `OP_BUFFER_REBIND` (ring control) | Update worker-owned stream/index backing mapping for `{objectId, generation}` in `DirectEncodeState`; mark `Streams`/`IndexBuffer` dirty if bound. | Does **not** open or close a render pass. |
| `OP_RELEASE_OBJECT` (ring control) | Schedule deferred `WireObjectRegistry` / wrapper release keyed on current `seqId` waterline (or immediate release if `lastUsedSeqId <= completedSeqId`). | None. |
| `D9C_COMMAND_RECORD_APPLY_STATE` (28) | Apply sparse canonical state sections directly to `DirectEncodeState`; set matching dirty bits. | Does **not** open or close a render pass. |
| `D9C_COMMAND_RECORD_SET_{VS,PS}_CONST_{F,I,B}` (14–19) | `memcpy` payload (or copy from Bulk Transfer Pool slice) into `DirectEncodeState` register file; mark stage bank dirty and expand `[minReg, maxReg)`. | Does **not** open or close a render pass. |
| `D9C_COMMAND_RECORD_DRAW_PRIMITIVE` (1), `DRAW_INDEXED_PRIMITIVE` (2) | Apply inline sparse state & optional const deltas; run hazard/attachment check; lazily open pass (folding `PendingClearState` if eligible); flush dirty Metal bindings; issue draw (`TriangleFan` decomposes inline into transient index ring). | Opens/continues active render pass; may close and reopen on RT/DS change or RAW hazard. |
| `D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP` (3), `DRAW_INDEXED_PRIMITIVE_UP` (4) | Apply inline sparse state/consts; read UP vertex/index spans from Bulk Transfer Pool slice (or inline tail) into transient GPU slice; open/continue pass; flush dirty bindings; issue draw; restore dirty stream-0/IB bits per D3D9 UP rules. | Same as indexed/non-indexed draw. |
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
  `MTLRenderCommandEncoder` opens (because Metal resets per-encoder bindings).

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

### 4.2 Full-Snapshot Wire Flag Compatibility

If a debug/stress run sets `D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT`, the
decoder applies every present section identically through the same delta
applier, setting the matching dirty bits without a separate code path.

---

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
- Per-draw diagnostic hooks (geometry dumps, debug groups, detailed phase
  timers) must live behind cold out-of-line helpers gated by the entry flag.

---

## 8. Verification Mapping (`R-VERIF-1.5`–`1.8`, `R-BACK-45.14`)

| Evidence Layer | Artifact / evidence role | Requirements Covered | Explicit Scope / Exclusions |
|---|---|---|---|
| **1a. Formal TLA+ (Shared-Ring Transport)** | Planned `specs/verification/tla/SharedRingTransport.tla` + negative controls (`lost-wakeup`, `ring-overwrite`, `premature-bulk-reclaim`, `premature-release`, `split-wrap`) | `R-BACK-45.5`–`45.7`, `R-BACK-45.15`–`45.18`, `R-VERIF-2.26` | Proves monotonic `head`/`tail` safety, forward-only `OP_WRAP`, `ACTIVE`/`SLEEPING` doorbell lost-wakeup freedom, back-pressure liveness, stream-ordered `OP_BUFFER_REBIND` / deferred `Release`, dual reclamation, and fail-stop drain. **Does not prove** C++ memory-order lowering on ARM64/x86_64 or Metal behavior. |
| **1b. Formal TLA+ (Baseline Lifecycle & State Refinement)** | `specs/verification/tla/DirectWireEncodeLifecycle.tla` and `DirectWireStateRefinement.tla` + counterexample configs | `R-BACK-45.5`–`45.12`, `R-VERIF-1.5` | Existing bounded lifecycle, dirty-bitmask, pending-clear, and O(1) hazard proofs. |
| **2. Model-to-Code Binding & Native Tests** | Shared pure predicates (`src/dxmt9/dxmt9_direct_wire_predicates.hpp`) + `dxmt9-direct-wire-encode-spec` + wraparound, TOCTOU concurrent-mutation, and fuzz tests | `R-BACK-45.2`–`45.4`, `R-BACK-45.8`–`45.13`, `R-BACK-45.16`–`45.18`, `R-VERIF-1.6` | Verifies copy-once validation, `OP_WRAP`, zero `ChunkSlot`/Replay activity, zero warm-path heap alloc, and disabled-observer cleanliness. |
| **3. Deterministic GPU Oracle** | `shader_runner_dxmt9` corpus (FFP, SM2/3, UP, `TriangleFan`, partial/aspect Clear, MSAA, queries, surface ops) + captured-scene pixel/readback parity vs serial D3D9 oracle | `R-BACK-45.1`, `R-BACK-45.4`, `R-BACK-45.9`–`45.12`, `R-VERIF-1.7` | Proves concrete shader ABI, constant offsets, Metal bindings, and exact pixel parity on Apple Silicon Metal. |
| **4. Wild Correctness & Boundary Benchmarks** | Supervised no-gputrace runs + matched ABBA observer-off comparisons + boundary-isolated B1/B2/B3 probes (`docs/research/boundary-benchmarks.md`) on 3DMark05, 3DMark06, SFIV, and S.T.A.L.K.E.R. CoP | `R-BACK-45.1`, `R-BACK-45.14`, `R-BENCH-2.3`–`2.5`, `R-VERIF-1.8` | Final promotion gate: zero GPU errors, clean visuals, reduced bridge/copy CPU overhead, and non-regressing or improved FPS. |
