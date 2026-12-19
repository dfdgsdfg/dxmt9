---
description: Select unit, property, fuzz, temporal and performance evidence for dxmt9 changes
paths:
  - "tests/**"
  - "benchmarks/**"
  - "specs/tests/**"
  - "specs/verification/**"
  - "specs/benchmarks/**"
globs: "{tests/**,benchmarks/**,specs/tests/**,specs/verification/**,specs/benchmarks/**}"
alwaysApply: false
---

# Test selection and failure investigation

Start with the [risk matrix](../../specs/tests/spec.md#evidence-selection).
The owning domain defines the observable contract. The
[layout rules](codebase_conventions.rules.md#test-layout-boundaries-and-naming)
cover filenames, includes and Meson registration. See
[first-class formal verification](formal_verification.rules.md) for the
`R-VERIF-41` target split between domain-scoped `tests/native/<domain>/`
(unit, domain PBT, domain GPU oracles) and cross-cutting `tests/verification/`
(`differential/`, `fuzz/`, `hunt/` input generators — currently staged across
`tests/native/metal/`, `tests/ephyra/`, and `scripts/run_suites/hunt_*`).

## Choose the observation

1. Name the requirement, production operation, expected effect and first
   point where a wrong result is visible. For a defect, reproduce the failure
   before changing the implementation. Retain the smallest reliable regression.
2. Exercise the real owner. Control inputs, downstream effects and pending
   completions outside that boundary. Assert the exact result and any forbidden
   effects, including events that reset or teardown could erase.
3. Add each distinct observation the change needs. A passing fake encoder
   cannot establish Metal bytes or pixels. A Wine smoke cannot distinguish a
   correct rollback from an unexercised error branch.
4. For stateful optimizations follow [rendering correctness](rendering_correctness.rules.md)
   through model, code binding, GPU and supervised application qualification.

## Generate and replay

- Pin named boundary examples in native tests. Enumerate small domains.
  For larger ones, generate valid histories and separate malformed cases with
  defined rejection behavior. Check an independent property at each observable
  step and at drain. Include the seed, case, step and first mismatch in failures.
- Count exercised scenarios. A campaign that never reaches the required
  alias, wrap, rejection or completion is incomplete even if every assertion passes.
- Use [offline seeded drivers](../../tests/ephyra/README.md) for deeper search.
  Record actual feedback and reduction methods. A manifest audit runs no
  generated cases. Preserve the concrete trace before changing the generator.
- Replay from a clean initial state. Remove actions or simplify values while
  preserving dependencies and the same violation. Follow the
  [graduation procedure](../../tests/ephyra/README.md#graduate-discoveries)
  for Ephyra findings. Keep normal regressions runnable without Cargo.

## Verify unbounded invariants with Lean 4 & differential oracles

For ring protocols (`R-VERIF-10`, active under `specs/verification/lean/`),
Tier 1–3 stateful and shader-policy domains (`R-VERIF-11`–`17`,
`specs/verification/formal-proofs/`), and D3D9-to-Metal API semantic translation
domains (`R-VERIF-18`–`21`, `specs/verification/semantic-proofs/`), combine
non-substitutable layers:

- **Lean 4 (unbounded safety, refinement & semantic soundness):** Pure
  `Init`/`Std` only (no `Mathlib`, no network fetches, zero `sorry`/`admit`/
  custom axioms). Audited by `scripts/check/verify_lean_rings.sh`
  (`dxmt9-verify-lean-rings`), `scripts/check/verify_lean_formal.sh`
  (`dxmt9-verify-lean-formal`), and `scripts/check/verify_lean_semantics.sh`
  (`dxmt9-verify-lean-semantics`; all exit `77` when `lake` is not installed).
  Never link Lean artifacts into runtime DLL/SO binaries.
- **Executable Lean oracle + C++ differential spec:** Drive production C++
  headers and the compiled Lean oracles (`dxmt9-ring-lean-oracle`,
  `dxmt9-state-lean-oracle`, `dxmt9-formal-lean-oracle`,
  `dxmt9-semantics-lean-oracle`) on identical boundary and seeded traces
  (`dxmt9-ring-lean-differential-spec`, `dxmt9-state-lean-differential-spec`,
  `dxmt9-formal-lean-differential-spec`, `dxmt9-semantics-lean-differential-spec`).
  Any mismatch is an immediate failure that must be minimized into a permanent
  Cargo-free regression under `tests/native/`.
- **Ephyra exploratory falsification:** Run seeded PBT drivers (`ring_proof_pbt`,
  `direct_binding_shadow_pbt`, `pass_store_elision_pbt`,
  `resource_lifetime_reclaim_pbt`, `query_lifecycle_pbt`, `v2_validator_pbt`)
  with zero warm-path heap allocations to hunt unmodeled corner cases.
- **TLA+ / TLC:** Keep concurrency, Dekker wakeups, weak-fair liveness, and
  expected-failure negative controls in `specs/verification/tla/`.

## Verify temporal behavior

Separate admission, publication, completion, observation and retirement.
Control order only at real suspension or handoff points. Bind safety and
conditional progress to [the production transitions](../../specs/verification/spec.md#temporal-evidence).
Run the positive configuration and a control that breaks the named property.
Inspect the violation and its trace. A timeout or parser failure cannot
validate a control. Recheck the mapping after changes to C++ alone.

For query changes, run the [schedule controls](../../tests/ephyra/README.md#search-temporal-schedules).
Keep publication separate from per-issue FLUSH coverage. Check cancellation
on reset and reissue. Preserve the model, configuration and witness together
when replaying a TLC counterexample.

## Hunt performance bottlenecks

Prefer existing profilers before adding custom in-code instrumentation:

- When `xcrun xctrace` is available, run a bounded `Time Profiler`, `System Trace`,
  or `Metal System Trace` capture first ([xctrace rules](trace_xctrace.rules.md),
  [cputrace](../skills/cputrace/SKILL.md)) to locate native CPU hotspots,
  thread blocking/scheduling, FEX/Wine vs `dxmt9` split, and Metal driver stalls
  without editing production hot paths or changing `include/dxmt9/device_c.h`.
- Use engine Perfetto (`--trace`, [Perfetto rules](trace_perfetto.rules.md)) for
  bounded cross-boundary/GPU timelines and Xcode Metal Debugger
  ([Metal rules](debug_xcode_metal.rules.md), [gputrace](../skills/gputrace/SKILL.md))
  for GPU pass/shader attribution.
- Add new in-code timers or counters only when external profilers cannot observe
  a semantic state/ownership event; keep them zero-cost when disabled and remove
  temporary probes once the investigation concludes.

Use the [cost search protocol](../../specs/verification/spec.md#cost-guided-search)
to find legal, expensive sequences. Keep correctness failures, hard budget
violations and expensive valid cases separate. Preserve paired inputs and
raw counts. Inspect individual metrics before reducing a case.

For timing, follow [benchmark qualification](../../specs/benchmarks/spec.md#comparison-eligibility).
For catalogue applications use [the wild runner](test_wild.rules.md).
Record incomplete runs and unmatched baselines explicitly.

## Focused checks

Pick the applicable commands from the repository root.

```sh
meson test -C build dxmt9-verify-lean-rings dxmt9-verify-lean-formal dxmt9-ring-lean-differential-spec dxmt9-state-lean-differential-spec dxmt9-formal-lean-differential-spec
meson test -C build dxmt9-state-draw-transform-spec
meson test -C build dxmt9-pe-query-stall-prop-spec dxmt9-pe-query-cost-prop-spec dxmt9-direct-wire-encode-spec
meson test -C build dxmt9-ephyra-manifest-check dxmt9-test-check-ephyra-manifest dxmt9-test-hunt-ephyra
bash scripts/check/verify_lean_rings.sh && bash scripts/check/verify_lean_formal.sh
bash scripts/check/verify_tla.sh
```
