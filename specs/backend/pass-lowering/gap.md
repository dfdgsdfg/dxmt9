---
type: "Spec Gap"
title: "Backend Pass Lowering Gaps (Conservative / TBDR)"
description: "Implementation and qualification gaps for Conservative vs TBDR dual pass lowering over the Metal 4 backend."
tags: [specs, backend, pass-lowering, conservative, tbdr, gap]
---

# Backend Pass Lowering Gaps (`Conservative` / `TBDR`)

Companions: [requirements.md](requirements.md), [spec.md](spec.md),
[Backend gaps](../gap.md).

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Load/store elision, `ChunkPassDag`, `CrossFrameTransientLedger`, `Memoryless` promotion, and `CbHazardTracker` | implemented | Active in `DirectMetalEncoder` (`src/dxmt9/metal/dxmt9_direct_metal_encoder_core.cpp`); verified by TLA+ (`RenderPassLoadAndMemoryless`, `PassStoreElisionRefinement`, `ChunkPassDagRefinement`, `CrossChunkRenderGraph`, `Metal4ArchiveAndCrossFrameElision`, `DepthAspectOmissionAndFixedPointIr`, `TbdrBarrierLiveness`, `Metal4PassFenceAndVisibility`, `MultiReaderFenceAndPresentSync`, `DualMaskConstUploadAndHazardRetirement`) and native/Metal oracle tests | Maintain model-to-code binding on future encoder changes | `R-BACK-46.1`–`46.2`, `R-BACK-46.5`–`46.6` |
| Shadow-pass hoisting (`planShadowPassHoist`) | implemented | Active in `DirectMetalEncoder::encodeWireChunk`; verified by `TbdrPassReorderAndSubpassFusion.tla`, `LiveSubpassTileRewriteAndHoistExecution.tla`, and native property tests | Expand wild multi-title A/B telemetry | `R-BACK-46.7` |
| Metal 4 TBDR subpass fusion (`planTbdrSubpassFusion`, `planMultiSubpassTbdrFusion`, `setColorAttachmentMap:`, `[[color(k)]]`) | partial (unwired in production encoder) | Pure planners (`dxmt9_tbdr_subpass_fusion.hpp`), Metal 4 attachment-map helpers (`dxmt9_metal4_backend.mm`), pipeline `colorAttachmentMappingState = Inherited` support, TLA+ models (`TbdrPassReorderAndSubpassFusion`, `MultiSubpassTbdrFusion`, `LiveSubpassTileRewriteAndHoistExecution`), and native property tests exist | Wire fused subpass emission and PS `SampleTex -> [[color(k)]]` lowering into `DirectMetalEncoder` with per-pass fail-closed fallback, plus GPU pixel-parity oracle and wild qualification | `R-BACK-46.4`, `R-BACK-46.8` |
| Explicit `Conservative` mode selector & differential GPU oracle (`Conservative` vs `TBDR`) | not started | Individual TBDR heuristics fail closed to conservative store/load per pass, and `dxmt9-direct-wire-metal-oracle-spec` verifies baseline Metal parity | Expose deterministic `Conservative` vs `TBDR` lowering policy selector, add automated `Conservative == TBDR` differential GPU readback tests, and capture matched observer-off A/B benchmarks | `R-BACK-46.3`, `R-BACK-46.9` |
