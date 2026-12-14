---
domain: root
workload: dxmt9 performance
title: "DXMT9 Performance Documentation Log"
type: root-log
status: current
updated: 2026-12-12
source: docs/performance/index.md; docs/performance/overview.md
related: docs/performance/overview.md
---

# DXMT9 Performance Documentation Log

Shared root-level maintenance log for [overview](overview.md).

## 2026-12-12 - Unified Metal 4 DirectWireEncode performance docs baseline

- Reset [overview.md](overview.md) to the unified Metal 4 DirectWireEncode +
  persistent Shared-Ring architecture (`MTL4CommandQueue`, `MTL4ArgumentTable`,
  zero-copy UMA rings, Direct AIR / MSL shader compilation).
- Active PE conformance evidence records live under `tests/conformance/d3d9/evidence/`.
- Reference baselines live in [baselines](baselines/index.md) and AGX shader
  codegen analyses live in [shader-codegen](shader-codegen/index.md).
