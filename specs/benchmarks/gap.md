---
type: "Spec Gap"
title: "Benchmarks Gap"
description: "Implementation and evidence gaps for benchmark coverage."
tags: [specs, gap, benchmarks]
---

# Benchmarks Gap

Domain-owned implementation and evidence gap tracker. Use the [root gap index](../gap.md) for cross-domain rollup.

## Benchmarks Layer

Bench-2 adds independently compiled production direct encoder/state/storage,
an observer-off native CPU sink, frozen synthetic V2 seeds and same-process
ABBA JSONL collection with median/IQR/percentile reporting. Serial oracle timing
is explicitly diagnostic/unqualified: its full-state hashing is not production
`SerialFinalSlotThread` and its ratio is not a renderer speedup.
R-BENCH-1.x through R-BENCH-5.x remain partial: production Metal workloads,
repeatability qualification, live bridge observations and committed baselines
are not established. Wild-run architecture attribution now provides
useful current evidence for R-ARCH-2.6-R-ARCH-2.7 and R-ARCH-6.* — counters,
Time Profiler thread ownership, PE module/PC sampling, and Metal interval
sampling — but it does not satisfy the reproducible native benchmark contract.

| Area | Status | Spec |
|---|---|---|
| `dxmt9-bench` harness | ⚠️ Clean-release/O3 production V2 validation, state apply and direct encoder CPU scenarios with frozen-seed ABBA JSONL; no Metal GPU timing or ±2% repeatability qualification. | R-BENCH-1.1–1.3, R-BENCH-5.1–5.3 |
| Actual PE draw-parent economy | ⚠️ H302 adds opt-in phase-local completion windows (1–64), preserving schemas 1–3 at default 1. Native boundary enumeration and 26 parser/CLI cases pass; 30 actual PE processes pass 810 cells with exact group/tail conservation and unchanged product images. Window 32 reduces the median cell-level draw-mean repeat spread to 0.653%/0.561% (PE32/PE64), but maxima remain 8.755%/6.970%; universal small-delta economics remain unqualified. GetData internal wait/CPU attribution, programmable shaders, UP, app-local and exclusive PE CPU remain open. No production CPU/FPS promotion. See `docs/perfomance/present-pacing/present-pacing-pe-completion-window.302.md`. | R-BENCH-7.1–7.7 |
| Draw call throughput workload | ⚠️ Frozen 96-draw CPU workloads replace Bench-1 synthetic validation/decode-only loops; real provider/Metal submission, 1,000-draw matrix, PSO hit/miss and unique-shader workloads remain open. | R-BENCH-2.2 |
| Bridge operation budget counters | ⚠️ Frozen record/draw counts and separate direct fake pass/sub-CB outcomes are available; they are not live PE/unix observations. Mixed resource/surface/wait traffic and live provider bridge budgets remain open. | R-BENCH-2.3–2.5, R-BENCH-5.3 |
| Architecture bottleneck/concurrency counter baselines | ⚠️ | The 2026-08-25 GT2 current-cap run and H236 join no-gputrace counters, clean Time Profiler producer/replay/encode ownership, a 250 Hz PE module/PC sample, and a Metal GPU interval sidecar. This is architecture evidence, not a committed deterministic `dxmt9-bench` workload, schema, threshold, or reference-stack baseline required by R-ARCH-2.6-R-ARCH-2.7, R-ARCH-6.*, R-BENCH-2.6. |
| PSO compile cold/warm workload | ❌ | R-BENCH-2.1 |
| Reference stack baselines (WineD3D, D9VK+MoltenVK) | ⚠️ Wild 3DMark05/06 and SFIV baselines are recorded in `docs/perfomance/baselines/`; committed deterministic `dxmt9-bench` JSON baselines remain missing. | R-BENCH-3.1-R-BENCH-3.3 |
| `bench_compare.sh` regression script | ⚠️ POSIX-shell/locked-stdlib-Python 5% direction-aware gate and deterministic Meson script tests landed; stored dxmt9/reference baselines and deliberate-update evidence remain open. Benchmark executable is not registered with `meson test`. | R-BENCH-4.1–4.3 |
| Actual PE constant-setter economy | ⚠️ Implemented and builtin PE32/PE64 qualified: H280's eight matched-image processes pass 528 cells, with explicit process CPU scope, source/getter checks, strict native parser, environment and image receipts. App-local execution and whole-workload CPU/FPS promotion remain open. This is separate from native `dxmt9-bench` and does not close its gaps. See `docs/perfomance/present-pacing/present-pacing-pe-constant-economy.280.md`. | R-BENCH-6.1–6.4 |
| Frozen-seed isolation and provenance | ⚠️ Five frozen, hash-verified synthetic V2 seeds under `benchmarks/seeds/` cover steady, six-bank A/B/A constants, full/partial clears, alias RAW and UP/TriangleFan. They are target-shaped synthetic workloads, not discovered Ephyra campaign graduations; frozen `tests/ephyra/MANIFEST.toml` registration remains open. | R-BENCH-8.1–8.2 |
| Same-input provider differential timing | ⚠️ `--lane direct-wire` runs production `encodeWireChunk` against observer-off CPU sink; `both` schedules ABBA with diagnostic SerialReferenceOracle over identical bytes. Untimed FakeMetalBackendOps/oracle precheck qualifies symbolic equivalence. Production SerialFinalSlotThread comparison, T12/T18 host qualification and supervised wild/GPU evidence remain open; diagnostic oracle ratio is not promotion evidence. | R-BENCH-8.3 |
| Counter/timing isolation | ⚠️ Separate fake precheck reports direct passes/fusion/hazards/sub-CBs; post-warm-up C++ allocation-verification pass asserts zero direct allocations. Direct timing has no state hashes/diagnostic vectors, and JSONL output occurs after each timed round. Serial oracle timing remains instrumented and explicitly unqualified. Live bridge/Metal bind/carrier budgets remain open. | R-BENCH-8.4 |
| Adversarial baseline provenance | ⚠️ JSONL includes source, seed ID/path/digest, synthetic campaign/class and lane; comparator validates ABBA coverage and reports median/IQR. Local arm64 release/O3 smoke median ns/record (diagnostic serial / direct): steady 62457.689/18.900, constants 8652.551/9.101, clears 20060.049/14.706, alias 60811.856/45.533, UP 59946.091/26.203; direct warm allocations all zero. Raw ignored output is `benchmarks/results/bench2.jsonl`; recipe and limitations are in `benchmarks/README.md`. No committed qualified baseline or ±2% repeatability claim; native results never substitute for supervised wild ABBA promotion. | R-BENCH-8.5 |

---
