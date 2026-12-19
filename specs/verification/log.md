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

## [2026-12-19] decision | Split tests/verification into generators, property, fuzz, and hunt and align R-VERIF-1.3

- Context: The initial `R-VERIF-41.4` layout folded property/input generators into `fuzz/` and `hunt/`, conflated valid-grammar model-bound PBT with malformed-input fuzzing, and left `R-VERIF-1.3` stating that formal modeling was optional for shader/format pure transforms despite `R-VERIF-18`–`40` and `R-VERIF-22`.
- Decision: Split `tests/verification/` into four pillars — `generators/` (formal-derived input/schedule/mutation synthesis, `Dxmt9Reduction`-aligned shrinkers, `dxmt9-v1` replay, scenario-hit matrices, workload profiles), `property/` (valid-grammar Lean↔C++ differential specs, cross-domain C ABI PBT, TLC counterexample projection), `fuzz/` (malformed/adversarial mutation fuzzing, pre-effect rejection, sanitizer lanes, promoted `seeds/`), and `hunt/` (cost-guided and temporal schedule search, capture shape comparison) — add a formal-to-verification placement matrix in `specs/verification/spec.md`, and update `R-VERIF-1.3` so API/format/shader translations require formal proofs and `generated/` reflection.
- Consequences: Single-domain PBT stays under `tests/native/<domain>/*_prop_spec.cpp`, while cross-cutting generators, valid-grammar formal verification, malformed fuzzing, and cost/temporal hunting each have unambiguous homes and oracles.

## [2026-12-19] decision | Complete R-VERIF-41.1 domain-owned formal spec relocation and resolve R-VERIF-41 ID collision

- Context: Legacy domain chapters (`§2`–`5`, `§7`) and subtopics (`ring-proofs/`, `formal-proofs/`, `semantic-proofs/`) still lived under `specs/verification/`, causing bottom-up verification work to append unbounded `R-VERIF-N` numbers without clear per-domain completion boundaries and colliding with `R-VERIF-41` in `specs/verification/requirements.md` §10.
- Decision: Relocate every domain formal contract out of `specs/verification/` into its owning `specs/<domain>/` specification (`d3d9/{root,formats,caps,shader,queries,recorder,wsi}`, `backend/{root,surface-ops,memory-lifetime,direct-wire-encode,pass-lowering}`, `tracing`, `winemetal`), preserve all legacy `R-VERIF-2`–`5`, `7`, `10`–`40` IDs unchanged, re-home the 4 newest domain contracts onto clean domain IDs (`R-CORE-SHADER-14.*`, `R-CORE-4.14`–`4.17`, `R-BACK-3.26`–`3.28`, `R-BACK-45.21`–`45.24`), absorb meta-hygiene/reflection rules (`R-VERIF-17`, `21`, `22`) into `specs/verification/requirements.md` §11, and retire the redundant `specs/verification/{ring-proofs,formal-proofs,semantic-proofs}/` directories.
- Consequences: `specs/verification/` is now strictly meta-only (`R-VERIF-41.1`), every domain owns a closed formal contract inventory and exclusion boundary, and future formal verification obligations are driven top-down from owning domain specs rather than ad-hoc `R-VERIF-*` numbering.
