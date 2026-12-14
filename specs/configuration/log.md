---
type: "Spec Log"
title: "Runtime Configuration Spec Log"
description: "Accepted architectural decisions for runtime configuration ownership and cold transport."
tags: [specs, configuration, log]
---

# Runtime Configuration Spec Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-12-13] decision | Centralize runtime configuration precedence and POD cold-bridge ownership in specs/configuration/

- Context: `dxmt9.conf` parsing, `DXMT9_CONFIG`, per-app profiles, and logging/cache path knobs cut across PE initialization, unix provider caps, and present policy with duplicated env reads.
- Decision: Create `specs/configuration/` (`R-CFG-1.x`–`2.x`) to own the five-tier precedence resolver, built-in `[exe]` profiles, log/cache discovery, and the one-way POD cold bridge (`D9CRuntimeConfig` / `dxmt9c_set_runtime_config`), while leaving feature-specific semantics in their owning domain specs (`backend`, `d3d9`, `deploy`).
- Consequences: Keeps env/config parsing consistent across PE and unix binaries with a single cold ABI transfer; requires future cross-boundary knobs to extend `D9CRuntimeConfig` in lockstep.
- References: [requirements](requirements.md), [spec](spec.md)
