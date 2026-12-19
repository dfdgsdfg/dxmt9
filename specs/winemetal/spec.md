---
type: "Spec"
title: "winemetal Spec — Wine Metal Surface Bridge"
description: "Ownership, ordering, fallback, and qualification for Wine Metal WSI protocols."
tags: [specs, winemetal, wsi, spec]
---

# winemetal Spec — Wine Metal Surface Bridge

## 1. Ownership

| Owner | Responsibility |
|---|---|
| PE D3D9 WSI control path | Own `HWND`/HDC operations, validate cold WSI parameters, invoke retained `ExtEscape` probe when active, retain opaque Wine surface token only for `extescape-v1`, issue exactly-once release |
| PE/unix bridge | Validate fixed-width cold bootstrap/teardown payloads and marshal opaque scalar tokens or generation-qualified handles; never dereference host pointers |
| unix presenter | Use the protocol-qualified layer, configure drawable properties, invoke Wine's surface-present visibility hook when required (`R-WMB-20`), stop acquisition and quiesce GPU work before release |
| Upstream Wine surface Unix-call provider (`R-WMB-20`, planned primary) | Own the host window, cross-process client surface/swapchain, Metal layer backing, and GDI/present visibility coordination via the future upstream Unix-call interface |
| `winemac.drv` (`ExtEscape`, retired compatibility) | Create and retain the client surface, own the layer, define the superseded MR !11058 escape protocol |
| unix WineHQ adapter (owned-layer) | Own the attached Cocoa view/layer and generation-qualified host association; leave the Wine host window/event loop owned by Wine |
| deployment manifest | Declare the expected Wine protocol and record the exact runtime build |

The control-plane bootstrap is deliberately separate from pointer-free
`CommandChunk` traffic. PE code never calls Objective-C or Metal. Unix code
never calls GDI or owns the Wine client surface (except inside the optional §8
owned-layer adapter). Sections 2–3 describe the retained `ExtEscape`
compatibility path (from retired Wine MR !11058); section 8 defines the distinct
owned-layer lifetime; section 9 defines the planned upstream cross-process
surface Unix-call path (`R-WMB-20`).

## 2. Acquisition Flow (Retained ExtEscape Compatibility)

> **Status note:** Wine MR !11058 (closed unmerged 2026-11-30) and DXMT PR #166
> (closed unmerged 2026-11-26) were superseded by the planned upstream
> cross-process surface Unix-call path (§9, `R-WMB-20`). The flow below
> documents the retained in-tree `ExtEscape` compatibility implementation.

```mermaid
sequenceDiagram
    participant D9 as d3d9.dll (PE)
    participant Mac as winemac.drv
    participant Bridge as winemetal_dxmt9.dll
    participant Provider as winemetal_dxmt9.so
    participant Presenter as unix Presenter

    D9->>Mac: GetDC(HWND)
    D9->>Mac: ExtEscape(QUERYESCSUPPORT, GET_SURFACE)
    Mac-->>D9: supported
    D9->>Mac: ExtEscape(MACDRV_ESCAPE_GET_SURFACE)
    Mac-->>D9: {surface_token, layer_token}
    D9->>Bridge: adopt_wsi_surface(POD tokens)
    Bridge->>Provider: wine_unix_call(adopt, POD tokens)
    Provider->>Presenter: borrow CAMetalLayer token
    Presenter-->>D9: success
    D9->>D9: retain acquisition HDC as PE-only cold state
```

The compatibility header owns the escape values and payload layout. PE passes
an exact two-`uint64_t` output buffer and accepts only a positive escape result
with nonzero surface and layer tokens. `QUERYESCSUPPORT` is mandatory because
Heroic/Gcenx packages can carry new DXMT DLLs beside an older unmodified Wine
runtime.

## 3. Lifetime and Rebind (Retained ExtEscape Compatibility)

The Wine surface token pins the borrowed layer. The PE swap chain keeps the
surface token; the unix presenter keeps only a borrowed layer wrapper.

```mermaid
sequenceDiagram
    participant D9 as d3d9.dll (PE)
    participant Provider as winemetal_dxmt9.so
    participant Queue as CommandQueue
    participant Mac as winemac.drv

    D9->>Provider: stop/rebind or destroy
    Provider->>Queue: stop drawable acquisition
    Provider->>Queue: drain/fence layer users
    Queue-->>Provider: quiescent
    Provider-->>D9: old layer no longer referenced
    D9->>Mac: ExtEscape(MACDRV_ESCAPE_RELEASE_SURFACE, token)
    D9->>Mac: ReleaseDC(HWND, acquisition HDC)
    D9->>D9: clear token regardless of release result
```

For reset/rebind, PE acquires the candidate first. Unix adopts it atomically;
only a successful adoption permits release of the old token. This keeps reset
rollback possible and prevents a temporary null layer from escaping to present.

The retained HDC is a move-only PE capability separate from the portable token
state. Moving a device or swap-chain binding transfers both together; neither
the HDC nor its capability appears in `D9CWsiSurfaceBinding` or recorded replay.
A partial state that still owns the HDC balances `ReleaseDC` once even when no
surface token remains. A live token without the HDC remains an explicit
unfulfilled obligation and is not cleared.

### 3.1 Queue and registry lock order

The WSI gate follows one lock order. Candidate/final quiescence acquires the
queue mutex before the WSI mutex; Present admission holds only the WSI mutex,
increments its active-user count, then releases it before any queue or registry
operation. Quiescence releases the queue mutex while waiting for active WSI
users, reacquires it for the completion fence, and touches the presenter
registry only after that fence while the gate remains armed. The completion
thread uses the queue lifecycle mutex path and never acquires the WSI or
registry mutex. Final teardown arms the gate before waiting on an active arena;
if the queue is terminal, it joins encode/finish/completion workers before
registry invalidation and Presenter destruction. `endWsiQuiescence()` clears
the gate and notifies both blocked Presents and arena-admission waiters.

## 4. Legacy Fallback

If the escape query is unsupported, the unix provider may try the legacy
`macdrv_functions` path only when the active Wine manifest pins the exact build
as `legacy-macdrv-symbols:<runtime-id>`. Direct `dlsym` is not a generic
fallback for Wine 11.x: `RTLD_LOCAL`, private struct churn, and the absence of a
persistent client view are independent blockers.

The legacy flow remains for exact Wine manifest entries already qualified as
`legacy-macdrv-symbols:<runtime-id>`. Wine distribution names identify evidence
fixtures; they do not name or define the fallback. The old visibility patch is
archival compatibility material, not the forward deployment strategy.

## 5. Failure Behavior

| Failure | Result |
|---|---|
| `GetDC` fails | creation/rebind fails; no escape is issued |
| Escape unsupported and no exact-qualified fallback | `D3DERR_NOTAVAILABLE` |
| Malformed or zero-token response | protocol error; release any valid returned surface defensively, then fail |
| Unix adoption fails | release candidate surface; preserve old binding where reset rules allow |
| Release fails | log once, clear PE token, never retry or double-release |

A windowed device that requested presentation must not succeed with an
unattached layer. Offscreen-only operation, if added later, requires an explicit
D3D9-facing contract rather than an implicit black-window fallback.

## 6. Compatibility and Rollout

The rollout has three independently versioned parts:

1. The selected Wine/deploy lane must provide the required unixlib-loader
   capability from `R-DEPLOY-3.11`.
2. Wine must ship the accepted cross-process surface Unix-call interface
   (`R-WMB-20`, forward primary), or be an exact runtime qualified for the
   retired `ExtEscape` compatibility probe, the legacy symbol fallback, or the
   WineHQ owned-layer path.
3. dxmt9 must ship the matching PE client and unix adoption path.

All applicable parts must be present. Loading the unix provider on stock Wine
does not qualify WSI, and finding a legacy macdrv symbol does not qualify an
app-local loader. Downstream Wine builds may carry the Wine change before
upstream release, but the manifest must identify the exact source revision and
patch.

## 7. Verification Mapping

| Evidence | Contract |
|---|---|
| `dxmt9-wsi-surface-protocol-spec` | payload width, fixed-`cbOutput` response validation, fail-closed selection, callback-counted 6791/DC discharge, partial-state DC balance, missing-capability preservation, exact legacy identity |
| `dxmt9-cpu-ready-arena-lease-spec` + `WsiPresenterReplacement.tla` | candidate registry failure preservation, gate wait/notify conservation, terminal stop wake, active-arena finalization, attempted/accepted/completed ordinal conservation/liveness, and fence-before-release safety |
| `dxmt9-run-experiment-wsi-acquisition` + `dxmt9-wine-resolve` | identity-qualified legacy resolution plus mocked-`Popen` proof that CLI/catalogue/environment unsupported or unknown selection is gated before spawn |
| Upstream surface Unix-call integration (planned, §9 / `R-WMB-20`) | runtime discovery, x64/WoW64 create/present/resize/reset/destroy, cross-process child windows, GDI-flush visibility coexistence, stock-Wine negative, DXMT coexistence |
| PE x64 and WoW64 WSI smoke | legacy/compatibility WSI scalar widths and present smoke |
| Reset/additional-swap-chain integration | ordering and per-`HWND` ownership |
| Negative stock-Wine run | clean unsupported failure, no black-window success |
| Loader-pass / WSI-fail composition run | successful provider handshake remains distinct from `layer_acquisition=unavailable` |
| DXMT coexistence smoke | distinct module identities and independent D3D9/D3D11 initialization |

Runtime evidence must record the Wine root hash, selected surface protocol,
dxmt9 bridge ABI hash, and loaded paths for `d3d9.dll`, `winemetal_dxmt9.dll`,
and `winemetal_dxmt9.so`.

The implementation surfaces are `d3d9_pe_wsi.cpp` for HDC/escape ownership,
`dxmt9c_swapchain_{adopt,teardown}_wsi_surface` for the cold POD bridge, and
`SwapChain::{adopt,teardown}WsiSurface` for candidate-first replacement and
unix quiescence acknowledgement.

## 8. Unpatched WineHQ Owned-Layer Adapter

R-WMB-19 adds `winehq-owned-layer:<runtime-id>` as an exact-qualified fallback
after unsupported `wine-surface-unixcall-v1` and `ExtEscape` probes. This is a
dxmt9 adapter identifier, not a new upstream Wine ABI. Selection chooses the
one fallback declared by the resolved manifest, never a scan of arbitrary
Cocoa windows or a cascade after malformed protocol success. Upstream
`wine-surface-unixcall-v1` (once implemented) and retained `ExtEscape` stay
preferred, and qualified legacy behavior stays required. Implementation and
qualification status live in [gap.md](gap.md).

The [WineMetalGL investigation](../../docs/research/winemetalgl.md) demonstrates
why owning an attached view can be useful, but supplies neither a stable HWND
mapping contract nor dxmt9 qualification. The adapter must establish a unique
HWND-generation-to-host association through an audited runtime-specific
mechanism. No title/geometry-only match or assumed private struct offset may
serve as identity. If such an association cannot be established on a build, that
build remains unsupported; the spec does not assume a public Wine API exists.

### Ownership and ordered attachment

PE validates the window and collects Win32 client geometry/identity; a versioned
cold POD request carries these values to the provider. A provider registry owns
the association, Cocoa view/layer, callback generation, and presenter binding.
PE receives an opaque handle, never an Objective-C pointer or invented Wine
surface token. No per-draw window query is introduced.

The lifecycle uses a reservation and generation check around main-thread work:

1. Reserve a candidate generation under the lifecycle gate and retain all
   callback inputs, then release lifecycle/queue/registry locks.
2. On the Cocoa main thread, verify the host association and prepare the owned
   view/layer and client-region placement without changing Wine event ownership.
3. Reacquire the lifecycle gate and validate the reservation. Publish only if
   the HWND and swap-chain generations still match; otherwise discard the
   candidate on the main thread. Any existing binding remains authoritative
   until adoption succeeds.
4. For replacement/destruction, stop new users and fence admitted presenter/GPU
   users before detaching and releasing the old owned view/layer on the main
   thread. Retire queued callbacks through their retained generation claims.
   Shared physical views retain logical claims until the final swap-chain
   claimant retires; teardown of one binding cannot detach another's view.

No synchronous main-thread dispatch occurs while holding a queue, registry, or
swap-chain lifecycle lock. Completion callbacks cannot wait for a lock held by
their caller. Identity loss invalidates future admission and follows the
existing D3D9 device-status/rebind behavior; it never retargets a reused HWND.
If teardown cannot prove quiescence, retain the binding and diagnose the fault.
Unlike borrowed ExtEscape state, owned-layer retirement issues no 6791 escape.

Geometry updates carry explicit coordinate space and backing scale, preserve
parent/child clipping and stacking, and keep hit testing and focus with Wine.
Minimized/occluded windows use the existing presenter policy. Unsupported window
classes or ambiguous mapping fail acquisition; they do not get an unrelated
overlay or a no-window success.

### Required evidence

| Evidence | Contracts and acceptance |
|---|---|
| Native protocol/selector extensions (planned) | R-WMB-19.1/19.2: exact identity, unsupported-query-only fallback, malformed-success terminal failure, stale/ambiguous HWND rejection |
| Callback/lifetime native seams and bounded refinement (planned) | R-WMB-19.3/19.5: main-thread lock ordering, reset/destroy races, stale callbacks, rollback, exactly-once detach after GPU retirement; extend existing presenter models with owned-layer transitions |
| x64/WoW64 Wine PE integration (planned) | R-WMB-19.4/19.6: client placement, child clipping, multiple windows, DPI/monitor move, input/focus, minimize/restore, in-flight reset/destruction and HWND reuse |
| Compatibility composition and regression (planned) | independent loader pass, unknown-runtime/ambiguous-window negatives, legacy and ExtEscape lanes, separate DXMT D3D11 initialization |

These additions are evidence requirements, not claims that the existing section
7 tests already cover owned-layer behavior. Record exact runtime/adapter/OS/GPU
provenance and observed acquisition; no general WineHQ support is inferred from
a single passing build.

## 9. Upstream Wine Cross-Process Surface Unix-Call Path

`R-WMB-20` specifies the planned primary upstream WSI path using provisional
protocol identifier `wine-surface-unixcall-v1`.

### Rationale for superseding ExtEscape

Upstream Wine MR !11058 (closed unmerged 2026-11-30) and DXMT PR #166 (closed
unmerged 2026-11-26) were retired because borrowing a `CAMetalLayer` via GDI
`ExtEscape` proved incompatible with two upstream Wine constraints:

1. **Present-visibility coordination:** Newer `winemac.drv` swaps/flushes hide a
   client view after `macdrv_surface_flush()` unless `macdrv_client_surface_present()`
   is invoked through Wine's client-surface lifecycle.
2. **Cross-process child windows:** Direct borrowed-layer `ExtEscape` does not
   solve cross-process child-window Metal presentation.

Instead, upstream Wine's planned direction (noted by `marzent` on 2026-11-26,
following precursor `winemac` merges `!12857` on 2026-12-02 and `!12881` on
2026-12-04) is to land Wine's cross-process GL/Vulkan surface abstraction and
export the underlying surface/swapchain mechanism as a Unix-call interface
modeled on the hook used by `winevulkan`.

### Target unix-side architecture and invariants

Unlike PE-driven `ExtEscape`, cold surface acquisition, present visibility
notification, resize/rebind, and surface release run between the dxmt9 unix
provider (`winemetal_dxmt9.so`) and Wine's exported surface Unix-call interface:

- **ABI isolation:** `winemetal_dxmt9.so` probes the upstream interface at
  runtime without `dlsym("_macdrv_functions")`, `RTLD_GLOBAL`, or hardcoded
  `macdrv_win_data` offsets. Numeric slot IDs and payload layouts remain
  unfrozen until upstream Wine stabilizes the ABI.
- **Pointer and hot-path boundaries:** PE `d3d9.dll` passes only validated
  `HWND`/swapchain parameters and holds opaque backend handles; Objective-C,
  Metal, and Wine Unix surface objects remain strictly unix-side and never
  enter `CommandChunk`.
- **Lifecycle and quiescence:** Candidate acquisition, reset/rebind rollback,
  admission gating, and GPU-quiescence fencing follow the exact same
  `WsiPresenterReplacement` / `R-CORE-WSI-1.2` serialization as §3.1, releasing
  the Wine surface exactly once after all admitted presenter and GPU users
  retire.

### Planned evidence

| Evidence | Contracts and acceptance |
|---|---|
| Native contract seams (planned) | `R-WMB-20.1`/`R-WMB-20.2`/`R-WMB-20.4`: runtime discovery, fail-closed post-handshake failure, candidate rollback, exactly-once release after quiescence |
| x64 and WoW64 Wine PE integration (planned) | `R-WMB-20.6`: create/present/resize/reset/destroy on accepted upstream Wine, cross-process child windows, and `macdrv_surface_flush()` visibility coexistence |
| Negative and coexistence gates (planned) | `R-WMB-20.5`/`R-WMB-20.6`: stock-Wine fail-closed `D3DERR_NOTAVAILABLE` without black window, orthogonal loader capability logging, and separate D3D9/D3D11 initialization alongside upstream DXMT |

---

## Formal Verification Mapping

| Contract | Model / Check | Scope & Exclusions |
|---|---|---|
| `R-VERIF-3.5` | `formal/tla/resources/WireObjectRegistry.tla` (`scripts/check/verify_tla.sh`), `Dxmt9Lifetime` (`generation_lookup_aba_safe`) | Cross-side `(slot, generation)` ABA-free handle validation and retirement-at-saturation; Win32/Mach-O loader symbols and AppKit view parenting remain covered by native/Wine WSI suites. |
| `F-WSI-1.1`–`1.3` *(F6, implemented)* | Lean 4 `WsiLifecycleSemantics.lean` (8 core-only theorems) + TLA+ `WsiSurfaceQuiescentRelease.tla` (9 distinct states + 2 negative controls) | Deterministic WSI adapter selection priority, fail-closed rollback, and quiescent exactly-once surface/layer release across Reset/teardown; bound in `d3d9_present_params_tables.generated.hpp` and `SwapChain::adoptWsiSurface`. |
