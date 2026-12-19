# Native CPU benchmarks (Bench-2)

```sh
meson setup --reconfigure build || meson setup build
meson compile -C build dxmt9-bench
./build/benchmarks/dxmt9-bench --help
mkdir -p benchmarks/results
./build/benchmarks/dxmt9-bench --lane both --warmup 100 --iters 100 --rounds 4 \
  --output benchmarks/results/bench2.jsonl
bash scripts/bench_compare.sh --samples benchmarks/results/bench2.jsonl
# Or collect and summarize one same-process live ABBA run:
bash scripts/bench_compare.sh --live ./build/benchmarks/dxmt9-bench --iters 100
meson test -C build dxmt9-test-bench-compare
```

The on-demand release/O3/NDEBUG target independently compiles production V2
validation, `DirectEncodeState`, `DirectMetalEncoder` core and slab storage.
The shared fake-backend and serial reference oracle header
`direct_wire_reference.hpp` lives in `benchmarks/` and is exported downward to
`tests/` via `dxmt9_benchmarks_inc` (never via reverse `../tests/` includes).
It links no Wine, Metal runtime or instrumented test library. Sanitizer,
coverage, PGO and explicit instrumentation configurations omit this target.
Do not inject instrumentation through wrappers or external flags.

## Lanes, timing and qualification

| Scenario | Execution |
|---|---|
| `v2_validate` | Production `validateCommandChunk` over immutable frozen bytes, reused scratch. Lane labels do not change this implementation. |
| `direct_state_apply` | Production `applySparseSections` and `applyConstantRecord`, with persistent state. Lane labels do not change this implementation. |
| `direct_encode_chunk` (default), `direct-wire` | Production encoder against benchmark-local observer-off `BenchNullBackendOps`: no hashing, diagnostic vectors, allocation or per-draw counters. |
| `direct_encode_chunk`, `serial` | **Diagnostic/unqualified** `SerialReferenceOracle`, including its full-state semantic hashing. This is NOT `SerialFinalSlotThread`. |

`--lane both` (also `--provider both`) selects serial→direct→direct→serial
rounds inside one process; `--rounds` must be a positive multiple of four.
Warm-up defaults to 100 per lane, with one additional priming iteration;
`--iters` defaults to 100 samples per round. All samples are retained. Mach
absolute ticks are converted by the host timebase. Sample arrays are allocated
before timing, and JSONL is emitted only after each complete round.
`iterations=1` means exactly one complete frozen chunk per JSONL sample.

**The enormous serial/direct ratios measure oracle instrumentation overhead,
not a renderer speedup.** Frozen `FakeMetalBackendOps` and `SerialReferenceOracle`
are used together only for an untimed per-seed semantic precheck. Serial timing
is deliberately labeled `diagnostic-unqualified-oracle`; only the direct lane
uses an observer-off sink. Full production serial/direct ABBA qualification
remains gated on T12/T18 host/wild evidence. No production interfaces changed.

A separate post-warm-up allocation pass counts ordinary/array/aligned C++ new;
direct allocations fail the run unless zero. Allocation counting is disabled
in latency loops. This does not intercept arbitrary external C `malloc` calls;
these linked production CPU paths use C++ storage. Pass/clear/hazard/sub-CB
counts come from the **separate direct fake precheck**, not the serial oracle
or timed loops; every row marks that counter scope. They describe one chunk,
not multiplied totals or live PE/unix bridge observations. Production encoder
result fields have their existing fixed overhead; no new observers were added.

## Frozen corpus and audit

Default registry: `benchmarks/seeds/MANIFEST.toml`. `--manifest PATH` selects a
normalized registry; `--seed ID|PATH` selects one registered entry. Selection
never bypasses hashing. Missing/empty/oversized files, duplicate identities,
incomplete provenance, SHA-256 mismatches, invalid V2 layouts and record/draw
count mismatches fail before timing. Counts in this small TOML subset are
quoted decimal strings; it is not a general TOML parser.

The separate [discovery registry](../tests/verification/fuzz/MANIFEST.toml) supplies
two reduced four-draw workloads. `raw_splits` reopens the pass three times.
`extra_commits` uses three partial clears and a distinct texture. The search
observed four commits under PerRenderPass and one under Off. The native
benchmark precheck uses Off. Verify the frozen bytes, sample provenance and
precheck counters after building `dxmt9-bench` with
`bash scripts/run_python.sh scripts/check/check_bench_seeds.py`. The single sample
per workload only exercises the loader and result format.

The default registry has five MIT-owned **synthetic** V2 seeds.
Each begins with an attachment APPLY_STATE and has 96 draws:

| Seed | Records | Shape |
|---|---:|---|
| `steady` | 97 | Repeated triangle-list draws, identical state. |
| `constant_aba` | 673 | All six constant families before each draw, repeating A/B/A. |
| `clear_mix` | 289 | Two clears before each draw; alternating full/full and full/partial, exercising fusion and immediate clear. |
| `alias_raw` | 97 | RT surface ID 2 aliases texture ID 3; every draw samples that owner. |
| `up_fan` | 97 | TriangleFan UP draw bursts with 36 inline vertex bytes per draw. |

Wire integers are little-endian, ABI V2: 48-byte chunk header, 32-byte record
headers, 16-byte handles, 56-byte draw prefixes, sorted 16-byte section
descriptors, 4-byte-aligned record payloads. Handle slices are canonical,
record-local and contiguous. Synthetic resolved IDs equal object IDs; adjacent
IDs share `id/2` owner. Manifest SHA-256, source, campaign, class and path are
included in every result. These immutable bytes are a CPU stress corpus, not
real game traces, GPU pixel or shader correctness evidence.

## Comparator and observed smoke baseline

`--samples` and `--live` report median and nearest-rank IQR (Q75−Q25),
P50/P95/P99 ns/record and serial/direct median ratio. They reject incomplete
ABBA rounds, unequal/missing lanes, duplicate samples, mismatched provenance,
nonfinite timing and direct warm allocations. Existing two-JSON regression
mode remains available with its direction-aware 5% gate and strict units,
provenance and counter checks. JSONL is not the legacy baseline JSON schema.

Local Apple arm64 release/O3 smoke: 100 warm-up, four ABBA rounds × 100 samples,
unfiltered median ns/record (serial oracle / observer-off direct):

| Seed | Serial diagnostic | Direct CPU | Direct warm new allocations |
|---|---:|---:|---:|
| steady | 62457.689 | 18.900 | 0 |
| constant_aba | 8652.551 | 9.101 | 0 |
| clear_mix | 20060.049 | 14.706 | 0 |
| alias_raw | 60811.856 | 45.533 | 0 |
| up_fan | 59946.091 | 26.203 | 0 |

Raw local output: `benchmarks/results/bench2.jsonl` (ignored, not a committed
qualified baseline). Scheduling variance and timer quantization are visible;
±2% repeatability is not established. GPU/PSO/upload/readback, WineD3D/D9VK
references, actual bridge counters and supervised Wine wild ABBA promotion
remain excluded. No FPS or production optimization claim follows from this
native CPU benchmark or its diagnostic oracle ratio.

## Property-fuzz CPU benchmark suite (`benchmarks/seeds/pbt/`)

To reduce Mach timer quantization and cover broader DirectWire CPU hot paths
without Wine or GPU overhead, `scripts/perf/generate_pbt_bench_corpus.py`
searches bounded domain motifs (seed `20261218`, 64 cases/workload, tiled to
512 draws/chunk) and commits 14 canonical V2 seeds under `benchmarks/seeds/pbt/`,
combining 8 synthetic primitive workloads with 6 app-profile workloads derived
from reviewed profiles in `tests/verification/generators/profiles/`:

| Seed | Draws | Primary stress target |
|---|---:|---|
| `steady_512` | 512 | Repeated triangle-list draws, baseline steady state |
| `const_churn_512` | 512 | All 6 constant banks (`SET_{VS,PS}_CONST_{F,I,B}`), span widening & A/B/A churn |
| `state_thrash_512` | 512 | High sparse section fan-out (RS, textures, streams, shaders, vertex input, IB, viewport, scissor, TSS, samplers) |
| `raw_alias_512` | 512 | RT0/texture alias RAW hazard splits (`511` splits) |
| `pass_elision_tbdr` | 512 | Multi-pass full color+DS overwrite clears (`85` discarded color/depth/stencil stores under `tbdr`, `0` under `conservative`) |
| `clear_mix_512` | 512 | Alternating full fused clears and partial scissored immediate clears |
| `up_mixed_512` | 512 | Mixed `DrawPrimitive`, `DrawIndexedPrimitive`, `DrawPrimitiveUP` (list + fan), `DrawIndexedPrimitiveUP` |
| `stream_indexed_512` | 512 | Indexed stream/IB churn interleaved with `tryRepeatIndexed`-eligible runs |
| `cop_deferred_subpass` | 512 | CoP MRT deferred G-Buffer (`4, 6`) -> Lighting (`30`) -> ToneMap (`2`) subpass-fusion chains with explicit unbinds |
| `cop_uma_deferred_subpass` | 512 | CoP MRT deferred chains with flat PS `SEC_UMA_CONST_BANK` bindings at 1280×720 (reproduces `PreflightUmaConstIslands` subpass-fusion blocker) |
| `cop_tbdr_depth_store_churn` | 512 | High-pass-count (32 passes) 1280×720 MRT + dual D24S8 depth-stencil (`8, 28`) store/overwrite churn for TBDR DRAM bandwidth hunting |
| `cop_r2_pass_query` | 512 | CoP offscreen/back pass switching, dual depth-stencil (`8, 28`), and `D3DQUERYTYPE_OCCLUSION` (`40, 42`) begin/end bracketing |
| `sfiv_up_pso_churn` | 512 | SFIV-derived UP/Stream/StreamOffset mix across 64 distinct VS×PS PSO combinations (`8` VS × `8` PS) + VS/PS float constants |
| `d3dmark_profile_mix` | 512 | Combined 3DMark05 (`Indexed*`) and 3DMark06 (`SwitchRT`/`SwitchDS`/`ColorDepth`) multi-RT/DS draw & pass-transition mix |

`dxmt9-bench` additionally supports `--batch N` (multiple chunk executions per
timed sample), `--policy off|per-pass|per-n`, `--policy-cap N`,
`--pass-lowering tbdr|conservative`, and single-process observer-off policy ABBA
via `--compare lowering|commit-policy`.

```sh
# Regenerate and verify the PBT corpus against production dxmt9-bench:
bash scripts/run_python.sh scripts/perf/generate_pbt_bench_corpus.py \
  --out benchmarks/seeds/pbt --verify-bench build/benchmarks/dxmt9-bench

# Collect a batched baseline + bench_compare.sh-compatible aggregate JSON:
bash scripts/run_python.sh scripts/perf/run_pbt_bench.py --mode baseline \
  --bin build/benchmarks/dxmt9-bench --batch 8 --warmup 30 --iters 25 --rounds 4 \
  --json-out benchmarks/results/pbt_base.json --raw-out benchmarks/results/pbt_base.jsonl
bash scripts/bench_compare.sh benchmarks/results/pbt_base.json benchmarks/results/pbt_base.json

# Compare two dxmt9-bench binaries via interleaved ABBA rounds (fails on >5% or counter regression):
bash scripts/run_python.sh scripts/perf/run_pbt_bench.py --mode abba \
  --baseline-bin /path/to/base/dxmt9-bench --candidate-bin ./build/benchmarks/dxmt9-bench

# Single-process observer-off policy ABBA (TBDR vs Conservative, or Off vs PerRenderPass):
bash scripts/run_python.sh scripts/perf/run_pbt_bench.py --mode policy-abba \
  --bin build/benchmarks/dxmt9-bench --compare lowering --batch 8 --warmup 30 --iters 25 --rounds 4
```

## Native Metal 4 GPU V2 replay (`dxmt9-bench-gpu`)

`benchmarks/dxmt9_bench_gpu.mm` compiles an uninstrumented `-O3 -DNDEBUG`
Objective-C++ runner (`meson compile -C build dxmt9-bench-gpu`) that maps
synthetic V2 object IDs onto live `D9CDevice` / Metal 4 resources (preserving 4
RT-to-texture owner-alias pairs, dual D24S8 depth-stencil attachments,
occlusion queries `40, 42`, finite FVF/VDecl geometry, 64 VS×PS PSO variants,
and `ps_3_0` MRT/subpass shaders), checks `PassLoweringStats` (including
`subpass_blocked_uma_const_islands`) and bit-for-bit
RT0 pixel parity outside timing, and measures `submit_ns`, `encode_ns`, pure
Metal 4 GPU execution `gpu_ns` (`MTL4CommitFeedback` `GPUEndTime - GPUStartTime`), and
end-to-end GPU completion `elapsed_ns`. Metal driver heap allocations are
outside C++ `operator new` hooks, so GPU rows report
`allocation_scope = "unmeasured-metal-driver"` and `gpu_errors == 0`.

```sh
# 1) Verify all 14 PBT seeds on Metal 4 with MTL_DEBUG_LAYER=1 + RT0 pixel parity:
bash scripts/run_python.sh scripts/perf/generate_pbt_bench_corpus.py \
  --out benchmarks/seeds/pbt \
  --verify-bench build/benchmarks/dxmt9-bench \
  --verify-gpu-bench build/benchmarks/dxmt9-bench-gpu

# 2) Clean observer-OFF Metal 4 GPU baseline & Conservative vs TBDR GPU ABBA:
bash scripts/run_python.sh scripts/perf/run_pbt_bench.py --backend gpu --mode baseline \
  --bin build/benchmarks/dxmt9-bench-gpu --batch 1 --warmup 5 --iters 15 --rounds 4 \
  --json-out benchmarks/results/pbt_gpu_base.json --raw-out benchmarks/results/pbt_gpu_base.jsonl
bash scripts/bench_compare.sh benchmarks/results/pbt_gpu_base.json benchmarks/results/pbt_gpu_base.json
bash scripts/run_python.sh scripts/perf/run_pbt_bench.py --backend gpu --mode policy-abba \
  --bin build/benchmarks/dxmt9-bench-gpu --compare lowering --batch 1 --warmup 5 --iters 15 --rounds 4
```

## Boundary with formal-bound verification

Top-level `benchmarks/` holds only uninstrumented `-O3 -DNDEBUG` native
microbenchmarks (`dxmt9-bench`, `dxmt9-bench-gpu`), `seed_loader.*`, the
downward-exported `direct_wire_reference.hpp`, and frozen `seeds/`. Seed
discovery and validation live under `tests/verification/`:

- `tests/verification/hunt/` discovers high-cost valid workloads and records
  minimized seeds in `tests/verification/fuzz/seeds/` + `MANIFEST.toml`.
- `scripts/check/check_bench_seeds.py` checks promoted V2 discovery seeds
  against `dxmt9-bench`.
- `benchmarks/seeds/pbt/` stores reproducible 512-draw workloads built from
  `tests/verification/generators/profiles/` via
  `scripts/perf/generate_pbt_bench_corpus.py`.
- Common `.mise.toml` entry points: `bench:build`, `bench:check-seeds`,
  `bench:cpu`, and `bench:gpu`.
