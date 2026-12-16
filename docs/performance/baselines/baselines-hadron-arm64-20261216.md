---
domain: baselines
workload: 3DMark05 + 3DMark06 + SFIV + STALKER CoP
title: "dxmt9 on ARM64 Hadron 0.4.1 on Apple M1"
type: experiment
status: provisional
updated: 2026-12-16
source: experiments/output/benchmarks-h041-1216-ec8fc215, experiments/output/benchmarks-h041-1216-ec8fc215-r2, experiments/output/benchmarks-h041-1216-ec8fc215-hdr1r2, experiments/output/app-d3d9-sfiv-benchmark-h041-1216-ec8fc215-sfiv/actual.png
related: docs/performance/baselines/overview.md, docs/performance/baselines/baselines-sikarugir10-esync-off-20261215.md, README.md
---

# dxmt9 on ARM64 Hadron 0.4.1 on Apple M1

On 2026-12-16 the twelve-scene suite collected one dxmt9 result per scene on
a 16 GB M1 MacBook Air. The values are single observations with no measured
noise band.

## Run conditions

- Wine was `hadron-0.4.1` (Wine 11.22, native ARM64 host, x86 guests through
  FEX 2611.1) with the `perf` profile, `LANG=en_US.UTF-8`, and `WINEESYNC=0`.
  SFIV requested `WINEMSYNC=1` and the other scenes used `WINEMSYNC=0`.
- The unix provider logs identify the build as `v0.1.1-738-gec8fc215` (the
  x86 PE binary was compiled from the same pre-commit tree and logs
  `v0.1.1-737-g847ba88b+`). All twelve qualified scenes used the exact same
  staged binaries; their SHA-256 values are in each `inputs.json`.
- The suite waited at least 60 seconds between scenes and required every
  monitored sensor to read 50 °C or less (`thermal_state = 0`). The highest
  reading at a launch was 49.47 °C (`cop-day`).

## Results

| Workload | Resolution | FPS | Source |
| --- | ---: | ---: | --- |
| 3DMark05 GT1 | 1024x768 | `53.56` | `.3dr` |
| 3DMark05 GT2 | 1024x768 | `51.51` | `.3dr` |
| 3DMark05 GT3 | 1024x768 | `119.60` | `.3dr` |
| 3DMark06 GT1 | 1280x800 | `31.99` | `.3dr` |
| 3DMark06 GT2 | 1280x800 | `38.60` | `.3dr` |
| 3DMark06 HDR1 | 1280x800 | `85.77` | `.3dr` |
| 3DMark06 HDR2 | 1280x800 | `45.80` | `.3dr` |
| SFIV | 1280x800 | `122.00` | Game result screen |

| CoP scene (1280x720) | Min FPS | Average FPS | Max FPS | Frames |
| --- | ---: | ---: | ---: | ---: |
| Day | `20.26` | `91.62` | `158.20` | 10,737 |
| Night | `25.66` | `93.18` | `185.31` | 10,912 |
| Rain | `23.59` | `103.83` | `208.24` | 12,193 |
| Sunshafts | `21.96` | `85.70` | `149.33` | 10,085 |

The qualified runs reported zero GPU command-buffer errors and zero pipeline
build failures. Relative to the earlier `v0.1.1-733-gc067444e+` sweep
(`benchmarks-h041-1216-1550`, `1602`, `gt2r5`), commit `ec8fc215` stripped
color attachments on depth/shadow-only passes across every workload (e.g.
43,131/119,995 passes in 3DMark06 GT1, 60,773/252,704 in CoP Day, and
58,122/261,599 in CoP Sunshafts) and culled dead clear passes in 3DMark06 GT2
(2,951) and SFIV (302).

## Limits

- Differences from the
  [Sikarugir 10.0 r8 results](baselines-sikarugir10-esync-off-20261215.md)
  combine the Wine runtime, the x86 emulator and newer dxmt9 code.
- The Sikarugir dxmt9 runs used 1280x720 for 3DMark06 and SFIV.
- SFIV displayed score 14996, rank A and an average of 122.00 FPS. Renderer
  sampling over the whole process, including menus and the result screen,
  gave 86.17 FPS from 27,976 intervals. No log line confirmed that MSYNC
  was active.

## Attempts without a score

| Attempt | Outcome |
| --- | --- |
| `ec8fc215` `06-hdr1` | Rendered cleanly (`gpu_command_buffer_errors=0`, 7,740 presents), then timed out waiting for the GUI `Save As` dialog to emit `.3dr`. Re-run `hdr1r2` saved the score. |
| `ec8fc215` `cop-sunshafts` | Exited during startup with X-Ray `Shader 'portal' not found in library` before benchmark entry. Re-run `r2` completed cleanly. |

No earlier attempt in `ec8fc215` produced a score for either retried scene,
so neither value was selected from multiple scored results.
