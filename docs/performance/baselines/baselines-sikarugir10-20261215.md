---
domain: baselines
workload: 3DMark05 + 3DMark06 + SFIV + STALKER CoP
title: "Sikarugir 10.0 sweep — recovered results and evidence limits"
type: experiment
status: provisional
updated: 2026-12-15
source: experiments/output/bench-sikarugir10-20261214/results.json; experiments/output/bench-sikarugir10-20261214
related: docs/performance/baselines/overview.md; README.md
---

# Sikarugir 10.0 sweep — recovered results and evidence limits

The sweep started on 2026-12-14 at 23:59 and its last recorded attempt finished
on 2026-12-15 at 11:53. There are 44 measurement attempts and six warm-ups.
Among measurement attempts, the runner labels 24 `ok`, eight `parse_failed`,
and 12 `missing_result`. Of the 24 `ok` entries, 21 have benchmark result
files; the other three are SFIV screenshot observations.

These are provisional single-run observations. The bundle does not retain
per-run `profile`, Wine manifest identity, staged-build hashes, WSI/ABI
qualification, or renderer error-counter snapshots. Its dxmt9 logs are empty
and `dxmt9_sampling` objects contain no samples. The run-set name identifies
Sikarugir 10.0, but cannot independently establish the exact runtime/build
loaded in every process. The results must not be promoted to a qualified
performance or rendering-correctness baseline from `status: ok` alone.

All artifact paths below are relative to
`experiments/output/bench-sikarugir10-20261214/`.

## Stack and measurement conditions

- DXVK logs identify `DXVK-Sikarugir: v3.2.1-gplasync`, x86 clang 23.1.6,
  and `Apple M1 (KosmicKrisp 26.99.99)`. Evidence includes
  `3dmark05__dxvk-kk__gt1__meas/3DMark05_d3d9.log` and
  `cop__dxvk-kk__day__warm/xrEngine_d3d9.log`. This is a different stack
  from the historical D9VK/MoltenVK reference.
- Each measurement has a cooldown record: 60.4–135.9 seconds waited,
  thermal state 0, SoC temperature 47.1–51.0 °C. These records do not establish
  the temperature throughout the measured scene or a repeat-run noise band.
- Warm-up entries exist for DXVK's 3DMark05 GT1, 3DMark06 GT1, SFIV, and
  CoP Day, plus upstream DXMT's CoP D3D10/D3D11 Day attempts. There is no
  separate warm-up entry for every measured scene or backend.
- The earlier README mixed 2026-08 references with 2026-12-13/14 dxmt9
  refreshes. Runtime, observer, settings, and build-provenance differences
  prevent interpreting this sweep as a controlled regression or improvement.

## 3DMark

FPS below was checked against each measured directory's `Result.xml` and
rounded to three decimals. The `.3dr` files are retained alongside the XML.
3DMark05 uses 1024x768 for all three backends; dxmt9 3DMark06 uses 1280x720.
XML settings specify no AA, optimal filtering, and shader model 3.0.

| Workload | dxmt9 | DXVK / KosmicKrisp | WineD3D |
| --- | ---: | ---: | ---: |
| 3DMark05 GT1 | 30.101 | 28.430 | 13.070 |
| 3DMark05 GT2 | 32.311 | 32.084 | 10.591 |
| 3DMark05 GT3 | 62.621 | 58.622 | 18.216 |
| 3DMark06 GT1 | 14.644 | — | — |
| 3DMark06 GT2 | 18.009 | — | — |
| 3DMark06 HDR1 | 39.167 | — | — |
| 3DMark06 HDR2 | 15.102 | — | — |

Source directories use `<app>__<backend>__<lane>__meas`, where app is
`3dmark05` or `3dmark06`, backend is `dxmt9`, `dxvk-kk`, or `wined3d`,
and lane is `gt1`, `gt2`, `gt3`, `hdr1`, or `hdr2` as applicable. Earlier
attempt artifacts can coexist in a directory: the dxmt9 3DMark05 GT1
directory has two `.3dr` files. The table uses the current `Result.xml`,
which agrees with `results.json:fps_3dr` at its stored precision.

The dxmt9 3DMark06 directories also retain `winctl_before.txt` and
`winctl_after.txt`, supporting GUI test selection in Advanced Edition.
The comparison backends have eight `parse_failed` entries, null FPS and
resolution fields, and no saved `.3dr`/XML results. Their approximately
100-second process durations are not scene FPS evidence. The artifacts do
not establish whether the underlying cause was launch, selection, or result
collection failure.

The observed 3DMark05 dxmt9/DXVK deltas are +5.9%, +0.7%, and +6.8% for
GT1/GT2/GT3. These describe the recorded points; they are not repeat-qualified
performance wins. Benchmark frame counts and scene wall intervals are not
retained separately, so no renderer sampling estimate is substituted.

## Street Fighter IV

Read `AVERAGE`, not instantaneous `FPS`, from each
`sfiv__<backend>__benchmark__meas/sfiv_final.png`.

| Backend | Overlay average FPS | Instantaneous FPS | Display mode | Process elapsed seconds |
| --- | ---: | ---: | --- | ---: |
| dxmt9 | 16.09 | 13.59 | 1280x720 @ 60 Hz | 273.20 |
| DXVK / KosmicKrisp | 13.18 | 13.17 | 1280x800 @ 60 Hz | 272.89 |
| WineD3D | 5.04 | 2.68 | 1280x800 @ 60 Hz | 273.45 |

The screenshots still show the benchmark scene/round state, not a completed
benchmark score report. Process duration is not the overlay's exact averaging
interval; no sample count or positive-wall interval is available. The dxmt9
mode differs from both comparison modes, so no renderer speedup percentage
is assigned. These observations also differ from the earlier README's
300-second dxmt9 frame-sampling and 240-second comparison-overlay observers.

## S.T.A.L.K.E.R.: Call of Pripyat

The saved `requested.ltx` files contain the High preset overrides,
`renderer_r2.5`, a 1280x720 window, VSync off, `snd_targets 32`, and
`snd_efx off`. Successful runs' `xray_dididi.log` files record
`-max-threads 2` and OpenAL Soft with EAX/EFX unavailable.

The aggregate JSON has a field-order parsing error. For example,
`cop__dxmt9__day__meas/daybenchmark.result` contains:

```ini
[general]
average = 15.592978
max = 51.132355
min = 4.663636
```

But `results.json` labels those values `min_fps=15.6`, `avg_fps=51.1`,
and `max_fps=4.7`. The same rotation affects every populated CoP entry.
The following table reads named keys from `[general]`; the original JSON
is preserved as collected. Frame counts come from `[per_frame_stats]`.

| Scene | Backend | Min FPS | Average FPS | Max FPS | Frames |
| --- | --- | ---: | ---: | ---: | ---: |
| Day | dxmt9 | 4.664 | 15.593 | 51.132 | 2057 |
| Day | DXVK / KosmicKrisp | 4.027 | 16.966 | 53.351 | 2199 |
| Night | dxmt9 | 4.723 | 15.415 | 55.492 | 2073 |
| Night | DXVK / KosmicKrisp | 4.196 | 16.028 | 79.277 | 2180 |
| Rain | dxmt9 | 4.807 | 16.653 | 64.549 | 2163 |
| Rain | DXVK / KosmicKrisp | 5.276 | 17.866 | 69.642 | 2311 |
| Sunshafts | dxmt9 | 4.064 | 15.341 | 49.978 | 2030 |
| Sunshafts | DXVK / KosmicKrisp | 3.569 | 16.175 | 66.749 | 2268 |

Source: `cop__<backend>__<scene>__meas/<scene>benchmark.result`.
The observed dxmt9 average is 3.8–8.1% below DXVK across these four runs.
The Day warm-up result is excluded.

WineD3D, upstream DXMT D3D10 (`renderer_r3`), and upstream DXMT D3D11
(`renderer_r4`) each have four `missing_result` measurement attempts, around
321.7 seconds per attempt. Their directories lack scene result files and
have empty engine logs. OpenAutomate plugin-loading messages alone do not
isolate the cause: successful D3D9 runs also emit OpenAutomate errors before
using the native benchmark path. No FPS or API compatibility verdict is
assigned to those missing-result lanes.

## Remaining evidence before baseline promotion

Recover or rerun the missing 3DMark06 and CoP comparison results; retain the
effective profile, exact runtime and staged hashes, WSI/ABI evidence, and
renderer counters. Match SFIV modes and observers, correct CoP aggregation
by field name, and collect repeated measurements before making a performance
decision. The present audit changes documentation only and does not rerun
the benchmarks or repair the external sweep harness.
