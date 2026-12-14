---
type: "Spec Gap"
title: "Metal 4 Runtime Gaps"
description: "Implementation and qualification gaps for the Metal 4 runtime contract (R-BACK-47.x)."
tags: [specs, backend, metal4, gap]
---

# Metal 4 Runtime Gaps (`R-BACK-47.x`)

Companions: [requirements.md](requirements.md), [spec.md](spec.md), [Backend gaps](../gap.md). Sole Metal 4 runtime (`MTL4*`), split `MTLResidencySet`, global `Untracked` barriers, POD completion/latch pools, inline GPU zero-init, `SerializerGate`, and `.delta.0..3` archive compaction are implemented and natively verified.

## Active Gaps

| Area | Status | Missing work / ongoing obligations | Requirements |
|---|---|---|---|
| Multi-title wild Metal 4 qualification | partial | Expand wild multi-title Metal 4 qualification across 3DMark05/06 and SFIV (currently verified under `MTL_DEBUG_LAYER=1` native suite & CoP). | `R-BACK-47.1`–`47.3`, `47.7`–`47.8` |
| Lock hierarchy & zero-alloc encoder invariants | ongoing | Maintain TLA+ binding (`329/329` configs) and lock/zero-alloc invariants on future encoder changes. | `R-BACK-47.4`–`47.5` |
| Archive compaction stress coverage | ongoing | Keep concurrency stress and `ArchiveCompactionSafety.tla` coverage aligned on future archive-format changes. | `R-BACK-47.6`, `47.9` |
