---
type: "Spec Gap"
title: "D3D8 Gap"
description: "Active implementation and verification gaps for the 32-bit x86 PE d3d8.dll shim."
tags: [specs, gap, d3d8]
---

# D3D8 Gap

Domain-owned active gap tracker for `d3d8.dll`. Use the
[root gap index](../gap.md) for cross-domain rollup. Underlying D3D9 / Metal 4
prerequisites (SM 1.x lowering and Tier 1/Tier 2 legacy compatibility features)
are tracked in [gap_d3d9.md](../d3d9/gap_d3d9.md).

## D3D8 Layer (`d3d8.dll`)

`src/d3d8/` implements the Option A-1 32-bit x86 PE `d3d8.dll` shim delegating
dynamically to in-process `d3d9.dll` via `LoadLibraryW(L"d3d9.dll")` +
`GetProcAddress("Direct3DCreate9")`, with zero `winemetal` imports and zero
macOS/Metal dependencies. Closed surfaces (removed from the active gap table):
exports (`R-D3D8-1.1`–`1.2`), factory & modes (`R-D3D8-2.1`–`2.5`), shader
handles & `D3DSIO_DCL` (`R-D3D8-3.1`–`3.11`), `D3DVSD_*` parser
(`R-D3D8-4.1`–`4.7`), state blocks & shadows (`R-D3D8-5.1`–`5.7`), RT/DS
binding (`R-D3D8-6.1`–`6.3`), `CopyRects`/descriptors (`R-D3D8-7.1`–`7.5`),
TSS/RS translation (`R-D3D8-8.1`–`8.3`), present/swap chains
(`R-D3D8-9.1`–`9.3`), caps clamping (`R-D3D8-10.1`–`10.2`), wrapper cache &
helpers (`R-D3D8-11.1`–`11.4`), and formal bindings (`F-D3D8-1.1`–`1.4`).
Evidence: `build-win32-x86-builtin/src/d3d8/d3d8.dll` (0 warnings, 5 exports),
`dxmt9-verify-tla-d3d8` (11/11 configs PASS), `dxmt9-verify-lean-d3d8` (41
core-only theorems PASS), `dxmt9-d3d8-lean-differential-spec` PASS,
`dxmt9-d3d8-conformance` (`20/20` cases), packaging/installer integration
(`package_app_local.py --require-d3d8`, `packaging/install.sh --d3d8`,
`scripts/install/install_heroic_wine.sh --wow64-d3d8-pe-build-dir`,
`.github/workflows/release.yml`), and four native D3D8.1 wild benchmarks
(*UT2003 Demo*, *Codecreatures Benchmark Pro*, *X2: The Threat Rolling Demo*,
*Final Fantasy XI Benchmark 3*) recorded in `docs/performance_arm64.md` and
`docs/performance_x86_64.md`.

| Area | Status | Requirements | Missing work / evidence |
|---|---|---|---|
| `D3DFMT_R8G8B8` policy | ⚠️ | `R-D3D8-7.6` | Open question `Q-D3D8-1` — decide shim-side `R8G8B8` ↔ `X8R8G8B8` CPU conversion vs rejection if a D3D8 title requires it. |
| `3DMark2001 SE` wild lane | ⚠️ | `R-D3D8-1.1`, `spec.md` §Verification | Complete/record full `app-d3d8-3dmark2001se` benchmark result alongside the 4 verified D3D8.1 benchmarks. |
