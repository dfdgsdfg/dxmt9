---
type: "Spec Log"
title: "Verification Log"
description: "Domain-level maintenance history for Verification specs."
tags: [specs, log, verification]
---

# Verification Log

Domain-level maintenance history for `verification/` specs. Keep current implementation and evidence status in [gap](gap.md), and use this log for structural edits, migrations, and older detail that should not stay in the current overview.

## 2026-12-12

- Added [`ZeroCopyManagedUmaAndLockSplit.tla`](tla/ZeroCopyManagedUmaAndLockSplit.tla) plus 3 counterexamples (`managed_write_while_inflight`, `heap_reclaim_lock_inversion`, `nooverwrite_missing_rotate_epoch`) and synced exact inventory counts across `specs/` to **80 safety + 4 progress + 203 counterexamples = 287 configurations**.
- Added [`EncodeInitResidencyAndCompletionPool.tla`](tla/EncodeInitResidencyAndCompletionPool.tla) plus 3 counterexamples (`gpu_zero_init_without_barrier`, `residency_lock_order_inversion`, `pooled_cb_reuse_before_release`) and synced exact inventory counts across `specs/` to **79 safety + 4 progress + 200 counterexamples = 283 configurations**.

## 2026-07-08

- Added this domain log as the maintenance history companion for the domain specs.
