---
domain: baselines
workload: 3DMark05 + 3DMark06 + SFIV + STALKER CoP + Unigine Heaven
title: "dxmt9 on Sikarugir 11.0 r2 (x86_64 Rosetta 2) on Apple M1"
type: experiment
status: provisional
updated: 2026-12-25
source: experiments/output/benchmarks-sika11-20261225, experiments/output/app-d3d9-sfiv-benchmark-sika11-20261225-sfiv/actual.png, experiments/output/app-d3d9-heaven-benchmark-sika11-20261225-heaven/actual.png
related: docs/performance/baselines/baselines-hadron-arm64-20261225.md, docs/performance/baselines/baselines-hadron-dxvk-kosmickrisp-20261225.md, docs/performance/baselines/baselines-crossover-preview-arm64-20261224.md, docs/performance/baselines/baselines-sikarugir10-esync-off-20261215.md
---

# dxmt9 on Sikarugir 11.0 r2 (x86_64 Rosetta 2) on Apple M1

On 2026-12-25 all 13 locally installed D3D9 benchmark scenes were measured
once each on the latest x86_64 Rosetta 2 Sikarugir runtime
(`WS12WineSikarugir11.0_2` + `Template-1.0.31`, `sika11-20261225`). All 13
scenes passed cleanly with zero GPU/pipeline build errors and zero page faults
(including SFIV under `WINEMSYNC=1`). All values are single observations with
no measured noise band.

## Run conditions

- Machine: MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1.
- Wine: `WS12WineSikarugir11.0_2` (`wine-11.0 (Sikarugir)`, x86_64 under
  Rosetta 2) + `Template-1.0.31` (`experiments/wine/vendor-1.0.31/`),
  `SikarugirAppWine11=1`, `WINEARCH=win64`, `RetinaMode=N`,
  `WINEESYNC=0`, `WINEMSYNC=1`, `perf` profile (`validate=0`,
  `WINEDEBUG=-all`), `layer_acquisition = extescape-v1`.
- Build: `v0.1.1-58-gfb619538+` (`buildtype=release`, `b_lto=true`,
  `b_lto_mode=thin`, TAPI stub link on `build-x86_64-builtin`, ABI hash
  `0x33390a78c9df0711`). Identical staged artifacts ran across all 13 scenes:
  - `lib/wine/x86_64-unix/winemetal_dxmt9.so`:
    `c36a28038d60bcc6eba8d05f94bdc30c11704d47bc193a175f718cf3190f0471`
  - `lib/wine/x86_64-windows/d3d9.dll`:
    `68264ba9902dc6d037bfeddc68be0f13cb1f2f7955e4dd216d29d89ad48b38dc`
  - `lib/wine/x86_64-windows/winemetal_dxmt9.dll`:
    `392cc59766b1fcd863c49c66dfccb8f52d0285eddb4f874333883136e4f54ee1`
  - `lib/wine/i386-windows/d3d9.dll`:
    `0c1f1b14c414b82e785aa88af22b538a5eb3a25495974f5d07844b743501c818`
  - `lib/wine/i386-windows/winemetal_dxmt9.dll`:
    `24a27a171a8cd8be604e1363beccd1e3e6722a8c81123bb0f0315665dfd5ac22`
- Thermal gate: at least 60 seconds cooldown between scenes and all monitored
  sensors at `50 °C` or less (`thermal_state = 0`). Highest pre-launch sensor
  reading was `49.88 °C` (`cop-sunshafts`).

## Results (13 qualified passing scenes)

| Workload | Resolution | `Sikarugir 11 r2` (x86_64 Rosetta) | `Sikarugir 10 r8` (12/15, `ESYNC=0`) | `Hadron 0.4.1` (ARM64 FEX) | `CrossOver Preview` (ARM64 FEX) | GPU CB p50 (ms) | Source |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 3DMark05 GT1 | 1024x768 | `36.08` (`36.079292297`) | `35.50` | `98.82` | `145.73` | `5.533` | `.3dr` |
| 3DMark05 GT2 | 1024x768 | `39.82` (`39.822650909`) | `39.37` | `76.69` | `129.93` | `3.424` | `.3dr` |
| 3DMark05 GT3 | 1024x768 | `85.03` (`85.033599854`) | `84.91` | `194.40` | `251.29` | `5.237` | `.3dr` |
| 3DMark06 GT1 | 1280x800 | `17.20` (`17.198329926`) | `17.24` *(1280x720)* | `67.11` | `102.01` | `3.576` | `.3dr` |
| 3DMark06 GT2 | 1280x800 | `21.50` (`21.503293991`) | `21.52` *(1280x720)* | `73.42` | `112.51` | `4.594` | `.3dr` |
| 3DMark06 HDR1 | 1280x800 | `53.76` (`53.764240265`) | `53.65` *(1280x720)* | `146.12` | `173.42` | `3.977` | `.3dr` |
| 3DMark06 HDR2 | 1280x800 | `17.76` (`17.764781952`) | `17.54` *(1280x720)* | `80.76` | `131.52` | `3.306` | `.3dr` |
| SFIV | 1280x800 | `50.28` | `50.48` *(1280x720)* | `256.75` | — | `0.549` | Result screen (`SCORE: 9086`, `RANK: B`) |
| Unigine Heaven 4.0 (High) | 1280x720 | `15.68` (`15.6764`) | — | `75.40` | — | `1.787` | `heaven_log.html` (`4,105` frames, `261.858 s`) |

| CoP scene (1280x720) | `Sikarugir 11 r2` Min / Avg / Max | `Sikarugir 10 r8` Avg (12/15) | Delta vs Sika 10 | `Hadron 0.4.1` Avg (12/25) | Frames (`Sika 11`) | GPU CB p50 (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Day | `15.68` / `58.39` / `139.18` | `43.03` | `+35.7%` | `121.20` | `6,872` | `3.952` |
| Night | `13.07` / `57.33` / `124.73` | `44.67` | `+28.3%` | `130.93` | `6,764` | `4.047` |
| Rain | `14.35` / `65.58` / `134.43` | `53.65` | `+22.2%` | `148.18` | `7,763` | `3.950` |
| Sunshafts | `11.55` / `58.07` / `128.88` | `41.93` | `+38.5%` | `114.47` | `6,862` | `3.995` |

## Verification notes

- All 13 runs passed with `returncode = 0`, `status = pass`, `failures = []`,
  `gpu_command_buffer_errors = 0`, `pipeline_build_fail_* = 0`,
  `abi-hash handshake OK (0x33390a78c9df0711)`,
  `layer_acquisition = extescape-v1`, `RetinaMode = N`, exact target
  resolutions, and zero `Unhandled page fault` entries. All four CoP scenes
  confirmed `jit=nil`, `debug=nil`.
- **SFIV** (`actual.png`): `SCORE: 9086`, `AVERAGE: 50.28FPS`, `RANK: B`
  (`VirtualApple @ 2.50GHz`, `16383MB`, `NVIDIA GeForce GTX 480`, `1280x800
  60Hz`). Whole-process renderer sampling in `dxmt9.log`, including menus and
  the result screen, reported `56.13 FPS` over `22,351` positive intervals
  (`398,189.697 ms`). The earlier Rosetta MSYNC `004C4F8E` read fault seen on
  2026-12-15 did not reproduce, so no `WINEMSYNC=0` fallback was needed.
- **Unigine Heaven** (`heaven_log.html`): `11:11:56 Phoronix running` ->
  `11:17:55 Phoronix finished`, `Time: 261.858`, `Frames: 4105`,
  `FPS: 15.6764`; `actual.png` (`capture_delay_sec=120`) confirmed crisp,
  uncorrupted 3D rendering (`FPS: 24.51`, `GPU: 17.47ms`, `Metal 4: 548.44MB`).
- **MSYNC log note:** 10 of 13 runs printed `msync: up and running.` in
  `dxmt9.log`; `06-gt1`, `06-hdr1`, and `06-hdr2` did not emit that line in the
  child log (`msync_up=False`) even though `WINEMSYNC=1` was set identically.
  (The launcher ran `tool-winctl-x64.exe` concurrently with the prefix.)
- **Visual inspection:** `sfiv`, `heaven`, `05-gt3`, `06-hdr1`, and `cop-day`
  `actual.png` frames were visually inspected and all show `x86_64` / `Metal 4`
  on the Metal HUD with uncorrupted 3D output.

## Key takeaway and limits

- Under Rosetta 2 (`x86_64`), `3DMark05/06` scores match the 2026-12-15
  `Sikarugir 10.0 r8` run within ~1–2% while `CoP` improved `+22%` to `+38.5%`
  (`WINEMSYNC=1` + newer `dxmt9` commits). Across the full suite, native ARM64
  Wine + FEX (`Hadron 0.4.1` and `CrossOver Preview`) is `1.9x`–`7.4x` faster
  than Rosetta 2 due to CPU translation overhead (note `Heaven` GPU CB p50 is
  only `1.787 ms` at `15.68 FPS`, showing severe Rosetta CPU binding).
- Each value is a single observation with no repeat runs or noise band.
- `The Last Remnant` (`tlr`) is not installed locally and is omitted.
