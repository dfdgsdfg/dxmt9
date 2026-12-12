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
| Pass lowering (`Conservative` / `TBDR`) | implemented | [Pass lowering gaps](pass-lowering/gap.md): deterministic `Conservative` vs `TBDR` selector (`DXMT9_PASS_LOWERING`), elision, `ChunkPassDag`, `Memoryless`, `CbHazardTracker`, pass-only island `planShadowPassHoist`, Store-Eliding & Store-Keeping multi-subpass fusion (`planMultiSubpassTbdrFusion`, PS 2D affine 1:1 coordinate lattice, 2,002 live CoP fusions), and 16-scene Metal 4 differential GPU oracle active + TLA+-verified | Expand wild multi-title A/B benchmarks (3DMark05/06, SFIV) and optional Direct AIR tile-input lowering | `R-BACK-46.1`–`46.9` |
| Metal 4 runtime (`MTL4*`) | implemented | [Metal 4 gaps](metal4/gap.md): `MTL4CommandQueue`, allocator ring, `MTL4ArgumentTable`, split-lock flat `MTLResidencySet` (`FlatEntryTable`), `HeapManager::mutex_` + `CommandQueue::completionMutex_`, POD `CommitCompletionCallback`/`UploadBytesCallback` + `CbCompletionPayloadPool`/`PrefixFailLatch` pool, GPU `MTLLoadActionClear` zero-init, flat/L0 hot encode caches (`localPsoCache_` included), global `Untracked` + explicit barriers, `SerializerGate` + rolling `.delta.0..3`, and `MTL4CounterHeap` active | Expand wild multi-title Metal 4 qualification (3DMark05/06, SFIV) and `MTL4CounterHeap` stage-boundary tracing events | `R-BACK-47.1`–`47.9` |
| Zero-copy UMA, dynamic rename & lock-free lifetime | implemented | [Memory & lifetime gaps](memory-lifetime/gap.md): `SharedUploadRing` (100% texture zero-copy on CoP, reusable ingress scratch), Zero-Copy UMA `D3DPOOL_MANAGED` buffers (lazy `core::Buffer::storage_`, direct `MTLBuffer.contents` / transient WoW64 remap), expanded `256 B..4 MiB` direct dynamic ring, non-epoch `NOOVERWRITE`, `DirectEncodeQueue` worker direct-handoff, and `DenseDeviceSlotTable` active | Expand wild multi-title coverage (3DMark05/06, SFIV) and retire remaining non-UMA fallback paths where unused | `R-BACK-48.1`–`48.9` |
| Formal/native evidence | implemented (bounded) | Active 287-config TLA+ suite (`80` safety + `4` progress + `203` counterexamples) and 259/259 native property/oracle tests pass; see [verification gaps](../verification/gap.md) | Maintain model/code binding on any future ring/TBDR/fence changes | `R-VERIF-1.5`–`1.6`, `R-BACK-45.14` |
| GPU/Wine qualification | partial | [DirectWireEncode evidence tracker](direct-wire-encode/gap.md) | Broaden supervised Wine wild correctness and matched observer-off benchmark coverage | `R-BACK-45.14`, `R-VERIF-1.7`–`1.8` |
| Surface operations | partial | [Surface operation contracts](surface-ops/requirements.md) | Keep deterministic copy/fill/scale/readback and multisample oracle coverage | `R-BACK-9.1`–`9.6` |
| Synchronization | partial | [Lock-scope refinement](lock-scope/spec.md) ([requirements](lock-scope/requirements.md)) and active bounded model | Arbitrary multithreading, driver/allocator effects, and statistical tail-latency qualification remain separate | `R-BACK-SYNC-1`–`5` |
| Tile FFP | partial, correctness blocked | Prior single-draw equality does not prove coverage/prior-colour preservation | Partial-rectangle, alpha rejection, and untouched-pixel GPU oracles; not a replacement architecture | `R-BACK-13.7`–`13.8` |
