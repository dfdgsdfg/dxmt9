---
type: "Spec Gap"
title: "Backend Gaps"
description: "Metal 4 DirectWireEncode over Shared-Ring qualification evidence and remaining backend gaps."
tags: [specs, backend, shared-ring, gap]
---

# Backend Gaps

Metal 4 DirectWireEncode over the persistent Shared-Ring architecture is the
sole backend execution architecture (`R-BACK-45.1`–`R-BACK-45.18`).

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Metal 4 DirectWireEncode & Three-Ring Shared Transport | implemented (qualification partial) | [DirectWireEncode contract](direct-wire-encode/spec.md): persistent `SharedCommandRing` / `SharedUploadRing` / `SharedQueryTable` with SPSC doorbell & TOCTOU validation | Expand wild multi-title Wine qualification beyond S.T.A.L.K.E.R. CoP / 3DMark05 / SFIV | `R-BACK-45.1`–`45.18` |
| Pass lowering (`Conservative` / `TBDR`) | partial | [Pass lowering gaps](pass-lowering/gap.md): elision, `ChunkPassDag`, `Memoryless`, `CbHazardTracker`, and `planShadowPassHoist` active + TLA+-verified; Metal 4 subpass fusion planners/TLA+ present | Wire Metal 4 subpass fusion into `DirectMetalEncoder`, expose deterministic `Conservative` vs `TBDR` selector, and add differential GPU oracle + matched A/B benchmarks | `R-BACK-46.1`–`46.9` |
| Metal 4 runtime (`MTL4*`) | implemented (lock refinement pending) | [Metal 4 gaps](metal4/gap.md): `MTL4CommandQueue`, allocator ring, `MTL4ArgumentTable`, split `MTLResidencySet`, global `Untracked` + explicit barriers, `SerializerGate` + rolling `.delta.0..3`, and `MTL4CounterHeap` active | Reduce coarse mutexes inside `ResidencySetTracker` and `Metal4Context` on encode/submit hot paths | `R-BACK-47.1`–`47.9` |
| Zero-copy UMA, dynamic rename & lock-free lifetime | partial | [Memory & lifetime gaps](memory-lifetime/gap.md): `SharedUploadRing` (100% zero-copy hit rate on CoP), UMA dynamic rename slabs, and `DenseDeviceSlotTable` for shaders/decls/queries active | Migrate remaining hot-path handle lookups (`HandleArena`, `DirectWireWarmPinCache`, `CommandQueue` locks) to fully lock-free dense-table/waterline paths and retire legacy shadow-copy uploads | `R-BACK-48.1`–`48.9` |
| Formal/native evidence | implemented (bounded) | Active 274-config TLA+ suite (`78` safety + `4` progress + `192` counterexamples) and native property/oracle tests pass; see [verification gaps](../verification/gap.md) | Maintain model/code binding on any future ring/TBDR/fence changes | `R-VERIF-1.5`–`1.6`, `R-BACK-45.14` |
| GPU/Wine qualification | partial | [DirectWireEncode evidence tracker](direct-wire-encode/gap.md) | Broaden supervised Wine wild correctness and matched observer-off benchmark coverage | `R-BACK-45.14`, `R-VERIF-1.7`–`1.8` |
| Surface operations | partial | [Surface operation contracts](surface-ops/requirements.md) | Keep deterministic copy/fill/scale/readback and multisample oracle coverage | `R-BACK-9.1`–`9.6` |
| Synchronization | partial | [Lock-scope refinement](lock-scope/spec.md) ([requirements](lock-scope/requirements.md)) and active bounded model | Arbitrary multithreading, driver/allocator effects, and statistical tail-latency qualification remain separate | `R-BACK-SYNC-1`–`5` |
| Tile FFP | partial, correctness blocked | Prior single-draw equality does not prove coverage/prior-colour preservation | Partial-rectangle, alpha rejection, and untouched-pixel GPU oracles; not a replacement architecture | `R-BACK-13.7`–`13.8` |
