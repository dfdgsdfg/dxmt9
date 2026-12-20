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

## [2026-12-21] decision | Steam-optional multi-signal app detection and opt-in legacy compatibility profiles

- Context: Legacy D3D9 titles (WoW, GTA IV, CS:GO, Left 4 Dead, Halo 2, etc.) ship in both Steam and non-Steam/renamed/private-server layouts, and several rely on D3D9 contract violations or driver-specific quirks that must stay OFF by default for general titles.
- Decision: Expand `R-CFG-1.4` / `R-CFG-1.7` with a pure `ProcessIdentity` multi-signal detector (`dxmt9.appProfile` > optional Steam AppID > exe basename > `-game <mod>` cmdline > O(1) directory markers > parent directory fallback), add `[profile:<id>]` INI section support, and expose all 5 compatibility workarounds as opt-in `d3d9.*` keys / `DXMT9_*` env vars verified under Lean 4 (`F-CFG-1.3`).
- Consequences: Non-Steam and renamed executables receive appropriate profiles automatically while users retain explicit `dxmt9.appProfile = none|<id>` and per-key override control. General titles incur zero runtime overhead because every workaround defaults to OFF (`False` / `0`).
- References: [requirements](requirements.md) (`R-CFG-1.4`, `R-CFG-1.7`, `F-CFG-1.3`), [spec](spec.md)
