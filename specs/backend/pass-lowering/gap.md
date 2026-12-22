---
type: "Spec Gap"
title: "Backend Pass Lowering Gaps (Conservative / TBDR)"
description: "Implementation and qualification gaps for Conservative (DRAM-persistent control/oracle) vs TBDR dual pass lowering over the Metal 4 backend."
tags: [specs, backend, pass-lowering, conservative, tbdr, gap]
---

# Backend Pass Lowering Gaps (`Conservative` / `TBDR`)

Companions: [requirements.md](requirements.md), [spec.md](spec.md), [Backend gaps](../gap.md). Load/store elision, `ChunkPassDag`, `Memoryless`, MSAA discard-resolve, `planShadowPassHoist`, Store-Eliding/Store-Keeping multi-subpass fusion, 17-scene Metal 4 GPU parity, Lean 4 SSOT extraction for deferred hazard 5-bitmask FSM / `depthAliasGroupId` / `CbHazardTracker` / `CrossFrameTransientLedger` / compute intra-barrier coalescing / `DirectEncodeState` cold-block & dirty-mask kernels / speculative island replay / 1:1 fullscreen geometry predicates / `Memoryless -> Private` residency promotion, TLA+ `TbdrDeferredHazardAndAlias` / `ComputeEncoderCoalescing` / `MemorylessResidencyPromotion`, and certified Lean 4 validator `Dxmt9TbdrValidator` (7 validators, 53 core-only theorems) with 9-mode Ephyra `tbdr_chunk_certified` fuzzing are implemented.

## Active Gaps

| Area | Status | Missing work / ongoing obligations | Requirements |
|---|---|---|---|
| Subpass fusion Direct AIR tile-input lowering | implemented (bounded) | Direct AIR `[[color(k)]]` tile-input lowering is implemented (`dxmt9_shader_air_emitter.cpp`, `dxmt9_shader_air_ops.cpp`); expand wild multi-title fusion telemetry and optional MSAA/depth-tile fusion. | `R-BACK-46.4`, `R-BACK-46.8` |
| Wild `Conservative` vs `TBDR` A/B benchmarks | partial | Capture matched observer-off A/B benchmarks on 3DMark05/06 and SFIV (CoP Day A/B passes with 0 GPU errors). | `R-BACK-46.3`, `R-BACK-46.7`, `R-BACK-46.9` |
| Query and queued pass lifetime | partial | The [single-run diagnostics](../../../docs/performance/baselines/baselines-pass-planning-20261216.md) precede the revised store, aspect and visibility decisions. M1 oracles cover carried and fused scopes, sRGB changes and depth-only formats. Game frequency, bandwidth and frame-time effects remain unmeasured. | `R-BACK-46.5`, `R-BACK-46.8`, `R-BACK-46.9` |
| TLA+ model/code binding | ongoing | Maintain TLA+ refinement binding on future encoder, pass-fusion, or hazard changes. | `R-BACK-46.1`–`46.2`, `R-BACK-46.5`–`46.7` |
