# dxmt9

Direct3D 9 → Metal 4 translation layer for Wine on Apple Silicon macOS.

dxmt9 translates D3D9 API calls from Windows applications running under
Wine directly into **Metal 4** — no Vulkan or MoltenVK middle layer. It
implements `IDirect3D9`, `IDirect3D9Ex`, `IDirect3DDevice9`, and
`IDirect3DDevice9Ex`, and ships as a drop-in `d3d9.dll` you place next to
the game, in the style of DXVK.

## How it works

```
game.exe
  └─ d3d9.dll (PE)              D3D9 COM surface; records draws, state & constants
       ├─ shared UMA rings      lock-free zero-copy command, upload, constant & query rings
       └─ winemetal_dxmt9.dll   Wine unixcall bridge (lifecycle & adaptive doorbell)
            └─ winemetal_dxmt9.so (unix)  DirectWire replay → Metal 4 + Direct AIR
                 └─ Metal 4 / CAMetalLayer
```

The PE side records D3D9 calls into flat, pointer-free POD records and
writes draw/upload/constant payloads directly into shared Apple Silicon
UMA rings; the unix side replays them directly into Metal 4 command
buffers and presents through `CAMetalLayer` via `winemac.drv`. Design
points, stated plainly:

- **Direct Metal 4 encoding.** Encodes D3D9 directly onto `MTL4CommandQueue` /
  `MTL4CommandBuffer` with TBDR pass lowering (store/load elision,
  depth/shadow-only color attachment stripping, subpass fusion, dead clear
  culling), `MTLHeap` / `MTLResidencySet` memory management, and
  `MTL4Compiler` with rolling `.delta` `MTL4Archive` pipeline caching.
- **Zero-copy shared UMA rings.** Lock-free, cache-line-isolated shared
  command, upload, shader-constant, and query rings map directly into
  Apple Silicon UMA (`MTLBuffer` GPU addresses) with monotonic 64-bit
  sequence waterlines, eliminating host staging copies and per-call
  PE↔unix round-trips on the draw, constant, and dynamic-buffer hot paths.
- **Direct AIR shader backend.** Translates D3D9 SM1–3 bytecode and
  fixed-function pipelines through an SSA IR optimizer directly into
  Apple Silicon AIR bitcode (with an MSL fallback path).
- **Formally verified concurrency and pass lowering.** The
  concurrency-sensitive and stateful subsystems — command queue, UMA
  resource lifetime, encoder lifecycle, present pacing, bridge wire
  protocol, Metal 4 allocator sync, TBDR subpass fusion, pass elision
  rules, and query submission — have [bounded TLA+ models](specs/verification/spec.md),
  paired with Ephyra differential fuzzing and Metal 4 GPU oracle tests.
- **Data-oriented hot paths and dual deployment.** Flat POD records,
  dense slot tables, and sequence-ID resource retirement avoid per-draw
  heap allocation. Ships for both app-local and Wine-builtin deployment
  across native ARM64 Wine (Hadron / Wine 11 ARM64/ARM64EC) and x86_64
  Wine (Rosetta 2 / Sikarugir).

## Performance

All three backends ran the same benchmarks on the same ARM64 Wine on
**2026-12-16**. Each value comes from one run, so treat differences of around
10% as inconclusive.

### 3DMark and Street Fighter IV

Average FPS from the 3DMark `.3dr` file or the Street Fighter IV result screen.

| Workload | Resolution | dxmt9 | mtld3d | DXVK / KosmicKrisp |
| --- | --- | ---: | ---: | ---: |
| 3DMark05 GT1 | 1024×768 | `53.56` | `51.76` | `42.17` |
| 3DMark05 GT2 | 1024×768 | `51.51` | `50.29` | `41.47` |
| 3DMark05 GT3 | 1024×768 | `119.60` | `112.71` | `84.72` |
| 3DMark06 GT1 | 1280×800 | `31.99` | `23.92` | `21.57` |
| 3DMark06 GT2 | 1280×800 | `38.60` | `29.62` | `36.41` |
| 3DMark06 HDR1 | 1280×800 | `85.77` | `68.29` | `42.36` |
| 3DMark06 HDR2 | 1280×800 | `45.80` | `35.49` | `42.59` |
| Street Fighter IV | 1280×800 | `122.00` | `124.93` | `14.57` |

The cause of the low DXVK result in Street Fighter IV is unknown, and that run
has not been repeated.

### S.T.A.L.K.E.R.: Call of Pripyat

Minimum / average / maximum FPS from the benchmark's `.result` file at
1280×720.

| Scene | dxmt9 | mtld3d | DXVK / KosmicKrisp |
| --- | ---: | ---: | ---: |
| Day | `20.26` / `91.62` / `158.20` | `22.78` / `62.56` / `130.54` | `23.59` / `79.01` / `103.85` |
| Night | `25.66` / `93.18` / `185.31` | `26.00` / `71.88` / `140.90` | `15.21` / `82.44` / `125.02` |
| Rain | `23.59` / `103.83` / `208.24` | `29.41` / `81.33` / `152.29` | `16.58` / `92.18` / `128.93` |
| Sunshafts | `21.96` / `85.70` / `149.33` | `20.94` / `58.04` / `117.85` | `18.43` / `72.28` / `94.96` |

### Provenance

| Item | Version or setting |
| --- | --- |
| Machine | MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1 |
| Wine | [Hadron 0.4.1](https://github.com/Broyojo/hadron/releases/tag/v0.4.1) (Wine 11.22, ARM64 host, x86 games through FEX 2611.1) |
| dxmt9 | Development build `v0.1.1-738-gec8fc215` |
| mtld3d | [v0.19.1](https://github.com/athei/mtld3d/releases/tag/v0.19.1) release, replacing the version bundled with Hadron; HDR off |
| DXVK | 3.2.1, Sikarugir macOS `gplasync` build, `DXVK_ASYNC` unset |
| KosmicKrisp | LunarG Vulkan SDK 1.4.370.0 |
| Presentation | VSync off |
| Wine sync | `WINEESYNC=0`; `WINEMSYNC=1` requested for Street Fighter IV only |
| 3DMark06 resolution | 16:10 mode filter for dxmt9 and DXVK, selected in the app for mtld3d |
| Call of Pripyat | D3D9 High, `renderer_r2.5`, `-max-threads 2`, `snd_targets 32`, `snd_efx off` |
| Cooldown | At least 60 seconds between runs, then all monitored sensors at 50 °C or less |

Other backend settings were left at their defaults, and shader caches were not
equalized between backends. The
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

Download the archive matching your Wine host architecture from
[Releases](https://github.com/dfdgsdfg/dxmt9/releases):

- `dxmt9-<version>-arm64-wine.tar.gz` — Native ARM64 Wine (Hadron 0.4.1+, Wine 11.x ARM64 / ARM64EC / WoW64 FEX)
- `dxmt9-<version>-x86_64-wine.tar.gz` — x86_64 Wine under Rosetta 2 (Sikarugir 10.0, CX 24.0.7)
- `dxmt9-app-local-<version>.tar.gz` — All-in-one universal bundle (both unix providers + universal Mach-O + all PE architectures)

Extract the archive and run the bundled installer:

```sh
./install.sh "/path/to/game" --arch auto --backup
```

For 64-bit games on native ARM64 Wine, pass `--wine-arch arm64` to install
the ARM64X / ARM64EC PE DLLs.

Or copy manually (for example, a 32-bit game on ARM64 Wine):

```sh
GAME_DIR="/path/to/game"
cp pe/x86/d3d9.dll pe/x86/winemetal_dxmt9.dll pe/x86/libc++.dll pe/x86/libunwind.dll "$GAME_DIR/"
cp unix/aarch64-unix/winemetal_dxmt9.so "$GAME_DIR/"
```

(On x86_64 Wine, copy `unix/x86_64-unix/winemetal_dxmt9.so` and either
`pe/x86/` for 32-bit games or `pe/x64/` for 64-bit games.)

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


| Layer                                                                                      | Status   |
| ------------------------------------------------------------------------------------------ | -------- |
| Core (D3D9 COM surface, PE-native state shadow & StateBlock, draw recording)               | Complete |
| Zero-copy PE↔unix shared UMA rings (command, upload, shader constant, query rings)         | Complete |
| Metal 4 backend (DirectWire encoding, TBDR pass lowering & elision, `MTLHeap`/residency)   | Complete |
| Shader & pipeline backend (D3DBC/FFP → SSA IR → Direct AIR + MSL fallback, `MTL4Archive`)  | Complete |
| WSI (`winemac` legacy + fallback resolution, `CAMetalLayer`)                               | Complete |


Correctness and performance work is ongoing and documented as it lands;
see [`docs/performance/`](docs/performance/) for the measurement trail.

## Building from source

Toolchain setup, both deployment lanes, manual install layouts, and the
repository map are in [docs/build.md](docs/build.md). CI builds and
tests every push; releases are packaged by
[`.github/workflows/release.yml`](.github/workflows/release.yml).

## License

[MIT](LICENSE)
