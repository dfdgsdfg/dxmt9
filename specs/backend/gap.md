---
type: "Spec Gap"
title: "Backend Gaps"
description: "Single-architecture cutover and remaining qualification evidence."
tags: [specs, backend, gap]
---

# Backend Gaps

DirectWireEncode is the sole documented backend execution architecture. Legacy
provider removal is an approved architecture cutover, not a performance verdict.

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Execution architecture | partial (cutover in progress) | [DirectWireEncode contract](direct-wire-encode/spec.md); obsolete backend specs retired | Finish owned runtime cutover without introducing fallback providers | `R-BACK-45.1`–`45.4` |
| Formal/native evidence | partial | Active lifecycle/state models and native predicates/fake-backend coverage | Preserve model/code binding through runtime deletion; see [verification gaps](../verification/gap.md) | `R-VERIF-1.5`–`1.6` |
| GPU/Wine qualification | partial | [DirectWireEncode evidence tracker](direct-wire-encode/gap.md) | T17 Wine wild correctness and T18 matched observer-off performance gate next; do not infer promotion from spec deletion | `R-BACK-45.14`, `R-VERIF-1.7`–`1.8` |
| Surface operations | partial | [Surface operation contracts](surface-ops/requirements.md) | Keep deterministic copy/fill/scale/readback and multisample oracle coverage | `R-BACK-9.1`–`9.6` |
| Synchronization | partial | [Lock-scope refinement](lock-scope-refinement.md) and active bounded model | Arbitrary multithreading, driver/allocator effects and statistical CPU/tail-latency qualification remain separate | `R-BACK-SYNC-1`–`5` |
| Tile FFP | partial, correctness blocked | Prior single-draw equality does not prove coverage/prior-colour preservation | Partial-rectangle, alpha rejection and untouched-pixel GPU oracles; not a replacement architecture | `R-BACK-13.7`–`13.8` |
