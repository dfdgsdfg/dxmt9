import Dxmt9TbdrValidator.DagValidator
import Dxmt9TbdrValidator.ReorderValidator
import Dxmt9TbdrValidator.FusionValidator
import Dxmt9TbdrValidator.PsCoordValidator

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

end Dxmt9TbdrValidator
