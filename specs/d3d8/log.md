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

## [2026-12-27] decision | Lock Option A-1 dynamic `d3d9.dll` wrapper (`Q-D3D8-2`) and establish formal-first + conformance/3DMark2001 SE baseline

- Context: Before scaffolding `src/d3d8/`, the team needed to resolve `Q-D3D8-2` (dynamic `d3d9.dll` binding vs. static PE frontend linkage) and stand up formal models and behavioral harnesses ahead of implementation.
- Decision: Resolve `Q-D3D8-2` to Option A-1: `d3d8.dll` binds to in-process `d3d9.dll` dynamically via `LoadLibraryW(L"d3d9.dll")` + `GetProcAddress("Direct3DCreate9")`, sharing one D3D9 runtime/cache without new `winemetal` bridge or Metal code. Model `F-D3D8-1.1`–`1.4` first in `formal/tla/d3d8/` (`D3d8WrapperCacheLifetime`, `D3d8HandleStateBlockProtocol`) and `formal/lean/Dxmt9D3d8/` (`dxmt9-d3d8-lean-oracle`), paired with a clean-room Wine-oracle PE conformance suite (`tests/conformance/d3d8/`) and a native D3D8 launcher for `3DMark2001 SE` (`app-d3d8-3dmark2001se`). Keep `Q-D3D8-1` (`D3DFMT_R8G8B8`) open.
- Consequences: `d3d8.dll` remains a thin 32-bit x86 PE shim; formal safety/liveness checks and the conformance/3DMark2001 SE harnesses exist and are runnable before any `src/d3d8/` code lands.
- References: [requirements](requirements.md), [spec](spec.md), [gap](gap.md)

## [2026-12-27] decision | Align `R-D3D8-3.5`/`3.6`/`3.9` undersized-buffer errors with Windows D3D8 runtime behavior

- Context: Running the Wine-oracle D3D8 conformance baseline revealed that MSDN's `D3DERR_MOREDATA` claim disagrees with real Windows D3D8 for `GetVertexShaderDeclaration`, `GetVertexShaderFunction`, and `GetPixelShaderFunction` (confirmed via Wine `dlls/d3d8/tests/device.c` and `dlls/d3d8/device.c`).
- Decision: Specify that when `pData != NULL` and `*pSizeOfData` is smaller than the stored byte size, all three getters return `D3DERR_INVALIDCALL` and leave `*pSizeOfData` unchanged (`pData == NULL` still writes the required byte size and returns `D3D_OK`).
- Consequences: `specs/d3d8/requirements.md` and `tests/conformance/d3d8/` now reflect actual Windows D3D8 ABI behavior ahead of `src/d3d8/` implementation.
- References: [requirements](requirements.md)

## [2026-12-28] decision | Land Option A-1 `src/d3d8/` shim, `@formal-binding` closure, and 11/11 Metal 4 conformance pass

- Context: With TLA+/TLC (`formal/tla/d3d8/`), Lean 4 (`formal/lean/Dxmt9D3d8/`), and the conformance/3DMark2001 SE harnesses verified, `src/d3d8/` was implemented to deliver a complete 32-bit x86 PE `d3d8.dll` shim over dxmt9's in-process `d3d9.dll`.
- Decision: Place `<windows.h>`-free translation helpers in `src/d3d8/d3d8_translate.hpp` (shared with native macOS `dxmt9-d3d8-lean-differential-spec`), isolate `<d3d9.h>` in `namespace d3d9` inside `d3d8_com_include.hpp`, bind `src/d3d8/{d3d8_translate.hpp,d3d8_resources.cpp,d3d8_device.cpp}` to `formal/MANIFEST.toml` `[[domain]] name = "d3d8"` and `formal/tla/MANIFEST.toml`, and stage `d3d8.dll` as pure PE native alongside builtin `d3d9.dll`/`winemetal_dxmt9.dll`/`winemetal_dxmt9.so` in `run_d3d8_conformance.py`.
- Consequences: `d3d8.dll` compiles cleanly with zero warnings and zero `winemetal` imports, passes all formal/differential/style audits (`dxmt9-verify-lean-d3d8`, `dxmt9-verify-tla-d3d8`, `dxmt9-d3d8-lean-differential-spec`), and passes `11/11` conformance checks on live Metal 4 (`hadron-0.4.1`, vs `8/11` WineD3D baseline). `Q-D3D8-1` (`D3DFMT_R8G8B8`), packaging deployment, and running the external `3DMark2001SE.exe` payload remain open.
- References: [requirements](requirements.md), [spec](spec.md), [gap](gap.md)
