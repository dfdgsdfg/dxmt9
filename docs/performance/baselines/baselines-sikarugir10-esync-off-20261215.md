---
domain: baselines
workload: 3DMark05 + 3DMark06 + SFIV + STALKER CoP
title: "Sikarugir 10.0 r8 with ESYNC off on Apple M1"
type: experiment
status: provisional
updated: 2026-12-15
source: experiments/output/bench-sika10-comparisons-esync-off-20261215/results.json, experiments/output/bench-sika10-comparisons-esync-off-20261215/temperatures.jsonl, experiments/output/bench-sika10-dxmt9-esync-off-20261215/results.json, experiments/output/bench-sika10-dxmt9-esync-off-20261215/temperatures.jsonl, experiments/output/sfiv-msync-20261215/results.json, experiments/output/sfiv-msync-20261215/baseline.json
related: docs/performance/baselines/overview.md, README.md
---

# Sikarugir 10.0 r8 with ESYNC off on Apple M1

On 2026-12-15 the catalogue runner collected 21 3DMark scene scores, 12 CoP
result files and three SFIV overlay averages. Each cell represents a single
observation on the same 16 GB M1 MacBook Air. There were no separate warm-ups
in this series. Cache state and run-to-run variation remain uncontrolled.

## Run conditions

- All launches used `perf` and `WINEESYNC=0`. The runner waited at least
  60.667 seconds from one exit to the next start. The highest CPU, GPU or
  SoC temperature at launch was 49.94 °C. Temperatures during scenes can be higher.
- The dxmt9 build was `736d71e8`. The runner recorded the staged binaries
  and the logs confirmed the Wine Metal ABI handshake. The comparison runs
  used separate prefixes and a Wine tree without dxmt9. The Wine launcher,
  wineserver and `winemac.so` hashes matched across both trees.
- DXVK loaded native x86 D3D9. Its device logs identify DXVK-Sikarugir
  `v3.2.1-gplasync` and Apple M1 with KosmicKrisp `26.99.99`. WineD3D used
  the `gl` renderer and loaded builtin `d3d9`, `wined3d` and `opengl32`.
  The comparison runs enabled DLL load logging. Captures show different
  points in each run, including a loading screen for dxmt9 CoP Day. They
  do not establish frame-by-frame rendering equivalence.

## 3DMark scene FPS

| Workload | dxmt9 / Metal | DXVK / KosmicKrisp | WineD3D / OpenGL |
| --- | ---: | ---: | ---: |
| 3DMark05 GT1 | `35.50` | `34.67` | `28.39` |
| 3DMark05 GT2 | `39.37` | `38.19` | `26.38` |
| 3DMark05 GT3 | `84.91` | `78.29` | `53.23` |
| 3DMark06 GT1 | `17.24` | `16.44` | `14.85` |
| 3DMark06 GT2 | `21.52` | `20.91` | `17.09` |
| 3DMark06 HDR1 | `53.65` | `40.06` | `18.93` |
| 3DMark06 HDR2 | `17.54` | `17.37` | `11.00` |

Each saved `.3dr` contains a UTF-16 `Result.xml` with one positive FPS value
for the selected scene. 3DMark05 used 1024x768 on all backends. 3DMark06
used 1280x720 on dxmt9 and 1280x800 on DXVK and WineD3D. The 06 Advanced
Edition runs selected one test through the GUI and saved the local score.

The first DXVK 06 GT1 attempt stayed at the menu because `tool-winctl`
could not load `libc++.dll` and `libunwind.dll`. After installing those
dependencies in both comparison prefixes, the retry saved the GT1 result
under `dxvk-06-gt1-r2`. The menu capture contributes no FPS value.

## Street Fighter IV

| Backend | Displayed mode | Overlay FPS | Process time (s) |
| --- | ---: | ---: | ---: |
| dxmt9 / Metal | 1280x720 | 50.48 | 300.70 |
| DXVK / KosmicKrisp | 1280x800 | 24.46 | 301.22 |
| WineD3D / OpenGL | 1280x800 | 24.77 | 300.69 |

Each prefix requested 1280x720, variable frame rate and VSync off. The
table uses the displayed resolution and the game's `AVERAGE` at the scheduled
272-second capture. All three processes timed out at about 300 seconds.
The captures show the benchmark in progress. Scene progress and display mode
limit comparisons. The dxmt9 log separately records 15,046 positive
`wall_ms` samples over 295.734 seconds, averaging 50.88 FPS.

The README at `736d71e8` reported 70.2 FPS for dxmt9 using renderer sampling on
Sikarugir CX 24.0.7 with `WINEESYNC=1` and VSync off. Wine version and synchronization
settings changed together, so the two runs cannot isolate a renderer regression.

### SFIV with MSYNC on dxmt9

The follow-up runs kept ESYNC and VSync off, set `RenderingThread=ON` and
used a 1280x720 window. Each MSYNC run logged `msync: up and running.`
The 48-second in-game average rose from 48.15 to 82.48 FPS. Over the
72-second diagnostic, renderer sampling gave 50.41 FPS with MSYNC off
and 73.52 FPS with MSYNC on.

Both longer MSYNC runs hit a read fault at `004C4F8E` while accessing
`00000048`. The runner reported `pass` because it accepted the timeout
while the Wine debugger was open. Neither run yielded a usable 272-second
average or a final score. An earlier CX 24.0.7 run also logged this fault,
so these observations do not establish its cause.

| MSYNC run | Positive frame samples | Sampled seconds | Renderer FPS | Median frame time (ms) |
| --- | ---: | ---: | ---: | ---: |
| Short diagnostic | 5,006 | 68.088 | 73.52 | 5.61 |
| Long run 1 before the fault | 15,011 | 218.770 | 68.62 | 6.40 |
| Long run 2 before the fault | 14,961 | 218.308 | 68.53 | 6.31 |

After inspecting the failures, we compared the first 14,000 positive
`wall_ms` samples in each long run. This approximates the same scene
progress. The renderer averaged 51.18 FPS with MSYNC off and 71.08 and
70.91 FPS with it on. The share of frames over 25 ms fell from 34.2% to
18.3% and 18.4%. The local directory `experiments/output/sfiv-msync-20261215/`
contains `baseline.json`, `results.json`, the Wine logs and the captures.

## Call of Pripyat

| Scene | Backend | Min FPS | Average FPS | Max FPS | Frames |
| --- | --- | ---: | ---: | ---: | ---: |
| Day | dxmt9 / Metal | `10.90` | `43.03` | `105.67` | 5,076 |
| Day | DXVK / KosmicKrisp | `11.01` | `56.25` | `102.79` | 6,667 |
| Day | WineD3D / OpenGL | `5.16` | `11.89` | `38.24` | 1,714 |
| Night | dxmt9 / Metal | `10.65` | `44.67` | `121.78` | 5,303 |
| Night | DXVK / KosmicKrisp | `8.66` | `57.32` | `116.32` | 6,805 |
| Night | WineD3D / OpenGL | `4.28` | `11.97` | `39.01` | 1,736 |
| Rain | dxmt9 / Metal | `12.17` | `53.65` | `126.62` | 6,347 |
| Rain | DXVK / KosmicKrisp | `10.25` | `64.73` | `127.08` | 7,687 |
| Rain | WineD3D / OpenGL | `4.88` | `13.69` | `37.62` | 1,852 |
| Sunshafts | dxmt9 / Metal | `11.20` | `41.93` | `101.59` | 4,947 |
| Sunshafts | DXVK / KosmicKrisp | `16.37` | `54.61` | `93.82` | 6,460 |
| Sunshafts | WineD3D / OpenGL | `4.53` | `11.62` | `37.54` | 1,689 |

All 12 runs used the same High preset configuration, D3D9 `renderer_r2.5`,
1280x720 window, `-max-threads 2`, `snd_targets 32` and `snd_efx off`.
The parser reads `min`, `average` and `max` by name under `[general]`
and counts entries under `[per_frame_stats]`. The README at `736d71e8` recorded
14.2 / 41.0 / 103.3 FPS for dxmt9 Day under the previous setup.

## Local evidence

The combined `results.json` in
`experiments/output/bench-sika10-comparisons-esync-off-20261215/`
maps each backend and scene to the source file, SHA-256, run timing,
temperature and capture directory. The `dxmt9` link points to
`experiments/output/bench-sika10-dxmt9-esync-off-20261215/`.
Each directory retains `queue.log` and `temperatures.jsonl`. The comparison
directory also contains `captures.jpg` and `validate.py`.

The [earlier sweep audit](baselines-sikarugir10-20261215.md) preserves the
44 previous attempts and their missing results separately.
