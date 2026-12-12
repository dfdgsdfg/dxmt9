---
type: "Spec Log"
title: "Architecture Log"
description: "Domain-level maintenance history for Architecture specs."
tags: [specs, log, architecture]
---

# Architecture Log

Domain-level maintenance history for `architecture/` specs. Keep current implementation and evidence status in [gap](gap.md).

## 2026-12-12

- Completed full legacy removal and domain folder refactoring across `src/d3d9/{pe,core,provider,bridge}/` and `src/dxmt9/{metal,resources,shader,present,perf,tracing,observations}/`; updated `gap.md` to reflect the unified Metal 4 DirectWireEncode + persistent shared-ring baseline.

## 2026-12-10

- Added `R-ARCH-8.1`–`8.7` in `requirements.md`, §8 (`Next-Generation Native ARM64 / ARM64EC Architecture`) in `spec.md`, and the corresponding tracking row in `gap.md` to ensure lower-level shared-ring, atomic memory-ordering, intrinsic-guard, bridge-ABI, WoW64, and host page-size invariants stay ready for ARM64EC + FEX Wine migration.

## 2026-12-09

- Migrated `specs/architecture/` (`requirements.md`, `spec.md`, `gap.md`) to **DirectWireEncode over Shared-Ring Flat Opcode Stream** (`R-ARCH-6.24` conditional doorbell / lost-wakeup freedom, `R-ARCH-6.25` stream-ordered lifecycle, `R-ARCH-7.8` ownership refinement, and WoW64 low-4GB ring + bulk-pool partitioning).

## 2026-07-08

- Added this domain log as the maintenance history companion for the domain specs.
