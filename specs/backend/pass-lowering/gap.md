---
type: "Spec Gap"
title: "Backend Pass Lowering Gaps (Conservative / TBDR)"
description: "Implementation and qualification gaps for Conservative (DRAM-persistent control/oracle) vs TBDR dual pass lowering over the Metal 4 backend."
tags: [specs, backend, pass-lowering, conservative, tbdr, gap]
---

# Backend Pass Lowering Gaps (`Conservative` / `TBDR`)

Companions: [requirements.md](requirements.md), [spec.md](spec.md),
[Backend gaps](../gap.md).

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Load/store elision, `ChunkPassDag`, `CrossFrameTransientLedger`, `Memoryless` promotion, `drawWritesStencil`, and `CbHazardTracker` | implemented | Active in `DirectMetalEncoder` (`src/dxmt9/metal/dxmt9_direct_metal_encoder_core.cpp`); verified by TLA+ (`RenderPassLoadAndMemoryless`, `PassStoreElisionRefinement`, `ChunkPassDagRefinement`, `CrossChunkRenderGraph`, `Metal4ArchiveAndCrossFrameElision`, `DepthAspectOmissionAndFixedPointIr`, `TbdrBarrierLiveness`, `Metal4PassFenceAndVisibility`, `MultiReaderFenceAndPresentSync`, `DualMaskConstUploadAndHazardRetirement`, `TbdrPassReorderAndSubpassFusion`) and native/Metal oracle tests | Maintain model-to-code binding on future encoder changes; add explicit MSAA discard-resolve (`MultisampleResolve` vs `StoreAndMultisampleResolve`) liveness gating | `R-BACK-46.1`–`46.2`, `R-BACK-46.5`–`46.7` |
| Shadow-pass hoisting (`planShadowPassHoist`) | implemented | Active in `DirectMetalEncoder::encodeWireChunk`; verified by `TbdrPassReorderAndSubpassFusion.tla`, `LiveSubpassTileRewriteAndHoistExecution.tla`, and native property tests | Expand wild multi-title A/B telemetry | `R-BACK-46.7` |
| Metal 4 TBDR subpass fusion (`planTbdrSubpassFusion`, `planMultiSubpassTbdrFusion`, `setColorAttachmentMap:`, `[[color(k)]]`) | partial (unwired in production encoder) | Pure planners (`dxmt9_tbdr_subpass_fusion.hpp`), Metal 4 attachment-map helpers (`dxmt9_metal4_backend.mm`), pipeline `colorAttachmentMappingState = Inherited` support, TLA+ models (`TbdrPassReorderAndSubpassFusion`, `MultiSubpassTbdrFusion`, `LiveSubpassTileRewriteAndHoistExecution`), and native property tests exist | Wire fused subpass emission and PS `SampleTex -> [[color(k)]]` lowering into `DirectMetalEncoder` with per-pass fail-closed fallback, plus GPU pixel-parity oracle and wild qualification | `R-BACK-46.4`, `R-BACK-46.8` |
| Explicit `Conservative` policy mode & differential GPU oracle (`Conservative` vs `TBDR`) | partial | Unified deterministic `PassLoweringMode` (`Conservative` vs `TBDR`, selected by `DXMT9_PASS_LOWERING=conservative\|tbdr`, default `tbdr`) is wired across `DirectMetalEncoder`, `MetalDirectBackendOps`, `CommandQueue`, and `resources::Pool` covering all 7 `R-BACK-46.3` axes; `dxmt9-pass-lowering-differential-oracle-spec` verifies bit-exact Apple Silicon Metal 4 GPU readback parity under `MTL_DEBUG_LAYER=1` across 6 multi-pass scenes (Memoryless + DS store elision, combined `D24S8` aspect pruning, color store elision, MSAA 4x resolve/preserve, read-only DS hazard, and shadow-pass hoisting) | Capture matched observer-off wild title A/B benchmarks (`Conservative` vs `TBDR`) on S.T.A.L.K.E.R. CoP and 3DMark05/06 | `R-BACK-46.3`, `R-BACK-46.9` |
