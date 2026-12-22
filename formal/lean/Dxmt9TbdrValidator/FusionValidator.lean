import Dxmt9TbdrValidator.TbdrLang

/-!
# Certified Validator for `MultiSubpassFusionPlan` (`Dxmt9TbdrValidator.FusionValidator`)

Verifies every eligible Metal 4 multi-subpass TBDR fusion plan against strict
store-elision, WAR/DS alias, shared-DS, pixel-alignment, tile-read, and
disjoint logical-to-physical attachment mapping invariants.
-/

namespace Dxmt9TbdrValidator

def fusionInvalidSlot : Nat := 255
def fusionMaxPhys : Nat := 8
def fusionMaxStages : Nat := 4

private def getStageAt (xs : List FusionStageTrace) (i : Nat) : FusionStageTrace :=
  match xs.drop i with
  | x :: _ => x
  | [] => {}

private def getMetaAt (xs : List SubpassSurfaceMetaTrace) (i : Nat) : SubpassSurfaceMetaTrace :=
  match xs.drop i with
  | x :: _ => x
  | [] => {}

private def getRowAt (xs : List (List Nat)) (i : Nat) : List Nat :=
  match xs.drop i with
  | x :: _ => x
  | [] => []

private def findPhysByOwning (physOwns : List Nat) (owningId : Nat) : Nat :=
  if owningId == 0 then fusionInvalidSlot
  else
    match physOwns.zipIdx.find? (fun (id, _) => id == owningId) with
    | some (_, p) => p
    | none => fusionInvalidSlot

def fusionElidesOnlyDead (plan : FusionPlanTrace) : Bool :=
  (List.range plan.physicalColorCount).all fun p =>
    if hasBit plan.elidedStorePhysicalMask p then
      !getBoolAt plan.physicalLiveAfterChain p true
    else true

def fusionElidedSubsetTileConsumed (plan : FusionPlanTrace) : Bool :=
  (plan.elidedStorePhysicalMask &&& (0xff ^^^ plan.consumedViaTilePhysicalMask)) == 0 &&
  plan.consumedViaTilePhysicalMask != 0

def fusionDisjointLogicalMapping (plan : FusionPlanTrace) : Bool :=
  (List.range plan.stageCount).all fun sp =>
    let row := getRowAt plan.logicalToPhysical sp
    let valid := (row.take fusionMaxPhys).filter (fun p => p != fusionInvalidSlot)
    valid.all (fun p => p < plan.physicalColorCount) && valid.Nodup

private def fusionRefDimensionsOk (stages : List FusionStageTrace) : Bool :=
  let dims := stages.foldl (fun acc st =>
    acc ++ ((List.range 4).filterMap fun s =>
      if getNatAt st.pass.rtHandles s 0 == 0 then none
      else
        let m := getMetaAt st.rts s
        some (m.width, m.height, m.sampleCount))) []
  match dims with
  | [] => false
  | (w0, h0, sc0) :: rest =>
    w0 > 0 && h0 > 0 && sc0 > 0 &&
    rest.all (fun (w, h, sc) => w == w0 && h == h0 && sc == sc0)

private def fusionPhysicalDistinctAndLiveMatch (stages : List FusionStageTrace) (plan : FusionPlanTrace) : Bool :=
  plan.physicalRtHandles.length == plan.physicalColorCount &&
  plan.physicalOwningIds.length == plan.physicalColorCount &&
  plan.physicalLiveAfterChain.length == plan.physicalColorCount &&
  plan.physicalRtHandles.all (· != 0) &&
  plan.physicalOwningIds.all (· != 0) &&
  plan.physicalRtHandles.Nodup &&
  plan.physicalOwningIds.Nodup &&
  (List.range plan.physicalColorCount).all fun p =>
    let rtH := getNatAt plan.physicalRtHandles p 0
    let expLive := stages.any fun st =>
      (List.range 4).any fun s =>
        getNatAt st.pass.rtHandles s 0 == rtH && (getMetaAt st.rts s).liveAfterConsumer
    getBoolAt plan.physicalLiveAfterChain p true == expLive

private def fusionSharedDsAndStageRulesOk (stages : List FusionStageTrace) : Bool :=
  let n := stages.length
  let dsOk :=
    let (_, _, ok) := stages.foldl (fun (refDs, refDsOwn, ok) st =>
      if !ok then (refDs, refDsOwn, false)
      else if st.pass.dsHandle == 0 then (refDs, refDsOwn, true)
      else
        let dsOwn := if st.pass.dsOwningTex != 0 then st.pass.dsOwningTex else st.pass.dsHandle
        if refDs == 0 then (st.pass.dsHandle, dsOwn, true)
        else if st.pass.dsHandle != refDs || (st.clearAspects &&& 6) != 0 then (refDs, refDsOwn, false)
        else (refDs, refDsOwn, true)) (0, 0, true)
    ok
  let stagesOk := (List.range n).all fun sp =>
    let st := getStageAt stages sp
    let ev := st.pass
    ev.kind == .pass && !ev.hitQuery && !ev.readsAllTextures && !ev.isLookahead &&
    !ev.splitByPerN && !(sp + 1 < n && ev.openAtChunkEnd) &&
    st.tileReadOwningIds.length <= 4 &&
    (if sp == 0 then st.tileReadOwningIds.isEmpty
     else !st.tileReadOwningIds.isEmpty && st.readsOnlyPixelAligned1To1 && !st.usesVertexSampleOnFused)
  dsOk && stagesOk

def fusionNoWarOrDsAlias (tr : FusionTrace) : Bool :=
  let plan := tr.plan
  let sharedDsOwn :=
    match tr.stages.find? (fun st => st.pass.dsHandle != 0) with
    | some st => if st.pass.dsOwningTex != 0 then st.pass.dsOwningTex else st.pass.dsHandle
    | none => 0
  let (_, _, _, ok) := tr.stages.zipIdx.foldl (fun (writtenMask, extSampled, seenPhysOk, ok) (st, sp) =>
    if !ok then (writtenMask, extSampled, seenPhysOk, false)
    else
      let ev := st.pass
      let dsSampled := sharedDsOwn != 0 && ev.sampledTexIds.contains sharedDsOwn
      -- Any sampled texture written by an earlier subpass must be in tileReadOwningIds.
      let sampleOk := !dsSampled && ev.sampledTexIds.all fun sid =>
        let p := findPhysByOwning plan.physicalOwningIds sid
        if p != fusionInvalidSlot && hasBit writtenMask p then
          st.tileReadOwningIds.contains sid
        else true
      let newExt := ev.sampledTexIds.foldl (fun acc sid =>
        let p := findPhysByOwning plan.physicalOwningIds sid
        if p != fusionInvalidSlot && hasBit writtenMask p then acc
        else if acc.contains sid then acc else sid :: acc) extSampled
      let row := getRowAt plan.logicalToPhysical sp
      let trRow := getRowAt plan.tileReadLogicalSlot sp
      -- Outputs mapped at slots 0..3; no WAR against earlier external samples; no mid-pass clear of earlier write.
      let (outOk, stageWriteMask, maxOutSlot, anyOut) := (List.range 4).foldl (fun (okA, wm, mx, anyO) s =>
        let rtH := getNatAt ev.rtHandles s 0
        if rtH == 0 then (okA, wm, mx, anyO)
        else
          let metaS := getMetaAt st.rts s
          let own := if metaS.owningTex != 0 then metaS.owningTex else getNatAt ev.rtOwningTex s 0
          let phys := getNatAt row s fusionInvalidSlot
          let validSlot :=
            phys < plan.physicalColorCount &&
            getNatAt plan.physicalRtHandles phys 0 == rtH &&
            getNatAt plan.physicalOwningIds phys 0 == own &&
            !newExt.contains own &&
            !((st.clearAspects &&& 1) != 0 && hasBit writtenMask phys)
          (okA && validSlot, wm ||| (1 <<< phys), s, true)) (true, 0, 0, false)
      -- Tile reads mapped to disjoint logical slots right after maxOutSlot; no self R/W; no dup.
      let (tileOk, _) := st.tileReadOwningIds.zipIdx.foldl (fun (tOk, tSeen) (readOwn, r) =>
        let phys := findPhysByOwning plan.physicalOwningIds readOwn
        let lSlot := getNatAt trRow r fusionInvalidSlot
        let expectedSlot := maxOutSlot + 1 + r
        let okR :=
          phys < plan.physicalColorCount &&
          hasBit writtenMask phys &&
          !hasBit stageWriteMask phys &&
          !hasBit tSeen phys &&
          lSlot == expectedSlot &&
          lSlot < fusionMaxPhys &&
          getNatAt row lSlot fusionInvalidSlot == phys
        (tOk && okR, tSeen ||| (1 <<< phys))) (true, 0)
      (writtenMask ||| stageWriteMask, newExt, seenPhysOk && anyOut, sampleOk && outOk && tileOk && anyOut &&
        getNatAt plan.tileReadCount sp 99 == st.tileReadOwningIds.length))
    (0, [], true, true)
  ok

private def computeExpectedTileConsumedMask (tr : FusionTrace) : Nat :=
  tr.stages.foldl (fun acc st =>
    st.tileReadOwningIds.foldl (fun m sid =>
      let p := findPhysByOwning tr.plan.physicalOwningIds sid
      if p < tr.plan.physicalColorCount then m ||| (1 <<< p) else m) acc) 0

def detectWarAliasInRequest (stages : List FusionStageTrace) : Bool :=
  let (_, _, _, hit) := stages.foldl (fun (curRefDsOwn, writtenOwns, extSampled, hit) st =>
    if hit then (curRefDsOwn, writtenOwns, extSampled, true)
    else
      let (nextRefDsOwn, dsWar) :=
        if st.pass.dsHandle == 0 then (curRefDsOwn, false)
        else
          let dsOwn := if st.pass.dsOwningTex != 0 then st.pass.dsOwningTex else st.pass.dsHandle
          if extSampled.contains dsOwn then (curRefDsOwn, true)
          else if curRefDsOwn == 0 then (dsOwn, false)
          else (curRefDsOwn, false)
      let newExt := st.pass.sampledTexIds.foldl (fun acc sid =>
        if writtenOwns.contains sid && st.tileReadOwningIds.contains sid then acc
        else if nextRefDsOwn != 0 && sid == nextRefDsOwn then acc
        else if acc.contains sid then acc else sid :: acc) extSampled
      let outWar := (List.range 4).any fun s =>
        if getNatAt st.pass.rtHandles s 0 == 0 then false
        else
          let m := getMetaAt st.rts s
          let own := if m.owningTex != 0 then m.owningTex else getNatAt st.pass.rtOwningTex s 0
          newExt.contains own
      let newWritten := (List.range 4).foldl (fun acc s =>
        if getNatAt st.pass.rtHandles s 0 == 0 then acc
        else
          let m := getMetaAt st.rts s
          let own := if m.owningTex != 0 then m.owningTex else getNatAt st.pass.rtOwningTex s 0
          if acc.contains own then acc else own :: acc) writtenOwns
      (nextRefDsOwn, newWritten, newExt, dsWar || outWar)) (0, [], [], false)
  hit

def validateFusionWithReason (tr : FusionTrace) : Except String Unit :=
  let plan := tr.plan
  if !plan.eligible then
    if plan.rejectedByWarAlias && !detectWarAliasInRequest tr.stages then
      .error "fusion: rejectedByWarAlias set without WAR alias conflict"
    else
      .ok ()
  else if tr.stages.length < 2 || tr.stages.length > fusionMaxStages then
    .error "fusion: stage count out of [2, 4]"
  else if plan.stageCount != tr.stages.length then
    .error "fusion: plan stageCount mismatch"
  else if plan.physicalColorCount == 0 || plan.physicalColorCount > fusionMaxPhys then
    .error "fusion: physicalColorCount out of [1, 8]"
  else if !fusionRefDimensionsOk tr.stages then
    .error "fusion: inconsistent RT dimensions or sample counts"
  else if !fusionPhysicalDistinctAndLiveMatch tr.stages plan then
    .error "fusion: physical attachment list invalid or liveAfterChain mismatch"
  else if !fusionSharedDsAndStageRulesOk tr.stages then
    .error "fusion: stage or shared-DS eligibility rule violated"
  else if !fusionDisjointLogicalMapping plan then
    .error "fusion: logical-to-physical mapping is not disjoint or out of bounds"
  else if !fusionNoWarOrDsAlias tr then
    .error "fusion: WAR, DS, or tile-read alias rule violated"
  else if plan.consumedViaTilePhysicalMask != computeExpectedTileConsumedMask tr then
    .error "fusion: consumedViaTilePhysicalMask mismatch"
  else if !fusionElidedSubsetTileConsumed plan then
    .error "fusion: elidedStorePhysicalMask not subset of non-empty consumedViaTilePhysicalMask"
  else if !fusionElidesOnlyDead plan then
    .error "fusion: live physical attachment marked for store elision"
  else
    .ok ()

private theorem fusion_eligible_guards (tr : FusionTrace)
    (he : tr.plan.eligible = true)
    (h : validateFusionWithReason tr = .ok ()) :
    fusionDisjointLogicalMapping tr.plan = true ∧
    fusionNoWarOrDsAlias tr = true ∧
    fusionElidedSubsetTileConsumed tr.plan = true ∧
    fusionElidesOnlyDead tr.plan = true := by
  unfold validateFusionWithReason at h
  simp [he] at h
  repeat (first | contradiction | (split at h))
  all_goals try contradiction
  refine ⟨?_, ?_, ?_, ?_⟩
  · cases hb : fusionDisjointLogicalMapping tr.plan <;> simp_all
  · cases hb : fusionNoWarOrDsAlias tr <;> simp_all
  · cases hb : fusionElidedSubsetTileConsumed tr.plan <;> simp_all
  · cases hb : fusionElidesOnlyDead tr.plan <;> simp_all

theorem validateFusion_never_elides_live_attachment (tr : FusionTrace)
    (he : tr.plan.eligible = true)
    (h : validateFusionWithReason tr = .ok ()) :
    fusionElidesOnlyDead tr.plan = true :=
  (fusion_eligible_guards tr he h).2.2.2

theorem validateFusion_elided_subset_consumed_tile (tr : FusionTrace)
    (he : tr.plan.eligible = true)
    (h : validateFusionWithReason tr = .ok ()) :
    fusionElidedSubsetTileConsumed tr.plan = true :=
  (fusion_eligible_guards tr he h).2.2.1

theorem validateFusion_no_war_or_ds_alias (tr : FusionTrace)
    (he : tr.plan.eligible = true)
    (h : validateFusionWithReason tr = .ok ()) :
    fusionNoWarOrDsAlias tr = true :=
  (fusion_eligible_guards tr he h).2.1

theorem validateFusion_disjoint_logical_mapping (tr : FusionTrace)
    (he : tr.plan.eligible = true)
    (h : validateFusionWithReason tr = .ok ()) :
    fusionDisjointLogicalMapping tr.plan = true :=
  (fusion_eligible_guards tr he h).1

end Dxmt9TbdrValidator
