---
type: "Spec Gap"
title: "Verification Gaps"
description: "Active meta-verification, proof-binding, and R-VERIF-41 infrastructure gaps."
tags: [specs, verification, gap]
---

# Verification Gaps

Active meta-verification and infrastructure gaps against the
[432-config TLA+ suite](spec.md) (`104` safety + `11` progress + `317` negative
controls; `17` core models across 6 families verified by strict tri-oracle
replay) and Lean 4 suites (`Dxmt9Rings` + `88` `Dxmt9Formal`/`Dxmt9State` core-only
theorems with `4,586` stateful differential oracle queries covering `ChunkPassDag`,
`PeQueryStallTracker`/`PeOcclusionHintBudget`, and V2 record-body/section validation +
`370` `Dxmt9Semantics` core-only theorems, `16` zero-drift generated headers, and
`6,649` semantic differential oracle queries). Domain-specific formal gaps live in
their owning `specs/<domain>/gap.md`.

## Active Verification Gaps

| Area | Status | Remaining obligations / scope limits | Requirements |
|---|---|---|---|
| GPU/Wine multi-title qualification | partial | Broaden multi-title Wine wild correctness and matched observer-off benchmarks beyond unit/Metal 4 oracle checks (see [DirectWireEncode gap](../backend/direct-wire-encode/gap.md)). | `R-VERIF-1.7`–`1.8`, `R-BACK-45.14` |
| Discovery provenance | partial | Adapter and seed parity, receipt fields and graduation links are audited. Rebuilding a dirty campaign from source and verifying instrumented binary identity still require local artifacts. | `R-VERIF-8.1`, `8.6`–`8.9` |
| Cost-guided search | partial | [Schedule search](../../tests/verification/fuzz/README.md#search-temporal-schedules) covers query, queue, resource, present, buffer and queued attachment costs under controlled service. TLC trace projection covers `query`, `pass`/`TBDR`, `present`, `queue`, and `buffer`/`stream` families; remaining models need live TLC replay mappings. | `R-VERIF-6.8`, `6.9`, `8.10`–`8.13` |
| Offline AGX disassembly audit (`dxmt9-shader-agx-audit`) | partial | Covers G13 compiler-emitted instruction shape only; runtime GPU pixel verification (`shader_runner_dxmt9`), non-G13 GPUs, and Xcode counter gates remain separate. | `R-VERIF-9.1`–`9.6`, `R-CORE-SHADER-8.12` |
| Optional Ephyra + lightweight Z3 IR/key validation | planned | Replace upstream LLVM Alive2 plan with optional zero-LLVM Python `z3-solver` checks: `dxmt9::ir` bit/mask translation validation paired with Ephyra and bitfield cache-key `UNSAT` checks, graduating findings to `tests/native/`. | `R-VERIF-6.5`, `R-VERIF-8.14`, `R-VERIF-28` |
