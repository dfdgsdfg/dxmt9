# dxmt9 Environment Variables — Adapter spoofing / Compatibility

Part of the [`index.md`](index.md)
index (D3D9 driver ID overrides and opt-out / opt-in flags for known-issue
surfaces). A flag is "set" when its value is a non-empty string that is not `0`,
unless documented otherwise. See the index for global notes.

## Adapter spoofing

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_ADAPTER_NAME` | Override `Description` | system |
| `DXMT9_ADAPTER_VENDOR_ID` | Override vendor-id (numeric) | system |
| `DXMT9_ADAPTER_DEVICE_ID` | Override device-id (numeric) | system |
| `DXMT9_ADAPTER_DRIVER` | Override driver string | system |

## Compatibility Workarounds & App Profiles

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_APP_PROFILE` | Override built-in app profile (`auto` / `none` / `<profileId>`; aliases `dxmt9.appProfile`) | `auto` |
| `DXMT9_IGNORE_LOCK_BOUNDS` | Expand valid buffer `Lock(offset, size)` windows to buffer end (`1`/`0`; aliases `d3d9.ignoreLockBounds`) | unset (`False`) |
| `DXMT9_DRAW_TIME_UPLOAD` | Keep static `WRITEONLY` buffers persistently mapped and upload dirty writes before submit (`1`/`0`; aliases `d3d9.drawTimeUpload`) | unset (`False`) |
| `DXMT9_ALIAS_SAME_SIZE_DEPTH` | Alias same-size non-MSAA single-mip depth surfaces and `INTZ` textures (`1`/`0`; aliases `d3d9.aliasSameSizeDepth`) | unset (`False`) |
| `DXMT9_QUERY_EVENT_IMMEDIATE` | Return `S_OK` immediately on issued `EVENT` queries (`1`/`0`; aliases `d3d9.queryEventImmediate`) | unset (`False`) |
| `DXMT9_QUERY_FLUSH_IMMEDIATE` | Return `S_OK` immediately on issued `EVENT` queries with `D3DGETDATA_FLUSH` (`1`/`0`; aliases `d3d9.queryFlushImmediate`) | unset (`False`) |
| `DXMT9_MAX_DISPLAY_RESOLUTIONS` | Cap enumerated display modes per format (`0` = unlimited, `1..1024`; aliases `d3d9.maxDisplayResolutions`) | unset (`0`) |
| `DXMT9_FLOAT_EMULATION` | Shader FP mode (`auto` / `strict` / `false`; aliases `d3d9.floatEmulation`) | unset (`auto`) |
| `DXMT9_LENIENT_CLEAR` | Allow 8px viewport alignment slack on fast clears (`1`/`0`; aliases `d3d9.lenientClear`) | unset (`False`) |
| `DXMT9_COUNT_LOSABLE_RESOURCES` | Enforce base-D3D9 `Reset()` check on live `POOL_DEFAULT` refs (`1`/`0`; aliases `d3d9.countLosableResources`) | unset (`True`) |
| `DXMT9_DEVICE_LOSS_ON_FOCUS_LOSS` | Mark base D3D9 device lost on fullscreen focus loss (`1`/`0`; aliases `d3d9.deviceLossOnFocusLoss`) | unset (`False`) |
| `DXMT9_ALLOW_DISCARD` | Allow `D3DLOCK_DISCARD` on vertex/index buffers (`1`/`0`; aliases `d3d9.allowDiscard`) | unset (`True`) |
| `DXMT9_ALLOW_DIRECT_BUFFER_MAPPING` | Allow direct `MANAGED` UMA buffer mapping (`1`/`0`; aliases `d3d9.allowDirectBufferMapping`) | unset (`True`) |
| `DXMT9_MODE_COUNT_COMPATIBILITY` | Cap enumerated modes to 32 when `maxDisplayResolutions=0` (`1`/`0`; aliases `d3d9.modeCountCompatibility`) | unset (`False`) |
| `DXMT9_TEXTURE_MEMORY` | Override reported texture memory ceiling (`-1` unset, `0..4095` MiB; aliases `d3d9.textureMemory`) | unset (`-1`) |
| `DXMT9_MEMORY_TRACK_TEST` | Shadowed DXVK compatibility knob (`1`/`0`; aliases `d3d9.memoryTrackTest`) | unset (`False`) |
| `DXMT9_EXTRA_FRONTBUFFER` | Request +1 swapchain backbuffer, max 3 (`1`/`0`; aliases `d3d9.extraFrontbuffer`) | unset (`False`) |
