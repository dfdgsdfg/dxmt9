---
domain: root
workload: dxmt9 performance
title: "DXMT9 Performance Model"
type: root-overview
status: current
updated: 2026-12-16
source: docs/performance/index.md; docs/performance/baselines/index.md; docs/performance/shader-codegen/index.md
related: docs/performance/log.md; specs/architecture/spec.md; specs/backend/spec.md
---

# DXMT9 Performance Model

> Root navigation: [index](index.md). Shared log: [log](log.md).

Scope:

- macOS 26+ Apple Silicon Wine D3D9 path using PE `d3d9.dll`, PE
  `winemetal_dxmt9.dll`, and unix `winemetal_dxmt9.so`.
- Unified Metal 4 DirectWireEncode architecture: PE state shadow + dirty-delta
  recording into persistent shared command/upload/query rings, zero-copy UMA
  rings with dense device-local resource IDs, single-pass DirectWire Metal 4
  encoding (`MTL4CommandQueue`, `MTL4CommandBuffer`, `MTL4RenderCommandEncoder`,
  `MTL4ArgumentTable`, `MTL4Compiler`, rolling `.delta.0..3` `MTL4Archive`,
  static/transient split `MTLResidencySet`), and direct AIR / MSL shader
  compilation.

## Pipeline Stages & Primary Bottleneck Axes

| Stage | Owner | Primary cost / bottleneck class |
|---|---|---|
| PE D3D9 recording | `src/d3d9/pe/` | Game CPU + PE COM validation, dirty-delta filtering, inline constant/packet emission into `SharedCommandRing`, `SharedUploadRing` / UMA staging |
| Unix ingress & SPSC queue | `src/d3d9/provider/` | Sealed producer slab adoption or private copy, dense handle lookup, conditional doorbell wakeup |
| Metal 4 DirectWire encode | `src/dxmt9/metal/` | Render-pass / TBDR pass-fusion & barrier planning, `MTL4ArgumentTable` binding, dynamic constant/vertex ring allocation, PSO/DSS cache lookup |
| Shader & PSO compilation | `src/dxmt9/shader/` | D3DBC → SSA IR → Direct AIR / MSL translation, `MTL4Compiler` async compilation, `.delta.0..3` `MTL4Archive` warm reuse |
| GPU execution & Present | `src/dxmt9/present/` | Apple Silicon TBDR load/store/memoryless traffic, shader ALU/bandwidth, `CAMetalLayer` drawable acquire and frame-latency pacing |

The [direct Metal comparison](../research/metal-direct-translation-opportunities.md)
shows the saved CoP Day results by scene, distinguishes attachment activity
from GPU time and documents the pass counters added after those runs.
The [follow-up measurements](baselines/baselines-pass-planning-20261216.md)
locate the CoP producer delay before the first recorded command, quantify
the small lead available from earlier query publication and separate
pass planning CPU costs from game FPS.

## Qualification Rules

- Performance claims require observer-OFF runs under matched build/cache/scene
  conditions (`agents/rules/verification_rendering.rules.md`,
  `agents/rules/trace_perfetto.rules.md`).
- S.T.A.L.K.E.R. CoP benchmark runs default to unrestricted engine threads and
  unmodified preset `snd_targets` (32 voices) with OpenAL Soft (`wasapi`,
  `[eax] enable = false`), with visual screenshot verification of cold and
  warm runs.
- Historical reference baselines live in [baselines](baselines/index.md), and
  AGX shader codegen analyses live in [shader-codegen](shader-codegen/index.md).
