---
type: "Spec Gap"
title: "API Semantic Translation Verification Gaps"
description: "Active implementation and evidence gaps for Priority 1–3 D3D9 -> Transform -> Metal semantic translation proofs, C++ differential oracle, and Metal GPU grounding."
tags: [specs, verification, semantic-proofs, gap]
---

# API Semantic Translation Verification Gaps

Active implementation and evidence gaps against
[requirements.md](requirements.md) (`R-VERIF-18`–`21`) and [spec.md](spec.md).

## Active Gaps

| Area | Status | Remaining obligations / resolution condition | Requirements |
|---|---|---|---|
| Priority 1: Coordinate, Rasterization & Screen-Space Semantics (`CoordSemantics.lean`) | implemented | 12 core-only Lean 4 theorems (`halfPixelFixup` commutative lift, negative `+1/H` control, clip-divide equivalence, full-screen quad boundary coverage, `POSITIONT` equivalence, `VPOS` inversion, `CullMode`+`VFACE`, scissor containment, clip-Z, depth-bias scaling), C++ differential binding against `core::halfPixelFixup`, `progVsFixupConstants`, `ffpVertexConstants`, `toCullMode`, `toMetalDepthBiasConstant`, and Metal GPU rasterizer grounding pass (`dxmt9-semantics-metal-gpu-oracle-spec`). Hardware MSAA sample offsets and IEEE-754 subpixel tie-breaking remain outside Lean scope. | `R-VERIF-18.1`–`18.4`, `R-VERIF-21.1`–`21.3` |
| Priority 2: Shader Constant, Address-Clamp, ALU & SM3.0 Varying Linkage Semantics (`ShaderSemantics.lean`) | implemented | 21 core-only Lean 4 theorems (unbounded `a0.x`/scratch clamp, static + flat/banked relative `def` overlay path-independence, `ExtVal` `dxmt9_mul`/`cmp`/`slt`/`sge`/`sat`, `makeFsVolatile`/`resolveFragmentAlphaTestMode`, FFP fog gating, and complete `Fin 14 × Fin 16` SM3.0 VS->PS varying linkage round-trip, global injectivity, `< 30` Metal slot budget, `ClipDistance=31` disjointness, and untrimmed preservation), C++ differential binding (`dxmt9-semantics-lean-differential-spec`), and dual-backend MSL vs Direct AIR GPU grounding (`dxmt9-semantics-metal-gpu-oracle-spec` + `dxmt9-shader-air-runtime-abi-spec`) pass. Full D3DBC/SSA IR/LLVM bitcode serializer proofs remain outside Lean scope. | `R-VERIF-19.1`–`19.5`, `R-VERIF-21.1`–`21.3` |
| Priority 3: State, Format, Swizzle & Color-Channel Semantics (`StateFormatSemantics.lean`) | implemented | 18 core-only Lean 4 theorems (all 40 D3D9 formats × swizzle RGBA reconstruction including `X8*`/`X1R5G5B5` alpha-one, depth/stencil aspects, compare/blend-op/blend-factor RGB+alpha lanes/`BothSrcAlpha` pair rule/stencil-op/color-write-mask, sRGB & `PixelFormatView` policy, and exhaustive `Fin 16` raw `D3DLOCK_*` bitmask precedence & PE/Unix/Core agreement including `0x3000` negative control), exhaustive C++ differential binding against `dxmt9::convert::to*`, `resolveLegacyBothBlendPair`, `normalizeD3d9LockFlags`, `classifyD3d9BufferLock`, `bufferLockRequiresHazardFlush`, and `lockFlagsToCore`, plus Metal GPU swizzle/write-mask readback grounding pass. Hardware BCn block decompression and driver-internal float blending remain outside Lean scope. | `R-VERIF-20.1`–`20.4`, `R-VERIF-21.1`–`21.3` |
| Lean 4 Audit Script, Differential Harness & GPU Oracle Wiring | implemented | `Dxmt9Semantics`, `dxmt9-verify-lean-semantics` (45 core-only theorems), `dxmt9-semantics-lean-differential-spec` (1,888 differential queries), and `dxmt9-semantics-metal-gpu-oracle-spec` (`MTL_DEBUG_LAYER=1`) are wired in `lakefile.lean` and Meson and pass. | `R-VERIF-21.1`–`21.3` |
