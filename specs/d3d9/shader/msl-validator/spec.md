---
type: "Spec"
title: "Shared SSA Front-End & Runtime MSL Certified Validator Spec"
description: "Core-only Lean 4 certified translation validation for optimizeSsaIr, lowerRuntimeAbi, and tryEmitRuntimeMsl (structured CFG, edge-PHI demotion, expressions, and Metal ABI bindings)."
tags: [specs, d3d9, shader, msl, ir, formal, spec]
---

# Shared SSA Front-End & Runtime MSL Certified Validator Spec

This document specifies `F-SHADER-4.1` through `F-SHADER-4.4` in
[requirements.md](../requirements.md). It extends the certified Direct AIR
validator (`F-SHADER-3`, [ir-air/spec.md](../ir-air/spec.md)) to cover the
shared SSA front-end (`optimizeSsaIr`, `lowerRuntimeAbi`) and the runtime MSL
backend (`tryEmitRuntimeMsl`) using a separate core-only Lean 4 library
`formal/lean/Dxmt9MslValidator/` importing `Dxmt9AirValidator`.

## 1. Architecture & Three-Protocol Validation Pipeline

```mermaid
flowchart LR
    PRE["Pre-opt IrModule"] --> OPT["optimizeSsaIr\n(dxmt9_shader_ssa_opt.cpp)"]
    OPT -->|"OPT_TRACE_V1"| VOPT["validateIrOpt\n(Dxmt9MslValidator.OptValidator)"]
    OPT --> POST["Post-opt IrModule"]
    POST --> ABI["lowerRuntimeAbi\n(dxmt9_shader_runtime_abi.cpp)"]
    ABI -->|"ABI_TRACE_V1 (pre -> mid -> post)"| VABI["validateRuntimeAbi\n(Dxmt9MslValidator.AbiValidator)"]
    ABI --> PABI["Post-ABI IrModule"]
    PABI --> MSL["tryEmitRuntimeMsl\n(dxmt9_shader_runtime_msl.cpp)"]
    MSL -->|"MSL_TRACE_V1"| VMSL["validateIrToMsl\n(Dxmt9MslValidator.MslValidator)"]
    MSL --> SRC["Metal Shading Language source"]
```

All three protocols are served by one persistent line-buffered Lean 4 executable,
`dxmt9-shader-msl-validator`:

- `PING` -> `PONG`
- `BEGIN_OPT_TRACE` ... `END_OPT_TRACE` -> `VALID` / `REJECT <reason>` / `ERROR <msg>`
- `BEGIN_ABI_TRACE` ... `END_ABI_TRACE` -> `VALID` / `REJECT <reason>` / `ERROR <msg>`
- `BEGIN_MSL_TRACE` ... `END_MSL_TRACE` -> `VALID` / `REJECT <reason>` / `ERROR <msg>`
- `QUIT` -> exit `0`

Production `optimizeSsaIr`, `lowerRuntimeAbi`, and `tryEmitRuntimeMsl` pass
`nullptr` trace collectors by default for zero runtime overhead when
`DXMT9_CERTIFY_MSL` is unset or `0`.

## 2. Wire Formats

All IR sections reuse `Dxmt9AirValidator.parseIrModuleLines` (`CFG ... END_IR`)
verbatim.

### 2.1 `OPT_TRACE_V1`

```text
OPT_TRACE_V1
MODE strict|fastMath
PRE_IR
<CFG ... END_IR>
POST_IR
<CFG ... END_IR>
OPT_WITNESS
POST_TO_PRE_BLOCK <n> <preBb0> ...
POST_TO_PRE_VAL <n> <preId|-> ...
DEMANDED_POST <n> <mask0> ...
DOM_PRE <numBlocks>
DOM <bb> <k> <d0> ...
END_OPT_WITNESS
```

### 2.2 `ABI_TRACE_V1`

```text
ABI_TRACE_V1
MODE strict|fastMath
ABI_INPUT <isVs> <major> <isRawBufferPull> <useDirectBanks> <useCompactInt>
  <useFunctionConstants> <forceWhiteMask> <boundTexMask> <sampledDepthMask>
  <shadowCmpMask> <halfSampleSafeMask> <fetch4Mask> <x8AlphaOneMask>
  <flipSample2D> <samplerLodBias> <fusedTileCount> <flipY> <halfPixelFixup>
  <clipPlaneMask> <clampPointSize> <alphaTestActive> <fogActive> <fogMode>
  <colorOutputCount> <halfColorOutputMask> <writesDepth> <multisampleMaskActive>
  <hasPointCoordInput>
ABI_INPUT_TILES <count> <sampler0> <slot0> ...
ABI_CONTRACT <usedSamplerMask> <sampledDepthUsedMask> <shadowCompareUsedMask>
  <fetch4SamplerMask> <halfSampleSafeMask> <usedVsBankMask> <usedPsBankMask>
  <usesFsVolatile> <usesDrawVolatile> <usesSamplerLodBias> <useFunctionConstants>
  <writesDepth> <multisampleMaskActive> <colorOutputCount> <halfColorOutputMask>
PRE_ABI_IR
<CFG ... END_IR>
MID_ABI_IR
<CFG ... END_IR>
POST_ABI_IR
<CFG ... END_IR>
ABI_WITNESS
MID_TO_PRE_VAL <n> <preId|-> ...
MID_TO_PRE_BLOCK <n> <preBb|-> ...
END_ABI_WITNESS
OPT_WITNESS
<same as OPT_TRACE_V1 for mid -> post>
END_OPT_WITNESS
```

### 2.3 `MSL_TRACE_V1`

```text
MSL_TRACE_V1
MODE strict|fastMath
IR
<CFG ... END_IR>
MSL_ABI <isVs> <colorOutputCount> <halfColorOutputMask> <writesDepth>
  <multisampleMaskActive> <hasPointCoord> <hasVFace> <useFunctionConstants>
  <usesDirectBanks> <usesCompactInt>
PARAM BUF <role> <index> <slot>
PARAM TEX <stage> <isDepth> <isShadow> <isHalf> <texType>
PARAM SMP <stage>
PARAM TILE <sampler> <logicalSlot>
PARAM FC <id>
OUT_FIELD <idx> <scalar> <lanes>
PREDECL <n> <id0> ...
END_MSL_ABI
MSL_BODY <stmtCount>
  BLOCK <bid> <actionCount>
    ASSIGN <dst> <scalar> <lanes> <predecl> <mslExpr...>
    SINCOS <sinDst> <cosDst> <scalar> <lanes> <sinPredecl> <cosPredecl> <arg>
    STORE_SCR <sid> <idx> <val> <mask>
    DISC <cond|->
    STORE_OUT <oid> <val>
    PHI_COPIES <k> <dst0> <src0> ...
  END_BLOCK
  IF <condVar> <thenCount> <elseCount> <elsePhiCount> ... [ELSE_PHIS ...] END_IF
  LOOP <hdrBid> <exitBid> <hdrActCount> <contCond|-> <exitPhiCount> <bodyCount> ... [EXIT_PHIS ...] END_LOOP
  BREAK <condVar|-> <phiCount> ...
  CALL <callId> <exitBid> <hasRetFlag> <bodyCount> ... END_CALL
  CALL_RET <inLoop>
  RETURN
END_MSL_BODY
```

## 3. Oracle Hierarchy & Exclusions

- **`Dxmt9AirValidator.LawfulOracle`**: strict base oracle used unchanged by
  `Dxmt9AirValidator`.
- **`Dxmt9MslValidator.LawfulMslOracle`**: extends `LawfulOracle` solely with
  `round_round` and `round_floor` to justify `FloatToInt` already-rounded
  elision (`dxmt9_shader_runtime_msl.cpp`).
- **`Dxmt9MslValidator.LawfulOptOracle`**: extends `LawfulMslOracle` with
  explicitly named algebraic/fast-math laws assumed by `optimizeSsaIr` (finite
  constant folding, commutativity, identity/absorption, `Pow` strength
  reduction guarded by `isNonNeg`, `Sin`/`Cos` range-reduction tolerance,
  `Cmp` offset folding, and FMA contraction).

Exclusions: Apple MSL compiler frontend parsing and `MSL -> AIR -> AGX`
compilation, hardware IEEE-754 ULP rounding outside stated `LawfulOptOracle`
laws, and debug early-return modes (`forceFullscreenVertex`,
`forceFragmentColor`, `fragmentDebugMode`).

## 4. Theorem Inventory & Proof Boundary

### 4.1 Kernel-Proved Theorems

| Module | Key Theorems |
|---|---|
| `OptOracle.lean` | `LawfulMslOracle`, `LawfulOptOracle`, per-rule `normOptUnary_*` / `normOptBinary_pow_const` / `expandPowNonNeg` / `div_pow2_eq_mul_recip` soundness (13 theorems; `normOptSymS` itself is a trusted recursive normalizer, not covered by a whole-function soundness theorem) |
| `OptValidator.lean` | `validateIrOpt_checks_hold`, `validateIrOpt_postIr_deterministic` (3 theorems) |
| `AbiContract.lean` | `abiContract_halfSample_disjoint_sound`, `abiContract_resource_coverage_sound` (2 theorems) |
| `AbiValidator.lean` | `validateAbiTransform_checks_hold`, `validateRuntimeAbi_checks_hold` (2 theorems) |
| `MslAbi.lean` | `vsBufferSlots_pairwise_disjoint`, `psBufferSlots_pairwise_disjoint`, `mslVsDirectBank_roundtrip`, `mslPsDirectBank_roundtrip`, `validateMslBindings_sound` (7 theorems) |
| `MslLang.lean` | `evalMslProgram_fuel_mono`, `evalMslProgram_deterministic` (5 theorems) |
| `MslValidator.lean` | `isAlreadyRounded_lane_fixed`, `checkMslExpr_sound_{rcpFast,powHalf,powNoZeroGuard,floatToIntRaw}`, `applyPhiCopies_get_preserved`, `checkMslExpr_vals_agree`, `validateIrToMsl_bindings_sound`, `validateIrToMsl_sound`, `validateIrToMsl_obs_unique` (11 theorems) |
| `NegativeControls.lean` | 15 named refutation theorems across Opt, ABI, and MSL validators |

### 4.2 Executable-Checked Structured CFG Invariants (Boundary)

`MslValidator.checkMslStmts` executes checked verification of structured CFG
nesting (`block`, `ifStmt` with explicit or `elsePhis`, `loopStmt` with
explicit `exitBid` and backedge validation, `breakStmt` empty `doBb` check,
`callStmt`/`callRetStmt` with `exitBid` and `retFlag`, `returnStmt`), lexical
scope hoisting (`predeclared`), and intra-block `sincosPair` ordering /
no-early-use invariants. Full mutual-induction big-step simulation
(`evalIrFrom -> evalMslStmts` across arbitrary nested loops/calls) is
explicitly tracked as a future strengthening and is not claimed as a
kernel-proved theorem in `validateIrToMsl_sound`.

## 5. Verification & Runtime Integration

- Lean proof suite: `dxmt9-verify-lean-msl-validator` (`formal/prove.py --lean msl_validator --strict`).
- Live C++ spec: `dxmt9-shader-msl-certified-validation-spec` (SM1/SM2/SM3 VS+PS positive coverage across all 3 protocols plus >= 10 mutated-trace negative tests and env-knob tests).
- Opt-in runtime gate: `DXMT9_CERTIFY_MSL` (`0`/unset off, `1`/`log` logs `REJECT`, `strict`/`abort` logs `REJECT` and aborts) and `DXMT9_CERTIFY_MSL_VALIDATOR` in `dxmt9_pipeline_cache.mm`.
- Corpus & batch gate: `shader_runner_dxmt9 --certify-msl <bin>` and `dxmt9-shader-air-batch-gate --certify-msl <bin>`.
