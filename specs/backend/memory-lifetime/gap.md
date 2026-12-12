---
type: "Spec Gap"
title: "Zero-Copy UMA, Dynamic Rename, and Lock-Free Lifetime Gaps"
description: "Implementation and qualification gaps for zero-copy UMA rings, dynamic rename, dense device-local IDs, and lock-free hot-path lifetime (R-BACK-48.x)."
tags: [specs, backend, uma, rename, lock-free, lifetime, gap]
---

# Zero-Copy UMA, Dynamic Rename & Lock-Free Lifetime Gaps (`R-BACK-48.x`)

Companions: [requirements.md](requirements.md), [spec.md](spec.md),
[Backend gaps](../gap.md).

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| UMA-only storage modes, `SharedUploadRing` zero-copy upload & GPU zero-init | implemented | `D9CSharedUploadRingHeader` + `prepareSharedUploadRingChunkBatchForIngress` active; `Initializer::initializeTextureZero` uses lock-free arena lookup + deferred GPU `MTLLoadActionClear` (zero CPU zero buffers or staging textures); CoP Cold/Warm measure 100% `uma_ring_tex_zero_copy_hits` with `sync_waits = 0`; TLA+ (`ZeroCopyUmaRingAndRename`, `UmaTextureUploadAndDynamicStream`, `UmaSliceOverrideAndRingFlush`, `EncodeInitResidencyAndCompletionPool`) passes | Expand wild multi-title coverage (3DMark05/06, SFIV) and retire remaining non-UMA fallback staging helpers where unused | `R-BACK-48.1`–`48.3`, `R-BACK-48.6` |
| Sub-allocation dynamic rename & `NOOVERWRITE` | implemented | `Pool::enableDirectDynamicBufferRing` and `NoOverwriteByteRange.tla` / `DirectDynamicSlabRingAndConstBuckets.tla` pass | Complete removal of legacy full-shadow copy path for `D3DPOOL_MANAGED` buffers where direct UMA versioning suffices | `R-BACK-48.4`–`48.6` |
| Dense device-local IDs & lock-free hot-path lookup / lifetime | partial | `DenseDeviceSlotTable` (`findLockFree`) active for shaders, vertex decls, and queries; TLA+ (`DenseResourceIdAndSpscQueue`, `LockFreeHandleCache`, `ResourceLifetime`) passes | Migrate remaining hot-path resource lookups (`HandleArena` `shared_mutex`, `DirectWireWarmPinCache` per-chunk mutexes, and `CommandQueue` lock scopes) to fully lock-free dense-table / sequence-waterline paths | `R-BACK-48.7`–`48.8` |
