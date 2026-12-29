# Configuration

User-facing runtime configuration options for `dxmt9` (Direct3D 9 and 32-bit
Direct3D 8.1 via `d3d8.dll`, which delegates to in-process `d3d9.dll` and
shares all `dxmt9.conf`, `DXMT9_CONFIG`, `[Game.exe]`, `[profile:<id>]`, and
`DXMT9_*` settings).

`DXMT9_*` is the canonical user-facing environment variable prefix. Values are
read once at process startup — changing them after `dxmt9` has loaded has no
effect. For boolean flags, an empty string (`""`) or `"0"` means off, and any
other non-empty value means on unless noted otherwise.

## Configuration File (`dxmt9.conf`) & Inline Overrides

All `d3d9.*` and `dxmt9.*` keys below can be placed in an INI-style
`dxmt9.conf` file next to the game executable (or pointed to by
`DXMT9_CONFIG_FILE=/path/to/dxmt9.conf`), or passed inline via `DXMT9_CONFIG`:

```ini
# Global options
d3d9.maxFrameRate = 60
dxmt9.hudDetail = full

# Per-executable overrides (case-insensitive)
[Game.exe]
d3d9.presentInterval = 0
d3d9.maxAvailableMemory = 1024
```

Precedence from highest to lowest:
1. Individual `DXMT9_*` environment variable
2. `DXMT9_CONFIG="key=value; ..."`
3. `DXMT9_CONFIG_FILE` or app-local `dxmt9.conf` (`[Game.exe]` section, then `[profile:<id>]` section, then global)
4. Built-in per-application profile
5. Hardcoded defaults

## Quick Start

```sh
# Unlock VSync, cap at 60 FPS, and show Metal Performance HUD + dxmt9 labels
DXMT9_CONFIG="d3d9.presentInterval=0; d3d9.maxFrameRate=60" MTL_HUD_ENABLED=1 wine Game.exe

# Write Info-level logs into a directory (creates <exe>_dxmt9.log)
DXMT9_LOG_LEVEL=Info DXMT9_LOG_PATH=/tmp/dxmt9-logs wine Game.exe

# Clear compiled shader archives cleanly for this launch
DXMT9_CLEAR_SHADER_CACHE=1 wine Game.exe
```

## Presentation & Frame Pacing

### Presentation Modes

`dxmt9` exposes four presentation modes combining D3D9 VSync semantics with a
decoupled latest-frame presenter for uncapped workloads:

| Mode | Config / Trigger | Metal HUD `Present` | Game / Render FPS | Display Cadence & Tearing | Latency & Power | Best For |
|---|---|---|---|---|---|---|
| **Fast Sync (`Async+DSync`, default for VSync OFF)** | `SyncInterval = 0` (or `d3d9.presentInterval = 0` / `DXMT9_DISABLE_VSYNC=1`), `dxmt9.asyncPresent = True`, `dxmt9.asyncPresentDisplaySync = True`, uncapped, no capture/mirror | `Async+DSync <Hz>Hz` | Unlocked (`Actual FPS` runs freely) | Tear-free, flat display-refresh cadence (60 / 120 ProMotion / 144+ Hz) | Low latency (queue depth 1 via `presentedTime` deadline); GPU power matches VSync OFF | Default low-latency gaming and benchmarks |
| **Async (`Async Unsynced`)** | Same as Fast Sync, with `dxmt9.asyncPresentDisplaySync = False` (`DXMT9_ASYNC_PRESENT_DISPLAY_SYNC=0`) | `Async Unsynced` | Unlocked | Unsynced blits; scanout beat jitter and blit-queue contention | Minimal software wait; slightly lower FPS on GPU-bound scenes due to contention; VSync OFF power | Opt-out diagnostics comparing against Fast Sync |
| **Sync (`Immediate`, opt-out / fallback)** | `SyncInterval = 0` with `dxmt9.asyncPresent = False` (`DXMT9_ASYNC_PRESENT=0`), or any frame cap / clock / capture / mirror / headless override | `Sync` (or `Cap <N>`, `Clock <Hz>Hz`) | Unlocked (or capped) | Direct drawable acquire; subject to WindowServer 3-drawable pool stalls | Effective latency `1` (`R-BACK-6.10`), but stalls 15–31 ms on macOS `Composited` pool | GPU capture, frame-cap/clock pacing, opt-out baseline |
| **VSync (`FIFO`)** | `SyncInterval >= 1` (`d3d9.presentInterval = 1..4` or app-requested VSync) | `VSync Paced` (or `VSync`, `Clock <Hz>Hz`) | Locked to `refreshHz / interval` | Tear-free smooth display cadence | Higher queued latency (2–3 drawables, ~16.7–50 ms); lowest GPU power and thermals | Battery/thermal savings, physics-locked 60 FPS titles |

Timing, phase scheduling, and frame limiting are **independent layers** on top
of the delivery mode:

- **`AsyncPresentDeadlineController` (automatic on Fast Sync):** Tracks
  `CAMetalDrawable.presentedTime` to wake just before VSync (`V_next - leadNs`)
  and late-latch the freshest completed frame, keeping Core Animation queue
  depth at `1` with zero added sleep when rendering below refresh rate.
- **`dxmt9.lowLatencyPacer` (opt-in on synchronous paths):** `vsync_jit`
  shifts residual VSync blocking wait before drawable acquire; `ema` paces CPU
  ahead of GPU execution.
- **`d3d9.maxFrameRate` / `dxmt9.presentClockHz` (synchronous override):**
  Enforcing a frame cap or ProMotion `presentAtTime:` clock disables the async
  ring and uses the synchronous presenter (`metal`, `cpu`, or `clock` pacing).

See [Presentation Modes & Pacing Spec](../specs/backend/present/spec.md) for
mode resolution rules, the 4-layer architecture, and formal verification
mapping.

| Key / Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `d3d9.presentInterval` / `DXMT9_DISABLE_VSYNC` | `-1` (app), `0` (off), `1..4` (vsync) | `-1` | Overrides presentation VSync interval. `DXMT9_DISABLE_VSYNC=1` forces `0` (VSync OFF). |
| `d3d9.maxFrameRate` / `dxmt9.preferredMaxFrameRate` | integer FPS (`0` = off) | `0` | Caps frame rate for physics-locked games or battery/thermal savings. |
| `dxmt9.frameLimiterMode` | `auto` / `metal` / `cpu` / `clock` | `auto` | `auto` uses CoreAnimation pacing when the target cleanly divides the display refresh rate, ProMotion clock pacing (`presentAtTime:`) for non-divisor caps on ProMotion displays, and monotonic CPU pacing otherwise. `clock` forces ProMotion clock pacing. |
| `dxmt9.presentClockHz` / `DXMT9_PRESENT_CLOCK_HZ` | float Hz (`0` = off, `24..480`) | `0` | Overrides the target ProMotion `presentAtTime:` clock rate when vsync is not `IMMEDIATE`. |
| `dxmt9.hdr` / `DXMT9_HDR` | `True` / `False` (`0` / `1`) | `False` | Enables EDR/HDR output (`RGBA16Float`, `kCGColorSpaceExtendedLinearSRGB`, `CAEDRMetadata`) on EDR-capable displays; falls back to SDR otherwise. |
| `dxmt9.hdrPaperWhiteNits` / `DXMT9_HDR_PAPER_WHITE_NITS` | float nits (`80..1000`) | `200` | SDR paper-white luminance target used for EDR optical output scaling. |
| `dxmt9.hdrMaxNits` / `DXMT9_HDR_MAX_NITS` | float nits (`203..10000`) | `1000` | Peak luminance reported in HDR10 `CAEDRMetadata`. |
| `dxmt9.asyncPresent` / `DXMT9_ASYNC_PRESENT` | `True` / `False` (`0` / `1`) | `True` | Default-on HedgehogWSI-style decoupled 5-slot latest-frame presenter for uncapped `ImmediateUnlocked` presents (no frame cap/clock/capture/mirror). Set `False` / `0` to opt out to synchronous drawable acquire. |
| `dxmt9.asyncPresentDisplaySync` / `DXMT9_ASYNC_PRESENT_DISPLAY_SYNC` | `True` / `False` (`0` / `1`) | `True` | Paces only the decoupled async presenter's `CAMetalLayer` to display refresh (`displaySyncEnabled = YES`) for smooth frame intervals while keeping rendering unlocked. Set `False` / `0` for unsynced async presentation. |
| `dxmt9.lowLatencyPacer` / `DXMT9_LOW_LATENCY_PACER` | `off` / `vsync_jit` / `ema` | `off` | Opt-in closed-loop pre-acquire frame pacer (`vsync_jit` shifts residual VSync blocking wait before acquire; `ema` paces CPU ahead of GPU execution). |
| `d3d9.maxFrameLatency` / `DXMT9_MAX_FRAME_LATENCY` | integer (`0` = default, `1..16`) | `0` (`4` engine default; `1` effective for Immediate) | Limits in-flight presented frames. |
| `DXMT9_PRESENT_REFRESH_HZ` | positive number (Hz) | display mode | Overrides detected display refresh rate for pacing calculations. |
| `d3d9.handleAltTab` | `True` / `False` | `False` | Opt-in focus-loss pause/restore for exclusive fullscreen windows (`Cmd+Tab` / `Alt+Tab`). |
| `d3d9.deferSurfaceCreation` | `True` / `False` | `False` | Defers `CAMetalLayer` attachment from `CreateDevice` to the first `Present`. |

## Shader & Pipeline Cache

| Key / Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `DXMT9_CACHE_DIR` | directory path | `$XDG_CACHE_HOME/dxmt9` or `$HOME/Library/Caches/dxmt9` | Directory used to store compiled Metal 4 shader binary archives (`dxmt9-shaders-v*.metallib-archive*`). |
| `DXMT9_PREWARM` | `full` / `lazy` / `disabled` | `full` (release), `lazy` (debug) | Controls startup Metal binary archive loading. |
| `DXMT9_ARCHIVE_MAX_PREWARM_MB` | integer MiB | `512` | Maximum archive size loaded in `full` prewarm mode before falling back to `lazy`. |
| `dxmt9.clearShaderCache` / `DXMT9_CLEAR_SHADER_CACHE` | `True` / `False` (`0` / `1`) | `False` | Clears dxmt9 shader archive files once at startup before prewarm. Do **not** leave `True` permanently in `dxmt9.conf`. |

To clear cached shader archives offline from a release bundle:

```sh
./install.sh --clear-cache
```

## Adapter & Legacy D3D9/D3D8 Compatibility Overrides

By default, `dxmt9` reports an NVIDIA profile (`0x10de` / `0x06c0`) and a
`2048` MiB texture-memory ceiling.

| Key / Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `d3d9.customVendorId` / `DXMT9_ADAPTER_VENDOR_ID` | hex or decimal (`0x1002`, etc.) | `0x10de` | Override reported PCI vendor ID. Non-NVIDIA vendor IDs (e.g. `0x1002`) also expose `DF16`/`DF24`. |
| `d3d9.customDeviceId` / `DXMT9_ADAPTER_DEVICE_ID` | hex or decimal | `0x06c0` | Override reported PCI device ID. |
| `d3d9.customDeviceDesc` / `DXMT9_ADAPTER_NAME` | string | `"NVIDIA GeForce GTX 480"` | Override `D3DADAPTER_IDENTIFIER9::Description`. |
| `d3d9.customDriver` / `DXMT9_ADAPTER_DRIVER` | string | `"nvd3dum.dll"` | Override `D3DADAPTER_IDENTIFIER9::Driver`. |
| `d3d9.hideNvidiaGpu` / `hideAmdGpu` / `hideIntelGpu` | `True` / `False` | `False` | Vendor-hide compatibility presets. |
| `d3d9.maxAvailableMemory` | integer MiB (`64..4095`) | `2048` | Caps `GetAvailableTextureMem()` to prevent 32-bit overflow in older games. |
| `d3d9.shaderModel` | `0..3` | `3` | Caps reported D3D9 shader model in `D3DCAPS9`. |
| `d3d9.forceAspectRatio` | `""` or `"W:H"` (`"16:9"`, `"4:3"`) | `""` | Filters enumerated display modes to the target aspect ratio. |
| `d3d9.dpiAware` | `True` / `False` | `True` | Opts the process into Windows DPI awareness during `Direct3DCreate9`. |
| `d3d9.supportDFFormats` | `True` / `False` | `True` | Advertises ATI `DF16`/`DF24` depth-as-texture formats on non-NVIDIA adapters (`False` avoids broken DF24 paths). |
| `dxmt9.appProfile` / `DXMT9_APP_PROFILE` | `auto` / `none` / `<id>` | `auto` | Selects or disables a built-in per-application compatibility profile (also supports `[profile:<id>]` INI sections). |
| `dxmt9.borderless` (`DXMT9_BORDERLESS`) | `True` / `False` | `True` | Strips titlebar and frame borders from top-level D3D9 device windows (`borderless` macOS presentation). |
| `dxmt9.retinaMode` (`DXMT9_RETINA_MODE` / `DXMT9_WINE_RETINA_MODE`) | `True` / `False` | `False` | Opt-in Wine Mac Driver `RetinaMode=Y` (`False` configures `RetinaMode=N` via prefix bootstrap / `install.sh --wine-prefix` so windows keep 1x macOS point sizing). |

### DXVK-Compatible Workaround Flags

Opt-in and DXVK-aligned compatibility flags (defaults match `runtime_config.hpp`):

| Key / Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `d3d9.floatEmulation` / `DXMT9_FLOAT_EMULATION` | `auto` / `strict` / `false` | `auto` | Shader floating-point emulation (`strict` enforces D3D9 `0 * Inf/NaN = 0` and disables fast-math). |
| `d3d9.supportX4R4G4B4` | `True` / `False` | `True` | Exposes legacy `X4R4G4B4` texture/surface format support. |
| `d3d9.ignoreLockBounds` / `DXMT9_IGNORE_LOCK_BOUNDS` | `True` / `False` | `False` | Expands valid vertex/index `Lock(offset, size)` windows to `[offset, desc.size)`. |
| `d3d9.drawTimeUpload` / `DXMT9_DRAW_TIME_UPLOAD` | `True` / `False` | `False` | Keeps non-dynamic `WRITEONLY` buffers persistently backed and uploads dirty writes before draw/submit. |
| `d3d9.aliasSameSizeDepth` / `DXMT9_ALIAS_SAME_SIZE_DEPTH` | `True` / `False` | `False` | Aliases non-MSAA single-mip same-size depth surfaces and `INTZ` depth textures. |
| `d3d9.queryEventImmediate` / `DXMT9_QUERY_EVENT_IMMEDIATE` | `True` / `False` | `False` | Returns `S_OK` immediately for issued `D3DQUERYTYPE_EVENT` queries. |
| `d3d9.queryFlushImmediate` / `DXMT9_QUERY_FLUSH_IMMEDIATE` | `True` / `False` | `False` | Flushes immediately for issued event queries. |
| `d3d9.maxDisplayResolutions` / `DXMT9_MAX_DISPLAY_RESOLUTIONS` | integer (`0` = off, `1..1024`) | `0` | Caps enumerated display modes per format. |
| `d3d9.modeCountCompatibility` / `DXMT9_MODE_COUNT_COMPATIBILITY` | `True` / `False` | `False` | Caps enumerated display modes to `32` when `d3d9.maxDisplayResolutions` is `0`. |
| `d3d9.lenientClear` / `DXMT9_LENIENT_CLEAR` | `True` / `False` | `False` | Allows up to 8 px viewport alignment slack for fast load-action clears. |
| `d3d9.countLosableResources` / `DXMT9_COUNT_LOSABLE_RESOURCES` | `True` / `False` | `True` | Rejects base D3D9 `Reset()` while user `POOL_DEFAULT` resources remain alive. |
| `d3d9.deviceLossOnFocusLoss` / `DXMT9_DEVICE_LOSS_ON_FOCUS_LOSS` | `True` / `False` | `False` | Transitions base D3D9 `Present()` to `D3DERR_DEVICELOST` on exclusive-fullscreen focus loss. |
| `d3d9.allowDiscard` / `DXMT9_ALLOW_DISCARD` | `True` / `False` | `True` | Honors `D3DLOCK_DISCARD` on buffer locks (`False` strips `DISCARD`). |
| `d3d9.allowDirectBufferMapping` / `DXMT9_ALLOW_DIRECT_BUFFER_MAPPING` | `True` / `False` | `True` | Uses zero-copy UMA direct mapping for `D3DPOOL_MANAGED` buffers (`False` forces staged copy). |
| `d3d9.textureMemory` / `DXMT9_TEXTURE_MEMORY` | integer MiB (`-1` = unset, `0..4095`) | `-1` | Overrides reported texture-memory ceiling when set. |
| `d3d9.extraFrontbuffer` / `DXMT9_EXTRA_FRONTBUFFER` | `True` / `False` | `False` | Requests one extra swapchain backbuffer (clamped to `<= 3`). |
| `d3d9.memoryTrackTest` / `disableA8RT` / `cachedWriteOnlyBuffers` / `forceSamplerTypeSpecConstants` | `True` / `False` | `False` | Additional DXVK profile-compatibility flags (shadowed on Apple Silicon UMA). |

## Logging & Metal HUD

| Key / Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `DXMT9_LOG_LEVEL` | `Error` / `Warn` / `Info` / `Debug` / `Trace` | `Info` | Controls log verbosity. Use `Info` when verifying installation or filing bug reports. |
| `DXMT9_LOG_PATH` | file or directory path | `stderr` | Redirects logs to an explicit `.log`/`.txt` file, or writes `<exe>_dxmt9.log` when given a directory. |
| `MTL_HUD_ENABLED` | `0` / `1` | `0` | Enables macOS Metal Performance HUD. |
| `dxmt9.hud` | `True` / `False` | `True` | Shows custom `dxmt9 Metal4/...` status, live `Present` mode, active `Options` summary, and live `Actual FPS` metrics inside Metal HUD `Custom Metrics` when `MTL_HUD_ENABLED=1` (prefers macOS 26+ `FPMTLMetricsServiceInternal` selectors with legacy label fallback). |
| `dxmt9.hudDetail` | `minimal` / `full` | `minimal` | `minimal` shows backend identity, live `Present` mode, active `Options` summary, and live `Actual FPS` (no perf-counter overhead); `full` adds `Draws / Passes / CB` and `GPU / Present Wait` rows inside Metal HUD. |

## Image Quality & Upscaling

| Key / Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `dxmt9.metalFxSpatial` / `DXMT9_METALFX_SPATIAL` | `True` / `False` | `False` | Enables Metal 4 `MTL4FXSpatialScaler` swapchain upscaling (falls back cleanly to unscaled present when unsupported). |
| `dxmt9.metalFxSpatialFactor` / `DXMT9_METALFX_SPATIAL_FACTOR` | float (`1.0`..`4.0`) | `2.0` | Target spatial upscale factor when `dxmt9.metalFxSpatial` is enabled. |
| `d3d9.samplerAnisotropy` | integer (`-1`, `0..16`) | `-1` | Overrides max anisotropic filtering (`-1` = application default, `0` = force `1`, `1..16` = force level; preserves `POINT`/`PCF`/`Fetch4` samplers). |
| `d3d9.samplerLodBias` | finite float | `0.0` | Adds a global mipmap LOD bias offset (skips `GET4`/`GET1` samplers). |
| `d3d9.clampNegativeLodBias` | `True` / `False` | `False` | Clamps negative effective mipmap LOD bias values to `0.0`. |

See [Troubleshooting](troubleshooting.md) for common runtime issues and
[Building from source](build.md) for Wine installation details.
