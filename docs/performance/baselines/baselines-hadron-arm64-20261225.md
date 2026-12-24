---
domain: baselines
workload: 3DMark05 + 3DMark06 + SFIV + STALKER CoP + Unigine Heaven
title: "dxmt9 on ARM64 Hadron 0.4.1 on Apple M1"
type: experiment
status: provisional
updated: 2026-12-25
source: experiments/output/benchmarks-h041-20261225, experiments/output/benchmarks-h041-20261225-heaven, experiments/output/app-d3d9-sfiv-benchmark-h041-20261225-sfiv/actual.png, experiments/output/app-d3d9-heaven-benchmark-h041-20261225-heaven-visual/actual.png
related: docs/performance/baselines/baselines-hadron-arm64-20261216.md, docs/performance/baselines/baselines-crossover-preview-arm64-20261224.md, README.md
---

# dxmt9 on ARM64 Hadron 0.4.1 on Apple M1

On 2026-12-25 all 13 locally installed scenes in
`scripts/run_suites/run_d3d9_benchmarks.py` were measured once each on a 16 GB
M1 MacBook Air. Twelve scenes (`3DMark05`, `3DMark06`, `SFIV`, and all four
`S.T.A.L.K.E.R.: Call of Pripyat` scenes) passed in `h041-20261225`.
`Unigine Heaven 4.0` initially failed on a `vidmem_budget` overcharge defect
and was re-measured cleanly in `h041-20261225-heaven` after fixing PE 2D texture
VRAM accounting (`src/d3d9/wire/d3d9_vidmem_accounting.hpp`). All values are
single observations with no measured noise band.

## Run conditions

- Machine: MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1.
- Wine: `hadron-0.4.1`
  (`Hadron 0.4.1-b987338b / wine-11.22-57-g7b181b4db7 / FEX-2611.1-12-ge77f0c2`),
  `perf` profile (`validate=0`, `WINEDEBUG=-all`), `RetinaMode=N`,
  `WINEESYNC=0`, `WINEMSYNC=1` (SFIV only) / `0` (all others),
  `FEX_DYNAMICL1CACHE=0` (`--fex-l1 fixed`), `FEX_X87REDUCEDPRECISION=1`,
  `FEX_DISKCACHE=1`.
- Build: `v0.1.1-56-g13eb36db+` (`buildtype=release`, `b_lto=true`,
  `b_lto_mode=thin`, ABI hash `0x33390a78c9df0711`):
  - `h041-20261225` (12 scenes, zero `vidmem_budget` rejections):
    - `lib/wine/aarch64-unix/winemetal_dxmt9.so`:
      `e742db3ec0ff85a5ee43100deeb2389183598f3c11794a1eab0d56c453f4bb28`
    - `lib/wine/i386-windows/d3d9.dll`:
      `8320feacea439699a87906836acbc5c3d17402a29930c5cfc76d26cbe552b58f`
    - `lib/wine/i386-windows/winemetal_dxmt9.dll`:
      `24a27a171a8cd8be604e1363beccd1e3e6722a8c81123bb0f0315665dfd5ac22`
  - `h041-20261225-heaven` (after `src/d3d9/wire/d3d9_vidmem_accounting.hpp`
    fix; unix provider and `winemetal_dxmt9.dll` byte-identical):
    - `lib/wine/i386-windows/d3d9.dll`:
      `2206237b127876422b2c04b280be4bee14888076df2986f132d69d37e1a4a9b4`
- Note: `3DMark06` prefix `OpenAL32.dll` was restored from its backed-up native
  x86 copy (`openal32.dll.dxca_orig`) before preflight; `CoP` kept its
  intentional `dxca` audio staging.
- Thermal gate: at least 60 seconds cooldown between scenes and all monitored
  sensors at `50 °C` or less (`thermal_state = 0`). Highest pre-launch sensor
  reading was `49.98 °C` (`cop-sunshafts`); Heaven started at `36.17 °C`.

## Results (13 qualified passing scenes)

| Workload | Resolution | 2026-12-25 (`13eb36db+`) | 2026-12-16 (`ec8fc215`) | Delta | GPU CB p50 (ms) | Presents | Source |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 3DMark05 GT1 | 1024x768 | `98.82` (`98.819595337`) | `53.56` | `+84.5%` | `3.069` | `10,254` | `.3dr` |
| 3DMark05 GT2 | 1024x768 | `76.69` (`76.694824219`) | `51.51` | `+48.9%` | `2.451` | `4,770` | `.3dr` |
| 3DMark05 GT3 | 1024x768 | `194.40` (`194.395477295`) | `119.60` | `+62.5%` | `2.617` | `14,780` | `.3dr` |
| 3DMark06 GT1 | 1280x800 | `67.11` (`67.107681274`) | `31.99` | `+109.8%` | `4.610` | `8,032` | `.3dr` |
| 3DMark06 GT2 | 1280x800 | `73.42` (`73.415802002`) | `38.60` | `+90.2%` | `2.574` | `5,425` | `.3dr` |
| 3DMark06 HDR1 | 1280x800 | `146.12` (`146.119964600`) | `85.77` | `+70.4%` | `5.085` | `12,732` | `.3dr` |
| 3DMark06 HDR2 | 1280x800 | `80.76` (`80.761589050`) | `45.80` | `+76.3%` | `3.998` | `6,434` | `.3dr` |
| SFIV | 1280x800 | `256.75` | `122.00` | `+110.5%` | `0.558` | `35,819` | Game result screen (`SCORE: 26101`, `RANK: A`) |
| Unigine Heaven 4.0 (High) | 1280x720 | `75.40` (`75.3976`) | — | — | `10.993` | `19,756` | `heaven_log.html` (`19,654` frames, `260.671 s`) |

| CoP scene (1280x720) | Min FPS | Avg FPS (`13eb36db+`) | Avg FPS (`ec8fc215`) | Delta | Max FPS | Frames | GPU CB p50 (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Day | `59.64` | `121.20` (`121.201408`) | `91.62` | `+32.3%` | `180.84` | `14,207` | `2.644` |
| Night | `56.93` | `130.93` (`130.926163`) | `93.18` | `+40.5%` | `230.96` | `15,381` | `2.284` |
| Rain | `60.07` | `148.18` (`148.180313`) | `103.83` | `+42.7%` | `256.20` | `17,414` | `2.302` |
| Sunshafts | `51.83` | `114.47` (`114.472702`) | `85.70` | `+33.6%` | `160.27` | `13,434` | `2.950` |

All 13 qualified runs reported:
- `gpu_command_buffer_errors = 0`, `pipeline_build_fail_* = 0`, `vidmem_budget`
  rejections `= 0`
- `layer_acquisition = legacy-macdrv-symbols`, `abi-hash handshake OK`,
  `RetinaMode = N`
- exact target resolutions (`1024x768`, `1280x800`, `1280x720`)
- `jit=nil`, `debug=nil` on all four CoP Lua hooks.

SFIV `actual.png` showed `SCORE: 26101`, `RANK: A`, and `AVERAGE: 256.75FPS`
(vs `14996` / `A` / `122.00` on 2026-12-16). Whole-process renderer sampling in
`dxmt9.log`, including menus and the result screen, reported `110.59 FPS` over
`35,839` positive intervals (`324,069.26 ms`).

For Unigine Heaven (`h041-20261225-heaven`), `heaven_log.html` recorded the
completed 26-scene Phoronix run (`Time: 260.671`, `Frames: 19654`,
`FPS: 75.3976`, `timed_out = false`). Renderer sampling in `dxmt9.log` after
`[heaven] phoronix=running` reported `74.51 FPS` over `19,654` positive
intervals (`263,761.996 ms`). The benchmark run's `capture_delay_sec=270`
screenshot (`08:21:42`, 11 s before `Phoronix finished` at `08:21:53`) landed
on a black fade frame showing only the HUD and `FPS: 144` overlay; a separate
mid-scene visual verification run
(`app-d3d9-heaven-benchmark-h041-20261225-heaven-visual/actual.png`,
`capture_delay_sec=45`) confirmed crisp, uncorrupted 3D rendering (airship,
floating island, rigging, sky, and lighting).

## Unigine Heaven initial failure and fix

The initial `h041-20261225` Heaven launch failed with
`missing Heaven frame samples` after `211` `CreateTexture rejected (vidmem_budget)`
(`D3DERR_OUTOFVIDEOMEMORY`, `0x8876017c`) errors culminating in fatal
`RenderManager::createTexture2D(): can't create texture` on the `1280x720`
RGBA8 render target. Commit `30a7042d` had promoted the legacy pseudo-budget
formula `w * h * max(1, levels) * 4` into a hard `D3DPOOL_DEFAULT` admission
gate (`F-CORE-3.3`), charging a `2048x2048` 12-mip DXT1/ATI1 texture (~`2.67 MB`
real) as `192 MiB` (72x overcharge) against the default `2048 MiB` ceiling.
Switching `D3D9DeviceImpl::CreateTexture` to
`dxmt9::d3d9::chargedDefaultPoolTexture2DVidmemBytes`
(`src/d3d9/wire/d3d9_vidmem_accounting.hpp`, backed by the Lean-extracted
format-layout and mip-chain helpers) eliminated all 211 rejections and let the
full benchmark complete.

## Omitted suite scene

- **The Last Remnant (`tlr`):** defined in `run_d3d9_benchmarks.py` but not
  installed under `experiments/apps_3rd/` or `experiments/prefixs/hadron-0.4.1/`.

## Limits

- Each value is a single observation with no repeat runs or noise band.
- Deltas relative to the
  [2026-12-16 Hadron baseline](baselines-hadron-arm64-20261216.md) combine
  multiple changes and are not an isolated A/B:
  - `FEX_X87REDUCEDPRECISION=1` default (commit `2fc487af`, 2026-12-22)
  - `FEX_DYNAMICL1CACHE=0` (`--fex-l1 fixed`) passed explicitly by
    `run_d3d9_benchmarks.py`
  - ThinLTO (`-Db_lto=true -Db_lto_mode=thin`, commit `c62fe595`)
  - 229 commits of dxmt9 CPU hot-path, TBDR pass-lowering, and Direct AIR
    optimizations between `ec8fc215` and `13eb36db`.
- No log line confirmed whether `WINEMSYNC=1` was active in SFIV or whether FEX
  consumed `FEX_DYNAMICL1CACHE=0` internally (`sync_observed: []`,
  `runtime_activation_observed: false`).
