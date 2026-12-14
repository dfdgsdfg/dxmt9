---
type: "Spec Log"
title: "Architecture Log"
description: "Accepted architectural decisions for the project-wide runtime architecture."
tags: [specs, log, architecture]
---

# Architecture Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-12-09] decision | Adopt DirectWireEncode over Shared-Ring flat opcode stream

- Context: Cross-boundary Wine PE/unix dispatch overhead and intermediate `D9CCommandChunk` replay allocations capped batch throughput and complicated WoW64 pointer/lifetime bounds.
- Decision: Establish `DirectWireEncode` over a persistent Shared-Ring flat opcode stream with conditional doorbell wakeup (`R-ARCH-6.24`), stream-ordered lifecycle (`R-ARCH-6.25`), worker-sole ingress (`R-ARCH-7.8`), and low-4GB WoW64 ring partitioning as the sole execution architecture.
- Consequences: Eliminates per-draw unix bridge calls and intermediate CPU command-object allocations; requires strict TLA+ model binding and POD-only ABI invariance across PE and unix binaries.
- References: [requirements](requirements.md), [spec](spec.md)

## [2026-12-10] decision | Mandate ARM64EC and FEX readiness invariants across shared rings and bridge ABI

- Context: Future native Apple Silicon execution targets ARM64EC PE under FEX + Wine, where 64-bit host page size (`16 KiB`), `aarch64` memory ordering, and cross-arch struct layouts differ from x86/x64 Rosetta assumptions.
- Decision: Codify ARM64/ARM64EC target readiness invariants (`R-ARCH-8.1`–`8.7`) covering pointer-free POD thunks, page-size alignment, intrinsic pause guards, and cross-arch ABI parity alongside [deployment lanes](../deploy/log.md).
- Consequences: Keeps current shared-ring and bridge designs portable to ARM64EC without breaking x86/x64 ABI stability; ARM64EC compiler config and FEX runtime qualification remain open in [gap](gap.md).
- References: [spec](spec.md), [deploy log](../deploy/log.md)
