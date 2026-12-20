---
type: "Spec Gap"
title: "Benchmarks Gap"
description: "Implementation and evidence gaps for benchmark coverage."
tags: [specs, gap, benchmarks]
---

# Benchmarks Gap

Domain-owned benchmark gap tracker. Rollup: [root gap index](../gap.md). Production `dxmt9-bench` covers DirectWire V2 validation/encode/state CPU scenarios with frozen seeds (`benchmarks/seeds/`) and ABBA JSONL collection, but Metal GPU workloads, ±2% repeatability, live bridge observations, and committed baselines remain open.

## Active Benchmark Gaps

| Area | Status | Missing work / evidence | Requirements |
|---|---|---|---|
| `dxmt9-bench` repeatability & GPU timing | partial | Formal ±2% multi-session repeatability qualification across [dxmt9-bench](../../benchmarks/dxmt9_bench.cpp) and [dxmt9-bench-gpu](../../benchmarks/dxmt9_bench_gpu.mm) remains open. | `R-BENCH-1.1`–`1.3`, `5.1`–`5.3` |
| Draw-call & PSO cold/warm workloads | partial | `dxmt9-bench` now includes `--scenario draw_1000` (1,000-draw V2 chunk replay) and `--scenario pso_memo_hit_miss` (`DirectPsoMemo` 1,024-lookup 75/25 hit/miss throughput, zero post-warmup allocations); GPU unique-shader & PSO cold/warm compile benchmarks remain open. | `R-BENCH-2.1`, `2.2` |
| Live bridge & container allocation budgets | partial | Collect live PE/unix mixed resource/surface/wait bridge-op counts and Metal bind/carrier allocation budgets beyond frozen seeds. | `R-BENCH-2.3`–`2.5`, `5.3`, `8.4` |
| Committed deterministic baselines & regression gate | partial | Native CPU deterministic baseline JSON committed for `draw_1000`, `pso_memo_hit_miss`, and `direct_encode_chunk` (`benchmarks/baselines/native_cpu.json`); Metal GPU baseline JSON (`dxmt9-bench-gpu`) and automated CI regression gate remain open. | `R-BENCH-2.6`, `3.1`–`3.3`, `4.1`–`4.3` |
| Same-input `Conservative` vs `TBDR` ABBA timing | partial | Native CPU (`dxmt9-bench --compare lowering`) and Metal 4 GPU (`dxmt9-bench-gpu --compare lowering`) ABBA exist; supervised wild application ABBA remains open. | `R-BENCH-8.3` |
| PE constant-setter & draw-parent breadth | partial | Extend PE32/PE64 economy qualification to app-local, programmable shaders, UP draws, exclusive PE CPU, and whole-workload promotion. | `R-BENCH-6.1`–`6.4`, `7.1`–`7.7` |
| Discovery to benchmark qualification | partial | The [two reduced V2 inputs](../../scripts/check/check_bench_seeds.py) have native loader and precheck coverage. Matched policy timing, repeatability and supervised application ABBA remain open. | `R-BENCH-8.1`, `8.2`, `8.4`–`8.7` |
