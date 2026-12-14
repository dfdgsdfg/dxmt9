---
type: "Spec Gap"
title: "Metal 4 Runtime Gaps"
description: "Implementation and qualification gaps for the Metal 4 runtime contract (R-BACK-47.x)."
tags: [specs, backend, metal4, gap]
---

# Metal 4 Runtime Gaps (`R-BACK-47.x`)

Companions: [requirements.md](requirements.md), [spec.md](spec.md),
[Backend gaps](../gap.md).

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Sole Metal 4 runtime (`MTL4CommandQueue`, `MTL4ArgumentTable`, `MTL4CommandAllocator`, `MTL4Compiler`, `MTL4Archive`, `MTL4CounterHeap`) | implemented | Active sole runtime across `src/dxmt9/metal/dxmt9_metal4_backend.mm` (per-slot cached `MTL4CommitFeedbackHandler` blocks), `src/dxmt9/metal/dxmt9_direct_metal_encoder.mm` (`MTL4CounterHeap` timestamp queries + render-pass `Vertex`/`Fragment` stage-boundary tracing via `GpuStageBegin`/`GpuStageEnd` + `MTL4CommitFeedback` GPU tracing), and `src/dxmt9/pipeline/dxmt9_metal_async_compile.mm`; `MTL_DEBUG_LAYER=1` native suite (259/259) and CoP pass with zero GPU errors | Expand wild multi-title Metal 4 qualification across 3DMark05/06 and SFIV | `R-BACK-47.1`–`47.3`, `R-BACK-47.7`–`47.8` |
| Split `MTLResidencySet`, global `Untracked` barriers, POD CB/Present/latch pools, GPU zero-init, decoupled `HeapManager`/completion & flat/L0 encode caches | implemented | `ResidencySetTracker` (128B cache-line-isolated `staticSet_.mutex` / `transientSet_.mutex`, flat open-addressed `FlatEntryTable` + thread-local `toRelease` scratch, 8-entry inline `ScopedResidencyPin`), `HeapManager::mutex_` with atomic `liveMembers` retention + dedicated `CommandQueue::completionMutex_` (decoupling GPU completion & `DeviceImpl` create/destroy from `CommandQueue::mutex_`), POD `CommitCompletionCallback` + 64-slot `CbCompletionPayloadPool` + per-slot cached `feedbackHandlerBlocks_` + 64-slot `PrefixFailLatch` pool + POD `Presenter::UploadBytesCallback` (cached PSOs, atomic `hasPendingMirror_`), reusable thread-local `MTLLogicalToPhysicalColorAttachmentMap` + member `inspectScratchState_`, GPU `MTLLoadActionClear` `initializeTextureZero` with `Fragment <-> Blit` barriers, `FlatOpenHashCache`/`SoaFlatL0Cache`/`FlatOpenHashSet` (`localPsoCache_`, `localSamplerCache_`, `localDepthStencilCache_`, `shaderUsageCache_`, `prefetched*`), `CbHazardTracker`, `AtomicAspectMask`, lock-free `completedSeqLockFree()`, and global `MTLResourceHazardTrackingModeUntracked` are active and verified by `EncodeInitResidencyAndCompletionPool.tla` + `ZeroCopyManagedUmaAndLockSplit.tla` + `SpscQueuePagedArenaAndCommitOptsPool.tla` (291/291 TLA+ configs) and `wave6_metal4_backend_prop_spec` Suites 9–11 / `stage123_v2_fundamental_opt_prop_spec` | Maintain lock hierarchy and zero-alloc invariants on future encoder changes | `R-BACK-47.4`, `R-BACK-47.5` |
| `SerializerGate` compiler/archive concurrency & rolling `.delta.0..3` | implemented | `SerializerGate` RW lock and `releaseMetal4ArchiveDeltas` active in `dxmt9_metal_async_compile.mm`; verified by `wave6_metal4_backend_prop_gpu_spec.mm` Suite 8 concurrency stress and CoP Cold/Warm milestone saves | Keep stress coverage on future archive-format changes | `R-BACK-47.6`, `R-BACK-47.9` |
