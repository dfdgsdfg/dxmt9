---
type: "Spec Requirements"
title: "Zero-Copy UMA, Dynamic Rename, and Lock-Free Lifetime Requirements"
description: "Normative contracts for Apple Silicon zero-copy UMA upload rings, sub-allocation dynamic rename, dense device-local resource IDs, and lock-free sequence-ID lifetime reclamation (R-BACK-48.x)."
tags: [specs, backend, uma, rename, lock-free, lifetime, requirements]
---

# Zero-Copy UMA, Dynamic Rename & Lock-Free Lifetime Requirements (`R-BACK-48.x`)

`dxmt9` targets Apple Silicon Unified Memory Architecture (UMA) exclusively on
Metal 4 (`R-BACK-47.1`). Legacy discrete-GPU staging (`MTLStorageModeManaged`),
per-discard `newBufferWithLength:` dynamic buffer churn, full-shadow copy
upload paths, and hot-path mutex/hash-map handle resolution are retired.

Compatibility scope: Windows D3D9 buffer/texture lock semantics (`DISCARD`,
`NOOVERWRITE`, `MANAGED`, `SYSTEMMEM`), 32-bit WoW64 low-4GB address budgets
(`Low4GBBackingBudget`), Apple Silicon 16 KiB host page alignment (`R-ARCH-8.6`),
and bounded formal refinement (`R-VERIF-1.5`–`1.8`).

---

## 1. Apple Silicon UMA Storage & Zero-Copy Upload Ring

- **R-BACK-48.1 (UMA-only storage mode mapping)**
  D3D9 pool/usage combinations must map deterministically to Apple Silicon UMA
  Metal 4 storage modes at resource creation time, with
  `MTLResourceHazardTrackingModeUntracked` (`R-BACK-47.5`) on every GPU
  allocation:

  | D3D9 pool | D3D9 usage | Metal 4 UMA storage mode |
  |---|---|---|
  | `D3DPOOL_DEFAULT` | none / `RENDERTARGET` / `DEPTHSTENCIL` | `MTLStorageModePrivate` (or `MTLStorageModeMemoryless` strictly under `TBDR` `R-BACK-46.6`) |
  | `D3DPOOL_DEFAULT` | `D3DUSAGE_DYNAMIC` | `MTLStorageModeShared` (UMA rename slab ring) |
  | `D3DPOOL_MANAGED` | any | `MTLStorageModeShared` (direct UMA backing; no discrete staging copy) |
  | `D3DPOOL_SYSTEMMEM` | any | Host allocation + `SharedUploadRing` zero-copy GPU transfer on `UpdateTexture`/`UpdateSurface` |
  | `D3DPOOL_SCRATCH` | any | Host allocation only (never reaches GPU) |

- **R-BACK-48.2 (GPU-visible data rings)**
  PE must write dynamic/managed and texture uploads to `SharedUploadRing`.
  GPU-visible float banks and admitted `Draw*UP` geometry belong to
  `SharedConstRing`. Both use bounded, page-aligned `MTLStorageModeShared`
  mappings within the WoW64 low-address budget. Bind an admitted direct
  slice by checked GPU address and offset or encode a GPU blit. The shared
  UP binding must preserve the single caller snapshot (`R-BACK-45.20`).

- **R-BACK-48.3 (Cursor isolation and reclamation)**
  Separate producer and consumer cursors on 128-byte cache lines. Shared
  constant and UP allocations begin at 256-byte boundaries. Reclaim direct
  GPU reads only on completion of their last use. Keep live constant banks
  pinned until replaced or materialized. CPU-consumed upload ranges may
  retire after copy in stream order. Disabled or exhausted rings must keep
  their bounded fallback without overwriting in-flight data or exhausting
  the WoW64 address budget.

---

## 2. Dynamic Rename & Lock Semantics

- **R-BACK-48.4 (Sub-allocation UMA ring dynamic rename on `D3DLOCK_DISCARD` and in-encoder streams)**
  `D3DPOOL_DEFAULT | D3DUSAGE_DYNAMIC` `D3DLOCK_DISCARD` locks and in-encoder
  dynamic stream/constant renames must issue fresh non-overlapping
  `(mtlBuffer, offset, size)` slices from a GPU-visible UMA slab ring
  (`Pool::enableDirectDynamicBufferRing`, `ZeroCopyUmaRingAndRename.tla`)
  without waiting for GPU completion. Direct mappings must be complete and
  current at installation. Failure must release the candidate reservation
  and aliases without replacing the original. A captured old backing must
  remain addressable for a late stamp until replay and GPU uses retire.
  When no direct slot is available, use ordered staging with an idle or
  fresh non-direct backing. Failed overflow allocation must preserve the
  active backing, its bytes and revision and report failure.

- **R-BACK-48.5 (`D3DLOCK_NOOVERWRITE` non-overlapping sub-range contract)**
  A `D3DUSAGE_DYNAMIC` lock carrying `D3DLOCK_NOOVERWRITE` must write directly
  into the caller-specified `(offset, size)` sub-range of the active UMA slice
  without stalling on GPU completion and without mutating bytes outside that
  range (`NoOverwriteByteRange.tla`). Out-of-bounds or overflowing ranges must
  be rejected before any memory write.

- **R-BACK-48.6 (Zero-copy texture upload and `D3DPOOL_MANAGED` versioning)**
  1. **Texture uploads:** `LockRect`/`UnlockRect` and `UpdateTexture` payloads
     must write into `SharedUploadRing` and encode asynchronous GPU
     `copyFromBuffer:toTexture:` (`UmaTextureUploadAndDynamicStream.tla`,
     `InlineTextureStaging.tla`) without synchronous `waitUntilCompleted`
     stalls on the hot path.
  2. **`D3DPOOL_MANAGED` buffers:** Writable locks must never block on an
     in-flight GPU backing; idle `MTLStorageModeShared` backings update in
     place, while in-flight backings rotate to an idle or freshly allocated
     versioned backing whose retirement is gated by `completedSeqId`
     (`BufferBackingVersioning.tla`). Read-only locks must not rotate or upload.

---

## 3. Dense Resource IDs & Lock-Free Lifetime

- **R-BACK-48.7 (Dense device-local resource IDs and wait-free/lock-free lookup)**
  Unix-side object resolution for shaders, vertex declarations, queries,
  buffers, textures, and surfaces on the hot path must use O(1) lock-free array
  lookups into pointer-stable paged tables (`DenseDeviceSlotTable` in
  `src/d3d9/provider/device_c_dense_table.hpp`) keyed by generation-tagged
  dense IDs `(generation << 32) | (slotIndex + 1)`:
  1. Every lookup must validate both slot bounds and exact nonzero generation
     using acquire/release ordering so readers never observe torn pointers or
     ABA-recycled slots (`DenseResourceIdAndSpscQueue.tla`,
     `LockFreeHandleCache.tla`).
  2. Reaching `kMaxGeneration` must retire the slot permanently rather than
     wrapping generation counters.
  3. Hot-path draw/replay resolution must not take per-draw or per-chunk
     `std::mutex` / `std::shared_mutex` locks or hash-map lookups.

- **R-BACK-48.8 (Unified sequence-ID dual reclamation and fail-stop drain)**
  Object and memory reclamation must remain strictly lock-free on the hot path
  and follow two independent monotonic waterlines:
  1. **Decode waterline (`consumerSeq`):** Reclaims `SharedCommandRing` slots
     immediately after Encode copy-once validation completes.
  2. **GPU completion waterline (`completedSeqId >= lastUsedSeqId`):** Reclaims
     GPU-read slices in either data ring, dynamic rename slabs, versioned buffer
     backings, `MTL4CommandAllocator` slots (`R-BACK-47.2`), deferred
     `MTLResidencySet` removals (`R-BACK-47.4`), and deferred object destroys /
     dense slot erasures (`ResourceLifetime.tla`).
  3. **Fail-stop prefix drain:** On any terminal fail-stop (`failStopOrLost = 1`),
     committed same-queue prefix CBs must drain to GPU completion before any
     referenced UMA slice, rename slab, or Metal resource is freed
     (`R-BACK-45.12`).

- **R-BACK-48.9 (Formal and native verification gates)**
  Every UMA ring, dynamic rename, dense ID, and lifetime invariant must be
  verified by bounded TLA+ models with negative counterexample controls
  (`ZeroCopyUmaRingAndRename.tla`, `UmaTextureUploadAndDynamicStream.tla`,
  `UmaSliceOverrideAndRingFlush.tla`, `DirectDynamicSlabRingAndConstBuckets.tla`,
  `DenseResourceIdAndSpscQueue.tla`, `LockFreeHandleCache.tla`,
  `BufferBackingVersioning.tla`, `NoOverwriteByteRange.tla`,
  `ResourceLifetime.tla`, `WireObjectRegistry.tla`, `ProducerMarkReclaim.tla`,
  `SurfaceUploadRing.tla`, `InlineTextureStaging.tla`), native property tests,
  and observable zero-copy hit-rate counters (`uma_ring_tex_zero_copy_hits`).

---

## Formal Verification Contracts (`R-VERIF-2`, `R-VERIF-3`, `R-VERIF-10`, `R-VERIF-13`)

Relocated from `specs/verification/` (`§2`, `§3`, `ring-proofs/`, `formal-proofs/ §13`)
per `R-VERIF-41.1` (legacy IDs preserved unchanged).

### Command Queue & Shared-Ring Protocols (`R-VERIF-2.1`–`2.10`, `2.26`)

- **R-VERIF-2.1–2.5**: Ring overwrite safety (Wine write index never overwrites
  Pending/Encoding/GPU slots), `MAX_INFLIGHT` back-pressure bound,
  `completedSeqId <= currentSeqId` monotonicity, weak-fair progress to `Free`,
  and drain to quiescence (`CommandQueue.tla`).
- **R-VERIF-2.6–2.8**: `QueueLifecycleController` refinement (`readySlots`,
  `pendingCompletion`, `completedSeqQueue`, inline/empty commits,
  `waitForSequence` never returning before `completedSeqId >= target` unless
  shutting down; `QueueLifecycleRefinement.tla`).
- **R-VERIF-2.9–2.10**: `presentCompletedSeqId <= completedSeqId` in every
  reachable state and queue-owned frame-latency token bounds
  (`PresentFrameLatency.tla`, `ConcurrentProgressSignals.tla`).
- **R-VERIF-2.26**: Shared-ring transport (`SharedCommandRing.tla`,
  `SharedCommandRingDoorbell.tla`, `SharedUploadRing.tla`, `SharedQueryTable.tla`,
  `DirectRingPayloadAndUploadCommit.tla`) MUST prove forward-only `OP_WRAP`
  safety, conditional doorbell lost-wakeup freedom, stream-ordered dual
  reclamation (`head` vs `completedSeqId >= lastUsedSeqId`), fail-stop liveness,
  and expected-failure negative controls. (`R-VERIF-2.11`–`2.25` retired.)

### Resource Lifetime & Backing Versioning (`R-VERIF-3.1`–`3.7`)

- **R-VERIF-3.1–3.3**: No Metal use-after-free while GPU executes referencing
  commands; `FreeResource` reachable only from `DestroyPending` when
  `completedSeqId >= lastUsedSeqId`; eventual reclamation without permanent leak
  (`ResourceLifetime.tla`).
- **R-VERIF-3.4–3.5**: ABA-safe `(slot, generation)` tagged-handle lookups
  (`PresentIdAba.tla`, `WireObjectRegistry.tla`, `LockFreeHandleCache.tla`),
  retiring slots at `UINT32_MAX` rather than wrapping. (`R-VERIF-3.6` retired.)
- **R-VERIF-3.7**: Managed buffer backing-version lifetime (`BufferBackingVersioning.tla`,
  `ZeroCopyManagedUmaAndLockSplit.tla`): draws stamp exact captured backings;
  uploads reuse only completed backings; logical watermark covers all concrete
  backings and never decreases.

### Unbounded Ring Proofs (`R-VERIF-10.1`–`10.9`, `Dxmt9Rings`)

- **R-VERIF-10.1–10.2**: Four-layer ring verification (unbounded Lean 4 +
  bounded TLA+ + C++ differential oracle `dxmt9-ring-lean-differential-spec` +
  Ephyra `ring-proof`) with pure `Init`/`Std` Lean hygiene.
- **R-VERIF-10.3 (Shared Command Ring)**: Arbitrary `slotCount >= 2`
  monotonicity, `NoOverwriteLiveSlot`, `CommandRingFifoRefinement`, fail-stop
  absorption, and doorbell/flush-ack correspondence.
- **R-VERIF-10.4 (Shared Upload Ring)**: Arbitrary power-of-two capacity
  `>= 65536` no-straddle allocation, live physical disjointness, cached-consumer
  refinement, and dual-path `SharedUploadRingConsumerTracker` deferral safety.
- **R-VERIF-10.5 (UMA Constant & UP Ring)**: 256-byte aligned no-straddle
  allocation, GPU waterline physical non-overlap, `umaUpLayout` alignment &
  liveness soundness, VS/PS bank partition bijection, and anti-deadlock
  static-bank promotion (`>= capacity / 4`).
- **R-VERIF-10.6 (Metal Bump Ring Policy)**: `findFreeAlignedOffset` soundness &
  minimality, bounded growth cap, pool retention/TTL monotonicity, and disjoint
  reuse-bucket containment (`SharedBumpRingState::noteReusedSlice`).
- **R-VERIF-10.7 (Dynamic Buffer Rename & Packed Direct Ring)**:
  `selectDiscardRenameSlot` GPU/replay-residency safety, `canCoalesceStagedRange`
  contiguity/non-`DISCARD` soundness, `requiresChunkSealBeforeStagedLock`, and
  `computePackedDirectRingLayout`/`planDirectRing` non-overlapping 256B/16KiB
  slab layout.
- **R-VERIF-10.8–10.9**: Executable `dxmt9-ring-lean-oracle` + Ephyra
  `ring_proof_abi` differential falsification and explicit exclusions (hardware
  weak-memory reordering, Wine VM faults, Metal driver internals).

### Unbounded Resource Lifetime & Waterlines (`R-VERIF-13.1`–`13.2`, `Dxmt9Lifetime`)

- **R-VERIF-13.1 (Unbounded sequence-ID & dual-waterline retirement safety)**:
  No resource backing freed/recycled while `completedSeqId < lastUsedSeqId` or
  `replayWaterline < lastUsedSeqId` (`no_use_after_free_unbounded`);
  `WarmPinCache` eviction and reset-drain safety.
- **R-VERIF-13.2 (Generation-tagged lookup ABA safety)**: Exact `(slot,
  generation)` match in `SegmentedSlotTable` and wire registries, retiring at
  saturation (`generation_lookup_aba_safe`).
