---
type: "Spec Gap"
title: "Verification Gaps"
description: "Remaining proof binding and Wine qualification obligations."
tags: [specs, verification, gap]
---

# Verification Gaps

The active suite is exactly [37 safety + 4 progress + 98 negative-control
configurations](spec.md), with generated PE helper imports checked separately.
Legacy execution models are retired, not deferred promotion candidates.

| Area | Status | Evidence | Missing evidence | Requirements |
|---|---|---|---|---|
| SharedRingTransport (`SharedRingTransport.tla`) | not started | None yet; active `verify_tla.sh` inventory remains unchanged at 139 configurations until landed | Add `SharedRingTransport.tla` covering monotonic `head`/`tail`, forward-only `OP_WRAP`, `ACTIVE`/`SLEEPING` doorbell lost-wakeup freedom, stream-ordered `OP_BUFFER_REBIND` / `OP_RELEASE_OBJECT`, dual reclamation, `failStopOrLost` drain, and five negative controls | `R-VERIF-2.26`, `R-BACK-45.5`–`45.7`, `R-BACK-45.15`–`45.18`, `R-ARCH-6.24`–`6.25` |
| DirectWireEncode lifecycle/state (baseline) | implemented (bounded) | Active lifecycle safety/progress, state refinement and seven targeted negative controls | Unbounded interleavings, concrete C++ memory ordering, and shared-ring cutover binding remain outside TLC | `R-BACK-45.5`–`45.12`, `R-VERIF-1.5`–`1.6` |
| PE/WSI/query/resource/lock/tracing protocols | implemented (bounded) | Exact active [inventory](spec.md); cfg constants retain each finite domain | Native model/code binding and platform-specific limitations must remain explicit; generic queue safety does not establish a retired provider | `R-VERIF-2.1`–`2.10`, `R-VERIF-3.1`–`6.7` |
| GPU/Wine qualification | partial | [DirectWireEncode tracker](../backend/direct-wire-encode/gap.md) separates formal/native and GPU evidence | T17 Wine wild correctness and T18 observer-off matched performance are next; preserve deterministic shader/readback evidence | `R-VERIF-1.7`–`1.8`, `R-BACK-45.14` |
| Single-architecture cutover | partial | Obsolete backend specs/models/audits removed | Finish runtime owner deletion and rebind surviving shared contracts without silently restoring legacy fallback | `R-BACK-45.1`–`45.4` |
| Optional Ephyra | partial | Manifest/native regression workflow remains independent of TLC | Coverage-guided campaigns discover cases; they do not replace exhaustive protocol or GPU evidence | `R-VERIF-8.1`–`8.10` |
| Offline AGX disassembly audit | implemented (G13 shape) | Pinned `subprojects/applegpu/` (`dxmt9-applegpu-pin`), manifest parity (`dxmt9-shader-agx-manifest-check`), and live M1/Metal 4 audit (`dxmt9-shader-agx-audit`) emitting `dxmt9.agx_audit_receipt.v1` | Covers G13 compiler-emitted instruction shape only; runtime GPU pixels (`shader_runner_dxmt9`), non-G13 extensions, and Xcode counter gates remain separate layers | `R-VERIF-9.1`–`9.6`, `R-CORE-SHADER-8.12` |
