---
type: "Spec"
title: "Shared UMA Rings, Dynamic Rename, and Lock-Free Lifetime Specification"
description: "Memory layout, shared UMA upload ring, sub-allocation rename, dense generation-tagged slot tables, and sequence-ID dual reclamation for R-BACK-48.x."
tags: [specs, backend, uma, rename, lock-free, lifetime, spec]
---

# Shared UMA Rings, Dynamic Rename & Lock-Free Lifetime Specification

Companions: [requirements.md](requirements.md), [gap.md](gap.md),
[Backend spec](../spec.md), [Metal 4 runtime spec](../metal4/spec.md),
[DirectWireEncode spec](../direct-wire-encode/spec.md).

---

## 1. End-to-End Shared UMA Data & Lifetime Flow

```mermaid
flowchart LR
  PE["PE Game Thread (Lock / Draw*UP / UnlockRect)"] -->|"direct UMA write (16 KiB aligned)"| UMA["SharedUploadRing + SharedConstRing + Dynamic Rename Slabs (MTLStorageModeShared, Low-4GB)"]
  PE -->|"atomic offset / seqToken"| CMD["SharedCommandRing (Control-Only Slot)"]
  CMD -->|"copy-once decode (reclaims consumerSeq)"| ENC["Unix Encode Thread"]
  ENC -->|"O(1) lock-free findLockFree(denseId)"| DENSE["DenseDeviceSlotTable (Paged Generation-Tagged Slots)"]
  ENC -->|"direct gpuAddress + offset / GPU blit"| GPU["MTL4CommandQueue (Untracked + Explicit Barriers)"]
  GPU -->|"completedSeqId >= lastUsedSeqId"| RECLAIM["Waterline Reclaim: UMA Slices, Rename Slabs, Residency, Dense Slots"]
```

---

## 2. Ownership and Boundaries

| Component | Owner / Module | Ownership Class | Responsibility |
|---|---|---|---|
| `SharedUploadRing` | `D9CSharedUploadRingHeader`, `device_c_direct_wire_ingress.cpp` | `queue-shared` | Ordered buffer updates and texture uploads, including deferred GPU reads. |
| `SharedConstRing` | `D9CSharedConstRingHeader`, `d3d9_uma_const_ring.hpp`, `dxmt9_direct_metal_rings.mm` | `queue-shared` | Float banks and admitted UP snapshots with GPU-completed byte retirement. |
| Dynamic rename slab rings | `src/dxmt9/resources/dxmt9_resource_pool.hpp` / `.mm` (`Pool::enableDirectDynamicBufferRing`), `dxmt9_buffer_rename_ring.hpp` | `queue-shared` | Per-resource or shared UMA slab sub-allocation for `D3DLOCK_DISCARD` and in-encoder dynamic stream/constant overrides; non-blocking overflow allocation on exhaustion. |
| Dense device-local slot tables | `src/d3d9/provider/device_c_dense_table.hpp` (`DenseDeviceSlotTable`) | `device-owned` (wait-free readers, serialized cold writers) | Paged pointer-stable O(1) lookup (`findLockFree`) with 31-bit monotonic generation + 1-bit live tag; permanent slot retirement at `kMaxGeneration` (zero ABA). |
| Resource pool & heap manager | `src/dxmt9/resources/dxmt9_resource_pool.hpp` / `.mm`, `dxmt9_heap_manager.hpp` / `.mm` | `backend-owned` | Untracked `MTLHeap` small-resource pooling (`R-BACK-14.*`), `MTLStorageModePrivate`/`Shared`/`Memoryless` allocation, deferred destruction gated on `completedSeqId`. |
| Completion waterline | `src/dxmt9/metal/dxmt9_metal4_backend.mm` (`Metal4Context`), `dxmt9_direct_encode_queue.hpp` | `owner-published` atomic | Advances `completedSeqId` in `D9CSharedQueueProgress` on tail CB completion; drives all GPU-side slice/slab/handle/residency retirement. |

---

## 3. Memory Layout & Protocol Details

### 3.1 GPU-visible data rings (`R-BACK-48.2`–`48.3`)

Both data rings use page-aligned shared mappings. Each has a 256-byte
header with the consumer cursor on the second 128-byte cache line.
The layouts in `include/dxmt9/device_c.h` define the ABI.

- `D9CSharedUploadRingHeader` tracks `producerCursor` and `consumerCursor`.
  CPU copies complete in stream order. GPU-read slices defer the consumer
  advance through the completion tracker, including earlier unresolved
  ranges.
- `D9CSharedConstRingHeader` tracks the GPU data address and
  `gpuCompletedCursor`. The PE allocator owns the write position for both
  banks and UP. `producerCursor` publishes the latest admitted UP end.
  The encoder retires the command buffer's highest used cursor subject to
  live bank references. The [UP wire contract](../direct-wire-encode/spec.md)
  defines byte sizes, physical wrap checks and binding offsets.

### 3.2 Dynamic Rename & `NOOVERWRITE` Rules (`R-BACK-48.4`–`48.5`)

- `planDirectRing` packs buffers of 1 byte through 16 KiB in one allocation
  with a 256-byte aligned stride. The preferred counts are 32 up to 1 MiB,
  8 through 2 MiB and 4 through 4 MiB. `planDirectRingWithBudget` governs the
  global 160 MiB (`kDirectRingGlobalVaBudgetBytes`) low-4GB DirectRing VA pool
  with overflow-free, post-allocation-aware pressure-tiered slab caps
  (`directRingBudgetSlabCapForBytes`): `32` only when `used + bytes32 <= 32 MiB`
  and remaining `>= 32 MiB`, `16` when remaining after allocation `>= 32 MiB`
  (`<= 128 MiB`), `8` when remaining after allocation `>= 16 MiB` (`<= 144 MiB`),
  and `4` down to `2` slabs otherwise. Larger buffers and insufficient budgets
  use staging.
- On the PE side, `shouldProbePeDirectRing` filters out 1-shot
  `D3DUSAGE_DYNAMIC` buffers by deferring the DirectRing probe until a buffer
  has observed `kPeDirectRingWarmupWrites` (`1`) prior writable lock. When
  probing after warmup, PE flushes pending staged uploads and re-samples the
  command sequence clock after installation, while
  `dxmt9c_buffer_try_enable_direct_ring` quiesces `SharedCommandRing` ingestion
  and the CPU `DirectEncodeQueue` (`waitDrained()`, zero GPU stall) before
  `installDirectRing` so `Pool::enableDirectDynamicBufferRing` sees final
  Lock #1 contents and a quiescent `contentRevision`.
- When rotating off an active `DirectRing` slab, retirement watermarks are
  computed by `directRingOutgoingSlabStampSeq`: `curProducerSeq` when the
  buffer is unreferenced in the open chunk (no open-chunk draw reference, no
  pending staged upload/switch entry for the buffer, and the active slab was
  not switched on during the open chunk) and the latest commit used the shared
  command ring, or `curProducerSeq + 1` otherwise (monotonically clamped
  against the slot's prior stamp).
- `PendingDirectRing` reserves page-rounded space and owns the private
  aliases until installation. `Pool::enableDirectDynamicBufferRing` retains
  the old allocation while preparing storage and aliases outside the arena
  lock. Under the exclusive lock it rechecks the handle generation, backing,
  revision and eligibility before copying packed bytes and swapping slots.
  On rejection the candidate releases its aliases and budget. Successful
  mappings remain fixed until destruction.
- The packed replacement keeps a captured or stamped original outside the
  PE-managed prefix. Late stamps locate its exact backing and offset.
  Ordinary staged DISCARD may reuse it only after both the replay and GPU
  waterlines pass. `Pool::enableDirectDynamicBufferRing` also supports
  upgrading warmed-up/rotated dynamic buffers (multi-slot or heap-backed
  `renameRing`), reusing an aligned non-heap active slot as slot zero when
  unpacked or copying into fresh page-aligned slabs otherwise, while preserving
  all stamped/replay-resident prior slots in the tail outside the PE prefix
  (`MappingSound`). The direct prefix is always excluded from ordinary rename
  selection. A failed overflow allocation leaves the active bytes and revision
  intact.
- **`D3DLOCK_DISCARD`:** Advances to the next idle `(slab, offset)` slice in
  the UMA dynamic ring. Prior in-flight draws retain their recorded
  `(buffer, offset)` slice untouched until `completedSeqId >= slice.lastUsedSeq`.
- **`D3DLOCK_NOOVERWRITE`:** Returns `activeSlice.cpuPtr + lockOffset` with
  zero synchronization and publishes only `[lockOffset, lockOffset + lockSize)`.
- **Plain lock (neither `DISCARD` nor `NOOVERWRITE`):** For `D3DPOOL_DEFAULT`
  non-versioned buffers, drains only the last sequence referencing that buffer;
  for `D3DPOOL_MANAGED`, rotates to an idle shared backing if in flight so the
  producer never stalls on GPU completion (`R-BACK-48.6`).

### 3.3 Dense Generation-Tagged Slot Lookup (`R-BACK-48.7`)

- Packed handle format: `id = (uint64_t(generation) << 32) | uint64_t(slotIndex + 1)`.
- Each slot stores `atomic<uint64_t> tag` (`(gen << 1) | occupiedBit`) and
  `atomic<T*> ptr` inside fixed 256-slot pages (`kMaxPages = 1024`, up to
  262,144 concurrent objects per table).
- **Publish order (`insert`):** store `ptr` (relaxed) -> store `tag` with
  `occupiedBit = 1` (`memory_order_release`).
- **Retire order (`erase`):** clear `occupiedBit` and increment `gen` in `tag`
  (`memory_order_release`) -> clear `ptr` (relaxed). Slots reaching
  `kMaxGeneration` (`0x7fffffff`) never return to `freeSlots_`.
- **Wait-free reader (`findLockFree`):** load page pointer (`acquire`) -> load
  `tag` (`acquire`), verify exact `(gen << 1) | 1`, load `ptr` -> re-verify
  `tag` (`acquire`) so readers cannot observe a concurrent erase/re-insert.

---

## 4. Failure & Recovery Policy

- **Ring full / oversized payload:** Spills cleanly to a bounded dynamic
  fallback allocation or synchronous upload path; never overwrites an unretired
  UMA slice (`R-BACK-48.3`).
- **Invalid/stale dense ID or out-of-bounds upload offset:** Rejected before
  Metal encoding; triggers `enterFailStop()` (`failStopOrLost = 1`), drains any
  committed same-queue prefix CBs, and wakes all blocked waiters without
  freeing in-flight GPU memory early (`R-BACK-48.8`).

---

## 5. Verification Mapping (`R-BACK-48.9`)

| Layer | Artifacts | Coverage |
|---|---|---|
| Formal TLA+ (UMA & Rename) | `ZeroCopyUmaRingAndRename.tla`, `UmaTextureUploadAndDynamicStream.tla`, `UmaSliceOverrideAndRingFlush.tla`, `DirectDynamicSlabRingAndConstBuckets.tla`, `BufferBackingVersioning.tla`, `NoOverwriteByteRange.tla`, `SurfaceUploadRing.tla`, `InlineTextureStaging.tla` | Shared UMA slice safety, dynamic rename non-overlap, NOOVERWRITE bounds, texture upload liveness |
| Formal TLA+ (Dense IDs & Lifetime) | `DenseResourceIdAndSpscQueue.tla`, `LockFreeHandleCache.tla`, `ResourceLifetime.tla`, `WireObjectRegistry.tla`, `ProducerMarkReclaim.tla`, `DirectWireWarmPinCache.tla` | ABA-free dense ID generation retirement, waterline reclamation, no use-after-free |
| Unbounded Lean 4 (`R-VERIF-10`, `R-VERIF-13`) | `Dxmt9Rings` (all 5 ring families, including `planManagedUmaLockAction` & bounds theorems), `Dxmt9Lifetime` (`no_use_after_free_unbounded`, `generation_lookup_aba_safe`) + `dxmt9-ring-lean-differential-spec`, `dxmt9-formal-lean-differential-spec`, Ephyra `ring-proof` | Parametric capacities/seq-IDs, no-straddle physical disjointness, dual-waterline retirement, bounded in-flight `MANAGED` partial-patch overlay admission; hardware C++ weak-memory ordering & OS scheduling remain outside Lean scope |
| Formal TLA+ (Queues & Shared Rings, `R-VERIF-2`) | `CommandQueue.tla`, `ConcurrentProgressSignals.tla`, `QueueLifecycleRefinement.tla`, `SharedCommandRing.tla`, `SharedCommandRingDoorbell.tla`, `SharedUploadRing.tla`, `SharedUploadRingConsumerTracker.tla`, `UmaConstRingDirectBind.tla`, `PackedSuballocTrimAndUploadCursor.tla`, `DirectRingPayloadAndUploadCommit.tla`, `ChunkSharedHandlesAndRingCacheLine.tla`, `SpscQueuePagedArenaAndCommitOptsPool.tla`, `ConstRingCrossCbRetentionAndPresentPacing.tla`, `ConstBankSliceCacheRetention.tla`, `SharedRingPresentPacingAndLazyArena.tla`, `HeapUntrackedAndMirrorDedup.tla`, `AutogenMipGeneration.tla`, `TrackCMemoryAndPassClosure.tla` | Bounded ring/doorbell lost-wakeup freedom, multi-axis pacing independence, heap/mirror dedup, chained non-draining `MANAGED` partial-patch FIFO overlay precedence, and named negative controls |
| Native + Metal Oracle | `dxmt9-stage123-v2-fundamental-opt-prop-spec`, `dxmt9-direct-wire-metal-oracle-spec`, `dxmt9-core-device-coverage-spec`, `dxmt9-packed-ring-trim-upload-cursor-prop-spec` | Concrete UMA alignment, rename/NOOVERWRITE byte parity, chained `ManagedPartialPatch` overlay & disjoint `READONLY` without draining, slice-sum `managed_buffer_upload_bytes` accounting, dense slot concurrency |
| Wild Telemetry | CoP Cold/Warm (`uma_ring_tex_zero_copy_hits` 100% hit rate, `sync_waits = 0`, `gpu_command_buffer_errors = 0`) | End-to-end shared UMA ring efficiency without stalls |

### Bounded In-Flight `MANAGED` Partial-Patch Overlay

Large `D3DPOOL_MANAGED` buffers (`>= 64 KiB`) locked for small writable
subranges (`<= bufferSize / 8`) route through the cohesive policy boundary in
`src/dxmt9/resources/policy/dxmt9_managed_mutation_lease.hpp`
(`Dxmt9Rings.RenameRing.planManagedUmaLockAction` +
`PackedSuballocTrimAndUploadCursor.tla`):

- **Non-draining chained patches:** Each submitted GPU patch retains a shared
  immutable `ManagedPendingPatchPayload` (validated slices, copied bytes,
  min/max bounds, and `totalSliceBytes`) in a per-buffer FIFO overlay bounded
  by `kManagedPartialPatchOverlayMaxEntries` (`64`) and
  `kManagedPartialPatchOverlayMaxBytes` (`8 MiB`). Subsequent small writable
  locks chain onto the overlay without calling `drainDirectEncodeQueue()`.
- **Data-race-free RMW seeding:** `seedManagedLockRangeDataRaceFree()` copies
  only uncovered gaps from the live GPU-visible backing (never reading bytes
  targeted by any active GPU patch blit), then replays overlapping pending
  payloads in strict FIFO submission order (oldest to newest), and finally
  overlays uncommitted `ManagedDirtyRangeMerger` spans. During `Unlock`,
  `addRange()` passes `nullptr` as `backingContents` whenever pending GPU
  patches exist so gap-bridging never reads the live backing.
- **Disjoint `READONLY` and fail-closed drains:** `READONLY` locks disjoint
  from all live pending slices map directly without draining; overlapping
  `READONLY` locks, oversized writable locks, or locks exceeding overlay bounds
  return `DrainAndRetry` and wait for GPU completion before retrying.
- **Accurate byte accounting:** `managed_buffer_upload_bytes` accumulates
  `payload->totalSliceBytes` (sum of uploaded slice lengths), not the sparse
  `dstOffset + size` end offset.
