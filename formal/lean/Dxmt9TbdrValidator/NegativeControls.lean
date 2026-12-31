import Dxmt9TbdrValidator.DagValidator
import Dxmt9TbdrValidator.ReorderValidator
import Dxmt9TbdrValidator.FusionValidator
import Dxmt9TbdrValidator.PsCoordValidator
import Dxmt9TbdrValidator.IslandComposeValidator
import Dxmt9TbdrValidator.EagerFallbackValidator
import Dxmt9TbdrValidator.GeomAlignValidator
import Dxmt9TbdrValidator.LoweringValidator
import Dxmt9TbdrValidator.Parser

/-!
# Negative Controls (`Dxmt9TbdrValidator.NegativeControls`)

`decide`-proved refutation theorems ensuring every validator catches real
unsound mutations (16 controls: 4 per validator).
-/

namespace Dxmt9TbdrValidator

private def mkPass (rt0 : Nat) (samp : List Nat := []) : DagEventTrace :=
  { kind := .pass
    rtHandles := [rt0, 0, 0, 0]
    rtOwningTex := [rt0, 0, 0, 0]
    colorWrittenMask := 1
    sampledTexIds := samp
    claimedValid := true }

-- ── 1. DAG Backward Liveness Negative Controls (4) ──────────────────────────

private def negDagTraceLiveRead : DagTrace :=
  { tracked := [{ handle := 10, owningId := 10 }]
    events := [
      { (mkPass 10) with claimedColorDiscardMask := 1, claimedPostEventLiveColorBitset := 1 },
      mkPass 20 [10]
    ] }

theorem neg_dag_false_color_discard_on_live_read :
    (validateDagHintsWithReason negDagTraceLiveRead).isOk = false := by decide

private def negDagTraceWrongPostLive : DagTrace :=
  { tracked := [{ handle := 10, owningId := 10 }]
    events := [
      { (mkPass 10) with claimedColorDiscardMask := 0, claimedPostEventLiveColorBitset := 0 },
      mkPass 20 [10]
    ] }

theorem neg_dag_wrong_post_event_live_bitset :
    (validateDagHintsWithReason negDagTraceWrongPostLive).isOk = false := by decide

private def negDagTraceAliasedDsDiscard : DagTrace :=
  { tracked := [{ handle := 10, owningId := 10 }]
    events := [
      { (mkPass 10) with
          dsHandle := 10, dsOwningTex := 10, usesDepth := true,
          claimedColorDiscardMask := 1, claimedDsDiscardMask := 6,
          claimedPostEventLiveColorBitset := 1 },
      { kind := .clear, rtHandles := [10, 0, 0, 0], rtOwningTex := [10, 0, 0, 0],
        clearFullCoverageMask := 1 }
    ] }

theorem neg_dag_discard_aliased_attachment :
    (validateDagHintsWithReason negDagTraceAliasedDsDiscard).isOk = false := by decide

private def negDagTraceBadFlushAspects : DagTrace :=
  { tracked := [{ handle := 10, owningId := 10 }]
    events := [
      { kind := .pendingClearFlush,
        rtHandles := [10, 0, 0, 0], rtOwningTex := [10, 0, 0, 0],
        pendingClearAspects := 1,
        claimedFlushLiveAspects := 0, claimedFlushLiveColorMask := 0 },
      mkPass 20 [10]
    ] }

theorem neg_dag_wrong_pending_clear_flush_live_aspects :
    (validateDagHintsWithReason negDagTraceBadFlushAspects).isOk = false := by decide

-- ── 2. Reorder Validator Negative Controls (4) ──────────────────────────────

private def negReorderRaw : ReorderTrace :=
  { events := [mkPass 10, mkPass 20 [10]], order := [1, 0] }

theorem neg_reorder_swaps_raw_hazard :
    (validateReorderWithReason negReorderRaw).isOk = false := by decide

private def negReorderWar : ReorderTrace :=
  { events := [mkPass 20 [10], { (mkPass 10) with pendingClearAspects := 1 }], order := [1, 0] }

theorem neg_reorder_swaps_war_hazard :
    (validateReorderWithReason negReorderWar).isOk = false := by decide

private def negReorderDup : ReorderTrace :=
  { events := [mkPass 10, mkPass 20], order := [0, 0] }

theorem neg_reorder_duplicate_index :
    (validateReorderWithReason negReorderDup).isOk = false := by decide

private def negReorderBarrier : ReorderTrace :=
  { events := [mkPass 10, { kind := .barrier }, mkPass 20], order := [0, 2, 1] }

theorem neg_reorder_crosses_opaque_barrier :
    (validateReorderWithReason negReorderBarrier).isOk = false := by decide

-- ── 3. Fusion Validator Negative Controls (4) ───────────────────────────────

private def mkFusionBase (live0 : Bool) (elided : Nat) (warSamp : List Nat := []) : FusionTrace :=
  let st0 : FusionStageTrace :=
    { pass := { (mkPass 10 warSamp) with colorWrittenMask := 1 }
      rts := [{ handle := 10, owningTex := 10, width := 64, height := 64, sampleCount := 1, liveAfterConsumer := live0 },
              {}, {}, {}]
      clearAspects := 1 }
  let st1 : FusionStageTrace :=
    { pass := mkPass 20 [10]
      rts := [{ handle := 20, owningTex := 20, width := 64, height := 64, sampleCount := 1, liveAfterConsumer := true },
              {}, {}, {}]
      tileReadOwningIds := [10]
      readsOnlyPixelAligned1To1 := true }
  { stages := [st0, st1]
    plan := {
      eligible := true
      stageCount := 2
      physicalColorCount := 2
      physicalRtHandles := [10, 20]
      physicalOwningIds := [10, 20]
      physicalLiveAfterChain := [live0, true]
      logicalToPhysical := [[0, 255, 255, 255, 255, 255, 255, 255],
                            [1, 0, 255, 255, 255, 255, 255, 255]]
      tileReadLogicalSlot := [[255, 255, 255, 255], [1, 255, 255, 255]]
      tileReadCount := [0, 1]
      consumedViaTilePhysicalMask := 1
      elidedStorePhysicalMask := elided } }

theorem neg_fusion_elides_live_attachment :
    (validateFusionWithReason (mkFusionBase true 1)).isOk = false := by decide

theorem neg_fusion_war_alias_accepted :
    (validateFusionWithReason (mkFusionBase false 1 [20])).isOk = false := by decide

theorem neg_fusion_duplicate_logical_mapping :
    let b := mkFusionBase false 1
    let badPlan := { b.plan with logicalToPhysical := [[0, 255, 255, 255, 255, 255, 255, 255],
                                                       [0, 0, 255, 255, 255, 255, 255, 255]] }
    (validateFusionWithReason { b with plan := badPlan }).isOk = false := by decide

theorem neg_fusion_elides_unconsumed_attachment :
    (validateFusionWithReason (mkFusionBase false 2)).isOk = false := by decide

-- ── 4. PS Coord Validator Negative Controls (4) ─────────────────────────────

private def mkClaimedList (p0 : PsSamplerProofTrace) : List PsSamplerProofTrace :=
  p0 :: List.replicate 15 { kind := .disqualified }

private def tc0Proof : PsSamplerProofTrace :=
  { kind := .texcoordXY, tcIndex := 0 }

private def negPsCfInvalidation : PsCoordTrace :=
  { isPixelShader := true, major := 2
    insts := [
      { opcode := 1, writesFirstOp := true, dstWriteMask := 0xf,
        operands := [{ regType := 0, regIdx := 0 },
                     { regType := 3, regIdx := 0, swz0 := 0, swz1 := 1, swz2 := 2, swz3 := 3 }] },
      { opcode := 40 }, -- IF invalidates all temps
      { opcode := 66, isTexSample := true, samplerIndex := 0,
        operands := [{ regType := 0, regIdx := 1 },
                     { regType := 0, regIdx := 0, swz0 := 0, swz1 := 1, swz2 := 2, swz3 := 3 },
                     { regType := 10, regIdx := 0 }] }
    ]
    claimed := mkClaimedList tc0Proof }

theorem neg_ps_coord_accepts_after_cf_invalidation :
    (validatePsCoordWithReason negPsCfInvalidation).isOk = false := by decide

private def negPsMultiTapMismatch : PsCoordTrace :=
  { isPixelShader := true, major := 2
    insts := [
      { opcode := 66, isTexSample := true, samplerIndex := 0,
        operands := [{ regType := 0, regIdx := 1 },
                     { regType := 3, regIdx := 0, swz0 := 0, swz1 := 1, swz2 := 2, swz3 := 3 },
                     { regType := 10, regIdx := 0 }] },
      { opcode := 66, isTexSample := true, samplerIndex := 0,
        operands := [{ regType := 0, regIdx := 2 },
                     { regType := 3, regIdx := 1, swz0 := 0, swz1 := 1, swz2 := 2, swz3 := 3 },
                     { regType := 10, regIdx := 0 }] }
    ]
    claimed := mkClaimedList tc0Proof }

theorem neg_ps_coord_accepts_multitap_mismatch :
    (validatePsCoordWithReason negPsMultiTapMismatch).isOk = false := by decide

private def negPsNon2DSampler : PsCoordTrace :=
  { isPixelShader := true, major := 2
    insts := [
      { opcode := 31, dclSamplerIs2D := false,
        operands := [{ regType := 0, regIdx := 0 }, { regType := 10, regIdx := 0 }] },
      { opcode := 66, isTexSample := true, samplerIndex := 0,
        operands := [{ regType := 0, regIdx := 1 },
                     { regType := 3, regIdx := 0, swz0 := 0, swz1 := 1, swz2 := 2, swz3 := 3 },
                     { regType := 10, regIdx := 0 }] }
    ]
    claimed := mkClaimedList tc0Proof }

theorem neg_ps_coord_accepts_non_2d_sampler :
    (validatePsCoordWithReason negPsNon2DSampler).isOk = false := by decide

private def negPsBadScale : PsCoordTrace :=
  { isPixelShader := true, major := 2
    insts := [
      { opcode := 66, isTexSample := true, samplerIndex := 0,
        operands := [{ regType := 0, regIdx := 1 },
                     { regType := 3, regIdx := 0, swz0 := 0, swz1 := 1, swz2 := 2, swz3 := 3 },
                     { regType := 10, regIdx := 0 }] }
    ]
    claimed := mkClaimedList { kind := .texcoordXY, tcIndex := 0,
                               scaleU := { kind := .literal, val := { num := 2, den := 1 } } } }

theorem neg_ps_coord_rejects_wrong_affine_scale :
    (validatePsCoordWithReason negPsBadScale).isOk = false := by decide

-- ── 5. Island Compose Validator Negative Controls (4) ───────────────────────

private def negIslandWrongBlocker : IslandComposeTrace :=
  { hasPrefixQuery := true, hasUmaBank := true, hasUmaRing := false, claimedBlockerOrd := 2 }

theorem neg_island_query_priority_over_uma :
    (validateIslandComposeWithReason negIslandWrongBlocker).isOk = false := by decide

private def negIslandCarriedAfterOpen : IslandComposeTrace :=
  { passOpen := true, openedPasses := 1, hintsValid := true,
    explicitDs := 0, hintDs := 6, pendingDs := 6, claimedDs := 6 }

theorem neg_island_carried_hints_after_pass_opened :
    (validateIslandComposeWithReason negIslandCarriedAfterOpen).isOk = false := by decide

private def negIslandInvertedTailDsDiscard : IslandComposeTrace :=
  { islandLen := 3, pos := 0, chainLen := 2, candOrig := 2, evDsDiscardMask := 6,
    order := [2, 1, 0], baseLiveFlags := [false], claimedLiveFlags := [true],
    claimedHasInvertedTail := true, claimedMergedDsDiscardMask := 6 }

theorem neg_island_inverted_tail_keeps_ds_discard :
    (validateIslandComposeWithReason negIslandInvertedTailDsDiscard).isOk = false := by decide

private def negIslandInvertedTailDropsLive : IslandComposeTrace :=
  { islandLen := 3, pos := 0, chainLen := 2, candOrig := 2, evDsDiscardMask := 6,
    order := [2, 1, 0], baseLiveFlags := [false], claimedLiveFlags := [false],
    claimedHasInvertedTail := true, claimedMergedDsDiscardMask := 0 }

theorem neg_island_inverted_tail_drops_color_live :
    (validateIslandComposeWithReason negIslandInvertedTailDropsLive).isOk = false := by decide

private def negIslandNonMonotonicStaleTail : IslandComposeTrace :=
  { islandLen := 5, pos := 0, chainLen := 3, candOrig := 1, evDsDiscardMask := 2,
    order := [0, 3, 1, 2, 4], baseLiveFlags := [false], claimedLiveFlags := [false],
    claimedHasInvertedTail := false, claimedMergedDsDiscardMask := 2 }

theorem neg_island_non_monotonic_3stage_stale_tail :
    (validateIslandComposeWithReason negIslandNonMonotonicStaleTail).isOk = false := by decide

-- ── 6. Eager Fallback Validator Negative Controls (4) ───────────────────────

private def negEagerNullDsDiscard : EagerFallbackTrace :=
  { openDs := 0, steps := [3], clearSameNonNullDs := true, clearVpCovers := true,
    clearPreservesUncleared := true, clearReqAspects := 6, clearBackingAspects := 6,
    claimedDiscardMask := 6, claimedUndecided := false }

theorem neg_eager_null_ds_discards :
    (validateEagerFallbackWithReason negEagerNullDsDiscard).isOk = false := by decide

private def negEagerColorBitInDsMask : EagerFallbackTrace :=
  { openDs := 1, steps := [3], clearSameNonNullDs := true, clearVpCovers := true,
    clearPreservesUncleared := true, clearReqAspects := 7, clearBackingAspects := 7,
    claimedDiscardMask := 7, claimedUndecided := false }

theorem neg_eager_color_bit_in_ds_discard :
    (validateEagerFallbackWithReason negEagerColorBitInDsMask).isOk = false := by decide

private def negEagerQueryDecided : EagerFallbackTrace :=
  { openDs := 1, steps := [4], claimedDiscardMask := 0, claimedUndecided := false }

theorem neg_eager_query_claims_decided :
    (validateEagerFallbackWithReason negEagerQueryDecided).isOk = false := by decide

private def negEagerDrawFailUndecided : EagerFallbackTrace :=
  { openDs := 1, steps := [2, 3], clearSameNonNullDs := true, clearVpCovers := true,
    clearPreservesUncleared := true, clearReqAspects := 6, clearBackingAspects := 6,
    claimedDiscardMask := 6, claimedUndecided := false }

theorem neg_eager_draw_fail_continues_to_clear :
    (validateEagerFallbackWithReason negEagerDrawFailUndecided).isOk = false := by decide

-- ── 7. Geom Align Validator Negative Controls (4) ───────────────────────────

private def fsQuadPts : List GeomPt :=
  [ { x := { num := 0, den := 1 }, y := { num := 0, den := 1 } },
    { x := { num := 64, den := 1 }, y := { num := 0, den := 1 } },
    { x := { num := 0, den := 1 }, y := { num := 64, den := 1 } },
    { x := { num := 64, den := 1 }, y := { num := 64, den := 1 } } ]

private def negGeomAlphaWrong : GeomAlignTrace :=
  { alphaTestEnable := 1, alphaFunc := 5, claimedAlphaAlways := true,
    isTriangleStrip := true, rtWidth := 64, rtHeight := 64, cullMode := 1,
    pts := fsQuadPts, claimedCovered := true, claimedOpaqueOverwrite := true }

theorem neg_geom_alpha_non_always_accepted :
    (validateGeomAlignWithReason negGeomAlphaWrong).isOk = false := by decide

private def negGeomBlendWrong : GeomAlignTrace :=
  { blendEnable := 1, srcBlend := 5, dstBlend := 6, blendOp := 1, claimedBlendOpaque := true,
    isTriangleStrip := true, rtWidth := 64, rtHeight := 64, cullMode := 1,
    pts := fsQuadPts, claimedCovered := true, claimedOpaqueOverwrite := true }

theorem neg_geom_blend_alpha_accepted :
    (validateGeomAlignWithReason negGeomBlendWrong).isOk = false := by decide

private def negGeomBackfaceCulled : GeomAlignTrace :=
  { isTriangleStrip := true, rtWidth := 64, rtHeight := 64, cullMode := 2,
    pts := fsQuadPts, claimedCovered := true, claimedOpaqueOverwrite := true }

theorem neg_geom_culled_winding_accepted :
    (validateGeomAlignWithReason negGeomBackfaceCulled).isOk = false := by decide

private def negGeomUndersizedQuad : GeomAlignTrace :=
  { isTriangleStrip := true, rtWidth := 64, rtHeight := 64, cullMode := 1,
    pts := [ { x := { num := 0, den := 1 }, y := { num := 0, den := 1 } },
             { x := { num := 60, den := 1 }, y := { num := 0, den := 1 } },
             { x := { num := 0, den := 1 }, y := { num := 64, den := 1 } },
             { x := { num := 60, den := 1 }, y := { num := 64, den := 1 } } ],
    claimedCovered := true, claimedOpaqueOverwrite := true }

theorem neg_geom_undersized_quad_accepted :
    (validateGeomAlignWithReason negGeomUndersizedQuad).isOk = false := by decide

theorem neg_geom_concave_dart_rejected :
    expectedFullscreenCovered false 64 64 1
      [ { x := { num := 32, den := 1 }, y := { num := 32, den := 1 } },
        { x := { num := 32, den := 1 }, y := { num := 200, den := 1 } },
        { x := { num := -100, den := 1 }, y := { num := -200, den := 1 } },
        { x := { num := 32, den := 1 }, y := { num := 32, den := 1 } },
        { x := { num := 164, den := 1 }, y := { num := -200, den := 1 } },
        { x := { num := 32, den := 1 }, y := { num := 200, den := 1 } } ] = false := by decide

theorem neg_geom_inset_top_left_rejected :
    expectedFullscreenCovered true 64 64 1
      [ { x := { num := 10001, den := 20000 }, y := { num := 10001, den := 20000 } },
        { x := { num := 64, den := 1 }, y := { num := 10001, den := 20000 } },
        { x := { num := 10001, den := 20000 }, y := { num := 64, den := 1 } },
        { x := { num := 64, den := 1 }, y := { num := 64, den := 1 } } ] = false := by decide

-- ── 8. End-to-End Lowering Validator Negative Controls (13) ─────────────────

private def validFsQuadWitness (rtW rtH : Nat) (psMask : Nat) : FullscreenWitness :=
  { psWrittenMask := psMask
    vsPassThroughOrPosT := true
    rtW := rtW, rtH := rtH, vpW := rtW, vpH := rtH
    isStrip := true
    pts := [ { x := { num := 0, den := 1 }, y := { num := 0, den := 1 } },
             { x := { num := rtW, den := 1 }, y := { num := 0, den := 1 } },
             { x := { num := 0, den := 1 }, y := { num := rtH, den := 1 } },
             { x := { num := rtW, den := 1 }, y := { num := rtH, den := 1 } } ] }

private def negLowLiveStoreElision : LoweringTrace :=
  { liveOut := [(10, 0, 0)]
    d3d9Ops := [.clear 1 [10, 0, 0, 0] 0 1 true 42 0 0]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 0, clearOpId := 1, clearTag := 42 }]
        none [0, 255, 255, 255],
      .closePass [0] 0 0
    ] }

private theorem reject_via_ref (tr : LoweringTrace)
    (hRef : (validateTbdrLoweringRef tr).isOk = false) :
    (validateTbdrLoweringWithReason tr).isOk = false := by
  cases h : validateTbdrLoweringWithReason tr with
  | error _ => rfl
  | ok u =>
    cases u
    have hr := validateTbdrLowering_sound_ref tr h
    rw [hr] at hRef
    cases hRef

theorem neg_lowering_false_live_store_elision :
    (validateTbdrLoweringWithReason negLowLiveStoreElision).isOk = false :=
  reject_via_ref negLowLiveStoreElision (by decide)

private def negLowShadowReorderRaw : LoweringTrace :=
  { liveOut := [(10, 0, 0), (20, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 11 0 0,
      .draw 2 [20, 0, 0, 0] 0 1 false false 1 false false false false [(10, 0, 0)] false [] 0
        (some (validFsQuadWitness 64 64 1))
    ]
    metal4Ops := [
      .openPass [{ texId := 20, loadAct := 0, storeAct := 1 }] none [0, 255, 255, 255],
      .draw 2 1 false false 1 false false false false [(10, 0, 0)] [] false,
      .closePass [1] 0 0,
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 11 }]
        none [0, 255, 255, 255],
      .closePass [1] 0 0
    ] }

theorem neg_lowering_unsound_shadow_reorder_raw :
    (validateTbdrLoweringWithReason negLowShadowReorderRaw).isOk = false := by decide

private def negLowDontCarePartial : LoweringTrace :=
  { liveOut := [(10, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 5 0 0,
      .draw 2 [10, 0, 0, 0] 0 1 false false 0 false false false false [] false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 5 }]
        none [0, 255, 255, 255],
      .closePass [1] 0 0,
      .barrier 4 4 true,
      .openPass [{ texId := 10, loadAct := 0, storeAct := 1 }] none [0, 255, 255, 255],
      .draw 2 1 false false 0 false false false false [] [] false,
      .closePass [1] 0 0
    ] }

theorem neg_lowering_false_dontcare_load_on_partial_draw :
    (validateTbdrLoweringWithReason negLowDontCarePartial).isOk = false :=
  reject_via_ref negLowDontCarePartial (by decide)

private def negLowMissingRawBarrier : LoweringTrace :=
  { liveOut := [(10, 0, 0), (20, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 7 0 0,
      .draw 2 [20, 0, 0, 0] 0 1 false false 1 false false false false [(10, 0, 0)] false [] 0
        (some (validFsQuadWitness 64 64 1))
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 7 }]
        none [0, 255, 255, 255],
      .closePass [1] 0 0,
      .openPass [{ texId := 20, loadAct := 0, storeAct := 1 }] none [0, 255, 255, 255],
      .draw 2 1 false false 1 false false false false [(10, 0, 0)] [] false,
      .closePass [1] 0 0
    ] }

theorem neg_lowering_missing_raw_barrier :
    (validateTbdrLoweringWithReason negLowMissingRawBarrier).isOk = false := by decide

private def negLowExtSampleAlias : LoweringTrace :=
  { liveOut := [(10, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 3 0 0,
      .draw 2 [10, 0, 0, 0] 0 1 false false 1 false false false false [(10, 0, 0)] false [] 0
        (some (validFsQuadWitness 64 64 1))
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 3 }]
        none [0, 255, 255, 255],
      .draw 2 1 false false 1 false false false false [(10, 0, 0)] [] false,
      .closePass [1] 0 0
    ] }

theorem neg_lowering_active_pass_ext_sample_alias :
    (validateTbdrLoweringWithReason negLowExtSampleAlias).isOk = false := by decide

private def negLowMemorylessLoad : LoweringTrace :=
  { initMemoryless := [30]
    liveOut := []
    d3d9Ops := []
    metal4Ops := [
      .openPass [] (some { texId := 30, hasDepth := true, dLoad := 1, dStore := 0, isMemoryless := true })
        [255, 255, 255, 255],
      .closePass [] 0 0
    ] }

theorem neg_lowering_memoryless_load_rejected :
    (validateTbdrLoweringWithReason negLowMemorylessLoad).isOk = false := by decide

private def negLowStoreUnknown : LoweringTrace :=
  { liveOut := [(10, 0, 0)]
    d3d9Ops := [.clear 1 [10, 0, 0, 0] 0 1 true 9 0 0]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 2, clearOpId := 1, clearTag := 9 }]
        none [0, 255, 255, 255],
      .closePass [2] 0 0
    ] }

theorem neg_lowering_unresolved_store_unknown :
    (validateTbdrLoweringWithReason negLowStoreUnknown).isOk = false := by decide

private def negLowPresentMismatch : LoweringTrace :=
  { liveOut := []
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 1 0 0,
      .present 2 10 0 true false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 2 }]
        none [0, 255, 255, 255],
      .closePass [1] 0 0,
      .barrier 4 4 true,
      .present 2 10 0 true false
    ] }

theorem neg_lowering_present_observation_mismatch :
    (validateTbdrLoweringWithReason negLowPresentMismatch).isOk = false :=
  reject_via_ref negLowPresentMismatch (by decide)

private def negLowMissingWitness : LoweringTrace :=
  { liveOut := [(10, 0, 0)]
    d3d9Ops := [
      .draw 1 [10, 0, 0, 0] 0 1 false false 1 false false false false [] false [] 0 none
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 0, storeAct := 1 }] none [0, 255, 255, 255],
      .draw 1 1 false false 1 false false false false [] [] false,
      .closePass [1] 0 0
    ] }

theorem nc_lowering_rejects_fullover_missing_witness :
    (validateTbdrLoweringWithReason negLowMissingWitness).isOk = false := by decide

private def negLowBadGeomWitness : LoweringTrace :=
  { liveOut := [(10, 0, 0)]
    d3d9Ops := [
      .draw 1 [10, 0, 0, 0] 0 1 false false 1 false false false false [] false [] 0
        (some { validFsQuadWitness 64 64 1 with
          pts := [ { x := { num := 0, den := 1 }, y := { num := 0, den := 1 } },
                   { x := { num := 32, den := 1 }, y := { num := 0, den := 1 } },
                   { x := { num := 0, den := 1 }, y := { num := 64, den := 1 } },
                   { x := { num := 32, den := 1 }, y := { num := 64, den := 1 } } ] })
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 0, storeAct := 1 }] none [0, 255, 255, 255],
      .draw 1 1 false false 1 false false false false [] [] false,
      .closePass [1] 0 0
    ] }

theorem nc_lowering_rejects_fullover_bad_geom_witness :
    (validateTbdrLoweringWithReason negLowBadGeomWitness).isOk = false := by decide

private def negLowBlendWitness : LoweringTrace :=
  { liveOut := [(10, 0, 0)]
    d3d9Ops := [
      .draw 1 [10, 0, 0, 0] 0 1 false false 1 false false false false [] false [] 0
        (some { validFsQuadWitness 64 64 1 with blendEnable := 1, srcBlend := 5, dstBlend := 6 })
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 0, storeAct := 1 }] none [0, 255, 255, 255],
      .draw 1 1 false false 1 false false false false [] [] false,
      .closePass [1] 0 0
    ] }

theorem nc_lowering_rejects_fullover_blend_enabled_witness :
    (validateTbdrLoweringWithReason negLowBlendWitness).isOk = false := by decide

private def negLowShaderTileMismatch : LoweringTrace :=
  { liveOut := [(20, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 7 0 0,
      .draw 2 [20, 0, 0, 0] 0 1 false false 0 false false false false [(10, 0, 0)] false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 0, clearOpId := 1, clearTag := 7 },
                 { texId := 20, loadAct := 0, storeAct := 1 }]
        none [0, 255, 255, 255, 255, 255, 255, 255],
      .setSubpassMap [1, 255, 255, 255, 0, 255, 255, 255] [0],
      .draw 2 1 false false 0 false false false false [] [10] false (some [(0, 5)]),
      .closePass [0, 1] 0 0
    ] }

theorem nc_lowering_rejects_shader_tile_slot_mismatch :
    (validateTbdrLoweringWithReason negLowShaderTileMismatch).isOk = false := by decide

private def posDisjointSubresTrace : LoweringTrace :=
  { liveOut := [(10, 0, 0), (10, 0, 1)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 11 0 0 [1, 0, 0, 0] 0,
      .clear 2 [10, 0, 0, 0] 0 1 true 22 0 0 [2, 0, 0, 0] 0
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 11, subMask := 1 },
                 { texId := 10, loadAct := 2, storeAct := 1, clearOpId := 2, clearTag := 22, subMask := 2 }]
        none [0, 1, 255, 255, 255, 255, 255, 255],
      .closePass [1, 1] 0 0
    ] }

private def negOverlapSubresRawTrace : LoweringTrace :=
  { liveOut := [(10, 0, 0), (20, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 11 0 0 [1, 0, 0, 0] 0,
      .draw 2 [20, 0, 0, 0] 0 1 false false 0 false false false false [(10, 0, 1)] false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 11, subMask := 1 }]
        none [0, 255, 255, 255],
      .closePass [1] 0 0,
      .openPass [{ texId := 20, loadAct := 0, storeAct := 1 }] none [0, 255, 255, 255],
      .draw 2 1 false false 0 false false false false [(10, 0, 1)] [] false,
      .closePass [1] 0 0
    ] }

-- Positive lowering controls evaluate the pure reference validator (`validateTbdrLoweringRef`)
-- because `Std.HashMap` in `validateTbdrLoweringWithReason` does not reduce in kernel `decide`;
-- negative controls lift through `validateTbdrLowering_sound_ref`, and the CLI binary is checked
-- directly on both positive traces.
theorem nc_lowering_disjoint_subresources_pass_and_overlap_raw_reject :
    (validateTbdrLoweringRef posDisjointSubresTrace).isOk = true ∧
    (validateTbdrLoweringWithReason negOverlapSubresRawTrace).isOk = false :=
  ⟨by decide, reject_via_ref negOverlapSubresRawTrace (by decide)⟩

-- Track A.2: Split-before-feedback passes while unflushed same-pass tileWrite
-- self-sampling and non-active fused-subpass physical color sampling reject.
private def posSplitSelfFeedbackTrace : LoweringTrace :=
  { liveOut := [(10, 0, 0), (20, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 5 0 0,
      .draw 2 [20, 0, 0, 0] 0 1 false false 0 false false false false [(10, 0, 0)] false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 5 }]
        none [0, 255, 255, 255],
      .closePass [1] 0 0,
      .barrier 4 4 true,
      .openPass [{ texId := 20, loadAct := 1, storeAct := 1 }] none [0, 255, 255, 255],
      .draw 2 1 false false 0 false false false false [(10, 0, 0)] [] false,
      .closePass [1] 0 0
    ] }

theorem pos_lowering_split_self_feedback_passes :
    (validateTbdrLoweringRef posSplitSelfFeedbackTrace).isOk = true := by decide

private def negSameDrawRtExtSelfFeedback : LoweringTrace :=
  { liveOut := [(10, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 5 0 0,
      .draw 2 [10, 0, 0, 0] 0 1 false false 0 false false false false [(10, 0, 0)] false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 5 }]
        none [0, 255, 255, 255],
      .closePass [1] 0 0,
      .barrier 4 4 true,
      .openPass [{ texId := 10, loadAct := 1, storeAct := 1 }] none [0, 255, 255, 255],
      .draw 2 1 false false 0 false false false false [(10, 0, 0)] [] false,
      .closePass [1] 0 0
    ] }

theorem neg_lowering_same_draw_rt_ext_self_feedback_rejected :
    (validateTbdrLoweringWithReason negSameDrawRtExtSelfFeedback).isOk = false := by decide

private def negBarrierZeroConsMask : LoweringTrace :=
  { liveOut := [(10, 0, 0), (20, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 5 0 0,
      .draw 2 [20, 0, 0, 0] 0 1 false false 0 false false false false [(10, 0, 0)] false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 5 }]
        none [0, 255, 255, 255],
      .closePass [1] 0 0,
      .barrier 4 0 true,
      .openPass [{ texId := 20, loadAct := 1, storeAct := 1 }] none [0, 255, 255, 255],
      .draw 2 1 false false 0 false false false false [(10, 0, 0)] [] false,
      .closePass [1] 0 0
    ] }

theorem neg_lowering_barrier_zero_consmask_rejected :
    (validateTbdrLoweringWithReason negBarrierZeroConsMask).isOk = false := by decide

private def negFenceWaitWrongConsMask : LoweringTrace :=
  { liveOut := [(10, 0, 0), (20, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 5 0 0,
      .draw 2 [20, 0, 0, 0] 0 1 false false 0 false false false false [(10, 0, 0)] false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 5 }]
        none [0, 255, 255, 255],
      .closePass [1] 0 0,
      .fenceUpdate 0 4,
      .fenceWait 0 1,
      .openPass [{ texId := 20, loadAct := 1, storeAct := 1 }] none [0, 255, 255, 255],
      .draw 2 1 false false 0 false false false false [(10, 0, 0)] [] false,
      .closePass [1] 0 0
    ] }

theorem neg_lowering_fencewait_wrong_consmask_rejected :
    (validateTbdrLoweringWithReason negFenceWaitWrongConsMask).isOk = false := by decide

private def negMsaaResolveMissingTarget : LoweringTrace :=
  { liveOut := [(10, 0, 0)]
    d3d9Ops := [.clear 1 [10, 0, 0, 0] 0 1 true 5 0 0]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 3, clearOpId := 1, clearTag := 5,
                   isMemoryless := true, resolveTexId := 0 }]
        none [0, 255, 255, 255],
      .closePass [3] 0 0
    ] }

theorem neg_lowering_msaa_resolve_missing_target_rejected :
    (validateTbdrLoweringWithReason negMsaaResolveMissingTarget).isOk = false := by decide

private def negFullOverStencilNoWitness : LoweringTrace :=
  { liveOut := [(10, 2, 0)]
    d3d9Ops := [
      .draw 1 [] 10 0 false true 0 false true false false [] false [] 0 none
    ]
    metal4Ops := [
      .openPass [] (some { texId := 10, hasStencil := true, sLoad := 0, sStore := 1 }) [255, 255, 255, 255],
      .draw 1 0 false true 0 false true false false [] [] false,
      .closePass [] 0 1
    ] }

theorem neg_lowering_fullover_stencil_no_witness_rejected :
    (validateTbdrLoweringWithReason negFullOverStencilNoWitness).isOk = false := by decide

private def negReadbackSubOutOfMask : LoweringTrace :=
  { liveOut := []
    d3d9Ops := [.readback 1 10 1 1]
    metal4Ops := [.readback 1 10 1 1] }

theorem neg_lowering_readback_sub_outside_mask_rejected :
    (validateTbdrLoweringWithReason negReadbackSubOutOfMask).isOk = false := by decide

private def negSamePassTileWrittenSelfSample : LoweringTrace :=
  { liveOut := [(10, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 5 0 0,
      .draw 2 [10, 0, 0, 0] 0 1 false false 0 false false false false [(10, 0, 0)] false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 1, clearOpId := 1, clearTag := 5 }]
        none [0, 255, 255, 255],
      .draw 2 1 false false 0 false false false false [(10, 0, 0)] [] false,
      .closePass [1] 0 0
    ] }

theorem neg_lowering_same_pass_tile_written_self_sample_rejected :
    (validateTbdrLoweringWithReason negSamePassTileWrittenSelfSample).isOk = false := by decide

private def negInactiveFusedSubpassExtSample : LoweringTrace :=
  { liveOut := [(20, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 7 0 0,
      .draw 2 [20, 0, 0, 0] 0 1 false false 0 false false false false [(10, 0, 0)] false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 1, storeAct := 0 },
                 { texId := 20, loadAct := 0, storeAct := 1 }]
        none [1, 255, 255, 255],
      .draw 2 1 false false 0 false false false false [(10, 0, 0)] [] false,
      .closePass [0, 1] 0 0
    ] }

theorem neg_lowering_inactive_fused_subpass_ext_sample_rejected :
    (validateTbdrLoweringWithReason negInactiveFusedSubpassExtSample).isOk = false := by decide

-- ── F12 / R2: MSAA clear-only resolve keeps pending clear live (Present + SurfaceOp) ──

private def posDagMsaaResolveTrace : DagTrace :=
  { tracked := [{ handle := 10, owningId := 10 }]
    events := [
      { kind := .pendingClearFlush,
        rtHandles := [10, 0, 0, 0], rtOwningTex := [10, 0, 0, 0],
        pendingClearAspects := 1,
        claimedFlushLiveAspects := 1, claimedFlushLiveColorMask := 1 },
      { kind := .present,
        presentSourceHandle := 10, presentSourceOwningTex := 10,
        presentSourceIsMsaa := true, discardBackbufferOnPresent := true },
      { kind := .pendingClearFlush,
        rtHandles := [10, 0, 0, 0], rtOwningTex := [10, 0, 0, 0],
        pendingClearAspects := 1,
        claimedFlushLiveAspects := 1, claimedFlushLiveColorMask := 1 },
      { kind := .surfaceOp,
        surfSrcOwningTex := 10, surfSrcIsMsaaResolve := true }
    ] }

private def negDagMsaaResolveDropTrace : DagTrace :=
  { tracked := [{ handle := 10, owningId := 10 }]
    events := [
      { kind := .pendingClearFlush,
        rtHandles := [10, 0, 0, 0], rtOwningTex := [10, 0, 0, 0],
        pendingClearAspects := 1,
        claimedFlushLiveAspects := 0, claimedFlushLiveColorMask := 0 },
      { kind := .present,
        presentSourceHandle := 10, presentSourceOwningTex := 10,
        presentSourceIsMsaa := true, discardBackbufferOnPresent := true },
      { kind := .pendingClearFlush,
        rtHandles := [10, 0, 0, 0], rtOwningTex := [10, 0, 0, 0],
        pendingClearAspects := 1,
        claimedFlushLiveAspects := 0, claimedFlushLiveColorMask := 0 },
      { kind := .surfaceOp,
        surfSrcOwningTex := 10, surfSrcIsMsaaResolve := true }
    ] }

theorem pos_dag_msaa_resolve_keeps_pending_clear_live :
    (validateDagHintsWithReason posDagMsaaResolveTrace).isOk = true := by decide

theorem neg_dag_msaa_resolve_drops_pending_clear_live :
    (validateDagHintsWithReason negDagMsaaResolveDropTrace).isOk = false := by decide

-- ── F4: Duplicate section lines in ISLAND_COMPOSE / EAGER_FALLBACK / GEOM_ALIGN ──
-- Note: `String.splitOn` does not reduce in Lean 4.37.1 kernel `decide`; duplicate-line
-- rejection in `Parser.lean` is verified directly via `dxmt9-tbdr-validator` CLI tests.

-- ── Wave 3 (W3.2): sRGB tile-read rejection in fused subpasses ───────────────

private def negLowSetSubpassSrgbTileRead : LoweringTrace :=
  { liveOut := [(20, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 7 0 0,
      .draw 2 [20, 0, 0, 0] 0 1 false false 0 false false false false [(10, 0, 0)] false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 0, clearOpId := 1, clearTag := 7,
                   pixelFormat := 81, isSrgb := true },
                 { texId := 20, loadAct := 0, storeAct := 1, pixelFormat := 80, isSrgb := false }]
        none [0, 255, 255, 255, 255, 255, 255, 255],
      .setSubpassMap [1, 255, 255, 255, 0, 255, 255, 255] [0],
      .draw 2 1 false false 0 false false false false [] [10] false (some [(0, 4)]),
      .closePass [0, 1] 0 0
    ] }

theorem neg_lowering_set_subpass_map_srgb_tile_read_rejected :
    (validateTbdrLoweringWithReason negLowSetSubpassSrgbTileRead).isOk = false := by decide

private def negLowDrawSrgbTileRead : LoweringTrace :=
  { liveOut := [(20, 0, 0)]
    d3d9Ops := [
      .clear 1 [10, 0, 0, 0] 0 1 true 7 0 0,
      .draw 2 [20, 0, 0, 0] 0 1 false false 0 false false false false [(10, 0, 0)] false
    ]
    metal4Ops := [
      .openPass [{ texId := 10, loadAct := 2, storeAct := 0, clearOpId := 1, clearTag := 7,
                   pixelFormat := 81, isSrgb := true },
                 { texId := 20, loadAct := 0, storeAct := 1, pixelFormat := 80, isSrgb := false }]
        none [0, 255, 255, 255, 255, 255, 255, 255],
      .draw 2 1 false false 0 false false false false [] [10] false (some [(0, 4)]),
      .closePass [0, 1] 0 0
    ] }

theorem neg_lowering_draw_srgb_tile_read_rejected :
    (validateTbdrLoweringWithReason negLowDrawSrgbTileRead).isOk = false := by decide

-- ── Fullscreen opaque overwrite kill edge in ChunkPassDag ───────────────────

private def posDagFullOverwriteKillsRt0 : DagTrace :=
  { tracked := [{ handle := 10, owningId := 10 }]
    events := [
      { (mkPass 10) with claimedColorDiscardMask := 1, claimedPostEventLiveColorBitset := 0 },
      { (mkPass 10) with
          fullOverwriteColorMask := 1,
          claimedColorDiscardMask := 0, claimedPostEventLiveColorBitset := 1 }
    ] }

private def negDagFullOverwriteWithSampleKeepsRt0 : DagTrace :=
  { tracked := [{ handle := 10, owningId := 10 }]
    events := [
      { (mkPass 10) with claimedColorDiscardMask := 1, claimedPostEventLiveColorBitset := 0 },
      { (mkPass 10 [10]) with
          fullOverwriteColorMask := 1,
          claimedColorDiscardMask := 0, claimedPostEventLiveColorBitset := 1 }
    ] }

theorem pos_dag_full_overwrite_kills_prior_rt0 :
    (validateDagHintsWithReason posDagFullOverwriteKillsRt0).isOk = true := by decide

theorem neg_dag_full_overwrite_with_sample_keeps_prior_rt0 :
    (validateDagHintsWithReason negDagFullOverwriteWithSampleKeepsRt0).isOk = false := by decide

-- ── 8. Coalesced Group Scheduler Negative Controls (6) ──────────────────────

private def negReorderGrpInvTailDiscard : ReorderTrace :=
  let dsPass (rt : Nat) := { (mkPass rt) with dsHandle := 30, dsOwningTex := 30, usesDepth := true, claimedDsDiscardMask := 2 }
  { events := [dsPass 10, dsPass 20]
    order := [1, 0]
    groups := [
      { gBegin := 0, gEnd := 1, claimedValid := true, claimedColorWrittenMask := 1,
        claimedUsesDepth := true, claimedDsDiscardMask := 2 },
      { gBegin := 1, gEnd := 2, claimedValid := true, claimedColorWrittenMask := 1,
        claimedUsesDepth := true, claimedDsDiscardMask := 2 }
    ] }

theorem neg_reorder_group_inverted_tail_keeps_discard :
    (validateReorderWithReason negReorderGrpInvTailDiscard).isOk = false := by decide

private def negReorderGrpHeadDiscard : ReorderTrace :=
  { events := [
      { (mkPass 10) with claimedColorDiscardMask := 1 },
      { (mkPass 10) with claimedColorDiscardMask := 0 }
    ]
    order := [0, 1]
    groups := [
      { gBegin := 0, gEnd := 2, claimedValid := true, claimedColorWrittenMask := 1,
        claimedColorDiscardMask := 1 }
    ] }

theorem neg_reorder_group_uses_head_discard_instead_of_tail :
    (validateReorderWithReason negReorderGrpHeadDiscard).isOk = false := by decide

private def negReorderGrpDropsColorWritten : ReorderTrace :=
  { events := [
      { (mkPass 10) with rtHandles := [10, 11, 0, 0], rtOwningTex := [10, 11, 0, 0], colorWrittenMask := 1 },
      { (mkPass 10) with rtHandles := [10, 11, 0, 0], rtOwningTex := [10, 11, 0, 0], colorWrittenMask := 3 }
    ]
    order := [0, 1]
    groups := [
      { gBegin := 0, gEnd := 2, claimedValid := true, claimedColorWrittenMask := 1 }
    ] }

theorem neg_reorder_group_drops_member_color_written :
    (validateReorderWithReason negReorderGrpDropsColorWritten).isOk = false := by decide

private def negReorderGrpAcrossClear : ReorderTrace :=
  { events := [mkPass 10, { (mkPass 10) with pendingClearAspects := 1 }]
    order := [0, 1]
    groups := [
      { gBegin := 0, gEnd := 2, claimedValid := true, claimedColorWrittenMask := 1 }
    ] }

theorem neg_reorder_group_coalesces_across_clear :
    (validateReorderWithReason negReorderGrpAcrossClear).isOk = false := by decide

private def negReorderGrpSelfRaw : ReorderTrace :=
  { events := [mkPass 10, mkPass 10 [10]]
    order := [0, 1]
    groups := [
      { gBegin := 0, gEnd := 2, claimedValid := true, claimedColorWrittenMask := 1,
        claimedSampledTexIds := [10] }
    ] }

theorem neg_reorder_group_coalesces_self_raw_feedback :
    (validateReorderWithReason negReorderGrpSelfRaw).isOk = false := by decide

private def negReorderGrpDropsStencilWrite : ReorderTrace :=
  { events := [
      { (mkPass 10) with dsHandle := 30, dsOwningTex := 30, usesStencil := true, writesStencil := false },
      { (mkPass 10) with dsHandle := 30, dsOwningTex := 30, usesStencil := true, writesStencil := true }
    ]
    order := [0, 1]
    groups := [
      { gBegin := 0, gEnd := 2, claimedValid := true, claimedColorWrittenMask := 1,
        claimedUsesStencil := true, claimedWritesStencil := false }
    ] }

theorem neg_reorder_group_drops_member_stencil_write :
    (validateReorderWithReason negReorderGrpDropsStencilWrite).isOk = false := by decide

private def negReorderCrossesInPassClear : ReorderTrace :=
  { events := [
      mkPass 10,
      { (mkPass 20) with hasInPassClear := true }
    ]
    order := [1, 0] }

theorem neg_reorder_crosses_in_pass_clear :
    (validateReorderWithReason negReorderCrossesInPassClear).isOk = false := by decide

private def negReorderDistinctNullRt : ReorderTrace :=
  { events := [
      { kind := .pass, rtHandles := [0, 0, 0, 0], boundRtHandles := [101, 0, 0, 0],
        dsHandle := 30, dsOwningTex := 30, colorWrittenMask := 0, usesDepth := true },
      { kind := .pass, rtHandles := [0, 0, 0, 0], boundRtHandles := [102, 0, 0, 0],
        dsHandle := 30, dsOwningTex := 30, colorWrittenMask := 0, usesDepth := true }
    ]
    order := [0, 1]
    groups := [
      { gBegin := 0, gEnd := 2, claimedValid := true, claimedColorWrittenMask := 0,
        claimedUsesDepth := true }
    ] }

theorem neg_reorder_coalesces_distinct_null_rt :
    (validateReorderWithReason negReorderDistinctNullRt).isOk = false := by decide

end Dxmt9TbdrValidator
