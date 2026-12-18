---
type: "Spec Requirements"
title: "Ring Proofs Verification Requirements"
description: "Unbounded Lean 4 proofs, bounded TLA+ concurrency checks, and falsifiable differential property/Ephyra binding across all dxmt9 command, upload, UMA, bump, and rename rings."
tags: [specs, verification, ring-proofs, lean4, tla, ephyra, requirements]
---

# Ring Proofs Verification Requirements

This specification defines the normative verification contract for all lock-free
and sequence-ID-governed ring subsystems across the PE/unix/Metal 4 boundary.
It extends [Verification Requirements](../requirements.md) (`R-VERIF-1.5`–`1.8`,
`R-VERIF-2.26`, `R-VERIF-8.*`) by combining unbounded machine-checked Lean 4
proofs with bounded TLA+ concurrency models and falsifiable C++ differential
property/Ephyra campaigns.

Traceability: `R-ARCH-6.24`–`6.25`, `R-BACK-45.5`–`45.18`, `R-BACK-48.1`–`48.9`,
`R-VERIF-1.5`–`1.8`, `R-VERIF-2.26`, `R-VERIF-8.1`–`8.13`.

---

## 10. Formal Ring Proofs and Falsifiable Code Binding

### 10.1 Architecture and Tooling Hygiene

**R-VERIF-10.1 (Four-layer complementary ring verification)** Every ring
subsystem in scope MUST be verified by four non-substitutable layers with clear
ownership:

1. **Lean 4 (unbounded parametric proof):** Machine-checked inductive proofs
   over arbitrary capacities, sequence numbers, chunk sizes, alignments, and
   span lists for arithmetic safety, serial FIFO/value refinement, and GPU
   waterline lifetime invariants.
2. **TLA+ / TLC (bounded concurrency, fairness, and negative controls):**
   Finite-domain interleaving safety, weak-fair liveness (progress, wakeups,
   drains), and named negative controls that fail at their expected predicate
   (`scripts/check/verify_tla.sh`).
3. **Native C++ differential property checks (model-to-code binding):**
   Deterministic property tests comparing production C++ ring policies and
   allocators step-for-step against an executable Lean 4 oracle on identical
   command sequences.
4. **Exploratory seeded/coverage fuzzing (Ephyra falsification):**
   Grammar-valid exploratory campaigns targeting wrap boundaries, full-ring
   backpressure, deferred/non-deferred races, fail-stop transitions, and
   oversized/unaligned requests to falsify model-to-code correspondence and
   graduate minimized counterexamples into deterministic regression seeds.

**R-VERIF-10.2 (Lean 4 proof hygiene and build isolation)** Lean 4 proof
modules under `specs/verification/lean/`:

- MUST compile with Lean 4 standard library only (`Init`/`Std`) and MUST NOT
  depend on `Mathlib` or network package fetches during build or test runs.
- MUST NOT contain `sorry`, `admit`, `partial` in proved theorem definitions,
  or custom `axiom` declarations (verified via `lake build` and an automated
  proof-hygiene audit checking `#print axioms` against only the Lean core
  axioms `propext`, `Classical.choice`, `Quot.sound`).
- MUST remain native dev/test verification artifacts only and MUST NOT be built
  for Windows/cross targets or linked into `d3d9.dll`, `winemetal_dxmt9.dll`,
  or `winemetal_dxmt9.so`.
- MUST integrate into Meson tests (`dxmt9-verify-lean-rings`) so hosts with
  `lean`/`lake` enforce full proof checking unconditionally and hosts without a
  Lean toolchain exit with Meson skip status (`77`).

---

### 10.2 Shared Command Ring

Traceability: `include/dxmt9/device_c.h` (`D9CSharedCommandRingHeader`,
`D9CSharedCommandSlotMeta`), `src/d3d9/pe/d3d9_pe_device_recorder.cpp`,
`src/d3d9/provider/device_c_direct_wire_ingress.cpp`
(`ingestPendingSharedCommandSlots`), `src/dxmt9/metal/dxmt9_direct_encode_queue.cpp`,
`specs/verification/tla/SharedCommandRing.tla`,
`specs/verification/tla/SharedCommandRingDoorbell.tla`.

**R-VERIF-10.3 (Shared Command Ring unbounded safety and FIFO refinement)** For
any `slotCount >= 2` and unbounded monotonic sequence counters `producerSeq`,
`consumerSeq`, `requestedFlushProducerSeq`, `ackFlushSeq`, and
`completedProducerSeq`:

1. **Monotonicity and capacity bound:** `completedProducerSeq <= consumerSeq <=
   producerSeq`, `producerSeq - completedProducerSeq <= slotCount`, and
   `ackFlushSeq <= requestedFlushProducerSeq <= producerSeq` hold in every
   reachable state.
2. **Slot ownership exclusivity (`NoOverwriteLiveSlot`):** A slot at index
   `seq % slotCount` transitions strictly along `Free -> Published -> Ingested
   -> Free` (or `Published -> Free` on ingress reject before enqueue). The
   producer MUST NOT write a slot whose state is `Published` or `Ingested`, and
   every `Ingested` slot retains its exact `seqToken` until decode completion.
3. **Serial FIFO refinement (`CommandRingFifoRefinement`):** The sequence of
   chunks observed by the encode worker equals a prefix of the serial FIFO
   history published by PE in exact `seqToken = 1, 2, ...` order, with zero
   drops, duplicates, or reorderings across arbitrary ring wraps.
4. **Fail-stop absorption:** Once `failStop` becomes true, no further slot
   publication or ingestion transitions succeed; pending waiters MUST observe
   termination without deadlock.
5. **Doorbell and flush-ack correspondence:** Bounded TLA+ models
   (`SharedCommandRingDoorbell.tla`) MUST preserve no-lost-wakeup,
   no-lost-flush-wakeup, and no-barrier-bypass with matching negative controls.

---

### 10.3 Shared Upload Ring

Traceability: `src/d3d9/wire/d3d9_shared_upload_ring.hpp`
(`SharedUploadRingAllocator`, `SharedUploadRingConsumerTracker`),
`include/dxmt9/device_c.h` (`D9CSharedUploadRingHeader`),
`specs/verification/tla/SharedUploadRing.tla`,
`specs/verification/tla/SharedUploadRingConsumerTracker.tla`.

**R-VERIF-10.4 (Shared Upload Ring allocator and dual-reclaim proofs)** For any
valid power-of-two capacity `capacity >= 65536` (`2^k`) and arbitrary request
sizes `allocSize`:

1. **No-straddle and live-range safety:** Every accepted allocation `(cursor,
   physOffset, nextCursor)` from `SharedUploadRingAllocator::tryAllocate`
   satisfies `physOffset = cursor % capacity`, `physOffset + allocSize <=
   capacity` (never straddles physical offset `0`), `nextCursor = cursor +
   allocSize`, `writeCursor' >= writeCursor`, and `nextCursor - consumerCursor
   <= capacity`.
2. **Disjointness of live physical intervals:** Any two live allocations in
   `[consumerCursor, writeCursor)` occupy disjoint physical byte intervals in
   `[0, capacity)`.
3. **Cached-consumer refinement:** `tryAllocateCached` with any stale local
   `cachedConsumer <= liveConsumer` MUST accept a subset of requests accepted
   by `tryAllocate` with `liveConsumer`, returning the exact same
   `(cursor, physOffset, nextCursor)` whenever accepted.
4. **Dual-path consumer tracker monotonicity and deferral safety:** In
   `SharedUploadRingConsumerTracker`, `publishedCursor_` is monotonically
   non-decreasing, MUST NOT advance past any noted deferred GPU upload whose
   completion has not yet been recorded (`done < noted -> publishedCursor <=
   done`), and MUST catch up to `max(done, pendingNonDeferred)` once all noted
   deferred uploads complete (`done >= noted`).

---

### 10.4 UMA Constant and UP Ring

Traceability: `src/d3d9/wire/d3d9_uma_const_ring.hpp` (`UmaConstRingAllocator`,
`UmaUpLayout`, `umaUpLayout`, `shouldPromoteStaticUmaBank`, `umaBankForReg`,
`umaBankStartReg`, `umaBankRegCount`, `umaBankValid`),
`include/dxmt9/device_c.h` (`D9CSharedConstRingHeader`),
`specs/verification/tla/UmaConstRingDirectBind.tla`,
`specs/verification/tla/UmaSliceOverrideAndRingFlush.tla`,
`specs/verification/tla/ConstRingCrossCbRetentionAndPresentPacing.tla`.

**R-VERIF-10.5 (UMA Constant and UP Ring proofs)** For any valid power-of-two
capacity `capacity >= 4096` (`2^k`, multiple of `kUmaConstRingAlign = 256`):

1. **256-byte aligned no-straddle allocation:** Every accepted allocation from
   `UmaConstRingAllocator::tryAllocate` satisfies `cursor % 256 = 0`,
   `physOffset = cursor % capacity`, `physOffset + alignedBytes <= capacity`,
   and `(cursor + alignedBytes) - gpuCompletedCursor <= capacity`.
2. **GPU waterline physical non-overlap:** No accepted allocation overwrites
   any physical byte belonging to an active slice in
   `[gpuCompletedCursor, writeCursor)`.
3. **UP layout and liveness soundness:** For every `vertexBytes > 0`,
   `umaUpLayout` produces a 16-byte-aligned `indexOffset >= vertexBytes` and a
   256-byte-aligned `span >= indexOffset + indexBytes`; whenever
   `UmaUpLayout::live(cursor, capacity, completed, published)` holds, the
   physical slice `[cursor % capacity, cursor % capacity + span)` fits in
   `[0, capacity)` and lies strictly inside `[completed, published]`.
4. **Constant bank partition bijection:** For VS (`stage = 0`, `reg < 256`) and
   PS (`stage = 1`, `reg < 224`), `umaBankForReg` maps every register to a
   valid bank `b < umaBankCount(stage)` such that `umaBankStartReg(stage, b) <=
   reg < umaBankStartReg(stage, b) + umaBankRegCount(stage, b)`, and distinct
   banks cover pairwise disjoint register intervals whose union equals the full
   stage register file.
5. **Anti-deadlock static-bank promotion:** `shouldPromoteStaticUmaBank`
   triggers whenever `highWaterCursor - bankCursor >= capacity / 4`, bounding
   the maximum ring fraction pinnable by an idle static bank strictly below
   `capacity` so `gpuCompletedCursor` can always advance.

---

### 10.5 Metal Backend Bump Ring Policy and Reuse Buckets

Traceability: `src/dxmt9/metal/dxmt9_bump_ring_policy.hpp`
(`alignUpPow2Checked`, `findFreeAlignedOffset`,
`computeNextRingSegmentCapacity`, `shouldPoolCompletedRingSegment`,
`isPooledSegmentExpired`), `src/dxmt9/metal/dxmt9_direct_metal_backend_internal.hpp`
(`SharedBumpRingState::noteReusedSlice`),
`specs/verification/tla/DirectDynamicSlabRingAndConstBuckets.tla`.

**R-VERIF-10.6 (Metal Bump Ring Policy proofs)** For arbitrary capacities,
power-of-two alignments, payload/tail sizes, and finite lists of
`BumpRingSpan`:

1. **`findFreeAlignedOffset` soundness and minimality:** Whenever
   `findFreeAlignedOffset` returns `Some(off)`, `off >= startOffset`,
   `off % align = 0`, `off + requiredTail <= capacity`, and
   `[off, off + payloadBytes)` is disjoint from every non-empty span in
   `protectedSpans`. Whenever it returns `None`, no aligned offset in
   `[startOffset, capacity]` satisfies both bounds and disjointness.
2. **Bounded growth cap:** `computeNextRingSegmentCapacity` ALWAYS returns
   `cap >= requiredTail`, caps regular allocations (`requiredTail <=
   effectiveMax`) to `cap <= effectiveMax`, and returns a 64 KiB-aligned
   capacity for oversized single allocations (`requiredTail > effectiveMax`).
3. **Pool retention and TTL monotonicity:** `shouldPoolCompletedRingSegment`
   rejects undersized obsolete segments and never exceeds `maxPoolSize`;
   `isPooledSegmentExpired` holds iff `completedSeq > retiredSeq +
   idleTtlSeqs`.
4. **Disjoint reuse-bucket containment:** In `SharedBumpRingState::noteReusedSlice`
   (up to 8 buckets), every noted slice `[begin, end)` is contained in at least
   one retained bucket after coalescing or fallback merge, so GPU-visible
   reused ranges are never dropped from hazard protection.

---

### 10.6 Dynamic Buffer Rename and Packed Direct Ring

Traceability: `src/dxmt9/resources/dxmt9_buffer_rename_ring.hpp`
(`selectDiscardRenameSlot`, `canCoalesceStagedRange`,
`requiresChunkSealBeforeStagedLock`, `computePackedDirectRingLayout`,
`planDirectRing`),
`specs/verification/tla/DynamicBufferStagedRingRefinement.tla`,
`specs/verification/tla/PackedSuballocTrimAndUploadCursor.tla`,
`specs/verification/tla/ZeroCopyUmaRingAndRename.tla`.

**R-VERIF-10.7 (Dynamic Buffer Rename and Packed Direct Ring proofs)**

1. **GPU and replay-residency slot safety:** `selectDiscardRenameSlot` returns
   `ActiveIdle` or `ReusedIdle` at index `i` ONLY when `i < slots.size()`,
   `slots[i].lastUsedSeqId <= completedSeqId`, and `!slots[i].replayResident`;
   it returns `Fresh` at `slots.size()` iff no existing slot is eligible.
2. **Staged range coalescing soundness:** `canCoalesceStagedRange` returns
   `false` for any `DISCARD` upload (`(nextFlags & 1) != 0`), and returns
   `true` ONLY when object identity, generation, destination contiguity
   (`prevDstOff + prevSize = nextDstOff`), and source contiguity
   (`prevSrcOff + prevSize = nextSrcOff`) all match.
3. **Chunk-seal ordering:** `requiresChunkSealBeforeStagedLock` returns `true`
   iff a `DISCARD` lock targets a logical buffer referenced in the currently
   open PE chunk.
4. **Packed Direct Ring non-overlapping layout:** Whenever
   `computePackedDirectRingLayout` or `planDirectRing` succeeds with `slabs >=
   2`, every slab `k < slabs` has 256-byte-aligned offset `k * subStride`,
   distinct slabs `[k * subStride, k * subStride + descSize)` are pairwise
   disjoint, `slabs * subStride <= totalBackingBytes`, `totalBackingBytes` is a
   multiple of 16 KiB (`kPackedDirectRingPageBytes`), and `vaBytes <=
   available`.

---

### 10.7 Falsifiable Differential Binding and Exclusions

**R-VERIF-10.8 (Executable Lean oracle and Ephyra falsification loop)**

1. The Lean 4 proof package MUST expose a deterministic executable oracle
   (`dxmt9-ring-lean-oracle`) implementing the exact proved transition and
   policy functions for all five ring families.
2. Native C++ property tests and an Ephyra exploratory fuzz adapter
   (`tests/ephyra/ring_proof_abi.{h,cpp}`, registered in
   `tests/ephyra/MANIFEST.toml`) MUST drive both the production C++ ring code
   and the Lean executable oracle on identical generated and adversarial traces
   (including wrap boundaries, full-ring saturation, out-of-order deferred
   completions, fail-stop injection, unaligned/oversized spans, and multi-slot
   rename pressure).
3. Any discrepancy between C++ output and the proved Lean oracle MUST fail
   immediately, emit a deterministic replay seed, and be reduced into a
   permanent native regression case (`R-VERIF-8.13`).

**R-VERIF-10.9 (Explicit proof exclusions and promotion gate)** Every ring
verification artifact MUST state its exclusions explicitly. Lean 4 proofs,
bounded TLA+ models, and Ephyra differential campaigns DO NOT prove:

- ARM64/x86 hardware weak-memory reordering of C++ `std::atomic` / `__atomic_*`
  operations (covered separately by TLA+ concurrency protocols and TSAN/stress
  tests);
- Wine PE/unix virtual-memory mapping faults, Rosetta/FEX translation bugs, or
  OS futex/condvar scheduling fairness;
- Metal 4 driver semantics, GPU shader execution, or rendered pixels (covered
  separately by `dxmt9-direct-wire-metal-oracle-spec`,
  `dxmt9-pass-lowering-differential-oracle-spec`, and supervised wild runs per
  `R-VERIF-1.7`–`1.8`).
