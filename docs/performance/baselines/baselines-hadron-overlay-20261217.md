---
domain: baselines
workload: 3DMark05 GT2 + SFIV
title: "Hadron indexed constant overlays and SFIV frame timing"
type: experiment
status: provisional
updated: 2026-12-17
source: experiments/output/benchmarks-h041-overlay-1217, experiments/output/benchmarks-h041-p04-1216, experiments/output/benchmarks-h041-p04-target-1216, experiments/output/indexed-followup-20261217/{candidate-artifacts.sha256,05-gt2-compare.json,sfiv-compare.json,sfiv-score.json,present-work.json,present-work.html,window-summary.json,pe-windows.json,adjacent-windows.json,ordinals.log,compare-code.log}, experiments/output/indexed-followup-20261217/shape-{3dmark05,sfiv}/report.json
related: docs/performance/baselines/baselines-hadron-targeted-20261216.md, specs/backend/direct-wire-encode/spec.md, specs/d3d9/recorder/spec.md, tests/conformance/d3d9/evidence/command-stream-20261216.md
---

# Hadron indexed constant overlays and SFIV frame timing

**The overlay removed most of the copies into the CPU shadow. Neither
game scored higher in this one-run check.** SFIV's busiest matched interval
took 652.404 ms less. The slowest 5% of its frames spent an extra 4.42 ms
on average inside worker dequeue compared with the other 95%.

## Results

The [previous P0–P4 candidate](baselines-hadron-targeted-20261216.md)
supplies both reference observations. Each new scene ran once. Both runs
used the same app binaries, resolutions, ARM64 Hadron 0.4.1, x86 FEX guest,
`-nojit`, perf profile and fixed FEX request. The SFIV candidate adds
per-Present diagnostics, so logging costs can differ. These spot checks
do not establish a speedup or regression.

| Game-owned score | Resolution | P0–P4 | Overlay | Change |
| --- | ---: | ---: | ---: | ---: |
| 3DMark05 GT2, Firefly Forest | 1024×768 | 51.5851 FPS | 51.4077 FPS | −0.34% |
| SFIV, result screen | 1280×800 | 121.04 FPS | 120.79 FPS | −0.21% |

GT2 completed normally with a fresh scene-qualified `.3dr`. SFIV's
requested display files matched byte for byte. The result screen showed
14,897 points and rank A, previously 14,917 and A. The runner captured it
at the configured 285 s delay and reached its allowed 45 s timeout on the
result screen. Total process elapsed time was 330.733 s. Sampled renderer
throughput including UI was 85.874 FPS over 28,001 positive intervals
(326,070.748 ms), previously 85.873 over 27,984. Median-interval equivalents
were 84.60 and 84.52 FPS respectively. Use the game scores above for the
comparison.

## Constant traffic

The [encoder](../../../specs/backend/direct-wire-encode/spec.md#45-indexed-constant-visibility)
keeps the untouched registers of a flat file in the pinned UMA slice.
A narrow override lives in the existing shadow. A changed indexed draw
gathers both directly into one fresh GPU slice. Restoring the original
bits can resume direct binding. The shader still sees the entire file.

| Decimal kB per encoded Present | GT2 P0–P4 | GT2 overlay | SFIV P0–P4 | SFIV overlay |
| --- | ---: | ---: | ---: | ---: |
| UMA flat bytes copied into shadow | 624.933 | 258.426 | 83.369 | 14.172 |
| Local flat uploads | 919.512 | 527.600 | 177.498 | 178.539 |
| Host Present denominator | 3,213 | 3,202 | 27,960 | 27,960 |

GT2 shadow traffic fell 58.65% and local uploads fell 42.62%. Direct
bindings per Present rose 35.72%. SFIV shadow traffic fell 83.00%, while
local upload bytes and draws per Present both rose about 0.59%. Many
relative reads still need a new contiguous GPU file. The counters measure
distinct copy operations and omit cache behavior and CPU execution time.

The last PE snapshots ended at 3,072 and 27,904 Presents respectively.
Staging bytes per PE Present rose 0.13% and 0.80%. SFIV's cumulative indexed
fallback attempts increased from 6,931 to 8,323. The host periodic snapshots
and the PE snapshots cover different prefixes of the log.

## SFIV over the same 4,020 Present ordinals

The [earlier window](baselines-hadron-targeted-20261216.md) fixes the
inclusive range 13,861–17,880 before this measurement. Game phases can
shift slightly. Percentiles use nearest rank. Each run is ranked separately.

| Observation | P0–P4 | Overlay |
| --- | ---: | ---: |
| Draw calls | 3,203,964 | 3,203,968 |
| Wall time, ms | 43,196.240 | 42,543.836 |
| Renderer FPS | 93.06 | 94.49 |
| Median, ms | 10.0150 | 9.9845 |
| p95, ms | 14.841 | 13.347 |
| p99, ms | 17.433 | 15.324 |
| Maximum, ms | 76.004 | 16.718 |
| Intervals longer than 1/60 s | 54 | 1 |
| Fastest 3,819 intervals, ms | 39,863.417 | 39,572.861 |
| Slowest 201 intervals, ms | 3,332.823 | 2,970.975 |
| Three command buffers | 219 | 223 |
| Final pass closes | 219 | 223 |
| Draw pipeline misses | 0 | 0 |
| Local flat uploads, bytes | 3,121,459,200 | 3,101,474,816 |
| UMA flat bytes copied into shadow | 1,500,618,752 | 49,145,584 |

The matched workload reduced shadow copies 96.72% and local uploads 0.64%.
The worst 5% saved 361.848 ms of the 652.404 ms difference. The previous
build had no phase timers. The better tail cannot be attributed to the
overlay alone.

### What the new counters distinguish

The [offline join](../../../scripts/perf/analyze_present_work.py) matched
all 4,020 Present ordinals exactly once. Host draw, command-buffer, final
close, flat upload and shadow totals matched the corresponding differences
in the periodic counters. Every PE boundary at a multiple of 256 through
27,904 agreed with summed staging bytes and indexed fallback counts.

| Overlay observation | Fastest 95% | Slowest 5% |
| --- | ---: | ---: |
| Intervals | 3,819 | 201 |
| Mean wall time, ms | 10.362 | 14.781 |
| Mean time inside worker dequeue calls, ms | 9.185 | 13.605 |
| Mean chunk encoding time, ms | 1.120 | 1.111 |
| Mean drawable acquisition wait, ms | 0.0169 | 0.0175 |
| Timeout with a final pass close | 196 | 27 |
| Intervals with a slow local constant/UP reservation | 8 | 0 |

All 223 three-buffer intervals coincided with a deferred timeout and a
final close. Only 27 of the slowest 201 had this pattern. The single
interval above 1/60 s, ordinal 16,758, used two buffers and spent 15.605 ms
in dequeue and 1.074 ms in encoding. The 17 slow local reservations across
eight intervals took 50.665 µs combined, including six wraps and no growth.
PE SYNC, PACE_PRESENT, busy command slots, constant allocation fallback and
Metal allocator waits all had zero events in the selected window.

The wider PE interval 13,825–17,920 contained 950 indexed fallback attempts.
**All 950 occurred at 13,832–13,834**, before the selected window.
Ordinal 13,833 spent 85.603 ms inside a producer pacing call and had a
9.844 ms encoder wall interval. The threads overlap and pacing targets an
older completion. The shared ordinal identifies the work request. It does
not make these measurements additive.

Two high-draw outliers outside the window merit separate investigation.
Ordinal 13,829 spent 131.401 ms in encoding and 18,046 spent 62.665 ms.
The surrounding 60-Present counter windows had ten and zero draw pipeline
misses respectively. Those snapshots cannot locate a compile within a
particular frame. The second ordinal's ring growth took 0.136 ms.

### Next measurement

Split worker dequeue into ready-queue service, shared command ingestion
and empty-queue spin or sleep. Pair that breakdown with producer chunk
publication intervals. The current time inside dequeue includes all of
these worker paths, so it cannot distinguish application/FEX CPU cost,
ingress work and scheduling. Changing the deferred timeout or increasing
ring capacity has little support from the sampled slow frames.

## Reproduction and verification

The following command prints the targeted plan. Use a new tag when running.

```sh
scripts/run_python.sh scripts/run_suites/run_d3d9_benchmarks.py \
  --scene 05-gt2 --scene sfiv --fex-l1 fixed --tag h041-overlay-1217

sf=experiments/output/app-d3d9-sfiv-benchmark-h041-overlay-1217-sfiv
scripts/run_python.sh scripts/perf/analyze_present_work.py \
  --host "$sf/dxmt9.log" --producer "$sf/StreetFighterIV_Benchmark_dxmt9.log" \
  --first 13861 --last 17880 --out /tmp/dxmt9-sfiv-present-work.json
```

The measured run used `--run` with the sensor helper. The maximum sensor
readings immediately before launch were 40.66 °C and 49.95 °C. Both had
thermal state 0. The launcher delivered `FEX_DYNAMICL1CACHE=0` and requested
MSYNC only for SFIV. Internal FEX and MSYNC activation remain unobserved.
Both games had zero reported GPU command-buffer errors, pipeline build
failures, command rejects and requested Present sync. No GPU capture ran.

Staged SHA-256 prefixes were `0b67edf72f345a4f` for the ARM64 provider,
`089d3c9ee3cb5bf2` for x86 D3D9 and `6970b16cd036ee7b` for the bridge.
The measured build identifies as `v0.2.0-3-gbb6ed766+`. A later README-only
commit changed the generated version stamp. After explicit size casts and
test cleanup the rebuilt provider and x86 D3D9 file hashes changed. The
saved build and rebuild had identical executable sections for all three
binaries, checked against Mach-O `__text` and PE `.text`. The local
`compare-code.log` records both sets of hashes.

The [public command-stream fixture](../../../tests/conformance/d3d9/evidence/command-stream-20261216.md)
passed all nine grids with counters on and off. The
[overlay model](../../../specs/verification/tla/IndexedConstTransport.tla)
reached 9,936 distinct states. All six deliberate faults violated their
expected invariants. The native serial-file property and Metal readbacks
cover alias replacement, disjoint writes, address restoration and promotion.
Offline workload searches used seed 12345 and 128 cases per target. Both
the original and reduced schedules replayed. The generated schedules test
binding behavior independently of application timing.
