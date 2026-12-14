---
type: "Spec Gap"
title: "Verification Gaps"
description: "Remaining proof binding and Wine qualification obligations."
tags: [specs, verification, gap]
---

# Verification Gaps

The active suite is exactly [90 safety + 4 progress + 234 negative-control
configurations = 328 total](spec.md), with generated PE helper imports checked
separately.

| Area | Status | Evidence | Missing evidence | Requirements |
|---|---|---|---|---|
| Shared-Ring & UMA transport protocols | implemented (bounded) | `SharedCommandRing`, `SharedCommandRingDoorbell`, `SharedUploadRing`, `SharedUploadRingConsumerTracker`, `UmaConstRingDirectBind`, `PackedSuballocTrimAndUploadCursor`, `DirectRingPayloadAndUploadCommit`, `ZeroCopyUmaRingAndRename`, `UmaTextureUploadAndDynamicStream`, `UmaSliceOverrideAndRingFlush`, `DenseResourceIdAndSpscQueue`, `SharedRingPresentPacingAndLazyArena`, `PeDeferredUnixRelease`, `TrackCMemoryAndPassClosure`, `ArchiveCompactionSafety` + negative controls pass in `verify_tla.sh` | Unbounded interleavings and concrete C++ memory-order proofs remain outside TLC; maintained via native property tests | `R-VERIF-2.26`, `R-BACK-45.5`–`45.7`, `R-BACK-45.15`–`45.18`, `R-ARCH-6.24`–`6.25` |
| DirectWireEncode lifecycle, pass DAG & Metal 4 fences | implemented (bounded) | `DirectWireEncodeLifecycle`, `DirectWireStateRefinement`, `DirectBindingShadowRefinement`, `ChunkPassDagRefinement`, `CrossChunkRenderGraph`, `TbdrBarrierLiveness`, `Metal4PassFenceAndVisibility`, `MultiReaderFenceAndPresentSync` + negative controls pass | Maintain model/code binding on any state/pass-fusion changes | `R-BACK-45.5`–`45.12`, `R-VERIF-1.5`–`1.6` |
| PE/WSI/query/resource/lock/tracing protocols | implemented (bounded) | Exact active [inventory](spec.md); cfg constants retain each finite domain | Native model/code binding and platform-specific limitations remain explicit | `R-VERIF-2.1`–`2.10`, `R-VERIF-3.1`–`6.7` |
| GPU/Wine qualification | partial | [DirectWireEncode tracker](../backend/direct-wire-encode/gap.md) separates formal/native, Metal 4 GPU oracle, and Wine wild evidence | Broaden multi-title Wine wild correctness and matched observer-off benchmarks | `R-VERIF-1.7`–`1.8`, `R-BACK-45.14` |
| Optional Ephyra | partial | Manifest/native regression workflow remains independent of TLC | Coverage-guided campaigns discover cases; they do not replace exhaustive protocol or GPU evidence | `R-VERIF-8.1`–`8.10` |
| Offline AGX disassembly audit | implemented (G13 shape) | Pinned `subprojects/applegpu/` (`dxmt9-applegpu-pin`), manifest parity (`dxmt9-shader-agx-manifest-check`), and live M1/Metal 4 audit (`dxmt9-shader-agx-audit`) emitting `dxmt9.agx_audit_receipt.v1` | Covers G13 compiler-emitted instruction shape only; runtime GPU pixels (`shader_runner_dxmt9`), non-G13 extensions, and Xcode counter gates remain separate layers | `R-VERIF-9.1`–`9.6`, `R-CORE-SHADER-8.12` |
