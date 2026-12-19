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
