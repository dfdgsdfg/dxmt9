---
type: "Spec Requirements"
title: "Backend Pass Lowering Requirements (Conservative / TBDR)"
description: "Dual-mode pass lowering contracts (Conservative DRAM-persistent baseline/oracle vs TBDR Apple Silicon fast path) over the single Metal 4 DirectWireEncode backend (R-BACK-46.x)."
tags: [specs, backend, pass-lowering, conservative, tbdr, metal4, requirements]
---

# Backend Pass Lowering Requirements (`Conservative` / `TBDR`)

`dxmt9` executes over one Metal 4 DirectWireEncode backend (`R-BACK-45.1`).
Because D3D9 has no explicit API-level render-pass or subpass graph, render-pass
formation and tile-memory optimization are split into a **shared single-pass
base layer** and **two lowering policies** over a shared pass-graph
representation (`ChunkPassDag` and cross-chunk / cross-frame liveness):

- **`Conservative`**: DRAM-persistent attachment model in strict D3D9 stream
  order with portable fragment shading. Serves both as the **TBDR A/B benchmark
  control** and as the **differential GPU oracle / per-pass fail-closed
  baseline** for all cross-pass, tile-memory, MSAA-discard, aspect-pruning,
  read-only-DS, hoist, subpass-fusion, and tile-FFP optimizations.
- **`TBDR`**: Apple Silicon tile-based deferred rendering fast path composing
  proven load/store elision, MSAA discard-on-resolve, unused-aspect pruning,
  `Memoryless` allocation/promotion, exact read-only DS classification,
  hazard-free pass hoisting, Metal 4 on-chip subpass fusion, and (when
  qualified) tile-shader FFP.

Compatibility scope: Windows D3D9 rendering parity (`R-BACK-1.1`–`R-BACK-1.4`),
Apple Silicon Metal 4 TBDR execution (`R-ARCH-8.7`), and bounded formal
refinement (`R-VERIF-1.5`–`1.8`).

---

## 1. Single Backend, Shared Base Layer, and Dual Lowering Policies

- **R-BACK-46.1 (Single Metal 4 backend with shared single-pass base)**
  `Conservative` and `TBDR` must share one Metal 4 DirectWireEncode execution
  stack (`MTL4CommandQueue`, `MTL4ArgumentTable`, `MTLResidencySet`, base
  `CbHazardTracker` stage-barrier tracking, completion waterline, presenter,
  and deterministic mid-chunk sub-CB splitting under `R-BACK-2.29`–`2.34`) and
  one single-pass translation base:
  1. canonical pass partitioning (consecutive draws sharing identical bound
     `(RT[0..3], DS)` with zero active-pass RAW texture-alias hazards share one
     `MTL4RenderCommandEncoder` under `R-BACK-2.4` and `R-BACK-45.11`), and
  2. lazy render-pass open with eligible full-surface `PendingClearState`
     load-action fusion (`R-BACK-2.5`, `R-BACK-45.10`).
  The backend must not fork parallel command-buffer, resource-lifetime, or
  draw-encoding stacks to separate `Conservative` and `TBDR`.

- **R-BACK-46.2 (Shared deterministic pass-graph contract)**
  Policy-divergent lowering decisions must consume an explicit, deterministic
  pass-graph representation (`ChunkPassDag`, per-pass attachment/sample/clear
  descriptors, and cross-frame transient metadata) derived strictly from the
  single-read local packet stream (`R-BACK-2.9`, `R-BACK-45.8`). Policy
  selection must not alter D3D9 logical state semantics or depend on wallclock
  time or non-deterministic GPU progress (`R-BACK-2.31`).

---

## 2. `Conservative` Lowering Contract (DRAM-Persistent Control & Oracle)

- **R-BACK-46.3 (`Conservative` DRAM-persistent pass semantics)**
  `Conservative` lowering implements the **DRAM-persistent attachment model**
  across canonical RT/DS-change and active-pass RAW-hazard boundaries (retaining
  the `R-BACK-46.1` shared base layer) by enforcing **all** of the following:
  1. **Color & MSAA Load/Store Preservation:** Non-cleared loads must use
     `MTLLoadActionLoad`. Stores must use `MTLStoreActionStore` for non-MSAA
     attachments and `MTLStoreActionStoreAndMultisampleResolve` for resolved
     MSAA attachments (never `MTLStoreActionDontCare` and never discard-only
     `MTLStoreActionMultisampleResolve`).
  2. **Swap-Effect-Scoped Post-Present Discard:** `MTLLoadActionDontCare` on a
     swapchain back buffer after `Present` is permitted only when
     `D3DSWAPEFFECT_DISCARD` applies (`R-BACK-6.3`); `D3DSWAPEFFECT_COPY`,
     `D3DSWAPEFFECT_FLIP`, and all non-back-buffer attachments must preserve
     prior contents via `MTLLoadActionLoad` unless explicitly full-cleared.
  3. **Full Combined Depth/Stencil Aspect Preservation:** Whenever a combined
     depth-stencil surface (e.g., `D24S8`) is bound, both depth and stencil
     aspects must remain attached with `Load`/`Store` preservation (unless
     explicitly full-cleared on that aspect); unused depth or stencil aspect
     omission is forbidden.
  4. **Persistent `Private` Backing:** Render targets, depth-stencil surfaces,
     and MSAA attachments must allocate in `Private` (DRAM-backed) storage;
     `MTLStorageModeMemoryless` allocation is forbidden.
  5. **Strict Stream Order & Separate Encoders:** Passes must execute strictly
     in D3D9 stream order with no cross-pass hoisting and no on-chip subpass
     fusion; consecutive producer→consumer passes must close the producer
     `MTL4RenderCommandEncoder` and open a separate consumer encoder.
  6. **Conservative Depth/Stencil Hazard Classification:** Any bound
     depth-stencil attachment must be treated conservatively as written for
     cross-pass hazard tracking; read-only DS and stencil-write-mask WAW
     barrier relaxations must be disabled.
  7. **Portable Fragment Shading Only:** Tile-shader FFP (`R-BACK-13.*`) must
     remain disabled; all FFP rendering executes via the portable fragment
     path.

- **R-BACK-46.4 (Per-pass fail-closed fallback to `Conservative`)**
  Whenever a `TBDR` optimization stage cannot prove every safety precondition
  for a pass, attachment, or pass chain, the backend must fail closed to the
  corresponding `Conservative` (`R-BACK-46.3`) behavior for the affected pass
  or attachment without aborting the frame, corrupting adjacent passes, or
  leaking partial tile/state rewrites.
  An early rejection of speculative replay must preserve the original
  island boundaries and serial record cursor. It must not admit a new
  reordered suffix, drop a query, or consume a shared-ring lease.

---

## 3. `TBDR` Lowering Contract (Apple Silicon Fast Path)

- **R-BACK-46.5 (Proven load/store elision, MSAA discard-resolve, and aspect pruning)**
  `TBDR` lowering may relax `R-BACK-46.3` items 1 and 3—substituting
  `MTLStoreActionDontCare`, using discard-only `MTLStoreActionMultisampleResolve`
  when MSAA samples are dead after resolve, or omitting unused depth/stencil
  aspects (`R-BACK-2.6`, `R-BACK-45.11`)—only when static intra-chunk
  (`ChunkPassDag`, `predictEagerDsDiscardWithStatus`), cross-chunk, or
  cross-frame (`CrossFrameTransientLedger`) liveness proves no subsequent load,
  sample, partial clear, surface op, readback, multi-pass MSAA reuse, or
  present can observe the discarded tile or aspect contents.
  A compatible draw in a queued chunk can require a reload at any intervening
  chunk boundary, even if the queue initially permits carry. A later clear
  cannot justify a discard before this draw. The same rule applies to a
  possible query visibility split and to a record limit shifted by a
  handled query. Resolve an `Unknown` store only for the same physical
  encoder and attachment. A planned close may use a fresh proof of a full
  overwrite before any read. An unresolved external close must store.
  Count each actual discard only once across all chunks of a pass.
  A fallback scan must preserve a possible reload when a draw changes
  sRGB write mode or samples any open attachment. Reopen for a newly
  required aspect omitted from this encoder only if the bound format
  provides it. A stencil test on a depth-only format must not cause a
  depth reload.

- **R-BACK-46.6 (`Memoryless` storage allocation and mandatory promotion)**
  `TBDR` lowering may relax `R-BACK-46.3` item 4 by backing strictly transient
  attachments with `MTLStorageModeMemoryless` only while every access uses
  `MTLLoadActionClear` or `MTLLoadActionDontCare` with `MTLStoreActionDontCare`
  (or `MTLStoreActionMultisampleResolve` for transient MSAA color targets).
  Before any pass requires `MTLLoadActionLoad`, `MTLStoreActionStore`,
  `MTLStoreActionStoreAndMultisampleResolve`, texture sampling, readback, or
  cross-pass persistence, the backend must promote the attachment to `Private`
  storage and register residency before opening the pass.

- **R-BACK-46.7 (Hazard-free pass hoisting and exact read-only DS classification)**
  `TBDR` lowering may relax `R-BACK-46.3` items 5 and 6 only under exact
  canonical resource proofs (`R-BACK-2.28`):
  1. **Hazard-free pass scheduling (`dxmt9_tbdr_pass_scheduler.hpp`, subsuming `planShadowPassHoist`):**
     A pass may be reordered ahead of an earlier pass only when reordered
     record segments strictly partition the chunk range, no in-stream upload
     sits inside the reordered span, RAW/WAR/WAW/opaque hazards across every
     inverted pair are all zero, post-chunk logical D3D9 `DirectEncodeState`
     matches stream-order execution identically, and islands referencing UMA
     constant banks or shared `UMA_UP` slices satisfy atomic single-CB
     retirement (`midChunkPolicy == Off`, live UMA ring, no in-order upload).
  2. **Read-only DS hazard classification (`drawWritesStencil`):** A pass may
     classify a bound depth-stencil surface as read-only (omitting WAW
     barriers) only when depth writes are disabled and either
     `stencilWriteMask == 0` or every enabled front/back stencil operation is
     `Keep`.

- **R-BACK-46.8 (Metal 4 TBDR subpass fusion and tile-FFP preconditions)**
  `TBDR` lowering may relax `R-BACK-46.3` items 5 and 7 as follows:
  1. **Metal 4 subpass fusion:** Fusing a producer→consumer pass chain into one
     `MTL4RenderCommandEncoder` via `supportColorAttachmentMapping`,
     `MTL4LogicalToPhysicalColorAttachmentMappingStateInherited`,
     `setColorAttachmentMap:`, and fragment `[[color(k)]]` tile-input lowering
     is permitted only when (a) the consumer reads the producer RT strictly 1:1
     pixel-aligned, (b) every elided intermediate RT is dead after the consumer
     (`~liveAfterConsumer`), (c) total physical color attachments remain within
     the Metal 4 physical slot budget (`<= 4` for D3D9 MRT), and (d) the active
     shader backend (`emitSsaIrToMetallib` or `emitRuntimeMsl`) succeeds in
     lowering the fused sampler to `[[color(k)]]` (failing closed per
     `R-BACK-46.4` otherwise).
     A scope active at entry must receive the passing samples of every
     fused user draw exactly once, including when BEGIN and END are in
     different chunks. See `R-CORE-8.2(a)`.
  2. **Tile-shader FFP:** Permitted only under `TBDR` when every `R-BACK-13.1`–`13.8`
     correctness and coverage-preservation gate is satisfied; otherwise fails
     closed to portable fragment FFP.

---

## 4. Differential Oracle & Qualification

- **R-BACK-46.9 (`Conservative` vs `TBDR` differential parity, scope, and observability)**
  Every valid D3D9 workload lowered under `TBDR` must produce rendered output
  equivalent to `Conservative` lowering within `R-BACK-1.1` precision limits.
  Both modes must be deterministically selectable for:
  1. **Differential GPU oracle verification (`R-VERIF-1.7`):** Isolates any
     correctness divergence introduced by `R-BACK-46.5`–`46.8` (while
     single-pass base semantics shared under `R-BACK-46.1` remain verified
     independently by `DirectWireEncode` TLA+ models, native tests, and
     reference `shader_runner_dxmt9` readbacks).
  2. **Matched A/B performance benchmarking (`R-BENCH-2.3`–`2.5`, `R-ARCH-8.7`):**
     Measures pure TBDR tile/bandwidth/pass-scheduling gain across Apple Silicon
     generations under identical single-pass encoding, ring transport, and
     sub-CB settings.
  Every active `TBDR` lowering stage must remain backed by a bounded TLA+
  safety model with expected negative counterexample controls
  (`R-VERIF-1.5`–`1.6`).

---

## Formal Verification Contracts (`R-VERIF-12`)

Relocated from `specs/verification/formal-proofs/` (`§12`) per `R-VERIF-41.1`
(legacy IDs preserved unchanged).

Traceability: `src/dxmt9/metal/dxmt9_pass_store_elision.hpp`,
`src/dxmt9/metal/dxmt9_chunk_pass_dag.hpp`,
`src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp`,
`src/dxmt9/metal/dxmt9_cross_frame_elision.hpp`,
`formal/lean/Dxmt9Pass/`,
`formal/tla/direct_wire/PassStoreElisionRefinement.tla`,
`formal/tla/direct_wire/PassElisionRulesRefinement.tla`,
`formal/tla/direct_wire/ChunkPassDagRefinement.tla`,
`formal/tla/direct_wire/CrossChunkRenderGraph.tla`,
`formal/tla/direct_wire/TbdrBarrierLiveness.tla`,
`formal/tla/direct_wire/TbdrPassReorderAndSubpassFusion.tla`,
`formal/tla/direct_wire/TbdrPassScheduleRefinement.tla`,
`formal/tla/direct_wire/MultiSubpassTbdrFusion.tla`.

- **R-VERIF-12.1 (Pass load/store and clear elision soundness)**:
  `DontCare` store action is permitted ONLY when the attachment aspect is dead;
  `DontCare` load action is permitted ONLY when the current pass performs an
  unclipped full overwrite before reading that aspect; color-attachment
  stripping, unwritten-stencil elision, dead-clear culling, and dead-draw
  skipping MUST preserve both observable attachment memory and active occlusion
  sample counts (`pass_elision_refines_serial_semantics`).
- **R-VERIF-12.2 (TBDR pass reordering, hoisting, and subpass fusion safety)**:
  For arbitrary chunk pass DAGs, reordering or hoisting a pass MUST preserve all
  RAW/WAR/WAW edges (`hoist_preserves_dependency_order`), and multi-subpass TBDR
  fusion MUST fuse only eligible 1:1 tile-local intermediate consumers without
  eliding a store needed by external reads or presents.
- **R-VERIF-12.3 (Explicit Metal 4 barrier coverage)**:
  In `TbdrBarrierTracker`, every cross-pass RAW/WAR/WAW hazard on untracked
  resources MUST emit an explicit barrier covering producer and consumer stages
  before the conflicting read/write executes (`barrier_covers_all_hazards`).
- **F-BACK-46.10 (In-pass mid-pass clear refinement & DAG-encoder lockstep)**:
  `ChunkPassDag` and `DirectMetalEncoder` MUST consume the single Lean-extracted
  `decideClearLoweringAction` and `canEmitInPassClearGuard` kernels
  (`Dxmt9Semantics.TbdrPassKernelSemantics`, `InPassClearRefinement.tla`).
  Mid-pass clears that do not overwrite every live aspect of an open TBDR pass
  MAY execute as fullscreen/scissor triangle clear draws inside the already-open
  `MTL4RenderCommandEncoder` only when fused subpasses and active occlusion
  queries are inactive, every requested aspect is physically attached with
  matching extent, no Rule-H stripped color or unwritten-stencil-elided conflict
  exists, no read-only DS conflict exists, and MRT sRGB modes are uniform.
  In-pass clear draws MUST invalidate every clobbered dynamic encoder state
  and binding-shadow slot (`Pipeline`, `DepthStencil`, `StencilRef`,
  `CullRasterizer`, `Viewport`, `Scissor`, and `PsConstF`/`FfpPs` when `fsTable`
  slot 0 is touched), mark `activePassWroteStencil_` when clearing stencil, and
  emit `MPC` carrying exact `fullCov` into `TbdrLoweringTrace` certified by
  `Dxmt9TbdrValidator.LoweringValidator`.
- **F-BACK-46.11 (Cross-Present lookahead full-clear liveness & covering-rect equivalence)**:
  `clearCoversFullAttachment` MUST treat an explicit `pRects` entry whose
  viewport- and scissor-clipped extent covers the entire attachment identically
  to `rectCount == 0`. `ChunkPassDag::build` MUST save/restore
  `st.pendingClear` on lookahead failure and flush any remaining lookahead
  `PendingClear` at the tail of `lookaheadChunks` before backward liveness so
  cross-`Present` full clears kill dead depth/stencil stores while preserving
  strict `R1`/`F1` soundness (zero speculative discard when lookahead is absent
  or partial; `CrossChunkRenderGraph.tla`).
- **F-BACK-46.12 (Untrusted TBDR Pass Scheduler & Certified Safety Boundary)**:
  Traces to `R-BACK-46.4`, `R-BACK-46.7`, `R-BACK-46.8`, `R-VERIF-12.2`.
  Pass scheduling in `src/dxmt9/metal/tbdr/dxmt9_tbdr_pass_scheduler.hpp` MUST
  enforce a strict unidirectional trust boundary: an untrusted heuristic
  proposal (`proposeTbdrPassSchedule`: shadow hoisting, same-target
  `(RT[0..3], DS, srgbWriteEnable)` clustering, and producer→consumer
  adjacency for subpass fusion) feeds the Certified Safety Boundary
  (`certifyPassSchedule`), which consumes Lean-extracted total kernels
  (`tbdrAllowIslandSchedule`, `tbdrCanCoalesceScheduledPair`,
  `tbdrFinalizeGroupStoreHints`) and independent bijection plus zero
  RAW/WAR/WAW/opaque verification (`verifyPassReorderSafety` ↔
  `Dxmt9TbdrValidator.ReorderValidator`, bounded temporal model
  `TbdrPassScheduleRefinement.tla`) before emitting `CertifiedPassSchedule` to
  `DirectMetalEncoder`.
  1. Any uncertified proposal, policy violation, or non-permutation MUST fail
     closed to the identity schedule with zero reorder counters.
  2. Coalesced physical pass groups MUST contiguously partition `[0, n)` with a
     1:1 `CertifiedPhysicalPassGroup`↔`MTL4RenderCommandEncoder` bijection,
     strictly increasing original indices inside each group, identical
     `(RT[0..3], DS, srgbWriteEnable)`, zero mid-group clears, zero self-RAW
     feedback hazards, and no fusion-edge crossing inside a multi-pass group.
  3. Group `PassDagHints` MUST union `colorWrittenMask`, `passUsesDepth`,
     `passUsesStencil`, `passWritesDepth`, `passWritesStencil`,
     `readsAllTextures`, `hasVertexSampledTex`, and `sampledTexIds` across all
     members (overflowing to `readsAllTextures = true`), and MUST take
     `colorDiscardMask`, `dsDiscardMask`, `deferColorStoreMask`, `deferDsStore`,
     and `openAtChunkEnd` strictly from the group tail, forcing all five to
     `0`/`false` whenever `!groupValid || hasInvertedTail`.
  4. Islands referencing UMA constant banks or shared `UMA_UP` slices may be
     reordered only under atomic single-CB retirement (`midChunkPolicy == Off`,
     bound UMA ring, and no in-order pure-buffer `UploadCommit`).
  Explicit exclusions: Apple Silicon hardware tile-memory internals and
  wall-clock frame-time performance.
