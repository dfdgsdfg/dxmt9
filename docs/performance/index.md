---
domain: root
workload: dxmt9 performance
title: "DXMT9 Performance Documentation Index"
type: root-index
status: current
updated: 2026-12-12
source: docs/performance/overview.md; docs/performance/baselines/index.md; docs/performance/shader-codegen/index.md
related: docs/performance/log.md
---

# DXMT9 Performance Documentation Index

This is the entry point for the `docs/performance/` tree on the unified
Metal 4 DirectWireEncode + persistent Shared-Ring architecture.

## Root Documents

- [DXMT9 performance model](overview.md) - current CPU/GPU/sync architecture
  and measurement discipline for Metal 4 DirectWireEncode.
- [Shared performance documentation log](log.md) - root-level maintenance
  history.

## Domain Landings

- [baselines](baselines/index.md) - cross-translator reference baselines
  (WineD3D, D9VK/MoltenVK, dxmt9).
- [shader-codegen](shader-codegen/index.md) - Apple GPU (AGX) shader codegen
  and register/stack-spill analyses.
