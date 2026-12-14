---
type: "Spec Log"
title: "Tracing Spec Log"
description: "Accepted architectural decisions for engine-integrated Perfetto and external tracing."
tags: [specs, tracing, log]
---

# Tracing Spec Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-10-17] decision | Adopt private opt-in Perfetto SDK with SDK-free bounded hot-path records and separate external-probe admission

- Context: Ad-hoc JSON timeline conversion could not capture bounded hot-path PE/unix/Metal causality without lock contention or distorting observer-off builds, while external Linux `perf`/macOS probe tools have incompatible safety models.
- Decision: Adopt an opt-in private unix Perfetto SDK (`R-HARN-TRACE-9.x`) fed by SDK-free bounded POD records and deferred original-time serialization, paired with separate capability-gated external probe admission (`R-HARN-TRACE-11.x`) that never injects target patches or treats macOS/Linux collectors as interchangeable.
- Consequences: Preserves near-zero off-path overhead on hot CPU/encode loops and fail-closed Trace Processor normalization; requires separate live Wine/Metal observer-cost qualification.
- References: [requirements](requirements.md), [external-probes/spec](external-probes/spec.md)

## [2026-12-12] decision | Promote tracing to a top-level spec domain matching runtime ownership

- Context: Tracing spans `src/dxmt9/tracing/`, `src/dxmt9/observations/`, and `src/d3d9/pe/d3d9_pe_trace.cpp`, making its old nesting under `specs/experiments/harness/tracing/` misaligned with domain ownership.
- Decision: Move the tracing spec subtree to top-level `specs/tracing/` and elevate it to its own rollup row in root [specs/gap.md](../gap.md).
- Consequences: Aligns spec ownership directly with runtime subsystem boundaries without altering `R-HARN-TRACE-*` requirement IDs.
- References: [spec](spec.md), [root log](../log.md)
