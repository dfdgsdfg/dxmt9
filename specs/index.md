---
type: "Spec Index"
title: "Specifications Index"
description: "Entry point for durable dxmt9 specifications."
tags: [specs, index]
---

# Specifications Index

This is the entry point for durable dxmt9 specifications. Use [README](README.md)
for terminology and reading guidance, [gap](gap.md) for implementation/evidence
status, and [log](log.md) for spec-tree maintenance history.

## Root Documents

- [README](README.md) - terminology, architecture mapping, and reading guidance.
- [Gap index](gap.md) - root rollup for domain-owned implementation and evidence gaps.
- [D3D9 API coverage inventory](d3d9/gap_d3d9.md) - per-item D3D9 API coverage.
- [Wine-test gap inventory](tests/gap_d3d9_wine_test.md) - Wine D3D9 conformance coverage.
- [Spec log](log.md) - root spec-tree maintenance history.

## Gap Documents

- [architecture/gap](architecture/gap.md) - architecture, DOD, copy-policy, and concurrency acceptance.
- [d3d9/gap](d3d9/gap.md) - frontend COM/API, state, resources, queries, and WSI-facing gaps.
- [d3d9/recorder/gap](d3d9/recorder/gap.md) - PE recorder state, transaction, identity, and observer gaps.
- [backend/gap](backend/gap.md) - Metal 4 backend, DirectWireEncode, command queue, resources, and encoder lifecycle (plus subtopic gaps in [direct-wire-encode](backend/direct-wire-encode/gap.md), [pass-lowering](backend/pass-lowering/gap.md), [metal4](backend/metal4/gap.md), [memory-lifetime](backend/memory-lifetime/gap.md), [frame-interpolation](backend/frame-interpolation/gap.md)).
- [configuration/gap](configuration/gap.md) - runtime configuration parser, precedence, per-app profiles, and diagnostic log/cache contracts.
- [deploy/gap](deploy/gap.md) - Wine PE / winemetal deployment.
- [tracing/gap](tracing/gap.md) - engine-integrated Perfetto, correlated performance traces, REA probes, and observer qualification.
- [verification/gap](verification/gap.md) - meta-verification, proof-binding, and `R-VERIF-41` infrastructure shortfalls (domain-owned formal contracts live in their owning `specs/<domain>/` specs).
- [tests/gap](tests/gap.md) - test corpus, Wine conformance, and unit-first DoD gaps.
- [experiments/gap](experiments/gap.md) - wild integration experiment coverage.
- [benchmarks/gap](benchmarks/gap.md) - benchmark harness, workloads, and regression-policy gaps.
- [d3d8/gap](d3d8/gap.md) - D3D8 shim gaps.
- [d3d7/gap](d3d7/gap.md) - D3D7 / DirectDraw shim gaps.
- [winemetal/gap](winemetal/gap.md) - Wine PE / unix bridge, runtime qualification, and cross-process surface compatibility gaps.

## Domain Logs

- [architecture/log](architecture/log.md) - architecture spec maintenance history.
- [backend/log](backend/log.md) - backend spec maintenance history.
- [benchmarks/log](benchmarks/log.md) - benchmark spec maintenance history.
- [configuration/log](configuration/log.md) - configuration spec maintenance history.
- [d3d7/log](d3d7/log.md) - D3D7 / DirectDraw spec maintenance history.
- [d3d8/log](d3d8/log.md) - D3D8 spec maintenance history.
- [d3d9/log](d3d9/log.md) - D3D9 frontend spec maintenance history.
- [deploy/log](deploy/log.md) - deployment spec maintenance history.
- [experiments/log](experiments/log.md) - experiment spec maintenance history.
- [tests/log](tests/log.md) - test and conformance spec maintenance history.
- [tracing/log](tracing/log.md) - tracing spec maintenance history.
- [verification/log](verification/log.md) - verification spec maintenance history.
- [winemetal/log](winemetal/log.md) - winemetal spec maintenance history.

## Topics

- architecture: [requirements](architecture/requirements.md), [spec](architecture/spec.md) - project architecture and DOD contracts.
- backend: [requirements](backend/requirements.md), [spec](backend/spec.md) - Metal 4 DirectWireEncode backend contracts.
- backend/direct-wire-encode: [requirements](backend/direct-wire-encode/requirements.md), [spec](backend/direct-wire-encode/spec.md), [gap](backend/direct-wire-encode/gap.md) - DirectWireEncode over three-ring lock-free shared transport (`R-BACK-45.1`–`45.18`).
- backend/pass-lowering: [requirements](backend/pass-lowering/requirements.md), [spec](backend/pass-lowering/spec.md), [gap](backend/pass-lowering/gap.md) - `Conservative` vs `TBDR` dual pass lowering over the single Metal 4 backend (`R-BACK-46.1`–`46.9`).
- backend/present: [spec](backend/present/spec.md) - presentation modes (`VSync`, `Sync`, `Async Unsynced`, `Fast Sync` / `Async+DSync`), orthogonal deadline/JIT/clock schedulers, and 4-layer presenter architecture (`R-BACK-6.1`–`6.18`, `F-BACK-6.1`–`6.3`).
- backend/metal4: [requirements](backend/metal4/requirements.md), [spec](backend/metal4/spec.md), [gap](backend/metal4/gap.md) - Metal 4 sole GPU runtime: allocators, argument tables, split residency sets, untracked explicit barriers, and compiler/archive concurrency (`R-BACK-47.1`–`47.9`).
- backend/memory-lifetime: [requirements](backend/memory-lifetime/requirements.md), [spec](backend/memory-lifetime/spec.md), [gap](backend/memory-lifetime/gap.md) - Apple Silicon shared UMA rings, sub-allocation dynamic rename, dense device-local IDs, and lock-free sequence-ID lifetime (`R-BACK-48.1`–`48.9`).
- backend/surface-ops: [requirements](backend/surface-ops/requirements.md), [spec](backend/surface-ops/spec.md) - backend surface copy, fill, scale, and readback semantics (`R-BACK-9.*`).
- backend/lock-scope: [requirements](backend/lock-scope/requirements.md), [spec](backend/lock-scope/spec.md) - bounded synchronization refinement for range upload, captured stamps, and immutable preparation (`R-BACK-SYNC-1`–`5`).
- backend/frame-interpolation: [requirements](backend/frame-interpolation/requirements.md), [spec](backend/frame-interpolation/spec.md), [gap](backend/frame-interpolation/gap.md) - opt-in `PrevAnchor` ring pinning, half-refresh JIT pacing, dual-tick cadence, and planned Optical Flow + `MTL4FXFrameInterpolator` pipeline (`R-BACK-6.19`–`6.21`).
- benchmarks: [requirements](benchmarks/requirements.md), [spec](benchmarks/spec.md) - [comparison eligibility](benchmarks/spec.md#comparison-eligibility), workload provenance, regression policy and counter scope.
- configuration: [requirements](configuration/requirements.md), [spec](configuration/spec.md), [gap](configuration/gap.md) - runtime configuration file (`dxmt9.conf`), `DXMT9_CONFIG`, precedence, per-app profiles, POD cold bridge, and log/cache interfaces (`R-CFG-*`).
- d3d7: [requirements](d3d7/requirements.md), [spec](d3d7/spec.md) - D3D7 / DirectDraw shim contracts.
- d3d8: [requirements](d3d8/requirements.md), [spec](d3d8/spec.md) - D3D8 shim contracts.
- d3d9: [requirements](d3d9/requirements.md), [spec](d3d9/spec.md) - D3D9 frontend contracts.
- d3d9/caps: [requirements](d3d9/caps/requirements.md), [spec](d3d9/caps/spec.md) - D3D9 capability reporting (`R-CAPS-*`).
- d3d9/formats: [requirements](d3d9/formats/requirements.md), [spec](d3d9/formats/spec.md) - D3D9 format support and mapping tables (`R-FORMAT-*`).
- d3d9/queries: [requirements](d3d9/queries/requirements.md), [spec](d3d9/queries/spec.md) - query lifecycle, publication fences, and read-mostly polling.
- d3d9/recorder: [requirements](d3d9/recorder/requirements.md), [spec](d3d9/recorder/spec.md), [gap](d3d9/recorder/gap.md) - PE recorder state algebra and transaction contract.
- d3d9/shader: [requirements](d3d9/shader/requirements.md), [spec](d3d9/shader/spec.md) - D3D9 bytecode decoding, ShaderIR, precision inference, and translation.
- d3d9/shader/ir-air: [spec](d3d9/shader/ir-air/spec.md) - typed SSA ShaderIR and clean-room Direct AIR / `.metallib` backend (`R-CORE-SHADER-9.*`–`11.*`).
- d3d9/shader/d3dbc-validator: [spec](d3d9/shader/d3dbc-validator/spec.md) - tight-coupled D3DBC reflection and certified `translateD3DBytecodeToShaderIR` / `lowerD3dbcToSsaIr` validation (`F-SHADER-5.1`–`5.4`).
- d3d9/shader/msl-validator: [spec](d3d9/shader/msl-validator/spec.md) - certified translation validation for `optimizeSsaIr`, `lowerRuntimeAbi`, and `tryEmitRuntimeMsl` (`F-SHADER-4.1`–`4.4`).
- d3d9/shader/batch-gate: [spec](d3d9/shader/batch-gate/spec.md) - offline real-world D3DBC batch verification gate (`R-CORE-SHADER-12.*`).
- d3d9/shader/unified-ir: [spec](d3d9/shader/unified-ir/spec.md) - unified `IrModule` runtime absorption and dual MSL/AIR backends (`R-CORE-SHADER-13.*`).
- d3d9/wsi: [requirements](d3d9/wsi/requirements.md), [spec](d3d9/wsi/spec.md) - window system integration, ExtEscape/layer binding, and presenter pacing.
- deploy: [requirements](deploy/requirements.md), [spec](deploy/spec.md) - Wine runtime and packaging contracts.
- experiments: [requirements](experiments/requirements.md), [spec](experiments/spec.md) - wild integration experiment policy.
- experiments/harness: [requirements](experiments/harness/requirements.md), [spec](experiments/harness/spec.md) - eight-stage evidence pipeline and artifact envelope.
- experiments/harness/audit: [requirements](experiments/harness/audit/requirements.md), [spec](experiments/harness/audit/spec.md) - retained manifest and digest audit rules.
- experiments/harness/gate: [requirements](experiments/harness/gate/requirements.md), [spec](experiments/harness/gate/spec.md) - claim/coverage comparison gates.
- experiments/harness/join: [requirements](experiments/harness/join/requirements.md), [spec](experiments/harness/join/spec.md) - external trace normalization and clock/identity joins.
- experiments/harness/probe: [requirements](experiments/harness/probe/requirements.md), [spec](experiments/harness/probe/spec.md) - bounded collector and probe lifecycles.
- experiments/harness/reduce: [requirements](experiments/harness/reduce/requirements.md), [spec](experiments/harness/reduce/spec.md) - dxmt9-owned CPU supply/wait/counter normalization.
- experiments/harness/runner: [requirements](experiments/harness/runner/requirements.md), [spec](experiments/harness/runner/spec.md) - experiment runner identity and outcome recording.
- experiments/runtime: [requirements](experiments/runtime/requirements.md), [spec](experiments/runtime/spec.md) - Wine manifest-selected runtime discovery and prefix lifecycle (`R-RT-*`).
- tests: [requirements](tests/requirements.md), [spec](tests/spec.md) - [evidence selection](tests/spec.md#evidence-selection), unit and property tests, fuzz replay, shader corpus and conformance.
- tracing: [requirements](tracing/requirements.md), [spec](tracing/spec.md), [gap](tracing/gap.md) - engine-integrated Perfetto, correlated performance traces, REA probes, and observer qualification.
- tracing/collection: [spec](tracing/collection/spec.md) - bounded producers, async drain, independent collectors, shared acquisition, snapshots, and consumers.
- tracing/clocks: [spec](tracing/clocks/spec.md) - PE QPC direct endpoint point brackets and built-in Metal GPU timing.
- tracing/external-probes: [spec](tracing/external-probes/spec.md) - external address/register probe manifest and join contract.
- tracing/artifact-retention: [spec](tracing/artifact-retention/spec.md) - bounded storage, recoverable compression, and evidence-aware cleanup.
- tracing/triggers: [spec](tracing/triggers/spec.md) - declarative capture triggers, engine AF_UNIX control plane, external xctrace windowed/attach sidecar, CLI, and built-in MCP server.
- verification: [requirements](verification/requirements.md), [spec](verification/spec.md) - meta-verification methodology, [temporal evidence](verification/spec.md#temporal-evidence), Lean 4 hygiene/reflection (`R-VERIF-17`, `21`, `22`), `R-VERIF-41` architecture, and [cost-guided search](verification/spec.md#cost-guided-search). Domain formal contracts live in their owning `specs/<domain>/` specs.
- verification/policy-screening: [spec](verification/policy-screening/spec.md) - two-track offline policy screening separating deterministic production C++ discrete structural cost (`R-VERIF-8.15`) from interval-based time-axis break-even sensitivity (`R-VERIF-8.16`).
- verification/cpp-reflection: [spec](verification/cpp-reflection/spec.md) - structured Lean 4 kernel-`Expr` C++23 reflection (`struct`/`enum class`/bounded loops/FSM `step`) and shallow concept-enforced FSM binding shells (`R-VERIF-22.5`–`22.9`).
- winemetal: [requirements](winemetal/requirements.md), [spec](winemetal/spec.md) - Wine/Metal bridge contracts.
