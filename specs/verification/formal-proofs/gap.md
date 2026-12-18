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
| Tier 1a: State/Binding Shadow, Direct PSO Memo & Constant Dirty (`Dxmt9State`) | open | Implement pure Lean 4 proofs (`BindingShadow`, `PsoMemo`, `ConstDirty`), executable oracle commands, and C++ differential spec binding `dxmt9_direct_binding_shadow.hpp`, `dxmt9_direct_pso_memo.hpp`, and `d3d9_pe_const_shadow.hpp`. | `R-VERIF-11.1`–`11.3`, `R-VERIF-17.1` |
| Tier 1b: Pass Store Elision, Cross-Chunk DAG & TBDR Barriers (`Dxmt9Pass`) | open | Implement pure Lean 4 refinement proofs (`StoreElision`, `PassDag`, `TbdrBarrier`), executable oracle commands, and C++ differential spec binding `dxmt9_pass_store_elision.hpp`, `dxmt9_chunk_pass_dag.hpp`, and `dxmt9_tbdr_barrier_tracker.hpp`. | `R-VERIF-12.1`–`12.3`, `R-VERIF-17.1` |
| Tier 2a: Resource Lifetime, Replay Waterline & Slot Tables (`Dxmt9Lifetime`) | open | Implement pure Lean 4 proofs (`Waterline`, `SlotTable`, `WarmPin`), executable oracle commands, and C++ differential spec binding `dxmt9_resource_lifetime.hpp`, `dxmt9_replay_waterline.hpp`, `dxmt9_segmented_slot_table.hpp`, and `device_c_warm_pin_cache.hpp`. | `R-VERIF-13.1`–`13.2`, `R-VERIF-17.1` |
| Tier 2b: Query Lifecycle, Replay Receipt & Stall-Kick (`Dxmt9Query`) | open | Implement pure Lean 4 proofs (`QueryPolicy`, `ReplayReceipt`, `StallKick`), executable oracle commands, and C++ differential spec binding `dxmt9_query_policy.hpp`, `dxmt9_query_replay_receipt.hpp`, and `d3d9_pe_query_stall.hpp`. | `R-VERIF-14.1`, `R-VERIF-17.1` |
| Tier 2c: Wire V2 Chunk Validator Soundness (`Dxmt9Wire`) | open | Implement pure Lean 4 parser bounds/alignment proof (`ChunkValidateV2`), executable oracle commands, and C++ differential spec binding `device_c_chunk_validate.hpp` and `device_c_chunk_schema.hpp`. | `R-VERIF-15.1`, `R-VERIF-17.1` |
| Tier 3: Shader Cache Axes, Direct Constant Banks & Backend/FFP Gating (`Dxmt9ShaderPolicy`) | open | Implement pure Lean 4 proofs (`AirCacheAxes`, `VsConstBanks`, `BackendGating`), executable oracle commands, and C++ differential spec binding `dxmt9_shader_air_cache_axes.hpp`, `dxmt9_vs_const_banks.hpp`, and `dxmt9_shader_backend_adt.hpp`. | `R-VERIF-16.1`–`16.3`, `R-VERIF-17.1` |
