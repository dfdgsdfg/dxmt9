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

No `src/d3d8/` implementation, build target, formal model, or Wine D3D8
conformance harness exists yet.

| Area | Status | Requirements | Missing work / evidence |
|---|---|---|---|
| Entry point & exports | ❌ | `R-D3D8-1.1`, `R-D3D8-1.2` | 32-bit PE `d3d8.dll` exports (`Direct3DCreate8` with `0x80000000` mask for SDK `120`/`220`, `Validate{Pixel,Vertex}Shader`, `DebugSetMute`, `D3D8GetSWInfo`). |
| `IDirect3D8` factory & modes | ❌ | `R-D3D8-2.1`–`2.5` | `D3DADAPTER_IDENTIFIER8` + WHQL inversion, 5-arg `CheckDeviceMultiSampleType`, `D3DPRESENT_PARAMETERS8` (`Flags`, `COPY_VSYNC`), flattened `EnumAdapterModes`, `RegisterSoftwareDevice` stub. |
| Shader handle tables & `D3DSIO_DCL` | ❌ | `R-D3D8-3.1`–`3.11` | `D3DFVF_RESERVED0` bit-0 VS/FVF dispatch, raw decl/bytecode retention, `vs_1_1` `D3DSIO_DCL` synthesis, PS table, `*Constant` delegation. |
| `D3DVSD_*` parser | ❌ | `R-D3D8-4.1`–`4.7` | Bounds-checked `D3DVSD_TOKENTYPE` decoder, `REG` bitfield mapping, `SKIP` = `count * 4`, `CONSTMEM` payload skip/replay, `EXT` skip, `TESSELLATOR`/`STREAM_TESS` reject. |
| State blocks & shadows | ❌ | `R-D3D8-5.1`–`5.7` | Token table wrapping `IDirect3DStateBlock9` plus shadow capture/replay for `BaseVertexIndex`, VS/PS/FVF, `ZBIAS`, `SWVP`, `PATCHSEGMENTS`, and obsolete RS. |
| RT / DS binding | ❌ | `R-D3D8-6.1`–`6.3` | `SetRenderTarget` preserving current RT when `pRT == NULL`, wrapped `GetRenderTarget` / `GetDepthStencilSurface`. |
| Resources, descriptors & `CopyRects` | ❌ | `R-D3D8-7.1`–`7.6` | `Create{RenderTarget,DepthStencilSurface,ImageSurface}`, 4-path `CopyRects`, D3D8 `Size`-bearing `GetDesc`, `R8G8B8` policy (`Q-D3D8-1`). |
| TSS / RS translation | ❌ | `R-D3D8-8.1`–`8.3` | 10-index `D3DTSS_*` ↔ `D3DSAMP_*` table; `ZBIAS`, `SWVP`, `PATCHSEGMENTS`, and obsolete D3D8 RS shadowing. |
| Present & swap chains | ❌ | `R-D3D8-9.1`–`9.3` | Device `Present`, `GetBackBuffer(0, ...)`, `CreateAdditionalSwapChain` + `IDirect3DSwapChain8` wrapper. |
| Capabilities clamping | ❌ | `R-D3D8-10.1`, `R-D3D8-10.2` | `D3DCAPS8` projection (`MaxPixelShaderValue`), VS `<= 1.1` / PS `<= 1.4` / `MaxVertexShaderConst <= 256`, strip `D3DCAPS2_CANAUTOGENMIPMAP`, no MRT/queries. |
| Wrappers, bindings & helpers | ❌ | `R-D3D8-11.1`–`11.4` | Private-data identity cache, `IUnknown`-rooted `Surface8`/`Volume8`, `BaseVertexIndex` & stream-offset injection, `GetFrontBuffer`/`ProcessVertices`/`DiscardBytes`/`GetInfo`, pass-throughs. |
| Formal models & proofs | ❌ | `F-D3D8-1.1`–`1.4` | Lean 4 `D3d8DeclSemantics`, `D3d8HandleStateBlockSemantics`, `D3d8StateTranslateSemantics`, `ComOwnershipVramSemantics` wrapper extension, generated headers, host differential specs. |
| Build, deploy & tests | ❌ | `R-D3D8-1.1`, `spec.md` §Verification | `meson.build` `i686-windows` target (`Q-D3D8-2`), `packaging/` deployment entry, host unit tests, Wine `dlls/d3d8/tests/{device,visual}.c` WoW64 conformance. |
