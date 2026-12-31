---
description: Layered shader verification workflow covering Lean 4 shader/IR proofs, stateless transform tests, offline AGX disassembly, D3DBC batch gate, MSL/AIR parity, and GPU pixel grounding
paths:
  - "src/dxmt9/shader/**"
  - "tests/native/shader/**"
  - "tests/shader_runner/**"
  - "specs/d3d9/shader/**"
globs: "{src/dxmt9/shader/**,tests/native/shader/**,tests/shader_runner/**,specs/d3d9/shader/**}"
alwaysApply: false
---

# Shader Verification (`verification_shader.rules.md`)

Shader translation bugs often pass compilation while breaking edge-case math,
register spills, varying linkage, or MSL↔Direct AIR parity. Pair this rule with
[formal_proven.rules.md](formal_proven.rules.md) for Lean 4 proofs,
[verification.rules.md](verification.rules.md) for differential/fuzzing rules,
and [codebase_shader.rules.md](codebase_shader.rules.md) for generated MSL
hot-path rules.

## Layered Shader Evidence Ladder

Run the lowest layer that expresses the change before advancing to GPU/wild
evidence:

1. **Formal semantic & IR optimization proofs** (`formal_proven.rules.md`):
   - Maintain core-only Lean 4 theorems for `ShaderSemantics`, `D3dbcSemantics`,
     `FfpSemantics`, `OptSemantics`, `AirCacheFp16Semantics`,
     `ShaderControlFlowSemantics`, `FfpLightingSemantics`, and
     `FfpSkinningPointSemantics` (plus `ShaderPolicy`, `sm3_varying`, and the
     certified trace/bitcode validators `Dxmt9D3dbcValidator`,
     `Dxmt9AirValidator`, `Dxmt9MslValidator`, and `Dxmt9CrossValidator`).
   - Regenerate and drift-check Lean-owned `constexpr` tables under
     `src/dxmt9/shader/generated/` via
     `formal/generator/generate.py --check --lean --strict` rather than
     hand-editing `*.generated.hpp`.
   - Prove `def` overlays, address clamping, `dxmt9_mul(0, NaN/Inf) == 0`,
     `IFC`/`BREAKC` `NaN` semantics (`FCMP_UNE` vs `FCMP_ONE`), and SM3.0
     varying injectivity across both MSL and Direct AIR.
2. **Stateless transform, source-contract & SSA IR specs**
   (`tests/native/shader/`):
   - Exercise D3DBC decode, SSA IR lowering/optimization, FFP keys,
     dual-backend cache isolation, and VS constant-bank splitting without Metal
     or Wine (`dxmt9-shader-transform-spec`, `dxmt9-shader-ssa-ir-spec`,
     `dxmt9-shader-ir-opt-prop-spec`, `dxmt9-shader-dual-backend-prop-spec`,
     `dxmt9-vs-const-bank-split-prop-spec`).
   - Keep `DXMT9_CORE_SPEC_SOURCE_CONTRACT_ONLY=1` checks separate for forced
     debug V-flip / Y-flip contracts.
   - Optional lightweight **Ephyra + Z3 (`z3-solver`, zero LLVM/Alive2)** IR
     validation (`R-VERIF-6.5`, `R-VERIF-8.14`): upstream LLVM Alive2
     (`alive-tv`) is not adopted; drive `dxmt9::ir` integer/bitvector/swizzle/
     write-mask/DCE passes (`dxmt9_shader_ssa_opt.cpp`) with Ephyra valid-IR
     generators, filter to rewritten IR, and validate equivalence with
     optional Python `z3-solver` (plus optional bitfield cache-key `UNSAT`
     checks). FP/fast-math/AIR intrinsics remain owned by Lean 4 `OptSemantics`,
     MSL↔Direct AIR GPU diff, and offline AGX audit. Keep `z3-solver`/Ephyra
     off default builds and graduate minimized counterexamples into permanent
     `tests/native/shader/` regressions.
3. **Offline AGX machine-code verification (`R-VERIF-9`, `subprojects/applegpu/`)**:
   - Keep `dxmt9-applegpu-pin` (SHA-256/commit/BSD-3-Clause isolation) and
     `dxmt9-shader-agx-manifest-check` unconditional on every host.
   - Run `dxmt9-shader-agx-audit` on Apple Silicon to inspect compiled
     `MTLBinaryArchive` instruction/register shapes (`stack_store`/`stack_load`
     spills, uniform prolog promotion, `sample_mask`/`zs_emit`, scalar
     SFU/`.sat`, FP16 `fmadd16`), covering both committed negative controls and
     live emitter output. Exit `77` is allowed only without an Apple Silicon
     Metal device (`R-VERIF-9.6`).
4. **D3DBC batch gate & MSL ↔ Direct AIR differential parity (`R-CORE-SHADER-12`)**:
   - Validate real-world shader corpora through `dxmt9-shader-air-batch-gate`,
     `dxmt9-shader-corpus-air-diff`, and `dxmt9-shader-air-diff-gpu-spec` (plus
     `dxmt9-shader-air-adversarial-gpu-spec` and
     `dxmt9-shader-air-runtime-abi-gpu-spec`) so Direct AIR and MSL stay
     equivalent on the same bytecode.
5. **Deterministic Metal GPU hardware grounding**:
   - Ground `Sem_Metal` axioms via `dxmt9-semantics-metal-gpu-oracle-spec`
     (exact `halfPixelFixup`/`POSITIONT`/`VPOS`, relative `def` overlays,
     `mul(0, NaN/Inf)`, `cmp` at `0.0`, format swizzles, cull, alpha-test).
   - Run `shader_runner_dxmt9` `.shader_test` corpus cases for sampling,
     dependent `texld`, `texldl`, MRT routing, viewport edges, and render-state
     interactions, preserving provenance headers in `MANIFEST.toml`.

## Focused Checks

```sh
meson test -C build dxmt9-shader-transform-spec dxmt9-shader-ssa-ir-spec dxmt9-shader-ir-opt-prop-spec
meson test -C build dxmt9-verify-lean-air-validator dxmt9-verify-lean-cross-validator dxmt9-shader-tbdr-cross-certified-spec
meson test -C build dxmt9-applegpu-pin dxmt9-shader-agx-manifest-check dxmt9-shader-agx-audit
meson test -C build dxmt9-shader-corpus-air-diff dxmt9-semantics-metal-gpu-oracle-spec
```

## Explicit Exclusions

- Offline G13 AGX disassembly verifies compiled instruction/register shape only;
  it does not prove D3D9 pixel parity, memory bandwidth, or non-G13 hardware
  variants, and never replaces `shader_runner_dxmt9` or Xcode encoder counters.
- Source-contract tests cannot prove Metal compiler optimizations or GPU driver
  execution.
- Keep `subprojects/applegpu/` dev/test-only; never link it into PE or Unix
  runtime binaries.
- Upstream LLVM `Alive2` (`alive-tv`) is not adopted. Any optional lightweight
  `z3-solver` `dxmt9::ir` or bitfield cache-key check proves bounded
  bitvector/mask equivalence or key non-collision only; it does not prove
  universal pass soundness across all shaders (owned by Lean 4 `OptSemantics`),
  FP/fast-math parity, Metal compiler lowering, AGX register spills, or GPU
  pixels.
