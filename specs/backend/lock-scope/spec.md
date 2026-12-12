---
type: "Spec"
title: "Lock-Scope Refinement Spec"
description: "Ownership, synchronization boundary, and verification mapping for bounded queue/arena lock-scope refinement."
tags: [specs, backend, lock-scope, spec]
---

# Lock-Scope Refinement Spec

Implements [requirements](requirements.md) (`R-BACK-SYNC-1`–`R-BACK-SYNC-5`).

## Ownership and Synchronization Boundary

Range-upload arena serialization, bounded captured-stamp batches and immutable
preparation are the sole runtime path. Safety, progress, lock work and tail latency remain
separate evidence dimensions; this is not a new rendering provider.

Under `R-VERIF-1.5`–`1.8` this is a stateful synchronization refinement, not a
pure byte-layout cleanup. The Unix device owns range admission, the resource
`Pool` owns arena mutation, and `CommandQueue` owns final sequence/publication.
The PE wire ABI, encoder policy and completion waterline protocol are unchanged.

- **Range upload (`R-BACK-SYNC-1`):** arena lock isolates DEFAULT+DYNAMIC range
  mutation without taking the queue scheduling mutex.
- **Captured-backing stamps (`R-BACK-SYNC-2`):** per-block bounded dedup (max 64,
  no allocation) flushed before any cross-boundary op, publication, or release.
- **Immutable preparation (`R-BACK-SYNC-3`):** stateless validation, extent
  computation, and pairwise state checks run before queue mutex acquisition,
  with stop/destination state revalidated under lock before final slot mutation.

## Non-Scope and Invariants

The conservative full-upload watermark read, complete off-slot reserve/copy/
commit, per-resource lock sharding, lock primitive replacement, and publication
mark suppression are outside this candidate. Existing `ProducerMarkReclaim`,
`BufferBackingVersioning`, `NoOverwriteByteRange` and queue lifecycle contracts
continue to apply.

## Verification Mapping

- **Formal model (`R-BACK-SYNC-4`):** `specs/verification/tla/LockScopeRefinement.tla`
  with negative configurations rejecting wrong backing collapse, missing flush,
  and stale destination effects.
- **Native tests:** production predicate correspondence tables, batch mutation,
  and contended-mutex range-upload checks (`specs/backend/gap.md`).
