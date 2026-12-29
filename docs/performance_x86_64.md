# x86_64 Wine (Rosetta 2) Performance

Measured on **2026-12-30** (`dxmt9` CrossOver 26.3 `CX_ROOT`, `v0.2.2-96-g9a4a2f093`,
runtime code at `3e5df34a0`, default-ON `DXMT9_PP_FP16=1`, default
`Async+DSync 60 Hz` with `presentedTime` deadline scheduling and `d5a39b4fd`)
and **2026-12-25–28** (`Gcenx Wine 11.16` and `DXVK / KosmicKrisp` baselines)
on Apple M1 under Rosetta 2 (`x86_64` Wine). Each value comes from one run, so
treat small differences as inconclusive. For native **ARM64 Wine (FEX)**
benchmarks, see [performance_arm64.md](performance_arm64.md).

## 3DMark, Street Fighter IV, and Unigine Heaven

Average FPS from the 3DMark `.3dr` file, the Street Fighter IV result screen,
or the Unigine Heaven `log.html` Phoronix summary.

| Workload | Resolution | dxmt9 (CrossOver 26.3 CX_ROOT) | dxmt9 (Gcenx Wine 11.16) | DXVK / KosmicKrisp (Sikarugir 11.0) |
| --- | ---: | ---: | ---: | ---: |
| 3DMark05 GT1 | 1024×768 | `35.99` | `36.13` | `33.92` |
| 3DMark05 GT2 | 1024×768 | `40.06` | `39.70` | `37.30` |
| 3DMark05 GT3 | 1024×768 | `87.52` | `86.00` | `72.33` |
| 3DMark06 GT1 | 1280×800 | `17.38` | `17.00` | `16.58` |
| 3DMark06 GT2 | 1280×800 | `21.83` | `21.64` | `20.63` |
| 3DMark06 HDR1 | 1280×800 | `54.96` | `54.06` | `39.36` |
| 3DMark06 HDR2 | 1280×800 | `17.96` | `17.73` | `17.25` |
| Street Fighter IV | 1280×800 | `52.52` | `132.79` | `14.48` |
| Unigine Heaven 4.0 (High) | 1280×720 | `16.47` | `16.23` | `14.98` |

All CrossOver 26.3 (`CX_ROOT` overlay) runs completed with zero GPU/pipeline
errors, zero skipped presents, `layer_acquisition=winehq-owned-layer`, and
`abi-hash handshake OK`. `3DMark05` `.3dr` results were `35.986` / `40.059` /
`87.524` FPS (`GT1`/`GT2` from warm Run 2: `comp_miss=1 / 1`, `cold=47 / 0`,
`milestone_save=1` each, `gpu_p50=7.177 / 8.368 ms`; initial Run 1 measured
`35.666` / `35.440` FPS at warmer starting die temps and mid-run compaction on
`GT2`; `GT3`: `comp_miss=4`, `cold=37`, `milestone_save=1`; prior `35.98` /
`39.47` / `85.10`), `3DMark06` `.3dr` results were
`17.384` / `21.834` / `54.961` / `17.961` FPS (all four hit the `360 s`
post-capture timeout after saving valid `.3dr` archives; `comp_miss=0 / 0 / 10 / 0`,
`cold=43 / 0 / 88 / 9`, `milestone_save=1` each; prior `17.27` / `21.60` /
`54.08` / `17.81`), and `Unigine Heaven 4.0` finished all 26 Phoronix scenes
at `16.467` FPS (`4,312` frames in `261.857 s`, `gpu_p50=10.595 ms`,
`comp_miss=1`, `cold=0`; prior `14.98`).

The low DXVK / KosmicKrisp result in Street Fighter IV reproduces on both
Sikarugir 11.0 (`14.48 FPS`, `App: 9.01GB`) and Hadron 0.4.1 (`13.31 FPS`,
`App: 7.38GB`); the root cause is unknown. In Street Fighter IV under
Rosetta 2, Gcenx Wine 11.16 (`msync` inactive) reported `132.79 FPS`
(`RANK: A`, `SCORE: 15886`), compared to `52.52 FPS` (`RANK: B`,
`SCORE: 9271`; prior `51.38 FPS` / `SCORE: 9177`, `comp_miss=3`, `cold=109`,
`milestone_save=2`) on CrossOver 26.3 (`CX_ROOT` overlay, `WINEMSYNC=1`).

## S.T.A.L.K.E.R.: Call of Pripyat

Minimum / average / maximum FPS from the benchmark's `.result` file at
1280×720.

| Scene | dxmt9 (CrossOver 26.3 CX_ROOT) | dxmt9 (Gcenx Wine 11.16) | DXVK / KosmicKrisp (Sikarugir 11.0) |
| --- | ---: | ---: | ---: |
| Day | `14.67` / `58.77` / `125.35` | — | `13.25` / `54.47` / `102.53` |
| Night | `14.29` / `58.70` / `133.87` | — | `12.78` / `57.03` / `114.10` |
| Rain | `10.90` / `67.17` / `141.53` | — | `13.78` / `65.77` / `125.41` |
| Sunshafts | `12.08` / `58.65` / `118.63` | — | `11.80` / `54.18` / `92.60` |

All 13 scenes pass with zero GPU/pipeline errors on CrossOver 26.3 (`CX_ROOT`
overlay). On CoP, `Day` / `Night` / `Rain` / `Sunshafts` rendered `6,927` /
`6,921` / `7,963` / `6,923` frames (`gpu_p50=5.623 / 5.362 / 4.598 / 5.672 ms`,
`comp_miss=18 / 23 / 18 / 12`, `cold=16 / 22 / 15 / 15`, `milestone_save=1`
each; prior `56.90` / `55.48` / `66.02` / `55.68` avg FPS). On Heroic Gcenx Wine
11.16 (`Wine-Staging-macOS-latest-DXMT`), Call
of Pripyat crashes during startup's `xrRender_R4.dll` D3D11 probe inside
Gcenx's bundled DXMT `d3d11.dll`/`dxgi.dll` (which requires exported
`winemac.so` symbols missing in that build); even with `d3d11,dxgi=` disabled,
`xrEngine.exe` exits with code `255` (`stack trace:`) right after
`* DIB created: 512K`.

## Direct3D 8.1 Benchmarks (Native d3d8.dll → d3d9.dll)

CrossOver 26.3 (`CX_ROOT`) measured on **2026-12-30** using `dxmt9`
`v0.2.2-96-g9a4a2f093` (runtime code at `3e5df34a0`, `DXMT9_D3D8_MODE=dxmt9`,
default-ON `DXMT9_PP_FP16=1`, default `Async+DSync 60 Hz` with `d5a39b4fd`,
`MTL_HUD_ENABLED=1`, `perf` profile, single run each; zero GPU/pipeline errors
and zero skipped presents). Under `Async+DSync 60 Hz`, CrossOver 26.3 HUD
values below report Custom Metrics **`Actual FPS`** alongside the top HUD
`GPU` time. **Gcenx Wine 11.16** (`v0.2.2-58-g4c89349e4`,
`DXMT9_ASYNC_PRESENT=0`) and **DXVK v3.2.1** (`x32/d3d8.dll` + `x32/d3d9.dll`)
with **Sikarugir KosmicKrisp** (`Template-1.0.31`, `x86_64`,
`d3d9.presentInterval = 0`) remain from **2026-12-28**. For native **ARM64
Wine (Hadron 0.4.1 + FEX)** results, see
[performance_arm64.md](performance_arm64.md#direct3d-81-benchmarks-native-d3d8dll--d3d9dll).

| Workload | Resolution | Metric | dxmt9 (CrossOver 26.3 CX_ROOT) | dxmt9 (Gcenx Wine 11.16) | DXVK / KosmicKrisp (Sikarugir 11.0) |
| --- | ---: | --- | ---: | ---: | ---: |
| UT2003 Demo (Antalus Flyby) | 800×600 | `benchmark.log` avg FPS (`Score`) | `66.95` (`66.99`) | `67.02` (`67.05`) | `51.89` (`52.40`)\* |
| Codecreatures Benchmark Pro | 1440×900 / 1024×768† | `pres/s` (`HUD FPS` / `GPU`) | `11.58` (`13.36` / `4.97 ms`) | `11.53` (`11.37` / `5.07 ms`) | — (`11.02` / `9.02 ms`)† |
| X2: The Threat Rolling Demo | 1024×768 | `pres/s` (`HUD FPS` / `GPU`) | `233.16` (`2403.71` / `0.3 ms`)‡ | `65.14` (`202.68` / `0.99 ms`)‡ | — (`202.53` / `1.81 ms`)‡ |
| Final Fantasy XI Benchmark 3 | 1024×768 | `pres/s` (`HUD FPS` / `GPU`) | `7.71` (`20.59` / `2.15 ms`)§ | `7.70` (`14.17` / `2.09 ms`)§ | — (`5.84` / `0.64 ms`)§ |

\* DXVK does not emit `present_encoded` counters, so `pres/s` is `—` for DXVK
rows. On UT2003, DXVK exited `0` (`75.12 s`, `2,311` frames, full CSV written);
`actual.png` landed during cold shader compilation (`capture_delay_sec=20.0`).
On CrossOver 26.3, `avgfps-2026-12-30-07-42-27.log` recorded `14.64 / 66.95 /
547.79` FPS (`Score = 66.99`, `2,311` presents in `50.91 s`, `gpu_p50=0.503 ms`,
`comp_miss=5`, `cold=0`, clean `actual.png` showing `Actual FPS 86.39`).

† Both `dxmt9` runs rendered Codecreatures at `1440×900` (CrossOver 26.3
`2026-12-30`: `1,860` presents / `160.58 s`, `gpu_p50=3.282 ms`, `3.77 ms` avg
GPU, `comp_miss=0`, `cold=1`, `milestone_save=1`, clean `actual.png` showing
Custom `Actual FPS 13.36`, `GPU 3.0 ms`, top HUD `11.50 FPS` / `4.97 ms`,
`Metal: 256.84 MB`, `App: 697.17 MB`), while Sikarugir DXVK ran at `1024×768`
(`Metal 4: 328.84 MB`, `App: 702.87 MB`, `>>starting<<` scene). All Rosetta 2
runs hit the bounded `120 s` run timeout before `usb.ccb` completed.

‡ X2 captures on all three Rosetta 2 runs landed on black scene-transition
frames showing only the Metal HUD. On CrossOver 26.3 (`2026-12-30`,
`Async+DSync 60 Hz`), `X2` reached `35,100` presents in `150.54 s`
(`233.16 pres/s`, `gpu_p50=0.996 ms`, `0.52 ms` avg GPU, `comp_miss=3`,
`cold=202`, `milestone_save=2`; prior `95.60 pres/s` / `14,400` presents), and
the transition capture (`Draws/Passes/CB = 16/2/1`) showed Custom Metrics
`Actual FPS 2403.71`, `GPU 0.3 ms` (top HUD `60.00 FPS` / `11.89 ms`).

§ `FFXiWinBench.exe` has an internal 60 FPS `Sleep` / `NtDelayExecution` pacer;
on Hadron 0.4.1 (see [performance_arm64.md](performance_arm64.md#direct3d-81-benchmarks-native-d3d8dll--d3d9dll))
it reaches near-60 FPS, whereas Rosetta 2 CPU overhead keeps both x86_64
`dxmt9` runtimes at `660` presents in `~85.6–85.7 s` (`7.70–7.71` pres/s
including startup/loading). On CrossOver 26.3 (`2026-12-30`), `gpu_p50=2.806 ms`,
`comp_miss=0`, `cold=2`, `milestone_save=1`, and `actual.png` captured the
in-game sky/cliff scene (`Actual FPS 20.59`, Custom `GPU 0.6 ms`, top HUD
`14.88 FPS` / `2.15 ms`, `Metal: 211.81 MB`, `App: 446.27 MB`). The Sikarugir
DXVK capture landed on an intro logo transition.

While Metal GPU command-buffer times stay low across both x86_64 `dxmt9`
runtimes (`0.52–3.77 ms`, comparable to Hadron 0.4.1 in
[performance_arm64.md](performance_arm64.md#direct3d-81-benchmarks-native-d3d8dll--d3d9dll)),
Rosetta 2 x86/x87 CPU overhead leaves these 32-bit D3D8.1 titles roughly
**3.4×–14.2×** behind Hadron 0.4.1 (ARM64 + FEX, `FEX_X87REDUCEDPRECISION=1`).
`dxmt9` outperformed `DXVK / KosmicKrisp` on UT2003 (`66.95–67.02` vs `51.89`
FPS) and cut HUD GPU frame times nearly in half on Codecreatures (`4.97–5.07`
vs `9.02 ms` even at `1440×900` vs `1024×768`) and X2 (`0.3–0.99` vs
`1.81 ms`). On `X2: The Threat Rolling Demo`, CrossOver 26.3 (`WINEMSYNC=1`,
default-ON `DXMT9_PP_FP16=1`, `Async+DSync`) reached `233.16` pres/s (`35,100`
presents), roughly `3.6×` the prior `2026-12-28` Gcenx Wine 11.16 run
(`65.14` pres/s, `9,480` presents).

## Provenance

| Item | Version or setting |
| --- | --- |
| Machine | MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1 |
| Wine (CrossOver 26.3 `CX_ROOT` overlay) | CrossOver 26.3 (`26.3.0.39832`; `wine-11.0-8726-g2e2f5fca349`, x86_64 under Rosetta 2, non-destructive `CX_ROOT` symlink overlay leaving `CrossOver.app` unmodified, pure-builtin `d3d9`/`winemetal_dxmt9`, `winehq-owned-layer`, `CX_COMPATDB_DISABLED=1`) |
| Wine (Gcenx Wine 11.16) | Heroic `Wine-Staging-macOS-latest-DXMT` (`wine-11.16 (Staging)`, stripped `winemac.so`, x86_64 under Rosetta 2, `winehq-owned-layer`) |
| Wine (Sikarugir, DXVK baseline) | Sikarugir 11.0 r2 (`WS12WineSikarugir11.0_2` + `Template-1.0.31`; Wine 11.0, x86_64 under Rosetta 2, `SikarugirAppWine11=1`) |
| dxmt9 | `v0.2.2-96-g9a4a2f093` (CrossOver 26.3 `CX_ROOT` overlay, measured `2026-12-30`, runtime code at `3e5df34a0`, default-ON `DXMT9_PP_FP16=1`, default `Async+DSync 60 Hz` with `presentedTime` deadline scheduling and `d5a39b4fd`, pure-builtin `i386-windows` + `x86_64-windows` + ad-hoc signed `x86_64-unix`); `v0.2.2-6-g88f7a38c+` (Gcenx Wine 11.16 app-local x86/x86_64 release ThinLTO, `2026-12-25–28`) |
| dxmt9 (D3D8.1) | CrossOver 26.3 `CX_ROOT`: `v0.2.2-96-g9a4a2f093` (measured `2026-12-30`, runtime code at `3e5df34a0`, `DXMT9_D3D8_MODE=dxmt9`, default-ON `DXMT9_PP_FP16=1`, default `Async+DSync 60 Hz` with `d5a39b4fd`, `MTL_HUD_ENABLED=1`, `perf` profile, `RetinaMode=N`, `WINEMSYNC=1`, `winehq-owned-layer`); Gcenx Wine 11.16: `v0.2.2-58-g4c89349e4` (measured `2026-12-28`, `DXMT9_ASYNC_PRESENT=0`, `WINEMSYNC=0`, `winehq-owned-layer`); DXVK baseline uses `DXVK v3.2.1` `x32/d3d8.dll` + `x32/d3d9.dll` with `Sikarugir KosmicKrisp` `Template-1.0.31` `x86_64`, `d3d9.presentInterval = 0`, `WINEMSYNC=1` |
| DXVK | `v3.2.1`, Sikarugir macOS `gplasync` build (`DXVK_ASYNC` unset) |
| KosmicKrisp | Sikarugir `Template-1.0.31` (`Mesa 27.0.0-devel (git-738cc953de)`, reports `KosmicKrisp 26.99.99`, `x86_64`) |
| Presentation | VSync off |
| Wine sync | `WINEESYNC=0`; `WINEMSYNC=1` on CrossOver 26.3 `CX_ROOT` and Sikarugir 11.0 DXVK baseline (`msync: up and running.` observed on 3DMark05, SFIV, CoP, Heaven, and D3D8.1 on CrossOver 26.3; not logged on `3DMark06`); `0` on Gcenx Wine 11.16 |
| 3DMark06 resolution | 16:10 mode filter (`d3d9.forceAspectRatio=16:10`) |
| Call of Pripyat | D3D9 High, `renderer_r2.5`, `-max-threads 2`, `snd_targets 32`, `snd_efx off` (`openal32=n,b` with `DXMT9_STKCOP_USE_DXCA=0` on CrossOver 26.3 and Gcenx Wine 11.16) |
| Unigine Heaven 4.0 | D3D9, High, `sound_app=null`, Phoronix 26-scene sweep |
| Cooldown | At least 60 seconds between runs, then all monitored sensors at 50 °C or less |

Other settings were left at their defaults, and shader caches were not
equalized between `dxmt9` and `DXVK / KosmicKrisp`.
