---
type: "Spec Log"
title: "D3D8 Log"
description: "Accepted architectural decisions for the D3D8 compatibility shim."
tags: [specs, log, d3d8]
---

# D3D8 Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-12-26] decision | Align D3D8 shim contracts with Windows D3D8 ABI and D3D9 delegation boundary

- Context: The initial `specs/d3d8/` draft contained ABI mismatches against Windows Direct3D 8 headers (`handle < 16` FVF test, inverted `D3DVSD_REG` bit shifts, off-by-one `D3DVSD_SKIP`, skipped `D3DVSD_CONST` payload words, missing `vs_1_1` `D3DSIO_DCL` synthesis, `D3DPRESENT_PARAMETERS8` / `EnumAdapterModes` / `SetIndices` `BaseVertexIndex` / `SetRenderTarget(NULL, ds)` / `CopyRects` / `D3DRS_ZBIAS` gaps, and wrong `IDirect3DSurface8`/`Volume8` inheritance) and lacked `R-VERIF-41.1` formal proof obligations.
- Decision: Lock `d3d8.dll` as a 32-bit x86 PE-only (`i686-windows` / WoW64) shim delegating exclusively to dxmt9's in-process `IDirect3D9`/`IDirect3DDevice9` layer (zero new `winemetal` bridge or Metal work), correct all D3D8 ABI/token/state contracts in `requirements.md` and `spec.md`, record open choices (`Q-D3D8-1` `D3DFMT_R8G8B8`, `Q-D3D8-2` `d3d9.dll` binding), and declare domain-owned formal obligations `F-D3D8-1.1`–`1.4`.
- Consequences: Future `src/d3d8/` work inherits dxmt9's existing recorder, SM 1.x shader lowering, and Tier 1/Tier 2 legacy compatibility pack without bridge churn, while `D3DVSD_*` parsing, `D3DSIO_DCL` synthesis, handle/state-block shadows, state mappings, and wrapper identity caching become independently provable and host-testable before WoW64 Wine `d3d8` conformance.
- References: [requirements](requirements.md), [spec](spec.md), [gap](gap.md)
