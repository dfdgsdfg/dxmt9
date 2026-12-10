---
type: "Spec Log"
title: "Architecture Log"
description: "Domain-level maintenance history for Architecture specs."
tags: [specs, log, archicture]
---

# Architecture Log

Domain-level maintenance history for `archicture/` specs. Keep current implementation and evidence status in [gap](gap.md), and use this log for structural edits, migrations, and older detail that should not stay in the current overview.

## 2026-12-10

- Added `R-ARCH-8.1`–`8.7` in `requirements.md`, §8 (`Next-Generation Native
  ARM64 / ARM64EC Architecture`) in `spec.md`, and the corresponding tracking
  row in `gap.md` to ensure lower-level shared-ring, atomic memory-ordering,
  intrinsic-guard, bridge-ABI, WoW64, and host page-size invariants stay ready
  for ARM64EC + FEX Wine migration.

## 2026-12-09

- Migrated `specs/archicture/` (`requirements.md`, `spec.md`, `gap.md`) to
  **DirectWireEncode over Shared-Ring Flat Opcode Stream** (`R-ARCH-6.24`
  conditional doorbell / lost-wakeup freedom, `R-ARCH-6.25` stream-ordered
  lifecycle, `R-ARCH-7.8` updated ownership refinement
  `PeWriting -> RingPublished -> ConsumerCopiedLocal -> Encoding -> GPUInFlight -> Completed -> Reclaimed`,
  and WoW64 low-4GB ring + bulk-pool partitioning).
- Retired `R-ARCH-6.10`–`6.21` and `R-ARCH-7.11`–`7.28` (legacy Replay worker,
  `ChunkSlot` SoA, `DrawRunSubmission`, `OwnedRawFinalChunkSlot`,
  `ExplicitParallelCompactSoA`, partition-worker, Render-Tape batch-cut DP, and
  `UnixOwnedSourceLeaseV1` contracts) and pruned obsolete descriptions from
  `spec.md` and `gap.md`.

## 2026-07-08

- Added this domain log as the maintenance history companion for the domain specs.
