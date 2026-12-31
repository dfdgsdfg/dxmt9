---
description: Select traditional unit, GPU, conformance, integration, and wild tests plus profiler-first performance triage for dxmt9 changes
paths:
  - "tests/**"
  - "benchmarks/**"
  - "specs/tests/**"
  - "specs/benchmarks/**"
globs: "{tests/**,benchmarks/**,specs/tests/**,specs/benchmarks/**}"
alwaysApply: false
---

# Test Selection & Failure Investigation (`test*.rules.md`)

Start with the [risk matrix](../../specs/tests/spec.md#evidence-selection).
The owning domain defines the observable contract. The
[layout rules](codebase_conventions.rules.md#test-layout-boundaries-and-naming)
cover filenames, includes, and Meson registration.

For formal models, differential oracles, seeded fuzzing, hunting, and
subdomain promotion gates, see the peer rule families:

- [formal.rules.md](formal.rules.md) (`formal_proven.rules.md`,
  `formal_temporal.rules.md`) — Lean 4 proofs, `generated/` reflection, TLA+.
- [verification.rules.md](verification.rules.md)
  (`verification_rendering.rules.md`, `verification_shader.rules.md`) —
  `@formal-binding`, differential specs, Ephyra fuzzing, cost/temporal hunting.
- [test_wild.rules.md](test_wild.rules.md) — supervised wild D3D9 binaries
  under Wine (`experiments/`).

## Choose the Observation (Red-First, `R-VERIF-1.9`)

1. Name the requirement, production operation, expected effect, and first point
   where a wrong result is visible. Follow the six-stage execution loop
   ([formal.rules.md](formal.rules.md#six-stage-execution-loop-r-verif-19)):
   **write a failing deterministic native unit, property, or `FormalFsm<Model, MockOps>`
   test before modifying production runtime logic** — reproducing the failure
   for defects, or pinning the intended contract, effect trace, and boundary
   edges for new features and optimizations — then implement to turn it green
   and retain the smallest reliable regression.
2. Exercise the real owner. Control inputs, downstream effects, and pending
   completions outside that boundary. Assert the exact result and any forbidden
   effects, including events that reset or teardown could erase.
3. Add each distinct observation the change needs. A passing fake encoder
   cannot establish Metal bytes or pixels. A Wine smoke cannot distinguish a
   correct rollback from an unexercised error branch.
4. For stateful rendering optimizations follow
   [verification_rendering.rules.md](verification_rendering.rules.md); for
   shader changes follow
   [verification_shader.rules.md](verification_shader.rules.md).

## Traditional Test Layers

| Layer | Location | Use For |
|---|---|---|
| Domain unit / contract specs | `tests/native/<domain>/*_spec.cpp` | Stateless transforms, packet layouts, HRESULTs, validation, state machines without Wine or Metal |
| Domain property specs | `tests/native/<domain>/*_prop_spec.cpp` | Bounded enumerations and invariant checks against an independent reference |
| Metal GPU specs & shader corpus | `tests/native/<domain>/*_gpu_spec.mm`, `tests/shader_runner/` | Concrete buffer bytes, floating point, sampling, depth/MRT, pixels |
| Wine PE conformance | `tests/conformance/d3d9/` (`MANIFEST.toml`) | Public `d3d9.dll` ABI, COM vtables, refcounts, HRESULT parity |
| WSI / tracing integration | `tests/integration/` | End-to-end Wine `HWND`→`CAMetalLayer` present and live capture smoke |
| Wild applications | `experiments/` | Real D3D9 games/benchmarks under Wine ([test_wild.rules.md](test_wild.rules.md)) |

Pin named boundary examples in native tests and enumerate small domains when
practical. Keep malformed-input rejection cases separate from valid semantic
histories, and include seed, case, step, and first mismatch in generated
failure output.

## Hunt Performance Bottlenecks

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

For timing, follow [benchmark qualification](../../specs/benchmarks/spec.md#comparison-eligibility).
Record incomplete runs and unmatched baselines explicitly.

## Focused Checks

```sh
meson test -C build dxmt9-state-draw-transform-spec
meson test -C build dxmt9-direct-wire-encode-spec
meson test -C build dxmt9-specs-hygiene-audit dxmt9-code-style-audit
```
