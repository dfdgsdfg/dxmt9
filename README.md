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
  `MTL4CommandBuffer` with TBDR pass lowering, `MTLHeap` / `MTLResidencySet`
  memory management, and `MTL4Compiler` with rolling `.delta` `MTL4Archive`
  pipeline caching.
- **Zero-copy shared UMA rings.** Lock-free, cache-line-isolated shared
  command, upload, shader-constant, and query rings map directly into
  Apple Silicon UMA (`MTLBuffer` GPU addresses) with monotonic 64-bit
  sequence waterlines, eliminating host staging copies and per-call
  PE↔unix round-trips on the draw, constant, and dynamic-buffer hot paths.
- **Direct AIR shader backend.** Translates D3D9 SM1–3 bytecode and
  fixed-function pipelines through an SSA IR optimizer directly into
  Apple Silicon AIR bitcode (with an MSL fallback path).
- **Data-oriented hot paths and dual deployment.** Flat POD records,
  dense slot tables, and sequence-ID resource retirement avoid per-draw
  heap allocation. Ships for both app-local and Wine-builtin deployment
  across native ARM64 Wine (CrossOver Preview ARM64 / Hadron / ARM64 Wine) and x86_64 Wine
  (Rosetta 2 / Sikarugir).
- **Lean 4–verified translation validation and TLA+ concurrency models.**
  The D3D9 bytecode → SSA IR → AIR/MSL lowering and TBDR pass-lowering stages
  are backed by **Lean 4–verified translation validators** (with soundness
  proofs in [`formal/lean/`](formal/lean/) and Lean-generated C++ policy
  tables), while the lock-free UMA rings, sequence-ID resource retirement, and
  TBDR hazards are model-checked in **TLA+ / TLC** ([`formal/tla/`](formal/tla/)).
  Proofs cover the modeled semantics and validator soundness rather than a
  verified C++ compiler extraction or Apple's GPU driver backend.

## Performance

Measured on **2026-12-24–25** on Apple M1. Each value comes from one run, so
treat small differences as inconclusive.

### 3DMark, Street Fighter IV, and Unigine Heaven

Average FPS from the 3DMark `.3dr` file, the Street Fighter IV result screen,
or the Unigine Heaven `log.html` Phoronix summary.

| Workload | Resolution | dxmt9 (CrossOver Preview) | DXVK / MoltenVK (CrossOver Preview) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) | dxmt9 (Sikarugir 11.0) | DXVK / KosmicKrisp (Sikarugir 11.0) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 3DMark05 GT1 | 1024×768 | `145.73` | — | `98.82` | `86.77` | `36.08` | `33.92` |
| 3DMark05 GT2 | 1024×768 | `129.93` | — | `76.69` | `69.37` | `39.82` | `37.30` |
| 3DMark05 GT3 | 1024×768 | `251.29` | — | `194.40` | `114.73` | `85.03` | `72.33` |
| 3DMark06 GT1 | 1280×800 | `102.01` | — | `67.11` | `56.75` | `17.20` | `16.58` |
| 3DMark06 GT2 | 1280×800 | `112.51` | — | `73.42` | `62.60` | `21.50` | `20.63` |
| 3DMark06 HDR1 | 1280×800 | `173.42` | — | `146.12` | `40.88` | `53.76` | `39.36` |
| 3DMark06 HDR2 | 1280×800 | `131.52` | — | `80.76` | `46.08` | `17.76` | `17.25` |
| Street Fighter IV | 1280×800 | — | — | `256.75` | `13.31` | `50.28` | `14.48` |
| Unigine Heaven 4.0 (High) | 1280×720 | — | — | `75.40` | `45.87` | `15.68` | `14.98` |

The low DXVK / KosmicKrisp result in Street Fighter IV reproduces on both
Hadron 0.4.1 (`13.31 FPS`, `App: 7.38GB`, consistent with the 2026-12-16 run)
and Sikarugir 11.0 (`14.48 FPS`, `App: 9.01GB`); the root cause is unknown.

### S.T.A.L.K.E.R.: Call of Pripyat

Minimum / average / maximum FPS from the benchmark's `.result` file at
1280×720 on CrossOver Preview (ARM64), Hadron 0.4.1 (ARM64), and Sikarugir 11.0 (x86_64).

| Scene | dxmt9 (CrossOver Preview) | DXVK / MoltenVK (CrossOver Preview) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) | dxmt9 (Sikarugir 11.0) | DXVK / KosmicKrisp (Sikarugir 11.0) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Day | — | — | `59.64` / `121.20` / `180.84` | `65.52` / `88.06` / `99.45` | `15.68` / `58.39` / `139.18` | `13.25` / `54.47` / `102.53` |
| Night | — | — | `56.93` / `130.93` / `230.96` | `54.85` / `98.23` / `120.86` | `13.07` / `57.33` / `124.73` | `12.78` / `57.03` / `114.10` |
| Rain | — | — | `60.07` / `148.18` / `256.20` | `74.54` / `103.96` / `123.28` | `14.35` / `65.58` / `134.43` | `13.78` / `65.77` / `125.41` |
| Sunshafts | — | — | `51.83` / `114.47` / `160.27` | `57.39` / `79.34` / `90.33` | `11.55` / `58.07` / `128.88` | `11.80` / `54.18` / `92.60` |

Cells marked — on CrossOver Preview 20261223 reflect bundled `DXVK / MoltenVK`
(`cxaddon-1.10.3` / MoltenVK `0.2.2018`) failing Metal shader compilation on
macOS 27.0.1 on both ARM64 and x86_64, `Street Fighter IV` stalling on the
CAPCOM logo on both `dxmt9` and builtin `WineD3D` due to a CrossOver Preview
20261223 WoW64/FEX `wow64.dll` stack overflow, and `S.T.A.L.K.E.R.: Call of
Pripyat` hitting the same `wow64.dll+0x1c2d4` stack overflow pre-D3D9 (or
livelocking on the loading screen in FEX `_sigtramp`/`NtProtectVirtualMemory`
under `FEX_SMCCHECKS=full`); `Unigine Heaven` was not run on CrossOver Preview.

### Provenance

| Item | Version or setting |
| --- | --- |
| Machine | MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1 |
| Wine (CrossOver Preview) | CrossOver Preview 20261223 (27.0.0.41531; wine-12.0-rc2, ARM64 host, x86 games through FEX) |
| Wine (Hadron) | [Hadron 0.4.1](https://github.com/Broyojo/hadron/releases/tag/v0.4.1) (Wine 11.22, ARM64 host, FEX 2611.1, `FEX_DYNAMICL1CACHE=0`, `FEX_X87REDUCEDPRECISION=1`) |
| Wine (Sikarugir) | Sikarugir 11.0 r2 (`WS12WineSikarugir11.0_2` + `Template-1.0.31`; Wine 11.0, x86_64 under Rosetta 2, `SikarugirAppWine11=1`, `extescape-v1`) |
| dxmt9 | Development builds `v0.1.1-56-g13eb36db+` (release ThinLTO; Wine-builtin on Hadron, app-local on CrossOver Preview; Heaven also includes the `d3d9_vidmem_accounting.hpp` fix) and `v0.1.1-58-gfb619538+` (Sikarugir 11.0; Wine-builtin x86_64/x64/x86 release ThinLTO) |
| DXVK | `v3.2.1`, Sikarugir macOS `gplasync` build (`DXVK_ASYNC` unset) |
| KosmicKrisp | LunarG Vulkan SDK `1.4.370.0` (`KosmicKrisp 26.99.99`, `arm64`) on Hadron; Sikarugir `Template-1.0.31` (`Mesa 27.0.0-devel (git-738cc953de)`, reports `KosmicKrisp 26.99.99`, `x86_64`) on Sikarugir 11.0 (LunarG's macOS SDK ships `arm64`-only KosmicKrisp) |
| Presentation | VSync off |
| Wine sync | `WINEESYNC=0`; `WINEMSYNC=1` on Sikarugir 11.0 and for Street Fighter IV on Hadron (`0` elsewhere) |
| 3DMark06 resolution | 16:10 mode filter (`d3d9.forceAspectRatio=16:10`) |
| Call of Pripyat | D3D9 High, `renderer_r2.5`, `-max-threads 2`, `snd_targets 32`, `snd_efx off` |
| Unigine Heaven 4.0 | D3D9, High, `sound_app=null`, Phoronix 26-scene sweep |
| Cooldown | At least 60 seconds between runs, then all monitored sensors at 50 °C or less |

Other settings were left at their defaults, and shader caches were not
equalized between `dxmt9` and `DXVK / KosmicKrisp`. See the
[CrossOver Preview notes](docs/performance/baselines/baselines-crossover-preview-arm64-20261224.md),
[Hadron dxmt9 notes](docs/performance/baselines/baselines-hadron-arm64-20261225.md),
[Hadron DXVK / KosmicKrisp notes](docs/performance/baselines/baselines-hadron-dxvk-kosmickrisp-20261225.md),
[Sikarugir 11.0 notes](docs/performance/baselines/baselines-sikarugir11-x86_64-20261225.md),
and
[Sikarugir 11.0 DXVK / KosmicKrisp notes](docs/performance/baselines/baselines-sikarugir11-dxvk-kosmickrisp-20261225.md)
for artifact hashes, counters, and blocked-workload diagnostics.

## Requirements

- **Apple Silicon Mac running macOS 26 (Tahoe) or newer** — `dxmt9` targets
  **Metal 4** (`MTLGPUFamilyMetal4`) as its sole GPU runtime (Intel Macs and
  macOS 15 or older are unsupported).
- A Wine build whose `winemac.so` exports `_macdrv_functions` — dxmt9
attaches its `CAMetalLayer` through that interface. This is the main
compatibility constraint today:


| Wine runtime | Works? | Notes |
| --- | --- | --- |
| CrossOver Preview (ARM64) | Yes | Native ARM64 Wine + FEX WoW64; app-local lane works without modifying the app bundle (verified on 20261223 / 27.0.0.41531) |
| [Hadron](https://github.com/Broyojo/hadron) | Yes | Native ARM64 Wine (WoW64 / FEX / ARM64EC) |
| [Sikarugir](https://github.com/Sikarugir-App) engines | Yes | x86_64 Wine under Rosetta 2 (older Wine 9 engines need the Wine builtin lane) |
| Self-built Wine with the macdrv symbol-export patch | Yes | Reproducible-from-source path; see `specs/winemetal/requirements.md` §4 |
| Heroic / Gcenx Wine builds | No | `winemac.so` is stripped; dxmt9 cannot attach a layer |
| CrossOver (stable / 26) | No | WoW64 lacks `MemoryWineLoadUnixLibByName` and wrapper/bundle layout blocks unixlib staging |

The **app-local** lane also requires a Wine build that supports
`MemoryWineLoadUnixLibByName`. Otherwise use the
[builtin lane](docs/build.md#install-lane-1-wine-runtime-builtin).

## Installation

Download the archive matching your Wine host architecture from
[Releases](https://github.com/dfdgsdfg/dxmt9/releases):

- `dxmt9-<version>-arm64-wine.tar.gz` — Native ARM64 Wine (CrossOver Preview ARM64, Hadron, ARM64 / ARM64EC Wine)
- `dxmt9-<version>-x86_64-wine.tar.gz` — x86_64 Wine under Rosetta 2 (Sikarugir, self-built x86_64 Wine)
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

## Building from source

Toolchain setup, both deployment lanes, manual install layouts, and the
repository map are in [docs/build.md](docs/build.md). CI builds and
tests every push; releases are packaged by
[`.github/workflows/release.yml`](.github/workflows/release.yml).

## License

[GNU LGPL v2.1 or later](LICENSE)

Third-party subproject notices, optional external verification tools, design
attributions, and non-affiliation disclaimers are documented in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
