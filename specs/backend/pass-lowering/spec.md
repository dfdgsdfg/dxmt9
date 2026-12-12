---
type: "Spec"
title: "Backend Pass Lowering Specification (Conservative / TBDR)"
description: "Architecture, ownership, fail-closed contracts, and formal verification mapping for Conservative and TBDR pass lowering over the single Metal 4 backend."
tags: [specs, backend, pass-lowering, conservative, tbdr, metal4, spec]
---

# Backend Pass Lowering Specification (`Conservative` / `TBDR`)

Companions: [requirements.md](requirements.md), [gap.md](gap.md),
[Backend spec](../spec.md), [DirectWireEncode spec](../direct-wire-encode/spec.md),
[Unified IR dual shader backends](../../d3d9/shader/unified_ir_backends_spec.md).

---

## 1. Design Rationale and Architecture

Metal 4 targets Apple Silicon GPUs exclusively, all of which are Tile-Based
Deferred Renderers (TBDR). As Apple Silicon generations scale compute faster
than unified-memory bandwidth, keeping transient color/depth traffic in on-chip
tile memory becomes increasingly valuable for multi-pass D3D9 workloads
(deferred G-buffer lighting, shadow maps, and HDR/post-process chains).

At the same time, D3D9 does not declare subpass graphs or attachment lifetimes
explicitly; TBDR optimizations rely on static/cross-frame inference and
therefore carry correctness risk on edge-case titles. Mirroring the shader
compiler's dual-backend architecture (`IrModule -> {emitSsaIrToMetallib |
emitRuntimeMsl}`), `dxmt9` keeps **one** Metal 4 backend and splits render-pass
lowering into two explicit policies over a shared pass-graph representation:

```mermaid
flowchart LR
  STREAM["Shared-Ring Local Packet Stream"] --> DAG["Shared Pass-Graph Analysis (ChunkPassDag, Liveness, Hazards)"]
  DAG --> SEL{"Pass Lowering Policy"}
  SEL -->|"Conservative (Oracle / Fail-Closed)"| CONS["1:1 Metal 4 Passes (Store/Load Preserved, Private Storage, Stream Order)"]
  SEL -->|"TBDR (Apple Silicon Default)"| OPT["TBDR Lowering Stages (Elision, Memoryless, Hoist, Metal 4 Subpass Fusion)"]
  OPT -.->|"Precondition Failed (Per-Pass Fail-Closed)"| CONS
  CONS --> ENC["Single Metal 4 DirectMetalEncoder + CbHazardTracker + MTL4CommandQueue"]
  OPT --> ENC
```

### 1.1 Why Two Lowering Policies Instead of Two Backends

- **No duplicated Metal stack:** Argument tables, residency sets, pipeline
  compilation, dynamic rings, completion waterlines, and presentation are
  identical in both modes (`R-BACK-46.1`).
- **Built-in GPU differential oracle:** Running the same scene under
  `Conservative` and `TBDR` isolates pass-graph optimization bugs directly
  without needing an external driver oracle (`R-BACK-46.9`).
- **Clean per-pass fail-closed boundary:** When a pass pair cannot satisfy
  TBDR preconditions (for example, non-1:1 sampling or a live intermediate RT),
  only that pass pair falls back to `Conservative` encoding (`R-BACK-46.4`).

---

## 2. Ownership and Data Boundaries

| Component | Owner / Module | Responsibility | Must NOT Do |
|---|---|---|---|
| Pass-graph & liveness analysis | `src/dxmt9/metal/dxmt9_chunk_pass_dag.hpp` (`ChunkPassDag`), `dxmt9_pass_store_elision.hpp` (`predictEagerDsDiscardWithStatus`), `dxmt9_cross_frame_elision.hpp` (`CrossFrameTransientLedger`) | Pure value transforms deriving per-pass attachment writes, reads, clears, aspect liveness, and stencil write classification from local decoded packets | Emit Metal calls, mutate PE state, or depend on wallclock/GPU progress |
| Reorder & subpass planner | `src/dxmt9/metal/dxmt9_tbdr_subpass_fusion.hpp` (`planShadowPassHoist`, `planTbdrSubpassFusion`, `planMultiSubpassTbdrFusion`) | Deterministic pass-reorder safety verification and 1:1 / multi-subpass physical attachment mapping plans | Mutate `DirectEncodeState` directly or emit speculative plans without proven preconditions |
| Metal 4 attachment-map bridge | `src/dxmt9/metal/dxmt9_metal4_backend.hpp` / `.mm` (`setRenderPassSupportColorAttachmentMapping`, `setPipelineColorAttachmentMappingInherited`, `applyColorAttachmentMap`, `applySubpassFusionAttachmentMap`) | Translate validated subpass plans into Metal 4 descriptor/encoder calls | Decide fusion eligibility or bypass planner safety gates |
| Shader tile-input lowering | `src/dxmt9/shader/` (`lowerRuntimeAbi`, `emitRuntimeMsl`, `emitSsaIrToMetallib`) + `src/dxmt9/pipeline/dxmt9_metal_async_compile.mm` | Lower eligible fused sampler slot to fragment `[[color(k)]]` and set `colorAttachmentMappingState = Inherited` on the pipeline descriptor | Silently drop tile-input lowering requirements; must return fail-closed if unsupported |
| Single-queue hazard & fence tracker | `src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp` (`CbHazardTracker`) | Track 3x3 `(consumerStage x producerStage)` barrier epochs and multi-reader fences identically for both `Conservative` and `TBDR` lowering | Reset epoch tracking on mid-chunk CB commits or conflate producer stages |
| Single Metal 4 encoder | `src/dxmt9/metal/dxmt9_direct_metal_encoder_core.cpp` (`DirectMetalEncoder`) | Apply selected policy (`Conservative` or `TBDR`), enforce per-pass fail-closed fallback, and emit `MTL4RenderCommandEncoder` commands | Fork parallel command-queue or resource-lifetime paths |

---

## 3. Policy Comparison (`Conservative` vs `TBDR`)

| Dimension | `Conservative` | `TBDR` |
|---|---|---|
| Lazy pass open & full-clear load fusion (`R-BACK-45.10`) | Enabled (shared base contract) | Enabled (shared base contract) |
| O(1) active-pass RAW hazard splits (`R-BACK-45.11`) | Enabled (shared base contract) | Enabled (shared base contract) |
| Post-present back-buffer discard (`R-BACK-6.3`) | Enabled (D3D9 `D3DSWAPEFFECT_DISCARD` contract) | Enabled |
| Explicit Metal 4 stage barriers (`CbHazardTracker`) | Enabled (shared single-queue contract) | Enabled |
| Load/Store elision (`MTLStoreActionDontCare`) | Disabled (`MTLStoreActionStore` / `Load`) | Enabled when proven dead (`R-BACK-46.5`) |
| Unused depth/stencil aspect omission | Disabled | Enabled when proven unused (`R-BACK-46.5`) |
| `MTLStorageModeMemoryless` transient backing | Disabled (`Private` storage) | Enabled with mandatory promotion to `Private` on `Load`/`Store` (`R-BACK-46.6`) |
| Shadow-pass hoisting (`planShadowPassHoist`) | Disabled (strict stream order) | Enabled under proven zero RAW/WAR/WAW + exact state restore (`R-BACK-46.7`) |
| Metal 4 subpass fusion (`setColorAttachmentMap:` + `[[color(k)]]`) | Disabled (separate encoders) | Enabled under strict 1:1 tile-read, dead intermediate RT, `<= 4` physical slots, and shader lowering success (`R-BACK-46.8`) |
| Role | GPU differential oracle & fail-closed fallback | Default Apple Silicon fast path |

---

## 4. Runtime Ordering and Fail-Closed Matrix

Every `TBDR` optimization stage checks its preconditions deterministically
before encoding and falls back per-pass or per-attachment to `Conservative`
behavior on any violation (`R-BACK-46.4`):

| TBDR Stage | Triggering Failure / Unproven Condition | Required Fail-Closed Behavior |
|---|---|---|
| Eager / DAG / cross-frame store elision | Intervening sample, partial clear, surface op, readback, present read, or unknown future chunk use | Keep `MTLStoreActionStore` (and `MTLLoadActionLoad` on subsequent pass) |
| `Memoryless` attachment | Pass requires `MTLLoadActionLoad`, `MTLStoreActionStore`, texture sampling, or host/surface op | Promote backing to `Private` and add to `MTLResidencySet` before opening pass |
| Shadow-pass hoist | Non-empty `inStreamUploads`, non-partitioning segments, or any RAW/WAR/WAW hazard across boundary | Replay chunk strictly in original D3D9 stream order |
| Metal 4 subpass fusion | Non-1:1 pixel read, intermediate RT live after consumer, physical attachment count `> 4`, or shader tile-input rewrite unavailable | Close producer `MTL4RenderCommandEncoder` with `MTLStoreActionStore` and open separate consumer pass sampling the texture normally |

---

## 5. Verification Mapping (`R-VERIF-1.5`–`1.8`, `R-BACK-46.9`)

| Evidence Layer | Artifacts | Requirements Covered | Explicit Scope / Exclusions |
|---|---|---|---|
| **1. Formal TLA+ (Load/Store & Memoryless)** | `RenderPassLoadAndMemoryless.tla`, `PassStoreElisionRefinement.tla`, `ChunkPassDagRefinement.tla`, `CrossChunkRenderGraph.tla`, `Metal4ArchiveAndCrossFrameElision.tla`, `DepthAspectOmissionAndFixedPointIr.tla` + counterexamples | `R-BACK-46.5`, `R-BACK-46.6`, `R-VERIF-1.5` | Proves bounded no-garbage-read and `Memoryless`->`Private` promotion invariants. Does not prove Metal driver behavior or pixel precision. |
| **2. Formal TLA+ (Barriers, Hoist & Subpass Fusion)** | `TbdrBarrierLiveness.tla`, `Metal4PassFenceAndVisibility.tla`, `MultiReaderFenceAndPresentSync.tla`, `DualMaskConstUploadAndHazardRetirement.tla`, `TbdrPassReorderAndSubpassFusion.tla`, `MultiSubpassTbdrFusion.tla`, `LiveSubpassTileRewriteAndHoistExecution.tla` + counterexamples | `R-BACK-46.7`, `R-BACK-46.8`, `R-VERIF-1.5` | Proves hazard-free hoist, 1:1 multi-subpass physical-slot & liveness safety, tile-rewrite preconditions, and single-queue stage-barrier epochs. |
| **3. Native Pure-Transform & Property Tests** | `dxmt9-stage123-v2-fundamental-opt-prop-spec`, `dxmt9-direct-wire-encode-spec`, `dxmt9-direct-wire-metal-oracle-spec` | `R-BACK-46.2`, `R-BACK-46.4`–`46.8`, `R-VERIF-1.6` | Binds C++ planner/DAG/elision/barrier predicates directly to the TLA+ invariants. |
| **4. GPU Differential Oracle (`Conservative` vs `TBDR`)** | `shader_runner_dxmt9` and Metal readback suites comparing `Conservative` vs `TBDR` outputs on identical workloads | `R-BACK-46.3`, `R-BACK-46.9`, `R-VERIF-1.7` | Proves concrete Metal 4 tile-memory, attachment-map, and pixel parity on Apple Silicon hardware. |
| **5. Wild Correctness & Matched A/B Benchmarks** | Supervised observer-off A/B runs (`Conservative` vs `TBDR`) on S.T.A.L.K.E.R. CoP, 3DMark05/06, and SFIV | `R-BACK-46.9`, `R-VERIF-1.8`, `R-BENCH-2.3`–`2.5` | Measures real DRAM/tile savings and ensures zero visual regressions across Apple Silicon generations. |
