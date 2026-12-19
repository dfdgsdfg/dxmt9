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
| Priority 1: Coordinate, Rasterization & Screen-Space Semantics (`CoordSemantics.lean`) | specified | Implement exact-rational `Sem_D3D9` / `Sem_Metal` models, prove `halfPixelFixup`, `POSITIONT`, `VPOS`, `VFACE`/cull, scissor, clip-Z, and depth-bias theorems; bind to `core::halfPixelFixup`, `progVsFixupConstants`, `ffpVertexConstants`, `toCullMode`, `toMetalDepthBiasConstant`, and Metal GPU rasterizer oracle. | `R-VERIF-18.1`–`18.4`, `R-VERIF-21.1`–`21.3` |
| Priority 2: Shader Constant, Address-Clamp & ALU Semantics (`ShaderSemantics.lean`) | specified | Implement `evalD3d9FloatConst` and all 4 `(Static\|Relative) × (Flat\|Banked)` lowering models, unbounded `a0.x`/scratch clamp, `ExtVal` `dxmt9_mul`/`cmp`/`slt`/`sge`/`sat`, `makeFsVolatile`, and FFP fog theorems; bind to production C++ and dual-backend GPU oracle. | `R-VERIF-19.1`–`19.4`, `R-VERIF-21.1`–`21.3` |
| Priority 3: State, Format, Swizzle & Color-Channel Semantics (`StateFormatSemantics.lean`) | specified | Implement `Sem_D3D9_Format` / `Sem_Metal_Format` channel reconstruction, blend/compare/stencil/cull/write-mask, sRGB, and view-usage policy theorems; bind exhaustively to `dxmt9::convert::to*` and Metal GPU readback oracle. | `R-VERIF-20.1`–`20.3`, `R-VERIF-21.1`–`21.3` |
| Lean 4 Audit Script, Differential Harness & GPU Oracle Wiring | specified | Add `Dxmt9Semantics` to `lakefile.lean`, `scripts/check/verify_lean_semantics.sh`, `dxmt9-semantics-lean-differential-spec`, and `dxmt9-semantics-metal-gpu-oracle-spec` in Meson. | `R-VERIF-21.1`–`21.3` |
