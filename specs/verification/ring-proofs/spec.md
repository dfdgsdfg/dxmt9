---
type: "Spec"
title: "Ring Proofs Verification Specification"
description: "Architecture, Lean 4 theorem inventory, TLA+ correspondence, and falsifiable C++/Ephyra differential oracle design for all dxmt9 ring subsystems."
tags: [specs, verification, ring-proofs, lean4, tla, ephyra, spec]
---

# Ring Proofs Verification Specification

## Overview

This specification defines how dxmt9 binds unbounded Lean 4 mathematical proofs,
bounded TLA+ concurrency models, deterministic C++ property tests, and Ephyra
exploratory fuzzing into a falsifiable verification envelope covering all five
production ring families:

1. **Shared Command Ring** (`D9CSharedCommandRingHeader` / `DirectEncodeQueue`)
2. **Shared Upload Ring** (`SharedUploadRingAllocator` / `SharedUploadRingConsumerTracker`)
3. **UMA Constant & UP Ring** (`UmaConstRingAllocator` / `UmaUpLayout` / bank partition)
4. **Metal Backend Bump Ring Policy** (`dxmt9_bump_ring_policy.hpp` / `SharedBumpRingState`)
5. **Dynamic Buffer Rename & Packed Direct Ring** (`dxmt9_buffer_rename_ring.hpp`)

Normative contracts live in [requirements.md](requirements.md)
(`R-VERIF-10.1`–`10.9`). Active implementation and evidence shortfalls live in
[gap.md](gap.md). Parent verification policy lives in
[../requirements.md](../requirements.md) and [../spec.md](../spec.md).

---

## Context & Boundaries

The ring layer sits across the Wine PE/unix/Metal 4 boundary. PE producers write
into cache-line-isolated shared memory or direct-mapped Metal rings; Unix
ingress and the Encode worker validate, consume, and sub-allocate; GPU
completion advances retirement waterlines.

```mermaid
flowchart LR
  subgraph Proof["Proof & Oracle Layer (Dev/Test Only)"]
    LEAN["Lean 4 Proofs<br/>specs/verification/lean/<br/>(Unbounded Arithmetic & Refinement)"]
    ORACLE["Executable Lean Oracle<br/>dxmt9-ring-lean-oracle"]
    TLA["TLA+ / TLC Suite<br/>specs/verification/tla/<br/>(Bounded Concurrency & Liveness)"]
  end

  subgraph Falsify["Falsification & Binding Layer"]
    PROP["Native C++ Property Specs<br/>tests/native/{metal,resources}/"]
    EPHYRA["Ephyra Seeded & Cost Search<br/>tests/ephyra/ring_proof_abi.{h,cpp}"]
  end

  subgraph Prod["Production Ring Implementations"]
    CMD["Shared Command Ring<br/>device_c.h + recorder + ingress + queue"]
    UPL["Shared Upload Ring<br/>d3d9_shared_upload_ring.hpp"]
    UMA["UMA Const & UP Ring<br/>d3d9_uma_const_ring.hpp"]
    BUMP["Metal Bump Ring Policy<br/>dxmt9_bump_ring_policy.hpp + rings.mm"]
    REN["Buffer Rename & Direct Ring<br/>dxmt9_buffer_rename_ring.hpp"]
  end

  LEAN -->|"compiles proved step fns"| ORACLE
  LEAN -.->|"shared state vocabulary"| TLA
  ORACLE <-->|"step-by-step differential check"| PROP
  ORACLE <-->|"exploratory mutation & reduction"| EPHYRA
  PROP -->|"direct C++ header/ABI calls"| Prod
  EPHYRA -->|"C ABI adapter calls"| Prod
```

**Hard boundary constraints:**
- `specs/verification/lean/` is strictly dev/test-only (`R-VERIF-10.2`). Neither
  Lean artifacts nor Ephyra adapters enter `d3d9.dll`, `winemetal_dxmt9.dll`,
  or `winemetal_dxmt9.so`.
- Production C++ ring logic remains pure, header-accessible, and POD-compatible
  so PE/unix code and native differential harnesses execute the exact same
  functions without duplicating policy logic (`R-VERIF-1.6`).

---

## Constraints & Solution Strategy

### Why Four Layers Instead of One

- **TLC alone** checks concurrent interleavings, Dekker wakeups, and weak-fair
  liveness over small finite bounds (e.g., `NumSlots = 2`, `MaxSeq = 4`), but
  cannot prove wrap arithmetic, alignment, bank partition bijections, or
  disjoint span search for arbitrary `capacity = 2^k` and arbitrary trace length
  `n : Nat`.
- **Lean 4 alone** proves universal properties (`∀ cap n ...`) with zero
  state-space explosion, but a Lean proof only proves facts about its own model;
  without differential execution against C++, a silent C++ typo (overflow,
  off-by-one wrap, missing guard) can diverge from the theorem.
- **Property tests + Ephyra** turn the Lean model into a **falsifiable
  specification**: randomized and coverage/boundary-guided mutations execute
  both the production C++ functions and the compiled Lean oracle on identical
  traces, surfacing any model-to-code divergence as a minimal replayable seed.
- **Metal GPU oracles & wild runs** remain mandatory downstream evidence for
  concrete bytes, Metal 4 driver behavior, and rendered pixels (`R-VERIF-1.7`,
  `R-VERIF-10.9`).

### Lean 4 Engineering Constraints

- **Zero external Lean packages:** Use Lean 4 core (`Init`/`Std`) only. Avoid
  `Mathlib` so `lake build` completes in seconds and stays offline-reproducible.
- **Zero trust escape hatches:** Every module is checked by an axiom-audit
  target that runs `#print axioms` on every exported theorem and fails on
  `sorryAx` or any non-core axiom (`R-VERIF-10.2`).
- **Dual-use definitions:** Ring transition and predicate functions in Lean 4
  are written as total computable functions (`def`) using `Nat`/`UInt32`/`UInt64`
  semantics so the exact same definitions that appear in proved theorems compile
  directly into `dxmt9-ring-lean-oracle`.

---

## Building Blocks

### Lean 4 Package Layout (`specs/verification/lean/`)

| Module | Production C++ Owner | Core Proved Theorems | Requirement |
|---|---|---|---|
| `Dxmt9Rings/CommandRing.lean` | `include/dxmt9/device_c.h` (`D9CSharedCommandRingHeader`), `src/d3d9/pe/d3d9_pe_device_recorder.cpp`, `src/d3d9/provider/device_c_direct_wire_ingress.cpp`, `src/dxmt9/metal/dxmt9_direct_encode_queue.cpp` | `inv_preserved`, `no_overwrite_live_slot`, `fifo_refinement`, `failstop_absorbing`, `slot_index_unique_in_window` | `R-VERIF-10.3` |
| `Dxmt9Rings/UploadRing.lean` | `src/d3d9/wire/d3d9_shared_upload_ring.hpp` (`SharedUploadRingAllocator`, `SharedUploadRingConsumerTracker`) | `tryAllocate_no_straddle`, `tryAllocate_live_bound`, `live_intervals_disjoint`, `tryAllocateCached_refines`, `tracker_no_advance_past_deferred`, `tracker_catchup_when_drained` | `R-VERIF-10.4` |
| `Dxmt9Rings/UmaConstRing.lean` | `src/d3d9/wire/d3d9_uma_const_ring.hpp` (`UmaConstRingAllocator`, `UmaUpLayout`, `umaUpLayout`, `shouldPromoteStaticUmaBank`, `umaBankForReg`) | `umaAlloc_aligned_no_straddle`, `umaAlloc_waterline_safe`, `umaUpLayout_fits_live_sound`, `bank_partition_complete_disjoint`, `static_bank_promotion_bounds_pin` | `R-VERIF-10.5` |
| `Dxmt9Rings/BumpRingPolicy.lean` | `src/dxmt9/metal/dxmt9_bump_ring_policy.hpp`, `src/dxmt9/metal/dxmt9_direct_metal_backend_internal.hpp` (`SharedBumpRingState::noteReusedSlice`) | `findFreeAlignedOffset_sound`, `findFreeAlignedOffset_minimal_complete`, `nextSegmentCapacity_bounded`, `pool_policy_safe`, `reused_bucket_contains_all_noted` | `R-VERIF-10.6` |
| `Dxmt9Rings/RenameRing.lean` | `src/dxmt9/resources/dxmt9_buffer_rename_ring.hpp` (`selectDiscardRenameSlot`, `canCoalesceStagedRange`, `requiresChunkSealBeforeStagedLock`, `computePackedDirectRingLayout`, `planDirectRing`) | `selectDiscard_never_reuses_inflight_or_resident`, `selectDiscard_fresh_iff_all_busy`, `coalesce_rejects_discard_and_preserves_contiguity`, `packed_layout_disjoint_page_aligned`, `planDirectRing_within_va_budget` | `R-VERIF-10.7` |
| `Dxmt9Rings/OracleMain.lean` | Executable CLI (`dxmt9-ring-lean-oracle`) | Batch NDJSON/line-protocol evaluator invoking the exact proved `def`s above for differential checking against C++ | `R-VERIF-10.8` |
| `Dxmt9Rings/AxiomAudit.lean` | Proof hygiene gate | `#print axioms` checks for every exported theorem; verified by `scripts/check/verify_lean_rings.sh` | `R-VERIF-10.2` |

### TLA+ Concurrency & Liveness Correspondence (`specs/verification/tla/`)

Existing TLA+ specs remain the concurrent interleaving and liveness authority;
Lean 4 extends them from bounded instances to arbitrary capacities and lengths:

| Ring Family | Existing TLA+ Models | Concurrency / Liveness Obligations Owned by TLA+ |
|---|---|---|
| Shared Command Ring | `SharedCommandRing.tla`, `SharedCommandRingDoorbell.tla`, `ChunkSharedHandlesAndRingCacheLine.tla`, `SharedRingPresentPacingAndLazyArena.tla` | Multi-thread publish/ingest/decode interleaving, Dekker 3-phase sleep handshake (`NoLostWakeup`, `NoLostFlushWakeup`), barrier ordering (`NoBarrierBypass`), present pacing |
| Shared Upload Ring | `SharedUploadRing.tla`, `SharedUploadRingConsumerTracker.tla`, `DirectRingPayloadAndUploadCommit.tla`, `SurfaceUploadRing.tla` | Encode-thread vs GPU-completion `seq_cst` ordering (`pendingNonDeferred_` vs `maxNotedDeferred_`), deferred release progress |
| UMA Const & UP Ring | `UmaConstRingDirectBind.tla`, `UmaSliceOverrideAndRingFlush.tla`, `UmaTextureUploadAndDynamicStream.tla`, `ConstRingCrossCbRetentionAndPresentPacing.tla` | Cross-CB retention waterlines, slice override flush ordering, static-bank promotion under concurrent GPU retirement |
| Metal Bump Ring Policy | `DirectDynamicSlabRingAndConstBuckets.tla`, `DualMaskConstUploadAndHazardRetirement.tla` | Multi-CB bucket retirement and segment pool reuse across GPU completion |
| Buffer Rename & Direct Ring | `DynamicBufferStagedRingRefinement.tla`, `PackedSuballocTrimAndUploadCursor.tla`, `ZeroCopyUmaRingAndRename.tla` | Multi-frame DISCARD rotation, replay-resident pinning, and staged-upload cursor trim ordering |

### C++ Differential & Ephyra Falsification Layer

- **Native differential property specs** (`tests/native/metal/` and
  `tests/native/resources/`): extend existing ring specs or add a unified
  differential runner (`dxmt9-ring-lean-differential-spec`) that feeds curated
  boundary matrices plus seeded PRNG traces to both production C++ ring
  functions and `dxmt9-ring-lean-oracle`, asserting bit-exact equality on every
  step.
- **Ephyra exploratory adapter** (`tests/ephyra/ring_proof_abi.{h,cpp}`,
  registered in `tests/ephyra/MANIFEST.toml`): exposes a flat POD C ABI
  stepping all five ring state machines so Rust Ephyra drivers can mutate
  action sequences, wrap boundaries, adversarial span lists, and concurrent
  completion orders, minimize any divergence against the Lean/reference oracle,
  and persist replayable seeds under `tests/ephyra/seeds/`.

---

## Runtime Behavior

### Verification & Falsification Loop

```mermaid
sequenceDiagram
  participant Dev as Author / CI
  participant Lean as Lean 4 (lake build + AxiomAudit)
  participant TLA as TLC (verify_tla.sh)
  participant Diff as Native C++ Differential Spec
  participant Eph as Ephyra Exploratory Campaign
  participant Prod as Production C++ Ring Headers

  Dev->>Lean: Build & prove all 5 ring modules
  Lean-->>Dev: Zero sorry, core axioms only, emit dxmt9-ring-lean-oracle
  Dev->>TLA: Check safety, liveness & negative controls
  TLA-->>Dev: All positive pass, all negative fail at named predicate
  Dev->>Diff: Replay boundary & seeded traces
  Diff->>Prod: Execute C++ ring step(s)
  Diff->>Lean: Execute dxmt9-ring-lean-oracle on same trace
  Diff-->>Dev: Assert bit-exact output & state parity
  Dev->>Eph: Mutate adversarial sequences (wrap, full, fail-stop, spans)
  Eph->>Prod: Step via ring_proof_abi
  Eph->>Lean: Check against proved reference transitions
  alt Divergence found
    Eph-->>Dev: Minimize counterexample seed -> graduate to native regression
  else Clean campaign
    Eph-->>Dev: Emit campaign receipt (seed, coverage, revision)
  end
```

### Shared Command Ring Slot Lifecycle (Proved State Machine)

```mermaid
stateDiagram-v2
  [*] --> Free
  Free --> Published: PePublish(seq = producerSeq + 1, idx = producerSeq % N)\n[failStop == 0, producerSeq - completedSeq < N]
  Published --> Ingested: UnixAdopt(idx = consumerSeq % N)\n[slot.seqToken == consumerSeq + 1]
  Published --> Free: UnixRejectRollback\n[validation failed before enqueue -> failStop = 1]
  Ingested --> Free: WorkerFinishDecode\n[slot.seqToken == activeToken, completedSeq advances]
```

---

## Verification

| Requirement | Lean 4 Theorem / Target | TLA+ Model | Native / Ephyra Binding |
|---|---|---|---|
| `R-VERIF-10.1` | Four-layer envelope documented and enforced | All ring `.tla` + `.cfg` entries in `scripts/check/verify_tla.sh` | `dxmt9-ring-lean-differential-spec`, `tests/ephyra/MANIFEST.toml` |
| `R-VERIF-10.2` | `dxmt9-verify-lean-rings` (`lake build` + `AxiomAudit.lean`, zero `Mathlib`, zero `sorry`) | N/A | `scripts/check/verify_lean_rings.sh` (exit `77` if `lean` absent) |
| `R-VERIF-10.3` | `Dxmt9Rings/CommandRing.lean` (`no_overwrite_live_slot`, `fifo_refinement`, `failstop_absorbing`) | `SharedCommandRing.tla`, `SharedCommandRingDoorbell.tla`, `SharedRingPresentPacingAndLazyArena.tla` | `dxmt9-shared-command-ring-prop-spec` + `ring_proof_abi` |
| `R-VERIF-10.4` | `Dxmt9Rings/UploadRing.lean` (`tryAllocate_no_straddle`, `live_intervals_disjoint`, `tryAllocateCached_refines`, `tracker_no_advance_past_deferred`) | `SharedUploadRing.tla`, `SharedUploadRingConsumerTracker.tla`, `DirectRingPayloadAndUploadCommit.tla` | `dxmt9-shared-upload-ring-prop-spec`, `dxmt9-surface-upload-ring-prop-spec` + `ring_proof_abi` |
| `R-VERIF-10.5` | `Dxmt9Rings/UmaConstRing.lean` (`umaAlloc_aligned_no_straddle`, `umaAlloc_waterline_safe`, `umaUpLayout_fits_live_sound`, `bank_partition_complete_disjoint`, `static_bank_promotion_bounds_pin`) | `UmaConstRingDirectBind.tla`, `UmaSliceOverrideAndRingFlush.tla`, `ConstRingCrossCbRetentionAndPresentPacing.tla` | `dxmt9-pe-const-cut-and-uma-ring-prop-spec`, `dxmt9-zero-copy-uma-ring-prop-spec` + `ring_proof_abi` |
| `R-VERIF-10.6` | `Dxmt9Rings/BumpRingPolicy.lean` (`findFreeAlignedOffset_sound`, `findFreeAlignedOffset_minimal_complete`, `nextSegmentCapacity_bounded`, `reused_bucket_contains_all_noted`) | `DirectDynamicSlabRingAndConstBuckets.tla`, `DualMaskConstUploadAndHazardRetirement.tla` | `dxmt9-bump-ring-policy-prop-spec`, `dxmt9-phase123-fundamental-opt-prop-spec` + `ring_proof_abi` |
| `R-VERIF-10.7` | `Dxmt9Rings/RenameRing.lean` (`selectDiscard_never_reuses_inflight_or_resident`, `coalesce_rejects_discard_and_preserves_contiguity`, `packed_layout_disjoint_page_aligned`, `planDirectRing_within_va_budget`) | `DynamicBufferStagedRingRefinement.tla`, `PackedSuballocTrimAndUploadCursor.tla`, `ZeroCopyUmaRingAndRename.tla` | `dxmt9-packed-ring-trim-upload-cursor-prop-spec`, `tests/ephyra/buffer_rename_ring_abi.cpp` + `ring_proof_abi` |
| `R-VERIF-10.8` | `Dxmt9Rings/OracleMain.lean` (`dxmt9-ring-lean-oracle`) | Counterexample traces cross-checked with ring vocabulary | `dxmt9-ring-lean-differential-spec` + Ephyra `ring-proofs` campaign |
| `R-VERIF-10.9` | Exclusion table in each proof module header | Bounded domain documented in each `.cfg` | Metal 4 GPU oracles (`dxmt9-direct-wire-metal-oracle-spec`, `dxmt9-pass-lowering-differential-oracle-spec`) + TSAN/wild runs |

---

## Trade-offs / Pros & Cons

#### Approach: Pure Lean 4 (`Init`/`Std`) + Executable Differential Oracle vs. C++ Extraction / Mathlib

- **Pros:** Fast offline `lake build` (seconds, zero external package tree); exact same proved `def`s execute as the differential oracle (`dxmt9-ring-lean-oracle`); zero runtime binary coupling; directly falsifiable against production C++ via native property specs and Ephyra.
- **Cons:** Does not formally verify the C++ compiler's codegen or C++ `std::atomic` memory-order lowering (those remain verified by differential testing, TLA+, TSAN, and GPU oracles).
- **Considered alternatives:**
  - *Full C++ verification (e.g., VeriFast/VST/Frama-C over ObjC++/C++23):* rejected because C++23 + Objective-C++ + Metal 4 headers cannot be ingested cleanly without brittle stubs and high maintenance overhead.
  - *Lean 4 + `Mathlib`:* rejected because `Mathlib` adds gigabytes of cache/build latency for arithmetic that `Nat`/`UInt64`/`omega` in Lean 4 core already discharges natively.
  - *Lean-to-C code extraction replacing hand-written C++ headers:* rejected because PE (`i686`/`x86_64` llvm-mingw) and unix hot paths require `constexpr` POD headers with exact cache-line layout and zero Lean runtime dependencies.
- **Why this won:** Pure Lean 4 core proofs paired with a compiled differential oracle and Ephyra fuzzing close the unbounded-arithmetic gap at minimal maintenance cost while preserving strict PE/unix/Metal build boundaries.
