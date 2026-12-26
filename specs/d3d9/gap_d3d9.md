---
type: "Spec Gap"
title: "D3D9 API Coverage Inventory"
description: "Spec implementation and evidence gap tracker."
tags: [specs, gap, d3d9, api-coverage]
---

# D3D9 API Coverage Inventory

Per-item API gap tracker across Shader Bytecode (`A`), State (`B`), Formats/Caps/Display (`C`), and COM Methods (`D`). Companion to [D3D9 gap](gap.md) and [root gap index](../gap.md). Unlisted items inside each subsection are implemented and tested (`✅`).

Legend: `✅` implemented + tested | `⚠️` partial / narrow test / round-trip only | `🟡` intentional alias / Wine-compatible no-op/default | `🔵` explicit safe-reject | `🚫` explicit `E_NOTIMPL`/`D3DERR_INVALIDCALL` | `❌` unsupported / not implemented.

## Current status summary

| Class | Active gaps / documented boundaries |
|---|---|
| Unclassified silent drops | None open; remaining items below are partial implementations, explicit failures, or documented no-op/default contracts. |
| Explicit unsupported / safe-reject | Non-default `D3DDECLMETHOD` `1..6`, `D3DSPR_TEMPFLOAT16`, `D3DSPR_LABEL`, N-patch patch draws/RS, `SetConvolutionMonoKernel`, `ComposeRects`, `RegisterSoftwareDevice`, `D3DRS_ANTIALIASEDLINEENABLE`, `D3DSAMP_ELEMENTINDEX`/`DMAPOFFSET` ([D3D9 spec §2.2](spec.md#22-explicitly-unsupported-render-and-sampler-states)), and legacy color/bump/depth/video/`RAWZ`/`NVDB`/`R2VB` formats ([formats spec](formats/spec.md)). |
| Deferred partial surfaces | `ProcessVertices`/SWVP beyond covered FFP + programmable VS subsets (exotic texture/lighting/clipping/multi-instance/generic decl edges), `P8`/`A8P8` direct core storage (A8R8G8B8 backing + Metal compute LUT kernel `dxmt9_p8_expand_cs` available; PE conformance rerun pending unixlib fix), `D3DRS_MULTISAMPLEANTIALIAS`. |
| Intentional no-op / default contracts | `SetDialogBoxMode`, `ValidateDevice`, `PreLoad`, non-AUTOGEN `GenerateMipSubLevels`, `AddDirtyBox`, `Set/GetClipStatus` accumulation, `Set/GetNPatchMode`, `DeletePatch`, SwapChain Ex present stats, GPU thread priority, resource residency, cursor WindowServer integration. |

---

## A. Shader Bytecode + Vertex Declaration

### A.1 D3DSIO opcodes

All 96 named opcodes + 3 sentinels (`PHASE`/`COMMENT`/`END`) are defined and tested in `opcode_audit_spec`. Non-`✅` items:

| Opcode | Code | Status | Notes |
|---|---|---|---|
| `LOOP` | 27 | ⚠️ | Control-flow lowered; `opcode_audit_spec` marks fixed operand count unsupported (variable-count path). |
| `LABEL` | 30 | 🔵 | `LABEL` inlined when callable; `D3DSPR_LABEL` register kind safe-rejected (`LabelUnsupported`). |
| `SINCOS` | 37 | ⚠️ | Lowered; `opcode_audit_spec` marks fixed operand count unsupported. |
| `REP` | 38 | ⚠️ | Control-flow lowered; `opcode_audit_spec` marks fixed operand count unsupported. |

### A.2 D3DSPR register kinds

20 codes (`0..19`, with `3` = `ADDR`/`TEXTURE` and `6` = `TEXCRDOUT`/`OUTPUT`). Non-`✅` items:

| Kind | Code | Status | Notes |
|---|---|---|---|
| `CONST2` | 11 | 🟡 | Aliased to `ConstFloat` (Wine parity). |
| `CONST3` | 12 | 🟡 | Aliased to `ConstFloat`; no dedicated validation test. |
| `CONST4` | 13 | 🟡 | Aliased to `ConstFloat`; no dedicated validation test. |
| `TEMPFLOAT16` | 16 | 🔵 | Safe-rejected (`DecoderRejectReason::TempFloat16Unsupported`). |
| `LABEL` | 18 | 🔵 | Safe-rejected (`DecoderRejectReason::LabelUnsupported`). |

### A.3 D3DDECLTYPE

All 18 codes (`0..17`, including `UNUSED`) are implemented and covered by decoder/declaration/readback tests (`✅`).

### A.4 D3DDECLUSAGE

All 14 codes (`0..13`) are accepted for programmable VS declaration matching (including generic `TANGENT`, `BINORMAL`, `TESSFACTOR`, `FOG`, `DEPTH`, `SAMPLE`). FFP consumes only the fixed-function subset.

### A.5 D3DDECLMETHOD

`DEFAULT` (`0`) is consumed (`✅`). All non-default tessellator/N-patch/displacement methods explicit safe-reject (`🔵`):

| Method | Code | Status | Notes |
|---|---|---|---|
| `PARTIALU`..`LOOKUPPRESAMPLED` | `1..6` | 🔵 | Safe-rejected in `isSupportedDeclMethod` / `translateD3DBytecodeToShaderIR` (no Metal N-patch/displacement lowering). |

### A.6 Token modifiers

All 3 `D3DSPDM` destination modifiers (`NONE`, `SATURATE`, `PARTIALPRECISION` decoded/executed at exact FP32 per `specs/d3d9/shader/spec.md` §4, `MSAMPCENTROID`), predicate bit 28, all 14 `D3DSPSM` source modifiers (`0..13`), swizzle, relative addressing, write mask, and PS1.x coissue `CND` are implemented and tested (`✅`). Non-`CND` coissue executes serially as a scheduling hint.

### A.7 Section summary

`D3DSIO`: `99/99` defined/tested (`3` audit-only operand-count `⚠️`, `1` `🔵` label reg). `D3DSPR`: `20/20` defined (`15` `✅`, `3` `🟡` alias, `2` `🔵` safe-reject). `D3DDECLTYPE`: `18/18` `✅`. `D3DDECLUSAGE`: `14/14` programmable VS (`✅`), FFP subset only. `D3DDECLMETHOD`: `1` `✅`, `6` `🔵`. Modifiers: all destination/source modifiers covered.

---

## B. Render / Texture / Sampler / Transform / Light / Material State

### B.1 D3DRENDERSTATETYPE

All active raster, depth/stencil, blend, alpha-test, FFP lighting/fog, point-size, clip-plane, and MRT write-mask states are wired and consumed (`ANTIALIASEDLINEENABLE` is explicitly unsupported per [D3D9 spec §2.2](spec.md#22-explicitly-unsupported-render-and-sampler-states)). Non-`✅`/partial/stub items:

| State | Code | Status | Notes |
|---|---|---|---|
| `FILLMODE` (`D3DFILL_POINT`) | 8 | ✅ | `D3DFILL_SOLID` / `D3DFILL_WIREFRAME` use Metal fill modes; `D3DFILL_POINT` lowers via Metal 4 Mesh Shader (`dxmt9_mesh`, `topology::point`) with exact homogeneous clip-space projective culling and clamped `[[point_size]]`. |
| `LASTPIXEL` | 16 | 🟡 | Shadowed/round-tripped; accepted no-op (no Metal line last-pixel control). |
| `DITHERENABLE` | 26 | ✅ | Ordered 4×4 Bayer dithering in SSA IR (both Direct AIR & MSL) for 16-bit color RTs (`B5G6R5`, `BGR5A1`, `ABGR4`); zero overhead on 32-bit/FP16 RTs (`D3DPRASTERCAPS_DITHER` advertised). |
| `WRAP0`..`WRAP15` | `128..135`, `198..205` | ✅ | Shortest-arc cylindrical UV unwrapping via Metal 4 Mesh Shader (`dxmt9_mesh`, `topology::triangle`/`line`) across `texcoord0..7` and SM3 `extraVarying` `TEXCOORD8..15`; zero overhead when all wrap masks are `0`. |
| `MULTISAMPLEANTIALIAS` | 161 | ⚠️ | Shadow/default only (`D3DRS_MULTISAMPLEMASK` works; Metal MSAA is per-attachment). |
| `PATCHEDGESTYLE` | 163 | 🚫 | Shadowed only; N-patch deferred. |
| `DEBUGMONITORTOKEN` | 165 | 🟡 | Generic shadow slot only; debug-time no-op. |
| `TWEENFACTOR` | 170 | ✅ | FFP vertex tweening (`D3DVBF_TWEENING = 255`) interpolates `POSITION0`/`POSITION1` and `NORMAL0`/`NORMAL1` in `dxmt9_ffp_ir_lower.cpp` (both Direct AIR & MSL). |
| `POSITIONDEGREE` / `NORMALDEGREE` | `172`, `173` | 🚫 | Shadowed only; N-patch deferred. |
| `MINTESSELLATIONLEVEL`..`ENABLEADAPTIVETESSELLATION` | `178..184` | 🚫 | N-patch/adaptive tessellation unimplemented (`ADAPTIVETESS_Y` only carries vendor `ATOC` token). |
| Narrow unit-test breadth | various | ⚠️ | `CULLMODE`, `FOG*` (`COLOR`/`END`/`DENSITY`), `STENCILFAIL`/`ZFAIL`/`PASS`/`FUNC`, `CCW_STENCIL*`, `AMBIENT`, `POINTSPRITEENABLE`, `POINTSCALE*`, `SCISSORTESTENABLE`, `COLORWRITEENABLE`, `BLENDFACTOR` are wired in backend/encoders without isolated per-state specs. |

### B.2 D3DTEXTURESTAGESTATETYPE

8 stages (`0..7`). Core ops/args (`COLOR*`, `ALPHA*`, `ARG0`, `RESULTARG=TEMP`, `TEXCOORDINDEX`, `TEXTURETRANSFORMFLAGS`) and `BUMPENV*`/`CONSTANT` uniforms are wired; `ALPHAARG2`, `BUMPENVMAT*`, `BUMPENVL*`, and `CONSTANT` rely on indirect/probe coverage rather than dedicated per-field unit specs (`⚠️`).

### B.3 D3DSAMPLERSTATETYPE

16 fragment + 4 vertex samplers; `ADDRESS*`, `BORDERCOLOR`, `MAG`/`MIN`/`MIP` filters, `MIPMAPLODBIAS`, `MAXMIPLEVEL`, `MAXANISOTROPY`, and `SRGBTEXTURE` are wired (`BORDERCOLOR`/`MIPMAPLODBIAS`/`MAXMIPLEVEL`/`MAXANISOTROPY` pinned explicitly). `ELEMENTINDEX` (`12`) and `DMAPOFFSET` (`13`) are explicitly unsupported per [D3D9 spec §2.2](spec.md#22-explicitly-unsupported-render-and-sampler-states).

### B.4 D3DTRANSFORMSTATETYPE

All 266 codes (`VIEW`, `PROJECTION`, `TEXTURE0..7`, `WORLDMATRIX(0..255)`) map via `transformStateFromD3D`. `TEXTURE1..7` and `WORLDMATRIX(4..255)` (beyond active vertex-blend count) lack dedicated per-slot draw tests (`⚠️`).

### B.5 D3DLIGHT9 + D3DLIGHTTYPE

`D3DLIGHT_POINT`, `SPOT`, `DIRECTIONAL`, `LightEnable`, and all 13 `D3DLIGHT9` fields are defined, shadowed, and consumed by FFP/ProcessVertices lighting. Individual fields (`Diffuse`/`Specular`/`Ambient`/`Type`) rely on aggregate FFP lighting tests (`⚠️`).

### B.6 D3DMATERIAL9

All 5 fields (`Diffuse`, `Ambient`, `Specular`, `Emissive`, `Power`) are shadowed and consumed by FFP uniforms; no isolated material round-trip spec exists (`⚠️`).

### B.7 D3DVIEWPORT9

All 6 fields (`X`, `Y`, `Width`, `Height`, `MinZ`, `MaxZ`) are shadowed and consumed by encoder `setViewport`; no isolated viewport round-trip spec exists (`⚠️`).

### B.8 D3DCLIPSTATUS9

| Field | Status | Notes |
|---|---|---|
| `ClipUnion` / `ClipIntersection` | 🟡 | Wine-compatible default/no-op (`SetClipStatus` accepts without accumulating; `GetClipStatus` returns defined default; pinned by `core_device_com_spec`). |

### B.9 D3DGAMMARAMP

Shadowed, bridged via unix call, and applied to non-identity present path (`core_d3d9_gamma_ramp_spec` `✅`); identity ramp keeps fast path.

### B.10 Section summary

Active RS, TSS, Sampler (`0..11`), Transform, Light, Material, Viewport, and GammaRamp paths are wired into `draw_state` / `pipeline_cache` / `direct_metal_encoder`. Remaining open gaps: `MULTISAMPLEANTIALIAS`, N-patch RS, and `D3DCLIPSTATUS9` accumulation (intentional no-op).

---

## C. Format + Caps + Present Parameters + Display Mode

### C.1 D3DFORMAT — Standard color/alpha (`UNKNOWN` .. `A16B16G16R16`)

`UNKNOWN`, `A8R8G8B8`, `X8R8G8B8`, `R5G6B5`, `X1R5G5B5`, `A1R5G5B5`, `A4R4G4B4`, `X4R4G4B4` (optional, default-enabled via `d3d9.supportX4R4G4B4`), `A8`, `A2B10G10R10` (optional), `A8B8G8R8`, `X8B8G8R8`, `G16R16`, `A2R10G10B10`, `A16B16G16R16` are mapped and used (`6` formats use conformance/indirect test coverage rather than dedicated caps specs). `R3G3B2` and `A8R3G3B2` are explicitly unsupported per [formats spec](formats/spec.md). Explicit safe-reject:

| Format | Code | Status | Notes |
|---|---|---|---|
| `R8G8B8` | 20 | 🔵 | Explicit `FormatClass::Unsupported`; `CheckDeviceFormat` rejects any non-zero usage. |

### C.2 D3DFORMAT — Palette / Luminance / Bumpmap / etc.

`L8`, `A8L8`, `A4L4` (upload-expanded to `RG8Unorm`), `V8U8`, `Q8W8V8U8`, `V16U16`, `L16`, `L6V5U5`, `X8L8V8U8`, `CxV8U8` (upload-expanded to `RGBA16Float` with `A=1`), and `Q16W16V16U16` (`RGBA16Snorm`) map to Metal formats; `A2W10V10U10` is explicitly unsupported per [formats spec](formats/spec.md). Remaining gaps:

| Format | Code | Status | Notes |
|---|---|---|---|
| `A8P8` / `P8` | 40, 41 | ⚠️ | PE caps/locks/expansion onto `A8R8G8B8` work for 2D/cube/volume + `UpdateTexture` + `ProcessVertices`; direct core storage unsupported; Wine conformance visual rerun pending unixlib fix. |

### C.3 D3DFORMAT — Depth/stencil

`D16_LOCKABLE`, `D32`, `D24S8` (Apple-silicon `Depth32Float_Stencil8` fallback), `D24X8`, `D16`, `D32F_LOCKABLE`, `D32_LOCKABLE` (`Depth32Float`), and `D24FS8` (optional) map to Metal depth/stencil formats. `D15S1`, `D24X4S4`, and `S8_LOCKABLE` are explicitly unsupported per [formats spec](formats/spec.md).

### C.4 D3DFORMAT — FOURCC standard (video + DXT)

`DXT1`..`DXT5` map to `BC1`..`BC3` (`✅`, alpha premul `DXT2`/`DXT4` map to `BC2`/`BC3`). Planar/packed YUV offscreen plain surfaces (`YV12`, `NV12`, `YUY2`, `UYVY`) decode to RGB via limited-range BT.601 `StretchRect` (`✅`); legacy formats (`RGBG`, `GRGB`, `MET1`) remain explicitly unsupported per [formats spec](formats/spec.md).

### C.5 D3DFORMAT — Index buffer + reserved

`INDEX16`, `INDEX32`, and float formats `R16F`, `G16R16F`, `A16B16G16R16F`, `R32F`, `G32R32F`, `A32B32G32R32F` are mapped and used (`✅`).

### C.6 D3DFORMAT — FOURCC vendor pseudo (`INTZ`, `DF16`, etc.)

`INTZ`, `DF16`, `DF24`, `RESZ`, `NULL`, `ATOC`, `GET4` (unadvertised runtime gather), `GET1`, `ATI1`, `ATI2` are implemented and verified. Non-implemented (`R2VB` is explicitly unsupported alongside `RAWZ` and `NVDB` per [formats spec](formats/spec.md)):

| Format | Code | Status | Notes |
|---|---|---|---|
| `RAWZ` / `NVDB` | FOURCC | 🚫 | Explicitly classified unsupported (`NOTAVAILABLE`; Metal lacks raw depth / depth-bounds). |

### C.7 D3DCAPS9 fields

75 `D3DCAPS9` fields populated (`D3DPRASTERCAPS_DITHER` and `D3DPTADDRESSCAPS_MIRRORONCE` enabled; `READ_SCANLINE`, hardware cursor, displacement-map/adaptive-tessellation bits deliberately clear). Open test/semantics notes:

| Field | Status | Notes |
|---|---|---|
| `AdapterOrdinal`, `MaxNpatchTessellationLevel`, `MasterAdapterOrdinal`, `AdapterOrdinalInGroup`, `NumberOfAdaptersInGroup` | 🟡 | Fixed defaults (`0`/`0.0f`/`1`) on single-adapter Macs; acceptable. |
| `PresentationIntervals` | ⚠️ | Exposes `IMMEDIATE\|ONE\|TWO` (`0x80000003`); validator also accepts `THREE`/`FOUR` (clamped to `TWO`). |
| Unpinned caps fields (~54 of 75) | ⚠️ | Core/conformance pin ~21 fields explicitly; remaining capability masks lack per-bit unit specs. |

### C.8 D3DPRESENT_PARAMETERS

All 14 fields mapped via `ppFromC` and validated. Partial backend semantics:

| Field | Status | Notes |
|---|---|---|
| `MultiSampleQuality` | ⚠️ | Preserved/reported; Metal does not expose vendor-specific quality modes beyond sample count. |
| `Flags` | ⚠️ | Preserved/reported; individual `D3DPRESENTFLAG_*` backend effects need per-flag audit. |
| `FullScreen_RefreshRateInHz` | ⚠️ | Preserved/reported; does not constrain host present cadence. |
| `PresentationInterval` | ⚠️ | Validates `DEFAULT`..`FOUR`+`IMMEDIATE`; only `Immediate`/`Default`/`Two` alter cadence. |

### C.9 D3DDISPLAYMODE / D3DDISPLAYMODEEX

⚠️ The PE factory uses [Wine display modes](spec.md#12-wine-display-modes) for available sizes, refresh rates and scanline order. Current settings include Wine rotation. Runtime evidence covers a single progressive display on builtin x64 and WoW64. See [open verification gaps](gap.md).

### C.10 D3DADAPTER_IDENTIFIER9

All 10 fields implemented (`DeviceIdentifier` stable per adapter; `WHQLLevel = 0`; env overrides for driver/name/vendor/device IDs). `DeviceName` comes from the mapped Wine monitor. `SubSysId=0` and `Revision=0` remain fixed defaults (`🟡`).

### C.11 D3DRASTER_STATUS

| Field | Status | Notes |
|---|---|---|
| `InVBlank` / `ScanLine` | 🟡 | `GetRasterStatus` returns synthetic monotonic estimate (no WindowServer scanline; `D3DCAPS_READ_SCANLINE` clear). |

### C.12 Section summary

`D3DFORMAT`: `50/72` defined and runtime-used (including `Q16W16V16U16`, `D32_LOCKABLE`, `X4R4G4B4`, `A4L4`, `L6V5U5`, `X8L8V8U8`, and `CxV8U8`); `R8G8B8`/`RAWZ`/`NVDB`/`R2VB` and remaining legacy packed color, bump, depth, and video formats are explicitly classified unsupported in [formats spec](formats/spec.md); `P8`/`A8P8` use A8R8G8B8 backing. `D3DCAPS9`, `D3DPRESENT_PARAMETERS`, `D3DDISPLAYMODE`, `D3DADAPTER_IDENTIFIER9`, `D3DRASTER_STATUS` are wired with documented single-adapter/synthetic defaults and remaining `Flags`/`RefreshRate`/`PresentationInterval` semantic gaps.

---

## D. COM Interface Methods

225 unique COM vtbl slots across `D.1`–`D.21`: `194` implemented (plus `13` partial, `23` Wine-compatible no-op/default `🟡`, `10` explicit error/stub `❌`, excluding already-covered methods). Only non-`✅` slots are itemized below.

### D.1 IUnknown (3 methods)

All 3 methods implemented and tested (`✅`).

### D.2 IDirect3D9 (14 methods)

| Method | Status | Notes |
|---|---|---|
| `RegisterSoftwareDevice` | 🚫 | Returns `D3DERR_INVALIDCALL` (unsupported; Wine parity). |
| Factory validation breadth (`CheckDeviceType`, `GetAdapterMonitor`, etc.) | ⚠️ | PE returns the primary Wine monitor for adapter zero and validates fullscreen membership against that adapter’s modes. See [D3D9 gap](gap.md). |
| `GetAdapterModeCount`, `EnumAdapterModes`, `GetAdapterDisplayMode` | ⚠️ | PE snapshots indexed Wine modes per factory and queries the desktop on each call. See §C.9. |

### D.3 IDirect3D9Ex (5 additional methods)

⚠️ Ex creation gates the interface. Base and Ex share the §C.9 snapshot. Further `CreateDeviceEx` and Wine `d3d9ex.c` coverage remains open in [D3D9 gap](gap.md).

### D.4 IDirect3DDevice9 (119 methods)

| Method | Status | Notes |
|---|---|---|
| `SetCursorProperties` / `SetCursorPosition` / `ShowCursor` | 🟢 | PE drives Win32 color `HCURSOR` via `CreateIconIndirect` / `SetCursor` / `SetCursorPos` (`D3DCURSORCAPS_COLOR` advertised; `Reset`/`ResetEx`/dtor destroy handle). |
| `SetDialogBoxMode` | 🟡 | Logs only, returns `S_OK`. |
| `ValidateDevice` | 🟡 | Writes `*pPasses = 1`, returns `S_OK` without validation. |
| `SetNPatchMode` / `GetNPatchMode` / `DeletePatch` | 🟡 | N-patch unsupported (`S_OK` / `0.0f` no-op). |
| `DrawRectPatch` / `DrawTriPatch` | 🚫 | Returns `D3DERR_INVALIDCALL` (patch tessellation unsupported). |
| `SetClipStatus` / `GetClipStatus` | 🟡 | No hardware clip accumulation (defined default). |
| `ProcessVertices` | ⚠️ | FFP + covered programmable VS + `TEXLDL` + P8/A8P8 + lighting/blend work; exotic edge cases deferred. |
| `SetPaletteEntries` / `GetPaletteEntries` / `SetCurrentTexturePalette` / `GetCurrentTexturePalette` | ⚠️ | Expanded to `A8R8G8B8` backing for P8/A8P8; direct core storage unsupported. |

### D.5 IDirect3DDevice9Ex (15 additional methods)

| Method | Status | Notes |
|---|---|---|
| `SetConvolutionMonoKernel` / `ComposeRects` | 🚫 | Returns `E_NOTIMPL`. |
| `GetGPUThreadPriority` / `SetGPUThreadPriority` | 🟡 | Returns `*p = 0` + `S_OK` / `S_OK`. |
| `CheckResourceResidency` | 🟡 | Returns `S_OK`. |
| Shared handle creation (`D3DPOOL_DEFAULT` across processes) | ✅ | Supports same-process opaque tokens, macOS `IOSurface` 2D cross-process shared textures, and DXMT (D3D11) ↔ D3D9Ex shared 2D texture interop via `MTLSharedTextureHandle` Mach bootstrap + 112-byte D3DKMT `SharedResourceData` (`__builtin_bswap64(registryID)` LUID parity). |

### D.6 IDirect3DResource9 (8 methods)

| Method | Status | Notes |
|---|---|---|
| `PreLoad` | 🟡 | No-op (`S_OK`) across resource types. |

### D.7 IDirect3DBaseTexture9 (6 additional methods)

Implemented (`✅`); non-AUTOGEN `GenerateMipSubLevels` uses Wine-compatible no-op (`🟡`).

### D.8 IDirect3DTexture9 (5 additional methods)

Implemented (`✅`); P8/A8P8 `LockRect` expands palette shadow onto `A8R8G8B8` backing (`⚠️`).

### D.9 IDirect3DCubeTexture9 (5 additional methods)

Implemented (`✅`); P8/A8P8 `LockRect` expands palette shadow onto `A8R8G8B8` backing (`⚠️`).

### D.10 IDirect3DVolumeTexture9 (5 additional methods)

| Method | Status | Notes |
|---|---|---|
| `AddDirtyBox` | 🟡 | Returns `S_OK`; uploads driven by unlock/recorder paths. |

### D.11 IDirect3DVertexBuffer9 (3 additional methods)

All 3 methods implemented (`✅`).

### D.12 IDirect3DIndexBuffer9 (3 additional methods)

All 3 methods implemented (`✅`).

### D.13 IDirect3DSurface9 (6 additional methods)

All 6 methods implemented (`✅`).

### D.14 IDirect3DVolume9 (4 additional methods)

All 4 methods implemented (`✅`).

### D.15 IDirect3DSwapChain9 (7 additional methods)

Implemented (`✅`); owned headless target (`HeadlessPresentOutput`) implemented for NULL/desktop windows, with Wine `Present` validation breadth tracked in [D3D9 gap](gap.md).

### D.16 IDirect3DSwapChain9Ex (3 additional methods)

| Method | Status | Notes |
|---|---|---|
| `GetLastPresentCount` / `GetPresentStats` | ⚠️ | Tracks monotonic per-swapchain present counts and `QueryPerformanceCounter` timestamps (reset on `Reset`/`ResetEx`, `NULL` returns `D3DERR_INVALIDCALL`); GPU vsync refresh counter parity remains approximated by present count. |

### D.17 IDirect3DQuery9 (5 methods)

Implemented (`✅`); `MTL4CounterHeap`-backed `TIMESTAMP` plus `TIMESTAMPDISJOINT`/`TIMESTAMPFREQ` implemented; deferred END promotion and driver-fault recovery tracked in [D3D9 gap](gap.md).

### D.18 IDirect3DStateBlock9 (3 methods)

Implemented (`✅`); full Wine `test_state_block_savedstates` sweep open.

### D.19 IDirect3DVertexDeclaration9 (2 methods)

All 2 methods implemented (`✅`).

### D.20 IDirect3DVertexShader9 (2 methods)

All 2 methods implemented (`✅`).

### D.21 IDirect3DPixelShader9 (2 methods)

All 2 methods implemented (`✅`).

### D.22 Section Summary

225 unique COM vtbl slots across 21 interfaces: `194` implemented (including partial breadth/EX shared-handle/P8 tracks), `23` intentional Wine-compatible no-op/default stubs (`🟡`), and `8`/`10` explicit unsupported/error stubs (`🚫`/`RegisterSoftwareDevice`/`Draw*Patch`/`SetConvolutionMonoKernel`/`ComposeRects`).
