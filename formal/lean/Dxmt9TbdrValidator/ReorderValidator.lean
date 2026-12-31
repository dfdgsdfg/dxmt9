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

/-! ### Independent Multi-Resource Memory Refinement (A-H4) -/

/-- Abstract algebraic memory model capturing reads from `fp.reads` (or all resources when
`fp.readsAll`), writes to `fp.writes`, and arbitrary transitions on opaque barriers. -/
structure ReorderSemanticModel where
  Val : Type
  initAcc : Val
  foldRead : Val → Val → Val
  readAll : (Nat → Val) → Val
  writeVal : DagEventTrace → Nat → Val → Val → Val
  opaqueStep : DagEventTrace → (Nat → Val) → (Nat → Val)

def execEventSem (M : ReorderSemanticModel) (ev : DagEventTrace)
    (m : Nat → M.Val) : Nat → M.Val :=
  let fp := refExtractPassFootprint ev
  if fp.isOpaqueBarrier then
    M.opaqueStep ev m
  else
    let rSum :=
      if fp.readsAll then M.readAll m
      else fp.reads.foldl (fun acc r => M.foldRead acc (m r)) M.initAcc
    fun r => if fp.writes.contains r then M.writeVal ev r rSum (m r) else m r

def execListSem (M : ReorderSemanticModel) :
    List DagEventTrace → (Nat → M.Val) → (Nat → M.Val)
  | [], m => m
  | e :: es, m => execListSem M es (execEventSem M e m)

private theorem foldl_read_congr (M : ReorderSemanticModel) (xs : List Nat)
    (m1 m2 : Nat → M.Val) (acc : M.Val)
    (h : ∀ r ∈ xs, m1 r = m2 r) :
    xs.foldl (fun a r => M.foldRead a (m1 r)) acc =
    xs.foldl (fun a r => M.foldRead a (m2 r)) acc := by
  induction xs generalizing acc with
  | nil => rfl
  | cons x xs ih =>
    simp only [List.foldl_cons]
    have hx : m1 x = m2 x := h x (by simp)
    rw [hx]
    exact ih (M.foldRead acc (m2 x)) (fun r hr => h r (by simp [hr]))

private theorem execListSem_append (M : ReorderSemanticModel)
    (xs ys : List DagEventTrace) (m : Nat → M.Val) :
    execListSem M (xs ++ ys) m = execListSem M ys (execListSem M xs m) := by
  induction xs generalizing m with
  | nil => rfl
  | cons x xs ih => exact ih (execEventSem M x m)

/-- Two events with zero RAW, WAR, WAW, or opaque hazard commute under every
`ReorderSemanticModel` and every initial multi-resource memory state. -/
theorem hazardFree_swap_commutes (M : ReorderSemanticModel)
    (e1 e2 : DagEventTrace) (m : Nat → M.Val)
    (hSafe : refPassesHaveHazard (refExtractPassFootprint e1) (refExtractPassFootprint e2) = false) :
    execEventSem M e2 (execEventSem M e1 m) = execEventSem M e1 (execEventSem M e2 m) := by
  have hAux : ∀ (fp1 fp2 : PassFootprint),
      refPassesHaveHazard fp1 fp2 = false →
      fp1 = refExtractPassFootprint e1 →
      fp2 = refExtractPassFootprint e2 →
      execEventSem M e2 (execEventSem M e1 m) = execEventSem M e1 (execEventSem M e2 m) := by
    intro fp1 fp2 hS hfp1 hfp2
    unfold execEventSem
    rw [← hfp1, ← hfp2]
    dsimp only
    unfold refPassesHaveHazard at hS
    by_cases hOp : (fp1.isOpaqueBarrier || fp2.isOpaqueBarrier) = true
    · simp [hOp] at hS
    have hOp1 : fp1.isOpaqueBarrier = false := by
      cases h1 : fp1.isOpaqueBarrier
      · rfl
      · simp [h1] at hOp
    have hOp2 : fp2.isOpaqueBarrier = false := by
      cases h2 : fp2.isOpaqueBarrier
      · rfl
      · simp [h2] at hOp
    simp only [hOp1, hOp2, Bool.or_self, Bool.false_eq_true, ↓reduceIte] at hS ⊢
    by_cases hRa1 : (fp1.readsAll && !fp2.writes.isEmpty) = true
    · simp [hRa1] at hS
    simp only [hRa1, Bool.false_eq_true, ↓reduceIte] at hS
    by_cases hRa2 : (fp2.readsAll && !fp1.writes.isEmpty) = true
    · simp [hRa2] at hS
    simp only [hRa2, Bool.false_eq_true, ↓reduceIte] at hS
    simp only [Bool.or_eq_false_iff, List.any_eq_false, List.contains_eq_mem,
               Bool.or_eq_true, decide_eq_true_eq, not_or] at hS
    have hRead1Eq :
        (if fp1.readsAll then M.readAll (fun r => if fp2.writes.contains r then M.writeVal e2 r (if fp2.readsAll then M.readAll m else fp2.reads.foldl (fun acc r => M.foldRead acc (m r)) M.initAcc) (m r) else m r)
         else fp1.reads.foldl (fun acc r => M.foldRead acc ((if fp2.writes.contains r then M.writeVal e2 r (if fp2.readsAll then M.readAll m else fp2.reads.foldl (fun acc r => M.foldRead acc (m r)) M.initAcc) (m r) else m r))) M.initAcc) =
        (if fp1.readsAll then M.readAll m
         else fp1.reads.foldl (fun acc r => M.foldRead acc (m r)) M.initAcc) := by
      cases h1a : fp1.readsAll with
      | true =>
        have hEmpty : fp2.writes = [] := by
          cases hw : fp2.writes with
          | nil => rfl
          | cons _ _ => simp [h1a, hw] at hRa1
        simp [hEmpty]
      | false =>
        simp only [Bool.false_eq_true, ↓reduceIte]
        apply foldl_read_congr
        intro r hr
        by_cases hw : fp2.writes.contains r = true
        · have hmem : r ∈ fp2.writes := by simpa using hw
          exact absurd hr (hS.2 r hmem)
        · have hwF : fp2.writes.contains r = false := by
            cases h : fp2.writes.contains r <;> simp_all
          simp only [hwF, Bool.false_eq_true, ↓reduceIte]
    have hRead2Eq :
        (if fp2.readsAll then M.readAll (fun r => if fp1.writes.contains r then M.writeVal e1 r (if fp1.readsAll then M.readAll m else fp1.reads.foldl (fun acc r => M.foldRead acc (m r)) M.initAcc) (m r) else m r)
         else fp2.reads.foldl (fun acc r => M.foldRead acc ((if fp1.writes.contains r then M.writeVal e1 r (if fp1.readsAll then M.readAll m else fp1.reads.foldl (fun acc r => M.foldRead acc (m r)) M.initAcc) (m r) else m r))) M.initAcc) =
        (if fp2.readsAll then M.readAll m
         else fp2.reads.foldl (fun acc r => M.foldRead acc (m r)) M.initAcc) := by
      cases h2a : fp2.readsAll with
      | true =>
        have hEmpty : fp1.writes = [] := by
          cases hw : fp1.writes with
          | nil => rfl
          | cons _ _ => simp [h2a, hw] at hRa2
        simp [hEmpty]
      | false =>
        simp only [Bool.false_eq_true, ↓reduceIte]
        apply foldl_read_congr
        intro r hr
        by_cases hw : fp1.writes.contains r = true
        · have hmem : r ∈ fp1.writes := by simpa using hw
          exact absurd hr (hS.1 r hmem).1
        · have hwF : fp1.writes.contains r = false := by
            cases h : fp1.writes.contains r <;> simp_all
          simp only [hwF, Bool.false_eq_true, ↓reduceIte]
    funext r
    rw [hRead1Eq, hRead2Eq]
    by_cases hw1 : fp1.writes.contains r = true
    · have hmem1 : r ∈ fp1.writes := by simpa using hw1
      have hw2 : fp2.writes.contains r = false := by
        cases h : fp2.writes.contains r
        · rfl
        · have hmem2 : r ∈ fp2.writes := by simpa using h
          exact absurd hmem2 (hS.1 r hmem1).2
      simp only [hw1, hw2, Bool.false_eq_true, ↓reduceIte]
    · have hw1F : fp1.writes.contains r = false := by
        cases h : fp1.writes.contains r <;> simp_all
      simp only [hw1F, Bool.false_eq_true, ↓reduceIte]
  exact hAux (refExtractPassFootprint e1) (refExtractPassFootprint e2) hSafe rfl rfl

private theorem refPassesHaveHazard_symm_false (fp1 fp2 : PassFootprint)
    (h : refPassesHaveHazard fp1 fp2 = false) :
    refPassesHaveHazard fp2 fp1 = false := by
  unfold refPassesHaveHazard at h ⊢
  by_cases hOp : (fp1.isOpaqueBarrier || fp2.isOpaqueBarrier) = true
  · simp [hOp] at h
  have hOp1 : fp1.isOpaqueBarrier = false := by
    cases h1 : fp1.isOpaqueBarrier
    · rfl
    · simp [h1] at hOp
  have hOp2 : fp2.isOpaqueBarrier = false := by
    cases h2 : fp2.isOpaqueBarrier
    · rfl
    · simp [h2] at hOp
  simp only [hOp1, hOp2, Bool.or_self, Bool.false_eq_true, ↓reduceIte] at h ⊢
  by_cases hRa1 : (fp1.readsAll && !fp2.writes.isEmpty) = true
  · simp [hRa1] at h
  simp only [hRa1, Bool.false_eq_true, ↓reduceIte] at h
  by_cases hRa2 : (fp2.readsAll && !fp1.writes.isEmpty) = true
  · simp [hRa2] at h
  simp only [hRa2, Bool.false_eq_true, ↓reduceIte] at h
  have hRa1F : (fp1.readsAll && !fp2.writes.isEmpty) = false := by
    cases hv : (fp1.readsAll && !fp2.writes.isEmpty) <;> simp_all
  have hRa2F : (fp2.readsAll && !fp1.writes.isEmpty) = false := by
    cases hv : (fp2.readsAll && !fp1.writes.isEmpty) <;> simp_all
  simp only [hRa2F, hRa1F, Bool.false_eq_true, ↓reduceIte]
  simp only [Bool.or_eq_false_iff, List.any_eq_false, List.contains_eq_mem,
             Bool.or_eq_true, decide_eq_true_eq, not_or] at h ⊢
  exact ⟨fun w hw => ⟨fun hr => (h.2 w hw) hr, fun hw1 => (h.1 w hw1).2 hw⟩,
         fun w hw hr => (h.1 w hw).1 hr⟩

private def invCount : List Nat → Nat
  | [] => 0
  | x :: xs => xs.countP (fun y => decide (y < x)) + invCount xs

private theorem countP_lt_eq_zero_iff (x : Nat) (xs : List Nat) :
    xs.countP (fun y => decide (y < x)) = 0 ↔ ∀ y ∈ xs, x ≤ y := by
  induction xs with
  | nil => simp
  | cons y ys ih =>
    simp only [List.countP_cons, List.mem_cons, forall_eq_or_imp]
    by_cases hlt : y < x
    · simp only [hlt, decide_true, ↓reduceIte]
      exact ⟨fun h => by omega, fun h => by omega⟩
    · simp only [hlt, decide_false, Bool.false_eq_true, ↓reduceIte]
      exact ⟨fun h => ⟨by omega, ih.mp h⟩, fun h => ih.mpr h.2⟩

private theorem invCount_eq_zero_iff_pairwise (xs : List Nat) :
    invCount xs = 0 ↔ xs.Pairwise (· ≤ ·) := by
  induction xs with
  | nil => simp [invCount]
  | cons x xs ih =>
    unfold invCount
    rw [List.pairwise_cons, ← ih, ← countP_lt_eq_zero_iff]
    omega

private theorem exists_adj_inversion (xs : List Nat) (hpos : 0 < invCount xs) :
    ∃ pre b a post, xs = pre ++ b :: a :: post ∧ a < b := by
  induction xs with
  | nil => simp [invCount] at hpos
  | cons x ys ih =>
    unfold invCount at hpos
    by_cases hys : 0 < invCount ys
    · obtain ⟨pre, b, a, post, hEq, hlt⟩ := ih hys
      exact ⟨x :: pre, b, a, post, by simp [hEq], hlt⟩
    · have hys0 : invCount ys = 0 := by omega
      have hcnt : 0 < ys.countP (fun y => decide (y < x)) := by omega
      have hpw : ys.Pairwise (· ≤ ·) := (invCount_eq_zero_iff_pairwise ys).mp hys0
      cases ys with
      | nil => simp at hcnt
      | cons y ys' =>
        have hmin : ∀ z ∈ y :: ys', y ≤ z := by
          intro z hz
          rcases List.mem_cons.mp hz with rfl | hz'
          · exact Nat.le_refl _
          · exact (List.pairwise_cons.mp hpw).1 z hz'
        have hNotAll : ¬ ∀ z ∈ y :: ys', x ≤ z := by
          intro hAll
          have := (countP_lt_eq_zero_iff x (y :: ys')).mpr hAll
          omega
        have hlt : y < x :=
          Classical.byContradiction fun hNotLt =>
            hNotAll fun z hz => Nat.le_trans (by omega) (hmin z hz)
        exact ⟨[], x, y, ys', rfl, hlt⟩

private theorem countP_swap_eq {α : Type} (p : α → Bool) (pre : List α) (b a : α) (post : List α) :
    (pre ++ a :: b :: post).countP p = (pre ++ b :: a :: post).countP p := by
  simp only [List.countP_append, List.countP_cons]
  omega

private theorem invCount_swap_adj (pre : List Nat) (b a : Nat) (post : List Nat) (hlt : a < b) :
    invCount (pre ++ a :: b :: post) + 1 = invCount (pre ++ b :: a :: post) := by
  induction pre with
  | nil =>
    simp only [List.nil_append, invCount, List.countP_cons, hlt, decide_true, ↓reduceIte]
    have hnot : ¬ (b < a) := by omega
    simp only [hnot, decide_false, Bool.false_eq_true, ↓reduceIte]
    omega
  | cons x xs ih =>
    simp only [List.cons_append, invCount, countP_swap_eq (fun y => decide (y < x)) xs b a post]
    omega

private theorem positionOf_eq_of_nodup (order : List Nat) (i : Nat) (t : Nat)
    (hnd : order.Nodup) (hi : i < order.length) (hv : order[i]'hi = t) :
    positionOf order t = i := by
  unfold positionOf
  have hAux : ∀ (k : Nat) (xs : List Nat) (j : Nat) (hj : j < xs.length),
      xs.Nodup → xs[j]'hj = t →
      (xs.zipIdx k).find? (fun (v, _) => v == t) = some (t, k + j) := by
    intro k xs
    induction xs generalizing k with
    | nil => intro j hj; simp at hj
    | cons x xs ih =>
      intro j hj hnd' hv'
      have ⟨hxnot, hxsnd⟩ := List.nodup_cons.mp hnd'
      cases j with
      | zero =>
        simp only [List.getElem_cons_zero] at hv'
        subst hv'
        simp [List.zipIdx_cons]
      | succ j' =>
        simp only [List.getElem_cons_succ] at hv'
        have hne : (x == t) = false := by
          cases h : (x == t)
          · rfl
          · have hmem : t ∈ xs := hv' ▸ List.getElem_mem (l := xs) (n := j') (by
              simp only [List.length_cons] at hj; omega)
            exact absurd (eq_of_beq h ▸ hmem) hxnot
        have hres := ih (k + 1) j' (by simp only [List.length_cons] at hj; omega) hxsnd hv'
        simp only [List.zipIdx_cons, List.find?_cons, hne, hres,
                   Nat.add_comm, Nat.add_left_comm]
  have h0 := hAux 0 order i hi hnd hv
  simp [h0]

private theorem mem_iff_exists_idx {α : Type} (xs : List α) (t : α) :
    t ∈ xs ↔ ∃ (i : Nat) (hi : i < xs.length), xs[i]'hi = t := by
  constructor
  · intro h
    induction xs with
    | nil => cases h
    | cons x xs ih =>
      rcases List.mem_cons.mp h with rfl | hm
      · exact ⟨0, by simp, rfl⟩
      · obtain ⟨i, hi, hv⟩ := ih hm
        exact ⟨i + 1, by simp [hi], by simpa using hv⟩
  · rintro ⟨i, hi, rfl⟩
    exact List.getElem_mem hi

private theorem getElem_swap_cases (pre post : List Nat) (b a t : Nat) (i : Nat)
    (hi : i < (pre ++ a :: b :: post).length)
    (hv : (pre ++ a :: b :: post)[i]'hi = t) :
    ∃ (j : Nat) (hj : j < (pre ++ b :: a :: post).length),
      (pre ++ b :: a :: post)[j]'hj = t ∧
      (if i = pre.length then j = pre.length + 1
       else if i = pre.length + 1 then j = pre.length
       else j = i) := by
  have hLenA : (pre ++ a :: b :: post).length = pre.length + 2 + post.length := by
    simp only [List.length_append, List.length_cons]; omega
  have hLenB : (pre ++ b :: a :: post).length = pre.length + 2 + post.length := by
    simp only [List.length_append, List.length_cons]; omega
  by_cases hlt : i < pre.length
  · refine ⟨i, by omega, ?_, ?_⟩
    · rw [List.getElem_append_left hlt] at hv ⊢
      exact hv
    · have h0 : i ≠ pre.length := by omega
      have h1 : i ≠ pre.length + 1 := by omega
      simp [h0, h1]
  · by_cases heq0 : i = pre.length
    · refine ⟨pre.length + 1, by omega, ?_, by simp [heq0]⟩
      have h1 : (pre ++ a :: b :: post)[i]'hi = a := by
        simp [heq0]
      have h2 : (pre ++ b :: a :: post)[pre.length + 1]'(by omega) = a := by
        rw [List.getElem_append_right (Nat.le_succ _)]
        simp
      rw [h1] at hv; rw [h2, hv]
    · by_cases heq1 : i = pre.length + 1
      · refine ⟨pre.length, by omega, ?_, by simp [heq1]⟩
        have h1 : (pre ++ a :: b :: post)[i]'hi = b := by
          subst heq1
          rw [List.getElem_append_right (Nat.le_succ _)]
          simp
        have h2 : (pre ++ b :: a :: post)[pre.length]'(by omega) = b := by simp
        rw [h1] at hv; rw [h2, hv]
      · refine ⟨i, by omega, ?_, by simp [heq0, heq1]⟩
        have hle : pre.length ≤ i := by omega
        have h1 : (pre ++ a :: b :: post)[i]'hi = post[i - pre.length - 2]'(by omega) := by
          rw [List.getElem_append_right hle]
          have hsub : i - pre.length = (i - pre.length - 2) + 2 := by omega
          have hstep : ∀ (x : Nat) (hx : x < (a :: b :: post).length),
              x = (x - 2) + 2 → (a :: b :: post)[x]'hx = post[x - 2]'(by
                simp only [List.length_cons] at hx; omega) := by
            intro x hx heqx
            match x, hx, heqx with
            | k + 2, _, _ => rfl
          exact hstep (i - pre.length) (by simp only [List.length_cons]; omega) hsub
        have h2 : (pre ++ b :: a :: post)[i]'(by omega) = post[i - pre.length - 2]'(by omega) := by
          rw [List.getElem_append_right hle]
          have hsub : i - pre.length = (i - pre.length - 2) + 2 := by omega
          have hstep : ∀ (x : Nat) (hx : x < (b :: a :: post).length),
              x = (x - 2) + 2 → (b :: a :: post)[x]'hx = post[x - 2]'(by
                simp only [List.length_cons] at hx; omega) := by
            intro x hx heqx
            match x, hx, heqx with
            | k + 2, _, _ => rfl
          exact hstep (i - pre.length) (by simp only [List.length_cons]; omega) hsub
        rw [h2, ← h1, hv]

private theorem pair_inverted_preserved_after_swap
    (pre post : List Nat) (b a e l : Nat)
    (hNodup : (pre ++ b :: a :: post).Nodup)
    (hPerm : (pre ++ a :: b :: post).Nodup)
    (hMemE : e ∈ pre ++ a :: b :: post)
    (hMemL : l ∈ pre ++ a :: b :: post)
    (haLtB : a < b) (heLtL : e < l)
    (hInv : positionOf (pre ++ a :: b :: post) l < positionOf (pre ++ a :: b :: post) e) :
    positionOf (pre ++ b :: a :: post) l < positionOf (pre ++ b :: a :: post) e := by
  obtain ⟨iE, hiE, hvE⟩ := (mem_iff_exists_idx _ e).mp hMemE
  obtain ⟨iL, hiL, hvL⟩ := (mem_iff_exists_idx _ l).mp hMemL
  have hpE_after : positionOf (pre ++ a :: b :: post) e = iE :=
    positionOf_eq_of_nodup _ iE e hPerm hiE hvE
  have hpL_after : positionOf (pre ++ a :: b :: post) l = iL :=
    positionOf_eq_of_nodup _ iL l hPerm hiL hvL
  obtain ⟨jE, hjE, hvJE, hRelE⟩ := getElem_swap_cases pre post b a e iE hiE hvE
  obtain ⟨jL, hjL, hvJL, hRelL⟩ := getElem_swap_cases pre post b a l iL hiL hvL
  have hpE_before : positionOf (pre ++ b :: a :: post) e = jE :=
    positionOf_eq_of_nodup _ jE e hNodup hjE hvJE
  have hpL_before : positionOf (pre ++ b :: a :: post) l = jL :=
    positionOf_eq_of_nodup _ jL l hNodup hjL hvJL
  rw [hpL_after, hpE_after] at hInv
  rw [hpL_before, hpE_before]
  by_cases hL0 : iL = pre.length
  · by_cases hE1 : iE = pre.length + 1
    · have hlEq : l = a := by
        have : (pre ++ a :: b :: post)[iL]'hiL = a := by simp [hL0]
        rw [this] at hvL; exact hvL.symm
      have heEq : e = b := by
        have : (pre ++ a :: b :: post)[iE]'hiE = b := by
          rw [List.getElem_append_right (by omega)]; simp [hE1]
        rw [this] at hvE; exact hvE.symm
      omega
    · have hjL_eq : jL = pre.length + 1 := by simpa [hL0] using hRelL
      have hE0 : iE ≠ pre.length := by omega
      have hjE_eq : jE = iE := by simpa [hE0, hE1] using hRelE
      omega
  · by_cases hL1 : iL = pre.length + 1
    · have hjL_eq : jL = pre.length := by simpa [hL0, hL1] using hRelL
      have hE0 : iE ≠ pre.length := by omega
      have hE1 : iE ≠ pre.length + 1 := by omega
      have hjE_eq : jE = iE := by simpa [hE0, hE1] using hRelE
      omega
    · have hjL_eq : jL = iL := by simpa [hL0, hL1] using hRelL
      by_cases hE0 : iE = pre.length
      · have hjE_eq : jE = pre.length + 1 := by simpa [hE0] using hRelE
        omega
      · by_cases hE1 : iE = pre.length + 1
        · have hjE_eq : jE = pre.length := by simpa [hE0, hE1] using hRelE
          omega
        · have hjE_eq : jE = iE := by simpa [hE0, hE1] using hRelE
          omega

private theorem sorted_perm_range (n : Nat) (order : List Nat)
    (hLen : order.length = n) (hAll : ∀ x ∈ order, x < n)
    (hNd : order.Nodup) (hInv0 : invCount order = 0) :
    order = List.range n := by
  have hPwLe : order.Pairwise (· ≤ ·) := (invCount_eq_zero_iff_pairwise order).mp hInv0
  have hStrict : order.Pairwise (· < ·) := by
    clear hInv0 hLen hAll
    induction order with
    | nil => simp
    | cons x xs ih =>
      have ⟨hxt, hxpw⟩ := List.pairwise_cons.mp hPwLe
      have ⟨hxnot, hxnd⟩ := List.nodup_cons.mp hNd
      refine List.pairwise_cons.mpr ⟨?_, ih hxnd hxpw⟩
      intro y hy
      have hle := hxt y hy
      have hne : x ≠ y := fun heq => hxnot (heq ▸ hy)
      omega
  have hFrom : ∀ (lo k : Nat) (xs : List Nat),
      xs.length = k → (∀ x ∈ xs, lo ≤ x ∧ x < lo + k) → xs.Pairwise (· < ·) →
      xs = List.range' lo k := by
    intro lo k
    induction k generalizing lo with
    | zero =>
      intro xs hl _ _
      cases xs with
      | nil => rfl
      | cons _ _ => simp at hl
    | succ k ih =>
      intro xs hl hb hs
      cases xs with
      | nil => simp at hl
      | cons x xs' =>
        have hxBound := hb x (by simp)
        have ⟨hxLt, hxsPw⟩ := List.pairwise_cons.mp hs
        have hxsBound : ∀ y ∈ xs', x + 1 ≤ y ∧ y < lo + (k + 1) := by
          intro y hy
          exact ⟨Nat.succ_le_of_lt (hxLt y hy), (hb y (by simp [hy])).2⟩
        have hxEq : x = lo :=
          Classical.byContradiction fun hne => by
            have hCard : xs'.length ≤ (lo + (k + 1)) - (x + 1) := by
              have hStep : ∀ (a m : Nat) (ys : List Nat),
                  (∀ y ∈ ys, a ≤ y ∧ y < a + m) → ys.Pairwise (· < ·) → ys.length ≤ m := by
                intro a m
                induction m generalizing a with
                | zero =>
                  intro ys hby _
                  cases ys with
                  | nil => simp
                  | cons y _ => have := hby y (by simp); omega
                | succ m ihm =>
                  intro ys hby hsy
                  cases ys with
                  | nil => simp
                  | cons y ys' =>
                    have ⟨hylt, hysp⟩ := List.pairwise_cons.mp hsy
                    have hyb := hby y (by simp)
                    have hsub := ihm (a + 1) ys'
                      (fun z hz => ⟨by have := hylt z hz; omega,
                                    by have := (hby z (by simp [hz])).2; omega⟩) hysp
                    simp only [List.length_cons]; omega
              exact hStep (x + 1) ((lo + (k + 1)) - (x + 1)) xs'
                (fun y hy => ⟨by have := hxLt y hy; omega, by have := (hb y (by simp [hy])).2; omega⟩) hxsPw
            simp only [List.length_cons] at hl
            omega
        have htail := ih (lo + 1) xs' (by simp only [List.length_cons] at hl; omega)
          (fun y hy => ⟨by have := (hxsBound y hy).1; omega,
                        by have := (hxsBound y hy).2; omega⟩) hxsPw
        simp [List.range', hxEq, htail]
  have hRes := hFrom 0 n order hLen (fun x hx => ⟨Nat.zero_le x, by have := hAll x hx; omega⟩) hStrict
  simpa [List.range_eq_range'] using hRes

private theorem map_eventAt_range (events : List DagEventTrace) :
    (List.range events.length).map (eventAt events) = events := by
  have hAux : ∀ (k : Nat) (es : List DagEventTrace),
      (List.range' k es.length).map (fun i => eventAt es (i - k)) = es := by
    intro k es
    induction es generalizing k with
    | nil => rfl
    | cons e es ih =>
      simp only [List.length_cons, List.range', List.map_cons, Nat.sub_self]
      have hHead : eventAt (e :: es) 0 = e := rfl
      rw [hHead]
      congr 1
      have hEq : (List.range' (k + 1) es.length).map (fun i => eventAt (e :: es) (i - k)) =
          (List.range' (k + 1) es.length).map (fun i => eventAt es (i - (k + 1))) := by
        apply List.map_congr_left
        intro i hi
        rcases List.mem_range'.mp hi with ⟨idx, _, rfl⟩
        have hsub : k + 1 + 1 * idx - k = (k + 1 + 1 * idx - (k + 1)) + 1 := by omega
        rw [hsub]
        rfl
      rw [hEq]
      exact ih (k + 1)
  have h0 := hAux 0 events
  simpa [List.range_eq_range'] using h0

private theorem posMap_getNatAt (n : Nat) (ord : List Nat) (x : Nat) (hx : x < n) :
    getNatAt ((List.range n).map (positionOf ord)) x n = positionOf ord x := by
  unfold getNatAt
  have hDrop : ((List.range n).map (positionOf ord)).drop x =
      ((List.range n).drop x).map (positionOf ord) := by
    simp [List.map_drop]
  rw [hDrop]
  have hRange : (List.range n).drop x = x :: (List.range n).drop (x + 1) := by
    have hAux : ∀ (lo len idx : Nat), idx < len →
        (List.range' lo len).drop idx = (lo + idx) :: (List.range' lo len).drop (idx + 1) := by
      intro lo len idx
      induction idx generalizing lo len with
      | zero =>
        intro hlt0
        cases len with
        | zero => omega
        | succ l => simp [List.range']
      | succ idx ihi =>
        intro hlt0
        cases len with
        | zero => omega
        | succ l =>
          have := ihi (lo + 1) l (by omega)
          simp only [List.range', List.drop_succ_cons]
          simpa [Nat.add_assoc, Nat.add_comm, Nat.add_left_comm] using this
    simpa [List.range_eq_range'] using hAux 0 n x hx
  rw [hRange]; rfl

private theorem fpDrop_eq_eventAt (events : List DagEventTrace) (x : Nat) (hx : x < events.length) :
    (match (events.map refExtractPassFootprint).drop x with
     | f :: _ => f
     | [] => { isOpaqueBarrier := true, readsAll := true }) =
    refExtractPassFootprint (eventAt events x) := by
  unfold eventAt
  have hMap : (events.map refExtractPassFootprint).drop x =
      (events.drop x).map refExtractPassFootprint := by simp [List.map_drop]
  rw [hMap]
  cases hd : events.drop x with
  | nil =>
    have : (events.drop x).length = 0 := by simp [hd]
    simp only [List.length_drop] at this
    omega
  | cons _ _ => rfl

/-- End-to-end semantic refinement (`A-H4`): every schedule accepted by
`validateReorderWithReason` yields the exact same final multi-resource memory
as the original serial D3D9 event order under every `ReorderSemanticModel`. -/
theorem validateReorder_refines_serial_mem (M : ReorderSemanticModel) (tr : ReorderTrace)
    (m : Nat → M.Val) (h : validateReorderWithReason tr = .ok ()) :
    execListSem M (tr.order.map (eventAt tr.events)) m = execListSem M tr.events m := by
  have hPerm := validateReorder_is_permutation tr h
  have hHaz := validateReorder_preserves_all_hazards tr h
  have hMain : ∀ (k : Nat) (ord : List Nat),
      invCount ord = k →
      isValidPermutation tr.events.length ord = true →
      allInvertedPairsHazardFree tr.events ord = true →
      execListSem M (ord.map (eventAt tr.events)) m = execListSem M tr.events m := by
    intro k
    induction k with
    | zero =>
      intro ord hk hp _
      unfold isValidPermutation at hp
      simp only [Bool.and_eq_true, beq_iff_eq, List.all_eq_true, decide_eq_true_eq] at hp
      have hEq := sorted_perm_range tr.events.length ord hp.1.1 hp.1.2 hp.2 hk
      rw [hEq, map_eventAt_range]
    | succ k ih =>
      intro ord hk hp hhz
      obtain ⟨pre, b, a, post, hEq, hlt⟩ := exists_adj_inversion ord (by omega)
      subst hEq
      have hPermUnp := hp
      unfold isValidPermutation at hPermUnp
      simp only [Bool.and_eq_true, beq_iff_eq, List.all_eq_true, decide_eq_true_eq] at hPermUnp
      have hNodup : (pre ++ b :: a :: post).Nodup := hPermUnp.2
      have hLenN : (pre ++ b :: a :: post).length = tr.events.length := hPermUnp.1.1
      have hAllLt : ∀ x ∈ pre ++ b :: a :: post, x < tr.events.length := hPermUnp.1.2
      have haLtN : a < tr.events.length := hAllLt a (by simp)
      have hbLtN : b < tr.events.length := hAllLt b (by simp)
      have hPosBA : positionOf (pre ++ b :: a :: post) b < positionOf (pre ++ b :: a :: post) a := by
        have hBIdx : (pre ++ b :: a :: post)[pre.length]'(by simp only [List.length_append, List.length_cons]; omega) = b := by simp
        have hAIdx : (pre ++ b :: a :: post)[pre.length + 1]'(by simp only [List.length_append, List.length_cons]; omega) = a := by
          rw [List.getElem_append_right (by omega)]; simp
        rw [positionOf_eq_of_nodup _ pre.length b hNodup _ hBIdx,
            positionOf_eq_of_nodup _ (pre.length + 1) a hNodup _ hAIdx]
        omega
      have hSafeAB : refPassesHaveHazard
          (refExtractPassFootprint (eventAt tr.events a))
          (refExtractPassFootprint (eventAt tr.events b)) = false := by
        unfold allInvertedPairsHazardFree at hhz
        simp only [List.all_eq_true, List.mem_range] at hhz
        have hpair := hhz a haLtN b hbLtN
        have hcond : (decide (a < b) && decide (positionOf (pre ++ b :: a :: post) b <
            positionOf (pre ++ b :: a :: post) a)) = true := by
          simp [hlt, hPosBA]
        simp only [posMap_getNatAt tr.events.length _ b hbLtN,
                   posMap_getNatAt tr.events.length _ a haLtN,
                   hcond, ↓reduceIte, Bool.not_eq_true'] at hpair
        simpa [fpDrop_eq_eventAt tr.events a haLtN, fpDrop_eq_eventAt tr.events b hbLtN] using hpair
      have hSafeBA : refPassesHaveHazard
          (refExtractPassFootprint (eventAt tr.events b))
          (refExtractPassFootprint (eventAt tr.events a)) = false :=
        refPassesHaveHazard_symm_false _ _ hSafeAB
      have hInvSwapped : invCount (pre ++ a :: b :: post) = k := by
        have hSwap := invCount_swap_adj pre b a post hlt
        omega
      have hP : (pre ++ a :: b :: post).Perm (pre ++ b :: a :: post) :=
        List.Perm.append_left pre (List.Perm.swap b a post)
      have hNdSwapped : (pre ++ a :: b :: post).Nodup := hP.nodup_iff.mpr hNodup
      have hPermSwapped : isValidPermutation tr.events.length (pre ++ a :: b :: post) = true := by
        unfold isValidPermutation
        simp only [Bool.and_eq_true, beq_iff_eq, List.all_eq_true, decide_eq_true_eq]
        exact ⟨⟨by rw [hP.length_eq]; exact hLenN,
                fun x hx => hAllLt x (hP.subset hx)⟩, hNdSwapped⟩
      have hHazSwapped : allInvertedPairsHazardFree tr.events (pre ++ a :: b :: post) = true := by
        unfold allInvertedPairsHazardFree at hhz ⊢
        simp only [List.all_eq_true, List.mem_range] at hhz ⊢
        intro e he l hl
        have horig := hhz e he l hl
        simp only [posMap_getNatAt tr.events.length _ l hl,
                   posMap_getNatAt tr.events.length _ e he] at horig ⊢
        by_cases hc : e < l ∧ positionOf (pre ++ a :: b :: post) l < positionOf (pre ++ a :: b :: post) e
        · have hMemIn : ∀ x, x < tr.events.length → x ∈ pre ++ a :: b :: post := by
            intro x hx
            have hLenLe : ∀ (xs ys : List Nat), xs.Nodup → (∀ y ∈ xs, y ∈ ys) → xs.length ≤ ys.length := by
              intro xs
              induction xs with
              | nil => intro _ _ _; simp
              | cons u us ihu =>
                intro ys hnd' hsub'
                have ⟨huNot, husNd⟩ := List.nodup_cons.mp hnd'
                have huMem : u ∈ ys := hsub' u (by simp)
                have hSubErase : ∀ y ∈ us, y ∈ ys.erase u := fun y hy =>
                  (List.mem_erase_of_ne (fun heq => huNot (by rw [← heq]; exact hy))).mpr
                    (hsub' y (by simp [hy]))
                have hStep := ihu (ys.erase u) husNd hSubErase
                have hErLen : (ys.erase u).length = ys.length - 1 := List.length_erase_of_mem huMem
                have hPos : 0 < ys.length := List.length_pos_of_mem huMem
                simp only [List.length_cons]; omega
            exact Classical.byContradiction fun hxNot => by
              have hSubErase : ∀ y ∈ pre ++ a :: b :: post, y ∈ (List.range tr.events.length).erase x :=
                fun y hy => (List.mem_erase_of_ne (fun heq => hxNot (by rw [← heq]; exact hy))).mpr
                  (List.mem_range.mpr (hAllLt y (hP.subset hy)))
              have hle := hLenLe (pre ++ a :: b :: post) ((List.range tr.events.length).erase x)
                hNdSwapped hSubErase
              have hErLen : ((List.range tr.events.length).erase x).length = tr.events.length - 1 := by
                rw [List.length_erase_of_mem (List.mem_range.mpr hx), List.length_range]
              rw [hP.length_eq, hLenN, hErLen] at hle
              omega
          have hcOrig := pair_inverted_preserved_after_swap pre post b a e l hNodup hNdSwapped
            (hMemIn e he) (hMemIn l hl) hlt hc.1 hc.2
          simp [hc.1, hc.2, hcOrig] at horig ⊢
          exact horig
        · simp [hc]
      have hStep :
          execListSem M ((pre ++ b :: a :: post).map (eventAt tr.events)) m =
          execListSem M ((pre ++ a :: b :: post).map (eventAt tr.events)) m := by
        simp only [List.map_append, List.map_cons, execListSem_append, execListSem]
        rw [hazardFree_swap_commutes M (eventAt tr.events b) (eventAt tr.events a) _ hSafeBA]
      rw [hStep]
      exact ih (pre ++ a :: b :: post) hInvSwapped hPermSwapped hHazSwapped
  exact hMain (invCount tr.order) tr.order rfl hPerm hHaz

end Dxmt9TbdrValidator
