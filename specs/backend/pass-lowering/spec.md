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
| Reorder & subpass planner | `src/dxmt9/metal/dxmt9_tbdr_subpass_fusion.hpp` (`planShadowPassHoist`, `planMultiSubpassTbdrFusion`, 1:1 geometry verifiers), `src/dxmt9/metal/dxmt9_tbdr_ps_coord_proof.hpp` (`analyzePixelShaderTileCoords`, `evaluatePsTexcoordAffine`, `evaluatePsVPosPixelAligned1To1`) | Deterministic pass-reorder safety proofs, PS 2D affine 1:1 coordinate lattice (`mov`/`add`/`sub`/`mul`/`mad`/`texldl`/`texldd`/`texldp`/`vPos`/`.zw`), WAR alias prevention, and store-eliding / store-keeping multi-subpass physical attachment mapping plans | Mutate `DirectEncodeState` directly or emit speculative plans without proven preconditions |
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
| Islands | A pending clear can prevent an island from entering `islands_analyzed`. `dry_run_failed_islands` counts failed scratch replays among analyzed islands. `dry_run_records` counts records in successful scratch replays. Shadow hoisting can also enter this step. |
| Ordered `attempted_pairs` | Count the leading producer/consumer edge at each visited position after reordering. Each has one `accepted_pairs` or `reject_*` outcome. A successful chain can consume several edges. The raw and ordered populations need not be equal. |

The observer uses the existing chunk gate and bounded storage. It changes
no draw, attachment, submission or retirement decision. Native
`dxmt9-direct-wire-encode-spec` binds the gate precedence, real ordered
fallback, disabled observation and close reasons to the serial oracle.

## 5. Verification Mapping (`R-VERIF-1.5`–`1.8`, `R-BACK-46.9`)

| Evidence Layer | Artifacts | Requirements Covered | Explicit Scope / Exclusions |
|---|---|---|---|
| **1. Formal TLA+ (Elision, Aspects & Memoryless)** | `RenderPassLoadAndMemoryless.tla`, `PassStoreElisionRefinement.tla`, `ChunkPassDagRefinement.tla`, `CrossChunkRenderGraph.tla`, `Metal4ArchiveAndCrossFrameElision.tla`, `DepthAspectOmissionAndFixedPointIr.tla` + counterexamples | `R-BACK-46.5`, `R-BACK-46.6`, `R-VERIF-1.5` | Proves bounded no-garbage-read, aspect-omission safety, and `Memoryless`->`Private` promotion invariants. Does not prove Metal driver behavior or pixel precision. |
| **2. Formal TLA+ (Barriers, Read-Only DS, Hoist & Subpass Fusion)** | `TbdrBarrierLiveness.tla`, `Metal4PassFenceAndVisibility.tla`, `MultiReaderFenceAndPresentSync.tla`, `DualMaskConstUploadAndHazardRetirement.tla`, `TbdrPassReorderAndSubpassFusion.tla`, `MultiSubpassTbdrFusion.tla`, `LiveSubpassTileRewriteAndHoistExecution.tla` + counterexamples | `R-BACK-46.7`, `R-BACK-46.8`, `R-VERIF-1.5` | Proves hazard-free hoist, exact stencil read-only DS classification, 1:1 multi-subpass physical-slot & liveness safety, tile-rewrite preconditions, and single-queue stage-barrier epochs. |
| **3. Native Pure-Transform & Property Tests** | `dxmt9-stage123-v2-fundamental-opt-prop-spec`, `dxmt9-direct-wire-encode-spec`, `dxmt9-chunk-pass-dag-prop-spec` | `R-BACK-46.2`, `R-BACK-46.4`–`46.8`, `R-VERIF-1.6` | Binds C++ planner/DAG/elision/barrier/1:1 geometry predicates directly to the TLA+ invariants. |
| **4. GPU Differential Oracle (`Conservative` vs `TBDR`)** | `dxmt9-pass-lowering-differential-oracle-spec` (18 Apple Silicon Metal 4 GPU scenes and resolver under `MTL_DEBUG_LAYER=1`) and `shader_runner_dxmt9` | `R-BACK-46.3`, `R-BACK-46.9`, `R-VERIF-1.7` | Checks concrete Metal 4 tile-memory, MSAA preserve/resolve, combined `D24S8`, shadow hoist, store-eliding & store-keeping subpass fusion, ping-pong WAR fail-closed, PS `mov`/`texldl`/`vPos` coordinate proofs, indexed & mid-chunk island fusion, attachment-map, and bit-exact pixel parity on Apple Silicon hardware. |
| **5. Wild Correctness & Matched A/B Benchmarks** | Supervised observer-off A/B runs (`Conservative` vs `TBDR`) on S.T.A.L.K.E.R. CoP, 3DMark05/06, and SFIV | `R-BACK-46.9`, `R-VERIF-1.8`, `R-BENCH-2.3`–`2.5` | Isolates pure TBDR tile/bandwidth gains under identical shared-base encoding and confirms zero visual regressions across Apple Silicon generations. |
