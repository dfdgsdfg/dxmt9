---
type: "Spec Requirements"
title: "API Semantic Translation Verification Requirements (D3D9 -> Transform -> Metal)"
description: "Source-API to Transform to Target-API commutative-diagram proofs in Lean 4, Lean-first C++ constexpr reflection codegen, C++ differential oracle binding, and Metal GPU hardware grounding for coordinate/rasterization semantics (Priority 1), shader constant/ALU/varying lowering semantics (Priority 2), state/format/swizzle/lock-flag translation semantics (Priority 3), and verified table reflection (R-VERIF-22)."
tags: [specs, verification, semantic-proofs, lean4, metal, d3d9, codegen, requirements]
---

# API Semantic Translation Verification Requirements (D3D9 -> Transform -> Metal)

This specification extends the formal verification contract beyond stateful
protocols ([Ring Proofs](../ring-proofs/requirements.md), `R-VERIF-10.*`) and
state/pass/policy decision tables ([Formal Proofs](../formal-proofs/requirements.md),
`R-VERIF-11.*`–`17.*`) to **end-to-end semantic translation soundness**:

$$\mathrm{Sem}_{\mathrm{Metal}}\bigl(\mathrm{Translate}(x)\bigr) \;=\; \mathrm{Lift}\bigl(\mathrm{Sem}_{\mathrm{D3D9}}(x)\bigr)$$

Unlike unit tests that restate an implementation formula (which can pass even
when a coordinate sign or lowering branch is inverted), every requirement in
`R-VERIF-18`–`20` MUST be proven against **independent source-API (`Sem_D3D9`)
and target-API (`Sem_Metal`) semantic models** in pure Lean 4, differentially
bound to the production C++ functions, and grounded on real Apple Metal GPU
hardware (`R-VERIF-21`).

Traceability: `R-CORE-1.*`, `R-CORE-SHADER-8.*`–`13.*`, `R-FORMAT-*`,
`R-BACK-5.*`, `R-BACK-45.*`, `R-VERIF-1.5`–`1.8`, `R-VERIF-10.*`–`17.*`.

---

## 18. Priority 1: Coordinate, Rasterization & Screen-Space Semantic Soundness (`CoordSemantics`)

Traceability: `src/d3d9/core/core_format.cpp`,
`src/dxmt9/metal/dxmt9_direct_metal_constants.cpp`,
`src/dxmt9/shader/dxmt9_ffp_shaders.cpp`,
`src/dxmt9/shader/dxmt9_ffp_ir_lower.cpp`,
`src/dxmt9/shader/dxmt9_shader_ssa_msl.cpp`,
`src/dxmt9/shader/dxmt9_shader_air_ops.cpp`,
`src/dxmt9/metal_base/dxmt9_format_convert.cpp`.

**R-VERIF-18.1 (Independent D3D9 and Metal coordinate axioms)** The Lean 4
coordinate model MUST define `Sem_D3D9` and `Sem_Metal` independently over exact
rational/scaled-integer arithmetic (zero floating-point axioms):
1. **D3D9 screen mapping (`Sem_D3D9`)**: viewport `(vx, vy, W, H)` with `W > 0`,
   `H > 0` maps NDC `(x_ndc, y_ndc)` to top-down screen coordinates
   `x_d3d = vx + (1 + x_ndc) * W / 2`, `y_d3d = vy + (1 - y_ndc) * H / 2`, where
   D3D9 pixel `(i, j)` has its sampling center at integral coordinates `(i, j)`
   (requiring a `+0.5` pixel center lift in both `+x` and `+y` screen directions
   to align with Metal's half-pixel centers `(i + 0.5, j + 0.5)`).
2. **Metal screen mapping (`Sem_Metal`)**: viewport `(vx, vy, W, H)` maps Metal
   NDC `(x_m, y_m)` to framebuffer coordinates
   `x_fb = vx + (1 + x_m) * W / 2`, `y_fb = vy + (1 - y_m) * H / 2`, where Metal
   pixel `(i, j)` has its sampling center at `(i + 0.5, j + 0.5)`.

**R-VERIF-18.2 (Half-pixel fixup sign and cross-path equivalence)** For all
positive viewports `(vx, vy, W, H)` and clip positions `(x, y, z, w)` with
`w != 0`:
1. Applying `halfPixelFixup(W, H) = (+1/W, -1/H)` in clip space
   (`x' = x + fixup.x * w`, `y' = y + fixup.y * w`) MUST satisfy the exact
   commutative diagram `Sem_Metal(applyHalfPixelFixup(p)) = Sem_D3D9(p) + (0.5, 0.5)`
   (`half_pixel_fixup_lifts_d3d9_to_metal_center`).
2. Under this transform, a D3D9 vertex targeting pixel `(i, j)` MUST land at
   exact Metal pixel center `(i + 0.5, j + 0.5)`, and the D3D9 full-screen quad
   covering pixel centers `[0, W-1] × [0, H-1]` MUST map to Metal pixel centers
   `[0.5, W-0.5] × [0.5, H-0.5]` with zero top-row or bottom-row drift
   (`fullscreen_quad_covers_exact_viewport_rows`).
3. The `POSITIONT` screen-to-clip conversion (`screenPos + 0.5 -> Metal NDC`)
   MUST produce the identical Metal framebuffer position as programmable VS and
   FFP `halfPixelFixup` (`positiont_matches_half_pixel_fixup`).

**R-VERIF-18.3 (`VPOS`, `VFACE`, cull/winding, and viewport/scissor soundness)**
1. Fragment `VPOS` adjustment (`vpos = metalFragPos.xy - (0.5, 0.5)`) MUST be
   the exact left and right inverse of the `+0.5` pixel-center lift, recovering
   exact D3D9 integral pixel coordinates `(i, j)` (`vpos_recovers_d3d9_pixel_coord`).
2. Under `MTLWindingClockwise`, `toCullMode` (`None -> None`, `CW -> Front`,
   `CCW -> Back`) MUST preserve D3D9 triangle front/back culling polarity, and
   `VFACE` (`frontFacing ? +1 : -1`) MUST preserve front-face sign parity
   (`cull_and_vface_preserve_d3d9_orientation`).
3. Viewport-clamped scissor intersection MUST always produce a rectangle
   contained within both the attachment bounds `[0, W] × [0, H]` and the
   requested scissor rect (`scissor_clip_contained`).

**R-VERIF-18.4 (Clip-space Z `[0, 1]` and logical depth-bias scaling)**
1. Direct3D 9 clip-space depth `z / w ∈ [0, 1]` MUST map identically to Metal
   clip-space depth `[0, 1]` under `halfPixelFixup` and `POSITIONT`
   (`clip_z_preserved`).
2. `toMetalDepthBiasConstant` MUST scale normalized D3D9 depth bias into Metal
   depth-format ULP units matching the logical D3D9 depth precision (`D16`,
   `D24`/`DF24`, `D32F`) without losing sign or zero-preservation
   (`depth_bias_preserves_sign_and_zero`).

---

## 19. Priority 2: Shader Constant, Address-Clamp & ALU Lowering Soundness (`ShaderSemantics`)

Traceability: `src/dxmt9/shader/dxmt9_shader_air_emitter.cpp`,
`src/dxmt9/shader/dxmt9_shader_air_ops.cpp`,
`src/dxmt9/shader/dxmt9_shader_ssa_msl.cpp`,
`src/dxmt9/shader/dxmt9_shader_runtime_msl.cpp`,
`src/dxmt9/shader/dxmt9_draw_state.hpp`,
`src/dxmt9/shader/dxmt9_vs_const_banks.hpp`.

**R-VERIF-19.1 (`def` constant overlay path-independence across MSL & Direct AIR)**
Define the independent D3D9 float-constant reference semantics
`evalD3d9FloatConst(host, defs, base, relAddr, maxIdx)` where shader `def cK = v`
overrides host `Set*ShaderConstantF` values at the clamped effective index
`idx = clamp(base + relAddr, 0, maxIdx)`:
1. All four lowering paths — `(Static | Relative) × (FlatBuffer | DirectBanked)` —
   MUST evaluate identically to `evalD3d9FloatConst` for arbitrary host tables,
   arbitrary `def` override maps, arbitrary base indices, and unbounded signed
   `a0.x` offsets (`flat_relative_def_overlay_sound`,
   `banked_relative_def_overlay_sound`, `static_def_overlay_sound`,
   `dual_backend_const_load_equiv`).
2. Any lowering path that omits `def` overlay on relative flat-buffer loads MUST
   fail the Lean theorem at proof check time.

**R-VERIF-19.2 (Relative address and scratch index clamping bounds)**
For arbitrary unbounded signed `a0 : Int`, `base : Nat`, and `maxIdx : Nat`:
1. `clampConstIdx(base, a0, maxIdx)` MUST satisfy `0 <= idx <= maxIdx` for both
   VS (`maxIdx = 255`) and PS (`maxIdx = 223`), and MUST equal `base + a0`
   whenever `0 <= base + a0 <= maxIdx` (`const_idx_clamp_bounds_and_exact`).
2. Scratch register indexing `clampScratchIdx(idx, count)` for `count > 0` MUST
   satisfy `0 <= idx' < count` (`scratch_idx_in_bounds`).

**R-VERIF-19.3 (D3D9 shader ALU semantic laws)**
Over an extended real/IEEE domain (`Zero | NonZeroFinite | Inf | NaN`) and exact
rational values:
1. D3D9 guarded multiplication (`dxmt9_mul(a, b)`) MUST satisfy
   `dxmt9_mul(0, x) = 0` and `dxmt9_mul(x, 0) = 0` for all `x` including `Inf`
   and `NaN` (`d3d9_mul_zero_absorbs_nan_inf`), while agreeing with ordinary
   multiplication on all finite operands (`d3d9_mul_finite_exact`).
2. D3D9 `cmp(s0, s1, s2)` MUST select `s1` iff `s0 >= 0` (including exact zero)
   and `s2` iff `s0 < 0` (`d3d9_cmp_threshold_sound`); `slt`/`sge` MUST satisfy
   complementarity on ordered inputs (`d3d9_slt_sge_complement`).
3. Saturation `sat(x) = clamp(x, 0, 1)` MUST satisfy `0 <= sat(x) <= 1` and
   idempotence `sat(sat(x)) = sat(x)` (`d3d9_sat_bounds_and_idempotent`).

**R-VERIF-19.4 (Alpha-test `FsVolatile` canonicalization & FFP fog gating)**
1. `makeFsVolatile(alphaTestEnable, alphaTestFunc, alphaTestRefRaw, ...)` MUST
   preserve the exact D3D9 fragment pass/discard predicate across all
   `D3DCMPFUNC` values (`1..8`), enable flags, and `alphaRef ∈ [0, 255]` — in
   particular mapping `Always` or disabled alpha test to `alphaTest = 0`
   (never discards) and preserving `Never`/`Lt`/`Eq`/`Le`/`Gt`/`Ne`/`Ge`
   outcomes identically (`fs_volatile_alpha_test_preserves_d3d9`).
2. FFP fog resolution MUST select table fog over vertex fog when enabled, force
   fog off for `ps_3_0+` programmable shaders regardless of `D3DRS_FOGENABLE`,
   and keep fog blend factor clamped to `[0, 1]` (`ffp_fog_resolution_sound`).

**R-VERIF-19.5 (SM3.0 VS->PS varying semantic linkage soundness)**
Model D3D9 SM3.0 inter-stage `(D3DDECLUSAGE, usageIndex)` linkage over the
complete finite domain `Fin 14 × Fin 16` (224 semantics) against dxmt9's
single-source-of-truth router (`src/dxmt9/shader/dxmt9_shader_varying_linkage.hpp`):
1. Every valid SM3.0 interpolator (excluding system outputs `POSITION0`,
   `POSITIONT0`, `PSIZE0`) recorded by PS liveness MUST resolve to a live Metal
   `user(locn)` slot and NEVER fall back to `FallbackZero` or
   `FallbackTexDefault` (`sm3_varying_roundtrip_sound`).
2. Global injectivity: for any `VSOutLayout`, two live SM3.0 semantics resolving
   to the same Metal `user(locn)` MUST be identical (`u1 = u2 ∧ i1 = i2`)
   (`sm3_varying_pair_disjoint_locations`), preventing `COLOR2 -> SecondaryColor`
   and `TANGENT0 -> Texcoord0` collisions.
3. Hardware slot budget: every live `user(locn)` MUST satisfy `locn < 30` and
   stay strictly disjoint from system outputs `PointSize0` (`11`) and
   `ClipDistance` (`31`) (`sm3_varying_location_in_metal_budget`), preventing
   `TEXCOORD8 (12) == ClipDistance (12)` collisions and respecting Apple
   Silicon's 31-attribute limit.
4. Untrimmed preservation: `mergeUntrimmedVsOutLayout` (`DXMT9_TRIM_UNUSED_VARYINGS=0`)
   MUST preserve every live SM3.0 varying slot identically, including
   `TEXCOORD8..15` and `extraVaryings` (`sm3_untrimmed_preserves_all_live_varyings`).
5. Declaration-order independence on the UE3 `FVertexFactoryInterpolants` layout
   (`COLOR0, COLOR1, COLOR2, TANGENT0, NORMAL0`) and refutation of the legacy
   `COLOR2` zero-drop/collision bug (`sm3_ue3_color2_and_tangent_order_independent`,
   `sm3_legacy_color2_bug_refuted`).

---

## 20. Priority 3: State, Format, Swizzle & Color-Channel Soundness (`StateFormatSemantics`)

Traceability: `src/dxmt9/metal_base/dxmt9_format_convert.hpp`,
`src/dxmt9/metal_base/dxmt9_format_convert.cpp`,
`src/dxmt9/metal/dxmt9_direct_metal_constants.cpp`.

**R-VERIF-20.1 (Pixel-format channel reconstruction and `X8`/luminance swizzles)**
Model D3D9 surface/texture logical RGBA semantics (`Sem_D3D9_Format`) and Metal
pixel-format + `TextureSwizzleChannels` composition (`Sem_Metal_Format`):
1. For every supported D3D9 format (`A8R8G8B8`, `X8R8G8B8`, `A8B8G8R8`,
   `X8B8G8R8`, `R5G6B5`, `A1R5G5B5`, `A4R4G4B4`, `L8`, `A8`, `A8L8`, `R16F`,
   `G16R16F`, `A16B16G16R16F`, `R32F`, `G32R32F`, `A32B32G32R32F`, `DXT1..5`,
   `D16`, `D24S8`, `D24X8`, `DF16`, `DF24`, `INTZ`), the composed
   `(toPixelFormat, toShaderReadSwizzle)` mapping MUST reconstruct exact D3D9
   shader-read RGBA channel semantics (`format_swizzle_preserves_d3d9_rgba`):
   - `X8*` formats MUST force alpha to `One`;
   - `L8` MUST broadcast `(R, R, R, One)`;
   - `A8L8` MUST map `(R, R, R, G)`;
   - `A8` MUST map `(Zero, Zero, Zero, A)`;
   - BGRA/RGBA memory-order formats MUST read logical `(R, G, B, A)` without
     R/B channel inversion.
2. `formatHasDepthAspect` and `formatHasStencilAspect` MUST agree exactly with
   the logical D3D9 depth/stencil aspect table (`format_aspects_sound`).

**R-VERIF-20.2 (Blend, compare, stencil, cull, and color-write-mask soundness)**
Define independent D3D9 equation semantics and Metal pipeline state semantics:
1. `toCompareFunction` (`D3DCMP_NEVER..ALWAYS`), `toBlendOperation`
   (`D3DBLENDOP_ADD..MAX`), `toStencilOperation` (`D3DSTENCILOP_KEEP..DECR`),
   `toCullMode` (`D3DCULL_NONE..CCW`), and `toColorWriteMask` (`RGBA = 1|2|4|8`)
   MUST be semantic-preserving mappings across every valid D3D9 enum value
   (`compare_blend_stencil_cull_mask_sound`).
2. `toBlendFactor(value, alphaLane)` MUST preserve exact D3D9 RGB and alpha
   blend equations, including alpha-lane restrictions where D3D9 maps color
   factors to alpha equivalents or preserves `SrcAlpha`/`InvSrcAlpha`/
   `DestAlpha`/`InvDestAlpha`/`BlendFactor`/`InvBlendFactor`
   (`blend_factor_lane_sound`).

**R-VERIF-20.3 (sRGB view and format-policy view-usage soundness)**
1. `toSrgbPixelFormat` MUST return a valid sRGB Metal format iff the base format
   supports linear↔sRGB transfer in Metal, and `Invalid` otherwise
   (`srgb_format_mapping_sound`).
2. `toFormatMetalPolicy` MUST include `TextureUsage::PixelFormatView` whenever
   a shader-read swizzle view or sRGB view is required and not explicitly
   suppressed by policy flags (`format_policy_view_usage_sound`).

**R-VERIF-20.4 (D3D9 lock-flag bitmask precedence and PE/Unix/Core agreement)**
Model D3D9 buffer lock decoding starting directly from raw 32-bit `D3DLOCK_*`
bitmasks across all `Fin 16` combinations of
`{D3DLOCK_READONLY, D3DLOCK_NOOVERWRITE, D3DLOCK_DISCARD, D3DLOCK_DONOTWAIT}`
(never from pre-decoded booleans), anchored to independent D3D9/Wine/DXVK
driver precedence (`READONLY > NOOVERWRITE > DISCARD > SyncWrite`):
1. `normalizeD3d9LockFlags` (shared in `src/d3d9/wire/d3d9_lock_flags.hpp`
   across PE, provider, and core) MUST be idempotent
   (`lock_flags_normalize_idempotent`) and MUST render `D3DLOCK_DISCARD`
   mutually exclusive with both `D3DLOCK_NOOVERWRITE` and `D3DLOCK_READONLY`
   (`lock_flags_discard_mutually_exclusive`).
2. Whenever `D3DLOCK_NOOVERWRITE` is set without `D3DLOCK_READONLY` (including
   combined `D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE = 0x3000`), PE
   classification MUST select `NoOverwrite`, PE hazard-flush MUST return
   `false`, Unix `lockFlagsToCore` MUST clear `UsageDiscard`, and Core
   `Buffer::lock` MUST NOT reset the lock offset to 0 or rotate the rename ring
   (`lock_flags_nooverwrite_dominates_discard`).
3. Whenever `D3DLOCK_READONLY` is set, effective `Discard`, PE hazard-flush,
   `UsageDiscard`, and offset-0 reset MUST all be `false`
   (`lock_flags_readonly_never_discards`).
4. PE classification, PE hazard-flush, Unix core-flag translation, and Core
   offset-reset / rename-ring triggers MUST agree identically with
   `Sem_D3D9` across all 16 bitmask combinations and both dynamic/static
   buffer usages (`lock_flags_pe_unix_core_agree`), accompanied by a named
   negative-control theorem (`unnormalized_discard_nooverwrite_clobbers_offset`).

---

## 21. Three-Layer Semantic Binding, Hygiene & Hardware Grounding

**R-VERIF-21.1 (Pure Lean 4 commutative-diagram package)**
All Priority 1–3 semantic translation theorems (`R-VERIF-18`–`20`) MUST reside
under `specs/verification/lean/Dxmt9Semantics/` and obey `R-VERIF-10.2` /
`R-VERIF-17.1` hygiene:
- Pure Lean 4 `Init`/`Std` only (zero `Mathlib`, zero network fetches, zero
  `sorry`/`admit`/custom axioms).
- Audited by `scripts/check/verify_lean_semantics.sh` (Meson test
  `dxmt9-verify-lean-semantics`, exiting `77` when `lake` is absent), enforcing
  `-DwarningAsError=true` and core-only `#print axioms` verification.
- Dev/test-only: never linked into `d3d9.dll`, `winemetal_dxmt9.dll`, or
  `winemetal_dxmt9.so`.

**R-VERIF-21.2 (Executable Lean oracle ↔ production C++ differential binding)**
`dxmt9-semantics-lean-oracle` MUST export every proved translation function over
a deterministic line-oriented protocol, checked against the actual production
C++ implementations (`core::halfPixelFixup`, `draw_detail::progVsFixupConstants`,
`draw_detail::ffpVertexConstants`, `dxmt9::convert::to*`,
`dxmt9::state::makeFsVolatile`) by `dxmt9-semantics-lean-differential-spec`.
Duplicating production translation formulas inside test files is forbidden.

**R-VERIF-21.3 (Metal GPU hardware grounding and explicit exclusions)**
Lean 4 proves `Sem_Metal(Translate(x)) = Lift(Sem_D3D9(x))` against the
formalized `Sem_Metal` specification axioms, NOT against physical Apple Silicon
silicon or Metal driver internals. Therefore, a deterministic native Metal GPU
oracle (`dxmt9-semantics-metal-gpu-oracle-spec`) MUST execute on real Metal
hardware to ground the `Sem_Metal` axioms:
1. **Coordinate & rasterizer grounding**: render a D3D9 full-screen quad and
   exact top-row/bottom-row/corner probes through programmable VS
   (`halfPixelFixup`) and `POSITIONT`, plus fragment `VPOS` readback, asserting
   exact pixel hits on rows `0` and `H-1` with zero Y drift and exact `VPOS`
   equality `(i, j)`.
2. **Shader constant & ALU grounding**: verify bit-exact MSL ↔ Direct AIR GPU
   parity for flat-buffer and banked relative `def` constant overlays (`cN[a0.x]`),
   out-of-bounds `a0.x` clamping, `dxmt9_mul(0, NaN/Inf) == 0`, and `cmp` at `0.0`.
3. **State & format grounding**: verify GPU pixel readback for `X8R8G8B8`
   alpha-one swizzle, `L8`/`A8L8` channel broadcast, `D3DCULL_CW`/`CCW`
   polarity, and `FsVolatile` alpha-test discard thresholds.

---

## 22. Lean-First Verified `constexpr` Reflection Architecture

Traceability: `specs/verification/lean/Dxmt9Semantics/CodegenMain.lean`,
`scripts/codegen/gen_lean_semantics_tables.sh`,
`scripts/check/verify_lean_semantics.sh`,
`src/d3d9/wire/d3d9_lock_flags_tables.generated.hpp`,
`src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`,
`src/dxmt9/shader/dxmt9_sm3_varying_tables.generated.hpp`.

**R-VERIF-22.1 (Single source of truth for finite total semantic tables)**
Every proved finite total D3D9→Metal lookup table or classification function in
`Dxmt9Semantics` — including `D3DLOCK_*` `Fin 16` precedence tables
(`R-VERIF-20.4`), compare/blend-op/blend-factor/legacy-both-pair/cull/stencil/
color-write-mask/swizzle/aspect/sRGB tables (`R-VERIF-18.3`, `R-VERIF-20.1`–`20.3`),
and `Fin 14 × Fin 16` SM3.0 varying classification tables (`R-VERIF-19.5`) — MUST
be generated directly from the proved Lean 4 definitions by
`dxmt9-semantics-codegen` into checked-in deterministic `*.generated.hpp`
reflection headers rather than hand-duplicated in C++.

**R-VERIF-22.2 (Zero-overhead, zero-runtime-dependency PE/Unix compatibility)**
Generated `*.generated.hpp` reflection headers MUST:
1. Contain only pure C++20/23 `constexpr` tables and `constexpr noexcept` lookup
   helpers using standard headers (`<array>`, `<cstdint>`) and the owning
   domain's leaf type headers (never Objective-C, Metal frameworks, `<windows.h>`,
   or any Lean runtime/FFI library).
2. Respect all domain-boundary and style rules enforced by
   `scripts/check/audit_code_style.py` (`#pragma once`, 2-space indentation,
   LF endings, zero trailing whitespace, domain-local include rules) so both PE
   (`d3d9.dll` x86/x64) and Unix (`winemetal_dxmt9.so` arm64/x86_64) build
   without invoking Lean at compile time.
3. Use frozen ABI-stable `std::array` indices for Microsoft D3D9 wire ordinals
   and bitmasks (`D3DCMPFUNC`, `D3DBLEND`, `D3DCULL`, `D3DSTENCILOP`,
   `D3DLOCK_*`, `D3DDECLUSAGE`), and symbolic C++ enum labels (`core::Format::*`,
   `metal_base::PixelFormat::*`) for internal enums whose ordinal layout may evolve.

**R-VERIF-22.3 (Zero-drift regeneration and CI gate)**
`scripts/codegen/gen_lean_semantics_tables.sh` MUST support both regeneration
(default) and byte-exact verification (`--check`). `scripts/check/verify_lean_semantics.sh`
(`dxmt9-verify-lean-semantics`) MUST build `dxmt9-semantics-codegen` and execute
`gen_lean_semantics_tables.sh --check` on every verification run, failing
immediately if any checked-in `*.generated.hpp` header drifts from the proved
Lean 4 definitions.

**R-VERIF-22.4 (Three-tier formalization scope boundary)**
Verification MUST separate concerns across three non-overlapping tiers:
1. **Tier 1 (Lean-first `constexpr` reflection)**: finite total decision tables
   and classifications emitted into `*.generated.hpp` headers.
2. **Tier 2 (Lean spec + executable differential oracle)**: unbounded, rational,
   or structured pure algorithms (`halfPixelFixup`, `def`-overlay folds,
   `VSOutLayout` extra-slot management, ring/pass/lifetime models) checked via
   `dxmt9-semantics-lean-oracle` + `dxmt9-semantics-lean-differential-spec`.
3. **Tier 3 (Metal GPU hardware grounding)**: real Apple Silicon execution
   (`dxmt9-semantics-metal-gpu-oracle-spec`) grounding `Sem_Metal` axioms.

---

## 23. Phase B.1: Vertex Declaration (`D3DDECLTYPE 0..16`) & `SetStreamSourceFreq` Soundness (`VertexSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/VertexSemantics.lean`,
`src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`,
`src/dxmt9/shader/dxmt9_vertex_descriptor.hpp`,
`src/dxmt9/shader/dxmt9_shader_sources.cpp`,
`src/dxmt9/metal/dxmt9_direct_metal_draw.mm`.

- **R-VERIF-23.1**: All 17 `D3DDECLTYPE` values (`0..16`) MUST reconstruct
  identical logical RGBA channels, normalization, and `(0, 0, 1)` missing-lane
  defaults across `Sem_D3D9`, `StageIn MSL`, `RawBufferPull MSL`, and `Direct AIR`
  (`vertex_decl_all_paths_preserve_d3d9`).
- **R-VERIF-23.2**: `D3DCOLOR` MUST swap BGRA bytes identically across all paths,
  and `UDEC3`/`DEC3N` MUST force `.w = 1` (overriding `Int1010102Normalized.w`
  bits 30..31) (`vertex_decl_bgra_and_dec3_w_one`).
- **R-VERIF-23.3**: RawBufferPull MSL load helpers MUST perform alignment-safe
  little-endian reads so unaligned vertex offsets/strides never invoke MSL UB.
- **R-VERIF-23.4**: `streamIsPerVertexStep(streamIdx, rawFreq)` MUST classify
  Stream 0 as always per-vertex and Streams 1..15 as per-instance iff
  `D3DSTREAMSOURCE_INSTANCEDATA (0x80000000)` is set (never testing
  `D3DSTREAMSOURCE_INDEXEDDATA = 0x40000000`) (`stream_step_preserves_d3d9`,
  `buggy_indexed_bit_inverts_stream_stepping`).

## 24. Phase B.2: Sampler State Translation & Cache-Key Soundness (`SamplerSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/SamplerSemantics.lean`,
`src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`,
`src/dxmt9/pipeline/dxmt9_pipeline_state_cache.mm`,
`src/dxmt9/metal/dxmt9_direct_metal_backend_internal.hpp`,
`src/dxmt9/metal/dxmt9_direct_metal_draw.mm`.

- **R-VERIF-24.1**: `D3DTADDRESS_*` (`1..5`) and `D3DTEXF_*` (`0..7`, including
  `MIPFILTER = ANISOTROPIC`) MUST preserve D3D9 address/filter semantics
  (`sampler_address_preserves_d3d9`).
- **R-VERIF-24.2**: Effective Metal `maxAnisotropy` MUST stay within `[1, 16]`,
  equal `1` under `depthCompare`, and equal `1` whenever neither `MINFILTER` nor
  `MAGFILTER` is `D3DTEXF_ANISOTROPIC` (`sampler_anisotropy_in_metal_bounds`,
  `sampler_anisotropy_gated_by_filter_and_compare`).
- **R-VERIF-24.3**: `MIPFILTER=NONE` MUST ignore `MAXMIPLEVEL` and pin `SetLOD > 0`
  to `Nearest` with `lodMin = lodMax = SetLOD` (`sampler_mip_none_ignores_max_mip_level`,
  `sampler_mip_none_nonzero_lod_pins_exact_level`, `sampler_mip_active_combines_max_lod`).
- **R-VERIF-24.4**: `packDirectSamplerKey` MUST refine `makeSamplerInfo`
  (`sampler_cache_key_sound`), and L0 sampler fast-skip MUST check `depthCompare`
  equality alongside `lod` (`sampler_l0_skip_requires_depth_compare_match`).

## 25. Phase B.3: Resource Pool / Copy Compatibility & `UpdateTexture` Mip-Chain Soundness (`ResourceCopySemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/ResourceCopySemantics.lean`,
`src/d3d9/wire/d3d9_resource_copy_tables.generated.hpp`,
`src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_device_com_resources.cpp`,
`src/dxmt9/metal/dxmt9_direct_metal_ops.mm`.

- **R-VERIF-25.1**: UMA `toResourceOptions` MUST assign `StorageModeShared` to
  all CPU-accessible pools (`SYSTEMMEM`, `SCRATCH`, `MANAGED`, `DEFAULT+DYNAMIC`)
  and `StorageModePrivate` to non-dynamic `DEFAULT` (`storage_mode_preserves_cpu_access`).
- **R-VERIF-25.2**: The 4×4×4 `[CopyOp][srcPool][dstPool]` matrix MUST validate
  `UpdateTexture` / `UpdateSurface` (`SYSTEMMEM -> DEFAULT`), `StretchRect`
  (`DEFAULT -> DEFAULT`), and `GetRenderTargetData` (`DEFAULT -> SYSTEMMEM`)
  uniformly across 2D, Cube, and Volume textures (`copy_op_pool_matrix_laws`).
- **R-VERIF-25.3**: `resolveUpdateTextureMipPlan` MUST support equal-size,
  smaller-source mip-tail streaming, and larger-source top-drop copies while
  proving every copied mip level `l < copyLevels` stays in bounds with exact
  matching `(W, H, D)` dimensions (`update_texture_mip_plan_sound`).

## 26. Phase B.4: D3DBC Source Modifiers, `ps_1_x` Result Shift & Special Opcodes (`D3dbcSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/D3dbcSemantics.lean`,
`src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`,
`src/dxmt9/shader/dxmt9_shader_ssa_lower.cpp`.

- **R-VERIF-26.1**: All 14 `D3DSPSM_*` source modifiers MUST satisfy their exact
  rational identities (`src_mod_algebraic_laws`, `src_mod_abs_and_not_laws`).
- **R-VERIF-26.2**: All 16 `ps_1_x` `resultShift` codes MUST be reflected from
  Lean with positive reciprocal scales (`ps1_result_shift_positive_and_inverse`).
- **R-VERIF-26.3**: `kD3DSIO_TEXKILL` MUST mask `.w` off on SM 1.x (`& 0x7`)
  while preserving the 4-bit writemask on SM 2.0+ (`texkill_sm1_ignores_w_and_sm2_preserves_mask`).
- **R-VERIF-26.4**: `kD3DSIO_LIT` MUST gate specular `pow` on BOTH `src.x > 0`
  AND `src.y > 0`, preventing `pow(0, ≤0)` NaN/Inf (`lit_specular_guarantees_positive_pow_base`,
  `buggy_lit_only_sx_activates_zero_base`).

## 27. Phase B.5: FFP TSS (`D3DTOP_*`, `D3DTA_*`), TexGen & Material Sources (`FfpSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/FfpSemantics.lean`,
`src/dxmt9/shader/dxmt9_ffp_shaders.cpp`,
`src/dxmt9/shader/dxmt9_ffp_ir_lower.cpp`.

- **R-VERIF-27.1**: `D3DTA_ALPHAREPLICATE (0x20)` MUST execute before
  `D3DTA_COMPLEMENT (0x10)` (`ffp_arg_flags_alpha_rep_then_comp`).
- **R-VERIF-27.2**: All 26 `D3DTEXTUREOP` values — including
  `BLENDTEXTUREALPHAPM (15)`, `BLENDCURRENTALPHA (16)`,
  `MODULATEALPHA_ADDCOLOR (18)`, `MODULATECOLOR_ADDALPHA (19)`,
  `MODULATEINVALPHA_ADDCOLOR (20)`, and `MODULATEINVCOLOR_ADDALPHA (21)` — MUST
  have identical semantics across `Sem_D3D9`, MSL FFP, and Direct AIR FFP
  (`ffp_all_26_texops_sound`, `ffp_six_new_ops_distinct_from_arg1_fallback`).
- **R-VERIF-27.3**: Projected `TTFF_*` divisor lane MUST stay within `1..3`
  (`ffp_ttff_divisor_in_bounds`), and `D3DMCS_*` (`0..2`) MUST map exhaustively
  (`ffp_material_source_exhaustive`).

---

## 28. Safe Intermediate Optimization & Reduction Soundness (`OptSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/OptSemantics.lean`,
`src/dxmt9/shader/dxmt9_opt_tables.generated.hpp`,
`src/dxmt9/shader/dxmt9_shader_ssa_opt.cpp`,
`tests/native/shader/shader_ssa_ir_spec.cpp`.

- **R-VERIF-28.1 (Demanded-lane, Swizzle & WriteMaskMerge exact reduction)**:
  1. `Swizzle` composition, identity elimination, and `WriteMaskMerge` forwarding
     MUST preserve all 4 lanes bit-identically (`swizzle_compose_exact`,
     `swizzle_id_exact`, `swizzle_writeMaskMerge_forwarding_sound`).
  2. `WriteMaskMerge` reductions (`mask = 0xf -> value`, `mask = 0x0 -> base`,
     `base = value -> base`, outer mask shadowing inner mask `(m1 & ~m2) == 0`,
     and peeling inner value mask) MUST preserve all 4 lanes identically across
     all `Fin 16 × Fin 16` mask pairs (`writeMaskMerge_reductions_exact`).
  3. `SampleTex` demanded-coordinate mask (`[is3d][mayCompareZ][needsW]`) MUST
     preserve `.xy`, include `.z` iff `is3d ∨ mayCompareZ`, and include `.w`
     iff `needsW` (`sampleTex_demanded_mask_sound`).
- **R-VERIF-28.2 (Interval / lower-bound abstract interpretation soundness)**:
  `provenLowerBoundForLane` transfer functions (`Abs`, `Saturate`, `x*x`,
  non-negative `Mul`, `Add`, `Sub(const)`, `Max`, `Min`, `Select`/`Cmp`/`Cnd`)
  MUST satisfy the concretization invariant: whenever a lower bound `ge b` is
  claimed, the concrete value is finite (never `NaN`) and `≥ b`
  (`lb_transfer_functions_sound`). In particular, `Sqrt(x)` and `Rsq(x)` MUST
  NOT claim `ge 0` unless `x` is proven `≥ 0` (`buggy_unconditional_sqrt_lb_refuted`).
- **R-VERIF-28.3 (`ExtVal` & exact rational algebraic peephole soundness)**:
  1. Algebraic reductions (`-(-x) = x`, `abs(abs(x)) = abs(x)`, `abs(-x) = abs(x)`,
     `x ≥ 0 -> abs(x) = x`, `sat(sat(x)) = sat(x)`, `abs(sat(x)) = sat(x)`,
     `-max(-a,-b) = min(a,b)`, `-min(-a,-b) = max(a,b)`, `min(max(x,0),1) = sat(x)`,
     `max(min(x,1),0) = sat(x)`, `Cmp(±x ± k, b, c) -> Select(Ge, b, c)`,
     `Lrp(0/1/same)`) MUST preserve exact semantics (`opt_unary_and_minmax_sound`,
     `opt_cmp_offset_fold_sound`, `opt_lrp_endpoints_sound`).
  2. D3D9 `Mad(0, b, c) -> c` and `Mad(a, 0, c) -> c` MUST be justified strictly
     under D3D9 guarded `d3d9Mul` (`0 * NaN/Inf = 0`), with an explicit negative
     control proving IEEE `mul(0, Inf) = NaN ≠ 0` (`opt_d3d9_mad_zero_sound`,
     `opt_ieee_mul_zero_unsound_refuted`).
  3. Small integer `Pow(x, k)` strength reduction (`k ∈ {1, 2, 3, 4, 8, 16}`)
     MUST require `x` to be statically proven `≥ 0` (`opt_pow_strength_reduction_sound`,
     `buggy_unguarded_pow_negative_base_refuted`), avoiding `pow(x < 0, k) = NaN`
     divergence on Metal.

---

## 29. D3D9 StateBlock Capture/Apply Set Algebra & Default State (`StateBlockSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/StateBlockSemantics.lean`,
`src/d3d9/wire/d3d9_stateblock_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_state_views.hpp`,
`src/d3d9/pe/d3d9_pe_default_state.hpp`,
`tests/native/pe/pe_stateblock_category_spec.cpp`.

- **R-VERIF-29.1 (StateBlock membership partitions & closed `StateBlockScope` ADT)**:
  1. Every `D3DRS_*` (`Fin 256`), `D3DTSS_*` (`Fin 64`), `D3DSAMP_*` (`Fin 16`),
     and `StateBlockCaptureCategory` (`Fin 22`) MUST be classified into the
     closed 4-way sum type `StateBlockScope = {None, PixelOnly, VertexOnly,
     PixelAndVertex}` reflected directly from Lean 4.
  2. `D3DSBT_PIXELSTATE` MUST select exactly the 61 D3D9 pixel render states
     (including `COLORWRITEENABLE=168`, `BLENDOP=171`, `ANTIALIASEDLINEENABLE=176`,
     `FOGSTART/END/DENSITY=36..38`), 18 TSS keys, and sampler states `1..12`.
  3. `D3DSBT_VERTEXSTATE` MUST select exactly the 45 D3D9 vertex render states
     (including `FOGENABLE=28`), TSS keys `{11, 24}`, sampler state `13`, and
     the 10 vertex categories (including `StreamFrequency`).
  4. `D3DSBT_ALL` and `Explicit` MUST cover `Pixel ∪ Vertex` across all families
     (`stateBlock_renderState_exact_counts`, `stateBlock_pixel_critical_states_included`,
     `stateBlock_vertex_critical_states_included`, `stateBlock_tss_exact_partition`,
     `stateBlock_sampler_disjoint_cover`, `stateBlock_category_partition`).
- **R-VERIF-29.2 (D3D9 initial / `Reset()` default state reflection)**:
  Initial / `Reset()` defaults for `D3DRS_*`, `D3DTSS_*` (stages `0..7`), and
  `D3DSAMP_*` (samplers `0..19`) MUST be reflected from Lean 4 with dynamic
  overrides only for `D3DRS_ZENABLE` (`enableAutoDepthStencil`) and
  `D3DRS_POINTSIZE_MAX` (`maxPointSize`) (`stateBlock_default_state_invariants`).
- **R-VERIF-29.3 (Abstract `Capture`/`Apply` restoration & isolation laws)**:
  `Capture` and `Apply` MUST satisfy identity (`Apply(Capture(mask, s), s) = s`),
  exact restoration on masked keys, strict isolation on unmasked keys,
  idempotence, and right-biased sequential composition
  (`stateBlock_capture_apply_laws`, `buggy_pre_fix_stateblock_omissions_refuted`).

---

## 30. D3D9 FVF-to-VertexDeclaration Synthesis & Primitive Topology Algebra (`FvfTopologySemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/FvfTopologySemantics.lean`,
`src/d3d9/wire/d3d9_fvf_topology_tables.generated.hpp`,
`src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_device_impl.hpp`,
`src/d3d9/pe/d3d9_pe_process_vertices.cpp`,
`src/d3d9/pe/d3d9_pe_device.cpp`,
`src/dxmt9/metal/dxmt9_direct_metal_prefetch.mm`.

- **R-VERIF-30.1 (Canonical FVF position mask, blend weights/indices, texcoords, and stride alignment)**:
  1. FVF position decoding MUST mask with the full `D3DFVF_POSITION_MASK = 0x400E`
     (never `0x000E`), distinguishing `D3DFVF_XYZW (0x4002)` (`FLOAT4`, 16B, `hasW=true`)
     from `D3DFVF_XYZ (0x0002)` (`FLOAT3`, 12B, `hasW=false`)
     (`fvf_position_mask_distinguishes_xyzw_from_xyz`).
  2. All 4 2-bit `D3DFVF_TEXTUREFORMAT*` codes (`0->FLOAT2`, `1->FLOAT3`,
     `2->FLOAT4`, `3->FLOAT1`) MUST decode identically across PE and Unix/Metal
     (`fvf_texcoord_format_table_exact`).
  3. For every 32-bit FVF word, `decodeFvfLayout` MUST emit a contiguous,
     non-overlapping, 4-byte-aligned element sequence whose end offset equals
     `fvfVertexStride`, with `XYZB1..5` contributing `12 + 4 * betaCount` bytes
     and `XYZB5` always emitting `BLENDINDICES` (`fvf_elements_contiguous_and_aligned`,
     `fvf_xyzb_total_bytes_exact`, `fvf_stride_and_xyzw_shift_exact`).
- **R-VERIF-30.2 (Primitive topology vertex count & `TRIANGLEFAN` expansion)**:
  1. `primitiveVertexCount` MUST return `0` when `primitiveCount = 0` across all
     6 D3D9 primitive types (including `LINESTRIP`, `TRIANGLESTRIP`, `TRIANGLEFAN`),
     be strictly positive and monotone for `primitiveCount > 0`, and reject
     invalid topologies or 32-bit overflow via `std::optional`
     (`primitive_vertex_count_zero_is_zero`, `primitive_vertex_count_monotone_and_exact`).
  2. `D3DPT_TRIANGLEFAN -> D3DPT_TRIANGLELIST` expansion MUST emit `n` triangles
     `(0, i+1, i+2)` with strictly distinct in-bounds indices `< n + 2`
     (`triangle_fan_expansion_bounds_and_distinct`).

---

## 31. Direct AIR Cache-Key Non-Interference & FP16 Sample Safety (`AirCacheFp16Semantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/AirCacheFp16Semantics.lean`,
`src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`,
`src/dxmt9/shader/dxmt9_shader_air_cache_axes.hpp`,
`src/dxmt9/shader/dxmt9_shader_runtime_abi.cpp`,
`src/dxmt9/pipeline/dxmt9_pipeline_cache.mm`.

- **R-VERIF-31.1 (Direct AIR pixel cache-key non-interference)**:
  1. For any two `ShaderSourceContext` values with identical projected `StageAirCacheKey`
     (including `encodePixelAirFlagBits` and `AirSamplerCacheAxes`), the observable
     Direct AIR `IrAbiContract` emitted by `lowerRuntimeAbi` MUST be bit-identical
     (`air_cache_key_non_interference`).
  2. `encodePixelAirFlagBits` MUST gate `alphaTestActive` by `!useFunctionConstants`
     and `fogActive` strictly by `!fcFogEligible` (never masking `fogActive` when
     `useFunctionConstants = true` and `fcFogEligible = false`)
     (`buggy_fc_masks_fog_cache_collision_refuted`, `fc_alpha_test_sharing_sound`).
  3. `boundTextureMask` MUST be irrelevant when `unboundTextureFallback = false` or
     `sampledSamplers = 0`, `legacyTextureTypes` MUST be irrelevant for SM2+
     pixel shaders, and `fogActive` MUST be irrelevant for SM3.0 pixel shaders
     where `pixelFogAllowed = false` (`bound_texture_mask_irrelevant_without_fallback`,
     `legacy_texture_types_irrelevant_for_sm2_plus`, `sm3_fog_irrelevant_for_air_cache`).
- **R-VERIF-31.2 (FP16 `half` sample safety & sampled-depth mask normalization)**:
  1. `normalizeHalfSampleSafeMask` MUST exclude every sampler in `sampledDepthTextureMask`,
     `shadowCompareMask`, `fetch4SamplerMask`, or outside `declaredSamplers`, and MUST
     be idempotent (`half_sample_safe_excludes_precision_sensitive_samplers`,
     `half_sample_safe_idempotent`).
  2. `normalizeSampledDepthMask` MUST include `shadowCompareMask` restricted to
     `sampledSamplers` (`shadow_compare_implies_sampled_depth`), ensuring
     `makeAirSamplerCacheAxes` and `lowerRuntimeAbi` stay aligned.

---

## 32. Fixed-Function Lighting, User Clip Planes & Fog Precedence (`FfpLightingSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/FfpLightingSemantics.lean`,
`src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`,
`src/dxmt9/shader/dxmt9_ffp_shaders.cpp`,
`src/dxmt9/shader/dxmt9_ffp_ir_lower.cpp`,
`src/dxmt9/metal/dxmt9_direct_metal_constants.cpp`,
`src/dxmt9/metal/dxmt9_direct_pso_memo.hpp`.

- **R-VERIF-32.1 (Material source routing & `POSITIONT` lighting bypass)**:
  1. `resolveMaterialSource(colorVertexEnabled, rawSource)` MUST force
     `MaterialSource::Material` when `D3DRS_COLORVERTEX == FALSE` and route
     `D3DMCS_COLOR1 (1)` / `D3DMCS_COLOR2 (2)` / default `D3DMCS_MATERIAL (0)`
     when enabled (`ffp_material_source_routing_exact`).
  2. `ffpLightingActive(preTransformed, lightingEnabled, hasSupportedLight)` MUST
     bypass FFP vertex lighting for `POSITIONT` (`D3DFVF_XYZRHW`) draws across both
     MSL and Direct AIR (`ffp_pretransformed_bypasses_lighting`).
- **R-VERIF-32.2 (User clip-plane dual-mask agreement, 6-plane `min` collapse & covector invariance)**:
  1. Both the MSL `VSOut` prelude (`withClipDistances`) and the clip-distance body
     in MSL and Direct AIR MUST use `ffpClipPlanesEnabled(key.clipPlaneMask, context.clipPlaneMask)`
     (`ffp_clip_plane_dual_mask_agreement`).
  2. Collapsing up to 6 enabled clip planes into a single `[[clip_distance]]` slot
     via `min(1, d_i)` MUST clip a vertex iff at least one enabled plane has `d_i < 0`
     (`ffp_clip_min_collapse_exact`), and transforming clip planes by `(ViewProj)^{-T}`
     MUST preserve exact half-space dot products `(v * M) · (M^{-1} p) = v · p`
     (`ffp_clip_plane_covector_invariance`).
- **R-VERIF-32.3 (FFP fog precedence ADT, spotlight cone bounds & safe half-vector normalization)**:
  1. `resolveFfpFogSelection(fogEnable, rawTableMode, rawVertexMode)` MUST return a
     closed `std::variant<FfpFogDisabled, FfpTableFog, FfpVertexFog>` enforcing
     `FOGENABLE` gating, `TableFog > VertexFog > Disabled` precedence, and out-of-range
     rejection (`ffp_fog_precedence_exact`).
  2. Spotlight cone attenuation MUST remain within `[0, 1]` with `0` outside outer cone
     and `1` inside inner cone (`ffp_spot_cone_bounds`), and specular half-vector
     normalization MUST guard zero-length sums `L + E = 0` identically across MSL and
     Direct AIR (`ffp_safe_half_vector_nonzero`).

---

## 33. Depth/Stencil, Two-Sided Stencil & Write-Predicate Soundness (`DepthStencilSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/DepthStencilSemantics.lean`,
`src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`,
`src/dxmt9/pipeline/dxmt9_pipeline_key.cpp`,
`src/dxmt9/metal/dxmt9_direct_metal_draw.mm`,
`src/dxmt9/metal/dxmt9_direct_wire_predicates.hpp`,
`src/dxmt9/metal/dxmt9_direct_metal_encoder_core.cpp`,
`src/dxmt9/metal/dxmt9_tbdr_subpass_fusion.hpp`,
`src/dxmt9/metal/dxmt9_direct_metal_prefetch.mm`.

- **R-VERIF-33.1 (Two-sided stencil `D3DCULL_NONE` gate)**:
  `D3DRS_TWOSIDEDSTENCILMODE` MUST activate CCW stencil operations iff
  `twoSided && cullMode == D3DCULL_NONE (1)` (`effective_two_sided_stencil_requires_cull_none`,
  `buggy_twosided_stencil_ignores_cull_mode_refuted`).
- **R-VERIF-33.2 (Depth/stencil operational equivalence)**:
  When `hasDepth = false` or `D3DRS_ZENABLE = 0`, Metal MUST force `depthWrite = false`
  and `depthCompare = Always`; `translateDepthStencil` MUST preserve D3D9 depth/stencil
  test and write outcomes across CW and CCW faces under `MTLWindingClockwise`
  (`depth_disabled_forces_no_write_and_always_compare`,
  `depth_stencil_translation_preserves_d3d9`).
- **R-VERIF-33.3 (Write-effect and always-pass predicate soundness)**:
  `drawWritesStencilState` (treating invalid op `0` as non-mutating `Keep`, gating CCW
  ops on `effectiveTwoSidedStencil`, and truncating masks to 8 bits),
  `stencilTestIsAlwaysPass`, and `depthCanWrite` MUST be sound over all 8-bit stencil
  states (`stencil_can_write_sound`, `stencil_always_pass_sound`,
  `invalid_stencil_op_zero_is_keep_and_depth_write_exact`, `stencil_mask_truncation_8bit`).

---

## 34. Texture/Surface Byte Layout, Mip Halving & Sub-Rect Bounds (`FormatLayoutSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/FormatLayoutSemantics.lean`,
`src/d3d9/wire/d3d9_format_layout_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_device_child_surface_internal.hpp`,
`src/d3d9/provider/device_c_resources_texture.cpp`,
`src/d3d9/core/core_texture.cpp`,
`src/d3d9/core/core_surface.cpp`.

- **R-VERIF-34.1 (Single PE↔Core format layout table & mip halving)**:
  All D3D9 format block widths/heights/bytes, compressed flags, UMA direct-upload
  eligibility, and X8 alpha-fill requirements MUST derive from the single reflected
  `lookupD3d9FormatLayout` / `computeDirectUmaUploadLayout` table; `mipDimension`
  MUST remain `≥ 1` and monotonically non-increasing (`mip_dim_positive_and_monotone`,
  `compressed_block_geometry_exact`, `uma_direct_upload_layout_agrees_with_core`).
- **R-VERIF-34.2 (Pitch, compressed volume slice pitch & sub-rect bounds)**:
  `formatRowPitch` MUST be positive and divisible by `blockBytes`; compressed volume
  slice pitch MUST equal `rowPitch * formatRowCount` (never `rowPitch * height`); and
  `computeLockSubrectOffset` MUST stay strictly in-bounds (`offset + blockBytes ≤ sliceBytes`)
  (`format_row_pitch_divisible_and_positive`, `format_slice_bytes_exact_and_positive`,
  `compressed_volume_slice_pitch_uses_row_count`, `lock_subrect_offset_in_bounds`,
  `lock_subrect_full_rect_zero_offset`).

---

## 35. Format Capabilities, `CheckDeviceFormat` & MSAA Soundness (`FormatCapsSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/FormatCapsSemantics.lean`,
`src/d3d9/wire/d3d9_format_layout_tables.generated.hpp`,
`src/d3d9/core/core_format.cpp`,
`src/d3d9/pe/d3d9_pe_factory.cpp`.

- **R-VERIF-35.1 (Cross-layer RT/DS capability vs Metal pixel format soundness)**:
  Every format passing `UsageRenderTarget` MUST be `NullRt` or map to a valid non-depth
  Metal color format; every format passing `UsageDepthStencil` MUST map to a Metal format
  with `formatHasDepthAspect = true` (`check_format_rt_implies_valid_metal_color`,
  `check_format_ds_implies_metal_depth_aspect`).
- **R-VERIF-35.2 (`AutoGenMipmap`, `PostPixelShaderBlending` & unsupported format invariants)**:
  `UsageAutoGenMipmap` MUST reject depth-stencil, compressed, 32-bit float
  (`R32F`/`G32R32F`/`A32B32G32R32F`), `NullRt`, and `Unknown`-backend formats;
  `UsageQueryPostPixelShaderBlending` MUST reject `G32R32F`, `A32B32G32R32F`, and
  `NullRt`; unsupported formats MUST always fail (`check_format_autogen_excludes_ds_compressed_f32_null`,
  `check_format_post_ps_blend_excludes_g32_a32_null`, `check_format_unsupported_always_rejected`).
- **R-VERIF-35.3 (Vendor DF16/DF24, depth-as-texture, AUTOGEN & MSAA policies)**:
  `DF16`/`DF24` MUST be gated by `supportDFFormats && !isNvidia`, PE `CheckDeviceFormat`
  depth-as-texture and `AUTOGEN` policies MUST reflect the proved gates, and MSAA (`> 1`)
  MUST require supported sample counts (`∈ {2, 4, 8}`) and RT or DS support
  (`check_format_df_nvidia_policy_exact`, `check_format_depth_as_texture_and_autogen_policy`,
  `check_msaa_requires_rt_or_ds_and_supported_count`).

---

## 36. Shader Control Flow, `defi`/`defb` Constants & `IFC`/`BREAKC` Parity (`ShaderControlFlowSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/ShaderControlFlowSemantics.lean`,
`src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`,
`src/dxmt9/shader/dxmt9_shader_ssa_lower.cpp`,
`src/dxmt9/shader/dxmt9_shader_air_internal.hpp`,
`src/dxmt9/shader/dxmt9_shader_air_ops.cpp`.

- **R-VERIF-36.1 (`LOOP`/`REP` bounded iteration clamping & `aL` recurrence)**:
  `LOOP`/`REP` iteration counts MUST be clamped to `[0, 255]`, guaranteeing termination
  in at most 255 steps with exact `aL = init + iter * step`
  (`loop_count_clamp_bounds`, `loop_al_recurrence_exact`,
  `loop_execution_terminates_exact_iterations`).
- **R-VERIF-36.2 (`defi`/`defb` static overlay & 16-bit bool mask round-trip)**:
  `defi`/`defb` MUST override runtime integer/bool registers while preserving runtime
  reads on non-`def` indices, and `b0..b15` bitmask packing MUST round-trip identically
  (`defi_defb_static_overlay_precedence`, `bool_const_bitmask_roundtrip`).
- **R-VERIF-36.3 (`IFC`/`BREAKC` MSL↔Direct AIR `ExtVal` parity including `NaN`)**:
  All 6 D3D9 comparison controls (`Gt, Eq, Ge, Lt, Ne, Le`) MUST produce identical
  outcomes in MSL and Direct AIR over `ExtVal` including `NaN`: `BinaryKind::Ne` MUST
  emit LLVM `FCMP_UNE (14)` rather than `FCMP_ONE (6)` (`ifc_compare_msl_air_extval_parity`,
  `buggy_fcmp_one_diverges_from_msl_ne_on_nan_refuted`, `compare_control_complement_laws`).

---

## 37. FFP Vertex Skinning, Point Sprites & Point Size (`FfpSkinningPointSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/FfpSkinningPointSemantics.lean`,
`src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`,
`include/dxmt9/core_constants.hpp`,
`src/dxmt9/shader/dxmt9_ffp_shaders.cpp`,
`src/dxmt9/shader/dxmt9_ffp_ir_lower.cpp`,
`src/dxmt9/metal/dxmt9_direct_metal_constants.cpp`,
`src/dxmt9/metal/dxmt9_direct_metal_draw.mm`.

- **R-VERIF-37.1 (Indexed vertex skinning, `D3DVBF_0WEIGHTS`, weight partition & bone palette upload)**:
  1. `resolveVertexBlendPlan` MUST treat `D3DVBF_0WEIGHTS (256)` combined with
     `D3DRS_INDEXEDVERTEXBLENDENABLE` as active rigid 1-bone indexed skinning
     across both MSL and Direct AIR (`vertex_blend_0weights_indexed_selects_rigid`).
  2. `blendMatrixUploadCount` MUST upload the full 4-matrix indexed bone palette
     whenever indexed vertex skinning is active (`D3DVBF_0WEIGHTS` or `1..3` weights),
     preventing truncated uploads from zeroing palette slots `2..3`
     (`vertex_blend_upload_count_covers_indexed_palette`).
  3. Residual blend weight `w_k = 1 - ∑_{i<k} w_i` MUST form an exact partition of
     unity and raw byte bone indices MUST clamp into `[0, maxBones - 1]`
     (`vertex_blend_weights_partition_of_unity`, `vertex_blend_index_clamp_in_bounds`).
- **R-VERIF-37.2 (Point sprite primitive gating, `POSITIONT` point-scale bypass & point-size special tokens)**:
  1. `pointSpriteActive` MUST gate `D3DRS_POINTSPRITEENABLE` strictly on
     `D3DPT_POINTLIST` draws in both pipeline key construction and draw encoding
     (`point_sprite_requires_point_primitive`).
  2. `pointScaleActive` MUST bypass `D3DRS_POINTSCALEENABLE` for pre-transformed
     `POSITIONT` vertices identically across MSL and Direct AIR
     (`point_scale_bypassed_for_pretransformed`).
  3. `isPointSizeSpecialToken` MUST recognize the exact set of D3D9 vendor
     `POINTSIZE` FourCC triggers (`A2M1`, `A2M0`, `INST`, `CENT`, `RESZ = 0x7fa05000`),
     and `clampPointSize` MUST preserve `[minSize, maxSize]` bounds
     (`point_size_special_tokens_exact`, `point_size_clamp_in_bounds`).

---

## 38. `StretchRect`, `Clear`, Viewport & Scissor Rect Algebra (`RectBlitClearSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/RectBlitClearSemantics.lean`,
`src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`,
`src/dxmt9/metal/dxmt9_direct_metal_draw.mm`,
`src/dxmt9/metal/dxmt9_direct_metal_pass.mm`,
`src/dxmt9/metal/dxmt9_direct_metal_ops.mm`.

- **R-VERIF-38.1 (Metal scissor bounds & D3D9 `Clear` viewport/rect clipping)**:
  1. `clampMetalScissorRect` MUST always produce a Metal-valid scissor rect with
     `x + w ≤ rtW`, `y + h ≤ rtH`, and empty fallback `(0, 0, 0, 0)` when clipped
     outside the render target (`scissor_clamp_always_valid_metal_bounds`).
  2. `computeClearClipRect` MUST intersect attachment bounds, the active viewport,
     and the user `D3DRECT` (ignoring draw `D3DRS_SCISSORTESTENABLE` per D3D9 spec),
     producing a subset of both viewport and attachment bounds with exact full-rect
     coverage (`clear_rect_in_bounds_and_subset`,
     `clear_full_rect_covers_attachment_exact`,
     `rect_intersection_commutative_and_idempotent`).
- **R-VERIF-38.2 (`StretchRect` path classification, affine viewport mapping & `ARGB8` unpacking)**:
  1. `classifyStretchRectPath` MUST allow the blit fast path only for non-scaled,
     in-bounds, format-identical copies and MUST reject depth/stencil render-pass
     fallback (`stretch_rect_blit_fast_path_sound`,
     `stretch_rect_depth_stencil_rejects_render_fallback`).
  2. The `StretchRect` sub-rect affine viewport transform MUST map source rect
     endpoints exactly to destination rect endpoints (`stretch_rect_affine_viewport_maps_endpoints_exact`),
     and `D3DCOLOR` `ARGB8` unpacking MUST extract `(R, G, B, A)` in exact channel order
     (`argb8_unpack_exact_channel_order`).

---

## 39. `PresentParameters`, `CreateDevice` & `ResetEx` Validation (`PresentParamsSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/PresentParamsSemantics.lean`,
`src/d3d9/wire/d3d9_present_params_tables.generated.hpp`,
`src/d3d9/core/core_present.cpp`,
`src/d3d9/pe/d3d9_pe_factory.cpp`,
`src/d3d9/pe/d3d9_pe_device_impl.hpp`,
`src/d3d9/pe/d3d9_pe_device_com_cold_helpers.inc.hpp`.

- **R-VERIF-39.1 (Unified PE/Core `PresentParameters` validation)**:
  1. PE `CreateDevice`/`CreateDeviceEx`, PE `Reset`/`ResetEx`, and Unix `core_present.cpp`
     MUST share the single Lean-reflected `validatePresentParams` policy.
  2. `D3DSWAPEFFECT_FLIPEX (5)` MUST be allowed only on D3D9Ex (never `4 / OVERLAY`),
     `BackBufferCount` MUST be bounded by `≤ 3` on D3D9 and `≤ 30` on D3D9Ex,
     `MultiSampleType != None` MUST require `D3DSWAPEFFECT_DISCARD`, and
     `MultiSampleType == None` MUST require `MultiSampleQuality == 0`
     (`present_swap_effect_flipex_requires_d3d9ex`,
     `present_backbuffer_count_bounds`,
     `present_multisample_requires_discard`,
     `present_multisample_quality_requires_type`,
     `buggy_core_present_missing_msaa_check_refuted`).
- **R-VERIF-39.2 (Presentation interval whitelist, `ResetEx` display mode XOR & back-buffer count normalization)**:
  1. `isValidPresentationInterval` MUST accept only the exact D3D9 whitelist
     (`DEFAULT`, `ONE`, `TWO`, `THREE`, `FOUR`, `IMMEDIATE`)
     (`present_interval_exact_whitelist`).
  2. `validateResetExDisplayMode` MUST reject non-null `pFullscreenDisplayMode`
     when `Windowed = true` and require valid non-zero dimensions/format when
     `Windowed = false` (`resetex_mode_windowed_fullscreen_xor`).
  3. `normalizeBackBufferCount` MUST map `0 -> 1` and always yield a positive count
     (`normalize_backbuffer_count_positive`).

---

## 40. Transform Matrix Stack, `MultiplyTransform` & Normal Matrix Algebra (`TransformMatrixSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/TransformMatrixSemantics.lean`,
`src/d3d9/wire/d3d9_present_params_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_device.cpp`.

- **R-VERIF-40.1 (Row-vector 4×4 matrix algebra & D3D9 `MultiplyTransform` left-multiply)**:
  1. 4×4 matrix multiplication MUST be associative with left/right identity and
     associate with D3D9 row-vector multiplication `(v * A) * B = v * (A * B)`
     (`mat4_mul_assoc`, `mat4_identity_left_right`, `vec_mul_mat_assoc`).
  2. `IDirect3DDevice9::MultiplyTransform(State, pMatrix)` MUST compute
     `result = (*pMatrix) * current` so that `v * result = (v * (*pMatrix)) * current`
     applies `pMatrix` first in D3D9 row-vector convention — refuting the reversed
     `current * (*pMatrix)` multiplication that erroneously scaled translations
     (`d3d9_multiply_transform_applies_arg_first`,
     `buggy_right_multiply_transform_scales_translation_refuted`).
- **R-VERIF-40.2 (Normal matrix orthogonality, transpose laws & transform-state slot injectivity)**:
  1. Transforming surface normals by `(WV)^{-T}` MUST preserve tangent-normal
     orthogonality `(t * M) · (n * M^{-T}) = t · n`
     (`normal_matrix_preserves_orthogonality`).
  2. Matrix transposition MUST be involutive and anti-multiplicative
     (`(A * B)^T = B^T * A^T`), and D3D9 transform state slot mapping MUST be
     injective across `View`, `Projection`, `Texture0..7`, and `World0..255`
     (`mat4_transpose_involutive_and_antimultiplicative`,
     `d3d9_transform_state_index_injective`).

---

## 41. Shader ALU & Address-Rounding Dual-Backend Parity (`ShaderAluParitySemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/ShaderAluParitySemantics.lean`,
`src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`,
`src/dxmt9/shader/dxmt9_shader_ssa_lower.cpp`,
`src/dxmt9/shader/dxmt9_shader_ssa_msl.cpp`,
`src/dxmt9/shader/dxmt9_shader_runtime_msl.cpp`,
`src/dxmt9/shader/dxmt9_shader_air_ops.cpp`.

- **R-VERIF-41.1 (`RCP` zero/overflow clamping parity)**:
  Both MSL emitters and Direct AIR MUST clamp `RCP` overflow to `±FLT_MAX` and map
  `RCP(±0.0) = +FLT_MAX` over `ExtVal`, refuting raw IEEE `1.0f / 0.0f -> +inf`
  (`rcp_zero_and_clamp_msl_air_parity`, `buggy_raw_ieee_rcp_zero_yields_inf_refuted`).
- **R-VERIF-41.2 (`POW(x, 0) = 1.0` guard across MSL and Direct AIR)**:
  Unless `rhs` is a known non-zero constant (or `0.5` lowered to `sqrt(|a|)`),
  both MSL and Direct AIR MUST guard `rhs == 0.0f -> 1.0f` (`powExponentNeedsZeroGuard`),
  preventing `exp2(0 * log2(0)) = NaN` (`pow_zero_exponent_is_one_msl_air_parity`,
  `buggy_unprotected_exp2_log2_pow_zero_zero_nan_refuted`).
- **R-VERIF-41.3 (`SGN` `NaN -> 0` ordered-select parity)**:
  Both MSL and Direct AIR MUST lower `SGN` via ordered comparisons
  (`x > 0 -> 1`, `x < 0 -> -1`, `0/NaN -> 0`), refuting raw MSL `sign(NaN) -> NaN`
  (`sgn_ordered_select_msl_air_parity`, `buggy_msl_sign_nan_diverges_refuted`).
- **R-VERIF-41.4 (`vs_1_x` `mov a0` `Floor` vs `vs_2_0+` `mova` `RoundNearest`)**:
  `resolveAddressRoundMode(shaderMajor)` MUST select `AddressRoundMode::Floor` for
  `shaderMajor < 2` and `AddressRoundMode::RoundNearest` for `shaderMajor >= 2`,
  matching all 6 Wine `visual.c:test_mova` oracle witnesses (`-2.4 -> -3` vs `-2`)
  (`address_round_mode_vs1_floor_vs2_round`, `buggy_vs1_mov_a0_using_round_refuted`).

---

## 42. D3D9 Resource Creation Pool, Usage, Mip-Levels & Shared-Handle Semantics (`ResourceCreateSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/ResourceCreateSemantics.lean`,
`src/d3d9/wire/d3d9_resource_copy_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_device_com_cold_helpers.inc.hpp`,
`src/d3d9/pe/d3d9_pe_device_com_resources.cpp`.

- **R-VERIF-42.1 (Full mip-chain calculation & explicit level bounds)**:
  `fullMipLevelCount` MUST be positive and monotone, and `validateTextureLevels`
  MUST reject any zero dimension or explicit `levels > fullMipLevelCount(maxDim)`
  (`full_mip_level_count_positive_and_monotone`,
  `validate_texture_levels_rejects_zero_dim_and_overlong`).
- **R-VERIF-42.2 (`D3DUSAGE_AUTOGENMIPMAP` creation contract)**:
  `validateAutogenTexture` MUST reject volume textures, `D3DPOOL_SYSTEMMEM`,
  `D3DPOOL_SCRATCH`, and `levels > 1`, and `seedTextureLevelCount` MUST return `1`
  when `levels = 0` with `AUTOGENMIPMAP` (`validate_autogen_rejects_volume_sysmem_scratch_and_multi_level`).
- **R-VERIF-42.3 (Universal D3D9Ex `D3DPOOL_MANAGED` rejection & Pool×Usage compatibility)**:
  `validateResourcePoolAndUsage` MUST reject `D3DPOOL_MANAGED` on D3D9Ex across ALL
  resource kinds including `CreateVertexBuffer` and `CreateIndexBuffer`, reject
  `SCRATCH` on buffers and `MANAGED` on offscreen plain surfaces, enforce
  `RT`/`DS ⇒ DEFAULT` and `!(RT|DS && DYNAMIC)`, and reject `DYNAMIC` on `MANAGED`/`SCRATCH`
  (`ex_rejects_managed_pool_for_all_resources`,
  `buggy_ex_buffer_allowing_managed_pool_refuted`,
  `buffer_rejects_scratch_and_offscreen_rejects_managed`).
- **R-VERIF-42.4 (Shared-handle `HRESULT` policy)**:
  `validateSharedHandle` MUST return `E_NOTIMPL` on non-Ex devices and enforce exact
  Wine pool/level contracts on D3D9Ex (`D3DERR_NOTAVAILABLE` on non-`DEFAULT` buffers,
  `SYSTEMMEM` 1-mip user memory for 2D textures) (`shared_handle_non_ex_always_not_impl`,
  `shared_handle_ex_pool_policy_exact`).

---

## 43. MRT Blend, `SEPARATEALPHABLEND`, `COLORWRITEENABLE`, `MULTISAMPLEMASK` & PSO Key Canonicalization (`BlendMrtPsoSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/BlendMrtPsoSemantics.lean`,
`src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`,
`src/dxmt9/pipeline/dxmt9_pipeline_key.cpp`,
`include/dxmt9/core_constants.hpp`.

- **R-VERIF-43.1 (Idempotent canonicalization & 4-bit `colorWriteMask` masking)**:
  `canonicalizeBlendKey` MUST be idempotent, mask `colorWriteMask` to 4 bits
  (`& 0xf`), reset inactive blend ops/factors to `(Add, One, Zero)`, and collapse
  unattached RTs (`pixelFormat = 0`) — preventing PSO cache fanout when apps write
  `0xFFFFFFFF` vs `0xF` (`canonicalize_blend_key_idempotent`,
  `canonicalize_blend_key_masks_write_mask_4bit`,
  `buggy_unmasked_write_mask_pso_fanout_refuted`).
- **R-VERIF-43.2 (Single-source MRT/SeparateAlpha blend key resolution)**:
  `resolveBlendKey` MUST unify `makeBlendAttachmentKeysImpl` and
  `makeDirectShaderVariantKey`, produce already-canonical keys, ignore ops/factors
  when `blendEnabled = false`, and resolve `BOTHSRCALPHA`/`BOTHINVSRCALPHA`
  independently on RGB vs Alpha lanes under `SEPARATEALPHABLENDENABLE`
  (`resolve_blend_key_already_canonical`,
  `resolve_blend_key_disabled_ignores_factors_and_ops`,
  `resolve_blend_key_separate_alpha_independent_from_rgb`).
- **R-VERIF-43.3 (`MULTISAMPLEMASK` & `AlphaToCoverage` gating)**:
  `multisampleMaskActive` MUST handle `sampleCount ≤ 1`, `2..31`, and `≥ 32`
  without shift UB, and `alphaToCoverageEnabled` MUST match `ATOC`/`A2M1`/`A2M0`
  (`multisample_mask_active_exact_bounds`, `alpha_to_coverage_fourcc_policy_exact`).

---

## 44. Indexed Draw Bounds, `BaseVertexIndex`, `StageIn` vs `RawBufferPull` & Stream Frequency (`DrawIndexedBoundsSemantics`)

Traceability: `specs/verification/lean/Dxmt9Semantics/DrawIndexedBoundsSemantics.lean`,
`src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`,
`src/dxmt9/metal/dxmt9_direct_wire_predicates.hpp`,
`src/dxmt9/metal/dxmt9_direct_metal_draw.mm`.

- **R-VERIF-44.1 (Overflow-free index buffer byte bounds)**:
  `indexedTrianglesFit` MUST reject `primitives = 0`, remain overflow-free in
  64-bit arithmetic for all 32-bit `(primitives, first)`, and imply exact byte
  containment `first * elemBytes + (3 * primitives) * elemBytes ≤ ibBytes`
  (`indexed_triangles_fit_implies_byte_bounds_and_no_u64_overflow`,
  `indexed_triangles_fit_zero_primitives_false`).
- **R-VERIF-44.2 (Repeat-indexed current `baseVertex ≥ 0` guard)**:
  Both `canRepeatIndexed` and `tryRepeatIndexed` MUST reject negative
  `draw.baseVertex` on the current draw (`repeat_indexed_requires_non_negative_current_base_vertex`,
  `buggy_repeat_indexed_ignoring_current_neg_base_vertex_refuted`).
- **R-VERIF-44.3 (`D3DSTREAMSOURCE_INDEXEDDATA` instance count isolation)**:
  `resolveDrawInstanceCount` MUST always return `≥ 1`, force `1` for all
  non-indexed draws (`DrawPrimitive`/`DrawPrimitiveUP`), and use stream 0's
  `INDEXEDDATA` count for indexed draws (`draw_instance_count_positive_and_non_indexed_is_one`,
  `buggy_non_indexed_draw_using_indexed_instance_count_refuted`).
- **R-VERIF-44.4 (`StageIn` eligibility & `StageIn`↔`RawBufferPull` address equivalence)**:
  `stageInAllowedForDraw` MUST reject negative `baseVertex` on indexed draws and
  `INSTANCEDATA` on stream 0, and for all non-negative `baseVertex`, `StageIn`
  with pre-shifted stream offset MUST read the exact same vertex byte address as
  `RawBufferPull` (`stage_in_rejects_negative_base_vertex_and_stream0_instanced`,
  `stage_in_and_raw_pull_vertex_address_equivalence`).
