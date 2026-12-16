# Where direct D3D9 to Metal translation can help

Reviewed 2026-12-16 on Apple M1.

**Find what the producer waits for between Present and BeginScene.**
The [follow-up capture](../performance/baselines/baselines-pass-planning-20261216.md)
placed 97.18% of the extra time in long late CoP frames in that interval.
The producer used 0.20 ms of CPU over a slightly wider interval. Keep
the current 512-record cut and grouped OCCLUSION submission. Two Metal
planner shortcuts reduced CPU cost in isolated tests. The game runs
leave the FPS effect unresolved.

## Where the time goes

These are separate, single Sikarugir 11.0 r1 launches. The dxmt9 column
comes from the [combined command stream build](../performance/baselines/baselines-cop-command-stream-20261216.md)
before the switches were retired. Both Vulkan columns used the same DXVK
2.3 x86 DLL with MoltenVK 1.4.2 or KosmicKrisp 26.99.99. The requested
game files and launcher controls match across
all three runs. All used WoW64, 1280×720 High, `renderer_r2.5`, two game
threads, 32 sound targets, ESYNC off and MSYNC off. Driver caches differed.
Wine loader logging was enabled on the Vulkan lanes. dxmt9 had renderer
counters on. These conditions limit comparisons of CPU and driver costs.

| CoP Day | dxmt9 | DXVK / MoltenVK | DXVK / KosmicKrisp |
|---|---:|---:|---:|
| Game average FPS | 55.666 | 55.289 | 52.625 |
| 8–28 s FPS | 57.991 | 57.575 | 52.288 |
| 28–88 s FPS | 65.415 | 63.173 | 61.765 |
| 88–112 s FPS | 34.115 | 38.911 | 34.773 |
| 92–112 s FPS | 35.857 | 39.697 | 37.472 |
| 88–112 s frames | 818 | 934 | 837 |
| Median frame time in 88–112 s, ms | 25.014 | 23.805 | 24.747 |
| p95 / p99 in 88–112 s, ms | 55.744 / 161.936 | 31.148 / 71.537 | 48.471 / 138.067 |
| Frames over 50 ms in 88–112 s | 44 | 24 | 41 |

The middle advantage over MoltenVK is 0.54 ms per frame. Late in the
scene, dxmt9 averages 29.31 ms per frame against 25.70 ms on MoltenVK.
Of that **3.61 ms gap**, 1.75 ms (48.5%) comes from the portion of each
frame above 50 ms. Capping all durations at 50 ms leaves a 1.86 ms gap.
This arithmetic separates typical and long frames without attributing
either part to a subsystem. The late deficit to KosmicKrisp is much smaller
and approaches zero with a two-second shift.

Section times come from accumulating `1000 / frame_fps` in milliseconds
and assigning each frame by its midpoint. Section FPS uses total frames
divided by summed duration, and percentiles use nearest rank. The excess
is `sum(max(duration_ms - 50, 0)) / frame_count` within each lane. Shifting
both bounds by each of −2, −1, +1 and +2 seconds preserved the middle lead
over both Vulkan runs and the late deficit to MoltenVK. The camera time
alignment is approximate. The 92–112 s check excludes the largest spikes
near the start of the late section.

### Work per encoded Present

| Archived dxmt9 counters | 8–28 s | 28–88 s | 88–112 s |
|---|---:|---:|---:|
| Cumulative Present endpoints | 540–1,560 | 1,740–5,520 | 5,640–6,300 |
| Draws | 2,707 | 2,399 | 3,180 |
| Logical triangles | 599,963 | 537,450 | 720,124 |
| Render passes | 20.00 | 24.27 | 27.40 |
| Color / depth stores | 24.00 / 9.02 | 29.32 / 14.26 | 33.42 / 17.39 |
| Adjacent producer-to-consumer edges | 5.000 | 5.000 | 4.995 |
| Summed GPU command-buffer intervals, ms | 11.39 | 10.44 | 15.25 |
| Drawable acquire wait, ms | 0.051 | 0.052 | 0.053 |

The encoder recorded 6,669 Presents for 6,580 scored frames. Assuming one
Present per scored frame, we used only complete 60-Present samples that
fall inside the section for every placement of the 89 extra Presents.
For a zero-based scored interval `[a,b)`, round `a + 89` up and `b` down to
multiples of 60. Divide each counter difference by that span. Queue work
can cross a sample boundary.

Late geometry and draw counts rise about a third. The raw edge count stays
near five, so counting adjacent passes alone cannot explain the slowdown.
The GPU intervals can overlap and include other work. Store actions have
different attachment sizes, aspects and sample counts. They give neither
critical-path duration nor DRAM traffic. The late interior had zero draw
pipeline misses. The only recorded Present ordinal wait occurred in the
first 60 Presents. These counters leave game execution, CPU scheduling,
query readiness and GPU work as possible contributors.

## 1. Locate the long frames before changing submission thresholds

The separate `00-probe` capture predates both query improvements and the
512-record cut. It recorded PE query calls and ring publications on one
thread plus native Metal commit feedback. Its 42.00 FPS diagnostic timing
is excluded from the comparison above. We matched 4,983 scored intervals
to consecutive PE publications. The same ordinal offset won in every
quarter, with a median absolute timing residual of 0.0023 ms and p99 of
0.0256 ms. We removed four disputed chunk accounting intervals from the
4,840 interior intervals, including two ordinary frames in the late window.

| 88–112 s in the older diagnostic, mean per interval | Over 50 ms | Up to 50 ms |
|---|---:|---:|
| Intervals | 40 | 630 |
| Prior Present publication to next publication, ms | 111.33 | 31.04 |
| Prior publication through completion of its doorbell path, ms | 0.008 | 0.009 |
| End of that path to first EVENT GetData entry, ms | **82.92** | **5.99** |
| First EVENT GetData entry to next Present publication, ms | 28.41 | 25.04 |
| Time inside that first EVENT GetData, µs | 1.86 | 1.84 |
| Union of pending query spans, ms | 8.07 | 7.54 |
| Union of reported GPU intervals on the queue, ms | 12.82 | 11.99 |

The PE interval is the sum of the prior publication's doorbell path, the
time from its end to GetData entry and the time from entry to the next
publication. All 670 EVENTs had reached their required sequence at entry
and succeeded on the first call. The 76.93 ms difference before GetData
accounts for 95.8% of the 80.29 ms difference between these two groups.
The fraction ranged from
95.8% to 96.7% when both window edges moved by up to two seconds.
Nineteen of the 40 long intervals had already spent over 50 ms before
the poll. In 32 of the 40, the time to the first chunk publication still
exceeded 50 ms after excluding pending query spans.

This is a within-capture location, **not a percentage of the gap to
MoltenVK**. A pending span covers everything between the first pending
response and success, including intervening application work. GPU coverage
uses the union of reported intervals between successive Present GPU ends,
joined by ordinal. PE and GPU clocks were never subtracted from each other.
The queue's uncovered intervals cannot establish whole-device idleness.

### Cross-check on the host clock

For the same 670 intervals, the first Metal commit after each Present
covered the next EVENT END. The provider recorded that END in
`device_c_factory.cpp` after the query adapter updated the shared slot.
The elapsed times below use the native clock. The start and end markers
are the `getrusage(RUSAGE_SELF)` samples inside two successive Present
completion callbacks in `dxmt9_direct_metal_encoder.mm`.

| Native observation, mean per interval | Over 50 ms | Up to 50 ms |
|---|---:|---:|
| Prior callback to first Metal commit entry, ms | **91.36** | **12.72** |
| Prior callback to provider EVENT END, ms | 87.74 | 9.82 |
| Provider EVENT END to first commit entry, ms | 3.63 | 2.90 |
| First commit entry to next callback, ms | 20.12 | 18.31 |
| Time inside the first commit call, µs | 17.63 | 15.94 |
| User plus system CPU across all process threads, ms | 235.33 | 70.88 |

The median time to the first commit was 54.32 versus 12.24 ms. Even
excluding the two longest frames, the long group's mean was 76.43 ms.
The main difference appears before the provider reaches the first EVENT
END. The commit call itself was short. The process accumulated about 2.11
and 2.28 CPU seconds per elapsed second respectively across the two
groups. These totals include concurrent game, Wine, Rosetta and renderer
work. They cannot identify which thread was executing in the PE gap.

### Follow-up with producer CPU and host submission timestamps

The [integrated diagnostic](../performance/baselines/baselines-pass-planning-20261216.md#p5-where-cop-spends-long-frames)
separated Present settlement and releases from the next BeginScene.
At 88–112 s the previous publication to public return took 0.018 ms for
37 long frames and 0.023 ms for 827 ordinary frames. Return to BeginScene
took 72.55 and 5.49 ms respectively. All 864 first EVENT calls succeeded.
The first publication held 512 records in 863 intervals.

After the previous work's encode and host commit calls had both returned,
an average of 70.81 ms remained before BeginScene in the long group.
GPU completion, scheduling and the reason for the wait are unresolved.
Measure thread states and both sides of the conditional BeginScene guard
before changing producer thresholds or release batching.

## 2. Use earlier query history to choose an ordered submission point

The [Sikarugir 11 query comparison](../performance/baselines/baselines-cop-query-submission-20261215.md)
held adaptive EVENT fixed. Changing immediate OCCLUSION submission to
grouped submission raised middle FPS from 62.15 to 64.27 and reduced late
FPS from 37.16 to 34.29. Late p99 went from 96.99 to 160.53 ms. Each
setting ran once. This is stronger evidence for a targeted experiment
than the difference in API layer count.

[DXVK's D3D9 device](https://github.com/Sikarugir-App/dxvk/blob/v2.3/src/d3d9/d3d9_device.cpp#L6784-L6799)
makes query submission decisions above either Vulkan driver.
[KosmicKrisp's query reports](https://github.com/shadexternals/mesa/blob/1c853169eff74d19a521094ac26964acb4652e93/src/kosmickrisp/vulkan/kk_query_pool.c#L509-L552)
and [MoltenVK's cross-pass accumulation](https://github.com/KhronosGroup/MoltenVK/blob/v1.4.2/MoltenVK/MoltenVK/Commands/MVKCommandEncoderState.mm#L1887-L1939)
address a different layer. Direct translation puts D3D9 hint history,
the writer cut, Metal visibility scopes and queue completion under one
implementation. This allows the runtime to bring the required work forward
without speculating about the returned sample count.

### Offline test of one rule

For each OCCLUSION END, qualify the object if either of its preceding
two issues had a pending FLUSH. Key by object, generation and device epoch.
Use pending observations available before the new END. Count qualifying
ENDs between published Presents, including those after the optional budget
was spent. At the first candidate, choose immediate submission if **at
least six of the last eight closed intervals had exactly one qualifying END
and none had two or more**. Otherwise keep grouping. The rule reads no
current outcome, scene time, game identity or future END. The first evaluation used archived traces.

| Archived diagnostic range | Immediate choices | Sole candidate waited, chosen / observed | Only a later candidate waited, chosen / observed |
|---|---:|---:|---:|
| 4,840 interior intervals | 879 | 831 / 1,575 | 30 / 318 |
| Middle, 2,799 intervals | 360 | 342 / 873 | 12 / 261 |
| Late, 672 intervals | 419 | 398 / 559 | 14 / 50 |
| Earlier capture, 4,836 interior intervals | 881 | 835 / 1,527 | 22 / 311 |

The final column counts cases where an early cut could miss the waiting
query. The later candidate may also be outside the group. The rule selected
71% of late solitary waits and left 249 of 261 middle later-only waits
eligible for grouping. The corresponding late count ranged from 364/531
to 421/592 across the time shifts. With windows of four and sixteen and
the same 75% threshold, late solitary waits selected were 463 and 298,
while middle later-only selections were 46 and two. Eight is a candidate
tradeoff. No optimum has been established.

The primary trace contains 57,093 ENDs and 24,358,590 polls. Its producer
timestamps place frame zero between publications 87 and 88. The earlier
capture uses a different record layout and contributes whole-window counts
only. Both traces came from the older policy. Early submission can remove
the pending observations that qualify a query, so the offline choices
depend on the earlier policy.

### Follow-up on the integrated query path

The [shadow evaluation](../performance/baselines/baselines-pass-planning-20261216.md#p6-a-history-rule-for-early-occlusion-submission)
counted every qualifying END, even after the optional budget was spent.
It made no extra submissions. Of 36 late choices, ten were solitary waits.
The actual grouped publication followed those ten ENDs by just 115.56 µs
on average. In the middle, 17 of 18 choices with only a later wait already
covered that wait in the real group. Retain grouped OCCLUSION. The
[history model](../../specs/verification/tla/PeOcclusionHistory.tla) and
selector remain experimental.

Keep the [query contract](../../specs/d3d9/queries/spec.md#31-pe-submission-hints-r-core-115g)
in `PeOcclusionHintBudget` and `D3D9QueryImpl::Issue`. Preserve one optional
attempt per published Present, epoch reset, group ownership, intervening
BEGIN/END handling, ordinary FLUSH fallback, visibility accumulation and
completion checks. Extend `PeQuerySubmissionHints` before changing the
production policy. GT1 recorded zero query bridge calls, so use it as a
control for unrelated regressions.

## 3. Measure the Metal pass boundaries that can actually change

[ANGLE's ContextMtl](https://chromium.googlesource.com/angle/angle/+/3c3174288b0b1698a4b9371df076f75b71c34341/src/libANGLE/renderer/metal/ContextMtl.mm#1874)
keeps a compatible render encoder open across API operations. dxmt9 already
supports [pass carry and attachment liveness](metal-render-pass-lifecycle.md).
Direct D3D9 access adds shader coordinate, full-overwrite, clear, sampler
and resource-use information that can prove when old attachment contents
are dead or a consumer can read the same pixel on tile.

| Last cumulative report | Presents | Passes | Raw adjacent edges | Edges overlapping uploads | Islands analyzed | Fused subpasses |
|---|---:|---:|---:|---:|---:|---:|
| CoP Day | 6,669 | 156,983 | 33,072 | 0 | 6,643 | 0 |
| 3DMark05 GT1 | 3,706 | 44,643 | 23,114 | 5,425 | 3,050 | 0 |
| SFIV 800p MSYNC | 14,820 | 380,289 | 1,894 | 0 | 0 | 0 |

CoP recorded 189,959 color stores against 58 color DontCare actions and
88,918 depth stores against 6,635 depth DontCare actions. All three old
logs assigned every pass end to `final` and recorded zero
named fusion rejections. That observer hid earlier exclusions. An adjacent
edge only says a consumer samples one producer color owner. Distortion,
filtering, mismatched extents and aliasing can all make tile access unsafe.
An island can also be analyzed for shadow reordering. The SFIV report ends
before the [known fault](../performance/baselines/baselines-command-stream-gt1-sfiv-20261216.md).

The integrated [pass counters](../../specs/backend/pass-lowering/spec.md#41-pass-and-fusion-diagnostics)
now report actual close reasons, mutually exclusive eligibility buckets,
pending clears, scratch replay outcomes and ordered proposal outcomes.
The [Metal oracle](../../tests/conformance/d3d9/evidence/command-stream-20261216.md)
confirmed 12 ready edges, 11 leading attempts, eight accepted chains and
ten elided stores. These are fixture observations. The old game logs cannot
be reclassified retrospectively.

The [follow-up planner measurements](../performance/baselines/baselines-pass-planning-20261216.md#p7-avoiding-unnecessary-pass-planning)
found no movable shadow pass in 19,221 CoP islands. The identity plan
now skips footprint construction in that case. Scratch replay also
declines a segment with a Query prefix or a shared UMA constant descriptor
before allocating scratch state. GT1 rejected all 3,026 analyzed islands
on UMA descriptors. SFIV blocked all 1,757 adjacent pairs earlier on
shared UP. CoP predates the two new rejection counters.

The [queued regression](../performance/baselines/baselines-pass-planning-20261216.md#queued-pass-regression)
showed that a physical flush can close a compatible logical pass before
a queued draw reloads depth. A first OCCLUSION BEGIN can do the same
when the current encoder lacks a visibility buffer. On M1, incorrectly
discarding depth doubled the sample count from 128 to 256. Keeping the
reload live restored 128 and corrected all 128 affected pixels. When
the next use is a full clear, the current DAG can instead prove a
pending store unnecessary at a query split or a planned middle close.
The proof belongs to that physical encoder, even if a later pass reuses
its attachment slot. This saved 906 aspect stores across 10,240 synthetic
middle-close histories with unchanged pass counts. The game runs predate
these last changes.

The [physical pass controls](../performance/baselines/baselines-pass-planning-20261216.md#physical-pass-fallback)
also found unnecessary encoder changes on depth-only formats. The
fallback now scans the wire records once and checks inherited textures
only when a later draw could sample them. A separate
[visibility experiment](../performance/baselines/baselines-pass-planning-20261216.md#visibility-across-encoders)
shows why image checks alone are insufficient. The original fused pass
produced the expected pixels while losing all 1,536 passing samples
of an inherited query. The corrected pass retains the same fusion and
elides the same intermediate store.

Before attempting further store removal, measure split causes
by aspect, extent, format and samples, then confirm the GPU cost and
compare pixels with conservative lowering. Preserve visibility scopes,
pending clears, MSAA resolve, readback ordering, write-after-read
protection and exact 1:1 coordinate proof for tile reads.

Keep scene work and Present in separate Metal 4 command buffers.
`MetalDirectBackendOps::commitSubCommandBuffer` records the CoP queue
timeout from merging them. A batch can submit several command buffers.

## 4. Transfer the useful parts of browser and VM designs

| Reference and mechanism | Where it fits in dxmt9 | Decision |
|---|---|---|
| Chromium [client](https://chromium.googlesource.com/chromium/src/+/cc6869fcee48732a9a4b9fe2eb06019aa23beb8d/gpu/command_buffer/client/cmd_buffer_helper.cc#41) adjusts the auto-flush limit using cached consumer progress and outstanding entries. The [service](https://chromium.googlesource.com/chromium/src/+/cc6869fcee48732a9a4b9fe2eb06019aa23beb8d/gpu/command_buffer/service/command_buffer_service.cc#267) consumes bounded slices and can pause between them. | `shouldPublishCommandPrefix` checks for a sleeping, empty consumer at 512 records in the first writer after Present. It published 2,193 times through 6,656 Presents, including 510 of 512 late interior samples. | Keep 512. In the follow-up, mean publication to encode was about 0.10 ms in both late groups. Revisit only if an earlier prefix can advance the covering Metal submission. |
| ANGLE [RenderCommandEncoder](https://chromium.googlesource.com/angle/angle/+/3c3174288b0b1698a4b9371df076f75b71c34341/src/libANGLE/renderer/metal/mtl_command_buffer.mm#1952) records dependencies before testing buffer identity and offset. An offset-only change emits a smaller update. | `tryRepeatIndexed` rejects any live in-stream override. `applyInStreamBufferOverrides` already tracks matched streams and the index buffer. | Count unrelated overrides separately. Only reuse proven identical consumed bindings, including backing generation, range, alias, DISCARD and NOOVERWRITE state. |
| Dawn [ImmediateTracker::Apply](https://dawn.googlesource.com/dawn/+/8b601b8ef2f046944a008b5e7fe8a272cef97d8d/src/dawn/native/metal/ImmediatesTrackerMTL.h#77) intersects dirty values with a pipeline mask and packs active ranges into per-stage blocks. | `PeShaderConstMeta::readsDirtyBank` filters float banks. CoP filtered zero bytes yet staged 2.19 GB through 6,656 Presents. | Measure useful registers, padding, repeated writes and relative addressing before considering a compact shader ABI. Keep full fallback for unknown and relative reads and preserve dirty values across shader switches. |
| Mesa Venus [ring](https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-25.3.0/src/virtio/vulkan/vn_ring.c#L431-519) chooses direct bytes or shared-memory descriptors and conditionally wakes a [virglrenderer worker](https://gitlab.freedesktop.org/virgl/virglrenderer/-/blob/1.2.0/src/venus/vkr_ring.c#L260-304) that rechecks the tail before sleeping. Android [gfxstream](https://github.com/google/gfxstream/blob/f88db696baccd22ecf9eec61b0669b2f20108007/host/ring_stream.cpp#L284-L392) separates normal traffic and large transfers. | The [shared ring](shared-ring-flat-opcode-stream.md) now has conditional wakeups, separate upload storage and sealed slab adoption through `DirectWireSlab::adoptExternal`. | Keep this design. Measure fallback bytes and producer blocking before revisiting transport. A consumed command slot cannot release resources still used by the GPU. |
| Venus [query feedback](https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-25.3.0/src/virtio/vulkan/vn_feedback.c#L580-654) copies results with availability and synchronizes reset. [Guest reads](https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-25.3.0/src/virtio/vulkan/vn_query_pool.c#L296-345) use the feedback buffer when supported. | dxmt9 already polls shared slots. `armDeferredOcclusionScopeForDraw` associates visibility contributions with every active scope. | Consider direct single-segment feedback only if the completion-to-publication delay matters. Preserve nested and cross-pass accumulation, generation and completion checks. |

The CoP ceiling for the ANGLE idea is small. Of 17,433,448 indexed draws,
3,983,485 already reused bindings. Another 537,637 candidates declined with
overrides present, at most **3.08% of indexed draws**. Other guards may also
fail, and a hit still issues a Metal draw. GT1 and SFIV recorded zero such
declines. This supports a narrow test before extending the fast path.

The transport evidence is also limited. CoP spent 193.137 ms in 17,503
doorbell calls over the entire run (0.029 ms per Present), including one
71.511 ms outlier of unknown location. Only one of 3,077 query bridge
calls was GetData. Polling can happen entirely in PE. `ReplayPublish` in
`device_c_direct_wire_ingress.cpp` occurs after admission. It cannot
timestamp the PE write. Correlate sequence IDs across stages and keep clock
domains separate. SFIV already used shared snapshots for 99.94% of UP
bytes, and still requires one copy from caller storage. A readback path
through `emitReadback`, `waitAndMaterializePendingReadbacks` and
`readbackSurface` deserves attention only if active workloads use it often.

## Evidence and reproduction

The [new capture and CPU fixtures](../performance/baselines/baselines-pass-planning-20261216.md#local-reproduction)
have their own manifests and offline checks. To recompute the **earlier**
comparisons from the repository root, use the local archive under
`experiments/output/`. These commands launch no games.

```sh
run=experiments/output/command-defaults-20261216-0640
scripts/run_python.sh "$run/pass_breakdown.py"
scripts/run_python.sh "$run/native_bracket.py"
scripts/run_python.sh "$run/query_history.py"
scripts/run_python.sh "$run/query_crosscheck.py"
scripts/run_python.sh "$run/scene_chart.py"
```

- `pass_breakdown.py` verifies game report hashes against
  `command-stream-20261215-2354/comparison.json` and
  `cop-day-s11-vulkan-nosync-20261215/results.json`. The game configuration
  SHA-256 is `233aac252910af92977bee33403318a690b6687932a24dcaed359a63d11e8f82`.
  GT1 and SFIV use `command-stream-extra-20261216-0609/gt1` and
  `command-stream-sfiv-msync-20261216-0626/sfiv`.
- `native_bracket.py` runs `first_poll_check.py` and `query_tails.py` to join
  the archived `00-probe.pe`, `00-probe.producer` and `00-probe.native` records.
  `native-bracket.json` uses Present ordinals, query identity, issue and
  sequence to match provider observations to the covering batch.
  `first-poll-check.json` excludes disputed ordinals and contains
  the window shifts. `query-tails.json` keeps all available query times
  and excludes disputed records only from chunk-specific metrics.
- `scene_chart.py` builds the self-contained `cop-day-s11.html` and
  `cop-day-s11.png` using the archived comparison and the separate diagnostic.
  The interactive table shows four-second windows through 112 s. Full scores
  include the rest of the scene.
- `query-history.json` joins the `00-probe` issue log to the previously
  aligned game report in `cop-query-policy-20261215-1946`. It reconciles
  the prior `phase-overlap.json` counts. `query-crosscheck.json` uses
  `cop-query-20261215-1922/dxmt9-on.pe`, checks the archived hashes and
  reconciles the independent totals in `old.selection.json`.

Treat the upstream links as source comparisons. The observations cannot
separate driver costs, predict a speedup, or establish a new FPS baseline
for the integrated build.
