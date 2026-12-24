---
type: "Spec"
title: "D3DBC Decoder & SSA IR Lowering Certified Validator Spec"
description: "Tight-coupled Lean 4 SSOT reflection and core-only certified translation validation for translateD3DBytecodeToShaderIR and lowerD3dbcToSsaIr (LOWER_TRACE_V1)."
tags: [specs, d3d9, shader, d3dbc, ir, formal, spec]
---

# D3DBC Decoder & SSA IR Lowering Certified Validator Spec

This document specifies `F-SHADER-5.1` through `F-SHADER-5.4` in
[requirements.md](../requirements.md). It closes the front-end gap between raw
D3D9 bytecode (`u32[]`) and `IrModule`, completing an unbroken end-to-end
certified translation chain alongside `Dxmt9MslValidator` (`F-SHADER-4`,
[msl-validator/spec.md](../msl-validator/spec.md)) and `Dxmt9AirValidator`
(`F-SHADER-3`, [ir-air/spec.md](../ir-air/spec.md)).

## 1. End-to-End Certified Pipeline

```mermaid
flowchart LR
    RAW["Raw D3DBC u32[]"] --> DEC["translateD3DBytecodeToShaderIR\n(dxmt9_shader_decoder.cpp)"]
    DEC --> LOW["lowerD3dbcToSsaIr\n(dxmt9_shader_ssa_lower.cpp)"]
    RAW -->|"LOWER_TRACE_V1"| VD["validateD3dbcToIr\n(Dxmt9D3dbcValidator)"]
    LOW -->|"LOWER_TRACE_V1"| VD
    LOW --> IR["Pre-opt IrModule"]
    IR --> OPT["optimizeSsaIr -> lowerRuntimeAbi\n(Dxmt9MslValidator)"]
    OPT --> AIR["Direct AIR\n(Dxmt9AirValidator)"]
    OPT --> MSL["Runtime MSL\n(Dxmt9MslValidator)"]
```

The standalone Lean 4 executable `dxmt9-shader-d3dbc-validator` serves a
persistent line-buffered stdin/stdout protocol:

- `PING` -> `PONG`
- `BEGIN_LOWER_TRACE` ... `END_LOWER_TRACE` -> `VALID` / `REJECT <reason>`
- `QUIT` -> exit `0`

Production `lowerD3dbcToSsaIr` passes a `nullptr` trace collector by default
for zero runtime overhead when `DXMT9_CERTIFY_D3DBC` is unset or `0`.

## 2. Tight-Coupled SSOT Reflection (`F-SHADER-5.1`)

All finite token bitfield decoders, register-kind mappings, opcode write/matrix/
texture tables, compare-control mappings, and effective write-mask rules are
defined once in `formal/lean/Dxmt9Semantics/D3dbcSemantics.lean` and
kernel-extracted via `dxmt9_cpp_fn%` into:

- `src/d3d9/wire/generated/d3d9_shader_validate_tables.generated.hpp`
  (consumed by `dxmt9_shader_decoder.cpp`)
- `src/dxmt9/shader/generated/dxmt9_shader_semantics_tables.generated.hpp`
  (consumed by `dxmt9_shader_ssa_lower.cpp`)

Zero drift is enforced by `formal/generator/generate.py --check --lean --strict`
and `scripts/verify/binding_audit.py`.

## 3. `LOWER_TRACE_V1` Wire Format

The `IR` section reuses `Dxmt9AirValidator.parseIrModuleLines` (`CFG ... END_IR`)
verbatim.

```text
LOWER_TRACE_V1
MODE strict|relaxed
RAW_WORDS <n> <w0> <w1> ...
DECODED_SHADER_IR <isVs> <major> <minor> <usesTex> <sampTT0> ... <sampTT15> <instCount>
  DINST <op> <ctrl> <pred> <coissue> <predTok> <opCount> <o0> ... <relCount> <r0> ...
END_DECODED_SHADER_IR
LOWER_DECLS
  DEF_I <idx> <x> <y> <z> <w>
  DEF_B <idx> <0|1>
  SCRATCH_KIND <sid> <regKindOrd> <count>
  IN_META <inId> <regIdx> <semanticOrd> <usage> <usageIdx> <locationIdx> <centroid>
  OUT_META <outId> <regIdx> <semanticOrd> <usage> <usageIdx> <locationIdx> <originKindOrd> <lanes>
  SMP_META <smpId> <regIdx> <texTypeOrd>
END_LOWER_DECLS
IR
<CFG ... END_IR>
LOWER_BODY <nodeCount>
  BLOCK <bid> <stepCount>
    STEP <pc> <instBegin> <instEnd> <dstKindOrDash> <dstIdxOr0> <writtenValOrDash> <legacyTexmOrDash> <padCount>
  END_BLOCK
  IF <pc> <condBlock> <condVal> <condInstBegin> <mergeBlockOrDash> <thenExitOrDash> <elseIncomingOrDash> <thenTerm01> <elseTerm01> <isPredGuard01> <thenCount> <elseCount>
    MERGE_MAP <k> <rk ri vid> ...
    ...
  END_IF
  LOOP <pc> <preheader> <header> <exitBlock> <iterPhi> <aLPhiOrDash> <countVal> <condInstBegin> <isLoop01> <latchOrDash> <bodyCount>
    DIRTY_PHIS <k> <rk ri phiId> ...
    EXIT_MAP <k> <rk ri vid> ...
    ...
  END_LOOP
  BREAK <pc> <predBlock> <exitBlock> <condValOrDash> <condBlockOrDash> <condInstBegin>
  CALL <callId> <entry> <callBody> <callExitOrDash> <bodyCount>
    EXIT_MAP <k> <rk ri vid> ...
    ...
  END_CALL
  CALL_RET <pc> <predBlock> <exitBlock>
  RET <pc> <block> <isEpilogue01> <epilogueInstBegin>
  DEAD_SKIP <pcBegin> <pcEnd>
END_LOWER_BODY
```

## 4. Theorem Inventory & Proof Boundary

### 4.1 Kernel-Proved Theorems (`formal/lean/Dxmt9D3dbcValidator/`)

| Module | Scope & Key Theorems |
|---|---|
| `D3dbcDecode.lean` | Independent raw `u32[]` decode (`decodeD3dbcWords`), determinism, version/tempfloat16/label rejections, comment skip, `END` stop, `vs_1_1` implicit rel-addr |
| `D3dbcInline.lean` | Acyclic subroutine inlining (`inlineD3dbcSubroutines`), label-free identity, determinism, recursion/duplicate-label/missing-`RET` rejections |
| `D3dbcLang.lean` | Step-advancement D3DBC execution skeleton (`evalD3dbc`; advances `pc+1` without full opcode register-file semantics), fuel monotonicity, determinism, `strictMul` zero-absorption, write-mask, predication, source-modifier involution |
| `LowerSym.lean` | Symbolic normalizer `normLowerSymS` soundness, scalar fast-path equivalence (`RCP`/`RSQ`/`EXP`/`LOGP`/`POW`), `strictMul`, `LIT` specular guard, SM 1.x `TEXKILL`, `ps_1_x` shift scale |
| `LowerValidator.lean` | `validateD3dbcToIr_ok_iff`, `validateD3dbcToIr_decode_exact`, `validateD3dbcToIr_decls_sound`, `validateD3dbcToIr_step_lane_sound`, `validateD3dbcToIr_checks_hold`, `validateD3dbcToIr_ir_deterministic`, `validateD3dbcToIr_d3dbc_deterministic` |
| `NegativeControls.lean` | 14 named refutation theorems covering bad versions, `TEMPFLOAT16`, `LABEL`, recursion, decode drift, source modifiers, write masks, `SAT`, `TEXKILL`, `LIT`, `strictMul`, loop dirty `Phi` omission, output saturation, and loop clamp |

### 4.2 Honest Exclusions & Future Strengthening

- **Mutual-induction simulation:** Full big-step simulation
  (`evalD3dbc -> evalIr`) across arbitrary nested loops/subroutine calls is
  tracked as a future strengthening and is not claimed as a kernel-proved
  theorem in `validateD3dbcToIr_checks_hold`.
- **Skeleton `evalD3dbc`:** `evalD3dbc` in `D3dbcLang.lean` is a `pc+1`
  step-advancement skeleton rather than a full opcode-by-opcode D3D9
  register-machine interpreter; alignment with Microsoft D3D9 / `vkd3d-shader`
  on rare opcodes remains grounded by differential VM, GPU oracle, and
  real-world corpus tests.
- **Unmodified downstream validators:** `Dxmt9AirValidator` (12 proof modules)
  and `Dxmt9MslValidator` (all modules) remain 100% untouched.

## 5. Verification & Runtime Integration

- Lean proof suite: `dxmt9-verify-lean-d3dbc-validator` (`formal/prove.py --lean d3dbc_validator --strict`).
- Live C++ spec: `dxmt9-shader-d3dbc-certified-validation-spec` (>= 18 real SM1/SM2/SM3 VS+PS shaders `VALID`, >= 12 mutated traces `REJECT`, plus `DXMT9_CERTIFY_D3DBC` mode tests).
- Opt-in runtime gate: `DXMT9_CERTIFY_D3DBC` (`0`/unset off, `1`/`log` logs `REJECT`, `strict`/`abort` logs `REJECT` and aborts) and `DXMT9_CERTIFY_D3DBC_VALIDATOR` in `dxmt9_shader_translator.cpp` and `dxmt9_pipeline_cache.mm`.
- Corpus & batch gate: `shader_runner_dxmt9 --certify-d3dbc <bin>` and `dxmt9-shader-air-batch-gate --certify-d3dbc <bin>`.