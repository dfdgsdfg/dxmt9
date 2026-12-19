---
type: "Spec Gap"
title: "Runtime Configuration Gaps"
description: "Implementation and evidence gaps for dxmt9 runtime configuration and diagnostic log/cache contracts (R-CFG-1.x–2.x)."
tags: [specs, configuration, gap]
---

# Runtime Configuration Gaps (`R-CFG-*`)

Companions: [requirements.md](requirements.md), [spec.md](spec.md), [log.md](log.md). `dxmt9.conf` parsing, `DXMT9_CONFIG*`, per-app profiles, `D9CRuntimeConfig` bridge, `DXMT9_LOG_*`, and `DXMT9_CACHE_DIR` are unit-verified (`dxmt9-runtime-config-spec`).

| Area | Status | Missing work / evidence | Requirements |
|---|---|---|---|
| Wine wild integration (`dxmt9.conf` + `DXMT9_CONFIG`) | partial | Exercise config file loading, CLI/env precedence, and per-app profiles end-to-end under Wine wild runs. | `R-CFG-1.1`–`1.6` |
| Formal F7: Config Precedence Monoid & Isolation | planned | Prove five-tier option-override monoid associativity, malformed-key isolation, and `d3d9.*`/`dxmt9.*` vs `dxmt.*` namespace disjointness in Lean 4. | `F-CFG-1.1`–`1.2` |
