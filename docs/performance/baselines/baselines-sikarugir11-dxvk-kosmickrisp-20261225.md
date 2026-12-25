---
domain: baselines
workload: 3DMark05 + 3DMark06 + SFIV + STALKER CoP + Unigine Heaven
title: "DXVK v3.2.1 + KosmicKrisp (Template-1.0.31, x86_64) on Sikarugir 11.0 r2 on Apple M1"
type: experiment
status: provisional
updated: 2026-12-25
source: experiments/output/benchmarks-sika11-20261225-dxvk, experiments/output/app-d3d9-sfiv-benchmark-sika11-20261225-dxvk-sfiv/actual.png, experiments/output/app-d3d9-heaven-benchmark-sika11-20261225-dxvk-heaven/actual.png
related: docs/performance/baselines/baselines-sikarugir11-x86_64-20261225.md, docs/performance/baselines/baselines-hadron-dxvk-kosmickrisp-20261225.md, docs/performance/baselines/baselines-sikarugir10-esync-off-20261215.md, README.md
---

# DXVK v3.2.1 + KosmicKrisp on Sikarugir 11.0 r2 (x86_64 Rosetta 2) on Apple M1

On 2026-12-25 all 13 locally installed D3D9 benchmark scenes were measured
once each on `WS12WineSikarugir11.0_2` + `Template-1.0.31` (x86_64 Rosetta 2)
with `DXVK v3.2.1-gplasync` and the latest x86_64 KosmicKrisp driver shipped
in `Sikarugir-App/Template-1.0.31` (`sika11-20261225-dxvk`), matching the sync,
resolution, audio-staging order, and thermal conditions of the
[2026-12-25 dxmt9 Sikarugir 11.0 baseline](baselines-sikarugir11-x86_64-20261225.md).
All values are single observations with no measured noise band.

## Run conditions

- Machine: MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1.
- Wine: `WS12WineSikarugir11.0_2` (`wine-11.0 (Sikarugir)`, x86_64 under
  Rosetta 2) + `Template-1.0.31` (`experiments/wine/vendor-1.0.31/`),
  `SikarugirAppWine11=1`, `WINEARCH=win64`, `RetinaMode=N`,
  `WINEESYNC=0`, `WINEMSYNC=1`, `perf` profile (`WINEDEBUG=-all`).
  The pre-existing DXCA audio staging in `experiments/wine/sikarugir-11.0/`
  was restored to its original Wine state before `05-gt1` so `05..sfiv` ran
  with original Wine audio, `cop-day` automatically re-staged DXCA audio via
  `exp_stage_dxca`, and `cop-night..heaven` followed — matching
  `sika11-20261225`.
- Prefixes: APFS CoW clones under `experiments/prefixs/sikarugir-11.0-dxvk/`
  with `DXVK v3.2.1-gplasync` staged into both `syswow64/d3d9.dll` and
  `system32/d3d9.dll` (`d3d9=n` override, `DXVK_ASYNC` unset, shader cache
  persisted at `experiments/output/benchmarks-sika11-20261225-dxvk/cache/`):
  - `x32/d3d9.dll`:
    `16d01199f492f476434499ef8bf380e5c02a330237b1c74375c1caa3a03c2aa1`
  - `x64/d3d9.dll`:
    `7f292305bdce554d39126614a34921974536e2950fda6c1f40ca3acdc2100107`
- Vulkan driver: latest available **x86_64** KosmicKrisp from
  `Sikarugir-App/Template-1.0.31` (2026-12-14; `Mesa 27.0.0-devel
  (git-738cc953de)`, reports `Driver : KosmicKrisp 26.99.99` to DXVK; LunarG
  Vulkan SDK `1.4.370.0` ships an `arm64`-only `libvulkan_kosmickrisp.dylib`
  and cannot load inside x86_64 Rosetta 2 Wine, while
  `Sikarugir-App/mesa-kosmickrisp` stopped at `20261128_1`):
  - `experiments/wine/vendor-1.0.31/libvulkan_kosmickrisp.dylib`:
    `7b8956e388987d2f166fb1915055e03c418f25ad48564c5b05a55964d910816e`
- Thermal gate: at least 60 seconds cooldown between scenes and all monitored
  sensors at `50 °C` or less (`thermal_state = 0`). Highest pre-launch sensor
  reading was `49.95 °C` (`cop-sunshafts`).

## Results: `dxmt9` vs `DXVK / KosmicKrisp` on Sikarugir 11.0 (2026-12-25)

| Workload | Resolution | `dxmt9` (Sika 11) | `DXVK / KK` (Sika 11) | `dxmt9` vs `DXVK / KK` | `DXVK / KK` (Sika 10, 12/15) | `DXVK / KK` (Hadron 0.4.1, 12/25) | Source |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 3DMark05 GT1 | 1024x768 | `36.08` | `33.92` (`33.921508789`) | `+6.4%` | `34.67` | `86.77` | `.3dr` |
| 3DMark05 GT2 | 1024x768 | `39.82` | `37.30` (`37.299716949`) | `+6.8%` | `38.19` | `69.37` | `.3dr` |
| 3DMark05 GT3 | 1024x768 | `85.03` | `72.33` (`72.326873779`) | `+17.6%` | `78.29` | `114.73` | `.3dr` |
| 3DMark06 GT1 | 1280x800 | `17.20` | `16.58` (`16.575063705`) | `+3.8%` | `16.44` | `56.75` | `.3dr` |
| 3DMark06 GT2 | 1280x800 | `21.50` | `20.63` (`20.632514954`) | `+4.2%` | `20.91` | `62.60` | `.3dr` |
| 3DMark06 HDR1 | 1280x800 | `53.76` | `39.36` (`39.362731934`) | `+36.6%` | `40.06` | `40.88` | `.3dr` |
| 3DMark06 HDR2 | 1280x800 | `17.76` | `17.25` (`17.248977661`) | `+3.0%` | `17.37` | `46.08` | `.3dr` |
| SFIV | 1280x800 | `50.28` | `14.48` | `3.47x` (`+247.2%`) | `24.46` *(272s overlay)* | `13.31` | Result screen (`SCORE: 6135`, `RANK: E`) |
| Unigine Heaven 4.0 (High) | 1280x720 | `15.68` | `14.98` (`14.9775`) | `+4.7%` | — | `45.87` | `heaven_log.html` (`3,922` frames, `261.859 s`) |

| CoP scene (1280x720) | `dxmt9` (Sika 11) Min / Avg / Max | `DXVK / KK` (Sika 11) Min / Avg / Max | `dxmt9` vs `DXVK / KK` (Avg) | `DXVK / KK` Frames | `DXVK / KK` Avg (Sika 10, 12/15) | `DXVK / KK` Avg (Hadron 0.4.1, 12/25) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Day | `15.68` / `58.39` / `139.18` | `13.25` / `54.47` / `102.53` | `+7.2%` | `6,452` | `56.25` | `88.06` |
| Night | `13.07` / `57.33` / `124.73` | `12.78` / `57.03` / `114.10` | `+0.5%` | `6,802` | `57.32` | `98.23` |
| Rain | `14.35` / `65.58` / `134.43` | `13.78` / `65.77` / `125.41` | `-0.3%` | `7,784` | `64.73` | `103.96` |
| Sunshafts | `11.55` / `58.07` / `128.88` | `11.80` / `54.18` / `92.60` | `+7.2%` | `6,427` | `54.61` | `79.34` |

## Verification notes

- All 13 DXVK runs confirmed `DXVK-Sikarugir: v3.2.1-gplasync`,
  `Driver : KosmicKrisp 26.99.99`, `dxvk_errors = 0`,
  `VK_PRESENT_MODE_IMMEDIATE_KHR`, exact swapchain sizes, `RetinaMode = N`,
  zero `abi-hash handshake OK` entries (`dxmt9` builtin not loaded), zero
  `Unhandled page fault` entries, and `lsof` mapping of
  `vendor-1.0.31/libvulkan_kosmickrisp.dylib` by the guest executable. All
  four CoP scenes confirmed `jit=nil`, `debug=nil`.
- **SFIV anomaly reproduces across runtimes:** `actual.png` (`capture=780 s`)
  showed `SCORE: 6135`, `AVERAGE: 14.48FPS`, `RANK: E`, `1280x800 60Hz`
  (Metal HUD: `x86_64`, `Metal 4`, `Metal 4: 462.31MB`, `App: 9.01GB`,
  `GPU: 2.12ms` on the result screen). Together with Hadron 0.4.1
  (`13.31 FPS`, `App: 7.38GB`), this confirms the low DXVK/KosmicKrisp SFIV
  throughput and elevated app memory footprint occur under both ARM64 FEX and
  x86_64 Rosetta 2. No `WINEMSYNC=0` fallback was needed.
- **Unigine Heaven runner flag:** `run_experiment.py` exited `1` solely because
  its `dxmt9`-oriented launcher marker check did not observe
  `[heaven] phoronix=running` in stdout (`failures: ["Heaven auto run did not
  confirm phoronix=running"]`), identically to `h041-20261225-dxvk`.
  `heaven_log.html` recorded `13:53:58 Phoronix running` -> `13:59:57 Phoronix
  finished`, `Time: 261.859`, `Frames: 3922`, `FPS: 14.9775`, `dxvk_errors=0`,
  and `actual.png` (`capture_delay_sec=120`) confirmed crisp, uncorrupted 3D
  rendering (`FPS: 23.62`, `GPU: 15.46ms`, `Metal 4: 683.97MB`, `App: 1.47GB`).
- **MSYNC log note:** 10 of 13 runs emitted `msync: up and running.` in
  `dxmt9.log`; `06-gt1`, `06-gt2`, and `06-hdr1` did not emit that line in the
  child log even though `WINEMSYNC=1` was set identically (same `tool-winctl`
  ordering pattern observed on `sika11-20261225`).
- **Visual inspection:** `sfiv`, `heaven`, `05-gt3`, `06-hdr1`, `cop-night`,
  `cop-rain`, and `cop-sunshafts` `actual.png` captures all show `x86_64` /
  `Metal 4` on the Metal HUD with crisp, uncorrupted 3D output (`cop-day` was
  captured at `105 s` on the loading screen, `Tip #49`, `Metal 4: 1.38GB`).
- **Smoke test:** `conf-d3d9-triangle` rendered a clean green triangle on
  `DXVK-Sikarugir: v3.2.1-gplasync` / `KosmicKrisp 26.99.99` with `0` errors
  and no `dxmt9` handshake (`experiments/output/conf-d3d9-triangle-sika11-20261225-dxvk-smoke/`).

## Key takeaway and limits

- On Sikarugir 11.0 (Rosetta 2), `dxmt9` is ahead of `DXVK / KosmicKrisp` on
  12 of 13 scenes (`+3.0%` to `+36.6%` on 3DMark/Heaven, `+7.2%` on CoP
  Day/Sunshafts, `3.47x` on SFIV), with CoP Night (`+0.5%`) and Rain (`-0.3%`)
  effectively tied within single-run noise.
- Rosetta 2 CPU translation keeps both `dxmt9` and `DXVK / KosmicKrisp`
  tightly CPU-bound across `3DMark06`, `CoP`, and `Heaven` compared with
  ARM64 Hadron 0.4.1 (`06-hdr1` stays near `~40 FPS` for DXVK/KosmicKrisp on
  both runtimes, indicating GPU binding there).
- Single run per scene with no repeat trials or noise band; shader caches were
  not equalized between `dxmt9` and `DXVK / KosmicKrisp`.
- `The Last Remnant` (`tlr`) is not installed locally and is omitted.
