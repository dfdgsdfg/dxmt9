---
type: "Spec Gap"
title: "Architecture Gap"
description: "Implementation and evidence gaps for Metal 4 DirectWireEncode over Shared-Ring architecture."
tags: [specs, gap, archicture, shared-ring]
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
  `src/d3d9/` is partitioned into `pe/`, `core/`, `provider/`, and `bridge/`;
  `src/dxmt9/` is partitioned into `metal/`, `resources/`, `shader/`,
  `present/`, `perf/`, `tracing/`, and `observations/`.
- **Persistent shared command/upload/query rings & Metal 4 sole backend (`R-ARCH-1.*`–`7.*`) — ✅:**
  `SharedCommandRing`, `SharedUploadRing`, `SharedQueryTable`, zero-copy UMA
  rings, dense device-local resource IDs, and Metal 4 DirectWireEncode are
  implemented and formally verified across the active 274-config TLA+ suite.

## Active Architecture Gaps

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Next-generation ARM64 / ARM64EC target readiness | partial | `src/winemetal/unix/meson.build` (`aarch64-unix`), `src/winemetal/meson.build` (`aarch64-windows`), pointer-free POD thunks + `__wine_unix_call_wow64_funcs`, `Low4GBBlockPool::kMinBucketBytes` (`64 KiB`), `allocateDirectDynamicBuffer` (`vm_page_size` alignment), and prior art in `docs/research/arm64-metal-execution-paths.md` | Audit `__arm64ec__` pause intrinsics in `src/d3d9/pe/d3d9_pe_device_recorder.cpp`, add `cross/arm64ec-windows.ini` and cross-arch ABI/hash layout parity tests, audit host page-size assumptions on shared-ring mappings, and qualify an ARM64EC + FEX Wine runtime | `R-ARCH-8.1`–`8.7` |
| Source tree boundary & domain layout | partial | `src/util/` acyclic bottom layer (enforced by `src/util/meson.build` and `audit_code_style.py`), `src/d3d9/{pe,wire,core,provider,bridge}/` (`R-ARCH-9.1` shared `d3d9_wire_trace.hpp` + narrowed PE/Unix include dirs), `src/dxmt9/{metal,resources,shader,pipeline,present,perf,tracing,observations}/`, zero `-Isrc` / `include/dxmt9/` namespace collisions (`R-ARCH-9.3`), pure-C++ `shader/` isolated from `pipeline/`/`metal/`/`winemetal/` (`R-ARCH-9.5`), and mechanical include/Meson boundary audits in `scripts/check/audit_code_style.py` (`R-ARCH-9.6`) | Decouple `src/d3d9/core/` from `src/dxmt9/` headers and break remaining internal runtime 2-cycles (`metal <-> {perf,pipeline,present,resources}`, `observations <-> {perf,tracing}`) as follow-on work | `R-ARCH-9.2` (internal runtime DAG follow-on) |
