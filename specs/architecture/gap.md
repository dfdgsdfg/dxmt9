---
type: "Spec Gap"
title: "Architecture Gap"
description: "Implementation and evidence gaps for Metal 4 DirectWireEncode over Shared-Ring architecture."
tags: [specs, gap, architecture, shared-ring]
---

# Architecture Gap

Domain-owned implementation and evidence gap tracker for
[`requirements.md`](requirements.md) and [`spec.md`](spec.md). Use the
[root gap index](../gap.md) for cross-domain rollup.

## Closed Foundation

- **PE device hot/cold decomposition (`R-ARCH-1.*`, `R-ARCH-5.*`) — ✅:**
  `src/d3d9/pe/d3d9_pe_device.cpp` owns the hot COM surface, cold owners live in
  separate subsystem TUs, and `scripts/check/audit_d3d9_pe_abi_codegen.py`
  enforces the x64/x86 PE codegen boundary against `pe_device_abi_manifest.toml`.
- **Source tree boundary & domain layout (`R-ARCH-9.*`) — ✅:**
  `src/d3d9/` is partitioned into `pe/`, `wire/`, `core/`, and `provider/`;
  `src/dxmt9/` is partitioned into `metal_base/`, `metal/`, `resources/`, `shader/`,
  `pipeline/`, `present/`, `perf/`, `tracing/`, and `observations/`.
- **Persistent shared command/upload/query rings & Metal 4 sole backend (`R-ARCH-1.*`–`7.*`) — ✅:**
  `SharedCommandRing`, `SharedUploadRing`, `SharedQueryTable`, zero-copy UMA
  rings, dense device-local resource IDs, and Metal 4 DirectWireEncode are
  implemented and formally verified across the active 287-config TLA+ suite.

## Active Architecture Gaps

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Next-generation ARM64 / ARM64EC target readiness | partial | `src/winemetal/unix/meson.build` (`aarch64-unix`), `src/winemetal/meson.build` (`aarch64-windows`), pointer-free POD thunks + `__wine_unix_call_wow64_funcs`, `Low4GBBlockPool::kMinBucketBytes` (`64 KiB`), `allocateDirectDynamicBuffer` (`vm_page_size` alignment), `__arm64ec__`/`_M_ARM64EC` pause-intrinsic guards in `src/d3d9/pe/d3d9_pe_device_recorder.cpp` and `src/dxmt9/metal/dxmt9_direct_encode_queue.cpp` (`R-ARCH-8.3`), and prior art in `docs/research/arm64-metal-execution-paths.md` | Add `cross/arm64ec-windows.ini` and cross-arch ABI/hash layout parity tests, audit host page-size assumptions on shared-ring mappings (`R-ARCH-8.6`), and qualify an ARM64EC + FEX Wine runtime | `R-ARCH-8.1`, `R-ARCH-8.4`–`8.7` |
| Source tree boundary & domain layout | partial | `src/util/` acyclic bottom layer (enforced by `src/util/meson.build` and `audit_code_style.py`), `src/d3d9/{pe,wire,core,provider}/` (`R-ARCH-9.1` shared `d3d9_wire_trace.hpp` + narrowed PE/Unix include dirs), `src/dxmt9/{metal_base,metal,resources,shader,pipeline,present,perf,tracing,observations}/` (`metal_base/` leaf breaks `metal <-> pipeline`; `metal_base/dxmt9_metal4_recording.hpp` breaks `metal <-> present`; `perf/dxmt9_perf_snapshot.hpp` relocation breaks `observations <-> perf`), `core_snapshots.hpp`/`core_objects.hpp` value/facade split, `core.cpp` decoupled from `dxmt9_presenter.hpp`, `gen_pe_*.py` aligned under `scripts/codegen/`, zero `-Isrc` / `include/dxmt9/` namespace collisions (`R-ARCH-9.3`), pure-C++ `shader/` isolated from `pipeline/`/`metal/`/`winemetal/` (`R-ARCH-9.5`), and mechanical include/Meson/style/format audits including `experiments/{apps,shims}` in `scripts/check/` (`R-ARCH-9.6`, `R-ARCH-9.7`) | Decouple `src/d3d9/core/` from concrete `dxmt9::Device` / `dxmt9::perf` headers onto `BackendDevice` and break remaining internal runtime 2-cycles (`metal <-> resources`, `observations <-> tracing`) as follow-on work | `R-ARCH-9.2` (internal runtime DAG follow-on) |
