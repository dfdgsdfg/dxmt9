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
       ├─ shared UMA rings      lock-free shared command, upload, constant & query rings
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
- **Shared UMA rings.** Lock-free, cache-line-isolated shared
  command, upload, shader-constant, and query rings map directly into
  Apple Silicon UMA (`MTLStorageModeShared` / `MTLBuffer` GPU addresses) with monotonic 64-bit
  sequence waterlines, avoiding extra PE↔unix marshaling copies and per-call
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
- **Native 32-bit Direct3D 8.1 shim (`d3d8.dll`).** Ships an optional
  in-process `d3d8.dll` → `d3d9.dll` compatibility shim backed by Lean 4
  wrapper-cache and translation models in
  [`formal/lean/Dxmt9D3d8/`](formal/lean/Dxmt9D3d8/) and verified by a
  20-case x86 PE conformance suite.

## Performance

Measured on **2026-12-24–25** on Apple M1 using native **ARM64 Wine (FEX)**.
Each value comes from one run, so treat small differences as inconclusive. For
**x86_64 Wine (Rosetta 2)** benchmarks (CrossOver 26.3, CrossOver Preview
x86_64, Gcenx Wine 11.16, and Sikarugir 11.0), see
[docs/performance_x86_64.md](docs/performance_x86_64.md).

### 3DMark, Street Fighter IV, and Unigine Heaven

Average FPS from the 3DMark `.3dr` file, the Street Fighter IV result screen,
or the Unigine Heaven `log.html` Phoronix summary.

| Workload | Resolution | dxmt9 (CrossOver Preview ARM64) | DXVK / MoltenVK (CrossOver Preview) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 3DMark05 GT1 | 1024×768 | `145.73` | — | `98.82` | `86.77` |
| 3DMark05 GT2 | 1024×768 | `129.93` | — | `76.69` | `69.37` |
| 3DMark05 GT3 | 1024×768 | `251.29` | — | `194.40` | `114.73` |
| 3DMark06 GT1 | 1280×800 | `102.01` | — | `67.11` | `56.75` |
| 3DMark06 GT2 | 1280×800 | `112.51` | — | `73.42` | `62.60` |
| 3DMark06 HDR1 | 1280×800 | `173.42` | — | `146.12` | `40.88` |
| 3DMark06 HDR2 | 1280×800 | `131.52` | — | `80.76` | `46.08` |
| Street Fighter IV | 1280×800 | — | — | `256.75` | `13.31` |
| Unigine Heaven 4.0 (High) | 1280×720 | — | — | `75.40` | `45.87` |

The low DXVK / KosmicKrisp result in Street Fighter IV on Hadron 0.4.1
(`13.31 FPS`, `App: 7.38GB`, consistent with the 2026-12-16 run) also
reproduces on Sikarugir 11.0 under Rosetta 2 (see
[docs/performance_x86_64.md](docs/performance_x86_64.md)); the root cause is
unknown.

### S.T.A.L.K.E.R.: Call of Pripyat

Minimum / average / maximum FPS from the benchmark's `.result` file at
1280×720.

| Scene | dxmt9 (CrossOver Preview ARM64) | DXVK / MoltenVK (CrossOver Preview) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) |
| --- | ---: | ---: | ---: | ---: |
| Day | — | — | `59.64` / `121.20` / `180.84` | `65.52` / `88.06` / `99.45` |
| Night | — | — | `56.93` / `130.93` / `230.96` | `54.85` / `98.23` / `120.86` |
| Rain | — | — | `60.07` / `148.18` / `256.20` | `74.54` / `103.96` / `123.28` |
| Sunshafts | — | — | `51.83` / `114.47` / `160.27` | `57.39` / `79.34` / `90.33` |

Cells marked — on CrossOver Preview 20261223 (ARM64) reflect bundled
`DXVK / MoltenVK` (`cxaddon-1.10.3` / MoltenVK `0.2.2018`) failing Metal
shader compilation on macOS 27.0.1 on both ARM64 and x86_64, `Street Fighter
IV` stalling on the CAPCOM logo on both `dxmt9` and builtin `WineD3D` due to a
CrossOver Preview 20261223 WoW64/FEX `wow64.dll` stack overflow, and
`S.T.A.L.K.E.R.: Call of Pripyat` hitting the same `wow64.dll+0x1c2d4` stack
overflow pre-D3D9 (or livelocking on the loading screen in FEX
`_sigtramp`/`NtProtectVirtualMemory` under `FEX_SMCCHECKS=full`); `Unigine
Heaven` was not run on CrossOver Preview ARM64.

### Direct3D 8.1 Benchmarks (Native d3d8.dll → d3d9.dll)

Measured on **2026-12-28** on **CrossOver Preview 20261223 (ARM64 + FEX)**
and **Hadron 0.4.1 (ARM64 + FEX)** using `dxmt9` `v0.2.2-58-g4c89349e4`
(native 32-bit `d3d8.dll` → `d3d9.dll` shim, `DXMT9_D3D8_MODE=dxmt9`, zero GPU
or pipeline errors across all passing runs). On Hadron 0.4.1, the Vulkan
baseline uses **DXVK v3.2.1** (`x32/d3d8.dll` + `x32/d3d9.dll`) with **LunarG
KosmicKrisp 1.4.370.0** (`d3d9.presentInterval = 0`); on stock CrossOver
Preview ARM64, the Vulkan baseline uses bundled **DXVK cxaddon-1.10.3** +
**MoltenVK 0.2.2018** (`CX_GRAPHICS_BACKEND=dxvk`, `d3d9.presentInterval = 0`)
bridged via `dxwrapper D3d8to9` (since stock CrossOver Preview ships no
`d3d8.dll` in `lib/dxvk/`). For **x86_64 Wine (Rosetta 2)** comparisons
(CrossOver 26.3, Gcenx Wine 11.16, and Sikarugir 11.0), see
[docs/performance_x86_64.md](docs/performance_x86_64.md#direct3d-81-benchmarks-native-d3d8dll--d3d9dll).

| Workload | Resolution | Metric | dxmt9 (CrossOver Preview ARM64) | DXVK / MoltenVK (CrossOver Preview) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) |
| --- | ---: | --- | ---: | ---: | ---: | ---: |
| UT2003 Demo (Antalus Flyby) | 800×600 | `benchmark.log` avg FPS (`Score`) | — | — | `281.50` (`281.83`) | `194.17` (`201.20`)\* |
| Codecreatures Benchmark Pro | 1440×900 / 1024×768† | `usb.ccb` avg / max FPS | — | — | `171.3` / `247` (`2.28 ms` avg GPU) | `122.3` / `186` (`5.17 ms` HUD GPU) |
| X2: The Threat Rolling Demo | 1024×768 | Metal HUD FPS (`GPU` / `Metal 4`) | `219.20` (`1.20 ms` / `128.55 MB`)‡ | — | `225.51` (`1.24 ms` / `170.59 MB`)§ | `182.52` (`1.53 ms` / `286.65 MB`) |
| Final Fantasy XI Benchmark 3 | 1024×768 | Metal HUD FPS (`GPU` / `App`) | — | — | `57.42` (`2.24 ms` / `578.42 MB`)§ | `58.16` (`4.37 ms` / `830.94 MB`) |

\* DXVK exited `0` (`33.43 s`, `2,311` frames, full CSV written); `actual.png`
landed during cold shader compilation (`capture_delay_sec=5.0`).

† `dxmt9` rendered Codecreatures at `1440×900` (`73.9M` avg / `176.6M` max
polys/s, `17,529` frames, `111.74 s`, exit `0`), while DXVK ran at `1024×768`
(`45.5M` avg / `82.1M` max polys/s, `16,002` frames, `157.30 s`, exit `0`,
HUD `110.28 FPS`).

‡ On CrossOver Preview ARM64, `dxmt9` rendered `X2` cleanly (`App: 382.19 MB`,
`present_encoded=3,600`, `0.75 ms` avg GPU across `7,197` samples, zero GPU or
pipeline errors); logging stopped at `present_encoded=3,600` (`~25 s` elapsed)
before the bounded `150 s` timeout.

§ Run throughput (`present_encoded / process_elapsed_sec`, bounded timeout) on
`dxmt9` was `362.08` pres/s (`52,860` / `145.99 s`, `0.88 ms` avg GPU) for X2
and `51.92` pres/s (`4,200` / `80.90 s`, `0.91 ms` avg GPU) for FFXI.

Cells marked — on CrossOver Preview 20261223 (ARM64) reflect runtime or driver
failures on macOS 27.0.1:

- `dxmt9`: **UT2003** hits the same `wow64.dll+0x1c2d4` stack overflow
  (`0x6f793c4fc2d4`) right after loading `winemac.drv`/`uxtheme.dll` (pre-D3D9);
  **Codecreatures** exits `53` because CrossOver Preview cannot map the
  unaligned `.sdata` shared section in `SHW32.DLL` (`c000007b`); **FFXI** hits
  `wow64.dll+0x1c2d4` (`0x6f2b7fe4c2d4`) after the first `Clear` (zero frames
  presented).
- `DXVK / MoltenVK` (bundled `cxaddon-1.10.3-1-25-g737aacd` + `MoltenVK
  0.2.2018` via `dxwrapper D3d8to9`): **UT2003** renders a black screen with 126
  failed pipelines / 312 MoltenVK shader-compile errors (`cannot reserve
  'buffer'/'texture' resource location at index 0`, no `benchmark.log`);
  **Codecreatures** hits the same `SHW32.DLL` `.sdata` mapping failure
  (`c000007b`, `rc=53`); **X2** renders a solid yellow frame (6 failed pipelines
  / 6 MoltenVK shader-compile errors: `cannot reserve 'buffer' resource location
  at index 0`); **FFXI** renders a solid white frame (`mean_luma=255.0`, 1
  MoltenVK shader-compile error plus `wow64.dll+0x1c2d4` at `0x6f24e1e5c2d4`).
  A separate probe with `DXVK v3.2.1` (`x32/d3d8.dll` + `x32/d3d9.dll`) also
  failed on stock `MoltenVK 0.2.2018` (`Vulkan 1.2.290` skipped: `Device does
  not support Vulkan 1.3`, `No adapters found` on `X2`; pre-D3D9
  `wow64.dll+0x1c2d4` on `UT2003`).

`FFXiWinBench.exe` enforces an internal 60 FPS `Sleep` / `NtDelayExecution`
frame pacer; in a 10 s Instruments Time Profiler trace on Hadron 0.4.1, the
main thread was active for only `35.8%` of the window and the Metal encode
worker for `15.6%`.

### Provenance

| Item | Version or setting |
| --- | --- |
| Machine | MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1 |
| Wine (CrossOver Preview ARM64) | CrossOver Preview 20261223 (27.0.0.41531; `wine-12.0-rc2-8967-ga92c2647f93`, ARM64 host, x86 games through FEX, `legacy-macdrv-symbols`) |
| Wine (Hadron) | [Hadron 0.4.1](https://github.com/Broyojo/hadron/releases/tag/v0.4.1) (Wine 11.22, ARM64 host, FEX 2611.1, `FEX_DYNAMICL1CACHE=0`, `FEX_X87REDUCEDPRECISION=1`) |
| dxmt9 | `v0.1.1-56-g13eb36db+` (release ThinLTO; Hadron Wine-builtin & CrossOver Preview ARM64 app-local; Heaven includes `d3d9_vidmem_accounting.hpp` fix) |
| dxmt9 (D3D8.1) | `v0.2.2-58-g4c89349e4` (measured `2026-12-28`, `DXMT9_D3D8_MODE=dxmt9`, `DXMT9_ASYNC_PRESENT=0`, `MTL_HUD_ENABLED=1`, `perf` profile, `RetinaMode=N`, single run each; CrossOver Preview ARM64 uses app-local `build-win32-x86` + `build-arm64-builtin`, `CX_COMPATDB_DISABLED=1`, `WINEESYNC=0`, `WINEMSYNC=0`; Hadron DXVK baseline uses `DXVK v3.2.1` `x32/d3d8.dll` + `x32/d3d9.dll` with `LunarG KosmicKrisp 1.4.370.0` `arm64`, `d3d9.presentInterval = 0`; CrossOver Preview VK baseline uses bundled `DXVK cxaddon-1.10.3-1-25-g737aacd` + `MoltenVK 0.2.2018` via `dxwrapper D3d8to9`, `CX_GRAPHICS_BACKEND=dxvk`, `d3d9.presentInterval = 0`) |
| DXVK | `v3.2.1`, Sikarugir macOS `gplasync` build (`DXVK_ASYNC` unset) |
| KosmicKrisp | LunarG Vulkan SDK `1.4.370.0` (`KosmicKrisp 26.99.99`, `arm64`) on Hadron |
| Presentation | VSync off |
| Wine sync | `WINEESYNC=0`; `WINEMSYNC=1` for Street Fighter IV on Hadron (`0` elsewhere) |
| 3DMark06 resolution | 16:10 mode filter (`d3d9.forceAspectRatio=16:10`) |
| Call of Pripyat | D3D9 High, `renderer_r2.5`, `-max-threads 2`, `snd_targets 32`, `snd_efx off` |
| Unigine Heaven 4.0 | D3D9, High, `sound_app=null`, Phoronix 26-scene sweep |
| Cooldown | At least 60 seconds between runs, then all monitored sensors at 50 °C or less |

Other settings were left at their defaults, and shader caches were not
equalized between `dxmt9` and `DXVK / KosmicKrisp`.

## Requirements

- **Apple Silicon Mac running macOS 26 (Tahoe) or newer** — `dxmt9` targets
  **Metal 4** (`MTLGPUFamilyMetal4`) as its sole GPU runtime (Intel Macs and
  macOS 15 or older are unsupported).
- dxmt9 prefers `ExtEscape`, `_macdrv_functions`, or flat `macdrv` exports
  when a Wine build provides them, and automatically falls back to its
  zero-config `winehq-owned-layer` AppKit/Objective-C `WineWindow` path on
  stripped upstream WineHQ / Heroic / Gcenx builds (no `winemac.so` patch
  required).

| Wine runtime | Works? | Notes |
| --- | --- | --- |
| CrossOver Preview (27 / ARM64 & Rosetta x86_64) | Yes | Verified on `20261223` (`27.0.0.41531`); app-local drop-in works zero-config on ARM64 (WoW64 x86 / ARM64EC) and Rosetta x86_64 without modifying the app bundle |
| [Hadron](https://github.com/Broyojo/hadron) | Yes | Native ARM64 Wine (WoW64 / FEX / ARM64EC) |
| [Sikarugir](https://github.com/Sikarugir-App) engines | Yes | x86_64 Wine under Rosetta 2 (older Wine 9 engines need the Wine builtin lane) |
| Heroic / Gcenx / stock WineHQ builds | Yes | Stripped `winemac.so` works via the zero-config `winehq-owned-layer` fallback (app-local x64 & x86 verified on unmodified Gcenx `Wine-Staging-macOS-latest-DXMT` `wine-11.16`) |
| Self-built Wine with the macdrv symbol-export patch | Yes | Reproducible-from-source path; see `specs/winemetal/requirements.md` §4 |
| CrossOver (stable / 26.x) | Yes (`--crossover` overlay) | Verified on `26.3` (`26.3.0.39832`); app-local drop-in is blocked (`ntdll.so` rejects `MemoryWineLoadUnixLibByName`), so use `./install.sh --crossover "<BottleName>"` for a non-destructive `CX_ROOT` bottle overlay that leaves `CrossOver.app` unmodified |

The **app-local** lane also requires a Wine build that supports
`MemoryWineLoadUnixLibByName`. Otherwise use the
[builtin lane](docs/build.md#install-lane-1-wine-runtime-builtin).

## Installation

Download the archive matching your Wine host architecture from
[Releases](https://github.com/dfdgsdfg/dxmt9/releases):

- `dxmt9-<version>-arm64-wine.tar.gz` — Native ARM64 Wine (CrossOver Preview ARM64, Hadron, ARM64 / ARM64EC Wine)
- `dxmt9-<version>-x86_64-wine.tar.gz` — x86_64 Wine under Rosetta 2 (Heroic / Gcenx / stock WineHQ, Sikarugir, CrossOver 26.x via `--crossover`, self-built x86_64 Wine)
- `dxmt9-app-local-<version>.tar.gz` — All-in-one universal bundle (both unix providers + universal Mach-O + all PE architectures)

Extract the archive and run the bundled installer:

```sh
./install.sh "/path/to/game" --arch auto --backup
```

For 64-bit games on native ARM64 Wine, pass `--wine-arch arm64` to install
the ARM64X / ARM64EC PE DLLs. For 32-bit games, `pe/x86/d3d8.dll` (the native
Direct3D 8.1 shim delegating to `d3d9.dll`) is installed automatically
alongside `d3d9.dll`; pass `--d3d8 off` to keep an existing third-party
`d3d8.dll` wrapper or mod.

Or copy manually (for example, a 32-bit D3D8/D3D9 game on ARM64 Wine):

```sh
GAME_DIR="/path/to/game"
cp pe/x86/d3d8.dll pe/x86/d3d9.dll pe/x86/winemetal_dxmt9.dll pe/x86/libc++.dll pe/x86/libunwind.dll "$GAME_DIR/"
cp unix/aarch64-unix/winemetal_dxmt9.so "$GAME_DIR/"
```

(Omit `d3d8.dll` for D3D9-only installs. On x86_64 Wine, copy
`unix/x86_64-unix/winemetal_dxmt9.so` and either `pe/x86/` for 32-bit games or
`pe/x64/` for 64-bit games.)

Then run the game through Wine as usual. Wine's default DLL search loads
`d3d8.dll` / `d3d9.dll` next to the executable; if your launcher forces an
override, use native-first:

```sh
WINEDLLOVERRIDES="d3d8,d3d9=n,b"
```

(Or `WINEDLLOVERRIDES="d3d9=n,b"` for D3D9-only games.) Do not use `d3d8=b` or
`d3d9=b` — it bypasses the app-local DLLs entirely.

### CrossOver (stable / 26.x) bottle overlay

Unmodified CrossOver 26.x rejects app-local `MemoryWineLoadUnixLibByName`,
so `install.sh` provides a non-destructive bottle overlay (inspired by
[Mullion](https://github.com/dttdrv/mullion)) that leaves `CrossOver.app`
untouched and sets `"CX_ROOT"` in the bottle's `cxbottle.conf` (builtin
`i386-windows/d3d8.dll` is overlaid automatically when present; pass
`--d3d8 off` to skip it):

```sh
./install.sh --crossover "<BottleName>"
```

To remove the overlay and restore `cxbottle.conf` and system DLL backups:

```sh
./install.sh --crossover "<BottleName>" --uninstall
```

### Verifying installation

Launch the game with Metal HUD or `Info`-level logging to confirm Wine loaded
`dxmt9` instead of falling back to WineD3D:

```sh
MTL_HUD_ENABLED=1 DXMT9_LOG_LEVEL=Info
```

### Uninstalling (app-local)

Run `./install.sh "/path/to/game" --uninstall` to remove dxmt9-owned files
(`d3d9.dll`, `winemetal_dxmt9.dll`, `winemetal_dxmt9.so`, `libc++.dll`,
`libunwind.dll`, and dxmt9-owned `d3d8.dll`) and restore any `.dxmt9-bak`
backups. Foreign/third-party `d3d8.dll` files without a backup are preserved.

## Configuration & Troubleshooting

- **Configuration**: Copy `dxmt9.conf` next to the game executable or pass
  `DXMT9_CONFIG="d3d9.presentInterval=0; d3d9.maxFrameRate=60"`; 32-bit
  Direct3D 8.1 titles read the exact same knobs via `d3d9.dll`. See
  [docs/configuration.md](docs/configuration.md).
- **Shader cache cleanup**: Run `./install.sh --clear-cache` (or launch once
  with `DXMT9_CLEAR_SHADER_CACHE=1`).
- **Troubleshooting**: Covers WineD3D fallback, Gatekeeper quarantine, ARM64
  FEX tuning, `dxwrapper` conflicts, missing `libc++.dll`/`dsound.dll`, and
  CrossOver Preview ARM64 D3D8 runtime caveats. See
  [docs/troubleshooting.md](docs/troubleshooting.md).

## Building from source

Toolchain setup, both deployment lanes, manual install layouts, and the
repository map are in [docs/build.md](docs/build.md). CI builds and
tests every push; releases are packaged by
[`.github/workflows/release.yml`](.github/workflows/release.yml).

## Credits & Acknowledgments

dxmt9 is an independent clean-room implementation (not forked from or
affiliated with DXMT, DXVK, or Wine), but it stands squarely on the shoulders
of years of open-source graphics, emulation, and formal-methods work across
the Wine and Apple Silicon communities:

- **[DXMT](https://github.com/3Shain/dxmt)** (Feifan He / 3Shain and
  CodeWeavers) — for pioneering direct Direct3D-to-Metal translation under
  Wine on Apple Silicon, demonstrating the `winemetal` PE/unixlib bridge
  model and direct AIR emission, and defining the D3D11 ↔ D3D9Ex
  shared-texture interop layout (`SharedResourceData`) that dxmt9 targets.
- **[DXVK](https://github.com/doitsujin/dxvk)** and the original **D9VK**
  work (Philip Rebohle, Joshua Ashton, Robin Kertels, Jeffrey Ellison, and
  contributors) — for setting the standard for D3D9 compatibility engineering,
  drop-in `d3d9.dll` ergonomics, `d3d9.*` configuration conventions, and the
  per-application compatibility profile catalog referenced by dxmt9.
- **[Wine](https://www.winehq.org)**, **WineD3D**, and **`winemac.drv`**
  (WineHQ, CodeWeavers, and contributors) — for the Windows compatibility
  layer, PE/unixlib ABI, macOS windowing integration, and the D3D9
  conformance suite used as our behavioral oracle.
- **[HedgehogWSI](https://github.com/masterhej/HedgehogWSI)** (Aleksandr
  Oreshkin / `@masterhej`) — for the architectural inspiration behind dxmt9's
  opt-in decoupled asynchronous presenter (`dxmt9.asyncPresent`) and
  closed-loop low-latency VSync JIT pacer (`dxmt9.lowLatencyPacer`).
- **[applegpu](https://github.com/dougallj/applegpu)** (Dougall Johnson) —
  for documenting the Apple Silicon AGX GPU ISA and providing the offline
  disassembler used in our shader codegen audits (`subprojects/applegpu`).
- **[Perfetto](https://github.com/google/perfetto)** (Google / Android Open
  Source Project) — for the in-engine timeline tracing SDK
  (`subprojects/perfetto`).

Thanks also to the broader Apple Silicon Wine, emulation, compiler, and
verification ecosystems that make running and verifying dxmt9 possible:
**[Sikarugir](https://github.com/Sikarugir-App)**,
**[Gcenx](https://github.com/Gcenx)**,
**[CrossOver](https://www.codeweavers.com/crossover)** (CodeWeavers),
**[FEX](https://github.com/FEX-Emu/FEX)**,
**[llvm-mingw](https://github.com/mstorsjo/llvm-mingw)** (Martin Storsjö),
**[Mesa / KosmicKrisp](https://gitlab.freedesktop.org/mesa/mesa)**,
**[MoltenVK](https://github.com/KhronosGroup/MoltenVK)**,
**[Lean 4](https://github.com/leanprover/lean4)**,
**[TLA+ / TLC / TLAPS](https://github.com/tlaplus/tlaplus)**,
**[GenMC](https://github.com/MPI-SWS/genmc)** (MPI-SWS), Microsoft's
Direct3D 9 documentation, and Apple's Metal documentation.

### Agentic coding

dxmt9 was developed heavily with agentic coding workflows. Early prototypes
and partial implementations used OpenAI and Anthropic models, though most of
that early work remained experimental. The large-scale codebase development
was carried out primarily with Neon, while Opus, Neon, and Astra (among
others) were used for adversarial review and debugging.

## License

[GNU LGPL v2.1 or later](LICENSE)

Third-party subproject notices, optional external verification tools, design
attributions, and non-affiliation disclaimers are documented in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
