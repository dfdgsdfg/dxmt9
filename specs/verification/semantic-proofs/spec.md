---
type: "Spec"
title: "API Semantic Translation Verification Specification (D3D9 -> Transform -> Metal)"
description: "Architecture, commutative-diagram Lean 4 modules, executable C++ differential oracle binding, and Metal GPU hardware grounding for Priorities 1–3 semantic translation proofs."
tags: [specs, verification, semantic-proofs, lean4, metal, d3d9, spec]
---

# API Semantic Translation Verification Specification

## Overview

This specification defines the **Source API (`Sem_D3D9`) → Transform (`Translate`)
→ Target API (`Sem_Metal`)** formal verification and **Lean-first `constexpr`
reflection** architecture fulfilling [requirements.md](requirements.md)
(`R-VERIF-18`–`44`).

While [ring-proofs](../ring-proofs/spec.md) (`R-VERIF-10`) and
[formal-proofs](../formal-proofs/spec.md) (`R-VERIF-11`–`17`) prove stateful
ring, pass-graph, lifetime, query, wire, and policy-table invariants,
`Dxmt9Semantics` closes the orthogonal failure class of **semantic translation
inversion** (such as inverted Y-axis half-pixel fixups, missing `def` constant
overlays on a single lowering branch, or mis-mapped blend/swizzle tables).

Active implementation status is tracked in [gap.md](gap.md).

---

## Commutative-Diagram Architecture

```mermaid
flowchart LR
  D3D["Source API Input<br/>D3D9 Vertex / Shader / State"] --> SEM_D3D["Independent D3D9 Semantics<br/>Sem_D3D9 (Lean Spec Axioms)"]
  D3D --> TRANS["dxmt9 Translation<br/>Translate (Lean Model)"]
  TRANS --> SEM_MTL["Independent Metal Semantics<br/>Sem_Metal (Lean Spec Axioms)"]
  SEM_D3D -->|"Lift (exact pixel/channel/value map)"| EQ{"Lean 4 Theorem<br/>Sem_Metal(Translate(x)) = Lift(Sem_D3D9(x))"}
  SEM_MTL --> EQ
  TRANS <-->|"Tier 2: dxmt9-semantics-lean-oracle<br/>dxmt9-semantics-lean-differential-spec"| CPP["Production C++ Owners<br/>core_format.cpp, dxmt9_direct_metal_constants.cpp,<br/>dxmt9_format_convert.cpp, dxmt9_draw_state.hpp"]
  TRANS -->|"Tier 1: dxmt9-semantics-codegen<br/>constexpr *.generated.hpp (zero-drift gate)"| GEN["Generated C++23 constexpr Tables<br/>d3d9_lock_flags_tables.generated.hpp<br/>dxmt9_state_tables.generated.hpp<br/>dxmt9_sm3_varying_tables.generated.hpp"]
  GEN --> CPP
  SEM_MTL <-->|"Tier 3: Hardware Axiom Grounding<br/>dxmt9-semantics-metal-gpu-oracle-spec"| GPU["Apple Silicon Metal GPU<br/>Actual Rasterizer, MSL & Direct AIR"]
```

### Why Three Non-Substitutable Layers Are Required

1. **Lean 4 Commutative Proof (`Dxmt9Semantics`)** eliminates tautological
   tests: changing `halfPixelFixup.y` from `-1/H` to `+1/H` breaks the theorem
   `half_pixel_fixup_lifts_d3d9_to_metal_center` directly at proof-check time,
   because `Sem_D3D9` and `Sem_Metal` are stated independently of the fixup
   formula.
2. **Executable Lean Oracle ↔ Production C++ Differential Spec** eliminates
   model-code drift: every constant, sign, enum mapping, and canonicalization
   rule proved in Lean is compared directly against the compiled C++ production
   functions.
3. **Metal GPU Hardware Grounding Oracle** eliminates specification-vs-hardware
   drift: real Apple Metal GPU renders confirm that `Sem_Metal` (top-down NDC Y
   polarity, `+0.5` pixel centers, `VPOS`, Direct AIR / MSL codegen, swizzle
   views, cull polarity, alpha-test discard) matches physical GPU behavior.

---

## Module Layout & Production Owners

| Priority | Req ID | Lean 4 Module (`specs/verification/lean/Dxmt9Semantics/`) | Production C++ Owners | Downstream GPU Grounding |
|---|---|---|---|---|
| **Priority 1** | `R-VERIF-18` | `CoordSemantics.lean` | `src/d3d9/core/core_format.cpp` (`halfPixelFixup`), `src/dxmt9/metal/dxmt9_direct_metal_constants.cpp` (`progVsFixupConstants`, `ffpVertexConstants`), `src/dxmt9/shader/dxmt9_ffp_shaders.cpp` (`POSITIONT`), `src/dxmt9/shader/dxmt9_shader_ssa_msl.cpp` / `dxmt9_shader_air_ops.cpp` (`VPOS`/`VFACE`), `src/dxmt9/metal_base/dxmt9_format_convert.cpp` (`toCullMode`, `toMetalDepthBiasConstant`) | Full-screen quad row `0` / `H-1` hit test, `POSITIONT` vs Prog VS parity, `VPOS` exact `(i, j)` readback |
| **Priority 2** | `R-VERIF-19` | `ShaderSemantics.lean` | `src/dxmt9/shader/dxmt9_shader_varying_linkage.hpp`, `src/dxmt9/shader/dxmt9_shader_air_emitter.cpp`, `src/dxmt9/shader/dxmt9_shader_air_ops.cpp`, `src/dxmt9/shader/dxmt9_shader_runtime_abi.cpp`, `src/dxmt9/shader/dxmt9_shader_runtime_msl.cpp`, `src/dxmt9/shader/dxmt9_shader_ssa_msl.cpp`, `src/dxmt9/shader/dxmt9_draw_state.hpp` (`makeFsVolatile`, `resolveFfpFogActive`), `src/dxmt9/shader/dxmt9_vs_const_banks.hpp` | `dxmt9-shader-air-runtime-abi-spec` (flat & banked relative `def` overlay parity, SM3.0 `COLOR1+COLOR2+TANGENT0` GPU parity), `dxmt9_mul(0, NaN/Inf)` & `cmp` GPU parity, alpha-test discard probes |
| **Priority 3** | `R-VERIF-20` | `StateFormatSemantics.lean` | `src/dxmt9/metal_base/dxmt9_format_convert.{hpp,cpp}` (`toPixelFormat`, `toSrgbPixelFormat`, `toShaderReadSwizzle`, `formatHasDepthAspect`, `formatHasStencilAspect`, `toFormatMetalPolicy`, `toCompareFunction`, `toBlendOperation`, `toBlendFactor`, `resolveLegacyBothBlendPair`, `toStencilOperation`, `toCullMode`, `toColorWriteMask`), `src/d3d9/wire/d3d9_lock_flags.hpp` (`normalizeD3d9LockFlags`, `classifyD3d9BufferLock`), `src/d3d9/pe/d3d9_pe_buffer_hazard.hpp`, `src/d3d9/provider/device_c_resources.cpp` (`lockFlagsToCore`), `src/d3d9/core/core_buffer.cpp` | `X8R8G8B8`/`X1R5G5B5` alpha-one, `L8`/`A8L8` swizzle, `D3DCULL_CW`/`CCW`, blend/compare readback, `dxmt9-discard-range-upload-spec` & `dxmt9-pe-buffer-lock-order-spec` (`0x3000` / `0x2010`) |
| **Audit & Oracle** | `R-VERIF-21` | `AxiomAudit.lean`, `OracleMain.lean`, `../Dxmt9Semantics.lean` | `scripts/check/verify_lean_semantics.sh`, `tests/native/metal/semantics_lean_differential_prop_spec.cpp`, `tests/native/metal/semantics_metal_oracle_gpu_spec.mm` | `dxmt9-verify-lean-semantics`, `dxmt9-semantics-lean-differential-spec`, `dxmt9-semantics-metal-gpu-oracle-spec` |
| **Reflection Codegen** | `R-VERIF-22` | `CodegenMain.lean` (`dxmt9-semantics-codegen`) | `scripts/codegen/gen_lean_semantics_tables.sh`, 10 `*.generated.hpp` reflection headers (Tier-1 POD LUT + Tier-2 ADT `std::optional` / `std::variant` / closed `enum class`) | `gen_lean_semantics_tables.sh --check` inside `dxmt9-verify-lean-semantics` + zero-overhead `constexpr` consumption in PE (`d3d9.dll`) and Unix (`winemetal_dxmt9.so`) |
| **Phase B.1: Vertex & Instancing** | `R-VERIF-23` | `VertexSemantics.lean` | `src/dxmt9/shader/dxmt9_vertex_descriptor.hpp`, `src/dxmt9/shader/dxmt9_shader_sources.cpp`, `src/dxmt9/shader/dxmt9_ffp_shaders.cpp`, `src/dxmt9/metal/dxmt9_direct_metal_draw.mm` | `VTX_FMT`/`STREAM_STEP` differential oracle, unaligned RawBufferPull MSL safety, `StageIn` vs `RawBufferPull` vs Direct AIR parity |
| **Phase B.2: Sampler State** | `R-VERIF-24` | `SamplerSemantics.lean` | `src/dxmt9/metal_base/dxmt9_format_convert.hpp`, `src/dxmt9/pipeline/dxmt9_pipeline_state_cache.mm`, `src/dxmt9/metal/dxmt9_direct_metal_backend_internal.hpp`, `src/dxmt9/metal/dxmt9_direct_metal_draw.mm` | `SAMPLER` differential oracle, `maxAnisotropy` `[1,16]` & `ANISOTROPIC` gating, L0 `depthCompare` transition guard |
| **Phase B.3: Resource Pool & Copy** | `R-VERIF-25` | `ResourceCopySemantics.lean` | `src/d3d9/wire/d3d9_resource_copy_tables.generated.hpp`, `src/d3d9/pe/d3d9_pe_device_com_resources.cpp`, `src/dxmt9/metal/dxmt9_direct_metal_ops.mm`, `src/dxmt9/metal_base/dxmt9_format_convert.cpp` | `COPY_POOL`/`UPD_TEX_MIP` differential oracle, `UpdateTexture` mip-chain sub-level copy soundness |
| **Phase B.4: D3DBC Modifiers & Opcodes** | `R-VERIF-26` | `D3dbcSemantics.lean` | `src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`, `src/dxmt9/shader/dxmt9_shader_ssa_lower.cpp` | `TEXKILL_MASK` differential oracle, `LIT` `sx > 0 && sy > 0` specular guard, `ps_1_x` `resultShift` reflection |
| **Phase B.5: FFP TSS & TexGen** | `R-VERIF-27` | `FfpSemantics.lean` | `src/dxmt9/shader/dxmt9_ffp_shaders.cpp`, `src/dxmt9/shader/dxmt9_ffp_ir_lower.cpp` | MSL vs Direct AIR parity across all 26 `D3DTOP_*` opcodes, `D3DTA_*` flag ordering, `TCI_*`/`TTFF_*` divisor bounds |
| **SSA Optimizer Soundness** | `R-VERIF-28` | `OptSemantics.lean` | `src/dxmt9/shader/dxmt9_opt_tables.generated.hpp`, `src/dxmt9/shader/dxmt9_shader_ssa_opt.cpp` | `OPT_SAMPLE_MASK`/`OPT_WM_SHADOW`/`OPT_POW_KIND` differential oracle, `dxmt9-shader-ssa-ir-spec`, `dxmt9-shader-ir-opt-prop-spec` |
| **StateBlock & Default State** | `R-VERIF-29` | `StateBlockSemantics.lean` | `src/d3d9/wire/d3d9_stateblock_tables.generated.hpp`, `src/d3d9/pe/d3d9_pe_state_views.hpp`, `src/d3d9/pe/d3d9_pe_default_state.hpp` | `SB_RS_SCOPE`/`SB_TSS_SCOPE`/`SB_SAMP_SCOPE`/`SB_CAT_SCOPE`/`SB_DEF_*` differential oracle, `dxmt9-pe-stateblock-category-spec` |
| **FVF & Primitive Topology** | `R-VERIF-30` | `FvfTopologySemantics.lean` | `src/d3d9/wire/d3d9_fvf_topology_tables.generated.hpp`, `src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`, `src/d3d9/pe/d3d9_pe_device_impl.hpp`, `src/d3d9/pe/d3d9_pe_process_vertices.cpp`, `src/d3d9/pe/d3d9_pe_device.cpp`, `src/dxmt9/metal/dxmt9_direct_metal_prefetch.mm` | `FVF_POS`/`FVF_STRIDE`/`PRIM_VCOUNT` differential oracle, `dxmt9-core-d3d9-process-vertices-spec` |
| **Direct AIR Cache & FP16 Masks** | `R-VERIF-31` | `AirCacheFp16Semantics.lean` | `src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`, `src/dxmt9/shader/dxmt9_shader_air_cache_axes.hpp`, `src/dxmt9/shader/dxmt9_shader_runtime_abi.cpp`, `src/dxmt9/pipeline/dxmt9_pipeline_cache.mm` | `AIR_HALF_MASK`/`AIR_DEPTH_MASK`/`AIR_PIXEL_FLAGS` differential oracle, non-interference under `useFunctionConstants` + `!fcFogEligible` |
| **FFP Lighting, Clip & Fog ADT** | `R-VERIF-32` | `FfpLightingSemantics.lean` | `src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`, `src/dxmt9/shader/dxmt9_ffp_shaders.cpp`, `src/dxmt9/shader/dxmt9_ffp_ir_lower.cpp`, `src/dxmt9/metal/dxmt9_direct_metal_constants.cpp`, `src/dxmt9/metal/dxmt9_direct_pso_memo.hpp` | `FFP_MAT_SRC`/`FFP_FOG_SEL` differential oracle, `dxmt9-core-ffp-state-key-spec` (`POSITIONT` bypass, dual clip mask, half-vector guard) |
| **Depth/Stencil & Two-Sided Stencil** | `R-VERIF-33` | `DepthStencilSemantics.lean` | `src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`, `src/dxmt9/pipeline/dxmt9_pipeline_key.cpp`, `src/dxmt9/metal/dxmt9_direct_metal_{draw.mm,encoder_core.cpp,prefetch.mm}`, `src/dxmt9/metal/dxmt9_direct_wire_predicates.hpp`, `src/dxmt9/metal/dxmt9_tbdr_subpass_fusion.hpp` | `DS_TWOSIDED`/`DS_STENCIL_WRITE`/`DS_STENCIL_PASS` differential oracle, `dxmt9-core-ffp-state-key-spec` (`TWOSIDEDSTENCILMODE` `CULLMODE=NONE` gate) |
| **Format Layout, Pitch & Sub-Rects** | `R-VERIF-34` | `FormatLayoutSemantics.lean` | `src/d3d9/wire/d3d9_format_layout_tables.generated.hpp`, `src/d3d9/pe/d3d9_pe_device_child_surface_internal.hpp`, `src/d3d9/provider/device_c_resources_texture.cpp`, `src/d3d9/core/core_{texture,surface}.cpp` | `FMT_UMA_LAYOUT`/`FMT_SUBRECT_OFF` differential oracle, compressed volume slice pitch & sub-rect bounds |
| **Format Caps & MSAA Soundness** | `R-VERIF-35` | `FormatCapsSemantics.lean` | `src/d3d9/wire/d3d9_format_layout_tables.generated.hpp`, `src/d3d9/core/core_format.cpp`, `src/d3d9/pe/d3d9_pe_factory.cpp` | `FMT_DEPTH_TEX`/`FMT_AUTOGEN_Q` differential oracle, `dxmt9-core-format-caps-spec` (`NullRt` AutoGen/Blend rejection) |
| **Shader Control Flow & `FCMP_UNE`** | `R-VERIF-36` | `ShaderControlFlowSemantics.lean` | `src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`, `src/dxmt9/shader/dxmt9_shader_ssa_lower.cpp`, `src/dxmt9/shader/dxmt9_shader_air_{internal.hpp,ops.cpp}` | `SH_LOOP_CLAMP`/`SH_CMP_FCMP` differential oracle, `LOOP`/`REP` `[0, 255]` clamp & `FCMP_UNE (14)` NaN parity |
| **FFP Skinning & Point Sprites** | `R-VERIF-37` | `FfpSkinningPointSemantics.lean` | `src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`, `include/dxmt9/core_constants.hpp`, `src/dxmt9/shader/dxmt9_ffp_{shaders.cpp,ir_lower.cpp}`, `src/dxmt9/metal/dxmt9_direct_metal_{constants.cpp,draw.mm}` | `SKIN_PLAN`/`SKIN_UPLOAD`/`PT_SPRITE`/`PT_SCALE` differential oracle, `D3DVBF_0WEIGHTS` rigid skinning, 4-bone palette upload, `POSITIONT` point-scale bypass, `RESZ` token |
| **StretchRect, Clear & Scissor Rects** | `R-VERIF-38` | `RectBlitClearSemantics.lean` | `src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`, `src/dxmt9/metal/dxmt9_direct_metal_{draw.mm,pass.mm,ops.mm}` | `SCISSOR_CLAMP`/`CLEAR_CLIP`/`STRETCH_PATH` differential oracle, Metal scissor clamp, D3D9 `Clear` viewport/rect clipping, `StretchRect` fast-path vs render-pass |
| **PresentParameters & `ResetEx`** | `R-VERIF-39` | `PresentParamsSemantics.lean` | `src/d3d9/wire/d3d9_present_params_tables.generated.hpp`, `src/d3d9/core/core_present.cpp`, `src/d3d9/pe/d3d9_pe_{factory.cpp,device_impl.hpp,device_com_cold_helpers.inc.hpp}` | `PP_VALID`/`RESETEX_MODE` differential oracle, unified PE/Core MSAA+SwapEffect/interval/`ResetEx` validation |
| **Transform Matrix & `MultiplyTransform`** | `R-VERIF-40` | `TransformMatrixSemantics.lean` | `src/d3d9/wire/d3d9_present_params_tables.generated.hpp`, `src/d3d9/pe/d3d9_pe_device.cpp` | `MAT_MULT_XFORM` differential oracle, `dxmt9-core-d3d9-multiply-transform-spec` (D3D9 left-multiply `pM * cur` fix) |
| **Shader ALU & `MOVA` Rounding Parity** | `R-VERIF-41` | `ShaderAluParitySemantics.lean` | `src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`, `src/dxmt9/shader/dxmt9_shader_{ssa_lower,ssa_msl,runtime_msl,air_ops}.cpp` | `ALU_ADDR_ROUND`/`ALU_POW_GUARD` differential oracle, `dxmt9-shader-ssa-ir-spec` (`vs_1_1 mov a0` `Floor` vs `vs_2_0 mova` `Round`, `RCP` `FLT_MAX`, `POW(x,0)=1`, `SGN(NaN)=0`) |
| **Resource Creation Pool/Usage/SharedHandle** | `R-VERIF-42` | `ResourceCreateSemantics.lean` | `src/d3d9/wire/d3d9_resource_copy_tables.generated.hpp`, `src/d3d9/pe/d3d9_pe_device_com_{cold_helpers.inc.hpp,resources.cpp}` | `RES_MIP_CNT`/`RES_AUTOGEN`/`RES_POOL_USAGE`/`RES_SHARED` differential oracle, D3D9Ex `MANAGED` rejection on VB/IB, `AUTOGEN+SCRATCH` rejection |
| **MRT Blend, `MULTISAMPLEMASK` & PSO Key** | `R-VERIF-43` | `BlendMrtPsoSemantics.lean` | `src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`, `src/dxmt9/pipeline/dxmt9_pipeline_key.cpp`, `include/dxmt9/core_constants.hpp` | `BLEND_KEY`/`MS_MASK_A2C` differential oracle, 4-bit `colorWriteMask` PSO canonicalization, `SEPARATEALPHABLEND` + `BOTH*` |
| **Indexed Draw Bounds & Stream Freq** | `R-VERIF-44` | `DrawIndexedBoundsSemantics.lean` | `src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`, `src/dxmt9/metal/dxmt9_direct_{wire_predicates.hpp,metal_draw.mm}` | `DRAW_BOUNDS` differential oracle, `tryRepeatIndexed` current `baseVertex >= 0`, non-indexed `instances = 1` isolation |

---

## Exact Arithmetic Design (Pure `Init`/`Std`, Zero `Mathlib`)

To remain 100% `Init`/`Std`-only (`R-VERIF-21.1`) without introducing floating-point
axioms or `Mathlib` dependencies, `CoordSemantics.lean` and `ShaderSemantics.lean`
use a minimal exact rational type `Rat2` (`num : Int`, `den : Nat`, `den > 0`,
with cross-multiplication equivalence `a.num * b.den = b.num * a.den`) and an
explicit extended IEEE value ADT (`ExtVal := zero | finite (v : Rat2) (nonzero) | inf (neg : Bool) | nan`):

- Exact rational proofs cleanly prove algebraic identities such as:
  $$\mathrm{vx} + \frac{(1 - (y_{\mathrm{ndc}} - 1/H)) \cdot H}{2} = \left(\mathrm{vx} + \frac{(1 - y_{\mathrm{ndc}}) \cdot H}{2}\right) + \frac{1}{2}$$
  for ALL `W > 0`, `H > 0`, and rational `y_ndc` — not just finite sample points.
- `ExtVal` cleanly separates D3D9 `0 * NaN = 0` / `0 * Inf = 0` guarded
  multiplication from IEEE `0 * NaN = NaN` without relying on opaque hardware
  `Float` primitives.

---

## Proof Scope vs. Non-Goals

| Domain | Proven in Lean 4 + Differential Spec | Grounded by GPU Oracle / Outside Lean 4 |
|---|---|---|
| Coordinates & Rasterizer (`R-VERIF-18`) | Exact rational `halfPixelFixup` sign & magnitude, `POSITIONT` equivalence, `VPOS` exact inversion, cull/winding polarity, scissor containment, clip-Z & depth-bias sign/scale | IEEE-754 float32 rounding, subpixel tie-breaking rules, MSAA sample positions, Apple GPU hardware rasterizer |
| Shader Lowering (`R-VERIF-19`) | Path-independent `def` constant overlay across `(Static\|Relative) × (Flat\|Banked)`, unbounded `a0.x` & scratch clamping, `dxmt9_mul`/`cmp`/`slt`/`sge`/`sat` laws, `FsVolatile` alpha-test & FFP fog canonicalization, and complete `Fin 14 × Fin 16` SM3.0 VS->PS varying linkage soundness/injectivity/Metal slot budget | Full D3DBC parser/SSA IR/LLVM bitcode serialization, Apple Metal compiler optimization, AGX ISA (`dxmt9-shader-agx-audit`) |
| State & Format Translation (`R-VERIF-20`) | Channel-by-channel RGBA reconstruction for all D3D9 formats + swizzles, depth/stencil aspect preservation, compare/blend/stencil/cull/write-mask semantic preservation, sRGB & view-usage policy, exhaustive raw `D3DLOCK_*` (`Fin 16`) bitmask precedence & PE/Unix/Core agreement | Metal driver texture-view compression/decompression, BCn hardware block decoding, blend-unit float rounding |

---

## Lean-First Reflection Codegen Contract (`R-VERIF-22`)

For finite total D3D9→Metal semantic decision tables, hand-maintaining a second
copy in C++ creates unnecessary divergence risk even when a differential test
exists. Instead, `dxmt9-semantics-codegen` evaluates the **proved** Lean 4
functions directly and emits checked-in `*.generated.hpp` headers:

| Generated Header | Owning Domain | Proved Lean 4 Functions Reflected | Consumer(s) |
|---|---|---|---|
| `src/d3d9/wire/d3d9_lock_flags_tables.generated.hpp` | Shared PE/Unix wire (`<array>`, `<cstdint>` only) | `normalizeD3d9LockFlags`, `classifyD3d9BufferLock`, `d3d9BufferLockRequiresHazardFlush`, `lockFlagsToCore` over `Fin 16` | `src/d3d9/wire/d3d9_lock_flags.hpp` (PE COM, PE hazard policy, Unix provider, Core buffers) |
| `src/d3d9/wire/d3d9_resource_copy_tables.generated.hpp` | Shared PE/Unix wire (`<algorithm>`, `<array>`, `<cstdint>` only) | `copyOpPoolsValid` (`4 × 4 × 4` pool-pair matrix), `resolveUpdateTextureMipPlan` | `src/d3d9/pe/d3d9_pe_device_com_resources.cpp` |
| `src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp` | `metal_base` leaf (`core_constants.hpp`, `dxmt9_metal_types.hpp`) | `toMetalCullMode`, `toMetalCompare`, `toMetalBlendOp`, `toMetalBlendFactor` (`15 × 2`), `resolveLegacyBothBlendPair`, `toMetalStencilOp`, `toMetalColorWriteMask` (`Fin 16`), `toSrgbPixelFormat`, `toShaderReadSwizzle`, `formatNeedsSwizzle`, `formatHasDepthAspect`, `formatHasStencilAspect`, sampler address/filter/border/anisotropy tables, UMA `toMetalStorageMode`, `resolveUpdateTextureMipPlan` | `src/dxmt9/metal_base/dxmt9_format_convert.{hpp,cpp}`, `src/dxmt9/pipeline/dxmt9_pipeline_state_cache.mm`, `src/dxmt9/metal/dxmt9_direct_metal_{backend_internal.hpp,ops.mm}` |
| `src/dxmt9/shader/dxmt9_sm3_varying_tables.generated.hpp` | Pure C++ shader (`<array>`, `<cstdint>` only) | `classifySm3Varying` (`Fin 14 × Fin 16`), `texcoordLocn` (`Fin 16`), `extraVaryingLocn` (`Fin 10`), `resolveFragmentAlphaTestMode` (`Fin 2 × Fin 10`), `encodeFogConfig` | `src/dxmt9/shader/dxmt9_shader_varying_linkage.hpp`, `src/dxmt9/shader/dxmt9_shader_sources.hpp`, `src/dxmt9/shader/dxmt9_draw_state.cpp` |
| `src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp` | Pure C++ shader (`<array>`, `<cstdint>`, `<optional>`, `<variant>` only) | `toMetalVertexMapping` (`D3DDECLTYPE 0..16`), `streamIsPerVertexStep`, `ps1ResultShiftScale` (`Fin 16`), `effectiveTexkillMask` (`SM1/SM2+ × Fin 16`), `lookupFvfPosition`/`lookupFvfTexcoordFormat`, `normalizeHalfSampleSafeMask`, `normalizeSampledDepthMask`, `encodePixelAirFlagBits`, `resolveMaterialSource`, `ffpLightingActive`, `ffpClipPlanesEnabled`, `resolveFfpFogSelection` (`FfpFogSelection`) | `src/dxmt9/shader/dxmt9_vertex_descriptor.hpp`, `src/dxmt9/shader/dxmt9_ffp_shaders.cpp`, `src/dxmt9/shader/dxmt9_ffp_ir_lower.cpp`, `src/dxmt9/shader/dxmt9_shader_ssa_lower.cpp`, `src/dxmt9/shader/dxmt9_shader_air_cache_axes.hpp`, `src/dxmt9/shader/dxmt9_shader_runtime_abi.cpp`, `src/dxmt9/pipeline/dxmt9_pipeline_cache.mm`, `src/dxmt9/metal/dxmt9_direct_metal_{draw.mm,constants.cpp,prefetch.mm}`, `src/dxmt9/metal/dxmt9_direct_pso_memo.hpp` |
| `src/dxmt9/shader/dxmt9_opt_tables.generated.hpp` | Pure C++ shader IR (`<array>`, `<cstdint>` only) | `sampleTexDemandedCoordMask` (`2×2×2`), `classifyWriteMaskShadow` (`16×16`), `powStrengthReduceKind` (`0..16`) | `src/dxmt9/shader/dxmt9_shader_ssa_opt.cpp` |
| `src/d3d9/wire/d3d9_stateblock_tables.generated.hpp` | Shared PE/Unix wire (`<array>`, `<cstdint>` only) | `StateBlockScope` (`Fin 256` RS, `Fin 64` TSS, `Fin 16` sampler, `Fin 22` category), `defaultRenderStateValue` (`Fin 256`), `defaultTextureStageStateValue`, `defaultSamplerStateValue` | `src/d3d9/pe/d3d9_pe_state_views.hpp`, `src/d3d9/pe/d3d9_pe_default_state.hpp` |
| `src/d3d9/wire/d3d9_fvf_topology_tables.generated.hpp` | Shared PE/Unix wire (`<array>`, `<cstdint>`, `<optional>` only) | `lookupFvfPosition` (`0x400E` mask → `std::optional<FvfPositionInfo>`), `kFvfTexcoordFormatTable`, `checkedPrimitiveVertexCount` (`std::optional<uint32_t>`) | `src/d3d9/pe/d3d9_pe_device_impl.hpp`, `src/d3d9/pe/d3d9_pe_process_vertices.cpp`, `src/d3d9/pe/d3d9_pe_device.cpp` (and mirrored in `dxmt9_shader_semantics_tables.generated.hpp` for `dxmt9_direct_metal_prefetch.mm`) |
| `src/d3d9/wire/d3d9_format_layout_tables.generated.hpp` | Shared PE/Unix wire (`<algorithm>`, `<cstdint>`, `<optional>` only) | `lookupD3d9FormatLayout`, `mipDimension`, `formatRowPitch64`, `formatRowCount64`, `computeLockSubrectOffset`, `computeDirectUmaUploadLayout`, `isDepthAsTextureAllowed`, `isAutogenQueryAllowed` | `src/d3d9/pe/d3d9_pe_device_child_surface_internal.hpp`, `src/d3d9/pe/d3d9_pe_factory.cpp`, `src/d3d9/core/core_{texture,surface}.cpp` |
| `src/d3d9/wire/d3d9_present_params_tables.generated.hpp` | Shared PE/Unix wire (`<cstdint>` only) | `isValidPresentationInterval`, `validatePresentParams`, `validateResetExDisplayMode`, `normalizeBackBufferCount`, `multiplyTransformRowMajor` | `src/d3d9/core/core_present.cpp`, `src/d3d9/pe/d3d9_pe_factory.cpp`, `src/d3d9/pe/d3d9_pe_device_impl.hpp`, `src/d3d9/pe/d3d9_pe_device_com_cold_helpers.inc.hpp`, `src/d3d9/pe/d3d9_pe_device.cpp` |

### Why Checked-In `*.generated.hpp` + Drift Gate (Rather Than Build-Time Lean Invocation)

1. Cross-compilation targets (`build-win32-x86-builtin`, `build-win32-x64-builtin`,
   `build-x86_64-builtin`, `build-arm64-builtin`) and contributor machines
   without `lake` installed compile directly with zero toolchain friction.
2. `scripts/check/verify_lean_semantics.sh` builds `dxmt9-semantics-codegen`
   and runs `scripts/codegen/gen_lean_semantics_tables.sh --check`, turning any
   hand-edit or stale header into a hard verification failure.
3. Every emitted table is `inline constexpr` / `constexpr noexcept`, guaranteeing
   zero runtime overhead and zero Lean runtime dependency in all shipped binaries.

---

## Verification Entry Points

- `scripts/codegen/gen_lean_semantics_tables.sh` (`--check` to verify zero drift):
  regenerates or drift-checks all Lean-first `*.generated.hpp` C++23 reflection
  headers directly from `dxmt9-semantics-codegen`.
- `scripts/check/verify_lean_semantics.sh` (`dxmt9-verify-lean-semantics`):
  static `sorry`/`admit`/`axiom` scan, `lake build Dxmt9Semantics dxmt9-semantics-lean-oracle dxmt9-semantics-codegen`
  with `-DwarningAsError=true`, core-only `#print axioms` audit, oracle smoke
  test, and `gen_lean_semantics_tables.sh --check` drift verification (exits
  `77` when `lake` is absent).
- `dxmt9-semantics-lean-differential-spec`: drives `dxmt9-semantics-lean-oracle`
  side-by-side with production C++ translation functions across all Priority 1–3
  domains.
- `dxmt9-semantics-metal-gpu-oracle-spec`: executes Metal GPU hardware grounding
  checks on Apple Silicon (`metal+gpu` suite).
