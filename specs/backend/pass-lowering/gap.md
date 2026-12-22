---
type: "Spec Gap"
title: "Backend Pass Lowering Gaps (Conservative / TBDR)"
description: "Implementation and qualification gaps for Conservative (DRAM-persistent control/oracle) vs TBDR dual pass lowering over the Metal 4 backend."
tags: [specs, backend, pass-lowering, conservative, tbdr, gap]
---

# Backend Pass Lowering Gaps (`Conservative` / `TBDR`)

Companions: [requirements.md](requirements.md), [spec.md](spec.md), [Backend gaps](../gap.md). Load/store elision, `ChunkPassDag`, `Memoryless`, MSAA discard-resolve, `planShadowPassHoist`, Store-Eliding/Store-Keeping multi-subpass fusion, 26-scene Metal 4 GPU parity, 55 Lean 4 SSOT-extracted TBDR kernels (530 core-only theorems in `Dxmt9Semantics`) covering deferred hazard 5-bitmask FSM / `depthAliasGroupId` / `CbHazardTracker` / `CrossFrameTransientLedger` / compute intra-barrier coalescing / `DirectEncodeState` cold-block & dirty-mask kernels / speculative island replay / 1:1 fullscreen geometry & draw-access predicates / `Memoryless -> Private` residency promotion, single-source Metal 4 descriptor/barrier/close/subpass-map/`Memoryless`-promote emission (`Metal4PassOpenSpec`, `promoteMemorylessSurfaceChecked`, fixing 6 previously untraced `Memoryless -> Private` promotes), `@formal-binding` registration of 7 core pass-lowering files in `formal/MANIFEST.toml`, TLA+ `TbdrDeferredHazardAndAlias` / `ComputeEncoderCoalescing` / `MemorylessResidencyPromotion`, certified Lean 4 validator `Dxmt9TbdrValidator` (8 validators including end-to-end memory-semantics `LoweringValidator`, 75 core-only theorems, `LOWERING_TRACE_V1` with mandatory `DFW` fullscreen witnesses, subresource `(mip, slice)` bitmask granularity across `LOS`/`DC`/`DD2`/`MO2`/`MC`/`MXB`/`MR`/`MP`, and 8-slot `logToPhys` + bound PSO `[[color(k)]]` slot linkage in `MD2`), zero-overhead opt-in runtime gate (`DXMT9_CERTIFY_TBDR=0|1|log|strict|abort`), `dxmt9-pass-lowering-certified-gpu-oracle-spec` (26 real Metal 4 GPU scenes under `DXMT9_CERTIFY_TBDR=strict`), and 10-mode Ephyra `tbdr_chunk_certified` fuzzing (Mode 9 driving real `DirectMetalEncoder::encodeWireChunk()`), and cross-domain Shader ↔ TBDR proof suite `Dxmt9CrossValidator` (`28` core-only theorems, `CROSS_TRACE_V1`, 5-stage composition theorem across `Dxmt9D3dbcValidator`/`Dxmt9AirValidator`/`Dxmt9MslValidator`/`Dxmt9TbdrValidator`, tightened `analyzeShaderUsageForTbdr` in `dxmt9_tbdr_shader_usage.hpp` ignoring predicated/post-`RET`/`LABEL` PS color writes and rejecting predicated/`LABEL`/`RET`/`BREAK*` VS passthroughs, and `dxmt9-shader-tbdr-cross-certified-spec`) are implemented.

## Active Gaps

| Area | Status | Missing work / ongoing obligations | Requirements |
|---|---|---|---|
| Subpass fusion Direct AIR tile-input lowering | implemented (bounded) | Direct AIR `[[color(k)]]` tile-input lowering is implemented (`dxmt9_shader_air_emitter.cpp`, `dxmt9_shader_air_ops.cpp`); expand wild multi-title fusion telemetry and optional MSAA/depth-tile fusion. | `R-BACK-46.4`, `R-BACK-46.8` |
| Wild `Conservative` vs `TBDR` A/B benchmarks | partial | Capture matched observer-off A/B benchmarks on 3DMark05/06 and SFIV (CoP Day A/B passes with 0 GPU errors). | `R-BACK-46.3`, `R-BACK-46.7`, `R-BACK-46.9` |
| Query and queued pass lifetime | partial | The [single-run diagnostics](../../../docs/performance/baselines/baselines-pass-planning-20261216.md) precede the revised store, aspect and visibility decisions. M1 oracles cover carried and fused scopes, sRGB changes and depth-only formats. Game frequency, bandwidth and frame-time effects remain unmeasured. | `R-BACK-46.5`, `R-BACK-46.8`, `R-BACK-46.9` |
| TLA+ model/code binding | ongoing | Maintain TLA+ refinement binding on future encoder, pass-fusion, or hazard changes. | `R-BACK-46.1`–`46.2`, `R-BACK-46.5`–`46.7` |
