---
description: Unbounded theorem proving (Lean 4) hygiene, independent semantic modeling, raw API bitmask rules, and formal-to-code reflection generation
paths:
  - "formal/lean/**"
  - "formal/generator/**"
  - "src/**/generated/**"
  - "scripts/check/verify_lean_*.sh"
globs: "{formal/lean/**,formal/generator/**,src/**/generated/**,scripts/check/verify_lean_*.sh}"
alwaysApply: false
---

# Formal Theorem Proving (`formal_proven.rules.md`)

See [formal.rules.md](formal.rules.md) for overall topology and
[specs/verification/requirements.md](../../specs/verification/requirements.md)
(`R-VERIF-17`, `21`, `22`, `41` meta-contracts; domain formal contracts live in
their owning `specs/<domain>/requirements.md`).

## Pure Lean 4 Hygiene

- Use pure `Init`/`Std` only: zero `Mathlib`, zero network fetches, zero
  `sorry`, `admit`, or custom `axiom` declarations.
- Build with `-DwarningAsError=true` and pass core-only `#print axioms`
  auditing (`propext`, `Classical.choice`, `Quot.sound` only; zero `sorryAx`).
- Separate executable `*Defs`/`*Core` modules from proof-only modules
  (`*Proofs`, `*Lemmas`, `*Sound`, `NegativeControls`, `AxiomAudit`,
  `StatementsAudit`) so `lean_exe` validators/oracles do not transitively link
  proof `.c.o` objects, and confine `import Lean` metaprogramming to
  codegen-only targets (`R-VERIF-17.3`).
- Pair `AxiomAudit.lean` with a proof-only `StatementsAudit.lean` pinning exact
  headline theorem types (including soundness, bounded-loop equivalence, and
  reflected FSM safety theorems) so refactors cannot silently weaken or vacate
  proved statements (`R-VERIF-17.4`).
- Keep Lean artifacts strictly dev/test-only: never link Lean libraries or
  runtime symbols into `d3d9.dll`, `winemetal_dxmt9.dll`, or
  `winemetal_dxmt9.so`.

## Independent Semantic Modeling

- Prove `Sem_Metal(Translate(x)) = Lift(Sem_D3D9(x))` against **independent**
  source-API (`Sem_D3D9`) and target-API (`Sem_Metal`) semantic definitions over
  exact rational/integer arithmetic — never restate the C++ formula as both
  specification and proof target.
- Model API boundaries directly from **raw D3D9 `DWORD` bitmasks and enum
  values** (covering combined and undocumented flag combinations such as
  `D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE`), never from pre-decoded booleans that
  hide PE↔Unix decoding drift.
- Route PE and Unix through one shared pure decoder header under
  `src/d3d9/wire/` so both binaries consume the exact proved semantics.
- Pair bug-prone optimizations or API quirks with named negative-control
  theorems refuting the broken formula at proof-check time.

## Structured C++23 Reflection & Extractor TCB Defense (`R-VERIF-22.5`–`22.12`)

Follow the five-pillar Verified Functional Core / Thin Imperative Shell
contract in [specs/verification/cpp-reflection/spec.md](../../specs/verification/cpp-reflection/spec.md):

- **Declarative header units (`R-VERIF-22.10`):** Author new and migrated
  reflection headers with `dxmt9_cpp_header%` (`CppDecl` AST, shared
  `HeaderSymTab`, automatic `#include` inference) rather than `List String`
  templates repeating `ctors`/`structs`/`using`/cast clauses.
- **Kernel-derived types, bounded loops & pure FSMs (`R-VERIF-22.5`–`22.6`):**
  Emit standard-layout POD `struct`s, closed `enum class`es, trivial tagged-POD
  effects, non-recursive bounded `for` loops (`Fin.foldl`), and pure
  `step(State, Event) -> StepResult{NextState, Effect}` transitions directly
  from Lean kernel declarations. Do not introduce new reflected APIs with
  `>= 4` flat `bool` parameters or untyped integer action ordinals.
- **Shallow C++23 shells (`R-VERIF-22.7`–`22.8`):** Host reflected FSMs behind
  1-layer `FormalFsm<Model, EffectOps>` (`src/d3d9/wire/d3d9_formal_fsm.hpp`)
  enforcing exhaustive `switch` dispatch via C++23 `requires` concepts and
  `-Werror=switch` (no silent `default:`), and use zero-cost `SeqId<Tag>`
  domain wrappers. Keep `wire/generated/` and shells free of Metal, ObjC++,
  `<windows.h>`, heap allocation, `std::function`, virtual dispatch, RTTI, and
  `std::variant`/`std::visit` on hot paths.
- **Extractor TCB defense (`R-VERIF-22.11`):** `CppExtract.lean` is an
  unverified TCB translator. Prefer fixed-width `UInt8`–`UInt64`/`Int32`/
  `Int64`/`BitVec` over unbounded `Nat` in new reflected kernels (minimizing
  `wide64` overrides and wrap mismatches), and pair every newly reflected
  function/loop/FSM with a boundary-value Lean-oracle ↔ extracted-C++
  differential spec under `tests/verification/property/`.
- **Generated layout/ABI guards (`R-VERIF-22.12`):** Emit compile-time
  `static_assert` invariants (`is_trivially_copyable`, `is_standard_layout`,
  plus `sizeof`/enumerator cardinality for ABI-pinned types) directly in
  generated headers so drift fails all four lockstep `-Werror` builds.

## Three-Tier Formalization Scope (`R-VERIF-22.4`)

1. **Tier 1 (`formal/generator/` + `Dxmt9Semantics/Codegen/` → `src/*/generated/*.generated.hpp`)**:
   Make Lean 4 the single source of truth for reflected types, finite decision
   tables, bounded scans, and pure FSM transitions. Emit zero-overhead C++23
   `constexpr` headers containing only standard freestanding/POD headers
   (`<algorithm>`, `<array>`, `<cstdint>`, `<optional>`, `<span>`,
   `<string_view>`, `<type_traits>`) and owning domain leaf types (no ObjC,
   Metal, `<windows.h>`, or Lean FFI). Enforce byte-exact zero drift via
   `formal/generator/generate.py --check --lean --strict`.
   - Frozen wire ordinals/bitmasks (`D3DCMPFUNC`, `D3DBLEND`, `D3DCULL`,
     `D3DSTENCILOP`, `D3DLOCK_*`, `D3DDECLUSAGE`): index `std::array` directly.
   - Internal evolving enums (`core::Format::*`, `metal_base::PixelFormat::*`):
     emit symbolic C++ enum labels.
2. **Tier 2 (`Dxmt9*/OracleMain.lean` & `Dxmt9*Validator` → differential/certified tests)**:
   Unbounded, rational, or structured pure algorithms (`halfPixelFixup`,
   `def`-overlay folds, `VSOutLayout`, ring/pass/lifetime models, and certified
   D3DBC/AIR/MSL/TBDR/Cross validators) export executable Lean oracles and
   validators checked identically against production C++ by
   [verification.rules.md](verification.rules.md) differential specs.
3. **Tier 3 (Hardware grounding)**:
   Real Metal GPU oracle specs (`*_gpu_spec.mm`) ground the formalized
   `Sem_Metal` axioms on Apple Silicon hardware.

## Applicable Domains & Canonical Commands

Applies to relocated legacy rings (`R-VERIF-10`), Tier 1–3 stateful/shader
policy tables (`R-VERIF-11`–`17`), API semantic translation (`R-VERIF-18`–`40`),
certified compiler/TBDR validators (`Dxmt9{Air,Msl,D3dbc,Tbdr,Cross}Validator`),
`Dxmt9D3d8`, and all domain-owned formal obligations using the
`F-<DOMAIN>-<N>.<M>` prefix (`F-CORE-*`, `F-QUERY-*`, `F-CAPS-*`,
`F-SHADER-*`, `F-REC-*`, `F-BACK-*`, `F-WSI-*`, `F-CFG-*`, `F-TRACE-*`;
`R-VERIF-41.1`).

```sh
# Primary runner & drift-check commands:
bash scripts/run_python.sh formal/prove.py --lean all
bash scripts/run_python.sh formal/generator/generate.py --check --lean --strict
# Meson equivalents (exit 77 locally when lake is absent; CI --strict fails):
meson test -C build dxmt9-verify-lean-rings dxmt9-verify-lean-formal dxmt9-verify-lean-semantics
meson test -C build dxmt9-verify-lean-air-validator dxmt9-verify-lean-tbdr-validator dxmt9-verify-lean-cross-validator
```

## Explicit Exclusions

Lean 4 proofs and C++23 reflection (`R-VERIF-17.2`, `R-VERIF-22.9`) do not
prove multi-thread interleavings, ARM64/x86 weak-memory reordering, lock
ordering, thread scheduling fairness, liveness, Metal driver internals, IEEE
rounding differences, concrete shader ABI bytes, resource contents, final
pixels, or wall-clock performance. Concurrency and liveness belong exclusively
to [formal_temporal.rules.md](formal_temporal.rules.md).
