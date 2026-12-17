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
| ARM64 / ARM64EC target readiness | partial | `aarch64-unix`/`aarch64-windows` and `arm64ec-windows` cross build files (`cross/`), POD Wine thunks, `vm_page_size`/`64 KiB` pool bounds, and `__arm64ec__` pause-intrinsic guards are implemented. | Add cross-arch ABI/layout parity tests, audit host page-size assumptions on shared-ring mappings, and qualify an ARM64EC + FEX Wine runtime. | `R-ARCH-8.1`, `R-ARCH-8.4`–`8.7` |
| Source tree internal DAG follow-on | partial | `src/util/` bottom layer, `d3d9/{pe,wire,core,provider}/` split, `metal_base/` leaf, pure-C++ `shader/`, and runtime DAG acyclicity (`metal`/`resources`, `observations`/`tracing`/`perf`) are locked in `audit_code_style.py`; `dxmt9::Device` owns resource lifecycle. | Decouple remaining `src/d3d9/core/` concrete `metal/`/`present/`/`perf/` includes if stricter layer isolation is needed. | `R-ARCH-9.2` |
