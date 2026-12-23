---
type: "Spec Requirements"
title: "D3D9 Layer Requirements"
description: "D3D9 requirements and compatibility contracts."
tags: [specs, d3d9, requirements]
---

# D3D9 Layer Requirements

The D3D9 layer is the API frontend for applications running under Wine. It
exposes the D3D9 COM interface surface and enforces Windows D3D9-compatible
behaviour before handing work to the Metal backend.

The implementation structure remains DXMT-compatible: PE frontend and
`winemetal` bridge/provider split, chunked command submission, and Metal work on
the unix side. Wine `dlls/d3d9/tests` are used as an oracle for public Windows
D3D9 API behaviour; they do not require dxmt9 to copy Wine's `dlls/d3d9` or
wined3d internal architecture.

**Compatibility precedence.** The compatibility target is observable
**Windows D3D9 behaviour**. The primary oracle for that behaviour is the Wine
`dlls/d3d9/tests` suite (cross-validated against real Windows), cited per
conformance case as `behavioral-oracle`. Where Windows behaviour and Wine
**runtime** behaviour diverge on surfaces the application observes through
Wine itself — loader semantics, HWND/WSI integration, wow64 boundaries, and
the documented no-op/default contracts — **Wine-runtime compatibility wins**,
and the divergence must be recorded as `dxmt9-policy` with its rationale.
Wine's internal implementation structure (`wined3d`) is never a requirement,
and a Wine implementation bug that its own test suite marks `todo_wine` is
not a compatibility target.

Detailed subtopic contracts live in:

- `caps/requirements.md` for `D3DCAPS9` and capability consistency.
- `formats/requirements.md` for `D3DFORMAT` classification and validation.
- `queries/requirements.md` for `IDirect3DQuery9` behaviour and ordering.
- `wsi/requirements.md` for HWND, swap-chain, presentation, and no-window WSI.
- `shader/requirements.md` for shader IR, analysis passes, MSL emission, FFP key
  semantics, half-pixel and alpha-test rewrite contracts, and precision /
  VSOut policy (`R-CORE-SHADER-*`).

---

## 1. Factory and Adapter

**R-CORE-1.1** `Direct3DCreate9(SDKVersion)` must return a valid `IDirect3D9*` when
`SDKVersion == D3D_SDK_VERSION`, and must return `NULL` for any other value.

**R-CORE-1.2** The factory must enumerate exactly the physical GPU adapters present in
the system. Adapter ordering must be stable across calls within a process lifetime.

**R-CORE-1.3** `IDirect3D9::GetDeviceCaps()` must return a `D3DCAPS9` structure that
accurately reflects the capabilities of the underlying Metal device. Fields that have
no Metal equivalent must report the D3D9 minimum guarantee or the most restrictive
safe value — never a capability the backend cannot actually satisfy.

**R-CORE-1.4** `IDirect3D9::CheckDeviceFormat()` must return `D3D_OK` only for format
and usage combinations the Metal backend can support. It must return
`D3DERR_NOTAVAILABLE` for unsupported combinations. It must never silently lie.

**R-CORE-1.5** `IDirect3D9::CreateDevice()` must reject `D3DDEVTYPE_REF` and
`D3DDEVTYPE_NULLREF`. Only `D3DDEVTYPE_HAL` is supported.

**R-CORE-1.6** A factory created by `Direct3DCreate9()` must expose
`IUnknown` and `IDirect3D9`, but `QueryInterface(IID_IDirect3D9Ex)` must fail
with `E_NOINTERFACE` and set the output to `NULL`. A factory created by
`Direct3DCreate9Ex()` must expose both `IDirect3D9` and `IDirect3D9Ex`.

**R-CORE-1.7** Factory validation methods must respect the caller-provided
`D3DDEVTYPE`, adapter format, back-buffer format, usage, and resource type. The
implementation must not silently coerce unsupported device types to
`D3DDEVTYPE_HAL` or ignore format parameters when reporting support.

**R-CORE-1.8** Display-mode methods must expose Windows D3D9-compatible adapter
mode formats, validated by Wine D3D9 tests: `D3DFMT_X8R8G8B8` and
`D3DFMT_R5G6B5`. `D3DFMT_A8R8G8B8` is a required resource/back-buffer format,
but it must not be reported as an adapter mode format. If the internal backend
current mode or swap-chain back buffer uses `A8R8G8B8`,
`GetAdapterDisplayMode()`, `GetAdapterDisplayModeEx()`,
`IDirect3DDevice9::GetDisplayMode()`, and
`IDirect3DSwapChain9::GetDisplayMode()` must report `X8R8G8B8`.

**R-CORE-1.8.1** Ex display-mode methods must validate structure sizes and
filter fields according to D3D9Ex behaviour. `EnumAdapterModesEx()` must reject
an invalid `D3DDISPLAYMODEEX::Size` and must not return modes that fail the
provided `D3DDISPLAYMODEFILTER`.

**R-CORE-1.8.2** *(Wine display discovery.)* For each mapped adapter the PE
factory MUST obtain its available modes from Wine's `EnumDisplaySettingsExW`
for that display. It MUST expose every distinct eligible mode in Wine order
within each format, subject to `R-CORE-1.16`. Eligibility requires a supported
display depth, nonzero dimensions within device limits and a renderable
adapter format. It MUST NOT add synthetic resolutions, copy another
display's modes or assume a fixed refresh rate.

**R-CORE-1.8.3** *(Enumeration consistency.)* Base and Ex count and enumeration
calls MUST use the same immutable per-adapter snapshot for the factory
lifetime. Each query MUST count exactly the distinct rows visible through
its output type and filter. Indices below that count MUST succeed for valid
outputs. Invalid adapters, formats or filters MUST yield zero counts.
Enumeration with invalid inputs or an index at or beyond the count MUST
return `D3DERR_INVALIDCALL` without writing the output.

**R-CORE-1.8.4** *(Wine display identity.)* For a mapped adapter,
`GetAdapterIdentifier().DeviceName`, `GetAdapterMonitor()` and mode discovery
MUST identify the same Wine display. `GetAdapterDisplayMode*` MUST query
its current settings independently of enumeration filters. If indexed
discovery yields no eligible rows, PE MUST use the eligible current mode
alone or return zero modes if unavailable. A valid current-mode query
without usable current settings MUST return `D3DERR_NOTAVAILABLE`.

**R-CORE-1.8.5** *(Fullscreen consistency.)* Fullscreen `CheckDeviceType`
MUST require an available display format. `CreateDevice*` and `Reset*` MUST
use the same adapter's modes for fullscreen membership checks. A mode MUST
NOT fail validation solely because it is absent from a built-in list.
Presentation parameter, backend capability and [WSI](wsi/requirements.md)
checks remain in force. Windowed back-buffer sizes MUST remain independent
of the mode list.

**R-CORE-1.9** Factory validation return codes must match Windows D3D9-observed
behaviour, using Wine D3D9 tests as the portable oracle:

- invalid adapter index: `D3DERR_INVALIDCALL`;
- valid but unavailable `D3DDEVTYPE` values such as `REF`, `NULLREF`, or `SW`:
  `D3DERR_NOTAVAILABLE`;
- invalid non-D3D9 `D3DDEVTYPE` enum values: `D3DERR_INVALIDCALL`;
- fullscreen `CheckDeviceType()` display format other than `D3DFMT_X8R8G8B8`
  or `D3DFMT_R5G6B5`: `D3DERR_NOTAVAILABLE`;
- `CheckDeviceFormat()` adapter format must be one of `D3DFMT_X8R8G8B8`,
  `D3DFMT_R5G6B5`, or `D3DFMT_X1R5G5B5`; `D3DFMT_UNKNOWN` returns
  `D3DERR_INVALIDCALL`, other invalid non-zero formats return
  `D3DERR_NOTAVAILABLE`;
- unsupported `D3DRESOURCETYPE` values return `D3DERR_INVALIDCALL`.

**R-CORE-1.10** `CheckDeviceFormat()` must first apply the D3D9 front-end
validation above, then query backend capability for the requested
`CheckFormat`, `Usage`, and resource type. It must map texture/surface/cube
types, volume types, and vertex/index buffers as distinct resource classes, and
must not answer only from the raw format.

**R-CORE-1.11** `CheckDeviceMultiSampleType()` must preserve Windows
D3D9-compatible front-end semantics, validated by Wine D3D9 tests, in addition
to backend capability checks. Invalid adapter indices return
`D3DERR_INVALIDCALL`; invalid multisample enum values return
`D3DERR_INVALIDCALL`; `D3DMULTISAMPLE_NONE` succeeds for valid displayable
formats and reports one quality level when `pQualityLevels` is non-null.
Unsupported but well-formed multisample requests return `D3DERR_NOTAVAILABLE`
and must follow the Wine-test-observed `pQualityLevels` write behaviour for that
failure path.

**R-CORE-1.12** `CheckDeviceFormatConversion()` must validate adapter and
device type like the other factory checks. If source and destination formats
are identical, it must return `D3D_OK`. Unsupported conversions return
`D3DERR_NOTAVAILABLE`; invalid adapters return `D3DERR_INVALIDCALL`.

**R-CORE-1.13** The PE `d3d9.dll` entry-point surface is part of Windows D3D9
API compatibility. Both app-local and Wine-builtin variants must export the
D3D9 factory entry points, `Direct3DShaderValidatorCreate9`, D3DPERF helpers
observed in Wine/Windows export profiles (`D3DPERF_BeginEvent`,
`D3DPERF_EndEvent`, `D3DPERF_GetStatus`,
`D3DPERF_QueryRepeatFrame`, `D3DPERF_SetMarker`, `D3DPERF_SetOptions`,
`D3DPERF_SetRegion`), `DebugSetMute`, and a loader-safe
`Direct3DCreate9On12` stub. Unsupported auxiliary exports may be no-op stubs,
but they must not be missing from the PE export table.

**R-CORE-1.14** `Direct3DShaderValidatorCreate9()` may be a non-validating
stub, but it must return a stable, callable validator object. The validator's
`QueryInterface()` must fail unsupported interfaces with `E_NOINTERFACE` and a
cleared output pointer; `AddRef()` / `Release()` must be safe on the singleton;
`Begin()`, `Instruction()`, and `End()` must be callable and return a
Wine/Windows-compatible success or validation failure without dereferencing
invalid optional state.

**R-CORE-1.15** `Direct3DCreate9On12()` is required as a loader-compatibility
entry point, not as a D3D12 interop implementation. With unsupported or disabled
9On12 arguments it must return an ordinary Ex-capable D3D9 factory or a clean
`NULL` factory result on initialization failure. If dxmt9 exposes
`IDirect3DDevice9On12`, the interface must be query-safe: unsupported D3D12
device queries return `E_NOINTERFACE` with a cleared output pointer, null output
arguments return `E_INVALIDARG`, and unwrap/return methods fail without
touching Metal backend state.

**R-CORE-1.16** *(Aspect-ratio display mode filtering.)* When configured via
`d3d9.forceAspectRatio` (`""` or `"W:H"`, e.g. `"16:9"`, `"4:3"`, resolved per
`R-CFG-1.2`), `GetAdapterModeCount*` and `EnumAdapterModes*` MUST filter
eligible modes by absolute width/height ratio difference at most `0.025`
(including `1366x768` for `16:9`). If no mode matches across the adapter,
PE MUST retain the eligible Wine desktop mode captured at discovery or,
if unavailable, the unfiltered eligible list. Format and scanline filters
still apply. Invalid syntax MUST log one `Warn` and retain all eligible modes.

**R-CORE-1.17** *(Adapter identity spoofing and vendor presets.)*
`d3d9.customVendorId`, `d3d9.customDeviceId`, `d3d9.customDeviceDesc`, and
`d3d9.customDriver`, together with boolean vendor-hide presets
(`d3d9.hideNvidiaGpu`, `d3d9.hideAmdGpu`, `d3d9.hideIntelGpu`), must unify with
the `DXMT9_ADAPTER_VENDOR_ID`, `DXMT9_ADAPTER_DEVICE_ID`, `DXMT9_ADAPTER_NAME`,
and `DXMT9_ADAPTER_DRIVER` overrides in `src/d3d9/core/core_factory.cpp`,
preserving existing environment-variable precedence (`R-CFG-1.2`) and the
default NVIDIA `0x10de` adapter profile.

**R-CORE-1.18** *(Process DPI awareness.)* When `d3d9.dpiAware = True` (default
`True`, resolved per `R-CFG-1.2`), `Direct3DCreate9*` on PE must opt the host
process into DPI awareness via dynamic `user32.dll` lookup
(`SetProcessDpiAwarenessContext` / `SetProcessDPIAware` when exported) so
Retina Wine displays do not upscale D3D9 windows through blurry GDI scaling.

**R-CORE-1.19** *(Bounded display mode enumeration.)* When configured via
`d3d9.maxDisplayResolutions` (`DXMT9_MAX_DISPLAY_RESOLUTIONS`, default `0` =
unlimited, valid range `0..1024`), `DisplayModes` must cap each adapter format
bucket deterministically to at most `maxDisplayResolutions` modes: first
deduplicating by `(width, height)` (preferring the desktop mode, else highest
refresh rate), then keeping the desktop mode (when present in the bucket) plus
the largest remaining modes by area, width, and refresh rate. Both base and Ex
views must honor the cap consistently.

**R-CORE-1.20** *(DXVK D3D9 compatibility adapter/mode knobs.)*
`d3d9.modeCountCompatibility` (`DXMT9_MODE_COUNT_COMPATIBILITY`, default `False`)
caps enumerated modes at `32` when `d3d9.maxDisplayResolutions == 0`.
`d3d9.textureMemory` (`DXMT9_TEXTURE_MEMORY`, default `-1` unset, valid
`0..4095` MiB) sets the reported VRAM ceiling via `clampAvailableVramMiB` when
not overridden at a higher tier. `d3d9.memoryTrackTest`, `d3d9.disableA8RT`, and
`d3d9.supportX4R4G4B4` are accepted and stored in the cold snapshot for profile
compatibility (`dxmt9`'s UMA allocator and format tables already handle A8 RT
and X4R4G4B4 safely).

---

## 2. Device Lifecycle

**R-CORE-2.1** The device must implement `IDirect3DDevice9`. `IDirect3DDevice9Ex`
is also required; see section 10.

**R-CORE-2.2** `TestCooperativeLevel()` must return `D3D_OK` while the device is
operational. Device-lost state (`D3DERR_DEVICELOST`, `D3DERR_DEVICENOTRESET`) is only
required when a GPU reset or mode change makes the device inoperable.

**R-CORE-2.3** `Reset()` must release all resources in `D3DPOOL_DEFAULT` and rebuild
the implicit swap chain. Resources in `D3DPOOL_MANAGED`, `D3DPOOL_SYSTEMMEM`, and
`D3DPOOL_SCRATCH` must survive `Reset()` intact.

**R-CORE-2.4** The device must track a single active swap chain created from
`D3DPRESENT_PARAMETERS` at `CreateDevice()` time. `CreateAdditionalSwapChain()` must
be supported for windowed multi-window scenarios.

**R-CORE-2.5** Device-lost and reset behaviour must distinguish base D3D9 from
D3D9Ex. Base devices may report `D3DERR_DEVICELOST` /
`D3DERR_DEVICENOTRESET` through `TestCooperativeLevel()`; Ex devices must keep
`TestCooperativeLevel()` successful and surface window/device status through
`CheckDeviceState()`.

**R-CORE-2.6** `CreateDevice()`, `CreateDeviceEx()`, `Reset()`, and `ResetEx()`
must validate `D3DPRESENT_PARAMETERS` using Windows D3D9-compatible rules
validated by Wine D3D9 tests before creating or rebuilding the swap chain:

- `SwapEffect` must be non-zero and no greater than `D3DSWAPEFFECT_COPY` for
  base D3D9, or `D3DSWAPEFFECT_FLIPEX` for D3D9Ex;
- `BackBufferCount == 0` is accepted and normalized to one buffer after
  validation;
- base D3D9 accepts at most three back buffers; D3D9Ex accepts at most thirty;
- `D3DSWAPEFFECT_COPY` accepts at most one back buffer;
- `PresentationInterval` must be `DEFAULT`, `ONE`, `TWO`, `THREE`, `FOUR`, or
  `IMMEDIATE`;
- successful creation/reset must write the normalized presentation parameters
  back to the caller-visible `D3DPRESENT_PARAMETERS`, including derived
  back-buffer width/height, normalized back-buffer count, and resolved
  back-buffer format.

Invalid presentation parameters must fail with `D3DERR_INVALIDCALL`; allocation
or backend failures must preserve their original `HRESULT`.

**R-CORE-2.7** `ResetEx(pPresentationParameters, pFullscreenDisplayMode)` and
`CreateDeviceEx(..., pFullscreenDisplayMode, ...)` must accept a fullscreen
display mode if and only if `pPresentationParameters->Windowed == FALSE`. When
provided, `D3DDISPLAYMODEEX::Size` must be valid and the mode width/height must
match the back-buffer width/height. Mismatches return `D3DERR_INVALIDCALL`.

**R-CORE-2.8** Successful `Reset()` must restore Windows D3D9-compatible
device state: render target slot 0 becomes the implicit back buffer, higher
render target slots become unbound, the depth-stencil binding follows the new
auto-depth-stencil state, scene recording is cleared, and viewport/scissor
state is reset to the new back-buffer dimensions (`MinZ=0, MaxZ=1`). Successful
`ResetEx()` updates render target slot 0, higher render target slots, the
depth-stencil binding, viewport width/height, and scissor dimensions to the new
back buffer while preserving D3D9Ex render states, shader constants, bound
shaders/streams/resources, and viewport `MinZ`/`MaxZ` bounds. Failed
base-device reset may place the device into `D3DERR_DEVICENOTRESET` /
lost-device state; Ex reset failures must preserve Ex cooperative-level
semantics and report status through `CheckDeviceState()`.

**R-CORE-2.9** *(Configurable reported texture memory ceiling.)*
`d3d9.maxAvailableMemory` (integer MiB, default `2048`, clamped `64..4095`,
resolved per `R-CFG-1.2`) must parameterize the PE `GetAvailableTextureMem()`
budget ceiling (`src/d3d9/pe/d3d9_pe_device_com_cold.cpp`), replacing the fixed
`2 GiB` constant while preserving the strictly-decreasing
`base_vidmem_accounting_policy` invariant as allocations grow and preventing
32-bit `UINT` overflow.

---

## 3. Device State Machine

**R-CORE-3.1** The device must maintain a complete shadow of all D3D9 mutable state:
render states (`D3DRS_*`), texture stage states (`D3DTSS_*`), sampler states
(`D3DSAMP_*`), transform matrices, lights, material, viewport, scissor rect, stream
sources, index buffer, vertex declaration, shaders, shader constants, and render
targets.

**R-CORE-3.2** `GetRenderState` / `GetTextureStageState` / `GetSamplerState` must
return the last value set by the corresponding `Set*` call, regardless of whether
that value was applied to the GPU. The shadow must be authoritative.

**R-CORE-3.3** State changes made between `BeginScene()` and `EndScene()` must take
effect no later than the next draw call. State changes outside a scene may be deferred
until `BeginScene()`.

**R-CORE-3.4** `BeginScene()` must succeed when called once per frame. Nested
`BeginScene()` calls must return `D3DERR_INVALIDCALL`. `EndScene()` without a matching
`BeginScene()` must return `D3DERR_INVALIDCALL`.

**R-CORE-3.5** `BeginScene()` and `EndScene()` are permitted to be no-ops from the
GPU's perspective. Applications that omit them must still have their draw calls
submitted correctly.

**R-CORE-3.6** `IDirect3DStateBlock9` must capture and restore the full device state
as documented for `D3DSBT_ALL`, `D3DSBT_PIXELSTATE`, and `D3DSBT_VERTEXSTATE`.
`Apply()` must restore the captured state atomically from the application's viewpoint.

**R-CORE-3.7** State block creation must honor the requested type:
`D3DSBT_ALL`, `D3DSBT_PIXELSTATE`, and `D3DSBT_VERTEXSTATE` capture distinct
D3D9 state subsets, and unsupported types must return `D3DERR_INVALIDCALL`.
`CreateStateBlock(D3DSBT_ALL)` and a state block produced by
`BeginStateBlock()` / `EndStateBlock()` must follow the D3D9 compatibility
quirks validated by Wine's `dlls/d3d9/tests/stateblock.c` suite.

**R-CORE-3.8** While the device is recording a state block, nested
`BeginStateBlock()`, `IDirect3DStateBlock9::Capture()`, and
`IDirect3DStateBlock9::Apply()` must fail with `D3DERR_INVALIDCALL`.
`EndStateBlock()` without a matching active recording must also fail with
`D3DERR_INVALIDCALL`.

**R-CORE-3.9** The per-texture-coordinate wrap render states
`D3DRS_WRAP0`..`D3DRS_WRAP15` must be accepted, shadowed, and
stateblock-tracked like any other render state, so `GetRenderState`
round-trips them per R-CORE-3.2. Their default value (`0`, all
`D3DWRAPCOORD_*` bits clear) disables cylindrical texture-coordinate
wrapping and renders correctly. dxmt9 has no faithful Metal equivalent
for *enabled* cylindrical-wrap interpolation — a rasterizer-level
shortest-path wrap of texture coordinates across a primitive — so a
non-zero `D3DRS_WRAPn` is a **documented no-op**: geometry renders
without wrapping and may show seams on the rare titles that rely on it.
This is an accepted limitation, not a silent state drop; the value
remains visible through `GetRenderState`. (Same class of Metal-capability
limitation as the single-`[[clip_distance]]` clip-plane collapse.)

**R-CORE-3.10** *(Opt-in buffer lock bounds expansion — `d3d9.ignoreLockBounds`.)*
When `d3d9.ignoreLockBounds = True` (`DXMT9_IGNORE_LOCK_BOUNDS`, default `False`),
valid `Lock(offset, size)` calls on vertex/index buffers must expand their mapped
and uploaded range to `[offset, desc.size)` (never overflowing past `desc.size`).
Invalid `offset > desc.size` or `size > desc.size - offset` inputs remain
rejected with `D3DERR_INVALIDCALL`.

**R-CORE-3.11** *(Opt-in draw-time static buffer upload — `d3d9.drawTimeUpload`.)*
When `d3d9.drawTimeUpload = True` (`DXMT9_DRAW_TIME_UPLOAD`, default `False`),
non-dynamic, `D3DUSAGE_WRITEONLY`, non-shared buffers use a persistent full-buffer
backing (pooled low-4GB allocation on 32-bit WoW64, CPU vector on 64-bit) kept
mapped until buffer release so post-`Unlock` CPU writes remain valid without UAF
or unmap crashes. Dirty backing contents are uploaded safely to Metal before
queue submission/draw flush. Dynamic, non-write-only, and shared buffers are
never routed through this path.

**R-CORE-3.12** *(DXVK buffer lock & swapchain/reset compatibility knobs.)*
- `d3d9.allowDiscard` (`DXMT9_ALLOW_DISCARD`, default `True`): when `False`,
  strips `D3DLOCK_DISCARD` (`0x2000`) from incoming vertex/index buffer locks.
- `d3d9.allowDirectBufferMapping` (`DXMT9_ALLOW_DIRECT_BUFFER_MAPPING`, default
  `True`): when `False`, disables the zero-copy `D3DPOOL_MANAGED` UMA direct-map
  path and routes locks through staged `core::Buffer::storage_`.
- `d3d9.cachedWriteOnlyBuffers` (default `False`): accepted and shadowed (no-op
  on Apple Silicon UMA because `StorageModeShared` is already cache-coherent).
- **R-CORE-2.10** *(Device reset/focus-loss/frontbuffer knobs)*:
  `d3d9.countLosableResources` (`DXMT9_COUNT_LOSABLE_RESOURCES`, default `True`)
  gates base-D3D9 `Reset()` rejection on live `D3DPOOL_DEFAULT` refs;
  `d3d9.deviceLossOnFocusLoss` (`DXMT9_DEVICE_LOSS_ON_FOCUS_LOSS`, default
  `False`) transitions base D3D9 `Present()` to `D3DERR_DEVICELOST` /
  `deviceNotReset_` on exclusive-fullscreen focus loss; `d3d9.extraFrontbuffer`
  (`DXMT9_EXTRA_FRONTBUFFER`, default `False`) adds one extra swapchain buffer
  (clamped to `<= 3`).

---

## 4. Resource Lifetime and Ownership

**R-CORE-4.1** All COM objects returned from the device must implement correct
`AddRef` / `Release` reference counting. An object must not be destroyed until its
reference count reaches zero.

**R-CORE-4.2** Resources must track their owning device. `GetDevice()` on any resource
must return that device with an incremented reference count.

**R-CORE-4.3** Resources created with `D3DPOOL_DEFAULT` must be destroyed when
`Reset()` is called or the device is destroyed, whichever comes first.

**R-CORE-4.4** Resources created with `D3DPOOL_MANAGED` must maintain a system-memory
backup. The GPU copy may be invalidated and re-uploaded transparently; the
application-visible contents must not change as a result.

**R-CORE-4.5** `Lock()` on a vertex buffer or index buffer must return a CPU-writable
pointer. `Unlock()` must make those writes visible to subsequent GPU draws. The lock
semantics of `D3DLOCK_DISCARD` and `D3DLOCK_NOOVERWRITE` must be respected: DISCARD
allows the implementation to return a fresh allocation; NOOVERWRITE guarantees the
application will not overwrite in-use regions.

**R-CORE-4.5.1** A PE-side cache for `D3DPOOL_MANAGED` buffer
`D3DLOCK_READONLY` locks must snapshot the complete resource generation, even
when the caller requests a subrange. This preserves the Wine-runtime behaviour
observed by older applications that pass an element count as the lock size but
then index the mapped managed backing with the element stride. Cache hits may
return an offset pointer into that complete snapshot; a writable lock or other
CPU-visible mutation must invalidate the generation before another hit.

**R-CORE-4.6** `Lock()` on a texture surface must return a CPU-accessible pointer with
the correct pitch. Modifications made before `Unlock()` must be visible in subsequent
texture samples.

**R-CORE-4.7** `IDirect3DSurface9::GetContainer()` must return the owning texture when
the surface is a mip level, and the device when it is a standalone render target.

**R-CORE-4.8** Public COM reference counts must match D3D9 compatibility
behaviour, not merely internal lifetime needs. `Get*` methods that return COM
objects must add a public reference. State setters and generated helper objects
must follow the observed D3D9/Wine rules, including the `SetVertexDeclaration()`
no-public-AddRef behaviour and stable cached FVF-generated declarations.

**R-CORE-4.9** Implicit swap-chain, back-buffer, depth-stencil, texture-level
surface, and device-child lifetimes must match Wine's D3D9 reference-count
tests. The implementation may hold private backend handles for deferred
execution, but those private retains must not change application-visible COM
reference counts.

**R-CORE-4.9.1** A canonical PE swap-chain/back-buffer cache must preserve
wrapper allocation and generation-qualified raw identity without creating a
parent-child public-reference cycle. Its private cache credit must not be
included in the public COM count. A cache-only wrapper may regain a public
reference only through a live, synchronized owning getter; the required parent
references must be acquired before the result is published. The last public
release must discharge those parent references exactly once, including when a
parent release reentrantly evicts and destroys the cached child. Borrowed device
aliases must be cleared before cache eviction. Cache teardown must detach an
entry before releasing its credit. Native composition and actual PE tests must
cover ordinary Present with capture disabled, getter identity, Reset, and both
additional-swap-chain child/parent release orders; a passing capture or pixel
oracle alone does not prove this lifetime contract.

**R-CORE-4.10** Private data behaviour must be implemented by one common helper
used by surfaces, textures, cube textures, volume textures, volumes, vertex
buffers, and index buffers. `D3DSPD_IUNKNOWN` requires `SizeOfData ==
sizeof(IUnknown*)`; invalid sizes return `D3DERR_INVALIDCALL` and must not
replace existing data. `GetPrivateData()` must return `D3DERR_MOREDATA` with
the required size when the caller buffer is too small, AddRef stored
`IUnknown` values on successful retrieval, and leave the caller's size value
unchanged when the GUID is not found.

**R-CORE-4.11** Shared-handle and user-memory parameters must follow Windows
D3D9-compatible behaviour validated by Wine D3D9 tests. A non-null
`pSharedHandle` on a device created from `Direct3DCreate9()` returns
`E_NOTIMPL`. On Ex-capable devices, unsupported shared resources must fail with
the Windows D3D9-compatible error for the resource class and pool rather than
silently ignoring the handle.

**R-CORE-4.12** D3D9Ex user-memory resources are supported only for the
Wine-test-observed Windows D3D9 `D3DPOOL_SYSTEMMEM` cases. `CreateTexture()` with
`pSharedHandle != NULL`, `D3DPOOL_SYSTEMMEM`, and exactly one mip level must
bind the caller-supplied memory so `LockRect()` returns the same pointer and a
Windows D3D9-compatible pitch. `CreateOffscreenPlainSurface()` with
`D3DPOOL_SYSTEMMEM` and `pSharedHandle != NULL` follows the same ownership
model. Invalid level counts, scratch pool, cube/volume textures, and
vertex/index buffers must return the Windows D3D9-compatible
`D3DERR_INVALIDCALL` or `D3DERR_NOTAVAILABLE` for that resource class.

**R-CORE-4.13** For Ex `D3DPOOL_DEFAULT` resources, a null input value through
a non-null `pSharedHandle` creates an opaque dxmt9 shared-resource token and
writes it back to the caller. Passing that token to the same resource creation
method with an identical resource description must open the same Metal backing,
including from another D3D9Ex device in the same Wine process. Resource-class or
description mismatches must fail with `D3DERR_INVALIDCALL`; an importing device
must receive its own pool handle so resource lookup and deferred destruction
remain device-local. Cross-process transport requires a real Win32-handle to
IOSurface or `MTLSharedTextureHandle` bridge and remains a separate requirement.

---

## 5. Draw Calls

**R-CORE-5.1** `DrawPrimitive` and `DrawIndexedPrimitive` must submit geometry using
the currently bound vertex declaration (or FVF), stream sources, index buffer,
shaders, and all active render/texture/sampler state at the time of the call.

**R-CORE-5.2** `DrawPrimitiveUP` and `DrawIndexedPrimitiveUP` must copy caller-owned
vertex and index data into GPU-accessible memory before issuing the draw. The caller's
buffer may be freed immediately after the call returns.

**R-CORE-5.3** `D3DPT_TRIANGLEFAN` must be supported. It has no Metal equivalent and
must be decomposed into `D3DPT_TRIANGLELIST` before submission.

**R-CORE-5.4** `Clear()` must support independent clearing of color, depth, and
stencil. It must support rectangular sub-region clears via the `pRects` / `Count`
parameters.

**R-CORE-5.5** `StretchRect()` must be supported for surface-to-surface copies,
including copies to and from render targets, with and without scaling. The `Filter`
parameter (`D3DTEXF_NONE`, `D3DTEXF_POINT`, `D3DTEXF_LINEAR`) must be respected.

**R-CORE-5.6** `UpdateSurface()` must be supported for copying from a `D3DPOOL_SYSTEMMEM`
surface to a `D3DPOOL_DEFAULT` surface of a compatible format.

**R-CORE-5.7** `UpdateTexture()` must be supported for uploading all mip levels of a
`D3DPOOL_SYSTEMMEM` texture to a `D3DPOOL_DEFAULT` texture.

**R-CORE-5.8** `GetRenderTargetData()` must be supported for reading back a render
target into a `D3DPOOL_SYSTEMMEM` or `D3DPOOL_SCRATCH` surface. This operation is
permitted to stall the CPU until GPU completion.

**R-CORE-5.9** `ColorFill()` must fill a render target surface or plain surface with
a solid color. Partial-rectangle fills must be supported.

**R-CORE-5.10** Ordinary `DrawIndexedPrimitive` calls must remain indexed through the
default production path and use the active index buffer or copied UP index payload.
Expansion into a non-indexed transient vertex stream is permitted only for explicit
diagnostics under `DXMT9_FORCE_EXPAND_INDEXED=1` or required primitive conversion
such as `D3DPT_TRIANGLEFAN` decomposition.

**R-CORE-5.11** `SetStreamSourceFreq()` state must reach ordinary bound draws,
not only software-vertex-processing fallbacks. Stream 0
`D3DSTREAMSOURCE_INDEXEDDATA | N` selects `N` draw instances. A stream using
`D3DSTREAMSOURCE_INSTANCEDATA | D` advances once per `D` instances, using
`instance_id / D` for its vertex-element address. Frequency state must survive
state-block capture/apply and compact PE/unix draw recording, and the Metal draw
must use the resulting instance count.

**R-CORE-5.12** `D3DRS_MULTISAMPLEMASK` defaults to `0xffffffff` and, for a
maskable multisampled render target, must be applied per draw by both
programmable and fixed-function pixel shaders through the Metal fragment
`[[sample_mask]]` output. Single-sample targets use an all-ones effective mask.
Per-draw alpha-test overrides must not overwrite the sample mask. A tile
fixed-function path that cannot emit the same mask must route the draw through
the portable fragment path.

---

## 6. Shaders

**R-CORE-6.1** `CreateVertexShader()` and `CreatePixelShader()` must accept D3D9
shader bytecode for all shader models the device reports as supported in `D3DCAPS9`.
The target shader model coverage is **SM 1.x through SM 3.0** (vs_1_1, ps_1_1
through ps_1_4, vs_2_0, ps_2_0, vs_2_x, ps_2_x / ps_2_a / ps_2_b, vs_3_0, ps_3_0).
SM 1.x must be supported because many DX8-era games use ps_1_4 / vs_1_1 and will not
accept a device that reports only SM 2.0.

**R-CORE-6.2** `SetVertexShaderConstantF/I/B` and `SetPixelShaderConstantF/I/B` must
store constants into the device shadow. Their values must be visible to shaders
dispatched by subsequent draw calls.

**R-CORE-6.3** When no vertex shader is set (`SetVertexShader(NULL)`), the fixed-
function vertex pipeline must be active. Its behavior must be governed by the
transform state, lighting state, material, active lights, FVF, and fog parameters.

**R-CORE-6.4** When no pixel shader is set (`SetPixelShader(NULL)`), the fixed-
function texture-and-lighting blending pipeline must be active. Its behavior must be
governed by the texture stage state chain (`D3DTSS_COLOROP`, `D3DTSS_ALPHAOP`, and
related arguments).

**R-CORE-6.5** Translated programmable pixel shaders must preserve D3D texture
coordinates by default. `texld` / `TEX` and related sampling instructions must
not globally invert the V coordinate in the pixel shader. Texture orientation
differences between D3D and Metal must be handled by resource upload/readback,
surface addressing, and vertex/raster coordinate mapping rather than by a
default pixel-shader V flip.

**R-CORE-6.6** `DXMT9_DEBUG_FORCE_PIXEL_V_FLIP` is a diagnostic source-contract
override only. When set, translated programmable pixel shaders may emit an
explicit `1.0f - v` coordinate transform to bisect texture-orientation bugs.
This flag must be off by default, must not be required for correct rendering,
and must remain independent from vertex clip-space Y debugging.

**R-CORE-6.7** Programmable shader decode, validation/lowering, IR
normalization, and Metal Shading Language generation must be deterministic,
stateless functions over explicit bytecode, capability, fixed-function key, and
translation-option inputs. They must not read mutable `DeviceState`, COM object
identity, backend caches, or global debug state except through explicit
parameters, and their outputs must be unit-testable as values: IR, MSL text,
resource binding metadata, diagnostics, or errors.

**R-CORE-6.8** *(Strict D3D9 float emulation & sampler-type policy.)*
When `d3d9.floatEmulation = Strict` (`DXMT9_FLOAT_EMULATION`, values
`auto | strict | false`, default `auto`), shader lowering must enforce D3D9's
zero-times-non-finite (`0 * Inf/NaN = 0`) rule across `MUL`, `MAD`, `DP3`,
`DP4`, and `DP2ADD` on both MSL and Direct AIR paths, disabling Metal
fast-math (`MTLMathModeSafe` / `AirEmitOptions::fastMath = false`) and
partitioning stage IR/AIR caches so `Strict` shaders never collide with `Auto`
variants. `d3d9.forceSamplerTypeSpecConstants` (default `False`) is accepted
and stored in the cold snapshot for profile compatibility.

---

## 7. Vertex Format

**R-CORE-7.1** Both `SetFVF()` (legacy flexible vertex format) and
`SetVertexDeclaration()` (explicit `D3DVERTEXELEMENT9` array) must be supported and
interoperable. Setting one must not require the other to be cleared. A live
`SetFVF()` must resolve and cache its implicit declaration before publishing
FVF/declaration shadows or dirty bits; backend-null, PE-wrapper allocation, and
cache allocation failures must return a failure HRESULT without leaking either
owner, throwing across the `noexcept` COM boundary, or mutating those shadows.

**R-CORE-7.2** The `D3DFVF_XYZRHW` flag (pre-transformed, screen-space vertex) must
be handled. The backend must convert screen-space coordinates to Metal NDC, accounting
for D3D9's half-pixel offset convention.

**R-CORE-7.3** Multi-stream vertex binding (up to the device-reported
`MaxStreams` capability) must be supported.

**R-CORE-7.4** FVF and vertex declaration interop must match the Wine
`device.c` tests. Setting an FVF must create or reuse a stable generated vertex
declaration for equivalent FVF layouts; `GetVertexDeclaration()` must return the
same cached declaration object for repeated equivalent FVF conversions; switching
between explicit declarations and FVF must preserve the public refcount
behaviour observed by Wine.

**R-CORE-7.5** Vertex clip-space Y correction is a vertex/raster contract, not a
pixel texture-coordinate contract. The default programmable vertex-shader
translation must not inject a global debug Y inversion. `DXMT9_DEBUG_FLIP_VERTEX_Y`
may force `out.position.y = -out.position.y` only as a diagnostic bisect path;
it must be controlled separately from `DXMT9_DEBUG_FORCE_PIXEL_V_FLIP`.

---

## 8. Queries

**R-CORE-8.1** `D3DQUERYTYPE_EVENT` (GPU completion fence) must be supported.
`Issue(D3DISSUE_END)` followed by `GetData()` must correctly indicate whether the GPU
has completed all prior commands.

**R-CORE-8.2** `D3DQUERYTYPE_OCCLUSION` must be supported if the Metal device supports
visibility result buffers. The returned sample count is an approximation and is
permitted to be clamped to a boolean (non-zero = visible).

**R-CORE-8.3** Query object validation must follow Windows D3D9-visible
behaviour validated by Wine D3D9 tests. Invalid query types return
`D3DERR_NOTAVAILABLE`; `GetDataSize()` must match the type-specific public size,
including `sizeof(DWORD)` for occlusion and `sizeof(BOOL)` for
timestamp-disjoint; `CreateQuery(type, NULL)` must act as a support probe
without returning an object; failed query creation must preserve the caller's
out pointer when the Wine behavioural oracle observes preservation; pre-issue
`GetData()` and backend-unavailable query data must write deterministic
Windows-compatible bytes for the requested public data range and must not
overrun short caller buffers or leak uninitialised memory.

**R-CORE-8.4** *(Opt-in immediate event/flush query policy.)* When
`d3d9.queryEventImmediate = True` (`DXMT9_QUERY_EVENT_IMMEDIATE`, default `False`)
or `d3d9.queryFlushImmediate = True` (`DXMT9_QUERY_FLUSH_IMMEDIATE`, default `False`),
`D3DQUERYTYPE_EVENT` queries in `Issued` phase may return `S_OK` (`TRUE`)
immediately (for `eventImmediate`, on any valid `GetData` flags; for
`flushImmediate`, when `D3DGETDATA_FLUSH` is set). Argument validation
(`pData == NULL && size > 0`, invalid flags), `Building` phase, and non-`EVENT`
query types (`OCCLUSION`, `TIMESTAMP`, `TIMESTAMPDISJOINT`, `TIMESTAMPFREQ`,
`VCACHE`) are unaffected. When both knobs are `False`, strict GPU-completion
waiting (`NoEarlyResult`) remains mandatory.

---

## 9. Error Handling

**R-CORE-9.1** All API calls must return documented `HRESULT` codes. `D3D_OK`
(zero) on success, `D3DERR_INVALIDCALL` for bad arguments or illegal state
transitions, and `D3DERR_OUTOFVIDEOMEMORY` / `E_OUTOFMEMORY` for allocation failures.

**R-CORE-9.2** Null pointer arguments to methods that document them as invalid must
return `D3DERR_INVALIDCALL`, not crash.

**R-CORE-9.3** The device must never silently discard draw calls or state changes.
Either the operation succeeds or it returns an error.

**R-CORE-9.4** The PE/unix bridge ABI must preserve `HRESULT` failure causes.
Object creation entry points must return a status and an out handle, or an
equivalent structure, so validation, allocation, provider-load, and backend
failures are not collapsed to a generic `NULL` object /
`D3DERR_INVALIDCALL` result.

**R-CORE-9.5** dxmt9 intentionally prefers clean failure over reproducing
Windows access violations for invalid pointers. Wine tests that only validate a
process crash on invalid input are not required conformance targets; documented
optional pointers and observable HRESULT/refcount behaviour remain required.

---

## 10. IDirect3DDevice9Ex

The Ex interface is required for applications that probe `Direct3DCreate9Ex` or
call `ResetEx` / `PresentEx`. It extends the base device and factory interfaces
without changing existing semantics.

**R-CORE-10.1** `Direct3DCreate9Ex(SDKVersion, ppD3D)` must return a valid
`IDirect3D9Ex*` when `SDKVersion == D3D_SDK_VERSION`. `IDirect3D9Ex` inherits
all `IDirect3D9` methods; the existing factory implementation must be reused.

**R-CORE-10.2** `GetAdapterModeCountEx` and `EnumAdapterModesEx` MUST use
the snapshot in `R-CORE-1.8.3` and validate non-null filters before use.
`D3DFMT_UNKNOWN` matches all allowed adapter formats and
`D3DSCANLINEORDERING_UNKNOWN` matches both scanline orders. As a tested
`dxmt9-policy` extension, a null filter MUST select both wildcards.

**R-CORE-10.3** `IDirect3D9Ex::EnumAdapterModesEx(Adapter, pFilter, Mode, pMode)`
must fill a `D3DDISPLAYMODEEX` for the matching mode.
`D3DDISPLAYMODEEX::ScanLineOrdering` must report the mode's observable scanline
ordering when known; otherwise it may report
`D3DSCANLINEORDERING_PROGRESSIVE`. Tests must not require a hardcoded value
when the host display reports a different valid ordering.

**R-CORE-10.4** `IDirect3D9Ex::GetAdapterDisplayModeEx(Adapter, pMode, pRotation)`
must return the current display mode as `D3DDISPLAYMODEEX`.
When `pRotation` is non-null, `*pRotation` must reflect the host display
rotation if available; otherwise it may report
`D3DDISPLAYROTATION_IDENTITY`. A null `pRotation` is valid.

**R-CORE-10.5** `IDirect3D9Ex::GetAdapterLUID(Adapter, pLUID)` must return a
non-zero `LUID` that is stable for the adapter within the process lifetime.
It may be synthesised from the Metal device registry ID.

**R-CORE-10.6** `IDirect3D9Ex::CreateDeviceEx()` MUST create an
`IDirect3DDevice9Ex` on success. The additional `D3DDISPLAYMODEEX*` MUST
be null for windowed creation and specify a valid mode for fullscreen
creation under `R-CORE-2.7` and `R-CORE-1.8.5`.

**R-CORE-10.7** `IDirect3DDevice9Ex` inherits all `IDirect3DDevice9` methods.
The existing device implementation must be reused where behaviour is identical;
Ex-only validation and status reporting remain explicit at the PE COM boundary.

**R-CORE-10.8** `CheckDeviceState(hDestinationWindow)` must return `D3D_OK`
while the device is operational, `S_PRESENT_OCCLUDED` when the window is
minimised or occluded, and `D3DERR_DEVICELOST` when the device is lost. It
replaces `TestCooperativeLevel()` for Ex applications.

**R-CORE-10.9** `ResetEx(pPresentationParameters, pFullscreenDisplayMode)` must
behave identically to `Reset()` for `D3DPOOL_DEFAULT` invalidation and swap-chain
rebuild. When `pFullscreenDisplayMode` is non-`NULL` it must be forwarded through
`normalizePresentParameters()` after the R-CORE-2.7 windowed/fullscreen and
size/mode checks pass.

**R-CORE-10.10** `PresentEx(pSourceRect, pDestRect, hDestWindowOverride,
pDirtyRegion, dwFlags)` must present the swap chain. `pSourceRect`,
`pDestRect`, `pDirtyRegion`, and `dwFlags` are hints and may be ignored; the
full back buffer must always be presented.

**R-CORE-10.11** `SetMaximumFrameLatency(MaxLatency)` must accept values in the
range `0..30`. A value of `0` selects the implementation default of `4`; values
greater than `30` must return `D3DERR_INVALIDCALL`.
`GetMaximumFrameLatency()` must return the current effective value.

**R-CORE-10.12** `WaitForVBlank(SwapChainIndex)` must return `D3D_OK`. A
best-effort vblank wait is acceptable; a busy-sleep no-op is not.

**R-CORE-10.13** `CheckResourceResidency(pResourceArray, NumResources)` must
return `S_OK`. Metal manages residency transparently.

**R-CORE-10.14** `GetGPUThreadPriority(pPriority)` must return `D3D_OK` with
`*pPriority = 0`. `SetGPUThreadPriority(Priority)` must return `D3D_OK` and
ignore `Priority`. Metal does not expose GPU thread priority.

**R-CORE-10.15** `SetConvolutionMonoKernel()` and `ComposeRects()` must return
`E_NOTIMPL`.

**R-CORE-10.16** `CreateRenderTargetEx()` and
`CreateDepthStencilSurfaceEx()` must validate the Ex-only `Usage` argument
before delegating. `Usage` must not contain `D3DUSAGE_RENDERTARGET` or
`D3DUSAGE_DEPTHSTENCIL`; invalid usage returns `D3DERR_INVALIDCALL`.
`CreateOffscreenPlainSurfaceEx()` may return `E_NOTIMPL` until implemented; if
implemented, it must apply the same usage and shared-handle policy before
delegating. `pSharedHandle` handling follows R-CORE-4.11.

**R-CORE-10.17** Ex interface exposure is inherited from the creating factory,
matching Windows D3D9 behaviour captured by Wine D3D9 tests. A device created
from a `Direct3DCreate9()` factory must return `E_NOINTERFACE` for
`QueryInterface(IID_IDirect3DDevice9Ex)`. A device created from a
`Direct3DCreate9Ex()` factory must expose
`IDirect3DDevice9Ex`, even if it was created through the inherited
`IDirect3D9::CreateDevice()` method.

**R-CORE-10.18** D3D9Ex swap-chain exposure must follow the same rule:
swap chains produced by an Ex-created device may expose
`IDirect3DSwapChain9Ex`; swap chains produced by a base-created device must not.

---

## 11. Hot-Path Command Recording and Frame Pacing

The core must follow the DXMT-shaped performance boundary: D3D9 API calls
record dirty-delta state and emit flat POD opcodes on the PE side directly into
the negotiated shared-memory ring, while unix-side Metal 4 execution runs asynchronously on the Encode
thread.

The detailed PE state-domain, append/commit, identity, observer, and evidence
contracts are owned by
[`recorder/requirements.md`](recorder/requirements.md) (`R-CORE-REC-*`).

**R-CORE-11.1** D3D9 hot-path calls must not cross the Wine PE/unix boundary one
call at a time. `Set*`, `Draw*`, `Clear`, and ordinary surface operations must be
handled by PE-side state tracking and flat opcode emission into the shared ring
with conditional doorbell wakes (`R-BACK-45.17`).

**R-CORE-11.2** `SetRenderState`, `SetTextureStageState`, `SetSamplerState`,
`SetTexture`, `SetStreamSource`, `SetIndices`, `SetFVF`, `SetVertexDeclaration`,
`SetVertexShader`, `SetPixelShader`, shader constant setters, transform setters,
and render-target binding calls must update the core shadow state and dirty bits.
They must not emit a backend bridge call solely because state changed.

**R-CORE-11.3** Each recorded draw must resolve to a complete effective state before
encoding. The flat opcode stream carries only state deltas plus draw payloads,
and ordered decoding on the Encode thread against `DirectEncodeState` must
produce the exact effective state the D3D9 device had at record time. Later state
changes must not affect an already emitted draw.

**R-CORE-11.4** Ring packets and bulk-pool descriptors must contain only POD
command payloads and generation-qualified object identities. They must not
contain D3D9 COM pointers, Objective-C object pointers, unix C++ object
pointers, or lambdas.

**R-CORE-11.5** The PE ring producer must publish `tail` and issue conditional
doorbell wakes (only when `consumerState == SLEEPING` or required by sync
rules) on `Present` / `PresentEx`, synchronous readbacks, `D3DGETDATA_FLUSH`
queries, explicit flushes, ring/bulk-pool back-pressure, or `OP_WRAP` batch
boundaries. Optional early query cuts follow
[`R-CORE-11.5(g)`](queries/requirements.md#47-pe-query-submission-hints-r-core-115g)
and MUST preserve progress on an ordinary FLUSH poll.

**R-CORE-11.6** Hot Opcode Ring capacity (2–4 MiB) and Bulk Transfer Pool
budgets (8–16 MiB) must be bounded by default so draw-heavy workloads cannot
accumulate unbounded in-flight work or exhaust WoW64 low-4GB virtual address
space even when an application does not call `Present`.

**R-CORE-11.7** `Present` / `PresentEx` must obtain a frame token from the backend
queue or presenter for the committed present-bearing chunk. The core must not pace
frames by waiting on an encode-dequeued sequence ID.

**R-CORE-11.8** `SetMaximumFrameLatency(MaxLatency)` must configure the maximum
number of present-bearing frame tokens that may remain incomplete. The wait target
is GPU/presenter completion of an older frame token, not backend encode progress.

**R-CORE-11.9** A `MaxLatency` value of 1 must mean the application can be at most
one present-bearing frame ahead of queue/presenter completion. It must not force a
full device drain after every draw or state call.

**R-CORE-11.10** D3D9 getters and state blocks must read and write the PE-side
shadow state. `GetRenderState`, `GetTexture`, `GetStreamSource`, and
`IDirect3DStateBlock9::Capture/Apply` must not require a backend round trip solely
to observe ordinary mutable state.

**R-CORE-11.11** `DrawPrimitiveUP` and `DrawIndexedPrimitiveUP` must copy
caller-owned vertex/index memory into Bulk Transfer Pool staging slots (or
inline ring/synchronous fallback storage) before returning to the application.
Recorded UP draws must never retain pointers to application memory.

**R-CORE-11.12** Resource handles referenced by in-flight ring packets must
remain valid until both the Encode thread passes their ring position (`head`)
and GPU completion advances past their last use (`completedSeqId`). Application
`Release()` calls may drop COM references and emit `OP_RELEASE_OBJECT`, but must
not synchronously invalidate handles needed by earlier in-flight ring packets.

**R-CORE-11.13** Developer builds must expose diagnostics that count PE/unix
bridge and ring operations by class: ring doorbell wakes, elided wakes,
ring-full waits, Bulk Transfer Pool allocations and oversized fallbacks, coarse
resource operations, frame-token waits, and any compatibility fallback.

**R-CORE-11.14** The D3D9 hot-path architecture must preserve the DXMT-shaped
ownership boundary: PE `DeviceImpl` owns COM validation and authoritative
`DeviceState`; the PE ring writer owns dirty-delta flat POD emission; and the
unix Encode thread owns copy-once TOCTOU validation, stream-ordered lifecycle,
`DirectEncodeState`, Metal encoding, and presentation pacing. Data-oriented
helpers must not cross those ownership boundaries.

**R-CORE-11.15** `DeviceState` in the PE frontend remains the authoritative source
for D3D9 mutable state. Backend shadows, dirty masks, packet-local normalized
state, and cache keys are derived representations. They must be reconstructible
from ordered PE state updates and draw packets, and must not become the source
queried by D3D9 getters or state blocks.

**R-CORE-11.16** State-delta normalization, draw packet normalization, fixed-
function key construction, vertex declaration/FVF packet normalization, and
barrier packet insertion must be implemented as deterministic stateless
transforms wherever possible. Given explicit input values and options, these
transforms must produce the same packets, derived keys, diagnostics, and errors
without reading live COM objects, mutating `DeviceState`, issuing bridge calls,
or depending on backend execution state.

**R-CORE-11.17** Resource retention across the PE/unix boundary must follow
stream order in the flat opcode stream (`OP_RELEASE_OBJECT`, `OP_BUFFER_REBIND`)
and GPU `completedSeqId` waterlines without walking live D3D9 COM bindings or
taking per-chunk synchronous retention locks on the game thread.

**R-CORE-11.18** Stateless shader and packet transforms must have unit-testable
inputs and outputs. Tests must be able to exercise them with synthetic
`DeviceState` values, draw arguments, shader bytecode, backend capability
descriptors, and expected packet/IR/MSL/resource-reference outputs without
creating a real D3D9 device, loading `winemetal_dxmt9.so`, or submitting work to Metal.

**R-CORE-11.19** The production draw-snapshot cache must derive vertex and pixel
shader constant identity from the effective constant contents and the
shader-visible register ranges. Effective range writes may update an incremental
index, while broad or unknown state mutation must invalidate that index and force
a rebuild before reuse. Equal contents and usage must recover the same identity
after an A→B→A sequence; generation-only identity is insufficient. A hash match
must not bypass the authoritative payload shape and byte comparison.

---

## 12. Formal Verification Contracts (Domain-Owned)

Per `R-VERIF-41.1`, the D3D9 frontend owns the formal proof and reflection
contracts for resource creation/copy, StateBlock algebra, FVF/topology decoding,
transform matrix stack semantics, device/scene lifecycle, COM/VRAM conservation,
SWVP↔GPU refinement, and cross-boundary `HRESULT` atomicity. Legacy `R-VERIF-*`
IDs are preserved unchanged; all new formal obligations carry the independent
`F-CORE-*` prefix.

### 12.1 Resource Creation Pool, Usage, Mip-Levels & Shared Handles (`F-CORE-1`, `ResourceCreateSemantics`)

Traceability: `R-CORE-4.1`–`4.7`, `R-CORE-10.*`,
`formal/lean/Dxmt9Semantics/ResourceCreateSemantics.lean`,
`src/d3d9/wire/generated/d3d9_resource_copy_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_device_com_cold_helpers.inc.hpp`,
`src/d3d9/pe/d3d9_pe_device_com_resources.cpp`.

- **F-CORE-1.1 (Full mip-chain count & explicit level bounds)**:
  `fullMipLevelCount` MUST be positive and monotone, and `validateTextureLevels`
  MUST reject any zero dimension or explicit `levels > fullMipLevelCount(maxDim)`
  (`full_mip_level_count_positive_and_monotone`,
  `validate_texture_levels_rejects_zero_dim_and_overlong`).
- **F-CORE-1.2 (`D3DUSAGE_AUTOGENMIPMAP` creation contract)**:
  `validateAutogenTexture` MUST reject volume textures, `D3DPOOL_SYSTEMMEM`,
  `D3DPOOL_SCRATCH`, and `levels > 1`, and `seedTextureLevelCount` MUST return `1`
  when `levels = 0` with `AUTOGENMIPMAP`
  (`validate_autogen_rejects_volume_sysmem_scratch_and_multi_level`).
- **F-CORE-1.3 (Universal D3D9Ex `D3DPOOL_MANAGED` rejection & Pool×Usage compatibility)**:
  `validateResourcePoolAndUsage` MUST reject `D3DPOOL_MANAGED` on D3D9Ex across ALL
  resource kinds (textures, buffers, and surfaces), reject `SCRATCH` on buffers and
  `MANAGED` on offscreen plain surfaces, enforce `RT`/`DS => DEFAULT` and
  `!(RT|DS && DYNAMIC)`, and reject `DYNAMIC` on `MANAGED`/`SCRATCH`
  (`ex_rejects_managed_pool_for_all_resources`,
  `buggy_ex_buffer_allowing_managed_pool_refuted`,
  `buffer_rejects_scratch_and_offscreen_rejects_managed`).
- **F-CORE-1.4 (Shared-handle `HRESULT` policy)**:
  `validateSharedHandle` MUST return `E_NOTIMPL` on non-Ex devices and enforce exact
  Wine pool/level contracts on D3D9Ex (`D3DERR_NOTAVAILABLE` on non-`DEFAULT` buffers,
  `SYSTEMMEM` 1-mip user memory for 2D textures) (`shared_handle_non_ex_always_not_impl`,
  `shared_handle_ex_pool_policy_exact`).

### 12.2 Resource Pool & Copy Contracts (`R-VERIF-25`, `ResourceCopySemantics`)

Traceability: `formal/lean/Dxmt9Semantics/ResourceCopySemantics.lean`,
`src/d3d9/wire/generated/d3d9_resource_copy_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_device_com_resources.cpp`.

- **R-VERIF-25.1 (Resource pool copy validity)**:
  `UpdateSurface` (`SYSTEMMEM -> DEFAULT`), `GetRenderTargetData` (`DEFAULT -> SYSTEMMEM`),
  `UpdateTexture` (`SYSTEMMEM -> DEFAULT`), and `StretchRect` (`DEFAULT -> DEFAULT`)
  MUST obey the reflected `4 x 4 x 4` pool-pair matrix across 2D, Cube, and Volume
  resources (`copy_op_pool_matrix_exact`).
- **R-VERIF-25.2 (`UpdateTexture` mip-chain sub-level planning)**:
  `resolveUpdateTextureMipPlan` MUST locate exact mip-halving sub-level alignments
  across mismatched pyramid dimensions and stay strictly within source and
  destination level counts (`update_texture_mip_plan_bounds_and_match`).
- **R-VERIF-25.3 (UMA storage mode correspondence)**:
  D3D9 pools MUST map monotonically to Apple Silicon UMA Metal storage modes
  without violating CPU/GPU access contracts (`uma_storage_mode_sound`).

### 12.3 StateBlock Capture/Apply Algebra & Default State (`R-VERIF-29`, `StateBlockSemantics`)

Traceability: `formal/lean/Dxmt9Semantics/StateBlockSemantics.lean`,
`src/d3d9/wire/generated/d3d9_stateblock_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_state_views.hpp`,
`src/d3d9/pe/d3d9_pe_default_state.hpp`.

- **R-VERIF-29.1 (Exhaustive `D3DSBT_*` scope partition)**:
  Every `D3DRS_*` (`Fin 256`), `D3DTSS_*` (`Fin 64`), `D3DSAMP_*` (`Fin 16`), and
  device category (`Fin 22`) MUST be classified by the reflected `StateBlockScope`
  partition: 61 pixel RS / 45 vertex RS / 4 shared RS, 18 pixel / 2 vertex TSS,
  sampler `1..12` pixel / `13` vertex, and 10 vertex categories including
  `StreamFrequency` (`stateBlock_renderState_exact_counts`,
  `stateBlock_pixel_critical_states_included`,
  `stateBlock_vertex_critical_states_included`, `stateBlock_tss_exact_partition`,
  `stateBlock_sampler_disjoint_cover`, `stateBlock_category_partition`).
- **R-VERIF-29.2 (D3D9 initial / `Reset()` default state reflection)**:
  Initial/`Reset()` defaults for `D3DRS_*`, `D3DTSS_*` (`0..7`), and `D3DSAMP_*`
  (`0..19`) MUST be reflected from Lean 4 with dynamic overrides only for
  `D3DRS_ZENABLE` and `D3DRS_POINTSIZE_MAX` (`stateBlock_default_state_invariants`).
- **R-VERIF-29.3 (Abstract `Capture`/`Apply` restoration & isolation laws)**:
  `Capture` and `Apply` MUST satisfy identity, masked restoration, unmasked
  isolation, idempotence, and right-biased composition (`stateBlock_capture_apply_laws`,
  `buggy_pre_fix_stateblock_omissions_refuted`).

### 12.4 FVF-to-VertexDeclaration Synthesis & Primitive Topology Algebra (`R-VERIF-30`, `FvfTopologySemantics`)

Traceability: `formal/lean/Dxmt9Semantics/FvfTopologySemantics.lean`,
`src/d3d9/wire/generated/d3d9_fvf_topology_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_device_impl.hpp`,
`src/d3d9/pe/d3d9_pe_process_vertices.cpp`,
`src/d3d9/pe/d3d9_pe_device.cpp`,
`src/dxmt9/metal/dxmt9_direct_metal_prefetch.mm`.

- **R-VERIF-30.1 (Canonical FVF position mask `0x400E`, blend/texcoord decoding & stride)**:
  FVF position decoding MUST mask with `0x400E` (`XYZW` vs `XYZ`), decode
  `TEXCOORDSIZE1..4` identically across PE and Unix/Metal, emit contiguous
  4-byte-aligned elements summing to `fvfVertexStride`, and emit `BLENDINDICES`
  for `XYZB5` (`fvf_position_mask_distinguishes_xyzw_from_xyz`,
  `fvf_texcoord_format_table_exact`, `fvf_elements_contiguous_and_aligned`,
  `fvf_xyzb_total_bytes_exact`, `fvf_stride_and_xyzw_shift_exact`).
- **R-VERIF-30.2 (Primitive topology vertex count & `TRIANGLEFAN` expansion)**:
  `primitiveVertexCount` MUST return `0` when `primitiveCount = 0` across all 6
  topologies, reject invalid topologies or 32-bit overflow via `std::optional`,
  and `TRIANGLEFAN -> TRIANGLELIST` expansion MUST emit distinct in-bounds indices
  `< n + 2` (`primitive_vertex_count_zero_is_zero`,
  `primitive_vertex_count_monotone_and_exact`,
  `triangle_fan_expansion_bounds_and_distinct`).

### 12.5 Transform Matrix Stack, `MultiplyTransform` & Normal Matrix Algebra (`R-VERIF-40`, `TransformMatrixSemantics`)

Traceability: `formal/lean/Dxmt9Semantics/TransformMatrixSemantics.lean`,
`src/d3d9/wire/generated/d3d9_present_params_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_device.cpp`.

- **R-VERIF-40.1 (Row-vector 4×4 matrix algebra & D3D9 `MultiplyTransform` left-multiply)**:
  4×4 multiplication MUST be associative with identity and associate with row
  vectors; `MultiplyTransform(State, pMatrix)` MUST compute `(*pMatrix) * current`
  (`mat4_mul_assoc`, `mat4_identity_left_right`, `vec_mul_mat_assoc`,
  `d3d9_multiply_transform_applies_arg_first`,
  `buggy_right_multiply_transform_scales_translation_refuted`).
- **R-VERIF-40.2 (Normal matrix orthogonality, transpose laws & slot injectivity)**:
  Normal transform `(WV)^{-T}` MUST preserve `(t * M) · (n * M^{-T}) = t · n`,
  transpose MUST be involutive and anti-multiplicative, and transform state slot
  mapping MUST be injective (`normal_matrix_preserves_orthogonality`,
  `mat4_transpose_involutive_and_antimultiplicative`,
  `d3d9_transform_state_index_injective`).

### 12.6 Device Lifecycle, Lost/Reset & Scene FSM (`F-CORE-2`, `DeviceLifecycleSemantics` & `DeviceResetDrain`)

Traceability: `R-CORE-2.2`–`2.8`, `R-CORE-3.4`, `R-CORE-4.3`, `R-CORE-10.8`–`10.9`,
`formal/lean/Dxmt9Semantics/DeviceLifecycleSemantics.lean`,
`formal/tla/present/DeviceResetDrain.tla`,
`src/d3d9/wire/generated/d3d9_present_params_tables.generated.hpp`,
`src/d3d9/core/core.cpp`, `src/d3d9/pe/d3d9_pe_device*.cpp`.

- **F-CORE-2.1 (Closed Device Lifecycle & Base vs. Ex State-Transition Operator)**:
  The device lifecycle (`Active`, `Lost`, `NotReset`) MUST be formalized in
  Lean 4 as a closed total transition function `stepDeviceLifecycle` distinguishing
  base D3D9 (`TestCooperativeLevel` returning `D3D_OK` / `D3DERR_DEVICELOST` /
  `D3DERR_DEVICENOTRESET`) from D3D9Ex (`TestCooperativeLevel` always `D3D_OK`,
  `CheckDeviceState` prioritizing `D3DERR_DEVICELOST` over `S_PRESENT_OCCLUDED`,
  and never entering `NotReset`) (`ex_test_cooperative_level_always_ok`,
  `buggy_ex_test_coop_reporting_lost_refuted`, `check_device_state_lost_beats_occluded`,
  `ex_device_never_enters_not_reset`).
- **F-CORE-2.2 (`Reset` Precondition, Default-State Restoration & Scene Pairing)**:
  The formal model MUST prove that:
  1. Base `Reset()` MUST fail with `D3DERR_INVALIDCALL` and transition to
     `NotReset` whenever user-owned `D3DPOOL_DEFAULT` resources remain alive
     (`poolDefaultCount > 0`), whereas D3D9Ex permits `D3DPOOL_DEFAULT` survival
     (`base_reset_blocked_by_pool_default_enters_not_reset`,
     `buggy_ex_reset_rejecting_pool_default_refuted`).
  2. Successful `Reset()` / `ResetEx()` MUST atomically restore `Active`, clear
     `occluded` and `inScene = false`, and advance `epoch`
     (`successful_reset_restores_active_clears_scene_and_advances_epoch`).
  3. `BeginScene()` / `EndScene()` MUST form a closed 2-state toggle rejecting
     nested `BeginScene()` and unmatched `EndScene()` with `D3DERR_INVALIDCALL`
     and lost/not-reset devices with `D3DERR_DEVICELOST`
     (`scene_toggle_closed_and_lost_gated`).
- **F-CORE-2.3 (Complementary Temporal Model for `Reset` Drain & Resource Release)**:
  Bounded TLA+ model `DeviceResetDrain.tla` MUST prove that `Reset()` /
  `ResetEx()` drains all in-flight command chunks and retires swapchain/implicit
  backings strictly past `completedSeq` before publishing the new epoch, with
  named negative controls for premature reset-reclaim (`NoPrematureResetReclaim`)
  and stale-epoch draw admission (`NoStaleEpochDrawAdmitted`).
  *Exclusions:* OS window-focus/Alt-Tab notifications and Metal drawable
  recreation remain in GPU/WSI tests.

### 12.7 COM Ownership & VRAM Conservation Laws (`F-CORE-3`, implemented — F9)

Traceability: `R-CORE-2.9`, `R-CORE-4.1`–`4.9.1`,
`formal/lean/Dxmt9Semantics/ComOwnershipVramSemantics.lean` (8 core-only theorems),
`formal/tla/pe/ComContainerLifetime.tla` (two public references, one cache credit),
`src/util/config/generated/dxmt9_config_policy_tables.generated.hpp`,
`src/d3d9/wire/generated/d3d9_present_params_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_dual_com_lifetime.hpp`,
`src/util/config/runtime_config.cpp`.

- **F-CORE-3.1 (COM External vs. Internal RefCount & Implicit Container Conservation)**:
  A Lean 4 conservation model MUST formalize external COM refcounts (`extRef`),
  internal device/container refcounts (`intRef`), and parent-child forwarding
  (sub-surface / volume-level ↔ container texture/swapchain, implicit backbuffer
  & auto depth-stencil) and prove:
  1. An object is destroyed if and only if `extRef == 0 && intRef == 0`
     (no premature free while bound or referenced, no leak after last release).
  2. Private backend chunk retention never perturbs public `AddRef()`/`Release()`
     return counts (`R-CORE-4.8`).
  3. Implicit backbuffers / swapchain surfaces forward public refcounts to their
     owning container without double-counting `poolDefaultCount` on `Reset()`
     (`R-CORE-4.9`, `R-CORE-4.9.1`).
- **F-CORE-3.2 (Implicit Backbuffer/Container Concurrent Teardown TLA+ Refinement)**:
  A bounded TLA+ model MUST verify concurrent `Release`, `GetBackBuffer`,
  `GetSurfaceLevel`, `Reset`, and failed-`Reset` interleavings under
  `D3DCREATE_MULTITHREADED`, proving zero dangling parent pointers and exact
  conservation of private allocation credits (`R-CORE-4.9.1`), with named
  negative controls for double-decrement, orphaned-child destruction, and
  publication of the first public reference before parent acquisition.
- **F-CORE-3.3 (`GetAvailableTextureMem` Monotone VRAM Accounting Conservation)**:
  A Lean 4 model MUST formalize `base_vidmem_accounting_policy` parameterized by
  `d3d9.maxAvailableMemory` (`64..4095` MiB, `R-CORE-2.9`) and prove exact
  conservation across arbitrary allocation/destruction sequences: reported memory
  equals `saturatingSub(ceilingBytes, livePoolDefaultBytes)`, never wraps a
  32-bit `UINT`, and returns to `ceilingBytes` when all tracked allocations are
  released. *Exclusions:* Actual macOS/Metal physical heap fragmentation and
  OS virtual-memory pressure remain outside formal scope.

### 12.8 SWVP↔GPU Refinement & `HRESULT` Fail-Closed Atomicity (`F-CORE-4.1`–`4.2`, implemented — F11a / F12b)

Traceability: `R-CORE-6.*`, `R-CORE-9.1`–`9.5`,
`formal/lean/Dxmt9Semantics/CrossPathRefinementSemantics.lean` (`F-CORE-4.1`),
`formal/lean/Dxmt9Semantics/TracingHresultSemantics.lean` (`F-CORE-4.2`),
`src/d3d9/wire/generated/d3d9_present_params_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_process_vertices.cpp`,
`src/d3d9/pe/d3d9_pe_device*.cpp`, `src/d3d9/provider/device_c*.cpp`.

- **F-CORE-4.1 (SWVP `ProcessVertices` ↔ GPU FFP/VS Algebraic Refinement)**:
  A Lean 4 refinement proof MUST relate the CPU `ProcessVertices` / SWVP
  vertex-transform pipeline (position transform, normal matrix `(WV)^{-T}`,
  lighting, fog, texgen, and FVF output packing) against the proved GPU FFP/VS
  semantics (`R-VERIF-30`, `32`, `37`, `40`) over exact `RatQ`/`ExtVal`
  arithmetic, proving that identical `(decl, stream, transform, lighting)`
  inputs produce identical transformed semantic outputs across SWVP and GPU
  paths. *Exclusions:* IEEE-754 ULP rounding and SIMD vectorization order
  remain in native/GPU differential tests.
- **F-CORE-4.2 (PE↔Unix `HRESULT` Lossless Fail-Closed Propagation)**:
  A Lean 4 total codec model MUST formalize the cross-boundary error-code mapping
  (`Dxmt9Result` / Unix status ↔ Win32 `HRESULT`: `D3D_OK`, `S_FALSE`,
  `D3DERR_INVALIDCALL`, `D3DERR_NOTAVAILABLE`, `D3DERR_DEVICELOST`,
  `D3DERR_DEVICENOTRESET`, `D3DERR_OUTOFVIDEOMEMORY`, `E_OUTOFMEMORY`,
  `E_NOTIMPL`) and prove that:
  1. Every non-OK backend/bridge error maps strictly to a non-`SUCCEEDED`
     `HRESULT` (zero silent swallowing to `D3D_OK`, `R-CORE-9.1`–`9.5`).
  2. Validation failures leave caller out-pointers untouched (`nullptr`/unchanged
     per Wine oracle) and mutate zero PE shadow state (fail-closed atomicity).
  *Exclusions:* OS SEH exceptions and Wine loader import failures remain outside
  formal scope.

### 12.9 Opt-In Legacy Compatibility Workarounds (`F-CORE-5.1`–`5.3`, `F-QUERY-1.4`)

Traceability: `R-CORE-1.19`, `R-CORE-3.10`, `R-CORE-3.11`, `R-CORE-8.4`,
`formal/lean/Dxmt9Semantics/ConfigPrecedenceSemantics.lean`,
`formal/lean/Dxmt9Semantics/QueryApiSemantics.lean`,
`src/util/config/generated/dxmt9_config_policy_tables.generated.hpp`,
`src/d3d9/wire/generated/d3d9_query_api_tables.generated.hpp`.

- **F-CORE-5.1 (Display Mode Cap Bounds)**: `effectiveDisplayModeLimit` proves
  `0` is identity and `cap > 0` bounds count to `min(totalCount, cap)` with
  `cap <= 1024`.
- **F-CORE-5.2 (Lock-Bounds Expansion Safety)**: `effectiveBufferLockSize`
  proves exact pass-through when disabled, `offset + res = descSize` when enabled
  and valid, and includes a negative control refuting offset-ignoring overflow.
- **F-CORE-5.3 (Draw-Time Upload Eligibility)**: `usesDrawTimeUpload` proves
  exclusion of disabled, dynamic, non-write-only, and shared buffers.
- **F-QUERY-1.4 (Immediate Query Completion Gating)**:
  `queryAllowsImmediateCompletion` proves strict preservation of `NoEarlyResult`
  when both flags are `false`, exclusion of `Building` phase, invalid flags, and
  all non-`EVENT` query types, with a negative control refuting early
  `OCCLUSION` completion.
