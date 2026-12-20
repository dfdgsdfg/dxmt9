# Configuration

User-facing runtime configuration options for `dxmt9`.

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
3. `DXMT9_CONFIG_FILE` or app-local `dxmt9.conf` (`[Game.exe]` section, then global)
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

| Key / Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `d3d9.presentInterval` / `DXMT9_DISABLE_VSYNC` | `-1` (app), `0` (off), `1..4` (vsync) | `-1` | Overrides presentation VSync interval. `DXMT9_DISABLE_VSYNC=1` forces `0` (VSync OFF). |
| `d3d9.maxFrameRate` / `dxmt9.preferredMaxFrameRate` | integer FPS (`0` = off) | `0` | Caps frame rate for physics-locked games or battery/thermal savings. |
| `dxmt9.frameLimiterMode` | `auto` / `metal` / `cpu` / `clock` | `auto` | `auto` uses CoreAnimation pacing when the target cleanly divides the display refresh rate, ProMotion clock pacing (`presentAtTime:`) for non-divisor caps on ProMotion displays, and monotonic CPU pacing otherwise. `clock` forces ProMotion clock pacing. |
| `dxmt9.presentClockHz` / `DXMT9_PRESENT_CLOCK_HZ` | float Hz (`0` = off, `24..480`) | `0` | Overrides the target ProMotion `presentAtTime:` clock rate when vsync is not `IMMEDIATE`. |
| `dxmt9.hdr` / `DXMT9_HDR` | `True` / `False` (`0` / `1`) | `False` | Enables EDR/HDR output (`RGBA16Float`, `kCGColorSpaceExtendedLinearSRGB`, `CAEDRMetadata`) on EDR-capable displays; falls back to SDR otherwise. |
| `dxmt9.hdrPaperWhiteNits` / `DXMT9_HDR_PAPER_WHITE_NITS` | float nits (`80..1000`) | `200` | SDR paper-white luminance target used for EDR optical output scaling. |
| `dxmt9.hdrMaxNits` / `DXMT9_HDR_MAX_NITS` | float nits (`203..10000`) | `1000` | Peak luminance reported in HDR10 `CAEDRMetadata`. |
| `dxmt9.asyncPresent` / `DXMT9_ASYNC_PRESENT` | `True` / `False` (`0` / `1`) | `False` | Opt-in HedgehogWSI-style decoupled 5-slot latest-frame presenter for uncapped `ImmediateUnlocked` presents (no frame cap/clock/capture/mirror). |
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

## Adapter & Legacy D3D9 Compatibility Overrides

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
| `dxmt9.borderless` (`DXMT9_BORDERLESS`) | `True` / `False` | `True` | Strips titlebar and frame borders from top-level D3D9 device windows (`borderless` macOS presentation). |
| `dxmt9.retinaMode` (`DXMT9_RETINA_MODE` / `DXMT9_WINE_RETINA_MODE`) | `True` / `False` | `False` | Opt-in Wine Mac Driver `RetinaMode=Y` (`False` configures `RetinaMode=N` via prefix bootstrap / `install.sh --wine-prefix` so windows keep 1x macOS point sizing). |

## Logging & Metal HUD

| Key / Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `DXMT9_LOG_LEVEL` | `Error` / `Warn` / `Info` / `Debug` / `Trace` | `Info` | Controls log verbosity. Use `Info` when verifying installation or filing bug reports. |
| `DXMT9_LOG_PATH` | file or directory path | `stderr` | Redirects logs to an explicit `.log`/`.txt` file, or writes `<exe>_dxmt9.log` when given a directory. |
| `MTL_HUD_ENABLED` | `0` / `1` | `0` | Enables macOS Metal Performance HUD. |
| `dxmt9.hud` | `True` / `False` | `True` | Shows custom `dxmt9 <version> (Metal4/...)` status labels inside Metal HUD when `MTL_HUD_ENABLED=1`. |
| `dxmt9.hudDetail` | `minimal` / `full` | `minimal` | `full` adds live draw-call, render-pass, command-buffer, GPU time, and present-wait metrics inside Metal HUD. |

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
