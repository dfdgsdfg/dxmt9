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
| UMA-only storage modes, `SharedUploadRing` zero-copy upload, Zero-Copy UMA `D3DPOOL_MANAGED` buffers & GPU zero-init | implemented | `D9CSharedUploadRingHeader` + `prepareSharedUploadRingChunkBatchForIngress` (reusable thread-local ingress scratch vectors) active; `Pool::acquireDirectManagedUmaLock` maps 100% of `D3DPOOL_MANAGED` buffers (including `< 4 KiB` buffers) directly onto 16 KiB page-aligned `MTLStorageModeShared` `MTLBuffer.contents` (lazy `core::Buffer::storage_`, transient WoW64 low-4GB `mach_vm_remap`, idle in-place write or busy prefix/suffix-preserving rotation, zero-copy unlock — CoP `d3d9_buffer_lock_shadow=1` for SYSTEMMEM only); `Initializer::initializeTextureZero` uses lock-free arena lookup + deferred GPU `MTLLoadActionClear`; TLA+ (`ZeroCopyUmaRingAndRename`, `UmaTextureUploadAndDynamicStream`, `UmaSliceOverrideAndRingFlush`, `EncodeInitResidencyAndCompletionPool`, `ZeroCopyManagedUmaAndLockSplit`) passes | Expand wild multi-title coverage (3DMark05/06, SFIV) and retire remaining non-UMA fallback staging helpers where unused | `R-BACK-48.1`–`48.3`, `R-BACK-48.6` |
| Sub-allocation dynamic rename & `NOOVERWRITE` | implemented | `Pool::enableDirectDynamicBufferRing` expanded to `256 B..4 MiB` (`64 MiB` VA budget); `Pool::uploadBufferDataRange` (`NOOVERWRITE`) updates in-place via `updateMetadata` without bumping `structureEpoch_` (preserving encode `HandleEncodeCache`); `NoOverwriteByteRange.tla`, `DirectDynamicSlabRingAndConstBuckets.tla`, and `ZeroCopyManagedUmaAndLockSplit.tla` pass | Maintain model/code binding on future dynamic ring extensions | `R-BACK-48.4`–`48.6` |
| Dense device-local IDs & lock-free hot-path lookup / lifetime | implemented | `DenseDeviceSlotTable` (`findLockFree`) active for shaders, vertex decls, and queries; `HandleArena::find()` / `findCached()` use pointer-stable paged lock-free generation-tagged slots (256 slots/page, zero `shared_mutex` on hot lookups); `DirectEncodeQueue` consumer dequeue/mark/lookahead run 100% lock-free on a 128B cache-line-isolated SPSC ring (`producerMutex_` serializes cold/hot producers only, worker direct-handoff bypasses ring push+pop on idle shared-ring polls); `HeapManager::mutex_` + `CommandQueue::completionMutex_` decouple GPU completion and `DeviceImpl` create/destroy from `CommandQueue::mutex_`; TLA+ (`DenseResourceIdAndSpscQueue`, `LockFreeHandleCache`, `ResourceLifetime`, `ZeroCopyManagedUmaAndLockSplit`, `SpscQueuePagedArenaAndCommitOptsPool`) passes | Maintain model/code binding on future queue/arena extensions | `R-BACK-48.7`–`48.8` |
