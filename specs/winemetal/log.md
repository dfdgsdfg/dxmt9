---
type: "Spec Log"
title: "Winemetal Log"
description: "Accepted architectural decisions for Wine/Metal WSI bridge contracts."
tags: [specs, log, winemetal]
---

# Winemetal Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-08-25] decision | Enforce fail-closed extescape-first and exact-qualified legacy WSI acquisition, retiring R-WMB-7.1–7.4

- Context: Generic `dlsym` aggregate-table and raw Cocoa-view fallback probing silently masked incompatible Wine builds and violated safe teardown guarantees across reset/destroy races.
- Decision: Retire `R-WMB-7.1`–`7.4`, select WSI acquisition strictly as `extescape-v1` first and exact-manifest `legacy-macdrv-symbols:<runtime-id>` second, enforce quiescence gates before release, and fail closed otherwise so unsupported runtimes compose cleanly as loader-pass/WSI-fail.
- Consequences: Prevents unstable private-symbol crashes on upstream Wine builds at the cost of declining windowed rendering until an explicitly supported WSI ABI exists.
- References: [requirements](requirements.md)

## [2026-12-10] decision | Target upstream Wine cross-process surface Unix-call interface (R-WMB-20) and demote ExtEscape to compatibility probe

- Context: Upstream DXMT PR #166 (`2026-11-26`) and Wine MR !11058 (`2026-11-30`) closed unmerged because newer `winemac.drv` swaps/flushes require `macdrv_client_surface_present()` visibility coordination and cross-process child-window support via a planned GL/Vulkan/Metal Unix-call interface.
- Decision: Add provisional `R-WMB-20` (`wine-surface-unixcall-v1`) alongside optional unpatched WineHQ owned-layer targeting (`R-WMB-19`), and demote `ExtEscape` (`R-WMB-11`–`13`) to a retired-proposal compatibility probe.
- Consequences: Aligns future upstream Wine WSI support with Wine's cross-process surface direction; upstream Wine remains loader-pass/WSI-fail in [gap](gap.md) until upstream publishes the Unix-call ABI.
- Supersedes: `2026-08-25 decision | Enforce fail-closed extescape-first and exact-qualified legacy WSI acquisition, retiring R-WMB-7.1–7.4`
- References: [spec](spec.md)
