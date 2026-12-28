---
type: "Spec"
title: "D3D8 Layer Spec"
description: "Architecture, COM ownership, translation algorithms, and verification plan for the 32-bit x86 PE d3d8.dll shim."
tags: [specs, d3d8, spec]
---

# D3D8 Layer Spec

## Overview

`d3d8.dll` is a 32-bit x86 PE (`i686-windows` / WoW64) translation shim layered
strictly above dxmt9's in-process `IDirect3D9` / `IDirect3DDevice9` COM
surface. It introduces no new `winemetal` bridge ABI calls, no unixlib code, and
no Metal backend code. Normative contracts live in
[requirements.md](requirements.md), active gaps in [gap.md](gap.md), accepted
decisions in [log.md](log.md), and API reference notes in
[dx8-api.md](../../docs/research/dx8-api.md).

---

## Context & Boundaries

```mermaid
flowchart TD
    subgraph App["32-bit x86 Win32 Application"]
        A["Direct3DCreate8() -> d3d8.dll"]
    end

    subgraph D3D8["d3d8.dll (32-bit PE shim, planned)"]
        F8["D3D8Factory (IDirect3D8)"]
        D8["D3D8Device (IDirect3DDevice8)"]
        SH["D3DVSD parser + D3DSIO_DCL synthesizer"]
        HT["VS / PS / StateBlock handle tables"]
        WR["Identity-cached COM wrappers"]
    end

    subgraph D3D9["d3d9.dll (existing dxmt9 PE frontend)"]
        F9["IDirect3D9"]
        D9["IDirect3DDevice9"]
        R9["IDirect3DResource9 / Surface9 / Volume9 / SwapChain9"]
    end

    subgraph Unix["winemetal_dxmt9.so (existing Metal 4 backend)"]
        M4["DirectWireEncode + SM 1.x AIR/MSL + Tier 1/2 compat"]
    end

    A --> F8
    F8 --> F9
    D8 --> D9
    D8 --> SH
    D8 --> HT
    D8 --> WR
    WR --> R9
    D9 --> M4
```

- **Owned by `d3d8.dll`:** D3D8 PE exports, D3D8 COM vtables and struct
  layouts, `D3DVSD_*` parsing and `D3DSIO_DCL` synthesis, `D3DFVF_RESERVED0`
  handle discrimination, shader/state-block tables, `BaseVertexIndex` and
  D3D8-only render-state shadows, `CopyRects` pool dispatch, flattened adapter
  mode snapshots, and wrapper identity caching.
- **Delegated to `d3d9.dll` / Metal 4:** Command chunk recording, PE/unix ring
  transport, SM 1.x shader lowering (`src/dxmt9/shader/dxmt9_shader_ssa_lower.cpp`),
  Tier 1/Tier 2 legacy compatibility features (tracked in
  [gap_d3d9.md](../d3d9/gap_d3d9.md)), and WSI presentation.
- **Hard boundary:** `d3d8.dll` MUST NOT import `winemetal_dxmt9.dll`, invoke
  `wine_unix_call`, or include macOS/Metal headers.

---

## Constraints & Solution Strategy

- **Single translation boundary:** Every D3D8 hot-path call maps directly to
  existing `IDirect3DDevice9` calls, automatically inheriting dxmt9's PE
  `CommandRecorder` batching and Shared-Ring transport without regressing to
  per-draw bridge calls.
- **Pure-value translation core:** Keep `D3DVSD_*` decoding, `D3DSIO_DCL`
  synthesis, TSS↔Sampler remapping, RS translation, present-parameter
  conversion, descriptor `Size` math, and `D3DCAPS8` clamping in
  `<windows.h>`-free headers so they can be proven in Lean 4 and tested
  natively on macOS without Wine.
- **In-process `d3d9.dll` binding (Option A-1):** `d3d8.dll` dynamically loads
  `d3d9.dll` via `LoadLibraryW(L"d3d9.dll")` + `GetProcAddress("Direct3DCreate9")`
  so a single D3D9 runtime/cache serves both APIs without duplicating PE state
  or adding `winemetal` bridge calls.
- **32-bit x86 PE only:** Direct3D 8 had no official 64-bit Windows ABI, so
  `d3d8.dll` targets `cross/i686-windows.ini` (WoW64) only.

---

## Building Blocks

### COM Object Hierarchy

Windows D3D8 places `IDirect3DSurface8` and `IDirect3DVolume8` directly under
`IUnknown` (not `IDirect3DResource8`), and exposes `IDirect3DSwapChain8` for
additional swap chains:

```mermaid
classDiagram
    IUnknown <|-- IDirect3D8
    IUnknown <|-- IDirect3DDevice8
    IUnknown <|-- IDirect3DSurface8
    IUnknown <|-- IDirect3DVolume8
    IUnknown <|-- IDirect3DSwapChain8
    IUnknown <|-- IDirect3DResource8
    IDirect3DResource8 <|-- IDirect3DBaseTexture8
    IDirect3DResource8 <|-- IDirect3DVertexBuffer8
    IDirect3DResource8 <|-- IDirect3DIndexBuffer8
    IDirect3DBaseTexture8 <|-- IDirect3DTexture8
    IDirect3DBaseTexture8 <|-- IDirect3DCubeTexture8
    IDirect3DBaseTexture8 <|-- IDirect3DVolumeTexture8
```

### Planned Module Layout

```text
src/d3d8/
  d3d8_entry.cpp      DllMain, Direct3DCreate8, Validate{Pixel,Vertex}Shader, DebugSetMute, D3D8GetSWInfo
  d3d8_factory.cpp    D3D8Factory (IDirect3D8), flattened EnumAdapterModes snapshot, D3DCAPS8 clamping
  d3d8_device.cpp     D3D8Device (IDirect3DDevice8), handle/state-block tables, BaseVertexIndex & RS shadows
  d3d8_resources.cpp  Identity-cached wrappers for Surface8, Volume8, SwapChain8, Textures, VB, IB
  d3d8_translate.hpp  Pure-value D3DVSD parser, D3DSIO_DCL synthesizer, TSS/RS/PP/Desc/Caps helpers
  d3d8.def            32-bit x86 PE export table
```

### PE Export Table (`d3d8.def`)

Matches Wine `dlls/d3d8/d3d8.spec` and Windows `d3d8.dll`:

| Export | Behavior |
|---|---|
| `Direct3DCreate8(UINT)` | Masks `0x80000000`, accepts `220` (DX8.1) and `120` (DX8.0), returns `IDirect3D8*` or `NULL`. |
| `ValidatePixelShader(...)` | `D3D_OK` for non-null shader pointer (clears `*ppErrors`); `E_FAIL` on `NULL`. |
| `ValidateVertexShader(...)` | `D3D_OK` for non-null shader pointer (clears `*ppErrors`); `E_FAIL` on `NULL`. |
| `DebugSetMute()` | Loader-safe no-op stub. |
| `D3D8GetSWInfo()` | Loader-safe stub. |

### `D3DVSD_*` Bit Layout and Parser

Matches `d3d8types.h` (`D3DVSD_TOKENTYPE` in bits `[31:29]`):

| Token | Bits `[31:29]` | Bit `28` | Fields | Parser Action |
|---|---|---|---|---|
| `D3DVSD_NOP()` | `0` | `0` | — | Advance 1 `DWORD` |
| `D3DVSD_STREAM(n)` | `1` | `0` | `n = tok & 0xF` | Set `stream = n`, `offset = 0` |
| `D3DVSD_STREAM_TESS()` | `1` | `1` | — | Return `D3DERR_INVALIDCALL` |
| `D3DVSD_REG(reg, type)` | `2` | `0` | `reg = tok & 0x1F`, `type = (tok >> 16) & 0xF` | Validate `reg <= 16`, `type <= 7`, emit `D3DVERTEXELEMENT9`, `offset += kVsdtSize[type]` |
| `D3DVSD_SKIP(count)` | `2` | `1` | `count = (tok >> 16) & 0xF` | `offset += count * 4` |
| `D3DVSD_TOKEN_TESSELLATOR` | `3` | `0`/`1` | — | Return `D3DERR_INVALIDCALL` unless mapped |
| `D3DVSD_CONST(addr, cnt)` | `4` | `0` | `addr = tok & 0x7F`, `cnt = (tok >> 25) & 0xF` | Record `ConstPatch{addr, cnt, payload}`, skip `cnt * 4` payload `DWORD`s |
| `D3DVSD_TOKEN_EXT` | `5` | — | `cnt = (tok >> 24) & 0x1F` | Skip `cnt` trailing payload `DWORD`s |
| Reserved | `6` | — | — | Return `D3DERR_INVALIDCALL` |
| `D3DVSD_END()` | `7` | `1` | `tok == 0xFFFFFFFF` | Emit `D3DDECL_END()` and stop |

`kVsdtSize = {4, 8, 12, 16, 4, 4, 4, 8}` for `FLOAT1`, `FLOAT2`, `FLOAT3`,
`FLOAT4`, `D3DCOLOR`, `UBYTE4`, `SHORT2`, `SHORT4`.

`D3DVSDE_*` register mapping (`vsRegister` → `(D3DDECLUSAGE, UsageIndex)`):
`0→(POSITION,0)`, `1→(BLENDWEIGHT,0)`, `2→(BLENDINDICES,0)`, `3→(NORMAL,0)`,
`4→(PSIZE,0)`, `5→(COLOR,0)`, `6→(COLOR,1)`, `7..14→(TEXCOORD,0..7)`,
`15→(POSITION,1)`, `16→(NORMAL,1)`.

### `vs_1_1` `D3DSIO_DCL` Synthesis

When `CreateVertexShader` receives non-null `pFunction` with version token
`0xFFFE0101` (`vs_1_1`), synthesize one D3D9 `D3DSIO_DCL` token pair per unique
`D3DVSD_REG` binding immediately after the version token in a temporary
`std::vector<DWORD>`:

- Opcode token: `D3DSIO_DCL` (`0x0000001F`).
- Usage token: `0x80000000 | (UsageIndex << 16) | Usage`.
- Register token: `0x900F0000 | vsRegister` (input register `v[vsRegister]`,
  full write mask `.xyzw`).

Preserve the unmodified original `pFunction` bytes inside the handle-table
entry so `GetVertexShaderFunction` returns exact caller bytecode.

### State Translation Tables

- **TSS → Sampler (`R-D3D8-8.1`–`8.2`):** Compile-time switch redirecting
  `13..21` and `25` to `D3DSAMP_*`; all other indices forward to
  `SetTextureStageState` / `GetTextureStageState`.
- **D3D8 Render States (`R-D3D8-8.3`):**
  - `D3DRS_ZBIAS` (`47`): store integer `zbias`, convert to `float` bias for
    `D3DRS_DEPTHBIAS` (note sign/scale convention verified against Wine `d3d8`
    tests).
  - `D3DRS_SOFTWAREVERTEXPROCESSING` (`153`): route to
    `SetSoftwareVertexProcessing` / `GetSoftwareVertexProcessing` and mirror in
    device shadow.
  - `D3DRS_PATCHSEGMENTS` (`164`): route to `SetNPatchMode` / `GetNPatchMode`
    via `std::bit_cast<float>(value)`.
  - `D3DRS_LINEPATTERN` (`10`), `D3DRS_ZVISIBLE` (`30`),
    `D3DRS_EDGEANTIALIAS` (`40`): shadow locally, return `D3D_OK`.
- **Present Parameters (`R-D3D8-2.3`):** Preserve `Flags`, inject
  `MultiSampleQuality = 0`, rename `FullScreen_PresentationInterval` →
  `PresentationInterval`, map `D3DSWAPEFFECT_COPY_VSYNC` (`4`) →
  `D3DSWAPEFFECT_COPY` (`3`) + `D3DPRESENT_INTERVAL_ONE` when fullscreen.
- **Adapter Identifier (`R-D3D8-2.1`):** Copy all fields of
  `D3DADAPTER_IDENTIFIER9` except `DeviceName[32]`; invert WHQL flag
  (`flags9 = (flags8 & D3DENUM_NO_WHQL_LEVEL) ? 0 : D3DENUM_WHQL_LEVEL`).
- **Descriptors (`R-D3D8-7.5`):** Populate `D3DSURFACE_DESC8` /
  `D3DVOLUME_DESC8` with computed `UINT Size` and without `MultiSampleQuality`.
- **Capabilities (`R-D3D8-10.1`):** Copy `D3DCAPS8`-sized fields, set
  `MaxPixelShaderValue = caps9.PixelShader1xMaxValue`, clamp VS `<= 1.1`, PS
  `<= 1.4`, `MaxVertexShaderConst <= 256`, strip `D3DCAPS2_CANAUTOGENMIPMAP`.

### `CopyRects` Four-Path Dispatch (`R-D3D8-7.4`)

| Source Pool | Dest Pool | D3D9 Path |
|---|---|---|
| `SYSTEMMEM` | `DEFAULT` | `UpdateSurface` per rect (or full surface if `cRects == 0`) |
| `DEFAULT` | `DEFAULT` | `StretchRect(..., D3DTEXF_NONE)` per rect |
| `DEFAULT` | `SYSTEMMEM` | `GetRenderTargetData` (via scratch `SYSTEMMEM` surface if partial/offset copy) |
| `SYSTEMMEM` / `MANAGED` | `SYSTEMMEM` / `MANAGED` | CPU `LockRect` row-by-row copy per rect |

### Wrapper Identity Cache (`R-D3D8-11.1`, `F-D3D8-1.6`)

`D3D8Device` owns a flat open-addressed pointer hash table (`D3D8WrapperCache`,
`inner9* -> Wrapper*` with tombstone-preserving probe chains) instead of
attaching `ComPrivateData` entries to inner D3D9 objects. This removes
`ComPrivateData::mutex_` contention and 4-byte heap allocations on every
wrapper lookup/creation.

- **`Create*` paths (`adoptNewWrapper`):** Take direct ownership of the fresh
  inner D3D9 ref returned by `IDirect3DDevice9::Create*` (zero extra
  `AddRef`/`Release`, zero lookup miss). On wrapper or table-insert OOM, the
  adopted ref is released back to `0`.
- **`Get*` paths (`getOrCreateWrapper`):** Look up `inner9*` in
  `D3D8WrapperCache` under `mutex()`, returning the canonical wrapper with
  `addRefLocked()` on hit or inserting a newly created wrapper on miss.

### Opt-In Fused `IDxmt9InternalD3D9Device` Tear-Off (`F-D3D8-1.6`)

When `D3D8Device` runs over dxmt9's in-process `d3d9.dll`, it queries
`kIidDxmt9InternalD3D9Device` once at construction to obtain a heap-allocated
COM tear-off (zero `sizeof(D3D9DeviceImpl)` change, no new DLL exports). The
tear-off merges 1-to-2 D3D8 calls under a single `PeRecorderGuard`:

- `SetFvfAndClearVertexShader(fvf)` ≡ `SetFVF(fvf)` + `SetVertexShader(NULL)`
- `SetVertexDeclAndShader(pVD, pVS)` ≡ `SetVertexDeclaration(pVD)` + `SetVertexShader(pVS)`
- `SetRenderTarget0AndDepthStencil(pRT, setRt, pDS)` ≡ conditional
  `SetRenderTarget(0, pRT)` + `SetDepthStencilSurface(pDS)`

On external `d3d9.dll` implementations where `QueryInterface` returns
`E_NOINTERFACE`, `D3D8Device` transparently falls back to the standard 2-call
`IDirect3DDevice9` path.

---

## Runtime Behavior

### `SetVertexShader` Handle vs. FVF Discrimination

```mermaid
flowchart TD
    SV["SetVertexShader(handle)"]
    IS_HANDLE{"(handle & D3DFVF_RESERVED0) != 0?"}
    FVF["SetFVF(handle) + SetVertexShader(NULL)"]
    LOOKUP{"handle in vsTable?"}
    ERR["return D3DERR_INVALIDCALL"]
    BIND["SetVertexDeclaration(pDecl9) + SetVertexShader(pVS9 or NULL)"]
    CONST["Replay stored D3DVSD_CONST via SetVertexShaderConstantF"]

    SV --> IS_HANDLE
    IS_HANDLE -->|no| FVF
    IS_HANDLE -->|yes| LOOKUP
    LOOKUP -->|no| ERR
    LOOKUP -->|yes| BIND
    BIND --> CONST
```

Vertex shader handles are allocated monotonically as `(slot << 1) | 1`
(guaranteeing bit 0 `== 1` and strictly avoiding `0` and all valid FVFs).

### `SetIndices` / `DrawIndexedPrimitive` and State Block Shadow Flow

```mermaid
sequenceDiagram
    participant App
    participant D8 as D3D8Device
    participant SB as StateBlockShadow
    participant D9 as IDirect3DDevice9

    App->>D8: SetIndices(pIB8, baseVtx)
    D8->>D9: SetIndices(Unwrap(pIB8))
    D8->>D8: m_baseVertexIndex = baseVtx
    alt recording state block
        D8->>SB: recordBaseVertexIndex(baseVtx)
    end
    App->>D8: DrawIndexedPrimitive(type, minV, numV, startI, primCount)
    D8->>D9: DrawIndexedPrimitive(type, m_baseVertexIndex, minV, numV, startI, primCount)
    App->>D8: ApplyStateBlock(token)
    D8->>D9: pSB9->Apply()
    D8->>SB: replay shadow fields (VS/PS/FVF, baseVtx, ZBIAS, SWVP, PATCHSEGMENTS, obsolete RS)
```

### Dense StateBlock Token Table & ST-Borrow / MT-Pin (`F-D3D8-1.5`)

StateBlock handles are allocated monotonically as `token = slot + 1` (never `0`,
injective, inverted via `sbTokenToSlot(token) = token - 1`) and stored in a
dense `std::vector<std::optional<StateBlockEntry>>` matching `vsTable_` and
`psTable_`, avoiding hash-table node allocations on `Create`/`End`/`Apply`/
`Capture`/`Delete`.

- **Single-threaded (`!stateLockRequired_`):** `ApplyStateBlock` and
  `CaptureStateBlock` borrow `entry->sb9` directly under thread confinement
  without `AddRef`/`Release` (zero atomic operations, `.textnv`-eligible).
- **Multithreaded (`stateLockRequired_`):** `ApplyStateBlock` and
  `CaptureStateBlock` MUST pin `sb9->AddRef()` while holding `stateMutex_`,
  drop the lock to invoke `sb9->Apply()` / `sb9->Capture()`, and call
  `sb9->Release()` afterward so concurrent `DeleteStateBlock` cannot free `sb9`
  while in flight.

### `SetRenderTarget` NULL Preservation

When `SetRenderTarget(NULL, pDS)` is called, `D3D8Device` MUST skip
`IDirect3DDevice9::SetRenderTarget(0, ...)` and only call
`IDirect3DDevice9::SetDepthStencilSurface(Unwrap(pDS))`, preserving the
previously bound color render target.

---

## Verification

| Contract | Verification Boundary | Planned Artifact / Oracle | Exclusions |
|---|---|---|---|
| `R-D3D8-4.1`–`4.7`, `R-D3D8-3.11`, `F-D3D8-1.1` | Pure-value `D3DVSD_*` parser and `D3DSIO_DCL` synthesizer | Lean 4 `Dxmt9D3d8.DeclSemantics` + `dxmt9-d3d8-lean-oracle` (future generated header + differential spec) | Driver-side shader link errors |
| `R-D3D8-3.1`–`3.9`, `R-D3D8-5.1`–`5.7`, `F-D3D8-1.2` | `D3DFVF_RESERVED0` discrimination, handle tables, state-block shadow coherence | Lean 4 `Dxmt9D3d8.HandleStateBlockSemantics` + TLA+ `formal/tla/d3d8/D3d8HandleStateBlockProtocol.tla` + `dxmt9-d3d8-lean-oracle` | Concurrent unlocked COM calls |
| `R-D3D8-2.3`, `R-D3D8-8.1`–`8.3`, `R-D3D8-10.1`, `F-D3D8-1.3` | Stateless TSS/RS/PP/Caps/Desc translators | Lean 4 `Dxmt9D3d8.StateTranslateSemantics` + `dxmt9-d3d8-lean-oracle` (future generated header + differential spec) | Metal hardware-queried cap limits |
| `R-D3D8-11.1`, `F-D3D8-1.4` | Wrapper identity cache & COM refcount conservation | Lean 4 `Dxmt9D3d8.WrapperCacheSemantics` + TLA+ `formal/tla/d3d8/D3d8WrapperCacheLifetime.tla` + `dxmt9-d3d8-lean-oracle` | Post-zero caller UAF |
| `R-D3D8-5.1`–`5.7`, `R-D3D8-11.1`–`11.4`, `F-D3D8-1.5` | Dense StateBlock token bijection and ST-borrow vs. MT-pin `sb9` lifetime | Lean 4 `Dxmt9D3d8.HandleStateBlockSemantics` + TLA+ `formal/tla/d3d8/D3d8StateBlockBorrowProtocol.tla` | Unlocked cross-thread calls in ST mode |
| `R-D3D8-3.5`, `R-D3D8-6.1`, `R-D3D8-11.1`, `R-D3D8-11.3`, `F-D3D8-1.6` | Flat `D3D8WrapperCache` + `adoptNewWrapper` refcount adoption and fused `IDxmt9InternalD3D9Device` equivalence | Lean 4 `Dxmt9D3d8.WrapperCacheSemantics` + `Dxmt9D3d8.StateTranslateSemantics` + TLA+ `formal/tla/d3d8/D3d8WrapperCacheLifetime.tla` | External non-dxmt9 `d3d9.dll` fallback |
| `R-D3D8-1.1`–`1.2`, `2.1`–`2.5`, `6.1`–`6.3`, `7.1`–`7.5`, `9.1`–`9.3`, `11.2`–`11.4` | Full 32-bit x86 PE ABI, `CopyRects`, `EnumAdapterModes`, visual readback | `tests/conformance/d3d8/` (Wine `dlls/d3d8/tests/{device,stateblock,visual}.c` behavioral oracle) + `app-d3d8-3dmark2001se` | D3D8-only N-patch tessellation (`Draw*Patch`) |

---

## Trade-offs / Pros & Cons

#### Approach: Delegate `d3d8.dll` to in-process `IDirect3D9` / `IDirect3DDevice9`

- **Pros:** Zero changes to `winemetal` bridge ABI or Metal 4 backend; reuses
  dxmt9's PE recorder batching, SM 1.x AIR/MSL lowering, and Tier 1/Tier 2
  legacy compatibility pack; keeps `d3d8.dll` small and independently testable.
- **Cons:** Adds one thin COM wrapper hop and requires PE-side shadow state for
  D3D8 concepts missing from D3D9 (`BaseVertexIndex`, handle tables,
  `D3DRS_ZBIAS`, obsolete states, `D3DVSD_CONST`).
- **Considered alternatives:** Direct `d3d8.dll` → `winemetal_dxmt9.dll` bridge
  (rejected: duplicates PE state/recorder/resource validation already maintained
  in `src/d3d9/pe/` and breaks single-source SM 1.x / legacy compat semantics).
- **Why this won:** Minimizes ABI surface while inheriting all existing D3D9
  correctness, formal proofs, and Metal 4 performance work.
