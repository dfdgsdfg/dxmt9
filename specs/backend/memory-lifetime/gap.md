---
type: "Spec Gap"
title: "Shared UMA Rings, Dynamic Rename, and Lock-Free Lifetime Gaps"
description: "Implementation and qualification gaps for shared UMA rings, dynamic rename, dense device-local IDs, and lock-free hot-path lifetime (R-BACK-48.x)."
tags: [specs, backend, uma, rename, lock-free, lifetime, gap]
---

# Shared UMA Rings, Dynamic Rename & Lock-Free Lifetime Gaps (`R-BACK-48.x`)

Companions: [requirements.md](requirements.md), [spec.md](spec.md), [Backend gaps](../gap.md). `SharedUploadRing`, `SharedConstRing`, direct-mapped UMA `D3DPOOL_MANAGED` buffers, dynamic rename, `NOOVERWRITE`, `DenseDeviceSlotTable`, lock-free `HandleArena`, and TLA+ models are implemented.

## Active Gaps

| Area | Status | Missing work / ongoing obligations | Requirements |
|---|---|---|---|
| Wild UMA / staging retirement | partial | Expand wild multi-title coverage (3DMark05/06, SFIV) and retire remaining non-UMA fallback staging helpers where unused. | `R-BACK-48.1`–`48.3`, `48.6` |
| Dynamic ring & `NOOVERWRITE` model binding | ongoing | Maintain TLA+ model/code binding on future dynamic ring extensions (`NoOverwriteByteRange.tla`, `DirectDynamicSlabRingAndConstBuckets.tla`, `CommandStreamRefinement.tla`). | `R-BACK-48.4`–`48.6` |
| Lock-free arena & deferred release model binding | ongoing | Maintain TLA+ model/code binding on future queue, arena, or heap-retirement extensions. | `R-BACK-48.7`–`48.8` |
