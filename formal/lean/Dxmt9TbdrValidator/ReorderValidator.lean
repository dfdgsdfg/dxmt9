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
  if ev.kind != .pass || ev.hitQuery || ev.hasInPassClear || ev.isLookahead ||
      ev.openAtChunkEnd || ev.splitByPerN then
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

def eventAt (events : List DagEventTrace) (idx : Nat) : DagEventTrace :=
  match events.drop idx with
  | e :: _ => e
  | [] => { kind := .barrier }

def isNonOpaquePassEvent (ev : DagEventTrace) : Bool :=
  ev.kind == .pass && !ev.hitQuery && !ev.hasInPassClear && !ev.isLookahead && !ev.splitByPerN

def effectiveBoundRtHandles (ev : DagEventTrace) : List Nat :=
  (List.range 4).map fun s =>
    let b := getNatAt ev.boundRtHandles s 0
    if b != 0 then b else getNatAt ev.rtHandles s 0

def groupsPartitionRangeAux (expectedBegin n : Nat) : List CoalescedGroupTrace → Bool
  | [] => expectedBegin == n
  | g :: gs =>
    g.gBegin == expectedBegin && g.gBegin < g.gEnd && g.gEnd ≤ n &&
    groupsPartitionRangeAux g.gEnd n gs

def groupsPartitionRange (n : Nat) (groups : List CoalescedGroupTrace) : Bool :=
  groupsPartitionRangeAux 0 n groups

def groupAttachmentOwners (ev : DagEventTrace) : List Nat :=
  let rts := (List.range 4).foldl (fun acc s =>
    let rtH := getNatAt ev.rtHandles s 0
    if rtH == 0 then acc
    else
      let ow := getNatAt ev.rtOwningTex s 0
      dedupAdd acc (if ow != 0 then ow else rtH)) []
  if ev.dsHandle == 0 then rts
  else
    let dsId := if ev.dsOwningTex != 0 then ev.dsOwningTex else ev.dsHandle
    dedupAdd rts dsId

def eventSelfRawHazardWith (owners : List Nat) (ev : DagEventTrace) : Bool :=
  !owners.isEmpty && (ev.readsAllTextures || ev.sampledTexIds.any owners.contains)

def groupHasInvertedTail (order : List Nat) (gEnd tailOrig : Nat) : Bool :=
  (order.drop gEnd).any (fun postOrig => postOrig < tailOrig)

def groupMemberOrigs (order : List Nat) (g : CoalescedGroupTrace) : List Nat :=
  (order.drop g.gBegin).take (g.gEnd - g.gBegin)

def groupMembersCoalescible (events : List DagEventTrace) (order : List Nat)
    (g : CoalescedGroupTrace) : Bool :=
  let origs := groupMemberOrigs order g
  match origs with
  | [] => false
  | [_] => true
  | firstOrig :: restOrigs =>
    let firstEv := eventAt events firstOrig
    if !isNonOpaquePassEvent firstEv || firstEv.openAtChunkEnd then false
    else
      let initOwners := groupAttachmentOwners firstEv
      let rec go (prevOrig : Nat) (prevEv : DagEventTrace) (owners : List Nat) :
          List Nat → Bool
        | [] => true
        | curOrig :: more =>
          let curEv := eventAt events curOrig
          let curOk :=
            isNonOpaquePassEvent curEv &&
            (more.isEmpty || !curEv.openAtChunkEnd) &&
            prevOrig < curOrig &&
            effectiveBoundRtHandles prevEv == effectiveBoundRtHandles curEv &&
            prevEv.dsHandle == curEv.dsHandle &&
            prevEv.srgbWriteEnable == curEv.srgbWriteEnable &&
            curEv.pendingClearAspects == 0 &&
            !eventSelfRawHazardWith owners curEv
          if !curOk then false
          else
            let nextOwners := (groupAttachmentOwners curEv).foldl dedupAdd owners
            go curOrig curEv nextOwners more
      go firstOrig firstEv initOwners restOrigs

def groupHintsMatchRef (events : List DagEventTrace) (order : List Nat)
    (g : CoalescedGroupTrace) : Bool :=
  let origs := groupMemberOrigs order g
  let members := origs.map (eventAt events)
  match origs.reverse, members.reverse with
  | tailOrig :: _, tail :: _ =>
    let allValid := members.all (fun e => e.claimedValid)
    let unionColWr := members.foldl (fun acc e => acc ||| e.colorWrittenMask) 0
    let unionUseD := members.any (fun e => e.usesDepth)
    let unionUseS := members.any (fun e => e.usesStencil)
    let unionWrD := members.any (fun e => e.writesDepth)
    let unionWrS := members.any (fun e => e.writesStencil)
    let unionReadsAll := members.any (fun e => e.readsAllTextures)
    let unionHasVs := members.any (fun e => e.hasVertexSampledTex)
    let invTail := groupHasInvertedTail order g.gEnd tailOrig
    let tailDsInactive :=
      tail.dsHandle != 0 && !tail.usesDepth && !tail.usesStencil &&
      !tail.writesDepth && !tail.writesStencil
    let allowTail := allValid && !invTail
    let expColDisc := if allowTail then tail.claimedColorDiscardMask &&& 0xf else 0
    let expDsDisc := if allowTail && !tailDsInactive then tail.claimedDsDiscardMask &&& 0x6 else 0
    let expDefCol := if allowTail then tail.claimedDeferColorStoreMask &&& 0xf else 0
    let expDefDs := allowTail && !tailDsInactive && tail.claimedDeferDsStore
    let expOpenEnd := allowTail && tail.openAtChunkEnd
    let samplesOk :=
      g.claimedReadsAll ||
      members.all (fun e => e.sampledTexIds.all g.claimedSampledTexIds.contains)
    g.claimedValid == allValid &&
    g.claimedColorWrittenMask == unionColWr &&
    g.claimedUsesDepth == unionUseD &&
    g.claimedUsesStencil == unionUseS &&
    g.claimedWritesDepth == unionWrD &&
    g.claimedWritesStencil == unionWrS &&
    (!unionReadsAll || g.claimedReadsAll) &&
    g.claimedHasVertexSampled == unionHasVs &&
    samplesOk &&
    g.claimedColorDiscardMask == expColDisc &&
    g.claimedDsDiscardMask == expDsDisc &&
    g.claimedDeferColorStoreMask == expDefCol &&
    g.claimedDeferDsStore == expDefDs &&
    g.claimedOpenAtChunkEnd == expOpenEnd
  | _, _ => false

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
  else if !tr.groups.isEmpty && !groupsPartitionRange n tr.groups then
    .error "reorder: coalesced groups do not contiguously partition 0..n-1"
  else if !tr.groups.isEmpty && !tr.groups.all (groupMembersCoalescible tr.events tr.order) then
    .error "reorder: coalesced group violates coalescing preconditions"
  else if !tr.groups.isEmpty && !tr.groups.all (groupHintsMatchRef tr.events tr.order) then
    .error "reorder: coalesced group hints mismatch reference synthesis"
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

private theorem validateReorder_groups_checks_pass (tr : ReorderTrace)
    (h : validateReorderWithReason tr = .ok ())
    (hNonEmpty : tr.groups.isEmpty = false) :
    groupsPartitionRange tr.events.length tr.groups = true ∧
    tr.groups.all (groupMembersCoalescible tr.events tr.order) = true ∧
    tr.groups.all (groupHintsMatchRef tr.events tr.order) = true := by
  unfold validateReorderWithReason at h
  dsimp only at h
  repeat' (split at h)
  · simp_all
  · simp_all
  · simp_all
  · simp_all
  · simp_all
  · simp_all
  · simp_all
  · refine ⟨?_, ?_, ?_⟩ <;> simp_all

/-- Soundness 3: when groups are supplied, they contiguously partition `0..n-1`. -/
theorem validateReorder_groups_partition (tr : ReorderTrace)
    (h : validateReorderWithReason tr = .ok ())
    (hNonEmpty : tr.groups.isEmpty = false) :
    groupsPartitionRange tr.events.length tr.groups = true :=
  (validateReorder_groups_checks_pass tr h hNonEmpty).1

/-- Soundness 4: any accepted group whose tail has an inverted later event emits
zero color/DS discard masks, zero deferred store masks, and `openAtChunkEnd = false`. -/
theorem validateReorder_groups_inverted_tail_no_discard (tr : ReorderTrace)
    (h : validateReorderWithReason tr = .ok ())
    (g : CoalescedGroupTrace) (hMem : g ∈ tr.groups)
    (tailOrig : Nat) (tail : DagEventTrace)
    (hOrigRev : (groupMemberOrigs tr.order g).reverse.head? = some tailOrig)
    (hMemRev : ((groupMemberOrigs tr.order g).map (eventAt tr.events)).reverse.head? = some tail)
    (hInv : groupHasInvertedTail tr.order g.gEnd tailOrig = true) :
    g.claimedColorDiscardMask = 0 ∧
    g.claimedDsDiscardMask = 0 ∧
    g.claimedDeferColorStoreMask = 0 ∧
    g.claimedDeferDsStore = false ∧
    g.claimedOpenAtChunkEnd = false := by
  have hNonEmpty : tr.groups.isEmpty = false := by
    cases hg : tr.groups with
    | nil => simp [hg] at hMem
    | cons _ _ => rfl
  have hHintsAll := (validateReorder_groups_checks_pass tr h hNonEmpty).2.2
  have hHint := (List.all_eq_true.mp hHintsAll) g hMem
  unfold groupHintsMatchRef at hHint
  cases hOr : (groupMemberOrigs tr.order g).reverse with
  | nil => simp [hOr] at hOrigRev
  | cons tOrig tOrigRest =>
    cases hMr : ((groupMemberOrigs tr.order g).map (eventAt tr.events)).reverse with
    | nil => simp [hMr] at hMemRev
    | cons tEv tEvRest =>
      simp only [hOr, List.head?_cons, Option.some.injEq] at hOrigRev
      simp only [hMr, List.head?_cons, Option.some.injEq] at hMemRev
      subst hOrigRev; subst hMemRev
      simp only [hOr, hMr, hInv, Bool.not_true, Bool.and_false, Bool.false_and,
                 Bool.false_eq_true, ↓reduceIte, Bool.and_eq_true, beq_iff_eq] at hHint
      exact ⟨hHint.1.1.1.1.2, hHint.1.1.1.2, hHint.1.1.2, hHint.1.2, hHint.2⟩

/-- Soundness 5: an accepted group's `claimedColorWrittenMask` equals the bitwise
union of every member's `colorWrittenMask` and its `claimedWritesStencil` equals
the disjunction of every member's `writesStencil`. -/
theorem validateReorder_groups_cover_member_writes (tr : ReorderTrace)
    (h : validateReorderWithReason tr = .ok ())
    (g : CoalescedGroupTrace) (hMem : g ∈ tr.groups) :
    let members := (groupMemberOrigs tr.order g).map (eventAt tr.events)
    g.claimedColorWrittenMask = members.foldl (fun acc e => acc ||| e.colorWrittenMask) 0 ∧
    g.claimedWritesStencil = members.any (fun e => e.writesStencil) := by
  have hNonEmpty : tr.groups.isEmpty = false := by
    cases hg : tr.groups with
    | nil => simp [hg] at hMem
    | cons _ _ => rfl
  have hHintsAll := (validateReorder_groups_checks_pass tr h hNonEmpty).2.2
  have hHint := (List.all_eq_true.mp hHintsAll) g hMem
  unfold groupHintsMatchRef at hHint
  dsimp only
  cases hOr : (groupMemberOrigs tr.order g).reverse with
  | nil => simp [hOr] at hHint
  | cons _ _ =>
    cases hMr : ((groupMemberOrigs tr.order g).map (eventAt tr.events)).reverse with
    | nil => simp [hOr, hMr] at hHint
    | cons _ _ =>
      simp only [hOr, hMr, Bool.and_eq_true, beq_iff_eq] at hHint
      exact ⟨hHint.1.1.1.1.1.1.1.1.1.1.1.1.2, hHint.1.1.1.1.1.1.1.1.2⟩

end Dxmt9TbdrValidator
