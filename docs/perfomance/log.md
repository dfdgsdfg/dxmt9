---
domain: root
workload: dxmt9 performance
title: "DXMT9 Performance Documentation Log"
type: root-log
status: current
updated: 2026-12-12
source: docs/perfomance/index.md; docs/perfomance/overview.md
related: docs/perfomance/overview.md
---

# DXMT9 Performance Documentation Log

Shared root-level maintenance log for [overview](overview.md).

## 2026-12-12 - Unified Metal 4 DirectWireEncode performance docs reset

- Removed all obsolete legacy-architecture investigation domains (`present-pacing`,
  `state-churn-encode`, `mini-replay-bisection`, `snapshot-cache`,
  `hidden-backend-storage`, `backend-shape-classifiers`,
  `primitive-reorder-diagnostics`, `index-reuse-measurement`,
  `tvb-mechanism-proof`, `vsout-layout`, `index-cache-locality`,
  `const-upload`, `attachment-pixelformat`, `render-pass-store`) and pre-Metal-4
  workload overviews tied to retired `DXMT9_OFFLOAD_COMMIT_REPLAY`, FrameGraph,
  `ChunkSlot`, `EncodeSession`, Render Tape, and Metal 3 paths.
- Relocated the three active PE conformance evidence records referenced by
  `tests/conformance/d3d9/MANIFEST.toml` into `tests/conformance/d3d9/evidence/`.
- Retained [baselines](baselines/index.md) and [shader-codegen](shader-codegen/index.md)
  and reset [overview.md](overview.md) to the current Metal 4 DirectWireEncode +
  persistent Shared-Ring architecture.
