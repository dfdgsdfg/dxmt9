# x86_64 Wine (Rosetta 2) Performance

Measured on **2026-12-25–27** on Apple M1 under Rosetta 2 (`x86_64` Wine). Each
value comes from one run, so treat small differences as inconclusive. For
native **ARM64 Wine (FEX)** benchmarks, see
[README.md](../README.md#performance).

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

## Conformance (Rosetta 2 x86_64)

D3D9 conformance suite measured on `2026-12-27` (`236` main cases + `27`
non-on-demand auxiliary cases for that PE arch; `DXMT9_BORDERLESS=0`,
`DXMT9_PREWARM=disabled`, WSI env vars unset) on Apple M1:

| Runtime | Host / PE | Main (`pass/skip/fail/timeout`) | Aux (`pass/skip/fail/timeout`) | Total (`pass/skip/fail/timeout`) |
| --- | --- | ---: | ---: | ---: |
| Gcenx `Wine-Staging-macOS-latest-DXMT` (`wine-11.16`, app-local) | Rosetta x86_64 / x64 | `233 / 2 / 1 / 0` | `26 / 1 / 0 / 0` | `259 / 3 / 1 / 0` |
| CrossOver `26.3` (`26.3.0.39832`, hybrid `d3d9=n;winemetal_dxmt9=b`) | Rosetta x86_64 / x64 | `233 / 2 / 1 / 0` | `26 / 1 / 0 / 0` | `259 / 3 / 1 / 0` |
| CrossOver `26.3` (`26.3.0.39832`, hybrid `d3d9=n;winemetal_dxmt9=b`) | Rosetta x86_64 / x86 WoW64 | `230 / 2 / 4 / 0` | `26 / 1 / 0 / 0` | `256 / 3 / 4 / 0` |

All three lanes reported `layer_paths=['headless-owned-target', 'winehq-owned-layer']`
with zero timeouts and zero WSI failures. The shared failure across all three
lanes is `visual_process_vertices_xyzhw_policy`; CrossOver `26.3` x86 WoW64
also failed the three `pBits - base` lock-offset checks
(`surface_lockrect_subrect_offset_policy`,
`compressed_surface_lockrect_block_offset`, and
`volume_lockbox_bounds_offset_policy`).

## Provenance

| Item | Version or setting |
| --- | --- |
| Machine | MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1 |
| Wine (CrossOver 26.3 `CX_ROOT` overlay) | CrossOver 26.3 (`26.3.0.39832`; `wine-11.0-8726-g2e2f5fca349`, x86_64 under Rosetta 2, non-destructive `CX_ROOT` symlink overlay leaving `CrossOver.app` unmodified, pure-builtin `d3d9`/`winemetal_dxmt9`, `winehq-owned-layer`, `CX_COMPATDB_DISABLED=1`) |
| Wine (CrossOver Preview x86_64) | CrossOver Preview 20261223 (`27.0.0.41531`; `wine-12.0-rc2-8967-ga92c2647f93`, x86_64 under Rosetta 2, `legacy-macdrv-symbols`, `CX_COMPATDB_DISABLED=1`) |
| Wine (Gcenx Wine 11.16) | Heroic `Wine-Staging-macOS-latest-DXMT` (`wine-11.16 (Staging)`, stripped `winemac.so`, x86_64 under Rosetta 2, `winehq-owned-layer`) |
| Wine (Sikarugir) | Sikarugir 11.0 r2 (`WS12WineSikarugir11.0_2` + `Template-1.0.31`; Wine 11.0, x86_64 under Rosetta 2, `SikarugirAppWine11=1`, `extescape-v1`) |
| dxmt9 | `v0.1.1-58-gfb619538+` (Sikarugir 11.0 Wine-builtin), `v0.2.2-6-g88f7a38c+` (CrossOver Preview x86_64 & Gcenx Wine 11.16 app-local x86/x86_64 release ThinLTO), and `v0.2.2-5-gf4be0d2d+` PE / `v0.2.2-9-g2cdcfb06+` unixlib (CrossOver 26.3 `CX_ROOT` overlay) |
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
