---
type: "Spec"
title: "Zero-Copy UMA, Dynamic Rename, and Lock-Free Lifetime Specification"
description: "Memory layout, UMA zero-copy upload ring, sub-allocation rename, dense generation-tagged slot tables, and sequence-ID dual reclamation for R-BACK-48.x."
tags: [specs, backend, uma, rename, lock-free, lifetime, spec]
---

# Zero-Copy UMA, Dynamic Rename & Lock-Free Lifetime Specification

Companions: [requirements.md](requirements.md), [gap.md](gap.md),
[Backend spec](../spec.md), [Metal 4 runtime spec](../metal4/spec.md),
[DirectWireEncode spec](../direct-wire-encode/spec.md).

---

## 1. End-to-End Zero-Copy Data & Lifetime Flow

```mermaid
flowchart LR
  PE["PE Game Thread (Lock / Draw*UP / UnlockRect)"] -->|"0-copy write (16 KiB aligned UMA)"| UMA["SharedUploadRing + Dynamic Rename Slabs (MTLStorageModeShared, Low-4GB)"]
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
| `SharedUploadRing` header & backing | `include/dxmt9/device_c.h` (`D9CSharedUploadRingHeader`), `src/d3d9/provider/device_c_factory.cpp`, `device_c_resources.cpp` (`prepareSharedUploadRingChunkBatchForIngress`) | `queue-shared` (128B cache-line split) | Low-4GB mapped GPU-visible `MTLStorageModeShared` UMA ring; PE writes upload/UP/texture bytes once; Unix consumes directly via `gpuAddress + offset` or GPU blit. |
| Dynamic rename slab rings | `src/dxmt9/resources/dxmt9_resource_pool.hpp` / `.mm` (`Pool::enableDirectDynamicBufferRing`), `dxmt9_buffer_rename_ring.hpp` | `queue-shared` | Per-resource or shared UMA slab sub-allocation for `D3DLOCK_DISCARD` and in-encoder dynamic stream/constant overrides; non-blocking overflow allocation on exhaustion. |
| Dense device-local slot tables | `src/d3d9/provider/device_c_dense_table.hpp` (`DenseDeviceSlotTable`) | `device-owned` (wait-free readers, serialized cold writers) | Paged pointer-stable O(1) lookup (`findLockFree`) with 31-bit monotonic generation + 1-bit live tag; permanent slot retirement at `kMaxGeneration` (zero ABA). |
| Resource pool & heap manager | `src/dxmt9/resources/dxmt9_resource_pool.hpp` / `.mm`, `dxmt9_heap_manager.hpp` / `.mm` | `backend-owned` | Untracked `MTLHeap` small-resource pooling (`R-BACK-14.*`), `MTLStorageModePrivate`/`Shared`/`Memoryless` allocation, deferred destruction gated on `completedSeqId`. |
| Completion waterline | `src/dxmt9/metal/dxmt9_metal4_backend.mm` (`Metal4Context`), `dxmt9_direct_encode_queue.hpp` | `owner-published` atomic | Advances `completedSeqId` in `D9CSharedQueueProgress` on tail CB completion; drives all GPU-side slice/slab/handle/residency retirement. |

---

## 3. Memory Layout & Protocol Details

### 3.1 `SharedUploadRing` Layout (`R-BACK-48.2`–`48.3`)

```cpp
// 128B cache-line isolated header (256B total for Metal UMA offset alignment).
struct D9CSharedUploadRingHeader {
  uint32_t capacity;
  uint32_t failStop;
  uint32_t producerOffset;   // Line 0: PE-owned write cursor
  uint32_t padProducer[29];
  uint32_t consumerOffset;   // Line 1: Unix/GPU-reclaimed cursor
  uint32_t padConsumer[31];
};
```

- Backing memory is allocated at `max(4 KiB, vm_page_size)` alignment (`16 KiB`
  on Apple Silicon, `R-ARCH-8.6`) inside the WoW64 low-4GB address budget and
  aliased into a `MTLBuffer` (`MTLStorageModeShared |
  MTLResourceHazardTrackingModeUntracked`).
- PE writes vertex/index/constant/texture data starting at
  `sizeof(D9CSharedUploadRingHeader) + offset` (256-byte aligned).
- Unix Encode validates bounds once from the command packet metadata and binds
  the slice directly to `MTL4ArgumentTable` (`gpuAddress + sliceOffset`) or
  encodes a GPU blit (`copyFromBuffer:toTexture:`). Zero CPU-to-CPU staging
  copy occurs on the hot path.
- `consumerOffset` advances only after `completedSeqId` passes the chunk's
  `seqId` watermark.

### 3.2 Dynamic Rename & `NOOVERWRITE` Rules (`R-BACK-48.4`–`48.5`)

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
| Formal TLA+ (UMA & Rename) | `ZeroCopyUmaRingAndRename.tla`, `UmaTextureUploadAndDynamicStream.tla`, `UmaSliceOverrideAndRingFlush.tla`, `DirectDynamicSlabRingAndConstBuckets.tla`, `BufferBackingVersioning.tla`, `NoOverwriteByteRange.tla`, `SurfaceUploadRing.tla`, `InlineTextureStaging.tla` | Zero-copy UMA slice safety, dynamic rename non-overlap, NOOVERWRITE bounds, texture upload liveness |
| Formal TLA+ (Dense IDs & Lifetime) | `DenseResourceIdAndSpscQueue.tla`, `LockFreeHandleCache.tla`, `ResourceLifetime.tla`, `WireObjectRegistry.tla`, `ProducerMarkReclaim.tla`, `DirectWireWarmPinCache.tla` | ABA-free dense ID generation retirement, waterline reclamation, no use-after-free |
| Native + Metal Oracle | `dxmt9-stage123-v2-fundamental-opt-prop-spec`, `dxmt9-direct-wire-metal-oracle-spec`, `dxmt9-core-device-coverage-spec` | Concrete UMA alignment, rename/NOOVERWRITE byte parity, dense slot concurrency |
| Wild Telemetry | CoP Cold/Warm (`uma_ring_tex_zero_copy_hits` 100% hit rate, `sync_waits = 0`, `gpu_command_buffer_errors = 0`) | End-to-end zero-copy UMA efficiency without stalls |
