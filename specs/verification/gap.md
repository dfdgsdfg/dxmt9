---
type: "Spec Gap"
title: "Verification Gaps"
description: "Active meta-verification, proof-binding, and R-VERIF-41 infrastructure gaps."
tags: [specs, verification, gap]
---

# Verification Gaps

Active meta-verification and infrastructure gaps against the
[466-config TLA+ suite](spec.md) (`110` safety + `15` progress + `341` negative
controls; `36` core models across all 8 families — `rings`, `direct_wire`, `pass_tbdr`,
`lifetime`, `queries`, `present`, `pe`, `tracing` — covered by offline manifest/config-distinction
plus Lean 4 / shared C++ differential replay, with live per-model TLC counterexample verification
run separately via `--live-tlc` or `meson test -C build --suite tla`) and Lean 4 suites (`Dxmt9Rings` + `Dxmt9Formal`/`Dxmt9State` +
`Dxmt9Semantics` (`556` core-only theorems including `RectBlitClearSemantics` surface ops
and Present/Async Ring/WSI/macdrv/HUD SSOT bindings across `dxmt9_direct_metal_ops.mm`,
`dxmt9_presenter.mm`, `dxmt9_presenter_macdrv.mm`, and `dxmt9_hud.mm`) +
`Dxmt9AirValidator` (`71` core-only theorems including pure-Lean `MTLB` container,
SHA-256, and LLVM 3.2 bitcode round-trip verifier in `BitcodeDecode.lean` +
`BitcodeVerify.lean`, certified across 33/33 unit shaders with 10/10 mutation rejects and
1,100/1,100 real `.metallib` binaries across 3DMark05/SFIV corpora) + `Dxmt9MslValidator` +
`Dxmt9D3dbcValidator` + `Dxmt9TbdrValidator` (with `78` core-only theorems including
end-to-end `LoweringValidator` (`LOWERING_TRACE_V1` with mandatory `DFW` fullscreen witnesses,
subresource `(mip, slice)` bitmask granularity across `LOS`/`DC`/`DD2`/`MO2`/`MC`/`MXB`/`MR`/`MP`,
`tileWritten` + `isActiveLogicalColorSubMask` self-feedback safety, and 8-slot `logToPhys` +
bound PSO `[[color(k)]]` slot linkage in `MD2`), achieving zero rejections under
`DXMT9_CERTIFY_TBDR=strict` across all 72+ DirectWire scenarios in
`dxmt9-direct-wire-metal-oracle-spec`, `dxmt9-pass-lowering-certified-gpu-oracle-spec`, and
`dxmt9-semantics-metal-gpu-oracle-spec`) +
`Dxmt9CrossValidator` (`28` core-only theorems, `CROSS_TRACE_V1`, 5-stage composition theorem
linking D3DBC/ABI/AIR/MSL/TBDR with `irFusedReplacementValid` discharged directly by
`validateCrossBundle_checks_hold`, tightened `analyzeShaderUsageForTbdr` in
`dxmt9_tbdr_shader_usage.hpp`, runtime gate `DXMT9_CERTIFY_CROSS=strict` enabled on
`dxmt9-pass-lowering-certified-gpu-oracle-spec` and `dxmt9-semantics-metal-gpu-oracle-spec`,
and `dxmt9-shader-tbdr-cross-certified-spec`),
API/internal constant SSOT (`formal/specs/d3d9_api_constants.toml` generating
`Dxmt9Semantics/ApiConstants.lean`, `dxmt9_api_constants.generated.hpp`, and PE SDK
`static_assert` pins in `d3d9.dll` for both x64 and x86), `55` Lean-extracted TBDR
kernels, single-source Metal 4 emission helpers,
core pass-lowering and present files registered under `@formal-binding` in `formal/MANIFEST.toml`,
runtime gate `DXMT9_CERTIFY_TBDR=strict`, and
10-mode Ephyra `tbdr_chunk_certified` fuzzing, `16` zero-drift Lean generated headers / `24`
total `.generated.*` artifacts — 16 Lean semantic + 1 API constants + 7 `.generated.inc`).
Domain-specific formal gaps live in their owning `specs/<domain>/gap.md`.

## Active Verification Gaps

| Area | Status | Remaining obligations / scope limits | Requirements |
|---|---|---|---|
| GPU/Wine multi-title qualification | partial | Broaden multi-title Wine wild correctness and matched observer-off benchmarks beyond unit/Metal 4 oracle checks (see [DirectWireEncode gap](../backend/direct-wire-encode/gap.md)). | `R-VERIF-1.7`–`1.8`, `R-BACK-45.14` |
| Discovery provenance | partial | Adapter and seed parity, receipt fields and graduation links are audited. Rebuilding a dirty campaign from source and verifying instrumented binary identity still require local artifacts. | `R-VERIF-8.1`, `8.6`–`8.9` |
| Cost-guided search | partial | [Schedule search](../../tests/verification/fuzz/README.md#search-temporal-schedules) covers query, queue, resource, present, buffer and queued attachment costs under controlled service. TLC trace projection covers `query`, `pass`/`TBDR`, `present`, `queue`, and `buffer`/`stream` families; remaining models need live TLC replay mappings. | `R-VERIF-6.8`, `6.9`, `8.10`–`8.13` |
| Offline AGX disassembly audit (`dxmt9-shader-agx-audit`) | partial | Covers G13 compiler-emitted instruction shape for both MSL and Direct AIR manifest cases (plus `_agc.main.constant_program` uniform-half checks in the batch gate); runtime GPU pixel verification (`shader_runner_dxmt9`), non-G13 GPUs, and Xcode counter gates remain separate. | `R-VERIF-9.1`–`9.6`, `R-CORE-SHADER-8.12` |
| Optional Ephyra + lightweight Z3 IR/key validation | planned | Replace upstream LLVM Alive2 plan with optional zero-LLVM Python `z3-solver` checks: `dxmt9::ir` bit/mask translation validation paired with Ephyra and bitfield cache-key `UNSAT` checks, graduating findings to `tests/native/`. | `R-VERIF-6.5`, `R-VERIF-8.14`, `R-VERIF-28` |
| Lean 4 runtime/proof module separation | not started | Split executable `*Defs`/`*Core` modules from proof-only modules (`SymExecSound`, `ValidatorLemmas`, `TileEquivProof`, `Dxmt9Semantics` proofs) so `dxmt9-*-validator` and `dxmt9-*-oracle` `.rsp` graphs exclude proof `.c.o` objects and `import Lean` stays codegen-only; add import/`.rsp` audit. | `R-VERIF-17.3` |
| Lean 4 headline theorem `StatementsAudit` | not started | Add proof-only `StatementsAudit.lean` modules pinning exact headline theorem types across `Dxmt9Rings`, `Dxmt9State`, `Dxmt9Formal`, `Dxmt9Semantics`, and `Dxmt9*Validator`, and wire them into `formal/prove.py --lean` and `dxmt9-verify-lean-*` gates. | `R-VERIF-17.4` |
| Policy screening (structural + time-axis sensitivity) | not started | Implement Track A deterministic C++ structural cost screener (`dxmt9.structural-screen.v1`) in `tests/verification/hunt/` and Track B interval-based break-even sensitivity analyzer (`dxmt9.sensitivity-screen.v1`) in `experiments/analysis/policy-screening/` (see [policy-screening spec](policy-screening/spec.md)). | `R-VERIF-8.15`–`8.16` |
| Structured Lean C++23 reflection & FSM shells | not started | Extend `CppExtract.lean` for kernel `struct`/`enum class`/tagged-POD effect, bounded-loop, and FSM `step` extraction; add shallow `FormalFsm<Model, EffectOps>` shells and `SeqId<Tag>`; complete Pilot 1 (`dxmt9_buffer_rename_ring.hpp`) and Pilot 2 (`PeDirectRingSlabLease` / `dxmt9_tbdr_pass_tables.generated.hpp`) (see [cpp-reflection spec](cpp-reflection/spec.md)). | `R-VERIF-22.5`–`22.9` |
