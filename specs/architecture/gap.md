---
type: "Spec Gap"
title: "Architecture Gap"
description: "Implementation and evidence gaps for Metal 4 DirectWireEncode over Shared-Ring architecture."
tags: [specs, gap, architecture, shared-ring]
---

# Architecture Gap

Domain-owned gap tracker for [`requirements.md`](requirements.md) and [`spec.md`](spec.md). Rollup: [root gap index](../gap.md).

## Active Architecture Gaps

| Area | Status | Current state | Missing work | Requirements |
|---|---|---|---|---|
| ARM64 / ARM64EC target readiness | partial | `aarch64-unix`/`aarch64-windows` build plumbing, POD Wine thunks, `vm_page_size`/`64 KiB` pool bounds, and `__arm64ec__` pause-intrinsic guards are implemented. | Add `cross/arm64ec-windows.ini` and cross-arch ABI/layout parity tests, audit host page-size assumptions on shared-ring mappings, and qualify an ARM64EC + FEX Wine runtime. | `R-ARCH-8.1`, `R-ARCH-8.4`–`8.7` |
| Source tree internal DAG follow-on | partial | `src/util/` acyclic bottom layer, `src/d3d9/{pe,wire,core,provider}/` split, `metal_base/` leaf extraction, pure-C++ `shader/` isolation, and style/boundary checks are enforced. | Decouple `src/d3d9/core/` from concrete `dxmt9::Device`/`dxmt9::perf` headers onto `BackendDevice` and break remaining runtime 2-cycles (`metal <-> resources`, `observations <-> tracing`). | `R-ARCH-9.2` |
