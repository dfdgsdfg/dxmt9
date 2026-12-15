# dxmt9

Direct3D 9 → Metal translation layer for Wine on macOS.

dxmt9 translates D3D9 API calls from Windows applications running under
Wine directly into Metal — no Vulkan or MoltenVK middle layer. It
implements `IDirect3D9`, `IDirect3D9Ex`, `IDirect3DDevice9`, and
`IDirect3DDevice9Ex`, and ships as a drop-in `d3d9.dll` you place next to
the game, in the style of DXVK.

## How it works

```
game.exe
  └─ d3d9.dll         (PE)          D3D9 COM surface; records state and draws
       └─ winemetal_dxmt9.dll (PE)        bridge: dispatches into the unix side
            └─ winemetal_dxmt9.so (unix)  Wine unixlib provider: encodes Metal
                 └─ Metal / CAMetalLayer
```

The PE side records D3D9 commands into flat, pointer-free chunks; the
unix side replays them into Metal command buffers and presents through
`CAMetalLayer` via `winemac.drv`. Design points, stated plainly:

- **Direct Metal 4 encoding.** One translation step (DirectWire + TBDR pass lowering + Direct AIR shader backend) instead of
D3D9 → Vulkan → Metal.
- **Formally verified concurrency.** The concurrency-sensitive
subsystems — command queue, resource lifetime, encoder lifecycle,
present pacing, bridge wire protocol, Metal 4 allocator sync, TBDR subpass
fusion and query submission — have [bounded TLA+ models](specs/verification/spec.md).
The verification suite checks safety, progress and expected counterexamples.
Debug builds also check runtime invariants.
- **Data-oriented hot paths.** Draw/state/bridge paths use flat records
and arenas, avoiding per-draw heap allocation.
- **Two deployment lanes.** App-local (copy files next to the game) and
Wine-builtin (installed into the Wine runtime); both use the same
three binaries.

## Performance

Measured on a 16 GB MacBook Air with an Apple M1 8-core GPU. The dxmt9 column
was refreshed 2026-12-13 (default Metal 4 DirectWire + Direct AIR + TBDR +
NVIDIA `HWDST/PCF` + `D24X8` Depth32Float + fused-subpass overwrite load
elision, with 2-minute thermal cooldowns between runs). The Sikarugir
D9VK/MoltenVK column and WineD3D SFIV row retain the 2026-08-29 baselines;
the remaining WineD3D rows retain the 2026-08-25/26 Sikarugir baselines:


| Workload                    | dxmt9 / Metal (Sikarugir) | D9VK / MoltenVK (Sikarugir) | WineD3D / OpenGL (Sikarugir) |
| --------------------------- | -------------------------: | ---------------------------: | ----------------------------: |
| 3DMark05 GT1                | `35.3`                     | `28.8`                       | `31.4`                        |
| 3DMark05 GT2                | `39.4`                     | `27.0`                       | `30.7`                        |
| 3DMark05 GT3                | `83.5`                     | `46.6`                       | `61.0`                        |
| 3DMark06 GT1                | `17.1`                     | `16.1`                       | `16.0`                        |
| 3DMark06 GT2                | `21.1`                     | `19.2`                       | `18.9`                        |
| 3DMark06 HDR1               | `51.8`                     | `46.5`                       | `37.6`                        |
| 3DMark06 HDR2               | `17.2`                     | `17.1`                       | `15.6`                        |
| Street Fighter IV Benchmark | `70.2`                     | `46.8`                       | `43.8`                        |

Each dxmt9 value is one `perf` run. Measurement modes:

- 3DMark05
  - All renderers: 1024x768 (dxmt9 uses the official `.3dr` FPS)
- 3DMark06
  - dxmt9: 1280x720 (scene-frame sampling excluding loading frames)
  - D9VK/MoltenVK and WineD3D: 1280x800
- Street Fighter IV
  - dxmt9 and WineD3D: 1280x720 (dxmt9 uses positive-wall frame sampling over the 300s benchmark window with VSync OFF by default and `WINEESYNC=1`; median steady-frame FPS `113.4`)
  - D9VK/MoltenVK: 1280x800
  - Non-dxmt9 values use the 240-second benchmark-overlay average

### S.T.A.L.K.E.R.: Call of Pripyat Benchmark

| Scene     | API / backend                       | Min FPS | Average FPS | Max FPS |
| --------- | ----------------------------------- | ------: | ----------: | ------: |
| Day       | D3D9 / dxmt9 / Metal                | `14.2`  | `41.0`      | `103.3` |
| Day       | D3D9 / WineD3D / OpenGL (Sikarugir) | `6.3`   | `23.4`      | `60.8`  |
| Day       | D3D9 / D9VK / MoltenVK 1.4.1        | `2.9`   | `30.4`      | `76.6`  |
| Night     | D3D9 / dxmt9 / Metal                | `12.2`  | `39.8`      | `115.4` |
| Night     | D3D9 / WineD3D / OpenGL (Sikarugir) | `6.1`   | `23.3`      | `59.0`  |
| Night     | D3D9 / D9VK / MoltenVK 1.4.1        | `4.4`   | `31.8`      | `78.3`  |
| Rain      | D3D9 / dxmt9 / Metal                | `13.4`  | `50.1`      | `137.4` |
| Rain      | D3D9 / WineD3D / OpenGL (Sikarugir) | `5.7`   | `25.8`      | `60.6`  |
| Rain      | D3D9 / D9VK / MoltenVK 1.4.1        | `5.5`   | `37.5`      | `93.0`  |
| Sunshafts | D3D9 / dxmt9 / Metal                | `12.0`  | `38.8`      | `89.7`  |
| Sunshafts | D3D9 / WineD3D / OpenGL (Sikarugir) | `5.1`   | `21.1`      | `59.3`  |
| Sunshafts | D3D9 / D9VK / MoltenVK 1.4.1        | `4.0`   | `31.9`      | `75.9`  |

The dxmt9 Day and Rain rows were refreshed 2026-12-14 using the updated launcher
defaults (`-max-threads 2`, OpenAL Soft `wasapi` with `snd_efx off` / `[eax] enable = false`,
and unmodified preset `snd_targets=32`). The Night/Sunshafts dxmt9 rows retain
their 2026-12-13 `-max-threads 2` / `snd_targets=4` runs pending refresh under
the updated defaults, and the WineD3D/D9VK rows retain the 2026-08-31
unrestricted baselines on the same M1 system with the High preset,
`renderer_r2.5`, and a 1280x720 window. Each row is one `perf` run and uses the
pristine Sikarugir builtin D3D9 after one cold shader-cache warm-up. The D9VK
rows use Sikarugir D9VK `v1.10.3-20250511-async` and the current MoltenVK 1.4.1
after one state-cache-building run. Additional API rows, including D3D11, can
be added using the same convention.

See the [performance overview](docs/performance/overview.md) for methodology and
[baselines overview](docs/performance/baselines/overview.md),
[3DMark06 WineD3D baseline](docs/performance/baselines/baselines-3dmark06-wined3d.05.md),
[Sikarugir D9VK/MoltenVK baseline](docs/performance/baselines/baselines-d9vk-moltenvk.06.md),
and [SFIV WineD3D baseline](docs/performance/baselines/baselines-sfiv-wined3d.07.md)
for the measurements and limitations.

Those results predate the new query submission defaults. In a separate
[CoP Day test on Sikarugir 11](docs/performance/baselines/baselines-cop-query-submission-20261215.md),
adaptive EVENT and grouped OCCLUSION reached 55.07 FPS in one development
run. The combination reduced whole-scene p99 frame time, while immediate
OCCLUSION submission was faster in the last section. Both optimizations
now work without environment settings.

## Requirements

- **Apple Silicon Mac running macOS 26 (Tahoe) or newer** — `dxmt9` targets
  **Metal 4** (`MTLGPUFamilyMetal4`) as its sole GPU runtime (Intel Macs and
  macOS 15 or older are unsupported; current Wine hosts run the x86_64 lane
  under Rosetta 2).
- A Wine build whose `winemac.so` exports `_macdrv_functions` — dxmt9
attaches its `CAMetalLayer` through that interface. This is the main
compatibility constraint today:


| Wine runtime                                                               | Works? | Notes                                                                                                                                                                                                  |
| -------------------------------------------------------------------------- | ------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| [Sikarugir](https://github.com/Sikarugir-App) engine `sikarugir-cx-24.0.7` | Yes    | The runtime dxmt9 is tested against                                                                                                                                                                    |
| Self-built Wine with the macdrv symbol-export patch                        | Yes    | Reproducible-from-source path; see `specs/winemetal/requirements.md` §4                                                                                                                                |
| [3Shain/wine](https://github.com/3Shain/wine) fork release `v9.9-mingw`    | Yes    | The upstream-DXMT author's Wine; also serves DXMT's D3D10/11 DLLs, so one runtime covers D3D9–11. No bundled Wine Mono/Gecko: bootstrap fresh prefixes once with `WINEDLLOVERRIDES="mscoree=;mshtml="` |
| Heroic / Gcenx Wine builds (`Wine-11.x`, `-DXMT` variants)                 | No     | `winemac.so` is stripped; dxmt9 cannot attach a layer                                                                                                                                                  |
| CrossOver (the commercial product)                                         | No     | Wrapper/runtime layout blocks unixlib staging                                                                                                                                                          |
| GPTK 1.1 (Wine 7.7)                                                        | No     | Too old for this unixlib bridge model                                                                                                                                                                  |

> [!NOTE]
> **Builtin vs. app-local Wine compatibility:** Wine 9-based runtimes
> (`sikarugir-cx-24.0.7` and `3Shain/wine v9.9-mingw`) do not implement
> `MemoryWineLoadUnixLibByName`, so they require the **builtin** installation
> lane ([docs/build.md](docs/build.md#install-lane-1-wine-runtime-builtin)).
> The **app-local** lane requires a Wine build that supports both
> `MemoryWineLoadUnixLibByName` and a qualified Metal surface path.


## Installation

Download `dxmt9-app-local-<version>.tar.gz` from
[Releases](https://github.com/dfdgsdfg/dxmt9/releases) and copy one PE
architecture plus the unix provider into the game's directory.

For a 64-bit game:

```sh
GAME_DIR="/path/to/game"
cp pe/x64/d3d9.dll pe/x64/winemetal_dxmt9.dll pe/x64/libc++.dll pe/x64/libunwind.dll "$GAME_DIR/"
cp unix/x86_64-unix/winemetal_dxmt9.so "$GAME_DIR/"
```

For a 32-bit game, use `pe/x86/` instead (the unix provider is the same).

Then run the game through Wine as usual. Wine's default DLL search loads
the `d3d9.dll` next to the executable; if your launcher forces an
override, use native-first:

```sh
WINEDLLOVERRIDES="d3d9=n,b"
```

Do not use `d3d9=b` — it bypasses the app-local DLLs entirely.

### Verifying installation

Launch the game with Metal HUD or `Info`-level logging to confirm Wine loaded
`dxmt9` instead of falling back to WineD3D:

```sh
MTL_HUD_ENABLED=1 DXMT9_LOG_LEVEL=Info
```

### Uninstalling (app-local)

Remove `d3d9.dll`, `winemetal_dxmt9.dll`, `winemetal_dxmt9.so`, `libc++.dll`,
and `libunwind.dll` from `$GAME_DIR` (and remove any `WINEDLLOVERRIDES` you
added) to restore the Wine prefix's previous D3D9 behavior.

### Online / multiplayer games

Replacing `d3d9.dll` in online or multiplayer games may be flagged as tampering
by anti-cheat systems and can result in an account ban. **Use at your own
risk.**

See [Configuration](docs/configuration.md) for user runtime knobs,
[Troubleshooting](docs/troubleshooting.md) for common fixes and log collection,
and [docs/build.md](docs/build.md) for the Wine builtin lane and building from
source.

## Status


| Layer                                                                                  | Status   |
| -------------------------------------------------------------------------------------- | -------- |
| Core (D3D9 COM surface, device state, draw calls)                                      | Complete |
| Metal backend (command queue, PSO cache, FFP shaders, D3DBC translation)               | Complete |
| Bridge ABI + PE forwarding (`d3d9.dll` / `winemetal_dxmt9.dll` / `winemetal_dxmt9.so`) | Complete |
| WSI (`winemac` legacy + fallback resolution, `CAMetalLayer`)                           | Complete |


Correctness and performance work is ongoing and documented as it lands;
see [`docs/performance/`](docs/performance/) for the measurement trail.

## Building from source

Toolchain setup, both deployment lanes, manual install layouts, and the
repository map are in [docs/build.md](docs/build.md). CI builds and
tests every push; releases are packaged by
[`.github/workflows/release.yml`](.github/workflows/release.yml).

## License

[MIT](LICENSE)
