---
description: First-class formal modeling architecture, dependency DAG, generator/generated symmetry, meta-spec vs. domain ownership, and formal sub-rule router
paths:
  - "formal/**"
  - "specs/**"
  - "src/**/generated/**"
  - "scripts/check/verify_*"
globs: "{formal/**,specs/verification/**,src/**/generated/**,scripts/check/verify_*}"
alwaysApply: false
---

# First-Class Formal Modeling (`formal*.rules.md`)

Formal modeling is a primary engineering pillar of dxmt9, not a secondary lint
pass under documentation. Normative contracts live in
[specs/verification/requirements.md](../../specs/verification/requirements.md)
(`R-VERIF-41.1`–`41.7`) and
[specs/verification/spec.md](../../specs/verification/spec.md#first-class-verification-architecture-r-verif-41).

## Sub-Rule Router

| Rule file | Owns |
|---|---|
| [formal_proven.rules.md](formal_proven.rules.md) | Unbounded theorem proving, certified compiler validators, and structured C++23 reflection (Lean 4: `Init`/`Std` hygiene, independent `Sem_D3D9`/`Sem_Metal` models, `dxmt9_cpp_header%` + `FormalFsm` + TCB defense, `formal/generator/` → `src/*/generated/`, `R-VERIF-17`, `21`, `22`) |
| [formal_temporal.rules.md](formal_temporal.rules.md) | Protocol concurrency, temporal logic, bounded model checking (TLC: safety, weak-fair progress, named negative controls, bounds), and unbounded TLA+ inductive safety proofs (TLAPS: `*_Proofs.tla`, zero `OMITTED`/`AXIOM`, Isabelle `-C`) |
| *(not adopted: standalone SMT / Alive2)* | Standalone general-purpose SMT / deductive-solver verification (e.g. Dafny/Boogie) and upstream LLVM `Alive2` (`alive-tv`) are **not** adopted (`R-VERIF-6.5`); `formal/` uses Lean 4 + TLA+ only. Optional lightweight Python `z3-solver` checks (zero LLVM dependency: `dxmt9::ir` bit/mask translation validation paired with Ephyra, or bitfield cache-key `UNSAT` checks) live under [verification.rules.md](verification.rules.md) and [verification_shader.rules.md](verification_shader.rules.md). |

For formal-bound differential checks, PBT/fuzzing, cost/temporal hunting, and
subdomain promotion gates, see [verification.rules.md](verification.rules.md).
For traditional domain tests, GPU grounding, Wine conformance, and wild runs,
see [test.rules.md](test.rules.md).

## Six-Stage Execution Loop (`R-VERIF-1.9`)

Follow the unidirectional execution order for every behavioral change,
protocol, lifetime, state-shadow, pass-lowering, shader-policy, API-semantic
change, or defect fix:

```text
1. Spec (WHAT) -> 2. Prove & Reflect (MODEL) -> 3. Failing Unit/MockOps Test (RED)
   -> 4. Implement & Bind (GREEN) -> 5. Conditional Fuzz/Hunt (IF TRIGGERED) -> 6. Ground (GPU/WILD)
```

1. **Spec (`specs/<domain>/`)**: Define serial/reference semantics, observable
   invariants, and explicit exclusions in the owning domain spec before code.
2. **Prove & Reflect (`formal/` → `src/*/generated/`)**: Prove unbounded
   parametric safety/refinement ([formal_proven.rules.md](formal_proven.rules.md)),
   regenerate zero-drift C++23 `constexpr` headers via `dxmt9_cpp_header%`
   (`R-VERIF-22.5`–`22.12`), and prove bounded concurrency/liveness + named
   negative controls ([formal_temporal.rules.md](formal_temporal.rules.md)).
3. **Failing Unit / `MockOps` Test First (Red)**: Author a deterministic
   failing native unit, property, or differential test (`tests/native/<domain>/`
   or `tests/verification/property/`) **before** editing production runtime
   logic — reproducing the defect or verifying the intended contract /
   `FormalFsm<Model, MockOps>` effect sequence ([test.rules.md](test.rules.md)).
4. **Implement & Bind (Green, `src/`, `FormalFsm`, `@formal-binding`)**: Wire
   production `EffectOps` and runtime C++/ObjC++ code behind reflected headers
   and shallow `FormalFsm<Model, EffectOps>` + `SeqId<Tag>` shells until the
   red tests, differential oracles, and 4-way lockstep `-Werror` builds pass.
5. **Conditional Post-Green Fuzz / Hunt (`tests/verification/{fuzz,property,hunt}/`)**:
   After Stage 4 is green, trigger targeted Ephyra fuzzing, valid-grammar C ABI
   PBT, TLC trace projection, or cost/temporal hunts when touching wire
   parsing/validation, pass DAG/TBDR scheduling, rings/lifetime/waterlines,
   query scheduling, or shader SSA IR passes ([verification.rules.md](verification.rules.md)).
6. **Ground (`tests/native/<domain>/*_gpu_spec.mm`, `shader_runner_dxmt9`, Wine, `experiments/`)**:
   Verify concrete bytes, floating point, Metal driver semantics, pixels, public
   COM/HRESULT behavior, and wild app stability ([test.rules.md](test.rules.md)).

## Dependency DAG & Directory Ownership

Enforce the strict acyclic flow `specs/ -> formal/ -> src/ -> tests/` (never
reverse-include across layers):

| Pillar | Owns | Must NOT own |
|---|---|---|
| `specs/` | Pure Markdown normative specs, requirements, gap trackers, and ADRs | Lake build trees, `.tla` sources, executable harnesses |
| `formal/` | `MANIFEST.toml` (SSOT), `lean/` (`Dxmt9*` proof/oracle/validator suites + `Dxmt9Semantics/Codegen/`), `tla/{<domain>/,generated/,MANIFEST.toml}`, `specs/`, `generator/`, `prove.py` | Runtime DLL/SO linkage, test-input fuzz generators |
| `src/*/generated/` | Checked-in Lean-generated C++23 `constexpr` headers scoped to their boundary (`src/d3d9/{pe,wire}/generated/`, `src/dxmt9/{metal_base,metal,shader,tracing}/generated/`, `src/util/config/generated/`) | Hand-edits, Objective-C/Metal/Lean runtime deps (`d3d9/{pe,wire}/generated/` and `util/config/generated/` must remain PE-safe) |
| `tests/native/<domain>/` | Domain-scoped unit tests, domain PBT (`*_prop_spec.cpp`), and domain GPU oracles (`*_gpu_spec.mm`) mirroring `src/` 1:1 | Cross-cutting fuzz/hunt input generators |
| `tests/verification/` | Cross-cutting `seeds/` (workload profiles & seed/schedule builders), `property/` (valid-grammar Lean↔C++ differential, C ABI PBT, TLC replay), `fuzz/` (malformed/adversarial mutation + promoted `fuzz/seeds/`), and `hunt/` (cost/temporal search) | Production code generators (`src/` must never depend on `tests/`) |
| `experiments/` | Wild app catalogue (`CATALOGUE.toml`) and the existing 8-stage experiment harness (`specs/experiments/harness/`) | Unit/differential test ownership |
| `.mise.toml` + `scripts/verify/` | Thin orchestration facade (`verify:*`) reading `formal/MANIFEST.toml` and delegating to `formal/`, `tests/`, `experiments/` | Duplicated runner logic or a second top-level `harness/` directory |

## Generating-Source Rule (`generator` ↔ `generated`)

Keep generator classes strictly separated:

- **Formal-to-code reflection (`formal/generator/` + `formal/lean/Dxmt9Semantics/Codegen/`)**:
  produces checked-in `src/{d3d9/{pe,wire},dxmt9/{metal_base,metal,shader,tracing},util/config}/generated/*.generated.hpp`
  and transitional C++→TLA+ helper tables in `formal/tla/generated/*.tla`.
  Never hand-edit `generated/` outputs; always regenerate via
  `formal/generator/generate.py --write --lean` and pass byte-exact
  `--check --lean --strict` drift verification.
- **Verification seeds & workload profiles (`tests/verification/seeds/`)**:
  holds reviewed app profiles, provenance manifests, and seed/schedule builders
  consumed by `property/`, `fuzz/`, and `hunt/` (distinct from
  `formal/generator/` production reflection).
- **Wine bridge ABI codegen (`scripts/codegen/`)**: reserved strictly for
  `include/dxmt9/device_c.h` → build-tree `dxmt9_*bridge*.generated.*`.

## Meta-Spec vs. Domain-Owned Formal Specs

- **`specs/verification/` is meta-only (`R-VERIF-41.1`)**: author methodology,
  evidence ladders, manifest/provenance schemas, binding conventions,
  orchestration, and CI strictness rules there.
- **Independent `F-<DOMAIN>-<N>.<M>` formal obligation prefix**: every new
  domain-owned formal proof obligation in `specs/<domain>/` (`specs/d3d9/`,
  `specs/backend/`, `specs/winemetal/`, `specs/configuration/`, `specs/tracing/`,
  etc.) MUST use the independent `F-<DOMAIN>-<N>.<M>` prefix (`F-CORE-*`,
  `F-QUERY-*`, `F-CAPS-*`, `F-SHADER-*`, `F-REC-*`, `F-BACK-*`, `F-WSI-*`,
  `F-CFG-*`, `F-TRACE-*`) rather than overloading functional `R-*` or
  appending new `R-VERIF-*` IDs. Every `F-*` obligation must trace to its
  functional `R-*` requirement(s), declare its proof/reflection mechanism, and
  fix explicit exclusions.
- Do not renumber relocated legacy `R-VERIF-*` IDs (`§2`–`5`, `§7`,
  `R-VERIF-2`–`40`).

## CI Strictness & Canonical Runners

- Local developer runs may exit with skip status (`77`) when optional
  toolchains (`lake`, TLC, `tlapm`) are absent. CI and `--strict` gates MUST
  fail on missing toolchains, axiom/statement-pin violations, negative-control
  regressions, or `generated/` drift (`R-VERIF-41.7`).
- Canonical entrypoints live in `formal/prove.py` (Lean 4, TLC, TLAPS),
  `formal/generator/generate.py` (`--write`/`--check --lean --strict`), and the
  thin `.mise.toml` (`verify:*`) + `scripts/verify/` facade backed by
  `formal/MANIFEST.toml` and `formal/tla/MANIFEST.toml`.
