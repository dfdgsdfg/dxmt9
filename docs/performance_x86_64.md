# x86_64 Wine (Rosetta 2) Performance

Measured on **2026-12-25–28** on Apple M1 under Rosetta 2 (`x86_64` Wine). Each
value comes from one run, so treat small differences as inconclusive. For
native **ARM64 Wine (FEX)** benchmarks, see
[performance_arm64.md](performance_arm64.md).

## 3DMark, Street Fighter IV, and Unigine Heaven

Average FPS from the 3DMark `.3dr` file, the Street Fighter IV result screen,
or the Unigine Heaven `log.html` Phoronix summary.

| Workload | Resolution | dxmt9 (CrossOver 26.3 CX_ROOT) | dxmt9 (CrossOver Preview x86_64) | dxmt9 (Gcenx Wine 11.16) | dxmt9 (Sikarugir 11.0) | DXVK / KosmicKrisp (Sikarugir 11.0) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 3DMark05 GT1 | 1024×768 | `35.98` | `35.70` | `36.13` | `36.08` | `33.92` |
| 3DMark05 GT2 | 1024×768 | `39.47` | `39.77` | `39.70` | `39.82` | `37.30` |
| 3DMark05 GT3 | 1024×768 | `85.10` | `85.29` | `86.00` | `85.03` | `72.33` |
| 3DMark06 GT1 | 1280×800 | `17.27` | `17.31` | `17.00` | `17.20` | `16.58` |
| 3DMark06 GT2 | 1280×800 | `21.60` | `21.49` | `21.64` | `21.50` | `20.63` |
| 3DMark06 HDR1 | 1280×800 | `54.08` | `53.13` | `54.06` | `53.76` | `39.36` |
| 3DMark06 HDR2 | 1280×800 | `17.81` | `17.56` | `17.73` | `17.76` | `17.25` |
| Street Fighter IV | 1280×800 | `51.38` | `55.14` | `132.79` | `50.28` | `14.48` |
| Unigine Heaven 4.0 (High) | 1280×720 | `14.98` | `15.50` | `16.23` | `15.68` | `14.98` |

The low DXVK / KosmicKrisp result in Street Fighter IV reproduces on both
Sikarugir 11.0 (`14.48 FPS`, `App: 9.01GB`) and Hadron 0.4.1 (`13.31 FPS`,
`App: 7.38GB`); the root cause is unknown. In Street Fighter IV under
Rosetta 2, Gcenx Wine 11.16 (`msync` inactive) reported `132.79 FPS`
(`RANK: A`, `SCORE: 15886`), compared to `55.14 FPS` (`RANK: B`,
`SCORE: 9487`) on CrossOver Preview x86_64, `51.38 FPS` (`RANK: B`,
`SCORE: 9177`) on CrossOver 26.3 (`CX_ROOT` overlay), and `50.28 FPS` on
Sikarugir 11.0 (all three with `WINEMSYNC=1`).

## S.T.A.L.K.E.R.: Call of Pripyat

Minimum / average / maximum FPS from the benchmark's `.result` file at
1280×720.

| Scene | dxmt9 (CrossOver 26.3 CX_ROOT) | dxmt9 (CrossOver Preview x86_64) | dxmt9 (Gcenx Wine 11.16) | dxmt9 (Sikarugir 11.0) | DXVK / KosmicKrisp (Sikarugir 11.0) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Day | `10.20` / `56.90` / `133.92` | `13.98` / `59.00` / `138.36` | — | `15.68` / `58.39` / `139.18` | `13.25` / `54.47` / `102.53` |
| Night | `11.82` / `55.48` / `127.85` | `11.36` / `57.86` / `129.37` | — | `13.07` / `57.33` / `124.73` | `12.78` / `57.03` / `114.10` |
| Rain | `13.89` / `66.02` / `139.54` | `14.30` / `66.55` / `131.90` | — | `14.35` / `65.58` / `134.43` | `13.78` / `65.77` / `125.41` |
| Sunshafts | `12.46` / `55.68` / `137.01` | `14.94` / `55.92` / `123.06` | — | `11.55` / `58.07` / `128.88` | `11.80` / `54.18` / `92.60` |

All 13 scenes pass with zero GPU/pipeline errors on CrossOver 26.3 (`CX_ROOT`
overlay), CrossOver Preview 20261223 x86_64, and Sikarugir 11.0. Bundled
`DXVK / MoltenVK` on CrossOver Preview 20261223 (`cxaddon-1.10.3` / MoltenVK
`0.2.2018`) failed Metal shader compilation on macOS 27.0.1 on both ARM64 and
x86_64. On Heroic Gcenx Wine 11.16 (`Wine-Staging-macOS-latest-DXMT`), Call of
Pripyat crashes during startup's `xrRender_R4.dll` D3D11 probe inside Gcenx's
bundled DXMT `d3d11.dll`/`dxgi.dll` (which requires exported `winemac.so`
symbols missing in that build); even with `d3d11,dxgi=` disabled,
`xrEngine.exe` exits with code `255` (`stack trace:`) right after
`* DIB created: 512K`.

## Direct3D 8.1 Benchmarks (Native d3d8.dll → d3d9.dll)

Measured on **2026-12-28** using `dxmt9` `v0.2.2-58-g4c89349e4`
(`DXMT9_D3D8_MODE=dxmt9`, `DXMT9_ASYNC_PRESENT=0`, `MTL_HUD_ENABLED=1`, `perf`
profile, single run each; zero GPU or pipeline errors across all reported runs)
and **DXVK v3.2.1** (`x32/d3d8.dll` + `x32/d3d9.dll`) with **Sikarugir
KosmicKrisp** (`Template-1.0.31`, `x86_64`, `d3d9.presentInterval = 0`). For
native **ARM64 Wine (Hadron 0.4.1 + FEX)** results, see
[performance_arm64.md](performance_arm64.md#direct3d-81-benchmarks-native-d3d8dll--d3d9dll).

| Workload | Resolution | Metric | dxmt9 (CrossOver 26.3 CX_ROOT) | dxmt9 (Gcenx Wine 11.16) | dxmt9 (Sikarugir 11.0) | DXVK / KosmicKrisp (Sikarugir 11.0) |
| --- | ---: | --- | ---: | ---: | ---: | ---: |
| UT2003 Demo (Antalus Flyby) | 800×600 | `benchmark.log` avg FPS (`Score`) | `66.49` (`66.52`) | `67.02` (`67.05`) | `68.32` (`68.35`) | `51.89` (`52.40`)\* |
| Codecreatures Benchmark Pro | 1440×900 / 1024×768† | `pres/s` (`HUD FPS` / `GPU`) | `11.57` (`11.25` / `5.10 ms`) | `11.53` (`11.37` / `5.07 ms`) | `11.95` (`11.77` / `4.82 ms`) | — (`11.02` / `9.02 ms`)† |
| X2: The Threat Rolling Demo | 1024×768 | `pres/s` (`HUD FPS` / `GPU`) | `95.60` (`206.56` / `0.98 ms`)‡ | `65.14` (`202.68` / `0.99 ms`)‡ | — (`201.98` / `0.95 ms`)‡§ | — (`202.53` / `1.81 ms`)‡ |
| Final Fantasy XI Benchmark 3 | 1024×768 | `pres/s` (`HUD FPS` / `GPU`) | `7.70` (`3.20` / `2.56 ms`)‖ | `7.70` (`14.17` / `2.09 ms`) | `7.70` (`14.21` / `1.70 ms`) | — (`5.84` / `0.64 ms`)‖ |

\* DXVK does not emit `present_encoded` counters, so `pres/s` is `—` for DXVK
rows. On UT2003, DXVK exited `0` (`75.12 s`, `2,311` frames, full CSV written);
`actual.png` landed during cold shader compilation (`capture_delay_sec=20.0`).

† All `dxmt9` runs rendered Codecreatures at `1440×900` (`2.70–2.72 ms` avg
GPU), while Sikarugir DXVK ran at `1024×768` (`Metal 4: 328.84 MB`,
`App: 702.87 MB`, `>>starting<<` scene). All Rosetta 2 runs hit the bounded
`120 s` run timeout before `usb.ccb` completed.

‡ X2 captures on all three Rosetta 2 runtimes landed on black scene-transition
frames showing only the Metal HUD (`~202–207 FPS`).

§ On Sikarugir 11.0, `X2-Demo.exe` reproducibly exited with `rc=148` from a
game-side integer divide-by-zero at `X2-Demo.exe+0xa398b`
(`delta * 1000 / dt_ms` when `dt_ms == 0`) after `9,206` presents (`68.07 s`,
`v2`) and `9,615` presents (`67.61 s`, `v3`), with zero GPU or pipeline errors.

‖ `FFXiWinBench.exe` has an internal 60 FPS `Sleep` / `NtDelayExecution` pacer;
on Hadron 0.4.1 (see [performance_arm64.md](performance_arm64.md#direct3d-81-benchmarks-native-d3d8dll--d3d9dll))
it hits `57.42` HUD FPS, whereas Rosetta 2 CPU overhead keeps all three
`dxmt9` x86_64 runtimes at `660` presents in `~85.7 s` (`7.70` pres/s
including startup/loading; `14.17` HUD FPS on Gcenx 11.16 and `14.21` HUD FPS
on Sikarugir 11.0). The CrossOver 26.3 and Sikarugir DXVK captures landed on
an intro logo transition.

While Metal GPU command-buffer times stay low across all three x86_64 `dxmt9`
runtimes (`0.37–2.72 ms`, comparable to Hadron 0.4.1 in
[performance_arm64.md](performance_arm64.md#direct3d-81-benchmarks-native-d3d8dll--d3d9dll)),
Rosetta 2 x86/x87 CPU overhead leaves these 32-bit D3D8.1 titles roughly
**3.5×–13.8×** behind Hadron 0.4.1 (ARM64 + FEX, `FEX_X87REDUCEDPRECISION=1`). On Sikarugir 11.0, `dxmt9` outperformed
`DXVK / KosmicKrisp` on UT2003 (`68.32` vs `51.89` FPS, `1.32×`) and cut HUD
GPU frame times roughly in half on Codecreatures (`4.82` vs `9.02 ms` even at
`1440×900` vs `1024×768`) and X2 (`0.95` vs `1.81 ms`). On `X2: The Threat
Rolling Demo`, `WINEMSYNC=1` on CrossOver 26.3 (`95.60` pres/s, `14,400`
presents) progressed ~47% further than Gcenx Wine 11.16 (`WINEMSYNC=0`,
`65.14` pres/s, `9,480` presents).

## Provenance

| Item | Version or setting |
| --- | --- |
| Machine | MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1 |
| Wine (CrossOver 26.3 `CX_ROOT` overlay) | CrossOver 26.3 (`26.3.0.39832`; `wine-11.0-8726-g2e2f5fca349`, x86_64 under Rosetta 2, non-destructive `CX_ROOT` symlink overlay leaving `CrossOver.app` unmodified, pure-builtin `d3d9`/`winemetal_dxmt9`, `winehq-owned-layer`, `CX_COMPATDB_DISABLED=1`) |
| Wine (CrossOver Preview x86_64) | CrossOver Preview 20261223 (`27.0.0.41531`; `wine-12.0-rc2-8967-ga92c2647f93`, x86_64 under Rosetta 2, `legacy-macdrv-symbols`, `CX_COMPATDB_DISABLED=1`) |
| Wine (Gcenx Wine 11.16) | Heroic `Wine-Staging-macOS-latest-DXMT` (`wine-11.16 (Staging)`, stripped `winemac.so`, x86_64 under Rosetta 2, `winehq-owned-layer`) |
| Wine (Sikarugir) | Sikarugir 11.0 r2 (`WS12WineSikarugir11.0_2` + `Template-1.0.31`; Wine 11.0, x86_64 under Rosetta 2, `SikarugirAppWine11=1`, `extescape-v1`) |
| dxmt9 | `v0.1.1-58-gfb619538+` (Sikarugir 11.0 Wine-builtin), `v0.2.2-6-g88f7a38c+` (CrossOver Preview x86_64 & Gcenx Wine 11.16 app-local x86/x86_64 release ThinLTO), and `v0.2.2-5-gf4be0d2d+` PE / `v0.2.2-9-g2cdcfb06+` unixlib (CrossOver 26.3 `CX_ROOT` overlay) |
| dxmt9 (D3D8.1) | `v0.2.2-58-g4c89349e4` (measured `2026-12-28`, `DXMT9_D3D8_MODE=dxmt9`, `DXMT9_ASYNC_PRESENT=0`, `MTL_HUD_ENABLED=1`, `perf` profile, `RetinaMode=N`; `WINEMSYNC=1` on CrossOver 26.3 & Sikarugir 11.0 vs `0` on Gcenx 11.16; `extescape-v1` on Sikarugir 11.0 vs `winehq-owned-layer` on CrossOver 26.3 & Gcenx 11.16; `winedxca.dll` staged into Sikarugir 11.0 `DSOUND.dll` prefixes; DXVK baseline uses `DXVK v3.2.1` `x32/d3d8.dll` + `x32/d3d9.dll` with `Sikarugir KosmicKrisp` `Template-1.0.31` `x86_64`, `d3d9.presentInterval = 0`, `WINEMSYNC=1`) |
| DXVK | `v3.2.1`, Sikarugir macOS `gplasync` build (`DXVK_ASYNC` unset) |
| KosmicKrisp | Sikarugir `Template-1.0.31` (`Mesa 27.0.0-devel (git-738cc953de)`, reports `KosmicKrisp 26.99.99`, `x86_64`) |
| Presentation | VSync off |
| Wine sync | `WINEESYNC=0`; `WINEMSYNC=1` on Sikarugir 11.0, CrossOver Preview x86_64, and CrossOver 26.3 `CX_ROOT` (`msync: up and running.` observed on 3DMark05, SFIV, CoP, Heaven, and CrossOver 26.3 3DMark06 HDR1; not logged on the other 3DMark06 runs); `0` on Gcenx Wine 11.16 |
| 3DMark06 resolution | 16:10 mode filter (`d3d9.forceAspectRatio=16:10`) |
| Call of Pripyat | D3D9 High, `renderer_r2.5`, `-max-threads 2`, `snd_targets 32`, `snd_efx off` (`openal32=n,b` with `DXMT9_STKCOP_USE_DXCA=0` on CrossOver 26.3, CrossOver Preview x86_64, and Gcenx Wine 11.16) |
| Unigine Heaven 4.0 | D3D9, High, `sound_app=null`, Phoronix 26-scene sweep |
| Cooldown | At least 60 seconds between runs, then all monitored sensors at 50 °C or less |

Other settings were left at their defaults, and shader caches were not
equalized between `dxmt9` and `DXVK / KosmicKrisp`.
