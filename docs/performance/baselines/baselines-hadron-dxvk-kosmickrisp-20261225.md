---
domain: baselines
workload: 3DMark05 + 3DMark06 + SFIV + STALKER CoP + Unigine Heaven
title: "DXVK v3.2.1 + KosmicKrisp (Vulkan SDK 1.4.370.0) on ARM64 Hadron 0.4.1 on Apple M1"
type: experiment
status: provisional
updated: 2026-12-25
source: experiments/output/benchmarks-h041-20261225-dxvk, experiments/output/app-d3d9-sfiv-benchmark-h041-20261225-dxvk-sfiv/actual.png, experiments/output/app-d3d9-heaven-benchmark-h041-20261225-dxvk-heaven/actual.png
related: docs/performance/baselines/baselines-hadron-arm64-20261225.md, docs/performance/baselines/baselines-hadron-arm64-20261216.md, README.md
---

# DXVK v3.2.1 + KosmicKrisp on ARM64 Hadron 0.4.1 on Apple M1

On 2026-12-25 all 13 locally installed D3D9 benchmark scenes were measured
once each on `hadron-0.4.1` with `DXVK v3.2.1-gplasync` and LunarG Vulkan SDK
`1.4.370.0` `KosmicKrisp 26.99.99` (`h041-20261225-dxvk`), matching the FEX,
sync, resolution, and thermal conditions of the
[2026-12-25 dxmt9 Hadron baseline](baselines-hadron-arm64-20261225.md). All
values are single observations with no measured noise band.

## Run conditions

- Machine: MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1.
- Wine: `hadron-0.4.1`
  (`Hadron 0.4.1-b987338b / wine-11.22-57-g7b181b4db7 / FEX-2611.1-12-ge77f0c2`),
  `perf` profile (`WINEDEBUG=-all`), `RetinaMode=N`, `WINEESYNC=0`,
  `WINEMSYNC=1` (SFIV only) / `0` (all others), `FEX_DYNAMICL1CACHE=0`
  (`--fex-l1 fixed`), `FEX_X87REDUCEDPRECISION=1`, `FEX_DISKCACHE=1`.
- DXVK: `Sikarugir-App/DXVK v3.2.1-gplasync` (`DXVK_ASYNC` unset, `d3d9=n`
  override, shader cache persisted per suite at
  `experiments/output/benchmarks-h041-20261225-dxvk/cache/`):
  - `x32/d3d9.dll`:
    `16d01199f492f476434499ef8bf380e5c02a330237b1c74375c1caa3a03c2aa1`
- Vulkan driver: LunarG Vulkan SDK `1.4.370.0` `KosmicKrisp 26.99.99`
  (confirmed via both `*_d3d9.log` and `lsof` mapping on all 13 guest
  executables):
  - `lib/libvulkan_kosmickrisp.dylib`:
    `203db13e0833ce5022cfce17397eaf036412eb0d340438e7c07edbd111a247b5`
- Note: `3DMark06` prefix `OpenAL32.dll` was restored from its native x86
  backup (`openal32.dll.dxca_orig`) to match the `dxmt9` prefix; `CoP` kept its
  intentional `dxca` audio staging. `Unigine Heaven` used a cloned
  `hadron-0.4.1-dxvk/app-d3d9-heaven-benchmark` prefix.
- Thermal gate: at least 60 seconds cooldown between scenes and all monitored
  sensors at `50 °C` or less (`thermal_state = 0`). Highest pre-launch sensor
  reading was `49.62 °C` (`06-hdr1`).

## Results: `dxmt9` vs `DXVK / KosmicKrisp` (2026-12-25, apples-to-apples)

| Workload | Resolution | `dxmt9` (12/25) | `DXVK / KK` (12/25) | `dxmt9` vs `DXVK / KK` | `DXVK / KK` (12/16) | Source |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| 3DMark05 GT1 | 1024x768 | `98.82` | `86.77` (`86.768692017`) | `+13.9%` | `42.17` | `.3dr` |
| 3DMark05 GT2 | 1024x768 | `76.69` | `69.37` (`69.373664856`) | `+10.6%` | `41.47` | `.3dr` |
| 3DMark05 GT3 | 1024x768 | `194.40` | `114.73` (`114.730377197`) | `+69.4%` | `84.72` | `.3dr` |
| 3DMark06 GT1 | 1280x800 | `67.11` | `56.75` (`56.749694824`) | `+18.3%` | `21.57` | `.3dr` |
| 3DMark06 GT2 | 1280x800 | `73.42` | `62.60` (`62.600784302`) | `+17.3%` | `36.41` | `.3dr` |
| 3DMark06 HDR1 | 1280x800 | `146.12` | `40.88` (`40.881046295`) | `3.57x` (`+257.4%`) | `42.36` | `.3dr` |
| 3DMark06 HDR2 | 1280x800 | `80.76` | `46.08` (`46.076713562`) | `+75.3%` | `42.59` | `.3dr` |
| SFIV | 1280x800 | `256.75` | `13.31` | `19.29x` | `14.57` | Result screen (`SCORE: 6040`, `RANK: E`) |
| Unigine Heaven 4.0 (High) | 1280x720 | `75.40` | `45.87` (`45.8701`) | `+64.4%` | — | `heaven_log.html` (`11,960` frames, `260.737 s`) |

| CoP scene (1280x720) | `dxmt9` Min / Avg / Max | `DXVK / KK` Min / Avg / Max | `dxmt9` vs `DXVK / KK` (Avg) | `DXVK / KK` Frames | `DXVK / KK` Avg (12/16) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Day | `59.64` / `121.20` / `180.84` | `65.52` / `88.06` / `99.45` | `+37.6%` | `10,320` | `79.01` |
| Night | `56.93` / `130.93` / `230.96` | `54.85` / `98.23` / `120.86` | `+33.3%` | `11,524` | `82.44` |
| Rain | `60.07` / `148.18` / `256.20` | `74.54` / `103.96` / `123.28` | `+42.5%` | `12,196` | `92.18` |
| Sunshafts | `51.83` / `114.47` / `160.27` | `57.39` / `79.34` / `90.33` | `+44.3%` | `9,299` | `72.28` |

## Verification notes

- Every one of the 13 DXVK scenes confirmed `Driver: KosmicKrisp 26.99.99`,
  `DXVK-Sikarugir: v3.2.1-gplasync`, `dxvk_errors = 0`,
  `VK_PRESENT_MODE_IMMEDIATE_KHR`, exact swapchain sizes, `RetinaMode = N`,
  `FEX_DYNAMICL1CACHE = 0`, and `lsof` mapping of
  `libvulkan_kosmickrisp.dylib` by the guest executable. All four CoP scenes
  confirmed `jit=nil`, `debug=nil`.
- **SFIV anomaly (consistent with 2026-12-16):** `actual.png` showed
  `SCORE: 6040`, `AVERAGE: 13.31FPS`, `RANK: E` (Metal HUD reported
  `App: 7.38GB`, `Metal 4: 790.90MB`, `GPU: 2.10ms` on the result screen; vs
  `14.57 FPS` on 2026-12-16). Root cause of the low DXVK/KosmicKrisp SFIV
  throughput and elevated app memory footprint was not investigated.
- **Unigine Heaven runner flag:** `run_experiment.py` exited `1` solely because
  its `dxmt9`-oriented launcher marker check did not observe
  `[heaven] phoronix=running` in stdout (`failures: ["Heaven auto run did not
  confirm phoronix=running"]`). The actual benchmark completed cleanly:
  `heaven_log.html` recorded `09:46:24 Phoronix running` -> `09:51:13 Phoronix
  finished`, `Time: 260.737`, `Frames: 11960`, `FPS: 45.8701`, `dxvk_errors=0`,
  and `actual.png` (`capture_delay_sec=120`) showed crisp, uncorrupted 3D
  rendering (`FPS: 43.76`, `GPU: 22.44ms`, `Metal 4: 698.68MB`).
- **Visual inspection:** `sfiv`, `heaven`, `05-gt3`, `06-hdr1`, and `cop-day`
  `actual.png` screenshots were inspected directly and confirmed uncorrupted.

## Limits

- Single run per scene with no repeat trials or noise band.
- Shader caches were not equalized between `dxmt9` and `DXVK / KosmicKrisp`.
- `The Last Remnant` (`tlr`) is not installed locally and is omitted from both
  runs.
- Relative to 2026-12-16 DXVK/KosmicKrisp, the 2026-12-25 runs enabled
  `FEX_X87REDUCEDPRECISION=1` and `FEX_DYNAMICL1CACHE=0`, which lifted
  CPU-bound workloads (`3DMark05 GT1/GT2`, `3DMark06 GT1/GT2`, and `CoP`)
  substantially while GPU-bound scenes (`3DMark06 HDR1/HDR2`) stayed near
  their 2026-12-16 levels.
