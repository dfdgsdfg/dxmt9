---
type: "Spec Gap"
title: "Formal Proofs Verification Gaps (Tier 1–3)"
description: "Active implementation and evidence gaps for Tier 1, Tier 2, and Tier 3 Lean 4 proofs, executable differential oracles, and Ephyra binding."
tags: [specs, verification, formal-proofs, gap]
---

# Formal Proofs Verification Gaps (Tier 1–3)

Active implementation and evidence gaps against
[requirements.md](requirements.md) (`R-VERIF-11`–`17`) and [spec.md](spec.md).
Ring proofs (`R-VERIF-10`) are tracked separately in
[../ring-proofs/gap.md](../ring-proofs/gap.md).

## Active Gaps

| Area | Status | Remaining obligations / resolution condition | Requirements |
|---|---|---|---|
| Tier 1a: State/Binding Shadow, PSO Memo & Const Dirty (`Dxmt9State`, `Dxmt9Reduction`) | implemented (core predicates) | 17 core-only Lean theorems plus 5 arbitrary-length bind/const trace-reduction theorems (`dxmt9-verify-lean-formal`) and `dxmt9-state-lean-differential-spec` pass; `dxmt9_flat_encode_cache.hpp` and `d3d9_pe_constant_settlement.hpp` remain outside Lean scope. | `R-VERIF-11.1`–`11.3`, `R-VERIF-17.1` |
| Tier 1b: Pass Store Elision, Pass DAG & TBDR Barriers (`Dxmt9Pass`, `Dxmt9Reduction`) | partial | 9 local theorems plus 10 multi-pass/barrier reduction theorems (`reducePassPlan_sound`, backward dead-store elision, clear-into-pass fusion, blit hoist, barrier deduplication) pass differentially; full C++ `dxmt9_chunk_pass_dag.hpp` struct-level trace binding remains partial. | `R-VERIF-12.1`–`12.3`, `R-VERIF-17.1` |
| Tier 2a: Resource Lifetime, Replay Waterline & Slot Tables (`Dxmt9Lifetime`) | implemented (core predicates) | 8 core-only theorems (`Lifetime.lean`) and differential checks against `dxmt9_mark_reclaim_predicates.hpp` and `ReplayWaterlineTracker` (including >256 overflow) pass; direct C++ differential harness for `dxmt9_segmented_slot_table.hpp` and `device_c_warm_pin_cache.hpp` remains future work. | `R-VERIF-13.1`–`13.2`, `R-VERIF-17.1` |
| Tier 2b: Query Lifecycle, Replay Receipt & Stall-Kick (`Dxmt9Query`) | partial | 4 core-only theorems (`ReplayReceipt.lean`) and differential checks against `dxmt9_query_replay_receipt.hpp` pass; `dxmt9_query_policy.hpp` and `d3d9_pe_query_stall.hpp` decision tables remain TLA+/native-test verified only. | `R-VERIF-14.1`, `R-VERIF-17.1` |
| Tier 2c: Wire V2 Chunk Validator Soundness (`Dxmt9Wire`) | partial | 3 core-only theorems (`ChunkValidateV2.lean`) and differential header-geometry checks against `validateCommandChunk` pass; per-record/per-section body parsing rules remain verified by `v2_wire_validator` Ephyra/native specs. | `R-VERIF-15.1`, `R-VERIF-17.1` |
| Tier 3: Shader Cache Axes, Direct Const Banks & Backend/FFP (`Dxmt9ShaderPolicy`) | implemented (core predicates) | 8 core-only theorems (`ShaderPolicy.lean`) and differential checks against `makeAirSamplerCacheAxes`, `vsDirectBank*` (all 256 regs), and `decideVsBankUpload` pass; full AIR/MSL codegen and GPU execution remain outside Lean scope. | `R-VERIF-16.1`–`16.3`, `R-VERIF-17.1` |
