---
type: "Spec Requirements"
title: "Metal 4 Runtime Requirements"
description: "Normative contracts for the sole Metal 4 runtime: command allocators, argument tables, split residency sets, untracked explicit barriers, and compiler/archive concurrency (R-BACK-47.x)."
tags: [specs, backend, metal4, requirements]
---

# Metal 4 Runtime Requirements (`R-BACK-47.x`)

`dxmt9` targets **Metal 4 on Apple Silicon (macOS 26+)** as its sole GPU
runtime (`R-BACK-45.1`). Legacy Metal 2/3 runtime fallbacks, discrete
Intel/AMD storage modes, `MTLArgumentEncoder` paths, and Metal 3 counter sample
buffers are retired and forbidden.

Compatibility scope: Apple Silicon `MTLGPUFamilyMetal4`, explicit
untracked hazard synchronization, zero-stall allocator/residency management,
and deterministic bounded formal verification (`R-VERIF-1.5`–`1.8`).

---

## 1. Sole Runtime Baseline & Command Submission

- **R-BACK-47.1 (Metal 4 sole GPU runtime)**
  Device initialization must require `MTLGPUFamilyMetal4`
  (`dxmt9::metal4::metal4SupportedOnDevice`) and execute exclusively over
  `MTL4CommandQueue`, `MTL4CommandBuffer`, `MTL4RenderCommandEncoder`,
  `MTL4ComputeCommandEncoder`, `MTL4ArgumentTable`, `MTL4Compiler`,
  `MTL4Archive`, and `MTLResidencySet`. No Metal 2/3 runtime fallback or
  Intel/AMD discrete storage branch may exist.

- **R-BACK-47.2 (`MTL4CommandAllocator` ring lifecycle)**
  `MTL4CommandAllocator` instances (`Metal4AllocatorRingPolicy` and
  `Metal4Context` in `src/dxmt9/metal/dxmt9_metal4_backend.hpp`) must obey:
  1. **Single active recording (`SingleRecordingPerAllocator`):** At most one
     command buffer may record into an allocator slot at any time.
  2. **No reset while in flight (`NoResetWhileInFlight`):** An `InFlight(seq)`
     allocator slot must never call `reset` or be re-acquired until GPU
     completion passes `completedSeq >= lastSubmittedSeq`.
  3. **Bounded growth & clean abort:** When all existing slots are in flight,
     the ring may grow up to `maxSlots` before waiting on `completedSeq`.
     Aborting a recording (`abortCommandBuffer`) must return the allocator
     without advancing `submittedSeq` or corrupting in-flight slots.

- **R-BACK-47.3 (`MTL4ArgumentTable` direct binding contract)**
  Render and compute stage resources must bind exclusively through
  `MTL4ArgumentTable` (`Metal4Context::createArgumentTable`) using direct
  buffer `gpuAddress` (including zero-copy UMA ring slices and constant banks),
  texture `gpuResourceID`, and sampler states. Legacy `MTLArgumentEncoder`
  encoding is forbidden. Opening any new `MTL4RenderCommandEncoder` must reset
  encoder-bound dirty bits so required tables and offsets are re-bound cleanly
  (`R-BACK-45.9`).

---

## 2. Residency & Explicit Untracked Synchronization

- **R-BACK-47.4 (Queue-wide split `MTLResidencySet` contract)**
  `ResidencySetTracker` (`src/dxmt9/resources/dxmt9_residency_set.hpp`) must
  manage resource residency at the `MTL4CommandQueue` level via split static
  (long-lived heaps, standalone buffers/textures/surfaces) and transient
  (per-frame slabs, upload rings, temporary staging/readback allocations)
  `MTLResidencySet` instances, plus swapchain `CAMetalLayer` residency
  (`Metal4Context::ensureLayerResidencyAttached`):
  1. Dirty residency sets must be committed (`commitIfDirty`) before encoding
     commands that reference newly added allocations.
  2. Allocations removed while any command buffer is recording or in flight
     must remain resident and retained until `completedSeq` passes the
     retirement watermark (`submittedSeq + activeRecordings`).
  3. Per-draw `useResource:` / `useHeap:` calls on render encoders are
     forbidden on the hot path.

- **R-BACK-47.5 (Global `MTLResourceHazardTrackingModeUntracked` and explicit Metal 4 barriers)**
  Every heap, buffer, texture, and transient slab must allocate with
  `MTLResourceHazardTrackingModeUntracked` (`HeapUntrackedAndMirrorDedup.tla`).
  Cross-pass, render-to-blit, blit-to-render, and dynamic sampled-texture
  hazards on the single `MTL4CommandQueue` must be ordered exclusively by
  `CbHazardTracker` (`src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp`) using
  explicit Metal 4 stage barriers (`barrierAfterQueueStages:` /
  `barrierAfterEncoderStages:`) and multi-reader `MTLFence` synchronization:
  1. The 3x3 `(consumerStage x producerStage)` epoch matrix must never conflate
     distinct producer stages and must not reset across mid-chunk CB commits.
  2. Multi-reader overlap on the same resource must retain reader fences until
     every active reader completes before any subsequent WAR/WAW overwrite.

---

## 3. Compiler, Archive Serialization, Completion & Counters

- **R-BACK-47.6 (`MTL4Compiler`, `MTL4PipelineDataSetSerializer`, and rolling `.delta.0..3` `MTL4Archive`)**
  Pipeline compilation and persistent binary caching
  (`src/dxmt9/pipeline/dxmt9_metal_async_compile.mm`) must obey:
  1. Asynchronous compilation must run through `MTL4Compiler` worker tasks
     backed by the active base `MTL4Archive` plus rolling companion delta
     archives (`.delta.0`–`.delta.3`).
  2. Concurrent `MTL4Compiler` jobs and
     `MTL4PipelineDataSetSerializer::serializeAsArchiveAndFlushToURL:` calls
     must synchronize through a readers-writer gate (`SerializerGate`): parallel
     compiler invocations hold shared read locks while milestone/shutdown
     archive serialization holds an exclusive write lock, preventing concurrent
     archive-table mutation faults.
  3. Archive files must persist via atomic rename (`LOCK_EX` + temp-file
     rename) so abrupt termination never corrupts on-disk archives, and loaded
     delta archive handles must be explicitly released on base-archive teardown.

- **R-BACK-47.7 (Non-blocking submission feedback and ordered `completedSeqId`)**
  `Metal4Context::commitCommandBuffer` must drive monotonic completion tracking
  via `MTL4CommitFeedback` (`finishCommitFeedback`, `queryCompletedSeq`,
  `waitForGpuSeq`) without synchronous `waitUntilCompleted` stalls on hot-path
  draws or uploads. Under mid-chunk sub-CB chaining (`R-BACK-2.29`–`2.30`),
  only the final CB of a chunk advances the logical chunk `completedSeqId` and
  attaches present metadata.

- **R-BACK-47.8 (`MTL4CounterHeap` GPU timestamps)**
  When GPU performance tracing is enabled, hardware timestamps must be sampled
  through `MTL4CounterHeap` (`MTL4CounterHeapTypeTimestamp`) and resolved after
  GPU completion. Legacy Metal 3 `MTLCounterSampleBuffer` paths are retired.

- **R-BACK-47.9 (Metal 4 verification and concurrency stress gates)**
  Every Metal 4 lifecycle and synchronization contract above must be backed by
  bounded TLA+ models with negative counterexample controls
  (`Metal4CommandAllocatorAndSync.tla`, `Metal4PassFenceAndVisibility.tla`,
  `TbdrBarrierLiveness.tla`, `MultiReaderFenceAndPresentSync.tla`,
  `DualMaskConstUploadAndHazardRetirement.tla`, `HeapUntrackedAndMirrorDedup.tla`,
  `Metal4ArchiveAndCrossFrameElision.tla`,
  `LayeredArchiveMultiGenAndSubBankConsts.tla`) and `MTL_DEBUG_LAYER=1` native
  property and compiler/serializer concurrency stress suites
  (`tests/native/metal/wave6_metal4_backend_prop_gpu_spec.mm`).
