import Dxmt9Rings

/-!
# Core-Only Axiom Audit (R-VERIF-10.2)

`scripts/check/verify_lean_rings.sh` runs `lake env lean Dxmt9Rings/AxiomAudit.lean`
and rejects any output containing `sorryAx` or any axiom outside Lean's core set
(`propext`, `Classical.choice`, `Quot.sound`).
-/

-- R-VERIF-10.3: Shared Command Ring
#print axioms Dxmt9Rings.CommandRing.inv_init
#print axioms Dxmt9Rings.CommandRing.fifo_refinement
#print axioms Dxmt9Rings.CommandRing.retired_refines_observed
#print axioms Dxmt9Rings.CommandRing.slot_reuse_before_gpu_retirement_witness
#print axioms Dxmt9Rings.CommandRing.failstop_absorbing_publish
#print axioms Dxmt9Rings.CommandRing.failstop_absorbing_adopt
#print axioms Dxmt9Rings.CommandRing.no_overwrite_live_slot
#print axioms Dxmt9Rings.CommandRing.inv_preserved_publish
#print axioms Dxmt9Rings.CommandRing.inv_preserved_adopt
#print axioms Dxmt9Rings.CommandRing.inv_preserved_finish
#print axioms Dxmt9Rings.CommandRing.inv_preserved_flush
#print axioms Dxmt9Rings.CommandRing.inv_preserved_ack
#print axioms Dxmt9Rings.CommandRing.inv_preserved_failstop
#print axioms Dxmt9Rings.CommandRing.canPublishSharedCommandSlot_iff_pePublish_ready
#print axioms Dxmt9Rings.CommandRing.stepPrefixGpuIdleStreak_bounded
#print axioms Dxmt9Rings.CommandRing.stepPrefixGpuIdleStreak_resets_when_gpu_busy
#print axioms Dxmt9Rings.CommandRing.stepPrefixGpuIdleStreak_saturates_when_cpu_bound
#print axioms Dxmt9Rings.CommandRing.shouldPublishCommandPrefix_suppressed_when_cpu_bound
#print axioms Dxmt9Rings.CommandRing.shouldPublishCommandPrefix_requires_exact_prefix_and_idle
#print axioms Dxmt9Rings.CommandRing.deferredCbWaitTimeoutMs_strict_hierarchy
#print axioms Dxmt9Rings.CommandRing.classifyDeferredCbPostChunkActionCode_query_cap_forces_flush
#print axioms Dxmt9Rings.CommandRing.classifyDeferredCbPostChunkActionCode_open_pass_never_early_kicks
#print axioms Dxmt9Rings.CommandRing.stepSpinMissStreak_bounded
#print axioms Dxmt9Rings.CommandRing.stepSpinMissStreak_resets_on_hit
#print axioms Dxmt9Rings.CommandRing.sharedRingSpinWindowUs_zero_when_backed_off
#print axioms Dxmt9Rings.CommandRing.sharedRingSpinWindowUs_bounded

-- R-VERIF-10.4: Shared Upload Ring
#print axioms Dxmt9Rings.UploadRing.tryAllocate_sound
#print axioms Dxmt9Rings.UploadRing.live_intervals_disjoint
#print axioms Dxmt9Rings.UploadRing.tryAllocateCached_refines
#print axioms Dxmt9Rings.UploadRing.tracker_note_monotone
#print axioms Dxmt9Rings.UploadRing.tracker_nonDeferred_monotone
#print axioms Dxmt9Rings.UploadRing.tracker_deferred_monotone
#print axioms Dxmt9Rings.UploadRing.tracker_no_advance_past_deferred
#print axioms Dxmt9Rings.UploadRing.tracker_catchup_when_drained
#print axioms Dxmt9Rings.UploadRing.trackerInv_init
#print axioms Dxmt9Rings.UploadRing.trackerRefines_init
#print axioms Dxmt9Rings.UploadRing.trackerRefines_preserved_note
#print axioms Dxmt9Rings.UploadRing.trackerInv_preserved_note
#print axioms Dxmt9Rings.UploadRing.noteDeferred_le_noted_noop
#print axioms Dxmt9Rings.UploadRing.trackerRefines_preserved_note_or_renote
#print axioms Dxmt9Rings.UploadRing.trackerInv_preserved_note_or_renote
#print axioms Dxmt9Rings.UploadRing.trackerRefines_preserved_nonDeferred
#print axioms Dxmt9Rings.UploadRing.trackerInv_preserved_nonDeferred
#print axioms Dxmt9Rings.UploadRing.trackerRefines_preserved_deferred
#print axioms Dxmt9Rings.UploadRing.trackerInv_preserved_deferred
#print axioms Dxmt9Rings.UploadRing.out_of_order_completeDeferred_overtakes
#print axioms Dxmt9Rings.UploadRing.tryReserveMonotonic_sound

-- R-VERIF-10.5: UMA Constant & UP Ring
#print axioms Dxmt9Rings.UmaConstRing.umaAlloc_aligned_waterline_safe
#print axioms Dxmt9Rings.UmaConstRing.umaUpLayout_aligned
#print axioms Dxmt9Rings.UmaConstRing.umaUpLive_sound
#print axioms Dxmt9Rings.UmaConstRing.vs_bank_partition_complete
#print axioms Dxmt9Rings.UmaConstRing.ps_bank_partition_complete
#print axioms Dxmt9Rings.UmaConstRing.vs_banks_pairwise_disjoint
#print axioms Dxmt9Rings.UmaConstRing.ps_banks_pairwise_disjoint
#print axioms Dxmt9Rings.UmaConstRing.static_bank_promotion_bounds_pin
#print axioms Dxmt9Rings.UmaConstRing.umaUpFitsFlat_eq_umaUpFits
#print axioms Dxmt9Rings.UmaConstRing.umaUpLiveFlat_eq_umaUpLive

-- R-VERIF-10.6: Metal Backend Shared Bump Ring Policy
#print axioms Dxmt9Rings.BumpRingPolicy.alignUpPow2Checked_ge
#print axioms Dxmt9Rings.BumpRingPolicy.alignUpPow2Checked_dvd
#print axioms Dxmt9Rings.BumpRingPolicy.alignUpPow2Checked_min
#print axioms Dxmt9Rings.BumpRingPolicy.findFreeAlignedOffset_sound
#print axioms Dxmt9Rings.BumpRingPolicy.findFreeAlignedOffset_minimal
#print axioms Dxmt9Rings.BumpRingPolicy.findFreeAlignedOffset_complete
#print axioms Dxmt9Rings.BumpRingPolicy.computeNextRingSegmentCapacity_ge_tail
#print axioms Dxmt9Rings.BumpRingPolicy.computeNextRingSegmentCapacity_le_cap
#print axioms Dxmt9Rings.BumpRingPolicy.computeNextRingSegmentCapacityFlat_eq
#print axioms Dxmt9Rings.BumpRingPolicy.shouldPoolCompletedRingSegment_oversized_false
#print axioms Dxmt9Rings.BumpRingPolicy.shouldPoolCompletedRingSegment_full_pool_false
#print axioms Dxmt9Rings.BumpRingPolicy.isPooledSegmentExpired_iff
#print axioms Dxmt9Rings.BumpRingPolicy.noteReusedSlice_len_le
#print axioms Dxmt9Rings.BumpRingPolicy.noteReusedSlice_preserves_old
#print axioms Dxmt9Rings.BumpRingPolicy.noteReusedSlice_covers_new
#print axioms Dxmt9Rings.BumpRingPolicy.spanOverlapsFlat_eq_spanOverlaps

-- R-VERIF-10.7: Dynamic Buffer Rename & Packed Direct Ring
#print axioms Dxmt9Rings.RenameRing.selectDiscardRenameSlot_safe
#print axioms Dxmt9Rings.RenameRing.canCoalesceStagedRange_discard_false
#print axioms Dxmt9Rings.RenameRing.canCoalesceStagedRangeFlat_eq
#print axioms Dxmt9Rings.RenameRing.requiresChunkSeal_nooverwrite_false
#print axioms Dxmt9Rings.RenameRing.computePackedDirectRingLayout_valid
#print axioms Dxmt9Rings.RenameRing.preferredDirectRingSlabs_bounds
#print axioms Dxmt9Rings.RenameRing.planDirectRing_valid
#print axioms Dxmt9Rings.RenameRing.computeRenameRingTrimCount_safe
#print axioms Dxmt9Rings.RenameRing.isDirectRingRetiredSlab_safe
#print axioms Dxmt9Rings.RenameRing.planManagedUmaLockActionCode_eq
#print axioms Dxmt9Rings.RenameRing.planManagedUmaLockAction_writable_directMap_requires_no_pending
#print axioms Dxmt9Rings.RenameRing.planManagedUmaLockAction_readonly_directMap_safe
#print axioms Dxmt9Rings.RenameRing.planManagedUmaLockAction_partialPatch_bounds
#print axioms Dxmt9Rings.RenameRing.planManagedUmaLockAction_chained_no_drain
#print axioms Dxmt9Rings.RenameRing.canDeferManagedLockRingIngest_never_readonly_or_empty
#print axioms Dxmt9Rings.RenameRing.canDeferManagedLockRingIngest_selects_partialPatch_when_unIngested
#print axioms Dxmt9Rings.RenameRing.shouldFlushOrderedManagedPatchBeforeSlot_strict_order
