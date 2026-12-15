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
| Wine PE conformance lane breadth (`MANIFEST.toml`) | partial | Builtin x64 passes broadly across 248 cases; app-local and x86 lane promotions remain open (`268/268` tests mapped in [gap_d3d9_wine_test.md](gap_d3d9_wine_test.md)). | `R-TEST-*` |
| `run_d3d9_conformance.py` verdict parser | partial | Runner fails to parse current `RUN [N:name]` / `PASS [name]` / `SUMMARY` output and reports false skips; needs regex update. | `R-TEST-*` |
| Pre-existing `RESZ` / `NULL` format-caps conformance failures | partial | `vendor_policy_resz_caps` (`CheckDeviceFormat(RESZ)` returns `S_OK`, expected `NOTAVAILABLE`) and `surface_format_null_policy` (`CheckDepthStencilMatch(NULL)` HRESULT) fail. | `R-FORMAT-*` |
| Shared conformance observation store | partial | Archive/SQL verdict and provenance fixtures pass; fresh Wine archive qualification remains open. | `R-TEST-12.22`, `R-HARN-TRACE-12.2`–`12.6` |
| `shader_runner_dxmt9` extended probe layer | partial | Broader mip/4x4/LOD, alpha/`oDepth`/MRT/fog/sRGB probes remain open; `render_state/dxmt9_alpha_test_readback.shader_test` is tracked failing. | `R-TEST-1.1` |
| Programmable instancing readback probe | partial | `SetStreamSourceFreq` state/divider/Metal `instance_id` work; a pixel/readback probe distinguishing multiple instances with non-1 divisor remains open. | `R-TEST-*` |
| Runtime bridge-op budget counters | partial | `dxmt9-bridge-ops-spec` and data-driven counter table pass; workload-level runtime bridge-op counters and benchmark JSON remain open. | `R-BENCH-2.3`–`2.5` |
| Global warm-path zero-allocation assertion | partial | `dxmt9-allocation-counter-spec`, arena rollback, and DirectWire scratch reuse pass; general allocation interposer and whole-runtime zero-alloc gate remain open. | `R-BACK-2.56` |
| Generated scenario coverage and replay | partial | `direct_encoder_pbt` reports totals and a maximum even with zero requested cases. `query_lifecycle_pbt` reports aggregate reads without required outcome minima or an ordered failing trace. Check absent scenarios and reproduce concrete cases independently of PRNG changes. | `R-TEST-15.3`–`15.5` |

## Unit-First Coverage & Oracle Status

| Track | Verified scope / oracle boundary |
|---|---|
| Stateless shader transforms (`shader_transform_spec`) | D3DBC decode, semantics, no-flip contracts, flow control, modifiers, and opcode lowering verified without Wine/GPU. |
| Stateless state-to-draw descriptors (`state_draw_transform_spec`, `direct_wire_state_spec`) | Draw args, constants, FFP keys, initial-state matrix, transforms, bindings, and clip planes verified without Wine/GPU. |
| Backend cache keys (`backend_key_descriptor_spec`, `backend_pipeline_key_spec`) | Uniform/depth-stencil/sampler descriptors, blend/MRT keys, vertex-layout hashing, and sRGB mapping verified pure. |
| DirectWire chunk replay & pass DAG (`direct_wire_*_spec`) | V2-only wire validation, hazard extraction, barrier boundaries, and `Conservative` vs `TBDR` lowering verified; `dxmt9-verify-tla` passes. |
| `shader_runner_dxmt9` core & `visual.c` unit suites | Core shader-corpus suite (`26/27` pass + 8 extended probes), upstream manifest sync/drift tools, and FFP/`ps_1_x`/`vs_1_1` oracles verified. |
| Core runtime & WSI integration (`tests/integration/wsi_present/`) | Core resource/clip/MSAA/Ex specs and Heroic Wine 11.5 `wsi_present_x64.exe` 180-frame smoke pass. |
| Cross-title Wine conformance manifest gate (`dxmt9-d3d9-conformance-manifest-check`) | 248 Wine-oracle PE conformance entries tracked with lane/arch status (`x64`/`x86` PE builds clean). |
| Wine D3D9 test inventory (`visual.c`/`device.c`/`d3d9ex.c`/`stateblock.c`) | [Wine D3D9 test inventory](gap_d3d9_wine_test.md) maps `268/268` Wine `START_TEST` entries (`wine-11.6`) to dxmt9 PE conformance targets via `gen_wine_d3d9_test_inventory.py`. |
