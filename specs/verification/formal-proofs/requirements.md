---
type: "Spec Requirements"
title: "Formal Proofs Verification Requirements (Tier 1–3)"
description: "Unbounded Lean 4 proofs, executable differential oracles, Ephyra falsification, and TLA+ concurrency correspondence for Tier 1 (state shadow/PSO memo, pass elision/TBDR barriers), Tier 2 (resource lifetime/waterlines, query lifecycle, V2 wire validation), and Tier 3 (shader cache axes, direct const-bank slots, dual-backend & FFP gating) subsystems."
tags: [specs, verification, formal-proofs, lean4, tla, ephyra, requirements]
---

# Formal Proofs Verification Requirements (Tier 1–3)

This specification extends the four-layer verification contract established for
ring subsystems in [Ring Proofs](../ring-proofs/requirements.md)
(`R-VERIF-10.1`–`10.9`) to the Tier 1, Tier 2, and Tier 3 stateful rendering,
lifetime, query, wire-validation, and shader-policy decision subsystems in dxmt9.

Traceability: `R-BACK-2.4`–`2.10`, `R-BACK-5.6`–`5.8`, `R-BACK-45.4`–`45.14`,
`R-BACK-46.1`–`46.9`, `R-BACK-47.1`–`47.9`, `R-BACK-48.1`–`48.9`,
`R-CORE-8.1`–`8.2`, `R-CORE-SHADER-8.1`–`13.*`, `R-VERIF-1.5`–`1.8`,
`R-VERIF-3.1`–`3.7`, `R-VERIF-5.1`–`5.3`, `R-VERIF-8.1`–`8.13`,
`R-VERIF-10.1`–`10.9`.

---

## 11. Tier 1a: Draw-Time State Shadow, Binding Shadow, Direct PSO Memo & Constant Dirty Invalidation

Traceability: `src/dxmt9/metal/dxmt9_direct_binding_shadow.hpp`,
`src/dxmt9/metal/dxmt9_direct_pso_memo.hpp`,
`src/dxmt9/metal/dxmt9_flat_encode_cache.hpp`,
`src/d3d9/pe/d3d9_pe_const_shadow.hpp`,
`src/d3d9/pe/d3d9_pe_constant_settlement.hpp`,
`specs/verification/tla/DirectBindingShadowRefinement.tla`,
`specs/verification/tla/DirectWireStateRefinement.tla`,
`specs/verification/tla/DirectPsoMemo.tla`,
`specs/verification/tla/PeConstCutAndEventStallKick.tla`.

**R-VERIF-11.1 (Binding-shadow skip refinement)** For arbitrary sequences of
state writes, pass open/reopen/close boundaries, UP draws, indexed/non-indexed
draws, and resource rebinds:
1. Whenever `DirectBindingShadow` elides a buffer, offset, texture, sampler, or
   pipeline bind (`skip = true`), the hardware-bound state MUST equal the exact
   serial D3D9 reference binding at that draw (`skip_preserves_serial_binding`).
2. Pass reopen, encoder switch, or UP stream-0 override MUST invalidate every
   affected shadow slot before any subsequent normal draw can observe a stale
   binding (`reopen_and_up_invalidation_complete`).

**R-VERIF-11.2 (Direct PSO memo soundness)** For arbitrary render-state,
shader-identity, FFP/programmable mode, and attachment-format mutations:
1. A memo hit in `DirectPsoMemo` MUST return a ready pipeline identity matching
   the exact serial pipeline key derived from the current D3D9 state
   (`pso_memo_hit_equals_serial_key`).
2. Failed publication, shader-backend fallback (AIR to MSL), or invalidation of
   any key axis (including FFP fog/alpha-test gating for programmable vs FFP
   stages) MUST never leave a stale ready entry observable by a draw.

**R-VERIF-11.3 (Constant dirty-mask and chunk-cut settlement soundness)** For
arbitrary partial/full float, integer, and boolean constant writes across VS
(256 regs) and PS (224 regs) interleaved with chunk cuts and bank switches:
1. Every register whose serial D3D9 value differs from the last uploaded
   hardware/shadow value MUST be covered by the dirty mask before draw
   emission (`dirty_mask_covers_all_diffs`).
2. Chunk cuts and bank/flat transitions MUST preserve high-dirty bits and
   never drop an uncommitted constant write.

---

## 12. Tier 1b: Pass Store Elision, Cross-Chunk Render Graph & TBDR Barrier / Subpass Fusion

Traceability: `src/dxmt9/metal/dxmt9_pass_store_elision.hpp`,
`src/dxmt9/metal/dxmt9_chunk_pass_dag.hpp`,
`src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp`,
`src/dxmt9/metal/dxmt9_cross_frame_elision.hpp`,
`specs/verification/tla/PassStoreElisionRefinement.tla`,
`specs/verification/tla/PassElisionRulesRefinement.tla`,
`specs/verification/tla/ChunkPassDagRefinement.tla`,
`specs/verification/tla/CrossChunkRenderGraph.tla`,
`specs/verification/tla/TbdrBarrierLiveness.tla`,
`specs/verification/tla/TbdrPassReorderAndSubpassFusion.tla`,
`specs/verification/tla/MultiSubpassTbdrFusion.tla`.

**R-VERIF-12.1 (Pass load/store and clear elision soundness)** For arbitrary
pass sequences over color, depth, and stencil attachments across chunk cuts,
partial/scissored clears, forced closes, and occlusion queries:
1. `DontCare` store action is permitted ONLY when the attachment aspect is dead
   (overwritten before any future read, never sampled, and never presented);
   `DontCare` load action is permitted ONLY when the current pass performs an
   unclipped full overwrite before reading that aspect.
2. Color-attachment stripping, unwritten-stencil elision, dead-clear culling,
   and dead-draw skipping MUST preserve both observable attachment memory and
   active occlusion-query sample counts relative to serial execution
   (`pass_elision_refines_serial_semantics`).

**R-VERIF-12.2 (TBDR pass reordering, hoisting, and subpass fusion safety)** For
arbitrary chunk pass DAGs of unbounded length:
1. Reordering or hoisting a pass MUST preserve all RAW, WAR, and WAW edges on
   shared textures, buffers, and depth/stencil attachments
   (`hoist_preserves_dependency_order`).
2. Multi-subpass TBDR fusion MUST fuse only eligible 1:1 tile-local intermediate
   consumers, MUST respect physical attachment limits, and MUST NOT elide a
   backing store for any intermediate attachment that has an external sample,
   present, or non-1:1 read.

**R-VERIF-12.3 (Explicit Metal 4 barrier coverage)** In
`TbdrBarrierTracker`, every cross-pass RAW, WAR, or WAW hazard on untracked
resources MUST emit an explicit barrier covering the exact producer and
consumer stages before the conflicting read or write executes
(`barrier_covers_all_hazards`).

---

## 13. Tier 2a: Resource Lifetime, Replay Waterline, Segmented Slot Table & Warm Pin Cache

Traceability: `src/dxmt9/resources/dxmt9_resource_lifetime.hpp`,
`src/dxmt9/resources/dxmt9_replay_waterline.hpp`,
`src/dxmt9/resources/dxmt9_mark_reclaim_predicates.hpp`,
`src/dxmt9/resources/dxmt9_segmented_slot_table.hpp`,
`src/d3d9/provider/device_c_warm_pin_cache.hpp`,
`specs/verification/tla/ResourceLifetime.tla`,
`specs/verification/tla/ProducerMarkReclaim.tla`,
`specs/verification/tla/ReplayWaterlineAndNoSharedPtr.tla`,
`specs/verification/tla/DenseResourceIdAndSpscQueue.tla`,
`specs/verification/tla/DirectWireWarmPinCache.tla`.

**R-VERIF-13.1 (Unbounded sequence-ID and dual-waterline retirement safety)**
For arbitrary resource counts and unbounded monotonic sequence IDs (`Nat`):
1. A resource backing MUST NOT be freed or recycled while either GPU execution
   (`completedSeqId < lastUsedSeqId`) or pending command-chunk replay
   (`replayWaterline < lastUsedSeqId`) still references it
   (`no_use_after_free_unbounded`).
2. `WarmPinCache` eviction and pool reuse MUST hold only past the retiring
   waterline, and reset-drain MUST release all pins without leak.

**R-VERIF-13.2 (Generation-tagged lookup ABA safety)** For arbitrary slot-table
growth and allocate/free cycles in `SegmentedSlotTable` and wire registries:
1. Every lookup requires an exact `(slot, generation)` match; a retired or
   reused slot MUST NEVER resolve a stale handle (`generation_lookup_aba_safe`).
2. Generation counters MUST retire a slot at saturation rather than wrapping to
   an earlier live generation.

---

## 14. Tier 2b: Query Lifecycle, Replay Receipt & Stall-Kick Policy

Traceability: `src/dxmt9/metal/dxmt9_query_policy.hpp`,
`src/dxmt9/metal/dxmt9_query_replay_receipt.hpp`,
`src/d3d9/pe/d3d9_pe_query_stall.hpp`,
`specs/verification/tla/QuerySeqId.tla`,
`specs/verification/tla/QueryPublicationFence.tla`,
`specs/verification/tla/QueryCoveredPending.tla`,
`specs/verification/tla/QueryReplayReceipt.tla`,
`specs/verification/tla/QueryOcclusionResults.tla`,
`specs/verification/tla/PeQuerySubmissionHints.tla`,
`specs/verification/tla/PeOcclusionHistory.tla`.

**R-VERIF-14.1 (Query resolution and occlusion accumulation safety)** For
arbitrary sequences of `BEGIN`, `END`, `GetData(FLUSH)`, draws, pass splits,
superseding issues, and device resets:
1. A query MUST NEVER report ready (`S_OK`) before both CPU publication and
   GPU completion cover its issued sequence (`no_early_query_result`).
2. Occlusion sample accumulation across pass splits and inherited fusions MUST
   neither drop nor double-count samples, and reset or superseding issue MUST
   invalidate prior receipts (`reset_and_supersede_invalidate_receipt`).
3. PE flush-hint and stall-kick tracking MUST never mark an uncovered pending
   issue as covered (`flush_coverage_sound`); bounded liveness (`FlushProgress`)
   remains verified in TLA+ (`PeQuerySubmissionHints.progress.cfg`).

---

## 15. Tier 2c: PE↔Unix V2 Chunk Validator & Schema Framing

Traceability: `src/d3d9/provider/device_c_chunk_validate.hpp`,
`src/d3d9/wire/device_c_chunk_schema.hpp`,
`specs/verification/tla/WireObjectRegistry.tla`,
`tests/ephyra/v2_validator_abi.{h,cpp}`.

**R-VERIF-15.1 (Wire V2 parser bounds and alignment soundness)** For arbitrary
byte buffers, record counts, section counts, and handle tables:
1. Whenever V2 chunk validation succeeds, every record header, variable-length
   payload slice, section descriptor, section payload range, and handle-table
   index MUST lie strictly within the validated buffer bounds and satisfy its
   alignment and element-size invariants without integer overflow
   (`validated_chunk_all_offsets_in_bounds`).
2. Any malformed length, overflow, unknown opcode, misaligned offset, or
   out-of-range handle index MUST fail pre-effect before mutating device or
   registry state (`reject_before_side_effect`).

---

## 16. Tier 3: Shader Cache Axes, Direct Constant-Bank Slots & Dual-Backend / FFP Gating

Traceability: `src/dxmt9/shader/dxmt9_shader_air_cache_axes.hpp`,
`src/dxmt9/shader/dxmt9_vs_const_banks.hpp`,
`src/dxmt9/pipeline/dxmt9_shader_backend_adt.hpp`,
`specs/verification/tla/ShaderDualBackendCache.tla`,
`specs/verification/tla/DirectAirDefaultPromotionAndTileInput.tla`,
`specs/verification/tla/FunctionConstantSpecialization.tla`,
`specs/verification/tla/VsConstantBankSplit.tla`,
`specs/verification/tla/AirDynamicBankSwitch.tla`.

Scope boundary: Tier 3 proves ONLY small, high-consequence shader policy
decision tables and key-isolation predicates. Full D3DBC-to-AIR/MSL bytecode
lowering and GPU execution remain owned by `shader_runner_dxmt9`,
`dxmt9-shader-agx-audit`, and Metal GPU oracles (`R-VERIF-1.7`, `R-VERIF-9.*`).

**R-VERIF-16.1 (AIR sampler cache-axis containment and separation)** For any
`ShaderSourceContext`, `sampledSamplers`, `declaredSamplers`, and
`pixelShaderModel1` flag in `makeAirSamplerCacheAxes`:
1. `boundTextureMask` MUST be a subset of `sampledSamplers` and empty when
   `!unboundTextureFallback`; `x8AlphaOneTextureMask`,
   `sampledDepthTextureMask`, and `shadowCompareMask` MUST be subsets of
   `sampledSamplers`.
2. `halfSampleSafeMask` MUST be a subset of `declaredSamplers` and strictly
   disjoint from `sampledDepthTextureMask | shadowCompareMask |
   fetch4SamplerMask` (`half_sample_safe_disjoint`).
3. `legacyTextureTypes[s]` MUST be zero whenever `!pixelShaderModel1` or
   sampler `s` is undeclared.

**R-VERIF-16.2 (Direct VS constant-bank slot disjointness and upload safety)**
In `dxmt9_vs_const_banks.hpp`:
1. The 11 direct VS bank Metal slots (`kVsDirectBankMetalSlots =
   {21,2,4,29,22..28}`) MUST be pairwise distinct and strictly disjoint from
   fixed non-bank vertex slots (`{0, 1, 3, 5, 6..20, 30}`), and
   `(vsDirectBankForReg, vsDirectBankLocalOffset)` MUST form a bijection with
   `[0, 256)` (`vs_direct_bank_slot_disjoint`).
2. `decideVsBankUpload` and `decideVsDirectBankUpload` MUST return
   `needUpload = true` whenever any used register bit is stale
   (`(bankStaleMask & bankUsedMask) != 0`), the slice is invalid in the current
   epoch, or `uploadedBytes` is smaller than the required prefix bytes
   (`bank_upload_never_skips_stale`).

**R-VERIF-16.3 (Dual-backend key isolation and FFP fog/alpha gating)**
1. Shader/archive cache keys MUST distinguish `ShaderBackendKind::Msl` from
   `ShaderBackendKind::DirectAir` (`backend_key_injective`), and a failed AIR
   compile MUST fail closed to MSL without poisoning the AIR cache slot.
2. FFP fog blending MUST be gated off for `ps_3_0+` programmable pixel shaders
   regardless of `D3DRS_FOGENABLE` (`ps3_ffp_fog_always_off`), while preserving
   FFP fog for `ps_1_x`/`ps_2_0` and fixed-function pixel pipelines.

---

## 17. Common Four-Layer Binding, Hygiene & Exclusions

**R-VERIF-17.1 (Shared Lean 4 hygiene and executable differential binding)**
Every Tier 1, Tier 2, and Tier 3 proof family (`R-VERIF-11`–`16`) MUST obey the
same engineering constraints as `R-VERIF-10.2` and `R-VERIF-10.8`:
1. Pure Lean 4 standard library only (`Init`/`Std`), zero `Mathlib`, zero
   `sorry`/`admit`/custom axioms (`#print axioms` core-only audit), and strict
   native dev/test-only build isolation (Meson exit `77` skip when `lake` is
   absent).
2. Each implemented proof module MUST export its proved transition/policy
   functions into a deterministic executable Lean oracle checked step-by-step
   against the production C++ headers via native differential property tests
   and an Ephyra exploratory falsification target (`R-VERIF-8.1`–`8.13`).
3. Every counterexample discovered by differential testing or Ephyra MUST be
   minimized and graduated into a permanent Cargo-free regression under
   `tests/native/`.

**R-VERIF-17.2 (Explicit exclusions)** Consistent with `R-VERIF-1.7`–`1.8` and
`R-VERIF-10.9`, Lean 4 proofs, bounded TLA+ models, and Ephyra campaigns for
`R-VERIF-11`–`16` DO NOT prove:
- ARM64/x86 hardware weak-memory atomic reordering or OS thread scheduling;
- Full AIR/MSL compiler codegen, Metal 4 driver internals, Apple GPU shader
  execution, floating-point rounding, or rendered pixels (which remain owned by
  `dxmt9-shader-agx-audit`, `shader_runner_dxmt9`, Metal GPU oracle tests, and
  supervised wild runs).
