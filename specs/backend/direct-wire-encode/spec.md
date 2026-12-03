---
type: "Spec"
title: "Direct Wire-to-Metal Encode Specification"
description: "Architecture, ownership, wire-to-Metal single-pass state machine, hazard/clear rules, failure boundaries, and verification mapping for R-BACK-45.x."
tags: [specs, backend, direct-wire-encode, spec]
---

# Direct Wire-to-Metal Encode Specification

This specification defines the CPU-first two-stage backend architecture
required by [`requirements.md`](requirements.md) (`R-BACK-45.1`–`R-BACK-45.14`).
It replaces the intermediate Replay worker, secondary unix `D9CDevice` state
machine, `ChunkSlot` SoA materialization, and per-chunk FrameGraph construction
with a single-pass wire decoder directly on the Encode thread.

---

## 1. Architectural Shift and Ownership

### 1.1 Pipeline Comparison

```mermaid
flowchart LR
  subgraph Current["Current 3-stage pipeline (SerialFinalSlotThread)"]
    P1["App / PE Thread\nDeviceState + V2 Wire"] --> B1["Unix Ingress\nvalidate + copy"]
    B1 --> R1["Replay Worker\nD9CDevice replay +\nSnapshot + ChunkSlot SoA"]
    R1 --> E1["Encode Thread\nFrameGraph + DrawRun +\nRe-compare + Metal"]
    E1 --> G1["GPU / Finish"]
  end

  subgraph Direct["Direct Wire-to-Metal pipeline (R-BACK-45.x)"]
    P2["App / PE Thread\nDeviceState + V2 Wire\n(unchanged ABI)"] --> B2["Unix Ingress\nvalidate + capture +\nassign seqId"]
    B2 -->|"Single bounded FIFO\n(ValidatedWireChunk +\nManagedMutationTask)"| E2["Encode Thread\n1-pass wire decode +\nDirty bitmask + Metal"]
    E2 --> G2["GPU / Finish"]
  end
```

### 1.2 Ownership Table

All shared state adheres to the six-class taxonomy in
`specs/backend/producer-concurrency/requirements.md` (`R-BACK-43.4`).

| Component / State | Owner | `R-BACK-43.4` Class | Responsibility |
|---|---|---|---|
| PE `DeviceState` & `PeSemanticBatchOwner` | PE `d3d9.dll` | `producer-owned` | D3D9 COM validation, Windows-visible state, delta V2 wire emission (`include/dxmt9/device_c.h`). Unchanged. |
| `winemetal_dxmt9.dll` bridge | PE bridge | stateless | Single `WINE_UNIX_CALL` per committed chunk (`dxmt9c_device_commit_chunk`). Unchanged. |
| `DirectWireIngress` | Unix provider (`src/d3d9/` + `src/dxmt9/`) | producer call-local + `arena-protected` capture | Bounds-check V2 wire, copy bytes to unix-owned slab, resolve handle table, capture versioned buffer snapshots/leases under `HandleArena::inspect`, allocate `seqId`, enqueue into `DirectEncodeQueue`. |
| `DirectEncodeQueue` | `CommandQueue` (`src/dxmt9/`) | `queue-shared` (bounded ring/FIFO) | Strict submission-order FIFO holding `DirectQueueItem` (`ValidatedWireChunk` or `ManagedMutationTask`), back-pressure against `kMaxQueuedChunks` / byte cap, single drain fence, shutdown/fail-stop broadcast. |
| `DirectEncodeState` | Encode thread (`src/dxmt9/`) | `worker-owned` | Persistent D3D9 effective draw state, flat constant register files (`vsConstF/I/B`, `psConstF/I/B`), dirty bitmasks, constant dirty ranges, `PendingClearState`, active render-pass attachment set, and last-bound encoder generation cache. |
| `DirectMetalEncoder` | Encode thread (`src/dxmt9/`) | `worker-owned` | Single-pass wire interpreter, lazy render-pass open/close, O(1) active-pass hazard checks, transient ring uploads, PSO/DSS lookup, sub-CB splitting, and Presenter tail handoff. |
| `Presenter` | SwapChain / Queue | existing contract | `CAMetalLayer` drawable acquisition and present encoding on chunk tail CB only (`R-BACK-2.12`). |
| `Pool` & `completedSeqId_` | Completion / Finish path | `arena-protected` + `owner-published` atomic | Advances `completedSeqId_` / `presentCompletedSeqId_` on tail CB completion, signals present frame tokens, and reclaims resources/wire slabs/backing leases once `lastUsedSeqId <= completedSeqId`. |

---

## 2. Data Boundaries and Zero-SoA Wire Flow

No `ChunkSlot` SoA arrays (`drawHotStates`, `drawShaderLayouts`, `drawParams`),
no `CanonicalDrawState` copies, no `DrawUniformPayload` hashing, and no
`ReplayOffloadQueue` exist on this lane.

| Boundary | Representation | Ownership Rule |
|---|---|---|
| PE → Unix (`dxmt9c_device_commit_chunk`) | `D9CCommandChunkWireHeader` + record table + handle table + payload arena (POD, pointer-free) | Borrowed only during synchronous ingress; never referenced after ingress returns. |
| Ingress → `DirectEncodeQueue` | `ValidatedWireChunk`: owned byte buffer (recycled from a bounded chunk-slab pool), resolved `Handle` vector indexed identically to `D9CCommandChunkWireHandleEntry[]`, captured `ChunkBufferBindingSnapshot` entries + backing residency leases, `chunkSeqId`, `presentOrdinal`, `hasPresent`, `hasReadback` | Queue owns until Encode finishes and tail CB completes (or fails/drains). |
| `DirectEncodeQueue` → Encode thread | Const view over `ValidatedWireChunk` (`std::span<const std::byte>` + resolved handle table) | Exclusive to Encode thread while encoding; wire slab returned to slab pool after Encode finishes reading (handles/leases remain owned by completion record until `completedSeqId >= chunkSeqId`). |
| Encode thread → Metal | `MTLCommandBuffer` (1..N sub-CBs), `MTLRenderCommandEncoder`, `MTLBlitCommandEncoder`, transient ring slices | Metal owns until tail CB completion advances `completedSeqId`. |

### 2.1 Synchronous Ingress Transaction (`R-BACK-45.5`)

```mermaid
sequenceDiagram
  participant App as App / PE Thread
  participant Ing as DirectWireIngress
  participant Pool as Pool (HandleArena)
  participant Q as DirectEncodeQueue
  participant Enc as Encode Thread
  participant GPU as Metal / Finish

  App->>Ing: dxmt9c_device_commit_chunk(wireBlob)
  Ing->>Ing: 1. Validate header, record bounds, sections, handle indices
  Ing->>Ing: 2. Copy wire bytes into recycled unix slab
  Ing->>Pool: 3. Resolve & retain handles + capture versioned buffer snapshots (shared lock)
  Note over Ing,Pool: Any failure in 1-3 releases locally & returns HRESULT (pre-effect rejection)
  Ing->>Q: 4. Reserve FIFO slot (back-pressure wait if full)
  Ing->>Q: 5. Assign monotonic seqId (+ presentOrdinal if Present) & mark resource seqIds
  Ing->>Q: 6. Push ValidatedWireChunk & wake Encode
  Ing-->>App: S_OK (returns immediately unless Readback/Present-latency wait)

  Q-->>Enc: Dequeue DirectQueueItem in strict FIFO order
  alt ManagedMutationTask
    Enc->>Pool: Apply staged dirty bytes to leased buffer backing
  else ValidatedWireChunk
    Enc->>Enc: Single-pass decode records -> DirectEncodeState -> Metal
    Enc->>GPU: Commit 1..N sub-CBs (Present + completion on tail CB only)
    Enc->>Enc: Return wire byte slab to slab pool
  end
  GPU-->>Q: Tail CB complete -> advance completedSeqId & reclaim handles/leases
```

Key design points:

- **Wire slab recycling**: Raw wire bytes are only needed while the Encode
  thread decodes the chunk. Once the chunk's Metal encoding finishes (before
  GPU execution completes), the raw byte slab returns to a bounded free list so
  warm-path ingress performs zero `malloc`/`free`.
- **Resource lifetime decoupling**: Retained handles and buffer backing
  residency leases move from `ValidatedWireChunk` to the chunk's completion
  record keyed by `chunkSeqId` and are released only when
  `completedSeqId >= chunkSeqId` (`R-BACK-45.7`).
- **Present-latency pacing**: If the chunk carries `D9C_COMMAND_RECORD_PRESENT`,
  present frame-token pacing runs against `presentCompletedSeqId` after ingress
  submission (preserving `R-BACK-2.12`, `R-BACK-6.10`, and `R-ARCH-6.8`).

---

## 3. Complete V2 Opcode Routing Table (`R-BACK-45.4`)

Every opcode defined in `include/dxmt9/device_c.h` executes natively inside the
Encode thread's 1-pass loop (`DirectMetalEncoder::encodeWireChunk`):

| Record Opcode (`include/dxmt9/device_c.h`) | Encode-Thread Action | Render Pass Interaction |
|---|---|---|
| `D9C_COMMAND_RECORD_APPLY_STATE` (28) | Apply sparse canonical state sections directly to `DirectEncodeState`; set matching dirty bits. | Does **not** open or close a render pass. |
| `D9C_COMMAND_RECORD_SET_{VS,PS}_CONST_{F,I,B}` (14–19) | `memcpy` payload range into `DirectEncodeState` register file; mark stage bank dirty and expand `[minReg, maxReg)` dirty range. | Does **not** open or close a render pass. |
| `D9C_COMMAND_RECORD_DRAW_PRIMITIVE` (1), `DRAW_INDEXED_PRIMITIVE` (2) | Apply inline sparse state & optional inline const sections to `DirectEncodeState`; run hazard/attachment check; lazily open pass (folding `PendingClearState` if eligible); flush only dirty Metal bindings; issue draw (`TriangleFan` decomposes inline into transient index ring). | Opens/continues active render pass; may close and reopen on RT/DS change or RAW hazard. |
| `D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP` (3), `DRAW_INDEXED_PRIMITIVE_UP` (4) | Apply inline sparse state/consts; copy UP vertex/index spans into per-frame transient ring buffer; open/continue pass; flush dirty bindings (binding transient slice for stream 0 / index); issue draw; restore dirty stream-0/IB bits if D3D9 semantics clear stream 0 / IB after UP draw. | Same as indexed/non-indexed draw. |
| `D9C_COMMAND_RECORD_CLEAR` (20) | If eligible (full-surface, unclipped/full-viewport, matching active RT/DS aspects, no active un-cleared conflict), coalesce into `PendingClearState`. Otherwise flush any conflicting pending clear and emit immediate clear-pass / clear-quad. | Defers pass open when eligible; closes active pass if clearing an already-drawn attachment. |
| `D9C_COMMAND_RECORD_PRESENT` (21) | Flush pending clear on present source if any; close active render pass; invoke `Presenter` present-tail encoding on the chunk's final command buffer. | Terminates active render pass; final CB only (`R-BACK-2.12`). |
| `D9C_COMMAND_RECORD_STRETCH_RECT` (22), `COLOR_FILL` (23), `UPDATE_TEXTURE` (24), `UPDATE_SURFACE` (25), `RESZ_DEPTH_RESOLVE` (29), `GENERATE_MIPMAPS` (30) | Flush any pending clear affecting src/dst; close active render pass; encode Metal blit / render-stretch / resolve / mipmap op directly. | Barrier: closes active render pass before op. |
| `D9C_COMMAND_RECORD_QUERY_ISSUE` (26) | Stamp query record with current `chunkSeqId` (for `EVENT`/timestamp) or open/close hardware occlusion visibility range on the active/current pass in submission order (`R-CORE-8.2`). | Preserves exact query-cut attachment stores when hardware occlusion is active (`R-BACK-15.8`–`15.9`). |
| `D9C_COMMAND_RECORD_READBACK` (27) | Flush pending clear affecting src; close active render pass; encode blit from src texture to CPU-visible readback destination; commit chunk and signal completion for synchronous producer wait. | Barrier: closes active render pass and forces chunk tail commit. |

Cold synchronous non-chunk state setters (e.g., bootstrap/test calls to
`dxmt9c_device_set_*`) and `Reset` must either serialize through
`DirectEncodeQueue` as ordered items or drain `DirectEncodeQueue` before
mutating `DirectEncodeState` directly when the Encode thread is quiescent.

---

## 4. Delta-Through Dirty-Bitmask State Machine (`R-BACK-45.8`–`45.9`)

### 4.1 Dirty Mask Domains

`DirectEncodeState` separates persistent D3D9 values from two explicit dirty
bitmasks:

- **`stateDirty`**: Bits set when a wire delta mutates a field in
  `DirectEncodeState`.
- **`encoderDirty`**: Bits set to `ALL_ENCODER_BITS` whenever a new
  `MTLRenderCommandEncoder` opens (because Metal resets all per-encoder bindings
  on every new encoder).

At draw time, `effectiveDirty = stateDirty | encoderDirty`. After emitting the
Metal call for a domain, its bit is cleared from both masks.

| Dirty Bit | Triggers | Metal Work Issued Only When Set |
|---|---|---|
| `Pipeline` | VS/PS handle, FVF/VertexDecl, blend/alpha-test/color-write/clip/FFP key RS, active RT formats/sample count | Lookup/bind `MTLRenderPipelineState` (cached pointer compared against `boundPso` before Metal call). |
| `DepthStencil` | Z-enable, Z-write, Z-func, stencil RS | Lookup/bind `MTLDepthStencilState` (skip Metal call if handle equals `boundDss`). |
| `CullRasterizer` | Cull mode, fill mode, depth bias, slope bias, scissor enable | `setCullMode` / `setTriangleFillMode` / `setDepthBias` (only changed sub-fields). |
| `Viewport` | Viewport delta or RT size change | `setViewport`. |
| `Scissor` | Scissor rect or scissor-enable delta | `setScissorRect` (clamped to active RT bounds). |
| `StencilRef` | `D3DRS_STENCILREF` | `setStencilReferenceValue`. |
| `BlendFactor` | `D3DRS_BLENDFACTOR` | `setBlendColorRed:green:blue:alpha:`. |
| `RenderTargets` | RT[0..3] or DS surface binding | Triggers pass close + lazy reopen on next draw. |
| `Streams` (16-bit mask) | `SetStreamSource` / freq / UP draw | Bind only dirty stream slots consumed by the active vertex layout (using `ChunkBufferBindingSnapshot` for versioned buffers). |
| `IndexBuffer` | `SetIndices` / UP draw | Resolve active index buffer handle + captured snapshot (no Metal call until `drawIndexedPrimitives`). |
| `Textures` (bitmask) | `SetTexture` per stage | Bind only dirty stages actually sampled by the active PS/VS/FFP shader. |
| `Samplers` (bitmask) | `SetSamplerState` per stage | Lookup/bind `MTLSamplerState` only for dirty active stages. |
| `VsConstF/I/B`, `PsConstF/I/B` | `SET_*_CONST_*` or inline sparse consts | Upload only when the active programmable shader consumes that bank; upload `[0, maxActiveReg)` or dirty slice into transient ring and issue `setVertexBufferOffset` / `setFragmentBufferOffset` (or `set*Bytes` when `<= 4096 B` and eligible). |
| `FfpVs`, `FfpPs`, `DrawVolatile` | Transform/light/material/TSS/fog/alpha-ref/half-pixel deltas | Build directly into transient slice (or `set*Bytes` for `<= 64 B` volatile) **only when FFP or volatile state is active and dirty**. |

### 4.2 Full-Snapshot Wire Flag Compatibility

If a debug/stress run sets `D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT`
(`DXMT9_PE_DRAW_FULL_SNAPSHOT=1`), the wire decoder applies every present
section identically through the same delta applier, setting the corresponding
dirty bits. No separate code path is required.

---

## 5. Lazy Render Pass, Pending Clear Fusion, and O(1) Hazard Rules

### 5.1 State Machine (`R-BACK-45.10`–`45.11`)

```mermaid
stateDiagram-v2
  [*] --> Idle
  Idle --> PendingClear: Eligible full Clear (records color/depth/stencil load values)
  PendingClear --> PendingClear: Compatible Clear on same attachments (merges aspect masks)
  PendingClear --> PassOpen: Draw on same attachments (opens pass with MTLLoadActionClear)
  PendingClear --> Idle: Barrier / RT switch / chunk end (flushes minimal clear-only pass)
  Idle --> PassOpen: Draw (opens pass with MTLLoadActionLoad / DontCare if proven)
  PassOpen --> PassOpen: Draw with same RT/DS and no RAW hazard
  PassOpen --> Idle: RT/DS change, RAW texture alias hazard, Barrier, or Sub-CB split (ends encoder)
  PassOpen --> PendingClear: Eligible full Clear after closing active pass
```

### 5.2 Pending Clear Eligibility Predicate (Shared Pure Function)

A `D9C_COMMAND_RECORD_CLEAR` record is eligible for `PendingClearState` fusion
iff **all** of the following hold (implemented as a pure C++ function shared
with TLA+ model-to-code tests under `R-VERIF-1.6`):

1. `rectCount == 0` (no explicit partial clear rectangles).
2. Scissor test is disabled, or the active scissor rect covers the entire
   bound render-target/depth-stencil extent.
3. Viewport covers the full attachment extent (or clear semantics match
   full-attachment clear per D3D9 rules).
4. Requested clear flags (`TARGET`, `ZBUFFER`, `STENCIL`) apply only to
   currently bound, backing-present attachments (respecting texture-backed
   NullRt aliases per `R-BACK-15.19` and rejecting storage-free null targets).
5. If a render pass is currently open on the same attachments, the active pass
   is closed first (`endEncoding`) before recording the new pending clear
   (avoiding mid-pass overwrite of earlier draws' pending store unless the new
   clear overwrites the full aspect).
6. Partial-aspect depth/stencil clears on combined `D24S8` surfaces set
   `MTLLoadActionClear` only on the cleared aspect and `MTLLoadActionLoad` on
   the untouched aspect.

### 5.3 O(1) Active-Pass Hazard Check

When a render pass opens, `DirectMetalEncoder` records a fixed array of at most
5 canonical owning texture handles (`activeWriteTextures[5]`: up to 4 color
RTs + 1 depth-stencil, resolved from surface handle to owning `MTLTexture`
identity so mip/slice/subresource aliases match).

Before emitting a draw:

1. If `RenderTargets` is dirty and the resolved `(RT[0..3], DS)` tuple differs
   from the open pass's tuple → close active pass.
2. For each active texture stage bound by the current shader (checking only
   newly dirty stages while the pass stays open, or all active stages when
   re-validating): if `owningTexture(stage) ∈ activeWriteTextures` → close
   active pass (RAW hazard, `R-BACK-1.3`).
3. If the pass closed and `MidChunkCommitPolicy::PerRenderPass` is active with
   `subCbCount < cap` (`R-BACK-2.33`–`2.34`), commit the current sub-CB and
   start the next sub-CB under the same `chunkSeqId`.

---

## 6. Failure, Drain, and Reset Semantics (`R-BACK-45.12`)

| Failure / Boundary | Timing | Required Behavior |
|---|---|---|
| Malformed wire header, out-of-bounds offset, stale/unknown handle, missing required versioned buffer snapshot | Synchronous ingress (before FIFO push) | Release all locally retained handles and leases; do not advance `seqId` or enqueue; return `D3DERR_INVALIDCALL` / error HRESULT. Device remains healthy. |
| Queue shutdown or fail-stop observed during ingress back-pressure wait | Synchronous ingress | Abort enqueue cleanly without mutating queue state; return `D3DERR_DEVICELOST` / fail-stop HRESULT. |
| Unrecoverable Metal encoder-open failure (`newRenderCommandEncoder` returns nil) or submission failure **before** any sub-CB for the chunk has been committed | Encode thread (pre-commit) | Do not report inline completion; release pending resources after draining any earlier chunk's in-flight work; mark queue fail-stop and wake all waiters. |
| Unrecoverable failure **after** 1..K prefix sub-CBs of the chunk have already been committed | Encode thread (post-effect) | Allocate/commit an empty same-queue fence CB (or wait for the last committed sub-CB completion) to drain the committed prefix before releasing chunk handles/leases; do **not** submit the failed tail; do **not** report inline success; transition queue to fail-stop and wake all waiters (`H556`/`H558` invariant). |
| Device `Reset` / shutdown | Producer thread | Flush pending PE recorder, push/wait on single `DirectEncodeQueue` drain fence + GPU `completedSeqId` quiescence, then reset `DirectEncodeState` and `PendingClearState` while Encode thread is idle. |

---

## 7. Hot-Path Observer Contract (`R-BACK-45.13`)

- All performance counters and signposts inside `DirectMetalEncoder` must read
  one chunk-entry cached boolean (`const bool countersEnabled`,
  `const bool signpostsEnabled`).
- When disabled, `encodeWireChunk` and its draw-issue helper must execute zero
  `os_signpost` calls, zero `steady_clock::now()` reads, zero atomic increments,
  and zero diagnostic struct constructions.
- Per-draw diagnostic hooks (geometry dumps, per-draw debug groups, detailed
  phase timers) must live behind cold out-of-line helpers entered only when
  their chunk-entry cached gate is true.

---

## 8. Verification Mapping (`R-VERIF-1.5`–`1.8`, `R-BACK-45.14`)

Because this lane changes execution topology, state-shadow ownership, lazy
clear/pass boundaries, and resource-lease retirement, formal refinement is
**required** as the first correctness layer (`R-VERIF-1.5`).

| Evidence Layer | Artifact (Planned) | Requirements Covered | Explicit Scope / Exclusions |
|---|---|---|---|
| **1. Formal TLA+ (Lifecycle & Ordering)** | `specs/verification/tla/DirectWireEncodeLifecycle.tla` + counterexample configs (`premature-slab-reuse`, `mutation-reorder`, `post-effect-skip-drain`, `stale-snapshot`) | `R-BACK-45.5`–`45.7`, `R-BACK-45.12`, `R-VERIF-1.5` | Proves FIFO ordering of chunks + Managed mutations, pre-effect rejection, monotonic `seqId`/present completion, slab/lease retirement safety, post-effect prefix drain, and liveness under weak fairness. **Does not prove** C++ memory order, shader ABI bytes, or Metal driver behavior. |
| **2. Formal TLA+ (State & Clear Refinement)** | `specs/verification/tla/DirectWireStateRefinement.tla` + counterexample configs (`missing-reopen-dirty`, `lost-pending-clear`, `missed-raw-hazard`) | `R-BACK-45.8`–`45.11`, `R-VERIF-1.5` | Proves that dirty-bitmask filtering + encoder-boundary re-emission + pending-clear coalescing + O(1) active-pass hazard splitting refine serial D3D9 draw semantics over `A -> B -> A` state generations, multi-aspect clears, and aliased RT→Texture reads. **Does not prove** pixel values or floating-point precision. |
| **3. Model-to-Code Binding & Native Tests** | Shared pure predicates (`dxmt9_direct_wire_predicates.hpp`) + `dxmt9-direct-wire-encode-spec` (truth tables, fake Metal backend, allocation-count test, observer-disabled disassembly/source audit); optionally reinforced by offline Ephyra coverage-guided differential PBT (`R-VERIF-8.1`–`8.6`) graduating minimized counterexamples into `tests/native/` | `R-BACK-45.2`–`45.4`, `R-BACK-45.8`–`45.13`, `R-VERIF-1.6`, `R-VERIF-8.3` | Binds C++ predicates directly to modeled transitions; verifies all 20 V2 opcodes, zero `ChunkSlot`/Replay activity, warm-path zero heap alloc, and disabled-observer cleanliness. Ephyra campaigns are optional discovery aids and do not replace TLA+ or GPU readback. |
| **4. Deterministic GPU Oracle** | `shader_runner_dxmt9` corpus (FFP, SM2/3, UP, `TriangleFan`, partial/aspect Clear, MSAA, queries, surface ops) + same-input captured-scene pixel/readback parity vs `SerialFinalSlotThread` | `R-BACK-45.1`, `R-BACK-45.4`, `R-BACK-45.9`–`45.12`, `R-VERIF-1.7` | Proves concrete shader ABI bytes, constant upload offsets, Metal API bindings, resource contents, and exact pixel parity on Apple Silicon Metal. |
| **5. Wild Correctness & Performance Gate** | Supervised no-gputrace runs + matched ABBA observer-off comparisons on 3DMark05 GT1/GT2/GT3, 3DMark06, SFIV, and S.T.A.L.K.E.R. CoP Day | `R-BACK-45.1`, `R-BACK-45.14`, `R-BACK-42.8`, `R-BENCH-2.3`–`2.5`, `R-VERIF-1.8` | Final integration and promotion gate: zero GPU errors, clean visuals, preserved bridge-op budget, and end-to-end CPU/FPS improvement across target workloads. |
