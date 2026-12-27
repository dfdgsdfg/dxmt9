---
type: "Spec"
title: "Typed SSA ShaderIR and Direct AIR Backend Spec"
description: "ADT-typed SSA/CFG ShaderIR, clean-room LLVM Bitcode / MTLB emitter, dual-backend fallback, and differential AGX verification."
tags: [specs, d3d9, shader, ir, air, spec]
---

# Typed SSA ShaderIR and Direct AIR Backend Spec

This document specifies the typed SSA/CFG intermediate representation
(`dxmt9::ir`) and the clean-room direct Apple Intermediate Representation (AIR)
/ `.metallib` emitter (`dxmt9::air`) defined by `R-CORE-SHADER-9.*` through
`R-CORE-SHADER-11.*` in [requirements.md](../requirements.md). It extends
[spec.md](../spec.md) without replacing the existing MSL oracle and fallback path.

Two architectural principles govern this subsystem:

1. **Algebraic Data Type (ADT) safety at compile time.** Instructions,
   terminators, and structured CFG regions are closed `std::variant` sums
   indexed by strongly typed IDs (`ValueId`, `BlockId`, `InputId`, `OutputId`,
   `SamplerId`, `ScratchId`). Structural invariants are enforced by a total
   `verifyIr()` pass before emission.
2. **Clean-room zero-dependency AIR emission with live MSL differential oracle.**
   The AIR backend emits standard LLVM Bitcode v2 wrapped in an `MTLB`
   container directly in pure C++20 without linking LLVM, Clang, or any
   external LGPL code. The existing MSL emitter remains an independent
   correctness oracle and automatic fallback whenever AIR lowering is
   unsupported or disabled.

---

## 1. Overview & Dual-Backend Pipeline

```mermaid
flowchart LR
    BC["D3D9 bytecode / FFP"] --> DEC["Decoder\ndxmt9_shader_decoder.cpp"]
    DEC -->|"Decoded SM1/2/3"| LOW["SSA Lowering\ndxmt9_shader_ssa_ir.cpp"]
    LOW --> IR[["ADT Typed SSA ShaderIR\n(dxmt9::ir::IrModule)"]]
    IR --> VER1["Structural Verifier\n(verifyIr)"]
    VER1 --> OPT["Pure SSA Opt & Precision\n(fold, CSE, DCE, FP16 plan)"]
    OPT --> VER2["Post-Opt Verifier\n(verifyIr)"]
    VER2 -->|"Oracle / Fallback"| MSL["MSL Emitter\n(emitSsaIrToMsl)"]
    VER2 -->|"Default-ON (DXMT9_SHADER_AIR_BACKEND=1)"| AIR["Clean-Room AIR Emitter\n(dxmt9_shader_air_emitter.cpp)"]
    AIR --> BCW["Bitcode + MTLB Writer\n(dxmt9_air_bitcode_writer.cpp)"]
    MSL -->|"MTL4Compiler newLibraryWithDescriptor:"| LIB["MTLLibrary / BinaryArchive"]
    BCW -->|"newLibraryWithData:"| LIB
    LIB --> AGX["Apple AGX PSO / Hardware"]
```

Ownership map:

| Stage | File | Owns |
|---|---|---|
| Typed SSA IR, lowering, verifier, opt, precision, MSL emit | `src/dxmt9/shader/dxmt9_shader_ssa_ir.{hpp,cpp}` | `dxmt9::ir` ADT types, D3DBC-to-SSA mem2reg lowering, dominance/type verification, optimization passes, precision plan, and SSA-to-MSL emitter |
| Clean-room LLVM Bitcode & `MTLB` container | `src/dxmt9/shader/dxmt9_air_bitcode_writer.{hpp,cpp}` | Bitstream encoding, FIPS 180-4 SHA-256, `MTLB` header and section tags |
| SSA IR to AIR bitcode lowering | `src/dxmt9/shader/dxmt9_shader_air_emitter.{hpp,cpp}` | LLVM Bitcode v2 module construction, `air.*` intrinsics, AIR metadata schema (including `[[color(k)]]` tile inputs, `RawBufferPull`, `UDEC3`, `depth2d`), fail-closed `AirEmitResult` |
| Metal library loading | `src/dxmt9/pipeline/dxmt9_shader_archive.{hpp,mm}` | `makeLibraryFromData()` (`newLibraryWithData:`), archive integration, `useAirShaderBackend()` (default ON) |

Boundary rules:

- All files in `dxmt9_shader_pipeline_srcs` (`dxmt9_shader_ssa_ir.cpp`,
  `dxmt9_air_bitcode_writer.cpp`, `dxmt9_shader_air_emitter.cpp`) must remain
  pure C++20 value transforms free of Wine, Metal, Objective-C++, and external
  LLVM headers (`R-CORE-SHADER-9.6`, `R-CORE-SHADER-10.1`).
- Objective-C++ `MTLDevice` calls (`newLibraryWithData:`) stay strictly inside
  `.mm` files (`dxmt9_shader_archive.mm`).

---

## 2. ADT Typed SSA/CFG ShaderIR (`dxmt9::ir`)

### 2.1 Strongly Typed Handles and Types

Handles use distinct wrapper structs (`u32 id = kInvalid`, `valid()`,
`<=>`) so value, block, input, output, sampler, and scratch indices cannot be
accidentally mixed:

- `ValueId`, `BlockId`, `InputId`, `OutputId`, `SamplerId`, `ScratchId`.
- `ScalarType`: `{ Void, Bool, Int32, UInt32, Float16, Float32 }`.
- `ValueType`: `(ScalarType scalar, u8 lanes)` where `lanes` is `0` for `Void`
  and `1..4` for scalar/vector values.
- `PrecisionHint`: `{ Full, Partial }` (preserves D3D9 `_pp` permission).

### 2.2 Closed Instruction and Terminator ADTs

`InstPayload` is a closed `std::variant` over typed instruction nodes:

- Constants: `ConstFloat`, `ConstFloat4`, `ConstInt`, `ConstBool`.
- Stage/resource reads: `LoadInput`, `LoadConstFloat` (direct or relative
  `c[relAddr + index]`), `LoadConstInt`, `LoadConstBool`.
- Relative-indexed scratch fallback: `LoadScratch`, `StoreScratch`.
- Pure math & vector ops: `UnaryOp`, `BinaryOp`, `TernaryOp`, `Swizzle`,
  `ExtractLane`, `ConstructVec`, `WriteMaskMerge`.
- Texture & side effects: `SampleTex`, `Discard` (`TEXKILL` / alpha-test),
  `StoreOutput`.
- SSA merge: `Phi` (`std::vector<std::pair<BlockId, ValueId>>`).

`Terminator` is a closed `std::variant`:

- `Return{}`
- `Branch{ BlockId target }`
- `CondBranch{ ValueId cond, BlockId thenBlock, BlockId elseBlock }`

### 2.3 Structured CFG Regions & SSA Mem2Reg Promotion

- Non-indexed D3D9 temporary registers (`r0..r31`) and stage output slots are
  promoted to pure SSA values (`mem2reg`) during `lowerD3dbcToSsaIr()`.
- Relative-indexed temporary or output registers fall back explicitly to a
  declared `ScratchId` (`LoadScratch` / `StoreScratch`) rather than forcing
  non-indexed registers into stack arrays.
- `DEF` float constant declarations are captured in `defFloats` and propagated
  as compile-time SSA constants; relative reads over constants overlay any
  affected `DEF` entries without materializing a `float4[256]` local array.
- Structured control flow (`IfNode`, `LoopNode`, `BlockNode`) is recorded in
  `IrModule::structuredBody` alongside explicit CFG blocks and `Phi` nodes so
  emitters can traverse structured blocks directly without heuristic relooping.

---

## 3. Structural IR Verifier & Pure Passes

### 3.1 `verifyIr(const IrModule&)`

`verifyIr()` checks and returns a deterministic `VerifyResult` (`ok`, `error`,
`badBlock`, `badInst`):

1. Module has a valid entry block (`BlockId{0}`) and every block has a valid
   terminator referencing valid target `BlockId`s.
2. Every `ValueId` is defined exactly once by a live instruction in a reachable
   block and referenced only by instructions it dominates (with `Phi` incoming
   values checked at their corresponding predecessor blocks).
3. Operand `ValueType` scalar kinds and lane counts match each `InstPayload`
   contract; `Swizzle` and `ExtractLane` indices are strictly `< src.lanes`.
4. `Phi` incoming predecessor sets match the CFG predecessors of the owning
   block and every incoming `ValueId` matches the `Phi` result type.
5. Mandatory-Float outputs (vertex `Position`, pixel `Depth`) retain `Float32`
   scalar type.

### 3.2 Pure Transformation Pass Order

`optimizeSsaIr()` runs deterministic pure value passes and must preserve
`verifyIr(mod).ok`:

1. Constant folding and algebraic simplification (scalar/vector ALU, `Swizzle`,
   `ExtractLane(ConstructVec(...))`, `WriteMaskMerge` full-mask collapse,
   `Select` on constant `Bool`).
2. Dominator-scoped Common Subexpression Elimination (CSE) on pure nodes.
3. Dead-branch simplification (`CondBranch` on constant `Bool` collapsed to
   `Branch` with single-predecessor `Phi` cleanup).
4. Worklist Dead-Code Elimination (DCE) seeded by side-effecting roots
   (`StoreOutput`, `StoreScratch`, `Discard`, `CondBranch` conditions).

Production shader ALU in both Direct AIR and default MSL executes in exact
FP32 (matching desktop D3D9 GPUs and DXVK/D9VK); `_pp` ALU FP16 demotion and
`VSOut` FP16 are explicitly **out of scope** (see [spec.md](spec.md) §4).
Lossless format-proven FP16 remains active at I/O boundaries only:
`halfSampleSafeMask` (`air.sample_texture_*.v4f16` widened immediately via
`fpext` to `v4f32`) and `halfColorOutputMask` (`half4` fragment output for
`<= 16-bit` RT formats).

---

## 4. Clean-Room AIR Bitcode & `.metallib` Backend (`dxmt9::air`)

### 4.1 Zero-Dependency Bitstream & Container

`dxmt9_air_bitcode_writer.{hpp,cpp}` implements:

- **LLVM Bitstream writer**: standard magic (`0x42 0x43 0xC0 0xDE`), fixed-width
  and VBR fields, `Char6` strings, 32-bit word alignment, sub-block enter/exit
  length patching, unabbreviated records, and blobs.
- **LLVM Bitcode v2 layout**: `IDENTIFICATION_BLOCK`, `MODULE_BLOCK` (version 2,
  `air64-apple-macosx14.0.0` triple and data layout), `STRTAB_BLOCK`,
  `TYPE_BLOCK`, `CONSTANTS_BLOCK`, `FUNCTION_BLOCK`, `METADATA_BLOCK`, and
  `METADATA_KIND_BLOCK`.
- **Clean-room FIPS 180-4 SHA-256** over the emitted bitcode stream.
- **`MTLB` container writer**: 88-byte `MTLB` header followed by function entries
  (`NAME`, `TYPE`, `HASH`, `MDSZ`, `OFFT`, `VERS`, `ENDT`), public metadata
  (`VATT` and `VATY` omitted when a vertex shader has zero attributes, followed
  by `ENDT`), private metadata (`ENDT`), and raw LLVM bitcode payload.

### 4.2 Apple AIR Lowering & Metadata Schema

`dxmt9_shader_air_emitter.{hpp,cpp}` consumes `const ir::IrModule&` and produces
`AirEmitResult`:

- Supports both `AirAbiMode::Standalone` (`vertexMain`/`fragmentMain`) and
  `AirAbiMode::RuntimeDirect` (`dxmt9_vs`/`dxmt9_fs`, matching direct-wire
  constant buffer slots `VS=0` / `FS=0`).
- Emits `!air.version` (`{2, 6, 0}`), `!air.language_version` (`{"Metal", 3, 1, 0}`),
  `!air.compile_options`, and stage entry metadata (`!air.vertex` /
  `!air.fragment`).
- Maps stage inputs/outputs (`air.vertex_input`, `air.position`,
  `air.vertex_output`, `air.fragment_input`, `air.front_facing`,
  `air.render_target`, `air.depth`), constant buffers (`air.buffer` in
  `addrspace(2)`, including clamped relative indexing), and stack/scratch arrays
  (`alloca` + clamped GEP + masked `store`).
- Maps `dxmt9::ir` ops onto LLVM arithmetic/vector/CFG/aggregate instructions
  and `air.*` intrinsics (`air.fabs`, `air.fma`, `air.fmin`, `air.fmax`,
  `air.fast_sin`, `air.fast_cos`, `air.fast_rsqrt`, `air.fast_pow`,
  `air.fast_exp2`, `air.fast_log2`, `air.fract`, `air.saturate`,
  `air.discard_fragment`, and `air.sample_texture_{2d,cube,3d}` across
  `Plain`, `Project`, `Bias`, `Lod`, and `Grad`).
- Supports `VFace`, multi-render-target (`MRT`), and fragment `oDepth`.

### 4.3 Fail-Closed Contract

If `mod.hasUnsupportedLowering`, `!verifyIr(mod).ok`, or an instruction lies
outside the supported AIR lowering subset, `emitSsaIrToMetallib()` must return
`AirEmitResult{ .ok = false, .metallibBytes = {}, .error = ... }` without
emitting partial `.metallib` bytes. Callers fall back to MSL (`emitSsaIrToMsl`
or `makeTranslated*Source`).

---

## 5. Dual-Backend ABI & Fallback Policy

- **Default-on Direct AIR & fail-closed PipelineCache fallback**:
  `DXMT9_SHADER_AIR_BACKEND` defaults to `1` (clean-room Direct AIR `.metallib`
  primary backend inside `dxmt9::pipeline::Cache` `getOrBuildDrawPipeline` /
  `getOrLoadAirLibraryLocked`). Setting `DXMT9_SHADER_AIR_BACKEND=0` forces the
  MSL backend as an opt-out oracle. FFP shaders, debug overrides, or any `!ok`
  emission / `newLibraryWithData:` load error / `MTL4Compiler` PSO creation
  failure after `newLibraryWithData:` succeeds fall back fail-closed to MSL
  without poisoning cached AIR entries.
- **Cache key isolation**: AIR-emitted libraries carry explicit backend
  discriminants (`ShaderVariantKey::airBackend`,
  `ShaderSourceDebugEnvKey::airShaderBackend`, hashed into `ShaderVariantKeyHash`
  and `makePsoCacheKeyAxes`) so AIR and MSL artifacts never collide or alias in
  the shared `MTL4Archive`.
- **Formal cache safety & property binding**:
  `formal/tla/pipeline/ShaderDualBackendCache.tla` and
  `formal/tla/pipeline/DirectAirDefaultPromotionAndTileInput.tla` model-check
  backend key isolation, Subpass Fusion `[[color(k)]]` logical-slot binding,
  fail-closed MSL fallback without caching failed AIR entries, and cross-backend
  archive separation (plus failing `.counterexample.cfg` mutations), bound to
  runtime C++ behavior via `dxmt9-shader-dual-backend-prop-spec` and
  `dxmt9-shader-air-runtime-abi-spec`.
- For **programmable pixel shaders**, the Direct AIR stage cache derives
  sampler masks from the optimized SSA IR used for runtime ABI lowering.
  The IR and AIR caches evict independently. An IR miss rebuilds the optimized
  module to recover its masks even when the resulting AIR entry is still
  resident. Bound-texture presence and sample-transform
  masks are projected onto live `SampleTex` stages. Half-sample and FETCH4
  masks are projected onto declared samplers because the AIR emitter currently
  emits typed texture arguments and metadata for every sampler declaration,
  including declarations with no live sample. Legacy model 1 texture types
  are retained for every declared sampler because runtime ABI lowering replaces
  their types from draw context. Model 2/3 types come from bytecode declarations.
  Fused tile input mappings remain fully keyed because AIR emits their tile
  color parameters independently of sample liveness. The production projection
  is bound by an exhaustive three-slot truth table in
  `testAirSamplerCacheAxesFollowOptimizedIrAndEmitterReads` in
  `tests/native/shader/shader_dual_backend_prop_spec.cpp`. The dedicated runtime
  GPU stage-cache test checks that reuse preserves readback pixels.
- **ABI drift resilience**: Because Apple AIR is a private Apple bitcode ABI,
  any future macOS change that rejects emitted `.metallib` bytes automatically
  falls back to the MSL emitter without breaking rendering.

---

## 6. Four-Layer Verification & Promotion Gate

Against `specs/verification/requirements.md` `R-VERIF-1.5`–`1.8`, the pure value
transforms (`dxmt9::ir`, `dxmt9::air`) are gated by four deterministic layers,
while `dxmt9::pipeline::Cache` dual-backend routing is additionally proved with
TLA+:

1. **Layer 1 — Structural ADT, Verifier & Dual-Backend Property Gate (`dxmt9-shader-ssa-ir-spec`, `dxmt9-shader-dual-backend-prop-spec`, `ShaderDualBackendCache.tla`)**:
   Positive and negative tests proving `verifyIr()` rejects every malformed
   type, lane, dominance, and `Phi` invariant, `R-CORE-SHADER-8.5`–`8.10`
   property validation, and TLC verification of `ShaderDualBackendCache.tla`
   (393 states, 49 distinct, 0 errors + 3 failing counterexamples).
2. **Layer 2 — Software VM Differential Property & Fuzz Gate (`dxmt9-shader-ssa-ir-spec`)**:
   Evaluates `IrModule` on an independent software VM and compares outputs
   against the legacy D3DBC VM across seeded random SM2/SM3 VS/PS programs
   (pre-opt `IrModule` == D3DBC VM, and post-opt `IrModule` == pre-opt
   `IrModule`).
3. **Layer 3 — Offline `applegpu` AGX G13 Binary Comparison (`dxmt9-shader-air-diff-spec`, `dxmt9-shader-air-adversarial-spec`)**:
   Compiles representative and adversarial shaders via both MSL and AIR `.metallib`
   into `MTLBinaryArchive` (`agx_archive_compile.mm`) and inspects
   `subprojects/applegpu` disassembly to assert `stack_ops == 0`,
   `air.todo_ops <= msl.todo_ops`, and matching `sample_mask`/`zs_emit` placement
   (including `tex_branch_texkill` and `odepth_write`).
4. **Layer 4 — Corpus, Runtime ABI, Adversarial FP16 & Live Metal GPU Pixel Differential Oracle (`dxmt9-shader-air-smoke-spec`, `dxmt9-shader-air-diff-spec`, `dxmt9-shader-air-runtime-abi-spec`, `dxmt9-shader-air-adversarial-spec`, `dxmt9-shader-corpus-air-diff`)**:
   - `dxmt9-shader-air-diff-spec`: 60/60 SM3 VS+FS GPU parity pairs and 20-pair cold-compile benchmark.
   - `dxmt9-shader-air-runtime-abi-spec`: 11 live Metal runtime ABI + `PipelineCache` checks (`sample_2d_{plain,project,bias,lod,grad}`, `sample_{cube,volume3d}`, `mrt_plus_odepth`, `vface_cw_ccw`, `scratch_rel_temp`, fail-closed routing/fallback).
   - `dxmt9-shader-air-adversarial-spec`: IEEE-754 numerical edge cases on `RGBA16Float`, `dsx`/`dsy` + partial `TEXKILL`, and all 5 FP16 precision oracle state classes.
   - `dxmt9-shader-corpus-air-diff`: scans all 266 corpus files (`MANIFEST.toml`), validates 191/191 SSA-verified `Standalone` + `RuntimeDirect` `.metallib` loads on `MTLDevice` (`air_mismatch=0`), and runs all 4 `direct_wire/` runtime corpus tests under `DXMT9_SHADER_AIR_BACKEND=1`.

To bridge these isolated corpus/unit fixtures and wild Wine benchmarks,
[batch-gate/spec.md](../batch-gate/spec.md) (`R-CORE-SHADER-12.*`)
specifies the offline real-world D3DBC batch gate (`dxmt9-shader-air-batch-gate`)
combining static `.metallib` loading, synthetic-input PS/VS GPU pixel diff,
and opt-in `applegpu` AGX disassembly over locally cached application shader
dumps.

Direct AIR is promoted to default-on (`DXMT9_SHADER_AIR_BACKEND=1`, opt-out
`0`) for programmable D3DBC shaders (including TBDR Subpass Fusion
`[[color(k)]]` tile inputs, `RawBufferPull` `LoadVertexStream`, `StageIn`
`UDEC3`, `depth2d` sampling, `Fetch4`, and `fragmentlessDepthOnly`) while
retaining automatic fail-closed MSL fallback for FFP shaders, debug overrides,
and any unsupported IR construct.

### 6.1 Certified SSA IR -> Direct AIR Translation Validation (`F-SHADER-3`)

To remove the C++ AIR emitter (`dxmt9_shader_air_{emitter,ops}.cpp`) from the
per-shader semantic trust boundary without rewriting the emitter in Lean 4,
`formal/lean/Dxmt9AirValidator/` implements a core-only **certified translation
validator** (`dxmt9-shader-air-validator`):

- **Zero-overhead trace hook:** `emitSsaIrToMetallib()` keeps its existing fast
  path with zero trace serialization overhead. A companion entry point,
  `emitSsaIrToMetallibWithTrace()`, emits an `AirTranslationTrace` (`TRACE_V1`)
  right after deferred `Phi` resolution and before bitstream packing, capturing
  the pre-expansion `IrModule`, post-expansion `IrModule`, emitted
  `AirLlvmBuilder` instruction records/constants/globals/intrinsics/parameters,
  `rpoOrder`, `effectiveLaneMask`, `irValToLlvmVal`, `outFieldIndex`, and the
  block-0 prologue cross-block value tables (`scratchAllocaVals`,
  `rawStreamBaseVals`, `fetch4OfsVal`).
- **Two-stage certified check:**
  1. `checkExpandDiscards(preIr, expIr)` verifies exact structural equivalence
     against the proved `expandAllCondDiscards` CFG pass (`F-SHADER-3.2`).
  2. `validateExpIrToAir(expIr, air, witness)` performs per-block symbolic
     execution (`SymExec`) over both `IrLang` (25 `InstPayload` variants, 3
     terminators) and `AirLang` (17 `AirLlvmBuilder` opcodes), verifying live
     SSA values under `packLanes(effectiveLaneMask[v], ·)` (`F-SHADER-3.3`),
     scratch array memory, discard flags, `StoreOutput` struct fields, branch
     targets, and `Phi` incoming edge values across all reachable blocks
     (`F-SHADER-3.1`).
- **Semantic boundaries:** Proofs quantify over any deterministic
  `LawfulOracle` (`ExtOracle`) for opaque texture/transcendental/derivative
  primitives and distinguish `MathMode::Strict` from `MathMode::FastMath`
  (admitting raw fast `fdiv 1.0 / x` for `RCP` only when `FastMath` is enabled
  and Lean's certified lower-bound check proves `x >= 1e-6f`). Bitstream
  serialization (`BitstreamWriter`/`MTLB`), Apple `AIR -> AGX` lowering,
  hardware IEEE ULP rounding, and MSL frontend parsing remain outside Lean
  validator scope and continue to be grounded by Layers 3 and 4.
- **Live binding & negative controls:** `dxmt9-shader-air-certified-validation-spec`
  pipes live `emitSsaIrToMetallibWithTrace()` output across SM1/SM2/SM3 VS and
  PS shaders (`Standalone` and `RuntimeDirect`) to `dxmt9-shader-air-validator`
  and verifies rejection of mutated traces (`kFcmpOne`, wrong narrow lane index,
  flipped `VSelect`, dropped `Discard`, unguarded strict `RCP`, swapped MRT
  output field, and broken `Phi` predecessor; `F-SHADER-3.4`).
- **Corpus, batch-gate, and opt-in runtime wiring:**
  - `dxmt9_shader_air_validator_client.{hpp,cpp}` provides a shared
    thread-safe persistent IPC client (`AirValidatorClient`) and runtime gate
    (`certifyRuntimeAirTrace`).
  - `dxmt9-pipeline-cache` invokes `emitSsaIrToMetallibWithTrace()` only when
    `DXMT9_CERTIFY_AIR` is enabled (`1`/`fallback` logs `REJECT` and falls back
    to MSL; `strict`/`abort` logs `REJECT` and aborts; `0`/unset keeps the
    zero-overhead fast path), using `DXMT9_CERTIFY_AIR_VALIDATOR` (default
    `formal/lean/.lake/build/bin/dxmt9-shader-air-validator`).
  - `shader_runner_dxmt9 --diff-air-manifest <manifest> --certify-air <bin>`
    (`dxmt9-shader-corpus-air-diff`) certifies every SSA-verified corpus shader
    in both ABIs and enables `DXMT9_CERTIFY_AIR=strict` across the live
    `direct_wire/` runtime corpus tests.
  - `dxmt9-shader-air-batch-gate --certify-air <bin>` certifies every
    emitted shader in offline real-world D3DBC dump sweeps (see
    [batch-gate/spec.md](../batch-gate/spec.md)).

---

## 7. License & Provenance Boundary

All files implementing `dxmt9::ir` and `dxmt9::air` (`dxmt9_shader_ssa_ir.*`,
`dxmt9_air_bitcode_writer.*`, `dxmt9_shader_air_emitter.*`) must remain 100%
clean-room LGPL-2.1-or-later dxmt9 code. No source code may be copied from Wine or
from LGPL-licensed files in external repositories.
