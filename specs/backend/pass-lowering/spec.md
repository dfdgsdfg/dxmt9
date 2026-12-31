---
type: "Spec"
title: "Backend Pass Lowering Specification (Conservative / TBDR)"
description: "First-principles architecture, shared base vs Conservative/TBDR policy boundary, fail-closed matrix, and verification mapping over the single Metal 4 backend."
tags: [specs, backend, pass-lowering, conservative, tbdr, metal4, spec]
---

# Backend Pass Lowering Specification (`Conservative` / `TBDR`)

Companions: [requirements.md](requirements.md), [gap.md](gap.md),
[Backend spec](../spec.md), [DirectWireEncode spec](../direct-wire-encode/spec.md),
[Unified IR dual shader backends](../../d3d9/shader/unified-ir/spec.md).

---

## 1. First-Principles Model and Architecture

Metal 4 targets Apple Silicon GPUs exclusively, all of which are Tile-Based
Deferred Renderers (TBDR). As Apple Silicon generations scale ALU throughput
faster than unified-memory bandwidth, keeping transient color/depth/MSAA
traffic in on-chip tile memory becomes increasingly important for multi-pass
D3D9 titles (deferred G-buffer lighting, shadow maps, and HDR/post-process
chains).

Because D3D9 does not declare render passes, subpasses, or attachment lifetimes
explicitly, TBDR optimizations depend on static and cross-frame inference.
Mirroring the shader compiler's single-IR dual-backend design (`IrModule ->
{emitSsaIrToMetallib | emitRuntimeMsl}`), `dxmt9` keeps **one** Metal 4 backend
and splits render-pass lowering cleanly into:

1. **Shared Single-Pass Base Layer (`R-BACK-46.1`):** Canonical pass
   partitioning (RT/DS-change and active-pass RAW-hazard splits), lazy
   render-pass open with eligible full-surface `PendingClearState` load fusion,
   base `CbHazardTracker` stage barriers, `MTL4ArgumentTable` / `MTLResidencySet`
   management, completion waterline, and deterministic mid-chunk sub-CB
   splitting.
2. **`Conservative` Policy (`R-BACK-46.3`):** **DRAM-persistent attachment
   model** across canonical pass boundaries, strictly in D3D9 stream order,
   with portable fragment shading. Sharing the single-pass base makes
   `Conservative` simultaneously a clean **TBDR A/B benchmark control** and a
   **differential GPU oracle / per-pass fail-closed baseline** for every TBDR
   optimization.
3. **`TBDR` Policy (`R-BACK-46.5`–`46.8`):** Composes formally proven
   tile-memory and pass-graph optimizations over the same shared base, failing
   closed per pass or attachment to `Conservative` whenever any precondition is
   unproven.

```mermaid
flowchart LR
  STREAM["Shared-Ring Local Packet Stream"] --> BASE["Shared Single-Pass Base (Canonical RT/DS & RAW Pass Partitioning, PendingClear Fusion, Sub-CB Policy)"]
  BASE --> DAG["Shared Pass-Graph Analysis (ChunkPassDag, Liveness, Hazards)"]
  DAG --> SEL{"Pass Lowering Policy"}
  SEL -->|"Conservative (Control / Oracle / Fail-Closed)"| CONS["DRAM-Persistent Model (Store/Load, StoreAndMultisampleResolve, Full DS Aspects, Private Storage, Stream Order, Conservative DS Hazards, Portable FFP)"]
  SEL -->|"TBDR (Apple Silicon Default)"| OPT["TBDR Stages (DontCare Elision, MSAA Discard-Resolve, Aspect Pruning, Memoryless, Read-Only DS, Shadow Hoist, Metal 4 Subpass Fusion, Qualified Tile FFP)"]
  OPT -.->|"Unproven Precondition (Per-Pass Fail-Closed)"| CONS
  CONS --> ENC["Single Metal 4 DirectMetalEncoder + CbHazardTracker + MTL4CommandQueue"]
  OPT --> ENC
```

### 1.1 Explicit Oracle Scope Boundary

Because `Conservative` intentionally shares the single-pass base layer
(`R-BACK-46.1`) to avoid confounding A/B benchmarks or duplicating the encoder:

- **`Conservative == TBDR` GPU differential parity proves:** zero regressions
  from cross-pass store elision, MSAA discard-on-resolve, combined DS aspect
  pruning, `Memoryless` allocation/promotion, read-only DS barrier relaxation,
  shadow-pass hoisting, Metal 4 subpass fusion (`setColorAttachmentMap:` +
  `[[color(k)]]`), and tile-shader FFP.
- **Single-pass base invariants** (eligible full-clear fusion in
  `PendingClearState`, O(1) active-pass RAW detection, base `CbHazardTracker`
  stage-barrier epochs, and sub-CB chaining) are verified independently by
  `DirectWireEncode` TLA+ models (`DirectWireStateRefinement.tla`,
  `TbdrBarrierLiveness.tla`), native unit/property tests, and reference
  `shader_runner_dxmt9` pixel readbacks.

---

## 2. Ownership and Data Boundaries

| Component | Owner / Module | Responsibility | Must NOT Do |
|---|---|---|---|
| Pass-graph & liveness analysis | `src/dxmt9/metal/dxmt9_chunk_pass_dag.hpp` (`ChunkPassDag`, `drawWritesStencil`), `dxmt9_pass_store_elision.hpp` (`predictEagerDsDiscardWithStatus`), `dxmt9_cross_frame_elision.hpp` (`CrossFrameTransientLedger`) | Pure deterministic transforms deriving per-pass attachment writes, reads, clears, aspect liveness, and stencil-write classification from local decoded packets | Emit Metal calls, mutate PE state, or depend on wallclock/GPU progress |
| Pass scheduler & certified safety boundary | `src/dxmt9/metal/tbdr/dxmt9_tbdr_pass_scheduler.hpp` (Untrusted: `proposeTbdrPassSchedule`, `planShadowPassHoist`; Certified TCB: `certifyPassSchedule`, `verifyPassReorderSafety`, `synthesizePhysicalGroupHints`) | Separate untrusted heuristic proposals (shadow hoist, same-target clustering, producer→consumer adjacency) from Lean-gated admission, permutation/hazard certification, physical-group partitioning, and group hint synthesis | Bypass `certifyPassSchedule`, mutate `DirectEncodeState`, or inherit non-tail / inverted-tail discard hints |
| Subpass fusion planner | `src/dxmt9/metal/tbdr/dxmt9_tbdr_subpass_fusion.hpp` (`planMultiSubpassTbdrFusion`, 1:1 geometry verifiers), `src/dxmt9/metal/tbdr/dxmt9_tbdr_ps_coord_proof.hpp` (`analyzePixelShaderTileCoords`, `evaluatePsTexcoordAffine`, `evaluatePsVPosPixelAligned1To1`) | Deterministic PS 2D affine 1:1 coordinate lattice (`mov`/`add`/`sub`/`mul`/`mad`/`texldl`/`texldd`/`texldp`/`vPos`/`.zw`), WAR alias prevention, and store-eliding / store-keeping multi-subpass physical attachment mapping plans | Mutate `DirectEncodeState` directly or emit speculative plans without proven preconditions |
| Metal 4 attachment-map bridge | `src/dxmt9/metal/dxmt9_metal4_backend.hpp` / `.mm` (`setRenderPassSupportColorAttachmentMapping`, `setPipelineColorAttachmentMappingInherited`, `applyColorAttachmentMap`) | Translate validated subpass plans into Metal 4 descriptor/encoder calls | Decide fusion eligibility or bypass planner safety gates |
| Shader tile-input lowering | `src/dxmt9/shader/` (`lowerRuntimeAbi`, `emitRuntimeMsl`, `emitSsaIrToMetallib`) + `src/dxmt9/pipeline/dxmt9_metal_async_compile.mm` | Lower eligible fused sampler slot to fragment `[[color(k)]]` and set `colorAttachmentMappingState = Inherited` on the pipeline descriptor | Silently drop tile-input lowering requirements; must fail closed if unsupported |
| Single-queue hazard & fence tracker | `src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp` (`CbHazardTracker`) | Enforce 3x3 `(consumerStage x producerStage)` barrier epochs and multi-reader fences; honor conservative DS write classification under `Conservative` | Reset epoch tracking on mid-chunk CB commits or conflate producer stages |
| Single Metal 4 encoder | `src/dxmt9/metal/dxmt9_direct_metal_encoder_core.cpp` (`DirectMetalEncoder`) | Run shared single-pass base, dispatch selected policy (`Conservative` vs `TBDR`), enforce per-pass fail-closed fallback, and emit `MTL4RenderCommandEncoder` commands | Fork parallel command-queue or resource-lifetime paths |

---

## 3. Shared Base vs Policy Matrix (`Conservative` vs `TBDR`)

### 3.1 Shared Single-Pass Base (Identical in Both Modes)

| Mechanism | Contract |
|---|---|
| Canonical pass partitioning (RT/DS change + O(1) active-pass RAW split) | `R-BACK-2.4`, `R-BACK-45.11` |
| Lazy render-pass open & eligible full-surface `PendingClearState` load fusion | `R-BACK-2.5`, `R-BACK-45.10` |
| Base single-queue Metal 4 stage barriers (`CbHazardTracker`) | `R-BACK-1.3`, `TbdrBarrierLiveness.tla` |
| Deterministic mid-chunk sub-CB chaining (`cap = 4` default) | `R-BACK-2.29`–`2.34` |
| Single `MTL4CommandQueue`, `MTL4ArgumentTable`, `MTLResidencySet`, and completion waterline | `R-BACK-45.7`, `R-BACK-46.1` |

### 3.2 Divergent Policy Surface (`Conservative` vs `TBDR`)

| Optimization Axis | `Conservative` (`R-BACK-46.3`) | `TBDR` (`R-BACK-46.5`–`46.8`) |
|---|---|---|
| Non-MSAA color / DS store action | Always `MTLStoreActionStore` | `MTLStoreActionDontCare` when proven dead |
| Non-cleared load action | Always `MTLLoadActionLoad` (except `D3DSWAPEFFECT_DISCARD` post-present back buffer under `R-BACK-6.3`) | `MTLLoadActionDontCare` when attachment/aspect is proven undefined or dead |
| Resolved MSAA store action | Always `MTLStoreActionStoreAndMultisampleResolve` | `MTLStoreActionMultisampleResolve` (discard MSAA samples) when MSAA buffer is proven dead after resolve |
| Combined DS (`D24S8`) unused aspect | Preserved (both depth and stencil attached with `Load`/`Store`) | Unused depth or stencil aspect omitted when proven untouched |
| Transient attachment storage | Always `Private` (DRAM-backed) | `MTLStorageModeMemoryless` with mandatory promotion to `Private` before any `Load`/`Store`/sample |
| Read-only DS / stencil-write hazard relaxation | Disabled (bound DS always classified as written) | Enabled via exact `drawWritesStencil` / depth-write proof |
| Shadow / prepass hoisting (`planShadowPassHoist`) | Disabled (strict D3D9 stream order) | Enabled under proven zero RAW/WAR/WAW + exact post-chunk state restoration |
| Metal 4 subpass fusion (`setColorAttachmentMap:` + `[[color(k)]]`) | Disabled (separate `MTL4RenderCommandEncoder` per pass) | Enabled under strict 1:1 pixel read (non-indexed/indexed `TEXCOORD.xy`/`.zw` affine or screen-space `VPOS`), no ping-pong WAR external-sample alias, `<= 8` physical slots (up to 4 tile-read inputs across logical slots `0..7` with `write_mask = 0`), and shader lowering success across contiguous pass-only islands (store-eliding `DontCare` when dead; store-keeping `Store` when live to eliminate DRAM reads and pass splits) |
| Tile-shader FFP (`R-BACK-13.*`) | Disabled (portable fragment FFP only) | Allowed only when all `R-BACK-13.1`–`13.8` gates pass; fails closed to portable FFP otherwise |

---

### 4.4 Unified clear lowering and cross-`Present` lookahead liveness (`F-BACK-46.10`, `F-BACK-46.11`)

`ChunkPassDag` and `DirectMetalEncoder` both route `Clear` records through the
same Lean-extracted decision kernel in
`src/dxmt9/metal/generated/dxmt9_tbdr_pass_tables.generated.hpp`:

1. `clearCoversFullAttachment`: treats `rectCount == 0` and any covering
   `pRects` entry (clipped against viewport and scissor) identically.
2. `canEmitInPassClearGuard`: gates mid-pass clear draws on TBDR mode, open
   non-fused pass, no active occlusion query, valid aspect mask, attached
   non-omitted color targets without mixed sRGB, attached matching-extent
   depth/stencil without read-only-DS or unwritten-stencil-elided conflicts.
3. `decideClearLoweringAction`: selects `CoalesceLoadAction` (closed full
   clear), `CloseAndCoalesce` (open pass fully overwritten across all live
   aspects, or fallback when in-pass guard fails), `InPassClearDraw` (open TBDR
   pass with partial aspect or clipped coverage), or `CloseAndImmediateClear`.

When `InPassClearDraw` runs, `ChunkPassDag` folds the cleared aspects into the
open virtual pass (`hasInPassClear = true`, blocking subpass fusion) while
`MetalDirectBackendOps::tryEmitInPassClear` renders fullscreen/scissor triangle
clear draw(s), re-binds `fsTable` after `auxFsTable` (or invalidates slot 0),
invalidates clobbered dynamic encoder state/shadows, records `MPC` with exact
`fullCov`, and keeps the encoder open.

At the end of `lookaheadChunks` scanning, `ChunkPassDag::build` flushes any
remaining `st.pendingClear` via `lookaheadTailShouldFlushPendingClear` so
cross-`Present` clear-only chunks kill dead depth/stencil backward without
violating `R1`/`F1` on partial clears or absent lookahead.

### 4.5 Untrusted Scheduler + Certified Safety Boundary (`F-BACK-46.12`)

Pass scheduling decouples heuristic reordering from safety enforcement via a
one-way trust boundary in
`src/dxmt9/metal/tbdr/dxmt9_tbdr_pass_scheduler.hpp`:

```mermaid
flowchart LR
  DAG["ChunkPassDag (local events)"] --> SCHED["Untrusted Scheduler (proposeTbdrPassSchedule: shadow hoist, same-target cluster, fusion adjacency)"]
  SCHED --> TCB["Certified Safety Boundary (Lean kernels + verifyPassReorderSafety)"]
  TCB -->|"fail-closed"| ID["Identity Schedule"]
  TCB -->|"certified"| PLAN["CertifiedPassSchedule (1:1 groups + synthesized hints)"]
  PLAN --> ENC["DirectMetalEncoder (Metal 4)"]
  ENC --> VAL["LoweringValidator (opt-in strict)"]
```

| Hint / Field | Physical-Group Synthesis Rule |
|---|---|
| `colorWrittenMask`, `passUsesDepth`, `passUsesStencil`, `passWritesDepth`, `passWritesStencil`, `readsAllTextures`, `hasVertexSampledTex`, `hasQuery` | Bitwise/logical union across all group members (`[beginPos, endPos)`) |
| `sampledTexIds` | Union across all group members; overflow fails closed to `readsAllTextures = true` |
| `colorDiscardMask`, `dsDiscardMask`, `deferColorStoreMask`, `deferDsStore`, `openAtChunkEnd` | Inherited strictly from tail member (`endPos - 1`), masked by `tbdrFinalizeGroupStoreHints`; forced to `0`/`false` whenever `!groupValid \|\| hasInvertedTail` |
| UMA / `UMA_UP` island admission | Allowed only via `tbdrAllowIslandSchedule` (`!hasInOrderUpload && hasUmaRing && atomicSingleCb`) |

---

## 4. Runtime Fail-Closed Matrix (`R-BACK-46.4`)

Every `TBDR` stage checks its preconditions deterministically before encoding
and degrades per pass or attachment to `Conservative` behavior on any unproven
condition:

| TBDR Stage | Unproven / Failing Precondition | Required Fail-Closed Action (`Conservative`) |
|---|---|---|
| Color / DS store elision | Intervening sample, partial clear, surface op, readback, present read, or unknown future chunk use | Keep `MTLStoreActionStore` (and `MTLLoadActionLoad` on subsequent pass) |
| MSAA discard-on-resolve | MSAA surface reused in a subsequent pass, readback, or unproven liveness | Use `MTLStoreActionStoreAndMultisampleResolve` |
| Combined DS aspect pruning | Pass enables or clears the aspect, or aspect liveness is uncertain | Attach both depth and stencil aspects with `Load`/`Store` |
| `Memoryless` attachment | Pass requires `MTLLoadActionLoad`, `MTLStoreActionStore`, `StoreAndMultisampleResolve`, texture sampling, or surface/host op | Promote backing to `Private` and add to `MTLResidencySet` before opening pass |
| Read-only DS classification | Depth write enabled, or `stencilWriteMask != 0` with any non-`Keep` stencil op | Classify DS as written (retain full WAW barrier) |
| Shadow-pass hoist | Non-empty `inStreamUploads`, non-partitioning segments, or any RAW/WAR/WAW hazard across boundary | Replay chunk strictly in original D3D9 stream order |
| Metal 4 subpass fusion | Non-1:1 pixel read, ping-pong WAR external-sample alias, physical attachment count `> 8`, or shader tile-input rewrite unavailable | Close producer `MTL4RenderCommandEncoder` with `MTLStoreActionStore` and open separate consumer pass sampling the texture normally |
| Tile-shader FFP | Any `R-BACK-13.2` / `13.7` / `13.8` corner case or unclosed coverage gate | Route pass to portable fragment FFP |

---

### 4.1 Pass and fusion diagnostics

`DXMT9_PERF_COUNTERS` observes the actual pass close in
`MetalDirectBackendOps::closeRenderPassWithDiscard`. Each tracked end
contributes to one `render_split_*` bucket. A simultaneous sampled-texture
hazard and attachment change counts as a hazard. Target changes include
depth or stencil attachment requirements and sRGB write mode. A standalone
pending clear counts as a clear, and a query handled in the current pass
produces no split. `island` covers explicit boundaries of structured replay.
A carried pass is counted only when it closes. Earlier reports assigned all
these causes to `final`.

The encoder observes separate populations under `subpass_fusion_*`.

| Population | Accounting |
|---|---|
| Raw `adjacent_pairs` | Count one edge when an adjacent pass samples at least one producer color owner in the local DAG. Exclude lookahead. `subpassPairGate` assigns one reason in priority order, chunk exclusion, query, shared UP, invalid or noncontiguous segment, upload, then `pair_ready`. The older `chunk_skip_instream_upload` count can overlap these buckets. |
| Islands | A pending clear can prevent entry into `islands_analyzed`. Among analyzed islands, `dry_run_failed_islands` includes proven preflight failures and failed scratch replays. Its disjoint subsets `preflight_query_islands` and `preflight_uma_const_islands` count known blockers, giving Query priority if both occur. `dry_run_records` counts records in successful scratch replays. Shadow hoisting can also enter this step. |
| Ordered `attempted_pairs` | Count the leading producer/consumer edge at each visited position after reordering. Each has one `accepted_pairs` or `reject_*` outcome. A successful chain can consume several edges. The raw and ordered populations need not be equal. |

The observer uses the existing chunk gate and bounded storage. It changes
no draw, attachment, submission or retirement decision. Native
`dxmt9-direct-wire-encode-spec` binds the gate precedence, real ordered
fallback, disabled observation and close reasons to the serial oracle.

### 4.2 Queued continuation and attachment lifetime

`ChunkPassDag::DagEvent::continuesInLookahead` means a compatible draw in
a queued chunk extended a local pass. Its reads and attachment requirements
still participate in hazard analysis. Before computing the local store hints
and post-pass color liveness, the backward scan restores liveness for every
attached color owner and both depth/stencil aspects. A flush can close the
physical pass before the next draw, even after an initial decision to carry
or after a middle chunk. A full clear as the first use can still permit
eager discard.

`continuesAfterQuery` protects a compatible draw after a potentially
in-pass issue. For example, an OCCLUSION BEGIN can require a new encoder
with a visibility buffer. A handled issue also consumes a physical record
under `PerNRecords` and can shift a split into a subsequent pass. The
production queue uses `Off`. The bounded record policy is exercised by
the native tests. The issue itself reads no attachment.

`closeWithCarriedHints` consumes the current DAG's preexisting slot masks
only while the inherited encoder is open and the chunk has opened no
new pass. Intersect the masks with the still-pending physical stores.
This includes visibility fallback and record-limit closes. A later pass
may bind a different surface to the same slot. At a scheduled chunk tail,
require `preexistingPassAtLocalEnd()`, a visible queued suffix and no
Present or readback. A previous chunk's peek cannot substitute for this
scan. An external `finishDeferredPass` has no new proof and stores any
unresolved attachment.

`MetalDirectBackendOps::openRenderPassWithHints` returns the format's
supported depth/stencil aspects, actual attachments and effective color
masks in `OpenedPassAttachments`. The supported mask minus the attached
mask defines `openDsOmittedMask`. Both the preexisting DAG event and the
physical encoder call `DirectEncodeState::needsDsReopen` on the next
draw. A D24S8 pass can need to reattach stencil at a chunk boundary.
Enabling stencil on D16 or D24X8 leaves the depth values in the current
encoder. No encoder can add stencil to those formats.

The first draw after a physical query split may have no corresponding
DAG opening. An exhausted event table can also leave a draw without
hints. In both cases `predictEagerDsDiscardWithStatus` decodes at most
512 subsequent records once. It stops before a draw that changes an RT
or sRGB write mode, before a DS change and before a possible read of
any open attachment. The fallback has no shader sampler proof. It
checks bound texture owners against all color and DS owners and examines
inherited bindings only at the first compatible draw. An intervening
rebind removes the old slot from the inherited mask. A query or a
truncated scan leaves the action pending. Invalid input or a record
limit that already forces a close cannot authorize a discard.

The ordinary draw path counts eager discards at open. `DirectEncodeState`
retains pending store masks across chunk boundaries. At close only a
pending aspect that becomes `DontCare` contributes a new discard. A forced
close preserves unresolved stores. Physical Metal store actions are observed
at close. For fused passes, the encoder's color total also counts logical
subpass store elisions.

### 4.3 Speculative replay

`planShadowPassHoist` returns the identity permutation without building
resource footprints when no shadow or depth-only pass follows position zero.
Otherwise it builds all footprints, including the prefix, and checks the
same dependencies before moving any pass.

`DirectMetalEncoder::encodeWireChunk` first executes any preceding serial
records and checks pending clears. `subpassReplayBlocker` then rejects a
whole candidate island if a local segment contains a Query before its first
draw or a shared UMA constant bank anywhere in its record range.
`ChunkPassDag` tracks the exclusive end of the most recent such record.
A Query after a preceding pass's last draw can belong to the next segment
even when the preceding encoder handled it in place. Lookahead records do
not extend these local ranges.

A scope inherited from a preceding chunk has no local BEGIN record.
Ordinary and fused opens share `preparePassVisibility` and
`activatePassVisibility`. A fused chain may count an existing scope.
An in-chain issue remains ineligible. The [visibility rules](../../d3d9/queries/spec.md#4-d3dquerytype_occlusion)
also apply when END is in the next chunk. Scene 7 of the differential
Metal oracle checks the two draw contributions, the exact pixels and
the saved intermediate store for both END placements.

Scratch state has no Query interpreter and no shared constant ring binding.
Copying logical state materializes prior live constants into private storage.
It cannot validate new ring descriptors. Preflight leaves the serial cursor
at the original island start and skips scratch allocation, state copies and
proposal generation, with or without counters. The normal path consumes
each record once. Enabling either operation in scratch requires revisiting
this predicate and proving ordering and ring retirement across commits.

## 5. Verification Mapping (`R-VERIF-1.5`–`1.8`, `R-BACK-46.9`)

| Evidence Layer | Artifacts | Requirements Covered | Explicit Scope / Exclusions |
|---|---|---|---|
| **1. Formal TLA+ (Elision, Aspects & Memoryless)** | `RenderPassLoadAndMemoryless.tla`, `PassStoreElisionRefinement.tla`, `ChunkPassDagRefinement.tla`, `CrossChunkRenderGraph.tla`, [QueuedPassContinuation](../../../formal/tla/direct_wire/QueuedPassContinuation.tla), [PhysicalPassHints](../../../formal/tla/direct_wire/PhysicalPassHints.tla), `Metal4ArchiveAndCrossFrameElision.tla`, `DepthAspectOmissionAndFixedPointIr.tla` + counterexamples | `R-BACK-46.5`, `R-BACK-46.6`, `R-VERIF-1.5` | Checks bounded no-garbage-read, aspect omission, effective discard counts and `Memoryless` to `Private` promotion. Metal driver behavior and pixel precision require separate evidence. |
| **2. Formal TLA+ (Barriers, Read-Only DS, Hoist, Scheduler & Subpass Fusion)** | `TbdrBarrierLiveness.tla`, `Metal4PassFenceAndVisibility.tla`, [Metal4VisibilityAccumulation](../../../formal/tla/queries/Metal4VisibilityAccumulation.tla), `MultiReaderFenceAndPresentSync.tla`, `DualMaskConstUploadAndHazardRetirement.tla`, `TbdrPassReorderAndSubpassFusion.tla`, [TbdrPassScheduleRefinement](../../../formal/tla/direct_wire/TbdrPassScheduleRefinement.tla), `MultiSubpassTbdrFusion.tla`, `LiveSubpassTileRewriteAndHoistExecution.tla` + counterexamples | `R-BACK-46.7`, `R-BACK-46.8`, `F-BACK-46.12`, `R-VERIF-1.5` | Checks bounded hoist safety, untrusted-scheduler certification, coalesced-group hint synthesis, atomic UMA single-CB retirement, stencil read-only classification, subpass slot liveness, tile rewrite preconditions, single-queue stage barriers and retention of visibility contributions across encoders. |
| **3. Native Pure-Transform & Property Tests** | `dxmt9-tbdr-pass-scheduler-prop-spec`, `dxmt9-stage123-v2-fundamental-opt-prop-spec`, `dxmt9-direct-wire-encode-spec`, `dxmt9-chunk-pass-dag-prop-spec`, `dxmt9-cross-chunk-render-graph-prop-spec`, `dxmt9-stage123-deep-opt-prop-spec` | `R-BACK-46.2`, `R-BACK-46.4`–`46.8`, `F-BACK-46.12`, `R-VERIF-1.6` | Checks adversarial untrusted-scheduler rejection, coalesced group hints, planner dependencies, scratch replay exclusions, attachment liveness and effective store counts. [Queued replay](../../../tests/verification/fuzz/README.md#queued-pass-replay) compares seven physical closure schedules against a symbolic attachment oracle and an independent per-aspect budget. Query fallback and record limits have separate fixtures. |
| **4. GPU Differential Oracle (`Conservative` vs `TBDR`)** | `dxmt9-pass-lowering-differential-oracle-spec` (18 Apple Silicon Metal 4 GPU scenes and resolver under `MTL_DEBUG_LAYER=1`), `dxmt9-direct-wire-metal-oracle-spec` and `shader_runner_dxmt9` | `R-BACK-46.3`, `R-BACK-46.9`, `R-VERIF-1.7` | Checks concrete Metal 4 tile-memory, MSAA preserve/resolve, combined `D24S8`, shadow hoist, store-eliding & store-keeping subpass fusion, ping-pong WAR fail-closed, PS `mov`/`texldl`/`vPos` coordinate proofs, indexed & mid-chunk island fusion, attachment mapping, depth reload after a forced close, a planned middle close, first OCCLUSION BEGIN with and without a reload, visibility counts across fusion and buffer rotation, and bit-exact pixel parity on Apple Silicon hardware. |
| **5. Wild Correctness & Matched A/B Benchmarks** | Supervised observer-off A/B runs (`Conservative` vs `TBDR`) on S.T.A.L.K.E.R. CoP, 3DMark05/06, and SFIV | `R-BACK-46.9`, `R-VERIF-1.8`, `R-BENCH-2.3`–`2.5` | Matched runs are required to isolate tile and bandwidth effects. See [open qualification gaps](gap.md) for the current evidence. |
| **Unbounded Lean 4 (`R-VERIF-12`)** | `Dxmt9Pass` (`PassElision`, `ChunkPassDag`, `TbdrBarrierTracker`, `PassStoreElision`) + `dxmt9-formal-lean-differential-spec` | `R-VERIF-12.1`–`12.3` | Proves unbounded pass-elision refinement, hoist dependency preservation, and explicit barrier coverage over arbitrary DAG lengths; concrete GPU tile memory remains in Layer 4. |
