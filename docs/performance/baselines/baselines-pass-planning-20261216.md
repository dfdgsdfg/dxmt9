---
domain: baselines
workload: STALKER CoP Day + 3DMark05 GT1 + SFIV
title: "CoP producer waits, occlusion history and Metal pass planning"
type: experiment
status: provisional
updated: 2026-12-16
source: experiments/output/optimization-20261216-1015/{analysis.json,analyze.py,intervals.jsonl,overlap.py,host-overlap.json,verify.py,verified.json,cop.json,cop.p5,cop.p6,cop.native,gt1-analysis.json,sfiv-analysis.json,read-gt1.py,read-sfiv.py,diag.sha256,release.sha256,formatted/release.sha256,conditions.jsonl,hoist-bench.cpp,hoist-result.json,island.cpp,island-before.log,island-final.log,Result.xml,chart.py,chart.template,chart-test.log,test-chart.mjs,cop-frame-timing.html,cop-frame-timing.png,enumerated5.json,enumerated-final.json,enumerate-final.py,check_lower.py,queue-delta.py,queue-delta.json,query-control/release.sha256,query-control/checks/x86-full.log,audit-final.py,final-checks/release.sha256,final-checks/conformance.log,final-checks/validation.json,multipass-control/release.sha256,multipass-control/checks/x86-full.log,verified-runtime/release.sha256,verified-runtime/conformance.log,verified-runtime/validation.json,enumerate-verified.py,enumerated-verified.json,queue-verified.py,queue-verified.json,verify-current.py,verified-current.json,audit-verified.py}, experiments/output/app-d3d9-stkcop-bench-opt-1216-1015-cop/{daybenchmark.result,stkcop-requested.ltx,result.json,dxmt9.log}, experiments/output/app-d3d9-3dmark05-opt-1216-1015-gt1/{result.json,dxmt9.log,benchmark-results/opt1216-1015-gt1.3dr}, experiments/output/app-d3d9-sfiv-benchmark-opt-1216-1015-sfiv/{result.json,dxmt9.log,sfiv-requested.ini}, tests/ephyra/out/opt-tbqCBuBx/{before-cpu.log,after-cpu.log,before-gpu.log,after-gpu.log,after-novalidation.log,queue-final-full.log,phase2/recheck-before,phase2/last/current/recheck}, tests/ephyra/out/opt-tbqCBuBx/phase2/logs/{direct-wire-metal-oracle-before.log,cross-chunk-render-graph-prop-before.log,cross-v3.log,profile-delta.log}, tests/ephyra/out/opt-tbqCBuBx/phase2/last/logs/{after.sha256,oracle-0.log,oracle-1.log,dead-cpu-before.log,dead-gpu-before.log,all-no-tla.log,ephyra.log,final-hunt.log,tla-final.log,join-final.sha256}, tests/ephyra/out/opt-tbqCBuBx/phase2/last/fallback/{bench.cpp,bench-build.py,bench.py,bench-verified.json,before.hpp,current/recheck,ds_probe.mm,fusion_probe.mm,rotation_probe.mm,rotation.sh,sanitize.py}, tests/ephyra/out/opt-tbqCBuBx/phase2/last/fallback/logs/{after.sha256,bench-verified.log,gpu-paired-before.log,only-depth-gpu.log,ds-before1.log,ds-verified.log,fusion-before.log,fusion-verified.log,oracle-0.log,oracle-1.log,differential-0.log,differential-1.log,driver-verified.log,cargo-all.log,ephyra.log,hunt-verified.log,tla-aspects.log,all-no-tla.log,sanitize.log,rotation-0.log,rotation-1.log}
related: docs/research/metal-direct-translation-opportunities.md, docs/performance/baselines/baselines-command-stream-gt1-sfiv-20261216.md, docs/performance/baselines/baselines-cop-command-stream-20261216.md, specs/backend/pass-lowering/spec.md
---

# CoP producer waits, occlusion history and Metal pass planning

**Keep the 512-record cut and grouped OCCLUSION submission.** In the late
CoP window the producer spent 72.55 ms between the Present return marker
and BeginScene on long frames, against 5.49 ms on ordinary frames. Earlier
host encoding and Metal submission had already returned for most of that
time. The owner of the wait remains open.

Two CPU shortcuts avoid building unnecessary pass plans. A third
removes a 16 KiB temporary from the depth store predictor. All three
reduce measured costs on synthetic inputs. The single game runs show
no clear FPS gain. The workload harness also exposed a depth reload
bug. The follow-up GPU controls found lost depth, lost visibility
contributions and redundant encoder changes. Pixel checks alone missed
two sample-count regressions.

## Runs and comparison limits

One launch per game on Apple M1, Sikarugir 11.0 r1, x86 under WoW64.
The working tree was based on `dae97d0e` with the integrated command paths,
adaptive EVENT and grouped OCCLUSION. All used the perf profile, counters
on, validation off and ESYNC off. Only SFIV used MSYNC and frame sampling.
The [earlier CoP](baselines-cop-command-stream-20261216.md) and
[GT1 and SFIV](baselines-command-stream-gt1-sfiv-20261216.md) runs used
the previous binaries with the command switches enabled.

| Workload and observer | Earlier FPS | This run | Change | Qualification |
|---|---:|---:|---:|---|
| CoP Day, game average | 55.666 | 56.0144 | — | Diagnostic build with extra probes, 6,607 frames in 117.952 s |
| 3DMark05 1.3.0 GT1, Return To Proxycon | 35.6685 | 35.3665 | −0.85% | Official result at 1024 × 768 |
| SFIV Battle + Demo, first 14,000 positive intervals | 70.3003 | 70.4821 | +0.26% | Renderer at 1280 × 800 before the read fault |

CoP ran at 1280 × 720 High with `renderer_r2.5`, 32 sound targets and
`-max-threads 2`. The requested configuration matched the earlier game
file byte for byte. The private diagnostic included the queued liveness
fix and the shadow hoist shortcut. It preceded the scratch replay shortcut
and final color mask accounting. The two other games used the same later
binaries. The build manifests identify all five artifacts for both PE
architectures and the Unix provider. The measured provider hashes start
with `ec6dfe2eea4d` for CoP and `4dfde19a9f31` for GT1 and SFIV.

**All three game runs predate the final store and query fixes.**
The formatted build (`aae153c89253`) and the game build for GT1 and SFIV
passed the original Wine matrix. The new first-BEGIN fixture subsequently
failed on the formatted provider. The next provider (`66179409b572`)
passed that fixture but failed a new three-pass sample-count check.
The verified provider (`9021320d3a10`) passed both. All four PE library
digests match across these builds. The verified provider has no game FPS
result.

Both CoP logs reported an OpenAutomate plugin load failure and repeated
`OA not initialized` messages. Both runs wrote a Day score and per-frame
statistics. The alignment checks below validate the frame sequence used
for this diagnostic. No log reported GPU command buffer errors or draw,
function, library or PSO build failures.

GT1 completed in 110.777 s of process time. Its new `.3dr` contained one
positive FPS result in `Result.xml`. The game omitted the scored frame
count and duration. The process encoded 3,675 Presents.

SFIV's requested INI and executable matched the prior MSYNC run. VSync
was off. The first 14,000 samples took 198.631951 s with a 6.2545 ms
median and 74.638 ms p99. All 14,919 consecutive positive intervals
(frame IDs 3–14,921) took 218.453025 s for 68.2939 FPS. Wine then reported
a read from `00000048` at `004C4F8E`, the same fault as before. The
runner allowed a timeout and recorded `pass`, `timed_out=true` and
return code −15 after 330.799 s. **SFIV has no final game score.** The
last counter snapshot preceded the fault.

## P5. Where CoP spends long frames

The capture joins PE publication, Present settlement, public return,
BeginScene, first record, EVENT poll, provider admission, encode and
host Metal commit. A frame belongs to the window containing its game
time midpoint. A long frame exceeds 50 ms in the game report. The first
five rows below partition the publication interval. Values are group
means in milliseconds for 88–112 s.

| Interval | Long, 37 | Ordinary, 827 |
|---|---:|---:|
| Previous Present publication to public return marker | 0.018 | 0.023 |
| Return marker to BeginScene marker | **72.555** | **5.491** |
| BeginScene marker to first EVENT GetData entry | 0.063 | 0.075 |
| First EVENT entry to first chunk publication | 6.690 | 5.368 |
| First chunk publication to next Present publication | 14.536 | 13.896 |
| **Total between Present publications** | **93.862** | **24.852** |

The 67.064 ms difference in the second row accounts for **97.18% of
the 69.010 ms difference inside this capture**. Moving both window edges
by one or two seconds gave 96.93–97.37%. Removing the two longest frames
left 66.07 ms in that row for the remaining 35 long frames. This result
cannot assign a share of the performance difference to a Vulkan backend.

The following measurements overlap the partition above. CPU time covers
a slightly wider interval from a sample just before the return marker
through a sample just after first EVENT entry, including probe overhead.

| Observation, ms | Long | Ordinary |
|---|---:|---:|
| Producer sampling interval, elapsed time | 72.628 | 5.578 |
| CPU time on that producer thread | 0.203 | 0.129 |
| Return marker to prior work's last encode return | 1.742 | 1.796 |
| Return marker to prior work's last host commit return | 1.721 | 1.774 |
| Later of those two returns to BeginScene | **70.814** | **3.695** |
| First EVENT call duration | 0.011 | 0.015 |
| First chunk publication to encode start | 0.098 | 0.101 |
| Encode start to first covering Metal commit entry | 4.133 | 4.026 |
| Host duration of that commit call | 0.017 | 0.016 |

For each interval, take the last encode return and last tagged commit
return through the prior Present sequence. Check the result independently
against the latest observed native encode or commit return before BeginScene
in timestamp order. Both methods agreed for all 864 late intervals at
both ends of the clock calibration range. Even the shortest remaining
gap among the 37 long frames exceeded 29.7 ms. CPU time over the wider
producer bracket stayed below 0.75 ms for each of the 37.

All 864 first EVENT polls returned `S_OK`. The first chunk held 512
records in 863 intervals. An earlier publication cannot move time that
elapses before the first record. The BeginScene marker follows the
conditional recorder guard. The capture cannot separate guard acquisition,
Wine or application waits, thread scheduling or a dependency on GPU
completion. A host commit return says only that submission returned.
The next discriminating measurement is a producer thread state trace
with markers on both sides of the guard and GPU completion on the same
timeline.

### Alignment checks

- The best fit of the game frame times to consecutive Present publications
  began at ordinal 88 for the full score and for each quarter. Median
  absolute residual was 0.0026 ms and p99 was 0.0326 ms.
- There were 6,696 Present rows and 6,664 consecutive EVENT issue/poll
  matches by object, object generation, END generation and device epoch.
  They cover all 6,607 scored intervals.
- All 19,498 producer sequences matched provider admission and encode
  start/end. Membership covered 20,976 tagged Metal command buffers.
  The two untagged commit records preceded the score. Multiple buffers
  can share a commit call.
- The PE clock bracket around the native clock sample had a median
  half-width of 2.15 µs and p99 of 9.05 µs. The producer used a single
  native thread ID. The longest half-width over the entire capture was
  859.35 µs. The late long-frame clock offset range across the two
  endpoint samples was at most 13.91 µs.

## P6. A history rule for early OCCLUSION submission

The diagnostic evaluated the [history rule](../../research/metal-direct-translation-opportunities.md#offline-test-of-one-rule)
without changing submission. A qualifying END follows a pending FLUSH
on either of the object's prior two issues. Count all qualified ENDs in
each closed Present interval, including any after the optional attempt.
Choose the first candidate if at least six of the previous eight intervals
had exactly one and none had multiple. The [model](../../../specs/verification/tla/PeOcclusionHistory.tla)
and [test selector](../../../tests/native/pe/pe_occlusion_history_helper.hpp)
keep generation, epoch and budget boundaries explicit.

| Window | ENDs | Qualified | Immediate choices | Selected solitary waits / observed | Later-only waits selected / covered by actual group |
|---|---:|---:|---:|---:|---:|
| Full score | 67,535 | 3,183 | 802 | 604 / 1,016 | 19 / 17 |
| Middle, 28–88 s | 12,872 | 2,248 | 721 | 563 / 956 | 18 / 17 |
| Late, 88–112 s | 45,963 | 661 | 36 | 10 / 18 | 0 / 0 |

Of the other 26 late choices, 23 had one qualifier without a pending
response and three had multiple qualifiers without a wait. In the ten
selected solitary waits, the elapsed time from END to actual grouped
publication was 90–136.4 µs, averaging 115.56 µs and totaling **1.1556 ms**.
This measures publication timing. It gives no direct estimate of stall
time saved. Shifting both window edges by −2, −1, +1 and +2 s changed the
ten to 48, 32, 8 and 4 respectively. The small observed lead and the
coverage at risk in the middle argue for retaining grouped submission.
The selector remains test-only.

## P7. Avoiding unnecessary pass planning

An island is a run of passes considered together for reordering or
fusion. A ready adjacent pair can still fail island checks. The counters
below use the last cumulative snapshot in each log.

| Observation | CoP diagnostic | GT1 | SFIV |
|---|---:|---:|---:|
| Encoded Presents | 6,696 | 3,675 | 14,880 |
| Render pass opens | 156,835 | 44,295 | 381,767 |
| Adjacent pairs | 33,241 | 22,925 | 1,757 |
| Ready pairs | 33,192 | 15,916 | 0 |
| Islands stopped by pending clears | 6 | 13 | 0 |
| Islands analyzed | 6,669 | 3,026 | 0 |
| Failed or provably impossible scratch replays | 6,669 | 3,026 | 0 |
| Excluded by UMA constant descriptors before scratch replay | Unavailable | 3,026 | 0 |
| Fusion attempts | 0 | 0 | 0 |

CoP's separate diagnostic saw 19,221 multi-pass islands. None had a
movable shadow or depth-only pass after position zero. The planner now
returns the identity order before building footprints in this case. A
possible move still builds every footprint and checks dependencies.
Only 102 of 19,498 chunks could see lookahead, though 12,788 qualified
for deferral. The capture predates the new scratch rejection counters,
so the 6,669 failures have no finer attribution.

The [scratch preflight](../../../specs/backend/pass-lowering/spec.md#43-speculative-replay)
rejects a candidate island if a segment starts with a Query before the
first draw or includes a shared UMA constant descriptor. Scratch replay
lacks the query interpreter and a bound constant ring. Serial execution
still consumes each command in order. All 3,026 analyzed GT1 islands hit
the UMA condition, with zero Query rejections. SFIV blocked all 1,757
pairs on shared UP before analysis. Its last snapshot recorded 452,071,960
shared bytes out of 452,411,320 UP vertex bytes.

### Isolated CPU measurements

The shadow planner check compared 10,000 seeded input plans against the
previous implementation and checked reorder safety. The table gives
median elapsed nanoseconds per invocation over 16 samples per implementation
in alternating order using `CLOCK_UPTIME_RAW`.

| 16-pass plan | Earlier | New | Change |
|---|---:|---:|---:|
| Color passes | 1,380.9 | 40.4 | −97.1% |
| Only the first pass is a shadow pass | 1,374.7 | 40.8 | −97.0% |
| Last pass is a shadow pass | 1,362.6 | 1,379.7 | +1.3% |

The 256-pass last-shadow control rose 4.57%. The shortcut trades a scan
for avoiding full footprint construction on the common identity path.

The second fixture encoded twelve draws in twelve passes on a fake
backend. Each row gives the median thread CPU nanoseconds per invocation
over five batches of 500 after 128 warmups. The timer used
`CLOCK_THREAD_CPUTIME_ID` with counters disabled. A separate counter
check matched analyzed islands, failed replays and attempted pairs before
and after. The runs used separate executables.

| Island | Earlier | New | Change |
|---|---:|---:|---:|
| No early rejection | 31,490.1 | 31,043.7 | −1.4% |
| Query prefix | 10,133.8 | 6,555.9 | −35.3% |
| UMA bank at first draw | 8,316.2 | 4,655.7 | −44.0% |
| UMA bank at last draw | 15,546.4 | 4,619.8 | −70.3% |
| Query and UMA bank | 10,100.5 | 6,536.8 | −35.3% |
| Fusion disabled by fake backend | 4,611.3 | 4,629.8 | +0.4% |

These durations cover different functions and different clocks. Adding
the savings or applying the percentages to game frame times would
overstate the effect.

## Queued pass regression

The [workload seed](../../../tests/verification/fuzz/seeds/queued-pass-20261216.json)
came from CoP pass profile case 14 at seed 12345. A compatible future draw
extended the logical pass. A later clear made the store appear redundant,
but a physical flush closed the pass before the future draw could reload
its depth. The fix preserves attachment liveness through the continuation
and counts effective discards once across chunks. It keeps the immediate
full-clear shortcut and uninterrupted carry.

- Three forced closure fixtures on Apple M1 each went from 128 wrong
  pixels out of 256 to zero. GPU error counters were zero even on the
  broken path. Both validation modes passed after the change.
- On the profile fixture, a forced close now gives five physical passes,
  two depth stores and three depth discards. Uninterrupted carry and the
  unsplit stream both give four passes, one store and three discards.
- For 176 schedule combinations, discarded loads fell from 120 with a
  queued forced close, 120 with a late close and 78 with a middle close
  to zero in every mode. The [model](../../../specs/verification/tla/QueuedPassContinuation.tla)
  includes seven negative controls.

### Resolving a pending store at a planned close

The smallest cost witness begins with a draw, a cut before a second
compatible draw and another cut before a full depth/stencil clear
(`Draw+cut, Back+cut`). The second draw requires the original depth if
the first chunk is flushed. If the encoder instead survives to the end
of the second chunk, a planned close there has a fresh proof of the
following clear. Applying it saves both stores. A subsequent draw before
the clear, a missing suffix or an external flush must retain them.
The native fixture tests 56 combinations of earlier and current
visibility, intervening reload and seven aspect masks. The three-chunk
Metal fixture opens two passes. It stores depth once under TBDR and
twice under conservative lowering.

The [queued replay](../../../tests/verification/fuzz/README.md#queued-pass-replay)
uses an independent count of pass boundaries and prior writes killed
by full clears. Each profile contributed 1,024 cases at seed 12345 and
4,096 at seed 987654. Only the planned middle close changed. It saved
**906 aspect stores across 462 of 10,240 inputs**. Each input in the other
six schedules retained exactly the same counts.

| Planned middle close | Earlier | Final | Reduction |
|---|---:|---:|---:|
| Physical passes | 48,319 | 48,319 | 0 |
| Color stores | 35,186 | 35,031 | 155 |
| Depth stores | 30,790 | 30,373 | 417 |
| Stencil stores | 37,932 | 37,598 | 334 |

Exhausting both alphabets at lengths one through five gave 271,452 CoP
pass histories and 111,110 3DMark06 histories. Across all **2,677,934**
history and schedule combinations, the final encoder met the budget.
Visible schedules must match exactly. Blind schedules can retain extra
stores across cuts. The aggregate middle-close reductions were 5,458
color, 9,878 depth and 7,604 stencil stores. These are synthetic counts.
They measure neither DRAM bytes nor a game's frequency of these sequences.

### Physical query boundaries

On a fresh device, an OCCLUSION BEGIN can need a visibility buffer that
the active Metal encoder lacks. A red draw wrote the left half of a
16 × 16 target. A blue draw inside the query should pass depth only on
the right. The later full depth clear was hiding a lost reload at BEGIN.
The [physical pass model](../../../specs/verification/tla/PhysicalPassHints.tla)
and [encoder rules](../../../specs/backend/pass-lowering/spec.md#42-queued-continuation-and-attachment-lifetime)
distinguish this physical split from an issue handled in place.

| First BEGIN, Apple M1 | Passes | Depth Store / DontCare | Samples | Wrong pixels |
|---|---:|---:|---:|---:|
| Earlier TBDR | 3 | 1 / 2 | 256 | 128 / 256 |
| Final TBDR | 3 | 2 / 1 | 128 | 0 / 256 |
| Conservative | 3 | 3 / 0 | 128 | 0 / 256 |

The complementary three-chunk test puts the full clear **before** blue.
The query still closes the encoder once. Consuming the pending discard
at that split reduces depth stores from two to one. The two passes,
256 visible samples and all output pixels agree with the control.
Both tests passed with Metal validation enabled and disabled.

The CPU oracle also caught a stale slot mask when B reused A's color
slot, a query closed A, and a later draw sampled B after clearing A.
A separate witness used two handled queries in an earlier pass to shift
a three-record split between compatible draws. Production mid-chunk
commit policy is off. Four controls cover the query and limit cases.
Two further controls distinguish an absent stencil aspect from a
supported aspect omitted for one encoder.

### Physical pass fallback

The pass graph can run out of events, or a first BEGIN can open a new
physical encoder in the middle of a logical pass. With no matching
graph entry, the provider examines at most 512 subsequent wire records.
The former scan could reach a clear beyond an sRGB write change or a
draw sampling a color attachment. Both can require a depth reload.
The predictor now stops at either potential split. It computes the
decision in one pass, skips the 512-element scratch array and resolves
inherited texture owners only if a compatible draw will use the bindings.

The M1 CPU fixture ran the previous and current functions in one native
executable. The table reports median elapsed nanoseconds per call for
16 samples of each function in alternating A-B-B-A order, with warmup
and compiler barriers. Both functions had to return the expected
discard mask and deferral state for each timed input. The helper
functions model owner lookup and coverage. The clock was
`CLOCK_UPTIME_RAW`.

| Records following the opening draw | Earlier ns | Current ns | Change |
|---|---:|---:|---:|
| Full clear | 585.8 | 10.6 | −98.2% |
| Query | 585.3 | 7.7 | −98.7% |
| 16 compatible draws then clear | 655.3 | 69.1 | −89.5% |
| Same with eight inherited textures | 651.5 | 92.2 | −85.9% |
| 128 compatible draws then clear | 1,141.3 | 491.0 | −57.0% |
| 512 draws with the clear beyond the cap | 2,801.9 | 1,917.6 | −31.6% |

No game capture measured the frequency of this fallback. The table
cannot establish the effect on total encoder time.

Enabling stencil on a depth-only format exposed a second error, even
without a query. The graph predicted one encoder through the next
draw. The physical path reopened it because stencil was missing, then
loaded depth that had already been discarded. Both paths now reopen
only for a supported aspect omitted from the current pass.

On M1, the D16 and D24X8 tests each ran with and without a first BEGIN
and with stencil enabled before either of two successive draws. All
eight earlier TBDR cases had 256 wrong pixels out of 256. The four
queried cases counted 384 samples instead of 128. After the change,
all 24 combinations including both policies and D24S8 controls had
zero pixel errors and correct counts. The two depth-only formats
dropped from three or four passes to two without a query and from four
to three with a query. D24S8 retained its pass counts. A carried D24S8
pass that had omitted stencil still reopened when the next chunk
needed it.

### Visibility across encoders

Extend the first-BEGIN test by switching sRGB write mode after blue,
drawing green behind both halves and leaving the query active through
the depth clear. A final white draw fails strict LESS at the clear value.
Only the blue half should contribute. Each row uses four physical passes.

| Apple M1, 16 × 16 | Depth Store / DontCare | Samples | Wrong pixels |
|---|---:|---:|---:|
| Earlier TBDR | 2 / 2 | 256 | 256 / 256 |
| Depth fix alone | 3 / 1 | 0 | 0 / 256 |
| Earlier Conservative | 4 / 0 | 0 | 0 / 256 |
| Verified TBDR | 3 / 1 | 128 | 0 / 256 |
| Verified Conservative | 4 / 0 | 128 | 0 / 256 |

Resetting an attached Metal visibility buffer can lose contributions
from earlier encoders. The [model](../../../specs/verification/tla/Metal4VisibilityAccumulation.tla)
allows that loss. It makes no assumption about which specific offsets
a particular driver resets. The provider selects Reset on an unused
buffer and Accumulate after the first used slot. A fresh slot is zeroed
when a user draw starts counting. The completion callback credits the
retained owners before recycling the buffer. Two overlapping queries
spanning a pass change returned 384 and 192 samples, then 320 and 96
after changing the scissor widths.

A buffer holds 512 counting intervals. At 511, 512, 513 and 515 draws,
the outer query retained all 256 samples per draw and the reissued inner
query returned only its latest 256 samples. The permanent 515-draw
[rotation test](../../../tests/native/metal/direct_wire_metal_oracle_gpu_spec.mm)
on a fresh device changed sRGB mode on each side of the rotation.
It opened four passes, split once for the full buffer and returned
131,840 outer samples with all 256 final pixels blue.

A separate 32 × 32 fusion fixture draws a half-width producer and a
full-width consumer. A local BEGIN blocks fusion. With BEGIN in a
previous chunk, the old fused path returned zero samples while every
pixel still matched the control. The updated path returns all 1,536
samples, whether END follows the trailing clear or occupies the next
chunk. It still uses two encoders against three in Conservative mode,
with one fused subpass and one elided intermediate store.

### Final verification

The [public D3D9 fixture](../../../tests/conformance/d3d9/d3d9_occlusion.cpp)
reproduced the first-BEGIN failure in x86 Wine. Swapping only the provider
changed 256 samples and 128 pixel errors to 128 samples and zero errors.
In a second x86 comparison the same test executable and PE DLLs drove
a three-pass query. Swapping only the provider restored 384 samples
from 128. Both produced exactly the same green and blue pixels.
Each occlusion process recorded one query split and zero GPU errors.
The final Sikarugir 11 matrix passed all 30 checks with 15
ABI handshakes across serial x86 and x64, a 16-record x86 writer,
multithreaded x64 and software vertex processing on x86. Both Wine sync
options were off for these conformance runs.

The host passed 280 tests outside the TLA+ suite, 18 opt-in Ephyra tests
and 16 Rust tests. Both Metal validation settings passed 70 standalone
DirectWire scenarios and the differential GPU scenes. The
[physical-pass generator](../../../tests/verification/fuzz/README.md#physical-pass-fallback)
ran 50,000 sequences at each of seeds 12345 and 987654, totaling
583,299 draws with zero measured warm heap allocations. All six profiles
replayed. For the two updated model digests, fresh reports matched the
previous inputs, hits, winners and execution counts.

Three native CPU tests also passed with AddressSanitizer and
UndefinedBehaviorSanitizer on the encoder, queue and test sources.
For 8,192 additional histories of length six to eight, the instrumented
and ordinary binaries agreed on all seven schedules. The check excluded
leak detection and the Metal driver.

The [TLA+ inventory](../../../specs/verification/spec.md#exact-active-tlc-inventory)
passed 96 safety models, five progress configurations and 285 expected
counterexamples. Preserving possible query reloads can add stores in
other workloads. Game timing of the revised paths remains open.

## Local reproduction

From the repository root, use the retained captures to repeat the joins
and hash checks without starting any games. The local decoder is under
`tests/ephyra/out/opt-tbqCBuBx/p5/`. The three game folders and SHA-256
manifests are listed in the source metadata.

```sh
run=experiments/output/optimization-20261216-1015
scripts/run_python.sh "$run/analyze.py"
scripts/run_python.sh "$run/overlap.py"
scripts/run_python.sh "$run/verify-current.py"
scripts/run_python.sh "$run/queue-verified.py"
scripts/run_python.sh "$run/audit-final.py"
scripts/run_python.sh "$run/audit-verified.py"
scripts/run_python.sh "$run/chart.py"
```

Open `cop-frame-timing.html` in the local evidence directory to inspect
the five windows, filter long frames and select a Present ordinal.
`enumerate-verified.py` regenerates the exhaustive summary with the local
native encoder. The retained comparison in `queue-verified.py` checks
the recorded encoder digest against the matching queued campaign.

To repeat the queued regression independently of the private capture,
follow the [temporal workload instructions](../../../tests/verification/fuzz/README.md)
with `--target pass --seed 12345 --cases 1024 --queued-encoder` and the
`cop-pass.json` profile.
