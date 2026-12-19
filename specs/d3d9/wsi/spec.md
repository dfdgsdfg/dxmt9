---
type: "Spec"
title: "Window System Integration Spec"
description: "D3D9 / WSI spec, ownership, ordering, and evidence mapping."
tags: [specs, d3d9, wsi, spec]
---

# Window System Integration Spec

WSI maps a Win32 window handle (`HWND`) to a protocol-qualified Metal presentation
surface and keeps the D3D9 swap chain synchronized with resize, reset, and
destruction. The Wine surface protocol is owned by
[`specs/winemetal/requirements.md`](../../winemetal/requirements.md); this
document owns the D3D9-facing integration.

## 1. Primary `HWND` to Layer Flow

The planned forward upstream path targets Wine's upcoming **cross-process
GL/Vulkan/Metal surface Unix-call interface** (`R-WMB-20`, provisional token
`wine-surface-unixcall-v1`, modeled on `winevulkan`'s Unix-call hook and
defined in [winemetal spec §9](../../winemetal/spec.md#9-upstream-wine-cross-process-surface-unix-call-path)).
Unlike the retired `ExtEscape` proposal, the upstream Unix-call interface keeps
surface creation, present visibility coordination (`macdrv_client_surface_present()`-equivalent),
cross-process child-window support, and teardown between `winemetal_dxmt9.so`
and Wine's Unix surface provider without frozen ABI slots prior to Wine merge.

For downstream compatibility, dxmt9 retains in-tree the `winemac.drv`
`ExtEscape` client previously proposed by
[Wine MR !11058](https://gitlab.winehq.org/wine/wine/-/merge_requests/11058)
(closed unmerged 2026-11-30) and
[upstream DXMT PR #166](https://github.com/3Shain/dxmt/pull/166) (closed
unmerged 2026-11-26). Its pinned compatibility declaration is:

```c
#define MACDRV_ESCAPE_GET_SURFACE     6790
#define MACDRV_ESCAPE_RELEASE_SURFACE 6791

struct macdrv_escape_surface {
  uint64_t surface;
  uint64_t layer;
};
```

These values are revision-pinned compatibility declarations from the retired
proposal, not an accepted Wine ABI. The canonical declaration must live
in the compatibility header required by `R-WMB-13.1`; this excerpt is
explanatory.

```mermaid
sequenceDiagram
    participant D9 as d3d9.dll (PE)
    participant Mac as winemac.drv
    participant Bridge as winemetal_dxmt9.dll
    participant Provider as winemetal_dxmt9.so
    participant Presenter as CAMetalLayer presenter

    D9->>Mac: GetDC(HWND)
    D9->>Mac: ExtEscape(QUERYESCSUPPORT, GET_SURFACE)
    Mac-->>D9: supported
    D9->>Mac: ExtEscape(GET_SURFACE)
    Mac-->>D9: {surface, layer}
    D9->>Bridge: adopt_wsi_surface(opaque POD values)
    Bridge->>Provider: wine_unix_call(adopt)
    Provider->>Presenter: borrow CAMetalLayer
    Presenter-->>D9: presentation handle or failure
    D9->>D9: retain acquisition HDC as PE-only cold state
```

PE code owns GDI calls and treats both returned values as opaque `uint64_t`
tokens. The cold adoption call is separate from recorded command chunks. Only
the unix provider converts the nonzero `layer` value to a borrowed
`CAMetalLayer` reference.

If runtime discovery (`wine-surface-unixcall-v1` once implemented, then
`QUERYESCSUPPORT`) reports unsupported, dxmt9 selects the exact-qualified
manifest fallback: `legacy-macdrv-symbols:<runtime-id>` or
`winehq-owned-layer:<runtime-id>`. There is no generic direct-symbol or Cocoa
window-search fallback. A malformed supported response, capability mismatch, or
adoption failure is terminal for that attempt. The owned-layer design and
qualification gates are defined by
[winemetal spec §8](../../winemetal/spec.md#8-unpatched-winehq-owned-layer-adapter).

## 2. Swap-Chain Lifecycle

### 2.1 Creation

At `CreateDevice()` or `CreateAdditionalSwapChain()`:

1. Validate and normalize `D3DPRESENT_PARAMETERS`.
2. Select a qualified protocol and acquire its binding for the selected `HWND`.
3. Use the cold PE/unix adoption call for retired `ExtEscape` Wine tokens,
   the cold unix surface acquisition hook for `wine-surface-unixcall-v1`
   (`R-WMB-20`), or the versioned cold owned-layer request for
   generation-qualified provider handles.
4. Configure the bound layer and create the dxmt9-owned back buffer.
5. Store an opaque presenter handle in the swap chain; PE retains Wine
   surface/HDC capabilities only for the retained `ExtEscape` protocol.

Failure to acquire or adopt the layer fails a windowed presenting swap chain
with `D3DERR_NOTAVAILABLE`. It must not return a device that silently presents
to no window. When `d3d9.deferSurfaceCreation = True` (`R-CORE-WSI-1.3`,
configured via [Configuration spec](../../configuration/spec.md)), steps 2–4 are
deferred until the first `Present` or `Reset`.

The desktop HWND follows the same capability rule. If Wine resolves a real
client view/layer, creation and Present use the ordinary windowed path. If the
desktop HWND (or a NULL effective HWND) has no host view, current production
returns `D3DERR_NOTAVAILABLE`; the core-only null-Presenter path is not a
headless D3D9 implementation. The upstream Wine success behavior remains an
explicit compatibility gap until an owned offscreen target is specified.

### 2.2 Reset and Rebind

For ExtEscape, reset acquires and validates the replacement Wine surface token first. The unix
provider serializes the swap-chain WSI lifecycle, arms the admission gate, and
drains or fences old layer users before it asks legacy macdrv for a candidate
host-view claim. Wine may return the current `WineMetalView` without retaining
it; dxmt9 therefore reference-counts logical claims by the physical pointer and
releases the macdrv view only when the final Presenter claim retires. Candidate
failure drops its claim, reopens the gate, and preserves the old registered
Presenter. PE releases the old Wine surface only after successful adoption.
The same swap-chain lock protects the `PresentId` snapshot and the complete
duration of cold Presenter mirror operations; there is no public raw-Presenter
accessor. A snapshot may become stale after the lock is released, but registry
generation validation makes that stale value resolve to no Presenter rather
than extending an unowned pointer lifetime.
The upstream surface Unix-call path (`R-WMB-20`) and the owned-layer path
(`R-WMB-19`) use the same admission, candidate-first rollback, and retirement
gates under the swap-chain lifecycle lock (`R-CORE-WSI-1.2`); neither creates
a PE surface/HDC token.

### 2.3 Destruction

On swap-chain or device destruction:

1. Stop drawable acquisition.
2. Wait out an active replay arena and every already-admitted Presenter user;
   a replay-accepted Present waits behind the gate rather than being dropped.
3. Fence a live queue, or join stopped queue workers, then invalidate the
   presenter registry before destroying the unix presenter binding.
4. For ExtEscape, issue `MACDRV_ESCAPE_RELEASE_SURFACE` exactly once with the retained surface
   token, then clear the PE token even if Wine reports a release failure. A
   persistent unix teardown/bridge failure is retried only to the bounded
   finalizer limit; the PE capability is then intentionally leaked because
   neither early release nor an unbounded destruction hang is safe.

For `wine-surface-unixcall-v1` (`R-WMB-20`) and `ExtEscape`, Wine owns the
client surface and `CAMetalLayer`; `wine-surface-unixcall-v1` releases its
surface unix-side after quiescence without GDI escapes. Qualified legacy views
use their logical-claim release. For `winehq-owned-layer`, the provider
detaches/releases its owned view/layer on the Cocoa main thread after quiescence
and callback retirement, without a Wine release escape or destruction of the
Wine window.

## 3. Presentation and Resize

Windowed mode sets `drawableSize` from the normalized back-buffer dimensions.
`displaySyncEnabled` follows `PresentationInterval`. Host-view resize may update
the drawable size without making a windowed device lost; reset still recreates
the back-buffer texture after old GPU use is quiescent.

The back buffer and drawable are distinct Metal objects. The back buffer is a
dxmt9-owned `MTLTexture`; `nextDrawable` is acquired only during present, and
the back buffer is copied or converted into the drawable. Consequently,
`DXMT9_LAYER_FRAMEBUFFER_ONLY` changes drawable policy but not D3D9 back-buffer
lock or readback behavior.

Fullscreen is outside the initial target and may fail cleanly with
`D3DERR_NOTAVAILABLE`. A future exclusive-fullscreen path requires an explicit
display-mode and surface-rebind contract; when `d3d9.handleAltTab = True`
(`R-CORE-WSI-5.1`), focus loss suspends fullscreen presentation and drawable
acquisition until focus returns.

## 4. PE / Unix Ownership

| Binary | Kind | WSI responsibility |
|---|---|---|
| `d3d9.dll` | PE DLL | D3D9 COM surface, `HWND`/HDC and retained `ExtEscape`, Wine surface-token lifetime (when `extescape-v1`) |
| `winemetal_dxmt9.dll` | PE bridge | Validate and dispatch cold WSI adoption/teardown plus the generated dxmt9 ABI |
| `winemetal_dxmt9.so` | Wine unixlib | Interface with Wine's surface Unix-call provider (`R-WMB-20`), borrow the protocol layer, or own the WineHQ adapter layer; own presenter state, drawable acquisition, present visibility hook, Metal execution |

Recorded draw/state/resource packets remain pointer-free. The two Wine-issued
64-bit values for `extescape-v1` cross only through the dedicated cold WSI
bootstrap/rebind call defined by `R-CORE-WSI-4.1` and never enter
`CommandChunk`. The `wine-surface-unixcall-v1` path (`R-WMB-20`) keeps all
Wine surface/swapchain handles strictly unix-side. The owned-layer cold payload
and provider handles; Objective-C objects remain entirely unix-owned.

The suffix-qualified bridge names are required for upstream DXMT coexistence.
Upstream DXMT may continue to own `winemetal.dll` / `winemetal.so`; dxmt9 must
load only `winemetal_dxmt9.dll` / `winemetal_dxmt9.so` and verify its own ABI
handshake.

## 5. Deployment and Qualification

The runtime layout is:

- `d3d9.dll` in the selected Wine Windows or application-local directory;
- `winemetal_dxmt9.dll` in the matching Wine Windows or application-local
  directory;
- `winemetal_dxmt9.so` in the Wine unixlib or application-local directory.

The filename split does not make an unmodified Wine runtime compatible. The
forward primary WSI path (`R-WMB-20`) requires an upstream Wine revision that
implements the accepted cross-process surface Unix-call interface; downstream
builds carrying the retired `ExtEscape` patch are compatibility-only. An
unpatched WineHQ build requires the separate R-WMB-19 adapter qualification;
current implementation/evidence gaps are in
[winemetal/gap.md](../../winemetal/gap.md). A runtime with neither qualified path
remains unsupported. Exact builds qualified as
`legacy-macdrv-symbols:<runtime-id>` retain the `macdrv_functions` fallback.

## 6. Evidence

Qualification must record:

- the exact Wine root and surface-protocol declaration;
- observed acquisition path (`wine-surface-unixcall-v1`, `extescape-v1`,
  `legacy-macdrv-symbols`, `winehq-owned-layer`, or `unavailable`);
- x64 and WoW64 creation, present, reset, and balanced destruction (plus
  cross-process child windows and GDI-flush visibility coexistence for
  `R-WMB-20`);
- loaded paths and ABI handshake for both suffix-qualified dxmt9 modules;
- a negative unsupported-Wine run that fails without a crash or black window;
- an upstream DXMT coexistence run proving independent D3D9 and D3D11 WSI.

Owned-layer qualification additionally requires R-WMB-19.6's identity,
main-thread lifetime, input, clipping, DPI, and monitor matrix. ExtEscape or
legacy evidence alone does not qualify that adapter.

---

## Formal Verification & Reflection Mapping (`R-VERIF-39`)

| Layer | Models & Artifacts | Coverage & Exclusions |
|---|---|---|
| Unbounded Lean 4 & Reflection | `Dxmt9Semantics/PresentParamsSemantics.lean` (8 theorems) → `src/d3d9/wire/generated/d3d9_present_params_tables.generated.hpp` | Unified PE/Core `PresentParameters`, interval whitelist, `ResetEx` mode XOR (`PP_VALID`/`RESETEX_MODE` differential oracle, `dxmt9-core-d3d9-device-validation-spec`). |
| Bounded TLA+ / TLC | `PresentFrameLatency.tla`, `PresentIdAba.tla`, `PresentCbSplit.tla`, `WsiPresenterReplacement.tla` | Queue-owned present pacing, ABA-safe `PresentId` lookup, Present CB split, and safe presenter replacement. AppKit/Quartz/WindowServer OS callbacks remain outside formal scope. |
| Implemented (`F-WSI-1.1`–`1.3`, F6) | Co-owned with [specs/winemetal/](../../winemetal/requirements.md#211-wsi-adapter-selection--surfacelayer-lifecycle-fsm-f-wsi-1-implemented--f6) | Deterministic adapter selection (`wine-surface-unixcall-v1 > owned-layer > ExtEscape > legacy`) and quiescent exactly-once surface release FSM across `Reset`/rebind/teardown (`WsiLifecycleSemantics.lean` + `WsiSurfaceQuiescentRelease.tla`). |
