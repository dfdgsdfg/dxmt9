---
type: "Spec Gap"
title: "Metal 4 Runtime Gaps"
description: "Implementation and qualification gaps for the Metal 4 runtime contract (R-BACK-47.x)."
tags: [specs, backend, metal4, gap]
---

# Metal 4 Runtime Gaps (`R-BACK-47.x`)

Companions: [requirements.md](requirements.md), [spec.md](spec.md),
[Backend gaps](../gap.md).

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Sole Metal 4 runtime (`MTL4CommandQueue`, `MTL4ArgumentTable`, `MTL4CommandAllocator`, `MTL4Compiler`, `MTL4Archive`, `MTL4CounterHeap`) | implemented | Active sole runtime across `src/dxmt9/metal/dxmt9_metal4_backend.mm` and `src/dxmt9/pipeline/dxmt9_metal_async_compile.mm`; `MTL_DEBUG_LAYER=1` native suite (257/257) and CoP Cold/Warm pass with zero GPU errors | Expand wild multi-title Metal 4 qualification across 3DMark05/06 and SFIV | `R-BACK-47.1`–`47.3`, `R-BACK-47.7`–`47.8` |
| Split `MTLResidencySet` & global `Untracked` barriers | implemented (lock-free refinement pending) | `ResidencySetTracker`, `CbHazardTracker`, and global `MTLResourceHazardTrackingModeUntracked` are active and TLA+-verified | Eliminate remaining coarse mutex contention inside `ResidencySetTracker` and `Metal4Context` on encode/submit hot paths | `R-BACK-47.4`, `R-BACK-47.5` |
| `SerializerGate` compiler/archive concurrency & rolling `.delta.0..3` | implemented | `SerializerGate` RW lock and `releaseMetal4ArchiveDeltas` active in `dxmt9_metal_async_compile.mm`; verified by `wave6_metal4_backend_prop_spec.mm` Suite 8 concurrency stress and CoP Cold/Warm milestone saves | Keep stress coverage on future archive-format changes | `R-BACK-47.6`, `R-BACK-47.9` |
