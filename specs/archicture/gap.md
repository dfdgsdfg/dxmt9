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
  implemented and formally verified across the active 277-config TLA+ suite.

## Active Architecture Gaps

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Next-generation ARM64 / ARM64EC target readiness | partial | `src/winemetal/unix/meson.build` (`aarch64-unix`), `src/winemetal/meson.build` (`aarch64-windows`), pointer-free POD thunks + `__wine_unix_call_wow64_funcs`, `Low4GBBlockPool::kMinBucketBytes` (`64 KiB`), `allocateDirectDynamicBuffer` (`vm_page_size` alignment), and prior art in `docs/research/arm64-metal-execution-paths.md` | Audit `__arm64ec__` pause intrinsics in `src/d3d9/pe/d3d9_pe_device_recorder.cpp`, add `cross/arm64ec-windows.ini` and cross-arch ABI/hash layout parity tests, audit host page-size assumptions on shared-ring mappings, and qualify an ARM64EC + FEX Wine runtime | `R-ARCH-8.1`–`8.7` |
| Mechanical include-graph boundary audit | partial | `scripts/check/audit_code_style.py` enforces PE→Apple/Metal and unix `WMTMemoryPointer` checks | Add mechanical include-graph check pinning `src/util/`, `src/d3d9/{pe,core,provider,bridge}/`, and `src/dxmt9/*` layering | `R-ARCH-9.5`–`9.6` |
