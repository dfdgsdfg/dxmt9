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

All three backends ran the same benchmarks on the same ARM64 Wine on
**2026-12-16**. Each value comes from one run, so treat differences of around
10% as inconclusive.

### 3DMark and Street Fighter IV

Average FPS from the 3DMark `.3dr` file or the Street Fighter IV result screen.

| Workload | Resolution | dxmt9 | mtld3d | DXVK / KosmicKrisp |
| --- | --- | ---: | ---: | ---: |
| 3DMark05 GT1 | 1024×768 | `53.15` | `51.76` | `42.17` |
| 3DMark05 GT2 | 1024×768 | `51.15` | `50.29` | `41.47` |
| 3DMark05 GT3 | 1024×768 | `119.37` | `112.71` | `84.72` |
| 3DMark06 GT1 | 1280×800 | `31.90` | `23.92` | `21.57` |
| 3DMark06 GT2 | 1280×800 | `38.96` | `29.62` | `36.41` |
| 3DMark06 HDR1 | 1280×800 | `84.51` | `68.29` | `42.36` |
| 3DMark06 HDR2 | 1280×800 | `45.34` | `35.49` | `42.59` |
| Street Fighter IV | 1280×800 | `121.73` | `124.93` | `14.57` |

The cause of the low DXVK result in Street Fighter IV is unknown, and that run
has not been repeated.

### S.T.A.L.K.E.R.: Call of Pripyat

Minimum / average / maximum FPS from the benchmark's `.result` file at
1280×720.

| Scene | dxmt9 | mtld3d | DXVK / KosmicKrisp |
| --- | ---: | ---: | ---: |
| Day | `19.29` / `84.72` / `138.51` | `22.78` / `62.56` / `130.54` | `23.59` / `79.01` / `103.85` |
| Night | `24.81` / `91.79` / `197.01` | `26.00` / `71.88` / `140.90` | `15.21` / `82.44` / `125.02` |
| Rain | `31.28` / `104.23` / `198.74` | `29.41` / `81.33` / `152.29` | `16.58` / `92.18` / `128.93` |
| Sunshafts | `26.75` / `80.50` / `125.02` | `20.94` / `58.04` / `117.85` | `18.43` / `72.28` / `94.96` |

### Provenance

| Item | Version or setting |
| --- | --- |
| Machine | MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1 |
| Wine | [Hadron 0.4.1](https://github.com/Broyojo/hadron/releases/tag/v0.4.1) (Wine 11.22, ARM64 host, x86 games through FEX 2611.1) |
| dxmt9 | Development build `v0.1.1-733-gc067444e+` |
| mtld3d | [v0.19.1](https://github.com/athei/mtld3d/releases/tag/v0.19.1) release, replacing the version bundled with Hadron; HDR off |
| DXVK | 3.2.1, Sikarugir macOS `gplasync` build, `DXVK_ASYNC` unset |
| KosmicKrisp | LunarG Vulkan SDK 1.4.370.0 |
| Presentation | VSync off |
| Wine sync | `WINEESYNC=0`; `WINEMSYNC=1` requested for Street Fighter IV only |
| 3DMark06 resolution | 16:10 mode filter for dxmt9 and DXVK, selected in the app for mtld3d |
| Call of Pripyat | D3D9 High, `renderer_r2.5`, `-max-threads 2`, `snd_targets 32`, `snd_efx off` |
| Cooldown | At least 60 seconds between runs, then all monitored sensors at 50 °C or less |

Other backend settings were left at their defaults, and shader caches were not
equalized between backends. The mtld3d Day value is from a second run because
the first did not log that Lua JIT was off. It averaged `63.12` FPS. The
[measurement notes](docs/performance/baselines/baselines-hadron-arm64-20261216.md)
cover the dxmt9 runs in detail.

## Requirements

- **Apple Silicon Mac running macOS 26 (Tahoe) or newer** — `dxmt9` targets
  **Metal 4** (`MTLGPUFamilyMetal4`) as its sole GPU runtime (Intel Macs and
  macOS 15 or older are unsupported).
- A Wine build whose `winemac.so` exports `_macdrv_functions` — dxmt9
attaches its `CAMetalLayer` through that interface. This is the main
compatibility constraint today:


| Wine runtime | Works? | Notes |
| --- | --- | --- |
| [Hadron](https://github.com/Broyojo/hadron) 0.4.1 | Yes | Native ARM64 Wine. Tested with 32-bit games through the Wine builtin lane |
| [Sikarugir](https://github.com/Sikarugir-App) engines CX 24.0.7 and 10.0 | Yes | x86_64 Wine under Rosetta 2. CX 24.0.7 needs the Wine builtin lane |
| Self-built Wine with the macdrv symbol-export patch | Yes | Reproducible-from-source path; see `specs/winemetal/requirements.md` §4 |
| Heroic / Gcenx Wine builds (`Wine-11.x`, `-DXMT` variants) | No | `winemac.so` is stripped; dxmt9 cannot attach a layer |
| CrossOver (the commercial product) | No | Wrapper/runtime layout blocks unixlib staging |

The **app-local** lane also requires a Wine build that supports
`MemoryWineLoadUnixLibByName`. Otherwise use the
[builtin lane](docs/build.md#install-lane-1-wine-runtime-builtin).

## Installation

Download `dxmt9-app-local-<version>.tar.gz` from
[Releases](https://github.com/dfdgsdfg/dxmt9/releases) and copy one PE
architecture plus the unix provider into the game's directory.

The v0.1.0 package contains only the x86_64 unix provider. An ARM64 Wine such
as Hadron needs the `arm64` provider, which you currently
[build from source](docs/build.md#shared-unix-providers-x86_64-and-arm64).

For a 64-bit game on an x86_64 Wine:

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
