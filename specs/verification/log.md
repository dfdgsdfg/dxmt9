---
type: "Spec Log"
title: "Verification Log"
description: "Domain-level maintenance history for Verification specs."
tags: [specs, log, verification]
---

# Verification Log

Domain-level maintenance history for `verification/` specs. Keep current implementation and evidence status in [gap](gap.md), and use this log for structural edits, migrations, and older detail that should not stay in the current overview.

## 2026-12-14

- Retired dead `DrawableToken.tla` / `DrawableToken.cfg` alongside `PresentDrawableToken`, `dxmt9_drawable_token_state.hpp`, and `drawable_token_spec.cpp` (syncing `tests/ephyra/present_wsi_tokens_abi.{h,cpp}`, `MANIFEST.toml`, and `R-VERIF-3.6`); synced exact inventory counts across `specs/` and `README.md` to **86 safety + 4 progress + 225 counterexamples = 315 configurations**.

## 2026-12-13

- Added [`PeHotPathDietAndInlineBind.tla`](tla/PeHotPathDietAndInlineBind.tla) (+ 3 negative-control counterexamples: `stale-category-mask`, `uma-drops-high-dirty`, `skip-vtable-or-ref-zero`) modeling the 1-word `PeHotStateShadow::pendingCategoryMask_` cold-category summary, single-scan `PeConstDirtySummary` + batch UMA dirty-bit clear preserving high registers `>= boundMaxConstF`, and vtable-guarded `PeHotChildHeader` inline bind / non-virtual COM refcount transitions; synced exact inventory counts across `specs/` and `README.md` to **87 safety + 4 progress + 225 counterexamples = 316 configurations**.
- Added [`ReplayWaterlineAndNoSharedPtr.tla`](tla/ReplayWaterlineAndNoSharedPtr.tla) (+ 3 negative-control counterexamples: `out-of-order-overtake`, `release-before-mark`, `reclaim-during-replay`) modeling the lock-free monotonic `ReplayWaterlineTracker` / `ReplayTokenGuard` replacing `std::shared_ptr<void>` `replayResidency` across `BufferRenameRingEntry`, `ChunkBufferBindingSnapshot`, `DirectBufferUploadCopy`, `DirectBufferUploadOverride`, and `HandleArena` destroy-reclaim; synced exact inventory counts across `specs/` and `README.md` to **86 safety + 4 progress + 222 counterexamples = 312 configurations**.
- Added [`PackedSuballocTrimAndUploadCursor.tla`](tla/PackedSuballocTrimAndUploadCursor.tla) (+ 4 negative-control counterexamples: `stamp-ignores-suboffset`, `trim-active-or-direct-ring`, `nondeferred-overtakes-deferred`, `partial-patch-skip-wait`) covering single-page packed direct-ring suballocation (`SuballocateFromOnePage` with `subOffset`-scoped GPU stamping), tail-only `renameRing` TTL trim (exempting active/live/direct-ring slots), `SharedUploadRing` 64-bit monotonic cursor + `SharedUploadRingConsumerTracker` ordering, and large `D3DPOOL_MANAGED` small partial-lock GPU patch coherence drain; synced exact inventory counts across `specs/` and `README.md` to **85 safety + 4 progress + 219 counterexamples = 308 configurations**.
- Extended [`UmaConstRingDirectBind.tla`](tla/UmaConstRingDirectBind.tla) with `UmaFlat` (`kUmaFlatBank`) <-> `UmaLive` <-> `ShadowSync` transitions, static flat-slice promotion, and `UmaConstRingDirectBind.skip_flat_mat_on_bank.counterexample.cfg` proving that switching from an indexed-float `UmaFlat` slice to a per-bank `UmaLive` write must materialize `UmaFlat` first; synced exact inventory counts across `specs/` to **84 safety + 4 progress + 215 counterexamples = 303 configurations**.
- Added [`PeConstCutAndEventStallKick.tla`](tla/PeConstCutAndEventStallKick.tla) (+ 2 counterexamples: `cut_drops_high_dirty`, `matrix_opcode_undercut`) and [`UmaConstRingDirectBind.tla`](tla/UmaConstRingDirectBind.tla) (+ 3 counterexamples: `reclaim_before_gpu_complete`, `partial_inline_without_sync`, `release_past_live_bank`) covering PE `maxConstF` partial-range constant cut, adaptive `D3DQUERYTYPE_EVENT` stall-kick, and 1-hop Zero-Copy UMA constant ring direct GPU binding with static-bank `UmaLive <-> ShadowSync` promotion, syncing exact inventory counts to **84 safety + 4 progress + 214 counterexamples = 302 configurations** (accounting for Phase 0's `SelectiveFp16AndAirDynamicBankSwitch` -> `AirDynamicBankSwitch` reduction).
- Extended [`RenderPassLoadAndMemoryless.tla`](tla/RenderPassLoadAndMemoryless.tla) with `AllowPartialFullscreenOverwrite` + `fullscreenOpaqueMask` + `partial-overwrite-dontcare.counterexample.cfg` proving that `MTLLoadActionDontCare` on opaque fullscreen quad overwrites preserves `ObservedMatchesReference` while partial/blended draws violate it, and synced exact inventory counts across `specs/` to **82 safety + 4 progress + 211 counterexamples = 297 configurations**.
- Extended [`LiveSubpassTileRewriteAndHoistExecution.tla`](tla/LiveSubpassTileRewriteAndHoistExecution.tla) with `EnforceUploadFreeIslandBoundary` / `NoUploadCrossingIslandFault` + `upload_crossing_island.counterexample.cfg` for per-island upload-free pass partitioning (`!hasUploadInRange` + `UploadCommit` `nextSegmentStart` advancement), updated [`DirectDynamicSlabRingAndConstBuckets.tla`](tla/DirectDynamicSlabRingAndConstBuckets.tla) for the size-scaled 4/8/16-slab direct dynamic ring, and synced exact inventory counts across `specs/` to **82 safety + 4 progress + 210 counterexamples = 296 configurations**.

## 2026-12-12

- Added [`DirectAirDefaultPromotionAndTileInput.tla`](tla/DirectAirDefaultPromotionAndTileInput.tla) plus 3 counterexamples (`omit_air_backend_key`, `wrong_tile_logical_slot`, `skip_msl_fallback`) and synced exact inventory counts across `specs/` to **82 safety + 4 progress + 209 counterexamples = 295 configurations**.
- Added [`SpscQueuePagedArenaAndCommitOptsPool.tla`](tla/SpscQueuePagedArenaAndCommitOptsPool.tla) plus 3 counterexamples (`spsc_lost_wakeup`, `paged_arena_publish_before_init`, `commit_opts_reuse_while_inflight`) and synced exact inventory counts across `specs/` to **81 safety + 4 progress + 206 counterexamples = 291 configurations**.
- Added [`ZeroCopyManagedUmaAndLockSplit.tla`](tla/ZeroCopyManagedUmaAndLockSplit.tla) plus 3 counterexamples (`managed_write_while_inflight`, `heap_reclaim_lock_inversion`, `nooverwrite_missing_rotate_epoch`) and synced exact inventory counts across `specs/` to **80 safety + 4 progress + 203 counterexamples = 287 configurations**.
- Added [`EncodeInitResidencyAndCompletionPool.tla`](tla/EncodeInitResidencyAndCompletionPool.tla) plus 3 counterexamples (`gpu_zero_init_without_barrier`, `residency_lock_order_inversion`, `pooled_cb_reuse_before_release`) and synced exact inventory counts across `specs/` to **79 safety + 4 progress + 200 counterexamples = 283 configurations**.

## 2026-07-08

- Added this domain log as the maintenance history companion for the domain specs.
