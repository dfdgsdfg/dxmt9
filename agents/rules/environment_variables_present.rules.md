# dxmt9 Environment Variables — Present policy

Part of the [`environment_variables.rules.md`](environment_variables.rules.md)
index (present-acquire / boundary / latency tuning). A flag is "set" when its
value is a non-empty string that is not `0`, unless documented otherwise. See
the index for global notes.

## Present policy

Acquire policy and the non-deferred boundary alternatives are Presenter
policy modes. `DeferredPresentCompletion` remains an experimental candidate;
the disabled-boundary and synchronous-flush overrides remain diagnostic rather
than provider promotion targets. The explicit vsync override is a user policy,
not part of this classification.

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_PRESENT_ASYNC_ACQUIRE` | Request drawable on the encode thread async | `0` |
| `DXMT9_PRESENT_PREACQUIRE` | Pre-acquire drawable before encode (opt-in; Sync remains default to avoid Wine CAMetalLayer deadlock) | `0` |
| `DXMT9_PRESENT_ACQUIRE_ON_SUBMIT` | Acquire drawable at submit time | `0` |

The three acquire-policy vars above are mutually exclusive in effect:
the runtime resolves them once at Presenter construction into a single
`AcquirePolicy` value with priority `Async > SyncOnSubmit > PreAcquire
> Sync`. With multiple vars set the highest-priority one wins; the
others are ignored. See `dxmt9::resolveAcquirePolicy` in
`src/dxmt9/present/dxmt9_presenter.hpp` and the matrix spec
`tests/native/backend/present_acquire_policy_spec.cpp`.

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_PRESENT_BOUNDARY_AFTER_ACQUIRE` | Move `notePresentDequeued` to after acquire (selects `BoundaryPolicy::AfterAcquire`) | `0` |
| `DXMT9_PRESENT_BOUNDARY_COMPLETION` | Wait on command-buffer `completedSeqId_` (selects `BoundaryPolicy::Completion`) | `0` |
| `DXMT9_PRESENT_BOUNDARY_DEFERRED` | Experimental frame-latency run-ahead policy. The final Present tail is committed immediately, and the present-completion frame-latency wait is deferred until the next `Present` tail is about to be submitted. | `0` |
| `DXMT9_PRESENT_BOUNDARY_PRESENT_COMPLETION` | Wait on `presentCompletedSeqId_` (selects `BoundaryPolicy::PresentCompletion`) — default on; explicit `0` opts out | `1` |
| `DXMT9_PRESENT_REFRESH_HZ` | Override refresh rate (numeric Hz). When unset, derived from the active display mode via `CGDisplayCopyDisplayMode` (falling back to `60` Hz if reported 0). | derived |
| `DXMT9_LAYER_DISPLAY_SYNC` | Experimental CAMetalLayer display-sync candidate. When enabled, Presenter sets `displaySyncEnabled` from the D3D9 PresentationInterval; the stable default keeps it off and enforces per-present minimum duration through `presentDrawableAfterMinimumDuration`. | `0` |
| `DXMT9_DISABLE_VSYNC` | Runtime "vsync off" override. When set non-zero, the presenter forces both `CAMetalLayer.displaySyncEnabled = NO` and the software `minimumPresentDuration = 0` regardless of the D3D9 PresentationInterval the app requested. Resolver: `resolveDisableVsync()` in `src/dxmt9/present/dxmt9_presenter.hpp`. Tested by `dxmt9-present-disable-vsync-spec`. | `0` |
| `DXMT9_DISABLE_PRESENT_BOUNDARY` | Skip the present-boundary wait entirely (selects `BoundaryPolicy::Disabled`) | `0` |
| `DXMT9_CAP_FRAME_LATENCY_TO_BACKBUFFERS` | Limit max frame latency to backbuffer count | `0` |
| `DXMT9_MAX_FRAME_LATENCY` | Override max frame latency (numeric). When unset and an Immediate present carries the engine-default maximum of `4`, the scheduler applies the R-BACK-6.10 effective boundary of `1` without changing the public maximum. Explicit non-default values remain authoritative; synchronized presents retain the normal default. | unset |
| `DXMT9_SYNC_PRESENT_FLUSH` | Flush synchronously after present for present-path triage | `0` |

## Boundary policy resolution

The five `DXMT9_*PRESENT_BOUNDARY*` vars above resolve once at
process init into a single `dxmt9::BoundaryPolicy` value with priority
`Disabled > DeferredPresentCompletion > PresentCompletion > Completion >
AfterAcquire > Default` — `Disabled` short-circuits the whole boundary;
`DeferredPresentCompletion` keeps the present-completion target but moves the
wait to the next `Present`; `PresentCompletion` is the default-on
branch (null / empty env counts as set, only explicit `0` demotes).
`AfterAcquire` is observationally a no-op when a higher-precedence wait branch
is selected (those branches do not consult `presentDequeuedSeqId_`). See
`dxmt9::resolveBoundaryPolicy` in `src/dxmt9/present/dxmt9_presenter.hpp`,
the switch in `CommandQueue::presentBoundary`
(`src/dxmt9/metal/dxmt9_command_queue.mm`), the AfterAcquire site in
`src/dxmt9/metal/dxmt9_direct_metal_draw.mm`, and the matrix spec
`tests/native/backend/present_boundary_policy_spec.cpp`.
