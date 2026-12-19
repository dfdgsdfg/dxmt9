---
type: "Spec Requirements"
title: "Window System Integration Requirements"
description: "D3D9 / WSI requirements and compatibility contracts."
tags: [specs, d3d9, wsi, requirements]
---

# Window System Integration Requirements

WSI maps the Win32 `HWND` supplied to D3D9 device and swap-chain creation onto a
Metal presentation surface. The normative behavior is the D3D9-visible
presentation contract; the Cocoa/Metal attachment mechanism is an implementation
detail.

Traceability: R-CORE-2.4-R-CORE-2.8, R-CORE-10.8-R-CORE-10.10,
R-CORE-11.4-R-CORE-11.5.

---

## 1. Swap Chain and Window Binding

`R-CORE-2.4` requires the device to track the active implicit swap chain created
from `D3DPRESENT_PARAMETERS` at `CreateDevice()` time. Additional swap chains
must be supported for windowed multi-window scenarios.

Each swap chain stores the caller-visible `HWND` used for presentation and an
opaque backend presentation handle when a host view/layer can be resolved.
Backend handles must remain opaque across the PE/unix bridge.

**R-CORE-WSI-1.1** A windowed, presenting swap chain must acquire its layer through
the qualified selection in R-WMB-15.1: the planned upstream cross-process
surface Unix-call contract in R-WMB-20, the retained `ExtEscape` compatibility
contract in R-WMB-12.1–12.6, exact-qualified legacy path, or provider-owned
WineHQ adapter in R-WMB-19. If no supported protocol can resolve a presentation
layer for a normal application `HWND`, device or swap-chain creation must fail
cleanly with `D3DERR_NOTAVAILABLE`; it must not create a device whose `Present`
silently becomes a no-window no-op. Explicit headless targets (`NULL` `HWND`,
or `GetDesktopWindow()` when Wine exposes no host client view) bind to
`SurfaceProtocol::Headless` backed by an owned offscreen Metal texture
(`HeadlessPresentOutput`), executing the full Metal 4 present pass and resize
lifecycle rather than a null-Presenter no-op. When Wine does expose a host
client view for `GetDesktopWindow()`, it continues to follow the normal
presenting path first.

**R-CORE-WSI-1.2** A legacy macdrv rebind may return the same non-retained
`WineMetalView` pointer that backs the current Presenter. Unix code must treat
that pointer as one physical host view with logical claims, arm the WSI gate
before acquiring the candidate claim, and call
`macdrv_view_release_metal_view()` only for the final claim. A null
`client_cocoa_view` is an unsupported binding, not a callable macdrv target.
Replacement, restore, typed-output installation, and teardown for one swap
chain are serialized with every direct Presenter use. The swap chain must not
publish a raw owning `Presenter*`; callers may snapshot only the generation-
qualified queue binding or perform a bounded Presenter operation while holding
the same lifecycle lock. A terminal PE finalizer may make only a bounded
number of bridge retries; if unix quiescence cannot be proved it leaks the
retained Wine release capability instead of hanging or releasing it early.

**R-CORE-WSI-1.3** *(Deferred surface creation.)* When
`d3d9.deferSurfaceCreation = True` (default `False`, resolved per `R-CFG-1.2`),
swap-chain initialization must defer WSI / `CAMetalLayer` attachment from
`CreateDevice` / `CreateAdditionalSwapChain` until the first `Present` or
`Reset` on that swap chain, allowing applications that recreate their window or
probe another graphics API before presenting to initialize cleanly while
preserving `R-CORE-WSI-1.1` failure reporting on presentation.

**R-CORE-WSI-1.4** *(Borderless device windows and Wine Retina scaling.)* When
`dxmt9.borderless = True` (default `True`, overridable via `DXMT9_BORDERLESS`,
resolved per `R-CFG-1.2`), `CreateDevice*` and `Reset*` on PE must strip
top-level frame styles (`WS_CAPTION`, `WS_THICKFRAME`, `WS_MINIMIZEBOX`,
`WS_MAXIMIZEBOX`, `WS_SYSMENU`, and modal/edge extended styles) from non-child,
non-desktop device `HWND`s while preserving client dimensions via
`SetWindowPos(..., SWP_FRAMECHANGED)`, hiding macOS titlebar chrome without
modifying `WS_CHILD` windows. Wine prefix bootstrap/install tooling defaults
`HKCU\Software\Wine\Mac Driver\RetinaMode` to `"N"` unless opted into `"Y"` via
`dxmt9.retinaMode` (`DXMT9_RETINA_MODE` / `DXMT9_WINE_RETINA_MODE`).

---

## 2. Presentation Parameters, `HRESULT`, and Resize

`R-CORE-2.6` requires `CreateDevice()`, `CreateDeviceEx()`, `Reset()`, and
`ResetEx()` to validate `D3DPRESENT_PARAMETERS` with Windows D3D9-compatible
rules before creating or rebuilding a swap chain. Invalid parameters fail with
`D3DERR_INVALIDCALL`; allocation or backend failures preserve their original
`HRESULT`.

Successful creation and reset must write normalized presentation parameters back
to the caller-visible structure, including resolved back-buffer dimensions,
normalized back-buffer count, and resolved back-buffer format.

`R-CORE-2.8` requires successful reset to rebuild the implicit swap chain and
restore Windows-compatible device state. Failed base-device reset may enter
lost-device state; Ex reset failures preserve Ex cooperative-level semantics.

Resize caused by reset updates the backend presentation layer and recreates the
back buffer after in-flight GPU work has drained. Windowed host-view resize does
not by itself make the device lost. Fullscreen mode changes may surface
device-lost behavior according to R-CORE-2.5 and R-CORE-2.8.

---

## 3. Present and Device State

`R-CORE-10.10` requires `PresentEx()` to present the full swap-chain back buffer.
`pSourceRect`, `pDestRect`, `pDirtyRegion`, and `dwFlags` are hints and may be
ignored. Base `Present()` follows the same full-buffer presentation behavior.

Presenting to a valid window commits the current command chunk and obtains a
backend drawable/frame token as required by the command queue and frame-latency
contracts. Loss of an already bound layer must follow the reset/rebind or
device-status path. It must return a Windows-compatible failure or device-status
`HRESULT` without dereferencing stale host-window state.

`R-CORE-10.8` requires `CheckDeviceState(hDestinationWindow)` to return `D3D_OK`
while the Ex device is operational, `S_PRESENT_OCCLUDED` when the destination
window is minimized or occluded, and `D3DERR_DEVICELOST` when the device is lost.

Base devices report lost/reset state through `TestCooperativeLevel()` as
specified by R-CORE-2.5.

---

## 4. Lifetime

Presentation-layer lifetime is owned by the swap chain. Reset and destruction
must drain or otherwise fence in-flight command buffers before destroying or
replacing backend presentation handles and back-buffer textures.

The PE side owns D3D9 COM lifetimes and stores only opaque backend handles for
WSI objects. Cocoa objects, Metal objects, and unix-side C++ objects remain
unix-side implementation details.

Bridge payload constraints follow `R-CORE-11.4`. Recorded chunks must contain
POD command records, scalar payloads, and opaque handles only. No Objective-C
object pointer, COM pointer, unix-side C++ object pointer, or executable payload
may enter a recorded chunk or hot-path replay schema.

**R-CORE-WSI-4.1** The dedicated cold WSI bootstrap/rebind call is the sole
exception for Wine-issued presentation tokens. For the retained `ExtEscape`
compatibility path it may transport the fixed-width opaque client-surface and
borrowed-layer values defined by `R-WMB-12.2`, but PE code must never
dereference or retain Objective-C ownership of them. Adoption, quiescence,
replacement, and release must follow `R-WMB-12.3`-`R-WMB-12.6`. The planned
upstream cross-process surface Unix-call path (`R-WMB-20`) keeps all Wine
surface/swapchain handles strictly unix-side and exposes only opaque backend
presenter handles to PE. The owned-layer protocol instead uses
generation-qualified provider handles under R-WMB-19.3/19.5; it must not
transport Cocoa pointers or fabricate Wine surface-release obligations.

---

## 5. Fullscreen and Multi-Monitor

Fullscreen presentation is not required for the initial WSI target. Until
exclusive fullscreen is implemented, valid fullscreen creation may fail cleanly
with `D3DERR_NOTAVAILABLE` after parameter validation.

Adapter and monitor reporting must remain stable for the process lifetime.
Where multiple monitors are exposed, each adapter identifier must include a
stable display identity such as the host `CGDirectDisplayID`.

**R-CORE-WSI-5.1** *(Exclusive fullscreen Alt/Cmd+Tab handling.)* When
`d3d9.handleAltTab = True` (default `False`, resolved per `R-CFG-1.2`), focus
loss or window deactivation on an exclusive-fullscreen D3D9 swap chain under
Wine macdrv must cleanly pause/release fullscreen presentation and gate drawable
acquisition until focus returns, preventing `CAMetalLayer` acquire deadlocks
and restoring presentation cleanly on focus regain (`R-CORE-WSI-1.2`,
`R-BACK-6.13`).

---

## 6. Backbuffer Readback And `framebufferOnly` Layer Mode

The D3D9-visible backbuffer surface returned by
`IDirect3DSwapChain9::GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, …)` and the
`CAMetalLayer` drawable used at present time are distinct Metal objects in
dxmt9. The backbuffer is a dxmt9-owned `MTLTexture` allocated through the
queue's resource pool (see `core_resources.cpp:319`); the drawable is acquired
from the layer's `nextDrawable` only inside the present encoder
(`dxmt9_presenter.cpp`) and is the destination of the present blit, not its
source.

The `DXMT9_LAYER_FRAMEBUFFER_ONLY` environment knob (see
`docs/env/index.md`) toggles
`CAMetalLayer.framebufferOnly` between `false` (default) and `true`. The
property describes the **drawable** backing, not the backbuffer texture.

**R-CORE-WSI-6.1** (Backbuffer Lock/Readback independence from layer mode)
`IDirect3DSurface9::LockRect`, `IDirect3DSurface9::UnlockRect`, and
`IDirect3DDevice9::GetRenderTargetData` invoked on the surface returned by
`IDirect3DSwapChain9::GetBackBuffer` must continue to behave per their normal
D3D9 contracts (Wine-oracle parity for invalid-rect / double-Lock /
Unlock-without-Lock / `D3DERR_INVALIDCALL` HRESULTs and successful pixel data
return on a valid lock) regardless of the value of
`DXMT9_LAYER_FRAMEBUFFER_ONLY`. The knob controls the
`CAMetalLayer.framebufferOnly` drawable property only; the dxmt9 backbuffer
`MTLTexture` is created with full read / blit usage flags through the queue
resource pool and is the source of any D3D9-side readback. The present-time
copy from the backbuffer texture into the drawable is the only operation
affected by the drawable's tile-only mode.

**R-CORE-WSI-6.2** (Configuration scope and no-op classification — D)
This requirement records the **current implementation behavior** as
unspecified at the D3D9-API surface: `DXMT9_LAYER_FRAMEBUFFER_ONLY=1` MUST
NOT silently change any D3D9 `Lock` / `GetRenderTargetData` HRESULT, MUST
NOT zero-fill caller buffers, and MUST NOT emit a per-call warning in any
log level. There is no `framebufferOnly` branch on the D3D9 Lock / readback
code paths (`src/d3d9/pe/d3d9_pe_device_child_surface.cpp:397` for `LockRect`;
`src/d3d9/pe/d3d9_pe_device_com_cold.cpp` `GetRenderTargetData` and `src/d3d9/core/core_surface.cpp:354` for
`GetRenderTargetData`). Whether the present-side optimisation observably
changes any D3D9-visible behavior on a future Metal release is currently
not under test; the contract is "no D3D9-visible side effect today" and any
intentional future divergence must add a corresponding
`R-CORE-WSI-6.x` requirement and a Wine-oracle case before shipping.

**R-CORE-WSI-6.3** (`GetFrontBufferData` synchronous copy)
`IDirect3DDevice9::GetFrontBufferData` must delegate to the selected swap chain,
and the swap-chain method must validate a `D3DPOOL_SYSTEMMEM` destination in
`D3DFMT_A8R8G8B8`. The operation copies the swap chain's most recently rendered
present-source image synchronously through `GetRenderTargetData`; a multisampled
backbuffer is first resolved to a temporary single-sample render target. On
macOS this is a D3D9 swap-chain front-image approximation: it does not capture
WindowServer composition, occluding windows, or the full desktop outside the
swap-chain image.

Note: behavior **classification D (no framebufferOnly branch in the D3D9 API
surface; the toggle is a pure present-side optimisation)** applies. The
historical comment thread in `dxmt9_presenter.cpp:226-235` referring to
"D3D9 Lock() / GetRenderTargetData() on the backbuffer can read it" is
about the drawable's system-memory residency for the WindowServer
compositor path, not about the dxmt9 backbuffer `MTLTexture` read path.

---

## Formal Verification Contracts (`R-VERIF-39`)

Relocated from `specs/verification/semantic-proofs/` per `R-VERIF-41.1` (legacy
IDs preserved unchanged).

Traceability: `specs/verification/lean/Dxmt9Semantics/PresentParamsSemantics.lean`,
`src/d3d9/wire/d3d9_present_params_tables.generated.hpp`,
`src/d3d9/core/core_present.cpp`,
`src/d3d9/pe/d3d9_pe_factory.cpp`,
`src/d3d9/pe/d3d9_pe_device_impl.hpp`,
`src/d3d9/pe/d3d9_pe_device_com_cold_helpers.inc.hpp`,
`specs/verification/tla/PresentFrameLatency.tla`,
`specs/verification/tla/PresentIdAba.tla`,
`specs/verification/tla/PresentCbSplit.tla`,
`specs/verification/tla/WsiPresenterReplacement.tla`.

- **R-VERIF-39.1 (Unified PE/Core `PresentParameters` validation)**:
  PE `CreateDevice`/`CreateDeviceEx`, PE `Reset`/`ResetEx`, and Unix
  `core_present.cpp` MUST share the single Lean-reflected `validatePresentParams`
  policy: `D3DSWAPEFFECT_FLIPEX (5)` allowed only on D3D9Ex (never `4 / OVERLAY`),
  `BackBufferCount <= 3` (D3D9) / `<= 30` (D3D9Ex), `MultiSampleType != None =>
  SwapEffect == Discard`, and `MultiSampleType == None => MultiSampleQuality == 0`
  (`present_swap_effect_flipex_requires_d3d9ex`, `present_backbuffer_count_bounds`,
  `present_multisample_requires_discard`,
  `present_multisample_quality_requires_type`,
  `buggy_core_present_missing_msaa_check_refuted`).
- **R-VERIF-39.2 (Presentation interval whitelist, `ResetEx` mode XOR & back-buffer normalization)**:
  `isValidPresentationInterval` MUST accept only `{DEFAULT, ONE, TWO, THREE,
  FOUR, IMMEDIATE}`, `validateResetExDisplayMode` MUST enforce windowed vs
  fullscreen mode XOR, and `normalizeBackBufferCount` MUST map `0 -> 1`
  (`present_interval_exact_whitelist`, `resetex_mode_windowed_fullscreen_xor`,
  `normalize_backbuffer_count_positive`).
