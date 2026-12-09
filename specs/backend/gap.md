---
type: "Spec Gap"
title: "Backend Gaps"
description: "DirectWireEncode over Shared-Ring Flat Opcode Stream migration and remaining qualification evidence."
tags: [specs, backend, shared-ring, gap]
---

# Backend Gaps

DirectWireEncode over the Shared-Ring Flat Opcode Stream is the sole target
backend execution architecture (`R-BACK-45.1`–`R-BACK-45.18`).
`D9CCommandChunkSegmentedTransportV1` remains only as a temporary negotiated
migration baseline under `D9CCommandChunkNegotiation`.

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Execution architecture (Shared-Ring DirectWireEncode) | partial (migration from `SegmentedTransportV1` open) | [DirectWireEncode contract](direct-wire-encode/spec.md); prior art in `docs/research/shared-ring-flat-opcode-stream.md`; `SegmentedTransportV1` baseline wired | Implement `SharedRingV1` negotiation, Control Page, low-4GB Hot Ring (`OP_WRAP`), WoW64 Bulk Pool, conditional doorbell wake, stream-ordered lifecycle (`OP_BUFFER_REBIND`, `OP_RELEASE_OBJECT`, lock-free `GetData`), and copy-once TOCTOU reader | `R-BACK-45.1`–`45.7`, `R-BACK-45.15`–`45.18` |
| Formal/native evidence | partial | `DirectWireEncodeLifecycle.tla` / `DirectWireStateRefinement.tla` and `SegmentedTransportV1` predicates pass; see [verification gaps](../verification/gap.md) | Add `SharedRingTransport.tla` (`R-VERIF-2.26`), wraparound/TOCTOU-mutation/fuzz native tests, and model/code binding | `R-VERIF-1.5`–`1.6`, `R-VERIF-2.26`, `R-BACK-45.14` |
| GPU/Wine qualification | partial | [DirectWireEncode evidence tracker](direct-wire-encode/gap.md) | Complete deterministic GPU parity, supervised Wine wild correctness, and matched observer-off ABBA + B1–B3 boundary benchmarks | `R-BACK-45.14`, `R-VERIF-1.7`–`1.8` |
| Surface operations | partial | [Surface operation contracts](surface-ops/requirements.md) | Keep deterministic copy/fill/scale/readback and multisample oracle coverage | `R-BACK-9.1`–`9.6` |
| Synchronization | partial | [Lock-scope refinement](lock-scope-refinement.md) and active bounded model | Arbitrary multithreading, driver/allocator effects, and statistical CPU/tail-latency qualification remain separate | `R-BACK-SYNC-1`–`5` |
| Tile FFP | partial, correctness blocked | Prior single-draw equality does not prove coverage/prior-colour preservation | Partial-rectangle, alpha rejection, and untouched-pixel GPU oracles; not a replacement architecture | `R-BACK-13.7`–`13.8` |
