---
type: "Spec"
title: "Formal Proofs Verification Specification (Tier 1–3)"
description: "Architecture, Lean 4 module roadmap, executable oracle binding, and Ephyra/TLA+ correspondence for Tier 1, Tier 2, and Tier 3 stateful and policy verification domains."
tags: [specs, verification, formal-proofs, lean4, tla, ephyra, spec]
---

# Formal Proofs Verification Specification (Tier 1–3)

## Overview

This specification defines the unified architecture for expanding the four-layer
verification envelope (`Lean 4` + `TLA+/TLC` + `C++ differential oracle` +
`Ephyra falsification`) beyond rings ([ring-proofs](../ring-proofs/spec.md),
`R-VERIF-10`, implemented) to the Tier 1, Tier 2, and Tier 3 stateful and
decision-table subsystems defined in [requirements.md](requirements.md)
(`R-VERIF-11`–`17`).

Active implementation shortfalls are tracked in [gap.md](gap.md).

---

## Rollout Tiers & Production Owners

| Tier | Req ID | Lean 4 Module (`specs/verification/lean/`) | Production C++ Owners | Existing TLA+ & Ephyra Anchors |
|---|---|---|---|---|
| Baseline (done) | `R-VERIF-10` | `Dxmt9Rings/{CommandRing,UploadRing,UmaConstRing,BumpRingPolicy,RenameRing}.lean` | `device_c.h`, `d3d9_shared_upload_ring.hpp`, `d3d9_uma_const_ring.hpp`, `dxmt9_bump_ring_policy.hpp`, `dxmt9_buffer_rename_ring.hpp` | `SharedCommandRing*`, `SharedUploadRing*`, `UmaConstRingDirectBind`, `DynamicBufferStagedRingRefinement`; Ephyra `ring-proof` |
| **Tier 1a** | `R-VERIF-11` | `Dxmt9State/{BindingShadow,PsoMemo,ConstDirty,AxiomAudit,OracleMain}.lean` | `dxmt9_direct_binding_shadow.hpp`, `dxmt9_direct_pso_memo.hpp`, `d3d9_pe_const_shadow.hpp` | `DirectBindingShadowRefinement`, `DirectWireStateRefinement`, `DirectPsoMemo`, `PeConstCutAndEventStallKick`; `dxmt9-state-lean-differential-spec`; Ephyra `direct-binding-shadow` |
| **Tier 1b** | `R-VERIF-12` | `Dxmt9Pass/PassAndBarrier.lean` | `dxmt9_tbdr_barrier_tracker.hpp`, `dxmt9_pass_store_elision.hpp`, `dxmt9_chunk_pass_dag.hpp` | `PassStoreElisionRefinement`, `ChunkPassDagRefinement`, `TbdrBarrierLiveness`, `MultiSubpassTbdrFusion`; `dxmt9-formal-lean-differential-spec`; Ephyra `pass-store-elision`, `direct-encoder` |
| **Tier 2a** | `R-VERIF-13` | `Dxmt9Lifetime/Lifetime.lean` | `dxmt9_mark_reclaim_predicates.hpp`, `dxmt9_replay_waterline.hpp`, `dxmt9_resource_lifetime.hpp`, `dxmt9_segmented_slot_table.hpp`, `device_c_warm_pin_cache.hpp` | `ResourceLifetime`, `ProducerMarkReclaim`, `ReplayWaterlineAndNoSharedPtr`, `DenseResourceIdAndSpscQueue`, `DirectWireWarmPinCache`; `dxmt9-formal-lean-differential-spec`; Ephyra `resource-lifetime-reclaim` |
| **Tier 2b** | `R-VERIF-14` | `Dxmt9Query/ReplayReceipt.lean` | `dxmt9_query_replay_receipt.hpp`, `dxmt9_query_policy.hpp`, `d3d9_pe_query_stall.hpp` | `QuerySeqId`, `QueryPublicationFence`, `QueryCoveredPending`, `QueryReplayReceipt`, `QueryOcclusionResults`; `dxmt9-formal-lean-differential-spec`; Ephyra `query-lifecycle` |
| **Tier 2c** | `R-VERIF-15` | `Dxmt9Wire/ChunkValidateV2.lean` | `device_c_chunk_validate.hpp`, `device_c_chunk_schema.hpp` | `WireObjectRegistry`; `dxmt9-formal-lean-differential-spec`; Ephyra `v2_wire_validator` |
| **Tier 3** | `R-VERIF-16` | `Dxmt9ShaderPolicy/ShaderPolicy.lean` | `dxmt9_shader_air_cache_axes.hpp`, `dxmt9_vs_const_banks.hpp`, `dxmt9_shader_backend_adt.hpp` | `ShaderDualBackendCache`, `DirectAirDefaultPromotionAndTileInput`, `VsConstantBankSplit`, `AirDynamicBankSwitch`; `dxmt9-formal-lean-differential-spec`; Ephyra `d3dbc_msl_lowering` |
| **Safe Reductions & Finite Bounds** | `R-VERIF-11`, `R-VERIF-12`, `R-VERIF-8.5`, `R-VERIF-17` | `Dxmt9Reduction/{TraceReduction,PassReduction,Shrinker,FiniteBounds}.lean` | `dxmt9_direct_binding_shadow.hpp`, `dxmt9_direct_pso_memo.hpp`, `dxmt9_direct_encode_state.cpp`, `dxmt9_pass_store_elision.hpp`, `dxmt9_chunk_pass_dag.hpp`, `dxmt9_tbdr_barrier_tracker.hpp`, Ephyra/native shrinkers | Arbitrary-length bind/const trace reduction, multi-pass `reducePassPlan`, TBDR barrier deduplication, fuel-free 1-/pair-minimal witness shrinking, and `Fin N` finite-domain proofs (ring slot non-aliasing, `Fin 32` DSS table, 64-bit sampler key, `Fin 256` `renderBits` LUT) |

Verification entry points: `scripts/check/verify_lean_formal.sh`
(`dxmt9-verify-lean-formal`, builds & audits `Dxmt9State` + `Dxmt9Formal` for
core-only axioms and smoke-tests both executable oracles),
`dxmt9-state-lean-differential-spec` (Tier 1a), and
`dxmt9-formal-lean-differential-spec` (Tier 1b–3).

---

## Four-Layer Verification Architecture

```mermaid
flowchart TD
  SPEC["Normative Contract<br/>R-VERIF-10..17"] --> LEAN["Layer 1: Pure Lean 4 Proofs<br/>Init/Std only, zero sorryAx<br/>(Unbounded Safety & Refinement)"]
  SPEC --> TLA["Layer 2: TLA+ / TLC Suite<br/>specs/verification/tla/<br/>(Bounded Concurrency, Liveness, Negative Controls)"]
  LEAN --> ORACLE["Executable Lean Oracle<br/>Line-oriented stdin/stdout"]
  ORACLE <--> DIFF["Layer 3: Native C++ Differential Specs<br/>tests/native/<domain>/"]
  DIFF --> PROD["Shared Pure C++ Headers<br/>src/{d3d9,dxmt9}/"]
  ORACLE <--> EPHYRA["Layer 4: Ephyra Seeded & Cost Search<br/>tests/ephyra/*_abi.{h,cpp}"]
  EPHYRA --> PROD
  PROD --> GPU["Downstream Metal GPU Oracles & Wild Runs<br/>R-VERIF-1.7..1.8 (Outside Lean Scope)"]
```

### Shared Predicate Rule

Whenever a Tier 1 or Tier 2 domain implements a state-transition or elision
decision inside an Objective-C++ `.mm` file or large `.cpp` method, extract the
pure decision predicate into a standalone C++ header first (following the
`noteReusedBumpRingSpan` pattern in `dxmt9_bump_ring_policy.hpp`) so production
code, native C++ differential tests, and Ephyra C ABI adapters compile and run
the exact same implementation.

---

## Proof Scope vs. Non-Goals

| Subsystem | What Lean 4 + Differential Oracle Proves | What Remains Outside Lean 4 |
|---|---|---|
| State/Binding Shadow & PSO Memo (`R-VERIF-11`) | Unbounded trace refinement (`skip => state == serial`), invalidation completeness across pass reopen / UP draw / chunk cuts, dirty-mask coverage | Concrete Metal `MTL4RenderPipelineState` compilation, shader ABI bytes, pixel output |
| Pass Elision & TBDR DAG (`R-VERIF-12`) | Unbounded pass-graph memory refinement, `DontCare` deadness soundness, RAW/WAR/WAW barrier & hoist order preservation | Tile-memory hardware implementation, Metal driver barrier lowering, MSAA resolve pixels |
| Resource Lifetime & Slot Tables (`R-VERIF-13`) | Unbounded `Nat` waterline UAF freedom, dual-waterline monotonicity, `(slot, gen)` ABA safety without wrap | Weak-memory atomic ordering, OS allocator/VM faults, Metal residency-set driver internals |
| Query Lifecycle & Stall-Kick (`R-VERIF-14`) | Unbounded `NoEarlyResult`, sample conservation, reset/supersede invalidation, flush-coverage safety | Weak-fair liveness (`FlushProgress` stays in TLC), GPU visibility-buffer counters |
| Wire V2 Validator (`R-VERIF-15`) | Arbitrary-length buffer bounds/alignment/overflow soundness and pre-effect rejection | Cross-process Wine shared-memory mapping integrity, hardware fault recovery |
| Shader Cache Axes & Bank/FFP Policy (`R-VERIF-16`) | Sampler-axis mask containment/disjointness, 11-bank Metal slot bijection & stale-upload safety, backend key injectivity, `ps_3_0+` FFP fog gate | Full AIR/MSL codegen, AGX register pressure (`dxmt9-shader-agx-audit`), GPU shader execution |

---

## Promotion & Regression Graduation Workflow

1. **Before promoting a stateful optimization** in any `R-VERIF-10`–`16`
   subsystem:
   - Update or add the corresponding Lean 4 theorem and rebuild with
     `-DwarningAsError=true` and core-only `#print axioms` audit.
   - Run the C++ differential property test against the executable Lean oracle.
   - Run the matching Ephyra PBT / workload-guided hunt target (`tests/ephyra/`)
     to attempt falsification under adversarial sequences.
   - Re-verify the matching TLA+ safety/liveness/negative-control configs
     (`scripts/check/verify_tla.sh`) when concurrency or fairness is affected.
   - Run downstream Metal GPU oracle tests (`dxmt9-direct-wire-metal-oracle-spec`,
     `dxmt9-pass-lowering-differential-oracle-spec`, etc.) before wild runs.
2. **When a wild run or Ephyra campaign finds a defect**:
   - Reduce the trace into the earliest deterministic layer (Lean/C++
     differential spec first, then native property test, then GPU oracle).
   - Graduate the minimized seed into a permanent Cargo-free `tests/native/`
     regression (`R-VERIF-8.5`, `R-VERIF-17.1`).
