---
type: "Spec Gap"
title: "Verification Gaps"
description: "Remaining proof binding and Wine qualification obligations."
tags: [specs, verification, gap]
---

# Verification Gaps

Active proof-binding and qualification gaps against the [402-config TLA+ suite](spec.md) (`99` safety + `5` progress + `298` negative controls).

## Active Verification Gaps

| Area | Status | Remaining obligations / scope limits | Requirements |
|---|---|---|---|
| Shared-Ring, DirectWire, PE/WSI/resource/tracing TLA+ binding | implemented (bounded) | Unbounded interleavings and concrete C++ memory-order proofs remain outside finite TLC bounds; maintain native property tests and model/code binding on protocol or pass-fusion changes. | `R-VERIF-1.5`–`1.6`, `R-VERIF-2.*`–`6.*`, `R-BACK-45.*` |
| GPU/Wine multi-title qualification | partial | Broaden multi-title Wine wild correctness and matched observer-off benchmarks beyond unit/Metal 4 oracle checks (see [DirectWireEncode gap](../backend/direct-wire-encode/gap.md)). | `R-VERIF-1.7`–`1.8`, `R-BACK-45.14` |
| Discovery provenance | partial | Adapter and seed parity, receipt fields and graduation links are audited. Rebuilding a dirty campaign from source and verifying instrumented binary identity still require the local artifacts. | `R-VERIF-8.1`, `8.6`–`8.9` |
| Cost-guided search | partial | [Schedule search](../../tests/ephyra/README.md#search-temporal-schedules) covers query, queue, resource, present, buffer and queued attachment costs under controlled service. Live writer, queue and GPU latency still require independent observation. TLC projection covers four query controls. Other model families require their own trace mappings. | `R-VERIF-6.8`, `6.9`, `8.10`–`8.13` |
| Offline AGX disassembly audit (`dxmt9-shader-agx-audit`) | partial | Covers G13 compiler-emitted instruction shape only; runtime GPU pixel verification (`shader_runner_dxmt9`), non-G13 GPUs, and Xcode counter gates remain separate. | `R-VERIF-9.1`–`9.6`, `R-CORE-SHADER-8.12` |
| Unbounded Lean 4 ring proofs & differential Ephyra binding | implemented (sequential/parametric) | All five ring families (`CommandRing`, `UploadRing`, `UmaConstRing`, `BumpRingPolicy`, `RenameRing`) have core-only Lean 4 proofs (`dxmt9-verify-lean-rings`), C++ differential oracle binding (`dxmt9-ring-lean-differential-spec`), and Ephyra `ring-proof` PBT coverage; hardware weak-memory ordering remains outside Lean scope (see [ring-proofs/gap.md](ring-proofs/gap.md)). | `R-VERIF-10.1`–`10.9` |
| Tier 1–3 unbounded Lean 4 proofs, safe reductions & `Fin N` bounds | partial | 76 core-only Lean theorems (`dxmt9-verify-lean-formal`: Tier 1a–3 + trace/pass/barrier safe reductions + 1-/pair-minimal shrinker + `Fin N` finite-domain proofs) and C++ differential specs pass; full C++ `ChunkPassDag` struct replay, query policy/stall tables, and V2 record bodies remain partial (see [formal-proofs/gap.md](formal-proofs/gap.md)). | `R-VERIF-11.1`–`17.2` |
| API semantic translation proofs (`D3D9 -> Transform -> Metal`) | implemented | 45 core-only Lean 4 commutative-diagram theorems (`dxmt9-verify-lean-semantics`: Priority 1 coords/rasterizer, Priority 2 shader const/clamp/ALU/alpha/fog, Priority 3 format/swizzle/blend/stencil/mask/`D3DLOCK_*` raw bitmask precedence), 1,888-query C++ differential oracle (`dxmt9-semantics-lean-differential-spec`), and Metal GPU hardware grounding (`dxmt9-semantics-metal-gpu-oracle-spec`) pass; hardware IEEE rounding/BCn/MSAA remain outside Lean scope (see [semantic-proofs/gap.md](semantic-proofs/gap.md)). | `R-VERIF-18.1`–`21.3` |
| Top-level `formal/` workspace & `generator/` ↔ `generated/` layout | planned | Promote `specs/verification/{lean,tla}` to `formal/{lean,tla,generator,prove.py}` with `formal/MANIFEST.toml` SSOT and move checked-in `*.generated.hpp` into `src/{d3d9/wire,dxmt9/metal_base,dxmt9/shader}/generated/` and C++→TLA+ helpers into `formal/tla/generated/`. | `R-VERIF-41.2`, `41.3` |
| `tests/verification/` consolidation & `@formal-binding` audit | planned | Split Lean↔C++ differential specs, `tests/ephyra/`, and hunt drivers/profiles into `tests/verification/{generators,property,fuzz,hunt}/`; keep domain unit/PBT/GPU specs in `tests/native/<domain>/`; add `@formal-binding` anchor audit against `formal/MANIFEST.toml`. | `R-VERIF-41.4`, `41.5` |
| Thin `scripts/verify/` facade & strict Lean 4 CI gate | planned | Add `.mise.toml` `verify:*` tasks + thin `scripts/verify/` delegator (`plan`, `prove`, `generate`, `bind`, `hunt`, `gate`, `matrix`) and install pinned Lean 4 in CI so `--strict` fails instead of skipping (`exit 77`). | `R-VERIF-41.6`, `41.7` |
| Relocate legacy domain formal chapters to owning domain specs | planned | Move domain-specific chapters (`§2`–`5`, `§7`) and subtopics (`ring-proofs/`, `formal-proofs/`, `semantic-proofs/`) out of meta-only `specs/verification/` into owning `specs/<domain>/` specs while preserving all stable `R-VERIF-*` IDs. | `R-VERIF-41.1` |
