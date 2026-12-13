# Configuration

User-facing runtime configuration options for `dxmt9`.

`DXMT9_*` is the canonical user-facing environment variable prefix. Values are
read once at process startup — changing them after `dxmt9` has loaded has no
effect. For boolean flags, an empty string (`""`) or `"0"` means off, and any
other non-empty value means on unless noted otherwise.

## Quick Start

```sh
# Unlock VSync and show macOS Metal Performance HUD
DXMT9_DISABLE_VSYNC=1 MTL_HUD_ENABLED=1 wine Game.exe

# Write Info-level logs to a file for troubleshooting
DXMT9_LOG_LEVEL=Info DXMT9_LOG_PATH=/tmp/dxmt9.log wine Game.exe

# Store compiled Metal shader archives in a custom directory
DXMT9_CACHE_DIR="$HOME/Games/dxmt9-cache" wine Game.exe
```

## Presentation & Frame Pacing

| Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `DXMT9_DISABLE_VSYNC` | `0` / `1` | `0` | Force VSync off (`displaySyncEnabled = NO` and minimum present duration `0`) regardless of the application's `PresentationInterval`. |
| `DXMT9_MAX_FRAME_LATENCY` | integer (`1..16`) | unset (`4` engine default; `1` effective for Immediate presents) | Override maximum in-flight presented frames. Lower values reduce input latency; higher values can smooth frame pacing. |
| `DXMT9_PRESENT_REFRESH_HZ` | positive number (Hz) | display mode | Override the detected display refresh rate used for present pacing. |

## Shader & Pipeline Cache

| Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `DXMT9_CACHE_DIR` | directory path | `$XDG_CACHE_HOME/dxmt9` or `$HOME/Library/Caches/dxmt9` | Directory used to store compiled Metal 4 shader binary archives (`dxmt9-shaders-v*.metallib-archive*`). |
| `DXMT9_PREWARM` | `full` / `lazy` / `disabled` | `full` (release), `lazy` (debug) | Controls startup Metal binary archive loading. `full` loads asynchronously off the device-init critical path; use `lazy` or `disabled` to avoid archive prewarm when diagnosing issues. |
| `DXMT9_ARCHIVE_MAX_PREWARM_MB` | integer MiB | `512` | Maximum archive size loaded in `full` prewarm mode before falling back to `lazy`. |

To clear cached shader archives safely without removing other files in a shared
cache directory:

```sh
rm -f "${DXMT9_CACHE_DIR:-$HOME/Library/Caches/dxmt9}"/dxmt9-shaders-v*.metallib-archive*
```

## Adapter Identity Overrides

Some legacy D3D9 games refuse to launch, disable graphics options, or switch to
broken vendor paths when they do not recognize the reported GPU. By default,
`dxmt9` reports an NVIDIA profile (`0x10de` / `0x0041`).

| Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `DXMT9_ADAPTER_VENDOR_ID` | hex or decimal integer (e.g. `0x1002`) | `0x10de` | Override reported PCI vendor ID. Setting a non-NVIDIA vendor ID (e.g. `0x1002` for AMD) also exposes `DF16`/`DF24` depth formats. |
| `DXMT9_ADAPTER_DEVICE_ID` | hex or decimal integer | `0x0041` | Override reported PCI device ID. |
| `DXMT9_ADAPTER_NAME` | string | system GPU name | Override `D3DADAPTER_IDENTIFIER9::Description`. |
| `DXMT9_ADAPTER_DRIVER` | string | system driver | Override `D3DADAPTER_IDENTIFIER9::Driver`. |

## Logging & Metal HUD

| Variable | Values / Format | Default | Purpose |
|---|---|---|---|
| `DXMT9_LOG_LEVEL` | `Error` / `Warn` / `Info` / `Debug` / `Trace` | `Warn` | Controls log verbosity. Use `Info` when verifying installation or filing bug reports. |
| `DXMT9_LOG_PATH` | file path | `stderr` | Redirects `dxmt9` log output to the specified file path. |
| `MTL_HUD_ENABLED` | `0` / `1` | `0` | Built-in macOS Metal Performance HUD showing FPS, frame time, and GPU memory usage. |

## Planned Configuration File & Upcoming QoL Knobs

The items below are specified in
[`specs/configuration/`](../specs/configuration/requirements.md) and owning domain
specs, and are **not yet implemented** in the current runtime:

- **Config file & inline override (`R-CFG-1.1`–`1.6`):** `dxmt9.conf` next to the
  game `.exe` (with `[Game.exe]` sections), `DXMT9_CONFIG_FILE`, and
  `DXMT9_CONFIG="key=value; ..."`.
- **Frame pacing & WSI:** `d3d9.maxFrameRate` / `dxmt9.preferredMaxFrameRate`,
  `d3d9.presentInterval`, `d3d9.handleAltTab`, `d3d9.deferSurfaceCreation`.
- **Upscaling & image quality:** `dxmt9.metalFxSpatial` /
  `dxmt9.metalFxSpatialFactor` (`DXMT9_METALFX_SPATIAL`), `d3d9.samplerAnisotropy`,
  `d3d9.samplerLodBias`, `d3d9.clampNegativeLodBias`, `d3d9.forceAspectRatio`.
- **Legacy D3D9 compatibility:** `d3d9.maxAvailableMemory`, `d3d9.shaderModel`,
  `d3d9.dpiAware`.
- **Cache & HUD QoL:** `DXMT9_CLEAR_SHADER_CACHE=1` / `dxmt9.clearShaderCache`,
  `dxmt9.hud` / `dxmt9.hudDetail`, directory-mode `DXMT9_LOG_PATH`.

See [Troubleshooting](troubleshooting.md) for common runtime issues and
[Building from source](build.md) for Wine installation details.
