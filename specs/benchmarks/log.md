---
type: "Spec Log"
title: "Benchmarks Log"
description: "Accepted architectural decisions for benchmark governance and workloads."
tags: [specs, log, benchmarks]
---

# Benchmarks Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-12-18] decision | Two-tier native V2 property-fuzz CPU and Metal 4 GPU benchmark harness

- Context: The original 96-draw single-chunk `dxmt9-bench` seeds suffered high Mach timer quantization and covered only null-sink CPU encoding, leaving `PassLoweringMode::Conservative` vs `PassLoweringMode::Tbdr` ABBA timing and multi-subsystem V2 stress coverage without a fast Wine-free Metal 4 measurement lane (`R-BENCH-8.1`, `8.3`, `8.4`).
- Decision: Keep `dxmt9-bench` purely C++/null-sink (with batched iterations, zero warm C++ heap allocation checks, and single-process CPU policy ABBA) while adding a separate uninstrumented `dxmt9-bench-gpu` Objective-C++ target that remaps canonical V2 seeds onto live `D9CDevice`/Metal 4 resources, checks `PassLoweringStats` and RT0 pixel parity outside timing, and records `allocation_scope = "unmeasured-metal-driver"` without fabricating driver heap counts. Pair both harnesses with a deterministic 512-draw 8-workload property-fuzz V2 corpus (`benchmarks/seeds/pbt/`).
- Consequences: Separates zero-allocation CPU encoder regression detection from real Apple Silicon Metal 4 command-buffer submission/GPU-completion timing and TBDR pass-lowering A/B measurements without Wine overhead; supervised wild application ABBA remains required before promoting runtime policy changes.
- References: [spec](spec.md#1-harness-structure), [requirements](requirements.md#8-property-driven-adversarial-and-differential-native-workloads)
