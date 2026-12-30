# ARM64 Wine (FEX) Performance

Measured on **2026-12-30** (`dxmt9` `v0.2.2-90`, commit `3e5df34a0`, release
ThinLTO, default-ON `DXMT9_PP_FP16=1`, default `Async+DSync 60 Hz` with
`presentedTime` deadline scheduling and composited offset fix `d5a39b4fd`) and
**2026-12-24–28** (`DXVK` baselines) on Apple M1 using native **ARM64 Wine
(FEX)**. Each value comes from one run, so treat small differences as
inconclusive. For **x86_64 Wine (Rosetta 2)** benchmarks (CrossOver 26.3 and Gcenx Wine 11.16), see
[performance_x86_64.md](performance_x86_64.md).

## 3DMark, Street Fighter IV, and Unigine Heaven

Average FPS from the 3DMark `.3dr` file, the Street Fighter IV result screen,
or the Unigine Heaven `log.html` Phoronix summary.

| Workload | Resolution | dxmt9 (CrossOver Preview ARM64) | DXVK / MoltenVK (CrossOver Preview) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 3DMark05 GT1 | 1024×768 | `158.73` | — | `101.19` | `86.77` |
| 3DMark05 GT2 | 1024×768 | `137.56` | — | `77.73` | `69.37` |
| 3DMark05 GT3 | 1024×768 | `320.46` | — | `214.68` | `114.73` |
| 3DMark06 GT1 | 1280×800 | `111.05` | — | `68.19` | `56.75` |
| 3DMark06 GT2 | 1280×800 | `123.71` | — | `73.82` | `62.60` |
| 3DMark06 HDR1 | 1280×800 | `209.16` | — | `160.77` | `40.88` |
| 3DMark06 HDR2 | 1280×800 | `140.53` | — | `81.71` | `46.08` |
| Street Fighter IV | 1280×800 | — | — | `314.44`† | `13.31` |
| Unigine Heaven 4.0 (High) | 1280×720 | — | — | `86.70`‡ | `45.87` |

All populated `dxmt9` rows were measured on **2026-12-30** (`v0.2.2-90`,
commit `3e5df34a0`, default-ON `DXMT9_PP_FP16=1`, `Async+DSync 60 Hz` with
composited deadline-miss fix `d5a39b4fd`, `perf` profile, zero GPU/pipeline
errors, zero skipped presents; `FEX_DYNAMICL1CACHE=0` on Hadron 0.4.1).

- **Hadron 0.4.1**: `3DMark05` `.3dr` results were `101.189` / `77.726` /
  `214.677` FPS (`comp_miss=8 / 11 / 2`, `cold=52 / 1 / 37`,
  `milestone_save=1` each, clean `actual.png`; prior `f928d7b22`: `97.37` /
  `75.56` / `192.87` FPS). `3DMark06` `.3dr` results were `68.186` / `73.815` /
  `160.768` / `81.711` FPS (`HDR2` hit the catalogue timeout after saving a
  valid `.3dr`; `comp_miss=14 / 8 / 5 / 7`, `cold=47 / 0 / 83 / 9`,
  `milestone_save=1` each; prior `f928d7b22`: `66.07` / `73.10` / `147.54` /
  `80.15` FPS).
- **CrossOver Preview 20261223 (ARM64)**: `3DMark05` `.3dr` results were
  `158.734` / `137.558` / `320.458` FPS (`comp_miss=1 / 5 / 2`,
  `cold=47 / 0 / 37`, `milestone_save=1` each; prior `f928d7b22`: `142.99` /
  `131.46` / `275.42` FPS). `3DMark06` `.3dr` results were `111.054` /
  `123.714` / `209.156` / `140.531` FPS (`comp_miss=6 / 4 / 1 / 2`,
  `cold=43 / 0 / 83 / 9`, `milestone_save=1` each; prior `f928d7b22`: `102.31` /
  `115.11` / `178.26` / `131.49` FPS). `05-gt3` and `06-hdr1` captures visually
  verified clean (`FPS: 345` and `FPS: 265`).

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
| Night | — | — | `54.62` / `144.56` / `317.94`¶ | `54.85` / `98.23` / `120.86` |
| Rain | — | — | `77.16` / `172.62` / `342.58`¶ | `74.54` / `103.96` / `123.28` |
| Sunshafts | — | — | `58.31` / `130.59` / `206.32`¶ | `57.39` / `79.34` / `90.33` |

¶ All four Call of Pripyat scenes were measured on **2026-12-30** (`v0.2.2-90`,
commit `3e5df34a0`, default-ON `DXMT9_PP_FP16=1`, `Async+DSync 60 Hz` with
`presentedTime` deadline scheduling and composited offset fix `d5a39b4fd`,
`perf` profile, `FEX_DYNAMICL1CACHE=0`, zero GPU/pipeline errors, zero skipped
presents, `milestone_save=1` each): `Day` (`16,238` presents, `comp_miss=5`,
warm `3.83 MB` archive; prior `f928d7b22` `66.74` / `125.75` / `180.90`),
`Night` (`16,982` frames, `comp_miss=6`, `cold=21`, `gpu_p50=3.926 ms`; prior
`63.14` / `135.35` / `240.67`), `Rain` (`20,272` frames, `comp_miss=4`,
`cold=17`, `gpu_p50=3.728 ms`; prior `72.70` / `164.47` / `317.54`), and
`Sunshafts` (`15,328` frames, `comp_miss=6`, `cold=16`, `gpu_p50=4.120 ms`;
prior `56.51` / `114.20` / `162.29`).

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

`dxmt9` numbers measured on **2026-12-30** on **CrossOver Preview 20261223
(ARM64 + FEX)** and **Hadron 0.4.1 (ARM64 + FEX)** using `dxmt9` `v0.2.2-90`
(commit `3e5df34a0`, native 32-bit `d3d8.dll` → `d3d9.dll` shim,
`DXMT9_D3D8_MODE=dxmt9`, default-ON `DXMT9_PP_FP16=1`, default
`Async+DSync 60 Hz` with `d5a39b4fd`, zero GPU/pipeline errors and zero skipped
presents across all runs). Under `Async+DSync 60 Hz`, the top Metal HUD `FPS`
line reports display scanout (`~60 Hz`), while Custom Metrics **`Actual FPS`**
reports the unlocked render rate. On
Hadron 0.4.1, the Vulkan baseline (**2026-12-28**) uses **DXVK v3.2.1**
(`x32/d3d8.dll` + `x32/d3d9.dll`) with **LunarG KosmicKrisp 1.4.370.0**
(`d3d9.presentInterval = 0`); on stock CrossOver Preview ARM64, the Vulkan
baseline uses bundled **DXVK cxaddon-1.10.3** + **MoltenVK 0.2.2018**
(`CX_GRAPHICS_BACKEND=dxvk`, `d3d9.presentInterval = 0`) bridged via
`dxwrapper D3d8to9` (since stock CrossOver Preview ships no `d3d8.dll` in
`lib/dxvk/`). For **x86_64 Wine (Rosetta 2)** comparisons (CrossOver 26.3 and Gcenx Wine
11.16), see
[performance_x86_64.md](performance_x86_64.md#direct3d-81-benchmarks-native-d3d8dll--d3d9dll).

| Workload | Resolution | Metric | dxmt9 (CrossOver Preview ARM64) | DXVK / MoltenVK (CrossOver Preview) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) |
| --- | ---: | --- | ---: | ---: | ---: | ---: |
| UT2003 Demo (Antalus Flyby) | 800×600 | `benchmark.log` avg FPS (`Score`) | — | — | `546.64` (`546.84`)‖ | `194.17` (`201.20`)\* |
| Codecreatures Benchmark Pro | 1440×900 / 1024×768† | `usb.ccb` avg / max FPS | — | — | `179.3` / `250` (`3.62 ms` avg GPU) | `122.3` / `186` (`5.17 ms` HUD GPU) |
| X2: The Threat Rolling Demo | 1024×768 | `Actual FPS` (`GPU` / `Metal 4`) | —‡ | — | `523.54` (`0.70 ms` / `184.06 MB`)§ | `182.52` (`1.53 ms` / `286.65 MB`) |
| Final Fantasy XI Benchmark 3 | 1024×768 | `Actual FPS` (`GPU` / `App`) | — | — | `57.93` (`2.56 ms` / `599.13 MB`)§ | `58.16` (`4.37 ms` / `830.94 MB`) |

‖ From `avgfps-2026-12-30-05-44-49.log` (`25.60` / `546.64` / `2875.28` FPS,
`2,311` presents in `20.15 s`, exit `0`, `gpu_p50=0.505 ms`, `comp_miss=0`,
`cold=2`, `milestone_save=1`, zero GPU/pipeline errors, zero skipped presents;
prior `f928d7b22`: `413.18` FPS / `Score 413.34`). The run finished before the
10 s capture hook found the window.

\* DXVK exited `0` (`33.43 s`, `2,311` frames, full CSV written); `actual.png`
landed during cold shader compilation (`capture_delay_sec=5.0`).

† `dxmt9` rendered Codecreatures at `1440×900` (`89.4M` avg / `178.2M` max
polys/s, `14,929` frames in `usb.ccb`, `15,225` presents in `92.53 s`,
exit `0`, `comp_miss=3`, `cold=4`, `milestone_save=1`, clean `actual.png`
showing `Actual FPS 154.24` / `GPU 4.5 ms`; prior `f928d7b22`: `178.1` / `263`
FPS), while DXVK ran at `1024×768` (`45.5M` avg / `82.1M` max polys/s,
`16,002` frames, `157.30 s`, exit `0`, HUD `110.28 FPS`).

‡ On CrossOver Preview ARM64, `X2` never entered the 3D demo
(`pipeline_builds=4`, `const_written=0`, `Draws/Passes/CB = 15/2/1`) and stalled
in the intro-to-demo transition before exiting at the `150 s` timeout (`20,340`
presents / `115.82 pres/s` over `175.61 s`, `0.273 ms` median / `0.281 ms` avg
GPU, `Metal: 129.81 MB`, `App: 334.91 MB`, `comp_miss=0`, `skip=0`, zero
GPU/pipeline errors). Because `actual.png` only captured the static 2D Harry
Anderson quote screen (Custom Metrics `Actual FPS 2669.90`, `GPU 0.3 ms`, top
HUD `60.00 FPS`), the cell is marked `—` rather than compared against
Hadron 0.4.1's 3D scene (`523.54` Actual FPS).

§ Under `Async+DSync 60 Hz` on Hadron 0.4.1, Custom Metrics `Actual FPS` was
`523.54` (`Draws/Passes/CB = 613/2/1`, `GPU 0.7 ms`, `App: 542.99 MB`, top HUD
`59.50 FPS`) on `X2` and `57.93` (`Custom Metrics GPU 1.6 ms`, top HUD
`57.14 FPS` / `2.56 ms`) on `FFXI`. Run throughput (`present_encoded /
process_elapsed_sec`, bounded timeout) was `799.47` pres/s (`116,460` /
`145.67 s`, `0.761 ms` median / `0.814 ms` avg GPU, `comp_miss=3`, `cold=846`,
`milestone_save=2`, `skip=0`; prior `f928d7b22`: `600.86` pres/s) for `X2` and
`52.07` pres/s (`4,200` / `80.66 s`, `0.958 ms` median GPU, `comp_miss=18`,
`cold=144`, `milestone_save=2`, `skip=0`) for `FFXI`.

Cells marked — on CrossOver Preview 20261223 (ARM64) reflect runtime or driver
failures on macOS 27.0.1:

- `dxmt9`: **UT2003** hits the same `wow64.dll+0x1c2d4` stack overflow
  (`0x6f793c4fc2d4`) right after loading `winemac.drv`/`uxtheme.dll` (pre-D3D9);
  **Codecreatures** exits `53` because CrossOver Preview cannot map the
  unaligned `.sdata` shared section in `SHW32.DLL` (`c000007b`); **X2** stalls
  at the static 2D intro quote screen without entering the 3D demo (see
  footnote ‡); **FFXI** hits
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
| dxmt9 | `v0.2.2-90` / commit `3e5df34a0` (measured `2026-12-30`, release ThinLTO; Hadron Wine-builtin & CrossOver Preview ARM64 app-local; default-ON `DXMT9_PP_FP16=1`, default `Async+DSync 60 Hz` with `presentedTime` deadline scheduling and `d5a39b4fd`, `RetinaMode=N`) |
| dxmt9 (D3D8.1) | `v0.2.2-90` / commit `3e5df34a0` (measured `2026-12-30`, `DXMT9_D3D8_MODE=dxmt9`, default-ON `DXMT9_PP_FP16=1`, default `Async+DSync 60 Hz` with `d5a39b4fd`, `MTL_HUD_ENABLED=1`, `perf` profile, `RetinaMode=N`, single run each; CrossOver Preview ARM64 uses app-local `build-win32-x86` + ad-hoc signed `build-arm64-builtin`, `CX_COMPATDB_DISABLED=1`, `WINEESYNC=0`, `WINEMSYNC=0`; Hadron DXVK baseline from `2026-12-28` uses `DXVK v3.2.1` `x32/d3d8.dll` + `x32/d3d9.dll` with `LunarG KosmicKrisp 1.4.370.0` `arm64`, `d3d9.presentInterval = 0`; CrossOver Preview VK baseline uses bundled `DXVK cxaddon-1.10.3-1-25-g737aacd` + `MoltenVK 0.2.2018` via `dxwrapper D3d8to9`, `CX_GRAPHICS_BACKEND=dxvk`, `d3d9.presentInterval = 0`) |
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
