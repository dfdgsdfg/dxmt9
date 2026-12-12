---
type: "Spec"
title: "Backend Specification"
description: "Single-architecture DirectWireEncode over Shared-Ring Flat Opcode Stream execution and shared ownership."
tags: [specs, backend, shared-ring, spec]
---

# Backend Specification

## Execution architecture

[DirectWireEncode](direct-wire-encode/spec.md) over a **Shared-Ring Flat Opcode
Stream** targeting Metal 4 (`MTL4CommandQueue`, `MTL4CommandBuffer`,
`MTL4RenderCommandEncoder`, `MTL4ArgumentTable`, `MTL4Compiler`, `MTL4Archive`,
and `MTLResidencySet`) is the sole backend execution architecture.

Prior art and design mapping are documented in
[`docs/research/shared-ring-flat-opcode-stream.md`](../../docs/research/shared-ring-flat-opcode-stream.md).

```mermaid
flowchart LR
  PE["PE state shadow + dirty-delta ring writer"] -->|"zero-copy write + atomic tail"| RING["Shared Control Page + Hot Opcode Ring + WoW64 Bulk Pool"]
  PE -.->|"conditional wine_unix_call doorbell"| ENC["Encode thread: copy-once validate + DirectEncodeState + Metal"]
  RING -->|"single-pass decode (reclaims head)"| ENC
  ENC -->|"Metal CBs + GPU waterline"| GPU["GPU / Finish: reclaim bulk pool & OP_RELEASE_OBJECT"]
```

## Ownership and data boundaries

| Owner | Responsibility |
|---|---|
| PE D3D9 | COM validation, getters, state blocks, dirty-delta filtering, and flat POD `RingPacketHeader` + payload writes |
| PE bridge | ABI marshalling only: negotiation, conditional doorbell wake, oversized fallback, hard sync drains, and WSI bootstrap |
| Shared Ring + Bulk Pool | Cache-line split 4 KiB Control Page (`tail` vs `head` / `consumerState` / `D9CSharedQueueProgress`), 2–4 MiB low-4GB Hot Opcode Ring (`OP_WRAP`), and 8–16 MiB WoW64 Bulk Transfer Pool |
| Encode thread | Copy-once TOCTOU validation, stream-ordered `OP_BUFFER_REBIND` / `OP_RELEASE_OBJECT`, persistent flat `DirectEncodeState`, dirty domains, lazy pass transitions, PSO/DSS, and Metal calls |
| Presenter | Drawable acquisition, layer policy, and tail Present |
| GPU/Finish | Ordered completion (`completedSeqId` / `presentCompletedSeqId`) and safe resource / bulk-pool / backing reclamation |

Shared ring bytes are writable by PE until `tail` advances and are copied once
into Encode-thread private scratch before validation and Metal encoding;
validation never trusts in-place ring bytes across a second read. Hot Opcode
Ring space (`head`) reclaims immediately on decode/copy; Bulk Transfer Pool
slots, deferred `OP_RELEASE_OBJECT` handles, and backing leases remain
completion-owned until `completedSeqId >= lastUsedSeqId`.

## Runtime ordering and failures

PE writes flat packets contiguously (emitting forward-only `OP_WRAP` when
trailing ring bytes are insufficient), publishes `tail` with release + seq_cst
fence ordering, and skips `wine_unix_call` whenever `consumerState == ACTIVE`.
The Encode thread spins briefly when empty, sets `consumerState = SLEEPING`,
and re-checks `tail` before blocking.

Any malformed header, integer overflow, invalid `OP_WRAP`, or stale handle
triggers terminal `DirectEncodeQueue::enterFailStop()` and publishes
`D9CSharedQueueProgress::failStopOrLost = 1` without executing Metal effects;
any failure after prefix sub-CB submission drains that same-queue prefix before
releasing leases, poisons admission, and wakes all waiters. `Reset`/shutdown
drain the ring/FIFO and GPU before mutating worker-owned state.

## Shared contracts and verification

- [Backend requirements](requirements.md): translation, command encoding, PSO
  caches, resources, presentation, multisampling, and Wine boundary contracts.
- [DirectWireEncode spec](direct-wire-encode/spec.md): detailed memory layout,
  `RingPacketHeader`, stream-ordered lifecycle, and opcode routing.
- [Pass lowering spec](pass-lowering/spec.md): dual-mode `Conservative`
  (oracle/fail-closed) vs `TBDR` (elision, `Memoryless`, hoist, Metal 4 subpass
  fusion) pass lowering over the single Metal 4 backend (`R-BACK-46.1`–`46.9`).
- [Surface operations](surface-ops/spec.md): copy/fill/scale/readback semantics.
- [Lock-scope refinement](lock-scope-refinement.md): bounded synchronization
  contract for texture/surface upload and lock scopes.
- [Verification suite](../verification/spec.md): active TLA+ inventory and its
  scope (`R-VERIF-2.26` tracks `SharedRingTransport.tla`).
- [DirectWireEncode gaps](direct-wire-encode/gap.md): shared-ring migration
  implementation, native TOCTOU/wrap tests, GPU oracle, and performance gates.

No bounded formal model alone proves shader ABI bytes, Metal behavior, pixels,
C++ memory ordering, or end-to-end performance.
