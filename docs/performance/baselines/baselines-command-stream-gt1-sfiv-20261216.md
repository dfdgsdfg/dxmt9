---
domain: baselines
workload: 3DMark05 GT1 + Street Fighter IV
title: "Command stream coverage in 3DMark05 GT1 and Street Fighter IV"
type: experiment
status: provisional
outdated: knob-removed
updated: 2026-12-16
source: experiments/output/command-stream-extra-20261216-0609/{measure.py,measure.log,gt1.json,sfiv.json,temperatures.jsonl,conditions.jsonl,base.ini,analyze.py,crosscheck.py,coverage.py,gt1-analysis.json,sfiv-analysis.json,gt1-samples.json,sfiv-samples.json,coverage.json,sample-crosscheck.json,Result.xml,sfiv-overlay.png}, experiments/output/app-d3d9-3dmark05-stream-1216-all-gt1/{result.json,benchmark-results/stream1216-gt1.3dr,dxmt9.log,3DMark05_dxmt9.log,actual.png}, experiments/output/app-d3d9-sfiv-benchmark-stream-1216-all-sfiv/{result.json,dxmt9.log,StreetFighterIV_Benchmark_dxmt9.log,actual.png}, experiments/output/command-stream-20261215-2354/{22-stream.json,comparison.json}, experiments/output/sfiv-sika11-msync-20261215/{base.ini,s11-0-ON-main.json}, experiments/output/app-d3d9-sfiv-benchmark-msync11-1215-s11-0-ON-main/{dxmt9.log,result.json}, experiments/output/app-d3d9-sfiv-benchmark-s10-off-1215-sfiv-benchmark/{dxmt9.log,result.json}, experiments/output/command-stream-sfiv-msync-20261216-0626/{measure.py,measure.log,sfiv.json,sfiv.once,base.ini,temperatures.jsonl,conditions.jsonl,compare.py,comparison.json,sfiv-samples.json,sfiv-overlay.png,sfiv-capture.png,cleanup.log}, experiments/output/app-d3d9-sfiv-benchmark-stream-1216-msync-800/{result.json,dxmt9.log,StreetFighterIV_Benchmark_dxmt9.log,actual.png,sfiv-requested.ini}, experiments/output/app-d3d9-sfiv-benchmark-msync1215-s10-0-ON-full/{dxmt9.log,result.json}
related: docs/performance/baselines/baselines-cop-command-stream-20261216.md, specs/d3d9/recorder/spec.md, specs/backend/direct-wire-encode/spec.md
---

# Command stream coverage in GT1 and SFIV

> **Historical settings.** The five guarded paths are now built in. The SFIV launcher requests 1280 × 800 and its catalogue entry defaults to MSYNC on and ESYNC off. The saved measurements use the earlier binaries.

**3DMark05 GT1 scored 35.67 FPS. SFIV averaged 52.34 FPS in the renderer
before a read fault prevented a final score.** The initial pair ran once
each with all five options enabled and MSYNC off. A [single SFIV follow-up
with MSYNC](#sfiv-with-msync) used the same binaries. All five options
remained enabled throughout.

| Workload | Rendered size | Measurement | Process time | Outcome |
|---|---|---|---:|---|
| 3DMark05 1.3.0, GT1 Return To Proxycon | 1024 × 768 | 35.668480 FPS in the new `.3dr` | 110.274 s | Completed with one positive FPS result |
| Street Fighter IV, Battle + Demo | 1280 × 800 | 15,185 positive frame intervals over 290.134287 s | 330.753 s | Fault before scoring, followed by a runner timeout |

GT1 used the named `gt1` preset with frame sampling off. The UTF-16
`Result.xml` supplies the scene FPS. It omits the scored frame count and
duration. The encoder recorded 3,706 Presents across the process.

SFIV requested 1280 × 720 in both user configurations. The game overlay
and all 253 encoder reports showed 1280 × 800. The windowed benchmark
used the rendering thread, variable frame rate, VSync off and looping off.
The game displayed an average of 53.38 FPS at the scheduled 185 s capture.
The renderer average uses 15,185 × 1,000 / 290,134.287 ms, excluding one
zero interval. Frame times had a 12.357 ms median (80.93 FPS), 49.144 ms
p95 and 65.243 ms p99. The first 14,000 samples averaged 52.46 FPS.

Wine reported a read of `00000048` at `004C4F8E` immediately after the last
frame record. The runner allows a timeout and reported `pass` with
`timed_out=true` and return code −15. The earlier Sikarugir 11 run on
`736d71e8` logged the same fault with MSYNC on at 1280 × 720. The fault
predates these options. Its cause remains open. Differences in display mode,
synchronization and build prevent an isolated performance comparison.

## SFIV with MSYNC

**MSYNC on averaged 70.30 FPS over the first 14,000 positive intervals,
up 34.02% from 52.46 FPS with MSYNC off.** Both runs rendered at
1280 × 800 on Sikarugir 11.0 r1 with ESYNC and VSync off. The launcher now
requests 1280 × 800 by default for SFIV. The archived INI files differ
only in the requested resolution. The earlier request for 1280 × 720 had
also produced 1280 × 800. The Wine log confirmed MSYNC activation.

| First 14,000 positive samples | MSYNC off | MSYNC on |
|---|---:|---:|
| Sampled seconds | 266.890105 | 199.145583 |
| Renderer FPS | 52.46 | 70.30 |
| Median frame time, ms | 10.779 | 6.114 |
| p95 / p99 frame time, ms | 50.082 / 65.626 | 52.992 / 72.427 |
| Frames over 25 ms | 4,758 (33.99%) | 2,633 (18.81%) |
| Frames over 50 ms | 704 | 820 |

The earlier 71.08 FPS reference used the first 14,000 positive intervals
on Sikarugir 10.0 r8 at 1280 × 720. The 1.09% lower result
here includes differences in resolution, runtime and build. One observation
per configuration cannot establish a repeatable effect or isolate P0–P4.

The full MSYNC-on interval contained 14,853 samples over 218.941264 s,
averaging 67.84 FPS. Its median frame time was 6.312 ms (158.43 FPS).
At 185 s the game overlay showed 41.38 FPS in a later scene than the
MSYNC-off capture. Both runs ended with the same read fault at
`004C4F8E` accessing `00000048`, without a final score. The MSYNC-on
process timed out after 331.175 s. The runner allowed the timeout and
reported `pass` with `timed_out=true` and return code −15.

The benchmark executable and all five renderer binaries matched the
MSYNC-off hashes. Wine acquired the layer through `extescape-v1`. All
247 encoder reports recorded 1280 × 800 source and destination sizes,
zero GPU command-buffer errors, zero pipeline failures and zero skipped
Presents. Through Present 14,820, P4 supplied 451,409,016 of 451,679,112
UP bytes (99.94%) through shared snapshots. The maximum starting sensor
reading was 35.95 °C and the sampled thermal state remained nominal.

Recompute the comparisons from the saved logs without launching the game
with `scripts/run_python.sh experiments/output/command-stream-sfiv-msync-20261216-0626/compare.py`.

## Which paths ran with MSYNC off

The [saved CoP Day run](baselines-cop-command-stream-20261216.md) used
the same five runtime binaries. Each column uses its own last cumulative
sample. PE counters stop at a different Present from the encoder counters.

| Counter | GT1 | SFIV | CoP Day |
|---|---:|---:|---:|
| Last PE / encoder Present | 3,584 / 3,706 | 15,104 / 15,180 | 6,656 / 6,669 |
| P0 early publications / checks | 2,878 / 2,890 | 1,663 / 2,321 | 2,193 / 2,194 |
| P1 binding reuse / indexed draws | 734 / 2,792,616 | 0 / 4,550,245 | 3,983,485 / 17,433,448 |
| P1 reuse rate | 0.026% | 0% | 22.85% |
| P2 filtered float-bank bytes | 0 | 331,725,312 | 0 |
| P3 allocations with changed layout or count | 0 | 0 | 0 |
| P4 shared / total UP bytes | 0 / 0 | 456,446,840 / 456,773,096 | 0 / 0 |

**GT1 exercised P0 most often.** All 734 P1 candidates qualified, so
loosening the encoder's final checks would have added no hits here.
The bridge reported zero query calls. The buffer ring recorded 8,139
direct hits and 6,898 copy fallbacks. Only 19,008 of 1,120,160 copied
bytes were DISCARD. The remaining 1,101,152 bytes (98.30%) came from
non-DISCARD updates. By Present 540 the renderer had already copied
786,048 bytes. This distribution gives little support for expanding
DISCARD slabs to address these copies.

**SFIV exercised P2 and P4.** A dirty constant bank can be counted again
until a later write covers it, so filtered bytes cannot measure bandwidth
savings. P4 supplied 830,947 draws directly from shared snapshots,
covering 99.93% of UP bytes. The game supplied only vertex data through UP.
The inline path handled 42,624 bytes in Presents 12,901–12,960 and
283,632 in 15,121–15,180. The PE reported 96 inline calls through
Present 15,104, before the second interval. The final count of inline
calls is unknown. Copying the caller's data into the shared ring still
costs one CPU copy.

## Evidence and scope of the initial pair

The Apple M1 host ran the x86 benchmarks under WoW64 in separate win64
prefixes on patched Sikarugir 11.0 r1. The working tree was based on
`3abc5426`. Both runs used `DXMT9_COMMAND_OPTIMIZATIONS=31`, EVENT and
OCCLUSION policies 2 and 2, ESYNC and MSYNC off, the perf profile, info
logging, counters on and validation off. SFIV enabled frame sampling.
The starting sensor maxima were 46.69 °C and 41.30 °C, separated by a
60.69 s pause after GT1 exited. Sampled thermal state remained nominal.

The catalogue warned that the explicitly selected patched runtime was
outside its listed alternatives. Both runs matched the CoP build hashes,
negotiated ABI `0x7ac34a8330f528ff`
and acquired the layer through `extescape-v1`. Both captures show the
expected scene. The recorded counters show zero GPU command-buffer errors,
pipeline build failures and skipped Presents. Neither log showed a rejected
command chunk or a draw skipped for a missing pipeline. The SFIV timeout
left no final bridge summary.

The local evidence directory is
`experiments/output/command-stream-extra-20261216-0609/`. From the repository
root, run its `analyze.py`, `crosscheck.py` and `coverage.py` in that order
through `scripts/run_python.sh` to recompute the tables without launching
either benchmark. PE diagnostics come from the application-specific logs,
where frame records cannot interrupt a producer line.
