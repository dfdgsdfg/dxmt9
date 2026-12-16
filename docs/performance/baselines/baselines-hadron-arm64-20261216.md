---
domain: baselines
workload: 3DMark05 + 3DMark06 + SFIV + STALKER CoP
title: "dxmt9 on ARM64 Hadron 0.4.1 on Apple M1"
type: experiment
status: provisional
updated: 2026-12-16
source: experiments/output/benchmarks-h041-1216-1550, experiments/output/benchmarks-h041-1216-1602, experiments/output/benchmarks-h041-1216-gt2r5, experiments/output/app-d3d9-sfiv-benchmark-h041-1216-1602-sfiv/actual.png
related: docs/performance/baselines/overview.md, docs/performance/baselines/baselines-sikarugir10-esync-off-20261215.md, README.md
---

# dxmt9 on ARM64 Hadron 0.4.1 on Apple M1

On 2026-12-16 the twelve-scene suite collected one dxmt9 result per scene on
a 16 GB M1 MacBook Air. The values are single observations with no measured
noise band.

## Run conditions

- Wine was `hadron-0.4.1` (Wine 11.22, native ARM64 host, x86 guests through
  FEX 2611.1) with the `perf` profile and `WINEESYNC=0`. SFIV requested
  `WINEMSYNC=1` and the other scenes used `WINEMSYNC=0`.
- The logs identify the build as `v0.1.1-733-gc067444e+`. All scenes used the
  same staged binaries. Their SHA-256 values are in each `inputs.json`.
- The suite waited at least 60 seconds between scenes and required every
  monitored sensor to read 50 °C or less. The highest reading at a launch
  was 49.66 °C.

## Results

| Workload | Resolution | FPS | Source |
| --- | ---: | ---: | --- |
| 3DMark05 GT1 | 1024x768 | `53.15` | `.3dr` |
| 3DMark05 GT2 | 1024x768 | `51.15` | `.3dr` |
| 3DMark05 GT3 | 1024x768 | `119.37` | `.3dr` |
| 3DMark06 GT1 | 1280x800 | `31.90` | `.3dr` |
| 3DMark06 GT2 | 1280x800 | `38.96` | `.3dr` |
| 3DMark06 HDR1 | 1280x800 | `84.51` | `.3dr` |
| 3DMark06 HDR2 | 1280x800 | `45.34` | `.3dr` |
| SFIV | 1280x800 | `121.73` | Game result screen |

| CoP scene (1280x720) | Min FPS | Average FPS | Max FPS | Frames |
| --- | ---: | ---: | ---: | ---: |
| Day | `19.29` | `84.72` | `138.51` | 9,922 |
| Night | `24.81` | `91.79` | `197.01` | 10,759 |
| Rain | `31.28` | `104.23` | `198.74` | 12,214 |
| Sunshafts | `26.75` | `80.50` | `125.02` | 9,436 |

The qualified runs reported no GPU command-buffer errors or pipeline build
failures.

## Limits

- DXVK and WineD3D were not run on Hadron. Differences from the
  [Sikarugir 10.0 r8 results](baselines-sikarugir10-esync-off-20261215.md)
  combine the Wine runtime, the x86 emulator and newer dxmt9 code.
- The Sikarugir dxmt9 runs used 1280x720 for 3DMark06 and SFIV.
- SFIV displayed score 14975, rank A and an average of 121.73 FPS. Renderer
  sampling over the whole process, including menus and the result screen,
  gave 86.86 FPS from 27,428 intervals. No log line confirmed that MSYNC
  was active.

## 3DMark06 attempts without a score

| Attempt | Outcome |
| --- | --- |
| `1550` GT1 | The result path in the command line was misread before the test. Fixed in `3f4e1922`. |
| `1602` GT2 | Autorun stopped during test selection. Cause unknown. |
| `gt2r2`, `gt2r3`, `gt2r4` GT2 | The scene finished, but Wine titled the save dialog in Korean and autorun looked for `Save As`. |

The Korean title was observed directly in `gt2r4`. The two earlier runs failed
at the same step from the same shell environment.

The `gt2r5` run used the same binaries with the launcher locale set to
`en_US.UTF-8` and saved the score. No earlier attempt produced a GT2 score,
so this value was not selected from several results.
