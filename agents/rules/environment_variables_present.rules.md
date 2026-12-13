# dxmt9 Environment Variables — Present policy

Part of the [`environment_variables.rules.md`](environment_variables.rules.md)
index (present-acquire / boundary / latency tuning). A flag is "set" when its
value is a non-empty string that is not `0`, unless documented otherwise. See
the index for global notes.

## Present policy

Drawable acquire policy (`Sync` vs opt-in `PreAcquire`) and vsync/latency
overrides control presentation behavior on the Metal 4 Present CB.

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_PRESENT_PREACQUIRE` | Pre-acquire drawable before encode via background thread (opt-in; `Sync` remains default to avoid Wine `CAMetalLayer` deadlock) | `0` |
| `DXMT9_PRESENT_REFRESH_HZ` | Override refresh rate (numeric Hz). When unset, derived from the active display mode via `CGDisplayCopyDisplayMode` (falling back to `60` Hz if reported 0). | derived |
| `DXMT9_LAYER_DISPLAY_SYNC` | Experimental `CAMetalLayer` display-sync candidate. When enabled, Presenter sets `displaySyncEnabled` from the D3D9 PresentationInterval; the stable default keeps it off and enforces per-present minimum duration through `presentDrawableAfterMinimumDuration`. | `0` |
| `DXMT9_DISABLE_VSYNC` | Runtime "vsync off" override. When set non-zero, the presenter forces both `CAMetalLayer.displaySyncEnabled = NO` and the software `minimumPresentDuration = 0` regardless of the D3D9 PresentationInterval the app requested. Resolver: `resolveDisableVsync()` in `src/dxmt9/present/dxmt9_presenter.hpp`. Tested by `dxmt9-present-disable-vsync-spec`. | `0` |
| `DXMT9_CAP_FRAME_LATENCY_TO_BACKBUFFERS` | Limit max frame latency to backbuffer count | `0` |
| `DXMT9_MAX_FRAME_LATENCY` | Override max frame latency (numeric). When unset and an Immediate present carries the engine-default maximum of `4`, the scheduler applies the R-BACK-6.10 effective boundary of `1` without changing the public maximum. Explicit non-default values remain authoritative; synchronized presents retain the normal default. | unset |

*(Note: `dxmt9::resolveBoundaryPolicy()` / `BoundaryPolicy` and the pure `resolveAcquirePolicy()` priority helper remain unit-tested protocol helpers in `src/dxmt9/present/dxmt9_present_policy.hpp` / `dxmt9_presenter.hpp`; live runtime present pacing is driven directly by the latency and vsync knobs above.)*
