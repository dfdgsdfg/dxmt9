---
type: "Spec Gap"
title: "Tests Gap"
description: "Implementation and evidence gaps for test and conformance coverage."
tags: [specs, gap, tests]
---

# Tests Gap

Domain-owned implementation and evidence gap tracker. Rollup: [root gap index](../gap.md). Wine-oracle mapping: [Wine D3D9 test inventory](gap_d3d9_wine_test.md).

## Active Test & Conformance Gaps

| Area | Status | Missing work / evidence | Requirements |
|---|---|---|---|
| Wine PE conformance lane breadth (`MANIFEST.toml`) | partial | Builtin x64 passes broadly across 273 cases; app-local and x86 lane promotions remain open (`268/268` tests mapped in [gap_d3d9_wine_test.md](gap_d3d9_wine_test.md)). | `R-TEST-*` |
| Shared conformance observation store | partial | Archive/SQL verdict and provenance fixtures pass; fresh Wine archive qualification remains open. | `R-TEST-12.22`, `R-HARN-TRACE-12.2`–`12.6` |
| `shader_runner_dxmt9` extended probe layer | implemented | `264/264` corpus entries passing in `MANIFEST.toml` (covering mip/LOD `TEXLDL`, alpha/`oDepth`/MRT/fog/sRGB/`TEXBEM`/`TEXDEPTH`/`VFACE`) plus real Apple Metal GPU grounding for multi-level mipmap upload (`0..4`) and pretransformed varying interpolation in `dxmt9-semantics-metal-gpu-oracle-spec`. | `R-TEST-1.1` |
| Programmable instancing readback probe | implemented | `SetStreamSourceFreq` state/divider/Metal `MTLVertexStepFunctionPerInstance` (`divisor=1` + non-1 `divisor=2`) verified end-to-end by pixel readback across 4 distinct instances in `dxmt9-semantics-metal-gpu-oracle-spec`. | `R-TEST-*` |
| Runtime bridge-op budget counters | partial | `dxmt9-bridge-ops-spec` and data-driven counter table pass; workload-level runtime bridge-op counters and benchmark JSON remain open. | `R-BENCH-2.3`–`2.5` |
| Global warm-path zero-allocation assertion | partial | `dxmt9-allocation-counter-spec`, arena rollback, and DirectWire scratch reuse pass; general allocation interposer and whole-runtime zero-alloc gate remain open. | `R-BACK-2.56` |
| Generated scenario coverage and replay | partial | Concrete replay checks in [replay.rs](../../tests/verification/fuzz/src/replay.rs) now cover `encoder`, `query`, `direct_state`, `direct_binding_shadow`, and `ring_proof` (`cargo check --lib --tests` PASS); extend to remaining drivers as action grammars expand. | `R-TEST-15.3`–`15.5` |

## Unit-First Coverage & Oracle Status

| Track | Verified scope / oracle boundary |
|---|---|
| Stateless shader transforms (`shader_transform_spec`) | D3DBC decode, semantics, no-flip contracts, flow control, modifiers, and opcode lowering verified without Wine/GPU. |
| Stateless state-to-draw descriptors (`state_draw_transform_spec`, `direct_wire_state_spec`) | Draw args, constants, FFP keys, initial-state matrix, transforms, bindings, and clip planes verified without Wine/GPU. |
| Backend cache keys (`backend_key_descriptor_spec`, `backend_pipeline_key_spec`) | Uniform/depth-stencil/sampler descriptors, blend/MRT keys, vertex-layout hashing, and sRGB mapping verified pure. |
| DirectWire chunk replay & pass DAG (`direct_wire_*_spec`) | V2-only wire validation, hazard extraction, barrier boundaries, and `Conservative` vs `TBDR` lowering verified; `dxmt9-verify-tla` passes. |
| `shader_runner_dxmt9` core & `visual.c` unit suites | Core shader-corpus suite (`264/264` passing in `MANIFEST.toml` + extended probes), upstream manifest sync/drift tools, and FFP/`ps_1_x`/`vs_1_1` oracles verified. |
| Core runtime & WSI integration (`tests/integration/wsi_present/`) | Core resource/clip/MSAA/Ex specs and Heroic Wine 11.5 `wsi_present_x64.exe` 180-frame smoke pass. |
| Cross-title Wine conformance manifest gate (`dxmt9-d3d9-conformance-manifest-check`) | 273 Wine-oracle PE conformance entries tracked with lane/arch status (`x64`/`x86` PE builds clean). |
| Wine D3D9 test inventory (`visual.c`/`device.c`/`d3d9ex.c`/`stateblock.c`) | [Wine D3D9 test inventory](gap_d3d9_wine_test.md) maps `268/268` Wine `START_TEST` entries (`wine-11.6`) to dxmt9 PE conformance targets via `gen_wine_d3d9_test_inventory.py`. |
