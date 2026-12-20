---
type: "Spec Gap"
title: "Deployment Gap"
description: "Implementation and evidence gaps for Wine PE / winemetal deployment."
tags: [specs, gap, deploy, winemetal]
---

# Deployment Gap

Domain-owned deployment gap tracker. Rollup: [root gap index](../gap.md). Qualified `winemetal_dxmt9.dll` / `.so` packaging, `packaging/` release bundle (`install.sh`, `dxmt9.conf`, `README.txt`), and native identity checks pass; runtime evidence predates the qualified rename.

## Active Deployment Gaps

| Area | Status | Missing work / evidence | Requirements |
|---|---|---|---|
| Builtin loader rerun after qualified rename | partial | Legacy Sikarugir x64/WoW64 smoke predates `winemetal_dxmt9.*`; re-qualify builtin pair loading on current qualified artifacts. | `R-DEPLOY-*` |
| Upstream Wine `by-name-v1` runtime proof | partial | Source-audited `MemoryWineLoadUnixLibByName` in Wine master (`NtQueryVirtualMemory`); x64/WoW64 app-local runtime qualification remains open. | `R-DEPLOY-*` |
| Stock current-Wine WSI & owned-layer packaging | partial | Schema v2 manifest validates `wine-surface-unixcall-v1` and `winehq-owned-layer:<runtime-id>` capabilities; runtime WSI adapter qualification remains open in [winemetal gap](../winemetal/gap.md). | `R-DEPLOY-5.4`, `5.5`, `R-WMB-19`, `20` |
| Provider-load / WSI-fail & DXMT coexistence tests | partial | Add reusable `R-DEPLOY-6.9` fail-closed composition test with explicit black-window assertion and runtime DXMT coexistence checksum/process test. | `R-DEPLOY-6.9` |
| ARM64EC / ARM64X PE & `aarch64-unix` packaging lane | partial | Cross files (`cross/arm64-macos.ini`, `cross/arm64ec-windows.ini`, `cross/aarch64-windows.ini`), `.tbd` unixlib stubs, `link_arm64x.py`, Universal Mach-O + `pe/{arm64ec,arm64x}` packaging/installer, and CI workflow landed; live ARM64 Wine runtime smoke remains open pending host environment. | `R-DEPLOY-2.8`, `2.12`, `5.1` |
