---
type: "Spec"
title: "Structured Lean 4 C++23 Reflection & Template-Enforced Formal Binding"
description: "Meta-specification for extracting typed POD structs, closed enums, bounded loops, and pure FSM step functions from Lean 4 into shallow C++23 concept-constrained binding shells."
tags: [specs, verification, lean4, codegen, cpp23, formal-binding]
---

# Structured Lean 4 C++23 Reflection & Template-Enforced Formal Binding

## Overview

This meta-specification defines how dxmt9 extends Lean 4 kernel-`Expr` C++23
reflection (`R-VERIF-22.1`–`22.4`) and C++23 binding templates to eliminate
recurring formal-to-implementation drift and maintenance stalls (`R-VERIF-22.5`–`22.9`).

Scalar `dxmt9_cpp_fn%` extraction already eliminates many hand-transcribed
predicates, yet four structural drift modes persist:

1. **Fragmented scalar extraction with duplicated C++ wrapper logic:** policy
   planners and scanners such as `planDirectRingWithBudget`,
   `directRingPlanBytes`, and `selectDiscardRenameSlot` in
   `src/dxmt9/resources/policy/dxmt9_buffer_rename_ring.hpp` call Lean-extracted
   helpers inside hand-written C++ loops and constants
   (`kPackedDirectRingPageBytes`, `kDirectRingMaxSize`).
2. **Boolean blindness and untyped ordinal returns:** generated functions such
   as `canEmitInPassClearGuard` and `decideClearLoweringAction` in
   `src/dxmt9/metal/generated/dxmt9_tbdr_pass_tables.generated.hpp` accept flat
   `bool` parameter lists and return raw `std::uint8_t` action codes, allowing
   caller argument swaps or unhandled return values to compile silently.
3. **Guard-only extraction with hand-written C++ state mutation:** stateful
   owners such as `PeDirectRingSlabLease` in
   `src/d3d9/pe/resources/d3d9_pe_direct_ring_lease.hpp` invoke Lean-extracted
   stamp calculations inside hand-written mutation methods
   (`stampOutgoingSlab`, `selectRetiredSlab`, `commitSlabSwitch`,
   `exitToFallback`), allowing guards and state updates to diverge.
4. **Heavy manual codegen mapping boilerplate:** `formal/lean/Dxmt9Semantics/Codegen/Metal.lean`
   and `formal/lean/Dxmt9Semantics/Codegen/Wire.lean` manually restate C++
   struct, enum, and constructor string mappings for every reflected definition,
   multiplying edit latency whenever a Lean model evolves.

Companions:

- [requirements](../requirements.md) — normative meta-contracts (`R-VERIF-17`, `R-VERIF-21`, `R-VERIF-22.1`–`22.10`).
- [parent verification spec](../spec.md) — Lean 4 proof suites, TLA+ execution limits, and reflection pipeline.
- [gap tracker](../gap.md) — active implementation status.
- [decision log](../log.md) — accepted architectural rationale.
- [memory-lifetime spec](../../backend/memory-lifetime/spec.md) — Pilot 1 consumer (`RenameRing`, DirectRing budget planner).
- [pass-lowering spec](../../backend/pass-lowering/spec.md) — Pilot 2 consumer (TBDR clear/pass lowering decisions).

## Context & Boundaries

The reflection pipeline keeps a strict acyclic boundary (`R-VERIF-41.3`):
`specs/ -> formal/ -> src/ -> tests/`. Concurrency, atomic memory ordering,
and multi-agent interleavings remain outside Lean C++ reflection and stay
exclusively with TLA+/TLC and TLAPS (`R-VERIF-22.9`).

| Component | Location | Owned Responsibility | Explicitly Excluded |
|---|---|---|---|
| Lean 4 kernel definitions | `formal/lean/Dxmt9*/` | Single source of truth (SSOT) for typed `structure` inputs/states, closed `inductive` enums/effects, bounded scans, and pure FSM `step` functions. | Runtime DLL/SO linkage, ObjC++/Metal types, weak-memory concurrency proofs. |
| Kernel-`Expr` C++23 extractor | `formal/lean/Dxmt9Semantics/Codegen/CppExtract.lean`, `formal/generator/generate.py` | Compiles Lean kernel types and definitions directly into header-only C++23 `constexpr` headers with zero-drift `--check` verification. | Importing `Lean` into runtime validators or differential oracles (`R-VERIF-17.3`). |
| Generated reflection headers | `src/d3d9/wire/generated/`, `src/dxmt9/metal_base/generated/`, `src/dxmt9/metal/generated/`, `src/dxmt9/shader/generated/` | Boundary-safe, trivial POD `struct`, `enum class`, tagged-POD effect, and `constexpr` function definitions (`wire/generated/` remains strictly PE-safe). | Hand-edits, heap allocation, `<windows.h>`, ObjC/Metal APIs, or Lean FFI. |
| Shallow C++23 binding shells | Shared PE-safe / domain headers under `src/` | 1-layer `FormalFsm<Model, EffectOps>` shell, exhaustive `switch` effect dispatch enforced by `requires` concepts, and zero-cost `SeqId<Tag>` strong-type wrappers. | Deep template metaprogramming, virtual dispatch, `std::variant`/`std::visit` on hot paths. |
| Production `EffectOps` & test `MockOps` | `src/` and `tests/` | Side-effect execution (Metal/PE/atomic writes) vs. deterministic recording/oracle verification over the exact same shell instantiation. | Duplicating FSM transition guards or state updates outside `Model::step`. |
| TLA+/TLC + TLAPS & concurrency primitives | `formal/tla/` and audited lock-free headers under `src/` | Multi-agent interleavings, atomic acquire/release ordering, lock ordering, liveness, and named counterexamples. | Being replaced by single-threaded Lean C++ codegen claims. |

```mermaid
flowchart LR
    LeanDefs["Lean 4 Kernel Defs (Types, Loops, FSM step)"]
    Extractor["CppExtract.lean + generate.py"]
    GenHeaders["src/*/generated/*.generated.hpp (POD + constexpr)"]
    Shell["Shallow C++23 Shell (FormalFsm, Concept Dispatch, SeqId)"]
    ProdOps["Production EffectOps (PE / Metal)"]
    MockOps["Test / Differential MockOps"]
    TlaModels["TLA+ / TLC / TLAPS (formal/tla/)"]
    Primitives["Audited Concurrency Primitives"]

    LeanDefs --> Extractor
    Extractor -->|"--check zero drift"| GenHeaders
    GenHeaders --> Shell
    Shell --> ProdOps
    Shell --> MockOps
    TlaModels -->|"bounds & invariants"| Primitives
```

## Constraints & Solution Strategy

### 1. Kernel-Driven Type Reflection (`R-VERIF-22.5`)

The extractor (`CppExtract.lean`) **MUST** derive C++23 type declarations
directly from Lean kernel declarations rather than requiring hand-maintained
C++ type/constructor strings in `Codegen/*.lean`:

- **Flat/nested Lean `structure` -> POD `struct`:** emit standard-layout
  aggregates with default member initializers so C++23 callers use named
  designated initializers instead of positional argument lists.
- **Finite nullary Lean `inductive` -> closed `enum class`:** emit scoped
  enumerations with an explicit fixed-width unsigned underlying type matching
  domain wire/internal boundaries.
- **Payload-carrying finite sum/effect `inductive` -> trivial POD tagged
  struct:** emit `{ Tag tag; Payload payload; }` (trivially copyable,
  exception-free, RTTI-free, `std::variant`-free) so effect payloads remain
  zero-overhead and PE/ObjC++ safe.
- **Anti-boolean-blindness rule:** new reflected APIs **MUST NOT** expose
  `>= 4` flat `bool` parameters or untyped integer action ordinals where a
  reflected input `struct` and closed `enum class` / tagged effect POD apply.
- **Reduced mapping boilerplate:** manual `ctors(...)` and `structs(...)`
  clauses **SHOULD** be restricted strictly to mapping onto pre-existing
  external or evolving internal C++ enums (such as `core::Format` or
  `metal_base::PixelFormat`), not duplicated for Lean-owned policy types.

### 2. Bounded Iteration & Pure FSM `step` Extraction (`R-VERIF-22.6`)

The extractor **MUST** support whole-algorithm reflection so callers do not
re-author loops or state mutations in C++:

- **Bounded folds and scans:** compile deterministic bounded iteration
  (`Fin.foldl`, fixed-bound countdown loops, and bounded slice/array scans) into
  explicit C++ `for` loops with compile-time-checkable upper bounds, zero
  recursion, and zero heap allocation.
- **Exact arithmetic preservation:** emitted loop bodies and transitions
  **MUST** preserve Lean arithmetic semantics (zero-guarded division, explicit
  unsigned wrapping or saturating arithmetic, zero C++ signed-overflow UB),
  backed by compile-time elaborator regression theorems in `CppExtract.lean`.
- **Full pure FSM `step` functions:** model stateful policy transitions as
  `step(State, Event) -> StepResult{NextState, Effect}` so transition guards
  and state updates live in one single proved Lean definition rather than
  splitting guard predicates (Lean) from mutations (C++).

### 3. Shallow C++23 Concept-Constrained FSM Shells & Exhaustive Effect Dispatch (`R-VERIF-22.7`)

Reflected FSMs **MUST** be hosted behind a minimal, 1-layer C++23 policy shell:

- **Encapsulated state mutation:** `FormalFsm<Model, EffectOps>` stores
  `Model::State` privately, exposes read-only `const State& state() const noexcept`
  access, and restricts all mutations to `dispatch(Event)`.
- **Exhaustive effect dispatch:** a C++23 `requires` concept
  (`EffectHandlerFor<Ops, Effect>`) verifies at compile time that `EffectOps`
  implements every handler required by `Model::Effect`. The generated or
  shell-owned `switch (effect.tag)` **MUST** enumerate every valid enumerator
  under `-Werror=switch` with **NO** silent `default:` arm swallowing newly
  added Lean effect variants.
- **Single-path production & test binding:** production code and native
  unit/property/differential tests **MUST** instantiate the same `FormalFsm`
  shell with production `EffectOps` vs. recording `MockOps`. Dispatch **MUST**
  remain `vtable`-free, `noexcept`, and inlineable.

### 4. Strong-Typed Domain Tokens & Hot-Path / 4-Way Build Guardrails (`R-VERIF-22.8`)

- **Zero-cost strong types:** wrap sequence domains and indices in thin tagged
  POD templates (`SeqId<Tag>`, slab indices) satisfying
  `sizeof(Wrapper) == sizeof(Raw)`, `std::is_trivially_copyable_v`,
  `constexpr`, `noexcept`, and explicit cross-domain conversion. Distinct
  domains (`ProducerSeq`, `SubmittedSeq`, `CompletedSeq`, `GpuWaterlineSeq`)
  **MUST NOT** implicitly convert or compare across tags.
- **Boundary & PE hygiene:** generated headers under `src/d3d9/wire/generated/`
  and shared template shells **MUST** include only standard C++ freestanding/POD
  headers (`<array>`, `<cstdint>`, `<span>`, `<type_traits>`) plus owning
  domain leaf types — zero Metal, ObjC++, `<windows.h>`, or Lean runtime
  headers.
- **Hot-path DOD limits:** per-draw and per-lock paths **MUST NOT** introduce
  heap allocations, `std::function`, virtual dispatch, RTTI, or
  `std::variant`/`std::visit` inside reflected binding shells.
- **Template depth & 4-way build discipline:** binding shells **MUST** stay
  shallow (1-layer policy/concept wrappers); deep template metaprogramming and
  expression templates are forbidden so ObjC++ (`.mm`) parsing stays clean and
  the four lockstep staging builds (`build/`, `build-x86_64-builtin/`,
  `build-win32-x64-builtin/`, `build-win32-x86-builtin/`) remain fast under
  `-Werror`.

### 5. Concurrency & TLA+ Boundary (`R-VERIF-22.9`)

Lean C++23 reflection governs deterministic single-threaded value transforms,
bounded scans, and pure state transitions. It **MUST NOT** be cited as proof of
concurrent correctness:

- Multi-thread interleavings, C++ atomic acquire/release memory ordering, lock
  ordering, OS scheduling fairness, and progress/liveness remain exclusively
  owned by TLA+/TLC + TLAPS models under `formal/tla/` paired with TSan and
  trace-replay tests.
- Cross-thread state access **SHOULD** be confined behind a small audited set
  of concurrency primitive templates (for example, SPSC command/upload rings
  and monotonic sequence waterlines) so raw atomic operations stay minimal and
  aligned 1:1 with TLA+ actions.

### 6. Declarative Header-Unit Compilation, Shared Symbol Table & Typed C++ AST (`R-VERIF-22.10`)

Independent string-returning macros (`dxmt9_cpp_enum%`, `dxmt9_cpp_struct%`,
`dxmt9_cpp_fn%`) eliminate individual hand-written formulas, yet still leave
`Codegen/{Wire,Metal,Config}.lean` concatenating `List String` fragments and
repeating `ctors(...)`, `structs(...)`, `using(...)`, field-cast arrays, and
`#include` directives per function.

New and migrated headers **MUST** instead be compiled as one declarative header
unit via `dxmt9_cpp_header%` backed by a typed C++ header AST (`CppDecl`) and
a header-scoped shared symbol table (`HeaderSymTab`):

- **Single declaration, automatic propagation:** `export_enum`, `export_struct`,
  `export_const`, and `export_fn` register into `HeaderSymTab` so subsequent
  declarations automatically inherit `ctorMap`, `structMap` + field casts,
  `typeMap`, intra-header `callMap`, and default return initializers. Explicit
  per-function clauses override `HeaderSymTab` entries by key without causing
  duplicate-key errors (for example, preserving fail-closed `default` arms).
- **Typed AST & automatic `#include` inference:** the unit renders `CppDecl`
  nodes (`comment`, `constDecl`, `enumDecl`, `structDecl`, `fnDecl`, `rawDecl`)
  and infers standard headers (`<algorithm>`, `<array>`, `<cstdint>`,
  `<optional>`, `<span>`, `<string_view>`) directly from rendered text,
  allowing explicit `includes(...)` solely for legacy `raw_expr` LUT splices
  during migration.
- **Fixed-width boundary preference:** new boundary Lean `structure` types
  **SHOULD** use fixed-width integer types (`UInt8`/`UInt16`/`UInt32`/`UInt64`/
  `Int32`/`Int64`) where proof ergonomics allow so field-width overrides vanish
  entirely; existing `Nat`-based models **MAY** use declarative overrides.
- **Incremental coexistence:** legacy `dxmt9_cpp_fn%` blocks remain valid
  during per-header migration and **MUST** keep passing byte-exact `--check`
  zero-drift checks.

## Building Blocks & Pilot Scope

| Building Block | Location / Symbols | Role |
|---|---|---|
| Kernel-`Expr` type/loop/FSM & header-unit compiler | `formal/lean/Dxmt9Semantics/Codegen/CppExtract.lean` (`dxmt9_cpp_header%`, `CppDecl`, `HeaderSymTab`) | Emits whole headers with shared symbol table, auto-inferred `#include`s, POD `struct`, closed `enum class`, bounded `for` loops, and pure `step` functions directly from Lean kernel `Environment`. |
| Initial header-unit migration wave | `Codegen/Config.lean` (`emitConfigPolicyTablesHeader`), `Codegen/Metal.lean` (`emitPolicyTablesHeader`), `Codegen/Wire.lean` (`emitLockFlagsHeader`) | Replaces `List String` assembly and duplicated `ctors`/`structs`/`using`/cast clauses across 3 production headers (`R-VERIF-22.10`). |
| Unified drift checker | `formal/generator/generate.py` | Regenerates and enforces byte-exact `--check --lean --strict` parity across `src/*/generated/`. |
| Shallow FSM & strong-type shell headers | Shared PE-safe header under `src/` (`FormalFsm`, `EffectHandlerFor`, `SeqId<Tag>`) | Zero-overhead state encapsulation, exhaustive effect dispatch, and sequence-domain type safety. |
| Pilot 1 — DirectRing planner & rename scan | `formal/lean/Dxmt9Rings/RenameRing.lean` -> `src/dxmt9/metal_base/generated/dxmt9_policy_tables.generated.hpp` -> `src/dxmt9/resources/policy/dxmt9_buffer_rename_ring.hpp` (`planDirectRingWithBudget`, `directRingPlanBytes`, `selectDiscardRenameSlot`) | Validates kernel `struct`/constant/bounded-loop extraction by absorbing duplicated C++ planner loops and constants. |
| Pilot 2 — DirectRing lease FSM & TBDR clear decisions | `formal/lean/Dxmt9Semantics/SubresourceLockFsmSemantics.lean` -> `src/d3d9/pe/resources/d3d9_pe_direct_ring_lease.hpp` (`PeDirectRingSlabLease`); `src/dxmt9/metal/generated/dxmt9_tbdr_pass_tables.generated.hpp` (`canEmitInPassClearGuard`, `decideClearLoweringAction`) | Validates pure FSM `step` + `FormalFsm<Model, EffectOps>` exhaustive dispatch and eliminates flat multi-bool/ordinal signatures. |

Broader rollout across additional `Codegen/Metal.lean` and `Codegen/Wire.lean`
surfaces **SHOULD** proceed only after both pilots demonstrate reduced manual
mapping code, zero drift, preserved hot-path assembly/DOD properties, and
acceptable 4-way `-Werror` compile times.

## Runtime Behavior

Every stateful transition routed through `FormalFsm<Model, EffectOps>` follows
one fixed sequence so state updates cannot bypass Lean guards and effects
cannot be dropped:

```mermaid
sequenceDiagram
    participant Caller as "Caller (PE / Encode / Test)"
    participant Shell as "FormalFsm<Model, EffectOps>"
    participant LeanStep as "Model::step (generated constexpr)"
    participant Dispatch as "Exhaustive switch (EffectTag)"
    participant Ops as "EffectOps (Prod / MockOps)"

    Caller->>Shell: dispatch(Event)
    Shell->>LeanStep: step(state_, event)
    LeanStep-->>Shell: StepResult{next, effect}
    Shell->>Shell: state_ = result.next
    Shell->>Dispatch: dispatchEffect(result.effect, ops_)
    Dispatch->>Ops: invoke typed handler for tag
    Ops-->>Caller: handler result / status
```

Because `state_` is updated strictly from `result.next` before dispatching
`result.effect`, handlers observe the committed post-transition state unless a
model explicitly encodes rollback/two-phase commit as separate `Event` and
`Effect` variants.

## Trade-offs / Pros & Cons

#### Approach: Kernel-extracted POD structs, bounded loops, and shallow C++23 concept FSM shells

- **Pros:** eliminates duplicated C++ planner loops and hand-written FSM mutation paths; turns missing effect handlers and sequence-domain mixups into compile-time errors under `-Werror`; cuts manual `Codegen/*.lean` string mapping; preserves zero-overhead, `vtable`-free, PE/ObjC++-safe C++23 hot paths.
- **Cons:** extends compiler-facing elaboration code in `CppExtract.lean` (requiring careful regression theorems for bounded loops and tagged-POD layout); adds shallow boilerplate when defining `EffectOps` structs in C++ callers and `MockOps` in tests; slightly increases header parsing work for concept checks across 4 lockstep builds.
- **Considered alternatives:**
  - `std::variant` + `std::visit` and deep TMP policy stacks (rejected due to compile-time bloat across 4 lockstep builds, ObjC++ friction, and poorer hot-path codegen).
  - Full Lean-to-C runtime compilation / FFI linked into dxmt9 binaries (rejected because runtime DLL/SO binaries **MUST NOT** depend on Lean runtime libraries or GC objects per `R-VERIF-17.1`).
  - Keeping flat scalar `dxmt9_cpp_fn%` extraction with hand-written C++ loops and mutation wrappers (rejected because it leaves the four observed drift and stall modes unaddressed).
- **Why this won:** combining kernel-derived POD types/loops/FSM `step` functions with 1-layer C++23 concept shells closes the exact semantic gap between Lean models and C++ callers while keeping runtime cost and dependency hygiene unchanged.

## Explicit Exclusions

Consistent with `R-VERIF-17.2` and `R-VERIF-22.9`, this reflection and binding
architecture **MUST NOT** be claimed to prove:

- ARM64/x86 weak-memory reordering or arbitrary C++ atomic data-race freedom.
- Lock ordering, deadlock freedom, or OS thread-scheduling fairness.
- Metal driver internals, compiler lowering bugs, or GPU command preemption.
- IEEE-754 floating-point ULP rounding differences across host/GPU toolchains.
- Concrete GPU resource contents, final pixel parity, or wall-clock performance.

## Verification

| Requirement | Boundary & Check | Target / Gate |
|---|---|---|
| `R-VERIF-22.5` | Kernel-derived `struct`, closed `enum class`, and tagged-POD effect emission regressions; zero drift; ban on new flat `>= 4`-bool / untyped-ordinal APIs. | Lean elaborator regression theorems in `CppExtract.lean` + `formal/generator/generate.py --check --lean --strict`. |
| `R-VERIF-22.6` | Bounded `for`-loop arithmetic/termination parity and pure FSM `step` differential oracle checks against executable Lean oracles. | `dxmt9-verify-lean-rings`, `dxmt9-verify-lean-semantics`, and `tests/verification/property/` differential specs. |
| `R-VERIF-22.7` | Positive `FormalFsm<Model, EffectOps>` tests with `MockOps` and negative compile-fail / `static_assert` concept checks proving missing effect handlers and silent `default:` bypasses are rejected. | Native C++23 unit/property specs under `tests/native/` with `-Werror=switch`. |
| `R-VERIF-22.8` | `sizeof`/`is_trivially_copyable` and non-convertibility `static_assert` checks for `SeqId<Tag>`; zero Metal/ObjC++/`<windows.h>`/`std::variant` check in `wire/generated/` and shared shells; 4-way lockstep compilation. | `build/`, `build-x86_64-builtin/`, `build-win32-x64-builtin/`, `build-win32-x86-builtin/` under `-Werror` + `dxmt9-code-style-audit`. |
| `R-VERIF-22.9` | Concurrency primitives remain validated by TLA+/TLC + TLAPS models and TSan stress specs, never substituted by Lean reflection checks. | `meson test -C build --suite tla`, `dxmt9-verify-tlaps`, and native TSan specs. |
| `R-VERIF-22.10` | Declarative `dxmt9_cpp_header%` unit regression (enum renames, nested struct field casts, intra-header `callMap`, default return, auto-inferred `#include`s); zero drift; migrated-header differential & 4-way lockstep builds. | `r22_cpp_header_unit_regression` in `CppExtract.lean`, `formal/generator/generate.py --check --lean --strict`, differential specs, and 4-way `-Werror` builds. |
| Spec hygiene | Frontmatter, relative links, index coverage, gap rows, ADR log format, and whitespace checks. | `bash scripts/run_python.sh scripts/check/audit_specs_hygiene.py --strict-gaps` and `git diff --check`. |
