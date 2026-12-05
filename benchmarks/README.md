# Native benchmark foundation (Bench-1)

```sh
meson setup build
meson compile -C build dxmt9-bench
mkdir -p benchmarks/results
./build/benchmarks/dxmt9-bench --warmup 100 --iters 500 --output benchmarks/results/latest.json
scripts/bench_compare.sh benchmarks/baselines/dxmt9.json benchmarks/results/latest.json
meson test -C build dxmt9-test-bench-compare
```

The executable is **on demand**, not a Meson test. Its translation units
(including production `device_c_chunk_validate.cpp`) are compiled independently
with release/O3/NDEBUG, without linking frontend, provider, Ephyra, sanitizer,
coverage, or differential-oracle libraries. Instrumented configurations omit
this target. Do not inject instrumentation using compiler wrappers or external
flags. There is deliberately no committed timing baseline until repeated,
qualified machine-class measurements exist.

## Scope and statistics

`serial` currently names a **native CPU validation/decode executor**, not the
live `SerialFinalSlotThread` provider. Each iteration copies a prebuilt immutable
V2 chunk into preallocated staging, validates it using production validation
and reusable scratch, and decodes draw/state records. Synthetic chunks contain
1,000 triangle draws, either unchanged or alternating depth render state. This
measures wire copying/validation/state-record throughput, **not PSO cache,
Metal submission, GPU execution or public D3D9 call throughput**.

Warm-up defaults to 100, measured iterations to 500; counts are bounded to
1,000,000 and measured iterations must be nonzero. `mach_absolute_time` is
converted using `mach_timebase_info`. All samples remain in nearest-rank
P50/P95/P99 (`ceil(p*N)-1`), min/max and arithmetic mean. Draws/sec and ns/draw
use the unfiltered mean and exact draw count. Samples/storage are allocated
before timing; no diagnostic counters or allocation occur inside execution.
A separate execution after warm-up produces native admission-budget counts:
one chunk commit, its logical draw/state operations, and zero coarse bridge
operations. These are not live PE/unix observed counters. Top-level counters
and `bridge_ops_per_1000_draws` describe the identical-state synthetic frame;
per-workload counters describe each input separately. GPU-specific budgets
(binds, render passes, carrier bytes, etc.) are unavailable, not invented zeros.

`--provider serial|direct-wire|both` reserves a stable lane-selection seam.
`direct-wire` and `both` fail explicitly until live provider adapters exist;
no synthetic alias is reported as differential timing. A later implementation
must schedule identical inputs A→B→B→A within a session, retain per-lane JSON
provenance and use observer-disabled execution with a separate counter pass.

## Frozen seeds

By default the loader reads `tests/ephyra/MANIFEST.toml` and loads every
`[[seed]]` with `perf_corpus = true`. The current frozen manifest has no such
seeds. `--manifest PATH` chooses another normalized registry; `--seed PATH`
selects exactly one registered perf seed (path relative to the current working
directory). Entry `file` paths are relative to the manifest directory. Seeds
must be one valid raw canonical V2 chunk containing at least one draw, not an
Ephyra input wrapper. Invalid/rejection-only fuzz inputs fail before timing.

The loader supports the registry's single-line basic/literal strings and
booleans for seed provenance, ignoring unrelated tables/array fields. It
rejects duplicate fields and unsupported provenance syntax; this is not a
general TOML implementation. Each seed requires `file`, exact lowercase
`sha256`, `campaign_id`, and `workload_class` (or normalized `kind`). Bytes are
loaded and CommonCrypto SHA-256-verified before warm-up; explicit selection
cannot bypass registration or hashing. JSON includes seed path, digest,
campaign and class. Future graduation still requires the manifest auditor's
bidirectional source-provenance registration; this foundation does not modify
the frozen corpus or claim discovered adversarial coverage.

## Regression gate and limitations

The POSIX-shell/locked-Python comparator rejects malformed/missing metrics,
nonfinite or negative values, mismatched units/provenance and duplicate keys.
It prints candidate/baseline plus speedup; higher draws/sec and MB/s or lower
ms, ns/draw and ops are better. More than 5% worsening fails with exit 1;
exactly 5% passes. Reported percentile/mean/min/max/ns-per-draw fields and raw
counters are also gated. Intentional baseline updates remain explicit commits.
Use same-machine-class, same-input A/A qualification before interpreting A/B;
this smoke foundation does not establish ±2% repeatability. WineD3D/D9VK
references, unique shaders, GPU/PSO/upload/readback workloads, actual bridge
observations and live DirectMetalEncoder/SerialFinalSlotThread remain open.
Native results never replace supervised wild ABBA promotion evidence.
