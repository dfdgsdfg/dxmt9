---
type: "Spec Log"
title: "Verification Log"
description: "Accepted architectural decisions for formal verification and evidence policy."
tags: [specs, log, verification]
---

# Verification Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-12-19] decision | First-class formal verification topology, meta-spec boundary, and thin orchestration

- Context: Executable Lean 4 packages, 402 TLA+ configs, code generators, reflected C++23 `constexpr` headers, differential tests, Ephyra fuzzing, and hunt drivers grew across `specs/verification/`, `src/`, `tests/native/metal/`, `tests/ephyra/`, `scripts/check/`, `scripts/codegen/`, and `scripts/run_suites/`. Meanwhile `specs/verification/` mixed meta-methodology with domain-specific formal contracts, and CI silently skipped Lean 4 checks (`exit 77`).
- Decision: Adopt `R-VERIF-41` as the target architecture: (1) keep `specs/verification/` strictly as a verification meta-spec and place new domain formal contracts in their owning `specs/<domain>/` specs while preserving legacy `R-VERIF-*` IDs during migration; (2) promote executable formal specs and code generation into a single new top-level `formal/` workspace (`MANIFEST.toml`, `lean/{Dxmt9,Oracles,Generator}/`, `tla/{<domain>/,generated/}`, `generator/`, `prove.py`); (3) pair `formal/generator/` symmetrically with layer-scoped `src/{d3d9/wire,dxmt9/metal_base,dxmt9/shader}/generated/` (preserving PE/Unix/Metal boundaries and keeping `src/` independent of `tests/`) plus transitional `formal/tla/generated/`, leaving `scripts/codegen/` solely for Wine bridge C ABI codegen; (4) keep domain unit, domain PBT, and domain GPU oracle tests in `tests/native/<domain>/` and consolidate cross-cutting differential specs, Ephyra fuzzing, and cost/temporal hunt generators under `tests/verification/{differential,fuzz,hunt}/`, with `@formal-binding` as a verification convention; (5) reject a new top-level `harness/` directory — keep runners layer-owned (`formal/`, `tests/`/Meson, `experiments/`'s 8-stage harness) and add a thin `.mise.toml` (`verify:*`) + `scripts/verify/` orchestration facade with `--strict` CI enforcement.
- Consequences: Formal verification becomes a first-class, acyclic pillar (`specs/ -> formal/ -> src/ -> tests/`) with a single SSOT manifest (`formal/MANIFEST.toml`) and unambiguous generator ownership (`formal/generator/` for production reflection vs. `tests/verification/{fuzz,hunt}/` for test inputs). Existing staging paths remain valid until Phase 1–4 migrations tracked in `specs/verification/gap.md` complete; no files or requirement IDs are moved or renumbered by this decision entry alone.
