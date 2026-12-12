---
type: "Spec Gap"
title: "Direct Wire-to-Metal Encode Gaps"
description: "Implementation and verification evidence gaps for Metal 4 DirectWireEncode over Shared-Ring (R-BACK-45.x)."
tags: [specs, backend, direct-wire-encode, shared-ring, gap]
---

# Direct Wire-to-Metal Encode — Gaps

Domain-owned tracker for [`requirements.md`](requirements.md) (`R-BACK-45.1`–`R-BACK-45.18`)
and [`spec.md`](spec.md). Root backend rollup: [`../gap.md`](../gap.md).

Metal 4 DirectWireEncode over the persistent Shared-Ring architecture is the
sole execution architecture.

## Closed Formal & Implementation Milestones

| Area | Status | Current evidence | Requirements |
|---|---|---|---|
| Formal TLA+ lifecycle, dirty-state & hazard refinement | ✅ implemented (bounded) | `DirectWireEncodeLifecycle.tla`, `DirectWireStateRefinement.tla`, `DirectBindingShadowRefinement.tla`, `ChunkPassDagRefinement.tla`, `CrossChunkRenderGraph.tla`, `TbdrBarrierLiveness.tla`, `Metal4PassFenceAndVisibility.tla`, and all expected negative controls pass under `scripts/check/verify_tla.sh` (`dxmt9-verify-tla`). | `R-BACK-45.5`–`45.12`, `R-VERIF-1.5` |
| Formal TLA+ shared-ring transport & wake protocol | ✅ implemented (bounded) | `SharedCommandRing.tla`, `SharedCommandRingDoorbell.tla`, `SharedUploadRing.tla`, `ZeroCopyUmaRingAndRename.tla`, `DenseResourceIdAndSpscQueue.tla`, `SharedRingPresentPacingAndLazyArena.tla`, and all negative controls pass under `scripts/check/verify_tla.sh`. | `R-BACK-45.15`–`45.18`, `R-VERIF-2.26` |
| Persistent Shared-Ring transport & zero-copy UMA rings | ✅ implemented | `SharedCommandRing`, `SharedUploadRing`, `SharedQueryTable`, zero-copy UMA upload/dynamic rings, dense device-local resource IDs, and Metal 4 `MTL4CommandQueue` / `MTL4ArgumentTable` / `MTLResidencySet` are active and covered by native property tests. | `R-BACK-45.1`–`45.7`, `R-BACK-45.15`–`45.18` |

## Remaining Qualification Gates

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Deterministic GPU oracle | partial | `dxmt9-direct-wire-metal-oracle-spec` (both default MSL and Direct AIR `DXMT9_SHADER_AIR_BACKEND=1`), `dxmt9-wave6-metal4-backend-prop-spec`, and `dxmt9-stage123-v2-fundamental-opt-prop-spec` pass under `MTL_DEBUG_LAYER=1`. | Expand parity coverage for rare MSAA/surface-op corner cases as gaps arise. | `R-VERIF-1.7` |
| Wild correctness & multi-title benchmark gate | partial | Supervised S.T.A.L.K.E.R. CoP Day cold/warm runs with visual screenshot verification pass on Metal 4 DirectWireEncode. | Re-qualify full 3DMark05/06 and SFIV wild benchmark matrix on the unified Metal 4 DirectWireEncode baseline. | `R-BACK-45.14`, `R-BENCH-2.3`–`2.5`, `R-VERIF-1.8` |
