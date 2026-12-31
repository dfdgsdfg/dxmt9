---
type: "Spec Gap"
title: "Verification Gaps"
description: "Active meta-verification, proof-binding, and R-VERIF-41 infrastructure gaps."
tags: [specs, verification, gap]
---

# Verification Gaps

Active meta-verification and infrastructure gaps against
[requirements.md](requirements.md) and [spec.md](spec.md). Authoritative active
inventories of Lean 4 proof/validator suites, checked-in `src/*/generated/`
reflection headers, `@formal-binding` files, TLC configs, and TLAPS proofs live
in [formal/MANIFEST.toml](../../formal/MANIFEST.toml) and
[formal/tla/MANIFEST.toml](../../formal/tla/MANIFEST.toml) rather than duplicated
here. Domain-specific formal gaps live in their owning `specs/<domain>/gap.md`.

## Active Verification Gaps

| Area | Status | Remaining obligations / scope limits | Requirements |
|---|---|---|---|
| GPU/Wine multi-title qualification | partial | Broaden multi-title Wine wild correctness and matched observer-off benchmarks beyond unit/Metal 4 oracle checks (see [DirectWireEncode gap](../backend/direct-wire-encode/gap.md)). | `R-VERIF-1.7`–`1.8`, `R-BACK-45.14` |
| Discovery provenance | partial | Adapter and seed parity, receipt fields and graduation links are audited. Rebuilding a dirty campaign from source and verifying instrumented binary identity still require local artifacts. | `R-VERIF-8.1`, `8.6`–`8.9` |
| Cost-guided search | partial | [Schedule search](../../tests/verification/fuzz/README.md#search-temporal-schedules) covers query, queue, resource, present, buffer and queued attachment costs under controlled service. TLC trace projection covers `query`, `pass`/`TBDR`, `present`, `queue`, and `buffer`/`stream` families; remaining models need live TLC replay mappings. | `R-VERIF-6.8`, `6.9`, `8.10`–`8.13` |
| Offline AGX disassembly audit (`dxmt9-shader-agx-audit`) | partial | Covers G13 compiler-emitted instruction shape for both MSL and Direct AIR manifest cases (plus `_agc.main.constant_program` uniform-half checks in the batch gate); runtime GPU pixel verification (`shader_runner_dxmt9`), non-G13 GPUs, and Xcode counter gates remain separate. | `R-VERIF-9.1`–`9.6`, `R-CORE-SHADER-8.12` |
| Optional Ephyra + lightweight Z3 IR/key validation | planned | Replace upstream LLVM Alive2 plan with optional zero-LLVM Python `z3-solver` checks: `dxmt9::ir` bit/mask translation validation paired with Ephyra and bitfield cache-key `UNSAT` checks, graduating findings to `tests/native/`. | `R-VERIF-6.5`, `R-VERIF-8.14`, `R-VERIF-28` |
| Lean 4 runtime/proof module separation | not started | Split executable `*Defs`/`*Core` modules from proof-only modules (`SymExecSound`, `ValidatorLemmas`, `TileEquivProof`, `Dxmt9Semantics` proofs) so `dxmt9-*-validator` and `dxmt9-*-oracle` `.rsp` graphs exclude proof `.c.o` objects and `import Lean` stays codegen-only; add import/`.rsp` audit. | `R-VERIF-17.3` |
| Lean 4 headline theorem `StatementsAudit` | not started | Add proof-only `StatementsAudit.lean` modules pinning exact headline theorem types across `Dxmt9Rings`, `Dxmt9State`, `Dxmt9Formal`, `Dxmt9Semantics`, and `Dxmt9*Validator`, and wire them into `formal/prove.py --lean` and `dxmt9-verify-lean-*` gates. | `R-VERIF-17.4` |
| Policy screening (structural + time-axis sensitivity) | not started | Implement Track A deterministic C++ structural cost screener (`dxmt9.structural-screen.v1`) in `tests/verification/hunt/` and Track B interval-based break-even sensitivity analyzer (`dxmt9.sensitivity-screen.v1`) in `experiments/analysis/policy-screening/` (see [policy-screening spec](policy-screening/spec.md)). | `R-VERIF-8.15`–`8.16` |
| Structured Lean C++23 reflection & FSM shells | partial | Pilots 1–2 and 3/19 `dxmt9_cpp_header%` headers (`config_policy`, `policy_tables`, `lock_flags`) complete; roll out `dxmt9_cpp_header%` across 16 remaining headers, add generated POD/ABI `static_assert` guards, expand `FormalFsm` shells, and enforce fixed-width `UInt`/`BitVec` + boundary differential TCB defense (see [cpp-reflection spec](cpp-reflection/spec.md)). | `R-VERIF-22.5`–`22.12` |
