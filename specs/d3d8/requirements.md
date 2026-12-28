---
type: "Spec Requirements"
title: "D3D8 Layer Requirements"
description: "Normative Windows D3D8 ABI compatibility, D3D9 delegation, and formal proof obligations for d3d8.dll."
tags: [specs, d3d8, requirements]
---

# D3D8 Layer Requirements

`d3d8.dll` is a 32-bit x86 PE-only (`i686-windows` / WoW64) translation shim
that adapts the Windows `IDirect3D8` / `IDirect3DDevice8` COM surface onto
dxmt9's in-process `IDirect3D9` / `IDirect3DDevice9` layer (`d3d9.dll`). It
MUST NOT call Metal, Objective-C, macOS APIs, or `winemetal_dxmt9.so` directly.
All GPU execution, SM 1.x shader lowering (`vs_1_1`, `ps_1_1`–`ps_1_4`), and
Tier 1 / Tier 2 legacy rendering compatibility features (`D3DTADDRESS_MIRRORONCE`,
`D3DRS_CLIPPING=FALSE`, legacy packed/bump formats, `D3DRS_TWEENFACTOR`,
`D3DRS_DITHERENABLE`, `D3DFILL_POINT` / `D3DRS_WRAP0..15` Mesh Shaders, and
`P8`/`A8P8` GPU palette expansion) are owned by the existing D3D9 and Metal 4
layers.

Compatibility scope: Windows Direct3D 8.0 / 8.1 public COM ABI and Wine
`dlls/d3d8/tests/*` behavioral oracles, running inside dxmt9's PE-side shim
layer. See [spec](spec.md), [gap](gap.md), [log](log.md), and background
notes in [dx8-api.md](../../docs/research/dx8-api.md).

---

## 1. Entry Point and PE Exports

**R-D3D8-1.1** `d3d8.dll` MUST be built as a 32-bit x86 PE (`i686-windows`)
and export `Direct3DCreate8(UINT SDKVersion)` using `stdcall` linkage. It MUST
mask bit 31 (`0x80000000`, `D3D_DEBUG_INFO`) when validating `SDKVersion` and
MUST accept both DirectX 8.1 (`D3D_SDK_VERSION = 220`) and DirectX 8.0 (`120`).
For supported versions it MUST acquire an `IDirect3D9*` via
`Direct3DCreate9(D3D_SDK_VERSION)` and return a valid `IDirect3D8*` wrapper.
For unsupported versions or factory initialization failure it MUST return
`NULL`.

**R-D3D8-1.2** `d3d8.dll` MUST export the Wine/Windows D3D8 auxiliary entry
points with `stdcall` linkage:

- `ValidatePixelShader(pPixelShader, pCaps, ReturnErrors, ppErrors)`
- `ValidateVertexShader(pVertexShader, pDeclaration, pCaps, ReturnErrors, ppErrors)`
- `DebugSetMute()`
- `D3D8GetSWInfo()`

`ValidatePixelShader` and `ValidateVertexShader` MUST return `D3D_OK` for
non-null shader inputs (clearing `*ppErrors` when `ppErrors` is non-null) and
`E_FAIL` when the shader bytecode pointer is `NULL`. `DebugSetMute` and
`D3D8GetSWInfo` MUST be loader-safe stubs without touching backend state.

---

## 2. `IDirect3D8` Factory

**R-D3D8-2.1** `GetAdapterCount`, `GetAdapterDisplayMode`, and
`GetAdapterMonitor` MUST delegate to `IDirect3D9` and return identical data
(exposing `D3DFMT_X8R8G8B8` / `D3DFMT_R5G6B5` adapter formats per `R-CORE-1.8`).
`GetAdapterIdentifier(Adapter, Flags, pIdentifier)` MUST translate
`D3DADAPTER_IDENTIFIER9` into `D3DADAPTER_IDENTIFIER8` (omitting D3D9's
`DeviceName[32]` field) and MUST map D3D8's inverted `D3DENUM_NO_WHQL_LEVEL`
(`0x2`) flag to D3D9's `D3DENUM_WHQL_LEVEL` semantics (`flags9 = (Flags & 0x2)
? 0 : 0x2`).

**R-D3D8-2.2** `CheckDeviceFormat`, `CheckDeviceType`,
`CheckDepthStencilMatch`, and `GetDeviceCaps` MUST delegate to `IDirect3D9`,
with `GetDeviceCaps` clamping the output per `R-D3D8-10.1`–`10.2`.
`CheckDeviceMultiSampleType(Adapter, DeviceType, SurfaceFormat, Windowed,
MultiSampleType)` (5-argument D3D8 signature) MUST delegate to D3D9 with
`pQualityLevels = NULL`.

**R-D3D8-2.3** `CreateDevice`, `Reset`, and `CreateAdditionalSwapChain` MUST
translate `D3DPRESENT_PARAMETERS8` to `D3DPRESENT_PARAMETERS9`:

- Preserve `Flags` (`D3DPRESENTFLAG_*`).
- Inject `MultiSampleQuality = 0`.
- Rename `FullScreen_PresentationInterval` to `PresentationInterval`.
- Map `D3DSWAPEFFECT_COPY_VSYNC` (`4`) to `D3DSWAPEFFECT_COPY` (`3`) and force
  `PresentationInterval = D3DPRESENT_INTERVAL_ONE` when `Windowed == FALSE`.
- Write back normalized back-buffer dimensions, format, and count into the
  caller's `D3DPRESENT_PARAMETERS8` on success (preserving D3D8 swap-effect
  representation when applicable).

**R-D3D8-2.4** `GetAdapterModeCount(Adapter)` and
`EnumAdapterModes(Adapter, Mode, pMode)` (which take no `D3DFORMAT` argument in
D3D8) MUST expose an immutable per-adapter flattened snapshot over the eligible
D3D8 adapter formats (`D3DFMT_X8R8G8B8`, `D3DFMT_R5G6B5`), matching the
discovery and bounds rules of `R-CORE-1.8.2`–`1.8.3` in
[d3d9 requirements](../d3d9/requirements.md). Out-of-range `Mode` indices MUST
return `D3DERR_INVALIDCALL` without modifying `*pMode`.

**R-D3D8-2.5** `IDirect3D8::RegisterSoftwareDevice` MUST return
`D3DERR_INVALIDCALL`.

---

## 3. Shader Handle Table and Bytecode Translation

D3D8 identifies vertex and pixel shaders with opaque `DWORD` handles rather
than COM objects. `D3DFVF_RESERVED0` (`0x0001`) MUST be the discriminator for
vertex shader handles versus FVF codes.

**R-D3D8-3.1** `CreateVertexShader(pDeclaration, pFunction, pHandle, Usage)`
MUST:

1. Validate non-null `pDeclaration` and `pHandle`, then parse the `D3DVSD_*`
   declaration stream per `R-D3D8-4.1`–`4.7`.
2. Call `IDirect3DDevice9::CreateVertexDeclaration` with the translated
   `D3DVERTEXELEMENT9[]` array.
3. If `pFunction != NULL`, synthesize D3D9 `D3DSIO_DCL` tokens per `R-D3D8-3.11`
   into a temporary bytecode copy and call
   `IDirect3DDevice9::CreateVertexShader`.
4. Allocate a unique non-zero `DWORD` handle with bit 0 (`D3DFVF_RESERVED0 =
   0x0001`) set so it is strictly disjoint from all valid FVF codes.
5. Retain the `IDirect3DVertexDeclaration9*`, optional
   `IDirect3DVertexShader9*`, unmodified raw declaration token stream,
   unmodified raw shader bytecode, and parsed `D3DVSD_CONST` records in the
   vertex shader table, and write the handle to `*pHandle`.

**R-D3D8-3.2** `DeleteVertexShader(Handle)` MUST reject handles with
`(Handle & D3DFVF_RESERVED0) == 0` or absent from the table with
`D3DERR_INVALIDCALL`. For valid entries it MUST clear the active binding if
currently selected, release the retained `IDirect3DVertexShader9*` and
`IDirect3DVertexDeclaration9*`, and remove the entry from the table.

**R-D3D8-3.3** `SetVertexShader(Handle)` MUST discriminate using bit 0
(`D3DFVF_RESERVED0 = 0x0001`), NOT numeric threshold comparisons such as
`Handle < 16`:

- If `(Handle & D3DFVF_RESERVED0) == 0`: treat `Handle` as an FVF code; call
  `IDirect3DDevice9::SetFVF(Handle)` and
  `IDirect3DDevice9::SetVertexShader(NULL)`.
- If `(Handle & D3DFVF_RESERVED0) != 0`: look up `Handle` in the vertex shader
  table (returning `D3DERR_INVALIDCALL` if absent), call
  `IDirect3DDevice9::SetVertexDeclaration(pDecl9)` and
  `IDirect3DDevice9::SetVertexShader(pVS9)` (passing `NULL` for decl-only
  handles), and replay any stored `D3DVSD_CONST` records via
  `IDirect3DDevice9::SetVertexShaderConstantF`.

**R-D3D8-3.4** `GetVertexShader(pHandle)` MUST return the currently active
vertex shader handle or FVF code, and MUST return `D3DERR_INVALIDCALL` if
`pHandle == NULL`.

**R-D3D8-3.5** `GetVertexShaderDeclaration(Handle, pData, pSizeOfData)` MUST
return the unmodified raw D3D8 `D3DVSD_*` token stream captured at creation.
When `pData == NULL`, it MUST write the required byte size to `*pSizeOfData` and
return `D3D_OK`. When `pData != NULL` and `*pSizeOfData` is smaller than the
stored byte size, it MUST return `D3DERR_INVALIDCALL` and leave `*pSizeOfData`
unchanged (matching Windows D3D8 runtime behavior rather than MSDN's
`D3DERR_MOREDATA` claim).

**R-D3D8-3.6** `GetVertexShaderFunction(Handle, pData, pSizeOfData)` MUST
return the unmodified raw D3D8 bytecode (without synthetic `D3DSIO_DCL` tokens)
with the same `pData == NULL` size-query and undersized-buffer
(`D3DERR_INVALIDCALL` with `*pSizeOfData` unchanged) semantics as `R-D3D8-3.5`.
For declaration-only handles it MUST report size `0`.

**R-D3D8-3.7** `CreatePixelShader(pFunction, pHandle)` MUST validate non-null
inputs, call `IDirect3DDevice9::CreatePixelShader`, store the resulting
`IDirect3DPixelShader9*` alongside a copy of the raw bytecode under a unique
non-zero handle, and write the handle to `*pHandle`.

**R-D3D8-3.8** `DeletePixelShader(Handle)` MUST reject `Handle == 0` or unknown
handles with `D3DERR_INVALIDCALL`, unbind if active, release the retained
`IDirect3DPixelShader9*`, and remove the entry.

**R-D3D8-3.9** `SetPixelShader(Handle)` MUST call
`IDirect3DDevice9::SetPixelShader(NULL)` when `Handle == 0`, otherwise look up
the entry (returning `D3DERR_INVALIDCALL` if absent) and bind `pPS9`.
`GetPixelShader(pHandle)` MUST return the active handle (or `0`), and
`GetPixelShaderFunction(Handle, pData, pSizeOfData)` MUST return the raw
bytecode with the same `pData == NULL` size-query and undersized-buffer
(`D3DERR_INVALIDCALL` with `*pSizeOfData` unchanged) semantics as `R-D3D8-3.5`.

**R-D3D8-3.10** `SetVertexShaderConstant`, `GetVertexShaderConstant`,
`SetPixelShaderConstant`, and `GetPixelShaderConstant` MUST delegate to the
corresponding `IDirect3DDevice9::*ConstantF` methods using float4 register
counts.

**R-D3D8-3.11** Because D3D8 `vs_1_1` bytecode omits `D3DSIO_DCL` input
declarations, `CreateVertexShader` MUST synthesize D3D9 `D3DSIO_DCL` token
pairs from the parsed `D3DVSD_REG` bindings immediately after the `vs_1_1`
version token in a temporary buffer before calling
`IDirect3DDevice9::CreateVertexShader`. It MUST NOT mutate caller memory or
the raw bytecode stored for `GetVertexShaderFunction`.

---

## 4. Vertex Declaration Parser (`D3DVSD_*`)

**R-D3D8-4.1** The parser MUST perform bounds-checked decoding of the `DWORD`
token stream using `tokenType = (tok >> 29) & 0x7`:

| `tokenType` | Meaning | Handling |
|---|---|---|
| `0` | `D3DVSD_TOKEN_NOP` | Advance 1 `DWORD` |
| `1` | `D3DVSD_TOKEN_STREAM` | Stream binding (`R-D3D8-4.2`) |
| `2` | `D3DVSD_TOKEN_STREAMDATA` | Bit 28 `== 0`: `REG` (`R-D3D8-4.3`); bit 28 `== 1`: `SKIP` (`R-D3D8-4.4`) |
| `3` | `D3DVSD_TOKEN_TESSELLATOR` | Reject cleanly unless mapped (`R-D3D8-4.7`) |
| `4` | `D3DVSD_TOKEN_CONSTMEM` | Inline constant payload (`R-D3D8-4.5`) |
| `5` | `D3DVSD_TOKEN_EXT` | Skip extension payload (`R-D3D8-4.7`) |
| `6` | Reserved | Return `D3DERR_INVALIDCALL` |
| `7` | `D3DVSD_TOKEN_END` (`0xFFFFFFFF`) | Terminate parsing |

**R-D3D8-4.2** For `D3DVSD_STREAM(n)` (`tokenType == 1`, bit 28 `== 0`), the
parser MUST set `stream = tok & 0xF` and reset the running byte offset to `0`.
`D3DVSD_STREAM_TESS` (`tokenType == 1`, bit 28 `== 1`) MUST be rejected with
`D3DERR_INVALIDCALL` because N-patch tessellation streams are unsupported.

**R-D3D8-4.3** For `D3DVSD_REG(vsRegister, dataType)` (`tokenType == 2`,
bit 28 `== 0`), the parser MUST extract:

- `vsRegister = tok & 0x1F` (shift `0`)
- `dataType = (tok >> 16) & 0xF` (shift `16`)

It MUST reject `vsRegister > 16` or `dataType > 7` with `D3DERR_INVALIDCALL`,
emit one `D3DVERTEXELEMENT9` with `Stream`, running `Offset`, `Type =
dataType`, `Method = D3DDECLMETHOD_DEFAULT`, and mapped `(Usage, UsageIndex)`,
and advance `Offset` by `{4, 8, 12, 16, 4, 4, 4, 8}[dataType]` bytes.

**R-D3D8-4.4** For `D3DVSD_SKIP(count)` (`tokenType == 2`, bit 28 `== 1`), the
parser MUST extract `count = (tok >> 16) & 0xF` and advance the running byte
offset by exactly `count * 4` bytes (NOT `(count + 1) * 4`).

**R-D3D8-4.5** For `D3DVSD_CONST(address, count)` (`tokenType == 4`), the
parser MUST extract `address = tok & 0x7F` and `count = (tok >> 25) & 0xF`, MUST
advance the token cursor past all `count * 4` inline `DWORD` payload words so
embedded float bits are never decoded as declaration tokens, and MUST record
the constant block `(address, count, float4[count])` for replay during
`SetVertexShader` (`R-D3D8-3.3`).

**R-D3D8-4.6** The emitted `D3DVERTEXELEMENT9[]` array MUST be terminated with
`D3DDECL_END()`.

**R-D3D8-4.7** For `D3DVSD_TOKEN_EXT` (`tokenType == 5`), the parser MUST skip
`extCount = (tok >> 24) & 0x1F` trailing payload `DWORD`s.
`D3DVSD_TOKEN_TESSELLATOR` (`tokenType == 3`) MUST fail cleanly with
`D3DERR_INVALIDCALL` unless mapped to supported D3D9 declaration methods.

---

## 5. State Block Token Table and Shadow Coherence

**R-D3D8-5.1** `CreateStateBlock(Type, pToken)` MUST call
`IDirect3DDevice9::CreateStateBlock`, store the resulting
`IDirect3DStateBlock9*` and initial D3D8 shadow snapshot under a unique
non-zero token, and write it to `*pToken`.

**R-D3D8-5.2** `BeginStateBlock()` MUST enter state-block recording mode in
both D3D8 shadow tracking and `IDirect3DDevice9::BeginStateBlock()`.

**R-D3D8-5.3** `EndStateBlock(pToken)` MUST call
`IDirect3DDevice9::EndStateBlock(&pSB9)`, store `pSB9` together with the
recorded D3D8 shadow delta, exit recording mode, and write a unique non-zero
token to `*pToken`.

**R-D3D8-5.4** `ApplyStateBlock(Token)` MUST validate token membership (else
`D3DERR_INVALIDCALL`), call `IDirect3DStateBlock9::Apply()`, and replay the
stored D3D8 shadow state delta.

**R-D3D8-5.5** `CaptureStateBlock(Token)` MUST validate token membership (else
`D3DERR_INVALIDCALL`), call `IDirect3DStateBlock9::Capture()`, and refresh the
stored D3D8 shadow fields matching the block's captured mask.

**R-D3D8-5.6** `DeleteStateBlock(Token)` MUST validate token membership (else
`D3DERR_INVALIDCALL`), release `IDirect3DStateBlock9*`, and remove the entry.

**R-D3D8-5.7** State blocks MUST capture and replay D3D8-side shadow state in
lockstep with `IDirect3DStateBlock9` according to `D3DSBT_*` masks or recorded
deltas: `BaseVertexIndex`, active D3D8 VS handle / FVF, active D3D8 PS
handle, `D3DRS_ZBIAS`, `D3DRS_SOFTWAREVERTEXPROCESSING`, `D3DRS_PATCHSEGMENTS`,
and shadowed obsolete D3D8 render states (`R-D3D8-8.3`).

---

## 6. Render Target and Depth Stencil

**R-D3D8-6.1** `SetRenderTarget(pRenderTarget, pNewZStencil)` MUST preserve the
current render target when `pRenderTarget == NULL` (calling
`IDirect3DDevice9::SetRenderTarget(0, Unwrap(pRenderTarget))` only when
`pRenderTarget != NULL`) and MUST unconditionally call
`IDirect3DDevice9::SetDepthStencilSurface(Unwrap(pNewZStencil))`.

**R-D3D8-6.2** `GetRenderTarget(ppRenderTarget)` MUST query D3D9 render target
index `0` and return its identity-preserving `IDirect3DSurface8*` wrapper.

**R-D3D8-6.3** `GetDepthStencilSurface(ppZStencilSurface)` MUST delegate to
`IDirect3DDevice9::GetDepthStencilSurface` and return its identity-preserving
`IDirect3DSurface8*` wrapper (or `NULL` when unbound).

---

## 7. Resource Creation, Descriptors, and `CopyRects`

**R-D3D8-7.1** `CreateRenderTarget(w, h, Format, MultiSample, Lockable,
ppSurface)` MUST delegate to `IDirect3DDevice9::CreateRenderTarget(w, h,
Format, MultiSample, 0, Lockable, &pSurf9, NULL)` and return a wrapped
`IDirect3DSurface8*`.

**R-D3D8-7.2** `CreateDepthStencilSurface(w, h, Format, MultiSample,
ppSurface)` MUST delegate to `IDirect3DDevice9::CreateDepthStencilSurface(w, h,
Format, MultiSample, 0, FALSE, &pSurf9, NULL)` and return a wrapped
`IDirect3DSurface8*`.

**R-D3D8-7.3** `CreateImageSurface(w, h, Format, ppSurface)` MUST delegate to
`IDirect3DDevice9::CreateOffscreenPlainSurface(w, h, Format, D3DPOOL_SYSTEMMEM,
&pSurf9, NULL)` and MUST zero-initialize the newly created surface memory to
match D3D8 semantics.

**R-D3D8-7.4** `CopyRects(pSrc, pSrcRects, cRects, pDst, pDstPts)` MUST
dispatch all four pool combinations (processing all `cRects` entries, or the
full surface when `cRects == 0` or `pSrcRects == NULL`):

- `SYSTEMMEM` → `DEFAULT`: `IDirect3DDevice9::UpdateSurface`.
- `DEFAULT` → `DEFAULT`: `IDirect3DDevice9::StretchRect` with `D3DTEXF_NONE`.
- `DEFAULT` → `SYSTEMMEM`: `IDirect3DDevice9::GetRenderTargetData` (plus
  sub-rect CPU copy via a scratch `SYSTEMMEM` surface when rects/points differ
  from full surface).
- `SYSTEMMEM`/`MANAGED` ↔ `SYSTEMMEM`/`MANAGED`: CPU `LockRect` row copy.

**R-D3D8-7.5** `IDirect3DSurface8::GetDesc` and `IDirect3DVolume8::GetDesc`
MUST translate from D3D9 descriptors by omitting `MultiSampleQuality` and
computing the D3D8 `UINT Size` byte count from format, dimensions, and block
packing.

**R-D3D8-7.6** Handling of 24-bit `D3DFMT_R8G8B8` (which D3D9 intentionally
marks unsupported per [gap_d3d9.md](../d3d9/gap_d3d9.md)) is `TBD(Q-D3D8-1)`.

---

## 8. Texture Stage State and Render State Translation

**R-D3D8-8.1** `SetTextureStageState(Stage, Type, Value)` MUST intercept the
ten D3D8 TSS indices moved to sampler states in D3D9 and forward them to
`IDirect3DDevice9::SetSamplerState(Stage, D3DSAMP_*, Value)`:

| D3D8 `D3DTSS_*` index | D3D9 `D3DSAMP_*` |
|---|---|
| `13` (`ADDRESSU`) | `D3DSAMP_ADDRESSU` |
| `14` (`ADDRESSV`) | `D3DSAMP_ADDRESSV` |
| `15` (`BORDERCOLOR`) | `D3DSAMP_BORDERCOLOR` |
| `16` (`MAGFILTER`) | `D3DSAMP_MAGFILTER` |
| `17` (`MINFILTER`) | `D3DSAMP_MINFILTER` |
| `18` (`MIPFILTER`) | `D3DSAMP_MIPFILTER` |
| `19` (`MIPMAPLODBIAS`) | `D3DSAMP_MIPMAPLODBIAS` |
| `20` (`MAXMIPLEVEL`) | `D3DSAMP_MAXMIPLEVEL` |
| `21` (`MAXANISOTROPY`) | `D3DSAMP_MAXANISOTROPY` |
| `25` (`ADDRESSW`) | `D3DSAMP_ADDRESSW` |

All other valid TSS indices MUST forward unchanged to
`IDirect3DDevice9::SetTextureStageState`.

**R-D3D8-8.2** `GetTextureStageState(Stage, Type, pValue)` MUST apply the
inverse mapping via `IDirect3DDevice9::GetSamplerState` for the same ten
indices.

**R-D3D8-8.3** `SetRenderState` and `GetRenderState` MUST translate
D3D8-specific render states rather than forwarding obsolete enums to D3D9:

| D3D8 `D3DRS_*` (value) | D3D9 mapping |
|---|---|
| `D3DRS_ZBIAS` (`47`) | Shadow integer bias; forward scaled float bias to `D3DRS_DEPTHBIAS` |
| `D3DRS_SOFTWAREVERTEXPROCESSING` (`153`) | `SetSoftwareVertexProcessing` / `GetSoftwareVertexProcessing` (with shadow state) |
| `D3DRS_PATCHSEGMENTS` (`164`) | `SetNPatchMode` / `GetNPatchMode` (float bit-cast via `DWORD`) |
| `D3DRS_LINEPATTERN` (`10`) | Shadow in PE and return `D3D_OK` (no-op in D3D9) |
| `D3DRS_ZVISIBLE` (`30`) | Shadow in PE and return `D3D_OK` (no-op in D3D9) |
| `D3DRS_EDGEANTIALIAS` (`40`) | Shadow in PE and return `D3D_OK` (no-op in D3D9) |

---

## 9. Present, Swap Chains, and Back Buffer

**R-D3D8-9.1** `IDirect3DDevice8::Present(pSrcRect, pDstRect, hDest,
pDirtyRgn)` MUST forward directly to `IDirect3DDevice9::Present`.

**R-D3D8-9.2** `IDirect3DDevice8::GetBackBuffer(BackBuffer, Type, ppSurface)`
MUST forward to `IDirect3DDevice9::GetBackBuffer(0, BackBuffer, Type, &pSurf9)`
and return a wrapped `IDirect3DSurface8*`.

**R-D3D8-9.3** `CreateAdditionalSwapChain(pPresentationParameters, ppSwapChain)`
MUST translate `D3DPRESENT_PARAMETERS8` (`R-D3D8-2.3`), call
`IDirect3DDevice9::CreateAdditionalSwapChain`, and wrap the result in
`IDirect3DSwapChain8` (`Present` passing `dwFlags = 0`, `GetBackBuffer`
returning a wrapped `IDirect3DSurface8*`).

---

## 10. Capabilities Clamping

**R-D3D8-10.1** `GetDeviceCaps(D3DCAPS8*)` MUST copy only fields present in
`D3DCAPS8`, mapping `MaxPixelShaderValue = caps9.PixelShader1xMaxValue` and
omitting `DevCaps2` and later D3D9-only fields. It MUST clamp:

- `VertexShaderVersion <= D3DVS_VERSION(1, 1)`
- `PixelShaderVersion <= D3DPS_VERSION(1, 4)`
- `MaxVertexShaderConst` within `[96, 256]` (clamped to `min(caps9, 256)`)

D3D9-only capability bits that conflict with D3D8 contracts (for example
`D3DCAPS2_CANAUTOGENMIPMAP`) MUST be cleared.

**R-D3D8-10.2** Multiple render targets and queries do not exist in D3D8;
`D3D8` MUST never expose MRT or query surfaces.

---

## 11. Wrapper Identity, Adapted Bindings, and Pass-Through Methods

**R-D3D8-11.1** Every D3D8 wrapper MUST unwrap incoming D3D8 COM pointers to
their inner D3D9 pointers before forwarding. Outgoing D3D9 objects MUST pass
through an identity-preserving wrapper cache keyed via a private-data GUID
stored on the inner D3D9 interface so repeated getters return the same wrapper
identity and preserve exact refcount conservation. COM inheritance MUST match
Windows D3D8: `IDirect3DSurface8` and `IDirect3DVolume8` inherit directly from
`IUnknown`, and `IDirect3DBaseTexture8` exposes only `SetLOD`, `GetLOD`, and
`GetLevelCount` (no auto-gen mipmap methods).

**R-D3D8-11.2** `SetIndices(pIndexData, BaseVertexIndex)` MUST cache
`BaseVertexIndex` (clamped/converted to `INT` range matching D3D9) and forward
`IDirect3DDevice9::SetIndices(Unwrap(pIndexData))`. `GetIndices` MUST return
the wrapped index buffer and cached `BaseVertexIndex`. `DrawIndexedPrimitive`
MUST inject the cached `BaseVertexIndex` into
`IDirect3DDevice9::DrawIndexedPrimitive`. `SetStreamSource` and
`GetStreamSource` MUST inject and strip `OffsetInBytes = 0`.

**R-D3D8-11.3** Signature-adapted device methods MUST translate as follows:

- `GetFrontBuffer(pDestSurface)` → `IDirect3DDevice9::GetFrontBufferData(0,
  Unwrap(pDestSurface))`.
- `ProcessVertices(SrcStartIndex, DestIndex, VertexCount, pDestBuffer, Flags)`
  → `IDirect3DDevice9::ProcessVertices(..., NULL /*pVertexDecl*/, Flags)`.
- `ResourceManagerDiscardBytes(Bytes)`: when `Bytes == 0`, call
  `IDirect3DDevice9::EvictManagedResources()`; otherwise return `D3D_OK`.
- `GetInfo(DevInfoID, pDevInfoStruct, DevInfoStructSize)`: return `S_FALSE` for
  unsupported D3D8 info IDs without corrupting caller memory.
- `DrawRectPatch`, `DrawTriPatch`, `DeletePatch`: return safe unsupported
  status matching `d3d9.dll`.

**R-D3D8-11.4** The remaining exact-signature pass-through methods MUST
delegate directly after wrapper unwrapping/wrapping:

`TestCooperativeLevel`, `GetAvailableTextureMem`, `GetDirect3D`,
`GetDisplayMode`, `GetCreationParameters`, `SetCursorProperties`,
`SetCursorPosition`, `ShowCursor`, `Reset`, `GetRasterStatus`, `SetGammaRamp`,
`GetGammaRamp`, `CreateTexture`, `CreateVolumeTexture`, `CreateCubeTexture`,
`CreateVertexBuffer`, `CreateIndexBuffer`, `UpdateTexture`, `BeginScene`,
`EndScene`, `Clear`, `SetTransform`, `GetTransform`, `MultiplyTransform`,
`SetViewport`, `GetViewport`, `SetMaterial`, `GetMaterial`, `SetLight`,
`GetLight`, `LightEnable`, `GetLightEnable`, `SetClipPlane`, `GetClipPlane`,
`SetClipStatus`, `GetClipStatus`, `GetTexture`, `SetTexture`, `ValidateDevice`,
`SetPaletteEntries`, `GetPaletteEntries`, `SetCurrentTexturePalette`,
`GetCurrentTexturePalette`, `DrawPrimitive`, `DrawPrimitiveUP`,
`DrawIndexedPrimitiveUP`.

---

## 12. Domain Formal Proof Obligations (`R-VERIF-41.1`)

Per `R-VERIF-41.1`, domain-owned formal obligations for D3D8 live here and bind
executable Lean 4 models to generated C++ tables and host differential specs:

| ID | Traces to | Obligation | Planned Artifact | Exclusions |
|---|---|---|---|---|
| `F-D3D8-1.1` | `R-D3D8-3.11`, `R-D3D8-4.1`–`4.7` | `D3DVSD_*` decode totality, `SKIP` = `count * 4`, `CONSTMEM` / `EXT` cursor bounds, and `vs_1_1` `D3DSIO_DCL` synthesis round-trip. | Lean 4 `Dxmt9D3d8.DeclSemantics` + `dxmt9-d3d8-lean-oracle` (future generated table header + host differential spec). | Live `IDirect3DDevice9` driver validation errors. |
| `F-D3D8-1.2` | `R-D3D8-3.1`–`3.9`, `R-D3D8-5.1`–`5.7` | `D3DFVF_RESERVED0` bit-0 disjointness between shader handles and FVFs; handle-table and state-block shadow capture/apply/delete safety. | Lean 4 `Dxmt9D3d8.HandleStateBlockSemantics` + TLA+ `formal/tla/d3d8/D3d8HandleStateBlockProtocol.tla` + `dxmt9-d3d8-lean-oracle`. | Concurrent multithreaded COM access outside device guard. |
| `F-D3D8-1.3` | `R-D3D8-2.3`, `R-D3D8-8.1`–`8.3`, `R-D3D8-10.1` | Total `D3DTSS_*` ↔ `D3DSAMP_*`, D3D8 `D3DRS_*` (`ZBIAS`, `SWVP`, `PATCHSEGMENTS`, obsolete states), `D3DPRESENT_PARAMETERS8`, and `D3DCAPS8` clamp transforms. | Lean 4 `Dxmt9D3d8.StateTranslateSemantics` + `dxmt9-d3d8-lean-oracle` (future generated header + host differential spec). | Device-specific runtime caps queried from Metal. |
| `F-D3D8-1.4` | `R-D3D8-11.1` | Wrapper identity-cache uniqueness and exact inner D3D9 COM refcount conservation across wrap/unwrap/release cycles. | Lean 4 `Dxmt9D3d8.WrapperCacheSemantics` + TLA+ `formal/tla/d3d8/D3d8WrapperCacheLifetime.tla` + `dxmt9-d3d8-lean-oracle`. | External caller refcount misuse after zero refcount. |
| `F-D3D8-1.5` | `R-D3D8-5.1`–`5.7`, `R-D3D8-11.1`–`11.4` | Dense monotonic StateBlock token-to-slot bijection (`slot + 1`) and ST-borrow vs. MT-pin inner `IDirect3DStateBlock9` lifetime soundness. | Lean 4 `Dxmt9D3d8.HandleStateBlockSemantics` + TLA+ `formal/tla/d3d8/D3d8StateBlockBorrowProtocol.tla`. | Unlocked cross-thread calls on single-threaded devices (app UB). |
| `F-D3D8-1.6` | `R-D3D8-3.5`, `R-D3D8-6.1`, `R-D3D8-11.1`, `R-D3D8-11.3` | Device-owned flat open-addressed `D3D8WrapperCache` with `adoptNewWrapper` refcount adoption (zero extra `inner9->AddRef()`/`Release()`, OOM rollback to 0) and opt-in fused `IDxmt9InternalD3D9Device` tear-off equivalence (`SetFvfAndClearVertexShader`, `SetVertexDeclAndShader`, `SetRenderTarget0AndDepthStencil`). | Lean 4 `Dxmt9D3d8.WrapperCacheSemantics` + `Dxmt9D3d8.StateTranslateSemantics` + TLA+ `formal/tla/d3d8/D3d8WrapperCacheLifetime.tla`. | External non-dxmt9 `d3d9.dll` (uses standard COM fallback). |

- **F-D3D8-1.1** (`R-D3D8-3.11`, `R-D3D8-4.1`–`4.7`): Proven in
  `Dxmt9D3d8.DeclSemantics` and differentially verified against
  `src/d3d8/d3d8_translate.hpp` by `dxmt9-d3d8-lean-differential-spec`.
- **F-D3D8-1.2** (`R-D3D8-3.1`–`3.9`, `R-D3D8-5.1`–`5.7`): Proven in
  `Dxmt9D3d8.HandleStateBlockSemantics`, model-checked by
  `formal/tla/d3d8/D3d8HandleStateBlockProtocol.tla`, and bound to
  `src/d3d8/d3d8_device.cpp`.
- **F-D3D8-1.3** (`R-D3D8-2.3`, `R-D3D8-8.1`–`8.3`, `R-D3D8-10.1`): Proven in
  `Dxmt9D3d8.StateTranslateSemantics` and differentially verified against
  `src/d3d8/d3d8_translate.hpp`.
- **F-D3D8-1.4** (`R-D3D8-11.1`): Proven in `Dxmt9D3d8.WrapperCacheSemantics`,
  model-checked by `formal/tla/d3d8/D3d8WrapperCacheLifetime.tla`, and bound to
  `src/d3d8/d3d8_resources.cpp`.
- **F-D3D8-1.5** (`R-D3D8-5.1`–`5.7`, `R-D3D8-11.1`–`11.4`): Dense StateBlock
  token bijection (`allocSbToken`/`sbTokenToSlot`) and ST-borrow vs. MT-pin
  `IDirect3DStateBlock9` lifetime rules proven in
  `Dxmt9D3d8.HandleStateBlockSemantics`, model-checked by
  `formal/tla/d3d8/D3d8StateBlockBorrowProtocol.tla`, and bound to
  `src/d3d8/d3d8_device.cpp`.
- **F-D3D8-1.6** (`R-D3D8-3.5`, `R-D3D8-6.1`, `R-D3D8-11.1`, `R-D3D8-11.3`):
  Flat open-addressed `D3D8WrapperCache` + `adoptNewWrapper` refcount adoption
  and fused `IDxmt9InternalD3D9Device` tear-off equivalence proven in
  `Dxmt9D3d8.WrapperCacheSemantics` and `Dxmt9D3d8.StateTranslateSemantics`,
  model-checked by `formal/tla/d3d8/D3d8WrapperCacheLifetime.tla`, and bound to
  `src/d3d8/d3d8_wrapper_cache.hpp`, `src/d3d8/d3d8_resources.cpp`, and
  `src/d3d9/pe/d3d9_pe_device.cpp`.

---

## Open Questions

- **`Q-D3D8-1`** (`R-D3D8-7.6`): Should `d3d8.dll` convert 24-bit `D3DFMT_R8G8B8`
  textures/surfaces to `D3DFMT_X8R8G8B8` during lock/unlock, or reject
  `D3DFMT_R8G8B8` to match `d3d9.dll`?
  - Options: (a) shim-side `R8G8B8` ↔ `X8R8G8B8` CPU conversion for `LOCK`/upload;
    (b) reject `R8G8B8` as unsupported.
  - Blocked: `R-D3D8-7.6` and `R8G8B8`-dependent D3D8 titles.
  - Resolve when: an audited D3D8 title or Wine `d3d8` conformance test requires
    `D3DFMT_R8G8B8` before shipping `d3d8.dll`.

- **Resolved (`Q-D3D8-2`, 2026-12-27):** `d3d8.dll` binds to dxmt9's
  in-process `d3d9.dll` dynamically via `LoadLibraryW(L"d3d9.dll")` +
  `GetProcAddress("Direct3DCreate9")` (Option A-1: thin COM wrapper, single
  in-process D3D9 state/cache, zero new `winemetal` bridge or Metal backend
  code; honors app-local and Wine-builtin `d3d9.dll`). See [log.md](log.md).
