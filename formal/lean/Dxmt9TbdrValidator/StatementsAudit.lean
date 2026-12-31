import Dxmt9TbdrValidator

/-!
# Pinned Headline Theorem Signatures for `Dxmt9TbdrValidator` (`R-VERIF-17.4`)
-/

open Dxmt9TbdrValidator

-- ── DAG Backward Liveness Soundness ─────────────────────────────────────────

example : ∀ (tr : DagTrace),
    validateDagHintsWithReason tr = .ok () →
    dagEventsMatchRef tr = true :=
  Dxmt9TbdrValidator.validateDagHints_conforms_to_ref

example : ∀ (tr : DagTrace) (i s : Nat) (ev1 ev2 : DagEventTrace) (ts : TrackedSurfaceTrace),
    validateDagHintsWithReason tr = .ok () →
    tr.events[i]? = some ev1 →
    tr.events[i + 1]? = some ev2 →
    ev1.kind = .pass →
    (ev1.continuesInLookahead = false ∧ ev1.continuesAfterQuery = false) →
    tr.tracked.find? (fun x => x.handle == getNatAt ev1.rtHandles s 0) = some ts →
    ts.owningId = getNatAt ev1.rtOwningTex s 0 →
    ts.owningId ≠ 0 →
    getNatAt ev1.rtHandles s 0 ≠ 0 →
    hasBit ev1.claimedColorDiscardMask s = true →
    eventDirectlyReads ev2 ts.owningId 1 = false :=
  Dxmt9TbdrValidator.validateDagHints_no_discard_before_immediate_read

-- ── Pass Reordering & Coalesced Group Soundness + Serial Memory Refinement ──

example : ∀ (tr : ReorderTrace),
    validateReorderWithReason tr = .ok () →
    isValidPermutation tr.events.length tr.order = true :=
  Dxmt9TbdrValidator.validateReorder_is_permutation

example : ∀ (tr : ReorderTrace),
    validateReorderWithReason tr = .ok () →
    allInvertedPairsHazardFree tr.events tr.order = true :=
  Dxmt9TbdrValidator.validateReorder_preserves_all_hazards

example : ∀ (tr : ReorderTrace),
    validateReorderWithReason tr = .ok () →
    tr.groups.isEmpty = false →
    groupsPartitionRange tr.events.length tr.groups = true :=
  Dxmt9TbdrValidator.validateReorder_groups_partition

example : ∀ (tr : ReorderTrace),
    validateReorderWithReason tr = .ok () →
    ∀ (g : CoalescedGroupTrace), g ∈ tr.groups →
    ∀ (tailOrig : Nat) (tail : DagEventTrace),
    (groupMemberOrigs tr.order g).reverse.head? = some tailOrig →
    ((groupMemberOrigs tr.order g).map (eventAt tr.events)).reverse.head? = some tail →
    groupHasInvertedTail tr.order g.gEnd tailOrig = true →
    g.claimedColorDiscardMask = 0 ∧
    g.claimedDsDiscardMask = 0 ∧
    g.claimedDeferColorStoreMask = 0 ∧
    g.claimedDeferDsStore = false ∧
    g.claimedOpenAtChunkEnd = false :=
  Dxmt9TbdrValidator.validateReorder_groups_inverted_tail_no_discard

example : ∀ (tr : ReorderTrace),
    validateReorderWithReason tr = .ok () →
    ∀ (g : CoalescedGroupTrace), g ∈ tr.groups →
    let members := (groupMemberOrigs tr.order g).map (eventAt tr.events)
    g.claimedColorWrittenMask = members.foldl (fun acc e => acc ||| e.colorWrittenMask) 0 ∧
    g.claimedWritesStencil = members.any (fun e => e.writesStencil) :=
  Dxmt9TbdrValidator.validateReorder_groups_cover_member_writes

example : ∀ (M : ReorderSemanticModel) (e1 e2 : DagEventTrace) (m : Nat → M.Val),
    refPassesHaveHazard (refExtractPassFootprint e1) (refExtractPassFootprint e2) = false →
    execEventSem M e2 (execEventSem M e1 m) = execEventSem M e1 (execEventSem M e2 m) :=
  Dxmt9TbdrValidator.hazardFree_swap_commutes

example : ∀ (M : ReorderSemanticModel) (tr : ReorderTrace) (m : Nat → M.Val),
    validateReorderWithReason tr = .ok () →
    execListSem M (tr.order.map (eventAt tr.events)) m = execListSem M tr.events m :=
  Dxmt9TbdrValidator.validateReorder_refines_serial_mem

-- ── Subpass Fusion, PS Coords, Island Composition, Eager Fallback, Geom ─────

example : ∀ (tr : FusionTrace),
    tr.plan.eligible = true →
    validateFusionWithReason tr = .ok () →
    fusionElidesOnlyDead tr.plan = true :=
  Dxmt9TbdrValidator.validateFusion_never_elides_live_attachment

example : ∀ (tr : FusionTrace),
    tr.plan.eligible = true →
    validateFusionWithReason tr = .ok () →
    fusionNoWarOrDsAlias tr = true :=
  Dxmt9TbdrValidator.validateFusion_no_war_or_ds_alias

example : ∀ (tr : PsCoordTrace),
    validatePsCoordWithReason tr = .ok () →
    ((tr.claimed.zip (refAnalyzePsTileCoords tr)).zipIdx).all
      (fun ((c, r), _) => c.kind == .disqualified || (r.kind != .disqualified && proofEqWithin c r)) = true :=
  Dxmt9TbdrValidator.validatePsCoord_never_accepts_disqualified

example : ∀ (tr : IslandComposeTrace),
    validateIslandComposeWithReason tr = .ok () →
    tr.claimedHasInvertedTail = true →
    tr.claimedMergedDsDiscardMask = 0 :=
  Dxmt9TbdrValidator.validateIslandCompose_merged_ds_zero_on_inverted_tail

example : ∀ (tr : EagerFallbackTrace),
    validateEagerFallbackWithReason tr = .ok () →
    (tr.claimedDiscardMask, tr.claimedUndecided) = expectedEagerFallback tr :=
  Dxmt9TbdrValidator.validateEagerFallback_eq_expected

example : ∀ (tr : GeomAlignTrace),
    validateGeomAlignWithReason tr = .ok () →
    tr.claimedOpaqueOverwrite = true →
    tr.claimedCovered = true :=
  Dxmt9TbdrValidator.validateGeomAlign_opaque_requires_coverage

-- ── End-to-End D3D9 → Metal 4 TBDR Lowering Soundness ──────────────────────

example : ∀ {α : Type} (m : Mem α) (tex asp subMask s : Nat) (val : α),
    subMaskHas subMask s = false →
    memUpdateSub m tex asp subMask val tex asp s = m tex asp s :=
  @Dxmt9TbdrValidator.memUpdateSub_disjoint_preserve

example : ∀ (subs : List Nat) (consStage tex asp m1 m2 bits : Nat),
    (∀ s, subMaskHas m1 s = true → subMaskHas m2 s = false) →
    cStageMapAnySub subs (cStageMapOrSubAll subs cStageMapEmpty tex asp m1 bits) consStage tex asp m2 = false :=
  Dxmt9TbdrValidator.stageMapAnySub_disjoint_no_hazard

example : ∀ {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace) (m0 : Mem α),
    (∀ t a s, m0 t a s = evalSymVal alg (symInitMem tr.initUndef t a s)) →
    validateTbdrLoweringWithReason tr = .ok () →
    (evalMetal4With alg (collectTraceSubs tr) tr.metal4Ops m0 tr.initMemoryless).fault = none :=
  @Dxmt9TbdrValidator.validateTbdrLowering_zero_faults

example : ∀ {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace) (m0 : Mem α),
    (∀ t a s, m0 t a s = evalSymVal alg (symInitMem tr.initUndef t a s)) →
    validateTbdrLoweringWithReason tr = .ok () →
    (evalMetal4With alg (collectTraceSubs tr) tr.metal4Ops m0 tr.initMemoryless).passOpen = false :=
  @Dxmt9TbdrValidator.validateTbdrLowering_pass_closed

example : ∀ {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace) (m0 : Mem α),
    (∀ t a s, m0 t a s = evalSymVal alg (symInitMem tr.initUndef t a s)) →
    validateTbdrLoweringWithReason tr = .ok () →
    (evalMetal4With alg (collectTraceSubs tr) tr.metal4Ops m0 tr.initMemoryless).obs =
    (evalD3d9With alg (collectTraceSubs tr) tr.d3d9Ops m0).obs :=
  @Dxmt9TbdrValidator.validateTbdrLowering_obs_equiv

example : ∀ {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace) (m0 : Mem α),
    (∀ t a s, m0 t a s = evalSymVal alg (symInitMem tr.initUndef t a s)) →
    validateTbdrLoweringWithReason tr = .ok () →
    ∀ (t a s : Nat), (t, a, s) ∈ tr.liveOut →
    (evalMetal4With alg (collectTraceSubs tr) tr.metal4Ops m0 tr.initMemoryless).dramMem t a s =
    (evalD3d9With alg (collectTraceSubs tr) tr.d3d9Ops m0).mem t a s :=
  @Dxmt9TbdrValidator.validateTbdrLowering_no_live_store_elision

example : ∀ (tr : LoweringTrace),
    validateTbdrLoweringWithReason tr = .ok () →
    ∀ op ∈ tr.d3d9Ops,
      match op with
      | .draw _ rts ds _ _ _ foC foD foS _ _ _ _ _ _ fw =>
        (foC != 0 || foD || foS) →
        ∃ w, fw = some w ∧ validateFullscreenWitness w rts ds foC foD foS = true
      | _ => True :=
  Dxmt9TbdrValidator.validateTbdrLowering_fullscreen_witnesses_valid

-- ── Required Negative Controls ──────────────────────────────────────────────

example :
    let fw : FullscreenWitness := {
      psWrittenMask := 1, vsPassThroughOrPosT := true,
      rtW := 64, rtH := 64, vpW := 64, vpH := 64, isStrip := true,
      pts := [ { x := { num := 0, den := 1 }, y := { num := 0, den := 1 } },
               { x := { num := 64, den := 1 }, y := { num := 0, den := 1 } },
               { x := { num := 0, den := 1 }, y := { num := 64, den := 1 } },
               { x := { num := 64, den := 1 }, y := { num := 64, den := 1 } } ]
    }
    let tr : LoweringTrace := {
      liveOut := [(10, 0, 0), (20, 0, 0)]
      d3d9Ops := [
        .clear 1 [10, 0, 0, 0] 0 1 true 11 0 0,
        .draw 2 [20, 0, 0, 0] 0 1 false false 1 false false false false [(10, 0, 0)] false [] 0
          (some fw)
      ]
      metal4Ops := [
        .openPass [{ texId := 20, loadAct := 0, storeAct := 1 }] none [0, 255, 255, 255],
        .draw 2 1 false false 1 false false false false [(10, 0, 0)] [] false,
        .closePass [1] 0 0,
        .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 11 }]
          none [0, 255, 255, 255],
        .closePass [1] 0 0
      ]
    }
    (validateTbdrLoweringWithReason tr).isOk = false :=
  Dxmt9TbdrValidator.neg_lowering_unsound_shadow_reorder_raw

example :
    let dsPass (rt : Nat) : DagEventTrace := {
      kind := .pass, rtHandles := [rt, 0, 0, 0], rtOwningTex := [rt, 0, 0, 0],
      colorWrittenMask := 1, sampledTexIds := [], claimedValid := true,
      dsHandle := 30, dsOwningTex := 30, usesDepth := true, claimedDsDiscardMask := 2
    }
    let tr : ReorderTrace := {
      events := [dsPass 10, dsPass 20]
      order := [1, 0]
      groups := [
        { gBegin := 0, gEnd := 1, claimedValid := true, claimedColorWrittenMask := 1,
          claimedUsesDepth := true, claimedDsDiscardMask := 2 },
        { gBegin := 1, gEnd := 2, claimedValid := true, claimedColorWrittenMask := 1,
          claimedUsesDepth := true, claimedDsDiscardMask := 2 }
      ]
    }
    (validateReorderWithReason tr).isOk = false :=
  Dxmt9TbdrValidator.neg_reorder_group_inverted_tail_keeps_discard

example :
    let tr : IslandComposeTrace := {
      islandLen := 5, pos := 0, chainLen := 3, candOrig := 1, evDsDiscardMask := 2,
      order := [0, 3, 1, 2, 4], baseLiveFlags := [false], claimedLiveFlags := [false],
      claimedHasInvertedTail := false, claimedMergedDsDiscardMask := 2
    }
    (validateIslandComposeWithReason tr).isOk = false :=
  Dxmt9TbdrValidator.neg_island_non_monotonic_3stage_stale_tail

example :
    let p10 : DagEventTrace := {
      kind := .pass, rtHandles := [10, 0, 0, 0], rtOwningTex := [10, 0, 0, 0],
      colorWrittenMask := 1, sampledTexIds := [], claimedValid := true
    }
    let p20 : DagEventTrace := {
      kind := .pass, rtHandles := [20, 0, 0, 0], rtOwningTex := [20, 0, 0, 0],
      colorWrittenMask := 1, sampledTexIds := [], claimedValid := true,
      hasInPassClear := true
    }
    (validateReorderWithReason { events := [p10, p20], order := [1, 0] }).isOk = false :=
  Dxmt9TbdrValidator.neg_reorder_crosses_in_pass_clear

example :
    let tr : ReorderTrace := {
      events := [
        { kind := .pass, rtHandles := [0, 0, 0, 0], boundRtHandles := [101, 0, 0, 0],
          dsHandle := 30, dsOwningTex := 30, colorWrittenMask := 0, usesDepth := true },
        { kind := .pass, rtHandles := [0, 0, 0, 0], boundRtHandles := [102, 0, 0, 0],
          dsHandle := 30, dsOwningTex := 30, colorWrittenMask := 0, usesDepth := true }
      ]
      order := [0, 1]
      groups := [
        { gBegin := 0, gEnd := 2, claimedValid := true, claimedColorWrittenMask := 0,
          claimedUsesDepth := true }
      ]
    }
    (validateReorderWithReason tr).isOk = false :=
  Dxmt9TbdrValidator.neg_reorder_coalesces_distinct_null_rt
