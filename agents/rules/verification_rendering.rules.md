---
description: Evidence-first correctness workflow and promotion gates for stateful rendering performance lanes
paths:
  - "src/dxmt9/metal/**"
  - "src/dxmt9/resources/**"
  - "src/dxmt9/pipeline/**"
  - "src/dxmt9/present/**"
  - "src/d3d9/{pe,provider,wire}/**"
  - "tests/native/{pe,bridge,metal,resources,present}/**"
  - "specs/backend/**"
globs: "{src/dxmt9/{metal,resources,pipeline,present}/**,src/d3d9/{pe,provider,wire}/**,tests/native/{pe,bridge,metal,resources,present}/**,specs/backend/**}"
alwaysApply: false
---

# Rendering Verification & Promotion Gates (`verification_rendering.rules.md`)

Stateful rendering optimizations can pass API validation and short native tests
while emitting wrong pixels only after a rare state sequence. Treat formal or
exhaustive refinement as the first correctness layer, and use long wild runs as
discovery/final integration evidence.

This rule applies the [formal modeling rules](formal.rules.md)
([Lean 4](formal_proven.rules.md), [TLA+](formal_temporal.rules.md)) and
[formal-bound verification rules](verification.rules.md) to stateful rendering
lanes. For shader-specific verification, see
[verification_shader.rules.md](verification_shader.rules.md); for traditional
tests and profiling, see [test.rules.md](test.rules.md).

Normative contracts:
`specs/verification/requirements.md` (`R-VERIF-1.5`–`1.8`, `R-VERIF-6.4`,
`R-VERIF-17`, `21`, `22`, `41`) and domain-owned formal chapters under
`specs/backend/{requirements.md,memory-lifetime/,direct-wire-encode/,pass-lowering/,surface-ops/}`
and `specs/d3d9/{requirements.md,formats/,caps/,shader/,queries/,recorder/,wsi/}`.

## When the Formal Layer Is Required

Apply unbounded Lean 4 ([formal_proven.rules.md](formal_proven.rules.md)) for
parametric invariants, arithmetic bounds, and arbitrary-length trace
refinement, and bounded TLA+ ([formal_temporal.rules.md](formal_temporal.rules.md))
for concurrency, interleavings, wakeups, and liveness when a lane changes:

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
- **API semantic translation (`R-VERIF-18`–`40`):** coordinates / half-pixel /
  `POSITIONT` / `VPOS` / cull / depth-bias, format / swizzle / blend / stencil /
  compare / write-mask / `D3DLOCK_*`, present params, or transform matrices
  (raw D3D9 bitmasks/enums, single PE↔Unix pure decoder, zero-drift generated
  headers);
- worker/coordinator interleavings, wakeups, joins, or failure boundaries.

Other pure value helpers outside these scopes may use unit/property tests.
Record the reason when formal refinement is not applicable; do not silently omit
it because a wild test is convenient.

## Required Evidence Order (`R-VERIF-1.9`)

1. State the serial/reference semantics and observable invariants in the owning
   domain spec (`R-VERIF-41.1`).
2. Prove unbounded safety/refinement in Lean 4 (regenerating zero-drift
   `*.generated.hpp` via `formal/generator/generate.py --check --lean --strict`)
   and bounded concurrency, wakeups, liveness, and named negative controls in
   TLA+ (`TLC`/`TLAPS`).
3. Write a failing deterministic native unit, property, or
   `FormalFsm<Model, MockOps>` test (`tests/native/`) reproducing the bug or
   pinning the intended transition/effect contract **before** editing runtime
   C++/ObjC++ logic.
4. Implement production runtime wiring behind reflected headers and shallow
   `FormalFsm<Model, EffectOps>` + `SeqId<Tag>` shells (`R-VERIF-22.7`–`22.8`)
   until red tests, executable Lean differential specs (`R-VERIF-22.11`),
   `dxmt9-formal-manifest-audit`, and 4-way `-Werror` builds pass.
5. When touching wire parsing, pass DAG/TBDR scheduling, rings/lifetime, or
   query scheduling, run conditional post-green Ephyra fuzzing or cost/temporal
   hunting ([verification.rules.md](verification.rules.md)).
6. Add a deterministic GPU oracle (`*_gpu_spec.mm`, `shader_runner_dxmt9`) when
   correctness depends on concrete shader layout, buffer bytes, attachments,
   floating point, or pixels, then run supervised wild correctness tests
   ([test_wild.rules.md](test_wild.rules.md)) and clean observer-off timing.

## Promotion and Failure Rules

- Keep a lane default-off while an applicable evidence layer is missing.
- A reproducible wrong pixel blocks promotion even when Metal validation and
  `gpu_command_buffer_errors` are clean.
- Reduce every wild counterexample into the earliest deterministic layer that
  can express it before repeating long runs.
- State model exclusions explicitly (weak hardware memory ordering, Metal
  driver behavior, shader ABI bytes, resource contents, floating point, final
  pixels).
- For any change to the five ring families (`R-VERIF-10`),
  `dxmt9-verify-lean-rings` (core-only axioms, zero `sorryAx`) and
  `dxmt9-ring-lean-differential-spec` MUST pass alongside the matching TLA+ and
  Ephyra `ring-proof` checks before promotion.
- Runtime assertions, mismatch counters, and liveness watchdogs are cheap
  production monitors, not substitutes for refinement or GPU readback.
- Update the owning `specs/<topic>/gap.md` when any required model,
  code-binding pin, GPU oracle, or wild promotion evidence is missing.

## Review Checklist

- Can the optimization be described as a refinement of the serial stream?
- Does every fallback happen before visible side effects, or fail-stop after?
- Are cached/bound generations correct at every emitted draw, not only at the
  first draw of a pass or child?
- Are model actions tied to production predicates and code owners
  (`@formal-binding`), with reflected FSMs routed through `FormalFsm`
  (`-Werror=switch`, no silent `default:`) rather than parallel C++ mutations?
- Do API-boundary models start from raw D3D9 bitmasks/enums (covering combined
  or undocumented flag subsets) rather than pre-decoded booleans, with PE and
  Unix sharing a single pure decoder?
- Does the GPU fixture prove the changed path executed and compare a meaningful
  output, rather than only checking for non-black output or API errors?
- Is the wild run the final evidence layer rather than the only oracle?

See [debug_xcode_metal.rules.md](debug_xcode_metal.rules.md) for
capture/readback operations and [test_wild.rules.md](test_wild.rules.md) for
supervised integration runs.
