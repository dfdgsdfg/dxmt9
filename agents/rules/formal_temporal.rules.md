---
description: Bounded concurrency, temporal logic, and model-checking rules (TLA+ / TLC) for protocols, wakeups, liveness, and negative controls
paths:
  - "formal/tla/**"
  - "formal/generator/gen_pe_*.py"
  - "scripts/check/verify_tla.sh"
globs: "{formal/tla/**,formal/generator/gen_pe_*.py,scripts/check/verify_tla.sh}"
alwaysApply: false
---

# Bounded Temporal Modeling (`formal_temporal.rules.md`)

See [formal.rules.md](formal.rules.md) for overall topology and
[specs/verification/requirements.md](../../specs/verification/requirements.md)
(`R-VERIF-1.1`–`1.2`, `R-VERIF-2`–`6`) and
[specs/verification/spec.md](../../specs/verification/spec.md#temporal-evidence).

## When Temporal Modeling Is Required

Author or update bounded TLA+ / TLC models when a change touches:

- Interleavings of two or more concurrent agents (threads, callbacks, GPU
  signals, worker/coordinator wakeups, Dekker handoffs, joins, failure edges).
- Protocols tracked by monotonically advancing counters (sequence IDs,
  generations, refcounts, completion waterlines, fence values).
- Command queues, SPSC/shared rings, resource lifetime/reclaim, encoder
  lifecycle, query publication/polling/FLUSH progress, present latency/WSI, or
  tracing session/retirement lifecycles.

## Safety, Progress & Named Negative Controls

- Separate **admission**, **publication**, **completion**, **observation**, and
  **retirement** as distinct states; control order only at real suspension or
  handoff points.
- For every progress claim (`R-VERIF-6.8`–`6.9`), declare the trigger,
  identity/generation, terminal observation, permitted cancellation (e.g.,
  reset or superseding issue), fairness assumptions, and external dependencies.
- Pair every positive safety/progress configuration with **named negative
  controls** (`*.counterexample.cfg`) that break the intended invariant or
  temporal property. Verify the exact expected violation and trace — a timeout,
  parser error, or unrelated crash cannot validate a negative control, and a
  negative control turning green is a verification failure.

## Small Domains, Bounds & Code Binding

- Prefer small counterexample-rich domains (two workers, two resources,
  `A -> B -> A` generation transitions). Split ownership/progress and
  binding/pixel concerns into separate models to avoid state explosion.
- Document finite TLC bounds alongside their production counterparts
  (`R-VERIF-6.2`) rather than treating bounded exploration as an unbounded proof.
- Bind model transitions to production code:
  - Keep `DXMT9_ASSERT` checks referencing the TLA+ invariant name in C++
    implementations (`R-VERIF-6.3`).
  - Keep transitional C++→TLA+ extracted tables
    (`formal/generator/gen_pe_formal_tables.py` → `formal/tla/generated/`)
    byte-exact and drift-checked before TLC runs.
  - Project supported TLC counterexamples into deterministic native replays
    under [verification.rules.md](verification.rules.md).
- Recheck the model-to-code mapping after changes to C++ alone.

## Unbounded Inductive Proofs (TLAPS)

Companion `formal/tla/<domain>/<Model>_Proofs.tla` modules complement TLC by
proving safety invariants over unbounded parameters (for example, arbitrary
`Resources`, `Slots`, `MaxToken`, `QueueCap`, `MaxRaw`, and `MaxCaptured`)
while TLC retains bounded liveness properties and named
`*.counterexample.cfg` negative controls.

- Register every `*_Proofs.tla` module in `[[tlaps]]` inside
  `formal/tla/MANIFEST.toml` (unlisted on-disk `*_Proofs.tla` files fail
  inventory checks).
- Reserve TLAPS proof modules for multi-agent concurrency state machines not
  already proved as full protocols in Lean 4, avoiding duplicate protocol
  maintenance alongside `Dxmt9Rings` and differential-oracle suites.
- Keep proof modules free of `OMITTED`, `AXIOM`, and `ASSUMPTION`
  declarations (`formal/prove.py --tlaps` strips comments and audits source
  before invoking `tlapm`).
- Verify with `--nofp -C` (Isabelle/TLA+ checking) inside an isolated temporary
  working directory so `.tlacache/` and `*.tlaps/` never pollute the repo;
  `formal/prove.py` resolves `tlapm`'s realpath and prepends bundled
  `lib/tlaps/bin` to `PATH`.
- Restate numeric/set `ASSUME`s from the extended module on TLAPS lemmas and
  theorems, since `tlapm` does not import unnamed module `ASSUME`s
  automatically.
- Lean 4 suites remain in place for C++23 `constexpr` codegen
  (`src/*/generated/`), pure single-threaded FSM/loop reflection, executable
  differential oracles, and compiler trace validators (`Dxmt9Semantics`,
  `Dxmt9*Validator`), while TLA+/TLC + TLAPS strictly own multi-agent
  concurrency, memory-ordering protocols, waterlines, and liveness
  (`R-VERIF-22.9`).

## Execution & Exclusions

```sh
# Primary runner (requires TLA2TOOLS_JAR or installed tlc/Java):
scripts/run_python.sh formal/prove.py --tla
meson test -C build --suite tla
# single domain: meson test -C build dxmt9-verify-tla-<domain>
# inventory/tables only: meson test -C build dxmt9-verify-tla-inventory
# TLAPS unbounded inductive proofs (exits 77 locally if tlapm is absent; --strict fails):
scripts/run_python.sh formal/prove.py --tlaps
meson test -C build dxmt9-verify-tlaps-inventory dxmt9-verify-tlaps
```

Every on-disk `.cfg` must be declared once in the runner manifest (missing
pairs, duplicates, extras, and count drift fail before TLC). TLA+ / TLC does
not prove arbitrary C++ atomic memory ordering, hardware weak-memory
reordering, allocator behavior, concrete PE byte layouts, Metal driver
semantics, shader bytes, final pixels, or performance.
