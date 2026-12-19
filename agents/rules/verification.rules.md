---
description: Formal-bound verification, differential oracles, seeded PBT/fuzzing, input generators, cost/temporal hunting, and subdomain verification router
paths:
  - "tests/verification/**"
  - "tests/ephyra/**"
  - "scripts/verify/**"
  - "scripts/run_suites/hunt_*"
  - "specs/verification/**"
globs: "{tests/verification/**,tests/ephyra/**,scripts/verify/**,scripts/run_suites/hunt_*}"
alwaysApply: false
---

# Formal-Bound Verification, Fuzzing & Hunting (`verification*.rules.md`)

This family bridges proved models ([formal.rules.md](formal.rules.md)) and
traditional domain/runtime testing ([test.rules.md](test.rules.md)). It owns
`@formal-binding`, differential oracles, seeded PBT/fuzz input generators,
cost/temporal hunting, and thin cross-layer verification orchestration.

## Subdomain Router

| Rule file | Owns |
|---|---|
| [verification_rendering.rules.md](verification_rendering.rules.md) | Stateful rendering performance lanes: promotion order, wrong-pixel blocking, ring gates, review checklist |
| [verification_shader.rules.md](verification_shader.rules.md) | Shader translation verification: formal shader/IR proofs, stateless transforms, offline AGX disassembly (`R-VERIF-9`), D3DBC `batch-gate`, MSL↔Direct AIR parity, GPU pixel grounding |

## Ownership (`R-VERIF-41.4`–`41.6`)

- Keep domain-scoped unit specs, domain PBT (`*_prop_spec.cpp`), and domain GPU
  oracles (`*_gpu_spec.mm`) inside `tests/native/<domain>/`.
- Consolidate cross-cutting formal-bound verification and test-input generation
  under `tests/verification/`:
  - `tests/verification/differential/` — Lean oracle ↔ C++ differential specs
    and TLC counterexample projection/replay (currently staged under
    `tests/native/metal/*_lean_differential_prop_spec.cpp`).
  - `tests/verification/fuzz/` — seeded Rust PBT/fuzz generators, C ABI
    adapters, and minimized promoted `seeds/` (currently staged at
    `tests/ephyra/`).
  - `tests/verification/hunt/` — deterministic cost/temporal search generators,
    workload profiles, and provenance manifests (currently staged at
    `scripts/run_suites/hunt_{ephyra,temporal}.py` and
    `agents/skills/workload-hunt/assets/`).
- Production code generation (`formal/generator/` → `src/*/generated/`) MUST
  never live inside `tests/`.
- Orchestration stays thin in `.mise.toml` (`verify:*`) + `scripts/verify/`,
  delegating to `formal/`, `tests/`, and `experiments/` (no second top-level
  `harness/` directory).

## `@formal-binding` & Differential Oracles

- Annotate model-bound pure C++ headers under `src/` with `@formal-binding`
  referencing the `formal/MANIFEST.toml` domain, Lean module, and/or TLA+
  model, and pair safety invariants with `DXMT9_ASSERT` (`R-VERIF-6.3`).
- Drive production C++ headers and compiled formal oracles
  (`dxmt9-ring-lean-oracle`, `dxmt9-state-lean-oracle`,
  `dxmt9-formal-lean-oracle`, `dxmt9-semantics-lean-oracle`) on identical
  boundary and seeded traces. Never duplicate policy formulas inside tests.
- Classify any mismatch as a production bug or harness/oracle defect, preserve
  the concrete failing trace, and minimize every production defect into a
  permanent Cargo-free regression under `tests/native/`.

## Seeded PBT, Fuzzing & Input Generators (`tests/ephyra/` -> `tests/verification/fuzz/`)

- Keep Cargo/Rust fuzz drivers isolated from default native and cross-Wine
  builds (`R-VERIF-8.2`). Default manifest audits must run with zero Cargo
  dependency (`dxmt9-ephyra-manifest-check`).
- Assert independent properties at each observable step and at drain; report
  seed, case index, step, and first mismatch. Keep malformed-wire mutations
  separate from valid semantic histories.
- Require positive scenario hits (`require_hits!`) — a run that never reaches
  the required alias, wrap, rejection, or completion is incomplete even when
  assertions pass.
- Check zero warm-path C++ heap allocations after setup/warm-up on hot
  differential targets.
- Preserve concrete traces before changing generators and replay from clean
  initial state. Follow the
  [graduation procedure](../../tests/ephyra/README.md#graduate-discoveries):
  minimize into `seeds/`, record `[[campaign]]` and `[[seed]]` in
  `MANIFEST.toml`, and add a Cargo-free `tests/native/` regression carrying
  `[ephyra-provenance]` (`campaign_id`, `seed`, `seed_sha256`).
- Never commit raw `.profraw`/`.profdata`, Cargo `target/`, or unminimized
  dumps.

## Cost-Guided & Temporal Schedule Hunting

- Follow the [cost search protocol](../../specs/verification/spec.md#cost-guided-search)
  and [temporal campaign rules](../../tests/ephyra/README.md#search-temporal-schedules).
- Keep **correctness failures**, **hard budget violations**, and **valid
  expensive cases** strictly separate. Preserve paired inputs, raw counts, and
  per-objective maxima before reducing a case.
- Record workload capture provenance (`PROVENANCE.json`, `BENCHMARKS.json`) and
  check `workload_provenance.py --check-index` before committing.
- Project supported TLC counterexamples onto native mutant checks and preserve
  model, configuration, and witness together on replay.
- Coverage-instrumented, sanitizer-enabled, or differential runs never supply
  benchmark timing evidence; promote worst-case stress seeds into clean
  release `dxmt9-bench` runs (`R-BENCH-8.*`).

## Current Staging Commands

```sh
meson test -C build dxmt9-ring-lean-differential-spec dxmt9-state-lean-differential-spec dxmt9-formal-lean-differential-spec dxmt9-semantics-lean-differential-spec
meson test -C build dxmt9-ephyra-manifest-check dxmt9-test-check-ephyra-manifest dxmt9-test-hunt-ephyra dxmt9-test-temporal-hunt
meson test -C build dxmt9-pe-query-stall-prop-spec dxmt9-pe-query-cost-prop-spec
```
