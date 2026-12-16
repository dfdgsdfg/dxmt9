---
domain: baselines
workload: STALKER CoP Day
title: "CoP Day with five command stream options on Sikarugir 11.0 r1"
type: experiment
status: provisional
outdated: knob-removed
updated: 2026-12-16
source: experiments/output/command-stream-20261215-2354/{22-stream.json,comparison.json,section-summary.json,command-samples.json,conditions.jsonl,staged.sha256,compare.py,partitions.py,verified-evidence.json,check-evidence.py,visual.py,timeline.html}, experiments/output/app-d3d9-stkcop-bench-cop-stream-1216-all/{daybenchmark.result,result.json,dxmt9.log,xrEngine_dxmt9.log,actual.png}, experiments/output/cop-query-policy-20261215-1946/{22-dev.json,conditions.jsonl}, experiments/output/app-d3d9-stkcop-bench-cop-hints-1215-1946-22-dev/{daybenchmark.result,result.json,dxmt9.log}
related: docs/performance/baselines/baselines-cop-query-submission-20261215.md, specs/d3d9/recorder/spec.md, specs/backend/direct-wire-encode/spec.md
---

# CoP Day with five command stream options

> **Historical settings.** The command mask and query overrides have been removed. The five guarded paths, adaptive EVENT and grouped OCCLUSION now run automatically. The saved measurements use the earlier binaries.

**One combined run averaged 55.67 FPS, up 0.60 FPS from the saved
55.07 FPS result.** The p99 frame time rose by 4.70 ms and the number
of frames longer than 50 ms rose from 83 to 109. The 88–112 s section
remained near 34 FPS. This run
establishes which paths CoP exercised and leaves their individual costs open.
The [GT1 and SFIV follow-up](baselines-command-stream-gt1-sfiv-20261216.md)
uses the same binaries and records shared UP activity in SFIV.

## Comparison

The reference is the saved [query policy 22 run](baselines-cop-query-submission-20261215.md).
The new run used the working tree based on `3abc5426` with
`DXMT9_COMMAND_OPTIMIZATIONS=31`. The command option numbers below are
independent of the query policy. Both used explicit adaptive EVENT and
grouped OCCLUSION (2 and 2), Sikarugir 11.0 r1, ESYNC and MSYNC off,
1280 × 720 High, `renderer_r2.5`, 32 sound targets, `-max-threads 2` and
the perf profile with counters enabled and frame sampling disabled.
The requested game configuration files matched byte for byte.

| Metric | Saved `22-dev` | Combined `22-stream` |
|---|---:|---:|
| Game minimum / average / maximum FPS | 8.94 / 55.07 / 118.58 | 15.00 / 55.67 / 120.90 |
| Scored frames | 6,527 | 6,580 |
| Median frame time, ms | 16.38 | 16.06 |
| p95 / p99 frame time, ms | 29.20 / 59.27 | 30.01 / 63.98 |
| Longest individual frame, ms | 434.63 | 250.50 |
| Frames over 50 ms | 83 | 109 |
| Encoded Presents, including loading and exit | 6,616 | 6,669 |
| Metal command buffers per Present | 3.121 | 3.114 |
| Render passes per Present | 23.540 | 23.539 |
| Draws per Present | 2,630 | 2,617 |
| Bridge chunk calls per Present | 2.484 | 2.625 |
| Reported GPU command-buffer time per Present, ms | 11.61 | 11.42 |

The engine reports its own minimum and maximum. The longest individual frame
comes from the per-frame records. Each frame contributes `1000 / FPS`
milliseconds, percentiles use nearest rank and section membership uses each
frame's midpoint. The two runs had identical query bridge totals of 3,077,
including one GetData. Both had zero GPU command-buffer errors, pipeline
build failures on draw and skipped Presents. The new run passed with a
nonblank Day screenshot and the expected bridge ABI and five staged hashes.

## Draw counter change

The SHA-256-verified x86-64 reference provider calls `countDrawCall` from
the normal draw path. Its six unconditional atomic updates per draw plus
indexed and expanded updates imply 121,764,689 updates for that reference
workload. The candidate accumulates local values and publishes nonzero
totals at chunk exit and before Present snapshots. The combined binary
has no call to the old helper. Its `tryRepeatIndexed` contains no locked
instruction. The full path retains other locked instructions. These
observations verify a change in how counters are collected. They do not
measure CPU time or predict the effect with counters disabled.

## Where the options ran

| Option | Measured coverage | What follows |
|---|---|---|
| P0, first 512-record publication | The last PE sample covered 6,656 Presents and recorded 2,193 publications from 2,194 checks. One check found the consumer busy. | The final 13 encoded Presents lie beyond the last PE sample. A publication can wake Encode without forcing a Metal commit. |
| P1, adjacent indexed draw reuse | 3,983,485 of 17,433,448 indexed draws reused bindings (22.85%). Of 4,521,122 backend candidates, 537,637 declined with in-stream overrides present. | Reuse accounted for 88.11% of candidates. Each successful reuse still issued one ordered Metal draw. |
| P2, live float-bank filtering | The PE staged 2,185,220,736 bytes in 2,786,797,824 reserved bytes through Present 6,656. It reported zero filtered bank bytes. | No bank skips were observed. Padding, abandoned attempts and repeated dirty checks prevent interpreting these counters as savings. |
| P3, adaptive buffer mappings | No allocation changed layout or count. The buffer path recorded 13,304 direct hits and 12 copy fallbacks. All 42,896 copied bytes appeared by Present 60, split into 4,592 DISCARD and 38,304 append bytes. | This run provides no evidence that adaptive packing relieved pressure during the scored scene. |
| P4, shared UP snapshots | Neither run reported UP vertex or index bytes. | The [public PE fixture](../../../tests/conformance/d3d9/evidence/command-stream-20261216.md) separately exercises shared and inline UP, including wrap and binding restoration. |

## Section evidence

| Scored window | Saved FPS | Combined FPS | Saved / combined frames over 50 ms | P0 publications / observed Presents | P1 reuse / indexed draws |
|---|---:|---:|---:|---:|---:|
| 8–28 s | 57.40 | 57.99 | 9 / 7 | 11 / 768 | 20.46% |
| 28–88 s | 64.27 | 65.41 | 20 / 43 | 1,035 / 3,584 | 22.76% |
| 88–112 s | 34.29 | 34.12 | 41 / 44 | 510 / 512 | 23.38% |

Each run contained 89 more encoded Presents than scored frames. The option
columns only use whole sample intervals inside each window for every possible
placement of those extra Presents. P0 uses 256-Present differences in the
producer log with a one-Present margin. P1 uses 60-Present differences in
the encoder log. The columns therefore cover different subsets. Late P0
coverage approached one publication per observed Present, while late command
buffers per Present were 3.006 and 3.014. This does not measure the time from
publication to the first GPU submission.

The middle window contributed 23 of the 26 additional frames over 50 ms.
A post-hoc look at **80–86 s** locates the cluster. In that window the
reference had 3 such frames among 249, with 41.50 FPS. The combined run
had 27 among 187, with 31.18 FPS. Outside the window the counts were 80
and 82. The candidate has no complete 60-Present sample guaranteed to fit
that six-second window after allowing for all 89 unscored Presents.
A broader 78–88 s check contains 240 comparable interior Presents per run.
GPU command-buffer time averaged 12.62 and 12.67 ms per Present there.
Those totals cannot identify a CPU or GPU cause for the slow frames.

Cumulative doorbell time rose from 117.244 to 193.137 ms over the process.
One call accounted for 71.511 ms in the new run. The largest reference
call took 0.050 ms. The aggregate bridge log cannot locate
that call within a frame. Background `Orca Helper` CPU sampled at 106.5%
and 123.3% at 120 s and 180 s after launch, versus 0% at the corresponding
reference samples. Those timestamps include startup. The sampled thermal
state remained normal. None of these samples identifies the cause of an
individual slow frame.

Only the combined candidate ran, once. The baseline came from another
build. The new build also batches draw counters per encoder chunk and
includes the display-mode change. The observed +1.09% cannot isolate an
option or establish a repeatable speedup. The
[direct Metal comparison](../../research/metal-direct-translation-opportunities.md)
recomputes the Vulkan scene windows, bounds the P1 opportunity and describes
how to distinguish pass planning costs from GPU work. The existing safety
check stays in place until identity and range evidence can justify narrowing it.

## Recompute without a game launch

The local directory `experiments/output/command-stream-20261215-2354/` holds
the archived settings, hashes, command samples and analysis scripts.
Run `compare.py` and then `partitions.py` from the repository root through
`scripts/run_python.sh` using their paths in that directory. The scripts
read the saved engine and counter logs and regenerate `comparison.json`
and `section-summary.json`. `check-evidence.py` verifies the local binary
hashes and draw counter code generation, the final PE and Unix samples,
and the public conformance logs. `visual.py` generates a portable
`timeline.html` with FPS and slow-frame counts for every two-second window.
