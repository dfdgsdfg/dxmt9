# dxmt9 Environment Variables — Present policy

Part of the [`index.md`](index.md)
index (present-acquire / boundary / latency tuning). A flag is "set" when its
value is a non-empty string that is not `0`, unless documented otherwise. See
the index for global notes.

## Present policy

Drawable acquire policy (`Sync` vs opt-in `PreAcquire`) and vsync/latency
overrides control presentation behavior on the Metal 4 Present CB. See
[docs/configuration.md](../configuration.md#presentation-modes) for a user-facing
comparison of the four modes (`Fast Sync / Async+DSync`, `Async Unsynced`,
`Sync`, and `VSync`) and
[specs/backend/present/spec.md](../../specs/backend/present/spec.md) for the
normative architecture.

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_PRESENT_PREACQUIRE` | Pre-acquire drawable before encode via background thread (opt-in; `Sync` remains default to avoid Wine `CAMetalLayer` deadlock) | `0` |
| `DXMT9_PRESENT_REFRESH_HZ` | Override refresh rate (numeric Hz). When unset, derived from the active display mode via `CGDisplayCopyDisplayMode` (falling back to `60` Hz if reported 0). | derived |
| `DXMT9_DISABLE_VSYNC` | Runtime "vsync off" override. When set non-zero, the presenter forces both `CAMetalLayer.displaySyncEnabled = NO` and the software `minimumPresentDuration = 0` regardless of the D3D9 PresentationInterval the app requested. Resolver: `resolveDisableVsync()` in `src/dxmt9/present/wsi/dxmt9_presenter.hpp`. Tested by `dxmt9-present-disable-vsync-spec`. | `0` |
| `DXMT9_MAX_FRAME_LATENCY` | Override max frame latency (numeric). When unset and an Immediate present carries the engine-default maximum of `4`, the scheduler applies the R-BACK-6.10 effective boundary of `1` without changing the public maximum. Explicit non-default values remain authoritative; synchronized presents retain the normal default. | unset |
| `DXMT9_PRESENT_CLOCK_HZ` | Override target ProMotion `presentAtTime:` clock rate in Hz (`0` = off, `24..480`). Ignored when VSync is `IMMEDIATE` / `DXMT9_DISABLE_VSYNC=1`. Config key: `dxmt9.presentClockHz`. | `0` |
| `DXMT9_HDR` | Enable HDR/EDR presentation (`RGBA16Float`, `kCGColorSpaceExtendedLinearSRGB`, `CAEDRMetadata`) on EDR-capable displays; falls back to SDR otherwise. Config key: `dxmt9.hdr`. | `0` |
| `DXMT9_HDR_PAPER_WHITE_NITS` | SDR paper-white luminance target in nits (clamped `80..1000`). Config key: `dxmt9.hdrPaperWhiteNits`. | `200` |
| `DXMT9_HDR_MAX_NITS` | Peak HDR10 luminance metadata in nits (clamped `203..10000`). Config key: `dxmt9.hdrMaxNits`. | `1000` |
| `DXMT9_ASYNC_PRESENT` | Default-on decoupled 5-slot latest-frame async presenter for uncapped `ImmediateUnlocked` presents (`R-BACK-6.17`). Set `0` to disable and force synchronous drawable acquire. Config key: `dxmt9.asyncPresent`. | `1` |
| `DXMT9_ASYNC_PRESENT_DISPLAY_SYNC` | Default-on display-refresh pacing (`CAMetalLayer.displaySyncEnabled = YES`) applied strictly to the decoupled async presenter while keeping rendering unlocked (`R-BACK-6.17`). Set `0` to disable. Config key: `dxmt9.asyncPresentDisplaySync`. | `1` |
| `DXMT9_LOW_LATENCY_PACER` | Opt-in closed-loop pre-acquire frame pacer: `off`, `vsync_jit`, or `ema` (`R-BACK-6.18`). Config key: `dxmt9.lowLatencyPacer`. | `off` |
