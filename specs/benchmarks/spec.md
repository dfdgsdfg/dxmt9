---
type: "Spec"
title: "Benchmarks Spec"
description: "Benchmarks spec, ownership, ordering, and evidence mapping."
tags: [specs, benchmarks, spec]
---

# Benchmarks Spec

---

## 1. Harness Structure

Two native uninstrumented `-O3 -DNDEBUG` harnesses run frozen canonical V2
inputs without Wine:

- **Native CPU harness (`dxmt9-bench`)**: executes frozen V2 inputs through
  validation, state application or portable DirectWire encoding against an
  observer-off `BenchNullBackendOps` sink (or diagnostic `SerialReferenceOracle`).
  Supports `--batch N`, `--policy`, `--pass-lowering`, and single-process
  `--compare lowering|commit-policy` ABBA rounds.
- **Native Metal 4 GPU harness (`dxmt9-bench-gpu`)**: remaps frozen V2 synthetic
  handles onto live `D9CDevice` / Metal 4 resources, verifies bit-for-bit RT0
  pixel parity and `PassLoweringStats` outside timing, and measures `submit_ns`,
  `encode_ns` and end-to-end GPU completion `elapsed_ns`.

```mermaid
graph LR
    subgraph Harness["dxmt9-bench / dxmt9-bench-gpu"]
        WL["Frozen V2 chunk\n(CPU encode or Metal 4 GPU replay)"]
        TIMER["High-resolution timer\n(mach_absolute_time)"]
        OUT["Raw JSONL samples"]
    end
    WL --> TIMER --> OUT --> REPORT["scripts/bench_compare.sh --samples\nscripts/perf/run_pbt_bench.py"]
```

Each workload runs for a fixed number of iterations (warm-up + measured),
discards the warm-up results, and reports statistics over the measured window.
Stored baselines, ±2% multi-session repeatability qualification and live Wine
bridge counters remain tracked in [gap.md](gap.md).

---

## 2. Timing

The native runner uses `mach_absolute_time()` converted via `mach_timebase_info`
to nanoseconds. Each sample covers one chunk on the host. The default run
uses 100 warm-up calls plus one priming call per lane, 100 measured samples
per round and four rounds. No GPU work enters these measurements.

For the GPU workloads below, the timed region includes a `flush()` and GPU
wait when the claim covers completion. The draw throughput workload stops
at submission. The following sampling example applies to those workloads.

```
warm-up: 1000 iterations (discarded)
measured: 5000 iterations
report: P50, P95, P99, min, max, mean of per-iteration time
```

---

## 3. Draw Call Throughput Workload

```
for each iteration:
  begin_frame()
  for each run in grouped_draw_runs:
    submitDrawRun(run)    ; flat state + per-draw params vary by sub-workload
  flush()                 ; submit without GPU wait
  end_frame()
timer measures: time from begin_frame to flush()
```

Three sub-workloads:
- **Identical state**: all `desc[i]` identical. Measures minimum per-draw overhead.
- **State change**: `desc[i]` alternates between two different render states.
  Forces PSO cache lookup on every draw.
- **Unique shader**: `desc[i]` uses a different pre-compiled shader each time.
  Exercises the shader variant dispatch path.

---

## 4. PSO Compile Workload

**Cold (empty cache):**
1. Delete `~/Library/Caches/dxmt9/` before run
2. Submit a draw that requires a new PSO
3. Wait for PSO future to resolve
4. Measure total time from draw submission to PSO ready

**Warm (disk cache populated):**
1. Run cold workload once to populate `MTL4Archive`
2. Restart harness (new process, empty in-memory cache)
3. Repeat same draw submission
4. Measure time to PSO ready — should hit `MTL4Archive`

---

## 5. Comparison Script

`scripts/bench_compare.sh --samples` checks paired ABBA rounds in raw JSONL
(`iterations >= 1`) across `serial`/`direct-wire` (diagnostic CPU oracle),
`conservative`/`tbdr` (lowering ABBA), and `policy-off`/`policy-per-pass`
(commit-policy ABBA), requiring `post_warmup_allocs == 0` on non-serial CPU rows
and `gpu_errors == 0` on GPU rows (`allocation_scope = "unmeasured-metal-driver"`).
It reports median, IQR and percentiles per scenario, seed and lane.
`scripts/perf/run_pbt_bench.py` wraps both `--backend cpu` and `--backend gpu`
for `baseline`, two-binary interleaved `abba`, and single-process `policy-abba`
runs, emitting `bench_compare.sh`-compatible aggregate JSON.
Its separate two-file mode compares baseline and candidate aggregate JSON
with matching units and provenance. For [eligible measurements](#comparison-eligibility),
a throughput decrease or latency increase of more than 5% triggers the
`R-BENCH-4.1` regression marker.

---

## 6. File Layout

```
benchmarks/
├── dxmt9_bench.cpp               dxmt9-bench CPU runner & BenchNullBackendOps
├── dxmt9_bench_gpu.mm            dxmt9-bench-gpu live Metal 4 GPU V2 replay runner
├── direct_wire_reference.hpp     Shared FakeMetalBackendOps & SerialReferenceOracle (exported via dxmt9_benchmarks_inc)
├── seed_loader.{hpp,cpp}         Strict frozen V2 seed registry loader
├── meson.build                   Uninstrumented -O3/-DNDEBUG targets & dxmt9_benchmarks_inc
├── seeds/                        Frozen V2 stress corpus + MANIFEST.toml
│   └── pbt/                      8 deterministic 512-draw property-fuzz V2 workloads
├── baselines/
│   ├── dxmt9.json                dxmt9 stored baseline (committed)
│   ├── wined3d.json              wined3d reference (committed)
│   └── d9vk_mvk.json             D9VK+MoltenVK D3D9 reference (committed)
└── results/                      Run output (gitignored)
    └── .gitkeep
scripts/
├── bench_compare.sh              Regression comparison + report wrapper
└── perf/
    ├── generate_pbt_bench_corpus.py  Deterministic PBT V2 corpus generator + verifiers
    └── run_pbt_bench.py              CPU/GPU baseline, binary-ABBA and policy-ABBA runner
```

## 7. PE economy

### Constant setters

R-BENCH-6.1–6.4 define a separate Wine/PE lane. The PE executable owns only
public COM calls, prebuilt value arrays and Windows timing APIs; no Darwin or
Metal API crosses into PE. Reuse the existing conformance executable's device
setup/teardown and add a test-only `setter-economy` selector with a separate
translation unit. The default pixel, StateBlock, capture and lifecycle
selectors remain unchanged. An economy run explicitly reports no pixel oracle.

The bounded matrix uses all six VS/PS float/int/bool families, counts 1/3/4,
equal/last-only/all-changed shapes, an additional count-three middle-only
shape, and count-zero controls: 66 cells. Use 50 million measured calls and
10,000 warm-up calls per cell. Inputs alternate two prebuilt arrays; equality
uses identical bytes at distinct addresses, while changed cells start with
the B state and alternate A/B. Materialize a six-register neighborhood before
timing so growth is excluded and exact getters can pin surrounding values.
Independent pre-call snapshots of both caller arrays qualify source immutability;
the getter oracle must not use caller memory that a broken setter could mutate.
No Draw, Present, flush or resource mutation belongs inside a measured cell.

Select the COM family outside the measured loop. Accumulate all HRESULTs;
read QPC and process user/kernel time only around the complete loop.
Emit one structured cell receipt with raw timing values, denominators and
state checks, `cpu_scope=process`, process/calling-thread identity, plus an
exact cell-count footer. A strict host parser checks
the complete matrix, identities and footer before producing per-call values.
Zero-count controls are reported separately, never subtracted automatically.

Run fresh processes with detailed recorder/range/stopped-PC observers disabled,
using the canonical conformance runner and actual Wine staging receipts.
Strip ambient Wine/DYLD overrides as well as renderer/Metal observers; record
the effective environment digest passed to the canonical runner, its source
hash and manifest hash, and the actual Wine Unix runtime image hashes. These
receipts qualify the controlled fixture, not the entire host scheduling state.
Repeated baseline/candidate processes must load the intended PE image. Timing
includes public setter validation, the loop and warmed PendingDelta work, but
does not cover later owner emission, dirty consumption, allocation, StateBlock
recording or whole-frame scheduling. Timer resolution, warm-state bias and
Wine translation and helper-thread CPU remain explicit limitations. Neither a local win nor a native
helper microbenchmark alone promotes a renderer performance lane.

The fixed call count must be calibrated against the actual Wine timer: initial
one-million-call cells can be shorter than a CPU-time quantum, even when QPC
is nonzero. Such pilot results do not qualify CPU economy. Fifty million calls
lengthen this bounded workload without introducing clocks in the loop; raw
CPU quantization and remaining measurement resolution must still be reported.
Use explicit `GetProcessTimes`, not an assumed thread-local
`GetThreadTimes(GetCurrentThread())`: the audited Sikarugir Darwin implementation
falls back to process `times()`. The CPU metric includes any fixture/Wine/provider
helper threads; calling-thread identity identifies the setter source, not
exclusive CPU attribution. Native Darwin thread observation is a separate lane.

### Draw parents

R-BENCH-7.1–7.4 add a standalone on-demand PE fixture,
`tests/conformance/d3d9/d3d9_draw_parent_economy.cpp`. The public COM device
owns a hardware-only 32×32 FFP offscreen target, managed VB/IB, event query
and readback surface. It calls no Darwin or Metal API. The host driver
`scripts/perf/run_pe_draw_parent_economy.py` owns canonical Wine staging,
environment isolation and provenance; `summarize_pe_draw_parent_economy.py`
owns fail-closed transcript qualification.
The conformance manifest marks this auxiliary `on_demand = true`: ordinary
suite runs omit it, while an explicit `--aux-exe` selection enables it. The
dedicated driver always makes that selection, preventing a long timing matrix
from silently joining routine conformance runs.

The matrix has nine cases (`steady`, `viewport`, `viewport_scissor`, `scalar`,
`stream_offset`, `six_constants`, `vs_f3_equal`, `vs_f3_changed`,
`vs_f4_changed`) and three paths (`setters_only`, `primitive`, `indexed`):
27 cells. Each group contains 32 iterations. Default timing uses 512 measured
groups after eight warm groups, with test-only bounded overrides. Prebuilt
alternating inputs avoid timed allocation; equal inputs have distinct source
addresses. Exact getters check constant extents and surrounding registers.
The six-family case changes one register per family; VS-F cases exercise
three/four-register calls. These are fixture shapes, not a current workload
population distribution.

Each group establishes base state and executes Clear/BeginScene/seed draw
before QPC. Draw paths clear the target again before QPC so the seed cannot
make a dropped measured draw pass the pixel oracle. Only setter calls and
the selected draw belong inside QPC.
EndScene, event issue/drain and final getters/readback are outside. Process
CPU reads bracket the complete row and are explicitly broader than the sum
of QPC intervals. Raw ticks remain authoritative; rounded nanoseconds,
zero-setter controls and timer cost must not become invented exclusive costs.

A short separate trace uses the same group shape with recorder chunk logging.
All fixture-owned records use flushed stderr, the recorder logger's stream;
the canonical runner's separate stdout/stderr capture must not reorder markers
and chunk events into a false temporal proof.
`begin → timed_begin → timed_end → end` markers must be complete, ordered and
identity-qualified by case/path/group; a recorder flush inside a timed pair
rejects qualification. A trace proves only its observed run, not the absence
of all scheduler interference in an observer-disabled run. The driver must
preserve both kinds of evidence without treating traced values as economics.

Structured `draw_parent_*` schema-1 receipts include exact row closure,
raw QPC/process CPU values, PID/TID, both public vtable RVAs, HRESULT totals,
getter/input checks, two pixel values and successful final teardown. The
native script test `dxmt9-summarize-pe-draw-parent-economy` pins malformed,
stale/mismatched and missing evidence rejection before any Wine measurement.
The driver records source/build-option and five-runtime-image identities,
fixture/tool/manifest hashes, effective runner environment digest and actual
Wine runtime hashes. Output directories are new and immutable per invocation;
shared Wine-root destinations are checked during that invocation, not later
when they may have been restaged by another process.

R-BENCH-7.5 adds default-off `--group-detail`, isolated by the test-only
`DXMT9_TEST_DRAW_PARENT_GROUP_DETAIL` control. Aggregate mode preserves
schema 1. Detail mode uses schema 2 with `group_detail=1`, retaining all warm
and measured intervals in preallocated bounded storage. A separate QPC pair
brackets EndScene, event issue and the GetData/Sleep(0) loop; this is tail wall
time, not GPU execution time or exclusive calling-thread CPU. The GetData
count comes from the existing tail HRESULT aggregate, not another poll probe.
Samples are emitted on stderr after the entire matrix's CPU captures and
before its row results. The buffer is bounded by 27 rows × (8192 measured +
128 warm groups); there is no allocation or sample output between groups.

The parser binds each sample to its case/path/ordinal and warm/measured phase,
checks exact coverage and measured-sum conservation, and retains the raw
values. For each case/path/phase it reports count, sum, min, max and nearest-rank
p50/p90/p99 (sorted value at `ceil(p*N/100)-1`); an empty warm phase has no
quantiles. Slow groups remain in the sums and distributions. Detail and
aggregate recipes have distinct provenance: buffering and additional tail
clocks can affect subsequent scheduling even though neither executes inside
the setter/draw QPC pair. A detail trace still requires
all four existing markers and rejects any timed recorder flush.

R-BENCH-7.6 adds `--tail-detail` (implies `--group-detail`). Its test-only
`DXMT9_TEST_DRAW_PARENT_TAIL_DETAIL` flag requires group detail and defaults
off. Schema 3 adds `tail_detail=1` and one `draw_parent_tail` supplement
immediately after each buffered group record. Three disjoint QPC scopes
measure EndScene, event Issue and accumulated GetData calls. The difference
between their sum and the outer tail is retained as `other_qpc_ticks`, which
includes control, clock overhead and any retry sleep. The same bounded
storage and delayed-output policy applies. Failed/non-monotonic clocks and
arithmetic overflow reject the run, never omit a sample.

The strict parser requires full identity/order coverage and exact component
conservation, and reports separate warm/measured distributions per case/path.
Schemas 1 and 2 and their parsed receipts remain supported without invented
tail components. This diagnostic cannot distinguish work done within GetData
from replay, queue or GPU waits without further evidence; neither its wall
scope nor the whole-row process CPU value is exclusive PE execution time.

R-BENCH-7.7 adds test-only `--completion-window N` /
`DXMT9_TEST_DRAW_PARENT_COMPLETION_WINDOW`, bounded to 1–64, default 1.
The driver enables group and tail detail when N > 1; direct fixture use
requires those flags. N=1 keeps schemas 1–3. N>1 emits schema 4 with
`group_detail=1 tail_detail=1 completion_window=N` in metadata and schema 4
in its final footer; group, tail and row record grammars stay unchanged.

The pure fixture decision uses the phase-local group ordinal. A group drains
when its one-based ordinal is divisible by N or it is the last group in its
phase. Warm and measured windows never straddle each other. EndScene still
runs after every group outside parent QPC; only event Issue/GetData is skipped
at interior window edges. The final measured group drains before state/input
and pixel oracles. Retained VB/IB/RT/query objects remain alive across the
entire row. Per-group setup and final pixels are unchanged, so this diagnostic
does not add an intermediate-frame or programmable-shader correctness proof.

Each non-draining tail has only the EndScene call: GetData count and the Issue
and GetData component ticks are exactly zero. Required drains use the existing
helper, preserve failed HRESULT/timeout/retry handling, and report all polls.
The parser independently derives boundaries and rejects missing final/warm
drains, unexpected interior polls or timing, bad bounds and mixed schema
evidence. Preallocated storage, delayed output, raw-sum conservation and
separate tracing remain mandatory. Native bounded enumeration checks the
same helper that the PE fixture calls, including partial windows, zero warm
groups and boundary limits. The lane changes fixture pacing, not rendering
semantics or the production queue model. Lower harness CPU or shorter tails
must not be labeled as saved PE production work or game FPS improvement.

The scope remains warmed FFP with one stream and one triangle, without Present,
programmable shaders, UP, StateBlock or allocation-failure paths. Pixel checks
qualify VB/IB geometry and these selected states; constants are qualified by
getters, not shader consumption. The existing programmable pixel/refinement
lanes and wild CPU/FPS checks remain separate acceptance layers.
The setter-only pixel is intentionally the seed draw; changed setter state
is qualified by getters, not subsequent visual consumption.

---

## 8. Property-Driven Adversarial and Differential Benchmarking (`R-BENCH-8.x`)

The default [benchmark registry](../../benchmarks/seeds/MANIFEST.toml) holds
synthetic 96-draw workloads, while [the PBT registry](../../benchmarks/seeds/pbt/MANIFEST.toml)
holds 12 deterministic 512-draw workloads (`steady_512`, `const_churn_512`,
`state_thrash_512`, `raw_alias_512`, `pass_elision_tbdr`, `clear_mix_512`,
`up_mixed_512`, `stream_indexed_512`, and the 4 app-profile workloads
`cop_deferred_subpass`, `cop_r2_pass_query`, `sfiv_up_pso_churn`,
`d3dmark_profile_mix` grounded in reviewed profiles under
`tests/verification/generators/profiles/`) generated by
`scripts/perf/generate_pbt_bench_corpus.py`. The [discovery registry](../../tests/verification/fuzz/MANIFEST.toml)
separately owns Ephyra campaign findings. The following flow applies across
native CPU (`dxmt9-bench`) and live Metal 4 GPU (`dxmt9-bench-gpu`) runs,
including `R-BENCH-8.2` graduations and `R-BENCH-8.3` policy ABBA comparisons
tracked in [gap.md](gap.md).

In `dxmt9-bench-gpu`, synthetic V2 object IDs are remapped onto live `D9CDevice`
resources while preserving 4 RT-to-texture owner-alias pairs (for RAW hazard
splits and MRT subpass fusion), dual D24S8 depth-stencil attachments (for TBDR
store elision), occlusion query pairs (`40, 42`), valid FVF/vertex-decl streams,
an 8x8 VS/PS PSO matrix, and `ps_3_0` MRT/subpass shaders. Under
`--compare lowering`, an untimed precheck verifies `PassLoweringStats` and
bit-for-bit RT0 pixel parity between `Conservative` and `TBDR` before running
clean observer-OFF GPU timing (`submit_ns`, `encode_ns`, and completion
`elapsed_ns`). Because `dxmt9-bench-gpu` links Metal/Objective-C++ driver stacks,
it never fabricates `post_warmup_allocs` and reports
`allocation_scope = "unmeasured-metal-driver"` alongside `gpu_errors`.

```mermaid
flowchart LR
  subgraph ModeA["Mode A: Discovery (opt-in coverage + ASan/UBSan)"]
    EPH["Ephyra Generator\n(tests/verification/fuzz/)"] --> HARN["Instrumented C-ABI Target\n(Correctness + Cost Counters)"]
    HARN -->|"retain and mutate eligible cases"| EPH
    HARN -->|"reduce and replay"| MAN["tests/verification/fuzz/MANIFEST.toml\n(seed + SHA-256 + campaign_id,\nperf_corpus = true)"]
  end

  subgraph ModeB["Mode B: Clean Timing (release/O3, zero instrumentation)"]
    MAN -->|"immutable supported seed bytes"| BENCH["dxmt9-bench"]
    BENCH --> TIMED["Observer-OFF Timing Pass\n(P50 / P95 / P99, draws/sec, ns/draw)"]
    BENCH --> COUNT["Separate Counter Pass\n(bridge ops, binds, passes, warm allocs)"]
    TIMED --> JSON["Raw samples and qualified aggregate\n(+ seed_sha256, campaign_id, provider_lane)"]
    COUNT --> JSON
  end
```

### 8.1 Two-Pass Discipline (`R-BENCH-8.4`)

1. **Counter pass (separate)**: Executes the frozen seed once after warm-up
   with deterministic counters enabled to verify architectural invariants
   (`warm_heap_allocs == 0`, `compat_fallback_ops == 0`, exact `chunk_commits`,
   `render_passes`, `metal_binds`, and `replay_carrier_bytes`).
2. **Timed pass (observer-disabled)**: Executes warm-up (`N_warm`) followed by
   measured iterations (`N_meas`) on a clean release/O3 binary with coverage,
   sanitizers, differential oracles, and per-draw counters disabled. For
   provider-lane comparisons (`R-BENCH-8.3`), runs alternate (`A -> B -> B -> A`)
   within one quiet host session.

### 8.2 Extended Baseline JSON Provenance (`R-BENCH-8.5`)

Each graduated workload extends the `R-BENCH-5.1` aggregate result object.
The example below illustrates the schema with a hypothetical campaign.

```json
{
  "direct_wire_adversarial_clear_alias": {
    "value": 412000,
    "unit": "draws/sec",
    "p50_ms": 2.41,
    "p95_ms": 2.52,
    "p99_ms": 2.61,
    "provider_lane": "direct_wire_encode",
    "campaign_id": "ephyra-direct-wire-2026-12-05-01",
    "seed": "tests/verification/fuzz/seeds/direct_wire_clear_alias_01.bin",
    "seed_sha256": "<64-char hex>"
  }
}
```

### 8.3 Audit and Non-Substitution Boundary

- `scripts/check/check_ephyra_manifest.py` checks adapter and seed parity,
  campaign metadata, digests and bidirectional graduation links. Each
  `perf_corpus` seed needs a benchmark destination, identity and work counts.
  [Native preflight](../../scripts/check/check_bench_seeds.py) verifies loader acceptance,
  result metadata and Off-policy counters on both frozen V2 inputs.
- `benchmarks/seed_loader.cpp` (`loadSeeds`) reads the selected manifest.
  Use `--manifest tests/verification/fuzz/MANIFEST.toml --seed <id>` only for registered,
  supported workloads. Rust command arrays and PE schedules require their
  own replay boundary. Never relabel them as V2 chunks.
- Native property-driven benchmarks expose CPU/encode/bind bottlenecks rapidly
  without Wine noise, but default-on backend promotion still requires the full
  `R-VERIF-1.5`–`1.8` and `R-BACK-42.8` wild ABBA evidence ladder.

### Comparison eligibility

For `R-BENCH-8.6` and `8.7`, keep separate verdicts for semantic parity,
counter budgets, measured cost and application impact.

| Check | Acceptable evidence | Withhold a verdict when |
|---|---|---|
| Replay | Same seed digest, initial state, policy inputs, draw count, required effects and output oracle | A variant drops work, changes outputs or never reaches the selected path |
| Timing | Same build conditions except the declared change, same completion boundary and warmed state, raw samples by run and round | Warm-up leaks into samples, observers differ, or a diagnostic oracle is timed against the clean implementation |
| Application | Matched scene, resolution, quality, runtime and architecture, sync settings, backend identity, cache and thermal conditions, capture method and sample windows | The process crashes, only a partial score exists, or a second variable changes without an explicit comparison design |

For example, compare isolated and clustered query histories separately.
Measure whether fewer submissions increase the work before publication.
Then test the latency hypothesis in matched application runs. For CoP Day,
preselect the late scene window, report frame-time percentiles and sample
counts alongside whole-scene FPS, and retain per-run results. Overlapping
GPU command-buffer durations cannot be summed into frame latency.

The current `--lane both` order is serial → direct-wire → direct-wire → serial.
For `direct_encode_chunk`, the serial reference includes diagnostic hashing.
Its ratio to the observer-off sink cannot qualify a renderer speedup or the
Conservative/TBDR comparison. Use `dxmt9-test-bench-compare` for comparison
logic and the [wild runner](../../agents/rules/test_wild.rules.md) for
application evidence.

---

## Boundary-Isolated Counter Schema

Reporting contract for the boundary-isolation benchmarks. Each
pipeline boundary owns a fixed list of perf counters; A/B reports
emitted by `scripts/perf/run_dx9_present_policy_ab.py --boundary
<Bn>` surface only that boundary's keys.

A regression on the wild oracle (SFIV / 3DMark05) is then attributable:
diff per-boundary summaries, the boundary whose keys moved is the
boundary that regressed.

See:

- `docs/research/boundary-benchmarks.md` — audit + probe inventory.
- `specs/backend/requirements.md` — boundary ownership (R-BACK-2.x).
- `scripts/perf/run_dx9_present_policy_ab.py` — `BOUNDARY_COUNTER_FIELDS`
  is the source of truth for the per-boundary key lists; this doc
  mirrors that table.
- `scripts/run_suites/run_boundary_audit_suite.sh` — runs the matching
  probe(s) for every boundary in one pass.

### Boundary → counter set

| Boundary | Owner | Probe(s) | Counter keys reported |
|---|---|---|---|
| **B1** PE → CommandRecorder | PE D3D9 layer + `CommandChunkBuilder` | `dxmt9-chunk-record-micro-spec` (native), runtime probes echo it via volume sentinels | `chunk_admit`, `submit_draw_cpu_ms`, `draw_calls` |
| **B2** PE → unix bridge | `winemetal::commit_chunk`, importer | `perf-d3d9-bridge-empty` | `chunk_admit`, `chunk_reject`, `bridge_commit_latency_ns`, `bridge_commit_latency_max_ns`, `bridge_commit_latency_p50_ns`, `bridge_commit_latency_p95_ns`, `bridge_commit_latency_p99_ns` |
| **B3** unix CommandQueue | `CommandQueue` lifecycle, sub-CB chain | `perf-d3d9-encode-replay`, `perf-d3d9-chain-parametric` | `command_buffers`, `sub_command_buffers`, `chunk_subcb_count_max`, `queue_writer_wait_ms`, `queue_commit_wait_ms` |
| **B4** encode thread → MTLCB | encoder lifecycle, render-pass actions, hazards | `dxmt9-perf-{ffp-only,multi-rt,depth-heavy,skeletal,encode-replay,chain-parametric}` | `encode_chunk_calls`, `encode_chunk_cpu_ms`, `encode_chunk_cpu_max_ms`, `encode_draw_*_cpu_ms` family, `render_pass_begin/end`, `render_pass_load/store_action_*`, `render_pass_tile_preservation_bytes`, `uniform_*_calls`, `uniform_volatile_pushes` |
| **B5** Metal driver → GPU | command-buffer GPU wall time, GPU faults | end-to-end runs (any probe; metric is GPU-side) | `gpu_command_buffer_time_ms`, `gpu_command_buffer_time_max_ms`, `gpu_command_buffer_time_samples`, `gpu_command_buffer_time_p50_ms`, `gpu_command_buffer_time_p95_ms`, `gpu_command_buffer_time_p99_ms`, `gpu_command_buffer_errors` |
| **B6** GPU → Presenter | `Presenter`, drawable acquire, frame-token | `perf-d3d9-present-loop`, `run_dx9_present_policy_ab` modes | `present_encoded`, `present_skipped`, `present_acquire_wait_ms` (+ `_max`), `present_async_acquire_*`, `present_boundary_wait_ms` (+ `_max`), `present_token_wait_ms` (+ `_max`), `present_preacquire_*`, `command_buffers`, `completion_present_wait_ms`, `queue_writer_wait_ms`, `queue_commit_wait_ms` |

### Reporting rules

1. **Single source of truth** — `BOUNDARY_COUNTER_FIELDS` in the runner.
   This doc mirrors that constant; if the constant moves, this doc
   moves too.
2. **`--boundary <Bn>` restricts the summary** — `summary.json["summary"][i]["counters"]`
   contains only the boundary's keys. The full counter dump still
   lives in each per-run `result.json` for forensic dig-in.
3. **`payload["boundary"]`** is set to the chosen boundary string (e.g.
   `"B3"`) when `--boundary` is passed; absent / `null` otherwise.
4. **A/B regression attribution** — when a wild-app fps regresses,
   re-run the boundary suite (`scripts/run_suites/run_boundary_audit_suite.sh`).
   The boundary whose summary diff is non-trivial is the regression
   site; others are noise.
5. **Probe coverage is asymmetric by design** — B1 has no runtime
   probe (covered by the native micro-bench `dxmt9-chunk-record-micro-spec`);
   B5 has no dedicated probe (any probe that runs commits CBs surfaces
   the GPU wall-time counters); B3 + B4 share probes because encoder
   work always crosses the queue tracker.

### Anti-patterns

- **Don't add a key to multiple boundaries.** A counter belongs to one
  owner; cross-boundary leakage breaks attribution. If a counter
  observably belongs to two stages (e.g. `command_buffers` shows up
  under both B3 and B6 in the schema above), document the rationale
  inline in `BOUNDARY_COUNTER_FIELDS`.
- **Don't gate a probe on counters from another boundary.** L3
  expected-range gates in `experiments/CATALOGUE.toml` should match the
  probe's owning boundary only.
- **Don't drop wild-app benchmarks.** The boundary suite complements
  SFIV / SDK samples; it does not replace them. End-to-end fps
  remains the user-visible regression sentinel.

### Workflow

When a perf counter is added or renamed:

1. Pick a single boundary owner.
2. Add the key to the matching list in
   `BOUNDARY_COUNTER_FIELDS` (`scripts/perf/run_dx9_present_policy_ab.py`).
3. Update the table above to mirror.
4. If the counter is gauge-style (sentinel / regression-only),
   consider an `expected_counters` entry in
   `experiments/CATALOGUE.toml` for the matching probe.

### Related

- `docs/research/boundary-benchmarks.md` — design rationale.
- `docs/research/g-axis-tuning.md` — G-axis cost model that motivated
  the chain-parametric probe.
- `docs/sfiv-benchmark-measurement.md` — wild-app oracle for
  cross-checking regression attributions.
