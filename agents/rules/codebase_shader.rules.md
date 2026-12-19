---
description: Emitted MSL/AIR/AGX shader hot-path implementation rules (preventing G13 stack spills, preserving Early-Z/HSR, and AGX-friendly lowering)
paths:
  - "src/dxmt9/shader/**"
globs: "src/dxmt9/shader/**"
alwaysApply: false
---

# Shader Implementation Rules — Emitted MSL Is a Hot Path

Rules for the D3D9→MSL translator (`src/dxmt9/shader/dxmt9_shader_ssa_ir.cpp`,
`dxmt9_shader_runtime_abi.cpp`, `dxmt9_shader_runtime_msl.cpp`,
`dxmt9_ffp_shaders.cpp`, `dxmt9_shader_sources.cpp`). The repository's DOD
conventions cover C++ hot paths; this file extends the same discipline to the
**emitted shader source**, whose costs live in the Metal compiler and GPU
counters, not in any CPU profile.

## Rule: no large or dynamically-sized local arrays in emitted shaders

Problem (H226, 2026-07-13): translated shaders materialized the whole D3D9
constant register file per invocation. Discovered on SFIV; fixed by `7abaa20e`.

```metal
// Before: correct-for-every-case abstract-machine emulation.
float4 cFloat[137];
for (uint i = 0; i < 137u; ++i) { cFloat[i] = psConsts.psFloatConst[i]; }
cFloat[0] = float4(0.0f, 0.0f, 0.0f, 1.0f);  // def c0 overlay

// After: usage-analyzed in-place reads + hoisted DEF literals.
const float4 dxmt9_cdef0 = float4(0.0f, 0.0f, 0.0f, 1.0f);
... psConsts.psFloatConst[136] ...   // non-DEF registers read in place
```

A `float4 arr[N]` local beyond the 128-GPR (`r0`..`r127`) budget — or any
dynamically indexed local array — is lowered onto the G13 `sp` device-memory
stack (`stack_store` / `stack_load` + scoreboard `wait`, see
`docs/research/apple-gpu-g13-isa.md`). In SFIV (H226), this generated
5.6GB/frame of fragment buffer writes, 90% integer ALU (copy-loop addressing),
and Sync-Wait-Memory-dominated profiles — three fullscreen quads at ~30ms each,
while the source diff looked like one harmless `for` line. Result of the fix:
SFIV CB GPU p50 `73 -> 2.4ms`, presents `1,740 -> 5,100`. In 3DMark05 GT1/GT2
(H54/H55, `d63f7a65`), removing the same `float4 cFloat[256]` DEF-overlay copy
in vertex shaders dropped `VS Buffer Device Memory Bytes Written` from
`1.59 GiB` / `7.37 GB` to `0` (`GT1 GPU Time 31.414 -> 4.044 ms`, `GT2 FPS
8.84 -> 18.58`).

**Rules:**
- Emit per-use in-place reads from `constant` buffers (`vsConsts` / `psConsts`)
  so Apple's `_agc.main.constant_program` prolog can promote buffer bases and
  static reads into uniform registers (`u0`..`u255`) instead of copying register
  files per thread; hoist compile-time immediates (`DEF`/`DEFI`/`DEFB`) to
  immutable scalar/vector locals or nested ternary selects over relative reads.
  Materialize a local array only when the shader provably needs runtime writes
  to the constant file, and regression-pin that fallback with a source-contract
  test.
- Any translator change that introduces a local array sized by a *shader
  property* (max register index, declared temps, output slots) must justify
  the worst-case size against spill risk. The SSA IR pipeline in
  `src/dxmt9/shader/dxmt9_shader_ssa_ir.cpp` and `src/dxmt9/shader/dxmt9_shader_runtime_msl.cpp`
  scalarizes non-indexed temps and texcoord outputs via SSA values and
  allocates `scratch[]` arrays only when relative indexing requires them; do
  not regress non-indexed paths back to conservative arrays.
- Source-contract tests prove *shape*, not *cost*. For emission-pattern
  changes, pair them with a GPU-counter gate (Xcode encoder counters or
  xctrace `metal-gpu-intervals`): watch stage "Buffer Bytes Written",
  integer-ALU share, and Sync Wait Memory. A fragment stage writing device
  buffer bytes at all is a red flag — D3D9 pixel shaders cannot write
  buffers; such traffic is compiler spill.
- Per-line Xcode shader profiles attribute prologue cost to the function
  signature line. A signature line owning >90% with a
  wait/load/integer-dominated mix means "prologue data motion", not "the
  function is slow" — inspect what the prologue materializes.

## Rule: align MSL lowering with AGX ISA and inspect non-trivial changes offline

- Prefer scalar SFU/transcendental emission (`rcp`, `rsqrt`, `sincos()`) on
  replicated swizzles and native `saturate()` (which fuses into the AGX `.sat`
  ALU modifier) over redundant per-lane vector math or manual clamps.
- Prefer branchless `select()` / ternary operators (which lower to `fcmpsel` /
  `icmpsel`) over short divergent `if` blocks when semantically equivalent, so
  shaders avoid `r0l`/`exec_mask` stack manipulation and preserve register-cache
  `.discard` reuse across threads.
- Gate `[[sample_mask]]` and `[[depth(any)]]` strictly on draw states that
  actually require alpha-test, nontrivial `RS_MULTISAMPLE_MASK`, or shader
  `oDepth`. Unconditional emission lowers to `sample_mask` / `zs_emit` and
  disables hardware Early-Z / HSR.
- For non-trivial lowering or precision changes, follow the layered shader
  verification workflow in [verification_shader.rules.md](verification_shader.rules.md)
  (including the offline AGX audit `meson test -C build dxmt9-shader-agx-audit`
  to confirm zero `stack_store` / `stack_load` spills,
  `_agc.main.constant_program` uniform promotion, absence of unexpected
  `sample_mask`/`zs_emit`, and expected FP16/SFU/`.sat` emission), then confirm
  runtime behavior with source-contract tests and Xcode GPU counter gates.

## Related

- `docs/research/apple-gpu-g13-isa.md` — Apple G13 ISA, register/uniform/stack
  model, and offline Metal→AGX disassembly workflow.
- `specs/d3d9/shader/spec.md` — D3D9→MSL translator spec and verification gates.
- `docs/performance/shader-codegen/shader-codegen-defselect.01.md` — stack-spill
  attribution chains.
- `agents/rules/verification_shader.rules.md` — layered shader verification,
  offline AGX disassembly, D3DBC batch gate, and MSL↔Direct AIR parity.
- `agents/rules/debug_xcode_metal.rules.md` — counter export discipline.
- `agents/rules/environment_variables_encoder.rules.md` — the trim knobs.
