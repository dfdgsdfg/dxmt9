---
description: Evidence-first correctness workflow for stateful rendering performance changes
paths:
  - "src/dxmt9/**"
  - "src/d3d9/{pe,provider,wire}/**"
  - "tests/native/{pe,bridge,metal,resources,present}/**"
  - "tests/ephyra/**"
  - "tests/shader_runner/**"
  - "specs/backend/**"
  - "specs/verification/**"
globs: "{src/dxmt9/**,src/d3d9/{pe,provider,wire}/**,tests/native/{pe,bridge,metal,resources,present}/**,tests/ephyra/**,tests/shader_runner/**,specs/backend/**,specs/verification/**}"
alwaysApply: false
---

# Rendering Correctness for Performance Lanes

Stateful rendering optimizations can pass API validation and short native tests
while emitting wrong pixels only after a rare state sequence. Treat formal or
exhaustive refinement as the first correctness layer, and use long wild runs as
discovery/final integration evidence. The normative contract is
`specs/verification/requirements.md` (`R-VERIF-1.5`–`1.8`, `R-VERIF-6.4`),
`specs/verification/ring-proofs/requirements.md` (`R-VERIF-10.1`–`10.9`),
`specs/verification/formal-proofs/requirements.md` (`R-VERIF-11.1`–`17.2`), and
`specs/verification/semantic-proofs/requirements.md` (`R-VERIF-18.1`–`22.4`).
Use [test selection and replay](test.rules.md) for generated cases and
temporal controls, and [first-class formal verification](formal_verification.rules.md)
for the overall `specs/ -> formal/ -> src/ -> tests/` topology,
`generator` ↔ `generated` symmetry, and `@formal-binding` convention. A
high-cost input can motivate a change before this sequence begins. Promotion
still requires the applicable layers below.

## When the Formal Layer Is Required

Use bounded TLA+ refinement (`specs/verification/tla/`) for concurrency,
interleavings, and liveness, and unbounded Lean 4 + executable differential
oracle proofs (`specs/verification/lean/`) for parametric invariants, arithmetic
bounds, and arbitrary-length trace refinement when a lane changes any of these:

- **Rings (`R-VERIF-10`, active gate):** Shared Command Ring, Shared Upload Ring
  + consumer tracker, UMA Constant & UP Ring, Metal Shared Bump Ring policy /
  reuse buckets, or Dynamic Buffer Rename & Packed Direct Ring;
- **Tier 1 rendering state & passes (`R-VERIF-11`–`12`):** draw-time
  binding/state shadow, Direct PSO memo, constant dirty-mask / chunk-cut
  settlement, pass load/store/clear elision, cross-chunk render graph, TBDR
  hoisting, subpass fusion, or explicit Metal 4 barriers;
- **Tier 2 lifetime, queries & wire validation (`R-VERIF-13`–`15`):**
  sequence-ID / replay-waterline resource retirement, generation-tagged slot
  tables, warm pin cache, query lifecycle / replay receipts / stall-kick, or
  V2 wire chunk validation;
- **Tier 3 shader policy tables (`R-VERIF-16`):** AIR sampler cache-axis
  projection, direct VS constant-bank slot/upload decisions, dual-backend
  key isolation, or `ps_3_0+` FFP fog/alpha gating;
- **API semantic translation (`R-VERIF-18`–`22`):** D3D9-to-Metal coordinate /
  half-pixel / `POSITIONT` / `VPOS` / cull / depth-bias transforms, shader
  `def`-overlay / address-clamp / ALU / `FsVolatile` / FFP fog / SM3.0 varying
  lowering, or format / swizzle / blend / stencil / compare / write-mask /
  `D3DLOCK_*` bitmask-precedence tables — prove
  `Sem_Metal(Translate(x)) = Lift(Sem_D3D9(x))` against independent source and
  target API models instead of self-testing the C++ formula. For finite total
  lookup tables (`R-VERIF-22`), make Lean 4 the single source of truth via
  `dxmt9-semantics-codegen` (`scripts/codegen/gen_lean_semantics_tables.sh`)
  emitting zero-overhead `constexpr` `*.generated.hpp` headers verified for
  zero drift by `verify_lean_semantics.sh`. Always model from raw D3D9 `DWORD`
  bitmasks and enum values (including combined/undocumented flag combinations
  such as `D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE`), never from pre-decoded
  booleans that hide PE↔Unix decoding drift; route PE and Unix through one
  shared pure decoder header under `src/d3d9/wire/`;
- worker/coordinator interleavings, wakeups, joins, or failure boundaries.

Other pure value helpers outside `R-VERIF-18`–`20` may use unit/property tests.
Record the reason when formal refinement is not applicable; do not silently omit
it because the wild test is convenient.

## Required Evidence Order

1. State the serial/reference semantics and observable invariants.
2. Prove unbounded safety/refinement in Lean 4 (`specs/verification/lean/`,
   pure `Init`/`Std` only, zero `Mathlib`, zero `sorryAx`/custom axioms,
   dev/test-only) when the domain is in `R-VERIF-10`–`16`; model bounded
   concurrency, wakeups, liveness, and named negative controls in TLA+ (`TLC`).
3. Bind model transitions to C++ through shared pure headers (never duplicate
   policy logic in tests), executable Lean differential tests
   (`dxmt9-ring-lean-differential-spec` and domain peers), and Ephyra
   exploratory falsification (`tests/ephyra/`).
4. Add a deterministic GPU oracle when correctness depends on concrete shader
   layout, buffer bytes, attachments, floating point, or pixels.
5. Run supervised wild correctness tests, then measure performance/locality.

Prefer small counterexample-rich domains: two workers, two resources, and an
`A -> B -> A` state generation often cover more than a large app trace. Split
ownership/progress and binding/pixel concerns into separate models when a
single composed model would explode.

## Promotion and Failure Rules

- Keep the lane default-off while an applicable evidence layer is missing.
- A reproducible wrong pixel blocks promotion even when Metal validation and
  `gpu_command_buffer_errors` are clean.
- Reduce every wild counterexample into the earliest deterministic layer that
  can express it before repeating long runs.
- State model exclusions explicitly. Neither Lean 4 nor TLA+ proves ARM64/x86
  hardware weak-memory reordering, Metal driver behavior, shader ABI bytes,
  resource contents, floating-point output, or final pixels.
- For any change to the five ring families (`R-VERIF-10`), `dxmt9-verify-lean-rings`
  (core-only axioms, zero `sorryAx`) and `dxmt9-ring-lean-differential-spec`
  MUST pass alongside the matching TLA+ and Ephyra `ring-proof` checks before
  promotion.
- Runtime assertions, mismatch counters, and liveness watchdogs are cheap
  production monitors, not substitutes for refinement or GPU readback.
- Update the owning `specs/<topic>/gap.md` when any required model, code-binding
  pin, GPU oracle, or wild promotion evidence is missing.

## Review Checklist

- Can the optimization be described as a refinement of the serial stream?
- Does every fallback happen before visible side effects, or fail-stop after?
- Are cached/bound generations correct at every emitted draw, not only at the
  first draw of a pass or child?
- Are model actions tied to production predicates and code owners?
- Do API-boundary models start from raw D3D9 bitmasks/enums (covering combined
  or undocumented flag subsets) rather than pre-decoded booleans, with PE and
  Unix sharing a single pure decoder?
- Does the GPU fixture prove the changed path executed and compare a meaningful
  output, rather than only checking for non-black output or API errors?
- Is the wild run the final evidence layer rather than the only oracle?

See `agents/rules/debug_xcode_metal.rules.md` for capture/readback operations and
`agents/rules/test_wild.rules.md` for supervised integration runs.
