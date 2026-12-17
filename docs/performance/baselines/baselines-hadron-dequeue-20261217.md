---
domain: baselines
workload: SFIV
title: "SFIV worker waits and producer publication on ARM64 Hadron"
type: experiment
status: provisional
updated: 2026-12-17
source: experiments/output/benchmarks-h041-dq-1217, experiments/output/app-d3d9-sfiv-benchmark-h041-dq-1217-sfiv, experiments/output/sfiv-dequeue-20261217/{present-work.json,full.json,reference-v1.json,breakdown.json,strata.json,verified.json,sfiv-score.json,queue-waits.html,measured/sha256.txt,pe-abi-x86.json,pe-abi-x64.json,command-occlusion.log,command-occlusion.json.staged-build.json,occlusion-present-work.json}, docs/performance/baselines/baselines-hadron-overlay-20261217.md
related: specs/backend/direct-wire-encode/spec.md, specs/d3d9/recorder/spec.md, scripts/perf/analyze_present_work.py
---

# SFIV worker waits and producer publication on ARM64 Hadron

**The slowest 5% spent 5.615 ms longer in dequeue on average. Ordinary
empty-queue waits accounted for 5.075 ms of that difference.** The time
from the last notification to the worker's return grew by only 0.004 ms.
On the producer, the interval from the preceding Present's recorder
settlement to the next successful `BeginScene` grew by 5.009 ms.

These are overlapping elapsed intervals. The first place to investigate
is the producer thread before scene entry. Two much longer stalls occurred
inside encoding and need separate investigation. This measurement changed
no spin budget, queue capacity, timeout, publication cut or pacing policy.

## One targeted run

The inclusive Present range 13,861–17,880 comes from the
[indexed overlay study](baselines-hadron-overlay-20261217.md). The
application binary, requested INI, launcher environment, Wine runtime
and performance profile matched. The candidate emits more diagnostics.
Each score is a single observation and cannot establish a regression or
speedup. The older log has no breakdown of its 4.420 ms dequeue difference.

| Observation | Previous overlay | Queue sampling |
| --- | ---: | ---: |
| Game result, FPS | 120.79 | 119.81 |
| Points and rank | 14,897 A | 14,817 A |
| Draws in the 4,020 intervals | 3,203,968 | 3,203,959 |
| Window elapsed, ms | 42,543.836 | 43,122.402 |
| Window renderer FPS | 94.49 | 93.22 |
| Median, ms | 9.9845 | 9.9430 |
| p95, ms | 13.347 | 14.754 |
| p99, ms | 15.324 | 17.070 |
| Maximum, ms | 16.718 | 93.214 |
| Intervals longer than 1/60 s | 1 | 49 |

The game score changed by −0.81%. The renderer figure uses encoder
snapshots and varies with game phase. Across the whole process including
UI, 27,914 positive intervals covered 326,163.891 ms at 85.583 FPS.
Ordinal 2 had zero elapsed time. The first positive interval was ordinal
3 and the last was 27,916. Each joined exactly once to worker and PE rows,
with complete publication gaps and a first scene marker.

## Where the worker waited

Rank the window by descending wall interval, breaking ties by ascending
ordinal. Compare the first 201 with the other 3,819. Percentiles use
nearest rank. All timing tables show milliseconds per Present. Differences
use the unrounded means.

| Worker measurement | Fastest 95% | Slowest 5% | Difference |
| --- | ---: | ---: | ---: |
| Wall interval | 10.409 | 16.767 | +6.358 |
| Total dequeue | 9.198 | 14.813 | +5.615 |
| Ordinary empty wait | 1.202 | 6.277 | +5.075 |
| Empty wait with an open command buffer | 7.485 | 8.037 | +0.551 |
| Spin and yield | 0.356 | 0.363 | +0.008 |
| Provider ingestion | 0.151 | 0.127 | −0.024 |
| Pending publication retry | 0.0016 | 0.0063 | +0.0047 |
| Initial queue lock | 0.00010 | 0.00010 | −0.000005 |
| Ready FIFO service | 0.000001 | 0 | −0.000001 |
| Remaining dequeue work | 0.00241 | 0.00246 | +0.00005 |
| Chunk encoding | 1.152 | 1.890 | +0.738 |

The [worker](../../../specs/backend/direct-wire-encode/spec.md#47-per-present-counter-attribution)
received 7,818 items directly and six through the ready FIFO. No lookahead
poll entered the provider. Across 8,041 spin calls, elapsed time averaged
178 µs including yield and any descheduling. Fifteen Presents exceeded
1 ms of spin time. Ordinal 14,477 reached 10.082 ms in one call. A polling
budget cannot bound time spent off the CPU.

The following rows subdivide the two empty waits above. They exclude
six pending publication retries. A timed-out predicate owns the entire
wait. Each other wait splits at the last observed in-range notification
under the queue mutex, if one exists.

| Empty wait component | Waits | Fastest 95% | Slowest 5% | Difference |
| --- | ---: | ---: | ---: | ---: |
| Before notification | 7,750 | 8.1747 | 12.8796 | +4.7050 |
| Notification through predicate return | Same 7,750 | 0.0406 | 0.0446 | +0.0040 |
| Expired predicate | 241 | 0.4658 | 1.3895 | +0.9237 |
| Return without a stamp | 3 | 0.0065 | 0 | −0.0065 |

The post-notification mean was 21.15 µs per covered wait. It includes
notification, scheduling, mutex reacquisition and predicate evaluation.
Unstamped returns have no inferred wake timestamp. These data provide
little support for changing how the worker is woken.

## When the producer published

The [PE recorder](../../../specs/d3d9/recorder/spec.md#producer-work-by-present)
records QPC after the shared publication and sleeping-consumer check.
Previous recorder settlement follows the prior bridge call, logging and
deferred releases. The public Present call may still be returning. The
first successful scene marker follows the recorder guard. All four
publication segments use PE time alone. The worker uses its own clock.

| Producer measurement | Fastest 95% | Slowest 5% | Difference |
| --- | ---: | ---: | ---: |
| Present publication to Present publication | 10.447 | 16.042 | +5.594 |
| Previous publication to settlement | 0.156 | 0.138 | −0.018 |
| Settlement to first successful BeginScene | 0.756 | 5.764 | +5.009 |
| BeginScene to first publication | 1.370 | 0.853 | −0.516 |
| Subsequent publication gaps | 8.166 | 9.286 | +1.120 |
| Post-publication WAKE calls, separately timed | 0.0134 | 0.0145 | +0.0011 |

The first three segments together grew by 4.474 ms. The pre-scene
interval reached 5 ms in 171 of 201 slow frames and 38 of 3,819 others.
This threshold describes the observed distribution. It was chosen after
measurement. The marker cannot separate game code, FEX translation, driver
calls, Wine waits or scheduling. The median absolute difference between
wall and publication intervals was 0.0835 ms, with p95 of 0.2734 ms.
Across the window their Pearson correlation was 0.544. Both threads can
progress independently, especially during a stall.

### Control for work shape

All 216 one-chunk intervals fell in the faster group. Among 3,804
two-chunk intervals, retain the original group labels and compare like
cases without ranking again.

| Difference between slow and fast means, ms | No timeout or growth | Deferred timeout |
| --- | ---: | ---: |
| Faster / slower counts | 3,393 / 168 | 210 / 31 |
| Wall interval | +5.581 | +4.870 |
| Dequeue | +5.635 | +4.927 |
| Ordinary empty wait | +5.763 | +4.175 |
| Deferred empty wait | −0.045 | +0.539 |
| After notification, nested | +0.003 | +0.012 |
| Settlement to BeginScene | +5.820 | +0.958 |
| BeginScene to first publication | −0.042 | −0.023 |
| Second publication gap | −0.104 | +3.859 |
| Encoding | −0.053 | −0.054 |

Without a timeout or local ring growth, **167 of the 168 slow frames**
took at least 5 ms before scene entry. Ordinary empty wait and that
pre-scene interval had Pearson r = 0.996 across all 3,561 cases. Ordinal
16,862 spent 11.533 ms before scene entry and 11.344 ms in ordinary wait.

All 241 timeouts coincided with three command buffers and a final pass
close. The worker can return to ordinary wait after closing the pass.
Ordinal 17,135 took just 0.306 ms before scene entry and 20.229 ms
between publications. It spent 9.875 ms in deferred wait and 9.887 ms
across two ordinary waits. A longer timeout cannot make the producer's
second publication arrive sooner.

## Two encoding stalls

| Ordinal | Wall, ms | Dequeue, ms | Encoding, ms | Slow local reservations, ms |
| ---: | ---: | ---: | ---: | ---: |
| 14,397 | 84.884 | 9.563 | 75.275 | 0.1254 |
| 17,152 | 93.214 | 8.316 | 84.874 | 0.1273 |

These were the only two local constant/UP ring growths in the window.
The reservation timer includes allocation and adding the buffer to the
residency set. It accounts for little of either stall. There were no
timed Metal allocator waits or draw pipeline misses. Excluding these two
ordinals, mean encoding time in the remaining slow group was 0.048 ms
lower than in the faster group.

All 2,242 PE constant fallback attempts, including 1,523 indexed attempts,
occurred three or four ordinals later. All seven PE pacing calls fell two
to five ordinals after growth and totaled 84.069 ms. Pacing can target
older completions. No busy command slot or SYNC call was recorded.

The full log had eight growths including initial allocation at ordinal 2.
The [local ring](../../../src/dxmt9/metal/dxmt9_direct_metal_backend_internal.hpp)
starts at 8 MiB. [`reserveRingBump`](../../../src/dxmt9/metal/dxmt9_direct_metal_rings.mm)
at least doubles capacity. A single uninterrupted ring would reach at
least 512 MiB and 1 GiB on allocations seven and eight. The log does not
measure capacity or physical residency. The previous run also had a
62.665 ms encode at a growth outside its selected window.

## Next measurements

1. Bracket the public Present return and first scene entry on the same
   producer thread. Use thread CPU and scheduler states to distinguish
   running, runnable and blocked time. Verify thread identity on this
   Wine/FEX runtime before attributing work.
2. On a local ring growth, record the old and new capacities and the
   overlap that ruled out reuse. Time the first use, the
   [residency set commit](../../../src/dxmt9/resources/dxmt9_residency_set.mm)
   in `ResidencySetTracker::commitIfDirty` and the
   [Metal submission](../../../src/dxmt9/metal/dxmt9_direct_metal_encoder.mm)
   separately. The coincidence with growth does not establish which call
   stalled. Keep the reuse and lifetime policy unchanged pending evidence.

## Reproduction and checks

The first command prints the launch plan. The measurement used `--run`
and the existing sensor helper. The second command replays the saved logs
offline. Use ordinals 3 through 27,916 for the UI-inclusive report.

```sh
scripts/run_python.sh scripts/run_suites/run_d3d9_benchmarks.py \
  --scene sfiv --fex-l1 fixed --tag h041-dq-1217

sf=experiments/output/app-d3d9-sfiv-benchmark-h041-dq-1217-sfiv
scripts/run_python.sh scripts/perf/analyze_present_work.py \
  --host "$sf/dxmt9.log" --producer "$sf/StreetFighterIV_Benchmark_dxmt9.log" \
  --first 13861 --last 17880 --include-rows --out /tmp/sfiv-dequeue.json
```

The run used ARM64 Hadron 0.4.1-b987338b, Wine 11.22-57-g7b181b4db7,
FEX-2611.1-12-ge77f0c2 and the x86 guest. The launcher passed `-nojit`
and delivered `FEX_DYNAMICL1CACHE=0`. Internal FEX activation was
unobserved. MSYNC was requested but unconfirmed. SFIV used the title
menu, Battle + Demo at 1280×800, 60 Hz, variable frame rate and VSync off.
The maximum pre-launch sensor reading was 44.53 °C at thermal state 0.
The harness captured the result screen after 285 s and reached its
allowed 45 s timeout there. Process elapsed was 330.744 s. The runner
reported `status=pass`, `timed_out=true` and child exit code −15.

The build identified as `v0.2.0-6-g71f3ef11+`. Staged SHA-256 prefixes
were `32053df11831f87e` for the provider, `0e15995dbc4f7593` for x86
D3D9 and `6970b16cd036ee7b` for the bridge. The ABI handshake succeeded
and WSI reported `legacy-macdrv-symbols`. No GPU capture or validation
ran. Both logs had the same two Mesa startup messages about unsupported
`glGetUnsignedBytevEXT`. No dxmt9 GPU command-buffer error, pipeline
build failure, command reject or requested Present sync was observed.

The periodic counter differences matched the joined draw, command-buffer,
final-close, upload and shadow totals. All 109 PE checkpoints matched
cumulative staging bytes and indexed fallback attempts. The x86 and
x64 ThinLTO audits compared 15 PE entry points with a clean build of
`71f3ef11`. Byte lengths, instruction counts and direct call counts
matched on both architectures.

After the game run, the PE constructor was changed to initialize the
process-wide logging and scene observation flags once, so a second device
cannot rewrite flags read by the first. The rebuilt x86 D3D9 hash starts
with `d568a72f8db09e51`. Both PE builds retained the measured codegen
counts. The provider and x86 bridge hashes stayed unchanged. The SFIV
score belongs to the earlier DLL. The final build passed all nine
command-stream readback grids and the grouped and overlapping occlusion
checks with frame sampling enabled on Hadron x86. All four positive
occlusion intervals joined with explicit flush requests and scene markers.
