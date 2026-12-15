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
| `dxmt9-bench` repeatability & GPU timing | partial | Add Metal GPU timing and ±2% repeatability qualification on production DirectWire workloads. | `R-BENCH-1.1`–`1.3`, `5.1`–`5.3` |
| Draw-call & PSO cold/warm workloads | partial | Add real Metal submission 1,000-draw matrix, PSO hit/miss, unique-shader, and PSO cold/warm compile workloads. | `R-BENCH-2.1`, `2.2` |
| Live bridge & container allocation budgets | partial | Collect live PE/unix mixed resource/surface/wait bridge-op counts and Metal bind/carrier allocation budgets beyond frozen seeds. | `R-BENCH-2.3`–`2.5`, `5.3`, `8.4` |
| Committed deterministic baselines & regression gate | partial | Commit `dxmt9-bench` JSON baselines (plus reference-stack determinism beyond wild 3DMark/SFIV notes) and wire `bench_compare.sh` regression checks. | `R-BENCH-2.6`, `3.1`–`3.3`, `4.1`–`4.3` |
| Same-input `Conservative` vs `TBDR` ABBA timing | partial | Add matched `Conservative` vs `TBDR` GPU/wild ABBA timing beyond native correctness (`dxmt9-pass-lowering-differential-oracle-spec`). | `R-BENCH-8.3` |
| PE constant-setter & draw-parent breadth | partial | Extend PE32/PE64 economy qualification to app-local, programmable shaders, UP draws, exclusive PE CPU, and whole-workload promotion. | `R-BENCH-6.1`–`6.4`, `7.1`–`7.7` |
| Discovery to benchmark qualification | partial | The default corpus contains synthetic V2 inputs. No graduated campaign entry yet demonstrates matching digest, workload registration, separate counter and timing passes and supervised application ABBA. Registry checks alone cannot qualify a comparison. | `R-BENCH-8.1`, `8.2`, `8.4`–`8.7` |
