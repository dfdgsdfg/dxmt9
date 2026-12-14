---
type: "Spec"
title: "Unified IrModule Runtime Absorption & Dual MSL/AIR Backends"
description: "Specification for absorbing all remaining legacy runtime MSL translator features into dxmt9::ir::IrModule and serving both runtime MSL and direct AIR/.metallib emission from one typed SSA/CFG IR contract."
tags: [d3d9, shader, ir, msl, air, metallib, d3dbc, unified-backend]
---

# Unified IrModule Runtime Absorption & Dual MSL/AIR Backends

Status: Implemented specification (`R-CORE-SHADER-13.1` – `R-CORE-SHADER-13.10`)
Companions: [requirements.md](../requirements.md), [spec.md](../spec.md), [ir-air/spec.md](../ir-air/spec.md), [batch-gate/spec.md](../batch-gate/spec.md)

## 1. Purpose, Scope, and Single-IR Architecture

`dxmt9` translates all D3DBC bytecode through a single unified shader IR
pipeline (Wave 4 retired the legacy standalone MSL translator):

1. **Former legacy runtime MSL path (retired in Wave 4)**:
   previously owned production runtime ABI knobs (`ShaderSourceContext`: `argbufHybrid`,
   `argbufResourceArray`, fragment `fog`/`alphaTest` tails, `clipPlanes`,
   `fetch4`, `x8AlphaOneTextureMask`, `sampledDepthTextureMask`, `samplerLodBias`,
   `halfPixelFixup`, `pointSize`, `vsOutLayout`, `useStageInVertexFetch`, debug
   overrides), structured loops/subroutines, predicates, and full SM 1.x
   semantics.
2. **Unified SSA IR & dual MSL/AIR pipeline (`dxmt9::ir::IrModule` -> `emitRuntimeMsl` / `dxmt9::air`)**:
   owns all production runtime ABI lowering (`lowerRuntimeAbi`), algebraic-data-type
   SSA/CFG blocks, verified IR optimization passes (including scalar SFU lowering,
   post-ABI constant folding/CSE, and FP16 normal-range guards), runtime MSL emission,
   and Metal 4 direct AIR `.metallib` emission (`air.compile.denorms_disable`).

This specification absorbs **all** legacy runtime MSL features directly into
`dxmt9::ir::IrModule` and splits translation into two pure, explicit IR stages
so that both runtime backends—runtime MSL (`emitRuntimeMsl`) and direct AIR
(`.metallib`, `emitSsaIrToMetallib`)—consume one verified, ABI-lowered
`IrModule` without duplicating D3D9 semantics or runtime tail logic.

### 1.1 Two-Stage Single-IR Pipeline

```mermaid
flowchart LR
    D3DBC["D3DBC Bytecode"] --> DEC["D3DBC Decoder & Call Inliner"]
    DEC --> CORE["lowerD3dbcToSsaIr -> IrModule (Pure D3D9 Semantics)"]
    CORE --> V1["verifyIr + optimizeSsaIr"]
    CTX["ShaderSourceContext (Runtime ABI & Pipeline Knobs)"] --> ABI["lowerRuntimeAbi(IrModule, ShaderSourceContext)"]
    V1 --> ABI
    ABI --> V2["verifyIr (Post-ABI Structural Check)"]
    V2 --> MSL["emitRuntimeMsl -> Metal Source String"]
    V2 --> AIR["emitSsaIrToMetallib -> Direct AIR .metallib"]
```

### 1.2 Boundary & Ownership Contract

| Stage / Component | Responsibility | Must NOT Do |
|---|---|---|
| D3DBC Decoder & `lowerD3dbcToSsaIr` | Decode SM 1.x–3.x opcodes, inline non-recursive subroutines, emit structured `LoopNode`/`IfNode`/`p0` SSA blocks | Inspect `ShaderSourceContext`, Metal buffer slots, or `argbufHybrid` layout |
| `lowerRuntimeAbi(IrModule&, const ShaderSourceContext&)` | Materialize `IrAbiContract`, vertex fetch mode, uniform/argbuf slot loads, `[[clip_distance]]`, `[[sample_mask]]`, `Fetch4`, `x8AlphaOne`, `fog`/`alphaTest` tails, SM 1.x `r0` epilogue, debug/nan guards | Emit MSL text or LLVM/AIR bitcode strings |
| `emitRuntimeMsl(const IrModule&)` | Pure AST/SSA printer emitting Metal shader source matching the post-ABI `IrModule` | Re-derive fog formulas, alpha-test switches, clip-plane fixups, SM 1.x semantics, or argbuf slot heuristics |
| `emitSsaIrToMetallib(const IrModule&)` | Pure LLVM/AIR encoder emitting Apple Metal 4 bitcode + `.metallib` wrapper matching the post-ABI `IrModule` | Silently drop `IrAbiContract` requirements or invent divergent tail/resource semantics |

---

## 2. Algebraic Data Type Extensions to `IrModule`

All extensions below are defined cleanly inside `dxmt9::ir`
(`src/dxmt9/shader/dxmt9_shader_ssa_ir.hpp` and companion IR headers) as strongly typed
POD/ADT records rather than stringly-typed attributes or backend conditionals.

### 2.1 Runtime ABI Contract (`IrAbiContract`)

Every `IrModule` carries an optional (populated after `lowerRuntimeAbi`)
`IrAbiContract` value describing the exact Metal binding and epilogue shape:

- **`BindingMode`**:
  - `DirectSlots`: direct stage buffer/texture/sampler bindings on Metal 4
    `MTL4ArgumentTable`, including direct 11-bank VS float constant banks
    (Bank 0 split into four 8-vec4 sub-banks + Banks 1–7) and direct PS float
    constant banks (omitting unused `buffer(0)` when no runtime integer
    constants are read).
- **`VertexFetchMode`**:
  - `StageIn`: typed `[[stage_in]]` attribute inputs ordered by `vertexDescriptor`.
  - `RawBufferPull`: direct pull from vertex buffers + `DrawVolatile` at
    `buffer(5)` using vertex/instance IDs and stream stride/offset descriptors.
- **`FunctionConstantId`** (`[[function_constant(N)]]`, `useFunctionConstants`):
  - `AlphaTestEnable = 1` (`uint dxmt9_fc_alpha_test`: `0=off`, `2..7=D3DCMPFUNC`, `8=dynamic`)
  - `FogEnable = 2` (`uint dxmt9_fc_fog`: `0=off`, `1..3=table linear/exp/exp2`, `4=vertex`, `5=dynamic`)
  - Emitted natively in both `emitRuntimeMsl` and `emitSsaIrToMetallib` (`.metallib` `CNST` tag + `!air.function_constants` + `air.fc_initializer` globals) so all alphaTest/fog PSO variants share one cached AIR `MTLLibrary`.
- **Canonical Metal Buffer Slots**:
  - `buffer(0..3)`: primary constant/fixup buffers (`VsConsts`, `PsConsts`,
    `FfpVsConsts` 2640 B 16-byte padded, `ProgVsFixupConsts`, `FfpPsConsts`)
  - `buffer(4)`: `SamplerLodBias` (per-sampler `float` LOD bias table when non-zero)
  - `buffer(5)`: `DrawVolatile` (VS raw vertex pull / instance metadata) / `FsVolatile` (fragment runtime alpha-ref, alpha-test fallback, sample mask, bool mask)
  - `buffer(21..28)` / `buffer(6..12)`: Direct VS/PS float constant banks under `DirectSlots`
- **Pipeline / Output Modifiers captured in `IrAbiContract`**:
  - `clipPlaneMask` (bitmask of active user clip planes `0..5`)
  - `vsOutLayout` (trimmed VS output varying bitmask / register map)
  - `halfColorOutputMask` (`half4` vs `float4` RT color precision per MRT)
  - `isPointPrimitive` (point-size output + clamp `[1.0, maxPointSize]` semantics)
  - `fogActive`, `alphaTestActive`, `multisampleMaskActive`,
    `stripFogAlphaTestForTileBase`, `fragmentlessDepthOnly`
  - `fetch4SamplerMask`, `x8AlphaOneTextureMask`, `sampledDepthTextureMask`,
    `samplerLodBias`
  - `useFunctionConstants`
  - Debug/diagnostic flags: `stripAlphaTestForDebug`, `stripFogForDebug`,
    `forceTextureWhiteForDebug`, `forceSampledDepthWhiteForDebug`,
    `sanitizeNonFinite`

### 2.2 New Typed IR Instructions & Semantics

To represent all runtime ABI and D3D9 features explicitly in SSA form, `dxmt9::ir`
adds typed ADT payload variants (rejecting raw string injection):

1. **`LoadRuntimeUniform { RuntimeUniformSource source, uint16_t fieldId, uint16_t index }`**:
   reads typed fields from `VsConsts`, `PsConsts`, `ProgVsFixupConsts`,
   `FfpVsConsts`, `DrawVolatile`, `FsVolatile`, `SamplerLodBias`, or
   `ArgbufLayout` (`vsBank0..7`, etc.).
2. **`LoadFunctionConstant { FunctionConstantId id }`**:
   reads `[[function_constant(0..2)]]` boolean/mask specializations when
   `useFunctionConstants` is enabled.
3. **`LoadVertexStream { uint8_t streamIndex, uint16_t offsetBytes, VertexFormat format }`**:
   explicit raw-buffer vertex pull used when `VertexFetchMode::RawBufferPull`
   replaces `StageIn`.
4. **Output Semantics**:
   - `OutputSemantic::ClipDistance` with explicit array length (`<= 6` on
     Metal): emitted as a **single** `float clip_dist[N] [[clip_distance]]`
     declaration per Apple7+ Metal rules; duplicate declarations are rejected by
     `verifyIr`.
   - `OutputSemantic::SampleMask`: fragment `uint [[sample_mask]]` output when
     `multisampleMaskActive` is enabled.
5. **Texture Sampling Extensions**:
   - `SampleKind::Fetch4`: 4-texel `gather(sampler, uv)` sampling for samplers
     marked in `fetch4SamplerMask` (projected/2D coordinates matching D3D9
     `FOURCC_DF16`/`ATI` Fetch4 channel order `(.w, .z, .x, .y)` or `.gather`).
   - `SampleFlags` bitfield on `SampleInst` (verified during `lowerRuntimeAbi`):
     `ForceX8AlphaOne` (static or gated by `kFcX8Mask` / `FsVolatile`),
     `SampledDepthCompare`, `ApplyLodBiasSlot4`, `DebugForceWhite`, and
     `DebugForceDepthWhite`.
6. **Predicates (`p0` and `SETP`)**:
   - First-class predicate register state (`PredReg` `p0`, 4-lane `bool4` SSA
     value or explicit predicate operand on `Inst`) supporting `SETP`
     (component-wise compare modes `GT`, `LT`, `GE`, `LE`, `EQ`, `NE`),
     predicated ALU write-masking (`@p0`), predicated `TEXKILL` / discard, and
     `BREAKP`.

### 2.3 Structured Loops, Early Break, and Decoder-Inlined Subroutines

1. **Structured Loop ADT (`LoopNode`)**:
   - Replaces arbitrary backward branches with a structured `LoopNode` inside
     `IrBlock` / CFG regions supporting both `LOOP aL, iN` / `ENDLOOP` and
     `REP iN` / `ENDREP`.
   - Each `LoopNode` tracks:
     - Optional integer constant register `i[N]` (`iterConstReg`) driving loop
       start/count/step (`aL.start`, `count`, `step`) or static `REP` count.
     - Explicit loop-carried SSA `Phi` pairs (including `aL` loop counter
       induction when referenced inside relative `c[aL + offset]` addressing).
     - `Break` / `CondBreak` / `PredBreak` (`BREAK`, `BREAKC`, `BREAKP`) nodes
       lowering to structured loop-exit branches without invalid cross-region
       jumps.
     - Nested `LoopNode` / `IfNode` composition with monotonic loop-depth bounds
       enforced by `verifyIr`.
2. **AIR Two-Pass Loop `Phi` Backedge Resolution**:
   - In `dxmt9_shader_air_emitter.cpp`, loop header `Phi` nodes reference SSA
     latch values produced inside the loop body whose LLVM value IDs do not yet
     exist when emitting the loop header.
   - The AIR emitter must use **two-pass `Phi` backedge resolution**: emit the
     header `Phi` with placeholder/deferred incoming-edge slot metadata, emit the
     loop body and latch block so all latch SSA values receive concrete LLVM
     value IDs, and then patch the header `Phi` incoming `[val, %latch]` operands
     before bitcode serialization.
3. **Decoder-Inlined Subroutines (`CALL`, `CALLNZ`, `LABEL`, `RET`)**:
   - Non-recursive D3DBC subroutines are validated and **inlined during D3DBC
     decoding** before `IrModule` construction (eliminating runtime indirect/call
     stack overhead and keeping `IrModule` intra-procedural).
   - Decoder tracks active call stack labels (`l[N]`):
     - On `CALL lN` / `CALLNZ lN, p0|bN`: checks call depth limit and rejects
       direct or mutual recursion fail-closed (returning explicit unsupported
       diagnostic for fallback, never infinite looping).
     - `CALLNZ` lowers cleanly to an `IfNode` guarding the inlined body on the
       predicate/bool constant condition; `RET` inside an inlined callee lowers
       to early exit of that inlined region; top-level `RET` ends the shader main
       block.

### 2.4 Complete SM 1.x Semantic Absorption

`lowerD3dbcToSsaIr` absorbs the complete SM 1.x vertex and pixel shader
instruction set into `IrModule`:

- **`vs_1_1`**:
  - Exponent/color/clip semantics (`oPos`, `oD0..1`, `oT0..7`, `oFog`, `oPts`),
    SM 1.x literal/constant index clamping behavior, and `LOGP`/`EXPP`
    precision aliases.
- **`ps_1_1` – `ps_1_4`**:
  - `PHASE` boundary semantics (`ps_1_4` phase 1 texture/ALU registers
    separated from phase 2 with proper `r0..r5` / `t0..t5` state handoff).
  - Coissue scheduling (`+` bit on paired instruction) evaluated sequentially
    in original D3DBC order without read-after-write hazards inside a pair.
  - Complete SM 1.x source modifiers (`_x2` scalar scale, `_bx2` signed bias
    `2*x - 1`, `_bias` `x - 0.5`, `1 - x` complement, `-x` negate, `_abs`) and
    destination shift/saturate modifiers (`_x2`, `_x4`, `_x8`, `_d2`, `_d4`,
    `_d8`, `_sat`), explicitly distinct from generic clamping.
  - Implicit SM 1.x fragment output epilogue: reading final `r0` (with half/full
    precision preserved via `halfColorOutputMask`) as `Color0` when no `oC0`
    output instruction is emitted.
  - Legacy SM 1.x texture/projection opcodes mapped to typed `IrModule` ops:
    `TEXCOORD`, `TEXBEM`, `TEXBEML`, `BEM`, `TEXREG2AR`, `TEXREG2GB`,
    `TEXREG2RGB`, `TEXM3x2PAD`, `TEXM3x2TEX`, `TEXM3x3PAD`, `TEXM3x3TEX`,
    `TEXM3x3SPEC`, `TEXM3x3VSPEC`, `TEXDP3`, `TEXDP3TEX`, `TEXDEPTH`.

---

## 3. Runtime ABI Lowering Pass (`lowerRuntimeAbi`)

`lowerRuntimeAbi(IrModule&, const ShaderSourceContext&)` is a deterministic,
pure IR->IR pass invoked **after** `verifyIr()` + `optimizeSsaIr()` and
**before** either backend emits output:

1. **Contract Attachment**: populates `IrModule::abiContract` from
   `ShaderSourceContext` (failing closed if any requested combination is invalid
   or unsupported by the target backend).
2. **Vertex Stage Transforms**:
   - Converts `StageIn` vs `RawBufferPull` (`LoadVertexStream` + `DrawVolatile`
     at `buffer(1)`).
   - Remaps constant loads (`c[N]`, `c[aL + N]`) to `DirectSlots`, `ArgbufHybrid`
     (`buffer(30)` + `vsBank0..7`), or `ArgbufResourceArray`.
   - Applies `ProgVsFixupConsts` half-pixel fixup (`pos.xy += fixup.xy * pos.w`)
     when required, clamps `PointSize` when `isPointPrimitive`, emits single-array
     `ClipDistance` computation from world/view/clip position + `clipPlaneMask`
     user clip planes, and prunes dead VS outputs against `vsOutLayout`.
3. **Fragment Stage Transforms**:
   - Rewrites sampler/texture operations with `Fetch4`, `x8AlphaOne` (`kFcX8Mask`
     / `FsVolatile`), `sampledDepthTextureMask`, `samplerLodBias` (`buffer(4)`),
     and debug white probes (`forceTextureWhite*`, `forceSampledDepthWhite*`).
   - Materializes SM 1.x implicit `r0` -> `Color0` output when applicable.
   - Emits `sanitizeNonFinite` guards (`isnan`/`isinf` clamp to `0`) when active.
   - Emits fragment `alphaTest` epilogue (`kFcAlphaTest` or `FsVolatile`
     compare switch + `discard`) unless stripped by `stripAlphaTestForDebug` or
     `stripFogAlphaTestForTileBase`.
   - Emits fragment `fog` epilogue (`kFcFog` or `FsVolatile` + `dxmt9_compute_fog_factor`
     / `dxmt9_apply_fog` equivalent IR ops over linear/exp/exp2 modes) unless
     stripped by `stripFogForDebug` or `stripFogAlphaTestForTileBase`.
   - Applies `halfColorOutputMask` output type conversion, `multisampleMaskActive`
     `SampleMask` export, and `fragmentlessDepthOnly` color-export elimination.
4. **Post-ABI Verification (`verifyIr`)**: checks every SSA edge, loop/Phi
   dominance, single `ClipDistance` declaration, and `IrAbiContract` consistency
   prior to backend dispatch.

---

## 4. Dual Backend Contracts & Safety Rules

### 4.1 `emitRuntimeMsl(const IrModule&)`

- Consumes a post-ABI verified `IrModule` (`abiContract.has_value() == true`).
- Emits deterministic, human-readable Metal source matching runtime entry points
  (`dxmt9_vs` / `dxmt9_fs`) and exact buffer/texture/sampler/function-constant
  indices (`buffer(0..5)`, `buffer(30)`, `function_constant(0..2)`).
- Must contain **zero** shadow re-implementations of D3D9 fog, alpha test, clip
  planes, `x8` alpha-one, `fetch4` reordering, or SM 1.x rules; all of those
  arrive already lowered inside `IrModule`.

### 4.2 `emitSsaIrToMetallib(const IrModule&)`

- Consumes the exact same post-ABI verified `IrModule`, covering both D3D9 bytecode
  (`lowerD3dbcToSsaIr` + `lowerRuntimeAbi`) and Fixed-Function Pipeline stages
  (`lowerFfpVertexToSsaIr` / `lowerFfpPixelToSsaIr` in `dxmt9_ffp_ir_lower.cpp`,
  including hybrid bytecode↔FFP pairs).
- Pipeline cache dispatches through the closed `CompiledDrawShaderArtifact =
  std::variant<MslShaderPair, AirShaderPair>` ADT (`dxmt9_shader_backend_adt.hpp`),
  backed by bounded O(1) LRU stage caches (`LruMap` in `dxmt9_lru_cache.hpp`) for
  optimized IR, AIR stage entries, and loaded `MTLLibrary` handles.
- Rolling `.delta.0..3` Metal 4 archives compact automatically via
  `MTL4Compiler + lookupArchives` into an atomic `.tmp.<pid>` + `rename()` base
  promotion guarded by `shouldCommitCompactedBase` (`ArchiveCompactionSafety.tla`).
- Function constants `[[function_constant(1..2)]]`, `fetch4` (`gather`),
  `[[clip_distance]]`, `[[sample_mask]]`, `[[point_coord]]`, two-pass `Phi` loop
  backedges, and `half4` vs `float4` outputs must pass `MTLDevice` library load +
  specialization constant tests as well as Metal validation.

### 4.3 Cache Isolation & Fail-Closed Diagnostics

- Pipeline / shader cache keys must incorporate the active backend identity and
  relevant `IrAbiContract` hash so MSL-compiled and AIR-compiled artifacts
  never alias (preserving `ShaderDualBackendCache.tla` invariants).
- During rollout Waves 1–3, any unimplemented opcode or ABI feature returns an
  explicit fail-closed `UnsupportedIrFeature` / `FallbackReason` telemetry entry
  counted cleanly in diagnostics and the batch gate report.

---

## 5. Four-Wave Migration Plan & Verification Matrix

| Wave | Scope | Exit Gate |
|---|---|---|
| **Wave 1: Core IR Completion** | Structured `LoopNode`/`aL`/`BREAK*`, decoder-inlined `CALL*`/`RET`, `SETP`/`p0`, complete SM 1.x (`PHASE`, coissue, modifiers, `r0`, `TEXCOORD`, `TEXDEPTH`, `TEXBEM*`, `TEXREG2*`, `TEXM3x*`) in `lowerD3dbcToSsaIr`; two-pass loop `Phi` in AIR | `dxmt9-shader-corpus-air-diff` hits `225/225` and SFIV `dxmt9-shader-air-batch-gate` reaches `450/450` with `0` GPU/VM mismatches |
| **Wave 2: `lowerRuntimeAbi` + `emitRuntimeMsl` Shadow Parity** | Implement `IrAbiContract`, new ABI IR nodes, and `lowerRuntimeAbi(IrModule&, ShaderSourceContext&)`; build `emitRuntimeMsl(const IrModule&)` and validate MSL AST/GPU parity against the legacy runtime MSL translator across all context permutations (direct, `argbufHybrid`, `argbufResourceArray`, `function_constant`, `clipPlanes`, `fog`, `alphaTest`, `fetch4`, `x8AlphaOne`, `StageIn` vs `RawBufferPull`) | Differential unit + synthetic GPU suite (`0` pixel diffs between legacy MSL and `emitRuntimeMsl` on all ABI permutations); `DXMT9_SHADER_UNIFIED_MSL` canary |
| **Wave 3: AIR Runtime ABI Parity & Wild Qualification** | Implement full `IrAbiContract` lowering in `emitSsaIrToMetallib` (incl. `buffer(30)` argbuf, `buffer(4)`/`buffer(5)` volatiles, `[[function_constant(0..2)]]`, `[[clip_distance]]`, `Fetch4`, `[[sample_mask]]`); cut runtime MSL to `emitRuntimeMsl` and test AIR parity on full ABI diff matrix + wild 3DMark05/06 & SFIV benchmark lanes | `dxmt9-shader-air-runtime-abi-spec`, `dxmt9-shader-dual-backend-prop-spec`, offline batch gates (`0` mismatches), and wild 3DMark05 + SFIV A/B green |
| **Wave 4: Legacy Retirement** | Delete the legacy runtime MSL translator and legacy IR optimizer files, remove transitional shadow and IR-opt flags, update specs/gaps | Single `IrModule` pipeline in `src/dxmt9/`; native + conformance + batch gate tests green; `git diff --check` clean |

### 5.1 Traceability to Requirements (`R-CORE-SHADER-13.*`)

| Requirement | Covered Section | Primary Verification |
|---|---|---|
| `R-CORE-SHADER-13.1` | §1.1, §1.2, §2.1 | `lowerRuntimeAbi` separation & clean ownership audit |
| `R-CORE-SHADER-13.2` | §2.1, §2.2, §3 | `ArgbufHybrid` (`buffer(30)`) + `ArgbufResourceArray` ABI tests |
| `R-CORE-SHADER-13.3` | §2.1, §2.2, §3.3 | Fragment `fog` + `alphaTest` + `function_constant(0..2)` + `FsVolatile` diff tests |
| `R-CORE-SHADER-13.4` | §2.1, §2.2, §3.2 | `clipPlanes` single `[[clip_distance]]`, `halfPixelFixup`, `pointSize`, `vsOutLayout`, `StageIn`/`RawBufferPull` tests |
| `R-CORE-SHADER-13.5` | §2.1, §2.2, §3.3 | `Fetch4`, `x8AlphaOne`, `sampledDepth`, `SamplerLodBias` (`buffer(4)`), debug probes, `[[sample_mask]]` tests |
| `R-CORE-SHADER-13.6` | §2.3 | `LoopNode`/`aL`/`BREAK*`, two-pass AIR `Phi` backedges, decoder-inlined `CALL*`/`RET`, `SETP`/`p0` tests |
| `R-CORE-SHADER-13.7` | §2.4 | Complete SM 1.x (`vs_1_1`, `ps_1_1..1_4`, `PHASE`, coissue, modifiers, `r0`, legacy texture opcodes) -> `225/225` corpus |
| `R-CORE-SHADER-13.8` | §3, §4.1 | `emitRuntimeMsl` parity against legacy runtime MSL across ABI matrix |
| `R-CORE-SHADER-13.9` | §4.2, §4.3 | Dual MSL vs AIR equivalence across full `ShaderSourceContext` ABI matrix + cache isolation (`ShaderDualBackendCache.tla`) |
| `R-CORE-SHADER-13.10` | §5 (Waves 1–4) | Phased cutover + retirement of legacy runtime MSL translator & IR optimizer without regression |
