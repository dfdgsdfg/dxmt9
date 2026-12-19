---
description: Emitted MSL/AIR/AGX shader hot-path implementation rules (preventing G13 stack spills, preserving Early-Z/HSR, and AGX-friendly lowering)
paths:
  - "src/dxmt9/shader/**"
globs: "src/dxmt9/shader/**"
alwaysApply: false
---

# Shader Implementation Guardrails (`codebase_shader.rules.md`)

Extends [codebase_conventions.rules.md](codebase_conventions.rules.md) to emitted
MSL/AIR shaders under `src/dxmt9/shader/`. Normative requirements and H226/H54/H55
spill history live in [specs/d3d9/shader/requirements.md](../../specs/d3d9/shader/requirements.md)
(`R-CORE-SHADER-8.12`, `R-CORE-SHADER-11.*`) and
[specs/d3d9/shader/spec.md](../../specs/d3d9/shader/spec.md) (`§8.1a`).

## Do / Do Not

- **Do not materialize large or dynamically-indexed local arrays.** Any local
  array beyond the GPR budget or indexed dynamically spills to G13 `sp` device
  memory (`stack_store` / `stack_load`).
  - Emit per-use in-place reads from `constant` buffers (`vsConsts` /
    `psConsts`) so the Metal compiler prolog promotes static reads into uniform
    registers.
  - Hoist `DEF` / `DEFI` / `DEFB` literals to immutable locals or ternary
    selects over relative reads; materialize a local constant array only when
    runtime writes are provably required, and pin that fallback with a
    source-contract test.
  - Keep non-indexed temps and texcoord outputs scalarized in SSA IR; allocate
    `scratch[]` only when relative indexing requires it.
  - Justify worst-case size against spill risk for any shader-property-sized
    local array.
- **Align lowering with AGX.**
  - Prefer scalar SFU emission (`rcp`, `rsqrt`, `sincos`) on replicated
    swizzles and native `saturate()` (`.sat` modifier) over redundant per-lane
    vector math or manual clamps.
  - Prefer branchless `select()` / ternary operators (`fcmpsel` / `icmpsel`)
    over short divergent `if` blocks when semantically equivalent.
- **Preserve Early-Z / HSR.** Gate `[[sample_mask]]` and `[[depth(any)]]`
  strictly on alpha-test, nontrivial `RS_MULTISAMPLE_MASK`, or shader `oDepth`;
  never emit them unconditionally.
- **Distinguish shape from GPU cost.** Source-contract tests prove shape, not
  cost. A fragment stage writing device buffer bytes flags compiler spill, and a
  function signature line owning `>90%` of an Xcode shader profile flags
  prologue data motion. Pair non-trivial lowering changes with
  [verification_shader.rules.md](verification_shader.rules.md)
  (`dxmt9-shader-agx-audit` + GPU counter gates).

## Related

- [specs/d3d9/shader/requirements.md](../../specs/d3d9/shader/requirements.md) /
  [spec.md](../../specs/d3d9/shader/spec.md) — normative shader contracts and H54/H55 resolution.
- [verification_shader.rules.md](verification_shader.rules.md) — layered shader verification and AGX audit workflow.
- [docs/research/apple-gpu-g13-isa.md](../../docs/research/apple-gpu-g13-isa.md) — G13 register/uniform/stack model.
- [docs/performance/shader-codegen/overview.md](../../docs/performance/shader-codegen/overview.md) — spill measurements (H226/H54/H55).
- [docs/env/encoder.md](../../docs/env/encoder.md) — shader/encoder trim knobs.
