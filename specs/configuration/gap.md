---
type: "Spec Gap"
title: "Runtime Configuration Gaps"
description: "Implementation and evidence gaps for dxmt9 runtime configuration and diagnostic log/cache contracts (R-CFG-1.x–2.x)."
tags: [specs, configuration, gap]
---

# Runtime Configuration Gaps (`R-CFG-*`)

Companions: [requirements.md](requirements.md), [spec.md](spec.md),
[log.md](log.md).

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| `dxmt9.conf` parser, `DXMT9_CONFIG_FILE`, `DXMT9_CONFIG`, `[exe]` sections, per-app profiles & POD cold bridge | not started | Individual `DXMT*`/`DXMT9_*` env vars only | Implement cold config parser, five-tier precedence, built-in per-app profile table, POD `Dxmt9RuntimeConfig` bridge handshake in `include/dxmt9/device_c.h`, and native unit tests | `R-CFG-1.1`–`1.6` |
| Diagnostic log & cache discoverability | partial | `DXMT9_LOG_LEVEL`, `DXMT9_LOG_PATH` (file mode), and `DXMT9_CACHE_DIR` exist | Support directory-mode `DXMT9_LOG_PATH` emitting `<exe_basename>_dxmt9.log` and add unit coverage | `R-CFG-2.1` |
