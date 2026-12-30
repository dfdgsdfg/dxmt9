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

## [2026-12-30] decision | Layer triggered tracing over an engine AF_UNIX control socket with an external xctrace sidecar and built-in repo MCP server

- Context: Triggered capture must support live Perfetto arming, pre-trigger `xctrace --window` capture, `run_experiment.py` supervision, developer CLI control, and AI-agent MCP analysis without violating PE/unix isolation, adding network/HTTP surface inside Wine, or spawning `xctrace` inside a multithreaded ObjC/Metal process.
- Decision: Expose a minimal opt-in `AF_UNIX` NDJSON control socket (`dxmt9.trace.control.v1`) from the unix tracing module, run `xctrace` exclusively via an external sidecar (`attach-on-trigger` and `window-pretrigger` with `SIGINT` trim/save) integrated with `run_experiment.py`, and layer both the thin CLI and a local `stdio` MCP server in `scripts/tracing/` over that socket and sealed offline stores.
- Consequences: Keeps `winemetal_dxmt9.so` zero-dependency and observer-off safe, lets agents inspect sealed traces after the Wine process exits, and enforces disk/trim/qualification guards in one external supervisor; requires explicit socket framing and sidecar lifecycle testing (`F-TRACE-2`).
- References: [requirements](requirements.md), [triggers/spec](triggers/spec.md)

## [2026-12-30] decision | Exclude interactive HUD record buttons and in-process keyboard hotkeys from triggered-capture v1

- Context: Manual capture ergonomics raised two UI options: clickable HUD buttons inside Metal Performance HUD and `dxmt9.conf` keyboard hotkeys inside the engine.
- Decision: Restrict `HudOverlay` (`_CADeveloperHUDProperties`) to an optional read-only `com.dxmt9.trace` status label and omit in-process keyboard hotkeys from `dxmt9.conf` and the PE/unix runtime, directing manual triggers through the CLI, MCP server, or host-level wrappers.
- Consequences: Avoids custom Metal/ImGui overlay interference with TBDR/frame pacing, avoids `CGEventTap` Accessibility permission prompts and `winemac.so` input-loop coupling, and keeps configuration minimal; host hotkey users can bind external shortcuts to `trace_ctl.py fire`.
- References: [requirements](requirements.md), [triggers/spec](triggers/spec.md)
