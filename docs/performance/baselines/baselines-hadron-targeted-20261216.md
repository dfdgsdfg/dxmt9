---
domain: baselines
workload: 3DMark05 GT2 + 3DMark06 GT2 + SFIV
title: "Targeted Hadron measurements for indexed constants and pipeline reuse"
type: experiment
status: provisional
updated: 2026-12-16
source: experiments/output/benchmarks-h041-p04-1216, experiments/output/benchmarks-h041-p04-target-1216, experiments/output/benchmarks-h041-1216-ec8fc215, experiments/output/benchmarks-h041-1216-mtld3d0191, experiments/output/benchmarks-h041-1216-dxvk, experiments/output/mtld3d-p0-p4-20261216/{summary.json,analyze.py,sfiv-score.json,flat-cost.log,memo-cost.log}, experiments/output/mtld3d-p0-p4-20261216/candidate-shape-{3dmark05,3dmark06,sfiv}/report.json
related: docs/performance/baselines/overview.md, docs/performance/baselines/baselines-hadron-arm64-20261216.md, specs/backend/direct-wire-encode/spec.md, tests/conformance/d3d9/evidence/command-stream-20261216.md
---

# Targeted Hadron measurements for indexed constants and pipeline reuse

**The candidate wrote 24–43% fewer constant bytes to the shared ring per
Present. All three game scores stayed within 0.8% of the earlier dxmt9 run.**
One observation per target leaves the noise band unknown. Keep the
[previous Hadron scores](baselines-hadron-arm64-20261216.md) as the published
reference.

## Game results

Both Firefly Forest scenes exercise frequent indexed constant updates and
pipeline lookups. SFIV adds shared UP draws and a long interval of heavy
constant traffic. Percentages use the unrounded game results.

| Target | Resolution | dxmt9 `ec8fc215` | Candidate FPS | Change | mtld3d v0.19.1 | DXVK / KosmicKrisp |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 3DMark05 GT2 | 1024×768 | 51.5053 | 51.5851 | +0.15% | 50.2919 | 41.4698 |
| 3DMark06 GT2 | 1280×800 | 38.6011 | 38.7407 | +0.36% | 29.6228 | 36.4082 |
| SFIV | 1280×800 | 122.00 | 121.04 | −0.79% | 124.93 | 14.57 |

The comparison columns reuse saved Hadron runs. The candidate was 2.57% and
30.78% ahead of mtld3d on the two GT2 runs and 3.11% behind on SFIV. Most
of those gaps already existed. The 14.57 FPS KosmicKrisp result is an
unexplained outlier. Driver cache histories differed. The requested SFIV
display configuration matched between dxmt9 builds. Adapter and language
labels differed across renderers.

The original suite stopped between scenes after 06 GT1. The 05 GT2 result
was already available. Only `--scene 06-gt2 --scene sfiv` ran after that
point. Earlier 05 GT1 (53.43 FPS), 05 GT3 (120.46) and 06 GT1 (32.02) are
incidental observations. No scene was repeated and this candidate has no
HDR or CoP result.

## Where the work went

### P0 — Indexed float constants

The [PE recorder](../../../specs/d3d9/recorder/spec.md#indexed-float-transport-r-core-rec-769)
sends a complete dirty interval of up to 16 registers inline. Wider writes
still try the flat UMA ring. Both paths keep all 256 VS or 224 PS registers
visible. A dirty indexed file reconstructed on the host uses a fresh local
slice without a full content hash.

| Target | PE Presents, old → new | Ring MB per PE Present, old → new | Change | Inline share of indexed stages | Mean inline bytes | Local upload MB per host Present | Flat shadow MB per host Present |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 05 GT2 | 3,072 → 3,072 | 2.144 → 1.219 | −43.17% | 45.42% | 52.65 | 0.920 | 0.625 |
| 06 GT2 | 3,072 → 3,328 | 1.511 → 0.944 | −37.49% | 38.85% | 49.54 | 0.532 | 0.422 |
| SFIV | 27,904 → 27,904 | 0.735 → 0.557 | −24.13% | 27.46% | 119.50 | 0.177 | 0.083 |

Ring MB use the last PE `command_stream` snapshot's `const_written` divided
by `presents` and 1,000,000. This counts staging work, including possible
abandoned attempts. Inline share uses accepted inline and flat stages in
`indexed_constants`. Local uploads and shadow materialization use the
candidate's `const_flat_upload_bytes` and `const_flat_shadow_bytes` divided
by host `present_encoded` (3,213, 3,335 and 27,960). The PE and host snapshots
end at different times. Keep the two denominators separate.

The older `uniform_vs_consts_bytes` counter provides a cross-build check.
It rose from 143,936 to 2,954,397,440 bytes on 05 GT2, from 192,960 to
1,772,817,488 on 06 GT2 and from 90,689,760 to 4,972,441,840 on SFIV.
Many small PE updates now require a full host upload. These byte counts
cannot establish the CPU time saved, total memory traffic or the reason
for an FPS difference. A local M1 CPU probe measured a 4,096-byte hash
at 784.9 ns and a copy at 87.9 ns. The probe omits the encoder and GPU.

### P1 — Reuse of ready programmable pipelines

The [two-way memo](../../../specs/backend/direct-wire-encode/spec.md#46-programmable-draw-pipeline-reuse)
checks complete draw inputs before constructing a full key. A hit still
binds the pipeline when the encoder requires it.

| Target | Hits / eligible probes | Hit rate | Hits per host Present | Draw pipeline misses, old → new |
| --- | ---: | ---: | ---: | ---: |
| 05 GT2 | 1,055,382 / 1,197,925 | 88.10% | 328.47 | 81 → 81 |
| 06 GT2 | 804,342 / 963,324 | 83.50% | 241.18 | 91 → 91 |
| SFIV | 1,716,126 / 2,494,520 | 68.80% | 61.38 | 175 → 175 |

Hits count avoided key construction and already contribute to
`pipeline_hit_draw`. The number of draw pipeline builds also stayed at
81, 91 and 175. A CPU-only probe compared the production key builders
with the memo on 300,000 prebuilt requests per pattern. Two alternating
states in one set took 144.33 ns per request through key construction
and 22.19 ns with reuse. Three alternating states evicted one another
and took 146.08 and 181.36 ns respectively. Both paths produced the same
checksums. Synthetic set contention, prebuilt shader inputs and the
omission of pipeline binding limit this comparison to the lookup itself.

## SFIV frame times

The game displayed **14,917 points, rank A, 121.04 FPS**. The reference
displayed 14,996 points, rank A, 122.00 FPS. Both automatic menu launches
reached the result screen before the allowed timeout (`timed_out=true`,
process return code −15). The whole-process samples include menus and
the result screen. Each average divides the positive interval count by
the sum of those intervals in seconds.

| Whole-process renderer measurement | Reference | Candidate |
| --- | ---: | ---: |
| Process elapsed seconds | 330.720 | 330.690 |
| Positive intervals | 27,976 | 27,984 |
| Sum of wall times, ms | 324,644.254 | 325,876.766 |
| Sampled FPS | 86.17 | 85.87 |
| FPS at the median interval | 83.79 | 84.52 |

The high-traffic PE window between snapshots 13,824 and 17,920 wrote
12.716 → 9.533 GB. The candidate recorded 1,464 ring fallback attempts
there, 6,931 over the full PE log and no sparse capacity retries. Neither
GT2 run recorded a candidate fallback. Fallthrough to the sparse path
preserves the pending writes.

For the host window, frame ordinals 13,861 through 17,880 have positive
wall time and one encoded Present each. Their draw and command-buffer totals
match the host counter differences at 13,860 and 17,880. Game phase alignment
is approximate. The PE window is wider.

| Host observation over 4,020 intervals | Reference | Candidate |
| --- | ---: | ---: |
| Draws | 3,203,955 | 3,203,964 |
| Wall time, ms | 42,889.584 | 43,196.240 |
| Renderer FPS | 93.73 | 93.06 |
| Median interval, ms | 10.0945 | 10.0150 |
| p95 interval, ms | 12.991 | 14.841 |
| p99 interval, ms | 13.983 | 17.433 |
| Sum of fastest 3,819 intervals, ms | 40,127.262 | 39,863.417 |
| Sum of slowest 201 intervals, ms | 2,762.322 | 3,332.823 |
| Intervals longer than 1/60 s | 3 | 54 |
| Intervals with three command buffers | 97 | 219 |
| `render_split_final` | 97 | 219 |
| Draw pipeline misses | 0 | 0 |

Percentiles use nearest rank. Sorting each run independently, the fastest
95% took 263.845 ms less and the slowest 5% took 570.501 ms more.
Together they account for the 306.656 ms increase in this window. This
comparison describes the distributions without pairing individual frames.

The candidate uploaded 3.121 GB to local
flat slices and copied 1.501 GB from flat aliases into the shadow in the
host window. It avoided 530,546 of 668,275 eligible pipeline key builds.
The median improved slightly while the slower intervals grew longer.
46 of the 54 long intervals had two command buffers, including the
76.004 ms maximum. An extra submission alone cannot explain the tail.
The next useful measurement would correlate producer waits, alias
materialization, local allocations and end-of-chunk decisions by Present
ordinal under the same FEX policy. These captures lack that timing detail.

## Additional checks and controls

- **P2** narrows programmable pixel AIR keys using live sample operations
  and declared arguments. The three-slot property test and GPU readback
  cover reuse. The game logs lack stage-cache statistics, so the impact
  on AIR generation remains unknown.
- **P3** compares a capture with the generated workload offline. With
  seed 12345, 128 cases per target and replay, the SFIV host shared-UP
  draw fraction was 16.781% against the guided 1/6 (16.667%). The timed-out
  capture retains its partial status. The 05 indexed fraction was 98.51%
  against 100% in the projection. The 06 clear and attachment mix remains
  unknown. The [workload comparison](../../../tests/verification/fuzz/README.md#compare-a-captures-workload-shape)
  checks action coverage and ordering separately from timing.
- **P4** here denotes the benchmark-only control for FEX DynamicL1Cache.
  `--fex-l1 fixed` delivered `FEX_DYNAMICL1CACHE=0` to the Wine launch
  environment. The earlier runs had no explicit control. FEX's internal
  selection and the requested SFIV MSYNC activation remain unobserved.
  The combined run cannot isolate the effect of any individual change.

## Reproduction and evidence

The host was a 16 GB M1 MacBook Air running Hadron 0.4.1, ARM64 Wine 11.22
and FEX 2611.1 for x86 guests. The `perf` profile used `-nojit`,
`WINEESYNC=0` and `WINEMSYNC=1` for SFIV only. Each candidate launch
followed at least 60 seconds of cooldown from the previous scene and
required thermal state zero with every monitored sensor at most 50 °C.
The highest launch reading among the targets was 46.69 °C. Both dxmt9
builds recorded zero requested present sync, GPU command-buffer errors
and pipeline build failures.

The candidate identifies as `v0.2.0-3-gbb6ed766+`. Both suite records
have identical staged SHA-256 values in `inputs.json`. The unix provider,
x86 D3D9 and bridge hashes start with `57da09090d7173ad`,
`a04d8c5535947aba` and `6970b16cd036ee7b`. The
[public command-stream check](../../../tests/conformance/d3d9/evidence/command-stream-20261216.md)
also passed all nine x86 readback grids with counters on and off.
The game screenshots only support visual inspection.

The following command prints the three-scene plan without launching Wine.

```sh
scripts/run_python.sh scripts/run_suites/run_d3d9_benchmarks.py \
  --scene 05-gt2 --scene 06-gt2 --scene sfiv --fex-l1 fixed
```

The 05 archive is `h041-p04-1216-05-gt2.3dr` and the 06 archive is
`h041-p04-target-1216-06-gt2.3dr`. The SFIV result comes from
`app-d3d9-sfiv-benchmark-h041-p04-target-1216-sfiv/actual.png` under
`experiments/output/`. Their SHA-256 prefixes are `dff316bbbc20efb7`,
`e5981d3e8e8871da` and `8df681d8bef9afd0`. The local evidence directory
`experiments/output/mtld3d-p0-p4-20261216/` contains `analyze.py`,
`summary.json`, the screenshot transcription, CPU probes and per-target
schedule reports. Running the analysis with `--final` rechecks the archived
game results, capture hashes, launch conditions and sample windows offline.
