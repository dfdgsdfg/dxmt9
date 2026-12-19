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
| Zero-copy UMA, dynamic rename & lock-free lifetime | partial | Expand wild multi-title coverage, retire unused non-UMA staging helpers, and maintain TLA+ binding on ring/arena changes (see [memory-lifetime/gap](memory-lifetime/gap.md)). | `R-BACK-48.1`–`48.9` |
| Formal proof binding | ongoing | Maintain TLA+ model/code binding across the 402-config suite on ring/TBDR/fence changes (see [verification/gap](../verification/gap.md)). | `R-VERIF-1.5`–`1.6`, `R-BACK-45.14` |
| Surface operations | partial | Maintain deterministic copy/fill/scale/readback and multisample oracle coverage ([surface-ops/requirements](surface-ops/requirements.md)). | `R-BACK-9.1`–`9.6` |
| Synchronization | partial | Arbitrary multithreading, driver/allocator effects, and tail-latency qualification remain separate beyond bounded [lock-scope](lock-scope/spec.md). | `R-BACK-SYNC-1`–`5` |
| Tile FFP | partial, correctness blocked | Partial-rectangle, alpha rejection, and untouched-pixel GPU oracles remain unproved; not a replacement architecture. | `R-BACK-13.7`–`13.8` |
| Sampler overrides (`d3d9.samplerAnisotropy`, `d3d9.samplerLodBias`) | partial | `clearShaderArchiveCache()` is implemented (`R-BACK-3.25`); add `d3d9.samplerAnisotropy` (`POINT`/`PCF`/`Fetch4` guards) and `d3d9.samplerLodBias` / `clampNegativeLodBias`. | `R-BACK-3.23`–`3.25` |
| MetalFX Spatial & wild HUD/limiter qualification | partial | Frame limiter, `d3d9.presentInterval`, `d3d9.maxFrameLatency`, and `HudOverlay` are implemented; implement `dxmt9.metalFxSpatial*` inside `Presenter` (`R-BACK-6.15`) and qualify `MTL_HUD_ENABLED=1` + limiter in wild runs. | `R-BACK-6.13`–`6.16` |
| Formal F5: Texture Promotion Lattice, Present ADT & Heap Reclaim | planned | Prove monotone texture usage-promotion lattice, total Present acquire/pacing ADT, and heap tier/waterline safety in Lean 4 + in-flight migration/heap-reclaim TLA+ models. | `F-BACK-3.1`–`3.4` |
| Formal F8a: Dual-Path PSO Key & Archive Non-Interference | planned | Prove `makeShaderVariantKey` ↔ `makeDirectShaderVariantKey` non-interference and diagnostic-variant/backend archive isolation in Lean 4. | `F-BACK-4.1`–`4.2` |
