---
type: "Spec Gap"
title: "Backend Gaps"
description: "Metal 4 DirectWireEncode over Shared-Ring qualification evidence and remaining backend gaps."
tags: [specs, backend, shared-ring, gap]
---

# Backend Gaps

Metal 4 DirectWireEncode over Shared-Ring is the sole backend execution architecture (`R-BACK-45.1`–`45.18`).

| Area | Status | Missing work / evidence | Requirements |
|---|---|---|---|
| DirectWireEncode & three-ring transport | partial | Expand wild multi-title Wine qualification beyond S.T.A.L.K.E.R. CoP / SFIV (see [direct-wire-encode/gap](direct-wire-encode/gap.md)). | `R-BACK-45.1`–`45.18`, `R-VERIF-1.7`–`1.8` |
| Pass lowering (`Conservative` / `TBDR`) | partial | Direct AIR `[[color(k)]]` tile-input lowering is implemented; expand wild multi-title A/B telemetry (3DMark05/06, SFIV) and optional MSAA/depth-tile fusion (see [pass-lowering/gap](pass-lowering/gap.md)). | `R-BACK-46.1`–`46.9` |
| Metal 4 runtime (`MTL4*`) | partial | Expand wild multi-title Metal 4 qualification across 3DMark05/06 and SFIV, and maintain lock/archive stress coverage (see [metal4/gap](metal4/gap.md)). | `R-BACK-47.1`–`47.9` |
| Shared UMA rings, dynamic rename & lock-free lifetime | partial | Expand wild multi-title coverage, retire unused non-UMA staging helpers, and maintain TLA+ binding on ring/arena changes (see [memory-lifetime/gap](memory-lifetime/gap.md)). | `R-BACK-48.1`–`48.9` |
| Formal proof binding | ongoing | Maintain TLA+ model/code binding across the 466-config suite on ring/TBDR/fence changes (see [verification/gap](../verification/gap.md)). | `R-VERIF-1.5`–`1.6`, `R-BACK-45.14` |
| Surface operations | partial | Maintain deterministic copy/fill/scale/readback and multisample oracle coverage ([surface-ops/requirements](surface-ops/requirements.md)). | `R-BACK-9.1`–`9.6` |
| Synchronization | partial | Arbitrary multithreading, driver/allocator effects, and tail-latency qualification remain separate beyond bounded [lock-scope](lock-scope/spec.md). | `R-BACK-SYNC-1`–`5` |
| Tile FFP | partial, correctness blocked | Partial-rectangle, alpha rejection, and untouched-pixel GPU oracles remain unproved; not a replacement architecture. | `R-BACK-13.7`–`13.8` |
| MetalFX Spatial & wild HUD/limiter qualification | partial | Frame limiter, `d3d9.presentInterval`, `d3d9.maxFrameLatency`, `HudOverlay` (`MetalFX` status), and `dxmt9.metalFxSpatial*` (`MTL4FXSpatialScaler` + clean unscaled fallback, `R-BACK-6.15`) are implemented and Lean-verified; wild `MTL_HUD_ENABLED=1` + limiter + MetalFX visual qualification remains open. | `R-BACK-6.13`–`6.16` |
| Frame interpolation (Optical Flow + `MTL4FXFrameInterpolator`) | partial | Two-slot `PrevAnchor` ring (`R-BACK-6.19`, `F-BACK-6.5`) and half-refresh JIT pacer + dual-tick cadence (`R-BACK-6.20`, `F-BACK-6.4`) are implemented and formally verified; Presenter Optical Flow + `MTL4FXFrameInterpolator` runtime pass remains open (see [frame-interpolation/gap](frame-interpolation/gap.md)). | `R-BACK-6.19`–`6.21` |
