---
description: Formal-bound verification, input generators, valid-grammar property/differential checks, malformed fuzzing, cost/temporal hunting, and subdomain router
paths:
  - "tests/verification/**"
  - "scripts/verify/**"
  - "specs/verification/**"
globs: "{tests/verification/**,scripts/verify/**}"
alwaysApply: false
---

# Formal-Bound Verification (`verification*.rules.md`)

This family bridges proved models ([formal.rules.md](formal.rules.md)) and
traditional domain/runtime testing ([test.rules.md](test.rules.md)). It owns
`@formal-binding`, formal-derived input generators, valid-grammar property and
differential checks, malformed/adversarial fuzzing, cost/temporal hunting, and
thin cross-layer orchestration.

## Subdomain Router

| Rule file | Owns |
|---|---|
| [verification_rendering.rules.md](verification_rendering.rules.md) | Stateful rendering performance lanes: promotion order, wrong-pixel blocking, ring gates, review checklist |
| [verification_shader.rules.md](verification_shader.rules.md) | Shader translation verification: formal shader/IR proofs, stateless transforms, offline AGX disassembly (`R-VERIF-9`), D3DBC `batch-gate`, MSL↔Direct AIR parity, GPU pixel grounding |

## When to Trigger Post-Green Fuzz & Hunt (`R-VERIF-1.9` Stage 5)

Run targeted fuzzing or hunting **after** Stage 4 (unit, `MockOps`, and
differential checks) is green whenever a change touches a high-combinatorics
surface; skip when exhaustive Stage 2–4 checks already cover the full domain:

| Changed Surface | Post-Green Trigger | Primary Target |
|---|---|---|
| Wire codec, V2 chunk parsing, handle/bounds validation | **Run** malformed-input fuzzing | `tests/verification/fuzz/` (`v2_validator`) |
| Pass DAG, TBDR reorder/fusion/clear elision, state shadow | **Run** valid-grammar C ABI PBT + cost/schedule hunt | `tests/verification/property/` + `tests/verification/hunt/` |
| Rings, lifetime/waterlines, query stall/FLUSH scheduling | **Run** temporal/cost schedule hunt + TLC replay | `tests/verification/hunt/` + `tests/verification/property/` |
| Shader SSA IR optimization passes or bitfield cache keys | **Run** optional Ephyra + lightweight `z3-solver` IR/key checks | `tests/verification/property/` + `tests/verification/fuzz/` |
| Isolated scalar/config/lookup-table edits with exhaustive proof + differential check | **Skip** (Stages 2–4 already exhaustive) | `formal/prove.py` + `tests/native/` |

## Placement Decision Table (`R-VERIF-41.4`–`41.6`)

| What you are building | Placement | Input class / oracle |
|---|---|---|
| Single-domain pure header / predicate PBT | `tests/native/<domain>/*_prop_spec.cpp` | Bounded enumeration or domain invariants (no Cargo, no Lean oracle) |
| Shared trace/schedule/mutation seed builder, shrinker, `dxmt9-v1` replay, workload profile | `tests/verification/seeds/` | Derived from `formal/` action alphabets & `Dxmt9Reduction`; separates valid vs. malformed |
| Valid-grammar Lean oracle ↔ C++ differential, cross-domain C ABI PBT, TLC counterexample projection, opt-in Ephyra + lightweight Z3 IR/key checks | `tests/verification/property/` | Valid histories/IR only, checked against executable Lean oracles, serial reference, or optional lightweight Z3 (zero LLVM/Alive2) |
| Malformed / adversarial mutation fuzzer (truncation, overlap, overflow, bad handles) | `tests/verification/fuzz/` | Invalid inputs checking pre-effect rejection, sanitizer/memory safety, promoted `seeds/` |
| Legal high-cost sequence or delayed-schedule search | `tests/verification/hunt/` | Valid workloads ranked by work-unit cost or paired excess after oracle check |

- Production code generation (`formal/generator/` → `src/*/generated/`) MUST
  never live inside `tests/`; `src/` must never depend on `tests/`.
- Orchestration stays thin in `.mise.toml` (`verify:*`) + `scripts/verify/`,
  delegating to `formal/`, `tests/`, and `experiments/` (no second top-level
  `harness/` directory).

## 1. Verification Seeds & Workload Profiles (`tests/verification/seeds/`)

- Keep valid-grammar generators strictly separate from malformed-input
  mutators so property/oracle failures are never confused with parser rejects.
- Align trace/pass shrinkers with `Dxmt9Reduction` and preserve dependencies,
  identity, scenario minima, and the exact violation (or declared cost excess)
  after reduction.
- Standardize concrete replay traces on `dxmt9-v1` starting from fresh state;
  preserve the concrete trace before editing a generator.
- Enforce positive scenario hit counts (`require_hits!`) — a run that never
  reaches the required alias, wrap, rejection, or completion is incomplete even
  when every assertion passes.
- Keep workload profiles and capture provenance (`PROVENANCE.json`,
  `BENCHMARKS.json`) with `seeds/`/`hunt/` and run
  `workload_provenance.py --check-index` before committing.

## 2. Formal-Bound Property & Differential (`tests/verification/property/`)

- Annotate model-bound pure C++ headers under `src/` with `@formal-binding`
  referencing the `formal/MANIFEST.toml` domain, Lean module, and/or TLA+
  model, and pair safety invariants with `DXMT9_ASSERT` (`R-VERIF-6.3`).
- Drive production C++ headers and compiled formal oracles
  (`dxmt9-ring-lean-oracle`, `dxmt9-state-lean-oracle`,
  `dxmt9-formal-lean-oracle`, `dxmt9-semantics-lean-oracle`) on identical
  boundary (`0`, `1`, max/near-max width, shift/div/wrap edges) and seeded
  valid traces to defend the unverified `CppExtract.lean` TCB (`R-VERIF-22.11`).
  Never duplicate policy formulas inside tests.
- For reflected FSMs hosted in `FormalFsm<Model, EffectOps>` (`R-VERIF-22.7`),
  test through the exact same shell with recording `MockOps` plus negative
  `static_assert` concept/`SeqId<Tag>` checks so missing handlers and
  cross-domain sequence mixups fail at compile time under `-Werror=switch`.
- On valid-grammar C ABI PBT (`direct_state`, `direct_encoder`,
  `pass_store_elision`, `query_lifecycle`), assert independent properties at
  every observable step and at drain, and verify zero warm-path C++ heap
  allocations after setup/warm-up.
- Project supported TLC counterexamples onto native mutant checks and preserve
  model, configuration, and witness together on replay.
- Minimize every production mismatch into a permanent Cargo-free regression
  under `tests/native/`.
- Upstream LLVM **Alive2 (`alive-tv`)** is **not** adopted (heavy LLVM build
  cost, Apple AIR dialect mismatch, and FP SMT timeouts). Instead, Ephyra
  valid-IR generators/shrinkers MAY optionally pair with lightweight Python
  **`z3-solver`** (zero LLVM dependency, opt-in dev/test-only, isolated from
  default builds per `R-VERIF-8.2`) strictly for:
  (1) `dxmt9::ir` integer/bitvector/swizzle/write-mask/DCE translation
  validation (`R-VERIF-6.5`, `R-VERIF-8.14`, `R-VERIF-28`) and
  (2) bitfield cache-key collision (`UNSAT`) checks. Graduate every minimized
  counterexample into a permanent toolchain-free regression under
  `tests/native/`.

## 3. Adversarial & Malformed Fuzzing (`tests/verification/fuzz/`)

- Test malformed bytes, truncations, overlaps, count overflows, unknown
  opcodes, and zero-generation handles for exact typed rejection **before** any
  retain/lease/backend side effect.
- Keep Cargo/Rust fuzz drivers isolated from default native and cross-Wine
  builds (`R-VERIF-8.2`). Default manifest audits must run with zero Cargo
  dependency (`dxmt9-ephyra-manifest-check`).
- Follow the
  [graduation procedure](../../tests/verification/fuzz/README.md#graduate-discoveries):
  minimize into `seeds/`, record `[[campaign]]` and `[[seed]]` in
  `MANIFEST.toml`, and add a Cargo-free `tests/native/` regression carrying
  `[ephyra-provenance]` (`campaign_id`, `seed`, `seed_sha256`).
- Never commit raw `.profraw`/`.profdata`, Cargo `target/`, or unminimized
  dumps.

## 4. Cost & Temporal Hunting (`tests/verification/hunt/`)

- Follow the [cost search protocol](../../specs/verification/spec.md#cost-guided-search)
  and [temporal campaign rules](../../tests/verification/fuzz/README.md#search-temporal-schedules).
- Keep **correctness failures**, **hard budget violations**, and **valid
  expensive cases** strictly separate. Preserve paired inputs, raw counts, and
  per-objective maxima before reducing a case.
- Coverage-instrumented, sanitizer-enabled, or differential runs never supply
  benchmark timing evidence; promote worst-case stress seeds into clean
  release `dxmt9-bench` runs (`R-BENCH-8.*`).

## Canonical Verification Commands

```sh
bash scripts/run_python.sh formal/generator/generate.py --check --lean --strict
meson test -C build dxmt9-formal-manifest-audit dxmt9-ring-lean-differential-spec dxmt9-state-lean-differential-spec dxmt9-formal-lean-differential-spec dxmt9-semantics-lean-differential-spec
meson test -C build dxmt9-ephyra-manifest-check dxmt9-test-check-ephyra-manifest dxmt9-test-hunt-ephyra dxmt9-test-temporal-hunt
meson test -C build dxmt9-pe-query-stall-prop-spec dxmt9-pe-query-cost-prop-spec
```
