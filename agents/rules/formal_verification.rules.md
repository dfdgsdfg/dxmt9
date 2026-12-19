---
description: First-class formal verification mindset, directory topology, generator/generated symmetry, meta-spec vs. domain ownership, and formal-binding conventions
paths:
  - "formal/**"
  - "specs/**"
  - "src/**/generated/**"
  - "tests/verification/**"
  - "tests/ephyra/**"
  - "scripts/verify/**"
  - "scripts/check/verify_*"
  - "scripts/codegen/gen_lean_*"
  - "scripts/codegen/gen_pe_*"
globs: "{formal/**,specs/verification/**,src/**/generated/**,tests/verification/**,tests/ephyra/**,scripts/verify/**}"
alwaysApply: false
---

# First-Class Formal Verification

Formal verification is a primary engineering pillar of dxmt9, not a secondary
lint pass under documentation. Normative contracts live in
[specs/verification/requirements.md](../../specs/verification/requirements.md)
(`R-VERIF-41.1`–`41.7`) and
[specs/verification/spec.md](../../specs/verification/spec.md#first-class-verification-architecture-r-verif-41).

## Five-Stage Verification Loop

Follow the unidirectional evidence loop for every protocol, lifetime,
state-shadow, pass-lowering, shader-policy, or API-semantic change:

```text
Spec (WHAT) -> Prove (MODEL) -> Generate / Bind (CODE) -> Falsify (BIND/HUNT) -> Ground (GPU/WILD)
```

1. **Spec (`specs/<domain>/`)**: Define serial/reference semantics, observable
   invariants, and explicit exclusions in the owning domain spec.
2. **Prove (`formal/`)**: Prove unbounded parametric safety/refinement in pure
   Lean 4 (`Init`/`Std` only, zero `Mathlib`, zero `sorry`/`admit`/custom
   axioms) and bounded concurrency/liveness + named negative controls in TLA+
   (`TLC`).
3. **Generate / Bind (`formal/generator/` -> `src/*/generated/`, `@formal-binding`)**:
   Emit finite total lookup/classification tables directly from proved Lean 4
   definitions into checked-in C++23 `constexpr` headers. Share pure decision
   headers between PE, Unix, and tests; never duplicate policy formulas.
4. **Falsify (`tests/native/<domain>/` + `tests/verification/`)**: Run Lean
   oracle ↔ C++ differential checks, TLC counterexample projection/replay,
   domain PBT specs, seeded fuzzing, and cost/temporal hunts. Minimize every
   finding into a permanent Cargo-free regression under `tests/native/`.
5. **Ground (`tests/native/<domain>/*_gpu_spec.mm`, `shader_runner_dxmt9`, Wine, `experiments/`)**:
   Verify concrete bytes, floating point, Metal driver semantics, pixels, public
   COM/HRESULT behavior, and wild app stability. Wild runs are final
   integration/discovery evidence, never the sole correctness proof.

## Dependency DAG & Directory Ownership

Enforce the strict acyclic flow `specs/ -> formal/ -> src/ -> tests/` (never
reverse-include across layers):

| Pillar | Owns | Must NOT own |
|---|---|---|
| `specs/` | Pure Markdown normative specs, requirements, gap trackers, and ADRs | Lake build trees, `.tla` sources, executable harnesses (after migration) |
| `formal/` | `MANIFEST.toml` (SSOT), `lean/{Dxmt9,Oracles,Generator}/`, `tla/{<domain>/,generated/}`, `generator/`, `prove.py` | Runtime DLL/SO linkage, test-input fuzz generators |
| `src/*/generated/` | Checked-in Lean-generated C++23 `constexpr` headers scoped to their boundary (`src/d3d9/wire/generated/`, `src/dxmt9/metal_base/generated/`, `src/dxmt9/shader/generated/`) | Hand-edits, Objective-C/Metal/Lean runtime deps (`wire/generated/` must remain PE-safe) |
| `tests/native/<domain>/` | Domain-scoped unit tests, domain PBT (`*_prop_spec.cpp`), and domain GPU oracles (`*_gpu_spec.mm`) mirroring `src/` 1:1 | Cross-cutting fuzz/hunt input generators |
| `tests/verification/` | Cross-cutting `differential/` (Lean↔C++ & TLC replay), `fuzz/` (Rust PBT/fuzz + `seeds/`), and `hunt/` (cost/temporal search, profiles, provenance) | Production code generators (`src/` must never depend on `tests/`) |
| `experiments/` | Wild app catalogue (`CATALOGUE.toml`) and the existing 8-stage experiment harness (`specs/experiments/harness/`) | Unit/differential test ownership |
| `.mise.toml` + `scripts/verify/` | Thin orchestration facade (`verify:*`) reading `formal/MANIFEST.toml` and delegating to `formal/`, `tests/`, `experiments/` | Duplicated runner logic or a second top-level `harness/` directory |

## Generating-Source Rule (`generator` ↔ `generated`)

Keep the two classes of generators strictly separated:

- **Formal-to-code reflection (`formal/generator/` + `formal/lean/Generator/`)**:
  produces checked-in `src/{d3d9/wire,dxmt9/metal_base,dxmt9/shader}/generated/*.generated.hpp`
  and transitional C++→TLA+ helper tables in `formal/tla/generated/*.tla`.
  Never hand-edit `generated/` outputs; always regenerate and pass byte-exact
  `--check` drift verification.
- **Test-input generation (`tests/verification/{fuzz,hunt}/`)**: produces
  runtime test inputs, replay traces, and minimized `seeds/` only.
- **Wine bridge ABI codegen (`scripts/codegen/`)**: reserved strictly for
  `include/dxmt9/device_c.h` → build-tree `dxmt9_*bridge*.generated.*`.

## Meta-Spec vs. Domain-Owned Formal Specs

- **`specs/verification/` is meta-only (`R-VERIF-41.1`)**: author methodology,
  evidence ladders, manifest/provenance schemas, binding conventions,
  orchestration, and CI strictness rules there.
- **Domain formal contracts live in `specs/<domain>/`**: every new formal
  proof obligation, invariant table, `formal/` model link, `generated/` table
  anchor, and exclusion list belongs in its owning domain spec (`specs/d3d9/`,
  `specs/backend/`, `specs/winemetal/`, `specs/tracing/`, etc.).
- Do not renumber legacy `R-VERIF-*` IDs (`§2`–`5`, `§7`, `R-VERIF-10`–`40`)
  when relocating legacy chapters to owning domains.

## Formal-Binding Convention

- Annotate model-bound pure C++ headers under `src/` with a machine-parseable
  `@formal-binding` anchor naming the `formal/MANIFEST.toml` domain, Lean
  module, and/or TLA+ model, and keep matching `DXMT9_ASSERT` checks for safety
  invariants (`R-VERIF-6.3`).
- Every positive model configuration must be paired with named negative controls
  that fail at their exact expected invariant or temporal property.
- State model exclusions explicitly (weak hardware memory ordering, driver
  internals, IEEE rounding, concrete GPU pixels, wall-clock performance).

## CI Strictness & Current Staging Paths

- Local developer runs may skip with exit status `77` when optional toolchains
  (`lake`, TLC) are absent. CI and `--strict` gates MUST fail on missing
  toolchains, axiom violations, negative-control regressions, or `generated/`
  drift (`R-VERIF-41.7`).
- **Staging note:** While migrations tracked in
  [specs/verification/gap.md](../../specs/verification/gap.md) are `planned`,
  invoke the currently active scripts:
  - Proofs: `bash scripts/check/verify_lean_rings.sh`,
    `bash scripts/check/verify_lean_formal.sh`,
    `bash scripts/check/verify_lean_semantics.sh`,
    `bash scripts/check/verify_tla.sh`
  - Reflection codegen: `bash scripts/codegen/gen_lean_semantics_tables.sh [--check]`
  - Fuzz / Hunt: `tests/ephyra/`, `scripts/run_suites/hunt_ephyra.py`,
    `scripts/run_suites/hunt_temporal.py`
  - Differential specs: `tests/native/metal/*_lean_differential_prop_spec.cpp`

## Related

- [rendering_correctness.rules.md](rendering_correctness.rules.md) — promotion
  gates and review checklist for stateful rendering performance lanes.
- [test.rules.md](test.rules.md) — risk-based test selection, replay, and
  cost/temporal hunting rules.
- [codebase_conventions.rules.md](codebase_conventions.rules.md) — directory
  boundaries, PE/Unix/Metal isolation, and C++ tiers.
