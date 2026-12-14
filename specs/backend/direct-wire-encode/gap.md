---
type: "Spec Gap"
title: "Direct Wire-to-Metal Encode Gaps"
description: "Implementation and verification evidence gaps for Metal 4 DirectWireEncode over Shared-Ring (R-BACK-45.x)."
tags: [specs, backend, direct-wire-encode, shared-ring, gap]
---

# Direct Wire-to-Metal Encode — Gaps

Domain-owned tracker for [`requirements.md`](requirements.md) (`R-BACK-45.1`–`45.18`) and [`spec.md`](spec.md). Rollup: [`../gap.md`](../gap.md). TLA+ lifecycle/shared-ring verification and persistent Shared-Ring transport are implemented.

## Active Qualification Gaps

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Deterministic GPU oracle | partial | `dxmt9-direct-wire-metal-oracle-spec` (MSL & Direct AIR), `dxmt9-wave6-metal4-backend-prop-spec`, and `dxmt9-stage123-v2-fundamental-opt-prop-spec` pass under `MTL_DEBUG_LAYER=1`. | Expand parity coverage for rare MSAA/surface-op corner cases as gaps arise. | `R-VERIF-1.7` |
| Wild correctness & multi-title benchmark gate | partial | Supervised S.T.A.L.K.E.R. CoP Day cold/warm runs with visual screenshot verification pass on Metal 4 DirectWireEncode. | Re-qualify full 3DMark05/06 and SFIV wild benchmark matrix on the unified Metal 4 DirectWireEncode baseline. | `R-BACK-45.14`, `R-BENCH-2.3`–`2.5`, `R-VERIF-1.8` |
