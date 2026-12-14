---
type: "Spec Log"
title: "Deployment Log"
description: "Accepted architectural decisions for Wine PE and winemetal deployment."
tags: [specs, log, deploy]
---

# Deployment Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-08-25] decision | Decouple unixlib loader capability from Metal WSI capability and require qualified winemetal_dxmt9 names

- Context: Unqualified `winemetal.*` module names risked colliding with upstream DXMT installations, and treating unixlib loadability as full windowed WSI support misclassified stock upstream Wine.
- Decision: Standardize exclusively on suffix-qualified `winemetal_dxmt9.dll`/`.so`, decouple unixlib loader capabilities (`builtin-pair-v1`, `by-name-v1`) from Metal surface acquisition protocols behind a cold loader adapter, and define package manifest schema 2 with coexistence checksum gates.
- Consequences: Prevents silent overwrite of upstream DXMT binaries and makes loader-pass/WSI-fail runtimes explicitly diagnosable; installers must verify provenance before removing legacy unqualified artifacts.
- References: [requirements](requirements.md), [winemetal log](../winemetal/log.md)

## [2026-12-10] decision | Define ARM64EC PE and native aarch64-unix deployment lane contracts

- Context: Migrating future Wine execution to ARM64EC + FEX requires separate PE (`aarch64-windows` / `pe/arm64ec/`) and native unix (`aarch64-unix`) staging rules that share identical wire/bridge ABI hashes with x64/x86.
- Decision: Add ARM64EC PE and `aarch64-unix` deployment contracts (`R-DEPLOY-2.8`, `2.12`, `5.1`) and build-lane matrices ahead of toolchain enablement.
- Consequences: Aligns packaging directory structure early; `cross/arm64ec-windows.ini` and FEX runtime qualification remain open in [gap](gap.md).
- References: [spec](spec.md), [architecture log](../architecture/log.md)
