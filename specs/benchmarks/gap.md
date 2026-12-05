---
type: "Spec Gap"
title: "Benchmarks Gap"
description: "Implementation and evidence gaps for benchmark coverage."
tags: [specs, gap, benchmarks]
---

# Benchmarks Gap

Domain-owned implementation and evidence gap tracker. Use the [root gap index](../gap.md) for cross-domain rollup.

## Benchmarks Layer

Bench-1 adds an on-demand clean-release/O3 native `dxmt9-bench` CPU
validation/decode foundation and a deterministic JSON regression comparator.
R-BENCH-1.x through R-BENCH-5.x remain partial: production Metal workloads,
repeatability qualification, live bridge observations and committed baselines
are not established. Wild-run architecture attribution now provides
useful current evidence for R-ARCH-2.6-R-ARCH-2.7 and R-ARCH-6.* — counters,
Time Profiler thread ownership, PE module/PC sampling, and Metal interval
sampling — but it does not satisfy the reproducible native benchmark contract.

| Area | Status | Spec |
|---|---|---|
| `dxmt9-bench` harness | ⚠️ Clean-release/O3 standalone production V2 validation/decode target, mach timer, warm-up, unfiltered statistics and JSON landed; no live backend/GPU timing or ±2% repeatability qualification. | R-BENCH-1.1–1.3, R-BENCH-5.1–5.3 |
| Actual PE draw-parent economy | ⚠️ H302 adds opt-in phase-local completion windows (1–64), preserving schemas 1–3 at default 1. Native boundary enumeration and 26 parser/CLI cases pass; 30 actual PE processes pass 810 cells with exact group/tail conservation and unchanged product images. Window 32 reduces the median cell-level draw-mean repeat spread to 0.653%/0.561% (PE32/PE64), but maxima remain 8.755%/6.970%; universal small-delta economics remain unqualified. GetData internal wait/CPU attribution, programmable shaders, UP, app-local and exclusive PE CPU remain open. No production CPU/FPS promotion. See `docs/perfomance/present-pacing/present-pacing-pe-completion-window.302.md`. | R-BENCH-7.1–7.7 |
| Draw call throughput workload | ⚠️ Synthetic 1,000-draw identical/state-change wire validation/decode workloads landed; actual provider submission, PSO hit/miss and unique-shader workloads remain open. | R-BENCH-2.2 |
| Bridge operation budget counters | ⚠️ Native admission-budget JSON records exact logical operations and one synthetic commit in a separate pass; these are explicitly not live PE/unix observations. Mixed resource/surface/wait traffic and live provider counters remain open. | R-BENCH-2.3–2.5, R-BENCH-5.3 |
| Architecture bottleneck/concurrency counter baselines | ⚠️ | The 2026-08-25 GT2 current-cap run and H236 join no-gputrace counters, clean Time Profiler producer/replay/encode ownership, a 250 Hz PE module/PC sample, and a Metal GPU interval sidecar. This is architecture evidence, not a committed deterministic `dxmt9-bench` workload, schema, threshold, or reference-stack baseline required by R-ARCH-2.6-R-ARCH-2.7, R-ARCH-6.*, R-BENCH-2.6. |
| PSO compile cold/warm workload | ❌ | R-BENCH-2.1 |
| Reference stack baselines (WineD3D, D9VK+MoltenVK) | ⚠️ Wild 3DMark05/06 and SFIV baselines are recorded in `docs/perfomance/baselines/`; committed deterministic `dxmt9-bench` JSON baselines remain missing. | R-BENCH-3.1-R-BENCH-3.3 |
| `bench_compare.sh` regression script | ⚠️ POSIX-shell/locked-stdlib-Python 5% direction-aware gate and deterministic Meson script tests landed; stored dxmt9/reference baselines and deliberate-update evidence remain open. Benchmark executable is not registered with `meson test`. | R-BENCH-4.1–4.3 |
| Actual PE constant-setter economy | ⚠️ Implemented and builtin PE32/PE64 qualified: H280's eight matched-image processes pass 528 cells, with explicit process CPU scope, source/getter checks, strict native parser, environment and image receipts. App-local execution and whole-workload CPU/FPS promotion remain open. This is separate from native `dxmt9-bench` and does not close its gaps. See `docs/perfomance/present-pacing/present-pacing-pe-constant-economy.280.md`. | R-BENCH-6.1–6.4 |
| Frozen-seed isolation and provenance | ⚠️ Normalized manifest loader selects only perf-corpus seeds, preloads bytes and verifies CommonCrypto SHA-256 before timing; independent release target links no Ephyra/oracle library. Frozen manifest currently has no perf seeds; graduated adversarial workload evidence remains open. | R-BENCH-8.1–8.2 |
| Same-input provider differential timing | ⚠️ Stable provider CLI/JSON seam landed; unsupported `direct-wire`/`both` fail rather than fabricate provider timing. Live DirectMetalEncoder vs SerialFinalSlotThread execution and alternating ABBA scheduling remain open. | R-BENCH-8.3 |
| Counter/timing isolation | ⚠️ CPU admission-budget pass after warm-up is separate from observer-disabled, preallocated validation/decode timing. Live architectural bind/pass/allocation/carrier counters remain open. | R-BENCH-8.4 |
| Adversarial baseline provenance | ⚠️ Seed/campaign/digest/class/lane JSON and regression-gate foundation landed; no frozen perf seed or committed qualified baseline exists. Native evidence never substitutes for supervised wild ABBA promotion. | R-BENCH-8.5 |

---
