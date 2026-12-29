# ARM64 Wine (FEX) Performance

Measured on **2026-12-29** (`dxmt9` `v0.2.2-70-gf928d7b22`, release ThinLTO,
default async present for uncapped `ImmediateUnlocked` presents) and
**2026-12-24–28** (`DXVK` baselines) on Apple M1 using native **ARM64 Wine
(FEX)**. Each value comes from one run, so treat small differences as
inconclusive. For **x86_64 Wine (Rosetta 2)** benchmarks (CrossOver 26.3,
CrossOver Preview x86_64, Gcenx Wine 11.16, and Sikarugir 11.0), see
[performance_x86_64.md](performance_x86_64.md).

## 3DMark, Street Fighter IV, and Unigine Heaven

Average FPS from the 3DMark `.3dr` file, the Street Fighter IV result screen,
or the Unigine Heaven `log.html` Phoronix summary.

| Workload | Resolution | dxmt9 (CrossOver Preview ARM64) | DXVK / MoltenVK (CrossOver Preview) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 3DMark05 GT1 | 1024×768 | `142.99` | — | `97.37`\* | `86.77` |
| 3DMark05 GT2 | 1024×768 | `131.46` | — | `75.56`\* | `69.37` |
| 3DMark05 GT3 | 1024×768 | `275.42` | — | `192.87` | `114.73` |
| 3DMark06 GT1 | 1280×800 | `102.31` | — | `68.19` | `56.75` |
| 3DMark06 GT2 | 1280×800 | `115.11` | — | `73.82` | `62.60` |
| 3DMark06 HDR1 | 1280×800 | `178.26` | — | `160.77` | `40.88` |
| 3DMark06 HDR2 | 1280×800 | `131.49` | — | `81.71` | `46.08` |
| Street Fighter IV | 1280×800 | — | — | `314.44`† | `13.31` |
| Unigine Heaven 4.0 (High) | 1280×720 | — | — | `86.70`‡ | `45.87` |

\* On Hadron 0.4.1, `3DMark05 GT1` (`97.371` FPS) and `GT2` (`75.561` FPS)
exited `0` and saved valid `.3dr` archives (`status=0`, `1024×768`, zero
GPU/pipeline errors, zero skipped presents); the screenshot hook missed the
onscreen `3DMark05` window title at capture time.

On Hadron 0.4.1, `3DMark06 GT1` / `GT2` / `HDR1` / `HDR2`, `Street Fighter IV`,
and `Unigine Heaven 4.0` were re-measured on **2026-12-30** (`v0.2.2-90`,
commit `3e5df34a0`, default-ON `DXMT9_PP_FP16=1`, `Async+DSync 60 Hz` with
composited deadline-miss fix `d5a39b4fd`, `perf` profile, `FEX_DYNAMICL1CACHE=0`,
zero GPU/pipeline errors, zero skipped presents). `3DMark06` `.3dr` results were
`68.186` / `73.815` / `160.768` / `81.711` FPS (`HDR2` hit the catalogue
allowed timeout after saving a valid `.3dr`), with
`async_present_hitch_compositor_miss = 14 / 8 / 5 / 7`,
`cold_compile_count_after_warm = 47 / 0 / 83 / 9`, and `milestone_save=1` each
(prior `f928d7b22` baselines: `66.07` / `73.10` / `147.54` / `80.15` FPS).

† `SCORE: 30854`, `RANK: A`, `314.44` FPS on the result screen (`actual.png`,
`2026-12-30`, commit `3e5df34a0`, default-ON `DXMT9_PP_FP16=1`,
`Async+DSync 60 Hz` with `d5a39b4fd`, `cold=94`, `milestone_save=2`,
`async_present_hitch_compositor_miss=25` / `38,099` presents, zero GPU/pipeline
errors; prior `f928d7b22` measured `261.86` FPS / `SCORE: 26521`).

‡ Official Phoronix summary from `heaven_log.html` (`86.6964` FPS, `22,595`
frames in `260.622 s`, `2026-12-30`, commit `3e5df34a0`, default-ON
`DXMT9_PP_FP16=1`, `Async+DSync 60 Hz` with `d5a39b4fd`, `perf` profile,
`gpu p50/p95/p99/max = 10.57 / 10.97 / 12.33 / 22.78 ms`, `cold=34`,
`milestone_save=1`, `command_buffers=23,612`,
`async_present_hitch_compositor_miss=14`, zero GPU errors / zero skipped
presents). Prior runs measured `85.8645` FPS (`22,379` frames, `495f1e6d5`),
`81.09` / `78.19` FPS (`f928d7b22`, `asyncPresentDisplaySync=False`), and
`75.29` / `76.52` FPS (`e6f259e6f` Sync).

The low DXVK / KosmicKrisp result in Street Fighter IV on Hadron 0.4.1
(`13.31 FPS`, `App: 7.38GB`, consistent with the 2026-12-16 run) also
reproduces on Sikarugir 11.0 under Rosetta 2 (see
[performance_x86_64.md](performance_x86_64.md)); the root cause is unknown.

## S.T.A.L.K.E.R.: Call of Pripyat

Minimum / average / maximum FPS from the benchmark's `.result` file at
1280×720.

| Scene | dxmt9 (CrossOver Preview ARM64) | DXVK / MoltenVK (CrossOver Preview) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) |
| --- | ---: | ---: | ---: | ---: |
| Day | — | — | `63.61` / `137.55` / `226.16`¶ | `65.52` / `88.06` / `99.45` |
| Night | — | — | `63.14` / `135.35` / `240.67` | `54.85` / `98.23` / `120.86` |
| Rain | — | — | `72.70` / `164.47` / `317.54` | `74.54` / `103.96` / `123.28` |
| Sunshafts | — | — | `56.51` / `114.20` / `162.29` | `57.39` / `79.34` / `90.33` |

¶ Measured on **2026-12-30** (commit `3e5df34a0`, default-ON `DXMT9_PP_FP16=1`,
`Async+DSync 60 Hz` with `presentedTime` deadline scheduling and composited
offset fix `d5a39b4fd`, `perf` profile, warm `3.83 MB` archive): `63.61` /
`137.55` / `226.16` FPS in `daybenchmark.result` (raw `p50 146.60` FPS across
`16,149` samples, `16,238` presents, `5.365 ms` GPU CB/present,
`async_present_hitch_compositor_miss=5`, zero GPU/pipeline errors). Prior
`f928d7b22` baseline (`DXMT9_PP_FP16=0`) measured `66.74` / `125.75` /
`180.90` FPS.

Cells marked — on CrossOver Preview 20261223 (ARM64) reflect bundled
`DXVK / MoltenVK` (`cxaddon-1.10.3` / MoltenVK `0.2.2018`) failing Metal
shader compilation on macOS 27.0.1 on both ARM64 and x86_64, `Street Fighter
IV` stalling on the CAPCOM logo on both `dxmt9` and builtin `WineD3D` due to a
CrossOver Preview 20261223 WoW64/FEX `wow64.dll` stack overflow, and
`S.T.A.L.K.E.R.: Call of Pripyat` hitting the same `wow64.dll+0x1c2d4` stack
overflow pre-D3D9 (or livelocking on the loading screen in FEX
`_sigtramp`/`NtProtectVirtualMemory` under `FEX_SMCCHECKS=full`); `Unigine
Heaven` was not run on CrossOver Preview ARM64.

## Direct3D 8.1 Benchmarks (Native d3d8.dll → d3d9.dll)

`dxmt9` numbers measured on **2026-12-29** on **CrossOver Preview 20261223
(ARM64 + FEX)** and **Hadron 0.4.1 (ARM64 + FEX)** using `dxmt9`
`v0.2.2-70-gf928d7b22` (native 32-bit `d3d8.dll` → `d3d9.dll` shim,
`DXMT9_D3D8_MODE=dxmt9`, default async present, zero GPU/pipeline errors and
zero skipped presents across all runs). On
Hadron 0.4.1, the Vulkan baseline (**2026-12-28**) uses **DXVK v3.2.1**
(`x32/d3d8.dll` + `x32/d3d9.dll`) with **LunarG KosmicKrisp 1.4.370.0**
(`d3d9.presentInterval = 0`); on stock CrossOver Preview ARM64, the Vulkan
baseline uses bundled **DXVK cxaddon-1.10.3** + **MoltenVK 0.2.2018**
(`CX_GRAPHICS_BACKEND=dxvk`, `d3d9.presentInterval = 0`) bridged via
`dxwrapper D3d8to9` (since stock CrossOver Preview ships no `d3d8.dll` in
`lib/dxvk/`). For **x86_64 Wine (Rosetta 2)** comparisons (CrossOver 26.3,
Gcenx Wine 11.16, and Sikarugir 11.0), see
[performance_x86_64.md](performance_x86_64.md#direct3d-81-benchmarks-native-d3d8dll--d3d9dll).

| Workload | Resolution | Metric | dxmt9 (CrossOver Preview ARM64) | DXVK / MoltenVK (CrossOver Preview) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) |
| --- | ---: | --- | ---: | ---: | ---: | ---: |
| UT2003 Demo (Antalus Flyby) | 800×600 | `benchmark.log` avg FPS (`Score`) | — | — | `413.18` (`413.34`)‖ | `194.17` (`201.20`)\* |
| Codecreatures Benchmark Pro | 1440×900 / 1024×768† | `usb.ccb` avg / max FPS | — | — | `178.1` / `263` (`3.58 ms` avg GPU) | `122.3` / `186` (`5.17 ms` HUD GPU) |
| X2: The Threat Rolling Demo | 1024×768 | Metal HUD FPS (`GPU` / `Metal 4`) | `194.54` (`2.03 ms` / `132.24 MB`)‡ | — | `193.55` (`1.47 ms` / `186.48 MB`)§ | `182.52` (`1.53 ms` / `286.65 MB`) |
| Final Fantasy XI Benchmark 3 | 1024×768 | Metal HUD FPS (`GPU` / `App`) | — | — | `57.81` (`2.66 ms` / `571.77 MB`)§ | `58.16` (`4.37 ms` / `830.94 MB`) |

‖ From `avgfps-2026-12-29-20-36-34.log` (`3.67` / `413.18` / `2716.78` FPS,
`2,311` presents in `12.96 s`, exit `0`, zero GPU/pipeline errors, zero
skipped presents, clean in-game `actual.png` at `capture_delay_sec=10.0`,
HUD `185.39 FPS`).

\* DXVK exited `0` (`33.43 s`, `2,311` frames, full CSV written); `actual.png`
landed during cold shader compilation (`capture_delay_sec=5.0`).

† `dxmt9` rendered Codecreatures at `1440×900` (`75.6M` avg / `178.6M` max
polys/s, `19,442` frames in `usb.ccb`, `19,726` presents in `118.43 s`,
exit `0`), while DXVK ran at `1024×768` (`45.5M` avg / `82.1M` max polys/s,
`16,002` frames, `157.30 s`, exit `0`, HUD `110.28 FPS`).

‡ On CrossOver Preview ARM64, `dxmt9` rendered `20,280` frames (`4.12×` the
earlier `e6f259e6f` Sync run's `4,920` frames) with `0.31 ms` median /
`0.40 ms` avg GPU across `20,280` samples (`App: 349.78 MB`, zero skips, zero
slow acquire waits, zero GPU/pipeline errors) before stalling in the same
intro-to-demo transition and exiting at the `150 s` timeout (`175.60 s`
elapsed). Because async progressed faster, `+25 s` `actual.png` captured the
Sun-Tzu quote screen past the title logo.

§ Run throughput (`present_encoded / process_elapsed_sec`, bounded timeout) on
`dxmt9` was `600.86` pres/s (`87,660` / `145.89 s`, `0.78 ms` median /
`0.99 ms` avg GPU, `skip=0`) for X2 and `52.05` pres/s (`4,200` / `80.69 s`,
`0.96 ms` avg GPU, `skip=0`) for FFXI.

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

## Provenance

| Item | Version or setting |
| --- | --- |
| Machine | MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1 |
| Wine (CrossOver Preview ARM64) | CrossOver Preview 20261223 (27.0.0.41531; `wine-12.0-rc2-8967-ga92c2647f93`, ARM64 host, x86 games through FEX, `legacy-macdrv-symbols`) |
| Wine (Hadron) | [Hadron 0.4.1](https://github.com/Broyojo/hadron/releases/tag/v0.4.1) (Wine 11.22, ARM64 host, FEX 2611.1, `FEX_DYNAMICL1CACHE=0`, `FEX_X87REDUCEDPRECISION=1`) |
| dxmt9 | `v0.2.2-70-gf928d7b22` (measured `2026-12-29`, release ThinLTO; Hadron Wine-builtin & CrossOver Preview ARM64 app-local; default `DXMT9_ASYNC_PRESENT=1`, `RetinaMode=N`) |
| dxmt9 (D3D8.1) | `v0.2.2-70-gf928d7b22` (measured `2026-12-29`, `DXMT9_D3D8_MODE=dxmt9`, default `DXMT9_ASYNC_PRESENT=1`, `MTL_HUD_ENABLED=1`, `perf` profile, `RetinaMode=N`, single run each; CrossOver Preview ARM64 uses app-local `build-win32-x86` + ad-hoc signed `build-arm64-builtin`, `CX_COMPATDB_DISABLED=1`, `WINEESYNC=0`, `WINEMSYNC=0`; Hadron DXVK baseline from `2026-12-28` uses `DXVK v3.2.1` `x32/d3d8.dll` + `x32/d3d9.dll` with `LunarG KosmicKrisp 1.4.370.0` `arm64`, `d3d9.presentInterval = 0`; CrossOver Preview VK baseline uses bundled `DXVK cxaddon-1.10.3-1-25-g737aacd` + `MoltenVK 0.2.2018` via `dxwrapper D3d8to9`, `CX_GRAPHICS_BACKEND=dxvk`, `d3d9.presentInterval = 0`) |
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
