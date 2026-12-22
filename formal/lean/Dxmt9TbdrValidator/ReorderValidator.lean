import Dxmt9TbdrValidator.TbdrLang

/-!
# Certified Validator for `PassReorderPlan` (`Dxmt9TbdrValidator.ReorderValidator`)

Independently extracts resource read/write footprints, checks exact permutation
of `0..n-1`, and checks that every inverted pair `(earlier < later)` placed
out of order has strictly zero RAW, WAR, or WAW hazards.
-/

namespace Dxmt9TbdrValidator

structure PassFootprint where
  writes : List Nat := []
  reads : List Nat := []
  readsAll : Bool := false
  isOpaqueBarrier : Bool := false
  deriving Repr, DecidableEq, Inhabited

private def dedupAdd (xs : List Nat) (id : Nat) : List Nat :=
  if id == 0 || xs.contains id then xs else id :: xs

def refExtractPassFootprint (ev : DagEventTrace) : PassFootprint :=
  if ev.kind != .pass || ev.hitQuery || ev.isLookahead || ev.openAtChunkEnd || ev.splitByPerN then
    { isOpaqueBarrier := true, readsAll := true }
  else
    let (w1, r1) := (List.range 4).foldl (fun (ws, rs) s =>
      let rtH := getNatAt ev.rtHandles s 0
      if rtH == 0 then (ws, rs)
      else
        let ow := getNatAt ev.rtOwningTex s 0
        let id := if ow != 0 then ow else rtH
        let ws' := dedupAdd ws id
        let rs' := if (ev.pendingClearAspects &&& 1) == 0 then dedupAdd rs id else rs
        (ws', rs')) ([], [])
    let (w2, r2) :=
      if ev.dsHandle == 0 then (w1, r1)
      else
        let dsId := if ev.dsOwningTex != 0 then ev.dsOwningTex else ev.dsHandle
        let ws' :=
          if ev.writesDepth || ev.writesStencil || (ev.pendingClearAspects &&& 6) != 0 then
            dedupAdd w1 dsId
          else w1
        let rs' :=
          if (ev.usesDepth && (ev.pendingClearAspects &&& 2) == 0) ||
              (ev.usesStencil && (ev.pendingClearAspects &&& 4) == 0) then
            dedupAdd r1 dsId
          else r1
        (ws', rs')
    let r3 := ev.sampledTexIds.foldl dedupAdd r2
    { writes := w2, reads := r3, readsAll := ev.readsAllTextures, isOpaqueBarrier := false }

def refPassesHaveHazard (earlier later : PassFootprint) : Bool :=
  if earlier.isOpaqueBarrier || later.isOpaqueBarrier then true
  else if earlier.readsAll && !later.writes.isEmpty then true
  else if later.readsAll && !earlier.writes.isEmpty then true
  else
    let rawOrWaw := earlier.writes.any (fun w => later.reads.contains w || later.writes.contains w)
    let war := later.writes.any (fun w => earlier.reads.contains w)
    rawOrWaw || war

def isValidPermutation (n : Nat) (order : List Nat) : Bool :=
  order.length == n &&
  order.all (fun x => x < n) &&
  order.Nodup

private def positionOf (order : List Nat) (target : Nat) : Nat :=
  match order.zipIdx.find? (fun (v, _) => v == target) with
  | some (_, p) => p
  | none => order.length

def allInvertedPairsHazardFree (events : List DagEventTrace) (order : List Nat) : Bool :=
  let fps := events.map refExtractPassFootprint
  let n := events.length
  let pos := (List.range n).map (positionOf order)
  (List.range n).all fun earlier =>
    (List.range n).all fun later =>
      if earlier < later && getNatAt pos later n < getNatAt pos earlier n then
        let fpE := match fps.drop earlier with | f :: _ => f | [] => { isOpaqueBarrier := true, readsAll := true }
        let fpL := match fps.drop later with | f :: _ => f | [] => { isOpaqueBarrier := true, readsAll := true }
        !refPassesHaveHazard fpE fpL
      else true

def validateReorderWithReason (tr : ReorderTrace) : Except String Unit :=
  let n := tr.events.length
  if n > 256 then
    .error "reorder: event count exceeds 256"
  else if tr.order.length != n then
    .error s!"reorder: plan length {tr.order.length} != event count {n}"
  else if !isValidPermutation n tr.order then
    .error "reorder: plan is not a permutation of 0..n-1"
  else if !allInvertedPairsHazardFree tr.events tr.order then
    .error "reorder: inverted pair has RAW/WAR/WAW or opaque hazard"
  else
    .ok ()

/-- Soundness 1: an accepted reorder plan is a bijection (permutation) on `0..n-1`. -/
theorem validateReorder_is_permutation (tr : ReorderTrace)
    (h : validateReorderWithReason tr = .ok ()) :
    isValidPermutation tr.events.length tr.order = true := by
  unfold validateReorderWithReason at h
  dsimp only at h
  split at h
  · contradiction
  · split at h
    · contradiction
    · split at h
      · contradiction
      · rename_i hperm
        cases hb : isValidPermutation tr.events.length tr.order with
        | false => simp [hb] at hperm
        | true => rfl

/-- Soundness 2: every inverted pair in an accepted reorder plan is hazard-free. -/
theorem validateReorder_preserves_all_hazards (tr : ReorderTrace)
    (h : validateReorderWithReason tr = .ok ()) :
    allInvertedPairsHazardFree tr.events tr.order = true := by
  unfold validateReorderWithReason at h
  dsimp only at h
  split at h
  · contradiction
  · split at h
    · contradiction
    · split at h
      · contradiction
      · split at h
        · contradiction
        · rename_i hhaz
          cases hb : allInvertedPairsHazardFree tr.events tr.order with
          | false => simp [hb] at hhaz
          | true => rfl

end Dxmt9TbdrValidator
