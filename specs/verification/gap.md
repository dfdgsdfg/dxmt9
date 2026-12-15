---
type: "Spec Gap"
title: "Verification Gaps"
description: "Remaining proof binding and Wine qualification obligations."
tags: [specs, verification, gap]
---

# Verification Gaps

Active proof-binding and qualification gaps against the [346-config TLA+ suite](spec.md) (`91` safety + `5` progress + `250` negative controls).

## Active Verification Gaps

| Area | Status | Remaining obligations / scope limits | Requirements |
|---|---|---|---|
| Shared-Ring, DirectWire, PE/WSI/resource/tracing TLA+ binding | implemented (bounded) | Unbounded interleavings and concrete C++ memory-order proofs remain outside finite TLC bounds; maintain native property tests and model/code binding on protocol or pass-fusion changes. | `R-VERIF-1.5`–`1.6`, `R-VERIF-2.*`–`6.*`, `R-BACK-45.*` |
| GPU/Wine multi-title qualification | partial | Broaden multi-title Wine wild correctness and matched observer-off benchmarks beyond unit/Metal 4 oracle checks (see [DirectWireEncode gap](../backend/direct-wire-encode/gap.md)). | `R-VERIF-1.7`–`1.8`, `R-BACK-45.14` |
| Discovery provenance | partial | The seeded drivers use manual LLVM feedback. The manifest audit checks seed parity and declared links but does not verify all campaign inputs or adapter registration against disk. | `R-VERIF-8.1`, `8.6`–`8.9` |
| Cost-guided search | partial | `direct_encoder_pbt` reports a combined maximum. No retained per-metric search or automated reduction is available. PE query tests check decisions without measuring END-to-publication work on paired policies. See [search protocol](spec.md#cost-guided-search). | `R-VERIF-8.10`–`8.13` |
| Offline AGX disassembly audit (`dxmt9-shader-agx-audit`) | partial | Covers G13 compiler-emitted instruction shape only; runtime GPU pixel verification (`shader_runner_dxmt9`), non-G13 GPUs, and Xcode counter gates remain separate. | `R-VERIF-9.1`–`9.6`, `R-CORE-SHADER-8.12` |
