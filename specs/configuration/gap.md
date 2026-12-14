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
| `dxmt9.conf` parser, `DXMT9_CONFIG_FILE`, `DXMT9_CONFIG`, `[exe]` sections, per-app profiles & POD cold bridge | implemented (unit-verified; Wine wild integration open) | `src/util/config/runtime_config.{hpp,cpp}`, `D9CRuntimeConfig` / `dxmt9c_set_runtime_config` in `include/dxmt9/device_c.h` & `src/d3d9/pe/d3d9_pe_exports.cpp`, and `tests/native/core/runtime_config_spec.cpp` | Exercise `dxmt9.conf` + `DXMT9_CONFIG` end-to-end under Wine wild runs | `R-CFG-1.1`–`1.6` |
| Diagnostic log & cache discoverability | implemented (unit-verified) | `DXMT9_LOG_LEVEL`, `DXMT9_LOG_PATH` (explicit file and directory `<exe>_dxmt9.log` via `resolveLogFileTarget` in `src/util/log/log.cpp`), and `DXMT9_CACHE_DIR`; covered by `dxmt9-runtime-config-spec` | None | `R-CFG-2.1` |
