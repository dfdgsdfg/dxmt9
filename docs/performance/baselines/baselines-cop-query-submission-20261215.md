---
domain: baselines
workload: STALKER CoP Day
title: "CoP Day query submission on Sikarugir 11.0 r1"
type: experiment
status: provisional
outdated: knob-removed
updated: 2026-12-15
source: experiments/output/cop-query-policy-20261215-1946/{aggregate.json,segments.json,qualifications.json,00-probe.diag.json,00-probe.selection.json,selection-audit.json,phase-overlap.json,candidate-scores.json,candidate-tails.json,section-counters.json,candidate-qualifications.json,integrity.json,candidate-runs.log,conformance/complete-summary.json,archive-audit.json,measured-v2/checksums,swvp-before/conformance/x86-22-swvp.log,shipping.sha256,shipping/tla/suite.log,shipping/conformance/complete-summary.json,shipping/checked/property.out,shipping/checked/pe-proof.json,shipping/checked/native.out,shipping/checked/native-concurrent.log}, experiments/output/cop-day-s11-vulkan-nosync-20261215/results.json, experiments/output/bench-sika10-dxmt9-esync-off-20261215/results.json
related: specs/d3d9/queries/spec.md, docs/performance/baselines/overview.md
---

# CoP Day query submission on Sikarugir 11.0 r1

> **Historical settings.** The policy overrides were removed after this comparison. Adaptive EVENT and grouped OCCLUSION are now built in. The saved measurements use the earlier binaries.

The original EVENT latch plus immediate OCCLUSION hint raised the Day
average from **42.337 to 54.513 FPS** across four matched blocks.
In the follow-up, the original EVENT latch with grouped OCCLUSION gave the
highest average (**55.436 FPS**). Adaptive EVENT with grouping had the
lowest whole-run p99 (**59.27 ms**) and fewest command buffers per Present
(**3.121**). Adaptive EVENT with immediate OCCLUSION led the late section.

**The production default is now adaptive EVENT with grouped OCCLUSION
(`22`).** The choice favors whole-scene frame times and fewer command
buffers per Present while retaining most of the best average. The late
section favored immediate OCCLUSION, identified by mode `21` in this archive.
Each follow-up setting has one observation. The ranking remains provisional.

## What changed

The [PE submission policies](../../../specs/d3d9/queries/spec.md#31-pe-submission-hints-r-core-115g)
choose when to submit an ordered prefix after query END. The reference already
looks for pending FLUSH polls on at least 16 of the object's last 32 EVENT
issues. Successful early submission reduces those stalls and can switch the
reference back off.

- **P0** keeps an EVENT object qualified after it first meets that threshold.
  The next device epoch or object destruction clears the latch.
- **P1** qualifies an OCCLUSION object if either of its last two ENDs had a
  pending FLUSH poll. All such objects on the device share one optional attempt
  between published Presents. The ordinary FLUSH path still works without a
  Present when the optional request lacks coverage.

Neither setting changes query data, GPU completion checks, shader code or
wire records. Both measured builds used explicit settings and defaulted
to zero. The first integrated build selected `22` when both variables were absent.
The first digit selects EVENT and the second selects OCCLUSION. These mode
numbers are independent of the Wine version. In the original comparison
`10` means P0 only, `01` means P1 only and `11` enables both. The reference
`00` uses the same initial build with its existing rolling EVENT window.
The earlier Sikarugir 10.0 r8 sweep with ESYNC off
used the unmodified tree and remains a separate observation.

## Development candidates on Sikarugir 11.0 r1

The follow-up kept P0 and P1 available as value `1` and introduced two
independent alternatives. `DXMT9_PE_EVENT_STALL_LATCH=2` retains qualification
but pauses early submission after 64 consecutive clean issues of the same
object. The next pending FLUSH wakes the policy on the following END.
`DXMT9_PE_OCCLUSION_STALL_HINT=2` lets adjacent queries share the same
writer. An intervening occlusion BEGIN pauses the cut through its draw.
The next END resumes it. The next draw after END triggers publication of
the prefix. Ordinary FLUSH, independent publication and discard still work.

Each new candidate ran **once**, in order `12`, `21`, `22`. The prior
`11` mean and range are historical controls. All three follow-up runs
used one new build including the Present fix. Differences from the historical
mean include any common build effects. Within the follow-up, `22` versus
`12` changes only EVENT and `22` versus `21` changes only OCCLUSION. Run
order, cache state and background load remain possible confounders.

| Mode | Change from original `11` | FPS | vs `11` | ms/frame | p95 ms | p99 ms | >50 ms frames | CBs/P |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `11` | Previous four-run mean | 54.513 | ref | 18.344 | 30.118 | 63.011 | 96.5 | 3.594 |
| `12` | Grouped OCCLUSION | 55.436 | +1.69% | 18.039 | 30.099 | 63.907 | 106 | 3.517 |
| `21` | Adaptive EVENT | 54.660 | +0.27% | 18.295 | 29.585 | 62.699 | 95 | 3.201 |
| `22` | Both changes | 55.066 | +1.01% | 18.160 | 29.199 | 59.271 | 83 | 3.121 |

| Mode | 8–28 s FPS | 28–88 s FPS | 88–112 s FPS | Late p95 ms | Passes/P | Draws/P | Bridge calls/P |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `11` | 59.09 | 62.46 | 35.83 | 38.33 | 23.45 | 2,629 | 12.35 |
| `12` | 58.78 | 65.17 | 34.41 | 55.41 | 23.45 | 2,609 | 12.13 |
| `21` | 58.51 | 62.15 | 37.16 | 37.21 | 23.47 | 2,631 | 12.08 |
| `22` | 57.40 | 64.27 | 34.29 | 49.56 | 23.54 | 2,630 | 11.85 |

The prior combined policy ranged from 54.356 to 54.690 FPS. The three new
runs covered 19,529 scored frames and 19,796 encoded Presents. All three
passed with no reported GPU command-buffer errors, pipeline failures or
skipped Presents. Each retained 3,077 query bridge calls including one
GetData. Late p95 uses the 88–112 s interval. CBs/P counts Metal command
buffers per encoded Present, including loading.

The combined candidate `22` averaged 1.01% more FPS and used 13.16% fewer
command buffers per Present than the earlier `11` mean. Holding grouping
fixed, adaptive EVENT (`12` to `22`) removed 0.396 command buffers per
Present and 23 frames over 50 ms, with a 0.67% lower average. Holding
adaptive EVENT fixed, grouping (`21` to `22`) gained 2.11 FPS in the
middle and lost 2.87 FPS late. One Metal commit can submit multiple command
buffers. CBs/P alone cannot establish the number of commits or CPU time saved.

Whole-run p99 hides a late regression. At 88–112 s, p99 was 125.73 ms
for the prior mean, 125.73 for `12`, 96.99 for `21` and 160.53 for `22`.
The largest individual frames in `21` and `22` lasted 407.9 and 434.6 ms
near 89 and 88 s respectively. The four original `11` peaks ranged from
208.2 to 268.2 ms. The cause of these outliers remains unknown.
A post-hoc check at 92–112 s excludes both spikes. Both grouped modes
still trail immediate submission, with 40.29 FPS for `21`, 37.98 for the
prior mean, 36.80 for `22` and 35.82 for `12`.

### Where the command-buffer count fell

| Mode | 8–28 s CBs/P | 28–88 s CBs/P | 88–112 s CBs/P |
| --- | ---: | ---: | ---: |
| `11` | 3.000 | 3.652 | 4.094 |
| `12` | 2.999 | 3.531 | 4.002 |
| `21` | 2.984 | 3.240 | 3.124 |
| `22` | 2.985 | 3.131 | 3.006 |

With grouping held fixed (`12` and `22`), adaptive EVENT removed about
one command buffer per Present late and very little early. This agrees
with the quiet-period hypothesis. It does not count EVENT decisions
directly.

The [renderer](../../../src/dxmt9/perf/dxmt9_perf_counters.cpp) logged
cumulative counters every 60 encoded Presents. Every run in this table
had 89 more Presents than scored frames. Assuming one Present per scored
frame, the table retains only complete intervals inside a section for
every possible leading offset from 0 through 89. It uses the difference
in command-buffer counts divided by the difference in encoded Presents.
Recomputing with separate offsets instead of their common interior gave
0.83–1.00 fewer buffers late for `22` versus `12`. The production runs
have no exact frame-to-Present mapping.

## Why group these queries

A separate instrumented reference captured 57,093 ENDs and 24,358,590 polls.
The 4,840 interior Present intervals averaged 5.874 ms of elapsed time
between pending polls and successful reads, counting overlap once.
OCCLUSION accounted for 3.640 ms and EVENT for 2.234 ms. A pending EVENT
typically had a published generation and still awaited GPU completion.
Almost all unsuccessful OCCLUSION polls preceded publication of their
result. These spans include work and scheduling between polls and do not
measure CPU costs or predict recoverable time. The 42.001 FPS instrumented
run is excluded from all performance comparisons.

Replaying the two-issue rule gave 2,051 qualifying intervals. Of 419 with
multiple candidates, the first candidate waited in 72, a later one waited
while the first did not in 318, and none waited in 29. In the 318, first
and last qualifying ENDs were a median 7.35 µs apart. For 272 of them the
distance was at most 50 µs. The 72 first-stall cases had a median gap of
5.405 ms. Tightening the filter to just the last issue lost 0.111 ms per
Present of overlap with the observed pending spans. Grouping tests whether
one submission can cover the adjacent work without a second cut. Its
trigger uses query boundaries and requires no per-draw clock read.

Twice in the diagnostic build, a Present filled the writer. An auxiliary
Present flag set after append charged the next chunk to the preceding
interval in both cases. All 11,506 chunks reconciled globally. The four affected
per-interval chunk counts were excluded from locality analysis. Independent
query timestamps matched their Present boundaries. Removing those intervals
also left all 419 competition cases and their timing summaries unchanged.
The follow-up takes Present membership from the sealed writer before
settlement. All three candidates include this correction.

The middle section (28–88 s) contained 261 of the 318 intervals in which
a later candidate waited and the first showed no wait. In the late section
(88–112 s), 578 of 649 qualifying intervals had just one qualifying query.
Deferring can delay that query without adding a second qualifying END.
None of the 672 EVENT issues in that late window encountered a pending FLUSH.
These are observations with the original reference policy. The new policies
can change which polls stall.

For this diagnostic only, the best alignment between the 4,983 recorded
game frame durations and successive PE Present publications was the same in
each quarter. Game frame zero spanned zero-based publications 87 to 88.
Median absolute error was 0.0023 ms and p99 was 0.0256 ms. A ±2 s shift of
the scene boundaries preserved the concentration of later waits in the
middle and single qualifying queries late.

## Original crossover on Sikarugir 11.0 r1

Four order-balanced blocks used `00 10 01 11`, `10 11 00 01`,
`11 01 10 00` and `01 00 11 10`. Each policy occupied each position once.
Every possible directed transition between distinct policies occurred once
within a block. A visible correctness run and two separate reference
repeatability runs (42.262 and 42.249 FPS, 0.0295% spread) were excluded.
The 16 scored runs covered 91,712 game frames and 93,136 encoded Presents.
All passed with zero reported GPU command-buffer errors, draw-pipeline
failures or skipped Presents.

| Mode | Block 1 FPS | Block 2 | Block 3 | Block 4 | Mean FPS | Paired FPS change | ms/frame |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `00` | 42.252 | 42.468 | 42.228 | 42.401 | 42.337 | ref | 23.620 |
| `10` | 48.080 | 47.477 | 47.925 | 48.093 | 47.894 | +13.13% | 20.880 |
| `01` | 49.448 | 48.944 | 48.921 | 49.385 | 49.174 | +16.15% | 20.336 |
| `11` | 54.474 | 54.690 | 54.533 | 54.356 | 54.513 | +28.76% | 18.344 |

| Mode | p50 ms | p95 ms | p99 ms | >33.33 ms | >50 ms | >50 ms frames/run |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `00` | 21.88 | 34.36 | 65.42 | 6.40% | 1.88% | 94.00 |
| `10` | 18.20 | 33.38 | 66.10 | 5.13% | 1.81% | 102.75 |
| `01` | 18.95 | 31.95 | 61.72 | 3.81% | 1.55% | 90.00 |
| `11` | 16.56 | 30.12 | 63.01 | 2.97% | 1.50% | 96.50 |

| Mode | CBs/P | Passes/P | Draws/P | Bridge calls/P | Reported GPU ms/P | 8–28 s FPS | 88–112 s FPS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `00` | 2.786 | 23.58 | 2,683 | 14.62 | 13.57 | 48.28 | 29.47 |
| `10` | 3.453 | 23.25 | 2,688 | 13.64 | 12.90 | 59.26 | 28.66 |
| `01` | 2.889 | 23.59 | 2,616 | 12.94 | 12.12 | 48.09 | 35.63 |
| `11` | 3.594 | 23.45 | 2,629 | 12.35 | 11.63 | 59.09 | 35.83 |

Reported GPU ms/P divides the renderer's accumulated command-buffer
time by the number of encoded Presents. Overlapping GPU intervals can
contribute twice. The FPS columns group game frames by midpoint on
reconstructed scene time, with approximate alignment across runs.
The faster modes traverse a different mix of draws
per frame. The comparison holds the timed camera path and settings fixed.

P0 accounted for most of the early gain and P1 for most of the late gain.
The combined mode saves 5.28 ms/frame, 0.75 ms less than the sum of the
individual savings. It records 0.81 more command buffers per Present.
The proportion of frames above 50 ms falls as the game renders more frames,
but their count in the timed scene does not fall. P1 alone had the lowest
p99. These tradeoffs matter when deciding whether to enable either policy.

All 16 runs had 3,077 query bridge calls, including one GetData call.
GetData can poll a shared slot many times locally. In `10-b2`, partial
game output immediately before the last bridge snapshot caused the old
line-anchored parser to retain the launcher's six calls. Re-parsing the
raw logs with the corrected tagged-record parser recovered 78,492 calls
and the same 3,077 query calls. The original log and result JSON remain
unchanged. A partial game line also preceded a bridge snapshot in `12`.
The corrected parser matched the raw record. Game scores are independent
of the renderer log parser.

## Why CoP differs from 3DMark05

The earlier Sikarugir 10.0 r8 sweep with ESYNC off recorded zero
query bridge calls for all three 3DMark05 scenes and all four 3DMark06
scenes, and 3,077 for each CoP scene. That makes query submission a
workload-specific explanation for part of the difference. No new 3DMark,
Sikarugir 10 or Vulkan comparisons were run for this follow-up.

The earlier Sikarugir 11.0 r1 DXVK 2.3 Day results were **52.625 FPS** on
KosmicKrisp and **55.289 FPS** on MoltenVK. These are single observations
from separate launches with different driver caches. A different DXVK
version was used in the older Sikarugir 10 sweep. The runs cannot isolate
a driver-specific cost.

[DXVK's D3D9 device](https://github.com/Sikarugir-App/dxvk/blob/v2.3/src/d3d9/d3d9_device.cpp#L6784-L6799)
makes the query-driven submission decision above both drivers. A qualified
EVENT forces a flush. Other EVENTs supply a strong hint. Qualified
non-EVENT queries supply a weak hint.
The [v3.2.1 END path](https://github.com/Sikarugir-App/dxvk/blob/v3.2.1/src/d3d9/d3d9_device.cpp#L7831-L7846)
uses the same distinction. KosmicKrisp's [visibility
buffer](https://github.com/shadexternals/mesa/blob/1c853169eff74d19a521094ac26964acb4652e93/src/kosmickrisp/vulkan/kk_cmd_draw.c#L432-L434)
and [mapped query reports](https://github.com/shadexternals/mesa/blob/1c853169eff74d19a521094ac26964acb4652e93/src/kosmickrisp/vulkan/kk_query_pool.c#L509-L552)
differ from MoltenVK's [conditional cross-pass accumulation](https://github.com/KhronosGroup/MoltenVK/blob/v1.4.2/MoltenVK/MoltenVK/Commands/MVKCommandEncoderState.mm#L1887-L1939)
and [synchronized availability checks](https://github.com/KhronosGroup/MoltenVK/blob/v1.4.2/MoltenVK/MoltenVK/GPUObjects/MVKQueryPool.mm#L33-L101).
These code paths were not timed separately.

## Correctness evidence

The [bounded model](../../../specs/verification/tla/PeQuerySubmissionHints.tla)
checked 402 reachable states for safety and progress. All 15 targeted
negative controls failed as expected. They include a delayed registration
that overwrites a later BEGIN and a draw that bypasses a pending group.
The complete TLC suite passed all 346 configurations. The native property
test checked 100 pairs of overrides, 3,840 histories, 7,776 device traces,
531,441 writer traces and 400,000 randomized steps at production thresholds.

All 273 native tests passed in a serial run. While TLC was active, the
unmodified dense resource ID stress test failed twice at the assertion
that a reader had completed at least one lookup. It has no startup barrier
between the writer and its readers. The same test binary passed alone
and in the full serial run after TLC finished.

The public D3D9 fixtures ran on both x86 and x64 under Sikarugir 11.

| Build | Setups | Passed checks | EVENT draws | Visibility results | Matching visibility readbacks |
| --- | ---: | ---: | ---: | ---: | ---: |
| Measured follow-up | 22 | 110/110 | 1,352 | 210 | 492/492 |
| Integrated default | 28 | 140/140 | 2,120 | 306 | 654/654 |

With the integrated DLLs, unset overrides and explicit `22` produced the same
visibility counts and pixel hashes on both architectures. The multithreaded
case added a second EVENT reader and an adjacent BEGIN on a different thread.

During integration we reproduced a missing submission when a software
vertex transform sent the next draw directly to the UP writer. The trained
query timed out while polling without FLUSH. Both UP writers now use the
same pre-draw check as the fast recorder. The x86 and x64 fixtures verify
that an indexed or unindexed software-transformed draw can trigger the cut.
Adjacent queries returned 256 and 0 samples after one triggering draw.
Nested queries returned 256 inner and 768 outer samples. Tests also cover
a trained query across Reset, FLUSH without a following draw, forced
locking and Present as the final record of a full 16-record writer.
These checks do not establish pixel equivalence across every game frame.

## Conditions and checks

The machine was a 16 GB M1 MacBook Air. All timed runs used x86 D3D9 in WoW64,
the perf profile with validation and renderer frame sampling disabled, and
ESYNC and MSYNC off. The CoP benchmark used High, `renderer_r2.5`, 1280×720
windowed, VSync off, two game threads, 32 audio targets and EFX off. The
requested and post-run configuration files matched. The cooldown gate
required an unlocked screen, nominal thermal pressure, at least 60 seconds
since the previous run and a maximum launch temperature at or below 50 °C.
The desktop and caches remained live. The new runs launched at 48.64,
49.53 and 49.34 °C. Thermal pressure stayed nominal at the sampled
points. Background work and temperature varied during the scene.

The code was based on `736d71e8` with the changes described here. The staged
x86 DLL SHA-256 starts with `57e9a02a5dac2e15` in the original crossover and
`9d639ae5a901ef70` in the follow-up. The default-on build used for functional
verification has x86 hash `7c59e09bf4b44eeb` and x64 hash `d097f18877874ae0`.
The game was not timed again after promotion. The Unix provider
(`efb49daaf16cf3c3`) and bridge DLLs were byte-identical. All five staged
artifacts were checked. The ABI handshake was `0x119bc3aab9c5313c`.
Wine binaries, prefixes and installed renderer artifacts were isolated from
the shared Wine trees. All policy runs used dxmt9 on Sikarugir 11.0 r1 with
`extescape-v1`. Captures establish scene presence. They sample different
times and cannot prove identical rendering. The catalogue warns that
this patched Wine is outside the listed alternatives for CoP. The
recorded Wine identity, ABI handshake and acquisition path match the
previous comparison.

Both PE architectures retained the 12 public exports and original query
wrapper allocation size (136 bytes on x86 and 160 on x64). The 11 representative
functions in the PE audit manifest and four additional constant setters had
unchanged instruction, byte and direct-call counts. The internal fast draw
recorder includes one extra conditional call site relative to the original
tree and matched the measured follow-up on all three metrics. The local
check used the saved DLLs and lowered the relevant ThinLTO members to COFF
to check the vtable reference owner. These are static counts.

The game score is the `[general]` average from the newly written
`*benchmark.result`, checked against frame count divided by the sum of
reciprocal per-frame FPS values. Frame times use `1000 / FPS`. Each run
contributes one observation. Tables average per-run statistics, using
nearest-rank p95 and p99. Crossover ratios use matched blocks. Development
ratios compare a single observation with the prior mean. Renderer
counters use all encoded Presents, including loading. The bridge's
`bridge_commit_chunk` counter includes ring doorbells. Only the separate
producer trace counts ring publications.

## Archived invocation

The archived candidate binaries were staged as in [the build guide](../../build.md)
with a private patched Sikarugir 11.0 r1 root and prefix using `extescape-v1`.
The following command records the environment used for candidate `22`.
The PE policy variables only apply to those older binaries.

```sh
SikarugirAppWine11=1 WINEARCH=win64 WINEESYNC=0 WINEMSYNC=0 WINEDEBUG=-all \
DXMT9_LOG_LEVEL=info DXMT9_EXPERIMENT_PROFILE=perf DXMT9_PERF_FRAME_SAMPLING=0 \
DXMT9_EXPERIMENT_WINE_DLLOVERRIDES='mscoree,mshtml=;d3d9,winemetal_dxmt9=b;d3dx9_25,d3dx9_26,d3dx9_27,d3dx9_28,d3dcompiler_43=n,b' \
DXMT9_PE_EVENT_STALL_LATCH=2 DXMT9_PE_OCCLUSION_STALL_HINT=2 \
DXMT9_STKCOP_LANE=day DXMT9_STKCOP_PRESET=high \
DXMT9_STKCOP_RENDERER=renderer_r2.5 DXMT9_STKCOP_VID_MODE=1280x720 \
DXMT9_STKCOP_SND_TARGETS=32 DXMT9_STKCOP_EXTRA_ARGS='-max-threads 2' \
scripts/run_python.sh scripts/run_apps/run_experiment.py run app-d3d9-stkcop-bench \
  --wine-manifest "$WINE_MANIFEST" --wine-id sikarugir-11.0 --prefix "$PREFIX" \
  --skip-stage --output-suffix "$TAG" --capture-delay-sec 115 --timeout 420
```

The mode table identifies the settings for each historical build.
The original crossover used the first build. Current code retains the
Present fix and the `22` behavior. Check the game-owned
score with `scripts/run_python.sh scripts/perf/summarize_stkcop_fps.py` and
the result path.

The local evidence directory in `source` retains the run order, thermal
records, launch environment, per-file hashes, captures and raw results.
`candidate-qualify.py` checks the follow-up runs and `candidate-summary.py`
recomputes the comparison. `aggregate.py` and `segments.py` cover the earlier
crossover. The diagnostic patch and parsers are separate local artifacts.
Neither performance DLL includes the diagnostic timestamps.
