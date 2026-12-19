---
type: "Spec Gap"
title: "Verification Gaps"
description: "Active meta-verification, proof-binding, and R-VERIF-41 infrastructure gaps."
tags: [specs, verification, gap]
---

# Verification Gaps

Active meta-verification and infrastructure gaps against the
[402-config TLA+ suite](spec.md) (`99` safety + `5` progress + `298` negative
controls) and Lean 4 suites (`Dxmt9Rings` + `84` `Dxmt9Formal` + `227`
`Dxmt9Semantics` core-only theorems, `10` zero-drift generated headers, `4,153`
semantic differential oracle queries). Domain-specific formal gaps live in their
owning `specs/<domain>/gap.md`.

## Active Verification Gaps

| Area | Status | Remaining obligations / scope limits | Requirements |
|---|---|---|---|
| GPU/Wine multi-title qualification | partial | Broaden multi-title Wine wild correctness and matched observer-off benchmarks beyond unit/Metal 4 oracle checks (see [DirectWireEncode gap](../backend/direct-wire-encode/gap.md)). | `R-VERIF-1.7`–`1.8`, `R-BACK-45.14` |
| Discovery provenance | partial | Adapter and seed parity, receipt fields and graduation links are audited. Rebuilding a dirty campaign from source and verifying instrumented binary identity still require local artifacts. | `R-VERIF-8.1`, `8.6`–`8.9` |
| Cost-guided search | partial | [Schedule search](../../tests/ephyra/README.md#search-temporal-schedules) covers query, queue, resource, present, buffer and queued attachment costs under controlled service. TLC projection covers four query controls; other model families need trace mappings. | `R-VERIF-6.8`, `6.9`, `8.10`–`8.13` |
| Offline AGX disassembly audit (`dxmt9-shader-agx-audit`) | partial | Covers G13 compiler-emitted instruction shape only; runtime GPU pixel verification (`shader_runner_dxmt9`), non-G13 GPUs, and Xcode counter gates remain separate. | `R-VERIF-9.1`–`9.6`, `R-CORE-SHADER-8.12` |
| Stateful Lean 4 differential replay breadth | partial | `Dxmt9Formal` (`84` core-only theorems) passes; full C++ `ChunkPassDag` struct replay, query stall-table replay, and full V2 record-body differential replay remain partial. | `R-VERIF-11.1`–`17.2` |
| Top-level `formal/` workspace & `generator/` ↔ `generated/` layout | planned | Promote `specs/verification/{lean,tla}` to `formal/{lean,tla,generator,prove.py}` with `formal/MANIFEST.toml` SSOT and move checked-in `*.generated.hpp` into `src/{d3d9/wire,dxmt9/metal_base,dxmt9/shader}/generated/` and C++→TLA+ helpers into `formal/tla/generated/`. | `R-VERIF-41.2`, `41.3` |
| `tests/verification/` consolidation & `@formal-binding` audit | planned | Split `tests/ephyra/`, Lean differential specs, and hunt drivers into `tests/verification/{generators,property,fuzz,hunt}/`; keep domain unit/PBT/GPU specs in `tests/native/<domain>/`; add `@formal-binding` anchor audit against `formal/MANIFEST.toml`. | `R-VERIF-41.4`, `41.5` |
| Thin `scripts/verify/` facade & strict Lean 4 CI gate | planned | Add `.mise.toml` `verify:*` tasks + thin `scripts/verify/` delegator (`plan`, `prove`, `generate`, `bind`, `hunt`, `gate`, `matrix`) and install pinned Lean 4 in CI so `--strict` fails instead of skipping (`exit 77`). | `R-VERIF-41.6`, `41.7` |
| Optional Ephyra + lightweight Z3 IR/key validation | planned | Replace upstream LLVM Alive2 plan with optional zero-LLVM Python `z3-solver` checks: `dxmt9::ir` bit/mask translation validation paired with Ephyra and bitfield cache-key `UNSAT` checks, graduating findings to `tests/native/`. | `R-VERIF-6.5`, `R-VERIF-8.14`, `R-VERIF-28` |
