---
type: "Spec"
title: "D3D9 Layer Spec"
description: "D3D9 spec, ownership, ordering, and evidence mapping."
tags: [specs, d3d9, spec]
---

# D3D9 Layer Spec

Detailed subtopic specs live in:

- `caps/spec.md` for concrete `D3DCAPS9` reported values.
- `formats/spec.md` for D3D9-to-Metal format mapping tables.
- `queries/spec.md` for deferred query sequencing and backend query records.
- `wsi/spec.md` for HWND-to-CAMetalLayer resolution and presentation lifecycle.
- `shader/spec.md` for shader IR, analysis passes, MSL emission, FFP key,
  half-pixel offset injection, alpha-test rewrite, precision policy, and the
  performance-driven decisions log that shapes the translator.

---

## 1. Object Model

The D3D9 layer exposes the standard D3D9 COM hierarchy. Each COM object wraps an
internal implementation object and bridges to the backend through a defined interface.

```mermaid
classDiagram
    class IDirect3D9 {
        <<COM interface>>
        +CreateDevice()
        +GetDeviceCaps()
        +CheckDeviceFormat()
        +EnumAdapterModes()
    }
    class IDirect3DDevice9 {
        <<COM interface>>
        +BeginScene() / EndScene()
        +Draw*()
        +Clear()
        +Present()
        +SetRenderState()
        +SetTexture()
        +SetTransform()
        +SetVertexShader() / SetPixelShader()
        +CreateTexture() / CreateVertexBuffer() ...
    }
    class IDirect3DResource9 {
        <<COM interface>>
        +GetDevice()
        +GetType()
        +GetPriority()
    }
    class Resources["IDirect3DTexture9\nIDirect3DVertexBuffer9\nIDirect3DIndexBuffer9\nIDirect3DSurface9"] {
        <<COM interface>>
    }
    class IDirect3DVertexDeclaration9
    class IDirect3DVertexShader9
    class IDirect3DPixelShader9
    class IDirect3DStateBlock9
    class IDirect3DSwapChain9

    IDirect3D9 --> IDirect3DDevice9 : CreateDevice
    IDirect3DDevice9 --> Resources : CreateTexture etc.
    IDirect3DDevice9 --> IDirect3DVertexDeclaration9 : CreateVertexDeclaration
    IDirect3DDevice9 --> IDirect3DVertexShader9 : CreateVertexShader
    IDirect3DDevice9 --> IDirect3DPixelShader9 : CreatePixelShader
    IDirect3DDevice9 --> IDirect3DStateBlock9 : CreateStateBlock
    IDirect3DDevice9 --> IDirect3DSwapChain9 : implicit + CreateAdditionalSwapChain
    IDirect3DResource9 <|-- Resources
```

Every COM object is reference-counted. Ordinary uncached children are destroyed
at their last public release. Canonical PE swap-chain/back-buffer caches separate
one private allocation credit from public references (`R-CORE-4.9.1`): the cache
preserves wrapper/raw identity, not a reverse public reference to its owner.
A publicly referenced child retains its parents; a cache-only child borrows
them under cache-owner dominance. Allocation is destroyed only after both
counts are zero.

Last-public-release effects transfer parent holds into local ownership before
callbacks. Parent releases can reentrantly delete the child via cache eviction;
no child storage may be accessed afterward. A cache-only reacquisition requires
a live owning getter and the existing multithreaded recorder/cache guard. Atomic
reference transitions alone do not prove that dominance or serialize cache-map
access. Duplicate/failed insertion must consume the candidate's public and
private credits separately, without publishing a dangling canonical alias.

Factory and device objects also carry an `extended` creation flag. The concrete
implementation may share one class for base and Ex objects, but
`QueryInterface()` must gate Ex interfaces on that flag:

- `Direct3DCreate9()` creates `extended = false`; `IID_IDirect3D9Ex` and
  `IID_IDirect3DDevice9Ex` queries fail with `E_NOINTERFACE`.
- `Direct3DCreate9Ex()` creates `extended = true`; both the factory and devices
  created from it expose their Ex interfaces.
- `IDirect3D9Ex::CreateDevice()` still creates an Ex-capable device because the
  capability follows the parent factory, not the specific creation method.

### 1.1 Factory Validation

The factory front-end performs Windows D3D9-compatible argument validation,
using Wine D3D9 tests as the behavioural oracle, before calling backend
capability code:

| Method | Front-end validation |
|---|---|
| `GetAdapterDisplayMode()` / `GetAdapterDisplayModeEx()` / `GetDisplayMode()` | Expose display modes as D3D9 adapter formats. If the internal backend or back-buffer mode is `A8R8G8B8`, report `X8R8G8B8` so apps do not reuse alpha formats as adapter formats. |
| `GetAdapterModeCount*` / `EnumAdapterModes*` | Use the [PE display snapshot](#12-wine-display-modes) with `X8R8G8B8` and `R5G6B5` as the only adapter formats. |
| `CheckDeviceType()` | Reject invalid adapter indices with `D3DERR_INVALIDCALL`; reject valid but unavailable device types with `D3DERR_NOTAVAILABLE`; reject invalid non-D3D9 device-type enum values with `D3DERR_INVALIDCALL`; reject fullscreen display formats other than `X8R8G8B8` and `R5G6B5` with `D3DERR_NOTAVAILABLE`. |
| `CheckDeviceFormat()` | Accept only adapter formats `X8R8G8B8`, `R5G6B5`, and `X1R5G5B5`; return `D3DERR_INVALIDCALL` for `UNKNOWN`, `D3DERR_NOTAVAILABLE` for other invalid non-zero adapter formats, and `D3DERR_INVALIDCALL` for unsupported resource types. |
| `CheckDeviceMultiSampleType()` | Validate adapter and device-type enum before backend sample-count checks; invalid multisample enum values return `D3DERR_INVALIDCALL`; `D3DMULTISAMPLE_NONE` succeeds and reports one quality level; well-formed unsupported sample counts return `D3DERR_NOTAVAILABLE` and preserve/write `pQualityLevels` according to Wine-test-observed Windows D3D9 behaviour. |
| `CheckDeviceFormatConversion()` | Validate adapter and device type before testing conversion support; identical source/destination formats return `D3D_OK`; unsupported well-formed conversions return `D3DERR_NOTAVAILABLE`. |
| `CreateDevice()` / `CreateDeviceEx()` | Validate presentation parameters, normalize the caller-visible `D3DPRESENT_PARAMETERS` on success, and return the exact creation failure `HRESULT` instead of collapsing failures to a null pointer. |

The bridge-facing factory creation call should therefore be status-based:

```c
HRESULT dxmt9c_factory_create_device2(
    D9CFactory *factory,
    uint32_t adapter,
    const D9CPresentParams *params,
    uint32_t behavior_flags,
    const D9CDisplayModeEx *fullscreen_mode,
    D9CDevice **out_device);
```

Older pointer-returning helpers may remain as compatibility shims, but the PE
COM implementation must use a path that preserves validation, provider-load,
allocation, and backend HRESULTs.

The PE `d3d9.dll` export table is also part of the factory-facing Windows D3D9
compatibility surface. Besides `Direct3DCreate9`, `Direct3DCreate9Ex`, and
`Direct3DShaderValidatorCreate9`, it must provide auxiliary exports observed in
Wine/Windows D3D9 export profiles, such as `D3DPERF_*`, `DebugSetMute`, and
loader-safe `Direct3DCreate9On12` stubs, so applications with static imports do
not fail before reaching factory creation.

Auxiliary exports are deliberately implemented on the PE side. They must not
force `winemetal_dxmt9.so` provider loading, and their safe-call behaviour is covered
by the Wine-oracle conformance harness:

| Export / interface | PE-side behaviour |
|---|---|
| `Direct3DShaderValidatorCreate9()` | Return a stable non-validating singleton with callable `QueryInterface`, `AddRef`, `Release`, `Begin`, `Instruction`, and `End` methods. |
| `D3DPERF_*` / `DebugSetMute` | No-op compatibility helpers with Wine/Windows-compatible return values; no backend interaction. |
| `Direct3DCreate9On12()` | Loader-safe entry point. It may create a normal Ex-capable D3D9 factory when 9On12 is disabled, but D3D12 interop interfaces remain query-safe stubs unless explicitly implemented. |

### 1.2 Wine Display Modes

`R-CORE-1.8` through `R-CORE-1.8.5`, `R-CORE-1.16` and `R-CORE-10.2` through
`R-CORE-10.4` in [requirements](requirements.md) govern the PE factory.
Wine supplies the modes visible to the Windows application. This includes
virtual modes that Wine exposes on the selected display. Discovery never
changes desktop settings or selects a benchmark resolution.

#### Discovery and lifetime

1. After `initPeRuntimeOnce` in `src/d3d9/pe/d3d9_pe_exports.cpp` applies
   DPI policy, `D3D9FactoryImpl` in `src/d3d9/pe/d3d9_pe_factory.cpp` takes
   the provider's adapter count and caps. Bind the single default adapter to
   the primary Wine monitor via `MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY)`
   and `GetMonitorInfoW` with `MONITORINFOEXW`. Keep its `szDevice` and
   `HMONITOR` on PE. Use the same name for `D3DADAPTER_IDENTIFIER9::DeviceName`
   and return that monitor from `GetAdapterMonitor`. Additional adapters
   require an explicit display association. Never cast a provider display ID
   to `HMONITOR`, infer ordinals from monitor order or add GPU adapters.
   Determine format support once per allowed format using backend render
   target capabilities, independently of fullscreen `CheckDeviceType`.
2. For each mapped name, call `EnumDisplaySettingsExW(name, index, &dm, 0)`
   from index zero through the first `FALSE`. Zero a fresh `DEVMODEW` and
   set `dmSize = sizeof(DEVMODEW)` before every call. Query
   `ENUM_CURRENT_SETTINGS` separately with the same name and flags. Preserve
   Wine's pixel dimensions without DPI scaling or orientation swaps.
3. Build the snapshot privately before publishing the factory. Serialize
   indexed scans across concurrent factory initializations because index
   zero refreshes the Win32 enumeration cache. Keep User32 calls outside
   factory cache and device locks. Check index, allocation and count bounds.
   On overflow or allocation failure, fail factory initialization through
   its existing error path without publishing a partial list.
4. Publish immutable per-adapter rows and indices for both COM interfaces.
   Count and indexed reads perform no further OS scans or provider calls.
   A new factory rediscovers modes after a display change. Existing indices
   stay stable until factory destruction. `GetAdapterDisplayMode*` queries
   `ENUM_CURRENT_SETTINGS` on each call so a desktop change remains visible
   without reordering the list. A failed current query on a valid adapter
   returns `D3DERR_NOTAVAILABLE` without writing mode or rotation.

#### Row normalization and views

Apply the same value transform to indexed and current records. The table
defines dxmt9's Wine runtime policy.

| Win32 input | D3D9 output |
|---|---|
| `DM_PELSWIDTH`, `DM_PELSHEIGHT`, `DM_BITSPERPEL` | Require all three fields. Reject zero dimensions and values beyond the adapter's maximum texture width or height. Map 32 bpp to `X8R8G8B8` and 16 bpp to `R5G6B5`. Skip other depths and unsupported render targets. |
| `DM_DISPLAYFREQUENCY` | Preserve distinct Hz values greater than one. Absent, zero and one denote the driver default and map to `D3DPRESENT_RATE_DEFAULT` (zero). |
| `DM_DISPLAYFLAGS` | Report interlaced when `DM_INTERLACED` is set in a valid field. Otherwise report progressive. |
| `DM_DISPLAYORIENTATION` | For current Ex queries map `DMDO_DEFAULT/90/180/270` to the corresponding D3D9 rotation. Use identity for absent or unknown orientation. A null rotation output is valid. |

If the indexed scan produces no eligible rows, use the eligible current
row alone. If both sources fail or the adapter is unmapped, publish an
empty list. An unmapped or invalid adapter has a null monitor. A valid
indexed list survives a failed current query. Apply the cold
`d3d9.forceAspectRatio` policy once to the adapter before query filters,
including the desktop fallback in `R-CORE-1.16`. Never fill an empty
format or scanline selection from another group.

Preserve first occurrence within each format. Ex deduplicates by
`(format, width, height, refresh, scanline)`. Base projects away scanline
and deduplicates again. Ex `UNKNOWN` scanline accepts both orders. An
explicit order selects only matching rows. Ex `D3DFMT_UNKNOWN` concatenates
`X8R8G8B8` then `R5G6B5`. A null Ex filter selects both wildcards as a
dxmt9 extension. Base requires an explicit allowed format. Validate adapter,
non-null filter size and enum fields, output pointer and Ex output size
before writing. Count and indexing use the same filtered view, including
the empty case and the bounds rules in `R-CORE-1.8.3`.

#### Fullscreen validation and the bridge

PE owns mode membership. After argument validation, fullscreen
`CheckDeviceType` returns `D3DERR_NOTAVAILABLE` for a display format with
no modes and otherwise checks backend capabilities. For `CreateDevice*`
and `Reset*`, apply `R-CORE-2.6` and `R-CORE-2.7` first. The device retains
access to its creating factory's snapshot and adapter ordinal for reset.
Match display format and dimensions, any explicit refresh and any specified
Ex scanline order. Default refresh accepts any rate. Map an alpha back
buffer to its display format for lookup only. An invalid fullscreen request
returns `D3DERR_INVALIDCALL` before rebuilding the swap chain. Preserve the
base and Ex cooperative-level rules in `R-CORE-2.5`. Keep backend and WSI
errors distinct from invalid parameters.

Pass the selected scalar parameters through the existing `D9CPresentParams`
and optional `D9CDisplayModeEx`. No monitor handles, OS structures or mode
arrays cross the bridge. In `src/d3d9/core/core_factory.cpp`,
`Factory::checkDeviceType` and `Factory::createDeviceValidated` retain
independent format, size and capability checks. The production path MUST
NOT recheck membership against `makeAdapterModes` in
`src/d3d9/core/core_format.cpp`. Synthetic fixtures remain useful for native
tests. Device and swap-chain getters retain their own presentation state.
Exclusive switching and surface rebinding remain under the
[WSI contract](wsi/requirements.md#5-fullscreen-and-multi-monitor).

#### Verification

| Contract | Required evidence |
|---|---|
| `R-CORE-1.8.2`–`1.8.4`, `1.16` | Use injected Wine rows in `dxmt9-pe-display-modes-spec` alongside `dxmt9-core-format-caps-spec` and `dxmt9-runtime-config-spec`. Cover 1280×800 without 1280×720, the inverse, duplicate rows, two refresh rates, both scanline orders, invalid fields, absent depths, ratio fallback, two displays, failed discovery and factory recreation. |
| `R-CORE-1.8`–`1.8.4`, `10.2`–`10.4` | Run [PE conformance](../../tests/conformance/d3d9/MANIFEST.toml) case `test_wine_display_modes_policy` alongside `test_factory_validation_return_codes`, `test_display_mode_ex_size_filter_smoke`, `test_ex_adapter_mode_enum_bounds` and `test_ex_adapter_display_mode_null_rotation`. Compare every index with an independent same-display Win32 scan on x64 and WoW64, app-local and builtin. Check identity, current settings, invalid inputs, sentinel outputs, wildcard filters and index equal to count. Label Wine discovery and null-filter cases `dxmt9-policy`. |
| `R-CORE-1.8.5` | Use `dxmt9-core-factory-validation-spec`, `dxmt9-pe-display-modes-spec` and `test_wine_display_modes_policy` to exercise fullscreen check, create and reset with an eligible 1280×800 fixture, an absent size, explicit and default refresh, and arbitrary windowed sizes. Prove a valid mode reaches backend validation even when absent from the old table. Check invalid reset results and cooperative levels against Wine `dlls/d3d9/tests/device.c` and `d3d9ex.c` (`test_reset`), plus `d3d9ex.c` (`test_reset_ex`). |

For [3DMark06](../../agents/rules/experiment_3dmark.rules.md), retain the
Wine list, D3D9 list and selected `Result.xml` dimensions together. If
1280×800 is eligible and 1280×720 is absent, verify that D3D9 lists
1280×800 and omits 1280×720. Application selection is separate evidence.
Compare scene FPS only after confirming equal rendered dimensions and
settings across backends.

---

## 2. Device State Structure

The device maintains a single state bag that is the authoritative source for all
mutable D3D9 state. No state lives implicitly in the backend.

```
DeviceState {
    // Rasterizer
    D3DVIEWPORT9        viewport
    RECT                scissorRect
    DWORD               renderState[D3DRS_COUNT]

    // Output merger
    IDirect3DSurface9*  renderTarget[4]             // MRT, index 0 is primary
    IDirect3DSurface9*  depthStencilSurface

    // Input assembler
    StreamBinding       streams[16]                 // {VB*, offset, stride}
    IDirect3DIndexBuffer9* indexBuffer
    IDirect3DVertexDeclaration9* vertexDecl
    DWORD               fvf

    // Shaders
    IDirect3DVertexShader9* vertexShader
    IDirect3DPixelShader9*  pixelShader
    float               vsConstF[256][4]
    int                 vsConstI[16][4]
    BOOL                vsConstB[16]
    float               psConstF[224][4]
    int                 psConstI[16][4]
    BOOL                psConstB[16]

    // Fixed-function
    D3DMATRIX           transform[D3DTS_TEXTURE7+1]
    D3DLIGHT9           lights[8]
    BOOL                lightEnabled[8]
    D3DMATERIAL9        material

    // Texture and sampler
    IDirect3DBaseTexture9* texture[16]
    DWORD               textureStageState[8][D3DTSS_COUNT]
    DWORD               samplerState[16][D3DSAMP_COUNT]

    // Clip planes
    float               clipPlane[6][4]

    // Scene gate
    bool                inScene
}
```

The state bag is read by the core when recording draw commands. The backend receives
only value records derived from this bag: full snapshots where needed, compact
state deltas on the canonical hot path, and opaque backend handles. It never
observes or mutates the live D3D9 state bag directly.

### 2.1 State Blocks

State blocks are PE-side snapshots or deltas of `DeviceState`; capture and apply
must not cross the Wine PE/unix boundary solely to observe mutable D3D9 state.

`CreateStateBlock()` uses the requested `D3DSTATEBLOCKTYPE` to select a state
mask:

| Type | Captured state |
|---|---|
| `D3DSBT_ALL` | render, texture/sampler, transforms, lights/material, shaders, constants, stream/index bindings, viewport/scissor, render targets |
| `D3DSBT_PIXELSTATE` | the D3D9 pixel render-state subset, pixel TSS/sampler subsets, pixel shader, and pixel constants; texture bindings are not captured |
| `D3DSBT_VERTEXSTATE` | the D3D9 vertex render-state subset, `TEXCOORDINDEX`/`TEXTURETRANSFORMFLAGS`, `DMAPOFFSET`, vertex shader, FVF/declaration, vertex constants, and light state; transforms, material, texture/stream/index bindings, and output attachments are not captured |

`BeginStateBlock()` records the delta between the base state and subsequent
state-setting calls. While recording is active, nested `BeginStateBlock()` and
existing state block `Capture()` / `Apply()` calls fail. The implementation must
preserve the D3D9 quirks covered by Wine's `stateblock.c`, including the
difference between `CreateStateBlock(D3DSBT_ALL)` snapshots and explicitly
recorded state blocks.

The explicit `BeginStateBlock()` / `EndStateBlock()` representation is PE
authoritative. State-setting calls made while recording update the typed
`StateBlockRecorded` candidate and intentionally do not publish a normal live
`PendingDelta`. A successful explicit-block `Apply()` must therefore copy the
recorded values into both `LiveShadow` and `PendingDelta`; the canonical
`APPLY_STATE` recorder path must publish every tracked category before the next
ordered consumer or draw. Success from an empty compatibility backend block is
not authority to clear those pending values. Predefined `CreateStateBlock()`
blocks keep their complete backend snapshot and remain backend-authoritative.

After `Apply()`, every derived cache that depends on stream bindings, index
buffers, textures, autogen-mipmap bits, render targets, shaders, or FVF-derived
declarations must be recomputed or marked dirty. Wine refreshes these side
caches after applying a state block; dxmt9 must do the equivalent for recorder
state and backend handle caches.

### 2.2 Explicitly Unsupported Render and Sampler States

The states below are accepted and shadowed in `DeviceState` (round-tripped via
`GetRenderState`, `GetSamplerState`, and state blocks) with no Metal backend
lowering because Metal lacks native equivalents and `D3DCAPS9` omits the
corresponding optional capability bits:

| State | Kind | Code | Reason |
|---|---|---|---|
| `D3DRS_ANTIALIASEDLINEENABLE` | `D3DRENDERSTATETYPE` | `176` | Metal provides no D3D9 antialiased-line rasterization mode. |
| `D3DSAMP_ELEMENTINDEX` | `D3DSAMPLERSTATETYPE` | `12` | Multi-element texture array indexing is unsupported. |
| `D3DSAMP_DMAPOFFSET` | `D3DSAMPLERSTATETYPE` | `13` | Displacement-map / N-patch sampling is unsupported (`D3DCAPS9` displacement-map and adaptive-tessellation bits stay clear). |

---

## 3. Core / Backend Boundary

The D3D9 layer and the Metal backend communicate through a coarse command-stream
interface. The core knows nothing about Metal objects; the backend knows nothing
about D3D9 COM.

The Wine PE/unix boundary is performance-sensitive. D3D9 hot-path calls must not
cross it one call at a time. The core records draw, clear, surface, query, and
present work into a PE-side command chunk. The chunk is committed to the unix-side
backend as a single bridge operation when it is full or when ordering requires it.

```mermaid
graph LR
    subgraph PE["PE side: d3d9.dll + winemetal_dxmt9.dll"]
        DEV["IDirect3DDevice9 impl"]
        STATE["DeviceState (shadow)"]
        RES["Resource COM wrappers"]
        REC["D3D9 CommandRecorder\nPOD CommandChunk builder"]
        BRIDGE["winemetal bridge ABI\ncommitChunk()\ncreate/destroy/map/unmap\nwaitFrameToken()"]
    end

    subgraph Unix["Unix side: winemetal_dxmt9.so"]
        CQ["CommandQueue\nchunk import + encode thread"]
        MTL["Metal backend\nPSO cache\nResource allocator\nPresenter"]
    end

    DEV -->|reads| STATE
    DEV -->|Set* updates| STATE
    DEV -->|Draw/Clear/Present records| REC
    RES -->|holds opaque handles| DEV
    REC -->|one unix-call per committed chunk| BRIDGE
    BRIDGE --> CQ
    CQ --> MTL
```

The bridge may expose resource lifecycle and map/unmap operations separately because
they are not per-draw hot-path calls. Draw/state submission itself is chunked.

### 3.1 Hot-Path Recording Model

```mermaid
flowchart TD
    A["Application calls SetRenderState / SetTexture / SetStreamSource"] --> B["Update DeviceState\nmark dirty bits"]
    B --> C["No unix call"]

    D["Application calls Draw*"] --> E["Record draw payload\nand dirty state delta"]
    E --> F["Append DrawCommand to PE CommandChunk"]
    F --> G{Chunk full\nor explicit ordering point?}
    G -->|No| H["Return to application"]
    G -->|Yes| I["commitChunk(CommandChunk)\none PE to unix transition"]

    J["Application calls Present / Query / Readback"] --> K["Append ordering command"]
    K --> I
```

This model follows upstream DXMT's important property: API calls record work on the
PE side, while backend execution and Metal calls happen later. dxmt9 must not depend
on a unix transition for every `DrawPrimitive`, `DrawIndexedPrimitive`, or `Set*`
call.

The ownership shape remains DXMT-like even when the implementation is highly
data-oriented: `DeviceImpl` owns D3D9 COM validation and the authoritative
`DeviceState`; `CommandRecorder` / `CommandChunk` own packet construction; and the
unix-side `CommandQueue` owns ordered import, backend shadow replay, Metal encoding,
and presentation pacing.

```mermaid
flowchart LR
    DEV["DeviceImpl\nCOM + authoritative DeviceState"] --> REC["CommandRecorder\nstateless normalizers"]
    REC --> CHUNK["CommandChunk\nPOD packets + derived retains"]
    CHUNK --> CQ["CommandQueue\nordered replay + Metal encode"]
```

### 3.2 DXMT Concept Mapping and Intentional Divergence

dxmt9 maps DXMT concepts to the D3D9 PE/unix split by preserving ownership and
submission timing while changing the command representation. Upstream DXMT can use
C++ command objects and lambda captures inside one native process; dxmt9 records
versioned POD packets because command chunks cross the Wine PE/unix boundary.

| Upstream DXMT shape | dxmt9 shape |
|---|---|
| Immediate context owns API state and validation | PE `DeviceImpl` owns COM validation, getters, state blocks, and the authoritative `DeviceState` |
| Command recorder appends executable command objects | PE `CommandRecorder` appends POD records and inline payloads to a `CommandChunk` |
| `CommandChunk` carries native command objects/lambdas | `CommandChunk` carries only bridge-stable records, scalar payloads, and opaque backend handles |
| In-process backend calls can share native pointer types | The `winemetal` bridge ABI marshals chunk commits, coarse resource operations, map/unmap, and frame-token waits; no COM, Objective-C, unix C++ object pointer, or lambda crosses it |
| `CommandQueue` owns deferred execution and Metal command-buffer completion | unix `CommandQueue` owns ordered import, backend shadow replay, Metal encoding, sequence fences, and present-bearing frame tokens |
| Deferred resource safety is private to queue execution | Resource lifetime is pinned by handle-retention lists derived from serialized records; public COM refcounts and D3D9 bindings remain PE-side semantics |
| Helper preparation may be embedded in command objects | State deltas, draw packets, shader lowering, format conversion, FFP keys, barriers, and retention scans are stateless value transforms wherever possible |

The divergence is intentional: POD records make ABI versioning, validation,
record replay, and unit tests explicit. They must not change the DXMT ownership
model: PE code records D3D9 work, the bridge transports records, and the unix
queue owns execution, fences, and frame pacing.

### 3.3 D3D9 Recorder Invariants

The recorder is a D3D9 state machine first and a batching optimization second. It
must preserve immediate API semantics even though execution is deferred.
The normative state algebra, transaction outcomes, lifetime settlement, and
acceptance matrix are in [`recorder/spec.md`](recorder/spec.md); this section is
the parent architecture summary.

```mermaid
stateDiagram-v2
    [*] --> Clean : device created
    Clean --> Dirty : Set* updates DeviceState
    Dirty --> Dirty : more Set* calls
    Dirty --> Recording : Draw* records state delta
    Clean --> Recording : Draw* with unchanged state
    Recording --> Recording : append Draw/Clear/SurfaceOp
    Dirty --> Sealed : Present / readback / query ordering
    Recording --> Sealed : chunk full or ordering point
    Sealed --> Submitted : commitChunk()
    Submitted --> Clean : backend accepts chunk\nnew PE chunk begins

    note right of Dirty
        Get* and StateBlock read
        the PE DeviceState, not
        backend execution state.
    end note
```

Required invariants:

- Dirty bits are an optimization only; the `DeviceState` value is authoritative.
- A recorded draw owns a complete effective state after ordered replay of prior
  state-delta records against the server-side shadow. The canonical wire packet may
  carry only deltas; full self-contained snapshots are debug/stress mode.
- Later `Set*` calls only affect later records. If a barrier command occurs while
  state is dirty, the recorder must append an `APPLY_STATE` record before the
  barrier.
- D3D9 state normalization, draw packet construction, shader decode/lowering/MSL
  generation, and resource-retention extraction should be modeled as pure
  data-transform functions wherever possible. Their inputs are explicit value
  structs or packet spans; their outputs are normalized packets, shader IR/MSL,
  derived handles, diagnostics, or errors. They must not observe live COM objects,
  mutate `DeviceState`, or cross the PE/unix boundary as hidden side effects.
- `DrawPrimitiveUP` / `DrawIndexedPrimitiveUP` copy caller memory into chunk-owned
  payload or staging storage before returning.
- Recorded chunks retain opaque backend handles, never COM objects.
- `Present`, synchronous readback, required query FLUSH, explicit flush, chunk
  limits and non-representable lifetime hazards seal the current chunk.
  [Adaptive EVENT and grouped OCCLUSION](queries/spec.md#31-pe-submission-hints-r-core-115g)
  may submit an ordered prefix earlier when prior polls stalled.

### 3.4 Draw and Chunk Payloads

**Canonical draw input** - the effective production data the backend encodes for
a draw run:

```
CanonicalDrawState {
    FlatDrawStateRecord       hot           // PSO, attachments, bindings, hashes
    DrawShaderLayoutContext   shaderLayout  // shader refs, clip variant, vertex layout
    DrawDebugSnapshot         debug         // cold diagnostics only
}

DrawRunDesc {
    CanonicalDrawState state
    DrawParam          draws[]              // no TRIANGLEFAN; decomposed by core
    uint8_t            payloadArena[]       // UP vertex/index data ranges
    DrawUniformPayload uniforms             // constants, matrices, clip planes
}
```

The PE wire format does not need to carry this full structure in every draw
record. The canonical command stream carries a compact state delta plus draw
payload; the unix importer applies those deltas in order to a server-side shadow.
The resulting effective state is exposed to the backend as `FlatDrawStateView`
plus draw parameters before encoding. The queue stores large uniform data in a
draw-uniform payload arena and records `{index, generation, hash}` handles on
draw-run records, so hot PSO/resource decisions do not carry full constant arrays.
The production snapshot cache maintains a per-stage, per-register content index
for the shader constant files. Effective `Set*ShaderConstantF/I/B` ranges mark
only their changed register interval; a snapshot synchronizes those intervals
and hashes the shader-visible prefix. State-block/reset/unknown mutable-state
paths invalidate the index and lazily rebuild it from the authoritative
`DeviceState`. Because the leaves are content-derived, an A→B→A value sequence
recovers the original identity and preserves uniform-payload deduplication.
Generation stamps remain invalidation witnesses, not payload identity. Payload
lookup still validates the exact register counts and bytes before reuse.
No D3D9 COM objects are referenced across the bridge - only opaque backend handles.
`fixture::DrawDesc` is retained for tests/offline transforms only and is not a
production backend input.
SWVP fallback draw helpers override only the temporary vertex-input and shader
bindings via `appendDraw*UPRecordWithFvf`; draws emit compact deltas with inline
or 1-hop UMA constant updates.

Ordinary `DrawIndexedPrimitive` records remain indexed through the default
production path. The backend should issue direct indexed draws using the bound
index buffer or UP index payload; expanding indexed geometry into a transient
non-indexed vertex stream is an opt-in diagnostic path under
`DXMT9_FORCE_EXPAND_INDEXED=1`, not a default draw policy.

Bound draw state also carries all 16 stream-frequency values. Stream 0
`INDEXEDDATA` derives `DrawParam::instanceCount`; each `INSTANCEDATA` stream is
lowered to a `DrawVolatile` divisor consumed with Metal `instance_id`. Fragment
volatile state carries `D3DRS_MULTISAMPLEMASK`, and both programmable and FFP
fragment outputs publish it through `[[sample_mask]]`. These values are draw
semantics, not PSO identity, so compact draw runs may vary them without forcing
a pipeline rebuild.

State and draw packet normalization are pure transforms over value data. A typical
path is:

```mermaid
flowchart LR
    S["DeviceState values\n+ dirty mask"] --> N["normalizeStateDelta()"]
    D["Draw call args"] --> P["normalizeDrawPacket()"]
    N --> R["CommandRecord stream"]
    P --> R
    R --> H["deriveRetainedHandles()"]
```

This keeps API ownership and packet semantics separate: `DeviceImpl` updates the
authoritative state bag, while unit-testable normalizers decide how that state is
represented in compact bridge records.

**`CommandChunk`** — the bridge payload committed to the backend:

```
CommandChunk {
    uint64_t            chunkId
    uint32_t            commandCount
    uint32_t            byteSize
    CommandRecord[]     records          // Draw, Clear, SurfaceOp, Present, Query
    HandleRef[]         retainedHandles  // opaque backend handles referenced by records
}
```

The chunk is a POD command stream. It must not contain COM interface pointers,
Objective-C pointers, C++ lambdas, or process-local references that are invalid
after crossing the Wine PE/unix boundary. `retainedHandles` is derived from the
serialized command records and inline payloads, not maintained as an independent
semantic source of truth.

### 3.5 Frame Pacing Ownership

Frame latency is owned by the swap chain, presenter, and backend command queue. The
device implementation initiates present, but it does not define the wait token.

```mermaid
sequenceDiagram
    participant App
    participant Dev as DeviceImpl
    participant Rec as PE CommandRecorder
    participant CQ as Backend CommandQueue
    participant FT as Finish thread
    participant Pr as Presenter

    App->>Dev: Present()
    Dev->>Rec: emit PresentCommand
    Rec->>CQ: commitChunk()
    CQ->>CQ: allocate frameToken
    opt boundary policy applies
        CQ->>CQ: wait for frameToken - maxLatency\nolder present completion
    end
    CQ-->>Dev: present accepted after boundary policy
    Dev-->>App: Present returns
    CQ->>Pr: encode present for token
    Pr->>Pr: acquire drawable and present
    FT->>CQ: signal frameToken after command buffer completion
```

When the boundary policy applies, the wait is based on present-bearing command
completion, not on whether the encode thread has merely dequeued or started a
chunk. This keeps pacing attached to the queue/presenter timeline and prevents the
front-end device object from becoming the owner of frame scheduling.

---

## 4. Resource Ownership Model

```mermaid
stateDiagram-v2
    [*] --> Live : Create*()
    Live --> Bound : SetTexture / SetStreamSource / SetRenderTarget
    Bound --> Live : resource replaced or unbound
    Live --> Destroying : app calls Release(), refcount → 0
    Bound --> Destroying : device unbound it, then refcount → 0
    Destroying --> [*] : destructor frees backend handle

    note right of Bound
        Device holds its own ref to bound resources.
        App Release() only decrements the app ref.
        Resource survives until device unbinds it.
    end note
```

**Pool semantics:**

| Pool | GPU allocation | CPU accessible | Survives Reset() |
|---|---|---|---|
| DEFAULT | Yes | No (use staging) | No — destroyed on Reset |
| MANAGED | Yes (auto-synced) | Yes (system copy) | Yes |
| SYSTEMMEM | No | Yes | Yes |
| SCRATCH | No | Yes | Yes |

Public COM refcounts are part of the compatibility surface. Backend handle
retention for deferred command chunks is private and must not be visible through
`AddRef()` / `Release()` probes. `Get*` calls that return COM interfaces add a
public reference; state-setting calls follow D3D9's observed rules, including
`SetVertexDeclaration()` not adding a public reference and FVF conversion using
stable cached vertex declarations.

### 4.1 Private Data and Shared Handles

All resource private-data methods use one helper equivalent to Wine's
`d3d9_resource_*_private_data()` path. The helper stores raw blobs and
`IUnknown` values, validates `D3DSPD_IUNKNOWN` size exactly, preserves existing
entries on failed `SetPrivateData()`, AddRefs `IUnknown` values on successful
`GetPrivateData()`, and leaves the caller's `SizeOfData` untouched when a GUID
is not found.

Shared-handle handling is validated at the PE COM boundary before backend
resource creation. Non-Ex devices return `E_NOTIMPL` for non-null
`pSharedHandle`. Ex devices may support Wine-test-observed Windows D3D9
user-memory `D3DPOOL_SYSTEMMEM` texture/surface cases, but unsupported sharing
must fail with the resource-class-specific Windows D3D9 error instead of
silently ignoring the handle.

| Resource path | Non-null `pSharedHandle` behaviour |
|---|---|
| Non-Ex resource creation | Return `E_NOTIMPL`; never create a resource while ignoring the handle. |
| Ex `CreateTexture()` with `D3DPOOL_SYSTEMMEM`, exactly one mip level, and caller memory | Create a user-memory texture; `LockRect()` returns the caller pointer and pitch. |
| Ex `CreateTexture()` with `D3DPOOL_SYSTEMMEM` and zero or multiple mip levels | Return `D3DERR_INVALIDCALL`. |
| Ex `CreateOffscreenPlainSurface()` / `CreateOffscreenPlainSurfaceEx()` with `D3DPOOL_SYSTEMMEM` and caller memory | Create a user-memory surface; `LockRect()` returns the caller pointer and pitch. |
| Ex vertex/index buffers with `D3DPOOL_SYSTEMMEM` and caller memory | Return Windows D3D9-compatible resource-class failure, currently `D3DERR_NOTAVAILABLE`. |
| Ex cube textures, volume textures, `D3DPOOL_SCRATCH`, or unsupported pools with caller memory | Return `D3DERR_INVALIDCALL` unless the Wine behavioural oracle documents a stricter resource-specific code. |
| Ex default-pool create with `*pSharedHandle == NULL` | Create the resource, allocate a 32-bit opaque dxmt9 token, retain the source resource in the unix provider registry, and return the token. |
| Ex default-pool open with a dxmt9 token | Require the same creation method and exact description, then import the retained Metal buffer/texture/surface backing into the destination device's pool under a new local pool handle. |
| Ex default-pool open with an unknown nonzero handle | Preserve Wine-compatible legacy creation behavior for now; this is not cross-process sharing. |
| Ex default-pool cross-process sharing | Not implemented. A real Win32-handle plus IOSurface or `MTLSharedTextureHandle` transport is still required. |

### 4.2 Reset Rebinding

`Reset()` / `ResetEx()` rebuild the default swap-chain attachments and restore
Windows D3D9-visible bindings. Render target slot 0 is rebound to the new back
buffer, render target slots above 0 are unbound, the auto depth-stencil binding
follows the new presentation parameters, active scene recording is cleared, and
viewport and scissor state are reset from the new back-buffer dimensions.

On failed base `Reset()` calls, the device may remain in lost/not-reset state
according to the Wine-test-observed Windows D3D9 failure. Ex reset failures are
surfaced through `ResetEx()` and subsequent `CheckDeviceState()` rather than through
`TestCooperativeLevel()`. Ex old back-buffer objects may survive as standalone
COM objects while public references exist, but they are no longer bound to the
device after a successful reset.

### 4.3 Resource Wrapper Conformance

Resource wrapper behaviour is tested at the D3D9 COM boundary because many
applications depend on exact wrapper semantics rather than only rendered output.
The PE resource layer owns these rules:

- `GetContainer()` / `GetLevelDesc()` must return Wine-test-observed
  `HRESULT`s, AddRef behaviour, and out-pointer state for texture, cube,
  volume, surface, and volume-level wrappers.
- `LockRect()` / `LockBox()` validation must cover invalid rectangles, block
  compressed alignment, nested lock/unlock calls, and caller-memory resources.
- A managed vertex/index-buffer READONLY cache must be generation-qualified and
  hold the complete backing. A request-sized PE copy is not compatible with
  WineD3D's mapped-backing behaviour for legacy applications that use an
  element count as `SizeToLock` and subsequently apply the real byte stride.
- `GetDC()` / `ReleaseDC()` support is format- and pool-sensitive and must
  preserve data visible through subsequent D3D9 locks or copies.
- `SetLOD()` / `GetLOD()`, autogen mipmap filters, and `GenerateMipSubLevels()`
  are part of the observable texture wrapper contract even when the backend
  implements uploads lazily.
- `D3DFMT_UNKNOWN` resource creation failures must return exact public
  `HRESULT`s and must leave out pointers in the Wine behavioural oracle state.

---

## 5. Fixed-Function Pipeline Key

When no vertex or pixel shader is bound the core derives `FFPKeyVS` /
`FFPKeyPS` from `DeviceState` and hands them to the backend as a `ShaderRef`.
The keys are value types with no pointers or handles; two equal keys must
produce byte-identical shader behaviour.

The full bit-packed field list and the FFP MSL emit path live in
`shader/spec.md` §3.1 alongside the rest of the translator's semantic
contract. Requirement IDs: `R-CORE-SHADER-2.1`, `R-CORE-SHADER-2.2`.

---

## 6. Triangle Fan Decomposition

`D3DPT_TRIANGLEFAN` must be decomposed in the core before submission to the backend.
The backend never sees `D3DPT_TRIANGLEFAN`.

This primitive conversion is separate from the ordinary indexed-draw policy above:
indexed triangle-list/triangle-strip draws stay direct indexed draws by default.

For fan `[v0, v1, v2, …, vN]` (primitive count = N−1):
- Non-indexed: copy vertices into a temporary triangle list buffer.
- Indexed: read original indices and write a new index sequence into a temporary
  index buffer.

The temporary buffer is valid until the draw call returns. The backend must copy or
consume it before returning.

---

## 7. Half-Pixel Offset Correction

D3D9 pixel centres are at integer screen coordinates; Metal centres are at
half-integers. The translator owns the fixup for programmable VS, FFP VS,
and `D3DFVF_XYZRHW` pre-transformed inputs. It also owns the
texture-V-axis policy (the translator must not introduce a global
`v = 1.0 - v` rewrite) and the `DXMT9_DEBUG_FLIP_VERTEX_Y` /
`DXMT9_DEBUG_FORCE_PIXEL_V_FLIP` debug-only bisect flags.

Full contract and the constant-slot used to deliver `(1 / vp.Width,
1 / vp.Height)` live in `shader/spec.md` §3.2 (half-pixel offset, NDC
conversion) and §3.3 (V-axis policy). Requirement IDs:
`R-CORE-SHADER-2.3`..`R-CORE-SHADER-2.7`, `R-CORE-SHADER-2.10`.

---

## 8. Alpha Test

`D3DRS_ALPHATESTENABLE` / `D3DRS_ALPHAFUNC` / `D3DRS_ALPHAREF` has no Metal
hardware equivalent. The translator emits a `discard_fragment()` conditional
at the end of the pixel shader, and each `(alphaTestEnable, alphaTestFunc)`
pair produces a separately cached variant.

Implementation detail and cache-key contribution live in
`shader/spec.md` §3.4. Requirement IDs: `R-CORE-SHADER-2.8`, `R-CORE-SHADER-2.9`.

---

## 9. IDirect3DDevice9Ex Extension

`IDirect3D9Ex` and `IDirect3DDevice9Ex` extend the base interfaces without
replacing them. The implementation reuses the existing class hierarchy.

```mermaid
classDiagram
    class IDirect3D9
    class IDirect3D9Ex {
        <<COM interface>>
        +GetAdapterModeCountEx()
        +EnumAdapterModesEx()
        +GetAdapterDisplayModeEx()
        +GetAdapterLUID()
        +CreateDeviceEx()
    }
    class IDirect3DDevice9
    class IDirect3DDevice9Ex {
        <<COM interface>>
        +CheckDeviceState()
        +ResetEx()
        +PresentEx()
        +SetMaximumFrameLatency()
        +GetMaximumFrameLatency()
        +WaitForVBlank()
        +CheckResourceResidency()
        +CreateRenderTargetEx()
        +CreateOffscreenPlainSurfaceEx()
        +CreateDepthStencilSurfaceEx()
        +GetGPUThreadPriority()
        +SetGPUThreadPriority()
        +SetConvolutionMonoKernel()
        +ComposeRects()
        +GetDisplayModeEx()
    }
    IDirect3D9 <|-- IDirect3D9Ex
    IDirect3DDevice9 <|-- IDirect3DDevice9Ex
```

**Class layout:** `Direct3D9ExImpl` inherits `IDirect3D9Ex` (which inherits
`IDirect3D9`) and delegates all base methods to the existing `Factory`
implementation. `Direct3DDevice9ExImpl` inherits `IDirect3DDevice9Ex` and
delegates all base methods to the existing `Direct3DDevice9Impl`. Base-vs-Ex
availability is controlled by the `extended` creation flag rather than by a
separate backend implementation.

The shared implementation is still split logically by `extended` mode. This is
the Windows D3D9-compatible rule validated by Wine D3D9 tests:

```mermaid
flowchart TD
    A["Direct3DCreate9()"] --> B["Factory extended=false"]
    C["Direct3DCreate9Ex()"] --> D["Factory extended=true"]
    B --> E["CreateDevice()\nDevice extended=false"]
    D --> F["CreateDevice()\nDevice extended=true"]
    D --> G["CreateDeviceEx()\nDevice extended=true"]
    E --> H["QI IDirect3DDevice9Ex\nE_NOINTERFACE"]
    F --> I["QI IDirect3DDevice9Ex\nS_OK"]
    G --> I
```

**Ex-only method mappings:**

| Ex method | Implementation |
|---|---|
| `CheckDeviceState()` | `deviceLost_` flag; adds `S_PRESENT_OCCLUDED` for minimised window |
| `ResetEx()` | Validate the mode structure, windowed/fullscreen relation, dimensions and [fullscreen membership](#fullscreen-validation-and-the-bridge) before rebuilding the swap chain. |
| `PresentEx()` | `present()` — dirty-rect and rotation hints ignored |
| `SetMaximumFrameLatency()` | `backend_->setMaxFrameLatency(n)` (new backend method) |
| `GetMaximumFrameLatency()` | Returns `maxFrameLatency_` |
| `WaitForVBlank()` | `CAMetalLayer` drawable wait or `CVDisplayLink` callback |
| `CheckResourceResidency()` | Always `S_OK` — Metal manages residency |
| `GetAdapterLUID()` | Synthesised from `MTLDevice.registryID` |
| `GetAdapterDisplayModeEx()` / `EnumAdapterModesEx()` | Use [Wine display modes](#12-wine-display-modes) for live desktop settings and indexed enumeration respectively. |
| `IDirect3DSwapChain9Ex::GetDisplayModeEx()` | Return the active swap-chain display mode with size validation and the same format normalization as base display-mode methods. |
| `GetGPUThreadPriority()` | Always returns 0 |
| `SetGPUThreadPriority()` | No-op, returns `D3D_OK` |
| `SetConvolutionMonoKernel()` | `E_NOTIMPL` |
| `ComposeRects()` | `E_NOTIMPL` |
| `CreateRenderTargetEx()` | Rejects invalid `Usage`, then follows the same-process shared-backing policy and delegates to `CreateRenderTarget()` |
| `CreateOffscreenPlainSurfaceEx()` | Wine-test-observed Windows D3D9 user-memory/shared-handle policy from section 4.1; if the path is otherwise unsupported, return a validated Windows D3D9-compatible failure and never silently ignore `pSharedHandle` |
| `CreateDepthStencilSurfaceEx()` | Rejects invalid `Usage`, then follows the same-process shared-backing policy and delegates to `CreateDepthStencilSurface()` |

`IDirect3DSwapChain9Ex::GetLastPresentCount()` and `GetPresentStatistics()` may
remain Windows D3D9-compatible stubs that return `D3D_OK` and zero their output
when the pointer is non-null.

---

## 10. Runtime Compatibility Overrides

Frontend compatibility overrides resolved once at cold init through the
[Configuration spec](../configuration/spec.md) (`R-CFG-1.3`) preserve strict
PE/unix ownership:

- **PE factory & device (`d3d9.dll`):** `d3d9.dpiAware` (`R-CORE-1.18`),
  `d3d9.forceAspectRatio` mode filtering (`R-CORE-1.16`), and
  `d3d9.maxAvailableMemory` budget ceiling (`R-CORE-2.9`) run locally on PE
  using the immutable cold snapshot.
- **PE WSI (`d3d9.dll` + unix presenter):** `d3d9.deferSurfaceCreation`
  (`R-CORE-WSI-1.3`) and `d3d9.handleAltTab` (`R-CORE-WSI-5.1`) follow the
  [WSI spec](wsi/spec.md) lifecycle gates.
- **Core adapter & caps (`winemetal_dxmt9.so`):** `d3d9.custom*` /
  `d3d9.hide*Gpu` (`R-CORE-1.17`) and `d3d9.shaderModel` (`R-CAPS-10`) apply at
  cold factory/caps initialization without per-draw bridge traffic.

---

## Formal Verification & Reflection Mapping

| Contract | Lean 4 / TLA+ Model | Reflected Header / Production Owner | Evidence & Exclusions |
|---|---|---|---|
| `F-CORE-1.1`–`1.4` | `Dxmt9Semantics/ResourceCreateSemantics.lean` (8 theorems) | `src/d3d9/wire/generated/d3d9_resource_copy_tables.generated.hpp` → `d3d9_pe_device_com_{cold_helpers.inc.hpp,resources.cpp}` | `dxmt9-verify-lean-semantics`, `dxmt9-semantics-lean-differential-spec` (`RES_*`); Win32 handle transport outside Lean scope |
| `R-VERIF-25` | `Dxmt9Semantics/ResourceCopySemantics.lean` | `src/d3d9/wire/generated/d3d9_resource_copy_tables.generated.hpp` → `d3d9_pe_device_com_resources.cpp`, `dxmt9_direct_metal_ops.mm` | `COPY_POOL`/`UPD_TEX_MIP` differential oracle; concrete Metal blit pixels covered by GPU tests |
| `R-VERIF-29` | `Dxmt9Semantics/StateBlockSemantics.lean` (10 theorems), `PeStateBlock{Transaction,Values}.tla` | `src/d3d9/wire/generated/d3d9_stateblock_tables.generated.hpp` → `d3d9_pe_{state_views,default_state}.hpp` | `SB_*` differential oracle, `dxmt9-pe-stateblock-category-spec`; exact COM AddRef/Release counts covered by fake-COM tests |
| `R-VERIF-30` | `Dxmt9Semantics/FvfTopologySemantics.lean` (8 theorems) | `src/d3d9/wire/generated/d3d9_fvf_topology_tables.generated.hpp` → `d3d9_pe_{device_impl.hpp,process_vertices.cpp,device.cpp}`, `dxmt9_direct_metal_prefetch.mm` | `FVF_*`/`PRIM_VCOUNT` differential oracle, `dxmt9-core-d3d9-process-vertices-spec` |
| `R-VERIF-40` | `Dxmt9Semantics/TransformMatrixSemantics.lean` (8 theorems) | `src/d3d9/wire/generated/d3d9_present_params_tables.generated.hpp` → `d3d9_pe_device.cpp` (`MultiplyTransform`) | `MAT_MULT_XFORM` differential oracle, `dxmt9-core-d3d9-multiply-transform-spec`; float32 rounding outside Lean scope |
| `F-CORE-2.1`–`2.3` | `Dxmt9Semantics/DeviceLifecycleSemantics.lean` (8 theorems), `formal/tla/present/DeviceResetDrain.tla` (+2 negative controls) | `src/d3d9/wire/generated/d3d9_present_params_tables.generated.hpp` → `core.cpp`, `d3d9_pe_device{,_com_cold,_com_resources}.cpp` | `DEV_LIFE` (144 differential queries), `dxmt9-core-device-com-spec`, TLC `DeviceResetDrain` (`58` distinct states + 2 counterexamples); OS focus events outside formal scope. |
| `F-CORE-3.1`–`3.3` *(F9, planned)* | Planned: Lean 4 `ComOwnershipVramSemantics.lean` + TLA+ `ComContainerLifetime.tla` | Target: shared ownership & VRAM accounting helpers → `d3d9_pe_device_com_{cold,resources}.cpp` | Dual external/internal RefCount conservation, implicit backbuffer/container credit conservation, and non-wrapping `GetAvailableTextureMem` saturation. |
| `F-CORE-4.1`–`4.2` *(F11a/F12b, planned)* | Planned: Lean 4 `SwvpRefinementSemantics.lean` & `HresultCodecSemantics.lean` | Target: reflected `Dxmt9Result -> HRESULT` table → `d3d9_pe_process_vertices.cpp`, `d3d9_pe_device*.cpp`, `device_c*.cpp` | SWVP `ProcessVertices` ↔ GPU FFP/VS algebraic refinement and lossless fail-closed `HRESULT` propagation. |
