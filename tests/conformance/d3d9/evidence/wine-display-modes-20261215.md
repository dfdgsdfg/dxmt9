# Wine display modes on Sikarugir 10.0

On 2026-12-15, `run_d3d9_conformance.py` ran `test_wine_display_modes_policy`
with the default aspect policy on macOS. The case selected by `--start 235
--end 236 --skip-aux` independently queried User32 and compared each
eligible row with the D3D9 base and Ex interfaces. The runner used
`--wine-id sikarugir-10.0` and `WINEDEBUG=-all,+loaddll` to verify the PE
load type. All hashes below are SHA-256 prefixes.

| Load type | Architecture | Result | Checks | Failures | Skips |
|---|---|---|---:|---:|---:|
| builtin | x64 | pass | 311 | 0 | 0 |
| builtin | x86 on WoW64 | pass | 311 | 0 | 0 |
| app-local | x64 | factory creation failed | 3 | 2 | 0 |
| app-local | x86 on WoW64 | factory creation failed | 3 | 2 | 0 |

## Builtin

Both architectures observed `\\.\DISPLAY1` at 1440×900. The independent
Wine scan and the D3D9 views agreed on 24 distinct progressive modes.
For both `X8R8G8B8` and `R5G6B5`, the twelve sizes in enumeration order
were identical, all at 60 Hz.

```text
800x600     825x525     840x525     1024x640
1024x768    1152x720    1280x800    1440x900
1650x1050   1680x1050   2048x1280   2560x1600
```

Neither list included 1280×720. Base and Ex created fullscreen devices
at 1280×800 with an alpha back buffer. Both rejected an unavailable
refresh rate on reset and accepted the default rate. The case also
checked the different cooperative levels after invalid resets and a
317×231 windowed reset. On each architecture, the related ranges
`[0, 13)` and `[126, 131)` passed 18 more cases without skips.

| Architecture | Conformance EXE | d3d9.dll | winemetal_dxmt9.dll | winemetal_dxmt9.so |
|---|---|---|---|---|
| x64 | `ec6bc647b9c14237` | `5edde6217df9ee57` | `2e1efc7f165e0b76` | `10f904a634b90e36` |
| x86 | `13d815930a750328` | `447e6325bdf47ef0` | `eb01f1b09730be33` | `10f904a634b90e36` |

## App-local

Both processes loaded native sibling DLLs. The bridge failed its initial
Unix call with `0xc0000003` (`STATUS_INVALID_INFO_CLASS`).
`Direct3DCreate9Ex` returned `0x8007000e` with a null factory before any
display query. These runs leave app-local enumeration unverified.
See the [Wine loader gap](../../../../specs/deploy/gap.md).

## 3DMark06 GT1

The same builtin images ran GT1 with Sikarugir 10.0, `WINEESYNC=0`
and no resolution override in an isolated prefix. The run
`app-d3d9-3dmark06-wine-modes-20261215-232121` returned zero without a
timeout. The application's saved `Result.xml` reported width 1280 and
height 800. The window dimensions and the logged presentation source
matched. This run checks resolution selection only.
