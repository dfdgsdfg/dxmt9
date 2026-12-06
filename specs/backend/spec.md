---
type: "Spec"
title: "Backend Specification"
description: "Single-architecture wire-to-Metal execution and shared ownership."
tags: [specs, backend, spec]
---

# Backend Specification

## Execution architecture

[DirectWireEncode](direct-wire-encode/spec.md) is the sole backend architecture.
The serial final-slot, replay-offload, FrameGraph, RenderTape, CPU-ready,
EncodeSession and parallel-pass providers are retired, not fallback modes.
Single-architecture cutover remains in progress; source deletion and T17/T18
Wine correctness/performance qualification are separate gates.

```mermaid
flowchart LR
  PE[PE state and V2 recorder] --> Bridge[winemetal bridge]
  Bridge --> Ingress[Validate / own bytes / capture backing leases]
  Ingress --> FIFO[Bounded chunk + mutation FIFO]
  FIFO --> Encode[Encode thread: state deltas / clear / hazards / Metal]
  Encode --> GPU[Metal tail completion]
  GPU --> Finish[Sequence waterlines / reclaim]
```

## Ownership and data boundaries

| Owner | Responsibility |
|---|---|
| PE D3D9 | COM validation, getters, state blocks and pointer-free V2 recording |
| PE bridge | ABI marshalling only; no Metal or Objective-C ownership |
| Unix ingress | Complete bounds/handle validation, owned wire copy, concrete backing capture and retained leases |
| Queue | FIFO admission, monotonic sequences, bounded residency and one drain fence |
| Encode thread | Persistent flat state, dirty domains, constant uploads, lazy pass transitions, shaders/PSO/DSS and Metal calls |
| Presenter | Drawable acquisition, layer policy and tail Present |
| GPU/Finish | Ordered completion and safe resource/backing/slab reclamation |

Borrowed PE memory must not escape ingress. Raw wire slabs may recycle only
after decoding stops reading; resource leases remain completion-owned.
Managed mutations and chunks share FIFO order so later draws observe unlock bytes.
The bridge ABI is unchanged and PE/unix generated tables still build in lockstep.

## Runtime ordering and failures

Ingress rejects malformed/stale input before queue publication and releases local
retention on rejection. Admission waits only on bounded capacity and wakes on
completion, stop or failure. Encode applies records once in wire order, uses exact
canonical attachment aliases, re-emits all required state after encoder reopen,
and flushes pending clears at incompatible boundaries.

Only tail completion advances logical chunk/Present waterlines. A failure after
prefix submission must drain that same-queue prefix before lease release, poison
admission and wake waiters; it must never retry effects or report inline success.
Reset/shutdown drain the FIFO and GPU before mutating worker-owned state.

## Shared contracts and verification

- [Backend requirements](requirements.md): translation, shaders, PSO caches,
  resources, presentation, multisampling and Wine boundary contracts.
- [Surface operations](surface-ops/spec.md): copy/fill/scale/readback semantics.
- [Lock-scope refinement](lock-scope-refinement.md): retained preparation,
  captured-backing stamps and upload synchronization; retained as a bounded
  synchronization contract, not an alternative execution architecture.
- [Verification suite](../verification/spec.md): active TLA+ inventory and its scope.
- [DirectWireEncode gaps](direct-wire-encode/gap.md): native/GPU qualification and
  the next T17 wild correctness / T18 observer-off performance gates.

No bounded formal model alone proves shader ABI bytes, Metal behavior, pixels,
C++ memory ordering or end-to-end performance.
