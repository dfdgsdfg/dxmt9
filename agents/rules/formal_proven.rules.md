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
  headline theorem types so refactors cannot silently weaken or vacate proved
  statements (`R-VERIF-17.4`).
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

## Three-Tier Formalization Scope (`R-VERIF-22.4`)

1. **Tier 1 (`formal/generator/` → `src/*/generated/*.generated.hpp`)**:
   Make Lean 4 the single source of truth for finite total decision tables and
   classifications. Emit zero-overhead C++23 `constexpr` headers containing only
   standard headers (`<array>`, `<cstdint>`) and owning domain leaf types (no
   ObjC, Metal, `<windows.h>`, or Lean FFI). Enforce byte-exact zero drift via
   `--check`.
   - Frozen wire ordinals/bitmasks (`D3DCMPFUNC`, `D3DBLEND`, `D3DCULL`,
     `D3DSTENCILOP`, `D3DLOCK_*`, `D3DDECLUSAGE`): index `std::array` directly.
   - Internal evolving enums (`core::Format::*`, `metal_base::PixelFormat::*`):
     emit symbolic C++ enum labels.
2. **Tier 2 (`formal/lean/Oracles/` → differential tests)**:
   Unbounded, rational, or structured pure algorithms (`halfPixelFixup`,
   `def`-overlay folds, `VSOutLayout` extra slots, ring/pass/lifetime models)
   export executable Lean oracles checked identically against production C++ by
   [verification.rules.md](verification.rules.md) differential specs.
3. **Tier 3 (Hardware grounding)**:
   Real Metal GPU oracle specs (`*_gpu_spec.mm`) ground the formalized
   `Sem_Metal` axioms on Apple Silicon hardware.

## Applicable Domains & Current Staging Commands

Applies to relocated legacy rings (`R-VERIF-10`), Tier 1–3 stateful/shader
policy tables (`R-VERIF-11`–`17`), API semantic translation (`R-VERIF-18`–`40`),
and all domain-owned formal obligations using the `F-<DOMAIN>-<N>.<M>` prefix
(`F-CORE-*`, `F-QUERY-*`, `F-CAPS-*`, `F-SHADER-*`, `F-REC-*`, `F-BACK-*`,
`F-WSI-*`, `F-CFG-*`, `F-TRACE-*`; `R-VERIF-41.1`).

```sh
# Primary runner & drift-check commands:
scripts/run_python.sh formal/prove.py --lean all
scripts/run_python.sh formal/generator/generate.py --check --lean
# Meson equivalents (exit 77 locally when lake is absent; CI --strict fails):
meson test -C build dxmt9-verify-lean-rings dxmt9-verify-lean-formal dxmt9-verify-lean-semantics
```

## Explicit Exclusions

Lean 4 proofs do not prove ARM64/x86 hardware weak-memory reordering, thread
scheduling fairness, Metal driver internals, IEEE rounding differences, concrete
shader ABI bytes, resource contents, final pixels, or wall-clock performance.
