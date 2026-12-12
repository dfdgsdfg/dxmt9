---
type: "Spec"
title: "Metal 4 Runtime Specification"
description: "Architecture, ownership, allocator/residency lifecycles, explicit untracked barriers, and compiler/serializer concurrency for the sole Metal 4 backend (R-BACK-47.x)."
tags: [specs, backend, metal4, spec]
---

# Metal 4 Runtime Specification

Companions: [requirements.md](requirements.md), [gap.md](gap.md),
[Backend spec](../spec.md), [Pass lowering spec](../pass-lowering/spec.md),
[Memory & lifetime spec](../memory-lifetime/spec.md).

---

## 1. Metal 4 Execution Pipeline

All GPU work executes through one `Metal4Context` attached to the device's
single `MTL4CommandQueue`:

```mermaid
flowchart LR
  ENC["Encode Thread (DirectMetalEncoder)"] -->|"acquire Free slot"| ALLOC["MTL4CommandAllocator Ring (Metal4AllocatorRingPolicy)"]
  ENC -->|"commitIfDirty"| RES["Split MTLResidencySet (Static + Transient + CAMetalLayer)"]
  ENC -->|"gpuAddress / gpuResourceID"| ARG["MTL4ArgumentTable"]
  ENC -->|"stage barriers / fences"| BAR["CbHazardTracker (Untracked 3x3 Epoch Matrix)"]
  ALLOC --> CB["MTL4CommandBuffer"]
  ARG --> CB
  BAR --> CB
  RES --> QUEUE["MTL4CommandQueue"]
  CB -->|"commit + MTL4CommitFeedback"| QUEUE
  QUEUE -->|"finishCommitFeedback(completedSeq)"| RECLAIM["Reclaim Allocators, Deferred Residency, UMA Slices, Handles"]
```

---

## 2. Ownership and Boundaries

| Subsystem | Owner / Module | Ownership Class | Responsibility |
|---|---|---|---|
| Metal 4 queue, allocators & feedback | `src/dxmt9/metal/dxmt9_metal4_backend.hpp` / `.mm` (`Metal4Context`, `Metal4AllocatorRingPolicy`, `CommitCompletionCallback`) | `queue-owned` | Single `MTL4CommandQueue`, allocator ring acquisition/reset gating, `MTL4ArgumentTable` creation, zero-allocation POD commit feedback pool (64 slots) paired with `CbCompletionPayloadPool` and 64-slot `PrefixFailLatch` pool, reusable thread-local `MTLLogicalToPhysicalColorAttachmentMap`, `completedSeq` advancement under dedicated `CommandQueue::completionMutex_`. |
| Residency tracking | `src/dxmt9/resources/dxmt9_residency_set.hpp` / `.mm` (`ResidencySetTracker`, `ScopedResidencyPin`) | `queue-shared` | Split static/transient `MTLResidencySet` with 128B cache-line-isolated independent mutexes (`staticSet_.mutex` / `transientSet_.mutex`, canonical `std::scoped_lock` order on lifecycle ops), flat open-addressed `FlatEntryTable` + thread-local `toRelease` scratch (zero heap allocs on commit), 8-entry inline `ScopedResidencyPin`, watermark-deferred removal (`submittedSeq + activeRecordings`). |
| Hot encode state caches | `src/dxmt9/metal/dxmt9_flat_encode_cache.hpp` (`FlatOpenHashCache`, `SoaFlatL0Cache`, `FlatOpenHashSet`) | `worker-owned` | Allocation-free open-addressed + direct-mapped L0 caches for `localPsoCache_`, `localSamplerCache_`, `localDepthStencilCache_`, `shaderUsageCache_`, `prefetchedShaderHandles_`, and `prefetchedPsoKeys_` on the single encode thread. |
| Texture zero-init | `src/dxmt9/resources/dxmt9_resource_initializer.mm` (`Initializer::initializeTextureZero`) | `queue-owned` | Lock-free arena lookup + deferred GPU `MTL4RenderCommandEncoder` `MTLLoadActionClear` per `(slice, mip)` with exact `MTLStageFragment <-> MTLStageBlit` queue barriers when interleaved with staging copies/mipgen (zero CPU zero buffers or staging textures). |
| Explicit hazard barriers | `src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp` (`CbHazardTracker`) | `worker-owned` | Track 3x3 `(B/V/F x B/V/F)` barrier epochs across renders, blits, and CB splits; emit `barrierAfterQueueStages:` / `barrierAfterEncoderStages:` and multi-reader `MTLFence` waits. |
| Compiler & archive persistence | `src/dxmt9/pipeline/dxmt9_metal_async_compile.mm` (`SerializerGate`, rolling `.delta.0..3` `MTL4Archive`) | `pipeline-shared` | Parallel `MTL4Compiler` worker jobs (shared read lock) vs exclusive `MTL4PipelineDataSetSerializer` flush (write lock), atomic-rename durability, delta archive cleanup. |
| GPU timestamp counters | `src/dxmt9/tracing/` (`MTL4CounterHeap`) | `queue-owned` | Hardware timestamp capture via `MTL4CounterHeapTypeTimestamp` resolved after GPU completion. |

---

## 3. Core Lifecycle Protocols

### 3.1 `MTL4CommandAllocator` State Machine (`R-BACK-47.2`)

```mermaid
stateDiagram-v2
  [*] --> Free
  Free --> Recording: "tryAcquire (reset if recycled after completedSeq >= lastSubmittedSeq)"
  Recording --> InFlight: "commitCommandBuffer (stamp lastSubmittedSeq = seq)"
  Recording --> Free: "abortCommandBuffer (no GPU submission)"
  InFlight --> Free: "completedSeq >= lastSubmittedSeq"
```

- Calling `reset` on an allocator while `lastSubmittedSeq > completedSeq` is a
  fatal safety invariant violation (`NoResetWhileInFlight`).
- If all slots are `InFlight` and `slots.size() < maxSlots`, the ring grows
  one slot rather than stalling the encode thread.

### 3.2 Split `MTLResidencySet` Waterline Deferral (`R-BACK-47.4`)

- **Static set:** Holds `MTLHeap` instances, long-lived `D3DPOOL_DEFAULT` /
  `D3DPOOL_MANAGED` buffers, textures, and surfaces.
- **Transient set:** Holds UMA upload rings, dynamic buffer rename rings,
  constant/index transient slabs, and short-lived staging/readback allocations
  (`ScopedResidencyPin`).
- **Safe deferred removal:** When a resource is destroyed or replaced while
  `activeRecordings > 0` or prior CBs remain in flight, `ResidencySetTracker`
  retains the ObjC allocation pointer and records
  `retireAfterSeq = submittedSeq + activeRecordings`, removing it from the set
  and releasing it only after `completedSeq >= retireAfterSeq`.

### 3.3 `MTL4Compiler` vs `MTL4PipelineDataSetSerializer` Concurrency (`R-BACK-47.6`)

- `MTL4Compiler` tasks may run concurrently across worker threads while sharing
  a pipeline data-set serializer, **except** during
  `serializeAsArchiveAndFlushToURL:error:`.
- `SerializerGate` enforces strict RW exclusion:
  - Every `MTL4Compiler` invocation acquires `SerializerReadGuard` (multiple
    compiles execute in parallel).
  - Milestone or shutdown archive flush acquires `SerializerWriteGuard`,
    draining in-flight compiler calls before invoking
    `serializeAsArchiveAndFlushToURL:error:` and blocking new compiler entries
    until serialization finishes.
- Base `MTL4Archive` plus rolling `.delta.0`–`.delta.3` archives are loaded on
  warm startup and released via `releaseMetal4ArchiveDeltas` on teardown.

---

## 4. Failure & Recovery Policy

- **Unsupported Metal 4 device:** Device creation fails closed cleanly; no
  Metal 2/3 fallback exists (`R-BACK-47.1`).
- **Command-buffer or encoder failure:** Pre-commit failures abort the
  allocator (`abortCommandBuffer`) and enter `DirectEncodeQueue::enterFailStop()`;
  post-prefix failures drain committed same-queue prefix CBs before releasing
  residency or allocator slots (`R-BACK-45.12`).
- **Archive load/flush failure:** Corrupt or unreadable archive files are
  ignored/rebuilt cleanly without failing device creation or corrupting live
  pipelines.

---

## 5. Verification Mapping (`R-BACK-47.9`)

| Layer | Artifacts | Coverage |
|---|---|---|
| Formal TLA+ | `Metal4CommandAllocatorAndSync.tla`, `EncodeInitResidencyAndCompletionPool.tla`, `ZeroCopyManagedUmaAndLockSplit.tla`, `SpscQueuePagedArenaAndCommitOptsPool.tla`, `Metal4PassFenceAndVisibility.tla`, `TbdrBarrierLiveness.tla`, `MultiReaderFenceAndPresentSync.tla`, `DualMaskConstUploadAndHazardRetirement.tla`, `HeapUntrackedAndMirrorDedup.tla`, `Metal4ArchiveAndCrossFrameElision.tla`, `LayeredArchiveMultiGenAndSubBankConsts.tla` | Allocator reset safety, GPU zero-init barriers, split residency/heap/arena lock hierarchy, pooled CB completion/feedback block lifetime, lock-free SPSC Dekker wakeup, paged lock-free arena publication, zero-copy UMA managed lock/rotation, untracked barrier epochs, multi-reader fences, archive generation & cross-frame elision |
| Native + `MTL_DEBUG_LAYER=1` | `tests/native/backend/wave6_metal4_backend_prop_spec.mm` (Suites 1–11 including `SerializerGate` concurrency, GPU zero-init clear, split-lock flat residency stress, 128-CB pooled feedback burst, `<4 KiB` & `>=4 KiB` zero-copy UMA managed lock/rotate, paged lock-free `HandleArena` MT stress, lock-free SPSC `DirectEncodeQueue` burst, stage-boundary tracing smoke, and multi-threaded `HeapManager`), `dxmt9-stage123-v2-fundamental-opt-prop-spec` (flat/L0 encode caches & sets), `dxmt9-direct-wire-metal-oracle-spec` | Concrete Metal 4 validation layer cleanliness, allocator ring, GPU zero-init clear, residency deferral & split locks, POD completion/feedback block & latch pools, flat/L0 encode caches, zero-copy UMA managed buffers, paged lock-free arena, SPSC queue, compiler/serializer concurrency |
| Wild qualification | S.T.A.L.K.E.R. CoP Cold/Warm, 3DMark05/06, SFIV (`gpu_command_buffer_errors=0`) | End-to-end milestone archive flush, warm archive hit rate, zero GPU faults |
